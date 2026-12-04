#pragma once

namespace safety_plugin
{

// -1 denotes the implicit receiver. Remaining roots are parameter indices.
struct RelativePlace {
    int                      root {};
    std::vector<std::string> path;

    auto operator<=>(const RelativePlace&) const = default;
};

using Invalidations = std::set<RelativePlace>;

struct PlaceEffects {
    Invalidations places;
    Invalidations writable;
    bool          unknown {};
    Invalidations views;

    auto operator==(const PlaceEffects&) const -> bool = default;
};

struct EffectCall;

struct ReturnedPlaces {
    PlaceEffects            direct;
    std::vector<EffectCall> forwarded;
    bool                    borrow_sources {};

    auto operator==(const ReturnedPlaces&) const -> bool = default;
};

struct EffectCall {
    std::string                   symbol;
    std::map<int, RelativePlace>  arguments;
    std::optional<PlaceEffects>   fallback;
    std::map<int, ReturnedPlaces> argument_sources;
    std::map<int, bool>           fallback_arguments;

    auto operator==(const EffectCall&) const -> bool = default;
};

enum class ObjectChange
{
    End,
    BeginUninitialized,
    BeginLive,
    RequireLive
};

struct ObjectTransition {
    RelativePlace target;
    std::string   type;
    ObjectChange  change;
    bool          slot_payload {};
    bool          requires_live {};

    auto operator<=>(const ObjectTransition&) const = default;
};

struct ObjectStep {
    std::variant<ObjectTransition, EffectCall> effect;
    bool                                       unwinding {};

    auto operator==(const ObjectStep&) const -> bool = default;
};

struct ObjectFlow {
    std::vector<std::vector<ObjectStep>> normal, exceptional;
    bool                                 unknown {};
};

struct ObjectEffects {
    std::vector<std::vector<ObjectTransition>> normal, exceptional;
    bool                                       unknown {};

    auto operator==(const ObjectEffects&) const -> bool = default;
};

struct AliasConstraint {
    RelativePlace borrowed;
    RelativePlace modified;
    std::string   file;
    unsigned      line {};
    unsigned      column {};

    auto operator<=>(const AliasConstraint&) const = default;
};

struct AliasEffects {
    std::set<AliasConstraint> constraints;
    bool                      unknown {};

    auto operator==(const AliasEffects&) const -> bool = default;
};

struct AliasAccess {
    ReturnedPlaces                          borrowed;
    std::variant<RelativePlace, EffectCall> modified;
    std::string                             file;
    unsigned                                line {};
    unsigned                                column {};
};

struct EffectRecipe {
    bool                          complete { true };
    bool                          coroutine_entry {};
    Invalidations                 direct;
    std::vector<EffectCall>       calls;
    std::optional<ReturnedPlaces> returned_borrows;
    std::optional<ReturnedPlaces> captures;
    std::optional<ObjectFlow>     objects;
    std::optional<AliasEffects>   aliases;
    std::vector<EffectCall>       alias_calls;
    std::vector<AliasAccess>      alias_accesses;
};

using EffectRecipes = std::map<std::string, EffectRecipe>;

struct EffectIndex {
    std::map<std::string, Invalidations> invalidations;
    std::set<std::string>                coroutines;
    std::map<std::string, PlaceEffects>  returned_borrows;
    std::map<std::string, PlaceEffects>  captures;
    std::map<std::string, ObjectEffects> objects;
    std::map<std::string, AliasEffects>  aliases;
};

struct Call;
auto effect_symbol(const clang::FunctionDecl&) -> std::string;
auto summary_call(const clang::FunctionDecl&, const Call&) -> EffectCall;
auto infer_effects(const EffectRecipes&) -> EffectIndex;
auto write_effect_recipes(std::string_view path, const EffectRecipes&) -> bool;
auto merge_effect_recipes(std::string_view list, std::string_view output) -> bool;
auto read_effect_index(std::string_view path) -> std::optional<EffectIndex>;
auto extract_effect_recipe(const clang::FunctionDecl&) -> EffectRecipe;

} // namespace safety_plugin
