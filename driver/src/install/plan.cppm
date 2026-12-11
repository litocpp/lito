module;
#include <rstd/enum.hpp>

export module lito.driver:install.plan;

import rstd;
import lito.core;
import :install.error;
import :install.entry;
import :install.store.model;
import :install.materialize_error;
import :install.recipe;
import :install.package;
import :install.path;
import :build.artifact;
import :build.error;
import :build.event;
import :build.layout;
import :build.product;
import :dependency.preparation;
import :dependency.cmake;
import lito.cpp;
import lito.system;
import lito.toolchain;
import :install.source;

using namespace rstd::prelude;
using namespace rstd::literals;

export namespace lito
{

struct InstallPlan {
    Vec<InstallPackageRecord> packages;
};

} // namespace lito

namespace lito
{

auto source_file(const InstallRecipe& recipe, ref<rstd::path::Path> relative)
    -> InstallMaterializeResult<PathBuf> {
    auto requested = recipe.root.join(relative);
    auto metadata  = rstd::fs::symlink_metadata(requested.as_path());
    if (metadata.is_err()) {
        return Err(
            InstallMaterializeError::Message(rstd::format("cannot inspect package file '{}': {}",
                                                          requested.as_path(),
                                                          rstd::move(metadata).unwrap_err())));
    }
    if (! metadata->is_file() || metadata->is_symlink()) {
        return Err(InstallMaterializeError::Message(rstd::format(
            "package file '{}' is not a regular non-symlink file", requested.as_path())));
    }
    auto canonical = rstd::fs::canonicalize(requested.as_path());
    if (canonical.is_err()) {
        return Err(
            InstallMaterializeError::Message(rstd::format("cannot resolve package file '{}': {}",
                                                          requested.as_path(),
                                                          rstd::move(canonical).unwrap_err())));
    }
    if (canonical->as_path().strip_prefix(recipe.root.as_path()).is_none()) {
        return Err(InstallMaterializeError::Message(
            rstd::format("package file '{}' escapes package root", requested.as_path())));
    }
    return Ok(rstd::move(canonical).unwrap());
}

auto append_entry(Vec<InstallEntry>& entries, InstallEntry entry)
    -> InstallMaterializeResult<empty> {
    for (const auto& prior : entries) {
        if (prior.relative_destination.as_path() == entry.relative_destination.as_path()) {
            return Err(InstallMaterializeError::Message(
                rstd::format("install destination '{}' is declared more than once",
                             entry.relative_destination.as_path())));
        }
    }
    entries.push(rstd::move(entry));
    return Ok(empty {});
}

auto requested_install_link(const InstallBuildRequirements&       requirements,
                            const lito::package::PackageTargetId& target)
    -> InstallMaterializeResult<const RequestedArtifactLinkVariant*> {
    const RequestedArtifactLinkVariant* expected = nullptr;
    for (const auto& variant : requirements.artifact_link_variants) {
        if (variant.target != target) continue;
        if (expected != nullptr) {
            return Err(InstallMaterializeError::Message(
                rstd::format("install requirements repeat link variant for '{}'",
                             lito::package::package_target_id_text(target))));
        }
        expected = rstd::addressof(variant);
    }
    return Ok(expected);
}

auto artifact_for(const CompletedBuildProduct&          product,
                  const InstallBuildRequirements&       requirements,
                  const lito::package::PackageTargetId& target,
                  bool                                  require_installable = true,
                  bool match_link = true) -> InstallMaterializeResult<const BuiltArtifact*> {
    auto                 expected = rstd_try(requested_install_link(requirements, target));
    const BuiltArtifact* result   = nullptr;
    auto                 has_incompatible_link = false;
    for (const auto& artifact : product.artifacts) {
        if (artifact.target != target) continue;
        const auto matches_link =
            expected == nullptr
                ? artifact.install_link.is_none() &&
                      (! require_installable || ! artifact.has_build_runpath)
                : artifact.install_link.is_some() &&
                      artifact.install_link->identity == expected->policy.identity.as_str();
        if (match_link && ! matches_link) {
            has_incompatible_link = true;
            continue;
        }
        if (result != nullptr) {
            return Err(InstallMaterializeError::Message(
                rstd::format("build returned duplicate artifact for '{}'",
                             lito::package::package_target_id_text(target))));
        }
        result = rstd::addressof(artifact);
    }
    const auto expected_kind = target.kind == lito::package::PackageTargetKind::Binary
                                   ? cpp::ArtifactKind::Executable
                                   : cpp::ArtifactKind::SharedLibrary;
    if (result == nullptr || (require_installable && result->kind != expected_kind)) {
        if (require_installable && has_incompatible_link)
            return Err(InstallMaterializeError::Message(rstd::format(
                "build did not return an artifact with the required install link policy for "
                "'{}'; run 'lito install' without --no-build",
                lito::package::package_target_id_text(target))));
        return Err(InstallMaterializeError::Message(
            rstd::format("build did not return the installable artifact for '{}'",
                         lito::package::package_target_id_text(target))));
    }
    return Ok(result);
}

auto recipe_for_owner(const Vec<InstallRecipe>& recipes, ref<str> owner) -> Option<usize> {
    for (usize index {}; index < recipes.len(); ++index)
        if (recipes[index].owner == owner) return Some(index);
    return None();
}

auto recipe_artifact(const InstallRecipe& recipe, const lito::package::PackageTargetId& target)
    -> const InstallArtifactRecipe* {
    for (const auto& artifact : recipe.artifacts)
        if (artifact.target == target) return rstd::addressof(artifact);
    return nullptr;
}

auto native_owner(const Vec<NativeInstallOwner>& owners, ref<str> name)
    -> const NativeInstallOwner* {
    for (const auto& owner : owners)
        if (owner.name == name) return rstd::addressof(owner);
    return nullptr;
}

auto record_native_runtime_package(InstallRecipe& recipe, const NativeInstallOwner& owner)
    -> InstallResult<empty> {
    for (const auto& dependency : recipe.runtime_dependencies) {
        if (dependency.name != owner.name.as_str()) continue;
        if (dependency.source_identity != owner.source_identity.as_str()) {
            return Err(InstallError::Message(rstd::format(
                "install runtime dependency '{}' has conflicting sources", owner.name.as_str())));
        }
        return Ok(empty {});
    }
    recipe.runtime_dependencies.push(InstallRuntimeDependency {
        .name            = owner.name.clone(),
        .source_identity = owner.source_identity.clone(),
    });
    return Ok(empty {});
}

auto native_library_destination_is_reachable(lito::artifact::Format format,
                                             ref<rstd::path::Path>  consumer,
                                             ref<rstd::path::Path>  library) -> bool {
    const auto empty_path      = PathBuf::make();
    auto       consumer_parent = consumer.parent();
    auto       library_parent  = library.parent();
    auto       relative        = rstd::path::lexically_relative(
        consumer_parent.is_some() ? *consumer_parent : empty_path.as_path(),
        library_parent.is_some() ? *library_parent : empty_path.as_path());
    if (relative.is_none()) return false;
    if (format == lito::artifact::Format::PeCoff)
        return relative->as_path() == PathBuf::from("."_str).as_path();
    for (auto path : lito::link::mach_o_loader_relative_paths())
        if (relative->as_path() == PathBuf::from(path).as_path()) return true;
    return false;
}

auto add_native_library_to_recipe(Vec<InstallRecipe>&       recipes,
                                  const NativeInstallOwner& owner,
                                  const BuiltArtifact&      library,
                                  ref<rstd::path::Path>     name) -> InstallResult<usize> {
    auto index = recipe_for_owner(recipes, owner.name.as_str());
    if (owner.has_recipe) {
        return Err(InstallError::Message(rstd::format(
            "install recipe for '{}' must select native runtime library '{}'; select that "
            "package for installation or declare it as a runtime dependency",
            owner.name.as_str(),
            lito::package::package_target_id_text(library.target))));
    }
    if (index.is_none()) {
        if (owner.version.is_none()) {
            return Err(InstallError::Message(rstd::format(
                "native runtime package '{}' has no installable version", owner.name.as_str())));
        }
        index = Some(recipes.len());
        recipes.push(InstallRecipe {
            .owner   = owner.name.clone(),
            .version = owner.version->clone(),
            .root    = owner.root.clone(),
            .source  = owner.source.clone(),
        });
    }
    auto destination = default_native_library_destination(library.format, name);
    if (destination.is_none()) {
        return Err(InstallError::Message(
            rstd::format("runtime library '{}' has an unsupported native format",
                         lito::package::package_target_id_text(library.target))));
    }
    recipes[*index].artifacts.push(InstallArtifactRecipe {
        .target      = library.target.clone(),
        .destination = rstd::move(destination).unwrap(),
    });
    return Ok(*index);
}

auto runpath_text(const Vec<String>& paths) -> String {
    auto text = String::make();
    for (auto index = usize {}; index < paths.len(); ++index) {
        if (index != usize {}) text.push_str(":"_str);
        text.push_str(paths[index].as_str());
    }
    return text;
}

auto edit_install_runpath(ref<rstd::path::Path> source,
                          ref<rstd::path::Path> output,
                          const Vec<String>&    recorded,
                          const Vec<String>&    paths) -> InstallResult<Option<ref<str>>> {
    if (paths.is_empty()) return Ok(Some("install policy removes DT_RUNPATH"_str));
    if (recorded.is_empty()) return Ok(Some("build artifact has no recorded DT_RUNPATH"_str));

    auto bytes = rstd::fs::read(source);
    if (bytes.is_err())
        return Err(InstallError::Message(rstd::format(
            "cannot read ELF artifact '{}': {}", source, rstd::move(bytes).unwrap_err())));

    auto expected = runpath_text(recorded);
    auto desired  = runpath_text(paths);
    auto declined = lito::artifact::replace_elf_runpath(
        bytes->as_mut_slice().as_mut_ref(), expected.as_str(), desired.as_str());
    if (declined.is_some()) return Ok(declined);

    auto metadata = rstd::fs::metadata(source);
    if (metadata.is_err())
        return Err(InstallError::Message(rstd::format(
            "cannot read ELF artifact permissions '{}': {}", source, metadata.unwrap_err())));
    auto written = rstd::fs::write(output, bytes->as_slice());
    if (written.is_err())
        return Err(InstallError::Message(rstd::format(
            "cannot write ELF install variant '{}': {}", output, written.unwrap_err())));
    auto permissions = rstd::fs::set_permissions(output, metadata->permissions());
    if (permissions.is_err())
        return Err(InstallError::Message(
            rstd::format("cannot set ELF install variant permissions '{}': {}",
                         output,
                         permissions.unwrap_err())));
    return Ok(None());
}

auto prepare_install_artifact(CompletedBuildProduct&                          product,
                              BuiltArtifact&                                  artifact,
                              const RequestedArtifactLinkVariant*             requested,
                              const BuildOutputLock&                          output_lock,
                              const lito::system::ResolvedProcessEnvironment& environment,
                              const Option<BuildEventSink>& observer) -> InstallResult<empty> {
    auto target = lito::package::package_target_id_text(artifact.target);
    if (artifact.format != lito::artifact::Format::Elf || artifact.elf_link.is_none()) {
        return Err(InstallError::Message(rstd::format(
            "'{}' requires a different install RUNPATH but has no recorded ELF link invocation; "
            "run 'lito build' with this version of Lito or install without --no-build",
            target.as_str())));
    }
    const auto& recorded = *artifact.elf_link;
    auto        paths    = recorded.configured_runpath.clone();
    auto        reason   = "install layout requires removing build-only RUNPATH"_str;
    if (requested != nullptr) {
        paths.clear();
        if (requested->policy.profile_runpath.is_some()) {
            paths  = requested->policy.profile_runpath->paths().clone();
            reason = "install profile requests a different RUNPATH"_str;
        } else {
            for (const auto& path : requested->policy.runtime_search.paths)
                paths.push(lito::link::origin_relative_runtime_search_path(path));
            reason = "install recipe requests a different RUNPATH"_str;
        }
    } else if (artifact.install_link.is_some()) {
        reason = "install policy reverted to the configured linker paths"_str;
    }

    if (paths != recorded.runpath) {
        auto name     = artifact.primary.path.as_path().file_name();
        auto filename = name.is_some() ? name->to_str() : Option<ref<str>> {};
        if (filename.is_none())
            return Err(InstallError::Message("recorded ELF artifact has no UTF-8 filename"_Str));

        auto identity = rstd::format(
            "lito-install-runpath-v1\n{}\n{}\n", product.generation.as_str(), target.as_str());
        if (requested != nullptr) identity.push_str(requested->policy.identity.as_str());
        for (const auto& path : paths)
            identity.push_str(rstd::format("{}:{}\n", path.len(), path.as_str()).as_str());
        auto layout      = BuildLayout::resolve(product.build_directory.as_path(),
                                                product.build_directory.as_path(),
                                                product.profile.as_str());
        auto destination = layout.install_artifact(artifact.target, *filename, identity.as_str());
        if (destination.is_err())
            return Err(
                InstallError::Build(BuildError::Layout(rstd::move(destination).unwrap_err())));
        auto checked = output_lock.check_output(destination->as_path());
        if (checked.is_err())
            return Err(InstallError::Build(BuildError::Layout(rstd::move(checked).unwrap_err())));

        auto scratch =
            rstd::fs::TempDir::make_in(product.build_directory.as_path(), "install-link"_str);
        if (scratch.is_err())
            return Err(InstallError::Message(
                rstd::format("cannot create install link temporary directory: {}",
                             rstd::move(scratch).unwrap_err())));
        auto output = PathBuf::from(scratch->path()).join(PathBuf::from(*filename).as_path());
        auto notify = [&](BuildEventKind kind, ref<str> detail) {
            if (observer.is_none() || observer->notify == nullptr) return;
            observer->notify(observer->context,
                             BuildEvent {
                                 .kind   = kind,
                                 .target = target.as_str(),
                                 .path   = destination->as_path(),
                                 .detail = detail,
                             });
        };
        auto declined = rstd_try(edit_install_runpath(
            artifact.primary.path.as_path(), output.as_path(), recorded.runpath, paths));
        if (declined.is_some()) {
            auto detail = rstd::format("{}. RUNPATH edit skipped ({})", reason, *declined);
            notify(BuildEventKind::Relink, detail.as_str());
            rstd_try(validate_recorded_elf_link_inputs(product, recorded));
            auto linked =
                execute_clang_link(recorded.invocation, output.as_path(), paths, environment);
            if (linked.is_err())
                return Err(
                    InstallError::Build(rstd::into<BuildError>(rstd::move(linked).unwrap_err())));
            if (recorded.stripper.is_some()) {
                auto stripper = LlvmStrip(recorded.stripper->clone(), environment);
                auto stripped =
                    stripper.strip_in_place(output.as_path(),
                                            recorded.strip,
                                            recorded.invocation.working_directory.as_path());
                if (stripped.is_err())
                    return Err(InstallError::Build(
                        rstd::into<BuildError>(rstd::move(stripped).unwrap_err())));
            }
        }
        auto parent = rstd::fs::create_dir_all(*destination->as_path().parent());
        if (parent.is_err())
            return Err(InstallError::Message(
                rstd::format("cannot create install link output directory: {}",
                             rstd::move(parent).unwrap_err())));
        auto renamed = rstd::fs::rename(output.as_path(), destination->as_path());
        if (renamed.is_err())
            return Err(InstallError::Message(rstd::format("cannot publish ELF install variant: {}",
                                                          rstd::move(renamed).unwrap_err())));
        rstd_try(record_install_variant_file(product, destination->as_path()));
        if (declined.is_none()) notify(BuildEventKind::Runpath, reason);
        artifact.primary.path = rstd::move(destination).unwrap();
        artifact.link_identity.push_str(identity.as_str());
    }
    artifact.install_link      = requested != nullptr ? Some(requested->policy.clone()) : None();
    artifact.has_build_runpath = false;
    return Ok(empty {});
}

auto relative_text(ref<rstd::path::Path> destination, ref<rstd::path::Path> base) -> String {
    if (base.is_empty()) return destination.to_string_lossy();
    auto relative = rstd::path::lexically_relative(base, destination);
    return relative.is_some() ? relative->as_path().to_string_lossy()
                              : destination.to_string_lossy();
}

auto install_path_less(ref<rstd::path::Path> left, ref<rstd::path::Path> right) -> bool {
    return left.to_string_lossy() < right.to_string_lossy();
}

auto sort_entries(Vec<InstallEntry>& entries) -> void {
    rstd::slice_::sort_unstable_by(entries.as_mut_slice().as_mut_ref(),
                                   [](const InstallEntry& left, const InstallEntry& right) {
                                       return install_path_less(
                                           left.relative_destination.as_path(),
                                           right.relative_destination.as_path());
                                   });
}

auto validate_product_file(const CompletedBuildProduct& product,
                           ref<rstd::path::Path>        path,
                           ref<str> context) -> InstallMaterializeResult<empty> {
    auto validated = validate_completed_build_product_file(product, path, context);
    if (validated.is_err()) {
        return Err(InstallMaterializeError::Message(rstd::format(
            "cannot use completed build product: {}", rstd::move(validated).unwrap_err())));
    }
    return Ok(empty {});
}

auto pkg_config_path_value(ref<rstd::path::Path> path, ref<str> context)
    -> InstallMaterializeResult<String> {
    auto value = path.to_string_lossy();
    for (auto byte : value.as_str().as_bytes()) {
        if (byte == u8('\n') || byte == u8('\r')) {
            return Err(InstallMaterializeError::Message(
                rstd::format("{} '{}' contains a line break", context, path)));
        }
    }
    return Ok(rstd::move(value));
}

auto pkg_config_variable_path(ref<rstd::path::Path> path) -> InstallMaterializeResult<String> {
    auto result = "${prefix}"_Str;
    if (path.is_empty()) return Ok(rstd::move(result));
    result.push_ascii('/');
    result.push_str(rstd_try(pkg_config_path_value(path, "pkg-config install path"_str)).as_str());
    return Ok(rstd::move(result));
}

auto pkg_config_prefix(ref<rstd::path::Path> destination) -> String {
    auto result = "${pcfiledir}"_Str;
    auto parent = destination.parent();
    if (parent.is_none()) return result;
    for (auto component : parent->components()) {
        if (! component.is_normal()) continue;
        result.push_str("/.."_str);
    }
    return result;
}

auto append_pkg_config_requirements(String& output, ref<str> field, const Vec<String>& requirements)
    -> void {
    if (requirements.is_empty()) return;
    output.push_str(field);
    output.push_str(": "_str);
    for (usize index {}; index < requirements.len(); ++index) {
        if (index != usize {}) output.push_str(", "_str);
        output.push_str(requirements[index].as_str());
    }
    output.push_ascii('\n');
}

auto render_pkg_config(const ResolvedInstallPkgConfigFile& file, ref<str> version)
    -> InstallMaterializeResult<Vec<u8>> {
    auto output = "prefix="_Str;
    output.push_str(pkg_config_prefix(file.destination.as_path()).as_str());
    output.push_str("\nlibdir="_str);
    auto library_directory = rstd_try(pkg_config_variable_path(file.library_directory.as_path()));
    output.push_str(library_directory.as_str());
    if (file.include_directory.is_some()) {
        output.push_str("\nincludedir="_str);
        auto include_directory =
            rstd_try(pkg_config_variable_path(file.include_directory->as_path()));
        output.push_str(include_directory.as_str());
    }
    output.push_str("\n\nName: "_str);
    output.push_str(file.name.as_str());
    output.push_str("\nDescription: "_str);
    output.push_str(file.description.as_str());
    output.push_str("\nVersion: "_str);
    output.push_str(version);
    output.push_ascii('\n');
    append_pkg_config_requirements(output, "Requires"_str, file.public_dependencies);
    append_pkg_config_requirements(output, "Requires.private"_str, file.private_dependencies);
    output.push_str("Libs: -L${libdir} -l"_str);
    output.push_str(file.library_name.as_str());
    output.push_ascii('\n');
    if (file.include_directory.is_some()) output.push_str("Cflags: -I${includedir}\n"_str);
    auto bytes = Vec<u8>::with_capacity(output.len());
    for (auto byte : output.as_str().as_bytes()) bytes.push(rstd::move(byte));
    return Ok(rstd::move(bytes));
}

} // namespace lito

