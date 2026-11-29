module;

#include <clang/AST/Attr.h>
#include <clang/AST/DeclCXX.h>
#include <clang/AST/ExprCXX.h>
#include <clang/Analysis/Analyses/LifetimeSafety/LifetimeAnnotations.h>
#include <clang/Analysis/CFG.h>
#include <llvm/ADT/SmallBitVector.h>
#include <llvm/ADT/STLFunctionalExtras.h>

module safety;

import std;

#include "borrow.hpp"

namespace safety_plugin
{

auto annotated(const clang::Decl& declaration, llvm::StringRef name) -> bool {
    return llvm::any_of(declaration.specific_attrs<clang::AnnotateAttr>(), [&](const auto* attr) {
        return attr->getAnnotation() == name;
    });
}

auto annotated_type(clang::QualType type, llvm::StringRef name) -> bool {
    if (type.isNull() || type->isDependentType()) return false;
    const auto* record = type->getAsCXXRecordDecl();
    if (record == nullptr) return false;
    for (const auto* declaration : record->redecls())
        if (annotated(*declaration, name)) return true;
    const auto* pattern = record->getTemplateInstantiationPattern();
    if (pattern == nullptr || pattern == record) return false;
    for (const auto* declaration : pattern->redecls())
        if (annotated(*declaration, name)) return true;
    return false;
}

auto is_borrowed(clang::QualType type) -> bool {
    return annotated_type(type, borrowed_annotation);
}

auto borrows_from_caller(const clang::VarDecl& variable) -> bool {
    return llvm::isa<clang::ParmVarDecl>(variable) && is_borrowed(variable.getType());
}

auto is_owner(clang::QualType type) -> bool {
    return annotated_type(type, owner_annotation);
}

struct FunctionEffects {
    bool                 stable_receiver {};
    bool                 borrows_receiver {};
    bool                 consumes_receiver {};
    bool                 preserves_receiver {};
    llvm::SmallBitVector stable_parameters;
    llvm::SmallBitVector borrows_parameters;
    llvm::SmallBitVector consumes_parameters;
    llvm::SmallBitVector preserves_parameters;
};

auto function_effects(const clang::FunctionDecl& function) -> FunctionEffects {
    FunctionEffects effects;
    effects.stable_parameters.resize(function.getNumParams());
    effects.borrows_parameters.resize(function.getNumParams());
    effects.consumes_parameters.resize(function.getNumParams());
    effects.preserves_parameters.resize(function.getNumParams());
    for (const auto* declaration : function.redecls()) {
        effects.stable_receiver |= annotated(*declaration, not_invalidating_annotation);
        effects.consumes_receiver |= annotated(*declaration, consumes_annotation);
        effects.preserves_receiver |= annotated(*declaration, preserves_owner_annotation);
        if (const auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(declaration);
            method != nullptr && method->isImplicitObjectMemberFunction())
            effects.borrows_receiver |=
                clang::lifetimes::implicitObjectParamIsLifetimeBound(method);
        for (unsigned i = 0; i < declaration->getNumParams(); ++i) {
            const auto* parameter = declaration->getParamDecl(i);
            if (annotated(*parameter, not_invalidating_annotation))
                effects.stable_parameters[i] = true;
            if (parameter->hasAttr<clang::LifetimeBoundAttr>())
                effects.borrows_parameters[i] = true;
            if (annotated(*parameter, consumes_annotation)) effects.consumes_parameters[i] = true;
            if (annotated(*parameter, preserves_owner_annotation))
                effects.preserves_parameters[i] = true;
        }
    }
    // Instantiated declarations can have a different parameter list after pack expansion.
    if (const auto* pattern = function.getTemplateInstantiationPattern();
        pattern != nullptr && pattern != &function &&
        pattern->getNumParams() == function.getNumParams()) {
        auto inherited = function_effects(*pattern);
        effects.stable_receiver |= inherited.stable_receiver;
        effects.borrows_receiver |= inherited.borrows_receiver;
        effects.consumes_receiver |= inherited.consumes_receiver;
        effects.preserves_receiver |= inherited.preserves_receiver;
        effects.consumes_receiver |= inherited.consumes_receiver;
        for (unsigned i = 0; i < function.getNumParams(); ++i) {
            if (inherited.stable_parameters[i]) effects.stable_parameters[i] = true;
            if (inherited.borrows_parameters[i]) effects.borrows_parameters[i] = true;
            if (inherited.consumes_parameters[i]) effects.consumes_parameters[i] = true;
            if (inherited.preserves_parameters[i]) effects.preserves_parameters[i] = true;
        }
    }
    return effects;
}

auto local_reference(const clang::Expr* expression) -> const clang::DeclRefExpr* {
    if (expression == nullptr) return nullptr;
    const auto* reference = llvm::dyn_cast<clang::DeclRefExpr>(expression->IgnoreParenImpCasts());
    const auto* variable =
        reference == nullptr ? nullptr : llvm::dyn_cast<clang::VarDecl>(reference->getDecl());
    return variable != nullptr && variable->hasLocalStorage() ? reference : nullptr;
}

auto local_variable(const clang::Expr* expression) -> const clang::VarDecl* {
    const auto* reference = local_reference(expression);
    return reference == nullptr ? nullptr : llvm::cast<clang::VarDecl>(reference->getDecl());
}

using Origin = const clang::ValueDecl*;

auto storage_origin(const clang::FunctionDecl& function, const clang::Expr* expression) -> Origin {
    if (expression == nullptr) return nullptr;
    expression = expression->IgnoreParenImpCasts();
    if (llvm::isa<clang::CXXThisExpr>(expression)) return &function;
    if (const auto* member = llvm::dyn_cast<clang::MemberExpr>(expression))
        return storage_origin(function, member->getBase());
    if (const auto* unary = llvm::dyn_cast<clang::UnaryOperator>(expression);
        unary != nullptr &&
        (unary->getOpcode() == clang::UO_AddrOf || unary->getOpcode() == clang::UO_Deref))
        return storage_origin(function, unary->getSubExpr());
    const auto* variable = local_variable(expression);
    if (variable == nullptr || llvm::isa<clang::ParmVarDecl>(variable)) return variable;
    const auto type = variable->getType();
    if (type->isReferenceType() || (type->isPointerType() && type.isConstQualified())) {
        if (local_variable(variable->getInit()) == variable) return nullptr;
        return storage_origin(function, variable->getInit());
    }
    return type->isPointerType() ? nullptr : variable;
}

struct Call {
    const clang::FunctionDecl*         function {};
    const clang::Expr*                 receiver {};
    llvm::ArrayRef<const clang::Expr*> arguments;
};

auto call_from(const clang::Stmt& statement) -> Call {
    if (const auto* constructor = llvm::dyn_cast<clang::CXXConstructExpr>(&statement))
        return { constructor->getConstructor(),
                 nullptr,
                 { constructor->getArgs(), constructor->getNumArgs() } };

    const auto* call = llvm::dyn_cast<clang::CallExpr>(&statement);
    if (call == nullptr) return {};
    const auto*                        function = call->getDirectCallee();
    llvm::ArrayRef<const clang::Expr*> arguments { call->getArgs(), call->getNumArgs() };
    if (const auto* method = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(function);
        method != nullptr && method->isImplicitObjectMemberFunction()) {
        if (const auto* member = llvm::dyn_cast<clang::CXXMemberCallExpr>(call))
            return { function, member->getImplicitObjectArgument(), arguments };
        if (llvm::isa<clang::CXXOperatorCallExpr>(call) && ! arguments.empty())
            return { function, arguments.front(), arguments.drop_front() };
    }
    return { function, nullptr, arguments };
}

auto value_category_cast(const clang::CallExpr& call) -> bool {
    const auto* callee = call.getDirectCallee();
    return callee != nullptr && call.getNumArgs() == 1 &&
           (call.isCallToStdMove() ||
            (callee->getIdentifier() != nullptr && callee->getName() == "forward" &&
             callee->isInStdNamespace()));
}

auto explicit_move(const clang::CallExpr& call) -> bool {
    return call.getNumArgs() == 1 && call.isCallToStdMove();
}

auto writable_rvalue_reference(clang::QualType type) -> bool {
    return type->isRValueReferenceType() && ! type->getPointeeType().isConstQualified();
}

auto collect_preserved_moves(const clang::Expr*                          expression,
                             std::unordered_set<const clang::CallExpr*>& moves) -> void {
    if (expression == nullptr) return;
    expression = expression->IgnoreParens();
    if (const auto* cast = llvm::dyn_cast<clang::CastExpr>(expression);
        cast != nullptr && cast->getCastKind() == clang::CK_NoOp) {
        collect_preserved_moves(cast->getSubExpr(), moves);
    } else if (const auto* call = llvm::dyn_cast<clang::CallExpr>(expression);
               call != nullptr && value_category_cast(*call)) {
        if (explicit_move(*call)) moves.insert(call);
        collect_preserved_moves(call->getArg(0), moves);
    } else if (const auto* binary = llvm::dyn_cast<clang::BinaryOperator>(expression);
               binary != nullptr && binary->getOpcode() == clang::BO_Comma) {
        collect_preserved_moves(binary->getRHS(), moves);
    } else if (const auto* conditional = llvm::dyn_cast<clang::ConditionalOperator>(expression);
               conditional != nullptr && conditional->isGLValue()) {
        collect_preserved_moves(conditional->getTrueExpr(), moves);
        collect_preserved_moves(conditional->getFalseExpr(), moves);
    }
}

auto owner_operand(const clang::Expr* expression) -> const clang::Expr* {
    if (expression == nullptr) return nullptr;
    expression = expression->IgnoreParens();
    if (const auto* cast = llvm::dyn_cast<clang::CastExpr>(expression))
        return cast->getCastKind() == clang::CK_NoOp ? owner_operand(cast->getSubExpr()) : nullptr;
    if (const auto* call = llvm::dyn_cast<clang::CallExpr>(expression);
        call != nullptr && value_category_cast(*call))
        return owner_operand(call->getArg(0));
    if (const auto* binary = llvm::dyn_cast<clang::BinaryOperator>(expression);
        binary != nullptr && binary->getOpcode() == clang::BO_Comma)
        return owner_operand(binary->getRHS());
    return expression;
}

auto call_storage_origin(const clang::FunctionDecl& function, const clang::Expr* expression)
    -> Origin {
    const auto* operand = owner_operand(expression);
    return storage_origin(function, operand == nullptr ? expression : operand);
}

auto assignment_operands(const Call& call) -> std::pair<const clang::Expr*, const clang::Expr*> {
    const auto* method = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(call.function);
    if (method == nullptr || method->getOverloadedOperator() != clang::OO_Equal) return {};
    if (call.receiver != nullptr && call.arguments.size() == 1)
        return { call.receiver, call.arguments.front() };
    if (method->isExplicitObjectMemberFunction() && call.arguments.size() == 2)
        return { call.arguments[0], call.arguments[1] };
    return {};
}

struct MovedOwner {
    Origin                owner;
    clang::SourceLocation location;
    bool                  possible {};
};

using OwnerState = std::vector<MovedOwner>;

auto moved_owner(OwnerState& state, Origin owner) {
    return std::ranges::find(state, owner, &MovedOwner::owner);
}

auto merge_owners(OwnerState& state, const OwnerState& incoming) -> bool {
    auto changed = false;
    for (auto& moved : state) {
        if (moved.possible) continue;
        const auto other = std::ranges::find(incoming, moved.owner, &MovedOwner::owner);
        if (other == incoming.end() || other->possible) {
            moved.possible = true;
            changed        = true;
        }
    }
    for (const auto& moved : incoming) {
        if (moved_owner(state, moved.owner) != state.end()) continue;
        state.push_back({ moved.owner, moved.location, true });
        changed = true;
    }
    return changed;
}

struct Borrow {
    const clang::VarDecl* view;
    Origin                owner;
    clang::SourceLocation invalidation;
    bool                  diagnosed_at_move {};
};

using BorrowState = std::vector<Borrow>;
using LiveViews   = std::unordered_set<const clang::VarDecl*>;

struct FunctionState {
    BorrowState borrows;
    OwnerState  owners;
};

auto merge_borrows(BorrowState& state, const BorrowState& incoming) -> bool {
    const auto size = state.size();
    for (const auto& borrow : incoming) {
        if (std::ranges::none_of(state, [&](const Borrow& existing) {
                return existing.view == borrow.view && existing.owner == borrow.owner &&
                       existing.invalidation.isValid() == borrow.invalidation.isValid() &&
                       existing.diagnosed_at_move == borrow.diagnosed_at_move;
            }))
            state.push_back(borrow);
    }
    return state.size() != size;
}

auto borrow_value(const clang::Expr* expression) -> const clang::Expr* {
    if (expression == nullptr) return nullptr;
    expression = expression->IgnoreParenImpCasts();
    if (const auto* cleanup = llvm::dyn_cast<clang::ExprWithCleanups>(expression))
        return borrow_value(cleanup->getSubExpr());
    if (const auto* temporary = llvm::dyn_cast<clang::MaterializeTemporaryExpr>(expression))
        return borrow_value(temporary->getSubExpr());
    if (const auto* temporary = llvm::dyn_cast<clang::CXXBindTemporaryExpr>(expression))
        return borrow_value(temporary->getSubExpr());
    if (const auto* copy = llvm::dyn_cast<clang::CXXConstructExpr>(expression);
        copy != nullptr && copy->getConstructor()->isCopyOrMoveConstructor())
        return borrow_value(copy->getArg(0));
    return expression;
}

class FunctionAnalysis {
    const clang::FunctionDecl&                                      function_;
    std::unordered_map<const clang::FunctionDecl*, FunctionEffects> effects_;
    std::unordered_set<Origin>                                      stable_;
    std::unordered_set<Origin>                                      consumed_on_return_;
    std::unordered_set<Origin>                                      preserved_;
    std::unordered_set<const clang::CallExpr*>                      preserved_moves_;
    std::unordered_map<const clang::Stmt*, LiveViews>               live_at_move_;
    llvm::function_ref<void(SafetyProblem, clang::SourceLocation, clang::SourceLocation)> diagnose_;
    bool reporting_ {};

