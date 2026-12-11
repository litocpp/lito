module;
#include <rstd/macro.hpp>

module lito.driver;

import :build.product;

import rstd;
import rstd.json;
import lito.core;
import lito.cpp;
import lito.toolchain;
import :build.product.error;
import :build.request;
import :build.artifact;
import :build.layout;
import :dependency.preparation;
import :dependency.cmake;

using namespace rstd::prelude;
using namespace rstd::literals;
using Json      = rstd::json::Value;
using JsonMap   = rstd::json::Map;
using JsonArray = rstd::json::Array;

namespace lito
{

inline constexpr auto BUILD_PRODUCT_SCHEMA = u64(9);

auto product_string(ref<str> value) -> Json {
    return Json::String(String::make(value));
}

auto product_path(ref<rstd::path::Path> path) -> BuildProductResult<Json> {
    auto text = path.to_str();
    if (text.is_none()) {
        return Err(BuildProductError::Message(
            rstd::format("build product path '{}' is not valid UTF-8", path)));
    }
    return Ok(product_string(*text));
}

auto product_known_fields(const Json& value, ref<str> context, initializer_list<ref<str>> names)
    -> BuildProductResult<empty> {
    return Ok(rstd_try(
        lito::parse::json::reject_unknown(value, lito::parse::NodePath::root(context), names)));
}

auto product_member(const Json& value, ref<str> key, ref<str> context)
    -> BuildProductResult<ref<Json>> {
    return Ok(rstd_try(
        lito::parse::json::required_member(value, key, lito::parse::NodePath::root(context))));
}

auto product_required_string(const Json& value, ref<str> key, ref<str> context)
    -> BuildProductResult<String> {
    return Ok(rstd_try(lito::parse::json::required_non_empty_string(
        value, key, lito::parse::NodePath::root(context))));
}

auto product_required_text(const Json& value, ref<str> key, ref<str> context)
    -> BuildProductResult<String> {
    auto member = rstd_try(product_member(value, key, context));
    auto text   = rstd_try(
        lito::parse::json::string(*member, lito::parse::NodePath::root(context).field(key)));
    return Ok(String::make(text));
}

auto product_required_path(const Json& value, ref<str> key, ref<str> context)
    -> BuildProductResult<PathBuf> {
    return Ok(PathBuf::from(rstd_try(product_required_string(value, key, context))));
}

auto product_build_path(const CompletedBuildProduct& product,
                        ref<rstd::path::Path>        path,
                        ref<str>                     context) -> BuildProductResult<Json> {
    auto relative = path.strip_prefix(product.base_directory.as_path());
    if (relative.is_none()) {
        return Err(BuildProductError::Message(rstd::format("{} '{}' escapes build directory '{}'",
                                                           context,
                                                           path,
                                                           product.base_directory.as_path())));
    }
    if (relative->is_empty()) return Ok(product_string("."_str));
    if (! relative->is_safe_relative()) {
        return Err(BuildProductError::Message(
            rstd::format("{} '{}' is not a safe build-relative path", context, *relative)));
    }
    return product_path(*relative);
}

auto resolve_product_build_path(ref<rstd::path::Path> base,
                                const Json&           value,
                                ref<str>              key,
                                ref<str>              context) -> BuildProductResult<PathBuf> {
    auto text = rstd_try(product_required_string(value, key, context));
    if (text == "."_str) return Ok(PathBuf::from(base));
    auto relative = PathBuf::from(text);
    if (! relative.as_path().is_safe_relative()) {
        return Err(BuildProductError::Message(rstd::format(
            "{}.{} '{}' is not a safe build-relative path", context, key, relative.as_path())));
    }
    return Ok(PathBuf::from(base).join(relative.as_path()));
}

auto product_required_array(const Json& value, ref<str> key, ref<str> context)
    -> BuildProductResult<ref<JsonArray>> {
    return Ok(rstd_try(
        lito::parse::json::required_array(value, key, lito::parse::NodePath::root(context))));
}

auto package_target_kind_text(lito::package::PackageTargetKind kind) -> ref<str> {
    return lito::package::package_target_kind_name(kind);
}

auto parse_package_target_kind(ref<str> value)
    -> BuildProductResult<lito::package::PackageTargetKind> {
    if (value == "lib"_str) return Ok(lito::package::PackageTargetKind::Library);
    if (value == "cdylib"_str) return Ok(lito::package::PackageTargetKind::Cdylib);
    if (value == "plugin"_str) return Ok(lito::package::PackageTargetKind::Plugin);
    if (value == "proc-macro"_str) return Ok(lito::package::PackageTargetKind::ProcMacro);
    if (value == "bin"_str) return Ok(lito::package::PackageTargetKind::Binary);
    if (value == "test"_str) return Ok(lito::package::PackageTargetKind::Test);
    if (value == "bench"_str) return Ok(lito::package::PackageTargetKind::Benchmark);
    if (value == "example"_str) return Ok(lito::package::PackageTargetKind::Example);
    if (value == "attachment"_str) {
        return Ok(lito::package::PackageTargetKind::Attachment);
    }
    if (value == "compile-test"_str) return Ok(lito::package::PackageTargetKind::CompileTest);
    return Err(
        BuildProductError::Message(rstd::format("unknown build product target kind '{}'", value)));
}

auto artifact_kind_text(cpp::ArtifactKind kind) -> ref<str> {
    switch (kind) {
    case cpp::ArtifactKind::StaticLibrary: return "static-library"_str;
    case cpp::ArtifactKind::CompilerPlugin: return "compiler-plugin-support"_str;
    case cpp::ArtifactKind::ProcMacroProvider: return "proc-macro-provider"_str;
    case cpp::ArtifactKind::SharedLibrary: return "shared-library"_str;
    case cpp::ArtifactKind::AttachmentArchive: return "attachment-archive"_str;
    case cpp::ArtifactKind::Executable: return "executable"_str;
    case cpp::ArtifactKind::TestExecutable: return "test-executable"_str;
    case cpp::ArtifactKind::BenchmarkExecutable: return "benchmark-executable"_str;
    case cpp::ArtifactKind::ExampleExecutable: return "example-executable"_str;
    case cpp::ArtifactKind::CompileTest: return "compile-test"_str;
    }
    return "unknown"_str;
}

auto parse_artifact_kind(ref<str> value) -> BuildProductResult<cpp::ArtifactKind> {
    if (value == "static-library"_str) return Ok(cpp::ArtifactKind::StaticLibrary);
    if (value == "compiler-plugin-support"_str) return Ok(cpp::ArtifactKind::CompilerPlugin);
    if (value == "proc-macro-provider"_str) return Ok(cpp::ArtifactKind::ProcMacroProvider);
    if (value == "shared-library"_str) return Ok(cpp::ArtifactKind::SharedLibrary);
    if (value == "attachment-archive"_str) {
        return Ok(cpp::ArtifactKind::AttachmentArchive);
    }
    if (value == "executable"_str) return Ok(cpp::ArtifactKind::Executable);
    if (value == "test-executable"_str) return Ok(cpp::ArtifactKind::TestExecutable);
    if (value == "benchmark-executable"_str) return Ok(cpp::ArtifactKind::BenchmarkExecutable);
    if (value == "example-executable"_str) return Ok(cpp::ArtifactKind::ExampleExecutable);
    if (value == "compile-test"_str) return Ok(cpp::ArtifactKind::CompileTest);
    return Err(BuildProductError::Message(
        rstd::format("unknown build product artifact kind '{}'", value)));
}

auto parse_artifact_format(ref<str> value) -> BuildProductResult<lito::artifact::Format> {
    if (value == "archive"_str) return Ok(lito::artifact::Format::Archive);
    if (value == "elf"_str) return Ok(lito::artifact::Format::Elf);
    if (value == "pe-coff"_str) return Ok(lito::artifact::Format::PeCoff);
    if (value == "mach-o"_str) return Ok(lito::artifact::Format::MachO);
    if (value == "webassembly"_str) return Ok(lito::artifact::Format::WebAssembly);
    return Err(BuildProductError::Message(
        rstd::format("unknown build product artifact format '{}'", value)));
}

auto parse_artifact_file_role(ref<str> value) -> BuildProductResult<ArtifactFileRole> {
    auto parsed = artifact_file_role_from_name(value);
    if (parsed.is_some()) return Ok(*parsed);
    return Err(BuildProductError::Message(
        rstd::format("unknown build product artifact file role '{}'", value)));
}

auto target_json(const lito::package::PackageTargetId& target) -> Json {
    auto result = JsonMap::make();
    result.insert("package"_Str, product_string(target.package.as_str()));
    result.insert("kind"_Str, product_string(package_target_kind_text(target.kind)));
    result.insert("name"_Str, product_string(target.name.as_str()));
    return Json::Object(rstd::move(result));
}

auto parse_target(const Json& value, ref<str> context)
    -> BuildProductResult<lito::package::PackageTargetId> {
    rstd_try(product_known_fields(value, context, { "package"_str, "kind"_str, "name"_str }));
    auto package = rstd_try(product_required_string(value, "package"_str, context));
    auto kind    = rstd_try(product_required_string(value, "kind"_str, context));
    auto name    = rstd_try(product_required_string(value, "name"_str, context));
    return Ok(lito::package::PackageTargetId {
        .package = rstd::move(package),
        .kind    = rstd_try(parse_package_target_kind(kind.as_str())),
        .name    = rstd::move(name),
    });
}

auto runpath_json(const lito::artifact::ElfRunpath& runpath) -> BuildProductResult<Json> {
    auto values = JsonArray::with_capacity(runpath.paths.len());
    for (const auto& path : runpath.paths) values.push(rstd_try(product_path(path.path.as_path())));
    return Ok(Json::Array(rstd::move(values)));
}

auto parse_runpath(const Json& value, ref<str> context)
    -> BuildProductResult<lito::artifact::ElfRunpath> {
    auto array = value.as_array();
    if (array.is_none() || (**array).is_empty()) {
        return Err(
            BuildProductError::Message(rstd::format("{} must be a non-empty array", context)));
    }
    auto paths = Vec<lito::artifact::OriginRelativeRuntimePath>::with_capacity((**array).len());
    for (const auto& item : **array) {
        auto text = item.as_str();
        if (text.is_none()) {
            return Err(
                BuildProductError::Message(rstd::format("{} must contain strings", context)));
        }
        auto path = lito::artifact::make_origin_relative_runtime_path(PathBuf::from(*text));
        if (path.is_err()) {
            return Err(BuildProductError::Message(rstd::format("{} contains invalid path '{}': {}",
                                                               context,
                                                               *text,
                                                               rstd::move(path).unwrap_err())));
        }
        paths.push(rstd::move(path).unwrap());
    }
    auto runpath = lito::artifact::make_elf_runpath(rstd::move(paths));
    if (runpath.is_err()) {
        return Err(BuildProductError::Message(
            rstd::format("{} is invalid: {}", context, rstd::move(runpath).unwrap_err())));
    }
    return Ok(rstd::move(runpath).unwrap());
}

auto parse_product_profile_runpath(const Json& value, ref<str> context)
    -> BuildProductResult<lito::manifest::ProfileRunpath> {
    const auto name  = rstd::format("{}.profile-runpath", context);
    const auto node  = lito::parse::NodePath::root(name.as_str());
    const auto array = rstd_try(lito::parse::json::array(value, node));
    auto       paths = Vec<String>::with_capacity(array->len());
    for (usize index {}; index < array->len(); ++index) {
        paths.push(
            String::make(rstd_try(lito::parse::json::string((*array)[index], node.index(index)))));
    }
    auto parsed = lito::manifest::ProfileRunpath::parse(rstd::move(paths), name.as_str());
    if (parsed.is_err()) return Err(BuildProductError::Message(rstd::move(parsed).unwrap_err()));
    return Ok(rstd::move(parsed).unwrap());
}

auto artifact_file_json(const CompletedBuildProduct& product,
                        const BuiltArtifactFile&     file,
                        ref<str>                     context) -> BuildProductResult<Json> {
    auto result = JsonMap::make();
    result.insert("role"_Str, product_string(artifact_file_role_name(file.role)));
    result.insert("path"_Str, rstd_try(product_build_path(product, file.path.as_path(), context)));
    result.insert("content-type"_Str, product_string(file.content_type.as_str()));
    result.insert("content-identity"_Str, product_string(file.content_identity.as_str()));
    result.insert("publish"_Str, Json::Bool(file.publish));
    result.insert("generated-path"_Str, rstd_try(product_path(file.generated_path.as_path())));
    return Ok(Json::Object(rstd::move(result)));
}

auto parse_artifact_file(const Json& value, ref<rstd::path::Path> base, ref<str> context)
    -> BuildProductResult<BuiltArtifactFile> {
    rstd_try(product_known_fields(value,
                                  context,
                                  { "role"_str,
                                    "path"_str,
                                    "content-type"_str,
                                    "content-identity"_str,
                                    "publish"_str,
                                    "generated-path"_str }));
    auto publish_value = rstd_try(product_member(value, "publish"_str, context));
    auto publish       = publish_value->as_bool();
    if (publish.is_none()) {
        return Err(BuildProductError::Message(rstd::format("{}.publish must be a bool", context)));
    }
    auto role = rstd_try(product_required_string(value, "role"_str, context));
    return Ok(BuiltArtifactFile {
        .role             = rstd_try(parse_artifact_file_role(role.as_str())),
        .path             = rstd_try(resolve_product_build_path(base, value, "path"_str, context)),
        .content_type     = rstd_try(product_required_string(value, "content-type"_str, context)),
        .content_identity = rstd_try(product_required_text(value, "content-identity"_str, context)),
        .publish          = *publish,
        .generated_path =
            PathBuf::from(rstd_try(product_required_text(value, "generated-path"_str, context))),
    });
}

auto link_arguments_json(const Vec<String>& arguments) -> Json {
    auto values = JsonArray::with_capacity(arguments.len());
    for (const auto& argument : arguments) values.push(product_string(argument.as_str()));
    return Json::Array(rstd::move(values));
}

auto parse_link_arguments(const Json& value, ref<str> key, ref<str> context)
    -> BuildProductResult<Vec<String>> {
    auto values = rstd_try(product_required_array(value, key, context));
    auto result = Vec<String>::with_capacity(values->len());
    for (const auto& item : *values) {
        auto argument = item.as_str();
        if (argument.is_none() || argument->contains("\0"_str)) {
            return Err(BuildProductError::Message(
                rstd::format("{}.{} must contain strings without NUL", context, key)));
        }
        result.push(String::make(*argument));
    }
    return Ok(rstd::move(result));
}

auto elf_link_json(const RecordedElfLink& link) -> BuildProductResult<Json> {
    auto result = JsonMap::make();
    result.insert("arguments"_Str, link_arguments_json(link.invocation.arguments));
    result.insert("runpath-position"_Str,
                  Json::Number(rstd::json::Number::from_u64(
                      rstd::as_cast<u64>(link.invocation.runtime_search_position))));
    result.insert("working-directory"_Str,
                  rstd_try(product_path(link.invocation.working_directory.as_path())));
    auto inputs = JsonArray::with_capacity(link.inputs.len());
    for (const auto& path : link.inputs) inputs.push(rstd_try(product_path(path.as_path())));
    result.insert("inputs"_Str, Json::Array(rstd::move(inputs)));
    result.insert("configured-runpath"_Str, link_arguments_json(link.configured_runpath));
    result.insert("runpath"_Str, link_arguments_json(link.runpath));
    if (link.stripper.is_some()) {
        result.insert("stripper"_Str, rstd_try(product_path(link.stripper->as_path())));
        result.insert("strip"_Str,
                      product_string(link.strip == lito::artifact::StripMode::DebugInfo
                                         ? "debuginfo"_str
                                         : "symbols"_str));
    }
    return Ok(Json::Object(rstd::move(result)));
}

auto parse_elf_link(const Json& value) -> BuildProductResult<RecordedElfLink> {
    constexpr auto context = "build product artifact.elf-link"_str;
    rstd_try(product_known_fields(value,
                                  context,
                                  { "arguments"_str,
                                    "runpath-position"_str,
                                    "working-directory"_str,
                                    "inputs"_str,
                                    "configured-runpath"_str,
                                    "runpath"_str,
                                    "stripper"_str,
                                    "strip"_str }));
    auto arguments = rstd_try(parse_link_arguments(value, "arguments"_str, context));
    auto position  = rstd_try(product_member(value, "runpath-position"_str, context))->as_u64();
    if (position.is_none() || *position == u64 {} ||
        *position > rstd::as_cast<u64>(arguments.len()) ||
        ! PathBuf::from(arguments[usize {}].as_str()).as_path().is_absolute()) {
        return Err(BuildProductError::Message("invalid recorded ELF link invocation"_Str));
    }
    auto directory = rstd_try(product_required_path(value, "working-directory"_str, context));
    if (! directory.as_path().is_absolute()) {
        return Err(BuildProductError::Message("recorded ELF link directory must be absolute"_Str));
    }
    auto input_text = rstd_try(parse_link_arguments(value, "inputs"_str, context));
    auto inputs     = Vec<PathBuf>::with_capacity(input_text.len());
    for (auto& input : input_text) {
        auto path = PathBuf::from(rstd::move(input));
        if (! path.as_path().is_absolute()) {
            return Err(BuildProductError::Message("recorded ELF link inputs must be absolute"_Str));
        }
        inputs.push(rstd::move(path));
    }
    auto stripper = Option<PathBuf> {};
    auto mode     = lito::artifact::StripMode::None;
    if (value.get("stripper"_str).is_some() || value.get("strip"_str).is_some()) {
        auto path = rstd_try(product_required_path(value, "stripper"_str, context));
        auto name = rstd_try(product_required_string(value, "strip"_str, context));
        if (! path.as_path().is_absolute() || (name != "debuginfo"_str && name != "symbols"_str)) {
            return Err(BuildProductError::Message("invalid recorded ELF strip invocation"_Str));
        }
        mode     = name == "debuginfo"_str ? lito::artifact::StripMode::DebugInfo
                                           : lito::artifact::StripMode::Symbols;
        stripper = Some(rstd::move(path));
    }
    return Ok(RecordedElfLink {
        .invocation =
            ClangLinkInvocation {
                .arguments               = rstd::move(arguments),
                .runtime_search_position = rstd::as_cast<usize>(*position),
                .working_directory       = rstd::move(directory),
            },
        .inputs = rstd::move(inputs),
        .configured_runpath =
            rstd_try(parse_link_arguments(value, "configured-runpath"_str, context)),
        .runpath  = rstd_try(parse_link_arguments(value, "runpath"_str, context)),
        .stripper = rstd::move(stripper),
        .strip    = mode,
    });
}

auto artifact_json(const CompletedBuildProduct& product, const BuiltArtifact& artifact)
    -> BuildProductResult<Json> {
    auto result = JsonMap::make();
    result.insert("target"_Str, target_json(artifact.target));
    result.insert("kind"_Str, product_string(artifact_kind_text(artifact.kind)));
    result.insert("format"_Str, product_string(lito::artifact::format_name(artifact.format)));
    result.insert("primary"_Str,
                  rstd_try(artifact_file_json(
                      product, artifact.primary, "build product artifact primary"_str)));
    auto companions = JsonArray::with_capacity(artifact.companions.len());
    for (const auto& file : artifact.companions) {
        companions.push(
            rstd_try(artifact_file_json(product, file, "build product artifact companion"_str)));
    }
    result.insert("companions"_Str, Json::Array(rstd::move(companions)));
    result.insert("package-root"_Str, rstd_try(product_path(artifact.package_root.as_path())));
    result.insert("link-identity"_Str, product_string(artifact.link_identity.as_str()));
    if (! artifact.native_runtime_dependencies.is_empty()) {
        auto dependencies = JsonArray::with_capacity(artifact.native_runtime_dependencies.len());
        for (const auto& dependency : artifact.native_runtime_dependencies)
            dependencies.push(target_json(dependency));
        result.insert("native-runtime-dependencies"_Str, Json::Array(rstd::move(dependencies)));
    }
    if (artifact.elf_link.is_some())
        result.insert("elf-link"_Str, rstd_try(elf_link_json(*artifact.elf_link)));
    if (artifact.has_build_runpath) result.insert("has-build-runpath"_Str, Json::Bool(true));
    if (artifact.install_link.is_some()) {
        auto link = JsonMap::make();
        link.insert("identity"_Str, product_string(artifact.install_link->identity.as_str()));
        if (artifact.install_link->profile_runpath.is_some()) {
            const auto& runpath = artifact.install_link->profile_runpath->paths();
            auto        values  = JsonArray::with_capacity(runpath.len());
            for (const auto& path : runpath) values.push(product_string(path.as_str()));
            link.insert("profile-runpath"_Str, Json::Array(rstd::move(values)));
        } else {
            link.insert("runtime-search"_Str,
                        rstd_try(runpath_json(artifact.install_link->runtime_search)));
        }
        result.insert("install-link"_Str, Json::Object(rstd::move(link)));
    }
    return Ok(Json::Object(rstd::move(result)));
}

auto parse_artifact(const Json& value, ref<rstd::path::Path> base, ref<str> context)
    -> BuildProductResult<BuiltArtifact> {
    rstd_try(product_known_fields(value,
                                  context,
                                  { "target"_str,
                                    "kind"_str,
                                    "format"_str,
                                    "primary"_str,
                                    "companions"_str,
                                    "package-root"_str,
                                    "link-identity"_str,
                                    "elf-link"_str,
                                    "native-runtime-dependencies"_str,
                                    "has-build-runpath"_str,
                                    "install-link"_str }));
    auto target_value     = rstd_try(product_member(value, "target"_str, context));
    auto kind_text        = rstd_try(product_required_string(value, "kind"_str, context));
    auto format_text      = rstd_try(product_required_string(value, "format"_str, context));
    auto primary_value    = rstd_try(product_member(value, "primary"_str, context));
    auto companion_values = rstd_try(product_required_array(value, "companions"_str, context));
    auto companions       = Vec<BuiltArtifactFile>::with_capacity(companion_values->len());
    for (const auto& file : *companion_values) {
        companions.push(
            rstd_try(parse_artifact_file(file, base, "build product artifact companion"_str)));
    }
    auto has_build_runpath   = false;
    auto build_runpath_value = value.get("has-build-runpath"_str);
    if (build_runpath_value.is_some())
        has_build_runpath = rstd_try(lito::parse::json::boolean(
            **build_runpath_value,
            lito::parse::NodePath::root(context).field("has-build-runpath"_str)));
    auto install_link = Option<InstallArtifactLinkPolicy> {};
    auto link_value   = value.get("install-link"_str);
    if (link_value.is_some()) {
        auto link_context = rstd::format("{}.install-link", context);
        rstd_try(
            product_known_fields(**link_value,
                                 link_context.as_str(),
                                 { "identity"_str, "runtime-search"_str, "profile-runpath"_str }));
        auto runpath_value = (**link_value).get("runtime-search"_str);
        auto profile_value = (**link_value).get("profile-runpath"_str);
        if (runpath_value.is_some() == profile_value.is_some()) {
            return Err(BuildProductError::Message(rstd::format(
                "{} must contain exactly one runtime-search or profile-runpath", link_context)));
        }
        auto policy = InstallArtifactLinkPolicy {
            .identity = rstd_try(
                product_required_string(**link_value, "identity"_str, link_context.as_str())),
        };
        if (profile_value.is_some())
            policy.profile_runpath = Some(
                rstd_try(parse_product_profile_runpath(**profile_value, link_context.as_str())));
        else
            policy.runtime_search = rstd_try(
                parse_runpath(**runpath_value, "build product artifact runtime-search"_str));
        install_link = Some(rstd::move(policy));
    }
    auto elf_link = Option<RecordedElfLink> {};
    if (auto recorded = value.get("elf-link"_str); recorded.is_some())
        elf_link = Some(rstd_try(parse_elf_link(**recorded)));
    auto native_runtime_dependencies = Vec<lito::package::PackageTargetId>::make();
    if (value.get("native-runtime-dependencies"_str).is_some()) {
        auto dependencies =
            rstd_try(product_required_array(value, "native-runtime-dependencies"_str, context));
        for (const auto& dependency : *dependencies) {
            native_runtime_dependencies.push(rstd_try(
                parse_target(dependency, "build product artifact native runtime dependency"_str)));
        }
    }
    return Ok(BuiltArtifact {
        .target  = rstd_try(parse_target(*target_value, "build product artifact.target"_str)),
        .kind    = rstd_try(parse_artifact_kind(kind_text.as_str())),
        .format  = rstd_try(parse_artifact_format(format_text.as_str())),
        .primary = rstd_try(
            parse_artifact_file(*primary_value, base, "build product artifact primary"_str)),
        .companions        = rstd::move(companions),
        .package_root      = rstd_try(product_required_path(value, "package-root"_str, context)),
        .install_link      = rstd::move(install_link),
        .has_build_runpath = has_build_runpath,
        .link_identity     = rstd_try(product_required_text(value, "link-identity"_str, context)),
        .elf_link          = rstd::move(elf_link),
        .native_runtime_dependencies = rstd::move(native_runtime_dependencies),
    });
}

auto compiler_plugin_json(const CompletedBuildProduct& product, const BuiltCompilerPlugin& plugin)
    -> BuildProductResult<Json> {
    auto result = JsonMap::make();
    result.insert("target"_Str, target_json(plugin.target));
    result.insert("support-archive"_Str,
                  rstd_try(product_build_path(product,
                                              plugin.support_archive.as_path(),
                                              "compiler plugin support archive"_str)));
    result.insert("plugin"_Str,
                  rstd_try(product_build_path(
                      product, plugin.plugin.as_path(), "compiler plugin shared object"_str)));
    result.insert("identity"_Str, product_string(plugin.identity.as_str()));
    result.insert("content-identity"_Str, product_string(plugin.content_identity.as_str()));
    return Ok(Json::Object(rstd::move(result)));
}

auto parse_compiler_plugin(const Json& value, ref<rstd::path::Path> base, ref<str> context)
    -> BuildProductResult<BuiltCompilerPlugin> {
    rstd_try(product_known_fields(value,
                                  context,
                                  { "target"_str,
                                    "support-archive"_str,
                                    "plugin"_str,
                                    "identity"_str,
                                    "content-identity"_str }));
    auto target = rstd_try(product_member(value, "target"_str, context));
    return Ok(BuiltCompilerPlugin {
        .target = rstd_try(parse_target(*target, "compiler plugin target"_str)),
        .support_archive =
            rstd_try(resolve_product_build_path(base, value, "support-archive"_str, context)),
        .plugin   = rstd_try(resolve_product_build_path(base, value, "plugin"_str, context)),
        .identity = rstd_try(product_required_string(value, "identity"_str, context)),
        .content_identity =
            rstd_try(product_required_string(value, "content-identity"_str, context)),
    });
}

auto proc_macro_provider_json(const CompletedBuildProduct&  product,
                              const BuiltProcMacroProvider& provider) -> BuildProductResult<Json> {
    auto result = JsonMap::make();
    result.insert("target"_Str, target_json(provider.target));
    result.insert("archive"_Str,
                  rstd_try(product_build_path(
                      product, provider.archive.as_path(), "proc-macro provider archive"_str)));
    result.insert("identity"_Str, product_string(provider.identity.as_str()));
    return Ok(Json::Object(rstd::move(result)));
}

auto parse_proc_macro_provider(const Json& value, ref<rstd::path::Path> base, ref<str> context)
    -> BuildProductResult<BuiltProcMacroProvider> {
    rstd_try(product_known_fields(value, context, { "target"_str, "archive"_str, "identity"_str }));
    auto target = rstd_try(product_member(value, "target"_str, context));
    return Ok(BuiltProcMacroProvider {
        .target   = rstd_try(parse_target(*target, "proc-macro provider target"_str)),
        .archive  = rstd_try(resolve_product_build_path(base, value, "archive"_str, context)),
        .identity = rstd_try(product_required_string(value, "identity"_str, context)),
    });
}

auto proc_macro_aggregate_json(const CompletedBuildProduct&   product,
                               const BuiltProcMacroAggregate& aggregate)
    -> BuildProductResult<Json> {
    auto result = JsonMap::make();
    result.insert("selection-identity"_Str, product_string(aggregate.selection_identity.as_str()));
    result.insert("identity"_Str, product_string(aggregate.identity.as_str()));
    result.insert("content-identity"_Str, product_string(aggregate.content_identity.as_str()));
    result.insert("plugin"_Str,
                  rstd_try(product_build_path(
                      product, aggregate.plugin.as_path(), "proc-macro aggregate plugin"_str)));
    auto providers = JsonArray::with_capacity(aggregate.providers.len());
    for (const auto& provider : aggregate.providers) {
        auto value = JsonMap::make();
        value.insert("package"_Str, product_string(provider.package.as_str()));
        providers.push(Json::Object(rstd::move(value)));
    }
    result.insert("providers"_Str, Json::Array(rstd::move(providers)));
    return Ok(Json::Object(rstd::move(result)));
}

auto parse_proc_macro_aggregate(const Json& value, ref<rstd::path::Path> base, ref<str> context)
    -> BuildProductResult<BuiltProcMacroAggregate> {
    rstd_try(product_known_fields(value,
                                  context,
                                  { "selection-identity"_str,
                                    "identity"_str,
                                    "content-identity"_str,
                                    "plugin"_str,
                                    "providers"_str }));
    auto provider_values = rstd_try(product_required_array(value, "providers"_str, context));
    auto providers       = Vec<ProcMacroProviderBinding>::with_capacity(provider_values->len());
    for (const auto& provider : *provider_values) {
        rstd_try(product_known_fields(provider, context, { "package"_str }));
        providers.push(ProcMacroProviderBinding {
            .package = rstd_try(product_required_string(provider, "package"_str, context)),
        });
    }
    return Ok(BuiltProcMacroAggregate {
        .selection_identity =
            rstd_try(product_required_string(value, "selection-identity"_str, context)),
        .identity = rstd_try(product_required_string(value, "identity"_str, context)),
        .content_identity =
            rstd_try(product_required_string(value, "content-identity"_str, context)),
        .plugin    = rstd_try(resolve_product_build_path(base, value, "plugin"_str, context)),
        .providers = rstd::move(providers),
    });
}

auto target_runtime_json(const BuiltTargetRuntime& runtime) -> BuildProductResult<Json> {
    auto result = JsonMap::make();
    result.insert("name"_Str, product_string(runtime.name.as_str()));
    result.insert("path"_Str, rstd_try(product_path(runtime.path.as_path())));
    result.insert("identity"_Str, product_string(runtime.identity.as_str()));
    return Ok(Json::Object(rstd::move(result)));
}

auto parse_target_runtime(const Json& value, ref<str> context)
    -> BuildProductResult<BuiltTargetRuntime> {
    rstd_try(product_known_fields(value, context, { "name"_str, "path"_str, "identity"_str }));
    return Ok(BuiltTargetRuntime {
        .name     = rstd_try(product_required_string(value, "name"_str, context)),
        .path     = rstd_try(product_required_path(value, "path"_str, context)),
        .identity = rstd_try(product_required_string(value, "identity"_str, context)),
    });
}

auto external_assets_json(const CompletedBuildProduct& product, const ExternalAssetCatalog& catalog)
    -> BuildProductResult<Json> {
    auto sets = JsonArray::with_capacity(catalog.sets.len());
    for (const auto& set : catalog.sets) {
        auto value = JsonMap::make();
        value.insert("alias"_Str, product_string(set.alias.as_str()));
        value.insert("name"_Str, product_string(set.name.as_str()));
        value.insert("disposition"_Str,
                     product_string(set.disposition == ExternalAssetDisposition::Materialized
                                        ? "materialized"_str
                                        : "provided"_str));
        auto entries = JsonArray::with_capacity(set.entries.len());
        for (const auto& entry : set.entries) {
            auto item = JsonMap::make();
            item.insert("logical-path"_Str, rstd_try(product_path(entry.logical_path.as_path())));
            item.insert("source"_Str,
                        set.disposition == ExternalAssetDisposition::Materialized
                            ? rstd_try(product_build_path(product,
                                                          entry.source.as_path(),
                                                          "build product external asset"_str))
                            : rstd_try(product_path(entry.source.as_path())));
            entries.push(Json::Object(rstd::move(item)));
        }
        value.insert("entries"_Str, Json::Array(rstd::move(entries)));
        sets.push(Json::Object(rstd::move(value)));
    }
    return Ok(Json::Array(rstd::move(sets)));
}

auto parse_external_assets(const Json& value, ref<rstd::path::Path> base, ref<str> context)
    -> BuildProductResult<ExternalAssetCatalog> {
    auto values = value.as_array();
    if (values.is_none()) {
        return Err(BuildProductError::Message(rstd::format("{} must be an array", context)));
    }
    auto result = ExternalAssetCatalog {};
    for (const auto& set_value : **values) {
        rstd_try(
            product_known_fields(set_value,
                                 "build product external asset set"_str,
                                 { "alias"_str, "name"_str, "disposition"_str, "entries"_str }));
        auto disposition        = rstd_try(product_required_string(
            set_value, "disposition"_str, "build product external asset set"_str));
        auto parsed_disposition = ExternalAssetDisposition::Materialized;
        if (disposition == "provided"_str) {
            parsed_disposition = ExternalAssetDisposition::Provided;
        } else if (disposition != "materialized"_str) {
            return Err(BuildProductError::Message(rstd::format(
                "unknown build product external asset disposition '{}'", disposition.as_str())));
        }
        auto entry_values = rstd_try(product_required_array(
            set_value, "entries"_str, "build product external asset set"_str));
        auto entries      = Vec<ExternalAssetEntry>::with_capacity(entry_values->len());
        for (const auto& entry : *entry_values) {
            rstd_try(product_known_fields(entry,
                                          "build product external asset entry"_str,
                                          { "logical-path"_str, "source"_str }));
            auto source =
                parsed_disposition == ExternalAssetDisposition::Materialized
                    ? rstd_try(resolve_product_build_path(
                          base, entry, "source"_str, "build product external asset entry"_str))
                    : rstd_try(product_required_path(
                          entry, "source"_str, "build product external asset entry"_str));
            entries.push(ExternalAssetEntry {
                .logical_path = rstd_try(product_required_path(
                    entry, "logical-path"_str, "build product external asset entry"_str)),
                .source       = rstd::move(source),
            });
        }
        result.sets.push(ExternalAssetSet {
            .alias       = rstd_try(product_required_string(
                set_value, "alias"_str, "build product external asset set"_str)),
            .name        = rstd_try(product_required_string(
                set_value, "name"_str, "build product external asset set"_str)),
            .disposition = parsed_disposition,
            .entries     = rstd::move(entries),
        });
    }
    return Ok(rstd::move(result));
}

auto file_stamp_json(const CompletedBuildProduct& product, const BuildProductFileStamp& file)
    -> BuildProductResult<Json> {
    auto result = JsonMap::make();
    if (file.path.as_path().strip_prefix(product.base_directory.as_path()).is_some()) {
        result.insert("owner"_Str, product_string("build"_str));
        result.insert(
            "path"_Str,
            rstd_try(product_build_path(product, file.path.as_path(), "build product file"_str)));
    } else {
        result.insert("owner"_Str, product_string("external"_str));
        result.insert("path"_Str, rstd_try(product_path(file.path.as_path())));
    }
    result.insert("size"_Str, Json::Number(rstd::json::Number::from_u64(file.size)));
    result.insert("modified-seconds"_Str,
                  Json::Number(rstd::json::Number::from_i64(file.modified_seconds)));
    result.insert(
        "modified-nanoseconds"_Str,
        Json::Number(rstd::json::Number::from_u64(rstd::as_cast<u64>(file.modified_nanoseconds))));
    return Ok(Json::Object(rstd::move(result)));
}

auto parse_file_stamp(const Json& value, ref<rstd::path::Path> base, ref<str> context)
    -> BuildProductResult<BuildProductFileStamp> {
    rstd_try(product_known_fields(value,
                                  context,
                                  { "owner"_str,
                                    "path"_str,
                                    "size"_str,
                                    "modified-seconds"_str,
                                    "modified-nanoseconds"_str }));
    auto size_value        = rstd_try(product_member(value, "size"_str, context));
    auto size              = size_value->as_u64();
    auto seconds_value     = rstd_try(product_member(value, "modified-seconds"_str, context));
    auto seconds           = seconds_value->as_i64();
    auto nanoseconds_value = rstd_try(product_member(value, "modified-nanoseconds"_str, context));
    auto nanoseconds       = nanoseconds_value->as_u64();
    if (size.is_none()) {
        return Err(BuildProductError::Message(
            rstd::format("{}.size must be an unsigned integer", context)));
    }
    if (seconds.is_none()) {
        return Err(BuildProductError::Message(
            rstd::format("{}.modified-seconds must be an integer", context)));
    }
    if (nanoseconds.is_none() || *nanoseconds >= rstd::as_cast<u64>(rstd::time::NANOS_PER_SEC)) {
        return Err(BuildProductError::Message(rstd::format(
            "{}.modified-nanoseconds must be a normalized unsigned integer", context)));
    }
    auto owner = rstd_try(product_required_string(value, "owner"_str, context));
    auto path  = PathBuf::make();
    if (owner == "build"_str) {
        path = rstd_try(resolve_product_build_path(base, value, "path"_str, context));
    } else if (owner == "external"_str) {
        path = rstd_try(product_required_path(value, "path"_str, context));
        if (! path.as_path().is_absolute()) {
            return Err(BuildProductError::Message(
                rstd::format("{}.path '{}' is not absolute", context, path.as_path())));
        }
    } else {
        return Err(BuildProductError::Message(
            rstd::format("{}.owner '{}' is unknown", context, owner.as_str())));
    }
    return Ok(BuildProductFileStamp {
        .path                 = rstd::move(path),
        .size                 = *size,
        .modified_seconds     = *seconds,
        .modified_nanoseconds = rstd::as_cast<u32>(*nanoseconds),
    });
}

auto file_stamps_json(const CompletedBuildProduct&      product,
                      const Vec<BuildProductFileStamp>& stamps) -> BuildProductResult<Json> {
    auto result = JsonArray::with_capacity(stamps.len());
    for (const auto& stamp : stamps) result.push(rstd_try(file_stamp_json(product, stamp)));
    return Ok(Json::Array(rstd::move(result)));
}

auto parse_file_stamps(const Json& value, ref<str> key, ref<rstd::path::Path> base)
    -> BuildProductResult<Vec<BuildProductFileStamp>> {
    auto values  = rstd_try(product_required_array(value, key, "build product"_str));
    auto files   = Vec<BuildProductFileStamp>::with_capacity(values->len());
    auto context = rstd::format("build product.{}", key);
    for (const auto& file : *values) {
        auto stamp = rstd_try(parse_file_stamp(file, base, context.as_str()));
        for (const auto& existing : files) {
            if (existing.path.as_path() == stamp.path.as_path()) {
                return Err(BuildProductError::Message(
                    rstd::format("{} repeats file '{}'", context.as_str(), stamp.path.as_path())));
            }
        }
        files.push(rstd::move(stamp));
    }
    return Ok(rstd::move(files));
}

auto condition_context_json(const lito::condition::Context& context) -> Json {
    auto result = JsonMap::make();
    for (auto key : context.entries().keys()) {
        const auto& value = **context.get(*key);
        result.insert(key->clone(),
                      value.kind == lito::condition::ValueKind::Boolean
                          ? Json::Bool(value.boolean)
                          : product_string(value.string.as_str()));
    }
    return Json::Object(rstd::move(result));
}

auto parse_condition_context(const Json& value) -> BuildProductResult<lito::condition::Context> {
    if (! value.is_Object())
        return Err(BuildProductError::Message(
            "build product condition environment must be an object"_Str));
    auto result = lito::condition::Context {};
    for (auto key : value.as_Object().value.keys()) {
        auto member = value.get(*key).unwrap();
        if (member->is_Bool())
            result.set_bool(key->clone(), *member->as_bool());
        else if (member->is_String())
            result.set_string(key->clone(), String::make(*member->as_str()));
        else
            return Err(BuildProductError::Message(
                "build product condition value must be boolean or string"_Str));
    }
    return Ok(rstd::move(result));
}

auto product_payload_json(const CompletedBuildProduct& product) -> BuildProductResult<Json> {
    auto root = JsonMap::make();
    root.insert("condition-target"_Str, condition_context_json(product.conditions.target));
    root.insert("condition-host"_Str, condition_context_json(product.conditions.host));
    root.insert("profile"_Str, product_string(product.profile.as_str()));
    root.insert("target"_Str, product_string(product.target.as_str()));
    root.insert("target-kind"_Str, product_string(product.target_kind.as_str()));
    root.insert("android-abi"_Str, product_string(product.android_abi.as_str()));
    root.insert("android-minimum-api"_Str,
                Json::Number(
                    rstd::json::Number::from_u64(rstd::as_cast<u64>(product.android_minimum_api))));
    root.insert("build-directory"_Str,
                rstd_try(product_build_path(
                    product, product.build_directory.as_path(), "build product directory"_str)));

    auto artifacts = JsonArray::with_capacity(product.artifacts.len());
    for (const auto& artifact : product.artifacts) {
        artifacts.push(rstd_try(artifact_json(product, artifact)));
    }
    root.insert("artifacts"_Str, Json::Array(rstd::move(artifacts)));

    auto compiler_plugins = JsonArray::with_capacity(product.compiler_plugins.len());
    for (const auto& plugin : product.compiler_plugins) {
        compiler_plugins.push(rstd_try(compiler_plugin_json(product, plugin)));
    }
    root.insert("compiler-plugins"_Str, Json::Array(rstd::move(compiler_plugins)));

    auto proc_macro_providers = JsonArray::with_capacity(product.proc_macro_providers.len());
    for (const auto& provider : product.proc_macro_providers) {
        proc_macro_providers.push(rstd_try(proc_macro_provider_json(product, provider)));
    }
    root.insert("proc-macro-providers"_Str, Json::Array(rstd::move(proc_macro_providers)));

    auto proc_macro_aggregates = JsonArray::with_capacity(product.proc_macro_aggregates.len());
    for (const auto& aggregate : product.proc_macro_aggregates) {
        proc_macro_aggregates.push(rstd_try(proc_macro_aggregate_json(product, aggregate)));
    }
    root.insert("proc-macro-aggregates"_Str, Json::Array(rstd::move(proc_macro_aggregates)));

    auto runtimes = JsonArray::with_capacity(product.target_runtimes.len());
    for (const auto& runtime : product.target_runtimes) {
        runtimes.push(rstd_try(target_runtime_json(runtime)));
    }
    root.insert("target-runtimes"_Str, Json::Array(rstd::move(runtimes)));
    root.insert("external-assets"_Str,
                rstd_try(external_assets_json(product, product.external_assets)));

    root.insert("install-files"_Str, rstd_try(file_stamps_json(product, product.install_files)));
    if (! product.link_files.is_empty())
        root.insert("link-files"_Str, rstd_try(file_stamps_json(product, product.link_files)));
    return Ok(Json::Object(rstd::move(root)));
}

auto product_json(const CompletedBuildProduct& product) -> BuildProductResult<Json> {
    return product_payload_json(product);
}

auto parse_product(const Json& value, ref<rstd::path::Path> base)
    -> BuildProductResult<CompletedBuildProduct> {
    rstd_try(product_known_fields(value,
                                  "build product"_str,
                                  { "condition-target"_str,
                                    "condition-host"_str,
                                    "profile"_str,
                                    "target"_str,
                                    "target-kind"_str,
                                    "android-abi"_str,
                                    "android-minimum-api"_str,
                                    "build-directory"_str,
                                    "artifacts"_str,
                                    "compiler-plugins"_str,
                                    "proc-macro-providers"_str,
                                    "proc-macro-aggregates"_str,
                                    "target-runtimes"_str,
                                    "external-assets"_str,
                                    "install-files"_str,
                                    "link-files"_str }));
    auto android_api_value =
        rstd_try(product_member(value, "android-minimum-api"_str, "build product"_str));
    auto android_api = android_api_value->as_u64();
    if (android_api.is_none() || *android_api > rstd::as_cast<u64>(u32::MAX)) {
        return Err(BuildProductError::Message(
            "build product.android-minimum-api must be a 32-bit unsigned integer"_Str));
    }

    auto artifact_values =
        rstd_try(product_required_array(value, "artifacts"_str, "build product"_str));
    auto artifacts = Vec<BuiltArtifact>::with_capacity(artifact_values->len());
    for (const auto& artifact : *artifact_values) {
        artifacts.push(rstd_try(parse_artifact(artifact, base, "build product artifact"_str)));
    }

    auto plugin_values =
        rstd_try(product_required_array(value, "compiler-plugins"_str, "build product"_str));
    auto compiler_plugins = Vec<BuiltCompilerPlugin>::with_capacity(plugin_values->len());
    for (const auto& plugin : *plugin_values) {
        compiler_plugins.push(
            rstd_try(parse_compiler_plugin(plugin, base, "build product compiler plugin"_str)));
    }

    auto provider_values =
        rstd_try(product_required_array(value, "proc-macro-providers"_str, "build product"_str));
    auto proc_macro_providers = Vec<BuiltProcMacroProvider>::with_capacity(provider_values->len());
    for (const auto& provider : *provider_values) {
        proc_macro_providers.push(rstd_try(
            parse_proc_macro_provider(provider, base, "build product proc-macro provider"_str)));
    }

    auto aggregate_values =
        rstd_try(product_required_array(value, "proc-macro-aggregates"_str, "build product"_str));
    auto proc_macro_aggregates =
        Vec<BuiltProcMacroAggregate>::with_capacity(aggregate_values->len());
    for (const auto& aggregate : *aggregate_values) {
        proc_macro_aggregates.push(rstd_try(
            parse_proc_macro_aggregate(aggregate, base, "build product proc-macro aggregate"_str)));
    }

    auto runtime_values =
        rstd_try(product_required_array(value, "target-runtimes"_str, "build product"_str));
    auto target_runtimes = Vec<BuiltTargetRuntime>::with_capacity(runtime_values->len());
    for (const auto& runtime : *runtime_values) {
        target_runtimes.push(
            rstd_try(parse_target_runtime(runtime, "build product target runtime"_str)));
    }

    auto asset_value = rstd_try(product_member(value, "external-assets"_str, "build product"_str));
    auto files       = rstd_try(parse_file_stamps(value, "install-files"_str, base));
    auto link_files  = value.get("link-files"_str).is_some()
                           ? rstd_try(parse_file_stamps(value, "link-files"_str, base))
                           : Vec<BuildProductFileStamp>::make();

    auto result = CompletedBuildProduct {
        .conditions = {
            .target = rstd_try(parse_condition_context(*rstd_try(product_member(value, "condition-target"_str, "build product"_str)))),
            .host = rstd_try(parse_condition_context(*rstd_try(product_member(value, "condition-host"_str, "build product"_str)))),
        },
        .profile = rstd_try(product_required_string(value, "profile"_str, "build product"_str)),
        .target  = rstd_try(product_required_string(value, "target"_str, "build product"_str)),
        .target_kind =
            rstd_try(product_required_string(value, "target-kind"_str, "build product"_str)),
        .android_abi =
            rstd_try(product_required_text(value, "android-abi"_str, "build product"_str)),
        .android_minimum_api = rstd::as_cast<u32>(*android_api),
        .base_directory      = PathBuf::from(base),
        .build_directory     = rstd_try(
            resolve_product_build_path(base, value, "build-directory"_str, "build product"_str)),
        .artifacts             = rstd::move(artifacts),
        .compiler_plugins      = rstd::move(compiler_plugins),
        .proc_macro_providers  = rstd::move(proc_macro_providers),
        .proc_macro_aggregates = rstd::move(proc_macro_aggregates),
        .target_runtimes       = rstd::move(target_runtimes),
        .external_assets       = rstd_try(
            parse_external_assets(*asset_value, base, "build product external-assets"_str)),
        .install_files = rstd::move(files),
        .link_files    = rstd::move(link_files),
    };
    if (result.target_kind != "default"_str && result.target_kind != "android"_str) {
        return Err(BuildProductError::Message(rstd::format(
            "build product.target-kind '{}' is unknown", result.target_kind.as_str())));
    }
    if (result.target_kind == "default"_str &&
        (! result.android_abi.is_empty() || result.android_minimum_api != u32 {})) {
        return Err(
            BuildProductError::Message("default build product contains Android target fields"_Str));
    }
    if (result.target_kind == "android"_str &&
        (result.android_abi.is_empty() || result.android_minimum_api == u32 {})) {
        return Err(
            BuildProductError::Message("Android build product is missing target fields"_Str));
    }
    return Ok(rstd::move(result));
}

struct BuildProductLayout {
    PathBuf base;
    PathBuf state;
    PathBuf lock;
};

auto product_layout(ref<rstd::path::Path> base) -> BuildProductLayout {
    auto metadata = PathBuf::from(base).join(PathBuf::from(".lito"_str).as_path());
    return BuildProductLayout {
        .base  = PathBuf::from(base),
        .state = metadata.join(PathBuf::from("build-product.json"_str).as_path()),
        .lock  = metadata.join(PathBuf::from("build-product.lock"_str).as_path()),
    };
}

auto android_product_state(const BuildProductLayout&                 layout,
                           const lito::config::AndroidTargetRequest& target)
    -> BuildProductResult<PathBuf> {
    if (android_abi_clang_prefix(target.abi.as_str()).is_none()) {
        return Err(BuildProductError::Message(
            rstd::format("unsupported Android ABI '{}'", target.abi.as_str())));
    }
    auto metadata = layout.state.as_path().parent().unwrap();
    auto name     = android_target_output_key(target);
    name.push_str(".json"_str);
    return Ok(join(join(metadata, "build-products"_str).as_path(), name.as_str()));
}

auto acquire_product_lock(ref<rstd::path::Path> path, rstd::fs::FileLockMode mode, bool create)
    -> BuildProductResult<rstd::fs::FileLock> {
    auto options = rstd::fs::OpenOptions::make().read(true).write(true);
    if (create) options.create(true);
    auto opened = options.open(path);
    if (opened.is_err()) {
        return Err(BuildProductError::Io(
            "open build product lock"_Str, PathBuf::from(path), rstd::move(opened).unwrap_err()));
    }
    auto locked = rstd::fs::FileLock::acquire(rstd::move(opened).unwrap(), mode);
    if (locked.is_err()) {
        return Err(BuildProductError::Io(
            "lock build product"_Str, PathBuf::from(path), rstd::move(locked).unwrap_err()));
    }
    return Ok(rstd::move(locked).unwrap());
}

auto read_product_state(ref<rstd::path::Path> path) -> BuildProductResult<Json> {
    auto contents = rstd::fs::read_to_string(path);
    if (contents.is_err()) {
        return Err(BuildProductError::Io(
            "read build product"_Str, PathBuf::from(path), rstd::move(contents).unwrap_err()));
    }
    auto parsed = rstd::json::from_str(contents->as_str(),
                                       rstd::json::ParseOptions { .reject_duplicate_keys = true });
    if (parsed.is_err()) {
        return Err(BuildProductError::Json(PathBuf::from(path), rstd::move(parsed).unwrap_err()));
    }
    return Ok(rstd::move(parsed).unwrap());
}

auto state_generation(const Json& value, ref<str> expected_state) -> BuildProductResult<String> {
    rstd_try(product_known_fields(
        value,
        "build product state"_str,
        expected_state == "complete"_str
            ? initializer_list<ref<str>> { "schema"_str,
                                           "state"_str,
                                           "generation"_str,
                                           "product"_str }
            : initializer_list<ref<str>> { "schema"_str, "state"_str, "generation"_str }));
    auto schema_value = rstd_try(product_member(value, "schema"_str, "build product state"_str));
    auto schema       = schema_value->as_u64();
    if (schema.is_none() || *schema != BUILD_PRODUCT_SCHEMA) {
        return Err(BuildProductError::Message("build product uses an unsupported schema"_Str));
    }
    auto state = rstd_try(product_required_string(value, "state"_str, "build product state"_str));
    if (state != expected_state) {
        return Err(BuildProductError::Message(rstd::format(
            "build product state is '{}', expected '{}'", state.as_str(), expected_state)));
    }
    return product_required_string(value, "generation"_str, "build product state"_str);
}

auto write_product_state(ref<rstd::path::Path> path, const Json& value)
    -> BuildProductResult<empty> {
    auto text = rstd::json::to_string(
        value, rstd::json::FormatOptions { .pretty = true, .indent = usize(2) });
    text.push_ascii('\n');
    auto written = rstd::fs::write_atomic(path, text.as_str().as_bytes());
    if (written.is_err()) {
        return Err(BuildProductError::Io(
            "write build product"_Str, PathBuf::from(path), rstd::move(written).unwrap_err()));
    }
    return Ok(empty {});
}

enum class BuildProductFileOwner
{
    Build,
    External,
};

auto append_file_stamp(const CompletedBuildProduct& product,
                       Vec<BuildProductFileStamp>&  files,
                       ref<rstd::path::Path>        requested,
                       ref<str>                     context,
                       BuildProductFileOwner        owner) -> BuildProductResult<empty> {
    auto inspected = rstd::fs::symlink_metadata(requested);
    if (inspected.is_err()) {
        return Err(BuildProductError::Io("inspect build product file"_Str,
                                         PathBuf::from(requested),
                                         rstd::move(inspected).unwrap_err()));
    }
    if (! inspected->is_file() || inspected->is_symlink()) {
        return Err(BuildProductError::Message(
            rstd::format("build product file '{}' is not a regular non-symlink file", requested)));
    }
    auto canonical = rstd::fs::canonicalize(requested);
    if (canonical.is_err()) {
        return Err(BuildProductError::Io("resolve build product file"_Str,
                                         PathBuf::from(requested),
                                         rstd::move(canonical).unwrap_err()));
    }
    if (canonical->as_path() != requested) {
        return Err(BuildProductError::Message(
            rstd::format("{} '{}' is not its canonical path", context, requested)));
    }
    if (owner == BuildProductFileOwner::Build &&
        canonical->as_path().strip_prefix(product.build_directory.as_path()).is_none()) {
        return Err(BuildProductError::Message(rstd::format("{} '{}' escapes build directory '{}'",
                                                           context,
                                                           requested,
                                                           product.build_directory.as_path())));
    }
    for (const auto& file : files) {
        if (file.path.as_path() == canonical->as_path()) return Ok(empty {});
    }
    auto modified = inspected->modified();
    if (modified.is_err()) {
        return Err(BuildProductError::Io("read build product file modification time"_Str,
                                         PathBuf::from(canonical->as_path()),
                                         rstd::move(modified).unwrap_err()));
    }
    auto timestamp = modified->as_unix_time();
    files.push(BuildProductFileStamp {
        .path                 = rstd::move(canonical).unwrap(),
        .size                 = inspected->len(),
        .modified_seconds     = timestamp.seconds,
        .modified_nanoseconds = timestamp.nanoseconds,
    });
    return Ok(empty {});
}

auto validate_canonical_directory(ref<rstd::path::Path> path, ref<str> context)
    -> BuildProductResult<empty> {
    if (! path.is_absolute()) {
        return Err(
            BuildProductError::Message(rstd::format("{} '{}' is not absolute", context, path)));
    }
    auto metadata = rstd::fs::symlink_metadata(path);
    if (metadata.is_err()) {
        return Err(BuildProductError::Io("inspect completed build directory"_Str,
                                         PathBuf::from(path),
                                         rstd::move(metadata).unwrap_err()));
    }
    if (! metadata->is_dir() || metadata->is_symlink()) {
        return Err(BuildProductError::Message(
            rstd::format("{} '{}' is not a non-symlink directory", context, path)));
    }
    auto canonical = rstd::fs::canonicalize(path);
    if (canonical.is_err()) {
        return Err(BuildProductError::Io("resolve completed build directory"_Str,
                                         PathBuf::from(path),
                                         rstd::move(canonical).unwrap_err()));
    }
    if (canonical->as_path() != path) {
        return Err(BuildProductError::Message(
            rstd::format("{} '{}' is not its canonical path", context, path)));
    }
    return Ok(empty {});
}

auto validate_normal_relative_path(ref<rstd::path::Path> path, ref<str> context)
    -> BuildProductResult<empty> {
    if (path.is_empty() || path.is_absolute() || path.has_root()) {
        return Err(
            BuildProductError::Message(rstd::format("{} '{}' is not relative", context, path)));
    }
    if (! path.components().all([](auto component) {
            return component.is_normal();
        })) {
        return Err(BuildProductError::Message(
            rstd::format("{} '{}' contains a non-normal component", context, path)));
    }
    return Ok(empty {});
}

auto validate_product_layout(const CompletedBuildProduct& product) -> BuildProductResult<empty> {
    rstd_try(validate_canonical_directory(product.base_directory.as_path(),
                                          "build product base directory"_str));
    rstd_try(validate_canonical_directory(product.build_directory.as_path(),
                                          "build product directory"_str));
    if (product.build_directory.as_path()
            .strip_prefix(product.base_directory.as_path())
            .is_none()) {
        return Err(BuildProductError::Message(
            rstd::format("build product directory '{}' escapes base directory '{}'",
                         product.build_directory.as_path(),
                         product.base_directory.as_path())));
    }
    for (const auto& artifact : product.artifacts) {
        if (artifact.primary.content_type.is_empty()) {
            return Err(BuildProductError::Message(
                rstd::format("artifact '{}' has an empty primary content type",
                             artifact.primary.path.as_path())));
        }
        for (usize i {}; i < artifact.native_runtime_dependencies.len(); ++i) {
            const auto& dependency = artifact.native_runtime_dependencies[i];
            if (artifact.format != lito::artifact::Format::PeCoff &&
                artifact.format != lito::artifact::Format::MachO) {
                return Err(BuildProductError::Message(
                    "native runtime dependencies require a PE/COFF or Mach-O artifact"_Str));
            }
            for (usize prior {}; prior < i; ++prior) {
                if (artifact.native_runtime_dependencies[prior] == dependency) {
                    return Err(BuildProductError::Message(
                        rstd::format("artifact '{}' repeats native runtime dependency '{}'",
                                     lito::package::package_target_id_text(artifact.target),
                                     lito::package::package_target_id_text(dependency))));
                }
            }
            if (artifact.target == dependency ||
                ! product.artifacts.iter().any([&](auto candidate) {
                    return candidate->target == dependency &&
                           candidate->format == artifact.format &&
                           candidate->kind == cpp::ArtifactKind::SharedLibrary;
                })) {
                return Err(BuildProductError::Message(
                    rstd::format("artifact '{}' has an invalid native runtime dependency '{}'",
                                 lito::package::package_target_id_text(artifact.target),
                                 lito::package::package_target_id_text(dependency))));
            }
        }
        for (const auto& companion : artifact.companions) {
            if (! companion.generated_path.as_path().is_empty()) {
                rstd_try(validate_normal_relative_path(companion.generated_path.as_path(),
                                                       "generated metadata path"_str));
                if (companion.role != ArtifactFileRole::Metadata || companion.publish) {
                    return Err(BuildProductError::Message(
                        "generated metadata must be a non-published metadata companion"_Str));
                }
            }
            if (companion.content_type.is_empty()) {
                return Err(BuildProductError::Message(
                    rstd::format("artifact companion '{}' has an empty content type",
                                 companion.path.as_path())));
            }
            if (companion.path.as_path() == artifact.primary.path.as_path()) {
                return Err(BuildProductError::Message(
                    rstd::format("artifact '{}' repeats its primary path as a companion",
                                 artifact.primary.path.as_path())));
            }
            for (const auto& prior : artifact.companions) {
                if (rstd::addressof(prior) == rstd::addressof(companion)) break;
                if (! companion.generated_path.as_path().is_empty() &&
                    prior.generated_path.as_path() == companion.generated_path.as_path()) {
                    return Err(BuildProductError::Message(
                        "artifact repeats a generated metadata path"_Str));
                }
                if (prior.path.as_path() == companion.path.as_path()) {
                    return Err(BuildProductError::Message(
                        rstd::format("artifact '{}' repeats companion path '{}'",
                                     lito::package::package_target_id_text(artifact.target),
                                     companion.path.as_path())));
                }
            }
        }
    }
    for (const auto& set : product.external_assets.sets) {
        for (const auto& entry : set.entries) {
            rstd_try(validate_normal_relative_path(entry.logical_path.as_path(),
                                                   "completed build external asset path"_str));
        }
    }
    return Ok(empty {});
}

auto validate_product_file_stamp(const Vec<BuildProductFileStamp>& stamps,
                                 ref<rstd::path::Path>             path,
                                 ref<str> context) -> BuildProductResult<empty> {
    auto metadata = rstd::fs::symlink_metadata(path);
    if (metadata.is_err()) {
        return Err(BuildProductError::Io("inspect completed build reference"_Str,
                                         PathBuf::from(path),
                                         rstd::move(metadata).unwrap_err()));
    }
    if (! metadata->is_file() || metadata->is_symlink()) {
        return Err(BuildProductError::Message(
            rstd::format("{} '{}' is not a regular non-symlink file", context, path)));
    }
    auto canonical = rstd::fs::canonicalize(path);
    if (canonical.is_err()) {
        return Err(BuildProductError::Io("resolve completed build reference"_Str,
                                         PathBuf::from(path),
                                         rstd::move(canonical).unwrap_err()));
    }
    const BuildProductFileStamp* stamp = nullptr;
    for (const auto& candidate : stamps) {
        if (candidate.path.as_path() != canonical->as_path()) continue;
        if (stamp != nullptr) {
            return Err(BuildProductError::Message(
                rstd::format("{} '{}' has duplicate file stamps", context, path)));
        }
        stamp = rstd::addressof(candidate);
    }
    if (stamp == nullptr) {
        return Err(
            BuildProductError::Message(rstd::format("{} '{}' has no file stamp", context, path)));
    }
    if (metadata->len() != stamp->size) {
        return Err(BuildProductError::Message(rstd::format(
            "{} '{}' size changed from {} to {}", context, path, stamp->size, metadata->len())));
    }
    auto modified = metadata->modified();
    if (modified.is_err()) {
        return Err(BuildProductError::Io("read completed build file modification time"_Str,
                                         PathBuf::from(path),
                                         rstd::move(modified).unwrap_err()));
    }
    auto timestamp = modified->as_unix_time();
    if (timestamp.seconds != stamp->modified_seconds ||
        timestamp.nanoseconds != stamp->modified_nanoseconds) {
        return Err(BuildProductError::Message(
            rstd::format("{} '{}' modified time changed from {}.{} to {}.{}",
                         context,
                         path,
                         stamp->modified_seconds,
                         stamp->modified_nanoseconds,
                         timestamp.seconds,
                         timestamp.nanoseconds)));
    }
    return Ok(empty {});
}

} // namespace lito

