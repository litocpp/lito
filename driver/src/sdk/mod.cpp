module;
#include <rstd/macro.hpp>

module lito.driver;

import rstd;
import licrypto;
import lito.tools;
import rstd.json;
import lito.core;
import lito.toolchain;
import :build;
import :sdk;

using namespace rstd::prelude;
using namespace rstd::literals;
using PathBuf   = rstd::path::PathBuf;
using Json      = rstd::json::Value;
using JsonMap   = rstd::json::Map;
using JsonArray = rstd::json::Array;

static constexpr unsigned char LIBXML2_RECIPE_MANIFEST[] = {
#embed "../../../data/sdk/libxml2/2.13.8-minimal-elf-v1/lito.toml"
};
static constexpr unsigned char LIBXML2_RECIPE_SCRIPT[] = {
#embed "../../../data/sdk/libxml2/2.13.8-minimal-elf-v1/build.lua"
};
static constexpr unsigned char LIBXML2_RECIPE_CONFIG[] = {
#embed "../../../data/sdk/libxml2/2.13.8-minimal-elf-v1/config/config.h.in"
};
static constexpr unsigned char LIBXML2_RECIPE_XMLVERSION[] = {
#embed "../../../data/sdk/libxml2/2.13.8-minimal-elf-v1/config/xmlversion.h.in"
};

template<rstd::size_t Size>
auto embedded_text(const unsigned char (&contents)[Size]) noexcept -> ref<str> {
    return ref<str>::from_raw_parts_unchecked(reinterpret_cast<const byte*>(contents), usize(Size));
}

struct EmbeddedSdkRecipe {
    String                   id;
    String                   version;
    String                   digest;
    String                   package;
    String                   external_source;
    String                   target;
    String                   profile;
    PathBuf                  version_script;
    PathBuf                  license;
    lito::source::SourceTree tree;
};

auto libxml2_recipe() -> lito::SdkResult<EmbeddedSdkRecipe> {
    auto tree = lito::source::SourceTree::make();
    const struct RecipeFile {
        ref<str> path;
        ref<str> contents;
    } files[] = {
        { "lito.toml"_str, embedded_text(LIBXML2_RECIPE_MANIFEST) },
        { "build.lua"_str, embedded_text(LIBXML2_RECIPE_SCRIPT) },
        { "config/config.h.in"_str, embedded_text(LIBXML2_RECIPE_CONFIG) },
        { "config/xmlversion.h.in"_str, embedded_text(LIBXML2_RECIPE_XMLVERSION) },
    };
    auto recipe_id =
        lito::llvm_sdk_runtime_recipe_name(lito::LlvmSdkRuntimeRecipe::Libxml2_2_13_8_MinimalElfV1);
    auto identity = rstd::format("lito-sdk-recipe-v3\n"
                                 "id:{}\n"
                                 "version:2.13.8\n"
                                 "package:lito-llvm-sdk-libxml2\n"
                                 "external-source:libxml2\n"
                                 "target:libxml2-bootstrap\n"
                                 "profile:sdk\n"
                                 "version-script:libxml2.syms\n"
                                 "license:Copyright\n"
                                 "strip:all\n",
                                 recipe_id);
    for (const auto& file : files) {
        auto added = tree.add_text(file.path, file.contents);
        if (added.is_err()) {
            return Err(lito::SdkError::SourceTree(rstd::move(added).unwrap_err()));
        }
        identity.push_str(file.path);
        identity.push_ascii('\n');
        identity.push_str(file.contents);
        identity.push_ascii('\n');
    }
    return Ok(EmbeddedSdkRecipe {
        .id              = String::make(recipe_id),
        .version         = "2.13.8"_Str,
        .digest          = rstd_try(licrypto::sha256_hex(identity.as_str())),
        .package         = "lito-llvm-sdk-libxml2"_Str,
        .external_source = "libxml2"_Str,
        .target          = "libxml2-bootstrap"_Str,
        .profile         = "sdk"_Str,
        .version_script  = PathBuf::from("libxml2.syms"_str),
        .license         = PathBuf::from("Copyright"_str),
        .tree            = rstd::move(tree),
    });
}

struct InstalledFileRecord {
    PathBuf                path;
    u64                    size {};
    licrypto::Sha256Digest sha256;
};

struct InstalledLinkRecord {
    PathBuf path;
    PathBuf target;
};

struct InstalledRuntimeComponent {
    String                   name;
    String                   version;
    String                   recipe;
    String                   recipe_digest;
    String                   source_identity;
    InstalledFileRecord      runtime;
    Vec<InstalledLinkRecord> links;
    InstalledFileRecord      license;
    String                   compiler_version;
    String                   compiler_target;
    String                   linker_family;
    String                   linker_version;
    String                   archiver_version;
    String                   strip_version;
    String                   link_identity;
};

struct InstalledSdkDescriptor {
    String                         version;
    lito::system::HostInfo         host;
    lito::parse::HttpsUrl          url;
    licrypto::Sha256Digest         sha256;
    u64                            size {};
    lito::LlvmSdkPaths             paths;
    lito::LlvmSdkCertification     certification;
    Vec<InstalledRuntimeComponent> components;
    String                         identity;
};

auto installed_file_record(ref<rstd::path::Path> root, ref<rstd::path::Path> relative)
    -> lito::SdkResult<InstalledFileRecord>;

struct SdkStoreLayout {
    PathBuf root;
    PathBuf locks;
    PathBuf staging;
    PathBuf removing;
    PathBuf active;

    auto version(ref<str> value) const -> PathBuf {
        return root.join(PathBuf::from(value).as_path());
    }

    auto lock(ref<str> value) const -> PathBuf {
        return locks.join(PathBuf::from(rstd::format("{}.lock", value)).as_path());
    }

    auto active_lock() const -> PathBuf {
        return locks.join(PathBuf::from("active.lock"_str).as_path());
    }

    auto removing_area(ref<str> version) const -> PathBuf {
        return removing.join(PathBuf::from(version).as_path());
    }

    auto staging_area(ref<str> version, const lito::system::HostInfo& host) const -> PathBuf {
        return staging.join(
            PathBuf::from(rstd::format("{}-{}-{}",
                                       version,
                                       host.os.as_str(),
                                       lito::system::architecture_name(host.architecture)))
                .as_path());
    }
};

auto host_text(const lito::system::HostInfo& host) -> String {
    return rstd::format(
        "{}-{}", host.os.as_str(), lito::system::architecture_name(host.architecture));
}

auto canonical_sdk_version(ref<str> value) -> lito::SdkResult<lito::LlvmVersion> {
    auto parsed = lito::parse_llvm_version(value);
    if (parsed.is_err()) {
        return Err(lito::SdkError::Catalog(rstd::move(parsed).unwrap_err()));
    }
    auto canonical = rstd::format("{}.{}.{}", parsed->major, parsed->minor, parsed->patch);
    if (canonical.as_str() != value) {
        return Err(lito::SdkError::Message(rstd::format(
            "LLVM toolchain version '{}' is not canonical; expected '{}'", value, canonical)));
    }
    return Ok(rstd::move(parsed).unwrap());
}

auto sdk_known_fields(const Json& value, ref<str> context, initializer_list<ref<str>> names)
    -> lito::SdkResult<empty> {
    return Ok(rstd_try(
        lito::parse::json::reject_unknown(value, lito::parse::NodePath::root(context), names)));
}

auto sdk_required_member(const Json& value, ref<str> key, ref<str> context)
    -> lito::SdkResult<ref<Json>> {
    return Ok(rstd_try(
        lito::parse::json::required_member(value, key, lito::parse::NodePath::root(context))));
}

auto sdk_required_string(const Json& value, ref<str> key, ref<str> context)
    -> lito::SdkResult<String> {
    return Ok(rstd_try(lito::parse::json::required_non_empty_string(
        value, key, lito::parse::NodePath::root(context))));
}

auto sdk_required_u64(const Json& value, ref<str> key, ref<str> context) -> lito::SdkResult<u64> {
    return Ok(rstd_try(
        lito::parse::json::required_u64(value, key, lito::parse::NodePath::root(context))));
}

auto sdk_required_bool(const Json& value, ref<str> key, ref<str> context) -> lito::SdkResult<bool> {
    auto member = rstd_try(sdk_required_member(value, key, context));
    return Ok(rstd_try(
        lito::parse::json::boolean(*member, lito::parse::NodePath::root(context).field(key))));
}

auto sdk_required_array(const Json& value, ref<str> key, ref<str> context)
    -> lito::SdkResult<ref<JsonArray>> {
    return Ok(rstd_try(
        lito::parse::json::required_array(value, key, lito::parse::NodePath::root(context))));
}

auto descriptor_path(String text, ref<str> context) -> lito::SdkResult<PathBuf> {
    auto path = lito::parse::NormalRelativePath::parse(rstd::move(text));
    if (path.is_err()) {
        return Err(lito::SdkError::Message(
            rstd::format("{} is invalid: {}", context, rstd::move(path).unwrap_err())));
    }
    return Ok(rstd::move(path).unwrap().into_path());
}

auto descriptor_file_name(String text, ref<str> context) -> lito::SdkResult<PathBuf> {
    auto path = lito::parse::PathComponent::parse(rstd::move(text));
    if (path.is_err()) {
        return Err(lito::SdkError::Message(
            rstd::format("{} is invalid: {}", context, rstd::move(path).unwrap_err())));
    }
    return Ok(rstd::move(path).unwrap().into_path());
}

auto descriptor_sha256(ref<str> value, ref<str> context) -> lito::SdkResult<String> {
    auto parsed = lito::parse::parse_sha256(value, lito::parse::Sha256TextMode::Canonical);
    if (parsed.is_err()) {
        return Err(lito::SdkError::Message(
            rstd::format("{} is invalid: {}", context, rstd::move(parsed).unwrap_err())));
    }
    return Ok(parsed->to_hex());
}

auto paths_json(const lito::LlvmSdkPaths& paths) -> Json {
    auto value = JsonMap::make();
    value.insert("cc"_Str, rstd::into<Json>(paths.cc.as_path().to_str().unwrap()));
    value.insert("cxx"_Str, rstd::into<Json>(paths.cxx.as_path().to_str().unwrap()));
    value.insert("linker"_Str, rstd::into<Json>(paths.linker.as_path().to_str().unwrap()));
    value.insert("archiver"_Str, rstd::into<Json>(paths.archiver.as_path().to_str().unwrap()));
    value.insert("strip"_Str, rstd::into<Json>(paths.strip.as_path().to_str().unwrap()));
    value.insert("format"_Str, rstd::into<Json>(paths.format.as_path().to_str().unwrap()));
    value.insert("llvm-config"_Str,
                 rstd::into<Json>(paths.llvm_config.as_path().to_str().unwrap()));
    value.insert("cmake"_Str, rstd::into<Json>(paths.cmake.as_path().to_str().unwrap()));
    value.insert("clang-cpp"_Str, rstd::into<Json>(paths.clang_cpp.as_path().to_str().unwrap()));
    return Json::Object(rstd::move(value));
}

auto installed_file_json(const InstalledFileRecord& file) -> Json {
    auto value = JsonMap::make();
    value.insert("path"_Str, rstd::into<Json>(file.path.as_path().to_str().unwrap()));
    value.insert("size"_Str, Json::Number(rstd::json::Number::from_u64(file.size)));
    value.insert("sha256"_Str, rstd::into<Json>(file.sha256.to_hex().as_str()));
    return Json::Object(rstd::move(value));
}

auto installed_component_json(const InstalledRuntimeComponent& component) -> Json {
    auto builder = JsonMap::make();
    builder.insert("compiler-version"_Str, rstd::into<Json>(component.compiler_version.as_str()));
    builder.insert("compiler-target"_Str, rstd::into<Json>(component.compiler_target.as_str()));
    builder.insert("linker-family"_Str, rstd::into<Json>(component.linker_family.as_str()));
    builder.insert("linker-version"_Str, rstd::into<Json>(component.linker_version.as_str()));
    builder.insert("archiver-version"_Str, rstd::into<Json>(component.archiver_version.as_str()));
    builder.insert("strip-version"_Str, rstd::into<Json>(component.strip_version.as_str()));
    builder.insert("link-identity"_Str, rstd::into<Json>(component.link_identity.as_str()));
    auto links = JsonArray::make();
    for (const auto& link : component.links) {
        auto value = JsonMap::make();
        value.insert("path"_Str, rstd::into<Json>(link.path.as_path().to_str().unwrap()));
        value.insert("target"_Str, rstd::into<Json>(link.target.as_path().to_str().unwrap()));
        links.push(Json::Object(rstd::move(value)));
    }
    auto value = JsonMap::make();
    value.insert("name"_Str, rstd::into<Json>(component.name.as_str()));
    value.insert("version"_Str, rstd::into<Json>(component.version.as_str()));
    value.insert("recipe"_Str, rstd::into<Json>(component.recipe.as_str()));
    value.insert("recipe-digest"_Str, rstd::into<Json>(component.recipe_digest.as_str()));
    value.insert("source-identity"_Str, rstd::into<Json>(component.source_identity.as_str()));
    value.insert("runtime"_Str, installed_file_json(component.runtime));
    value.insert("links"_Str, Json::Array(rstd::move(links)));
    value.insert("license"_Str, installed_file_json(component.license));
    value.insert("builder"_Str, Json::Object(rstd::move(builder)));
    return Json::Object(rstd::move(value));
}

auto parse_paths(const Json& value) -> lito::SdkResult<lito::LlvmSdkPaths> {
    rstd_try(sdk_known_fields(value,
                              "LLVM toolchain descriptor paths"_str,
                              { "cc"_str,
                                "cxx"_str,
                                "linker"_str,
                                "archiver"_str,
                                "strip"_str,
                                "format"_str,
                                "llvm-config"_str,
                                "cmake"_str,
                                "clang-cpp"_str }));
    auto result = lito::LlvmSdkPaths {
        .cc = PathBuf::from(
            rstd_try(sdk_required_string(value, "cc"_str, "LLVM toolchain descriptor paths"_str))),
        .cxx = PathBuf::from(
            rstd_try(sdk_required_string(value, "cxx"_str, "LLVM toolchain descriptor paths"_str))),
        .linker      = PathBuf::from(rstd_try(
            sdk_required_string(value, "linker"_str, "LLVM toolchain descriptor paths"_str))),
        .archiver    = PathBuf::from(rstd_try(
            sdk_required_string(value, "archiver"_str, "LLVM toolchain descriptor paths"_str))),
        .strip       = PathBuf::from(rstd_try(
            sdk_required_string(value, "strip"_str, "LLVM toolchain descriptor paths"_str))),
        .format      = PathBuf::from(rstd_try(
            sdk_required_string(value, "format"_str, "LLVM toolchain descriptor paths"_str))),
        .llvm_config = PathBuf::from(rstd_try(
            sdk_required_string(value, "llvm-config"_str, "LLVM toolchain descriptor paths"_str))),
        .cmake       = PathBuf::from(rstd_try(
            sdk_required_string(value, "cmake"_str, "LLVM toolchain descriptor paths"_str))),
        .clang_cpp   = PathBuf::from(rstd_try(
            sdk_required_string(value, "clang-cpp"_str, "LLVM toolchain descriptor paths"_str))),
    };
    auto valid = lito::validate_llvm_sdk_paths(result, "LLVM toolchain descriptor paths"_str);
    if (valid.is_err()) return Err(lito::SdkError::Catalog(rstd::move(valid).unwrap_err()));
    return Ok(rstd::move(result));
}

auto descriptor_json(const InstalledSdkDescriptor& descriptor) -> Json {
    auto host = JsonMap::make();
    host.insert("os"_Str, rstd::into<Json>(descriptor.host.os.as_str()));
    host.insert("architecture"_Str,
                rstd::into<Json>(lito::system::architecture_name(descriptor.host.architecture)));

    auto archive = JsonMap::make();
    archive.insert("url"_Str, rstd::into<Json>(descriptor.url.as_str()));
    archive.insert("sha256"_Str, rstd::into<Json>(descriptor.sha256.to_hex().as_str()));
    archive.insert("size"_Str, Json::Number(rstd::json::Number::from_u64(descriptor.size)));

    auto certification = JsonMap::make();
    certification.insert("compiler-version"_Str,
                         rstd::into<Json>(descriptor.certification.compiler_version.as_str()));
    certification.insert("standard-library"_Str,
                         rstd::into<Json>(lito::config::standard_library_name(
                             descriptor.certification.standard_library)));
    certification.insert("exceptions"_Str, Json::Bool(descriptor.certification.exceptions));
    certification.insert("rtti"_Str, Json::Bool(descriptor.certification.rtti));

    auto root       = JsonMap::make();
    auto components = descriptor.components.iter()
                          .map([](auto component) {
                              return installed_component_json((*component));
                          })
                          .collect<JsonArray>();
    root.insert("schema"_Str, Json::Number(rstd::json::Number::from_u64(u64(2))));
    root.insert("kind"_Str, rstd::into<Json>("lito-llvm-sdk"_str));
    root.insert("version"_Str, rstd::into<Json>(descriptor.version.as_str()));
    root.insert("host"_Str, Json::Object(rstd::move(host)));
    root.insert("archive"_Str, Json::Object(rstd::move(archive)));
    root.insert("paths"_Str, paths_json(descriptor.paths));
    root.insert("certification"_Str, Json::Object(rstd::move(certification)));
    root.insert("runtime-components"_Str, Json::Array(rstd::move(components)));
    return Json::Object(rstd::move(root));
}

auto serialize_descriptor(const InstalledSdkDescriptor& descriptor) -> String {
    auto text =
        rstd::json::to_string(descriptor_json(descriptor),
                              rstd::json::FormatOptions { .pretty = true, .indent = usize(2) });
    text.push_ascii('\n');
    return text;
}

auto parse_installed_file(const Json& value, ref<str> context)
    -> lito::SdkResult<InstalledFileRecord> {
    rstd_try(sdk_known_fields(value, context, { "path"_str, "size"_str, "sha256"_str }));
    auto node = lito::parse::NodePath::root(context);
    auto path = rstd_try(lito::parse::json::required_normal_relative_path(value, "path"_str, node));
    auto digest = rstd_try(lito::parse::json::required_sha256(
        value, "sha256"_str, node, lito::parse::Sha256TextMode::Canonical));
    return Ok(InstalledFileRecord {
        .path   = rstd::move(path).into_path(),
        .size   = rstd_try(sdk_required_u64(value, "size"_str, context)),
        .sha256 = rstd::move(digest),
    });
}

