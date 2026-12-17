export module lito.driver:package.selection;

import rstd;
import lito.core;
import lito.tools;
import lito.system;
import :package.resolver;

using namespace rstd::prelude;
using PathBuf = rstd::path::PathBuf;
using namespace lito::system;
using namespace lito::tools;
using namespace rstd::literals;
using IndexMap  = rstd::collections::BTreeMap<String, usize>;
using StringSet = rstd::collections::BTreeMap<String, empty>;
using namespace lito;

export namespace lito::package
{

enum class PackageSelectionPurpose
{
    All,
    Sources,
    Production,
    Documentation,
    Install,
    Test,
    Benchmark,
    Example,
};

enum class PackageRootSelection
{
    Targets,
    Recipe,
    Metadata
};

auto default_build_profile(PackageSelectionPurpose purpose) -> lito::manifest::BuildProfileName {
    return { .value = String::make(purpose == PackageSelectionPurpose::Benchmark ||
                                           purpose == PackageSelectionPurpose::Install
                                       ? "release"_str
                                       : "debug"_str) };
}

struct PackageSelection {
    PathBuf              root;
    Vec<String>          packages;
    FeatureSelection     features;
    PackageRootSelection root_selection { PackageRootSelection::Targets };

    auto clone() const -> PackageSelection {
        return { root.clone(), packages.clone(), features.clone(), root_selection };
    }
};

struct ResolvedPackageSelection {
    ResolvedPackageGraph          graph;
    SelectedPackageGraph          active_graph;
    Vec<String>                   selected_root_names;
    Vec<String>                   install_package_names;
    Vec<String>                   selected_package_names;
    Vec<String>                   host_package_names;
    Vec<String>                   plugin_package_names;
    Vec<String>                   proc_macro_provider_names;
    Vec<String>                   artifact_processor_package_names;
    Vec<String>                   host_tool_package_names;
    Vec<PackageTargetId>          selected_targets;
    Vec<PackageTargetId>          documentation_targets;
    Vec<PackageTargetId>          effective_targets;
    Vec<PackageTargetId>          host_tool_targets;
    Vec<UnavailablePackageTarget> unavailable_targets;
    EffectiveLanguageStandards    standards;
};

} // namespace lito::package

export namespace rstd
{

template<>
struct Impl<fmt::Display, lito::package::PackageSelectionPurpose>
    : ImplBase<lito::package::PackageSelectionPurpose> {
    auto fmt(fmt::Formatter& formatter) const -> bool {
        auto name = "unknown"_str;
        switch (this->self()) {
        case lito::package::PackageSelectionPurpose::All: name = "all"_str; break;
        case lito::package::PackageSelectionPurpose::Sources: name = "sources"_str; break;
        case lito::package::PackageSelectionPurpose::Production: name = "production"_str; break;
        case lito::package::PackageSelectionPurpose::Documentation:
            name = "documentation"_str;
            break;
        case lito::package::PackageSelectionPurpose::Install: name = "install"_str; break;
        case lito::package::PackageSelectionPurpose::Test: name = "test"_str; break;
        case lito::package::PackageSelectionPurpose::Benchmark: name = "benchmark"_str; break;
        case lito::package::PackageSelectionPurpose::Example: name = "example"_str; break;
        }
        return formatter.write_str(name);
    }
};

} // namespace rstd

using namespace lito::package;

auto copy_strings(const Vec<String>& values) -> Vec<String> {
    auto result = values.iter()
                      .map([](auto value) {
                          return value->clone();
                      })
                      .collect<Vec<String>>();
    return result;
}

auto selected_by_purpose(ProjectRootRole         role,
                         PackageTargetKind       kind,
                         PackageSelectionPurpose purpose) -> bool {
    if (purpose == PackageSelectionPurpose::All) return true;
    if (role == ProjectRootRole::AssociatedTest) {
        return purpose == PackageSelectionPurpose::Test &&
               (kind == PackageTargetKind::Test || kind == PackageTargetKind::CompileTest);
    }
    if (purpose == PackageSelectionPurpose::Test) {
        return kind == PackageTargetKind::Test || kind == PackageTargetKind::CompileTest;
    }
    if (purpose == PackageSelectionPurpose::Benchmark) {
        return kind == PackageTargetKind::Benchmark;
    }
    if (purpose == PackageSelectionPurpose::Example) return kind == PackageTargetKind::Example;
    if (purpose == PackageSelectionPurpose::Documentation) {
        return kind == PackageTargetKind::Library || kind == PackageTargetKind::Plugin ||
               kind == PackageTargetKind::ProcMacro;
    }
    if (purpose == PackageSelectionPurpose::Install) {
        return kind == PackageTargetKind::Binary;
    }
    return kind == PackageTargetKind::Library || kind == PackageTargetKind::Binary ||
           kind == PackageTargetKind::Cdylib || kind == PackageTargetKind::Plugin ||
           kind == PackageTargetKind::ProcMacro;
}

