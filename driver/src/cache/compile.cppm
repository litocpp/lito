module lito.driver:cache.compile;

import rstd;
import rstd.json;
import lito.core;
import lito.cpp;
import :build.artifact;
import lito.toolchain.common;
import lito.toolchain;
import :build.layout;
import :cache.hash;
import :cache.common;
import :cache.compile_result;
import :cache.global;
import :cache.scan;

using namespace rstd::prelude;
using namespace rstd::literals;
using Json    = rstd::json::Value;
using JsonMap = rstd::json::Map;

namespace lito
{

struct CacheModuleReceipt {
    String identity;
    String logical_name;
};

struct CacheBmiOutputReceipt {
    String format;
    String path;
    String recipe;
    String representation;
    String source_embedding;
};

struct CacheObjectOutputReceipt {
    String path;
    String recipe;
};

struct CompileCacheReceipt {
    bool                             non_cascading_bmi {};
    String                           command;
    String                           context;
    Vec<CacheModuleReceipt>          direct_modules;
    String                           environment;
    Option<CacheBmiOutputReceipt>    bmi;
    Option<CacheObjectOutputReceipt> object;
    Vec<CompilePluginOutput>         plugin_outputs;
    String                           scan_receipt;
    String                           source;
    String                           source_path;
    String                           source_origin;
    String                           target;
    String                           package;

    auto artifact_key() const -> String {
        auto hash = lito::hash::Fnv1a64 {};
        hash.write_zero_terminated(non_cascading_bmi ? "lito-artifact-direct-bmi-v1"_str
                                                     : "lito-artifact-v2"_str);
        hash.write_zero_terminated(environment.as_str());
        hash.write_zero_terminated(context.as_str());
        hash.write_zero_terminated(command.as_str());
        hash.write_zero_terminated(scan_receipt.as_str());
        hash.write_zero_terminated(source_origin.as_str());
        for (const auto& dependency : direct_modules) {
            hash.write_zero_terminated(dependency.logical_name.as_str());
            hash.write_zero_terminated(dependency.identity.as_str());
        }
        return hash.hex64();
    }

