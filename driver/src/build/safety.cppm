module;
#include <rstd/macro.hpp>

module lito.driver:build.safety;

import rstd;
import rstd.json;
import licrypto;
import lito.pack;
import lito.core;
import lito.system;
import lito.toolchain;
import lito.toolchain.common;
import lito.toolchain.clang;
import lito.tools;
import :build;
import :build.compile.plan;
import :cache.common;
import :config.registry;

using namespace rstd::prelude;
using namespace rstd::literals;
using namespace lito::system;

namespace lito
{
namespace
{

auto safety_cache_path(ref<rstd::path::Path> root, ref<str> name) -> PathBuf {
    return PathBuf::from(root).join(PathBuf::from(name).as_path());
}

template<typename T>
auto safety_io(rstd::io::Result<T> result, ref<str> operation, ref<rstd::path::Path> path)
    -> BuildResult<T> {
    return rstd::move(result).map_err([&](rstd::io::Error error) {
        return BuildError::System(
            SystemError::Io(operation.into(), PathBuf::from(path), rstd::move(error)));
    });
}

auto safety_cache_lock(ref<rstd::path::Path> root) -> BuildResult<rstd::fs::FileLock> {
    auto path = safety_cache_path(root, "build.lock"_str);
    auto file = rstd_try(safety_io(
        rstd::fs::OpenOptions::make().read(true).write(true).create(true).open(path.as_path()),
        "open safety plugin cache lock"_str,
        path.as_path()));
    return safety_io(
        rstd::fs::FileLock::acquire(rstd::move(file), rstd::fs::FileLockMode::Exclusive),
        "lock safety plugin cache"_str,
        path.as_path());
}

struct SafetySource {
    lito::registry::EmbeddedPackageInput              input;
    lito::registry::VerifiedRegistryPackageDescriptor recipe;
};

auto safety_source(const lito::registry::EmbeddedPackageProvider& provider, ref<str> name)
    -> BuildResult<SafetySource> {
    auto input = provider.resolve != nullptr ? provider.resolve(provider.context, name)
                                             : Option<lito::registry::EmbeddedPackageInput> {};
    if (input.is_none())
        return Err(BuildError::Message(
            rstd::format("build.safety requires the embedded '{}' sources", name)));
    auto recipe = lito::registry::parse_verified_publish_candidate(input->descriptor);
    if (recipe.is_err())
        return Err(BuildError::Message(rstd::format(
            "invalid embedded '{}' descriptor: {}", name, recipe.unwrap_err().message.as_str())));
    if (recipe->package.name.as_str() != name)
        return Err(BuildError::Message(rstd::format("unexpected package for embedded '{}'", name)));
    return Ok(SafetySource { .input = *input, .recipe = rstd::move(recipe).unwrap() });
}

auto materialize_safety_source(const SafetySource& package, ref<rstd::path::Path> root)
    -> BuildResult<PathBuf> {
    const auto& recipe  = package.recipe;
    auto        name    = recipe.package.name.as_str();
    auto        archive = safety_cache_path(root, rstd::format("{}.tar.zst", name).as_str());
    rstd_try(safety_io(rstd::fs::write_atomic(archive.as_path(), package.input.archive),
                       "write embedded safety sources"_str,
                       archive.as_path()));
    auto blob = lito::registry::verify_registry_blob_file(
        rstd::move(archive), recipe.package, recipe.archive.checksum);
    if (blob.is_err()) {
        return Err(BuildError::Message(rstd::format("cannot verify embedded safety sources: {}",
                                                    blob.unwrap_err().message.as_str())));
    }
    auto source    = safety_cache_path(root, name);
    auto inspected = lito::registry::PackageArchiveInspector::inspect_at_root(
        *blob, recipe.package, recipe.version, source.as_path());
    if (inspected.is_err()) {
        return Err(BuildError::Message(rstd::format("cannot read embedded safety sources: {}",
                                                    inspected.unwrap_err().message.as_str())));
    }
    auto exists = rstd_try(safety_io(
        rstd::fs::exists(source.as_path()), "inspect cached safety sources"_str, source.as_path()));
    if (exists) {
        rstd_try(safety_io(rstd::fs::remove_dir_all(source.as_path()),
                           "remove cached safety sources"_str,
                           source.as_path()));
    }
    auto materialized = lito::source::materialize_source_tree(inspected->tree, source.as_path());
    if (materialized.is_err()) {
        return Err(BuildError::Message(rstd::format(
            "cannot materialize embedded safety sources: {}", materialized.unwrap_err())));
    }
    return Ok(rstd::move(source));
}

auto safety_artifact_path(ref<rstd::path::Path> root, ref<str> digest, ref<str> filename)
    -> PathBuf {
    auto artifacts = safety_cache_path(root, "artifacts"_str);
    auto directory = safety_cache_path(artifacts.as_path(), digest);
    return safety_cache_path(directory.as_path(), filename);
}

auto safety_usage(PathBuf artifact, ref<str> key, ref<str> digest) -> ResolvedCompilerPluginUsage {
    return ResolvedCompilerPluginUsage {
        .plugin    = rstd::move(artifact),
        .name      = "safety"_Str,
        .identity  = rstd::format("lito-safety-plugin-v2\n{}\n{}", key, digest),
        .llvm_pass = true,
    };
}

auto cached_safety_usage(ref<rstd::path::Path> root,
                         ref<rstd::path::Path> receipt,
                         ref<str>              key,
                         ref<str> filename) -> BuildResult<Option<ResolvedCompilerPluginUsage>> {
    auto recorded = rstd::fs::read_to_string(receipt);
    if (recorded.is_err()) return Ok(None());
    auto checksum = lito::registry::PackageChecksum::parse(recorded->as_str());
    if (checksum.is_err()) return Ok(None());
    auto artifact = safety_artifact_path(root, recorded->as_str(), filename);
    auto contents = rstd::fs::read(artifact.as_path());
    if (contents.is_err()) return Ok(None());
    auto digest = rstd_try(licrypto::sha256_hex(contents->as_slice()));
    if (digest != recorded->as_str()) return Ok(None());
    return Ok(Some(safety_usage(rstd::move(artifact), key, digest.as_str())));
}

auto publish_safety_usage(ref<rstd::path::Path> root,
                          ref<rstd::path::Path> receipt,
                          ref<str>              key,
                          ref<str>              filename,
                          ref<rstd::path::Path> compiled)
    -> BuildResult<ResolvedCompilerPluginUsage> {
    auto contents =
        rstd_try(safety_io(rstd::fs::read(compiled), "read built safety plugin"_str, compiled));
    auto digest    = rstd_try(licrypto::sha256_hex(contents.as_slice()));
    auto artifact  = safety_artifact_path(root, digest.as_str(), filename);
    auto directory = artifact.as_path().parent().unwrap();
    rstd_try(safety_io(rstd::fs::create_dir_all(directory),
                       "create safety plugin artifact directory"_str,
                       directory));
    rstd_try(safety_io(rstd::fs::write_atomic_if_changed(artifact.as_path(), contents.as_slice()),
                       "publish safety plugin artifact"_str,
                       artifact.as_path()));
    rstd_try(safety_io(rstd::fs::write_atomic(receipt, digest.as_str().as_bytes()),
                       "write safety plugin cache receipt"_str,
                       receipt));
    return Ok(safety_usage(rstd::move(artifact), key, digest.as_str()));
}

} // namespace

auto resolve_safety_plugin(const Option<lito::config::LitoBootstrapConfig>& registries,
                           const ClangToolchain&                            toolchain,
                           lito::tools::ToolResolver&                       tool_resolver)
    -> BuildResult<ResolvedCompilerPluginUsage> {
    const auto& environment = tool_resolver.environment();
    auto        provider    = registries.is_some() ? registries->embedded_packages()
                                                   : lito::registry::EmbeddedPackageProvider {};
    auto        safety      = rstd_try(safety_source(provider, "safety"_str));
    auto        plugin_sdk  = rstd_try(safety_source(provider, "lito-plugin-sdk"_str));
    const auto& host_target = toolchain.compiler_default_target_info();
    auto        host        = detect_host_info();
    if (host.is_err()) {
        return Err(BuildError::Message(
            rstd::format("cannot detect safety plugin host: {}", host.unwrap_err())));
    }
    if (host_target.architecture != host->architecture || host_target.platform_name() != host->os) {
        return Err(BuildError::Message(rstd::format("build.safety needs a native Clang SDK, but "
                                                    "the compiler defaults to '{}' on host '{}-{}'",
                                                    host_target.triple.as_str(),
                                                    architecture_name(host->architecture),
                                                    host->os.as_str())));
    }
    auto compiler   = toolchain.compiler_identity().clone();
    compiler.target = host_target.triple.clone();
    auto sdk        = resolve_clang_sdk(compiler, environment);
    if (sdk.is_err()) {
        return Err(BuildError::Message(
            rstd::format("build.safety requires the matching Clang SDK for '{}': {}",
                         compiler.path.as_path(),
                         sdk.unwrap_err())));
    }
    auto matched = verify_clang_sdk_version(*sdk, compiler, environment);
    if (matched.is_err()) {
        return Err(BuildError::Message(rstd::format("build.safety: {}", matched.unwrap_err())));
    }
    auto key_input = rstd::format("lito-safety-build-v2\nsource={}\nplugin-sdk={}\nhost={}\n{}",
                                  safety.recipe.archive.checksum.text(),
                                  plugin_sdk.recipe.archive.checksum.text(),
                                  host_target.triple.as_str(),
                                  sdk->identity.as_str());
    auto key       = rstd_try(licrypto::sha256_hex(key_input.as_str()));
    auto data      = LitoDataRoot::resolve();
    if (data.is_err()) return Err(rstd::into<BuildError>(rstd::move(data).unwrap_err()));
    auto cache = safety_cache_path(data->root(), "tools/safety"_str);
    auto root  = safety_cache_path(cache.as_path(), key.as_str());
    rstd_try(safety_io(rstd::fs::create_dir_all(root.as_path()),
                       "create safety plugin cache"_str,
                       root.as_path()));
    root      = rstd_try(safety_io(
        rstd::fs::canonicalize(root.as_path()), "resolve safety plugin cache"_str, root.as_path()));
    auto lock = rstd_try(safety_cache_lock(root.as_path()));
    (void)lock;
    auto receipt  = safety_cache_path(root.as_path(), "artifact.sha256"_str);
    auto filename = plugin_filename("lito-safety"_str, host_target);
    auto cached   = rstd_try(
        cached_safety_usage(root.as_path(), receipt.as_path(), key.as_str(), filename.as_str()));
    if (cached.is_some()) return Ok(rstd::move(cached).unwrap());

    auto request           = BuildRequest {};
    request.selection.root = rstd_try(materialize_safety_source(safety, root.as_path()));
    request.sources.builtin_packages.push(lito::source::BuiltinPackageSourceEntry {
        .id     = "lito-plugin-sdk"_Str,
        .source = lito::source::BuiltinPackageSource::Path(
            rstd_try(materialize_safety_source(plugin_sdk, root.as_path()))),
    });
    request.selection.packages.push("safety"_Str);
    request.build_directory             = safety_cache_path(root.as_path(), "build"_str);
    request.lock.path                   = safety_cache_path(root.as_path(), "lito.lock"_str);
    request.configuration.toolchain.cxx = compiler.path.clone();
    request.configuration.toolchain.cc  = compiler.c_path.clone();
    request.configuration.toolchain.ar  = PathBuf::from(toolchain.ar_path());
    request.configuration.standard_library =
        lito::config::standard_library_selection(sdk->standard_library);
    request.configuration.language_standard     = "c++20"_Str;
    request.configuration.global_options.safety = Some(false);
    request.sources.network                     = lito::source::NetworkPolicy::Offline;
    request.profile = Some(lito::manifest::BuildProfileName { .value = "release"_Str });
    auto built      = rstd_try(build_with_tool_resolver(request, tool_resolver));
    for (const auto& plugin : built.compiler_plugins) {
        if (plugin.target.package != "safety"_str) continue;
        return publish_safety_usage(root.as_path(),
                                    receipt.as_path(),
                                    key.as_str(),
                                    filename.as_str(),
                                    plugin.plugin.as_path());
    }
    return Err(BuildError::Message("safety plugin build did not produce a Clang plugin"_Str));
}

struct SafetyEffectUnit {
    cpp::UnitId              unit;
    FrontendPluginInvocation invocation;
    PathBuf                  summary;
};

auto prepare_safety_effect_units(CompilePlan&                               plan,
                                 const Vec<cpp::PreparedUnit>&              units,
                                 const Vec<Option<CachedArtifactIdentity>>& objects,
                                 ref<rstd::path::Path>                      output,
                                 Vec<SafetyEffectUnit>& result) -> BuildResult<empty> {
    auto root = safety_cache_path(output, "safety-effects"_str);
    for (auto unit = cpp::UnitId {}; unit < plan.nodes.len(); ++unit) {
        auto&       node    = plan.nodes[unit];
        auto&       compile = node.invocation;
        const auto& source  = units[unit].unit;
        if (node.completed || compile.is_none() || objects[unit].is_some() ||
            source.compile_test != nullptr || ! source.context->allows_build_plugin())
            continue;
        auto key =
            rstd_try(licrypto::sha256_hex(rstd_try(path_string(source.object.as_path())).as_str()));
        auto summary =
            safety_cache_path(root.as_path(), rstd::format("tu-{}.json", key.as_str()).as_str());
        rstd_try(ClangToolchain::attach_plugin_output(
            *compile, "safety"_str, "effects"_str, "1"_str, summary.as_path()));
        result.push(SafetyEffectUnit {
            .unit       = unit,
            .invocation = ClangToolchain::prepare_frontend_plugin(
                *compile, source.source.as_path(), "safety effect analysis"_str),
            .summary = rstd::move(summary),
        });
    }
    return Ok(empty {});
}

namespace
{

auto effect_command(const FrontendPluginInvocation& base, String option)
    -> FrontendPluginInvocation {
    auto arguments = base.arguments.clone();
    arguments.push(rstd::move(option));
    return FrontendPluginInvocation {
        .arguments         = rstd::move(arguments),
        .working_directory = base.working_directory.clone(),
        .source            = base.source.clone(),
        .action            = base.action.clone(),
    };
}

auto run_effect_commands(const ClangToolchain&                toolchain,
                         const Vec<FrontendPluginInvocation>& commands,
                         ResolvedCompileExecution             policy) -> BuildResult<empty> {
    if (commands.is_empty()) return Ok(empty {});
    auto limit = policy.jobs < policy.max_in_flight ? policy.jobs : policy.max_in_flight;
    if (commands.len() < limit) limit = commands.len();
    auto executor = rstd_try(CompileExecutor::create(limit, limit));
    auto error    = Option<BuildError> {};
    auto failure  = Option<BuildError> {};
    auto failed   = commands.len();
    auto next     = usize {};
    auto active   = usize {};
    while (active != usize {} || (error.is_none() && next < commands.len())) {
        while (error.is_none() && next < commands.len() && active < limit) {
            auto submitted = executor.submit(
                cpp::UnitId(next), [&, index = next]() -> ToolchainResult<CompileCommandResult> {
                    auto elapsed = rstd_try(toolchain.execute_frontend_plugin(commands[index]));
                    return Ok(CompileCommandResult { .elapsed = elapsed });
                });
            if (submitted.is_err()) {
                error = Some(rstd::move(submitted).unwrap_err());
                break;
            }
            ++next;
            ++active;
        }
        if (active == usize {}) break;
        auto completed = executor.recv();
        if (completed.is_err()) {
            error = Some(rstd::move(completed).unwrap_err());
            break;
        }
        --active;
        if (completed->outcome.is_err() && completed->node < failed) {
            failed  = completed->node;
            failure = Some(rstd::into<BuildError>(rstd::move(completed->outcome).unwrap_err()));
        }
    }
    executor.finish();
    if (error.is_some()) return Err(rstd::move(error).unwrap());
    if (failure.is_some()) return Err(rstd::move(failure).unwrap());
    return Ok(empty {});
}

auto effect_digest(ref<rstd::path::Path> path) -> BuildResult<String> {
    auto bytes = rstd_try(safety_io(rstd::fs::read(path), "read safety effect artifact"_str, path));
    return Ok(rstd_try(licrypto::sha256_hex(bytes.as_slice())));
}

auto verified_effect(ref<rstd::path::Path> path, ref<rstd::path::Path> receipt) -> Option<String> {
    auto recorded = rstd::fs::read_to_string(receipt);
    if (recorded.is_err()) return None();
    auto digest = effect_digest(path);
    if (digest.is_err() || digest->as_str() != recorded->as_str()) return None();
    return Some(rstd::move(digest).unwrap());
}

auto record_effect(ref<rstd::path::Path> path, ref<rstd::path::Path> receipt)
    -> BuildResult<String> {
    auto digest = rstd_try(effect_digest(path));
    rstd_try(safety_io(rstd::fs::write_atomic(receipt, digest.as_str().as_bytes()),
                       "write safety effect receipt"_str,
                       receipt));
    return Ok(rstd::move(digest));
}

struct SummaryArtifact {
    PathBuf        data;
    PathBuf        receipt;
    Option<String> digest;
};

auto summary_artifact(ref<rstd::path::Path> root, ref<str> key, ref<str> kind) -> SummaryArtifact {
    auto name    = rstd::format("{}-{}", kind, key);
    auto data    = safety_cache_path(root, rstd::format("{}.json", name.as_str()).as_str());
    auto receipt = safety_cache_path(root, rstd::format("{}.sha256", name.as_str()).as_str());
    auto digest  = verified_effect(data.as_path(), receipt.as_path());
    return { rstd::move(data), rstd::move(receipt), rstd::move(digest) };
}

auto populate_effect_index(const ClangToolchain&              toolchain,
                           const ResolvedCompilerPluginUsage& plugin,
                           ref<rstd::path::Path>              root,
                           ref<rstd::path::Path>              output,
                           const Vec<SafetyEffectUnit>&       summaries) -> BuildResult<empty> {
    auto paths = rstd::json::Array::make();
    for (const auto& unit : summaries) {
        auto name = rstd_try(path_string(unit.summary.as_path()));
        paths.push(rstd::json::Value::String(rstd::move(name)));
    }
    auto list     = safety_cache_path(root, "inputs.json"_str);
    auto contents = rstd::json::to_string(rstd::json::Value::Array(rstd::move(paths)));
    rstd_try(safety_io(rstd::fs::write_atomic(list.as_path(), contents.as_str().as_bytes()),
                       "write safety effect inputs"_str,
                       list.as_path()));
    auto source = safety_cache_path(root, "merge.cpp"_str);
    rstd_try(safety_io(rstd::fs::write_atomic(source.as_path(), ""_str.as_bytes()),
                       "write safety effect merge unit"_str,
                       source.as_path()));
    auto command = Vec<String>::make();
    rstd_try(tools::command::push_path(command, toolchain.compiler_identity().path.as_path()));
    command.push("-fsyntax-only"_Str);
    auto usage = ResolvedCompilerPluginUsage {
        .plugin   = plugin.plugin.clone(),
        .name     = plugin.name.clone(),
        .identity = plugin.identity.clone(),
    };
    usage.arguments.push(rstd::format("merge={}", rstd_try(path_string(list.as_path())).as_str()));
    usage.arguments.push(rstd::format("out={}", rstd_try(path_string(output)).as_str()));
    rstd_try(ClangToolchain::append_plugin_arguments(command, usage));
    rstd_try(tools::command::push_path(command, source.as_path()));
    rstd_try(toolchain.execute_frontend_plugin(FrontendPluginInvocation {
        .arguments         = rstd::move(command),
        .working_directory = PathBuf::from(root),
        .source            = rstd::move(source),
        .action            = "safety effect merge"_Str,
    }));
    return Ok(empty {});
}

} // namespace

auto check_safety_effects(const ClangToolchain&                      toolchain,
                          const ResolvedCompilerPluginUsage&         plugin,
                          ref<rstd::path::Path>                      output,
                          const Vec<SafetyEffectUnit>&               units,
                          const Vec<Option<CachedArtifactIdentity>>& objects,
                          ResolvedCompileExecution                   policy) -> BuildResult<empty> {
    if (units.is_empty()) return Ok(empty {});
    auto root = safety_cache_path(output, "safety-effects"_str);
    rstd_try(safety_io(rstd::fs::create_dir_all(root.as_path()),
                       "create safety effect cache"_str,
                       root.as_path()));
    auto lock = rstd_try(safety_cache_lock(root.as_path()));
    (void)lock;

    auto keys       = Vec<String>::with_capacity(units.len());
    auto index_seed = rstd::format("lito-safety-index-v2\n{}\n", plugin.identity.as_str());
    auto commands   = Vec<FrontendPluginInvocation>::make();
    for (const auto& unit : units) {
        const auto& identity = objects[unit.unit];
        if (identity.is_none())
            return Err(
                BuildError::Message("safety analysis requires a compiled translation unit"_Str));
        auto digest = rstd_try(effect_digest(unit.summary.as_path()));
        auto seed   = rstd::format("lito-safety-check-input-v2\n{}\n{}\n{}\n{}\n",
                                   plugin.identity.as_str(),
                                   identity->recipe.as_str(),
                                   identity->content.as_str(),
                                   digest.as_str());
        keys.push(rstd_try(licrypto::sha256_hex(seed.as_str())));
        index_seed.push_str(digest.as_str());
        index_seed.push_ascii('\n');
    }
    auto index_key = rstd_try(licrypto::sha256_hex(index_seed.as_str()));
    auto index     = summary_artifact(root.as_path(), index_key.as_str(), "index"_str);
    if (index.digest.is_none()) {
        rstd_try(
            populate_effect_index(toolchain, plugin, root.as_path(), index.data.as_path(), units));
        index.digest = Some(rstd_try(record_effect(index.data.as_path(), index.receipt.as_path())));
    }

    auto receipts   = Vec<PathBuf>::make();
    auto index_path = rstd_try(path_string(index.data.as_path()));
    for (usize i {}; i < units.len(); ++i) {
        auto key = rstd_try(licrypto::sha256_hex(
            rstd::format("lito-safety-check-v1\n{}\n{}\n", keys[i].as_str(), index.digest->as_str())
                .as_str()));
        auto receipt =
            safety_cache_path(root.as_path(), rstd::format("check-{}.ok", key.as_str()).as_str());
        auto previous = rstd::fs::read_to_string(receipt.as_path());
        if (previous.is_ok() && previous->as_str() == "ok\n"_str) continue;
        commands.push(
            effect_command(units[i].invocation,
                           rstd::format("-fplugin-arg-safety-check={}", index_path.as_str())));
        receipts.push(rstd::move(receipt));
    }
    rstd_try(run_effect_commands(toolchain, commands, policy));
    for (const auto& receipt : receipts)
        rstd_try(safety_io(rstd::fs::write_atomic(receipt.as_path(), "ok\n"_str.as_bytes()),
                           "write safety check receipt"_str,
                           receipt.as_path()));
    return Ok(empty {});
}

} // namespace lito
