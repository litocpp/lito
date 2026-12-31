module;
#include <rstd/macro.hpp>

module lito.toolchain.clang;

import :toolchain;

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

namespace lito
{

namespace
{

auto append_include_directories(Vec<String>&                           command,
                                const Vec<compiler::IncludeDirectory>& directories)
    -> ToolchainResult<empty> {
    for (const auto& include : directories) {
        toolchain::command::push_option(command,
                                        toolchain::clang_options::include_directory(include.kind));
        rstd_try(toolchain::command::push_path(command, include.path.as_path()));
    }
    return Ok(empty {});
}

auto uses_default_cpp_includes(const cpp::CppCompileOptions& options) -> bool {
    for (const auto& mode : options.language.modes) {
        if (mode.family.as_str() == toolchain::clang_options::STANDARD_CPP_INCLUDES) return false;
    }
    return true;
}

auto has_native_executable_header(ref<rstd::path::Path> path) -> bool {
    auto opened = rstd::fs::File::open(path);
    if (opened.is_err()) return false;
    auto header = array<u8, 4> {};
    if (rstd::io::read_exact(*opened, header.as_mut_slice()).is_err()) return false;
#if defined(_WIN32)
    return header[usize(0)] == u8('M') && header[usize(1)] == u8('Z');
#else
    auto matches = [&](u8 a, u8 b, u8 c, u8 d) {
        return header[usize(0)] == a && header[usize(1)] == b && header[usize(2)] == c &&
               header[usize(3)] == d;
    };
#if defined(__APPLE__)
    return matches(u8(0xcf), u8(0xfa), u8(0xed), u8(0xfe)) ||
           matches(u8(0xfe), u8(0xed), u8(0xfa), u8(0xcf)) ||
           matches(u8(0xca), u8(0xfe), u8(0xba), u8(0xbe)) ||
           matches(u8(0xca), u8(0xfe), u8(0xba), u8(0xbf));
#else
    return matches(u8(0x7f), u8('E'), u8('L'), u8('F'));
#endif
#endif
}

auto printed_cc1_executable(ref<str> output) -> Option<String> {
    auto suffix = output.find("\" \"-cc1\" "_str);
    if (suffix.is_none()) return None();
    auto before = output.split_at(*suffix).get<0>();
    auto line   = before.rsplit_once("\n"_str);
    auto quoted = line.is_some() ? line->get<1>() : before;
    while (auto remaining = quoted.strip_prefix(" "_str)) quoted = *remaining;
    auto encoded = quoted.strip_prefix("\""_str);
    if (encoded.is_none() || encoded->is_empty()) return None();
    auto bytes = encoded->as_bytes();
    auto path  = Vec<u8>::with_capacity(bytes.len());
    for (usize index {}; index < bytes.len(); ++index) {
        auto byte = bytes[index];
        if (byte == u8('\\')) {
            if (++index == bytes.len()) return None();
            byte = bytes[index];
            if (byte != u8('\\') && byte != u8('"')) return None();
        } else if (byte == u8('"')) {
            return None();
        }
        path.push(rstd::move(byte));
    }
    return String::from_utf8(rstd::move(path)).ok();
}

auto verifies_compiler_driver(ref<rstd::path::Path>             path,
                              const rstd::fs::Metadata&         metadata,
                              const ResolvedProcessEnvironment& environment) -> bool {
    if (! has_native_executable_header(path)) return false;
    auto command = Vec<String>::make();
    if (toolchain::command::push_path(command, path).is_err()) return false;
    toolchain::command::push_option(command, toolchain::clang_options::PRINT_COMMAND);
    toolchain::command::push_option(command, toolchain::clang_options::SYNTAX_ONLY);
    toolchain::command::push_option(command, toolchain::clang_options::LANGUAGE);
    toolchain::command::push_option(command, toolchain::clang_options::C_SOURCE);
    toolchain::command::push_option(command, toolchain::clang_options::STANDARD_INPUT);
    auto driver = run_command(command, environment);
    if (driver.is_err() || driver->exit_code != i32 {}) return false;
    auto executable = printed_cc1_executable(driver->standard_error.as_str());
    if (executable.is_none()) return false;
    auto reported = PathBuf::from(executable->as_str());
    if (! reported.as_path().is_absolute()) return false;
    auto compiler = rstd::fs::canonicalize(path);
    auto physical = rstd::fs::canonicalize(reported.as_path());
    if (compiler.is_err() || physical.is_err()) return false;
    if (physical->as_path() == compiler->as_path()) return true;
    auto reported_metadata = rstd::fs::metadata(physical->as_path());
    return reported_metadata.is_ok() && metadata.ino() != u64 {} &&
           metadata.dev() == reported_metadata->dev() && metadata.ino() == reported_metadata->ino();
}

auto push_linker_value(Vec<String>& command, ref<str> option, ref<str> value) -> void {
    toolchain::command::push_option(command, toolchain::clang_options::LINKER_ARGUMENT);
    toolchain::command::push_option(command, option);
    toolchain::command::push_option(command, toolchain::clang_options::LINKER_ARGUMENT);
    toolchain::command::push_option(command, value);
}

} // namespace

auto ClangToolchain::create(const lito::config::ToolchainSpec& specification)
    -> ToolchainResult<ClangToolchain> {
    auto environment = ResolvedProcessEnvironment::resolve(ProcessEnvironmentSpec {});
    if (environment.is_err()) {
        return Err(rstd::into<ToolchainError>(rstd::move(environment).unwrap_err()));
    }
    return create(specification, lito::config::StandardLibrarySelection::Auto, *environment);
}

auto ClangToolchain::create(const lito::config::ToolchainSpec& specification,
                            const ResolvedProcessEnvironment&  environment)
    -> ToolchainResult<ClangToolchain> {
    return create(specification, lito::config::StandardLibrarySelection::Auto, environment);
}

auto ClangToolchain::create(const lito::config::ToolchainSpec&     specification,
                            lito::config::StandardLibrarySelection standard_library,
                            const ResolvedProcessEnvironment&      environment)
    -> ToolchainResult<ClangToolchain> {
    return create_impl(specification, standard_library, environment, nullptr);
}

auto ClangToolchain::create_for_target(const lito::config::ToolchainSpec&     specification,
                                       lito::config::StandardLibrarySelection standard_library,
                                       const TargetInfo&                      target,
                                       const ResolvedProcessEnvironment&      environment)
    -> ToolchainResult<ClangToolchain> {
    return create_impl(specification, standard_library, environment, rstd::addressof(target));
}

auto ClangToolchain::create_impl(const lito::config::ToolchainSpec&     specification,
                                 lito::config::StandardLibrarySelection standard_library,
                                 const ResolvedProcessEnvironment&      environment,
                                 const TargetInfo*                      requested_target)
    -> ToolchainResult<ClangToolchain> {
    auto argument_parser = make_clang_cpp_argument_parser();
    if (argument_parser.is_err()) {
        return Err(ToolchainError::Cpp(rstd::move(argument_parser).unwrap_err()));
    }
    const auto resolve = [&](ref<rstd::path::Path> requested,
                             ref<str>              description) -> ToolchainResult<PathBuf> {
        auto located = environment.locate_executable(requested, description);
        if (located.is_err()) {
            return Err(rstd::into<ToolchainError>(rstd::move(located).unwrap_err()));
        }
        if (located->is_none()) {
            return Err(ToolchainError::Message(rstd::format(
                "cannot resolve {} '{}' from effective PATH", description, requested)));
        }
        return Ok(rstd::move(located).unwrap().unwrap());
    };
    auto target_resolution =
        resolve_clang_target(specification, standard_library, requested_target, environment);
    if (target_resolution.is_err()) {
        return Err(rstd::move(target_resolution).unwrap_err());
    }
    auto target_facts          = rstd::move(target_resolution).unwrap();
    auto configured_c_compiler = resolve(specification.cc.as_path(), "clang"_str);
    auto configured_archiver   = resolve(specification.ar.as_path(), "llvm-ar"_str);
    if (configured_c_compiler.is_err()) {
        return Err(rstd::move(configured_c_compiler).unwrap_err());
    }
    if (configured_archiver.is_err()) {
        return Err(rstd::move(configured_archiver).unwrap_err());
    }
    auto compiler_path     = rstd::move(target_facts.compiler);
    auto compiler_default  = Some(rstd::move(target_facts.compiler_default));
    auto c_compiler_path   = rstd::move(configured_c_compiler).unwrap();
    auto archiver_path     = rstd::move(configured_archiver).unwrap();
    auto compile_target    = Some(rstd::move(target_facts.target));
    auto supported_targets = Some(rstd::move(target_facts.supported_targets));

    auto compiler_command   = Vec<String>::make();
    auto c_compiler_command = Vec<String>::make();
    auto resource_command   = Vec<String>::make();
    auto c_resource_command = Vec<String>::make();
    auto help_command       = Vec<String>::make();
    auto pushed = toolchain::command::push_path(compiler_command, compiler_path.as_path());
    if (pushed.is_err()) return Err(rstd::move(pushed).unwrap_err());
    toolchain::command::push_option(compiler_command, toolchain::clang_options::VERSION);
    pushed = toolchain::command::push_path(c_compiler_command, c_compiler_path.as_path());
    if (pushed.is_err()) return Err(rstd::move(pushed).unwrap_err());
    toolchain::command::push_option(c_compiler_command, toolchain::clang_options::VERSION);
    pushed = toolchain::command::push_path(resource_command, compiler_path.as_path());
    if (pushed.is_err()) return Err(rstd::move(pushed).unwrap_err());
    toolchain::command::push_option(resource_command, toolchain::clang_options::PRINT_RESOURCE_DIR);
    pushed = toolchain::command::push_path(c_resource_command, c_compiler_path.as_path());
    if (pushed.is_err()) return Err(rstd::move(pushed).unwrap_err());
    toolchain::command::push_option(c_resource_command,
                                    toolchain::clang_options::PRINT_RESOURCE_DIR);
    pushed = toolchain::command::push_path(help_command, compiler_path.as_path());
    if (pushed.is_err()) return Err(rstd::move(pushed).unwrap_err());
    toolchain::command::push_option(help_command, toolchain::clang_options::HELP);

    auto compiler_version = toolchain::command::tool_output(
        rstd::move(compiler_command), "clang++ --version"_str, environment);
    auto c_compiler_version = toolchain::command::tool_output(
        rstd::move(c_compiler_command), "clang --version"_str, environment);
    auto archiver_identity = probe_archiver(archiver_path.as_path(), environment);
    auto resource          = toolchain::command::tool_output(
        rstd::move(resource_command), "clang++ resource query"_str, environment);
    auto c_resource = toolchain::command::tool_output(
        rstd::move(c_resource_command), "clang resource query"_str, environment);
    auto help = toolchain::command::tool_output(
        rstd::move(help_command), "clang++ help query"_str, environment);
    if (compiler_version.is_err()) return Err(rstd::move(compiler_version).unwrap_err());
    if (c_compiler_version.is_err()) {
        return Err(rstd::move(c_compiler_version).unwrap_err());
    }
    if (archiver_identity.is_err()) return Err(rstd::move(archiver_identity).unwrap_err());
    if (resource.is_err()) return Err(rstd::move(resource).unwrap_err());
    if (c_resource.is_err()) return Err(rstd::move(c_resource).unwrap_err());
    if (help.is_err()) return Err(rstd::move(help).unwrap_err());
    if (! compiler_version->as_str().contains("clang version"_str)) {
        return Err(ToolchainError::Message("configured compiler is not clang++"_Str));
    }
    if (! c_compiler_version->as_str().contains("clang version"_str)) {
        return Err(ToolchainError::Message("configured C compiler is not clang"_Str));
    }

    auto linker_path = Option<PathBuf> {};
    if (lito::config::is_llvm_distribution_tool(specification.ld_origin)) {
        auto directory = specification.ld.as_path().parent();
        auto name      = lld_executable_name(compile_target->info);
        auto requested = PathBuf::from(name);
        if (directory.is_none())
            return Err(ToolchainError::Message("LLVM linker directory is missing"_Str));
        auto located = environment.locate_executable_in_directory(
            *directory, requested.as_path(), "LLVM linker"_str);
        if (located.is_err())
            return Err(rstd::into<ToolchainError>(rstd::move(located).unwrap_err()));
        linker_path = rstd::move(located).unwrap();
        if (linker_path.is_none())
            return Err(ToolchainError::Message(
                rstd::format("LLVM toolchain is missing '{}' for target '{}' in '{}'",
                             name,
                             compile_target->info.triple.as_str(),
                             *directory)));
    } else if (specification.ld.as_path().is_absolute()) {
        auto configured_linker = resolve(specification.ld.as_path(), "linker"_str);
        if (configured_linker.is_err()) {
            return Err(rstd::move(configured_linker).unwrap_err());
        }
        linker_path = Some(rstd::move(configured_linker).unwrap());
    } else {
        auto configured_name = specification.ld.as_path().to_str();
        if (configured_name.is_none() || *configured_name != "lld"_str) {
            return Err(ToolchainError::Message(
                "configured linker must be 'lld' or an absolute path to LLD"_Str));
        }
        auto                        linker_name = lld_executable_name(compile_target->info);
        auto                        requested   = PathBuf::from(linker_name);
        const ref<rstd::path::Path> compilers[] = { compiler_path.as_path(),
                                                    c_compiler_path.as_path() };
        auto located = environment.locate_executable(requested.as_path(), "LLD linker"_str);
        if (located.is_err()) {
            return Err(rstd::into<ToolchainError>(rstd::move(located).unwrap_err()));
        }
        linker_path = rstd::move(located).unwrap();
        if (linker_path.is_none()) {
            for (auto compiler : compilers) {
                auto parent = compiler.parent();
                if (parent.is_none()) continue;
                located = environment.locate_executable_in_directory(
                    *parent, requested.as_path(), "LLD linker"_str);
                if (located.is_err()) {
                    return Err(rstd::into<ToolchainError>(rstd::move(located).unwrap_err()));
                }
                if (located->is_some()) {
                    linker_path = rstd::move(located).unwrap();
                    break;
                }
            }
        }
        if (linker_path.is_none()) {
            auto       searched         = String::make();
            const auto append_directory = [&](ref<rstd::path::Path> directory) {
                if (! searched.is_empty()) searched.push_str(", "_str);
                searched.push_str(rstd::format("'{}'", directory).as_str());
            };
            for (const auto& directory : environment.search_directories()) {
                append_directory(directory.as_path());
            }
            for (auto compiler : compilers) {
                auto parent = compiler.parent();
                if (parent.is_some()) append_directory(*parent);
            }
            return Err(ToolchainError::Message(rstd::format(
                "cannot resolve LLD frontend '{}' for target '{}' (architecture '{}', standard "
                "library '{}'); searched {}",
                linker_name,
                compile_target->info.triple.as_str(),
                architecture_name(compile_target->info.architecture),
                lito::config::standard_library_name(compile_target->standard_library),
                searched.is_empty() ? "<no directories>"_str : searched.as_str())));
        }
    }
    auto linker_identity = probe_linker(linker_path->as_path(), environment);
    if (linker_identity.is_err()) return Err(rstd::move(linker_identity).unwrap_err());
    if (linker_identity->family != LinkerFamily::Lld) {
        return Err(ToolchainError::Message(
            rstd::format("configured linker '{}' is unsupported; expected LLD, got {}",
                         linker_identity->executable.as_path(),
                         linker_family_name(linker_identity->family))));
    }

    auto resource_path = PathBuf::from(resource->as_str());
    auto canonical_resource =
        toolchain::command::resolve_path(resource_path.as_path(), "Clang resource directory"_str);
    if (canonical_resource.is_err()) {
        return Err(rstd::move(canonical_resource).unwrap_err());
    }
    auto c_resource_path      = PathBuf::from(c_resource->as_str());
    auto canonical_c_resource = toolchain::command::resolve_path(c_resource_path.as_path(),
                                                                 "Clang C resource directory"_str);
    if (canonical_c_resource.is_err()) {
        return Err(rstd::move(canonical_c_resource).unwrap_err());
    }

    auto resolved_resource   = rstd::move(canonical_resource).unwrap();
    auto resolved_c_resource = rstd::move(canonical_c_resource).unwrap();
    auto runtime_resource    = resolved_resource.clone();
    if (specification.runtime_resource_directory.is_some()) {
        auto resolved =
            toolchain::command::resolve_path(specification.runtime_resource_directory->as_path(),
                                             "target runtime resource directory"_str);
        if (resolved.is_err()) return Err(rstd::move(resolved).unwrap_err());
        runtime_resource = rstd::move(resolved).unwrap();
    }
    auto compiler_metadata = rstd::fs::metadata(compiler_path.as_path());
    if (compiler_metadata.is_err()) {
        return Err(ToolchainError::Io("inspect compiler"_Str,
                                      compiler_path.clone(),
                                      rstd::move(compiler_metadata).unwrap_err()));
    }
    auto modified = compiler_metadata->modified();
    if (modified.is_err()) {
        return Err(ToolchainError::Io("read compiler modification time"_Str,
                                      compiler_path.clone(),
                                      rstd::move(modified).unwrap_err()));
    }
    auto c_compiler_metadata = rstd::fs::metadata(c_compiler_path.as_path());
    if (c_compiler_metadata.is_err()) {
        return Err(ToolchainError::Io("inspect C compiler"_Str,
                                      c_compiler_path.clone(),
                                      rstd::move(c_compiler_metadata).unwrap_err()));
    }
    auto c_modified = c_compiler_metadata->modified();
    if (c_modified.is_err()) {
        return Err(ToolchainError::Io("read C compiler modification time"_Str,
                                      c_compiler_path.clone(),
                                      rstd::move(c_modified).unwrap_err()));
    }
    auto timestamp       = modified->as_unix_time();
    auto c_timestamp     = c_modified->as_unix_time();
    auto compiler_text   = compiler_path.as_path().to_str();
    auto c_compiler_text = c_compiler_path.as_path().to_str();
    auto resource_text   = resolved_resource.as_path().to_str();
    auto c_resource_text = resolved_c_resource.as_path().to_str();
    if (compiler_text.is_none() || c_compiler_text.is_none() || resource_text.is_none() ||
        c_resource_text.is_none()) {
        return Err(
            ToolchainError::Message("Clang compiler or resource path is not valid UTF-8"_Str));
    }
    auto build_identity =
        rstd::format("lito-clang-build-v6\n"
                     "cxx:{}\n{}\n{}:{}:{}\n"
                     "cc:{}\n{}\n{}:{}:{}\n"
                     "supported-targets:{}\n"
                     "target:{}\ntarget-source:{}\nstdlib:{}\nresource:{}\nc-resource:{}\n"
                     "source-date-epoch:{}",
                     *compiler_text,
                     compiler_version->as_str(),
                     compiler_metadata->size(),
                     timestamp.seconds,
                     timestamp.nanoseconds,
                     *c_compiler_text,
                     c_compiler_version->as_str(),
                     c_compiler_metadata->size(),
                     c_timestamp.seconds,
                     c_timestamp.nanoseconds,
                     supported_targets->identity(),
                     compile_target->info.triple.as_str(),
                     compile_target_source_name(compile_target->source),
                     lito::config::standard_library_name(compile_target->standard_library),
                     *resource_text,
                     *c_resource_text,
                     environment.source_date_epoch().to_string_lossy().as_str());
    if (specification.runtime_resource_directory.is_some())
        build_identity.push_str(
            rstd::format("\nruntime-resource:{}", runtime_resource.as_path()).as_str());
    auto identity = CompilerIdentity {
        .path                   = compiler_path.clone(),
        .version                = rstd::move(compiler_version).unwrap(),
        .c_path                 = c_compiler_path.clone(),
        .c_version              = rstd::move(c_compiler_version).unwrap(),
        .target                 = compile_target->info.triple.clone(),
        .resource_directory     = resolved_resource.clone(),
        .c_resource_directory   = resolved_c_resource.clone(),
        .build_identity         = build_identity.clone(),
        .size                   = compiler_metadata->size(),
        .modified_seconds       = timestamp.seconds,
        .modified_nanoseconds   = timestamp.nanoseconds,
        .c_size                 = c_compiler_metadata->size(),
        .c_modified_seconds     = c_timestamp.seconds,
        .c_modified_nanoseconds = c_timestamp.nanoseconds,
        .verified_driver =
            verifies_compiler_driver(compiler_path.as_path(), *compiler_metadata, environment),
        .c_verified_driver =
            verifies_compiler_driver(c_compiler_path.as_path(), *c_compiler_metadata, environment),
    };
    auto capabilities = cpp::CppToolchainCapabilities {
        .one_phase_bmi        = help->as_str().contains("-fmodule-output"_str),
        .exact_module_mapping = help->as_str().contains("-fmodule-file"_str),
        .reduced_bmi          = help->as_str().contains("-fmodules-reduced-bmi"_str),
        .full_bmi_precompile  = help->as_str().contains("--precompile "_str),
        .reduced_bmi_precompile =
            help->as_str().contains(toolchain::clang_options::PRECOMPILE_REDUCED_BMI),
        .source_embedding  = help->as_str().contains("-fmodules-embed-all-files"_str),
        .non_cascading_bmi = identity.verified_driver &&
                             (identity.version.as_str().starts_with("clang version 22."_str) ||
                              identity.version.as_str().starts_with("clang version 23."_str)),
    };
    if (! capabilities.one_phase_bmi || ! capabilities.exact_module_mapping ||
        ! capabilities.reduced_bmi) {
        return Err(ToolchainError::Message("configured Clang lacks required reduced BMI, one-phase "
                                           "BMI, or exact module mapping "
                                           "support"_Str));
    }
    auto format = cpp::BmiFormatIdentity {
        .family               = "clang"_Str,
        .compiler_build       = rstd::move(build_identity),
        .target               = identity.target.clone(),
        .resource_environment = String::make(*resource_text),
    };

    return Ok(ClangToolchain { rstd::move(compiler_path),
                               rstd::move(c_compiler_path),
                               rstd::move(linker_identity).unwrap(),
                               rstd::move(archiver_identity).unwrap(),
                               rstd::move(resolved_resource),
                               rstd::move(resolved_c_resource),
                               rstd::move(runtime_resource),
                               rstd::move(identity),
                               rstd::move(compiler_default).unwrap(),
                               rstd::move(compile_target).unwrap(),
                               rstd::move(supported_targets).unwrap(),
                               rstd::move(format),
                               capabilities,
                               rstd::move(argument_parser).unwrap(),
                               environment.clone() });
}

auto ClangToolchain::bmi_format(const BuildPlatform& platform) const -> cpp::BmiFormatIdentity {
    auto result   = bmi_format_.clone();
    result.target = platform.effective_target.triple.clone();
    if (platform.sdk_identity.is_some()) {
        result.resource_environment.push_str("\nsdk-identity="_str);
        result.resource_environment.push_str(platform.sdk_identity->as_str());
    }
    return result;
}

auto ClangToolchain::prepare_target_cxx_support(cpp::CppCompileOptions& options,
                                                ref<rstd::path::Path>   generated_root) const
    -> ToolchainResult<empty> {
    const auto& target   = compile_target_.info;
    const auto bare_wasm = target.architecture == Architecture::Wasm32 &&
                           target.operating_system == "unknown"_str && target.environment.is_none();
    if (! bare_wasm) return Ok(empty {});
    if (options.abi.standard_library != lito::config::StandardLibrary::Libcxx) {
        return Err(ToolchainError::Message(rstd::format(
            "bare WebAssembly target '{}' requires libc++ headers", target.triple.as_str())));
    }
    auto compiler_directory = compiler_.as_path().parent();
    if (compiler_directory.is_none()) {
        return Err(ToolchainError::Message(rstd::format(
            "Clang compiler '{}' has no installation directory", compiler_.as_path())));
    }
    auto include_requested =
        PathBuf::from(*compiler_directory).join(PathBuf::from("../include/c++/v1"_str).as_path());
    auto include_directory = rstd::fs::canonicalize(include_requested.as_path());
    if (include_directory.is_err()) {
        return Err(ToolchainError::Io("resolve freestanding libc++ headers"_Str,
                                      rstd::move(include_requested),
                                      rstd::move(include_directory).unwrap_err()));
    }
    auto version_header = include_directory->join(PathBuf::from("version"_str).as_path());
    auto inspected      = rstd::fs::symlink_metadata(version_header.as_path());
    if (inspected.is_err()) {
        return Err(ToolchainError::Io("inspect freestanding libc++ version header"_Str,
                                      rstd::move(version_header),
                                      rstd::move(inspected).unwrap_err()));
    }
    if (! inspected->is_file() || inspected->is_symlink()) {
        return Err(ToolchainError::Message(
            rstd::format("freestanding libc++ version header '{}' is not a regular file",
                         version_header.as_path())));
    }
    auto support_root =
        PathBuf::from(generated_root)
            .join(PathBuf::from("toolchain/libcxx/wasm32-unknown-unknown/config-v2/include"_str)
                      .as_path());
    auto created = rstd::fs::create_dir_all(support_root.as_path());
    if (created.is_err()) {
        return Err(ToolchainError::Io("create freestanding libc++ support"_Str,
                                      support_root.clone(),
                                      rstd::move(created).unwrap_err()));
    }
    auto config  = support_root.join(PathBuf::from("__config_site"_str).as_path());
    auto content = "#ifndef _LIBCPP___CONFIG_SITE\n"
                   "#define _LIBCPP___CONFIG_SITE\n"
                   "#define _LIBCPP_ABI_VERSION 1\n"
                   "#define _LIBCPP_ABI_NAMESPACE __1\n"
                   "#define _LIBCPP_ABI_FORCE_ITANIUM 0\n"
                   "#define _LIBCPP_ABI_FORCE_MICROSOFT 0\n"
                   "#define _LIBCPP_HAS_THREADS 0\n"
                   "#define _LIBCPP_HAS_MONOTONIC_CLOCK 0\n"
                   "#define _LIBCPP_HAS_TERMINAL 0\n"
                   "#define _LIBCPP_HAS_MUSL_LIBC 0\n"
                   "#define _LIBCPP_HAS_THREAD_API_PTHREAD 0\n"
                   "#define _LIBCPP_HAS_THREAD_API_EXTERNAL 0\n"
                   "#define _LIBCPP_HAS_THREAD_API_WIN32 0\n"
                   "#define _LIBCPP_HAS_THREAD_API_C11 0\n"
                   "#define _LIBCPP_HAS_VENDOR_AVAILABILITY_ANNOTATIONS 0\n"
                   "#define _LIBCPP_HAS_FILESYSTEM 0\n"
                   "#define _LIBCPP_HAS_RANDOM_DEVICE 0\n"
                   "#define _LIBCPP_HAS_LOCALIZATION 0\n"
                   "#define _LIBCPP_HAS_UNICODE 0\n"
                   "#define _LIBCPP_HAS_WIDE_CHARACTERS 0\n"
                   "#define _LIBCPP_HAS_TIME_ZONE_DATABASE 0\n"
                   "#define _LIBCPP_INSTRUMENTED_WITH_ASAN 0\n"
                   "#define _LIBCPP_PSTL_BACKEND_SERIAL\n"
                   "#define _LIBCPP_HARDENING_MODE_DEFAULT 2\n"
                   "#define _LIBCPP_ASSERTION_SEMANTIC_DEFAULT 2\n"
                   "#define _LIBCPP_LIBC_PICOLIBC 0\n"
                   "#define _LIBCPP_LIBC_NEWLIB 0\n"
                   "#endif\n"_str;
    auto written = rstd::fs::write_atomic_if_changed(config.as_path(), content.as_bytes());
    if (written.is_err()) {
        return Err(ToolchainError::Io("write freestanding libc++ config"_Str,
                                      rstd::move(config),
                                      rstd::move(written).unwrap_err()));
    }
    auto c_support =
        PathBuf::from(generated_root)
            .join(PathBuf::from("toolchain/libcxx/wasm32-unknown-unknown/c-v2/include"_str)
                      .as_path());
    auto mbstate_directory = c_support.join(PathBuf::from("bits/types"_str).as_path());
    created                = rstd::fs::create_dir_all(mbstate_directory.as_path());
    if (created.is_err()) {
        return Err(ToolchainError::Io("create freestanding libc++ type support"_Str,
                                      rstd::move(mbstate_directory),
                                      rstd::move(created).unwrap_err()));
    }
    auto mbstate         = c_support.join(PathBuf::from("bits/types/mbstate_t.h"_str).as_path());
    auto mbstate_content = "#ifndef LITO_FREESTANDING_MBSTATE_T_H\n"
                           "#define LITO_FREESTANDING_MBSTATE_T_H\n"
                           "typedef struct { unsigned long __state[2]; } mbstate_t;\n"
                           "#endif\n"_str;
    written = rstd::fs::write_atomic_if_changed(mbstate.as_path(), mbstate_content.as_bytes());
    if (written.is_err()) {
        return Err(ToolchainError::Io("write freestanding libc++ type support"_Str,
                                      rstd::move(mbstate),
                                      rstd::move(written).unwrap_err()));
    }
    struct FreestandingHeader {
        ref<str> path;
        ref<str> content;
    };
    constexpr FreestandingHeader headers[] = {
        { "math.h"_str,
          "#ifndef LITO_FREESTANDING_MATH_H\n"
          "#define LITO_FREESTANDING_MATH_H\n"
          "#define FP_NAN 0\n#define FP_INFINITE 1\n#define FP_ZERO 2\n"
          "#define FP_SUBNORMAL 3\n#define FP_NORMAL 4\n"
          "#define HUGE_VAL (__builtin_huge_val())\n"
          "#define HUGE_VALF (__builtin_huge_valf())\n"
          "#define HUGE_VALL (__builtin_huge_vall())\n"
          "#define INFINITY (__builtin_inff())\n#define NAN (__builtin_nanf(\"\"))\n"
          "typedef float float_t; typedef double double_t;\n"
          "#endif\n"_str },
        { "string.h"_str,
          "#ifndef LITO_FREESTANDING_STRING_H\n"
          "#define LITO_FREESTANDING_STRING_H\n#include <stddef.h>\n"
          "#ifdef __cplusplus\nextern \"C\" {\n#endif\n"
          "void* memcpy(void*, const void*, size_t);\n"
          "void* memmove(void*, const void*, size_t);\n"
          "void* memset(void*, int, size_t);\n"
          "int memcmp(const void*, const void*, size_t);\n"
          "char* strcpy(char*, const char*); char* strncpy(char*, const char*, size_t);\n"
          "char* strcat(char*, const char*); char* strncat(char*, const char*, size_t);\n"
          "int strcmp(const char*, const char*); int strncmp(const char*, const char*, "
          "size_t);\n"
          "int strcoll(const char*, const char*); size_t strxfrm(char*, const char*, size_t);\n"
          "size_t strcspn(const char*, const char*); size_t strspn(const char*, const char*);\n"
          "char* strtok(char*, const char*);\n"
          "char* strerror(int);\n"
          "size_t strlen(const char*);\n"
          "#ifdef __cplusplus\n}\nextern \"C++\" {\n"
          "inline void* memchr(void* p, int c, size_t n) { return __builtin_memchr(p, c, n); "
          "}\n"
          "inline const void* memchr(const void* p, int c, size_t n) { return "
          "__builtin_memchr(p, c, n); }\n"
          "inline char* strchr(char* p, int c) { return __builtin_strchr(p, c); }\n"
          "inline const char* strchr(const char* p, int c) { return __builtin_strchr(p, c); }\n"
          "inline char* strpbrk(char* p, const char* a) { return __builtin_strpbrk(p, a); }\n"
          "inline const char* strpbrk(const char* p, const char* a) { return "
          "__builtin_strpbrk(p, a); }\n"
          "inline char* strrchr(char* p, int c) { return __builtin_strrchr(p, c); }\n"
          "inline const char* strrchr(const char* p, int c) { return __builtin_strrchr(p, c); "
          "}\n"
          "inline char* strstr(char* p, const char* a) { return __builtin_strstr(p, a); }\n"
          "inline const char* strstr(const char* p, const char* a) { return "
          "__builtin_strstr(p, a); }\n"
          "}\n#define __CORRECT_ISO_CPP_STRING_H_PROTO 1\n"
          "#else\nvoid* memchr(const void*, int, size_t); char* strchr(const char*, int);\n"
          "char* strpbrk(const char*, const char*); char* strrchr(const char*, int);\n"
          "char* strstr(const char*, const char*);\n#endif\n#endif\n"_str },
        { "stdio.h"_str,
          "#ifndef LITO_FREESTANDING_STDIO_H\n"
          "#define LITO_FREESTANDING_STDIO_H\n#include <stddef.h>\n#include <stdarg.h>\n"
          "#define EOF (-1)\ntypedef struct __lito_FILE FILE; typedef long fpos_t;\n"
          "#ifdef __cplusplus\nextern \"C\" {\n#endif\n"
          "int fclose(FILE*); int fflush(FILE*); void setbuf(FILE*, char*);\n"
          "int setvbuf(FILE*, char*, int, size_t); int fprintf(FILE*, const char*, ...);\n"
          "int fscanf(FILE*, const char*, ...); int snprintf(char*, size_t, const char*, "
          "...);\n"
          "int sprintf(char*, const char*, ...); int sscanf(const char*, const char*, ...);\n"
          "int vfprintf(FILE*, const char*, va_list); int vfscanf(FILE*, const char*, "
          "va_list);\n"
          "int vsscanf(const char*, const char*, va_list);\n"
          "int vsnprintf(char*, size_t, const char*, va_list);\n"
          "int vsprintf(char*, const char*, va_list); int fgetc(FILE*);\n"
          "char* fgets(char*, int, FILE*); int fputc(int, FILE*); int fputs(const char*, "
          "FILE*);\n"
          "int getc(FILE*); int putc(int, FILE*); int ungetc(int, FILE*);\n"
          "size_t fread(void*, size_t, size_t, FILE*);\n"
          "size_t fwrite(const void*, size_t, size_t, FILE*);\n"
          "int fgetpos(FILE*, fpos_t*); int fseek(FILE*, long, int);\n"
          "int fsetpos(FILE*, const fpos_t*); long ftell(FILE*); void rewind(FILE*);\n"
          "void clearerr(FILE*); int feof(FILE*); int ferror(FILE*); void perror(const "
          "char*);\n"
          "FILE* fopen(const char*, const char*); FILE* freopen(const char*, const char*, "
          "FILE*);\n"
          "int remove(const char*); int rename(const char*, const char*);\n"
          "FILE* tmpfile(void); char* tmpnam(char*); int getchar(void);\n"
          "int scanf(const char*, ...); int vscanf(const char*, va_list);\n"
          "int printf(const char*, ...); int putchar(int); int puts(const char*);\n"
          "int vprintf(const char*, va_list);\n"
          "#ifdef __cplusplus\n}\n#endif\n#endif\n"_str },
        { "stdlib.h"_str,
          "#ifndef LITO_FREESTANDING_STDLIB_H\n"
          "#define LITO_FREESTANDING_STDLIB_H\n#include <stddef.h>\n"
          "typedef struct { int quot; int rem; } div_t;\n"
          "typedef struct { long quot; long rem; } ldiv_t;\n"
          "typedef struct { long long quot; long long rem; } lldiv_t;\n"
          "#ifdef __cplusplus\nextern \"C\" {\n#endif\n"
          "void* malloc(size_t); void free(void*); void* realloc(void*, size_t);\n"
          "void* calloc(size_t, size_t);\n"
          "double atof(const char*); int atoi(const char*); long atol(const char*);\n"
          "long long atoll(const char*); double strtod(const char*, char**);\n"
          "float strtof(const char*, char**); long double strtold(const char*, char**);\n"
          "long strtol(const char*, char**, int); long long strtoll(const char*, char**, "
          "int);\n"
          "unsigned long strtoul(const char*, char**, int);\n"
          "unsigned long long strtoull(const char*, char**, int);\n"
          "int rand(void); void srand(unsigned); __attribute__((noreturn)) void abort(void);\n"
          "int atexit(void "
          "(*)(void));\n"
          "void exit(int); void _Exit(int); char* getenv(const char*); int system(const "
          "char*);\n"
          "void* bsearch(const void*, const void*, size_t, size_t,\n"
          "int (*)(const void*, const void*));\n"
          "void qsort(void*, size_t, size_t, int (*)(const void*, const void*));\n"
          "int abs(int); long labs(long); long long llabs(long long);\n"
          "div_t div(int, int); ldiv_t ldiv(long, long);\n"
          "lldiv_t lldiv(long long, long long);\n"
          "int mblen(const char*, size_t); void* aligned_alloc(size_t, size_t);\n"
          "int at_quick_exit(void (*)(void)); void quick_exit(int);\n"
          "#ifdef __cplusplus\n}\n#endif\n#endif\n"_str },
        { "time.h"_str,
          "#ifndef LITO_FREESTANDING_TIME_H\n"
          "#define LITO_FREESTANDING_TIME_H\n#include <stddef.h>\n"
          "typedef long long time_t; typedef long long clock_t;\n"
          "struct tm { int tm_sec; int tm_min; int tm_hour; int tm_mday;\n"
          "int tm_mon; int tm_year; int tm_wday; int tm_yday; int tm_isdst; };\n"
          "struct timespec { time_t tv_sec; long tv_nsec; };\n"
          "#define TIME_UTC 1\n"
          "#ifdef __cplusplus\nextern \"C\" {\n#endif\n"
          "clock_t clock(void); double difftime(time_t, time_t); time_t mktime(struct tm*);\n"
          "time_t time(time_t*); char* asctime(const struct tm*); char* ctime(const time_t*);\n"
          "struct tm* gmtime(const time_t*); struct tm* localtime(const time_t*);\n"
          "size_t strftime(char*, size_t, const char*, const struct tm*);\n"
          "int timespec_get(struct timespec*, int);\n"
          "#ifdef __cplusplus\n}\n#endif\n#endif\n"_str },
    };
    for (const auto& header : headers) {
        auto path = c_support.join(PathBuf::from(header.path).as_path());
        written   = rstd::fs::write_atomic_if_changed(path.as_path(), header.content.as_bytes());
        if (written.is_err()) {
            return Err(ToolchainError::Io("write freestanding C header support"_Str,
                                          rstd::move(path),
                                          rstd::move(written).unwrap_err()));
        }
    }
    auto includes = Vec<cpp::CppIncludeDirectory>::with_capacity(
        options.preprocessor.include_directories.len() + usize(3));
    includes.push(cpp::CppIncludeDirectory {
        .path = rstd::move(support_root),
        .kind = cpp::CppIncludeDirectoryKind::System,
    });
    includes.push(cpp::CppIncludeDirectory {
        .path = rstd::move(include_directory).unwrap(),
        .kind = cpp::CppIncludeDirectoryKind::System,
    });
    includes.push(cpp::CppIncludeDirectory {
        .path = rstd::move(c_support),
        .kind = cpp::CppIncludeDirectoryKind::System,
    });
    for (auto& include : options.preprocessor.include_directories) {
        includes.push(rstd::move(include));
    }
    options.preprocessor.include_directories = rstd::move(includes);
    return Ok(empty {});
}

auto ClangToolchain::resolve_standard_library(const cpp::CppCompileOptions& options,
                                              const TargetInfo&             target,
                                              const Vec<String>&            linker_options) const
    -> ToolchainResult<cpp::ResolvedStandardLibrary> {
    auto command = Vec<String>::make();
    auto pushed  = toolchain::command::push_path(command, compiler_.as_path());
    if (pushed.is_err()) return Err(rstd::move(pushed).unwrap_err());
    toolchain::command::push_option(command, toolchain::clang_options::RESOURCE_DIR);
    pushed = toolchain::command::push_path(command, resource_dir_.as_path());
    if (pushed.is_err()) return Err(rstd::move(pushed).unwrap_err());
    command.push(rstd::format(
        "{}{}", toolchain::clang_options::STANDARD, options.language.standard.as_str()));
    auto stdlib_option =
        toolchain::clang_options::standard_library(options.abi.standard_library, target);
    if (! stdlib_option.is_empty()) toolchain::command::push_option(command, stdlib_option);
    append_typed_options(command, options, target, true);
    for (const auto& macro : options.preprocessor.macros) {
        command.push(rstd::format("{}{}",
                                  macro.action == cpp::CppMacroAction::Define ? "-D"_str : "-U"_str,
                                  macro.value.as_str()));
    }
    rstd_try(append_include_directories(command, options.preprocessor.include_directories));
    toolchain::command::push_option(command, "-dM"_str);
    toolchain::command::push_option(command, "-E"_str);
    toolchain::command::push_option(command, "-x"_str);
    toolchain::command::push_option(command, "c++"_str);
    toolchain::command::push_option(command, "-"_str);
    const auto default_headers = uses_default_cpp_includes(options);
    const auto header_probe    = default_headers
                                     ? "#include <version>\n"_str
                                     : "#undef __LITO_NO_VERSION_HEADER\n#if "
                                       "__has_include(<version>)\n#include <version>\n#else\n"
                                       "#define __LITO_NO_VERSION_HEADER 1\n#endif\n"_str;
    auto       queried         = run_command_with_input(command, header_probe, environment_);
    if (queried.is_err()) {
        return Err(rstd::into<ToolchainError>(rstd::move(queried).unwrap_err()));
    }
    if (queried->exit_code != i32 {}) {
        return Err(ToolchainError::Message(
            rstd::format("cannot resolve selected C++ standard library headers\n{}\n{}",
                         command_text(command).as_str(),
                         queried->standard_error.as_str())));
    }

    const auto headerless      = ! default_headers && queried->standard_output.as_str().contains(
                                                          "#define __LITO_NO_VERSION_HEADER 1"_str);
    auto       detected_family = Option<lito::config::StandardLibrary> {};
    if (headerless) {
        detected_family = Some<lito::config::StandardLibrary>(options.abi.standard_library);
    } else if (queried->standard_output.as_str().contains("_LIBCPP_VERSION"_str)) {
        detected_family = Some(lito::config::StandardLibrary::Libcxx);
    } else if (queried->standard_output.as_str().contains("__GLIBCXX__"_str)) {
        detected_family = Some(lito::config::StandardLibrary::Libstdcxx);
    } else if (queried->standard_output.as_str().contains("_MSVC_STL_VERSION"_str) ||
               queried->standard_output.as_str().contains("_MSVC_STL_UPDATE"_str)) {
        detected_family = Some(lito::config::StandardLibrary::Msvc);
    }
    if (detected_family.is_none()) {
        return Err(ToolchainError::Message(rstd::format(
            "cannot identify selected C++ standard library for target '{}' from <version>",
            target.triple.as_str())));
    }
    if (*detected_family != options.abi.standard_library) {
        return Err(ToolchainError::Message(
            rstd::format("configured C++ standard library '{}' resolved to '{}' for target "
                         "'{}'; configure matching headers and libraries instead of relying "
                         "on an ignored driver option",
                         lito::config::standard_library_name(options.abi.standard_library),
                         lito::config::standard_library_name(*detected_family),
                         target.triple.as_str())));
    }

    auto library_name = options.abi.standard_library == lito::config::StandardLibrary::Libcxx
                            ? "libc++.so"_str
                            : "libstdc++.so"_str;
    if (target.is_msvc()) {
        library_name = options.abi.standard_library == lito::config::StandardLibrary::Msvc
                           ? "msvcprt.lib"_str
                           : "c++.lib"_str;
        if (options.common.microsoft_runtime_library.is_some() &&
            *options.common.microsoft_runtime_library ==
                lito::compiler::MicrosoftRuntimeLibrary::DynamicDebug &&
            options.abi.standard_library == lito::config::StandardLibrary::Msvc) {
            library_name = "msvcprtd.lib"_str;
        }
    } else if (target.family == TargetFamily::Windows) {
        library_name = options.abi.standard_library == lito::config::StandardLibrary::Libcxx
                           ? "libc++.dll.a"_str
                           : "libstdc++.dll.a"_str;
    } else if (target.platform == TargetPlatform::Macos) {
        library_name = options.abi.standard_library == lito::config::StandardLibrary::Libcxx
                           ? "libc++.dylib"_str
                           : "libstdc++.dylib"_str;
    }
    auto library_stdlib_option =
        toolchain::clang_options::standard_library(options.abi.standard_library, target);
    auto binary_path_text = rstd_try(query_standard_library_file(
        library_name, library_stdlib_option, target.triple.as_str(), options));
    if (target.is_msvc()) {
        auto probe_command = Vec<String>::make();
        pushed             = toolchain::command::push_path(probe_command, compiler_.as_path());
        if (pushed.is_err()) return Err(rstd::move(pushed).unwrap_err());
        toolchain::command::push_option(probe_command, toolchain::clang_options::RESOURCE_DIR);
        pushed = toolchain::command::push_path(probe_command, resource_dir_.as_path());
        if (pushed.is_err()) return Err(rstd::move(pushed).unwrap_err());
        probe_command.push(rstd::format(
            "{}{}", toolchain::clang_options::STANDARD, options.language.standard.as_str()));
        if (! library_stdlib_option.is_empty()) {
            toolchain::command::push_option(probe_command, library_stdlib_option);
        }
        if (headerless) {
            // The runtime probe uses std::string even for a project without C++ headers.
            auto runtime_options = options.clone();
            runtime_options.language.modes.retain([](const auto& mode) {
                return mode.family.as_str() != toolchain::clang_options::STANDARD_CPP_INCLUDES;
            });
            append_typed_options(probe_command, runtime_options, target, true);
        } else {
            append_typed_options(probe_command, options, target, true);
        }
        for (const auto& macro : options.preprocessor.macros) {
            probe_command.push(
                rstd::format("{}{}",
                             macro.action == cpp::CppMacroAction::Define ? "-D"_str : "-U"_str,
                             macro.value.as_str()));
        }
        rstd_try(
            append_include_directories(probe_command, options.preprocessor.include_directories));
        pushed = push_clang_lld_selection(probe_command, linker_identity_.executable.as_path());
        if (pushed.is_err()) return Err(rstd::move(pushed).unwrap_err());
        toolchain::command::push_option(probe_command, toolchain::clang_options::LINKER_ARGUMENT);
        toolchain::command::push_option(probe_command, "/nodefaultlib:libcmt"_str);
        toolchain::command::push_option(probe_command, toolchain::clang_options::LINKER_ARGUMENT);
        toolchain::command::push_option(probe_command, "/nodefaultlib:libcmtd"_str);
        for (const auto& option : linker_options) probe_command.push(option.clone());
        toolchain::clang_options::push_standard_library_linker_options(
            probe_command, options.abi.standard_library, target, true);
        toolchain::command::push_option(probe_command, toolchain::clang_options::LINKER_ARGUMENT);
        toolchain::command::push_option(probe_command, "/verbose"_str);
        toolchain::command::push_option(probe_command, "-x"_str);
        toolchain::command::push_option(probe_command, "c++"_str);
        toolchain::command::push_option(probe_command, "-"_str);
        toolchain::command::push_option(probe_command, "-o"_str);
        auto probe_path = rstd::env::temp_dir().join(
            PathBuf::from(
                rstd::format("lito-stdlib-probe-{}-{}.exe",
                             rstd::process::id(),
                             lito::config::standard_library_name(options.abi.standard_library))
                    .as_str())
                .as_path());
        pushed = toolchain::command::push_path(probe_command, probe_path.as_path());
        if (pushed.is_err()) return Err(rstd::move(pushed).unwrap_err());
        auto linked = run_command_with_input(
            probe_command,
            "#include <string>\nint main() { std::string value; return int(value.size()); }\n"_str,
            environment_);
        static_cast<void>(rstd::fs::remove_file(probe_path.as_path()));
        if (linked.is_err()) {
            return Err(rstd::into<ToolchainError>(rstd::move(linked).unwrap_err()));
        }
        if (linked->exit_code != i32 {}) {
            return Err(ToolchainError::Message(
                rstd::format("cannot link selected dynamic C++ standard library\n{}\n{}\n{}",
                             command_text(probe_command).as_str(),
                             linked->standard_output.as_str(),
                             linked->standard_error.as_str())));
        }
        auto trace = rstd::move(linked->standard_output);
        trace.push_str(linked->standard_error.as_str());
        const auto resolved_trace_entry = [&trace](ref<str> artifact) -> Option<String> {
            auto remaining = trace.as_str();
            while (auto found = remaining.find(artifact)) {
                auto before     = remaining.split_at(*found).get<0>();
                auto line_start = usize {};
                auto previous   = before.rfind("\n"_str);
                if (previous.is_some()) line_start = *previous + usize(1);
                auto line = remaining.split_at(line_start).get<1>();
                auto end  = line.find("\n"_str);
                if (end.is_some()) line = line.split_at(*end).get<0>();
                if (line.contains("Reading "_str) &&
                    (line.contains("\\"_str) || line.contains("/"_str))) {
                    return Some(String::make(line));
                }
                remaining = remaining.split_at(*found + artifact.len()).get<1>();
            }
            return None();
        };
        auto selected = resolved_trace_entry(library_name);
        if (selected.is_none()) {
            return Err(ToolchainError::Message(rstd::format(
                "dynamic C++ standard library '{}' was not selected while linking target '{}'",
                library_name,
                target.triple.as_str())));
        }
        if (resolved_trace_entry("libcmt.lib"_str).is_some() ||
            resolved_trace_entry("libcmtd.lib"_str).is_some()) {
            return Err(ToolchainError::Message(
                "dynamic Microsoft runtime probe selected a static CRT library"_Str));
        }
        if (options.abi.standard_library == lito::config::StandardLibrary::Libcxx &&
            ! trace.as_str().contains("c++.dll"_str)) {
            return Err(ToolchainError::Message(
                "Windows libc++ probe did not select a DLL import library"_Str));
        }
        auto selected_path = selected->as_str().split_once("Reading "_str);
        if (selected_path.is_none()) {
            return Err(ToolchainError::Message(
                "cannot decode selected standard library path from linker trace"_Str));
        }
        binary_path_text = trim_ascii(String::make(selected_path->get<1>()));
    }
    auto binary_identity  = rstd::format("unresolved:{}", binary_path_text.as_str());
    auto binary_path      = PathBuf::from(binary_path_text.as_str());
    auto binary_metadata  = rstd::fs::metadata(binary_path.as_path());
    auto canonical_binary = binary_path.clone();
    if (binary_metadata.is_ok() && binary_metadata->is_file()) {
        auto modified      = binary_metadata->modified();
        auto timestamp     = modified.is_ok() ? modified->as_unix_time() : rstd::time::UnixTime {};
        auto canonical     = rstd::fs::canonicalize(binary_path.as_path());
        auto identity_path = canonical.is_ok() ? canonical->as_path() : binary_path.as_path();
        binary_identity    = rstd::format("path={}\nsize={}\nmodified={}:{}",
                                          identity_path,
                                          binary_metadata->size(),
                                          timestamp.seconds,
                                          timestamp.nanoseconds);
        if (canonical.is_ok()) canonical_binary = rstd::move(canonical).unwrap();
    }
    auto thread_backend = "unknown"_Str;
    if (queried->standard_output.as_str().contains("_LIBCPP_HAS_THREAD_API_PTHREAD"_str) ||
        queried->standard_output.as_str().contains("_GLIBCXX_HAS_GTHREADS"_str)) {
        thread_backend = "pthread"_Str;
    } else if (queried->standard_output.as_str().contains("_LIBCPP_HAS_THREAD_API_WIN32"_str)) {
        thread_backend = "win32"_Str;
    } else if (target.is_msvc()) {
        thread_backend = "win32"_Str;
    }
    auto family = lito::config::standard_library_name(*detected_family);
    auto headers_identity =
        rstd::format("clang-stdlib-headers-v3\nfamily={}\ntarget={}\nenvironment={}\n"
                     "runtime=dynamic\nmacros-sha256={}",
                     family,
                     target.triple.as_str(),
                     target.environment_name(),
                     rstd_try(licrypto::sha256_hex(queried->standard_output.as_str())).as_str());
    auto       identity      = rstd::format("clang-stdlib-v2\n{}\nbinary={}\nthread-backend={}",
                                            headers_identity.as_str(),
                                            binary_identity.as_str(),
                                            thread_backend.as_str());
    auto       manifest_name = standard_library_manifest_name(*detected_family);
    auto       manifest_candidates = Vec<PathBuf>::make();
    const auto append_manifest     = [&](ref<rstd::path::Path> artifact) {
        auto parent = artifact.parent();
        if (parent.is_none()) return;
        auto candidate = PathBuf::from(*parent).join(PathBuf::from(manifest_name).as_path());
        for (const auto& existing : manifest_candidates) {
            if (existing.as_path() == candidate.as_path()) return;
        }
        manifest_candidates.push(rstd::move(candidate));
    };
    append_manifest(binary_path.as_path());
    append_manifest(canonical_binary.as_path());
    return Ok(cpp::ResolvedStandardLibrary {
        .family             = *detected_family,
        .target             = target.triple.clone(),
        .artifact           = rstd::move(binary_path),
        .canonical_artifact = rstd::move(canonical_binary),
        .module_manifest =
            cpp::StandardLibraryModuleManifestCandidate {
                .paths = rstd::move(manifest_candidates),
            },
        .headers_identity = rstd::move(headers_identity),
        .binary_identity  = rstd::move(binary_identity),
        .thread_backend   = rstd::move(thread_backend),
        .identity         = rstd::move(identity),
    });
}

auto ClangToolchain::resolve_standard_library_modules(const cpp::CppCompileOptions& options) const
    -> ToolchainResult<cpp::StandardLibraryModuleCatalog> {
    if (options.abi.resolved_standard_library.is_none()) {
        return Err(ToolchainError::Message(
            "C++ standard library must be resolved before its modules"_Str));
    }
    const auto& library = *options.abi.resolved_standard_library;
    auto        modules = read_standard_library_module_catalog(library);
    if (modules.is_ok() || library.family != lito::config::StandardLibrary::Libstdcxx) {
        return modules;
    }
    auto error = rstd::move(modules).unwrap_err();
    if (! error.is_StandardLibraryModule() ||
        ! error.as_StandardLibraryModule().source.is_Missing()) {
        return Err(rstd::move(error));
    }

    // Some GCC layouts install the manifest outside the directory of the selected library.
    auto manifest_path = rstd_try(query_standard_library_file(
        standard_library_manifest_name(library.family),
        toolchain::clang_options::standard_library(library.family, target_info()),
        library.target.as_str(),
        options));
    auto candidate     = PathBuf::from(manifest_path.as_str());
    if (! candidate.as_path().is_absolute()) return Err(rstd::move(error));

    auto resolved = library.clone();
    resolved.module_manifest.paths.push(rstd::move(candidate));
    return read_standard_library_module_catalog(resolved);
}

auto ClangToolchain::validate(const cpp::CppCompileOptions& cpp, const cpp::BmiRequest& bmi) const
    -> ToolchainResult<empty> {
    if (! cpp::is_supported_cpp_standard(cpp.language.standard.as_str())) {
        return Err(ToolchainError::Message(
            rstd::format("unsupported C++ language standard '{}'; expected C++20 or later",
                         cpp.language.standard.as_str())));
    }
    if (bmi.representation == cpp::BmiRepresentation::Reduced && ! capabilities_.reduced_bmi) {
        return Err(ToolchainError::Message("configured Clang does not support reduced BMI"_Str));
    }
    if (bmi.source_embedding == cpp::BmiSourceEmbeddingPolicy::EmbedAll &&
        ! capabilities_.source_embedding) {
        return Err(ToolchainError::Message(
            "configured Clang does not support embedding BMI source inputs"_Str));
    }
    return Ok(empty {});
}

auto ClangToolchain::builtin_context(const cpp::CompileContext& context) const
    -> ToolchainResult<ClangBuiltinContext> {
    return make_builtin_context(context,
                                context.language.is_C() ? toolchain::PreprocessorLanguage::C
                                                        : toolchain::PreprocessorLanguage::Cpp);
}

auto ClangToolchain::statistics() const -> ToolchainStatistics {
    auto result                             = toolchain_statistics_;
    result.target_queries                   = usize(1);
    result.preprocessor_environment_entries = preprocessor_environments_.len();
    result.builtin_snapshots                = builtin_environment_snapshots_.len();
    for (const auto& environment : preprocessor_environments_) {
        auto state = environment->queried_capabilities->state.lock().unwrap_unchecked();
        result.builtin_capability_processes += state->processes;
        result.clang_capabilities += state->values.len();
        result.builtin_capability_input_bytes += state->input_bytes;
        result.builtin_capability_output_bytes += state->output_bytes;
    }
    return result;
}

auto ClangToolchain::prepare(cpp::UnitSpec unit, ref<rstd::path::Path> working_directory) const
    -> ToolchainResult<cpp::PreparedUnit> {
    if (unit.context == nullptr) {
        return Err(ToolchainError::Message("source unit has no compile context"_Str));
    }
    if (cpp::source_language(unit) != cpp::compile_language(*unit.context)) {
        return Err(ToolchainError::Message(rstd::format(
            "source '{}' does not match its compile context language", unit.source.as_path())));
    }
    return Ok(cpp::PreparedUnit {
        .unit              = rstd::move(unit),
        .working_directory = PathBuf::from(working_directory),
    });
}

auto ClangToolchain::preprocessor_environment_identity(
    const cpp::CompileContext& compile_context,
    ref<rstd::path::Path>      working_directory) const -> ToolchainResult<String> {
    auto environment =
        environment_for(compile_context,
                        working_directory,
                        compile_context.language.is_C() ? toolchain::PreprocessorLanguage::C
                                                        : toolchain::PreprocessorLanguage::Cpp);
    if (environment.is_err()) return Err(rstd::move(environment).unwrap_err());
    return Ok((*environment)->identity.clone());
}

auto ClangToolchain::build_tool_preprocessor_projection(
    const cpp::CompileContext&         compile_context,
    const cpp::PackageCompileMetadata& compile_metadata,
    ref<rstd::path::Path> working_directory) const -> ToolchainResult<cpp::PreprocessorProjection> {
    auto environment =
        environment_for(compile_context,
                        working_directory,
                        compile_context.language.is_C() ? toolchain::PreprocessorLanguage::C
                                                        : toolchain::PreprocessorLanguage::Cpp);
    if (environment.is_err()) return Err(rstd::move(environment).unwrap_err());
    auto projection = rstd_try(cpp::preprocessor_projection(compile_context));
    for (const auto& entry : (*environment)->include_search) {
        if (entry.configured) continue;
        auto directory = entry.directory.as_path().to_string_lossy();
        if (entry.framework)
            projection.framework_include_directories.push(rstd::move(directory));
        else if (entry.quote_only)
            projection.quote_include_directories.push(rstd::move(directory));
        else if (entry.system)
            projection.system_include_directories.push(rstd::move(directory));
        else
            projection.user_include_directories.push(rstd::move(directory));
    }
    auto package =
        rstd_try(toolchain::PackageMacroCatalog::make(compile_metadata).preprocessor_projection());
    for (auto& definition : package.definitions)
        projection.definitions.push(rstd::move(definition));
    for (auto& undefinition : package.undefinitions)
        projection.undefinitions.push(rstd::move(undefinition));
    projection.identity =
        rstd_try(licrypto::sha256_hex(rstd::format("lito-build-tool-preprocessor-projection-"
                                                   "v3\nprojection={}\nenvironment={}\npackage={}",
                                                   projection.identity.as_str(),
                                                   (*environment)->identity.as_str(),
                                                   package.identity.as_str())
                                          .as_str()));
    return Ok(rstd::move(projection));
}

auto ClangToolchain::header_roots(const cpp::CompileContext& compile_context,
                                  ref<rstd::path::Path>      working_directory) const
    -> ToolchainResult<Vec<cpp::ResolvedHeaderRoot>> {
    auto environment =
        environment_for(compile_context,
                        working_directory,
                        compile_context.language.is_C() ? toolchain::PreprocessorLanguage::C
                                                        : toolchain::PreprocessorLanguage::Cpp);
    if (environment.is_err()) return Err(rstd::move(environment).unwrap_err());
    auto roots = Vec<cpp::ResolvedHeaderRoot>::make();
    for (const auto& entry : (*environment)->include_search) {
        if (entry.configured) continue;
        roots.push(cpp::ResolvedHeaderRoot {
            .root   = entry.directory.clone(),
            .owner  = cpp::HeaderOwner::Toolchain(compiler_identity_.build_identity.clone()),
            .access = cpp::HeaderAccess::Global(),
            .kind   = entry.system ? cpp::HeaderIncludeKind::System : cpp::HeaderIncludeKind::User,
            .provenance = "Clang default include search"_Str,
        });
    }
    return Ok(rstd::move(roots));
}

auto ClangToolchain::prepare_scan_input(const cpp::CompileContext&         compile_context,
                                        const cpp::PackageCompileMetadata& compile_metadata,
                                        cpp::CppSourceDialect              cpp_dialect,
                                        ref<rstd::path::Path>              working_directory) const
    -> ToolchainResult<toolchain::PreparedScanInput> {
    return prepare_scan_input_with_catalog(
        compile_context,
        toolchain::SharedPackageMacroCatalog::make(
            toolchain::PackageMacroCatalog::make(compile_metadata)),
        cpp_dialect,
        working_directory);
}

auto ClangToolchain::prepare_standard_library_scan_input(const cpp::CompileContext& compile_context,
                                                         ref<rstd::path::Path> working_directory)
    const -> ToolchainResult<toolchain::PreparedScanInput> {
    return prepare_scan_input_with_catalog(
        compile_context,
        toolchain::SharedPackageMacroCatalog::make(toolchain::PackageMacroCatalog::system()),
        cpp::CppSourceDialect::Cpp,
        working_directory);
}

auto ClangToolchain::preprocess(ref<rstd::path::Path>              source,
                                const cpp::CompileContext&         compile_context,
                                const cpp::PackageCompileMetadata& compile_metadata,
                                ref<rstd::path::Path>              working_directory,
                                frontend::FrontendService&         frontend_service) const
    -> ToolchainResult<frontend::UncachedFrontendAnalysis> {
    auto input = prepare_scan_input(
        compile_context, compile_metadata, cpp::CppSourceDialect::Cpp, working_directory);
    if (input.is_err()) {
        return Err(rstd::move(input).unwrap_err());
    }
    auto observer = preprocessor::IgnorePreprocessorObserver {};
    return preprocess_with_environment(source, *input, frontend_service, observer);
}

auto ClangToolchain::append_source_overlay(Vec<String>&           command,
                                           const Option<PathBuf>& overlay) const
    -> ToolchainResult<empty> {
    if (overlay.is_none()) return Ok(empty {});
    toolchain::command::push_option(command, "-ivfsoverlay"_str);
    return toolchain::command::push_path(command, overlay->as_path());
}

auto ClangToolchain::prepare_scan_input_with_catalog(
    const cpp::CompileContext&           compile_context,
    toolchain::SharedPackageMacroCatalog external_macros,
    cpp::CppSourceDialect                cpp_dialect,
    ref<rstd::path::Path>                working_directory) const
    -> ToolchainResult<toolchain::PreparedScanInput> {
    if (compile_context.language.is_C()) {
        for (const auto& option : compile_context.language.as_C().options.vendor) {
            if (option.native_preprocessor_unsupported) {
                return Err(ToolchainError::Message(
                    rstd::format("compiler option '{}' is not supported by the native preprocessor",
                                 option.value.as_str())));
            }
        }
    } else {
        for (const auto& option : compile_context.language.as_Cpp().options.vendor) {
            if (option.native_preprocessor_unsupported) {
                return Err(ToolchainError::Message(
                    rstd::format("compiler option '{}' is not supported by the native preprocessor",
                                 option.value.as_str())));
            }
        }
    }
    const auto language    = compile_context.language.is_C() ? toolchain::PreprocessorLanguage::C
                             : cpp_dialect == cpp::CppSourceDialect::ObjectiveCpp
                                 ? toolchain::PreprocessorLanguage::ObjectiveCpp
                                 : toolchain::PreprocessorLanguage::Cpp;
    auto       environment = environment_for(compile_context, working_directory, language);
    if (environment.is_err()) return Err(rstd::move(environment).unwrap_err());
    return Ok(toolchain::PreparedScanInput {
        .environment     = rstd::move(environment).unwrap(),
        .external_macros = rstd::move(external_macros),
        .language        = language,
    });
}

auto ClangToolchain::set_preprocessor_plugin(const ResolvedCompilerPluginUsage& usage) -> void {
    preprocessor_plugin_ = Some(ResolvedCompilerPluginUsage {
        .plugin    = usage.plugin.clone(),
        .name      = usage.name.clone(),
        .arguments = usage.arguments.clone(),
        .identity  = usage.identity.clone(),
    });
    preprocessor_environments_.clear();
    builtin_environment_snapshots_.clear();
}

auto ClangToolchain::attach_compile_plugin(CompileInvocation&                 invocation,
                                           const ResolvedCompilerPluginUsage& usage) const
    -> ToolchainResult<empty> {
    rstd_try(append_plugin_arguments(invocation.arguments, usage));
    if (usage.llvm_pass && invocation.staged_object.is_some()) {
        const auto path   = usage.plugin.as_path().to_str().unwrap();
        bool       loaded = false;
        for (const auto& argument : invocation.arguments) {
            auto existing = argument.as_str().strip_prefix("-fpass-plugin="_str);
            if (existing && *existing == path) {
                loaded = true;
                break;
            }
        }
        if (! loaded)
            rstd_try(toolchain::command::push_path_option(
                invocation.arguments, "-fpass-plugin="_str, usage.plugin.as_path()));
    }
    invocation.identity_inputs.push(usage.identity.clone());
    invocation.shared_cache_inputs.push(usage.plugin.clone());
    invocation.relocatable_cache_arguments.clear();
    return Ok(empty {});
}

auto ClangToolchain::attach_plugin_output(CompileInvocation&    invocation,
                                          ref<str>              plugin,
                                          ref<str>              name,
                                          ref<str>              version,
                                          ref<rstd::path::Path> path) -> ToolchainResult<empty> {
    if (plugin.is_empty() || name.is_empty() || version.is_empty() || name.contains("="_str) ||
        path.is_empty()) {
        return Err(ToolchainError::Message("invalid compiler plugin output"_Str));
    }
    auto conflicts = [&](ref<rstd::path::Path> destination) {
        return (invocation.final_object.is_some() &&
                destination == invocation.final_object->as_path()) ||
               (invocation.final_bmi.is_some() && destination == invocation.final_bmi->as_path());
    };
    if (conflicts(path))
        return Err(ToolchainError::Message(
            rstd::format("plugin output '{}' conflicts with a compiler output", path)));
    for (const auto& output : invocation.plugin_outputs) {
        if ((output.plugin == plugin && output.name == name) || output.final_path.as_path() == path)
            return Err(ToolchainError::Message(
                rstd::format("duplicate plugin output '{}.{}' at '{}'", plugin, name, path)));
    }
    auto staged   = rstd_try(staging_path(path));
    auto identity = rstd::format("lito-plugin-output-v1\n{}:{}{}", plugin.len(), plugin, name);
    auto digest   = rstd_try(licrypto::sha256_hex(identity.as_str()));
    invocation.plugin_outputs.push(CompilePluginOutput {
        .plugin      = String::make(plugin),
        .name        = String::make(name),
        .version     = String::make(version),
        .role        = rstd::format("plugin-{}", digest.as_str()),
        .staged_path = rstd::move(staged),
        .final_path  = PathBuf::from(path),
    });
    return Ok(empty {});
}

auto ClangToolchain::append_plugin_arguments(Vec<String>&                       arguments,
                                             const ResolvedCompilerPluginUsage& usage)
    -> ToolchainResult<empty> {
    if (usage.name.is_empty() || usage.identity.is_empty()) {
        return Err(ToolchainError::Message("compiler plugin usage requires name and identity"_Str));
    }
    auto pushed =
        toolchain::command::push_path_option(arguments, "-fplugin="_str, usage.plugin.as_path());
    if (pushed.is_err()) return Err(rstd::move(pushed).unwrap_err());
    for (const auto& argument : usage.arguments) {
        arguments.push(rstd::format("-fplugin-arg-{}-{}", usage.name.as_str(), argument.as_str()));
    }
    return Ok(empty {});
}

auto ClangToolchain::analysis_arguments(const CompileInvocation& invocation) -> Vec<String> {
    auto arguments = Vec<String>::with_capacity(invocation.arguments.len());
    for (usize i {}; i < invocation.arguments.len(); ++i) {
        auto argument = invocation.arguments[i].as_str();
        if (argument == toolchain::clang_options::OUTPUT) {
            ++i;
        } else if (argument != toolchain::clang_options::COMPILE &&
                   argument != toolchain::clang_options::PRECOMPILE_REDUCED_BMI &&
                   ! argument.starts_with(toolchain::clang_options::MODULE_OUTPUT) &&
                   ! argument.starts_with("-fpass-plugin="_str) &&
                   argument != toolchain::clang_options::EMBED_ALL_FILES) {
            arguments.push(invocation.arguments[i].clone());
        }
    }
    return arguments;
}

auto ClangToolchain::prepare_frontend_plugin(const CompileInvocation& invocation,
                                             ref<rstd::path::Path>    source,
                                             ref<str> action) -> FrontendPluginInvocation {
    auto arguments = analysis_arguments(invocation);
    arguments.push("-fsyntax-only"_Str);
    arguments.push("-Wno-unused-command-line-argument"_Str);
    return FrontendPluginInvocation {
        .arguments         = rstd::move(arguments),
        .working_directory = invocation.working_directory.clone(),
        .source            = PathBuf::from(source),
        .action            = String::make(action),
    };
}

auto ClangToolchain::prepare_frontend_plugin(
    const cpp::CompileContext&                compile_context,
    ref<rstd::path::Path>                     source,
    ref<rstd::path::Path>                     working_directory,
    const Vec<cpp::ModuleArtifactDependency>& module_dependencies,
    ref<rstd::path::Path>                     plugin,
    ref<str>                                  plugin_name,
    const Vec<String>&                        plugin_arguments,
    ref<str>                                  action,
    const Option<PathBuf>& source_overlay) const -> ToolchainResult<FrontendPluginInvocation> {
    if (compile_context.language.is_C()) {
        return Err(
            ToolchainError::Message("Clang frontend plugins require a C++ compile context"_Str));
    }
    auto command = Vec<String>::make();
    auto context = append_compile_context(command, compile_context, false);
    if (context.is_err()) return Err(rstd::move(context).unwrap_err());
    auto overlay = append_source_overlay(command, source_overlay);
    if (overlay.is_err()) return Err(rstd::move(overlay).unwrap_err());
    for (const auto& dependency : module_dependencies) {
        auto prefix = rstd::format(
            "{}{}=", toolchain::clang_options::MODULE_FILE, dependency.logical_name.as_str());
        auto pushed = toolchain::command::push_path_option(
            command, prefix.as_str(), dependency.path.as_path());
        if (pushed.is_err()) return Err(rstd::move(pushed).unwrap_err());
    }
    auto pushed = toolchain::command::push_path_option(command, "-fplugin="_str, plugin);
    if (pushed.is_err()) return Err(rstd::move(pushed).unwrap_err());
    for (const auto& argument : plugin_arguments) {
        command.push(rstd::format("-fplugin-arg-{}-{}", plugin_name, argument.as_str()));
    }
    toolchain::command::push_option(command, "-fsyntax-only"_str);
    pushed = toolchain::command::push_path(command, source);
    if (pushed.is_err()) return Err(rstd::move(pushed).unwrap_err());
    return Ok(FrontendPluginInvocation {
        .arguments         = rstd::move(command),
        .working_directory = PathBuf::from(working_directory),
        .source            = PathBuf::from(source),
        .action            = String::make(action),
    });
}

auto ClangToolchain::execute_frontend_plugin(const FrontendPluginInvocation& invocation) const
    -> ToolchainResult<rstd::time::Duration> {
    auto output = run_command(
        invocation.arguments, environment_, Some(invocation.working_directory.as_path()));
    if (output.is_err()) {
        return Err(rstd::into<ToolchainError>(rstd::move(output).unwrap_err()));
    }
    if (output->exit_code != i32 {}) {
        return Err(ToolchainError::Message(rstd::format("Clang {} failed for '{}':\n{}",
                                                        invocation.action.as_str(),
                                                        invocation.source.as_path(),
                                                        output->standard_error.as_str())));
    }
    return Ok(output->elapsed);
}

auto ClangToolchain::prepare_compile(const cpp::PreparedUnit&                  prepared,
                                     const cpp::ScanResult&                    scan_result,
                                     const Vec<cpp::ModuleArtifactDependency>& module_dependencies,
                                     cpp::CppCompileDisposition                disposition) const
    -> ToolchainResult<CompileInvocation> {
    if (prepared.unit.context->language.is_C()) {
        if (! scan_result.language.is_C() || ! module_dependencies.is_empty() ||
            ! prepared.unit.language.is_C() ||
            disposition != cpp::CppCompileDisposition::ObjectOnly) {
            return Err(ToolchainError::Message(
                rstd::format("C source '{}' unexpectedly participates in the C++ module graph",
                             prepared.unit.source.as_path())));
        }
        const auto& scan          = scan_result.language.as_C().facts.common;
        auto        staged_object = compile_staging_path(prepared.unit.object.as_path());
        if (staged_object.is_err()) return Err(rstd::move(staged_object).unwrap_err());
        auto command = Vec<String>::make();
        auto context = append_compile_context(command, *prepared.unit.context, false);
        if (context.is_err()) return Err(rstd::move(context).unwrap_err());
        auto overlay = append_source_overlay(command, prepared.unit.source_overlay);
        if (overlay.is_err()) return Err(rstd::move(overlay).unwrap_err());
        for (const auto& macro : scan.external_macros) {
            if (macro.state == frontend::ExternalMacroState::Undefined) continue;
            if (macro.compiler_definition.is_none()) {
                return Err(ToolchainError::Message(
                    "defined external macro has no compiler definition"_Str));
            }
            command.push(rstd::format("-D{}", macro.compiler_definition->as_str()));
        }
        toolchain::command::push_option(command, toolchain::clang_options::COMPILE);
        auto pushed = toolchain::command::push_path(command, prepared.unit.source.as_path());
        if (pushed.is_err()) return Err(rstd::move(pushed).unwrap_err());
        toolchain::command::push_option(command, toolchain::clang_options::OUTPUT);
        pushed = toolchain::command::push_path(command, staged_object->as_path());
        if (pushed.is_err()) return Err(rstd::move(pushed).unwrap_err());
        auto identity = invocation_working_directory(prepared.working_directory.as_path());
        if (identity.is_err()) return Err(rstd::move(identity).unwrap_err());
        return Ok(CompileInvocation {
            .arguments                  = rstd::move(command),
            .working_directory          = prepared.working_directory.clone(),
            .identity_working_directory = rstd::move(identity).unwrap(),
            .staged_object              = Some(rstd::move(staged_object).unwrap()),
            .final_object               = Some(prepared.unit.object.clone()),
            .supports_project_cache     = compiler_identity_.c_verified_driver,
            .supports_shared_cache =
                compiler_identity_.c_verified_driver && prepared.unit.source_overlay.is_none() &&
                ! prepared.unit.context->language.as_C()
                      .options.common.has_explicit_path_mapping() &&
                prepared.unit.context->language.as_C().options.vendor.is_empty(),
        });
    }
    if (! scan_result.language.is_Cpp() || ! prepared.unit.language.is_Cpp()) {
        return Err(ToolchainError::Message(
            rstd::format("C++ source '{}' received C scan facts", prepared.unit.source.as_path())));
    }
    const auto& cpp_context           = prepared.unit.context->language.as_Cpp();
    const auto& source_unit           = prepared.unit.language.as_Cpp();
    const auto& scan                  = scan_result.language.as_Cpp().facts;
    const auto  provides_bmi          = scan.provided.is_some();
    const auto  supports_shared_cache = compiler_identity_.verified_driver &&
                                        prepared.unit.source_overlay.is_none() &&
                                        cpp_context.options.vendor.is_empty() &&
                                        ! cpp_context.options.common.has_explicit_path_mapping() &&
                                        cpp_context.options.codegen.instrumentation.is_empty();
#if defined(__linux__) && defined(__x86_64__)
    auto       version             = compiler_identity_.version.as_str();
    const auto relocate_named_bmis = supports_shared_cache &&
                                     compile_target_.info.platform == TargetPlatform::Linux &&
                                     compile_target_.info.architecture == Architecture::X86_64 &&
                                     (version.starts_with("clang version 22."_str) ||
                                      version.starts_with("clang version 23."_str));
#else
    constexpr auto relocate_named_bmis = false;
#endif
    auto relocatable_cache_arguments = Vec<CompileSharedCacheArgument>::make();
    if (prepared.unit.cpp_dialect == cpp::CppSourceDialect::ObjectiveCpp &&
        (provides_bmi || scan.implementation_module.is_some())) {
        return Err(ToolchainError::Message(
            rstd::format("Objective-C++ source '{}' cannot provide or implement a C++ module",
                         prepared.unit.source.as_path())));
    }
    if ((provides_bmi && disposition == cpp::CppCompileDisposition::ObjectOnly) ||
        (! provides_bmi && disposition != cpp::CppCompileDisposition::ObjectOnly)) {
        return Err(ToolchainError::Message(
            rstd::format("compile output disposition does not match module facts for '{}'",
                         prepared.unit.source.as_path())));
    }
    auto valid = validate(cpp_context.options, cpp_context.bmi);
    if (valid.is_err()) return Err(rstd::move(valid).unwrap_err());
    const auto precompile    = disposition == cpp::CppCompileDisposition::BmiOnly &&
                               cpp_context.bmi.representation == cpp::BmiRepresentation::Reduced &&
                               capabilities_.reduced_bmi_precompile;
    auto       staged_object = Option<PathBuf> {};
    if (! precompile)
        staged_object = Some(rstd_try(compile_staging_path(prepared.unit.object.as_path())));
    auto staged_bmi = Option<PathBuf> {};
    auto command    = Vec<String>::make();
    auto context    = append_compile_context(command, *prepared.unit.context, false);
    if (context.is_err()) return Err(rstd::move(context).unwrap_err());
    if (prepared.unit.cpp_dialect == cpp::CppSourceDialect::ObjectiveCpp) {
        toolchain::command::push_option(command, toolchain::clang_options::LANGUAGE);
        toolchain::command::push_option(command, toolchain::clang_options::OBJECTIVE_CXX_SOURCE);
    }
    auto overlay = append_source_overlay(command, prepared.unit.source_overlay);
    if (overlay.is_err()) return Err(rstd::move(overlay).unwrap_err());
    if (prepared.unit.owner.is_StandardLibrary()) {
        toolchain::command::push_option(command, "-Wno-reserved-module-identifier"_str);
    }
    for (const auto& macro : scan.common.external_macros) {
        if (macro.state == frontend::ExternalMacroState::Undefined) {
            if (macro.compiler_definition.is_some()) {
                return Err(ToolchainError::Message(
                    "undefined external macro has a compiler definition"_Str));
            }
            continue;
        }
        if (macro.compiler_definition.is_none()) {
            return Err(
                ToolchainError::Message("defined external macro has no compiler definition"_Str));
        }
        command.push(rstd::format("-D{}", macro.compiler_definition->as_str()));
    }
    if (scan.provided.is_some()) {
        if (source_unit.bmi.is_none()) {
            return Err(ToolchainError::Message(
                rstd::format("module unit has no BMI output: {}", prepared.unit.source.as_path())));
        }
        staged_bmi = Some(rstd_try(compile_staging_path(source_unit.bmi->path.as_path())));
        toolchain::command::push_option(command, toolchain::clang_options::LANGUAGE);
        toolchain::command::push_option(command, toolchain::clang_options::CXX_MODULE);
        if (! precompile) {
            rstd_try(toolchain::command::push_path_option(
                command, toolchain::clang_options::MODULE_OUTPUT, staged_bmi->as_path()));
            if (relocate_named_bmis)
                relocatable_cache_arguments.push({
                    .index = command.len() - usize(1),
                    .identity =
                        rstd::format("{}<bmi-output>", toolchain::clang_options::MODULE_OUTPUT),
                });
        }
        if (cpp_context.bmi.source_embedding == cpp::BmiSourceEmbeddingPolicy::EmbedAll) {
            toolchain::command::push_option(command, toolchain::clang_options::EMBED_ALL_FILES);
        }
    } else if (scan.implementation_module.is_some()) {
        toolchain::command::push_option(command, toolchain::clang_options::LANGUAGE);
        toolchain::command::push_option(command, toolchain::clang_options::CXX_SOURCE);
    } else if (prepared.unit.cpp_dialect == cpp::CppSourceDialect::Cpp) {
        auto extension      = prepared.unit.source.as_path().extension();
        auto extension_text = extension.is_some() ? (*extension).to_str() : None();
        if (extension_text.is_some() && *extension_text == "cppm"_str) {
            toolchain::command::push_option(command, toolchain::clang_options::LANGUAGE);
            toolchain::command::push_option(command, toolchain::clang_options::CXX_SOURCE);
        }
    }
    for (const auto& dependency : module_dependencies) {
        auto prefix = rstd::format(
            "{}{}=", toolchain::clang_options::MODULE_FILE, dependency.logical_name.as_str());
        auto pushed = toolchain::command::push_path_option(
            command, prefix.as_str(), dependency.path.as_path());
        if (pushed.is_err()) return Err(rstd::move(pushed).unwrap_err());
        if (relocate_named_bmis)
            relocatable_cache_arguments.push({
                .index    = command.len() - usize(1),
                .identity = rstd::format("{}<bmi-input>", prefix.as_str()),
            });
    }
    toolchain::command::push_option(command,
                                    precompile ? toolchain::clang_options::PRECOMPILE_REDUCED_BMI
                                               : toolchain::clang_options::COMPILE);
    auto pushed = toolchain::command::push_path(command, prepared.unit.source.as_path());
    if (pushed.is_err()) return Err(rstd::move(pushed).unwrap_err());
    toolchain::command::push_option(command, toolchain::clang_options::OUTPUT);
    rstd_try(toolchain::command::push_path(
        command, precompile ? staged_bmi->as_path() : staged_object->as_path()));
    if (precompile && relocate_named_bmis)
        relocatable_cache_arguments.push({
            .index    = command.len() - usize(1),
            .identity = "<bmi-output>"_Str,
        });

    auto identity = invocation_working_directory(prepared.working_directory.as_path());
    if (identity.is_err()) return Err(rstd::move(identity).unwrap_err());
    auto shared_cache_inputs = Vec<PathBuf>::with_capacity(module_dependencies.len());
    for (const auto& dependency : module_dependencies)
        shared_cache_inputs.push(dependency.path.clone());
    return Ok(CompileInvocation {
        .arguments                  = rstd::move(command),
        .working_directory          = prepared.working_directory.clone(),
        .identity_working_directory = rstd::move(identity).unwrap(),
        .staged_object              = rstd::move(staged_object),
        .final_object               = disposition == cpp::CppCompileDisposition::BmiOnly
                                          ? Option<PathBuf> {}
                                          : Some(prepared.unit.object.clone()),
        .staged_bmi                 = rstd::move(staged_bmi),
        .final_bmi =
            source_unit.bmi.is_some() ? Some(source_unit.bmi->path.clone()) : Option<PathBuf> {},
        .shared_cache_inputs         = rstd::move(shared_cache_inputs),
        .relocatable_cache_arguments = rstd::move(relocatable_cache_arguments),
        .supports_project_cache      = compiler_identity_.verified_driver,
        .supports_shared_cache       = supports_shared_cache,
    });
}

auto ClangToolchain::prepare_archive(ref<rstd::path::Path> output_path,
                                     const Vec<PathBuf>&   objects,
                                     ref<rstd::path::Path> working_directory) const
    -> ToolchainResult<ArchiveInvocation> {
    auto command = Vec<String>::make();
    rstd_try(toolchain::command::push_path(command, archiver_identity_.executable.as_path()));
    toolchain::command::push_option(command, toolchain::clang_options::ARCHIVE_CREATE);
    rstd_try(toolchain::command::push_path(command, output_path));
    for (const auto& object : objects) {
        rstd_try(toolchain::command::push_path(command, object.as_path()));
    }
    return Ok(ArchiveInvocation {
        .arguments         = rstd::move(command),
        .working_directory = PathBuf::from(working_directory),
        .output            = PathBuf::from(output_path),
        .archiver_identity = archiver_identity_.build_identity.clone(),
    });
}

auto ClangToolchain::execute_archive(const ArchiveInvocation& invocation) const
    -> ToolchainResult<rstd::time::Duration> {
    auto parent = create_parent(invocation.output.as_path());
    if (parent.is_err()) return Err(rstd::move(parent).unwrap_err());
    auto archive_exists = rstd::fs::exists(invocation.output.as_path());
    if (archive_exists.is_err()) {
        return Err(ToolchainError::Io("inspect archive"_Str,
                                      invocation.output.clone(),
                                      rstd::move(archive_exists).unwrap_err()));
    }
    if (*archive_exists) {
        auto removed = rstd::fs::remove_file(invocation.output.as_path());
        if (removed.is_err()) {
            return Err(ToolchainError::Io("replace archive"_Str,
                                          invocation.output.clone(),
                                          rstd::move(removed).unwrap_err()));
        }
    }
    auto output = run_command(
        invocation.arguments, environment_, Some(invocation.working_directory.as_path()));
    if (output.is_err()) {
        return Err(rstd::into<ToolchainError>(rstd::move(output).unwrap_err()));
    }
    auto command_output = rstd::move(output).unwrap();
    if (command_output.exit_code != i32 {}) {
        return Err(ToolchainError::Message(rstd::format("llvm-ar failed for '{}'\n{}\n{}",
                                                        invocation.output.as_path(),
                                                        command_text(invocation.arguments).as_str(),
                                                        command_output.standard_error.as_str())));
    }
    return Ok(command_output.elapsed);
}

auto ClangToolchain::link_executable(ref<rstd::path::Path>              output_path,
                                     const Vec<PathBuf>&                objects,
                                     const Vec<ResolvedLinkInput>&      inputs,
                                     const LinkTargetContext&           context,
                                     const Option<lito::manifest::Lto>& lto,
                                     const lito::link::Requirements&    link_requirements,
                                     const Vec<String>&                 linker_options,
                                     ref<rstd::path::Path>              working_directory,
                                     ClangLinkInvocation*               recorded) const
    -> ToolchainResult<rstd::time::Duration> {
    const auto& target = context.platform.effective_target;
    const auto  wasm_target =
        target.architecture == Architecture::Wasm32 || target.architecture == Architecture::Wasm64;
    const auto  language                  = context.language;
    const auto  standard_library          = context.standard_library;
    const auto& microsoft_runtime_library = context.microsoft_runtime_library;
    const auto  windows_dll = context.output == LinkOutputKind::SharedLibrary && target.is_msvc();
    if (lto.is_some() && *lto != lito::manifest::Lto::Off &&
        ! linker_identity_.capabilities.llvm_lto) {
        return Err(ToolchainError::Message(
            rstd::format("configured {} does not support LLVM LTO option '{}'",
                         linker_family_name(linker_identity_.family),
                         cpp::cpp_lto_option(*lto))));
    }
    if (linker_identity_.family == LinkerFamily::GnuLd &&
        (target.family != TargetFamily::Unix || target.platform == TargetPlatform::Macos ||
         target.triple.as_str() != compiler_identity_.target.as_str())) {
        return Err(ToolchainError::Message(rstd::format(
            "configured GNU ld is only supported for the host ELF target '{}'; requested '{}'",
            compiler_identity_.target,
            target.triple)));
    }
    auto command = Vec<String>::make();
    auto pushed  = toolchain::command::push_path(command,
                                                 language == lito::manifest::PackageLanguage::C
                                                     ? c_compiler_.as_path()
                                                     : compiler_.as_path());
    if (pushed.is_err()) return Err(rstd::move(pushed).unwrap_err());
    command.push(rstd::format("--target={}", target.triple.as_str()));
    if (context.platform.sysroot.is_some()) {
        pushed = toolchain::command::push_path_option(
            command, "--sysroot="_str, context.platform.sysroot->as_path());
        if (pushed.is_err()) return Err(rstd::move(pushed).unwrap_err());
    }
    toolchain::command::push_option(command, toolchain::clang_options::RESOURCE_DIR);
    pushed = toolchain::command::push_path(command, runtime_resource_dir_.as_path());
    if (pushed.is_err()) return Err(rstd::move(pushed).unwrap_err());
    pushed = push_clang_lld_selection(command, linker_identity_.executable.as_path());
    if (pushed.is_err()) return Err(rstd::move(pushed).unwrap_err());
    if (context.wasm.is_some() != wasm_target) {
        return Err(ToolchainError::Message(
            context.wasm.is_some()
                ? rstd::format("toolchain.wasm requires a WebAssembly target, got '{}'",
                               target.triple.as_str())
                : rstd::format("WebAssembly link target '{}' requires toolchain.wasm",
                               target.triple.as_str())));
    }
    if (wasm_target) {
        if (target.architecture != Architecture::Wasm32 ||
            target.operating_system != "unknown"_str || target.environment.is_some()) {
            return Err(ToolchainError::Message(
                rstd::format("bare WebAssembly output currently requires target "
                             "'wasm32-unknown-unknown', got '{}'",
                             target.triple.as_str())));
        }
        if (! link_requirements.runtime_search_paths.is_empty() ||
            ! link_requirements.system_libraries.is_empty() ||
            ! link_requirements.frameworks.is_empty() || link_requirements.posix_threads) {
            return Err(ToolchainError::Message(
                "bare WebAssembly output cannot use native runtime search paths, threads, system libraries or frameworks"_Str));
        }
        if (context.wasm->entry == lito::config::WasmEntry::None) {
            toolchain::command::push_option(command, "-Wl,--no-entry"_str);
        }
        toolchain::command::push_option(command, "-nostdlib"_str);
        if (language == lito::manifest::PackageLanguage::Cpp && context.exceptions) {
            toolchain::clang_options::push_wasm_exception_linker_options(command);
        }
        if (context.wasm->export_memory) {
            toolchain::command::push_option(command, "-Wl,--export-memory"_str);
        }
    }
    if (context.output == LinkOutputKind::LoadableModule &&
        target.platform == TargetPlatform::Macos) {
        toolchain::command::push_option(command, "-bundle"_str);
        toolchain::command::push_option(command, "-Wl,-flat_namespace"_str);
        toolchain::command::push_option(command, "-Wl,-undefined,dynamic_lookup"_str);
    } else if (windows_dll) {
        if (context.import_library.is_none() || context.import_library->as_path() == output_path) {
            return Err(ToolchainError::Message(
                "Windows DLL output requires a separate import library path"_Str));
        }
        toolchain::command::push_option(command, "-shared"_str);
        toolchain::command::push_option(command, toolchain::clang_options::LINKER_ARGUMENT);
        rstd_try(toolchain::command::push_path_option(
            command, "/implib:"_str, context.import_library->as_path()));
    } else if (context.output == LinkOutputKind::SharedLibrary ||
               context.output == LinkOutputKind::LoadableModule) {
        if (! wasm_target && target.family != TargetFamily::Unix) {
            return Err(ToolchainError::Message(rstd::format(
                "shared-library output is unsupported for target '{}'", target.triple.as_str())));
        }
        if (context.soname.is_none() || context.soname->is_empty() ||
            context.soname->as_str().contains("/"_str) ||
            context.soname->as_str().contains("\\"_str)) {
            return Err(
                ToolchainError::Message("shared-library output requires a safe file name"_Str));
        }
        if (target.platform == TargetPlatform::Macos) {
            toolchain::command::push_option(command, "-dynamiclib"_str);
            auto name = rstd::format("@rpath/{}", context.soname->as_str());
            push_linker_value(command, "-install_name"_str, name.as_str());
        } else if (! wasm_target) {
            toolchain::command::push_option(command, "-shared"_str);
            command.push(rstd::format("-Wl,-soname,{}", context.soname->as_str()));
        }
    }
    if (target.is_msvc() && microsoft_runtime_library.is_some() &&
        lito::compiler::microsoft_runtime_library_is_dynamic(*microsoft_runtime_library)) {
        // The GNU clang driver injects libcmt for an MSVC target even when all input objects
        // select the dynamic CRT through -fms-runtime-lib. Suppress only the incompatible
        // static CRT defaults; the object directives select msvcrt or msvcrtd.
        toolchain::command::push_option(command, toolchain::clang_options::LINKER_ARGUMENT);
        toolchain::command::push_option(command, "/nodefaultlib:libcmt"_str);
        toolchain::command::push_option(command, toolchain::clang_options::LINKER_ARGUMENT);
        toolchain::command::push_option(command, "/nodefaultlib:libcmtd"_str);
    }
    if (language == lito::manifest::PackageLanguage::Cpp) {
        toolchain::clang_options::push_standard_library_linker_options(
            command, standard_library, target, context.link_standard_library);
        if (context.link_standard_library && target.platform == TargetPlatform::Android &&
            context.standard_library_runtime == lito::config::StandardLibraryRuntime::Static) {
            toolchain::command::push_option(command, "-static-libstdc++"_str);
        }
    }
    auto lto_option = cpp::cpp_lto_option(lto);
    if (! lto_option.is_empty()) toolchain::command::push_option(command, lto_option);
    if (target.platform == TargetPlatform::Macos) {
        for (const auto& path : link_requirements.runtime_search_paths)
            push_linker_value(command, "-rpath"_str, path.path.as_str());
    }
    const auto runtime_search_position = command.len();
    for (const auto& option : linker_options) command.push(option.clone());
    for (const auto& object : objects) {
        pushed = toolchain::command::push_path(command, object.as_path());
        if (pushed.is_err()) return Err(rstd::move(pushed).unwrap_err());
    }
    for (const auto& input : inputs) {
        if (input.is_External()) {
            for (const auto& token : input.as_External().arguments.tokens) {
                command.push(token.clone());
            }
            continue;
        }
        if (input.is_SharedLibrary()) {
            pushed =
                toolchain::command::push_path(command, input.as_SharedLibrary().library.as_path());
            if (pushed.is_err()) return Err(rstd::move(pushed).unwrap_err());
            continue;
        }
        const auto& archive = input.as_Archive().archive;
        if (archive.mode == LinkArchiveMode::Normal) {
            pushed = toolchain::command::push_path(command, archive.path.as_path());
            if (pushed.is_err()) return Err(rstd::move(pushed).unwrap_err());
            continue;
        }
        if (target.platform == TargetPlatform::Macos) {
            toolchain::command::push_option(command, toolchain::clang_options::LINKER_ARGUMENT);
            toolchain::command::push_option(command, toolchain::clang_options::FORCE_LOAD);
            toolchain::command::push_option(command, toolchain::clang_options::LINKER_ARGUMENT);
            pushed = toolchain::command::push_path(command, archive.path.as_path());
            if (pushed.is_err()) return Err(rstd::move(pushed).unwrap_err());
            continue;
        }
        if (target.family == TargetFamily::Windows) {
            auto text = archive.path.as_path().to_str();
            if (text.is_none()) {
                return Err(ToolchainError::Message(rstd::format(
                    "whole-archive path '{}' is not valid UTF-8", archive.path.as_path())));
            }
            auto option = "/WHOLEARCHIVE:"_Str;
            option.push_str(*text);
            toolchain::command::push_option(command, toolchain::clang_options::LINKER_ARGUMENT);
            command.push(rstd::move(option));
            continue;
        }
        if (target.family != TargetFamily::Unix && ! wasm_target) {
            return Err(ToolchainError::Message(rstd::format(
                "whole-archive linking is unsupported for target '{}'", target.triple.as_str())));
        }
        toolchain::command::push_option(command, toolchain::clang_options::WHOLE_ARCHIVE);
        pushed = toolchain::command::push_path(command, archive.path.as_path());
        if (pushed.is_err()) return Err(rstd::move(pushed).unwrap_err());
        toolchain::command::push_option(command, toolchain::clang_options::NO_WHOLE_ARCHIVE);
    }
    if (target.family == TargetFamily::Windows) {
        auto runtime_name =
            rstd::format("clang_rt.builtins-{}.lib", architecture_name(target.architecture));
        auto runtime_directory =
            runtime_resource_dir_.join(PathBuf::from("lib/windows"_str).as_path());
        auto runtime = runtime_directory.join(PathBuf::from(runtime_name.as_str()).as_path());
        pushed       = toolchain::command::push_path(command, runtime.as_path());
        if (pushed.is_err()) return Err(rstd::move(pushed).unwrap_err());
    }
    if (link_requirements.posix_threads) {
        toolchain::command::push_option(command, "-pthread"_str);
    }
    for (const auto& requirement : link_requirements.system_libraries) {
        if (requirement.name.as_str() == "dl"_str && target.family == TargetFamily::Windows) {
            return Err(ToolchainError::Message(
                rstd::format("system library 'dl' required by {} is unsupported for target '{}'",
                             requirement.source.as_str(),
                             target.triple.as_str())));
        }
        if (requirement.name.as_str() == "dl"_str && target.platform == TargetPlatform::Macos)
            continue;
        toolchain::clang_options::push_system_library(command, requirement.name.as_str(), target);
    }
    if (! link_requirements.frameworks.is_empty() && target.platform != TargetPlatform::Macos) {
        const auto& requirement = link_requirements.frameworks[usize {}];
        return Err(ToolchainError::Message(
            rstd::format("framework '{}' required by {} is unsupported for target '{}'",
                         requirement.name.as_str(),
                         requirement.source.as_str(),
                         target.triple.as_str())));
    }
    for (const auto& requirement : link_requirements.frameworks) {
        toolchain::command::push_option(command, "-framework"_str);
        command.push(requirement.name.clone());
    }
    auto invocation = ClangLinkInvocation {
        .arguments               = rstd::move(command),
        .runtime_search_position = runtime_search_position,
        .working_directory       = PathBuf::from(working_directory),
    };
    auto paths = Vec<String>::make();
    if (lito::artifact::product_format(lito::artifact::ProductKind::Executable, target) ==
        lito::artifact::Format::Elf) {
        for (const auto& path : link_requirements.runtime_search_paths)
            paths.push(path.path.clone());
    }
    if (windows_dll) {
        rstd_try(create_parent(context.import_library->as_path()));
        rstd_try(clear_staged_output(context.import_library->as_path()));
    }
    auto result = execute_clang_link(invocation, output_path, paths, environment_);
    if (result.is_ok() && windows_dll) {
        auto file = rstd::fs::metadata(context.import_library->as_path());
        if (file.is_err() || ! file->is_file()) {
            return Err(ToolchainError::Message(
                rstd::format("Windows DLL link did not produce import library '{}'",
                             context.import_library->as_path())));
        }
    }
    if (result.is_ok() && recorded != nullptr) *recorded = rstd::move(invocation);
    return result;
}

auto execute_clang_link(const ClangLinkInvocation&        invocation,
                        ref<rstd::path::Path>             output_path,
                        const Vec<String>&                runtime_search,
                        const ResolvedProcessEnvironment& environment)
    -> ToolchainResult<rstd::time::Duration> {
    if (invocation.arguments.is_empty() || invocation.runtime_search_position == usize {} ||
        invocation.runtime_search_position > invocation.arguments.len()) {
        return Err(ToolchainError::Message("invalid Clang link invocation"_Str));
    }
    auto parent = create_parent(output_path);
    if (parent.is_err()) return Err(rstd::move(parent).unwrap_err());
    auto command = Vec<String>::make();
    for (usize i {}; i < invocation.runtime_search_position; ++i)
        command.push(invocation.arguments[i].clone());
    if (! runtime_search.is_empty()) {
        toolchain::command::push_option(command, "-Wl,--enable-new-dtags"_str);
        for (const auto& path : runtime_search)
            push_linker_value(command, "--rpath"_str, path.as_str());
    }
    for (auto i = invocation.runtime_search_position; i < invocation.arguments.len(); ++i)
        command.push(invocation.arguments[i].clone());
    toolchain::command::push_option(command, toolchain::clang_options::OUTPUT);
    auto pushed = toolchain::command::push_path(command, output_path);
    if (pushed.is_err()) return Err(rstd::move(pushed).unwrap_err());
    auto output = run_command(command, environment, Some(invocation.working_directory.as_path()));
    if (output.is_err()) {
        return Err(rstd::into<ToolchainError>(rstd::move(output).unwrap_err()));
    }
    auto command_output = rstd::move(output).unwrap();
    if (command_output.exit_code != i32 {}) {
        return Err(ToolchainError::Message(rstd::format("Clang failed to link '{}'\n{}\n{}",
                                                        output_path,
                                                        command_text(command).as_str(),
                                                        command_output.standard_error.as_str())));
    }
    return Ok(command_output.elapsed);
}

auto ClangToolchain::link_shared_library(ref<rstd::path::Path>              output_path,
                                         const Vec<PathBuf>&                objects,
                                         const Vec<ResolvedLinkInput>&      inputs,
                                         LinkTargetContext                  context,
                                         const Option<lito::manifest::Lto>& lto,
                                         const lito::link::Requirements&    link_requirements,
                                         const Vec<String>&                 linker_options,
                                         ref<rstd::path::Path>              working_directory,
                                         ClangLinkInvocation*               recorded) const
    -> ToolchainResult<rstd::time::Duration> {
    context.output = LinkOutputKind::SharedLibrary;
    return link_executable(output_path,
                           objects,
                           inputs,
                           context,
                           lto,
                           link_requirements,
                           linker_options,
                           working_directory,
                           recorded);
}

auto ClangToolchain::link_loadable_module(ref<rstd::path::Path>              output_path,
                                          const Vec<PathBuf>&                objects,
                                          const Vec<ResolvedLinkInput>&      inputs,
                                          LinkTargetContext                  context,
                                          const Option<lito::manifest::Lto>& lto,
                                          const lito::link::Requirements&    link_requirements,
                                          const Vec<String>&                 linker_options,
                                          ref<rstd::path::Path> working_directory) const
    -> ToolchainResult<rstd::time::Duration> {
    context.output = LinkOutputKind::LoadableModule;
    return link_executable(output_path,
                           objects,
                           inputs,
                           context,
                           lto,
                           link_requirements,
                           linker_options,
                           working_directory);
}

auto ClangToolchain::link_elf_shared_library(const ElfSharedLibraryLinkRequest& request) const
    -> ToolchainResult<ElfSharedLibraryArtifact> {
    if (! linker_identity_.capabilities.elf_shared_library) {
        return Err(
            ToolchainError::Message(rstd::format("configured {} cannot link ELF shared libraries",
                                                 linker_family_name(linker_identity_.family))));
    }
    if (compile_target_.info.family != TargetFamily::Unix ||
        compile_target_.info.platform == TargetPlatform::Macos) {
        return Err(ToolchainError::Message(rstd::format(
            "ELF shared-library linking requires a host ELF target; compiler target is '{}'",
            compile_target_.info.triple.as_str())));
    }
    if (request.soname.is_empty() || request.soname.as_str().contains("/"_str) ||
        request.soname.as_str().contains("\\"_str)) {
        return Err(ToolchainError::Message(
            rstd::format("ELF SONAME '{}' must be a file name", request.soname.as_str())));
    }
    auto archive_metadata = rstd::fs::metadata(request.archive.path.as_path());
    if (archive_metadata.is_err()) {
        return Err(ToolchainError::Io("inspect ELF shared-library archive"_Str,
                                      request.archive.path.clone(),
                                      rstd::move(archive_metadata).unwrap_err()));
    }
    if (! archive_metadata->is_file()) {
        return Err(ToolchainError::Message(rstd::format(
            "ELF shared-library archive '{}' must be a file", request.archive.path.as_path())));
    }
    auto archive_contents = rstd::fs::read(request.archive.path.as_path());
    if (archive_contents.is_err()) {
        return Err(ToolchainError::Io("read ELF shared-library archive"_Str,
                                      request.archive.path.clone(),
                                      rstd::move(archive_contents).unwrap_err()));
    }
    auto version_script = rstd::fs::read(request.version_script.as_path());
    if (version_script.is_err()) {
        return Err(ToolchainError::Io("read ELF shared-library version script"_Str,
                                      request.version_script.clone(),
                                      rstd::move(version_script).unwrap_err()));
    }
    auto host = detect_host_info();
    if (host.is_err()) {
        return Err(ToolchainError::Platform(rstd::move(host).unwrap_err()));
    }
    auto platform = resolve_build_platform(*host, compiler_default_, None());
    if (platform.is_err()) {
        return Err(ToolchainError::Platform(rstd::move(platform).unwrap_err()));
    }
    auto version_script_text = request.version_script.as_path().to_str();
    if (version_script_text.is_none()) {
        return Err(ToolchainError::Message(rstd::format(
            "ELF version script path '{}' is not valid UTF-8", request.version_script.as_path())));
    }
    auto inputs = Vec<ResolvedLinkInput>::make();
    inputs.push(ResolvedLinkInput::Archive(LinkArchive {
        .path = request.archive.path.clone(),
        .mode = request.archive.mode,
    }));
    auto linker_options = Vec<String>::make();
    linker_options.push(rstd::format("-Wl,--version-script={}", *version_script_text));
    if (request.allow_missing_version_symbols) linker_options.push("-Wl,--undefined-version"_Str);
    linker_options.push("-Wl,--gc-sections"_Str);
    linker_options.push("-Wl,--no-undefined"_Str);
    auto linked = link_shared_library(request.output.as_path(),
                                      Vec<PathBuf>::make(),
                                      inputs,
                                      LinkTargetContext {
                                          .platform = rstd::move(platform).unwrap(),
                                          .language = lito::manifest::PackageLanguage::C,
                                          .link_standard_library = false,
                                          .soname                = Some(request.soname.clone()),
                                      },
                                      None(),
                                      lito::link::Requirements {},
                                      linker_options,
                                      request.working_directory.as_path());
    if (linked.is_err()) return Err(rstd::move(linked).unwrap_err());
    auto link_identity = rstd::format(
        "lito-elf-shared-link-v2\ncompiler:{}\nlinker:{}\narchive:{}:{}:{}\narchive-mode:{}\n"
        "soname:{}\nversion-script:{}\npolicy:gc-sections,no-undefined",
        compiler_identity_.build_identity.as_str(),
        linker_identity_.build_identity.as_str(),
        request.archive.path.as_path(),
        archive_metadata->size(),
        rstd_try(licrypto::sha256_hex(archive_contents->as_slice())).as_str(),
        request.archive.mode == LinkArchiveMode::Whole ? "whole"_str : "normal"_str,
        request.soname.as_str(),
        rstd_try(licrypto::sha256_hex(version_script->as_slice())).as_str());
    if (request.allow_missing_version_symbols) link_identity.push_str(",undefined-version"_str);
    return Ok(ElfSharedLibraryArtifact {
        .file          = request.output.clone(),
        .soname        = request.soname.clone(),
        .link_identity = rstd::move(link_identity),
        .elapsed       = *linked,
    });
}

auto ClangToolchain::strip_artifact(ref<rstd::path::Path>     output_path,
                                    ref<rstd::path::Path>     stripper,
                                    lito::artifact::StripMode mode,
                                    ref<rstd::path::Path>     working_directory) const
    -> ToolchainResult<rstd::time::Duration> {
    if (mode == lito::artifact::StripMode::None) return Ok(rstd::time::Duration {});
    auto staged = staging_path(output_path);
    if (staged.is_err()) return Err(rstd::move(staged).unwrap_err());
    rstd_try(clear_staged_output(staged->as_path()));
    auto provider = LlvmStrip(PathBuf::from(stripper), environment_);
    auto output   = provider.strip_to(output_path, staged->as_path(), mode, working_directory);
    if (output.is_err()) {
        static_cast<void>(rstd::fs::remove_file(staged->as_path()));
        return Err(rstd::move(output).unwrap_err());
    }
    rstd_try(publish_output(staged->as_path(), output_path));
    return Ok(*output);
}

auto ClangToolchain::query_standard_library_file(ref<str>                      name,
                                                 ref<str>                      stdlib_option,
                                                 ref<str>                      target,
                                                 const cpp::CppCompileOptions& options) const
    -> ToolchainResult<String> {
    auto command = Vec<String>::make();
    rstd_try(toolchain::command::push_path(command, compiler_.as_path()));
    if (! stdlib_option.is_empty()) toolchain::command::push_option(command, stdlib_option);
    command.push(rstd::format("--target={}", target));
    if (options.common.target.sysroot.is_some()) {
        command.push(rstd::format("--sysroot={}", options.common.target.sysroot->as_str()));
    }
    command.push(rstd::format("-print-file-name={}", name));
    auto queried = run_command(command, environment_);
    if (queried.is_err()) {
        return Err(rstd::into<ToolchainError>(rstd::move(queried).unwrap_err()));
    }
    if (queried->exit_code != i32 {}) {
        return Err(ToolchainError::Message(
            rstd::format("cannot resolve C++ standard library file '{}'\n{}\n{}",
                         name,
                         command_text(command).as_str(),
                         queried->standard_error.as_str())));
    }
    return Ok(trim_ascii(rstd::move(queried->standard_output)));
}

auto ClangToolchain::environment_for(const cpp::CompileContext&      compile_context,
                                     ref<rstd::path::Path>           working_directory,
                                     toolchain::PreprocessorLanguage language) const
    -> ToolchainResult<toolchain::SharedPreprocessorEnvironment> {
    auto working_text = working_directory.to_str();
    if (working_text.is_none()) {
        return Err(ToolchainError::Message(rstd::format(
            "preprocessor working directory '{}' is not valid UTF-8", working_directory)));
    }
    for (const auto& existing : preprocessor_environments_) {
        if (existing->key.matches(compile_context.scan_id.as_str(), working_directory, language)) {
            ++toolchain_statistics_.preprocessor_environment_hits;
            return Ok(existing.clone());
        }
    }

    auto builtin_context = make_builtin_context(compile_context, language);
    if (builtin_context.is_err()) {
        return Err(rstd::move(builtin_context).unwrap_err());
    }
    auto builtin_values  = rstd::move(builtin_context).unwrap();
    auto builtin_command = rstd::move(builtin_values.query_command);
    auto builtin_key     = rstd::move(builtin_values.key);
    toolchain_statistics_.ignored_builtin_options += builtin_values.ignored_options;
    auto builtin_environment = Option<toolchain::SharedClangBuiltinEnvironmentSnapshot> {};
    for (const auto& existing : builtin_environment_snapshots_) {
        if (existing->key.as_str() == builtin_key.as_str()) {
            builtin_environment = Some(existing.clone());
            ++toolchain_statistics_.builtin_hits;
            break;
        }
    }
    if (builtin_environment.is_none()) {
        auto queried = toolchain::query_clang_builtin_environment_snapshot(builtin_command,
                                                                           builtin_key.as_str(),
                                                                           builtin_values.semantic,
                                                                           builtin_values.language,
                                                                           working_directory,
                                                                           environment_);
        if (queried.is_err()) return Err(rstd::move(queried).unwrap_err());
        ++toolchain_statistics_.builtin_refreshes;
        ++toolchain_statistics_.builtin_macro_processes;
        ++toolchain_statistics_.builtin_capability_processes;
        toolchain_statistics_.clang_macros += (*queried)->clang_macro_count;
        toolchain_statistics_.native_macro_owners += (*queried)->native_macro_count;
        toolchain_statistics_.clang_capabilities += (*queried)->clang_capability_count;
        toolchain_statistics_.native_capabilities += (*queried)->native_capability_count;
        toolchain_statistics_.builtin_macro_output_bytes += (*queried)->macro_output_bytes;
        toolchain_statistics_.builtin_capability_input_bytes += (*queried)->capability_input_bytes;
        toolchain_statistics_.builtin_capability_output_bytes +=
            (*queried)->capability_output_bytes;
        builtin_environment_snapshots_.push(queried->clone());
        builtin_environment = Some(rstd::move(queried).unwrap());
    }
    auto command = Vec<String>::make();
    auto context = append_compile_context(command, compile_context, true);
    if (context.is_err()) return Err(rstd::move(context).unwrap_err());
    if (compile_context.allows_build_plugin() && preprocessor_plugin_.is_some()) {
        rstd_try(append_plugin_arguments(command, *preprocessor_plugin_));
    }
    ++toolchain_statistics_.preprocessor_environment_queries;
    auto macros = Vec<toolchain::PreprocessorMacroDirective>::make();
    if (compile_context.language.is_C()) {
        for (const auto& macro : compile_context.language.as_C().options.macros) {
            macros.push(toolchain::PreprocessorMacroDirective {
                .defined = macro.action == lito::c::CMacroAction::Define,
                .value   = macro.value.clone(),
            });
        }
    } else {
        for (const auto& macro : compile_context.language.as_Cpp().options.preprocessor.macros) {
            macros.push(toolchain::PreprocessorMacroDirective {
                .defined = macro.action == cpp::CppMacroAction::Define,
                .value   = macro.value.clone(),
            });
        }
    }
    auto queried = toolchain::query_preprocessor_environment(
        command,
        toolchain::PreprocessorEnvironmentKey::make(
            compile_context.scan_id.as_str(), working_directory, language),
        rstd::move(builtin_environment).unwrap(),
        rstd::move(builtin_values.semantic),
        builtin_values.language,
        macros,
        environment_,
        compile_context.language.is_C()
            ? compile_context.language.as_C().options.include_directories
            : compile_context.language.as_Cpp().options.preprocessor.include_directories);
    if (queried.is_err()) return Err(rstd::move(queried).unwrap_err());
    auto environment =
        rstd::sync::Arc<toolchain::PreprocessorEnvironment>::make(rstd::move(queried).unwrap());
    preprocessor_environments_.push(environment.clone());
    return Ok(rstd::move(environment));
}

auto ClangToolchain::make_builtin_context(const cpp::CompileContext&      context,
                                          toolchain::PreprocessorLanguage language) const
    -> ToolchainResult<ClangBuiltinContext> {
    const auto ignored_options = [](const auto& options, usize macro_count) {
        auto count = macro_count + options.diagnostics.options.len();
        for (const auto& warning : options.diagnostics.warnings) {
            if (! warning.affects_scan()) ++count;
        }
        for (const auto& option : options.common.driver_options) {
            if (! option.affects_scan()) ++count;
        }
        for (const auto& mapping : options.common.prefix_maps) {
            if (! mapping.affects_scan()) ++count;
        }
        return count;
    };
    if (context.language.is_C()) {
        if (language != toolchain::PreprocessorLanguage::C) {
            return Err(
                ToolchainError::Message("C compile context requires C preprocessor language"_Str));
        }
        const auto& c       = context.language.as_C().options;
        auto        command = Vec<String>::make();
        auto        pushed  = toolchain::command::push_path(command, c_compiler_.as_path());
        if (pushed.is_err()) return Err(rstd::move(pushed).unwrap_err());
        toolchain::command::push_option(command, toolchain::clang_options::RESOURCE_DIR);
        pushed = toolchain::command::push_path(command, c_resource_dir_.as_path());
        if (pushed.is_err()) return Err(rstd::move(pushed).unwrap_err());
        command.push(rstd::format("{}{}",
                                  toolchain::clang_options::STANDARD,
                                  lito::manifest::c_standard_name(c.standard)));
        append_c_typed_options(command, c, compile_target_.info, true);
        auto key = argument_identity("lito-clang-c-builtin-context-v1"_str, command);
        key.push_ascii('\n');
        key.push_str(compiler_identity_.c_version.as_str());
        key.push_ascii('\n');
        key.push_str(rstd::format("{}:{}:{}",
                                  compiler_identity_.c_size,
                                  compiler_identity_.c_modified_seconds,
                                  compiler_identity_.c_modified_nanoseconds)
                         .as_str());
        return Ok(ClangBuiltinContext {
            .query_command = rstd::move(command),
            .semantic =
                toolchain::BuiltinSemanticContext {
                    .language_standard = String::make(lito::manifest::c_standard_name(c.standard)),
                    .file_paths = toolchain::MacroFilePaths::make(c.common, compile_target_.info),
                    .windows_target = compile_target_.info.family == TargetFamily::Windows,
                },
            .key             = rstd::move(key),
            .language        = toolchain::PreprocessorLanguage::C,
            .ignored_options = ignored_options(c, c.macros.len()),
        });
    }
    const auto& cpp_options = context.language.as_Cpp().options;
    if (language == toolchain::PreprocessorLanguage::C) {
        return Err(
            ToolchainError::Message("C++ compile context cannot use C preprocessor language"_Str));
    }
    if (! cpp::is_supported_cpp_standard(cpp_options.language.standard.as_str())) {
        return Err(ToolchainError::Message(
            rstd::format("unsupported C++ language standard '{}'; expected C++20 or later",
                         cpp_options.language.standard.as_str())));
    }
    auto command = Vec<String>::make();
    auto pushed  = toolchain::command::push_path(command, compiler_.as_path());
    if (pushed.is_err()) {
        return Err(rstd::move(pushed).unwrap_err());
    }
    toolchain::command::push_option(command, toolchain::clang_options::RESOURCE_DIR);
    pushed = toolchain::command::push_path(command, resource_dir_.as_path());
    if (pushed.is_err()) {
        return Err(rstd::move(pushed).unwrap_err());
    }
    command.push(rstd::format(
        "{}{}", toolchain::clang_options::STANDARD, cpp_options.language.standard.as_str()));
    auto stdlib_option = toolchain::clang_options::standard_library(
        cpp_options.abi.standard_library, compile_target_.info);
    if (! stdlib_option.is_empty()) toolchain::command::push_option(command, stdlib_option);
    append_typed_options(command, cpp_options, compile_target_.info, true);
    const auto load_build_plugin = context.allows_build_plugin() && preprocessor_plugin_.is_some();
    if (load_build_plugin) {
        rstd_try(append_plugin_arguments(command, *preprocessor_plugin_));
    }
    auto key = argument_identity("lito-clang-builtin-context-v4"_str, command);
    key.push_str(toolchain::preprocessor_language_name(language));
    key.push_ascii('\n');
    key.push_str(toolchain::CLANG_STANDARD_LIBRARY_CAPABILITY_ID);
    key.push_ascii('\n');
    key.push_str(compiler_identity_.version.as_str());
    key.push_ascii('\n');
    key.push_str(rstd::format("{}:{}:{}",
                              compiler_identity_.size,
                              compiler_identity_.modified_seconds,
                              compiler_identity_.modified_nanoseconds)
                     .as_str());
    if (load_build_plugin) {
        key.push_ascii('\n');
        key.push_str(preprocessor_plugin_->identity.as_str());
    }
    return Ok(ClangBuiltinContext {
        .query_command = rstd::move(command),
        .semantic =
            toolchain::BuiltinSemanticContext {
                .language_standard = cpp_options.language.standard.clone(),
                .rtti              = cpp_options.language.rtti,
                .exceptions        = cpp_options.language.exceptions,
                .file_paths =
                    toolchain::MacroFilePaths::make(cpp_options.common, compile_target_.info),
                .windows_target = compile_target_.info.family == TargetFamily::Windows,
            },
        .key             = rstd::move(key),
        .language        = language,
        .ignored_options = ignored_options(cpp_options, cpp_options.preprocessor.macros.len()),
    });
}

auto ClangToolchain::append_compile_context(Vec<String>&               command,
                                            const cpp::CompileContext& context,
                                            bool semantic_only) const -> ToolchainResult<empty> {
    if (context.language.is_C()) {
        const auto& c      = context.language.as_C().options;
        auto        pushed = toolchain::command::push_path(command, c_compiler_.as_path());
        if (pushed.is_err()) return pushed;
        toolchain::command::push_option(command, toolchain::clang_options::RESOURCE_DIR);
        pushed = toolchain::command::push_path(command, c_resource_dir_.as_path());
        if (pushed.is_err()) return pushed;
        command.push(rstd::format("{}{}",
                                  toolchain::clang_options::STANDARD,
                                  lito::manifest::c_standard_name(c.standard)));
        append_c_typed_options(command, c, compile_target_.info, semantic_only);
        for (const auto& macro : c.macros) {
            command.push(
                rstd::format("{}{}",
                             macro.action == lito::c::CMacroAction::Define ? "-D"_str : "-U"_str,
                             macro.value.as_str()));
        }
        return append_include_directories(command, c.include_directories);
    }
    const auto& cpp_context = context.language.as_Cpp();
    const auto& cpp_options = cpp_context.options;
    auto        pushed      = toolchain::command::push_path(command, compiler_.as_path());
    if (pushed.is_err()) return pushed;
    toolchain::command::push_option(command, toolchain::clang_options::RESOURCE_DIR);
    pushed = toolchain::command::push_path(command, resource_dir_.as_path());
    if (pushed.is_err()) return pushed;
    command.push(rstd::format(
        "{}{}", toolchain::clang_options::STANDARD, cpp_options.language.standard.as_str()));
    auto stdlib_option = toolchain::clang_options::standard_library(
        cpp_options.abi.standard_library, compile_target_.info);
    if (! stdlib_option.is_empty()) toolchain::command::push_option(command, stdlib_option);
    toolchain::command::push_option(command,
                                    toolchain::clang_options::bmi(cpp_context.bmi.representation));
    append_typed_options(command, cpp_options, compile_target_.info, semantic_only);
    for (const auto& macro : cpp_options.preprocessor.macros) {
        command.push(rstd::format("{}{}",
                                  macro.action == cpp::CppMacroAction::Define ? "-D"_str : "-U"_str,
                                  macro.value.as_str()));
    }
    return append_include_directories(command, cpp_options.preprocessor.include_directories);
}

} // namespace lito