    auto retained_bytes() const noexcept -> usize {
        auto result = command.capacity() + context.capacity() +
                      direct_modules.capacity() * usize(sizeof(CacheModuleReceipt)) +
                      environment.capacity() + scan_receipt.capacity() + source.capacity() +
                      source_path.capacity() + source_origin.capacity() + target.capacity() +
                      package.capacity();
        for (const auto& module : direct_modules) {
            result += module.identity.capacity() + module.logical_name.capacity();
        }
        if (bmi.is_some()) {
            result += bmi->format.capacity() + bmi->path.capacity() + bmi->recipe.capacity() +
                      bmi->representation.capacity() + bmi->source_embedding.capacity();
        }
        if (object.is_some()) result += object->path.capacity() + object->recipe.capacity();
        result += plugin_outputs.capacity() * usize(sizeof(CompilePluginOutput));
        for (const auto& output : plugin_outputs) result += output.retained_bytes();
        return result;
    }
};

auto complete_receipt_json(const CompileCacheReceipt& receipt) -> Json {
    auto artifact = receipt.artifact_key();
    auto direct   = JsonArray::with_capacity(receipt.direct_modules.len());
    for (const auto& dependency : receipt.direct_modules) {
        auto value = JsonMap::make();
        value.insert(receipt.non_cascading_bmi ? "bmi-sha256"_Str : "artifact"_Str,
                     cache_string(dependency.identity.as_str()));
        value.insert("logical-name"_Str, cache_string(dependency.logical_name.as_str()));
        direct.push(Json::Object(rstd::move(value)));
    }

    auto outputs  = JsonMap::make();
    auto bmi_json = Json::Null();
    if (receipt.bmi.is_some()) {
        const auto& bmi   = *receipt.bmi;
        auto        value = JsonMap::make();
        value.insert("format"_Str, cache_string(bmi.format.as_str()));
        value.insert("kind"_Str, cache_string("bmi"_str));
        value.insert("path"_Str, cache_string(bmi.path.as_str()));
        value.insert(
            "recipe"_Str,
            cache_string(receipt.non_cascading_bmi ? artifact.as_str() : bmi.recipe.as_str()));
        value.insert("representation"_Str, cache_string(bmi.representation.as_str()));
        value.insert("source-embedding"_Str, cache_string(bmi.source_embedding.as_str()));
        bmi_json = Json::Object(rstd::move(value));
    }
    outputs.insert("bmi"_Str, rstd::move(bmi_json));

    auto object_json = Json::Null();
    if (receipt.object.is_some()) {
        const auto& object = *receipt.object;
        auto        value  = JsonMap::make();
        value.insert("kind"_Str, cache_string("object"_str));
        value.insert("path"_Str, cache_string(object.path.as_str()));
        value.insert("recipe"_Str, cache_string(object.recipe.as_str()));
        object_json = Json::Object(rstd::move(value));
    }
    outputs.insert("object"_Str, rstd::move(object_json));
    if (! receipt.plugin_outputs.is_empty()) {
        auto plugins = JsonArray::with_capacity(receipt.plugin_outputs.len());
        for (const auto& output : receipt.plugin_outputs) {
            auto value = JsonMap::make();
            value.insert("plugin"_Str, cache_string(output.plugin.as_str()));
            value.insert("name"_Str, cache_string(output.name.as_str()));
            value.insert("version"_Str, cache_string(output.version.as_str()));
            value.insert("role"_Str, cache_string(output.role.as_str()));
            value.insert("path"_Str, cache_string(output.final_path.as_path().to_str().unwrap()));
            plugins.push(Json::Object(rstd::move(value)));
        }
        outputs.insert("plugins"_Str, Json::Array(rstd::move(plugins)));
    }

    auto complete = JsonMap::make();
    complete.insert("artifact"_Str, cache_string(artifact.as_str()));
    complete.insert("command"_Str, cache_string(receipt.command.as_str()));
    complete.insert("context"_Str, cache_string(receipt.context.as_str()));
    complete.insert("direct-modules"_Str, Json::Array(rstd::move(direct)));
    complete.insert("environment"_Str, cache_string(receipt.environment.as_str()));
    complete.insert("outputs"_Str, Json::Object(rstd::move(outputs)));
    complete.insert("scan-receipt"_Str, cache_string(receipt.scan_receipt.as_str()));
    complete.insert("source"_Str, cache_string(receipt.source.as_str()));
    complete.insert("source-path"_Str, cache_string(receipt.source_path.as_str()));
    complete.insert("source-origin"_Str, cache_string(receipt.source_origin.as_str()));
    complete.insert("state"_Str, cache_string("complete"_str));
    complete.insert("target"_Str, cache_string(receipt.target.as_str()));
    complete.insert("version"_Str, cache_u64(CACHE_VERSION));
    return Json::Object(rstd::move(complete));
}

auto building_receipt_json(const CompileCacheReceipt& receipt) -> Json {
    auto building = JsonMap::make();
    building.insert("artifact"_Str, Json::String(receipt.artifact_key()));
    building.insert("command"_Str, cache_string(receipt.command.as_str()));
    building.insert("environment"_Str, cache_string(receipt.environment.as_str()));
    building.insert("source"_Str, cache_string(receipt.source.as_str()));
    building.insert("source-origin"_Str, cache_string(receipt.source_origin.as_str()));
    building.insert("state"_Str, cache_string("building"_str));
    building.insert("target"_Str, cache_string(receipt.target.as_str()));
    building.insert("version"_Str, cache_u64(CACHE_VERSION));
    return Json::Object(rstd::move(building));
}

struct CurrentCompileRecord {
    bool                           current {};
    Option<CachedArtifactIdentity> object;
    Option<String>                 bmi_sha256;
};

class CacheDecision {
    CurrentCompileRecord candidate_;
    bool                 reusable_ {};
    CompileCacheReceipt  receipt_;
    PathBuf              record_;
    Option<PathBuf>      object_;
    Vec<PathBuf>         stale_outputs_;

