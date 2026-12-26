module;
#include <rstd/enum.hpp>

export module lito.cpp:package.target;

import rstd;
import lito.core;
import lito.frontend;
import :build.scan;
import :compiler.option;
import :source.discovery;

using namespace rstd::prelude;

export namespace lito::cpp
{

enum class ArtifactKind
{
    StaticLibrary,
    CompilerPlugin,
    ProcMacroProvider,
    SharedLibrary,
    AttachmentArchive,
    Executable,
    TestExecutable,
    BenchmarkExecutable,
    CompileTest,
    ExampleExecutable,
};

struct DependencySpec {
    lito::package::PackageTargetId          target;
    lito::dependency::DependencyConsumption consumption;
    lito::package::LinkSelection            links;

    auto clone() const -> DependencySpec {
        return DependencySpec { .target      = target.clone(),
                                .consumption = consumption,
                                .links       = links };
    }
};

inline auto declares_attribute(slice<lito::manifest::PluginAttributeManifest> attributes,
                               ref<str>                                       scope,
                               ref<str> name) noexcept -> bool {
    for (const auto& attr : attributes)
        if (attr.scope == scope && attr.name == name) return true;
    return false;
}

struct ProcMacroDependencySpec {
    String                                       package;
    Vec<lito::manifest::PluginAttributeManifest> attributes;

    auto provides_attribute(ref<str> scope, ref<str> name) const noexcept -> bool {
        return declares_attribute(attributes.as_slice(), scope, name);
    }

    auto clone() const -> ProcMacroDependencySpec {
        return ProcMacroDependencySpec {
            .package    = package.clone(),
            .attributes = attributes.clone(),
        };
    }
};

struct CompilerPluginDependencySpec {
    String                                       package;
    bool                                         attribute_only {};
    Vec<lito::manifest::PluginAttributeManifest> attributes;
    Vec<lito::manifest::PluginOutputManifest>    outputs;

    auto may_use_attributes(const frontend::AttributeScopeUsage& usage) const -> bool {
        if (attributes.is_empty()) return usage.may_use(package.as_str());
        for (const auto& attribute : attributes)
            if (usage.may_use(attribute.scope.as_str())) return true;
        return false;
    }

    auto provides_attribute(ref<str> scope, ref<str> name) const noexcept -> bool {
        if (attributes.is_empty()) return package == scope;
        return declares_attribute(attributes.as_slice(), scope, name);
    }

    auto clone() const -> CompilerPluginDependencySpec {
        return CompilerPluginDependencySpec {
            .package        = package.clone(),
            .attribute_only = attribute_only,
            .attributes     = as<Clone>(attributes).clone(),
            .outputs        = as<Clone>(outputs).clone(),
        };
    }
};

struct HostToolDependencySpec {
    String                              package;
    Vec<lito::package::PackageTargetId> targets;

    auto clone() const -> HostToolDependencySpec {
        return HostToolDependencySpec {
            .package = package.clone(),
            .targets = targets.iter()
                           .map([](auto target) {
                               return target->clone();
                           })
                           .collect<Vec<lito::package::PackageTargetId>>(),
        };
    }
};

struct TransformedSource {
    PathBuf         logical_path;
    PathBuf         physical_path;
    PathBuf         overlay;
    String          producer_identity;
    String          original_source_identity;
    Option<PathBuf> source_map;
};

struct TargetSource {
    PathBuf                                     relative_path;
    PathBuf                                     path;
    PathBuf                                     source_root;
    String                                      origin_identity;
    bool                                        external { false };
    bool                                        generated { false };
    Option<lito::manifest::FixedSourceStandard> standard;
    CppSourceDialect                            cpp_dialect { CppSourceDialect::Cpp };
    Option<String>                              expected_module;
    Option<SourceScanArtifact>                  scan_artifact;
    Option<TransformedSource>                   transformed;
};

struct AttachmentTarget {
    lito::package::PackageTargetId consumer_target;
    lito::package::PackageTargetId library_target;
};

struct ResolvedCompileTestCase {
    String                             name;
    PathBuf                            source;
    lito::manifest::CompileTestOutcome outcome { lito::manifest::CompileTestOutcome::Failure };
    CppArgumentLayer                   arguments;
    Vec<String>                        diagnostic_contains;
    Vec<String>                        diagnostic_contains_any;
};

} // namespace lito::cpp
