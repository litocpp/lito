module;
#include <rstd/macro.hpp>

module lito.core;

import :manifest.target_schema;

import rstd;
import rstd.serde;
import :manifest.target;
import :manifest.name;
import :manifest.conditional;
import :condition;
import :manifest.error;
import :package.identity;
import :dependency.usage;
import lito.system;
import :manifest.profile;
import :manifest.language;
import :manifest.primitives;
import :manifest.source_convention;
import :manifest.convention;
import :manifest.wire;
import :manifest.wire.target;
import :manifest.wire.common;
import :source.tree;
import :manifest.locator;

using namespace rstd::prelude;
using PathBuf = rstd::path::PathBuf;
using namespace lito::system;
using namespace rstd::literals;
using namespace lito::manifest;
using DataPath = rstd::serde::DataPath;

auto valid_artifact_name(ref<str> value) -> bool {
    if (value.size() == usize {} || value == "."_str || value == ".."_str) return false;
    for (usize index {}; index < value.size(); ++index) {
        const auto byte     = value[index];
        const bool accepted = (byte >= u8('a') && byte <= u8('z')) ||
                              (byte >= u8('A') && byte <= u8('Z')) ||
                              (byte >= u8('0') && byte <= u8('9')) || byte == u8('_') ||
                              byte == u8('-') || byte == u8('.');
        if (! accepted) return false;
    }
    return true;
}

auto relative_path(String text, ref<str> context) -> ManifestSchemaResult<PathBuf> {
    if (text.is_empty())
        return Err(ManifestSchemaError::Domain(rstd::format("{} must not be empty", context)));
    auto path = PathBuf::from(rstd::move(text));
    if (! path.as_path().is_relative()) {
        return Err(
            ManifestSchemaError::Domain(rstd::format("{} must be a relative path", context)));
    }
    return Ok(rstd::move(path));
}

auto resolve_package_source_root(Option<String> declared, ref<rstd::path::Path> root)
    -> ManifestSchemaResult<PathBuf> {
    if (declared.is_none()) return Ok(PathBuf::from(root));

    auto relative = relative_path(rstd::move(declared).unwrap(), "package.source-root"_str);
    if (relative.is_err()) return Err(rstd::move(relative).unwrap_err());
    auto requested = PathBuf::from(root).join(relative->as_path());
    auto source_root =
        canonical_existing(requested.as_path(), "cannot resolve package.source-root"_str);
    if (source_root.is_err()) return Err(rstd::move(source_root).unwrap_err());
    auto metadata = rstd::fs::metadata(source_root->as_path());
    if (metadata.is_err()) {
        return Err(ManifestSchemaError::Io("package.source-root"_Str,
                                           "inspect"_Str,
                                           PathBuf::from(source_root->as_path()),
                                           rstd::move(metadata).unwrap_err()));
    }
    if (! metadata->is_dir()) {
        return Err(ManifestSchemaError::Domain(
            rstd::format("package.source-root '{}' is not a directory", source_root->as_path())));
    }
    if (root.strip_prefix(source_root->as_path()).is_none()) {
        return Err(ManifestSchemaError::Domain(
            rstd::format("package.source-root '{}' must contain package directory '{}'",
                         source_root->as_path(),
                         root)));
    }
    return source_root;
}

auto install_relative_path(String text, ref<str> context) -> ManifestSchemaResult<PathBuf> {
    auto path = relative_path(rstd::move(text), context);
    if (path.is_err()) return path;
    auto components = path->as_path().components();
    auto found      = false;
    for (auto component : components) {
        found = true;
        if (! component.is_normal()) {
            return Err(ManifestSchemaError::Domain(
                rstd::format("{} must stay within the CMake install prefix", context)));
        }
    }
    if (! found) {
        return Err(ManifestSchemaError::Domain(rstd::format("{} must not be empty", context)));
    }
    return path;
}

auto declared_paths(Option<Vec<String>> value, ref<str> context, bool required)
    -> ManifestSchemaResult<Vec<PathBuf>> {
    if (required && value.is_none()) {
        return Err(ManifestSchemaError::Domain(rstd::format("{} is required", context)));
    }

    auto items  = rstd::move(value).unwrap_or(Vec<String>::make());
    auto result = rstd_try(rstd::move(items)
                               .into_iter()
                               .map([context](String item) {
                                   return relative_path(rstd::move(item), context);
                               })
                               .collect<ManifestSchemaResult<Vec<PathBuf>>>());
    if (required && result.is_empty()) {
        return Err(ManifestSchemaError::Domain(rstd::format("{} must not be empty", context)));
    }
    return Ok(rstd::move(result));
}

auto predicate_values(Option<wire::TextList> value, ref<str> context)
    -> ManifestSchemaResult<Vec<String>> {
    if (value.is_none()) return Ok(Vec<String>::make());
    auto result = rstd::move(value->values);
    if (result.is_empty()) {
        return Err(ManifestSchemaError::Domain(rstd::format("{} must not be empty", context)));
    }
    if (result.iter().any([](auto item) {
            return item->is_empty();
        })) {
        return Err(ManifestSchemaError::Domain(rstd::format("{} item must not be empty", context)));
    }
    return Ok(rstd::move(result));
}

auto parse_target_predicate(Option<wire::Predicate> value, ref<str> context)
    -> ManifestSchemaResult<TargetPredicate> {
    if (value.is_none()) return Ok(TargetPredicate {});
    auto decoded = rstd::move(value).unwrap();
    auto families =
        predicate_values(rstd::move(decoded.family), rstd::format("{}.family", context).as_str());
    auto operating_systems =
        predicate_values(rstd::move(decoded.os), rstd::format("{}.os", context).as_str());
    auto excluded_families = predicate_values(rstd::move(decoded.not_family),
                                              rstd::format("{}.not-family", context).as_str());
    auto excluded_operating_systems =
        predicate_values(rstd::move(decoded.not_os), rstd::format("{}.not-os", context).as_str());
    if (families.is_err()) return Err(rstd::move(families).unwrap_err());
    if (operating_systems.is_err()) {
        return Err(rstd::move(operating_systems).unwrap_err());
    }
    if (excluded_families.is_err()) {
        return Err(rstd::move(excluded_families).unwrap_err());
    }
    if (excluded_operating_systems.is_err()) {
        return Err(rstd::move(excluded_operating_systems).unwrap_err());
    }
    const auto valid_family = [](ref<str> item) {
        return item == "unix"_str || item == "windows"_str || item == "unknown"_str;
    };
    const auto valid_os = [](ref<str> item) {
        return item == "linux"_str || item == "windows"_str || item == "macos"_str ||
               item == "android"_str || item == "freebsd"_str || item == "netbsd"_str ||
               item == "openbsd"_str || item == "unknown"_str;
    };
    for (const auto& item : *families) {
        if (! valid_family(item.as_str())) {
            return Err(ManifestSchemaError::Domain(
                rstd::format("{}.family contains unsupported value '{}'", context, item.as_str())));
        }
    }
    for (const auto& item : *excluded_families) {
        if (! valid_family(item.as_str())) {
            return Err(ManifestSchemaError::Domain(rstd::format(
                "{}.not-family contains unsupported value '{}'", context, item.as_str())));
        }
    }
    for (const auto& item : *operating_systems) {
        if (! valid_os(item.as_str())) {
            return Err(ManifestSchemaError::Domain(
                rstd::format("{}.os contains unsupported value '{}'", context, item.as_str())));
        }
    }
    for (const auto& item : *excluded_operating_systems) {
        if (! valid_os(item.as_str())) {
            return Err(ManifestSchemaError::Domain(
                rstd::format("{}.not-os contains unsupported value '{}'", context, item.as_str())));
        }
    }
    return Ok(TargetPredicate {
        .families                   = rstd::move(families).unwrap(),
        .operating_systems          = rstd::move(operating_systems).unwrap(),
        .excluded_families          = rstd::move(excluded_families).unwrap(),
        .excluded_operating_systems = rstd::move(excluded_operating_systems).unwrap(),
    });
}

