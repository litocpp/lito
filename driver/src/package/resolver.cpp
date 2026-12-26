module;
#include <rstd/macro.hpp>

module lito.driver;

import :package.resolver;

import rstd;
import lito.core;
import lito.tools;
import lito.system;
import :source.manager;
import :registry.graph;

using namespace rstd::prelude;
using PathBuf = rstd::path::PathBuf;
using namespace lito::system;
using namespace lito::tools;
using namespace rstd::literals;
using StringSet = rstd::collections::BTreeMap<String, empty>;
using namespace lito;

using namespace lito::package;

struct PackageCoordinate {
    Option<String> version;
    String         source_identity;
    PathBuf        manifest;
};

using CoordinateMap = rstd::collections::BTreeMap<String, PackageCoordinate>;

struct SelectedSourcePackage {
    String                              source_identity;
    lito::source::ResolvedPackageSource source;
    PathBuf                             manifest;
    lito::manifest::PackageManifest     package;
};

struct AcquiredProjectSources {
    usize         primary;
    Option<usize> tests;
};

struct AcquiredDependencySource {
    Option<usize> source;
};

struct PreparedRegistrySource {
    usize                             source {};
    lito::registry::RegistryPackageId package;
    lito::registry::SemanticVersion   version;
};

using PreparedRegistryMap = rstd::collections::BTreeMap<String, PreparedRegistrySource>;

struct PreparedRegistryPatch {
    lito::registry::RegistryId registry;
    String                     package;
    PathBuf                    path;
};

auto same_source_root(ref<rstd::path::Path> left, ref<rstd::path::Path> right) noexcept -> bool {
    return left.starts_with(right) && right.starts_with(left);
}

auto load_package_catalog(ref<rstd::path::Path> root)
    -> PackageResult<lito::workspace::WorkspaceCatalog> {
    auto document = lito::manifest::load_manifest_document(root);
    if (document.is_err()) {
        return Err(rstd::into<PackageError>(rstd::move(document).unwrap_err()));
    }
    auto loaded = rstd::move(document).unwrap();
    if (loaded.kind == lito::manifest::ManifestKind::Workspace && loaded.workspace.is_some()) {
        auto catalog =
            lito::workspace::load_workspace_catalog(rstd::move(loaded.workspace).unwrap());
        if (catalog.is_err()) {
            return Err(rstd::into<PackageError>(rstd::move(catalog).unwrap_err()));
        }
        return Ok(rstd::move(catalog).unwrap());
    }
    if (loaded.kind != lito::manifest::ManifestKind::Package || loaded.package.is_none()) {
        return Err(PackageError::Message("source manifest has no package or workspace"_Str));
    }
    auto package    = rstd::move(loaded.package).unwrap();
    auto containing = lito::workspace::try_containing_workspace(package);
    if (containing.is_err()) {
        return Err(rstd::into<PackageError>(rstd::move(containing).unwrap_err()));
    }
    if (containing->is_some()) {
        auto catalog = lito::workspace::load_workspace_catalog(
            rstd::move(containing).unwrap().unwrap(), Some(rstd::move(package)));
        if (catalog.is_err()) {
            return Err(rstd::into<PackageError>(rstd::move(catalog).unwrap_err()));
        }
        return Ok(rstd::move(catalog).unwrap());
    }
    auto catalog = lito::workspace::WorkspaceCatalog::single(rstd::move(package));
    if (catalog.is_err()) {
        return Err(rstd::into<PackageError>(rstd::move(catalog).unwrap_err()));
    }
    return Ok(rstd::move(catalog).unwrap());
}

auto package_coordinate(const SelectedSourcePackage& selected) -> PackageResult<PackageCoordinate> {
    if (selected.package.version.source == lito::manifest::PackageVersionSource::Workspace &&
        selected.package.version.value.is_none()) {
        return Err(PackageError::Message(rstd::format(
            "package '{}' has an unresolved workspace version", selected.package.name.as_str())));
    }
    auto requires_version = selected.package.script.is_some();
    for (const auto& target : selected.package.targets) {
        const auto kind = lito::manifest::package_target_kind(target);
        if (kind == PackageTargetKind::Library || kind == PackageTargetKind::Plugin ||
            kind == PackageTargetKind::ProcMacro || kind == PackageTargetKind::Binary ||
            kind == PackageTargetKind::Cdylib || kind == PackageTargetKind::Benchmark) {
            requires_version = true;
            break;
        }
    }
    if (selected.package.version.value.is_none() && requires_version) {
        return Err(PackageError::Message(
            rstd::format("package '{}' has no version", selected.package.name.as_str())));
    }
    return Ok(PackageCoordinate {
        .version         = selected.package.version.value.clone(),
        .source_identity = selected.source_identity.clone(),
        .manifest        = selected.manifest.clone(),
    });
}

auto package_conflict(ref<str>                 name,
                      const PackageCoordinate& existing,
                      const PackageCoordinate& candidate) -> PackageError {
    auto existing_version = existing.version.is_some() ? existing.version->as_str() : "<none>"_str;
    auto candidate_version =
        candidate.version.is_some() ? candidate.version->as_str() : "<none>"_str;
    return PackageError::Message(
        rstd::format("package conflict for '{}': version '{}' at '{}' from source '{}' conflicts "
                     "with version '{}' at '{}' from source '{}'",
                     name,
                     existing_version,
                     existing.manifest.as_path(),
                     existing.source_identity.as_str(),
                     candidate_version,
                     candidate.manifest.as_path(),
                     candidate.source_identity.as_str()));
}

class PackageGraphResolver {
    PathBuf                                        root_directory_;
    lito::source::SourceManager                    sources_;
    Vec<Option<lito::workspace::WorkspaceCatalog>> catalogs_;
    Vec<ResolvedPackage>                           packages_;
    CoordinateMap                                  coordinates_ { CoordinateMap::make() };
    StringSet                                      active_ { StringSet::make() };
    Vec<String>                                    active_path_;
    Vec<PackageDependencyKind>                     active_kinds_;
    lito::registry::RegistryGraphProvider          registry_;
    Vec<lito::registry::RegistryGraphRequirement>  registry_requirements_;
    PreparedRegistryMap        registry_sources_ { PreparedRegistryMap::make() };
    Vec<PreparedRegistryPatch> registry_patches_;
    StringSet                  discovered_ { StringSet::make() };
    StringSet                  development_packages_ { StringSet::make() };
    StringSet                  builtin_packages_ { StringSet::make() };
    usize                      jobs_ { usize(1) };