    CacheDecision(CurrentCompileRecord candidate,
                  bool                 reusable,
                  CompileCacheReceipt  receipt,
                  PathBuf              record,
                  Option<PathBuf>      object,
                  Vec<PathBuf>         stale_outputs)
        : candidate_(rstd::move(candidate)),
          reusable_(reusable),
          receipt_(rstd::move(receipt)),
          record_(rstd::move(record)),
          object_(rstd::move(object)),
          stale_outputs_(rstd::move(stale_outputs)) {}

    friend class CompileCacheSession;

public:
    CacheDecision(CacheDecision&&) noexcept                    = default;
    auto operator=(CacheDecision&&) noexcept -> CacheDecision& = default;

    auto current() const noexcept -> bool { return candidate_.current; }
    auto record() const -> ref<rstd::path::Path> { return record_.as_path(); }
    auto object_identity() const -> Option<ref<CachedArtifactIdentity>> {
        return candidate_.object.is_some()
                   ? Some(ref<CachedArtifactIdentity>::from_ref(*candidate_.object))
                   : None<ref<CachedArtifactIdentity>>();
    }
    auto retained_bytes() const noexcept -> usize {
        auto result = receipt_.retained_bytes() + record_.capacity() +
                      stale_outputs_.capacity() * usize(sizeof(PathBuf));
        if (object_.is_some()) result += object_->capacity();
        if (candidate_.bmi_sha256.is_some()) result += candidate_.bmi_sha256->capacity();
        for (const auto& output : stale_outputs_) result += output.capacity();
        return result;
    }
};

struct SharedCompileRequest {
    String         scan_receipt;
    String         package;
    Option<String> package_version;
    String         source_origin;
    String         target;
};

class SharedCachePublications {
    struct State {
        bool published {};
        u64  pending {};
    };
    rstd::sync::Mutex<State> state_;
    u64                      limit_;

public:
    explicit SharedCachePublications(u64 limit): state_(State {}), limit_(limit) {}
    auto published() const -> bool { return state_.lock().unwrap_unchecked()->published; }
    auto record(u64 bytes, const GlobalCompileCache& cache) const -> void;
};

using SharedCachePublicationMarker = rstd::sync::Arc<SharedCachePublications>;

class CompileCacheSession {
    String  environment_;
    PathBuf owner_root_;
    bool    force_refresh_ { false };
    bool    non_cascading_bmi_ {};

    using Digest          = rstd::sync::Arc<rstd::sync::OnceLock<Option<String>>>;
    using DigestMap       = rstd::collections::HashMap<String, Digest>;
    using InputDigests    = rstd::sync::Arc<rstd::sync::Mutex<DigestMap>>;
    InputDigests digests_ = InputDigests::make(DigestMap::make());

    struct SharedState {
        GlobalCompileCache                   cache;
        ScanCacheSession                     scans;
        String                               toolchain;
        Option<SharedCachePublicationMarker> publication;

        SharedState(PathBuf                              directory,
                    ScanCacheSession                     scans,
                    String                               toolchain,
                    Option<SharedCachePublicationMarker> publication,
                    CacheCompression                     compression)
            : cache(rstd::move(directory), compression),
              scans(rstd::move(scans)),
              toolchain(rstd::move(toolchain)),
              publication(rstd::move(publication)) {}
    };

    Option<rstd::sync::Arc<SharedState>> shared_;

    auto input_digest(ref<rstd::path::Path> path) const -> CacheResult<String>;

    auto shared_key(const SharedCompileRequest& request,
                    const CompileInvocation&    invocation,
                    const CompileInputs&        inputs) const -> CacheResult<String>;

    auto restore_shared(ref<str> key, const CompileInvocation& invocation) const
        -> CacheResult<GlobalCacheRestore>;

    static auto open_compile_depfile(const CompileInvocation& invocation) -> Option<PathBuf>;

    static auto depfile_matches(const CompileInputs&     inputs,
                                const CompileInvocation& invocation,
                                ref<rstd::path::Path>    depfile) -> bool;

    auto publish_shared(ref<str>                    key,
                        const SharedCompileRequest& request,
                        const CompileInvocation&    invocation) const
        -> CacheResult<GlobalCachePublish>;