auto path_repeated(const Vec<PathBuf>& paths, ref<rstd::path::Path> candidate) -> bool {
    return paths.iter().any([candidate](auto path) {
        return path->as_path() == candidate;
    });
}

auto append_attachment_source(TargetAttachmentManifest& attachment, PathBuf source, DataPath path)
    -> ManifestSchemaResult<empty> {
    if (path_repeated(attachment.sources, source.as_path())) {
        return Err(ManifestSchemaError::Data(
            rstd::serde::Error::invalid_value(rstd::move(path), "source is repeated"_str)));
    }
    attachment.sources.push(rstd::move(source));
    return Ok(empty {});
}

auto validate_source_group_names(Vec<String> names, const DataPath& path, bool required)
    -> ManifestSchemaResult<Vec<String>> {
    if (required && names.is_empty()) {
        return Err(ManifestSchemaError::Data(
            rstd::serde::Error::invalid_value(path.clone(), "must not be empty"_str)));
    }
    auto seen = rstd::collections::BTreeMap<String, empty>::make();
    for (usize index {}; index < names.len(); ++index) {
        const auto& name = names[index];
        auto        item = path.with_index(index);
        if (! package_name_is_valid(name.as_str())) {
            return Err(ManifestSchemaError::Data(rstd::serde::Error::invalid_value(
                rstd::move(item), "invalid source group name"_str)));
        }
        if (seen.contains_key(name.as_str())) {
            return Err(ManifestSchemaError::Data(rstd::serde::Error::invalid_value(
                rstd::move(item), "source group is repeated"_str)));
        }
        seen.insert(name.clone(), empty {});
    }
    return Ok(rstd::move(names));
}

auto parse_target_source_conditions(Vec<lito::manifest::wire::TargetSourceCondition> entries,
                                    const DataPath&                                  owner_path)
    -> ManifestSchemaResult<Vec<ConditionalTargetSources>> {
    auto path = owner_path.with_field("when"_str);
    return rstd::move(entries)
        .into_iter()
        .enumerate()
        .map([&path](auto indexed) -> ManifestSchemaResult<ConditionalTargetSources> {
            auto& entry     = indexed.template get<1>();
            auto  item      = path.with_index(indexed.template get<0>());
            auto  source    = rstd::move(entry.condition);
            auto  condition = lito::condition::parse(source.as_str());
            if (condition.is_err()) {
                auto message = rstd::format("invalid condition: {}", condition.unwrap_err());
                return Err(ManifestSchemaError::Data(rstd::serde::Error::invalid_value(
                    item.with_field("condition"_str), message.as_str())));
            }
            auto groups = rstd_try(validate_source_group_names(
                rstd::move(entry.source_groups), item.with_field("source-groups"_str), true));
            return Ok(ConditionalTargetSources {
                .source        = rstd::move(source),
                .condition     = rstd::move(condition).unwrap(),
                .source_groups = rstd::move(groups),
            });
        })
        .collect<ManifestSchemaResult<Vec<ConditionalTargetSources>>>();
}

auto parse_attachments(Option<Vec<lito::manifest::wire::TargetAttachment>> value,
                       const DataPath&                                     owner_path)
    -> ManifestSchemaResult<Vec<TargetAttachmentManifest>> {
    auto result = Vec<TargetAttachmentManifest>::make();
    if (value.is_none()) return Ok(rstd::move(result));
    auto path    = owner_path.with_field("attach"_str);
    auto entries = rstd::move(value).unwrap();
    for (usize index {}; index < entries.len(); ++index) {
        auto  item  = path.with_index(index);
        auto& entry = entries[index];
        if (! package_name_is_valid(entry.package.as_str())) {
            return Err(ManifestSchemaError::Data(rstd::serde::Error::invalid_value(
                item.with_field("package"_str), "must name a valid package"_str)));
        }
        if (entry.sources.is_empty()) {
            return Err(ManifestSchemaError::Data(rstd::serde::Error::invalid_value(
                item.with_field("sources"_str), "must not be empty"_str)));
        }

        auto position = Option<usize> {};
        for (usize candidate {}; candidate < result.len(); ++candidate) {
            if (result[candidate].package == entry.package.as_str()) {
                position = Some(candidate);
                break;
            }
        }
        if (position.is_none()) {
            result.push(TargetAttachmentManifest { .package = rstd::move(entry.package) });
            position = Some(result.len() - usize(1));
        }
        auto& attachment = result[*position];
        for (usize source_index {}; source_index < entry.sources.len(); ++source_index) {
            auto source = PathBuf::from(rstd::move(entry.sources[source_index]));
            if (! source.as_path().is_relative()) {
                return Err(ManifestSchemaError::Data(rstd::serde::Error::invalid_value(
                    item.with_field("sources"_str).with_index(source_index),
                    "must be a relative path"_str)));
            }
            auto appended =
                append_attachment_source(attachment,
                                         rstd::move(source),
                                         item.with_field("sources"_str).with_index(source_index));
            if (appended.is_err()) return Err(rstd::move(appended).unwrap_err());
        }
    }
    if (result.is_empty()) {
        return Err(ManifestSchemaError::Data(
            rstd::serde::Error::invalid_value(rstd::move(path), "must not be empty"_str)));
    }
    return Ok(rstd::move(result));
}

