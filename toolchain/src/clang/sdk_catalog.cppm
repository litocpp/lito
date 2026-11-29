module;
#include <rstd/enum.hpp>
#include <rstd/macro.hpp>

export module lito.toolchain.clang:sdk_catalog;

import rstd;
import licrypto;
import rstd.json;
import rstd.serde;
import lito.core;
import :sdk_catalog_wire;

using namespace rstd::prelude;
using namespace rstd::literals;

export namespace lito
{

class LlvmSdkCatalogError {
    RSTD_ENUM(LlvmSdkCatalogError,
              (Json, (rstd::json::DecodeError source;)),
              (Data, (rstd::serde::Error source;)),
              (Message, (String message;)))
};

template<typename T>
using LlvmSdkCatalogResult = Result<T, LlvmSdkCatalogError>;

struct LlvmVersion {
    u64    major {};
    u64    minor {};
    u64    patch {};
    String text;

    auto clone() const -> LlvmVersion {
        return LlvmVersion {
            .major = major,
            .minor = minor,
            .patch = patch,
            .text  = text.clone(),
        };
    }
};

struct LlvmSdkPaths {
    PathBuf cc;
    PathBuf cxx;
    PathBuf linker;
    PathBuf archiver;
    PathBuf strip;
    PathBuf format;
    PathBuf llvm_config;
    PathBuf cmake;
    PathBuf clang_cpp;

    auto clone() const -> LlvmSdkPaths {
        return LlvmSdkPaths {
            .cc          = cc.clone(),
            .cxx         = cxx.clone(),
            .linker      = linker.clone(),
            .archiver    = archiver.clone(),
            .strip       = strip.clone(),
            .format      = format.clone(),
            .llvm_config = llvm_config.clone(),
            .cmake       = cmake.clone(),
            .clang_cpp   = clang_cpp.clone(),
        };
    }
};

struct LlvmSdkArchive {
    String                     format;
    lito::parse::HttpsUrl      url;
    licrypto::Sha256Digest     sha256;
    u64                        size {};
    lito::parse::PathComponent root;

    auto clone() const -> LlvmSdkArchive {
        return LlvmSdkArchive {
            .format = format.clone(),
            .url    = url.clone(),
            .sha256 = sha256.clone(),
            .size   = size,
            .root   = root.clone(),
        };
    }
};

enum class LlvmSdkRuntimeRecipe
{
    Libxml2_2_13_8_MinimalElfV1,
};

constexpr auto llvm_sdk_runtime_recipe_name(LlvmSdkRuntimeRecipe recipe) noexcept -> ref<str> {
    switch (recipe) {
    case LlvmSdkRuntimeRecipe::Libxml2_2_13_8_MinimalElfV1:
        return "libxml2-2.13.8-minimal-elf-v1"_str;
    }
    return ""_str;
}

struct LlvmSdkRuntimeComponent {
    String               name;
    String               version;
    LlvmSdkRuntimeRecipe recipe { LlvmSdkRuntimeRecipe::Libxml2_2_13_8_MinimalElfV1 };
    PathBuf              file;
    String               soname;
    Vec<PathBuf>         links;
    PathBuf              license;

    auto clone() const -> LlvmSdkRuntimeComponent {
        return LlvmSdkRuntimeComponent {
            .name    = name.clone(),
            .version = version.clone(),
            .recipe  = recipe,
            .file    = file.clone(),
            .soname  = soname.clone(),
            .links   = links.clone(),
            .license = license.clone(),
        };
    }
};

struct LlvmSdkArtifact {
    lito::system::HostInfo host;
    LlvmSdkArchive         archive;
    LlvmSdkPaths           paths;
    Vec<String>            runtime_components;

    auto clone() const -> LlvmSdkArtifact {
        return LlvmSdkArtifact {
            .host               = host.clone(),
            .archive            = archive.clone(),
            .paths              = paths.clone(),
            .runtime_components = runtime_components.clone(),
        };
    }
};

struct LlvmSdkRelease {
    LlvmVersion          version;
    String               upstream_tag;
    Vec<LlvmSdkArtifact> artifacts;

