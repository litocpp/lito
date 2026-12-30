module lito.driver:build.compile.plan;

import rstd;
import lito.core;
import lito.cpp;
import :build.event;
import :build.request;
import :build.documentation;
import :build.error;
import :build.compile;
import :build.compile.database;
import lito.toolchain.common;
import lito.system;
import :cache;
import lito.toolchain;
import :build.layout;
import :build.compile.test;
import :build.profiling;

using namespace rstd::prelude;
using namespace lito::system;

namespace lito
{

struct CompileNodePlan {
    Vec<cpp::UnitId>                   prerequisites;
    Vec<cpp::UnitId>                   dependents;
    Vec<cpp::ModuleArtifactDependency> dependencies;
    Option<CompileInvocation>          invocation;
    bool                               completed {};
};

struct CompilePlan {
    Vec<CompileNodePlan> nodes;
    CompilationDatabase  database;
};

struct MaterializedBuildActions {
    CompilePlan                 compile;
    Vec<DocumentationBuildUnit> documentation;
};

struct CompileExecutionResult {
    usize                               compiled {};
    usize                               reused {};
    Vec<Option<CachedArtifactIdentity>> object_identities;
    Vec<CompileTestExecution>           compile_tests;
    CompileExecutionStatistics          statistics;
    BuildTimingReport                   timing;
};

struct CompileActionSubmission {
    bool completed {};
};

struct CompileActionCompletion {
    cpp::UnitId        unit {};
    Option<BuildError> error;
};

struct CompileActionSessionResult {
    usize                      compiled {};
    usize                      reused {};
    Vec<CompileTestExecution>  compile_tests;
    CompileExecutionStatistics statistics;
    BuildTimingReport          timing;
};

class CompileProgressTracker {
    usize   announced_ {};
    usize   total_ {};
    Vec<u8> counted_;

public:
    CompileProgressTracker(): counted_(Vec<u8>::make()) {}

    auto include(cpp::UnitId unit, usize unit_count) -> void {
        while (counted_.len() < unit_count) counted_.push(u8 {});
        if (counted_[unit] != u8 {}) return;
        counted_[unit] = u8(1);
        ++total_;
    }

    auto announce() noexcept -> BuildProgress {
        ++announced_;
        return BuildProgress { announced_, total_ };
    }
};

class CompileActionSession {
    const cpp::PackageSpec*              package_ {};
    Vec<cpp::PreparedUnit>*              units_ {};
    CompilePlan*                         plan_ {};
    Vec<Option<CachedArtifactIdentity>>* object_identities_ {};
    CompileCacheSession*                 cache_ {};
    ClangCompileExecutor                 compile_;
    const Option<BuildEventSink>*        observer_ {};
    CompileExecutor                      executor_;
    CompileProgressTracker*              progress_ {};
    Vec<Option<CacheDecision>>           decisions_;
    Vec<Option<CompileTestExecution>>    compile_tests_;
    CompileActionSessionResult           result_;
    rstd::time::Instant                  wall_started_;
    usize                                in_flight_ {};
    usize                                capacity_ { usize(1) };
    bool                                 finished_ {};

    CompileActionSession(const cpp::PackageSpec&              package,
                         Vec<cpp::PreparedUnit>&              units,
                         CompilePlan&                         plan,
                         Vec<Option<CachedArtifactIdentity>>& object_identities,
                         CompileCacheSession&                 cache,
                         ClangCompileExecutor                 compile,
                         const Option<BuildEventSink>&        observer,
                         CompileExecutor                      executor,
                         Vec<Option<CacheDecision>>           decisions,
                         Vec<Option<CompileTestExecution>>    compile_tests,
                         CompileActionSessionResult           result,
                         rstd::time::Instant                  wall_started,
                         usize                                capacity,
                         CompileProgressTracker&              progress)
        : package_(rstd::addressof(package)),
          units_(rstd::addressof(units)),
          plan_(rstd::addressof(plan)),
          object_identities_(rstd::addressof(object_identities)),
          cache_(rstd::addressof(cache)),
          compile_(compile),
          observer_(rstd::addressof(observer)),
          executor_(rstd::move(executor)),
          progress_(rstd::addressof(progress)),
          decisions_(rstd::move(decisions)),
          compile_tests_(rstd::move(compile_tests)),
          result_(rstd::move(result)),
          wall_started_(wall_started),
          capacity_(capacity) {}

public:
    CompileActionSession(CompileActionSession&&) noexcept                    = default;
    auto operator=(CompileActionSession&&) noexcept -> CompileActionSession& = delete;

