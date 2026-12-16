export module lito.driver:command.bench;

import rstd;
import lito.core;
import :package.selection;
import :command.error;
import :build.request;
import :build.artifact;
import :build.result;
import lito.cpp;
import :build;
import lito.system;
import :command.artifact;

using namespace rstd::prelude;
using namespace lito::system;
using namespace rstd::literals;

export namespace lito
{

struct BenchEvent {
    const lito::package::PackageTargetId& target;
    ref<rstd::path::Path>                 executable;
    ref<rstd::path::Path>                 working_directory;
    slice<String>                         arguments;
};

struct BenchObserver {
    void* context {};
    void (*notify)(void*, const BenchEvent&) noexcept {};
};

struct BenchRequest {
    BuildRequest          build;
    Vec<String>           arguments;
    bool                  no_run { false };
    Option<BenchObserver> observer;
};

using BenchExecution = ArtifactExecution;

struct BenchSummary {
    BuildSummary        build;
    Vec<BenchExecution> executions;

    auto success() const noexcept -> bool {
        return executions.iter().all([&](auto execution) {
            return execution->success();
        });
    }
};

auto bench(BenchRequest request) -> CommandResult<BenchSummary> {
    return run_selected_artifacts<BenchSummary>(
        request,
        ArtifactCommand {
            .purpose     = lito::package::PackageSelectionPurpose::Benchmark,
            .kind        = cpp::ArtifactKind::BenchmarkExecutable,
            .command     = "bench"_str,
            .description = "benchmark"_str,
        },
        [&](const BuiltArtifact& artifact) {
            if (request.observer.is_none() || request.observer->notify == nullptr) return;
            request.observer->notify(request.observer->context,
                                     BenchEvent {
                                         .target            = artifact.target,
                                         .executable        = artifact.primary.path.as_path(),
                                         .working_directory = artifact.package_root.as_path(),
                                         .arguments         = request.arguments.as_slice(),
                                     });
        });
}

} // namespace lito
