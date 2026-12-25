module;
#include <rstd/enum.hpp>

export module lito.cpp:package.spec;

import rstd;
import lito.core;
import :bmi.artifact;
import :build.profile;
import :compiler.option;
import :package.target;
import :package.metadata;
import :usage;
import :c.compiler;

using namespace rstd::prelude;

export namespace lito::cpp
{

using TargetId = usize;

struct TargetSpec {
    lito::package::PackageTargetId     id;
    String                             package_source_identity;
    ArtifactKind                       artifact_kind { ArtifactKind::StaticLibrary };
    lito::manifest::PackageLanguage    language { lito::manifest::PackageLanguage::Cpp };
    String                             artifact_name;
    bool                               link_stdlib { true };
    bool                               host_tool { false };
    String                             archive_stem;
    Option<String>                     module_affiliation;
    PathBuf                            root;
    PathBuf                            source_root;
    Vec<TargetSource>                  sources;
    Vec<DependencySpec>                dependencies;
    Vec<HostToolDependencySpec>        host_tool_dependencies;
    Vec<CompilerPluginDependencySpec>  plugin_dependencies;
    Vec<ProcMacroDependencySpec>       proc_macro_dependencies;
    Vec<ResolvedExternalDependency>    external_dependencies;
    Vec<GeneratedArtifactContribution> generated_artifacts;
    UsageRequirements                  usage;
    SourceOptions                      source_options;
    Vec<ResolvedCompileTestCase>       compile_tests;
    Option<AttachmentTarget>           attachment;
    PackageCompileMetadata             compile_metadata;
};

struct PackageSpec {
    String                              name;
    PathBuf                             root;
    PathBuf                             manifest_path;
    String                              default_profile;
    Vec<lito::package::PackageTargetId> default_targets;
    lito::config::ToolchainSpec         toolchain;
    Vec<ProfileSpec>                    profiles;
    Vec<TargetSpec>                     targets;
};

class LanguageCompileContext : public Clone::Members<LanguageCompileContext> {
    RSTD_ENUM_DEFAULT(
        LanguageCompileContext,
        (Cpp),
        (C, (lito::c::CCompileOptions options; lito::c::CPublicRequirements public_requirements;)),
        (Cpp,
         (BmiRequest bmi; CppCompileOptions options; CppPublicRequirements public_requirements;)))

public:
    auto clone() const -> LanguageCompileContext {
        RSTD_MATCH(*this) {
            RSTD_CASE(C, options, public_requirements) {
                return C(options.clone(), public_requirements.clone());
            }
            RSTD_CASE(Cpp, bmi, options, public_requirements) {
                return Cpp(bmi, as<Clone>(options).clone(), as<Clone>(public_requirements).clone());
            }
        }
        __builtin_unreachable();
    }
};

struct CSourceCompileContext : Clone::Members<CSourceCompileContext> {
    lito::c::CCompileOptions     options;
    lito::c::CPublicRequirements public_requirements;

    auto clone() const -> CSourceCompileContext {
        return CSourceCompileContext {
            .options             = options.clone(),
            .public_requirements = public_requirements.clone(),
        };
    }
};

struct CompileContext {
    String                        id;
    String                        scan_id;
    String                        standard_library_id;
    String                        attachment_prefix;
    LanguageCompileContext        language;
    Option<CSourceCompileContext> c_source;
    Vec<String>                   external_identities;
    bool                          accepts_build_plugin { true };

    auto allows_build_plugin() const noexcept -> bool {
        return accepts_build_plugin && language.is_Cpp();
    }

    auto standard_library_identity() const noexcept -> ref<str> {
        return standard_library_id.is_empty() ? id.as_str() : standard_library_id.as_str();
    }

    auto for_standard_library() const -> CompileContext;

    auto clone() const -> CompileContext {
        return CompileContext {
            .id                   = id.clone(),
            .scan_id              = scan_id.clone(),
            .standard_library_id  = standard_library_id.clone(),
            .attachment_prefix    = attachment_prefix.clone(),
            .language             = as<Clone>(language).clone(),
            .c_source             = as<Clone>(c_source).clone(),
            .external_identities  = as<Clone>(external_identities).clone(),
            .accepts_build_plugin = accepts_build_plugin,
        };
    }
};

struct PreprocessorProjection {
    Vec<String> quote_include_directories;
    Vec<String> user_include_directories;
    Vec<String> system_include_directories;
    Vec<String> after_include_directories;
    Vec<String> framework_include_directories;
    Vec<String> definitions;
    Vec<String> undefinitions;
    String      identity;
};

constexpr auto compile_language(const CompileContext& context) noexcept
    -> lito::manifest::PackageLanguage {
    return context.language.is_C() ? lito::manifest::PackageLanguage::C
                                   : lito::manifest::PackageLanguage::Cpp;
}

auto common_compile_options(const CompileContext& context) noexcept
    -> const lito::compiler::CommonCompileOptions& {
    return context.language.is_C() ? context.language.as_C().options.common
                                   : context.language.as_Cpp().options.common;
}

} // namespace lito::cpp
