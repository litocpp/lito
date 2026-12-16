export module lito.driver:build.profiling;

import rstd;
import rstd.bench;
import lito.frontend.preprocessor;
import :cache.compile_result;

using namespace rstd::prelude;
using namespace rstd::literals;

namespace lito
{

auto probe_error_message(const rstd::bench::probe::ProbeError& error) -> String {
    if (error.is_ProbeIdExhausted()) return "scan probe id exhausted"_Str;
    if (error.is_SchemaMismatch()) return "scan probe schema mismatch"_Str;
    const auto& diagnostic = error.as_Diagnostic().reason;
    if (diagnostic.is_InvalidProbe()) return "invalid scan probe"_Str;
    if (diagnostic.is_WrongThread()) return "scan probe used from another thread"_Str;
    if (diagnostic.is_ActiveSpanOverflow()) {
        return "scan probe active span capacity exceeded"_Str;
    }
    if (diagnostic.is_NonLifo()) return "scan probe spans ended out of order"_Str;
    if (diagnostic.is_ActiveSpansPending()) {
        return "scan probe has active spans at completion"_Str;
    }
    if (diagnostic.is_FrameAlreadyActive()) return "scan probe frame is active"_Str;
    if (diagnostic.is_NoActiveFrame()) return "scan probe frame is not active"_Str;
    if (diagnostic.is_FrameStillActive()) return "scan probe frame is pending"_Str;
    if (diagnostic.is_SequenceExhausted()) return "scan probe sequence exhausted"_Str;
    return "scan probe clock stalled"_Str;
}

} // namespace lito

export namespace lito
{

enum class ScanProbe
{
    Total,
    Plan,
    Discovery,
    PrepareUnits,
    ClassifyUnits,
    Conventions,
    ModuleGraph,
    Frontend,
    Environment,
    Preprocessor,
    PredefinedMacros,
    TranslationUnit,
    SourceResolve,
    SourceRead,
    Lex,
    Count,
};

enum class ScanSourceOrigin
{
    Discovery,
    Classify,
    StandardLibrary,
};

enum class BuildOperation
{
    Compile,
    Archive,
    Link,
    Strip,
    ArtifactProcess,
};

enum class BuildStage
{
    Total,
    ProductBegin,
    Environment,
    ProjectPrepare,
    TargetPrepare,
    Script,
    RuntimeResource,
    Scan,
    Plugin,
    CompilePlan,
    CompileCacheCheck,
    CompileExecute,
    CompileCacheFinish,
    Archive,
    Link,
    ArtifactProcess,
    ProductFinalize,
    ProductPublish,
    Count,
};

enum class ExternalPreparationOperation
{
    SourceFetch,
    SourceExtract,
    CMakeConfigure,
    CMakeBuild,
    CMakeInstall,
    CMakeQuery,
    CMakeQueryBuild,
    CMakeSnapshot,
    CargoMetadata,
    CargoBuild,
    CargoReuse,
};

enum class ScanTimingCategory
{
    Orchestration,
    Environment,
    Preprocessor,
    Source,
};

auto scan_timing_category_label(ScanTimingCategory category) noexcept -> ref<str> {
    switch (category) {
    case ScanTimingCategory::Orchestration: return "scan.orchestration"_str;
    case ScanTimingCategory::Environment: return "scan.environment"_str;
    case ScanTimingCategory::Preprocessor: return "scan.preprocessor"_str;
    case ScanTimingCategory::Source: return "scan.source"_str;
    }
    return "scan.unknown"_str;
}

auto build_operation_label(BuildOperation operation) noexcept -> ref<str> {
    switch (operation) {
    case BuildOperation::Compile: return "build.compile"_str;
    case BuildOperation::Archive: return "build.archive"_str;
    case BuildOperation::Link: return "build.link"_str;
    case BuildOperation::Strip: return "build.strip"_str;
    case BuildOperation::ArtifactProcess: return "build.artifact-process"_str;
    }
    return "build.unknown"_str;
}

auto build_stage_label(BuildStage stage) noexcept -> ref<str> {
    switch (stage) {
    case BuildStage::Total: return "build.total"_str;
    case BuildStage::ProductBegin: return "build.product.begin"_str;
    case BuildStage::Environment: return "build.environment"_str;
    case BuildStage::ProjectPrepare: return "build.project-prepare"_str;
    case BuildStage::TargetPrepare: return "build.target-prepare"_str;
    case BuildStage::Script: return "build.script"_str;
    case BuildStage::RuntimeResource: return "build.runtime-resource"_str;
    case BuildStage::Scan: return "build.scan"_str;
    case BuildStage::Plugin: return "build.plugin"_str;
    case BuildStage::CompilePlan: return "build.compile-plan"_str;
    case BuildStage::CompileCacheCheck: return "build.compile-cache-check"_str;
    case BuildStage::CompileExecute: return "build.compile-execute"_str;
    case BuildStage::CompileCacheFinish: return "build.compile-cache-finish"_str;
    case BuildStage::Archive: return "build.archive"_str;
    case BuildStage::Link: return "build.link"_str;
    case BuildStage::ArtifactProcess: return "build.artifact-process"_str;
    case BuildStage::ProductFinalize: return "build.product-finalize"_str;
    case BuildStage::ProductPublish: return "build.product-publish"_str;
    case BuildStage::Count: break;
    }
    return "build.unknown"_str;
}

auto external_preparation_operation_label(ExternalPreparationOperation operation) noexcept
    -> ref<str> {
    switch (operation) {
    case ExternalPreparationOperation::SourceFetch: return "external.source.fetch"_str;
    case ExternalPreparationOperation::SourceExtract: return "external.source.extract"_str;
    case ExternalPreparationOperation::CMakeConfigure: return "external.cmake.configure"_str;
    case ExternalPreparationOperation::CMakeBuild: return "external.cmake.build"_str;
    case ExternalPreparationOperation::CMakeInstall: return "external.cmake.install"_str;
    case ExternalPreparationOperation::CMakeQuery: return "external.cmake.query"_str;
    case ExternalPreparationOperation::CMakeQueryBuild: return "external.cmake.query-build"_str;
    case ExternalPreparationOperation::CMakeSnapshot: return "external.cmake.snapshot"_str;
    case ExternalPreparationOperation::CargoMetadata: return "external.cargo.metadata"_str;
    case ExternalPreparationOperation::CargoBuild: return "external.cargo.build"_str;
    case ExternalPreparationOperation::CargoReuse: return "external.cargo.reuse"_str;
    }
    return "external.cmake.unknown"_str;
}

struct BuildOperationTiming {
    usize                count {};
    rstd::time::Duration total;
};

class ExternalPreparationTimingReport {
    BuildOperationTiming source_fetch_;
    BuildOperationTiming source_extract_;
    BuildOperationTiming cmake_configure_;
    BuildOperationTiming cmake_build_;
    BuildOperationTiming cmake_install_;
    BuildOperationTiming cmake_query_;
    BuildOperationTiming cmake_query_build_;
    BuildOperationTiming cmake_snapshot_;
    BuildOperationTiming cargo_metadata_;
    BuildOperationTiming cargo_build_;
    BuildOperationTiming cargo_reuse_;

