module;
#include <rstd/enum.hpp>

export module lito.cpp:link;

import rstd;
import lito.core;

using namespace rstd::prelude;
using namespace rstd::literals;

export namespace lito::link
{

struct ArgumentSequence {
    Vec<String> tokens;
    String      source;
    String      identity;

    auto clone() const -> ArgumentSequence {
        return ArgumentSequence {
            .tokens   = as<Clone>(tokens).clone(),
            .source   = source.clone(),
            .identity = identity.clone(),
        };
    }
};

struct RustStaticRuntimeUsage {
    String artifact_identity;
    String source;

    auto clone() const -> RustStaticRuntimeUsage {
        return RustStaticRuntimeUsage {
            .artifact_identity = artifact_identity.clone(),
            .source            = source.clone(),
        };
    }
};

struct Compatibility {
    Option<RustStaticRuntimeUsage> rust_static_runtime;

    auto clone() const -> Compatibility {
        return Compatibility {
            .rust_static_runtime =
                rust_static_runtime.as_ref().map([](const RustStaticRuntimeUsage& usage) {
                    return usage.clone();
                }),
        };
    }
};

struct SystemLibraryRequirement : DefaultInClass<SystemLibraryRequirement, Clone> {
    String name;
    String source;

    auto clone() const -> SystemLibraryRequirement {
        return SystemLibraryRequirement { .name = name.clone(), .source = source.clone() };
    }
};

struct FrameworkRequirement : DefaultInClass<FrameworkRequirement, Clone> {
    String name;
    String source;

    auto clone() const -> FrameworkRequirement {
        return FrameworkRequirement { .name = name.clone(), .source = source.clone() };
    }
};

struct RuntimeSearchRequirement : DefaultInClass<RuntimeSearchRequirement, Clone> {
    String path;
    String source;

    auto clone() const -> RuntimeSearchRequirement {
        return RuntimeSearchRequirement { .path = path.clone(), .source = source.clone() };
    }
};

struct Requirements {
    bool                          posix_threads { false };
    Vec<String>                   thread_sources;
    Vec<SystemLibraryRequirement> system_libraries;
    Vec<FrameworkRequirement>     frameworks;
    Vec<RuntimeSearchRequirement> runtime_search_paths;

    auto clone() const -> Requirements {
        return Requirements {
            .posix_threads        = posix_threads,
            .thread_sources       = as<Clone>(thread_sources).clone(),
            .system_libraries     = as<Clone>(system_libraries).clone(),
            .frameworks           = as<Clone>(frameworks).clone(),
            .runtime_search_paths = as<Clone>(runtime_search_paths).clone(),
        };
    }
};

class ArgumentError {
    RSTD_ENUM(ArgumentError,
              (InvalidRuntimeSearchPath, (String source; String token; String reason;)),
              (LegacyRpath, (String source; String token;)),
              (UnsupportedLto, (String source; String token;)))
};

template<typename T>
using ArgumentResult = Result<T, ArgumentError>;

class ProfileArgument {
    RSTD_ENUM(ProfileArgument,
              (Lto, (lito::manifest::Lto value;)),
              (Strip, (lito::artifact::StripMode value;)))
};

struct ProfileArgumentOccurrence {
    ProfileArgument argument;
    Vec<String>     raw_tokens;
    String          source;
};

struct NormalizedArguments {
    ArgumentSequence               arguments;
    Requirements                   requirements;
    Vec<ProfileArgumentOccurrence> profile_arguments;
};

auto requirements_identity(const Requirements& requirements) -> String;
auto normalize_arguments(ArgumentSequence input) -> ArgumentResult<NormalizedArguments>;
auto append_system_library(Requirements& output, ref<str> name, ref<str> source) -> void;
auto append_requirements(Requirements& output, const Requirements& input) -> void;
auto replace_runtime_search_paths(Requirements&                     output,
                                  const lito::artifact::ElfRunpath& runpath,
                                  ref<str>                          source) -> void;

} // namespace lito::link

