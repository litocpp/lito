#pragma once

#include "borrow.hpp"
#include "place.hpp"

namespace safety_plugin
{

auto has_object_lifetime_operations(const clang::FunctionDecl&) -> bool;
auto object_borrow_origin(const clang::FunctionDecl&, const clang::Expr&) -> std::optional<Place>;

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

public:
    auto merge(const ObjectLifetime&) -> bool;
    auto transfer(const clang::FunctionDecl&,
                  const clang::CFGElement&,
                  InvalidatePlace,
                  SafetyDiagnostic) -> void;
    auto exceptional_transfer(const clang::FunctionDecl&, const clang::CFGElement&, InvalidatePlace)
        -> void;
};

} // namespace safety_plugin