    auto timing_mut(ExternalPreparationOperation operation) noexcept -> BuildOperationTiming& {
        switch (operation) {
        case ExternalPreparationOperation::SourceFetch: return source_fetch_;
        case ExternalPreparationOperation::SourceExtract: return source_extract_;
        case ExternalPreparationOperation::CMakeConfigure: return cmake_configure_;
        case ExternalPreparationOperation::CMakeBuild: return cmake_build_;
        case ExternalPreparationOperation::CMakeInstall: return cmake_install_;
        case ExternalPreparationOperation::CMakeQuery: return cmake_query_;
        case ExternalPreparationOperation::CMakeQueryBuild: return cmake_query_build_;
        case ExternalPreparationOperation::CMakeSnapshot: return cmake_snapshot_;
        case ExternalPreparationOperation::CargoMetadata: return cargo_metadata_;
        case ExternalPreparationOperation::CargoBuild: return cargo_build_;
        case ExternalPreparationOperation::CargoReuse: return cargo_reuse_;
        }
        return cmake_snapshot_;
    }

public:
    void record(ExternalPreparationOperation operation, rstd::time::Duration elapsed) noexcept {
        auto& timing = timing_mut(operation);
        if (timing.count != usize::MAX) ++timing.count;
        timing.total = timing.total.saturating_add(elapsed);
    }

    auto timing(ExternalPreparationOperation operation) const noexcept
        -> const BuildOperationTiming& {
        switch (operation) {
        case ExternalPreparationOperation::SourceFetch: return source_fetch_;
        case ExternalPreparationOperation::SourceExtract: return source_extract_;
        case ExternalPreparationOperation::CMakeConfigure: return cmake_configure_;
        case ExternalPreparationOperation::CMakeBuild: return cmake_build_;
        case ExternalPreparationOperation::CMakeInstall: return cmake_install_;
        case ExternalPreparationOperation::CMakeQuery: return cmake_query_;
        case ExternalPreparationOperation::CMakeQueryBuild: return cmake_query_build_;
        case ExternalPreparationOperation::CMakeSnapshot: return cmake_snapshot_;
        case ExternalPreparationOperation::CargoMetadata: return cargo_metadata_;
        case ExternalPreparationOperation::CargoBuild: return cargo_build_;
        case ExternalPreparationOperation::CargoReuse: return cargo_reuse_;
        }
        return cmake_snapshot_;
    }
};

class BuildStageTimingReport {
    static constexpr auto STAGE_COUNT = static_cast<rstd::size_t>(BuildStage::Count);

