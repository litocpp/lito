module lito.driver;

import rstd;
import lito.tools;
import rstd.json;
import lito.core;
import :command.error;
import :build.event;
import lito.cpp;
import :project;
import :build.discovery;
import lito.toolchain;
import lito.frontend;
import lito.system;
import :build.layout;
import :build.safety;
import :build.plugin;

using namespace rstd::prelude;
using namespace lito::system;
using namespace rstd::literals;
using Json      = rstd::json::Value;
using JsonMap   = rstd::json::Map;
using JsonArray = rstd::json::Array;

namespace lito
{

auto scan_path(ref<rstd::path::Path> path) -> CommandResult<String> {
    auto text = path.to_str();
    if (text.is_none()) {
        return Err(CommandError::Message(rstd::format("scan path '{}' is not valid UTF-8", path)));
    }
    return Ok(String::make(*text));
}

auto json_path(ref<rstd::path::Path> path) -> CommandResult<Json> {
    auto text = scan_path(path);
    if (text.is_err()) return Err(rstd::move(text).unwrap_err());
    return Ok(Json::String(rstd::move(text).unwrap()));
}

auto json_usize(usize value) -> Json {
    return Json::Number(
        rstd::json::Number::from_u64(u64(static_cast<uint64_t>(value.to_primitive()))));
}

} // namespace lito

