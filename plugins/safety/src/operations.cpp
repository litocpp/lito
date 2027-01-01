module safety;

import std;
import lito.plugin;
import :annotations;
import :borrow;
import :borrow_escape;
import :lifetimes;
import :loans;
import :operations;

namespace safety_plugin
{
static auto from_module(const clang::Decl& declaration, llvm::StringRef name) -> bool {
    const auto* module = declaration.getOwningModuleForLinkage();
    return module && module->getPrimaryModuleInterfaceName() == name;
}

static auto index_argument(const clang::Decl&         declaration,
                           const clang::AnnotateAttr& attr,
                           unsigned                   i = 0) -> std::optional<unsigned> {
    if (i >= attr.args_size()) return {};
    auto* arg = *(attr.args_begin() + i);
    if (arg->isValueDependent()) return {};
    const auto index = arg->getIntegerConstantExpr(declaration.getASTContext());
    if (! index || index->isNegative() || index->getActiveBits() > 32) return {};
    return static_cast<unsigned>(index->getZExtValue());
}

static auto legacy_type(const clang::CXXRecordDecl* record,
                        llvm::StringRef             module,
                        llvm::StringRef             name) -> bool {
    if (! record) return false;
    if (const auto* spec = llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(record))
        record = spec->getSpecializedTemplate()->getTemplatedDecl();
    return from_module(*record, module) && record->getQualifiedNameAsString() == name;
}

static auto slot_type(const clang::CXXRecordDecl* record) -> clang::QualType {
    const auto* specialized =
        llvm::dyn_cast_or_null<clang::ClassTemplateSpecializationDecl>(record);
    if (! specialized) return {};
    unsigned index = 0;
    if (const auto* attr = record_annotation(record, "safety::slot")) {
        const auto n = index_argument(*record, *attr);
        if (! n || attr->args_size() != 1) return {};
        index = *n;
    } else if (! legacy_type(record, "rstd.core", "rstd::mem::maybe_uninit::MaybeUninit"))
        return {};
    const auto& args = specialized->getTemplateArgs();
    if (index >= args.size() || args[index].getKind() != clang::TemplateArgument::Type) return {};
    return args[index].getAsType();
}

auto is_sequence(const clang::CXXRecordDecl* record) -> bool {
    return record_annotation(record, "safety::sequence") ||
           legacy_type(record, "rstd.alloc", "alloc::vec::Vec");
}

static auto legacy_sequence(const clang::CXXMethodDecl& method) -> SequenceCall {
    if (! legacy_type(method.getParent(), "rstd.alloc", "alloc::vec::Vec") ||
        record_annotation(method.getParent(), "safety::sequence"))
        return {};
    const auto name = method.getNameAsString();
    if (name == "make" || name == "make_in") return SequenceCall::Empty;
    if (name == "with_capacity" || name == "with_capacity_in" || name == "with_capacity_aligned_in")
        return SequenceCall::WithCapacity;
    if (name == "push" || name == "push_back" || name == "emplace_back") return SequenceCall::Push;
    if (name == "reserve" || name == "reserve_exact") return SequenceCall::ReserveAdditional;
    if (name == "clear") return SequenceCall::Clear;
    if (name == "truncate") return SequenceCall::Truncate;
    if (name == "pop" || name == "pop_back") return SequenceCall::Pop;
    if (name == "as_slice" || name == "as_mut_slice" || name == "deref" || name == "deref_mut" ||
        name == "as_ptr" || name == "as_mut_ptr" || name == "data" || name == "first" ||
        name == "last" || name == "first_mut" || name == "last_mut" || name == "at" ||
        name == "operator[]")
        return SequenceCall::Borrow;
    return {};
}

auto slot_type(clang::QualType type) -> clang::QualType {
    if (type.isNull()) return {};
    if (type->isPointerType() || type->isReferenceType()) type = type->getPointeeType();
    return slot_type(type->getAsCXXRecordDecl());
}

static auto legacy_lifetime(const clang::FunctionDecl* function) -> LifetimeCall {
    if (function == nullptr || function->getIdentifier() == nullptr) return LifetimeCall::None;
    const auto name = function->getName();
    if (const auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(function)) {
        if (! legacy_type(
                method->getParent(), "rstd.core", "rstd::mem::maybe_uninit::MaybeUninit") ||
            record_annotation(method->getParent(), "safety::slot"))
            return LifetimeCall::None;
        if (name == "make") return LifetimeCall::SlotMake;
        if (name == "as_ptr" || name == "as_mut_ptr") return LifetimeCall::SlotAddress;
        if (name == "write") return LifetimeCall::SlotWrite;
        if (name == "assume_init_ref" || name == "assume_init_mut") return LifetimeCall::SlotBorrow;
        if (name == "assume_init_read") return LifetimeCall::SlotRead;
        if (name == "assume_init" || name == "assume_init_drop") return LifetimeCall::SlotConsume;
        return LifetimeCall::None;
    }
    if (! from_module(*function, "rstd.basic") && ! from_module(*function, "rstd.core"))
        return LifetimeCall::None;
    if (name == "memcpy" || name == "memset" || name == "transmute" || name == "fill") {
        const auto qualified = function->getQualifiedNameAsString();
        if (qualified == "rstd::mem::memcpy") return LifetimeCall::CopyBytes;
        if (qualified == "rstd::mem::memset") return LifetimeCall::FillBytes;
        if (qualified == "rstd::mem::transmute") return LifetimeCall::BitCast;
        if (qualified == "rstd::mem::fill") return LifetimeCall::FillValue;
    }
    const auto* names =
        llvm::dyn_cast<clang::NamespaceDecl>(function->getNonTransparentDeclContext());
    if (! names || ! names->getIdentifier() || names->getName() != "rstd" ||
        ! names->getNonTransparentDeclContext()->isTranslationUnit())
        return LifetimeCall::None;
    if (name == "addressof") return LifetimeCall::Address;
    if (name == "construct_at") return LifetimeCall::Construct;
    if (name == "destroy_at") return LifetimeCall::Destroy;
    if (name == "launder") return LifetimeCall::Launder;
    if (name == "start_lifetime_as") return LifetimeCall::Start;
    if (name == "bit_cast") return LifetimeCall::BitCast;
    return LifetimeCall::None;
}

auto unrestricted_bits(const clang::ASTContext& context, clang::QualType type) -> bool {
    if (type.isNull() || type->isDependentType()) return false;
    if (const auto* vector = type->getAs<clang::VectorType>()) {
        const auto element = vector->getElementType();
        if (context.getTypeSize(type) != context.getTypeSize(element) * vector->getNumElements())
            return false;
        type = element;
    }
    return (type->isIntegerType() && ! type->isBooleanType() &&
            context.hasUniqueObjectRepresentations(type)) ||
           (type->isSpecificBuiltinType(clang::BuiltinType::Float) &&
            context.getTypeSize(type) == 32) ||
           (type->isSpecificBuiltinType(clang::BuiltinType::Double) &&
            context.getTypeSize(type) == 64);
}

auto safe_bit_cast(const clang::ASTContext& context, clang::QualType from, clang::QualType to)
    -> bool {
    return unrestricted_bits(context, from) && unrestricted_bits(context, to);
}

static auto legacy_count(const clang::ASTContext& context, clang::QualType type) -> bool {
    const auto* wrapper =
        llvm::dyn_cast_or_null<clang::ClassTemplateSpecializationDecl>(type->getAsCXXRecordDecl());
    if (! wrapper || ! legacy_type(wrapper, "rstd.core", "Integer")) return false;
    const auto& args = wrapper->getTemplateArgs();
    if (args.size() != 2 || args[0].getKind() != clang::TemplateArgument::Type ||
        args[1].getKind() != clang::TemplateArgument::Type ||
        ! context.hasSameType(args[0].getAsType(), context.getSizeType()))
        return false;
    return legacy_type(args[1].getAsType()->getAsCXXRecordDecl(), "rstd.core", "usize_tag");
}

auto constant_size(const clang::FunctionDecl& function, const clang::Expr* expression)
    -> std::optional<std::uint64_t> {
    if (! expression) return std::nullopt;
    const auto& context = function.getASTContext();
    auto        value   = expression->getIntegerConstantExpr(context);
    if (! value) {
        const auto type = expression->getType();
        if (! type_annotation(type, "safety::count") && ! legacy_count(context, type))
            return std::nullopt;
        clang::Expr::EvalResult result;
        if (! expression->EvaluateAsRValue(result, context) || result.HasSideEffects ||
            ! result.Val.isStruct() || result.Val.getStructNumBases() != 0 ||
            result.Val.getStructNumFields() != 1 || ! result.Val.getStructField(0).isInt())
            return std::nullopt;
        value = result.Val.getStructField(0).getInt();
    }
    if (value->isNegative() || value->getActiveBits() > 64) return std::nullopt;
    return value->getZExtValue();
}

static auto byte_operation(const clang::FunctionDecl& function) -> FunctionOperation {
    using namespace clang::Builtin;
    const auto id   = function.getBuiltinID();
    const auto name = function.getName();
    if (! id && ! function.isExternC() && ! function.isInStdNamespace()) return {};
    auto kind = function.getMemoryFunctionKind();
    if (id == BI__builtin_memcpy_inline) kind = BImemcpy;
    if (id == BI__builtin_memset_inline) kind = BImemset;
    if (! kind && (function.isInStdNamespace() || function.isExternC())) {
        if (name == "memcpy") kind = BImemcpy;
        if (name == "memmove") kind = BImemmove;
        if (name == "memset") kind = BImemset;
    }
    if (! kind && function.isExternC()) {
        if (name == "bcopy") kind = BIbcopy;
        if (name == "bzero") kind = BIbzero;
        if (name == "mempcpy") kind = BImempcpy;
        if (name == "__memcpy_chk") kind = BImemcpy;
        if (name == "__memmove_chk") kind = BImemmove;
        if (name == "__mempcpy_chk") kind = BImempcpy;
        if (name == "__memset_chk") kind = BImemset;
    }
    if (kind != BImemcpy && kind != BImemmove && kind != BImempcpy && kind != BImemset &&
        kind != BIbzero && kind != BIbcopy)
        return {};
    const bool   checked = name.ends_with("_chk");
    const bool   zero    = kind == BIbzero;
    const bool   reverse = kind == BIbcopy;
    const bool   fill    = kind == BImemset || zero;
    ByteOperands args;
    if (zero) args.count = 1;
    if (reverse) std::swap(args.destination, args.source);
    if (checked) args.capacity = 3;
    if (function.getNumParams() != (zero ? 2u : checked ? 4u : 3u)) return {};
    if (! id) {
        const auto& context = function.getASTContext();
        const auto  param   = [&](unsigned i) {
            return function.getParamDecl(i)->getType();
        };
        const auto size = [&](unsigned i) {
            return context.hasSameUnqualifiedType(param(i), context.getSizeType());
        };
        const auto pointer = [&](unsigned i) {
            return param(i)->isPointerType() && param(i)->getPointeeType()->isVoidType();
        };
        if (function.isVariadic() || ! pointer(args.destination) ||
            param(args.destination)->getPointeeType().isConstQualified() ||
            (! fill && (! pointer(args.source) ||
                        ! param(args.source)->getPointeeType().isConstQualified())) ||
            (kind == BImemset && ! context.hasSameUnqualifiedType(param(1), context.IntTy)) ||
            ! size(args.count) || (checked && ! size(args.capacity)))
            return {};
        const auto result = function.getReturnType();
        if ((zero || reverse) ? ! result->isVoidType()
                              : ! context.hasSameUnqualifiedType(result, context.VoidPtrTy))
            return {};
    }
    return { fill ? LifetimeCall::FillBytes : LifetimeCall::CopyBytes,
             args,
             true,
             ! zero && ! reverse && kind != BImempcpy };
}

static auto native_operation(const clang::FunctionDecl& function) -> FunctionOperation {
    if (! function.getIdentifier() || llvm::isa<clang::CXXMethodDecl>(function)) return {};
    const auto id = function.getBuiltinID();
    if (id == clang::Builtin::BI__builtin_launder) return { LifetimeCall::Launder };
    if (id == clang::Builtin::BI__builtin_addressof) return { LifetimeCall::Address };
    if (auto bytes = byte_operation(function); bytes.requires_unsafe) return bytes;
    if (! function.isInStdNamespace() || ! function.getNumParams()) return {};
    const auto name  = function.getName();
    const auto first = function.getParamDecl(0)->getType();
    if (name == "construct_at" && first->isPointerType()) return { LifetimeCall::Construct };
    if (function.getNumParams() != 1) return {};
    if (name == "addressof" && first->isReferenceType()) return { LifetimeCall::Address };
    if (name == "destroy_at" && first->isPointerType()) return { LifetimeCall::Destroy };
    if (name == "launder" && first->isPointerType()) return { LifetimeCall::Launder };
    if (name == "start_lifetime_as" && first->isPointerType()) return { LifetimeCall::Start };
    if (name == "bit_cast")
        return { LifetimeCall::BitCast,
                 {},
                 ! safe_bit_cast(function.getASTContext(),
                                 first.getNonReferenceType(),
                                 function.getReturnType()) };
    return {};
}

namespace
{
struct OperationRule {
    llvm::StringRef name;
    LifetimeCall    lifetime {};
    SequenceCall    sequence {};
    unsigned        indices {};
    RangeCall       range {};
};

constexpr OperationRule rules[] = {
    { "safety::borrow_range", {}, {}, 0, RangeCall::Subrange },
    { "safety::borrow_split", {}, {}, 0, RangeCall::Split },
    { "safety::borrow_part", {}, {}, 0, RangeCall::Part },
    { "safety::disjoint", {}, {}, 2, RangeCall::Disjoint },
    { "safety::copy_bytes", LifetimeCall::CopyBytes, {}, 3 },
    { "safety::fill_bytes", LifetimeCall::FillBytes, {}, 2 },
    { "safety::fill_value", LifetimeCall::FillValue },
    { "safety::read_bits", LifetimeCall::BitCast },
    { "safety::address", LifetimeCall::Address },
    { "safety::construct", LifetimeCall::Construct },
    { "safety::destroy", LifetimeCall::Destroy },
    { "safety::launder", LifetimeCall::Launder },
    { "safety::start_lifetime", LifetimeCall::Start },
    { "safety::slot_make", LifetimeCall::SlotMake },
    { "safety::slot_address", LifetimeCall::SlotAddress },
    { "safety::slot_write", LifetimeCall::SlotWrite },
    { "safety::slot_borrow", LifetimeCall::SlotBorrow },
    { "safety::slot_read", LifetimeCall::SlotRead },
    { "safety::slot_consume", LifetimeCall::SlotConsume },
    { "safety::sequence_empty", {}, SequenceCall::Empty },
    { "safety::sequence_capacity", {}, SequenceCall::WithCapacity, 1 },
    { "safety::sequence_borrow", {}, SequenceCall::Borrow },
    { "safety::sequence_push", {}, SequenceCall::Push },
    { "safety::reserve_additional", {}, SequenceCall::ReserveAdditional, 1 },
    { "safety::reserve_total", {}, SequenceCall::ReserveTotal, 1 },
    { "safety::sequence_clear", {}, SequenceCall::Clear },
    { "safety::sequence_truncate", {}, SequenceCall::Truncate, 1 },
    { "safety::sequence_pop", {}, SequenceCall::Pop },
};

auto rule_for(llvm::StringRef name) -> const OperationRule* {
    for (const auto& rule : rules)
        if (name == rule.name) return &rule;
    return nullptr;
}

auto count_type(clang::QualType type) -> bool {
    type = type.getNonReferenceType();
    return type->isDependentType() || (type->isIntegerType() && ! type->isBooleanType()) ||
           type_annotation(type, "safety::count");
}

auto declared_operation(const clang::FunctionDecl& f,
                        const clang::AnnotateAttr& attr,
                        const OperationRule&       rule) -> FunctionOperation {
    const auto invalid = [](llvm::StringRef message) {
        return FunctionOperation { .error = message };
    };
    if (attr.args_size() != rule.indices) return invalid("wrong number of parameter indices for");
    if (rule.range == RangeCall::Part) {
        const auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(&f);
        if (! method || ! method->isImplicitObjectMemberFunction() || f.getNumParams())
            return invalid("expected an indexed accessor for");
        if (f.isDependentContext()) return {};
        const auto* arguments = f.getTemplateSpecializationArgs();
        if (! arguments || ! arguments->size() ||
            arguments->get(0).getKind() != clang::TemplateArgument::Integral)
            return invalid("expected an indexed method template for");
        const auto& index = arguments->get(0).getAsIntegral();
        if (index.isNegative() || index.getActiveBits() > 32)
            return invalid("invalid component index for");
        return { .argument = static_cast<unsigned>(index.getZExtValue()),
                 .range    = RangeCall::Part };
    }
    unsigned args[3] {};
    for (unsigned i = 0; i < rule.indices; ++i) {
        const auto n = index_argument(f, attr, i);
        if (! n || *n >= f.getNumParams()) return invalid("invalid parameter index for");
        for (unsigned j = 0; j < i; ++j)
            if (args[j] == *n) return invalid("duplicate parameter index for");
        args[i] = *n;
    }
    const auto* method   = llvm::dyn_cast<clang::CXXMethodDecl>(&f);
    const auto* owner    = method ? method->getParent() : nullptr;
    const bool  receiver = method && method->isImplicitObjectMemberFunction();
    const auto  result   = f.getReturnType();
    const auto  param    = [&](unsigned i) {
        return f.getParamDecl(i)->getType();
    };
    const auto same = [&](clang::QualType a, clang::QualType b) {
        return a->isDependentType() || b->isDependentType() ||
               f.getASTContext().hasSameUnqualifiedType(a, b);
    };
    const auto factory = [&] {
        return method && method->isStatic() &&
               (result->isDependentType() || result->getAsCXXRecordDecl() == owner);
    };
    if (rule.range == RangeCall::Disjoint) {
        for (unsigned i = 0; i != 2; ++i) {
            auto type = param(args[i]).getNonReferenceType();
            if (! type->isDependentType() && ! type->isRecordType())
                return invalid("expected two view parameters for");
        }
        return { .argument = args[0], .range = rule.range, .second = args[1] };
    }
    if (rule.range == RangeCall::Subrange || rule.range == RangeCall::Split) {
        const auto start = receiver ? 0u : 1u;
        const auto count = rule.range == RangeCall::Split ? 1u : 2u;
        if (f.getNumParams() != start + count ||
            (! result->isDependentType() && ! result->isRecordType() &&
             ! result->getContainedAutoType()))
            return invalid("expected a source view and range arguments for");
        if (! receiver && ! param(0)->isDependentType() &&
            ! param(0).getNonReferenceType()->isRecordType())
            return invalid("expected a source view for");
        for (unsigned i = start; i != f.getNumParams(); ++i)
            if (! count_type(param(i)))
                return invalid("expected an integer or annotated count for");
        return { .argument = start, .range = rule.range };
    }
    if (rule.indices && ! count_type(param(args[rule.indices - 1])))
        return invalid("expected an integer or annotated count for");
    if (rule.sequence != SequenceCall::None) {
        if (! record_annotation(owner, "safety::sequence"))
            return invalid("expected a sequence method for");
        const bool make =
            rule.sequence == SequenceCall::Empty || rule.sequence == SequenceCall::WithCapacity;
        if (make ? ! factory() : ! receiver)
            return invalid("invalid sequence receiver or result for");
        if (! make && rule.sequence != SequenceCall::Borrow && method->isConst())
            return invalid("expected a mutable sequence for");
        if (rule.sequence == SequenceCall::Borrow && result->isVoidType())
            return invalid("expected a borrowed result for");
        return { .sequence = rule.sequence, .argument = args[0] };
    }
    const auto op = rule.lifetime;
    if (op >= LifetimeCall::SlotMake && op <= LifetimeCall::SlotConsume) {
        if (! record_annotation(owner, "safety::slot") ||
            (op == LifetimeCall::SlotMake ? ! factory() : ! receiver))
            return invalid("invalid slot receiver or factory for");
        if (owner->isDependentContext()) return { op };
        const auto payload = slot_type(owner);
        if (payload.isNull()) return invalid("invalid slot payload for");
        if ((op == LifetimeCall::SlotAddress &&
             (! result->isPointerType() || ! same(result->getPointeeType(), payload))) ||
            ((op == LifetimeCall::SlotBorrow || op == LifetimeCall::SlotWrite) &&
             (! result->isLValueReferenceType() ||
              ! same(result.getNonReferenceType(), payload))) ||
            (op == LifetimeCall::SlotRead && ! same(result, payload)) ||
            (op == LifetimeCall::SlotConsume && ! result->isVoidType() && ! same(result, payload)))
            return invalid("invalid slot result for");
        if ((op == LifetimeCall::SlotWrite || op == LifetimeCall::SlotConsume) && method->isConst())
            return invalid("expected a mutable slot for");
        return { op };
    }
    if (receiver || ! f.getNumParams() ||
        llvm::isa<clang::CXXConstructorDecl, clang::CXXDestructorDecl>(f))
        return invalid("expected a free or static function with arguments for");
    if (op == LifetimeCall::CopyBytes || op == LifetimeCall::FillBytes) {
        const auto dst = param(args[0]);
        const auto src = param(args[1]);
        if (! dst->isDependentType() &&
            (! dst->isPointerType() || dst->getPointeeType().isConstQualified() ||
             dst->getPointeeType()->isFunctionType()))
            return invalid("expected a writable destination pointer for");
        if (op == LifetimeCall::CopyBytes && ! src->isDependentType() && ! src->isPointerType())
            return invalid("expected a source pointer for");
        return { op, { args[0], args[1], args[rule.indices - 1] }, true };
    }
    const auto first = param(0);
    if (op == LifetimeCall::BitCast) {
        if (f.getNumParams() != 1 || result->isVoidType())
            return invalid("invalid representation read for");
    } else if (op == LifetimeCall::FillValue) {
        if (! first->isLValueReferenceType() || first.getNonReferenceType().isConstQualified())
            return invalid("expected a writable reference for");
    } else if (op == LifetimeCall::Address) {
        if (! first->isLValueReferenceType() || ! result->isPointerType() ||
            ! same(first.getNonReferenceType(), result->getPointeeType()))
            return invalid("invalid address operation for");
    } else if (! first->isPointerType() ||
               (op != LifetimeCall::Start && first->getPointeeType()->isVoidType()) ||
               (op == LifetimeCall::Destroy
                    ? ! result->isVoidType()
                    : (! result->isPointerType() ||
                       (op != LifetimeCall::Start &&
                        ! same(first->getPointeeType(), result->getPointeeType()))))) {
        return invalid("invalid object pointer or result for");
    }
    return { op };
}

auto resolve(const clang::FunctionDecl& function) -> FunctionOperation {
    const auto                       native = native_operation(function);
    std::optional<FunctionOperation> tagged;
    const auto                       read = [&](const clang::FunctionDecl& source) {
        for (const auto* decl : source.redecls())
            for (const auto* attr : decl->specific_attrs<clang::AnnotateAttr>()) {
                const auto* rule = rule_for(annotation_name(*attr));
                if (! rule) continue;
                auto parsed = declared_operation(function, *attr, *rule);
                if (tagged && ! tagged->error.empty()) continue;
                if (native.lifetime != LifetimeCall::None) {
                    parsed       = native;
                    parsed.error = "cannot replace a built-in operation with";
                } else if (tagged && *tagged != parsed) {
                    parsed = { .error = "conflicting operation annotations including" };
                }
                tagged = parsed;
            }
    };
    read(function);
    if (! tagged)
        if (const auto* pattern = function.getTemplateInstantiationPattern();
            pattern && pattern != &function)
            read(*pattern);
    if (tagged) return *tagged;
    if (native.lifetime != LifetimeCall::None) return native;
    FunctionOperation result { legacy_lifetime(&function) };
    if (const auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(&function))
        result.sequence = legacy_sequence(*method);
    return result;
}

// A frontend action may nest another action on the same thread. Never retain AST keys across TUs.
thread_local OperationTable* active_operations;
} // namespace

OperationTable::OperationTable(): previous_(std::exchange(active_operations, this)) {
}
OperationTable::~OperationTable() {
    active_operations = previous_;
}

auto operation_for(const clang::FunctionDecl* function) -> FunctionOperation {
    if (! function) return {};
    if (! active_operations) return resolve(*function);
    auto&       cache = active_operations->functions_;
    const auto* key   = function->getCanonicalDecl();
    if (const auto it = cache.find(key); it != cache.end()) return it->second;
    return cache.emplace(key, resolve(*function)).first->second;
}

auto lifetime_call(const clang::FunctionDecl* function) -> LifetimeCall {
    return operation_for(function).lifetime;
}

auto requires_unsafe_memory_call(const clang::FunctionDecl& function) -> bool {
    const auto model = operation_for(&function);
    return model.requires_unsafe || ! model.error.empty();
}

auto annotation_error(const clang::Decl& decl, const clang::AnnotateAttr& attr) -> llvm::StringRef {
    const auto name = annotation_name(attr);
    if (name == "unsafe") return attr.args_size() ? "unexpected arguments for" : "";
    if (! name.starts_with("safety::")) return {};
    const auto* record   = llvm::dyn_cast<clang::CXXRecordDecl>(&decl);
    const auto* function = llvm::dyn_cast<clang::FunctionDecl>(&decl);
    const auto* method   = llvm::dyn_cast<clang::CXXMethodDecl>(&decl);
    const auto* param    = llvm::dyn_cast<clang::ParmVarDecl>(&decl);
    const bool  receiver = method && method->isImplicitObjectMemberFunction();
    if (rule_for(name)) {
        if (! function) return "expected a function for";
        return operation_for(function).error;
    }
    if (name == lifetimes_annotation)
        return record || function ? "" : "expected a class or function for";
    if (name == lifetime_annotation)
        return llvm::isa<clang::FieldDecl>(decl) ? "" : "expected a field for";
    if (name == "safety::borrow_storage" || name == "safety::borrow_transfer") {
        if (! function || ! borrow_transfer(*function, attr))
            return "invalid borrow source or path for";
        return {};
    }
    if (name == "safety::slot" || name == "safety::borrow_carrier") {
        if (! record || (name == "safety::slot" && attr.args_size() != 1))
            return "invalid payload declaration for";
        const auto* spec    = llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(record);
        const auto* pattern = record->getDescribedClassTemplate();
        for (unsigned i = 0; i < attr.args_size(); ++i) {
            const auto index = index_argument(decl, attr, i);
            if (! index || (spec ? *index >= spec->getTemplateArgs().size()
                                 : ! pattern || *index >= pattern->getTemplateParameters()->size()))
                return "invalid template payload index for";
            if (spec) {
                const auto& argument = spec->getTemplateArgs()[*index];
                if (name == "safety::slot" ? argument.getKind() != clang::TemplateArgument::Type
                                           : ! valid_borrow_payload(argument))
                    return "invalid template payload index for";
            }
        }
        if (name == "safety::slot" && spec && spec->isCompleteDefinition() &&
            ! spec->isDependentContext()) {
            const auto  type    = slot_type(record);
            const auto& context = decl.getASTContext();
            if (type.isNull() || ! type->isObjectType() || type->isIncompleteType() ||
                context.getTypeSize(type) !=
                    context.getTypeSize(context.getCanonicalTagType(record)) ||
                context.getTypeAlign(type) >
                    context.getTypeAlign(context.getCanonicalTagType(record)))
                return "slot must match payload size and alignment for";
        }
        return {};
    }
    if (name == "safety::borrow_append") {
        const auto  first   = index_argument(decl, attr);
        const auto* pattern = method ? method->getTemplateInstantiationPattern() : nullptr;
        if (receiver && first && attr.args_size() == 1 &&
            (*first < method->getNumParams() ||
             (*first == method->getNumParams() && pattern && pattern->getNumParams() > *first &&
              pattern->getParamDecl(*first)->isParameterPack())))
            return {};
        return "invalid element parameter index for";
    }
    if (attr.args_size()) return "unexpected arguments for";
    if (name == "safety::count" && record && record->isCompleteDefinition() &&
        ! record->isDependentContext()) {
        if (record->isUnion() || record->getNumBases() || record->field_empty() ||
            std::next(record->field_begin()) != record->field_end() ||
            ! (*record->field_begin())->getType()->isIntegerType())
            return "expected a single integer field for";
        return {};
    }
    if (name == owner_annotation || name == borrowed_annotation || name == "safety::sequence" ||
        name == "safety::lock_guard" || name == "safety::count") {
        if (! record) return "expected a class for";
    } else if (name == retains_annotation || name == "safety::invalidates") {
        if (! param) return "expected a parameter for";
    } else if (name == consumes_annotation || name == preserves_owner_annotation ||
               name == not_invalidating_annotation) {
        if (! param && ! receiver) return "expected a method or parameter for";
    } else if (name == "safety::borrow_element" || name == "safety::borrow_clear") {
        if (! receiver) return "expected an instance method for";
    } else if (name == shared_loan_annotation || name == exclusive_loan_annotation) {
        if (! function) return "expected a function for";
    } else
        return "unknown annotation";
    return {};
}

} // namespace safety_plugin
