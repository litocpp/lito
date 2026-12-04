module;

#include <clang/AST/ASTContext.h>
#include <clang/AST/DeclCXX.h>
#include <clang/AST/ExprCXX.h>
#include <clang/Analysis/CFG.h>
#include <clang/Sema/Sema.h>
#include <llvm/ADT/SmallVector.h>

module safety;

import std;

#include "coroutine_frame.hpp"

namespace safety_plugin
{
namespace
{

auto handle_record(const clang::CXXRecordDecl* record) -> bool {
    return record != nullptr && record->getIdentifier() != nullptr &&
           record->getName() == "coroutine_handle" && record->isInStdNamespace();
}

auto handle_type(clang::QualType type) -> bool {
    return ! type.isNull() && handle_record(type.getNonReferenceType()->getAsCXXRecordDecl());
}

enum class Operation
{
    Other,
    ToAddress,
    FromAddress,
    ToPromise,
    FromPromise,
    Erase,
    IsSet,
    IsFinal,
    Resume,
    Destroy,
    Reset,
};

auto operation(const clang::FunctionDecl* function) -> Operation {
    const auto* method = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(function);
    if (method == nullptr || ! handle_record(method->getParent())) return Operation::Other;
    if (const auto* conversion = llvm::dyn_cast<clang::CXXConversionDecl>(method)) {
        const auto type = conversion->getConversionType();
        if (type->isBooleanType()) return Operation::IsSet;
        return handle_type(type) ? Operation::Erase : Operation::Other;
    }
    if (method->getOverloadedOperator() == clang::OO_Call) return Operation::Resume;
    if (method->getOverloadedOperator() == clang::OO_Equal) return Operation::Reset;
    if (method->getIdentifier() == nullptr) return Operation::Other;
    const auto name = method->getName();
    if (name == "address") return Operation::ToAddress;
    if (name == "from_address") return Operation::FromAddress;
    if (name == "promise") return Operation::ToPromise;
    if (name == "from_promise") return Operation::FromPromise;
    if (name == "done") return Operation::IsFinal;
    if (name == "resume") return Operation::Resume;
    if (name == "destroy") return Operation::Destroy;
    return Operation::Other;
}

auto standard_function(const clang::FunctionDecl* function, llvm::StringRef name) -> bool {
    return function != nullptr && function->getIdentifier() != nullptr &&
           function->getName() == name && function->isInStdNamespace();
}

auto value_expression(const clang::Expr* expression) -> const clang::Expr* {
    while (expression != nullptr) {
        expression = expression->IgnoreParenImpCasts();
        if (const auto* cleanups = llvm::dyn_cast<clang::ExprWithCleanups>(expression))
            expression = cleanups->getSubExpr();
        else if (const auto* temporary =
                     llvm::dyn_cast<clang::MaterializeTemporaryExpr>(expression))
            expression = temporary->getSubExpr();
        else if (const auto* bind = llvm::dyn_cast<clang::CXXBindTemporaryExpr>(expression))
            expression = bind->getSubExpr();
        else if (const auto* cast = llvm::dyn_cast<clang::CXXFunctionalCastExpr>(expression);
                 cast != nullptr && cast->getCastKind() == clang::CK_ConstructorConversion)
            expression = cast->getSubExpr();
        else
            break;
    }
    return expression;
}

auto handle_place(const clang::FunctionDecl& function, const clang::Expr* expression) -> Place {
    auto place = resolve_place(function, expression, PlaceKind::Storage);
    if (place && ! place.indirect && place.temporary == nullptr) return place;
    if (const auto* variable = local_variable(expression)) return { variable, {} };
    return {};
}

auto needs_frame_checks(const clang::Stmt* statement) -> bool {
    if (statement == nullptr || llvm::isa<clang::LambdaExpr>(statement)) return false;
    if (const auto* expression = llvm::dyn_cast<clang::CallExpr>(statement))
        if (operation(expression->getDirectCallee()) != Operation::Other) return true;
    return std::ranges::any_of(statement->children(), needs_frame_checks);
}

auto promise_alias(const clang::Expr* expression, llvm::SmallVector<const clang::VarDecl*, 4>& seen)
    -> bool {
    expression = value_expression(expression);
    if (expression == nullptr) return false;
    if (const auto* variable = local_variable(expression)) {
        if (! variable->getType()->isReferenceType() ||
            std::ranges::find(seen, variable) != seen.end())
            return false;
        seen.push_back(variable);
        return promise_alias(variable->getInit(), seen);
    }
    if (const auto* unary = llvm::dyn_cast<clang::UnaryOperator>(expression);
        unary != nullptr &&
        (unary->getOpcode() == clang::UO_AddrOf || unary->getOpcode() == clang::UO_Deref))
        return promise_alias(unary->getSubExpr(), seen);
    const auto call = call_from(*expression);
    return operation(call.function) == Operation::ToPromise ||
           (standard_function(call.function, "addressof") && call.arguments.size() == 1 &&
            promise_alias(call.arguments.front(), seen));
}

template<typename Values>
auto append_distinct(Values& values, const Values& incoming) -> bool {
    const auto old_size = values.size();
    for (const auto& item : incoming)
        if (std::ranges::find(values, item) == values.end()) values.push_back(item);
    return values.size() != old_size;
}

} // namespace

auto has_coroutine_frame_operations(const clang::FunctionDecl& function) -> bool {
    return needs_frame_checks(function.getBody());
}

auto coroutine_promise_origin(const clang::Expr* expression) -> Place {
    auto seen = llvm::SmallVector<const clang::VarDecl*, 4> {};
    if (promise_alias(expression, seen) && ! seen.empty()) return { seen.front(), {} };
    return {};
}

auto CoroutineFramePath::binding(const Place& place) const -> const Binding* {
    const auto found = std::ranges::find(bindings_, place, &Binding::place);
    return found == bindings_.end() ? nullptr : &*found;
}

auto CoroutineFramePath::phase(const FrameRef& identity) const -> unsigned {
    const auto found = std::ranges::find(states_, identity, &Frame::identity);
    return found == states_.end() ? identity.initial : found->phases;
}

auto CoroutineFramePath::transition(const FrameRef& identity) const -> clang::SourceLocation {
    const auto found = std::ranges::find(states_, identity, &Frame::identity);
    if (found != states_.end() && found->transition.isValid()) return found->transition;
    if (identity.origin != nullptr) return identity.origin->getExprLoc();
    return identity.source.root != nullptr ? identity.source.root->getLocation()
                                           : clang::SourceLocation {};
}

auto CoroutineFramePath::set_phase(const FrameRef&       identity,
                                   unsigned              phases,
                                   clang::SourceLocation location) -> void {
    const auto found = std::ranges::find(states_, identity, &Frame::identity);
    if (found == states_.end())
        states_.push_back({ identity, phases, location });
    else
        *found = Frame { identity, phases, location };
}

auto CoroutineFramePath::fresh(const FrameRef&       identity,
                               unsigned              phases,
                               clang::SourceLocation location) -> void {
    auto old            = identity;
    old.retired         = true;
    const auto previous = phase(identity);
    const auto point    = transition(identity);
    // An expression in a loop may allocate another frame while older aliases survive.
    bool retires           = false;
    bool has_retired_alias = false;
    for (auto& binding : bindings_) {
        auto&      values  = binding.frames;
        const auto retired = std::ranges::find(values, old);
        has_retired_alias |= retired != values.end();
        const auto prior = std::ranges::find(values, identity);
        if (prior == values.end()) continue;
        if (retired == values.end())
            *prior = old;
        else
            values.erase(prior);
        retires = true;
    }
    if (retires) {
        const auto older = has_retired_alias ? phase(old) : 0;
        set_phase(old, previous | older, point);
    }
    set_phase(identity, phases, location);
}

auto CoroutineFramePath::bind(Place place, ValueKind kind, Frames values) -> void {
    if (! place) return;
    const auto found = std::ranges::find(bindings_, place, &Binding::place);
    if (found == bindings_.end()) {
        if (! values.empty()) bindings_.push_back({ std::move(place), kind, std::move(values) });
    } else if (values.empty()) {
        bindings_.erase(found);
    } else {
        *found = Binding { std::move(place), kind, std::move(values) };
    }
}

auto CoroutineFramePath::forget(const Place& place) -> void {
    if (! place) return;
    std::erase_if(bindings_, [&](const auto& current) {
        return overlap(place, current.place) != Overlap::Disjoint;
    });
}

auto CoroutineFramePath::resolve(const clang::FunctionDecl& function,
                                 const clang::Expr*         expression,
                                 ValueKind                  kind) const -> Frames {
    expression = value_expression(expression);
    if (expression == nullptr) return {};
    if (kind != ValueKind::Promise &&
        expression->isNullPointerConstant(function.getASTContext(),
                                          clang::Expr::NPC_ValueDependentIsNotNull))
        return { FrameRef { .origin = expression, .initial = Empty } };
    if (const auto* conditional = llvm::dyn_cast<clang::ConditionalOperator>(expression)) {
        auto values = resolve(function, conditional->getTrueExpr(), kind);
        append_distinct(values, resolve(function, conditional->getFalseExpr(), kind));
        return values;
    }
    if (const auto* variable = local_variable(expression)) {
        if (const auto* known = binding(Place { variable, {} });
            known != nullptr && known->kind == kind)
            return known->frames;
    }
    if (kind == ValueKind::Promise) {
        if (const auto* member = llvm::dyn_cast<clang::MemberExpr>(expression))
            return resolve(function, member->getBase(), kind);
        if (const auto* index = llvm::dyn_cast<clang::ArraySubscriptExpr>(expression))
            return resolve(function, index->getBase(), kind);
        if (const auto* unary = llvm::dyn_cast<clang::UnaryOperator>(expression);
            unary != nullptr &&
            (unary->getOpcode() == clang::UO_AddrOf || unary->getOpcode() == clang::UO_Deref))
            return resolve(function, unary->getSubExpr(), kind);
    }
    if (const auto* cast = llvm::dyn_cast<clang::CastExpr>(expression))
        return resolve(function, cast->getSubExpr(), kind);
    if (const auto* construct = llvm::dyn_cast<clang::CXXConstructExpr>(expression);
        kind == ValueKind::Handle && construct != nullptr && handle_type(construct->getType())) {
        if (construct->getNumArgs() == 0)
            return { FrameRef { .origin = expression, .initial = Empty } };
        if (construct->getNumArgs() == 1) return resolve(function, construct->getArg(0), kind);
    }
    const auto call = call_from(*expression);
    const auto op   = operation(call.function);
    if ((op == Operation::Erase && kind == ValueKind::Handle) ||
        (op == Operation::ToAddress && kind == ValueKind::Address) ||
        (op == Operation::ToPromise && kind == ValueKind::Promise))
        return resolve(function, call.receiver, ValueKind::Handle);
    if (kind == ValueKind::Promise && standard_function(call.function, "addressof") &&
        call.arguments.size() == 1)
        return resolve(function, call.arguments.front(), kind);
    if (kind != ValueKind::Handle) return {};
    if (op == Operation::FromAddress && call.arguments.size() == 1) {
        auto values = resolve(function, call.arguments.front(), ValueKind::Address);
        if (! values.empty()) return values;
    }
    if (op == Operation::FromPromise && call.arguments.size() == 1) {
        auto values = resolve(function, call.arguments.front(), ValueKind::Promise);
        if (! values.empty()) return values;
        auto place = handle_place(function, call.arguments.front());
        if (place) return { FrameRef { std::move(place) } };
    }
    if (standard_function(call.function, "noop_coroutine"))
        return { FrameRef { .origin = expression, .initial = Noop } };
    if ((standard_function(call.function, "move") || standard_function(call.function, "forward")) &&
        call.arguments.size() == 1)
        return resolve(function, call.arguments.front(), kind);
    if (! handle_type(expression->getType())) return {};
    auto place = handle_place(function, expression);
    if (const auto* known = binding(place); known != nullptr && known->kind == kind)
        return known->frames;
    if (place) return { FrameRef { std::move(place) } };
    return { FrameRef { .origin = expression } };
}

auto CoroutineFramePath::check_promise(const clang::FunctionDecl& function,
                                       const clang::Expr*         expression,
                                       clang::SourceLocation      location,
                                       SafetyDiagnostic           diagnose) const -> void {
    for (const auto& identity : resolve(function, expression, ValueKind::Promise))
        if ((phase(identity) & Ended) != 0)
            diagnose(SafetyProblem::InvalidatedBorrow, location, transition(identity));
}

auto CoroutineFramePath::merge(const CoroutineFramePath& incoming) -> bool {
    bool changed = false;
    for (const auto& other : incoming.bindings_) {
        const auto found = std::ranges::find(bindings_, other.place, &Binding::place);
        if (found == bindings_.end()) {
            bindings_.push_back(other);
            changed = true;
        } else if (found->kind == other.kind) {
            changed |= append_distinct(found->frames, other.frames);
        }
    }
    for (auto& state : states_) {
        const auto phases = state.phases | incoming.phase(state.identity);
        changed |= phases != state.phases;
        if ((state.phases & Ended) == 0 && (phases & Ended) != 0)
            state.transition = incoming.transition(state.identity);
        state.phases = phases;
    }
    for (const auto& other : incoming.states_)
        if (std::ranges::find(states_, other.identity, &Frame::identity) == states_.end()) {
            states_.push_back(
                { other.identity, other.phases | other.identity.initial, other.transition });
            changed = true;
        }
    return changed;
}

auto CoroutineFramePath::transfer(const clang::FunctionDecl& function,
                                  const clang::CFGElement&   element,
                                  InvalidatePlace            invalidate,
                                  SafetyDiagnostic           diagnose) -> void {
    if (const auto lifetime = element.getAs<clang::CFGLifetimeEnds>()) {
        forget(Place { lifetime->getVarDecl(), {} });
        return;
    }
    const auto item = element.getAs<clang::CFGStmt>();
    if (! item) return;
    const auto& statement = *item->getStmt();
    const auto  location  = statement.getBeginLoc();
    auto bind_expression  = [&](Place place, clang::QualType type, const clang::Expr* expression) {
        if (handle_type(type)) {
            bind(std::move(place),
                 ValueKind::Handle,
                 resolve(function, expression, ValueKind::Handle));
            return;
        }
        if (! type->isReferenceType() && ! type->isPointerType()) return;
        auto values = resolve(function, expression, ValueKind::Promise);
        if (! values.empty()) {
            bind(std::move(place), ValueKind::Promise, std::move(values));
        } else {
            bind(std::move(place),
                 ValueKind::Address,
                 resolve(function, expression, ValueKind::Address));
        }
    };
    if (const auto* declarations = llvm::dyn_cast<clang::DeclStmt>(&statement)) {
        for (const auto* declaration : declarations->decls()) {
            const auto* variable = llvm::dyn_cast<clang::VarDecl>(declaration);
            if (variable == nullptr || ! variable->hasLocalStorage()) continue;
            if (handle_type(variable->getType()) && variable->getType()->isReferenceType() &&
                handle_place(function, variable->getInit()))
                continue;
            bind_expression(Place { variable, {} }, variable->getType(), variable->getInit());
        }
        return;
    }
    if (const auto* cast = llvm::dyn_cast<clang::ImplicitCastExpr>(&statement);
        cast != nullptr && cast->getCastKind() == clang::CK_LValueToRValue) {
        if (! cast->getType()->isPointerType())
            check_promise(function, cast->getSubExpr(), cast->getExprLoc(), diagnose);
        return;
    }
    if (const auto* binary = llvm::dyn_cast<clang::BinaryOperator>(&statement);
        binary != nullptr && binary->isAssignmentOp()) {
        const auto* target   = binary->getLHS();
        const auto* variable = local_variable(target);
        if (variable != nullptr && variable->getType()->isPointerType()) {
            if (binary->getOpcode() == clang::BO_Assign)
                bind_expression(Place { variable, {} }, variable->getType(), binary->getRHS());
            else
                forget(Place { variable, {} });
        } else {
            check_promise(function, target, location, diagnose);
        }
        return;
    }
    if (const auto* member = llvm::dyn_cast<clang::MemberExpr>(&statement);
        member != nullptr && handle_type(member->getType()) &&
        resolve_place(function, member, PlaceKind::Storage).temporary != nullptr) {
        fresh(FrameRef { .origin = member }, Unspecified, member->getExprLoc());
        return;
    }
    const auto* expression = llvm::dyn_cast<clang::CallExpr>(&statement);
    if (expression == nullptr) return;
    const auto call = call_from(statement);
    const auto op   = operation(call.function);
    if (op == Operation::Reset && call.receiver != nullptr && call.arguments.size() == 1) {
        bind_expression(handle_place(function, call.receiver),
                        call.receiver->getType(),
                        call.arguments.front());
        return;
    }
    if (op == Operation::Resume || op == Operation::Destroy || op == Operation::IsFinal ||
        op == Operation::ToPromise) {
        for (const auto& target : resolve(function, call.receiver, ValueKind::Handle)) {
            const auto current = phase(target);
            const auto invalid = Empty | Ended | (op == Operation::Resume ? Final : 0);
            if ((current & invalid) != 0)
                diagnose(
                    SafetyProblem::CoroutineHandle, expression->getExprLoc(), transition(target));
            auto remaining = current & invalid;
            if ((current & Noop) != 0) remaining |= Noop;
            if ((current & ~(invalid | Noop)) == 0) continue;
            if (op == Operation::Destroy) {
                for (const auto& alias : bindings_)
                    if (alias.kind == ValueKind::Promise &&
                        std::ranges::find(alias.frames, target) != alias.frames.end())
                        invalidate(alias.place, expression->getExprLoc());
                set_phase(target, remaining | Ended, expression->getExprLoc());
            } else if (op == Operation::Resume) {
                set_phase(target, remaining | Unspecified, expression->getExprLoc());
            }
        }
        return;
    }
    if (op != Operation::Other || standard_function(call.function, "noop_coroutine")) return;
    if (handle_type(expression->getType()) && expression->isPRValue() &&
        ! standard_function(call.function, "move") && ! standard_function(call.function, "forward"))
        fresh(FrameRef { .origin = expression }, Unspecified, expression->getExprLoc());
    if (call.receiver != nullptr) check_promise(function, call.receiver, location, diagnose);
    if (call.function == nullptr) return;
    for (unsigned index = 0;
         index < std::min<std::size_t>(call.arguments.size(), call.function->getNumParams());
         ++index) {
        const auto type = call.function->getParamDecl(index)->getType();
        if (! type->isReferenceType() && ! type->isPointerType()) continue;
        const auto pointee = type->getPointeeType();
        if (type->isReferenceType())
            check_promise(function, call.arguments[index], location, diagnose);
        if (handle_type(pointee) && ! pointee.isConstQualified())
            bind(handle_place(function, call.arguments[index]),
                 ValueKind::Handle,
                 { FrameRef { .origin = expression } });
    }
}

auto CoroutineFramePath::refine(const clang::FunctionDecl& function,
                                const clang::Expr*         condition,
                                bool                       true_edge) -> bool {
    condition = value_expression(condition);
    if (condition == nullptr) return true;
    if (const auto* unary = llvm::dyn_cast<clang::UnaryOperator>(condition);
        unary != nullptr && unary->getOpcode() == clang::UO_LNot)
        return refine(function, unary->getSubExpr(), ! true_edge);
    const auto call = call_from(*condition);
    const auto op   = operation(call.function);
    if (op != Operation::IsFinal && op != Operation::IsSet) return true;
    const auto values = resolve(function, call.receiver, ValueKind::Handle);
    if (values.empty()) return true;
    Frames possible;
    for (const auto& target : values) {
        const auto current = phase(target);
        auto       phases  = current;
        if (op == Operation::IsFinal) {
            phases =
                current & (true_edge ? Final | Ended | Empty : Suspended | Noop | Ended | Empty);
            if ((current & Unspecified) != 0) phases |= true_edge ? Final : Suspended;
        } else if (true_edge) {
            phases &= ~Empty;
        } else {
            phases = (current & (Empty | Unspecified)) != 0 ? Empty : 0;
        }
        if (phases == 0) continue;
        possible.push_back(target);
        if (values.size() == 1 && phases != current)
            set_phase(target,
                      phases,
                      (current & Ended) != 0 ? transition(target) : condition->getExprLoc());
    }
    if (possible.empty()) return false;
    if (possible.size() != values.size())
        bind(handle_place(function, call.receiver), ValueKind::Handle, std::move(possible));
    return true;
}

auto CoroutineFrames::merge(const CoroutineFrames& incoming) -> bool {
    const auto max_paths = 8uz;
    if (paths_.empty()) paths_.emplace_back();
    const auto empty = CoroutineFramePath {};
    const auto other =
        incoming.paths_.empty() ? std::span(&empty, 1uz) : std::span(incoming.paths_);

    // Keep a reset handle correlated with the path that ended its old frame.
    if (! widened_ && ! incoming.widened_) {
        const auto count = paths_.size();
        for (const auto& path : other)
            if (std::ranges::find(paths_, path) == paths_.end()) paths_.push_back(path);
        if (paths_.size() <= max_paths) return paths_.size() != count;
    }

    bool changed = ! widened_;
    widened_     = true;
    for (const auto& path : std::span(paths_).subspan(1)) changed |= paths_.front().merge(path);
    paths_.resize(1);
    for (const auto& path : other) changed |= paths_.front().merge(path);
    return changed;
}

auto CoroutineFrames::transfer(const clang::FunctionDecl& function,
                               const clang::CFGElement&   element,
                               InvalidatePlace            invalidate,
                               SafetyDiagnostic           diagnose) -> void {
    if (paths_.empty()) paths_.emplace_back();
    for (auto& path : paths_) path.transfer(function, element, invalidate, diagnose);
}

auto CoroutineFrames::refine(const clang::FunctionDecl& function,
                             const clang::Expr*         condition,
                             bool                       true_edge) -> bool {
    if (paths_.empty()) paths_.emplace_back();
    std::erase_if(paths_, [&](auto& path) {
        return ! path.refine(function, condition, true_edge);
    });
    return ! paths_.empty();
}

} // namespace safety_plugin
