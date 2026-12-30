module;
#include <rstd/macro.hpp>

export module lito.driver:config.registry;

import rstd;
import rstd.toml;
import lito.core;
import lito.system;
import :cache.global;

using namespace rstd::prelude;
using PathBuf = rstd::path::PathBuf;
using namespace rstd::literals;
using Toml  = rstd::toml::Value;
using Table = rstd::toml::Table;

export namespace lito::config
{

struct UserBuildCacheConfig {
    bool             enabled {};
    bool             non_cascading_bmi {};
    Option<PathBuf>  directory;
    Option<u64>      max_size_bytes;
    CacheCompression compression { CacheCompression::Zstd };

    auto automatic_limit() const -> Option<u64> {
        if (! enabled) return None();
        auto bytes = max_size_bytes.is_some() ? *max_size_bytes : u64(50) * u64(1073741824);
        if (bytes == u64 {}) return None();
        return Some(bytes);
    }

    auto clone() const -> UserBuildCacheConfig {
        return UserBuildCacheConfig {
            .enabled           = enabled,
            .non_cascading_bmi = non_cascading_bmi,
            .directory         = directory.is_some() ? Some(directory->clone()) : None(),
            .max_size_bytes    = max_size_bytes,
            .compression       = compression,
        };
    }

    auto resolve_directory() const -> ConfigResult<PathBuf>;
};

class RegistryBearerToken {
    String value_;

public:
    explicit RegistryBearerToken(String value): value_(rstd::move(value)) {}

    auto clone() const -> RegistryBearerToken { return RegistryBearerToken(value_.clone()); }
    auto authorization_header() const -> String { return rstd::format("Bearer {}", value_); }
};

struct NamedRegistryConfig {
    String                                        name;
    lito::registry::RegistryId                    identity;
    lito::registry::RegistryDataEndpoints         endpoints;
    lito::registry::RegistryFixedEndpoint         api;
    Option<lito::registry::RegistryDataEndpoints> mirror;
    Option<RegistryBearerToken>                   token;
    Option<String>                                prefix_map_name;

    auto effective_prefix_map_name() const noexcept -> ref<str> {
        return prefix_map_name.is_some() ? prefix_map_name->as_str() : name.as_str();
    }

    auto clone() const -> NamedRegistryConfig {
        return NamedRegistryConfig {
            .name      = name.clone(),
            .identity  = identity.clone(),
            .endpoints = endpoints.clone(),
            .api       = api.clone(),
            .mirror    = mirror.is_some() ? Some(mirror->clone())
                                          : Option<lito::registry::RegistryDataEndpoints> {},
            .token     = token.is_some() ? Some(token->clone()) : Option<RegistryBearerToken> {},
            .prefix_map_name = as<Clone>(prefix_map_name).clone(),
        };
    }

    auto effective_endpoints() const noexcept -> ref<lito::registry::RegistryDataEndpoints> {
        if (mirror.is_some()) {
            return ref<lito::registry::RegistryDataEndpoints>::from_raw_parts(&*mirror);
        }
        return ref<lito::registry::RegistryDataEndpoints>::from_raw_parts(&endpoints);
    }
};

class LitoBootstrapConfig {
    Vec<NamedRegistryConfig>                registries_;
    Option<String>                          default_registry_;
    UserBuildCacheConfig                    build_cache_;
    lito::registry::EmbeddedPackageProvider embedded_packages_;

public:
    LitoBootstrapConfig(Vec<NamedRegistryConfig> registries,
                        Option<String>           default_registry,
                        UserBuildCacheConfig     build_cache = {})
        : registries_(rstd::move(registries)),
          default_registry_(rstd::move(default_registry)),
          build_cache_(rstd::move(build_cache)) {}