    auto diagnose(SafetyProblem         problem,
                  clang::SourceLocation location,
                  clang::SourceLocation related) -> void {
        if (reporting_) diagnose_(problem, location, related);
    }

    auto effects(const clang::FunctionDecl& function) -> const FunctionEffects& {
        auto [entry, inserted] = effects_.try_emplace(&function);
        if (inserted) entry->second = function_effects(function);
        return entry->second;
    }

    auto origins(const BorrowState&    state,
                 const clang::Expr*    expression,
                 const clang::VarDecl* binding = nullptr) -> BorrowState {
        const auto* value = borrow_value(expression);
        BorrowState result;
        if (const auto* source = local_variable(value)) {
            for (const auto& borrow : state)
                if (borrow.view == source)
                    result.push_back(
                        { binding, borrow.owner, borrow.invalidation, borrow.diagnosed_at_move });
        } else if (value != nullptr && value->isPRValue() && is_borrowed(value->getType())) {
            const auto call = call_from(*value);
            if (call.function == nullptr) return result;
            auto add = [&](const clang::Expr* source) {
                auto nested = origins(state, source, binding);
                if (! nested.empty()) {
                    merge_borrows(result, nested);
                    return;
                }
                const auto* origin = call_storage_origin(function_, source);
                if (origin == nullptr) return;
                const auto size = result.size();
                for (const auto& borrow : state)
                    if (borrow.view == origin)
                        result.push_back({ binding,
                                           borrow.owner,
                                           borrow.invalidation,
                                           borrow.diagnosed_at_move });
                if (result.size() == size) result.push_back({ binding, origin, {} });
            };
            const auto& summary = effects(*call.function);
            if (summary.borrows_receiver) add(call.receiver);
            for (unsigned i = 0;
                 i < std::min<std::size_t>(call.arguments.size(), call.function->getNumParams());
                 ++i)
                if (summary.borrows_parameters[i]) add(call.arguments[i]);
        }
        return result;
    }

