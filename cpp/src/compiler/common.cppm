module;
#include <rstd/enum.hpp>
#include <rstd/macro.hpp>

export module lito.cpp:compiler.common;

import rstd;
import lito.core;

using namespace rstd::prelude;
using namespace rstd::literals;

export namespace lito::compiler
{

enum class IncludeDirectoryKind
{
    User,
    System,
    Quote,
    After,
};

struct IncludeDirectory : DefaultInClass<IncludeDirectory, Clone> {
    rstd::path::PathBuf  path;
    IncludeDirectoryKind kind { IncludeDirectoryKind::User };

    auto clone() const -> IncludeDirectory {
        return IncludeDirectory { .path = path.clone(), .kind = kind };
    }

    auto is_system() const noexcept -> bool {
        return kind == IncludeDirectoryKind::System || kind == IncludeDirectoryKind::After;
    }

    auto kind_name() const noexcept -> ref<str> {
        switch (kind) {
        case IncludeDirectoryKind::User: return "user"_str;
        case IncludeDirectoryKind::System: return "system"_str;
        case IncludeDirectoryKind::Quote: return "quote"_str;
        case IncludeDirectoryKind::After: return "after"_str;
        }
        rstd::unreachable();
    }
};

enum class ThreadingModel
{
    None,
    Posix,
};

enum class MicrosoftRuntimeLibrary
{
    Static,
    StaticDebug,
    Dynamic,
    DynamicDebug,
};

constexpr auto microsoft_runtime_library_name(MicrosoftRuntimeLibrary value) noexcept -> ref<str> {
    switch (value) {
    case MicrosoftRuntimeLibrary::Static: return "static"_str;
    case MicrosoftRuntimeLibrary::StaticDebug: return "static_dbg"_str;
    case MicrosoftRuntimeLibrary::Dynamic: return "dll"_str;
    case MicrosoftRuntimeLibrary::DynamicDebug: return "dll_dbg"_str;
    }
    return ""_str;
}

auto parse_microsoft_runtime_library(ref<str> value) noexcept -> Option<MicrosoftRuntimeLibrary> {
    if (value == microsoft_runtime_library_name(MicrosoftRuntimeLibrary::Static)) {
        return Some(MicrosoftRuntimeLibrary::Static);
    }
    if (value == microsoft_runtime_library_name(MicrosoftRuntimeLibrary::StaticDebug)) {
        return Some(MicrosoftRuntimeLibrary::StaticDebug);
    }
    if (value == microsoft_runtime_library_name(MicrosoftRuntimeLibrary::Dynamic)) {
        return Some(MicrosoftRuntimeLibrary::Dynamic);
    }
    if (value == microsoft_runtime_library_name(MicrosoftRuntimeLibrary::DynamicDebug)) {
        return Some(MicrosoftRuntimeLibrary::DynamicDebug);
    }
    return None();
}

constexpr auto microsoft_runtime_library_is_dynamic(MicrosoftRuntimeLibrary value) noexcept
    -> bool {
    return value == MicrosoftRuntimeLibrary::Dynamic ||
           value == MicrosoftRuntimeLibrary::DynamicDebug;
}

enum class CompilerWarning
{
    All,
    Pedantic,
    GnuStatementExpression,
    DeprecatedDeclarations,
    Deprecated,
    UnknownAttributes,
    ReturnTypeError,
};

struct CompilerWarningOption {
    CompilerWarning warning { CompilerWarning::All };
    bool            enabled { true };
    usize           preceding_options {};

    auto affects_scan() const noexcept -> bool { return warning == CompilerWarning::Deprecated; }
};

struct DiagnosticOptions {
    Vec<CompilerWarningOption> warnings;
    Vec<String>                options;

    auto enabled(CompilerWarning warning) const -> bool {
        for (auto i = warnings.len(); i != usize {};) {
            const auto& value = warnings[--i];
            if (value.warning == warning) return value.enabled;
        }
        return true;
    }

    template<typename EmitWarning, typename EmitOption>
    auto visit(EmitWarning warning, EmitOption option) const -> void {
        auto index = usize {};
        for (const auto& value : warnings) {
            while (index < value.preceding_options) option(options[index++]);
            warning(value);
        }
        while (index < options.len()) option(options[index++]);
    }

    auto clone() const -> DiagnosticOptions {
        return DiagnosticOptions {
            .warnings = warnings.clone(),
            .options  = as<Clone>(options).clone(),
        };
    }
};

struct TargetOptions {
    Option<String> target;
    Option<String> sysroot;

    auto clone() const -> TargetOptions {
        return TargetOptions {
            .target  = as<Clone>(target).clone(),
            .sysroot = as<Clone>(sysroot).clone(),
        };
    }
};

enum class PositionIndependentMode
{
    Default,
    Disabled,
    SmallPic,
    Pic,
    SmallPie,
    Pie,
};

enum class PrefixMapKind
{
    Debug,
    Macro,
    File,
};

struct PathPrefixMap : DefaultInClass<PathPrefixMap, Clone> {
    PrefixMapKind kind;
    String        from;
    String        to;
    bool          package_default { false };