auto parse_installed_component(const Json& value, ref<str> context)
    -> lito::SdkResult<InstalledRuntimeComponent> {
    rstd_try(sdk_known_fields(value,
                              context,
                              { "name"_str,
                                "version"_str,
                                "recipe"_str,
                                "recipe-digest"_str,
                                "source-identity"_str,
                                "runtime"_str,
                                "links"_str,
                                "license"_str,
                                "builder"_str }));
    auto name            = rstd_try(sdk_required_string(value, "name"_str, context));
    auto version         = rstd_try(sdk_required_string(value, "version"_str, context));
    auto recipe          = rstd_try(sdk_required_string(value, "recipe"_str, context));
    auto recipe_digest   = rstd_try(sdk_required_string(value, "recipe-digest"_str, context));
    auto source_identity = rstd_try(sdk_required_string(value, "source-identity"_str, context));
    recipe_digest = rstd_try(descriptor_sha256(recipe_digest.as_str(),
                                               rstd::format("{}.recipe-digest", context).as_str()));
    auto runtime_value   = rstd_try(sdk_required_member(value, "runtime"_str, context));
    auto license_value   = rstd_try(sdk_required_member(value, "license"_str, context));
    auto builder         = rstd_try(sdk_required_member(value, "builder"_str, context));
    auto builder_context = rstd::format("{}.builder", context);
    rstd_try(sdk_known_fields(*builder,
                              builder_context.as_str(),
                              { "compiler-version"_str,
                                "compiler-target"_str,
                                "linker-family"_str,
                                "linker-version"_str,
                                "archiver-version"_str,
                                "strip-version"_str,
                                "link-identity"_str }));
    auto link_values = rstd_try(sdk_required_array(value, "links"_str, context));
    auto links       = Vec<InstalledLinkRecord>::with_capacity(link_values->len());
    for (usize index {}; index < link_values->len(); ++index) {
        auto link_context = rstd::format("{}.links[{}]", context, index);
        rstd_try(sdk_known_fields(
            (*link_values)[index], link_context.as_str(), { "path"_str, "target"_str }));
        auto path   = rstd_try(descriptor_path(
            rstd_try(sdk_required_string((*link_values)[index], "path"_str, link_context.as_str())),
            rstd::format("{}.path", link_context.as_str()).as_str()));
        auto target = rstd_try(
            descriptor_file_name(rstd_try(sdk_required_string(
                                     (*link_values)[index], "target"_str, link_context.as_str())),
                                 rstd::format("{}.target", link_context.as_str()).as_str()));
        links.push(InstalledLinkRecord {
            .path   = rstd::move(path),
            .target = rstd::move(target),
        });
    }
    return Ok(InstalledRuntimeComponent {
        .name            = rstd::move(name),
        .version         = rstd::move(version),
        .recipe          = rstd::move(recipe),
        .recipe_digest   = rstd::move(recipe_digest),
        .source_identity = rstd::move(source_identity),
        .runtime         = rstd_try(
            parse_installed_file(*runtime_value, rstd::format("{}.runtime", context).as_str())),
        .links   = rstd::move(links),
        .license = rstd_try(
            parse_installed_file(*license_value, rstd::format("{}.license", context).as_str())),
        .compiler_version = rstd_try(
            sdk_required_string(*builder, "compiler-version"_str, builder_context.as_str())),
        .compiler_target = rstd_try(
            sdk_required_string(*builder, "compiler-target"_str, builder_context.as_str())),
        .linker_family =
            rstd_try(sdk_required_string(*builder, "linker-family"_str, builder_context.as_str())),
        .linker_version =
            rstd_try(sdk_required_string(*builder, "linker-version"_str, builder_context.as_str())),
        .archiver_version = rstd_try(
            sdk_required_string(*builder, "archiver-version"_str, builder_context.as_str())),
        .strip_version =
            rstd_try(sdk_required_string(*builder, "strip-version"_str, builder_context.as_str())),
        .link_identity = rstd_try(descriptor_sha256(
            rstd_try(sdk_required_string(*builder, "link-identity"_str, builder_context.as_str()))
                .as_str(),
            rstd::format("{}.link-identity", builder_context.as_str()).as_str())),
    });
}

auto parse_descriptor(const Json& value) -> lito::SdkResult<InstalledSdkDescriptor> {
    rstd_try(sdk_known_fields(value,
                              "LLVM toolchain descriptor root"_str,
                              { "schema"_str,
                                "kind"_str,
                                "version"_str,
                                "host"_str,
                                "archive"_str,
                                "paths"_str,
                                "certification"_str,
                                "runtime-components"_str }));
    auto schema =
        rstd_try(sdk_required_u64(value, "schema"_str, "LLVM toolchain descriptor root"_str));
    if (schema != u64(2)) {
        return Err(lito::SdkError::Message(
            rstd::format("LLVM toolchain descriptor schema {} is not supported", schema)));
    }
    auto kind =
        rstd_try(sdk_required_string(value, "kind"_str, "LLVM toolchain descriptor root"_str));
    if (kind.as_str() != "lito-llvm-sdk"_str) {
        return Err(lito::SdkError::Message(
            rstd::format("LLVM toolchain descriptor kind '{}' is not supported", kind)));
    }
    auto version =
        rstd_try(sdk_required_string(value, "version"_str, "LLVM toolchain descriptor root"_str));
    auto parsed_version = lito::parse_llvm_version(version.as_str());
    if (parsed_version.is_err()) {
        return Err(lito::SdkError::Catalog(rstd::move(parsed_version).unwrap_err()));
    }

    auto host_value =
        rstd_try(sdk_required_member(value, "host"_str, "LLVM toolchain descriptor root"_str));
    rstd_try(sdk_known_fields(
        *host_value, "LLVM toolchain descriptor host"_str, { "os"_str, "architecture"_str }));
    auto os =
        rstd_try(sdk_required_string(*host_value, "os"_str, "LLVM toolchain descriptor host"_str));
    if (os.as_str() != "linux"_str && os.as_str() != "macos"_str && os.as_str() != "windows"_str) {
        return Err(lito::SdkError::Message(
            rstd::format("LLVM toolchain descriptor host OS '{}' is not canonical", os)));
    }
    auto architecture_text = rstd_try(
        sdk_required_string(*host_value, "architecture"_str, "LLVM toolchain descriptor host"_str));
    auto architecture = lito::system::require_architecture(architecture_text.as_str());
    if (architecture.is_err()) {
        return Err(lito::SdkError::Message(rstd::format(
            "LLVM toolchain descriptor architecture '{}' is not canonical", architecture_text)));
    }

    auto archive =
        rstd_try(sdk_required_member(value, "archive"_str, "LLVM toolchain descriptor root"_str));
    rstd_try(sdk_known_fields(*archive,
                              "LLVM toolchain descriptor archive"_str,
                              { "url"_str, "sha256"_str, "size"_str }));
    auto archive_path = lito::parse::NodePath::root("LLVM toolchain descriptor archive"_str);
    auto parsed_url =
        rstd_try(lito::parse::json::required_https_url(*archive, "url"_str, archive_path));
    auto parsed_sha256 = rstd_try(lito::parse::json::required_sha256(
        *archive, "sha256"_str, archive_path, lito::parse::Sha256TextMode::Canonical));
    auto size =
        rstd_try(sdk_required_u64(*archive, "size"_str, "LLVM toolchain descriptor archive"_str));
    auto archive_identity = lito::validate_llvm_sdk_archive_identity(
        parsed_url, parsed_sha256, size, "LLVM toolchain descriptor archive"_str);
    if (archive_identity.is_err()) {
        return Err(lito::SdkError::Catalog(rstd::move(archive_identity).unwrap_err()));
    }
    auto paths_value =
        rstd_try(sdk_required_member(value, "paths"_str, "LLVM toolchain descriptor root"_str));
    auto paths = rstd_try(parse_paths(*paths_value));

    auto certification = rstd_try(
        sdk_required_member(value, "certification"_str, "LLVM toolchain descriptor root"_str));
    rstd_try(sdk_known_fields(
        *certification,
        "LLVM toolchain descriptor certification"_str,
        { "compiler-version"_str, "standard-library"_str, "exceptions"_str, "rtti"_str }));
    auto compiler_version = rstd_try(sdk_required_string(
        *certification, "compiler-version"_str, "LLVM toolchain descriptor certification"_str));
    if (compiler_version.as_str() != version.as_str()) {
        return Err(lito::SdkError::Message(rstd::format(
            "LLVM toolchain descriptor compiler version '{}' differs from version '{}'",
            compiler_version,
            version)));
    }
    auto standard_library_text = rstd_try(sdk_required_string(
        *certification, "standard-library"_str, "LLVM toolchain descriptor certification"_str));
    auto standard_library = lito::config::parse_standard_library(standard_library_text.as_str());
    if (standard_library.is_none()) {
        return Err(lito::SdkError::Message(rstd::format(
            "LLVM toolchain descriptor standard library '{}' is invalid", standard_library_text)));
    }
    auto component_values = rstd_try(
        sdk_required_array(value, "runtime-components"_str, "LLVM toolchain descriptor root"_str));
    auto components = Vec<InstalledRuntimeComponent>::with_capacity(component_values->len());
    for (usize index {}; index < component_values->len(); ++index) {
        auto component = rstd_try(parse_installed_component(
            (*component_values)[index],
            rstd::format("LLVM toolchain descriptor runtime-components[{}]", index).as_str()));
        for (const auto& existing : components) {
            if (existing.name == component.name.as_str()) {
                return Err(lito::SdkError::Message(rstd::format(
                    "LLVM toolchain descriptor repeats runtime component '{}'", component.name)));
            }
        }
        components.push(rstd::move(component));
    }
    return Ok(InstalledSdkDescriptor {
        .version = rstd::move(version),
        .host =
            lito::system::HostInfo {
                .architecture = rstd::move(architecture).unwrap(),
                .os           = rstd::move(os),
            },
        .url    = rstd::move(parsed_url),
        .sha256 = rstd::move(parsed_sha256),
        .size   = size,
        .paths  = rstd::move(paths),
        .certification =
            lito::LlvmSdkCertification {
                .compiler_version = rstd::move(compiler_version),
                .standard_library = *standard_library,
                .exceptions =
                    rstd_try(sdk_required_bool(*certification,
                                               "exceptions"_str,
                                               "LLVM toolchain descriptor certification"_str)),
                .rtti = rstd_try(sdk_required_bool(
                    *certification, "rtti"_str, "LLVM toolchain descriptor certification"_str)),
            },
        .components = rstd::move(components),
    });
}

auto load_descriptor(ref<rstd::path::Path> prefix)
    -> lito::SdkResult<Option<InstalledSdkDescriptor>> {
    auto path     = PathBuf::from(prefix).join(PathBuf::from("sdk.json"_str).as_path());
    auto metadata = rstd::fs::symlink_metadata(path.as_path());
    if (metadata.is_err()) {
        auto error = rstd::move(metadata).unwrap_err();
        if (error.kind() == rstd::io::error::ErrorKind { rstd::io::error::ErrorKind::NotFound }) {
            return Ok(None());
        }
        return Err(lito::SdkError::Io("inspect LLVM toolchain descriptor"_Str,
                                      PathBuf::from(path.as_path()),
                                      rstd::move(error)));
    }
    if (! metadata->is_file() || metadata->is_symlink()) {
        return Err(lito::SdkError::Message(rstd::format(
            "LLVM toolchain descriptor '{}' must be an ordinary file", path.as_path())));
    }
    auto contents = rstd::fs::read_to_string(path.as_path());
    if (contents.is_err()) {
        return Err(lito::SdkError::Io("read LLVM toolchain descriptor"_Str,
                                      PathBuf::from(path.as_path()),
                                      rstd::move(contents).unwrap_err()));
    }
    auto parsed = rstd::json::from_str(contents->as_str());
    if (parsed.is_err()) {
        return Err(lito::SdkError::Json(rstd::move(path), rstd::move(parsed).unwrap_err()));
    }
    auto descriptor     = rstd_try(parse_descriptor(*parsed));
    descriptor.identity = rstd_try(licrypto::sha256_hex(contents->as_str()));
    return Ok(Some(rstd::move(descriptor)));
}

auto paths_equal(const lito::LlvmSdkPaths& left, const lito::LlvmSdkPaths& right) -> bool {
    return left.cc.as_path() == right.cc.as_path() && left.cxx.as_path() == right.cxx.as_path() &&
           left.linker.as_path() == right.linker.as_path() &&
           left.archiver.as_path() == right.archiver.as_path() &&
           left.strip.as_path() == right.strip.as_path() &&
           left.format.as_path() == right.format.as_path() &&
           left.llvm_config.as_path() == right.llvm_config.as_path() &&
           left.cmake.as_path() == right.cmake.as_path() &&
           left.clang_cpp.as_path() == right.clang_cpp.as_path();
}

auto descriptor_matches(const InstalledSdkDescriptor& descriptor,
                        const lito::LlvmSdkCatalog&   catalog,
                        const lito::LlvmSdkRelease&   release,
                        const lito::LlvmSdkArtifact&  artifact) -> bool {
    if (descriptor.version != release.version.text.as_str() ||
        descriptor.host.os != artifact.host.os.as_str() ||
        descriptor.host.architecture != artifact.host.architecture ||
        descriptor.sha256 != artifact.archive.sha256 || descriptor.size != artifact.archive.size ||
        ! paths_equal(descriptor.paths, artifact.paths) ||
        descriptor.components.len() != artifact.runtime_components.len()) {
        return false;
    }
    if (artifact.runtime_components.is_empty()) return true;
    auto recipe = libxml2_recipe();
    if (recipe.is_err()) return false;
    for (const auto& reference : artifact.runtime_components) {
        auto expected = lito::find_llvm_sdk_runtime_component(catalog, reference.as_str());
        if (expected.is_none()) return false;
        const InstalledRuntimeComponent* installed = nullptr;
        for (const auto& candidate : descriptor.components) {
            if (candidate.name == (**expected).name.as_str()) {
                installed = rstd::addressof(candidate);
            }
        }
        if (installed == nullptr || installed->version != (**expected).version.as_str() ||
            installed->recipe != lito::llvm_sdk_runtime_recipe_name((**expected).recipe) ||
            installed->recipe_digest != recipe->digest.as_str() ||
            installed->runtime.path.as_path() != (**expected).file.as_path() ||
            installed->license.path.as_path() != (**expected).license.as_path() ||
            installed->links.len() != (**expected).links.len()) {
            return false;
        }
        for (usize index {}; index < (**expected).links.len(); ++index) {
            auto expected_target = PathBuf::from((**expected).file.as_path().file_name().unwrap());
            if (installed->links[index].path.as_path() != (**expected).links[index].as_path() ||
                installed->links[index].target.as_path() != expected_target.as_path()) {
                return false;
            }
        }
    }
    return true;
}

auto validate_installed_components(ref<rstd::path::Path>                 prefix,
                                   const Vec<InstalledRuntimeComponent>& components)
    -> lito::SdkResult<empty> {
    for (const auto& component : components) {
        const InstalledFileRecord* files[] = { rstd::addressof(component.runtime),
                                               rstd::addressof(component.license) };
        for (const auto* expected : files) {
            auto actual = rstd_try(installed_file_record(prefix, expected->path.as_path()));
            if (actual.size != expected->size || actual.sha256 != expected->sha256) {
                return Err(lito::SdkError::Message(rstd::format(
                    "installed SDK file '{}' differs from sdk.json", expected->path.as_path())));
            }
        }
        for (const auto& link : component.links) {
            auto path     = PathBuf::from(prefix).join(link.path.as_path());
            auto metadata = rstd::fs::symlink_metadata(path.as_path());
            if (metadata.is_err()) {
                return Err(lito::SdkError::Io("inspect installed SDK link"_Str,
                                              PathBuf::from(path.as_path()),
                                              rstd::move(metadata).unwrap_err()));
            }
            if (! metadata->is_symlink()) {
                return Err(lito::SdkError::Message(
                    rstd::format("installed SDK link '{}' is not a symlink", path.as_path())));
            }
            auto target = rstd::fs::read_link(path.as_path());
            if (target.is_err()) {
                return Err(lito::SdkError::Io("read installed SDK link"_Str,
                                              PathBuf::from(path.as_path()),
                                              rstd::move(target).unwrap_err()));
            }
            if (target->as_path() != link.target.as_path()) {
                return Err(lito::SdkError::Message(
                    rstd::format("installed SDK link '{}' targets '{}', expected '{}'",
                                 path.as_path(),
                                 target->as_path(),
                                 link.target.as_path())));
            }
        }
    }
    return Ok(empty {});
}

auto certification_matches(const lito::LlvmSdkCertification& left,
                           const lito::LlvmSdkCertification& right) -> bool {
    return left.compiler_version == right.compiler_version.as_str() &&
           left.standard_library == right.standard_library && left.exceptions == right.exceptions &&
           left.rtti == right.rtti;
}

auto sdk_store_layout(ref<str> kind) -> lito::SdkResult<SdkStoreLayout> {
    auto data = lito::system::LitoDataRoot::resolve();
    if (data.is_err()) return Err(lito::SdkError::System(rstd::move(data).unwrap_err()));
    auto root = PathBuf::from(data->root()).join(PathBuf::from(kind).as_path());
    return Ok(SdkStoreLayout {
        .root     = root.clone(),
        .locks    = root.join(PathBuf::from(".locks"_str).as_path()),
        .staging  = root.join(PathBuf::from(".staging"_str).as_path()),
        .removing = root.join(PathBuf::from(".removing"_str).as_path()),
        .active   = root.join(PathBuf::from(".active.json"_str).as_path()),
    });
}

auto ensure_store(const SdkStoreLayout& layout) -> lito::SdkResult<empty> {
    const ref<rstd::path::Path> directories[] = { layout.root.as_path(),
                                                  layout.locks.as_path(),
                                                  layout.staging.as_path(),
                                                  layout.removing.as_path() };
    for (const auto directory : directories) {
        auto created = rstd::fs::create_dir_all(directory);
        if (created.is_err()) {
            return Err(lito::SdkError::Io("create SDK store"_Str,
                                          PathBuf::from(directory),
                                          rstd::move(created).unwrap_err()));
        }
        auto metadata = rstd::fs::symlink_metadata(directory);
        if (metadata.is_err()) {
            return Err(lito::SdkError::Io("inspect SDK store"_Str,
                                          PathBuf::from(directory),
                                          rstd::move(metadata).unwrap_err()));
        }
        if (! metadata->is_dir() || metadata->is_symlink()) {
            return Err(lito::SdkError::Message(
                rstd::format("SDK store '{}' must be a real directory", directory)));
        }
    }
    return Ok(empty {});
}

auto acquire_store_lock(ref<rstd::path::Path> path, ref<str> name, rstd::fs::FileLockMode mode)
    -> lito::SdkResult<rstd::fs::FileLock> {
    auto opened = rstd::fs::OpenOptions::make().read(true).write(true).create(true).open(path);
    if (opened.is_err()) {
        return Err(lito::SdkError::Io((rstd::format("open SDK {} lock", name).as_str()).into(),
                                      PathBuf::from(path),
                                      rstd::move(opened).unwrap_err()));
    }
    auto metadata = rstd::fs::symlink_metadata(path);
    if (metadata.is_err()) {
        return Err(lito::SdkError::Io((rstd::format("inspect SDK {} lock", name).as_str()).into(),
                                      PathBuf::from(path),
                                      rstd::move(metadata).unwrap_err()));
    }
    if (! metadata->is_file() || metadata->is_symlink()) {
        return Err(lito::SdkError::Message(
            rstd::format("SDK {} lock '{}' must be an ordinary file", name, path)));
    }
    auto locked = rstd::fs::FileLock::acquire(rstd::move(opened).unwrap(), mode);
    if (locked.is_err()) {
        return Err(lito::SdkError::Io((rstd::format("lock SDK {}", name).as_str()).into(),
                                      PathBuf::from(path),
                                      rstd::move(locked).unwrap_err()));
    }
    return Ok(rstd::move(locked).unwrap());
}

