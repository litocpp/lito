module;
#include <rstd/enum.hpp>

export module lito.core:config.toolchain;

import rstd;
import lito.system;

using namespace rstd::prelude;
using PathBuf = rstd::path::PathBuf;
using namespace rstd::literals;

export namespace lito::config
{

enum class ToolchainEnvironmentVariable
{
    CFlags,
    CxxFlags,
    LdFlags,
};

constexpr auto toolchain_environment_variable_name(ToolchainEnvironmentVariable value) noexcept
    -> ref<str> {
    switch (value) {
    case ToolchainEnvironmentVariable::CFlags: return "CFLAGS"_str;
    case ToolchainEnvironmentVariable::CxxFlags: return "CXXFLAGS"_str;
    case ToolchainEnvironmentVariable::LdFlags: return "LDFLAGS"_str;
    }
    return ""_str;
}

enum class StandardLibrary
{
    Libstdcxx,
    Libcxx,
    Msvc,
};

constexpr auto standard_library_name(StandardLibrary value) noexcept -> ref<str> {
    switch (value) {
    case StandardLibrary::Libstdcxx: return "libstdc++"_str;
    case StandardLibrary::Libcxx: return "libc++"_str;
    case StandardLibrary::Msvc: return "msvc"_str;
    }
    return ""_str;
}

auto parse_standard_library(ref<str> value) noexcept -> Option<StandardLibrary> {
    if (value == standard_library_name(StandardLibrary::Libcxx)) {
        return Some(StandardLibrary::Libcxx);
    }
    if (value == standard_library_name(StandardLibrary::Libstdcxx)) {
        return Some(StandardLibrary::Libstdcxx);
    }
    if (value == standard_library_name(StandardLibrary::Msvc)) {
        return Some(StandardLibrary::Msvc);
    }
    return None();
}

auto standard_library_names() -> Vec<String> {
    auto values = Vec<String>::with_capacity(usize(3));
    values.push(String::make(standard_library_name(StandardLibrary::Libcxx)));
    values.push(String::make(standard_library_name(StandardLibrary::Libstdcxx)));
    values.push(String::make(standard_library_name(StandardLibrary::Msvc)));
    return values;
}

enum class StandardLibrarySelection
{
    Auto,
    Libstdcxx,
    Libcxx,
    Msvc,
};

constexpr auto standard_library_selection_name(StandardLibrarySelection value) noexcept
    -> ref<str> {
    switch (value) {
    case StandardLibrarySelection::Auto: return "auto"_str;
    case StandardLibrarySelection::Libstdcxx: return "libstdc++"_str;
    case StandardLibrarySelection::Libcxx: return "libc++"_str;
    case StandardLibrarySelection::Msvc: return "msvc"_str;
    }
    return ""_str;
}

auto parse_standard_library_selection(ref<str> value) noexcept -> Option<StandardLibrarySelection> {
    if (value == standard_library_selection_name(StandardLibrarySelection::Auto)) {
        return Some(StandardLibrarySelection::Auto);
    }
    if (value == standard_library_selection_name(StandardLibrarySelection::Libstdcxx)) {
        return Some(StandardLibrarySelection::Libstdcxx);
    }
    if (value == standard_library_selection_name(StandardLibrarySelection::Libcxx)) {
        return Some(StandardLibrarySelection::Libcxx);
    }
    if (value == standard_library_selection_name(StandardLibrarySelection::Msvc)) {
        return Some(StandardLibrarySelection::Msvc);
    }
    return None();
}

constexpr auto explicit_standard_library(StandardLibrarySelection value) noexcept
    -> Option<StandardLibrary> {
    switch (value) {
    case StandardLibrarySelection::Auto: return None();
    case StandardLibrarySelection::Libstdcxx: return Some(StandardLibrary::Libstdcxx);
    case StandardLibrarySelection::Libcxx: return Some(StandardLibrary::Libcxx);
    case StandardLibrarySelection::Msvc: return Some(StandardLibrary::Msvc);
    }
    return None();
}

constexpr auto standard_library_selection(StandardLibrary value) noexcept
    -> StandardLibrarySelection {
    switch (value) {
    case StandardLibrary::Libstdcxx: return StandardLibrarySelection::Libstdcxx;
    case StandardLibrary::Libcxx: return StandardLibrarySelection::Libcxx;
    case StandardLibrary::Msvc: return StandardLibrarySelection::Msvc;
    }
    rstd::unreachable();
}

enum class StandardLibraryRuntime
{
    Dynamic,
    Static,
};

constexpr auto standard_library_runtime_name(StandardLibraryRuntime value) noexcept -> ref<str> {
    switch (value) {
    case StandardLibraryRuntime::Dynamic: return "dynamic"_str;
    case StandardLibraryRuntime::Static: return "static"_str;
    }
    return ""_str;
}

auto parse_standard_library_runtime(ref<str> value) noexcept -> Option<StandardLibraryRuntime> {
    if (value == standard_library_runtime_name(StandardLibraryRuntime::Dynamic)) {
        return Some(StandardLibraryRuntime::Dynamic);
    }
    if (value == standard_library_runtime_name(StandardLibraryRuntime::Static)) {
        return Some(StandardLibraryRuntime::Static);
    }
    return None();
}

enum class TargetSdkKind
{
    AndroidNdk,
    Windows,
};

constexpr auto target_sdk_kind_name(TargetSdkKind value) noexcept -> ref<str> {
    switch (value) {
    case TargetSdkKind::AndroidNdk: return "android-ndk"_str;
    case TargetSdkKind::Windows: return "windows"_str;
    }
    return ""_str;
}

auto parse_target_sdk_kind(ref<str> value) noexcept -> Option<TargetSdkKind> {
    if (value == target_sdk_kind_name(TargetSdkKind::Windows)) return Some(TargetSdkKind::Windows);
    if (value == target_sdk_kind_name(TargetSdkKind::AndroidNdk))
        return Some(TargetSdkKind::AndroidNdk);
    return None();
}

class DistributionSource : public Clone::Members<DistributionSource> {
    RSTD_ENUM(DistributionSource, (Managed, (String version;)), (Directory, (PathBuf path;)))

public:
    auto clone() const -> DistributionSource {
        if (is_Managed()) return Managed(as_Managed().version.clone());
        return Directory(as_Directory().path.clone());
    }
};

struct TargetSdkSelection : Clone::Members<TargetSdkSelection> {
    TargetSdkKind      kind;
    DistributionSource source;