auto parse_target_source(lito::manifest::wire::TargetSource value,
                         ref<str>                           context,
                         const DataPath&                    path,
                         bool                               module_required,
                         PackageLanguage language) -> ManifestSchemaResult<TargetSourceManifest> {
    auto module = rstd::move(value.module);
    if (module.is_some() && ! valid_module_name(module->as_str())) {
        return Err(ManifestSchemaError::Domain(
            rstd::format("{}.module must be a valid module name", context)));
    }
    if (language == PackageLanguage::C && (value.path.is_some() || value.source_root.is_some())) {
        return Err(ManifestSchemaError::Domain(
            rstd::format("{}.path and source-root require a C++ package", context)));
    }
    const auto has_sources = value.sources.is_some();
    const auto has_groups  = value.source_groups.is_some();
    if ((value.path.is_some() || value.source_root.is_some()) && has_sources) {
        return Err(ManifestSchemaError::Domain(
            rstd::format("{}.path and source-root cannot be combined with sources", context)));
    }
    auto layout_path = [&](Option<String> text,
                           ref<str>       key) -> ManifestSchemaResult<Option<PathBuf>> {
        if (text.is_none()) return Ok(None());
        auto result = rstd_try(relative_path(rstd::move(*text), key));
        if (! result.as_path().is_safe_relative())
            return Err(ManifestSchemaError::Domain(
                rstd::format("{}.{} must stay within the package source root", context, key)));
        return Ok(Some(rstd::move(result)));
    };
    auto entry       = rstd_try(layout_path(rstd::move(value.path), "path"_str));
    auto module_root = rstd_try(layout_path(rstd::move(value.source_root), "source-root"_str));
    const auto module_discovery = language == PackageLanguage::Cpp && ! has_sources;
    auto       sources          = Vec<PathBuf>::make();
    if (has_sources) {
        for (auto& source : *value.sources) {
            sources.push(rstd_try(
                relative_path(rstd::move(source), rstd::format("{}.sources", context).as_str())));
        }
    }
    auto groups = rstd_try(
        validate_source_group_names(rstd::move(value.source_groups).unwrap_or(Vec<String>::make()),
                                    path.with_field("source-groups"_str),
                                    false));
    auto conditions = rstd_try(parse_target_source_conditions(rstd::move(value.when), path));
    if (language == PackageLanguage::C && module.is_some()) {
        return Err(ManifestSchemaError::Domain(
            rstd::format("{}.module is not supported by a C package", context)));
    }
    if (language == PackageLanguage::C && ! has_sources && ! has_groups) {
        return Err(ManifestSchemaError::Domain(
            rstd::format("{} must declare sources or source-groups for a C package", context)));
    }
    if (has_sources && sources.is_empty()) {
        return Err(
            ManifestSchemaError::Domain(rstd::format("{}.sources must not be empty", context)));
    }
    if (module_required && module.is_none()) {
        return Err(ManifestSchemaError::Domain(rstd::format("{}.module is required", context)));
    }
    return Ok(TargetSourceManifest {
        .module      = rstd::move(module),
        .entry       = rstd::move(entry),
        .module_root = rstd::move(module_root),
        .discovery = module_discovery ? SourceDiscoveryMode::Module : SourceDiscoveryMode::Explicit,
        .declared_sources = rstd::move(sources),
        .source_groups    = rstd::move(groups),
        .conditions       = rstd::move(conditions),
    });
}

auto validate_target_layouts(const Vec<PackageTargetManifest>&     targets,
                             ref<rstd::path::Path>                 package_root,
                             ref<rstd::path::Path>                 source_root,
                             Option<ref<lito::source::SourceTree>> embedded)
    -> ManifestSchemaResult<empty> {
    auto validate = [&](const PathBuf& relative, bool directory) -> ManifestSchemaResult<empty> {
        if (embedded.is_some()) {
            if (relative.as_path().to_str() == Some("."_str) && directory) return Ok(empty {});
            for (const auto& item : (**embedded).entries()) {
                const auto path     = item.path().as_path();
                auto       filename = path.file_name()->to_str();
                if (item.kind() != lito::source::SourceEntryKind::File || filename.is_none() ||
                    ! is_manifest_filename(*filename))
                    continue;
                auto owner = path.parent();
                if (owner.is_some() && ! owner->is_empty() &&
                    relative.as_path().starts_with(*owner))
                    return Err(ManifestSchemaError::Domain(rstd::format(
                        "target path '{}' crosses a nested package boundary", relative.as_path())));
            }
            for (const auto& item : (**embedded).entries()) {
                if (item.path().as_path() != relative.as_path()) continue;
                if ((item.kind() == lito::source::SourceEntryKind::Directory) == directory)
                    return Ok(empty {});
            }
            if (directory && (**embedded).is_directory(relative.as_path())) return Ok(empty {});
            return Err(ManifestSchemaError::Domain(
                rstd::format("target {} '{}' is missing from the source tree",
                             directory ? "source-root"_str : "path"_str,
                             relative.as_path())));
        }
        auto requested = PathBuf::from(source_root).join(relative.as_path());
        auto resolved  = rstd_try(canonical_existing(requested.as_path(), "target layout"_str));
        if (! resolved.as_path().starts_with(source_root))
            return Err(ManifestSchemaError::Domain(rstd::format(
                "target path '{}' resolves outside package source root", relative.as_path())));
        auto metadata = rstd::fs::metadata(resolved.as_path());
        if (metadata.is_err())
            return Err(ManifestSchemaError::Io("target layout"_Str,
                                               "inspect"_Str,
                                               resolved.clone(),
                                               rstd::move(metadata).unwrap_err()));
        if (directory ? ! metadata->is_dir() : ! metadata->is_file())
            return Err(ManifestSchemaError::Domain(
                rstd::format("target path '{}' must be a {}",
                             relative.as_path(),
                             directory ? "directory"_str : "file"_str)));
        auto cursor = directory ? Some(resolved.as_path()) : resolved.as_path().parent();
        while (cursor.is_some() && cursor->starts_with(source_root) && *cursor != source_root) {
            if (! package_root.starts_with(*cursor)) {
                auto manifest = try_locate_manifest(*cursor);
                if (manifest.is_err())
                    return Err(rstd::into<ManifestSchemaError>(rstd::move(manifest).unwrap_err()));
                if (manifest->is_some())
                    return Err(ManifestSchemaError::Domain(rstd::format(
                        "target path '{}' crosses a nested package boundary", relative.as_path())));
            }
            cursor = cursor->parent();
        }
        return Ok(empty {});
    };
    for (const auto& target : targets) {
        const auto& source = package_target_source(target);
        if (source.entry.is_some()) rstd_try(validate(*source.entry, false));
        if (source.module_root.is_some()) rstd_try(validate(*source.module_root, true));
    }
    return Ok(empty {});
}

auto parse_source_options(Option<wire::SourceOptions> value)
    -> ManifestSchemaResult<Vec<SourceOptionsManifest>> {
    auto result = Vec<SourceOptionsManifest>::make();
    if (value.is_none()) return Ok(rstd::move(result));
    auto path    = DataPath().with_field("source-options"_str);
    auto entries = rstd::move(value).unwrap();
    for (auto key : entries.keys()) {
        auto name   = key->as_str();
        auto source = PathBuf::from(name);
        if (! source.as_path().is_safe_relative() ||
            ! supported_manifest_source(source.as_path()) || name.contains("\0"_str) ||
            name.contains("*"_str) || name.contains("?"_str)) {
            return Err(ManifestSchemaError::Data(rstd::serde::Error::invalid_value(
                path.with_map_key(name), "expected a safe relative source file path"_str)));
        }
        for (const auto& previous : result) {
            if (previous.path.as_path() == source.as_path())
                return Err(ManifestSchemaError::Data(rstd::serde::Error::invalid_value(
                    path.with_map_key(name), "duplicate source path"_str)));
        }
        auto options = entries.get_mut(name).unwrap_unchecked();
        for (usize index {}; index < options->len(); ++index) {
            const auto& option = (*options)[index];
            if (option.pkg_config && ! package_name_is_valid(option.value.as_str())) {
                return Err(ManifestSchemaError::Data(rstd::serde::Error::invalid_value(
                    path.with_map_key(name).with_index(index).with_field("pkg-config"_str),
                    "invalid external dependency alias"_str)));
            }
        }
        result.push(SourceOptionsManifest { rstd::move(source), rstd::move(*options) });
    }
    return Ok(rstd::move(result));
}