    array<BuildOperationTiming, STAGE_COUNT> timings_;

public:
    class Scope;

private:
    Scope* active_ {};

    static auto index(BuildStage stage) noexcept -> usize {
        return usize(static_cast<rstd::size_t>(stage));
    }

public:
    class Scope {
        BuildStageTimingReport* report_;
        Scope*                  parent_;
        BuildStage              stage_;
        rstd::time::Instant     started_ { rstd::time::Instant::now() };
        rstd::time::Duration    children_;

    public:
        Scope(BuildStageTimingReport& report, BuildStage stage)
            : report_(&report), parent_(report.active_), stage_(stage) {
            report.active_ = this;
        }
        Scope(const Scope&) = delete;
        Scope(Scope&& other) noexcept
            : report_(other.report_),
              parent_(other.parent_),
              stage_(other.stage_),
              started_(other.started_),
              children_(other.children_) {
            if (report_ != nullptr) report_->active_ = this;
            other.report_ = nullptr;
        }
        ~Scope() { finish(); }

        void finish(rstd::time::Duration elapsed) noexcept {
            if (report_ == nullptr) return;
            if (report_->active_ != this || elapsed < children_)
                rstd::panic { "build timing scopes must finish in nesting order" };
            report_->record(stage_, elapsed.saturating_sub(children_));
            if (parent_ != nullptr) parent_->children_ = parent_->children_.saturating_add(elapsed);
            report_->active_ = parent_;
            report_          = nullptr;
        }
        void finish() noexcept { finish(started_.elapsed()); }
    };

    auto scope(BuildStage stage) -> Scope { return Scope(*this, stage); }

    void record(BuildStage stage, rstd::time::Duration elapsed) noexcept {
        if (stage == BuildStage::Count) return;
        auto& timing = timings_[index(stage)];
        if (timing.count != usize::MAX) ++timing.count;
        timing.total = timing.total.saturating_add(elapsed);
    }

    template<typename F>
    auto measure(BuildStage stage, F&& function) -> decltype(function()) {
        auto measured = scope(stage);
        auto result   = function();
        return result;
    }

    auto timing(BuildStage stage) const noexcept -> const BuildOperationTiming& {
        return timings_[index(stage)];
    }

    auto attributed() const noexcept -> rstd::time::Duration {
        auto total = rstd::time::Duration {};
        for (auto index = usize(1); index < usize(STAGE_COUNT); ++index) {
            total = total.saturating_add(timings_[index].total);
        }
        return total;
    }

    auto unattributed() const noexcept -> rstd::time::Duration {
        return timing(BuildStage::Total).total.saturating_sub(attributed());
    }
};

struct CompileCacheCheckStatistics {
    usize                batches {};
    usize                evaluations {};
    usize                hits {};
    usize                misses {};
    usize                jobs {};
    usize                max_in_flight {};
    usize                max_active {};
    rstd::time::Duration wall;
    rstd::time::Duration task_work;
    rstd::time::Duration coordinator_work;

    void merge(const CompileCacheCheckStatistics& other) {
        batches += other.batches;
        evaluations += other.evaluations;
        hits += other.hits;
        misses += other.misses;
        if (other.jobs > jobs) jobs = other.jobs;
        if (other.max_in_flight > max_in_flight) max_in_flight = other.max_in_flight;
        if (other.max_active > max_active) max_active = other.max_active;
        wall             = wall.saturating_add(other.wall);
        task_work        = task_work.saturating_add(other.task_work);
        coordinator_work = coordinator_work.saturating_add(other.coordinator_work);
    }
};

struct SharedCacheStatistics {
    array<usize, static_cast<rstd::size_t>(SharedCacheLookup::Count)>      lookups {};
    array<usize, static_cast<rstd::size_t>(SharedCachePublication::Count)> publications {};
    u64                                                                    restored_bytes {};
    rstd::time::Duration                                                   restore_time;
    rstd::time::Duration                                                   lock_wait;

    auto count(SharedCacheLookup lookup) const -> usize {
        return lookups[usize(static_cast<rstd::size_t>(lookup))];
    }

    auto count(SharedCachePublication publication) const -> usize {
        return publications[usize(static_cast<rstd::size_t>(publication))];
    }

    void record(SharedCacheLookup      lookup,
                SharedCachePublication publication,
                u64                    bytes,
                rstd::time::Duration   restore,
                rstd::time::Duration   waiting) {
        ++lookups[usize(static_cast<rstd::size_t>(lookup))];
        ++publications[usize(static_cast<rstd::size_t>(publication))];
        restored_bytes += bytes;
        restore_time = restore_time.saturating_add(restore);
        lock_wait    = lock_wait.saturating_add(waiting);
    }

