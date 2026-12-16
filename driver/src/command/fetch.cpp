module;
#include <rstd/macro.hpp>

module lito.driver;

import rstd;
import licrypto;
import lito.core;
import lito.tools;
import lito.tools.cargo;
import lito.system;
import :command.fetch;
import :project;
import :dependency.external_source;
import :dependency.cargo;
import :build.host_tool;
import :build.event;
import :registry.blob;
import :registry.index;
import :source.acquisition;

using namespace rstd::prelude;
using namespace rstd::literals;
using namespace lito::system;

namespace lito
{

auto command_source_result(
    lito::source::SourceResult<Vec<lito::tools::acquisition::VerifiedFile>> result)
    -> CommandResult<Vec<lito::tools::acquisition::VerifiedFile>> {
    if (result.is_err()) {
        return Err(CommandError::Message(
            rstd::format("source acquisition failed: {}", rstd::move(result).unwrap_err())));
    }
    return Ok(rstd::move(result).unwrap());
}

auto selected_package(const Vec<String>& selected, ref<str> package) noexcept -> bool {
    return selected.iter().any([&](auto name) {
        return (*name) == package;
    });
}

auto source_for(const PreparedExternalDependencySources& sources, usize package, ref<str> name)
    -> Option<ref<PreparedPackageExternalSource>> {
    for (const auto& source : sources.sources) {
        if (source.package == package && source.name == name) {
            return Some(
                ref<PreparedPackageExternalSource>::from_raw_parts(rstd::addressof(source)));
        }
    }
    return None();
}

struct CargoBundleEntry {
    String  alias;
    String  source_identity;
    PathBuf source_root;
    PathBuf manifest;
    PathBuf manifest_path;
    String  target;
};

struct CargoFetchOutcome {
    Option<lito::tools::cargo::Provider>       provider;
    Vec<CargoBundleEntry>                      entries;
    rstd::collections::BTreeMap<String, empty> requests;
};

auto fetch_cargo_provider_dependencies(CargoFetchOutcome&                         outcome,
                                       const lito::package::ResolvedPackageGraph& graph,
                                       const Vec<String>&                         selected,
                                       const PreparedExternalDependencySources&   sources,
                                       const BuildPlatform&                       platform,
                                       const lito::tools::cargo::Configuration&   configuration,
                                       lito::tools::ToolResolver&                 resolver,
                                       const ResolvedProcessEnvironment&          environment,
                                       const Option<BuildEventSink>&              observer)
    -> CommandResult<empty> {
    auto& provider = outcome.provider;
    auto  target   = Option<String> {};
    for (usize package_index {}; package_index < graph.packages.len(); ++package_index) {
        const auto& package = graph.packages[package_index];
        if (! selected_package(selected, package.manifest.name.as_str())) continue;
        for (const auto& dependency : package.effective_cargo_dependencies()) {
            auto source = source_for(sources, package_index, dependency.recipe.source.as_str());
            if (source.is_none() || (*source)->acquired.is_none()) {
                return Err(CommandError::Message(
                    rstd::format("Cargo dependency '{}:{}' requires an external source directory",
                                 package.manifest.name.as_str(),
                                 dependency.alias.as_str())));
            }
            if (provider.is_none()) {
                auto requirement = lito::tools::external_dependency_tool_requirement(
                    lito::tools::HostToolCapability::CargoBuild,
                    package.manifest.name.as_str(),
                    dependency.alias.as_str());
                auto cargo = resolver.require(lito::tools::Tool::Cargo, requirement);
                if (cargo.is_err()) {
                    return Err(rstd::into<CommandError>(rstd::move(cargo).unwrap_err()));
                }
                auto identified = lito::tools::cargo::identify_provider(
                    rstd::move(cargo).unwrap().executable, environment);
                if (identified.is_err()) {
                    return Err(rstd::into<CommandError>(rstd::move(identified).unwrap_err()));
                }
                provider = Some(rstd::move(identified).unwrap());
            }
            if (target.is_none()) {
                auto selected_target = lito::cargo_target(*provider, platform);
                if (selected_target.is_err()) {
                    return Err(CommandError::Message(
                        rstd::format("Cargo target resolution failed: {}",
                                     rstd::move(selected_target).unwrap_err())));
                }
                target = Some(rstd::move(selected_target).unwrap());
            }
            const auto& acquired = *(*source)->acquired;
            auto        manifest = acquired.root.join(dependency.recipe.manifest_path.as_path());
            auto        key      = rstd::format(
                "{}\n{}\n{}", acquired.identity.as_str(), manifest.as_path(), target->as_str());
            if (outcome.requests.contains_key(key.as_str())) continue;
            auto fetched =
                lito::tools::cargo::fetch_dependencies(*provider,
                                                       lito::tools::cargo::FetchRequest {
                                                           .alias       = dependency.alias.clone(),
                                                           .source_root = acquired.root.clone(),
                                                           .manifest    = rstd::move(manifest),
                                                           .target      = target->clone(),
                                                           .locked      = true,
                                                           .offline     = configuration.offline,
                                                       },
                                                       environment,
                                                       cargo_observer(observer));
            if (fetched.is_err()) {
                return Err(rstd::into<CommandError>(rstd::move(fetched).unwrap_err()));
            }
            outcome.entries.push(CargoBundleEntry {
                .alias           = dependency.alias.clone(),
                .source_identity = acquired.identity.clone(),
                .source_root     = acquired.root.clone(),
                .manifest        = acquired.root.join(dependency.recipe.manifest_path.as_path()),
                .manifest_path   = dependency.recipe.manifest_path.clone(),
                .target          = target->clone(),
            });
            outcome.requests.insert(rstd::move(key), empty {});
        }
    }
    return Ok(empty {});
}

struct GitBundleEntry {
    lito::source::FetchIdentity identity;
    PathBuf                     source;
    String                      commit;
};

auto clone_archive_request(const lito::source::ArchiveSourceFetchRequest& request)
    -> lito::source::ArchiveSourceFetchRequest {
    return lito::source::ArchiveSourceFetchRequest {
        .owner  = request.owner.clone(),
        .name   = request.name.clone(),
        .url    = request.url.clone(),
        .sha256 = request.sha256.clone(),
    };
}

auto append_git_bundle_entry(Vec<GitBundleEntry>&                       entries,
                             const lito::source::ResolvedPackageSource& source)
    -> CommandResult<empty> {
    if (source.kind != lito::source::PackageSourceKind::Git) return Ok(empty {});
    auto identity = lito::source::git_fetch_identity(source.git.as_str(), source.commit.as_str());
    auto key      = rstd_try(lito::source::fetch_identity_stable_key(identity));
    for (const auto& entry : entries) {
        if (rstd_try(lito::source::fetch_identity_stable_key(entry.identity)) == key.as_str())
            return Ok(empty {});
    }
    entries.push(GitBundleEntry {
        .identity = rstd::move(identity),
        .source   = source.root_directory.clone(),
        .commit   = source.commit.clone(),
    });
    return Ok(empty {});
}

auto builtin_package_source(const lito::package::ResolvedPackageGraph& graph,
                            const lito::source::ResolvedPackageSource& source) noexcept -> bool {
    if (source.registry.is_none()) return false;
    return graph.builtin_packages.iter().any([&](auto package) {
        return package->as_str() == source.registry->release.package.name.as_str();
    });
}

auto fetch_entry_count(const lito::package::ResolvedPackageGraph&          graph,
                       const PreparedExternalDependencySources&            externals,
                       const Vec<lito::source::ArchiveSourceFetchRequest>& archive_requests,
                       usize cargo_entries) -> CommandResult<usize> {
    auto       entries = rstd::collections::BTreeMap<String, empty>::make();
    auto       bundle  = lito::source::SourceBundleLayout(PathBuf::make());
    const auto append_package_source =
        [&entries, &bundle, &graph](
            const lito::source::ResolvedPackageSource& source) -> CommandResult<empty> {
        if (source.kind == lito::source::PackageSourceKind::Git) {
            auto identity =
                lito::source::git_fetch_identity(source.git.as_str(), source.commit.as_str());
            entries.insert(
                rstd::format("git:{}", rstd_try(lito::source::fetch_identity_stable_key(identity))),
                empty {});
            return Ok(empty {});
        }
        if (builtin_package_source(graph, source)) return Ok(empty {});
        if (source.kind != lito::source::PackageSourceKind::Registry || source.registry.is_none())
            return Ok(empty {});
        entries.insert(bundle.registry_package(*source.registry).as_path().to_string_lossy(),
                       empty {});
        entries.insert(rstd_try(bundle.registry_index(source.registry->release.package))
                           .as_path()
                           .to_string_lossy(),
                       empty {});
        return Ok(empty {});
    };
    for (const auto& source : graph.sources) rstd_try(append_package_source(source));
    for (const auto& package : graph.packages) rstd_try(append_package_source(package.source));
    for (const auto& external : externals.sources) {
        if (external.acquired.is_none() || ! external.source.is_Git()) continue;
        auto identity = lito::source::acquired_git_fetch_identity(
            *external.acquired, external.source.as_Git().url.as_str());
        if (identity.is_err()) {
            return Err(
                CommandError::Message(rstd::format("cannot identify external Git source '{}': {}",
                                                   external.name.as_str(),
                                                   rstd::move(identity).unwrap_err())));
        }
        if (identity->is_none()) continue;
        entries.insert(
            rstd::format("git:{}", rstd_try(lito::source::fetch_identity_stable_key(**identity))),
            empty {});
    }
    for (const auto& archive : archive_requests) {
        auto identity =
            lito::source::archive_fetch_identity(archive.url.clone(), archive.sha256.clone());
        entries.insert(
            rstd::format("archive:{}", rstd_try(lito::source::fetch_identity_stable_key(identity))),
            empty {});
    }
    return Ok(entries.len() + cargo_entries);
}

auto registry_configuration(const config::LitoBootstrapConfig& config,
                            const lito::registry::RegistryId&  identity)
    -> Option<ref<config::NamedRegistryConfig>> {
    for (const auto& registry : *config.registries()) {
        if (registry.identity == identity) {
            return Some(
                ref<config::NamedRegistryConfig>::from_raw_parts(rstd::addressof(registry)));
        }
    }
    return None();
}

auto copy_bundle_file(ref<rstd::path::Path> source, ref<rstd::path::Path> destination)
    -> CommandResult<empty> {
    auto parent = destination.parent();
    if (parent.is_none()) return Err(CommandError::Message("source bundle path has no parent"_Str));
    auto created = rstd::fs::create_dir_all(*parent);
    if (created.is_err()) {
        return Err(CommandError::Message(rstd::format(
            "cannot create source bundle directory '{}': {}", *parent, created.unwrap_err())));
    }
    auto copied = rstd::fs::copy(source, destination);
    if (copied.is_err()) {
        return Err(
            CommandError::Message(rstd::format("cannot copy source bundle entry '{}' to '{}': {}",
                                               source,
                                               destination,
                                               copied.unwrap_err())));
    }
    return Ok(empty {});
}

auto write_bundle_file(ref<rstd::path::Path> destination, ref<str> contents)
    -> CommandResult<empty> {
    auto parent = destination.parent();
    if (parent.is_none()) return Err(CommandError::Message("source bundle path has no parent"_Str));
    auto created = rstd::fs::create_dir_all(*parent);
    if (created.is_err()) {
        return Err(CommandError::Message(rstd::format(
            "cannot create source bundle directory '{}': {}", *parent, created.unwrap_err())));
    }
    auto written = rstd::fs::write_atomic(destination, contents.as_bytes());
    if (written.is_err()) {
        return Err(CommandError::Message(rstd::format("cannot write source bundle entry '{}': {}",
                                                      destination,
                                                      rstd::move(written).unwrap_err())));
    }
    return Ok(empty {});
}

auto staging_directory(ref<rstd::path::Path> destination) -> CommandResult<PathBuf> {
    auto parent = destination.parent();
    auto name   = destination.file_name();
    if (parent.is_none() || name.is_none()) {
        return Err(
            CommandError::Message("source bundle destination must have a parent and name"_Str));
    }
    auto exists = rstd::fs::exists(destination);
    if (exists.is_err()) {
        return Err(
            CommandError::Message(rstd::format("cannot inspect source bundle destination '{}': {}",
                                               destination,
                                               exists.unwrap_err())));
    }
    if (*exists) {
        return Err(CommandError::Message(
            rstd::format("source bundle destination '{}' already exists", destination)));
    }
    auto created_parent = rstd::fs::create_dir_all(*parent);
    if (created_parent.is_err()) {
        return Err(CommandError::Message(rstd::format(
            "cannot create source bundle parent '{}': {}", *parent, created_parent.unwrap_err())));
    }
    for (usize attempt {}; attempt < usize(64); ++attempt) {
        auto path =
            PathBuf::from(*parent).join(PathBuf::from(rstd::format(".{}.lito-staging-{}-{}",
                                                                   name->to_string_lossy().as_str(),
                                                                   rstd::process::id(),
                                                                   attempt))
                                            .as_path());
        auto created = rstd::fs::create_dir(path.as_path());
        if (created.is_ok()) return Ok(rstd::move(path));
        auto error = rstd::move(created).unwrap_err();
        if (error.kind() !=
            rstd::io::error::ErrorKind { rstd::io::error::ErrorKind::AlreadyExists }) {
            return Err(CommandError::Message(rstd::format(
                "cannot create source bundle staging directory '{}': {}", path.as_path(), error)));
        }
    }
    return Err(CommandError::Message("cannot reserve source bundle staging directory"_Str));
}

struct NpmBundleEntry {
    licrypto::Sha512Digest checksum;
    PathBuf                archive;
};

auto write_source_bundle(ref<rstd::path::Path>                               destination,
                         const lito::package::ResolvedPackageGraph&          graph,
                         const PreparedExternalDependencySources&            externals,
                         const Vec<lito::source::ArchiveSourceFetchRequest>& archive_requests,
                         const Vec<lito::tools::acquisition::VerifiedFile>&  archive_files,
                         const Vec<NpmBundleEntry>&                          npm_files,
                         const CargoFetchOutcome&                            cargo,
                         bool                                                cargo_offline,
                         const Option<config::LitoBootstrapConfig>&          registries,
                         lito::tools::ToolResolver&                          resolver,
                         const ResolvedProcessEnvironment&                   environment,
                         const Option<BuildEventSink>& observer) -> CommandResult<usize> {
    auto staging = rstd_try(staging_directory(destination));
    struct StagingCleanup {
        PathBuf path;
        ~StagingCleanup() { (void)rstd::fs::remove_dir_all(path.as_path()); }
    } cleanup { staging.clone() };
    auto layout  = lito::source::SourceBundleLayout(staging.clone());
    auto entries = usize {};

    auto git_entries = Vec<GitBundleEntry>::make();
    for (const auto& source : graph.sources) rstd_try(append_git_bundle_entry(git_entries, source));
    for (const auto& package : graph.packages)
        rstd_try(append_git_bundle_entry(git_entries, package.source));
    for (const auto& external : externals.sources) {
        if (external.acquired.is_none() || ! external.source.is_Git()) continue;
        auto identity = lito::source::acquired_git_fetch_identity(
            *external.acquired, external.source.as_Git().url.as_str());
        if (identity.is_err()) {
            return Err(
                CommandError::Message(rstd::format("cannot export external Git source '{}': {}",
                                                   external.name.as_str(),
                                                   rstd::move(identity).unwrap_err())));
        }
        if (identity->is_none()) continue;
        auto duplicate = false;
        auto key       = rstd_try(lito::source::fetch_identity_stable_key(**identity));
        for (const auto& entry : git_entries) {
            if (rstd_try(lito::source::fetch_identity_stable_key(entry.identity)) == key.as_str()) {
                duplicate = true;
                break;
            }
        }
        if (! duplicate) {
            auto resolved_identity = rstd::move(identity).unwrap().unwrap();
            auto commit            = resolved_identity.as_Git().commit.clone();
            git_entries.push(GitBundleEntry {
                .identity = rstd::move(resolved_identity),
                .source   = external.acquired->root.clone(),
                .commit   = rstd::move(commit),
            });
        }
    }
    if (! git_entries.is_empty()) {
        auto resolved = resolver.require(
            lito::tools::Tool::Git,
            lito::tools::command_tool_requirement(lito::tools::HostToolCapability::GitCheckout,
                                                  "source bundle export"_str));
        if (resolved.is_err()) {
            return Err(rstd::into<CommandError>(rstd::move(resolved).unwrap_err()));
        }
        auto git = lito::tools::GitClient(resolved->executable.clone(), environment);
        for (const auto& entry : git_entries) {
            auto output  = rstd_try(layout.git(entry.identity));
            auto parent  = output.as_path().parent().unwrap();
            auto created = rstd::fs::create_dir_all(parent);
            if (created.is_err()) {
                return Err(CommandError::Message(rstd::format(
                    "cannot create Git bundle directory '{}': {}", parent, created.unwrap_err())));
            }
            auto exported = git.export_checkout(
                entry.source.as_path(), output.as_path(), entry.commit.as_str());
            if (exported.is_err()) {
                return Err(rstd::into<CommandError>(rstd::move(exported).unwrap_err()));
            }
            ++entries;
        }
    }

    auto archived = rstd::collections::BTreeMap<String, empty>::make();
    for (usize index {}; index < archive_files.len(); ++index) {
        auto identity = lito::source::archive_fetch_identity(
            archive_requests[index].url.clone(), archive_requests[index].sha256.clone());
        auto key = rstd_try(lito::source::fetch_identity_stable_key(identity));
        if (archived.contains_key(key.as_str())) continue;
        auto copied = copy_bundle_file(archive_files[index].path.as_path(),
                                       rstd_try(layout.archive(identity)).as_path());
        if (copied.is_err()) {
            return Err(rstd::move(copied).unwrap_err());
        }
        archived.insert(rstd::move(key), empty {});
        ++entries;
    }

    for (const auto& entry : npm_files) {
        auto destination_path = layout.npm_archive(entry.checksum);
        rstd_try(copy_bundle_file(entry.archive.as_path(), destination_path.as_path()));
        ++entries;
    }

    if (! cargo.entries.is_empty() && cargo.provider.is_none()) {
        return Err(CommandError::Message("Cargo source bundle provider is unavailable"_Str));
    }
    for (const auto& entry : cargo.entries) {
        auto area = rstd_try(layout.cargo(
            entry.source_identity.as_str(), entry.manifest_path.as_path(), entry.target.as_str()));
        auto vendored =
            lito::tools::cargo::vendor_dependencies(*cargo.provider,
                                                    lito::tools::cargo::VendorRequest {
                                                        .alias       = entry.alias.clone(),
                                                        .source_root = entry.source_root.clone(),
                                                        .manifest    = entry.manifest.clone(),
                                                        .destination = rstd::move(area),
                                                        .locked      = true,
                                                        .offline     = cargo_offline,
                                                    },
                                                    environment,
                                                    cargo_observer(observer));
        if (vendored.is_err()) {
            return Err(rstd::into<CommandError>(rstd::move(vendored).unwrap_err()));
        }
        auto validated = lito::tools::cargo::validate_vendor_config(vendored->config.as_path());
        if (validated.is_err()) {
            return Err(rstd::into<CommandError>(rstd::move(validated).unwrap_err()));
        }
        ++entries;
    }

    auto registry_packages = rstd::collections::BTreeMap<String, empty>::make();
    auto registry_indices  = rstd::collections::BTreeMap<String, empty>::make();
    auto registry_cache    = Option<PathBuf> {};
    for (const auto& source : graph.sources) {
        if (source.kind != lito::source::PackageSourceKind::Registry) continue;
        if (builtin_package_source(graph, source)) continue;
        if (registries.is_none() || source.registry.is_none()) {
            return Err(CommandError::Message("Registry source bundle metadata is incomplete"_Str));
        }
        const auto& pin        = *source.registry;
        auto        configured = registry_configuration(*registries, pin.release.package.registry);
        if (configured.is_none()) {
            return Err(CommandError::Message(rstd::format("Registry '{}' is not configured",
                                                          pin.release.package.registry.as_str())));
        }
        if (registry_cache.is_none()) {
            auto data = lito::system::LitoDataRoot::resolve();
            if (data.is_err()) {
                return Err(rstd::into<CommandError>(rstd::move(data).unwrap_err()));
            }
            registry_cache = Some(PathBuf::from(data->root()));
        }

        auto index_destination = rstd_try(layout.registry_index(pin.release.package));
        auto index_key         = index_destination.as_path().to_string_lossy();
        if (! registry_indices.contains_key(index_key.as_str())) {
            auto indices = lito::registry::RegistryIndexClient(
                registry_cache->clone(),
                **configured,
                lito::registry::RegistryNetworkPolicy::Offline,
                lito::registry::RegistryIndexUpdatePolicy::Reuse,
                {});
            auto record = indices.source_bundle_record(pin);
            if (record.is_err()) {
                return Err(CommandError::Message(rstd::format(
                    "cannot read Registry package index: {}", record.unwrap_err().message)));
            }
            auto written = write_bundle_file(index_destination.as_path(), record->as_str());
            if (written.is_err()) {
                return Err(rstd::move(written).unwrap_err());
            }
            registry_indices.insert(rstd::move(index_key), empty {});
            ++entries;
        }

        auto destination = layout.registry_package(pin);
        auto key         = destination.as_path().to_string_lossy();
        if (registry_packages.contains_key(key.as_str())) continue;
        auto blobs = lito::registry::RegistryBlobCache(
            registry_cache->clone(),
            (**configured).effective_endpoints()->download.clone(),
            lito::registry::RegistryNetworkPolicy::Offline,
            {});
        auto blob = blobs.acquire(pin);
        if (blob.is_err()) {
            return Err(CommandError::Message(rstd::format(
                "cannot read verified Registry package archive: {}", blob.unwrap_err().message)));
        }
        auto copied = copy_bundle_file(blob->path.as_path(), destination.as_path());
        if (copied.is_err()) {
            return Err(rstd::move(copied).unwrap_err());
        }
        registry_packages.insert(rstd::move(key), empty {});
        ++entries;
    }

    auto published = rstd::fs::rename(staging.as_path(), destination);
    if (published.is_err()) {
        return Err(CommandError::Message(rstd::format(
            "cannot publish source bundle '{}': {}", destination, published.unwrap_err())));
    }
    return Ok(entries);
}

struct FetchInputs {
    PreparedExternalDependencySources            external;
    Vec<lito::source::ArchiveSourceFetchRequest> archives;
    Vec<NpmBundleEntry>                          npm_files;
    CargoFetchOutcome                            cargo;
};

auto collect_fetch_inputs(FetchInputs&               inputs,
                          ProjectResolution&         project,
                          const BuildPlatform&       platform,
                          const FetchRequest&        request,
                          lito::tools::ToolResolver& resolver) -> CommandResult<empty> {
    auto&       selection   = project.selection;
    const auto& environment = resolver.environment();
    for (const auto& package : selection.graph.packages) {
        if (package.npm.is_empty() ||
            ! selected_package(selection.selected_package_names, package.manifest.name.as_str()))
            continue;
        for (const auto& pin : package.npm) {
            if (inputs.npm_files.iter().any([&](auto entry) {
                    return entry->checksum == pin.sha512;
                }))
                continue;
            auto file = source::cache_npm_archive(pin, resolver, environment, request.sources);
            if (file.is_err())
                return Err(CommandError::Message(rstd::format("npm '{} -> {}@{}': {}",
                                                              package.manifest.name.as_str(),
                                                              pin.name.as_str(),
                                                              pin.version.as_str(),
                                                              rstd::move(file).unwrap_err())));
            inputs.npm_files.push(NpmBundleEntry { pin.sha512.clone(), rstd::move(file->path) });
        }
    }
    auto external = prepare_external_dependency_sources(
        selection.graph,
        selection.selected_package_names,
        rstd::move(project.external_sources),
        project.cmake_build_overrides,
        resolver,
        environment,
        request.jobs,
        request.observer.is_some() ? *request.observer : BuildEventSink {});
    if (external.is_err()) {
        return Err(CommandError::Message(rstd::format("external source preparation failed: {}",
                                                      rstd::move(external).unwrap_err())));
    }
    auto prepared = rstd::move(external).unwrap();
    auto plan     = resolve_external_acquisition_plan(selection.graph, prepared, platform);
    if (plan.is_err()) {
        return Err(CommandError::Message(rstd::format("external acquisition planning failed: {}",
                                                      rstd::move(plan).unwrap_err())));
    }
    for (auto& acquisition : plan->archives) inputs.archives.push(rstd::move(acquisition.request));
    auto archives = resolve_host_build_tool_archives(
        selection.graph, selection.selected_package_names, platform.host);
    if (archives.is_err()) {
        return Err(CommandError::Message(rstd::format(
            "host build-tool acquisition planning failed: {}", rstd::move(archives).unwrap_err())));
    }
    for (auto& archive : *archives) inputs.archives.push(rstd::move(archive));
    rstd_try(fetch_cargo_provider_dependencies(inputs.cargo,
                                               selection.graph,
                                               selection.selected_package_names,
                                               prepared,
                                               platform,
                                               request.cargo,
                                               resolver,
                                               environment,
                                               request.observer));
    for (auto& source : prepared.sources) inputs.external.sources.push(rstd::move(source));
    return Ok(empty {});
}

auto fetch_dependencies(const FetchRequest& request) -> CommandResult<FetchSummary> {
    if (request.selection.root.as_path().is_empty()) {
        return Err(CommandError::Message("fetch directory is required"_Str));
    }
    if (request.jobs == usize {}) {
        return Err(CommandError::Message("fetch jobs must be greater than zero"_Str));
    }
    if (! request.sources.source_bundles.is_empty()) {
        return Err(CommandError::Message("fetch does not accept source bundle inputs"_Str));
    }
    auto environment = ResolvedProcessEnvironment::resolve(request.environment);
    if (environment.is_err()) {
        return Err(rstd::into<CommandError>(rstd::move(environment).unwrap_err()));
    }
    auto resolver =
        lito::tools::ToolResolver(*environment, request.tools.clone(), request.tool_reporter);
    auto acquisition_platform = resolve_acquisition_platform(request.configuration, *environment);
    if (acquisition_platform.is_err()) {
        return Err(rstd::into<CommandError>(rstd::move(acquisition_platform).unwrap_err()));
    }
    auto platform = rstd::move(acquisition_platform).unwrap();
    auto provider =
        AcquisitionConditionProvider { platform.platform, request.configuration, *environment };
    auto conditions = provider.conditions();
    auto resolved   = rstd_try(resolve_project(
        ProjectResolutionRequest {
            .selection = request.selection,
            .purpose   = lito::package::PackageSelectionPurpose::All,
            .sources   = request.sources,
            .lock      = request.lock,
            .locked    = request.locked,
            .platform  = Some(ProjectPlatformSelection {
                platform.platform.effective_target, conditions, None() }),
            .jobs      = request.jobs,
            .observer  = request.observer.is_some() ? *request.observer : BuildEventSink {},
            .registries =
                request.registries.is_some() ? rstd::addressof(*request.registries) : nullptr,
        },
        resolver,
        request.cmake_build_overrides));
    auto inputs     = FetchInputs {};
    if (! resolved.selection.host_package_names.is_empty()) {
        rstd_try(provider.ensure_host());
        auto host = rstd_try(resolved.for_host(provider.native->effective_target));
        rstd_try(collect_fetch_inputs(inputs, host, *provider.native, request, resolver));
    }
    rstd_try(collect_fetch_inputs(inputs, resolved, platform.platform, request, resolver));
    auto&       archive_requests     = inputs.archives;
    auto        acquisition_requests = archive_requests.iter()
                                           .map([](auto archive) {
                                        return clone_archive_request((*archive));
                                           })
                                           .collect<Vec<lito::source::ArchiveSourceFetchRequest>>();
    auto        archive_files        = rstd_try(command_source_result(
        lito::source::cache_archive_frontier(rstd::move(acquisition_requests),
                                             request.jobs,
                                             resolver,
                                             *environment,
                                             request.sources,
                                             source_observer(request.observer))));
    const auto& cargo                = inputs.cargo;
    const auto& prepared             = inputs.external;
    auto        entries              = rstd_try(fetch_entry_count(
        resolved.selection.graph, prepared, archive_requests, cargo.entries.len()));
    entries += inputs.npm_files.len();
    if (request.destination.is_SourceBundle()) {
        entries = rstd_try(write_source_bundle(request.destination.as_SourceBundle().path.as_path(),
                                               resolved.selection.graph,
                                               prepared,
                                               archive_requests,
                                               archive_files,
                                               inputs.npm_files,
                                               cargo,
                                               request.cargo.offline,
                                               request.registries,
                                               resolver,
                                               *environment,
                                               request.observer));
    }
    return Ok(FetchSummary {
        .lock = resolved.lock,
        .destination =
            request.destination.is_SourceBundle()
                ? FetchDestination::SourceBundle(request.destination.as_SourceBundle().path.clone())
                : FetchDestination::GlobalCache(),
        .entries = entries,
    });
}

} // namespace lito