    void remember_bmi(ref<str> path, ref<str> digest) const;

    auto record_current(Json                     previous,
                        const cpp::PreparedUnit& unit,
                        CompileCacheReceipt&     receipt,
                        const Option<PathBuf>&   final_object) const
        -> CacheResult<CurrentCompileRecord> {
        if (force_refresh_) return Ok(CurrentCompileRecord {});
        auto fields = previous.as_object_mut();
        if (fields.is_none()) return Ok(CurrentCompileRecord {});
        auto digests = (**fields).remove("content-digests"_str);
        if (digests.is_none()) return Ok(CurrentCompileRecord {});
        // Providers may still be rebuilding. Validate the previous inputs again at submission.
        if (receipt.non_cascading_bmi) {
            auto direct = json_array(ref<Json>::from_ref(previous), "direct-modules"_str);
            if (direct.is_none() || (**direct).len() != receipt.direct_modules.len())
                return Ok(CurrentCompileRecord {});
            auto index = usize {};
            for (const auto& entry : **direct) {
                auto digest = json_text(ref<Json>::from_ref(entry), "bmi-sha256"_str);
                if (digest.is_none()) return Ok(CurrentCompileRecord {});
                receipt.direct_modules[index++].identity = String::make(*digest);
            }
        }
        if (previous != complete_receipt_json(receipt)) return Ok(CurrentCompileRecord {});
        auto stored_digests  = ref<Json>::from_ref(*digests);
        auto object_identity = Option<CachedArtifactIdentity> {};
        if (final_object.is_some()) {
            auto stored_object_digest = json_text(stored_digests, "object"_str);
            if (stored_object_digest.is_none()) return Ok(CurrentCompileRecord {});
            auto object = output_exists(final_object->as_path());
            if (object.is_err()) {
                return Err(rstd::move(object).unwrap_err());
            }
            if (! *object) return Ok(CurrentCompileRecord {});
            auto object_digest = output_content_digest(final_object->as_path());
            if (object_digest.is_err()) return Err(rstd::move(object_digest).unwrap_err());
            if (object_digest->as_str() != *stored_object_digest) {
                return Ok(CurrentCompileRecord {});
            }
            object_identity = Some(CachedArtifactIdentity {
                .recipe  = receipt.artifact_key(),
                .content = rstd::move(object_digest).unwrap(),
            });
        }
        auto        bmi_sha256   = Option<String> {};
        const auto* bmi_artifact = cpp::unit_bmi(unit.unit);
        if (bmi_artifact != nullptr) {
            auto bmi = output_exists(bmi_artifact->path.as_path());
            if (bmi.is_err()) return Err(rstd::move(bmi).unwrap_err());
            if (! *bmi) return Ok(CurrentCompileRecord {});
            auto stored_bmi_digest = json_text(stored_digests, "bmi"_str);
            if (stored_bmi_digest.is_none()) return Ok(CurrentCompileRecord {});
            auto bmi_digest = receipt.non_cascading_bmi
                                  ? cache::content_sha256(bmi_artifact->path.as_path())
                                  : output_content_digest(bmi_artifact->path.as_path());
            if (bmi_digest.is_err()) return Err(rstd::move(bmi_digest).unwrap_err());
            if (bmi_digest->as_str() != *stored_bmi_digest) {
                return Ok(CurrentCompileRecord {});
            }
            if (receipt.non_cascading_bmi) bmi_sha256 = Some(rstd::move(bmi_digest).unwrap());
        }
        for (const auto& output : receipt.plugin_outputs) {
            auto stored = json_text(stored_digests, output.role.as_str());
            if (stored.is_none()) return Ok(CurrentCompileRecord {});
            auto path     = output.final_path.as_path();
            auto metadata = rstd::fs::symlink_metadata(path);
            if (metadata.is_err() || ! metadata->is_file() || metadata->is_symlink())
                return Ok(CurrentCompileRecord {});
            auto actual = output_content_digest(path);
            if (actual.is_err()) return Err(rstd::move(actual).unwrap_err());
            if (actual->as_str() != *stored) return Ok(CurrentCompileRecord {});
        }
        return Ok(CurrentCompileRecord {
            .current    = true,
            .object     = rstd::move(object_identity),
            .bmi_sha256 = rstd::move(bmi_sha256),
        });
    }

public:
    static auto create(const CacheEnvironment& environment,
                       ref<rstd::path::Path>   owner_root,
                       bool                    non_cascading_bmi) -> CompileCacheSession {
        auto session               = CompileCacheSession {};
        session.environment_       = environment.key_.clone();
        session.owner_root_        = PathBuf::from(owner_root);
        session.force_refresh_     = environment.force_refresh_;
        session.non_cascading_bmi_ = non_cascading_bmi;
        return session;
    }