    void merge(const SharedCacheStatistics& other) {
        for (usize index {}; index < lookups.len(); ++index) lookups[index] += other.lookups[index];
        for (usize index {}; index < publications.len(); ++index)
            publications[index] += other.publications[index];
        restored_bytes += other.restored_bytes;
        restore_time = restore_time.saturating_add(other.restore_time);
        lock_wait    = lock_wait.saturating_add(other.lock_wait);
    }
};

struct CompileExecutionStatistics {
    CompileCacheCheckStatistics cache_check;
    SharedCacheStatistics       shared_cache;
    usize                       jobs {};
    usize                       max_in_flight {};
    usize                       tasks {};
    usize                       reused {};
    usize                       failed {};
    usize                       blocked {};
    usize                       max_active {};
    usize                       plan_nodes {};
    usize                       plan_retained_bytes {};
    usize                       plan_invocation_bytes {};
    usize                       plan_dependency_bytes {};
    usize                       documentation_units {};
    usize                       documentation_retained_bytes {};
    usize                       cache_evaluations {};
    usize                       cache_retained_bytes_peak {};
    rstd::time::Duration        ready_wait;
    rstd::time::Duration        completion_wait;
    rstd::time::Duration        task_work;
    rstd::time::Duration        coordinator_work;
    rstd::time::Duration        wall;

    void merge(const CompileExecutionStatistics& other) {
        cache_check.merge(other.cache_check);
        shared_cache.merge(other.shared_cache);
        tasks += other.tasks;
        reused += other.reused;
        failed += other.failed;
        blocked += other.blocked;
        cache_evaluations = cache_check.evaluations;
        auto peak         = [](usize& value, usize candidate) {
            if (candidate > value) value = candidate;
        };
        peak(jobs, other.jobs);
        peak(max_in_flight, other.max_in_flight);
        peak(max_active, other.max_active);
        peak(plan_nodes, other.plan_nodes);
        peak(plan_retained_bytes, other.plan_retained_bytes);
        peak(plan_invocation_bytes, other.plan_invocation_bytes);
        peak(plan_dependency_bytes, other.plan_dependency_bytes);
        peak(documentation_units, other.documentation_units);
        peak(documentation_retained_bytes, other.documentation_retained_bytes);
        peak(cache_retained_bytes_peak, other.cache_retained_bytes_peak);
        ready_wait       = ready_wait.saturating_add(other.ready_wait);
        completion_wait  = completion_wait.saturating_add(other.completion_wait);
        task_work        = task_work.saturating_add(other.task_work);
        coordinator_work = coordinator_work.saturating_add(other.coordinator_work);
        wall             = wall.saturating_add(other.wall);
    }
};

class BuildTimingReport {
    BuildOperationTiming compile_;
    BuildOperationTiming archive_;
    BuildOperationTiming link_;
    BuildOperationTiming strip_;
    BuildOperationTiming artifact_process_;

    auto timing_mut(BuildOperation operation) noexcept -> BuildOperationTiming& {
        switch (operation) {
        case BuildOperation::Compile: return compile_;
        case BuildOperation::Archive: return archive_;
        case BuildOperation::Link: return link_;
        case BuildOperation::Strip: return strip_;
        case BuildOperation::ArtifactProcess: return artifact_process_;
        }
        return link_;
    }

public:
    void record(BuildOperation operation, rstd::time::Duration elapsed) noexcept {
        auto& timing = timing_mut(operation);
        if (timing.count != usize::MAX) ++timing.count;
        timing.total = timing.total.saturating_add(elapsed);
    }

