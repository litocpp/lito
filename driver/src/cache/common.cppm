module lito.driver:cache.common;

import rstd;
import rstd.json;
import lito.core;
import lito.cpp;
import lito.toolchain.common;
import lito.frontend;
import :build.layout;
import :cache.hash;
import :cache.error;

using namespace rstd::prelude;
using namespace rstd::literals;
using Json      = rstd::json::Value;
using JsonMap   = rstd::json::Map;
using JsonArray = rstd::json::Array;

namespace lito
{

inline constexpr auto CACHE_VERSION  = u64(5);
inline constexpr auto SCAN_RECIPE    = "lito-native-frontend-v18"_str;
inline constexpr auto COMPILE_RECIPE = "clang-compile-v6"_str;

auto cache_string(ref<str> value) -> Json {
    return Json::String(String::make(value));
}

auto cache_u64(u64 value) -> Json {
    return Json::Number(rstd::json::Number::from_u64(value));
}

auto cache_i64(i64 value) -> Json {
    return Json::Number(rstd::json::Number::from_i64(value));
}

auto cache_version(const Json& document) -> Option<u64> {
    auto version = document.get("version"_str);
    if (version.is_none()) return None();
    return (**version).as_u64();
}

auto path_string(ref<rstd::path::Path> path) -> CacheResult<String> {
    auto value = path.to_str();
    if (value.is_none()) {
        return Err(CacheError::Record(rstd::format("cache path '{}' is not valid UTF-8", path)));
    }
    return Ok(String::make(*value));
}

auto write_json(ref<rstd::path::Path> path, const Json& document) -> CacheResult<empty> {
    auto parent = path.parent();
    if (parent.is_none()) {
        return Err(CacheError::Record(rstd::format("cache path '{}' has no parent", path)));
    }
    auto created = rstd::fs::create_dir_all(*parent);
    if (created.is_err()) {
        return Err(CacheError::Io(
            "create directory"_Str, PathBuf::from(*parent), rstd::move(created).unwrap_err()));
    }
    auto text = rstd::json::to_string(
        document, rstd::json::FormatOptions { .pretty = true, .indent = usize(2) });
    text.push_ascii('\n');
    auto written = rstd::fs::write_atomic(path, text.as_str().as_bytes());
    if (written.is_err()) {
        return Err(CacheError::Io(
            "write record"_Str, PathBuf::from(path), rstd::move(written).unwrap_err()));
    }
    return Ok(empty {});
}

template<rstd::serde::Serializable T>
auto write_typed_json(ref<rstd::path::Path> path, const T& document) -> CacheResult<empty> {
    auto parent = path.parent();
    if (parent.is_none()) {
        return Err(CacheError::Record(rstd::format("cache path '{}' has no parent", path)));
    }
    auto created = rstd::fs::create_dir_all(*parent);
    if (created.is_err()) {
        return Err(CacheError::Io(
            "create directory"_Str, PathBuf::from(*parent), rstd::move(created).unwrap_err()));
    }
    auto text = rstd::json::encode_direct(
        document, rstd::json::FormatOptions { .pretty = true, .indent = usize(2) });
    if (text.is_err()) {
        return Err(CacheError::Record(
            rstd::format("serialize cache record: {}", rstd::move(text).unwrap_err())));
    }
    text->push_ascii('\n');
    auto written = rstd::fs::write_atomic(path, text->as_str().as_bytes());
    if (written.is_err()) {
        return Err(CacheError::Io(
            "write record"_Str, PathBuf::from(path), rstd::move(written).unwrap_err()));
    }
    return Ok(empty {});
}

struct CompileFileStamp {
    u64                            size {};
    u64                            device {};
    u64                            inode {};
    Option<rstd::time::SystemTime> modified;
    Option<rstd::time::SystemTime> changed;
    bool                           regular {};
};

struct FileFingerprint {
    PathBuf                  path;
    u64                      size {};
    String                   fingerprint;
    PathBuf                  physical;
    Option<CompileFileStamp> stamp;
    bool                     recheck_content {};
    bool                     volatile_macros {};

