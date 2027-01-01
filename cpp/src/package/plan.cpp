module;
#include <rstd/macro.hpp>

module lito.cpp;

import :package.plan;

import rstd;
import licrypto;
import lito.core;
import :bmi;
import :build.plan;
import :build.scan;
import :compiler.binding;
import :compiler.option;
import :header;
import :package.metadata;
import :package.spec;
import :package.target;
import :usage;
import :c.compiler;

using namespace rstd::prelude;
using namespace rstd::literals;
using lito::dependency::CppLanguageRequirements;

namespace lito::cpp
{

auto append_unique(Vec<String>& output, const Vec<String>& input) -> void {
    for (const auto& value : input) {
        auto present = false;
        for (const auto& existing : output) {
            if (existing == value.as_str()) {
                present = true;
                break;
            }
        }
        if (! present) output.push(value.clone());
    }
}

auto append_unique(Vec<String>& output, ref<str> input) -> void {
    for (const auto& existing : output) {
        if (existing.as_str() == input) return;
    }
    output.push(String::make(input));
}

auto append_all(Vec<String>& output, const Vec<String>& input) -> void {
    for (const auto& value : input) output.push(value.clone());
}

auto append_unique(Vec<PathBuf>& output, const Vec<PathBuf>& input) -> void {
    for (const auto& value : input) {
        auto present = false;
        for (const auto& existing : output) {
            if (existing.as_path() == value.as_path()) {
                present = true;
                break;
            }
        }
        if (! present) output.push(value.clone());
    }
}

auto append_unique(CppArgumentLayer& output, const CppArgumentLayer& input) -> void {
    for (const auto& occurrence : input.occurrences) {
        auto present = false;
        for (const auto& existing : output.occurrences) {
            if (existing.raw_tokens == occurrence.raw_tokens) {
                present = true;
                break;
            }
        }
        if (! present) {
            output.occurrences.push(as<Clone>(occurrence).clone());
        }
    }
}

auto append_unique(lito::c::CArgumentLayer& output, const lito::c::CArgumentLayer& input) -> void {
    for (const auto& occurrence : input.occurrences) {
        auto present = false;
        for (const auto& existing : output.occurrences) {
            if (existing.raw_tokens == occurrence.raw_tokens) {
                present = true;
                break;
            }
        }
        if (! present) output.occurrences.push(occurrence.clone());
    }
}

auto append_language_arguments(LanguageArgumentLayer&       output,
                               const LanguageArgumentLayer& input,
                               ref<str>                     consumer,
                               ref<str> provider) -> lito::package::PackageResult<empty> {
    if (output.is_C()) {
        if (! input.is_C()) {
            return Err(lito::package::PackageError::Message(
                rstd::format("C target '{}' cannot consume C++ compiler arguments from '{}'",
                             consumer,
                             provider)));
        }
        append_unique(output.as_C().layer, input.as_C().layer);
        return Ok(empty {});
    }
    if (input.is_Cpp()) {
        append_unique(output.as_Cpp().layer, input.as_Cpp().layer);
        return Ok(empty {});
    }
    for (const auto& occurrence : input.as_C().layer.occurrences) {
        if (! occurrence.argument.is_Common()) {
            return Err(lito::package::PackageError::Message(rstd::format(
                "C++ target '{}' cannot consume language-specific C compiler arguments from '{}'",
                consumer,
                provider)));
        }
        output.as_Cpp().layer.occurrences.push(CppCompilerArgumentOccurrence {
            .argument = CppCompilerArgument::Common(
                as<Clone>(occurrence.argument.as_Common().argument).clone()),
            .raw_tokens = as<Clone>(occurrence.raw_tokens).clone(),
            .range      = occurrence.range,
            .source     = occurrence.source.clone(),
        });
    }
    return Ok(empty {});
}

auto c_source_arguments(const LanguageArgumentLayer& input) -> lito::c::CArgumentLayer {
    if (input.is_C()) return input.as_C().layer.clone();
    return project_cpp_arguments_to_c(input.as_Cpp().layer);
}

auto append_unique(lito::link::Requirements& output, const lito::link::Requirements& input)
    -> void {
    lito::link::append_requirements(output, input);
}

auto append_target_link_requirements(lito::link::Requirements& output,
                                     const UsageRequirements&  usage,
                                     const CompileContext&     context) -> void {
    append_unique(output, usage.link_requirements);
    const auto exceptions =
        context.language.is_Cpp() && context.language.as_Cpp().options.language.exceptions;
    for (const auto& library : usage.cpp_requirements.exception_system_libraries) {
        if (library.exceptions == exceptions)
            lito::link::append_system_library(
                output, library.name.as_str(), library.source.as_str());
    }
}

auto append_unique(lito::link::Requirements& output, const ResolvedExternalDependency& input)
    -> void {
    append_unique(output, input.link_requirements);
    for (const auto& target : input.targets) {
        if (target.compile_arguments.is_C()) {
            for (const auto& occurrence : target.compile_arguments.as_C().layer.occurrences) {
                if (! occurrence.argument.is_Common() ||
                    ! occurrence.argument.as_Common().argument.is_Threading())
                    continue;
                output.posix_threads = true;
                append_unique(output.thread_sources, occurrence.source.as_str());
            }
        } else {
            for (const auto& occurrence : target.compile_arguments.as_Cpp().layer.occurrences) {
                if (! occurrence.argument.is_Common() ||
                    ! occurrence.argument.as_Common().argument.is_Threading())
                    continue;
                output.posix_threads = true;
                append_unique(output.thread_sources, occurrence.source.as_str());
            }
        }
    }
}

auto append_external_link_input(Vec<PlannedLinkInput>&                      inputs,
                                Option<lito::link::RustStaticRuntimeUsage>& rust_runtime,
                                const ResolvedExternalDependency&           external,
                                ref<str> target) -> lito::package::PackageResult<empty> {
    const auto& incoming = external.link_compatibility.rust_static_runtime;
    if (incoming.is_none()) {
        if (! external.link_arguments.tokens.is_empty()) {
            inputs.push(PlannedLinkInput::External(external.link_arguments.clone()));
        }
        return Ok(empty {});
    }
    if (rust_runtime.is_some()) {
        if (rust_runtime->artifact_identity == incoming->artifact_identity.as_str()) {
            return Ok(empty {});
        }
        return Err(lito::package::PackageError::Message(rstd::format(
            "Rust static runtime conflict in final target '{}': {} ({}) conflicts with {} ({}); "
            "aggregate the Rust crates behind one Cargo facade staticlib",
            target,
            rust_runtime->source.as_str(),
            rust_runtime->artifact_identity.as_str(),
            incoming->source.as_str(),
            incoming->artifact_identity.as_str())));
    }
    rust_runtime = Some(incoming->clone());
    if (! external.link_arguments.tokens.is_empty()) {
        inputs.push(PlannedLinkInput::External(external.link_arguments.clone()));
    }
    return Ok(empty {});
}

auto append_unique(Vec<TargetId>& output, TargetId value) -> bool {
    for (auto existing : output) {
        if (existing == value) return false;
    }
    output.emplace_back(value);
    return true;
}

auto append_unique(Vec<TargetId>& output, const Vec<TargetId>& input) -> void {
    for (auto value : input) append_unique(output, value);
}

auto target_text(const lito::package::PackageTargetId& id) -> String {
    return rstd::format("{}::{}::{}",
                        id.package.as_str(),
                        lito::package::package_target_kind_name(id.kind),
                        id.name.as_str());
}

auto target_index(const PackageMetadata& package, const lito::package::PackageTargetId& id)
    -> Option<TargetId> {
    for (auto candidate = TargetId {}; candidate < package.targets.len(); ++candidate) {
        if (package.targets[candidate].id == id) return Some(candidate);
    }
    return None();
}

auto target_index(const PackageSpec& package, const lito::package::PackageTargetId& id)
    -> Option<TargetId> {
    for (auto candidate = TargetId {}; candidate < package.targets.len(); ++candidate) {
        if (package.targets[candidate].id == id) return Some(candidate);
    }
    return None();
}

struct PublicUsage {
    Vec<PathBuf>          include_directories;
    Vec<String>           definitions;
    LanguageArgumentLayer arguments;
    Vec<String>           external_identities;
};

auto visit_target(const PackageMetadata& package,
                  TargetId               target,
                  Vec<uint8_t>&          colors,
                  Vec<TargetId>&         target_order) -> lito::package::PackageResult<empty> {
    auto& color = colors[target];
    if (color == 2) return Ok(empty {});
    if (color == 1) {
        return Err(lito::package::PackageError::Message(rstd::format(
            "target dependency cycle at '{}'", target_text(package.targets[target].id).as_str())));
    }

    color = 1;
    for (auto pass = usize {}; pass < usize(2); ++pass) {
        const auto link_only = pass == usize {};
        for (const auto& dependency : package.targets[target].dependencies) {
            const auto dependency_link_only = dependency.consumption.usage.uses_link() &&
                                              ! dependency.consumption.usage.uses_compile();
            if (dependency_link_only != link_only) continue;
            auto found = target_index(package, dependency.target);
            if (found.is_none()) {
                return Err(lito::package::PackageError::Message(
                    rstd::format("target '{}' depends on unknown target '{}'",
                                 target_text(package.targets[target].id).as_str(),
                                 target_text(dependency.target).as_str())));
            }
            auto nested = visit_target(package, *found, colors, target_order);
            if (nested.is_err()) return nested;
        }
    }
    color = 2;
    target_order.emplace_back(target);
    return Ok(empty {});
}

auto visit_link_target(const PackageMetadata& package,
                       TargetId               target,
                       bool                   link_stdlib,
                       bool                   public_interface_only,
                       Vec<uint8_t>&          colors,
                       Vec<TargetId>&         target_order) -> lito::package::PackageResult<empty> {
    auto& color = colors[target];
    if (color == 2) return Ok(empty {});
    if (color == 1) {
        return Err(lito::package::PackageError::Message(rstd::format(
            "target dependency cycle at '{}'", target_text(package.targets[target].id).as_str())));
    }

    color = 1;
    for (auto pass = usize {}; pass < usize(2); ++pass) {
        const auto link_only = pass == usize {};
        for (const auto& dependency : package.targets[target].dependencies) {
            if (! dependency.consumption.usage.uses_link() ||
                ! dependency.links.matches(link_stdlib))
                continue;
            if (public_interface_only && ! dependency.consumption.is_public) {
                continue;
            }
            const auto dependency_link_only = ! dependency.consumption.usage.uses_compile();
            if (dependency_link_only != link_only) {
                continue;
            }
            auto found = target_index(package, dependency.target);
            if (found.is_none()) {
                return Err(lito::package::PackageError::Message(
                    rstd::format("target '{}' depends on unknown target '{}'",
                                 target_text(package.targets[target].id).as_str(),
                                 target_text(dependency.target).as_str())));
            }
            const auto nested_public_interface_only =
                package.targets[*found].artifact_kind == ArtifactKind::SharedLibrary;
            auto nested = visit_link_target(
                package, *found, link_stdlib, nested_public_interface_only, colors, target_order);
            if (nested.is_err()) return nested;
        }
    }
    color = 2;
    target_order.emplace_back(target);
    return Ok(empty {});
}

auto external_has_public_link_usage(const ResolvedExternalDependency& dependency) -> bool {
    return dependency.targets.iter().any([&](auto target) {
        return target->consumption.is_public && target->consumption.usage.uses_link();
    });
}

auto resolve_import_requirements(const PackageMetadata& package,
                                 const Vec<TargetId>&   target_order,
                                 Vec<CompileContext>&   contexts)
    -> lito::package::PackageResult<empty> {
    if (contexts.len() != package.targets.len()) {
        return Err(lito::package::PackageError::Message(
            "import requirement contexts do not match package targets"_Str));
    }
    auto selected = Vec<bool>::with_capacity(package.targets.len());
    for (auto target = TargetId {}; target < package.targets.len(); ++target) {
        selected.emplace_back(false);
    }
    for (auto target : target_order) selected[target] = true;

    auto changed = true;
    while (changed) {
        changed = false;
        for (auto importer : target_order) {
            for (const auto& dependency : package.targets[importer].dependencies) {
                if (! dependency.consumption.usage.uses_compile()) continue;
                auto provider = target_index(package, dependency.target);
                if (provider.is_none() || ! selected[*provider]) {
                    return Err(lito::package::PackageError::Message(rstd::format(
                        "import requirement dependency '{}' of target '{}' is not selected",
                        target_text(dependency.target).as_str(),
                        target_text(package.targets[importer].id).as_str())));
                }
                if (package.targets[importer].language == lito::manifest::PackageLanguage::C) {
                    if (package.targets[*provider].language ==
                        lito::manifest::PackageLanguage::Cpp) {
                        return Err(lito::package::PackageError::Message(
                            rstd::format("C target '{}' cannot import C++ target '{}'",
                                         target_text(package.targets[importer].id).as_str(),
                                         target_text(package.targets[*provider].id).as_str())));
                    }
                    continue;
                }
                if (package.targets[*provider].language == lito::manifest::PackageLanguage::C) {
                    continue;
                }
                auto& importer_context = contexts[importer].language.as_Cpp();
                auto& provider_context = contexts[*provider].language.as_Cpp();
                if (merge_cpp_import_requirements(importer_context.options,
                                                  provider_context.options)) {
                    changed = true;
                }
            }
        }
    }
    return Ok(empty {});
}

auto context_id(const CompileContext& context) -> String {
    auto result = context.attachment_prefix.clone();
    result.push_str("lito-compile-context-v6\n"_str);
    if (context.language.is_C()) {
        const auto& c = context.language.as_C();
        result.push_str("language:c\n"_str);
        result.push_str(lito::c::c_compile_identity(c.options).as_str());
        for (const auto& identity : context.external_identities) {
            result.push_str(
                rstd::format("external:{}:{}\n", identity.len(), identity.as_str()).as_str());
        }
        return result;
    }
    const auto& cpp = context.language.as_Cpp();
    result.push_str("language:cpp\n"_str);
    result.push_str(bmi_representation_name(cpp.bmi.representation));
    result.push_ascii('\n');
    result.push_str(bmi_source_embedding_name(cpp.bmi.source_embedding));
    result.push_ascii('\n');
    result.push_str(cpp_compile_identity(cpp.options).as_str());
    result.push_str(cpp_public_requirements_identity(cpp.public_requirements).as_str());
    for (const auto& identity : context.external_identities) {
        result.push_str(
            rstd::format("external:{}:{}\n", identity.len(), identity.as_str()).as_str());
    }
    return result;
}

auto scan_context_id(const CompileContext& context) -> String {
    auto result = "lito-scan-context-v4\n"_Str;
    if (context.language.is_C()) {
        const auto& c = context.language.as_C();
        result.push_str("language:c\n"_str);
        result.push_str(lito::c::c_scan_identity(c.options).as_str());
        for (const auto& identity : context.external_identities) {
            result.push_str(
                rstd::format("external:{}:{}\n", identity.len(), identity.as_str()).as_str());
        }
        return result;
    }
    const auto& cpp = context.language.as_Cpp();
    result.push_str("language:cpp\n"_str);
    result.push_str(bmi_representation_name(cpp.bmi.representation));
    result.push_ascii('\n');
    result.push_str(bmi_source_embedding_name(cpp.bmi.source_embedding));
    result.push_ascii('\n');
    result.push_str(cpp_scan_identity(cpp.options).as_str());
    result.push_str(cpp_public_requirements_identity(cpp.public_requirements).as_str());
    if (! context.accepts_build_plugin) result.push_str("build-plugin:disabled\n"_str);
    for (const auto& identity : context.external_identities) {
        result.push_str(
            rstd::format("external:{}:{}\n", identity.len(), identity.as_str()).as_str());
    }
    return result;
}

auto attachment_context(const CompileContext&   library,
                        const CompileContext&   consumer,
                        const AttachmentTarget& attachment)
    -> lito::package::PackageResult<CompileContext> {
    if (! library.language.is_Cpp() || ! consumer.language.is_Cpp()) {
        return Err(lito::package::PackageError::Message(
            "target attachments currently require C++ targets"_Str));
    }
    const auto& library_cpp  = library.language.as_Cpp();
    const auto& consumer_cpp = consumer.language.as_Cpp();
    if (library_cpp.bmi.representation != consumer_cpp.bmi.representation ||
        library_cpp.bmi.source_embedding != consumer_cpp.bmi.source_embedding) {
        return Err(lito::package::PackageError::Message(
            "target attachment cannot merge different BMI requests"_Str));
    }
    auto result = library.clone();
    auto merged =
        merge_cpp_options(rstd::move(result.language.as_Cpp().options), consumer_cpp.options);
    if (merged.is_err()) {
        auto error   = rstd::move(merged).unwrap_err();
        auto context = rstd::format("target attachment '{}' to '{}'",
                                    target_text(attachment.consumer_target).as_str(),
                                    target_text(attachment.library_target).as_str());
        if (error.is_Message()) {
            error.as_Message().message =
                rstd::format("{}: {}", context.as_str(), error.as_Message().message.as_str());
        } else {
            auto& source = error.as_Argument().context;
            source = source.is_empty() ? rstd::move(context)
                                       : rstd::format("{}; {}", context.as_str(), source.as_str());
        }
        return Err(lito::package::PackageError::Configuration(erase_error(rstd::move(error))));
    }
    auto& result_cpp               = result.language.as_Cpp();
    result_cpp.options             = rstd::move(merged).unwrap();
    result_cpp.public_requirements = merge_cpp_public_requirements(
        rstd::move(result_cpp.public_requirements), consumer_cpp.public_requirements);
    append_unique(result.external_identities, consumer.external_identities);
    result.accepts_build_plugin = consumer.accepts_build_plugin;
    result.attachment_prefix = rstd::format("lito-attachment-context-v1\nconsumer:{}\nlibrary:{}\n",
                                            target_text(attachment.consumer_target).as_str(),
                                            target_text(attachment.library_target).as_str());
    refresh_compile_context_identity(result);
    return Ok(rstd::move(result));
}

} // namespace lito::cpp

