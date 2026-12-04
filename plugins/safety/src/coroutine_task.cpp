module;

#include <clang/AST/DeclCXX.h>
#include <clang/AST/DeclTemplate.h>
#include <clang/AST/ExprCXX.h>
#include <clang/Basic/Module.h>
#include <llvm/ADT/SmallVector.h>
#include <llvm/ADT/STLFunctionalExtras.h>

module safety;

import std;

#include "coroutine_task.hpp"

namespace safety_plugin
{
namespace
{

enum class TaskType
{
    None,
    Coro,
    Future
};

auto in_module(const clang::Decl& declaration, llvm::StringRef name) -> bool {
    const auto* module = declaration.getOwningModuleForLinkage();
    return module != nullptr && module->isNamedModule() &&
           module->getPrimaryModuleInterfaceName() == name;
}

auto class_specialization(clang::QualType type) -> const clang::ClassTemplateSpecializationDecl* {
    if (type.isNull()) return nullptr;
    return llvm::dyn_cast_or_null<clang::ClassTemplateSpecializationDecl>(
        type.getNonReferenceType()->getAsCXXRecordDecl());
}

auto template_record(const clang::ClassTemplateSpecializationDecl& record)
    -> const clang::CXXRecordDecl& {
    return *record.getSpecializedTemplate()->getTemplatedDecl()->getCanonicalDecl();
}

auto task_type(const clang::ClassTemplateSpecializationDecl* specialized) -> TaskType {
    if (specialized == nullptr) return TaskType::None;
    const auto& pattern = template_record(*specialized);
    if (! in_module(pattern, "rstd")) return TaskType::None;
    const auto name = pattern.getQualifiedNameAsString();
    if (name == "rstd::async::coro") return TaskType::Coro;
    if (name == "rstd::async::CoroFuture") return TaskType::Future;
    return TaskType::None;
}

auto is_spawn(llvm::StringRef name) -> bool {
    return name == "spawn" || name == "spawn_local";
}

auto free_declaration(const clang::FunctionDecl& function) -> const clang::FunctionDecl& {
    if (const auto* primary = function.getPrimaryTemplate())
        return *primary->getTemplatedDecl()->getCanonicalDecl();
    return *function.getCanonicalDecl();
}

auto forwards_poll_source(const clang::CallExpr& call) -> bool {
    const auto* callee = call.getDirectCallee();
    if (callee == nullptr || callee->getIdentifier() == nullptr || call.getNumArgs() != 1 ||
        task_type(class_specialization(call.getArg(0)->getType())) != TaskType::Future)
        return false;

    if (const auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(callee)) {
        if (! method->isStatic() || method->getName() != "from_ref") return false;
        const auto* owner =
            llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(method->getParent());
        const auto* result = class_specialization(call.getType());
        if (owner == nullptr || result == nullptr) return false;
        const auto& owner_pattern  = template_record(*owner);
        const auto& result_pattern = template_record(*result);
        return in_module(owner_pattern, "rstd.core") && in_module(result_pattern, "rstd.core") &&
               owner_pattern.getQualifiedNameAsString() == "rstd::ref_base" &&
               result_pattern.getQualifiedNameAsString() == "rstd::mut_ref";
    }

    if (callee->getName() != "as_mut_ref") return false;
    const auto& declaration = free_declaration(*callee);
    return in_module(declaration, "rstd.core") &&
           declaration.getQualifiedNameAsString() == "rstd::future::as_mut_ref";
}

auto unwrap_poll_source(const clang::Expr* expression) -> const clang::Expr* {
    expression = expression->IgnoreParenImpCasts();
    if (const auto* cleanup = llvm::dyn_cast<clang::ExprWithCleanups>(expression))
        return unwrap_poll_source(cleanup->getSubExpr());
    if (const auto* temporary = llvm::dyn_cast<clang::MaterializeTemporaryExpr>(expression))
        return unwrap_poll_source(temporary->getSubExpr());
    if (const auto* temporary = llvm::dyn_cast<clang::CXXBindTemporaryExpr>(expression))
        return unwrap_poll_source(temporary->getSubExpr());
    if (const auto* copy = llvm::dyn_cast<clang::CXXConstructExpr>(expression);
        copy != nullptr && copy->getConstructor()->isCopyOrMoveConstructor())
        return unwrap_poll_source(copy->getArg(0));
    if (const auto* forwarded = llvm::dyn_cast<clang::CallExpr>(expression);
        forwarded != nullptr && forwards_poll_source(*forwarded))
        return forwarded->getArg(0);
    return nullptr;
}

} // namespace

auto is_rstd_coroutine_task(clang::QualType type) -> bool {
    return task_type(class_specialization(type)) != TaskType::None;
}

auto task_result_type(clang::QualType type) -> clang::QualType {
    const auto* specialized = class_specialization(type);
    if (task_type(specialized) == TaskType::None) return {};
    const auto arguments = specialized->getTemplateArgs().asArray();
    if (arguments.empty() || arguments.front().getKind() != clang::TemplateArgument::Type)
        return {};
    return arguments.front().getAsType();
}

auto task_call_kind(const Call& call) -> TaskCallKind {
    if (call.function == nullptr || call.function->getIdentifier() == nullptr)
        return TaskCallKind::None;
    const auto name = call.function->getName();
    if (name != "into_future" && name != "into_coro" && name != "block_on" && name != "poll" &&
        ! is_spawn(name))
        return TaskCallKind::None;
    if (const auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(call.function)) {
        const auto* owner = method->getParent()->getCanonicalDecl();
        if (name == "into_future" &&
            task_type(llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(owner)) ==
                TaskType::Coro)
            return TaskCallKind::IntoFuture;
        if (name == "poll" && task_type(llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(
                                  owner)) == TaskType::Future)
            return TaskCallKind::Poll;
        if (! in_module(*owner, "rstd")) return TaskCallKind::None;
        const auto owner_name = owner->getQualifiedNameAsString();
        if (owner_name == "rstd::async::Runtime" && name == "block_on")
            return TaskCallKind::BlockOn;
        if ((owner_name == "rstd::async::Runtime" || owner_name == "rstd::async::RuntimeHandle") &&
            is_spawn(name))
            return TaskCallKind::Spawn;
        return TaskCallKind::None;
    }

    const auto& declaration = free_declaration(*call.function);
    if (name == "poll" && ! call.arguments.empty() &&
        task_type(class_specialization(call.arguments.front()->getType())) == TaskType::Future &&
        in_module(declaration, "rstd.core") &&
        declaration.getQualifiedNameAsString() == "rstd::future::poll")
        return TaskCallKind::Poll;
    if (! in_module(declaration, "rstd") ||
        declaration.getQualifiedNameAsString() != ("rstd::async::" + name).str())
        return TaskCallKind::None;
    if (name == "into_future") return TaskCallKind::IntoFuture;
    if (name == "into_coro") return TaskCallKind::IntoCoro;
    if (name == "block_on") return TaskCallKind::BlockOn;
    if (is_spawn(name)) return TaskCallKind::Spawn;
    return TaskCallKind::None;
}

auto task_poll_source(const Call& call) -> const clang::Expr* {
    if (call.arguments.empty() || task_call_kind(call) != TaskCallKind::Poll) return nullptr;
    const auto* source = call.arguments.front();
    if (llvm::isa<clang::CXXMethodDecl>(call.function)) return unwrap_poll_source(source);
    return source;
}

} // namespace safety_plugin
