module;
#include <rstd/macro.hpp>

module lito.driver;

import :project;
import :npm;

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
import :dependency.catalog;
import :dependency.preparation;
import :dependency.external_source;
import :package;
import :registry.blob;
import :registry.graph;
import :registry.http;
import :sdk;
import lito.toolchain;
import lito.system;

using namespace rstd::prelude;
using namespace lito::system;
using namespace rstd::literals;

namespace lito
{

struct StartedProjectResolution {
    lito::package::ResolvedPackageSelection selection;
    lito::lock::LockSession                 lock;
    lito::source::SourceResolutionOptions   external;
};

struct ProjectRegistryResolver {
    const lito::config::LitoBootstrapConfig* config {};
    lito::registry::RegistryNetworkPolicy network { lito::registry::RegistryNetworkPolicy::Online };
    lito::registry::RegistryGraphPolicy   policy;
    bool                                  locked_mode {};
    Vec<lito::registry::RegistryReleasePin>                locked;
    const Vec<PathBuf>*                                    source_bundles {};
    lito::tools::ToolResolver*                             tools {};
    const ResolvedProcessEnvironment*                      environment {};
    Option<lito::package::EmbeddedRegistryPackages>        embedded;
    Option<Box<lito::registry::CurlRegistryHttpTransport>> http_owner;
    Option<Box<lito::registry::CurlRegistryBlobTransport>> blob_owner;
    Option<lito::registry::RegistryGraphClient>            client;

    static auto resolve_builtin(void* raw, ref<str> id) noexcept
        -> lito::registry::RegistryGraphResult<lito::registry::BuiltinRegistryPackage> {
        auto& self = *static_cast<ProjectRegistryResolver*>(raw);
        if (self.embedded.is_none()) {
            return Err(lito::registry::RegistryGraphError {
                .message = rstd::format("builtin package '{}' has no embedded provider", id),
            });
        }
        return self.embedded->resolve(id);
    }

    static auto resolve_registry(void* raw, Option<ref<str>> selector) noexcept
        -> lito::registry::RegistryGraphResult<Option<lito::registry::RegistryId>> {
        auto& self = *static_cast<ProjectRegistryResolver*>(raw);
        if (self.config == nullptr) {
            return Err(lito::registry::RegistryGraphError {
                .message = "Registry resolution has no bootstrap context"_Str,
            });
        }
        auto selected = selector.is_some() ? self.config->resolve_registry(*selector)
                                           : self.config->default_registry();
        if (selected.is_none()) return Ok(Option<lito::registry::RegistryId> {});
        return Ok(Some((**selected).identity.clone()));
    }

    static auto resolve(void*                                           raw,
                        slice<lito::registry::RegistryGraphRequirement> requirements) noexcept
        -> lito::registry::RegistryGraphResult<Vec<lito::registry::ResolvedRegistryGraphSource>> {
        auto& self = *static_cast<ProjectRegistryResolver*>(raw);
        if (self.config == nullptr || self.environment == nullptr) {
            return Err(lito::registry::RegistryGraphError {
                .message = "Registry resolution has no bootstrap context"_Str,
            });
        }
        if (self.client.is_some()) {
            if (self.embedded.is_some()) self.embedded->add_indices(*self.client);
            return self.client->resolve(requirements);
        }
        auto data = lito::system::LitoDataRoot::resolve();
        if (data.is_err()) {
            return Err(lito::registry::RegistryGraphError {
                .message = rstd::format("cannot resolve Registry cache root: {}",
                                        rstd::move(data).unwrap_err()),
            });
        }
        auto http  = lito::registry::RegistryHttpTransport {};
        auto blobs = lito::registry::RegistryBlobTransport {};
        if (self.network == lito::registry::RegistryNetworkPolicy::Online) {
            if (self.tools == nullptr) {
                return Err(lito::registry::RegistryGraphError {
                    .message = "online Registry resolution has no tool resolver"_Str,
                });
            }
            auto curl = self.tools->require(
                lito::tools::Tool::Curl,
                lito::tools::command_tool_requirement(lito::tools::HostToolCapability::HttpDownload,
                                                      "Registry resolve"_str));
            if (curl.is_err()) {
                return Err(lito::registry::RegistryGraphError {
                    .message = rstd::format("cannot resolve curl for Registry downloads: {}",
                                            rstd::move(curl).unwrap_err()),
                });
            }
            self.http_owner = Some(Box<lito::registry::CurlRegistryHttpTransport>::make(
                curl->executable.clone(), *self.environment));
            self.blob_owner = Some(Box<lito::registry::CurlRegistryBlobTransport>::make(
                curl->executable.clone(), *self.environment));
            http            = (**self.http_owner).transport();
            blobs           = (**self.blob_owner).transport();
        }
        auto pins   = self.locked.iter()
                          .map([](auto pin) {
                            return pin->clone();
                          })
                          .collect<Vec<lito::registry::RegistryReleasePin>>();
        self.client = Some(lito::registry::RegistryGraphClient(PathBuf::from(data->root()),
                                                               *self.config,
                                                               self.network,
                                                               self.policy,
                                                               http,
                                                               blobs,
                                                               self.locked_mode,
                                                               rstd::move(pins),
                                                               self.source_bundles));
        if (self.embedded.is_some()) self.embedded->add_indices(*self.client);
        return self.client->resolve(requirements);
    }

