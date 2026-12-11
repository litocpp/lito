export module lito.driver:install.catalog.model;

import rstd;
import lito.core;
import :install.package;

using namespace rstd::prelude;

export namespace lito
{

enum class InstallManagedPackageLayout
{
    DirectBin,
    IsolatedPrefix,
    SharedPrefix,
};

enum class InstallOwnedEntryKind
{
    File,
    SoftLink,
};

enum class InstallOwnedProductionKind
{
    Copy,
    Link,
    LitoLink,
};

struct InstallOwnedProduction {
    InstallOwnedProductionKind             kind { InstallOwnedProductionKind::Copy };
    String                                 variant_identity;
    String                                 link_identity;
    Option<lito::artifact::ElfRunpath>     runtime_search;
    Option<lito::manifest::ProfileRunpath> profile_runpath;

    auto clone() const -> InstallOwnedProduction {
        return InstallOwnedProduction {
            .kind             = kind,
            .variant_identity = variant_identity.clone(),
            .link_identity    = link_identity.clone(),
            .runtime_search   = runtime_search.is_some() ? Some(runtime_search->clone()) : None(),
            .profile_runpath  = as<Clone>(profile_runpath).clone(),
        };
    }
};

struct InstallOwnedEntry {
    PathBuf                        logical_destination;
    PathBuf                        physical_destination;
    InstallOwnedEntryKind          kind { InstallOwnedEntryKind::File };
    String                         origin;
    Option<PathBuf>                link_target;
    InstallOwnedProduction         production;
    Vec<lito::artifact::StripMode> transforms;

    auto clone() const -> InstallOwnedEntry {
        return InstallOwnedEntry {
            .logical_destination  = logical_destination.clone(),
            .physical_destination = physical_destination.clone(),
            .kind                 = kind,
            .origin               = origin.clone(),
            .link_target          = link_target.is_some() ? Some(link_target->clone()) : None(),
            .production           = production.clone(),
            .transforms           = as<Clone>(transforms).clone(),
        };
    }
};

struct InstallStoredRuntimeDependency {
    String package_id;
    String name;
    String source_identity;

    auto clone() const -> InstallStoredRuntimeDependency {
        return InstallStoredRuntimeDependency {
            .package_id      = package_id.clone(),
            .name            = name.clone(),
            .source_identity = source_identity.clone(),
        };
    }
};

struct InstallPackageInfo {
    InstallPackageIdentity              identity;
    String                              version;
    InstallSourceProvenance             provenance;
    String                              profile;
    String                              target;
    InstallManagedPackageLayout         layout { InstallManagedPackageLayout::DirectBin };
    Vec<InstallOwnedEntry>              entries;
    Vec<InstallStoredRuntimeDependency> runtime_dependencies;

    auto clone() const -> InstallPackageInfo {
        auto copied_entries      = entries.iter()
                                       .map([](auto entry) {
                                      return entry->clone();
                                       })
                                       .collect<Vec<InstallOwnedEntry>>();
        auto copied_dependencies = runtime_dependencies.iter()
                                       .map([](auto dependency) {
                                           return dependency->clone();
                                       })
                                       .collect<Vec<InstallStoredRuntimeDependency>>();
        return InstallPackageInfo {
            .identity             = identity.clone(),
            .version              = version.clone(),
            .provenance           = provenance.clone(),
            .profile              = profile.clone(),
            .target               = target.clone(),
            .layout               = layout,
            .entries              = rstd::move(copied_entries),
            .runtime_dependencies = rstd::move(copied_dependencies),
        };
    }
};

struct InstallCatalog {
    Vec<InstallPackageInfo> packages;
};

} // namespace lito