    static auto create(const cpp::PackageSpec&              package,
                       Vec<cpp::PreparedUnit>&              units,
                       CompilePlan&                         plan,
                       const Vec<u8>&                       selection,
                       Vec<Option<CachedArtifactIdentity>>& object_identities,
                       CompileCacheSession&                 cache,
                       ClangCompileExecutor                 compile,
                       const Option<BuildEventSink>&        observer,
                       ResolvedCompileExecution             policy,
                       CompileProgressTracker&              progress,
                       BuildStageTimingReport& stage_timing) -> BuildResult<CompileActionSession>;

    auto has_capacity() const noexcept -> bool { return in_flight_ < capacity_; }
    auto has_in_flight() const noexcept -> bool { return in_flight_ != usize {}; }
    auto object_identities() const noexcept -> const Vec<Option<CachedArtifactIdentity>>& {
        return *object_identities_;
    }

    auto submit(cpp::UnitId unit) -> BuildResult<CompileActionSubmission>;

    auto recv() -> BuildResult<CompileActionCompletion>;

    auto finish() -> BuildResult<CompileActionSessionResult>;
};

auto sync_compilation_database(CompilePlan&                  plan,
                               const Vec<cpp::PreparedUnit>& units,
                               const BuildLayout&            layout) -> BuildResult<empty>;

auto select_analysis_units(const cpp::PackageSpec&               package,
                           slice<cpp::PreparedUnit>              units,
                           slice<lito::package::PackageTargetId> selected_targets)
    -> Vec<cpp::UnitId>;

auto materialize_analysis_units(const cpp::PackageSpec&       package,
                                const Vec<cpp::PreparedUnit>& units,
                                const Vec<cpp::ScanResult>&   scans,
                                const CompilePlan&            plan,
                                slice<cpp::UnitId>            selected_units,
                                const CompilerIdentity&       compiler)
    -> BuildResult<Vec<AnalysisBuildUnit>>;

auto materialize_build_actions(const cpp::PackageSpec&               package,
                               const BuildLayout&                    layout,
                               const ClangToolchain&                 toolchain,
                               const cpp::BmiFormatIdentity&         bmi_format,
                               Vec<cpp::PreparedUnit>&               units,
                               const Vec<cpp::ScanResult>&           scans,
                               cpp::ResolvedSemanticBuildGraph       semantics,
                               slice<lito::package::PackageTargetId> selected_targets,
                               BuildResultProjection                 projection,
                               const Option<BuildEventSink>&         observer,
                               bool                                  non_cascading_bmi,
                               const ResolvedCompilerPluginUsage*    safety)
    -> BuildResult<MaterializedBuildActions>;

auto compile_plan_prerequisite_closure(const CompilePlan& plan, const Vec<cpp::UnitId>& roots)
    -> Vec<u8>;

auto compile_plan_invocation(CompilePlan& plan, cpp::UnitId unit) -> CompileInvocation*;

auto execute_compile_plan_selection(const cpp::PackageSpec&             package,
                                    Vec<cpp::PreparedUnit>&             units,
                                    CompilePlan&                        plan,
                                    const Vec<u8>&                      selection,
                                    Vec<Option<CachedArtifactIdentity>> object_identities,
                                    CompileCacheSession&                cache,
                                    ClangCompileExecutor                compile,
                                    const Option<BuildEventSink>&       observer,
                                    ResolvedCompileExecution            policy,
                                    BuildStageTimingReport&             stage_timing)
    -> BuildResult<CompileExecutionResult>;

} // namespace lito