auto parse_source_groups(Option<wire::SourceGroups> value)
    -> ManifestSchemaResult<Vec<SourceGroupManifest>> {
    auto result = Vec<SourceGroupManifest>::make();
    if (value.is_none()) return Ok(rstd::move(result));
    auto path   = DataPath().with_field("source-groups"_str);
    auto groups = rstd::move(value).unwrap();
    for (auto name_ref : groups.keys()) {
        const auto& name = *name_ref;
        auto        item = path.with_map_key(name.as_str());
        if (! package_name_is_valid(name.as_str())) {
            return Err(ManifestSchemaError::Data(rstd::serde::Error::invalid_value(
                rstd::move(item), "invalid source group name"_str)));
        }
        auto specification = groups.get_mut(name.as_str()).unwrap_unchecked();
        auto external      = rstd::move(specification->external_source);
        if (external.is_some() && ! package_name_is_valid(external->as_str())) {
            return Err(ManifestSchemaError::Data(
                rstd::serde::Error::invalid_value(item.with_field("external-source"_str),
                                                  "must name a package external source"_str)));
        }
        auto root       = SourceGroupRoot::Package;
        auto root_value = rstd::move(specification->root);
        if (root_value.is_some()) {
            if (root_value->as_str() == "generated"_str) {
                root = SourceGroupRoot::Generated;
            } else if (root_value->as_str() != "package"_str) {
                return Err(ManifestSchemaError::Data(rstd::serde::Error::invalid_value(
                    item.with_field("root"_str), "must be 'package' or 'generated'"_str)));
            }
        }
        if (root == SourceGroupRoot::Generated && external.is_some()) {
            return Err(ManifestSchemaError::Data(
                rstd::serde::Error::invalid_value(item.with_field("external-source"_str),
                                                  "cannot be combined with root 'generated'"_str)));
        }
        auto standard = Option<FixedSourceStandard> {};
        if (specification->standard.is_some()) {
            standard = parse_fixed_source_standard(specification->standard->as_str());
            if (standard.is_none()) {
                return Err(ManifestSchemaError::Data(rstd::serde::Error::invalid_value(
                    item.with_field("standard"_str),
                    "must be a supported C standard or C++20 and later"_str)));
            }
        }
        if (specification->sources.is_empty()) {
            return Err(ManifestSchemaError::Data(rstd::serde::Error::invalid_value(
                item.with_field("sources"_str), "must not be empty"_str)));
        }
        auto sources = Vec<PathBuf>::with_capacity(specification->sources.len());
        for (usize index {}; index < specification->sources.len(); ++index) {
            auto source = PathBuf::from(rstd::move(specification->sources[index]));
            if (! source.as_path().is_safe_relative()) {
                return Err(ManifestSchemaError::Data(rstd::serde::Error::invalid_value(
                    item.with_field("sources"_str).with_index(index),
                    "must be a safe relative path"_str)));
            }
            sources.push(rstd::move(source));
        }
        result.push(SourceGroupManifest {
            .name            = name.clone(),
            .root            = root,
            .external_source = rstd::move(external),
            .standard        = rstd::move(standard),
            .sources         = rstd::move(sources),
        });
    }
    return Ok(rstd::move(result));
}

auto parse_library_target(Option<wire::LibraryTarget> value,
                          ref<str>                    package_name,
                          PackageLanguage             language)
    -> ManifestSchemaResult<Option<PackageTargetManifest>> {
    if (value.is_none()) return Ok(Option<PackageTargetManifest> {});
    auto wire = rstd::move(value).unwrap();
    auto name = rstd::move(wire.name).unwrap_or_else([&] {
        return String::make(package_name);
    });
    if (! package_name_is_valid(name.as_str())) {
        return Err(
            ManifestSchemaError::Domain("manifest.lib.name must be a valid target name"_Str));
    }
    auto kind           = rstd::move(wire.kind);
    auto archive        = rstd::move(wire.archive);
    auto artifact       = rstd::move(wire.artifact);
    auto linker_options = rstd::move(wire.linker_options);
    auto output         = LibraryOutput::Static(String::make());
    if (kind.is_none() || kind->as_str() == "static"_str) {
        if (artifact.is_some()) {
            return Err(ManifestSchemaError::Domain(
                "manifest.lib static output cannot set 'artifact'"_Str));
        }
        output = LibraryOutput::Static(rstd::move(archive).unwrap_or_else([&] {
            return name.clone();
        }));
    } else if (kind->as_str() == "shared"_str) {
        if (archive.is_some()) {
            return Err(
                ManifestSchemaError::Domain("manifest.lib shared output cannot set 'archive'"_Str));
        }
        output = LibraryOutput::Shared(rstd::move(artifact).unwrap_or_else([&] {
            return name.clone();
        }));
    } else {
        return Err(
            ManifestSchemaError::Domain("manifest.lib.kind must be 'static' or 'shared'"_Str));
    }
    auto artifact_name = output.is_Static() ? output.as_Static().artifact.as_str()
                                            : output.as_Shared().artifact.as_str();
    if (! valid_artifact_name(artifact_name)) {
        return Err(ManifestSchemaError::Domain(
            "manifest.lib output must be a safe artifact basename"_Str));
    }
    if (output.is_Static() && ! linker_options.is_empty()) {
        return Err(
            ManifestSchemaError::Domain("manifest.lib.linker-options requires kind 'shared'"_Str));
    }
    const auto llvm_dev = wire.llvm_dev;
    if (llvm_dev && language != PackageLanguage::Cpp)
        return Err(ManifestSchemaError::Domain("manifest.lib.llvm-dev requires a C++ library"_Str));
    auto source = rstd_try(parse_target_source(rstd::move(wire),
                                               "manifest.lib"_str,
                                               DataPath().with_field("lib"_str),
                                               language == PackageLanguage::Cpp,
                                               language));
    return Ok(Some(PackageTargetManifest::Library(rstd::move(name),
                                                  rstd::move(output),
                                                  rstd::move(source),
                                                  llvm_dev,
                                                  rstd::move(linker_options))));
}

auto valid_plugin_output_part(ref<str> value, bool allow_leading_digit) -> bool {
    if (value.is_empty()) return false;
    for (usize index {}; index < value.size(); ++index) {
        auto byte = value[index];
        if (byte >= u8('a') && byte <= u8('z')) continue;
        if ((allow_leading_digit || index != usize {}) && byte >= u8('0') && byte <= u8('9'))
            continue;
        if (index != usize {} && (byte == u8('_') || byte == u8('-'))) continue;
        return false;
    }
    return true;
}

auto parse_plugin_attributes(ref<str> target, const Option<Vec<String>>& value)
    -> ManifestSchemaResult<Vec<PluginAttributeManifest>> {
    if (value.is_none()) return Ok(Vec<PluginAttributeManifest>::make());
    auto path = DataPath().with_field(target).with_field("attributes"_str);
    if (value->is_empty()) {
        return Err(ManifestSchemaError::Data(
            rstd::serde::Error::invalid_value(rstd::move(path), "must not be empty"_str)));
    }
    auto result = Vec<PluginAttributeManifest>::with_capacity(value->len());
    for (usize index {}; index < value->len(); ++index) {
        auto parts = (*value)[index].as_str().split_once("::"_str);
        if (parts.is_none() || ! package_attribute_scope_is_valid(parts->get<0>()) ||
            ! plugin_attribute_identifier_is_valid(parts->get<1>())) {
            return Err(ManifestSchemaError::Data(rstd::serde::Error::invalid_value(
                path.with_index(index),
                "expected scope::name with a non-reserved attribute scope"_str)));
        }
        auto scope = parts->get<0>();
        auto name  = parts->get<1>();
        for (const auto& existing : result) {
            if (existing.scope == scope && existing.name == name) {
                return Err(ManifestSchemaError::Data(rstd::serde::Error::invalid_value(
                    path.with_index(index), "plugin attribute is repeated"_str)));
            }
        }
        result.push(
            PluginAttributeManifest { .scope = String::make(scope), .name = String::make(name) });
    }
    return Ok(rstd::move(result));
}

