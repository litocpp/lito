module;
#include <rstd/macro.hpp>

export module lito.core:manifest.wire.target;

import rstd;
import rstd.serde;
import :manifest.target;
import :manifest.wire;
import :manifest.wire.common;

using namespace rstd::prelude;
using namespace rstd::literals;

export namespace lito::manifest::wire
{

using SourceOptions = rstd::collections::BTreeMap<String, Vec<SourceOptionManifest>>;

enum class TargetKind
{
    Library,
    Module,
    Plugin,
    Binary,
    Cdylib,
    Test,
    Example,
    Benchmark
};

struct TargetSource {
    Option<String>             module;
    Option<String>             path;
    Option<String>             source_root;
    Option<Vec<String>>        sources;
    Option<Vec<String>>        source_groups;
    Vec<TargetSourceCondition> when;
};

struct PluginOutput {
    String extension;
    u32    version;
};

using PluginOutputs = rstd::collections::BTreeMap<String, PluginOutput>;

struct TargetFields : TargetSource {
    Option<String>                name;
    Option<String>                kind;
    Option<String>                archive;
    Option<String>                artifact;
    Vec<String>                   linker_options;
    bool                          link_stdlib { true };
    BinaryRole                    binary_role { BinaryRole::Target };
    Option<Vec<String>>           required_features;
    bool                          llvm_dev {};
    bool                          attribute_only {};
    Option<Vec<String>>           attributes;
    Option<PluginOutputs>         outputs;
    Option<Vec<RuntimeResource>>  resources;
    Option<Vec<TargetAttachment>> attach;
    Option<Predicate>             target;
};

template<TargetKind Kind>
struct Target : TargetFields {};

using LibraryTarget   = Target<TargetKind::Library>;
using ModuleTarget    = Target<TargetKind::Module>;
using PluginTarget    = Target<TargetKind::Plugin>;
using BinaryTarget    = Target<TargetKind::Binary>;
using CdylibTarget    = Target<TargetKind::Cdylib>;
using TestTarget      = Target<TargetKind::Test>;
using ExampleTarget   = Target<TargetKind::Example>;
using BenchmarkTarget = Target<TargetKind::Benchmark>;

} // namespace lito::manifest::wire

