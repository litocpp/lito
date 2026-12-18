module;
#include <rstd/macro.hpp>

export module lito.toolchain.clang:sdk;

import rstd;
import lito.cpp;
import lito.core;
import lito.tools;
import lito.toolchain.common;
import lito.system;
import :sdk_catalog;
import :toolchain;

using namespace rstd::prelude;
using namespace lito::system;
using namespace rstd::literals;

namespace lito
{

auto require_sdk_file(ref<rstd::path::Path> path, ref<str> description) -> ToolchainResult<empty> {
    auto metadata = rstd::fs::metadata(path);
    if (metadata.is_err()) {
        return Err(ToolchainError::Io(rstd::format("inspect {}", description),
                                      PathBuf::from(path),
                                      rstd::move(metadata).unwrap_err()));
    }
    if (! metadata->is_file()) {
        return Err(
            ToolchainError::Message(rstd::format("{} '{}' is not a file", description, path)));
    }
    return Ok(empty {});
}

auto require_sdk_directory(ref<rstd::path::Path> path, ref<str> description)
    -> ToolchainResult<empty> {
    auto metadata = rstd::fs::metadata(path);
    if (metadata.is_err()) {
        return Err(ToolchainError::Io(rstd::format("inspect {}", description),
                                      PathBuf::from(path),
                                      rstd::move(metadata).unwrap_err()));
    }
    if (! metadata->is_dir()) {
        return Err(
            ToolchainError::Message(rstd::format("{} '{}' is not a directory", description, path)));
    }
    return Ok(empty {});
}

auto require_contained_sdk_file(ref<rstd::path::Path> prefix,
                                ref<rstd::path::Path> path,
                                ref<str>              description) -> ToolchainResult<empty> {
    rstd_try(require_sdk_file(path, description));
    auto canonical = rstd::fs::canonicalize(path);
    if (canonical.is_err()) {
        return Err(ToolchainError::Io(rstd::format("resolve {}", description),
                                      PathBuf::from(path),
                                      rstd::move(canonical).unwrap_err()));
    }
    if (! canonical->as_path().starts_with(prefix)) {
        return Err(ToolchainError::Message(rstd::format(
            "{} '{}' escapes LLVM SDK prefix '{}'", description, canonical->as_path(), prefix)));
    }
    return Ok(empty {});
}

auto require_contained_sdk_directory(ref<rstd::path::Path> prefix,
                                     ref<rstd::path::Path> path,
                                     ref<str> description) -> ToolchainResult<PathBuf> {
    rstd_try(require_sdk_directory(path, description));
    auto canonical = rstd::fs::canonicalize(path);
    if (canonical.is_err()) {
        return Err(ToolchainError::Io(rstd::format("resolve {}", description),
                                      PathBuf::from(path),
                                      rstd::move(canonical).unwrap_err()));
    }
    if (! canonical->as_path().starts_with(prefix)) {
        return Err(ToolchainError::Message(rstd::format(
            "{} '{}' escapes LLVM SDK prefix '{}'", description, canonical->as_path(), prefix)));
    }
    return Ok(rstd::move(canonical).unwrap());
}

} // namespace lito

