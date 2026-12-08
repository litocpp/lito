module;

#include <clang/AST/ParentMapContext.h>
#include <llvm/Analysis/ValueTracking.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/MDBuilder.h>
#include <llvm/IR/PassManager.h>
#include <llvm/Passes/PassBuilder.h>
#include <llvm/Plugins/PassPlugin.h>
#include <llvm/Transforms/Utils/Mem2Reg.h>

module safety;

import std;
import safety.ffi.clang;
import :place;
import :scoped_noalias;

namespace safety_plugin
{

namespace
{

constexpr llvm::StringLiteral begin_name = "__lito_safety_noalias_begin";
constexpr llvm::StringLiteral end_name   = "__lito_safety_noalias_end";

struct ScopeKey {
    std::string   function;
    std::uint64_t id;

    auto operator<=>(const ScopeKey&) const = default;
};

// The Clang AST action and the LLVM pipeline run on the same frontend thread.
thread_local std::set<ScopeKey> approved_scopes;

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

auto is_scalar(clang::ASTContext& context, clang::QualType type) -> bool {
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
           is_scalar(context, write->getPointeeType()) &&
           is_scalar(context, read->getPointeeType()) &&
           ! write->getPointeeType().isConstQualified() &&
           read->getPointeeType().isConstQualified();
}

auto known_storage_expression(const clang::Expr& expression) -> bool {
    const auto* spelled = expression.IgnoreParenImpCasts();
    if (const auto* reference = llvm::dyn_cast<clang::DeclRefExpr>(spelled)) {
        const auto* variable = llvm::dyn_cast<clang::VarDecl>(reference->getDecl());
        return variable && (! variable->getType()->isReferenceType() ||
                            (llvm::isa<clang::ParmVarDecl>(variable) &&
                             variable->getType()->isLValueReferenceType()));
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
    if (! is_scalar(context, selected)) return std::nullopt;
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

auto disjoint(clang::ASTContext& context, const ScopeBlock& scope, const clang::CallExpr& begin)
    -> bool {
    auto write = proven_place(context, *scope.function, *begin.getArg(1));
    auto read  = proven_place(context, *scope.function, *begin.getArg(2));
    if (! write || ! read || overlap(*write, *read) != Overlap::Disjoint) return false;
    if (write->root == read->root ||
        (! write->root->getType()->isReferenceType() && ! read->root->getType()->isReferenceType()))
        return true;
    return guarded_disjoint(scope, *write, *read);
}

template<class Site>
struct MarkerPair {
    Site begin {};
    Site end {};
};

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

auto collect_ir_markers(llvm::Module&                                    module,
                        const std::set<ScopeKey>&                        proofs,
                        std::map<ScopeKey, MarkerPair<llvm::CallInst*>>& pairs,
                        llvm::StringRef                                  name,
                        bool                                             begin) -> bool {
    auto* marker = module.getFunction(name);
    if (! marker || marker->use_empty()) return true;
    for (auto* user : marker->users()) {
        auto* call = llvm::dyn_cast<llvm::CallInst>(user);
        if (! call || call->getCalledFunction() != marker || call->arg_size() != (begin ? 3u : 1u))
            return false;
        const auto* id = llvm::dyn_cast<llvm::ConstantInt>(call->getArgOperand(0));
        if (! id || ! id->getType()->isIntegerTy(64)) return false;
        auto key = ScopeKey { call->getFunction()->getName().str(), id->getZExtValue() };
        if (! proofs.contains(key)) return false;
        auto& pair  = pairs[key];
        auto& entry = begin ? pair.begin : pair.end;
        if (entry) return false;
        entry = call;
    }
    return true;
}

auto same_address(const llvm::Value* left, const llvm::Value* right, const llvm::DataLayout& layout)
    -> bool {
    if (left == right) return true;
    if (left->getType() != right->getType()) return false;
    std::int64_t left_offset  = 0;
    std::int64_t right_offset = 0;
    const auto*  left_base =
        llvm::GetPointerBaseWithConstantOffset(left, left_offset, layout, false);
    const auto* right_base =
        llvm::GetPointerBaseWithConstantOffset(right, right_offset, layout, false);
    return left_base == right_base && left_offset == right_offset;
}

auto lower_scope(const MarkerPair<llvm::CallInst*>& pair, const llvm::DataLayout& layout) -> bool {
    auto* begin = pair.begin;
    auto* end   = pair.end;
    if (! begin || ! end || begin->getParent() != end->getParent() || ! begin->comesBefore(end))
        return false;
    const auto* write = begin->getArgOperand(1);
    const auto* read  = begin->getArgOperand(2);
    if (! write->getType()->isPointerTy() || ! read->getType()->isPointerTy() ||
        same_address(write, read, layout))
        return false;
    llvm::SmallVector<llvm::LoadInst*, 4>  loads;
    llvm::SmallVector<llvm::StoreInst*, 4> stores;
    for (auto* instruction = begin->getNextNode(); instruction != end;
         instruction       = instruction->getNextNode()) {
        if (auto* load = llvm::dyn_cast<llvm::LoadInst>(instruction)) {
            if (! load->isSimple() || ! load->getType()->isIntegerTy(32) ||
                ! same_address(load->getPointerOperand(), read, layout))
                return false;
            loads.push_back(load);
        } else if (auto* store = llvm::dyn_cast<llvm::StoreInst>(instruction)) {
            if (! store->isSimple() || ! store->getValueOperand()->getType()->isIntegerTy(32) ||
                ! same_address(store->getPointerOperand(), write, layout))
                return false;
            stores.push_back(store);
        } else if (llvm::isa<llvm::CallBase>(instruction) || instruction->mayReadOrWriteMemory()) {
            return false;
        }
    }
    if (loads.empty() || stores.empty()) return false;

    auto&           context = begin->getContext();
    llvm::MDBuilder builder(context);
    auto*           domain = builder.createAnonymousAliasScopeDomain("Lito Safety");
    auto*           scope  = builder.createAnonymousAliasScope(domain, "proven disjoint borrow");
    auto*           list   = llvm::MDNode::get(context, { scope });
    llvm::IRBuilder<>(begin).CreateNoAliasScopeDeclaration(list);
    auto tag = [list](llvm::Instruction& instruction, unsigned kind) {
        instruction.setMetadata(kind,
                                llvm::MDNode::concatenate(instruction.getMetadata(kind), list));
    };
    for (auto* load : loads) tag(*load, llvm::LLVMContext::MD_alias_scope);
    for (auto* store : stores) tag(*store, llvm::LLVMContext::MD_noalias);
    begin->eraseFromParent();
    end->eraseFromParent();
    return true;
}

class ScopedNoAliasPass : public llvm::PassInfoMixin<ScopedNoAliasPass> {
public:
    static auto isRequired() -> bool { return true; }

    auto run(llvm::Module& module, llvm::ModuleAnalysisManager& analyses)
        -> llvm::PreservedAnalyses {
        const auto                                      proofs = std::exchange(approved_scopes, {});
        std::map<ScopeKey, MarkerPair<llvm::CallInst*>> pairs;
        if (! collect_ir_markers(module, proofs, pairs, begin_name, true) ||
            ! collect_ir_markers(module, proofs, pairs, end_name, false)) {
            module.getContext().emitError(
                "safety: scoped noalias IR marker lacks a matching proof");
            return llvm::PreservedAnalyses::all();
        }
        if (pairs.empty()) return llvm::PreservedAnalyses::all();
        auto& functions =
            analyses.getResult<llvm::FunctionAnalysisManagerModuleProxy>(module).getManager();
        llvm::SmallPtrSet<llvm::Function*, 4> promoted;
        for (const auto& [key, pair] : pairs) {
            if (pair.begin) {
                auto& function = *pair.begin->getFunction();
                if (promoted.insert(&function).second) {
                    auto preserved = llvm::PromotePass().run(function, functions);
                    functions.invalidate(function, preserved);
                }
            }
            if (! lower_scope(pair, module.getDataLayout())) {
                module.getContext().emitError(
                    "safety: cannot map scoped noalias proof to the marked IR accesses");
                return llvm::PreservedAnalyses::none();
            }
        }
        return llvm::PreservedAnalyses::none();
    }
};

} // namespace

auto is_scoped_noalias_marker(const clang::FunctionDecl& declaration) -> bool {
    const auto* name = declaration.getIdentifier();
    return name && (name->getName() == begin_name || name->getName() == end_name);
}

auto reset_scoped_noalias_proofs() -> void {
    approved_scopes.clear();
}

auto publish_scoped_noalias_proofs(clang::CompilerInstance&               compiler,
                                   llvm::ArrayRef<const clang::CallExpr*> markers) -> void {
    if (markers.empty() || compiler.getDiagnostics().hasErrorOccurred()) return;
    auto proofs = lookup_markers(compiler, markers);
    if (! compiler.getDiagnostics().hasErrorOccurred()) approved_scopes = std::move(proofs);
}

} // namespace safety_plugin

extern "C" LLVM_ALWAYS_EXPORT LLVM_ATTRIBUTE_WEAK auto llvmGetPassPluginInfo()
    -> llvm::PassPluginLibraryInfo {
    return { LLVM_PLUGIN_API_VERSION,
             "LitoSafetyScopedNoAlias",
             LLVM_VERSION_STRING,
             [](llvm::PassBuilder& builder) {
                 builder.registerPipelineStartEPCallback(
                     [](llvm::ModulePassManager& passes, llvm::OptimizationLevel) {
                         passes.addPass(safety_plugin::ScopedNoAliasPass());
                     });
             } };
}