auto acquire_active_lock(const SdkStoreLayout& layout, rstd::fs::FileLockMode mode)
    -> lito::SdkResult<rstd::fs::FileLock> {
    rstd_try(ensure_store(layout));
    auto path = layout.active_lock();
    return acquire_store_lock(path.as_path(), "activation state"_str, mode);
}

auto acquire_version_lock(const SdkStoreLayout&  layout,
                          ref<str>               version,
                          rstd::fs::FileLockMode mode = rstd::fs::FileLockMode::Exclusive)
    -> lito::SdkResult<rstd::fs::FileLock> {
    rstd_try(ensure_store(layout));
    auto path = layout.lock(version);
    return acquire_store_lock(path.as_path(), "version"_str, mode);
}

struct ActiveSdkState {
    String                 version;
    lito::system::HostInfo host;
    String                 descriptor_sha256;
};

struct ActiveStateInspection {
    bool                   exists { false };
    bool                   removable { false };
    Option<ActiveSdkState> state;
    Option<String>         issue;
};

auto active_state_json(const ActiveSdkState& state) -> Json {
    auto host = JsonMap::make();
    host.insert("os"_Str, rstd::into<Json>(state.host.os.as_str()));
    host.insert("architecture"_Str,
                rstd::into<Json>(lito::system::architecture_name(state.host.architecture)));
    auto root = JsonMap::make();
    root.insert("schema"_Str, Json::Number(rstd::json::Number::from_u64(u64(1))));
    root.insert("kind"_Str, rstd::into<Json>("lito-llvm-sdk-active"_str));
    root.insert("version"_Str, rstd::into<Json>(state.version.as_str()));
    root.insert("host"_Str, Json::Object(rstd::move(host)));
    root.insert("descriptor-sha256"_Str, rstd::into<Json>(state.descriptor_sha256.as_str()));
    return Json::Object(rstd::move(root));
}

auto parse_active_state(const Json& value) -> lito::SdkResult<ActiveSdkState> {
    rstd_try(sdk_known_fields(
        value,
        "LLVM toolchain activation state"_str,
        { "schema"_str, "kind"_str, "version"_str, "host"_str, "descriptor-sha256"_str }));
    auto schema =
        rstd_try(sdk_required_u64(value, "schema"_str, "LLVM toolchain activation state"_str));
    if (schema != u64(1)) {
        return Err(lito::SdkError::Message(
            rstd::format("LLVM toolchain activation state schema {} is not supported", schema)));
    }
    auto kind =
        rstd_try(sdk_required_string(value, "kind"_str, "LLVM toolchain activation state"_str));
    if (kind.as_str() != "lito-llvm-sdk-active"_str) {
        return Err(lito::SdkError::Message(
            rstd::format("LLVM toolchain activation state kind '{}' is not supported", kind)));
    }
    auto version =
        rstd_try(sdk_required_string(value, "version"_str, "LLVM toolchain activation state"_str));
    auto parsed_version = lito::parse_llvm_version(version.as_str());
    if (parsed_version.is_err()) {
        return Err(lito::SdkError::Message(
            rstd::format("LLVM toolchain activation state version '{}' is invalid: {}",
                         version,
                         rstd::move(parsed_version).unwrap_err())));
    }
    auto canonical = rstd::format(
        "{}.{}.{}", parsed_version->major, parsed_version->minor, parsed_version->patch);
    if (canonical.as_str() != version.as_str()) {
        return Err(lito::SdkError::Message(rstd::format(
            "LLVM toolchain activation state version '{}' is not canonical; expected '{}'",
            version,
            canonical)));
    }
    auto host_value =
        rstd_try(sdk_required_member(value, "host"_str, "LLVM toolchain activation state"_str));
    rstd_try(sdk_known_fields(
        *host_value, "LLVM toolchain activation state host"_str, { "os"_str, "architecture"_str }));
    auto os = rstd_try(
        sdk_required_string(*host_value, "os"_str, "LLVM toolchain activation state host"_str));
    if (os.as_str() != "linux"_str && os.as_str() != "macos"_str && os.as_str() != "windows"_str) {
        return Err(lito::SdkError::Message(
            rstd::format("LLVM toolchain activation state host OS '{}' is not canonical", os)));
    }
    auto architecture_text = rstd_try(sdk_required_string(
        *host_value, "architecture"_str, "LLVM toolchain activation state host"_str));
    auto architecture      = lito::system::require_architecture(architecture_text.as_str());
    if (architecture.is_err()) {
        return Err(lito::SdkError::Message(
            rstd::format("LLVM toolchain activation state architecture '{}' is not canonical",
                         architecture_text)));
    }
    auto identity = rstd_try(
        sdk_required_string(value, "descriptor-sha256"_str, "LLVM toolchain activation state"_str));
    return Ok(ActiveSdkState {
        .version = rstd::move(version),
        .host =
            lito::system::HostInfo {
                .architecture = rstd::move(architecture).unwrap(),
                .os           = rstd::move(os),
            },
        .descriptor_sha256 = rstd_try(descriptor_sha256(
            identity.as_str(), "LLVM toolchain activation state descriptor-sha256"_str)),
    });
}

auto active_marker_present(const SdkStoreLayout& layout) -> lito::SdkResult<bool> {
    auto metadata = rstd::fs::symlink_metadata(layout.active.as_path());
    if (metadata.is_ok()) return Ok(true);
    auto error = rstd::move(metadata).unwrap_err();
    if (error.kind() == rstd::io::error::ErrorKind { rstd::io::error::ErrorKind::NotFound }) {
        return Ok(false);
    }
    return Err(lito::SdkError::Io("inspect LLVM toolchain activation state"_Str,
                                  PathBuf::from(layout.active.as_path()),
                                  rstd::move(error)));
}

auto inspect_active_state(const SdkStoreLayout& layout) -> lito::SdkResult<ActiveStateInspection> {
    auto metadata = rstd::fs::symlink_metadata(layout.active.as_path());
    if (metadata.is_err()) {
        auto error = rstd::move(metadata).unwrap_err();
        if (error.kind() == rstd::io::error::ErrorKind { rstd::io::error::ErrorKind::NotFound }) {
            return Ok(ActiveStateInspection {});
        }
        return Err(lito::SdkError::Io("inspect LLVM toolchain activation state"_Str,
                                      PathBuf::from(layout.active.as_path()),
                                      rstd::move(error)));
    }
    if (! metadata->is_file() || metadata->is_symlink()) {
        return Ok(ActiveStateInspection {
            .exists = true,
            .issue  = Some(rstd::format("activation state '{}' must be an ordinary file",
                                        layout.active.as_path())),
        });
    }
    auto contents = rstd::fs::read_to_string(layout.active.as_path());
    if (contents.is_err()) {
        return Err(lito::SdkError::Io("read LLVM toolchain activation state"_Str,
                                      PathBuf::from(layout.active.as_path()),
                                      rstd::move(contents).unwrap_err()));
    }
    auto parsed = rstd::json::from_str(contents->as_str());
    if (parsed.is_err()) {
        auto error = rstd::move(parsed).unwrap_err();
        return Ok(ActiveStateInspection {
            .exists    = true,
            .removable = true,
            .issue     = Some(rstd::format(
                "cannot parse activation state '{}': {}", layout.active.as_path(), error)),
        });
    }
    auto state = parse_active_state(*parsed);
    if (state.is_err()) {
        return Ok(ActiveStateInspection {
            .exists    = true,
            .removable = true,
            .issue     = Some(rstd::format("{}", rstd::move(state).unwrap_err())),
        });
    }
    return Ok(ActiveStateInspection {
        .exists    = true,
        .removable = true,
        .state     = Some(rstd::move(state).unwrap()),
    });
}

auto write_active_state(const SdkStoreLayout& layout, const ActiveSdkState& state)
    -> lito::SdkResult<empty> {
    auto text = rstd::json::to_string(active_state_json(state),
                                      rstd::json::FormatOptions {
                                          .pretty = true,
                                          .indent = usize(2),
                                      });
    text.push_ascii('\n');
    auto written = rstd::fs::write_atomic(layout.active.as_path(), text.as_str().as_bytes());
    if (written.is_err()) {
        return Err(lito::SdkError::Io("write LLVM toolchain activation state"_Str,
                                      PathBuf::from(layout.active.as_path()),
                                      rstd::move(written).unwrap_err()));
    }
    return Ok(empty {});
}

auto remove_active_state(const SdkStoreLayout& layout) -> lito::SdkResult<empty> {
    auto removed = rstd::fs::remove_file(layout.active.as_path());
    if (removed.is_err()) {
        return Err(lito::SdkError::Io("remove LLVM toolchain activation state"_Str,
                                      PathBuf::from(layout.active.as_path()),
                                      rstd::move(removed).unwrap_err()));
    }
    return Ok(empty {});
}

auto validate_sdk_prefix(ref<rstd::path::Path> prefix) -> lito::SdkResult<empty> {
    auto metadata = rstd::fs::symlink_metadata(prefix);
    if (metadata.is_err()) {
        return Err(lito::SdkError::Io("inspect LLVM toolchain prefix"_Str,
                                      PathBuf::from(prefix),
                                      rstd::move(metadata).unwrap_err()));
    }
    if (! metadata->is_dir() || metadata->is_symlink()) {
        return Err(lito::SdkError::Message(
            rstd::format("LLVM toolchain prefix '{}' must be a real directory", prefix)));
    }
    return Ok(empty {});
}

auto llvm_tool_path(ref<rstd::path::Path> prefix, ref<rstd::path::Path> relative, ref<str> name)
    -> lito::SdkResult<PathBuf> {
    auto path     = PathBuf::from(prefix).join(relative);
    auto metadata = rstd::fs::metadata(path.as_path());
    if (metadata.is_err()) {
        return Err(
            lito::SdkError::Io((rstd::format("inspect LLVM toolchain {}", name).as_str()).into(),
                               PathBuf::from(path.as_path()),
                               rstd::move(metadata).unwrap_err()));
    }
    if (! metadata->is_file()) {
        return Err(lito::SdkError::Message(
            rstd::format("LLVM toolchain {} '{}' is not a file", name, path.as_path())));
    }
    auto canonical_prefix = rstd::fs::canonicalize(prefix);
    if (canonical_prefix.is_err()) {
        return Err(lito::SdkError::Io("resolve LLVM toolchain prefix"_Str,
                                      PathBuf::from(prefix),
                                      rstd::move(canonical_prefix).unwrap_err()));
    }
    auto canonical = rstd::fs::canonicalize(path.as_path());
    if (canonical.is_err()) {
        return Err(
            lito::SdkError::Io((rstd::format("resolve LLVM toolchain {}", name).as_str()).into(),
                               PathBuf::from(path.as_path()),
                               rstd::move(canonical).unwrap_err()));
    }
    if (canonical->as_path().strip_prefix(canonical_prefix->as_path()).is_none()) {
        return Err(lito::SdkError::Message(rstd::format(
            "LLVM toolchain {} '{}' resolves outside prefix '{}'", name, path.as_path(), prefix)));
    }
    return Ok(rstd::move(path));
}

auto llvm_project_defaults(ref<rstd::path::Path> prefix, const InstalledSdkDescriptor& descriptor)
    -> lito::SdkResult<lito::config::ProjectConfigDefaults> {
    auto tools  = lito::tools::ToolSpec {};
    tools.strip = rstd_try(llvm_tool_path(prefix, descriptor.paths.strip.as_path(), "strip"_str));
    tools.mark_configured(lito::tools::Tool::Strip);
    tools.clang_format =
        rstd_try(llvm_tool_path(prefix, descriptor.paths.format.as_path(), "format"_str));
    tools.mark_configured(lito::tools::Tool::ClangFormat);
    return Ok(lito::config::ProjectConfigDefaults {
        .tools = rstd::move(tools),
        .toolchain =
            lito::config::ToolchainSpec {
                .cc = rstd_try(
                    llvm_tool_path(prefix, descriptor.paths.cc.as_path(), "C compiler"_str)),
                .cxx = rstd_try(
                    llvm_tool_path(prefix, descriptor.paths.cxx.as_path(), "C++ compiler"_str)),
                .ld = rstd_try(
                    llvm_tool_path(prefix, descriptor.paths.linker.as_path(), "linker"_str)),
                .ar = rstd_try(
                    llvm_tool_path(prefix, descriptor.paths.archiver.as_path(), "archiver"_str)),
            },
    });
}

struct ResolvedLlvmToolchain {
    String                              version;
    String                              host;
    PathBuf                             prefix;
    String                              descriptor_sha256;
    lito::config::ProjectConfigDefaults defaults;
};

auto resolve_llvm_prefix(PathBuf                       prefix,
                         Option<ref<str>>              requested,
                         const lito::system::HostInfo& current_host)
    -> lito::SdkResult<ResolvedLlvmToolchain> {
    rstd_try(validate_sdk_prefix(prefix.as_path()));
    auto loaded = rstd_try(load_descriptor(prefix.as_path()));
    if (loaded.is_none()) {
        return Err(lito::SdkError::Message(
            rstd::format("LLVM toolchain '{}' is missing sdk.json", prefix.as_path())));
    }
    auto       descriptor = rstd::move(loaded).unwrap();
    const auto version    = descriptor.version.as_str();
    if (requested.is_some() && version != *requested) {
        return Err(lito::SdkError::Message(rstd::format(
            "LLVM toolchain descriptor version '{}' differs from requested version '{}'",
            descriptor.version,
            *requested)));
    }
    if (descriptor.host.os != current_host.os.as_str() ||
        descriptor.host.architecture != current_host.architecture) {
        return Err(
            lito::SdkError::Message(rstd::format("LLVM toolchain {} is for {}, current host is {}",
                                                 version,
                                                 host_text(descriptor.host).as_str(),
                                                 host_text(current_host).as_str())));
    }
    auto catalog = lito::load_embedded_llvm_sdk_catalog();
    if (catalog.is_err()) {
        return Err(lito::SdkError::Catalog(rstd::move(catalog).unwrap_err()));
    }
    auto release = lito::find_llvm_sdk_release(*catalog, version);
    if (release.is_some()) {
        auto artifact = lito::find_llvm_sdk_artifact(**release, current_host);
        if (artifact.is_some() &&
            ! descriptor_matches(descriptor, *catalog, **release, **artifact)) {
            return Err(lito::SdkError::Message(rstd::format(
                "LLVM toolchain {} installed artifact identity differs from repository data",
                version)));
        }
    }
    rstd_try(validate_installed_components(prefix.as_path(), descriptor.components));
    auto defaults = rstd_try(llvm_project_defaults(prefix.as_path(), descriptor));
    return Ok(ResolvedLlvmToolchain {
        .version           = descriptor.version.clone(),
        .host              = host_text(descriptor.host),
        .prefix            = rstd::move(prefix),
        .descriptor_sha256 = descriptor.identity.clone(),
        .defaults          = rstd::move(defaults),
    });
}

auto resolve_installed_sdk(const SdkStoreLayout&         layout,
                           ref<str>                      version,
                           const lito::system::HostInfo& current_host)
    -> lito::SdkResult<ResolvedLlvmToolchain> {
    return resolve_llvm_prefix(layout.version(version), Some(version), current_host);
}

auto resolve_active_state(const SdkStoreLayout&         layout,
                          const ActiveSdkState&         state,
                          const lito::system::HostInfo& current_host)
    -> lito::SdkResult<ResolvedLlvmToolchain> {
    if (state.host.os != current_host.os.as_str() ||
        state.host.architecture != current_host.architecture) {
        return Err(lito::SdkError::Message(
            rstd::format("active LLVM toolchain is for {}, current host is {}",
                         host_text(state.host).as_str(),
                         host_text(current_host).as_str())));
    }
    auto resolved = rstd_try(resolve_installed_sdk(layout, state.version.as_str(), current_host));
    if (resolved.descriptor_sha256 != state.descriptor_sha256.as_str()) {
        return Err(lito::SdkError::Message(rstd::format(
            "LLVM toolchain {} descriptor differs from activation state", state.version)));
    }
    return Ok(rstd::move(resolved));
}

auto cleanup_removing_entry(const SdkStoreLayout& layout, ref<str> version)
    -> lito::SdkResult<bool> {
    auto path     = layout.removing_area(version);
    auto metadata = rstd::fs::symlink_metadata(path.as_path());
    if (metadata.is_err()) {
        auto error = rstd::move(metadata).unwrap_err();
        if (error.kind() == rstd::io::error::ErrorKind { rstd::io::error::ErrorKind::NotFound }) {
            return Ok(false);
        }
        return Err(lito::SdkError::Io("inspect removing LLVM toolchain"_Str,
                                      PathBuf::from(path.as_path()),
                                      rstd::move(error)));
    }
    if (! metadata->is_dir() || metadata->is_symlink()) {
        return Err(lito::SdkError::Message(rstd::format(
            "removing LLVM toolchain entry '{}' must be a real directory", path.as_path())));
    }
    auto removed = rstd::fs::remove_dir_all(path.as_path());
    if (removed.is_err()) {
        return Err(lito::SdkError::Io("remove LLVM toolchain tombstone"_Str,
                                      PathBuf::from(path.as_path()),
                                      rstd::move(removed).unwrap_err()));
    }
    return Ok(true);
}

struct SdkAcquisitionObserver {
    lito::DistributionKind     sdk { lito::DistributionKind::Llvm };
    ref<str>                   version;
    Option<lito::SdkEventSink> sink;
};

void observe_sdk_acquisition(void*                                             raw,
                             const lito::tools::acquisition::AcquisitionEvent& event) noexcept {
    auto& observer = *static_cast<SdkAcquisitionObserver*>(raw);
    if (observer.sink.is_none() || observer.sink->notify == nullptr) return;
    observer.sink->notify(
        observer.sink->context,
        lito::SdkEvent {
            .sdk         = observer.sdk,
            .kind        = event.kind == lito::tools::acquisition::AcquisitionEventKind::Fetch
                               ? lito::SdkEventKind::Fetch
                               : lito::SdkEventKind::Extract,
            .version     = observer.version,
            .source      = event.source,
            .destination = event.destination,
        });
}

class SdkStagingDirectory {
    PathBuf path_;
    bool    cleanup_ { false };

public:
    explicit SdkStagingDirectory(PathBuf path): path_(rstd::move(path)) {}
    SdkStagingDirectory(const SdkStagingDirectory&)                    = delete;
    auto operator=(const SdkStagingDirectory&) -> SdkStagingDirectory& = delete;
    ~SdkStagingDirectory() {
        if (cleanup_) (void)rstd::fs::remove_dir_all(path_.as_path());
    }

    auto path() const -> const PathBuf& { return path_; }

    auto prepare() -> lito::SdkResult<empty> {
        auto present = rstd::fs::exists(path_.as_path());
        if (present.is_err())
            return Err(lito::SdkError::Io(
                "inspect SDK staging"_Str, path_.clone(), rstd::move(present).unwrap_err()));
        if (*present) {
            auto cleared = rstd::fs::remove_dir_all(path_.as_path());
            if (cleared.is_err())
                return Err(lito::SdkError::Io(
                    "clear SDK staging"_Str, path_.clone(), rstd::move(cleared).unwrap_err()));
        }
        auto created = rstd::fs::create_dir_all(path_.as_path());
        if (created.is_err())
            return Err(lito::SdkError::Io(
                "create SDK staging"_Str, path_.clone(), rstd::move(created).unwrap_err()));
        cleanup_ = true;
        return Ok(empty {});
    }

