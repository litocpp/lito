module safety:object_lifetime;

import std;
import lito.plugin;
import :borrow;
import :effects;
import :place;

namespace safety_plugin
{

enum class LifetimeCall
{
    None,
    Address,
    Construct,
    Destroy,
    Launder,
    Start,
    BitCast,
    CopyBytes,
    FillBytes,
    FillValue,
    SlotMake,
    SlotAddress,
    SlotWrite,
    SlotRead,
    SlotBorrow,
    SlotConsume,
};

auto lifetime_call(const clang::FunctionDecl*) -> LifetimeCall;
auto requires_unsafe_memory_call(const clang::FunctionDecl&) -> bool;
auto safe_bit_cast(const clang::ASTContext&, clang::QualType, clang::QualType) -> bool;
auto constant_size(const clang::FunctionDecl&, const clang::Expr*) -> std::optional<std::uint64_t>;
auto has_object_lifetime_operations(const clang::FunctionDecl&, const EffectIndex&) -> bool;
auto object_borrow_origin(const clang::FunctionDecl&, const clang::Expr&) -> std::optional<Place>;
auto extract_object_flow(const clang::FunctionDecl&, const clang::CFG&) -> ObjectFlow;
auto exceptional_call_edge(const clang::CFGBlock&,
                           const clang::CFGBlock::AdjacentBlock&,
                           const clang::CFGBlock&) -> bool;
auto can_unwind(const clang::CFGElement&) -> bool;
auto throwing_constructors(const clang::FunctionDecl&, const clang::CFG&)
    -> std::unordered_map<const clang::Stmt*, const clang::CFGBlock*>;

class ObjectLifetime {
    enum class Status
    {
        Empty,
        Uninitialized,
        Live,
        StorageEnded
    };

    struct Address {
        Place           place;
        std::int64_t    offset {};
        std::int64_t    size {};
        std::int64_t    alignment {};
        clang::QualType declared_type;
        bool            initialized_storage {};
        bool            implicit_objects {};
        unsigned        offset_steps {};
        bool            slot_payload {};

        auto operator==(const Address&) const -> bool = default;
    };

    struct Target {
        Address               address;
        bool                  pinned {};
        clang::SourceLocation stale;

        auto operator==(const Target&) const -> bool = default;
    };

    struct Object {
        Address               address;
        clang::QualType       type;
        Status                status;
        clang::SourceLocation transition;

        auto operator==(const Object&) const -> bool = default;
    };

    struct Binding {
        const clang::VarDecl* variable;
        Target                target;

        auto operator==(const Binding&) const -> bool = default;
    };

    using Targets = std::vector<Target>;
    std::vector<Object>  objects_;
    std::vector<Binding> bindings_;

    auto address_of(const clang::FunctionDecl&, const clang::Expr*) const -> Targets;
    auto lvalue(const clang::FunctionDecl&, const clang::Expr*) const -> Targets;
    auto
    at_offset(Targets, const clang::FunctionDecl&, const clang::Expr*, clang::QualType, bool) const
        -> Targets;
    auto        bind(const clang::FunctionDecl&, const clang::VarDecl&, const clang::Expr*) -> void;
    static auto same_position(const Address&, const Address&) -> bool;
    auto        state_at(const Address&, clang::QualType) const -> std::vector<Object>;
    auto        usable(const clang::FunctionDecl&,
                       const Target&,
                       clang::QualType,
                       bool,
                       SafetyProblem,
                       clang::SourceLocation,
                       SafetyDiagnostic) const -> bool;
    auto        change(const clang::FunctionDecl&,
                       const Target&,
                       clang::QualType,
                       Status,
                       clang::SourceLocation,
                       InvalidatePlace) -> void;
    auto        check_storage(const clang::FunctionDecl&,
                              const Target&,
                              clang::QualType,
                              clang::SourceLocation,
                              SafetyDiagnostic) const -> bool;
    auto        apply_transition(const clang::FunctionDecl&,
                                 const Target&,
                                 clang::QualType,
                                 ObjectChange,
                                 bool requires_live,
                                 clang::SourceLocation,
                                 InvalidatePlace,
                                 SafetyDiagnostic) -> void;

public:
    auto merge(const ObjectLifetime&) -> bool;
    auto transfer(const clang::FunctionDecl&,
                  const clang::CFGElement&,
                  InvalidatePlace,
                  SafetyDiagnostic) -> void;
    auto exceptional_transfer(const clang::FunctionDecl&, const clang::CFGElement&, InvalidatePlace)
        -> void;
    auto apply_summary(const clang::FunctionDecl&,
                       const clang::CFGElement&,
                       const EffectIndex&,
                       bool unwinding,
                       InvalidatePlace,
                       SafetyDiagnostic) -> void;
};

} // namespace safety_plugin