export namespace lito
{

auto complete_native_install_recipes(Vec<InstallRecipe>&             recipes,
                                     const Vec<NativeInstallOwner>&  owners,
                                     const InstallBuildRequirements& requirements,
                                     const CompletedBuildProduct& product) -> InstallResult<empty> {
    if (owners.is_empty()) return Ok(empty {});

    struct PendingArtifact {
        usize recipe;
        usize entry;
    };
    auto pending = Vec<PendingArtifact>::make();
    for (usize recipe {}; recipe < recipes.len(); ++recipe)
        for (usize entry {}; entry < recipes[recipe].artifacts.len(); ++entry)
            pending.push(PendingArtifact { recipe, entry });

    for (usize index {}; index < pending.len(); ++index) {
        const auto  current   = pending[index];
        const auto& requested = recipes[current.recipe].artifacts[current.entry];
        const auto* artifact  = rstd_try(artifact_for(product, requirements, requested.target));
        if (default_native_library_directory(artifact->format).is_none()) continue;
        auto destination = requested.destination.clone();
        if (artifact->kind == cpp::ArtifactKind::SharedLibrary) {
            if (artifact->primary.path.as_path().file_name() != destination.as_path().file_name()) {
                return Err(InstallError::Message(rstd::format(
                    "native library '{}' must keep its file name when installed as '{}'",
                    artifact->primary.path.as_path(),
                    destination.as_path())));
            }
            recipes[current.recipe].shared_native_prefix = true;
        }
        for (const auto& dependency : artifact->native_runtime_dependencies) {
            const auto* library = rstd_try(artifact_for(product, requirements, dependency));
            auto        name    = library->primary.path.as_path().file_name();
            if (library->kind != cpp::ArtifactKind::SharedLibrary ||
                library->format != artifact->format || name.is_none()) {
                return Err(InstallError::Message(rstd::format(
                    "native runtime dependency '{}' is not a compatible shared library",
                    lito::package::package_target_id_text(dependency))));
            }
            const auto* owner = native_owner(owners, dependency.package.as_str());
            if (owner == nullptr) {
                return Err(InstallError::Message(
                    rstd::format("cannot resolve install owner for native runtime library '{}'",
                                 lito::package::package_target_id_text(dependency))));
            }
            auto        provider = recipe_for_owner(recipes, owner->name.as_str());
            const auto* installed =
                provider.is_some() ? recipe_artifact(recipes[*provider], dependency) : nullptr;
            if (installed == nullptr) {
                provider =
                    Some(rstd_try(add_native_library_to_recipe(recipes, *owner, *library, *name)));
                const auto added = recipes[*provider].artifacts.len() - usize(1);
                pending.push(PendingArtifact { *provider, added });
                installed = rstd::addressof(recipes[*provider].artifacts[added]);
            }
            if (! native_library_destination_is_reachable(
                    artifact->format, destination.as_path(), installed->destination.as_path())) {
                return Err(InstallError::Message(
                    rstd::format("installed '{}' cannot load native library '{}' from '{}'",
                                 destination.as_path(),
                                 *name,
                                 installed->destination.as_path())));
            }
            recipes[current.recipe].shared_native_prefix = true;
            if (*provider != current.recipe) {
                rstd_try(record_native_runtime_package(recipes[current.recipe], *owner));
            }
        }
    }
    return Ok(empty {});
}

auto prepare_completed_install_artifacts(
    CompletedBuildProduct&                          product,
    const Vec<InstallRecipe>&                       recipes,
    const InstallBuildRequirements&                 requirements,
    const BuildOutputLock&                          output_lock,
    const lito::system::ResolvedProcessEnvironment& environment,
    const Option<BuildEventSink>&                   observer) -> InstallResult<empty> {
    for (const auto& recipe : recipes) {
        for (const auto& entry : recipe.artifacts) {
            if (artifact_for(product, requirements, entry.target).is_ok()) continue;
            auto original =
                rstd_try(artifact_for(product, requirements, entry.target, true, false));
            auto requested = rstd_try(requested_install_link(requirements, entry.target));
            rstd_try(validate_completed_build_product_file(
                product, original->primary.path.as_path(), "completed build artifact"_str));
            for (auto& artifact : product.artifacts) {
                if (rstd::addressof(artifact) != original) continue;
                rstd_try(prepare_install_artifact(
                    product, artifact, requested, output_lock, environment, observer));
                break;
            }
        }
    }
    return Ok(empty {});
}

auto materialize_install_plan(Vec<InstallRecipe>              recipes,
                              const InstallBuildRequirements& requirements,
                              const CompletedBuildProduct&    product,
                              ref<str>                        profile,
                              ref<str> target) -> InstallMaterializeResult<InstallPlan> {
    auto plan = InstallPlan {};
    for (auto& recipe : recipes) {
        auto entries = Vec<InstallEntry>::make();
        for (const auto& file : recipe.files) {
            auto source = rstd_try(source_file(recipe, file.source.as_path()));
            rstd_try(append_entry(entries,
                                  InstallEntry {
                                      .origin = InstallEntryOrigin::PackageFile(
                                          recipe.owner.clone(), file.source.clone()),
                                      .payload = InstallEntryPayload::CopyFile(rstd::move(source)),
                                      .relative_destination = file.destination.clone(),
                                  }));
        }
        for (const auto& generated : recipe.generated_files) {
            auto built   = rstd_try(artifact_for(product, requirements, generated.target, false));
            auto matched = false;
            for (const auto& file : built->companions) {
                if (file.role != ArtifactFileRole::Metadata ||
                    file.generated_path.as_path().is_empty())
                    continue;
                auto relative =
                    file.generated_path.as_path().strip_prefix(generated.source.as_path());
                if (relative.is_none() || relative->is_empty()) continue;
                rstd_try(
                    validate_product_file(product, file.path.as_path(), "generated metadata"_str));
                rstd_try(
                    append_entry(entries,
                                 InstallEntry {
                                     .origin = InstallEntryOrigin::GeneratedFile(
                                         generated.target.clone(), file.generated_path.clone()),
                                     .payload = InstallEntryPayload::CopyFile(file.path.clone()),
                                     .relative_destination = generated.destination.join(*relative),
                                 }));
                matched = true;
            }
            if (! matched) {
                return Err(InstallMaterializeError::Message(
                    rstd::format("target '{}' has no generated metadata under '{}'",
                                 lito::package::package_target_id_text(generated.target),
                                 generated.source.as_path())));
            }
        }
        for (const auto& artifact : recipe.artifacts) {
            auto built = rstd_try(artifact_for(product, requirements, artifact.target));
            rstd_try(validate_product_file(
                product, built->primary.path.as_path(), "completed build artifact"_str));
            auto production = Option<InstallLinkProduction> {};
            if (built->install_link.is_some()) {
                production = Some(InstallLinkProduction {
                    .variant_identity = built->install_link->identity.clone(),
                    .link_identity    = built->link_identity.clone(),
                    .runtime_search   = built->install_link->runtime_search.clone(),
                    .profile_runpath  = as<Clone>(built->install_link->profile_runpath).clone(),
                });
            }
            rstd_try(append_entry(
                entries,
                InstallEntry {
                    .origin          = InstallEntryOrigin::BuildArtifact(artifact.target.clone()),
                    .payload         = InstallEntryPayload::CopyFile(built->primary.path.clone()),
                    .link_production = rstd::move(production),
                    .relative_destination = artifact.destination.clone(),
                }));
            auto destination_parent = artifact.destination.as_path().parent();
            for (const auto& file : built->companions) {
                if (! file.publish) continue;
                rstd_try(validate_product_file(
                    product, file.path.as_path(), "completed build artifact companion"_str));
                auto name = file.path.as_path().file_name();
                if (name.is_none()) {
                    return Err(InstallMaterializeError::Message(rstd::format(
                        "artifact companion '{}' has no file name", file.path.as_path())));
                }
                auto destination = destination_parent.is_some()
                                       ? PathBuf::from(*destination_parent).join(*name)
                                       : PathBuf::from(*name);
                rstd_try(append_entry(
                    entries,
                    InstallEntry {
                        .origin  = InstallEntryOrigin::BuildArtifact(artifact.target.clone()),
                        .payload = InstallEntryPayload::CopyFile(file.path.clone()),
                        .relative_destination = rstd::move(destination),
                    }));
            }
        }
        for (const auto& requested : recipe.target_runtimes) {
            const BuiltTargetRuntime* resolved = nullptr;
            for (const auto& runtime : product.target_runtimes) {
                if (runtime.name != requested.name.as_str()) continue;
                if (resolved != nullptr) {
                    return Err(InstallMaterializeError::Message(rstd::format(
                        "build returned duplicate target runtime '{}'", requested.name)));
                }
                resolved = rstd::addressof(runtime);
            }
            if (resolved == nullptr) {
                return Err(InstallMaterializeError::Message(
                    rstd::format("build did not return target runtime '{}'", requested.name)));
            }
            rstd_try(validate_product_file(
                product, resolved->path.as_path(), "completed build target runtime"_str));
            rstd_try(
                append_entry(entries,
                             InstallEntry {
                                 .origin = InstallEntryOrigin::TargetRuntime(
                                     resolved->name.clone(), resolved->identity.clone()),
                                 .payload = InstallEntryPayload::CopyFile(resolved->path.clone()),
                                 .relative_destination = requested.destination.clone(),
                             }));
        }
        for (const auto& requested : recipe.external_assets) {
            auto set = product.external_assets.resolve(requested.dependency.as_str(),
                                                       requested.set.as_str());
            if (set.is_err()) {
                return Err(InstallMaterializeError::Message(rstd::move(set).unwrap_err()));
            }
            const auto* resolved_set = *set;
            if (resolved_set->disposition == ExternalAssetDisposition::Provided) continue;
            auto strip_matches = Vec<usize>::make();
            if (requested.strip.is_some()) {
                strip_matches.reserve(requested.strip->files.len());
                for (usize index {}; index < requested.strip->files.len(); ++index) {
                    strip_matches.push(usize {});
                }
            }
            for (const auto& asset : resolved_set->entries) {
                if (resolved_set->disposition == ExternalAssetDisposition::Materialized) {
                    rstd_try(validate_product_file(
                        product, asset.source.as_path(), "completed build external asset"_str));
                }
                auto destination = requested.destination.join(asset.logical_path.as_path());
                auto transforms  = Vec<InstallEntryTransform>::make();
                if (requested.strip.is_some()) {
                    for (usize index {}; index < requested.strip->files.len(); ++index) {
                        if (requested.strip->files[index].as_path() != asset.logical_path.as_path())
                            continue;
                        ++strip_matches[index];
                        transforms.push(InstallEntryTransform::Strip(requested.strip->mode));
                    }
                }
                rstd_try(append_entry(
                    entries,
                    InstallEntry {
                        .origin  = InstallEntryOrigin::ExternalAsset(requested.dependency.clone(),
                                                                     requested.set.clone(),
                                                                     asset.logical_path.clone()),
                        .payload = InstallEntryPayload::CopyFile(asset.source.clone()),
                        .transforms           = rstd::move(transforms),
                        .relative_destination = rstd::move(destination),
                    }));
            }
            if (requested.strip.is_some()) {
                for (usize index {}; index < strip_matches.len(); ++index) {
                    if (strip_matches[index] == usize(1)) continue;
                    return Err(InstallMaterializeError::Message(rstd::format(
                        "external asset strip path '{}:{}:{}' matched {} catalog entries",
                        requested.dependency.as_str(),
                        requested.set.as_str(),
                        requested.strip->files[index].as_path(),
                        strip_matches[index])));
                }
            }
        }
        for (const auto& configured : recipe.templates) {
            auto input    = rstd_try(source_file(recipe, configured.input.as_path()));
            auto contents = rstd::fs::read_to_string(input.as_path());
            if (contents.is_err()) {
                return Err(InstallMaterializeError::Message(
                    rstd::format("cannot read install template '{}': {}",
                                 input.as_path(),
                                 rstd::move(contents).unwrap_err())));
            }
            auto rendered =
                render_configure_template(contents->as_str(), configured.values, input.as_path());
            if (rendered.is_err()) {
                return Err(InstallMaterializeError::Message(
                    rstd::format("cannot render install template '{}': {}",
                                 input.as_path(),
                                 rstd::move(rendered).unwrap_err())));
            }
            auto bytes = Vec<u8>::with_capacity(rendered->len());
            for (auto byte : rendered->as_str().as_bytes()) bytes.push(rstd::move(byte));
            rstd_try(append_entry(
                entries,
                InstallEntry {
                    .origin  = InstallEntryOrigin::Template(configured.input.clone()),
                    .payload = InstallEntryPayload::Bytes(rstd::move(bytes), u32(0644)),
                    .relative_destination = configured.destination.clone(),
                }));
        }
        for (const auto& pkg_config : requirements.pkg_config) {
            if (pkg_config.owner != recipe.owner.as_str()) continue;
            rstd_try(append_entry(
                entries,
                InstallEntry {
                    .origin  = InstallEntryOrigin::PkgConfig(pkg_config.target.clone(),
                                                             pkg_config.module.clone()),
                    .payload = InstallEntryPayload::Bytes(
                        rstd_try(render_pkg_config(pkg_config, recipe.version.as_str())),
                        u32(0644)),
                    .relative_destination = pkg_config.destination.clone(),
                }));
        }
        sort_entries(entries);
        for (const auto& inventory : recipe.inventories) {
            auto text = String::make();
            for (const auto& entry : entries) {
                text.push_str(relative_text(entry.relative_destination.as_path(),
                                            inventory.relative_to.as_path())
                                  .as_str());
                text.push_ascii('\n');
            }
            auto bytes = Vec<u8>::with_capacity(text.len());
            for (auto byte : text.as_str().as_bytes()) bytes.push(rstd::move(byte));
            rstd_try(append_entry(
                entries,
                InstallEntry {
                    .origin  = InstallEntryOrigin::Inventory(),
                    .payload = InstallEntryPayload::Bytes(rstd::move(bytes), u32(0644)),
                    .relative_destination = inventory.destination.clone(),
                }));
        }
        sort_entries(entries);
        auto provenance = install_source_provenance(recipe.source);
        if (provenance.is_err()) {
            return Err(InstallMaterializeError::Message(
                rstd::format("package '{}' install source is invalid: {}",
                             recipe.owner.as_str(),
                             rstd::move(provenance).unwrap_err())));
        }
        plan.packages.push(InstallPackageRecord {
            .name                 = rstd::move(recipe.owner),
            .version              = rstd::move(recipe.version),
            .profile              = String::make(profile),
            .target               = String::make(target),
            .entries              = rstd::move(entries),
            .provenance           = rstd::move(provenance).unwrap(),
            .runtime_dependencies = rstd::move(recipe.runtime_dependencies),
            .shared_native_prefix = recipe.shared_native_prefix,
        });
    }
    return Ok(rstd::move(plan));
}

} // namespace lito
