module safety;

import std;
import safety.ffi.clang;
import :local_pointers;
import :place;

namespace safety_plugin
{

auto PlaceSet::merge(const PlaceSet& incoming) -> bool {
    constexpr std::size_t max_places       = 8;
    const auto            previous_unknown = unknown;
    const auto            previous_null    = null;
    const auto            previous_size    = places.size();
    unknown |= incoming.unknown;
    null |= incoming.null;
    for (const auto& place : incoming.places) {
        if (llvm::is_contained(places, place)) continue;
        if (places.size() == max_places) {
            unknown = true;
            break;
        }
        places.push_back(place);
    }
    return previous_size != places.size() || previous_unknown != unknown || previous_null != null;
}

namespace
{

auto unknown_places() -> PlaceSet {
    return { .unknown = true };
}

auto named_place(const clang::ValueDecl& root) -> PlaceSet {
    return { { Place { &root, {} } } };
}

auto project(PlaceSet base, const Projection& projection) -> PlaceSet {
    for (auto& place : base.places)
        if (! place.indirect) place.path.push_back(projection);
    return base;
}

auto pointer_slot(const Place& place) -> const clang::VarDecl* {
    if (place.indirect || ! place.path.empty() || place.temporary != nullptr) return nullptr;
    const auto* variable = llvm::dyn_cast_or_null<clang::VarDecl>(place.root);
    return variable != nullptr && variable->getType()->isPointerType() ? variable : nullptr;
}

auto assigned_slot(const clang::FunctionDecl& function, const Place& place)
    -> const clang::VarDecl* {
    const auto* variable = pointer_slot(place);
    if (variable == nullptr || ! variable->hasLocalStorage() ||
        variable->getDeclContext() != &function)
        return nullptr;
    return variable->getType().isConstQualified() ? nullptr : variable;
}

auto indirect_parameter_type(const clang::Stmt& statement, unsigned index) -> clang::QualType {
    const auto* invocation = llvm::dyn_cast<clang::CallExpr>(&statement);
    if (invocation == nullptr) return {};
    const auto  type      = invocation->getCallee()->getType()->getPointeeType();
    const auto* signature = type.isNull() ? nullptr : type->getAs<clang::FunctionProtoType>();
    return signature != nullptr && index < signature->getNumParams()
               ? signature->getParamType(index)
               : clang::QualType {};
}

} // namespace

auto LocalPointers::load(PlaceSet slots) const -> PlaceSet {
    auto result = PlaceSet { .unknown = slots.unknown || slots.null };
    for (const auto& slot : slots.places) {
        const auto* variable = pointer_slot(slot);
        if (variable == nullptr || variable->getType().isVolatileQualified()) {
            result.unknown = true;
            continue;
        }
        if (const auto known = pointers_.find(variable); known != pointers_.end())
            result.merge(known->second);
        else
            result.unknown = true;
    }
    return result;
}

auto LocalPointers::value_at(const Place& slot) const -> PlaceSet {
    return load(PlaceSet { { slot } });
}

auto LocalPointers::merge_output(const clang::FunctionDecl& function,
                                 const Place&               slot,
                                 const PlaceSet&            value) -> void {
    store(function, PlaceSet { .places = { slot }, .unknown = true }, value);
}

auto LocalPointers::pointer(const clang::FunctionDecl& function,
                            const clang::Expr*         expression) const -> PlaceSet {
    if (expression == nullptr) return unknown_places();
    expression = expression->IgnoreParens();
    if (const auto* cleanup = llvm::dyn_cast<clang::ExprWithCleanups>(expression))
        return pointer(function, cleanup->getSubExpr());
    if (const auto* temporary = llvm::dyn_cast<clang::MaterializeTemporaryExpr>(expression))
        return pointer(function, temporary->getSubExpr());
    if (const auto* cast = llvm::dyn_cast<clang::CastExpr>(expression)) {
        const auto* operand = cast->getSubExpr();
        switch (cast->getCastKind()) {
        case clang::CK_NoOp:
        case clang::CK_LValueToRValue: return pointer(function, operand);
        case clang::CK_NullToPointer: return { .null = true };
        case clang::CK_ArrayToPointerDecay:
            return project(storage(function, operand), Projection { .index = 0 });
        case clang::CK_BitCast:
            // Conversion to void* keeps an address available for opaque call effects.
            if (cast->getType()->isVoidPointerType() && operand->getType()->isPointerType())
                return pointer(function, operand);
            return unknown_places();
        default: return unknown_places();
        }
    }
    if (expression->isNullPointerConstant(function.getASTContext(),
                                          clang::Expr::NPC_ValueDependentIsNotNull))
        return { .null = true };
    if (const auto* initializer = llvm::dyn_cast<clang::InitListExpr>(expression);
        initializer != nullptr && expression->getType()->isPointerType()) {
        if (initializer->getNumInits() == 0) return { .null = true };
        if (initializer->getNumInits() == 1) return pointer(function, initializer->getInit(0));
    }
    if (llvm::isa<clang::CXXThisExpr>(expression)) return named_place(function);
    if (const auto* unary = llvm::dyn_cast<clang::UnaryOperator>(expression);
        unary != nullptr && unary->getOpcode() == clang::UO_AddrOf)
        return storage(function, unary->getSubExpr());
    if (const auto* binary = llvm::dyn_cast<clang::BinaryOperator>(expression);
        binary != nullptr &&
        (binary->getOpcode() == clang::BO_Comma || binary->getOpcode() == clang::BO_Assign))
        return pointer(function, binary->getRHS());
    if (const auto* conditional = llvm::dyn_cast<clang::ConditionalOperator>(expression)) {
        bool known;
        if (conditional->getCond()->EvaluateAsBooleanCondition(known, function.getASTContext()))
            return pointer(function,
                           known ? conditional->getTrueExpr() : conditional->getFalseExpr());
        auto targets = pointer(function, conditional->getTrueExpr());
        targets.merge(pointer(function, conditional->getFalseExpr()));
        return targets;
    }
    if (const auto* call = llvm::dyn_cast<clang::CallExpr>(expression);
        call != nullptr && value_category_cast(*call))
        return pointer(function, call->getArg(0));
    return expression->isGLValue() ? load(storage(function, expression)) : unknown_places();
}

auto LocalPointers::storage(const clang::FunctionDecl& function,
                            const clang::Expr*         expression) const -> PlaceSet {
    if (expression == nullptr) return unknown_places();
    expression = expression->IgnoreParens();
    if (const auto* cleanup = llvm::dyn_cast<clang::ExprWithCleanups>(expression))
        return storage(function, cleanup->getSubExpr());
    if (const auto* temporary = llvm::dyn_cast<clang::MaterializeTemporaryExpr>(expression))
        return { { Place { .temporary = temporary } } };
    if (llvm::isa<clang::CXXThisExpr>(expression)) return named_place(function);
    if (const auto* cast = llvm::dyn_cast<clang::CastExpr>(expression)) {
        if (cast->getCastKind() == clang::CK_NoOp ||
            cast->getCastKind() == clang::CK_LValueToRValue)
            return storage(function, cast->getSubExpr());
        return unknown_places();
    }
    if (const auto* call = llvm::dyn_cast<clang::CallExpr>(expression);
        call != nullptr && value_category_cast(*call))
        return storage(function, call->getArg(0));
    if (const auto* conditional = llvm::dyn_cast<clang::ConditionalOperator>(expression);
        conditional != nullptr && conditional->isGLValue()) {
        bool known;
        if (conditional->getCond()->EvaluateAsBooleanCondition(known, function.getASTContext()))
            return storage(function,
                           known ? conditional->getTrueExpr() : conditional->getFalseExpr());
        auto targets = storage(function, conditional->getTrueExpr());
        targets.merge(storage(function, conditional->getFalseExpr()));
        return targets;
    }
    if (const auto* binary = llvm::dyn_cast<clang::BinaryOperator>(expression);
        binary != nullptr && binary->getOpcode() == clang::BO_Comma)
        return storage(function, binary->getRHS());
    if (const auto* member = llvm::dyn_cast<clang::MemberExpr>(expression)) {
        if (const auto* field = llvm::dyn_cast<clang::FieldDecl>(member->getMemberDecl());
            field != nullptr && ! field->getType()->isReferenceType()) {
            auto base = member->isArrow() ? pointer(function, member->getBase())
                                          : storage(function, member->getBase());
            return project(std::move(base), Projection { .field = field });
        }
        if (const auto* variable = llvm::dyn_cast<clang::VarDecl>(member->getMemberDecl());
            variable != nullptr && variable->hasGlobalStorage() &&
            ! variable->getType()->isReferenceType())
            return named_place(*variable->getCanonicalDecl());
        return unknown_places();
    }
    if (const auto* element = llvm::dyn_cast<clang::ArraySubscriptExpr>(expression)) {
        const auto* base  = element->getBase()->IgnoreParenImpCasts();
        const auto  index = element->getIdx()->getIntegerConstantExpr(function.getASTContext());
        if (! base->getType()->isArrayType())
            return index && index->isZero() ? pointer(function, element->getBase())
                                            : unknown_places();
        auto projection = Projection {};
        if (index && ! index->isNegative() && index->getActiveBits() <= 64)
            projection.index = index->getZExtValue();
        return project(storage(function, base), projection);
    }
    if (const auto* unary = llvm::dyn_cast<clang::UnaryOperator>(expression);
        unary != nullptr && unary->getOpcode() == clang::UO_Deref)
        return pointer(function, unary->getSubExpr());
    if (const auto* reference = llvm::dyn_cast<clang::DeclRefExpr>(expression)) {
        const auto* variable = llvm::dyn_cast<clang::VarDecl>(reference->getDecl());
        if (variable == nullptr) return unknown_places();
        if (! variable->getType()->isReferenceType() || llvm::isa<clang::ParmVarDecl>(variable))
            return named_place(*variable->getCanonicalDecl());
        const auto known = references_.find(variable);
        return known == references_.end() ? unknown_places() : known->second;
    }
    return unknown_places();
}

auto LocalPointers::store(const clang::FunctionDecl& function,
                          const PlaceSet&            slots,
                          const PlaceSet&            value) -> void {
    const auto strong = slots.places.size() == 1 && ! slots.unknown && ! slots.null;
    for (const auto& slot : slots.places) {
        const auto* variable = assigned_slot(function, slot);
        if (variable == nullptr) continue;
        if (strong)
            pointers_.insert_or_assign(variable, value);
        else
            pointers_.try_emplace(variable, unknown_places()).first->second.merge(value);
    }
}

auto LocalPointers::forget_call(const clang::FunctionDecl& function,
                                const clang::Stmt&         statement,
                                const Call&                call) -> void {
    auto modified = std::vector<const clang::VarDecl*> {};
    auto remember = [&](const PlaceSet& targets) {
        for (const auto& target : targets.places)
            if (const auto* variable = assigned_slot(function, target))
                modified.push_back(variable);
    };
    for (unsigned i = 0; i < call.arguments.size(); ++i) {
        const auto* argument = call.arguments[i];
        const auto  type     = call.function != nullptr && i < call.function->getNumParams()
                                   ? call.function->getParamDecl(i)->getType()
                                   : indirect_parameter_type(statement, i);
        if (type.isNull()) {
            if (argument->getType()->isPointerType()) {
                remember(storage(function, argument));
                remember(pointer(function, argument));
            }
            continue;
        }
        const auto object = type.getNonReferenceType();
        if (! object->isPointerType()) continue;
        if (type->isReferenceType() && ! object.isConstQualified())
            remember(storage(function, argument));
        const auto pointee = object->getPointeeType();
        if (! pointee.isConstQualified() && (pointee->isPointerType() || pointee->isVoidType()))
            remember(pointer(function, argument));
    }
    for (const auto* variable : modified) pointers_.insert_or_assign(variable, unknown_places());
}

auto LocalPointers::merge(const LocalPointers& incoming) -> bool {
    auto merge_bindings = [](auto& current, const auto& other) {
        auto changed = false;
        for (auto& [variable, targets] : current)
            if (! other.contains(variable) && ! targets.unknown) {
                targets.unknown = true;
                changed         = true;
            }
        for (const auto& [variable, targets] : other) {
            auto [slot, inserted] = current.try_emplace(variable, unknown_places());
            changed |= inserted;
            changed |= slot->second.merge(targets);
        }
        return changed;
    };
    const auto pointers_changed = merge_bindings(pointers_, incoming.pointers_);
    return merge_bindings(references_, incoming.references_) || pointers_changed;
}

auto LocalPointers::transfer(const clang::FunctionDecl& function,
                             const clang::CFGElement&   element,
                             PointerFieldOrigins        field_origins) -> void {
    if (const auto lifetime = element.getAs<clang::CFGLifetimeEnds>()) {
        const auto* variable = lifetime->getVarDecl()->getCanonicalDecl();
        pointers_.erase(variable);
        references_.erase(variable);
        return;
    }
    const auto item = element.getAs<clang::CFGStmt>();
    if (! item) return;
    const auto pointer_value = [&](const clang::Expr* expression) {
        auto value = pointer(function, expression);
        if (value.unknown && field_origins && expression != nullptr)
            value.merge(field_origins(expression));
        return value;
    };
    const auto* statement = item->getStmt();
    if (const auto* declarations = llvm::dyn_cast<clang::DeclStmt>(statement)) {
        for (const auto* declaration : declarations->decls()) {
            const auto* variable = llvm::dyn_cast<clang::VarDecl>(declaration);
            if (variable == nullptr || ! variable->hasLocalStorage()) continue;
            const auto type = variable->getType();
            if (type->isPointerType())
                pointers_.insert_or_assign(variable, pointer_value(variable->getInit()));
            else if (type->isReferenceType())
                references_.insert_or_assign(variable, storage(function, variable->getInit()));
        }
        return;
    }
    if (const auto* binary = llvm::dyn_cast<clang::BinaryOperator>(statement);
        binary != nullptr && binary->isAssignmentOp() &&
        binary->getLHS()->getType()->isPointerType()) {
        const auto slots = storage(function, binary->getLHS());
        const auto value = binary->getOpcode() == clang::BO_Assign ? pointer_value(binary->getRHS())
                                                                   : unknown_places();
        store(function, slots, value);
        return;
    }
    if (const auto* unary = llvm::dyn_cast<clang::UnaryOperator>(statement);
        unary != nullptr && unary->isIncrementDecrementOp() &&
        unary->getSubExpr()->getType()->isPointerType()) {
        store(function, storage(function, unary->getSubExpr()), unknown_places());
        return;
    }
    if (const auto* invocation = llvm::dyn_cast<clang::CallExpr>(statement);
        invocation != nullptr && value_category_cast(*invocation))
        return;
    if (llvm::isa<clang::CallExpr, clang::CXXConstructExpr>(statement))
        forget_call(function, *statement, call_from(*statement));
}

auto has_local_pointer_bindings(const clang::FunctionDecl& function) -> bool {
    const auto is_pointer = [](const clang::VarDecl& variable) {
        return variable.getType().getNonReferenceType()->isPointerType();
    };
    for (const auto* parameter : function.parameters())
        if (is_pointer(*parameter)) return true;
    auto pending = llvm::SmallVector<const clang::Stmt*, 16> { function.getBody() };
    while (! pending.empty()) {
        const auto* statement = pending.pop_back_val();
        if (statement == nullptr) continue;
        if (const auto* lambda = llvm::dyn_cast<clang::LambdaExpr>(statement)) {
            pending.append(lambda->capture_init_begin(), lambda->capture_init_end());
            continue;
        }
        if (const auto* declarations = llvm::dyn_cast<clang::DeclStmt>(statement))
            for (const auto* declaration : declarations->decls())
                if (const auto* variable = llvm::dyn_cast<clang::VarDecl>(declaration);
                    variable != nullptr && variable->hasLocalStorage() && is_pointer(*variable))
                    return true;
        for (const auto* child : statement->children())
            if (child != nullptr) pending.push_back(child);
    }
    return false;
}

} // namespace safety_plugin
