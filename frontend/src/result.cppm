export module lito.frontend.result;

import rstd;
import lito.frontend.lexical;

using namespace rstd::prelude;

export namespace lito::frontend
{

struct ProvidedModule : DefaultInClass<ProvidedModule, Clone> {
    String logical_name;
    bool   is_interface { false };

    auto clone() const -> ProvidedModule;
};

struct DependencyLocation : DefaultInClass<DependencyLocation, Clone> {
    rstd::path::PathBuf path;
    usize               line {};

    auto clone() const -> DependencyLocation;
};

struct ModuleImport : DefaultInClass<ModuleImport, Clone> {
    String             logical_name;
    DependencyLocation location;
    bool               exported { false };

    auto clone() const -> ModuleImport;
};

struct ScopedAttributeUse : DefaultInClass<ScopedAttributeUse, Clone> {
    String scope;
    String name;

    auto clone() const -> ScopedAttributeUse;
};

enum class AttributeSyntax
{
    Cpp,
    Gnu,
    Declspec,
};

struct AttributeUse : DefaultInClass<AttributeUse, Clone> {
    AttributeSyntax    syntax { AttributeSyntax::Cpp };
    String             scope;
    String             name;
    DependencyLocation location;
    usize              column {};

    auto clone() const -> AttributeUse {
        return AttributeUse {
            .syntax   = syntax,
            .scope    = scope.clone(),
            .name     = name.clone(),
            .location = location.clone(),
            .column   = column,
        };
    }
};

enum class IncludeLookupKind
{
    Quoted,
    Angled,
    NextQuoted,
    NextAngled,
};

struct ResolvedIncludeCandidate {
    rstd::path::PathBuf requested_path;
    rstd::path::PathBuf canonical_path;
    usize               search_index {};
};

struct IncludeLookupDependency {
    IncludeLookupKind                kind { IncludeLookupKind::Quoted };
    String                           name;
    rstd::path::PathBuf              including_path;
    Option<usize>                    previous_search_index;
    Vec<rstd::path::PathBuf>         missing_candidates;
    Option<ResolvedIncludeCandidate> resolved;
};

enum class EmbedLookupKind
{
    Quoted,
    Angled,
};

struct ResolvedEmbedCandidate {
    rstd::path::PathBuf requested_path;
    rstd::path::PathBuf canonical_path;
    usize               search_index {};
};

struct EmbedLookupDependency {
    EmbedLookupKind                kind { EmbedLookupKind::Quoted };
    String                         name;
    rstd::path::PathBuf            including_path;
    Vec<rstd::path::PathBuf>       missing_candidates;
    Option<ResolvedEmbedCandidate> resolved;
};

auto lookup_candidate_exists(ref<rstd::path::Path> path) -> rstd::io::Result<bool> {
    auto exists = rstd::fs::exists(path);
    if (exists.is_ok()) return exists;
    auto error = rstd::move(exists).unwrap_err();
    auto kind  = error.kind();
    if (kind == rstd::io::error::ErrorKind { rstd::io::error::ErrorKind::NotFound } ||
        kind == rstd::io::error::ErrorKind { rstd::io::error::ErrorKind::NotADirectory }) {
        return Ok(false);
    }
    return Err(rstd::move(error));
}

struct EmbeddedInput : DefaultInClass<EmbeddedInput, Clone> {
    rstd::path::PathBuf path;
    u64                 size {};
    String              digest;
    usize               offset {};
    usize               length {};

    auto clone() const -> EmbeddedInput;
};

enum class ExternalMacroState
{
    Defined,
    Undefined,
};

struct ExternalMacroMaterialization : DefaultInClass<ExternalMacroMaterialization, Clone> {
    String             name;
    String             dependency_key;
    String             value_identity;
    ExternalMacroState state { ExternalMacroState::Undefined };
    Option<String>     compiler_definition;

    auto clone() const -> ExternalMacroMaterialization;
};

struct AttributeScopeUsage : DefaultInClass<AttributeScopeUsage, Clone> {
    Vec<String> scopes;
    bool        complete {};

