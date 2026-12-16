module;
#include <rstd/enum.hpp>
#include <rstd/macro.hpp>

export module lito.core:manifest.profile;

import rstd;
import :artifact;

using namespace rstd::prelude;
using ErrorBox = Box<dyn<rstd::error::Error>>;
using namespace rstd::literals;

export namespace lito::manifest
{

enum class Optimization
{
    Default,
    None,
    Level1,
    Level2,
    Level3,
    Level4,
    Debug,
    Size,
    SizeMin,
    Fast,
};

enum class DebugInfo
{
    None,
    LineDirectivesOnly,
    LineTablesOnly,
    Limited,
    Full,
};

enum class Lto
{
    Off,
    Thin,
    Fat,
};

struct BuildProfileName {
    String value { "debug"_Str };

    auto as_str() const noexcept -> ref<str> { return value.as_str(); }

    auto clone() const -> BuildProfileName { return BuildProfileName { .value = value.clone() }; }

    auto operator==(const BuildProfileName&) const noexcept -> bool = default;
};

class BuildProfileError {
    RSTD_ENUM(BuildProfileError, (Options, (ErrorBox source;)), (Message, (String message;)))
};

template<typename T>
using BuildProfileResult = Result<T, BuildProfileError>;

enum class BuildProfileFamily
{
    Debug,
    Release,
    Plain,
};

template<typename T>
struct ProfileSetting {
    Option<T> fixed;

    static auto delegated() -> ProfileSetting { return {}; }

    static auto with_value(T value) -> ProfileSetting {
        return ProfileSetting { .fixed = Some(value) };
    }

    auto is_delegated() const noexcept -> bool { return fixed.is_none(); }
};

struct BooleanProfileSetting {
    bool value { true };
    bool delegated { false };

    static auto with_value(bool value) -> BooleanProfileSetting {
        return BooleanProfileSetting { .value = value };
    }

    static auto delegated_with_fallback(bool value) -> BooleanProfileSetting {
        return BooleanProfileSetting { .value = value, .delegated = true };
    }

    auto is_delegated() const noexcept -> bool { return delegated; }
    auto default_value() const noexcept -> bool { return value; }
};

class ProfileRunpath : public DefaultInClass<ProfileRunpath, Clone> {
    Vec<String> paths_;

    explicit ProfileRunpath(Vec<String> paths): paths_(rstd::move(paths)) {}

public:
    static auto parse(Vec<String> paths, ref<str> context) -> Result<ProfileRunpath, String> {
        for (usize index {}; index < paths.len(); ++index) {
            auto path = paths[index].as_str();
            if (! path.starts_with("/"_str) && path != "$ORIGIN"_str &&
                ! path.starts_with("$ORIGIN/"_str)) {
                return Err(rstd::format(
                    "{}[{}] must be an absolute path or start with '$ORIGIN/'", context, index));
            }
            if (path.contains(":"_str) || path.contains("\0"_str)) {
                return Err(rstd::format("{}[{}] must not contain ':' or NUL", context, index));
            }
        }
        return Ok(ProfileRunpath(rstd::move(paths)));
    }

    auto paths() const noexcept -> const Vec<String>& { return paths_; }

    auto clone() const -> ProfileRunpath { return ProfileRunpath(paths_.clone()); }
};

using ProfileRunpathOverrides = rstd::collections::BTreeMap<String, ProfileRunpath>;

struct BuildProfileDefinition {
    BuildProfileName                  name;
    Option<BuildProfileName>          inherits;
    Option<bool>                      exceptions;
    Option<bool>                      host_exceptions;
    Option<bool>                      rtti;
    Option<bool>                      safety;
    Option<Optimization>              optimization;
    Option<DebugInfo>                 debug_info;
    Option<lito::artifact::StripMode> strip;
    Option<Lto>                       lto;
    Option<ProfileRunpath>            runpath;