export namespace lito
{

struct ClangSdkLayout {
    PathBuf cmake;
    PathBuf clang_cpp;
    PathBuf llvm_config;
};

struct LlvmHeaders {
    PathBuf prefix;
    PathBuf llvm_config;
    PathBuf include_directory;
    String  identity;
};

struct ClangSdk {
    LlvmHeaders                   headers;
    PathBuf                       cmake_search_path;
    PathBuf                       clang_cpp;
    Option<PathBuf>               plugin_link_library;
    lito::config::StandardLibrary standard_library { lito::config::StandardLibrary::Libstdcxx };
    bool                          exceptions { false };
    bool                          rtti { false };
    String                        identity;
};

struct LlvmSdkCertification {
    String                        compiler_version;
    lito::config::StandardLibrary standard_library { lito::config::StandardLibrary::Libstdcxx };
    bool                          exceptions { false };
    bool                          rtti { false };
    String                        identity;
};

auto query_llvm_config(ref<rstd::path::Path>             executable,
                       ref<str>                          option,
                       ref<str>                          description,
                       const ResolvedProcessEnvironment& environment) -> ToolchainResult<String> {
    auto command = Vec<String>::make();
    rstd_try(toolchain::command::push_path(command, executable));
    toolchain::command::push_option(command, option);
    return toolchain::command::tool_output(rstd::move(command), description, environment);
}

auto inspect_llvm_headers(const CompilerIdentity&           compiler,
                          ref<rstd::path::Path>             prefix,
                          ref<rstd::path::Path>             config_path,
                          const ResolvedProcessEnvironment& environment)
    -> ToolchainResult<LlvmHeaders> {
    auto canonical_prefix = rstd::fs::canonicalize(prefix);
    if (canonical_prefix.is_err()) {
        return Err(ToolchainError::Io("resolve Clang SDK prefix"_Str,
                                      PathBuf::from(prefix),
                                      rstd::move(canonical_prefix).unwrap_err()));
    }
    auto llvm_config = canonical_prefix->join(config_path);
    rstd_try(require_contained_sdk_file(
        canonical_prefix->as_path(), llvm_config.as_path(), "llvm-config"_str));
    auto include_text = rstd_try(query_llvm_config(llvm_config.as_path(),
                                                   "--includedir"_str,
                                                   "query LLVM SDK include directory"_str,
                                                   environment));
    auto include_path = PathBuf::from(include_text.as_str());
    if (! include_path.as_path().is_absolute()) {
        include_path = canonical_prefix->join(include_path.as_path());
    }
    auto include_directory = rstd_try(require_contained_sdk_directory(
        canonical_prefix->as_path(), include_path.as_path(), "Clang SDK include directory"_str));
    auto config_header =
        include_directory.join(PathBuf::from("llvm/Config/llvm-config.h"_str).as_path());
    rstd_try(require_contained_sdk_file(
        canonical_prefix->as_path(), config_header.as_path(), "LLVM configuration header"_str));
    auto identity = rstd::format("llvm-headers-v1\ncompiler={}\ninclude={}",
                                 compiler.build_identity.as_str(),
                                 include_directory.as_path());
    return Ok(LlvmHeaders {
        .prefix            = rstd::move(canonical_prefix).unwrap(),
        .llvm_config       = rstd::move(llvm_config),
        .include_directory = rstd::move(include_directory),
        .identity          = rstd::move(identity),
    });
}

auto inspect_clang_sdk(const CompilerIdentity&           compiler,
                       const TargetInfo&                 target,
                       ref<rstd::path::Path>             prefix,
                       const ClangSdkLayout&             layout,
                       const ResolvedProcessEnvironment& environment) -> ToolchainResult<ClangSdk> {
    auto headers =
        rstd_try(inspect_llvm_headers(compiler, prefix, layout.llvm_config.as_path(), environment));
    const auto& canonical_prefix  = headers.prefix;
    auto        cmake_search_path = canonical_prefix.join(layout.cmake.as_path());
    auto        clang_config =
        cmake_search_path.join(PathBuf::from("clang/ClangConfig.cmake"_str).as_path());
    auto clang_cpp = canonical_prefix.join(layout.clang_cpp.as_path());
    rstd_try(require_contained_sdk_file(
        canonical_prefix.as_path(), clang_config.as_path(), "Clang CMake package"_str));
    rstd_try(require_contained_sdk_file(
        canonical_prefix.as_path(), clang_cpp.as_path(), "libclang-cpp"_str));
    auto plugin_header = headers.include_directory.join(
        PathBuf::from("clang/Frontend/FrontendPluginRegistry.h"_str).as_path());
    rstd_try(require_contained_sdk_file(
        canonical_prefix.as_path(), plugin_header.as_path(), "Clang frontend plugin header"_str));

    auto plugin_link_library = Option<PathBuf> {};
    if (target.family == TargetFamily::Windows) {
        auto import_library =
            canonical_prefix.join(PathBuf::from("lib/clang-cpp.lib"_str).as_path());
        rstd_try(require_contained_sdk_file(
            canonical_prefix.as_path(), import_library.as_path(), "Clang C++ import library"_str));
        plugin_link_library = Some(rstd::move(import_library));
    }

    auto cxxflags         = rstd_try(query_llvm_config(headers.llvm_config.as_path(),
                                                       "--cxxflags"_str,
                                                       "query Clang SDK C++ flags"_str,
                                                       environment));
    auto standard_library = rstd_try(
        resolve_standard_library_selection(lito::config::StandardLibrarySelection::Auto, target));
    if (! target.is_msvc()) {
        if (cxxflags.as_str().contains("-stdlib=libc++"_str)) {
            standard_library = lito::config::StandardLibrary::Libcxx;
        } else if (cxxflags.as_str().contains("-stdlib=libstdc++"_str)) {
            standard_library = lito::config::StandardLibrary::Libstdcxx;
        }
    }
    auto exceptions = ! cxxflags.as_str().contains("-fno-exceptions"_str) &&
                      ! cxxflags.as_str().contains("/EHs-c-"_str);
    auto rtti =
        ! cxxflags.as_str().contains("-fno-rtti"_str) && ! cxxflags.as_str().contains("/GR-"_str);
    auto library_metadata = rstd::fs::metadata(clang_cpp.as_path());
    if (library_metadata.is_err()) {
        return Err(ToolchainError::Io("inspect libclang-cpp identity"_Str,
                                      clang_cpp.clone(),
                                      rstd::move(library_metadata).unwrap_err()));
    }
    auto identity = rstd::format("clang-sdk-v2\ncompiler={}\ninclude={}\nlibrary={}\nsize={}\n"
                                 "plugin-link={}\ncxxflags={}",
                                 compiler.build_identity.as_str(),
                                 headers.include_directory.as_path(),
                                 clang_cpp.as_path(),
                                 library_metadata->len(),
                                 plugin_link_library.is_some()
                                     ? plugin_link_library->as_path().to_string_lossy().as_str()
                                     : "<host-symbols>"_str,
                                 cxxflags.as_str());
    return Ok(ClangSdk {
        .headers             = rstd::move(headers),
        .cmake_search_path   = rstd::move(cmake_search_path),
        .clang_cpp           = rstd::move(clang_cpp),
        .plugin_link_library = rstd::move(plugin_link_library),
        .standard_library    = standard_library,
        .exceptions          = exceptions,
        .rtti                = rtti,
        .identity            = rstd::move(identity),
    });
}

auto attach_llvm_headers(cpp::CompileContext& context,
                         const LlvmHeaders&   sdk,
                         bool                 include_directory) -> ToolchainResult<empty> {
    if (! context.language.is_Cpp()) {
        return Err(ToolchainError::Message("LLVM headers require a C++ compile context"_Str));
    }
    if (include_directory) {
        auto& includes = context.language.as_Cpp().options.preprocessor.include_directories;
        auto  present  = false;
        for (const auto& include : includes) {
            if (include.path.as_path() == sdk.include_directory.as_path()) {
                present = true;
                break;
            }
        }
        if (! present) {
            includes.push(cpp::CppIncludeDirectory {
                .path = sdk.include_directory.clone(),
                .kind = cpp::CppIncludeDirectoryKind::System,
            });
        }
    }
    auto identity_present = false;
    for (const auto& identity : context.external_identities) {
        if (identity == sdk.identity.as_str()) {
            identity_present = true;
            break;
        }
    }
    if (! identity_present) context.external_identities.push(sdk.identity.clone());
    cpp::refresh_compile_context_identity(context);
    return Ok(empty {});
}

auto llvm_header_root(const LlvmHeaders& sdk, const lito::package::PackageTargetId& target)
    -> cpp::ResolvedHeaderRoot {
    return cpp::ResolvedHeaderRoot {
        .root       = sdk.include_directory.clone(),
        .owner      = cpp::HeaderOwner::Toolchain(sdk.identity.clone()),
        .access     = cpp::HeaderAccess::TargetPrivate(target.clone()),
        .kind       = cpp::HeaderIncludeKind::System,
        .provenance = "LLVM SDK"_Str,
    };
}

auto llvm_config_path(const TargetInfo& target) -> PathBuf {
    return PathBuf::from(target.family == TargetFamily::Windows ? "bin/llvm-config.exe"_str
                                                                : "bin/llvm-config"_str);
}

} // namespace lito