    auto matches(ref<str> path) const noexcept -> bool {
        auto prefix = from.as_str();
#if defined(_WIN32)
        if (path.len() < prefix.len()) return false;
        const auto fold = [](u8 c) {
            if (c == u8('\\')) return u8('/');
            return c >= u8('A') && c <= u8('Z') ? c + u8(32) : c;
        };
        for (auto i = usize {}; i < prefix.len(); ++i) {
            if (fold(path.as_bytes()[i]) != fold(prefix.as_bytes()[i])) return false;
        }
        return true;
#else
        return path.starts_with(prefix);
#endif
    }

    auto affects_scan() const noexcept -> bool { return kind != PrefixMapKind::Debug; }

    auto clone() const -> PathPrefixMap {
        return PathPrefixMap {
            .kind = kind, .from = from.clone(), .to = to.clone(), .package_default = package_default
        };
    }
};

enum class CompilerDriverOptionEffect
{
    DebugFormat,
    Codegen,
    Preprocessor,
    Language,
};

struct CompilerDriverOption : DefaultInClass<CompilerDriverOption, Clone> {
    String                     value;
    CompilerDriverOptionEffect effect { CompilerDriverOptionEffect::Codegen };

    auto affects_scan() const noexcept -> bool {
        return effect == CompilerDriverOptionEffect::Language ||
               effect == CompilerDriverOptionEffect::Preprocessor;
    }

    auto clone() const -> CompilerDriverOption {
        return CompilerDriverOption { .value = value.clone(), .effect = effect };
    }
};

struct CodegenOptions {
    Option<manifest::Optimization> optimization;
    Option<manifest::DebugInfo>    debug_info;
    Option<manifest::Lto>          lto;
    PositionIndependentMode        position_independent_code { PositionIndependentMode::Default };
};

class CodegenCompilerSetting : public DefaultInClass<CodegenCompilerSetting, Clone> {
    RSTD_ENUM(CodegenCompilerSetting,
              (Optimization, (manifest::Optimization value;)),
              (DebugInfo, (manifest::DebugInfo value;)),
              (Lto, (manifest::Lto value;)))

public:
    auto clone() const -> CodegenCompilerSetting {
        RSTD_MATCH(*this) {
            RSTD_CASE(Optimization, value) {
                return Optimization(value);
            }
            RSTD_CASE(DebugInfo, value) {
                return DebugInfo(value);
            }
            RSTD_CASE(Lto, value) {
                return Lto(value);
            }
        }
        rstd::unreachable();
    }
};

struct CommonCompileOptions {
    TargetOptions                   target;
    CodegenOptions                  codegen;
    ThreadingModel                  threading { ThreadingModel::None };
    Option<MicrosoftRuntimeLibrary> microsoft_runtime_library;
    Vec<CompilerDriverOption>       driver_options;
    Vec<PathPrefixMap>              prefix_maps;
    Option<bool>                    file_reproducible;

    auto has_explicit_path_mapping() const noexcept -> bool {
        if (file_reproducible.is_some()) return true;
        for (const auto& mapping : prefix_maps)
            if (! mapping.package_default) return true;
        return false;
    }

    auto append_prefix_map(PathPrefixMap mapping) -> void {
        if (mapping.package_default) {
            for (const auto& existing : prefix_maps) {
                if (! existing.affects_scan()) continue;
                if (existing.package_default ? existing.from == mapping.from
                                             : existing.matches(mapping.from.as_str()))
                    return;
            }
        } else if (mapping.affects_scan()) {
            prefix_maps.retain([&](const PathPrefixMap& existing) {
                return ! existing.package_default || ! mapping.matches(existing.from.as_str());
            });
        }
        prefix_maps.push(rstd::move(mapping));
    }

    auto driver_language_identity() const -> String {
        auto result = String::make();
        for (const auto& option : driver_options) {
            if (option.effect == CompilerDriverOptionEffect::Language)
                result.push_str(
                    rstd::format("{}:{}\n", option.value.len(), option.value.as_str()).as_str());
        }
        return result;
    }

