module;
#include <rstd/macro.hpp>

module lito.driver:build.script.declaration;

import rstd;
import lito.core;
import lito.cpp;
import lito.system;
import :build.configure;
import :build.generated;
import :build.generated.declaration;
import :build.generated.execution;
import :build.layout;

using namespace rstd::prelude;
using namespace rstd::literals;
using namespace lito::system;

namespace lito
{

struct BuildScriptInvocation {
    String         owner;
    usize          owner_index {};
    PathBuf        script;
    PathBuf        root;
    Option<String> package;
    Vec<String>    packages;
};

void merge_build_script_report(BuildScriptReport& total, BuildScriptReport report);

struct DeclaredBuildScriptInvocation {
    ToolActionSession    actions;
    ConfigureSession     configure;
    String               owner;
    PathBuf              script;
    rstd::time::Duration elapsed;
};

class BuildScriptDeclaration {
public:
    static auto make(const Option<BuildEventSink>& observer, const BuildLayout& layout)
        -> BuildScriptDeclaration {
        return BuildScriptDeclaration(observer, layout);
    }

    auto output_registry() noexcept -> BuildOutputRegistry& { return *outputs_; }

    void push(DeclaredBuildScriptInvocation invocation) {
        invocations_.push(rstd::move(invocation));
    }

    auto prerequisite_targets() const -> Vec<lito::package::PackageTargetId> {
        auto result = Vec<lito::package::PackageTargetId>::make();
        for (const auto& invocation : invocations_) {
            auto targets = invocation.actions.prerequisite_targets();
            for (auto& target : targets) {
                auto repeated = false;
                for (const auto& existing : result) {
                    if (existing == target) repeated = true;
                }
                if (! repeated) result.push(rstd::move(target));
            }
        }
        return result;
    }

    auto schedule(const cpp::PackageMetadata&          metadata,
                  const cpp::ResolvedNativeTargetPlan& plan,
                  const cpp::SourceTargetSelection&    prerequisites)
        -> BuildScriptResult<Vec<cpp::SourceTargetSelection>> {
        for (auto& invocation : invocations_)
            rstd_try(invocation.actions.validate_action_schedule());
        auto batches = Vec<cpp::SourceTargetSelection>::make();
        if (prerequisites.target_order.is_empty()) return Ok(rstd::move(batches));

        auto ready = Vec<u8>::with_capacity(metadata.targets.len());
        for (auto target = cpp::TargetId {}; target < metadata.targets.len(); ++target)
            ready.emplace_back(u8 {});

        const auto depends_on_pending = [&](cpp::TargetId id, const Vec<u8>& blocked) {
            for (auto dependency : plan.visible_targets[id])
                if (blocked[dependency] != u8 {}) return true;
            for (const auto& input : plan.link_inputs[id])
                if (input.is_Target() && blocked[input.as_Target().target] != u8 {}) return true;
            const auto& consumer = metadata.targets[id];
            for (auto candidate : prerequisites.target_order) {
                if (blocked[candidate] == u8 {}) continue;
                const auto& provider = metadata.targets[candidate];
                if (provider.artifact_kind == cpp::ArtifactKind::CompilerPlugin)
                    for (const auto& binding : consumer.plugin_dependencies)
                        if (binding.package == provider.id.package.as_str()) return true;
                if (provider.artifact_kind == cpp::ArtifactKind::ProcMacroProvider)
                    for (const auto& binding : consumer.proc_macro_dependencies)
                        if (binding.package == provider.id.package.as_str()) return true;
            }
            return false;
        };

        auto remaining = prerequisites.target_order.len();
        while (remaining != usize {}) {
            auto blocked = Vec<u8>::with_capacity(ready.len());
            for (usize id {}; id < ready.len(); ++id) blocked.emplace_back(u8 {});
            for (const auto& invocation : invocations_)
                invocation.actions.mark_pending_inputs(blocked);
            auto pending = Option<cpp::TargetId> {};
            for (auto target : prerequisites.target_order)
                if (blocked[target] != u8 {}) {
                    pending = Some(target);
                    break;
                }
            auto changed = pending.is_some();
            while (changed) {
                changed = false;
                for (auto target : prerequisites.target_order) {
                    if (ready[target] != u8 {} || blocked[target] != u8 {} ||
                        ! depends_on_pending(target, blocked))
                        continue;
                    blocked[target] = u8(1);
                    changed         = true;
                }
            }
            auto batch = cpp::SourceTargetSelection { .profile = prerequisites.profile };
            for (auto target : prerequisites.target_order) {
                if (ready[target] != u8 {} || blocked[target] != u8 {}) continue;
                batch.target_order.emplace_back(target);
                ready[target] = u8(1);
                --remaining;
            }
            if (batch.target_order.is_empty()) {
                return Err(BuildScriptError::Message(rstd::format(
                    "plugin output generation cycle: target '{}' requires a generated input "
                    "from a host tool or plugin output that depends on this target",
                    lito::package::package_target_id_text(metadata.targets[*pending].id))));
            }
            batches.push(rstd::move(batch));
            for (auto& invocation : invocations_) {
                if (! invocation.actions.schedule_ready(ready, batches.len()) &&
                    remaining == usize {})
                    return Err(BuildScriptError::Message(
                        "generated action has an unavailable compilation prerequisite"_Str));
            }
        }
        return Ok(rstd::move(batches));
    }

