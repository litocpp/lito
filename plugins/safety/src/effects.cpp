module safety;

import std;
import safety.ffi.clang;
import :effects;
import :place;

namespace safety_plugin
{
namespace
{

constexpr auto recipe_version   = "lito-safety-recipes-v4";
constexpr auto index_version    = "lito-safety-effects-v4";
constexpr auto max_escape_path  = std::size_t { 16 };
constexpr auto max_escape_facts = std::size_t { 256 };
constexpr auto max_escape_depth = 16u;

auto prefix(const RelativePlace& first, const RelativePlace& second) -> bool {
    return first.root == second.root && first.path.size() <= second.path.size() &&
           std::equal(first.path.begin(), first.path.end(), second.path.begin());
}

auto insert(Invalidations& effects, RelativePlace place) -> void {
    if (std::ranges::any_of(effects, [&](const auto& existing) {
            return prefix(existing, place);
        }))
        return;
    std::erase_if(effects, [&](const auto& existing) {
        return prefix(place, existing);
    });
    effects.insert(std::move(place));
}

auto substitution(const RelativePlace& argument, const RelativePlace& effect) -> RelativePlace {
    // Widen recursive access paths to the whole relative root.
    if (argument.path.size() + effect.path.size() > 16) return { argument.root, {} };
    auto result = argument;
    result.path.insert(result.path.end(), effect.path.begin(), effect.path.end());
    return result;
}

auto encode_place(const RelativePlace& place) -> llvm::json::Array {
    auto result = llvm::json::Array { place.root };
    for (const auto& part : place.path) result.push_back(part);
    return result;
}

auto decode_place(const llvm::json::Value& value) -> std::optional<RelativePlace> {
    const auto* array = value.getAsArray();
    if (array == nullptr || array->empty()) return std::nullopt;
    auto root = array->front().getAsInteger();
    if (! root || *root < -1 || *root > std::numeric_limits<int>::max()) return std::nullopt;
    auto result = RelativePlace { static_cast<int>(*root), {} };
    for (std::size_t i = 1; i < array->size(); ++i) {
        auto part = (*array)[i].getAsString();
        if (! part) return std::nullopt;
        result.path.push_back(part->str());
    }
    return result;
}

auto encode_places(const Invalidations& effects) -> llvm::json::Array {
    auto result = llvm::json::Array {};
    for (const auto& place : effects) result.push_back(encode_place(place));
    return result;
}

auto decode_places(const llvm::json::Array* array) -> std::optional<Invalidations> {
    if (array == nullptr) return std::nullopt;
    auto effects = Invalidations {};
    for (const auto& item : *array) {
        auto place = decode_place(item);
        if (! place) return std::nullopt;
        insert(effects, std::move(*place));
    }
    return effects;
}

auto encode_sources(const PlaceEffects& sources) -> llvm::json::Object {
    return llvm::json::Object { { "places", encode_places(sources.places) },
                                { "writable", encode_places(sources.writable) },
                                { "views", encode_places(sources.views) },
                                { "unknown", sources.unknown } };
}

auto decode_sources(const llvm::json::Value& value) -> std::optional<PlaceEffects> {
    const auto* object = value.getAsObject();
    if (object == nullptr) return std::nullopt;
    auto places   = decode_places(object->getArray("places"));
    auto writable = decode_places(object->getArray("writable"));
    auto views    = decode_places(object->getArray("views"));
    auto unknown  = object->getBoolean("unknown");
    if (! places || ! writable || ! views || ! unknown) return std::nullopt;
    return PlaceEffects { std::move(*places), std::move(*writable), *unknown, std::move(*views) };
}

auto encode_returned(const ReturnedPlaces&) -> llvm::json::Object;
auto decode_returned(const llvm::json::Value&) -> std::optional<ReturnedPlaces>;

auto encode_call(const EffectCall& call) -> llvm::json::Object {
    auto arguments = llvm::json::Array {};
    for (const auto& [slot, argument] : call.arguments)
        arguments.push_back(llvm::json::Array { slot, encode_place(argument) });
    auto result =
        llvm::json::Object { { "symbol", call.symbol }, { "arguments", std::move(arguments) } };
    if (call.fallback) result["fallback"] = encode_sources(*call.fallback);
    if (! call.argument_sources.empty()) {
        auto sources = llvm::json::Array {};
        for (const auto& [slot, source] : call.argument_sources)
            sources.push_back(llvm::json::Array { slot, encode_returned(source) });
        result["argument_sources"] = std::move(sources);
    }
    if (! call.fallback_arguments.empty()) {
        auto slots = llvm::json::Array {};
        for (const auto& [slot, writable] : call.fallback_arguments)
            slots.push_back(llvm::json::Array { slot, writable });
        result["fallback_arguments"] = std::move(slots);
    }
    return result;
}

auto decode_call(const llvm::json::Value& value) -> std::optional<EffectCall> {
    const auto* call = value.getAsObject();
    if (call == nullptr) return std::nullopt;
    auto        name = call->getString("symbol");
    const auto* args = call->getArray("arguments");
    if (! name || args == nullptr) return std::nullopt;
    auto result = EffectCall { name->str() };
    for (const auto& value : *args) {
        const auto* arg = value.getAsArray();
        if (arg == nullptr || arg->size() != 2) return std::nullopt;
        auto slot  = arg->front().getAsInteger();
        auto place = decode_place((*arg)[1]);
        if (! slot || ! place || *slot < -1 || *slot > std::numeric_limits<int>::max())
            return std::nullopt;
        if (! result.arguments.emplace(static_cast<int>(*slot), std::move(*place)).second)
            return std::nullopt;
    }
    if (const auto* fallback = call->get("fallback")) {
        result.fallback = decode_sources(*fallback);
        if (! result.fallback) return std::nullopt;
    }
    if (const auto* sources = call->get("argument_sources")) {
        const auto* array = sources->getAsArray();
        if (array == nullptr) return std::nullopt;
        for (const auto& item : *array) {
            const auto* entry = item.getAsArray();
            if (entry == nullptr || entry->size() != 2) return std::nullopt;
            auto slot   = entry->front().getAsInteger();
            auto source = decode_returned((*entry)[1]);
            if (! slot || *slot < -1 || *slot > std::numeric_limits<int>::max() || ! source ||
                ! result.argument_sources.emplace(static_cast<int>(*slot), std::move(*source))
                      .second)
                return std::nullopt;
        }
    }
    if (const auto* fallback = call->get("fallback_arguments")) {
        const auto* array = fallback->getAsArray();
        if (array == nullptr) return std::nullopt;
        for (const auto& item : *array) {
            const auto* entry = item.getAsArray();
            if (entry == nullptr || entry->size() != 2) return std::nullopt;
            auto slot     = entry->front().getAsInteger();
            auto writable = (*entry)[1].getAsBoolean();
            if (! slot || *slot < -1 || *slot > std::numeric_limits<int>::max() || ! writable ||
                ! result.argument_sources.contains(static_cast<int>(*slot)) ||
                ! result.fallback_arguments.emplace(static_cast<int>(*slot), *writable).second)
                return std::nullopt;
        }
    }
    return result;
}

template<typename Range, typename Encode>
auto encode_array(const Range& entries, Encode encode) -> llvm::json::Array {
    auto result = llvm::json::Array {};
    for (const auto& entry : entries) result.push_back(encode(entry));
    return result;
}

template<typename Decode>
auto decode_array(const llvm::json::Array* array, Decode decode) {
    using Entry = typename std::invoke_result_t<Decode, const llvm::json::Value&>::value_type;
    auto result = std::optional<std::vector<Entry>> {};
    if (array == nullptr) return result;
    result.emplace();
    for (const auto& item : *array) {
        auto entry = decode(item);
        if (! entry) {
            result.reset();
            break;
        }
        result->push_back(std::move(*entry));
    }
    return result;
}

auto encode_returned(const ReturnedPlaces& returned) -> llvm::json::Object {
    return llvm::json::Object { { "direct", encode_sources(returned.direct) },
                                { "forwarded", encode_array(returned.forwarded, encode_call) },
                                { "borrow_sources", returned.borrow_sources } };
}

auto decode_returned(const llvm::json::Value& value) -> std::optional<ReturnedPlaces> {
    const auto* object = value.getAsObject();
    const auto* direct = object == nullptr ? nullptr : object->get("direct");
    if (direct == nullptr) return std::nullopt;
    auto sources = decode_sources(*direct);
    auto calls   = decode_array(object->getArray("forwarded"), decode_call);
    auto borrows = object->getBoolean("borrow_sources");
    if (! sources || ! calls || ! borrows) return std::nullopt;
    return ReturnedPlaces { std::move(*sources), std::move(*calls), *borrows };
}

auto encode_escape_path(const EscapePath& path) -> llvm::json::Array {
    return encode_array(path, [](const auto& entry) {
        return entry;
    });
}

auto decode_escape_path(const llvm::json::Array* path) -> std::optional<EscapePath> {
    return decode_array(path, [](const auto& entry) -> std::optional<std::string> {
        const auto part = entry.getAsString();
        if (! part) return std::nullopt;
        return part->str();
    });
}

auto encode_escape_fact(const EscapeFact& fact) -> llvm::json::Object {
    return llvm::json::Object { { "path", encode_escape_path(fact.path) },
                                { "input", encode_place(fact.origin.input) },
                                { "carried", fact.origin.carried } };
}

auto decode_escape_fact(const llvm::json::Value& value) -> std::optional<EscapeFact> {
    const auto* object = value.getAsObject();
    const auto* input  = object == nullptr ? nullptr : object->get("input");
    if (input == nullptr) return std::nullopt;
    auto path    = decode_escape_path(object->getArray("path"));
    auto place   = decode_place(*input);
    auto carried = object->getBoolean("carried");
    if (! path || ! place || ! carried) return std::nullopt;
    return EscapeFact { std::move(*path), { std::move(*place), *carried } };
}

auto encode_escape_output(const std::optional<RelativePlace>& output) -> llvm::json::Value {
    if (! output) return nullptr;
    return encode_place(*output);
}

auto decode_escape_output(const llvm::json::Value& value)
    -> std::optional<std::optional<RelativePlace>> {
    if (value.getAsNull()) return std::optional<std::optional<RelativePlace>>(std::in_place);
    auto place = decode_place(value);
    if (! place) return std::nullopt;
    return std::optional<std::optional<RelativePlace>>(std::in_place, std::move(*place));
}

auto encode_escape_map(const auto& map, auto encode) -> llvm::json::Array {
    return encode_array(map, [&](const auto& entry) {
        return llvm::json::Array { entry.first, encode(entry.second) };
    });
}

auto decode_escape_map(const llvm::json::Array* array, auto& map, auto decode) -> bool {
    if (array == nullptr) return false;
    for (const auto& value : *array) {
        const auto* entry = value.getAsArray();
        if (entry == nullptr || entry->size() != 2) return false;
        auto slot = entry->front().getAsInteger();
        auto item = decode((*entry)[1]);
        if (! slot || *slot < -1 || *slot > std::numeric_limits<int>::max() || ! item ||
            ! map.emplace(static_cast<int>(*slot), std::move(*item)).second)
            return false;
    }
    return true;
}

auto encode_escape_value(const EscapeValueRecipe&, unsigned depth) -> llvm::json::Object;
auto decode_escape_value(const llvm::json::Value&, unsigned depth)
    -> std::optional<EscapeValueRecipe>;

auto encode_escape_call(const EscapeCall& call, unsigned depth) -> llvm::json::Object {
    auto carried = encode_escape_map(call.carried, [&](const auto& value) {
        return encode_escape_value(value, depth + 1);
    });
    auto outputs = encode_escape_map(call.outputs, [](const auto& places) {
        return encode_array(places, encode_escape_output);
    });
    auto result =
        llvm::json::Object { { "symbol", call.symbol },
                             { "storage", encode_escape_map(call.storage, encode_places) },
                             { "carried", std::move(carried) },
                             { "outputs", std::move(outputs) },
                             { "prefix", encode_escape_path(call.prefix) },
                             { "select", encode_escape_path(call.select) } };
    if (call.output) result["output"] = *call.output;
    return result;
}

auto decode_escape_call(const llvm::json::Value& value, unsigned depth)
    -> std::optional<EscapeCall> {
    const auto* object = value.getAsObject();
    if (object == nullptr || depth > max_escape_depth) return std::nullopt;
    auto name   = object->getString("symbol");
    auto prefix = decode_escape_path(object->getArray("prefix"));
    auto select = decode_escape_path(object->getArray("select"));
    if (! name || ! prefix || ! select) return std::nullopt;
    auto result = EscapeCall { .symbol = name->str(),
                               .prefix = std::move(*prefix),
                               .select = std::move(*select) };
    if (const auto* value = object->get("output")) {
        const auto output = value->getAsInteger();
        if (! output || *output < -1 || *output > std::numeric_limits<int>::max())
            return std::nullopt;
        result.output = static_cast<int>(*output);
    }
    const auto storage = [](const auto& value) -> std::optional<std::set<RelativePlace>> {
        // These are target candidates, so prefix collapsing would lose distinct arguments.
        auto places = decode_array(value.getAsArray(), decode_place);
        if (! places) return std::nullopt;
        return std::set<RelativePlace>(std::make_move_iterator(places->begin()),
                                       std::make_move_iterator(places->end()));
    };
    const auto carried = [&](const auto& value) {
        return decode_escape_value(value, depth + 1);
    };
    const auto outputs =
        [](const auto& value) -> std::optional<std::set<std::optional<RelativePlace>>> {
        auto places = decode_array(value.getAsArray(), decode_escape_output);
        if (! places) return std::nullopt;
        return std::set<std::optional<RelativePlace>>(std::make_move_iterator(places->begin()),
                                                      std::make_move_iterator(places->end()));
    };
    if (! decode_escape_map(object->getArray("storage"), result.storage, storage) ||
        ! decode_escape_map(object->getArray("carried"), result.carried, carried) ||
        ! decode_escape_map(object->getArray("outputs"), result.outputs, outputs))
        return std::nullopt;
    return result;
}

auto encode_escape_value(const EscapeValueRecipe& value, unsigned depth) -> llvm::json::Object {
    auto calls = llvm::json::Array {};
    if (depth < max_escape_depth)
        for (const auto& call : value.calls) calls.push_back(encode_escape_call(call, depth));
    return llvm::json::Object {
        { "direct", encode_array(value.direct, encode_escape_fact) },
        { "calls", std::move(calls) },
        { "unknown", value.unknown || (depth >= max_escape_depth && ! value.calls.empty()) }
    };
}

auto decode_escape_value(const llvm::json::Value& value, unsigned depth)
    -> std::optional<EscapeValueRecipe> {
    const auto* object = value.getAsObject();
    if (object == nullptr || depth > max_escape_depth) return std::nullopt;
    auto facts   = decode_array(object->getArray("direct"), decode_escape_fact);
    auto calls   = decode_array(object->getArray("calls"), [&](const auto& call) {
        return decode_escape_call(call, depth);
    });
    auto unknown = object->getBoolean("unknown");
    if (! facts || ! calls || ! unknown) return std::nullopt;
    auto result = EscapeValueRecipe { .calls = std::move(*calls), .unknown = *unknown };
    result.direct.insert(std::make_move_iterator(facts->begin()),
                         std::make_move_iterator(facts->end()));
    return result;
}

auto encode_escape_entries(const auto& entries, auto encode) -> llvm::json::Array {
    return encode_array(entries, [&](const auto& entry) {
        return llvm::json::Array { encode_escape_output(entry.output), encode(entry) };
    });
}

template<typename Entry, typename Decode>
auto decode_escape_entries(const llvm::json::Array* entries, Decode decode) {
    return decode_array(entries, [&](const auto& value) -> std::optional<Entry> {
        const auto* entry = value.getAsArray();
        if (entry == nullptr || entry->size() != 2) return std::nullopt;
        auto output = decode_escape_output(entry->front());
        auto effect = decode((*entry)[1]);
        if (! output || ! effect) return std::nullopt;
        return Entry { std::move(*output), std::move(*effect) };
    });
}

auto encode_escape_recipe(const EscapeRecipe& recipe) -> llvm::json::Object {
    return llvm::json::Object {
        { "returned", encode_escape_value(recipe.returned, 0) },
        { "writes",
          encode_escape_entries(recipe.writes,
                                [](const auto& entry) {
                                    return encode_escape_value(entry.value, 0);
                                }) },
        { "calls",
          encode_array(recipe.calls,
                       [](const auto& call) {
                           return encode_escape_call(call, 0);
                       }) },
    };
}

auto decode_escape_recipe(const llvm::json::Value& value) -> std::optional<EscapeRecipe> {
    const auto* object   = value.getAsObject();
    const auto* returned = object == nullptr ? nullptr : object->get("returned");
    if (returned == nullptr) return std::nullopt;
    auto sources = decode_escape_value(*returned, 0);
    auto writes =
        decode_escape_entries<EscapeWriteRecipe>(object->getArray("writes"), [](const auto& value) {
            return decode_escape_value(value, 0);
        });
    auto calls = decode_array(object->getArray("calls"), [](const auto& call) {
        return decode_escape_call(call, 0);
    });
    if (! sources || ! writes || ! calls) return std::nullopt;
    return EscapeRecipe { std::move(*sources), std::move(*writes), std::move(*calls) };
}

auto encode_escape_effects(const EscapeEffects& effects) -> llvm::json::Object {
    return llvm::json::Object { { "returned", encode_array(effects.returned, encode_escape_fact) },
                                { "writes",
                                  encode_escape_entries(effects.writes,
                                                        [](const auto& entry) {
                                                            return encode_escape_fact(entry.fact);
                                                        }) },
                                { "unknown", effects.unknown } };
}

auto decode_escape_effects(const llvm::json::Value& value) -> std::optional<EscapeEffects> {
    const auto* object = value.getAsObject();
    if (object == nullptr) return std::nullopt;
    auto returned = decode_array(object->getArray("returned"), decode_escape_fact);
    auto writes =
        decode_escape_entries<EscapeWrite>(object->getArray("writes"), decode_escape_fact);
    auto unknown = object->getBoolean("unknown");
    if (! returned || ! writes || ! unknown || returned->size() > max_escape_facts ||
        writes->size() > max_escape_facts)
        return std::nullopt;
    auto result = EscapeEffects { .unknown = *unknown };
    result.returned.insert(std::make_move_iterator(returned->begin()),
                           std::make_move_iterator(returned->end()));
    result.writes.insert(std::make_move_iterator(writes->begin()),
                         std::make_move_iterator(writes->end()));
    return result;
}

auto encode_transition(const ObjectTransition& transition) -> llvm::json::Object {
    return llvm::json::Object { { "target", encode_place(transition.target) },
                                { "type", transition.type },
                                { "change", static_cast<int>(transition.change) },
                                { "slot_payload", transition.slot_payload },
                                { "requires_live", transition.requires_live } };
}

auto decode_transition(const llvm::json::Value& value) -> std::optional<ObjectTransition> {
    const auto* object = value.getAsObject();
    const auto* target = object == nullptr ? nullptr : object->get("target");
    if (target == nullptr) return std::nullopt;
    auto place         = decode_place(*target);
    auto type          = object->getString("type");
    auto change        = object->getInteger("change");
    auto slot          = object->getBoolean("slot_payload");
    auto requires_live = object->getBoolean("requires_live");
    if (! place || ! type || ! change || ! slot || ! requires_live || *change < 0 ||
        *change > static_cast<int>(ObjectChange::RequireLive))
        return std::nullopt;
    return ObjectTransition {
        std::move(*place), type->str(), static_cast<ObjectChange>(*change), *slot, *requires_live
    };
}

auto encode_step(const ObjectStep& step) -> llvm::json::Object {
    if (const auto* transition = std::get_if<ObjectTransition>(&step.effect))
        return llvm::json::Object { { "transition", encode_transition(*transition) } };
    return llvm::json::Object { { "call", encode_call(std::get<EffectCall>(step.effect)) },
                                { "unwinding", step.unwinding } };
}

auto decode_step(const llvm::json::Value& value) -> std::optional<ObjectStep> {
    const auto* object = value.getAsObject();
    if (object == nullptr) return std::nullopt;
    if (const auto* transition = object->get("transition")) {
        auto decoded = decode_transition(*transition);
        if (decoded) return ObjectStep { std::move(*decoded) };
        return std::nullopt;
    }
    const auto* call      = object->get("call");
    auto        unwinding = object->getBoolean("unwinding");
    if (call == nullptr || ! unwinding) return std::nullopt;
    auto decoded = decode_call(*call);
    if (! decoded) return std::nullopt;
    return ObjectStep { std::move(*decoded), *unwinding };
}

template<typename Effects, typename Encode>
auto encode_object_paths(const Effects& effects, Encode encode) -> llvm::json::Object {
    auto path = [&](const auto& steps) {
        return encode_array(steps, encode);
    };
    return llvm::json::Object { { "normal", encode_array(effects.normal, path) },
                                { "exceptional", encode_array(effects.exceptional, path) },
                                { "unknown", effects.unknown } };
}

template<typename Effects, typename Decode>
auto decode_object_paths(const llvm::json::Value& value, Decode decode) -> std::optional<Effects> {
    const auto* object = value.getAsObject();
    if (object == nullptr) return std::nullopt;
    auto path = [&](const auto& steps) {
        return decode_array(steps.getAsArray(), decode);
    };
    auto normal      = decode_array(object->getArray("normal"), path);
    auto exceptional = decode_array(object->getArray("exceptional"), path);
    auto unknown     = object->getBoolean("unknown");
    if (! normal || ! exceptional || ! unknown) return std::nullopt;
    return Effects { std::move(*normal), std::move(*exceptional), *unknown };
}

auto encode_location(const auto& access) -> llvm::json::Array {
    return llvm::json::Array { access.file, access.line, access.column };
}

auto decode_location(const llvm::json::Object& object, auto& access) -> bool {
    const auto* location = object.getArray("location");
    if (location == nullptr || location->size() != 3) return false;
    auto file   = (*location)[0].getAsString();
    auto line   = (*location)[1].getAsInteger();
    auto column = (*location)[2].getAsInteger();
    if (! file || ! line || ! column || *line < 0 || *column < 0 ||
        *line > std::numeric_limits<unsigned>::max() ||
        *column > std::numeric_limits<unsigned>::max())
        return false;
    access.file   = file->str();
    access.line   = static_cast<unsigned>(*line);
    access.column = static_cast<unsigned>(*column);
    return true;
}

auto encode_aliases(const AliasEffects& aliases) -> llvm::json::Object {
    const auto encode = [](const AliasConstraint& constraint) -> llvm::json::Object {
        return llvm::json::Object { { "borrowed", encode_place(constraint.borrowed) },
                                    { "modified", encode_place(constraint.modified) },
                                    { "location", encode_location(constraint) } };
    };
    return llvm::json::Object { { "constraints", encode_array(aliases.constraints, encode) },
                                { "unknown", aliases.unknown } };
}

auto decode_aliases(const llvm::json::Value& value) -> std::optional<AliasEffects> {
    const auto* object = value.getAsObject();
    if (object == nullptr) return std::nullopt;
    auto unknown = object->getBoolean("unknown");
    if (! unknown) return std::nullopt;
    auto result = AliasEffects { .unknown = *unknown };
    auto decode = [](const llvm::json::Value& value) -> std::optional<AliasConstraint> {
        const auto* entry = value.getAsObject();
        if (entry == nullptr) return std::nullopt;
        const auto* borrowed = entry->get("borrowed");
        const auto* modified = entry->get("modified");
        if (borrowed == nullptr || modified == nullptr) return std::nullopt;
        auto first  = decode_place(*borrowed);
        auto second = decode_place(*modified);
        if (! first || ! second) return std::nullopt;
        auto constraint = AliasConstraint { std::move(*first), std::move(*second) };
        if (! decode_location(*entry, constraint)) return std::nullopt;
        return constraint;
    };
    auto constraints = decode_array(object->getArray("constraints"), decode);
    if (! constraints) return std::nullopt;
    result.constraints.insert(std::make_move_iterator(constraints->begin()),
                              std::make_move_iterator(constraints->end()));
    return result;
}

auto encode_access(const AliasAccess& access) -> llvm::json::Object {
    auto result = llvm::json::Object { { "borrowed", encode_returned(access.borrowed) },
                                       { "location", encode_location(access) } };
    if (const auto* place = std::get_if<RelativePlace>(&access.modified))
        result["modified"] = encode_place(*place);
    else
        result["call"] = encode_call(std::get<EffectCall>(access.modified));
    return result;
}

auto decode_access(const llvm::json::Value& value) -> std::optional<AliasAccess> {
    const auto* object = value.getAsObject();
    if (object == nullptr) return std::nullopt;
    const auto* source = object->get("borrowed");
    const auto* place  = object->get("modified");
    const auto* call   = object->get("call");
    if (source == nullptr || (place == nullptr) == (call == nullptr)) return std::nullopt;
    auto borrowed = decode_returned(*source);
    if (! borrowed) return std::nullopt;
    auto result = AliasAccess { std::move(*borrowed), RelativePlace {} };
    if (place != nullptr) {
        auto modified = decode_place(*place);
        if (! modified) return std::nullopt;
        result.modified = std::move(*modified);
    } else {
        auto modified = decode_call(*call);
        if (! modified) return std::nullopt;
        result.modified = std::move(*modified);
    }
    if (! decode_location(*object, result)) return std::nullopt;
    return result;
}

template<typename Item, typename Decode, typename Merge>
auto merge_member(const llvm::json::Object& object,
                  llvm::StringRef           name,
                  std::optional<Item>&      target,
                  Decode                    decode,
                  Merge                     merge) -> bool {
    const auto* value = object.get(name);
    if (value == nullptr) return true;
    auto entry = decode(*value);
    if (! entry) return false;
    if (target)
        merge(*target, *entry);
    else
        target = std::move(entry);
    return true;
}

auto merge_sources(PlaceEffects& first, const PlaceEffects& second) -> void {
    for (const auto& place : second.places) insert(first.places, place);
    for (const auto& place : second.writable) insert(first.writable, place);
    for (const auto& place : second.views) insert(first.views, place);
    first.unknown |= second.unknown;
}

auto merge_returned(ReturnedPlaces& first, const ReturnedPlaces& second) -> void {
    merge_sources(first.direct, second.direct);
    first.forwarded.append_range(second.forwarded);
}

auto merge_escape_recipes(EscapeRecipe& first, const EscapeRecipe& second) -> void {
    first.returned.direct.insert(second.returned.direct.begin(), second.returned.direct.end());
    first.returned.calls.append_range(second.returned.calls);
    first.returned.unknown |= second.returned.unknown;
    first.writes.append_range(second.writes);
    first.calls.append_range(second.calls);
}

auto merge_flow(ObjectFlow& first, const ObjectFlow& second) -> void {
    first.normal.append_range(second.normal);
    first.exceptional.append_range(second.exceptional);
    first.unknown |= second.unknown;
}

auto merge_aliases(AliasEffects& first, const AliasEffects& second) -> void {
    first.constraints.insert(second.constraints.begin(), second.constraints.end());
    first.unknown |= second.unknown;
}

auto read_json(std::string_view path) -> std::optional<llvm::json::Value> {
    auto file = llvm::MemoryBuffer::getFile(path);
    if (! file) return std::nullopt;
    auto parsed = llvm::json::parse((*file)->getBuffer());
    if (! parsed) {
        llvm::consumeError(parsed.takeError());
        return std::nullopt;
    }
    return std::move(*parsed);
}

auto write_json(std::string_view path, llvm::json::Value value) -> bool {
    auto                 error = std::error_code {};
    llvm::raw_fd_ostream output(path, error);
    if (error) return false;
    output << value << '\n';
    output.close();
    return ! output.has_error();
}

auto records(const llvm::json::Value& value, llvm::StringRef version) -> const llvm::json::Array* {
    const auto* document = value.getAsObject();
    if (document == nullptr || document->getString("version") != version) return nullptr;
    return document->getArray("functions");
}

auto read_recipes(std::string_view path, EffectRecipes& recipes) -> bool {
    auto        document = read_json(path);
    const auto* array    = document ? records(*document, recipe_version) : nullptr;
    if (array == nullptr) return false;
    for (const auto& value : *array) {
        const auto* object = value.getAsObject();
        if (object == nullptr) return false;
        auto symbol         = object->getString("symbol");
        auto complete       = object->getBoolean("complete");
        auto coroutine      = object->getBoolean("coroutine");
        auto direct         = decode_places(object->getArray("direct"));
        auto calls          = decode_array(object->getArray("calls"), decode_call);
        auto alias_calls    = decode_array(object->getArray("alias_calls"), decode_call);
        auto alias_accesses = decode_array(object->getArray("alias_accesses"), decode_access);
        if (! symbol || ! complete || ! coroutine || ! direct || ! calls || ! alias_calls ||
            ! alias_accesses)
            return false;
        auto& recipe = recipes[symbol->str()];
        recipe.complete &= *complete;
        recipe.coroutine_entry |= *coroutine;
        for (const auto& effect : *direct) insert(recipe.direct, effect);
        recipe.calls.append_range(*calls);
        recipe.alias_calls.append_range(*alias_calls);
        recipe.alias_accesses.append_range(*alias_accesses);
        if (! merge_member(
                *object, "borrows", recipe.returned_borrows, decode_returned, merge_returned) ||
            ! merge_member(*object, "captures", recipe.captures, decode_returned, merge_returned) ||
            ! merge_member(
                *object, "escapes", recipe.escapes, decode_escape_recipe, merge_escape_recipes) ||
            ! merge_member(
                *object,
                "objects",
                recipe.objects,
                [](const auto& value) {
                    return decode_object_paths<ObjectFlow>(value, decode_step);
                },
                merge_flow) ||
            ! merge_member(*object, "aliases", recipe.aliases, decode_aliases, merge_aliases))
            return false;
    }
    return true;
}

auto remap(const EffectCall& call, const RelativePlace& place) -> std::optional<RelativePlace> {
    const auto found = call.arguments.find(place.root);
    if (found == call.arguments.end()) return std::nullopt;
    return substitution(found->second, place);
}

using SourceIndex  = std::map<std::string, PlaceEffects>;
using SourceRecipe = std::optional<ReturnedPlaces> EffectRecipe::*;

auto compose_sources(PlaceEffects&         result,
                     const ReturnedPlaces& recipe,
                     const SourceIndex&    index,
                     const SourceIndex&    borrows) -> void {
    merge_sources(result, recipe.direct);
    for (const auto& call : recipe.forwarded) {
        const auto& domain           = recipe.borrow_sources ? borrows : index;
        const auto  compose_argument = [&](const ReturnedPlaces& source,
                                           bool                  writable,
                                           bool                  view,
                                           const RelativePlace*  projection = nullptr) {
            auto sources = PlaceEffects {};
            compose_sources(sources, source, domain, borrows);
            if (writable) sources.writable = sources.places;
            if (view) sources.views = sources.places;
            if (projection != nullptr && ! projection->path.empty()) {
                const auto project = [&](const Invalidations& from, Invalidations& to) {
                    for (const auto& place : from) insert(to, substitution(place, *projection));
                };
                project(sources.places, result.places);
                project(sources.writable, result.writable);
                project(sources.views, result.views);
                result.unknown |= sources.unknown;
            } else {
                merge_sources(result, sources);
            }
        };
        const auto fallback = [&] {
            if (call.fallback) merge_sources(result, *call.fallback);
            for (const auto& [slot, writable] : call.fallback_arguments)
                compose_argument(call.argument_sources.at(slot), writable, false);
        };
        const auto callee = domain.find(call.symbol);
        if (callee == domain.end()) {
            fallback();
            if (! call.fallback && call.fallback_arguments.empty()) result.unknown = true;
            continue;
        }
        for (const auto& place : callee->second.places) {
            const auto includes = [&](const Invalidations& properties) {
                return std::ranges::any_of(properties, [&](const auto& part) {
                    return prefix(part, place) || prefix(place, part);
                });
            };
            const auto writable = includes(callee->second.writable);
            const auto view     = includes(callee->second.views);
            if (const auto input = call.argument_sources.find(place.root);
                input != call.argument_sources.end()) {
                compose_argument(input->second, writable, view, &place);
            } else if (auto relative = remap(call, place)) {
                if (writable) insert(result.writable, *relative);
                if (view) insert(result.views, *relative);
                insert(result.places, std::move(*relative));
            } else {
                result.unknown = true;
            }
        }
        if (callee->second.unknown) {
            fallback();
            result.unknown |= ! call.fallback && call.fallback_arguments.empty();
        }
    }
}

auto infer_sources(const EffectRecipes& recipes,
                   SourceRecipe         member,
                   const SourceIndex*   borrows = nullptr) -> SourceIndex {
    auto index = SourceIndex {};
    for (const auto& [symbol, recipe] : recipes)
        if (const auto& sources = recipe.*member) index.emplace(symbol, sources->direct);

    bool changed;
    do {
        changed = false;
        for (auto& [symbol, sources] : index) {
            auto updated = sources;
            compose_sources(updated,
                            *(recipes.at(symbol).*member),
                            index,
                            borrows == nullptr ? index : *borrows);
            if (updated != sources) {
                sources = std::move(updated);
                changed = true;
            }
        }
    } while (changed);
    return index;
}

using EscapeIndex = std::map<std::string, EscapeEffects>;

auto escape_prefix(const EscapePath& prefix, const EscapePath& path) -> bool {
    return prefix.size() <= path.size() && std::equal(prefix.begin(), prefix.end(), path.begin());
}

auto append_escape_path(EscapePath& path, std::span<const std::string> suffix, bool& unknown)
    -> bool {
    if (path.size() + suffix.size() > max_escape_path) {
        unknown = true;
        return false;
    }
    path.insert(path.end(), suffix.begin(), suffix.end());
    return true;
}

auto add_escape(auto& effects, const auto& fact, bool& unknown) -> void {
    const auto within_bounds = [](const EscapeFact& value) {
        return value.path.size() <= max_escape_path &&
               value.origin.input.path.size() <= max_escape_path;
    };
    auto bounded = true;
    if constexpr (std::same_as<std::remove_cvref_t<decltype(fact)>, EscapeFact>)
        bounded = within_bounds(fact);
    else
        bounded = within_bounds(fact.fact) &&
                  (! fact.output || fact.output->path.size() <= max_escape_path);
    if (! bounded)
        unknown = true;
    else if (effects.size() < max_escape_facts)
        effects.insert(fact);
    else if (! effects.contains(fact))
        unknown = true;
}

auto select_escape(EscapeFact fact, const EscapePath& path, bool& unknown)
    -> std::optional<EscapeFact> {
    if (escape_prefix(path, fact.path)) {
        fact.path.erase(fact.path.begin(), fact.path.begin() + path.size());
        return fact;
    }
    if (fact.origin.carried && escape_prefix(fact.path, path) &&
        append_escape_path(
            fact.origin.input.path, std::span(path).subspan(fact.path.size()), unknown)) {
        fact.path.clear();
        return fact;
    }
    return std::nullopt;
}

auto compose_escape_value(EscapeFacts&,
                          bool&,
                          const EscapeValueRecipe&,
                          const EscapeIndex&,
                          unsigned depth) -> void;

auto remap_escape(EscapeFacts&       result,
                  bool&              unknown,
                  const EscapeFact&  fact,
                  const EscapeCall&  call,
                  const EscapeIndex& index,
                  unsigned           depth) -> void {
    const auto& [input, carried] = fact.origin;
    if (carried) {
        const auto argument = call.carried.find(input.root);
        if (argument == call.carried.end()) return;
        auto sources = EscapeFacts {};
        compose_escape_value(sources, unknown, argument->second, index, depth + 1);
        for (const auto& source : sources)
            if (auto selected = select_escape(source, input.path, unknown)) {
                auto path = fact.path;
                if (append_escape_path(path, selected->path, unknown))
                    add_escape(result, EscapeFact { std::move(path), selected->origin }, unknown);
            }
        return;
    }
    const auto argument = call.storage.find(input.root);
    if (argument == call.storage.end()) return;
    for (auto place : argument->second)
        if (append_escape_path(place.path, input.path, unknown))
            add_escape(result, EscapeFact { fact.path, { std::move(place) } }, unknown);
}

auto compose_escape_value(EscapeFacts&             result,
                          bool&                    unknown,
                          const EscapeValueRecipe& value,
                          const EscapeIndex&       index,
                          unsigned                 depth) -> void {
    unknown |= value.unknown;
    for (const auto& fact : value.direct) add_escape(result, fact, unknown);
    if (depth >= max_escape_depth) {
        unknown |= ! value.calls.empty();
        return;
    }
    for (const auto& call : value.calls) {
        const auto callee = index.find(call.symbol);
        if (callee == index.end()) {
            unknown = true;
            continue;
        }
        unknown |= callee->second.unknown;
        const auto forward = [&](const EscapeFact& fact) {
            auto sources = EscapeFacts {};
            remap_escape(sources, unknown, fact, call, index, depth);
            for (const auto& source : sources)
                if (auto selected = select_escape(source, call.select, unknown)) {
                    auto path = call.prefix;
                    if (append_escape_path(path, selected->path, unknown))
                        add_escape(
                            result, EscapeFact { std::move(path), selected->origin }, unknown);
                }
        };
        if (call.output) {
            for (const auto& write : callee->second.writes)
                if (write.output && write.output->root == *call.output) {
                    auto path = write.output->path;
                    if (append_escape_path(path, write.fact.path, unknown))
                        forward({ std::move(path), write.fact.origin });
                }
        } else {
            for (const auto& fact : callee->second.returned) forward(fact);
        }
    }
}

auto compose_escape_writes(EscapeEffects& result, const EscapeCall& call, const EscapeIndex& index)
    -> void {
    const auto callee = index.find(call.symbol);
    if (callee == index.end()) {
        result.unknown = true;
        return;
    }
    result.unknown |= callee->second.unknown;
    for (const auto& write : callee->second.writes) {
        auto targets = std::set<std::optional<RelativePlace>> {};
        if (write.output) {
            const auto argument = call.outputs.find(write.output->root);
            if (argument == call.outputs.end()) continue;
            for (auto target : argument->second)
                if (! target ||
                    append_escape_path(target->path, write.output->path, result.unknown))
                    targets.insert(std::move(target));
        } else {
            targets.insert(std::nullopt);
        }
        auto sources = EscapeFacts {};
        remap_escape(sources, result.unknown, write.fact, call, index, 0);
        for (const auto& target : targets)
            for (const auto& fact : sources)
                add_escape(result.writes, EscapeWrite { target, fact }, result.unknown);
    }
}

auto infer_escapes(const EffectRecipes& recipes) -> EscapeIndex {
    auto index = EscapeIndex {};
    for (const auto& [symbol, recipe] : recipes)
        if (recipe.escapes) index.try_emplace(symbol);
    bool changed;
    do {
        changed = false;
        for (auto& [symbol, effects] : index) {
            const auto& recipe = *recipes.at(symbol).escapes;
            auto        next   = effects;
            compose_escape_value(next.returned, next.unknown, recipe.returned, index, 0);
            for (const auto& write : recipe.writes) {
                auto sources = EscapeFacts {};
                compose_escape_value(sources, next.unknown, write.value, index, 0);
                for (const auto& fact : sources)
                    add_escape(next.writes, EscapeWrite { write.output, fact }, next.unknown);
            }
            for (const auto& call : recipe.calls) compose_escape_writes(next, call, index);
            if (next != effects) {
                effects = std::move(next);
                changed = true;
            }
        }
    } while (changed);
    return index;
}

using ObjectPath  = std::vector<ObjectTransition>;
using ObjectPaths = std::vector<ObjectPath>;
using ObjectIndex = std::map<std::string, ObjectEffects>;

constexpr std::size_t object_path_limit = 16;
constexpr std::size_t object_step_limit = 24;

auto add_path(ObjectPaths& paths, ObjectPath path, bool& unknown) -> void {
    if (path.size() > object_step_limit) {
        // The retained prefix is only a possible trace.
        path.resize(object_step_limit);
        unknown = true;
    }
    const auto position = std::ranges::lower_bound(paths, path);
    if (position != paths.end() && *position == path) return;
    if (paths.size() == object_path_limit) {
        unknown = true;
        return;
    }
    paths.insert(position, std::move(path));
}

auto expand_objects(const std::vector<std::vector<ObjectStep>>& flow,
                    const ObjectIndex&                          index,
                    ObjectPaths&                                result,
                    bool&                                       unknown) -> void {
    for (const auto& path : flow) {
        auto prefixes = ObjectPaths { ObjectPath {} };
        for (const auto& step : path) {
            if (const auto* transition = std::get_if<ObjectTransition>(&step.effect)) {
                for (auto& prefix : prefixes) {
                    if (prefix.size() < object_step_limit)
                        prefix.push_back(*transition);
                    else
                        unknown = true;
                }
                continue;
            }
            const auto& call   = std::get<EffectCall>(step.effect);
            const auto  callee = index.find(call.symbol);
            if (callee == index.end()) {
                unknown |= ! call.arguments.empty();
                continue;
            }
            unknown |= callee->second.unknown && ! call.arguments.empty();
            const auto& endings =
                step.unwinding ? callee->second.exceptional : callee->second.normal;
            auto composed = ObjectPaths {};
            if (callee->second.unknown) composed = prefixes;
            for (const auto& suffix : endings) {
                auto mapped = ObjectPath {};
                for (const auto& transition : suffix) {
                    if (auto target = remap(call, transition.target)) {
                        auto       effect   = transition;
                        const auto argument = call.arguments.find(transition.target.root);
                        if (argument->second.path.size() + transition.target.path.size() > 16) {
                            unknown = true;
                            continue;
                        }
                        effect.target = std::move(*target);
                        mapped.push_back(std::move(effect));
                    }
                }
                for (auto prefix : prefixes) {
                    prefix.append_range(mapped);
                    add_path(composed, std::move(prefix), unknown);
                }
            }
            prefixes = std::move(composed);
        }
        for (auto& prefix : prefixes) add_path(result, std::move(prefix), unknown);
    }
}

auto infer_objects(const EffectRecipes& recipes) -> ObjectIndex {
    auto index = ObjectIndex {};
    for (const auto& [symbol, recipe] : recipes)
        if (recipe.objects) index.try_emplace(symbol);
    bool changed;
    do {
        changed = false;
        for (auto& [symbol, effects] : index) {
            auto        updated = effects;
            const auto& flow    = *recipes.at(symbol).objects;
            updated.unknown |= flow.unknown;
            expand_objects(flow.normal, index, updated.normal, updated.unknown);
            expand_objects(flow.exceptional, index, updated.exceptional, updated.unknown);
            if (updated != effects) {
                effects = std::move(updated);
                changed = true;
            }
        }
    } while (changed);
    return index;
}

auto infer_aliases(const EffectRecipes&                        recipes,
                   const std::map<std::string, Invalidations>& invalidations,
                   const ObjectIndex&                          objects,
                   const SourceIndex& borrows) -> std::map<std::string, AliasEffects> {
    auto index = std::map<std::string, AliasEffects> {};
    for (const auto& [symbol, recipe] : recipes) {
        if (! recipe.aliases) continue;
        auto& aliases = index.emplace(symbol, *recipe.aliases).first->second;
        for (const auto& access : recipe.alias_accesses) {
            auto sources = PlaceEffects {};
            compose_sources(sources, access.borrowed, borrows, borrows);
            aliases.unknown |= sources.unknown;
            if (sources.places.empty()) continue;
            const auto include = [&](const RelativePlace& modified) {
                for (const auto& borrowed : sources.places)
                    if (modified.root != borrowed.root)
                        aliases.constraints.insert(
                            { borrowed, modified, access.file, access.line, access.column });
            };
            if (const auto* modified = std::get_if<RelativePlace>(&access.modified)) {
                include(*modified);
                continue;
            }
            const auto& call           = std::get<EffectCall>(access.modified);
            const auto  include_mapped = [&](const RelativePlace& place) {
                if (auto modified = remap(call, place)) include(*modified);
            };
            const auto modifies = invalidations.find(call.symbol);
            if (modifies != invalidations.end()) {
                for (const auto& place : modifies->second) include_mapped(place);
            } else {
                aliases.unknown = true;
            }
            if (const auto state = objects.find(call.symbol); state != objects.end()) {
                auto collect = [&](const ObjectPaths& paths) {
                    for (const auto& path : paths)
                        for (const auto& transition : path)
                            if (transition.change != ObjectChange::RequireLive)
                                include_mapped(transition.target);
                };
                collect(state->second.normal);
                collect(state->second.exceptional);
            }
        }
    }
    bool changed;
    do {
        changed = false;
        for (auto& [symbol, effects] : index) {
            auto updated = effects;
            for (const auto& call : recipes.at(symbol).alias_calls) {
                const auto callee = index.find(call.symbol);
                if (callee == index.end()) {
                    updated.unknown |= ! call.arguments.empty();
                    continue;
                }
                updated.unknown |= callee->second.unknown;
                for (const auto& constraint : callee->second.constraints) {
                    auto borrowed = remap(call, constraint.borrowed);
                    auto modified = remap(call, constraint.modified);
                    if (borrowed && modified)
                        updated.constraints.insert({ std::move(*borrowed),
                                                     std::move(*modified),
                                                     constraint.file,
                                                     constraint.line,
                                                     constraint.column });
                }
            }
            if (updated != effects) {
                effects = std::move(updated);
                changed = true;
            }
        }
    } while (changed);
    return index;
}

template<typename Index, typename Encode>
auto encode_index(const Index& index, Encode encode) -> llvm::json::Array {
    auto array = llvm::json::Array {};
    for (const auto& [symbol, entry] : index)
        array.push_back(llvm::json::Array { symbol, encode(entry) });
    return array;
}

template<typename Index, typename Decode>
auto decode_index(const llvm::json::Array* array, Index& index, Decode decode) -> bool {
    if (array == nullptr) return false;
    for (const auto& value : *array) {
        const auto* item = value.getAsArray();
        if (item == nullptr || item->size() != 2) return false;
        auto symbol = item->front().getAsString();
        auto entry  = decode((*item)[1]);
        if (! symbol || ! entry || ! index.emplace(symbol->str(), std::move(*entry)).second)
            return false;
    }
    return true;
}

} // namespace

auto effect_symbol(const clang::FunctionDecl& function) -> std::string {
    const auto*            declaration = function.getCanonicalDecl();
    llvm::SmallString<128> usr;
    if (clang::index::generateUSRForDecl(declaration, usr)) return {};
    auto result = std::string {};
    if (const auto* module = declaration->getOwningModuleForLinkage();
        module != nullptr && module->isNamedModule()) {
        auto name = module->getTopLevelModuleName();
        result += std::format("module {}:{} ", name.size(), name.str());
    }
    if (! declaration->isExternallyVisible()) {
        const auto& sources = function.getASTContext().getSourceManager();
        auto        main    = sources.getFileEntryRefForID(sources.getMainFileID());
        if (! main) return {};
        auto name = main->getName();
        result += std::format("tu {}:{} ", name.size(), name.str());
    }
    result += usr.str().str();
    return result;
}

auto infer_effects(const EffectRecipes& recipes) -> EffectIndex {
    auto  result = EffectIndex {};
    auto& index  = result.invalidations;
    for (const auto& [symbol, recipe] : recipes) {
        if (recipe.complete) index.emplace(symbol, recipe.direct);
        if (recipe.coroutine_entry) result.coroutines.insert(symbol);
    }
    bool changed;
    do {
        changed =
            std::erase_if(index, [&](const auto& entry) {
                return std::ranges::any_of(recipes.at(entry.first).calls, [&](const auto& call) {
                    return ! index.contains(call.symbol);
                });
            }) != 0;
    } while (changed);
    do {
        changed = false;
        for (auto& [symbol, effects] : index) {
            const auto& recipe  = recipes.at(symbol);
            auto        updated = effects;
            for (const auto& call : recipe.calls) {
                for (const auto& effect : index.at(call.symbol)) {
                    const auto argument = call.arguments.find(effect.root);
                    if (argument != call.arguments.end())
                        insert(updated, substitution(argument->second, effect));
                }
            }
            if (updated != effects) {
                effects = std::move(updated);
                changed = true;
            }
        }
    } while (changed);
    result.returned_borrows = infer_sources(recipes, &EffectRecipe::returned_borrows);
    result.captures = infer_sources(recipes, &EffectRecipe::captures, &result.returned_borrows);
    result.objects  = infer_objects(recipes);
    result.aliases =
        infer_aliases(recipes, result.invalidations, result.objects, result.returned_borrows);
    result.escapes = infer_escapes(recipes);
    return result;
}

auto write_effect_recipes(std::string_view path, const EffectRecipes& recipes) -> bool {
    auto array = llvm::json::Array {};
    for (const auto& [symbol, recipe] : recipes) {
        auto entry =
            llvm::json::Object { { "symbol", symbol },
                                 { "complete", recipe.complete },
                                 { "coroutine", recipe.coroutine_entry },
                                 { "direct", encode_places(recipe.direct) },
                                 { "calls", encode_array(recipe.calls, encode_call) },
                                 { "alias_calls", encode_array(recipe.alias_calls, encode_call) },
                                 { "alias_accesses",
                                   encode_array(recipe.alias_accesses, encode_access) } };
        if (recipe.returned_borrows) entry["borrows"] = encode_returned(*recipe.returned_borrows);
        if (recipe.captures) entry["captures"] = encode_returned(*recipe.captures);
        if (recipe.objects) entry["objects"] = encode_object_paths(*recipe.objects, encode_step);
        if (recipe.aliases) entry["aliases"] = encode_aliases(*recipe.aliases);
        if (recipe.escapes) entry["escapes"] = encode_escape_recipe(*recipe.escapes);
        array.push_back(std::move(entry));
    }
    return write_json(
        path,
        llvm::json::Object { { "version", recipe_version }, { "functions", std::move(array) } });
}

auto merge_effect_recipes(std::string_view list, std::string_view output) -> bool {
    auto        document = read_json(list);
    const auto* files    = document ? document->getAsArray() : nullptr;
    if (files == nullptr) return false;
    auto recipes = EffectRecipes {};
    for (const auto& item : *files) {
        auto file = item.getAsString();
        if (! file || ! read_recipes(file->str(), recipes)) return false;
    }
    auto inferred = infer_effects(recipes);
    auto array    = llvm::json::Array {};
    for (const auto& [symbol, effects] : inferred.invalidations)
        array.push_back(
            llvm::json::Object { { "symbol", symbol }, { "invalidates", encode_places(effects) } });
    auto coroutines = llvm::json::Array {};
    for (const auto& symbol : inferred.coroutines) coroutines.push_back(symbol);
    return write_json(output,
                      llvm::json::Object {
                          { "version", index_version },
                          { "functions", std::move(array) },
                          { "coroutines", std::move(coroutines) },
                          { "borrows", encode_index(inferred.returned_borrows, encode_sources) },
                          { "captures", encode_index(inferred.captures, encode_sources) },
                          { "objects",
                            encode_index(inferred.objects,
                                         [](const auto& entry) {
                                             return encode_object_paths(entry, encode_transition);
                                         }) },
                          { "aliases", encode_index(inferred.aliases, encode_aliases) },
                          { "escapes", encode_index(inferred.escapes, encode_escape_effects) } });
}

auto read_effect_index(std::string_view path) -> std::optional<EffectIndex> {
    auto        document = read_json(path);
    const auto* array    = document ? records(*document, index_version) : nullptr;
    if (array == nullptr) return std::nullopt;
    const auto* object     = document->getAsObject();
    const auto* coroutines = object->getArray("coroutines");
    if (coroutines == nullptr) return std::nullopt;
    auto index = EffectIndex {};
    for (const auto& entry : *coroutines) {
        auto symbol = entry.getAsString();
        if (! symbol || ! index.coroutines.insert(symbol->str()).second) return std::nullopt;
    }
    for (const auto& entry : *array) {
        const auto* object = entry.getAsObject();
        if (object == nullptr) return std::nullopt;
        auto symbol  = object->getString("symbol");
        auto effects = decode_places(object->getArray("invalidates"));
        if (! symbol || ! effects ||
            ! index.invalidations.emplace(symbol->str(), std::move(*effects)).second)
            return std::nullopt;
    }
    if (! decode_index(object->getArray("borrows"), index.returned_borrows, decode_sources) ||
        ! decode_index(object->getArray("captures"), index.captures, decode_sources) ||
        ! decode_index(object->getArray("objects"),
                       index.objects,
                       [](const auto& value) {
                           return decode_object_paths<ObjectEffects>(value, decode_transition);
                       }) ||
        ! decode_index(object->getArray("aliases"), index.aliases, decode_aliases) ||
        ! decode_index(object->getArray("escapes"), index.escapes, decode_escape_effects))
        return std::nullopt;
    return index;
}

} // namespace safety_plugin
