module;
#include <rstd/macro.hpp>

module lito.driver:build.frontend;

import rstd;
import lito.core;
import lito.cpp;
import :build.error;
import lito.frontend;
import lito.toolchain;
import :cache;
import :build.layout;
import :build.profiling;
import :build.frontend.observer;

using namespace rstd::prelude;
using namespace rstd::literals;

namespace lito
{

struct HeaderClassifierContext {
    const cpp::HeaderOwnershipIndex* ownership {};
};

auto classify_header(const void* context, ref<rstd::path::Path> path)
    -> frontend::HeaderCacheClassification {
    const auto& classifier = *static_cast<const HeaderClassifierContext*>(context);
    if (classifier.ownership == nullptr) return frontend::HeaderCacheClassification {};
    auto classification = classifier.ownership->classify(path);
    return frontend::HeaderCacheClassification {
        .retention_domain = cpp::header_retention_domain(classification),
    };
}

struct FrontendAnalysisTaskOutcome {
    BuildResult<frontend::FrontendAnalysis> analysis;
    frontend::FrontendStatistics            statistics;
    Option<ScanTaskProfile>                 profile;
};

class FrontendAnalysisTask {
    const ClangToolchain*            toolchain_ {};
    const cpp::HeaderOwnershipIndex* header_ownership_ {};
    frontend::FrontendSourceStore    source_store_;
    ScanCacheTransaction             cache_;
    PathBuf                          source_;
    toolchain::PreparedScanInput     input_;
    ScanTaskProfileContext           profile_;

    FrontendAnalysisTask(const ClangToolchain&            toolchain,
                         const cpp::HeaderOwnershipIndex& header_ownership,
                         frontend::FrontendSourceStore    source_store,
                         ScanCacheTransaction             cache,
                         PathBuf                          source,
                         toolchain::PreparedScanInput     input,
                         ScanTaskProfileContext           profile)
        : toolchain_(rstd::addressof(toolchain)),
          header_ownership_(rstd::addressof(header_ownership)),
          source_store_(rstd::move(source_store)),
          cache_(rstd::move(cache)),
          source_(rstd::move(source)),
          input_(rstd::move(input)),
          profile_(rstd::move(profile)) {}

    friend class FrontendAnalysisService;

public:
    FrontendAnalysisTask(FrontendAnalysisTask&&) noexcept                    = default;
    auto operator=(FrontendAnalysisTask&&) noexcept -> FrontendAnalysisTask& = default;

    auto run() && -> BuildResult<FrontendAnalysisTaskOutcome>;
};

class FrontendAnalysisService {
    auto prepare_with_identity(PathBuf                      record,
                               String                       target_identity,
                               ref<rstd::path::Path>        relative_source,
                               ref<str>                     source_origin_identity,
                               ref<rstd::path::Path>        source,
                               const cpp::CompileContext&   context,
                               toolchain::PreparedScanInput scan_input,
                               ref<rstd::path::Path>        working_directory,
                               ScanSourceOrigin origin) -> BuildResult<FrontendAnalysisTask>;

public:
    static auto make(const BuildLayout&               layout,
                     const ClangToolchain&            toolchain,
                     const cpp::HeaderOwnershipIndex& header_ownership,
                     frontend::FrontendService&       frontend_service,
                     ScanCacheSession&                cache,
                     ScanProfiler&                    profiler) -> FrontendAnalysisService;

    auto prepare(const lito::package::PackageTargetId& target,
                 ref<rstd::path::Path>                 relative_source,
                 ref<str>                              source_origin_identity,
                 ref<rstd::path::Path>                 source,
                 const cpp::CompileContext&            context,
                 const cpp::PackageCompileMetadata&    compile_metadata,
                 cpp::CppSourceDialect                 cpp_dialect,
                 ref<rstd::path::Path>                 working_directory,
                 ScanSourceOrigin                      origin) -> BuildResult<FrontendAnalysisTask>;

    auto commit(FrontendAnalysisTaskOutcome outcome) -> BuildResult<frontend::FrontendAnalysis>;

    auto project(frontend::FrontendAnalysis analysis, lito::manifest::PackageLanguage language)
        -> Result<cpp::SourceScanArtifact, String>;

    auto analyze(const lito::package::PackageTargetId& target,
                 ref<rstd::path::Path>                 relative_source,
                 ref<str>                              source_origin_identity,
                 ref<rstd::path::Path>                 source,
                 const cpp::CompileContext&            context,
                 const cpp::PackageCompileMetadata&    compile_metadata,
                 cpp::CppSourceDialect                 cpp_dialect,
                 ref<rstd::path::Path>                 working_directory)
        -> BuildResult<frontend::FrontendAnalysis>;

    auto analyze_standard_module(ref<str>                   logical_name,
                                 ref<str>                   standard_library_context_identity,
                                 ref<str>                   source_origin_identity,
                                 ref<rstd::path::Path>      source,
                                 const cpp::CompileContext& context,
                                 ref<rstd::path::Path>      working_directory)
        -> BuildResult<frontend::FrontendAnalysis>;

    auto profiler() noexcept -> ScanProfiler& { return profiler_; }

    auto statistics() const -> frontend::FrontendStatistics;

    auto release_source_cache()
        -> Result<frontend::SourceCacheReleaseReceipt, frontend::SourceCacheReleaseError> {
        return source_store_.release();
    }

    auto record_source_release(frontend::SourceCacheReleaseReceipt receipt) -> void {
        source_release_ = Some(rstd::move(receipt));
    }

    auto release_header_domain(ref<str> domain) -> void { source_store_.release_domain(domain); }

private:
    FrontendAnalysisService(const BuildLayout&               layout,
                            const ClangToolchain&            toolchain,
                            const cpp::HeaderOwnershipIndex& header_ownership,
                            frontend::FrontendSourceStore    source_store,
                            ScanCacheSession                 cache,
                            ScanProfiler&                    profiler)
        : layout_(layout),
          toolchain_(toolchain),
          header_ownership_(header_ownership),
          source_store_(rstd::move(source_store)),
          source_release_(),
          cache_(rstd::move(cache)),
          profiler_(profiler) {}

    const BuildLayout&                          layout_;
    const ClangToolchain&                       toolchain_;
    const cpp::HeaderOwnershipIndex&            header_ownership_;
    frontend::FrontendSourceStore               source_store_;
    Option<frontend::SourceCacheReleaseReceipt> source_release_;
    ScanCacheSession                            cache_;
    ScanProfiler&                               profiler_;
    frontend::FrontendStatistics                statistics_;
};

} // namespace lito
