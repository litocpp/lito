export module lito.core:manifest.source_convention;

import rstd;
import :manifest.error;
import :manifest.locator;

using namespace rstd::prelude;
using namespace rstd::literals;

export namespace lito::manifest
{

auto c_manifest_source(ref<rstd::path::Path> path) noexcept -> bool {
    auto extension = path.extension();
    if (extension.is_none()) return false;
    auto text = (*extension).to_str();
    if (text.is_none()) return false;
    return *text == "c"_str;
}

auto cpp_manifest_source(ref<rstd::path::Path> path) noexcept -> bool {
    auto extension = path.extension();
    if (extension.is_none()) return false;
    auto text = (*extension).to_str();
    if (text.is_none()) return false;
    return *text == "cppm"_str || *text == "cpp"_str || *text == "cc"_str || *text == "cxx"_str ||
           *text == "mm"_str;
}

auto objective_cpp_manifest_source(ref<rstd::path::Path> path) noexcept -> bool {
    auto extension = path.extension();
    if (extension.is_none()) return false;
    auto text = (*extension).to_str();
    return text.is_some() && *text == "mm"_str;
}

auto supported_manifest_source(ref<rstd::path::Path> path) noexcept -> bool {
    return c_manifest_source(path) || cpp_manifest_source(path);
}

class ConventionalSourceFiles {
    rstd::fs::WalkCursor walk_;

public:
    explicit ConventionalSourceFiles(ref<rstd::path::Path> directory)
        : walk_(rstd::fs::WalkDir::make(directory).into_cursor()) {}

    auto next() & [[clang::lifetimebound]] -> ManifestLocatorResult<Option<ref<rstd::path::Path>>> {
        while (auto item = walk_.next()) {
            if (item->is_err()) {
                auto error = item->unwrap_err();
                auto path  = rstd::path::PathBuf::from(error.path());
                return Err(ManifestLocatorError::Io("enumerate source directory"_Str,
                                                    rstd::move(path),
                                                    rstd::move(error).into_io_error().unwrap()));
            }
            auto entry = item->unwrap();
            auto path  = entry.path();
            auto type  = entry.file_type();
            if (entry.depth() == usize {}) {
                if (type.is_symlink()) {
                    auto meta = rstd::fs::metadata(path);
                    if (meta.is_err())
                        return Err(ManifestLocatorError::Io("inspect source directory"_Str,
                                                            rstd::path::PathBuf::from(path),
                                                            meta.unwrap_err()));
                    type = meta->file_type();
                }
                if (! type.is_dir())
                    return Err(ManifestLocatorError::NotDirectory(rstd::path::PathBuf::from(path)));
                continue;
            }
            if (type.is_dir()) {
                auto manifest = try_locate_manifest(path);
                if (manifest.is_err()) return Err(manifest.unwrap_err());
                if (manifest->is_some()) walk_.skip_current_dir();
            } else if (type.is_file() && supported_manifest_source(path)) {
                return Ok(Some(path));
            }
        }
        return Ok(None());
    }
};

auto runnable_manifest_source(ref<rstd::path::Path> path) noexcept -> bool {
    auto extension = path.extension();
    if (extension.is_none()) return false;
    auto text = (*extension).to_str();
    if (text.is_none()) return false;
    return *text == "cpp"_str || *text == "cc"_str || *text == "cxx"_str;
}

} // namespace lito::manifest
