module;
#include <rstd/macro.hpp>

export module lito.toolchain.clang:toolchain;

import rstd;
import licrypto;
import lito.core;
import lito.cpp;
import lito.toolchain.common;
import lito.system;
import lito.frontend;
import :arguments;
import :options;
import :preprocessor_environment;
import :support;
import :compile_executor;
import :strip;
import :standard_library_module;
import :target;

using namespace rstd::prelude;
using namespace lito::system;
using namespace rstd::literals;

export namespace lito
{

auto execute_clang_link(const ClangLinkInvocation&        invocation,
                        ref<rstd::path::Path>             output_path,
                        const Vec<String>&                runtime_search,
                        const ResolvedProcessEnvironment& environment)
    -> ToolchainResult<rstd::time::Duration>;

class ClangToolchain {
public:
    static auto create(const lito::config::ToolchainSpec& specification)
        -> ToolchainResult<ClangToolchain>;

    static auto create(const lito::config::ToolchainSpec& specification,
                       const ResolvedProcessEnvironment&  environment)
        -> ToolchainResult<ClangToolchain>;

    static auto create(const lito::config::ToolchainSpec&     specification,
                       lito::config::StandardLibrarySelection standard_library,
                       const ResolvedProcessEnvironment&      environment)
        -> ToolchainResult<ClangToolchain>;

    static auto create_for_target(const lito::config::ToolchainSpec&     specification,
                                  lito::config::StandardLibrarySelection standard_library,
                                  const TargetInfo&                      target,
                                  const ResolvedProcessEnvironment&      environment)
        -> ToolchainResult<ClangToolchain>;

private:
    static auto create_impl(const lito::config::ToolchainSpec&     specification,
                            lito::config::StandardLibrarySelection standard_library,
                            const ResolvedProcessEnvironment&      environment,
                            const TargetInfo* requested_target) -> ToolchainResult<ClangToolchain>;

public:
    auto compiler_identity() const -> const CompilerIdentity& { return compiler_identity_; }
    auto linker_identity() const -> const LinkerIdentity& { return linker_identity_; }
    auto cxx_path() const -> ref<rstd::path::Path> { return compiler_.as_path(); }
    auto cc_path() const -> ref<rstd::path::Path> { return c_compiler_.as_path(); }
    auto ld_path() const -> ref<rstd::path::Path> { return linker_identity_.executable.as_path(); }
    auto ar_path() const -> ref<rstd::path::Path> {
        return archiver_identity_.executable.as_path();
    }
    auto target() const -> ref<str> { return compiler_identity_.target.as_str(); }
    auto compiler_default_target_info() const -> const TargetInfo& { return compiler_default_; }
    auto target_info() const -> const TargetInfo& { return compile_target_.info; }
    auto compile_target() const -> const CompileTarget& { return compile_target_; }
    auto supported_targets() const -> const ClangSupportedTargets& { return supported_targets_; }
    auto resource_dir() const -> ref<rstd::path::Path> { return resource_dir_.as_path(); }
    auto bmi_format() const -> const cpp::BmiFormatIdentity& { return bmi_format_; }
    auto bmi_format(const BuildPlatform& platform) const -> cpp::BmiFormatIdentity;
    auto capabilities() const noexcept -> const cpp::CppToolchainCapabilities& {
        return capabilities_;
    }
    auto argument_parser() const noexcept -> const cpp::CppArgumentParser& {
        return argument_parser_;
    }

    auto prepare_target_cxx_support(cpp::CppCompileOptions& options,
                                    ref<rstd::path::Path>   generated_root) const
        -> ToolchainResult<empty>;

    auto resolve_standard_library(const cpp::CppCompileOptions& options,
                                  const TargetInfo&             target,
                                  const Vec<String>&            linker_options) const
        -> ToolchainResult<cpp::ResolvedStandardLibrary>;

    auto resolve_standard_library_modules(const cpp::CppCompileOptions& options) const
        -> ToolchainResult<cpp::StandardLibraryModuleCatalog>;

    auto validate(const cpp::CppCompileOptions& cpp, const cpp::BmiRequest& bmi) const
        -> ToolchainResult<empty>;

    auto builtin_context(const cpp::CompileContext& context) const
        -> ToolchainResult<ClangBuiltinContext>;

    auto statistics() const -> ToolchainStatistics;

    auto prepare(cpp::UnitSpec unit, ref<rstd::path::Path> working_directory) const
        -> ToolchainResult<cpp::PreparedUnit>;

    auto preprocessor_environment_identity(const cpp::CompileContext& compile_context,
                                           ref<rstd::path::Path>      working_directory) const
        -> ToolchainResult<String>;

