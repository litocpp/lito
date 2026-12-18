module lito.driver:cache.scan;

import rstd;
import lito.frontend;
import lito.toolchain;
import :build.layout;
import :cache.common;

using namespace rstd::prelude;

namespace lito
{

enum class ScanCacheMissReason
{
    None,
    Absent,
    Refresh,
    Version,
    Recipe,
    Corrupt,
    Environment,
    Context,
    Source,
    FileDependency,
    IncludeLookup,
    EmbedLookup,
    ExternalMacro,
    Receipt,
};

struct ScanCacheStatistics {
    usize                hits {};
    usize                misses {};
    usize                uncacheable {};
    usize                absent {};
    usize                refresh {};
    usize                version {};
    usize                recipe {};
    usize                corrupt {};
    usize                environment {};
    usize                context {};
    usize                source {};
    usize                file_dependency {};
    usize                include_lookup {};
    usize                embed_lookup {};
    usize                external_macro {};
    usize                receipt {};
    usize                fingerprint_requests {};
    usize                fingerprint_hits {};
    usize                fingerprint_builds {};
    usize                fingerprint_waits {};
    rstd::time::Duration fingerprint_wait;
};

struct ScanCacheInput {
    PathBuf                              record;
    String                               target;
    PathBuf                              relative_source;
    String                               source_origin_identity;
    PathBuf                              source;
    String                               context_identity;
    PathBuf                              working_directory;
    String                               preprocessor_environment;
    String                               external_macro_schema;
    toolchain::SharedPackageMacroCatalog external_macros;
};

struct ScanCacheLookup {
    Option<frontend::FrontendAnalysis> hit;
    ScanCacheMissReason                reason { ScanCacheMissReason::Absent };
};

struct CompileScanEvidence {
    Vec<FileFingerprint>                   files;
    Vec<PathBuf>                           lookup_paths;
    Vec<frontend::IncludeLookupDependency> includes;
    Vec<frontend::EmbedLookupDependency>   embeds;
};

struct CompileInputs {
    rstd::sync::Arc<CompileScanEvidence> scan;
    Vec<FileFingerprint>                 lookup_files;

    auto files() const { return scan->files.iter().chain(lookup_files.iter()); }
};

enum class CompileInputStatus
{
    Stable,
    Changed,
    Unavailable
};

class ScanCacheTransaction;

class ScanCacheSession {
    using SharedFingerprintError = rstd::sync::Arc<CacheError>;
    using FingerprintResult      = Result<FileFingerprint, SharedFingerprintError>;
    using FingerprintCell        = rstd::sync::OnceLock<FingerprintResult>;
    using SharedFingerprintCell  = rstd::sync::Arc<FingerprintCell>;
    using SnapshotDigestResult   = Result<String, SharedFingerprintError>;
    using SharedSnapshotCell     = rstd::sync::Arc<rstd::sync::OnceLock<SnapshotDigestResult>>;

    struct SnapshotDigest {
        rstd::sync::Weak<frontend::lexical::SourceSnapshot> source;
        SharedSnapshotCell                                  cell;
    };

    struct FingerprintFields {
        rstd::collections::HashMap<String, SharedFingerprintCell> entries;
        rstd::collections::HashMap<String, SnapshotDigest>        snapshots;

        FingerprintFields()
            : entries(rstd::collections::HashMap<String, SharedFingerprintCell>::make()),
              snapshots(rstd::collections::HashMap<String, SnapshotDigest>::make()) {}
    };

    struct State {
        String                                 environment;
        bool                                   force_refresh { false };
        bool                                   collect_compile_evidence {};
        frontend::FrontendSourceStore          sources;
        rstd::sync::Mutex<FingerprintFields>   fingerprints;
        rstd::sync::Mutex<ScanCacheStatistics> statistics;
        rstd::sync::Mutex<rstd::collections::HashMap<String, rstd::sync::Arc<CompileScanEvidence>>>
            compile_evidence;

