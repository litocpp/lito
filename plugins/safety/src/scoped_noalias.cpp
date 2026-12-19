module;
#include <clang/AST/ParentMapContext.h>
#include <clang/AST/Mangle.h>

module safety;

import std;
import lito.plugin;
import :place;
import :scoped_noalias;

namespace safety_plugin
{
namespace
{

// The Clang AST action and the LLVM pipeline run on the same frontend thread.
thread_local ScopeProofs approved_scopes;

template<class Parent, class Child>
auto parent_of(clang::ASTContext& context, const Child& child) -> const Parent* {
    auto parents = context.getParents(child);
    return parents.size() == 1 ? parents[0].template get<Parent>() : nullptr;
}

struct ScopeBlock {
    const clang::FunctionDecl* function;
    const clang::CompoundStmt* block;
    const clang::IfStmt*       branch;
};

auto scope_block(clang::ASTContext& context, const clang::CallExpr& call)
    -> std::optional<ScopeBlock> {
    const auto* block = parent_of<clang::CompoundStmt>(context, call);
    if (! block) return std::nullopt;
    const auto* branch = parent_of<clang::IfStmt>(context, *block);
    const auto* body   = block;
    if (branch) {
        if (branch->getThen() != block) return std::nullopt;
        body = parent_of<clang::CompoundStmt>(context, *branch);
        if (! body) return std::nullopt;
    }
    const auto* function = parent_of<clang::FunctionDecl>(context, *body);
    if (! function || function->getBody() != body || ! function->isExternC() ||
        ! function->getIdentifier() || function->hasAttr<clang::AsmLabelAttr>())
        return std::nullopt;
    return ScopeBlock { function, block, branch };
}

auto marker_scalar(clang::ASTContext& context, clang::QualType type) -> bool {
    return context.hasSameUnqualifiedType(type, context.UnsignedIntTy) &&
           ! type.isVolatileQualified() && type.getAddressSpace() == clang::LangAS::Default &&
           context.getTypeSize(type) == 32 && context.getTypeAlign(type) == 32;
}

auto valid_marker(clang::ASTContext& context, const clang::FunctionDecl& decl, bool begin) -> bool {
    if (! decl.isExternC() || decl.hasBody() || decl.hasAttr<clang::AsmLabelAttr>() ||
        decl.isVariadic() || ! decl.getReturnType()->isVoidType() ||
        decl.getNumParams() != (begin ? 3u : 1u) ||
        ! context.hasSameType(decl.getParamDecl(0)->getType(), context.UnsignedLongLongTy))
        return false;
    if (! begin) return true;
    const auto write = decl.getParamDecl(1)->getType();
    const auto read  = decl.getParamDecl(2)->getType();
    return write->isLValueReferenceType() && read->isLValueReferenceType() &&
           marker_scalar(context, write->getPointeeType()) &&
           marker_scalar(context, read->getPointeeType()) &&
           ! write->getPointeeType().isConstQualified() &&
           read->getPointeeType().isConstQualified();
}

auto is_scalar(clang::ASTContext& context, clang::QualType type) -> bool {
    if (type.isNull() || type->isDependentType() || type.isVolatileQualified() ||
        type.getAddressSpace() != clang::LangAS::Default ||
        (! type->isIntegerType() && ! type->isRealFloatingType()) || type->isBooleanType())
        return false;
    const auto bits = context.getTypeSize(type);
    return (bits == 8 || bits == 16 || bits == 32 || bits == 64) &&
           context.getTypeAlign(type) >= bits;
}

auto known_storage_expression(const clang::Expr& expression) -> bool {
    const auto* spelled = expression.IgnoreParenImpCasts();
    if (const auto* reference = llvm::dyn_cast<clang::DeclRefExpr>(spelled)) {
        const auto* variable = llvm::dyn_cast<clang::VarDecl>(reference->getDecl());
        return variable && (! variable->getType()->isReferenceType() ||
                            variable->getType()->isLValueReferenceType());
    }
    if (const auto* member = llvm::dyn_cast<clang::MemberExpr>(spelled))
        return ! member->isArrow() && known_storage_expression(*member->getBase());
    return false;
}

auto proven_place(clang::ASTContext&         context,
                  const clang::FunctionDecl& function,
                  const clang::Expr&         expression) -> std::optional<Place> {
    if (! expression.isLValue() || ! is_scalar(context, expression.getType()) ||
        ! known_storage_expression(expression))
        return std::nullopt;
    auto        place = resolve_place(function, &expression, PlaceKind::Storage);
    const auto* root  = llvm::dyn_cast_or_null<clang::VarDecl>(place.root);
    if (! root || place.indirect || place.temporary || ! root->hasLocalStorage() ||
        root->getDeclContext() != &function)
        return std::nullopt;
    auto selected = root->getType().getNonReferenceType();
    for (const auto& projection : place.path) {
        const auto* field  = projection.field;
        const auto* record = selected->getAsRecordDecl();
        if (! field || ! record ||
            record->getCanonicalDecl() != field->getParent()->getCanonicalDecl() ||
            record->isUnion() || field->isBitField() ||
            field->hasAttr<clang::NoUniqueAddressAttr>() || field->getType()->isReferenceType())
            return std::nullopt;
        selected = field->getType();
    }
    if (! is_scalar(context, selected) ||
        ! context.hasSameUnqualifiedType(selected, expression.getType()))
        return std::nullopt;
    return place;
}

auto contains_label(const clang::Stmt* statement) -> bool {
    if (! statement) return false;
    if (llvm::isa<clang::LabelStmt, clang::SwitchCase>(statement)) return true;
    return llvm::any_of(statement->children(), contains_label);
}

auto compared_parameter(const clang::Expr* expression) -> const clang::ParmVarDecl* {
    const auto* address = llvm::dyn_cast<clang::UnaryOperator>(expression->IgnoreParenImpCasts());
    if (! address || address->getOpcode() != clang::UO_AddrOf) return nullptr;
    const auto* reference =
        llvm::dyn_cast<clang::DeclRefExpr>(address->getSubExpr()->IgnoreParenImpCasts());
    return reference ? llvm::dyn_cast<clang::ParmVarDecl>(reference->getDecl()) : nullptr;
}

auto guarded_disjoint(const ScopeBlock& scope, const Place& write, const Place& read) -> bool {
    if (! scope.branch || ! scope.branch->getCond() || ! write.path.empty() ||
        ! read.path.empty() || ! llvm::isa<clang::ParmVarDecl>(write.root) ||
        ! llvm::isa<clang::ParmVarDecl>(read.root) ||
        ! write.root->getType()->isLValueReferenceType() ||
        ! read.root->getType()->isLValueReferenceType() || contains_label(scope.block))
        return false;
    const auto* comparison =
        llvm::dyn_cast<clang::BinaryOperator>(scope.branch->getCond()->IgnoreParenImpCasts());
    if (! comparison || comparison->getOpcode() != clang::BO_NE) return false;
    const auto* left  = compared_parameter(comparison->getLHS());
    const auto* right = compared_parameter(comparison->getRHS());
    // Distinct addresses of equally sized and aligned scalars imply disjoint byte ranges.
    return (left == write.root && right == read.root) || (left == read.root && right == write.root);
}

auto disjoint(const ScopeBlock& scope, const Place& write, const Place& read) -> bool {
    if (overlap(write, read) != Overlap::Disjoint) return false;
    if (write.root == read.root ||
        (! write.root->getType()->isReferenceType() && ! read.root->getType()->isReferenceType()))
        return true;
    return guarded_disjoint(scope, write, read);
}

auto disjoint(clang::ASTContext& context, const ScopeBlock& scope, const clang::CallExpr& begin)
    -> bool {
    auto write = proven_place(context, *scope.function, *begin.getArg(1));
    auto read  = proven_place(context, *scope.function, *begin.getArg(2));
    return write && read && disjoint(scope, *write, *read);
}

auto append_marker(MarkerPair<const clang::CallExpr*>& pair,
                   const clang::CallExpr&              call,
                   bool                                begin) -> bool {
    auto& entry = begin ? pair.begin : pair.end;
    if (entry) return false;
    entry = &call;
    return true;
}

auto lookup_markers(clang::CompilerInstance&               compiler,
                    llvm::ArrayRef<const clang::CallExpr*> markers) -> std::set<ScopeKey> {
    auto& context = compiler.getASTContext();
    auto  error   = [&](const clang::CallExpr& call, llvm::StringRef message) {
        compiler.getDiagnostics().Report(call.getExprLoc(), clang::diag::err_fe_backend_plugin)
            << message;
    };
    std::map<ScopeKey, MarkerPair<const clang::CallExpr*>> pairs;
    for (const auto* call : markers) {
        const auto& decl  = *call->getDirectCallee();
        bool        begin = decl.getName() == begin_name;
        auto        scope = scope_block(context, *call);
        if (! scope || ! valid_marker(context, decl, begin)) {
            error(*call,
                  "safety: scoped noalias requires a direct marker in an extern C function or its "
                  "then block");
            continue;
        }
        const auto* id =
            llvm::dyn_cast<clang::IntegerLiteral>(call->getArg(0)->IgnoreParenImpCasts());
        if (! id || id->getValue().getActiveBits() > 64) {
            error(*call, "safety: scoped noalias requires a literal scope ID");
            continue;
        }
        auto key = ScopeKey { scope->function->getName().str(), id->getValue().getZExtValue() };
        if (! append_marker(pairs[key], *call, begin))
            error(*call, "safety: duplicate scoped noalias marker");
    }

    std::set<ScopeKey> proofs;
    for (const auto& [key, pair] : pairs) {
        if (! pair.begin || ! pair.end) {
            error(*(pair.begin ? pair.begin : pair.end), "safety: unmatched scoped noalias marker");
            continue;
        }
        auto        region     = scope_block(context, *pair.begin);
        const auto* end        = parent_of<clang::CompoundStmt>(context, *pair.end);
        auto        statements = region->block->body();
        if (region->block != end ||
            std::ranges::find(statements, pair.begin) >= std::ranges::find(statements, pair.end)) {
            error(*pair.begin, "safety: scoped noalias markers must delimit one statement block");
            continue;
        }
        if (! disjoint(context, *region, *pair.begin)) {
            error(*pair.begin, "safety: scoped noalias borrow ranges are not proven disjoint");
            continue;
        }
        proofs.insert(key);
    }
    return proofs;
}

auto address_of(const clang::ASTContext& context, const Place& place) -> StorageAddress {
    const auto*   parameter = llvm::dyn_cast<clang::ParmVarDecl>(place.root);
    std::uint64_t offset    = 0;
    auto          type      = place.root->getType().getNonReferenceType();
    for (const auto& step : place.path) {
        offset += context.getFieldOffset(step.field);
        type = step.field->getType();
    }
    return { parameter ? static_cast<int>(parameter->getFunctionScopeIndex()) : -1,
             offset / context.getCharWidth(),
             context.getTypeSize(type) / context.getCharWidth() };
}

// Candidate accesses must resolve to direct storage. A different parameter name
// alone is not evidence that two references point at different bytes.
auto infer_region(const ScopeBlock& scope, std::set<AliasProof>& result) -> void {
    const auto&                 function = *scope.function;
    auto&                       context  = function.getASTContext();
    llvm::SmallVector<Place, 4> reads, writes;
    const auto                  access = [&](const clang::Expr* expression, auto& places) {
        if (auto place = proven_place(context, function, *expression);
            place && ! llvm::is_contained(places, *place))
            places.push_back(std::move(*place));
    };
    const auto inspect = [&](auto&& self, const clang::Stmt* node) -> void {
        if (! node || llvm::isa<clang::LambdaExpr, clang::CompoundStmt, clang::IfStmt>(node))
            return;
        if (const auto* cast = llvm::dyn_cast<clang::ImplicitCastExpr>(node);
            cast && cast->getCastKind() == clang::CK_LValueToRValue)
            access(cast->getSubExpr(), reads);
        if (const auto* assignment = llvm::dyn_cast<clang::BinaryOperator>(node);
            assignment && assignment->getOpcode() == clang::BO_Assign)
            access(assignment->getLHS(), writes);
        for (const auto* child : node->children()) self(self, child);
    };
    for (const auto* statement : scope.block->body()) {
        if (const auto* branch = llvm::dyn_cast<clang::IfStmt>(statement)) {
            if (const auto* block = llvm::dyn_cast<clang::CompoundStmt>(branch->getThen()))
                infer_region({ &function, block, branch }, result);
        } else if (llvm::isa<clang::DeclStmt, clang::Expr, clang::ReturnStmt>(statement)) {
            inspect(inspect, statement);
        }
    }
    for (const auto& write : writes) {
        for (const auto& read : reads) {
            if (! disjoint(scope, write, read)) continue;
            auto out = address_of(context, write);
            auto in  = address_of(context, read);
            if (out.bytes != in.bytes) continue;
            if (out.parameter < 0 || in.parameter < 0) {
                if (out.parameter < 0 && in.parameter < 0)
                    result.insert(
                        { write.root == read.root ? Separation::Fields : Separation::Locals,
                          out,
                          in });
            } else if (write.root->getType()->isLValueReferenceType() &&
                       read.root->getType()->isLValueReferenceType()) {
                result.insert({ write.root == read.root ? Separation::Fields : Separation::Guarded,
                                out,
                                in });
            }
        }
    }
}

} // namespace

auto infer_scoped_noalias(const clang::FunctionDecl& function) -> void {
    if (function.isImplicit() || ! function.getIdentifier() || function.isVariadic() ||
        function.hasAttr<clang::AsmLabelAttr>() ||
        (llvm::isa<clang::CXXMethodDecl>(function) &&
         ! llvm::cast<clang::CXXMethodDecl>(function).isStatic()))
        return;
    const auto* block = llvm::dyn_cast_or_null<clang::CompoundStmt>(function.getBody());
    if (! block || block->body_empty()) return;
    const auto result = function.getReturnType();
    if (! result->isVoidType() && ! result->isScalarType()) return;
    for (const auto* parameter : function.parameters()) {
        auto type = parameter->getType();
        if (! type->isLValueReferenceType() && ! type->isScalarType()) return;
    }
    std::set<AliasProof> candidates;
    infer_region({ &function, block, nullptr }, candidates);
    if (candidates.empty()) return;
    auto name = clang::ASTNameGenerator(function.getASTContext()).getName(&function);
    if (! name.empty()) approved_scopes.inferred.emplace(std::move(name), std::move(candidates));
}

auto take_scoped_noalias_proofs() -> ScopeProofs {
    return std::exchange(approved_scopes, {});
}

auto is_scoped_noalias_marker(const clang::FunctionDecl& declaration) -> bool {
    const auto* name = declaration.getIdentifier();
    return name && (name->getName() == begin_name || name->getName() == end_name);
}

auto reset_scoped_noalias_proofs() -> void {
    approved_scopes = {};
}

auto publish_scoped_noalias_proofs(clang::CompilerInstance&               compiler,
                                   llvm::ArrayRef<const clang::CallExpr*> markers) -> void {
    if (markers.empty() || compiler.getDiagnostics().hasErrorOccurred()) return;
    auto proofs = lookup_markers(compiler, markers);
    if (! compiler.getDiagnostics().hasErrorOccurred()) approved_scopes.marked = std::move(proofs);
}

} // namespace safety_plugin
