module;
#include <rstd/macro.hpp>

module lito.driver;

import rstd;
import lito.tools;
import lito.core;
import :build;
import :build.error;
import :build.event;
import :build.setup;
import :build.project;
import :config.registry;
import lito.cpp;
import :install;
import :install.project;
import :install.package;
import :project;
import :project.error;
import lito.system;
import lito.toolchain;

using namespace rstd::prelude;
using namespace lito::system;
using namespace rstd::literals;

namespace lito
{

template<typename T>
auto install_project_failure(ProjectResult<T> result) -> InstallResult<T> {
    if (result.is_ok()) return Ok(rstd::move(result).unwrap());
    return Err(InstallError::Build(BuildError::Project(rstd::move(result).unwrap_err())));
}

struct InstallStripContext {
    const LlvmStrip*              provider {};
    const Option<BuildEventSink>* observer {};
};

auto apply_install_strip(void* raw_context, const InstallStripRequest& request)
    -> ToolchainResult<rstd::time::Duration>;

auto resolve_install_recipes(const lito::package::ResolvedPackageSelection& selection,
                             const TargetInfo&                              target,
                             const Vec<String>&                             binaries,
                             ref<str> profile) -> InstallResult<Vec<InstallRecipe>> {
    auto       selected_owners = rstd_try(resolve_install_packages(selection, target));
    auto       recipes         = Vec<InstallRecipe>::make();
    const auto format =
        lito::artifact::product_format(lito::artifact::ProductKind::SharedLibrary, target);
    for (const auto& owner : selected_owners) {
        if (owner.direct && owner.script.is_some() && ! binaries.is_empty()) {
            return Err(InstallError::Message(rstd::format(
                "--bin cannot filter install recipe package '{}'", owner.name.as_str())));
        }
        if (owner.script.is_some()) {
            recipes.push(rstd_try(execute_install_script(
                owner,
                InstallScriptContext {
                    .profile     = String::make(profile),
                    .target      = target.triple.clone(),
                    .target_arch = String::make(architecture_name(target.architecture)),
                })));
            continue;
        }
        auto recipe = InstallRecipe {
            .owner   = owner.name.clone(),
            .version = owner.version.clone(),
            .root    = owner.root.clone(),
            .source  = owner.source.clone(),
        };
        for (const auto& dependency : owner.runtime_dependencies) {
            recipe.runtime_dependencies.push(InstallRuntimeDependency {
                .name            = dependency.name.clone(),
                .source_identity = dependency.source_identity.clone(),
            });
        }
        for (const auto& selected : owner.targets) {
            if (selected.target.kind != lito::package::PackageTargetKind::Binary) {
                auto destination = default_native_library_destination(
                    format, PathBuf::from(selected.artifact_name.as_str()).as_path());
                if (destination.is_none()) continue;
                if (owner.direct && ! binaries.is_empty()) continue;
                recipe.artifacts.push(InstallArtifactRecipe {
                    .target      = selected.target.clone(),
                    .destination = rstd::move(destination).unwrap(),
                });
                continue;
            }
            if (owner.direct && ! binaries.is_empty()) {
                auto matched = false;
                for (const auto& requested : binaries) {
                    if (requested == selected.target.name.as_str()) matched = true;
                }
                if (! matched) continue;
            }
            auto destination = PathBuf::from("bin"_str);
            destination.push(PathBuf::from(selected.artifact_name.as_str()).as_path());
            recipe.artifacts.push(InstallArtifactRecipe {
                .target      = selected.target.clone(),
                .destination = rstd::move(destination),
            });
        }
        if (recipe.artifacts.is_empty()) {
            const auto has_binary = owner.targets.iter().any([](auto selected) {
                return selected->target.kind == lito::package::PackageTargetKind::Binary;
            });
            if (default_native_library_directory(format).is_some() && owner.direct &&
                ! binaries.is_empty() && ! has_binary)
                continue;
            return Err(InstallError::Message(rstd::format(
                "package '{}' has no selected installable binaries", owner.name.as_str())));
        }
        recipes.push(rstd::move(recipe));
    }
    if (recipes.is_empty()) {
        return Err(InstallError::Message("project has no selected installable binaries"_Str));
    }
    return Ok(rstd::move(recipes));
}

auto resolve_install_requirements(const lito::package::ResolvedPackageSelection& selection,
                                  const Vec<InstallRecipe>&                      recipes,
                                  const TargetInfo&                              target,
                                  const BuildRequest&                            build)
    -> InstallResult<InstallBuildRequirements> {
    if (lito::artifact::product_format(lito::artifact::ProductKind::Executable, target) !=
        lito::artifact::Format::Elf)
        return resolve_install_build_requirements(selection, recipes, target);
    auto profile =
        lito::manifest::resolve_build_profile(selection.graph.profile,
                                              *build.profile,
                                              build.configuration.global_options.profile_runpaths);
    if (profile.is_err()) {
        return Err(InstallError::Build(
            BuildError::Project(ProjectError::Profile(rstd::move(profile).unwrap_err()))));
    }
    return resolve_install_build_requirements(selection, recipes, target, profile->runpath);
}

auto publish_install(InstallJob&                       request,
                     InstallPlan                       plan,
                     InstallBuildOutcome               build,
                     const ResolvedProcessEnvironment& environment)
    -> InstallResult<InstallSummary> {
    auto strip_requirement = Option<lito::tools::HostToolRequirement> {};
    for (const auto& package : plan.packages) {
        for (const auto& entry : package.entries) {
            if (entry.transforms.is_empty() || strip_requirement.is_some()) continue;
            strip_requirement = Some(lito::tools::install_entry_tool_requirement(
                lito::tools::HostToolCapability::ArtifactStripping,
                package.name.as_str(),
                entry.relative_destination.as_path().to_string_lossy().as_str()));
        }
    }
    auto strip_provider = Option<LlvmStrip> {};
    if (strip_requirement.is_some()) {
        auto resolver = lito::tools::ToolResolver(
            environment, request.build.tools.clone(), request.build.tool_reporter);
        auto resolved_strip = resolver.require(lito::tools::Tool::Strip, *strip_requirement);
        if (resolved_strip.is_err()) {
            return Err(
                InstallError::Message(rstd::format("cannot resolve LLVM strip executable: {}",
                                                   rstd::move(resolved_strip).unwrap_err())));
        }
        strip_provider =
            Some(LlvmStrip(rstd::move(resolved_strip).unwrap().executable, environment));
    }
    auto strip_context = InstallStripContext {
        .provider = strip_provider.is_some() ? rstd::addressof(*strip_provider) : nullptr,
        .observer = rstd::addressof(request.build.observer),
    };
    auto strip_executor = Option<InstallStripExecutor> {};
    if (strip_requirement.is_some()) {
        strip_executor = Some(InstallStripExecutor {
            .context = rstd::addressof(strip_context),
            .apply   = apply_install_strip,
        });
    }
    auto stored = rstd_try(install_artifacts(InstallStoreRequest {
        .destination = rstd::move(request.destination),
        .packages    = rstd::move(plan.packages),
        .strip       = rstd::move(strip_executor),
        .force       = request.force,
    }));
    return Ok(InstallSummary {
        .build       = rstd::move(build),
        .destination = rstd::move(stored.destination),
        .packages    = rstd::move(stored.packages),
        .binaries    = rstd::move(stored.binaries),
        .entries     = rstd::move(stored.entries),
        .links       = rstd::move(stored.links),
    });
}

auto apply_install_strip(void* raw_context, const InstallStripRequest& request)
    -> ToolchainResult<rstd::time::Duration> {
    auto& context = *static_cast<InstallStripContext*>(raw_context);
    auto  target  = String::make(request.package);
    if (request.origin != nullptr && request.origin->is_ExternalAsset()) {
        const auto& external = request.origin->as_ExternalAsset();
        target.push_str("::"_str);
        target.push_str(external.dependency.as_str());
        target.push_ascii(':');
        target.push_str(external.set.as_str());
        target.push_ascii('/');
        target.push_str(external.path.as_path().to_string_lossy().as_str());
    }
    if (context.observer != nullptr && context.observer->is_some()) {
        const auto& observer = **context.observer;
        if (observer.notify != nullptr) {
            observer.notify(
                observer.context,
                BuildEvent { BuildEventKind::Strip, target.as_str(), request.destination });
        }
    }
    return context.provider->strip_in_place(
        request.staged, request.mode, request.working_directory);
}

} // namespace lito