    auto timing(BuildOperation operation) const noexcept -> const BuildOperationTiming& {
        switch (operation) {
        case BuildOperation::Compile: return compile_;
        case BuildOperation::Archive: return archive_;
        case BuildOperation::Link: return link_;
        case BuildOperation::Strip: return strip_;
        case BuildOperation::ArtifactProcess: return artifact_process_;
        }
        return link_;
    }
};

auto scan_source_origin_label(ScanSourceOrigin origin) noexcept -> ref<str> {
    switch (origin) {
    case ScanSourceOrigin::Discovery: return "discovery"_str;
    case ScanSourceOrigin::Classify: return "classify"_str;
    case ScanSourceOrigin::StandardLibrary: return "standard-library"_str;
    }
    return "unknown"_str;
}

auto scan_probe_label(ScanProbe probe) noexcept -> ref<str> {
    switch (probe) {
    case ScanProbe::Total: return "scan.total"_str;
    case ScanProbe::Plan: return "scan.plan"_str;
    case ScanProbe::Discovery: return "scan.discovery"_str;
    case ScanProbe::PrepareUnits: return "scan.prepare-units"_str;
    case ScanProbe::ClassifyUnits: return "scan.classify-units"_str;
    case ScanProbe::Conventions: return "scan.conventions"_str;
    case ScanProbe::ModuleGraph: return "scan.module-graph"_str;
    case ScanProbe::Frontend: return "scan.frontend"_str;
    case ScanProbe::Environment: return "scan.environment"_str;
    case ScanProbe::Preprocessor: return "scan.preprocessor"_str;
    case ScanProbe::PredefinedMacros: return "scan.preprocessor.predefined-macros"_str;
    case ScanProbe::TranslationUnit: return "scan.preprocessor.translation-unit"_str;
    case ScanProbe::SourceResolve: return "scan.source-resolve"_str;
    case ScanProbe::SourceRead: return "scan.source-read"_str;
    case ScanProbe::Lex: return "scan.lex"_str;
    case ScanProbe::Count: break;
    }
    return "scan.unknown"_str;
}

struct ScanSourceFrame {
    u64                                            id;
    String                                         target;
    rstd::path::PathBuf                            source;
    ScanSourceOrigin                               origin { ScanSourceOrigin::Discovery };
    frontend::preprocessor::PreprocessorStatistics preprocessor;
};

struct ScanSourceTiming {
    u64                              frame;
    rstd::bench::probe::ProbeSummary summary;
};

struct ScanExecutionStatistics {
    usize                jobs {};
    usize                max_in_flight {};
    usize                tasks {};
    usize                max_active {};
    rstd::time::Duration ready_wait;
    rstd::time::Duration completion_wait;
    rstd::time::Duration task_work;

    void merge(const ScanExecutionStatistics& other) noexcept {
        if (other.jobs > jobs) jobs = other.jobs;
        if (other.max_in_flight > max_in_flight) max_in_flight = other.max_in_flight;
        if (other.max_active > max_active) max_active = other.max_active;
        tasks += other.tasks;
        ready_wait      = ready_wait.saturating_add(other.ready_wait);
        completion_wait = completion_wait.saturating_add(other.completion_wait);
        task_work       = task_work.saturating_add(other.task_work);
    }
};

struct ScanTaskProfile {
    rstd::bench::probe::ProbeBatch batch;
    ScanSourceFrame                frame;
};

class ScanTaskProfileContext {
    rstd::sync::Arc<rstd::bench::probe::ProbeSession> session_;
    Vec<rstd::bench::probe::ProbeId>                  probes_;
    ScanSourceFrame                                   frame_;

    ScanTaskProfileContext(rstd::sync::Arc<rstd::bench::probe::ProbeSession> session,
                           Vec<rstd::bench::probe::ProbeId>                  probes,
                           ScanSourceFrame                                   frame)
        : session_(rstd::move(session)), probes_(rstd::move(probes)), frame_(rstd::move(frame)) {}

    friend class ScanProfiler;
    friend class ScanTaskProfiler;

public:
    ScanTaskProfileContext(ScanTaskProfileContext&&) noexcept                    = default;
    auto operator=(ScanTaskProfileContext&&) noexcept -> ScanTaskProfileContext& = default;
};

class ScanProfileReport {
    rstd::bench::probe::ProbeReport aggregate_;
    rstd::bench::probe::ProbeReport sources_;
    Vec<ScanSourceFrame>            frames_;
    ScanExecutionStatistics         execution_;

    auto exclusive(ScanProbe probe) const noexcept -> rstd::time::Duration {
        const auto* value = timing(probe);
        return value == nullptr ? rstd::time::Duration {} : value->exclusive_total;
    }

public:
    ScanProfileReport(rstd::bench::probe::ProbeReport aggregate,
                      rstd::bench::probe::ProbeReport sources,
                      Vec<ScanSourceFrame>            frames,
                      ScanExecutionStatistics         execution)
        : aggregate_(rstd::move(aggregate)),
          sources_(rstd::move(sources)),
          frames_(rstd::move(frames)),
          execution_(execution) {}

    auto aggregate() const noexcept -> const rstd::bench::probe::ProbeReport& { return aggregate_; }

    auto sources() const noexcept -> const rstd::bench::probe::ProbeReport& { return sources_; }

    auto frames() const noexcept -> slice<ScanSourceFrame> { return frames_.as_slice(); }

    auto execution() const noexcept -> const ScanExecutionStatistics& { return execution_; }

    auto frame(u64 id) const noexcept -> const ScanSourceFrame* {
        for (const auto& value : frames_) {
            if (value.id == id) return rstd::addressof(value);
        }
        return nullptr;
    }

    auto timing(ScanProbe probe) const noexcept -> const rstd::bench::probe::ProbeSummary* {
        for (const auto& value : aggregate_.overall()) {
            auto label = aggregate_.schema()->label(value.probe);
            if (label.is_some() && *label == scan_probe_label(probe)) {
                return rstd::addressof(value);
            }
        }
        return nullptr;
    }

