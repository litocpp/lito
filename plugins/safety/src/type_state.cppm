module safety:type_state;

import std;
import lito.plugin;
import :borrow;
import :place;

namespace safety_plugin
{

auto has_type_state_operations(const clang::FunctionDecl&) -> bool;
auto payload_origin(const clang::FunctionDecl&, const clang::Expr&) -> std::optional<Place>;
using CheckPlaceWrite = llvm::function_ref<void(const Place&, clang::SourceLocation)>;

class TypeState {
    using Member = std::variant<std::monostate, const clang::FieldDecl*, std::uint64_t>;

    struct Payload {
        Place                 base;
        std::set<Member>      active;
        clang::SourceLocation transition;
        bool                  unknown {};
    };

    struct Capacity {
        Place                        vector;
        std::uint64_t                guaranteed;
        std::optional<std::uint64_t> length;
    };

    struct Replacement {
        const clang::Stmt* statement;
        Payload            previous;
    };

    std::vector<Payload>       payloads_;
    std::vector<Capacity>      capacities_;
    std::optional<Replacement> replacement_;

    auto payload(const Place&) const -> const Payload*;
    auto set_payload(Place, std::set<Member>, clang::SourceLocation, bool unknown = false) -> void;
    auto initialize(const clang::FunctionDecl&,
                    Place,
                    clang::QualType,
                    const clang::Expr*,
                    clang::SourceLocation) -> void;
    auto
    change_union(const Place&, clang::SourceLocation, InvalidatePlace, SafetyDiagnostic, bool ends)
        -> void;
    auto check_union(const Place&,
                     clang::SourceLocation,
                     SafetyDiagnostic,
                     const clang::Sema*,
                     bool read_common_initial) const -> void;
    auto variant_call(const clang::FunctionDecl&,
                      const clang::Stmt&,
                      const Call&,
                      InvalidatePlace,
                      CheckPlaceWrite,
                      SafetyDiagnostic) -> bool;
    auto sequence_call(const clang::FunctionDecl&,
                       const clang::Stmt&,
                       const Call&,
                       InvalidatePlace,
                       CheckPlaceWrite) -> bool;

public:
    auto merge(const TypeState&) -> bool;
    auto forget(const Place&) -> void;
    auto transfer(const clang::FunctionDecl&,
                  const clang::CFGElement&,
                  InvalidatePlace,
                  CheckPlaceWrite,
                  SafetyDiagnostic,
                  const clang::Sema* sema = nullptr) -> bool;
    auto exceptional_transfer(const clang::FunctionDecl&, const clang::CFGElement&, InvalidatePlace)
        -> void;
    auto refine(const clang::FunctionDecl&, const clang::Expr*, bool true_edge) -> bool;
};

} // namespace safety_plugin
