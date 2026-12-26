module;
#include <rstd/enum.hpp>

export module lito.core:package.graph;

import rstd;
import :manifest.profile;
import :source.requirement;
import :dependency.consumption;
import :dependency.condition;
import :dependency.source;
import :dependency.usage;
import :manifest.build_script;
import :manifest.package;
import :manifest.target;
import :npm;
import :package.identity;
import :source.tree;

using namespace rstd::prelude;
using PathBuf = rstd::path::PathBuf;
using namespace rstd::literals;

export namespace lito::package
{

enum class ProjectRootRole
{
    PrimaryPackage,
    WorkspaceMember,
    AssociatedTest,
};

struct LinkSelection {
    bool with_stdlib { true };
    bool without_stdlib { true };

    constexpr auto matches(bool link_stdlib) const noexcept -> bool {
        return link_stdlib ? with_stdlib : without_stdlib;
    }
};

struct DependencyActivation {
    Option<lito::dependency::DependencyCondition> condition;
    bool                                          target { true };
    bool                                          host { true };

    LinkSelection target_links;
    LinkSelection host_links;

    auto active(bool host_instance) const noexcept -> bool { return host_instance ? host : target; }
    auto links(bool host_instance) const noexcept -> LinkSelection {
        return host_instance ? host_links : target_links;
    }
};

template<typename T>
struct ActiveDependencies {
    slice<T> values;
    bool     host {};

    struct Iterator {
        slice<T> values;
        usize    index {};
        bool     host {};

        auto skip() -> void {
            while (index < values.len() && ! values[index].activation.active(host)) ++index;
        }
        auto operator*() const -> const T& { return values[index]; }
        auto operator++() -> Iterator& {
            ++index;
            skip();
            return *this;
        }
        auto operator!=(const Iterator& other) const -> bool { return index != other.index; }
    };

    auto begin() const -> Iterator {
        auto result = Iterator { values, usize {}, host };
        result.skip();
        return result;
    }
    auto end() const -> Iterator { return Iterator { values, values.len(), host }; }
};

struct ResolvedCppDependency {
    String                                  name;
    lito::dependency::DependencyConsumption consumption;
    Vec<String>                             features;
    bool                                    default_features { true };
    Vec<PackageTargetId>                    host_tools;
};

struct ResolvedScriptDependency {
    String                              name;
    String                              require_name;
    String                              source_identity;
    Vec<lito::manifest::ScriptHostKind> supports;
};

struct ResolvedPmacroDependency {
    String                                       name;
    Vec<String>                                  features;
    bool                                         default_features { true };
    Vec<lito::manifest::PluginAttributeManifest> attributes;
};

struct ResolvedPluginDependency {
    String                                       name;
    Vec<String>                                  features;
    bool                                         default_features { true };
    bool                                         attribute_only {};
    Vec<lito::manifest::PluginAttributeManifest> attributes;
    Vec<lito::manifest::PluginOutputManifest>    outputs;
};

struct ResolvedScriptPackageView {
    String                              name;
    String                              require_name;
    String                              source_identity;
    Vec<lito::manifest::ScriptHostKind> supports;
    PathBuf                             root;
    Option<lito::source::SourceTree>    embedded_source;
    Vec<String>                         dependencies;
};

class ResolvedRequiredDependency {
    RSTD_ENUM(ResolvedRequiredDependency,
              (Cpp, (ResolvedCppDependency value;)),
              (Script, (ResolvedScriptDependency value;)),
              (Plugin, (ResolvedPluginDependency value;)),
              (Pmacro, (ResolvedPmacroDependency value;)))

    DependencyActivation activation;
};

auto resolved_dependency_name_value(const ResolvedRequiredDependency& dependency) noexcept
    -> const String& {
    if (dependency.is_Cpp()) return dependency.as_Cpp().value.name;
    if (dependency.is_Script()) return dependency.as_Script().value.name;
    if (dependency.is_Plugin()) return dependency.as_Plugin().value.name;
    return dependency.as_Pmacro().value.name;
}

auto resolved_dependency_name(const ResolvedRequiredDependency& dependency) noexcept -> ref<str> {
    return resolved_dependency_name_value(dependency).as_str();
}

struct ResolvedRuntimeDependency {
    String               name;
    Vec<String>          features;
    bool                 default_features { true };
    DependencyActivation activation;
};

auto resolved_dependency_name(const ResolvedRuntimeDependency& dependency) noexcept -> ref<str> {
    return dependency.name.as_str();
}

struct ResolvedFeature {
    String      name;
    String      macro_name;
    bool        enabled { false };
    Vec<String> activation_sources;
};

auto missing_target_feature(const lito::manifest::PackageTargetManifest& target,
                            const Vec<ResolvedFeature>& features) -> Option<ref<str>> {
    if (! target.is_Binary()) return None();
    for (const auto& required : target.as_Binary().required_features) {
        if (! features.iter().any([&](auto feature) {
                return feature->enabled && feature->name == required.as_str();
            }))
            return Some(required.as_str());
    }
    return None();
}

struct UnavailablePackageTarget {
    PackageTargetId id;
    Option<String>  missing_feature;

