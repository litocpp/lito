module;
#include <rstd/enum.hpp>
#include <rstd/macro.hpp>

export module lito.driver:source.manager;

import rstd;
import licrypto;
import lito.core;
import lito.tools;
import lito.system;
import :source.acquisition;

using namespace rstd::prelude;
using PathBuf = rstd::path::PathBuf;
using namespace lito::system;
using namespace lito::tools;
using namespace rstd::literals;
using IndexMap = rstd::collections::BTreeMap<String, usize>;

using namespace lito::source;

struct ManagedSourceEntry {
    ResolvedPackageSource source;
};

class EffectivePackageSource {
    RSTD_ENUM(EffectivePackageSource,
              (Path, (PathBuf root;)),
              (Git, (String url; GitReference reference;)))
};

struct EffectiveSourceFetchRequest {
    String                 owner;
    String                 name;
    EffectivePackageSource source;
};

export namespace lito::source
{

class SourceManager {
    PathBuf                           graph_root_;
    SourceResolutionOptions           options_;
    Vec<ManagedSourceEntry>           entries_;
    IndexMap                          roots_ { IndexMap::make() };
    IndexMap                          source_identities_ { IndexMap::make() };
    IndexMap                          source_requests_ { IndexMap::make() };
    lito::tools::ToolResolver*        resolver_ {};
    const ResolvedProcessEnvironment* environment_ {};
    SourceEventSink                   observer_;
    Option<PathBuf>                   git_;
    Option<SourceCacheSession>        cache_session_;

    enum class FrontierKind
    {
        Package,
        External
    };

    struct RequestBinding {
        bool  existing { false };
        usize index {};
    };

    template<FrontierKind Kind>
    struct FetchedFrontier {
        using Entry = rstd::mtp::
            cond<Kind == FrontierKind::Package, ManagedSourceEntry, ExternalSourceFetchOutcome>;
        Vec<RequestBinding> bindings;
        Vec<String>         keys;
        Vec<Option<Entry>>  entries;
    };

    template<FrontierKind Kind>
    auto fetch_frontier(Vec<PackageSourceFetchRequest> requests, usize jobs)
        -> SourceResult<FetchedFrontier<Kind>>;

    struct ResolvedGitInput {
        enum class Kind
        {
            SourceBundle,
            Cache,
        };

        Kind    kind { Kind::SourceBundle };
        String  commit;
        PathBuf path;
    };

    struct SourceWork {
        usize                    request {};
        EffectivePackageSource   source;
        Option<ResolvedGitInput> input;
    };

    auto source_request_key(const EffectivePackageSource& source) -> String;

    auto source_work_groups(const Vec<EffectiveSourceFetchRequest>& requests) -> Vec<Vec<usize>>;

    auto take_entry(usize index) -> ManagedSourceEntry { return rstd::move(entries_[index]); }

    auto absorb_entry(ManagedSourceEntry entry) -> usize;

    auto clone_source(const ResolvedPackageSource& source) const -> ResolvedPackageSource {
        return source.clone();
    }

    auto clone_external_outcome(const ExternalSourceFetchOutcome& outcome)
        -> ExternalSourceFetchOutcome;

    auto git_client(ref<str> source = "source resolution"_str, ref<str> owner = "Git"_str)
        -> SourceResult<lito::tools::GitClient>;

    auto emit_fetch(ref<str>              source,
                    ref<rstd::path::Path> destination,
                    rstd::time::Duration  elapsed   = {},
                    bool                  completed = false) const noexcept -> void;

    auto bundle_checkout(ref<str> url, ref<str> commit, ref<str> owner, ref<str> source)
        -> SourceResult<Option<PathBuf>>;

    auto patched_package_path(ref<str> source, ref<str> package)
        -> SourceResult<Option<ref<rstd::path::Path>>>;

    auto patched_path(ref<str> url) -> SourceResult<Option<ref<rstd::path::Path>>>;

    auto canonical_path_source(ref<rstd::path::Path> requested) -> SourceResult<PathBuf>;

    auto select_effective_source(const PackageSourceRequirement& requirement,
                                 ref<rstd::path::Path>           declaring_root,
                                 Option<ref<str>>                package = None())
        -> SourceResult<EffectivePackageSource>;

    auto select_effective_request(PackageSourceFetchRequest request)
        -> SourceResult<EffectiveSourceFetchRequest>;

    auto git_checkout_receipt(ref<str> url, ref<str> commit) const -> String {
        return rstd::format("lito-git-checkout-v1\n{}\n{}\n", url, commit);
    }

    auto reusable_git_checkout(const GitCacheLayout& layout,
                               ref<str>              repository_key,
                               ref<str>              url,
                               ref<str>              commit) -> SourceResult<Option<PathBuf>>;

    auto write_git_checkout_receipt(const GitCacheLayout& layout,
                                    ref<str>              repository_key,
                                    ref<str>              url,
                                    ref<str>              commit) -> SourceResult<empty>;

    auto cached_git_checkout(ref<str> url, ref<str> commit) -> SourceResult<Option<PathBuf>>;

    auto prepared_exact_git_input(ref<str>         url,
                                  Option<ref<str>> commit,
                                  ref<str>         owner  = "Git"_str,
                                  ref<str>         source = ""_str)
        -> SourceResult<Option<ResolvedGitInput>>;

    auto prepared_git_input(const EffectiveSourceFetchRequest& request)
        -> SourceResult<Option<ResolvedGitInput>>;