    template<typename Archive>
    auto extract(const Archive&             archive,
                 SdkAcquisitionObserver     observer,
                 lito::tools::ToolResolver& resolver) -> lito::SdkResult<PathBuf> {
        const auto android = observer.sdk == lito::DistributionKind::AndroidNdk;
        const auto windows = observer.sdk == lito::DistributionKind::Windows;
        const auto command = windows   ? "sdk windows install"_str
                             : android ? "sdk android-ndk install"_str
                                       : "toolchain llvm install"_str;
        const auto label   = windows   ? "windows-compiler-runtime"_str
                             : android ? "android-ndk"_str
                                       : "llvm-sdk"_str;
        const auto sink    = lito::tools::acquisition::AcquisitionEventSink {
            .context = rstd::addressof(observer),
            .notify  = observe_sdk_acquisition,
        };
        auto extraction = lito::tools::command_tool_requirement(
            lito::tools::HostToolCapability::ArchiveExtraction, command);
        auto requests = Vec<lito::tools::acquisition::VerifiedArchiveRequest>::make();
        requests.push(lito::tools::acquisition::VerifiedArchiveRequest {
            .label                = rstd::format("{}@{}", label, observer.version),
            .url                  = archive.url.fetch_url()->clone(),
            .sha256               = archive.sha256.clone(),
            .expected_size        = Some(u64(archive.size.to_primitive())),
            .download_requirement = lito::tools::command_tool_requirement(
                lito::tools::HostToolCapability::HttpDownload, command),
            .extraction_requirement = extraction.clone(),
        });
        auto files = lito::tools::acquisition::acquire_verified_files(
            rstd::move(requests), usize(1), resolver, resolver.environment(), false, sink);
        if (files.is_err()) return Err(lito::SdkError::Acquisition(rstd::move(files).unwrap_err()));
        auto extractor = lito::tools::acquisition::select_archive_extractor(resolver, extraction);
        if (extractor.is_err())
            return Err(lito::SdkError::Acquisition(rstd::move(extractor).unwrap_err()));

        cleanup_ = true;
        auto extracted =
            lito::tools::acquisition::extract_verified_archive(rstd::move((*files)[usize {}]),
                                                               path_.as_path(),
                                                               Some(archive.root.as_str().unwrap()),
                                                               *extractor,
                                                               resolver.environment(),
                                                               sink);
        if (extracted.is_err())
            return Err(lito::SdkError::Acquisition(rstd::move(extracted).unwrap_err()));
        return Ok(rstd::move(extracted->root));
    }

    auto
    publish(const PathBuf& directory, const PathBuf& prefix, ref<str> descriptor, ref<str> name)
        -> lito::SdkResult<empty> {
        auto path    = directory.join(PathBuf::from("sdk.json"_str).as_path());
        auto written = rstd::fs::write_atomic(path.as_path(), descriptor.as_bytes());
        if (written.is_err()) {
            return Err(lito::SdkError::Io(rstd::format("write {} descriptor", name),
                                          rstd::move(path),
                                          rstd::move(written).unwrap_err()));
        }
        auto published = rstd::fs::rename(directory.as_path(), prefix.as_path());
        if (published.is_err()) {
            return Err(lito::SdkError::Io(rstd::format("publish {}", name),
                                          prefix.clone(),
                                          rstd::move(published).unwrap_err()));
        }
        cleanup_ = directory.as_path() != path_.as_path();
        return Ok(empty {});
    }
};

auto emit_sdk_event(const Option<lito::SdkEventSink>& observer,
                    lito::SdkEventKind                kind,
                    ref<str>                          version,
                    ref<str>                          source,
                    ref<rstd::path::Path>             destination,
                    lito::DistributionKind            sdk = lito::DistributionKind::Llvm) -> void {
    if (observer.is_none() || observer->notify == nullptr) return;
    observer->notify(observer->context,
                     lito::SdkEvent {
                         .sdk         = sdk,
                         .kind        = kind,
                         .version     = version,
                         .source      = source,
                         .destination = destination,
                     });
}

auto sdk_tool_version(ref<rstd::path::Path>                           executable,
                      ref<str>                                        description,
                      const lito::system::ResolvedProcessEnvironment& environment)
    -> lito::SdkResult<String> {
    auto command = Vec<String>::make();
    auto pushed  = lito::toolchain::command::push_path(command, executable);
    if (pushed.is_err()) {
        return Err(lito::SdkError::Toolchain(rstd::move(pushed).unwrap_err()));
    }
    lito::toolchain::command::push_option(command, "--version"_str);
    auto version =
        lito::toolchain::command::tool_output(rstd::move(command), description, environment);
    if (version.is_err()) {
        return Err(lito::SdkError::Toolchain(rstd::move(version).unwrap_err()));
    }
    return Ok(rstd::move(version).unwrap());
}

struct SdkComponentBuildObserver {
    ref<str>                   version;
    ref<str>                   component;
    Option<lito::SdkEventSink> sink;
};

void observe_component_build(void* raw, const lito::BuildEvent& event) noexcept {
    if (event.completed) return;
    auto& observer = *static_cast<SdkComponentBuildObserver*>(raw);
    if (event.kind == lito::BuildEventKind::Fetch) {
        emit_sdk_event(observer.sink,
                       lito::SdkEventKind::Fetch,
                       observer.version,
                       observer.component,
                       event.path);
        return;
    }
    if (event.kind == lito::BuildEventKind::Extract) {
        emit_sdk_event(observer.sink,
                       lito::SdkEventKind::Extract,
                       observer.version,
                       observer.component,
                       event.path);
    }
}

auto checked_source_file(ref<rstd::path::Path> root,
                         ref<rstd::path::Path> relative,
                         ref<str>              context) -> lito::SdkResult<PathBuf> {
    auto requested = PathBuf::from(root).join(relative);
    auto resolved  = rstd::fs::canonicalize(requested.as_path());
    if (resolved.is_err()) {
        return Err(lito::SdkError::Io((context).into(),
                                      PathBuf::from(requested.as_path()),
                                      rstd::move(resolved).unwrap_err()));
    }
    if (resolved->as_path().strip_prefix(root).is_none()) {
        return Err(lito::SdkError::Message(
            rstd::format("{} '{}' escapes external source root '{}'", context, relative, root)));
    }
    auto metadata = rstd::fs::symlink_metadata(resolved->as_path());
    if (metadata.is_err()) {
        return Err(lito::SdkError::Io((context).into(),
                                      PathBuf::from(resolved->as_path()),
                                      rstd::move(metadata).unwrap_err()));
    }
    if (! metadata->is_file() || metadata->is_symlink()) {
        return Err(lito::SdkError::Message(
            rstd::format("{} '{}' must be an ordinary file", context, resolved->as_path())));
    }
    return Ok(rstd::move(resolved).unwrap());
}

auto installed_file_record(ref<rstd::path::Path> root, ref<rstd::path::Path> relative)
    -> lito::SdkResult<InstalledFileRecord> {
    auto path     = PathBuf::from(root).join(relative);
    auto metadata = rstd::fs::symlink_metadata(path.as_path());
    if (metadata.is_err()) {
        return Err(lito::SdkError::Io("inspect installed SDK file"_Str,
                                      PathBuf::from(path.as_path()),
                                      rstd::move(metadata).unwrap_err()));
    }
    if (! metadata->is_file() || metadata->is_symlink()) {
        return Err(lito::SdkError::Message(
            rstd::format("installed SDK file '{}' must be an ordinary file", path.as_path())));
    }
    auto contents = rstd::fs::read(path.as_path());
    if (contents.is_err()) {
        return Err(lito::SdkError::Io("read installed SDK file"_Str,
                                      PathBuf::from(path.as_path()),
                                      rstd::move(contents).unwrap_err()));
    }
    return Ok(InstalledFileRecord {
        .path   = PathBuf::from(relative),
        .size   = metadata->size(),
        .sha256 = rstd_try(licrypto::sha256_digest(contents->as_slice())),
    });
}

auto install_runtime_component(const lito::LlvmSdkRuntimeComponent&            component,
                               const EmbeddedSdkRecipe&                        recipe,
                               ref<str>                                        sdk_version,
                               ref<rstd::path::Path>                           sdk_root,
                               const lito::SdkInstallRequest&                  request,
                               const lito::config::ToolchainSpec&              bootstrap_toolchain,
                               lito::tools::ToolResolver&                      resolver,
                               const lito::system::ResolvedProcessEnvironment& environment)
    -> lito::SdkResult<InstalledRuntimeComponent> {
    auto component_recipe = lito::llvm_sdk_runtime_recipe_name(component.recipe);
    if (component_recipe != recipe.id.as_str() || component.version != recipe.version.as_str()) {
        return Err(lito::SdkError::Message(
            rstd::format("runtime component '{}@{}' selected recipe '{}', expected '{}@{}'",
                         component.name.as_str(),
                         component.version.as_str(),
                         component_recipe,
                         recipe.id.as_str(),
                         recipe.version.as_str())));
    }
    auto components_root = PathBuf::from(sdk_root).join(PathBuf::from(".components"_str).as_path());
    auto component_root  = components_root.join(PathBuf::from(component.name.as_str()).as_path());
    auto recipe_root     = component_root.join(PathBuf::from("recipe"_str).as_path());
    auto created         = rstd::fs::create_dir_all(component_root.as_path());
    if (created.is_err()) {
        return Err(lito::SdkError::Io("create SDK component work directory"_Str,
                                      PathBuf::from(component_root.as_path()),
                                      rstd::move(created).unwrap_err()));
    }
    auto materialized = lito::source::materialize_source_tree(recipe.tree, recipe_root.as_path());
    if (materialized.is_err()) {
        return Err(lito::SdkError::SourceTree(rstd::move(materialized).unwrap_err()));
    }
    auto profile = lito::manifest::parse_build_profile(recipe.profile.as_str());
    if (profile.is_err()) {
        return Err(lito::SdkError::Message(
            rstd::format("embedded SDK recipe '{}' has invalid profile '{}': {}",
                         recipe.id.as_str(),
                         recipe.profile.as_str(),
                         rstd::move(profile).unwrap_err())));
    }
    auto build_observer = SdkComponentBuildObserver {
        .version   = sdk_version,
        .component = component.name.as_str(),
        .sink      = request.observer,
    };
    auto packages = Vec<String>::make();
    packages.push(recipe.package.clone());
    emit_sdk_event(request.observer,
                   lito::SdkEventKind::Build,
                   sdk_version,
                   component.name.as_str(),
                   component_root.as_path());
    auto build = lito::build_with_environment(
        lito::BuildRequest {
            .selection =
                lito::package::PackageSelection {
                    .root     = recipe_root.clone(),
                    .packages = rstd::move(packages),
                },
            .build_directory = component_root.join(PathBuf::from("build"_str).as_path()),
            .tools           = request.tools.clone(),
            .configuration =
                lito::config::BuildConfigurationRequest {
                    .toolchain         = bootstrap_toolchain.clone(),
                    .standard_library  = lito::config::StandardLibrarySelection::Libcxx,
                    .bmi_mode          = lito::cpp::BmiMode::Reduced,
                    .language_standard = "c++20"_Str,
                },
            .profile  = Some(rstd::move(profile).unwrap()),
            .observer = Some(lito::BuildEventSink {
                .context = rstd::addressof(build_observer),
                .notify  = observe_component_build,
            }),
        },
        environment);
    if (build.is_err()) return Err(lito::SdkError::Build(rstd::move(build).unwrap_err()));

    const lito::BuiltArtifact* archive = nullptr;
    for (const auto& artifact : build->product.artifacts) {
        if (artifact.kind != lito::cpp::ArtifactKind::StaticLibrary ||
            artifact.target.package != recipe.package.as_str() ||
            artifact.target.kind != lito::package::PackageTargetKind::Library ||
            artifact.target.name != recipe.target.as_str()) {
            continue;
        }
        if (archive != nullptr) {
            return Err(lito::SdkError::Message(
                rstd::format("embedded SDK recipe '{}' produced duplicate static target '{}'",
                             recipe.id.as_str(),
                             recipe.target.as_str())));
        }
        archive = rstd::addressof(artifact);
    }
    if (archive == nullptr) {
        return Err(lito::SdkError::Message(
            rstd::format("embedded SDK recipe '{}' did not produce static target '{}'",
                         recipe.id.as_str(),
                         recipe.target.as_str())));
    }
    auto archive_input = lito::artifact_file(*archive, lito::ArtifactFileRole::LinkInput);
    if (archive_input.is_none()) {
        return Err(lito::SdkError::Message(
            rstd::format("embedded SDK recipe '{}' static target '{}' has no link input",
                         recipe.id.as_str(),
                         recipe.target.as_str())));
    }
    const lito::ExternalSourceProvenance* source = nullptr;
    for (const auto& candidate : build->external_source_provenance) {
        if (candidate.package != recipe.package.as_str() ||
            candidate.name != recipe.external_source.as_str()) {
            continue;
        }
        if (source != nullptr) {
            return Err(lito::SdkError::Message(
                rstd::format("embedded SDK recipe '{}' resolved duplicate external source '{}'",
                             recipe.id.as_str(),
                             recipe.external_source.as_str())));
        }
        source = rstd::addressof(candidate);
    }
    if (source == nullptr) {
        return Err(lito::SdkError::Message(
            rstd::format("embedded SDK recipe '{}' did not resolve external source '{}'",
                         recipe.id.as_str(),
                         recipe.external_source.as_str())));
    }
    auto version_script = rstd_try(checked_source_file(source->materialized_root.as_path(),
                                                       recipe.version_script.as_path(),
                                                       "resolve libxml2 version script"_str));
    auto license        = rstd_try(checked_source_file(source->materialized_root.as_path(),
                                                       recipe.license.as_path(),
                                                       "resolve libxml2 license"_str));
    auto toolchain      = lito::ClangToolchain::create(bootstrap_toolchain, environment);
    if (toolchain.is_err()) {
        return Err(lito::SdkError::Toolchain(rstd::move(toolchain).unwrap_err()));
    }
    if (toolchain->ld_path().starts_with(sdk_root)) {
        return Err(lito::SdkError::Message(
            "bootstrap linker must not come from the LLVM toolchain being installed"_Str));
    }
    auto archiver_version = rstd_try(
        sdk_tool_version(toolchain->ar_path(), "bootstrap archiver --version"_str, environment));
    auto strip_tool = resolver.resolve(lito::tools::Tool::Strip);
    if (strip_tool.is_err()) {
        return Err(lito::SdkError::Tools(rstd::move(strip_tool).unwrap_err()));
    }
    auto strip_version = rstd_try(sdk_tool_version(
        strip_tool->executable.as_path(), "bootstrap strip --version"_str, environment));
    auto linked_file =
        component_root.join(PathBuf::from(component.file.as_path().file_name().unwrap()).as_path());
    emit_sdk_event(request.observer,
                   lito::SdkEventKind::Link,
                   sdk_version,
                   component.name.as_str(),
                   linked_file.as_path());
    auto linked = toolchain->link_elf_shared_library(lito::ElfSharedLibraryLinkRequest {
        .output = linked_file.clone(),
        .archive =
            lito::LinkArchive {
                .path = (**archive_input).path.clone(),
                .mode = lito::LinkArchiveMode::Whole,
            },
        .soname            = component.soname.clone(),
        .version_script    = rstd::move(version_script),
        .working_directory = component_root.clone(),
        // Upstream libxml2.syms includes optional modules omitted by the minimal build.
        .allow_missing_version_symbols = true,
    });
    if (linked.is_err()) return Err(lito::SdkError::Toolchain(rstd::move(linked).unwrap_err()));
    auto link_identity = rstd_try(licrypto::sha256_hex(linked->link_identity.as_str()));
    auto stripped      = toolchain->strip_artifact(linked_file.as_path(),
                                                   strip_tool->executable.as_path(),
                                                   lito::artifact::StripMode::Symbols,
                                                   component_root.as_path());
    if (stripped.is_err()) {
        return Err(lito::SdkError::Toolchain(rstd::move(stripped).unwrap_err()));
    }

    auto installed_file   = PathBuf::from(sdk_root).join(component.file.as_path());
    auto installed_parent = installed_file.as_path().parent().unwrap();
    created               = rstd::fs::create_dir_all(installed_parent);
    if (created.is_err()) {
        return Err(lito::SdkError::Io("create SDK runtime directory"_Str,
                                      PathBuf::from(installed_parent),
                                      rstd::move(created).unwrap_err()));
    }
    auto copied = rstd::fs::copy(linked_file.as_path(), installed_file.as_path());
    if (copied.is_err()) {
        return Err(lito::SdkError::Io("install SDK runtime"_Str,
                                      PathBuf::from(installed_file.as_path()),
                                      rstd::move(copied).unwrap_err()));
    }
    auto target_name = installed_file.as_path().file_name().unwrap();
    for (const auto& link : component.links) {
        auto link_path = PathBuf::from(sdk_root).join(link.as_path());
        auto linked =
            rstd::fs::soft_link(PathBuf::from(target_name).as_path(), link_path.as_path());
        if (linked.is_err()) {
            return Err(lito::SdkError::Io("install SDK runtime link"_Str,
                                          PathBuf::from(link_path.as_path()),
                                          rstd::move(linked).unwrap_err()));
        }
    }
    auto installed_license = PathBuf::from(sdk_root).join(component.license.as_path());
    auto license_parent    = installed_license.as_path().parent().unwrap();
    created                = rstd::fs::create_dir_all(license_parent);
    if (created.is_err()) {
        return Err(lito::SdkError::Io("create SDK license directory"_Str,
                                      PathBuf::from(license_parent),
                                      rstd::move(created).unwrap_err()));
    }
    copied = rstd::fs::copy(license.as_path(), installed_license.as_path());
    if (copied.is_err()) {
        return Err(lito::SdkError::Io("install SDK license"_Str,
                                      PathBuf::from(installed_license.as_path()),
                                      rstd::move(copied).unwrap_err()));
    }
    emit_sdk_event(request.observer,
                   lito::SdkEventKind::Install,
                   sdk_version,
                   component.name.as_str(),
                   installed_file.as_path());
    auto links = Vec<InstalledLinkRecord>::with_capacity(component.links.len());
    for (const auto& link : component.links) {
        links.push(InstalledLinkRecord {
            .path   = link.clone(),
            .target = PathBuf::from(target_name),
        });
    }
    auto linker_version = toolchain->linker_identity().version.as_str();
    auto newline        = linker_version.find("\n"_str);
    if (newline.is_some()) linker_version = linker_version.split_at(*newline).get<0>();
    return Ok(InstalledRuntimeComponent {
        .name             = component.name.clone(),
        .version          = component.version.clone(),
        .recipe           = recipe.id.clone(),
        .recipe_digest    = recipe.digest.clone(),
        .source_identity  = source->stable_source_identity.clone(),
        .runtime          = rstd_try(installed_file_record(sdk_root, component.file.as_path())),
        .links            = rstd::move(links),
        .license          = rstd_try(installed_file_record(sdk_root, component.license.as_path())),
        .compiler_version = build->compiler.c_version.clone(),
        .compiler_target  = build->compiler.target.clone(),
        .linker_family =
            String::make(lito::linker_family_name(toolchain->linker_identity().family)),
        .linker_version   = String::make(linker_version),
        .archiver_version = rstd::move(archiver_version),
        .strip_version    = rstd::move(strip_version),
        .link_identity    = rstd::move(link_identity),
    });
}