    auto prepare_registry_patches() -> PackageResult<empty> {
        for (const auto& patch : *sources_.package_patches()) {
            if (registry_.resolve_registry == nullptr) {
                if (lito::registry::RegistryPackageName::parse(patch.source.as_str()).is_ok()) {
                    return Err(PackageError::Message(
                        "Registry package patches require configured Registry resolution"_Str));
                }
                continue;
            }
            auto resolved =
                registry_.resolve_registry(registry_.context, Some(patch.source.as_str()));
            if (resolved.is_err()) {
                return Err(PackageError::Message(rstd::move(resolved).unwrap_err().message));
            }
            if (resolved->is_none()) {
                auto registry_name =
                    lito::registry::RegistryPackageName::parse(patch.source.as_str());
                if (registry_name.is_ok()) {
                    return Err(PackageError::Message(rstd::format(
                        "patch source '{}' is not a configured Registry", patch.source)));
                }
                continue;
            }
            for (const auto& existing : registry_patches_) {
                if (existing.registry == **resolved && existing.package == patch.package) {
                    return Err(PackageError::Message(rstd::format(
                        "source configuration contains more than one patch for Registry package "
                        "'{}' from '{}'",
                        patch.package,
                        (**resolved).as_str())));
                }
            }
            registry_patches_.push(PreparedRegistryPatch {
                .registry = rstd::move(*resolved).unwrap(),
                .package  = patch.package.clone(),
                .path     = patch.path.clone(),
            });
        }
        return Ok(empty {});
    }

    auto registry_patch(const lito::source::PackageSourceRequirement& source, ref<str> package)
        -> PackageResult<Option<PathBuf>> {
        auto has_candidate = false;
        for (const auto& patch : registry_patches_) {
            if (patch.package == package) has_candidate = true;
        }
        if (! has_candidate) return Ok(Option<PathBuf> {});
        if (registry_.resolve_registry == nullptr) {
            return Err(PackageError::Message(
                "Registry package patches require configured Registry resolution"_Str));
        }
        const auto& registry = source.as_Registry();
        auto        selected = registry_.resolve_registry(
            registry_.context,
            registry.registry.is_some() ? Some(registry.registry->as_str()) : Option<ref<str>> {});
        if (selected.is_err()) {
            return Err(PackageError::Message(rstd::move(selected).unwrap_err().message));
        }
        if (selected->is_none()) {
            return Err(PackageError::Message(
                registry.registry.is_some()
                    ? rstd::format("Registry '{}' is not configured", registry.registry->as_str())
                    : "default Registry is not configured"_Str));
        }
        for (const auto& patch : registry_patches_) {
            if (patch.package == package && patch.registry == **selected) {
                return Ok(Some(patch.path.clone()));
            }
        }
        return Ok(Option<PathBuf> {});
    }

    auto effective_source(const lito::source::PackageSourceRequirement& source,
                          ref<str>                                      expected_name)
        -> PackageResult<lito::source::PackageSourceRequirement> {
        if (source.is_Registry()) {
            auto patch = rstd_try(registry_patch(source, expected_name));
            if (patch.is_some()) {
                return Ok(lito::source::PackageSourceRequirement::Path(rstd::move(patch).unwrap()));
            }
            return Ok(source.clone());
        }
        if (! source.is_Builtin()) return Ok(source.clone());
        builtin_packages_.insert(String::make(expected_name), empty {});
        auto id       = source.as_Builtin().id.as_str();
        auto override = sources_.builtin_package(id);
        if (override.is_some() && (*override)->is_Registry()) {
            auto package = lito::registry::RegistryPackageName::parse(expected_name);
            if (package.is_err()) {
                return Err(PackageError::Message(
                    rstd::format("builtin package '{}' has invalid Registry package name '{}': {}",
                                 id,
                                 expected_name,
                                 rstd::move(package).unwrap_err())));
            }
            return Ok(lito::source::PackageSourceRequirement::Registry(
                (*override)->as_Registry().registry.clone(),
                rstd::move(package).unwrap(),
                (*override)->as_Registry().requirement.clone()));
        }
        if (override.is_some() && (*override)->is_Git()) {
            return Ok(lito::source::PackageSourceRequirement::Git(
                (*override)->as_Git().url.clone(), (*override)->as_Git().reference.clone()));
        }
        if (override.is_some()) {
            return Ok(
                lito::source::PackageSourceRequirement::Path((*override)->as_Path().path.clone()));
        }
        if (registry_.resolve_builtin == nullptr) {
            return Err(PackageError::Message(
                rstd::format("builtin package '{}' has no configured provider", id)));
        }
        auto definition = registry_.resolve_builtin(registry_.context, id);
        if (definition.is_err()) {
            return Err(PackageError::Message(rstd::move(definition).unwrap_err().message));
        }
        if (definition->release.package.name.as_str() != expected_name) {
            return Err(PackageError::Message(
                rstd::format("dependency '{}' resolves builtin '{}' as package '{}'",
                             expected_name,
                             id,
                             definition->release.package.name.as_str())));
        }
        auto requirement = lito::registry::VersionRequirement::parse(
            rstd::format("={}", definition->release.version.text()).as_str());
        if (requirement.is_err()) {
            return Err(PackageError::Message(
                rstd::format("builtin package '{}' has an invalid embedded version", id)));
        }
        return Ok(lito::source::PackageSourceRequirement::Registry(
            Some(String::make(definition->release.package.registry.as_str())),
            definition->release.package.name.clone(),
            rstd::move(requirement).unwrap()));
    }

    auto ensure_catalog_slot(usize source) -> void {
        while (catalogs_.len() <= source) catalogs_.push(None());
    }

    auto store_catalog(usize source, lito::workspace::WorkspaceCatalog catalog) -> void {
        ensure_catalog_slot(source);
        if (catalogs_[source].is_none()) catalogs_[source] = Some(rstd::move(catalog));
    }

    auto catalog(usize source) noexcept -> lito::workspace::WorkspaceCatalog& {
        return *catalogs_[source];
    }

    auto catalog(usize source) const noexcept -> const lito::workspace::WorkspaceCatalog& {
        return *catalogs_[source];
    }

    auto acquire_catalog_root(ref<rstd::path::Path>                     root,
                              Option<lito::workspace::WorkspaceCatalog> preloaded = None())
        -> PackageResult<usize> {
        auto loaded =
            preloaded.is_some() ? Ok(rstd::move(preloaded).unwrap()) : load_package_catalog(root);
        if (loaded.is_err()) return Err(rstd::move(loaded).unwrap_err());
        auto catalog  = rstd::move(loaded).unwrap();
        auto acquired = sources_.acquire_root(catalog.root());
        if (acquired.is_err()) {
            return Err(rstd::into<PackageError>(rstd::move(acquired).unwrap_err()));
        }
        auto source = *acquired;
        store_catalog(source, rstd::move(catalog));
        return Ok(source);
    }

    auto ensure_source_catalog(usize source) -> PackageResult<empty> {
        ensure_catalog_slot(source);
        if (catalogs_[source].is_some()) return Ok(empty {});
        auto root    = sources_.source_root(source);
        auto catalog = load_package_catalog(root.as_path());
        if (catalog.is_err()) return Err(rstd::move(catalog).unwrap_err());
        auto resolved = sources_.resolved_source(source);
        if (resolved.kind == lito::source::PackageSourceKind::Git &&
            ! same_source_root(catalog->root(), root.as_path())) {
            return Err(PackageError::Message(
                rstd::format("Git source manifest root '{}' does not match checkout root '{}'",
                             catalog->root(),
                             root.as_path())));
        }
        store_catalog(source, rstd::move(catalog).unwrap());
        return Ok(empty {});
    }