namespace lito
{

struct CompilerSdkLocation {
    TargetInfo            target;
    ref<rstd::path::Path> prefix;
    PathBuf               llvm_config;
};

auto resource_sdk_prefix(ref<rstd::path::Path> directory) -> Option<ref<rstd::path::Path>> {
    if (! directory.is_absolute()) return None();
    auto version = directory.file_name();
    if (version.is_none()) return None();
    auto text = version->to_str();
    if (text.is_none() || (lito::parse::parse_canonical_u64_decimal(*text).is_err() &&
                           parse_llvm_version(*text).is_err()))
        return None();

    auto clang = directory.parent();
    if (clang.is_none()) return None();
    auto clang_name = clang->file_name();
    if (clang_name.is_none() || *clang_name != "clang"_str) return None();
    auto library = clang->parent();
    if (library.is_none()) return None();
    auto name = library->file_name();
    if (name.is_none() || (*name != "lib"_str && *name != "lib64"_str)) return None();
    return library->parent();
}

auto locate_compiler_sdk(const CompilerIdentity& compiler) -> ToolchainResult<CompilerSdkLocation> {
    auto binary_directory = compiler.path.as_path().parent();
    if (binary_directory.is_none()) {
        return Err(ToolchainError::Message(rstd::format(
            "Clang executable '{}' has no parent directory", compiler.path.as_path())));
    }
    auto prefix = binary_directory->parent();
    if (prefix.is_none()) {
        return Err(ToolchainError::Message(
            rstd::format("Clang executable '{}' has no SDK prefix", compiler.path.as_path())));
    }
    auto target = parse_target_info(compiler.target.as_str());
    if (target.is_err()) return Err(ToolchainError::Platform(rstd::move(target).unwrap_err()));
    auto config_path = llvm_config_path(*target);

    // A wrapper can live outside the installation reported by Clang.
    auto resource_prefix = resource_sdk_prefix(compiler.resource_directory.as_path());
    if (resource_prefix.is_some() && *resource_prefix != *prefix) {
        auto config = PathBuf::from(*prefix).join(config_path.as_path());
        auto entry  = rstd::fs::symlink_metadata(config.as_path());
        if (entry.is_err() &&
            entry.unwrap_err().kind() ==
                rstd::io::error::ErrorKind { rstd::io::error::ErrorKind::NotFound }) {
            prefix = resource_prefix;
        }
    }
    return Ok(CompilerSdkLocation {
        .target      = rstd::move(target).unwrap(),
        .prefix      = *prefix,
        .llvm_config = rstd::move(config_path),
    });
}

} // namespace lito