namespace lito
{

auto install_jobs(const BuildRequest& build) -> usize {
    auto jobs = build.execution.scan.jobs.is_some() ? *build.execution.scan.jobs : usize(1);
    if (build.execution.scan.jobs.is_none()) {
        auto available = rstd::thread::available_parallelism();
        if (available.is_ok()) jobs = available->get();
    }
    return jobs;
}

auto lock_install_product(const BuildRequest& build) -> InstallResult<BuildOutputLock> {
    auto base = BuildDirectory::resolve(
        build.selection.root.as_path(), build.build_directory.as_path(), build.profile->as_str());
    const auto  default_build_cache = config::UserBuildCacheConfig {};
    const auto& build_cache =
        build.registries.is_some() ? build.registries->build_cache() : default_build_cache;
    auto output_lock = BuildOutputLock::acquire(
        build.selection.root.as_path(), base.path(), build_cache.resolve_directory().ok());
    if (output_lock.is_err()) {
        return Err(InstallError::Build(BuildError::Layout(rstd::move(output_lock).unwrap_err())));
    }
    return Ok(rstd::move(output_lock).unwrap());
}

auto install_completed_project(InstallJob                                     request,
                               const lito::package::ResolvedPackageSelection& selection,
                               const TargetInfo&                              effective_target,
                               CompletedBuildProduct                          product,
                               const BuildOutputLock&                         output_lock,
                               const ResolvedProcessEnvironment&              environment)
    -> InstallResult<InstallSummary> {
    const auto profile = request.build.profile->as_str();
    auto       recipes =
        rstd_try(resolve_install_recipes(selection, effective_target, request.binaries, profile));
    auto requirements =
        rstd_try(resolve_install_requirements(selection, recipes, effective_target, request.build));
    rstd_try(resolve_install_artifact_link_variants(requirements, product.external_assets));
    rstd_try(prepare_completed_install_artifacts(
        product, recipes, requirements, output_lock, environment, request.build.observer));
    const auto format = lito::artifact::product_format(lito::artifact::ProductKind::SharedLibrary,
                                                       effective_target);
    auto       native_owners = resolve_native_install_owners(selection, format);
    rstd_try(complete_native_install_recipes(recipes, native_owners, requirements, product));
    auto plan = rstd_try(materialize_install_plan(rstd::move(recipes),
                                                  requirements,
                                                  product,
                                                  product.profile.as_str(),
                                                  product.target.as_str()));
    return publish_install(
        request, rstd::move(plan), InstallBuildOutcome::Reused(rstd::move(product)), environment);
}

auto install_resolved_project(InstallJob                        request,
                              ResolvedBuildProject              resolved,
                              const ResolvedProcessEnvironment& environment)
    -> InstallResult<InstallSummary> {
    const auto profile  = request.build.profile->as_str();
    auto       resolver = lito::tools::ToolResolver(
        environment, request.build.tools.clone(), request.build.tool_reporter);
    auto       jobs             = install_jobs(request.build);
    auto       effective_target = resolved.session.platform.effective_target.clone();
    auto       recipes          = rstd_try(resolve_install_recipes(
        resolved.session.project.selection, effective_target, request.binaries, profile));
    auto       requirements     = rstd_try(resolve_install_requirements(
        resolved.session.project.selection, recipes, effective_target, request.build));
    const auto format  = lito::artifact::product_format(lito::artifact::ProductKind::SharedLibrary,
                                                        effective_target);
    auto native_owners = resolve_native_install_owners(resolved.session.project.selection, format);
    for (const auto& target : requirements.targets) {
        request.build.exact_targets.push(target.clone());
        auto& effective = resolved.session.project.selection.effective_targets;
        if (! effective.iter().any([&](auto existing) {
                return *existing == target;
            }))
            effective.push(target.clone());
    }
    auto profile_name              = request.build.profile->clone();
    auto cmake_find_install_prefix = request.destination.is_Prefix()
                                         ? Some(request.destination.as_Prefix().prefix.path.clone())
                                         : Option<PathBuf> {};
    auto prepared                  = rstd_try(install_project_failure(
        prepare_resolved_build_project(rstd::move(resolved.session),
                                       resolved.configuration,
                                       profile_name,
                                       request.build.build_directory.as_path(),
                                       request.build.sources,
                                       request.build.cargo,
                                       request.build.pkg_config,
                                       request.build.cmake,
                                       rstd::move(resolved.toolchain),
                                       rstd::move(resolved.plugin_host),
                                       resolver,
                                       environment,
                                       jobs,
                                       request.build.observer,
                                       request.build.setup_reporter,
                                       cmake_find_install_prefix)));
    prepared.target_runtimes       = rstd::move(resolved.target_runtimes);
    prepared.target_stripper       = rstd::move(resolved.target_stripper);
    prepared.android_sdk           = rstd::move(resolved.android_sdk);
    rstd_try(resolve_install_artifact_link_variants(requirements, prepared.external_assets));
    for (const auto& variant : requirements.artifact_link_variants) {
        request.build.artifact_link_variants.push(variant.clone());
    }
    auto output_lock = prepared.layout.output_lock()->clone();
    auto publication =
        rstd_try(begin_build_product_publication(request.build.selection.root.as_path(),
                                                 request.build.build_directory.as_path(),
                                                 profile,
                                                 request.build.configuration.target));
    auto summary = rstd_try(build_prepared_project(request.build, resolver, rstd::move(prepared)));
    rstd_try(complete_build_product_publication(publication, summary.product));
    rstd_try(
        complete_native_install_recipes(recipes, native_owners, requirements, summary.product));
    auto plan = rstd_try(materialize_install_plan(rstd::move(recipes),
                                                  requirements,
                                                  summary.product,
                                                  summary.product.profile.as_str(),
                                                  summary.product.target.as_str()));
    return publish_install(
        request, rstd::move(plan), InstallBuildOutcome::Built(rstd::move(summary)), environment);
}

auto install(InstallRequest request) -> InstallResult<InstallSummary> {
    request.build.selection.root = request.source.project.root.clone();
    request.build.purpose        = lito::package::PackageSelectionPurpose::Install;
    if (request.build.profile.is_none()) {
        request.build.profile = Some(
            lito::package::default_build_profile(lito::package::PackageSelectionPurpose::Install));
    }
    if (! request.build.targets.is_empty()) {
        return Err(InstallError::Message(
            "install build targets must be selected through install binaries"_Str));
    }
    const auto profile = request.build.profile->as_str();

    auto job = InstallJob {
        request.build, rstd::move(request.destination), rstd::move(request.binaries), request.force
    };
    if (request.build_mode == InstallBuildMode::ReuseCompleted) {
        auto output_lock = rstd_try(lock_install_product(request.build));
        auto product =
            rstd_try(load_completed_build_product(request.build.selection.root.as_path(),
                                                  request.build.build_directory.as_path(),
                                                  profile));
        auto target = lito::system::parse_target_info(product.target.as_str());
        if (target.is_err()) {
            return Err(
                InstallError::Message(rstd::format("completed build target '{}' is invalid: {}",
                                                   product.target.as_str(),
                                                   rstd::move(target).unwrap_err())));
        }
        auto effective_target = rstd::move(target).unwrap();
        rstd_try(validate_completed_build_product(
            product, request.build, profile, effective_target.triple.as_str()));

        auto environment = ResolvedProcessEnvironment::resolve(request.build.environment);
        if (environment.is_err()) {
            return Err(InstallError::Message(
                rstd::format("cannot resolve install environment: {}", environment.unwrap_err())));
        }
        auto registry  = request.source.registry_graph.is_some()
                             ? request.source.registry_graph->provider()
                             : lito::registry::RegistryGraphProvider {};
        auto selection = rstd_try(install_project_failure(
            resolve_completed_build_selection(request.build,
                                              rstd::move(request.source.project.catalog),
                                              *environment,
                                              product,
                                              effective_target,
                                              registry)));
        return install_completed_project(rstd::move(job),
                                         selection,
                                         effective_target,
                                         rstd::move(product),
                                         output_lock,
                                         *environment);
    }

    auto environment = ResolvedProcessEnvironment::resolve(request.build.environment);
    if (environment.is_err()) {
        return Err(InstallError::Message(
            rstd::format("cannot resolve install environment: {}", environment.unwrap_err())));
    }
    auto resolver = lito::tools::ToolResolver(
        *environment, request.build.tools.clone(), request.build.tool_reporter);
    auto jobs     = install_jobs(request.build);
    auto registry = request.source.registry_graph.is_some()
                        ? request.source.registry_graph->provider()
                        : lito::registry::RegistryGraphProvider {};
    auto resolved = rstd_try(install_project_failure(resolve_build_project(
        request.build.selection,
        *request.build.profile,
        request.build.configuration,
        request.build.sources,
        request.build.lock,
        request.build.cmake_build_overrides,
        resolver,
        *environment,
        request.build.locked,
        lito::package::PackageSelectionPurpose::Install,
        jobs,
        request.build.observer,
        Some(rstd::move(request.source.project.catalog)),
        request.build.registries.is_some() ? rstd::addressof(*request.build.registries) : nullptr,
        registry)));
    return install_resolved_project(rstd::move(job), rstd::move(resolved), *environment);
}

} // namespace lito