auto parse_plugin_outputs(Option<wire::PluginOutputs> value)
    -> ManifestSchemaResult<Vec<PluginOutputManifest>> {
    if (value.is_none()) return Ok(Vec<PluginOutputManifest>::make());
    auto outputs = rstd::move(value).unwrap();
    auto result  = Vec<PluginOutputManifest>::with_capacity(outputs.len());
    auto path    = DataPath().with_field("plugin"_str).with_field("outputs"_str);
    for (auto name : outputs.keys()) {
        auto item = path.with_map_key(name->as_str());
        if (! valid_plugin_output_part(name->as_str(), false)) {
            return Err(ManifestSchemaError::Data(rstd::serde::Error::invalid_value(
                rstd::move(item), "output name must match [a-z][a-z0-9_-]*"_str)));
        }
        auto specification = outputs.get_mut(name->as_str()).unwrap_unchecked();
        if (! valid_plugin_output_part(specification->extension.as_str(), true)) {
            return Err(ManifestSchemaError::Data(rstd::serde::Error::invalid_value(
                item.with_field("extension"_str), "extension must match [a-z0-9][a-z0-9_-]*"_str)));
        }
        if (specification->version == u32 {}) {
            return Err(ManifestSchemaError::Data(rstd::serde::Error::invalid_value(
                item.with_field("version"_str), "must be a positive integer"_str)));
        }
        result.push(PluginOutputManifest {
            .name      = name->clone(),
            .extension = rstd::move(specification->extension),
            .version   = specification->version,
        });
    }
    return Ok(rstd::move(result));
}

auto parse_plugin_target(Option<wire::PluginTarget> value,
                         ref<str>                   package_name,
                         PackageLanguage            language)
    -> ManifestSchemaResult<Option<PackageTargetManifest>> {
    if (value.is_none()) return Ok(Option<PackageTargetManifest> {});
    if (language != PackageLanguage::Cpp) {
        return Err(ManifestSchemaError::Domain("manifest.plugin requires a C++ package"_Str));
    }
    auto wire           = rstd::move(value).unwrap();
    auto attribute_only = wire.attribute_only;
    if (attribute_only && wire.attributes.is_none() &&
        ! package_attribute_scope_is_valid(package_name)) {
        return Err(ManifestSchemaError::Domain(
            "manifest.plugin.attribute-only requires explicit attributes or a package name "
            "that is a non-reserved attribute scope"_Str));
    }
    auto attributes = rstd_try(parse_plugin_attributes("plugin"_str, wire.attributes));
    auto outputs    = rstd_try(parse_plugin_outputs(rstd::move(wire.outputs)));
    auto source     = rstd_try(parse_target_source(rstd::move(wire),
                                                   "manifest.plugin"_str,
                                                   DataPath().with_field("plugin"_str),
                                                   true,
                                                   language));
    return Ok(Some(PackageTargetManifest::Plugin(String::make(package_name),
                                                 rstd::move(source),
                                                 attribute_only,
                                                 rstd::move(attributes),
                                                 rstd::move(outputs))));
}

auto parse_pmacro_target(Option<wire::ModuleTarget> value,
                         ref<str>                   package_name,
                         PackageLanguage            language)
    -> ManifestSchemaResult<Option<PackageTargetManifest>> {
    if (value.is_none()) return Ok(Option<PackageTargetManifest> {});
    if (language != PackageLanguage::Cpp) {
        return Err(ManifestSchemaError::Domain("manifest.pmacro requires a C++ package"_Str));
    }
    auto wire       = rstd::move(value).unwrap();
    auto attributes = rstd_try(parse_plugin_attributes("pmacro"_str, wire.attributes));
    auto source     = rstd_try(parse_target_source(rstd::move(wire),
                                                   "manifest.pmacro"_str,
                                                   DataPath().with_field("pmacro"_str),
                                                   true,
                                                   language));
    return Ok(Some(PackageTargetManifest::ProcMacro(
        String::make(package_name), rstd::move(source), rstd::move(attributes))));
}

auto parse_runtime_resources(Option<Vec<lito::manifest::wire::RuntimeResource>> value,
                             const DataPath&                                    owner_path)
    -> ManifestSchemaResult<Vec<RuntimeResourceManifest>> {
    auto result = Vec<RuntimeResourceManifest>::make();
    if (value.is_none()) return Ok(rstd::move(result));
    auto path    = owner_path.with_field("resources"_str);
    auto entries = rstd::move(value).unwrap();
    if (entries.is_empty()) {
        return Err(ManifestSchemaError::Data(
            rstd::serde::Error::invalid_value(rstd::move(path), "must not be empty"_str)));
    }
    for (usize index {}; index < entries.len(); ++index) {
        auto  item_path = path.with_index(index);
        auto& item      = entries[index];
        auto& name      = item.name;
        if (! package_name_is_valid(name.as_str())) {
            return Err(ManifestSchemaError::Data(rstd::serde::Error::invalid_value(
                item_path.with_field("name"_str), "must be a valid resource name"_str)));
        }
        for (const auto& existing : result) {
            if (existing.name == name.as_str()) {
                return Err(ManifestSchemaError::Data(rstd::serde::Error::invalid_value(
                    item_path.with_field("name"_str), "resource name is repeated"_str)));
            }
        }
        if (item.root.as_str() != "generated"_str) {
            return Err(ManifestSchemaError::Data(rstd::serde::Error::invalid_value(
                item_path.with_field("root"_str), "must be 'generated'"_str)));
        }
        auto relative = PathBuf::from(rstd::move(item.path));
        if (relative.is_empty() || ! relative.as_path().is_safe_relative()) {
            return Err(ManifestSchemaError::Data(rstd::serde::Error::invalid_value(
                item_path.with_field("path"_str), "must be a safe non-empty relative path"_str)));
        }
        result.push(RuntimeResourceManifest {
            .name = rstd::move(name),
            .path = rstd::move(relative),
        });
    }
    return Ok(rstd::move(result));
}