    auto registries() const noexcept -> ref<Vec<NamedRegistryConfig>> {
        return ref<Vec<NamedRegistryConfig>>::from_raw_parts(&registries_);
    }
    auto build_cache() const noexcept -> const UserBuildCacheConfig& { return build_cache_; }
    auto default_registry_name() const noexcept -> Option<ref<str>> {
        if (default_registry_.is_none()) return None();
        return Some(default_registry_->as_str());
    }
    auto registry(ref<str> name) const noexcept -> Option<ref<NamedRegistryConfig>> {
        for (const auto& registry : registries_) {
            if (registry.name.as_str() == name) {
                return Some(ref<NamedRegistryConfig>::from_raw_parts(&registry));
            }
        }
        return None();
    }
    auto resolve_registry(ref<str> selector) const -> Option<ref<NamedRegistryConfig>> {
        auto named = registry(selector);
        if (named.is_some()) return named;
        auto identity = lito::registry::RegistryId::parse(selector);
        if (identity.is_err()) return None();
        for (const auto& candidate : registries_) {
            if (candidate.identity == *identity) {
                return Some(ref<NamedRegistryConfig>::from_raw_parts(&candidate));
            }
        }
        return None();
    }
    auto default_registry() const noexcept -> Option<ref<NamedRegistryConfig>> {
        if (default_registry_.is_none()) return None();
        return registry(default_registry_->as_str());
    }
    auto set_embedded_packages(lito::registry::EmbeddedPackageProvider provider) noexcept -> void {
        embedded_packages_ = provider;
    }
    auto embedded_packages() const noexcept -> lito::registry::EmbeddedPackageProvider {
        return embedded_packages_;
    }
};

struct RegistryBootstrapConfigRequest {
    Option<PathBuf>          path;
    Vec<NamedRegistryConfig> registry_overrides;
    Option<String>           default_registry;
};

auto global_config_path() -> ConfigResult<PathBuf>;
auto parse_cache_size(ref<str> value) -> Result<u64, String>;
auto load_user_build_cache_config() -> ConfigResult<UserBuildCacheConfig>;
auto load_registry_bootstrap_config(RegistryBootstrapConfigRequest request = {})
    -> ConfigResult<LitoBootstrapConfig>;

} // namespace lito::config

