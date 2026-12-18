export module lito.cpp:package.adapter;

import rstd;
import lito.core;
import lito.system;
import :build.configuration;
import :build.profile;
import :compiler.parser;
import :package.metadata;
import :package.spec;
import :source.discovery;
import :usage;

using namespace rstd::prelude;
using namespace lito::system;

export namespace lito::cpp
{

auto clone_usage_requirements(const UsageRequirements& usage) -> UsageRequirements;

auto make_package_condition_context(const lito::package::ResolvedPackage& package,
                                    const BuildConfiguration&             configuration,
                                    const ProfileSpec&                    profile,
                                    const BuildPlatform& platform) -> lito::condition::Context;

auto resolve_target_source_groups(lito::package::ResolvedPackage& package,
                                  const lito::condition::Context& context)
    -> lito::package::PackageResult<empty>;

auto resolve_external_dependency_conditions(lito::package::ResolvedPackage& package,
                                            const lito::condition::Context& context)
    -> lito::package::PackageResult<empty>;

auto apply_package_configuration(lito::package::ResolvedPackage& package,
                                 const BuildConfiguration&       configuration,
                                 const ProfileSpec&              profile,
                                 const BuildPlatform&            platform,
                                 bool has_library) -> lito::package::PackageResult<empty>;

struct SourceLanguages {
    bool c {};
    bool cpp {};
};

auto selected_source_languages(const lito::package::ResolvedPackageGraph& graph,
                               const Vec<lito::package::PackageTargetId>& effective_targets)
    -> SourceLanguages;

struct ExternalPackageUsage {
    String                       package;
    Vec<ExternalDependencyUsage> dependencies;
    bool                         consumed { false };
};

struct ExternalUsageCatalog {
    Vec<ExternalPackageUsage> packages;

    auto take(ref<str> package) -> lito::package::PackageResult<Vec<ExternalDependencyUsage>>;

    auto all_consumed() const noexcept -> bool;
};

auto resolve_external_usage(Vec<ExternalDependencyUsage>    dependencies,
                            lito::manifest::PackageLanguage language,
                            const CppArgumentParser&        parser)
    -> lito::package::PackageResult<Vec<ResolvedExternalDependency>>;

struct RegistryPrefixName {
    ref<lito::registry::RegistryId> identity;
    ref<str>                        name;
};

auto adapt_package_graph_metadata(lito::package::ResolvedPackageGraph        graph,
                                  const Vec<String>&                         selected_package_names,
                                  const Vec<lito::package::PackageTargetId>& selected_targets,
                                  const Vec<lito::package::PackageTargetId>& available_targets,
                                  const BuildConfiguration&                  configuration,
                                  ProfileSpec                                profile,
                                  const BuildPlatform&                       platform,
                                  ExternalUsageCatalog                       external_usage,
                                  ExternalSourceRootCatalog                  external_sources,
                                  const CppArgumentParser&                   argument_parser,
                                  slice<lito::package::PackageTargetId>      metadata_targets  = {},
                                  slice<lito::package::PackageTargetId>      host_tool_targets = {},
                                  slice<RegistryPrefixName>                  registry_prefixes = {})
    -> lito::package::PackageResult<PackageMetadata>;

auto append_package_sources(PackageSpec& package, Vec<ResolvedTargetSources> source_sets)
    -> lito::package::PackageResult<empty>;

auto snapshot_package(const PackageMetadata&          metadata,
                      Vec<ResolvedTargetSources>      source_sets,
                      const lito::system::TargetInfo& target_info)
    -> lito::package::PackageResult<PackageSpec>;

auto finalize_package(PackageMetadata                 metadata,
                      Vec<ResolvedTargetSources>      source_sets,
                      const lito::system::TargetInfo& target_info)
    -> lito::package::PackageResult<PackageSpec>;

} // namespace lito::cpp