    auto clone() const -> BuildProfileDefinition {
        auto result = BuildProfileDefinition {
            .name            = name.clone(),
            .exceptions      = exceptions,
            .host_exceptions = host_exceptions,
            .rtti            = rtti,
            .safety          = safety,
            .optimization    = optimization,
            .debug_info      = debug_info,
            .strip           = strip,
            .lto             = lto,
        };
        if (inherits.is_some()) result.inherits = Some(inherits->clone());
        if (runpath.is_some()) result.runpath = Some(runpath->clone());
        return result;
    }
};

struct BaseProfileDefinition {
    Option<bool> exceptions;
    Option<bool> host_exceptions;
    Option<bool> rtti;
    Option<bool> safety;
};

struct ResolvedBuildProfile {
    BuildProfileName                          name;
    BuildProfileFamily                        family { BuildProfileFamily::Debug };
    BooleanProfileSetting                     exceptions;
    Option<bool>                              host_exceptions;
    BooleanProfileSetting                     rtti;
    bool                                      safety {};
    ProfileSetting<Optimization>              optimization;
    ProfileSetting<DebugInfo>                 debug_info;
    ProfileSetting<lito::artifact::StripMode> strip;
    ProfileSetting<Lto>                       lto;
    ProfileSetting<bool>                      ndebug;
    Option<ProfileRunpath>                    runpath;
};

struct ProjectProfile {
    BaseProfileDefinition       base;
    Vec<BuildProfileDefinition> build_profiles;

    auto clone() const -> ProjectProfile {
        auto profiles = build_profiles.iter()
                            .map([](auto profile) {
                                return profile->clone();
                            })
                            .collect<Vec<BuildProfileDefinition>>();
        return ProjectProfile {
            .base           = base,
            .build_profiles = rstd::move(profiles),
        };
    }
};

} // namespace lito::manifest

export namespace rstd
{

template<>
struct Impl<cmp::PartialEq<lito::manifest::BuildProfileName>, lito::manifest::BuildProfileName>
    : cmp::PartialEqFromOperator<lito::manifest::BuildProfileName> {};

template<>
struct Impl<cmp::Eq, lito::manifest::BuildProfileName> {};

template<>
struct Impl<fmt::Display, lito::manifest::BuildProfileError>
    : ImplBase<lito::manifest::BuildProfileError> {
    auto fmt(fmt::Formatter& formatter) const -> bool {
        const auto& error = this->self();
        if (error.is_Options()) {
            return formatter.write_raw("build profile options are invalid",
                                       sizeof("build profile options are invalid") - 1);
        }
        return formatter.write_str(error.as_Message().message.as_str());
    }
};

template<>
struct Impl<fmt::Debug, lito::manifest::BuildProfileError>
    : ImplBase<lito::manifest::BuildProfileError> {
    auto fmt(fmt::Formatter& formatter) const -> bool {
        return as<fmt::Display>(this->self()).fmt(formatter);
    }
};

template<>
struct Impl<error::Error, lito::manifest::BuildProfileError>
    : ImplBase<lito::manifest::BuildProfileError> {
    auto source() const noexcept -> Option<error::ErrorRef> {
        const auto& error = this->self();
        if (! error.is_Options()) return None();
        return Some(error.as_Options().source.as_ref());
    }
};

} // namespace rstd

export namespace lito::manifest
{

auto valid_build_profile_name(ref<str> value) noexcept -> bool {
    if (value.is_empty() || value == "base"_str || value == "exceptions"_str ||
        value == "rtti"_str) {
        return false;
    }
    for (const auto character : value) {
        const auto ascii = character.to_primitive();
        if (! ((ascii >= 'a' && ascii <= 'z') || (ascii >= 'A' && ascii <= 'Z') ||
               (ascii >= '0' && ascii <= '9') || ascii == '-' || ascii == '_')) {
            return false;
        }
    }
    return true;
}

auto builtin_build_profile_names() noexcept -> ref<str> {
    return "debug, release, relwithdebinfo, plain"_str;
}

} // namespace lito::manifest

using namespace lito::manifest;

auto definition(const ProjectProfile& project, ref<str> name)
    -> Option<ref<BuildProfileDefinition>> {
    for (const auto& candidate : project.build_profiles) {
        if (candidate.name.as_str() == name) {
            return Some(ref<BuildProfileDefinition>::from_raw_parts(rstd::addressof(candidate)));
        }
    }
    return None();
}

auto is_builtin_profile(ref<str> name) noexcept -> bool {
    return name == "debug"_str || name == "release"_str || name == "relwithdebinfo"_str ||
           name == "plain"_str;
}

auto inherited_cycle(const Vec<String>& path, ref<str> name) -> Option<String> {
    auto cycle = false;
    auto first = true;
    auto text  = "build profile inheritance cycle: "_Str;
    for (const auto& item : path) {
        if (item.as_str() == name) cycle = true;
        if (! cycle) continue;
        if (! first) text.push_str(" -> "_str);
        text.push_str(item.as_str());
        first = false;
    }
    if (! cycle) return None();
    text.push_str(" -> "_str);
    text.push_str(name);
    return Some(rstd::move(text));
}

