module;
#include <rstd/enum.hpp>

export module lito.driver:build.event;

import rstd;
import lito.tools.cmake;
import lito.tools.cargo;
import lito.core;
import lito.toolchain;

using namespace rstd::prelude;
using namespace rstd::literals;

export namespace lito
{

enum class BuildEventKind
{
    Fetch,
    Extract,
    Scan,
    ScanReuse,
    ScanPackages,
    ScanFinalize,
    Preparation,
    CacheCheck,
    SharedCache,
    Compile,
    Reuse,
    Archive,
    ArchiveReuse,
    Link,
    Runpath,
    Relink,
    Strip,
    ArtifactProcess,
    ArtifactProcessReuse,
    Configure,
    ConfigureReuse,
    BuildToolFetch,
    BuildToolReuse,
    BuildToolResolve,
    BuildToolRun,
    BuildToolRunReuse,
    GeneratedResource,
    GeneratedResourceReuse,
    CMakeConfigure,
    CMakeBuild,
    CMakeInstall,
    CMakeQuery,
    CMakeQueryBuild,
    CMakeSnapshot,
    CMakeReuse,
    CargoMetadata,
    CargoBuild,
    CargoReuse,
    ProductFinalize,
    ProductPublish,
};

struct BuildProgress {
    usize current {};
    usize total {};
};

class BuildPreparationSummary {
    RSTD_ENUM(BuildPreparationSummary,
              (ScanFinalize, (usize units; usize headers;)),
              (CompilePlan, (usize units; usize dependencies;)),
              (ExecutionGraph, (usize actions; usize artifacts;)))
};

struct BuildEvent {
    BuildEventKind                  kind { BuildEventKind::Scan };
    ref<str>                        target;
    ref<rstd::path::Path>           path;
    rstd::time::Duration            elapsed;
    bool                            completed { false };
    Option<BuildProgress>           progress;
    bool                            failed { false };
    Option<BuildPreparationSummary> preparation;
    ref<str>                        detail;
};

struct BuildEventSink {
    void* context {};
    void (*notify)(void*, const BuildEvent&) noexcept {};
};

} // namespace lito

export namespace rstd
{

template<>
struct Impl<fmt::Display, lito::BuildEventKind> : ImplBase<lito::BuildEventKind> {
    auto fmt(fmt::Formatter& formatter) const -> bool {
        auto name = "unknown"_str;
        switch (this->self()) {
        case lito::BuildEventKind::Fetch: name = "fetch"_str; break;
        case lito::BuildEventKind::Extract: name = "extract"_str; break;
        case lito::BuildEventKind::Scan: name = "scan"_str; break;
        case lito::BuildEventKind::ScanReuse: name = "scan-reuse"_str; break;
        case lito::BuildEventKind::ScanPackages: name = "scan"_str; break;
        case lito::BuildEventKind::ScanFinalize: name = "scan-finalize"_str; break;
        case lito::BuildEventKind::Preparation: name = "prepare"_str; break;
        case lito::BuildEventKind::CacheCheck: name = "cache-check"_str; break;
        case lito::BuildEventKind::SharedCache: name = "shared-cache"_str; break;
        case lito::BuildEventKind::Compile: name = "compile"_str; break;
        case lito::BuildEventKind::Reuse: name = "reuse"_str; break;
        case lito::BuildEventKind::Archive: name = "archive"_str; break;
        case lito::BuildEventKind::ArchiveReuse: name = "archive-reuse"_str; break;
        case lito::BuildEventKind::Link: name = "link"_str; break;
        case lito::BuildEventKind::Runpath: name = "runpath"_str; break;
        case lito::BuildEventKind::Relink: name = "relink"_str; break;
        case lito::BuildEventKind::Strip: name = "strip"_str; break;
        case lito::BuildEventKind::ArtifactProcess: name = "artifact-process"_str; break;
        case lito::BuildEventKind::ArtifactProcessReuse: name = "artifact-process-reuse"_str; break;
        case lito::BuildEventKind::Configure: name = "configure"_str; break;
        case lito::BuildEventKind::ConfigureReuse: name = "configure-reuse"_str; break;
        case lito::BuildEventKind::BuildToolFetch: name = "build-tool-fetch"_str; break;
        case lito::BuildEventKind::BuildToolReuse: name = "build-tool-reuse"_str; break;
        case lito::BuildEventKind::BuildToolResolve: name = "build-tool"_str; break;
        case lito::BuildEventKind::BuildToolRun: name = "build-tool-run"_str; break;
        case lito::BuildEventKind::BuildToolRunReuse: name = "build-tool-run-reuse"_str; break;
        case lito::BuildEventKind::GeneratedResource: name = "generated-resource"_str; break;
        case lito::BuildEventKind::GeneratedResourceReuse:
            name = "generated-resource-reuse"_str;
            break;
        case lito::BuildEventKind::CMakeConfigure: name = "cmake-configure"_str; break;
        case lito::BuildEventKind::CMakeBuild: name = "cmake-build"_str; break;
        case lito::BuildEventKind::CMakeInstall: name = "cmake-install"_str; break;
        case lito::BuildEventKind::CMakeQuery: name = "cmake-query"_str; break;
        case lito::BuildEventKind::CMakeQueryBuild: name = "cmake-query-build"_str; break;
        case lito::BuildEventKind::CMakeSnapshot: name = "cmake-snapshot"_str; break;
        case lito::BuildEventKind::CMakeReuse: name = "cmake-reuse"_str; break;
        case lito::BuildEventKind::CargoMetadata: name = "cargo-metadata"_str; break;
        case lito::BuildEventKind::CargoBuild: name = "cargo-build"_str; break;
        case lito::BuildEventKind::CargoReuse: name = "cargo-reuse"_str; break;
        case lito::BuildEventKind::ProductFinalize: name = "product-finalize"_str; break;
        case lito::BuildEventKind::ProductPublish: name = "product-publish"_str; break;
        }
        return formatter.write_str(name);
    }
};

} // namespace rstd

namespace lito
{

void emit_build_preparation(const Option<BuildEventSink>& observer,
                            ref<str>                      target,
                            ref<rstd::path::Path>         path,
                            rstd::time::Duration          elapsed,
                            BuildPreparationSummary       summary) {
    if (observer.is_none() || observer->notify == nullptr) return;
    observer->notify(observer->context,
                     BuildEvent { .kind        = BuildEventKind::Preparation,
                                  .target      = target,
                                  .path        = path,
                                  .elapsed     = elapsed,
                                  .completed   = true,
                                  .preparation = Some(rstd::move(summary)) });
}

auto source_observer(const BuildEventSink& observer) noexcept -> lito::source::SourceEventSink;
auto source_observer(const Option<BuildEventSink>& observer) noexcept
    -> lito::source::SourceEventSink;
auto cmake_observer(const Option<BuildEventSink>& observer) noexcept
    -> Option<lito::tools::cmake::EventSink>;
auto cargo_observer(const Option<BuildEventSink>& observer) noexcept
    -> Option<lito::tools::cargo::EventSink>;
} // namespace lito
