module;
#include <rstd/macro.hpp>

export module lito.pack:inspection_protocol;

import rstd;
import rstd.json;
import lito.core;
import :registry.archive;

using namespace rstd::prelude;
using namespace rstd::literals;

export namespace lito::registry
{

inline constexpr auto REGISTRY_INSPECTION_PROTOCOL       = "lito.registry.inspect.v7"_str;
inline constexpr auto REGISTRY_INSPECTION_REQUEST_SCHEMA = "lito.registry.inspect-request.v7"_str;
inline constexpr auto REGISTRY_INSPECTION_CANDIDATE_SCHEMA =
    "lito.registry.verified-publish-candidate.v7"_str;
inline constexpr auto REGISTRY_INSPECTION_FAILURE_SCHEMA =
    "lito.registry.package-check-failure.v7"_str;
inline constexpr auto REGISTRY_INSPECTOR_RECEIPT = "lito.registry.inspector-receipt.v7"_str;

struct RegistryInspectionProtocolError {
    String                  message;
    Option<licrypto::Error> crypto;
};

template<typename T>
using RegistryInspectionProtocolResult = Result<T, RegistryInspectionProtocolError>;

struct RegistryInspectionRequest {
    RegistryPackageId      package;
    SemanticVersion        version;
    RegistryPackageArchive archive;
    RegistryArchiveLimits  limits;
    u64                    maximum_blob_size {};
};

struct VerifiedRegistryPackageDescriptor {
    RegistryPackageId                         package;
    SemanticVersion                           version;
    RegistryPackageArchive                    archive;
    Vec<RegistryDependencyProjection>         dependencies;
    RegistryPackageMetadata                   metadata;
    RegistryAttributePrefix                   attribute_prefix;
    Vec<RegistryExternalDependencyProjection> externals;
    usize                                     file_count {};
    u64                                       unpacked_size {};
};

auto registry_inspector_capabilities_json() -> String;
auto parse_registry_inspection_request(slice<u8> input)
    -> RegistryInspectionProtocolResult<RegistryInspectionRequest>;
auto parse_verified_publish_candidate(slice<u8> input)
    -> RegistryInspectionProtocolResult<VerifiedRegistryPackageDescriptor>;
auto serialize_verified_publish_candidate(const InspectedRegistryArchive& inspected) -> String;
auto serialize_registry_inspection_failure(const RegistryArtifactError& error) -> String;

} // namespace lito::registry