    auto total() const noexcept -> rstd::time::Duration {
        const auto* value = timing(ScanProbe::Total);
        return value == nullptr ? rstd::time::Duration {} : value->inclusive_total;
    }

    auto category_timing(ScanTimingCategory category) const noexcept -> rstd::time::Duration {
        auto result = rstd::time::Duration {};
        auto add    = [&](ScanProbe probe) {
            result = result.saturating_add(exclusive(probe));
        };
        switch (category) {
        case ScanTimingCategory::Orchestration:
            add(ScanProbe::Total);
            add(ScanProbe::Plan);
            add(ScanProbe::Discovery);
            add(ScanProbe::PrepareUnits);
            add(ScanProbe::ClassifyUnits);
            add(ScanProbe::Conventions);
            add(ScanProbe::ModuleGraph);
            add(ScanProbe::Frontend);
            break;
        case ScanTimingCategory::Environment: add(ScanProbe::Environment); break;
        case ScanTimingCategory::Preprocessor:
            add(ScanProbe::Preprocessor);
            add(ScanProbe::PredefinedMacros);
            add(ScanProbe::TranslationUnit);
            break;
        case ScanTimingCategory::Source:
            add(ScanProbe::SourceResolve);
            add(ScanProbe::SourceRead);
            add(ScanProbe::Lex);
            break;
        }
        return result;
    }

    auto slow_sources(ScanProbe probe, usize limit) const -> Vec<ScanSourceTiming> {
        auto result = Vec<ScanSourceTiming>::make();
        for (const auto& value : sources_.by_frame()) {
            auto label = sources_.schema()->label(value.summary.probe);
            if (label.is_none() || *label != scan_probe_label(probe)) continue;
            result.push(ScanSourceTiming {
                .frame   = value.frame,
                .summary = value.summary,
            });
        }
        rstd::slice_::sort_unstable_by(
            result.as_mut_slice().as_mut_ref(),
            [](const ScanSourceTiming& left, const ScanSourceTiming& right) {
                return left.summary.inclusive_total > right.summary.inclusive_total;
            });
        if (result.len() > limit) result.truncate(limit);
        return result;
    }
};

class ScanSpanGuard {
    rstd::bench::probe::SpanGuard aggregate_;
    rstd::bench::probe::SpanGuard source_;

public:
    ScanSpanGuard(rstd::bench::probe::SpanGuard aggregate,
                  rstd::bench::probe::SpanGuard source) noexcept
        : aggregate_(rstd::move(aggregate)), source_(rstd::move(source)) {}

    ScanSpanGuard()                                            = default;
    ScanSpanGuard(const ScanSpanGuard&)                        = delete;
    auto operator=(const ScanSpanGuard&) -> ScanSpanGuard&     = delete;
    ScanSpanGuard(ScanSpanGuard&&) noexcept                    = default;
    auto operator=(ScanSpanGuard&&) noexcept -> ScanSpanGuard& = default;

    auto finish() noexcept -> Result<empty, rstd::bench::probe::ProbeError> {
        auto source_result    = source_.finish();
        auto aggregate_result = aggregate_.finish();
        if (source_result.is_err()) return source_result;
        return aggregate_result;
    }
};

class ScanTaskProfiler {
    rstd::bench::probe::ProbeRecorder recorder_;
    Vec<rstd::bench::probe::ProbeId>  probes_;
    ScanSourceFrame                   frame_;
    bool                              active_ { true };

    ScanTaskProfiler(rstd::bench::probe::ProbeRecorder recorder,
                     Vec<rstd::bench::probe::ProbeId>  probes,
                     ScanSourceFrame                   frame)
        : recorder_(rstd::move(recorder)), probes_(rstd::move(probes)), frame_(rstd::move(frame)) {}

    auto probe(ScanProbe value) const noexcept -> rstd::bench::probe::ProbeId {
        return probes_[usize(static_cast<size_t>(value))];
    }

public:
    static auto create(ScanTaskProfileContext context) -> Result<ScanTaskProfiler, String> {
        auto config            = rstd::bench::probe::RecorderConfig {};
        config.sample_capacity = usize(64);
        config.overflow        = rstd::bench::probe::OverflowPolicy::Grow();
        auto recorder          = context.session_->recorder(rstd::move(config));
        auto begun             = recorder.begin_frame(context.frame_.id);
        if (begun.is_err()) {
            return Err(probe_error_message(rstd::move(begun).unwrap_err_unchecked()));
        }
        return Ok(ScanTaskProfiler(
            rstd::move(recorder), rstd::move(context.probes_), rstd::move(context.frame_)));
    }