    auto bind(BorrowState& state, const clang::VarDecl& variable, const clang::Expr* expression)
        -> void {
        if (! variable.hasLocalStorage() || ! is_borrowed(variable.getType())) return;
        auto binding = origins(state, expression, &variable);
        std::erase_if(state, [&](const Borrow& borrow) {
            return borrow.view == &variable;
        });
        merge_borrows(state, binding);
    }

    auto invalidate(BorrowState&          state,
                    Origin                origin,
                    clang::SourceLocation location,
                    const LiveViews*      live = nullptr) -> void {
        if (origin == nullptr) return;
        if (stable_.contains(origin))
            diagnose(SafetyProblem::BorrowContract, location, origin->getLocation());
        for (auto& borrow : state) {
            if (borrow.owner == origin && borrow.invalidation.isInvalid()) {
                borrow.invalidation = location;
                if (live != nullptr && live->contains(borrow.view)) {
                    borrow.diagnosed_at_move = true;
                    diagnose(SafetyProblem::MoveWithBorrow, location, borrow.view->getLocation());
                }
            }
        }
    }

    auto apply_call(BorrowState& state, const clang::Stmt& statement, const Call& call) -> void {
        if (call.function == nullptr) return;
        const auto& summary = effects(*call.function);
        if (const auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(call.function);
            call.receiver != nullptr && ! method->isConst() && ! summary.stable_receiver)
            invalidate(
                state, call_storage_origin(function_, call.receiver), statement.getBeginLoc());

        for (unsigned i = 0;
             i < std::min<std::size_t>(call.arguments.size(), call.function->getNumParams());
             ++i) {
            auto target = call.function->getParamDecl(i)->getType()->getPointeeType();
            if (! target.isNull() && ! target.isConstQualified() && ! summary.stable_parameters[i])
                invalidate(state,
                           call_storage_origin(function_, call.arguments[i]),
                           statement.getBeginLoc());
        }
    }