template<typename T>
auto parse_runnable_targets_impl(Option<Vec<T>>                   value,
                                 lito::package::PackageTargetKind kind,
                                 ref<str>                         key,
                                 PackageLanguage                  language)
    -> ManifestSchemaResult<Vec<PackageTargetManifest>> {
    auto result = Vec<PackageTargetManifest>::make();
    if (value.is_none()) return Ok(rstd::move(result));
    auto entries = rstd::move(value).unwrap();
    if (entries.is_empty()) {
        return Err(ManifestSchemaError::Domain(rstd::format("manifest.{} must not be empty", key)));
    }
    for (usize index {}; index < entries.len(); ++index) {
        const auto context = rstd::format("manifest.{}[{}]", key, index);
        auto       path    = DataPath().with_field(key).with_index(index);
        auto&      wire    = entries[index];
        auto       name    = rstd::move(wire.name).unwrap();
        if (! package_name_is_valid(name.as_str())) {
            return Err(ManifestSchemaError::Domain(
                rstd::format("{}.name must be a valid target name", context.as_str())));
        }
        for (const auto& existing : result) {
            if (package_target_name(existing) == name.as_str()) {
                return Err(ManifestSchemaError::Domain(
                    rstd::format("manifest.{} repeats target name '{}'", key, name.as_str())));
            }
        }
        const auto cdylib = kind == lito::package::PackageTargetKind::Cdylib;
        const auto module_required =
            cdylib && language == PackageLanguage::Cpp && wire.sources.is_none();
        auto source = rstd_try(
            parse_target_source(rstd::move(static_cast<lito::manifest::wire::TargetSource&>(wire)),
                                context.as_str(),
                                path,
                                module_required,
                                language));
        auto predicate = Option<TargetPredicate> {};
        if (wire.target.is_some()) {
            predicate = Some(rstd_try(parse_target_predicate(
                rstd::move(wire.target), rstd::format("{}.target", context.as_str()).as_str())));
        }
        auto link_stdlib = wire.link_stdlib;
        if (cdylib) {
            auto artifact = rstd::move(wire.artifact).unwrap_or_else([&] {
                return name.clone();
            });
            if (! valid_artifact_name(artifact.as_str())) {
                return Err(ManifestSchemaError::Domain(rstd::format(
                    "{}.artifact must be a safe artifact basename", context.as_str())));
            }
            result.push(PackageTargetManifest::Cdylib(rstd::move(name),
                                                      rstd::move(artifact),
                                                      rstd::move(source),
                                                      rstd::move(wire.linker_options),
                                                      link_stdlib,
                                                      rstd::move(predicate)));
        } else if (kind == lito::package::PackageTargetKind::Binary) {
            const auto role = wire.binary_role;
            if (wire.required_features.is_some() && wire.required_features->is_empty()) {
                return Err(ManifestSchemaError::Domain(
                    rstd::format("{}.required-features must not be empty", context.as_str())));
            }
            auto required  = rstd::move(wire.required_features).unwrap_or(Vec<String>::make());
            auto resources = rstd_try(parse_runtime_resources(rstd::move(wire.resources), path));
            if (role != BinaryRole::Target && ! resources.is_empty()) {
                return Err(ManifestSchemaError::Domain(rstd::format(
                    "{}.resources are not allowed for a host-tool binary", context.as_str())));
            }
            result.push(PackageTargetManifest::Binary(rstd::move(name),
                                                      rstd::move(source),
                                                      link_stdlib,
                                                      role,
                                                      rstd::move(required),
                                                      rstd::move(resources),
                                                      rstd::move(predicate)));
        } else if (kind == lito::package::PackageTargetKind::Example) {
            auto resources = rstd_try(parse_runtime_resources(rstd::move(wire.resources), path));
            result.push(PackageTargetManifest::Example(
                rstd::move(name), rstd::move(source), link_stdlib, rstd::move(resources)));
        } else if (kind == lito::package::PackageTargetKind::Benchmark) {
            auto attachments = rstd_try(parse_attachments(rstd::move(wire.attach), path));
            result.push(PackageTargetManifest::Benchmark(
                rstd::move(name), rstd::move(source), link_stdlib, rstd::move(attachments)));
        } else {
            auto attachments = rstd_try(parse_attachments(rstd::move(wire.attach), path));
            result.push(PackageTargetManifest::Test(
                rstd::move(name), rstd::move(source), link_stdlib, rstd::move(attachments)));
        }
    }
    return Ok(rstd::move(result));
}

struct ResolvedIncludeDirectories {
    Vec<PathBuf>                                       physical;
    Vec<lito::dependency::IncludeDirectoryRequirement> deferred;
};

auto source_tree_directory(const lito::source::SourceTree& tree, ref<rstd::path::Path> path)
    -> bool {
    return tree.is_directory(path);
}

auto resolve_package_include_directory(PathBuf                               path,
                                       ref<rstd::path::Path>                 root,
                                       ref<str>                              context,
                                       Option<ref<lito::source::SourceTree>> embedded)
    -> ManifestSchemaResult<PathBuf> {
    if (embedded.is_some()) {
        if (! source_tree_directory(**embedded, path.as_path())) {
            return Err(ManifestSchemaError::Domain(
                rstd::format("{} entry '{}' is not a directory", context, path.as_path())));
        }
        return Ok(PathBuf::from(root).join(path.as_path()));
    }
    auto requested = PathBuf::from(root).join(path.as_path());
    auto canonical =
        canonical_existing(requested.as_path(), "cannot resolve include directory"_str);
    if (canonical.is_err()) return Err(rstd::move(canonical).unwrap_err());
    auto resolved = rstd::move(canonical).unwrap();
    if (resolved.as_path().strip_prefix(root).is_none()) {
        return Err(ManifestSchemaError::Domain(
            rstd::format("{} entry '{}' is outside package root", context, path.as_path())));
    }
    auto metadata = rstd::fs::metadata(resolved.as_path());
    if (metadata.is_err()) {
        return Err(ManifestSchemaError::Io((context).into(),
                                           "inspect include directory"_Str,
                                           PathBuf::from(resolved.as_path()),
                                           rstd::move(metadata).unwrap_err()));
    }
    if (! metadata->is_dir()) {
        return Err(ManifestSchemaError::Domain(
            rstd::format("{} entry '{}' is not a directory", context, path.as_path())));
    }
    return Ok(rstd::move(resolved));
}

auto resolve_include_directories(Option<Vec<wire::IncludeDirectory>>   value,
                                 ref<rstd::path::Path>                 root,
                                 ref<str>                              context,
                                 bool                                  allow_generated,
                                 Option<ref<lito::source::SourceTree>> embedded)
    -> ManifestSchemaResult<ResolvedIncludeDirectories> {
    auto result = ResolvedIncludeDirectories {};
    if (value.is_none()) return Ok(rstd::move(result));
    auto entries = rstd::move(value).unwrap();
    for (usize index {}; index < entries.len(); ++index) {
        const auto item_context = rstd::format("{}[{}]", context, index);
        auto&      item         = entries[index];
        auto relative = relative_path(rstd::move(item.path),
                                      rstd::format("{}.path", item_context.as_str()).as_str());
        if (relative.is_err()) return Err(rstd::move(relative).unwrap_err());
        auto root_value     = rstd::move(item.root);
        auto external_value = rstd::move(item.external_source);
        if (external_value.is_some()) {
            if (root_value.is_some()) {
                return Err(ManifestSchemaError::Domain(rstd::format(
                    "{} cannot combine root and external-source", item_context.as_str())));
            }
            if (! package_name_is_valid(external_value->as_str())) {
                return Err(ManifestSchemaError::Domain(
                    rstd::format("{}.external-source must name a package external source",
                                 item_context.as_str())));
            }
            result.deferred.push(lito::dependency::IncludeDirectoryRequirement {
                .root            = lito::dependency::IncludeDirectoryRoot::ExternalSource,
                .path            = rstd::move(relative).unwrap(),
                .external_source = rstd::move(external_value),
            });
            continue;
        }
        auto root_kind = root_value.is_some() ? root_value->as_str() : "package"_str;
        if (root_kind == "package"_str) {
            auto resolved = resolve_package_include_directory(
                rstd::move(relative).unwrap(), root, item_context.as_str(), embedded);
            if (resolved.is_err()) return Err(rstd::move(resolved).unwrap_err());
            result.physical.push(rstd::move(resolved).unwrap());
            continue;
        }
        if (root_kind != "generated"_str) {
            return Err(ManifestSchemaError::Domain(
                rstd::format("{}.root must be package or generated", item_context.as_str())));
        }
        if (! allow_generated) {
            return Err(ManifestSchemaError::Domain(
                rstd::format("{} does not support generated public include directories",
                             item_context.as_str())));
        }
        result.deferred.push(lito::dependency::IncludeDirectoryRequirement {
            .root = lito::dependency::IncludeDirectoryRoot::Generated,
            .path = rstd::move(relative).unwrap(),
        });
    }
    return Ok(rstd::move(result));
}

