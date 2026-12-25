module lito.core:manifest.target_schema;

import rstd;
import rstd.serde;
import :manifest.target;
import :manifest.name;
import :manifest.conditional;
import :condition;
import :manifest.error;
import :package.identity;
import :dependency.usage;
import lito.system;
import :manifest.profile;
import :manifest.language;
import :manifest.primitives;
import :manifest.convention;
import :manifest.wire;
import :manifest.wire.target;
import :manifest.wire.common;
import :source.tree;
import :manifest.locator;

using namespace rstd::prelude;
using PathBuf = rstd::path::PathBuf;
using namespace lito::system;
using namespace rstd::literals;
using namespace lito::manifest;
using DataPath = rstd::serde::DataPath;

auto relative_path(String text, ref<str> context) -> ManifestSchemaResult<PathBuf>;

auto resolve_package_source_root(Option<String> declared, ref<rstd::path::Path> root)
    -> ManifestSchemaResult<PathBuf>;

auto install_relative_path(String text, ref<str> context) -> ManifestSchemaResult<PathBuf>;

auto declared_paths(Option<Vec<String>> value, ref<str> context, bool required)
    -> ManifestSchemaResult<Vec<PathBuf>>;

auto parse_target_predicate(Option<wire::Predicate> value, ref<str> context)
    -> ManifestSchemaResult<TargetPredicate>;

auto validate_target_layouts(const Vec<PackageTargetManifest>&     targets,
                             ref<rstd::path::Path>                 package_root,
                             ref<rstd::path::Path>                 source_root,
                             Option<ref<lito::source::SourceTree>> embedded)
    -> ManifestSchemaResult<empty>;

auto parse_source_options(Option<wire::SourceOptions> value)
    -> ManifestSchemaResult<Vec<SourceOptionsManifest>>;

auto parse_source_groups(Option<wire::SourceGroups> value)
    -> ManifestSchemaResult<Vec<SourceGroupManifest>>;

auto parse_library_target(Option<wire::LibraryTarget> value,
                          ref<str>                    package_name,
                          PackageLanguage             language)
    -> ManifestSchemaResult<Option<PackageTargetManifest>>;

auto parse_plugin_target(Option<wire::PluginTarget> value,
                         ref<str>                   package_name,
                         PackageLanguage            language)
    -> ManifestSchemaResult<Option<PackageTargetManifest>>;

auto parse_pmacro_target(Option<wire::ModuleTarget> value,
                         ref<str>                   package_name,
                         PackageLanguage            language)
    -> ManifestSchemaResult<Option<PackageTargetManifest>>;

auto parse_compile_tests(Vec<wire::CompileTestCase> cases)
    -> ManifestSchemaResult<Vec<CompileTestCase>>;

auto parse_usage(wire::Usage                           value,
                 ref<rstd::path::Path>                 root,
                 ref<str>                              context  = "manifest.usage"_str,
                 Option<ref<lito::source::SourceTree>> embedded = None())
    -> ManifestSchemaResult<lito::dependency::DeclaredUsageRequirements>;

auto parse_usage(Option<wire::Usage>                   value,
                 ref<rstd::path::Path>                 root,
                 ref<str>                              context  = "manifest.usage"_str,
                 Option<ref<lito::source::SourceTree>> embedded = None())
    -> ManifestSchemaResult<lito::dependency::DeclaredUsageRequirements>;

auto parse_conditional_configurations(Option<Vec<wire::Condition>> value,
                                      ref<rstd::path::Path>        root)
    -> ManifestSchemaResult<Vec<ConditionalConfiguration>>;

auto parse_features(Option<wire::Features> value) -> ManifestSchemaResult<Vec<FeatureDeclaration>>;

auto parse_runnable_targets(Option<Vec<wire::BinaryTarget>>  value,
                            lito::package::PackageTargetKind kind,
                            ref<str>                         key,
                            PackageLanguage                  language)
    -> ManifestSchemaResult<Vec<PackageTargetManifest>>;

auto parse_runnable_targets(Option<Vec<wire::CdylibTarget>>  value,
                            lito::package::PackageTargetKind kind,
                            ref<str>                         key,
                            PackageLanguage                  language)
    -> ManifestSchemaResult<Vec<PackageTargetManifest>>;

auto parse_runnable_targets(Option<Vec<wire::TestTarget>>    value,
                            lito::package::PackageTargetKind kind,
                            ref<str>                         key,
                            PackageLanguage                  language)
    -> ManifestSchemaResult<Vec<PackageTargetManifest>>;

auto parse_runnable_targets(Option<Vec<wire::BenchmarkTarget>> value,
                            lito::package::PackageTargetKind   kind,
                            ref<str>                           key,
                            PackageLanguage                    language)
    -> ManifestSchemaResult<Vec<PackageTargetManifest>>;

auto parse_runnable_targets(Option<Vec<wire::ExampleTarget>> value,
                            lito::package::PackageTargetKind kind,
                            ref<str>                         key,
                            PackageLanguage                  language)
    -> ManifestSchemaResult<Vec<PackageTargetManifest>>;
