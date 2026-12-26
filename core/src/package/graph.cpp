module lito.core;

import rstd;
import lito.system;
import :manifest;
import :package.graph;
import :dependency;
import :source;

using namespace rstd::prelude;
using namespace lito::manifest;

namespace lito::package
{

template<typename T, typename Project>
auto project_entries(const Vec<T>& values, Project project) -> Vec<T> {
    auto result = Vec<T>::with_capacity(values.len());
    for (const auto& value : values) result.push(project(value));
    return result;
}

template<typename T>
auto clone_entries(const Vec<T>& values) -> Vec<T> {
    return project_entries(values, [](const T& value) {
        return value.clone();
    });
}

auto project_usage(const dependency::DeclaredUsageRequirements& usage)
    -> dependency::DeclaredUsageRequirements {
    return {
        .public_include_directories  = usage.public_include_directories.clone(),
        .private_include_directories = usage.private_include_directories.clone(),
        .public_definitions          = usage.public_definitions.clone(),
        .private_definitions         = usage.private_definitions.clone(),
        .options                     = usage.options.clone(),
        .linker_options              = usage.linker_options.clone(),
        .exceptions                  = usage.exceptions,
        .rtti                        = usage.rtti,
        .threads                     = usage.threads,
        .system_libraries            = usage.system_libraries.clone(),
        .frameworks                  = clone_entries(usage.frameworks),
        .private_include_directory_requirements =
            clone_entries(usage.private_include_directory_requirements),
        .public_include_directory_requirements =
            clone_entries(usage.public_include_directory_requirements),
    };
}

auto project_predicate(const system::TargetPredicate& predicate) -> system::TargetPredicate {
    return {
        .families                   = predicate.families.clone(),
        .operating_systems          = predicate.operating_systems.clone(),
        .excluded_families          = predicate.excluded_families.clone(),
        .excluded_operating_systems = predicate.excluded_operating_systems.clone(),
    };
}

auto project_target_source(const TargetSourceManifest& source) -> TargetSourceManifest {
    return {
        .module           = source.module.clone(),
        .entry            = source.entry.clone(),
        .module_root      = source.module_root.clone(),
        .discovery        = source.discovery,
        .declared_sources = source.declared_sources.clone(),
        .source_groups    = source.source_groups.clone(),
        .conditions =
            project_entries(source.conditions,
                            [](const auto& group) {
                                return ConditionalTargetSources { group.source.clone(),
                                                                  group.condition.clone(),
                                                                  group.source_groups.clone() };
                            }),
    };
}

auto project_host_targets(const Vec<PackageTargetManifest>& targets) -> Vec<PackageTargetManifest> {
    using Target = PackageTargetManifest;
    auto result  = Vec<Target>::make();
    for (const auto& target : targets) {
        if (target.is_Library()) {
            const auto& lib = target.as_Library();
            auto output     = lib.output.is_Static()
                                  ? LibraryOutput::Static(lib.output.as_Static().artifact.clone())
                                  : LibraryOutput::Shared(lib.output.as_Shared().artifact.clone());
            result.push(Target::Library(lib.name.clone(),
                                        rstd::move(output),
                                        project_target_source(lib.source),
                                        lib.llvm_dev,
                                        lib.linker_options.clone()));
        } else if (target.is_ProcMacro()) {
            const auto& provider = target.as_ProcMacro();
            result.push(Target::ProcMacro(provider.name.clone(),
                                          project_target_source(provider.source),
                                          provider.attributes.clone()));
        } else if (target.is_Plugin()) {
            const auto& plugin = target.as_Plugin();
            result.push(Target::Plugin(plugin.name.clone(),
                                       project_target_source(plugin.source),
                                       plugin.attribute_only,
                                       plugin.attributes.clone(),
                                       plugin.outputs.clone()));
        } else if (package_target_is_host_tool(target)) {
            const auto& tool      = target.as_Binary();
            auto        predicate = Option<system::TargetPredicate> {};
            if (tool.target.is_some()) predicate = Some(project_predicate(*tool.target));
            result.push(Target::Binary(
                tool.name.clone(),
                project_target_source(tool.source),
                tool.link_stdlib,
                tool.role,
                tool.required_features.clone(),
                project_entries(tool.resources,
                                [](const auto& resource) {
                                    return RuntimeResourceManifest { resource.name.clone(),
                                                                     resource.root,
                                                                     resource.path.clone() };
                                }),
                rstd::move(predicate)));
        }
    }
    return result;
}

auto project_tool_source(const BuildToolSource& source) -> BuildToolSource {
    if (source.is_Path()) return BuildToolSource::Path(source.as_Path().requested.clone());
    const auto& recipe = source.as_Archive().recipe;
    return BuildToolSource::Archive(ArchiveBuildTool {
        .version    = recipe.version.clone(),
        .executable = recipe.executable.clone(),
        .archives   = project_entries(recipe.archives,
                                      [](const auto& archive) {
                                        return BuildToolArchiveManifest { archive.host.clone(),
                                                                          archive.url.clone(),
                                                                          archive.sha256.clone() };
                                      }),
    });
}

auto project_host_manifest(const PackageManifest& manifest) -> PackageManifest {
    auto result = PackageManifest {
        .name                   = manifest.name.clone(),
        .version                = { manifest.version.source, manifest.version.value.clone() },
        .attribute_prefix_allow = manifest.attribute_prefix_allow.clone(),
        .standard               = manifest.standard.clone(),
        .root                   = manifest.root.clone(),
        .source_root            = manifest.source_root.clone(),
        .manifest_path          = manifest.manifest_path.clone(),
        .build_script           = manifest.build_script.clone(),
        .build_tools            = project_entries(manifest.build_tools,
                                                  [](const auto& tool) {
                                           auto result = BuildToolRequirement {
                                               .alias  = tool.alias.clone(),
                                               .source = project_tool_source(tool.source),
                                           };
                                           if (tool.condition.is_some())
                                               result.condition = Some(tool.condition->clone());
                                           return result;
                                       }),
        .npm_dependencies = clone_entries(manifest.npm_dependencies),
        .external_sources = project_entries(
            manifest.external_sources,
            [](const auto& declaration) {
                return PackageExternalSourceDeclaration { declaration.name.clone(),
                                                          declaration.source.clone(),
                                                          declaration.declaration_root.clone() };
            }),
        .source_options = clone_entries(manifest.source_options),
        .source_groups =
            project_entries(manifest.source_groups,
                            [](const auto& group) {
                                return SourceGroupManifest { group.name.clone(),
                                                             group.root,
                                                             group.external_source.clone(),
                                                             group.standard.clone(),
                                                             group.sources.clone() };
                            }),
        .targets    = project_host_targets(manifest.targets),
        .target     = project_predicate(manifest.target),
        .usage      = project_usage(manifest.usage),
        .conditions = project_entries(
            manifest.conditions,
            [](const auto& conditional) {
                return ConditionalConfiguration {
                    .source                       = conditional.source.clone(),
                    .condition                    = conditional.condition.clone(),
                    .usage                        = { project_usage(conditional.usage.values),
                                                      conditional.usage.declares_threads },
                    .compiler_extension_condition = conditional.compiler_extension_condition,
                    .exceptions_condition         = conditional.exceptions_condition,
                };
            }),
    };
    if (manifest.script.is_some())
        result.script = Some(ScriptPackageManifest { manifest.script->supports.clone() });
    return result;
}

auto project_activation(const DependencyActivation& activation) -> DependencyActivation {
    auto result = DependencyActivation {
        .target       = activation.target,
        .host         = activation.host,
        .target_links = activation.target_links,
        .host_links   = activation.host_links,
    };
    if (activation.condition.is_some()) result.condition = Some(activation.condition->clone());
    return result;
}

auto project_dependency(const ResolvedRequiredDependency& dependency)
    -> ResolvedRequiredDependency {
    using Edge = ResolvedRequiredDependency;
    auto copy  = [&]() -> Edge {
        if (dependency.is_Cpp()) {
            const auto& edge = dependency.as_Cpp().value;
            return Edge::Cpp(ResolvedCppDependency { edge.name.clone(),
                                                     edge.consumption,
                                                     edge.features.clone(),
                                                     edge.default_features,
                                                     clone_entries(edge.host_tools) });
        }
        if (dependency.is_Script()) {
            const auto& edge = dependency.as_Script().value;
            return Edge::Script(ResolvedScriptDependency { edge.name.clone(),
                                                           edge.require_name.clone(),
                                                           edge.source_identity.clone(),
                                                           edge.supports.clone() });
        }
        if (dependency.is_Plugin()) {
            const auto& edge = dependency.as_Plugin().value;
            return Edge::Plugin(ResolvedPluginDependency { edge.name.clone(),
                                                           edge.features.clone(),
                                                           edge.default_features,
                                                           edge.attribute_only,
                                                           edge.attributes.clone(),
                                                           edge.outputs.clone() });
        }
        const auto& edge = dependency.as_Pmacro().value;
        return Edge::Pmacro(ResolvedPmacroDependency { edge.name.clone(),
                                                       edge.features.clone(),
                                                       edge.default_features,
                                                       edge.attributes.clone() });
    }();
    copy.activation = project_activation(dependency.activation);
    return copy;
}

auto project_external(const dependency::ResolvedExternalSourceRecord& record)
    -> dependency::ResolvedExternalSourceRecord {
    using Source       = dependency::ResolvedExternalSource;
    const auto& source = record.source;
    auto        copy   = [&]() -> Source {
        if (source.is_Path()) return Source::Path(source.as_Path().path.clone());
        if (source.is_Package()) return Source::Package(source.as_Package().path.clone());
        if (source.is_Git()) {
            const auto& git = source.as_Git();
            return Source::Git(git.url.clone(), git.reference.clone(), git.commit.clone());
        }
        return Source::Archive(source.as_Archive().url.clone(), source.as_Archive().sha256.clone());
    }();
    return { record.name.clone(), record.architectures.clone(), rstd::move(copy) };
}

auto project_host_package(const ResolvedPackage& package) -> ResolvedPackage {
    const auto& manifest = package.manifest;
    auto        result   = ResolvedPackage {
        .source_identity      = package.source_identity.clone(),
        .source               = package.source.clone(),
        .source_manifest      = package.source_manifest.clone(),
        .manifest             = project_host_manifest(manifest),
        .dependencies         = project_entries(package.dependencies, project_dependency),
        .dev_dependencies     = project_entries(package.dev_dependencies, project_dependency),
        .runtime_dependencies = project_entries(
            package.runtime_dependencies,
            [](const auto& edge) {
                return ResolvedRuntimeDependency { edge.name.clone(),
                                                   edge.features.clone(),
                                                   edge.default_features,
                                                   project_activation(edge.activation) };
            }),
        .features =
            project_entries(package.features,
                            [](const auto& feature) {
                                return ResolvedFeature { feature.name.clone(),
                                                         feature.macro_name.clone(),
                                                         feature.enabled,
                                                         feature.activation_sources.clone() };
                            }),
        .externals = project_entries(package.externals, project_external),
        .npm       = clone_entries(package.npm),
        .host_inputs = {
            .external = Some(SelectedExternalDependencies {
                .pkg_config = clone_entries(package.host_inputs.external.is_some() ?
                    package.host_inputs.external->pkg_config : manifest.pkg_config_external_dependencies),
                .cmake = clone_entries(package.host_inputs.external.is_some() ?
                    package.host_inputs.external->cmake : manifest.cmake_external_dependencies),
                .cargo = clone_entries(package.host_inputs.external.is_some() ?
                    package.host_inputs.external->cargo : manifest.cargo_external_dependencies),
            }),
            .build_tools = package.host_inputs.build_tools.clone(),
        },
        .host_view                         = true,
    };
    if (package.embedded_source.is_some())
        result.embedded_source = Some(package.embedded_source->clone());
    return result;
}

auto ResolvedPackageGraph::project_host(const SelectedPackageGraph& active) const
    -> ResolvedPackageGraph {
    auto result = ResolvedPackageGraph {
        .name  = name.clone(),
        .roots = project_entries(roots,
                                 [](const auto& root) {
                                     return ResolvedProjectRoot { root.name.clone(),
                                                                  root.source_identity.clone(),
                                                                  root.role };
                                 }),
        .default_roots     = default_roots.clone(),
        .root_directory    = root_directory.clone(),
        .manifest_path     = manifest_path.clone(),
        .root_is_workspace = root_is_workspace,
        .profile           = profile.clone(),
        .sources           = clone_entries(sources),
        .builtin_packages  = builtin_packages.clone(),
        .packages          = Vec<ResolvedPackage>::with_capacity(packages.len()),
    };
    // Keep package and declaration indices stable for edges and external source records.
    auto selected = Vec<bool>::with_capacity(packages.len());
    for (usize index {}; index < packages.len(); ++index) selected.push(false);
    for (const auto& instance : active.instances)
        if (instance.host) selected[instance.package] = true;
    for (usize index {}; index < packages.len(); ++index) {
        const auto& package = packages[index];
        if (selected[index]) {
            result.packages.push(project_host_package(package));
        } else {
            result.packages.push(ResolvedPackage {
                .source_identity = package.source_identity.clone(),
                .source          = package.source.clone(),
                .source_manifest = package.source_manifest.clone(),
                .manifest        = { .name = package.manifest.name.clone(),
                                     .root = package.manifest.root.clone() },
            });
        }
    }
    return result;
}

} // namespace lito::package