namespace
{

using namespace lito::registry;
using Json    = rstd::json::Value;
using JsonMap = rstd::json::Map;

auto object(const Json& value, ref<str> context) -> RegistryInspectionProtocolResult<ref<JsonMap>> {
    auto result = value.as_object();
    if (result.is_none()) {
        return Err(RegistryInspectionProtocolError {
            .message = rstd::format("{} must be an object", context) });
    }
    return Ok(*result);
}

auto known_field(ref<str> field, initializer_list<ref<str>> allowed) noexcept -> bool {
    return rstd::iter::from_slice(
               slice<ref<str>>::from_raw_parts(allowed.begin(), usize(allowed.size())))
        .any([&](auto candidate) {
            return field == (*candidate);
        });
}

auto reject_unknown(const Json& value, ref<str> context, initializer_list<ref<str>> allowed)
    -> RegistryInspectionProtocolResult<empty> {
    auto members = rstd_try(object(value, context));
    auto keys    = members->keys();
    for (auto key : keys) {
        if (! known_field((*key).as_str(), allowed)) {
            return Err(RegistryInspectionProtocolError {
                .message =
                    rstd::format("{} contains unknown field '{}'", context, (*key).as_str()) });
        }
    }
    return Ok(empty {});
}

auto member(const Json& value, ref<str> key, ref<str> context)
    -> RegistryInspectionProtocolResult<ref<Json>> {
    auto members = rstd_try(object(value, context));
    auto result  = members->get(key);
    if (result.is_none()) {
        return Err(RegistryInspectionProtocolError {
            .message = rstd::format("{} is missing '{}'", context, key) });
    }
    return Ok(*result);
}

auto string_member(const Json& value, ref<str> key, ref<str> context)
    -> RegistryInspectionProtocolResult<ref<str>> {
    auto result = rstd_try(member(value, key, context));
    auto text   = result->as_str();
    if (text.is_none()) {
        return Err(RegistryInspectionProtocolError {
            .message = rstd::format("{}.{} must be a string", context, key) });
    }
    return Ok(*text);
}

auto optional_string_member(const Json& value, ref<str> key, ref<str> context)
    -> RegistryInspectionProtocolResult<Option<String>> {
    auto members = rstd_try(object(value, context));
    auto result  = members->get(key);
    if (result.is_none()) return Ok(None());
    auto text = (**result).as_str();
    if (text.is_none()) {
        return Err(RegistryInspectionProtocolError {
            .message = rstd::format("{}.{} must be a string", context, key) });
    }
    return Ok(Some(String::make(*text)));
}

auto bool_member(const Json& value, ref<str> key, ref<str> context)
    -> RegistryInspectionProtocolResult<bool> {
    auto result  = rstd_try(member(value, key, context));
    auto boolean = result->as_bool();
    if (boolean.is_none()) {
        return Err(RegistryInspectionProtocolError {
            .message = rstd::format("{}.{} must be a boolean", context, key) });
    }
    return Ok(*boolean);
}

template<typename T>
auto parse_registry_value(RegistryValueResult<T> result, ref<str> context)
    -> RegistryInspectionProtocolResult<T> {
    if (result.is_ok()) return Ok(rstd::move(result).unwrap());
    return Err(RegistryInspectionProtocolError {
        .message = rstd::format("{}: {}", context, rstd::move(result).unwrap_err()) });
}

auto parse_limit(const Json& value, ref<str> key) -> RegistryInspectionProtocolResult<u64> {
    auto text   = rstd_try(string_member(value, key, "request.limits"_str));
    auto parsed = RegistryBlobSize::parse(text);
    if (parsed.is_err()) {
        return Err(RegistryInspectionProtocolError {
            .message = rstd::format("request.limits.{} must be a canonical unsigned decimal string",
                                    key) });
    }
    return Ok(parsed->value());
}

auto string_json(ref<str> value) -> Json {
    return Json::String(String::make(value));
}

auto dependency_kind_text(RegistryDependencyKind kind) noexcept -> ref<str> {
    switch (kind) {
    case RegistryDependencyKind::Normal: return "normal"_str;
    case RegistryDependencyKind::Development: return "development"_str;
    case RegistryDependencyKind::Runtime: return "runtime"_str;
    }
    rstd::unreachable();
}

auto dependency_usage_json(lito::dependency::DependencyUsage usage) -> Json {
    auto result = rstd::json::Array::make();
    if (usage.uses_compile()) result.push(string_json("compile"_str));
    if (usage.uses_link()) result.push(string_json("link"_str));
    if (usage.uses_runtime()) result.push(string_json("runtime"_str));
    if (usage.uses_tool()) result.push(string_json("tool"_str));
    return Json::Array(rstd::move(result));
}

auto failure_code_text(RegistryArtifactFailureCode code) noexcept -> ref<str> {
    switch (code) {
    case RegistryArtifactFailureCode::PackageInvalid: return "package_invalid"_str;
    case RegistryArtifactFailureCode::ExternalInputsNotAllowed:
        return "external_inputs_not_allowed"_str;
    }
    rstd::unreachable();
}

auto dependency_kind(ref<str> value, ref<str> context)
    -> RegistryInspectionProtocolResult<RegistryDependencyKind> {
    if (value == "normal"_str) return Ok(RegistryDependencyKind::Normal);
    if (value == "development"_str) return Ok(RegistryDependencyKind::Development);
    if (value == "runtime"_str) return Ok(RegistryDependencyKind::Runtime);
    return Err(RegistryInspectionProtocolError {
        .message = rstd::format("{}.kind is unsupported", context) });
}

auto dependency_usage(const Json& value, ref<str> context)
    -> RegistryInspectionProtocolResult<lito::dependency::DependencyUsage> {
    auto array = value.as_array();
    if (array.is_none()) {
        return Err(RegistryInspectionProtocolError {
            .message = rstd::format("{} must be an array", context) });
    }
    auto compile = false;
    auto link    = false;
    auto runtime = false;
    auto tool    = false;
    for (usize index {}; index < (*array)->len(); ++index) {
        auto text = (**array)[index].as_str();
        if (text.is_none()) {
            return Err(RegistryInspectionProtocolError {
                .message = rstd::format("{}[{}] must be a string", context, index) });
        }
        auto* selected = &compile;
        if (*text == "link"_str)
            selected = &link;
        else if (*text == "runtime"_str)
            selected = &runtime;
        else if (*text == "tool"_str)
            selected = &tool;
        else if (*text != "compile"_str)
            return Err(RegistryInspectionProtocolError {
                .message = rstd::format("{}[{}] is unsupported", context, index) });
        if (*selected) {
            return Err(RegistryInspectionProtocolError {
                .message = rstd::format("{} repeats '{}'", context, *text) });
        }
        *selected = true;
    }
    auto result = lito::dependency::DependencyUsage::from_facets(compile, link, runtime, tool);
    if (result.is_none()) {
        return Err(RegistryInspectionProtocolError {
            .message = rstd::format("{} is empty or mixes incompatible lifecycles", context) });
    }
    return Ok(*result);
}

auto canonical_size(const Json& value, ref<str> field, ref<str> context)
    -> RegistryInspectionProtocolResult<u64> {
    auto text   = rstd_try(string_member(value, field, context));
    auto parsed = RegistryBlobSize::parse(text);
    if (parsed.is_err()) {
        return Err(RegistryInspectionProtocolError {
            .message = rstd::format(
                "{}.{} must be a canonical unsigned decimal string", context, field) });
    }
    return Ok(parsed->value());
}

auto parse_dependency(const Json& value, usize index)
    -> RegistryInspectionProtocolResult<RegistryDependencyProjection> {
    auto context = rstd::format("candidate.dependencies[{}]", index);
    rstd_try(reject_unknown(value,
                            context.as_str(),
                            { "alias"_str,
                              "registry"_str,
                              "package"_str,
                              "requirement"_str,
                              "kind"_str,
                              "pub"_str,
                              "usage"_str,
                              "features"_str,
                              "default_features"_str }));
    auto registry = rstd_try(parse_registry_value(
        RegistryId::parse(rstd_try(string_member(value, "registry"_str, context.as_str()))),
        context.as_str()));
    auto package  = rstd_try(parse_registry_value(
        RegistryPackageName::parse(rstd_try(string_member(value, "package"_str, context.as_str()))),
        context.as_str()));
    auto requirement =
        rstd_try(parse_registry_value(VersionRequirement::parse(rstd_try(string_member(
                                          value, "requirement"_str, context.as_str()))),
                                      context.as_str()));
    auto features_value = rstd_try(member(value, "features"_str, context.as_str()));
    auto features_array = features_value->as_array();
    if (features_array.is_none()) {
        return Err(RegistryInspectionProtocolError {
            .message = rstd::format("{}.features must be an array", context.as_str()) });
    }
    auto features = Vec<String>::with_capacity((*features_array)->len());
    for (usize feature_index {}; feature_index < (*features_array)->len(); ++feature_index) {
        auto feature = (**features_array)[feature_index].as_str();
        if (feature.is_none()) {
            return Err(RegistryInspectionProtocolError {
                .message = rstd::format(
                    "{}.features[{}] must be a string", context.as_str(), feature_index) });
        }
        features.push(String::make(*feature));
    }
    auto kind  = rstd_try(dependency_kind(
        rstd_try(string_member(value, "kind"_str, context.as_str())), context.as_str()));
    auto usage = rstd_try(dependency_usage(*rstd_try(member(value, "usage"_str, context.as_str())),
                                           rstd::format("{}.usage", context.as_str()).as_str()));
    auto is_public = rstd_try(bool_member(value, "pub"_str, context.as_str()));
    if (usage.uses_runtime() != (kind == RegistryDependencyKind::Runtime)) {
        return Err(RegistryInspectionProtocolError {
            .message =
                rstd::format("{}.kind and usage do not describe the same lifecycle", context) });
    }
    if (kind != RegistryDependencyKind::Normal && is_public) {
        return Err(RegistryInspectionProtocolError {
            .message = rstd::format("{}.pub cannot be true for development or runtime dependencies",
                                    context) });
    }
    if (usage.uses_tool() && ! usage.uses_library() && is_public) {
        return Err(RegistryInspectionProtocolError {
            .message = rstd::format("{}.pub cannot be true for tool dependencies", context) });
    }
    return Ok(RegistryDependencyProjection {
        .alias = String::make(rstd_try(string_member(value, "alias"_str, context.as_str()))),
        .package =
            RegistryPackageId {
                .registry = rstd::move(registry),
                .name     = rstd::move(package),
            },
        .requirement = rstd::move(requirement),
        .kind        = kind,
        .consumption =
            lito::dependency::DependencyConsumption { .usage = usage, .is_public = is_public },
        .features         = rstd::move(features),
        .default_features = rstd_try(bool_member(value, "default_features"_str, context.as_str())),
    });
}

auto dependency_json(const RegistryDependencyProjection& dependency) -> Json {
    auto features = rstd::json::Array::make();
    for (const auto& feature : dependency.features) features.push(string_json(feature.as_str()));
    auto value = JsonMap::make();
    value.insert("alias"_Str, string_json(dependency.alias.as_str()));
    value.insert("registry"_Str, string_json(dependency.package.registry.as_str()));
    value.insert("package"_Str, string_json(dependency.package.name.as_str()));
    value.insert("requirement"_Str, string_json(dependency.requirement.text()));
    value.insert("kind"_Str, string_json(dependency_kind_text(dependency.kind)));
    value.insert("pub"_Str, Json::Bool(dependency.consumption.is_public));
    value.insert("usage"_Str, dependency_usage_json(dependency.consumption.usage));
    value.insert("features"_Str, Json::Array(rstd::move(features)));
    value.insert("default_features"_Str, Json::Bool(dependency.default_features));
    return Json::Object(rstd::move(value));
}

auto parse_candidate_metadata(const Json& value)
    -> RegistryInspectionProtocolResult<RegistryPackageMetadata> {
    rstd_try(reject_unknown(value,
                            "candidate.metadata"_str,
                            { "authors"_str,
                              "license"_str,
                              "description"_str,
                              "repository"_str,
                              "documentation"_str,
                              "readme"_str }));
    auto authors_value = rstd_try(member(value, "authors"_str, "candidate.metadata"_str));
    auto authors_array = authors_value->as_array();
    if (authors_array.is_none()) {
        return Err(RegistryInspectionProtocolError {
            .message = "candidate.metadata.authors must be an array"_Str });
    }
    auto authors = Vec<String>::with_capacity((*authors_array)->len());
    for (usize index {}; index < (*authors_array)->len(); ++index) {
        auto author = (**authors_array)[index].as_str();
        if (author.is_none()) {
            return Err(RegistryInspectionProtocolError {
                .message =
                    rstd::format("candidate.metadata.authors[{}] must be a string", index) });
        }
        authors.push(String::make(*author));
    }

    auto metadata_object = rstd_try(object(value, "candidate.metadata"_str));
    auto readme_value    = metadata_object->get("readme"_str);
    auto readme          = Option<RegistryReadmeMetadata> {};
    if (readme_value.is_some()) {
        rstd_try(reject_unknown(**readme_value,
                                "candidate.metadata.readme"_str,
                                { "file"_str, "contents"_str, "sha256"_str, "size"_str }));
        auto path =
            rstd_try(string_member(**readme_value, "file"_str, "candidate.metadata.readme"_str));
        auto source_path = lito::source::SourcePath::parse(path);
        if (source_path.is_err()) {
            return Err(RegistryInspectionProtocolError {
                .message = rstd::format("candidate.metadata.readme.file is invalid: {}",
                                        source_path.unwrap_err()) });
        }
        auto contents = rstd_try(
            string_member(**readme_value, "contents"_str, "candidate.metadata.readme"_str));
        auto size =
            rstd_try(canonical_size(**readme_value, "size"_str, "candidate.metadata.readme"_str));
        if (size != as_cast<u64>(contents.len())) {
            return Err(RegistryInspectionProtocolError {
                .message = "candidate.metadata.readme.size does not match contents"_Str });
        }
        auto checksum = rstd_try(parse_registry_value(
            PackageChecksum::parse(rstd_try(
                string_member(**readme_value, "sha256"_str, "candidate.metadata.readme"_str))),
            "candidate.metadata.readme.sha256"_str));
        auto actual = rstd_try(licrypto::sha256_digest(contents).map_err([](licrypto::Error error) {
            return RegistryInspectionProtocolError { .message =
                                                         rstd::format("SHA-256 failed: {}", error),
                                                     .crypto = Some(rstd::move(error)) };
        }));
        if (! (checksum.digest() == actual)) {
            return Err(RegistryInspectionProtocolError {
                .message = "candidate.metadata.readme.checksum does not match contents"_Str });
        }
        readme = Some(RegistryReadmeMetadata {
            .path     = String::make(path),
            .contents = String::make(contents),
            .checksum = rstd::move(actual),
            .size     = size,
        });
    }
    return Ok(RegistryPackageMetadata {
        .authors = rstd::move(authors),
        .license = rstd_try(optional_string_member(value, "license"_str, "candidate.metadata"_str)),
        .description =
            rstd_try(optional_string_member(value, "description"_str, "candidate.metadata"_str)),
        .repository =
            rstd_try(optional_string_member(value, "repository"_str, "candidate.metadata"_str)),
        .documentation =
            rstd_try(optional_string_member(value, "documentation"_str, "candidate.metadata"_str)),
        .readme = rstd::move(readme),
    });
}

auto parse_attribute_names(const Json& value, ref<str> key, const auto& valid)
    -> RegistryInspectionProtocolResult<Vec<String>> {
    auto array = value.as_array();
    if (array.is_none()) {
        return Err(RegistryInspectionProtocolError {
            .message = rstd::format("candidate.attribute_prefix.{} must be an array", key) });
    }
    auto result = Vec<String>::with_capacity((*array)->len());
    for (usize index {}; index < (*array)->len(); ++index) {
        auto name = (**array)[index].as_str();
        if (name.is_none() || ! valid(*name)) {
            return Err(RegistryInspectionProtocolError {
                .message =
                    rstd::format("candidate.attribute_prefix.{}[{}] is invalid", key, index) });
        }
        auto entry = String::make(*name);
        if (index != usize {} && ! (result[index - usize(1)] < entry)) {
            return Err(RegistryInspectionProtocolError {
                .message =
                    rstd::format("candidate.attribute_prefix.{} must be strictly sorted", key) });
        }
        result.push(rstd::move(entry));
    }
    return Ok(rstd::move(result));
}

auto parse_candidate_attribute_prefix(const Json& value, const RegistryPackageName& package)
    -> RegistryInspectionProtocolResult<RegistryAttributePrefix> {
    constexpr auto context = "candidate.attribute_prefix"_str;
    rstd_try(reject_unknown(value, context, { "allow"_str, "attributes"_str }));
    auto allow  = rstd_try(member(value, "allow"_str, context));
    auto prefix = RegistryAttributePrefix {};
    if (! allow->is_null()) {
        if (! lito::manifest::package_attribute_scope_is_valid(package.as_str())) {
            return Err(RegistryInspectionProtocolError {
                .message = "candidate.package cannot be an attribute scope"_Str });
        }
        prefix.allow = Some(rstd_try(parse_attribute_names(*allow, "allow"_str, [&](ref<str> name) {
            return name != package.as_str() && RegistryPackageName::parse(name).is_ok();
        })));
    }
    auto attributes = rstd_try(member(value, "attributes"_str, context));
    prefix.attributes =
        rstd_try(parse_attribute_names(*attributes, "attributes"_str, [](ref<str> name) {
            auto parts = name.split_once("::"_str);
            return parts.is_some() && RegistryPackageName::parse(parts->get<0>()).is_ok() &&
                   lito::manifest::package_attribute_scope_is_valid(parts->get<0>()) &&
                   lito::manifest::plugin_attribute_identifier_is_valid(parts->get<1>());
        }));
    return Ok(rstd::move(prefix));
}

auto candidate_attribute_prefix_json(const RegistryAttributePrefix& prefix) -> Json {
    const auto names = [](const Vec<String>& values) {
        auto result = rstd::json::Array::with_capacity(values.len());
        for (const auto& value : values) result.push(string_json(value.as_str()));
        return Json::Array(rstd::move(result));
    };
    auto object = JsonMap::make();
    object.insert("allow"_Str, prefix.allow.is_some() ? names(*prefix.allow) : Json::Null());
    object.insert("attributes"_Str, names(prefix.attributes));
    return Json::Object(rstd::move(object));
}

auto candidate_metadata_json(const RegistryPackageMetadata& metadata) -> Json {
    auto authors = rstd::json::Array::make();
    for (const auto& author : metadata.authors) authors.push(string_json(author.as_str()));
    auto value = JsonMap::make();
    value.insert("authors"_Str, Json::Array(rstd::move(authors)));
    const auto insert_optional = [&](ref<str> key, const Option<String>& item) {
        if (item.is_some()) value.insert(String::make(key), string_json(item->as_str()));
    };
    insert_optional("license"_str, metadata.license);
    insert_optional("description"_str, metadata.description);
    insert_optional("repository"_str, metadata.repository);
    insert_optional("documentation"_str, metadata.documentation);
    if (metadata.readme.is_some()) {
        auto readme = JsonMap::make();
        readme.insert("file"_Str, string_json(metadata.readme->path.as_str()));
        readme.insert("contents"_Str, string_json(metadata.readme->contents.as_str()));
        readme.insert("sha256"_Str, string_json(metadata.readme->checksum.to_hex().as_str()));
        readme.insert("size"_Str, string_json(rstd::format("{}", metadata.readme->size).as_str()));
        value.insert("readme"_Str, Json::Object(rstd::move(readme)));
    }
    return Json::Object(rstd::move(value));
}

} // namespace

