export module lito.driver:command.test;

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

struct TestEvent {
    ref<str>              package;
    ref<rstd::path::Path> executable;
    ref<rstd::path::Path> working_directory;
    slice<String>         arguments;
};

struct TestObserver {
    void* context {};
    void (*notify)(void*, const TestEvent&) noexcept {};
};

struct TestRequest {
    BuildRequest         build;
    Vec<String>          arguments;
    bool                 no_run { false };
    Option<TestObserver> observer;
};

using TestExecution = ArtifactExecution;

struct TestSummary {
    BuildSummary       build;
    Vec<TestExecution> executions;

    auto success() const noexcept -> bool {
        return build.compile_tests.iter().all([](auto execution) {
            return execution->success();
        }) && executions.iter().all([](auto execution) {
            return execution->success();
        });
    }
};

auto test(TestRequest request) -> CommandResult<TestSummary> {
    return run_selected_artifacts<TestSummary>(
        request,
        ArtifactCommand {
            .purpose     = lito::package::PackageSelectionPurpose::Test,
            .kind        = cpp::ArtifactKind::TestExecutable,
            .command     = "test"_str,
            .description = "test"_str,
        },
        [&](const BuiltArtifact& artifact) {
            if (request.observer.is_none() || request.observer->notify == nullptr) return;
            request.observer->notify(request.observer->context,
                                     TestEvent {
                                         .package           = artifact.target.package.as_str(),
                                         .executable        = artifact.primary.path.as_path(),
                                         .working_directory = artifact.package_root.as_path(),
                                         .arguments         = request.arguments.as_slice(),
                                     });
        });
}

} // namespace lito
