module;
#include <rstd/enum.hpp>

export module lito.cpp:link;

import rstd;
import lito.core;
import :compiler.common;
import :compiler.driver;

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
              (InvalidOption, (String source; usize index; String token; String reason;)),
              (InvalidRuntimeSearchPath, (String source; String token; String reason;)),
              (LegacyRpath, (String source; String token;)),
              (UnsupportedLto, (String source; String token;)))
};

template<typename T>
using ArgumentResult = Result<T, ArgumentError>;

class ProfileArgument {
    RSTD_ENUM(ProfileArgument,
              (Optimization),
              (DebugInfo),
              (Lto, (lito::manifest::Lto value;)),
              (Strip, (lito::artifact::StripMode value;)))
};

struct ProfileArgumentOccurrence {
    ProfileArgument argument;
    Vec<String>     raw_tokens;
    String          source;
};

enum class LibraryPolicy
{
    PreserveOrder,
    ExternalRequirements,
};

struct NormalizedArguments {
    ArgumentSequence               arguments;
    Requirements                   requirements;
    Vec<ProfileArgumentOccurrence> profile_arguments;
};

auto requirements_identity(const Requirements& requirements) -> String;
auto normalize_arguments(ArgumentSequence       input,
                         lito::artifact::Format format = lito::artifact::Format::Elf,
                         LibraryPolicy          policy = LibraryPolicy::PreserveOrder)
    -> ArgumentResult<NormalizedArguments>;
auto project_host_arguments(const NormalizedArguments& input) -> NormalizedArguments;
auto append_system_library(Requirements& output, ref<str> name, ref<str> source) -> void;
auto append_requirements(Requirements& output, const Requirements& input) -> void;
auto append_runtime_search(Requirements& output, ref<str> path, ref<str> source) -> void;
auto mach_o_loader_relative_paths() -> array<ref<str>, 2>;
auto append_mach_o_loader_paths(Requirements& output) -> void;
auto origin_relative_runtime_search_path(const lito::artifact::OriginRelativeRuntimePath& path)
    -> String;
