module;
#include <rstd/macro.hpp>

module lito.driver:build.generated.npm;

import rstd.json;
import :build.generated;

using namespace rstd::prelude;
using namespace rstd::literals;
using namespace lito::system;

namespace lito
{
struct NpmActionWorkspace {
    PathBuf      working_directory;
    PathBuf      pnp_manifest;
    Vec<PathBuf> inputs;
};

auto pnp_pair(Json key, Json value) -> Json {
    auto pair = rstd::json::Array::with_capacity(usize(2));
    pair.push(rstd::move(key));
    pair.push(rstd::move(value));
    return Json::Array(rstd::move(pair));
}

auto pnp_package(Json              name,
                 Json              reference,
                 String            location,
                 rstd::json::Array dependencies,
                 bool              project) -> Json {
    auto info = rstd::json::Map::make();
    info.insert("packageLocation"_Str, Json::String(rstd::move(location)));
    info.insert("packageDependencies"_Str, Json::Array(rstd::move(dependencies)));
    info.insert("linkType"_Str, Json::String(project ? "SOFT"_Str : "HARD"_Str));
    auto instances = rstd::json::Array::make();
    instances.push(pnp_pair(rstd::move(reference), Json::Object(rstd::move(info))));
    return pnp_pair(rstd::move(name), Json::Array(rstd::move(instances)));
}

auto npm_pnp_manifest(const NpmDependencySet& set, ref<rstd::path::Path> directory)
    -> BuildScriptResult<String> {
    auto registry     = rstd::json::Array::make();
    auto dependencies = rstd::json::Array::make();
    auto references   = rstd::collections::BTreeMap<String, String>::make();
    for (const auto& item : set.roots)
        references.insert(item.input.source->name.clone(), item.input.source->identity.clone());
    for (const auto& item : set.roots) {
        const auto& root     = item.input;
        const auto& source   = *root.source;
        auto        relative = rstd::path::lexically_relative(directory, root.path.as_path());
        if (relative.is_none() || relative->as_path().to_str().is_none())
            return Err(BuildScriptError::Message(
                rstd::format("cannot represent npm package location '{}'", root.path.as_path())));
        auto path = relative->as_path().to_string_lossy();
#if defined(RSTD_OS_WINDOWS)
        replace_all(path, "\\"_str, "/"_str);
#endif
        auto location = path.as_str().starts_with("../"_str) ? String::make() : "./"_Str;
        location.push_str(path.as_str());
        location.push_ascii('/');
        auto imports = rstd::json::Array::make();
        for (const auto& name : item.package->imports) {
            auto reference = references.get(name.as_str());
            if (! reference)
                return Err(BuildScriptError::Message(
                    rstd::format("missing npm package '{}' required by '{}'",
                                 name.as_str(),
                                 source.name.as_str())));
            imports.push(pnp_pair(Json::String(name.clone()), Json::String((*reference)->clone())));
        }
        if (item.package->direct)
            dependencies.push(
                pnp_pair(Json::String(source.name.clone()), Json::String(source.identity.clone())));
        registry.push(pnp_package(Json::String(source.name.clone()),
                                  Json::String(source.identity.clone()),
                                  rstd::move(location),
                                  rstd::move(imports),
                                  false));
    }
    registry.push(
        pnp_package(Json::Null(), Json::Null(), "./"_Str, rstd::move(dependencies), true));
    auto manifest = rstd::json::Map::make();
    manifest.insert("enableTopLevelFallback"_Str, Json::Bool(false));
    manifest.insert("packageRegistryData"_Str, Json::Array(rstd::move(registry)));
    return Ok(rstd::json::to_string(Json::Object(rstd::move(manifest))));
}

template<class Result>
auto npm_action_io(Result result, ref<str> operation, ref<rstd::path::Path> path)
    -> BuildScriptResult<empty> {
    if (result.is_err())
        return Err(BuildScriptError::Io(
            String::make(operation), PathBuf::from(path), rstd::move(result).unwrap_err()));
    return Ok(empty {});
}

auto stage_npm_input(ref<rstd::path::Path> source,
                     ref<rstd::path::Path> destination,
                     ref<rstd::path::Path> cwd) -> BuildScriptResult<empty> {
    auto parent = destination.parent().unwrap();
    rstd_try(
        npm_action_io(rstd::fs::create_dir_all(parent), "create npm input parent"_str, parent));
    auto walk = rstd::fs::WalkDir::make(source).follow_root_links(false).into_cursor();
    while (auto item = walk.next()) {
        if (item->is_err())
            return Err(build_walk_error("enumerate npm action inputs"_str, item->unwrap_err()));
        auto entry = item->unwrap();
        auto path  = PathBuf::from(destination);
        if (entry.depth() != usize {}) path.push(entry.relative_path());
        auto type = entry.file_type();
        if (type.is_dir())
            rstd_try(npm_action_io(rstd::fs::create_dir_all(path.as_path()),
                                   "create npm action directory"_str,
                                   path.as_path()));
        else if (type.is_file()) {
            if (path.as_path().parent().unwrap() == cwd) {
                auto name = path.as_path().file_name().unwrap().to_string_lossy();
                name.as_mut_str().make_ascii_lowercase();
                if (name == ".pnp.data.json"_str || name == ".pnp.cjs"_str || name == ".pnp.js"_str)
                    return Err(BuildScriptError::BuildToolAction(BuildToolActionError::InvalidInput(
                        PathBuf::from(entry.path()),
                        "npm action input shadows the generated PnP manifest"_Str)));
            }
            rstd_try(npm_action_io(rstd::fs::copy(entry.path(), path.as_path()),
                                   "copy npm action input"_str,
                                   path.as_path()));
        } else
            return Err(BuildScriptError::BuildToolAction(BuildToolActionError::InvalidInput(
                PathBuf::from(entry.path()),
                "npm inputs must be regular files or directories"_Str)));
    }
    return Ok(empty {});
}

auto prepare_npm_action(const RegisteredAction& action,
                        ref<rstd::path::Path>   action_root,
                        ref<rstd::path::Path>   generated_root)
    -> BuildScriptResult<NpmActionWorkspace> {
    auto workspace = PathBuf::from(action_root).join("npm"_str);
    auto root      = workspace.as_path();
    auto exists    = rstd::fs::exists(root);
    if (exists.is_err())
        return Err(BuildScriptError::Io("inspect npm action workspace"_Str,
                                        workspace.clone(),
                                        rstd::move(exists).unwrap_err()));
    if (*exists)
        rstd_try(
            npm_action_io(rstd::fs::remove_dir_all(root), "reset npm action workspace"_str, root));
    auto cwd = workspace.join("src"_str);
    rstd_try(npm_action_io(
        rstd::fs::create_dir_all(cwd.as_path()), "create npm action workspace"_str, cwd.as_path()));
    auto inputs = Vec<PathBuf>::with_capacity(action.inputs.len());
    for (const auto& input : action.inputs) {
        auto path   = input.path.as_path();
        auto staged = PathBuf::make();
        if (root.strip_prefix(path).is_some())
            return Err(BuildScriptError::BuildToolAction(BuildToolActionError::InvalidInput(
                input.path.clone(), "npm action input contains its own workspace"_Str)));
        if (input.producer.is_some()) {
            auto relative = path.strip_prefix(generated_root);
            if (relative.is_none())
                return Err(BuildScriptError::Message("npm input escapes generated root"_Str));
            staged = workspace.join("generated"_str).join(*relative);
        } else if (auto relative = path.strip_prefix(action.working_directory.as_path());
                   relative.is_some()) {
            staged = cwd.join(*relative);
        } else {
            staged = workspace.join("external"_str)
                         .join(rstd::format("{}", inputs.len()).as_str())
                         .join(path.file_name().unwrap());
        }
        rstd_try(stage_npm_input(path, staged.as_path(), cwd.as_path()));
        inputs.push(rstd::move(staged));
    }
    auto write = [&](ref<str> name, ref<str> data) {
        auto file = workspace.join(name);
        return npm_action_io(rstd::fs::write_atomic(file.as_path(), data.as_bytes()),
                             "write npm action configuration"_str,
                             file.as_path());
    };
    // esbuild resolves inherited TypeScript paths and browser aliases before PnP.
    rstd_try(write("tsconfig.json"_str, "{}"_str));
    rstd_try(write("package.json"_str, R"({"browser":{}})"_str));
    auto           manifest = rstd_try(npm_pnp_manifest(*action.npm, root));
    constexpr auto name     = ".pnp.data.json"_str;
    rstd_try(write(name, manifest.as_str()));
    return Ok(NpmActionWorkspace { .working_directory = rstd::move(cwd),
                                   .pnp_manifest      = workspace.join(name),
                                   .inputs            = rstd::move(inputs) });
}
} // namespace lito