    auto prepare_frontier_inputs(const Vec<EffectiveSourceFetchRequest>& requests)
        -> SourceResult<Vec<Option<ResolvedGitInput>>>;

    auto source_cache_session() -> SourceResult<SourceCacheSession>;

    auto clone_cache_session() const -> Option<SourceCacheSession> {
        if (cache_session_.is_none()) return None();
        return Some(cache_session_->clone());
    }

    auto repository_directory_key(ref<str> url) const -> SourceResult<String>;

    auto repository(const GitCacheLayout& layout, ref<str> repository_key, ref<str> url)
        -> SourceResult<PathBuf>;

    auto object_exists(ref<rstd::path::Path> repository, ref<str> commit) -> SourceResult<bool>;

    auto fetch(ref<rstd::path::Path> repository, ref<str> url, ref<str> revision)
        -> SourceResult<String>;

    auto rev_parse(ref<rstd::path::Path> repository, ref<str> revision) -> SourceResult<String>;

    auto resolve_commit(ref<rstd::path::Path>     repository,
                        ref<str>                  url,
                        const GitReference&       reference,
                        Option<ref<GitSourcePin>> locked) -> SourceResult<String>;

    auto checkout(const GitCacheLayout& layout,
                  ref<str>              repository_key,
                  ref<rstd::path::Path> repository,
                  ref<str>              url,
                  ref<str>              commit) -> SourceResult<PathBuf>;

    auto acquire_path_root(PathBuf source_root) -> SourceResult<usize>;

    auto acquire_path(ref<rstd::path::Path> requested) -> SourceResult<usize> {
        return acquire_path_root(rstd_try(canonical_path_source(requested)));
    }

    auto register_git_source(ref<str>            url,
                             const GitReference& reference,
                             String              precise_commit,
                             PathBuf             checkout_root) -> SourceResult<usize>;

    auto acquire_git(ref<str> url, const GitReference& reference) -> SourceResult<usize>;

    auto acquire_effective(EffectivePackageSource source) -> SourceResult<usize>;

    auto acquire_prepared_git(const EffectivePackageSource& source, ResolvedGitInput input)
        -> SourceResult<usize>;

    auto external_source(usize index) const -> AcquiredSource;

    auto resolve_git(ref<str> url, const GitReference& reference)
        -> SourceResult<ResolvedPackageSource>;

public:
    explicit SourceManager(ref<rstd::path::Path>             graph_root,
                           SourceResolutionOptions           options,
                           lito::tools::ToolResolver*        resolver,
                           const ResolvedProcessEnvironment& environment,
                           SourceEventSink                   observer      = {},
                           Option<SourceCacheSession>        cache_session = None(),
                           Option<PathBuf>                   git           = None())
        : graph_root_(PathBuf::from(graph_root)),
          options_(rstd::move(options)),
          resolver_(resolver),
          environment_(rstd::addressof(environment)),
          observer_(observer),
          git_(rstd::move(git)),
          cache_session_(rstd::move(cache_session)) {}

    explicit SourceManager(ref<rstd::path::Path>             graph_root,
                           SourceResolutionOptions           options,
                           lito::tools::ToolResolver&        resolver,
                           const ResolvedProcessEnvironment& environment,
                           SourceEventSink                   observer      = {},
                           Option<SourceCacheSession>        cache_session = None(),
                           Option<PathBuf>                   git           = None())
        : SourceManager(graph_root,
                        rstd::move(options),
                        rstd::addressof(resolver),
                        environment,
                        observer,
                        rstd::move(cache_session),
                        rstd::move(git)) {}

    auto resolve_external_source(const PackageSourceRequirement& requirement,
                                 ref<rstd::path::Path>           declaring_root)
        -> SourceResult<ResolvedPackageSource>;

    auto builtin_package(ref<str> id) const noexcept -> Option<ref<BuiltinPackageSource>> {
        return options_.sources.builtin_package(id);
    }

    auto package_patches() const noexcept -> ref<Vec<PackageSourcePatch>> {
        return ref<Vec<PackageSourcePatch>>::from_raw_parts(&options_.sources.package_patches);
    }

    auto acquire_root(ref<rstd::path::Path> root) -> SourceResult<usize> {
        return acquire_path(root);
    }

    auto acquire_resolved(ResolvedPackageSource source) -> SourceResult<usize>;

    auto replace_resolved(usize source_index, ResolvedPackageSource source) -> SourceResult<empty>;

    auto acquire(const PackageSourceRequirement& requirement, ref<rstd::path::Path> declaring_root)
        -> SourceResult<usize> {
        return acquire_effective(rstd_try(select_effective_source(requirement, declaring_root)));
    }

    auto acquire_frontier(Vec<PackageSourceFetchRequest> requests, usize jobs)
        -> SourceResult<Vec<usize>>;

    auto acquire_external_frontier(Vec<PackageSourceFetchRequest> requests, usize jobs)
        -> SourceResult<Vec<ExternalSourceFetchOutcome>>;

    auto acquire_external(const PackageSourceRequirement& requirement,
                          ref<rstd::path::Path> declaring_root) -> SourceResult<AcquiredSource>;

    auto source_identity(usize source) const noexcept -> ref<str> {
        return entries_[source].source.identity.as_str();
    }

    auto resolved_source(usize source) const -> ResolvedPackageSource {
        return clone_source(entries_[source].source);
    }

    auto source_root(usize source) const -> PathBuf {
        return entries_[source].source.root_directory.clone();
    }

    auto finish() -> Vec<ResolvedPackageSource>;
};

} // namespace lito::source
