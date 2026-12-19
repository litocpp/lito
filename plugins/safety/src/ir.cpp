module;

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
import lito.plugin;
import :annotations;
import :scoped_noalias;

namespace safety_plugin
{

namespace
{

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

auto tag_scope(llvm::Instruction&               first,
               llvm::ArrayRef<llvm::LoadInst*>  loads,
               llvm::ArrayRef<llvm::StoreInst*> stores) -> void {
    auto&           context = first.getContext();
    llvm::MDBuilder builder(context);
    auto*           domain = builder.createAnonymousAliasScopeDomain("Lito Safety");
    auto*           scope  = builder.createAnonymousAliasScope(domain, "proven disjoint borrow");
    auto*           list   = llvm::MDNode::get(context, { scope });
    llvm::IRBuilder<>(&first).CreateNoAliasScopeDeclaration(list);
    auto tag = [list](llvm::Instruction& instruction, unsigned kind) {
        instruction.setMetadata(kind,
                                llvm::MDNode::concatenate(instruction.getMetadata(kind), list));
    };
    for (auto* load : loads) tag(*load, llvm::LLVMContext::MD_alias_scope);
    for (auto* store : stores) tag(*store, llvm::LLVMContext::MD_noalias);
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

    tag_scope(*begin, loads, stores);
    begin->eraseFromParent();
    end->eraseFromParent();
    return true;
}

class CheckAnnotationsPass : public llvm::PassInfoMixin<CheckAnnotationsPass> {
    static auto is_contract(const llvm::Constant& entry) -> bool {
        const auto*     target = entry.getAggregateElement(0u);
        const auto*     text   = entry.getAggregateElement(1u);
        llvm::StringRef name;
        return target && llvm::isa<llvm::Function>(target->stripPointerCasts()) && text &&
               llvm::getConstantStringInfo(text, name) && is_function_tag(name);
    }

public:
    static auto isRequired() -> bool { return true; }

    auto run(llvm::Module& module, llvm::ModuleAnalysisManager&) -> llvm::PreservedAnalyses {
        auto* table = module.getNamedGlobal("llvm.global.annotations");
        if (! table || ! table->hasAppendingLinkage() || ! table->hasInitializer() ||
            ! table->use_empty())
            return llvm::PreservedAnalyses::all();

        const auto* annotations = llvm::dyn_cast<llvm::ConstantArray>(table->getInitializer());
        if (! annotations) return llvm::PreservedAnalyses::all();

        llvm::SmallVector<llvm::Constant*, 8> kept;
        for (const auto& operand : annotations->operands()) {
            auto* entry = llvm::cast<llvm::Constant>(operand.get());
            if (! is_contract(*entry)) kept.push_back(entry);
        }
        if (kept.size() == annotations->getNumOperands()) return llvm::PreservedAnalyses::all();
        if (kept.empty()) {
            table->eraseFromParent();
        } else {
            auto* type =
                llvm::ArrayType::get(annotations->getType()->getElementType(), kept.size());
            table->replaceInitializer(llvm::ConstantArray::get(type, kept));
        }
        return llvm::PreservedAnalyses::none();
    }
};

struct Location {
    const llvm::Value* base;
    StorageAddress     address;
};

auto location(const llvm::Value* pointer, llvm::Type* type, const llvm::DataLayout& layout)
    -> std::optional<Location> {
    if ((! type->isIntegerTy() && ! type->isFloatingPointTy()) ||
        pointer->getType()->getPointerAddressSpace() != 0)
        return std::nullopt;
    std::int64_t offset {};
    const auto*  base = llvm::GetPointerBaseWithConstantOffset(pointer, offset, layout, false);
    if (offset < 0 || base->getType()->getPointerAddressSpace() != 0) return std::nullopt;
    const auto* arg  = llvm::dyn_cast<llvm::Argument>(base);
    const auto* slot = llvm::dyn_cast<llvm::AllocaInst>(base);
    if (! arg && (! slot || ! slot->isStaticAlloca())) return std::nullopt;
    return Location { base,
                      { arg ? static_cast<int>(arg->getArgNo()) : -1,
                        static_cast<std::uint64_t>(offset),
                        layout.getTypeStoreSize(type).getFixedValue() } };
}

template<class Op>
struct Accesses {
    const llvm::Value*        base {};
    llvm::SmallVector<Op*, 4> operations;
    bool                      ambiguous {};