namespace
{

auto valid_registry_config_name(ref<str> value) -> bool {
    if (value.is_empty() || value.len() > usize(64)) return false;
    for (auto byte : value.as_bytes()) {
        auto character = byte.to_primitive();
        if ((character >= 'a' && character <= 'z') || (character >= '0' && character <= '9') ||
            character == '-' || character == '_') {
            continue;
        }
        return false;
    }
    return true;
}

auto reject_unknown(const Table& value, ref<str> context, initializer_list<ref<str>> allowed)
    -> lito::config::ConfigResult<empty> {
    auto keys = value.keys();
    for (auto key : keys) {
        auto known = false;
        for (auto candidate : allowed) {
            if ((*key).as_str() == candidate) {
                known = true;
                break;
            }
        }
        if (! known) {
            return Err(lito::config::ConfigError::Schema(
                rstd::format("{} contains unknown field '{}'", context, (*key).as_str())));
        }
    }
    return Ok(empty {});
}

auto table(const Toml& value, ref<str> context) -> lito::config::ConfigResult<ref<Table>> {
    auto result = value.as_table();
    if (result.is_none()) {
        return Err(lito::config::ConfigError::Schema(rstd::format("{} must be a table", context)));
    }
    return Ok(*result);
}

auto required_string(const Toml& value, ref<str> key, ref<str> context)
    -> lito::config::ConfigResult<ref<str>> {
    auto member = value.get(key);
    if (member.is_none()) {
        return Err(
            lito::config::ConfigError::Schema(rstd::format("{}.{} is required", context, key)));
    }
    auto text = (**member).as_str();
    if (text.is_none() || text->is_empty()) {
        return Err(lito::config::ConfigError::Schema(
            rstd::format("{}.{} must be a non-empty string", context, key)));
    }
    return Ok(*text);
}

template<typename T, typename Parser>
auto parse_registry_value(ref<str> value, ref<str> context, Parser parser)
    -> lito::config::ConfigResult<T> {
    auto parsed = parser(value);
    if (parsed.is_err()) {
        return Err(lito::config::ConfigError::Schema(
            rstd::format("{}: {}", context, rstd::move(parsed).unwrap_err())));
    }
    return Ok(rstd::move(parsed).unwrap());
}

auto parse_fixed_endpoint(const Toml& value, ref<str> key, ref<str> context)
    -> lito::config::ConfigResult<lito::registry::RegistryFixedEndpoint> {
    auto field = rstd::format("{}.{}", context, key);
    return parse_registry_value<lito::registry::RegistryFixedEndpoint>(
        rstd_try(required_string(value, key, context)), field.as_str(), [](ref<str> text) {
            return lito::registry::RegistryFixedEndpoint::parse(text);
        });
}

auto parse_index_endpoint(const Toml& value, ref<str> key, ref<str> context)
    -> lito::config::ConfigResult<lito::registry::RegistryIndexEndpointTemplate> {
    auto field = rstd::format("{}.{}", context, key);
    return parse_registry_value<lito::registry::RegistryIndexEndpointTemplate>(
        rstd_try(required_string(value, key, context)), field.as_str(), [](ref<str> text) {
            return lito::registry::RegistryIndexEndpointTemplate::parse(text);
        });
}

auto parse_download_endpoint(const Toml& value, ref<str> key, ref<str> context)
    -> lito::config::ConfigResult<lito::registry::RegistryDownloadEndpointTemplate> {
    auto field = rstd::format("{}.{}", context, key);
    return parse_registry_value<lito::registry::RegistryDownloadEndpointTemplate>(
        rstd_try(required_string(value, key, context)), field.as_str(), [](ref<str> text) {
            return lito::registry::RegistryDownloadEndpointTemplate::parse(text);
        });
}

auto parse_data_endpoints(const Toml& value, ref<str> context)
    -> lito::config::ConfigResult<lito::registry::RegistryDataEndpoints> {
    return Ok(lito::registry::RegistryDataEndpoints {
        .index    = rstd_try(parse_index_endpoint(value, "index"_str, context)),
        .download = rstd_try(parse_download_endpoint(value, "download"_str, context)),
    });
}

auto parse_bearer_token(const Toml& value, ref<str> context)
    -> lito::config::ConfigResult<Option<lito::config::RegistryBearerToken>> {
    auto member = value.get("token"_str);
    if (member.is_none()) {
        return Ok(Option<lito::config::RegistryBearerToken> {});
    }
    auto token = rstd_try(required_string(value, "token"_str, context));
    for (auto byte : token.as_bytes()) {
        if (byte.to_primitive() <= 0x20 || byte.to_primitive() == 0x7f) {
            return Err(lito::config::ConfigError::Schema(
                rstd::format("{}.token must not contain whitespace or control bytes", context)));
        }
    }
    return Ok(Some(lito::config::RegistryBearerToken(String::make(token))));
}

auto parse_named_registry(ref<str> name, const Toml& value)
    -> lito::config::ConfigResult<lito::config::NamedRegistryConfig> {
    if (! valid_registry_config_name(name)) {
        return Err(lito::config::ConfigError::Schema(
            rstd::format("registry config name '{}' must use 1 to 64 lowercase ASCII letters, "
                         "digits, '-' or '_'",
                         name)));
    }
    auto context     = rstd::format("registries.{}", name);
    auto value_table = rstd_try(table(value, context.as_str()));
    rstd_try(reject_unknown(*value_table,
                            context.as_str(),
                            { "identity"_str,
                              "index"_str,
                              "download"_str,
                              "api"_str,
                              "mirror"_str,
                              "token"_str,
                              "prefix-map-name"_str }));
    auto prefix = Option<String> {};
    if (value.get("prefix-map-name"_str).is_some()) {
        auto text = rstd_try(required_string(value, "prefix-map-name"_str, context.as_str()));
        if (! valid_registry_config_name(text))
            return Err(lito::config::ConfigError::Schema(rstd::format(
                "{}.prefix-map-name must use 1 to 64 lowercase ASCII letters, digits, '-' or '_'",
                context)));
        prefix = Some(String::make(text));
    }
    auto identity_field = rstd::format("{}.identity", context);
    auto identity       = parse_registry_value<lito::registry::RegistryId>(
        rstd_try(required_string(value, "identity"_str, context.as_str())),
        identity_field.as_str(),
        [](ref<str> text) {
            return lito::registry::RegistryId::parse(text);
        });
    auto mirror       = Option<lito::registry::RegistryDataEndpoints> {};
    auto mirror_value = value.get("mirror"_str);
    if (mirror_value.is_some()) {
        auto mirror_context = rstd::format("{}.mirror", context);
        auto mirror_table   = rstd_try(table(**mirror_value, mirror_context.as_str()));
        rstd_try(reject_unknown(
            *mirror_table, mirror_context.as_str(), { "index"_str, "download"_str }));
        mirror = Some(rstd_try(parse_data_endpoints(**mirror_value, mirror_context.as_str())));
    }
    return Ok(lito::config::NamedRegistryConfig {
        .name            = String::make(name),
        .identity        = rstd_try(rstd::move(identity)),
        .endpoints       = rstd_try(parse_data_endpoints(value, context.as_str())),
        .api             = rstd_try(parse_fixed_endpoint(value, "api"_str, context.as_str())),
        .mirror          = rstd::move(mirror),
        .token           = rstd_try(parse_bearer_token(value, context.as_str())),
        .prefix_map_name = rstd::move(prefix),
    });
}

auto parse_user_build_cache(const Toml& document)
    -> lito::config::ConfigResult<lito::config::UserBuildCacheConfig> {
    auto config = lito::config::UserBuildCacheConfig {};
    auto member = document.get("build-cache"_str);
    if (member.is_none()) return Ok(rstd::move(config));

    auto value = rstd_try(table(**member, "build-cache"_str));
    rstd_try(reject_unknown(*value,
                            "build-cache"_str,
                            { "global"_str,
                              "non-cascading-bmi"_str,
                              "directory"_str,
                              "max-size"_str,
                              "compression"_str }));

    auto flag = [&](ref<str> key) -> lito::config::ConfigResult<bool> {
        auto member = value->get(key);
        if (member.is_none()) return Ok(false);
        auto boolean = (**member).as_bool();
        if (boolean.is_none())
            return Err(lito::config::ConfigError::Schema(
                rstd::format("build-cache.{} must be a boolean", key)));
        return Ok(*boolean);
    };
    config.enabled           = rstd_try(flag("global"_str));
    config.non_cascading_bmi = rstd_try(flag("non-cascading-bmi"_str));
    if (value->get("directory"_str).is_some()) {
        auto path =
            PathBuf::from(rstd_try(required_string(**member, "directory"_str, "build-cache"_str)));
        if (! path.as_path().is_absolute()) {
            return Err(lito::config::ConfigError::Schema(
                "build-cache.directory must be an absolute path"_Str));
        }
        config.directory = Some(rstd::move(path));
    }
    if (value->get("compression"_str).is_some()) {
        auto encoding = rstd_try(required_string(**member, "compression"_str, "build-cache"_str));
        if (encoding == "none"_str)
            config.compression = lito::CacheCompression::None;
        else if (encoding != "zstd"_str)
            return Err(lito::config::ConfigError::Schema(
                "build-cache.compression must be 'zstd' or 'none'"_Str));
    }
    if (auto limit = value->get("max-size"_str); limit.is_some()) {
        if (auto text = (**limit).as_str(); text.is_some()) {
            config.max_size_bytes =
                Some(rstd_try(lito::config::parse_cache_size(*text).map_err([](String message) {
                    return lito::config::ConfigError::Schema(
                        rstd::format("build-cache.max-size: {}", message));
                })));
        } else if (auto bytes = (**limit).as_integer(); bytes.is_some() && *bytes >= i64 {}) {
            config.max_size_bytes = Some(bytes->as_cast<u64>());
        } else {
            return Err(lito::config::ConfigError::Schema(
                "build-cache.max-size must be a non-negative integer or a size string"_Str));
        }
    }
    return Ok(rstd::move(config));
}

auto parse_bootstrap_document(const Toml& document)
    -> lito::config::ConfigResult<lito::config::LitoBootstrapConfig> {
    auto root = rstd_try(table(document, "global configuration"_str));
    rstd_try(reject_unknown(
        *root, "global configuration"_str, { "default"_str, "registries"_str, "build-cache"_str }));
    auto registries     = Vec<lito::config::NamedRegistryConfig>::make();
    auto registry_value = document.get("registries"_str);
    if (registry_value.is_some()) {
        auto registry_table = rstd_try(table(**registry_value, "registries"_str));
        auto keys           = registry_table->keys();
        for (auto key : keys) {
            auto value = registry_table->get((*key).as_str()).unwrap();
            registries.push(rstd_try(parse_named_registry((*key).as_str(), *value)));
        }
    }
    auto default_registry = Option<String> {};
    auto default_value    = document.get("default"_str);
    if (default_value.is_some()) {
        auto text = (**default_value).as_str();
        if (text.is_none() || ! valid_registry_config_name(*text)) {
            return Err(lito::config::ConfigError::Schema(
                "registry bootstrap config default must be a valid registry config name"_Str));
        }
        default_registry = Some(String::make(*text));
    }
    auto build_cache = rstd_try(parse_user_build_cache(document));
    return Ok(lito::config::LitoBootstrapConfig(
        rstd::move(registries), rstd::move(default_registry), rstd::move(build_cache)));
}

auto read_registry_toml(ref<rstd::path::Path> path, ref<str> description, bool private_file)
    -> lito::config::ConfigResult<Option<Toml>> {
    auto metadata = rstd::fs::symlink_metadata(path);
    if (metadata.is_err()) {
        auto error = rstd::move(metadata).unwrap_err();
        if (error.kind() == rstd::io::error::ErrorKind { rstd::io::error::ErrorKind::NotFound }) {
            return Ok(Option<Toml> {});
        }
        return Err(
            lito::config::ConfigError::Io((rstd::format("inspect {}", description).as_str()).into(),
                                          PathBuf::from(path),
                                          rstd::move(error)));
    }
    if (! metadata->is_file()) {
        return Err(lito::config::ConfigError::Schema(
            rstd::format("{} '{}' must be an ordinary file", description, path)));
    }
#if ! defined(_WIN32)
    if (private_file && (metadata->permissions().mode() & u32(0077)) != u32 {}) {
        return Err(lito::config::ConfigError::Schema(rstd::format(
            "{} '{}' must not be accessible by group or other users", description, path)));
    }
#else
    (void)private_file;
#endif
    auto contents = rstd::fs::read_to_string(path);
    if (contents.is_err()) {
        return Err(
            lito::config::ConfigError::Io((rstd::format("read {}", description).as_str()).into(),
                                          PathBuf::from(path),
                                          rstd::move(contents).unwrap_err()));
    }
    auto parsed = rstd::toml::from_str(contents->as_str());
    if (parsed.is_err()) {
        return Err(
            lito::config::ConfigError::Parse(PathBuf::from(path), rstd::move(parsed).unwrap_err()));
    }
    if (! parsed->is_table()) {
        return Err(lito::config::ConfigError::Schema(
            rstd::format("{} root must be a table", description)));
    }
    return Ok(Some(rstd::move(parsed).unwrap()));
}

auto replace_registry(Vec<lito::config::NamedRegistryConfig>& registries,
                      lito::config::NamedRegistryConfig       replacement) -> void {
    for (auto& registry : registries) {
        if (registry.name == replacement.name) {
            registry = rstd::move(replacement);
            return;
        }
    }
    registries.push(rstd::move(replacement));
}

auto merge_global_config(Toml& destination, const Toml& source) -> void {
    auto source_table = source.as_table().unwrap();
    for (auto key : source_table->keys()) {
        auto source_value      = source_table->get((*key).as_str()).unwrap();
        auto destination_value = destination.get_mut((*key).as_str());
        if (destination_value.is_some() && (**destination_value).is_table() &&
            source_value->is_table()) {
            merge_global_config(**destination_value, *source_value);
            continue;
        }
        destination.as_table_mut().unwrap()->insert((*key).clone(), source_value->clone());
    }
}

auto validate_bootstrap_default(const lito::config::LitoBootstrapConfig& config)
    -> lito::config::ConfigResult<empty> {
    auto name = config.default_registry_name();
    if (name.is_some() && config.registry(*name).is_none()) {
        return Err(lito::config::ConfigError::Schema(
            rstd::format("default registry '{}' is not configured", *name)));
    }
    return Ok(empty {});
}

auto compiled_global_config() -> lito::config::ConfigResult<Toml> {
    constexpr auto litocpp = R"toml(default = "litocpp"
[registries.litocpp]
identity = "https://registry.litocpp.org/"
index = "https://registry.litocpp.org/v1/index/{package}.json"
download = "https://registry.litocpp.org/packages/{package}/{package}-{version}.tar.zst"
api = "https://registry.litocpp.org/api/"
)toml"_str;
    auto           parsed  = rstd::toml::from_str(litocpp);
    if (parsed.is_err()) {
        return Err(
            lito::config::ConfigError::Schema("compiled litocpp registry config is invalid"_Str));
    }
    return Ok(rstd::move(parsed).unwrap());
}

} // namespace