auto installed_list_entry(ref<str>            version,
                          ref<str>            host,
                          lito::SdkListStatus status,
                          PathBuf             prefix,
                          Option<String>      issue = None()) -> lito::SdkListEntry {
    return lito::SdkListEntry {
        .version = String::make(version),
        .host    = String::make(host),
        .status  = status,
        .prefix  = Some(rstd::move(prefix)),
        .issue   = rstd::move(issue),
    };
}

auto scan_installed(const SdkStoreLayout& layout, const lito::system::HostInfo& current_host)
    -> lito::SdkResult<Vec<lito::SdkListEntry>> {
    auto result   = Vec<lito::SdkListEntry>::make();
    auto metadata = rstd::fs::symlink_metadata(layout.root.as_path());
    if (metadata.is_err()) {
        auto error = rstd::move(metadata).unwrap_err();
        if (error.kind() == rstd::io::error::ErrorKind { rstd::io::error::ErrorKind::NotFound }) {
            return Ok(rstd::move(result));
        }
        return Err(lito::SdkError::Io("inspect LLVM toolchain store"_Str,
                                      PathBuf::from(layout.root.as_path()),
                                      rstd::move(error)));
    }
    if (! metadata->is_dir() || metadata->is_symlink()) {
        return Err(lito::SdkError::Message(rstd::format(
            "LLVM toolchain store '{}' must be a real directory", layout.root.as_path())));
    }
    auto opened = rstd::fs::read_dir(layout.root.as_path());
    if (opened.is_err()) {
        return Err(lito::SdkError::Io("read LLVM toolchain store"_Str,
                                      PathBuf::from(layout.root.as_path()),
                                      rstd::move(opened).unwrap_err()));
    }
    auto entries = rstd::move(opened).unwrap();
    for (auto next : entries) {
        if (next.is_err()) {
            return Err(lito::SdkError::Io("read LLVM toolchain store"_Str,
                                          PathBuf::from(layout.root.as_path()),
                                          rstd::move(next).unwrap_err()));
        }
        auto entry = rstd::move(next).unwrap();
        auto name  = entry.file_name().as_os_str().to_string_lossy();
        if (name.as_str().starts_with("."_str)) continue;
        auto path = entry.path();
        auto type = entry.file_type();
        if (type.is_err()) {
            return Err(lito::SdkError::Io("inspect LLVM toolchain entry"_Str,
                                          PathBuf::from(path.as_path()),
                                          rstd::move(type).unwrap_err()));
        }
        if (! type->is_dir()) {
            result.push(installed_list_entry(name.as_str(),
                                             "unknown"_str,
                                             lito::SdkListStatus::Invalid,
                                             rstd::move(path),
                                             Some("version entry is not a directory"_Str)));
            continue;
        }
        auto descriptor = load_descriptor(path.as_path());
        if (descriptor.is_err()) {
            result.push(installed_list_entry(
                name.as_str(),
                "unknown"_str,
                lito::SdkListStatus::Invalid,
                rstd::move(path),
                Some(rstd::format("{}", rstd::move(descriptor).unwrap_err()))));
            continue;
        }
        if (descriptor->is_none()) {
            result.push(installed_list_entry(name.as_str(),
                                             "unknown"_str,
                                             lito::SdkListStatus::Invalid,
                                             rstd::move(path),
                                             Some("sdk.json is missing"_Str)));
            continue;
        }
        auto value = rstd::move(descriptor).unwrap().unwrap();
        if (value.version.as_str() != name.as_str()) {
            result.push(installed_list_entry(
                name.as_str(),
                host_text(value.host).as_str(),
                lito::SdkListStatus::Invalid,
                rstd::move(path),
                Some(rstd::format("descriptor version is '{}'", value.version.as_str()))));
            continue;
        }
        if (value.host.os != current_host.os.as_str() ||
            value.host.architecture != current_host.architecture) {
            result.push(installed_list_entry(
                value.version.as_str(),
                host_text(value.host).as_str(),
                lito::SdkListStatus::Invalid,
                rstd::move(path),
                Some(rstd::format("descriptor host differs from current host {}",
                                  host_text(current_host).as_str()))));
            continue;
        }
        result.push(installed_list_entry(value.version.as_str(),
                                         host_text(value.host).as_str(),
                                         lito::SdkListStatus::InstalledUnavailable,
                                         rstd::move(path)));
    }
    return Ok(rstd::move(result));
}

auto sort_list_entries(Vec<lito::SdkListEntry>& entries) -> void {
    rstd::slice_::sort_unstable_by(
        entries.as_mut_slice().as_mut_ref(),
        [](const lito::SdkListEntry& left, const lito::SdkListEntry& right) {
            auto left_version  = lito::parse_llvm_version(left.version.as_str());
            auto right_version = lito::parse_llvm_version(right.version.as_str());
            if (left_version.is_ok() && right_version.is_ok()) {
                return lito::llvm_version_less(*right_version, *left_version);
            }
            if (left_version.is_ok()) return true;
            if (right_version.is_ok()) return false;
            return left.version > right.version;
        });
}

struct ActiveListSelection {
    Option<String> version;
    Option<String> issue;
};

auto active_list_selection(const SdkStoreLayout& layout, const lito::system::HostInfo& current_host)
    -> lito::SdkResult<ActiveListSelection> {
    if (! rstd_try(active_marker_present(layout))) return Ok(ActiveListSelection {});
    auto active_lock = rstd_try(acquire_active_lock(layout, rstd::fs::FileLockMode::Shared));
    (void)active_lock;
    auto inspection = rstd_try(inspect_active_state(layout));
    if (inspection.issue.is_some()) {
        return Ok(ActiveListSelection {
            .issue = Some(rstd::move(inspection.issue).unwrap()),
        });
    }
    if (inspection.state.is_none()) return Ok(ActiveListSelection {});
    auto version_lock = rstd_try(acquire_version_lock(
        layout, inspection.state->version.as_str(), rstd::fs::FileLockMode::Shared));
    (void)version_lock;
    auto resolved = resolve_active_state(layout, *inspection.state, current_host);
    if (resolved.is_err()) {
        return Ok(ActiveListSelection {
            .issue = Some(rstd::format("{}", rstd::move(resolved).unwrap_err())),
        });
    }
    return Ok(ActiveListSelection {
        .version = Some(resolved->version.clone()),
    });
}