auto lito::registry::registry_inspector_capabilities_json() -> String {
    auto protocols = rstd::json::Array::make();
    protocols.push(string_json(REGISTRY_INSPECTION_PROTOCOL));
    auto formats = rstd::json::Array::make();
    formats.push(string_json(RegistryArchiveFormat::TAR_ZSTD_V1));
    auto root = JsonMap::make();
    root.insert("schema"_Str, string_json("lito.registry.inspector-capabilities.v7"_str));
    root.insert("protocols"_Str, Json::Array(rstd::move(protocols)));
    root.insert("archive_formats"_Str, Json::Array(rstd::move(formats)));
    return rstd::json::to_string(Json::Object(rstd::move(root)));
}

auto lito::registry::parse_registry_inspection_request(slice<u8> input)
    -> RegistryInspectionProtocolResult<RegistryInspectionRequest> {
    auto parsed =
        rstd::json::from_slice(input, rstd::json::ParseOptions { .reject_duplicate_keys = true });
    if (parsed.is_err()) {
        return Err(RegistryInspectionProtocolError {
            .message = rstd::format("inspection request is not strict JSON: {}",
                                    rstd::move(parsed).unwrap_err()) });
    }
    auto& root = *parsed;
    rstd_try(reject_unknown(root,
                            "request"_str,
                            { "schema"_str,
                              "protocol"_str,
                              "registry"_str,
                              "package"_str,
                              "version"_str,
                              "archive"_str,
                              "limits"_str }));
    if (rstd_try(string_member(root, "schema"_str, "request"_str)) !=
        REGISTRY_INSPECTION_REQUEST_SCHEMA) {
        return Err(RegistryInspectionProtocolError {
            .message = "inspection request schema is unsupported"_Str });
    }
    if (rstd_try(string_member(root, "protocol"_str, "request"_str)) !=
        REGISTRY_INSPECTION_PROTOCOL) {
        return Err(RegistryInspectionProtocolError {
            .message = "inspection protocol is unsupported"_Str });
    }
    auto registry     = rstd_try(parse_registry_value(
        RegistryId::parse(rstd_try(string_member(root, "registry"_str, "request"_str))),
        "request.registry"_str));
    auto package_name = rstd_try(parse_registry_value(
        RegistryPackageName::parse(rstd_try(string_member(root, "package"_str, "request"_str))),
        "request.package"_str));
    auto version      = rstd_try(parse_registry_value(
        SemanticVersion::parse(rstd_try(string_member(root, "version"_str, "request"_str))),
        "request.version"_str));

    auto archive = rstd_try(member(root, "archive"_str, "request"_str));
    rstd_try(reject_unknown(
        *archive, "request.archive"_str, { "checksum"_str, "size"_str, "format"_str }));
    auto checksum =
        rstd_try(parse_registry_value(PackageChecksum::parse(rstd_try(string_member(
                                          *archive, "checksum"_str, "request.archive"_str))),
                                      "request.archive.checksum"_str));
    auto archive_size =
        rstd_try(parse_registry_value(RegistryBlobSize::parse(rstd_try(string_member(
                                          *archive, "size"_str, "request.archive"_str))),
                                      "request.archive.size"_str));
    auto archive_format =
        rstd_try(parse_registry_value(RegistryArchiveFormat::parse(rstd_try(string_member(
                                          *archive, "format"_str, "request.archive"_str))),
                                      "request.archive.format"_str));

    auto limits = rstd_try(member(root, "limits"_str, "request"_str));
    rstd_try(reject_unknown(*limits,
                            "request.limits"_str,
                            { "maximum_blob_size"_str,
                              "maximum_unpacked_size"_str,
                              "maximum_file_size"_str,
                              "maximum_entries"_str }));
    auto maximum_blob_size     = rstd_try(parse_limit(*limits, "maximum_blob_size"_str));
    auto maximum_unpacked_size = rstd_try(parse_limit(*limits, "maximum_unpacked_size"_str));
    auto maximum_file_size     = rstd_try(parse_limit(*limits, "maximum_file_size"_str));
    auto maximum_entries       = rstd_try(parse_limit(*limits, "maximum_entries"_str));
    if (maximum_entries > as_cast<u64>(usize::MAX)) {
        return Err(RegistryInspectionProtocolError {
            .message = "request.limits.maximum_entries exceeds this inspector's range"_Str });
    }
    if (archive_size.value() > maximum_blob_size) {
        return Err(RegistryInspectionProtocolError {
            .message = "request blob exceeds the configured compressed size limit"_Str });
    }
    return Ok(RegistryInspectionRequest {
        .package =
            RegistryPackageId {
                .registry = rstd::move(registry),
                .name     = rstd::move(package_name),
            },
        .version = rstd::move(version),
        .archive =
            RegistryPackageArchive {
                .checksum = rstd::move(checksum),
                .size     = rstd::move(archive_size),
                .format   = rstd::move(archive_format),
            },
        .limits =
            RegistryArchiveLimits {
                .maximum_unpacked_size = maximum_unpacked_size,
                .maximum_file_size     = maximum_file_size,
                .maximum_entries       = usize(maximum_entries.to_primitive()),
            },
        .maximum_blob_size = maximum_blob_size,
    });
}