auto replace_runtime_search_paths(Requirements& output, const Vec<String>& paths, ref<str> source)
    -> void;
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
        if (error.is_InvalidOption()) {
            const auto& option = error.as_InvalidOption();
            return formatter.write_fmt(fmt::Arguments::make("{} argument {}: linker option '{}' {}",
                                                            option.source,
                                                            option.index,
                                                            option.token,
                                                            option.reason));
        }
        if (error.is_UnsupportedLto()) {
            return formatter.write_fmt(fmt::Arguments::make(
                "linker option '{}' from {} requests unsupported LTO mode; "
                "expected -fno-lto, -flto, -flto=thin, -flto=full, -flto=fat, or "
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

auto mach_o_loader_relative_paths() -> array<ref<str>, 2> {
    return array<ref<str>, 2> { "."_str, "../lib"_str };
}

auto append_mach_o_loader_paths(Requirements& output) -> void {
    for (auto relative : mach_o_loader_relative_paths()) {
        auto path = "@loader_path"_Str;
        if (relative != "."_str) {
            path.push_ascii('/');
            path.push_str(relative);
        }
        append_runtime_search(output, path.as_str(), "Lito shared library"_str);
    }
}

auto joined_runtime_search_value(ref<str> token) -> Option<ref<str>> {
    auto value = token.strip_prefix("--rpath="_str);
    return value.is_some() ? value : token.strip_prefix("-rpath="_str);
}

auto runtime_search_option(ref<str> token, bool elf) -> bool {
    return token == "-rpath"_str || (elf && token == "--rpath"_str);
}

auto runtime_link_option(ref<str> token) -> bool {
    return token == "--rpath-link"_str || token == "-rpath-link"_str;
}

auto enable_new_dtags(ref<str> token) -> bool {
    return token == "--enable-new-dtags"_str || token == "-enable-new-dtags"_str;
}

auto disable_new_dtags(ref<str> token) -> bool {
    return token == "--disable-new-dtags"_str || token == "-disable-new-dtags"_str;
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

auto append_runtime_search(Requirements& output,
                           ref<str>      value,
                           ref<str>      source,
                           ref<str>      token,
                           bool          elf) -> ArgumentResult<empty> {
    if (! elf) {
        rstd_try(validate_runtime_search(value, source, token));
        append_runtime_search(output, value, source);
        return Ok(empty {});
    }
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

auto take_linker_group_argument(Option<ref<str>>& remaining) -> ref<str> {
    auto text      = **remaining;
    auto separated = text.split_once(","_str);
    remaining      = separated.is_some() ? Some(separated->get<1>()) : None();
    return separated.is_some() ? separated->get<0>() : text;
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
        result.push_str(rstd::format("runtime-search={}:{}\n",
                                     requirement.path.len(),
                                     requirement.path.as_str())
                            .as_str());
    }
    return result;
}

auto strip_argument(ref<str> token, bool forwarded) -> Option<lito::artifact::StripMode> {
    if (token == "-s"_str || token == "--strip-all"_str ||
        (forwarded && token == "-strip-all"_str)) {
        return Some(lito::artifact::StripMode::Symbols);
    }
    if (token == "--strip-debug"_str ||
        (forwarded && (token == "-S"_str || token == "-strip-debug"_str)))
        return Some(lito::artifact::StripMode::DebugInfo);
    return None();
}

auto direct_profile_argument(ref<str> token) -> Option<ProfileArgument> {
    auto lto = lito::compiler::parse_lto_argument(token);
    if (lto.is_some()) return Some(ProfileArgument::Lto(*lto));
    auto strip = strip_argument(token, false);
    if (strip.is_some()) return Some(ProfileArgument::Strip(*strip));
    if (token.starts_with("-O"_str)) return Some(ProfileArgument::Optimization());
    if (token == "-g"_str || token == "-g0"_str || token == "-g1"_str || token == "-g2"_str ||
        token == "-g3"_str || token == "-gline-directives-only"_str ||
        token == "-gline-tables-only"_str || token == "-ggdb"_str || token == "-ggdb0"_str ||
        token == "-ggdb1"_str || token == "-ggdb2"_str || token == "-ggdb3"_str ||
        token == "-gdwarf"_str || token.starts_with("-gdwarf-"_str)) {
        return Some(ProfileArgument::DebugInfo());
    }
    return None();
}

auto profile_argument_tokens(ref<str> first, Option<ref<str>> second = None()) -> Vec<String> {
    auto result = Vec<String>::make();
    result.push(String::make(first));
    if (second.is_some()) result.push(String::make(*second));
    return result;
}

auto normalized_profile_token(ref<str> token) -> String {
    if (token == "-flto=fat"_str) return "-flto=full"_Str;
    if (token == "--strip-debug"_str || token == "--strip-all"_str)
        return rstd::format("-Wl,{}", token);
    return String::make(token);
}

auto append_profile_argument(NormalizedArguments& output,
                             ProfileArgument      argument,
                             Vec<String>          tokens) -> void {
    output.profile_arguments.push(ProfileArgumentOccurrence {
        .argument   = rstd::move(argument),
        .raw_tokens = rstd::move(tokens),
        .source     = output.arguments.source.clone(),
    });
}

auto project_host_arguments(const NormalizedArguments& input) -> NormalizedArguments {
    auto output = NormalizedArguments {
        .arguments =
            ArgumentSequence {
                .source   = input.arguments.source.clone(),
                .identity = input.arguments.identity.clone(),
            },
    };
    for (const auto& occurrence : input.profile_arguments) {
        const auto& argument = occurrence.argument;
        if (! argument.is_Lto() && ! argument.is_Strip()) continue;
        auto projected     = argument.is_Lto() ? ProfileArgument::Lto(argument.as_Lto().value)
                                               : ProfileArgument::Strip(argument.as_Strip().value);
        const auto& tokens = occurrence.raw_tokens;
        if (tokens.len() == usize(1)) {
            output.arguments.tokens.push(normalized_profile_token(tokens[usize {}].as_str()));
        } else {
            for (const auto& token : tokens) output.arguments.tokens.push(token.clone());
        }
        append_profile_argument(output, rstd::move(projected), tokens.clone());
    }
    return output;
}

auto driver_owns_action(ref<str> token) -> bool {
    return compiler::driver::is_managed_argument(token) || token == "-nostdlib++"_str ||
           token.starts_with("-stdlib="_str) || token == "-target"_str || token == "--target"_str ||
           token.starts_with("--target="_str) || token.starts_with("-target="_str);
}

auto output_option(ref<str> token, bool joined) -> bool {
    if (token == "-o"_str || token == "--output"_str || token.starts_with("--output="_str))
        return true;
    return joined && token.starts_with("-o"_str) && token != "-object"_str &&
           token != "-omagic"_str && token != "-oformat"_str &&
           ! token.starts_with("-oformat="_str);
}

auto coff_output_option(ref<str> token) -> bool {
    auto pair = token.split_once(":"_str);
    if (pair.is_none()) return false;
    auto name = String::make(pair->get<0>());
    name.as_mut_str().make_ascii_lowercase();
    return name == "/out"_str || name == "-out"_str || name == "/implib"_str ||
           name == "-implib"_str;
}

auto driver_takes_value(ref<str> token) -> bool {
    return token == "-l"_str || token == "-L"_str || token == "-F"_str ||
           token == "-framework"_str || token == "-weak_framework"_str || token == "-T"_str ||
           token == "-u"_str || token == "-z"_str || token == "-Xclang"_str ||
           token == "-Xassembler"_str || token == "-Xpreprocessor"_str;
}

struct PendingLinkerValue {
    ref<str> option;
    usize    index;
    bool     runtime_search;
};

struct LibraryOrder {
    usize         state_depth {};
    usize         group_depth {};
    bool          explicit_mode {};
    Option<usize> dl_position;
    usize         dl_width {};

    auto observe_dl(usize index, usize width) -> void {
        if (dl_position.is_some()) explicit_mode = true;
        dl_position = Some(index);
        dl_width    = width;
        if (state_depth != usize {} || group_depth != usize {}) explicit_mode = true;
    }

    auto is_positional() const -> bool {
        return explicit_mode || state_depth != usize {} || group_depth != usize {};
    }
};

auto observe_elf_library_order(LibraryOrder& order, ref<str> token) -> void {
    auto single = token.strip_prefix("-"_str);
    if (single.is_none()) return;
    auto name = **single;
    auto dual = name.strip_prefix("-"_str);
    if (dual.is_some()) name = **dual;
    if (name == "push-state"_str) {
        ++order.state_depth;
    } else if (name == "pop-state"_str) {
        if (order.state_depth != usize {}) --order.state_depth;
    } else if (name == "start-group"_str || name == "("_str || name == "start-lib"_str) {
        ++order.group_depth;
    } else if (name == "end-group"_str || name == ")"_str || name == "end-lib"_str) {
        if (order.group_depth != usize {}) --order.group_depth;
    } else if (order.state_depth == usize {} &&
               (name == "as-needed"_str || name == "no-as-needed"_str ||
                name == "whole-archive"_str || name == "no-whole-archive"_str ||
                name == "Bstatic"_str || name == "Bdynamic"_str || name == "dn"_str ||
                name == "dy"_str || name == "non_shared"_str || name == "call_shared"_str ||
                name == "static"_str)) {
        order.explicit_mode = true;
    }
}

struct ForwardedArguments {
    NormalizedArguments&       output;
    lito::artifact::Format     format;
    Option<PendingLinkerValue> pending;
    LibraryOrder               order;

    auto missing_value() const -> ArgumentError {
        const auto& source = output.arguments.source;
        if (pending->runtime_search)
            return ArgumentError::InvalidRuntimeSearchPath(
                source.clone(), String::make(pending->option), "path is missing"_Str);
        return ArgumentError::InvalidOption(
            source.clone(), pending->index, String::make(pending->option), "requires a value"_Str);
    }

    auto takes_value(ref<str> token) const -> bool {
        if (token == "-l"_str || token == "-L"_str || token == "-u"_str) return true;
        if (format == lito::artifact::Format::MachO)
            return token == "-framework"_str || token == "-weak_framework"_str ||
                   token == "-force_load"_str || token == "-install_name"_str ||
                   token == "-order_file"_str;
        if (format == lito::artifact::Format::Elf ||
            format == lito::artifact::Format::WebAssembly) {
            if (token == "-z"_str || token == "--wrap"_str || token == "-wrap"_str ||
                token == "-mllvm"_str)
                return true;
        }
        return format == lito::artifact::Format::Elf &&
               (runtime_link_option(token) || token == "-soname"_str || token == "--soname"_str ||
                token == "-T"_str || token == "--script"_str || token == "--version-script"_str ||
                token == "--dynamic-list"_str);
    }

    auto retain(ref<str> token, usize index, bool grouped) -> ArgumentResult<bool> {
        const auto& source = output.arguments.source;
        const auto  elf    = format == lito::artifact::Format::Elf;
        const auto  macho  = format == lito::artifact::Format::MachO;
        if (pending.is_some()) {
            if (token.is_empty()) return Err(missing_value());
            const auto value = *pending;
            pending          = None();
            if (! value.runtime_search) return Ok(true);
            rstd_try(append_runtime_search(
                output.requirements, token, source.as_str(), value.option, elf));
            return Ok(false);
        }
        if (token.is_empty())
            return Err(ArgumentError::InvalidOption(source.clone(),
                                                    index,
                                                    grouped ? "-Wl,"_Str : "-Xlinker"_Str,
                                                    "requires a value"_Str));
        if (output_option(token, elf || format == lito::artifact::Format::WebAssembly) ||
            (format == lito::artifact::Format::PeCoff && coff_output_option(token)))
            return Err(ArgumentError::InvalidOption(
                source.clone(), index, String::make(token), "overrides a Lito-owned setting"_Str));
        if (elf && disable_new_dtags(token))
            return Err(ArgumentError::LegacyRpath(source.clone(), String::make(token)));
        if (elf && enable_new_dtags(token)) return Ok(false);
        auto path = elf ? joined_runtime_search_value(token) : None();
        if (path.is_some()) {
            rstd_try(
                append_runtime_search(output.requirements, **path, source.as_str(), token, elf));
            return Ok(false);
        }
        const auto runtime_search = (elf || macho) && runtime_search_option(token, elf);
        if (runtime_search || takes_value(token)) {
            pending = Some(PendingLinkerValue { token, index, runtime_search });
            return Ok(! runtime_search);
        }
        auto joined = token.split_once("="_str);
        if (joined.is_some() && joined->get<1>().is_empty() && takes_value(joined->get<0>()))
            return Err(ArgumentError::InvalidOption(
                source.clone(), index, String::make(token), "requires a value"_Str));
        if (elf) observe_elf_library_order(order, token);
        auto strip = strip_argument(token, true);
        if (strip.is_some()) {
            auto tokens = grouped ? profile_argument_tokens(rstd::format("-Wl,{}", token).as_str())
                                  : profile_argument_tokens("-Xlinker"_str, Some(token));
            append_profile_argument(output, ProfileArgument::Strip(*strip), rstd::move(tokens));
        }
        return Ok(true);
    }

    auto group(Option<ref<str>> remaining, usize index) -> ArgumentResult<empty> {
        auto retained = String::make();
        while (remaining.is_some()) {
            auto argument = take_linker_group_argument(remaining);
            if (! rstd_try(retain(argument, index, true))) continue;
            retained.push_str(retained.is_empty() ? "-Wl,"_str : ","_str);
            retained.push_str(argument);
        }
        if (! retained.is_empty()) output.arguments.tokens.push(rstd::move(retained));
        return Ok(empty {});
    }
};

auto normalize_arguments(ArgumentSequence       input,
                         lito::artifact::Format format,
                         LibraryPolicy          policy) -> ArgumentResult<NormalizedArguments> {
    auto result = NormalizedArguments {
        .arguments =
            ArgumentSequence {
                .source   = rstd::move(input.source),
                .identity = rstd::move(input.identity),
            },
    };
    auto&       tokens     = result.arguments.tokens;
    const auto& source     = result.arguments.source;
    auto        forwarded  = ForwardedArguments { result, format, {}, {} };
    const auto  resolve_dl = [&](usize width) {
        if (format == lito::artifact::Format::Elf) {
            if (policy == LibraryPolicy::ExternalRequirements)
                forwarded.order.observe_dl(tokens.len(), width);
            return false;
        }
        append_system_library(result.requirements, "dl"_str, source.as_str());
        return true;
    };
    for (auto index = usize {}; index < input.tokens.len(); ++index) {
        auto token = input.tokens[index].as_str();
        auto group = token.strip_prefix("-Wl,"_str);
        if (group.is_some()) {
            rstd_try(forwarded.group(group, index));
            continue;
        }
        auto next = index + usize(1);
        if (token == "-Xlinker"_str) {
            if (next == input.tokens.len())
                return Err(ArgumentError::InvalidOption(
                    source.clone(), index, String::make(token), "requires a value"_Str));
            if (rstd_try(forwarded.retain(input.tokens[next].as_str(), index, false))) {
                tokens.push(input.tokens[index].clone());
                tokens.push(input.tokens[next].clone());
            }
            ++index;
            continue;
        }
        if (forwarded.pending.is_some()) return Err(forwarded.missing_value());

        if (driver_owns_action(token))
            return Err(ArgumentError::InvalidOption(
                source.clone(), index, String::make(token), "overrides a Lito-owned setting"_Str));
        if (token == "-pthread"_str) {
            result.requirements.posix_threads = true;
            result.requirements.thread_sources.push(source.clone());
            continue;
        }
        const auto elf = format == lito::artifact::Format::Elf;
        if (elf && disable_new_dtags(token))
            return Err(ArgumentError::LegacyRpath(source.clone(), String::make(token)));
        if (elf && enable_new_dtags(token)) continue;
        const auto runtime_search =
            (elf || format == lito::artifact::Format::MachO) && token == "-rpath"_str;
        if (runtime_search || driver_takes_value(token)) {
            if (next == input.tokens.len() || input.tokens[next].is_empty())
                return Err(ArgumentError::InvalidOption(
                    source.clone(), index, String::make(token), "requires a value"_Str));
            auto value = input.tokens[next].as_str();
            if (runtime_search) {
                rstd_try(
                    append_runtime_search(result.requirements, value, source.as_str(), token, elf));
            } else if (token != "-l"_str || value != "dl"_str || ! resolve_dl(usize(2))) {
                tokens.push(rstd::move(input.tokens[index]));
                tokens.push(rstd::move(input.tokens[next]));
            }
            ++index;
            continue;
        }
        if (token == "-ldl"_str && resolve_dl(usize(1))) continue;
        auto profile = direct_profile_argument(token);
        if (profile.is_some()) {
            append_profile_argument(
                result, rstd::move(profile).unwrap(), profile_argument_tokens(token));
            tokens.push(normalized_profile_token(token));
            continue;
        }
        if (token.starts_with("-flto="_str))
            return Err(ArgumentError::UnsupportedLto(source.clone(), String::make(token)));
        tokens.push(rstd::move(input.tokens[index]));
    }
    if (forwarded.pending.is_some()) return Err(forwarded.missing_value());
    // An external -ldl can move to the system requirements only if its mode stays unchanged.
    const auto& order = forwarded.order;
    if (order.dl_position.is_some() && ! order.is_positional()) {
        for (auto i = usize {}; i < order.dl_width; ++i) tokens.remove(*order.dl_position);
        append_system_library(result.requirements, "dl"_str, source.as_str());
    }
    return Ok(rstd::move(result));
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

auto replace_runtime_search_paths(Requirements& output, const Vec<String>& paths, ref<str> source)
    -> void {
    output.runtime_search_paths.clear();
    for (const auto& path : paths) {
        output.runtime_search_paths.push(RuntimeSearchRequirement {
            .path   = path.clone(),
            .source = String::make(source),
        });
    }
}

auto origin_relative_runtime_search_path(const lito::artifact::OriginRelativeRuntimePath& path)
    -> String {
    auto value = "$ORIGIN"_Str;
    for (auto component : path.path.as_path().components()) {
        if (component.is_cur_dir()) continue;
        auto name = component.as_os_str().to_string_lossy();
        value.push_ascii('/');
        value.push_str(name.as_str());
    }
    return value;
}

auto replace_runtime_search_paths(Requirements&                     output,
                                  const lito::artifact::ElfRunpath& runpath,
                                  ref<str>                          source) -> void {
    output.runtime_search_paths.clear();
    for (const auto& path : runpath.paths) {
        auto value = origin_relative_runtime_search_path(path);
        append_runtime_search(output, value.as_str(), source);
    }
}

} // namespace lito::link