auto append_selected_targets(Vec<PackageTargetId>&          output,
                             Vec<UnavailablePackageTarget>& unavailable,
                             const ResolvedPackage&         package,
                             ProjectRootRole                role,
                             PackageSelectionPurpose        purpose,
                             const TargetInfo*              platform,
                             PackageRootSelection mode = PackageRootSelection::Targets) -> bool {
    auto selected = false;
    for (const auto& target : package.manifest.targets) {
        if (lito::manifest::package_target_is_host_only(target)) continue;
        const auto kind                   = lito::manifest::package_target_kind(target);
        const auto native_install_library = purpose == PackageSelectionPurpose::Install &&
                                            role != ProjectRootRole::AssociatedTest &&
                                            platform != nullptr &&
                                            (platform->platform == TargetPlatform::Windows ||
                                             platform->platform == TargetPlatform::Macos) &&
                                            (lito::manifest::package_library_is_shared(target) ||
                                             lito::manifest::package_target_is_cdylib(target));
        if (! selected_by_purpose(role, kind, purpose) && ! native_install_library) continue;
        auto id = PackageTargetId {
            .package = package.manifest.name.clone(),
            .kind    = kind,
            .name    = String::make(lito::manifest::package_target_name(target)),
        };
        auto predicate = lito::manifest::package_target_predicate(target);
        if (platform != nullptr && predicate.is_some() && ! (*predicate)->matches(*platform)) {
            unavailable.push(UnavailablePackageTarget { .id = rstd::move(id) });
            continue;
        }
        output.push(rstd::move(id));
        selected = true;
    }
    if (! package.manifest.compile_tests.is_empty() &&
        selected_by_purpose(role, PackageTargetKind::CompileTest, purpose)) {
        output.push(PackageTargetId {
            .package = package.manifest.name.clone(),
            .kind    = PackageTargetKind::CompileTest,
            .name    = package.manifest.name.clone(),
        });
        selected = true;
    }
    if ((purpose == PackageSelectionPurpose::Install || mode == PackageRootSelection::Recipe) &&
        package.manifest.install_script.is_some()) {
        selected = true;
    }
    if (package.manifest.targets.is_empty() && package.manifest.compile_tests.is_empty() &&
        package.manifest.build_script.is_some() && role != ProjectRootRole::AssociatedTest &&
        (purpose == PackageSelectionPurpose::Production ||
         purpose == PackageSelectionPurpose::All || purpose == PackageSelectionPurpose::Example))
        selected = true;
    if (mode == PackageRootSelection::Metadata && purpose == PackageSelectionPurpose::Production &&
        role != ProjectRootRole::AssociatedTest && package.manifest.script.is_some())
        selected = true;
    return selected;
}

auto effective_compile_targets(const ResolvedPackageGraph& graph,
                               const Vec<String>&          selected_packages,
                               const Vec<PackageTargetId>& selected_targets)
    -> Vec<PackageTargetId> {
    auto result =
        Vec<PackageTargetId>::with_capacity(selected_targets.len() + selected_packages.len());
    const auto append = [&](PackageTargetId target) -> void {
        for (const auto& existing : result) {
            if (existing == target) return;
        }
        result.push(rstd::move(target));
    };
    for (const auto& target : selected_targets) append(target.clone());
    for (const auto& package : graph.packages) {
        auto selected = false;
        for (const auto& name : selected_packages) {
            if (name == package.manifest.name.as_str()) {
                selected = true;
                break;
            }
        }
        if (! selected) continue;
        for (const auto& target : package.manifest.targets) {
            if (! target.is_Library()) continue;
            append(PackageTargetId {
                .package = package.manifest.name.clone(),
                .kind    = PackageTargetKind::Library,
                .name    = String::make(lito::manifest::package_target_name(target)),
            });
            break;
        }
    }
    return result;
}