    auto clone() const -> AttributeScopeUsage {
        return AttributeScopeUsage { .scopes = as<Clone>(scopes).clone(), .complete = complete };
    }

    auto observe(ref<str> scope) -> void {
        for (const auto& existing : scopes) {
            if (existing == scope) return;
        }
        scopes.push(String::make(scope));
    }

    auto may_use(ref<str> scope) const -> bool {
        if (! complete) return true;
        for (const auto& existing : scopes) {
            if (existing == scope) return true;
        }
        return false;
    }
};

struct FrontendResult : DefaultInClass<FrontendResult, Clone> {
    rstd::path::PathBuf               source;
    Option<ProvidedModule>            provided;
    Option<String>                    implementation_module;
    Vec<ModuleImport>                 imports;
    Vec<ScopedAttributeUse>           scoped_attributes;
    Vec<AttributeUse>                 attribute_uses;
    AttributeScopeUsage               attribute_scopes;
    Vec<rstd::path::PathBuf>          header_inputs;
    Vec<EmbeddedInput>                embedded_inputs;
    Vec<ExternalMacroMaterialization> external_macros;
    String                            preprocessor_environment;
    usize                             input_bytes {};

    auto clone() const -> FrontendResult;
};

struct FrontendSnapshot : DefaultInClass<FrontendSnapshot, Clone> {
    rstd::path::PathBuf               source;
    Option<ProvidedModule>            provided;
    Option<String>                    implementation_module;
    Vec<ModuleImport>                 imports;
    Vec<ScopedAttributeUse>           scoped_attributes;
    Vec<AttributeUse>                 attribute_uses;
    AttributeScopeUsage               attribute_scopes;
    Vec<rstd::path::PathBuf>          header_inputs;
    Vec<EmbeddedInput>                embedded_inputs;
    Vec<ExternalMacroMaterialization> external_macros;
    String                            preprocessor_environment;
    usize                             input_bytes {};

    auto clone() const -> FrontendSnapshot;
};

struct SourceSnapshotObservation {
    lexical::SharedSourceSnapshot snapshot;
    Option<rstd::path::PathBuf>   requested_path;

    auto path() const noexcept -> ref<rstd::path::Path> {
        return requested_path.is_some() ? requested_path->as_path() : snapshot->path.as_path();
    }
};

struct UncachedFrontendAnalysis {
    FrontendResult                 result;
    Vec<IncludeLookupDependency>   include_lookups;
    Vec<EmbedLookupDependency>     embed_lookups;
    Vec<SourceSnapshotObservation> source_snapshots;
};

enum class FrontendAnalysisOrigin
{
    Native,
    PersistentCache,
    Uncacheable,
};

struct FrontendAnalysis : DefaultInClass<FrontendAnalysis, Clone> {
    FrontendResult         result;
    String                 context_identity;
    String                 receipt;
    FrontendAnalysisOrigin origin { FrontendAnalysisOrigin::Native };