    auto acquire_associated_catalog(usize primary_source, ref<str> directory, ProjectRootRole role)
        -> PackageResult<Option<usize>> {
        auto& primary    = catalog(primary_source);
        auto  associated = lito::workspace::try_load_associated_catalog(primary, directory, role);
        if (associated.is_err()) {
            return Err(rstd::into<PackageError>(rstd::move(associated).unwrap_err()));
        }
        if (associated->is_none()) return Ok(None());
        auto catalog = rstd::move(associated).unwrap().unwrap();
        auto root    = PathBuf::from(catalog.root());
        auto source  = acquire_catalog_root(root.as_path(), Some(rstd::move(catalog)));
        if (source.is_err()) return Err(rstd::move(source).unwrap_err());
        return Ok(Some(*source));
    }

    auto acquire_frontier(Vec<lito::source::PackageSourceFetchRequest> requests)
        -> PackageResult<Vec<AcquiredDependencySource>> {
        auto prepared = Vec<lito::source::PackageSourceFetchRequest>::with_capacity(requests.len());
        auto positions = Vec<usize>::make();
        auto catalogs =
            Vec<Option<lito::workspace::WorkspaceCatalog>>::with_capacity(requests.len());
        auto result = Vec<Option<AcquiredDependencySource>>::with_capacity(requests.len());
        for (usize index {}; index < requests.len(); ++index) result.push(None());
        for (usize index {}; index < requests.len(); ++index) {
            auto& request = requests[index];
            if (request.source.is_Builtin()) {
                return Err(PackageError::Message(
                    "builtin dependency was not projected to an effective source"_Str));
            }
            if (request.source.is_Registry()) {
                auto prepared_registry = registry_sources_.get(request.name.as_str());
                if (prepared_registry.is_none()) {
                    return Err(PackageError::Message(rstd::format(
                        "Registry dependency '{}' was not selected by the Registry graph resolver",
                        request.name.as_str())));
                }
                const auto& selected = **prepared_registry;
                const auto& declared = request.source.as_Registry();
                if (selected.package.name != declared.package ||
                    ! declared.requirement.matches(selected.version)) {
                    return Err(PackageError::Message(rstd::format(
                        "Registry dependency '{}' does not accept selected version '{}'",
                        request.name.as_str(),
                        selected.version.text())));
                }
                if (declared.registry.is_some()) {
                    auto identity = lito::registry::RegistryId::parse(declared.registry->as_str());
                    if (identity.is_ok() && ! (*identity == selected.package.registry)) {
                        return Err(PackageError::Message(rstd::format(
                            "Registry dependency '{}' selected Registry '{}' instead of '{}'",
                            request.name.as_str(),
                            selected.package.registry.as_str(),
                            declared.registry->as_str())));
                    }
                }
                result[index] = Some(AcquiredDependencySource {
                    .source = Some(usize(selected.source)),
                });
                continue;
            }
            positions.push(usize(index));
            if (request.source.is_Git()) {
                prepared.push(rstd::move(request));
                catalogs.push(None());
                continue;
            }
            auto requested = request.declaring_root.join(request.source.as_Path().path.as_path());
            auto catalog   = load_package_catalog(requested.as_path());
            if (catalog.is_err()) return Err(rstd::move(catalog).unwrap_err());
            auto root = PathBuf::from(catalog->root());
            prepared.push(lito::source::PackageSourceFetchRequest {
                .owner  = rstd::move(request.owner),
                .name   = rstd::move(request.name),
                .source = lito::source::PackageSourceRequirement::Path(PathBuf::from("."_str)),
                .declaring_root = rstd::move(root),
            });
            catalogs.push(Some(rstd::move(catalog).unwrap()));
        }
        auto acquired = sources_.acquire_frontier(rstd::move(prepared), jobs_);
        if (acquired.is_err()) {
            return Err(rstd::into<PackageError>(rstd::move(acquired).unwrap_err()));
        }
        auto acquired_sources = rstd::move(acquired).unwrap();
        for (usize index {}; index < acquired_sources.len(); ++index) {
            if (catalogs[index].is_some()) {
                store_catalog(acquired_sources[index], rstd::move(catalogs[index]).unwrap());
            } else {
                auto ensured = ensure_source_catalog(acquired_sources[index]);
                if (ensured.is_err()) return Err(rstd::move(ensured).unwrap_err());
            }
            result[positions[index]] = Some(AcquiredDependencySource {
                .source = Some(acquired_sources[index]),
            });
        }
        auto completed = Vec<AcquiredDependencySource>::with_capacity(result.len());
        for (auto& item : result) {
            if (item.is_none()) {
                return Err(
                    PackageError::Message("dependency source acquisition result is missing"_Str));
            }
            completed.push(rstd::move(item).unwrap());
        }
        return Ok(rstd::move(completed));
    }

    auto queue_dependency(const lito::manifest::PackageManifest&        package,
                          const auto&                                   dependency,
                          Vec<lito::source::PackageSourceFetchRequest>& requests)
        -> PackageResult<empty> {
        auto effective =
            rstd_try(effective_source(dependency.source.resolution, dependency.name.as_str()));
        if (effective.is_Registry()) {
            const auto& source = effective.as_Registry();
            registry_requirements_.push(lito::registry::RegistryGraphRequirement {
                .registry    = source.registry.clone(),
                .package     = source.package.clone(),
                .requirement = source.requirement.clone(),
                .source      = rstd::format("package '{}' dependency '{}'",
                                            package.name.as_str(),
                                            dependency.name.as_str()),
            });
            return Ok(empty {});
        }
        requests.push(lito::source::PackageSourceFetchRequest {
            .owner          = package.name.clone(),
            .name           = dependency.name.clone(),
            .source         = rstd::move(effective),
            .declaring_root = dependency.declaration_root.is_some()
                                  ? dependency.declaration_root->clone()
                                  : package.root.clone(),
        });
        return Ok(empty {});
    }

    auto discover_dependency_sources(Vec<lito::source::PackageSourceFetchRequest> requests)
        -> PackageResult<empty> {
        auto names    = requests.iter()
                            .map([](auto request) {
                             return request->name.clone();
                            })
                            .collect<Vec<String>>();
        auto acquired = rstd_try(acquire_frontier(rstd::move(requests)));
        for (usize index {}; index < acquired.len(); ++index) {
            auto source    = *acquired[index].source;
            auto child_key = rstd::format("{}\n{}", sources_.source_identity(source), names[index]);
            auto child     = catalog(source).package(names[index].as_str());
            if (child.is_none()) {
                return Err(
                    PackageError::Message(rstd::format("source '{}' has no package named '{}'",
                                                       sources_.source_identity(source),
                                                       names[index].as_str())));
            }
            rstd_try(discover_dependencies(child_key.as_str(), **child));
        }
        return Ok(empty {});
    }

    auto discover_dependencies(ref<str> key, const lito::manifest::PackageManifest& package)
        -> PackageResult<empty> {
        if (discovered_.contains_key(key)) return Ok(empty {});
        discovered_.insert(String::make(key), empty {});
        auto requests = Vec<lito::source::PackageSourceFetchRequest>::make();
        for (const auto& dependency : package.dependencies)
            rstd_try(queue_dependency(package, dependency, requests));
        if (development_packages_.contains_key(key)) {
            for (const auto& dependency : package.dev_dependencies)
                rstd_try(queue_dependency(package, dependency, requests));
        }
        for (const auto& dependency : package.runtime_dependencies)
            rstd_try(queue_dependency(package, dependency, requests));
        auto support = rstd_try(compiler_support_dependency(package));
        if (support.is_some()) rstd_try(queue_dependency(package, *support, requests));
        return discover_dependency_sources(rstd::move(requests));
    }