    auto owner_origin(const clang::Expr* expression) const -> Origin {
        expression = owner_operand(expression);
        if (expression == nullptr) return nullptr;
        if (const auto* unary = llvm::dyn_cast<clang::UnaryOperator>(expression);
            unary != nullptr && unary->getOpcode() == clang::UO_Deref &&
            llvm::isa<clang::CXXThisExpr>(unary->getSubExpr()->IgnoreParenImpCasts()))
            expression = unary->getSubExpr()->IgnoreParenImpCasts();
        if (llvm::isa<clang::CXXThisExpr>(expression))
            return consumed_on_return_.contains(&function_) || preserved_.contains(&function_)
                       ? &function_
                       : nullptr;
        const auto* variable = local_variable(expression);
        if (variable == nullptr || variable->getDeclContext() != &function_) return nullptr;
        if (consumed_on_return_.contains(variable) || preserved_.contains(variable))
            return variable;
        const auto type = variable->getType();
        if (! type->isReferenceType()) return is_owner(type) ? variable : nullptr;
        const auto* initializer = owner_operand(variable->getInit());
        return local_variable(initializer) == variable ? nullptr : owner_origin(initializer);
    }

    auto move_owner(FunctionState& state, Origin owner, const clang::Stmt& statement, bool possible)
        -> void {
        if (owner == nullptr) return;
        const auto location = statement.getBeginLoc();
        const auto entry    = moved_owner(state.owners, owner);
        if (entry != state.owners.end() && ! entry->possible) return;
        if (preserved_.contains(owner))
            diagnose(SafetyProblem::PreserveOwnerContract, location, owner->getLocation());
        if (entry == state.owners.end())
            state.owners.push_back({ owner, location, possible });
        else if (! possible)
            *entry = { owner, location, false };
        const auto live = live_at_move_.find(&statement);
        invalidate(
            state.borrows, owner, location, live == live_at_move_.end() ? nullptr : &live->second);
    }