    auto span(ScanProbe value) noexcept -> ScanSpanGuard {
        return ScanSpanGuard(recorder_.span(probe(value)), {});
    }

    template<typename Function>
    decltype(auto) measure(ScanProbe value, Function&& function) {
        auto guard = span(value);
        return rstd::forward<Function>(function)();
    }

    auto complete(ScanSpanGuard& span) -> Result<empty, String> {
        auto result = span.finish();
        if (result.is_err()) {
            return Err(probe_error_message(rstd::move(result).unwrap_err_unchecked()));
        }
        return Ok(empty {});
    }

    auto record_preprocessor_statistics(
        const frontend::preprocessor::PreprocessorStatistics& statistics) noexcept -> void {
        frame_.preprocessor = statistics;
    }

    auto finish() -> Result<ScanTaskProfile, String> {
        if (! active_) return Err("scan task profile is already complete"_Str);
        auto ended = recorder_.end_frame();
        if (ended.is_err()) {
            return Err(probe_error_message(rstd::move(ended).unwrap_err_unchecked()));
        }
        active_ = false;
        return Ok(ScanTaskProfile {
            .batch = rstd::move(ended).unwrap_unchecked(),
            .frame = rstd::move(frame_),
        });
    }
};

class ScanProfiler {
    rstd::sync::Arc<rstd::bench::probe::ProbeSession> session_;
    rstd::bench::probe::ProbeRecorder                 aggregate_recorder_;
    rstd::bench::probe::ProbeRecorder                 source_recorder_;
    rstd::bench::probe::ProbeCollector                aggregate_collector_;
    rstd::bench::probe::ProbeCollector                source_collector_;
    Vec<rstd::bench::probe::ProbeId>                  probes_;
    Vec<ScanSourceFrame>                              source_frames_;
    u64                                               next_source_frame_ { u64(1) };
    bool                                              source_frame_active_ {};
    ScanExecutionStatistics                           execution_;

    ScanProfiler(rstd::sync::Arc<rstd::bench::probe::ProbeSession> session,
                 rstd::bench::probe::ProbeRecorder                 aggregate_recorder,
                 rstd::bench::probe::ProbeRecorder                 source_recorder,
                 rstd::bench::probe::ProbeCollector                aggregate_collector,
                 rstd::bench::probe::ProbeCollector                source_collector,
                 Vec<rstd::bench::probe::ProbeId>                  probes)
        : session_(rstd::move(session)),
          aggregate_recorder_(rstd::move(aggregate_recorder)),
          source_recorder_(rstd::move(source_recorder)),
          aggregate_collector_(rstd::move(aggregate_collector)),
          source_collector_(rstd::move(source_collector)),
          probes_(rstd::move(probes)),
          source_frames_(Vec<ScanSourceFrame>::make()) {}

    auto probe(ScanProbe value) const noexcept -> rstd::bench::probe::ProbeId {
        return probes_[usize(static_cast<size_t>(value))];
    }

public:
    static auto create() -> Result<ScanProfiler, String> {
        auto registry = rstd::bench::probe::ProbeRegistry::new_();
        auto probes   = Vec<rstd::bench::probe::ProbeId>::with_capacity(
            usize(static_cast<size_t>(ScanProbe::Count)));
        for (auto index = size_t {}; index < static_cast<size_t>(ScanProbe::Count); ++index) {
            auto registered =
                registry.register_probe(scan_probe_label(static_cast<ScanProbe>(index)));
            if (registered.is_err()) {
                return Err(probe_error_message(rstd::move(registered).unwrap_err_unchecked()));
            }
            probes.push(rstd::move(registered).unwrap_unchecked());
        }
        auto schema  = rstd::move(registry).freeze();
        auto session = rstd::sync::Arc<rstd::bench::probe::ProbeSession>::make(
            schema.clone(), rstd::bench::SteadyClock {});
        auto config              = rstd::bench::probe::RecorderConfig {};
        config.overflow          = rstd::bench::probe::OverflowPolicy::Grow();
        auto source_config       = config;
        auto aggregate_recorder  = session->recorder(rstd::move(config));
        auto source_recorder     = session->recorder(rstd::move(source_config));
        auto aggregate_collector = rstd::bench::probe::ProbeCollector::new_(schema.clone());
        auto source_collector    = rstd::bench::probe::ProbeCollector::new_(schema.clone());
        return Ok(ScanProfiler(rstd::move(session),
                               rstd::move(aggregate_recorder),
                               rstd::move(source_recorder),
                               rstd::move(aggregate_collector),
                               rstd::move(source_collector),
                               rstd::move(probes)));
    }

