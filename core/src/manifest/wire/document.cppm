export module lito.core:manifest.wire.document;
import rstd;
import rstd.toml;
import :manifest.error;
import :manifest.wire;
import :manifest.wire.common;
import :manifest.wire.target;
import :manifest.wire.dependency;
import :manifest.wire.external;
import :manifest.wire.profile;
using namespace rstd::prelude;

export namespace lito::manifest::wire
{
struct CompileTests {
    Vec<CompileTestCase> cases;
};
} // namespace lito::manifest::wire

export namespace lito::manifest::wire
{
template<bool Workspace>
struct ExternalDependencies {
    Option<rstd::collections::BTreeMap<String, PkgConfig<Workspace>>>     pkg_config;
    Option<rstd::collections::BTreeMap<String, CMakeExternal<Workspace>>> cmake;
    Option<rstd::collections::BTreeMap<String, CargoExternal<Workspace>>> cargo;
};
} // namespace lito::manifest::wire

export namespace lito::manifest::wire
{
struct Workspace {
    String                   name;
    Vec<String>              members;
    Option<Vec<String>>      default_members;
    Option<WorkspacePackage> package;
    Option<rstd::collections::BTreeMap<String, Dependency<DependencyMode::Workspace>>> dependencies;
    Option<rstd::collections::BTreeMap<String, ExternalSource<true>>> external_sources;
    Option<ExternalDependencies<true>>                                external_dependencies;
};
} // namespace lito::manifest::wire

export namespace lito::manifest::wire
{
struct Document {
    Option<Workspace>                                                               workspace;
    Option<Package>                                                                 package;
    Option<LibraryTarget>                                                           lib;
    Option<PluginTarget>                                                            plugin;
    Option<ModuleTarget>                                                            pmacro;
    Option<Vec<BinaryTarget>>                                                       bin;
    Option<Vec<CdylibTarget>>                                                       cdylib;
    Option<Vec<TestTarget>>                                                         test;
    Option<Vec<BenchmarkTarget>>                                                    bench;
    Option<Vec<ExampleTarget>>                                                      example;
    Option<CompileTests>                                                            compile_test;
    Option<Usage>                                                                   usage;
    Option<rstd::collections::BTreeMap<String, Dependency<DependencyMode::Normal>>> dependencies;
    Option<rstd::collections::BTreeMap<String, Dependency<DependencyMode::Development>>>
        dev_dependencies;
    Option<rstd::collections::BTreeMap<String, Dependency<DependencyMode::Runtime>>>
                                                                       runtime_dependencies;
    Option<ExternalDependencies<false>>                                external_dependencies;
    Option<rstd::collections::BTreeMap<String, ExternalSource<false>>> external_sources;
    Option<SourceOptions>                                              source_options;
    Option<SourceGroups>                                               source_groups;
    Option<BuildTools>                                                 build_tools;
    Option<NpmDependencies>                                            npm_dependencies;
    Option<Script>                                                     script;
    Option<Profiles>                                                   profile;
    Option<Vec<Condition>>                                             when;
    Option<Features>                                                   features;
};

auto decode_document(const rstd::toml::Value& value, bool embedded)
    -> ManifestSchemaResult<Document>;

} // namespace lito::manifest::wire