namespace lito
{

LlvmToolchainLease::LlvmToolchainLease(String                              version,
                                       String                              host,
                                       PathBuf                             prefix,
                                       lito::config::ProjectConfigDefaults defaults,
                                       Option<rstd::fs::FileLock>          lock) noexcept
    : m_version(rstd::move(version)),
      m_host(rstd::move(host)),
      m_prefix(rstd::move(prefix)),
      m_defaults(rstd::move(defaults)),
      m_lock(rstd::move(lock)) {
}

auto LlvmToolchainLease::project_defaults() const -> lito::config::ProjectConfigDefaults {
    return m_defaults.clone();
}

static auto llvm_distributions() -> SdkResult<LlvmSdkCatalog> {
    auto catalog = load_embedded_llvm_sdk_catalog();
    if (catalog.is_err()) return Err(SdkError::Catalog(rstd::move(catalog).unwrap_err()));
    return Ok(rstd::move(catalog).unwrap());
}

auto list_llvm_sdks() -> SdkResult<SdkListSummary> {
    auto catalog = rstd_try(llvm_distributions());
    auto host    = lito::system::detect_host_info();
    if (host.is_err()) return Err(SdkError::Platform(rstd::move(host).unwrap_err()));
    auto layout    = rstd_try(sdk_store_layout("llvm"_str));
    auto installed = rstd_try(scan_installed(layout, *host));
    auto active    = rstd_try(active_list_selection(layout, *host));

    auto entries = Vec<SdkListEntry>::make();
    for (const auto& release : catalog.releases) {
        auto artifact = find_llvm_sdk_artifact(release, *host);
        if (artifact.is_none()) continue;
        SdkListEntry* existing = nullptr;
        for (auto& candidate : installed) {
            if (candidate.version == release.version.text.as_str()) {
                existing = rstd::addressof(candidate);
                break;
            }
        }
        if (existing == nullptr) {
            entries.push(SdkListEntry {
                .version = release.version.text.clone(),
                .host    = host_text(*host),
                .status  = SdkListStatus::Available,
            });
            continue;
        }
        if (existing->status != SdkListStatus::Invalid) {
            auto descriptor = load_descriptor(existing->prefix->as_path());
            if (descriptor.is_err() || descriptor->is_none() ||
                ! descriptor_matches(**descriptor, catalog, release, **artifact)) {
                existing->status = SdkListStatus::Invalid;
                existing->issue  = Some("installed artifact identity differs from catalog"_Str);
            } else {
                existing->status = SdkListStatus::Installed;
            }
        }
        entries.push(rstd::move(*existing));
        existing->version = String::make();
    }
    for (auto& entry : installed) {
        if (! entry.version.is_empty()) entries.push(rstd::move(entry));
    }
    if (active.version.is_some()) {
        auto matched = false;
        for (auto& entry : entries) {
            if (entry.version == active.version->as_str()) {
                entry.active = true;
                matched      = true;
                break;
            }
        }
        if (! matched) {
            active.issue = Some(rstd::format(
                "LLVM toolchain {} is missing from installed inventory", *active.version));
        }
    }
    sort_list_entries(entries);
    return Ok(SdkListSummary {
        .host         = host_text(*host),
        .entries      = rstd::move(entries),
        .active_issue = rstd::move(active.issue),
    });
}

auto activate_llvm_sdk(SdkActivateRequest request) -> SdkResult<SdkActivateSummary> {
    (void)rstd_try(canonical_sdk_version(request.version.as_str()));
    auto host = lito::system::detect_host_info();
    if (host.is_err()) return Err(SdkError::Platform(rstd::move(host).unwrap_err()));
    auto layout      = rstd_try(sdk_store_layout("llvm"_str));
    auto active_lock = rstd_try(acquire_active_lock(layout, rstd::fs::FileLockMode::Exclusive));
    (void)active_lock;
    auto current = rstd_try(inspect_active_state(layout));
    if (current.exists && ! current.removable) {
        return Err(lito::SdkError::Message(current.issue.is_some()
                                               ? rstd::move(current.issue).unwrap()
                                               : "LLVM toolchain activation state is invalid"_Str));
    }
    auto version_lock = rstd_try(
        acquire_version_lock(layout, request.version.as_str(), rstd::fs::FileLockMode::Shared));
    (void)version_lock;
    auto resolved  = rstd_try(resolve_installed_sdk(layout, request.version.as_str(), *host));
    auto unchanged = current.state.is_some() &&
                     current.state->version == resolved.version.as_str() &&
                     current.state->host.os == host->os.as_str() &&
                     current.state->host.architecture == host->architecture &&
                     current.state->descriptor_sha256 == resolved.descriptor_sha256.as_str();
    if (! unchanged) {
        rstd_try(write_active_state(layout,
                                    ActiveSdkState {
                                        .version           = resolved.version.clone(),
                                        .host              = host->clone(),
                                        .descriptor_sha256 = resolved.descriptor_sha256.clone(),
                                    }));
    }
    return Ok(SdkActivateSummary {
        .version   = rstd::move(resolved.version),
        .host      = rstd::move(resolved.host),
        .prefix    = rstd::move(resolved.prefix),
        .unchanged = unchanged,
    });
}

auto deactivate_llvm_sdk() -> SdkResult<SdkDeactivateSummary> {
    auto layout      = rstd_try(sdk_store_layout("llvm"_str));
    auto active_lock = rstd_try(acquire_active_lock(layout, rstd::fs::FileLockMode::Exclusive));
    (void)active_lock;
    auto current = rstd_try(inspect_active_state(layout));
    if (! current.exists) {
        return Ok(SdkDeactivateSummary {
            .unchanged = true,
        });
    }
    if (! current.removable) {
        return Err(lito::SdkError::Message(current.issue.is_some()
                                               ? rstd::move(current.issue).unwrap()
                                               : "LLVM toolchain activation state is invalid"_Str));
    }
    auto summary = SdkDeactivateSummary {
        .invalid_state = current.state.is_none(),
    };
    if (current.state.is_some()) {
        summary.version = Some(current.state->version.clone());
        summary.host    = Some(host_text(current.state->host));
        summary.prefix  = Some(layout.version(current.state->version.as_str()));
    }
    rstd_try(remove_active_state(layout));
    return Ok(rstd::move(summary));
}

auto acquire_active_llvm_sdk() -> SdkResult<Option<LlvmToolchainLease>> {
    auto layout = rstd_try(sdk_store_layout("llvm"_str));
    if (! rstd_try(active_marker_present(layout))) return Ok(None());
    auto active_lock = rstd_try(acquire_active_lock(layout, rstd::fs::FileLockMode::Shared));
    (void)active_lock;
    auto current = rstd_try(inspect_active_state(layout));
    if (current.issue.is_some()) {
        return Err(lito::SdkError::Message(rstd::move(current.issue).unwrap()));
    }
    if (current.state.is_none()) return Ok(None());
    auto host = lito::system::detect_host_info();
    if (host.is_err()) return Err(SdkError::Platform(rstd::move(host).unwrap_err()));
    auto version_lock = rstd_try(acquire_version_lock(
        layout, current.state->version.as_str(), rstd::fs::FileLockMode::Shared));
    auto resolved     = rstd_try(resolve_active_state(layout, *current.state, *host));
    return Ok(Some(LlvmToolchainLease(rstd::move(resolved.version),
                                      rstd::move(resolved.host),
                                      rstd::move(resolved.prefix),
                                      rstd::move(resolved.defaults),
                                      Some(rstd::move(version_lock)))));
}

auto acquire_llvm_toolchain(const config::DistributionSource& source)
    -> SdkResult<LlvmToolchainLease> {
    auto host = lito::system::detect_host_info();
    if (host.is_err()) return Err(SdkError::Platform(rstd::move(host).unwrap_err()));
    auto lock      = Option<rstd::fs::FileLock> {};
    auto prefix    = PathBuf {};
    auto requested = Option<ref<str>> {};
    if (source.is_Managed()) {
        auto version = source.as_Managed().version.as_str();
        (void)rstd_try(canonical_sdk_version(version));
        auto layout = rstd_try(sdk_store_layout("llvm"_str));
        lock =
            Some(rstd_try(acquire_version_lock(layout, version, rstd::fs::FileLockMode::Shared)));
        prefix    = layout.version(version);
        requested = Some(version);
    } else {
        prefix = source.as_Directory().path.clone();
    }
    auto resolved = rstd_try(resolve_llvm_prefix(rstd::move(prefix), requested, *host));
    return Ok(LlvmToolchainLease(rstd::move(resolved.version),
                                 rstd::move(resolved.host),
                                 rstd::move(resolved.prefix),
                                 rstd::move(resolved.defaults),
                                 rstd::move(lock)));
}

auto resolve_project_toolchains(config::ProjectConfig& project, bool build_command)
    -> SdkResult<ProjectToolchainLeases> {
    auto       leases = ProjectToolchainLeases {};
    const bool pinned = project.llvm.is_some();
    if (pinned) {
        leases.llvm = Some(rstd_try(acquire_llvm_toolchain(*project.llvm)));
    } else {
        leases.llvm = rstd_try(acquire_active_llvm_sdk());
    }
    if (leases.llvm.is_some()) {
        auto  defaults   = leases.llvm->project_defaults();
        auto& host_tools = project.tools;
        auto& spec       = project.toolchain;
        if (! host_tools.explicitly_configured(tools::Tool::Strip)) {
            host_tools.strip = rstd::move(defaults.tools.strip);
            host_tools.mark_configured(tools::Tool::Strip);
        }
        if (! host_tools.explicitly_configured(tools::Tool::ClangFormat)) {
            host_tools.clang_format = rstd::move(defaults.tools.clang_format);
            host_tools.mark_configured(tools::Tool::ClangFormat);
        }
        spec.apply_llvm_defaults(rstd::move(defaults.toolchain), pinned);
    }
    if (build_command && project.build_target.is_Android() && project.toolchain.sdk.is_none()) {
        leases.android = rstd_try(acquire_active_android_ndk());
        if (leases.android.is_some())
            project.toolchain.sdk = leases.android->project_defaults().toolchain.sdk;
    }
    return Ok(rstd::move(leases));
}

auto uninstall_llvm_sdk(SdkUninstallRequest request) -> SdkResult<SdkUninstallSummary> {
    (void)rstd_try(canonical_sdk_version(request.version.as_str()));
    auto layout      = rstd_try(sdk_store_layout("llvm"_str));
    auto active_lock = rstd_try(acquire_active_lock(layout, rstd::fs::FileLockMode::Exclusive));
    (void)active_lock;
    auto version_lock = rstd_try(
        acquire_version_lock(layout, request.version.as_str(), rstd::fs::FileLockMode::Exclusive));
    (void)version_lock;
    auto recovered = rstd_try(cleanup_removing_entry(layout, request.version.as_str()));

    auto current = rstd_try(inspect_active_state(layout));
    if (current.issue.is_some()) {
        return Err(
            lito::SdkError::Message(rstd::format("LLVM toolchain activation state is invalid; run "
                                                 "'lito toolchain llvm deactivate' first: {}",
                                                 *current.issue)));
    }

    auto was_active = current.state.is_some() && current.state->version == request.version.as_str();
    auto prefix     = layout.version(request.version.as_str());
    auto metadata   = rstd::fs::symlink_metadata(prefix.as_path());
    if (metadata.is_err()) {
        auto error = rstd::move(metadata).unwrap_err();
        if (error.kind() == rstd::io::error::ErrorKind { rstd::io::error::ErrorKind::NotFound }) {
            if (recovered) {
                if (was_active) rstd_try(remove_active_state(layout));
                return Ok(SdkUninstallSummary {
                    .version    = rstd::move(request.version),
                    .prefix     = rstd::move(prefix),
                    .was_active = was_active,
                    .recovered  = true,
                });
            }
            return Err(lito::SdkError::Message(
                rstd::format("LLVM toolchain version '{}' is not installed", request.version)));
        }
        return Err(lito::SdkError::Io("inspect LLVM toolchain uninstall target"_Str,
                                      PathBuf::from(prefix.as_path()),
                                      rstd::move(error)));
    }
    if (! metadata->is_dir() || metadata->is_symlink()) {
        return Err(lito::SdkError::Message(rstd::format(
            "LLVM toolchain uninstall target '{}' must be a real directory", prefix.as_path())));
    }

    auto invalid_entry    = false;
    auto descriptor       = load_descriptor(prefix.as_path());
    auto descriptor_value = Option<InstalledSdkDescriptor> {};
    if (descriptor.is_err()) {
        auto error = rstd::move(descriptor).unwrap_err();
        if (error.is_Io()) return Err(rstd::move(error));
        invalid_entry = true;
    } else if (descriptor->is_none()) {
        invalid_entry = true;
    } else {
        descriptor_value = Some(rstd::move(descriptor).unwrap().unwrap());
        if (descriptor_value->version != request.version.as_str()) invalid_entry = true;
        auto host = lito::system::detect_host_info();
        if (host.is_ok() && (descriptor_value->host.os != host->os.as_str() ||
                             descriptor_value->host.architecture != host->architecture)) {
            invalid_entry = true;
        }
    }

    if (was_active) rstd_try(remove_active_state(layout));

    auto tombstone = layout.removing_area(request.version.as_str());
    auto published = rstd::fs::rename(prefix.as_path(), tombstone.as_path());
    if (published.is_err()) {
        return Err(lito::SdkError::Io("publish LLVM toolchain removal"_Str,
                                      PathBuf::from(prefix.as_path()),
                                      rstd::move(published).unwrap_err()));
    }
    auto removed = rstd::fs::remove_dir_all(tombstone.as_path());
    if (removed.is_err()) {
        return Err(lito::SdkError::Io("remove LLVM toolchain tombstone"_Str,
                                      PathBuf::from(tombstone.as_path()),
                                      rstd::move(removed).unwrap_err()));
    }
    auto summary = SdkUninstallSummary {
        .version       = rstd::move(request.version),
        .prefix        = rstd::move(prefix),
        .was_active    = was_active,
        .invalid_entry = invalid_entry,
    };
    if (descriptor_value.is_some()) summary.host = Some(host_text(descriptor_value->host));
    return Ok(rstd::move(summary));
}

auto install_llvm_sdk(SdkInstallRequest request) -> SdkResult<SdkInstallSummary> {
    (void)rstd_try(canonical_sdk_version(request.version.as_str()));
    auto catalog = rstd_try(llvm_distributions());
    auto release = find_llvm_sdk_release(catalog, request.version.as_str());
    if (release.is_none()) {
        return Err(lito::SdkError::Message(
            rstd::format("LLVM toolchain version '{}' is not available", request.version)));
    }
    auto host = lito::system::detect_host_info();
    if (host.is_err()) return Err(SdkError::Platform(rstd::move(host).unwrap_err()));
    auto artifact = find_llvm_sdk_artifact(**release, *host);
    if (artifact.is_none()) {
        return Err(lito::SdkError::Message(
            rstd::format("LLVM toolchain version '{}' is not available for {}",
                         request.version,
                         host_text(*host).as_str())));
    }
    auto environment = lito::system::ResolvedProcessEnvironment::resolve(request.environment);
    if (environment.is_err()) return Err(SdkError::System(rstd::move(environment).unwrap_err()));
    auto resolver = lito::tools::ToolResolver(
        *environment, request.tools.clone(), rstd::move(request.tool_reporter));
    auto layout = rstd_try(sdk_store_layout("llvm"_str));
    auto lock   = rstd_try(acquire_version_lock(layout, request.version.as_str()));
    (void)lock;
    (void)rstd_try(cleanup_removing_entry(layout, request.version.as_str()));
    auto prefix          = layout.version(request.version.as_str());
    auto prefix_metadata = rstd::fs::symlink_metadata(prefix.as_path());
    if (prefix_metadata.is_ok()) {
        if (! prefix_metadata->is_dir() || prefix_metadata->is_symlink()) {
            return Err(lito::SdkError::Message(rstd::format(
                "LLVM toolchain destination '{}' is not a real directory", prefix.as_path())));
        }
        auto descriptor = rstd_try(load_descriptor(prefix.as_path()));
        if (descriptor.is_none()) {
            return Err(lito::SdkError::Message(rstd::format(
                "LLVM toolchain destination '{}' exists without sdk.json", prefix.as_path())));
        }
        if (! descriptor_matches(*descriptor, catalog, **release, **artifact)) {
            return Err(lito::SdkError::Message(
                rstd::format("LLVM toolchain destination '{}' conflicts with the catalog artifact",
                             prefix.as_path())));
        }
        rstd_try(validate_installed_components(prefix.as_path(), descriptor->components));
        auto certification = certify_llvm_sdk(
            prefix.as_path(), request.version.as_str(), (**artifact).paths, *environment);
        if (certification.is_err()) {
            return Err(SdkError::Toolchain(rstd::move(certification).unwrap_err()));
        }
        if (! certification_matches(descriptor->certification, *certification)) {
            return Err(lito::SdkError::Message(
                rstd::format("LLVM toolchain destination '{}' certification differs from sdk.json",
                             prefix.as_path())));
        }
        return Ok(SdkInstallSummary {
            .version = request.version.clone(),
            .host    = host_text(*host),
            .prefix  = rstd::move(prefix),
            .reused  = true,
        });
    }
    auto prefix_error = rstd::move(prefix_metadata).unwrap_err();
    if (prefix_error.kind() !=
        rstd::io::error::ErrorKind { rstd::io::error::ErrorKind::NotFound }) {
        return Err(lito::SdkError::Io("inspect LLVM toolchain destination"_Str,
                                      PathBuf::from(prefix.as_path()),
                                      rstd::move(prefix_error)));
    }

    auto staging = SdkStagingDirectory(layout.staging_area(request.version.as_str(), *host));
    auto root    = rstd_try(staging.extract((**artifact).archive,
                                            SdkAcquisitionObserver {
                                                .version = request.version.as_str(),
                                                .sink    = request.observer,
                                            },
                                            resolver));
    auto installed_components = Vec<InstalledRuntimeComponent>::make();
    if (! (**artifact).runtime_components.is_empty()) {
        auto recipe = libxml2_recipe();
        if (recipe.is_err()) {
            return Err(rstd::move(recipe).unwrap_err());
        }
        auto bootstrap_toolchain =
            lito::config::apply_toolchain_override(request.toolchain.clone(),
                                                   lito::config::ToolchainOverride {
                                                       .ld = Some(PathBuf::from("lld"_str)),
                                                   });
        for (const auto& reference : (**artifact).runtime_components) {
            auto component = lito::find_llvm_sdk_runtime_component(catalog, reference.as_str());
            if (component.is_none()) {
                return Err(lito::SdkError::Message(rstd::format(
                    "LLVM toolchain artifact references unknown runtime component '{}'",
                    reference)));
            }
            auto installed = install_runtime_component(**component,
                                                       *recipe,
                                                       request.version.as_str(),
                                                       root.as_path(),
                                                       request,
                                                       bootstrap_toolchain,
                                                       resolver,
                                                       *environment);
            if (installed.is_err()) {
                return Err(rstd::move(installed).unwrap_err());
            }
            installed_components.push(rstd::move(installed).unwrap());
        }
        auto components_root = root.join(PathBuf::from(".components"_str).as_path());
        auto removed         = rstd::fs::remove_dir_all(components_root.as_path());
        if (removed.is_err()) {
            return Err(lito::SdkError::Io("remove SDK component workspace"_Str,
                                          PathBuf::from(components_root.as_path()),
                                          rstd::move(removed).unwrap_err()));
        }
    }
    emit_sdk_event(request.observer,
                   SdkEventKind::Certify,
                   request.version.as_str(),
                   "toolchain"_str,
                   root.as_path());
    auto certification = certify_llvm_sdk(
        root.as_path(), request.version.as_str(), (**artifact).paths, *environment);
    if (certification.is_err()) {
        return Err(SdkError::Toolchain(rstd::move(certification).unwrap_err()));
    }
    auto descriptor = InstalledSdkDescriptor {
        .version       = request.version.clone(),
        .host          = host->clone(),
        .url           = (**artifact).archive.url.clone(),
        .sha256        = (**artifact).archive.sha256.clone(),
        .size          = (**artifact).archive.size,
        .paths         = (**artifact).paths.clone(),
        .certification = rstd::move(certification).unwrap(),
        .components    = rstd::move(installed_components),
    };
    auto text = serialize_descriptor(descriptor);
    rstd_try(staging.publish(root, prefix, text.as_str(), "LLVM toolchain"_str));
    return Ok(SdkInstallSummary {
        .version = rstd::move(request.version),
        .host    = host_text(*host),
        .prefix  = rstd::move(prefix),
    });
}

namespace
{

struct AndroidInstalledDescriptor {
    String                     revision;
    lito::system::HostInfo     host;
    lito::parse::HttpsUrl      url;
    licrypto::Sha256Digest     sha256;
    u64                        size {};
    lito::parse::PathComponent root;
    String                     license_id;
    licrypto::Sha256Digest     license_sha256;
    String                     distribution_identity;
    AndroidNdkCertification    certification;
    String                     identity;
};

struct AndroidActiveState {
    String                 revision;
    lito::system::HostInfo host;
    String                 descriptor_sha256;
};

struct AndroidActiveInspection {
    bool                       exists { false };
    bool                       removable { false };
    Option<AndroidActiveState> state;
    Option<String>             issue;
};

struct ResolvedAndroidInstallation {
    AndroidInstalledDescriptor descriptor;
    PathBuf                    prefix;
    PathBuf                    root;
};

auto canonical_android_revision(ref<str> value) -> lito::SdkResult<lito::AndroidNdkRevision> {
    auto parsed = lito::parse_android_ndk_revision(value);
    if (parsed.is_err()) return Err(lito::SdkError::AndroidNdk(rstd::move(parsed).unwrap_err()));
    if (parsed->text.as_str() != value) {
        return Err(lito::SdkError::Message(
            rstd::format("Android NDK revision '{}' is not canonical", value)));
    }
    return Ok(rstd::move(parsed).unwrap());
}

auto android_descriptor_payload(const AndroidInstalledDescriptor& descriptor) -> String {
    return rstd::format("lito-android-ndk-sdk-v1\n"
                        "revision={}\nhost={}-{}\nurl={}\nsha256={}\nsize={}\nroot={}\n"
                        "license={}@{}\ndistribution={}\ncertification={}\n",
                        descriptor.revision.as_str(),
                        descriptor.host.os.as_str(),
                        lito::system::architecture_name(descriptor.host.architecture),
                        descriptor.url.as_str(),
                        descriptor.sha256,
                        descriptor.size,
                        descriptor.root.as_str().unwrap(),
                        descriptor.license_id.as_str(),
                        descriptor.license_sha256,
                        descriptor.distribution_identity.as_str(),
                        descriptor.certification.identity.as_str());
}

auto android_descriptor_json(const AndroidInstalledDescriptor& descriptor) -> Json {
    auto host = JsonMap::make();
    host.insert("os"_Str, rstd::into<Json>(descriptor.host.os.as_str()));
    host.insert("architecture"_Str,
                rstd::into<Json>(lito::system::architecture_name(descriptor.host.architecture)));
    auto archive = JsonMap::make();
    archive.insert("url"_Str, rstd::into<Json>(descriptor.url.as_str()));
    archive.insert("sha256"_Str, rstd::into<Json>(descriptor.sha256.to_hex().as_str()));
    archive.insert("size"_Str, Json::Number(rstd::json::Number::from_u64(descriptor.size)));
    archive.insert("root"_Str, rstd::into<Json>(descriptor.root.as_str().unwrap()));
    auto license = JsonMap::make();
    license.insert("id"_Str, rstd::into<Json>(descriptor.license_id.as_str()));
    license.insert("sha256"_Str, rstd::into<Json>(descriptor.license_sha256.to_hex().as_str()));
    auto certification = JsonMap::make();
    certification.insert("compiler-version"_Str,
                         rstd::into<Json>(descriptor.certification.compiler_version.as_str()));
    certification.insert("linker-version"_Str,
                         rstd::into<Json>(descriptor.certification.linker_version.as_str()));
    certification.insert("target"_Str, rstd::into<Json>(descriptor.certification.target.as_str()));
    certification.insert("identity"_Str,
                         rstd::into<Json>(descriptor.certification.identity.as_str()));
    auto root = JsonMap::make();
    root.insert("schema"_Str, Json::Number(rstd::json::Number::from_u64(u64(1))));
    root.insert("kind"_Str, rstd::into<Json>("lito-android-ndk-sdk"_str));
    root.insert("revision"_Str, rstd::into<Json>(descriptor.revision.as_str()));
    root.insert("host"_Str, Json::Object(rstd::move(host)));
    root.insert("archive"_Str, Json::Object(rstd::move(archive)));
    root.insert("license"_Str, Json::Object(rstd::move(license)));
    root.insert("distribution-identity"_Str,
                rstd::into<Json>(descriptor.distribution_identity.as_str()));
    root.insert("certification"_Str, Json::Object(rstd::move(certification)));
    root.insert("identity"_Str, rstd::into<Json>(descriptor.identity.as_str()));
    return Json::Object(rstd::move(root));
}

auto serialize_android_descriptor(const AndroidInstalledDescriptor& descriptor) -> String {
    auto text = rstd::json::to_string(android_descriptor_json(descriptor),
                                      rstd::json::FormatOptions {
                                          .pretty = true,
                                          .indent = usize(2),
                                      });
    text.push_ascii('\n');
    return text;
}

auto parse_android_host(const Json& value, ref<str> context)
    -> lito::SdkResult<lito::system::HostInfo> {
    rstd_try(sdk_known_fields(value, context, { "os"_str, "architecture"_str }));
    auto os        = rstd_try(sdk_required_string(value, "os"_str, context));
    auto arch      = rstd_try(sdk_required_string(value, "architecture"_str, context));
    auto canonical = lito::system::require_architecture(arch.as_str());
    if (canonical.is_err())
        return Err(lito::SdkError::Platform(rstd::move(canonical).unwrap_err()));
    if (os != "linux"_str || *canonical != lito::system::Architecture::X86_64 ||
        arch != "x86_64"_str) {
        return Err(lito::SdkError::Message(
            rstd::format("{} identifies unsupported host {}-{}", context, os, arch)));
    }
    return Ok(lito::system::HostInfo {
        .architecture = rstd::move(canonical).unwrap(),
        .os           = rstd::move(os),
    });
}

auto parse_android_descriptor(const Json& value) -> lito::SdkResult<AndroidInstalledDescriptor> {
    const auto context = "Android NDK descriptor root"_str;
    rstd_try(sdk_known_fields(value,
                              context,
                              { "schema"_str,
                                "kind"_str,
                                "revision"_str,
                                "host"_str,
                                "archive"_str,
                                "license"_str,
                                "distribution-identity"_str,
                                "certification"_str,
                                "identity"_str }));
    if (rstd_try(sdk_required_u64(value, "schema"_str, context)) != u64(1)) {
        return Err(lito::SdkError::Message("Android NDK descriptor schema must be 1"_Str));
    }
    auto kind = rstd_try(sdk_required_string(value, "kind"_str, context));
    if (kind != "lito-android-ndk-sdk"_str) {
        return Err(lito::SdkError::Message("Android NDK descriptor kind is invalid"_Str));
    }
    auto revision = rstd_try(sdk_required_string(value, "revision"_str, context));
    (void)rstd_try(canonical_android_revision(revision.as_str()));
    auto host_value = rstd_try(sdk_required_member(value, "host"_str, context));
    auto archive    = rstd_try(sdk_required_member(value, "archive"_str, context));
    rstd_try(sdk_known_fields(*archive,
                              "Android NDK descriptor archive"_str,
                              { "url"_str, "sha256"_str, "size"_str, "root"_str }));
    auto license = rstd_try(sdk_required_member(value, "license"_str, context));
    rstd_try(sdk_known_fields(
        *license, "Android NDK descriptor license"_str, { "id"_str, "sha256"_str }));
    auto certification = rstd_try(sdk_required_member(value, "certification"_str, context));
    rstd_try(sdk_known_fields(
        *certification,
        "Android NDK descriptor certification"_str,
        { "compiler-version"_str, "linker-version"_str, "target"_str, "identity"_str }));
    auto archive_path = lito::parse::NodePath::root("Android NDK descriptor archive"_str);
    auto archive_url =
        rstd_try(lito::parse::json::required_https_url(*archive, "url"_str, archive_path));
    auto archive_sha256 = rstd_try(lito::parse::json::required_sha256(
        *archive, "sha256"_str, archive_path, lito::parse::Sha256TextMode::Canonical));
    auto archive_root =
        rstd_try(lito::parse::json::required_path_component(*archive, "root"_str, archive_path));
    auto license_sha256 = rstd_try(lito::parse::json::required_sha256(
        *license,
        "sha256"_str,
        lito::parse::NodePath::root("Android NDK descriptor license"_str),
        lito::parse::Sha256TextMode::Canonical));
    auto result         = AndroidInstalledDescriptor {
        .revision = rstd::move(revision),
        .host     = rstd_try(parse_android_host(*host_value, "Android NDK descriptor host"_str)),
        .url      = rstd::move(archive_url),
        .sha256   = rstd::move(archive_sha256),
        .size =
            rstd_try(sdk_required_u64(*archive, "size"_str, "Android NDK descriptor archive"_str)),
        .root = rstd::move(archive_root),
        .license_id =
            rstd_try(sdk_required_string(*license, "id"_str, "Android NDK descriptor license"_str)),
        .license_sha256        = rstd::move(license_sha256),
        .distribution_identity = rstd_try(descriptor_sha256(
            rstd_try(sdk_required_string(value, "distribution-identity"_str, context)).as_str(),
            "Android NDK descriptor distribution identity"_str)),
        .certification =
            AndroidNdkCertification {
                .compiler_version =
                    rstd_try(sdk_required_string(*certification,
                                                 "compiler-version"_str,
                                                 "Android NDK descriptor certification"_str)),
                .linker_version =
                    rstd_try(sdk_required_string(*certification,
                                                 "linker-version"_str,
                                                 "Android NDK descriptor certification"_str)),
                .target   = rstd_try(sdk_required_string(
                    *certification, "target"_str, "Android NDK descriptor certification"_str)),
                .identity = rstd_try(descriptor_sha256(
                    rstd_try(sdk_required_string(*certification,
                                                 "identity"_str,
                                                 "Android NDK descriptor certification"_str))
                        .as_str(),
                    "Android NDK descriptor certification identity"_str)),
            },
        .identity = rstd_try(descriptor_sha256(
            rstd_try(sdk_required_string(value, "identity"_str, context)).as_str(),
            "Android NDK descriptor identity"_str)),
    };
    auto expected = rstd_try(licrypto::sha256_hex(android_descriptor_payload(result).as_str()));
    if (result.identity != expected.as_str()) {
        return Err(lito::SdkError::Message(
            "Android NDK descriptor identity does not match its contents"_Str));
    }
    return Ok(rstd::move(result));
}

auto load_android_descriptor(ref<rstd::path::Path> prefix)
    -> lito::SdkResult<Option<AndroidInstalledDescriptor>> {
    auto path     = PathBuf::from(prefix).join(PathBuf::from("sdk.json"_str).as_path());
    auto metadata = rstd::fs::symlink_metadata(path.as_path());
    if (metadata.is_err()) {
        auto error = rstd::move(metadata).unwrap_err();
        if (error.kind() == rstd::io::error::ErrorKind { rstd::io::error::ErrorKind::NotFound }) {
            return Ok(None());
        }
        return Err(lito::SdkError::Io("inspect Android NDK descriptor"_Str,
                                      PathBuf::from(path.as_path()),
                                      rstd::move(error)));
    }
    if (! metadata->is_file() || metadata->is_symlink()) {
        return Err(lito::SdkError::Message(
            rstd::format("Android NDK descriptor '{}' must be an ordinary file", path.as_path())));
    }
    auto text = rstd::fs::read_to_string(path.as_path());
    if (text.is_err()) {
        return Err(lito::SdkError::Io("read Android NDK descriptor"_Str,
                                      PathBuf::from(path.as_path()),
                                      rstd::move(text).unwrap_err()));
    }
    auto parsed = rstd::json::from_str(text->as_str());
    if (parsed.is_err()) {
        return Err(
            lito::SdkError::Json(PathBuf::from(path.as_path()), rstd::move(parsed).unwrap_err()));
    }
    return Ok(Some(rstd_try(parse_android_descriptor(*parsed))));
}

auto android_descriptor_matches(const AndroidInstalledDescriptor& descriptor,
                                const lito::AndroidNdkCatalog&    catalog,
                                const lito::AndroidNdkRelease&    release,
                                const lito::AndroidNdkArtifact&   artifact) -> bool {
    return descriptor.revision == release.revision.text.as_str() &&
           descriptor.host.os == artifact.host.os.as_str() &&
           descriptor.host.architecture == artifact.host.architecture &&
           descriptor.url == artifact.archive.url && descriptor.sha256 == artifact.archive.sha256 &&
           descriptor.size == artifact.archive.size &&
           descriptor.root.as_str() == artifact.archive.root.as_str() &&
           descriptor.license_id == catalog.license.id.as_str() &&
           descriptor.license_sha256 == catalog.license.sha256;
}

auto resolve_android_installation(const SdkStoreLayout&         layout,
                                  ref<str>                      revision,
                                  const lito::system::HostInfo& host)
    -> lito::SdkResult<ResolvedAndroidInstallation> {
    (void)rstd_try(canonical_android_revision(revision));
    auto prefix   = layout.version(revision);
    auto metadata = rstd::fs::symlink_metadata(prefix.as_path());
    if (metadata.is_err()) {
        return Err(lito::SdkError::Io("inspect Android NDK prefix"_Str,
                                      PathBuf::from(prefix.as_path()),
                                      rstd::move(metadata).unwrap_err()));
    }
    if (! metadata->is_dir() || metadata->is_symlink()) {
        return Err(lito::SdkError::Message(
            rstd::format("Android NDK prefix '{}' must be a real directory", prefix.as_path())));
    }
    auto loaded = rstd_try(load_android_descriptor(prefix.as_path()));
    if (loaded.is_none()) {
        return Err(lito::SdkError::Message(
            rstd::format("Android NDK prefix '{}' is missing sdk.json", prefix.as_path())));
    }
    auto descriptor = rstd::move(loaded).unwrap();
    if (descriptor.revision != revision || descriptor.host.os != host.os.as_str() ||
        descriptor.host.architecture != host.architecture) {
        return Err(lito::SdkError::Message(
            rstd::format("Android NDK {} descriptor does not match current host {}",
                         revision,
                         host_text(host).as_str())));
    }
    auto root         = prefix.join(PathBuf::from(descriptor.root.as_str().unwrap()).as_path());
    auto distribution = lito::open_android_ndk(root.as_path(), host);
    if (distribution.is_err()) {
        return Err(lito::SdkError::AndroidNdk(rstd::move(distribution).unwrap_err()));
    }
    if (distribution->revision().text != revision ||
        distribution->identity() != descriptor.distribution_identity.as_str()) {
        return Err(lito::SdkError::Message(
            rstd::format("Android NDK {} installed metadata differs from sdk.json", revision)));
    }
    return Ok(ResolvedAndroidInstallation {
        .descriptor = rstd::move(descriptor),
        .prefix     = rstd::move(prefix),
        .root       = rstd::move(root),
    });
}

auto android_active_json(const AndroidActiveState& state) -> Json {
    auto host = JsonMap::make();
    host.insert("os"_Str, rstd::into<Json>(state.host.os.as_str()));
    host.insert("architecture"_Str,
                rstd::into<Json>(lito::system::architecture_name(state.host.architecture)));
    auto root = JsonMap::make();
    root.insert("schema"_Str, Json::Number(rstd::json::Number::from_u64(u64(1))));
    root.insert("kind"_Str, rstd::into<Json>("lito-android-ndk-active"_str));
    root.insert("revision"_Str, rstd::into<Json>(state.revision.as_str()));
    root.insert("host"_Str, Json::Object(rstd::move(host)));
    root.insert("descriptor-sha256"_Str, rstd::into<Json>(state.descriptor_sha256.as_str()));
    return Json::Object(rstd::move(root));
}

auto parse_android_active(const Json& value) -> lito::SdkResult<AndroidActiveState> {
    const auto context = "Android NDK activation state"_str;
    rstd_try(sdk_known_fields(
        value,
        context,
        { "schema"_str, "kind"_str, "revision"_str, "host"_str, "descriptor-sha256"_str }));
    if (rstd_try(sdk_required_u64(value, "schema"_str, context)) != u64(1)) {
        return Err(lito::SdkError::Message("Android NDK activation schema must be 1"_Str));
    }
    auto kind = rstd_try(sdk_required_string(value, "kind"_str, context));
    if (kind != "lito-android-ndk-active"_str) {
        return Err(lito::SdkError::Message("Android NDK activation kind is invalid"_Str));
    }
    auto revision = rstd_try(sdk_required_string(value, "revision"_str, context));
    (void)rstd_try(canonical_android_revision(revision.as_str()));
    auto host = rstd_try(sdk_required_member(value, "host"_str, context));
    return Ok(AndroidActiveState {
        .revision          = rstd::move(revision),
        .host              = rstd_try(parse_android_host(*host, "Android NDK activation host"_str)),
        .descriptor_sha256 = rstd_try(descriptor_sha256(
            rstd_try(sdk_required_string(value, "descriptor-sha256"_str, context)).as_str(),
            "Android NDK activation descriptor identity"_str)),
    });
}

auto inspect_android_active(const SdkStoreLayout& layout)
    -> lito::SdkResult<AndroidActiveInspection> {
    auto metadata = rstd::fs::symlink_metadata(layout.active.as_path());
    if (metadata.is_err()) {
        auto error = rstd::move(metadata).unwrap_err();
        if (error.kind() == rstd::io::error::ErrorKind { rstd::io::error::ErrorKind::NotFound }) {
            return Ok(AndroidActiveInspection {});
        }
        return Err(lito::SdkError::Io("inspect Android NDK activation state"_Str,
                                      PathBuf::from(layout.active.as_path()),
                                      rstd::move(error)));
    }
    if (! metadata->is_file() || metadata->is_symlink()) {
        return Ok(AndroidActiveInspection {
            .exists = true,
            .issue  = Some(rstd::format("activation state '{}' must be an ordinary file",
                                        layout.active.as_path())),
        });
    }
    auto text = rstd::fs::read_to_string(layout.active.as_path());
    if (text.is_err()) {
        return Err(lito::SdkError::Io("read Android NDK activation state"_Str,
                                      PathBuf::from(layout.active.as_path()),
                                      rstd::move(text).unwrap_err()));
    }
    auto parsed = rstd::json::from_str(text->as_str());
    if (parsed.is_err()) {
        return Ok(AndroidActiveInspection {
            .exists    = true,
            .removable = true,
            .issue     = Some(rstd::format("cannot parse Android NDK activation state: {}",
                                           rstd::move(parsed).unwrap_err())),
        });
    }
    auto state = parse_android_active(*parsed);
    if (state.is_err()) {
        return Ok(AndroidActiveInspection {
            .exists    = true,
            .removable = true,
            .issue     = Some(rstd::format("{}", rstd::move(state).unwrap_err())),
        });
    }
    return Ok(AndroidActiveInspection {
        .exists    = true,
        .removable = true,
        .state     = Some(rstd::move(state).unwrap()),
    });
}

auto write_android_active(const SdkStoreLayout& layout, const AndroidActiveState& state)
    -> lito::SdkResult<empty> {
    auto text = rstd::json::to_string(android_active_json(state),
                                      rstd::json::FormatOptions {
                                          .pretty = true,
                                          .indent = usize(2),
                                      });
    text.push_ascii('\n');
    auto written = rstd::fs::write_atomic(layout.active.as_path(), text.as_str().as_bytes());
    if (written.is_err()) {
        return Err(lito::SdkError::Io("write Android NDK activation state"_Str,
                                      PathBuf::from(layout.active.as_path()),
                                      rstd::move(written).unwrap_err()));
    }
    return Ok(empty {});
}

auto remove_android_active(const SdkStoreLayout& layout) -> lito::SdkResult<empty> {
    auto removed = rstd::fs::remove_file(layout.active.as_path());
    if (removed.is_err()) {
        return Err(lito::SdkError::Io("remove Android NDK activation state"_Str,
                                      PathBuf::from(layout.active.as_path()),
                                      rstd::move(removed).unwrap_err()));
    }
    return Ok(empty {});
}

auto make_android_lease(ResolvedAndroidInstallation installation, rstd::fs::FileLock lock)
    -> lito::AndroidNdkLease {
    return lito::AndroidNdkLease(installation.descriptor.revision.clone(),
                                 host_text(installation.descriptor.host),
                                 rstd::move(installation.prefix),
                                 rstd::move(installation.root),
                                 installation.descriptor.distribution_identity.clone(),
                                 rstd::move(lock));
}

auto remove_android_tombstone(const SdkStoreLayout& layout, ref<str> revision)
    -> lito::SdkResult<bool> {
    auto path     = layout.removing_area(revision);
    auto metadata = rstd::fs::symlink_metadata(path.as_path());
    if (metadata.is_err()) {
        auto error = rstd::move(metadata).unwrap_err();
        if (error.kind() == rstd::io::error::ErrorKind { rstd::io::error::ErrorKind::NotFound }) {
            return Ok(false);
        }
        return Err(lito::SdkError::Io(
            "inspect Android NDK tombstone"_Str, PathBuf::from(path.as_path()), rstd::move(error)));
    }
    if (! metadata->is_dir() || metadata->is_symlink()) {
        return Err(lito::SdkError::Message(
            rstd::format("Android NDK tombstone '{}' must be a real directory", path.as_path())));
    }
    auto removed = rstd::fs::remove_dir_all(path.as_path());
    if (removed.is_err()) {
        return Err(lito::SdkError::Io("remove Android NDK tombstone"_Str,
                                      PathBuf::from(path.as_path()),
                                      rstd::move(removed).unwrap_err()));
    }
    return Ok(true);
}

} // namespace

AndroidNdkLease::AndroidNdkLease(String             version,
                                 String             host,
                                 PathBuf            prefix,
                                 PathBuf            root,
                                 String             identity,
                                 rstd::fs::FileLock lock) noexcept
    : m_version(rstd::move(version)),
      m_host(rstd::move(host)),
      m_prefix(rstd::move(prefix)),
      m_root(rstd::move(root)),
      m_identity(rstd::move(identity)),
      m_lock(rstd::move(lock)) {
}

auto AndroidNdkLease::project_defaults() const -> lito::config::ProjectConfigDefaults {
    auto toolchain = lito::config::ToolchainSpec {};
    toolchain.sdk  = Some(config::TargetSdkSelection {
        .kind   = config::TargetSdkKind::AndroidNdk,
        .source = config::DistributionSource::Managed(m_version.clone()) });
    return lito::config::ProjectConfigDefaults {
        .toolchain = rstd::move(toolchain),
    };
}

auto acquire_android_ndk(ref<str> version) -> SdkResult<AndroidNdkLease> {
    (void)rstd_try(canonical_android_revision(version));
    auto host = lito::system::detect_host_info();
    if (host.is_err()) return Err(SdkError::Platform(rstd::move(host).unwrap_err()));
    auto layout = rstd_try(sdk_store_layout("android-ndk"_str));
    auto lock   = rstd_try(acquire_version_lock(layout, version, rstd::fs::FileLockMode::Shared));
    auto installation = rstd_try(resolve_android_installation(layout, version, *host));
    return Ok(make_android_lease(rstd::move(installation), rstd::move(lock)));
}

auto acquire_active_android_ndk() -> SdkResult<Option<AndroidNdkLease>> {
    auto layout  = rstd_try(sdk_store_layout("android-ndk"_str));
    auto present = rstd::fs::symlink_metadata(layout.active.as_path());
    if (present.is_err()) {
        auto error = rstd::move(present).unwrap_err();
        if (error.kind() == rstd::io::error::ErrorKind { rstd::io::error::ErrorKind::NotFound }) {
            return Ok(None());
        }
        return Err(lito::SdkError::Io("inspect Android NDK activation state"_Str,
                                      PathBuf::from(layout.active.as_path()),
                                      rstd::move(error)));
    }
    auto active_lock = rstd_try(acquire_active_lock(layout, rstd::fs::FileLockMode::Shared));
    (void)active_lock;
    auto inspection = rstd_try(inspect_android_active(layout));
    if (inspection.issue.is_some() || inspection.state.is_none()) {
        return Err(lito::SdkError::Message(inspection.issue.is_some()
                                               ? rstd::move(inspection.issue).unwrap()
                                               : "Android NDK activation state is missing"_Str));
    }
    auto host = lito::system::detect_host_info();
    if (host.is_err()) return Err(SdkError::Platform(rstd::move(host).unwrap_err()));
    if (inspection.state->host.os != host->os.as_str() ||
        inspection.state->host.architecture != host->architecture) {
        return Err(
            lito::SdkError::Message(rstd::format("active Android NDK is for {}, current host is {}",
                                                 host_text(inspection.state->host).as_str(),
                                                 host_text(*host).as_str())));
    }
    auto lock = rstd_try(acquire_version_lock(
        layout, inspection.state->revision.as_str(), rstd::fs::FileLockMode::Shared));
    auto installation =
        rstd_try(resolve_android_installation(layout, inspection.state->revision.as_str(), *host));
    if (installation.descriptor.identity != inspection.state->descriptor_sha256.as_str()) {
        return Err(lito::SdkError::Message(
            "active Android NDK descriptor differs from activation state"_Str));
    }
    return Ok(Some(make_android_lease(rstd::move(installation), rstd::move(lock))));
}

auto list_android_ndks() -> SdkResult<SdkListSummary> {
    auto catalog = load_embedded_android_ndk_catalog();
    if (catalog.is_err()) return Err(SdkError::AndroidCatalog(rstd::move(catalog).unwrap_err()));
    auto host = lito::system::detect_host_info();
    if (host.is_err()) return Err(SdkError::Platform(rstd::move(host).unwrap_err()));
    auto layout          = rstd_try(sdk_store_layout("android-ndk"_str));
    auto active          = Option<String> {};
    auto active_issue    = Option<String> {};
    auto active_metadata = rstd::fs::symlink_metadata(layout.active.as_path());
    if (active_metadata.is_ok()) {
        auto lock = rstd_try(acquire_active_lock(layout, rstd::fs::FileLockMode::Shared));
        (void)lock;
        auto inspection = rstd_try(inspect_android_active(layout));
        if (inspection.issue.is_some())
            active_issue = rstd::move(inspection.issue);
        else if (inspection.state.is_some())
            active = Some(inspection.state->revision.clone());
    } else {
        auto error = rstd::move(active_metadata).unwrap_err();
        if (error.kind() != rstd::io::error::ErrorKind { rstd::io::error::ErrorKind::NotFound }) {
            return Err(lito::SdkError::Io("inspect Android NDK activation state"_Str,
                                          PathBuf::from(layout.active.as_path()),
                                          rstd::move(error)));
        }
    }

    auto entries = Vec<SdkListEntry>::make();
    for (const auto& release : catalog->releases) {
        auto artifact = find_android_ndk_artifact(release, *host);
        if (artifact.is_none()) continue;
        auto entry = SdkListEntry {
            .version = release.revision.text.clone(),
            .host    = host_text(*host),
            .status  = SdkListStatus::Available,
            .active  = active.is_some() && *active == release.revision.text.as_str(),
        };
        auto prefix   = layout.version(release.revision.text.as_str());
        auto metadata = rstd::fs::symlink_metadata(prefix.as_path());
        if (metadata.is_ok()) {
            entry.prefix = Some(prefix.clone());
            auto resolved =
                resolve_android_installation(layout, release.revision.text.as_str(), *host);
            if (resolved.is_err()) {
                entry.status = SdkListStatus::Invalid;
                entry.issue  = Some(rstd::format("{}", rstd::move(resolved).unwrap_err()));
            } else if (! android_descriptor_matches(
                           resolved->descriptor, *catalog, release, **artifact)) {
                entry.status = SdkListStatus::Invalid;
                entry.issue  = Some("installed artifact identity differs from catalog"_Str);
            } else {
                entry.status = SdkListStatus::Installed;
            }
        } else {
            auto error = rstd::move(metadata).unwrap_err();
            if (error.kind() !=
                rstd::io::error::ErrorKind { rstd::io::error::ErrorKind::NotFound }) {
                return Err(lito::SdkError::Io("inspect Android NDK entry"_Str,
                                              PathBuf::from(prefix.as_path()),
                                              rstd::move(error)));
            }
        }
        entries.push(rstd::move(entry));
    }
    return Ok(SdkListSummary {
        .host         = host_text(*host),
        .entries      = rstd::move(entries),
        .active_issue = rstd::move(active_issue),
    });
}

auto activate_android_ndk(SdkActivateRequest request) -> SdkResult<SdkActivateSummary> {
    (void)rstd_try(canonical_android_revision(request.version.as_str()));
    auto host = lito::system::detect_host_info();
    if (host.is_err()) return Err(SdkError::Platform(rstd::move(host).unwrap_err()));
    auto layout      = rstd_try(sdk_store_layout("android-ndk"_str));
    auto active_lock = rstd_try(acquire_active_lock(layout, rstd::fs::FileLockMode::Exclusive));
    (void)active_lock;
    auto version_lock = rstd_try(
        acquire_version_lock(layout, request.version.as_str(), rstd::fs::FileLockMode::Shared));
    (void)version_lock;
    auto installation =
        rstd_try(resolve_android_installation(layout, request.version.as_str(), *host));
    auto inspection = rstd_try(inspect_android_active(layout));
    auto unchanged =
        inspection.state.is_some() && inspection.issue.is_none() &&
        inspection.state->revision == request.version.as_str() &&
        inspection.state->descriptor_sha256 == installation.descriptor.identity.as_str();
    if (! unchanged) {
        rstd_try(
            write_android_active(layout,
                                 AndroidActiveState {
                                     .revision          = request.version.clone(),
                                     .host              = host->clone(),
                                     .descriptor_sha256 = installation.descriptor.identity.clone(),
                                 }));
    }
    return Ok(SdkActivateSummary {
        .version   = rstd::move(request.version),
        .host      = host_text(*host),
        .prefix    = rstd::move(installation.prefix),
        .unchanged = unchanged,
    });
}

auto deactivate_android_ndk() -> SdkResult<SdkDeactivateSummary> {
    auto layout = rstd_try(sdk_store_layout("android-ndk"_str));
    auto lock   = rstd_try(acquire_active_lock(layout, rstd::fs::FileLockMode::Exclusive));
    (void)lock;
    auto inspection = rstd_try(inspect_android_active(layout));
    if (! inspection.exists) return Ok(SdkDeactivateSummary { .unchanged = true });
    auto summary = SdkDeactivateSummary {
        .invalid_state = inspection.issue.is_some(),
    };
    if (inspection.state.is_some()) {
        summary.version = Some(inspection.state->revision.clone());
        summary.host    = Some(host_text(inspection.state->host));
        summary.prefix  = Some(layout.version(inspection.state->revision.as_str()));
    }
    if (! inspection.removable && inspection.issue.is_some()) {
        return Err(lito::SdkError::Message(rstd::move(inspection.issue).unwrap()));
    }
    rstd_try(remove_android_active(layout));
    return Ok(rstd::move(summary));
}

auto uninstall_android_ndk(SdkUninstallRequest request) -> SdkResult<SdkUninstallSummary> {
    (void)rstd_try(canonical_android_revision(request.version.as_str()));
    auto layout      = rstd_try(sdk_store_layout("android-ndk"_str));
    auto active_lock = rstd_try(acquire_active_lock(layout, rstd::fs::FileLockMode::Exclusive));
    (void)active_lock;
    auto version_lock = rstd_try(
        acquire_version_lock(layout, request.version.as_str(), rstd::fs::FileLockMode::Exclusive));
    (void)version_lock;
    auto recovered  = rstd_try(remove_android_tombstone(layout, request.version.as_str()));
    auto inspection = rstd_try(inspect_android_active(layout));
    if (inspection.issue.is_some()) {
        return Err(lito::SdkError::Message(
            rstd::format("Android NDK activation state is invalid; run 'lito sdk android-ndk "
                         "deactivate' first: {}",
                         *inspection.issue)));
    }
    auto was_active =
        inspection.state.is_some() && inspection.state->revision == request.version.as_str();
    auto prefix   = layout.version(request.version.as_str());
    auto metadata = rstd::fs::symlink_metadata(prefix.as_path());
    if (metadata.is_err()) {
        auto error = rstd::move(metadata).unwrap_err();
        if (error.kind() == rstd::io::error::ErrorKind { rstd::io::error::ErrorKind::NotFound }) {
            if (recovered) {
                if (was_active) rstd_try(remove_android_active(layout));
                return Ok(SdkUninstallSummary {
                    .version    = rstd::move(request.version),
                    .prefix     = rstd::move(prefix),
                    .was_active = was_active,
                    .recovered  = true,
                });
            }
            return Err(lito::SdkError::Message(
                rstd::format("Android NDK revision '{}' is not installed", request.version)));
        }
        return Err(lito::SdkError::Io("inspect Android NDK uninstall target"_Str,
                                      PathBuf::from(prefix.as_path()),
                                      rstd::move(error)));
    }
    if (! metadata->is_dir() || metadata->is_symlink()) {
        return Err(lito::SdkError::Message(rstd::format(
            "Android NDK uninstall target '{}' must be a real directory", prefix.as_path())));
    }
    auto descriptor      = load_android_descriptor(prefix.as_path());
    auto invalid         = descriptor.is_err() || descriptor->is_none() ||
                           (descriptor.is_ok() && descriptor->is_some() &&
                            descriptor->as_ref()->revision != request.version.as_str());
    auto host_text_value = Option<String> {};
    if (descriptor.is_ok() && descriptor->is_some()) {
        host_text_value = Some(host_text(descriptor->as_ref()->host));
    }
    if (was_active) rstd_try(remove_android_active(layout));
    auto tombstone = layout.removing_area(request.version.as_str());
    auto renamed   = rstd::fs::rename(prefix.as_path(), tombstone.as_path());
    if (renamed.is_err()) {
        return Err(lito::SdkError::Io("publish Android NDK removal"_Str,
                                      PathBuf::from(prefix.as_path()),
                                      rstd::move(renamed).unwrap_err()));
    }
    auto removed = rstd::fs::remove_dir_all(tombstone.as_path());
    if (removed.is_err()) {
        return Err(lito::SdkError::Io("remove Android NDK tombstone"_Str,
                                      PathBuf::from(tombstone.as_path()),
                                      rstd::move(removed).unwrap_err()));
    }
    return Ok(SdkUninstallSummary {
        .version       = rstd::move(request.version),
        .host          = rstd::move(host_text_value),
        .prefix        = rstd::move(prefix),
        .was_active    = was_active,
        .invalid_entry = invalid,
    });
}

auto install_android_ndk(AndroidNdkInstallRequest request) -> SdkResult<SdkInstallSummary> {
    (void)rstd_try(canonical_android_revision(request.version.as_str()));
    auto catalog = load_embedded_android_ndk_catalog();
    if (catalog.is_err()) return Err(SdkError::AndroidCatalog(rstd::move(catalog).unwrap_err()));
    auto release = find_android_ndk_release(*catalog, request.version.as_str());
    if (release.is_none()) {
        return Err(lito::SdkError::Message(
            rstd::format("Android NDK revision '{}' is not available", request.version)));
    }
    if (! request.accept_license) {
        return Err(lito::SdkError::Message(rstd::format(
            "Android NDK {} requires acceptance of {} at {}; rerun with --accept-license",
            request.version,
            catalog->license.id,
            catalog->license.url)));
    }
    auto host = lito::system::detect_host_info();
    if (host.is_err()) return Err(SdkError::Platform(rstd::move(host).unwrap_err()));
    auto artifact = find_android_ndk_artifact(**release, *host);
    if (artifact.is_none()) {
        return Err(lito::SdkError::Message(rstd::format(
            "Android NDK {} is not available for {}", request.version, host_text(*host).as_str())));
    }
    auto environment = lito::system::ResolvedProcessEnvironment::resolve(request.environment);
    if (environment.is_err()) return Err(SdkError::System(rstd::move(environment).unwrap_err()));
    auto resolver = lito::tools::ToolResolver(
        *environment, request.tools.clone(), rstd::move(request.tool_reporter));
    auto layout = rstd_try(sdk_store_layout("android-ndk"_str));
    auto lock   = rstd_try(acquire_version_lock(layout, request.version.as_str()));
    (void)lock;
    (void)rstd_try(remove_android_tombstone(layout, request.version.as_str()));
    auto prefix   = layout.version(request.version.as_str());
    auto metadata = rstd::fs::symlink_metadata(prefix.as_path());
    if (metadata.is_ok()) {
        auto resolved =
            rstd_try(resolve_android_installation(layout, request.version.as_str(), *host));
        if (! android_descriptor_matches(resolved.descriptor, *catalog, **release, **artifact)) {
            return Err(lito::SdkError::Message(
                rstd::format("Android NDK destination '{}' conflicts with the catalog artifact",
                             prefix.as_path())));
        }
        return Ok(SdkInstallSummary {
            .version = request.version.clone(),
            .host    = host_text(*host),
            .prefix  = rstd::move(prefix),
            .reused  = true,
        });
    }
    auto error = rstd::move(metadata).unwrap_err();
    if (error.kind() != rstd::io::error::ErrorKind { rstd::io::error::ErrorKind::NotFound }) {
        return Err(lito::SdkError::Io("inspect Android NDK destination"_Str,
                                      PathBuf::from(prefix.as_path()),
                                      rstd::move(error)));
    }

    auto staging      = SdkStagingDirectory(layout.staging_area(request.version.as_str(), *host));
    auto root         = rstd_try(staging.extract((**artifact).archive,
                                                 SdkAcquisitionObserver {
                                                     .sdk     = lito::DistributionKind::AndroidNdk,
                                                     .version = request.version.as_str(),
                                                     .sink    = request.observer,
                                                 },
                                                 resolver));
    auto distribution = open_android_ndk(root.as_path(), *host);
    if (distribution.is_err()) {
        return Err(SdkError::AndroidNdk(rstd::move(distribution).unwrap_err()));
    }
    if (distribution->revision().text != request.version.as_str()) {
        return Err(lito::SdkError::Message(
            rstd::format("downloaded Android NDK revision '{}' differs from requested '{}'",
                         distribution->revision().text,
                         request.version)));
    }
    emit_sdk_event(request.observer,
                   SdkEventKind::Certify,
                   request.version.as_str(),
                   "android-toolchain"_str,
                   root.as_path(),
                   lito::DistributionKind::AndroidNdk);
    auto certification = certify_android_ndk(*distribution, *environment);
    if (certification.is_err()) {
        return Err(SdkError::Toolchain(rstd::move(certification).unwrap_err()));
    }
    auto descriptor = AndroidInstalledDescriptor {
        .revision              = request.version.clone(),
        .host                  = host->clone(),
        .url                   = (**artifact).archive.url.clone(),
        .sha256                = (**artifact).archive.sha256.clone(),
        .size                  = (**artifact).archive.size,
        .root                  = (**artifact).archive.root.clone(),
        .license_id            = catalog->license.id.clone(),
        .license_sha256        = catalog->license.sha256.clone(),
        .distribution_identity = String::make(distribution->identity()),
        .certification         = rstd::move(certification).unwrap(),
    };
    descriptor.identity =
        rstd_try(licrypto::sha256_hex(android_descriptor_payload(descriptor).as_str()));
    auto text = serialize_android_descriptor(descriptor);
    rstd_try(staging.publish(staging.path(), prefix, text.as_str(), "Android NDK"_str));
    return Ok(SdkInstallSummary {
        .version = rstd::move(request.version),
        .host    = host_text(*host),
        .prefix  = rstd::move(prefix),
    });
}

namespace windows_sdk
{
auto store(ref<str> requested) -> SdkResult<SdkStoreLayout> {
    if (requested != version)
        return Err(SdkError::Message(rstd::format(
            "Windows SDK '{}' is unavailable, supported version is {}", requested, version)));
    return sdk_store_layout("windows"_str);
}

auto present(const PathBuf& prefix) -> SdkResult<bool> {
    auto info = rstd::fs::symlink_metadata(prefix.as_path());
    if (info.is_err()) {
        auto error = rstd::move(info).unwrap_err();
        if (error.kind() == rstd::io::error::ErrorKind { rstd::io::error::ErrorKind::NotFound })
            return Ok(false);
        return Err(SdkError::Io("inspect Windows SDK"_Str, prefix.clone(), rstd::move(error)));
    }
    if (! info->is_dir() || info->is_symlink())
        return Err(SdkError::Message(
            rstd::format("expected a Windows SDK directory at '{}'", prefix.as_path())));
    return Ok(true);
}

auto read_descriptor(const PathBuf& prefix, ref<str> expected) -> SdkResult<String> {
    auto path     = prefix.join(PathBuf::from("sdk.json"_str).as_path());
    auto contents = rstd::fs::read_to_string(path.as_path());
    if (contents.is_err())
        return Err(SdkError::Io("read Windows SDK descriptor"_Str,
                                rstd::move(path),
                                rstd::move(contents).unwrap_err()));
    if (contents->as_str() != expected)
        return Err(SdkError::Message(rstd::format(
            "Windows SDK at '{}' does not match the expected distribution", prefix.as_path())));
    return Ok(rstd::move(contents).unwrap());
}

auto open(const PathBuf& prefix) -> SdkResult<WindowsSdk> {
    auto contents = rstd_try(read_descriptor(prefix, descriptor().as_str()));
    auto sdk      = WindowsSdk { .root = prefix.clone(), .version = String::make(version) };
    rstd_try(validate(sdk));
    auto web = sdk.file("webview2"_str);
    if (rstd_try(present(web))) {
        auto component = rstd_try(read_descriptor(web, webview2_descriptor().as_str()));
        rstd_try(validate_webview2(web));
        contents.push_str(component.as_str());
        sdk.webview2 = true;
    }
    sdk.identity = rstd_try(licrypto::sha256_hex(contents.as_str()));
    return Ok(rstd::move(sdk));
}

auto finish_removal(const PathBuf& removing) -> SdkResult<empty> {
    auto removed = rstd::fs::remove_dir_all(removing.as_path());
    if (removed.is_err())
        return Err(SdkError::Io(
            "remove Windows SDK"_Str, removing.clone(), rstd::move(removed).unwrap_err()));
    return Ok(empty {});
}
} // namespace windows_sdk

auto acquire_windows_sdk(const config::DistributionSource& selection)
    -> SdkResult<WindowsSdkLease> {
    if (selection.is_Directory())
        return Ok(WindowsSdkLease {
            .distribution = rstd_try(windows_sdk::open(selection.as_Directory().path)) });
    auto version = selection.as_Managed().version.as_str();
    auto layout  = rstd_try(windows_sdk::store(version));
    auto lock    = rstd_try(acquire_version_lock(layout, version, rstd::fs::FileLockMode::Shared));
    auto prefix  = layout.version(version);
    if (! rstd_try(windows_sdk::present(prefix)))
        return Err(SdkError::Message(
            rstd::format("Windows SDK {} is missing, run 'lito sdk windows install {} "
                         "--accept-license' after reviewing the license",
                         version,
                         version)));
    return Ok(WindowsSdkLease { .distribution = rstd_try(windows_sdk::open(prefix)),
                                .lock         = Some(rstd::move(lock)) });
}

auto list_windows_sdks() -> SdkResult<SdkListSummary> {
    auto version = windows_sdk::version;
    auto layout  = rstd_try(windows_sdk::store(version));
    auto lock    = rstd_try(acquire_version_lock(layout, version, rstd::fs::FileLockMode::Shared));
    auto prefix  = layout.version(version);
    auto entry =
        SdkListEntry { .version = String::make(version), .host = "x86_64-windows-msvc"_Str };
    if (rstd_try(windows_sdk::present(prefix))) {
        auto result  = windows_sdk::open(prefix);
        entry.status = result.is_ok() ? SdkListStatus::Installed : SdkListStatus::Invalid;
        if (result.is_err())
            entry.issue = Some(rstd::format("{}", rstd::move(result).unwrap_err()));
        else if (! result->webview2)
            entry.issue = Some(rstd::format("WebView2 SDK missing, run 'lito sdk windows install "
                                            "{} --accept-license' to upgrade",
                                            version));
        entry.prefix = Some(rstd::move(prefix));
    }
    auto summary = SdkListSummary { .host = entry.host.clone() };
    summary.entries.push(rstd::move(entry));
    return Ok(rstd::move(summary));
}

auto install_windows_sdk(WindowsSdkInstallRequest request) -> SdkResult<SdkInstallSummary> {
    auto version = request.version.as_str();
    auto layout  = rstd_try(windows_sdk::store(version));
    if (! request.accept_license)
        return Err(SdkError::Message(
            "Windows SDK requires acceptance of https://go.microsoft.com/fwlink/?LinkId=2086102 before using --accept-license"_Str));
    auto host = system::detect_host_info();
    if (host.is_err()) return Err(SdkError::Platform(rstd::move(host).unwrap_err()));
    if (host->os != "linux"_str)
        return Err(
            SdkError::Message("Windows cross SDK installation currently requires Linux"_Str));
    auto lock     = rstd_try(acquire_version_lock(layout, version));
    auto removing = layout.removing_area(version);
    if (rstd_try(windows_sdk::present(removing))) rstd_try(windows_sdk::finish_removal(removing));
    auto prefix    = layout.version(version);
    auto installed = rstd_try(windows_sdk::present(prefix));
    auto reused    = installed && rstd_try(windows_sdk::open(prefix)).webview2;
    if (! reused) {
        auto environment = system::ResolvedProcessEnvironment::resolve(request.environment);
        if (environment.is_err())
            return Err(SdkError::System(rstd::move(environment).unwrap_err()));
        auto resolver = tools::ToolResolver(
            *environment, request.tools.clone(), rstd::move(request.tool_reporter));
        auto staging = SdkStagingDirectory(layout.staging_area(version, *host));
        rstd_try(staging.prepare());
        auto observer = SdkAcquisitionObserver { .sdk     = DistributionKind::Windows,
                                                 .version = version,
                                                 .sink    = request.observer };
        auto sink = tools::acquisition::AcquisitionEventSink { .context = rstd::addressof(observer),
                                                               .notify  = observe_sdk_acquisition };
        auto sdk =
            WindowsSdk { .root    = installed
                                        ? prefix.clone()
                                        : staging.path().join(PathBuf::from("sdk"_str).as_path()),
                         .version = request.version.clone() };
        if (! installed) {
            auto runtime =
                SdkStagingDirectory(staging.path().join(PathBuf::from("llvm"_str).as_path()));
            auto builtins = PathBuf {};
            if (request.builtins.is_some()) {
                builtins = PathBuf::from(request.builtins->as_str());
            } else {
                auto releases = rstd_try(llvm_distributions());
                auto release  = find_llvm_sdk_release(releases, windows_sdk::llvm_version);
                if (release.is_none())
                    return Err(SdkError::Message("missing Windows LLVM release"_Str));
                auto target   = system::HostInfo { .architecture = system::Architecture::X86_64,
                                                   .os           = "windows"_Str };
                auto artifact = find_llvm_sdk_artifact(**release, target);
                if (artifact.is_none())
                    return Err(SdkError::Message("missing Windows LLVM archive"_Str));
                auto root = rstd_try(runtime.extract((**artifact).archive, observer, resolver));
                builtins  = root.join(
                    PathBuf::from("lib/clang/22/lib/windows/clang_rt.builtins-x86_64.lib"_str)
                        .as_path());
            }
            rstd_try(windows_sdk::stage(sdk, staging.path(), resolver, builtins.as_path(), sink));
            rstd_try(windows_sdk::validate(sdk));
        }
        // Existing SDKs gain the complete component with one rename under the version lock.
        auto web = staging.path().join(PathBuf::from("webview2"_str).as_path());
        rstd_try(windows_sdk::stage_webview2(sdk, web, staging.path(), resolver, sink));
        rstd_try(staging.publish(web,
                                 sdk.file("webview2"_str),
                                 windows_sdk::webview2_descriptor().as_str(),
                                 "WebView2 SDK"_str));
        if (! installed)
            rstd_try(staging.publish(
                sdk.root, prefix, windows_sdk::descriptor().as_str(), "Windows SDK"_str));
        emit_sdk_event(request.observer,
                       SdkEventKind::Install,
                       version,
                       ""_str,
                       prefix.as_path(),
                       DistributionKind::Windows);
    }
    return Ok(SdkInstallSummary { .version = request.version.clone(),
                                  .host    = "x86_64-windows-msvc"_Str,
                                  .prefix  = rstd::move(prefix),
                                  .reused  = reused });
}

auto uninstall_windows_sdk(SdkUninstallRequest request) -> SdkResult<SdkUninstallSummary> {
    auto version   = request.version.as_str();
    auto layout    = rstd_try(windows_sdk::store(version));
    auto lock      = rstd_try(acquire_version_lock(layout, version));
    auto prefix    = layout.version(version);
    auto removing  = layout.removing_area(version);
    auto recovered = rstd_try(windows_sdk::present(removing));
    if (recovered) rstd_try(windows_sdk::finish_removal(removing));
    if (rstd_try(windows_sdk::present(prefix))) {
        auto renamed = rstd::fs::rename(prefix.as_path(), removing.as_path());
        if (renamed.is_err())
            return Err(SdkError::Io(
                "stage Windows SDK removal"_Str, prefix.clone(), rstd::move(renamed).unwrap_err()));
        rstd_try(windows_sdk::finish_removal(removing));
    } else if (! recovered) {
        return Err(SdkError::Message("Windows SDK is not installed"_Str));
    }
    return Ok(SdkUninstallSummary { .version   = request.version.clone(),
                                    .host      = Some("x86_64-windows-msvc"_Str),
                                    .prefix    = rstd::move(prefix),
                                    .recovered = recovered });
}

} // namespace lito