    auto clone() const -> LlvmSdkRelease {
        auto copied = artifacts.iter()
                          .map([](auto artifact) {
                              return artifact->clone();
                          })
                          .collect<Vec<LlvmSdkArtifact>>();
        return LlvmSdkRelease {
            .version      = version.clone(),
            .upstream_tag = upstream_tag.clone(),
            .artifacts    = rstd::move(copied),
        };
    }
};

struct LlvmSdkCatalog {
    Vec<LlvmSdkRuntimeComponent> runtime_components;
    Vec<LlvmSdkRelease>          releases;
};

auto parse_llvm_version(ref<str> value) -> LlvmSdkCatalogResult<LlvmVersion>;
auto parse_llvm_sdk_catalog(ref<str> text) -> LlvmSdkCatalogResult<LlvmSdkCatalog>;
auto validate_llvm_sdk_archive_identity(const lito::parse::HttpsUrl&  url,
                                        const licrypto::Sha256Digest& sha256,
                                        u64                           size,
                                        ref<str> context) -> LlvmSdkCatalogResult<empty>;
auto validate_llvm_sdk_paths(const LlvmSdkPaths& paths, ref<str> context)
    -> LlvmSdkCatalogResult<empty>;
auto embedded_llvm_sdk_catalog_text() noexcept -> ref<str>;
auto load_embedded_llvm_sdk_catalog() -> LlvmSdkCatalogResult<LlvmSdkCatalog>;
auto find_llvm_sdk_release(const LlvmSdkCatalog& catalog, ref<str> version)
    -> Option<ref<LlvmSdkRelease>>;
auto find_llvm_sdk_artifact(const LlvmSdkRelease& release, const lito::system::HostInfo& host)
    -> Option<ref<LlvmSdkArtifact>>;
auto find_llvm_sdk_runtime_component(const LlvmSdkCatalog& catalog, ref<str> name)
    -> Option<ref<LlvmSdkRuntimeComponent>>;
auto llvm_version_less(const LlvmVersion& left, const LlvmVersion& right) noexcept -> bool;

} // namespace lito

export namespace rstd
{

template<>
struct Impl<fmt::Display, lito::LlvmSdkCatalogError> : ImplBase<lito::LlvmSdkCatalogError> {
    auto fmt(fmt::Formatter& formatter) const -> bool {
        const auto& error = this->self();
        if (error.is_Json()) {
            return formatter.write_raw("cannot parse LLVM SDK catalog",
                                       sizeof("cannot parse LLVM SDK catalog") - 1);
        }
        if (error.is_Data()) {
            return formatter.write_raw("LLVM SDK catalog is invalid",
                                       sizeof("LLVM SDK catalog is invalid") - 1);
        }
        return formatter.write_str(error.as_Message().message.as_str());
    }
};

template<>
struct Impl<fmt::Debug, lito::LlvmSdkCatalogError> : ImplBase<lito::LlvmSdkCatalogError> {
    auto fmt(fmt::Formatter& formatter) const -> bool {
        return as<fmt::Display>(this->self()).fmt(formatter);
    }
};

template<>
struct Impl<error::Error, lito::LlvmSdkCatalogError> : ImplBase<lito::LlvmSdkCatalogError> {
    auto source() const noexcept -> Option<error::ErrorRef> {
        const auto& error = this->self();
        if (error.is_Json()) return Some(dyn<error::Error>::from_ref(error.as_Json().source));
        if (error.is_Data()) return Some(dyn<error::Error>::from_ref(error.as_Data().source));
        return None();
    }
};

template<>
struct Impl<convert::From<rstd::json::DecodeError>, lito::LlvmSdkCatalogError> {
    static auto from(rstd::json::DecodeError error) -> lito::LlvmSdkCatalogError {
        return lito::LlvmSdkCatalogError::Json(rstd::move(error));
    }
};

template<>
struct Impl<convert::From<rstd::serde::Error>, lito::LlvmSdkCatalogError> {
    static auto from(rstd::serde::Error error) -> lito::LlvmSdkCatalogError {
        return lito::LlvmSdkCatalogError::Data(rstd::move(error));
    }
};

} // namespace rstd
