module safety;

import std;
import lito.plugin;
import :borrow;
import :effects;
import :object_lifetime;
import :place;

namespace safety_plugin
{
namespace
{

auto slot_type(const clang::CXXRecordDecl* record) -> clang::QualType {
    const auto* specialized =
        llvm::dyn_cast_or_null<clang::ClassTemplateSpecializationDecl>(record);
    if (specialized == nullptr ||
        specialized->getSpecializedTemplate()->getQualifiedNameAsString() !=
            "rstd::mem::maybe_uninit::MaybeUninit")
        return {};
    const auto& argument = specialized->getTemplateArgs().get(0);
    return argument.getKind() == clang::TemplateArgument::Type ? argument.getAsType()
                                                               : clang::QualType {};
}

auto slot_type(clang::QualType type) -> clang::QualType {
    if (type.isNull()) return {};
    if (type->isPointerType() || type->isReferenceType()) type = type->getPointeeType();
    return slot_type(type->getAsCXXRecordDecl());
}

} // namespace

auto lifetime_call(const clang::FunctionDecl* function) -> LifetimeCall {
    if (function == nullptr || function->getIdentifier() == nullptr) return LifetimeCall::None;
    const auto name = function->getName();
    if (const auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(function)) {
        if (slot_type(method->getParent()).isNull()) return LifetimeCall::None;
        if (name == "make") return LifetimeCall::SlotMake;
        if (name == "as_ptr" || name == "as_mut_ptr") return LifetimeCall::SlotAddress;
        if (name == "write") return LifetimeCall::SlotWrite;
        if (name == "assume_init_ref" || name == "assume_init_mut") return LifetimeCall::SlotBorrow;
        if (name == "assume_init_read") return LifetimeCall::SlotRead;
        if (name == "assume_init" || name == "assume_init_drop") return LifetimeCall::SlotConsume;
        return LifetimeCall::None;
    }
    if (function->getBuiltinID() != 0 || function->isInStdNamespace()) {
        if (name == "__builtin_memcpy" || name == "__builtin_memmove" || name == "memcpy" ||
            name == "memmove" || name == "__builtin_memcpy_inline")
            return LifetimeCall::CopyBytes;
        if (name == "__builtin_memset" || name == "__builtin_memset_inline" || name == "memset")
            return LifetimeCall::FillBytes;
    }
    if (name == "memcpy" || name == "memset" || name == "transmute" || name == "fill") {
        const auto* module = function->getOwningModuleForLinkage();
        if (module && (module->getPrimaryModuleInterfaceName() == "rstd.core" ||
                       module->getPrimaryModuleInterfaceName() == "rstd.basic")) {
            const auto qualified = function->getQualifiedNameAsString();
            if (qualified == "rstd::mem::memcpy") return LifetimeCall::CopyBytes;
            if (qualified == "rstd::mem::memset") return LifetimeCall::FillBytes;
            if (qualified == "rstd::mem::transmute") return LifetimeCall::BitCast;
            if (qualified == "rstd::mem::fill") return LifetimeCall::FillValue;
        }
    }
    if (! function->isInStdNamespace()) {
        const auto* names =
            llvm::dyn_cast<clang::NamespaceDecl>(function->getNonTransparentDeclContext());
        if (names == nullptr || names->getName() != "rstd" ||
            ! names->getNonTransparentDeclContext()->isTranslationUnit())
            return LifetimeCall::None;
    }
    if (name == "addressof") return LifetimeCall::Address;
    if (name == "construct_at") return LifetimeCall::Construct;
    if (name == "destroy_at") return LifetimeCall::Destroy;
    if (name == "launder") return LifetimeCall::Launder;
    if (name == "start_lifetime_as") return LifetimeCall::Start;
    if (name == "bit_cast") return LifetimeCall::BitCast;
    return LifetimeCall::None;
}

static auto unrestricted_bits(const clang::ASTContext& context, clang::QualType type) -> bool {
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

auto requires_unsafe_memory_call(const clang::FunctionDecl& function) -> bool {
    if (! function.getIdentifier()) return false;
    if (function.getBuiltinID() == 0 && ! function.isInStdNamespace()) return false;
    const auto operation = lifetime_call(&function);
    if (operation == LifetimeCall::CopyBytes || operation == LifetimeCall::FillBytes) return true;
    if (operation != LifetimeCall::BitCast || function.getNumParams() != 1) return false;
    return ! safe_bit_cast(function.getASTContext(),
                           function.getParamDecl(0)->getType().getNonReferenceType(),
                           function.getReturnType());
}

auto constant_size(const clang::FunctionDecl& function, const clang::Expr* expression)
    -> std::optional<std::uint64_t> {
    if (expression == nullptr) return std::nullopt;
    const auto& context = function.getASTContext();
    auto        value   = expression->getIntegerConstantExpr(context);
    if (! value) {
        expression          = expression->IgnoreUnlessSpelledInSource();
        const auto* wrapper = llvm::dyn_cast_or_null<clang::ClassTemplateSpecializationDecl>(
            expression->getType()->getAsCXXRecordDecl());
        if (wrapper == nullptr ||
            wrapper->getSpecializedTemplate()->getQualifiedNameAsString() != "Integer")
            return std::nullopt;
        const auto* module = wrapper->getOwningModuleForLinkage();
        if (module == nullptr || module->getPrimaryModuleInterfaceName() != "rstd.core")
            return std::nullopt;
        const auto& args = wrapper->getTemplateArgs();
        if (args.size() != 2 || args[0].getKind() != clang::TemplateArgument::Type ||
            args[1].getKind() != clang::TemplateArgument::Type ||
            ! context.hasSameType(args[0].getAsType(), context.getSizeType()))
            return std::nullopt;
        const auto* tag = args[1].getAsType()->getAsCXXRecordDecl();
        if (tag == nullptr || tag->getQualifiedNameAsString() != "usize_tag" ||
            tag->getOwningModuleForLinkage() != module)
            return std::nullopt;
        if (const auto* cast = llvm::dyn_cast<clang::CXXFunctionalCastExpr>(expression);
            cast != nullptr && cast->getCastKind() == clang::CK_ConstructorConversion)
            expression = cast->getSubExpr();
        const auto* construct = llvm::dyn_cast<clang::CXXConstructExpr>(expression);
        if (construct == nullptr || construct->getNumArgs() != 1 ||
            ! construct->getArg(0)->getType()->isIntegerType())
            return std::nullopt;
        value = construct->getArg(0)->getIntegerConstantExpr(context);
        if (! value || value->getActiveBits() > context.getTypeSize(context.getSizeType()))
            return std::nullopt;
    }
    if (value->isNegative() || value->getActiveBits() > 64) return std::nullopt;
    return value->getZExtValue();
}

namespace
{

auto placement(const clang::CXXNewExpr& expression) -> const clang::Expr* {
    const auto* function = expression.getOperatorNew();
    if (expression.isArray() || function == nullptr || expression.getNumPlacementArgs() != 1 ||
        ! function->isReservedGlobalPlacementOperator())
        return nullptr;
    return expression.getPlacementArg(0);
}

auto peel(const clang::Expr* expression) -> const clang::Expr* {
    while (expression != nullptr) {
        expression = expression->IgnoreParens();
        if (const auto* cleanup = llvm::dyn_cast<clang::ExprWithCleanups>(expression))
            expression = cleanup->getSubExpr();
        else if (const auto* temporary = llvm::dyn_cast<clang::CXXBindTemporaryExpr>(expression))
            expression = temporary->getSubExpr();
        else
            break;
    }
    return expression;
}

auto opaque_construction(const clang::Expr& expression) -> bool {
    const auto* construct = llvm::dyn_cast<clang::CXXConstructExpr>(&expression);
    return construct == nullptr || ! construct->getConstructor()->isTrivial();
}

auto placement_change(const clang::CXXNewExpr& allocation) -> ObjectChange {
    return allocation.hasInitializer() &&
                   (allocation.getAllocatedType()->isScalarType() ||
                    opaque_construction(*allocation.getInitializer()) ||
                    allocation.getInitializationStyle() != clang::CXXNewInitializationStyle::None)
               ? ObjectChange::BeginLive
               : ObjectChange::BeginUninitialized;
}

auto byte_element(clang::QualType type) -> bool {
    if (type.isNull()) return false;
    if (type->isSpecificBuiltinType(clang::BuiltinType::UChar)) return true;
    const auto* enumeration = type->getAs<clang::EnumType>();
    return enumeration != nullptr && enumeration->getDecl()->getName() == "byte" &&
           enumeration->getDecl()->isInStdNamespace();
}

auto static_size(const clang::ASTContext& context, clang::QualType type) -> std::int64_t {
    if (type.isNull() || type->isDependentType() || type->isIncompleteType() ||
        type->isFunctionType() || type->isVariablyModifiedType())
        return 0;
    return context.getTypeSizeInChars(type).getQuantity();
}

auto local_object(const clang::FunctionDecl& function, const Place& place) -> bool {
    const auto* object = llvm::dyn_cast_or_null<clang::VarDecl>(place.root);
    return object != nullptr && object->getDeclContext() == &function &&
           object->hasLocalStorage() && ! object->getType()->isReferenceType() &&
           ! place.indirect && std::ranges::none_of(place.path, &Projection::is_unknown_index);
}

auto matches_type(const clang::ASTContext& context, clang::QualType first, clang::QualType second)
    -> bool {
    return ! first.isNull() && ! second.isNull() && context.hasSameUnqualifiedType(first, second);
}

auto type_for_call(const Call& call, LifetimeCall operation) -> clang::QualType {
    if (operation == LifetimeCall::SlotBorrow || operation == LifetimeCall::SlotRead ||
        operation == LifetimeCall::SlotWrite || operation == LifetimeCall::SlotConsume)
        return call.receiver == nullptr ? clang::QualType {} : slot_type(call.receiver->getType());
    if (operation == LifetimeCall::Start) return call.function->getReturnType()->getPointeeType();
    if (call.arguments.empty()) return {};
    return call.arguments.front()->getType()->getPointeeType();
}

auto is_slot_borrow(LifetimeCall operation) -> bool {
    return operation == LifetimeCall::SlotBorrow || operation == LifetimeCall::SlotWrite;
}

auto signed_constant(const clang::FunctionDecl& function, const clang::Expr* expression)
    -> std::optional<std::int64_t> {
    const auto value = expression->getIntegerConstantExpr(function.getASTContext());
    if (! value ||
        (value->isUnsigned() ? value->getActiveBits() > 63 : value->getSignificantBits() > 64))
        return std::nullopt;
    return value->getExtValue();
}

auto potentially_overlapping(const Place& place) -> bool {
    return std::ranges::any_of(place.path, [](const Projection& projection) {
        const auto* field = projection.field;
        return field != nullptr &&
               (field->getParent()->isUnion() || field->hasAttr<clang::NoUniqueAddressAttr>());
    });
}

auto object_type_key(clang::ASTContext& context, clang::QualType type) -> std::string {
    if (type.isNull() || type->isDependentType()) return {};
    type     = context.getCanonicalType(type).getUnqualifiedType();
    auto usr = lito::plugin::type_usr(type, context);
    if (usr.empty()) return {};
    if (const auto* tag_type = type->getAs<clang::TagType>()) {
        const auto* module = tag_type->getDecl()->getOwningModuleForLinkage();
        if (module != nullptr && module->isNamedModule()) {
            auto name = module->getTopLevelModuleName();
            return std::format("module {}:{} {}", name.size(), name.str(), usr.str().str());
        }
    }
    return usr.str().str();
}

auto lookup_objects(const EffectIndex& effects, const clang::FunctionDecl* function)
    -> const ObjectEffects* {
    if (function == nullptr) return nullptr;
    if (const auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(function);
        method != nullptr && method->isVirtual())
        return nullptr;
    const auto summary = effects.objects.find(effect_symbol(*function));
    return summary == effects.objects.end() ? nullptr : &summary->second;
}

auto has_transitions(const ObjectEffects& summary) -> bool {
    const auto nonempty = [](const auto& path) {
        return ! path.empty();
    };
    return std::ranges::any_of(summary.normal, nonempty) ||
           std::ranges::any_of(summary.exceptional, nonempty);
}

auto target_expression(const clang::Expr* expression) -> const clang::Expr* {
    expression = peel(expression);
    if (expression == nullptr) return nullptr;
    expression      = expression->IgnoreParenCasts();
    const auto call = call_from(*expression);
    if (lifetime_call(call.function) == LifetimeCall::Address && ! call.arguments.empty())
        return target_expression(call.arguments.front());
    if (const auto* invocation = llvm::dyn_cast<clang::CallExpr>(expression);
        invocation != nullptr && value_category_cast(*invocation))
        return target_expression(invocation->getArg(0));
    if (const auto* unary = llvm::dyn_cast<clang::UnaryOperator>(expression);
        unary != nullptr && unary->getOpcode() == clang::UO_AddrOf)
        return target_expression(unary->getSubExpr());
    return expression;
}

auto alias_input(const clang::ParmVarDecl& parameter) -> bool {
    const auto type = parameter.getType();
    return type->isPointerType() ||
           (type->isReferenceType() && ! type->getPointeeType()->isPointerType());
}

auto object_source(const clang::FunctionDecl& function, const clang::Expr* expression)
    -> std::optional<RelativePlace> {
    const auto* input = target_expression(expression);
    const auto  place = resolve_place(function, input, PlaceKind::Storage);
    if (const auto* parameter = llvm::dyn_cast_or_null<clang::ParmVarDecl>(place.root)) {
        if (! alias_input(*parameter)) return std::nullopt;
        // A by-value pointer's own slot is local to the callee.
        if (parameter->getType()->isPointerType() && local_variable(input) == parameter) {
            const auto* original = peel(expression)->IgnoreParenCasts();
            const auto* unary    = llvm::dyn_cast<clang::UnaryOperator>(original);
            if ((unary != nullptr && unary->getOpcode() == clang::UO_AddrOf) ||
                lifetime_call(call_from(*original).function) == LifetimeCall::Address)
                return std::nullopt;
        }
    }
    return relative_source(function, place);
}

auto mentions_input(const clang::FunctionDecl& function, const clang::Expr* expression) -> bool {
    auto pending = llvm::SmallVector<const clang::Stmt*, 8> { expression };
    while (! pending.empty()) {
        const auto* node = pending.pop_back_val();
        if (node == nullptr) continue;
        if (llvm::isa<clang::CXXThisExpr>(node)) return true;
        if (const auto* ref = llvm::dyn_cast<clang::DeclRefExpr>(node)) {
            if (const auto* parameter = llvm::dyn_cast<clang::ParmVarDecl>(ref->getDecl());
                parameter != nullptr && parameter->getDeclContext() == &function &&
                alias_input(*parameter))
                return true;
        }
        for (const auto* child : node->children()) pending.push_back(child);
    }
    return false;
}

auto replaced_inputs(const clang::FunctionDecl& function, const clang::CFG& cfg) -> std::set<int> {
    auto       result = std::set<int> {};
    const auto mark   = [&](const clang::Expr* use) {
        if (const auto* variable = local_variable(use);
            variable != nullptr && variable->getDeclContext() == &function &&
            variable->getType().getNonReferenceType()->isPointerType())
            if (const auto* parameter = llvm::dyn_cast<clang::ParmVarDecl>(variable))
                result.insert(static_cast<int>(parameter->getFunctionScopeIndex()));
    };
    for (const auto* block : cfg)
        for (const auto& element : *block) {
            const auto item = element.getAs<clang::CFGStmt>();
            if (! item) continue;
            const auto* statement = item->getStmt();
            if (const auto* binary = llvm::dyn_cast<clang::BinaryOperator>(statement);
                binary != nullptr && binary->isAssignmentOp())
                mark(binary->getLHS());
            if (const auto* unary = llvm::dyn_cast<clang::UnaryOperator>(statement);
                unary != nullptr && unary->isIncrementDecrementOp())
                mark(unary->getSubExpr());
            const auto call = call_from(*statement);
            if (call.function == nullptr) continue;
            for (unsigned i = 0;
                 i < std::min<std::size_t>(call.arguments.size(), call.function->getNumParams());
                 ++i) {
                auto type = call.function->getParamDecl(i)->getType();
                if (type->isReferenceType() && type->getPointeeType()->isPointerType() &&
                    ! type->getPointeeType().isConstQualified())
                    mark(call.arguments[i]);
            }
        }
    return result;
}

} // namespace

auto exceptional_call_edge(const clang::CFGBlock&                block,
                           const clang::CFGBlock::AdjacentBlock& edge,
                           const clang::CFGBlock&                exit) -> bool {
    if (block.getTerminatorStmt() != nullptr || block.empty() || block.succ_size() < 2 ||
        &*block.succ_rbegin() != &edge)
        return false;
    const auto* target = edge.getReachableBlock();
    const auto  call   = block.back().getAs<clang::CFGStmt>();
    return call && llvm::isa<clang::CallExpr>(call->getStmt()) &&
           (target == &exit || (target != nullptr && llvm::isa_and_nonnull<clang::CXXTryStmt>(
                                                         target->getTerminatorStmt())));
}

auto can_unwind(const clang::CFGElement& element) -> bool {
    const auto  item = element.getAs<clang::CFGStmt>();
    const auto* call = item ? llvm::dyn_cast<clang::CallExpr>(item->getStmt()) : nullptr;
    if (call == nullptr) return true;
    if (const auto* callee = call->getDirectCallee())
        if (const auto* type = callee->getType()->getAs<clang::FunctionProtoType>();
            type && type->isNothrow())
            return false;
    // Clang models a scalar pseudo-destructor as a call, which can get an EH edge.
    return ! llvm::isa<clang::CXXPseudoDestructorExpr>(call->getCallee()->IgnoreParenImpCasts());
}

auto throwing_constructors(const clang::FunctionDecl& function, const clang::CFG& cfg)
    -> std::unordered_map<const clang::Stmt*, const clang::CFGBlock*> {
    auto handlers = std::unordered_map<const clang::Stmt*, const clang::CFGBlock*> {};
    if (! function.getASTContext().getLangOpts().CXXExceptions) return handlers;
    auto dispatches = std::unordered_map<const clang::Stmt*, const clang::CFGBlock*> {};
    for (const auto* block : cfg.try_blocks())
        dispatches.emplace(block->getTerminatorStmt(), block);
    auto& context = function.getASTContext();
    for (const auto* block : cfg)
        for (const auto& element : *block) {
            const auto  item = element.getAs<clang::CFGStmt>();
            const auto* construct =
                item ? llvm::dyn_cast<clang::CXXConstructExpr>(item->getStmt()) : nullptr;
            if (construct == nullptr || construct->getConstructor()
                                            ->getType()
                                            ->castAs<clang::FunctionProtoType>()
                                            ->isNothrow())
                continue;
            const auto* handler = &cfg.getExit();
            if (! dispatches.empty()) {
                const clang::Stmt* child = construct;
                while (child != nullptr) {
                    const auto parents = context.getParents(*child);
                    if (parents.size() != 1) break;
                    const auto* parent = parents[0].get<clang::Stmt>();
                    if (const auto* statement = llvm::dyn_cast_or_null<clang::CXXTryStmt>(parent);
                        statement != nullptr && statement->getTryBlock() == child) {
                        if (const auto found = dispatches.find(statement);
                            found != dispatches.end())
                            handler = found->second;
                        break;
                    }
                    child = parent;
                }
            }
            handlers.emplace(construct, handler);
        }
    return handlers;
}

auto extract_object_flow(const clang::FunctionDecl& function, const clang::CFG& cfg) -> ObjectFlow {
    auto flow = ObjectFlow {};
    if (! llvm::isa<clang::CXXMethodDecl>(function) &&
        llvm::none_of(function.parameters(), [](const auto* param) {
            return alias_input(*param);
        })) {
        flow.normal.emplace_back();
        flow.exceptional.emplace_back();
        return flow;
    }
    const auto rebound = replaced_inputs(function, cfg);
    auto       add     = [&](const clang::Expr* expression,
                             clang::QualType    type,
                             ObjectChange       change,
                             bool               slot_payload,
                             bool               requires_live) -> std::optional<ObjectStep> {
        const auto* input = target_expression(expression);
        auto        place = object_source(function, expression);
        if (! place || rebound.contains(place->root)) {
            flow.unknown |= mentions_input(function, input);
            return std::nullopt;
        }
        auto key = object_type_key(function.getASTContext(), type);
        if (key.empty()) {
            flow.unknown = true;
            return std::nullopt;
        }
        return ObjectStep { ObjectTransition {
            std::move(*place), std::move(key), change, slot_payload, requires_live } };
    };
    auto step = [&](const clang::CFGElement& element,
                    bool                     exceptional) -> std::optional<ObjectStep> {
        if (const auto allocator = element.getAs<clang::CFGNewAllocator>()) {
            const auto* allocation = allocator->getAllocatorExpr();
            return add(placement(*allocation),
                       allocation->getAllocatedType(),
                       ObjectChange::End,
                       false,
                       false);
        }
        const auto item = element.getAs<clang::CFGStmt>();
        if (! item) return std::nullopt;
        const auto* statement = item->getStmt();
        if (const auto* allocation = llvm::dyn_cast<clang::CXXNewExpr>(statement))
            return add(placement(*allocation),
                       allocation->getAllocatedType(),
                       placement_change(*allocation),
                       false,
                       false);
        const auto* invocation = llvm::dyn_cast<clang::CallExpr>(statement);
        if (invocation == nullptr || value_category_cast(*invocation)) return std::nullopt;
        const auto call      = call_from(*invocation);
        const auto operation = lifetime_call(call.function);
        if (operation == LifetimeCall::Construct || operation == LifetimeCall::SlotWrite)
            return add(call.receiver != nullptr ? call.receiver : call.arguments.front(),
                       type_for_call(call, operation),
                       exceptional ? ObjectChange::End : ObjectChange::BeginLive,
                       call.receiver != nullptr,
                       false);
        if (operation == LifetimeCall::Destroy || operation == LifetimeCall::SlotConsume ||
            operation == LifetimeCall::SlotRead || operation == LifetimeCall::SlotBorrow)
            return add(call.receiver != nullptr ? call.receiver : call.arguments.front(),
                       type_for_call(call, operation),
                       operation == LifetimeCall::Destroy || operation == LifetimeCall::SlotConsume
                           ? ObjectChange::End
                           : ObjectChange::RequireLive,
                       call.receiver != nullptr,
                       true);
        if (operation != LifetimeCall::None) {
            if (operation == LifetimeCall::Start || operation == LifetimeCall::CopyBytes ||
                operation == LifetimeCall::FillBytes || operation == LifetimeCall::FillValue)
                flow.unknown |=
                    ! call.arguments.empty() && mentions_input(function, call.arguments.front());
            return std::nullopt;
        }
        if (const auto* destructor =
                llvm::dyn_cast_or_null<clang::CXXDestructorDecl>(call.function))
            return add(call.receiver,
                       destructor->getFunctionObjectParameterType(),
                       ObjectChange::End,
                       false,
                       true);
        if (const auto* pseudo = llvm::dyn_cast<clang::CXXPseudoDestructorExpr>(
                invocation->getCallee()->IgnoreParenImpCasts()))
            return add(
                pseudo->getBase(), pseudo->getDestroyedType(), ObjectChange::End, false, true);
        if (call.function == nullptr) {
            flow.unknown |= mentions_input(function, invocation);
            return std::nullopt;
        }
        auto edge = summary_call(function, call);
        edge.arguments.clear();
        auto bind = [&](int root) {
            const auto* operand = argument_for(call, root);
            auto        place   = object_source(function, operand);
            if (place && ! rebound.contains(place->root))
                edge.arguments.emplace(root, std::move(*place));
            else
                flow.unknown |= mentions_input(function, target_expression(operand));
        };
        bind(-1);
        for (unsigned i = 0;
             i < std::min<std::size_t>(call.arguments.size(), call.function->getNumParams());
             ++i)
            if (alias_input(*call.function->getParamDecl(i))) bind(static_cast<int>(i));
        if (edge.arguments.empty()) return std::nullopt;
        return ObjectStep { std::move(edge), exceptional };
    };

    using Path = std::vector<ObjectStep>;
    struct State {
        const clang::CFGBlock* block;
        Path                   path;
    };
    const auto     handlers  = throwing_constructors(function, cfg);
    auto           states    = std::vector<std::vector<Path>>(cfg.getNumBlockIDs());
    auto           pending   = std::vector<State> {};
    constexpr auto max_paths = 8;
    constexpr auto max_steps = 16;
    const auto     insert    = [&](std::vector<Path>& paths, const Path& path) {
        if (llvm::is_contained(paths, path)) return false;
        if (paths.size() == max_paths) {
            flow.unknown = true;
            return false;
        }
        paths.push_back(path);
        return true;
    };
    const auto append = [&](Path& path, std::optional<ObjectStep> operation) {
        if (! operation) return;
        if (path.size() == max_steps)
            flow.unknown = true;
        else
            path.push_back(std::move(*operation));
    };
    const auto propagate = [&](const clang::CFGBlock& next, const Path& path, bool unwind) {
        if (&next == &cfg.getExit()) {
            insert(unwind ? flow.exceptional : flow.normal, path);
        } else if (insert(states[next.getBlockID()], path)) {
            pending.push_back({ &next, path });
        }
    };
    propagate(cfg.getEntry(), {}, false);
    while (! pending.empty()) {
        auto state = std::move(pending.back());
        pending.pop_back();
        const auto& block          = *state.block;
        auto        path           = std::move(state.path);
        auto        before_last    = path;
        bool        explicit_throw = false;
        auto        remaining      = block.size();
        for (const auto& element : block) {
            if (const auto item = element.getAs<clang::CFGStmt>()) {
                const auto* statement = item->getStmt();
                explicit_throw |= llvm::isa<clang::CXXThrowExpr>(statement);
                if (const auto handler = handlers.find(statement); handler != handlers.end())
                    propagate(*handler->second, path, true);
            }
            if (--remaining == 0) before_last = path;
            append(path, step(element, false));
        }
        for (const auto& edge : block.succs()) {
            const auto* target = edge.getReachableBlock();
            if (target == nullptr) continue;
            if (exceptional_call_edge(block, edge, cfg.getExit())) {
                if (! can_unwind(block.back())) continue;
                auto unwind = before_last;
                append(unwind, step(block.back(), true));
                propagate(*target, unwind, true);
            } else {
                const auto* dispatch =
                    llvm::dyn_cast_or_null<clang::CXXTryStmt>(block.getTerminatorStmt());
                if (! block.hasNoReturnElement() || explicit_throw)
                    propagate(*target, path, explicit_throw || dispatch != nullptr);
            }
        }
    }
    return flow;
}

auto has_object_lifetime_operations(const clang::FunctionDecl& function, const EffectIndex& effects)
    -> bool {
    auto pending = llvm::SmallVector<const clang::Stmt*, 32> { function.getBody() };
    while (! pending.empty()) {
        const auto* statement = pending.pop_back_val();
        if (statement == nullptr) continue;
        if (const auto* call = llvm::dyn_cast<clang::CallExpr>(statement)) {
            const auto* callee = call->getDirectCallee();
            if (lifetime_call(callee) != LifetimeCall::None) return true;
            if (const auto* summary = lookup_objects(effects, callee);
                summary != nullptr && has_transitions(*summary))
                return true;
        }
        if (const auto* allocation = llvm::dyn_cast<clang::CXXNewExpr>(statement);
            allocation != nullptr && placement(*allocation) != nullptr)
            return true;
        if (llvm::isa<clang::BuiltinBitCastExpr, clang::CXXPseudoDestructorExpr>(statement))
            return true;
        if (const auto* declaration = llvm::dyn_cast<clang::DeclStmt>(statement))
            for (const auto* item : declaration->decls())
                if (const auto* variable = llvm::dyn_cast<clang::VarDecl>(item);
                    variable != nullptr &&
                    (! slot_type(variable->getType()).isNull() ||
                     (variable->getType()->isArrayType() &&
                      byte_element(
                          function.getASTContext().getBaseElementType(variable->getType())))))
                    return true;
        for (const auto* child : statement->children()) pending.push_back(child);
    }
    return false;
}

auto object_borrow_origin(const clang::FunctionDecl& function, const clang::Expr& expression)
    -> std::optional<Place> {
    const auto* expr = peel(&expression);
    const auto  call = call_from(*expr);
    if (call.receiver == nullptr || ! is_slot_borrow(lifetime_call(call.function)))
        return std::nullopt;
    auto place = resolve_place(function, call.receiver, PlaceKind::Storage);
    return place ? std::optional<Place>(std::move(place)) : std::nullopt;
}

auto ObjectLifetime::same_position(const Address& first, const Address& second) -> bool {
    return first.place == second.place && first.offset == second.offset &&
           first.slot_payload == second.slot_payload;
}

auto ObjectLifetime::at_offset(Targets                    targets,
                               const clang::FunctionDecl& function,
                               const clang::Expr*         index,
                               clang::QualType            element,
                               bool                       negate) const -> Targets {
    auto       value = signed_constant(function, index);
    const auto width = static_size(function.getASTContext(), element);
    if (! value || width == 0 || (negate && *value == std::numeric_limits<std::int64_t>::min()))
        return {};
    if (negate) *value = -*value;
    std::int64_t delta;
    if (__builtin_mul_overflow(*value, width, &delta)) return {};
    auto shifted = Targets {};
    for (auto& target : targets) {
        auto& address = target.address;
        // Bound the number of offsets materialized through loop-carried pointer bindings.
        if (address.offset_steps == 4 ||
            __builtin_add_overflow(address.offset, delta, &address.offset))
            continue;
        ++address.offset_steps;
        shifted.push_back(std::move(target));
    }
    return shifted;
}

auto ObjectLifetime::lvalue(const clang::FunctionDecl& function,
                            const clang::Expr*         expression) const -> Targets {
    expression = peel(expression);
    if (expression == nullptr) return {};
    expression = expression->IgnoreParenImpCasts();
    if (const auto* variable = local_variable(expression);
        variable != nullptr && variable->getType()->isReferenceType()) {
        auto result = Targets {};
        for (const auto& binding : bindings_)
            if (binding.variable == variable) result.push_back(binding.target);
        if (! result.empty()) return result;
    }
    if (const auto* dereference = llvm::dyn_cast<clang::UnaryOperator>(expression);
        dereference != nullptr && dereference->getOpcode() == clang::UO_Deref)
        return address_of(function, dereference->getSubExpr());
    if (const auto* subscript = llvm::dyn_cast<clang::ArraySubscriptExpr>(expression)) {
        auto pointers = address_of(function, subscript->getBase());
        if (! pointers.empty())
            return at_offset(
                std::move(pointers), function, subscript->getIdx(), subscript->getType(), false);
    }
    const auto& context = function.getASTContext();
    auto        place   = resolve_place(function, expression, PlaceKind::Storage);
    if (! local_object(function, place)) return {};
    const auto type = expression->getType();
    const auto size = static_size(context, type);
    if (size <= 0) return {};
    const auto* declaration = place.path.empty() ? place.root : place.path.back().field;
    const auto  alignment   = declaration != nullptr ? context.getDeclAlign(declaration)
                                                     : context.getTypeAlignInChars(type);
    const auto  raw         = type->isArrayType() && byte_element(context.getBaseElementType(type));
    const auto* variable    = llvm::dyn_cast<clang::VarDecl>(place.root);
    const bool  initialized =
        variable != nullptr && ! llvm::isa<clang::ParmVarDecl>(variable) && variable->hasInit();
    return { Target { Address { std::move(place),
                                0,
                                size,
                                alignment.getQuantity(),
                                raw ? clang::QualType {} : type,
                                initialized,
                                raw } } };
}

auto ObjectLifetime::address_of(const clang::FunctionDecl& function,
                                const clang::Expr*         expression) const -> Targets {
    expression = peel(expression);
    if (expression == nullptr) return {};
    if (const auto* cast = llvm::dyn_cast<clang::CastExpr>(expression)) {
        if (cast->getCastKind() == clang::CK_NoOp || cast->getType()->isPointerType() ||
            cast->getType()->isArrayType())
            return address_of(function, cast->getSubExpr());
        return lvalue(function, cast->getSubExpr());
    }
    if (const auto* variable = local_variable(expression);
        variable != nullptr &&
        (variable->getType()->isPointerType() || variable->getType()->isReferenceType())) {
        auto result = Targets {};
        for (const auto& binding : bindings_)
            if (binding.variable == variable) result.push_back(binding.target);
        return result;
    }
    if (const auto* choice = llvm::dyn_cast<clang::ConditionalOperator>(expression)) {
        auto result = address_of(function, choice->getTrueExpr());
        for (auto& target : address_of(function, choice->getFalseExpr()))
            if (! llvm::is_contained(result, target)) result.push_back(std::move(target));
        return result;
    }
    if (const auto* address = llvm::dyn_cast<clang::UnaryOperator>(expression);
        address != nullptr && address->getOpcode() == clang::UO_AddrOf)
        return lvalue(function, address->getSubExpr());
    if (const auto* binary = llvm::dyn_cast<clang::BinaryOperator>(expression)) {
        if (binary->getOpcode() == clang::BO_Comma) return address_of(function, binary->getRHS());
        if (binary->getOpcode() == clang::BO_Add || binary->getOpcode() == clang::BO_Sub) {
            auto* pointer = binary->getLHS();
            auto* index   = binary->getRHS();
            if (! pointer->getType()->isPointerType() && binary->getOpcode() == clang::BO_Add)
                std::swap(pointer, index);
            if (pointer->getType()->isPointerType() &&
                index->getType()->isIntegralOrEnumerationType())
                return at_offset(address_of(function, pointer),
                                 function,
                                 index,
                                 pointer->getType()->getPointeeType(),
                                 binary->getOpcode() == clang::BO_Sub);
        }
    }
    if (const auto* allocation = llvm::dyn_cast<clang::CXXNewExpr>(expression))
        return address_of(function, placement(*allocation));
    if (const auto call = call_from(*expression); call.function != nullptr) {
        auto operation = lifetime_call(call.function);
        if (operation == LifetimeCall::SlotAddress || is_slot_borrow(operation)) {
            auto result = lvalue(function, call.receiver);
            for (auto& target : result) {
                target.address.declared_type       = {};
                target.address.initialized_storage = false;
                target.address.implicit_objects    = false;
                target.address.slot_payload        = true;
                target.pinned                      = is_slot_borrow(operation);
            }
            return result;
        }
        if (! call.arguments.empty()) {
            if (operation == LifetimeCall::Address) return lvalue(function, call.arguments.front());
            if (operation == LifetimeCall::Construct || operation == LifetimeCall::Launder ||
                operation == LifetimeCall::Start) {
                auto result = address_of(function, call.arguments.front());
                for (auto& target : result) target.stale = {};
                return result;
            }
        }
    }
    if (expression->getType()->isArrayType()) return lvalue(function, expression);
    return {};
}

auto ObjectLifetime::bind(const clang::FunctionDecl& function,
                          const clang::VarDecl&      variable,
                          const clang::Expr*         value) -> void {
    const auto type = variable.getType();
    if (! variable.hasLocalStorage() || (! type->isPointerType() && ! type->isReferenceType()))
        return;
    auto addresses = address_of(function, value);
    if (addresses.empty() && type->isReferenceType()) addresses = lvalue(function, value);
    std::erase_if(bindings_, [&](const auto& binding) {
        return binding.variable == &variable;
    });
    for (auto& target : addresses) bindings_.push_back({ &variable, std::move(target) });
}

auto ObjectLifetime::state_at(const Address& address, clang::QualType type) const
    -> std::vector<Object> {
    auto result = std::vector<Object> {};
    for (const auto& object : objects_)
        if (same_position(address, object.address) ||
            (object.status == Status::StorageEnded && covers(object.address.place, address.place)))
            result.push_back(object);
    if (! result.empty()) return result;
    if (! address.declared_type.isNull()) {
        const auto& context = address.place.root->getASTContext();
        const auto* array   = context.getAsArrayType(address.declared_type);
        if (array != nullptr) {
            auto element = array->getElementType();
            if (matches_type(context, element, type)) {
                const auto size = static_size(context, element);
                if (size > 0 && address.offset >= 0 && address.offset < address.size &&
                    address.offset % size == 0)
                    return { { address, element, Status::Live, {} } };
            }
        }
        if (address.offset == 0) return { { address, address.declared_type, Status::Live, {} } };
    }
    result.push_back({ address, type, Status::Empty, {} });
    return result;
}

auto ObjectLifetime::usable(const clang::FunctionDecl& function,
                            const Target&              target,
                            clang::QualType            type,
                            bool                       read,
                            SafetyProblem              problem,
                            clang::SourceLocation      location,
                            SafetyDiagnostic           diagnose) const -> bool {
    const auto& address = target.address;
    if (target.stale.isValid() && problem != SafetyProblem::Launder) {
        diagnose(problem, location, target.stale);
        return false;
    }
    const auto& context = function.getASTContext();
    const auto  width   = static_size(context, type);
    if (width <= 0) return true;
    if (address.offset < 0 || address.offset > address.size ||
        width > address.size - address.offset) {
        diagnose(SafetyProblem::ObjectStorage, location, address.place.root->getLocation());
        return false;
    }
    const auto representation =
        byte_element(type) ||
        (type->isArrayType() && byte_element(context.getBaseElementType(type)));
    for (const auto& possible : state_at(address, type)) {
        if (possible.status != Status::StorageEnded && problem != SafetyProblem::Launder &&
            representation)
            continue;
        if ((possible.status == Status::Live ||
             (! read && possible.status == Status::Uninitialized)) &&
            matches_type(context, type, possible.type))
            continue;
        if (possible.transition.isInvalid() && ! address.declared_type.isNull() &&
            problem != SafetyProblem::Launder)
            continue;
        if (possible.status == Status::Empty && possible.transition.isInvalid() &&
            address.implicit_objects && type->isScalarType() &&
            (problem == SafetyProblem::Launder || ! read || address.initialized_storage))
            continue;
        diagnose(problem,
                 location,
                 possible.transition.isValid() ? possible.transition
                                               : address.place.root->getLocation());
        return false;
    }
    return true;
}

auto ObjectLifetime::change(const clang::FunctionDecl& function,
                            const Target&              target,
                            clang::QualType            type,
                            Status                     status,
                            clang::SourceLocation      transition,
                            InvalidatePlace            invalidate) -> void {
    const auto& address  = target.address;
    const auto  width    = static_size(function.getASTContext(), type);
    auto        affected = [&](const auto& candidate, clang::QualType candidate_type) {
        if (overlap(address.place, candidate.place) == Overlap::Disjoint) return false;
        if (status == Status::StorageEnded) return true;
        if (address.slot_payload != candidate.slot_payload) return false;
        if (address.place != candidate.place) return true;
        const auto candidate_width = static_size(function.getASTContext(), candidate_type);
        if (width <= 0 || candidate_width <= 0) return address.offset == candidate.offset;
        return candidate.offset < address.offset + width &&
               address.offset < candidate.offset + candidate_width;
    };
    auto saved = std::vector<Object> {};
    for (const auto& object : objects_)
        if (affected(object.address, object.type) && ! same_position(address, object.address))
            saved.push_back({ object.address,
                              object.type,
                              status == Status::StorageEnded ? Status::StorageEnded : Status::Empty,
                              transition });
    std::erase_if(objects_, [&](const auto& object) {
        return affected(object.address, object.type);
    });
    objects_.insert(objects_.end(), saved.begin(), saved.end());
    invalidate(address.place, transition);
    for (auto& binding : bindings_) {
        auto& prior = binding.target;
        if (prior.stale.isValid() ||
            ! affected(prior.address, binding.variable->getType()->getPointeeType()))
            continue;
        if (status == Status::StorageEnded || prior.pinned ||
            potentially_overlapping(prior.address.place) ||
            (! prior.address.declared_type.isNull() &&
             prior.address.declared_type.isConstQualified()))
            prior.stale = transition;
    }
    objects_.push_back({ address, type, status, transition });
}

auto ObjectLifetime::merge(const ObjectLifetime& incoming) -> bool {
    auto changed  = false;
    auto baseline = objects_;
    auto insert   = [&](const Object& object) {
        if (std::ranges::none_of(objects_, [&](const auto& previous) {
                return same_position(previous.address, object.address) &&
                       previous.type == object.type && previous.status == object.status &&
                       previous.transition.isValid() == object.transition.isValid();
            })) {
            objects_.push_back(object);
            changed = true;
        }
    };
    for (const auto& object : baseline)
        if (std::ranges::none_of(incoming.objects_, [&](const auto& candidate) {
                return same_position(object.address, candidate.address);
            }))
            for (const auto& fallback : incoming.state_at(object.address, object.type))
                insert(fallback);
    for (const auto& object : incoming.objects_) {
        if (std::ranges::none_of(baseline, [&](const auto& candidate) {
                return same_position(object.address, candidate.address);
            })) {
            if (! object.address.declared_type.isNull())
                insert({ object.address, object.address.declared_type, Status::Live, {} });
            else
                insert({ object.address, object.type, Status::Empty, {} });
        }
        insert(object);
    }
    for (const auto& binding : incoming.bindings_) {
        if (std::ranges::none_of(bindings_, [&](const auto& candidate) {
                return candidate.variable == binding.variable &&
                       candidate.target.address == binding.target.address &&
                       candidate.target.pinned == binding.target.pinned &&
                       candidate.target.stale.isValid() == binding.target.stale.isValid();
            })) {
            bindings_.push_back(binding);
            changed = true;
        }
    }
    return changed;
}

auto ObjectLifetime::check_storage(const clang::FunctionDecl& function,
                                   const Target&              target,
                                   clang::QualType            type,
                                   clang::SourceLocation      location,
                                   SafetyDiagnostic           diagnose) const -> bool {
    const auto& context = function.getASTContext();
    const auto& address = target.address;
    const auto  width   = static_size(context, type);
    if (width <= 0) return false;
    const auto alignment = context.getTypeAlignInChars(type).getQuantity();
    if ((address.place.path.empty() && ! address.declared_type.isNull() &&
         address.declared_type.isConstQualified()) ||
        address.offset < 0 || address.offset > address.size ||
        width > address.size - address.offset || address.alignment < alignment ||
        address.offset % alignment != 0) {
        diagnose(SafetyProblem::ObjectStorage, location, address.place.root->getLocation());
        return false;
    }
    for (const auto& fact : state_at(address, type))
        if (fact.status == Status::StorageEnded) {
            diagnose(SafetyProblem::ObjectLifetime, location, fact.transition);
            return false;
        }
    return true;
}

auto ObjectLifetime::apply_transition(const clang::FunctionDecl& function,
                                      const Target&              target,
                                      clang::QualType            type,
                                      ObjectChange               operation,
                                      bool                       requires_live,
                                      clang::SourceLocation      location,
                                      InvalidatePlace            invalidate,
                                      SafetyDiagnostic           diagnose) -> void {
    if (requires_live &&
        ! usable(function,
                 target,
                 type,
                 target.address.slot_payload || operation == ObjectChange::RequireLive,
                 SafetyProblem::ObjectLifetime,
                 location,
                 diagnose))
        return;
    if (operation == ObjectChange::RequireLive) return;
    if (! requires_live && ! check_storage(function, target, type, location, diagnose)) return;
    auto status = Status::Empty;
    if (operation != ObjectChange::End) {
        status = operation == ObjectChange::BeginLive ? Status::Live : Status::Uninitialized;
    }
    change(function, target, type, status, location, invalidate);
}

auto ObjectLifetime::apply_summary(const clang::FunctionDecl& function,
                                   const clang::CFGElement&   element,
                                   const EffectIndex&         effects,
                                   bool                       unwinding,
                                   InvalidatePlace            invalidate,
                                   SafetyDiagnostic           diagnose) -> void {
    const auto item = element.getAs<clang::CFGStmt>();
    if (! item) return;
    const auto* statement = item->getStmt();
    const auto  call      = call_from(*statement);
    if (lifetime_call(call.function) != LifetimeCall::None ||
        llvm::isa_and_nonnull<clang::CXXDestructorDecl>(call.function))
        return;
    const auto* summary = lookup_objects(effects, call.function);
    if (summary == nullptr || ! has_transitions(*summary)) return;

    auto&       context  = function.getASTContext();
    const auto  location = statement->getBeginLoc();
    const auto& paths    = unwinding ? summary->exceptional : summary->normal;
    auto        result   = std::optional<ObjectLifetime> {};
    auto        reported = std::set<SafetyProblem> {};
    auto        report =
        [&](SafetyProblem problem, clang::SourceLocation use, clang::SourceLocation prior) {
            if (reported.insert(problem).second) diagnose(problem, use, prior);
        };
    auto matches = [&](clang::QualType type, const std::string& key) {
        return object_type_key(context, type) == key;
    };
    // Prefer types reachable through the caller's actual expression. A void* boundary
    // can still be resolved if the type recorded by the provider is known in this TU.
    auto       saved_types  = std::map<std::string, clang::QualType> {};
    const auto resolve_type = [&](clang::QualType type, const std::string& key) -> clang::QualType {
        if (matches(type, key)) return type;
        const auto [cached, fresh] = saved_types.try_emplace(key);
        if (! fresh) return cached->second;
        for (const auto* candidate : context.getTypes()) {
            const auto available = clang::QualType(candidate, 0);
            if (matches(available, key)) {
                cached->second = available;
                break;
            }
        }
        return cached->second;
    };
    for (const auto& path : paths) {
        auto state = *this;
        for (const auto& transition : path) {
            const auto* argument = argument_for(call, transition.target.root);
            if (argument == nullptr ||
                transition.target.root >= static_cast<int>(call.function->getNumParams()))
                continue;
            auto       type    = argument->IgnoreParenImpCasts()->getType();
            const auto pointer = transition.target.root < 0
                                     ? argument->getType()->isPointerType()
                                     : call.function->getParamDecl(transition.target.root)
                                           ->getType()
                                           ->isPointerType();
            auto       targets =
                pointer ? state.address_of(function, argument) : state.lvalue(function, argument);
            if (pointer && type->isPointerType()) type = type->getPointeeType();
            auto candidates = std::optional<ObjectLifetime> {};
            auto merge      = [&](const ObjectLifetime& after) {
                if (candidates)
                    candidates->merge(after);
                else
                    candidates = after;
            };
            for (auto target : targets) {
                auto  projected_type = type;
                auto& address        = target.address;
                auto  logical_place  = address.place;
                if (! transition.target.path.empty()) {
                    auto projected =
                        project_effect(function, address.place, type, transition.target, true);
                    if (! projected || address.offset != 0 ||
                        ! matches_type(context, address.declared_type, type)) {
                        if (transition.change != ObjectChange::RequireLive)
                            invalidate(address.place, location);
                        merge(state);
                        continue;
                    }
                    auto storage_type = type;
                    auto indices      = std::size_t {};
                    auto offset       = std::int64_t {};
                    for (const auto& step :
                         llvm::drop_begin(projected.path, address.place.path.size())) {
                        if (step.field != nullptr) {
                            projected_type = step.field->getType();
                            storage_type   = projected_type;
                            indices        = 0;
                            offset         = 0;
                        } else if (const auto* array = context.getAsArrayType(projected_type)) {
                            projected_type          = array->getElementType();
                            const auto size         = static_size(context, projected_type);
                            auto       displacement = std::int64_t {};
                            if (! step.index ||
                                *step.index > std::numeric_limits<std::int64_t>::max() ||
                                size <= 0 ||
                                __builtin_mul_overflow(
                                    static_cast<std::int64_t>(*step.index), size, &displacement) ||
                                __builtin_add_overflow(offset, displacement, &offset)) {
                                projected_type = {};
                                break;
                            }
                            ++indices;
                        }
                    }
                    if (projected_type.isNull()) {
                        merge(state);
                        continue;
                    }
                    logical_place = projected;
                    projected.path.resize(projected.path.size() - indices);
                    const auto* field =
                        projected.path.empty() ? nullptr : projected.path.back().field;
                    const auto alignment  = field != nullptr
                                                ? context.getDeclAlign(field)
                                                : context.getTypeAlignInChars(storage_type);
                    address.place         = std::move(projected);
                    address.offset        = offset;
                    address.size          = static_size(context, storage_type);
                    address.alignment     = alignment.getQuantity();
                    address.declared_type = storage_type;
                }
                if (transition.slot_payload) {
                    projected_type              = slot_type(projected_type);
                    address.declared_type       = {};
                    address.initialized_storage = false;
                    address.implicit_objects    = false;
                    address.slot_payload        = true;
                }
                const auto resolved = resolve_type(projected_type, transition.type);
                if (resolved.isNull()) {
                    if (transition.change != ObjectChange::RequireLive)
                        invalidate(logical_place, location);
                    merge(state);
                    continue;
                }
                auto after = state;
                after.apply_transition(
                    function,
                    target,
                    resolved,
                    transition.change,
                    transition.requires_live,
                    location,
                    [&](const Place&, auto transition_site) {
                        invalidate(logical_place, transition_site);
                    },
                    report);
                merge(after);
            }
            if (candidates) state = std::move(*candidates);
        }
        if (result)
            result->merge(state);
        else
            result = std::move(state);
    }
    if (result) {
        if (summary->unknown) result->merge(*this);
        *this = std::move(*result);
    }
}

auto ObjectLifetime::transfer(const clang::FunctionDecl& function,
                              const clang::CFGElement&   element,
                              InvalidatePlace            invalidate,
                              SafetyDiagnostic           diagnose) -> void {
    if (const auto end = element.getAs<clang::CFGLifetimeEnds>()) {
        const auto* variable  = end->getVarDecl();
        const auto* trigger   = end->getTriggerStmt();
        const auto  location  = trigger != nullptr ? trigger->getEndLoc() : variable->getLocation();
        auto        locations = Targets {};
        for (const auto& object : objects_)
            if (object.address.place.root == variable) locations.push_back({ object.address });
        for (const auto& binding : bindings_)
            if (binding.target.address.place.root == variable &&
                std::ranges::none_of(locations, [&](const auto& existing) {
                    return same_position(existing.address, binding.target.address);
                }))
                locations.push_back(binding.target);
        for (const auto& target : locations)
            change(function,
                   target,
                   target.address.declared_type,
                   Status::StorageEnded,
                   location,
                   invalidate);
        std::erase_if(bindings_, [&](const auto& binding) {
            return binding.variable == variable;
        });
        return;
    }

    const auto& context = function.getASTContext();
    auto fits = [&](const Target& target, clang::QualType type, clang::SourceLocation location) {
        return check_storage(function, target, type, location, diagnose);
    };

    if (const auto allocator = element.getAs<clang::CFGNewAllocator>()) {
        const auto* expr = allocator->getAllocatorExpr();
        for (const auto& target : address_of(function, placement(*expr)))
            if (fits(target, expr->getAllocatedType(), expr->getBeginLoc()))
                change(function,
                       target,
                       expr->getAllocatedType(),
                       Status::Empty,
                       expr->getBeginLoc(),
                       invalidate);
        return;
    }
    const auto item = element.getAs<clang::CFGStmt>();
    if (! item) return;
    const auto* statement = item->getStmt();
    const auto  location  = statement->getBeginLoc();

    auto check = [&](const clang::Expr* expression, bool read) {
        expression = peel(expression);
        if (expression == nullptr) return;
        expression = expression->IgnoreParenImpCasts();
        if (const auto* field = llvm::dyn_cast<clang::MemberExpr>(expression)) {
            const auto* base = field->getBase();
            const auto  type =
                field->isArrow() ? base->getType()->getPointeeType() : base->getType();
            for (const auto& target :
                 field->isArrow() ? address_of(function, base) : lvalue(function, base))
                usable(function,
                       target,
                       type,
                       false,
                       SafetyProblem::ObjectLifetime,
                       location,
                       diagnose);
            return;
        }
        for (const auto& target : lvalue(function, expression))
            usable(function,
                   target,
                   expression->getType(),
                   read,
                   SafetyProblem::ObjectLifetime,
                   location,
                   diagnose);
    };

    if (const auto* declaration = llvm::dyn_cast<clang::DeclStmt>(statement)) {
        for (const auto* item : declaration->decls()) {
            const auto* variable = llvm::dyn_cast<clang::VarDecl>(item);
            if (variable == nullptr || ! variable->hasLocalStorage()) continue;
            std::erase_if(objects_, [&](const auto& object) {
                return object.address.place.root == variable;
            });
            bind(function, *variable, variable->getInit());
            const auto  slot = slot_type(variable->getType());
            const auto* init = peel(variable->getInit());
            if (slot.isNull() || init == nullptr ||
                lifetime_call(call_from(*init).function) != LifetimeCall::SlotMake)
                continue;
            auto address = Address { Place { variable, {} },
                                     0,
                                     static_size(context, slot),
                                     context.getDeclAlign(variable).getQuantity(),
                                     {},
                                     false,
                                     false,
                                     0,
                                     true };
            change(
                function, Target { std::move(address) }, slot, Status::Live, location, invalidate);
        }
        return;
    }
    if (const auto* allocation = llvm::dyn_cast<clang::CXXNewExpr>(statement)) {
        for (const auto& target : address_of(function, placement(*allocation)))
            apply_transition(function,
                             target,
                             allocation->getAllocatedType(),
                             placement_change(*allocation),
                             false,
                             location,
                             invalidate,
                             diagnose);
        return;
    }
    if (const auto* cast = llvm::dyn_cast<clang::ImplicitCastExpr>(statement);
        cast != nullptr && cast->getCastKind() == clang::CK_LValueToRValue) {
        check(cast->getSubExpr(), true);
        return;
    }
    if (const auto* cast = llvm::dyn_cast<clang::BuiltinBitCastExpr>(statement)) {
        check(cast->getSubExpr(), true);
        return;
    }
    if (const auto* field = llvm::dyn_cast<clang::MemberExpr>(statement);
        field != nullptr && field->isArrow()) {
        check(field, false);
        return;
    }
    if (const auto* binary = llvm::dyn_cast<clang::BinaryOperator>(statement);
        binary != nullptr && binary->isAssignmentOp()) {
        const auto* lhs = binary->getLHS();
        if (const auto* variable = local_variable(lhs);
            variable != nullptr && variable->getType()->isPointerType()) {
            if (binary->getOpcode() == clang::BO_Assign)
                bind(function, *variable, binary->getRHS());
            else
                std::erase_if(bindings_, [&](const auto& binding) {
                    return binding.variable == variable;
                });
            return;
        }
        const auto type = lhs->getType();
        check(lhs, binary->getOpcode() != clang::BO_Assign);
        if (! type->isScalarType() || binary->getOpcode() != clang::BO_Assign) return;
        for (const auto& target : lvalue(function, lhs)) {
            if (! target.address.implicit_objects && objects_.empty()) continue;
            const auto states      = state_at(target.address, type);
            const auto initializes = std::ranges::all_of(states, [&](const auto& state) {
                return (state.status == Status::Uninitialized &&
                        matches_type(context, state.type, type)) ||
                       (state.status == Status::Empty && state.transition.isInvalid() &&
                        target.address.implicit_objects);
            });
            if (initializes && fits(target, type, location)) {
                std::erase_if(objects_, [&](const auto& previous) {
                    return same_position(previous.address, target.address);
                });
                objects_.push_back({ target.address, type, Status::Live, location });
            }
        }
        return;
    }
    if (const auto* unary = llvm::dyn_cast<clang::UnaryOperator>(statement);
        unary != nullptr && unary->isIncrementDecrementOp()) {
        if (const auto* variable = local_variable(unary->getSubExpr());
            variable != nullptr && variable->getType()->isPointerType()) {
            std::erase_if(bindings_, [&](const auto& binding) {
                return binding.variable == variable;
            });
        } else {
            check(unary->getSubExpr(), true);
        }
        return;
    }

    const auto call      = call_from(*statement);
    const auto operation = lifetime_call(call.function);
    if (operation == LifetimeCall::None) {
        if (const auto* destructor =
                llvm::dyn_cast_or_null<clang::CXXDestructorDecl>(call.function)) {
            const auto* receiver = call.receiver;
            if (receiver == nullptr) return;
            const auto type = destructor->getFunctionObjectParameterType();
            for (const auto& target : receiver->getType()->isPointerType()
                                          ? address_of(function, receiver)
                                          : lvalue(function, receiver))
                if (usable(function,
                           target,
                           type,
                           false,
                           SafetyProblem::ObjectLifetime,
                           location,
                           diagnose))
                    change(function, target, type, Status::Empty, location, invalidate);
            return;
        } else if (const auto* expression = llvm::dyn_cast<clang::CallExpr>(statement)) {
            if (const auto* pseudo = llvm::dyn_cast<clang::CXXPseudoDestructorExpr>(
                    expression->getCallee()->IgnoreParenImpCasts())) {
                const auto type = pseudo->getDestroyedType();
                for (const auto& target : pseudo->isArrow()
                                              ? address_of(function, pseudo->getBase())
                                              : lvalue(function, pseudo->getBase()))
                    if (usable(function,
                               target,
                               type,
                               false,
                               SafetyProblem::ObjectLifetime,
                               location,
                               diagnose))
                        change(function, target, type, Status::Empty, location, invalidate);
                return;
            }
        }
        if (call.function != nullptr) {
            if (call.receiver != nullptr) check(call.receiver, false);
            for (unsigned i = 0;
                 i < std::min<std::size_t>(call.arguments.size(), call.function->getNumParams());
                 ++i)
                if (call.function->getParamDecl(i)->getType()->isReferenceType())
                    check(call.arguments[i], false);
        }
        return;
    }
    if (operation == LifetimeCall::Address || operation == LifetimeCall::SlotAddress ||
        operation == LifetimeCall::SlotMake)
        return;
    if (operation == LifetimeCall::BitCast) {
        if (! call.arguments.empty()) check(call.arguments.front(), true);
        return;
    }
    // Filling an existing object does not replace it or invalidate its borrows.
    const auto initialize = [&](const Target& target, clang::QualType type) {
        for (auto& object : objects_)
            if (same_position(object.address, target.address) &&
                object.status == Status::Uninitialized &&
                matches_type(context, object.type, type)) {
                object.status     = Status::Live;
                object.transition = location;
            }
    };
    if (operation == LifetimeCall::FillValue) {
        if (call.arguments.empty()) return;
        const auto* value        = call.arguments.front()->IgnoreParenImpCasts();
        const auto  destinations = lvalue(function, value);
        for (const auto& target : destinations) {
            const auto type = value->getType();
            if (usable(function,
                       target,
                       type,
                       false,
                       SafetyProblem::ObjectLifetime,
                       location,
                       diagnose) &&
                destinations.size() == 1)
                initialize(target, type);
        }
        return;
    }
    if (operation == LifetimeCall::CopyBytes || operation == LifetimeCall::FillBytes) {
        if (call.arguments.size() != 3) return;
        const auto size = constant_size(function, call.arguments[2]);
        if (! size || *size == 0) return;
        const auto destinations = address_of(function, call.arguments.front());
        const auto fits_bytes   = [&](const Target& target, bool writing) {
            const auto& address = target.address;
            if (address.offset < 0 || address.offset > address.size ||
                std::cmp_greater(*size, address.size - address.offset) ||
                (writing && ! address.declared_type.isNull() &&
                 address.declared_type.isConstQualified())) {
                diagnose(SafetyProblem::ObjectStorage, location, address.place.root->getLocation());
                return false;
            }
            for (const auto& object : state_at(address, context.UnsignedCharTy))
                if (object.status == Status::StorageEnded) {
                    diagnose(SafetyProblem::ObjectLifetime, location, object.transition);
                    return false;
                }
            return true;
        };
        for (const auto& target : destinations)
            if (! fits_bytes(target, true)) return;
        if (operation == LifetimeCall::FillBytes) {
            if (destinations.size() != 1) return;
            const auto& target = destinations.front();
            const auto  states = state_at(target.address, context.UnsignedCharTy);
            for (const auto& object : states)
                if (object.status == Status::Uninitialized &&
                    unrestricted_bits(context, object.type) &&
                    std::cmp_equal(*size, static_size(context, object.type)))
                    initialize(target, object.type);
            return;
        }
        const auto* source  = call.arguments[1]->IgnoreParenImpCasts();
        const auto  type    = source->getType()->getPointeeType();
        const auto  sources = address_of(function, source);
        for (const auto& target : sources)
            if (! fits_bytes(target, false)) return;
        if (sources.empty() || type.isNull() || ! type->isScalarType() ||
            ! std::cmp_equal(*size, static_size(context, type)))
            return;
        if (! std::ranges::all_of(sources, [&](const auto& target) {
                return usable(function,
                              target,
                              type,
                              true,
                              SafetyProblem::ObjectLifetime,
                              location,
                              diagnose);
            }))
            return;
        for (const auto& target : destinations)
            if (target.address.implicit_objects && fits(target, type, location))
                change(function, target, type, Status::Live, location, invalidate);
        return;
    }

    auto type = type_for_call(call, operation);
    if (type.isNull()) return;
    auto targets = call.receiver != nullptr ? lvalue(function, call.receiver)
                                            : address_of(function, call.arguments.front());
    for (auto& target : targets) {
        if (call.receiver != nullptr) {
            target.address.declared_type       = {};
            target.address.initialized_storage = false;
            target.address.implicit_objects    = false;
            target.address.slot_payload        = true;
        }
        if (operation == LifetimeCall::Construct || operation == LifetimeCall::SlotWrite ||
            (operation == LifetimeCall::Start && type->isScalarType())) {
            apply_transition(function,
                             target,
                             type,
                             operation == LifetimeCall::Start &&
                                     ! target.address.initialized_storage
                                 ? ObjectChange::BeginUninitialized
                                 : ObjectChange::BeginLive,
                             false,
                             location,
                             invalidate,
                             diagnose);
        } else if (operation != LifetimeCall::Start) {
            const auto problem = operation == LifetimeCall::Launder ? SafetyProblem::Launder
                                                                    : SafetyProblem::ObjectLifetime;
            if (usable(function,
                       target,
                       type,
                       operation != LifetimeCall::Destroy && operation != LifetimeCall::Launder,
                       problem,
                       location,
                       diagnose) &&
                (operation == LifetimeCall::Destroy || operation == LifetimeCall::SlotConsume))
                change(function, target, type, Status::Empty, location, invalidate);
        }
    }
}

auto ObjectLifetime::exceptional_transfer(const clang::FunctionDecl& function,
                                          const clang::CFGElement&   element,
                                          InvalidatePlace            invalidate) -> void {
    const auto item = element.getAs<clang::CFGStmt>();
    if (! item) return;
    const auto* statement = item->getStmt();
    if (const auto* allocation = llvm::dyn_cast<clang::CXXNewExpr>(statement)) {
        for (const auto& target : address_of(function, placement(*allocation)))
            change(function,
                   target,
                   allocation->getAllocatedType(),
                   Status::Empty,
                   statement->getBeginLoc(),
                   invalidate);
        return;
    }
    const auto call      = call_from(*statement);
    const auto operation = lifetime_call(call.function);
    if (operation != LifetimeCall::Construct && operation != LifetimeCall::SlotWrite) return;
    const auto type = type_for_call(call, operation);
    if (type.isNull()) return;
    auto targets = operation == LifetimeCall::SlotWrite
                       ? lvalue(function, call.receiver)
                       : address_of(function, call.arguments.front());
    for (auto& target : targets) {
        if (operation == LifetimeCall::SlotWrite) {
            target.address.declared_type = {};
            target.address.slot_payload  = true;
        }
        change(function, target, type, Status::Empty, statement->getBeginLoc(), invalidate);
    }
}

} // namespace safety_plugin