export namespace lito
{

auto compiler_sdk_prefix(const CompilerIdentity& compiler)
    -> ToolchainResult<ref<rstd::path::Path>> {
    auto sdk = rstd_try(locate_compiler_sdk(compiler));
    return Ok(sdk.prefix);
}

auto resolve_llvm_headers(const CompilerIdentity&           compiler,
                          const ResolvedProcessEnvironment& environment)
    -> ToolchainResult<LlvmHeaders> {
    auto sdk = rstd_try(locate_compiler_sdk(compiler));
    return inspect_llvm_headers(compiler, sdk.prefix, sdk.llvm_config.as_path(), environment);
}

auto resolve_clang_sdk(const CompilerIdentity&           compiler,
                       const ResolvedProcessEnvironment& environment) -> ToolchainResult<ClangSdk> {
    auto sdk                = rstd_try(locate_compiler_sdk(compiler));
    auto clang_cpp_filename = lito::system::plugin_filename("clang-cpp"_str, sdk.target);
    auto library_directory =
        PathBuf::from(sdk.target.family == TargetFamily::Windows ? "bin"_str : "lib"_str);
    auto layout = ClangSdkLayout {
        .cmake       = PathBuf::from("lib/cmake"_str),
        .clang_cpp   = library_directory.join(PathBuf::from(clang_cpp_filename.as_str()).as_path()),
        .llvm_config = rstd::move(sdk.llvm_config),
    };
    if (sdk.target.family != TargetFamily::Windows) {
        auto prefix_path = PathBuf::from(sdk.prefix);
        auto default_config =
            prefix_path.join(PathBuf::from("lib/cmake/clang/ClangConfig.cmake"_str).as_path());
        auto multilib_config =
            prefix_path.join(PathBuf::from("lib64/cmake/clang/ClangConfig.cmake"_str).as_path());
        auto default_exists  = rstd::fs::exists(default_config.as_path());
        auto multilib_exists = rstd::fs::exists(multilib_config.as_path());
        if (default_exists.is_ok() && multilib_exists.is_ok() && ! *default_exists &&
            *multilib_exists) {
            layout.cmake     = PathBuf::from("lib64/cmake"_str);
            layout.clang_cpp = PathBuf::from("lib64"_str)
                                   .join(PathBuf::from(clang_cpp_filename.as_str()).as_path());
        }
    }
    return inspect_clang_sdk(compiler, sdk.target, sdk.prefix, layout, environment);
}

auto clang_sdk_version(const ClangSdk& sdk, const ResolvedProcessEnvironment& environment)
    -> ToolchainResult<String> {
    auto command = Vec<String>::make();
    rstd_try(toolchain::command::push_path(command, sdk.headers.llvm_config.as_path()));
    toolchain::command::push_option(command, "--version"_str);
    return toolchain::command::tool_output(
        rstd::move(command), "llvm-config --version"_str, environment);
}

auto verify_clang_sdk_version(const ClangSdk&                   sdk,
                              const CompilerIdentity&           compiler,
                              const ResolvedProcessEnvironment& environment)
    -> ToolchainResult<empty> {
    auto reported = compiler.version.as_str().split_once("clang version "_str);
    if (reported.is_none()) {
        return Err(ToolchainError::Message("cannot parse the Clang version"_Str));
    }
    auto version = reported->get<1>();
    if (auto earlier = version.split_once("\n"_str); earlier.is_some()) version = earlier->get<0>();
    if (auto suffix = version.split_once(" "_str); suffix.is_some()) version = suffix->get<0>();
    auto clang_version = trim_ascii(String::make(version));
    auto sdk_version   = rstd_try(clang_sdk_version(sdk, environment));
    if (sdk_version.as_str() != clang_version.as_str()) {
        return Err(ToolchainError::Message(
            rstd::format("LLVM SDK version '{}' does not match Clang version '{}'",
                         sdk_version.as_str(),
                         clang_version.as_str())));
    }
    return Ok(empty {});
}

auto certify_llvm_sdk(ref<rstd::path::Path>             prefix,
                      ref<str>                          expected_version,
                      const LlvmSdkPaths&               paths,
                      const ResolvedProcessEnvironment& environment)
    -> ToolchainResult<LlvmSdkCertification> {
    auto certification_environment           = environment.without_variable("LD_LIBRARY_PATH"_str);
    constexpr ref<str> removed_environment[] = {
        "LD_PRELOAD"_str,
        "LD_AUDIT"_str,
        "DYLD_LIBRARY_PATH"_str,
        "DYLD_FRAMEWORK_PATH"_str,
        "DYLD_INSERT_LIBRARIES"_str,
    };
    for (const auto key : removed_environment) {
        certification_environment = certification_environment.without_variable(key);
    }
    auto canonical_prefix = rstd::fs::canonicalize(prefix);
    if (canonical_prefix.is_err()) {
        return Err(ToolchainError::Io("resolve LLVM SDK prefix"_Str,
                                      PathBuf::from(prefix),
                                      rstd::move(canonical_prefix).unwrap_err()));
    }
    const auto absolute = [&](ref<rstd::path::Path> relative) {
        return canonical_prefix->join(relative);
    };
    auto cc       = absolute(paths.cc.as_path());
    auto cxx      = absolute(paths.cxx.as_path());
    auto linker   = absolute(paths.linker.as_path());
    auto archiver = absolute(paths.archiver.as_path());
    auto strip    = absolute(paths.strip.as_path());
    auto format   = absolute(paths.format.as_path());
    rstd_try(
        require_contained_sdk_file(canonical_prefix->as_path(), cc.as_path(), "C compiler"_str));
    rstd_try(
        require_contained_sdk_file(canonical_prefix->as_path(), cxx.as_path(), "C++ compiler"_str));
    rstd_try(
        require_contained_sdk_file(canonical_prefix->as_path(), linker.as_path(), "linker"_str));
    rstd_try(require_contained_sdk_file(
        canonical_prefix->as_path(), archiver.as_path(), "archiver"_str));
    rstd_try(
        require_contained_sdk_file(canonical_prefix->as_path(), strip.as_path(), "strip tool"_str));
    rstd_try(require_contained_sdk_file(
        canonical_prefix->as_path(), format.as_path(), "format tool"_str));
    auto toolchain_spec = lito::config::ToolchainSpec {
        .cc  = rstd::move(cc),
        .cxx = rstd::move(cxx),
        .ld  = rstd::move(linker),
        .ar  = rstd::move(archiver),
    };
    auto toolchain = ClangToolchain::create(toolchain_spec, certification_environment);
    if (toolchain.is_err()) return Err(rstd::move(toolchain).unwrap_err());
    auto version_marker = rstd::format("clang version {}", expected_version);
    if (! toolchain->compiler_identity().version.as_str().contains(version_marker.as_str())) {
        return Err(ToolchainError::Message(
            rstd::format("LLVM SDK compiler version does not match catalog version '{}': {}",
                         expected_version,
                         toolchain->compiler_identity().version.as_str())));
    }
    auto sdk = inspect_clang_sdk(toolchain->compiler_identity(),
                                 toolchain->target_info(),
                                 canonical_prefix->as_path(),
                                 ClangSdkLayout {
                                     .cmake       = paths.cmake.clone(),
                                     .clang_cpp   = paths.clang_cpp.clone(),
                                     .llvm_config = paths.llvm_config.clone(),
                                 },
                                 certification_environment);
    if (sdk.is_err()) return Err(rstd::move(sdk).unwrap_err());

    const auto probe_llvm_tool = [&](ref<rstd::path::Path> executable,
                                     ref<str>              description) -> ToolchainResult<String> {
        auto command = Vec<String>::make();
        rstd_try(lito::toolchain::command::push_path(command, executable));
        lito::toolchain::command::push_option(command, "--version"_str);
        return lito::toolchain::command::tool_output(
            rstd::move(command), description, certification_environment);
    };
    auto ar_version = probe_llvm_tool(toolchain_spec.ar.as_path(), "llvm-ar --version"_str);
    if (ar_version.is_err()) return Err(rstd::move(ar_version).unwrap_err());
    if (! ar_version->as_str().contains("LLVM"_str)) {
        return Err(ToolchainError::Message("configured archiver is not llvm-ar"_Str));
    }
    auto strip_version = probe_llvm_tool(strip.as_path(), "llvm-strip --version"_str);
    if (strip_version.is_err()) return Err(rstd::move(strip_version).unwrap_err());
    if (! strip_version->as_str().contains("LLVM"_str)) {
        return Err(ToolchainError::Message("configured strip tool is not llvm-strip"_Str));
    }
    auto formatter = lito::tools::ClangFormat::create(format.as_path(), certification_environment);
    if (formatter.is_err()) {
        return Err(rstd::into<ToolchainError>(rstd::move(formatter).unwrap_err()));
    }

    auto llvm_version = clang_sdk_version(*sdk, certification_environment);
    if (llvm_version.is_err()) return Err(rstd::move(llvm_version).unwrap_err());
    if (llvm_version->as_str() != expected_version) {
        return Err(ToolchainError::Message(rstd::format(
            "llvm-config reports '{}', expected '{}'", llvm_version->as_str(), expected_version)));
    }
    auto probe_directory = rstd::fs::TempDir::make("lito-llvm-sdk-certify"_str);
    if (probe_directory.is_err()) {
        return Err(ToolchainError::Io("create LLVM SDK certification directory"_Str,
                                      rstd::env::temp_dir(),
                                      rstd::move(probe_directory).unwrap_err()));
    }
    auto probe_name =
        toolchain->target_info().family == TargetFamily::Windows ? "probe.exe"_str : "probe"_str;
    auto probe_output =
        PathBuf::from(probe_directory->path()).join(PathBuf::from(probe_name).as_path());
    auto probe_command = Vec<String>::make();
    rstd_try(lito::toolchain::command::push_path(probe_command, toolchain->cc_path()));
    rstd_try(
        push_clang_lld_selection(probe_command, toolchain->linker_identity().executable.as_path()));
    lito::toolchain::command::push_option(probe_command, "-x"_str);
    lito::toolchain::command::push_option(probe_command, "c"_str);
    lito::toolchain::command::push_option(probe_command, "-"_str);
    lito::toolchain::command::push_option(probe_command, "-o"_str);
    rstd_try(lito::toolchain::command::push_path(probe_command, probe_output.as_path()));
    auto linked = run_command_with_input(probe_command,
                                         "int main(void) { return 0; }\n"_str,
                                         certification_environment,
                                         Some(probe_directory->path()));
    if (linked.is_err()) return Err(rstd::into<ToolchainError>(rstd::move(linked).unwrap_err()));
    if (linked->exit_code != i32 {}) {
        return Err(ToolchainError::Execution("LLVM SDK host executable link"_Str,
                                             linked->exit_code,
                                             rstd::move(linked->standard_output),
                                             rstd::move(linked->standard_error)));
    }
    auto execute_command = Vec<String>::make();
    rstd_try(lito::toolchain::command::push_path(execute_command, probe_output.as_path()));
    auto executed =
        run_command(execute_command, certification_environment, Some(probe_directory->path()));
    if (executed.is_err()) {
        return Err(rstd::into<ToolchainError>(rstd::move(executed).unwrap_err()));
    }
    if (executed->exit_code != i32 {}) {
        return Err(ToolchainError::Execution("LLVM SDK host executable probe"_Str,
                                             executed->exit_code,
                                             rstd::move(executed->standard_output),
                                             rstd::move(executed->standard_error)));
    }
    auto probe_path = PathBuf::from(probe_directory->path());
    auto closed     = probe_directory->close();
    if (closed.is_err()) {
        return Err(ToolchainError::Io("remove LLVM SDK certification directory"_Str,
                                      rstd::move(probe_path),
                                      rstd::move(closed).unwrap_err()));
    }
    return Ok(LlvmSdkCertification {
        .compiler_version = rstd::move(llvm_version).unwrap(),
        .standard_library = sdk->standard_library,
        .exceptions       = sdk->exceptions,
        .rtti             = sdk->rtti,
        .identity         = sdk->identity.clone(),
    });
}

} // namespace lito