    auto non_cascading_bmi() const -> bool { return non_cascading_bmi_; }

    void enable_shared(PathBuf                              directory,
                       const ScanCacheSession&              scans,
                       const CompilerIdentity&              compiler,
                       Option<SharedCachePublicationMarker> publication = None(),
                       CacheCompression                     compression = CacheCompression::Zstd) {
        shared_ = Some(rstd::sync::Arc<SharedState>::make(
            rstd::move(directory),
            scans.clone(),
            rstd::format("{} [{}]", compiler.version.as_str(), compiler.target.as_str()),
            rstd::move(publication),
            compression));
    }

    auto shared_request(const CacheDecision&     decision,
                        const CompileInvocation& invocation,
                        const cpp::UnitSpec&     unit) const -> Option<SharedCompileRequest> {
        if (shared_.is_none() || unit.compile_test != nullptr || ! invocation.supports_shared_cache)
            return None();
        return Some(SharedCompileRequest {
            .scan_receipt    = decision.receipt_.scan_receipt.clone(),
            .package         = decision.receipt_.package.clone(),
            .package_version = unit.compile_metadata == nullptr
                                   ? Option<String> {}
                                   : unit.compile_metadata->version.clone(),
            .source_origin   = decision.receipt_.source_origin.clone(),
            .target          = decision.receipt_.target.clone(),
        });
    }

    auto execute(const ClangCompileExecutor&         compiler,
                 CompileInvocation                   invocation,
                 const Option<SharedCompileRequest>& request,
                 SharedCompileCacheExecution&        execution) const
        -> ToolchainResult<CompileCommandResult>;

    auto output_root() const -> ref<rstd::path::Path> { return owner_root_.as_path(); }

