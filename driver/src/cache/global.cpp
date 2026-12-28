module;
#include <rstd/macro.hpp>

module lito.driver;

import rstd;
import lito.core;
import :cache.entry;
import :cache.compile_result;
import :cache.global;

using namespace rstd::prelude;
using namespace rstd::literals;
using Path         = rstd::path::Path;
using PathBuf      = rstd::path::PathBuf;
using ErrorKind    = rstd::io::error::ErrorKind;
using File         = rstd::fs::File;
using FileLock     = rstd::fs::FileLock;
using FileLockMode = rstd::fs::FileLockMode;

namespace lito
{

auto global_cache_path(ref<Path> root, ref<str> name) -> PathBuf {
    return PathBuf::from(root).join(PathBuf::from(name).as_path());
}

constexpr auto shard_digits = "0123456789abcdef"_str;

auto global_cache_shard(ref<str> key) -> String {
    auto nibble = [](u8 byte) {
        auto c = byte.to_primitive();
        return c <= '9' ? c - '0' : c - 'a' + 10;
    };
    auto a    = nibble(key.as_bytes()[usize {}]);
    auto b    = nibble(key.as_bytes()[usize(1)]);
    auto name = String::make();
    name.push_ascii(shard_digits.as_bytes()[usize(a >> 2)]);
    name.push_ascii(shard_digits.as_bytes()[usize(((a & 3) << 2) | (b >> 2))]);
    return name;
}

auto global_cache_entry(ref<Path> root, ref<str> shard, ref<str> key) -> PathBuf {
    return global_cache_path(root, shard)
        .join("entries"_str)
        .join(rstd::format("{}.cache", key).as_str());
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

auto global_cache_open_directory(ref<Path> directory) -> CacheResult<Option<rstd::fs::ReadDir>> {
    auto opened = rstd::fs::read_dir(directory);
    if (opened.is_ok()) return Ok(Some(rstd::move(opened).unwrap()));
    auto error = rstd::move(opened).unwrap_err();
    if (error.kind() == ErrorKind { ErrorKind::NotFound }) return Ok(None());
    return Err(global_cache_operation("enumerate global cache"_str, directory)(rstd::move(error)));
}

auto real_directory(ref<Path> path) -> bool {
    auto metadata = rstd::fs::symlink_metadata(path);
    return metadata.is_ok() && metadata->is_dir();
}

template<typename F>
auto visit_cache_shard(ref<Path> root, ref<str> shard, F visit) -> CacheResult<BuildCacheStats> {
    auto stats     = BuildCacheStats {};
    auto parent    = global_cache_path(root, shard);
    auto directory = parent.join("entries"_str);
    if (! real_directory(parent.as_path()) || ! real_directory(directory.as_path()))
        return Ok(stats);
    auto entries = rstd_try(global_cache_open_directory(directory.as_path()));
    if (entries.is_none()) return Ok(stats);
    for (auto item : *entries) {
        auto entry = rstd_try(rstd::move(item).map_err(
            global_cache_operation("enumerate shard"_str, directory.as_path())));
        auto name  = entry.file_name();
        auto text  = name.as_os_str().to_str();
        if (text.is_none()) continue;
        auto key = text->strip_suffix(".cache"_str);
        if (key.is_none() || ! global_cache_hex(*key, usize(64)) ||
            global_cache_shard(*key).as_str() != shard)
            continue;
        auto path     = entry.path();
        auto metadata = rstd::fs::symlink_metadata(path.as_path());
        if (metadata.is_err()) {
            auto error = rstd::move(metadata).unwrap_err();
            if (error.kind() == ErrorKind { ErrorKind::NotFound }) continue;
            return Err(global_cache_operation("inspect shard entry"_str,
                                              path.as_path())(rstd::move(error)));
        }
        if (! metadata->is_file()) continue;
        ++stats.entries;
        stats.bytes = stats.bytes.saturating_add(metadata->size());
        visit(*key, path.as_path(), *metadata);
    }
    return Ok(stats);
}

auto recount_cache_shard(ref<Path> root, ref<str> shard) -> CacheResult<BuildCacheStats> {
    return visit_cache_shard(root, shard, [](ref<str>, ref<Path>, const auto&) {
    });
}

class ShardCounters {
    static constexpr auto magic = "LITOST01"_str;
    PathBuf               path_;

public:
    ShardCounters(ref<Path> root, ref<str> shard)
        : path_(global_cache_path(root, shard).join("stats"_str)) {}

    auto lookup() const -> Option<BuildCacheStats> {
        auto metadata = rstd::fs::symlink_metadata(path_.as_path());
        if (metadata.is_err() || ! metadata->is_file() || metadata->size() != u64(32))
            return None();
        auto file = File::open(path_.as_path());
        auto data = array<u8, 32> {};
        if (file.is_err() || rstd::io::read_exact(*file, data.as_mut_slice()).is_err())
            return None();
        auto decoder  = cache::BinaryDecoder(data.as_slice());
        auto prefix   = decoder.bytes<8>().unwrap();
        auto entries  = decoder.number().unwrap();
        auto bytes    = decoder.number().unwrap();
        auto checksum = decoder.number().unwrap();
        if (prefix.as_slice() != magic.as_bytes() ||
            checksum != hash::fnv1a64(data.as_slice().get(usize {}, usize(24)).unwrap()))
            return None();
        return Some(BuildCacheStats { entries, bytes });
    }

    // Under the shard lock, a missing counter always requests a recount after interruption.
    auto invalidate() const -> CacheResult<empty> {
        auto removed = rstd::fs::remove_file(path_.as_path());
        if (removed.is_ok() ||
            removed.as_ref().unwrap_err().kind() == ErrorKind { ErrorKind::NotFound })
            return Ok(empty {});
        return Err(global_cache_operation("invalidate shard counters"_str,
                                          path_.as_path())(rstd::move(removed).unwrap_err()));
    }

    auto store(BuildCacheStats stats) const -> CacheResult<empty> {
        auto data = Vec<u8>::make();
        data.extend_from_slice(magic.as_bytes());
        data.extend_from_slice(stats.entries.to_le_bytes().as_slice());
        data.extend_from_slice(stats.bytes.to_le_bytes().as_slice());
        auto checksum = hash::fnv1a64(data.as_slice());
        data.extend_from_slice(checksum.to_le_bytes().as_slice());
        return rstd::fs::write_atomic(path_.as_path(), data.as_slice())
            .map_err(global_cache_operation("write shard counters"_str, path_.as_path()));
    }
};

struct CacheShard {
    String          name;
    BuildCacheStats stats;
};

struct CacheInventory {
    BuildCacheStats total;
    Vec<CacheShard> shards;
};

auto cache_inventory(ref<Path> root, bool recount, bool automatic) -> CacheResult<CacheInventory> {
    auto result  = CacheInventory {};
    auto repairs = usize {};

    for (auto hi : "0123"_str.as_bytes()) {
        for (auto lo : shard_digits.as_bytes()) {
            auto name = String::make();
            name.push_ascii(hi);
            name.push_ascii(lo);
            auto shard = name.as_str();
            if (! real_directory(global_cache_path(root, shard).as_path())) continue;
            auto index = ShardCounters(root, shard);
            auto stats = recount ? Option<BuildCacheStats> {} : index.lookup();
            if (stats.is_none()) {
                if (automatic && repairs >= usize(4)) continue;
                auto lock =
                    rstd_try(global_cache_lock(root, shard, FileLockMode::Exclusive, automatic));
                if (lock.is_none()) continue;
                auto counted = rstd_try(recount_cache_shard(root, shard));
                rstd_try(index.store(counted));
                stats = Some(counted);
                ++repairs;
            }
            if (stats->entries == u64 {}) continue;
            result.total.entries = result.total.entries.saturating_add(stats->entries);
            result.total.bytes   = result.total.bytes.saturating_add(stats->bytes);
            result.shards.push(CacheShard { rstd::move(name), *stats });
        }
    }
    return Ok(rstd::move(result));
}

auto GlobalCompileCache::stats(bool recount) const -> CacheResult<BuildCacheStats> {
    return Ok(rstd_try(cache_inventory(root_.as_path(), recount, false)).total);
}

auto GlobalCompileCache::compile_directory(ref<Path> root) -> PathBuf {
    return PathBuf::from(root).join("compile"_str);
}

GlobalCompileCache::GlobalCompileCache(PathBuf root, CacheCompression compression)
    : root_(compile_directory(root.as_path()).join("v1"_str)), compression_(compression) {
}

auto GlobalCompileCache::restore(ref<str> key, slice<GlobalCacheFile> outputs) const
    -> CacheResult<GlobalCacheRestore> {
    if (! global_cache_hex(key, usize(64)) || ! global_cache_outputs_valid(outputs))
        return Err(CacheError::Record("invalid global compile cache identity or outputs"_Str));
    auto shard = global_cache_shard(key);
    auto entry = global_cache_entry(root_.as_path(), shard.as_str(), key);
    if (! rstd_try(global_cache_present(entry.as_path()))) return Ok(GlobalCacheRestore {});
    auto start = rstd::time::Instant::now();
    auto locked =
        rstd_try(global_cache_lock(root_.as_path(), shard.as_str(), FileLockMode::Shared));
    auto summary = GlobalCacheRestore { .lock_wait = start.elapsed() };
    if (! rstd_try(global_cache_present(entry.as_path()))) return Ok(rstd::move(summary));
    auto parent = entry.as_path().parent().unwrap();
    if (! real_directory(parent.parent().unwrap()) || ! real_directory(parent))
        return Err(CacheError::Record("invalid cache shard directory"_Str));
    auto digests = CompileOutputDigests {};
    auto header  = rstd_try(cache::read_entry(entry.as_path(), key, outputs, &digests));
    auto file    = File::options().write(true).open(entry.as_path());
    if (file.is_ok()) (void)file->set_modified(rstd::time::SystemTime::now());
    summary.bytes   = header.size;
    summary.outputs = Some(rstd::move(digests));
    return Ok(rstd::move(summary));
}

auto GlobalCompileCache::publish(ref<str>                     key,
                                 const GlobalCompileMetadata& metadata,
                                 slice<GlobalCacheFile>       outputs) const
    -> CacheResult<GlobalCachePublish> {
    if (! global_cache_hex(key, usize(64)) || ! global_cache_outputs_valid(outputs))
        return Err(CacheError::Record("invalid global compile cache identity or outputs"_Str));
    auto root         = root_.as_path();
    auto shard        = global_cache_shard(key);
    auto entry        = global_cache_entry(root, shard.as_str(), key);
    auto work         = rstd_try(GlobalCacheWorkDirectory::create(root));
    auto staging      = global_cache_path(work.path(), "entry"_str);
    auto generation   = work.path().file_name().unwrap().to_str().unwrap();
    auto summary      = GlobalCachePublish {};
    auto header       = rstd_try(cache::write_entry(
        staging.as_path(), key, generation, metadata, outputs, compression_, summary.outputs));
    auto bytes        = rstd_try(rstd::fs::metadata(staging.as_path())
                                     .map_err(global_cache_operation("measure staged output"_str,
                                                                     staging.as_path())))
                            .size();
    auto start        = rstd::time::Instant::now();
    auto locked       = rstd_try(global_cache_lock(root, shard.as_str(), FileLockMode::Exclusive));
    summary.lock_wait = start.elapsed();
    auto parent       = entry.as_path().parent().unwrap();
    for (auto directory : { parent.parent().unwrap(), parent }) {
        rstd_try(rstd::fs::create_dir_all(directory).map_err(
            global_cache_operation("create cache shard"_str, directory)));
        if (! real_directory(directory))
            return Err(CacheError::Record("invalid cache shard directory"_Str));
    }
    auto index    = ShardCounters(root, shard.as_str());
    auto counters = index.lookup();
    if (rstd_try(global_cache_present(entry.as_path()))) {
        auto previous = cache::read_entry(entry.as_path(), key, outputs, nullptr);
        if (previous.is_ok()) {
            if (! header.matches(*previous)) {
                return Err(CacheError::Record(rstd::format(
                    "global compile cache action '{}' produced different outputs", key)));
            }
            return Ok(rstd::move(summary));
        }
        if (! previous.as_ref().unwrap_err().is_Record())
            return Err(rstd::move(previous).unwrap_err());
        counters = None();
    }
    rstd_try(index.invalidate());
    rstd_try(rstd::fs::rename(staging.as_path(), entry.as_path())
                 .map_err(global_cache_operation("publish compile entry"_str, entry.as_path())));
    summary.bytes    = bytes;
    summary.inserted = true;
    if (counters.is_some()) {
        counters->entries = counters->entries.saturating_add(u64(1));
        counters->bytes   = counters->bytes.saturating_add(bytes);
    } else {
        counters = Some(rstd_try(recount_cache_shard(root, shard.as_str())));
    }
    rstd_try(index.store(*counters));
    return Ok(rstd::move(summary));
}

auto global_cache_collectable(const Option<cache::EntryHeader>& record,
                              const BuildCachePruneRequest&     request,
                              u64                               now) -> bool {
    if (record.is_none())
        return request.package.is_none() && request.package_version.is_none() &&
               request.source_origin.is_none() && request.target.is_none() &&
               request.toolchain.is_none() && request.older_than_seconds.is_none();
    auto matches = [](const Option<String>& filter, const String& field) {
        return filter.is_none() || *filter == field;
    };
    if (! matches(request.package, record->package) ||
        ! matches(request.package_version, record->version) ||
        ! matches(request.source_origin, record->source_origin) ||
        ! matches(request.target, record->target) ||
        ! matches(request.toolchain, record->toolchain))
        return false;
    return request.older_than_seconds.is_none() ||
           (record->created <= now && now - record->created >= *request.older_than_seconds);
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

auto reclaim_cache_work(ref<Path> root) -> CacheResult<empty> {
    auto cleanup = rstd_try(global_cache_lock(root, "work"_str, FileLockMode::Exclusive, true));
    if (cleanup.is_some()) {
        auto work = global_cache_path(root, "work"_str);
        if (rstd_try(global_cache_present(work.as_path()))) {
            rstd_try(rstd::fs::remove_dir_all(work.as_path())
                         .map_err(global_cache_operation("reclaim abandoned cache work"_str,
                                                         work.as_path())));
        }
    }
    return Ok(empty {});
}

auto GlobalCompileCache::maintain(u64 max_size_bytes) const -> CacheResult<BuildCachePruneSummary> {
    auto locked = rstd_try(
        global_cache_lock(root_.as_path(), "maintenance"_str, FileLockMode::Exclusive, true));
    if (locked.is_none()) return Ok(BuildCachePruneSummary {});
    auto root    = root_.as_path();
    auto summary = BuildCachePruneSummary {};
    rstd_try(reclaim_cache_work(root));
    auto inventory = rstd_try(cache_inventory(root, false, true));
    auto total     = inventory.total.bytes;
    if (total <= max_size_bytes) return Ok(summary);

    auto weight = [&](const CacheShard& shard) {
        return static_cast<double>(shard.stats.entries.to_primitive()) /
                   inventory.total.entries.to_primitive() +
               static_cast<double>(shard.stats.bytes.to_primitive()) /
                   inventory.total.bytes.to_primitive();
    };
    rstd::slice_::sort_unstable_by(inventory.shards.as_mut_slice().as_mut_ref(),
                                   [&](const CacheShard& a, const CacheShard& b) {
                                       if (weight(a) != weight(b)) return weight(a) > weight(b);
                                       return a.name < b.name;
                                   });
    auto work      = rstd_try(GlobalCacheWorkDirectory::create(root));
    auto target    = inventory.total.entries / u64(64) * u64(9) / u64(10);
    auto processed = usize {};
    for (const auto& candidate : inventory.shards) {
        if (total <= max_size_bytes || processed >= usize(4)) break;
        auto shard = candidate.name.as_str();
        auto lease = rstd_try(global_cache_lock(root, shard, FileLockMode::Exclusive, true));
        if (lease.is_none()) {
            ++summary.busy;
            continue;
        }
        ++processed;
        auto index = ShardCounters(root, shard);
        struct Entry {
            String key;
            u64    used;
            u64    bytes;
        };
        auto entries = Vec<Entry>::make();
        auto current = rstd_try(
            visit_cache_shard(root, shard, [&](ref<str> key, ref<Path>, const auto& metadata) {
                auto modified = metadata.modified();
                auto used     = u64 {};
                if (modified.is_ok()) {
                    auto stamp = modified->as_unix_time();
                    used = stamp.seconds.max(i64 {}).template as_cast<u64>() * u64(1000000000) +
                           stamp.nanoseconds.template as_cast<u64>();
                }
                entries.push(Entry { String::make(key), used, metadata.size() });
            }));
        total = total.saturating_sub(candidate.stats.bytes).saturating_add(current.bytes);
        if (total <= max_size_bytes || entries.is_empty()) {
            rstd_try(index.store(current));
            continue;
        }
        rstd::slice_::sort_unstable_by(entries.as_mut_slice().as_mut_ref(),
                                       [](const Entry& a, const Entry& b) {
                                           if (a.used != b.used) return a.used < b.used;
                                           return a.key < b.key;
                                       });
        auto goal = target.min(current.entries.saturating_sub(u64(1)))
                        .max(current.entries * u64(4) / u64(5));
        rstd_try(index.invalidate());
        for (const auto& entry : entries) {
            if (current.entries <= goal) break;
            auto key      = entry.key.as_str();
            auto path     = global_cache_entry(root, shard, key);
            auto isolated = global_cache_path(work.path(), key);
            rstd_try(rstd::fs::rename(path.as_path(), isolated.as_path())
                         .map_err(global_cache_operation("isolate cold cache entry"_str,
                                                         path.as_path())));
            --current.entries;
            current.bytes = current.bytes.saturating_sub(entry.bytes);
            ++summary.entries;
            summary.bytes = summary.bytes.saturating_add(entry.bytes);
            total         = total.saturating_sub(entry.bytes);
        }
        rstd_try(index.store(current));
    }
    return Ok(summary);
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

        rstd_try(visit_cache_shard(
            root_.as_path(), *text, [&](ref<str> key, ref<Path> path, const auto& metadata) {
                auto record = cache::inspect_entry(path, key);
                total       = total.saturating_add(metadata.size());
                if (! global_cache_collectable(record, request, now)) return;
                candidates.push(GlobalCachePruneCandidate {
                    .key = String::make(key),
                    .generation =
                        record.is_some() ? rstd::move(record->generation) : String::make(),
                    .created = record.is_some() ? record->created : u64 {},
                    .bytes   = metadata.size(),
                });
            }));
    }
    if (! request.dry_run) {
        rstd_try(reclaim_cache_work(root_.as_path()));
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
        auto shard = global_cache_shard(key);
        auto entry = global_cache_entry(root_.as_path(), shard.as_str(), key);
        auto bytes = candidate.bytes;
        if (! request.dry_run) {
            auto isolated = global_cache_path(work->path(), key);
            {
                auto locked = rstd_try(global_cache_lock(
                    root_.as_path(), shard.as_str(), FileLockMode::Exclusive, true));
                if (locked.is_none()) {
                    ++summary.busy;
                    continue;
                }
                auto metadata = rstd::fs::symlink_metadata(entry.as_path());
                if (metadata.is_err() || ! metadata->is_file()) continue;
                auto record     = cache::inspect_entry(entry.as_path(), key);
                auto generation = record.is_some() ? record->generation.as_str() : ""_str;
                if (generation != candidate.generation.as_str() ||
                    ! global_cache_collectable(record, request, now))
                    continue;
                bytes      = metadata->size();
                auto index = ShardCounters(root_.as_path(), shard.as_str());
                rstd_try(index.invalidate());
                rstd_try(rstd::fs::rename(entry.as_path(), isolated.as_path())
                             .map_err(global_cache_operation("isolate evicted entry"_str,
                                                             entry.as_path())));
            }
            (void)rstd::fs::remove_file(isolated.as_path());
        }
        ++summary.entries;
        summary.bytes = summary.bytes.saturating_add(bytes);
        total         = total.saturating_sub(bytes);
    }
    return Ok(summary);
}

} // namespace lito
