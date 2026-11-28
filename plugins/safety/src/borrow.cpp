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

auto is_borrowed(clang::QualType type) -> bool {
    if (type.isNull() || type->isDependentType()) return false;
    const auto* record = type->getAsCXXRecordDecl();
    if (record == nullptr) return false;
    for (const auto* declaration : record->redecls())
        if (annotated(*declaration, borrowed_annotation)) return true;
    const auto* pattern = record->getTemplateInstantiationPattern();
    return pattern != nullptr && pattern != record && annotated(*pattern, borrowed_annotation);
}

struct FunctionEffects {
    bool                 stable_receiver {};
    bool                 borrows_receiver {};
    llvm::SmallBitVector stable_parameters;
    llvm::SmallBitVector borrows_parameters;
};

auto function_effects(const clang::FunctionDecl& function) -> FunctionEffects {
    FunctionEffects effects;
    effects.stable_parameters.resize(function.getNumParams());
    effects.borrows_parameters.resize(function.getNumParams());
    for (const auto* declaration : function.redecls()) {
        effects.stable_receiver |= annotated(*declaration, not_invalidating_annotation);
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
        }
    }
    // Instantiated declarations can have a different parameter list after pack expansion.
    if (const auto* pattern = function.getTemplateInstantiationPattern();
        pattern != nullptr && pattern != &function &&
        pattern->getNumParams() == function.getNumParams()) {
        auto inherited = function_effects(*pattern);
        effects.stable_receiver |= inherited.stable_receiver;
        effects.borrows_receiver |= inherited.borrows_receiver;
        for (unsigned i = 0; i < function.getNumParams(); ++i) {
            if (inherited.stable_parameters[i]) effects.stable_parameters[i] = true;
            if (inherited.borrows_parameters[i]) effects.borrows_parameters[i] = true;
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

struct Borrow {
    const clang::VarDecl* view;
    Origin                owner;
    clang::SourceLocation invalidation;
};

using BorrowState = std::vector<Borrow>;

auto merge_borrows(BorrowState& state, const BorrowState& incoming) -> bool {
    const auto size = state.size();
    for (const auto& borrow : incoming) {
        if (std::ranges::none_of(state, [&](const Borrow& existing) {
                return existing.view == borrow.view && existing.owner == borrow.owner &&
                       existing.invalidation.isValid() == borrow.invalidation.isValid();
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

class BorrowAnalysis {
    const clang::FunctionDecl&                                                            function_;
    std::unordered_map<const clang::FunctionDecl*, FunctionEffects>                       effects_;
    std::unordered_set<Origin>                                                            stable_;
    llvm::function_ref<void(BorrowProblem, clang::SourceLocation, clang::SourceLocation)> diagnose_;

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
                    result.push_back({ binding, borrow.owner, borrow.invalidation });
        } else if (value != nullptr && value->isPRValue() && is_borrowed(value->getType())) {
            const auto call = call_from(*value);
            if (call.function == nullptr) return result;
            auto add = [&](const clang::Expr* source) {
                const auto* origin = storage_origin(function_, source);
                if (origin == nullptr) return;
                const auto size = result.size();
                for (const auto& borrow : state)
                    if (borrow.view == origin)
                        result.push_back({ binding, borrow.owner, borrow.invalidation });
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

    auto invalidate(BorrowState& state, Origin origin, clang::SourceLocation location) -> void {
        if (origin == nullptr) return;
        if (stable_.contains(origin))
            diagnose_(BorrowProblem::Contract, location, origin->getLocation());
        for (auto& borrow : state)
            if (borrow.owner == origin && borrow.invalidation.isInvalid())
                borrow.invalidation = location;
    }

    auto apply_call(BorrowState& state, const clang::Stmt& statement, const Call& call) -> void {
        if (call.function == nullptr) return;
        const auto& summary = effects(*call.function);
        if (const auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(call.function);
            call.receiver != nullptr && ! method->isConst() && ! summary.stable_receiver)
            invalidate(state, storage_origin(function_, call.receiver), statement.getBeginLoc());

        for (unsigned i = 0;
             i < std::min<std::size_t>(call.arguments.size(), call.function->getNumParams());
             ++i) {
            auto target = call.function->getParamDecl(i)->getType()->getPointeeType();
            if (! target.isNull() && ! target.isConstQualified() && ! summary.stable_parameters[i])
                invalidate(
                    state, storage_origin(function_, call.arguments[i]), statement.getBeginLoc());
        }
    }

    static auto assignment(const clang::Stmt& statement)
        -> std::pair<const clang::DeclRefExpr*, const clang::Expr*> {
        if (const auto* call = llvm::dyn_cast<clang::CXXOperatorCallExpr>(&statement);
            call != nullptr && call->getOperator() == clang::OO_Equal && call->getNumArgs() == 2)
            return { local_reference(call->getArg(0)), call->getArg(1) };
        if (const auto* binary = llvm::dyn_cast<clang::BinaryOperator>(&statement);
            binary != nullptr && binary->getOpcode() == clang::BO_Assign)
            return { local_reference(binary->getLHS()), binary->getRHS() };
        return {};
    }

    auto transfer(BorrowState&                                         state,
                  const clang::CFGElement&                             element,
                  const std::unordered_set<const clang::DeclRefExpr*>& writes) -> void {
        if (const auto end = element.getAs<clang::CFGLifetimeEnds>()) {
            const auto* variable = end->getVarDecl();
            if (! variable->getType()->isReferenceType() &&
                ! variable->getType()->isPointerType()) {
                const auto* trigger = end->getTriggerStmt();
                auto location = trigger == nullptr ? variable->getLocation() : trigger->getEndLoc();
                invalidate(state, variable, location);
            }
            std::erase_if(state, [&](const Borrow& borrow) {
                return borrow.view == variable;
            });
            return;
        }

        const auto cfg_statement = element.getAs<clang::CFGStmt>();
        if (! cfg_statement) return;
        const auto& statement = *cfg_statement->getStmt();
        apply_call(state, statement, call_from(statement));

        if (const auto* declarations = llvm::dyn_cast<clang::DeclStmt>(&statement)) {
            for (const auto* declaration : declarations->decls())
                if (const auto* variable = llvm::dyn_cast<clang::VarDecl>(declaration))
                    bind(state, *variable, variable->getInit());
        } else if (auto [target, value] = assignment(statement); target != nullptr) {
            bind(state, *llvm::cast<clang::VarDecl>(target->getDecl()), value);
        } else if (const auto* use = llvm::dyn_cast<clang::DeclRefExpr>(&statement);
                   use != nullptr && ! writes.contains(use)) {
            for (const auto& borrow : state)
                if (borrow.view == use->getDecl() && borrow.invalidation.isValid()) {
                    diagnose_(BorrowProblem::Invalidated, use->getLocation(), borrow.invalidation);
                    break;
                }
        } else if (const auto* ret = llvm::dyn_cast<clang::ReturnStmt>(&statement);
                   ret != nullptr && ret->getRetValue() != nullptr &&
                   is_borrowed(ret->getRetValue()->getType())) {
            for (const auto& borrow : origins(state, ret->getRetValue()))
                if (const auto* owner = llvm::dyn_cast<clang::VarDecl>(borrow.owner);
                    owner != nullptr && ! owner->getType()->isReferenceType() &&
                    ! owner->getType()->isPointerType())
                    diagnose_(BorrowProblem::Escaping, ret->getReturnLoc(), owner->getLocation());
        } else if (const auto* deletion = llvm::dyn_cast<clang::CXXDeleteExpr>(&statement)) {
            invalidate(
                state, storage_origin(function_, deletion->getArgument()), deletion->getBeginLoc());
        }
    }

public:
    BorrowAnalysis(
        const clang::FunctionDecl& function,
        llvm::function_ref<void(BorrowProblem, clang::SourceLocation, clang::SourceLocation)>
            diagnose)
        : function_(function), diagnose_(diagnose) {}

    auto run(bool creates_borrow) -> void {
        const auto& summary = effects(function_);
        if (summary.stable_receiver) stable_.insert(&function_);
        for (unsigned i = 0; i < function_.getNumParams(); ++i)
            if (summary.stable_parameters[i]) stable_.insert(function_.getParamDecl(i));
        if (! creates_borrow && stable_.empty()) return;

        clang::CFG::BuildOptions options;
        options.setAlwaysAdd(clang::Stmt::DeclRefExprClass);
        options.AddLifetime = true;
        auto cfg            = clang::CFG::buildCFG(
            &function_, function_.getBody(), &function_.getASTContext(), options);
        if (! cfg) return;

        std::unordered_set<const clang::DeclRefExpr*> writes;
        for (const auto* block : *cfg)
            for (const auto& element : *block)
                if (auto statement = element.getAs<clang::CFGStmt>())
                    if (const auto* target = assignment(*statement->getStmt()).first)
                        writes.insert(target);

        std::vector<std::optional<BorrowState>> inputs(cfg->getNumBlockIDs());
        std::vector<const clang::CFGBlock*>     worklist { &cfg->getEntry() };
        inputs[cfg->getEntry().getBlockID()].emplace();
        while (! worklist.empty()) {
            const auto* block = worklist.back();
            worklist.pop_back();
            auto state = *inputs[block->getBlockID()];
            for (const auto& element : *block) transfer(state, element, writes);
            for (const auto& adjacent : block->succs()) {
                const auto* successor = adjacent.getReachableBlock();
                if (successor == nullptr) continue;
                auto& input = inputs[successor->getBlockID()];
                if (! input) {
                    input = state;
                    worklist.push_back(successor);
                } else if (merge_borrows(*input, state)) {
                    worklist.push_back(successor);
                }
            }
        }
    }
};

auto check_borrows(
    const clang::FunctionDecl& function,
    bool                       creates_borrow,
    llvm::function_ref<void(BorrowProblem, clang::SourceLocation, clang::SourceLocation)> diagnose)
    -> void {
    BorrowAnalysis(function, diagnose).run(creates_borrow);
}

} // namespace safety_plugin
