export module lito.driver:cache.global;

import rstd;
import :cache.compile_result;
export import :cache.error;

using namespace rstd::prelude;
using Path    = rstd::path::Path;
using PathBuf = rstd::path::PathBuf;

export namespace lito
{

enum class CacheCompression
{
    None,
    Zstd
};

struct GlobalCacheFile {
    ref<str>  role;
    ref<Path> path;
};

struct GlobalCompileMetadata {
    ref<str>         package;
    Option<ref<str>> package_version;
    ref<str>         source_origin;
    ref<str>         target;
    ref<str>         toolchain;
};

struct GlobalCacheRestore {
    Option<CompileOutputDigests> outputs;
    u64                          bytes {};
    rstd::time::Duration         lock_wait;
};

struct GlobalCachePublish {
    u64                  bytes {};
    bool                 inserted {};
    rstd::time::Duration lock_wait;
    CompileOutputDigests outputs;
};

struct BuildCachePruneRequest {
    Option<String> package;
    Option<String> package_version;
    Option<String> source_origin;
    Option<String> target;
    Option<String> toolchain;
    Option<u64>    older_than_seconds;
    Option<u64>    max_size_bytes;
    bool           dry_run { false };
};

struct BuildCachePruneSummary {
    u64 entries {};
    u64 bytes {};
    u64 busy {};
};

struct BuildCacheStats {
    u64 entries {};
    u64 bytes {};
};

class GlobalCompileCache {
    PathBuf          root_;
    CacheCompression compression_;

    auto prune_entries(const BuildCachePruneRequest& request) const
        -> CacheResult<BuildCachePruneSummary>;

public:
    static auto compile_directory(ref<Path> root) -> PathBuf;

    explicit GlobalCompileCache(PathBuf          root,
                                CacheCompression compression = CacheCompression::Zstd);

    auto restore(ref<str> key, slice<GlobalCacheFile> outputs) const
        -> CacheResult<GlobalCacheRestore>;
    auto publish(ref<str>                     key,
                 const GlobalCompileMetadata& metadata,
                 slice<GlobalCacheFile>       outputs) const -> CacheResult<GlobalCachePublish>;
    auto prune(const BuildCachePruneRequest& request) const -> CacheResult<BuildCachePruneSummary>;
    auto stats(bool recount = false) const -> CacheResult<BuildCacheStats>;
    auto maintain(u64 max_size_bytes) const -> CacheResult<BuildCachePruneSummary>;
};

} // namespace lito