    auto evaluate(ref<str>                                  target,
                  ref<str>                                  package,
                  const cpp::PreparedUnit&                  unit,
                  ref<str>                                  scan_receipt,
                  const CompileInvocation&                  invocation,
                  const Vec<cpp::ModuleArtifactDependency>& dependencies) const
        -> CacheResult<CacheDecision> {
        auto source   = path_string(unit.unit.source.as_path());
        auto relative = path_string(unit.unit.relative_source.as_path());
        auto object   = Option<String> {};
        if (source.is_err()) return Err(rstd::move(source).unwrap_err());
        if (relative.is_err()) return Err(rstd::move(relative).unwrap_err());
        if (invocation.final_object.is_some()) {
            auto path = path_string(invocation.final_object->as_path());
            if (path.is_err()) return Err(rstd::move(path).unwrap_err());
            object = Some(rstd::move(path).unwrap());
        }

        auto context_key =
            cache::text_identity("lito-context-key-v1"_str, unit.unit.context->id.as_str());
        auto invocation_identity = invocation.identity();
        auto command_key =
            cache::text_identity("lito-command-key-v1"_str, invocation_identity.as_str());
        auto direct = Vec<CacheModuleReceipt>::with_capacity(dependencies.len());
        for (const auto& dependency : dependencies) {
            direct.push(CacheModuleReceipt {
                .identity =
                    non_cascading_bmi_ ? String::make() : dependency.artifact_key.value.clone(),
                .logical_name = dependency.logical_name.clone(),
            });
        }

        auto        bmi_receipt  = Option<CacheBmiOutputReceipt> {};
        const auto* bmi_artifact = cpp::unit_bmi(unit.unit);
        if (bmi_artifact != nullptr) {
            auto bmi = path_string(bmi_artifact->path.as_path());
            if (bmi.is_err()) return Err(rstd::move(bmi).unwrap_err());
            bmi_receipt = Some(CacheBmiOutputReceipt {
                .format         = cpp::bmi_format_identity(bmi_artifact->format),
                .path           = rstd::move(bmi).unwrap(),
                .recipe         = bmi_artifact->key.value.clone(),
                .representation = String::make(
                    cpp::bmi_representation_name(bmi_artifact->request.representation)),
                .source_embedding = String::make(
                    cpp::bmi_source_embedding_name(bmi_artifact->request.source_embedding)),
            });
        }

        auto object_receipt = Option<CacheObjectOutputReceipt> {};
        if (object.is_some()) {
            object_receipt = Some(CacheObjectOutputReceipt {
                .path   = rstd::move(object).unwrap(),
                .recipe = command_key.clone(),
            });
        }

        auto receipt = CompileCacheReceipt {
            .non_cascading_bmi =
                non_cascading_bmi_ && (bmi_artifact != nullptr || ! dependencies.is_empty()),
            .command        = rstd::move(command_key),
            .context        = rstd::move(context_key),
            .direct_modules = rstd::move(direct),
            .environment    = environment_.clone(),
            .bmi            = rstd::move(bmi_receipt),
            .object         = rstd::move(object_receipt),
            .plugin_outputs = as<Clone>(invocation.plugin_outputs).clone(),
            .scan_receipt   = String::make(scan_receipt),
            .source         = rstd::move(relative).unwrap(),
            .source_path    = rstd::move(source).unwrap(),
            .source_origin  = unit.unit.source_origin_identity.clone(),
            .target         = String::make(target),
            .package        = String::make(package),
        };

        auto previous = read_receipt(unit.unit.cache_record.as_path());
        if (previous.is_err()) return Err(rstd::move(previous).unwrap_err());
        auto stale_outputs = Vec<PathBuf>::make();
        for (auto& path : receipt_output_paths(*previous)) {
            auto        current_output = invocation.final_object.is_some() &&
                                         path.as_path() == invocation.final_object->as_path();
            const auto* bmi_artifact   = cpp::unit_bmi(unit.unit);
            if (bmi_artifact != nullptr)
                current_output = current_output || path.as_path() == bmi_artifact->path.as_path();
            for (const auto& output : invocation.plugin_outputs)
                current_output = current_output || path.as_path() == output.final_path.as_path();
            if (! current_output) stale_outputs.push(rstd::move(path));
        }

        auto current =
            invocation.supports_project_cache
                ? record_current(
                      rstd::move(previous).unwrap(), unit, receipt, invocation.final_object)
                : CacheResult<CurrentCompileRecord> { Ok(CurrentCompileRecord {}) };
        if (current.is_err()) return Err(rstd::move(current).unwrap_err());
        return Ok(CacheDecision { rstd::move(current).unwrap(),
                                  invocation.supports_project_cache,
                                  rstd::move(receipt),
                                  unit.unit.cache_record.clone(),
                                  invocation.final_object.is_some()
                                      ? Some(invocation.final_object->clone())
                                      : Option<PathBuf> {},
                                  rstd::move(stale_outputs) });
    }

    auto resolve_inputs(CacheDecision&                            decision,
                        const Vec<cpp::ModuleArtifactDependency>& dependencies)
        -> CacheResult<bool> {
        auto& receipt = decision.receipt_;
        if (! receipt.non_cascading_bmi) return Ok(decision.current());
        auto& candidate = decision.candidate_;
        for (usize i {}; i < dependencies.len(); ++i) {
            auto digest = input_digest(dependencies[i].path.as_path());
            if (digest.is_err()) return Err(rstd::move(digest).unwrap_err());
            auto& identity = receipt.direct_modules[i].identity;
            if (identity.as_str() != digest->as_str()) {
                candidate = CurrentCompileRecord {};
                identity  = rstd::move(digest).unwrap();
            }
        }
        if (candidate.bmi_sha256.is_some())
            remember_bmi(receipt.bmi->path.as_str(), candidate.bmi_sha256->as_str());
        return Ok(candidate.current);
    }