    auto discover_source(usize source) -> PackageResult<empty> {
        auto names = package_names(source);
        for (const auto& name : names) {
            auto key     = rstd::format("{}\n{}", sources_.source_identity(source), name.as_str());
            auto package = catalog(source).package(name.as_str());
            if (package.is_none()) {
                return Err(
                    PackageError::Message(rstd::format("source '{}' has no package named '{}'",
                                                       sources_.source_identity(source),
                                                       name.as_str())));
            }
            rstd_try(discover_dependencies(key.as_str(), **package));
        }
        return Ok(empty {});
    }

    auto resolve_registry_sources()
        -> PackageResult<Vec<lito::registry::ResolvedRegistryGraphSource>> {
        if (registry_.resolve == nullptr) {
            return Err(PackageError::Message(
                "Registry dependencies require configured Registry resolution"_Str));
        }
        auto resolved = registry_.resolve(registry_.context, registry_requirements_.as_slice());
        if (resolved.is_err()) {
            return Err(PackageError::Message(rstd::move(resolved).unwrap_err().message));
        }
        return Ok(rstd::move(resolved).unwrap());
    }

    auto discover_registry_builtins(slice<lito::registry::ResolvedRegistryGraphSource> selected)
        -> PackageResult<empty> {
        auto requests = Vec<lito::source::PackageSourceFetchRequest>::make();
        for (const auto& source : selected) {
            auto package = source.catalog.package(source.package.name.as_str());
            if (package.is_none()) continue;
            // Builtins are supplied by Lito and have no Registry index entry.
            const auto discover = [&](const auto& dependency) -> PackageResult<empty> {
                if (! dependency.source.resolution.is_Builtin() ||
                    builtin_packages_.contains_key(dependency.name.as_str()))
                    return Ok(empty {});
                return queue_dependency(**package, dependency, requests);
            };
            for (const auto& dependency : (*package)->dependencies) rstd_try(discover(dependency));
            for (const auto& dependency : (*package)->runtime_dependencies)
                rstd_try(discover(dependency));
            auto support = rstd_try(compiler_support_dependency(**package));
            if (support.is_some()) rstd_try(discover(*support));
        }
        return discover_dependency_sources(rstd::move(requests));
    }

    auto prepare_registry_impl(const AcquiredProjectSources& roots) -> PackageResult<empty> {
        const auto enable_development = [&](usize source) {
            for (const auto& name : package_names(source)) {
                development_packages_.insert(
                    rstd::format("{}\n{}", sources_.source_identity(source), name.as_str()),
                    empty {});
            }
        };
        enable_development(roots.primary);
        if (roots.tests.is_some()) enable_development(*roots.tests);
        rstd_try(prepare_registry_patches());
        rstd_try(discover_source(roots.primary));
        if (roots.tests.is_some()) rstd_try(discover_source(*roots.tests));
        if (registry_requirements_.is_empty()) return Ok(empty {});
        auto resolved = rstd_try(resolve_registry_sources());
        for (;;) {
            const auto requirement_count = registry_requirements_.len();
            rstd_try(discover_registry_builtins(resolved.as_slice()));
            if (registry_requirements_.len() == requirement_count) break;
            resolved = rstd_try(resolve_registry_sources());
        }
        for (auto& selected : resolved) {
            auto name = String::make(selected.package.name.as_str());
            if (registry_sources_.contains_key(name.as_str())) {
                return Err(PackageError::Message(
                    rstd::format("Registry graph resolver returned package '{}' more than once",
                                 name.as_str())));
            }
            if (! same_source_root(selected.catalog.root(),
                                   selected.source.root_directory.as_path())) {
                return Err(PackageError::Message(rstd::format(
                    "Registry package '{}' catalog root does not match its materialized source",
                    name.as_str())));
            }
            auto version = selected.version.clone();
            auto package = selected.package.clone();
            auto source  = sources_.acquire_resolved(rstd::move(selected.source));
            if (source.is_err()) {
                return Err(rstd::into<PackageError>(rstd::move(source).unwrap_err()));
            }
            store_catalog(*source, rstd::move(selected.catalog));
            registry_sources_.insert(rstd::move(name),
                                     PreparedRegistrySource {
                                         .source  = *source,
                                         .package = rstd::move(package),
                                         .version = rstd::move(version),
                                     });
        }
        for (const auto& requirement : registry_requirements_) {
            if (! registry_sources_.contains_key(requirement.package.as_str())) {
                return Err(PackageError::Message(
                    rstd::format("Registry graph resolver omitted required package '{}'",
                                 requirement.package.as_str())));
            }
        }
        return Ok(empty {});
    }

    auto take_package(usize source, ref<str> name) -> PackageResult<SelectedSourcePackage> {
        auto manifest = catalog(source).take_package(name);
        if (manifest.is_none()) {
            if (catalog(source).names().len() == usize(1)) {
                return Err(PackageError::Message(
                    rstd::format("dependency '{}' resolves to package '{}' from source '{}'",
                                 name,
                                 catalog(source).names()[usize {}].as_str(),
                                 sources_.source_identity(source))));
            }
            return Err(PackageError::Message(rstd::format(
                "source '{}' has no package named '{}'", sources_.source_identity(source), name)));
        }
        auto package     = rstd::move(manifest).unwrap();
        auto source_root = sources_.source_root(source);
        auto relative    = package.manifest_path.as_path().strip_prefix(source_root.as_path());
        if (relative.is_none()) {
            return Err(
                PackageError::Message(rstd::format("package manifest '{}' is outside source '{}'",
                                                   package.manifest_path.as_path(),
                                                   sources_.source_identity(source))));
        }
        return Ok(SelectedSourcePackage {
            .source_identity = String::make(sources_.source_identity(source)),
            .source          = sources_.resolved_source(source),
            .manifest        = PathBuf::from(*relative),
            .package         = rstd::move(package),
        });
    }

    auto resolved_package(ref<str> name) const noexcept -> const ResolvedPackage* {
        for (const auto& package : packages_) {
            if (package.manifest.name == name) return rstd::addressof(package);
        }
        return nullptr;
    }

    auto pmacro_target(const lito::manifest::PackageManifest& package) const noexcept
        -> const lito::manifest::PackageTargetManifest* {
        for (const auto& target : package.targets)
            if (target.is_ProcMacro()) return rstd::addressof(target);
        return nullptr;
    }

    auto plugin_target(const lito::manifest::PackageManifest& package) const noexcept
        -> const lito::manifest::PackageTargetManifest* {
        for (const auto& target : package.targets)
            if (target.is_Plugin()) return rstd::addressof(target);
        return nullptr;
    }

