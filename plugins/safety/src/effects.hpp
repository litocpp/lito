#pragma once

namespace safety_plugin
{

// -1 denotes the implicit receiver. Remaining roots are parameter indices.
struct RelativePlace {
    int root {};
    std::vector<std::string> path;

    auto operator<=>(const RelativePlace&) const = default;
};

using Invalidations = std::set<RelativePlace>;

struct EffectCall {
    std::string symbol;
    std::map<int, RelativePlace> arguments;
};

struct EffectRecipe {
    bool complete { true };
    bool coroutine_entry {};
    Invalidations direct;
    std::vector<EffectCall> calls;
};

using EffectRecipes = std::map<std::string, EffectRecipe>;

struct EffectIndex {
    std::map<std::string, Invalidations> invalidations;
    std::set<std::string> coroutines;
};

auto effect_symbol(const clang::FunctionDecl&) -> std::string;
auto infer_effects(const EffectRecipes&) -> EffectIndex;
auto write_effect_recipes(std::string_view path, const EffectRecipes&) -> bool;
auto merge_effect_recipes(std::string_view list, std::string_view output) -> bool;
auto read_effect_index(std::string_view path) -> std::optional<EffectIndex>;
auto extract_effect_recipe(const clang::FunctionDecl&) -> EffectRecipe;

} // namespace safety_plugin
