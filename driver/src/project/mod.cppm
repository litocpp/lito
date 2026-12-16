module lito.driver:project;

import rstd;
import lito.tools;
import lito.tools.cargo;
import lito.core;
import :config.project;
import :config.registry;
import :project.error;
import lito.cpp;
import :build.event;
import :build.setup;
import :build.layout;
import :build.artifact;
import :dependency.preparation;
import :package;
import :registry.graph;
import :sdk;
import lito.toolchain;
import lito.system;

using namespace rstd::prelude;
using namespace lito::system;
using namespace rstd::literals;

namespace lito
{

struct ProjectResolution {
    lito::package::ResolvedPackageSelection selection;
    lito::lock::LockStatus                  lock;
    DeclaredExternalDependencySources       external_sources;
    lito::dependency::CMakeBuildOverrideSet cmake_build_overrides;
};

struct ProjectRegistryResolutionPolicy {
    lito::registry::RegistryIndexUpdatePolicy index {
        lito::registry::RegistryIndexUpdatePolicy::Reuse
    };
    lito::lock::RegistryLockPolicy lock { lito::lock::RegistryLockPolicy::Reuse };
    bool                           refresh_on_incompatibility { true };
};

struct RecipeSelection {
    lito::package::PackageSelection        packages;
    lito::package::PackageSelectionPurpose purpose;
};

struct RecipeSelector {
    void* context;
    auto (*load)(void*, const lito::package::ResolvedPackageSelection&)
        -> ProjectResult<Option<RecipeSelection>>;
    Option<RecipeSelection> selected;

    auto apply(lito::package::ResolvedPackageSelection&          resolved,
               const TargetInfo*                                 target,
               Option<ref<str>>                                  processor,
               const lito::package::PackageConditionEnvironment* conditions)
        -> ProjectResult<empty>;
};

auto resolve_project(
    const lito::package::PackageSelection&         selection,
    lito::package::PackageSelectionPurpose         purpose,
    const lito::source::PackageSourceConfig&       sources,
    const lito::lock::LockConfig&                  lock_config,
    bool                                           locked,
    lito::source::GitResolutionMode                git,
    const TargetInfo*                              target,
    lito::tools::ToolResolver&                     tool_resolver,
    const ResolvedProcessEnvironment&              environment,
    const lito::dependency::CMakeBuildOverrideSet& cmake_build_overrides,
    usize                                          jobs     = usize(1),
    BuildEventSink                                 observer = {},
    Option<lito::workspace::WorkspaceCatalog>      catalog  = None(),
    lito::lock::InvalidLockPolicy            invalid_lock   = lito::lock::InvalidLockPolicy::Reject,
    const lito::config::LitoBootstrapConfig* registries     = nullptr,
    lito::registry::RegistryGraphProvider    registry       = {},
    Option<ref<str>>                         artifact_processor  = None(),
    ProjectRegistryResolutionPolicy          registry_policy     = {},
    const lito::package::PackageConditionEnvironment* conditions = nullptr,
    RecipeSelector* recipe = nullptr) -> ProjectResult<ProjectResolution>;

auto resolve_existing_project_selection(
    const lito::package::PackageSelection&            selection,
    lito::package::PackageSelectionPurpose            purpose,
    const lito::source::PackageSourceConfig&          sources,
    const lito::lock::LockConfig&                     lock,
    const TargetInfo&                                 target,
    const ResolvedProcessEnvironment&                 environment,
    usize                                             jobs,
    const Option<BuildEventSink>&                     observer,
    Option<lito::workspace::WorkspaceCatalog>         catalog    = None(),
    const lito::config::LitoBootstrapConfig*          registries = nullptr,
    lito::registry::RegistryGraphProvider             registry   = {},
    const lito::package::PackageConditionEnvironment* conditions = nullptr)
    -> ProjectResult<lito::package::ResolvedPackageSelection>;

struct PreparedBuildProject {
    lito::package::PackageConditionEnvironment conditions;
    ClangToolchain                             toolchain;
    cpp::BuildConfiguration                    configuration;
    BuildPlatform                              platform;
    BuildLayout                                layout;
    cpp::PackageMetadata                       metadata;
    Vec<lito::package::PackageTargetId>        documentation_targets;
    ExternalAssetCatalog                       external_assets;
    Vec<ExternalSourceProvenance>              external_source_provenance;
    Vec<BuiltTargetRuntime>                    target_runtimes;
    Option<PathBuf>                            target_stripper;
    Option<AndroidNdkLease>                    android_sdk;
    Option<Box<PreparedBuildProject>>          plugin_host;
    Vec<ProcMacroAggregateRequest>             proc_macro_aggregates;
    Vec<lito::package::HostBuildPlacement>     host_placements;
};

struct ResolvedProjectSession {
    ProjectResolution                      project;
    config::UserBuildCacheConfig           build_cache;
    cpp::ParsedGlobalBuildOptions          build_arguments;
    BuildPlatform                          platform;
    Option<AndroidCmakeProjection>         android_cmake;
    Option<cpp::ProfileSpec>               prepared_profile;
    Vec<lito::package::HostBuildPlacement> host_placements;
};

struct ResolvedPluginBuildProject {
    cpp::BuildConfiguration configuration;
    ClangToolchain          toolchain;
    ResolvedProjectSession  session;
};

struct ResolvedBuildProject {
    cpp::BuildConfiguration                 configuration;
    ClangToolchain                          toolchain;
    ResolvedProjectSession                  session;
    Vec<BuiltTargetRuntime>                 target_runtimes;
    Option<PathBuf>                         target_stripper;
    Option<AndroidNdkLease>                 android_sdk;
    Option<Box<ResolvedPluginBuildProject>> plugin_host;
};

struct AcquisitionPlatform {
    BuildPlatform               platform;
    lito::config::ToolchainSpec toolchain;
    Option<AndroidNdkLease>     android_sdk;
};

auto resolve_acquisition_platform(const config::BuildConfigurationRequest& configuration,
                                  const ResolvedProcessEnvironment&        environment)
    -> ProjectResult<AcquisitionPlatform>;

struct AcquisitionConditionProvider {
    const BuildPlatform&                     platform;
    const config::BuildConfigurationRequest& configuration;
    const ResolvedProcessEnvironment&        environment;