    auto validate_compiler_support(const lito::manifest::DeclaredDependency& declaration,
                                   const lito::manifest::PackageManifest&    provider) const
        -> PackageResult<empty> {
        if (! declaration.source.resolution.is_Builtin()) return Ok(empty {});
        auto id = declaration.source.resolution.as_Builtin().id.as_str();
        if (id == "pmacro"_str && plugin_target(provider) == nullptr)
            return Err(PackageError::Message(
                rstd::format("builtin package 'pmacro' at '{}' must provide [plugin]",
                             provider.manifest_path.as_path())));
        if (id == "lito-plugin-sdk"_str) {
            for (const auto& target : provider.targets)
                if (target.is_Library() && target.as_Library().output.is_Static())
                    return Ok(empty {});
            return Err(PackageError::Message(rstd::format(
                "builtin package 'lito-plugin-sdk' at '{}' must provide a static [lib]",
                provider.manifest_path.as_path())));
        }
        return Ok(empty {});
    }

    auto compiler_support_dependency(const lito::manifest::PackageManifest& package)
        -> PackageResult<Option<lito::manifest::DeclaredDependency>> {
        const bool macro = pmacro_target(package) != nullptr;
        if (! macro && plugin_target(package) == nullptr)
            return Ok(None<lito::manifest::DeclaredDependency>());
        auto name = macro ? "pmacro"_str : "lito-plugin-sdk"_str;
        for (const auto* declarations : { &package.dependencies, &package.dev_dependencies }) {
            for (const auto& dependency : *declarations) {
                if (dependency.name == name)
                    return Err(PackageError::Message(rstd::format(
                        "{} package '{}' must not declare the compiler-support package '{}'; "
                        "configure builtin package '{}' instead",
                        macro ? "pmacro"_str : "plugin"_str,
                        package.name.as_str(),
                        name,
                        name)));
            }
        }
        return Ok(Some(lito::manifest::DeclaredDependency {
            .name = String::make(name),
            .source =
                lito::manifest::PackageDependencySource {
                    .resolution =
                        lito::source::PackageSourceRequirement::Builtin(String::make(name)),
                    .publication = None(),
                },
            .usage            = None(),
            .is_public        = None(),
            .features         = None(),
            .default_features = None(),
            .declaration_root = None(),
        }));
    }

    auto
    validate_publication_requirement(const lito::manifest::PackageDependencySource& declaration,
                                     ref<str>                                       dependent_name,
                                     ref<str> dependency_name) const -> PackageResult<empty> {
        if (declaration.publication.is_none()) return Ok(empty {});
        const auto* provider = resolved_package(dependency_name);
        if (provider == nullptr) {
            return Err(PackageError::Message(rstd::format(
                "resolved dependency '{}' of package '{}' is missing from the package graph",
                dependency_name,
                dependent_name)));
        }
        if (provider->manifest.version.value.is_none()) {
            return Err(PackageError::Message(rstd::format(
                "dependency '{}' of package '{}' declares Registry version '{}' but local package "
                "at '{}' has no version",
                dependency_name,
                dependent_name,
                declaration.publication->requirement.text(),
                provider->manifest.manifest_path.as_path())));
        }
        auto version =
            lito::registry::SemanticVersion::parse(provider->manifest.version.value->as_str());
        if (version.is_err()) {
            return Err(PackageError::Message(rstd::format(
                "dependency '{}' of package '{}' declares Registry version '{}' but local package "
                "at '{}' has invalid semantic version '{}': {}",
                dependency_name,
                dependent_name,
                declaration.publication->requirement.text(),
                provider->manifest.manifest_path.as_path(),
                provider->manifest.version.value->as_str(),
                rstd::move(version).unwrap_err())));
        }
        if (! declaration.publication->requirement.matches(*version)) {
            return Err(PackageError::Message(rstd::format(
                "dependency '{}' of package '{}' requires Registry version '{}' but local package "
                "at '{}' has version '{}'",
                dependency_name,
                dependent_name,
                declaration.publication->requirement.text(),
                provider->manifest.manifest_path.as_path(),
                version->text())));
        }
        return Ok(empty {});
    }

    auto resolve_acquired(AcquiredDependencySource&                      acquired,
                          const lito::manifest::PackageDependencySource& declaration,
                          ref<str>                                       dependent_name,
                          ref<str>                                       expected_name,
                          PackageDependencyKind incoming) -> PackageResult<String> {
        auto name = rstd_try(resolve(*acquired.source, expected_name, incoming));
        rstd_try(validate_publication_requirement(declaration, dependent_name, expected_name));
        return Ok(rstd::move(name));
    }