    auto move_from(FunctionState&     state,
                   const clang::Expr* source,
                   const clang::Stmt& statement,
                   bool               possible,
                   Origin             destination = nullptr) -> void {
        source = owner_operand(source);
        if (source == nullptr) return;
        if (const auto* conditional = llvm::dyn_cast<clang::ConditionalOperator>(source);
            conditional != nullptr && conditional->isGLValue()) {
            const auto* first = owner_origin(conditional->getTrueExpr());
            if (first != nullptr && first == owner_origin(conditional->getFalseExpr())) {
                if (first != destination) move_owner(state, first, statement, possible);
            } else {
                move_from(state, conditional->getTrueExpr(), statement, true, destination);
                move_from(state, conditional->getFalseExpr(), statement, true, destination);
            }
            return;
        }
        const auto* origin = owner_origin(source);
        if (origin != destination) move_owner(state, origin, statement, possible);
    }

    auto apply_ownership(FunctionState& state, const clang::Stmt& statement, const Call& call)
        -> void {
        if (call.function == nullptr) {
            const auto* invocation = llvm::dyn_cast<clang::CallExpr>(&statement);
            if (invocation == nullptr) return;
            const auto  type = invocation->getCallee()->getType()->getPointeeType();
            const auto* signature =
                type.isNull() ? nullptr : type->getAs<clang::FunctionProtoType>();
            if (signature == nullptr) return;
            for (unsigned i = 0; i < std::min(signature->getNumParams(), invocation->getNumArgs());
                 ++i) {
                if (writable_rvalue_reference(signature->getParamType(i)))
                    move_from(state, invocation->getArg(i), statement, false);
            }
            return;
        }
        if (const auto* ctor = llvm::dyn_cast<clang::CXXConstructorDecl>(call.function);
            ctor != nullptr && ctor->isMoveConstructor() && ! call.arguments.empty() &&
            is_owner(ctor->getFunctionObjectParameterType())) {
            move_from(state, call.arguments.front(), statement, false);
            return;
        }

        const auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(call.function);
        if (method != nullptr &&
            (method->isMoveAssignmentOperator() || method->isCopyAssignmentOperator())) {
            const auto [lhs, rhs] = assignment_operands(call);
            const auto* target    = owner_origin(lhs);
            if (method->isMoveAssignmentOperator() &&
                is_owner(method->getFunctionObjectParameterType()))
                move_from(state, rhs, statement, false, target);
            if (target != nullptr)
                std::erase_if(state.owners, [&](const MovedOwner& moved) {
                    return moved.owner == target;
                });
            return;
        }

        const auto& summary = effects(*call.function);
        if (method != nullptr && ! method->isConst() &&
            (summary.consumes_receiver ||
             (method->getRefQualifier() == clang::RQ_RValue && ! summary.preserves_receiver))) {
            move_from(state, call.receiver, statement, false);
        }
        for (unsigned i = 0;
             i < std::min<std::size_t>(call.arguments.size(), call.function->getNumParams());
             ++i) {
            const auto type = call.function->getParamDecl(i)->getType();
            if (summary.consumes_parameters[i] ||
                (writable_rvalue_reference(type) && ! summary.preserves_parameters[i]))
                move_from(state, call.arguments[i], statement, false);
        }
    }

    auto record_preserved_moves(const clang::Stmt& statement) -> void {
        const auto call = call_from(statement);
        if (call.function == nullptr) return;
        const auto& summary = effects(*call.function);
        if (summary.preserves_receiver) collect_preserved_moves(call.receiver, preserved_moves_);
        for (unsigned i = 0;
             i < std::min<std::size_t>(call.arguments.size(), call.function->getNumParams());
             ++i) {
            if (summary.preserves_parameters[i] &&
                writable_rvalue_reference(call.function->getParamDecl(i)->getType()))
                collect_preserved_moves(call.arguments[i], preserved_moves_);
        }
    }