    auto add(const Location& location, Op& op) -> void {
        // More than one stack slot can have the same offset and width.
        if (base && base != location.base) ambiguous = true;
        base = location.base;
        operations.push_back(&op);
    }
};

auto guarded_edge(const llvm::BasicBlock& block, const llvm::Value* out, const llvm::Value* in)
    -> bool {
    const auto* predecessor = block.getSinglePredecessor();
    if (! predecessor) return false;
    const auto* branch = llvm::dyn_cast<llvm::BranchInst>(predecessor->getTerminator());
    if (! branch || ! branch->isConditional() || branch->getSuccessor(0) == branch->getSuccessor(1))
        return false;
    const auto* cmp = llvm::dyn_cast<llvm::ICmpInst>(branch->getCondition());
    if (! cmp || ! cmp->isEquality()) return false;
    const bool unequal = cmp->getPredicate() == llvm::CmpInst::ICMP_NE;
    if (branch->getSuccessor(unequal ? 0 : 1) != &block) return false;
    return (cmp->getOperand(0) == out && cmp->getOperand(1) == in) ||
           (cmp->getOperand(0) == in && cmp->getOperand(1) == out);
}

auto proven_access(const AliasProof&                proof,
                   const Accesses<llvm::StoreInst>& writes,
                   const Accesses<llvm::LoadInst>&  reads) -> bool {
    if (writes.ambiguous || reads.ambiguous) return false;
    const auto* out  = writes.base;
    const auto* in   = reads.base;
    const auto  size = proof.write.bytes;
    switch (proof.kind) {
    case Separation::Fields: {
        const auto [low, high] = std::minmax(proof.write.offset, proof.read.offset);
        return out == in && high - low >= size;
    }
    case Separation::Locals: return out != in;
    case Separation::Guarded: {
        const auto aligned = [size](const auto* op) {
            return op->getAlign().value() >= size;
        };
        return out != in && llvm::all_of(writes.operations, aligned) &&
               llvm::all_of(reads.operations, aligned) &&
               guarded_edge(*writes.operations.front()->getParent(), out, in);
    }
    }
    return false;
}

auto lower_inferred(llvm::Function& function, const std::set<AliasProof>& proofs) -> void {
    const auto& layout = function.getDataLayout();
    for (auto& block : function) {
        std::map<StorageAddress, Accesses<llvm::LoadInst>>  reads;
        std::map<StorageAddress, Accesses<llvm::StoreInst>> writes;
        const auto                                          finish = [&] {
            for (const auto& proof : proofs) {
                auto w = writes.find(proof.write);
                auto r = reads.find(proof.read);
                if (w == writes.end() || r == reads.end() ||
                    ! proven_access(proof, w->second, r->second))
                    continue;
                const auto&        stores = w->second.operations;
                const auto&        loads  = r->second.operations;
                llvm::Instruction* first  = loads.front();
                if (stores.front()->comesBefore(first)) first = stores.front();
                tag_scope(*first, loads, stores);
            }
            reads.clear();
            writes.clear();
        };
        for (auto& instruction : block) {
            if (auto* load = llvm::dyn_cast<llvm::LoadInst>(&instruction);
                load && load->isSimple()) {
                if (auto loc = location(load->getPointerOperand(), load->getType(), layout))
                    reads[loc->address].add(*loc, *load);
            } else if (auto* store = llvm::dyn_cast<llvm::StoreInst>(&instruction);
                       store && store->isSimple()) {
                if (auto loc = location(
                        store->getPointerOperand(), store->getValueOperand()->getType(), layout))
                    writes[loc->address].add(*loc, *store);
            } else if (llvm::isa<llvm::CallBase>(instruction) ||
                       instruction.mayReadOrWriteMemory()) {
                finish();
            }
        }
        finish();
    }
}

class ScopedNoAliasPass : public llvm::PassInfoMixin<ScopedNoAliasPass> {
public:
    static auto isRequired() -> bool { return true; }

    auto run(llvm::Module& module, llvm::ModuleAnalysisManager& analyses)
        -> llvm::PreservedAnalyses {
        const auto                                      proofs = take_scoped_noalias_proofs();
        std::map<ScopeKey, MarkerPair<llvm::CallInst*>> pairs;
        if (! collect_ir_markers(module, proofs.marked, pairs, begin_name, true) ||
            ! collect_ir_markers(module, proofs.marked, pairs, end_name, false)) {
            module.getContext().emitError(
                "safety: scoped noalias IR marker lacks a matching proof");
            return llvm::PreservedAnalyses::all();
        }
        if (pairs.empty() && proofs.inferred.empty()) return llvm::PreservedAnalyses::all();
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
        for (const auto& [name, inferred] : proofs.inferred) {
            auto* function = module.getFunction(name);
            if (! function || function->isDeclaration() || ! promoted.insert(function).second)
                continue;
            auto preserved = llvm::PromotePass().run(*function, functions);
            functions.invalidate(*function, preserved);
            lower_inferred(*function, inferred);
        }
        return llvm::PreservedAnalyses::none();
    }
};

} // namespace
} // namespace safety_plugin

extern "C" LLVM_ALWAYS_EXPORT LLVM_ATTRIBUTE_WEAK auto llvmGetPassPluginInfo()
    -> llvm::PassPluginLibraryInfo {
    return { LLVM_PLUGIN_API_VERSION,
             "LitoSafetyScopedNoAlias",
             LLVM_VERSION_STRING,
             [](llvm::PassBuilder& builder) {
                 builder.registerPipelineStartEPCallback(
                     [](llvm::ModulePassManager& passes, llvm::OptimizationLevel) {
                         passes.addPass(safety_plugin::CheckAnnotationsPass());
                         passes.addPass(safety_plugin::ScopedNoAliasPass());
                     });
             } };
}
