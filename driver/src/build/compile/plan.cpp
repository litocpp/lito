module lito.driver;

import :build.compile.plan;

import rstd;
import lito.core;
import lito.cpp;
import :build.event;
import :build.request;
import :build.artifact;
import :build.documentation;
import :build.error;
import :build.compile;
import :build.compile.database;
import lito.toolchain.common;
import lito.system;
import :cache;
import :cache.compile_result;
import lito.toolchain;
import :build.layout;
import :build.compile.test;
import :build.profiling;

using namespace rstd::prelude;
using namespace lito::system;
using namespace rstd::literals;

namespace lito
{

enum class CompileNodeStatus
{
    Pending,
    Ready,
    Running,
    Succeeded,
    Failed,
    Blocked,
};

struct CompileNodeRuntime {
    CompileNodeStatus            status { CompileNodeStatus::Pending };
    usize                        remaining {};
    Option<CacheDecision>        decision;
    Option<CompileTestExecution> compile_test;
};

auto next_ready(const Vec<CompileNodeRuntime>& runtime) -> Option<cpp::UnitId> {
    for (auto unit = cpp::UnitId {}; unit < runtime.len(); ++unit) {
        if (runtime[unit].status == CompileNodeStatus::Ready) return Some(unit);
    }
    return None();
}

auto block_node(cpp::UnitId                  unit,
                const Vec<Vec<cpp::UnitId>>& dependents,
                Vec<CompileNodeRuntime>&     runtime,
                usize&                       terminal,
                CompileExecutionStatistics&  statistics) -> void {
    if (runtime[unit].status != CompileNodeStatus::Pending &&
        runtime[unit].status != CompileNodeStatus::Ready) {
        return;
    }
    runtime[unit].status = CompileNodeStatus::Blocked;
    ++terminal;
    ++statistics.blocked;
    for (auto dependent : dependents[unit]) {
        block_node(dependent, dependents, runtime, terminal, statistics);
    }
}

auto fail_node(cpp::UnitId                  unit,
               BuildError                   error,
               const Vec<Vec<cpp::UnitId>>& dependents,
               Vec<CompileNodeRuntime>&     runtime,
               Vec<Option<BuildError>>&     errors,
               usize&                       terminal,
               CompileExecutionStatistics&  statistics) -> void {
    runtime[unit].status = CompileNodeStatus::Failed;
    errors[unit]         = Some(rstd::move(error));
    ++terminal;
    ++statistics.failed;
    for (auto dependent : dependents[unit]) {
        block_node(dependent, dependents, runtime, terminal, statistics);
    }
}

auto succeed_node(cpp::UnitId                  unit,
                  const Vec<Vec<cpp::UnitId>>& dependents,
                  Vec<CompileNodeRuntime>&     runtime,
                  usize&                       terminal) -> BuildResult<empty> {
    runtime[unit].status = CompileNodeStatus::Succeeded;
    ++terminal;
    for (auto dependent : dependents[unit]) {
        if (runtime[dependent].status == CompileNodeStatus::Blocked) continue;
        if (runtime[dependent].remaining == usize {}) {
            return Err(BuildError::Message("compile DAG prerequisite underflow"_Str));
        }
        --runtime[dependent].remaining;
        if (runtime[dependent].remaining == usize {}) {
            runtime[dependent].status = CompileNodeStatus::Ready;
        }
    }
    return Ok(empty {});
}

auto emit_compile_event(const Option<BuildEventSink>& observer,
                        const cpp::PackageSpec&       package,
                        const Vec<cpp::PreparedUnit>& units,
                        cpp::UnitId                   unit,
                        BuildEventKind                kind,
                        Option<BuildProgress>         progress = None(),
                        ref<str>                      detail   = {}) noexcept -> void {
    if (observer.is_none() || observer->notify == nullptr) return;
    auto target_name = String::make();
    auto target      = cpp::project_target(units[unit].unit);
    if (target.is_some()) {
        target_name = lito::package::package_target_id_text(package.targets[*target].id);
    } else {
        auto module = cpp::standard_library_module(units[unit].unit);
        target_name = rstd::format("standard-library::{}", (*module)->logical_name.as_str());
    }
    observer->notify(observer->context,
                     BuildEvent {
                         .kind     = kind,
                         .target   = target_name.as_str(),
                         .path     = units[unit].unit.source.as_path(),
                         .progress = rstd::move(progress),
                         .detail   = detail,
                     });
}

auto sync_compilation_database(CompilePlan&                  plan,
                               const Vec<cpp::PreparedUnit>& units,
                               const BuildLayout&            layout) -> BuildResult<empty> {
    if (plan.nodes.len() != units.len()) {
        return Err(
            BuildError::Message("compilation database inputs have inconsistent lengths"_Str));
    }
    for (auto unit = cpp::UnitId {}; unit < units.len(); ++unit) {
        if (plan.database.contains(unit)) continue;
        const auto& invocation = plan.nodes[unit].invocation;
        if (invocation.is_none()) {
            return Err(BuildError::Message("compilation database invocation was not retained"_Str));
        }
        auto recorded = plan.database.record(unit, units[unit].unit.source.as_path(), *invocation);
        if (recorded.is_err()) return Err(rstd::move(recorded).unwrap_err());
    }
    return plan.database.sync(layout.compilation_database().as_path(), units.len());
}

struct CompilePlanRetainedBytes {
    usize total {};
    usize invocations {};
    usize dependencies {};
};

auto compile_plan_retained_bytes(const CompilePlan& plan) noexcept -> CompilePlanRetainedBytes {
    auto result = CompilePlanRetainedBytes {
        .total = plan.nodes.capacity() * usize(sizeof(CompileNodePlan)),
    };
    for (const auto& node : plan.nodes) {
        result.total += node.prerequisites.capacity() * usize(sizeof(cpp::UnitId)) +
                        node.dependents.capacity() * usize(sizeof(cpp::UnitId));
        for (const auto& dependency : node.dependencies) {
            result.dependencies += dependency.retained_bytes();
        }
        result.dependencies +=
            node.dependencies.capacity() * usize(sizeof(cpp::ModuleArtifactDependency));
        if (node.invocation.is_some()) {
            result.invocations += node.invocation->retained_bytes();
        }
    }
    result.total += result.invocations + result.dependencies;
    return result;
}

auto documentation_unit_kind(const cpp::ScanResult& scan) -> DocumentationUnitKind {
    if (! scan.language.is_Cpp()) return DocumentationUnitKind::TranslationUnit;
    const auto& facts = scan.language.as_Cpp().facts;
    if (facts.provided.is_some()) {
        if (facts.provided->logical_name.as_str().contains(":"_str)) {
            return DocumentationUnitKind::ModulePartition;
        }
        return facts.provided->is_interface ? DocumentationUnitKind::ModuleInterface
                                            : DocumentationUnitKind::ModulePartition;
    }
    if (facts.implementation_module.is_some()) {
        return DocumentationUnitKind::ModuleImplementation;
    }
    return DocumentationUnitKind::TranslationUnit;
}

auto select_analysis_units(const cpp::PackageSpec&               package,
                           slice<cpp::PreparedUnit>              units,
                           slice<lito::package::PackageTargetId> selected_targets)
    -> Vec<cpp::UnitId> {
    auto selected = Vec<cpp::UnitId>::make();
    for (auto unit = cpp::UnitId {}; unit < units.len(); ++unit) {
        auto target = cpp::project_target(units[unit].unit);
        if (target.is_none()) continue;
        for (const auto& candidate : selected_targets) {
            if (candidate != package.targets[*target].id) continue;
            selected.emplace_back(unit);
            break;
        }
    }
    return selected;
}

auto materialize_analysis_units(const cpp::PackageSpec&       package,
                                const Vec<cpp::PreparedUnit>& units,
                                const Vec<cpp::ScanResult>&   scans,
                                const CompilePlan&            plan,
                                slice<cpp::UnitId>            selected_units,
                                const CompilerIdentity&       compiler)
    -> BuildResult<Vec<AnalysisBuildUnit>> {
    if (units.len() != scans.len() || units.len() != plan.nodes.len()) {
        return Err(BuildError::Message("analysis view inputs have inconsistent lengths"_Str));
    }
    auto result = Vec<AnalysisBuildUnit>::with_capacity(selected_units.len());
    for (auto unit : selected_units) {
        auto target = cpp::project_target(units[unit].unit);
        if (plan.nodes[unit].invocation.is_none()) {
            return Err(
                BuildError::Message("analysis view received an unmaterialized invocation"_Str));
        }
        auto logical_module = Option<String> {};
        auto is_interface   = false;
        if (scans[unit].language.is_Cpp()) {
            const auto& facts = scans[unit].language.as_Cpp().facts;
            if (facts.provided.is_some()) {
                logical_module = Some(facts.provided->logical_name.clone());
                is_interface   = facts.provided->is_interface;
            } else if (facts.implementation_module.is_some()) {
                logical_module = Some(facts.implementation_module->clone());
            }
        }
        auto dependencies =
            Vec<DocumentationBmiDependency>::with_capacity(plan.nodes[unit].dependencies.len());
        for (const auto& dependency : plan.nodes[unit].dependencies) {
            dependencies.push(DocumentationBmiDependency {
                .logical_name      = dependency.logical_name.clone(),
                .artifact_identity = dependency.artifact_key.value.clone(),
                .path              = dependency.path.clone(),
            });
        }
        result.push(AnalysisBuildUnit {
            .target           = package.targets[*target].id.clone(),
            .package_root     = package.targets[*target].root.clone(),
            .source           = units[unit].unit.source.clone(),
            .relative_source  = units[unit].unit.relative_source.clone(),
            .kind             = documentation_unit_kind(scans[unit]),
            .is_interface     = is_interface,
            .logical_module   = rstd::move(logical_module),
            .root_module      = package.targets[*target].module_affiliation.clone(),
            .source_identity  = units[unit].source_content_identity.clone(),
            .invocation       = plan.nodes[unit].invocation->clone(),
            .compiler         = compiler.clone(),
            .bmi_dependencies = rstd::move(dependencies),
        });
    }
    return Ok(rstd::move(result));
}

auto materialize_compile_plan(const cpp::PackageSpec&            package,
                              const BuildLayout&                 layout,
                              const ClangToolchain&              toolchain,
                              const cpp::BmiFormatIdentity&      bmi_format,
                              Vec<cpp::PreparedUnit>&            units,
                              const Vec<cpp::ScanResult>&        scans,
                              cpp::ResolvedSemanticBuildGraph    semantics,
                              bool                               non_cascading_bmi,
                              const ResolvedCompilerPluginUsage* safety)
    -> BuildResult<CompilePlan> {
    if (scans.len() != units.len() || semantics.direct_inputs.len() != units.len() ||
        semantics.resolved_inputs.len() != units.len() ||
        semantics.public_inputs.len() != units.len() ||
        semantics.compile_order.len() != units.len() ||
        semantics.c_units.len() + semantics.cpp_units.len() != units.len()) {
        return Err(BuildError::Message("compile plan inputs have inconsistent lengths"_Str));
    }

    auto invocations  = Vec<Option<CompileInvocation>>::with_capacity(units.len());
    auto dependencies = Vec<Option<Vec<cpp::ModuleArtifactDependency>>>::with_capacity(units.len());
    auto dependents   = Vec<Vec<cpp::UnitId>>::with_capacity(units.len());
    for (auto unit = cpp::UnitId {}; unit < units.len(); ++unit) {
        invocations.emplace_back();
        dependencies.emplace_back();
        dependents.emplace_back();
    }
    for (auto consumer = cpp::UnitId {}; consumer < units.len(); ++consumer) {
        for (auto provider : semantics.direct_inputs[consumer]) {
            if (provider >= units.len()) {
                return Err(BuildError::Message("compile DAG contains an invalid provider"_Str));
            }
            dependents[provider].emplace_back(consumer);
        }
    }

    auto bmi_planner = cpp::BmiPlanner(bmi_format);
    for (auto unit : semantics.compile_order) {
        if (unit >= units.len()) {
            return Err(BuildError::Message("compile order contains an invalid unit"_Str));
        }
        const auto* safety_usage =
            units[unit].unit.context->allows_build_plugin() ? safety : nullptr;
        auto module = bmi_planner.plan(
            package,
            units.as_slice(),
            scans[unit],
            semantics.direct_inputs[unit].as_slice(),
            semantics.resolved_inputs[unit].as_slice(),
            safety_usage != nullptr ? Some(safety_usage->identity.as_str()) : Option<ref<str>> {});
        if (module.is_err()) return Err(rstd::into<BuildError>(rstd::move(module).unwrap_err()));
        if (module->output.is_some()) {
            auto artifact = rstd::move(module->output).unwrap();
            auto key =
                non_cascading_bmi ? cpp::bmi_provider_key(artifact) : artifact.key.value.clone();
            artifact.path =
                layout.bmi(bmi_planner.format_key(), key.as_str(), artifact.logical_name.as_str());
            if (! cpp::assign_unit_bmi(units[unit].unit, rstd::move(artifact)))
                return Err(BuildError::Message("C source unexpectedly provided a BMI"_Str));
        }
        auto invocation = toolchain.prepare_compile(
            units[unit], scans[unit], module->module_files, module->disposition);
        if (invocation.is_err()) {
            return Err(rstd::into<BuildError>(rstd::move(invocation).unwrap_err()));
        }
        if (safety_usage != nullptr) {
            auto attached = toolchain.attach_compile_plugin(*invocation, *safety_usage);
            if (attached.is_err()) {
                return Err(rstd::into<BuildError>(rstd::move(attached).unwrap_err()));
            }
        }
        dependencies[unit] = Some(rstd::move(module->direct_imports));
        invocations[unit]  = Some(rstd::move(invocation).unwrap());
    }

    for (auto unit = cpp::UnitId {}; unit < units.len(); ++unit) {
        if (units[unit].unit.compile_test == nullptr) continue;
        if (! dependents[unit].is_empty()) {
            return Err(BuildError::Message(
                rstd::format("compile-test source '{}' cannot provide an imported artifact",
                             units[unit].unit.source.as_path())));
        }
    }

    auto nodes = Vec<CompileNodePlan>::with_capacity(units.len());
    for (auto unit = cpp::UnitId {}; unit < units.len(); ++unit) {
        if (invocations[unit].is_none() || dependencies[unit].is_none()) {
            return Err(BuildError::Message("compile plan left a unit unmaterialized"_Str));
        }
        auto invocation = rstd::move(invocations[unit]).unwrap_unchecked();
        nodes.push(CompileNodePlan {
            .prerequisites = rstd::move(semantics.direct_inputs[unit]),
            .dependents    = rstd::move(dependents[unit]),
            .dependencies  = rstd::move(dependencies[unit]).unwrap_unchecked(),
            .invocation    = Some(rstd::move(invocation)),
        });
    }
    return Ok(CompilePlan { .nodes = rstd::move(nodes) });
}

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
    -> BuildResult<MaterializedBuildActions> {
    auto started = rstd::time::Instant::now();
    auto compile = materialize_compile_plan(package,
                                            layout,
                                            toolchain,
                                            bmi_format,
                                            units,
                                            scans,
                                            rstd::move(semantics),
                                            non_cascading_bmi,
                                            safety);
    if (compile.is_err()) return Err(rstd::move(compile).unwrap_err());

    auto documentation = Vec<DocumentationBuildUnit>::make();
    if (projection.documentation) {
        auto selected     = select_analysis_units(package, units.as_slice(), selected_targets);
        auto materialized = materialize_analysis_units(
            package, units, scans, *compile, selected.as_slice(), toolchain.compiler_identity());
        if (materialized.is_err()) return Err(rstd::move(materialized).unwrap_err());
        documentation = rstd::move(materialized).unwrap();
    }
    if (observer.is_some()) {
        auto dependencies = usize {};
        for (const auto& node : compile->nodes) dependencies += node.prerequisites.len();
        emit_build_preparation(
            observer,
            package.name.as_str(),
            layout.output(),
            started.elapsed(),
            BuildPreparationSummary::CompilePlan(compile->nodes.len(), dependencies));
    }
    return Ok(MaterializedBuildActions {
        .compile       = rstd::move(compile).unwrap(),
        .documentation = rstd::move(documentation),
    });
}

auto compile_plan_prerequisite_closure(const CompilePlan& plan, const Vec<cpp::UnitId>& roots)
    -> Vec<u8> {
    auto selected = Vec<u8>::with_capacity(plan.nodes.len());
    for (auto unit = cpp::UnitId {}; unit < plan.nodes.len(); ++unit) selected.push(u8 {});
    auto pending = roots.clone();
    while (! pending.is_empty()) {
        const auto unit = rstd::move(pending.pop()).unwrap_unchecked();
        if (unit >= plan.nodes.len() || selected[unit] != u8 {}) continue;
        selected[unit] = u8(1);
        for (auto prerequisite : plan.nodes[unit].prerequisites) pending.emplace_back(prerequisite);
    }
    return selected;
}

auto compile_plan_invocation(CompilePlan& plan, cpp::UnitId unit) -> CompileInvocation* {
    if (unit >= plan.nodes.len() || plan.nodes[unit].invocation.is_none()) return nullptr;
    return rstd::addressof(*plan.nodes[unit].invocation);
}

auto CompileActionSession::create(const cpp::PackageSpec&              package,
                                  Vec<cpp::PreparedUnit>&              units,
                                  CompilePlan&                         plan,
                                  const Vec<u8>&                       selection,
                                  Vec<Option<CachedArtifactIdentity>>& object_identities,
                                  CompileCacheSession&                 cache,
                                  ClangCompileExecutor                 compile,
                                  const Option<BuildEventSink>&        observer,
                                  ResolvedCompileExecution             policy,
                                  CompileProgressTracker&              progress,
                                  BuildStageTimingReport&              stage_timing)
    -> BuildResult<CompileActionSession> {
    if (selection.len() != plan.nodes.len() || object_identities.len() != plan.nodes.len()) {
        return Err(
            BuildError::Message("compile action session inputs have inconsistent lengths"_Str));
    }
    auto selected_nodes = usize {};
    for (auto unit = cpp::UnitId {}; unit < plan.nodes.len(); ++unit)
        if (selection[unit] != u8 {}) ++selected_nodes;
    auto jobs = policy.jobs < selected_nodes ? policy.jobs : selected_nodes;
    if (jobs == usize {}) jobs = usize(1);
    auto capacity = policy.max_in_flight < selected_nodes ? policy.max_in_flight : selected_nodes;
    if (capacity == usize {}) capacity = usize(1);
    auto result = CompileActionSessionResult {
        .compile_tests = Vec<CompileTestExecution>::make(),
    };
    auto retained                           = compile_plan_retained_bytes(plan);
    result.statistics.jobs                  = jobs;
    result.statistics.max_in_flight         = capacity;
    result.statistics.plan_nodes            = plan.nodes.len();
    result.statistics.plan_retained_bytes   = retained.total;
    result.statistics.plan_invocation_bytes = retained.invocations;
    result.statistics.plan_dependency_bytes = retained.dependencies;
    auto tests  = Vec<Option<CompileTestExecution>>::with_capacity(plan.nodes.len());
    auto checks = Vec<usize>::make();
    for (auto unit = cpp::UnitId {}; unit < plan.nodes.len(); ++unit) {
        tests.emplace_back();
        if (selection[unit] == u8 {}) continue;
        if (plan.nodes[unit].completed) continue;
        if (plan.nodes[unit].invocation.is_none()) {
            return Err(BuildError::Message(
                "compile action session contains an invocation that was already consumed"_Str));
        }
        checks.emplace_back(unit);
    }
    auto check_scope = stage_timing.scope(BuildStage::CompileCacheCheck);
    auto checked     = check_compile_cache_tasks<CacheDecision>(
        checks.as_slice(),
        plan.nodes.len(),
        policy.jobs,
        policy.max_in_flight,
        [&](usize unit) -> BuildResult<CacheDecision> {
            auto target = cpp::project_target(units[unit].unit);
            auto target_identity =
                target.is_some()
                    ? lito::package::package_target_id_text(package.targets[*target].id)
                    : rstd::format(
                          "standard-library::{}",
                          units[unit].unit.owner.as_StandardLibrary().module.logical_name.as_str());
            auto package_name = target.is_some() ? package.targets[*target].id.package.as_str()
                                                 : "standard-library"_str;
            auto decision     = cache.evaluate(target_identity.as_str(),
                                               package_name,
                                               units[unit],
                                               units[unit].source_content_identity.as_str(),
                                               *plan.nodes[unit].invocation,
                                               plan.nodes[unit].dependencies);
            if (decision.is_err()) {
                return Err(rstd::into<BuildError>(rstd::move(decision).unwrap_err()));
            }
            return Ok(rstd::move(decision).unwrap());
        },
        [&](usize                completed,
            bool                 finished,
            bool                 failed,
            rstd::time::Duration elapsed,
            Option<usize>        checked_unit) {
            if (observer.is_none() || observer->notify == nullptr) return;
            auto name = package.name.clone();
            auto path = cache.output_root();
            if (checked_unit.is_some()) {
                auto target = cpp::project_target(units[*checked_unit].unit);
                name = target.is_some()
                           ? lito::package::package_target_id_text(package.targets[*target].id)
                           : "standard-library"_Str;
                path = units[*checked_unit].unit.source.as_path();
            }
            observer->notify(observer->context,
                             BuildEvent {
                                 .kind      = BuildEventKind::CacheCheck,
                                 .target    = name.as_str(),
                                 .path      = path,
                                 .elapsed   = elapsed,
                                 .completed = finished,
                                 .progress  = Some(BuildProgress { completed, checks.len() }),
                                 .failed    = failed,
                             });
        });
    if (checked.is_err()) return Err(rstd::move(checked).unwrap_err());
    check_scope.finish();
    result.statistics.cache_check       = checked->statistics;
    result.statistics.cache_evaluations = checked->statistics.evaluations;
    auto decisions                      = rstd::move(checked->decisions);
    for (auto unit : checks) {
        const auto& decision = *decisions[unit];
        result.statistics.cache_retained_bytes_peak += decision.retained_bytes();
        const auto* test = units[unit].unit.compile_test;
        if (! decision.current() ||
            (test != nullptr && test->outcome != lito::manifest::CompileTestOutcome::Success)) {
            progress.include(unit, plan.nodes.len());
        }
    }
    auto created = CompileExecutor::create(jobs, capacity);
    if (created.is_err()) return Err(rstd::move(created).unwrap_err());
    return Ok(CompileActionSession(package,
                                   units,
                                   plan,
                                   object_identities,
                                   cache,
                                   compile,
                                   observer,
                                   rstd::move(created).unwrap(),
                                   rstd::move(decisions),
                                   rstd::move(tests),
                                   rstd::move(result),
                                   rstd::time::Instant::now(),
                                   capacity,
                                   progress));
}

auto CompileActionSession::submit(cpp::UnitId unit) -> BuildResult<CompileActionSubmission> {
    if (unit < plan_->nodes.len() && plan_->nodes[unit].completed)
        return Ok(CompileActionSubmission { .completed = true });
    if (! has_capacity() || unit >= plan_->nodes.len() || decisions_[unit].is_none() ||
        plan_->nodes[unit].invocation.is_none()) {
        return Err(BuildError::Message("compile action is not available for submission"_Str));
    }
    auto recorded = plan_->database.record(
        unit, (*units_)[unit].unit.source.as_path(), *plan_->nodes[unit].invocation);
    if (recorded.is_err()) return Err(rstd::move(recorded).unwrap_err());
    auto        started        = rstd::time::Instant::now();
    auto        cache_decision = rstd::move(decisions_[unit]).unwrap_unchecked();
    auto        target         = cpp::project_target((*units_)[unit].unit);
    const auto* test           = (*units_)[unit].unit.compile_test;
    const bool  was_current    = cache_decision.current();
    auto        current = cache_->resolve_inputs(cache_decision, plan_->nodes[unit].dependencies);
    if (current.is_err()) return Err(rstd::into<BuildError>(rstd::move(current).unwrap_err()));
    if (*current && test == nullptr) {
        auto identity = cache_decision.object_identity();
        if (identity.is_some()) (*object_identities_)[unit] = Some((**identity).clone());
        ++result_.reused;
        ++result_.statistics.reused;
        plan_->nodes[unit].completed = true;
        emit_compile_event(*observer_, *package_, *units_, unit, BuildEventKind::Reuse);
        result_.statistics.coordinator_work =
            result_.statistics.coordinator_work.saturating_add(started.elapsed());
        return Ok(CompileActionSubmission { .completed = true });
    }
    if (*current && test != nullptr &&
        test->outcome == lito::manifest::CompileTestOutcome::Success) {
        auto execution = evaluate_compile_test(package_->targets[*target].id.package.as_str(),
                                               *test,
                                               (*units_)[unit].unit.source.as_path(),
                                               CompileCommandResult {});
        auto recorded  = cache_->record_compile_test(
            cache_decision, (*units_)[unit].unit.compile_test_record->as_path(), execution);
        if (recorded.is_err()) {
            return Err(rstd::into<BuildError>(rstd::move(recorded).unwrap_err()));
        }
        compile_tests_[unit] = Some(rstd::move(execution));
        ++result_.reused;
        ++result_.statistics.reused;
        plan_->nodes[unit].completed = true;
        emit_compile_event(*observer_, *package_, *units_, unit, BuildEventKind::Reuse);
        result_.statistics.coordinator_work =
            result_.statistics.coordinator_work.saturating_add(started.elapsed());
        return Ok(CompileActionSubmission { .completed = true });
    }
    if (was_current && ! *current) {
        --result_.statistics.cache_check.hits;
        ++result_.statistics.cache_check.misses;
        progress_->include(unit, plan_->nodes.len());
    }
    auto begun =
        test == nullptr
            ? cache_->begin_compile(cache_decision)
            : cache_->begin_compile_test(
                  cache_decision, (*units_)[unit].unit.compile_test_record->as_path(), *test);
    if (begun.is_err()) {
        return Err(rstd::into<BuildError>(rstd::move(begun).unwrap_err()));
    }
    auto invocation  = plan_->nodes[unit].invocation.take().unwrap_unchecked();
    auto shared      = cache_->shared_request(cache_decision, invocation, (*units_)[unit].unit);
    decisions_[unit] = Some(rstd::move(cache_decision));
    auto submitted   = executor_.submit_with_cache(
        unit,
        [compile    = compile_,
         cache      = cache_,
         invocation = rstd::move(invocation),
         shared     = rstd::move(shared)](SharedCompileCacheExecution& execution) mutable {
            return cache->execute(compile, rstd::move(invocation), shared, execution);
        });
    if (submitted.is_err()) return Err(rstd::move(submitted).unwrap_err());
    auto progress = progress_->announce();
    emit_compile_event(
        *observer_, *package_, *units_, unit, BuildEventKind::Compile, Some(progress));
    ++in_flight_;
    result_.statistics.coordinator_work =
        result_.statistics.coordinator_work.saturating_add(started.elapsed());
    return Ok(CompileActionSubmission {});
}

auto CompileActionSession::recv() -> BuildResult<CompileActionCompletion> {
    if (! has_in_flight()) {
        return Err(BuildError::Message("compile action session has no task in flight"_Str));
    }
    auto task = executor_.recv();
    if (task.is_err()) return Err(rstd::move(task).unwrap_err());
    --in_flight_;
    auto completed = rstd::move(task).unwrap();
    auto unit      = completed.node;
    if (unit >= plan_->nodes.len() || decisions_[unit].is_none()) {
        return Err(
            BuildError::Message("compile task completion does not match a submitted action"_Str));
    }
    auto        started = rstd::time::Instant::now();
    const auto& shared  = completed.cache;
    result_.statistics.shared_cache.record(shared.lookup,
                                           shared.publication,
                                           shared.restored_bytes,
                                           shared.restore_time,
                                           shared.lock_wait);
    if (shared.diagnostic.is_some()) {
        emit_compile_event(*observer_,
                           *package_,
                           *units_,
                           unit,
                           BuildEventKind::SharedCache,
                           None(),
                           shared.diagnostic->as_str());
    }
    if (completed.outcome.is_err()) {
        return Ok(CompileActionCompletion {
            .unit  = unit,
            .error = Some(rstd::into<BuildError>(rstd::move(completed.outcome).unwrap_err())),
        });
    }
    auto       output     = rstd::move(completed.outcome).unwrap();
    auto       decision   = rstd::move(decisions_[unit]).unwrap_unchecked();
    const bool shared_hit = shared.lookup == SharedCacheLookup::Hit;
    if (! shared_hit) result_.timing.record(BuildOperation::Compile, output.elapsed);
    auto        target = cpp::project_target((*units_)[unit].unit);
    const auto* test   = (*units_)[unit].unit.compile_test;
    if (test != nullptr) {
        auto execution = evaluate_compile_test(package_->targets[*target].id.package.as_str(),
                                               *test,
                                               (*units_)[unit].unit.source.as_path(),
                                               rstd::move(output));
        if (execution.exit_code == i32 {}) {
            auto committed = cache_->commit_success((*units_)[unit], decision);
            if (committed.is_err()) {
                return Ok(CompileActionCompletion {
                    .unit  = unit,
                    .error = Some(rstd::into<BuildError>(rstd::move(committed).unwrap_err())),
                });
            }
        }
        auto recorded = cache_->record_compile_test(
            decision, (*units_)[unit].unit.compile_test_record->as_path(), execution);
        if (recorded.is_err()) {
            return Ok(CompileActionCompletion {
                .unit  = unit,
                .error = Some(rstd::into<BuildError>(rstd::move(recorded).unwrap_err())),
            });
        }
        compile_tests_[unit] = Some(rstd::move(execution));
        ++result_.compiled;
    } else {
        if (output.exit_code != i32 {}) {
            return Ok(CompileActionCompletion {
                .unit  = unit,
                .error = Some(BuildError::Toolchain(ToolchainError::Execution(
                    rstd::format("compile '{}'", (*units_)[unit].unit.source.as_path()),
                    output.exit_code,
                    String::make(),
                    rstd::move(output.standard_error)))),
            });
        }
        const auto* verified =
            shared.outputs.is_some() ? rstd::addressof(*shared.outputs) : nullptr;
        auto committed = cache_->commit_success((*units_)[unit], decision, verified);
        if (committed.is_err()) {
            return Ok(CompileActionCompletion {
                .unit  = unit,
                .error = Some(rstd::into<BuildError>(rstd::move(committed).unwrap_err())),
            });
        }
        (*object_identities_)[unit] = rstd::move(committed).unwrap();
        if (shared_hit) {
            ++result_.reused;
            ++result_.statistics.reused;
            emit_compile_event(*observer_, *package_, *units_, unit, BuildEventKind::Reuse);
        } else {
            ++result_.compiled;
        }
    }
    result_.statistics.coordinator_work =
        result_.statistics.coordinator_work.saturating_add(started.elapsed());
    plan_->nodes[unit].completed = true;
    return Ok(CompileActionCompletion { .unit = unit });
}

auto CompileActionSession::finish() -> BuildResult<CompileActionSessionResult> {
    if (has_in_flight()) {
        return Err(BuildError::Message("compile action session still has tasks in flight"_Str));
    }
    auto executor_statistics = executor_.statistics();
    executor_.finish();
    finished_                          = true;
    result_.statistics.tasks           = executor_statistics.tasks;
    result_.statistics.max_active      = executor_statistics.max_active;
    result_.statistics.ready_wait      = executor_statistics.ready_wait;
    result_.statistics.completion_wait = executor_statistics.completion_wait;
    result_.statistics.task_work       = executor_statistics.task_work;
    result_.statistics.wall            = wall_started_.elapsed();
    for (auto unit = cpp::UnitId {}; unit < compile_tests_.len(); ++unit) {
        if (compile_tests_[unit].is_some()) {
            result_.compile_tests.push(rstd::move(compile_tests_[unit]).unwrap_unchecked());
        }
    }
    return Ok(rstd::move(result_));
}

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
    -> BuildResult<CompileExecutionResult> {
    if (selection.len() != plan.nodes.len() || object_identities.len() != plan.nodes.len()) {
        return Err(BuildError::Message("compile selection inputs have inconsistent lengths"_Str));
    }
    auto result = CompileExecutionResult {
        .object_identities = rstd::move(object_identities),
        .compile_tests     = Vec<CompileTestExecution>::make(),
    };
    auto selected_nodes = usize {};
    for (auto unit = cpp::UnitId {}; unit < plan.nodes.len(); ++unit)
        if (selection[unit] != u8 {}) ++selected_nodes;
    if (selected_nodes == usize {}) {
        auto retained                           = compile_plan_retained_bytes(plan);
        result.statistics.jobs                  = policy.jobs;
        result.statistics.max_in_flight         = policy.max_in_flight;
        result.statistics.plan_retained_bytes   = retained.total;
        result.statistics.plan_invocation_bytes = retained.invocations;
        result.statistics.plan_dependency_bytes = retained.dependencies;
        return Ok(rstd::move(result));
    }

    auto progress       = CompileProgressTracker {};
    auto session_result = CompileActionSession::create(package,
                                                       units,
                                                       plan,
                                                       selection,
                                                       result.object_identities,
                                                       cache,
                                                       compile,
                                                       observer,
                                                       policy,
                                                       progress,
                                                       stage_timing);
    if (session_result.is_err()) return Err(rstd::move(session_result).unwrap_err());
    auto session       = rstd::move(session_result).unwrap();
    auto execute_scope = stage_timing.scope(BuildStage::CompileExecute);

    auto runtime    = Vec<CompileNodeRuntime>::with_capacity(plan.nodes.len());
    auto errors     = Vec<Option<BuildError>>::with_capacity(plan.nodes.len());
    auto dependents = Vec<Vec<cpp::UnitId>>::with_capacity(plan.nodes.len());
    for (auto unit = cpp::UnitId {}; unit < plan.nodes.len(); ++unit) {
        const auto& node = plan.nodes[unit];
        if (selection[unit] == u8 {}) {
            runtime.push(CompileNodeRuntime { .status = CompileNodeStatus::Succeeded });
            errors.emplace_back();
            dependents.emplace_back();
            continue;
        }
        auto remaining = usize {};
        for (auto prerequisite : node.prerequisites)
            if (selection[prerequisite] != u8 {}) ++remaining;
        runtime.push(CompileNodeRuntime {
            .status = remaining == usize {} ? CompileNodeStatus::Ready : CompileNodeStatus::Pending,
            .remaining = remaining,
        });
        errors.emplace_back();
        auto selected_dependents = Vec<cpp::UnitId>::make();
        for (auto dependent : node.dependents)
            if (selection[dependent] != u8 {}) selected_dependents.emplace_back(dependent);
        dependents.push(rstd::move(selected_dependents));
    }

    auto terminal           = usize {};
    auto runtime_statistics = CompileExecutionStatistics {};
    while (terminal < selected_nodes) {
        while (session.has_capacity()) {
            auto selected = next_ready(runtime);
            if (selected.is_none()) break;
            auto unit            = *selected;
            runtime[unit].status = CompileNodeStatus::Running;
            auto submitted       = session.submit(unit);
            if (submitted.is_err()) {
                fail_node(unit,
                          rstd::move(submitted).unwrap_err(),
                          dependents,
                          runtime,
                          errors,
                          terminal,
                          runtime_statistics);
                continue;
            }
            if (! submitted->completed) continue;
            auto succeeded = succeed_node(unit, dependents, runtime, terminal);
            if (succeeded.is_err()) return Err(rstd::move(succeeded).unwrap_err());
        }

        if (session.has_in_flight()) {
            auto completed = session.recv();
            if (completed.is_err()) return Err(rstd::move(completed).unwrap_err());
            if (completed->unit >= runtime.len() ||
                runtime[completed->unit].status != CompileNodeStatus::Running) {
                return Err(BuildError::Message(
                    "compile action completion does not match a running node"_Str));
            }
            if (completed->error.is_some()) {
                fail_node(completed->unit,
                          rstd::move(completed->error).unwrap(),
                          dependents,
                          runtime,
                          errors,
                          terminal,
                          runtime_statistics);
                continue;
            }
            auto succeeded = succeed_node(completed->unit, dependents, runtime, terminal);
            if (succeeded.is_err()) return Err(rstd::move(succeeded).unwrap_err());
            continue;
        }
        if (terminal != selected_nodes) {
            return Err(
                BuildError::Message("compile DAG has pending nodes without a ready frontier"_Str));
        }
    }

    auto finished = session.finish();
    if (finished.is_err()) return Err(rstd::move(finished).unwrap_err());
    result.compiled      = finished->compiled;
    result.reused        = finished->reused;
    result.compile_tests = rstd::move(finished->compile_tests);
    result.statistics    = finished->statistics;
    result.statistics.failed += runtime_statistics.failed;
    result.statistics.blocked += runtime_statistics.blocked;
    result.timing = rstd::move(finished->timing);
    for (auto unit = cpp::UnitId {}; unit < errors.len(); ++unit) {
        if (errors[unit].is_some()) return Err(rstd::move(errors[unit]).unwrap_unchecked());
    }
    return Ok(rstd::move(result));
}
} // namespace lito