auto apply_definition(ResolvedBuildProfile profile, const BuildProfileDefinition& value)
    -> ResolvedBuildProfile {
    profile.name = value.name.clone();
    if (value.exceptions.is_some()) {
        profile.exceptions = BooleanProfileSetting::with_value(*value.exceptions);
    }
    if (value.host_exceptions.is_some()) profile.host_exceptions = value.host_exceptions;
    if (value.rtti.is_some()) profile.rtti = BooleanProfileSetting::with_value(*value.rtti);
    if (value.safety.is_some()) profile.safety = *value.safety;
    if (value.optimization.is_some()) {
        profile.optimization = ProfileSetting<Optimization>::with_value(*value.optimization);
    }
    if (value.debug_info.is_some()) {
        profile.debug_info = ProfileSetting<DebugInfo>::with_value(*value.debug_info);
    }
    if (value.strip.is_some()) {
        profile.strip = ProfileSetting<lito::artifact::StripMode>::with_value(*value.strip);
    }
    if (value.lto.is_some()) profile.lto = ProfileSetting<Lto>::with_value(*value.lto);
    if (value.runpath.is_some()) profile.runpath = Some(value.runpath->clone());
    return profile;
}

auto apply_runpath_override(ResolvedBuildProfile profile, const ProfileRunpathOverrides& overrides)
    -> ResolvedBuildProfile {
    auto configured = overrides.get(profile.name.as_str());
    if (configured.is_some()) profile.runpath = Some((*configured)->clone());
    return profile;
}

struct ResolvedBaseProfile {
    bool         exceptions { true };
    Option<bool> host_exceptions;
    bool         rtti { true };
    bool         safety {};
};

auto resolve_base_profile(const ProjectProfile& project) -> ResolvedBaseProfile {
    auto profile = ResolvedBaseProfile { .host_exceptions = project.base.host_exceptions };
    if (project.base.exceptions.is_some()) profile.exceptions = *project.base.exceptions;
    if (project.base.rtti.is_some()) profile.rtti = *project.base.rtti;
    if (project.base.safety.is_some()) profile.safety = *project.base.safety;
    return profile;
}

auto resolve_profile(const ProjectProfile&          project,
                     ref<str>                       name,
                     Vec<String>                    path,
                     const ProfileRunpathOverrides& overrides = {})
    -> BuildProfileResult<ResolvedBuildProfile> {
    if (name == "base"_str) {
        return Err(BuildProfileError::Message(
            "profile 'base' is the common profile root and cannot be selected or inherited"_Str));
    }
    auto cycle = inherited_cycle(path, name);
    if (cycle.is_some()) return Err(BuildProfileError::Message(rstd::move(cycle).unwrap()));
    path.push(String::make(name));

    auto declared = definition(project, name);
    if (is_builtin_profile(name)) {
        const auto base    = resolve_base_profile(project);
        auto       profile = ResolvedBuildProfile {
            .name            = BuildProfileName { .value = String::make(name) },
            .family          = BuildProfileFamily::Plain,
            .exceptions      = BooleanProfileSetting::with_value(base.exceptions),
            .host_exceptions = base.host_exceptions,
            .rtti            = BooleanProfileSetting::with_value(base.rtti),
            .safety          = base.safety,
        };
        if (name == "debug"_str) {
            profile.family       = BuildProfileFamily::Debug;
            profile.optimization = ProfileSetting<Optimization>::with_value(Optimization::None);
            profile.debug_info   = ProfileSetting<DebugInfo>::with_value(DebugInfo::Full);
            profile.strip        = ProfileSetting<lito::artifact::StripMode>::with_value(
                lito::artifact::StripMode::None);
            profile.lto    = ProfileSetting<Lto>::with_value(Lto::Off);
            profile.ndebug = ProfileSetting<bool>::with_value(false);
        } else if (name == "release"_str || name == "relwithdebinfo"_str) {
            profile.family       = BuildProfileFamily::Release;
            profile.optimization = ProfileSetting<Optimization>::with_value(
                name == "release"_str ? Optimization::Level3 : Optimization::Level2);
            profile.debug_info = ProfileSetting<DebugInfo>::with_value(
                name == "release"_str ? DebugInfo::None : DebugInfo::Full);
            profile.strip = ProfileSetting<lito::artifact::StripMode>::with_value(
                lito::artifact::StripMode::None);
            profile.lto    = ProfileSetting<Lto>::with_value(Lto::Off);
            profile.ndebug = ProfileSetting<bool>::with_value(true);
        } else {
            profile.exceptions = BooleanProfileSetting::delegated_with_fallback(base.exceptions);
            profile.rtti       = BooleanProfileSetting::delegated_with_fallback(base.rtti);
        }
        if (declared.is_some()) profile = apply_definition(rstd::move(profile), **declared);
        return Ok(apply_runpath_override(rstd::move(profile), overrides));
    }

    if (declared.is_none()) {
        auto message = rstd::format(
            "unknown profile '{}'; available profiles: {}", name, builtin_build_profile_names());
        for (const auto& candidate : project.build_profiles) {
            if (is_builtin_profile(candidate.name.as_str())) continue;
            message.push_str(", "_str);
            message.push_str(candidate.name.as_str());
        }
        return Err(BuildProfileError::Message(rstd::move(message)));
    }
    if ((**declared).inherits.is_none()) {
        return Err(BuildProfileError::Message(
            rstd::format("custom profile '{}' must declare inherits", name)));
    }
    auto inherited = rstd_try(
        resolve_profile(project, (**declared).inherits->as_str(), rstd::move(path), overrides));
    return Ok(
        apply_runpath_override(apply_definition(rstd::move(inherited), **declared), overrides));
}