    auto classify_dependency(const lito::manifest::DeclaredDependency& declaration,
                             PackageDependencyKind                     kind)
        -> PackageResult<ResolvedRequiredDependency> {
        const auto* provider = resolved_package(declaration.name.as_str());
        if (provider == nullptr) {
            return Err(PackageError::Message(rstd::format(
                "resolved dependency '{}' is missing from the package graph", declaration.name)));
        }
        rstd_try(validate_compiler_support(declaration, provider->manifest));
        if (provider->manifest.script.is_some()) {
            if (kind == PackageDependencyKind::Development) {
                return Err(PackageError::Message(rstd::format(
                    "development dependency '{}' resolves to a script package, but development "
                    "Lua hosts are not supported",
                    declaration.name.as_str())));
            }
            auto       fields = String::make();
            const auto append = [&](ref<str> name) -> void {
                if (! fields.is_empty()) fields.push_str(", "_str);
                fields.push_str(name);
            };
            if (declaration.usage.is_some()) append("usage"_str);
            if (declaration.is_public.is_some()) append("pub"_str);
            if (declaration.features.is_some()) append("features"_str);
            if (declaration.default_features.is_some()) append("default-features"_str);
            if (! fields.is_empty()) {
                return Err(PackageError::Message(rstd::format(
                    "dependency '{}' resolves to script package '{}', so C++ fields {} are not "
                    "allowed",
                    declaration.name.as_str(),
                    provider->manifest.manifest_path.as_path(),
                    fields.as_str())));
            }
            auto require_name =
                lito::manifest::script_require_name(provider->manifest.name.as_str());
            if (require_name == "@lito"_str) {
                return Err(PackageError::Message(
                    rstd::format("script package '{}' uses reserved require name '@lito'",
                                 provider->manifest.name.as_str())));
            }
            return Ok(ResolvedRequiredDependency::Script(ResolvedScriptDependency {
                .name            = provider->manifest.name.clone(),
                .require_name    = rstd::move(require_name),
                .source_identity = provider->source_identity.clone(),
                .supports        = provider->manifest.script->supports.clone(),
            }));
        }
        if (const auto* plugin = plugin_target(provider->manifest)) {
            if (declaration.usage.is_some() || declaration.is_public.is_some()) {
                return Err(PackageError::Message(rstd::format(
                    "dependency '{}' resolves to plugin package '{}', so usage and pub are not "
                    "allowed",
                    declaration.name.as_str(),
                    provider->manifest.manifest_path.as_path())));
            }
            auto features = declaration.features.is_some() ? declaration.features->clone()
                                                           : Vec<String>::make();
            return Ok(ResolvedRequiredDependency::Plugin(ResolvedPluginDependency {
                .name     = provider->manifest.name.clone(),
                .features = rstd::move(features),
                .default_features =
                    declaration.default_features.is_some() ? *declaration.default_features : true,
                .attribute_only = plugin->as_Plugin().attribute_only,
                .attributes     = as<Clone>(plugin->as_Plugin().attributes).clone(),
                .outputs        = as<Clone>(plugin->as_Plugin().outputs).clone(),
            }));
        }
        if (const auto* macro = pmacro_target(provider->manifest)) {
            if (declaration.usage.is_some() || declaration.is_public.is_some()) {
                return Err(PackageError::Message(rstd::format(
                    "dependency '{}' resolves to pmacro package '{}', so usage and pub are not "
                    "allowed",
                    declaration.name.as_str(),
                    provider->manifest.manifest_path.as_path())));
            }
            auto features = declaration.features.is_some() ? declaration.features->clone()
                                                           : Vec<String>::make();
            return Ok(ResolvedRequiredDependency::Pmacro(ResolvedPmacroDependency {
                .name     = provider->manifest.name.clone(),
                .features = rstd::move(features),
                .default_features =
                    declaration.default_features.is_some() ? *declaration.default_features : true,
                .attributes = macro->as_ProcMacro().attributes.clone(),
            }));
        }
        auto features =
            declaration.features.is_some() ? declaration.features->clone() : Vec<String>::make();
        auto consumption = lito::dependency::DependencyConsumption {};
        if (declaration.usage.is_some()) consumption.usage = *declaration.usage;
        if (consumption.usage.uses_runtime()) {
            return Err(PackageError::Message(rstd::format(
                "dependency '{}' resolves to C/C++ package '{}', so runtime usage is not allowed",
                declaration.name.as_str(),
                provider->manifest.manifest_path.as_path())));
        }
        consumption.is_public = declaration.is_public.is_some() && *declaration.is_public;
        auto host_tools       = Vec<PackageTargetId>::make();
        if (consumption.usage.uses_tool()) {
            if (consumption.is_public && ! consumption.usage.uses_library()) {
                return Err(PackageError::Message(rstd::format(
                    "tool dependency '{}' cannot be public", declaration.name.as_str())));
            }
            for (const auto& target : provider->manifest.targets) {
                if (! lito::manifest::package_target_is_host_tool(target)) continue;
                host_tools.push(PackageTargetId {
                    .package = provider->manifest.name.clone(),
                    .kind    = PackageTargetKind::Binary,
                    .name    = String::make(lito::manifest::package_target_name(target)),
                });
            }
            if (host_tools.is_empty()) {
                return Err(PackageError::Message(
                    rstd::format("tool dependency '{}' requires a provider with a host-tool binary",
                                 declaration.name.as_str())));
            }
        }
        if (consumption.usage.uses_library() &&
            ! lito::manifest::package_has_library_target(provider->manifest)) {
            return Err(
                PackageError::Message(rstd::format("dependency '{}' requires a C/C++ library; use "
                                                   "usage = 'tool' to consume a host tool",
                                                   declaration.name.as_str())));
        }
        if (kind == PackageDependencyKind::Development && consumption.is_public) {
            return Err(PackageError::Message(
                rstd::format("development dependency '{}' of package '{}' cannot be public",
                             declaration.name.as_str(),
                             provider->manifest.name.as_str())));
        }
        return Ok(ResolvedRequiredDependency::Cpp(ResolvedCppDependency {
            .name        = provider->manifest.name.clone(),
            .consumption = consumption,
            .features    = rstd::move(features),
            .default_features =
                declaration.default_features.is_some() ? *declaration.default_features : true,
            .host_tools = rstd::move(host_tools),
        }));
    }

public:
    explicit PackageGraphResolver(ref<rstd::path::Path>                 root_directory,
                                  lito::source::SourceResolutionOptions options,
                                  lito::tools::ToolResolver*            resolver,
                                  const ResolvedProcessEnvironment&     environment,
                                  usize                                 jobs,
                                  lito::source::SourceEventSink         observer,
                                  lito::registry::RegistryGraphProvider registry)
        : root_directory_(PathBuf::from(root_directory)),
          sources_(root_directory, rstd::move(options), resolver, environment, observer),
          registry_(registry),
          jobs_(jobs) {}

    auto prepare_registry(const AcquiredProjectSources& roots) -> PackageResult<empty> {
        return prepare_registry_impl(roots);
    }

    auto acquire_root(ref<rstd::path::Path> root, Option<lito::workspace::WorkspaceCatalog> catalog)
        -> PackageResult<AcquiredProjectSources> {
        auto primary = acquire_catalog_root(root, rstd::move(catalog));
        if (primary.is_err()) return Err(rstd::move(primary).unwrap_err());
        if (registry_.root_source != nullptr) {
            auto replaced = sources_.replace_resolved(*primary, registry_.root_source->clone());
            if (replaced.is_err()) {
                return Err(rstd::into<PackageError>(rstd::move(replaced).unwrap_err()));
            }
        }
        auto tests =
            acquire_associated_catalog(*primary, "tests"_str, ProjectRootRole::AssociatedTest);
        if (tests.is_err()) return Err(rstd::move(tests).unwrap_err());
        return Ok(AcquiredProjectSources {
            .primary = *primary,
            .tests   = rstd::move(tests).unwrap(),
        });
    }

    auto package_names(usize source) const -> Vec<String> {
        auto result = catalog(source)
                          .names()
                          .iter()
                          .map([](auto name) {
                              return name->clone();
                          })
                          .collect<Vec<String>>();
        return result;
    }

    auto default_package_names(usize source) const -> Vec<String> {
        auto result = catalog(source)
                          .default_names()
                          .iter()
                          .map([](auto name) {
                              return name->clone();
                          })
                          .collect<Vec<String>>();
        return result;
    }

    auto source_name(usize source) const noexcept -> ref<str> { return catalog(source).name(); }

    auto source_identity(usize source) const noexcept -> ref<str> {
        return sources_.source_identity(source);
    }

    auto source_manifest(usize source) const -> PathBuf {
        return PathBuf::from(catalog(source).manifest_path());
    }

    auto source_is_workspace(usize source) const noexcept -> bool {
        return catalog(source).is_workspace();
    }

    auto source_profile(usize source) const -> lito::manifest::ProjectProfile {
        return catalog(source).profile();
    }

