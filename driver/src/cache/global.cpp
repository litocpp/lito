module;
#include <rstd/macro.hpp>

module lito.driver;

import rstd;
import rstd.json;
import licrypto;
import lito.core;
import :cache.common;
import :cache.compile_result;
import :cache.global;

using namespace rstd::prelude;
using namespace rstd::literals;
using ErrorKind    = rstd::io::error::ErrorKind;
using File         = rstd::fs::File;
using FileLock     = rstd::fs::FileLock;
using FileLockMode = rstd::fs::FileLockMode;

namespace lito
{

auto global_cache_path(ref<Path> root, ref<str> name) -> PathBuf {
    return PathBuf::from(root).join(PathBuf::from(name).as_path());
}

auto global_cache_operation(ref<str> operation, ref<Path> path) {
    return [operation, path](rstd::io::error::Error error) -> CacheError {
        return CacheError::Io(String::make(operation), PathBuf::from(path), rstd::move(error));
    };
}

auto global_cache_hex(ref<str> text, usize size) -> bool {
    if (text.len() != size) return false;
    for (auto byte : text.as_bytes()) {
        auto value = byte.to_primitive();
        if ((value < '0' || value > '9') && (value < 'a' || value > 'f')) return false;
    }
    return true;
}

auto global_cache_shard(ref<str> key) -> ref<str> {
    return key.get(usize(), usize(2)).unwrap();
}

auto global_cache_entry(ref<Path> root, ref<str> key) -> PathBuf {
    auto directory = global_cache_path(root, global_cache_shard(key));
    return global_cache_path(directory.as_path(), key);
}

auto global_cache_lock(ref<Path> root, ref<str> name, FileLockMode mode, bool try_only = false)
    -> CacheResult<Option<FileLock>> {
    auto directory = global_cache_path(root, "locks"_str);
    rstd_try(
        rstd::fs::create_dir_all(directory.as_path())
            .map_err(global_cache_operation("create lock directory"_str, directory.as_path())));
    auto path  = global_cache_path(directory.as_path(), name);
    auto file  = rstd_try(File::options()
                              .read(true)
                              .write(true)
                              .create(true)
                              .open(path.as_path())
                              .map_err(global_cache_operation("open lock"_str, path.as_path())));
    auto error = global_cache_operation("lock"_str, path.as_path());
    if (try_only) return FileLock::try_acquire(rstd::move(file), mode).map_err(error);
    return Ok(Some(rstd_try(FileLock::acquire(rstd::move(file), mode).map_err(error))));
}

auto global_cache_present(ref<Path> path) -> CacheResult<bool> {
    auto metadata = rstd::fs::symlink_metadata(path);
    if (metadata.is_ok()) return Ok(true);
    auto error = rstd::move(metadata).unwrap_err();
    if (error.kind() == ErrorKind { ErrorKind::NotFound }) return Ok(false);
    return Err(global_cache_operation("inspect global cache entry"_str, path)(rstd::move(error)));
}

class GlobalCacheWorkDirectory {
    FileLock lock_;
    PathBuf  path_;

    GlobalCacheWorkDirectory(FileLock lock, PathBuf path)
        : lock_(rstd::move(lock)), path_(rstd::move(path)) {}

public:
    GlobalCacheWorkDirectory(GlobalCacheWorkDirectory&& other) noexcept
        : lock_(rstd::move(other.lock_)), path_(rstd::exchange(other.path_, PathBuf::make())) {}

    ~GlobalCacheWorkDirectory() {
        if (! path_.is_empty()) (void)rstd::fs::remove_dir_all(path_.as_path());
    }

    auto path() const noexcept -> ref<Path> { return path_.as_path(); }