    auto provider() noexcept -> lito::registry::RegistryGraphProvider {
        return lito::registry::RegistryGraphProvider {
            .context          = this,
            .resolve_registry = resolve_registry,
            .resolve          = resolve,
            .resolve_builtin  = embedded.is_some() ? resolve_builtin : nullptr,
        };
    }
};

auto observer_value(const Option<BuildEventSink>& observer) -> BuildEventSink {
    return observer.is_some() ? *observer : BuildEventSink {};
}

auto start_project_resolution(ProjectResolutionRequest&         request,
                              lito::tools::ToolResolver*        tool_resolver,
                              const ResolvedProcessEnvironment& environment)
    -> ProjectResult<StartedProjectResolution> {
    const auto& sources = request.sources;
    const auto* target =
        request.platform.is_some() ? rstd::addressof(request.platform->target) : nullptr;
    const auto* conditions =
        request.platform.is_some() ? rstd::addressof(request.platform->conditions) : nullptr;
    const auto artifact_processor =
        request.platform.is_some() ? request.platform->processor : Option<ref<str>> {};
    const auto* registries        = request.registries;
    auto        registry_provider = request.registry;
    const auto& registry_policy   = request.registry_policy;
    const auto  materialization   = tool_resolver != nullptr
                                        ? lito::source::SourceMaterializationPolicy::Materialize
                                        : lito::source::SourceMaterializationPolicy::ExistingOnly;
    if (target == nullptr && request.purpose != lito::package::PackageSelectionPurpose::Sources)
        return Err(ProjectError::Message("package selection requires a platform"_Str));
    auto lock_session = rstd_try(lito::lock::load_lock_session(request.selection.root.as_path(),
                                                               request.lock,
                                                               request.locked,
                                                               request.git,
                                                               request.invalid_lock,
                                                               registry_policy.lock));
    auto has_resolution_lock   = lock_session.has_resolution_lock();
    auto resolution            = lock_session.take_resolution_options();
    resolution.sources         = sources.clone();
    resolution.materialization = materialization;
    auto external_resolution   = resolution.clone();
    auto registry_resolver     = Option<ProjectRegistryResolver> {};
    if (registry_provider.resolve == nullptr && registries != nullptr) {
        auto graph_policy = lito::registry::RegistryGraphPolicy {
            .index                      = registry_policy.index,
            .refresh_on_incompatibility = registry_policy.refresh_on_incompatibility,
        };
        if (! request.locked && ! has_resolution_lock &&
            graph_policy.index == lito::registry::RegistryIndexUpdatePolicy::Reuse) {
            graph_policy.index = lito::registry::RegistryIndexUpdatePolicy::Refresh;
            graph_policy.refresh_on_incompatibility = false;
        }
        auto pins              = resolution.registry_sources.iter()
                                     .map([](auto pin) {
                            return pin->clone();
                                     })
                                     .collect<Vec<lito::registry::RegistryReleasePin>>();
        auto embedded          = Option<lito::package::EmbeddedRegistryPackages> {};
        auto embedded_provider = registries->embedded_packages();
        if (embedded_provider.resolve != nullptr) {
            auto data = lito::system::LitoDataRoot::resolve();
            if (data.is_err()) {
                return Err(ProjectError::Message(
                    rstd::format("cannot resolve embedded Registry cache root: {}",
                                 rstd::move(data).unwrap_err())));
            }
            embedded = Some(lito::package::EmbeddedRegistryPackages(
                PathBuf::from(data->root()), *registries, embedded_provider));
        }
        auto registry_offline =
            materialization == lito::source::SourceMaterializationPolicy::ExistingOnly ||
            sources.network == lito::source::NetworkPolicy::Offline;
        registry_resolver = Some(ProjectRegistryResolver {
            .config         = registries,
            .network        = registry_offline ? lito::registry::RegistryNetworkPolicy::Offline
                                               : lito::registry::RegistryNetworkPolicy::Online,
            .policy         = graph_policy,
            .locked_mode    = resolution.locked ||
                              (registry_offline && has_resolution_lock &&
                               registry_policy.lock == lito::lock::RegistryLockPolicy::Reuse),
            .locked         = rstd::move(pins),
            .source_bundles = rstd::addressof(sources.source_bundles),
            .tools          = tool_resolver,
            .environment    = rstd::addressof(environment),
            .embedded       = rstd::move(embedded),
        });
        registry_provider = registry_resolver->provider();
    }
    auto project = tool_resolver != nullptr
                       ? lito::package::resolve_package_selection_with_environment(
                             request.selection,
                             request.purpose,
                             rstd::move(resolution),
                             target,
                             *tool_resolver,
                             environment,
                             request.jobs,
                             source_observer(request.observer),
                             rstd::move(request.workspace),
                             registry_provider,
                             artifact_processor,
                             conditions)
                       : lito::package::resolve_existing_package_selection_with_environment(
                             request.selection,
                             request.purpose,
                             rstd::move(resolution),
                             *target,
                             environment,
                             request.jobs,
                             source_observer(request.observer),
                             rstd::move(request.workspace),
                             registry_provider,
                             artifact_processor,
                             conditions);
    if (project.is_err()) {
        return Err(rstd::into<ProjectError>(rstd::move(project).unwrap_err()));
    }
    return Ok(StartedProjectResolution {
        .selection = rstd::move(project).unwrap(),
        .lock      = rstd::move(lock_session),
        .external  = rstd::move(external_resolution),
    });
}

auto resolve_project(ProjectResolutionRequest                       request,
                     lito::tools::ToolResolver&                     tool_resolver,
                     const lito::dependency::CMakeBuildOverrideSet& overrides,
                     RecipeSelector* recipe) -> ProjectResult<ProjectResolution> {
    const auto& environment = tool_resolver.environment();
    auto        started =
        rstd_try(start_project_resolution(request, rstd::addressof(tool_resolver), environment));
    if (recipe != nullptr && request.platform.is_some()) {
        const auto& platform = *request.platform;
        rstd_try(recipe->apply(started.selection,
                               rstd::addressof(platform.target),
                               platform.processor,
                               rstd::addressof(platform.conditions)));
    }
    rstd_try(npm::resolve_dependencies(started.selection.graph, started.external, tool_resolver));
    auto declared_sources =
        rstd_try(resolve_external_dependency_sources(started.selection.graph,
                                                     rstd::move(started.external),
                                                     tool_resolver,
                                                     environment,
                                                     request.observer));
    auto lock = rstd_try(lito::lock::sync_lock(started.selection.graph, rstd::move(started.lock)));
    return Ok(ProjectResolution {
        .selection             = rstd::move(started.selection),
        .lock                  = lock,
        .external_sources      = rstd::move(declared_sources),
        .cmake_build_overrides = overrides.clone(),
    });
}

auto ProjectResolution::for_host(const TargetInfo& host) const -> ProjectResult<ProjectResolution> {
    auto projected = rstd_try(lito::package::project_host_selection(selection, host));
    auto overrides = cmake_build_overrides.clone();
    overrides.entries.retain([&](const auto& entry) {
        return projected.graph.packages.iter().any([&](auto package) {
            return package->has_cmake_dependency(entry.package.as_str());
        });
    });
    return Ok(ProjectResolution {
        .selection             = rstd::move(projected),
        .lock                  = lock,
        .external_sources      = external_sources.clone(),
        .cmake_build_overrides = rstd::move(overrides),
    });
}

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
    -> ProjectResult<lito::package::ResolvedPackageSelection> {
    auto request = ProjectResolutionRequest {
        .selection  = selection,
        .purpose    = purpose,
        .sources    = sources,
        .lock       = lock,
        .locked     = true,
        .platform   = Some(ProjectPlatformSelection { target, conditions, None() }),
        .jobs       = jobs,
        .observer   = observer_value(observer),
        .workspace  = rstd::move(workspace),
        .registries = registries,
        .registry   = registry,
    };
    auto started = start_project_resolution(request, nullptr, environment);
    if (started.is_err()) return Err(rstd::move(started).unwrap_err());
    return Ok(rstd::move(started).unwrap().selection);
}

struct ResolvedProjectMetadata {
    BuildPlatform                 platform;
    BuildLayout                   layout;
    cpp::PackageMetadata          metadata;
    ExternalAssetCatalog          external_assets;
    Vec<ExternalSourceProvenance> external_source_provenance;
};

void add_proc_macro_request(Vec<ProcMacroAggregateRequest>& requests,
                            ProcMacroAggregateRequest       request) {
    for (const auto& existing : requests)
        if (existing.identity == request.identity.as_str()) return;
    requests.push(rstd::move(request));
}

auto proc_macro_aggregate_requests(const cpp::PackageMetadata& metadata)
    -> ProjectResult<Vec<ProcMacroAggregateRequest>> {
    auto requests = Vec<ProcMacroAggregateRequest>::make();
    for (const auto& target : metadata.targets) {
        if (target.proc_macro_dependencies.is_empty()) continue;
        auto providers =
            Vec<ProcMacroProviderBinding>::with_capacity(target.proc_macro_dependencies.len());
        for (const auto& dependency : target.proc_macro_dependencies) {
            providers.push(ProcMacroProviderBinding {
                .package = dependency.package.clone(),
            });
        }
        add_proc_macro_request(
            requests,
            ProcMacroAggregateRequest {
                .identity = rstd_try(proc_macro_aggregate_identity(target.proc_macro_dependencies)),
                .providers = rstd::move(providers),
            });
    }
    return Ok(rstd::move(requests));
}

struct ConfiguredToolchainSelection {
    lito::config::ToolchainSpec      tools;
    Option<ResolvedAndroidToolchain> android;
    Option<HostInfo>                 host;
    Option<AndroidNdkLease>          android_sdk;
    Option<WindowsSdkLease>          windows_sdk;
};

auto resolve_configured_toolchain(const config::BuildConfigurationRequest& configuration,
                                  const ResolvedProcessEnvironment&        environment)
    -> ProjectResult<ConfiguredToolchainSelection> {
    if (configuration.target.is_Default()) {
        auto result = ConfiguredToolchainSelection { .tools = configuration.toolchain.clone() };
        if (result.tools.sdk.is_some()) {
            if (result.tools.sdk->kind != config::TargetSdkKind::Windows)
                return Err(ProjectError::Message(
                    "Android NDK requires build.target.kind = 'android' with abi and min-api"_Str));
            auto sdk = acquire_windows_sdk(result.tools.sdk->source);
            if (sdk.is_err())
                return Err(ProjectError::Message(
                    rstd::format("cannot acquire Windows SDK: {}", rstd::move(sdk).unwrap_err())));
            auto configured = sdk->distribution.configure(result.tools);
            if (configured.is_err())
                return Err(rstd::into<ProjectError>(rstd::move(configured).unwrap_err()));
            result.windows_sdk = Some(rstd::move(sdk).unwrap());
        }
        return Ok(rstd::move(result));
    }
    if (! configuration.toolchain.target.is_CompilerDefault()) {
        return Err(ProjectError::Message(
            "Android build.target already selects the target, omit toolchain.os and toolchain.arch"_Str));
    }
    auto explicit_standard_library =
        lito::config::explicit_standard_library(configuration.standard_library);
    if (explicit_standard_library.is_some() &&
        *explicit_standard_library != lito::config::StandardLibrary::Libcxx) {
        return Err(ProjectError::Message(
            rstd::format("Android target requires standard library 'libc++'; configured '{}'",
                         lito::config::standard_library_name(*explicit_standard_library))));
    }
    if (configuration.toolchain.sdk.is_none()) {
        return Err(ProjectError::Message(
            "Android target requires toolchain.sdk with kind 'android-ndk'"_Str));
    }
    const auto& selection = *configuration.toolchain.sdk;
    if (selection.kind != lito::config::TargetSdkKind::AndroidNdk) {
        return Err(ProjectError::Message(
            rstd::format("Android target requires SDK kind 'android-ndk'; configured '{}'",
                         lito::config::target_sdk_kind_name(selection.kind))));
    }
    auto host  = rstd_try(detect_host_info());
    auto lease = Option<AndroidNdkLease> {};
    auto root  = PathBuf {};
    if (selection.source.is_Managed()) {
        auto acquired = acquire_android_ndk(selection.source.as_Managed().version.as_str());
        if (acquired.is_err()) {
            return Err(
                ProjectError::Message(rstd::format("cannot acquire managed Android NDK {}: {}",
                                                   selection.source.as_Managed().version.as_str(),
                                                   rstd::move(acquired).unwrap_err())));
        }
        lease = Some(rstd::move(acquired).unwrap());
        root  = PathBuf::from(lease->root());
    } else {
        root = selection.source.as_Directory().path.clone();
    }
    auto distribution = open_android_ndk(root.as_path(), host);
    if (distribution.is_err()) {
        return Err(rstd::into<ProjectError>(rstd::move(distribution).unwrap_err()));
    }
    if (selection.source.is_Directory()) {
        auto certified = certify_android_ndk(*distribution, environment);
        if (certified.is_err()) {
            return Err(rstd::into<ProjectError>(rstd::move(certified).unwrap_err()));
        }
    }
    auto android = resolve_android_toolchain(rstd::move(distribution).unwrap(),
                                             configuration.target.as_Android().target,
                                             configuration.standard_library_runtime);
    if (android.is_err()) {
        return Err(rstd::into<ProjectError>(rstd::move(android).unwrap_err()));
    }
    auto resolved = rstd::move(android).unwrap();
    auto compilers =
        select_android_compilers(rstd::move(resolved), configuration.toolchain, environment);
    if (compilers.is_err())
        return Err(rstd::into<ProjectError>(rstd::move(compilers).unwrap_err()));
    resolved   = rstd::move(compilers).unwrap();
    auto tools = resolved.tools.clone();
    return Ok(ConfiguredToolchainSelection {
        .tools       = rstd::move(tools),
        .android     = Some(rstd::move(resolved)),
        .host        = Some(rstd::move(host)),
        .android_sdk = rstd::move(lease),
    });
}

auto resolve_acquisition_platform(const config::BuildConfigurationRequest& configuration,
                                  const ResolvedProcessEnvironment&        environment)
    -> ProjectResult<AcquisitionPlatform> {
    auto selected = rstd_try(resolve_configured_toolchain(configuration, environment));
    auto target =
        selected.android.is_some()
            ? lito::resolve_clang_target(selected.tools,
                                         configuration.standard_library,
                                         rstd::addressof(selected.android->target.target_info),
                                         environment)
            : lito::resolve_clang_target(
                  selected.tools, configuration.standard_library, environment);
    if (target.is_err()) return Err(rstd::into<ProjectError>(rstd::move(target).unwrap_err()));
    auto resolved = rstd::move(target).unwrap();
    auto platform = Option<BuildPlatform> {};
    if (selected.android.is_some()) {
        platform               = Some(resolve_android_build_platform(
            *selected.host, resolved.target.info, selected.android->target));
        platform->sdk_version  = Some(selected.android->distribution.revision().text.clone());
        platform->sdk_identity = Some(String::make(selected.android->distribution.identity()));
    } else {
        auto host            = rstd_try(detect_host_info());
        auto explicit_target = resolved.target.source == CompileTargetSource::CompilerDefault
                                   ? Option<ref<str>> {}
                                   : Some(resolved.target.info.triple.as_str());
        auto selected_platform =
            resolve_build_platform(host, resolved.compiler_default, explicit_target, None());
        if (selected_platform.is_err()) {
            return Err(ProjectError::Platform(rstd::move(selected_platform).unwrap_err()));
        }
        platform = Some(rstd::move(selected_platform).unwrap());
    }
    if (selected.windows_sdk.is_some()) selected.windows_sdk->distribution.identify(*platform);
    return Ok(AcquisitionPlatform {
        .platform    = rstd::move(platform).unwrap(),
        .toolchain   = rstd::move(selected.tools),
        .android_sdk = rstd::move(selected.android_sdk),
        .windows_sdk = rstd::move(selected.windows_sdk),
    });
}

auto lto_is_enabled(const Option<lito::manifest::Lto>& value) noexcept -> bool {
    return value.is_some() && *value != lito::manifest::Lto::Off;
}

auto validate_linker_profile(const ClangToolchain&   toolchain,
                             const cpp::ProfileSpec& profile,
                             const BuildPlatform&    platform,
                             cpp::SourceLanguages    languages) -> ProjectResult<empty> {
    const auto& linker = toolchain.linker_identity();
    if (linker.family != LinkerFamily::GnuLd) return Ok(empty {});
    const auto& target = platform.effective_target;
    if (target.family != TargetFamily::Unix || target.platform == TargetPlatform::Macos ||
        target.triple.as_str() != toolchain.target()) {
        return Err(ProjectError::Message(rstd::format(
            "configured GNU ld is only supported for the host ELF target '{}'; effective target "
            "is '{}'",
            toolchain.target(),
            target.triple.as_str())));
    }
    const auto reject_lto = [&](ref<str>                           field,
                                const Option<lito::manifest::Lto>& value,
                                const Option<String>&              source) -> ProjectResult<empty> {
        if (! lto_is_enabled(value)) return Ok(empty {});
        return Err(ProjectError::Message(
            rstd::format("configured GNU ld does not support LLVM LTO '{}' selected for {} by {}",
                         cpp::cpp_lto_option(value),
                         field,
                         source.is_some() ? source->as_str() : profile.name.as_str())));
    };
    if (languages.c) {
        rstd_try(
            reject_lto("C compilation"_str, profile.c.common.codegen.lto, profile.c_sources.lto));
    }
    if (languages.cpp) {
        rstd_try(reject_lto(
            "C++ compilation"_str, profile.cpp.common.codegen.lto, profile.cpp_sources.lto));
    }
    return reject_lto("linking"_str, profile.link_lto, profile.link_lto_source);
}

struct ResolvedBuildContext {
    cpp::ParsedGlobalBuildOptions build_arguments;
    BuildPlatform                 platform;
};

auto resolve_build_context(cpp::ParsedGlobalBuildOptions build_arguments,
                           const ClangToolchain&         toolchain,
                           const BuildPlatform*          prepared_platform = nullptr)
    -> ProjectResult<ResolvedBuildContext> {
    auto cpp_target = cpp::explicit_cpp_target_options(build_arguments.cpp);
    auto c_target   = cpp::explicit_c_target_options(build_arguments.c);
    auto platform   = BuildPlatform {};
    if (prepared_platform != nullptr) {
        const auto reject_raw =
            [](ref<str>                          language,
               const cpp::ExplicitTargetOptions& options) -> ProjectResult<empty> {
            if (options.target.is_some()) {
                return Err(ProjectError::Message(
                    rstd::format("{} target '{}' from {} conflicts with typed config.build.target",
                                 language,
                                 options.target->value,
                                 options.target->source)));
            }
            if (options.sysroot.is_some()) {
                return Err(ProjectError::Message(
                    rstd::format("{} sysroot '{}' from {} conflicts with typed config.build.target",
                                 language,
                                 options.sysroot->value,
                                 options.sysroot->source)));
            }
            return Ok(empty {});
        };
        rstd_try(reject_raw("C++"_str, cpp_target));
        rstd_try(reject_raw("C"_str, c_target));
        platform = prepared_platform->clone();
    } else {
        auto host = rstd_try(detect_host_info());
        if (cpp_target.target.is_some() && cpp_target.target->value != toolchain.target()) {
            return Err(ProjectError::Message(rstd::format(
                "C++ target '{}' from {} conflicts with the toolchain compile target '{}'; "
                "configure toolchain.os and toolchain.arch instead",
                cpp_target.target->value,
                cpp_target.target->source,
                toolchain.target())));
        }
        const auto explicit_target =
            toolchain.compile_target().source != CompileTargetSource::CompilerDefault ||
            cpp_target.target.is_some();
        platform = rstd_try(resolve_build_platform(
            host,
            toolchain.compiler_default_target_info(),
            explicit_target ? Some(toolchain.target()) : Option<ref<str>> {},
            cpp_target.sysroot.is_some() ? Some(cpp_target.sysroot->value) : Option<ref<str>> {}));
    }
    if (c_target.target.is_some() &&
        c_target.target->value != platform.effective_target.triple.as_str()) {
        return Err(ProjectError::Message(rstd::format(
            "C build target '{}' from {} conflicts with the C++-owned effective target '{}'; "
            "configure the project target through build.options",
            c_target.target->value,
            c_target.target->source,
            platform.effective_target.triple.as_str())));
    }
    if (c_target.sysroot.is_some()) {
        auto expected =
            platform.sysroot.is_some() ? platform.sysroot->as_path().to_str() : Option<ref<str>> {};
        if (expected.is_none() || c_target.sysroot->value != *expected) {
            return Err(ProjectError::Message(rstd::format(
                "C sysroot '{}' from {} conflicts with the C++-owned effective sysroot '{}'",
                c_target.sysroot->value,
                c_target.sysroot->source,
                expected.is_some() ? *expected : "<none>"_str)));
        }
    }
    return Ok(ResolvedBuildContext {
        .build_arguments = rstd::move(build_arguments),
        .platform        = rstd::move(platform),
    });
}

auto host_configuration_request(const config::BuildConfigurationRequest& configuration)
    -> config::BuildConfigurationRequest {
    auto request                     = configuration.clone();
    request.target                   = config::BuildTargetRequest::Default();
    request.toolchain                = config::host_toolchain(rstd::move(request.toolchain));
    request.standard_library         = config::StandardLibrarySelection::Auto;
    request.standard_library_runtime = config::StandardLibraryRuntime::Dynamic;
    return request;
}

auto AcquisitionConditionProvider::ensure_host() -> ProjectResult<empty> {
    if (native.is_some()) return Ok(empty {});
    if (configuration.target.is_Default()) {
        native = Some(
            rstd_try(resolve_build_platform(platform.host, platform.compiler_default, None())));
    } else {
        auto request = host_configuration_request(configuration);
        auto host    = rstd_try(resolve_acquisition_platform(request, environment));
        native       = Some(rstd::move(host.platform));
    }
    return Ok(empty {});
}

auto AcquisitionConditionProvider::conditions() & -> lito::package::PackageConditionEnvironment {
    return {
        .target       = lito::package::make_target_condition_environment(platform),
        .host_state   = this,
        .resolve_host = [](void* raw) -> lito::package::PackageResult<lito::condition::Context> {
            auto& provider = *static_cast<AcquisitionConditionProvider*>(raw);
            auto  host     = provider.ensure_host();
            if (host.is_err())
                return Err(lito::package::PackageError::Configuration(
                    erase_error(rstd::move(host).unwrap_err())));
            return Ok(lito::package::make_target_condition_environment(*provider.native));
        },
    };
}

struct HostConditionBuild {
    cpp::BuildConfiguration configuration;
    ClangToolchain          toolchain;
    ResolvedBuildContext    context;
};

struct HostConditionProvider {
    const config::BuildConfigurationRequest* request;
    const cpp::ParsedGlobalBuildOptions*     target_arguments;
    const ResolvedProcessEnvironment*        environment;
    ref<str>                                 profile;
    Option<HostConditionBuild>               resolved;