namespace lito
{

auto scan_output_format_name(ScanOutputFormat format) -> ref<str> {
    switch (format) {
    case ScanOutputFormat::Lito: return "lito"_str;
    case ScanOutputFormat::P1689: return "p1689"_str;
    }
    return "lito"_str;
}

auto parse_scan_output_format(ref<str> name) -> CommandResult<ScanOutputFormat> {
    if (name == "lito"_str) return Ok(ScanOutputFormat::Lito);
    if (name == "p1689"_str) return Ok(ScanOutputFormat::P1689);
    return Err(CommandError::Message(
        rstd::format("unknown scan output format '{}'; expected lito or p1689", name)));
}

auto scan(const ScanRequest& request) -> CommandResult<ScanReport> {
    if (request.selection.root.is_empty()) {
        return Err(CommandError::Message("scan directory is required"_Str));
    }
    if (request.source.is_empty()) {
        return Err(CommandError::Message("scan source is required"_Str));
    }

    auto requested_source = request.source.as_path().is_absolute()
                                ? request.source.clone()
                                : request.selection.root.join(request.source.as_path());
    auto canonical_source = rstd::fs::canonicalize(requested_source.as_path());
    if (canonical_source.is_err()) {
        return Err(
            CommandError::System(SystemError::Io("resolve scan source"_Str,
                                                 requested_source.clone(),
                                                 rstd::move(canonical_source).unwrap_err())));
    }
    auto source = rstd::move(canonical_source).unwrap();

    auto environment = ResolvedProcessEnvironment::resolve(request.environment);
    if (environment.is_err()) {
        return Err(rstd::into<CommandError>(rstd::move(environment).unwrap_err()));
    }
    auto tool_resolver =
        lito::tools::ToolResolver(*environment, request.tools.clone(), request.tool_reporter);
    auto profile =
        request.profile.is_some() ? request.profile->clone() : lito::manifest::BuildProfileName {};
    auto requested_output = PathBuf::make();
    auto jobs             = usize(1);
    auto available        = rstd::thread::available_parallelism();
    if (available.is_ok()) jobs = available->get();
    auto prepared = prepare_build_project(
        request.selection,
        request.configuration,
        profile,
        requested_output.as_path(),
        request.sources,
        request.lock,
        request.cargo,
        request.pkg_config,
        request.cmake,
        request.cmake_build_overrides,
        tool_resolver,
        *environment,
        request.locked,
        lito::package::PackageSelectionPurpose::All,
        jobs,
        request.observer,
        None(),
        request.setup_reporter,
        request.registries.is_some() ? rstd::addressof(*request.registries) : nullptr);
    if (prepared.is_err()) {
        return Err(rstd::into<CommandError>(rstd::move(prepared).unwrap_err()));
    }
    auto  project   = rstd::move(prepared).unwrap();
    auto& toolchain = project.toolchain;
    auto& metadata  = project.metadata;
    auto  resolved =
        cpp::resolve_native_targets(metadata, metadata.default_profile.as_str(), request.targets);
    if (resolved.is_err()) {
        return Err(rstd::into<CommandError>(rstd::move(resolved).unwrap_err()));
    }
    auto discovery = rstd::move(resolved).unwrap();
    auto selected  = resolve_source_target(metadata, discovery, source.as_path());
    if (selected.is_err()) {
        return Err(rstd::into<CommandError>(rstd::move(selected).unwrap_err()));
    }
    auto source_target = *selected;
    if (metadata.targets[source_target].llvm_dev) {
        auto sdk = prepare_llvm_sdk(metadata, discovery, toolchain, tool_resolver.environment());
        if (sdk.is_err()) return Err(CommandError::Build(rstd::move(sdk).unwrap_err()));
    }
    const auto& context       = discovery.contexts[source_target];
    auto        plugin_scopes = Vec<String>::make();

    if (metadata.profiles[discovery.profile].safety && context.language.is_Cpp() &&
        context.allows_build_plugin()) {
        auto safety = resolve_safety_plugin(request.registries, toolchain, tool_resolver);
        if (safety.is_err()) return Err(CommandError::Build(rstd::move(safety).unwrap_err()));
        toolchain.set_preprocessor_plugin(*safety);
        plugin_scopes.push(safety->name.clone());
    }

    const auto& target          = metadata.targets[source_target];
    auto        relative_source = source.as_path().strip_prefix(target.source_root.as_path());
    if (relative_source.is_none() || relative_source->is_empty()) {
        return Err(CommandError::Message(
            rstd::format("source '{}' has no build-relative path in target '{}'",
                         source.as_path(),
                         lito::package::package_target_id_text(target.id).as_str())));
    }
    auto primary_output = project.layout.object(target.id, *relative_source);
    if (primary_output.is_err()) {
        return Err(rstd::into<CommandError>(rstd::move(primary_output).unwrap_err()));
    }

    auto frontend_service = frontend::FrontendService::make();
    auto facts = toolchain.preprocess(source.as_path(),
                                      discovery.contexts[source_target],
                                      target.compile_metadata,
                                      metadata.targets[source_target].source_root.as_path(),
                                      frontend_service);
    if (facts.is_err()) {
        return Err(rstd::into<CommandError>(rstd::move(facts).unwrap_err()));
    }
    if (! target.proc_macro_dependencies.is_empty() && context.language.is_Cpp())
        plugin_scopes.push("pmacro"_Str);
    const auto& diagnostics = context.language.is_C()
                                  ? context.language.as_C().options.diagnostics
                                  : context.language.as_Cpp().options.diagnostics;
    for (const auto& warning :
         toolchain::clang_attribute_warnings(facts->result.attribute_uses.as_slice(),
                                             plugin_scopes.as_slice(),
                                             diagnostics,
                                             target.plugin_dependencies.as_slice())) {
        rstd::io::eprintln("lito: {}", warning.as_str());
    }
    auto projected = cpp::project_frontend_analysis(
        frontend::FrontendAnalysis {
            .result           = rstd::move(facts).unwrap().result,
            .context_identity = discovery.contexts[source_target].scan_id.clone(),
        },
        metadata.targets[source_target].language);
    if (projected.is_err()) {
        return Err(CommandError::Message(rstd::move(projected).unwrap_err()));
    }

    return Ok(ScanReport {
        .target         = lito::package::package_target_id_text(target.id),
        .profile        = metadata.profiles[discovery.profile].name.clone(),
        .primary_output = rstd::move(primary_output).unwrap(),
        .result         = cpp::bind_scan(rstd::move(projected).unwrap(), cpp::UnitId {}).scan,
    });
}

auto lito_scan_report_json(const ScanReport& report) -> CommandResult<String> {
    const auto& common    = cpp::scan_common(report.result);
    const auto* cpp_facts = report.result.language.is_Cpp()
                                ? rstd::addressof(report.result.language.as_Cpp().facts)
                                : nullptr;
    auto        source    = scan_path(common.source.as_path());
    if (source.is_err()) return Err(rstd::move(source).unwrap_err());

    auto provides = JsonArray::make();
    if (cpp_facts != nullptr && cpp_facts->provided.is_some()) {
        auto provided = JsonMap::make();
        provided.insert("logical-name"_Str,
                        rstd::into<Json>(cpp_facts->provided->logical_name.as_str()));
        provided.insert("is-interface"_Str, Json::Bool(cpp_facts->provided->is_interface));
        provided.insert("source-path"_Str, rstd::into<Json>(source->as_str()));
        provides.push(Json::Object(rstd::move(provided)));
    }

    auto required_modules = JsonArray::make();
    if (cpp_facts != nullptr) {
        for (const auto& imported : cpp_facts->required_modules) {
            if (! imported.imported) continue;
            if (imported.import_locations.is_empty()) {
                return Err(CommandError::Message("typed import has no source location"_Str));
            }
            for (const auto& location : imported.import_locations) {
                auto required = JsonMap::make();
                required.insert("logical-name"_Str,
                                rstd::into<Json>(imported.logical_name.as_str()));
                required.insert("exported"_Str, Json::Bool(imported.exported));
                auto path = json_path(location.path.as_path());
                if (path.is_err()) return Err(rstd::move(path).unwrap_err());
                required.insert("source-path"_Str, rstd::move(path).unwrap());
                required.insert("line"_Str, json_usize(location.line));
                required_modules.push(Json::Object(rstd::move(required)));
            }
        }
    }

    auto headers = JsonArray::make();
    for (const auto& header : common.header_inputs) {
        auto path = json_path(header.as_path());
        if (path.is_err()) return Err(rstd::move(path).unwrap_err());
        headers.push(rstd::move(path).unwrap());
    }

    auto embedded = JsonArray::make();
    for (const auto& input : common.embedded_inputs) {
        auto path = json_path(input.path.as_path());
        if (path.is_err()) return Err(rstd::move(path).unwrap_err());
        auto value = JsonMap::make();
        value.insert("digest"_Str, rstd::into<Json>(input.digest.as_str()));
        value.insert("length"_Str, json_usize(input.length));
        value.insert("offset"_Str, json_usize(input.offset));
        value.insert("path"_Str, rstd::move(path).unwrap());
        value.insert("size"_Str, Json::Number(rstd::json::Number::from_u64(input.size)));
        embedded.push(Json::Object(rstd::move(value)));
    }

    auto implementation = Json::Null();
    if (cpp_facts != nullptr && cpp_facts->implementation_module.is_some()) {
        implementation = rstd::into<Json>(cpp_facts->implementation_module->as_str());
    }

    auto external_macros = JsonArray::with_capacity(common.external_macros.len());
    for (const auto& macro : common.external_macros) {
        auto value      = JsonMap::make();
        auto definition = Json::Null();
        if (macro.compiler_definition.is_some()) {
            definition = rstd::into<Json>(macro.compiler_definition->as_str());
        }
        value.insert("compiler-definition"_Str, rstd::move(definition));
        value.insert("dependency-key"_Str, rstd::into<Json>(macro.dependency_key.as_str()));
        value.insert("name"_Str, rstd::into<Json>(macro.name.as_str()));
        value.insert("state"_Str,
                     rstd::into<Json>(macro.state == frontend::ExternalMacroState::Defined
                                          ? "defined"_str
                                          : "undefined"_str));
        value.insert("value-identity"_Str, rstd::into<Json>(macro.value_identity.as_str()));
        external_macros.push(Json::Object(rstd::move(value)));
    }

    auto document = JsonMap::make();
    document.insert("format"_Str, rstd::into<Json>("lito-scan"_str));
    document.insert("version"_Str, Json::Number(rstd::json::Number::from_u64(u64(4))));
    document.insert("target"_Str, rstd::into<Json>(report.target.as_str()));
    document.insert("profile"_Str, rstd::into<Json>(report.profile.as_str()));
    document.insert("source"_Str, Json::String(rstd::move(source).unwrap()));
    document.insert("provides"_Str, Json::Array(rstd::move(provides)));
    document.insert("implementation-module"_Str, rstd::move(implementation));
    document.insert("requires"_Str, Json::Array(rstd::move(required_modules)));
    document.insert("headers"_Str, Json::Array(rstd::move(headers)));
    document.insert("embedded-resources"_Str, Json::Array(rstd::move(embedded)));
    document.insert("external-macros"_Str, Json::Array(rstd::move(external_macros)));
    document.insert("preprocessor-environment"_Str,
                    rstd::into<Json>(common.preprocessor_environment.as_str()));
    document.insert("input-bytes"_Str, json_usize(common.input_bytes));
    return Ok(
        rstd::json::to_string(Json::Object(rstd::move(document)),
                              rstd::json::FormatOptions { .pretty = true, .indent = usize(2) }));
}

auto p1689_scan_report_json(const ScanReport& report) -> CommandResult<String> {
    auto primary_output = json_path(report.primary_output.as_path());
    if (primary_output.is_err()) return Err(rstd::move(primary_output).unwrap_err());
    const auto& common    = cpp::scan_common(report.result);
    const auto* cpp_facts = report.result.language.is_Cpp()
                                ? rstd::addressof(report.result.language.as_Cpp().facts)
                                : nullptr;
    auto        source    = json_path(common.source.as_path());
    if (source.is_err()) return Err(rstd::move(source).unwrap_err());

    auto rule = JsonMap::make();
    rule.insert("primary-output"_Str, rstd::move(primary_output).unwrap());

    if (cpp_facts != nullptr && cpp_facts->provided.is_some()) {
        auto provided = JsonMap::make();
        provided.insert("logical-name"_Str,
                        rstd::into<Json>(cpp_facts->provided->logical_name.as_str()));
        provided.insert("source-path"_Str, rstd::move(source).unwrap());
        provided.insert("is-interface"_Str, Json::Bool(cpp_facts->provided->is_interface));
        auto provides = JsonArray::make();
        provides.push(Json::Object(rstd::move(provided)));
        rule.insert("provides"_Str, Json::Array(rstd::move(provides)));
    }

    auto required_names = Vec<String>::make();
    if (cpp_facts != nullptr) {
        for (const auto& imported : cpp_facts->required_modules) {
            auto exists = false;
            for (const auto& required : required_names) {
                if (required.as_str() == imported.logical_name.as_str()) {
                    exists = true;
                    break;
                }
            }
            if (! exists) required_names.push(imported.logical_name.clone());
        }
    }
    if (! required_names.is_empty()) {
        auto required_modules = JsonArray::with_capacity(required_names.len());
        for (const auto& name : required_names) {
            auto required = JsonMap::make();
            required.insert("logical-name"_Str, rstd::into<Json>(name.as_str()));
            required_modules.push(Json::Object(rstd::move(required)));
        }
        rule.insert("requires"_Str, Json::Array(rstd::move(required_modules)));
    }

    auto rules = JsonArray::with_capacity(usize(1));
    rules.push(Json::Object(rstd::move(rule)));
    auto document = JsonMap::make();
    document.insert("version"_Str, Json::Number(rstd::json::Number::from_u64(u64(1))));
    document.insert("revision"_Str, Json::Number(rstd::json::Number::from_u64(u64 {})));
    document.insert("rules"_Str, Json::Array(rstd::move(rules)));
    return Ok(
        rstd::json::to_string(Json::Object(rstd::move(document)),
                              rstd::json::FormatOptions { .pretty = true, .indent = usize(2) }));
}

auto scan_report_json(const ScanReport& report, ScanOutputFormat format) -> CommandResult<String> {
    switch (format) {
    case ScanOutputFormat::Lito: return lito_scan_report_json(report);
    case ScanOutputFormat::P1689: return p1689_scan_report_json(report);
    }
    return Err(CommandError::Message("unsupported scan output format"_Str));
}

} // namespace lito