        State(String                        environment,
              bool                          force_refresh,
              frontend::FrontendSourceStore sources,
              bool                          collect_compile_evidence)
            : environment(rstd::move(environment)),
              force_refresh(force_refresh),
              collect_compile_evidence(collect_compile_evidence),
              sources(rstd::move(sources)),
              fingerprints(FingerprintFields {}),
              statistics(ScanCacheStatistics {}),
              compile_evidence(
                  rstd::collections::HashMap<String,
                                             rstd::sync::Arc<CompileScanEvidence>>::make()) {}
    };

    rstd::sync::Arc<State> state_;

    explicit ScanCacheSession(rstd::sync::Arc<State> state): state_(rstd::move(state)) {}

    static auto clone_error(const SharedFingerprintError& error) -> CacheError;

    static auto clone_fingerprint_result(const FingerprintResult& value)
        -> CacheResult<FileFingerprint>;

    auto record_miss(ScanCacheMissReason reason) -> void;

    auto miss(ScanCacheMissReason reason) -> CacheResult<ScanCacheLookup>;

    auto file_fingerprint(ref<rstd::path::Path> path, bool verify_current = false) const
        -> CacheResult<FileFingerprint>;

    auto snapshot_matches(const frontend::lexical::SharedSourceSnapshot& snapshot,
                          ref<str> fingerprint) -> CacheResult<bool>;

    auto
    validate_source_snapshots(const FileFingerprint&                                      source,
                              const rstd::collections::BTreeMap<String, FileFingerprint>& files,
                              const Vec<frontend::SourceSnapshotObservation>&             snapshots)
        -> CacheResult<empty>;

    void retain_compile_evidence(ref<str>                                             receipt,
                                 FileFingerprint                                      source,
                                 rstd::collections::BTreeMap<String, FileFingerprint> files,
                                 Vec<frontend::IncludeLookupDependency>               includes,
                                 Vec<frontend::EmbedLookupDependency>                 embeds);

    auto compile_evidence(ref<str> receipt) const -> Option<rstd::sync::Arc<CompileScanEvidence>>;

    static auto receipt(const ScanCacheInput&                                       input,
                        const FileFingerprint&                                      source,
                        const rstd::collections::BTreeMap<String, FileFingerprint>& files,
                        const Vec<frontend::IncludeLookupDependency>&               lookups,
                        const Vec<frontend::EmbedLookupDependency>&                 embed_lookups,
                        const frontend::FrontendResult& result) -> CacheResult<String>;

public:
    static auto create(const CacheEnvironment&              environment,
                       const frontend::FrontendSourceStore& sources,
                       bool collect_compile_evidence = false) -> ScanCacheSession;

    auto clone() const -> ScanCacheSession { return ScanCacheSession { state_.clone() }; }

    auto statistics() const -> ScanCacheStatistics;

    auto compile_inputs(ref<str> receipt) const -> Option<CompileInputs>;

    auto validate_compile_inputs(const CompileInputs& inputs) const -> CompileInputStatus;

    auto begin(ScanCacheInput input) const -> ScanCacheTransaction;

private:
    friend class ScanCacheTransaction;

    auto lookup(const ScanCacheInput& input) -> CacheResult<ScanCacheLookup>;

    auto publish(const ScanCacheInput& input, frontend::UncachedFrontendAnalysis value)
        -> CacheResult<frontend::FrontendAnalysis>;
};

class ScanCacheTransaction {
    ScanCacheSession session_;
    ScanCacheInput   input_;

    ScanCacheTransaction(ScanCacheSession session, ScanCacheInput input)
        : session_(rstd::move(session)), input_(rstd::move(input)) {}

    friend class ScanCacheSession;

public:
    ScanCacheTransaction(ScanCacheTransaction&&) noexcept                    = default;
    auto operator=(ScanCacheTransaction&&) noexcept -> ScanCacheTransaction& = default;

    auto lookup() -> CacheResult<ScanCacheLookup> { return session_.lookup(input_); }

    auto publish(frontend::UncachedFrontendAnalysis value)
        -> CacheResult<frontend::FrontendAnalysis> {
        return session_.publish(input_, rstd::move(value));
    }
};

} // namespace lito
