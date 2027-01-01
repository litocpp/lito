module;
#include <rstd/enum.hpp>

export module lito.core:manifest.target;

import rstd;
import lito.system;
import :dependency.usage;
import :package.identity;
import :condition;
import :manifest.language;

using namespace rstd::prelude;
using PathBuf = rstd::path::PathBuf;
using namespace lito::system;

export namespace lito::manifest
{

enum class SourceDiscoveryMode
{
    Explicit,
    Module,
};

struct TargetAttachmentManifest {
    String       package;
    Vec<PathBuf> sources;
};

struct ConditionalTargetSources {
    String                      source;
    lito::condition::Expression condition;
    Vec<String>                 source_groups;
};

struct TargetSourceManifest {
    Option<String>                module;
    Option<PathBuf>               entry;
    Option<PathBuf>               module_root;
    SourceDiscoveryMode           discovery { SourceDiscoveryMode::Explicit };
    Vec<PathBuf>                  declared_sources;
    Vec<String>                   source_groups;
    Vec<ConditionalTargetSources> conditions;
};

enum class SourceGroupRoot
{
    Package,
    Generated,
};

struct SourceOptionManifest : Clone::Members<SourceOptionManifest> {
    String value;
    bool   pkg_config {};

    auto clone() const -> SourceOptionManifest {
        return { .value = value.clone(), .pkg_config = pkg_config };
    }
};

struct SourceOptionsManifest {
    PathBuf                   path;
    Vec<SourceOptionManifest> options;

    auto clone() const -> SourceOptionsManifest {
        return SourceOptionsManifest { path.clone(), options.clone() };
    }
};

struct SourceGroupManifest {
    String                      name;
    SourceGroupRoot             root { SourceGroupRoot::Package };
    Option<String>              external_source;
    Option<FixedSourceStandard> standard;
    Vec<PathBuf>                sources;
};

enum class RuntimeResourceRoot
{
    Generated,
};

struct RuntimeResourceManifest {
    String              name;
    RuntimeResourceRoot root { RuntimeResourceRoot::Generated };
    PathBuf             path;
};

struct PluginAttributeManifest : Clone::Members<PluginAttributeManifest> {
    String scope;
    String name;

    auto clone() const -> PluginAttributeManifest {
        return { .scope = scope.clone(), .name = name.clone() };
    }
};

struct PluginOutputManifest : Clone::Members<PluginOutputManifest> {
    String name;
    String extension;
    u32    version;