namespace lito
{

auto resolve_build_base_directory(ref<rstd::path::Path> project_root,
                                  ref<rstd::path::Path> requested,
                                  ref<str>              profile) -> PathBuf {
    return PathBuf::from(BuildDirectory::resolve(project_root, requested, profile).path());
}

auto begin_build_product_publication(ref<rstd::path::Path>                   project_root,
                                     ref<rstd::path::Path>                   requested,
                                     ref<str>                                profile,
                                     const lito::config::BuildTargetRequest& target)
    -> BuildProductResult<BuildProductPublication> {
    auto base    = resolve_build_base_directory(project_root, requested, profile);
    auto layout  = product_layout(base.as_path());
    auto parent  = layout.state.as_path().parent().unwrap();
    auto created = rstd::fs::create_dir_all(parent);
    if (created.is_err()) {
        return Err(BuildProductError::Io("create build product directory"_Str,
                                         PathBuf::from(parent),
                                         rstd::move(created).unwrap_err()));
    }
    auto canonical_base = rstd::fs::canonicalize(layout.base.as_path());
    if (canonical_base.is_err()) {
        return Err(BuildProductError::Io("resolve build product directory"_Str,
                                         PathBuf::from(layout.base.as_path()),
                                         rstd::move(canonical_base).unwrap_err()));
    }
    layout    = product_layout(canonical_base->as_path());
    auto lock = rstd_try(
        acquire_product_lock(layout.lock.as_path(), rstd::fs::FileLockMode::Exclusive, true));
    auto latest_state = Option<PathBuf> {};
    if (target.is_Android()) {
        auto state  = rstd_try(android_product_state(layout, target.as_Android().target));
        auto parent = state.as_path().parent().unwrap();
        auto made   = rstd::fs::create_dir_all(parent);
        if (made.is_err()) {
            return Err(BuildProductError::Io("create Android build product directory"_Str,
                                             PathBuf::from(parent),
                                             rstd::move(made).unwrap_err()));
        }
        latest_state = Some(rstd::exchange(layout.state, rstd::move(state)));
    }
    auto time       = rstd::time::SystemTime::now().as_unix_time();
    auto generation = rstd::format("{}-{}-{}", rstd::process::id(), time.seconds, time.nanoseconds);
    auto state      = JsonMap::make();
    state.insert("schema"_Str, Json::Number(rstd::json::Number::from_u64(BUILD_PRODUCT_SCHEMA)));
    state.insert("state"_Str, product_string("building"_str));
    state.insert("generation"_Str, product_string(generation.as_str()));
    auto document = Json::Object(rstd::move(state));
    rstd_try(write_product_state(layout.state.as_path(), document));
    if (latest_state.is_some()) rstd_try(write_product_state(latest_state->as_path(), document));
    return Ok(BuildProductPublication {
        .base_directory = rstd::move(layout.base),
        .state          = rstd::move(layout.state),
        .lock           = rstd::move(layout.lock),
        .generation     = rstd::move(generation),
        .latest_state   = rstd::move(latest_state),
    });
}

auto finalize_completed_build_product(CompletedBuildProduct result)
    -> BuildProductResult<CompletedBuildProduct> {
    auto base_directory = rstd::fs::canonicalize(result.base_directory.as_path());
    if (base_directory.is_err()) {
        return Err(BuildProductError::Io("resolve build product base directory"_Str,
                                         PathBuf::from(result.base_directory.as_path()),
                                         rstd::move(base_directory).unwrap_err()));
    }
    result.base_directory = rstd::move(base_directory).unwrap();
    auto build_directory  = rstd::fs::canonicalize(result.build_directory.as_path());
    if (build_directory.is_err()) {
        return Err(BuildProductError::Io("resolve completed build directory"_Str,
                                         PathBuf::from(result.build_directory.as_path()),
                                         rstd::move(build_directory).unwrap_err()));
    }
    result.build_directory = rstd::move(build_directory).unwrap();
    rstd_try(validate_product_layout(result));

    for (const auto& artifact : result.artifacts) {
        rstd_try(append_file_stamp(result,
                                   result.install_files,
                                   artifact.primary.path.as_path(),
                                   "completed build artifact"_str,
                                   BuildProductFileOwner::Build));
        for (const auto& file : artifact.companions) {
            rstd_try(append_file_stamp(result,
                                       result.install_files,
                                       file.path.as_path(),
                                       "completed build artifact companion"_str,
                                       BuildProductFileOwner::Build));
        }
        if (artifact.elf_link.is_some()) {
            for (const auto& input : artifact.elf_link->inputs) {
                auto resolved = rstd::fs::canonicalize(input.as_path());
                if (resolved.is_err()) {
                    return Err(BuildProductError::Io("resolve recorded ELF link input"_Str,
                                                     input.clone(),
                                                     rstd::move(resolved).unwrap_err()));
                }
                rstd_try(append_file_stamp(result,
                                           result.link_files,
                                           resolved->as_path(),
                                           "recorded ELF link input"_str,
                                           BuildProductFileOwner::External));
            }
        }
    }
    for (const auto& plugin : result.compiler_plugins) {
        rstd_try(append_file_stamp(result,
                                   result.install_files,
                                   plugin.support_archive.as_path(),
                                   "completed compiler plugin support archive"_str,
                                   BuildProductFileOwner::Build));
        rstd_try(append_file_stamp(result,
                                   result.install_files,
                                   plugin.plugin.as_path(),
                                   "completed compiler plugin shared object"_str,
                                   BuildProductFileOwner::Build));
    }
    for (const auto& provider : result.proc_macro_providers) {
        rstd_try(append_file_stamp(result,
                                   result.install_files,
                                   provider.archive.as_path(),
                                   "completed proc-macro provider archive"_str,
                                   BuildProductFileOwner::Build));
    }
    for (const auto& aggregate : result.proc_macro_aggregates) {
        rstd_try(append_file_stamp(result,
                                   result.install_files,
                                   aggregate.plugin.as_path(),
                                   "completed proc-macro aggregate plugin"_str,
                                   BuildProductFileOwner::Build));
    }
    for (const auto& runtime : result.target_runtimes) {
        rstd_try(append_file_stamp(result,
                                   result.install_files,
                                   runtime.path.as_path(),
                                   "completed build target runtime"_str,
                                   BuildProductFileOwner::External));
    }
    for (const auto& set : result.external_assets.sets) {
        if (set.disposition == ExternalAssetDisposition::Provided) continue;
        for (const auto& entry : set.entries) {
            rstd_try(append_file_stamp(result,
                                       result.install_files,
                                       entry.source.as_path(),
                                       "completed build external asset"_str,
                                       BuildProductFileOwner::Build));
        }
    }
    return Ok(rstd::move(result));
}

auto complete_build_product_publication(const BuildProductPublication& publication,
                                        const CompletedBuildProduct&   product)
    -> BuildProductResult<empty> {
    auto lock = rstd_try(
        acquire_product_lock(publication.lock.as_path(), rstd::fs::FileLockMode::Exclusive, true));
    auto current    = rstd_try(read_product_state(publication.state.as_path()));
    auto generation = rstd_try(state_generation(current, "building"_str));
    if (generation != publication.generation.as_str()) {
        return Err(BuildProductError::Message(
            rstd::format("build product generation '{}' was superseded by '{}'",
                         publication.generation.as_str(),
                         generation.as_str())));
    }
    if (product.base_directory.as_path() != publication.base_directory.as_path()) {
        return Err(BuildProductError::Message(
            rstd::format("completed build base directory '{}' does not match publication base '{}'",
                         product.base_directory.as_path(),
                         publication.base_directory.as_path())));
    }
    auto state = JsonMap::make();
    state.insert("schema"_Str, Json::Number(rstd::json::Number::from_u64(BUILD_PRODUCT_SCHEMA)));
    state.insert("state"_Str, product_string("complete"_str));
    state.insert("generation"_Str, product_string(generation.as_str()));
    state.insert("product"_Str, rstd_try(product_json(product)));
    auto document = Json::Object(rstd::move(state));
    rstd_try(write_product_state(publication.state.as_path(), document));
    if (publication.latest_state.is_some()) {
        auto latest = rstd_try(read_product_state(publication.latest_state->as_path()));
        auto latest_generation =
            rstd_try(product_required_string(latest, "generation"_str, "build product state"_str));
        if (latest_generation == generation.as_str()) {
            rstd_try(write_product_state(publication.latest_state->as_path(), document));
        }
    }
    return Ok(empty {});
}

auto load_completed_build_product(ref<rstd::path::Path>                   project_root,
                                  ref<rstd::path::Path>                   requested,
                                  ref<str>                                profile,
                                  const lito::config::BuildTargetRequest& target)
    -> BuildProductResult<CompletedBuildProduct> {
    auto base           = resolve_build_base_directory(project_root, requested, profile);
    auto canonical_base = rstd::fs::canonicalize(base.as_path());
    if (canonical_base.is_err()) {
        return Err(BuildProductError::Io("resolve build product directory"_Str,
                                         PathBuf::from(base.as_path()),
                                         rstd::move(canonical_base).unwrap_err()));
    }
    base        = rstd::move(canonical_base).unwrap();
    auto layout = product_layout(base.as_path());
    auto lock   = rstd_try(
        acquire_product_lock(layout.lock.as_path(), rstd::fs::FileLockMode::Shared, false));
    if (target.is_Android()) {
        auto path     = rstd_try(android_product_state(layout, target.as_Android().target));
        auto metadata = rstd::fs::symlink_metadata(path.as_path());
        if (metadata.is_ok()) {
            layout.state = rstd::move(path);
        } else {
            auto error = rstd::move(metadata).unwrap_err();
            if (error.kind() != rstd::io::ErrorKind { rstd::io::ErrorKind::NotFound }) {
                return Err(BuildProductError::Io(
                    "inspect Android build product"_Str, rstd::move(path), rstd::move(error)));
            }
        }
    }
    auto state = rstd_try(read_product_state(layout.state.as_path()));
    auto state_text =
        rstd_try(product_required_string(state, "state"_str, "build product state"_str));
    if (state_text == "building"_str) {
        rstd_try(state_generation(state, "building"_str));
        return Err(BuildProductError::Message(rstd::format(
            "build directory '{}' does not contain a completed build", base.as_path())));
    }
    auto generation    = rstd_try(state_generation(state, "complete"_str));
    auto product_value = rstd_try(product_member(state, "product"_str, "build product state"_str));
    auto product       = rstd_try(parse_product(*product_value, base.as_path()));
    product.generation = rstd::move(generation);
    if (product.build_directory.as_path().strip_prefix(base.as_path()).is_none()) {
        return Err(BuildProductError::Message(
            rstd::format("completed build directory '{}' is outside requested build directory '{}'",
                         product.build_directory.as_path(),
                         base.as_path())));
    }
    return Ok(rstd::move(product));
}

auto validate_completed_build_product(const CompletedBuildProduct& product,
                                      const BuildRequest&          request,
                                      ref<str>                     profile,
                                      ref<str> target) -> BuildProductResult<empty> {
    if (product.profile != profile) {
        return Err(BuildProductError::Message(rstd::format(
            "completed build profile is '{}', requested '{}'", product.profile.as_str(), profile)));
    }
    if (product.target != target) {
        return Err(BuildProductError::Message(rstd::format(
            "completed build target is '{}', requested '{}'", product.target.as_str(), target)));
    }
    if (request.configuration.target.is_Default()) {
        if (product.target_kind != "default"_str) {
            return Err(BuildProductError::Message(
                rstd::format("completed build target kind is '{}', requested 'default'",
                             product.target_kind.as_str())));
        }
    } else {
        const auto& android = request.configuration.target.as_Android().target;
        if (product.target_kind != "android"_str || product.android_abi != android.abi.as_str() ||
            product.android_minimum_api != android.minimum_api) {
            return Err(BuildProductError::Message(
                rstd::format("completed Android target is '{}', API {}; requested '{}', API {}",
                             product.android_abi.as_str(),
                             product.android_minimum_api,
                             android.abi.as_str(),
                             android.minimum_api)));
        }
    }
    return Ok(empty {});
}

auto validate_completed_build_product_file(const CompletedBuildProduct& product,
                                           ref<rstd::path::Path>        path,
                                           ref<str> context) -> BuildProductResult<empty> {
    return validate_product_file_stamp(product.install_files, path, context);
}

auto record_install_variant_file(CompletedBuildProduct& product, ref<rstd::path::Path> output)
    -> BuildProductResult<empty> {
    return append_file_stamp(product,
                             product.install_files,
                             output,
                             "ELF install variant"_str,
                             BuildProductFileOwner::Build);
}

auto validate_recorded_elf_link_inputs(const CompletedBuildProduct& product,
                                       const RecordedElfLink& link) -> BuildProductResult<empty> {
    for (const auto& input : link.inputs) {
        auto resolved = rstd::fs::canonicalize(input.as_path());
        if (resolved.is_err()) {
            return Err(BuildProductError::Io("resolve recorded ELF link input"_Str,
                                             input.clone(),
                                             rstd::move(resolved).unwrap_err()));
        }
        rstd_try(validate_product_file_stamp(
            product.link_files, resolved->as_path(), "recorded ELF link input"_str));
    }
    return Ok(empty {});
}

} // namespace lito