    auto message(ref<str> platform = ""_str) const -> String {
        if (missing_feature.is_some()) {
            return rstd::format("target '{}' requires feature '{}/{}'",
                                package_target_id_text(id),
                                id.package.as_str(),
                                missing_feature->as_str());
        }
        return rstd::format(
            "target '{}' is unavailable for platform '{}'", package_target_id_text(id), platform);
    }
};

struct SelectedExternalDependencies {
    Vec<lito::dependency::PkgConfigExternalDependency> pkg_config;
    Vec<lito::dependency::CMakeDependencyRequirement>  cmake;
    Vec<lito::dependency::CargoDependencyRequirement>  cargo;
};

struct PackageInstanceInputs {
    Option<SelectedExternalDependencies> external;
    Option<Vec<bool>>                    build_tools;

    auto resolved() const noexcept -> bool { return external.is_some() && build_tools.is_some(); }
};

struct ResolvedPackage {
    String                                              source_identity;
    lito::source::ResolvedPackageSource                 source;
    PathBuf                                             source_manifest;
    lito::manifest::PackageManifest                     manifest;
    Option<lito::source::SourceTree>                    embedded_source;
    Vec<ResolvedRequiredDependency>                     dependencies;
    Vec<ResolvedRequiredDependency>                     dev_dependencies;
    Vec<ResolvedRuntimeDependency>                      runtime_dependencies;
    Vec<ResolvedFeature>                                features;
    Vec<lito::dependency::ResolvedExternalSourceRecord> externals;
    Vec<lito::npm::Pin>                                 npm;
    PackageInstanceInputs                               target_inputs;
    PackageInstanceInputs                               host_inputs;
    Option<lito::dependency::CppUsageRequirements>      cpp_usage_requirements;
    bool                                                host_view { false };

    auto inputs(bool host) noexcept -> PackageInstanceInputs& {
        return host ? host_inputs : target_inputs;
    }
    auto inputs(bool host) const noexcept -> const PackageInstanceInputs& {
        return host ? host_inputs : target_inputs;
    }
    auto build_tool_is_active(usize index) const noexcept -> bool {
        const auto& selected = inputs(host_view).build_tools;
        return selected.is_none() || (*selected)[index];
    }
    auto build_tool_is_required(usize index) const noexcept -> bool {
        const auto& target = target_inputs.build_tools;
        const auto& host   = host_inputs.build_tools;
        return (target.is_none() && host.is_none()) || (target.is_some() && (*target)[index]) ||
               (host.is_some() && (*host)[index]);
    }
    auto has_cmake_dependency(ref<str> name) const noexcept -> bool {
        const auto contains = [&](const auto& requirements) {
            return requirements.iter().any([&](auto item) {
                return item->package.as_str() == name;
            });
        };
        const auto& target = target_inputs.external;
        const auto& host   = host_inputs.external;
        if (target.is_none() && host.is_none())
            return contains(manifest.cmake_external_dependencies);
        return (target.is_some() && contains(target->cmake)) ||
               (host.is_some() && contains(host->cmake));
    }
    auto effective_pkg_config_dependencies() const
        -> const Vec<lito::dependency::PkgConfigExternalDependency>& {
        const auto& selected = inputs(host_view).external;
        return selected.is_some() ? selected->pkg_config
                                  : manifest.pkg_config_external_dependencies;
    }
    auto effective_pkg_config_dependencies()
        -> Vec<lito::dependency::PkgConfigExternalDependency>& {
        auto& selected = inputs(host_view).external;
        return selected.is_some() ? selected->pkg_config
                                  : manifest.pkg_config_external_dependencies;
    }
    auto effective_cmake_dependencies() const
        -> const Vec<lito::dependency::CMakeDependencyRequirement>& {
        const auto& selected = inputs(host_view).external;
        return selected.is_some() ? selected->cmake : manifest.cmake_external_dependencies;
    }
    auto effective_cmake_dependencies() -> Vec<lito::dependency::CMakeDependencyRequirement>& {
        auto& selected = inputs(host_view).external;
        return selected.is_some() ? selected->cmake : manifest.cmake_external_dependencies;
    }
    auto effective_cargo_dependencies() const
        -> const Vec<lito::dependency::CargoDependencyRequirement>& {
        const auto& selected = inputs(host_view).external;
        return selected.is_some() ? selected->cargo : manifest.cargo_external_dependencies;
    }
    auto effective_cargo_dependencies() -> Vec<lito::dependency::CargoDependencyRequirement>& {
        auto& selected = inputs(host_view).external;
        return selected.is_some() ? selected->cargo : manifest.cargo_external_dependencies;
    }

