export module lito.driver:install.path;

import rstd;
import lito.core;

using namespace rstd::prelude;
using namespace rstd::literals;

export namespace lito
{

auto default_native_library_directory(lito::artifact::Format format) -> Option<ref<str>> {
    if (format == lito::artifact::Format::PeCoff) return Some("bin"_str);
    if (format == lito::artifact::Format::MachO) return Some("lib"_str);
    return None();
}

auto default_native_library_destination(lito::artifact::Format format, ref<rstd::path::Path> name)
    -> Option<PathBuf> {
    auto directory = default_native_library_directory(format);
    if (directory.is_none()) return None();
    return Some(PathBuf::from(*directory).join(name));
}

auto install_relative_destination_is_valid(ref<rstd::path::Path> path) -> bool {
    if (path.is_empty() || path.is_absolute() || path.has_root()) return false;
    auto components = path.components();
    auto first      = true;
    for (auto component : components) {
        if (! component.is_normal()) return false;
        if (first && component.as_os_str().to_str() == Some(".lito"_str)) return false;
        first = false;
    }
    return ! first;
}

auto install_path_is_under_bin(ref<rstd::path::Path> path) -> bool {
    auto components = path.components();
    auto first      = components.next();
    return first.is_some() && first->is_normal() && first->as_os_str().to_str() == Some("bin"_str);
}

auto install_path_is_under_managed_metadata(ref<rstd::path::Path> path) -> bool {
    auto components = path.components();
    auto first      = components.next();
    if (first.is_none() || ! first->is_normal()) return false;
    auto       name     = first->as_os_str().to_str();
    const auto reserved = "packages"_str;
    if (name.is_none() || name->len() != reserved.len()) return false;
    for (usize index {}; index < reserved.len(); ++index) {
        auto byte = (*name)[index];
        if (byte >= u8('A') && byte <= u8('Z')) byte += u8('a' - 'A');
        if (byte != reserved[index]) return false;
    }
    return true;
}

using InstallRuntimeSearchPathResult = Result<lito::artifact::OriginRelativeRuntimePath, String>;

auto install_runtime_search_path(ref<rstd::path::Path> artifact_destination,
                                 ref<rstd::path::Path> asset_destination)
    -> InstallRuntimeSearchPathResult {
    if (! install_relative_destination_is_valid(artifact_destination)) {
        return Err(
            rstd::format("install artifact destination '{}' is unsafe", artifact_destination));
    }
    if (! install_relative_destination_is_valid(asset_destination)) {
        return Err(rstd::format("install asset destination '{}' is unsafe", asset_destination));
    }
    auto artifact_parent = PathBuf::make();
    auto parent          = artifact_destination.parent();
    if (parent.is_some()) artifact_parent = PathBuf::from(*parent);
    auto relative = rstd::path::lexically_relative(artifact_parent.as_path(), asset_destination);
    if (relative.is_none()) {
        return Err(rstd::format("install artifact destination '{}' and asset destination '{}' "
                                "have no lexical relation",
                                artifact_destination,
                                asset_destination));
    }
    return lito::artifact::make_origin_relative_runtime_path(rstd::move(relative).unwrap());
}

} // namespace lito