    auto clone() const -> PluginOutputManifest {
        return { .name = name.clone(), .extension = extension.clone(), .version = version };
    }
};

class LibraryOutput {
    RSTD_ENUM(LibraryOutput, (Static, (String artifact;)), (Shared, (String artifact;)))
};

enum class BinaryRole
{
    Target,
    HostTool,
    Both,
};

class PackageTargetManifest {
    RSTD_ENUM(PackageTargetManifest,
              (Library,
               (String name; LibraryOutput output; TargetSourceManifest source; bool llvm_dev;
                Vec<String>                                             linker_options;)),
              (Plugin,
               (String name; TargetSourceManifest source; bool attribute_only;
                Vec<PluginAttributeManifest> attributes;
                Vec<PluginOutputManifest>                      outputs;)),
              (ProcMacro, (String name; TargetSourceManifest source; Vec<PluginAttributeManifest> attributes;)),
              (Binary,
               (String name; TargetSourceManifest source; bool link_stdlib; BinaryRole role;
                Vec<String> required_features;
                Vec<RuntimeResourceManifest>                                     resources;
                Option<TargetPredicate>                                          target;)),
              (Cdylib,
               (String name; String artifact; TargetSourceManifest source;
                Vec<String>                                        linker_options;
                bool                                               link_stdlib;
                Option<TargetPredicate>                            target;)),
              (Test,
               (String name; TargetSourceManifest source; bool link_stdlib;
                Vec<TargetAttachmentManifest>                  attachments;)),
              (Example,
               (String name; TargetSourceManifest source; bool link_stdlib;
                Vec<RuntimeResourceManifest>                   resources;)),
              (Benchmark,
               (String name; TargetSourceManifest source; bool link_stdlib;
                Vec<TargetAttachmentManifest>                  attachments;)))
};

auto package_target_kind(const PackageTargetManifest& target) noexcept
    -> lito::package::PackageTargetKind {
    if (target.is_Library()) return lito::package::PackageTargetKind::Library;
    if (target.is_Plugin()) return lito::package::PackageTargetKind::Plugin;
    if (target.is_ProcMacro()) return lito::package::PackageTargetKind::ProcMacro;
    if (target.is_Binary()) return lito::package::PackageTargetKind::Binary;
    if (target.is_Cdylib()) return lito::package::PackageTargetKind::Cdylib;
    if (target.is_Test()) return lito::package::PackageTargetKind::Test;
    if (target.is_Example()) return lito::package::PackageTargetKind::Example;
    return lito::package::PackageTargetKind::Benchmark;
}

auto package_target_name(const PackageTargetManifest& target) noexcept -> ref<str> {
    if (target.is_Library()) return target.as_Library().name.as_str();
    if (target.is_Plugin()) return target.as_Plugin().name.as_str();
    if (target.is_ProcMacro()) return target.as_ProcMacro().name.as_str();
    if (target.is_Binary()) return target.as_Binary().name.as_str();
    if (target.is_Cdylib()) return target.as_Cdylib().name.as_str();
    if (target.is_Test()) return target.as_Test().name.as_str();
    if (target.is_Example()) return target.as_Example().name.as_str();
    return target.as_Benchmark().name.as_str();
}

auto package_target_source(const PackageTargetManifest& target) noexcept
    -> const TargetSourceManifest& {
    if (target.is_Library()) return target.as_Library().source;
    if (target.is_Plugin()) return target.as_Plugin().source;
    if (target.is_ProcMacro()) return target.as_ProcMacro().source;
    if (target.is_Binary()) return target.as_Binary().source;
    if (target.is_Cdylib()) return target.as_Cdylib().source;
    if (target.is_Test()) return target.as_Test().source;
    if (target.is_Example()) return target.as_Example().source;
    return target.as_Benchmark().source;
}

auto package_target_source(PackageTargetManifest& target) noexcept -> TargetSourceManifest& {
    if (target.is_Library()) return target.as_Library().source;
    if (target.is_Plugin()) return target.as_Plugin().source;
    if (target.is_ProcMacro()) return target.as_ProcMacro().source;
    if (target.is_Binary()) return target.as_Binary().source;
    if (target.is_Cdylib()) return target.as_Cdylib().source;
    if (target.is_Test()) return target.as_Test().source;
    if (target.is_Example()) return target.as_Example().source;
    return target.as_Benchmark().source;
}

auto package_target_artifact_name(const PackageTargetManifest& target) noexcept -> ref<str> {
    if (target.is_Cdylib()) return target.as_Cdylib().artifact.as_str();
    if (target.is_Library()) {
        const auto& output = target.as_Library().output;
        return output.is_Static() ? output.as_Static().artifact.as_str()
                                  : output.as_Shared().artifact.as_str();
    }
    return package_target_name(target);
}

auto package_library_is_shared(const PackageTargetManifest& target) noexcept -> bool {
    return target.is_Library() && target.as_Library().output.is_Shared();
}

auto package_target_is_cdylib(const PackageTargetManifest& target) noexcept -> bool {
    return target.is_Cdylib();
}

auto package_target_predicate(const PackageTargetManifest& target) noexcept
    -> Option<ref<TargetPredicate>> {
    const auto* predicate = target.is_Binary()   ? rstd::addressof(target.as_Binary().target)
                            : target.is_Cdylib() ? rstd::addressof(target.as_Cdylib().target)
                                                 : nullptr;
    if (predicate == nullptr || predicate->is_none()) return None();
    return Some(ref<TargetPredicate>::from_raw_parts(rstd::addressof(**predicate)));
}

auto package_target_is_conditional(const PackageTargetManifest& target) noexcept -> bool {
    return package_target_predicate(target).is_some() ||
           (target.is_Binary() && ! target.as_Binary().required_features.is_empty());
}

auto package_target_linker_options(const PackageTargetManifest& target) noexcept
    -> Option<ref<Vec<String>>> {
    if (target.is_Cdylib())
        return Some(
            ref<Vec<String>>::from_raw_parts(rstd::addressof(target.as_Cdylib().linker_options)));
    if (! target.is_Library()) return None();
    return Some(
        ref<Vec<String>>::from_raw_parts(rstd::addressof(target.as_Library().linker_options)));
}

auto package_target_links_stdlib(const PackageTargetManifest& target) noexcept -> bool {
    if (target.is_Binary()) return target.as_Binary().link_stdlib;
    if (target.is_Cdylib()) return target.as_Cdylib().link_stdlib;
    if (target.is_Test()) return target.as_Test().link_stdlib;
    if (target.is_Example()) return target.as_Example().link_stdlib;
    if (target.is_Benchmark()) return target.as_Benchmark().link_stdlib;
    return true;
}

auto package_target_is_host_tool(const PackageTargetManifest& target) noexcept -> bool {
    return target.is_Binary() && target.as_Binary().role != BinaryRole::Target;
}

auto package_target_is_host_only(const PackageTargetManifest& target) noexcept -> bool {
    return target.is_Binary() && target.as_Binary().role == BinaryRole::HostTool;
}

auto package_target_attachments(const PackageTargetManifest& target) noexcept
    -> Option<ref<Vec<TargetAttachmentManifest>>> {
    if (target.is_Test()) {
        return Some(ref<Vec<TargetAttachmentManifest>>::from_raw_parts(
            rstd::addressof(target.as_Test().attachments)));
    }
    if (target.is_Benchmark()) {
        return Some(ref<Vec<TargetAttachmentManifest>>::from_raw_parts(
            rstd::addressof(target.as_Benchmark().attachments)));
    }
    return None();
}

auto package_target_resources(const PackageTargetManifest& target) noexcept
    -> Option<ref<Vec<RuntimeResourceManifest>>> {
    if (target.is_Example())
        return Some(ref<Vec<RuntimeResourceManifest>>::from_raw_parts(
            rstd::addressof(target.as_Example().resources)));
    if (! target.is_Binary()) return None();
    return Some(ref<Vec<RuntimeResourceManifest>>::from_raw_parts(
        rstd::addressof(target.as_Binary().resources)));
}

enum class CompileTestOutcome
{
    Success,
    Failure,
};

struct CompileTestCase {
    String             name;
    PathBuf            source;
    CompileTestOutcome outcome { CompileTestOutcome::Failure };
    Vec<String>        options;
    Vec<String>        diagnostic_contains;
    Vec<String>        diagnostic_contains_any;
};

} // namespace lito::manifest