    auto active_dependencies() const -> ActiveDependencies<ResolvedRequiredDependency> {
        return { dependencies.as_slice(), host_view };
    }
    auto active_dev_dependencies() const -> ActiveDependencies<ResolvedRequiredDependency> {
        return { dev_dependencies.as_slice(), host_view };
    }
    auto active_runtime_dependencies() const -> ActiveDependencies<ResolvedRuntimeDependency> {
        return { runtime_dependencies.as_slice(), host_view };
    }
};

auto resolved_script_dependency_names(const ResolvedPackage& package) -> Vec<String> {
    auto dependencies = Vec<String>::make();
    for (const auto& dependency : package.active_dependencies()) {
        if (dependency.is_Script()) {
            dependencies.push(dependency.as_Script().value.name.clone());
        }
    }
    return dependencies;
}

auto resolved_script_package_view(const ResolvedPackage& package)
    -> Option<ResolvedScriptPackageView> {
    if (package.manifest.script.is_none()) return None();
    return Some(ResolvedScriptPackageView {
        .name            = package.manifest.name.clone(),
        .require_name    = lito::manifest::script_require_name(package.manifest.name.as_str()),
        .source_identity = package.source_identity.clone(),
        .supports        = package.manifest.script->supports.clone(),
        .root            = package.manifest.root.clone(),
        .embedded_source = package.embedded_source.is_some()
                               ? Some(package.embedded_source->clone())
                               : Option<lito::source::SourceTree> {},
        .dependencies    = resolved_script_dependency_names(package),
    });
}

struct ResolvedProjectRoot {
    String          name;
    String          source_identity;
    ProjectRootRole role { ProjectRootRole::PrimaryPackage };
};

enum class DependencyKind
{
    Normal,
    Development,
    Runtime
};
enum class DependencyType
{
    Cpp,
    Script,
    Plugin,
    Pmacro,
    Runtime
};

struct PackageInstance {
    usize package {};
    bool  host { false };
    auto  operator==(const PackageInstance&) const noexcept -> bool = default;
};

struct SelectedPackageRoot {
    PackageInstance instance;
    ProjectRootRole role;
};

struct SelectedPackageDependency {
    PackageInstance consumer;
    PackageInstance provider;
    DependencyKind  kind;
    DependencyType  type;
    usize           declaration {};
    bool            uses_library {};
};

struct SelectedPackageGraph {
    Vec<PackageInstance>           instances;
    Vec<SelectedPackageRoot>       roots;
    Vec<SelectedPackageDependency> dependencies;
};

struct ResolvedPackageGraph {
    String                                   name;
    Vec<ResolvedProjectRoot>                 roots;
    Vec<String>                              default_roots;
    PathBuf                                  root_directory;
    PathBuf                                  manifest_path;
    bool                                     root_is_workspace { false };
    lito::manifest::ProjectProfile           profile;
    Vec<lito::source::ResolvedPackageSource> sources;
    Vec<String>                              builtin_packages;
    Vec<ResolvedPackage>                     packages;

    auto project_host(const SelectedPackageGraph& active) const -> ResolvedPackageGraph;
};

} // namespace lito::package

export namespace rstd
{

template<>
struct Impl<cmp::PartialEq<lito::package::PackageInstance>, lito::package::PackageInstance>
    : cmp::PartialEqFromOperator<lito::package::PackageInstance> {};

template<>
struct Impl<cmp::Eq, lito::package::PackageInstance> {};

template<>
struct Impl<fmt::Display, lito::package::ProjectRootRole>
    : ImplBase<lito::package::ProjectRootRole> {
    auto fmt(fmt::Formatter& formatter) const -> bool {
        auto name = "unknown"_str;
        switch (this->self()) {
        case lito::package::ProjectRootRole::PrimaryPackage: name = "primary package"_str; break;
        case lito::package::ProjectRootRole::WorkspaceMember: name = "workspace member"_str; break;
        case lito::package::ProjectRootRole::AssociatedTest: name = "test"_str; break;
        }
        return formatter.write_str(name);
    }
};

} // namespace rstd