    auto clone() const -> FrontendAnalysis;
};

auto ProvidedModule::clone() const -> ProvidedModule {
    return ProvidedModule {
        .logical_name = logical_name.clone(),
        .is_interface = is_interface,
    };
}

auto DependencyLocation::clone() const -> DependencyLocation {
    return DependencyLocation {
        .path = path.clone(),
        .line = line,
    };
}

auto ModuleImport::clone() const -> ModuleImport {
    return ModuleImport {
        .logical_name = logical_name.clone(),
        .location     = as<Clone>(location).clone(),
        .exported     = exported,
    };
}

auto ScopedAttributeUse::clone() const -> ScopedAttributeUse {
    return ScopedAttributeUse {
        .scope = scope.clone(),
        .name  = name.clone(),
    };
}

auto ExternalMacroMaterialization::clone() const -> ExternalMacroMaterialization {
    return ExternalMacroMaterialization {
        .name                = name.clone(),
        .dependency_key      = dependency_key.clone(),
        .value_identity      = value_identity.clone(),
        .state               = state,
        .compiler_definition = as<Clone>(compiler_definition).clone(),
    };
}

auto EmbeddedInput::clone() const -> EmbeddedInput {
    return EmbeddedInput {
        .path   = path.clone(),
        .size   = size,
        .digest = digest.clone(),
        .offset = offset,
        .length = length,
    };
}

auto FrontendResult::clone() const -> FrontendResult {
    return FrontendResult {
        .source                   = source.clone(),
        .provided                 = as<Clone>(provided).clone(),
        .implementation_module    = as<Clone>(implementation_module).clone(),
        .imports                  = as<Clone>(imports).clone(),
        .scoped_attributes        = as<Clone>(scoped_attributes).clone(),
        .attribute_uses           = as<Clone>(attribute_uses).clone(),
        .attribute_scopes         = attribute_scopes.clone(),
        .header_inputs            = as<Clone>(header_inputs).clone(),
        .embedded_inputs          = as<Clone>(embedded_inputs).clone(),
        .external_macros          = as<Clone>(external_macros).clone(),
        .preprocessor_environment = preprocessor_environment.clone(),
        .input_bytes              = input_bytes,
    };
}

auto FrontendSnapshot::clone() const -> FrontendSnapshot {
    return FrontendSnapshot {
        .source                   = source.clone(),
        .provided                 = as<Clone>(provided).clone(),
        .implementation_module    = as<Clone>(implementation_module).clone(),
        .imports                  = as<Clone>(imports).clone(),
        .scoped_attributes        = as<Clone>(scoped_attributes).clone(),
        .attribute_uses           = as<Clone>(attribute_uses).clone(),
        .attribute_scopes         = attribute_scopes.clone(),
        .header_inputs            = as<Clone>(header_inputs).clone(),
        .embedded_inputs          = as<Clone>(embedded_inputs).clone(),
        .external_macros          = as<Clone>(external_macros).clone(),
        .preprocessor_environment = preprocessor_environment.clone(),
        .input_bytes              = input_bytes,
    };
}

auto snapshot(const FrontendResult& result) -> FrontendSnapshot {
    return FrontendSnapshot {
        .source                   = result.source.clone(),
        .provided                 = as<Clone>(result.provided).clone(),
        .implementation_module    = as<Clone>(result.implementation_module).clone(),
        .imports                  = as<Clone>(result.imports).clone(),
        .scoped_attributes        = as<Clone>(result.scoped_attributes).clone(),
        .attribute_uses           = as<Clone>(result.attribute_uses).clone(),
        .attribute_scopes         = result.attribute_scopes.clone(),
        .header_inputs            = as<Clone>(result.header_inputs).clone(),
        .embedded_inputs          = as<Clone>(result.embedded_inputs).clone(),
        .external_macros          = as<Clone>(result.external_macros).clone(),
        .preprocessor_environment = result.preprocessor_environment.clone(),
        .input_bytes              = result.input_bytes,
    };
}

auto restore(FrontendSnapshot value) -> Option<FrontendResult> {
    if (value.source.is_empty() || value.preprocessor_environment.is_empty()) return None();
    if (value.provided.is_some() && value.provided->logical_name.is_empty()) return None();
    if (value.implementation_module.is_some() && value.implementation_module->is_empty())
        return None();
    for (const auto& imported : value.imports) {
        if (imported.logical_name.is_empty() || imported.location.path.is_empty()) return None();
    }
    for (const auto& scope : value.attribute_scopes.scopes) {
        if (scope.is_empty()) return None();
    }
    for (const auto& attribute : value.scoped_attributes) {
        if (attribute.scope.is_empty() || attribute.name.is_empty()) return None();
    }
    for (const auto& attribute : value.attribute_uses) {
        if (attribute.name.is_empty() || attribute.location.path.is_empty() ||
            attribute.location.line == usize {} || attribute.column == usize {})
            return None();
    }
    for (const auto& macro : value.external_macros) {
        if (macro.name.is_empty() || macro.dependency_key.is_empty() ||
            macro.value_identity.is_empty()) {
            return None();
        }
        if ((macro.state == ExternalMacroState::Defined) != macro.compiler_definition.is_some()) {
            return None();
        }
    }
    for (const auto& embedded : value.embedded_inputs) {
        if (embedded.path.is_empty() || embedded.digest.is_empty() ||
            embedded.size > u64(usize::MAX.to_primitive())) {
            return None();
        }
        auto size = usize(static_cast<size_t>(embedded.size.to_primitive()));
        if (embedded.offset > size || embedded.length > size - embedded.offset) {
            return None();
        }
    }
    return Some(FrontendResult {
        .source                   = rstd::move(value.source),
        .provided                 = rstd::move(value.provided),
        .implementation_module    = rstd::move(value.implementation_module),
        .imports                  = rstd::move(value.imports),
        .scoped_attributes        = rstd::move(value.scoped_attributes),
        .attribute_uses           = rstd::move(value.attribute_uses),
        .attribute_scopes         = rstd::move(value.attribute_scopes),
        .header_inputs            = rstd::move(value.header_inputs),
        .embedded_inputs          = rstd::move(value.embedded_inputs),
        .external_macros          = rstd::move(value.external_macros),
        .preprocessor_environment = rstd::move(value.preprocessor_environment),
        .input_bytes              = value.input_bytes,
    });
}

auto validate(const IncludeLookupDependency& lookup) -> Result<bool, String> {
    for (const auto& candidate : lookup.missing_candidates) {
        auto exists = lookup_candidate_exists(candidate.as_path());
        if (exists.is_err()) {
            return Err(rstd::format("cannot inspect include candidate '{}': {}",
                                    candidate.as_path(),
                                    rstd::move(exists).unwrap_err()));
        }
        if (*exists) return Ok(false);
    }
    if (lookup.resolved.is_none()) return Ok(true);
    auto exists = lookup_candidate_exists(lookup.resolved->requested_path.as_path());
    if (exists.is_err()) {
        return Err(rstd::format("cannot inspect include candidate '{}': {}",
                                lookup.resolved->requested_path.as_path(),
                                rstd::move(exists).unwrap_err()));
    }
    if (! *exists) return Ok(false);
    auto canonical = rstd::fs::canonicalize(lookup.resolved->requested_path.as_path());
    if (canonical.is_err()) {
        return Err(rstd::format("cannot resolve include candidate '{}': {}",
                                lookup.resolved->requested_path.as_path(),
                                rstd::move(canonical).unwrap_err()));
    }
    return Ok(canonical->as_path() == lookup.resolved->canonical_path.as_path());
}

auto validate(const EmbedLookupDependency& lookup) -> Result<bool, String> {
    for (const auto& candidate : lookup.missing_candidates) {
        auto exists = lookup_candidate_exists(candidate.as_path());
        if (exists.is_err()) {
            return Err(rstd::format("cannot inspect embed candidate '{}': {}",
                                    candidate.as_path(),
                                    rstd::move(exists).unwrap_err()));
        }
        if (*exists) return Ok(false);
    }
    if (lookup.resolved.is_none()) return Ok(true);
    auto exists = lookup_candidate_exists(lookup.resolved->requested_path.as_path());
    if (exists.is_err()) {
        return Err(rstd::format("cannot inspect embed candidate '{}': {}",
                                lookup.resolved->requested_path.as_path(),
                                rstd::move(exists).unwrap_err()));
    }
    if (! *exists) return Ok(false);
    auto canonical = rstd::fs::canonicalize(lookup.resolved->requested_path.as_path());
    if (canonical.is_err()) {
        return Err(rstd::format("cannot resolve embed candidate '{}': {}",
                                lookup.resolved->requested_path.as_path(),
                                rstd::move(canonical).unwrap_err()));
    }
    return Ok(canonical->as_path() == lookup.resolved->canonical_path.as_path());
}

auto FrontendAnalysis::clone() const -> FrontendAnalysis {
    return FrontendAnalysis {
        .result           = as<Clone>(result).clone(),
        .context_identity = context_identity.clone(),
        .receipt          = receipt.clone(),
        .origin           = origin,
    };
}

} // namespace lito::frontend
