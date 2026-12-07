module;
#include <rstd/macro.hpp>

module lito.driver;

import :cache.compile;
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
    auto key = rstd_try(cache::StrongCacheIdentity::create());
    key.add("lito-shared-compile-v1"_str);
    key.add((*shared_)->toolchain.as_str());
    key.add(request.scan_receipt.as_str());
    key.add(invocation.shared_cache_identity().as_str());
    key.add(invocation.final_object.is_some() ? "object"_str : ""_str);
    key.add(invocation.final_bmi.is_some() ? "bmi"_str : ""_str);
    auto compiler =
        rstd_try(shared_digest(PathBuf::from(invocation.arguments[usize {}].as_str()).as_path()));
    key.add(compiler.as_str());
    for (const auto& input : invocation.shared_cache_inputs) {
        auto path   = rstd_try(path_string(input.as_path()));
        auto digest = rstd_try(shared_digest(input.as_path()));
        key.add(path.as_str());
        key.add(digest.as_str());
    }
    return rstd::move(key).finish();
}

auto CompileCacheSession::restore_shared(ref<str> key, const CompileInvocation& invocation) const
    -> bool {
    auto outputs = Vec<GlobalCacheFile>::with_capacity(usize(2));
    if (invocation.final_object.is_some())
        outputs.push({ .role = "object"_str, .path = invocation.staged_object.as_path() });
    if (invocation.staged_bmi.is_some())
        outputs.push({ .role = "bmi"_str, .path = invocation.staged_bmi->as_path() });
    for (const auto& output : outputs) (void)rstd::fs::remove_file(output.path);
    auto restored = (*shared_)->cache.restore(key, outputs.as_slice());
    if (restored.is_err() || ! *restored) return false;
    if (invocation.staged_bmi.is_some()) {
        auto moved =
            rstd::fs::rename(invocation.staged_bmi->as_path(), invocation.final_bmi->as_path());
        if (moved.is_err()) {
            (void)rstd::fs::remove_file(invocation.staged_bmi->as_path());
            if (invocation.final_object.is_some())
                (void)rstd::fs::remove_file(invocation.staged_object.as_path());
            return false;
        }
    }
    if (invocation.final_object.is_some()) {
        auto moved = rstd::fs::rename(invocation.staged_object.as_path(),
                                      invocation.final_object->as_path());
        if (moved.is_err()) {
            (void)rstd::fs::remove_file(invocation.staged_object.as_path());
            return false;
        }
    }
    return true;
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
                                         const CompileInvocation&    invocation) const -> bool {
    auto outputs = Vec<GlobalCacheFile>::with_capacity(usize(2));
    if (invocation.final_object.is_some())
        outputs.push({ .role = "object"_str, .path = invocation.final_object->as_path() });
    if (invocation.final_bmi.is_some())
        outputs.push({ .role = "bmi"_str, .path = invocation.final_bmi->as_path() });
    auto metadata = GlobalCompileMetadata {
        .package       = request.package.as_str(),
        .source_origin = request.source_origin.as_str(),
        .target        = request.target.as_str(),
        .toolchain     = (*shared_)->toolchain.as_str(),
    };
    return (*shared_)->cache.publish(key, metadata, outputs.as_slice()).is_ok();
}

auto CompileCacheSession::execute(const ClangCompileExecutor&         compiler,
                                  CompileInvocation                   invocation,
                                  const Option<SharedCompileRequest>& request) const
    -> ToolchainResult<CompileCommandResult> {
    if (request.is_none()) return compiler.execute(invocation);
    auto evidence = (*shared_)->scans.compile_evidence(request->scan_receipt.as_str());
    if (evidence.is_none() || ! (*shared_)->scans.validates(**evidence))
        return compiler.execute(invocation);
    auto key = shared_key(*request, invocation);
    if (key.is_err()) return compiler.execute(invocation);
    if (restore_shared(key->as_str(), invocation)) {
        return Ok(CompileCommandResult { .shared_cache_checked = true, .shared_cache_hit = true });
    }
    auto depfile = open_compile_depfile(invocation);
    if (depfile.is_none()) return compiler.execute(invocation);
    auto path = depfile->as_path().to_str();
    if (path.is_none()) {
        (void)rstd::fs::remove_file(depfile->as_path());
        return compiler.execute(invocation);
    }
    invocation.arguments.push(String::make("-MD"_str));
    invocation.arguments.push(String::make("-MF"_str));
    invocation.arguments.push(String::make(*path));
    auto result = compiler.execute(invocation);
    if (result.is_ok()) {
        result->shared_cache_checked = true;
        if (result->exit_code == i32 {} &&
            depfile_matches(**evidence, invocation, depfile->as_path()) &&
            (*shared_)->scans.validates(**evidence))
            result->shared_cache_published = publish_shared(key->as_str(), *request, invocation);
    }
    (void)rstd::fs::remove_file(depfile->as_path());
    return result;
}

} // namespace lito
