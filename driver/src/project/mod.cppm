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

    auto for_host(const TargetInfo& host) const -> ProjectResult<ProjectResolution>;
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

struct ProjectPlatformSelection {
    const TargetInfo&                                 target;
    const lito::package::PackageConditionEnvironment& conditions;
    Option<ref<str>>                                  processor;
};

struct ProjectResolutionRequest {
    const lito::package::PackageSelection&    selection;
    lito::package::PackageSelectionPurpose    purpose;
    const lito::source::PackageSourceConfig&  sources;
    const lito::lock::LockConfig&             lock;
    bool                                      locked {};
    Option<ProjectPlatformSelection>          platform;
    usize                                     jobs { usize(1) };
    BuildEventSink                            observer;
    Option<lito::workspace::WorkspaceCatalog> workspace;
    const lito::config::LitoBootstrapConfig*  registries {};
    lito::registry::RegistryGraphProvider     registry;
    lito::source::GitResolutionMode           git { lito::source::GitResolutionMode::ReuseLocked };
    lito::lock::InvalidLockPolicy   invalid_lock { lito::lock::InvalidLockPolicy::Reject };
    ProjectRegistryResolutionPolicy registry_policy;
};

auto resolve_project(ProjectResolutionRequest                       request,
                     lito::tools::ToolResolver&                     tool_resolver,
                     const lito::dependency::CMakeBuildOverrideSet& overrides = {},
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
    Option<lito::workspace::WorkspaceCatalog>         workspace,
    const lito::config::LitoBootstrapConfig*          registries,
    lito::registry::RegistryGraphProvider             registry,
    const lito::package::PackageConditionEnvironment& conditions)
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
    Option<WindowsSdkLease>                    windows_sdk;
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

struct ResolvedBuildProject {
    cpp::BuildConfiguration                    configuration;
    ClangToolchain                             toolchain;
    ResolvedProjectSession                     session;
    lito::package::PackageConditionEnvironment conditions;
    Vec<BuiltTargetRuntime>                    target_runtimes;
    Option<PathBuf>                            target_stripper;
    Option<AndroidNdkLease>                    android_sdk;
    Option<WindowsSdkLease>                    windows_sdk;
    Option<Box<ResolvedBuildProject>>          plugin_host;
};

struct AcquisitionPlatform {
    BuildPlatform               platform;
    lito::config::ToolchainSpec toolchain;
    Option<AndroidNdkLease>     android_sdk;
    Option<WindowsSdkLease>     windows_sdk;
};

auto resolve_acquisition_platform(const config::BuildConfigurationRequest& configuration,
                                  const ResolvedProcessEnvironment&        environment)
    -> ProjectResult<AcquisitionPlatform>;

struct AcquisitionConditionProvider {
    const BuildPlatform&                     platform;
    const config::BuildConfigurationRequest& configuration;
    const ResolvedProcessEnvironment&        environment;

    Option<BuildPlatform> native;
    auto                  conditions() & -> lito::package::PackageConditionEnvironment;
    auto                  ensure_host() -> ProjectResult<empty>;
};

auto host_configuration_request(const config::BuildConfigurationRequest& configuration)
    -> config::BuildConfigurationRequest;

struct ProjectBuildInputs {
    const lito::package::PackageSelection&         selection;
    const config::BuildConfigurationRequest&       configuration;
    const lito::manifest::BuildProfileName&        profile;
    const lito::source::PackageSourceConfig&       sources;
    const lito::lock::LockConfig&                  lock;
    const lito::tools::cargo::Configuration&       cargo;
    ref<lito::dependency::PkgConfigProviderConfig> pkg_config;
    const lito::dependency::CMakeProviderConfig&   cmake;
    const lito::dependency::CMakeBuildOverrideSet& overrides;
    lito::tools::ToolResolver&                     resolver;
    bool                                           locked;
    usize                                          jobs;
    Option<BuildEventSink>                         observer;
    Option<BuildSetupReportSink>                   setup_reporter;
    const lito::config::LitoBootstrapConfig*       registries;
};

auto project_build_inputs(const auto&                             request,
                          const lito::manifest::BuildProfileName& profile,
                          lito::tools::ToolResolver&              resolver,
                          usize                                   jobs) -> ProjectBuildInputs {
    return {
        .selection     = request.selection,
        .configuration = request.configuration,
        .profile       = profile,
        .sources       = request.sources,
        .lock          = request.lock,
        .cargo         = request.cargo,
        .pkg_config =
            ref<lito::dependency::PkgConfigProviderConfig>::from_raw_parts(&request.pkg_config),
        .cmake          = request.cmake,
        .overrides      = request.cmake_build_overrides,
        .resolver       = resolver,
        .locked         = request.locked,
        .jobs           = jobs,
        .observer       = request.observer,
        .setup_reporter = request.setup_reporter,
        .registries = request.registries.is_some() ? rstd::addressof(*request.registries) : nullptr,
    };
}

auto prepare_resolved_build_project(ResolvedBuildProject      project,
                                    const ProjectBuildInputs& inputs,
                                    ref<rstd::path::Path>     requested_output,
                                    const Option<PathBuf>&    cmake_find_install_prefix = None(),
                                    const BuildOutputLock*    inherited_output_lock     = nullptr)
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

auto resolve_build_project(const ProjectBuildInputs&                 inputs,
                           lito::package::PackageSelectionPurpose    purpose,
                           Option<lito::workspace::WorkspaceCatalog> workspace = None(),
                           lito::registry::RegistryGraphProvider     registry  = {},
                           RecipeSelector* recipe = nullptr) -> ProjectResult<ResolvedBuildProject>;

auto prepare_build_project(const ProjectBuildInputs&                 inputs,
                           lito::package::PackageSelectionPurpose    purpose,
                           ref<rstd::path::Path>                     requested_output,
                           Option<lito::workspace::WorkspaceCatalog> workspace = None(),
                           Option<ResolvedBuildProject>              resolved  = None(),
                           const BuildOutputLock* inherited_output_lock        = nullptr)
    -> ProjectResult<PreparedBuildProject>;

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