namespace lito::cpp
{

auto CompileContext::for_standard_library() const -> CompileContext {
    auto result = CompileContext {
        .attachment_prefix    = attachment_prefix.clone(),
        .language             = as<Clone>(language).clone(),
        .external_identities  = as<Clone>(external_identities).clone(),
        .accepts_build_plugin = false,
    };
    result.language.as_Cpp().options.common.prefix_maps.retain(
        [](const compiler::PathPrefixMap& mapping) {
            return ! mapping.package_default;
        });
    result.id      = context_id(result);
    result.scan_id = scan_context_id(result);
    return result;
}

auto refresh_compile_context_identity(CompileContext& context) -> void {
    context.id                  = context_id(context);
    context.scan_id             = scan_context_id(context);
    context.standard_library_id = String::make();
    if (context.language.is_Cpp() &&
        context.language.as_Cpp().options.common.prefix_maps.iter().any([](auto mapping) {
            return mapping->package_default;
        }))
        context.standard_library_id = context.for_standard_library().id;
}

auto source_compile_context(const CompileContext&                      base,
                            const lito::manifest::FixedSourceStandard& standard)
    -> lito::package::PackageResult<CompileContext> {
    auto result = CompileContext {};
    if (standard.is_C()) {
        if (base.language.is_C()) {
            result = base.clone();
        } else {
            if (base.c_source.is_none()) {
                return Err(lito::package::PackageError::Message(
                    "C source group has no prepared C compile context"_Str));
            }
            result.language = LanguageCompileContext::C(base.c_source->options.clone(),
                                                        base.c_source->public_requirements.clone());
            result.external_identities = as<Clone>(base.external_identities).clone();
        }
        result.language.as_C().options.standard = standard.as_C().standard;
    } else {
        if (! base.language.is_Cpp()) {
            return Err(lito::package::PackageError::Message(
                "C compile context cannot use a C++ source group standard"_Str));
        }
        result = base.clone();
        result.language.as_Cpp().options.language.standard =
            String::make(lito::manifest::cpp_standard_name(standard.as_Cpp().standard));
    }
    refresh_compile_context_identity(result);
    return Ok(rstd::move(result));
}

enum class SourceOptionMode
{
    Scan,
    Standalone,
    Module
};

auto source_option_mode(const LanguageScanResult& scan) -> SourceOptionMode {
    if (scan.is_C()) return SourceOptionMode::Standalone;
    const auto& facts = scan.as_Cpp().facts;
    if (facts.provided.is_some() || facts.implementation_module.is_some() ||
        ! facts.required_modules.is_empty())
        return SourceOptionMode::Module;
    return SourceOptionMode::Standalone;
}

template<typename Layer>
auto append_source_group(Layer&                output,
                         const Layer&          group,
                         bool                  from_dependency,
                         SourceOptionMode      mode,
                         ref<rstd::path::Path> path) -> void {
    if (from_dependency && mode == SourceOptionMode::Scan) return;
    for (const auto& occurrence : group.occurrences) {
        if (from_dependency && mode == SourceOptionMode::Module &&
            pkg_config_option_scope(occurrence.argument) == PkgConfigOptionScope::Standalone) {
            rstd::io::eprintln(
                "lito: warning: '{}': skipped '{}' from {} to preserve BMI compatibility",
                path,
                occurrence.raw_tokens[usize {}].as_str(),
                occurrence.source.as_str());
            continue;
        }
        output.occurrences.push(occurrence.clone());
    }
}

auto apply_source_groups(CompileContext&              context,
                         const ResolvedSourceOptions& selected,
                         SourceOptionMode             mode) -> lito::package::PackageResult<empty> {
    auto path      = selected.path.as_path();
    auto arguments = context.language.is_C() ? LanguageArgumentLayer::C(lito::c::CArgumentLayer {})
                                             : LanguageArgumentLayer::Cpp(CppArgumentLayer {});
    for (const auto& group : selected.groups) {
        if (group.arguments.is_C() != context.language.is_C()) {
            return Err(lito::package::PackageError::Message(
                rstd::format("source-options language does not match '{}'", path)));
        }
        if (arguments.is_C()) {
            append_source_group(arguments.as_C().layer,
                                group.arguments.as_C().layer,
                                group.from_pkg_config,
                                mode,
                                path);
        } else {
            append_source_group(arguments.as_Cpp().layer,
                                group.arguments.as_Cpp().layer,
                                group.from_pkg_config,
                                mode,
                                path);
        }
    }
    if (arguments.is_C()) {
        auto& options = context.language.as_C().options;
        auto  applied =
            lito::c::apply_c_option_layer(rstd::move(options), rstd::move(arguments.as_C().layer));
        if (applied.is_err())
            return Err(lito::package::PackageError::Configuration(
                erase_error(rstd::move(applied).unwrap_err())));
        options = rstd::move(applied).unwrap();
    } else {
        auto& options   = context.language.as_Cpp().options;
        auto  layer     = CppOptionLayer {};
        layer.arguments = rstd::move(arguments.as_Cpp().layer);
        auto applied    = apply_cpp_option_layer(rstd::move(options), rstd::move(layer));
        if (applied.is_err())
            return Err(lito::package::PackageError::Configuration(
                erase_error(rstd::move(applied).unwrap_err())));
        options = rstd::move(applied).unwrap();
    }
    refresh_compile_context_identity(context);
    return Ok(empty {});
}

auto source_compile_context(const CompileContext&                              base,
                            const Option<lito::manifest::FixedSourceStandard>& standard,
                            const SourceOptions&                               options,
                            ref<rstd::path::Path>                              path,
                            bool                                               local,
                            const LanguageScanResult*                          scan)
    -> lito::package::PackageResult<Option<CompileContext>> {
    const ResolvedSourceOptions* selected = nullptr;
    if (local) {
        for (const auto& entry : options.entries) {
            if (entry.path.as_path() == path) {
                selected = rstd::addressof(entry);
                break;
            }
        }
    }
    if (selected == nullptr && standard.is_none()) return Ok(None());
    auto context =
        standard.is_some() ? rstd_try(source_compile_context(base, *standard)) : base.clone();
    if (selected == nullptr) return Ok(Some(rstd::move(context)));
    if (! scan || ! selected->groups.iter().any([](auto group) {
            return group->from_pkg_config;
        })) {
        rstd_try(apply_source_groups(context, *selected, SourceOptionMode::Scan));
    } else {
        // Local provider flags are a compile-only contract. Preserve the scanner's projection.
        auto projection = context.clone();
        rstd_try(apply_source_groups(projection, *selected, SourceOptionMode::Scan));
        rstd_try(apply_source_groups(context, *selected, source_option_mode(*scan)));
        context.scan_id = rstd::move(projection.scan_id);
    }
    return Ok(Some(rstd::move(context)));
}

auto preprocessor_projection(const CompileContext& context)
    -> licrypto::CryptoResult<PreprocessorProjection> {
    auto       result         = PreprocessorProjection {};
    const auto append_include = [&](const CppIncludeDirectory& include) {
        auto text = include.path.as_path().to_string_lossy();
        switch (include.kind) {
        case CppIncludeDirectoryKind::Quote:
            result.quote_include_directories.push(rstd::move(text));
            break;
        case CppIncludeDirectoryKind::User:
            result.user_include_directories.push(rstd::move(text));
            break;
        case CppIncludeDirectoryKind::System:
            result.system_include_directories.push(rstd::move(text));
            break;
        case CppIncludeDirectoryKind::After:
            result.after_include_directories.push(rstd::move(text));
            break;
        }
    };
    const auto append_macro = [&](const auto& macro) {
        if (macro.action == decltype(macro.action)::Define)
            result.definitions.push(macro.value.clone());
        else
            result.undefinitions.push(macro.value.clone());
    };
    if (context.language.is_C()) {
        for (const auto& include : context.language.as_C().options.include_directories)
            append_include(include);
        for (const auto& macro : context.language.as_C().options.macros) append_macro(macro);
    } else {
        for (const auto& include :
             context.language.as_Cpp().options.preprocessor.include_directories)
            append_include(include);
        for (const auto& macro : context.language.as_Cpp().options.preprocessor.macros)
            append_macro(macro);
    }
    auto identity = "lito-preprocessor-projection-v2\n"_Str;
    for (const auto& value : result.quote_include_directories)
        identity.push_str(rstd::format("quote:{}:{}\n", value.len(), value.as_str()).as_str());
    for (const auto& value : result.user_include_directories)
        identity.push_str(rstd::format("include:{}:{}\n", value.len(), value.as_str()).as_str());
    for (const auto& value : result.system_include_directories)
        identity.push_str(rstd::format("system:{}:{}\n", value.len(), value.as_str()).as_str());
    for (const auto& value : result.after_include_directories)
        identity.push_str(rstd::format("after:{}:{}\n", value.len(), value.as_str()).as_str());
    for (const auto& value : result.framework_include_directories)
        identity.push_str(rstd::format("framework:{}:{}\n", value.len(), value.as_str()).as_str());
    for (const auto& value : result.definitions)
        identity.push_str(rstd::format("define:{}:{}\n", value.len(), value.as_str()).as_str());
    for (const auto& value : result.undefinitions)
        identity.push_str(rstd::format("undefine:{}:{}\n", value.len(), value.as_str()).as_str());
    result.identity = rstd_try(licrypto::sha256_hex(identity.as_str()));
    return Ok(rstd::move(result));
}

auto resolve_header_ownership(const PackageMetadata&  package,
                              slice<TargetId>         targets,
                              Vec<ResolvedHeaderRoot> toolchain_roots) -> HeaderOwnershipIndex {
    auto roots       = rstd::move(toolchain_roots);
    auto append_root = [&](ref<rstd::path::Path> path,
                           HeaderOwner           owner,
                           HeaderAccess          access,
                           HeaderIncludeKind     kind,
                           String                provenance) {
        if (! path.is_absolute()) return;
        auto canonical = rstd::fs::canonicalize(path);
        if (canonical.is_err()) return;
        auto metadata = rstd::fs::metadata(canonical->as_path());
        if (metadata.is_err() || ! metadata->is_dir()) return;
        roots.push(ResolvedHeaderRoot {
            .root       = rstd::move(canonical).unwrap(),
            .owner      = rstd::move(owner),
            .access     = rstd::move(access),
            .kind       = kind,
            .provenance = rstd::move(provenance),
        });
    };
    for (auto target : targets) {
        const auto& resolved = package.targets[target];
        for (const auto& root : resolved.usage.public_include_directories) {
            append_root(
                root.as_path(),
                HeaderOwner::ProjectPackage(resolved.package_source_identity.clone()),
                HeaderAccess::Public(),
                HeaderIncludeKind::User,
                rstd::format("target '{}' public include", target_text(resolved.id).as_str()));
        }
        for (const auto& root : resolved.usage.private_include_directories) {
            append_root(
                root.as_path(),
                HeaderOwner::ProjectPackage(resolved.package_source_identity.clone()),
                HeaderAccess::TargetPrivate(resolved.id.clone()),
                HeaderIncludeKind::User,
                rstd::format("target '{}' private include", target_text(resolved.id).as_str()));
        }
        for (const auto& dependency : resolved.external_dependencies) {
            for (const auto& external : dependency.targets) {
                for (const auto& root : external.header_roots) {
                    append_root(
                        root.root.as_path(),
                        as<Clone>(root.owner).clone(),
                        as<Clone>(root.access).clone(),
                        root.kind,
                        rstd::format("{} consumed by '{}'",
                                     root.provenance.as_str(),
                                     lito::package::package_target_id_text(resolved.id).as_str()));
                }
            }
        }
    }
    return HeaderOwnershipIndex::make(rstd::move(roots));
}

auto add_private_include_directory(CompileContext& context, PathBuf path) -> bool {
    const auto append = [&]<typename Directory>(Vec<Directory>& includes) {
        for (const auto& include : includes) {
            if (include.kind == decltype(include.kind)::User &&
                include.path.as_path() == path.as_path()) {
                return false;
            }
        }
        includes.push(Directory { .path = path.clone() });
        return true;
    };
    auto changed = context.language.is_C()
                       ? append(context.language.as_C().options.include_directories)
                       : append(context.language.as_Cpp().options.preprocessor.include_directories);
    if (context.c_source.is_some()) {
        changed = append(context.c_source->options.include_directories) || changed;
    }
    if (changed) refresh_compile_context_identity(context);
    return changed;
}

auto add_private_definition(ResolvedTarget& target, CompileContext& context, String definition)
    -> Result<bool, String> {
    auto separator = definition.as_str().find("="_str);
    auto name = separator.is_some() ? definition.as_str().split_at(*separator).template get<0>()
                                    : definition.as_str();
    if (name.is_empty()) {
        return Err("generated definition must have a macro name"_Str);
    }
    for (usize index {}; index < name.len(); ++index) {
        auto byte  = name.as_bytes()[index];
        auto valid = byte == u8('_') || (byte >= u8('A') && byte <= u8('Z')) ||
                     (byte >= u8('a') && byte <= u8('z')) ||
                     (index != usize {} && byte >= u8('0') && byte <= u8('9'));
        if (! valid) {
            return Err(rstd::format("generated definition '{}' has an invalid macro name",
                                    definition.as_str()));
        }
    }
    for (auto byte : definition.as_str().as_bytes()) {
        if (byte < u8(0x20) || byte == u8(0x7f)) {
            return Err(rstd::format("generated definition '{}' contains a control character",
                                    definition.as_str()));
        }
    }
    if (is_profile_owned_definition(definition.as_str()) || name == "LITO_PKG_VERSION"_str ||
        name == "LITO_COMPILER_EXTENSION"_str || name.starts_with("LITO_FEAT_"_str)) {
        return Err(rstd::format("generated definition '{}' overrides a Lito-owned setting",
                                definition.as_str()));
    }
    const auto check_existing = [&](auto action, ref<str> value) -> Result<Option<bool>, String> {
        auto existing_separator = value.find("="_str);
        auto existing_name      = existing_separator.is_some()
                                      ? value.split_at(*existing_separator).template get<0>()
                                      : value;
        if (existing_name != name) return Ok(Option<bool> {});
        using Action = decltype(action);
        if (action == Action::Define && value == definition.as_str()) return Ok(Some(false));
        return Err(rstd::format("generated definition '{}' conflicts with existing macro '{}'",
                                definition.as_str(),
                                value));
    };
    auto present = false;
    if (context.language.is_C()) {
        for (const auto& macro : context.language.as_C().options.macros) {
            auto checked = rstd_try(check_existing(macro.action, macro.value.as_str()));
            if (checked.is_some()) present = true;
        }
    } else {
        for (const auto& macro : context.language.as_Cpp().options.preprocessor.macros) {
            auto checked = rstd_try(check_existing(macro.action, macro.value.as_str()));
            if (checked.is_some()) present = true;
        }
    }
    auto c_present = false;
    if (context.c_source.is_some()) {
        for (const auto& macro : context.c_source->options.macros) {
            auto checked = rstd_try(check_existing(macro.action, macro.value.as_str()));
            if (checked.is_some()) c_present = true;
        }
    }
    if (present && (context.c_source.is_none() || c_present)) return Ok(false);
    if (! present) {
        if (context.language.is_C()) {
            lito::compiler::append_macro(context.language.as_C().options.macros,
                                         lito::c::CMacroDirective {
                                             .value = definition.clone(),
                                         });
        } else {
            lito::compiler::append_macro(context.language.as_Cpp().options.preprocessor.macros,
                                         CppMacroDirective {
                                             .value = definition.clone(),
                                         });
        }
    }
    if (context.c_source.is_some() && ! c_present) {
        lito::compiler::append_macro(context.c_source->options.macros,
                                     lito::c::CMacroDirective {
                                         .value = definition.clone(),
                                     });
    }
    append_unique(target.usage.private_definitions, definition.as_str());
    refresh_compile_context_identity(context);
    return Ok(true);
}

auto add_generated_artifact_identity(CompileContext& context, ref<str> identity) -> bool {
    for (const auto& existing : context.external_identities) {
        if (existing == identity) return false;
    }
    context.external_identities.push(String::make(identity));
    refresh_compile_context_identity(context);
    return true;
}

template<typename Target>
auto replace_generated_artifact_identity_impl(Target&         target,
                                              CompileContext& context,
                                              ref<str>        previous,
                                              ref<str>        replacement) -> bool {
    auto changed = false;
    for (auto& artifact : target.generated_artifacts) {
        if (artifact.action_identity != previous) continue;
        artifact.action_identity = String::make(replacement);
        changed                  = true;
    }
    for (auto& identity : context.external_identities) {
        if (identity != previous) continue;
        identity = String::make(replacement);
        changed  = true;
    }
    if (changed) refresh_compile_context_identity(context);
    return changed;
}

auto replace_generated_artifact_identity(ResolvedTarget& target,
                                         CompileContext& context,
                                         ref<str>        previous,
                                         ref<str>        replacement) -> bool {
    return replace_generated_artifact_identity_impl(target, context, previous, replacement);
}

auto replace_generated_artifact_identity(TargetSpec&     target,
                                         CompileContext& context,
                                         ref<str>        previous,
                                         ref<str>        replacement) -> bool {
    return replace_generated_artifact_identity_impl(target, context, previous, replacement);
}

auto compile_test_context(const CompileContext& base, const ResolvedCompileTestCase& test)
    -> lito::package::PackageResult<CompileContext> {
    if (! base.language.is_Cpp()) {
        return Err(lito::package::PackageError::Message(
            "compile tests currently require C++ targets"_Str));
    }
    auto context    = base.clone();
    auto layer      = CppOptionLayer {};
    layer.arguments = as<Clone>(test.arguments).clone();
    auto applied =
        apply_cpp_option_layer(rstd::move(context.language.as_Cpp().options), rstd::move(layer));
    if (applied.is_err()) {
        return Err(lito::package::PackageError::Configuration(
            erase_error(rstd::move(applied).unwrap_err())));
    }
    context.language.as_Cpp().options = rstd::move(applied).unwrap();
    refresh_compile_context_identity(context);
    return Ok(rstd::move(context));
}

auto resolve_source_selection(const PackageMetadata&                     package,
                              ref<str>                                   requested_profile,
                              const Vec<String>&                         requested_targets,
                              const Vec<lito::package::PackageTargetId>& exact_targets)
    -> lito::package::PackageResult<SourceTargetSelection> {
    auto profile_name =
        requested_profile.size() == usize {} ? package.default_profile.as_str() : requested_profile;
    auto profile = Option<usize> {};
    for (auto index = usize {}; index < package.profiles.len(); ++index) {
        if (package.profiles[index].name == profile_name) {
            profile = Some(index);
            break;
        }
    }
    if (profile.is_none()) {
        return Err(lito::package::PackageError::Message(
            rstd::format("unknown profile '{}'", profile_name)));
    }

    auto selected_identities = Vec<lito::package::PackageTargetId>::make();
    if (! requested_targets.is_empty() && ! exact_targets.is_empty()) {
        return Err(lito::package::PackageError::Message(
            "target selectors and exact target identities cannot be combined"_Str));
    }
    if (! exact_targets.is_empty()) {
        selected_identities =
            Vec<lito::package::PackageTargetId>::with_capacity(exact_targets.len());
        for (const auto& exact : exact_targets) {
            const lito::package::PackageTargetId* found = nullptr;
            for (const auto& candidate : package.available_targets) {
                if (candidate == exact) {
                    found = rstd::addressof(candidate);
                    break;
                }
            }
            if (found == nullptr) {
                for (const auto& unavailable : package.unavailable_targets) {
                    if (unavailable.id == exact) {
                        return Err(lito::package::PackageError::Message(
                            unavailable.message(package.target_triple.as_str())));
                    }
                }
                return Err(lito::package::PackageError::Message(rstd::format(
                    "unknown exact target '{}'", lito::package::package_target_id_text(exact))));
            }
            for (const auto& prior : selected_identities) {
                if (prior == *found) {
                    return Err(lito::package::PackageError::Message(
                        rstd::format("exact target '{}' was selected more than once",
                                     lito::package::package_target_id_text(exact))));
                }
            }
            selected_identities.push(found->clone());
        }
    } else if (requested_targets.is_empty()) {
        selected_identities =
            Vec<lito::package::PackageTargetId>::with_capacity(package.default_targets.len());
        for (const auto& target : package.default_targets) {
            selected_identities.push(target.clone());
        }
    } else {
        for (const auto& requested : requested_targets) {
            auto separated = requested.as_str().split_once(":"_str);
            auto kind      = Option<lito::package::PackageTargetKind> {};
            auto name      = requested.as_str();
            if (separated.is_some()) {
                auto kind_text = separated->get<0>();
                name           = separated->get<1>();
                if (kind_text == "lib"_str)
                    kind = Some(lito::package::PackageTargetKind::Library);
                else if (kind_text == "bin"_str)
                    kind = Some(lito::package::PackageTargetKind::Binary);
                else if (kind_text == "cdylib"_str)
                    kind = Some(lito::package::PackageTargetKind::Cdylib);
                else if (kind_text == "test"_str)
                    kind = Some(lito::package::PackageTargetKind::Test);
                else if (kind_text == "bench"_str)
                    kind = Some(lito::package::PackageTargetKind::Benchmark);
                else if (kind_text == "example"_str)
                    kind = Some(lito::package::PackageTargetKind::Example);
                else
                    return Err(lito::package::PackageError::Message(
                        rstd::format("target selector '{}' has unknown kind '{}'",
                                     requested.as_str(),
                                     kind_text)));
                if (name.is_empty()) {
                    return Err(lito::package::PackageError::Message(rstd::format(
                        "target selector '{}' is missing a name", requested.as_str())));
                }
            }
            auto matched_packages =
                rstd::collections::BTreeMap<String, lito::package::PackageTargetKind>::make();
            auto matches = usize {};
            for (const auto& candidate : package.default_targets) {
                if (candidate.name != name || (kind.is_some() && candidate.kind != *kind)) {
                    continue;
                }
                auto prior = matched_packages.get(candidate.package.as_str());
                if (prior.is_some()) {
                    return Err(lito::package::PackageError::Message(rstd::format(
                        "target selector '{}' is ambiguous in package '{}'; use '{}:{}'",
                        requested.as_str(),
                        candidate.package.as_str(),
                        lito::package::package_target_kind_name(candidate.kind),
                        candidate.name.as_str())));
                }
                matched_packages.insert(candidate.package.clone(), candidate.kind);
                selected_identities.push(candidate.clone());
                ++matches;
            }
            if (matches == usize {}) {
                for (const auto& unavailable : package.unavailable_targets) {
                    if (unavailable.id.name != name ||
                        (kind.is_some() && unavailable.id.kind != *kind))
                        continue;
                    return Err(lito::package::PackageError::Message(
                        unavailable.message(package.target_triple.as_str())));
                }
                if (kind == Some(lito::package::PackageTargetKind::Example)) {
                    auto available = String::make();
                    for (const auto& candidate : package.default_targets) {
                        if (candidate.kind != lito::package::PackageTargetKind::Example) continue;
                        if (! available.is_empty()) available.push_str(", "_str);
                        available.push_str(candidate.name.as_str());
                    }
                    return Err(lito::package::PackageError::Message(rstd::format(
                        "unknown example '{}'; available examples: {}", name, available)));
                }
                return Err(lito::package::PackageError::Message(
                    rstd::format("unknown target selector '{}'", requested.as_str())));
            }
            if (kind == Some(lito::package::PackageTargetKind::Example) && matches > usize(1)) {
                return Err(lito::package::PackageError::Message(rstd::format(
                    "example '{}' is ambiguous across packages; select a package with -p", name)));
            }
        }
    }
    auto colors       = Vec<uint8_t>::with_capacity(package.targets.len());
    auto target_order = Vec<TargetId>::make();
    for (auto id = TargetId {}; id < package.targets.len(); ++id) colors.emplace_back(0);
    for (const auto& target_identity : selected_identities) {
        auto found = target_index(package, target_identity);
        if (found.is_none()) {
            return Err(lito::package::PackageError::Message(
                rstd::format("unknown target '{}'", target_text(target_identity).as_str())));
        }
        auto visited = visit_target(package, *found, colors, target_order);
        if (visited.is_err()) return Err(rstd::move(visited).unwrap_err());
    }
    auto product_targets = Vec<TargetId>::make();
    for (auto target : target_order) {
        for (auto candidate = TargetId {}; candidate < package.targets.len(); ++candidate) {
            const auto& attachment = package.targets[candidate].attachment;
            if (attachment.is_some() && attachment->consumer_target == package.targets[target].id)
                product_targets.emplace_back(candidate);
        }
        product_targets.emplace_back(target);
    }
    for (auto cursor = usize {}; cursor < target_order.len(); ++cursor) {
        const auto consumer = target_order[cursor];
        for (const auto& dependency : package.targets[consumer].host_tool_dependencies) {
            for (const auto& requested : dependency.targets) {
                for (auto provider = TargetId {}; provider < package.targets.len(); ++provider) {
                    const auto& candidate = package.targets[provider];
                    if (candidate.id != requested || ! candidate.host_tool) continue;
                    auto visited = visit_target(package, provider, colors, target_order);
                    if (visited.is_err()) return Err(rstd::move(visited).unwrap_err());
                }
            }
        }
        const auto add_provider = [&](ref<str>     name,
                                      ArtifactKind kind) -> lito::package::PackageResult<empty> {
            for (auto provider = TargetId {}; provider < package.targets.len(); ++provider) {
                const auto& candidate = package.targets[provider];
                if (candidate.id.package != name || candidate.artifact_kind != kind) continue;
                auto visited = visit_target(package, provider, colors, target_order);
                if (visited.is_err()) return Err(rstd::move(visited).unwrap_err());
            }
            return Ok(empty {});
        };
        for (const auto& dependency : package.targets[consumer].plugin_dependencies)
            rstd_try(add_provider(dependency.package.as_str(), ArtifactKind::CompilerPlugin));
        for (const auto& dependency : package.targets[consumer].proc_macro_dependencies)
            rstd_try(add_provider(dependency.package.as_str(), ArtifactKind::ProcMacroProvider));
    }

    auto selected_targets = Vec<TargetId>::with_capacity(selected_identities.len());
    for (const auto& identity : selected_identities) {
        selected_targets.emplace_back(*target_index(package, identity));
    }
    return Ok(SourceTargetSelection {
        .profile          = *profile,
        .selected_targets = rstd::move(selected_targets),
        .target_order     = rstd::move(target_order),
        .product_targets  = rstd::move(product_targets),
    });
}

auto resolve_build_script_packages(const PackageMetadata&       package,
                                   const SourceTargetSelection& selection)
    -> lito::package::PackageResult<Vec<String>> {
    auto result = Vec<String>::make();
    for (auto target : selection.target_order) {
        if (target >= package.targets.len()) {
            return Err(lito::package::PackageError::Message(
                "source target selection does not match package"_Str));
        }
        auto name    = package.targets[target].id.package.as_str();
        auto allowed = false;
        for (const auto& candidate : package.build_scripts) {
            if (candidate.kind == BuildScriptOwnerKind::Package && candidate.package.is_some() &&
                candidate.package->as_str() == name) {
                allowed = true;
                break;
            }
        }
        if (allowed) append_unique(result, name);
    }
    for (const auto& owner : package.build_scripts) {
        if (owner.kind != BuildScriptOwnerKind::Package || owner.package.is_none()) continue;
        const auto name = owner.package->as_str();
        if (! package.selected_packages.iter().any([&](auto selected) {
                return selected->name.as_str() == name;
            }))
            continue;
        if (package.targets.iter().any([&](auto target) {
                return target->id.package.as_str() == name;
            }))
            continue;
        append_unique(result, name);
    }
    return Ok(rstd::move(result));
}

auto validate_cpp_requirements(const ResolvedTarget&          target,
                               const CppLanguageRequirements& requirements,
                               const CompileContext&          context,
                               const ProfileSpec&             profile,
                               bool compiler_extension) -> lito::package::PackageResult<empty> {
    auto validate = [&](const Option<String>& requirement,
                        ref<str>              name,
                        const String&         profile_source,
                        bool                  enabled) -> lito::package::PackageResult<empty> {
        if (requirement.is_none() || enabled) return Ok(empty {});
        if (context.language.is_C()) {
            return Err(lito::package::PackageError::Message(
                rstd::format("target '{}' has a C++ {} requirement ({}), but uses C",
                             target_text(target.id).as_str(),
                             name,
                             requirement->as_str())));
        }
        const auto source =
            compiler_extension ? "the compiler-extension policy"_str : profile_source.as_str();
        return Err(lito::package::PackageError::Message(
            rstd::format("target '{}' requires C++ {} ({}), disabled by {}",
                         target_text(target.id).as_str(),
                         name,
                         requirement->as_str(),
                         source)));
    };

    const auto is_cpp = context.language.is_Cpp();
    rstd_try(validate(requirements.exceptions,
                      "exceptions"_str,
                      profile.cpp_language_sources.exceptions,
                      is_cpp && context.language.as_Cpp().options.language.exceptions));
    return validate(requirements.rtti,
                    "RTTI"_str,
                    profile.cpp_language_sources.rtti,
                    is_cpp && context.language.as_Cpp().options.language.rtti);
}

auto resolve_native_targets(const PackageMetadata& package, SourceTargetSelection selection)
    -> lito::package::PackageResult<ResolvedNativeTargetPlan> {
    if (selection.profile >= package.profiles.len()) {
        return Err(lito::package::PackageError::Message(
            "source target selection does not match package profile"_Str));
    }
    for (auto target : selection.target_order) {
        if (target >= package.targets.len()) {
            return Err(lito::package::PackageError::Message(
                "source target selection does not match package targets"_Str));
        }
    }
    auto profile      = selection.profile;
    auto target_order = rstd::move(selection.target_order);

    auto public_usage        = Vec<Option<PublicUsage>>::with_capacity(package.targets.len());
    auto public_targets      = Vec<Vec<TargetId>>::with_capacity(package.targets.len());
    auto contexts            = Vec<CompileContext>::with_capacity(package.targets.len());
    auto visible_targets     = Vec<Vec<TargetId>>::with_capacity(package.targets.len());
    auto link_inputs         = Vec<Vec<PlannedLinkInput>>::with_capacity(package.targets.len());
    auto link_requirements   = Vec<lito::link::Requirements>::with_capacity(package.targets.len());
    auto linker_options      = Vec<Vec<String>>::with_capacity(package.targets.len());
    auto compiler_extensions = Vec<bool>::with_capacity(package.targets.len());
    for (auto id = TargetId {}; id < package.targets.len(); ++id)
        compiler_extensions.emplace_back(false);
    auto pending_extensions = Vec<TargetId>::make();
    for (auto target : target_order) {
        auto kind = package.targets[target].artifact_kind;
        if (kind == ArtifactKind::CompilerPlugin || kind == ArtifactKind::ProcMacroProvider)
            pending_extensions.emplace_back(target);
    }
    while (! pending_extensions.is_empty()) {
        auto target = rstd::move(pending_extensions.pop()).unwrap();
        if (compiler_extensions[target]) continue;
        compiler_extensions[target] = true;
        for (const auto& dependency : package.targets[target].dependencies) {
            auto provider = target_index(package, dependency.target);
            if (provider.is_some()) pending_extensions.emplace_back(*provider);
        }
    }
    auto ordinary_targets = Vec<bool>::with_capacity(package.targets.len());
    for (auto id = TargetId {}; id < package.targets.len(); ++id)
        ordinary_targets.emplace_back(false);
    auto pending_ordinary = Vec<TargetId>::make();
    for (auto target : selection.selected_targets) {
        auto kind = package.targets[target].artifact_kind;
        if (kind != ArtifactKind::CompilerPlugin && kind != ArtifactKind::ProcMacroProvider)
            pending_ordinary.emplace_back(target);
    }
    for (auto target : target_order)
        if (package.targets[target].host_tool) pending_ordinary.emplace_back(target);
    while (! pending_ordinary.is_empty()) {
        auto target = rstd::move(pending_ordinary.pop()).unwrap();
        if (ordinary_targets[target]) continue;
        ordinary_targets[target] = true;
        for (const auto& dependency : package.targets[target].dependencies) {
            auto provider = target_index(package, dependency.target);
            if (provider.is_some()) pending_ordinary.emplace_back(*provider);
        }
    }
    for (auto id = TargetId {}; id < package.targets.len(); ++id) {
        public_usage.emplace_back(None());
        public_targets.emplace_back();
        contexts.emplace_back();
        visible_targets.emplace_back();
        link_inputs.emplace_back();
        link_requirements.emplace_back();
        linker_options.emplace_back();
    }

    for (auto target : target_order) {
        const auto& spec  = package.targets[target];
        auto        usage = PublicUsage {
            .arguments = empty_language_arguments(spec.language),
        };
        if (spec.id.kind == lito::package::PackageTargetKind::Library) {
            append_unique(usage.include_directories, spec.usage.public_include_directories);
            append_unique(usage.definitions, spec.usage.public_definitions);
            rstd_try(append_language_arguments(usage.arguments,
                                               spec.usage.interface_arguments,
                                               target_text(spec.id).as_str(),
                                               target_text(spec.id).as_str()));
            for (const auto& dependency : spec.external_dependencies) {
                for (const auto& target : dependency.targets) {
                    if (! target.consumption.is_public || ! target.consumption.usage.uses_compile())
                        continue;
                    rstd_try(append_language_arguments(usage.arguments,
                                                       target.compile_arguments,
                                                       target_text(spec.id).as_str(),
                                                       target.name.as_str()));
                    append_unique(usage.external_identities, target.identity.as_str());
                }
            }
        }

        auto exported_targets = Vec<TargetId>::make();
        append_unique(exported_targets, target);
        for (const auto& dependency : spec.dependencies) {
            if (! dependency.consumption.is_public || ! dependency.consumption.usage.uses_compile())
                continue;
            auto  dependency_id = *target_index(package, dependency.target);
            auto& nested_usage  = *public_usage[dependency_id];
            append_unique(usage.include_directories, nested_usage.include_directories);
            append_unique(usage.definitions, nested_usage.definitions);
            rstd_try(
                append_language_arguments(usage.arguments,
                                          nested_usage.arguments,
                                          target_text(spec.id).as_str(),
                                          target_text(package.targets[dependency_id].id).as_str()));
            append_unique(usage.external_identities, nested_usage.external_identities);
            append_unique(exported_targets, public_targets[dependency_id]);
        }
        public_usage[target]   = Some(rstd::move(usage));
        public_targets[target] = rstd::move(exported_targets);
    }

    for (auto target : target_order) {
        const auto& spec             = package.targets[target];
        const auto& selected_profile = package.profiles[profile];
        auto        context          = CompileContext {
            .accepts_build_plugin = ! compiler_extensions[target] || ordinary_targets[target],
        };
        const auto& exported_usage = *public_usage[target];
        if (spec.language == lito::manifest::PackageLanguage::C) {
            if (! exported_usage.arguments.is_C()) {
                return Err(lito::package::PackageError::Message(
                    rstd::format("C target '{}' received compiler arguments for the wrong language",
                                 target_text(spec.id).as_str())));
            }
            auto public_layer = lito::c::CArgumentLayer {};
            append_unique(public_layer.include_directories, exported_usage.include_directories);
            append_unique(public_layer.definitions, exported_usage.definitions);
            append_unique(public_layer, exported_usage.arguments.as_C().layer);
            auto c_options_result =
                lito::c::apply_c_option_layer(selected_profile.c.clone(), rstd::move(public_layer));
            if (c_options_result.is_err()) {
                return Err(lito::package::PackageError::Configuration(
                    erase_error(rstd::move(c_options_result).unwrap_err())));
            }
            auto c_options    = rstd::move(c_options_result).unwrap();
            auto requirements = lito::c::c_public_requirements(c_options);
            context.language =
                LanguageCompileContext::C(rstd::move(c_options), rstd::move(requirements));
        } else {
            auto public_layer = CppOptionLayer {};
            append_unique(public_layer.include_directories, exported_usage.include_directories);
            append_unique(public_layer.definitions, exported_usage.definitions);
            if (! exported_usage.arguments.is_Cpp()) {
                return Err(lito::package::PackageError::Message(rstd::format(
                    "C++ target '{}' received compiler arguments for the wrong language",
                    target_text(spec.id).as_str())));
            }
            append_unique(public_layer.arguments, exported_usage.arguments.as_Cpp().layer);
            auto public_cpp = apply_cpp_option_layer(as<Clone>(selected_profile.cpp).clone(),
                                                     rstd::move(public_layer));
            if (public_cpp.is_err()) {
                return Err(lito::package::PackageError::Configuration(
                    erase_error(rstd::move(public_cpp).unwrap_err())));
            }
            auto public_requirements = cpp_public_requirements(*public_cpp);
            context.language         = LanguageCompileContext::Cpp(selected_profile.bmi,
                                                                   rstd::move(public_cpp).unwrap(),
                                                                   rstd::move(public_requirements));
        }
        append_unique(context.external_identities, exported_usage.external_identities);

        if (spec.language == lito::manifest::PackageLanguage::Cpp &&
            spec.source_groups.iter().any([](auto group) {
                return group->standard.is_some() && group->standard->is_C();
            })) {
            auto c_layer = c_source_arguments(exported_usage.arguments);
            append_unique(c_layer.include_directories, exported_usage.include_directories);
            append_unique(c_layer.definitions, exported_usage.definitions);
            auto applied =
                lito::c::apply_c_option_layer(selected_profile.c.clone(), rstd::move(c_layer));
            if (applied.is_err()) {
                return Err(lito::package::PackageError::Configuration(
                    erase_error(rstd::move(applied).unwrap_err())));
            }
            auto options      = rstd::move(applied).unwrap();
            auto requirements = lito::c::c_public_requirements(options);
            context.c_source  = Some(CSourceCompileContext {
                .options             = rstd::move(options),
                .public_requirements = rstd::move(requirements),
            });
        }

        auto private_include_directories = Vec<PathBuf>::make();
        auto private_definitions         = Vec<String>::make();
        auto private_arguments           = empty_language_arguments(spec.language);
        append_unique(private_include_directories, spec.usage.private_include_directories);
        append_unique(private_definitions, spec.usage.private_definitions);
        rstd_try(append_language_arguments(private_arguments,
                                           spec.usage.arguments,
                                           target_text(spec.id).as_str(),
                                           target_text(spec.id).as_str()));
        for (const auto& dependency : spec.external_dependencies) {
            for (const auto& external_target : dependency.targets) {
                if (! external_target.consumption.usage.uses_compile()) continue;
                const auto exported_by_library =
                    spec.id.kind == lito::package::PackageTargetKind::Library &&
                    external_target.consumption.is_public;
                if (exported_by_library) continue;
                rstd_try(append_language_arguments(private_arguments,
                                                   external_target.compile_arguments,
                                                   target_text(spec.id).as_str(),
                                                   external_target.name.as_str()));
                append_unique(context.external_identities, external_target.identity.as_str());
            }
        }

        auto visible = Vec<TargetId>::make();
        append_unique(visible, target);
        for (const auto& dependency : spec.dependencies) {
            if (! dependency.consumption.usage.uses_compile()) continue;
            auto dependency_id = *target_index(package, dependency.target);
            append_unique(visible, public_targets[dependency_id]);
            if (dependency.consumption.is_public) continue;
            const auto& usage = *public_usage[dependency_id];
            append_unique(private_include_directories, usage.include_directories);
            append_unique(private_definitions, usage.definitions);
            rstd_try(
                append_language_arguments(private_arguments,
                                          usage.arguments,
                                          target_text(spec.id).as_str(),
                                          target_text(package.targets[dependency_id].id).as_str()));
            append_unique(context.external_identities, usage.external_identities);
        }
        if (spec.artifact_kind == ArtifactKind::ProcMacroProvider) {
            for (const auto& dependency : spec.plugin_dependencies) {
                auto provider = Option<TargetId> {};
                for (auto candidate = TargetId {}; candidate < package.targets.len(); ++candidate) {
                    if (package.targets[candidate].artifact_kind != ArtifactKind::CompilerPlugin ||
                        package.targets[candidate].id.package != dependency.package.as_str()) {
                        continue;
                    }
                    if (provider.is_some()) {
                        return Err(lito::package::PackageError::Message(
                            rstd::format("proc-macro target '{}' has an ambiguous compiler plugin "
                                         "dependency '{}'",
                                         target_text(spec.id).as_str(),
                                         dependency.package.as_str())));
                    }
                    provider = Some(candidate);
                }
                if (provider.is_none()) {
                    return Err(lito::package::PackageError::Message(rstd::format(
                        "proc-macro target '{}' has no compiler plugin target for dependency '{}'",
                        target_text(spec.id).as_str(),
                        dependency.package.as_str())));
                }
                append_unique(visible, *provider);
            }
        }
        if (context.c_source.is_some()) {
            auto c_layer = c_source_arguments(private_arguments);
            append_unique(c_layer.include_directories, private_include_directories);
            append_unique(c_layer.definitions, private_definitions);
            auto applied = lito::c::apply_c_option_layer(rstd::move(context.c_source->options),
                                                         rstd::move(c_layer));
            if (applied.is_err()) {
                return Err(lito::package::PackageError::Configuration(
                    erase_error(rstd::move(applied).unwrap_err())));
            }
            context.c_source->options = rstd::move(applied).unwrap();
            if (spec.usage.link_requirements.posix_threads) {
                context.c_source->options.common.threading = lito::compiler::ThreadingModel::Posix;
            }
        }
        if (spec.language == lito::manifest::PackageLanguage::C) {
            if (! private_arguments.is_C()) {
                return Err(lito::package::PackageError::Message(
                    rstd::format("C target '{}' received compiler arguments for the wrong language",
                                 target_text(spec.id).as_str())));
            }
            auto c_layer = lito::c::CArgumentLayer {
                .include_directories = rstd::move(private_include_directories),
                .definitions         = rstd::move(private_definitions),
                .occurrences         = rstd::move(private_arguments.as_C().layer.occurrences),
            };
            auto& c = context.language.as_C();
            auto  c_options =
                lito::c::apply_c_option_layer(rstd::move(c.options), rstd::move(c_layer));
            if (c_options.is_err()) {
                return Err(lito::package::PackageError::Configuration(
                    erase_error(rstd::move(c_options).unwrap_err())));
            }
            c.options = rstd::move(c_options).unwrap();
            if (spec.usage.link_requirements.posix_threads) {
                c.options.common.threading = lito::compiler::ThreadingModel::Posix;
            }
        } else {
            if (! private_arguments.is_Cpp()) {
                return Err(lito::package::PackageError::Message(rstd::format(
                    "C++ target '{}' received compiler arguments for the wrong language",
                    target_text(spec.id).as_str())));
            }
            auto private_layer = CppOptionLayer {
                .include_directories = rstd::move(private_include_directories),
                .definitions         = rstd::move(private_definitions),
                .arguments           = rstd::move(private_arguments.as_Cpp().layer),
            };
            auto& cpp = context.language.as_Cpp();
            auto  applied =
                apply_cpp_option_layer(rstd::move(cpp.options), rstd::move(private_layer));
            if (applied.is_err()) {
                return Err(lito::package::PackageError::Configuration(
                    erase_error(rstd::move(applied).unwrap_err())));
            }
            cpp.options = rstd::move(applied).unwrap();
            for (const auto& macro : cpp.options.preprocessor.macros) {
                auto value = macro.value.as_str();
                if (value == "LITO_COMPILER_EXTENSION"_str ||
                    value.starts_with("LITO_COMPILER_EXTENSION="_str))
                    return Err(lito::package::PackageError::Message(rstd::format(
                        "target '{}' overrides Lito-owned macro LITO_COMPILER_EXTENSION",
                        target_text(spec.id))));
            }
            if (compiler_extensions[target]) {
                if (ordinary_targets[target] &&
                    (cpp.options.language.exceptions || cpp.options.language.rtti))
                    return Err(lito::package::PackageError::Message(rstd::format(
                        "target '{}' has incompatible ordinary and compiler-extension requirements "
                        "in one build environment: compiler extensions require exceptions and RTTI "
                        "disabled",
                        target_text(spec.id))));
                cpp.options.language.exceptions = false;
                cpp.options.language.rtti       = false;
                if (! ordinary_targets[target])
                    lito::compiler::append_macro(cpp.options.preprocessor.macros,
                                                 CppMacroDirective {
                                                     .action = CppMacroAction::Define,
                                                     .value  = "LITO_COMPILER_EXTENSION=1"_Str,
                                                 });
            }
        }
        const auto& cpp_requirements = spec.usage.cpp_requirements;
        if (ordinary_targets[target] || ! compiler_extensions[target]) {
            rstd_try(validate_cpp_requirements(
                spec, cpp_requirements.ordinary, context, selected_profile, false));
        }
        if (compiler_extensions[target]) {
            rstd_try(validate_cpp_requirements(
                spec, cpp_requirements.compiler_extension, context, selected_profile, true));
        }
        contexts[target]        = rstd::move(context);
        visible_targets[target] = rstd::move(visible);
        append_all(linker_options[target], selected_profile.linker_options);
        append_all(linker_options[target], spec.usage.linker_options);
    }

    auto import_requirements = resolve_import_requirements(package, target_order, contexts);
    if (import_requirements.is_err()) {
        return Err(rstd::move(import_requirements).unwrap_err());
    }
    for (auto target : target_order) {
        if (contexts[target].c_source.is_some() &&
            lito::compiler::uses_posix_threads(contexts[target].language.as_Cpp().options.common)) {
            contexts[target].c_source->options.common.threading =
                lito::compiler::ThreadingModel::Posix;
        }
        auto& context = contexts[target];
        auto& common  = context.language.is_C() ? context.language.as_C().options.common
                                                : context.language.as_Cpp().options.common;
        for (auto provider : visible_targets[target]) {
            const auto& mapping = package.targets[provider].compile_metadata.macro_path;
            if (mapping.is_none()) continue;
            common.append_prefix_map(mapping->clone());
            if (context.c_source.is_some())
                context.c_source->options.common.append_prefix_map(mapping->clone());
        }
        refresh_compile_context_identity(context);
    }

    auto expanded_target_order = Vec<TargetId>::with_capacity(package.targets.len());
    for (auto consumer : target_order) {
        for (auto target = TargetId {}; target < package.targets.len(); ++target) {
            const auto& attachment = package.targets[target].attachment;
            if (attachment.is_none() ||
                attachment->consumer_target != package.targets[consumer].id) {
                continue;
            }
            auto library = target_index(package, attachment->library_target);
            if (library.is_none()) {
                return Err(lito::package::PackageError::Message(
                    "target attachment references an unknown target"_Str));
            }
            if (! append_unique(visible_targets[target], target)) {
                return Err(lito::package::PackageError::Message(
                    "target attachment target is repeated in the build graph"_Str));
            }
            append_unique(visible_targets[target], visible_targets[*library]);
            append_unique(visible_targets[target], visible_targets[consumer]);
            auto attached = attachment_context(contexts[*library], contexts[consumer], *attachment);
            if (attached.is_err()) return Err(rstd::move(attached).unwrap_err());
            contexts[target] = rstd::move(attached).unwrap();
            expanded_target_order.emplace_back(target);
        }
        expanded_target_order.emplace_back(consumer);
    }
    target_order = rstd::move(expanded_target_order);

    for (auto target : target_order) {
        auto colors = Vec<uint8_t>::with_capacity(package.targets.len());
        for (auto id = TargetId {}; id < package.targets.len(); ++id) {
            colors.emplace_back(uint8_t {});
        }
        auto dependency_order = Vec<TargetId>::make();
        auto ordered          = visit_link_target(
            package, target, package.targets[target].link_stdlib, false, colors, dependency_order);
        if (ordered.is_err()) return Err(rstd::move(ordered).unwrap_err());
        auto& inputs               = link_inputs[target];
        auto& requirements         = link_requirements[target];
        auto  rust_runtime         = Option<lito::link::RustStaticRuntimeUsage> {};
        requirements.posix_threads = lito::compiler::uses_posix_threads(
            contexts[target].language.is_C() ? contexts[target].language.as_C().options.common
                                             : contexts[target].language.as_Cpp().options.common);
        append_unique(requirements,
                      contexts[target].language.is_C()
                          ? package.profiles[profile].c_link_requirements
                          : package.profiles[profile].cpp_link_requirements);
        if (contexts[target].c_source.is_some()) {
            append_unique(requirements, package.profiles[profile].c_link_requirements);
            requirements.posix_threads =
                requirements.posix_threads ||
                lito::compiler::uses_posix_threads(contexts[target].c_source->options.common);
        }
        append_target_link_requirements(
            requirements, package.targets[target].usage, contexts[target]);
        for (auto index = dependency_order.len(); index > usize {}; --index) {
            const auto candidate = dependency_order[index - usize(1)];
            if (candidate == target) continue;
            auto abi_difference = Option<CppAbiCompatibilityDifference> {};
            if (contexts[candidate].language.is_Cpp() && contexts[target].language.is_Cpp()) {
                abi_difference =
                    check_cpp_abi_compatibility(contexts[candidate].language.as_Cpp().options,
                                                contexts[target].language.as_Cpp().options);
            }
            if (abi_difference.is_some()) {
                return Err(lito::package::PackageError::Message(rstd::format(
                    "artifact ABI conflict in {}: target '{}' has '{}', dependency '{}' has '{}'",
                    cpp_abi_compatibility_field_name(abi_difference->field),
                    target_text(package.targets[target].id).as_str(),
                    abi_difference->consumer.as_str(),
                    target_text(package.targets[candidate].id).as_str(),
                    abi_difference->provider.as_str())));
            }
            const auto shared_boundary =
                package.targets[candidate].artifact_kind == ArtifactKind::SharedLibrary;
            if (! shared_boundary) {
                append_target_link_requirements(
                    requirements, package.targets[candidate].usage, contexts[candidate]);
                if (contexts[candidate].c_source.is_some()) {
                    append_unique(requirements, package.profiles[profile].c_link_requirements);
                    requirements.posix_threads = requirements.posix_threads ||
                                                 lito::compiler::uses_posix_threads(
                                                     contexts[candidate].c_source->options.common);
                }
            }
            inputs.push(PlannedLinkInput::Target(candidate));
            for (const auto& external : package.targets[candidate].external_dependencies) {
                if (shared_boundary && ! external_has_public_link_usage(external)) continue;
                append_unique(requirements, external);
                rstd_try(
                    append_external_link_input(inputs,
                                               rust_runtime,
                                               external,
                                               target_text(package.targets[target].id).as_str()));
            }
        }
        for (const auto& external : package.targets[target].external_dependencies) {
            append_unique(requirements, external);
            rstd_try(append_external_link_input(
                inputs, rust_runtime, external, target_text(package.targets[target].id).as_str()));
        }
    }

    auto target_identities = package.targets.iter()
                                 .map([](auto target) {
                                     return target->id.clone();
                                 })
                                 .collect<Vec<lito::package::PackageTargetId>>();
    return Ok(ResolvedNativeTargetPlan {
        .profile           = profile,
        .target_identities = rstd::move(target_identities),
        .target_order      = rstd::move(target_order),
        .contexts          = rstd::move(contexts),
        .public_targets    = rstd::move(public_targets),
        .visible_targets   = rstd::move(visible_targets),
        .link_inputs       = rstd::move(link_inputs),
        .link_requirements = rstd::move(link_requirements),
        .linker_options    = rstd::move(linker_options),
    });
}

auto resolve_native_targets(const PackageMetadata& package,
                            ref<str>               requested_profile,
                            const Vec<String>&     requested_targets)
    -> lito::package::PackageResult<ResolvedNativeTargetPlan> {
    auto selection = resolve_source_selection(package, requested_profile, requested_targets);
    if (selection.is_err()) return Err(rstd::move(selection).unwrap_err());
    return resolve_native_targets(package, rstd::move(selection).unwrap());
}

auto snapshot_package_plan(const PackageSpec& package, const ResolvedNativeTargetPlan& discovery)
    -> lito::package::PackageResult<PackagePlan> {
    if (discovery.profile >= package.profiles.len() ||
        discovery.target_identities.len() != package.targets.len()) {
        return Err(lito::package::PackageError::Message(
            "source discovery plan does not match the finalized package"_Str));
    }
    for (auto target = TargetId {}; target < package.targets.len(); ++target) {
        if (! (discovery.target_identities[target] == package.targets[target].id)) {
            return Err(lito::package::PackageError::Message(
                "source discovery target order changed during finalization"_Str));
        }
    }
    auto       contexts      = discovery.contexts.iter()
                                   .map([](auto context) {
                            return context->clone();
                                   })
                                   .collect<Vec<CompileContext>>();
    const auto clone_targets = [](const Vec<Vec<TargetId>>& source) {
        auto result = source.iter()
                          .map([](auto targets) {
                              return targets->clone();
                          })
                          .collect<Vec<Vec<TargetId>>>();
        return result;
    };
    auto link_inputs = Vec<Vec<PlannedLinkInput>>::with_capacity(discovery.link_inputs.len());
    for (const auto& inputs : discovery.link_inputs) {
        auto cloned = Vec<PlannedLinkInput>::with_capacity(inputs.len());
        for (const auto& input : inputs) {
            if (input.is_Target())
                cloned.push(PlannedLinkInput::Target(input.as_Target().target));
            else
                cloned.push(PlannedLinkInput::External(input.as_External().arguments.clone()));
        }
        link_inputs.push(rstd::move(cloned));
    }
    auto link_requirements = discovery.link_requirements.iter()
                                 .map([](auto requirements) {
                                     return requirements->clone();
                                 })
                                 .collect<Vec<lito::link::Requirements>>();
    auto linker_options    = discovery.linker_options.iter()
                                 .map([](auto options) {
                                  return as<Clone>((*options)).clone();
                                 })
                                 .collect<Vec<Vec<String>>>();
    return Ok(PackagePlan {
        .package           = rstd::addressof(package),
        .profile           = rstd::addressof(package.profiles[discovery.profile]),
        .target_order      = discovery.target_order.clone(),
        .contexts          = rstd::move(contexts),
        .public_targets    = clone_targets(discovery.public_targets),
        .visible_targets   = clone_targets(discovery.visible_targets),
        .link_inputs       = rstd::move(link_inputs),
        .link_requirements = rstd::move(link_requirements),
        .linker_options    = rstd::move(linker_options),
    });
}

auto finalize_package_plan(const PackageSpec& package, ResolvedNativeTargetPlan discovery)
    -> lito::package::PackageResult<PackagePlan> {
    return snapshot_package_plan(package, discovery);
}

} // namespace lito::cpp
