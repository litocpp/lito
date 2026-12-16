module lito.core:manifest.dependency_schema;

import rstd;
import :manifest.dependency;
import :manifest.error;
import :manifest.wire;
import :npm;
import :manifest.wire.dependency;
import :manifest.wire.document;
import :manifest.wire.external;

using namespace rstd::prelude;
using namespace lito::manifest;

struct ParsedExternalSources {
    Vec<PackageExternalSourceDeclaration> explicit_sources;
    Vec<WorkspaceExternalSourceReference> workspace_sources;
};

struct ParsedDependencies {
    Vec<DeclaredDependency>           explicit_dependencies;
    Vec<WorkspaceDependencyReference> workspace_dependencies;
};

struct ParsedRuntimeDependencies {
    Vec<DeclaredRuntimeDependency>           explicit_dependencies;
    Vec<WorkspaceRuntimeDependencyReference> workspace_dependencies;
};

struct ParsedExternalDependencies {
    Vec<lito::dependency::PkgConfigExternalDependency> pkg_config;
    Vec<WorkspacePkgConfigExternalDependencyReference> workspace_pkg_config;
    Vec<lito::dependency::CMakeDependencyRequirement>  cmake;
    Vec<WorkspaceCMakeExternalDependencyReference>     workspace_cmake;
    Vec<lito::dependency::CargoDependencyRequirement>  cargo;
    Vec<WorkspaceCargoExternalDependencyReference>     workspace_cargo;
};

struct ParsedWorkspaceExternalDependencies {
    Vec<WorkspacePkgConfigExternalDependencyDefinition> pkg_config;
    Vec<WorkspaceCMakeExternalDependencyDefinition>     cmake;
    Vec<WorkspaceCargoExternalDependencyDefinition>     cargo;
};

auto parse_dependencies(
    Option<rstd::collections::BTreeMap<String, wire::Dependency<wire::DependencyMode::Normal>>>
        value) -> ManifestSchemaResult<ParsedDependencies>;

auto parse_dependencies(
    Option<rstd::collections::BTreeMap<String, wire::Dependency<wire::DependencyMode::Development>>>
        value) -> ManifestSchemaResult<ParsedDependencies>;

auto parse_npm_dependencies(Option<wire::NpmDependencies> value)
    -> ManifestSchemaResult<Vec<lito::npm::Requirement>>;

auto parse_package_external_sources(
    Option<rstd::collections::BTreeMap<String, wire::ExternalSource<false>>> value,
    ref<rstd::path::Path> root) -> ManifestSchemaResult<ParsedExternalSources>;

auto parse_workspace_external_sources(
    Option<rstd::collections::BTreeMap<String, wire::ExternalSource<true>>> value)
    -> ManifestSchemaResult<Vec<WorkspaceExternalSourceDefinition>>;

auto contains_dependency(const ParsedDependencies& dependencies, ref<str> name) -> bool;

auto parse_runtime_dependencies(
    Option<rstd::collections::BTreeMap<String, wire::Dependency<wire::DependencyMode::Runtime>>>
        value) -> ManifestSchemaResult<ParsedRuntimeDependencies>;

auto contains_dependency(const ParsedRuntimeDependencies& dependencies, ref<str> name) -> bool;

auto parse_workspace_dependencies(
    Option<rstd::collections::BTreeMap<String, wire::Dependency<wire::DependencyMode::Workspace>>>
        value) -> ManifestSchemaResult<Vec<WorkspaceDependencyDefinition>>;

auto parse_external_dependencies(Option<wire::ExternalDependencies<false>> value)
    -> ManifestSchemaResult<ParsedExternalDependencies>;

auto parse_workspace_external_dependencies(Option<wire::ExternalDependencies<true>> value)
    -> ManifestSchemaResult<ParsedWorkspaceExternalDependencies>;
