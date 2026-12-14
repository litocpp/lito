module lito.driver:install.project;

import rstd;
import :install;
import :build.request;
import :build.layout;
import :package.selection;
import :build.product;
import :project;
import lito.system;

using namespace rstd::prelude;

namespace lito
{

struct InstallJob {
    BuildRequest&      build;
    InstallDestination destination;
    Vec<String>        binaries;
    bool               force {};
};

auto lock_install_product(const BuildRequest& build) -> InstallResult<BuildOutputLock>;

auto install_completed_project(InstallJob                                     job,
                               const lito::package::ResolvedPackageSelection& selection,
                               const system::TargetInfo&                      target,
                               CompletedBuildProduct                          product,
                               const BuildOutputLock&                         lock,
                               const system::ResolvedProcessEnvironment&      environment)
    -> InstallResult<InstallSummary>;

auto install_resolved_project(InstallJob                                job,
                              ResolvedBuildProject                      project,
                              const system::ResolvedProcessEnvironment& environment)
    -> InstallResult<InstallSummary>;

} // namespace lito