    static auto assignment(const clang::Stmt& statement)
        -> std::pair<const clang::DeclRefExpr*, const clang::Expr*> {
        if (llvm::isa<clang::CallExpr>(statement)) {
            const auto [lhs, rhs] = assignment_operands(call_from(statement));
            return { local_reference(lhs), rhs };
        }
        if (const auto* binary = llvm::dyn_cast<clang::BinaryOperator>(&statement);
            binary != nullptr && binary->getOpcode() == clang::BO_Assign)
            return { local_reference(binary->getLHS()), binary->getRHS() };
        return {};
    }

    static auto write_only_assignment(const clang::Stmt&        statement,
                                      const clang::DeclRefExpr& target) -> bool {
        if (! is_owner(target.getType())) return true;
        const auto* method =
            llvm::dyn_cast_or_null<clang::CXXMethodDecl>(call_from(statement).function);
        return method != nullptr &&
               (method->isCopyAssignmentOperator() || method->isMoveAssignmentOperator());
    }

    auto check_use(FunctionState& state, Origin origin, clang::SourceLocation location) -> void {
        if (origin == nullptr) return;
        const auto moved = moved_owner(state.owners, origin);
        if (moved != state.owners.end())
            diagnose(moved->possible ? SafetyProblem::PossiblyMovedOwner
                                     : SafetyProblem::MovedOwner,
                     location,
                     moved->location);
    }

    auto check_return(FunctionState& state, clang::SourceLocation location) -> void {
        for (auto owner : consumed_on_return_) {
            const auto moved = moved_owner(state.owners, owner);
            if (moved == state.owners.end() || moved->possible)
                diagnose(SafetyProblem::ConsumeContract, location, owner->getLocation());
        }
    }

    auto transfer(FunctionState&                                       state,
                  const clang::CFGElement&                             element,
                  const std::unordered_set<const clang::DeclRefExpr*>& writes,
                  bool                                                 uses_owner) -> void {
        if (const auto end = element.getAs<clang::CFGLifetimeEnds>()) {
            const auto* variable = end->getVarDecl();
            if (! variable->getType()->isReferenceType() &&
                ! variable->getType()->isPointerType() && ! borrows_from_caller(*variable)) {
                const auto* trigger = end->getTriggerStmt();
                auto location = trigger == nullptr ? variable->getLocation() : trigger->getEndLoc();
                invalidate(state.borrows, variable, location);
            }
            std::erase_if(state.borrows, [&](const Borrow& borrow) {
                return borrow.view == variable;
            });
            if (! consumed_on_return_.contains(variable))
                std::erase_if(state.owners, [&](const MovedOwner& moved) {
                    return moved.owner == variable;
                });
            return;
        }

        const auto cfg_statement = element.getAs<clang::CFGStmt>();
        if (! cfg_statement) return;
        const auto& statement       = *cfg_statement->getStmt();
        const auto* call_expression = llvm::dyn_cast<clang::CallExpr>(&statement);
        if (call_expression != nullptr && value_category_cast(*call_expression)) {
            if (uses_owner && explicit_move(*call_expression) &&
                ! preserved_moves_.contains(call_expression))
                move_from(state, call_expression->getArg(0), statement, false);
            return;
        }
        const auto call = call_from(statement);
        if (uses_owner) apply_ownership(state, statement, call);
        apply_call(state.borrows, statement, call);

        if (const auto* declarations = llvm::dyn_cast<clang::DeclStmt>(&statement)) {
            for (const auto* declaration : declarations->decls())
                if (const auto* variable = llvm::dyn_cast<clang::VarDecl>(declaration))
                    bind(state.borrows, *variable, variable->getInit());
        } else if (auto [target, value] = assignment(statement); target != nullptr) {
            bind(state.borrows, *llvm::cast<clang::VarDecl>(target->getDecl()), value);
        } else if (const auto* use = llvm::dyn_cast<clang::DeclRefExpr>(&statement);
                   use != nullptr && ! writes.contains(use)) {
            if (reporting_ && uses_owner) check_use(state, owner_origin(use), use->getLocation());
            for (const auto& borrow : state.borrows)
                if (borrow.view == use->getDecl() && borrow.invalidation.isValid() &&
                    ! borrow.diagnosed_at_move) {
                    diagnose(
                        SafetyProblem::InvalidatedBorrow, use->getLocation(), borrow.invalidation);
                    break;
                }
        } else if (const auto* ret = llvm::dyn_cast<clang::ReturnStmt>(&statement)) {
            if (reporting_) check_return(state, ret->getReturnLoc());
            if (ret->getRetValue() != nullptr && is_borrowed(ret->getRetValue()->getType()))
                for (const auto& borrow : origins(state.borrows, ret->getRetValue()))
                    if (const auto* owner = llvm::dyn_cast<clang::VarDecl>(borrow.owner);
                        owner != nullptr && ! owner->getType()->isReferenceType() &&
                        ! owner->getType()->isPointerType() && ! borrows_from_caller(*owner))
                        diagnose(SafetyProblem::EscapingBorrow,
                                 ret->getReturnLoc(),
                                 owner->getLocation());
        } else if (const auto* deletion = llvm::dyn_cast<clang::CXXDeleteExpr>(&statement)) {
            invalidate(state.borrows,
                       storage_origin(function_, deletion->getArgument()),
                       statement.getBeginLoc());
        }
    }

