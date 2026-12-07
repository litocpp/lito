module;
#include <rstd/macro.hpp>

module lito.driver;

import :cache.compile;
import :cache.compile_result;
import :cache.global;
import :cache.hash;
import :cache.scan;
import :build.generated.depfile;
import :build.generated.model;
import lito.toolchain;
import rstd;

using namespace rstd::prelude;
using namespace rstd::literals;

namespace lito
{

auto CompileCacheSession::shared_digest(ref<rstd::path::Path> path) const -> CacheResult<String> {
    auto text = rstd_try(path_string(path));
    auto cell = [&] {
        auto digests = (*shared_)->digests.lock().unwrap_unchecked();
        auto found   = digests->get(text.as_str());
        if (found.is_some()) return (**found).clone();
        auto created = SharedState::Digest::make();
        digests->insert(rstd::move(text), created.clone());
        return created;
    }();
    auto value = cell->get_or_init([&] {
        return cache::content_sha256(path).ok();
    });
    if (value->is_none())
        return Err(CacheError::Record(rstd::format("cannot fingerprint compile input '{}'", path)));
    return Ok((**value).clone());
}

auto CompileCacheSession::shared_key(const SharedCompileRequest& request,
                                     const CompileInvocation&    invocation) const
    -> CacheResult<String> {
    auto key              = rstd_try(cache::StrongCacheIdentity::create());
    auto relocate_modules = invocation.relocates_shared_cache_modules();
    if (request.package_version.is_some()) {
        key.add(relocate_modules ? "lito-shared-compile-v3-module-layout"_str
                                 : "lito-shared-compile-v3"_str);
        key.add(request.package.as_str());
        key.add(request.package_version->as_str());
    } else {
        key.add(relocate_modules ? "lito-shared-compile-v2-module-layout"_str
                                 : "lito-shared-compile-v2"_str);
    }
    key.add((*shared_)->toolchain.as_str());
    key.add(request.scan_receipt.as_str());
    key.add(invocation.shared_cache_identity().as_str());
    key.add(invocation.final_object.is_some() ? "object"_str : ""_str);
    key.add(invocation.final_bmi.is_some() ? "bmi"_str : ""_str);
    auto compiler =
        rstd_try(shared_digest(PathBuf::from(invocation.arguments[usize {}].as_str()).as_path()));
    key.add(compiler.as_str());
    for (const auto& input : invocation.shared_cache_inputs) {
        if (! relocate_modules) {
            auto path = rstd_try(path_string(input.as_path()));
            key.add(path.as_str());
        }
        auto digest = rstd_try(shared_digest(input.as_path()));
        key.add(digest.as_str());
    }
    return rstd::move(key).finish();
}

auto CompileCacheSession::restore_shared(ref<str> key, const CompileInvocation& invocation) const
    -> CacheResult<GlobalCacheRestore> {
    auto outputs = Vec<GlobalCacheFile>::with_capacity(usize(2));
    if (invocation.final_object.is_some())
        outputs.push({ .role = "object"_str, .path = invocation.staged_object.as_path() });
    if (invocation.staged_bmi.is_some())
        outputs.push({ .role = "bmi"_str, .path = invocation.staged_bmi->as_path() });
    for (const auto& output : outputs) (void)rstd::fs::remove_file(output.path);
    auto restored = rstd_try((*shared_)->cache.restore(key, outputs.as_slice()));
    if (restored.outputs.is_none()) return Ok(rstd::move(restored));
    if (invocation.staged_bmi.is_some()) {
        auto moved =
            rstd::fs::rename(invocation.staged_bmi->as_path(), invocation.final_bmi->as_path());
        if (moved.is_err()) {
            (void)rstd::fs::remove_file(invocation.staged_bmi->as_path());
            if (invocation.final_object.is_some())
                (void)rstd::fs::remove_file(invocation.staged_object.as_path());
            return Err(CacheError::Io(
                "restore BMI"_Str, invocation.final_bmi->clone(), rstd::move(moved).unwrap_err()));
        }
    }
    if (invocation.final_object.is_some()) {
        auto moved = rstd::fs::rename(invocation.staged_object.as_path(),
                                      invocation.final_object->as_path());
        if (moved.is_err()) {
            (void)rstd::fs::remove_file(invocation.staged_object.as_path());
            return Err(CacheError::Io("restore object"_Str,
                                      invocation.final_object->clone(),
                                      rstd::move(moved).unwrap_err()));
        }
    }
    return Ok(rstd::move(restored));
}

auto CompileCacheSession::open_compile_depfile(const CompileInvocation& invocation)
    -> Option<PathBuf> {
    auto parent = invocation.staged_object.as_path().parent();
    if (parent.is_none() || rstd::fs::create_dir_all(*parent).is_err()) return None();
    auto sequence = rstd::time::SystemTime::now().as_unix_time();
    for (usize attempt {}; attempt != usize(16); ++attempt) {
        auto path =
            PathBuf::from(*parent).join(PathBuf::from(rstd::format(".lito-compile-{}-{}-{}-{}.d",
                                                                   rstd::process::id(),
                                                                   sequence.seconds,
                                                                   sequence.nanoseconds,
                                                                   attempt))
                                            .as_path());
        auto file = rstd::fs::File::create_new(path.as_path());
        if (file.is_ok()) return Some(rstd::move(path));
        if (file.unwrap_err().kind() !=
            rstd::io::error::ErrorKind { rstd::io::error::ErrorKind::AlreadyExists })
            break;
    }
    return None();
}

auto CompileCacheSession::depfile_matches(const CompileScanEvidence& evidence,
                                          const CompileInvocation&   invocation,
                                          ref<rstd::path::Path>      depfile) -> bool {
    auto contents = rstd::fs::read_to_string(depfile);
    if (contents.is_err()) return false;
    auto dependencies = action_depfile_paths(
        contents->as_str(), invocation.working_directory.as_path(), ActionDepfileFormat::Make);
    if (dependencies.is_err() || dependencies->is_empty()) return false;
    auto paths = rstd::collections::HashMap<String, empty>::make();
    for (const auto& file : evidence.files) {
        auto path = rstd::fs::canonicalize(file.physical.as_path());
        if (path.is_err()) return false;
        paths.insert(path->as_path().to_string_lossy(), empty {});
    }
    for (const auto& file : invocation.shared_cache_inputs) {
        auto path = rstd::fs::canonicalize(file.as_path());
        if (path.is_err()) return false;
        paths.insert(path->as_path().to_string_lossy(), empty {});
    }
    for (const auto& file : *dependencies) {
        auto path = rstd::fs::canonicalize(file.as_path());
        if (path.is_err() || ! paths.contains_key(path->as_path().to_string_lossy().as_str()))
            return false;
    }
    return true;
}

auto CompileCacheSession::publish_shared(ref<str>                    key,
                                         const SharedCompileRequest& request,
                                         const CompileInvocation&    invocation) const
    -> CacheResult<GlobalCachePublish> {
    auto outputs = Vec<GlobalCacheFile>::with_capacity(usize(2));
    if (invocation.final_object.is_some())
        outputs.push({ .role = "object"_str, .path = invocation.final_object->as_path() });
    if (invocation.final_bmi.is_some())
        outputs.push({ .role = "bmi"_str, .path = invocation.final_bmi->as_path() });
    auto metadata = GlobalCompileMetadata {
        .package         = request.package.as_str(),
        .package_version = request.package_version.is_some()
                               ? Some(request.package_version->as_str())
                               : None<ref<str>>(),
        .source_origin   = request.source_origin.as_str(),
        .target          = request.target.as_str(),
        .toolchain       = (*shared_)->toolchain.as_str(),
    };
    return (*shared_)->cache.publish(key, metadata, outputs.as_slice());
}

void CompileCacheSession::remember_bmi(const CompileInvocation& invocation,
                                       const Option<String>&    digest) const {
    if (invocation.final_bmi.is_none() || digest.is_none()) return;
    auto path = path_string(invocation.final_bmi->as_path());
    if (path.is_err()) return;
    auto cell = SharedState::Digest::make();
    cell->get_or_init([&] {
        return Some(digest->clone());
    });
    auto digests = (*shared_)->digests.lock().unwrap_unchecked();
    digests->insert(rstd::move(path).unwrap(), rstd::move(cell));
}

auto CompileCacheSession::execute(const ClangCompileExecutor&         compiler,
                                  CompileInvocation                   invocation,
                                  const Option<SharedCompileRequest>& request,
                                  SharedCompileCacheExecution&        execution) const
    -> ToolchainResult<CompileCommandResult> {
    if (request.is_none()) {
        if (shared_.is_some()) execution.lookup = SharedCacheLookup::Unsupported;
        return compiler.execute(invocation);
    }
    const auto& scans    = (*shared_)->scans;
    auto        evidence = scans.compile_evidence(request->scan_receipt.as_str());
    if (evidence.is_none()) {
        execution.lookup = SharedCacheLookup::EvidenceUnavailable;
        return compiler.execute(invocation);
    }
    auto changed = [&] {
        return Err(ToolchainError::Message(
            rstd::format("compile inputs changed during the build for '{}'; retry the build",
                         (**evidence).files[usize {}].physical.as_path())));
    };
    auto status = scans.validate_compile_inputs(**evidence);
    if (status == CompileInputStatus::Changed) {
        execution.lookup = SharedCacheLookup::InputsChanged;
        return changed();
    }
    auto execute_local = [&](Option<ref<rstd::path::Path>> depfile =
                                 None()) -> ToolchainResult<CompileCommandResult> {
        auto result = compiler.execute(invocation, depfile);
        if (result.is_ok() && result->exit_code == i32 {}) {
            status = scans.validate_compile_inputs(**evidence);
            if (status == CompileInputStatus::Changed) {
                execution.publication = SharedCachePublication::InputsChanged;
                return changed();
            }
        }
        return result;
    };
    if (status == CompileInputStatus::Unavailable) {
        execution.lookup = SharedCacheLookup::EvidenceUnavailable;
        return execute_local();
    }
    auto key = shared_key(*request, invocation);
    if (key.is_err()) {
        execution.lookup     = SharedCacheLookup::IdentityUnavailable;
        execution.diagnostic = Some(rstd::format("compute key: {}", key.unwrap_err()));
        return execute_local();
    }

    auto restore_started   = rstd::time::Instant::now();
    auto restored          = restore_shared(key->as_str(), invocation);
    execution.restore_time = restore_started.elapsed();
    if (restored.is_err()) {
        execution.lookup     = SharedCacheLookup::Failed;
        execution.diagnostic = Some(rstd::format("restore: {}", restored.unwrap_err()));
    } else {
        execution.lock_wait = restored->lock_wait;
        execution.lookup    = SharedCacheLookup::Miss;
        if (restored->outputs.is_some()) {
            status = scans.validate_compile_inputs(**evidence);
            if (status == CompileInputStatus::Changed) {
                execution.lookup = SharedCacheLookup::InputsChanged;
                return changed();
            }
            if (status == CompileInputStatus::Unavailable) {
                execution.lookup = SharedCacheLookup::EvidenceUnavailable;
                return execute_local();
            }
            execution.lookup         = SharedCacheLookup::Hit;
            execution.restored_bytes = restored->bytes;
            remember_bmi(invocation, restored->outputs->bmi_sha256);
            execution.outputs = rstd::move(restored).unwrap().outputs;
            return Ok(CompileCommandResult {});
        }
    }
    auto depfile = open_compile_depfile(invocation);
    if (depfile.is_none()) {
        execution.publication = SharedCachePublication::DepfileUnavailable;
        return execute_local();
    }
    if (depfile->as_path().to_str().is_none()) {
        (void)rstd::fs::remove_file(depfile->as_path());
        execution.publication = SharedCachePublication::DepfileUnavailable;
        return execute_local();
    }
    auto result = execute_local(Some(depfile->as_path()));
    if (result.is_ok() && result->exit_code == i32 {}) {
        if (status == CompileInputStatus::Unavailable) {
            execution.publication = SharedCachePublication::EvidenceUnavailable;
        } else if (! depfile_matches(**evidence, invocation, depfile->as_path())) {
            execution.publication = SharedCachePublication::DependenciesUnverified;
        } else {
            auto published = publish_shared(key->as_str(), *request, invocation);
            if (published.is_err()) {
                execution.publication = SharedCachePublication::Failed;
                auto message          = rstd::format("publish: {}", published.unwrap_err());
                if (execution.diagnostic.is_some())
                    message =
                        rstd::format("{}; {}", execution.diagnostic->as_str(), message.as_str());
                execution.diagnostic = Some(rstd::move(message));
            } else {
                const auto& publication = (*shared_)->publication;
                if (published->inserted && publication.is_some())
                    (void)(*publication)->set(empty {});
                execution.publication = published->inserted
                                            ? SharedCachePublication::Published
                                            : SharedCachePublication::AlreadyPresent;
                execution.lock_wait   = execution.lock_wait.saturating_add(published->lock_wait);
                remember_bmi(invocation, published->outputs.bmi_sha256);
                execution.outputs = Some(rstd::move(published).unwrap().outputs);
            }
        }
    }
    (void)rstd::fs::remove_file(depfile->as_path());
    return result;
}

} // namespace lito