    auto clone() const -> FileFingerprint {
        return FileFingerprint {
            .path            = path.clone(),
            .size            = size,
            .fingerprint     = fingerprint.clone(),
            .physical        = physical.clone(),
            .stamp           = stamp,
            .recheck_content = recheck_content,
            .volatile_macros = volatile_macros,
        };
    }
};

auto file_json(const FileFingerprint& file) -> CacheResult<Json> {
    auto path = path_string(file.path.as_path());
    if (path.is_err()) return Err(rstd::move(path).unwrap_err());
    auto object = JsonMap::make();
    object.insert("fingerprint"_Str, cache_string(file.fingerprint.as_str()));
    object.insert("path"_Str, cache_string(path->as_str()));
    object.insert("size"_Str, cache_u64(file.size));
    return Ok(Json::Object(rstd::move(object)));
}

auto output_exists(ref<rstd::path::Path> path) -> CacheResult<bool> {
    auto exists = rstd::fs::exists(path);
    if (exists.is_err()) {
        return Err(CacheError::Io(
            "inspect output"_Str, PathBuf::from(path), rstd::move(exists).unwrap_err()));
    }
    return Ok(*exists);
}

auto output_content_hasher() -> lito::hash::Fnv1a64 {
    auto hash = lito::hash::Fnv1a64 {};
    hash.write_zero_terminated("lito-output-content-v1"_str);
    return hash;
}

auto output_content_digest(ref<rstd::path::Path> path) -> CacheResult<String> {
    auto opened = rstd::fs::File::open(path);
    if (opened.is_err()) {
        return Err(CacheError::Io(
            "open compiler output"_Str, PathBuf::from(path), rstd::move(opened).unwrap_err()));
    }
    auto file   = rstd::move(opened).unwrap();
    auto hash   = output_content_hasher();
    auto buffer = array<u8, 65536> {};
    while (true) {
        auto read = file.read(buffer.as_mut_slice());
        if (read.is_err()) {
            return Err(CacheError::Io(
                "read compiler output"_Str, PathBuf::from(path), rstd::move(read).unwrap_err()));
        }
        if (*read == usize {}) break;
        hash.write(slice<u8>::from_raw_parts(buffer.as_ptr(), *read));
    }
    return Ok(hash.hex64());
}

auto receipt_output_paths(const Json& document) -> Vec<PathBuf> {
    auto result  = Vec<PathBuf>::make();
    auto outputs = document.get("outputs"_str);
    if (outputs.is_none()) return result;
    const auto append = [&](const Json& output) {
        auto path = output.get("path"_str);
        if (path.is_none()) return;
        auto text = (**path).as_str();
        if (text.is_some()) result.push(PathBuf::from(*text));
    };
    for (auto key : { "bmi"_str, "object"_str, "archive"_str }) {
        auto output = (**outputs).get(key);
        if (output.is_some()) append(**output);
    }
    auto plugins = (**outputs).get("plugins"_str);
    if (plugins.is_some()) {
        auto list = (**plugins).as_array();
        if (list.is_some())
            for (const auto& output : **list) append(output);
    }
    return result;
}

auto read_receipt(ref<rstd::path::Path> path) -> CacheResult<Json> {
    auto exists = rstd::fs::exists(path);
    if (exists.is_err()) {
        return Err(CacheError::Io("inspect record"_Str, PathBuf::from(path), exists.unwrap_err()));
    }
    if (! *exists) return Ok(Json::Null());
    auto contents = rstd::fs::read_to_string(path);
    if (contents.is_err()) {
        return Err(CacheError::Io("read record"_Str, PathBuf::from(path), contents.unwrap_err()));
    }
    auto parsed = rstd::json::from_str(contents->as_str());
    if (parsed.is_err()) return Ok(Json::Null());
    return Ok(rstd::move(parsed).unwrap());
}

auto read_receipt_output_paths(ref<rstd::path::Path> path) -> CacheResult<Vec<PathBuf>> {
    auto record = read_receipt(path);
    if (record.is_err()) return Err(rstd::move(record).unwrap_err());
    return Ok(receipt_output_paths(*record));
}

auto remove_owned_output(ref<rstd::path::Path> path, ref<rstd::path::Path> owner_root)
    -> CacheResult<empty> {
    if (path.strip_prefix(owner_root).is_none()) {
        return Err(CacheError::Record(
            rstd::format("cache output '{}' is outside build root '{}'", path, owner_root)));
    }
    auto exists = rstd::fs::exists(path);
    if (exists.is_err()) {
        return Err(CacheError::Io("inspect output"_Str, PathBuf::from(path), exists.unwrap_err()));
    }
    if (! *exists) return Ok(empty {});
    auto removed = rstd::fs::remove_file(path);
    if (removed.is_err()) {
        return Err(CacheError::Io("remove output"_Str, PathBuf::from(path), removed.unwrap_err()));
    }
    return Ok(empty {});
}

auto collect_stale_records(ref<rstd::path::Path>                             directory,
                           const rstd::collections::BTreeMap<String, empty>& current,
                           ref<rstd::path::Path> owner_root) -> CacheResult<empty> {
    auto walk = rstd::fs::WalkDir::make(directory)
                    .follow_root_links(false)
                    .contents_first(true)
                    .into_cursor();
    while (auto item = walk.next()) {
        if (item->is_err()) {
            auto error = item->unwrap_err();
            auto path  = PathBuf::from(error.path());
            auto cause = rstd::move(error).into_io_error().unwrap();
            if (path.as_path() == directory &&
                cause.kind() == rstd::io::ErrorKind { rstd::io::ErrorKind::NotFound })
                return Ok(empty {});
            return Err(
                CacheError::Io("enumerate directory"_Str, rstd::move(path), rstd::move(cause)));
        }
        auto entry = item->unwrap();
        auto path  = entry.path();
        auto type  = entry.file_type();
        if (entry.depth() == usize {}) {
            if (! type.is_dir())
                return Err(
                    CacheError::Record(rstd::format("cache path '{}' must be a directory", path)));
            continue;
        }
        if (type.is_dir()) {
            auto removed = rstd::fs::remove_dir(path);
            if (removed.is_err() &&
                rstd::move(removed).unwrap_err().kind() !=
                    rstd::io::error::ErrorKind { rstd::io::error::ErrorKind::DirectoryNotEmpty }) {
                return Err(CacheError::Record(
                    rstd::format("cannot remove stale cache directory '{}'", path)));
            }
            continue;
        }
        if (! type.is_file()) continue;
        auto text = path_string(path);
        if (text.is_err()) return Err(rstd::move(text).unwrap_err());
        if (current.contains_key(text->as_str())) continue;
        auto outputs = read_receipt_output_paths(path);
        if (outputs.is_err()) return Err(rstd::move(outputs).unwrap_err());
        for (const auto& output : *outputs) {
            auto removed = remove_owned_output(output.as_path(), owner_root);
            if (removed.is_err()) return removed;
        }
        auto removed = rstd::fs::remove_file(path);
        if (removed.is_err()) {
            return Err(CacheError::Io(
                "remove stale record"_Str, PathBuf::from(path), rstd::move(removed).unwrap_err()));
        }
    }
    return Ok(empty {});
}

} // namespace lito