    auto clone() const -> TargetSdkSelection {
        return TargetSdkSelection { .kind = kind, .source = source.clone() };
    }
};

class ToolchainTargetSelection : public Clone::Members<ToolchainTargetSelection> {
    RSTD_ENUM(ToolchainTargetSelection,
              (CompilerDefault),
              (Config,
               (String os; lito::system::Architecture architecture; Option<String> vendor;
                Option<String>                                                     environment;)))

public:
    auto clone() const -> ToolchainTargetSelection {
        if (is_CompilerDefault()) return CompilerDefault();
        return Config(as_Config().os.clone(),
                      as_Config().architecture,
                      as<Clone>(as_Config().vendor).clone(),
                      as<Clone>(as_Config().environment).clone());
    }
};

enum class WasmEntry
{
    Main,
    None,
};

struct WasmToolchainSpec {
    WasmEntry      entry { WasmEntry::None };
    bool           export_memory { true };
    Option<String> processor;

    auto clone() const -> WasmToolchainSpec {
        return WasmToolchainSpec {
            .entry         = entry,
            .export_memory = export_memory,
            .processor     = as<Clone>(processor).clone(),
        };
    }
};

enum class ToolOrigin
{
    Default,
    ActiveLlvm,
    ProjectLlvm,
    Explicit,
};

constexpr auto is_project_tool(ToolOrigin origin) noexcept -> bool {
    return origin == ToolOrigin::ProjectLlvm || origin == ToolOrigin::Explicit;
}

constexpr auto is_llvm_distribution_tool(ToolOrigin origin) noexcept -> bool {
    return origin == ToolOrigin::ActiveLlvm || origin == ToolOrigin::ProjectLlvm;
}

struct ToolchainSpec {
    PathBuf                    cc { PathBuf::from("clang"_str) };
    PathBuf                    cxx;
    PathBuf                    ld { PathBuf::from("lld"_str) };
    PathBuf                    ar;
    Option<TargetSdkSelection> sdk;
    ToolchainTargetSelection   target { ToolchainTargetSelection::CompilerDefault() };
    Option<WasmToolchainSpec>  wasm;
    Option<PathBuf>            runtime_resource_directory;
    ToolOrigin                 cc_origin {}, cxx_origin {}, ld_origin {}, ar_origin {};