auto lito::registry::parse_verified_publish_candidate(slice<u8> input)
    -> RegistryInspectionProtocolResult<VerifiedRegistryPackageDescriptor> {
    auto parsed =
        rstd::json::from_slice(input, rstd::json::ParseOptions { .reject_duplicate_keys = true });
    if (parsed.is_err()) {
        return Err(RegistryInspectionProtocolError {
            .message = rstd::format("verified candidate is not strict JSON: {}",
                                    rstd::move(parsed).unwrap_err()) });
    }
    auto& root = *parsed;
    rstd_try(reject_unknown(root,
                            "candidate"_str,
                            { "schema"_str,
                              "protocol"_str,
                              "registry"_str,
                              "package"_str,
                              "version"_str,
                              "archive"_str,
                              "dependencies"_str,
                              "metadata"_str,
                              "attribute_prefix"_str,
                              "externals"_str,
                              "file_count"_str,
                              "unpacked_size"_str,
                              "receipt"_str }));
    if (rstd_try(string_member(root, "schema"_str, "candidate"_str)) !=
            REGISTRY_INSPECTION_CANDIDATE_SCHEMA ||
        rstd_try(string_member(root, "protocol"_str, "candidate"_str)) !=
            REGISTRY_INSPECTION_PROTOCOL ||
        rstd_try(string_member(root, "receipt"_str, "candidate"_str)) !=
            REGISTRY_INSPECTOR_RECEIPT) {
        return Err(RegistryInspectionProtocolError {
            .message = "verified candidate protocol identity is unsupported"_Str });
    }
    auto registry = rstd_try(parse_registry_value(
        RegistryId::parse(rstd_try(string_member(root, "registry"_str, "candidate"_str))),
        "candidate.registry"_str));
    auto package  = rstd_try(parse_registry_value(
        RegistryPackageName::parse(rstd_try(string_member(root, "package"_str, "candidate"_str))),
        "candidate.package"_str));
    auto version  = rstd_try(parse_registry_value(
        SemanticVersion::parse(rstd_try(string_member(root, "version"_str, "candidate"_str))),
        "candidate.version"_str));
    auto archive  = rstd_try(member(root, "archive"_str, "candidate"_str));
    rstd_try(reject_unknown(
        *archive, "candidate.archive"_str, { "checksum"_str, "size"_str, "format"_str }));
    auto checksum =
        rstd_try(parse_registry_value(PackageChecksum::parse(rstd_try(string_member(
                                          *archive, "checksum"_str, "candidate.archive"_str))),
                                      "candidate.archive.checksum"_str));
    auto size = rstd_try(parse_registry_value(RegistryBlobSize::parse(rstd_try(string_member(
                                                  *archive, "size"_str, "candidate.archive"_str))),
                                              "candidate.archive.size"_str));
    auto format =
        rstd_try(parse_registry_value(RegistryArchiveFormat::parse(rstd_try(string_member(
                                          *archive, "format"_str, "candidate.archive"_str))),
                                      "candidate.archive.format"_str));
    auto dependencies_value = rstd_try(member(root, "dependencies"_str, "candidate"_str));
    auto dependencies_array = dependencies_value->as_array();
    if (dependencies_array.is_none()) {
        return Err(RegistryInspectionProtocolError {
            .message = "candidate.dependencies must be an array"_Str });
    }
    auto dependencies =
        Vec<RegistryDependencyProjection>::with_capacity((*dependencies_array)->len());
    for (usize index {}; index < (*dependencies_array)->len(); ++index) {
        dependencies.push(rstd_try(parse_dependency((**dependencies_array)[index], index)));
    }
    auto metadata = rstd_try(
        parse_candidate_metadata(*rstd_try(member(root, "metadata"_str, "candidate"_str))));
    auto prefix = rstd_try(parse_candidate_attribute_prefix(
        *rstd_try(member(root, "attribute_prefix"_str, "candidate"_str)), package));
    auto externals =
        rstd_try(parse_registry_value(parse_registry_external_inventory(*rstd_try(
                                          member(root, "externals"_str, "candidate"_str))),
                                      "candidate.externals"_str));
    auto file_count = rstd_try(canonical_size(root, "file_count"_str, "candidate"_str));
    if (file_count > as_cast<u64>(usize::MAX)) {
        return Err(RegistryInspectionProtocolError {
            .message = "candidate.file_count exceeds this platform's range"_Str });
    }
    return Ok(VerifiedRegistryPackageDescriptor {
        .package =
            RegistryPackageId {
                .registry = rstd::move(registry),
                .name     = rstd::move(package),
            },
        .version = rstd::move(version),
        .archive =
            RegistryPackageArchive {
                .checksum = rstd::move(checksum),
                .size     = rstd::move(size),
                .format   = rstd::move(format),
            },
        .dependencies     = rstd::move(dependencies),
        .metadata         = rstd::move(metadata),
        .attribute_prefix = rstd::move(prefix),
        .externals        = rstd::move(externals),
        .file_count       = usize(file_count.to_primitive()),
        .unpacked_size    = rstd_try(canonical_size(root, "unpacked_size"_str, "candidate"_str)),
    });
}

