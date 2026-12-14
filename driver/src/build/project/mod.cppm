module lito.driver:build.project;

import rstd;
import lito.core;
import lito.tools;
import :build.request;
import :build.result;
import :build.error;
import :build.product;
import :project;
import :project.error;
import :package.selection;
import :registry.graph;
import lito.system;

using namespace lito::system;

namespace lito
{

auto build_prepared_project(const BuildRequest&        request,
                            lito::tools::ToolResolver& tool_resolver,
                            PreparedBuildProject       project) -> BuildResult<BuildSummary>;

auto resolve_build_for_recipe(const BuildRequest&               request,
                              lito::workspace::WorkspaceCatalog catalog,
                              const ResolvedProcessEnvironment& environment,
                              RecipeSelector*                   recipe = nullptr)
    -> BuildResult<ResolvedBuildProject>;

auto resolve_completed_build_selection(const BuildRequest&                   build,
                                       lito::workspace::WorkspaceCatalog     workspace,
                                       const ResolvedProcessEnvironment&     environment,
                                       const CompletedBuildProduct&          product,
                                       const TargetInfo&                     target,
                                       lito::registry::RegistryGraphProvider registry = {})
    -> ProjectResult<lito::package::ResolvedPackageSelection>;

auto build_and_publish_resolved_project(const BuildRequest&               request,
                                        const ResolvedProcessEnvironment& environment,
                                        ResolvedBuildProject project) -> BuildResult<BuildSummary>;

} // namespace lito
