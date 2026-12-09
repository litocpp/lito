export module lito.driver:build.request;

import rstd;
import lito.tools;
import lito.tools.cargo;
import lito.core;
import :config.project;
import :config.registry;
import :package.selection;
import :build.event;
import :build.setup;
import lito.cpp;
import lito.system;

using namespace rstd::prelude;
using namespace lito::system;

export namespace lito
{

struct ScanExecutionPolicy {
    Option<usize> jobs;
    Option<usize> max_in_flight;
};

struct CompileExecutionPolicy {
    Option<usize> jobs;
    Option<usize> max_in_flight;
};

struct BuildExecutionPolicy {
    ScanExecutionPolicy    scan;
    CompileExecutionPolicy compile;
};

struct BuildResultProjection {
    bool documentation { false };
};

struct InstallArtifactLinkPolicy : DefaultInClass<InstallArtifactLinkPolicy, Clone> {
    lito::artifact::ElfRunpath             runtime_search;
    Option<lito::manifest::ProfileRunpath> profile_runpath;
    String                                 identity;

    auto clone() const -> InstallArtifactLinkPolicy {
        return InstallArtifactLinkPolicy {
            .runtime_search  = runtime_search.clone(),
            .profile_runpath = as<Clone>(profile_runpath).clone(),
            .identity        = identity.clone(),
        };
    }
};

struct RequestedArtifactLinkVariant {
    lito::package::PackageTargetId target;
    InstallArtifactLinkPolicy      policy;

    auto clone() const -> RequestedArtifactLinkVariant {
        return RequestedArtifactLinkVariant {
            .target = target.clone(),
            .policy = policy.clone(),
        };
    }
};

struct BuildRequest {
    lito::package::PackageSelection           selection;
    Vec<String>                               targets;
    Vec<lito::package::PackageTargetId>       exact_targets;
    Vec<RequestedArtifactLinkVariant>         artifact_link_variants;
    PathBuf                                   build_directory;
    ProcessEnvironmentSpec                    environment;
    lito::tools::ToolSpec                     tools;
    Option<config::LitoBootstrapConfig>       registries;
    config::BuildConfigurationRequest         configuration;
    lito::lock::LockConfig                    lock;
    Option<lito::manifest::BuildProfileName>  profile;
    lito::source::PackageSourceConfig         sources;
    lito::tools::cargo::Configuration         cargo;
    lito::dependency::PkgConfigProviderConfig pkg_config;
    lito::dependency::CMakeProviderConfig     cmake;
    lito::dependency::CMakeBuildOverrideSet   cmake_build_overrides;
    lito::package::PackageSelectionPurpose    purpose {
        lito::package::PackageSelectionPurpose::Production
    };
    bool                                        locked { false };
    BuildExecutionPolicy                        execution;
    BuildResultProjection                       result;
    Option<BuildEventSink>                      observer;
    Option<BuildSetupReportSink>                setup_reporter;
    Option<lito::tools::HostToolResolutionSink> tool_reporter;
};

} // namespace lito