    auto begin_compile(const CacheDecision& decision) -> CacheResult<empty> {
        auto building = building_receipt_json(decision.receipt_);
        return write_json(decision.record_.as_path(), building);
    }

    auto begin_compile_test(const CacheDecision&                decision,
                            ref<rstd::path::Path>               record,
                            const cpp::ResolvedCompileTestCase& test) -> CacheResult<empty> {
        auto root = JsonMap::make();
        root.insert("case"_Str, cache_string(test.name.as_str()));
        root.insert("compile"_Str, complete_receipt_json(decision.receipt_));
        root.insert("expected"_Str,
                    cache_string(test.outcome == lito::manifest::CompileTestOutcome::Success
                                     ? "success"_str
                                     : "failure"_str));
        root.insert("state"_Str, cache_string("running"_str));
        root.insert("version"_Str, cache_u64(CACHE_VERSION));
        return write_json(record, Json::Object(rstd::move(root)));
    }

    auto record_compile_test(const CacheDecision&        decision,
                             ref<rstd::path::Path>       record,
                             const CompileTestExecution& execution) -> CacheResult<empty> {
        auto mismatch = Json::Null();
        if (execution.mismatch.is_some()) {
            mismatch = cache_string(execution.mismatch->as_str());
        }
        auto result = JsonMap::make();
        result.insert("exit-code"_Str, cache_i64(as_cast<i64>(execution.exit_code)));
        result.insert("matched"_Str, Json::Bool(execution.success()));
        result.insert("mismatch"_Str, rstd::move(mismatch));
        result.insert("stderr-bytes"_Str, cache_u64(as_cast<u64>(execution.standard_error.len())));
        result.insert("stderr-fingerprint"_Str,
                      cache_string(cache::text_identity("lito-compile-test-stderr-v1"_str,
                                                        execution.standard_error.as_str())
                                       .as_str()));
        result.insert("stdout-bytes"_Str, cache_u64(as_cast<u64>(execution.standard_output.len())));

        auto root = JsonMap::make();
        root.insert("case"_Str, cache_string(execution.name.as_str()));
        root.insert("compile"_Str, complete_receipt_json(decision.receipt_));
        root.insert("expected"_Str,
                    cache_string(execution.expected == lito::manifest::CompileTestOutcome::Success
                                     ? "success"_str
                                     : "failure"_str));
        root.insert("result"_Str, Json::Object(rstd::move(result)));
        root.insert("state"_Str, cache_string("complete"_str));
        root.insert("version"_Str, cache_u64(CACHE_VERSION));
        return write_json(record, Json::Object(rstd::move(root)));
    }

