export module lito.cpp:modules.graph;

import rstd;
import lito.core;
import :bmi;
import :build.scan;
import :build.plan;
import :build.unit;
import :header;
import :modules.error;
import :package.metadata;
import :package.spec;

using namespace rstd::prelude;
using namespace rstd::literals;

export namespace lito::cpp
{

using DiscoveryUnitId  = usize;
using HeaderArtifactId = usize;

struct IncrementalModuleRequirement {
    RequiredModule          requirement;
    String                  provider_key;
    Option<DiscoveryUnitId> provider;
};

struct IncrementalScanUnit {
    Option<TargetId>                  target;
    String                            target_identity;
    PathBuf                           source;
    String                            context_identity;
    String                            standard_library_context_identity;
    bool                              cpp { false };
    bool                              complete { false };
    bool                              provider_allowed { true };
    Option<frontend::ProvidedModule>  provided;
    Vec<IncrementalModuleRequirement> requirements;
    Vec<HeaderArtifactId>             header_inputs;
};

struct IncrementalHeaderArtifact {
    String               physical_identity;
    Vec<PathBuf>         paths;
    HeaderClassification classification;
    Vec<DiscoveryUnitId> consumers;
};

struct SemanticScanGraphStatistics {
    usize headers {};
    usize project_headers {};
    usize external_headers {};
    usize toolchain_headers {};
    usize unknown_headers {};
    usize ambiguous_headers {};
    usize header_edges {};
    usize pending_peak {};
    usize unresolved_peak {};
    usize reactivations {};
    usize incremental_retained_bytes {};
    usize resolved_retained_bytes {};
};

struct IncrementalSemanticScanGraph {
    Vec<IncrementalScanUnit>       units;
    Vec<IncrementalHeaderArtifact> headers;
    SemanticScanGraphStatistics    statistics;
};

auto incremental_graph_retained_bytes(const Vec<IncrementalScanUnit>&       units,
                                      const Vec<IncrementalHeaderArtifact>& headers) noexcept
    -> usize;

class SemanticScanGraphBuilder {
    using UnitMap          = rstd::collections::BTreeMap<String, DiscoveryUnitId>;
    using ProviderRegistry = rstd::collections::BTreeMap<String, Vec<DiscoveryUnitId>>;
    using HeaderMap        = rstd::collections::BTreeMap<String, HeaderArtifactId>;

public:
    static auto make(const PackageMetadata&          package,
                     const ResolvedNativeTargetPlan& plan,
                     const HeaderOwnershipIndex&     ownership) -> SemanticScanGraphBuilder;
    static auto make(const PackageSpec&          package,
                     const PackagePlan&          plan,
                     const HeaderOwnershipIndex& ownership) -> SemanticScanGraphBuilder;

    auto register_project_unit(TargetId              target,
                               ref<rstd::path::Path> source,
                               ref<str>              context_identity,
                               ref<str>              standard_library_context_identity,
                               bool                  provider_allowed = true) -> DiscoveryUnitId;

    auto completed_project_module(TargetId target, ref<rstd::path::Path> source) const
        -> Option<Option<ref<str>>>;

    auto complete(DiscoveryUnitId unit, const SourceScanArtifact& artifact)
        -> Result<empty, String>;

    auto seal_ready_targets() -> Vec<String>;

    // Query after registering the next frontier, including potential imports from unfinished targets.
    auto pending_discovery_targets() const -> Vec<TargetId>;

    auto finish_discovery() -> Result<Vec<String>, String>;

    auto finalize(const Vec<PreparedUnit>& units,
                  const Vec<ScanResult>& scans) && -> Result<IncrementalSemanticScanGraph, String>;
    auto snapshot(const Vec<PreparedUnit>& units, const Vec<ScanResult>& scans) const
        -> Result<IncrementalSemanticScanGraph, String>;

private:
    struct TargetState {
        lito::package::PackageTargetId identity;
        usize                          pending {};
        bool                           selected { false };
        bool                           sealed { false };
    };

    template<typename Target>
    static auto from_targets(const Vec<Target>&          targets,
                             const Vec<TargetId>&        order,
                             const Vec<Vec<TargetId>>&   visible,
                             const HeaderOwnershipIndex& ownership) -> SemanticScanGraphBuilder;

    SemanticScanGraphBuilder(const HeaderOwnershipIndex& ownership,
                             Vec<TargetState>            targets,
                             Vec<Vec<TargetId>>          reverse_importers,
                             Vec<String>                 owned_domains)
        : ownership_(rstd::addressof(ownership)),
          targets_(rstd::move(targets)),
          reverse_importers_(rstd::move(reverse_importers)),
          owned_domains_(rstd::move(owned_domains)),
          units_(Vec<IncrementalScanUnit>::make()),
          unit_index_(UnitMap::make()),
          providers_(ProviderRegistry::make()),
          headers_(Vec<IncrementalHeaderArtifact>::make()),
          header_index_(HeaderMap::make()) {}

    auto register_completed_standard_unit(const PreparedUnit& unit, const ScanResult& scan)
        -> Result<DiscoveryUnitId, String>;
    auto unit_key(TargetId target, ref<rstd::path::Path> source) const -> String;
    auto provider_key(ref<str> logical_name, ref<str> context_identity) const -> String;
    auto add_header(DiscoveryUnitId unit, ref<rstd::path::Path> path)
        -> Result<HeaderArtifactId, String>;
    auto bind_provider(ref<str> key, DiscoveryUnitId provider) -> void;
    auto clone_unit(const IncrementalScanUnit& unit) const -> IncrementalScanUnit;
    auto clone_builder() const -> SemanticScanGraphBuilder;

    const HeaderOwnershipIndex*    ownership_ {};
    Vec<TargetState>               targets_;
    Vec<Vec<TargetId>>             reverse_importers_;
    Vec<String>                    owned_domains_;
    Vec<IncrementalScanUnit>       units_;
    UnitMap                        unit_index_;
    ProviderRegistry               providers_;
    Vec<IncrementalHeaderArtifact> headers_;
    HeaderMap                      header_index_;
    usize                          pending_ {};
    usize                          pending_peak_ {};
    usize                          unresolved_ {};
    usize                          unresolved_peak_ {};
    usize                          reactivations_ {};
};

struct ResolvedSemanticBuildGraph {
    Vec<UnitId>                 c_units;
    Vec<UnitId>                 cpp_units;
    Vec<UnitId>                 compile_order;
    Vec<Vec<UnitId>>            direct_inputs;
    Vec<Vec<UnitId>>            resolved_inputs;
    Vec<Vec<UnitId>>            public_inputs;
    SemanticScanGraphStatistics statistics;
};

auto resolved_graph_retained_bytes(const ResolvedSemanticBuildGraph& graph) noexcept -> usize;

auto resolve_semantic_build(const PackagePlan&           package,
                            const Vec<PreparedUnit>&     units,
                            const Vec<ScanResult>&       scans,
                            IncrementalSemanticScanGraph incremental,
                            const BmiFormatIdentity&     format)
    -> ModuleResult<ResolvedSemanticBuildGraph>;

} // namespace lito::cpp