    auto clone() const -> CommonCompileOptions {
        return CommonCompileOptions {
            .target                    = target.clone(),
            .codegen                   = codegen,
            .threading                 = threading,
            .microsoft_runtime_library = microsoft_runtime_library,
            .driver_options            = as<Clone>(driver_options).clone(),
            .prefix_maps               = as<Clone>(prefix_maps).clone(),
            .file_reproducible         = file_reproducible,
        };
    }
};

class CommonCompilerArgument : public DefaultInClass<CommonCompilerArgument, Clone> {
    RSTD_ENUM(CommonCompilerArgument,
              (Target, (String value;)),
              (Sysroot, (String value;)),
              (Threading, (ThreadingModel model;)),
              (MicrosoftRuntime, (MicrosoftRuntimeLibrary library;)),
              (PositionIndependentCode, (PositionIndependentMode mode;)),
              (DriverOption, (CompilerDriverOption option;)),
              (PrefixMap, (PathPrefixMap mapping;)),
              (FileReproducible, (bool enabled;)),
              (Warning, (CompilerWarningOption option;)))

public:
    auto clone() const -> CommonCompilerArgument {
        RSTD_MATCH(*this) {
            RSTD_CASE(Target, value) {
                return Target(value.clone());
            }
            RSTD_CASE(Sysroot, value) {
                return Sysroot(value.clone());
            }
            RSTD_CASE(Threading, model) {
                return Threading(model);
            }
            RSTD_CASE(MicrosoftRuntime, library) {
                return MicrosoftRuntime(library);
            }
            RSTD_CASE(PositionIndependentCode, mode) {
                return PositionIndependentCode(mode);
            }
            RSTD_CASE(DriverOption, option) {
                return DriverOption(option.clone());
            }
            RSTD_CASE(PrefixMap, mapping) {
                return PrefixMap(mapping.clone());
            }
            RSTD_CASE(FileReproducible, enabled) {
                return FileReproducible(enabled);
            }
            RSTD_CASE(Warning, option) {
                return Warning(option);
            }
        }
        rstd::unreachable();
    }
};

auto append_driver_identity(String&                     result,
                            const CommonCompileOptions& options,
                            const DiagnosticOptions&    diagnostics,
                            bool                        scan) -> void {
    result.push_str(
        rstd::format("pic:{}\n", static_cast<int>(options.codegen.position_independent_code))
            .as_str());
    for (const auto& option : options.driver_options) {
        if (scan && ! option.affects_scan()) continue;
        result.push_str(rstd::format("driver:{}:{}:{}\n",
                                     static_cast<int>(option.effect),
                                     option.value.len(),
                                     option.value.as_str())
                            .as_str());
    }
    for (const auto& mapping : options.prefix_maps) {
        if (scan && ! mapping.affects_scan()) continue;
        result.push_str(rstd::format("prefix-map:{}:{}:{}:{}:{}\n",
                                     static_cast<int>(mapping.kind),
                                     mapping.from.len(),
                                     mapping.from.as_str(),
                                     mapping.to.len(),
                                     mapping.to.as_str())
                            .as_str());
    }
    if (options.file_reproducible.is_some())
        result.push_str(
            rstd::format("file-reproducible:{}\n", *options.file_reproducible).as_str());
    diagnostics.visit(
        [&](CompilerWarningOption warning) {
            if (! scan || warning.affects_scan())
                result.push_str(rstd::format("warning:{}:{}\n",
                                             static_cast<int>(warning.warning),
                                             warning.enabled)
                                    .as_str());
        },
        [&](const String& value) {
            if (! scan)
                result.push_str(
                    rstd::format("diagnostic:{}:{}\n", value.len(), value.as_str()).as_str());
        });
}

auto set_warning(DiagnosticOptions& output, CompilerWarningOption value) -> void {
    value.preceding_options = output.options.len();
    output.warnings.push(rstd::move(value));
}

auto apply_common_compiler_argument(CommonCompileOptions&  options,
                                    DiagnosticOptions&     diagnostics,
                                    CommonCompilerArgument argument) -> void {
    RSTD_MATCH(rstd::move(argument)) {
        RSTD_CASE(Target, value) {
            options.target.target = Some(rstd::move(value));
        }
        RSTD_CASE(Sysroot, value) {
            options.target.sysroot = Some(rstd::move(value));
        }
        RSTD_CASE(Threading, model) {
            options.threading = model;
        }
        RSTD_CASE(MicrosoftRuntime, library) {
            options.microsoft_runtime_library = Some(library);
        }
        RSTD_CASE(PositionIndependentCode, mode) {
            options.codegen.position_independent_code = mode;
        }
        RSTD_CASE(DriverOption, option) {
            options.driver_options.push(rstd::move(option));
        }
        RSTD_CASE(PrefixMap, mapping) {
            options.append_prefix_map(rstd::move(mapping));
        }
        RSTD_CASE(FileReproducible, enabled) {
            options.file_reproducible = Some(enabled);
        }
        RSTD_CASE(Warning, option) {
            set_warning(diagnostics, option);
        }
    }
}

constexpr auto uses_posix_threads(const CommonCompileOptions& options) noexcept -> bool {
    return options.threading == ThreadingModel::Posix;
}

auto parse_lto_argument(ref<str> token) -> Option<manifest::Lto> {
    if (token == "-fno-lto"_str) return Some(manifest::Lto::Off);
    if (token == "-flto"_str || token == "-flto=full"_str || token == "-flto=fat"_str ||
        token == "-flto=auto"_str) {
        return Some(manifest::Lto::Fat);
    }
    if (token == "-flto=thin"_str) return Some(manifest::Lto::Thin);
    return None();
}

template<typename Directive>
auto append_macro(Vec<Directive>& macros, Directive directive) -> void {
    // Clang appends preprocessor forwarding after all driver -D and -U arguments.
    auto index = macros.len();
    if (! directive.forwarded) {
        while (index != usize {} && macros[index - usize(1)].forwarded) --index;
    }
    macros.insert(index, rstd::move(directive));
}

} // namespace lito::compiler