auto parse_compile_tests(Vec<wire::CompileTestCase> cases)
    -> ManifestSchemaResult<Vec<CompileTestCase>> {
    auto result  = Vec<CompileTestCase>::make();
    auto path    = DataPath().with_field("compile-test"_str).with_field("cases"_str);
    auto names   = rstd::collections::BTreeMap<String, empty>::make();
    auto sources = rstd::collections::BTreeMap<String, empty>::make();
    for (usize index {}; index < cases.len(); ++index) {
        auto  item = path.with_index(index);
        auto& wire = cases[index];
        if (wire.name.is_empty()) {
            return Err(ManifestSchemaError::Data(rstd::serde::Error::invalid_value(
                item.with_field("name"_str), "must not be empty"_str)));
        }
        if (names.contains_key(wire.name.as_str())) {
            return Err(ManifestSchemaError::Data(rstd::serde::Error::invalid_value(
                item.with_field("name"_str), "case name is repeated"_str)));
        }
        auto relative = PathBuf::from(rstd::move(wire.source));
        if (! relative.as_path().is_relative()) {
            return Err(ManifestSchemaError::Data(rstd::serde::Error::invalid_value(
                item.with_field("source"_str), "must be a relative path"_str)));
        }
        auto source_text = relative.as_path().to_str();
        if (source_text.is_none()) {
            return Err(ManifestSchemaError::Data(rstd::serde::Error::invalid_value(
                item.with_field("source"_str), "must be valid UTF-8"_str)));
        }
        if (sources.contains_key(*source_text)) {
            return Err(ManifestSchemaError::Data(rstd::serde::Error::invalid_value(
                item.with_field("source"_str), "source is used by more than one case"_str)));
        }
        auto expected = CompileTestOutcome::Failure;
        if (wire.outcome.as_str() == "success"_str) {
            expected = CompileTestOutcome::Success;
        } else if (wire.outcome.as_str() != "failure"_str) {
            return Err(ManifestSchemaError::Data(rstd::serde::Error::invalid_value(
                item.with_field("outcome"_str), "must be 'success' or 'failure'"_str)));
        }
        if (expected == CompileTestOutcome::Success &&
            (! wire.diagnostic_contains.is_empty() || ! wire.diagnostic_contains_any.is_empty())) {
            return Err(ManifestSchemaError::Data(rstd::serde::Error::invalid_value(
                rstd::move(item), "successful outcome cannot require diagnostics"_str)));
        }
        names.insert(wire.name.clone(), empty {});
        sources.insert(String::make(*source_text), empty {});
        result.push(CompileTestCase {
            .name                    = rstd::move(wire.name),
            .source                  = rstd::move(relative),
            .outcome                 = expected,
            .options                 = rstd::move(wire.options),
            .diagnostic_contains     = rstd::move(wire.diagnostic_contains),
            .diagnostic_contains_any = rstd::move(wire.diagnostic_contains_any),
        });
    }
    if (result.is_empty()) {
        return Err(ManifestSchemaError::Data(
            rstd::serde::Error::invalid_value(rstd::move(path), "must not be empty"_str)));
    }
    return Ok(rstd::move(result));
}

auto parse_usage(wire::Usage                           value,
                 ref<rstd::path::Path>                 root,
                 ref<str>                              context,
                 Option<ref<lito::source::SourceTree>> embedded)
    -> ManifestSchemaResult<lito::dependency::DeclaredUsageRequirements> {
    auto public_include_values = rstd_try(
        resolve_include_directories(rstd::move(value.public_includes),
                                    root,
                                    rstd::format("{}.public-include-directories", context).as_str(),
                                    false,
                                    embedded));
    auto       private_include_values = rstd_try(resolve_include_directories(
        rstd::move(value.private_includes),
        root,
        rstd::format("{}.private-include-directories", context).as_str(),
        true,
        embedded));
    const auto frameworks_present     = value.frameworks.is_some();
    auto       raw_framework_values   = rstd::move(value.frameworks).unwrap_or(Vec<String>::make());
    if (frameworks_present && raw_framework_values.is_empty()) {
        return Err(
            ManifestSchemaError::Domain(rstd::format("{}.frameworks must not be empty", context)));
    }
    auto framework_values = Vec<lito::dependency::DeclaredFrameworkRequirement>::with_capacity(
        raw_framework_values.len());
    for (auto& framework : raw_framework_values) {
        framework_values.push(lito::dependency::DeclaredFrameworkRequirement {
            .name   = rstd::move(framework),
            .source = rstd::format("{}.frameworks", context),
        });
    }
    return Ok(lito::dependency::DeclaredUsageRequirements {
        .public_include_directories  = rstd::move(public_include_values.physical),
        .private_include_directories = rstd::move(private_include_values.physical),
        .public_definitions  = rstd::move(value.public_definitions).unwrap_or(Vec<String>::make()),
        .private_definitions = rstd::move(value.private_definitions).unwrap_or(Vec<String>::make()),
        .options             = rstd::move(value.options).unwrap_or(Vec<String>::make()),
        .linker_options      = rstd::move(value.linker_options).unwrap_or(Vec<String>::make()),
        .exceptions          = value.exceptions,
        .rtti                = value.rtti,
        .threads             = value.threads.unwrap_or(false),
        .system_libraries    = rstd::move(value.system_libraries).unwrap_or(Vec<String>::make()),
        .frameworks          = rstd::move(framework_values),
        .private_include_directory_requirements = rstd::move(private_include_values.deferred),
        .public_include_directory_requirements  = rstd::move(public_include_values.deferred),
    });
}

auto parse_usage(Option<wire::Usage>                   value,
                 ref<rstd::path::Path>                 root,
                 ref<str>                              context,
                 Option<ref<lito::source::SourceTree>> embedded)
    -> ManifestSchemaResult<lito::dependency::DeclaredUsageRequirements> {
    if (value.is_none()) return Ok(lito::dependency::DeclaredUsageRequirements {});
    auto decoded = rstd::move(value).unwrap();
    return parse_usage(rstd::move(decoded), root, context, embedded);
}

