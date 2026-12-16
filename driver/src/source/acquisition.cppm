module;
#include <rstd/macro.hpp>

export module lito.driver:source.acquisition;

import rstd;
import licrypto;
import lito.core;
import lito.tools;
import lito.system;

using namespace rstd::prelude;
using PathBuf = rstd::path::PathBuf;
using namespace lito::system;
using namespace lito::tools;
using namespace rstd::literals;

export namespace lito::source
{

auto path_source_identity(ref<rstd::path::Path> path) -> String;

auto git_source_identity(ref<str> url, ref<str> commit) -> String;

auto git_requirement_identity(ref<str> url, const GitReference& reference) -> String;

auto archive_source_identity(const lito::parse::FetchUrl& url, const licrypto::Sha256Digest& sha256)
    -> String;

struct AcquiredSource {
    PathBuf root;
    String  identity;
    bool    cacheable { false };
    auto    clone() const -> AcquiredSource {
        return { .root = root.clone(), .identity = identity.clone(), .cacheable = cacheable };
    }
};

auto acquired_git_fetch_identity(const AcquiredSource& source, ref<str> url)
    -> SourceResult<Option<FetchIdentity>>;

struct PackageSourceFetchRequest {
    String                   owner;
    String                   name;
    PackageSourceRequirement source;
    PathBuf                  declaring_root;
};

struct ArchiveSourceFetchRequest {
    String                 owner;
    String                 name;
    lito::parse::FetchUrl  url;
    licrypto::Sha256Digest sha256;
};

struct ExternalSourceFetchOutcome {
    AcquiredSource             acquired;
    Vec<ResolvedPackageSource> sources;
};

auto cache_npm_archive(const lito::npm::Pin&             pin,
                       lito::tools::ToolResolver&        resolver,
                       const ResolvedProcessEnvironment& environment,
                       const PackageSourceConfig&        source_config)
    -> SourceResult<lito::tools::acquisition::VerifiedFile>;

auto materialize_npm_archive(const lito::npm::Pin&             pin,
                             lito::tools::ToolResolver&        resolver,
                             const ResolvedProcessEnvironment& environment,
                             const PackageSourceConfig&        source_config)
    -> SourceResult<AcquiredSource>;

auto cache_archive_frontier(Vec<ArchiveSourceFetchRequest>    requests,
                            usize                             jobs,
                            lito::tools::ToolResolver&        resolver,
                            const ResolvedProcessEnvironment& environment,
                            const PackageSourceConfig&        source_config = {},
                            SourceEventSink                   observer      = {})
    -> SourceResult<Vec<lito::tools::acquisition::VerifiedFile>>;

auto acquire_archive_frontier(Vec<ArchiveSourceFetchRequest>    requests,
                              usize                             jobs,
                              ref<rstd::path::Path>             materialization_root,
                              lito::tools::ToolResolver&        resolver,
                              const ResolvedProcessEnvironment& environment,
                              const PackageSourceConfig&        source_config = {},
                              SourceEventSink observer = {}) -> SourceResult<Vec<AcquiredSource>>;

} // namespace lito::source