    auto track_live_views(const clang::CFG&                                    cfg,
                          const std::unordered_set<const clang::DeclRefExpr*>& writes) -> void {
        auto step = [&](LiveViews& live, const clang::CFGElement& element) {
            const auto statement = element.getAs<clang::CFGStmt>();
            if (const auto end = element.getAs<clang::CFGLifetimeEnds>()) {
                live.erase(end->getVarDecl());
            } else if (statement) {
                const auto* node = statement->getStmt();
                if (const auto* decls = llvm::dyn_cast<clang::DeclStmt>(node)) {
                    for (const auto* decl : decls->decls())
                        if (const auto* variable = llvm::dyn_cast<clang::VarDecl>(decl))
                            live.erase(variable);
                } else if (const auto [target, value] = assignment(*node); target != nullptr) {
                    live.erase(llvm::cast<clang::VarDecl>(target->getDecl()));
                } else if (const auto* use = llvm::dyn_cast<clang::DeclRefExpr>(node);
                           use != nullptr && ! writes.contains(use)) {
                    if (const auto* view = local_variable(use);
                        view != nullptr && is_borrowed(view->getType()))
                        live.insert(view);
                }
            }
        };
        std::vector<LiveViews> inputs(cfg.getNumBlockIDs());
        auto                   live_out = [&](const clang::CFGBlock& block) {
            LiveViews live;
            for (const auto& edge : block.succs()) {
                if (const auto* successor = edge.getReachableBlock()) {
                    const auto& source = inputs[successor->getBlockID()];
                    live.insert(source.begin(), source.end());
                }
            }
            return live;
        };

        std::vector<const clang::CFGBlock*> worklist(cfg.begin(), cfg.end());
        while (! worklist.empty()) {
            const auto* block = worklist.back();
            worklist.pop_back();
            auto live = live_out(*block);
            for (const auto& element : llvm::reverse(*block)) step(live, element);
            auto& input = inputs[block->getBlockID()];
            if (live == input) continue;
            input = std::move(live);
            for (const auto& edge : block->preds())
                if (const auto* predecessor = edge.getReachableBlock())
                    worklist.push_back(predecessor);
        }

        for (const auto* block : cfg) {
            auto live = live_out(*block);
            for (const auto& element : llvm::reverse(*block)) {
                if (const auto statement = element.getAs<clang::CFGStmt>();
                    statement && ! live.empty() &&
                    llvm::isa<clang::CallExpr, clang::CXXConstructExpr>(statement->getStmt()))
                    live_at_move_.try_emplace(statement->getStmt(), live);
                step(live, element);
            }
        }
    }

    static auto falls_through(const clang::CFGBlock& block, const clang::CFGBlock& exit) -> bool {
        if (block.hasNoReturnElement() ||
            std::ranges::none_of(block.succs(), [&](const auto& edge) {
                return edge.getReachableBlock() == &exit;
            }))
            return false;
        return std::ranges::none_of(block, [](const auto& element) {
            const auto statement = element.template getAs<clang::CFGStmt>();
            return statement &&
                   llvm::isa<clang::ReturnStmt, clang::CXXThrowExpr>(statement->getStmt());
        });
    }

public:
    FunctionAnalysis(
        const clang::FunctionDecl& function,
        llvm::function_ref<void(SafetyProblem, clang::SourceLocation, clang::SourceLocation)>
            diagnose)
        : function_(function), diagnose_(diagnose) {}