auto parse_conditional_configurations(Option<Vec<wire::Condition>> value,
                                      ref<rstd::path::Path>        root)
    -> ManifestSchemaResult<Vec<ConditionalConfiguration>> {
    auto result = Vec<ConditionalConfiguration>::make();
    if (value.is_none()) return Ok(rstd::move(result));
    auto entries = rstd::move(value).unwrap();
    for (usize index {}; index < entries.len(); ++index) {
        const auto context   = rstd::format("manifest.when[{}]", index);
        auto&      entry     = entries[index];
        auto       condition = lito::condition::parse(entry.condition.as_str());
        if (condition.is_err()) {
            return Err(ManifestSchemaError::Domain(
                rstd::format("{}", rstd::move(condition).unwrap_err())));
        }
        const auto compiler_extension_condition =
            condition->references_key("build.compiler-extension"_str);
        const auto  exceptions_condition = condition->references_key("build.exceptions"_str);
        const auto& declared             = entry.usage;
        const auto  other_usage =
            declared.public_includes.is_some() || declared.private_includes.is_some() ||
            declared.public_definitions.is_some() || declared.private_definitions.is_some() ||
            declared.options.is_some() || declared.linker_options.is_some() ||
            declared.threads.is_some() || declared.frameworks.is_some();
        const auto language_usage = declared.exceptions.is_some() || declared.rtti.is_some();
        if (compiler_extension_condition &&
            (! language_usage || other_usage || declared.system_libraries.is_some())) {
            return Err(ManifestSchemaError::Domain(
                rstd::format("{}.condition may use build.compiler-extension only with "
                             "usage.exceptions or usage.rtti",
                             context.as_str())));
        }
        if (exceptions_condition &&
            (declared.system_libraries.is_none() || other_usage || language_usage)) {
            return Err(ManifestSchemaError::Domain(rstd::format(
                "{}.condition may use build.exceptions only with usage.system-libraries",
                context.as_str())));
        }
        const auto declares_threads = declared.threads.is_some();
        auto       usage            = rstd_try(parse_usage(
            rstd::move(entry.usage), root, rstd::format("{}.usage", context.as_str()).as_str()));
        result.push(ConditionalConfiguration {
            .source    = rstd::move(entry.condition),
            .condition = rstd::move(condition).unwrap(),
            .usage =
                ConditionalUsage {
                    .values           = rstd::move(usage),
                    .declares_threads = declares_threads,
                },
            .compiler_extension_condition = compiler_extension_condition,
            .exceptions_condition         = exceptions_condition,
        });
    }
    return Ok(rstd::move(result));
}

auto macro_name_is_valid(ref<str> value) -> bool {
    if (value.is_empty()) return false;
    const auto bytes = value.as_bytes();
    const auto first = bytes[usize {}];
    if (! ((first >= u8('a') && first <= u8('z')) || (first >= u8('A') && first <= u8('Z')) ||
           first == u8('_'))) {
        return false;
    }
    for (usize index { 1 }; index < bytes.len(); ++index) {
        const auto byte = bytes[index];
        if ((byte >= u8('a') && byte <= u8('z')) || (byte >= u8('A') && byte <= u8('Z')) ||
            (byte >= u8('0') && byte <= u8('9')) || byte == u8('_')) {
            continue;
        }
        return false;
    }
    return true;
}

auto parse_features(Option<wire::Features> value) -> ManifestSchemaResult<Vec<FeatureDeclaration>> {
    auto result = Vec<FeatureDeclaration>::make();
    if (value.is_none()) return Ok(rstd::move(result));
    auto path     = DataPath().with_field("features"_str);
    auto features = rstd::move(value).unwrap();
    auto macros   = rstd::collections::BTreeMap<String, String>::make();
    for (auto name_ref : features.keys()) {
        const auto& name = *name_ref;
        auto        item = path.with_map_key(name.as_str());
        if (! valid_feature_name(name.as_str())) {
            return Err(ManifestSchemaError::Data(
                rstd::serde::Error::invalid_value(rstd::move(item), "invalid feature name"_str)));
        }
        auto specification = features.get(name.as_str()).unwrap_unchecked();
        auto macro         = normalized_feature_macro(name.as_str());
        if (! macro_name_is_valid(macro.as_str())) {
            return Err(ManifestSchemaError::Data(rstd::serde::Error::invalid_value(
                rstd::move(item), "macro is not a C/C++ identifier"_str)));
        }
        auto existing = macros.get(macro.as_str());
        if (existing.is_some()) {
            return Err(ManifestSchemaError::Data(rstd::serde::Error::invalid_value(
                rstd::move(item), "normalized macro is repeated"_str)));
        }
        macros.insert(macro.clone(), name.clone());
        auto enables       = Vec<DependencyFeature>::make();
        auto local_enables = Vec<String>::make();
        for (usize index {}; index < specification->enables.len(); ++index) {
            auto selector = specification->enables[index].as_str();
            auto parts    = selector.split_once("/"_str);
            auto location = item.with_field("enables"_str).with_index(index);
            if (parts.is_none()) {
                if (! valid_feature_name(selector)) {
                    return Err(ManifestSchemaError::Data(rstd::serde::Error::invalid_value(
                        rstd::move(location), "expected feature or dependency/feature"_str)));
                }
                if (! features.contains_key(selector)) {
                    return Err(ManifestSchemaError::Data(rstd::serde::Error::invalid_value(
                        rstd::move(location),
                        rstd::format("feature '{}' is not declared in this package", selector)
                            .as_str())));
                }
                for (const auto& previous : local_enables) {
                    if (previous == selector) {
                        return Err(ManifestSchemaError::Data(rstd::serde::Error::invalid_value(
                            rstd::move(location), "local feature is repeated"_str)));
                    }
                }
                local_enables.push(selector.into());
                continue;
            }
            if (! package_name_is_valid(parts->get<0>()) || ! valid_feature_name(parts->get<1>())) {
                return Err(ManifestSchemaError::Data(rstd::serde::Error::invalid_value(
                    rstd::move(location), "expected feature or dependency/feature"_str)));
            }
            for (const auto& previous : enables) {
                if (previous.dependency == parts->get<0>() && previous.feature == parts->get<1>()) {
                    return Err(ManifestSchemaError::Data(rstd::serde::Error::invalid_value(
                        rstd::move(location), "dependency feature is repeated"_str)));
                }
            }
            enables.push({ parts->get<0>().into(), parts->get<1>().into() });
        }
        result.push(FeatureDeclaration {
            .name            = name.clone(),
            .macro_name      = rstd::move(macro),
            .default_enabled = specification->default_enabled,
            .enables         = rstd::move(enables),
            .local_enables   = rstd::move(local_enables),
        });
    }
    return Ok(rstd::move(result));
}

auto parse_runnable_targets(Option<Vec<wire::BinaryTarget>>  value,
                            lito::package::PackageTargetKind kind,
                            ref<str>                         key,
                            PackageLanguage                  language)
    -> ManifestSchemaResult<Vec<PackageTargetManifest>> {
    return parse_runnable_targets_impl(rstd::move(value), kind, key, language);
}

auto parse_runnable_targets(Option<Vec<wire::CdylibTarget>>  value,
                            lito::package::PackageTargetKind kind,
                            ref<str>                         key,
                            PackageLanguage                  language)
    -> ManifestSchemaResult<Vec<PackageTargetManifest>> {
    return parse_runnable_targets_impl(rstd::move(value), kind, key, language);
}

auto parse_runnable_targets(Option<Vec<wire::TestTarget>>    value,
                            lito::package::PackageTargetKind kind,
                            ref<str>                         key,
                            PackageLanguage                  language)
    -> ManifestSchemaResult<Vec<PackageTargetManifest>> {
    return parse_runnable_targets_impl(rstd::move(value), kind, key, language);
}

auto parse_runnable_targets(Option<Vec<wire::BenchmarkTarget>> value,
                            lito::package::PackageTargetKind   kind,
                            ref<str>                           key,
                            PackageLanguage                    language)
    -> ManifestSchemaResult<Vec<PackageTargetManifest>> {
    return parse_runnable_targets_impl(rstd::move(value), kind, key, language);
}

auto parse_runnable_targets(Option<Vec<wire::ExampleTarget>> value,
                            lito::package::PackageTargetKind kind,
                            ref<str>                         key,
                            PackageLanguage                  language)
    -> ManifestSchemaResult<Vec<PackageTargetManifest>> {
    return parse_runnable_targets_impl(rstd::move(value), kind, key, language);
}