    auto resolve(usize                 source,
                 ref<str>              expected_name,
                 PackageDependencyKind incoming = PackageDependencyKind::Normal)
        -> PackageResult<String> {
        auto source_identity = String::make(sources_.source_identity(source));
        auto existing        = coordinates_.get(expected_name);
        if (existing.is_some() && (**existing).source_identity == source_identity) {
            if (active_.contains_key(expected_name)) {
                auto cycle = PackageDependencyCycleError {};
                auto start = usize {};
                while (start < active_path_.len() && active_path_[start] != expected_name) ++start;
                for (auto index = start; index < active_path_.len(); ++index) {
                    cycle.packages.push(active_path_[index].clone());
                    if (index + usize(1) < active_path_.len()) {
                        cycle.edges.push(PackageDependencyCycleEdge {
                            .package    = active_path_[index].clone(),
                            .dependency = active_path_[index + usize(1)].clone(),
                            .kind       = active_kinds_[index + usize(1)],
                        });
                    }
                }
                cycle.packages.push(String::make(expected_name));
                cycle.edges.push(PackageDependencyCycleEdge {
                    .package    = active_path_[active_path_.len() - usize(1)].clone(),
                    .dependency = String::make(expected_name),
                    .kind       = incoming,
                });
                return Err(PackageError::Cycle(rstd::move(cycle)));
            }
            return Ok(String::make(expected_name));
        }

        auto selected = take_package(source, expected_name);
        if (selected.is_err()) {
            return Err(rstd::move(selected).unwrap_err());
        }
        auto loaded          = rstd::move(selected).unwrap();
        auto development_key = rstd::format("{}\n{}", source_identity.as_str(), expected_name);
        auto development_dependencies = development_packages_.contains_key(development_key.as_str())
                                            ? loaded.package.dev_dependencies.as_slice()
                                            : slice<lito::manifest::DeclaredDependency> {};
        if (loaded.package.name.as_str() != expected_name) {
            return Err(PackageError::Message(
                rstd::format("dependency '{}' resolves to package '{}' from source '{}'",
                             expected_name,
                             loaded.package.name.as_str(),
                             source_identity.as_str())));
        }
        auto support    = rstd_try(compiler_support_dependency(loaded.package));
        auto coordinate = package_coordinate(loaded);
        if (coordinate.is_err()) return Err(rstd::move(coordinate).unwrap_err());
        auto candidate = rstd::move(coordinate).unwrap();
        if (existing.is_some()) {
            return Err(package_conflict(expected_name, **existing, candidate));
        }

        coordinates_.insert(loaded.package.name.clone(),
                            PackageCoordinate {
                                .version         = candidate.version.clone(),
                                .source_identity = candidate.source_identity.clone(),
                                .manifest        = candidate.manifest.clone(),
                            });
        active_.insert(loaded.package.name.clone(), empty {});
        active_path_.push(loaded.package.name.clone());
        active_kinds_.push(rstd::move(incoming));

        auto fetch_requests = Vec<lito::source::PackageSourceFetchRequest>::with_capacity(
            loaded.package.dependencies.len() + development_dependencies.len() +
            loaded.package.runtime_dependencies.len());
        const auto append_fetch_request = [&](const auto& dependency) -> PackageResult<empty> {
            auto declaring_root = loaded.package.root.clone();
            if (dependency.declaration_root.is_some())
                declaring_root = dependency.declaration_root->clone();
            fetch_requests.push(lito::source::PackageSourceFetchRequest {
                .owner  = loaded.package.name.clone(),
                .name   = dependency.name.clone(),
                .source = rstd_try(
                    effective_source(dependency.source.resolution, dependency.name.as_str())),
                .declaring_root = rstd::move(declaring_root),
            });
            return Ok(empty {});
        };
        for (const auto& dependency : loaded.package.dependencies)
            rstd_try(append_fetch_request(dependency));
        if (support.is_some()) rstd_try(append_fetch_request(*support));
        for (const auto& dependency : development_dependencies)
            rstd_try(append_fetch_request(dependency));
        for (const auto& dependency : loaded.package.runtime_dependencies)
            rstd_try(append_fetch_request(dependency));
        auto fetched_sources = rstd_try(acquire_frontier(rstd::move(fetch_requests)));
        auto source_offset   = usize {};
        auto dependencies =
            Vec<ResolvedRequiredDependency>::with_capacity(loaded.package.dependencies.len());
        const auto append_normal =
            [&](const lito::manifest::DeclaredDependency& dependency) -> PackageResult<empty> {
            rstd_try(resolve_acquired(fetched_sources[source_offset++],
                                      dependency.source,
                                      loaded.package.name.as_str(),
                                      dependency.name.as_str(),
                                      PackageDependencyKind::Normal));
            auto edge = rstd_try(classify_dependency(dependency, PackageDependencyKind::Normal));
            if (dependency.condition.is_some())
                edge.activation.condition = Some(dependency.condition->clone());
            dependencies.push(rstd::move(edge));
            return Ok(empty {});
        };
        for (const auto& dependency : loaded.package.dependencies)
            rstd_try(append_normal(dependency));
        if (support.is_some()) rstd_try(append_normal(*support));
        rstd::slice_::sort_unstable_by(
            dependencies.as_mut_slice().as_mut_ref(),
            [](const ResolvedRequiredDependency& left, const ResolvedRequiredDependency& right) {
                return resolved_dependency_name_value(left) < resolved_dependency_name_value(right);
            });
        if (plugin_target(loaded.package) != nullptr) {
            for (const auto& dependency : dependencies) {
                if (! dependency.is_Plugin()) continue;
                return Err(PackageError::Message(
                    rstd::format("plugin package '{}' cannot depend on plugin package '{}'",
                                 loaded.package.name.as_str(),
                                 dependency.as_Plugin().value.name.as_str())));
            }
        }
        for (usize index {}; index < dependencies.len(); ++index) {
            if (! dependencies[index].is_Script()) continue;
            for (usize other = index + usize(1); other < dependencies.len(); ++other) {
                if (! dependencies[other].is_Script()) continue;
                const auto& left  = dependencies[index].as_Script().value;
                const auto& right = dependencies[other].as_Script().value;
                if (left.require_name != right.require_name.as_str()) continue;
                return Err(PackageError::Message(rstd::format(
                    "dependencies '{}' and '{}' of package '{}' normalize to the same Lua require "
                    "name '{}'",
                    left.name.as_str(),
                    right.name.as_str(),
                    loaded.package.name.as_str(),
                    left.require_name.as_str())));
            }
        }

        auto dev_dependencies =
            Vec<ResolvedRequiredDependency>::with_capacity(development_dependencies.len());
        for (const auto& dependency : development_dependencies) {
            rstd_try(resolve_acquired(fetched_sources[source_offset++],
                                      dependency.source,
                                      loaded.package.name.as_str(),
                                      dependency.name.as_str(),
                                      PackageDependencyKind::Development));
            auto edge =
                rstd_try(classify_dependency(dependency, PackageDependencyKind::Development));
            if (dependency.condition.is_some())
                edge.activation.condition = Some(dependency.condition->clone());
            dev_dependencies.push(rstd::move(edge));
        }
        rstd::slice_::sort_unstable_by(
            dev_dependencies.as_mut_slice().as_mut_ref(),
            [](const ResolvedRequiredDependency& left, const ResolvedRequiredDependency& right) {
                return resolved_dependency_name_value(left) < resolved_dependency_name_value(right);
            });
        auto runtime_dependencies = Vec<ResolvedRuntimeDependency>::with_capacity(
            loaded.package.runtime_dependencies.len());
        for (const auto& dependency : loaded.package.runtime_dependencies) {
            auto dependency_name = resolve_acquired(fetched_sources[source_offset++],
                                                    dependency.source,
                                                    loaded.package.name.as_str(),
                                                    dependency.name.as_str(),
                                                    PackageDependencyKind::Runtime);
            if (dependency_name.is_err()) {
                return Err(rstd::move(dependency_name).unwrap_err());
            }
            runtime_dependencies.push(ResolvedRuntimeDependency {
                .name     = rstd::move(dependency_name).unwrap(),
                .features = dependency.features.is_some() ? dependency.features->clone()
                                                          : Vec<String>::make(),
                .default_features =
                    dependency.default_features.is_some() ? *dependency.default_features : true,
                .activation = { .condition = dependency.condition.is_some()
                                                 ? Some(dependency.condition->clone())
                                                 : None() },
            });
        }
        rstd::slice_::sort_unstable_by(
            runtime_dependencies.as_mut_slice().as_mut_ref(),
            [](const ResolvedRuntimeDependency& left, const ResolvedRuntimeDependency& right) {
                return left.name < right.name;
            });

        active_.remove(loaded.package.name.as_str());
        active_path_.pop();
        active_kinds_.pop();
        packages_.push(ResolvedPackage {
            .source_identity      = rstd::move(loaded.source_identity),
            .source               = rstd::move(loaded.source),
            .source_manifest      = rstd::move(loaded.manifest),
            .manifest             = rstd::move(loaded.package),
            .embedded_source      = None(),
            .dependencies         = rstd::move(dependencies),
            .dev_dependencies     = rstd::move(dev_dependencies),
            .runtime_dependencies = rstd::move(runtime_dependencies),
            .features             = {},
        });
        return Ok(String::make(expected_name));
    }

