module;
#include <rstd/enum.hpp>
#include <rstd/macro.hpp>

module lito.driver;

import rstd;
import lito.tools;
import lito.core;
import lito.cpp;
import :build;
import :build.event;
import :build.request;
import :config.registry;
import :build.artifact;
import :build.artifact.processor;
import :build.documentation;
import :build.result;
import :build.error;
import :build.layout;
import :build.layout.error;
import :build.discovery;
import :build.discovery.package;
import :build.host_tool;
import :build.host_tool.error;
import :build.script.error;
import :build.generated.error;
import :build.compile;
import :build.compile.plan;
import :build.compile.database;
import :build.action_graph.native;
import :build.profiling;
import :build.project;
import :package.module_catalog;
import :build.plugin;
import :build.safety;
import :build.proc_macro;
import :cache.error;
import :cache.global;
import :project.error;
import lito.toolchain.common;
import :project;
import lito.toolchain;
import :cache;
import :build.script;
import :build.resource;
import lito.frontend;
import :build.frontend;
import :build.frontend.observer;
import lito.system;
import :build.compile.test;
import :build.compile.units;
import :build.compile.standard_library;

using namespace rstd::prelude;
using namespace lito::system;
using namespace rstd::literals;

namespace lito
{

auto emit_attribute_warnings(const cpp::PackageSpec&            package,
                             const Vec<cpp::PreparedUnit>&      units,
                             const Vec<cpp::ScanResult>&        scans,
                             const ResolvedCompilerPluginUsage* build_plugin) -> void {
    for (const auto& scan : scans) {
        if (scan.unit >= units.len()) continue;
        const auto& unit   = units[scan.unit].unit;
        auto        target = cpp::project_target(unit);
        if (target.is_none() || unit.context == nullptr) continue;
        const auto& spec   = package.targets[*target];
        auto        scopes = Vec<String>::make();
        for (const auto& dependency : spec.plugin_dependencies)
            scopes.push(dependency.package.clone());
        if (! spec.proc_macro_dependencies.is_empty() && scan.language.is_Cpp())
            scopes.push("pmacro"_Str);
        const auto& context = *unit.context;
        if (build_plugin != nullptr && scan.language.is_Cpp() && context.allows_build_plugin())
            scopes.push(build_plugin->name.clone());
        const auto& diagnostics = context.language.is_C()
                                      ? context.language.as_C().options.diagnostics
                                  : scan.language.is_C() && context.c_source.is_some()
                                      ? context.c_source->options.diagnostics
                                      : context.language.as_Cpp().options.diagnostics;
        for (const auto& warning :
             toolchain::clang_attribute_warnings(cpp::scan_common(scan).attribute_uses.as_slice(),
                                                 scopes.as_slice(),
                                                 diagnostics)) {
            rstd::io::eprintln("lito: {}", warning.as_str());
        }
    }
}

auto emit(const BuildRequest&   request,
          BuildEventKind        kind,
          ref<str>              target,
          ref<rstd::path::Path> path,
          ref<str>              detail = ""_str) noexcept -> void {
    if (request.observer.is_none()) return;
    const auto& observer = *request.observer;
    if (observer.notify == nullptr) return;
    observer.notify(observer.context,
                    BuildEvent { .kind = kind, .target = target, .path = path, .detail = detail });
}

class BuildCacheMaintenance {
    const BuildRequest&                  request_;
    PathBuf                              directory_;
    u64                                  max_size_bytes_ {};
    Option<SharedCachePublicationMarker> publication_;

public:
    explicit BuildCacheMaintenance(const BuildRequest& request): request_(request) {}

    auto track(ref<rstd::path::Path> directory, u64 max_size_bytes)
        -> SharedCachePublicationMarker {
        if (publication_.is_none()) {
            directory_      = PathBuf::from(directory);
            max_size_bytes_ = max_size_bytes;
            publication_    = Some(SharedCachePublicationMarker::make());
        }
        return publication_->clone();
    }