export namespace lito::package
{

auto select_resolved_packages(ResolvedPackageGraph               graph,
                              const PackageSelection&            selection,
                              PackageSelectionPurpose            purpose,
                              const TargetInfo*                  target,
                              Option<ref<str>>                   artifact_processor,
                              const PackageConditionEnvironment* conditions)
    -> PackageSelectionResult<ResolvedPackageSelection> {
    if (purpose == PackageSelectionPurpose::Sources) {
        return Ok(ResolvedPackageSelection { .graph = rstd::move(graph) });
    }
    auto root_roles = rstd::collections::BTreeMap<String, ProjectRootRole>::make();
    for (const auto& root : graph.roots) root_roles.insert(root.name.clone(), root.role);
    auto selected_roots      = Vec<String>::make();
    auto selected_targets    = Vec<PackageTargetId>::make();
    auto unavailable_targets = Vec<UnavailablePackageTarget>::make();
    if (selection.packages.is_empty()) {
        auto defaults = StringSet::make();
        if (purpose != PackageSelectionPurpose::All) {
            for (const auto& name : graph.default_roots) defaults.insert(name.clone(), empty {});
        }
        for (const auto& root : graph.roots) {
            const auto& name = root.name;
            if (! defaults.is_empty() && root.role != ProjectRootRole::AssociatedTest &&
                ! defaults.contains_key(name.as_str()))
                continue;
            auto                   supported        = true;
            const ResolvedPackage* selected_package = nullptr;
            if (target != nullptr) {
                for (const auto& package : graph.packages) {
                    if (package.manifest.name.as_str() == name.as_str()) {
                        supported        = package.manifest.target.matches(*target);
                        selected_package = rstd::addressof(package);
                        break;
                    }
                }
            } else {
                for (const auto& package : graph.packages) {
                    if (package.manifest.name.as_str() == name.as_str()) {
                        selected_package = rstd::addressof(package);
                        break;
                    }
                }
            }
            if (selected_package != nullptr && supported &&
                append_selected_targets(selected_targets,
                                        unavailable_targets,
                                        *selected_package,
                                        root.role,
                                        purpose,
                                        target,
                                        selection.root_selection)) {
                selected_roots.push(name.clone());
            }
        }
    } else {
        auto selected_names = StringSet::make();
        for (const auto& name : selection.packages) {
            if (! lito::manifest::valid_package_name(name.as_str())) {
                return Err(PackageSelectionError::Message(
                    rstd::format("package selection '{}' must contain only ASCII "
                                 "letters, digits, '-' or '_'",
                                 name.as_str())));
            }
            if (selected_names.contains_key(name.as_str())) {
                return Err(PackageSelectionError::Message(rstd::format(
                    "project package '{}' was selected more than once", name.as_str())));
            }
            auto role = root_roles.get(name.as_str());
            if (role.is_none()) {
                return Err(PackageSelectionError::Message(
                    rstd::format("project has no root package named '{}'", name.as_str())));
            }
            const ResolvedPackage* selected_package = nullptr;
            if (target != nullptr) {
                for (const auto& package : graph.packages) {
                    if (package.manifest.name.as_str() != name.as_str()) continue;
                    selected_package = rstd::addressof(package);
                    if (! package.manifest.target.matches(*target)) {
                        return Err(PackageSelectionError::Message(
                            rstd::format("package '{}' does not support target '{}'",
                                         name.as_str(),
                                         target->triple.as_str())));
                    }
                    break;
                }
            } else {
                for (const auto& package : graph.packages) {
                    if (package.manifest.name.as_str() == name.as_str()) {
                        selected_package = rstd::addressof(package);
                        break;
                    }
                }
            }
            const auto unavailable_start = unavailable_targets.len();
            if (selected_package == nullptr ||
                ! append_selected_targets(selected_targets,
                                          unavailable_targets,
                                          *selected_package,
                                          **role,
                                          purpose,
                                          target,
                                          selection.root_selection)) {
                if (unavailable_targets.len() != unavailable_start) {
                    return Err(PackageSelectionError::Message(
                        rstd::format("project package '{}' has no {} target for platform '{}'",
                                     name.as_str(),
                                     purpose,
                                     target->triple.as_str())));
                }
                return Err(PackageSelectionError::Message(
                    rstd::format("project package '{}' has no {} target", name.as_str(), purpose)));
            }
            selected_names.insert(name.clone(), empty {});
            selected_roots.push(name.clone());
        }
    }
    if (selected_roots.is_empty()) {
        if (! unavailable_targets.is_empty()) {
            return Err(PackageSelectionError::Message(rstd::format(
                "project has no {} target for platform '{}'", purpose, target->triple.as_str())));
        }
        return Err(PackageSelectionError::Message(
            rstd::format("project has no selected {} package", purpose)));
    }
    rstd::slice_::sort_unstable(selected_roots.as_mut_slice().as_mut_ref());

    auto empty_conditions = PackageConditionEnvironment {};
    if (conditions == nullptr && target != nullptr) {
        auto host = detect_host_info();
        if (host.is_err())
            return Err(PackageSelectionError::Message(
                rstd::format("cannot resolve condition host: {}", host.unwrap_err())));
        auto platform = BuildPlatform { .host             = host->clone(),
                                        .effective_target = target->clone(),
                                        .cross = host->architecture != target->architecture ||
                                                 host->os != target->platform_name() };
        empty_conditions.target = make_target_condition_environment(platform);
    }
    auto selected_packages =
        select_conditioned_packages(graph,
                                    selected_roots,
                                    selected_targets,
                                    target,
                                    artifact_processor,
                                    selection.features,
                                    conditions != nullptr ? *conditions : empty_conditions,
                                    purpose == PackageSelectionPurpose::Install);
    if (selected_packages.is_err())
        return Err(rstd::into<PackageSelectionError>(rstd::move(selected_packages).unwrap_err()));

    auto install_packages = Vec<String>::make();
    if (purpose == PackageSelectionPurpose::Install) {
        install_packages      = rstd::move(selected_packages->install);
        auto existing_targets = StringSet::make();
        for (const auto& selected_target : selected_targets) {
            existing_targets.insert(package_target_id_text(selected_target), empty {});
        }
        for (const auto& name : install_packages) {
            auto already_selected = false;
            for (const auto& selected : selected_roots) {
                if (selected == name.as_str()) {
                    already_selected = true;
                    break;
                }
            }
            if (already_selected) continue;
            const ResolvedPackage* selected_package = nullptr;
            for (const auto& package : graph.packages) {
                if (package.manifest.name == name.as_str()) {
                    selected_package = rstd::addressof(package);
                    break;
                }
            }
            auto appended = Vec<PackageTargetId>::make();
            if (selected_package == nullptr ||
                ! append_selected_targets(appended,
                                          unavailable_targets,
                                          *selected_package,
                                          ProjectRootRole::PrimaryPackage,
                                          purpose,
                                          target)) {
                return Err(PackageSelectionError::Message(
                    rstd::format("runtime package '{}' has no install target", name.as_str())));
            }
            for (auto& selected_target : appended) {
                auto key = package_target_id_text(selected_target);
                if (existing_targets.contains_key(key.as_str())) continue;
                existing_targets.insert(rstd::move(key), empty {});
                selected_targets.push(rstd::move(selected_target));
            }
        }
    }

    // Dependency feature requests are unified only after selecting the candidate roots.
    const auto unavailable_start = unavailable_targets.len();
    for (const auto& package : graph.packages) {
        for (const auto& candidate : package.manifest.targets) {
            if (! candidate.is_Binary() || lito::manifest::package_target_is_host_only(candidate))
                continue;
            auto missing = missing_target_feature(candidate, package.features);
            if (missing.is_none()) continue;
            selected_targets.retain([&](const PackageTargetId& id) {
                if (id.kind != PackageTargetKind::Binary ||
                    id.package != package.manifest.name.as_str() ||
                    id.name != candidate.as_Binary().name.as_str())
                    return true;
                unavailable_targets.push(UnavailablePackageTarget {
                    .id = id.clone(), .missing_feature = Some(String::make(*missing)) });
                return false;
            });
        }
    }
    if (selected_targets.is_empty() && unavailable_targets.len() != unavailable_start &&
        purpose != PackageSelectionPurpose::Install &&
        selection.root_selection != PackageRootSelection::Recipe) {
        return Err(
            PackageSelectionError::Message(unavailable_targets[unavailable_start].message()));
    }
    auto standards = resolve_effective_language_standards(graph, selected_packages->target);
    if (standards.is_err()) {
        return Err(rstd::into<PackageSelectionError>(rstd::move(standards).unwrap_err()));
    }
    auto target_selected_targets = Vec<PackageTargetId>::make();
    auto documentation_targets   = Vec<PackageTargetId>::make();
    for (const auto& selected_target : selected_targets) {
        if (purpose == PackageSelectionPurpose::Documentation)
            documentation_targets.push(selected_target.clone());
        if (selected_target.kind != PackageTargetKind::Plugin &&
            selected_target.kind != PackageTargetKind::ProcMacro)
            target_selected_targets.push(selected_target.clone());
    }
    auto effective_targets =
        effective_compile_targets(graph, selected_packages->target, target_selected_targets);
    return Ok(ResolvedPackageSelection {
        .graph                            = rstd::move(graph),
        .active_graph                     = rstd::move(selected_packages->graph),
        .selected_root_names              = rstd::move(selected_roots),
        .install_package_names            = rstd::move(install_packages),
        .selected_package_names           = rstd::move(selected_packages->target),
        .host_package_names               = rstd::move(selected_packages->host),
        .plugin_package_names             = rstd::move(selected_packages->plugins),
        .proc_macro_provider_names        = rstd::move(selected_packages->providers),
        .artifact_processor_package_names = rstd::move(selected_packages->processors),
        .host_tool_package_names          = rstd::move(selected_packages->tools),
        .selected_targets                 = rstd::move(target_selected_targets),
        .documentation_targets            = rstd::move(documentation_targets),
        .effective_targets                = rstd::move(effective_targets),
        .unavailable_targets              = rstd::move(unavailable_targets),
        .standards                        = rstd::move(standards).unwrap(),
    });
}

auto resolve_package_selection_with_environment_impl(
    const PackageSelection&                   selection,
    PackageSelectionPurpose                   purpose,
    lito::source::SourceResolutionOptions     options,
    const TargetInfo*                         target,
    lito::tools::ToolResolver*                tool_resolver,
    const ResolvedProcessEnvironment&         environment,
    usize                                     jobs               = usize(1),
    lito::source::SourceEventSink             observer           = {},
    Option<lito::workspace::WorkspaceCatalog> catalog            = None(),
    lito::registry::RegistryGraphProvider     registry           = {},
    Option<ref<str>>                          artifact_processor = None(),
    const PackageConditionEnvironment*        conditions         = nullptr)
    -> PackageSelectionResult<ResolvedPackageSelection> {
    auto resolved = resolve_package_graph_with_environment_impl(selection.root.as_path(),
                                                                rstd::move(options),
                                                                tool_resolver,
                                                                environment,
                                                                jobs,
                                                                observer,
                                                                rstd::move(catalog),
                                                                registry);
    if (resolved.is_err()) {
        return Err(rstd::into<PackageSelectionError>(rstd::move(resolved).unwrap_err()));
    }
    return select_resolved_packages(
        rstd::move(resolved).unwrap(), selection, purpose, target, artifact_processor, conditions);
}

auto project_host_selection(const ResolvedPackageSelection& project, const TargetInfo& host_target)
    -> PackageSelectionResult<ResolvedPackageSelection> {
    if (project.host_package_names.is_empty()) {
        return Err(PackageSelectionError::Message("plugin host selection has no packages"_Str));
    }
    auto host = StringSet::make();
    for (const auto& name : project.host_package_names) host.insert(name.clone(), empty {});
    auto providers = StringSet::make();
    for (const auto& name : project.proc_macro_provider_names) {
        providers.insert(name.clone(), empty {});
    }
    auto plugins = StringSet::make();
    for (const auto& name : project.plugin_package_names) {
        plugins.insert(name.clone(), empty {});
    }
    auto processors = StringSet::make();
    for (const auto& name : project.artifact_processor_package_names) {
        processors.insert(name.clone(), empty {});
    }
    auto tools = StringSet::make();
    for (const auto& name : project.host_tool_package_names) {
        tools.insert(name.clone(), empty {});
    }
    auto selected_targets  = Vec<PackageTargetId>::make();
    auto effective_targets = Vec<PackageTargetId>::make();
    auto selection =
        ResolvedPackageSelection { .graph = project.graph.project_host(project.active_graph) };
    for (const auto& package : selection.graph.packages) {
        if (! host.contains_key(package.manifest.name.as_str())) continue;
        for (const auto& target : package.manifest.targets) {
            const auto kind         = lito::manifest::package_target_kind(target);
            const auto is_provider  = providers.contains_key(package.manifest.name.as_str()) &&
                                      kind == PackageTargetKind::ProcMacro;
            const auto is_plugin    = plugins.contains_key(package.manifest.name.as_str()) &&
                                      kind == PackageTargetKind::Plugin;
            const auto is_library   = kind == PackageTargetKind::Library;
            const auto is_processor = processors.contains_key(package.manifest.name.as_str()) &&
                                      kind == PackageTargetKind::Binary &&
                                      lito::manifest::package_target_is_host_tool(target);
            const auto is_tool      = tools.contains_key(package.manifest.name.as_str()) &&
                                      kind == PackageTargetKind::Binary &&
                                      lito::manifest::package_target_is_host_tool(target);
            if (! is_provider && ! is_plugin && ! is_processor && ! is_tool && ! is_library)
                continue;
            auto id = PackageTargetId {
                .package = package.manifest.name.clone(),
                .kind    = kind,
                .name    = String::make(lito::manifest::package_target_name(target)),
            };
            auto predicate = lito::manifest::package_target_predicate(target);
            if (predicate.is_some() && ! (*predicate)->matches(host_target)) {
                selection.unavailable_targets.push(
                    UnavailablePackageTarget { .id = rstd::move(id) });
                continue;
            }
            auto missing = missing_target_feature(target, package.features);
            if (missing.is_some()) {
                selection.unavailable_targets.push(UnavailablePackageTarget {
                    .id = rstd::move(id), .missing_feature = Some(String::make(*missing)) });
                continue;
            }
            if (is_provider || is_plugin || is_processor || is_tool)
                selected_targets.push(id.clone());
            effective_targets.push(rstd::move(id));
        }
    }
    const auto has_selected = [&selected_targets](ref<str> name, PackageTargetKind kind) noexcept {
        return selected_targets.iter().any([&](auto target) {
            return target->package == name && target->kind == kind;
        });
    };
    for (const auto& name : project.plugin_package_names) {
        if (! has_selected(name.as_str(), PackageTargetKind::Plugin)) {
            return Err(PackageSelectionError::Message(rstd::format(
                "host selection is missing plugin target for package '{}'", name.as_str())));
        }
    }
    for (const auto& name : project.proc_macro_provider_names) {
        if (! has_selected(name.as_str(), PackageTargetKind::ProcMacro)) {
            return Err(PackageSelectionError::Message(rstd::format(
                "host selection is missing pmacro target for package '{}'", name.as_str())));
        }
    }
    for (const auto& name : project.artifact_processor_package_names) {
        if (! has_selected(name.as_str(), PackageTargetKind::Binary)) {
            return Err(PackageSelectionError::Message(
                rstd::format("package '{}' has no artifact processor target for host platform '{}'",
                             name.as_str(),
                             host_target.triple.as_str())));
        }
    }
    for (const auto& name : project.host_tool_package_names) {
        if (! host.contains_key(name.as_str())) continue;
        if (! has_selected(name.as_str(), PackageTargetKind::Binary)) {
            for (const auto& unavailable : selection.unavailable_targets) {
                if (unavailable.id.package == name.as_str() &&
                    unavailable.missing_feature.is_some()) {
                    return Err(PackageSelectionError::Message(
                        unavailable.message(host_target.triple.as_str())));
                }
            }
            return Err(PackageSelectionError::Message(
                rstd::format("package '{}' has no host-tool target for host platform '{}'",
                             name.as_str(),
                             host_target.triple.as_str())));
        }
    }
    auto standards =
        resolve_effective_language_standards(selection.graph, project.host_package_names);
    if (standards.is_err()) {
        return Err(rstd::into<PackageSelectionError>(rstd::move(standards).unwrap_err()));
    }
    selection.selected_root_names = project.plugin_package_names.clone();
    for (const auto& name : project.proc_macro_provider_names) {
        if (! plugins.contains_key(name.as_str())) selection.selected_root_names.push(name.clone());
    }
    for (const auto& name : project.artifact_processor_package_names) {
        if (! plugins.contains_key(name.as_str()) && ! providers.contains_key(name.as_str()))
            selection.selected_root_names.push(name.clone());
    }
    for (const auto& name : project.host_tool_package_names) {
        if (! host.contains_key(name.as_str())) continue;
        if (! plugins.contains_key(name.as_str()) && ! providers.contains_key(name.as_str()) &&
            ! processors.contains_key(name.as_str()))
            selection.selected_root_names.push(name.clone());
    }
    auto host_graph = SelectedPackageGraph {};
    for (const auto& instance : project.active_graph.instances)
        if (instance.host) host_graph.instances.emplace_back(instance);
    for (const auto& edge : project.active_graph.dependencies)
        if (edge.consumer.host && edge.provider.host) host_graph.dependencies.emplace_back(edge);
    for (const auto& name : selection.selected_root_names) {
        for (const auto& instance : host_graph.instances) {
            if (selection.graph.packages[instance.package].manifest.name != name.as_str()) continue;
            auto role = ProjectRootRole::PrimaryPackage;
            for (const auto& root : selection.graph.roots)
                if (root.name == name.as_str()) role = root.role;
            host_graph.roots.push(SelectedPackageRoot { instance, role });
        }
    }
    for (const auto& target : project.documentation_targets)
        for (const auto& selected : selected_targets)
            if (target == selected) selection.documentation_targets.push(target.clone());
    selection.active_graph           = rstd::move(host_graph);
    selection.selected_package_names = project.host_package_names.clone();
    selection.selected_targets       = rstd::move(selected_targets);
    selection.effective_targets      = rstd::move(effective_targets);
    selection.standards              = rstd::move(standards).unwrap();
    return Ok(rstd::move(selection));
}

auto resolve_plugin_host_selection(ResolvedPackageSelection selection,
                                   const TargetInfo&        host_target)
    -> PackageSelectionResult<ResolvedPackageSelection> {
    return project_host_selection(selection, host_target);
}

struct HostBuildPlacement {
    PackageTargetId target;
    bool            shared {};
    String          reason;
};

auto merge_host_build_selection(ResolvedPackageSelection& project,
                                ResolvedPackageSelection& host,
                                Option<ref<str>>          environment_difference,
                                Option<ref<str>>          extension_difference)
    -> PackageSelectionResult<Vec<HostBuildPlacement>> {
    if (! host.unavailable_targets.is_empty()) {
        const auto filter_tools = [&](ResolvedPackageGraph& graph) {
            const auto filter_dependencies = [&](Vec<ResolvedRequiredDependency>& dependencies) {
                for (auto& dependency : dependencies) {
                    if (! dependency.is_Cpp()) continue;
                    auto& tools = dependency.as_Cpp().value.host_tools;
                    tools.retain([&](const PackageTargetId& tool) {
                        for (const auto& unavailable : host.unavailable_targets)
                            if (unavailable.id == tool) return false;
                        return true;
                    });
                }
            };
            for (auto& package : graph.packages) {
                filter_dependencies(package.dependencies);
                filter_dependencies(package.dev_dependencies);
            }
        };
        filter_tools(project.graph);
        filter_tools(host.graph);
    }
    auto       placements = Vec<HostBuildPlacement>::make();
    const auto index_of   = [](const ResolvedPackageGraph& graph, ref<str> name) -> Option<usize> {
        for (usize index {}; index < graph.packages.len(); ++index)
            if (graph.packages[index].manifest.name == name) return Some(index);
        return None();
    };
    const auto selected = [](const Vec<String>& names, ref<str> name) {
        return names.iter().any([&](auto value) {
            return value->as_str() == name;
        });
    };
    const auto closure = [&](ref<str> root, bool libraries_only) {
        auto indices    = Vec<usize>::make();
        auto root_index = index_of(host.graph, root);
        if (root_index.is_none()) return indices;
        indices.emplace_back(*root_index);
        for (usize cursor {}; cursor < indices.len(); ++cursor) {
            for (const auto& edge : host.active_graph.dependencies) {
                if (edge.consumer.package != indices[cursor]) continue;
                if (libraries_only && ! edge.uses_library) continue;
                auto repeated = false;
                for (auto existing : indices)
                    if (existing == edge.provider.package) repeated = true;
                if (! repeated) indices.emplace_back(edge.provider.package);
            }
        }
        return indices;
    };
    const auto package_difference = [&](usize host_index) -> Option<String> {
        const auto& candidate     = host.graph.packages[host_index];
        auto        project_index = index_of(project.graph, candidate.manifest.name.as_str());
        if (project_index.is_none()) return Some("package is absent from project resolution"_Str);
        const auto& existing = project.graph.packages[*project_index];
        if (candidate.source_identity != existing.source_identity ||
            candidate.manifest.root.as_path() != existing.manifest.root.as_path())
            return Some("package source differs"_Str);
        if (candidate.features.len() != existing.features.len())
            return Some("package features differ"_Str);
        for (const auto& feature : candidate.features) {
            auto found = false;
            for (const auto& other : existing.features)
                if (other.name == feature.name && other.enabled == feature.enabled &&
                    other.macro_name == feature.macro_name)
                    found = true;
            if (! found) return Some("package features differ"_Str);
        }
        if (! selected(project.selected_package_names, candidate.manifest.name.as_str()))
            return None();
        const auto same_declarations = [](const auto& left, const auto& right) {
            if (left.len() != right.len()) return false;
            for (usize index {}; index < left.len(); ++index)
                if (left[index].alias != right[index].alias) return false;
            return true;
        };
        if (! same_declarations(existing.effective_pkg_config_dependencies(),
                                candidate.effective_pkg_config_dependencies()) ||
            ! same_declarations(existing.effective_cmake_dependencies(),
                                candidate.effective_cmake_dependencies()) ||
            ! same_declarations(existing.effective_cargo_dependencies(),
                                candidate.effective_cargo_dependencies()))
            return Some("active external dependencies differ"_Str);
        if (existing.manifest.build_tools.len() != candidate.manifest.build_tools.len())
            return Some("build tools differ"_Str);
        for (usize index {}; index < candidate.manifest.build_tools.len(); ++index)
            if (candidate.build_tool_is_active(index) != existing.build_tool_is_active(index))
                return Some("active build tools differ"_Str);
        const bool directions[] = { false, true };
        for (bool reverse : directions) {
            const auto& from       = reverse ? project : host;
            const auto& to         = reverse ? host : project;
            auto        from_index = reverse ? *project_index : host_index;
            auto        to_index   = reverse ? host_index : *project_index;
            for (const auto& edge : from.active_graph.dependencies) {
                if (edge.consumer.package != from_index ||
                    edge.consumer.host != (reverse ? existing.host_view : true))
                    continue;
                auto found = false;
                for (const auto& other : to.active_graph.dependencies) {
                    if (other.consumer.package != to_index ||
                        other.consumer.host != (reverse ? true : existing.host_view))
                        continue;
                    if (edge.kind == other.kind && edge.type == other.type &&
                        edge.declaration == other.declaration &&
                        edge.uses_library == other.uses_library &&
                        from.graph.packages[edge.provider.package].manifest.name ==
                            to.graph.packages[other.provider.package].manifest.name &&
                        from.graph.packages[edge.provider.package].source_identity ==
                            to.graph.packages[other.provider.package].source_identity)
                        found = true;
                }
                if (! found) return Some("active package dependencies differ"_Str);
            }
        }
        return None();
    };
    auto closures         = Vec<Vec<usize>>::make();
    auto library_closures = Vec<Vec<usize>>::make();
    for (const auto& root : host.selected_targets) {
        auto dependencies = closure(root.package.as_str(), false);
        auto libraries    = extension_difference.is_some() ? closure(root.package.as_str(), true)
                                                           : Vec<usize>::make();
        auto reason       = environment_difference.is_some() ? String::make(*environment_difference)
                                                             : String::make();
        for (auto index : dependencies) {
            if (! reason.is_empty()) break;
            auto difference = package_difference(index);
            if (difference.is_some())
                reason =
                    rstd::format("{}: {}", host.graph.packages[index].manifest.name, *difference);
        }
        if (reason.is_empty() && extension_difference.is_some() &&
            (root.kind == PackageTargetKind::Plugin || root.kind == PackageTargetKind::ProcMacro)) {
            for (auto index : libraries) {
                const auto& package = host.graph.packages[index];
                if (selected(project.selected_package_names, package.manifest.name.as_str()))
                    reason = rstd::format("{}: {}", package.manifest.name, *extension_difference);
            }
        }
        placements.push(HostBuildPlacement { root.clone(), reason.is_empty(), rstd::move(reason) });
        closures.push(rstd::move(dependencies));
        library_closures.push(rstd::move(libraries));
    }
    if (extension_difference.is_some()) {
        for (usize extension {}; extension < placements.len(); ++extension) {
            auto& placement = placements[extension];
            if (! placement.shared || (placement.target.kind != PackageTargetKind::Plugin &&
                                       placement.target.kind != PackageTargetKind::ProcMacro))
                continue;
            for (usize ordinary {}; ordinary < placements.len(); ++ordinary) {
                if (! placements[ordinary].shared ||
                    placements[ordinary].target.kind != PackageTargetKind::Binary)
                    continue;
                for (auto library : library_closures[extension]) {
                    if (! lito::manifest::package_has_library_target(
                            host.graph.packages[library].manifest))
                        continue;
                    for (auto other : library_closures[ordinary]) {
                        if (library != other) continue;
                        placement.shared = false;
                        placement.reason = rstd::format("{}: {}",
                                                        host.graph.packages[library].manifest.name,
                                                        *extension_difference);
                    }
                }
            }
        }
    }
    auto isolated_macro = false;
    for (const auto& placement : placements)
        if (placement.target.kind == PackageTargetKind::ProcMacro && ! placement.shared)
            isolated_macro = true;
    if (isolated_macro)
        for (auto& placement : placements)
            if (placement.target.kind == PackageTargetKind::ProcMacro && placement.shared) {
                placement.shared = false;
                placement.reason = "proc-macro aggregate requires one host environment"_Str;
            }
    // A tool product cannot be supplied by both environments.
    auto changed = true;
    while (changed) {
        changed = false;
        for (usize consumer {}; consumer < placements.len(); ++consumer) {
            for (usize provider {}; provider < placements.len(); ++provider) {
                if (consumer == provider ||
                    placements[consumer].shared == placements[provider].shared)
                    continue;
                bool        depends = false;
                const auto& product = placements[provider].target;
                for (auto index : closures[consumer]) {
                    const auto& package  = host.graph.packages[index];
                    const auto  consumes = [&](const auto& dependencies) {
                        for (const auto& dependency : dependencies) {
                            if (dependency.is_Cpp()) {
                                for (const auto& tool : dependency.as_Cpp().value.host_tools)
                                    if (tool == product) return true;
                            } else if (dependency.is_Plugin() &&
                                       product.kind == PackageTargetKind::Plugin &&
                                       dependency.as_Plugin().value.name == product.package) {
                                return true;
                            } else if (dependency.is_Pmacro() &&
                                       product.kind == PackageTargetKind::ProcMacro &&
                                       dependency.as_Pmacro().value.name == product.package) {
                                return true;
                            }
                        }
                        return false;
                    };
                    if (consumes(package.active_dependencies()) ||
                        consumes(package.active_dev_dependencies()))
                        depends = true;
                }
                if (! depends) continue;
                auto& shared =
                    placements[consumer].shared ? placements[consumer] : placements[provider];
                shared.shared = false;
                shared.reason = "host product dependency requires the isolated environment"_Str;
                changed       = true;
            }
        }
    }
    auto shared_packages   = StringSet::make();
    auto isolated_packages = StringSet::make();
    auto isolated_targets  = Vec<PackageTargetId>::make();
    for (usize index {}; index < placements.len(); ++index) {
        auto& names = placements[index].shared ? shared_packages : isolated_packages;
        for (auto package : closures[index])
            names.insert(host.graph.packages[package].manifest.name.clone(), empty {});
        const auto& placement = placements[index];
        if (placement.target.kind == PackageTargetKind::Binary) {
            auto& owner = placement.shared ? project : host;
            owner.host_tool_targets.push(placement.target.clone());
        }
        if (! placement.shared) isolated_targets.push(placement.target.clone());
    }
    for (const auto& name : host.selected_package_names) {
        if (! shared_packages.contains_key(name.as_str())) continue;
        auto index = index_of(project.graph, name.as_str());
        if (index.is_none())
            return Err(PackageSelectionError::Message("shared host package is absent"_Str));
        if (! selected(project.selected_package_names, name.as_str())) {
            project.graph.packages[*index].host_view = true;
            project.selected_package_names.push(name.clone());
        }
    }
    for (const auto& target : host.effective_targets) {
        if (! shared_packages.contains_key(target.package.as_str())) continue;
        if (target.kind != PackageTargetKind::Library) {
            auto shared = false;
            for (const auto& placement : placements)
                if (placement.target == target && placement.shared) shared = true;
            if (! shared) continue;
        }
        auto repeated = false;
        for (const auto& existing : project.effective_targets)
            if (existing == target) repeated = true;
        if (! repeated) project.effective_targets.push(target.clone());
        auto documented = false;
        for (const auto& requested : project.documentation_targets)
            if (requested == target) documented = true;
        if (documented) {
            auto present = false;
            for (const auto& selected : project.selected_targets)
                if (selected == target) present = true;
            if (! present) project.selected_targets.push(target.clone());
        }
    }
    auto remaining_packages  = Vec<String>::make();
    auto remaining_effective = Vec<PackageTargetId>::make();
    for (const auto& name : host.selected_package_names)
        if (isolated_packages.contains_key(name.as_str())) remaining_packages.push(name.clone());
    for (const auto& target : host.effective_targets) {
        if (! isolated_packages.contains_key(target.package.as_str())) continue;
        auto isolated = target.kind == PackageTargetKind::Library;
        for (const auto& placement : placements)
            if (placement.target == target && ! placement.shared) isolated = true;
        if (isolated) remaining_effective.push(target.clone());
    }
    host.selected_root_names.clear();
    for (const auto& target : isolated_targets)
        if (! selected(host.selected_root_names, target.package.as_str()))
            host.selected_root_names.push(target.package.clone());
    host.selected_targets       = rstd::move(isolated_targets);
    host.effective_targets      = rstd::move(remaining_effective);
    host.selected_package_names = rstd::move(remaining_packages);
    return Ok(rstd::move(placements));
}

auto resolve_package_selection_with_environment(
    const PackageSelection&                   selection,
    PackageSelectionPurpose                   purpose,
    lito::source::SourceResolutionOptions     options,
    const TargetInfo*                         target,
    lito::tools::ToolResolver&                tool_resolver,
    const ResolvedProcessEnvironment&         environment,
    usize                                     jobs               = usize(1),
    lito::source::SourceEventSink             observer           = {},
    Option<lito::workspace::WorkspaceCatalog> catalog            = None(),
    lito::registry::RegistryGraphProvider     registry           = {},
    Option<ref<str>>                          artifact_processor = None(),
    const PackageConditionEnvironment*        conditions         = nullptr)
    -> PackageSelectionResult<ResolvedPackageSelection> {
    return resolve_package_selection_with_environment_impl(selection,
                                                           purpose,
                                                           rstd::move(options),
                                                           target,
                                                           rstd::addressof(tool_resolver),
                                                           environment,
                                                           jobs,
                                                           observer,
                                                           rstd::move(catalog),
                                                           registry,
                                                           artifact_processor,
                                                           conditions);
}

auto resolve_existing_package_selection_with_environment(
    const PackageSelection&                   selection,
    PackageSelectionPurpose                   purpose,
    lito::source::SourceResolutionOptions     options,
    const TargetInfo&                         target,
    const ResolvedProcessEnvironment&         environment,
    usize                                     jobs               = usize(1),
    lito::source::SourceEventSink             observer           = {},
    Option<lito::workspace::WorkspaceCatalog> catalog            = None(),
    lito::registry::RegistryGraphProvider     registry           = {},
    Option<ref<str>>                          artifact_processor = None(),
    const PackageConditionEnvironment*        conditions         = nullptr)
    -> PackageSelectionResult<ResolvedPackageSelection> {
    return resolve_package_selection_with_environment_impl(selection,
                                                           purpose,
                                                           rstd::move(options),
                                                           rstd::addressof(target),
                                                           nullptr,
                                                           environment,
                                                           jobs,
                                                           observer,
                                                           rstd::move(catalog),
                                                           registry,
                                                           artifact_processor,
                                                           conditions);
}

auto resolve_package_selection(const PackageSelection& selection,
                               PackageSelectionPurpose purpose = PackageSelectionPurpose::All,
                               lito::source::SourceResolutionOptions options = {},
                               const TargetInfo*                     target  = nullptr)
    -> PackageSelectionResult<ResolvedPackageSelection> {
    auto environment = ResolvedProcessEnvironment::resolve(ProcessEnvironmentSpec {});
    if (environment.is_err()) {
        return Err(rstd::into<PackageSelectionError>(rstd::move(environment).unwrap_err()));
    }
    auto resolver = lito::tools::ToolResolver(*environment);
    return resolve_package_selection_with_environment(
        selection, purpose, rstd::move(options), target, resolver, *environment);
}

} // namespace lito::package
