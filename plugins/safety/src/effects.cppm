module safety:effects;

import std;
import safety.ffi.clang;
import :place;

namespace safety_plugin
{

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

using EscapePath = std::vector<std::string>;

struct EscapeOrigin {
    RelativePlace input;
    bool          carried {};

    auto operator<=>(const EscapeOrigin&) const = default;
};

struct EscapeFact {
    EscapePath   path;
    EscapeOrigin origin;

    auto operator<=>(const EscapeFact&) const = default;
};

using EscapeFacts = std::set<EscapeFact>;

struct EscapeCall;

struct EscapeValueRecipe {
    EscapeFacts             direct;
    std::vector<EscapeCall> calls;
    bool                    unknown {};

    auto operator==(const EscapeValueRecipe&) const -> bool = default;
};

struct EscapeCall {
    std::string                                           symbol;
    std::map<int, std::set<RelativePlace>>                storage;
    std::map<int, EscapeValueRecipe>                      carried;
    std::map<int, std::set<std::optional<RelativePlace>>> outputs;
    EscapePath                                            prefix, select;
    std::optional<int>                                    output;

    auto operator==(const EscapeCall&) const -> bool = default;
};

struct EscapeWriteRecipe {
    std::optional<RelativePlace> output;
    EscapeValueRecipe            value;

    auto operator==(const EscapeWriteRecipe&) const -> bool = default;
};

struct EscapeRecipe {
    EscapeValueRecipe              returned;
    std::vector<EscapeWriteRecipe> writes;
    std::vector<EscapeCall>        calls;
};

struct EscapeWrite {
    // An absent output designates a write to static storage.
    std::optional<RelativePlace> output;
    EscapeFact                   fact;

    auto operator<=>(const EscapeWrite&) const = default;
};

struct EscapeEffects {
    EscapeFacts           returned;
    std::set<EscapeWrite> writes;
    bool                  unknown {};

    auto operator==(const EscapeEffects&) const -> bool = default;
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
    std::optional<EscapeRecipe>   escapes;
};

using EffectRecipes = std::map<std::string, EffectRecipe>;

struct EffectIndex {
    std::map<std::string, Invalidations> invalidations;
    std::set<std::string>                coroutines;
    std::map<std::string, PlaceEffects>  returned_borrows;
    std::map<std::string, PlaceEffects>  captures;
    std::map<std::string, ObjectEffects> objects;
    std::map<std::string, AliasEffects>  aliases;
    std::map<std::string, EscapeEffects> escapes;
};

auto effect_symbol(const clang::FunctionDecl&) -> std::string;
auto summary_call(const clang::FunctionDecl&, const Call&) -> EffectCall;
auto infer_effects(const EffectRecipes&) -> EffectIndex;
auto write_effect_recipes(std::string_view path, const EffectRecipes&) -> bool;
auto merge_effect_recipes(std::string_view list, std::string_view output) -> bool;
auto read_effect_index(std::string_view path) -> std::optional<EffectIndex>;
auto extract_effect_recipe(const clang::FunctionDecl&) -> EffectRecipe;

} // namespace safety_plugin
