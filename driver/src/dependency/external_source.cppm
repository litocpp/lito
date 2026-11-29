module;
#include <rstd/enum.hpp>
#include <rstd/macro.hpp>

export module lito.driver:dependency.external_source;

export import :dependency.preparation;

import rstd;
import lito.tools;
import lito.core;
import :dependency.cmake;
import :build.event;
import :source;
import lito.system;

using namespace rstd::prelude;
using namespace lito::system;
using namespace rstd::literals;

export namespace lito
{

struct AcquiredExternalDependencySource {
    usize                                package {};
    usize                                declaration {};
    bool                                 installed_override { false };
    Option<lito::source::AcquiredSource> acquired;
};

struct AcquiredExternalDependencySources {
    Vec<AcquiredExternalDependencySource> cmake_dependencies;
    struct AcquiredPackageExternalSource {
        usize                                package {};
        usize                                declaration {};
        Option<lito::source::AcquiredSource> acquired;
    };
    Vec<AcquiredPackageExternalSource> sources;
};

struct ExternalSourceTask {
    usize                                               package {};
    usize                                               declaration {};
    lito::dependency::CMakeDependencyRequirement        requirement;
    Option<lito::dependency::ExternalSourceRequirement> source;
    PathBuf                                             source_root;
    bool                                                installed_override { false };
    Option<lito::source::AcquiredSource>                acquired;
};

struct PreparedExternalSourceTask {
    usize                              package {};
    usize                              declaration {};
    bool                               installed_override { false };
    PreparedCMakeDependencyRequirement requirement;
};

class ExternalArchiveOwner {
    RSTD_ENUM(ExternalArchiveOwner,
              (PackageExternal, (usize index;)),
              (CMakeExternal, (usize index;)))
};

struct ExternalArchiveAcquisition {
    ExternalArchiveOwner                    owner;
    lito::source::ArchiveSourceFetchRequest request;
};

struct ExternalAcquisitionPlan {
    Vec<ExternalArchiveAcquisition> archives;
};

auto prepare_external_source_task(ExternalSourceTask task)
    -> lito::dependency::DependencyResult<PreparedExternalSourceTask>;

auto resolve_external_dependency_sources(lito::package::ResolvedPackageGraph&  graph,
                                         lito::source::SourceResolutionOptions options,
                                         lito::tools::ToolResolver&            resolver,
                                         const ResolvedProcessEnvironment&     environment,
                                         BuildEventSink                        observer = {})
    -> lito::dependency::DependencyResult<DeclaredExternalDependencySources>;

auto prepare_external_dependency_sources(lito::package::ResolvedPackageGraph& graph,
                                         const Vec<String>&                   selected_packages,
                                         DeclaredExternalDependencySources    declared,
                                         const lito::dependency::CMakeBuildOverrideSet& overrides,
                                         lito::tools::ToolResolver&                     resolver,
                                         const ResolvedProcessEnvironment&              environment,
                                         usize          jobs     = usize(1),
                                         BuildEventSink observer = {})
    -> lito::dependency::DependencyResult<PreparedExternalDependencySources>;

auto resolve_external_acquisition_plan(const lito::package::ResolvedPackageGraph& graph,
                                       const PreparedExternalDependencySources&   sources,
                                       const BuildPlatform&                       platform)
    -> lito::dependency::DependencyResult<ExternalAcquisitionPlan>;

auto prepare_external_dependency_sources(lito::package::ResolvedPackageGraph&  graph,
                                         const Vec<String>&                    selected_packages,
                                         lito::source::SourceResolutionOptions options,
                                         lito::tools::ToolResolver&            resolver,
                                         const ResolvedProcessEnvironment&     environment,
                                         usize                                 jobs     = usize(1),
                                         BuildEventSink                        observer = {})
    -> lito::dependency::DependencyResult<PreparedExternalDependencySources>;

auto prepare_external_dependency_sources(lito::package::ResolvedPackageGraph&  graph,
                                         lito::source::SourceResolutionOptions options,
                                         lito::tools::ToolResolver&            resolver,
                                         const ResolvedProcessEnvironment&     environment,
                                         usize                                 jobs     = usize(1),
                                         BuildEventSink                        observer = {})
    -> lito::dependency::DependencyResult<PreparedExternalDependencySources>;

auto prepare_external_dependency_sources(lito::package::ResolvedPackageGraph&  graph,
                                         lito::source::SourceResolutionOptions options,
                                         usize                                 jobs     = usize(1),
                                         BuildEventSink                        observer = {})
    -> lito::dependency::DependencyResult<PreparedExternalDependencySources>;

auto resolve_cmake_requirement_for_platform(const PreparedCMakeDependencyRequirement& requirement,
                                            const BuildPlatform&                      platform)
    -> lito::dependency::DependencyResult<SelectedCMakeDependencyRequirement>;

auto materialize_cmake_requirement(const SelectedCMakeDependencyRequirement& requirement)
    -> lito::dependency::DependencyResult<ResolvedCMakeDependencyRequirement>;

auto resolve_declared_external_dependency_sources(lito::package::ResolvedPackageGraph&  graph,
                                                  lito::source::SourceResolutionOptions options,
                                                  lito::tools::ToolResolver&            resolver,
                                                  const ResolvedProcessEnvironment&     environment,
                                                  lito::source::SourceEventSink         observer)
    -> lito::dependency::DependencyResult<DeclaredExternalDependencySources>;

auto acquire_external_dependency_sources(lito::package::ResolvedPackageGraph& graph,
                                         const Vec<String>&                   selected_packages,
                                         DeclaredExternalDependencySources    declared,
                                         const lito::dependency::CMakeBuildOverrideSet& overrides,
                                         lito::tools::ToolResolver&                     resolver,
                                         const ResolvedProcessEnvironment&              environment,
                                         usize                                          jobs,
                                         lito::source::SourceEventSink                  observer)
    -> lito::dependency::DependencyResult<AcquiredExternalDependencySources>;

} // namespace lito
