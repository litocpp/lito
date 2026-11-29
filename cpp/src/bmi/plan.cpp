module;
#include <rstd/macro.hpp>

module lito.cpp;

import :bmi.plan;
import :bmi.artifact;
import :build.scan;
import :build.unit;
import :compiler.identity;
import :modules.error;
import :package.spec;
import rstd;
import lito.core;

using namespace rstd::prelude;
using namespace rstd::literals;

namespace lito::cpp
{
namespace
{

auto module_dependencies(slice<PreparedUnit> units, slice<UnitId> inputs)
    -> ModuleResult<Vec<ModuleArtifactDependency>> {
    auto dependencies = Vec<ModuleArtifactDependency>::with_capacity(inputs.len());
    for (auto input : inputs) {
        if (input >= units.len())
            return Err(ModuleError::Graph("invalid BMI dependency index"_Str));
        const auto* artifact = unit_bmi(units[input].unit);
        if (artifact == nullptr) {
            return Err(ModuleError::Graph(
                rstd::format("module dependency '{}' has no resolved BMI artifact",
                             units[input].unit.source.as_path())));
        }
        dependencies.push(ModuleArtifactDependency {
            .logical_name = artifact->logical_name.clone(),
            .artifact_key = BmiArtifactKey { .value = artifact->key.value.clone() },
            .path         = artifact->path.clone(),
        });
    }
    return Ok(rstd::move(dependencies));
}

} // namespace

BmiPlanner::BmiPlanner(const BmiFormatIdentity& format)
    : format_(format),
      format_identity_(bmi_format_identity(format)),
      format_key_(bmi_format_key(format)) {
}

auto BmiPlanner::plan(const PackageSpec&  package,
                      slice<PreparedUnit> units,
                      const ScanResult&   scan,
                      slice<UnitId>       direct_inputs,
                      slice<UnitId>       resolved_inputs,
                      Option<ref<str>>    compiler_plugin_identity) const
    -> ModuleResult<ModuleCompilePlan> {
    if (scan.unit >= units.len()) return Err(ModuleError::Graph("invalid BMI provider index"_Str));
    auto direct = rstd_try(module_dependencies(units, direct_inputs));
    auto files  = rstd_try(module_dependencies(units, resolved_inputs));
    auto plan   = ModuleCompilePlan {
        .direct_imports = rstd::move(direct),
        .module_files   = rstd::move(files),
    };
    if (! scan.language.is_Cpp() || scan.language.as_Cpp().facts.provided.is_none())
        return Ok(rstd::move(plan));

    const auto& unit = units[scan.unit];
    if (! unit.unit.language.is_Cpp() || ! unit.unit.context->language.is_Cpp())
        return Err(ModuleError::Graph("C source unexpectedly provided a BMI"_Str));
    const auto& context  = unit.unit.context->language.as_Cpp();
    const auto& name     = scan.language.as_Cpp().facts.provided->logical_name;
    auto        source   = unit.unit.source.as_path().to_str();
    auto        relative = unit.unit.relative_source.as_path().to_str();
    if (source.is_none() || relative.is_none())
        return Err(ModuleError::Graph("BMI provider path is not valid UTF-8"_Str));
    auto target = project_target(unit.unit);
    auto provider =
        target.is_some()
            ? rstd::format(
                  "{}:{}:{}",
                  lito::package::package_target_id_text(package.targets[*target].id).as_str(),
                  *relative,
                  unit.unit.context->id.as_str())
            : rstd::format("standard-library:{}:{}:{}",
                           unit.unit.owner.as_StandardLibrary().module.manifest_identity.as_str(),
                           name.as_str(),
                           unit.unit.standard_library_context_identity.as_str());
    auto recipe = BmiRecipe {
        .request                 = context.bmi,
        .logical_name            = name.clone(),
        .provider_identity       = rstd::move(provider),
        .source_identity         = String::make(*source),
        .source_content_identity = unit.source_content_identity.clone(),
        .cpp_context_identity    = cpp_compile_identity(context.options),
        .public_requirements_identity =
            cpp_public_requirements_identity(context.public_requirements),
        .format_identity     = format_identity_.clone(),
        .direct_dependencies = Vec<BmiRecipeDependency>::with_capacity(plan.direct_imports.len()),
        .compiler_plugin_identity = compiler_plugin_identity.is_some()
                                        ? Some(String::make(*compiler_plugin_identity))
                                        : Option<String> {},
    };
    for (const auto& input : plan.direct_imports)
        recipe.direct_dependencies.push(BmiRecipeDependency {
            .logical_name = input.logical_name.clone(),
            .artifact_key = input.artifact_key.value.clone(),
        });
    auto key    = make_bmi_artifact_key(recipe);
    plan.output = Some(BmiArtifact {
        .logical_name        = rstd::move(recipe.logical_name),
        .provider_identity   = rstd::move(recipe.provider_identity),
        .key                 = rstd::move(key),
        .format              = format_.clone(),
        .request             = context.bmi,
        .direct_dependencies = rstd::move(recipe.direct_dependencies),
        .paired_object = target.is_some() ? Some(unit.unit.object.clone()) : Option<PathBuf> {},
    });
    plan.disposition =
        target.is_some() ? CppCompileDisposition::ObjectAndBmi : CppCompileDisposition::BmiOnly;
    return Ok(rstd::move(plan));
}

} // namespace lito::cpp
