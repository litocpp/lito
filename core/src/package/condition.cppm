module;
#include <rstd/macro.hpp>

export module lito.core:package.condition;

import rstd;
import lito.system;
import :condition;
import :package.graph;
import :package.error;

using namespace rstd::prelude;
using namespace rstd::literals;

export namespace lito::package
{

struct PackageConditionEnvironment {
    lito::condition::Context target;
    lito::condition::Context host;
    void*                    host_state {};
    PackageResult<lito::condition::Context> (*resolve_host)(void*) {};
};

auto make_target_condition_environment(const lito::system::BuildPlatform& platform)
    -> lito::condition::Context {
    auto context = lito::condition::Context {};
    context.set_string("target.os"_Str, platform.effective_target.platform_name().into());
    context.set_string("target.vendor"_Str, platform.effective_target.vendor.clone());
    context.set_string("target.family"_Str, platform.effective_target.family_name().into());
    context.set_string("target.environment"_Str,
                       platform.effective_target.environment_name().into());
    context.set_string(
        "target.arch"_Str,
        lito::system::architecture_name(platform.effective_target.architecture).into());
    context.set_string("target.triple"_Str, platform.effective_target.triple.clone());
    context.set_string("host.os"_Str, platform.host.os.clone());
    context.set_string("host.arch"_Str,
                       lito::system::architecture_name(platform.host.architecture).into());
    context.set_bool("build.cross"_Str, platform.cross);
    return context;
}

auto make_condition_environment(const lito::system::BuildPlatform& platform,
                                ref<str>                           profile,
                                ref<str>                           standard_library,
                                ref<str> standard_library_runtime) -> lito::condition::Context {
    auto context = make_target_condition_environment(platform);
    context.set_string("profile.name"_Str, profile.into());
    context.set_string("toolchain.compiler"_Str, "clang"_Str);
    context.set_string("toolchain.stdlib"_Str, standard_library.into());
    context.set_string("toolchain.stdlib-runtime"_Str, standard_library_runtime.into());
    return context;
}

auto make_package_condition_context(const ResolvedPackage&          package,
                                    const lito::condition::Context& environment)
    -> lito::condition::Context {
    auto context = environment.clone();
    for (const auto& feature : package.features) {
        auto key = "feature."_Str;
        key.push_str(feature.name.as_str());
        context.set_bool(rstd::move(key), feature.enabled);
    }
    return context;
}

auto dependency_condition_matches(const ResolvedPackage&          owner,
                                  ref<str>                        name,
                                  const DependencyActivation&     activation,
                                  const lito::condition::Context& context) -> PackageResult<bool> {
    if (activation.condition.is_none()) return Ok(true);
    auto matched = lito::condition::evaluate(activation.condition->expression, context);
    if (matched.is_err()) {
        return Err(PackageError::Message(
            rstd::format("package '{}' manifest '{}' dependency '{}' condition '{}' is invalid: {}",
                         owner.manifest.name.as_str(),
                         owner.manifest.manifest_path.as_path(),
                         name,
                         activation.condition->source.as_str(),
                         rstd::move(matched).unwrap_err())));
    }
    return Ok(*matched);
}

auto required_dependency_matches(const ResolvedPackage&          owner,
                                 ResolvedRequiredDependency&     dependency,
                                 const lito::condition::Context& context,
                                 bool                            host) -> PackageResult<bool> {
    auto& activation = dependency.activation;
    auto  name       = resolved_dependency_name(dependency);
    if (activation.condition.is_none() ||
        ! activation.condition->expression.references_key("build.link-stdlib"_str))
        return dependency_condition_matches(owner, name, activation, context);

    // Preserve the union for package selection. Each final link chooses its own edge.
    auto  scoped = context.clone();
    auto& links  = host ? activation.host_links : activation.target_links;
    scoped.set_bool("build.link-stdlib"_Str, false);
    links.without_stdlib = rstd_try(dependency_condition_matches(owner, name, activation, scoped));
    scoped.set_bool("build.link-stdlib"_Str, true);
    links.with_stdlib = rstd_try(dependency_condition_matches(owner, name, activation, scoped));
    return Ok(links.with_stdlib || links.without_stdlib);
}

auto resolve_build_tool_conditions(ResolvedPackage&                package,
                                   const lito::condition::Context& context,
                                   bool host_instance) -> PackageResult<empty> {
    auto activity = Vec<bool>::with_capacity(package.manifest.build_tools.len());
    for (const auto& tool : package.manifest.build_tools) {
        auto enabled = true;
        if (tool.condition.is_some()) {
            auto matched = lito::condition::evaluate(tool.condition->expression, context);
            if (matched.is_err()) {
                return Err(PackageError::Message(rstd::format(
                    "package '{}' manifest '{}' build-tool '{}' condition '{}' is invalid: {}",
                    package.manifest.name.as_str(),
                    package.manifest.manifest_path.as_path(),
                    tool.alias.as_str(),
                    tool.condition->source.as_str(),
                    rstd::move(matched).unwrap_err())));
            }
            enabled = *matched;
        }
        activity.push(bool(enabled));
    }
    package.inputs(host_instance).build_tools = Some(rstd::move(activity));
    return Ok(empty {});
}

template<class Requirement, class Condition>
auto select_external_dependencies(const ResolvedPackage&          package,
                                  const Vec<Requirement>&         declarations,
                                  const lito::condition::Context& context,
                                  ref<str>                        provider,
                                  Condition condition) -> PackageResult<Vec<Requirement>> {
    auto selected = Vec<Requirement>::with_capacity(declarations.len());
    for (const auto& dependency : declarations) {
        const auto& guard = condition(dependency);
        if (guard.is_some()) {
            auto matched = lito::condition::evaluate(guard->expression, context);
            if (matched.is_err()) {
                return Err(PackageError::Message(
                    rstd::format("package '{}' manifest '{}' {} external dependency '{}' condition "
                                 "'{}' is invalid: {}",
                                 package.manifest.name.as_str(),
                                 package.manifest.manifest_path.as_path(),
                                 provider,
                                 dependency.alias.as_str(),
                                 guard->source.as_str(),
                                 rstd::move(matched).unwrap_err())));
            }
            if (! *matched) continue;
        }
        selected.push(dependency.clone());
    }
    return Ok(rstd::move(selected));
}

auto resolve_external_dependency_conditions(ResolvedPackage&                package,
                                            const lito::condition::Context& context,
                                            bool host) -> PackageResult<empty> {
    const auto guard = [](const auto& dependency) -> const auto& {
        return dependency.condition;
    };
    auto pkg_config =
        rstd_try(select_external_dependencies(package,
                                              package.manifest.pkg_config_external_dependencies,
                                              context,
                                              "pkg-config"_str,
                                              guard));
    auto cmake = rstd_try(select_external_dependencies(
        package, package.manifest.cmake_external_dependencies, context, "CMake"_str, guard));
    auto cargo = rstd_try(select_external_dependencies(package,
                                                       package.manifest.cargo_external_dependencies,
                                                       context,
                                                       "Cargo"_str,
                                                       [](const auto& dependency) -> const auto& {
                                                           return dependency.consumption.condition;
                                                       }));
    package.inputs(host).external = Some(SelectedExternalDependencies {
        .pkg_config = rstd::move(pkg_config),
        .cmake      = rstd::move(cmake),
        .cargo      = rstd::move(cargo),
    });
    return Ok(empty {});
}

auto resolve_external_dependency_conditions(ResolvedPackage&                package,
                                            const lito::condition::Context& context)
    -> PackageResult<empty> {
    return resolve_external_dependency_conditions(package, context, package.host_view);
}

auto resolve_instance_conditions(ResolvedPackage&                package,
                                 const lito::condition::Context& context,
                                 bool                            host) -> PackageResult<empty> {
    if (package.inputs(host).resolved()) return Ok(empty {});
    rstd_try(resolve_external_dependency_conditions(package, context, host));
    return resolve_build_tool_conditions(package, context, host);
}

} // namespace lito::package