    auto task(ref<str> target, ref<rstd::path::Path> source, ScanSourceOrigin origin)
        -> Result<ScanTaskProfileContext, String> {
        if (next_source_frame_ == u64::MAX) {
            return Err("scan source frame id exhausted"_Str);
        }
        auto task_probes = Vec<rstd::bench::probe::ProbeId>::with_capacity(probes_.len());
        for (auto value : probes_) task_probes.push(rstd::move(value));
        auto context = ScanTaskProfileContext(session_.clone(),
                                              rstd::move(task_probes),
                                              ScanSourceFrame {
                                                  .id     = next_source_frame_,
                                                  .target = String::make(target),
                                                  .source = rstd::path::PathBuf::from(source),
                                                  .origin = origin,
                                              });
        ++next_source_frame_;
        return Ok(rstd::move(context));
    }

    auto ingest(ScanTaskProfile profile) -> Result<empty, String> {
        auto aggregate = aggregate_collector_.ingest(profile.batch);
        if (aggregate.is_err()) {
            return Err(probe_error_message(rstd::move(aggregate).unwrap_err_unchecked()));
        }
        auto source = source_collector_.ingest(profile.batch);
        if (source.is_err()) {
            return Err(probe_error_message(rstd::move(source).unwrap_err_unchecked()));
        }
        source_frames_.push(rstd::move(profile.frame));
        return Ok(empty {});
    }

    auto record_execution(const ScanExecutionStatistics& statistics) noexcept -> void {
        execution_.merge(statistics);
    }

    auto span(ScanProbe value) noexcept -> ScanSpanGuard {
        auto source = rstd::bench::probe::SpanGuard {};
        if (source_frame_active_) source = source_recorder_.span(probe(value));
        return ScanSpanGuard(aggregate_recorder_.span(probe(value)), rstd::move(source));
    }

    template<typename Function>
    decltype(auto) measure(ScanProbe value, Function&& function) {
        auto guard = span(value);
        return rstd::forward<Function>(function)();
    }

    auto complete(ScanSpanGuard& span) -> Result<empty, String> {
        auto result = span.finish();
        if (result.is_err()) {
            return Err(probe_error_message(rstd::move(result).unwrap_err_unchecked()));
        }
        return Ok(empty {});
    }

    auto begin_source_frame(ref<str> target, ref<rstd::path::Path> source, ScanSourceOrigin origin)
        -> Result<empty, String> {
        if (next_source_frame_ == u64::MAX) {
            return Err("scan source frame id exhausted"_Str);
        }
        auto begun = source_recorder_.begin_frame(next_source_frame_);
        if (begun.is_err()) {
            return Err(probe_error_message(rstd::move(begun).unwrap_err_unchecked()));
        }
        source_frames_.push(ScanSourceFrame {
            .id     = next_source_frame_,
            .target = String::make(target),
            .source = rstd::path::PathBuf::from(source),
            .origin = origin,
        });
        ++next_source_frame_;
        source_frame_active_ = true;
        return Ok(empty {});
    }

    auto end_source_frame() -> Result<empty, String> {
        auto ended = source_recorder_.end_frame();
        if (ended.is_err()) {
            return Err(probe_error_message(rstd::move(ended).unwrap_err_unchecked()));
        }
        source_frame_active_ = false;
        auto batch           = rstd::move(ended).unwrap_unchecked();
        auto ingested        = source_collector_.ingest(batch);
        if (ingested.is_err()) {
            return Err(probe_error_message(rstd::move(ingested).unwrap_err_unchecked()));
        }
        auto recycled = source_recorder_.recycle(rstd::move(batch));
        if (recycled.is_err()) {
            return Err(probe_error_message(rstd::move(recycled).unwrap_err_unchecked()));
        }
        return Ok(empty {});
    }

    auto record_preprocessor_statistics(
        const frontend::preprocessor::PreprocessorStatistics& statistics) noexcept -> void {
        if (! source_frame_active_ || source_frames_.is_empty()) return;
        source_frames_[source_frames_.len() - usize(1)].preprocessor = statistics;
    }

    auto finish() -> Result<ScanProfileReport, String> {
        auto drained = aggregate_recorder_.drain();
        if (drained.is_err()) {
            return Err(probe_error_message(rstd::move(drained).unwrap_err_unchecked()));
        }
        auto batch    = rstd::move(drained).unwrap_unchecked();
        auto ingested = aggregate_collector_.ingest(batch);
        if (ingested.is_err()) {
            return Err(probe_error_message(rstd::move(ingested).unwrap_err_unchecked()));
        }
        rstd::slice_::sort_unstable_by(
            source_frames_.as_mut_slice().as_mut_ref(),
            [](const ScanSourceFrame& left, const ScanSourceFrame& right) {
                return left.id < right.id;
            });
        return Ok(ScanProfileReport(rstd::move(aggregate_collector_).finish(),
                                    rstd::move(source_collector_).finish(),
                                    rstd::move(source_frames_),
                                    execution_));
    }
};

} // namespace lito