export namespace rstd
{

template<>
struct Impl<serde::Deserialize, lito::manifest::SourceOptionManifest> {
    template<typename D>
    static auto deserialize(D& d)
        -> Result<lito::manifest::SourceOptionManifest, typename D::error_type> {
        using lito::manifest::SourceOptionManifest;
        if (d.kind() == serde::ValueKind::String)
            return Ok(SourceOptionManifest { .value = rstd_try(d.deserialize_string()) });
        auto alias = serde::RequiredField<String>("pkg-config"_str);
        rstd_try(serde::deserialize_record(d, serde::UnknownFieldPolicy::Reject, alias));
        return Ok(SourceOptionManifest { .value = rstd_try(alias.take(d)), .pkg_config = true });
    }
};

template<>
struct Impl<serde::Deserialize, lito::manifest::BinaryRole> {
    template<typename D>
    static auto deserialize(D& d) -> Result<lito::manifest::BinaryRole, typename D::error_type> {
        using lito::manifest::BinaryRole;
        if (d.kind() == serde::ValueKind::Boolean) {
            if (rstd_try(d.deserialize_bool())) return Ok(BinaryRole::HostTool);
            return Ok(BinaryRole::Target);
        }
        if (rstd_try(d.deserialize_string()) == "both"_str) return Ok(BinaryRole::Both);
        return Err(d.invalid_value("expected a boolean or 'both'"_str));
    }
};

template<>
struct Impl<serde::Deserialize, lito::manifest::wire::PluginOutput> {
    template<typename Deserializer>
    static auto deserialize(Deserializer& deserializer)
        -> Result<lito::manifest::wire::PluginOutput, typename Deserializer::error_type> {
        auto extension = serde::RequiredField<String>("extension"_str);
        auto version   = serde::RequiredField<u32>("version"_str);
        rstd_try(serde::deserialize_record(
            deserializer, serde::UnknownFieldPolicy::Reject, extension, version));
        return Ok(lito::manifest::wire::PluginOutput {
            .extension = rstd_try(extension.take(deserializer)),
            .version   = rstd_try(version.take(deserializer)),
        });
    }
};

template<lito::manifest::wire::TargetKind Kind>
struct Impl<serde::Deserialize, lito::manifest::wire::Target<Kind>> {
    template<typename Deserializer>
    static auto deserialize(Deserializer& deserializer)
        -> Result<lito::manifest::wire::Target<Kind>, typename Deserializer::error_type> {
        using TargetKind   = lito::manifest::wire::TargetKind;
        auto module        = serde::OptionalField<String>("module"_str);
        auto path          = serde::OptionalField<String>("path"_str);
        auto source_root   = serde::OptionalField<String>("source-root"_str);
        auto sources       = serde::OptionalField<Vec<String>>("sources"_str);
        auto source_groups = serde::OptionalField<Vec<String>>("source-groups"_str);
        auto when =
            serde::DefaultedField<Vec<lito::manifest::wire::TargetSourceCondition>>("when"_str, {});
        auto read = [&](auto&... fields) {
            return serde::deserialize_record(deserializer,
                                             serde::UnknownFieldPolicy::Reject,
                                             module,
                                             path,
                                             source_root,
                                             sources,
                                             source_groups,
                                             when,
                                             fields...);
        };
        auto result = lito::manifest::wire::Target<Kind> {};
        if constexpr (Kind == TargetKind::Module) {
            auto attributes = serde::OptionalField<Vec<String>>("attributes"_str);
            rstd_try(read(attributes));
            result.attributes = attributes.take();
        } else if constexpr (Kind == TargetKind::Plugin) {
            auto attribute_only = serde::DefaultedField<bool>("attribute-only"_str, false);
            auto attributes     = serde::OptionalField<Vec<String>>("attributes"_str);
            auto outputs = serde::OptionalField<lito::manifest::wire::PluginOutputs>("outputs"_str);
            rstd_try(read(attribute_only, attributes, outputs));
            result.attribute_only = attribute_only.take();
            result.attributes     = attributes.take();
            result.outputs        = outputs.take();
        } else if constexpr (Kind == TargetKind::Library) {
            auto name           = serde::OptionalField<String>("name"_str);
            auto kind           = serde::OptionalField<String>("kind"_str);
            auto archive        = serde::OptionalField<String>("archive"_str);
            auto artifact       = serde::OptionalField<String>("artifact"_str);
            auto linker_options = serde::DefaultedField<Vec<String>>("linker-options"_str, {});
            auto llvm_dev       = serde::DefaultedField<bool>("llvm-dev"_str, false);
            rstd_try(read(name, kind, archive, artifact, linker_options, llvm_dev));
            result.llvm_dev       = llvm_dev.take();
            result.name           = name.take();
            result.kind           = kind.take();
            result.archive        = archive.take();
            result.artifact       = artifact.take();
            result.linker_options = linker_options.take();
        } else {
            auto name        = serde::RequiredField<String>("name"_str);
            auto link_stdlib = serde::DefaultedField<bool>("link-stdlib"_str, true);
            if constexpr (Kind == TargetKind::Binary) {
                auto target = serde::OptionalField<lito::manifest::wire::Predicate>("target"_str);
                auto host_tool = serde::DefaultedField<lito::manifest::BinaryRole>(
                    "host-tool"_str, lito::manifest::BinaryRole::Target);
                auto resources = serde::OptionalField<Vec<lito::manifest::wire::RuntimeResource>>(
                    "resources"_str);
                auto required = serde::OptionalField<Vec<String>>("required-features"_str);
                rstd_try(read(name, link_stdlib, target, host_tool, resources, required));
                result.required_features = required.take();
                result.target            = target.take();
                result.binary_role       = host_tool.take();
                result.resources         = resources.take();
            } else if constexpr (Kind == TargetKind::Cdylib) {
                auto target   = serde::OptionalField<lito::manifest::wire::Predicate>("target"_str);
                auto artifact = serde::OptionalField<String>("artifact"_str);
                auto linker_options = serde::DefaultedField<Vec<String>>("linker-options"_str, {});
                rstd_try(read(name, link_stdlib, target, artifact, linker_options));
                result.target         = target.take();
                result.artifact       = artifact.take();
                result.linker_options = linker_options.take();
            } else if constexpr (Kind == TargetKind::Example) {
                auto resources = serde::OptionalField<Vec<lito::manifest::wire::RuntimeResource>>(
                    "resources"_str);
                rstd_try(read(name, link_stdlib, resources));
                result.resources = resources.take();
            } else if constexpr (Kind == TargetKind::Test || Kind == TargetKind::Benchmark) {
                auto attach =
                    serde::OptionalField<Vec<lito::manifest::wire::TargetAttachment>>("attach"_str);
                rstd_try(read(name, link_stdlib, attach));
                result.attach = attach.take();
            } else {
                rstd_try(read(name, link_stdlib));
            }
            result.link_stdlib = link_stdlib.take();
            result.name        = Some(rstd_try(name.take(deserializer)));
        }
        result.module        = module.take();
        result.path          = path.take();
        result.source_root   = source_root.take();
        result.sources       = sources.take();
        result.source_groups = source_groups.take();
        result.when          = when.take();
        return Ok(rstd::move(result));
    }
};

} // namespace rstd