export namespace rstd
{

template<>
struct Impl<fmt::Display, lito::link::ArgumentError> : ImplBase<lito::link::ArgumentError> {
    auto fmt(fmt::Formatter& formatter) const -> bool {
        const auto& error = this->self();
        if (error.is_UnsupportedLto()) {
            return formatter.write_fmt(
                fmt::Arguments::make("linker option '{}' from {} requests unsupported LTO mode; "
                                     "expected -fno-lto, -flto, -flto=thin, -flto=full, or "
                                     "-flto=auto",
                                     error.as_UnsupportedLto().token,
                                     error.as_UnsupportedLto().source));
        }
        if (error.is_LegacyRpath()) {
            return formatter.write_fmt(
                fmt::Arguments::make("linker option '{}' from {} requests legacy DT_RPATH",
                                     error.as_LegacyRpath().token,
                                     error.as_LegacyRpath().source));
        }
        return formatter.write_fmt(
            fmt::Arguments::make("linker runtime search option '{}' from {} is invalid: {}",
                                 error.as_InvalidRuntimeSearchPath().token,
                                 error.as_InvalidRuntimeSearchPath().source,
                                 error.as_InvalidRuntimeSearchPath().reason));
    }
};

template<>
struct Impl<fmt::Debug, lito::link::ArgumentError> : ImplBase<lito::link::ArgumentError> {
    auto fmt(fmt::Formatter& formatter) const -> bool {
        return as<fmt::Display>(this->self()).fmt(formatter);
    }
};

template<>
struct Impl<error::Error, lito::link::ArgumentError>
    : DefaultInImpl<error::Error, lito::link::ArgumentError> {};

} // namespace rstd