auto lito::config::global_config_path() -> ConfigResult<PathBuf> {
    auto root = lito::system::LitoConfigRoot::resolve();
    if (root.is_err()) {
        return Err(ConfigError::Schema(rstd::format("cannot resolve global configuration: {}",
                                                    rstd::move(root).unwrap_err())));
    }
    return Ok(root->config());
}

auto lito::config::parse_cache_size(ref<str> value) -> Result<u64, String> {
    auto digits = usize {};
    for (auto byte : value.as_bytes()) {
        if (byte < u8('0') || byte > u8('9')) break;
        ++digits;
    }
    if (digits == usize {})
        return Err("expected a non-negative integer followed by an optional size unit"_Str);
    auto parts  = value.split_at(digits);
    auto number = rstd::from_str<u64>(parts.get<0>());
    if (number.is_err()) return Err("cache size exceeds the maximum byte count"_Str);
    auto suffix = String::make(parts.get<1>());
    suffix.as_mut_str().make_ascii_lowercase();
    if (suffix.is_empty() || suffix.as_str() == "b"_str) return Ok(*number);

    struct Unit {
        ref<str> name;
        u64      bytes;
    };
    constexpr Unit units[] = {
        { "kb"_str, u64(1000) },
        { "kib"_str, u64(1024) },
        { "mb"_str, u64(1000000) },
        { "mib"_str, u64(1048576) },
        { "gb"_str, u64(1000000000) },
        { "gib"_str, u64(1073741824) },
        { "tb"_str, u64(1000000000000ULL) },
        { "tib"_str, u64(1099511627776ULL) },
    };
    for (auto unit : units) {
        if (suffix.as_str() != unit.name) continue;
        auto bytes = number->checked_mul(unit.bytes);
        if (bytes.is_none()) return Err("cache size exceeds the maximum byte count"_Str);
        return Ok(*bytes);
    }
    return Err(
        "expected bytes or an integer with unit B, KB, MB, GB, TB, KiB, MiB, GiB or TiB"_Str);
}

