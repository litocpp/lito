module safety:local_pointers;

import std;
import safety.ffi.clang;
import :place;

namespace safety_plugin
{

struct PlaceSet {
    std::vector<Place> places;
    bool               unknown {};
    bool               null {};

    auto merge(const PlaceSet&) -> bool;
};

using PointerFieldOrigins = llvm::function_ref<PlaceSet(const clang::Expr*)>;

class LocalPointers {
    std::unordered_map<const clang::VarDecl*, PlaceSet> pointers_;
    std::unordered_map<const clang::VarDecl*, PlaceSet> references_;

    auto load(PlaceSet) const -> PlaceSet;
    auto store(const clang::FunctionDecl&, const PlaceSet&, const PlaceSet&) -> void;
    auto forget_call(const clang::FunctionDecl&, const clang::Stmt&, const Call&) -> void;

public:
    auto pointer(const clang::FunctionDecl&, const clang::Expr*) const -> PlaceSet;
    auto storage(const clang::FunctionDecl&, const clang::Expr*) const -> PlaceSet;
    auto value_at(const Place&) const -> PlaceSet;
    auto merge_output(const clang::FunctionDecl&, const Place&, const PlaceSet&) -> void;
    auto merge(const LocalPointers&) -> bool;
    auto transfer(const clang::FunctionDecl&, const clang::CFGElement&, PointerFieldOrigins = {})
        -> void;
};

auto has_local_pointer_bindings(const clang::FunctionDecl&) -> bool;

} // namespace safety_plugin