    auto validate_plugin_outputs(slice<CompiledPluginOutput> outputs) const
        -> BuildScriptResult<empty> {
        for (const auto& invocation : invocations_)
            rstd_try(invocation.actions.validate_plugin_outputs(outputs));
        return Ok(empty {});
    }

    auto execute_before_scan(BuildActionGraph& graph, const ExecutionDomainId& domain, usize jobs)
        -> BuildScriptResult<empty> {
        for (auto& invocation : invocations_) {
            rstd_try(invocation.actions.execute(graph, domain, usize {}, jobs));
        }
        return Ok(empty {});
    }

    auto execute_batch(usize                           batch,
                       const ResolvedPackageHostTools& tools,
                       slice<CompiledPluginOutput>     plugin_outputs,
                       cpp::PackageSpec&               package,
                       cpp::PackagePlan&               plan,
                       BuildActionGraph&               graph,
                       const ExecutionDomainId&        domain,
                       usize                           jobs) -> BuildScriptResult<empty> {
        for (auto& invocation : invocations_) {
            rstd_try(invocation.actions.bind_prerequisites(batch, tools, graph, plugin_outputs));
            invocation.actions.synchronize_generated_identities(package, plan);
            rstd_try(invocation.actions.execute(graph, domain, batch, jobs));
        }
        return Ok(empty {});
    }

    auto finish() -> BuildScriptResult<BuildScriptReport> {
        auto report = BuildScriptReport {};
        for (auto& invocation : invocations_) {
            invocation.configure.report().executed = true;
            invocation.configure.report().elapsed  = invocation.elapsed;
            auto finished                          = rstd_try(invocation.configure.finish());
            finished.executions.push(BuildScriptExecution {
                .owner   = invocation.owner.clone(),
                .script  = invocation.script.clone(),
                .elapsed = invocation.elapsed,
                .package = invocation.actions.default_package().clone(),
            });
            if (observer_.is_some() && observer_->notify != nullptr) {
                for (const auto& file : finished.files) {
                    auto kind = file.write == rstd::fs::WriteOutcome::Unchanged
                                    ? BuildEventKind::ConfigureReuse
                                    : BuildEventKind::Configure;
                    observer_->notify(
                        observer_->context,
                        BuildEvent { kind, "lito.configure_file"_str, file.output.as_path() });
                }
            }
            merge_build_script_report(report, rstd::move(finished));
        }
        report.generated_packages = outputs_->generated_packages();
        return Ok(rstd::move(report));
    }

private:
    explicit BuildScriptDeclaration(const Option<BuildEventSink>& observer,
                                    const BuildLayout&            layout)
        : outputs_(Box<BuildOutputRegistry>::make(layout)), observer_(observer) {}

    Box<BuildOutputRegistry>           outputs_;
    Vec<DeclaredBuildScriptInvocation> invocations_;
    Option<BuildEventSink>             observer_;
};

void merge_build_script_report(BuildScriptReport& total, BuildScriptReport report) {
    total.executed = total.executed || report.executed;
    total.elapsed += report.elapsed;
    total.created += report.created;
    total.replaced += report.replaced;
    total.unchanged += report.unchanged;
    total.stale_removed += report.stale_removed;
    for (auto& file : report.files) total.files.push(rstd::move(file));
    for (auto& execution : report.executions) total.executions.push(rstd::move(execution));
}

} // namespace lito
