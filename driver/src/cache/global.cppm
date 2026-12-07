export module lito.driver:cache.global;

import rstd;
export import :cache.error;

using namespace rstd::prelude;
using Path    = rstd::path::Path;
using PathBuf = rstd::path::PathBuf;

export namespace lito
{

struct GlobalCacheFile {
    ref<str>  role;
    ref<Path> path;
};

struct GlobalCompileMetadata {
    ref<str> package;
    ref<str> source_origin;
    ref<str> target;
    ref<str> toolchain;
};

struct BuildCachePruneRequest {
    Option<String> package;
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

class GlobalCompileCache {
    PathBuf root_;

public:
    explicit GlobalCompileCache(PathBuf root);

    auto restore(ref<str> key, slice<GlobalCacheFile> outputs) const -> CacheResult<bool>;
    auto publish(ref<str>                     key,
                 const GlobalCompileMetadata& metadata,
                 slice<GlobalCacheFile>       outputs) const -> CacheResult<empty>;
    auto prune(const BuildCachePruneRequest& request) const -> CacheResult<BuildCachePruneSummary>;
};

} // namespace lito