namespace lito
{

struct CachedArtifactIdentity {
    String recipe;
    String content;

    auto clone() const -> CachedArtifactIdentity {
        return CachedArtifactIdentity {
            .recipe  = recipe.clone(),
            .content = content.clone(),
        };
    }
};

class CacheEnvironment {
    String key_;
    String scan_key_;
    bool   force_refresh_ { false };

    friend class ScanCacheSession;
    friend class CompileCacheSession;
    friend class ArchiveCacheSession;

public:
    static auto create(const BuildLayout&      layout,
                       ref<rstd::path::Path>   owner_root,
                       ref<str>                profile,
                       const CompilerIdentity& compiler) -> CacheResult<CacheEnvironment> {
        auto owner           = path_string(owner_root);
        auto compiler_path   = path_string(compiler.path.as_path());
        auto c_compiler_path = path_string(compiler.c_path.as_path());
        auto resource        = path_string(compiler.resource_directory.as_path());
        if (owner.is_err()) return Err(rstd::move(owner).unwrap_err());
        if (compiler_path.is_err()) return Err(rstd::move(compiler_path).unwrap_err());
        if (c_compiler_path.is_err()) return Err(rstd::move(c_compiler_path).unwrap_err());
        if (resource.is_err()) return Err(rstd::move(resource).unwrap_err());

        auto identity = "lito-cache-environment-v2\n"_Str;
        identity.push_str(owner->as_str());
        identity.push_ascii('\n');
        identity.push_str(profile);
        identity.push_ascii('\n');
        identity.push_str(SCAN_RECIPE);
        identity.push_ascii('\n');
        identity.push_str(COMPILE_RECIPE);
        identity.push_ascii('\n');
        identity.push_str(compiler_path->as_str());
        identity.push_ascii('\n');
        identity.push_str(compiler.version.as_str());
        identity.push_ascii('\n');
        identity.push_str(c_compiler_path->as_str());
        identity.push_ascii('\n');
        identity.push_str(compiler.c_version.as_str());
        identity.push_ascii('\n');
        identity.push_str(compiler.target.as_str());
        identity.push_ascii('\n');
        identity.push_str(compiler.build_identity.as_str());
        identity.push_ascii('\n');
        identity.push_str(resource->as_str());
        identity.push_ascii('\n');
        identity.push_str(rstd::format("{}\n{}\n{}",
                                       compiler.size,
                                       compiler.modified_seconds,
                                       compiler.modified_nanoseconds)
                              .as_str());
        identity.push_ascii('\n');
        identity.push_str(rstd::format("{}\n{}\n{}",
                                       compiler.c_size,
                                       compiler.c_modified_seconds,
                                       compiler.c_modified_nanoseconds)
                              .as_str());
        auto key = cache::text_identity("lito-cache-environment-key-v2"_str, identity.as_str());

        auto scan_identity = "lito-scan-cache-environment-v1\n"_Str;
        scan_identity.push_str(owner->as_str());
        scan_identity.push_ascii('\n');
        scan_identity.push_str(SCAN_RECIPE);
        scan_identity.push_ascii('\n');
        scan_identity.push_str(compiler_path->as_str());
        scan_identity.push_ascii('\n');
        scan_identity.push_str(compiler.version.as_str());
        scan_identity.push_ascii('\n');
        scan_identity.push_str(c_compiler_path->as_str());
        scan_identity.push_ascii('\n');
        scan_identity.push_str(compiler.c_version.as_str());
        scan_identity.push_ascii('\n');
        scan_identity.push_str(compiler.target.as_str());
        scan_identity.push_ascii('\n');
        scan_identity.push_str(compiler.build_identity.as_str());
        scan_identity.push_ascii('\n');
        scan_identity.push_str(resource->as_str());
        scan_identity.push_ascii('\n');
        scan_identity.push_str(rstd::format("{}\n{}\n{}",
                                            compiler.size,
                                            compiler.modified_seconds,
                                            compiler.modified_nanoseconds)
                                   .as_str());
        scan_identity.push_ascii('\n');
        scan_identity.push_str(rstd::format("{}\n{}\n{}",
                                            compiler.c_size,
                                            compiler.c_modified_seconds,
                                            compiler.c_modified_nanoseconds)
                                   .as_str());
        auto scan_key =
            cache::text_identity("lito-scan-cache-environment-key-v1"_str, scan_identity.as_str());

        auto compiler_json = JsonMap::make();
        compiler_json.insert("modified-nanoseconds"_Str,
                             cache_u64(as_cast<u64>(compiler.modified_nanoseconds)));
        compiler_json.insert("modified-seconds"_Str, cache_i64(compiler.modified_seconds));
        compiler_json.insert("path"_Str, cache_string(compiler_path->as_str()));
        compiler_json.insert("build-identity"_Str, cache_string(compiler.build_identity.as_str()));
        compiler_json.insert("resource-directory"_Str, cache_string(resource->as_str()));
        compiler_json.insert("size"_Str, cache_u64(compiler.size));
        compiler_json.insert("target"_Str, cache_string(compiler.target.as_str()));
        compiler_json.insert("version"_Str, cache_string(compiler.version.as_str()));
        compiler_json.insert("c-path"_Str, cache_string(c_compiler_path->as_str()));
        compiler_json.insert("c-version"_Str, cache_string(compiler.c_version.as_str()));
        compiler_json.insert("c-size"_Str, cache_u64(compiler.c_size));
        compiler_json.insert("c-modified-seconds"_Str, cache_i64(compiler.c_modified_seconds));
        compiler_json.insert("c-modified-nanoseconds"_Str,
                             cache_u64(as_cast<u64>(compiler.c_modified_nanoseconds)));

        auto root = JsonMap::make();
        root.insert("compile-recipe"_Str, cache_string(COMPILE_RECIPE));
        root.insert("compiler"_Str, Json::Object(rstd::move(compiler_json)));
        root.insert("key"_Str, cache_string(key.as_str()));
        root.insert("owner-root"_Str, cache_string(owner->as_str()));
        root.insert("profile"_Str, cache_string(profile));
        root.insert("scan-recipe"_Str, cache_string(SCAN_RECIPE));
        root.insert("version"_Str, cache_u64(CACHE_VERSION));
        auto desired = Json::Object(rstd::move(root));
        auto path    = layout.cache_environment(key.as_str());

        auto refresh = false;
        auto exists  = rstd::fs::exists(path.as_path());
        if (exists.is_err()) {
            return Err(CacheError::Io("inspect environment"_Str,
                                      PathBuf::from(path.as_path()),
                                      rstd::move(exists).unwrap_err()));
        }
        if (*exists) {
            auto contents = rstd::fs::read_to_string(path.as_path());
            if (contents.is_err()) {
                return Err(CacheError::Io("read environment"_Str,
                                          PathBuf::from(path.as_path()),
                                          rstd::move(contents).unwrap_err()));
            }
            auto parsed = rstd::json::from_str(contents->as_str());
            if (parsed.is_err()) {
                auto written = write_json(path.as_path(), desired);
                if (written.is_err()) return Err(rstd::move(written).unwrap_err());
                refresh = true;
            } else if (*parsed != desired) {
                auto version = cache_version(*parsed);
                if (version.is_some() && *version == CACHE_VERSION) {
                    return Err(CacheError::Record(
                        rstd::format("cache environment key collision at '{}'", path.as_path())));
                }
                auto written = write_json(path.as_path(), desired);
                if (written.is_err()) return Err(rstd::move(written).unwrap_err());
                refresh = true;
            }
        } else {
            auto written = write_json(path.as_path(), desired);
            if (written.is_err()) return Err(rstd::move(written).unwrap_err());
            refresh = true;
        }
        auto result           = CacheEnvironment {};
        result.key_           = rstd::move(key);
        result.scan_key_      = rstd::move(scan_key);
        result.force_refresh_ = refresh;
        return Ok(rstd::move(result));
    }

    auto key() const -> ref<str> { return key_.as_str(); }
};

auto json_member(ref<Json> value, ref<str> key) -> Option<ref<Json>> {
    auto member = value->get(key);
    return member.is_some() ? Some(*member) : Option<ref<Json>> {};
}

auto json_text(ref<Json> value, ref<str> key) -> Option<ref<str>> {
    auto member = json_member(value, key);
    return member.is_some() ? (**member).as_str() : Option<ref<str>> {};
}

auto json_number(ref<Json> value, ref<str> key) -> Option<u64> {
    auto member = json_member(value, key);
    return member.is_some() ? (**member).as_u64() : Option<u64> {};
}

auto json_array(ref<Json> value, ref<str> key) -> Option<ref<JsonArray>> {
    auto member = json_member(value, key);
    return member.is_some() ? (**member).as_array() : Option<ref<JsonArray>> {};
}

auto json_path(ref<Json> value) -> Option<PathBuf> {
    auto text = value->as_str();
    return text.is_some() ? Some(PathBuf::from(*text)) : Option<PathBuf> {};
}

} // namespace lito