auto lito::registry::serialize_verified_publish_candidate(const InspectedRegistryArchive& inspected)
    -> String {
    const auto& candidate    = inspected.candidate;
    auto        dependencies = rstd::json::Array::make();
    for (const auto& dependency : candidate.dependencies) {
        dependencies.push(dependency_json(dependency));
    }
    auto archive = JsonMap::make();
    archive.insert("checksum"_Str, string_json(inspected.archive.checksum.text().as_str()));
    archive.insert("size"_Str, string_json(inspected.archive.size.text().as_str()));
    archive.insert("format"_Str, string_json(inspected.archive.format.as_str()));

    auto root = JsonMap::make();
    root.insert("schema"_Str, string_json(REGISTRY_INSPECTION_CANDIDATE_SCHEMA));
    root.insert("protocol"_Str, string_json(REGISTRY_INSPECTION_PROTOCOL));
    root.insert("registry"_Str, string_json(candidate.package.registry.as_str()));
    root.insert("package"_Str, string_json(candidate.package.name.as_str()));
    root.insert("version"_Str, string_json(candidate.version.text().as_str()));
    root.insert("archive"_Str, Json::Object(rstd::move(archive)));
    root.insert("dependencies"_Str, Json::Array(rstd::move(dependencies)));
    root.insert("metadata"_Str, candidate_metadata_json(candidate.metadata));
    root.insert("attribute_prefix"_Str,
                candidate_attribute_prefix_json(candidate.attribute_prefix));
    root.insert("externals"_Str, registry_external_inventory_json(candidate.externals.as_slice()));
    root.insert("file_count"_Str, string_json(rstd::format("{}", candidate.file_count).as_str()));
    root.insert("unpacked_size"_Str,
                string_json(rstd::format("{}", candidate.unpacked_size).as_str()));
    root.insert("receipt"_Str, string_json(REGISTRY_INSPECTOR_RECEIPT));
    return rstd::json::to_string(Json::Object(rstd::move(root)));
}

auto lito::registry::serialize_registry_inspection_failure(const RegistryArtifactError& error)
    -> String {
    auto root = JsonMap::make();
    root.insert("schema"_Str, string_json(REGISTRY_INSPECTION_FAILURE_SCHEMA));
    root.insert("protocol"_Str, string_json(REGISTRY_INSPECTION_PROTOCOL));
    root.insert("code"_Str, string_json(failure_code_text(error.code)));
    root.insert("message"_Str, string_json(error.message.as_str()));
    root.insert("receipt"_Str, string_json(REGISTRY_INSPECTOR_RECEIPT));
    return rstd::json::to_string(Json::Object(rstd::move(root)));
}