namespace lito::link
{

auto append_unique(Vec<String>& output, const Vec<String>& input) -> void {
    for (const auto& value : input) {
        auto present = false;
        for (const auto& existing : output) {
            if (existing == value.as_str()) present = true;
        }
        if (! present) output.push(value.clone());
    }
}

auto append_runtime_search(Requirements& output, ref<str> path, ref<str> source) -> void {
    for (const auto& existing : output.runtime_search_paths) {
        if (existing.path == path) return;
    }
    output.runtime_search_paths.push(RuntimeSearchRequirement {
        .path   = String::make(path),
        .source = String::make(source),
    });
}

auto runtime_search_value(ref<str> token) -> Option<ref<str>> {
    constexpr ref<str> prefixes[] = {
        "-Wl,--rpath,"_str,
        "-Wl,-rpath,"_str,
        "-Wl,--rpath="_str,
        "-Wl,-rpath="_str,
    };
    for (auto prefix : prefixes) {
        auto value = token.strip_prefix(prefix);
        if (value.is_some()) return value;
    }
    return None();
}

auto validate_runtime_search(ref<str> value, ref<str> source, ref<str> token)
    -> ArgumentResult<empty> {
    if (value.is_empty()) {
        return Err(ArgumentError::InvalidRuntimeSearchPath(
            source.into(), token.into(), "path is empty"_Str));
    }
    for (auto byte : value.as_bytes()) {
        if (byte == u8 {}) {
            return Err(ArgumentError::InvalidRuntimeSearchPath(
                source.into(), token.into(), "path contains NUL"_Str));
        }
    }
    return Ok(empty {});
}

auto append_runtime_search(Requirements& output, ref<str> value, ref<str> source, ref<str> token)
    -> ArgumentResult<empty> {
    auto remaining = value;
    while (true) {
        auto separated = remaining.split_once(":"_str);
        auto path      = separated.is_some() ? separated->get<0>() : remaining;
        rstd_try(validate_runtime_search(path, source, token));
        append_runtime_search(output, path, source);
        if (separated.is_none()) break;
        remaining = separated->get<1>();
    }
    return Ok(empty {});
}

auto requirements_identity(const Requirements& requirements) -> String {
    auto result = "lito-link-requirements-v2\n"_Str;
    result.push_str(requirements.posix_threads ? "posix-threads=true\n"_str
                                               : "posix-threads=false\n"_str);
    for (const auto& requirement : requirements.system_libraries) {
        result.push_str("system-library="_str);
        result.push_str(requirement.name.as_str());
        result.push_ascii('\n');
    }
    for (const auto& requirement : requirements.frameworks) {
        result.push_str("framework="_str);
        result.push_str(requirement.name.as_str());
        result.push_ascii('\n');
    }
    for (const auto& requirement : requirements.runtime_search_paths) {
        result.push_str("runtime-search="_str);
        result.push_str(requirement.path.as_str());
        result.push_ascii('\n');
    }
    return result;
}

auto lto_argument(ref<str> token) -> Option<lito::manifest::Lto> {
    if (token == "-fno-lto"_str) return Some(lito::manifest::Lto::Off);
    if (token == "-flto"_str || token == "-flto=full"_str || token == "-flto=fat"_str ||
        token == "-flto=auto"_str) {
        return Some(lito::manifest::Lto::Fat);
    }
    if (token == "-flto=thin"_str) return Some(lito::manifest::Lto::Thin);
    return None();
}

auto strip_argument(ref<str> token) -> Option<lito::artifact::StripMode> {
    if (token == "-s"_str || token == "--strip-all"_str || token == "-Wl,-s"_str ||
        token == "-Wl,--strip-all"_str) {
        return Some(lito::artifact::StripMode::Symbols);
    }
    if (token == "--strip-debug"_str || token == "-Wl,--strip-debug"_str) {
        return Some(lito::artifact::StripMode::DebugInfo);
    }
    return None();
}

auto combined_strip_argument(ref<str> token) -> Option<lito::artifact::StripMode> {
    if (! token.starts_with("-Wl,"_str)) return None();
    if (token.contains(",--strip-all,"_str) || token.ends_with(",--strip-all"_str) ||
        token.contains(",-s,"_str) || token.ends_with(",-s"_str)) {
        return Some(lito::artifact::StripMode::Symbols);
    }
    if (token.contains(",--strip-debug,"_str) || token.ends_with(",--strip-debug"_str)) {
        return Some(lito::artifact::StripMode::DebugInfo);
    }
    return None();
}

auto profile_argument_tokens(ref<str> first, Option<ref<str>> second = None()) -> Vec<String> {
    auto result = Vec<String>::make();
    result.push(String::make(first));
    if (second.is_some()) result.push(String::make(*second));
    return result;
}

auto normalize_arguments(ArgumentSequence input) -> ArgumentResult<NormalizedArguments> {
    auto tokens            = Vec<String>::make();
    auto requirements      = Requirements {};
    auto profile_arguments = Vec<ProfileArgumentOccurrence>::make();
    for (auto index = usize {}; index < input.tokens.len(); ++index) {
        auto token = input.tokens[index].as_str();
        auto lto   = lto_argument(token);
        if (lto.is_some()) {
            profile_arguments.push(ProfileArgumentOccurrence {
                .argument   = ProfileArgument::Lto(*lto),
                .raw_tokens = profile_argument_tokens(token),
                .source     = input.source.clone(),
            });
            tokens.push(input.tokens[index].clone());
            continue;
        }
        if (token.starts_with("-flto="_str)) {
            return Err(
                ArgumentError::UnsupportedLto(input.source.clone(), input.tokens[index].clone()));
        }
        auto strip = strip_argument(token);
        if (strip.is_some()) {
            profile_arguments.push(ProfileArgumentOccurrence {
                .argument   = ProfileArgument::Strip(*strip),
                .raw_tokens = profile_argument_tokens(token),
                .source     = input.source.clone(),
            });
            tokens.push(input.tokens[index].clone());
            continue;
        }
        auto combined_strip = combined_strip_argument(token);
        if (combined_strip.is_some()) {
            profile_arguments.push(ProfileArgumentOccurrence {
                .argument   = ProfileArgument::Strip(*combined_strip),
                .raw_tokens = profile_argument_tokens(token),
                .source     = input.source.clone(),
            });
            tokens.push(input.tokens[index].clone());
            continue;
        }
        if (token == "-pthread"_str) {
            requirements.posix_threads = true;
            requirements.thread_sources.push(input.source.clone());
            continue;
        }
        if (token == "-ldl"_str || (token == "-l"_str && index + usize(1) < input.tokens.len() &&
                                    input.tokens[index + usize(1)].as_str() == "dl"_str)) {
            requirements.system_libraries.push(SystemLibraryRequirement {
                .name   = "dl"_Str,
                .source = input.source.clone(),
            });
            if (token == "-l"_str) ++index;
            continue;
        }
        if (token == "-Wl,--disable-new-dtags"_str || token == "--disable-new-dtags"_str) {
            return Err(
                ArgumentError::LegacyRpath(input.source.clone(), input.tokens[index].clone()));
        }
        if (token == "-Wl,--enable-new-dtags"_str || token == "--enable-new-dtags"_str) {
            continue;
        }
        auto runtime = runtime_search_value(token);
        if (runtime.is_some()) {
            rstd_try(append_runtime_search(requirements, **runtime, input.source.as_str(), token));
            continue;
        }
        if (token == "-Xlinker"_str && index + usize(1) < input.tokens.len()) {
            auto linker       = input.tokens[index + usize(1)].as_str();
            auto linker_strip = strip_argument(linker);
            if (linker_strip.is_some()) {
                profile_arguments.push(ProfileArgumentOccurrence {
                    .argument = ProfileArgument::Strip(*linker_strip),
                    .raw_tokens =
                        profile_argument_tokens(input.tokens[index].as_str(),
                                                Some(input.tokens[index + usize(1)].as_str())),
                    .source = input.source.clone(),
                });
                tokens.push(input.tokens[index].clone());
                tokens.push(input.tokens[index + usize(1)].clone());
                ++index;
                continue;
            }
            if (linker == "--disable-new-dtags"_str) {
                return Err(ArgumentError::LegacyRpath(input.source.clone(),
                                                      input.tokens[index + usize(1)].clone()));
            }
            if (linker == "--enable-new-dtags"_str) {
                ++index;
                continue;
            }
            auto equals = linker.strip_prefix("--rpath="_str);
            if (equals.is_none()) equals = linker.strip_prefix("-rpath="_str);
            if (equals.is_some()) {
                rstd_try(
                    append_runtime_search(requirements, **equals, input.source.as_str(), linker));
                ++index;
                continue;
            }
            if ((linker == "--rpath"_str || linker == "-rpath"_str) &&
                index + usize(3) < input.tokens.len() &&
                input.tokens[index + usize(2)].as_str() == "-Xlinker"_str) {
                auto value = input.tokens[index + usize(3)].as_str();
                rstd_try(append_runtime_search(requirements, value, input.source.as_str(), linker));
                index += usize(3);
                continue;
            }
        }
        tokens.push(input.tokens[index].clone());
    }
    input.tokens = rstd::move(tokens);
    return Ok(NormalizedArguments {
        .arguments         = rstd::move(input),
        .requirements      = rstd::move(requirements),
        .profile_arguments = rstd::move(profile_arguments),
    });
}

auto append_system_library(Requirements& output, ref<str> name, ref<str> source) -> void {
    for (const auto& existing : output.system_libraries) {
        if (existing.name == name) return;
    }
    output.system_libraries.push(SystemLibraryRequirement {
        .name   = String::make(name),
        .source = String::make(source),
    });
}

auto append_requirements(Requirements& output, const Requirements& input) -> void {
    if (input.posix_threads) {
        output.posix_threads = true;
        append_unique(output.thread_sources, input.thread_sources);
    }
    for (const auto& requirement : input.system_libraries) {
        append_system_library(output, requirement.name.as_str(), requirement.source.as_str());
    }
    for (const auto& requirement : input.frameworks) {
        auto present = false;
        for (const auto& existing : output.frameworks) {
            if (existing.name == requirement.name.as_str()) present = true;
        }
        if (! present) output.frameworks.push(requirement.clone());
    }
    for (const auto& requirement : input.runtime_search_paths) {
        append_runtime_search(output, requirement.path.as_str(), requirement.source.as_str());
    }
}

auto replace_runtime_search_paths(Requirements&                     output,
                                  const lito::artifact::ElfRunpath& runpath,
                                  ref<str>                          source) -> void {
    output.runtime_search_paths.clear();
    for (const auto& path : runpath.paths) {
        auto value = "$ORIGIN"_Str;
        auto text  = path.path.as_path().to_string_lossy();
        if (text.as_str() != "."_str) {
            value.push_ascii('/');
            value.push_str(text.as_str());
        }
        append_runtime_search(output, value.as_str(), source);
    }
}

} // namespace lito::link