    auto commit_success(const cpp::PreparedUnit&    unit,
                        const CacheDecision&        decision,
                        const CompileOutputDigests* verified = nullptr)
        -> CacheResult<Option<CachedArtifactIdentity>> {
        auto digests         = JsonMap::make();
        auto object_identity = Option<CachedArtifactIdentity> {};
        auto digest =
            [&](ref<rstd::path::Path> path,
                const Option<String> CompileOutputDigests::* member) -> CacheResult<String> {
            if (verified != nullptr) {
                const auto& previous = verified->*member;
                if (previous.is_none()) {
                    return Err(CacheError::Record(
                        rstd::format("shared cache did not verify compiler output '{}'", path)));
                }
                return Ok(previous->clone());
            }
            return member == &CompileOutputDigests::bmi_sha256 ? cache::content_sha256(path)
                                                               : output_content_digest(path);
        };
        if (decision.object_.is_some()) {
            auto object = output_exists(decision.object_->as_path());
            if (object.is_err()) return Err(rstd::move(object).unwrap_err());
            if (! *object) {
                return Err(CacheError::Record(rstd::format("compiler did not produce object '{}'",
                                                           decision.object_->as_path())));
            }
            auto object_digest =
                digest(decision.object_->as_path(), &CompileOutputDigests::object_digest);
            if (object_digest.is_err()) return Err(rstd::move(object_digest).unwrap_err());
            digests.insert("object"_Str, cache_string(object_digest->as_str()));
            object_identity = Some(CachedArtifactIdentity {
                .recipe  = decision.receipt_.artifact_key(),
                .content = rstd::move(object_digest).unwrap(),
            });
        }
        auto        bmi_sha256   = Option<String> {};
        const auto* bmi_artifact = cpp::unit_bmi(unit.unit);
        if (bmi_artifact != nullptr) {
            auto bmi = output_exists(bmi_artifact->path.as_path());
            if (bmi.is_err()) return Err(rstd::move(bmi).unwrap_err());
            if (! *bmi) {
                return Err(CacheError::Record(rstd::format("compiler did not produce BMI '{}'",
                                                           bmi_artifact->path.as_path())));
            }
            auto bmi_digest =
                digest(bmi_artifact->path.as_path(),
                       decision.receipt_.non_cascading_bmi ? &CompileOutputDigests::bmi_sha256
                                                           : &CompileOutputDigests::bmi_digest);
            if (bmi_digest.is_err()) return Err(rstd::move(bmi_digest).unwrap_err());
            digests.insert("bmi"_Str, cache_string(bmi_digest->as_str()));
            if (decision.receipt_.non_cascading_bmi)
                bmi_sha256 = Some(rstd::move(bmi_digest).unwrap());
        }
        for (const auto& output : decision.receipt_.plugin_outputs) {
            if (verified != nullptr) {
                auto previous = verified->plugin_digests.get(output.role.as_str());
                if (previous.is_none())
                    return Err(CacheError::Record(
                        rstd::format("shared cache did not verify plugin output '{}'",
                                     output.final_path.as_path())));
                digests.insert(output.role.clone(), cache_string((**previous).as_str()));
            } else {
                auto content = output_content_digest(output.final_path.as_path());
                if (content.is_err()) return Err(rstd::move(content).unwrap_err());
                digests.insert(output.role.clone(), cache_string(content->as_str()));
            }
        }
        auto complete        = complete_receipt_json(decision.receipt_);
        auto complete_object = complete.as_object_mut();
        if (complete_object.is_none()) {
            return Err(CacheError::Record("compile cache receipt is not an object"_Str));
        }
        if (! decision.reusable_)
            (**complete_object).insert("state"_Str, cache_string("uncacheable"_str));
        (**complete_object).insert("content-digests"_Str, Json::Object(rstd::move(digests)));
        for (const auto& output : decision.stale_outputs_) {
            auto removed = remove_owned_output(output.as_path(), owner_root_.as_path());
            if (removed.is_err()) return Err(rstd::move(removed).unwrap_err());
        }
        auto written = write_json(decision.record_.as_path(), complete);
        if (written.is_err()) return Err(rstd::move(written).unwrap_err());
        if (bmi_sha256.is_some())
            remember_bmi(decision.receipt_.bmi->path.as_str(), bmi_sha256->as_str());
        else if (verified != nullptr && verified->bmi_sha256.is_some() &&
                 decision.receipt_.bmi.is_some())
            remember_bmi(decision.receipt_.bmi->path.as_str(), verified->bmi_sha256->as_str());
        return Ok(rstd::move(object_identity));
    }

    auto finish_target(const BuildLayout&                    layout,
                       const lito::package::PackageTargetId& target,
                       const Vec<PathBuf>& current_records) -> CacheResult<empty> {
        auto directory = layout.cache_target_directory(target);
        return finish_directory(directory.as_path(), current_records);
    }

    auto finish_directory(ref<rstd::path::Path> directory, const Vec<PathBuf>& current_records)
        -> CacheResult<empty> {
        auto current = rstd::collections::BTreeMap<String, empty>::make();
        for (const auto& record : current_records) {
            auto path = path_string(record.as_path());
            if (path.is_err()) return Err(rstd::move(path).unwrap_err());
            current.insert(rstd::move(path).unwrap(), empty {});
        }
        return collect_stale_records(directory, current, owner_root_.as_path());
    }
};

} // namespace lito