    static auto create(ref<Path> root) -> CacheResult<GlobalCacheWorkDirectory> {
        auto locked = rstd_try(global_cache_lock(root, "work"_str, FileLockMode::Shared));
        auto work   = global_cache_path(root, "work"_str);
        rstd_try(rstd::fs::create_dir_all(work.as_path())
                     .map_err(global_cache_operation("create work directory"_str, work.as_path())));
        auto now = rstd::time::SystemTime::now().as_unix_time();
        for (usize attempt; attempt < usize(64); ++attempt) {
            auto name = rstd::format(
                "{}-{}-{}-{}", rstd::process::id(), now.seconds, now.nanoseconds, attempt);
            auto path = global_cache_path(work.as_path(), name.as_str());
            auto made = rstd::fs::create_dir(path.as_path());
            if (made.is_ok()) {
                return Ok(GlobalCacheWorkDirectory(rstd::move(locked).unwrap(), rstd::move(path)));
            }
            auto error = rstd::move(made).unwrap_err();
            if (error.kind() == ErrorKind { ErrorKind::AlreadyExists }) continue;
            return Err(global_cache_operation("reserve work directory"_str,
                                              path.as_path())(rstd::move(error)));
        }
        return Err(CacheError::Record("cannot reserve global cache work directory"_Str));
    }
};

struct GlobalCacheDigest {
    String sha256;
    String project_digest;
    u64    size {};
};

auto global_cache_regular(ref<Path> path) -> bool {
    auto metadata = rstd::fs::symlink_metadata(path);
    return metadata.is_ok() && metadata->is_file();
}

auto global_cache_digest(ref<Path> path, File* destination = nullptr)
    -> CacheResult<GlobalCacheDigest> {
    auto file =
        rstd_try(File::open(path).map_err(global_cache_operation("open artifact"_str, path)));
    auto hash    = rstd_try(licrypto::Sha256::make());
    auto project = output_content_hasher();
    auto buffer  = array<u8, 65536> {};
    auto size    = u64();
    while (true) {
        auto count = rstd_try(file.read(buffer.as_mut_slice())
                                  .map_err(global_cache_operation("read artifact"_str, path)));
        if (count == usize()) break;
        auto content = buffer.as_slice()[rstd::iter::Range<usize> { usize(), count }];
        rstd_try(hash.update(content));
        if (destination != nullptr) {
            project.write(content);
            rstd_try(destination->write_all(content).map_err(
                global_cache_operation("copy artifact"_str, path)));
        }
        size += count.as_cast<u64>();
    }
    if (destination != nullptr) {
        rstd_try(destination->flush().map_err(global_cache_operation("flush artifact"_str, path)));
    }
    auto digest = rstd_try(rstd::move(hash).finalize());
    return Ok(GlobalCacheDigest {
        .sha256         = licrypto::sha256_hex(digest),
        .project_digest = destination != nullptr ? project.hex64() : String::make(),
        .size           = size,
    });
}

void record_compile_digest(CompileOutputDigests& outputs, ref<str> role, GlobalCacheDigest digest) {
    if (role == "object"_str) {
        outputs.object_digest = Some(rstd::move(digest.project_digest));
    } else if (role == "bmi"_str) {
        outputs.bmi_digest = Some(rstd::move(digest.project_digest));
        outputs.bmi_sha256 = Some(rstd::move(digest.sha256));
    } else {
        outputs.plugin_digests.insert(String::make(role), rstd::move(digest.project_digest));
    }
}

auto global_cache_record(ref<Path> entry, ref<str> key) -> Option<Json> {
    auto metadata = rstd::fs::symlink_metadata(entry);
    if (metadata.is_err() || ! metadata->is_dir()) return None();
    auto path = global_cache_path(entry, "entry.json"_str);
    if (! global_cache_regular(path.as_path())) return None();
    auto text = rstd::fs::read_to_string(path.as_path());
    if (text.is_err()) return None();
    auto value = rstd::json::from_str(text->as_str());
    if (value.is_err()) return None();
    auto version = cache_version(*value);
    auto action  = json_text(ref<Json>::from_raw_parts(&*value), "action"_str);
    if (version.is_none() || *version != u64(1) || action.is_none() || *action != key) {
        return None();
    }
    return Some(rstd::move(value).unwrap());
}

auto global_cache_plugin_role(ref<str> role) -> bool {
    auto digest = role.strip_prefix("plugin-"_str);
    return digest.is_some() && global_cache_hex(*digest, usize(64));
}

auto global_cache_outputs_valid(slice<GlobalCacheFile> outputs) -> bool {
    auto has_primary = false;
    for (usize i {}; i < outputs.len(); ++i) {
        const auto& output = outputs[i];
        if (output.role == "object"_str || output.role == "bmi"_str)
            has_primary = true;
        else if (! global_cache_plugin_role(output.role))
            return false;
        for (usize j {}; j < i; ++j) {
            if (output.role == outputs[j].role || output.path == outputs[j].path) return false;
        }
    }
    return has_primary;
}

auto global_cache_check_record(const Json&            record,
                               ref<Path>              entry,
                               slice<GlobalCacheFile> outputs,
                               bool                   restore) -> CacheResult<bool> {
    auto list = record.get("outputs"_str);
    if (list.is_none()) return Ok(false);
    auto object = (**list).as_object();
    if (object.is_none() || (**object).len() != outputs.len()) return Ok(false);
    for (const auto& output : outputs) {
        auto item = (**list).get(output.role);
        if (item.is_none()) return Ok(false);
        auto sha  = json_text(*item, "sha256"_str);
        auto size = json_number(*item, "size"_str);
        auto path = global_cache_path(entry, output.role);
        if (sha.is_none() || size.is_none() || ! global_cache_regular(path.as_path())) {
            return Ok(false);
        }
        if (restore) continue;
        auto digest = rstd_try(global_cache_digest(path.as_path()));
        if (digest.sha256.as_str() != *sha || digest.size != *size) return Ok(false);
    }
    return Ok(true);
}

GlobalCompileCache::GlobalCompileCache(PathBuf root)
    : root_(
          global_cache_path(global_cache_path(root.as_path(), "compile"_str).as_path(), "v1"_str)) {
}

auto GlobalCompileCache::restore(ref<str> key, slice<GlobalCacheFile> outputs) const
    -> CacheResult<GlobalCacheRestore> {
    if (! global_cache_hex(key, usize(64)) || ! global_cache_outputs_valid(outputs)) {
        return Err(CacheError::Record("invalid global compile cache identity or outputs"_Str));
    }
    auto entry = global_cache_entry(root_.as_path(), key);
    if (! rstd_try(global_cache_present(entry.as_path()))) return Ok(GlobalCacheRestore {});
    auto lock_start = rstd::time::Instant::now();
    auto locked =
        rstd_try(global_cache_lock(root_.as_path(), global_cache_shard(key), FileLockMode::Shared));
    auto summary = GlobalCacheRestore { .lock_wait = lock_start.elapsed() };
    auto record  = global_cache_record(entry.as_path(), key);
    if (record.is_none() && ! rstd_try(global_cache_present(entry.as_path())))
        return Ok(rstd::move(summary));
    if (record.is_none() ||
        ! rstd_try(global_cache_check_record(*record, entry.as_path(), outputs, true))) {
        return Err(
            CacheError::Record(rstd::format("invalid global compile cache entry '{}'", key)));
    }
    auto list    = *record->get("outputs"_str);
    auto written = usize();
    auto digests = CompileOutputDigests {};
    auto result  = [&]() -> CacheResult<empty> {
        for (const auto& output : outputs) {
            auto parent = output.path.parent();
            if (parent.is_none()) {
                return Err(CacheError::Record("global cache destination has no parent"_Str));
            }
            rstd_try(rstd::fs::create_dir_all(*parent).map_err(
                global_cache_operation("create destination directory"_str, *parent)));
            auto file = rstd_try(
                File::create_new(output.path)
                    .map_err(global_cache_operation("create staged output"_str, output.path)));
            ++written;
            auto path   = global_cache_path(entry.as_path(), output.role);
            auto digest = rstd_try(global_cache_digest(path.as_path(), &file));
            auto item   = *list->get(output.role);
            if (digest.sha256.as_str() != *json_text(item, "sha256"_str) ||
                digest.size != *json_number(item, "size"_str)) {
                return Err(CacheError::Record(rstd::format(
                    "global compile cache artifact '{}' failed verification", path.as_path())));
            }
            summary.bytes += digest.size;
            record_compile_digest(digests, output.role, rstd::move(digest));
        }
        return Ok(empty {});
    }();
    if (result.is_err()) {
        for (usize index; index < written; ++index) {
            (void)rstd::fs::remove_file(outputs[index].path);
        }
        return Err(rstd::move(result).unwrap_err());
    }
    summary.outputs = Some(rstd::move(digests));
    return Ok(rstd::move(summary));
}

auto GlobalCompileCache::publish(ref<str>                     key,
                                 const GlobalCompileMetadata& metadata,
                                 slice<GlobalCacheFile>       outputs) const
    -> CacheResult<GlobalCachePublish> {
    if (! global_cache_hex(key, usize(64)) || ! global_cache_outputs_valid(outputs)) {
        return Err(CacheError::Record("invalid global compile cache identity or outputs"_Str));
    }
    auto entry   = global_cache_entry(root_.as_path(), key);
    auto work    = rstd_try(GlobalCacheWorkDirectory::create(root_.as_path()));
    auto staging = global_cache_path(work.path(), "entry"_str);
    rstd_try(
        rstd::fs::create_dir(staging.as_path())
            .map_err(global_cache_operation("create staging directory"_str, staging.as_path())));
    auto members = JsonMap::make();
    auto summary = GlobalCachePublish {};
    for (const auto& output : outputs) {
        auto staged = global_cache_path(staging.as_path(), output.role);
        auto file =
            rstd_try(File::create_new(staged.as_path())
                         .map_err(global_cache_operation("create artifact"_str, staged.as_path())));
        auto digest = rstd_try(global_cache_digest(output.path, &file));
        auto member = JsonMap::make();
        member.insert("sha256"_Str, cache_string(digest.sha256.as_str()));
        member.insert("size"_Str, cache_u64(digest.size));
        members.insert(String::make(output.role), Json::Object(rstd::move(member)));
        record_compile_digest(summary.outputs, output.role, rstd::move(digest));
    }
    auto document   = JsonMap::make();
    auto time       = rstd::time::SystemTime::now().as_unix_time();
    auto generation = work.path().file_name().unwrap().to_str().unwrap();
    document.insert("version"_Str, cache_u64(u64(1)));
    document.insert("action"_Str, cache_string(key));
    document.insert("generation"_Str, cache_string(generation));
    document.insert("created"_Str, cache_u64(time.seconds.max(i64()).as_cast<u64>()));
    document.insert("package"_Str, cache_string(metadata.package));
    if (metadata.package_version.is_some()) {
        document.insert("package-version"_Str, cache_string(*metadata.package_version));
    }
    document.insert("source-origin"_Str, cache_string(metadata.source_origin));
    document.insert("target"_Str, cache_string(metadata.target));
    document.insert("toolchain"_Str, cache_string(metadata.toolchain));
    document.insert("outputs"_Str, Json::Object(rstd::move(members)));
    auto manifest = global_cache_path(staging.as_path(), "entry.json"_str);
    auto complete = Json::Object(rstd::move(document));
    rstd_try(write_json(manifest.as_path(), complete));

    auto lock_start = rstd::time::Instant::now();
    auto locked     = rstd_try(
        global_cache_lock(root_.as_path(), global_cache_shard(key), FileLockMode::Exclusive));
    summary.lock_wait = lock_start.elapsed();
    if (rstd_try(global_cache_present(entry.as_path()))) {
        auto previous = global_cache_record(entry.as_path(), key);
        if (previous.is_some() &&
            rstd_try(global_cache_check_record(*previous, entry.as_path(), outputs, false))) {
            if (**previous->get("outputs"_str) != **complete.get("outputs"_str)) {
                return Err(CacheError::Record(rstd::format(
                    "global compile cache action '{}' produced different outputs", key)));
            }
            return Ok(rstd::move(summary));
        }
        auto discarded = global_cache_path(work.path(), "discarded"_str);
        rstd_try(
            rstd::fs::rename(entry.as_path(), discarded.as_path())
                .map_err(global_cache_operation("isolate invalid entry"_str, entry.as_path())));
    }
    auto parent = entry.as_path().parent().unwrap();
    rstd_try(rstd::fs::create_dir_all(parent).map_err(
        global_cache_operation("create global cache shard"_str, parent)));
    rstd_try(rstd::fs::rename(staging.as_path(), entry.as_path())
                 .map_err(global_cache_operation("publish compile entry"_str, entry.as_path())));
    summary.inserted = true;
    return Ok(rstd::move(summary));
}

auto global_cache_open_directory(ref<Path> directory) -> CacheResult<Option<rstd::fs::ReadDir>> {
    auto opened = rstd::fs::read_dir(directory);
    if (opened.is_ok()) return Ok(Some(rstd::move(opened).unwrap()));
    auto error = rstd::move(opened).unwrap_err();
    if (error.kind() == ErrorKind { ErrorKind::NotFound }) return Ok(None());
    return Err(global_cache_operation("enumerate global cache"_str, directory)(rstd::move(error)));
}

auto global_cache_collectable(ref<Json> record, const BuildCachePruneRequest& request, u64 now)
    -> bool {
    auto matches = [&](const Option<String>& filter, ref<str> field) {
        if (filter.is_none()) return true;
        auto value = json_text(record, field);
        return value.is_some() && *value == filter->as_str();
    };
    if (! matches(request.package, "package"_str) ||
        ! matches(request.package_version, "package-version"_str) ||
        ! matches(request.source_origin, "source-origin"_str) ||
        ! matches(request.target, "target"_str) || ! matches(request.toolchain, "toolchain"_str)) {
        return false;
    }
    if (request.older_than_seconds.is_none()) return true;
    auto created = json_number(record, "created"_str);
    return created.is_some() && *created <= now && now - *created >= *request.older_than_seconds;
}

auto global_cache_entry_size(ref<Path> entry, const Json& record) -> u64 {
    auto total = u64();
    auto add   = [&](ref<str> role) {
        auto path     = global_cache_path(entry, role);
        auto metadata = rstd::fs::symlink_metadata(path.as_path());
        if (metadata.is_ok() && metadata->is_file()) total = total.saturating_add(metadata->size());
    };
    for (auto role : { "entry.json"_str, "object"_str, "bmi"_str }) add(role);
    auto outputs = record.get("outputs"_str);
    if (outputs.is_some()) {
        auto entries = (**outputs).as_object();
        if (entries.is_some()) {
            for (auto role : (**entries).keys())
                if (global_cache_plugin_role(role->as_str())) add(role->as_str());
        }
    }
    return total;
}

struct GlobalCachePruneCandidate {
    String key;
    String generation;
    u64    created {};
    u64    bytes {};
};

auto GlobalCompileCache::prune(const BuildCachePruneRequest& request) const
    -> CacheResult<BuildCachePruneSummary> {
    if (request.dry_run || ! rstd_try(global_cache_present(root_.as_path()))) {
        return prune_entries(request);
    }
    auto locked =
        rstd_try(global_cache_lock(root_.as_path(), "maintenance"_str, FileLockMode::Exclusive));
    return prune_entries(request);
}

auto GlobalCompileCache::maintain(u64 max_size_bytes) const -> CacheResult<BuildCachePruneSummary> {
    auto locked = rstd_try(
        global_cache_lock(root_.as_path(), "maintenance"_str, FileLockMode::Exclusive, true));
    if (locked.is_none()) return Ok(BuildCachePruneSummary {});
    return prune_entries(BuildCachePruneRequest { .max_size_bytes = Some(max_size_bytes) });
}

auto GlobalCompileCache::prune_entries(const BuildCachePruneRequest& request) const
    -> CacheResult<BuildCachePruneSummary> {
    auto shards = rstd_try(global_cache_open_directory(root_.as_path()));
    if (shards.is_none()) return Ok(BuildCachePruneSummary {});
    auto now = rstd::time::SystemTime::now().as_unix_time().seconds.max(i64()).as_cast<u64>();
    auto candidates = Vec<GlobalCachePruneCandidate>::make();
    auto total      = u64();
    for (auto item : *shards) {
        auto shard = rstd_try(rstd::move(item).map_err(
            global_cache_operation("enumerate global cache"_str, root_.as_path())));
        auto name  = shard.file_name();
        auto text  = name.as_os_str().to_str();
        if (text.is_none() || ! global_cache_hex(*text, usize(2))) continue;
        auto shard_path = shard.path();
        auto type       = shard.file_type();
        if (type.is_err() || ! type->is_dir()) continue;
        auto entries = rstd_try(global_cache_open_directory(shard_path.as_path()));
        if (entries.is_none()) continue;
        for (auto child : *entries) {
            auto entry    = rstd_try(rstd::move(child).map_err(
                global_cache_operation("enumerate shard"_str, shard_path.as_path())));
            auto key_name = entry.file_name();
            auto key      = key_name.as_os_str().to_str();
            if (key.is_none() || ! global_cache_hex(*key, usize(64)) ||
                global_cache_shard(*key) != *text)
                continue;
            auto path   = entry.path();
            auto record = global_cache_record(path.as_path(), *key).unwrap_or(Json::Null());
            auto bytes  = global_cache_entry_size(path.as_path(), record);
            total       = total.saturating_add(bytes);
            auto view   = ref<Json>::from_raw_parts(&record);
            if (! global_cache_collectable(view, request, now)) continue;
            auto generation = json_text(view, "generation"_str).unwrap_or(""_str);
            candidates.push(GlobalCachePruneCandidate {
                .key        = String::make(*key),
                .generation = String::make(generation),
                .created    = json_number(view, "created"_str).unwrap_or(u64()),
                .bytes      = bytes,
            });
        }
    }
    if (! request.dry_run) {
        auto cleanup =
            rstd_try(global_cache_lock(root_.as_path(), "work"_str, FileLockMode::Exclusive, true));
        if (cleanup.is_some()) {
            auto work = global_cache_path(root_.as_path(), "work"_str);
            if (rstd_try(global_cache_present(work.as_path()))) {
                rstd_try(rstd::fs::remove_dir_all(work.as_path())
                             .map_err(global_cache_operation("reclaim abandoned cache work"_str,
                                                             work.as_path())));
            }
        }
    }
    auto summary = BuildCachePruneSummary {};
    if (candidates.is_empty() ||
        (request.max_size_bytes.is_some() && total <= *request.max_size_bytes)) {
        return Ok(summary);
    }
    rstd::slice_::sort_unstable_by(candidates.as_mut_slice().as_mut_ref(),
                                   [](const auto& a, const auto& b) {
                                       if (a.created != b.created) return a.created < b.created;
                                       return a.key < b.key;
                                   });
    auto work = ! request.dry_run
                    ? Some(rstd_try(GlobalCacheWorkDirectory::create(root_.as_path())))
                    : Option<GlobalCacheWorkDirectory> {};
    for (const auto& candidate : candidates) {
        if (request.max_size_bytes.is_some() && total <= *request.max_size_bytes) break;
        auto key   = candidate.key.as_str();
        auto entry = global_cache_entry(root_.as_path(), key);
        auto bytes = candidate.bytes;
        if (! request.dry_run) {
            auto isolated = global_cache_path(work->path(), key);
            {
                auto locked = rstd_try(global_cache_lock(
                    root_.as_path(), global_cache_shard(key), FileLockMode::Exclusive, true));
                if (locked.is_none()) {
                    ++summary.busy;
                    continue;
                }
                if (! rstd_try(global_cache_present(entry.as_path()))) continue;
                auto record = global_cache_record(entry.as_path(), key).unwrap_or(Json::Null());
                auto view   = ref<Json>::from_raw_parts(&record);
                if (json_text(view, "generation"_str).unwrap_or(""_str) !=
                        candidate.generation.as_str() ||
                    ! global_cache_collectable(view, request, now)) {
                    continue;
                }
                bytes = global_cache_entry_size(entry.as_path(), record);
                rstd_try(rstd::fs::rename(entry.as_path(), isolated.as_path())
                             .map_err(global_cache_operation("isolate evicted entry"_str,
                                                             entry.as_path())));
            }
            (void)rstd::fs::remove_dir_all(isolated.as_path());
        }
        ++summary.entries;
        summary.bytes = summary.bytes.saturating_add(bytes);
        total         = total.saturating_sub(bytes);
    }
    return Ok(summary);
}

} // namespace lito