export namespace rstd
{

template<>
struct Impl<convert::TryFrom<ref<str>>, lito::manifest::BuildProfileName> {
    using Error = lito::manifest::BuildProfileError;

    static auto try_from(ref<str> name) -> Result<lito::manifest::BuildProfileName, Error> {
        if (name == "base"_str) {
            return Err(lito::manifest::BuildProfileError::Message(
                "profile 'base' is the common profile root and cannot be selected"_Str));
        }
        if (! lito::manifest::valid_build_profile_name(name)) {
            return Err(lito::manifest::BuildProfileError::Message(rstd::format(
                "invalid profile '{}'; expected ASCII letters, digits, '-' or '_'", name)));
        }
        return Ok(lito::manifest::BuildProfileName {
            .value = String::make(name),
        });
    }
};

} // namespace rstd

export namespace lito::manifest
{

auto parse_build_profile(ref<str> name) -> BuildProfileResult<BuildProfileName> {
    return rstd::try_from<BuildProfileName>(name);
}

auto build_profile_name(const BuildProfileName& profile) noexcept -> ref<str> {
    return profile.as_str();
}

auto validate_build_profiles(const ProjectProfile& project) -> BuildProfileResult<empty> {
    for (usize index {}; index < project.build_profiles.len(); ++index) {
        const auto& profile = project.build_profiles[index];
        if (! valid_build_profile_name(profile.name.as_str())) {
            return Err(BuildProfileError::Message(
                rstd::format("invalid build profile name '{}'", profile.name.as_str())));
        }
        for (usize prior {}; prior < index; ++prior) {
            if (project.build_profiles[prior].name == profile.name) {
                return Err(BuildProfileError::Message(rstd::format(
                    "build profile '{}' is declared more than once", profile.name.as_str())));
            }
        }
        const auto builtin = is_builtin_profile(profile.name.as_str());
        if (builtin && profile.inherits.is_some()) {
            return Err(BuildProfileError::Message(rstd::format(
                "built-in profile '{}' cannot declare inherits", profile.name.as_str())));
        }
        if (! builtin && profile.inherits.is_none()) {
            return Err(BuildProfileError::Message(
                rstd::format("custom profile '{}' must declare inherits", profile.name.as_str())));
        }
        rstd_try(resolve_profile(project, profile.name.as_str(), Vec<String>::make()));
    }
    return Ok(empty {});
}

auto resolve_build_profile(const ProjectProfile&          project,
                           const BuildProfileName&        name,
                           const ProfileRunpathOverrides& overrides = {})
    -> BuildProfileResult<ResolvedBuildProfile> {
    if (name.as_str() == "base"_str) {
        return Err(BuildProfileError::Message(
            "profile 'base' is the common profile root and cannot be selected"_Str));
    }
    rstd_try(validate_build_profiles(project));
    return resolve_profile(project, name.as_str(), Vec<String>::make(), overrides);
}

} // namespace lito::manifest