    auto apply_llvm_defaults(ToolchainSpec defaults, bool pinned) -> void {
        const auto origin = pinned ? ToolOrigin::ProjectLlvm : ToolOrigin::ActiveLlvm;
        auto       apply  = [&](PathBuf& path, ToolOrigin& current, PathBuf& candidate) {
            if (current == ToolOrigin::Explicit) return;
            path    = rstd::move(candidate);
            current = origin;
        };
        apply(cc, cc_origin, defaults.cc);
        apply(cxx, cxx_origin, defaults.cxx);
        apply(ld, ld_origin, defaults.ld);
        apply(ar, ar_origin, defaults.ar);
    }

    auto clone() const -> ToolchainSpec {
        return ToolchainSpec {
            .cc     = cc.clone(),
            .cxx    = cxx.clone(),
            .ld     = ld.clone(),
            .ar     = ar.clone(),
            .sdk    = as<Clone>(sdk).clone(),
            .target = target.clone(),
            .wasm   = wasm.is_some() ? Some(wasm->clone()) : Option<WasmToolchainSpec> {},
            .runtime_resource_directory = as<Clone>(runtime_resource_directory).clone(),
            .cc_origin                  = cc_origin,
            .cxx_origin                 = cxx_origin,
            .ld_origin                  = ld_origin,
            .ar_origin                  = ar_origin,
        };
    }
};

struct ToolchainOverride {
    Option<PathBuf>                  cc;
    Option<PathBuf>                  cxx;
    Option<PathBuf>                  ld;
    Option<PathBuf>                  ar;
    Option<TargetSdkSelection>       sdk;
    Option<ToolchainTargetSelection> target;
    Option<WasmToolchainSpec>        wasm;
};

auto apply_toolchain_override(ToolchainSpec specification, ToolchainOverride values)
    -> ToolchainSpec {
    if (values.cc.is_some()) {
        specification.cc        = rstd::move(values.cc).unwrap();
        specification.cc_origin = ToolOrigin::Explicit;
    }
    if (values.cxx.is_some()) {
        specification.cxx        = rstd::move(values.cxx).unwrap();
        specification.cxx_origin = ToolOrigin::Explicit;
    }
    if (values.ld.is_some()) {
        specification.ld        = rstd::move(values.ld).unwrap();
        specification.ld_origin = ToolOrigin::Explicit;
    }
    if (values.ar.is_some()) {
        specification.ar        = rstd::move(values.ar).unwrap();
        specification.ar_origin = ToolOrigin::Explicit;
    }
    if (values.sdk.is_some()) specification.sdk = Some(rstd::move(values.sdk).unwrap());
    if (values.target.is_some()) specification.target = rstd::move(values.target).unwrap();
    if (values.wasm.is_some()) specification.wasm = Some(rstd::move(values.wasm).unwrap());
    return specification;
}

} // namespace lito::config
