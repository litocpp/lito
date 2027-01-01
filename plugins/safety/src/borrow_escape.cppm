module safety:borrow_escape;

import std;
import lito.plugin;
import :borrow;
import :effects;
import :local_pointers;
import :place;

namespace safety_plugin
{

using EscapeOrigins       = llvm::function_ref<PlaceSet(const clang::Expr*)>;
using EscapePointerOutput = llvm::function_ref<void(const Place&, PlaceSet)>;

struct BorrowInput {
    const clang::Expr& expression;
    clang::QualType    type;
    const EscapeFact&  fact;
};

// An empty input clears the borrows of a definite destination.
using EscapeUpdate = llvm::function_ref<void(const Place&, std::optional<BorrowInput>)>;

enum class ElementOperation
{
    None,
    Read,
    Append,
    Clear
};
struct ElementAccess {
    ElementOperation operation {};
    unsigned         first_argument {};
};
auto element_access(const clang::FunctionDecl&) -> ElementAccess;
auto lock_guard_access(const clang::FunctionDecl&) -> bool;
auto has_borrow_writes(const clang::FunctionDecl&, const EffectIndex&) -> bool;

auto valid_borrow_payload(const clang::TemplateArgument&) -> bool;
struct BorrowPayloads {
    std::vector<clang::QualType> types;
    bool                         opaque {};
};
auto borrow_payloads(clang::QualType) -> std::optional<BorrowPayloads>;
auto may_carry_borrow(const clang::ASTContext&, clang::QualType, unsigned depth = 8) -> bool;
auto has_escape_operations(const clang::FunctionDecl&, const EffectIndex* = nullptr) -> bool;
auto borrow_path_prefix(const EscapePath& prefix, const EscapePath& path) -> bool;
auto borrow_transfer(const clang::FunctionDecl&, const clang::AnnotateAttr&)
    -> std::optional<EscapeFact>;
auto declared_borrow_transfers(const clang::FunctionDecl&) -> EscapeFacts;
auto borrow_transfers(const clang::FunctionDecl&, const EffectIndex&) -> EscapeFacts;

using BorrowInitializer =
    llvm::function_ref<void(const clang::Expr*, clang::QualType, std::optional<Projection>)>;
auto visit_borrow_initializers(const clang::ASTContext&, const clang::Expr&, BorrowInitializer)
    -> bool;

class BorrowEscapes {
    struct BorrowedPlace {
        Place place;
        bool  caller_storage {};

        auto operator==(const BorrowedPlace&) const -> bool = default;
    };

    struct Source {
        EscapePath                                            path;
        std::variant<BorrowedPlace, EscapeOrigin, EscapeCall> origin;

        auto operator==(const Source&) const -> bool = default;
    };

    struct Binding {
        Place  destination;
        Source source;

        auto operator==(const Binding&) const -> bool = default;
    };

    struct Context {
        const clang::FunctionDecl& function;
        const LocalPointers&       pointers;
        EscapeOrigins              origins;
        const EffectIndex&         index;
        bool                       extracting {};
        EscapeRecipe*              recipe {};
        SafetyDiagnostic           diagnose;
        EscapePointerOutput        pointer_output;
        EscapeUpdate               update;
    };

    using Value = std::vector<Source>;
    std::vector<Binding> bindings_;

    static auto origin_for(const clang::FunctionDecl&, const Source&)
        -> std::optional<EscapeOrigin>;
    static auto prefix(Value&, const EscapePath&) -> void;
    static auto select(Value, const EscapePath&) -> Value;
    static auto recipe_for(const clang::FunctionDecl&, const Value&) -> EscapeValueRecipe;

    auto read(const Place&) const -> Value;
    auto write(const Context&,
               const PlaceSet&,
               const std::set<RelativePlace>&,
               const Value&,
               clang::SourceLocation,
               bool weak = false) -> void;
    auto check_sink(const Context&,
                    const std::optional<RelativePlace>&,
                    const Value&,
                    clang::SourceLocation,
                    SafetyProblem storage_problem = SafetyProblem::StoredBorrow,
                    bool          unknown_target  = false) const -> void;
    auto check_lifetime(const Context&, const Value&, clang::SourceLocation) const -> void;
    auto make_call(const Context&, const Call&) const -> EscapeCall;
    auto instantiate(const Context&, const Call&, const EscapeFact&) const -> Value;
    auto apply_call(const Context&, const clang::Stmt&, const Call&) -> void;
    auto collect(const Context&, const clang::Expr*, clang::QualType = {}) const -> Value;

public:
    auto initialize(const clang::FunctionDecl&) -> void;
    auto merge(const BorrowEscapes&) -> bool;
    auto pointer_field_origins(const clang::FunctionDecl&,
                               const clang::Expr*,
                               const LocalPointers&,
                               const EffectIndex&) const -> PlaceSet;
    auto transfer(const clang::FunctionDecl&,
                  const clang::CFGElement&,
                  const LocalPointers&,
                  EscapeOrigins,
                  SafetyDiagnostic,
                  const EffectIndex&,
                  bool          extracting = false,
                  EscapeRecipe* recipe     = nullptr,
                  EscapePointerOutput      = {},
                  EscapeUpdate             = {}) -> void;
};

} // namespace safety_plugin