    auto build_tool_preprocessor_projection(const cpp::CompileContext&         compile_context,
                                            const cpp::PackageCompileMetadata& compile_metadata,
                                            ref<rstd::path::Path> working_directory) const
        -> ToolchainResult<cpp::PreprocessorProjection>;

    auto header_roots(const cpp::CompileContext& compile_context,
                      ref<rstd::path::Path>      working_directory) const
        -> ToolchainResult<Vec<cpp::ResolvedHeaderRoot>>;

    auto prepare_scan_input(const cpp::CompileContext&         compile_context,
                            const cpp::PackageCompileMetadata& compile_metadata,
                            cpp::CppSourceDialect              cpp_dialect,
                            ref<rstd::path::Path>              working_directory) const
        -> ToolchainResult<toolchain::PreparedScanInput>;

    auto prepare_standard_library_scan_input(const cpp::CompileContext& compile_context,
                                             ref<rstd::path::Path>      working_directory) const
        -> ToolchainResult<toolchain::PreparedScanInput>;

    auto preprocess(ref<rstd::path::Path>              source,
                    const cpp::CompileContext&         compile_context,
                    const cpp::PackageCompileMetadata& compile_metadata,
                    ref<rstd::path::Path>              working_directory,
                    frontend::FrontendService&         frontend_service) const
        -> ToolchainResult<frontend::UncachedFrontendAnalysis>;

    template<typename Observer>
    auto preprocess_with_environment(ref<rstd::path::Path>               source,
                                     const toolchain::PreparedScanInput& input,
                                     frontend::FrontendService&          frontend_service,
                                     Observer&                           observer,
                                     bool collect_source_snapshots = false) const
        -> ToolchainResult<frontend::UncachedFrontendAnalysis> {
        frontend_service.record_analysis_build();
        auto includes = toolchain::ClangIncludeResolver(*input.environment);
        auto embeds   = toolchain::ClangEmbedResolver(*input.environment);
        auto builtins = toolchain::ClangBuiltinProvider(
            *input.environment, input.environment->key.working_directory.as_path(), environment_);
        auto pragmas = toolchain::ClangPragmaHandler {};
        auto events  = toolchain::DependencyEvents {};
        if (input.language == toolchain::PreprocessorLanguage::C) {
            auto identifiers = lito::c::CIdentifierTokenMatcher {};
            auto consumer    = frontend::parser::HeaderDependencyConsumer::make();
            auto translation = preprocessor::preprocess_with_embeds_to(
                preprocessor::PreprocessRequest {
                    .source                   = PathBuf::from(source),
                    .environment_identity     = input.environment->identity.clone(),
                    .retain_active_comments   = false,
                    .collect_source_snapshots = collect_source_snapshots,
                },
                frontend_service,
                includes,
                embeds,
                builtins,
                *input.external_macros,
                identifiers,
                pragmas,
                events,
                consumer,
                observer);
            if (translation.is_err()) {
                return Err(rstd::into<ToolchainError>(rstd::move(translation).unwrap_err()));
            }
            translation->header_inputs = events.take_headers();
            auto parsed                = consumer.finish(*translation);
            if (parsed.is_err()) {
                return Err(rstd::into<ToolchainError>(rstd::move(parsed).unwrap_err()));
            }
            return Ok(frontend::UncachedFrontendAnalysis {
                .result           = rstd::move(parsed).unwrap(),
                .include_lookups  = includes.take_dependencies(),
                .embed_lookups    = embeds.take_dependencies(),
                .source_snapshots = rstd::move(translation->source_snapshots),
            });
        }
        auto identifiers = cpp::CppIdentifierTokenMatcher {};
        auto consumer    = frontend::parser::ModuleDependencyConsumer::make();
        auto translation = preprocessor::preprocess_with_embeds_to(
            preprocessor::PreprocessRequest {
                .source                   = PathBuf::from(source),
                .environment_identity     = input.environment->identity.clone(),
                .retain_active_comments   = false,
                .collect_source_snapshots = collect_source_snapshots,
            },
            frontend_service,
            includes,
            embeds,
            builtins,
            *input.external_macros,
            identifiers,
            pragmas,
            events,
            consumer,
            observer);
        if (translation.is_err()) {
            return Err(rstd::into<ToolchainError>(rstd::move(translation).unwrap_err()));
        }
        translation->header_inputs = events.take_headers();
        auto parsed                = consumer.finish(*translation);
        if (parsed.is_err()) {
            return Err(rstd::into<ToolchainError>(rstd::move(parsed).unwrap_err()));
        }
        return Ok(frontend::UncachedFrontendAnalysis {
            .result           = rstd::move(parsed).unwrap(),
            .include_lookups  = includes.take_dependencies(),
            .embed_lookups    = embeds.take_dependencies(),
            .source_snapshots = rstd::move(translation->source_snapshots),
        });
    }

private:
    auto append_source_overlay(Vec<String>& command, const Option<PathBuf>& overlay) const
        -> ToolchainResult<empty>;