auto lito::config::UserBuildCacheConfig::resolve_directory() const -> ConfigResult<PathBuf> {
    if (directory.is_some()) return Ok(directory->clone());

    auto user = rstd::dirs::BaseDirs::detect();
    if (user.is_err()) {
        return Err(ConfigError::Schema(rstd::format(
            "cannot resolve the user build cache directory: {}", rstd::move(user).unwrap_err())));
    }
    auto cache = user->cache_dir();
    if (cache.is_none()) {
        return Err(ConfigError::Schema(
            "cannot resolve the user build cache directory, configure build-cache.directory"_Str));
    }
    return Ok(PathBuf::from(*cache).join("lito"_str));
}

auto lito::config::load_user_build_cache_config() -> ConfigResult<UserBuildCacheConfig> {
    auto path = rstd_try(global_config_path());
    auto user = rstd_try(read_registry_toml(path.as_path(), "global configuration"_str, true));
    if (user.is_none()) return Ok(UserBuildCacheConfig {});
    return parse_user_build_cache(*user);
}

auto lito::config::load_registry_bootstrap_config(RegistryBootstrapConfigRequest request)
    -> ConfigResult<LitoBootstrapConfig> {
    auto document = rstd_try(compiled_global_config());
    auto path =
        request.path.is_some() ? rstd::move(request.path).unwrap() : rstd_try(global_config_path());
    auto user = rstd_try(read_registry_toml(path.as_path(), "global configuration"_str, true));
    if (user.is_some()) merge_global_config(document, *user);
    auto result           = rstd_try(parse_bootstrap_document(document));
    auto registries       = Vec<NamedRegistryConfig>::make();
    auto default_registry = Option<String> {};
    for (const auto& registry : *result.registries()) registries.push(registry.clone());
    auto selected = result.default_registry_name();
    if (selected.is_some()) default_registry = Some(String::make(*selected));
    for (auto& registry : request.registry_overrides) {
        replace_registry(registries, rstd::move(registry));
    }
    if (request.default_registry.is_some()) {
        if (! valid_registry_config_name(request.default_registry->as_str())) {
            return Err(lito::config::ConfigError::Schema(
                "invocation default registry is not a valid registry config name"_Str));
        }
        default_registry = rstd::move(request.default_registry);
    }
    result = LitoBootstrapConfig(
        rstd::move(registries), rstd::move(default_registry), result.build_cache().clone());
    rstd_try(validate_bootstrap_default(result));
    return Ok(rstd::move(result));
}