    auto finish(String                         name,
                Vec<ResolvedProjectRoot>       roots,
                Vec<String>                    default_roots,
                PathBuf                        manifest_path,
                bool                           root_is_workspace,
                lito::manifest::ProjectProfile profile) -> ResolvedPackageGraph {
        rstd::slice_::sort_unstable_by(
            packages_.as_mut_slice().as_mut_ref(),
            [](const ResolvedPackage& left, const ResolvedPackage& right) {
                return left.manifest.name < right.manifest.name;
            });
        rstd::slice_::sort_unstable_by(
            roots.as_mut_slice().as_mut_ref(),
            [](const ResolvedProjectRoot& left, const ResolvedProjectRoot& right) {
                return left.name < right.name;
            });
        auto builtin_packages = Vec<String>::with_capacity(builtin_packages_.len());
        for (auto name : builtin_packages_.keys()) {
            builtin_packages.push(name->clone());
        }
        return ResolvedPackageGraph {
            .name              = rstd::move(name),
            .roots             = rstd::move(roots),
            .default_roots     = rstd::move(default_roots),
            .root_directory    = rstd::move(root_directory_),
            .manifest_path     = rstd::move(manifest_path),
            .root_is_workspace = root_is_workspace,
            .profile           = rstd::move(profile),
            .sources           = sources_.finish(),
            .builtin_packages  = rstd::move(builtin_packages),
            .packages          = rstd::move(packages_),
        };
    }
};

namespace lito::package
{

auto resolve_package_graph_with_environment_impl(ref<rstd::path::Path> requested_root,
                                                 lito::source::SourceResolutionOptions options,
                                                 lito::tools::ToolResolver*        tool_resolver,
                                                 const ResolvedProcessEnvironment& environment,
                                                 usize                             jobs,
                                                 lito::source::SourceEventSink     observer,
                                                 Option<lito::workspace::WorkspaceCatalog> catalog,
                                                 lito::registry::RegistryGraphProvider     registry)
    -> PackageResult<ResolvedPackageGraph> {
    if (jobs == usize {}) {
        return Err(PackageError::Message("source fetch jobs must be greater than zero"_Str));
    }
    auto canonical = rstd::fs::canonicalize(requested_root);
    if (canonical.is_err()) {
        return Err(PackageError::System(SystemError::Io("resolve package graph root"_Str,
                                                        PathBuf::from(requested_root),
                                                        rstd::move(canonical).unwrap_err())));
    }
    auto root     = rstd::move(canonical).unwrap();
    auto resolver = PackageGraphResolver(
        root.as_path(), rstd::move(options), tool_resolver, environment, jobs, observer, registry);
    auto source = resolver.acquire_root(root.as_path(), rstd::move(catalog));
    if (source.is_err()) return Err(rstd::move(source).unwrap_err());
    auto project_sources   = rstd::move(source).unwrap();
    auto prepared_registry = resolver.prepare_registry(project_sources);
    if (prepared_registry.is_err()) return Err(rstd::move(prepared_registry).unwrap_err());
    auto root_source       = project_sources.primary;
    auto project_name      = String::make(resolver.source_name(root_source));
    auto manifest_path     = resolver.source_manifest(root_source);
    auto root_is_workspace = resolver.source_is_workspace(root_source);
    auto default_roots     = resolver.default_package_names(root_source);
    auto profile           = resolver.source_profile(root_source);
    auto roots             = Vec<ResolvedProjectRoot>::make();
    auto resolve_roots     = [&](usize source_index, ProjectRootRole role) -> PackageResult<empty> {
        auto names = resolver.package_names(source_index);
        for (const auto& name : names) {
            auto resolved_name = resolver.resolve(source_index, name.as_str());
            if (resolved_name.is_err()) return Err(rstd::move(resolved_name).unwrap_err());
            roots.push(ResolvedProjectRoot {
                .name            = rstd::move(resolved_name).unwrap(),
                .source_identity = String::make(resolver.source_identity(source_index)),
                .role            = role,
            });
        }
        return Ok(empty {});
    };
    auto primary_role =
        root_is_workspace ? ProjectRootRole::WorkspaceMember : ProjectRootRole::PrimaryPackage;
    auto resolved_primary = resolve_roots(root_source, primary_role);
    if (resolved_primary.is_err()) return Err(rstd::move(resolved_primary).unwrap_err());
    if (project_sources.tests.is_some()) {
        auto resolved_tests =
            resolve_roots(*project_sources.tests, ProjectRootRole::AssociatedTest);
        if (resolved_tests.is_err()) return Err(rstd::move(resolved_tests).unwrap_err());
    }
    return Ok(resolver.finish(rstd::move(project_name),
                              rstd::move(roots),
                              rstd::move(default_roots),
                              rstd::move(manifest_path),
                              root_is_workspace,
                              rstd::move(profile)));
}

auto resolve_package_graph_with_environment(ref<rstd::path::Path>                 requested_root,
                                            lito::source::SourceResolutionOptions options,
                                            lito::tools::ToolResolver&            tool_resolver,
                                            const ResolvedProcessEnvironment&     environment,
                                            usize                                 jobs,
                                            lito::source::SourceEventSink         observer,
                                            Option<lito::workspace::WorkspaceCatalog> catalog,
                                            lito::registry::RegistryGraphProvider     registry)
    -> PackageResult<ResolvedPackageGraph> {
    return resolve_package_graph_with_environment_impl(requested_root,
                                                       rstd::move(options),
                                                       rstd::addressof(tool_resolver),
                                                       environment,
                                                       jobs,
                                                       observer,
                                                       rstd::move(catalog),
                                                       registry);
}

auto resolve_package_graph(ref<rstd::path::Path>                 requested_root,
                           lito::source::SourceResolutionOptions options)
    -> PackageResult<ResolvedPackageGraph> {
    auto environment = ResolvedProcessEnvironment::resolve(ProcessEnvironmentSpec {});
    if (environment.is_err()) {
        return Err(rstd::into<PackageError>(rstd::move(environment).unwrap_err()));
    }
    auto resolver = lito::tools::ToolResolver(*environment);
    return resolve_package_graph_with_environment(
        requested_root, rstd::move(options), resolver, *environment);
}

} // namespace lito::package