    auto prepare_scan_input_with_catalog(const cpp::CompileContext&           compile_context,
                                         toolchain::SharedPackageMacroCatalog external_macros,
                                         cpp::CppSourceDialect                cpp_dialect,
                                         ref<rstd::path::Path> working_directory) const
        -> ToolchainResult<toolchain::PreparedScanInput>;

public:
    auto set_preprocessor_plugin(const ResolvedCompilerPluginUsage& usage) -> void;

    auto attach_compile_plugin(CompileInvocation&                 invocation,
                               const ResolvedCompilerPluginUsage& usage) const
        -> ToolchainResult<empty>;

    static auto attach_plugin_output(CompileInvocation&    invocation,
                                     ref<str>              plugin,
                                     ref<str>              name,
                                     ref<str>              version,
                                     ref<rstd::path::Path> path) -> ToolchainResult<empty>;

    static auto append_plugin_arguments(Vec<String>&                       arguments,
                                        const ResolvedCompilerPluginUsage& usage)
        -> ToolchainResult<empty>;

    static auto analysis_arguments(const CompileInvocation& invocation) -> Vec<String>;

    static auto prepare_frontend_plugin(const CompileInvocation& invocation,
                                        ref<rstd::path::Path>    source,
                                        ref<str> action) -> FrontendPluginInvocation;

    auto prepare_frontend_plugin(const cpp::CompileContext&                compile_context,
                                 ref<rstd::path::Path>                     source,
                                 ref<rstd::path::Path>                     working_directory,
                                 const Vec<cpp::ModuleArtifactDependency>& module_dependencies,
                                 ref<rstd::path::Path>                     plugin,
                                 ref<str>                                  plugin_name,
                                 const Vec<String>&                        plugin_arguments,
                                 ref<str>                                  action,
                                 const Option<PathBuf>& source_overlay = None()) const
        -> ToolchainResult<FrontendPluginInvocation>;

    auto execute_frontend_plugin(const FrontendPluginInvocation& invocation) const
        -> ToolchainResult<rstd::time::Duration>;

    auto prepare_compile(
        const cpp::PreparedUnit&                  prepared,
        const cpp::ScanResult&                    scan_result,
        const Vec<cpp::ModuleArtifactDependency>& module_dependencies,
        cpp::CppCompileDisposition disposition = cpp::CppCompileDisposition::ObjectOnly) const
        -> ToolchainResult<CompileInvocation>;

    auto compile_executor() const noexcept -> ClangCompileExecutor {
        return ClangCompileExecutor(environment_);
    }

    auto execute_compile_capture(const CompileInvocation& invocation) const
        -> ToolchainResult<CompileCommandResult> {
        return compile_executor().execute(invocation);
    }

    auto prepare_archive(ref<rstd::path::Path> output_path,
                         const Vec<PathBuf>&   objects,
                         ref<rstd::path::Path> working_directory) const
        -> ToolchainResult<ArchiveInvocation>;

    auto execute_archive(const ArchiveInvocation& invocation) const
        -> ToolchainResult<rstd::time::Duration>;

    auto link_executable(ref<rstd::path::Path>              output_path,
                         const Vec<PathBuf>&                objects,
                         const Vec<ResolvedLinkInput>&      inputs,
                         const LinkTargetContext&           context,
                         const Option<lito::manifest::Lto>& lto,
                         const lito::link::Requirements&    link_requirements,
                         const Vec<String>&                 linker_options,
                         ref<rstd::path::Path>              working_directory,
                         ClangLinkInvocation*               invocation = nullptr) const
        -> ToolchainResult<rstd::time::Duration>;

    auto link_shared_library(ref<rstd::path::Path>              output_path,
                             const Vec<PathBuf>&                objects,
                             const Vec<ResolvedLinkInput>&      inputs,
                             LinkTargetContext                  context,
                             const Option<lito::manifest::Lto>& lto,
                             const lito::link::Requirements&    link_requirements,
                             const Vec<String>&                 linker_options,
                             ref<rstd::path::Path>              working_directory,
                             ClangLinkInvocation*               invocation = nullptr) const
        -> ToolchainResult<rstd::time::Duration>;

