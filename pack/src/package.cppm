module;
#include <rstd/macro.hpp>

export module lito.pack:package;

import rstd;
import lito.core;
import :registry.archive;
import :blob;

using namespace rstd::prelude;
using namespace rstd::literals;
using PathBuf = rstd::path::PathBuf;

export namespace lito
{

struct PackageRegistryContext {
    lito::registry::RegistryId                   owner;
    Vec<lito::manifest::StandaloneRegistryAlias> aliases;
};

struct PackPackageRequest {
    PathBuf                                     root;
    Option<String>                              package;
    Option<PathBuf>                             output;
    Option<PathBuf>                             input_archive;
    bool                                        list {};
    PackageRegistryContext                      registry;
    lito::registry::RegistryExternalInputPolicy external_inputs {
        lito::registry::RegistryExternalInputPolicy::Reject
    };
    Vec<PathBuf> excluded_roots;
};

struct PackPackageSummary {
    lito::registry::RegistryPackageId                package;
    lito::registry::SemanticVersion                  version;
    PathBuf                                          output;
    Vec<String>                                      files;
    Vec<PathBuf>                                     directories;
    Vec<PathBuf>                                     inputs;
    Option<lito::registry::InspectedRegistryArchive> artifact;
};

auto pack_package(PackPackageRequest request) -> lito::package::PackageResult<PackPackageSummary>;

} // namespace lito

namespace
{

auto append_manifest_inputs(Vec<PathBuf>&                            inputs,
                            const lito::workspace::WorkspaceCatalog& workspace) -> void {
    const auto append = [&](ref<rstd::path::Path> path) {
        if (! inputs.iter().any([&](auto input) {
                return input->as_path() == path;
            })) {
            inputs.push(PathBuf::from(path));
        }
    };
    append(workspace.manifest_path());
    for (const auto& name : workspace.names()) {
        const auto package = workspace.package(name.as_str());
        if (package.is_some()) append((**package).manifest_path.as_path());
    }
}

auto select_publish_package(lito::workspace::WorkspaceCatalog& catalog,
                            const Option<String>&              requested)
    -> lito::package::PackageResult<lito::manifest::PackageManifest> {
    auto name = Option<String> {};
    if (requested.is_some()) {
        name = Some(requested->clone());
    } else if (catalog.names().len() == usize(1)) {
        name = Some(catalog.names()[usize {}].clone());
    } else {
        return Err(lito::package::PackageError::Message(
            "workspace package publishing requires exactly one --package"_Str));
    }
    auto package = catalog.take_package(name->as_str());
    if (package.is_none()) {
        return Err(lito::package::PackageError::Message(
            rstd::format("project has no publish package named '{}'", name->as_str())));
    }
    return Ok(rstd::move(package).unwrap());
}

} // namespace

auto lito::pack_package(PackPackageRequest request)
    -> lito::package::PackageResult<PackPackageSummary> {
    auto resolved = lito::workspace::resolve_local_project(request.root.as_path());
    if (resolved.is_err()) {
        auto package_error =
            rstd::into<lito::package::PackageError>(rstd::move(resolved).unwrap_err());
        return Err(rstd::move(package_error));
    }
    auto project = rstd::move(resolved).unwrap();
    auto inputs  = Vec<PathBuf>::make();
    append_manifest_inputs(inputs, project.primary);
    if (project.tests.is_some()) append_manifest_inputs(inputs, *project.tests);
    auto manifest = rstd_try(select_publish_package(project.primary, request.package));
    auto name     = lito::registry::RegistryPackageName::parse(manifest.name.as_str());
    if (name.is_err()) {
        return Err(lito::package::PackageError::Message(
            rstd::format("package '{}' cannot be published to a Registry: {}",
                         manifest.name.as_str(),
                         rstd::move(name).unwrap_err())));
    }
    if (manifest.version.value.is_none()) {
        return Err(
            lito::package::PackageError::Message("published package requires a version"_Str));
    }
    auto version = lito::registry::SemanticVersion::parse(manifest.version.value->as_str());
    if (version.is_err()) {
        return Err(lito::package::PackageError::Message(
            rstd::format("package version '{}' cannot be published to a Registry: {}",
                         manifest.version.value->as_str(),
                         rstd::move(version).unwrap_err())));
    }
    auto package = lito::registry::RegistryPackageId {
        .registry = request.registry.owner.clone(),
        .name     = rstd::move(name).unwrap(),
    };
    auto exact = rstd::move(version).unwrap();
    if (request.input_archive.is_some()) {
        auto path = rstd::move(request.input_archive).unwrap();
        if (path.as_path().is_relative()) path = request.root.join(path.as_path());
        auto blob = lito::registry::registry_blob_from_file(path.clone(), package);
        if (blob.is_err()) {
            return Err(lito::package::PackageError::Message(rstd::move(blob).unwrap_err().message));
        }
        auto inspected = lito::registry::PackageArchiveInspector::inspect_candidate(
            *blob, package, exact, {}, request.external_inputs);
        if (inspected.is_err()) {
            return Err(
                lito::package::PackageError::Message(rstd::move(inspected).unwrap_err().message));
        }
        return Ok(PackPackageSummary {
            .package  = rstd::move(package),
            .version  = rstd::move(exact),
            .output   = rstd::move(path),
            .artifact = Some(rstd::move(inspected).unwrap()),
        });
    }
    auto standalone = lito::manifest::serialize_standalone_package_manifest(
        manifest,
        lito::manifest::StandaloneManifestOptions {
            .owner_registry   = request.registry.owner.clone(),
            .registry_aliases = rstd::move(request.registry.aliases),
        });
    if (standalone.is_err()) {
        return Err(rstd::into<lito::package::PackageError>(rstd::move(standalone).unwrap_err()));
    }
    auto output =
        request.output.is_some()
            ? rstd::move(request.output).unwrap()
            : request.root.join(
                  PathBuf::from(rstd::format("{}-{}.tar.zst", package.name.as_str(), exact.text()))
                      .as_path());
    if (output.as_path().is_relative()) output = request.root.join(output.as_path());
    auto files = lito::manifest::PackageFileSetResolver::resolve(
        manifest,
        lito::manifest::PackagePublishPolicy {
            .excluded_roots = rstd::move(request.excluded_roots),
            .archive        = Some(output.clone()),
        });
    if (files.is_err()) {
        return Err(lito::package::PackageError::Message(rstd::move(files).unwrap_err().message));
    }
    auto paths       = files->paths();
    auto directories = as<Clone>(files->directories()).clone();
    for (const auto& input : files->inputs()) {
        if (input.as_path() != manifest.manifest_path.as_path()) inputs.push(input.clone());
    }
    for (const auto& directory : directories) inputs.push(directory.clone());
    if (request.list) {
        return Ok(PackPackageSummary {
            .package     = rstd::move(package),
            .version     = rstd::move(exact),
            .output      = rstd::move(output),
            .files       = rstd::move(paths),
            .directories = rstd::move(directories),
            .inputs      = rstd::move(inputs),
        });
    }
    auto built = lito::registry::PackageArchiveBuilder::build(
        *files, *standalone, package, exact, output.clone(), {}, request.external_inputs);
    if (built.is_err()) {
        return Err(lito::package::PackageError::Message(rstd::move(built).unwrap_err().message));
    }
    return Ok(PackPackageSummary {
        .package     = rstd::move(package),
        .version     = rstd::move(exact),
        .output      = rstd::move(output),
        .files       = rstd::move(paths),
        .directories = rstd::move(directories),
        .inputs      = rstd::move(inputs),
        .artifact    = Some(rstd::move(built).unwrap()),
    });
}
