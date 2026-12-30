module;
#include <rstd/macro.hpp>

module lito.driver:npm;

import rstd;
import rstd.json;
import licrypto;
import lito.core;
import lito.cpp;
import lito.system;
import lito.tools;
import :project.error;
import :source.acquisition;

using namespace rstd::prelude;
using namespace rstd::literals;

namespace lito::npm
{

using Json = rstd::json::Value;

auto string_field(const Json& document, ref<str> field) -> Result<ref<str>, String> {
    auto member = document.get(field);
    if (member.is_some()) {
        auto text = (*member)->as_str();
        if (text.is_some()) return Ok(*text);
    }
    return Err(rstd::format("expected a string for '{}'", field));
}

struct PackageInfo {
    Json      document;
    Vec<Edge> edges;
};

auto read_package(slice<u8> contents, ref<str> name, ref<str> version)
    -> Result<PackageInfo, String> {
    auto parsed = rstd::json::from_slice(
        contents, rstd::json::ParseOptions { .reject_duplicate_keys = true });
    if (parsed.is_err())
        return Err(rstd::format("invalid npm package JSON: {}", rstd::move(parsed).unwrap_err()));
    auto document = rstd::move(parsed).unwrap();
    if (rstd_try(string_field(document, "name"_str)) != name ||
        rstd_try(string_field(document, "version"_str)) != version)
        return Err(rstd::format("package identity does not match {}@{}", name, version));

    auto edges = Vec<Edge>::make();
    for (auto key : { "dependencies"_str, "optionalDependencies"_str, "peerDependencies"_str }) {
        auto field = document.get(key);
        if (field.is_none()) continue;
        auto dependencies = (*field)->as_object();
        if (dependencies.is_none()) return Err(rstd::format("expected an object for '{}'", key));
        for (auto dependency : (*dependencies)->keys()) {
            auto target    = dependency->as_str();
            auto requested = rstd_try(string_field(**field, target));
            if (key == "optionalDependencies"_str || ! valid_name(target) ||
                ! valid_exact_version(requested))
                return Err(rstd::format("unsupported npm {} entry '{}' (expected a required "
                                        "package at an exact version)",
                                        key,
                                        target));
            edges.push({ { String::make(target), String::make(requested) },
                         key == "peerDependencies"_str });
        }
    }
    if (auto meta = document.get("peerDependenciesMeta"_str); meta.is_some()) {
        auto entries = (*meta)->as_object();
        if (! entries) return Err("invalid npm peerDependenciesMeta"_Str);
        for (auto key : (*entries)->keys()) {
            auto entry = (*meta)->get(key->as_str()).unwrap();
            if (! entry->as_object()) return Err("invalid npm peer metadata"_Str);
            auto optional = entry->get("optional"_str);
            if (optional && (*optional)->as_bool() != Some(false))
                return Err(rstd::format("unsupported optional npm peer '{}'", key->as_str()));
        }
    }
    sort_edges(edges);
    for (auto key : { "bundleDependencies"_str, "bundledDependencies"_str }) {
        auto field = document.get(key);
        if (field.is_none() || (*field)->as_bool() == Some(false)) continue;
        auto list = (*field)->as_array();
        if (list.is_some() && (*list)->is_empty()) continue;
        return Err(rstd::format("unsupported npm '{}'", key));
    }
    auto scripts = document.get("scripts"_str);
    if (scripts.is_some()) {
        if ((*scripts)->as_object().is_none()) return Err("invalid npm scripts"_Str);
        for (auto hook : { "preinstall"_str, "install"_str, "postinstall"_str })
            if ((*scripts)->get(hook).is_some())
                return Err(rstd::format("unsupported npm lifecycle script '{}'", hook));
    }
    return Ok(PackageInfo { rstd::move(document), rstd::move(edges) });
}

auto resolve_release(const Requirement& requirement, tools::ToolResolver& tools)
    -> Result<Pin, String> {
    auto curl = tools.require(tools::Tool::Curl,
                              tools::command_tool_requirement(
                                  tools::HostToolCapability::HttpDownload, "npm resolve"_str));
    if (curl.is_err())
        return Err(rstd::format("cannot resolve curl: {}", rstd::move(curl).unwrap_err()));
    auto executable = curl->executable.as_path().to_str();
    if (executable.is_none()) return Err("invalid curl executable path"_Str);
    auto name    = requirement.name.as_str();
    auto version = requirement.version.as_str();
    auto scoped  = name.split_once("/"_str);
    auto path    = scoped.is_some() ? rstd::format("{}%2f{}", scoped->get<0>(), scoped->get<1>())
                                    : String::make(name);
    auto args    = Vec<String>::make();
    args.push(String::make(*executable));
    args.push("--disable"_Str);
    args.push("--fail"_Str);
    args.push("--silent"_Str);
    args.push("--show-error"_Str);
    args.push("--max-filesize"_Str);
    args.push("16777216"_Str);
    args.push("--"_Str);
    args.push(rstd::format("https://registry.npmjs.org/{}/{}", path.as_str(), version));
    auto result = lito::system::run_command(args, tools.environment());
    if (result.is_err())
        return Err(rstd::format("cannot query npmjs: {}", rstd::move(result).unwrap_err()));
    if (result->exit_code != i32 {})
        return Err(rstd::format("npmjs metadata request failed (curl {}): {}",
                                result->exit_code,
                                result->standard_error.as_str().trim_ascii()));
    auto metadata =
        rstd_try(read_package(result->standard_output.as_str().as_bytes(), name, version));
    auto dist = metadata.document.get("dist"_str);
    if (dist.is_none()) return Err("npmjs metadata is missing 'dist'"_Str);
    auto url    = rstd_try(parse_tarball_url(rstd_try(string_field(**dist, "tarball"_str))));
    auto digest = rstd_try(parse_integrity(rstd_try(string_field(**dist, "integrity"_str))));
    return Ok(Pin { requirement.name.clone(),
                    requirement.version.clone(),
                    rstd::move(url),
                    rstd::move(digest),
                    rstd::move(metadata.edges) });
}

auto direct_requirement(const Vec<Requirement>& declared, ref<str> name) -> const Requirement* {
    for (const auto& item : declared)
        if (item.name == name) return rstd::addressof(item);
    return nullptr;
}

auto resolve_dependencies(package::ResolvedPackageGraph&         graph,
                          const source::SourceResolutionOptions& options,
                          tools::ToolResolver&                   tools) -> ProjectResult<empty> {
    auto resolved = rstd::collections::BTreeMap<String, Pin>::make();
    for (auto& package : graph.packages) {
        const auto& declared = package.manifest.npm_dependencies;
        if (declared.is_empty()) continue;
        auto owner    = package.manifest.name.as_str();
        auto selected = rstd::collections::BTreeMap<String, String>::make();
        auto pending  = Vec<Requirement>::make();
        auto enqueue  = [&](const Requirement& requirement) -> ProjectResult<empty> {
            if (auto version = selected.get(requirement.name.as_str()); version.is_some()) {
                if (**version != requirement.version.as_str())
                    return Err(ProjectError::Message(
                        rstd::format("conflicting npm versions for '{} -> {}': {} and {}",
                                     owner,
                                     requirement.name.as_str(),
                                     (*version)->as_str(),
                                     requirement.version.as_str())));
                return Ok(empty {});
            }
            selected.insert(requirement.name.clone(), requirement.version.clone());
            pending.push(requirement.clone());
            return Ok(empty {});
        };
        for (const auto& root : declared) rstd_try(enqueue(root));
        for (usize index {}; index < pending.len(); ++index) {
            auto requirement = rstd::move(pending[index]);
            auto label =
                rstd::format("{}@{}", requirement.name.as_str(), requirement.version.as_str());
            const Pin* locked       = nullptr;
            bool       owner_locked = false;
            for (const auto& entry : options.npm_sources) {
                if (entry.pin.name != requirement.name.as_str() ||
                    entry.pin.version != requirement.version.as_str())
                    continue;
                if (locked != nullptr &&
                    (locked->sha512 != entry.pin.sha512 || ! locked->matches(entry.pin.edges)))
                    return Err(ProjectError::Message(rstd::format(
                        "conflicting npm integrity or dependencies for {}", label.as_str())));
                locked = rstd::addressof(entry.pin);
                if (entry.owner == owner) owner_locked = true;
            }
            if (! owner_locked && options.locked)
                return Err(ProjectError::Message(rstd::format(
                    "--locked has no npm source for '{} -> {}'", owner, label.as_str())));
            if (locked != nullptr) {
                package.npm.push(locked->clone());
            } else if (auto previous = resolved.get(label.as_str()); previous.is_some()) {
                package.npm.push((*previous)->clone());
            } else {
                if (options.sources.network == source::NetworkPolicy::Offline)
                    return Err(ProjectError::Message(
                        rstd::format("offline resolution requires a lock for '{} -> {}', run lito "
                                     "fetch online first",
                                     owner,
                                     label.as_str())));
                auto pin = resolve_release(requirement, tools);
                if (pin.is_err())
                    return Err(ProjectError::Message(rstd::format("npm '{} -> {}': {}",
                                                                  owner,
                                                                  label.as_str(),
                                                                  rstd::move(pin).unwrap_err())));
                resolved.insert(rstd::move(label), pin->clone());
                package.npm.push(rstd::move(pin).unwrap());
            }

            const auto& pin = package.npm.last().unwrap().get();
            for (const auto& edge : pin.edges) {
                if (! edge.peer) {
                    rstd_try(enqueue(edge.target));
                    continue;
                }
                auto provider = direct_requirement(declared, edge.target.name.as_str());
                if (! provider || provider->version != edge.target.version.as_str())
                    return Err(ProjectError::Message(rstd::format(
                        "npm '{} -> {}@{}' requires direct peer '{}@{}' in [npm-dependencies]",
                        owner,
                        pin.name.as_str(),
                        pin.version.as_str(),
                        edge.target.name.as_str(),
                        edge.target.version.as_str())));
            }
        }
    }
    return Ok(empty {});
}

auto prepare_roots(const package::ResolvedPackageGraph& graph,
                   const Vec<String>&                   selected,
                   tools::ToolResolver&                 tools,
                   const source::PackageSourceConfig&   config)
    -> ProjectResult<Vec<cpp::NpmSourceRoot>> {
    auto roots    = Vec<cpp::NpmSourceRoot>::make();
    auto prepared = rstd::collections::BTreeMap<String, usize>::make();
    for (usize index {}; index < graph.packages.len(); ++index) {
        const auto& package = graph.packages[index];
        auto        owner   = package.manifest.name.as_str();
        if (package.npm.is_empty() || ! selected.iter().any([&](auto name) {
                return *name == owner;
            }))
            continue;
        for (const auto& pin : package.npm) {
            auto label = rstd::format("{}@{}", pin.name.as_str(), pin.version.as_str());
            cpp::NpmSourceRoot node {
                .source  = { .package      = index,
                             .package_name = package.manifest.name.clone(),
                             .name         = pin.name.clone(),
                             .root         = {},
                             .identity     = {},
                             .cacheable    = false },
                .direct  = direct_requirement(package.manifest.npm_dependencies,
                                              pin.name.as_str()) != nullptr,
                .imports = {},
            };
            for (const auto& edge : pin.edges) {
                if (! node.imports.iter().any([&](auto name) {
                        return *name == edge.target.name.as_str();
                    }))
                    node.imports.push(edge.target.name.clone());
            }
            if (auto previous = prepared.get(label.as_str()); previous.is_some()) {
                const auto& root      = roots[**previous].source;
                node.source.root      = root.root.clone();
                node.source.identity  = root.identity.clone();
                node.source.cacheable = root.cacheable;
                roots.push(rstd::move(node));
                continue;
            }
            auto acquired =
                source::materialize_npm_archive(pin, tools, tools.environment(), config);
            if (acquired.is_err())
                return Err(ProjectError::Message(rstd::format("npm '{} -> {}': {}",
                                                              owner,
                                                              label.as_str(),
                                                              rstd::move(acquired).unwrap_err())));
            auto manifest =
                acquired->root.join(rstd::path::PathBuf::from("package.json"_str).as_path());
            auto bytes = rstd::fs::read(manifest.as_path());
            if (bytes.is_err())
                return Err(
                    ProjectError::Message(rstd::format("npm '{} -> {}': cannot read '{}': {}",
                                                       owner,
                                                       label.as_str(),
                                                       manifest.as_path(),
                                                       rstd::move(bytes).unwrap_err())));
            auto checked = read_package(bytes->as_slice(), pin.name.as_str(), pin.version.as_str());
            if (checked.is_err())
                return Err(ProjectError::Message(rstd::format("npm '{} -> {}': {}",
                                                              owner,
                                                              label.as_str(),
                                                              rstd::move(checked).unwrap_err())));
            if (! pin.matches(checked->edges))
                return Err(ProjectError::Message(
                    rstd::format("npm '{} -> {}': package dependencies do not match the lock",
                                 owner,
                                 label.as_str())));
            prepared.insert(label.clone(), roots.len());
            node.source.root = rstd::move(acquired->root);
            node.source.identity =
                rstd::format("npm:{}:{}", label.as_str(), acquired->identity.as_str());
            node.source.cacheable = acquired->cacheable;
            roots.push(rstd::move(node));
        }
    }
    return Ok(rstd::move(roots));
}

} // namespace lito::npm