    ~BuildCacheMaintenance() {
        // The build owns this scope and joins its workers before returning here.
        if (publication_.is_none() || (*publication_)->get().is_none()) return;
        auto directory = directory_.as_path();
        auto result    = GlobalCompileCache(directory_.clone()).maintain(max_size_bytes_);
        if (result.is_err()) {
            auto detail = rstd::format("maintenance failed: {}", result.unwrap_err());
            emit(request_, BuildEventKind::SharedCache, "prune"_str, directory, detail.as_str());
        } else if (result->entries != u64 {} || result->busy != u64 {}) {
            auto detail = rstd::format("removed {} entries ({} bytes), {} busy",
                                       result->entries,
                                       result->bytes,
                                       result->busy);
            emit(request_, BuildEventKind::SharedCache, "prune"_str, directory, detail.as_str());
        }
    }
};

auto build_archive_target(const BuildRequest&                        request,
                          const BuildLayout&                         layout,
                          const ClangToolchain&                      toolchain,
                          ArchiveCacheSession&                       cache,
                          const cpp::TargetSpec&                     target,
                          const Vec<cpp::PreparedUnit>&              units,
                          const Vec<cpp::UnitId>&                    target_units,
                          const Vec<Option<CachedArtifactIdentity>>& object_identities,
                          BuildTimingReport& timing) -> BuildResult<PathBuf> {
    auto archive = target.attachment.is_some()
                       ? layout.attachment_archive(*target.attachment, target.archive_stem.as_str())
                       : layout.archive(target.id, target.artifact_name.as_str());
    auto objects = Vec<PathBuf>::with_capacity(target_units.len());
    auto inputs  = Vec<CachedArtifactIdentity>::with_capacity(target_units.len());
    for (auto unit : target_units) {
        objects.push(units[unit].unit.object.clone());
        if (unit >= object_identities.len() || object_identities[unit].is_none()) {
            return Err(BuildError::Message(
                rstd::format("archive input '{}' has no compiled object identity",
                             units[unit].unit.object.as_path())));
        }
        inputs.push(object_identities[unit]->clone());
    }
    auto identity   = lito::package::package_target_id_text(target.id);
    auto invocation = toolchain.prepare_archive(archive.as_path(), objects, target.root.as_path());
    if (invocation.is_err()) {
        return Err(rstd::into<BuildError>(rstd::move(invocation).unwrap_err()));
    }
    auto decision = cache.evaluate(
        identity.as_str(), layout.cache_archive(target.id).as_path(), *invocation, inputs);
    if (decision.is_err()) {
        return Err(rstd::into<BuildError>(rstd::move(decision).unwrap_err()));
    }
    if (decision->current()) {
        emit(request, BuildEventKind::ArchiveReuse, identity.as_str(), archive.as_path());
        return Ok(rstd::move(archive));
    }
    auto begun = cache.begin_archive(*decision);
    if (begun.is_err()) {
        return Err(rstd::into<BuildError>(rstd::move(begun).unwrap_err()));
    }
    emit(request, BuildEventKind::Archive, identity.as_str(), archive.as_path());
    auto archived = toolchain.execute_archive(*invocation);
    if (archived.is_err()) {
        return Err(rstd::into<BuildError>(rstd::move(archived).unwrap_err()));
    }
    timing.record(BuildOperation::Archive, *archived);
    auto committed = cache.commit_success(*decision);
    if (committed.is_err()) {
        return Err(rstd::into<BuildError>(rstd::move(committed).unwrap_err()));
    }
    return Ok(rstd::move(archive));
}

auto append_target_link_inputs(const cpp::PackageSpec&              package,
                               const cpp::PackagePlan&              plan,
                               cpp::TargetId                        target,
                               const Vec<Option<PathBuf>>&          library_paths,
                               lito::artifact::Format               format,
                               Vec<ResolvedLinkInput>&              link_inputs,
                               Vec<lito::package::PackageTargetId>* native_runtime_dependencies =
                                   nullptr) -> BuildResult<empty> {
    const auto& target_spec = package.targets[target];
    for (const auto& input : plan.link_inputs[target]) {
        if (input.is_External()) {
            link_inputs.push(ResolvedLinkInput::External(input.as_External().arguments.clone()));
            continue;
        }
        auto        dependency      = input.as_Target().target;
        const auto& dependency_spec = package.targets[dependency];
        if ((dependency_spec.artifact_kind != cpp::ArtifactKind::StaticLibrary &&
             dependency_spec.artifact_kind != cpp::ArtifactKind::SharedLibrary) ||
            library_paths[dependency].is_none()) {
            return Err(BuildError::Message(
                rstd::format("target '{}' depends on unavailable library target '{}'",
                             lito::package::package_target_id_text(target_spec.id).as_str(),
                             lito::package::package_target_id_text(dependency_spec.id).as_str())));
        }
        const auto shared = dependency_spec.artifact_kind == cpp::ArtifactKind::SharedLibrary;
        if (shared && native_runtime_dependencies != nullptr &&
            (format == lito::artifact::Format::PeCoff || format == lito::artifact::Format::MachO)) {
            native_runtime_dependencies->push(dependency_spec.id.clone());
        }
        if (shared && format != lito::artifact::Format::PeCoff) {
            link_inputs.push(
                ResolvedLinkInput::SharedLibrary((*library_paths[dependency]).clone()));
        } else {
            link_inputs.push(ResolvedLinkInput::Archive(LinkArchive {
                .path = (*library_paths[dependency]).clone(),
                .mode = LinkArchiveMode::Normal,
            }));
        }
    }
    return Ok(empty {});
}

auto build_runtime_search_paths(ref<rstd::path::Path>           output,
                                const Vec<ResolvedLinkInput>&   inputs,
                                const lito::link::Requirements& requirements)
    -> BuildResult<Option<Vec<lito::link::RuntimeSearchRequirement>>> {
    auto paths = lito::link::Requirements {};
    for (const auto& input : inputs) {
        if (! input.is_SharedLibrary()) continue;
        auto library  = input.as_SharedLibrary().library.as_path();
        auto relative = rstd::path::lexically_relative(*output.parent(), *library.parent());
        if (relative.is_none()) {
            return Err(BuildError::Message(rstd::format(
                "cannot derive runtime search path from '{}' to '{}'", output, library)));
        }
        auto path =
            lito::artifact::make_origin_relative_runtime_path(rstd::move(relative).unwrap());
        if (path.is_err()) {
            return Err(BuildError::Message(
                rstd::format("invalid runtime search path from '{}' to '{}': {}",
                             output,
                             library,
                             rstd::move(path).unwrap_err())));
        }
        auto origin = lito::link::origin_relative_runtime_search_path(*path);
        lito::link::append_runtime_search(paths, origin.as_str(), "Lito shared library"_str);
    }
    if (paths.runtime_search_paths.is_empty()) return Ok(None());
    for (const auto& path : requirements.runtime_search_paths) {
        lito::link::append_runtime_search(paths, path.path.as_str(), path.source.as_str());
    }
    const auto& previous = requirements.runtime_search_paths;
    if (paths.runtime_search_paths.len() == previous.len()) {
        auto equal = true;
        for (usize index {}; index < previous.len(); ++index) {
            if (paths.runtime_search_paths[index].path != previous[index].path) {
                equal = false;
                break;
            }
        }
        if (equal) return Ok(None());
    }
    return Ok(Some(rstd::move(paths.runtime_search_paths)));
}

auto build_link_target(const BuildRequest&                 request,
                       const BuildLayout&                  layout,
                       const ClangToolchain&               toolchain,
                       const BuildPlatform&                platform,
                       const cpp::BuildConfiguration&      configuration,
                       const cpp::PackageSpec&             package,
                       const cpp::PackagePlan&             plan,
                       cpp::TargetId                       target,
                       const Vec<cpp::PreparedUnit>&       units,
                       const Vec<Vec<cpp::UnitId>>&        target_units,
                       Vec<Option<PathBuf>>&               library_paths,
                       const Option<PathBuf>&              stripper,
                       BuildTimingReport&                  timing,
                       const RequestedArtifactLinkVariant* install_variant = nullptr,
                       Option<PathBuf>                     output_override = None(),
                       bool install_output = false) -> BuildResult<BuiltArtifact> {
    const auto& target_spec = package.targets[target];
    auto        objects     = Vec<PathBuf>::with_capacity(target_units[target].len());
    for (auto unit : target_units[target]) objects.push(units[unit].unit.object.clone());
    auto link_inputs = Vec<ResolvedLinkInput>::make();
    if (target_spec.artifact_kind == cpp::ArtifactKind::TestExecutable ||
        target_spec.artifact_kind == cpp::ArtifactKind::BenchmarkExecutable) {
        for (auto candidate : plan.target_order) {
            const auto& candidate_spec = package.targets[candidate];
            if (candidate_spec.attachment.is_none() ||
                ! (candidate_spec.attachment->consumer_target == target_spec.id)) {
                continue;
            }
            if (library_paths[candidate].is_none()) {
                return Err(BuildError::Message(rstd::format(
                    "target '{}' has no attachment archive for '{}'",
                    lito::package::package_target_id_text(target_spec.id).as_str(),
                    lito::package::package_target_id_text(candidate_spec.attachment->library_target)
                        .as_str())));
            }
            link_inputs.push(ResolvedLinkInput::Archive(LinkArchive {
                .path = (*library_paths[candidate]).clone(),
                .mode = LinkArchiveMode::Whole,
            }));
        }
    }
    const auto shared = target_spec.artifact_kind == cpp::ArtifactKind::SharedLibrary;
    const auto format =
        lito::artifact::product_format(shared ? lito::artifact::ProductKind::SharedLibrary
                                              : lito::artifact::ProductKind::Executable,
                                       platform.effective_target);
    auto native_runtime_dependencies = Vec<lito::package::PackageTargetId>::make();
    rstd_try(append_target_link_inputs(
        package, plan, target, library_paths, format, link_inputs, &native_runtime_dependencies));
    auto link_requirements = plan.link_requirements[target].clone();
    if (format == lito::artifact::Format::MachO && ! native_runtime_dependencies.is_empty())
        lito::link::append_mach_o_loader_paths(link_requirements);
    const auto record_link = format == lito::artifact::Format::Elf &&
                             (shared || target_spec.artifact_kind == cpp::ArtifactKind::Executable);
    auto       configured_runpath = Vec<String>::make();
    if (record_link)
        for (const auto& path : link_requirements.runtime_search_paths)
            configured_runpath.push(path.path.clone());
    auto executable_path =
        shared ? layout.shared_library(target_spec.id, target_spec.artifact_name.as_str())
               : layout.executable(target_spec.id, target_spec.artifact_name.as_str());
    if (install_variant != nullptr) {
        if (install_variant->policy.profile_runpath.is_some()) {
            lito::link::replace_runtime_search_paths(
                link_requirements,
                install_variant->policy.profile_runpath->paths(),
                "install profile"_str);
        } else {
            lito::link::replace_runtime_search_paths(link_requirements,
                                                     install_variant->policy.runtime_search,
                                                     "install artifact policy"_str);
        }
        executable_path =
            rstd_try(layout.install_artifact(target_spec.id,
                                             target_spec.artifact_name.as_str(),
                                             install_variant->policy.identity.as_str()));
    } else if (target_spec.artifact_kind == cpp::ArtifactKind::TestExecutable) {
        executable_path = layout.test(target_spec.id, target_spec.artifact_name.as_str());
    } else if (target_spec.artifact_kind == cpp::ArtifactKind::BenchmarkExecutable) {
        executable_path = layout.benchmark(target_spec.id, target_spec.artifact_name.as_str());
    } else if (target_spec.artifact_kind == cpp::ArtifactKind::ExampleExecutable) {
        executable_path = layout.example(target_spec.id, target_spec.artifact_name.as_str());
    }
    if (output_override.is_some()) executable_path = rstd::move(output_override).unwrap();
    auto has_build_runpath = false;
    if (format == lito::artifact::Format::Elf && install_variant == nullptr) {
        auto build_paths = rstd_try(
            build_runtime_search_paths(executable_path.as_path(), link_inputs, link_requirements));
        if (build_paths.is_some() && install_output) {
            auto identity =
                rstd::format("lito-compatible-install-link-v1\n{}\n",
                             lito::package::package_target_id_text(target_spec.id).as_str());
            identity.push_str(lito::link::requirements_identity(link_requirements).as_str());
            executable_path = rstd_try(layout.install_artifact(
                target_spec.id, target_spec.artifact_name.as_str(), identity.as_str()));
        } else if (build_paths.is_some()) {
            link_requirements.runtime_search_paths = rstd::move(build_paths).unwrap();
            has_build_runpath                      = true;
        }
    }

    auto import_library = Option<PathBuf> {};
    if (shared && format == lito::artifact::Format::PeCoff) {
        auto path = layout.import_library(target_spec.id, target_spec.archive_stem.as_str());
        if (const auto* lock = layout.output_lock(); lock != nullptr) {
            auto checked = lock->check_output(path.as_path());
            if (checked.is_err()) return Err(BuildError::Layout(rstd::move(checked).unwrap_err()));
        }
        import_library = Some(rstd::move(path));
    }
    auto target_identity = lito::package::package_target_id_text(target_spec.id);
    emit(request, BuildEventKind::Link, target_identity.as_str(), executable_path.as_path());
    const auto& language_lto = target_spec.language == lito::manifest::PackageLanguage::C
                                   ? plan.profile->c.common.codegen.lto
                                   : plan.profile->cpp.common.codegen.lto;
    const auto& link_lto =
        plan.profile->link_lto.is_some() ? Option<lito::manifest::Lto> {} : language_lto;
    const auto& microsoft_runtime_library =
        target_spec.language == lito::manifest::PackageLanguage::C
            ? plan.profile->c.common.microsoft_runtime_library
            : plan.profile->cpp.common.microsoft_runtime_library;
    auto link_context = LinkTargetContext {
        .platform                  = platform.clone(),
        .language                  = target_spec.language,
        .standard_library          = plan.profile->cpp.abi.standard_library,
        .standard_library_runtime  = configuration.standard_library_runtime,
        .microsoft_runtime_library = microsoft_runtime_library,
        .link_standard_library     = target_spec.link_stdlib,
        .wasm = configuration.toolchain.wasm.is_some() ? Some(configuration.toolchain.wasm->clone())
                                                       : Option<lito::config::WasmToolchainSpec> {},
        .import_library = as<Clone>(import_library).clone(),
    };
    auto invocation = ClangLinkInvocation {};
    auto recorded   = record_link ? rstd::addressof(invocation) : nullptr;
    auto linked     = [&] {
        if (shared) {
            link_context.soname = Some(target_spec.artifact_name.clone());
            return toolchain.link_shared_library(executable_path.as_path(),
                                                 objects,
                                                 link_inputs,
                                                 rstd::move(link_context),
                                                 link_lto,
                                                 link_requirements,
                                                 plan.linker_options[target],
                                                 target_spec.root.as_path(),
                                                 recorded);
        }
        return toolchain.link_executable(executable_path.as_path(),
                                         objects,
                                         link_inputs,
                                         link_context,
                                         link_lto,
                                         link_requirements,
                                         plan.linker_options[target],
                                         target_spec.root.as_path(),
                                         recorded);
    }();
    if (linked.is_err()) {
        return Err(rstd::into<BuildError>(rstd::move(linked).unwrap_err()));
    }
    timing.record(BuildOperation::Link, *linked);
    if (shared) {
        library_paths[target] =
            Some(import_library.is_some() ? import_library->clone() : executable_path.clone());
    }
    if (plan.profile->strip != lito::artifact::StripMode::None) {
        if (stripper.is_none()) {
            return Err(BuildError::Message("strip tool was not resolved"_Str));
        }
        emit(request, BuildEventKind::Strip, target_identity.as_str(), executable_path.as_path());
        auto stripped = toolchain.strip_artifact(executable_path.as_path(),
                                                 stripper->as_path(),
                                                 plan.profile->strip,
                                                 target_spec.root.as_path());
        if (stripped.is_err()) {
            return Err(rstd::into<BuildError>(rstd::move(stripped).unwrap_err()));
        }
        timing.record(BuildOperation::Strip, *stripped);
    }
    auto link_identity = "lito-built-artifact-link-v3\n"_Str;
    link_identity.push_str(toolchain.linker_identity().build_identity.as_str());
    link_identity.push_str("\ntarget="_str);
    link_identity.push_str(platform.effective_target.triple.as_str());
    link_identity.push_str("\nsysroot="_str);
    if (platform.sysroot.is_some()) {
        link_identity.push_str(platform.sysroot->as_path().to_string_lossy().as_str());
    }
    link_identity.push_str("\nsdk="_str);
    if (platform.sdk_identity.is_some()) link_identity.push_str(platform.sdk_identity->as_str());
    link_identity.push_str("\nstdlib-runtime="_str);
    link_identity.push_str(
        lito::config::standard_library_runtime_name(configuration.standard_library_runtime));
    link_identity.push_ascii('\n');
    link_identity.push_str(target_identity.as_str());
    link_identity.push_ascii('\n');
    link_identity.push_str(rstd::format("package-source={}:{}\n",
                                        target_spec.package_source_identity.len(),
                                        target_spec.package_source_identity.as_str())
                               .as_str());
    link_identity.push_str("lto="_str);
    link_identity.push_str(cpp::cpp_lto_option(link_lto));
    link_identity.push_ascii('\n');
    if (install_variant == nullptr) {
        link_identity.push_str("variant=normal\n"_str);
    } else {
        link_identity.push_str("variant=install\nidentity="_str);
        link_identity.push_str(install_variant->policy.identity.as_str());
        link_identity.push_ascii('\n');
    }
    link_identity.push_str(lito::link::requirements_identity(link_requirements).as_str());
    auto install_link = Option<InstallArtifactLinkPolicy> {};
    if (install_variant != nullptr) install_link = Some(install_variant->policy.clone());
    auto elf_link = Option<RecordedElfLink> {};
    if (record_link) {
        auto files = rstd::move(objects);
        for (const auto& input : link_inputs) {
            if (input.is_Archive()) files.push(input.as_Archive().archive.path.clone());
            if (input.is_SharedLibrary()) files.push(input.as_SharedLibrary().library.clone());
        }
        files.push(PathBuf::from(invocation.arguments[usize {}].as_str()));
        files.push(toolchain.linker_identity().executable.clone());
        auto strip_tool = Option<PathBuf> {};
        if (plan.profile->strip != lito::artifact::StripMode::None) {
            strip_tool = Some(stripper->clone());
            files.push(stripper->clone());
        }
        auto runpath = Vec<String>::make();
        for (const auto& path : link_requirements.runtime_search_paths)
            runpath.push(path.path.clone());
        elf_link = Some(RecordedElfLink {
            .invocation         = rstd::move(invocation),
            .inputs             = rstd::move(files),
            .configured_runpath = rstd::move(configured_runpath),
            .runpath            = rstd::move(runpath),
            .stripper           = rstd::move(strip_tool),
            .strip              = plan.profile->strip,
        });
    }
    auto companions = Vec<BuiltArtifactFile>::make();
    if (import_library.is_some()) {
        companions.push(BuiltArtifactFile {
            .role         = ArtifactFileRole::ImportLibrary,
            .path         = rstd::move(import_library).unwrap(),
            .content_type = "application/x-archive"_Str,
            .publish      = false,
        });
    }
    return Ok(BuiltArtifact {
        .target = target_spec.id.clone(),
        .kind   = target_spec.artifact_kind,
        .format = format,
        .primary =
            BuiltArtifactFile {
                .role         = target_spec.id.kind == lito::package::PackageTargetKind::Library &&
                                        shared && format != lito::artifact::Format::PeCoff
                                    ? ArtifactFileRole::LinkInput
                                    : ArtifactFileRole::Runtime,
                .path         = rstd::move(executable_path),
                .content_type = "application/octet-stream"_Str,
            },
        .companions                  = rstd::move(companions),
        .package_root                = target_spec.root.clone(),
        .install_link                = rstd::move(install_link),
        .has_build_runpath           = has_build_runpath,
        .link_identity               = rstd::move(link_identity),
        .elf_link                    = rstd::move(elf_link),
        .native_runtime_dependencies = rstd::move(native_runtime_dependencies),
    });
}

template<typename TargetExecutor>
auto execute_native_action_graph(NativeActionGraph&                   actions,
                                 const cpp::PackageSpec&              package,
                                 Vec<cpp::PreparedUnit>&              units,
                                 CompilePlan&                         compile_plan,
                                 Vec<Option<CachedArtifactIdentity>>& object_identities,
                                 CompileCacheSession&                 cache,
                                 ClangCompileExecutor                 compiler,
                                 const Option<BuildEventSink>&        observer,
                                 ResolvedCompileExecution             policy,
                                 CompileProgressTracker&              progress,
                                 const Vec<u8>&                       completed_targets,
                                 const Vec<cpp::TargetId>&            stop_targets,
                                 TargetExecutor&                      execute_target,
                                 BuildStageTimingReport&              stage_timing)
    -> BuildResult<CompileActionSessionResult> {
    auto marked_existing = true;
    while (marked_existing) {
        marked_existing = false;
        auto ready      = actions.graph.ready_actions();
        for (auto action : ready) {
            auto unit = actions.compile_unit(action);
            if (unit.is_some() &&
                (compile_plan.nodes[*unit].completed ||
                 (*unit < object_identities.len() && object_identities[*unit].is_some()))) {
                compile_plan.nodes[*unit].completed = true;
                rstd_try(actions.graph.mark_succeeded(action));
                marked_existing = true;
                continue;
            }
            auto target = actions.target(action);
            if (target.is_some() && *target < completed_targets.len() &&
                completed_targets[*target] != u8 {}) {
                rstd_try(actions.graph.mark_succeeded(action));
                marked_existing = true;
            }
        }
    }

    auto selection = Vec<u8>::with_capacity(compile_plan.nodes.len());
    for (auto unit = cpp::UnitId {}; unit < compile_plan.nodes.len(); ++unit) {
        auto state = (**actions.graph.action(actions.compile_actions[unit])).state;
        selection.push(state == BuildActionState::Succeeded ? u8 {} : u8(1));
    }
    auto session_result = CompileActionSession::create(package,
                                                       units,
                                                       compile_plan,
                                                       selection,
                                                       object_identities,
                                                       cache,
                                                       compiler,
                                                       observer,
                                                       policy,
                                                       progress,
                                                       stage_timing);
    if (session_result.is_err()) return Err(rstd::move(session_result).unwrap_err());
    auto       session                = rstd::move(session_result).unwrap();
    auto       execute_scope          = stage_timing.scope(BuildStage::CompileExecute);
    const auto stop_targets_succeeded = [&]() noexcept -> bool {
        if (stop_targets.is_empty()) return false;
        for (auto target : stop_targets) {
            if (target >= actions.target_actions.len() ||
                actions.target_actions[target].is_none()) {
                continue;
            }
            if ((**actions.graph.action(*actions.target_actions[target])).state !=
                BuildActionState::Succeeded) {
                return false;
            }
        }
        return true;
    };
    while (true) {
        if (stop_targets_succeeded()) {
            if (session.has_in_flight()) {
                auto completed = session.recv();
                if (completed.is_err()) return Err(rstd::move(completed).unwrap_err());
                auto action = actions.compile_actions[completed->unit];
                if (completed->error.is_some()) {
                    rstd_try(actions.graph.mark_failed(action));
                    return Err(rstd::move(completed->error).unwrap());
                }
                rstd_try(actions.graph.mark_succeeded(action));
                continue;
            }
            break;
        }
        auto ready         = actions.graph.ready_actions();
        auto target_action = Option<BuildActionId> {};
        for (auto action : ready) {
            if (actions.target(action).is_some()) {
                target_action = Some(action);
                break;
            }
        }
        if (target_action.is_some()) {
            auto action = *target_action;
            auto target = *actions.target(action);
            auto kind   = (**actions.graph.action(action)).kind;
            rstd_try(actions.graph.mark_running(action));
            auto executed = execute_target(action, target, kind);
            if (executed.is_err()) {
                rstd_try(actions.graph.mark_failed(action));
                return Err(rstd::move(executed).unwrap_err());
            }
            rstd_try(actions.graph.mark_succeeded(action));
            continue;
        }

        auto submitted = false;
        for (auto action : ready) {
            if (! session.has_capacity()) break;
            auto unit = actions.compile_unit(action);
            if (unit.is_none()) continue;
            rstd_try(actions.graph.mark_running(action));
            auto result = session.submit(*unit);
            if (result.is_err()) {
                rstd_try(actions.graph.mark_failed(action));
                return Err(rstd::move(result).unwrap_err());
            }
            if (result->completed) rstd_try(actions.graph.mark_succeeded(action));
            submitted = true;
        }
        if (submitted) continue;
        if (session.has_in_flight()) {
            auto completed = session.recv();
            if (completed.is_err()) return Err(rstd::move(completed).unwrap_err());
            auto action = actions.compile_actions[completed->unit];
            if (completed->error.is_some()) {
                rstd_try(actions.graph.mark_failed(action));
                return Err(rstd::move(completed->error).unwrap());
            }
            rstd_try(actions.graph.mark_succeeded(action));
            continue;
        }
        if (ready.is_empty()) break;
        return Err(BuildError::Message(
            "native action graph has a ready action without an execution adapter"_Str));
    }
    if (stop_targets.is_empty()) {
        for (const auto& action : *actions.graph.actions()) {
            if (action.state != BuildActionState::Succeeded) {
                return Err(BuildError::Message(
                    rstd::format("native action '{}' did not complete", action.identity.as_str())));
            }
        }
    } else if (! stop_targets_succeeded()) {
        return Err(BuildError::Message(
            "native action graph stopped before its requested targets completed"_Str));
    }
    return session.finish();
}

struct ResolvedScanExecution {
    usize jobs { usize(1) };
    usize max_in_flight { usize(1) };
};

struct PreparationObserverContext {
    ExternalPreparationTimingReport* report {};
    const Option<BuildEventSink>*    downstream {};
};

auto external_preparation_operation(BuildEventKind kind) -> Option<ExternalPreparationOperation> {
    switch (kind) {
    case BuildEventKind::Fetch: return Some(ExternalPreparationOperation::SourceFetch);
    case BuildEventKind::Extract: return Some(ExternalPreparationOperation::SourceExtract);
    case BuildEventKind::CMakeConfigure: return Some(ExternalPreparationOperation::CMakeConfigure);
    case BuildEventKind::CMakeBuild: return Some(ExternalPreparationOperation::CMakeBuild);
    case BuildEventKind::CMakeInstall: return Some(ExternalPreparationOperation::CMakeInstall);
    case BuildEventKind::CMakeQuery: return Some(ExternalPreparationOperation::CMakeQuery);
    case BuildEventKind::CMakeQueryBuild:
        return Some(ExternalPreparationOperation::CMakeQueryBuild);
    case BuildEventKind::CMakeSnapshot: return Some(ExternalPreparationOperation::CMakeSnapshot);
    case BuildEventKind::CargoMetadata: return Some(ExternalPreparationOperation::CargoMetadata);
    case BuildEventKind::CargoBuild: return Some(ExternalPreparationOperation::CargoBuild);
    case BuildEventKind::CargoReuse: return Some(ExternalPreparationOperation::CargoReuse);
    default: return None();
    }
}

void observe_preparation(void* raw_context, const BuildEvent& event) noexcept {
    auto& context = *static_cast<PreparationObserverContext*>(raw_context);
    if (event.completed) {
        auto operation = external_preparation_operation(event.kind);
        if (operation.is_some()) context.report->record(*operation, event.elapsed);
    }
    if (context.downstream == nullptr || context.downstream->is_none()) return;
    const auto& observer = **context.downstream;
    if (observer.notify != nullptr) observer.notify(observer.context, event);
}

auto resolve_scan_execution(const ScanExecutionPolicy& policy)
    -> BuildResult<ResolvedScanExecution> {
    auto jobs = usize(1);
    if (policy.jobs.is_some()) {
        jobs = *policy.jobs;
    } else {
        auto available = rstd::thread::available_parallelism();
        if (available.is_ok()) jobs = available->get();
    }
    if (jobs == usize {}) {
        return Err(BuildError::Message("scan jobs must be greater than zero"_Str));
    }
    auto max_in_flight = policy.max_in_flight.is_some() ? *policy.max_in_flight : jobs;
    if (max_in_flight == usize {}) {
        return Err(BuildError::Message("scan task capacity must be greater than zero"_Str));
    }
    return Ok(ResolvedScanExecution {
        .jobs          = jobs,
        .max_in_flight = max_in_flight,
    });
}

} // namespace lito