    auto run(bool creates_borrow, bool uses_owner) -> void {
        const auto& summary = effects(function_);
        if (summary.stable_receiver) stable_.insert(&function_);
        if (summary.consumes_receiver) consumed_on_return_.insert(&function_);
        if (summary.preserves_receiver) preserved_.insert(&function_);
        for (unsigned i = 0; i < function_.getNumParams(); ++i) {
            if (summary.stable_parameters[i]) stable_.insert(function_.getParamDecl(i));
            if (summary.consumes_parameters[i])
                consumed_on_return_.insert(function_.getParamDecl(i));
            if (summary.preserves_parameters[i]) preserved_.insert(function_.getParamDecl(i));
        }
        uses_owner |= ! consumed_on_return_.empty() || ! preserved_.empty();
        if (! uses_owner && ! creates_borrow && stable_.empty()) return;

        clang::CFG::BuildOptions options;
        options.setAlwaysAdd(clang::Stmt::DeclRefExprClass);
        options.AddLifetime     = true;
        options.AddInitializers = uses_owner;
        auto cfg                = clang::CFG::buildCFG(
            &function_, function_.getBody(), &function_.getASTContext(), options);
        if (! cfg) return;

        std::unordered_set<const clang::DeclRefExpr*> writes;
        for (const auto* block : *cfg)
            for (const auto& element : *block)
                if (auto statement = element.getAs<clang::CFGStmt>()) {
                    if (uses_owner) record_preserved_moves(*statement->getStmt());
                    if (const auto* target = assignment(*statement->getStmt()).first;
                        target != nullptr && write_only_assignment(*statement->getStmt(), *target))
                        writes.insert(target);
                }
        if (uses_owner && creates_borrow) track_live_views(*cfg, writes);

        std::vector<std::optional<FunctionState>> inputs(cfg->getNumBlockIDs());
        std::vector<const clang::CFGBlock*>       worklist { &cfg->getEntry() };
        auto& entry = inputs[cfg->getEntry().getBlockID()].emplace();
        for (const auto* parameter : function_.parameters())
            if (borrows_from_caller(*parameter))
                entry.borrows.push_back({ parameter, parameter, {} });
        auto run_block = [&](const clang::CFGBlock& block) {
            auto state = *inputs[block.getBlockID()];
            for (const auto& element : block) transfer(state, element, writes, uses_owner);
            return state;
        };
        while (! worklist.empty()) {
            const auto* block = worklist.back();
            worklist.pop_back();
            auto state = run_block(*block);
            for (const auto& adjacent : block->succs()) {
                const auto* successor = adjacent.getReachableBlock();
                if (successor == nullptr) continue;
                auto& input = inputs[successor->getBlockID()];
                if (! input) {
                    input = state;
                    worklist.push_back(successor);
                } else {
                    const auto borrows_changed = merge_borrows(input->borrows, state.borrows);
                    const auto owners_changed  = merge_owners(input->owners, state.owners);
                    if (borrows_changed || owners_changed) worklist.push_back(successor);
                }
            }
        }

        reporting_ = true;
        for (const auto* block : *cfg) {
            if (! inputs[block->getBlockID()]) continue;
            auto state = run_block(*block);
            if (! consumed_on_return_.empty() && falls_through(*block, cfg->getExit()))
                check_return(state, function_.getBody()->getEndLoc());
        }
    }
};

auto validate_owner_contract(
    const clang::FunctionDecl& function,
    llvm::function_ref<void(clang::SourceLocation, llvm::StringRef, clang::SourceLocation)>
        diagnose) -> void {
    const auto& first      = *function.getCanonicalDecl();
    const auto* method     = llvm::dyn_cast<clang::CXXMethodDecl>(&function);
    const auto  is_virtual = method != nullptr && method->isVirtual();
    const auto  validate   = [&](const clang::Decl& current,
                                 const clang::Decl& original,
                                 bool               move_source = false) {
        for (const auto* attribute : { consumes_annotation, preserves_owner_annotation }) {
            if (! annotated(current, attribute)) continue;
            if (is_virtual)
                diagnose(current.getLocation(),
                         std::format("safety: '{}' cannot apply to virtual functions", attribute),
                         {});
            else if (! annotated(original, attribute))
                diagnose(
                    current.getLocation(),
                    std::format("safety: '{}' must appear on the first declaration", attribute),
                    original.getLocation());
        }
        const bool consumes =
            annotated(current, consumes_annotation) || annotated(original, consumes_annotation);
        const bool preserves = annotated(current, preserves_owner_annotation);
        if (consumes && (annotated(current, not_invalidating_annotation) ||
                         annotated(original, not_invalidating_annotation)))
            diagnose(current.getLocation(),
                     "safety: 'safety::consumes' conflicts with 'safety::not_invalidating'",
                     {});
        if (preserves && consumes)
            diagnose(current.getLocation(),
                     "safety: 'safety::preserves_owner' conflicts with 'safety::consumes'",
                     {});
        if (preserves && move_source)
            diagnose(current.getLocation(),
                     "safety: 'safety::preserves_owner' cannot apply to the source of a move "
                     "constructor or move assignment",
                     {});
    };
    validate(function, first);
    const auto* constructor = llvm::dyn_cast<clang::CXXConstructorDecl>(&function);
    const bool  moves =
        method != nullptr && ((constructor != nullptr && constructor->isMoveConstructor()) ||
                              method->isMoveAssignmentOperator());
    for (unsigned i = 0; i < function.getNumParams(); ++i) {
        const bool move_source = moves && i == (method->isExplicitObjectMemberFunction() ? 1 : 0);
        validate(*function.getParamDecl(i), *first.getParamDecl(i), move_source);
    }
}

auto check_function_effects(
    const clang::FunctionDecl& function,
    bool                       creates_borrow,
    bool                       uses_owner,
    llvm::function_ref<void(SafetyProblem, clang::SourceLocation, clang::SourceLocation)> diagnose)
    -> void {
    FunctionAnalysis(function, diagnose).run(creates_borrow, uses_owner);
}

} // namespace safety_plugin
