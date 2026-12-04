module;

#include <clang/AST/Decl.h>
#include <clang/AST/ASTContext.h>
#include <clang/Basic/Module.h>
#include <clang/Basic/SourceManager.h>
#include <clang/Index/USRGeneration.h>
#include <llvm/ADT/SmallString.h>
#include <llvm/Support/JSON.h>
#include <llvm/Support/MemoryBuffer.h>
#include <llvm/Support/raw_ostream.h>

module safety;

import std;

#include "effects.hpp"

namespace safety_plugin
{
namespace
{

constexpr auto recipe_version = "lito-safety-recipes-v2";
constexpr auto index_version  = "lito-safety-effects-v2";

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
        auto        symbol    = object->getString("symbol");
        auto        complete  = object->getBoolean("complete");
        auto        coroutine = object->getBoolean("coroutine");
        auto        direct    = decode_places(object->getArray("direct"));
        const auto* calls     = object->getArray("calls");
        if (! symbol || ! complete || ! coroutine || ! direct || calls == nullptr) return false;
        auto& recipe = recipes[symbol->str()];
        recipe.complete &= *complete;
        recipe.coroutine_entry |= *coroutine;
        for (auto& effect : *direct) insert(recipe.direct, effect);
        for (const auto& entry : *calls) {
            const auto* call = entry.getAsObject();
            if (call == nullptr) return false;
            auto        name = call->getString("symbol");
            const auto* args = call->getArray("arguments");
            if (! name || args == nullptr) return false;
            auto parsed = EffectCall { name->str(), {} };
            for (const auto& value : *args) {
                const auto* arg = value.getAsArray();
                if (arg == nullptr || arg->size() != 2) return false;
                auto slot  = arg->front().getAsInteger();
                auto place = decode_place((*arg)[1]);
                if (! slot || ! place || *slot < -1 || *slot > std::numeric_limits<int>::max())
                    return false;
                if (! parsed.arguments.emplace(static_cast<int>(*slot), std::move(*place)).second)
                    return false;
            }
            recipe.calls.push_back(std::move(parsed));
        }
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
    return result;
}

auto write_effect_recipes(std::string_view path, const EffectRecipes& recipes) -> bool {
    auto array = llvm::json::Array {};
    for (const auto& [symbol, recipe] : recipes) {
        auto calls = llvm::json::Array {};
        for (const auto& call : recipe.calls) {
            auto arguments = llvm::json::Array {};
            for (const auto& [slot, argument] : call.arguments)
                arguments.push_back(llvm::json::Array { slot, encode_place(argument) });
            calls.push_back(llvm::json::Object { { "symbol", call.symbol },
                                                 { "arguments", std::move(arguments) } });
        }
        array.push_back(llvm::json::Object { { "symbol", symbol },
                                             { "complete", recipe.complete },
                                             { "coroutine", recipe.coroutine_entry },
                                             { "direct", encode_places(recipe.direct) },
                                             { "calls", std::move(calls) } });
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
                      llvm::json::Object { { "version", index_version },
                                           { "functions", std::move(array) },
                                           { "coroutines", std::move(coroutines) } });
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
    return index;
}

} // namespace safety_plugin