    auto ensure() -> ProjectResult<empty> {
        if (resolved.is_some()) return Ok(empty {});
        auto configured = host_configuration_request(*request);
        auto projected =
            cpp::project_host_profile_options(*target_arguments, request->global_options.safety);
        configured.global_options = rstd::move(projected.sources);
        auto selected = rstd_try(resolve_configured_toolchain(configured, *environment));
        auto created  = ClangToolchain::create(
            selected.tools.clone(), configured.standard_library, *environment);
        if (created.is_err())
            return Err(rstd::into<ProjectError>(rstd::move(created).unwrap_err()));
        auto toolchain = rstd::move(created).unwrap();
        auto context = rstd_try(resolve_build_context(rstd::move(projected.arguments), toolchain));
        configured.toolchain = selected.tools.clone();
        auto configuration   = config::resolve_build_configuration(
            rstd::move(configured), toolchain.compile_target().standard_library);
        resolved = Some(HostConditionBuild {
            rstd::move(configuration),
            rstd::move(toolchain),
            rstd::move(context),
        });
        return Ok(empty {});
    }

    static auto resolve(void* raw) -> lito::package::PackageResult<lito::condition::Context> {
        auto& self  = *static_cast<HostConditionProvider*>(raw);
        auto  ready = self.ensure();
        if (ready.is_err())
            return Err(lito::package::PackageError::Configuration(
                erase_error(rstd::move(ready).unwrap_err())));
        const auto& build = *self.resolved;
        return Ok(lito::package::make_condition_environment(
            build.context.platform,
            self.profile,
            config::standard_library_name(build.configuration.standard_library),
            config::standard_library_runtime_name(build.configuration.standard_library_runtime)));
    }
};

auto prepare_project_profile(ResolvedProjectSession&                 session,
                             const cpp::BuildConfiguration&          configuration,
                             const lito::manifest::BuildProfileName& profile,
                             cpp::ProfileRole role = cpp::ProfileRole::Target)
    -> ProjectResult<empty> {
    if (session.prepared_profile.is_some()) return Ok(empty {});
    auto        effective = configuration.clone();
    const auto& standards = session.project.selection.standards;
    if (standards.cpp.is_some())
        effective.language_standard =
            String::make(lito::manifest::cpp_standard_name(*standards.cpp));
    effective.c_standard = standards.c;
    auto resolved        = rstd_try(cpp::make_profile_spec(effective,
                                                           session.project.selection.graph.profile,
                                                           profile,
                                                           rstd::move(session.build_arguments),
                                                           role));
    rstd_try(cpp::apply_build_platform(resolved, session.platform));
    session.prepared_profile = Some(rstd::move(resolved));
    return Ok(empty {});
}

auto resolve_project_metadata(ResolvedProjectSession         session,
                              const Option<WindowsSdkLease>& windows_sdk,
                              const cpp::BuildConfiguration& configuration,
                              const ClangToolchain&          toolchain,
                              const ProjectBuildInputs&      inputs,
                              ref<rstd::path::Path>          requested_output,
                              const Option<PathBuf>&         cmake_find_install_prefix,
                              const BuildOutputLock*         inherited_output_lock)
    -> ProjectResult<ResolvedProjectMetadata> {
    const auto& environment = inputs.resolver.environment();
    rstd_try(prepare_project_profile(session, configuration, inputs.profile));
    auto external_sources       = rstd::move(session.project.external_sources);
    auto cmake_build_overrides  = rstd::move(session.project.cmake_build_overrides);
    auto project                = rstd::move(session.project.selection);
    auto resolved_configuration = configuration.clone();
    if (project.standards.cpp.is_some()) {
        resolved_configuration.language_standard =
            String::make(lito::manifest::cpp_standard_name(*project.standards.cpp));
    }
    resolved_configuration.c_standard    = project.standards.c;
    resolved_configuration.toolchain.cc  = PathBuf::from(toolchain.cc_path());
    resolved_configuration.toolchain.cxx = PathBuf::from(toolchain.cxx_path());
    resolved_configuration.toolchain.ld  = PathBuf::from(toolchain.ld_path());
    resolved_configuration.toolchain.ar  = PathBuf::from(toolchain.ar_path());
    auto resolved_profile                = rstd::move(session.prepared_profile).unwrap();
    if (windows_sdk.is_some()) windows_sdk->distribution.apply(resolved_profile);
    const auto& target = session.platform.effective_target;
    if (resolved_configuration.standard_library == lito::config::StandardLibrary::Msvc &&
        ! target.is_msvc()) {
        return Err(ProjectError::Message(rstd::format(
            "standard library 'msvc' requires a Windows MSVC target; effective target is '{}'",
            target.triple.as_str())));
    }
    if (resolved_configuration.standard_library == lito::config::StandardLibrary::Libstdcxx &&
        target.is_msvc()) {
        return Err(ProjectError::Message(rstd::format(
            "standard library 'libstdc++' is not supported for Windows MSVC target '{}'",
            target.triple.as_str())));
    }
    if (target.platform == TargetPlatform::Android &&
        resolved_configuration.standard_library != lito::config::StandardLibrary::Libcxx) {
        return Err(ProjectError::Message(
            rstd::format("Android target '{}' only supports standard library 'libc++'",
                         target.triple.as_str())));
    }
    if (target.platform != TargetPlatform::Android &&
        resolved_configuration.standard_library_runtime ==
            lito::config::StandardLibraryRuntime::Static) {
        return Err(ProjectError::Message(
            rstd::format("static standard-library runtime is not supported for target '{}'",
                         target.triple.as_str())));
    }
    auto normalize_microsoft_runtime =
        [&target](lito::compiler::CommonCompileOptions& options) -> ProjectResult<empty> {
        if (! target.is_msvc()) {
            if (options.microsoft_runtime_library.is_some()) {
                return Err(ProjectError::Message(rstd::format(
                    "-fms-runtime-lib requires a Windows MSVC target; effective target is '{}'",
                    target.triple.as_str())));
            }
            return Ok(empty {});
        }
        if (options.microsoft_runtime_library.is_none()) {
            options.microsoft_runtime_library =
                Some(lito::compiler::MicrosoftRuntimeLibrary::Dynamic);
        }
        if (! lito::compiler::microsoft_runtime_library_is_dynamic(
                *options.microsoft_runtime_library)) {
            return Err(ProjectError::Message(rstd::format(
                "Microsoft runtime '{}' requires static standard-library runtime support, which "
                "is not supported yet; toolchain.stdlib-runtime is 'dynamic'",
                lito::compiler::microsoft_runtime_library_name(
                    *options.microsoft_runtime_library))));
        }
        return Ok(empty {});
    };
    rstd_try(normalize_microsoft_runtime(resolved_profile.c.common));
    rstd_try(normalize_microsoft_runtime(resolved_profile.cpp.common));
    if (resolved_profile.c.common.microsoft_runtime_library !=
        resolved_profile.cpp.common.microsoft_runtime_library) {
        return Err(ProjectError::Message(
            "C and C++ compilation selected different Microsoft runtime libraries"_Str));
    }
    auto global_cache_directory =
        inherited_output_lock != nullptr
            ? as<Clone>(inherited_output_lock->global_cache_directory()).clone()
            : session.build_cache.resolve_directory().ok();
    auto layout = BuildLayout::create(project.graph.root_directory.as_path(),
                                      requested_output,
                                      resolved_profile.name.as_str(),
                                      session.platform.output_key.as_str(),
                                      inherited_output_lock,
                                      rstd::move(global_cache_directory));
    if (layout.is_err()) {
        return Err(rstd::into<ProjectError>(rstd::move(layout).unwrap_err()));
    }
    if (project.standards.cpp.is_some()) {
        auto prepared_support = toolchain.prepare_target_cxx_support(
            resolved_profile.cpp, layout->generated_root().as_path());
        if (prepared_support.is_err()) {
            return Err(rstd::into<ProjectError>(rstd::move(prepared_support).unwrap_err()));
        }
        auto standard_library =
            toolchain.resolve_standard_library(resolved_profile.cpp,
                                               session.platform.effective_target,
                                               resolved_profile.linker_options);
        if (standard_library.is_err()) {
            return Err(rstd::into<ProjectError>(rstd::move(standard_library).unwrap_err()));
        }
        resolved_profile.cpp.abi.resolved_standard_library =
            Some(rstd::move(standard_library).unwrap());
    }
    for (auto& package : project.graph.packages) {
        auto selected = false;
        for (const auto& name : project.selected_package_names) {
            if (name == package.manifest.name.as_str()) selected = true;
        }
        if (! selected) continue;
        for (auto& target : package.manifest.targets) {
            auto id = lito::package::PackageTargetId {
                .package = package.manifest.name.clone(),
                .kind    = lito::manifest::package_target_kind(target),
                .name    = String::make(lito::manifest::package_target_name(target)),
            };
            auto target_selected = false;
            for (const auto& selected_target : project.effective_targets) {
                if (selected_target == id) target_selected = true;
            }
            if (! target_selected) {
                auto& source = lito::manifest::package_target_source(target);
                source.source_groups.clear();
                source.conditions.clear();
            }
        }
        auto has_library = false;
        for (const auto& target : package.manifest.targets) {
            if (target.is_Library()) has_library = true;
        }
        auto resolved = cpp::apply_package_configuration(
            package, resolved_configuration, resolved_profile, session.platform, has_library);
        if (resolved.is_err()) {
            return Err(rstd::into<ProjectError>(rstd::move(resolved).unwrap_err()));
        }
    }
    const auto languages = cpp::selected_source_languages(project.graph, project.effective_targets);
    rstd_try(validate_linker_profile(toolchain, resolved_profile, session.platform, languages));
    rstd_try(emit_build_setup_report(inputs.setup_reporter,
                                     configuration.toolchain,
                                     toolchain,
                                     configuration.global_options,
                                     languages,
                                     resolved_configuration.standard_library_runtime,
                                     resolved_profile,
                                     session.platform,
                                     project.graph,
                                     project.selected_package_names));
    auto prepared_external_sources =
        prepare_external_dependency_sources(project.graph,
                                            project.selected_package_names,
                                            rstd::move(external_sources),
                                            cmake_build_overrides,
                                            inputs.resolver,
                                            environment,
                                            inputs.jobs,
                                            observer_value(inputs.observer));
    if (prepared_external_sources.is_err()) {
        return Err(rstd::into<ProjectError>(rstd::move(prepared_external_sources).unwrap_err()));
    }
    auto external_usage    = rstd_try(resolve_external_usage_catalog(project.graph,
                                                                     project.selected_package_names,
                                                                     *prepared_external_sources,
                                                                     inputs.cargo,
                                                                     *inputs.pkg_config,
                                                                     inputs.cmake,
                                                                     resolved_configuration,
                                                                     resolved_profile,
                                                                     toolchain.linker_identity(),
                                                                     *layout,
                                                                     session.platform,
                                                                     inputs.resolver,
                                                                     environment,
                                                                     inputs.jobs,
                                                                     inputs.observer,
                                                                     inputs.sources,
                                                                     session.android_cmake,
                                                                     cmake_find_install_prefix));
    auto assets            = rstd::move(external_usage.assets);
    auto provenance        = rstd::move(external_usage.provenance);
    auto npm_sources       = rstd_try(npm::prepare_roots(
        project.graph, project.selected_package_names, inputs.resolver, inputs.sources));
    auto registry_prefixes = Vec<cpp::RegistryPrefixName>::make();
    if (inputs.registries != nullptr) {
        for (const auto& registry : *inputs.registries->registries()) {
            registry_prefixes.push(cpp::RegistryPrefixName {
                .identity = ref<lito::registry::RegistryId>::from_raw_parts(&registry.identity),
                .name     = registry.effective_prefix_map_name(),
            });
        }
    }
    auto metadata = cpp::adapt_package_graph_metadata(rstd::move(project.graph),
                                                      project.selected_package_names,
                                                      project.selected_targets,
                                                      project.effective_targets,
                                                      resolved_configuration,
                                                      rstd::move(resolved_profile),
                                                      session.platform,
                                                      rstd::move(external_usage.usage),
                                                      rstd::move(external_usage.sources),
                                                      toolchain.argument_parser(),
                                                      project.documentation_targets.as_slice(),
                                                      project.host_tool_targets.as_slice(),
                                                      registry_prefixes.as_slice());
    if (metadata.is_err()) {
        return Err(rstd::into<ProjectError>(rstd::move(metadata).unwrap_err()));
    }
    metadata->npm_sources         = rstd::move(npm_sources);
    metadata->unavailable_targets = rstd::move(project.unavailable_targets);
    metadata->target_triple       = session.platform.effective_target.triple.clone();
    return Ok(ResolvedProjectMetadata {
        .platform                   = rstd::move(session.platform),
        .layout                     = rstd::move(layout).unwrap(),
        .metadata                   = rstd::move(metadata).unwrap(),
        .external_assets            = rstd::move(assets),
        .external_source_provenance = rstd::move(provenance),
    });
}

auto prepare_resolved_build_project(ResolvedBuildProject      project,
                                    const ProjectBuildInputs& inputs,
                                    ref<rstd::path::Path>     requested_output,
                                    const Option<PathBuf>&    cmake_find_install_prefix,
                                    const BuildOutputLock*    inherited_output_lock)
    -> ProjectResult<PreparedBuildProject> {
    auto&       session               = project.session;
    auto&       plugin_host           = project.plugin_host;
    auto&       toolchain             = project.toolchain;
    const auto& configuration         = project.configuration;
    auto        host_placements       = rstd::move(session.host_placements);
    auto        documentation_targets = Vec<lito::package::PackageTargetId>::make();
    for (const auto& target : session.project.selection.documentation_targets)
        documentation_targets.push(target.clone());
    auto metadata = resolve_project_metadata(rstd::move(session),
                                             project.windows_sdk,
                                             configuration,
                                             toolchain,
                                             inputs,
                                             requested_output,
                                             cmake_find_install_prefix,
                                             inherited_output_lock);
    if (metadata.is_err()) return Err(rstd::move(metadata).unwrap_err());
    auto resolved                    = rstd::move(metadata).unwrap();
    auto aggregate_requests          = rstd_try(proc_macro_aggregate_requests(resolved.metadata));
    auto local_aggregate_requests    = Vec<ProcMacroAggregateRequest>::make();
    auto isolated_aggregate_requests = Vec<ProcMacroAggregateRequest>::make();
    for (auto& aggregate : aggregate_requests) {
        auto local = true;
        for (const auto& provider : aggregate.providers) {
            auto found = false;
            for (const auto& target : resolved.metadata.targets)
                if (target.id.package == provider.package &&
                    target.artifact_kind == cpp::ArtifactKind::ProcMacroProvider)
                    found = true;
            if (! found) local = false;
        }
        if (local)
            local_aggregate_requests.push(rstd::move(aggregate));
        else
            isolated_aggregate_requests.push(rstd::move(aggregate));
    }
    auto prepared_host = Option<Box<PreparedBuildProject>> {};
    if (plugin_host.is_some()) {
        auto host                  = rstd::move(plugin_host).unwrap();
        auto host_output           = PathBuf::from(resolved.layout.output())
                                         .join(PathBuf::from("plugin-host"_str).as_path());
        auto host_inputs           = inputs;
        host_inputs.setup_reporter = None();
        lito::dependency::PkgConfigProviderConfig native_pkg_config;
        if (resolved.platform.cross) {
            native_pkg_config.executable = lito::tools::ToolSpec {}.pkg_config;
            host_inputs.pkg_config =
                ref<lito::dependency::PkgConfigProviderConfig>::from_raw_parts(&native_pkg_config);
        }
        auto prepared = prepare_resolved_build_project(rstd::move(*host),
                                                       host_inputs,
                                                       host_output.as_path(),
                                                       None(),
                                                       resolved.layout.output_lock());
        if (prepared.is_err()) return Err(rstd::move(prepared).unwrap_err());
        for (auto& aggregate : isolated_aggregate_requests)
            add_proc_macro_request(prepared->proc_macro_aggregates, rstd::move(aggregate));
        prepared_host = Some(Box<PreparedBuildProject>::make(rstd::move(prepared).unwrap()));
    }
    return Ok(PreparedBuildProject {
        .conditions                 = rstd::move(project.conditions),
        .toolchain                  = rstd::move(toolchain),
        .configuration              = rstd::move(project.configuration),
        .platform                   = rstd::move(resolved.platform),
        .layout                     = rstd::move(resolved.layout),
        .metadata                   = rstd::move(resolved.metadata),
        .documentation_targets      = rstd::move(documentation_targets),
        .external_assets            = rstd::move(resolved.external_assets),
        .external_source_provenance = rstd::move(resolved.external_source_provenance),
        .target_runtimes            = rstd::move(project.target_runtimes),
        .target_stripper            = rstd::move(project.target_stripper),
        .android_sdk                = rstd::move(project.android_sdk),
        .windows_sdk                = rstd::move(project.windows_sdk),
        .plugin_host                = rstd::move(prepared_host),
        .proc_macro_aggregates      = rstd::move(local_aggregate_requests),
        .host_placements            = rstd::move(host_placements),
    });
}

struct PreparedProjectEnvironment {
    cpp::BuildConfiguration        configuration;
    ClangToolchain                 toolchain;
    ResolvedBuildContext           context;
    Option<AndroidCmakeProjection> cmake_projection;
    Vec<BuiltTargetRuntime>        target_runtimes;
    Option<PathBuf>                target_stripper;
    Option<AndroidNdkLease>        android_sdk;
    Option<WindowsSdkLease>        windows_sdk;
};

auto prepare_project_environment(const config::BuildConfigurationRequest& configuration,
                                 const ResolvedProcessEnvironment&        environment)
    -> ProjectResult<PreparedProjectEnvironment> {
    auto selected        = rstd_try(resolve_configured_toolchain(configuration, environment));
    auto target_runtimes = Vec<BuiltTargetRuntime>::make();
    auto target_stripper = Option<PathBuf> {};
    if (selected.android.is_some() && selected.android->shared_runtime.is_some()) {
        target_runtimes.push(BuiltTargetRuntime {
            .name     = selected.android->shared_runtime->name.clone(),
            .path     = selected.android->shared_runtime->path.clone(),
            .identity = selected.android->shared_runtime->identity.clone(),
        });
    }
    if (selected.android.is_some()) {
        target_stripper = Some(selected.android->distribution.paths().strip.clone());
    }
    auto created = selected.android.is_some()
                       ? ClangToolchain::create_for_target(selected.tools.clone(),
                                                           configuration.standard_library,
                                                           selected.android->target.target_info,
                                                           environment)
                       : ClangToolchain::create(
                             selected.tools.clone(), configuration.standard_library, environment);
    if (created.is_err()) {
        return Err(rstd::into<ProjectError>(rstd::move(created).unwrap_err()));
    }
    auto       toolchain   = rstd::move(created).unwrap();
    const auto wasm_target = toolchain.target_info().architecture == Architecture::Wasm32 ||
                             toolchain.target_info().architecture == Architecture::Wasm64;
    if (configuration.toolchain.wasm.is_some() && ! wasm_target) {
        return Err(ProjectError::Message(
            rstd::format("toolchain.wasm requires a WebAssembly target, got '{}'",
                         toolchain.target_info().triple.as_str())));
    }
    auto arguments        = rstd_try(cpp::parse_build_arguments(
        configuration.global_options,
        toolchain.argument_parser(),
        lito::artifact::product_format(lito::artifact::ProductKind::Executable,
                                       toolchain.target_info())));
    auto platform         = Option<BuildPlatform> {};
    auto cmake_projection = Option<AndroidCmakeProjection> {};
    if (selected.android.is_some()) {
        auto& android = *selected.android;
        auto  resolved =
            resolve_android_build_platform(*selected.host, toolchain.target_info(), android.target);
        resolved.sdk_version  = Some(android.distribution.revision().text.clone());
        resolved.sdk_identity = Some(String::make(android.distribution.identity()));
        platform              = Some(rstd::move(resolved));
        cmake_projection      = Some(android.cmake.clone());
    }
    auto context = resolve_build_context(rstd::move(arguments),
                                         toolchain,
                                         platform.is_some() ? rstd::addressof(*platform) : nullptr);
    if (context.is_err()) return Err(rstd::move(context).unwrap_err());
    if (selected.windows_sdk.is_some())
        selected.windows_sdk->distribution.identify(context->platform);
    auto resolved_request       = configuration.clone();
    resolved_request.toolchain  = selected.tools.clone();
    auto resolved_configuration = config::resolve_build_configuration(
        rstd::move(resolved_request), toolchain.compile_target().standard_library);
    return Ok(PreparedProjectEnvironment { rstd::move(resolved_configuration),
                                           rstd::move(toolchain),
                                           rstd::move(context).unwrap(),
                                           rstd::move(cmake_projection),
                                           rstd::move(target_runtimes),
                                           rstd::move(target_stripper),
                                           rstd::move(selected.android_sdk),
                                           rstd::move(selected.windows_sdk) });
}

auto project_condition_environment(const PreparedProjectEnvironment&       prepared,
                                   const lito::manifest::BuildProfileName& profile,
                                   HostConditionProvider&                  host)
    -> lito::package::PackageConditionEnvironment {
    return {
        .target = lito::package::make_condition_environment(
            prepared.context.platform,
            profile.as_str(),
            config::standard_library_name(prepared.configuration.standard_library),
            config::standard_library_runtime_name(prepared.configuration.standard_library_runtime)),
        .host_state   = rstd::addressof(host),
        .resolve_host = HostConditionProvider::resolve,
    };
}

auto artifact_processor(const config::BuildConfigurationRequest& configuration)
    -> Option<ref<str>> {
    const auto& wasm = configuration.toolchain.wasm;
    return wasm.is_some() && wasm->processor.is_some() ? Some(wasm->processor->as_str())
                                                       : Option<ref<str>> {};
}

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
    -> ProjectResult<ProjectResolution> {
    auto prepared = rstd_try(prepare_project_environment(configuration, environment));
    auto host     = HostConditionProvider {
        .request          = rstd::addressof(configuration),
        .target_arguments = rstd::addressof(prepared.context.build_arguments),
        .environment      = rstd::addressof(environment),
        .profile          = profile.as_str(),
    };
    auto conditions = project_condition_environment(prepared, profile, host);
    auto project    = rstd_try(resolve_project(
        ProjectResolutionRequest {
            .selection = selection,
            .purpose   = purpose,
            .sources   = sources,
            .lock      = lock,
            .locked    = locked,
            .platform  = Some(ProjectPlatformSelection { prepared.context.platform.effective_target,
                                                         conditions,
                                                         artifact_processor(configuration) }),
            .observer  = observer_value(observer),
            .registries = registries,
        },
        resolver));
    auto resolved_profile =
        lito::manifest::resolve_build_profile(project.selection.graph.profile, profile);
    if (resolved_profile.is_err())
        return Err(ProjectError::Profile(rstd::move(resolved_profile).unwrap_err()));
    return Ok(rstd::move(project));
}

auto RecipeSelector::apply(lito::package::ResolvedPackageSelection&          resolved,
                           const TargetInfo*                                 target,
                           Option<ref<str>>                                  processor,
                           const lito::package::PackageConditionEnvironment* conditions)
    -> ProjectResult<empty> {
    selected = rstd_try(load(context, resolved));
    if (selected.is_some()) {
        resolved = rstd_try(lito::package::select_resolved_packages(rstd::move(resolved.graph),
                                                                    selected->packages,
                                                                    selected->purpose,
                                                                    target,
                                                                    processor,
                                                                    conditions));
    }
    return Ok(empty {});
}

auto resolve_build_project(const ProjectBuildInputs&                 inputs,
                           lito::package::PackageSelectionPurpose    purpose,
                           Option<lito::workspace::WorkspaceCatalog> workspace,
                           lito::registry::RegistryGraphProvider     registry,
                           RecipeSelector* recipe) -> ProjectResult<ResolvedBuildProject> {
    const auto& environment = inputs.resolver.environment();
    const auto& profile     = inputs.profile;
    auto        prepared = rstd_try(prepare_project_environment(inputs.configuration, environment));
    auto        host_conditions = HostConditionProvider {
        .request          = rstd::addressof(inputs.configuration),
        .target_arguments = rstd::addressof(prepared.context.build_arguments),
        .environment      = rstd::addressof(environment),
        .profile          = profile.as_str(),
    };
    auto conditions = project_condition_environment(prepared, profile, host_conditions);
    auto project    = rstd_try(resolve_project(
        ProjectResolutionRequest {
            .selection = inputs.selection,
            .purpose   = purpose,
            .sources   = inputs.sources,
            .lock      = inputs.lock,
            .locked    = inputs.locked,
            .platform = Some(ProjectPlatformSelection { prepared.context.platform.effective_target,
                                                        conditions,
                                                        artifact_processor(inputs.configuration) }),
            .jobs     = inputs.jobs,
            .observer = observer_value(inputs.observer),
            .workspace  = rstd::move(workspace),
            .registries = inputs.registries,
            .registry   = registry,
        },
        inputs.resolver,
        inputs.overrides,
        recipe));
    if (! project.selection.host_package_names.is_empty()) {
        conditions.host =
            rstd_try(HostConditionProvider::resolve(rstd::addressof(host_conditions)));
    }
    auto session = ResolvedProjectSession {
        .project         = rstd::move(project),
        .build_cache     = inputs.registries != nullptr ? inputs.registries->build_cache().clone()
                                                        : config::UserBuildCacheConfig {},
        .build_arguments = rstd::move(prepared.context.build_arguments),
        .platform        = rstd::move(prepared.context.platform),
        .android_cmake   = rstd::move(prepared.cmake_projection),
    };
    auto plugin_host = Option<Box<ResolvedBuildProject>> {};
    if (! session.project.selection.host_package_names.is_empty()) {
        auto& context      = host_conditions.resolved->context;
        auto  host_session = ResolvedProjectSession {
            .project     = rstd_try(session.project.for_host(context.platform.effective_target)),
            .build_cache = session.build_cache.clone(),
            .build_arguments = rstd::move(context.build_arguments),
            .platform        = rstd::move(context.platform),
        };
        rstd_try(prepare_project_profile(session, prepared.configuration, profile));
        rstd_try(prepare_project_profile(host_session,
                                         host_conditions.resolved->configuration,
                                         profile,
                                         cpp::ProfileRole::Host));
        auto        difference      = Option<ref<str>> {};
        const auto& target_platform = session.platform;
        const auto& host_platform   = host_session.platform;
        if (target_platform.cross ||
            target_platform.effective_target.triple != host_platform.effective_target.triple ||
            target_platform.sdk_identity != host_platform.sdk_identity ||
            target_platform.sysroot.is_some() != host_platform.sysroot.is_some() ||
            (target_platform.sysroot.is_some() &&
             target_platform.sysroot->as_path() != host_platform.sysroot->as_path()))
            difference = Some("host and target platforms differ"_str);
        else if (prepared.toolchain.compiler_identity().build_identity !=
                     host_conditions.resolved->toolchain.compiler_identity().build_identity ||
                 prepared.toolchain.linker_identity().build_identity !=
                     host_conditions.resolved->toolchain.linker_identity().build_identity ||
                 prepared.toolchain.cxx_path() != host_conditions.resolved->toolchain.cxx_path() ||
                 prepared.toolchain.cc_path() != host_conditions.resolved->toolchain.cc_path() ||
                 prepared.toolchain.ar_path() != host_conditions.resolved->toolchain.ar_path())
            difference = Some("host and target toolchains differ"_str);
        else if (prepared.configuration.standard_library_runtime !=
                 host_conditions.resolved->configuration.standard_library_runtime)
            difference = Some("host and target standard library runtimes differ"_str);
        else {
            auto profile_difference = cpp::check_build_environment(*session.prepared_profile,
                                                                   *host_session.prepared_profile);
            if (profile_difference.is_some()) {
                switch (*profile_difference) {
                case cpp::BuildEnvironmentDifference::COptions:
                    difference = Some("host and target C options differ"_str);
                    break;
                case cpp::BuildEnvironmentDifference::CppOptions:
                    difference = Some("host and target C++ options differ"_str);
                    break;
                case cpp::BuildEnvironmentDifference::Profile:
                    difference = Some("host and target profiles differ"_str);
                    break;
                case cpp::BuildEnvironmentDifference::Link:
                    difference = Some("host and target link options differ"_str);
                    break;
                }
            }
        }
        auto placements = lito::package::merge_host_build_selection(
            session.project.selection,
            host_session.project.selection,
            difference,
            cpp::compiler_extension_environment_difference(*session.prepared_profile));
        if (placements.is_err())
            return Err(rstd::into<ProjectError>(rstd::move(placements).unwrap_err()));
        session.host_placements = rstd::move(placements).unwrap();
        if (! host_session.project.selection.selected_targets.is_empty()) {
            plugin_host = Some(Box<ResolvedBuildProject>::make(ResolvedBuildProject {
                .configuration = rstd::move(host_conditions.resolved->configuration),
                .toolchain     = rstd::move(host_conditions.resolved->toolchain),
                .session       = rstd::move(host_session),
                .conditions    = { .target = conditions.host.clone() },
            }));
        }
    }
    conditions.host_state   = nullptr;
    conditions.resolve_host = nullptr;
    return Ok(ResolvedBuildProject {
        .configuration   = rstd::move(prepared.configuration),
        .toolchain       = rstd::move(prepared.toolchain),
        .session         = rstd::move(session),
        .conditions      = rstd::move(conditions),
        .target_runtimes = rstd::move(prepared.target_runtimes),
        .target_stripper = rstd::move(prepared.target_stripper),
        .android_sdk     = rstd::move(prepared.android_sdk),
        .windows_sdk     = rstd::move(prepared.windows_sdk),
        .plugin_host     = rstd::move(plugin_host),
    });
}

auto prepare_build_project(const ProjectBuildInputs&                 inputs,
                           lito::package::PackageSelectionPurpose    purpose,
                           ref<rstd::path::Path>                     requested_output,
                           Option<lito::workspace::WorkspaceCatalog> workspace,
                           Option<ResolvedBuildProject>              resolved,
                           const BuildOutputLock*                    inherited_output_lock)
    -> ProjectResult<PreparedBuildProject> {
    auto project = resolved.is_some()
                       ? rstd::move(resolved).unwrap()
                       : rstd_try(resolve_build_project(inputs, purpose, rstd::move(workspace)));
    return prepare_resolved_build_project(
        rstd::move(project), inputs, requested_output, None(), inherited_output_lock);
}

auto update_project_dependencies(ref<rstd::path::Path>                    root,
                                 const ProcessEnvironmentSpec&            environment_spec,
                                 const lito::tools::ToolSpec&             tools,
                                 const lito::lock::LockConfig&            lock,
                                 const lito::source::PackageSourceConfig& sources,
                                 const Option<BuildEventSink>&            observer,
                                 const Option<lito::tools::HostToolResolutionSink>& tool_reporter,
                                 const lito::config::LitoBootstrapConfig*           registries)
    -> ProjectResult<lito::lock::LockStatus> {
    if (root.is_empty()) {
        return Err(ProjectError::Message("update directory is required"_Str));
    }
    auto selection = lito::package::PackageSelection {
        .root = PathBuf::from(root),
    };
    auto environment   = rstd_try(ResolvedProcessEnvironment::resolve(environment_spec));
    auto tool_resolver = lito::tools::ToolResolver(environment, tools.clone(), tool_reporter);
    auto jobs          = usize(1);
    auto available     = rstd::thread::available_parallelism();
    if (available.is_ok()) jobs = available->get();
    auto resolved = rstd_try(resolve_project(
        ProjectResolutionRequest {
            .selection       = selection,
            .purpose         = lito::package::PackageSelectionPurpose::Sources,
            .sources         = sources,
            .lock            = lock,
            .jobs            = jobs,
            .observer        = observer_value(observer),
            .registries      = registries,
            .git             = lito::source::GitResolutionMode::Refresh,
            .invalid_lock    = lito::lock::InvalidLockPolicy::Replace,
            .registry_policy = { .index = lito::registry::RegistryIndexUpdatePolicy::Refresh,
                                 .lock  = lito::lock::RegistryLockPolicy::Ignore,
                                 .refresh_on_incompatibility = false },
        },
        tool_resolver));
    return Ok(resolved.lock);
}

} // namespace lito