namespace lito
{

class BuildOutcome {
    RSTD_ENUM(BuildOutcome,
              (Product, (BuildSummary summary;)),
              (Analysis, (PreparedAnalysisBuild prepared;)))
};

auto build_impl(const BuildRequest&                       request,
                lito::tools::ToolResolver&                tool_resolver,
                Option<lito::workspace::WorkspaceCatalog> catalog,
                Option<PreparedBuildProject>              prepared,
                BuildStageTimingReport                    stage_timing,
                bool                                      prepared_defaults     = false,
                Option<ResolvedBuildProject>              resolved_build        = None(),
                const BuildOutputLock*                    inherited_output_lock = nullptr,
                BuildCacheMaintenance* cache_maintenance = nullptr) -> BuildResult<BuildSummary>;

auto execute_build(const BuildRequest&                       request,
                   lito::tools::ToolResolver&                tool_resolver,
                   Option<lito::workspace::WorkspaceCatalog> catalog,
                   Option<PreparedBuildProject>              prepared,
                   BuildStageTimingReport                    stage_timing,
                   bool                                      prepared_defaults,
                   Option<ResolvedBuildProject>              resolved_build,
                   bool                                      prepare_analysis,
                   const BuildOutputLock*                    inherited_output_lock = nullptr,
                   BuildCacheMaintenance*                    cache_maintenance     = nullptr)
    -> BuildResult<BuildOutcome> {
    if (request.selection.root.is_empty()) {
        return Err(BuildError::Message("build project root is required"_Str));
    }
    const auto& process_environment = tool_resolver.environment();
    auto        profile             = request.profile.is_some()
                                          ? request.profile->clone()
                                          : lito::package::default_build_profile(request.purpose);
    auto        execution           = resolve_scan_execution(request.execution.scan);
    if (execution.is_err()) return Err(rstd::move(execution).unwrap_err());
    auto preparation_timing  = ExternalPreparationTimingReport {};
    auto preparation_context = PreparationObserverContext {
        .report     = rstd::addressof(preparation_timing),
        .downstream = rstd::addressof(request.observer),
    };
    auto preparation_observer = Some(BuildEventSink {
        .context = rstd::addressof(preparation_context),
        .notify  = observe_preparation,
    });
    auto supplied_prepared    = prepared.is_some();
    auto resolved_project     = [&]() -> BuildResult<PreparedBuildProject> {
        if (prepared.is_some()) return Ok(rstd::move(prepared).unwrap());
        return stage_timing.measure(
            BuildStage::ProjectPrepare, [&]() -> BuildResult<PreparedBuildProject> {
                auto project = prepare_build_project(
                    request.selection,
                    request.configuration,
                    profile,
                    request.build_directory.as_path(),
                    request.sources,
                    request.lock,
                    request.cargo,
                    request.pkg_config,
                    request.cmake,
                    request.cmake_build_overrides,
                    tool_resolver,
                    process_environment,
                    request.locked,
                    request.purpose,
                    execution->jobs,
                    preparation_observer,
                    rstd::move(catalog),
                    request.setup_reporter,
                    request.registries.is_some() ? rstd::addressof(*request.registries) : nullptr,
                    rstd::move(resolved_build),
                    inherited_output_lock);
                if (project.is_err()) {
                    return Err(rstd::into<BuildError>(rstd::move(project).unwrap_err()));
                }
                return Ok(rstd::move(project).unwrap());
            });
    }();
    if (resolved_project.is_err()) return Err(rstd::move(resolved_project).unwrap_err());
    auto project     = rstd::move(resolved_project).unwrap();
    auto plugin_host = Option<BuildSummary> {};
    if (project.plugin_host.is_some()) {
        auto host  = rstd::move(project.plugin_host).unwrap();
        auto built = stage_timing.measure(BuildStage::Plugin, [&] {
            return build_impl(request,
                              tool_resolver,
                              None(),
                              Some(rstd::move(*host)),
                              BuildStageTimingReport {},
                              true,
                              None(),
                              nullptr,
                              cache_maintenance);
        });
        if (built.is_err()) return Err(rstd::move(built).unwrap_err());
        plugin_host = Some(rstd::move(built).unwrap());
    }
    auto& toolchain = project.toolchain;
    auto& metadata  = project.metadata;
    auto& layout    = project.layout;
    if (supplied_prepared && ! prepared_defaults) {
        if (profile.as_str() != metadata.default_profile.as_str()) {
            return Err(BuildError::Message(
                rstd::format("prepared project profile '{}' cannot satisfy requested profile '{}'",
                             metadata.default_profile.as_str(),
                             profile.as_str())));
        }
        auto requested_layout = BuildLayout::resolve(metadata.root.as_path(),
                                                     request.build_directory.as_path(),
                                                     metadata.default_profile.as_str(),
                                                     project.platform.output_key.as_str());
        auto canonical_output = rstd::fs::canonicalize(requested_layout.output());
        if (canonical_output.is_err()) {
            return Err(
                BuildError::System(SystemError::Io("resolve requested prepared build output"_Str,
                                                   PathBuf::from(requested_layout.output()),
                                                   rstd::move(canonical_output).unwrap_err())));
        }
        if (canonical_output->as_path() != layout.output()) {
            return Err(BuildError::Message(
                rstd::format("prepared project output '{}' cannot satisfy requested output '{}'",
                             layout.output(),
                             canonical_output->as_path())));
        }
    }
    auto target_prepare_started = rstd::time::Instant::now();
    auto created_profiler       = ScanProfiler::create();
    if (created_profiler.is_err()) {
        return Err(BuildError::Message(rstd::move(created_profiler).unwrap_err_unchecked()));
    }
    auto profiler          = rstd::move(created_profiler).unwrap_unchecked();
    auto frontend_observer = FrontendProfileObserver::make(profiler);
    auto frontend_service  = frontend::FrontendService::make(Some(frontend_observer.observer()));

    auto        default_target_names   = Vec<String>::make();
    auto        default_exact_targets  = Vec<lito::package::PackageTargetId>::make();
    const auto& requested_target_names = prepared_defaults ? default_target_names : request.targets;
    const auto& requested_exact_targets =
        prepared_defaults ? default_exact_targets : request.exact_targets;
    auto selected = cpp::resolve_source_selection(metadata,
                                                  metadata.default_profile.as_str(),
                                                  requested_target_names,
                                                  requested_exact_targets);
    if (selected.is_err()) {
        return Err(rstd::into<BuildError>(rstd::move(selected).unwrap_err()));
    }
    auto selected_targets =
        Vec<lito::package::PackageTargetId>::with_capacity(selected->selected_targets.len());
    for (auto target : selected->selected_targets) {
        selected_targets.push(metadata.targets[target].id.clone());
    }
    const auto* artifact_link_variants =
        prepared_defaults ? static_cast<const Vec<RequestedArtifactLinkVariant>*>(nullptr)
                          : rstd::addressof(request.artifact_link_variants);
    if (artifact_link_variants != nullptr)
        for (const auto& requested : *artifact_link_variants) {
            const cpp::ResolvedTarget* target = nullptr;
            for (auto selected_target : selected->selected_targets) {
                if (metadata.targets[selected_target].id == requested.target) {
                    target = rstd::addressof(metadata.targets[selected_target]);
                    break;
                }
            }
            if (target == nullptr) {
                return Err(BuildError::Message(rstd::format(
                    "requested install link variant target '{}' is not selected",
                    lito::package::package_target_id_text(requested.target).as_str())));
            }
            if ((target->artifact_kind != cpp::ArtifactKind::Executable &&
                 target->artifact_kind != cpp::ArtifactKind::SharedLibrary) ||
                lito::artifact::product_format(lito::artifact::ProductKind::Executable,
                                               project.platform.effective_target) !=
                    lito::artifact::Format::Elf) {
                return Err(BuildError::Message(rstd::format(
                    "requested install link variant target '{}' is not an ELF executable or shared "
                    "library",
                    lito::package::package_target_id_text(requested.target).as_str())));
            }
        }
    auto selected_packages = Vec<cpp::SelectedPackageMetadata>::make();
    for (const auto& package : metadata.selected_packages) {
        auto version = Option<String> {};
        if (package.version.is_some()) version = Some(package.version->clone());
        selected_packages.push(cpp::SelectedPackageMetadata {
            .name            = package.name.clone(),
            .version         = rstd::move(version),
            .source_identity = package.source_identity.clone(),
            .root            = package.root.clone(),
        });
    }
    auto script_packages = cpp::resolve_build_script_packages(metadata, *selected);
    if (script_packages.is_err()) {
        return Err(rstd::into<BuildError>(rstd::move(script_packages).unwrap_err()));
    }

    auto resolved = profiler.measure(ScanProbe::Plan, [&] {
        return cpp::resolve_native_targets(metadata, selected->clone());
    });
    if (resolved.is_err()) {
        return Err(rstd::into<BuildError>(rstd::move(resolved).unwrap_err()));
    }
    auto native_target_plan = rstd::move(resolved).unwrap();
    auto safety_plugin      = Option<ResolvedCompilerPluginUsage> {};
    if (metadata.profiles[native_target_plan.profile].safety &&
        native_target_plan.target_order.iter().any([&](auto target) {
            return native_target_plan.contexts[*target].allows_build_plugin();
        })) {
        auto resolved_safety = stage_timing.measure(BuildStage::Plugin, [&] {
            return resolve_safety_plugin(request.registries, toolchain, tool_resolver);
        });
        if (resolved_safety.is_err()) return Err(rstd::move(resolved_safety).unwrap_err());
        safety_plugin = Some(rstd::move(resolved_safety).unwrap());
        toolchain.set_preprocessor_plugin(*safety_plugin);
    }
    const auto* safety = safety_plugin.is_some() ? rstd::addressof(*safety_plugin) : nullptr;
    auto        compiler_plugin_sdk =
        prepare_compiler_plugin_sdk(metadata, native_target_plan, toolchain, process_environment);
    if (compiler_plugin_sdk.is_err()) {
        return Err(rstd::move(compiler_plugin_sdk).unwrap_err());
    }
    auto plugin_sdk = rstd::move(compiler_plugin_sdk).unwrap();

    auto needs_strip_tool = false;
    for (const auto target : selected->target_order) {
        const auto kind = metadata.targets[target].artifact_kind;
        if (kind == cpp::ArtifactKind::SharedLibrary || kind == cpp::ArtifactKind::Executable ||
            kind == cpp::ArtifactKind::TestExecutable ||
            kind == cpp::ArtifactKind::BenchmarkExecutable ||
            kind == cpp::ArtifactKind::ExampleExecutable) {
            needs_strip_tool = true;
            break;
        }
    }

    auto stripper = as<Clone>(project.target_stripper).clone();
    if (needs_strip_tool &&
        metadata.profiles[native_target_plan.profile].strip != lito::artifact::StripMode::None &&
        stripper.is_none()) {
        const auto tool_requirement = lito::tools::build_profile_tool_requirement(
            lito::tools::HostToolCapability::ArtifactStripping,
            metadata.profiles[native_target_plan.profile].name.as_str(),
            "strip"_str);
        auto resolved_stripper = tool_resolver.require(lito::tools::Tool::Strip, tool_requirement);
        if (resolved_stripper.is_err()) {
            return Err(rstd::into<BuildError>(rstd::move(resolved_stripper).unwrap_err()));
        }
        stripper = Some(rstd::move(resolved_stripper).unwrap().executable);
    }
    auto compile_execution = resolve_compile_execution(request.execution.compile);
    if (compile_execution.is_err()) {
        return Err(rstd::move(compile_execution).unwrap_err());
    }

    auto created_environment =
        CacheEnvironment::create(layout,
                                 metadata.root.as_path(),
                                 metadata.profiles[native_target_plan.profile].name.as_str(),
                                 toolchain.compiler_identity());
    if (created_environment.is_err()) {
        return Err(rstd::into<BuildError>(rstd::move(created_environment).unwrap_err()));
    }
    auto        cache_environment = rstd::move(created_environment).unwrap();
    const auto* output_lock       = layout.output_lock();
    auto shared_compile_cache     = ! prepare_analysis && output_lock != nullptr &&
                                            request.registries.is_some() &&
                                            request.registries->build_cache().enabled
                                        ? as<Clone>(output_lock->global_cache_directory()).clone()
                                        : Option<PathBuf> {};
    auto scan_cache               = ScanCacheSession::create(
        cache_environment, frontend_service.source_store(), shared_compile_cache.is_some());
    auto execution_domain = ExecutionDomainId {
        .value = rstd::format(
            "{}\n{}\n{}\n{}\n{}",
            cache_environment.key(),
            project.platform.effective_target.triple.as_str(),
            toolchain.compiler_identity().build_identity.as_str(),
            toolchain.linker_identity().build_identity.as_str(),
            lito::config::standard_library_name(
                metadata.profiles[native_target_plan.profile].cpp.abi.standard_library)),
    };
    auto       native_graph  = make_native_action_graph(metadata.targets.len());
    const auto native_format = lito::artifact::product_format(
        lito::artifact::ProductKind::Executable, project.platform.effective_target);

    stage_timing.record(BuildStage::TargetPrepare, target_prepare_started.elapsed());
    auto package_tools = ResolvedPackageHostTools {};
    if (plugin_host.is_some())
        package_tools.add_artifacts(plugin_host->product.artifacts.as_slice());
    auto script_declaration_result = stage_timing.measure(BuildStage::Script, [&] {
        return evaluate_build_scripts(metadata,
                                      native_target_plan,
                                      layout,
                                      metadata.default_profile.as_str(),
                                      *script_packages,
                                      *selected,
                                      request.observer,
                                      project.platform.host,
                                      project.platform.effective_target,
                                      toolchain,
                                      tool_resolver,
                                      process_environment,
                                      request.sources,
                                      package_tools,
                                      execution->jobs);
    });
    auto script_declaration        = rstd_try(rstd::move(script_declaration_result));
    auto host_tool_targets         = Vec<lito::package::PackageTargetId>::make();
    for (const auto& requested : script_declaration.host_tool_targets()) {
        if (package_tools.get(requested).is_some()) continue;
        host_tool_targets.push(requested.clone());
    }
    auto host_selection = cpp::SourceTargetSelection {
        .profile          = native_target_plan.profile,
        .selected_targets = Vec<cpp::TargetId>::make(),
        .target_order     = Vec<cpp::TargetId>::make(),
    };
    if (! host_tool_targets.is_empty()) {
        auto no_target_names = Vec<String>::make();
        auto resolved_host   = cpp::resolve_source_selection(
            metadata, metadata.default_profile.as_str(), no_target_names, host_tool_targets);
        if (resolved_host.is_err()) {
            return Err(rstd::into<BuildError>(rstd::move(resolved_host).unwrap_err()));
        }
        host_selection = rstd::move(resolved_host).unwrap();
    }
    rstd_try(script_declaration.validate_action_schedule(host_selection.target_order.as_slice()));
    const auto& initial_selection =
        host_selection.target_order.is_empty() ? *selected : host_selection;
    auto remaining_targets = Vec<cpp::TargetId>::make();
    for (auto target : native_target_plan.target_order) {
        auto initial = false;
        for (auto existing : initial_selection.target_order) {
            if (existing == target) initial = true;
        }
        if (! initial) remaining_targets.emplace_back(target);
    }

    auto before_scan_script = stage_timing.measure(BuildStage::Script, [&] {
        return script_declaration.execute_before_scan(
            native_graph.graph, execution_domain, execution->jobs);
    });
    rstd_try(rstd::move(before_scan_script));
    rstd_try(materialize_build_script_inputs(
        metadata, native_target_plan.contexts, layout, initial_selection));

    auto       scan_scope = stage_timing.scope(BuildStage::Scan);
    auto       scan_span  = profiler.span(ScanProbe::Total);
    const auto collect_header_roots =
        [&](slice<cpp::TargetId>            targets,
            const Vec<cpp::CompileContext>& contexts) -> BuildResult<Vec<cpp::ResolvedHeaderRoot>> {
        auto roots = Vec<cpp::ResolvedHeaderRoot>::make();
        for (auto target : targets) {
            auto resolved = toolchain.header_roots(contexts[target],
                                                   metadata.targets[target].source_root.as_path());
            if (resolved.is_err())
                return Err(rstd::into<BuildError>(rstd::move(resolved).unwrap_err()));
            for (auto& root : *resolved) roots.push(rstd::move(root));
        }
        return Ok(rstd::move(roots));
    };
    auto toolchain_header_roots = profiler.measure(ScanProbe::Environment, [&] {
        return collect_header_roots(initial_selection.target_order.as_slice(),
                                    native_target_plan.contexts);
    });
    if (toolchain_header_roots.is_err()) {
        return Err(rstd::move(toolchain_header_roots).unwrap_err());
    }
    if (plugin_sdk.is_some()) {
        for (const auto& root : plugin_sdk->header_roots)
            toolchain_header_roots->push(root.clone());
    }
    auto header_ownership = cpp::resolve_header_ownership(
        metadata, native_target_plan.target_order.as_slice(), toolchain_header_roots->clone());
    auto analysis_service = FrontendAnalysisService::make(
        layout, toolchain, header_ownership, frontend_service, scan_cache, profiler);
    auto semantic_scan_graph =
        cpp::SemanticScanGraphBuilder::make(metadata, native_target_plan, header_ownership);

    auto existing_source_sets = profiler.measure(ScanProbe::Discovery, [&] {
        return discover_package_source_selection(metadata,
                                                 native_target_plan,
                                                 initial_selection.target_order,
                                                 semantic_scan_graph,
                                                 analysis_service,
                                                 request.observer,
                                                 execution->jobs,
                                                 execution->max_in_flight,
                                                 false,
                                                 SourceDiscoveryScope::BeforeHostTools);
    });
    if (existing_source_sets.is_err()) {
        return Err(rstd::move(existing_source_sets).unwrap_err());
    }
    auto initial_finalize_started = rstd::time::Instant::now();
    emit(request, BuildEventKind::ScanFinalize, metadata.name.as_str(), layout.output());
    auto deferred_scan_finalize = rstd::time::Duration {};
    auto package_result         = cpp::snapshot_package(
        metadata, rstd::move(existing_source_sets).unwrap(), project.platform.effective_target);
    if (package_result.is_err()) {
        return Err(rstd::into<BuildError>(rstd::move(package_result).unwrap_err()));
    }
    auto package             = rstd::move(package_result).unwrap();
    auto package_plan_result = cpp::snapshot_package_plan(package, native_target_plan);
    if (package_plan_result.is_err()) {
        return Err(rstd::into<BuildError>(rstd::move(package_plan_result).unwrap_err()));
    }
    auto package_plan = rstd::move(package_plan_result).unwrap();

    auto prepare_span   = profiler.span(ScanProbe::PrepareUnits);
    auto prepared_build = PreparedBuildUnits {
        .target_units   = Vec<Vec<cpp::UnitId>>::make(),
        .owned_contexts = Vec<Box<cpp::CompileContext>>::make(),
        .units          = Vec<cpp::PreparedUnit>::make(),
        .scans          = Vec<cpp::ScanResult>::make(),
    };
    auto appended_existing_units = append_build_units(
        prepared_build, package, package_plan, package_plan.target_order, layout, toolchain);
    if (appended_existing_units.is_err()) {
        return Err(rstd::move(appended_existing_units).unwrap_err());
    }
    auto& target_units         = prepared_build.target_units;
    auto& units                = prepared_build.units;
    auto& scans                = prepared_build.scans;
    auto  preparation_finished = profiler.complete(prepare_span);
    if (preparation_finished.is_err()) {
        return Err(BuildError::Message(rstd::move(preparation_finished).unwrap_err_unchecked()));
    }

    auto standard_modules = prepare_standard_library_modules(
        prepared_build, scans, analysis_service, layout, toolchain);
    if (standard_modules.is_err()) return Err(rstd::move(standard_modules).unwrap_err());
    auto bmi_format = toolchain.bmi_format(project.platform);
    auto cache      = CompileCacheSession::create(cache_environment, layout.output());
    if (shared_compile_cache.is_some()) {
        const auto limit = request.registries->build_cache().max_size_bytes;
        auto       publication =
            cache_maintenance != nullptr && limit.is_some()
                ? Some(cache_maintenance->track(shared_compile_cache->as_path(), *limit))
                : None<SharedCachePublicationMarker>();
        cache.enable_shared(rstd::move(*shared_compile_cache),
                            scan_cache,
                            toolchain.compiler_identity(),
                            rstd::move(publication));
    }
    auto archive_cache     = ArchiveCacheSession::create(cache_environment, layout.output());
    auto object_identities = Vec<Option<CachedArtifactIdentity>>::make();
    auto artifacts         = Vec<BuiltArtifact>::make();
    auto completed_targets = Vec<u8>::with_capacity(package.targets.len());
    auto library_paths     = Vec<Option<PathBuf>>::with_capacity(package.targets.len());
    for (auto target = cpp::TargetId {}; target < package.targets.len(); ++target) {
        completed_targets.push(u8 {});
        library_paths.emplace_back();
    }
    auto compiled             = usize {};
    auto reused               = usize {};
    auto build_timing         = BuildTimingReport {};
    auto compile_progress     = CompileProgressTracker {};
    auto compile_statistics   = CompileExecutionStatistics {};
    auto compilation_database = CompilationDatabase {};
    if (plugin_host.is_some()) compile_statistics.merge(plugin_host->compile_execution);

    auto compiler_plugins = Vec<BuiltCompilerPlugin>::make();
    if (plugin_host.is_some()) {
        compiler_plugins.reserve(plugin_host->compiler_plugins.len());
        for (const auto& product : plugin_host->compiler_plugins) {
            compiler_plugins.push(product.clone());
        }
    }
    const auto prepare_plugins =
        [&](CompilePlan& compile, const Vec<cpp::TargetId>& ready_targets) -> BuildResult<empty> {
        auto plugin_scope   = stage_timing.scope(BuildStage::Plugin);
        auto plugin_targets = Vec<u8>::with_capacity(package.targets.len());
        for (auto target = cpp::TargetId {}; target < package.targets.len(); ++target) {
            plugin_targets.push(u8 {});
        }
        auto pending_plugin_targets = Vec<cpp::TargetId>::make();
        for (auto target : ready_targets) {
            if (package.targets[target].artifact_kind == cpp::ArtifactKind::CompilerPlugin) {
                pending_plugin_targets.emplace_back(target);
            }
        }
        while (! pending_plugin_targets.is_empty()) {
            const auto target = rstd::move(pending_plugin_targets.pop()).unwrap_unchecked();
            if (plugin_targets[target] != u8 {}) continue;
            plugin_targets[target] = u8(1);
            for (const auto& input : package_plan.link_inputs[target]) {
                if (input.is_Target())
                    pending_plugin_targets.emplace_back(input.as_Target().target);
            }
        }

        auto roots = Vec<cpp::UnitId>::make();
        for (auto target : ready_targets)
            if (plugin_targets[target] != u8 {})
                for (auto unit : target_units[target]) roots.emplace_back(unit);
        if (roots.is_empty()) return Ok(empty {});
        auto plugin_selection = compile_plan_prerequisite_closure(compile, roots);
        for (auto unit = cpp::UnitId {}; unit < plugin_selection.len(); ++unit)
            if (object_identities[unit].is_some()) plugin_selection[unit] = u8 {};
        auto plugin_compile = execute_compile_plan_selection(package,
                                                             units,
                                                             compile,
                                                             plugin_selection,
                                                             rstd::move(object_identities),
                                                             cache,
                                                             toolchain.compile_executor(),
                                                             request.observer,
                                                             *compile_execution,
                                                             stage_timing);
        if (plugin_compile.is_err()) {
            return Err(rstd::move(plugin_compile).unwrap_err());
        }
        auto plugin_result = rstd::move(plugin_compile).unwrap();
        object_identities  = rstd::move(plugin_result.object_identities);
        compiled += plugin_result.compiled;
        reused += plugin_result.reused;
        compile_statistics.merge(plugin_result.statistics);
        for (auto target : package_plan.target_order) {
            if (plugin_targets[target] == u8 {} || completed_targets[target] != u8 {}) continue;
            const auto kind = package.targets[target].artifact_kind;
            if (kind == cpp::ArtifactKind::SharedLibrary) {
                return Err(BuildError::Message(
                    "compiler plugin host dependency cannot be a shared library"_Str));
            }
            if (kind != cpp::ArtifactKind::StaticLibrary &&
                kind != cpp::ArtifactKind::CompilerPlugin) {
                continue;
            }
            auto archive_scope = stage_timing.scope(BuildStage::Archive);
            auto archived      = build_archive_target(request,
                                                      layout,
                                                      toolchain,
                                                      archive_cache,
                                                      package.targets[target],
                                                      units,
                                                      target_units[target],
                                                      object_identities,
                                                      build_timing);
            if (archived.is_err()) return Err(rstd::move(archived).unwrap_err());
            library_paths[target]     = Some(rstd::move(archived).unwrap());
            completed_targets[target] = u8(1);
        }
        auto built_plugins = build_compiler_plugins(project.configuration,
                                                    project.platform,
                                                    layout,
                                                    toolchain,
                                                    plugin_sdk->sdk,
                                                    package,
                                                    package_plan,
                                                    library_paths,
                                                    compiler_plugins,
                                                    Some(ready_targets.as_slice()));
        if (built_plugins.is_err()) return Err(rstd::move(built_plugins).unwrap_err());
        for (auto& plugin : *built_plugins) compiler_plugins.push(rstd::move(plugin));
        return Ok(empty {});
    };

    if (! host_selection.target_order.is_empty()) {
        auto incremental = semantic_scan_graph.snapshot(units, scans);
        if (incremental.is_err()) {
            return Err(BuildError::Message(rstd::move(incremental).unwrap_err()));
        }
        auto convention_valid = profiler.measure(ScanProbe::Conventions, [&] {
            return cpp::validate_module_conventions(package, units, scans);
        });
        if (convention_valid.is_err()) {
            return Err(rstd::into<BuildError>(rstd::move(convention_valid).unwrap_err()));
        }
        auto semantics = profiler.measure(ScanProbe::ModuleGraph, [&] {
            return cpp::resolve_semantic_build(
                package_plan, units, scans, rstd::move(incremental).unwrap(), bmi_format);
        });
        if (semantics.is_err()) {
            return Err(rstd::into<BuildError>(rstd::move(semantics).unwrap_err()));
        }
        auto finished_scan = profiler.complete(scan_span);
        if (finished_scan.is_err())
            return Err(BuildError::Message(rstd::move(finished_scan).unwrap_err()));
        scan_scope.finish();
        emit_build_preparation(
            request.observer,
            package.name.as_str(),
            layout.output(),
            initial_finalize_started.elapsed(),
            BuildPreparationSummary::ScanFinalize(units.len(), semantics->statistics.headers));
        auto host_plan_scope = stage_timing.scope(BuildStage::CompilePlan);
        auto host_actions    = materialize_build_actions(package,
                                                         layout,
                                                         toolchain,
                                                         bmi_format,
                                                         units,
                                                         scans,
                                                         rstd::move(semantics).unwrap(),
                                                         host_tool_targets.as_slice(),
                                                         BuildResultProjection {},
                                                         request.observer,
                                                         safety);
        if (host_actions.is_err()) return Err(rstd::move(host_actions).unwrap_err());
        auto host_action_plan = rstd::move(host_actions).unwrap();
        host_plan_scope.finish();
        object_identities.reserve(host_action_plan.compile.nodes.len());
        while (object_identities.len() < host_action_plan.compile.nodes.len()) {
            object_identities.emplace_back();
        }
        rstd_try(prepare_plugins(host_action_plan.compile, host_selection.target_order));
        rstd_try(attach_target_compiler_plugins(package,
                                                package_plan,
                                                target_units,
                                                scans,
                                                compiler_plugins,
                                                toolchain,
                                                host_action_plan.compile));
        auto host_graph = extend_native_action_graph(native_graph,
                                                     package,
                                                     package_plan,
                                                     layout,
                                                     native_format,
                                                     units,
                                                     target_units,
                                                     host_action_plan.compile,
                                                     host_selection.target_order.as_slice(),
                                                     execution_domain,
                                                     request.observer);
        if (host_graph.is_err()) return Err(rstd::move(host_graph).unwrap_err());

        auto execute_host_target =
            [&](BuildActionId, cpp::TargetId target, BuildActionKind kind) -> BuildResult<empty> {
            const auto& target_spec  = package.targets[target];
            auto        target_scope = stage_timing.scope(
                kind == BuildActionKind::Archive ? BuildStage::Archive : BuildStage::Link);
            if (kind == BuildActionKind::Archive) {
                auto archived = build_archive_target(request,
                                                     layout,
                                                     toolchain,
                                                     archive_cache,
                                                     target_spec,
                                                     units,
                                                     target_units[target],
                                                     object_identities,
                                                     build_timing);
                if (archived.is_err()) return Err(rstd::move(archived).unwrap_err());
                library_paths[target]     = Some(rstd::move(archived).unwrap());
                completed_targets[target] = u8(1);
                return Ok(empty {});
            }
            auto linked = build_link_target(request,
                                            layout,
                                            toolchain,
                                            project.platform,
                                            project.configuration,
                                            package,
                                            package_plan,
                                            target,
                                            units,
                                            target_units,
                                            library_paths,
                                            stripper,
                                            build_timing);
            if (linked.is_err()) return Err(rstd::move(linked).unwrap_err());
            auto artifact             = rstd::move(linked).unwrap();
            completed_targets[target] = u8(1);
            for (const auto& requested : host_tool_targets) {
                if (requested != artifact.target) continue;
                package_tools.push(Box<ResolvedPackageHostTool>::make(ResolvedPackageHostTool {
                    .target     = artifact.target.clone(),
                    .executable = artifact.primary.path.clone(),
                    .identity   = artifact.link_identity.clone(),
                    .artifact   = Some(*native_graph.target_artifacts[target]),
                }));
            }
            auto selected_product = false;
            for (const auto& requested : selected_targets)
                if (requested == artifact.target) selected_product = true;
            if (selected_product) artifacts.push(rstd::move(artifact));
            return Ok(empty {});
        };
        auto host_execution = execute_native_action_graph(native_graph,
                                                          package,
                                                          units,
                                                          host_action_plan.compile,
                                                          object_identities,
                                                          cache,
                                                          toolchain.compile_executor(),
                                                          request.observer,
                                                          *compile_execution,
                                                          compile_progress,
                                                          completed_targets,
                                                          host_selection.target_order,
                                                          execute_host_target,
                                                          stage_timing);
        if (host_execution.is_err()) return Err(rstd::move(host_execution).unwrap_err());
        compilation_database = rstd::move(host_action_plan.compile.database);
        compiled += host_execution->compiled;
        reused += host_execution->reused;
        compile_statistics.merge(host_execution->statistics);
        const auto& host_compile_timing = host_execution->timing.timing(BuildOperation::Compile);
        if (host_compile_timing.count != usize {}) {
            build_timing.record(BuildOperation::Compile, host_compile_timing.total);
        }
    }

    if (host_selection.target_order.is_empty()) {
        deferred_scan_finalize = initial_finalize_started.elapsed();
        auto finished_scan     = profiler.complete(scan_span);
        if (finished_scan.is_err())
            return Err(BuildError::Message(rstd::move(finished_scan).unwrap_err()));
        scan_scope.finish();
    }
    auto script_result        = stage_timing.measure(BuildStage::Script, [&] {
        return script_declaration.execute(package_tools,
                                          package,
                                          package_plan,
                                          native_graph.graph,
                                          execution_domain,
                                          execution->jobs);
    });
    auto script_report        = rstd_try(rstd::move(script_result));
    auto remaining_scan_scope = stage_timing.scope(BuildStage::Scan);
    auto remaining_scan_span  = profiler.span(ScanProbe::Total);
    rstd_try(materialize_build_script_inputs(metadata, package, package_plan, layout, *selected));
    auto remaining_header_roots = profiler.measure(ScanProbe::Environment, [&] {
        return collect_header_roots(remaining_targets.as_slice(), package_plan.contexts);
    });
    if (remaining_header_roots.is_err())
        return Err(rstd::move(remaining_header_roots).unwrap_err());
    for (auto& root : *remaining_header_roots) toolchain_header_roots->push(rstd::move(root));
    header_ownership = cpp::resolve_header_ownership(metadata,
                                                     native_target_plan.target_order.as_slice(),
                                                     rstd::move(toolchain_header_roots).unwrap());
    auto runtime_result    = stage_timing.measure(BuildStage::RuntimeResource, [&] {
        return resolve_runtime_resources(metadata, layout, selected_targets, request.observer);
    });
    auto runtime_resources = rstd_try(rstd::move(runtime_result));

    auto generated_sources = profiler.measure(ScanProbe::Discovery, [&] {
        return discover_package_source_selection(metadata,
                                                 package_plan,
                                                 remaining_targets,
                                                 semantic_scan_graph,
                                                 analysis_service,
                                                 request.observer,
                                                 execution->jobs,
                                                 execution->max_in_flight,
                                                 true,
                                                 SourceDiscoveryScope::All);
    });
    if (generated_sources.is_err()) return Err(rstd::move(generated_sources).unwrap_err());
    auto remaining_finalize_started = rstd::time::Instant::now();
    if (! host_selection.target_order.is_empty())
        emit(request, BuildEventKind::ScanFinalize, package.name.as_str(), layout.output());
    auto appended_sources =
        cpp::append_package_sources(package, rstd::move(generated_sources).unwrap());
    if (appended_sources.is_err()) {
        return Err(rstd::into<BuildError>(rstd::move(appended_sources).unwrap_err()));
    }
    auto appended_units = append_build_units(
        prepared_build, package, package_plan, package_plan.target_order, layout, toolchain);
    if (appended_units.is_err()) return Err(rstd::move(appended_units).unwrap_err());
    standard_modules = prepare_standard_library_modules(
        prepared_build, scans, analysis_service, layout, toolchain);
    if (standard_modules.is_err()) return Err(rstd::move(standard_modules).unwrap_err());
    auto finalized_scan_graph = rstd::move(semantic_scan_graph).finalize(units, scans);
    if (finalized_scan_graph.is_err()) {
        return Err(BuildError::Message(rstd::move(finalized_scan_graph).unwrap_err()));
    }
    auto incremental_graph = rstd::move(finalized_scan_graph).unwrap();
    auto convention_valid  = profiler.measure(ScanProbe::Conventions, [&] {
        return cpp::validate_module_conventions(package, units, scans);
    });
    if (convention_valid.is_err()) {
        return Err(rstd::into<BuildError>(rstd::move(convention_valid).unwrap_err()));
    }
    auto resolved_semantics = profiler.measure(ScanProbe::ModuleGraph, [&] {
        return cpp::resolve_semantic_build(
            package_plan, units, scans, rstd::move(incremental_graph), bmi_format);
    });
    if (resolved_semantics.is_err()) {
        return Err(rstd::into<BuildError>(rstd::move(resolved_semantics).unwrap_err()));
    }
    auto semantic_graph        = rstd::move(resolved_semantics).unwrap();
    auto scan_graph_statistics = semantic_graph.statistics;
    auto completed_scan        = profiler.complete(remaining_scan_span);
    if (completed_scan.is_err()) {
        return Err(BuildError::Message(rstd::move(completed_scan).unwrap_err_unchecked()));
    }
    auto finished_profile = profiler.finish();
    if (finished_profile.is_err()) {
        return Err(BuildError::Message(rstd::move(finished_profile).unwrap_err_unchecked()));
    }
    auto scan_profile   = rstd::move(finished_profile).unwrap_unchecked();
    auto source_release = analysis_service.release_source_cache();
    if (source_release.is_err()) {
        auto error = rstd::move(source_release).unwrap_err();
        if (error.kind == frontend::SourceCacheReleaseErrorKind::Closed) {
            return Err(BuildError::Message("source cache was already released"_Str));
        }
        return Err(BuildError::Message(
            rstd::format("cannot release source cache while {} cache entries and {} source loads "
                         "are in flight",
                         error.in_flight_entries,
                         error.active_loads)));
    }
    auto source_release_receipt = rstd::move(source_release).unwrap();
    if (! source_release_receipt.released_immediately()) {
        return Err(BuildError::Message(
            "source cache memory domain is retained by an active consumer"_Str));
    }
    analysis_service.record_source_release(rstd::move(source_release_receipt));
    auto frontend_statistics                            = analysis_service.statistics();
    auto scan_cache_statistics                          = scan_cache.statistics();
    frontend_statistics.persistent_scan_hits            = scan_cache_statistics.hits;
    frontend_statistics.persistent_scan_misses          = scan_cache_statistics.misses;
    frontend_statistics.persistent_scan_uncacheable     = scan_cache_statistics.uncacheable;
    frontend_statistics.persistent_scan_absent          = scan_cache_statistics.absent;
    frontend_statistics.persistent_scan_refresh         = scan_cache_statistics.refresh;
    frontend_statistics.persistent_scan_version         = scan_cache_statistics.version;
    frontend_statistics.persistent_scan_recipe          = scan_cache_statistics.recipe;
    frontend_statistics.persistent_scan_corrupt         = scan_cache_statistics.corrupt;
    frontend_statistics.persistent_scan_environment     = scan_cache_statistics.environment;
    frontend_statistics.persistent_scan_context         = scan_cache_statistics.context;
    frontend_statistics.persistent_scan_source          = scan_cache_statistics.source;
    frontend_statistics.persistent_scan_file_dependency = scan_cache_statistics.file_dependency;
    frontend_statistics.persistent_scan_include_lookup  = scan_cache_statistics.include_lookup;
    frontend_statistics.persistent_scan_embed_lookup    = scan_cache_statistics.embed_lookup;
    frontend_statistics.persistent_scan_external_macro  = scan_cache_statistics.external_macro;
    frontend_statistics.persistent_scan_receipt         = scan_cache_statistics.receipt;
    frontend_statistics.persistent_fingerprint_requests =
        scan_cache_statistics.fingerprint_requests;
    frontend_statistics.persistent_fingerprint_hits   = scan_cache_statistics.fingerprint_hits;
    frontend_statistics.persistent_fingerprint_builds = scan_cache_statistics.fingerprint_builds;
    frontend_statistics.persistent_fingerprint_waits  = scan_cache_statistics.fingerprint_waits;
    frontend_statistics.persistent_fingerprint_wait   = scan_cache_statistics.fingerprint_wait;
    auto scanned                                      = scans.len();
    remaining_scan_scope.finish();
    emit_build_preparation(
        request.observer,
        package.name.as_str(),
        layout.output(),
        deferred_scan_finalize.saturating_add(remaining_finalize_started.elapsed()),
        BuildPreparationSummary::ScanFinalize(units.len(), scan_graph_statistics.headers));

    emit_attribute_warnings(package, units, scans, safety);

    auto initial_plan_scope = stage_timing.scope(BuildStage::CompilePlan);
    auto materialized = materialize_build_actions(package,
                                                  layout,
                                                  toolchain,
                                                  bmi_format,
                                                  units,
                                                  scans,
                                                  rstd::move(semantic_graph),
                                                  project.documentation_targets.is_empty()
                                                      ? selected_targets.as_slice()
                                                      : project.documentation_targets.as_slice(),
                                                  request.result,
                                                  request.observer,
                                                  safety);
    if (materialized.is_err()) return Err(rstd::move(materialized).unwrap_err());
    auto actions             = rstd::move(materialized).unwrap();
    actions.compile.database = rstd::move(compilation_database);
    auto documentation_units = rstd::move(actions.documentation);
    for (auto& unit : documentation_units)
        unit.language_standard = project.configuration.language_standard.clone();
    if (plugin_host.is_some()) {
        for (auto& unit : plugin_host->documentation_units) {
            auto requested = false;
            for (const auto& target : project.documentation_targets)
                if (target == unit.target) requested = true;
            if (requested) documentation_units.push(rstd::move(unit));
        }
    }
    auto documentation_retained = documentation_retained_bytes(documentation_units);
    initial_plan_scope.finish();

    auto prerequisite_selection = Vec<u8>::with_capacity(actions.compile.nodes.len());
    auto prerequisite_identities =
        Vec<Option<CachedArtifactIdentity>>::with_capacity(actions.compile.nodes.len());
    for (auto unit = cpp::UnitId {}; unit < actions.compile.nodes.len(); ++unit) {
        if (unit < object_identities.len() && object_identities[unit].is_some()) {
            prerequisite_selection.push(u8(1));
            prerequisite_identities.push(rstd::move(object_identities[unit]));
        } else {
            prerequisite_selection.push(u8 {});
            prerequisite_identities.emplace_back();
        }
    }

    object_identities   = rstd::move(prerequisite_identities);
    auto compile_tests  = Vec<CompileTestExecution>::make();
    auto plugin_targets = Vec<u8>::with_capacity(package.targets.len());
    for (auto target = cpp::TargetId {}; target < package.targets.len(); ++target) {
        plugin_targets.push(u8 {});
    }
    auto pending_plugin_targets = Vec<cpp::TargetId>::make();
    for (auto target : package_plan.target_order) {
        if (package.targets[target].artifact_kind == cpp::ArtifactKind::CompilerPlugin) {
            pending_plugin_targets.emplace_back(target);
        }
    }
    while (! pending_plugin_targets.is_empty()) {
        const auto target = rstd::move(pending_plugin_targets.pop()).unwrap_unchecked();
        if (plugin_targets[target] != u8 {}) continue;
        plugin_targets[target] = u8(1);
        for (const auto& input : package_plan.link_inputs[target]) {
            if (input.is_Target()) pending_plugin_targets.emplace_back(input.as_Target().target);
        }
    }

    auto provider_targets = Vec<u8>::with_capacity(package.targets.len());
    for (auto target = cpp::TargetId {}; target < package.targets.len(); ++target)
        provider_targets.emplace_back(u8 {});
    for (auto target : package_plan.target_order) {
        if (package.targets[target].artifact_kind != cpp::ArtifactKind::ProcMacroProvider) continue;
        provider_targets[target] = u8(1);
        for (const auto& input : package_plan.link_inputs[target])
            if (input.is_Target()) provider_targets[input.as_Target().target] = u8(1);
    }

    auto plugin_roots   = Vec<cpp::UnitId>::make();
    auto provider_roots = Vec<cpp::UnitId>::make();
    for (auto target : package_plan.target_order) {
        if (plugin_targets[target] != u8 {}) {
            for (auto unit : target_units[target]) plugin_roots.emplace_back(unit);
        }
        if (provider_targets[target] != u8 {}) {
            for (auto unit : target_units[target]) provider_roots.emplace_back(unit);
        }
    }
    auto plugin_selection    = compile_plan_prerequisite_closure(actions.compile, plugin_roots);
    auto completed_selection = prerequisite_selection.clone();
    for (auto unit = cpp::UnitId {}; unit < completed_selection.len(); ++unit) {
        if (plugin_selection[unit] != u8 {}) completed_selection[unit] = u8(1);
    }
    if (! plugin_roots.is_empty()) {
        auto plugin_scope = stage_timing.scope(BuildStage::Plugin);
        rstd_try(prepare_plugins(actions.compile, package_plan.target_order));
        auto attached = attach_target_compiler_plugins(package,
                                                       package_plan,
                                                       target_units,
                                                       scans,
                                                       compiler_plugins,
                                                       toolchain,
                                                       actions.compile);
        if (attached.is_err()) return Err(rstd::move(attached).unwrap_err());
    } else if (! compiler_plugins.is_empty()) {
        auto attached = attach_target_compiler_plugins(package,
                                                       package_plan,
                                                       target_units,
                                                       scans,
                                                       compiler_plugins,
                                                       toolchain,
                                                       actions.compile);
        if (attached.is_err()) return Err(rstd::move(attached).unwrap_err());
    }

    auto analysis_ids   = Vec<cpp::UnitId>::make();
    auto analysis_units = Vec<AnalysisBuildUnit>::make();
    if (prepare_analysis) {
        analysis_ids =
            select_analysis_units(package, units.as_slice(), selected_targets.as_slice());
        analysis_units = rstd_try(materialize_analysis_units(package,
                                                             units,
                                                             scans,
                                                             actions.compile,
                                                             analysis_ids.as_slice(),
                                                             toolchain.compiler_identity()));
    }

    auto local_macro_products = Option<BuiltProcMacroProducts> {};
    auto available_aggregates = Vec<BuiltProcMacroAggregate>::make();
    if (plugin_host.is_some())
        for (const auto& aggregate : plugin_host->proc_macro_aggregates)
            available_aggregates.push(aggregate.clone());
    if (! provider_roots.is_empty()) {
        auto provider_selection =
            compile_plan_prerequisite_closure(actions.compile, provider_roots);
        for (auto unit = cpp::UnitId {}; unit < provider_selection.len(); ++unit)
            if (object_identities[unit].is_some()) provider_selection[unit] = u8 {};
        auto built        = rstd_try(execute_compile_plan_selection(package,
                                                                    units,
                                                                    actions.compile,
                                                                    provider_selection,
                                                                    rstd::move(object_identities),
                                                                    cache,
                                                                    toolchain.compile_executor(),
                                                                    request.observer,
                                                                    *compile_execution,
                                                                    stage_timing));
        object_identities = rstd::move(built.object_identities);
        compiled += built.compiled;
        reused += built.reused;
        compile_statistics.merge(built.statistics);
        for (auto target : package_plan.target_order) {
            if (provider_targets[target] == u8 {} || completed_targets[target] != u8 {}) continue;
            auto archive_scope        = stage_timing.scope(BuildStage::Archive);
            library_paths[target]     = Some(rstd_try(build_archive_target(request,
                                                                           layout,
                                                                           toolchain,
                                                                           archive_cache,
                                                                           package.targets[target],
                                                                           units,
                                                                           target_units[target],
                                                                           object_identities,
                                                                           build_timing)));
            completed_targets[target] = u8(1);
        }
        local_macro_products =
            Some(rstd_try(build_proc_macro_aggregates(project.configuration,
                                                      project.platform,
                                                      layout,
                                                      toolchain,
                                                      package,
                                                      package_plan,
                                                      library_paths,
                                                      compiler_plugins,
                                                      project.proc_macro_aggregates)));
        for (const auto& aggregate : local_macro_products->aggregates)
            available_aggregates.push(aggregate.clone());
    }
    prerequisite_identities = rstd::move(object_identities);
    prerequisite_selection.clear();
    for (const auto& identity : prerequisite_identities)
        prerequisite_selection.push(identity.is_some() ? u8(1) : u8 {});
    object_identities = rstd::move(prerequisite_identities);
    if (! available_aggregates.is_empty())
        rstd_try(attach_proc_macro_plugins(
            package, package_plan, target_units, available_aggregates, toolchain, actions.compile));
    if (prepare_analysis) {
        if (! available_aggregates.is_empty()) {
            for (usize index {}; index < analysis_ids.len(); ++index) {
                const auto* invocation =
                    compile_plan_invocation(actions.compile, analysis_ids[index]);
                if (invocation != nullptr) analysis_units[index].invocation = invocation->clone();
            }
        }
        auto bmi_roots = Vec<cpp::UnitId>::make();
        for (auto unit : analysis_ids)
            for (auto dependency : actions.compile.nodes[unit].prerequisites)
                bmi_roots.emplace_back(dependency);
        auto bmi_selection = compile_plan_prerequisite_closure(actions.compile, bmi_roots);
        for (auto unit = cpp::UnitId {}; unit < bmi_selection.len(); ++unit)
            if (actions.compile.nodes[unit].completed || object_identities[unit].is_some())
                bmi_selection[unit] = u8 {};
        rstd_try(execute_compile_plan_selection(package,
                                                units,
                                                actions.compile,
                                                bmi_selection,
                                                rstd::move(object_identities),
                                                cache,
                                                toolchain.compile_executor(),
                                                request.observer,
                                                *compile_execution,
                                                stage_timing));
        return Ok(BuildOutcome::Analysis(PreparedAnalysisBuild {
            .units       = rstd::move(analysis_units),
            .android_sdk = rstd::move(project.android_sdk),
            .output_lock = layout.output_lock()->clone(),
        }));
    }
    rstd_try(sync_compilation_database(actions.compile, units, layout));
    if (safety != nullptr) {
        auto effect_units = prepare_safety_effect_units(actions.compile, units, object_identities);
        if (! effect_units.is_empty()) {
            auto selection = Vec<u8>::with_capacity(actions.compile.nodes.len());
            for (auto unit = cpp::UnitId {}; unit < actions.compile.nodes.len(); ++unit)
                selection.push(object_identities[unit].is_none() ? u8(1) : u8 {});
            auto checked = rstd_try(execute_compile_plan_selection(package,
                                                                   units,
                                                                   actions.compile,
                                                                   selection,
                                                                   rstd::move(object_identities),
                                                                   cache,
                                                                   toolchain.compile_executor(),
                                                                   request.observer,
                                                                   *compile_execution,
                                                                   stage_timing));
            object_identities = rstd::move(checked.object_identities);
            compiled += checked.compiled;
            reused += checked.reused;
            compile_statistics.merge(checked.statistics);
            const auto& compile_timing = checked.timing.timing(BuildOperation::Compile);
            if (compile_timing.count != usize {})
                build_timing.record(BuildOperation::Compile, compile_timing.total);
            for (auto& test : checked.compile_tests) compile_tests.push(rstd::move(test));
            auto safety_scope = stage_timing.scope(BuildStage::Plugin);
            rstd_try(check_safety_effects(toolchain,
                                          *safety,
                                          layout.output(),
                                          effect_units,
                                          object_identities,
                                          *compile_execution));
        }
    }
    const BuiltArtifact* configured_artifact_processor = nullptr;
    if (project.configuration.toolchain.wasm.is_some() &&
        project.configuration.toolchain.wasm->processor.is_some()) {
        if (plugin_host.is_none()) {
            return Err(BuildError::Message(
                "configured artifact processor was not built for the host"_Str));
        }
        const auto& package_name = *project.configuration.toolchain.wasm->processor;
        for (const auto& candidate : plugin_host->product.artifacts) {
            if (candidate.target.package != package_name.as_str() ||
                candidate.kind != cpp::ArtifactKind::Executable) {
                continue;
            }
            if (configured_artifact_processor != nullptr) {
                return Err(BuildError::Message(rstd::format(
                    "artifact processor package '{}' produced more than one host executable",
                    package_name.as_str())));
            }
            configured_artifact_processor = rstd::addressof(candidate);
        }
        if (configured_artifact_processor == nullptr) {
            return Err(BuildError::Message(
                rstd::format("artifact processor package '{}' did not produce a host executable",
                             package_name.as_str())));
        }
    }
    const auto selected_product =
        [&selected_targets](const lito::package::PackageTargetId& target) {
            return selected_targets.iter().any([&](auto selected) {
                return (*selected) == target;
            });
        };
    auto extended = extend_native_action_graph(native_graph,
                                               package,
                                               package_plan,
                                               layout,
                                               native_format,
                                               units,
                                               target_units,
                                               actions.compile,
                                               package_plan.target_order.as_slice(),
                                               execution_domain,
                                               request.observer);
    if (extended.is_err()) return Err(rstd::move(extended).unwrap_err());

    const auto installing =
        ! prepared_defaults && request.purpose == lito::package::PackageSelectionPurpose::Install;
    auto execute_target = [&](BuildActionId,
                              cpp::TargetId   target,
                              BuildActionKind kind,
                              BuiltArtifact*  previous = nullptr) -> BuildResult<empty> {
        const auto& target_spec = package.targets[target];
        if (kind == BuildActionKind::Archive) {
            auto archive_scope = stage_timing.scope(BuildStage::Archive);
            auto archived      = build_archive_target(request,
                                                      layout,
                                                      toolchain,
                                                      archive_cache,
                                                      target_spec,
                                                      units,
                                                      target_units[target],
                                                      object_identities,
                                                      build_timing);
            if (archived.is_err()) return Err(rstd::move(archived).unwrap_err());
            auto archive_path     = rstd::move(archived).unwrap();
            library_paths[target] = Some(archive_path.clone());
            artifacts.push(BuiltArtifact {
                .target = target_spec.id.clone(),
                .kind   = target_spec.artifact_kind,
                .format = lito::artifact::Format::Archive,
                .primary =
                    BuiltArtifactFile {
                        .role         = ArtifactFileRole::LinkInput,
                        .path         = rstd::move(archive_path),
                        .content_type = "application/x-archive"_Str,
                    },
                .package_root  = target_spec.root.clone(),
                .link_identity = String::make(),
            });
            return Ok(empty {});
        }

        auto                                link_scope      = stage_timing.scope(BuildStage::Link);
        const RequestedArtifactLinkVariant* install_variant = nullptr;
        if (artifact_link_variants != nullptr)
            for (const auto& requested : *artifact_link_variants) {
                if (requested.target != target_spec.id) continue;
                if (install_variant != nullptr) {
                    return Err(BuildError::Message(rstd::format(
                        "target '{}' has more than one requested install link variant",
                        lito::package::package_target_id_text(target_spec.id).as_str())));
                }
                install_variant = rstd::addressof(requested);
            }
        const auto process_artifact =
            configured_artifact_processor != nullptr && selected_product(target_spec.id);
        auto output_override = Option<PathBuf> {};
        if (process_artifact) {
            output_override = Some(
                layout.artifact_processor_raw(target_spec.id, target_spec.artifact_name.as_str()));
        }
        auto target_identity = lito::package::package_target_id_text(target_spec.id);
        auto linked          = build_link_target(request,
                                                 layout,
                                                 toolchain,
                                                 project.platform,
                                                 project.configuration,
                                                 package,
                                                 package_plan,
                                                 target,
                                                 units,
                                                 target_units,
                                                 library_paths,
                                                 stripper,
                                                 build_timing,
                                                 install_variant,
                                                 rstd::move(output_override),
                                                 installing && selected_product(target_spec.id));
        if (linked.is_err()) return Err(rstd::move(linked).unwrap_err());
        auto artifact = rstd::move(linked).unwrap();
        link_scope.finish();
        if (process_artifact) {
            emit(request,
                 BuildEventKind::ArtifactProcess,
                 target_identity.as_str(),
                 artifact.primary.path.as_path());
            auto process_started = rstd::time::Instant::now();
            auto process_scope   = stage_timing.scope(BuildStage::ArtifactProcess);
            auto processed =
                execute_artifact_processor(rstd::move(artifact),
                                           *configured_artifact_processor,
                                           *project.configuration.toolchain.wasm,
                                           layout,
                                           process_environment,
                                           package_plan.profile->name.as_str(),
                                           project.platform.effective_target.triple.as_str());
            if (processed.is_err()) {
                return Err(rstd::into<BuildError>(rstd::move(processed).unwrap_err()));
            }
            auto process_elapsed = process_started.elapsed();
            build_timing.record(BuildOperation::ArtifactProcess, process_elapsed);
            if (processed->reused) {
                emit(request,
                     BuildEventKind::ArtifactProcessReuse,
                     target_identity.as_str(),
                     processed->artifact.primary.path.as_path());
            }
            artifact = rstd::move(processed).unwrap().artifact;
        }
        if (previous != nullptr) {
            *previous = rstd::move(artifact);
        } else {
            artifacts.push(rstd::move(artifact));
        }
        return Ok(empty {});
    };
    auto complete_execution_targets = Vec<cpp::TargetId>::make();
    auto native_execution           = execute_native_action_graph(native_graph,
                                                                  package,
                                                                  units,
                                                                  actions.compile,
                                                                  object_identities,
                                                                  cache,
                                                                  toolchain.compile_executor(),
                                                                  request.observer,
                                                                  *compile_execution,
                                                                  compile_progress,
                                                                  completed_targets,
                                                                  complete_execution_targets,
                                                                  execute_target,
                                                                  stage_timing);
    if (native_execution.is_err()) return Err(rstd::move(native_execution).unwrap_err());
    if (installing || (artifact_link_variants != nullptr && ! artifact_link_variants->is_empty())) {
        for (auto target : package_plan.target_order) {
            if (completed_targets[target] == u8 {}) continue;
            const auto& target_id = package.targets[target].id;
            if (! selected_product(target_id)) continue;
            const auto requested = artifact_link_variants != nullptr &&
                                   artifact_link_variants->iter().any([&](auto variant) {
                                       return variant->target == target_id;
                                   });
            for (auto& artifact : artifacts) {
                if (artifact.target != target_id) continue;
                if (requested || (installing && artifact.has_build_runpath)) {
                    rstd_try(execute_target(BuildActionId {},
                                            target,
                                            BuildActionKind::Link,
                                            rstd::addressof(artifact)));
                }
                break;
            }
        }
    }
    compiled += native_execution->compiled;
    reused += native_execution->reused;
    for (auto& test : native_execution->compile_tests) compile_tests.push(rstd::move(test));
    compile_statistics.merge(native_execution->statistics);
    compile_statistics.documentation_units          = documentation_units.len();
    compile_statistics.documentation_retained_bytes = documentation_retained;
    const auto& compile_timing = native_execution->timing.timing(BuildOperation::Compile);
    if (compile_timing.count != usize {}) {
        build_timing.record(BuildOperation::Compile, compile_timing.total);
    }
    auto projected_artifacts = Vec<BuiltArtifact>::make();
    for (auto target : selected->product_targets) {
        const auto& spec     = package.targets[target];
        auto        recorded = false;
        for (auto& artifact : artifacts) {
            if (artifact.target != spec.id) continue;
            projected_artifacts.push(rstd::move(artifact));
            recorded = true;
            break;
        }
        if (recorded || library_paths[target].is_none()) continue;
        projected_artifacts.push(BuiltArtifact {
            .target = spec.id.clone(),
            .kind   = spec.artifact_kind,
            .format = lito::artifact::Format::Archive,
            .primary =
                BuiltArtifactFile {
                    .role         = ArtifactFileRole::LinkInput,
                    .path         = library_paths[target]->clone(),
                    .content_type = "application/x-archive"_Str,
                },
            .package_root  = spec.root.clone(),
            .link_identity = String::make(),
        });
    }
    artifacts                 = rstd::move(projected_artifacts);
    auto cache_finish_started = rstd::time::Instant::now();
    for (auto target : package_plan.target_order) {
        auto records = Vec<PathBuf>::with_capacity(target_units[target].len());
        for (auto unit : target_units[target]) {
            if (units[unit].unit.compile_test == nullptr ||
                units[unit].unit.compile_test->outcome ==
                    lito::manifest::CompileTestOutcome::Success) {
                records.push(units[unit].unit.cache_record.clone());
            }
            if (units[unit].unit.compile_test_record.is_some()) {
                records.push((*units[unit].unit.compile_test_record).clone());
            }
        }
        if (package.targets[target].artifact_kind == cpp::ArtifactKind::StaticLibrary ||
            package.targets[target].artifact_kind == cpp::ArtifactKind::CompilerPlugin ||
            package.targets[target].artifact_kind == cpp::ArtifactKind::ProcMacroProvider ||
            package.targets[target].artifact_kind == cpp::ArtifactKind::AttachmentArchive) {
            records.push(layout.cache_archive(package.targets[target].id));
        }
        auto finished = cache.finish_target(layout, package.targets[target].id, records);
        if (finished.is_err()) {
            return Err(rstd::into<BuildError>(rstd::move(finished).unwrap_err()));
        }
    }
    stage_timing.record(BuildStage::CompileCacheFinish, cache_finish_started.elapsed());

    if (project.configuration.toolchain.wasm.is_some()) {
        for (auto target : package_plan.target_order) {
            const auto& target_spec = package.targets[target];
            if (target_spec.artifact_kind != cpp::ArtifactKind::StaticLibrary ||
                ! selected_product(target_spec.id)) {
                continue;
            }
            if (library_paths[target].is_none()) {
                return Err(BuildError::Message(rstd::format(
                    "selected static WebAssembly target '{}' has no archive link input",
                    lito::package::package_target_id_text(target_spec.id).as_str())));
            }
            auto artifact_index = Option<usize> {};
            for (usize index {}; index < artifacts.len(); ++index) {
                if (artifacts[index].target != target_spec.id ||
                    artifacts[index].kind != cpp::ArtifactKind::StaticLibrary) {
                    continue;
                }
                if (artifact_index.is_some()) {
                    return Err(BuildError::Message(rstd::format(
                        "selected static WebAssembly target '{}' produced duplicate archives",
                        lito::package::package_target_id_text(target_spec.id).as_str())));
                }
                artifact_index = Some(index);
            }
            if (artifact_index.is_none()) {
                return Err(BuildError::Message(
                    rstd::format("selected static WebAssembly target '{}' was not recorded",
                                 lito::package::package_target_id_text(target_spec.id).as_str())));
            }
            auto module_name =
                lito::artifact::product_name(lito::artifact::ProductKind::SharedLibrary,
                                             target_spec.archive_stem.as_str(),
                                             project.platform.effective_target);
            auto module_path =
                configured_artifact_processor != nullptr
                    ? layout.artifact_processor_raw(target_spec.id, module_name.as_str())
                    : layout.shared_library(target_spec.id, module_name.as_str());
            auto link_inputs = Vec<ResolvedLinkInput>::make();
            link_inputs.push(ResolvedLinkInput::Archive(LinkArchive {
                .path = (*library_paths[target]).clone(),
                .mode = LinkArchiveMode::Whole,
            }));
            auto appended_inputs = append_target_link_inputs(package,
                                                             package_plan,
                                                             target,
                                                             library_paths,
                                                             lito::artifact::Format::WebAssembly,
                                                             link_inputs);
            if (appended_inputs.is_err()) {
                return Err(rstd::move(appended_inputs).unwrap_err());
            }
            const auto& language_lto = target_spec.language == lito::manifest::PackageLanguage::C
                                           ? package_plan.profile->c.common.codegen.lto
                                           : package_plan.profile->cpp.common.codegen.lto;
            const auto& link_lto     = package_plan.profile->link_lto.is_some()
                                           ? Option<lito::manifest::Lto> {}
                                           : language_lto;
            const auto& microsoft_runtime_library =
                target_spec.language == lito::manifest::PackageLanguage::C
                    ? package_plan.profile->c.common.microsoft_runtime_library
                    : package_plan.profile->cpp.common.microsoft_runtime_library;
            auto link_context = LinkTargetContext {
                .platform                  = project.platform.clone(),
                .language                  = target_spec.language,
                .standard_library          = package_plan.profile->cpp.abi.standard_library,
                .standard_library_runtime  = project.configuration.standard_library_runtime,
                .microsoft_runtime_library = microsoft_runtime_library,
                .link_standard_library     = target_spec.link_stdlib,
                .wasm                      = Some(project.configuration.toolchain.wasm->clone()),
            };
            auto target_identity = lito::package::package_target_id_text(target_spec.id);
            emit(request, BuildEventKind::Link, target_identity.as_str(), module_path.as_path());
            auto link_started      = rstd::time::Instant::now();
            auto link_requirements = package_plan.link_requirements[target].clone();
            auto linked            = toolchain.link_executable(module_path.as_path(),
                                                               Vec<PathBuf>::make(),
                                                               link_inputs,
                                                               link_context,
                                                               link_lto,
                                                               link_requirements,
                                                               package_plan.linker_options[target],
                                                               target_spec.root.as_path());
            if (linked.is_err()) {
                return Err(rstd::into<BuildError>(rstd::move(linked).unwrap_err()));
            }
            build_timing.record(BuildOperation::Link, *linked);
            stage_timing.record(BuildStage::Link, link_started.elapsed());

            auto archive_file       = rstd::move(artifacts[*artifact_index].primary);
            archive_file.publish    = false;
            auto module_artifact    = rstd::move(artifacts[*artifact_index]);
            module_artifact.format  = lito::artifact::Format::WebAssembly;
            module_artifact.primary = BuiltArtifactFile {
                .role         = ArtifactFileRole::Runtime,
                .path         = rstd::move(module_path),
                .content_type = "application/wasm"_Str,
            };
            auto link_identity = "lito-built-wasm-static-root-v1\n"_Str;
            link_identity.push_str(toolchain.linker_identity().build_identity.as_str());
            link_identity.push_ascii('\n');
            link_identity.push_str(project.platform.effective_target.triple.as_str());
            link_identity.push_ascii('\n');
            link_identity.push_str(target_identity.as_str());
            link_identity.push_ascii('\n');
            link_identity.push_str(target_spec.package_source_identity.as_str());
            module_artifact.link_identity = rstd::move(link_identity);
            if (configured_artifact_processor != nullptr) {
                emit(request,
                     BuildEventKind::ArtifactProcess,
                     target_identity.as_str(),
                     module_artifact.primary.path.as_path());
                auto process_started = rstd::time::Instant::now();
                auto processed =
                    execute_artifact_processor(rstd::move(module_artifact),
                                               *configured_artifact_processor,
                                               *project.configuration.toolchain.wasm,
                                               layout,
                                               process_environment,
                                               package_plan.profile->name.as_str(),
                                               project.platform.effective_target.triple.as_str());
                if (processed.is_err()) {
                    return Err(rstd::into<BuildError>(rstd::move(processed).unwrap_err()));
                }
                auto process_elapsed = process_started.elapsed();
                build_timing.record(BuildOperation::ArtifactProcess, process_elapsed);
                stage_timing.record(BuildStage::ArtifactProcess, process_elapsed);
                if (processed->reused) {
                    emit(request,
                         BuildEventKind::ArtifactProcessReuse,
                         target_identity.as_str(),
                         processed->artifact.primary.path.as_path());
                }
                module_artifact = rstd::move(processed).unwrap().artifact;
            }
            module_artifact.companions.push(rstd::move(archive_file));
            artifacts[*artifact_index] = rstd::move(module_artifact);
        }
    }

    auto proc_macro_products =
        local_macro_products.is_some()
            ? BuildResult<BuiltProcMacroProducts>(Ok(rstd::move(local_macro_products).unwrap()))
            : build_proc_macro_aggregates(project.configuration,
                                          project.platform,
                                          layout,
                                          toolchain,
                                          package,
                                          package_plan,
                                          library_paths,
                                          compiler_plugins,
                                          project.proc_macro_aggregates);
    if (proc_macro_products.is_err()) {
        return Err(rstd::move(proc_macro_products).unwrap_err());
    }
    auto built_proc_macro_products = rstd::move(proc_macro_products).unwrap();
    auto proc_macro_providers      = rstd::move(built_proc_macro_products.providers);
    auto proc_macro_aggregates     = rstd::move(built_proc_macro_products.aggregates);
    for (const auto& provider : proc_macro_providers) {
        auto recorded = false;
        for (auto target = cpp::TargetId {}; target < package.targets.len(); ++target) {
            if (package.targets[target].id == provider.target) {
                if (library_paths[target].is_none() ||
                    library_paths[target]->as_path() != provider.archive.as_path()) {
                    return Err(BuildError::Message(
                        "proc-macro provider product does not match its target archive"_Str));
                }
                recorded = true;
                break;
            }
        }
        if (! recorded) {
            return Err(
                BuildError::Message("proc-macro provider product has no package target"_Str));
        }
    }
    if (plugin_host.is_some()) {
        for (const auto& provider : plugin_host->proc_macro_providers) {
            proc_macro_providers.push(provider.clone());
        }
        for (const auto& aggregate : plugin_host->proc_macro_aggregates) {
            proc_macro_aggregates.push(aggregate.clone());
        }
    }
    auto product_proc_macro_providers  = proc_macro_providers.iter()
                                             .map([](auto provider) {
                                                return provider->clone();
                                             })
                                             .collect<Vec<BuiltProcMacroProvider>>();
    auto product_proc_macro_aggregates = proc_macro_aggregates.iter()
                                             .map([](auto aggregate) {
                                                 return aggregate->clone();
                                             })
                                             .collect<Vec<BuiltProcMacroAggregate>>();
    auto product_compiler_plugins      = compiler_plugins.iter()
                                             .map([](auto plugin) {
                                            return plugin->clone();
                                             })
                                             .collect<Vec<BuiltCompilerPlugin>>();

    for (auto& artifact : artifacts) {
        for (const auto& target : package.targets) {
            if (target.id != artifact.target) continue;
            auto directory = layout.generated_package_directory(target.id.package.as_str());
            if (directory.is_err()) {
                return Err(rstd::into<BuildError>(rstd::move(directory).unwrap_err()));
            }
            for (const auto& generated : target.generated_artifacts) {
                if (generated.role != cpp::GeneratedArtifactRole::Metadata) continue;
                artifact.companions.push(BuiltArtifactFile {
                    .role             = ArtifactFileRole::Metadata,
                    .path             = directory->join(generated.path.as_path()),
                    .content_type     = "application/octet-stream"_Str,
                    .content_identity = generated.action_identity.clone(),
                    .publish          = false,
                    .generated_path   = generated.path.clone(),
                });
            }
        }
    }

    auto product = CompletedBuildProduct {
        .conditions = rstd::move(project.conditions),
        .profile    = package_plan.profile->name.clone(),
        .target     = project.platform.effective_target.triple.clone(),
        .target_kind =
            String::make(project.configuration.target.is_Android() ? "android"_str : "default"_str),
        .android_abi           = project.platform.android_abi.is_some()
                                     ? project.platform.android_abi->clone()
                                     : String::make(),
        .android_minimum_api   = project.platform.android_minimum_api.is_some()
                                     ? *project.platform.android_minimum_api
                                     : u32 {},
        .base_directory        = PathBuf::from(layout.base_directory()),
        .build_directory       = PathBuf::from(layout.output()),
        .artifacts             = rstd::move(artifacts),
        .compiler_plugins      = rstd::move(product_compiler_plugins),
        .proc_macro_providers  = rstd::move(product_proc_macro_providers),
        .proc_macro_aggregates = rstd::move(product_proc_macro_aggregates),
        .target_runtimes       = rstd::move(project.target_runtimes),
        .external_assets       = rstd::move(project.external_assets),
    };
    emit(request,
         BuildEventKind::ProductFinalize,
         product.profile.as_str(),
         product.base_directory.as_path());
    auto completed_product = stage_timing.measure(BuildStage::ProductFinalize, [&] {
        return finalize_completed_build_product(rstd::move(product));
    });
    if (completed_product.is_err()) {
        return Err(rstd::into<BuildError>(rstd::move(completed_product).unwrap_err()));
    }

    return Ok(BuildOutcome::Product(BuildSummary {
        .product                    = rstd::move(completed_product).unwrap(),
        .compilation_database       = layout.compilation_database(),
        .package                    = package.name.clone(),
        .selected_targets           = rstd::move(selected_targets),
        .selected_packages          = rstd::move(selected_packages),
        .runtime_resources          = rstd::move(runtime_resources),
        .external_source_provenance = rstd::move(project.external_source_provenance),
        .platform                   = project.platform.clone(),
        .language_standard          = project.configuration.language_standard.clone(),
        .scanned                    = scanned,
        .compiled                   = compiled,
        .reused                     = reused,
        .frontend                   = frontend_statistics,
        .scan_graph                 = scan_graph_statistics,
        .toolchain                  = toolchain.statistics(),
        .scan_profile               = rstd::move(scan_profile),
        .compile_execution          = compile_statistics,
        .stage_timing               = rstd::move(stage_timing),
        .external_preparation       = rstd::move(preparation_timing),
        .build_timing               = rstd::move(build_timing),
        .compile_tests              = rstd::move(compile_tests),
        .script                     = rstd::move(script_report),
        .compiler                   = toolchain.compiler_identity().clone(),
        .documentation_units        = rstd::move(documentation_units),
        .compiler_plugins           = rstd::move(compiler_plugins),
        .proc_macro_providers       = rstd::move(proc_macro_providers),
        .proc_macro_aggregates      = rstd::move(proc_macro_aggregates),
    }));
}

auto build_impl(const BuildRequest&                       request,
                lito::tools::ToolResolver&                tool_resolver,
                Option<lito::workspace::WorkspaceCatalog> catalog,
                Option<PreparedBuildProject>              prepared,
                BuildStageTimingReport                    stage_timing,
                bool                                      prepared_defaults,
                Option<ResolvedBuildProject>              resolved_build,
                const BuildOutputLock*                    inherited_output_lock,
                BuildCacheMaintenance* cache_maintenance) -> BuildResult<BuildSummary> {
    auto maintenance = BuildCacheMaintenance(request);
    auto outcome     = rstd_try(execute_build(
        request,
        tool_resolver,
        rstd::move(catalog),
        rstd::move(prepared),
        rstd::move(stage_timing),
        prepared_defaults,
        rstd::move(resolved_build),
        false,
        inherited_output_lock,
        cache_maintenance == nullptr ? rstd::addressof(maintenance) : cache_maintenance));
    return Ok(rstd::move(outcome).as_Product().summary);
}

auto prepare_analysis_build(const BuildRequest& request, lito::tools::ToolResolver& tool_resolver)
    -> BuildResult<PreparedAnalysisBuild> {
    auto outcome = rstd_try(execute_build(
        request, tool_resolver, None(), None(), BuildStageTimingReport {}, false, None(), true));
    return Ok(rstd::move(outcome).as_Analysis().prepared);
}

auto build_with_environment(const BuildRequest&               request,
                            const ResolvedProcessEnvironment& process_environment)
    -> BuildResult<BuildSummary> {
    auto tool_resolver = lito::tools::ToolResolver(
        process_environment, request.tools.clone(), request.tool_reporter);
    return build_with_tool_resolver(request, tool_resolver);
}

auto build_with_tool_resolver(const BuildRequest& request, lito::tools::ToolResolver& tool_resolver)
    -> BuildResult<BuildSummary> {
    auto total_started = rstd::time::Instant::now();
    auto summary = build_impl(request, tool_resolver, None(), None(), BuildStageTimingReport {});
    if (summary.is_err()) return Err(rstd::move(summary).unwrap_err());
    summary->stage_timing.record(BuildStage::Total, total_started.elapsed());
    return summary;
}

auto build_resolved_project(BuildRequest request, lito::workspace::ResolvedProjectEntry project)
    -> BuildResult<BuildSummary> {
    auto total_started     = rstd::time::Instant::now();
    request.selection.root = rstd::move(project.root);
    auto stage_timing      = BuildStageTimingReport {};
    auto environment       = stage_timing.measure(BuildStage::Environment, [&] {
        return ResolvedProcessEnvironment::resolve(request.environment);
    });
    if (environment.is_err()) {
        return Err(rstd::into<BuildError>(rstd::move(environment).unwrap_err()));
    }
    auto tool_resolver =
        lito::tools::ToolResolver(*environment, request.tools.clone(), request.tool_reporter);
    auto summary = build_impl(request,
                              tool_resolver,
                              Some(rstd::move(project.catalog)),
                              None(),
                              rstd::move(stage_timing));
    if (summary.is_err()) return Err(rstd::move(summary).unwrap_err());
    summary->stage_timing.record(BuildStage::Total, total_started.elapsed());
    return summary;
}

auto build_prepared_project(const BuildRequest&        request,
                            lito::tools::ToolResolver& tool_resolver,
                            PreparedBuildProject       project) -> BuildResult<BuildSummary> {
    auto total_started = rstd::time::Instant::now();
    auto summary       = build_impl(
        request, tool_resolver, None(), Some(rstd::move(project)), BuildStageTimingReport {});
    if (summary.is_err()) return Err(rstd::move(summary).unwrap_err());
    summary->stage_timing.record(BuildStage::Total, total_started.elapsed());
    return summary;
}

namespace
{
auto build_and_publish(const BuildRequest&                       request,
                       Option<lito::workspace::WorkspaceCatalog> catalog,
                       Option<ResolvedBuildProject>              resolved            = None(),
                       const ResolvedProcessEnvironment*         process_environment = nullptr)
    -> BuildResult<BuildSummary> {
    auto total_started = rstd::time::Instant::now();
    if (request.selection.root.is_empty()) {
        return Err(BuildError::Message("build project root is required"_Str));
    }
    const auto profile =
        request.profile.is_some()
            ? request.profile->clone()
            : lito::manifest::BuildProfileName {
                  .value = String::make(request.purpose ==
                                                lito::package::PackageSelectionPurpose::Benchmark
                                            ? "release"_str
                                            : "debug"_str),
              };
    auto base_directory = BuildDirectory::resolve(
        request.selection.root.as_path(), request.build_directory.as_path(), profile.as_str());
    const auto  default_build_cache = config::UserBuildCacheConfig {};
    const auto& build_cache =
        request.registries.is_some() ? request.registries->build_cache() : default_build_cache;
    auto output_lock  = rstd_try(BuildOutputLock::acquire(request.selection.root.as_path(),
                                                          base_directory.path(),
                                                          build_cache.resolve_directory().ok()));
    auto stage_timing = BuildStageTimingReport {};
    auto publication  = stage_timing.measure(BuildStage::ProductBegin, [&] {
        return begin_build_product_publication(request.selection.root.as_path(),
                                               request.build_directory.as_path(),
                                               profile.as_str(),
                                               request.configuration.target);
    });
    if (publication.is_err()) {
        return Err(rstd::into<BuildError>(rstd::move(publication).unwrap_err()));
    }
    auto environment = Option<ResolvedProcessEnvironment> {};
    if (process_environment == nullptr) {
        auto resolved_environment = stage_timing.measure(BuildStage::Environment, [&] {
            return ResolvedProcessEnvironment::resolve(request.environment);
        });
        if (resolved_environment.is_err()) {
            return Err(rstd::into<BuildError>(rstd::move(resolved_environment).unwrap_err()));
        }
        environment         = Some(rstd::move(resolved_environment).unwrap());
        process_environment = rstd::addressof(*environment);
    }
    auto tool_resolver = lito::tools::ToolResolver(
        *process_environment, request.tools.clone(), request.tool_reporter);
    auto summary = build_impl(request,
                              tool_resolver,
                              rstd::move(catalog),
                              None(),
                              rstd::move(stage_timing),
                              false,
                              rstd::move(resolved),
                              rstd::addressof(output_lock));
    if (summary.is_err()) return Err(rstd::move(summary).unwrap_err());
    emit(request,
         BuildEventKind::ProductPublish,
         summary->product.profile.as_str(),
         publication->state.as_path());
    auto completed = summary->stage_timing.measure(BuildStage::ProductPublish, [&] {
        return complete_build_product_publication(*publication, summary->product);
    });
    if (completed.is_err()) {
        return Err(rstd::into<BuildError>(rstd::move(completed).unwrap_err()));
    }
    summary->stage_timing.record(BuildStage::Total, total_started.elapsed());
    return Ok(rstd::move(summary).unwrap());
}
} // namespace

auto resolve_build_for_recipe(const BuildRequest&               request,
                              lito::workspace::WorkspaceCatalog catalog,
                              const ResolvedProcessEnvironment& environment)
    -> BuildResult<ResolvedBuildProject> {
    auto tool_resolver =
        lito::tools::ToolResolver(environment, request.tools.clone(), request.tool_reporter);
    auto profile   = request.profile.is_some()
                         ? request.profile->clone()
                         : lito::package::default_build_profile(request.purpose);
    auto execution = rstd_try(resolve_scan_execution(request.execution.scan));
    auto resolved  = resolve_build_project(
        request.selection,
        profile,
        request.configuration,
        request.sources,
        request.lock,
        request.cmake_build_overrides,
        tool_resolver,
        environment,
        request.locked,
        request.purpose,
        execution.jobs,
        request.observer,
        Some(rstd::move(catalog)),
        request.registries.is_some() ? rstd::addressof(*request.registries) : nullptr);
    if (resolved.is_err()) return Err(BuildError::Project(rstd::move(resolved).unwrap_err()));
    return Ok(rstd::move(resolved).unwrap());
}

auto build_and_publish_resolved_project(const BuildRequest&               request,
                                        const ResolvedProcessEnvironment& environment,
                                        ResolvedBuildProject project) -> BuildResult<BuildSummary> {
    return build_and_publish(
        request, None(), Some(rstd::move(project)), rstd::addressof(environment));
}

auto resolve_pack_script_dependencies(const BuildRequest&               request,
                                      lito::workspace::WorkspaceCatalog catalog,
                                      const ResolvedProcessEnvironment& environment,
                                      const CompletedBuildProduct&      product,
                                      ref<str> name) -> BuildResult<PackScriptDependencies> {
    auto target = parse_target_info(product.target.as_str());
    if (target.is_err()) {
        return Err(BuildError::Message(rstd::format("completed build target '{}' is invalid: {}",
                                                    product.target.as_str(),
                                                    rstd::move(target).unwrap_err())));
    }
    auto sources    = request.sources.clone();
    sources.network = lito::source::NetworkPolicy::Offline;
    sources.source_bundles.clear();
    auto selection = resolve_existing_project_selection(
        request.selection,
        request.purpose,
        sources,
        request.lock,
        *target,
        environment,
        usize(1),
        request.observer,
        Some(rstd::move(catalog)),
        request.registries.is_some() ? rstd::addressof(*request.registries) : nullptr,
        {},
        rstd::addressof(product.conditions));
    if (selection.is_err()) return Err(BuildError::Project(rstd::move(selection).unwrap_err()));
    auto dependencies = pack_script_dependencies(*selection, name);
    if (dependencies.is_err())
        return Err(BuildError::Package(rstd::move(dependencies).unwrap_err()));
    return Ok(rstd::move(dependencies).unwrap());
}

auto build_and_publish_resolved_project(BuildRequest                          request,
                                        lito::workspace::ResolvedProjectEntry project)
    -> BuildResult<BuildSummary> {
    request.selection.root = rstd::move(project.root);
    return build_and_publish(request, Some(rstd::move(project.catalog)));
}

auto build(const BuildRequest& request) -> BuildResult<BuildSummary> {
    return build_and_publish(request, None());
}

} // namespace lito