    auto conditions() & -> lito::package::PackageConditionEnvironment;

private:
    auto host_platform() const -> ProjectResult<BuildPlatform>;
};

auto host_configuration_request(const config::BuildConfigurationRequest& configuration)
    -> config::BuildConfigurationRequest;

auto prepare_resolved_build_project(ResolvedProjectSession                   session,
                                    const cpp::BuildConfiguration&           configuration,
                                    const lito::manifest::BuildProfileName&  profile,
                                    ref<rstd::path::Path>                    requested_output,
                                    const lito::source::PackageSourceConfig& sources,
                                    const lito::tools::cargo::Configuration& cargo,
                                    const lito::dependency::PkgConfigProviderConfig& pkg_config,
                                    const lito::dependency::CMakeProviderConfig&     cmake,
                                    ClangToolchain                                   toolchain,
                                    Option<Box<ResolvedPluginBuildProject>>          plugin_host,
                                    lito::tools::ToolResolver&                       tool_resolver,
                                    const ResolvedProcessEnvironment&                environment,
                                    usize                                            jobs,
                                    const Option<BuildEventSink>&       observer       = None(),
                                    const Option<BuildSetupReportSink>& setup_reporter = None(),
                                    const Option<PathBuf>& cmake_find_install_prefix   = None(),
                                    const BuildOutputLock* inherited_output_lock       = nullptr)
    -> ProjectResult<PreparedBuildProject>;

auto resolve_inspection_project(const lito::package::PackageSelection&   selection,
                                const lito::manifest::BuildProfileName&  profile,
                                const config::BuildConfigurationRequest& configuration,
                                const lito::source::PackageSourceConfig& sources,
                                const lito::lock::LockConfig&            lock,
                                lito::tools::ToolResolver&               resolver,
                                const ResolvedProcessEnvironment&        environment,
                                bool                                     locked,
                                lito::package::PackageSelectionPurpose   purpose,
                                const Option<BuildEventSink>&            observer,
                                const lito::config::LitoBootstrapConfig* registries)
    -> ProjectResult<ProjectResolution>;

auto resolve_build_project(const lito::package::PackageSelection&         selection,
                           const lito::manifest::BuildProfileName&        profile,
                           const config::BuildConfigurationRequest&       configuration,
                           const lito::source::PackageSourceConfig&       sources,
                           const lito::lock::LockConfig&                  lock,
                           const lito::dependency::CMakeBuildOverrideSet& cmake_build_overrides,
                           lito::tools::ToolResolver&                     tool_resolver,
                           const ResolvedProcessEnvironment&              environment,
                           bool                                           locked,
                           lito::package::PackageSelectionPurpose         purpose,
                           usize                                          jobs,
                           const Option<BuildEventSink>&                  observer   = None(),
                           Option<lito::workspace::WorkspaceCatalog>      catalog    = None(),
                           const lito::config::LitoBootstrapConfig*       registries = nullptr,
                           lito::registry::RegistryGraphProvider          registry   = {},
                           RecipeSelector* recipe = nullptr) -> ProjectResult<ResolvedBuildProject>;

auto prepare_build_project(
    const lito::package::PackageSelection&           selection,
    const config::BuildConfigurationRequest&         configuration,
    const lito::manifest::BuildProfileName&          profile,
    ref<rstd::path::Path>                            requested_output,
    const lito::source::PackageSourceConfig&         sources,
    const lito::lock::LockConfig&                    lock,
    const lito::tools::cargo::Configuration&         cargo,
    const lito::dependency::PkgConfigProviderConfig& pkg_config,
    const lito::dependency::CMakeProviderConfig&     cmake,
    const lito::dependency::CMakeBuildOverrideSet&   cmake_build_overrides,
    lito::tools::ToolResolver&                       tool_resolver,
    const ResolvedProcessEnvironment&                environment,
    bool                                             locked,
    lito::package::PackageSelectionPurpose    purpose = lito::package::PackageSelectionPurpose::All,
    usize                                     jobs    = usize(1),
    const Option<BuildEventSink>&             observer       = None(),
    Option<lito::workspace::WorkspaceCatalog> catalog        = None(),
    const Option<BuildSetupReportSink>&       setup_reporter = None(),
    const lito::config::LitoBootstrapConfig*  registries     = nullptr,
    Option<ResolvedBuildProject>              resolved       = None(),
    const BuildOutputLock* inherited_output_lock = nullptr) -> ProjectResult<PreparedBuildProject>;

auto update_project_dependencies(
    ref<rstd::path::Path>                              root,
    const ProcessEnvironmentSpec&                      environment_spec,
    const lito::tools::ToolSpec&                       tools,
    const lito::lock::LockConfig&                      lock,
    const lito::source::PackageSourceConfig&           sources,
    const Option<BuildEventSink>&                      observer,
    const Option<lito::tools::HostToolResolutionSink>& tool_reporter = None(),
    const lito::config::LitoBootstrapConfig*           registries    = nullptr)
    -> ProjectResult<lito::lock::LockStatus>;

} // namespace lito