    auto link_loadable_module(ref<rstd::path::Path>              output_path,
                              const Vec<PathBuf>&                objects,
                              const Vec<ResolvedLinkInput>&      inputs,
                              LinkTargetContext                  context,
                              const Option<lito::manifest::Lto>& lto,
                              const lito::link::Requirements&    link_requirements,
                              const Vec<String>&                 linker_options,
                              ref<rstd::path::Path>              working_directory) const
        -> ToolchainResult<rstd::time::Duration>;

    auto link_elf_shared_library(const ElfSharedLibraryLinkRequest& request) const
        -> ToolchainResult<ElfSharedLibraryArtifact>;

    auto strip_artifact(ref<rstd::path::Path>     output_path,
                        ref<rstd::path::Path>     stripper,
                        lito::artifact::StripMode mode,
                        ref<rstd::path::Path>     working_directory) const
        -> ToolchainResult<rstd::time::Duration>;

private:
    static constexpr auto standard_library_manifest_name(lito::config::StandardLibrary family)
        -> ref<str> {
        return family == lito::config::StandardLibrary::Libcxx ? "libc++.modules.json"_str
                                                               : "libstdc++.modules.json"_str;
    }

    auto query_standard_library_file(ref<str>                      name,
                                     ref<str>                      stdlib_option,
                                     ref<str>                      target,
                                     const cpp::CppCompileOptions& options) const
        -> ToolchainResult<String>;

    ClangToolchain(PathBuf                       compiler,
                   PathBuf                       c_compiler,
                   LinkerIdentity                linker_identity,
                   ArchiverIdentity              archiver_identity,
                   PathBuf                       resource_dir,
                   PathBuf                       c_resource_dir,
                   PathBuf                       runtime_resource_dir,
                   CompilerIdentity              identity,
                   TargetInfo                    compiler_default,
                   CompileTarget                 compile_target,
                   ClangSupportedTargets         supported_targets,
                   cpp::BmiFormatIdentity        format,
                   cpp::CppToolchainCapabilities capabilities,
                   cpp::CppArgumentParser        argument_parser,
                   ResolvedProcessEnvironment    environment)
        : compiler_(rstd::move(compiler)),
          c_compiler_(rstd::move(c_compiler)),
          linker_identity_(rstd::move(linker_identity)),
          archiver_identity_(rstd::move(archiver_identity)),
          resource_dir_(rstd::move(resource_dir)),
          c_resource_dir_(rstd::move(c_resource_dir)),
          runtime_resource_dir_(rstd::move(runtime_resource_dir)),
          compiler_identity_(rstd::move(identity)),
          compiler_default_(rstd::move(compiler_default)),
          compile_target_(rstd::move(compile_target)),
          supported_targets_(rstd::move(supported_targets)),
          bmi_format_(rstd::move(format)),
          capabilities_(capabilities),
          argument_parser_(rstd::move(argument_parser)),
          environment_(rstd::move(environment)) {}

    auto environment_for(const cpp::CompileContext&      compile_context,
                         ref<rstd::path::Path>           working_directory,
                         toolchain::PreprocessorLanguage language) const
        -> ToolchainResult<toolchain::SharedPreprocessorEnvironment>;

    auto make_builtin_context(const cpp::CompileContext&      context,
                              toolchain::PreprocessorLanguage language) const
        -> ToolchainResult<ClangBuiltinContext>;

    auto append_compile_context(Vec<String>&               command,
                                const cpp::CompileContext& context,
                                bool semantic_only) const -> ToolchainResult<empty>;

    PathBuf                                                       compiler_;
    PathBuf                                                       c_compiler_;
    LinkerIdentity                                                linker_identity_;
    ArchiverIdentity                                              archiver_identity_;
    PathBuf                                                       resource_dir_;
    PathBuf                                                       c_resource_dir_;
    PathBuf                                                       runtime_resource_dir_;
    CompilerIdentity                                              compiler_identity_;
    TargetInfo                                                    compiler_default_;
    CompileTarget                                                 compile_target_;
    ClangSupportedTargets                                         supported_targets_;
    cpp::BmiFormatIdentity                                        bmi_format_;
    cpp::CppToolchainCapabilities                                 capabilities_;
    cpp::CppArgumentParser                                        argument_parser_;
    ResolvedProcessEnvironment                                    environment_;
    Option<ResolvedCompilerPluginUsage>                           preprocessor_plugin_;
    mutable ToolchainStatistics                                   toolchain_statistics_;
    mutable Vec<toolchain::SharedClangBuiltinEnvironmentSnapshot> builtin_environment_snapshots_;
    mutable Vec<toolchain::SharedPreprocessorEnvironment>         preprocessor_environments_;
};

} // namespace lito
