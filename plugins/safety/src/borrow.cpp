module safety;

import std;
import lito.plugin;
import :annotations;
import :borrow;
import :bounds;
import :operations;
import :borrow_escape;
import :coroutine_frame;
import :coroutine_task;
import :destruction;
import :effects;
import :lifetimes;
import :local_pointers;
import :loans;
import :object_lifetime;
import :place;
import :type_state;

namespace safety_plugin
{

auto annotated(const clang::Decl& declaration, llvm::StringRef name) -> bool {
    return llvm::any_of(declaration.specific_attrs<clang::AnnotateAttr>(), [&](const auto* attr) {
        return annotation_name(*attr) == name;
    });
}

auto type_annotation(clang::QualType type, llvm::StringRef name) -> const clang::AnnotateAttr* {
    if (type.isNull() || type->isDependentType()) return nullptr;
    return record_annotation(type->getAsCXXRecordDecl(), name);
}

auto record_annotation(const clang::CXXRecordDecl* record, llvm::StringRef name)
    -> const clang::AnnotateAttr* {
    if (record == nullptr) return nullptr;
    const auto find = [name](const clang::CXXRecordDecl& definition) -> const clang::AnnotateAttr* {
        for (const auto* declaration : definition.redecls())
            for (const auto* attribute : declaration->specific_attrs<clang::AnnotateAttr>())
                if (attribute->getAnnotation() == name) return attribute;
        return nullptr;
    };
    if (const auto* direct = find(*record)) return direct;
    const auto* pattern = record->getTemplateInstantiationPattern();
    return pattern == nullptr || pattern == record ? nullptr : find(*pattern);
}

auto is_borrowed(clang::QualType type) -> bool {
    return type_annotation(type, borrowed_annotation) != nullptr;
}

auto borrows_from_caller(const clang::VarDecl& variable) -> bool {
    return llvm::isa<clang::ParmVarDecl>(variable) && is_borrowed(variable.getType());
}

auto is_owner(clang::QualType type) -> bool {
    return type_annotation(type, owner_annotation) != nullptr ||
           (! type.isNull() && type->isRecordType() && is_rstd_coroutine_task(type));
}

struct FunctionEffects {
    bool                 stable_receiver {};
    bool                 borrows_receiver {};
    bool                 consumes_receiver {};
    bool                 preserves_receiver {};
    bool                 coroutine_entry {};
    llvm::SmallBitVector stable_parameters;
    llvm::SmallBitVector invalidates_parameters;
    llvm::SmallBitVector borrows_parameters;
    llvm::SmallBitVector consumes_parameters;
    llvm::SmallBitVector preserves_parameters;
    const Invalidations* inferred {};
    const PlaceEffects*  frame_captures {};
    const PlaceEffects*  returned_borrow {};
};

auto function_effects(const clang::FunctionDecl& function) -> FunctionEffects {
    FunctionEffects effects;
    effects.stable_receiver = lock_guard_access(function);
    effects.stable_parameters.resize(function.getNumParams());
    effects.invalidates_parameters.resize(function.getNumParams());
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
            if (annotated(*parameter, "safety::invalidates"))
                effects.invalidates_parameters[i] = true;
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
        for (unsigned i = 0; i < function.getNumParams(); ++i) {
            if (inherited.stable_parameters[i]) effects.stable_parameters[i] = true;
            if (inherited.invalidates_parameters[i]) effects.invalidates_parameters[i] = true;
            if (inherited.borrows_parameters[i]) effects.borrows_parameters[i] = true;
            if (inherited.consumes_parameters[i]) effects.consumes_parameters[i] = true;
            if (inherited.preserves_parameters[i]) effects.preserves_parameters[i] = true;
        }
    }
    return effects;
}

auto has_lifetimebound_source(const clang::FunctionDecl& function) -> bool {
    const auto effects = function_effects(function);
    return effects.borrows_receiver || effects.borrows_parameters.any();
}

auto local_variable(const clang::Expr* expression) -> const clang::VarDecl* {
    if (expression == nullptr) return nullptr;
    const auto* reference = llvm::dyn_cast<clang::DeclRefExpr>(expression->IgnoreParenImpCasts());
    if (! reference) return nullptr;
    // Tuple-like decompositions bind each name to a hidden reference initialized by get<I>.
    const auto* binding = llvm::dyn_cast<clang::BindingDecl>(reference->getDecl());
    const auto* variable =
        binding ? binding->getHoldingVar() : llvm::dyn_cast<clang::VarDecl>(reference->getDecl());
    return variable && variable->hasLocalStorage() ? variable : nullptr;
}

auto overlap(const Place& first, const Place& second) -> Overlap {
    if (! first || ! second || first.root != second.root || first.temporary != second.temporary)
        return Overlap::Disjoint;
    if (first.indirect || second.indirect) return Overlap::Possible;
    auto result = Overlap::Definite;
    for (const auto& [a, b] : llvm::zip(first.path, second.path)) {
        if (a.is_unknown_index() || b.is_unknown_index()) {
            result = Overlap::Possible;
        } else if (a != b) {
            if (a.field != nullptr && b.field != nullptr &&
                (a.field->getParent() != b.field->getParent() || a.field->getParent()->isUnion() ||
                 a.field->hasAttr<clang::NoUniqueAddressAttr>() ||
                 b.field->hasAttr<clang::NoUniqueAddressAttr>()))
                return Overlap::Possible;
            return Overlap::Disjoint;
        }
    }
    return result;
}

auto covers(const Place& target, const Place& previous) -> bool {
    return target && previous && target.root == previous.root &&
           target.temporary == previous.temporary && ! target.indirect && ! previous.indirect &&
           target.path.size() <= previous.path.size() &&
           std::ranges::none_of(target.path, &Projection::is_unknown_index) &&
           std::ranges::equal(target.path,
                              llvm::ArrayRef(previous.path).take_front(target.path.size()));
}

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

auto argument_for(const Call& call, int root) -> const clang::Expr* {
    if (root == -1) return call.receiver;
    if (root < 0 || static_cast<std::size_t>(root) >= call.arguments.size()) return nullptr;
    return call.arguments[root];
}

auto parameter_type(const Call& call, int root) -> clang::QualType {
    if (root < 0 || ! call.function || static_cast<unsigned>(root) >= call.function->getNumParams())
        return {};
    return call.function->getParamDecl(root)->getType();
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

auto writable_pointee(clang::QualType type) -> bool {
    auto pointee = type->getPointeeType();
    return ! pointee.isNull() && ! pointee.isConstQualified();
}

auto indirect_signature(const clang::Stmt& statement) -> const clang::FunctionProtoType* {
    const auto* call = llvm::dyn_cast<clang::CallExpr>(&statement);
    if (call == nullptr) return nullptr;
    const auto* callee = call->getCallee()->IgnoreParens();
    if (const auto* member = llvm::dyn_cast<clang::BinaryOperator>(callee);
        member != nullptr &&
        (member->getOpcode() == clang::BO_PtrMemD || member->getOpcode() == clang::BO_PtrMemI))
        callee = member->getRHS();
    auto type = callee->getType()->getPointeeType();
    return type.isNull() ? nullptr : type->getAs<clang::FunctionProtoType>();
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

auto projection_base(const clang::Expr& expression) -> const clang::Expr* {
    if (const auto* member = llvm::dyn_cast<clang::MemberExpr>(&expression)) {
        const auto* field = llvm::dyn_cast<clang::FieldDecl>(member->getMemberDecl());
        if (field != nullptr &&
            (! field->getType()->isReferenceType() || ! field_lifetime(*field).empty()) &&
            (! member->isArrow() ||
             llvm::isa<clang::CXXThisExpr>(member->getBase()->IgnoreParenImpCasts())))
            return member->getBase();
    }
    if (const auto* subscript = llvm::dyn_cast<clang::ArraySubscriptExpr>(&expression);
        subscript != nullptr &&
        subscript->getBase()->IgnoreParenImpCasts()->getType()->isArrayType())
        return subscript->getBase();
    return nullptr;
}

auto resolve_place(const clang::FunctionDecl&            function,
                   const clang::Expr*                    expression,
                   PlaceKind                             kind,
                   llvm::ArrayRef<const clang::VarDecl*> aliases) -> Place {
    const auto* operand = owner_operand(expression);
    if (operand != nullptr) expression = operand;
    if (expression == nullptr) return {};
    if (kind == PlaceKind::Storage) {
        if (const auto* cleanup = llvm::dyn_cast<clang::ExprWithCleanups>(expression))
            return resolve_place(function, cleanup->getSubExpr(), kind, aliases);
        if (const auto* temporary = llvm::dyn_cast<clang::MaterializeTemporaryExpr>(expression))
            return { .temporary = temporary };
    }
    expression = expression->IgnoreParenImpCasts();
    if (llvm::isa<clang::CXXThisExpr>(expression)) return { &function, {} };
    if (kind == PlaceKind::Storage)
        if (const auto* temporary = llvm::dyn_cast<clang::MaterializeTemporaryExpr>(expression))
            return { .temporary = temporary };
    if (const auto* base = projection_base(*expression)) {
        auto place = resolve_place(function, base, kind, aliases);
        if (! place || place.indirect) return place;
        if (kind == PlaceKind::Storage && expression->getType()->isPointerType())
            return { place.root, {}, true, place.temporary };
        if (const auto* member = llvm::dyn_cast<clang::MemberExpr>(expression)) {
            place.path.push_back(
                { .field = llvm::cast<clang::FieldDecl>(member->getMemberDecl()) });
        } else {
            const auto* index      = llvm::cast<clang::ArraySubscriptExpr>(expression)->getIdx();
            auto        value      = index->getIntegerConstantExpr(function.getASTContext());
            auto        projection = Projection {};
            if (value && ! value->isNegative() && value->getActiveBits() <= 64)
                projection.index = value->getZExtValue();
            place.path.push_back(projection);
        }
        return place;
    }
    if (const auto* member = llvm::dyn_cast<clang::MemberExpr>(expression)) {
        if (kind != PlaceKind::Storage || ! llvm::isa<clang::FieldDecl>(member->getMemberDecl()))
            return {};
        auto place = resolve_place(function, member->getBase(), kind, aliases);
        // Indirect accesses can alias other fields of the same root.
        return { place.root, {}, true, place.temporary };
    }
    if (const auto* unary = llvm::dyn_cast<clang::UnaryOperator>(expression)) {
        const auto* subexpression = unary->getSubExpr()->IgnoreParenImpCasts();
        if (unary->getOpcode() == clang::UO_AddrOf && kind == PlaceKind::Storage)
            return resolve_place(function, subexpression, kind, aliases);
        if (unary->getOpcode() == clang::UO_Deref &&
            (kind == PlaceKind::Storage || llvm::isa<clang::CXXThisExpr>(subexpression)))
            return resolve_place(function, subexpression, kind, aliases);
    }
    const auto* variable = local_variable(expression);
    if (variable == nullptr ||
        (kind == PlaceKind::Owner && variable->getDeclContext() != &function))
        return {};
    if (llvm::isa<clang::ParmVarDecl>(variable)) return { variable, {} };
    const auto type = variable->getType();
    if (type->isReferenceType() ||
        (kind == PlaceKind::Storage && type->isPointerType() && type.isConstQualified())) {
        if (llvm::is_contained(aliases, variable)) return {};
        llvm::SmallVector<const clang::VarDecl*, 4> path(aliases.begin(), aliases.end());
        path.push_back(variable);
        return resolve_place(function, variable->getInit(), kind, path);
    }
    return type->isPointerType() ? Place {} : Place { variable, {} };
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

auto writable_receiver(const Call& call, const FunctionEffects& effects) -> bool {
    const auto* method = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(call.function);
    return call.receiver != nullptr && method != nullptr && ! method->isConst() &&
           ! effects.stable_receiver;
}

auto writable_argument(const Call& call, const FunctionEffects& effects, unsigned index) -> bool {
    return writable_pointee(call.function->getParamDecl(index)->getType()) &&
           ! effects.stable_parameters[index];
}

auto consuming_receiver(const Call& call, const FunctionEffects& effects) -> bool {
    const auto* method = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(call.function);
    return method != nullptr && ! method->isConst() &&
           (effects.consumes_receiver ||
            (method->getRefQualifier() == clang::RQ_RValue && ! effects.preserves_receiver));
}

auto consuming_argument(const Call& call, const FunctionEffects& effects, unsigned index) -> bool {
    return effects.consumes_parameters[index] ||
           (writable_rvalue_reference(call.function->getParamDecl(index)->getType()) &&
            ! effects.preserves_parameters[index]);
}

auto field_key(const clang::FieldDecl& field) -> std::string {
    auto usr = lito::plugin::declaration_usr(field);
    if (usr.empty()) return {};
    auto key = "f" + usr.str().str();
    if (const auto* module = field.getOwningModuleForLinkage();
        module != nullptr && module->isNamedModule()) {
        auto name = module->getTopLevelModuleName();
        key += std::format(" module {}:{}", name.size(), name.str());
    }
    return key;
}

auto effect_path(llvm::ArrayRef<Projection> projections)
    -> std::optional<std::vector<std::string>> {
    auto path = std::vector<std::string> {};
    for (const auto& projection : projections) {
        if (projection.field != nullptr) {
            auto key = field_key(*projection.field);
            if (key.empty()) return std::nullopt;
            path.push_back(std::move(key));
        } else {
            path.push_back(projection.index ? std::format("i{}", *projection.index) : "i");
        }
    }
    return path;
}

auto relative_source(const clang::FunctionDecl& function, const Place& place)
    -> std::optional<RelativePlace> {
    if (! place || place.indirect || place.temporary != nullptr || place.root == nullptr)
        return std::nullopt;
    auto relative = RelativePlace { -1, {} };
    if (place.root != &function) {
        const auto* parameter = llvm::dyn_cast<clang::ParmVarDecl>(place.root);
        if (parameter == nullptr || parameter->getDeclContext() != &function) return std::nullopt;
        auto type = parameter->getType();
        if (! type->isReferenceType() && ! type->isPointerType() && ! is_borrowed(type) &&
            ! is_rstd_coroutine_task(type))
            return std::nullopt;
        relative.root = static_cast<int>(parameter->getFunctionScopeIndex());
    }
    auto path = effect_path(place.path);
    if (! path) return std::nullopt;
    relative.path = std::move(*path);
    return relative;
}

auto summary_call(const clang::FunctionDecl& function, const Call& call) -> EffectCall {
    if (call.function == nullptr) return {};
    const auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(call.function);
    auto        result =
        EffectCall { method != nullptr && method->isVirtual() ? std::string {}
                                                              : effect_symbol(*call.function) };
    for (int slot = -1; slot < static_cast<int>(call.function->getNumParams()); ++slot)
        if (auto place = relative_source(
                function, resolve_place(function, argument_for(call, slot), PlaceKind::Storage)))
            result.arguments.emplace(slot, std::move(*place));
    return result;
}

auto relative_place(const clang::FunctionDecl&    function,
                    const Place&                  place,
                    std::optional<RelativePlace>& result) -> bool {
    if (! place || place.indirect || place.temporary != nullptr) return false;
    if (place.root != &function && place.root->getDeclContext() != &function) return false;
    const auto* parameter = llvm::dyn_cast<clang::ParmVarDecl>(place.root);
    if (place.root == &function) {
        const auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(&function);
        if (method == nullptr || method->isConst()) return false;
    } else {
        if (parameter == nullptr) return true;
        const auto type = parameter->getType();
        if (type->isPointerType()) return false;
        if (! type->isReferenceType()) return true;
        const auto referent = type->getPointeeType();
        if (referent->isPointerType() || referent.isConstQualified()) return false;
    }
    result = relative_source(function, place);
    return result.has_value();
}

auto project_effect(const clang::FunctionDecl& function,
                    Place                      place,
                    clang::QualType            type,
                    const RelativePlace&       effect,
                    bool                       exact) -> Place {
    if (! place || effect.path.empty()) return place;
    if (place.indirect || type.isNull()) return exact ? Place {} : place;
    auto unresolved = [&] {
        return exact ? Place {} : place;
    };
    for (const auto& step : effect.path) {
        if (step.starts_with('f')) {
            const auto* record = type->getAsRecordDecl();
            if (record == nullptr || (record = record->getDefinition()) == nullptr)
                return unresolved();
            const auto field = llvm::find_if(record->fields(), [&](const auto* candidate) {
                return field_key(*candidate) == step;
            });
            if (field == record->field_end()) return unresolved();
            place.path.push_back({ .field = *field });
            type = (*field)->getType();
        } else if (step.starts_with('i')) {
            const auto* array = function.getASTContext().getAsArrayType(type);
            if (array == nullptr) return unresolved();
            auto index = std::optional<std::uint64_t> {};
            if (step.size() > 1) {
                auto parsed = std::uint64_t {};
                auto [end, error] =
                    std::from_chars(step.data() + 1, step.data() + step.size(), parsed);
                if (error != std::errc {} || end != step.data() + step.size()) return unresolved();
                index = parsed;
            }
            place.path.push_back({ .index = index });
            type = array->getElementType();
        } else {
            return unresolved();
        }
    }
    return place;
}

auto instantiate_effect(const clang::FunctionDecl& function,
                        const clang::Expr*         argument,
                        const RelativePlace&       effect,
                        bool                       exact) -> Place {
    if (argument == nullptr) return {};
    auto type = argument->IgnoreParenImpCasts()->getType();
    if (type->isPointerType()) type = type->getPointeeType();
    return project_effect(
        function, resolve_place(function, argument, PlaceKind::Storage), type, effect, exact);
}

auto extract_invalidations(const clang::FunctionDecl& function,
                           const clang::CFG&          cfg,
                           EffectRecipe&              recipe) -> bool {
    auto target = [&](const clang::Expr* expression, std::optional<RelativePlace>& place) {
        return relative_place(
            function, resolve_place(function, expression, PlaceKind::Storage), place);
    };
    auto write = [&](const clang::Expr* expression) {
        auto place = std::optional<RelativePlace> {};
        if (! target(expression, place)) return false;
        if (place) recipe.direct.insert(std::move(*place));
        return true;
    };

    auto visited = llvm::SmallBitVector(cfg.getNumBlockIDs());
    auto pending = std::vector<const clang::CFGBlock*> { &cfg.getEntry() };
    while (! pending.empty()) {
        const auto* block = pending.back();
        pending.pop_back();
        if (visited[block->getBlockID()]) continue;
        visited.set(block->getBlockID());
        for (const auto& edge : block->succs())
            if (const auto* next = edge.getReachableBlock()) pending.push_back(next);
        for (const auto& element : *block) {
            if (element.getAs<clang::CFGImplicitDtor>()) return false;
            auto item = element.getAs<clang::CFGStmt>();
            if (! item) continue;
            const auto* statement = item->getStmt();
            if (llvm::isa<clang::AsmStmt,
                          clang::CXXNewExpr,
                          clang::CXXDeleteExpr,
                          clang::CXXThrowExpr,
                          clang::ObjCMessageExpr,
                          clang::AtomicExpr>(statement))
                return false;
            if (const auto* construct = llvm::dyn_cast<clang::CXXConstructExpr>(statement);
                construct != nullptr) {
                if (! construct->getConstructor()->isTrivial() ||
                    (construct->getConstructor()->isMoveConstructor() &&
                     ! write(construct->getArg(0))))
                    return false;
            }
            if (const auto* binary = llvm::dyn_cast<clang::BinaryOperator>(statement);
                binary != nullptr && binary->isAssignmentOp() && ! write(binary->getLHS()))
                return false;
            if (const auto* unary = llvm::dyn_cast<clang::UnaryOperator>(statement);
                unary != nullptr && unary->isIncrementDecrementOp() && ! write(unary->getSubExpr()))
                return false;
            const auto* invocation = llvm::dyn_cast<clang::CallExpr>(statement);
            if (invocation == nullptr) continue;
            if (value_category_cast(*invocation)) {
                if (explicit_move(*invocation) && ! write(invocation->getArg(0))) return false;
                continue;
            }
            const auto call = call_from(*invocation);
            if (call.function == nullptr) return false;
            const auto  effects = function_effects(*call.function);
            const auto* method  = llvm::dyn_cast<clang::CXXMethodDecl>(call.function);
            auto        edge    = EffectCall { method != nullptr && method->isVirtual()
                                                   ? std::string {}
                                                   : effect_symbol(*call.function),
                                               {} };
            auto        bind    = [&](int slot, const clang::Expr* expression, bool consumes) {
                auto place = std::optional<RelativePlace> {};
                if (! target(expression, place)) return false;
                if (place) {
                    if (consumes) recipe.direct.insert(*place);
                    edge.arguments.emplace(slot, std::move(*place));
                }
                return true;
            };
            if (writable_receiver(call, effects) &&
                ! bind(-1, call.receiver, consuming_receiver(call, effects)))
                return false;
            for (unsigned i = 0;
                 i < std::min<std::size_t>(call.arguments.size(), call.function->getNumParams());
                 ++i)
                if (writable_argument(call, effects, i) &&
                    ! bind(static_cast<int>(i),
                           call.arguments[i],
                           effects.invalidates_parameters[i] ||
                               consuming_argument(call, effects, i)))
                    return false;
            recipe.calls.push_back(std::move(edge));
        }
    }
    return true;
}

struct MovedOwner {
    Place                 owner;
    clang::SourceLocation location;
    bool                  possible {};
};

using OwnerState = std::vector<MovedOwner>;

auto moved_owner(OwnerState& state, const Place& owner) {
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

struct FrameCapture {
    const clang::VarDecl* binding;
    Place                 source;
    clang::SourceLocation expired;
    bool                  view {};
    bool                  writable {};
};

using FrameCaptures    = std::vector<FrameCapture>;
using ReturnedBindings = std::unordered_map<const clang::VarDecl*, ReturnedPlaces>;

enum class FrameUse
{
    Resume,
    Schedule,
    Escape
};

struct ViewRange {
    enum class Part
    {
        Whole,
        Pair,
        Left,
        Right
    };
    const clang::VarDecl* base {};
    Part                  part {};
    BorrowInterval        interval;

    auto operator==(const ViewRange&) const -> bool = default;
};

using ViewRanges = std::unordered_map<const clang::VarDecl*, ViewRange>;

struct FunctionState {
    ViewRanges       ranges;
    BorrowState      borrows;
    OwnerState       owners;
    ObjectLifetime   objects;
    TypeState        types;
    CoroutineFrames  frames;
    FrameCaptures    captures;
    ReturnedBindings alias_views;
    LocalPointers    pointers;
    BorrowEscapes    escapes;
};

struct Access {
    Place                 owner;
    const clang::VarDecl* view;
    clang::SourceLocation location;
    Place                 storage {};
    bool                  writes {};
    const clang::Expr*    expression {};
    EscapePath            value_path;
};

auto borrow_access_path(const Place& storage, const clang::VarDecl* view) -> EscapePath {
    if (view == nullptr || storage.root != view || storage.indirect) return {};
    return effect_path(storage.path).value_or(EscapePath {});
}

struct Bind {
    const clang::VarDecl*       variable;
    const clang::Expr*          expression;
    const clang::CXXMethodDecl* assignment {};
    bool                        loan_value_only {};
    EscapePath                  value_path;
};

struct Invocation {
    const clang::Stmt* statement;
    Call               call;
};

struct Reinitialization {
    Place target;
};

struct LifetimeEnd {
    const clang::VarDecl* variable;
    clang::SourceLocation location;
};

struct Destruction {
    const clang::VarDecl* variable;
};

struct Invalidation {
    Place                 place;
    clang::SourceLocation location;
    const clang::Expr*    pointer {};
};

using Event = std::variant<Access,
                           Bind,
                           Invocation,
                           Reinitialization,
                           Destruction,
                           LifetimeEnd,
                           Invalidation,
                           const clang::ReturnStmt*,
                           const clang::CoreturnStmt*,
                           const clang::CoroutineSuspendExpr*>;

struct ProgramPoint {
    clang::CFGElement           element;
    llvm::SmallVector<Event, 2> events;
};

using BlockEvents = std::vector<std::vector<ProgramPoint>>;

auto storage_borrow(const clang::VarDecl* binding, Place place) -> Borrow {
    clang::SourceLocation ends;
    if (const auto* temporary = place.temporary;
        temporary && temporary->getStorageDuration() == clang::SD_FullExpression)
        ends = temporary->getEndLoc();
    return { .view = binding, .owner = std::move(place), .invalidation = ends };
}

auto merge_borrows(BorrowState& state, const BorrowState& incoming) -> bool {
    const auto size = state.size();
    for (const auto& borrow : incoming) {
        if (std::ranges::none_of(state, [&](const Borrow& existing) {
                return existing.view == borrow.view && existing.owner == borrow.owner &&
                       existing.invalidation.isValid() == borrow.invalidation.isValid() &&
                       existing.diagnosed_at_move == borrow.diagnosed_at_move &&
                       existing.lifetime_only == borrow.lifetime_only &&
                       existing.slot_reference == borrow.slot_reference &&
                       existing.value_path == borrow.value_path && same_loan(existing, borrow);
            }))
            state.push_back(borrow);
    }
    return state.size() != size;
}

auto project_borrow_values(BorrowState values, const EscapePath& select, const EscapePath& prefix)
    -> BorrowState {
    std::erase_if(values, [&](auto& borrow) {
        if (borrow_path_prefix(select, borrow.value_path)) {
            borrow.value_path.erase(borrow.value_path.begin(),
                                    borrow.value_path.begin() + select.size());
        } else if (borrow_path_prefix(borrow.value_path, select)) {
            borrow.value_path.clear();
        } else {
            return true;
        }
        if (prefix.size() + borrow.value_path.size() <= 16)
            borrow.value_path.insert(borrow.value_path.begin(), prefix.begin(), prefix.end());
        else
            borrow.value_path.clear();
        return false;
    });
    return values;
}

auto merge_captures(FrameCaptures& state, const FrameCaptures& incoming) -> bool {
    const auto size = state.size();
    for (const auto& capture : incoming)
        if (std::ranges::none_of(state, [&](const FrameCapture& previous) {
                return previous.binding == capture.binding && previous.source == capture.source &&
                       previous.expired.isValid() == capture.expired.isValid() &&
                       previous.view == capture.view && previous.writable == capture.writable;
            }))
            state.push_back(capture);
    return state.size() != size;
}

auto borrow_value(const clang::Expr* expression, bool verify_copy = false) -> const clang::Expr* {
    if (expression == nullptr) return nullptr;
    expression = expression->IgnoreParenImpCasts();
    if (const auto* cleanup = llvm::dyn_cast<clang::ExprWithCleanups>(expression))
        return borrow_value(cleanup->getSubExpr(), verify_copy);
    if (const auto* temporary = llvm::dyn_cast<clang::MaterializeTemporaryExpr>(expression))
        return borrow_value(temporary->getSubExpr(), verify_copy);
    if (const auto* temporary = llvm::dyn_cast<clang::CXXBindTemporaryExpr>(expression))
        return borrow_value(temporary->getSubExpr(), verify_copy);
    if (const auto* copy = llvm::dyn_cast<clang::CXXConstructExpr>(expression);
        copy != nullptr && copy->getConstructor()->isCopyOrMoveConstructor() &&
        (! verify_copy || copy->getConstructor()->isTrivial() ||
         copy->getConstructor()->isDefaulted() || is_rstd_coroutine_task(copy->getType())))
        return borrow_value(copy->getArg(0), verify_copy);
    return expression;
}

auto native_borrow(clang::QualType type) -> bool {
    return type->isReferenceType() || type->isPointerType();
}

constexpr unsigned result_argument_depth = 3;

auto returned_binding_variable(const clang::Expr* value) -> const clang::VarDecl* {
    auto* variable = local_variable(value);
    while (variable != nullptr && variable->getType()->isReferenceType()) {
        const auto* alias = local_variable(owner_operand(variable->getInit()));
        if (alias == nullptr || alias == variable) break;
        variable = alias;
    }
    return variable;
}

auto merge_returned_places(ReturnedPlaces& into, const ReturnedPlaces& from) -> bool {
    auto changed = (from.direct.unknown && ! into.direct.unknown) ||
                   (from.borrow_sources && ! into.borrow_sources);
    into.direct.unknown |= from.direct.unknown;
    into.borrow_sources |= from.borrow_sources;
    for (const auto& place : from.direct.places) changed |= into.direct.places.insert(place).second;
    for (const auto& place : from.direct.writable)
        changed |= into.direct.writable.insert(place).second;
    for (const auto& place : from.direct.views) changed |= into.direct.views.insert(place).second;
    for (const auto& edge : from.forwarded) {
        if (llvm::is_contained(into.forwarded, edge)) continue;
        if (into.forwarded.size() == 32) {
            changed |= ! into.direct.unknown;
            into.direct.unknown = true;
            break;
        }
        into.forwarded.push_back(edge);
        changed = true;
    }
    return changed;
}

auto merge_returned_bindings(ReturnedBindings& into, const ReturnedBindings& from) -> bool {
    auto changed = false;
    for (const auto& [variable, binding] : from) {
        auto [slot, inserted] = into.try_emplace(variable, binding);
        changed |= inserted || merge_returned_places(slot->second, binding);
    }
    return changed;
}

auto summarized_assignment(const clang::Stmt& statement)
    -> std::pair<const clang::Expr*, const clang::Expr*> {
    if (llvm::isa<clang::CallExpr>(statement)) return assignment_operands(call_from(statement));
    if (const auto* binary = llvm::dyn_cast<clang::BinaryOperator>(&statement);
        binary != nullptr && binary->getOpcode() == clang::BO_Assign)
        return { binary->getLHS(), binary->getRHS() };
    return {};
}

auto collect_returned_places(
    const clang::FunctionDecl&                                                      function,
    const clang::CFG&                                                               cfg,
    llvm::function_ref<bool(const clang::VarDecl&)>                                 tracks,
    llvm::function_ref<ReturnedPlaces(const clang::Expr*, const ReturnedBindings&)> summarize)
    -> ReturnedPlaces {
    auto unknown           = ReturnedPlaces {};
    unknown.direct.unknown = true;
    auto  result           = ReturnedPlaces {};
    auto  inputs           = std::vector<std::optional<ReturnedBindings>>(cfg.getNumBlockIDs());
    auto  pending          = std::vector<const clang::CFGBlock*> { &cfg.getEntry() };
    auto& entry            = inputs[cfg.getEntry().getBlockID()].emplace();
    for (const auto* parameter : function.parameters()) {
        if (! tracks(*parameter)) continue;
        auto  place   = relative_source(function, Place { parameter, {} });
        auto& binding = entry[parameter];
        if (place)
            binding.direct.places.insert(std::move(*place));
        else
            binding.direct.unknown = true;
    }

    while (! pending.empty()) {
        const auto* block = pending.back();
        pending.pop_back();
        auto bindings = *inputs[block->getBlockID()];
        for (const auto& element : *block) {
            const auto item = element.getAs<clang::CFGStmt>();
            if (! item) continue;
            const auto* statement = item->getStmt();
            if (const auto* returned = llvm::dyn_cast<clang::ReturnStmt>(statement)) {
                merge_returned_places(result, summarize(returned->getRetValue(), bindings));
                continue;
            }
            if (const auto* declarations = llvm::dyn_cast<clang::DeclStmt>(statement)) {
                for (const auto* declaration : declarations->decls())
                    if (const auto* variable = llvm::dyn_cast<clang::VarDecl>(declaration);
                        variable != nullptr && variable->hasLocalStorage() && tracks(*variable))
                        bindings.insert_or_assign(variable,
                                                  summarize(variable->getInit(), bindings));
                continue;
            }
            const auto [lhs, rhs] = summarized_assignment(*statement);
            if (const auto* target = returned_binding_variable(lhs);
                target != nullptr && ! target->getType()->isReferenceType() &&
                bindings.contains(target)) {
                const auto* method =
                    llvm::dyn_cast_or_null<clang::CXXMethodDecl>(call_from(*statement).function);
                bindings.at(target) =
                    method == nullptr || method->isDefaulted() ? summarize(rhs, bindings) : unknown;
                continue;
            }
            auto forget = [&](const clang::Expr* expression, bool address) {
                if (expression == nullptr) return;
                const auto* value = owner_operand(borrow_value(expression));
                if (address) {
                    const auto* unary = llvm::dyn_cast_or_null<clang::UnaryOperator>(value);
                    if (unary == nullptr || unary->getOpcode() != clang::UO_AddrOf) return;
                    value = unary->getSubExpr();
                }
                const auto* variable = returned_binding_variable(value);
                if (variable != nullptr && ! variable->getType()->isReferenceType() &&
                    ! variable->getType().isConstQualified() && bindings.contains(variable))
                    bindings.at(variable) = unknown;
            };
            if (const auto* binary = llvm::dyn_cast<clang::BinaryOperator>(statement);
                binary != nullptr && binary->isCompoundAssignmentOp())
                forget(binary->getLHS(), false);
            if (const auto* unary = llvm::dyn_cast<clang::UnaryOperator>(statement);
                unary != nullptr &&
                (unary->isIncrementDecrementOp() || unary->getOpcode() == clang::UO_AddrOf))
                forget(unary->getSubExpr(), false);
            const auto* invocation = llvm::dyn_cast<clang::CallExpr>(statement);
            if (invocation == nullptr || value_category_cast(*invocation)) continue;
            const auto call = call_from(*invocation);
            const auto kind = task_call_kind(call);
            if (kind == TaskCallKind::IntoCoro || kind == TaskCallKind::IntoFuture) continue;
            if (const auto* method = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(call.function);
                method != nullptr && ! method->isConst())
                forget(call.receiver, false);
            const auto* signature =
                call.function == nullptr ? indirect_signature(*invocation) : nullptr;
            for (unsigned i = 0; i < call.arguments.size(); ++i) {
                auto type = clang::QualType {};
                if (call.function != nullptr && i < call.function->getNumParams())
                    type = call.function->getParamDecl(i)->getType();
                else if (signature != nullptr && i < signature->getNumParams())
                    type = signature->getParamType(i);
                if (type.isNull()) {
                    forget(call.arguments[i], false);
                    forget(call.arguments[i], true);
                } else if (writable_pointee(type)) {
                    forget(call.arguments[i], type->isPointerType());
                }
            }
        }
        for (const auto& edge : block->succs()) {
            const auto* next = edge.getReachableBlock();
            if (next == nullptr) continue;
            auto& input = inputs[next->getBlockID()];
            if (! input) {
                input = bindings;
                pending.push_back(next);
                continue;
            }
            if (merge_returned_bindings(*input, bindings)) pending.push_back(next);
        }
    }
    return result;
}

auto limit_result_arguments(ReturnedPlaces& sources, unsigned remaining) -> void {
    if (remaining == 0) {
        sources.direct.unknown |= ! sources.forwarded.empty();
        sources.forwarded.clear();
        return;
    }
    for (auto& call : sources.forwarded)
        for (auto& [slot, argument] : call.argument_sources)
            limit_result_arguments(argument, remaining - 1);
}

auto bind_result_argument(EffectCall& call, int slot, ReturnedPlaces argument) -> void {
    call.arguments.erase(slot);
    limit_result_arguments(argument, result_argument_depth - 1);
    if (! argument.direct.unknown && argument.direct.writable.empty() &&
        argument.direct.views.empty() && argument.direct.places.size() == 1 &&
        argument.forwarded.empty()) {
        call.arguments.emplace(slot, *argument.direct.places.begin());
        return;
    }
    call.argument_sources.insert_or_assign(slot, std::move(argument));
}

auto summarize_return_borrow(const clang::FunctionDecl& function,
                             const clang::Expr*         expression,
                             const ReturnedBindings&    bindings,
                             unsigned                   depth = 0) -> ReturnedPlaces {
    auto        result = ReturnedPlaces {};
    const auto* value  = borrow_value(expression, true);
    if (const auto* operand = owner_operand(value)) value = operand;
    const auto add = [&](const Place& source) {
        auto place = relative_source(function, source);
        if (place && source.root != &function && ! place->path.empty() &&
            ! native_borrow(source.root->getType()))
            place.reset();
        if (place)
            result.direct.places.insert(std::move(*place));
        else
            result.direct.unknown = true;
    };
    if (value == nullptr) {
        result.direct.unknown = true;
    } else if (const auto* branch = llvm::dyn_cast<clang::ConditionalOperator>(value)) {
        bool choice;
        if (branch->getCond()->EvaluateAsBooleanCondition(choice, function.getASTContext()))
            return summarize_return_borrow(
                function, choice ? branch->getTrueExpr() : branch->getFalseExpr(), bindings, depth);
        result = summarize_return_borrow(function, branch->getTrueExpr(), bindings, depth);
        merge_returned_places(
            result, summarize_return_borrow(function, branch->getFalseExpr(), bindings, depth));
    } else if (const auto* unary = llvm::dyn_cast<clang::UnaryOperator>(value);
               unary != nullptr && unary->getOpcode() == clang::UO_Deref) {
        return summarize_return_borrow(function, unary->getSubExpr(), bindings, depth);
    } else if (const auto* variable = returned_binding_variable(value);
               bindings.contains(variable)) {
        return bindings.at(variable);
    } else if (const auto call = call_from(*value);
               call.function != nullptr && llvm::isa<clang::CallExpr>(value)) {
        if (depth >= result_argument_depth) return { .direct = { .unknown = true } };
        auto edge = summary_call(function, call);
        for (auto root = -1; root < static_cast<int>(call.function->getNumParams()); ++root) {
            const auto* argument = argument_for(call, root);
            if (argument == nullptr) continue;
            const auto type =
                root < 0 ? clang::QualType {} : call.function->getParamDecl(root)->getType();
            if (root < 0 ? ! argument->isGLValue() : ! (native_borrow(type) || is_borrowed(type)))
                continue;
            const auto* source = owner_operand(borrow_value(argument, true));
            if (const auto binding = bindings.find(returned_binding_variable(source));
                binding != bindings.end()) {
                bind_result_argument(edge, root, binding->second);
            } else if (! edge.arguments.contains(root) &&
                       llvm::isa_and_nonnull<clang::CallExpr,
                                             clang::ConditionalOperator,
                                             clang::UnaryOperator,
                                             clang::MemberExpr>(source)) {
                bind_result_argument(
                    edge, root, summarize_return_borrow(function, argument, bindings, depth + 1));
            }
        }
        const auto contract     = function_effects(*call.function);
        const auto add_fallback = [&](int root) {
            if (! edge.fallback) edge.fallback.emplace();
            if (const auto where = edge.arguments.find(root); where != edge.arguments.end())
                edge.fallback->places.insert(where->second);
            else if (edge.argument_sources.contains(root))
                edge.fallback_arguments.emplace(root, false);
            else
                edge.fallback->unknown = true;
        };
        if (contract.borrows_receiver) add_fallback(-1);
        for (unsigned i = 0; i < call.function->getNumParams(); ++i)
            if (contract.borrows_parameters[i]) add_fallback(static_cast<int>(i));
        result.forwarded.push_back(std::move(edge));
    } else if (auto aggregate = aggregate_loan_origin(function, *value)) {
        add(*aggregate);
    } else if (value->isNullPointerConstant(function.getASTContext(),
                                            clang::Expr::NPC_ValueDependentIsNotNull)) {
        return result;
    } else if (const auto* unary = llvm::dyn_cast<clang::UnaryOperator>(value);
               unary != nullptr && unary->getOpcode() == clang::UO_AddrOf) {
        // A pointer variable and the object it points to occupy different storage.
        if (unary->getSubExpr()->getType()->isPointerType())
            result.direct.unknown = true;
        else
            return summarize_return_borrow(function, unary->getSubExpr(), bindings, depth);
    } else if (auto place = resolve_place(function, value, PlaceKind::Storage);
               place && ! place.indirect) {
        add(place);
    } else if (const auto* member = llvm::dyn_cast<clang::MemberExpr>(value)) {
        const auto* field = llvm::dyn_cast<clang::FieldDecl>(member->getMemberDecl());
        auto        key   = field == nullptr ? std::string {} : field_key(*field);
        if (key.empty() || native_borrow(field->getType()) ||
            (! member->isArrow() && is_borrowed(member->getBase()->getType())))
            return { .direct = { .unknown = true } };
        auto base = summarize_return_borrow(function, member->getBase(), bindings, depth);
        result.direct.unknown = base.direct.unknown || ! base.forwarded.empty();
        for (auto source : base.direct.places) {
            if (source.path.size() < 16)
                source.path.push_back(key);
            else
                result.direct.unknown = true;
            result.direct.places.insert(std::move(source));
        }
    } else {
        result.direct.unknown = true;
    }
    return result;
}

auto extract_return_borrows(const clang::FunctionDecl& function, const clang::CFG& cfg)
    -> std::optional<ReturnedPlaces> {
    const auto result = function.getReturnType();
    if (! native_borrow(result) && ! is_borrowed(result) &&
        loan_permission(function) == LoanPermission::Legacy)
        return std::nullopt;
    return collect_returned_places(
        function,
        cfg,
        [](const clang::VarDecl& variable) {
            const auto type = variable.getType();
            return native_borrow(type) || is_borrowed(type);
        },
        [&](const clang::Expr* expression, const ReturnedBindings& bindings) {
            return summarize_return_borrow(function, expression, bindings);
        });
}

auto borrow_binding(const clang::Expr* expression) -> const clang::VarDecl* {
    if (expression == nullptr) return nullptr;
    expression = expression->IgnoreParenImpCasts();
    if (const auto* member = llvm::dyn_cast<clang::MemberExpr>(expression))
        return borrow_binding(member->getBase());
    if (const auto* index = llvm::dyn_cast<clang::ArraySubscriptExpr>(expression))
        return borrow_binding(index->getBase());
    if (const auto* unary = llvm::dyn_cast<clang::UnaryOperator>(expression);
        unary != nullptr && unary->getOpcode() == clang::UO_Deref)
        return borrow_binding(unary->getSubExpr());
    return local_variable(expression);
}

auto has_loan_effect(const clang::FunctionDecl& callee, const EffectIndex& index) -> bool {
    return loan_permission(callee) != LoanPermission::Legacy || has_lifetime_contract(callee) ||
           has_borrow_writes(callee, index) ||
           llvm::any_of(borrow_transfers(callee, index), [&](const auto& transfer) {
               return ! transfer.path.empty() || ! transfer.origin.input.path.empty() ||
                      (type_annotation(callee.getReturnType(), "safety::borrow_carrier") &&
                       may_carry_borrow(callee.getASTContext(), callee.getReturnType()));
           });
}

auto has_task_calls(const clang::Stmt* statement) -> bool {
    if (statement == nullptr || llvm::isa<clang::LambdaExpr>(statement)) return false;
    if (const auto* expression = llvm::dyn_cast<clang::Expr>(statement);
        expression != nullptr && is_rstd_coroutine_task(expression->getType()))
        return true;
    return llvm::any_of(statement->children(), has_task_calls);
}

auto transferred_task(const Call& call) -> const clang::Expr* {
    const auto kind = task_call_kind(call);
    if (kind != TaskCallKind::IntoFuture && kind != TaskCallKind::IntoCoro) return nullptr;
    if (call.receiver != nullptr) return call.receiver;
    return call.arguments.empty() ? nullptr : call.arguments.front();
}

auto returned_dispatch(const clang::Stmt* statement, const clang::ASTContext& ast)
    -> const clang::CallExpr* {
    if (const auto* branch = llvm::dyn_cast_or_null<clang::IfStmt>(statement)) {
        if (! branch->isConstexpr()) return nullptr;
        if (const auto taken = branch->getNondiscardedCase(ast); taken.has_value())
            return returned_dispatch(*taken, ast);
    } else if (const auto* block = llvm::dyn_cast_or_null<clang::CompoundStmt>(statement)) {
        for (const auto* child : block->body())
            if (const auto* call = returned_dispatch(child, ast)) return call;
    } else if (const auto* returned = llvm::dyn_cast_or_null<clang::ReturnStmt>(statement)) {
        return llvm::dyn_cast_or_null<clang::CallExpr>(borrow_value(returned->getRetValue()));
    }
    return nullptr;
}

struct TraitDispatchSignature {
    const clang::FunctionProtoType* prototype {};
    unsigned                        first_value {};
    bool                            returns_task { true };
};

auto trait_dispatch_signature(const clang::FunctionDecl& wrapper)
    -> std::optional<TraitDispatchSignature> {
    if (wrapper.getQualifiedNameAsString() != "rstd::trait_call" || wrapper.getNumParams() == 0)
        return std::nullopt;
    const auto* dispatch = returned_dispatch(wrapper.getBody(), wrapper.getASTContext());
    if (dispatch == nullptr) return std::nullopt;
    // The trait's API-check instantiation terminates instead of dispatching.
    if (const auto* callee = dispatch->getDirectCallee(); callee != nullptr && callee->isNoReturn())
        return TraitDispatchSignature { .returns_task = false };
    const auto* signature = indirect_signature(*dispatch);
    if (signature == nullptr || dispatch->getNumArgs() != signature->getNumParams() ||
        dispatch->getNumArgs() < wrapper.getNumParams() - 1 ||
        dispatch->getNumArgs() > wrapper.getNumParams())
        return std::nullopt;
    const auto first = dispatch->getNumArgs() - (wrapper.getNumParams() - 1);
    for (unsigned i = 1; i < wrapper.getNumParams(); ++i) {
        const auto* argument = owner_operand(borrow_value(dispatch->getArg(first + i - 1)));
        if (local_variable(argument) != wrapper.getParamDecl(i)) return std::nullopt;
    }
    return TraitDispatchSignature { signature, first };
}

auto task_parameter_type(const clang::FunctionDecl&                   wrapper,
                         const std::optional<TraitDispatchSignature>& dispatch,
                         unsigned                                     index) -> clang::QualType {
    if (index != 0 && dispatch.has_value()) {
        const auto type = dispatch->prototype->getParamType(dispatch->first_value + index - 1);
        // The selected callback owns a value argument regardless of the forwarding reference.
        if (! may_carry_borrow(wrapper.getASTContext(), type) && ! is_rstd_coroutine_task(type))
            return type;
    }
    return wrapper.getParamDecl(index)->getType();
}

auto summarize_task(const clang::FunctionDecl& function,
                    const clang::Expr*         expression,
                    const ReturnedBindings&    bindings,
                    unsigned                   depth = 0) -> ReturnedPlaces {
    auto        result = ReturnedPlaces {};
    const auto* value  = owner_operand(borrow_value(expression));
    if (value == nullptr) return { .direct = { .unknown = true } };
    if (const auto* branch = llvm::dyn_cast<clang::ConditionalOperator>(value)) {
        bool choice;
        if (branch->getCond()->EvaluateAsBooleanCondition(choice, function.getASTContext()))
            return summarize_task(
                function, choice ? branch->getTrueExpr() : branch->getFalseExpr(), bindings, depth);
        result = summarize_task(function, branch->getTrueExpr(), bindings, depth);
        merge_returned_places(result,
                              summarize_task(function, branch->getFalseExpr(), bindings, depth));
        return result;
    }
    if (const auto found = bindings.find(returned_binding_variable(value)); found != bindings.end())
        return found->second;
    const auto call = call_from(*value);
    if (const auto* task = transferred_task(call))
        return summarize_task(function, task, bindings, depth);
    if (call.function == nullptr) return { .direct = { .unknown = true } };
    if (const auto* constructor = llvm::dyn_cast<clang::CXXConstructExpr>(value);
        constructor != nullptr && constructor->getNumArgs() == 0)
        return result;
    if (depth >= result_argument_depth) return { .direct = { .unknown = true } };
    auto       edge         = summary_call(function, call);
    const auto contract     = function_effects(*call.function);
    auto       add_fallback = [&](int root, bool writable, bool view) {
        if (! edge.fallback) edge.fallback.emplace();
        if (const auto source = edge.arguments.find(root); source != edge.arguments.end()) {
            edge.fallback->places.insert(source->second);
            if (writable) edge.fallback->writable.insert(source->second);
            if (view) edge.fallback->views.insert(source->second);
        } else if (edge.argument_sources.contains(root)) {
            edge.fallback_arguments.emplace(root, writable);
        } else {
            edge.fallback->unknown = true;
        }
    };
    if (contract.borrows_receiver)
        add_fallback(-1, ! llvm::cast<clang::CXXMethodDecl>(call.function)->isConst(), false);
    const auto dispatch = trait_dispatch_signature(*call.function);
    if (dispatch && ! dispatch->returns_task) return result;
    for (unsigned i = 0; i < call.function->getNumParams(); ++i) {
        const auto  type     = task_parameter_type(*call.function, dispatch, i);
        const auto* argument = argument_for(call, static_cast<int>(i));
        const auto  is_task  = is_rstd_coroutine_task(type);
        const auto  is_view  = is_borrowed(type);
        if (is_task) {
            bind_result_argument(
                edge, static_cast<int>(i), summarize_task(function, argument, bindings, depth + 1));
        } else if (is_view || native_borrow(type)) {
            const auto* source = owner_operand(borrow_value(argument, true));
            if (const auto found = bindings.find(returned_binding_variable(source));
                found != bindings.end()) {
                bind_result_argument(edge, static_cast<int>(i), found->second);
            } else if (! edge.arguments.contains(static_cast<int>(i)) &&
                       llvm::isa_and_nonnull<clang::CallExpr, clang::ConditionalOperator>(source)) {
                auto held           = summarize_return_borrow(function, argument, bindings);
                held.borrow_sources = true;
                bind_result_argument(edge, static_cast<int>(i), std::move(held));
            }
        }
        if (native_borrow(type) || is_view || is_task)
            add_fallback(static_cast<int>(i), writable_pointee(type), is_view);
    }
    // Without the definition, the signature cannot prove which inputs enter the frame.
    if (edge.fallback) edge.fallback->unknown = true;
    result.forwarded.push_back(std::move(edge));
    return result;
}

auto coroutine_captures(const clang::FunctionDecl& function) -> ReturnedPlaces {
    auto       result = ReturnedPlaces {};
    const auto add    = [&](int root, bool writable, bool view) {
        const auto place = RelativePlace { root, {} };
        result.direct.places.insert(place);
        if (writable) result.direct.writable.insert(place);
        if (view) result.direct.views.insert(place);
    };
    if (const auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(&function);
        method != nullptr && method->isImplicitObjectMemberFunction())
        add(-1, ! method->isConst(), false);
    for (unsigned i = 0; i < function.getNumParams(); ++i) {
        auto type = function.getParamDecl(i)->getType();
        if (native_borrow(type) || is_borrowed(type) || is_rstd_coroutine_task(type))
            add(static_cast<int>(i), writable_pointee(type), is_borrowed(type));
    }
    return result;
}

auto extract_flow_effects(const clang::FunctionDecl&, const clang::CFG&, EffectRecipe&) -> void;

auto extract_effect_recipe(const clang::FunctionDecl& function) -> EffectRecipe {
    auto* body   = function.getBody();
    auto  recipe = EffectRecipe { .complete = false };
    if (body == nullptr || function.isDependentContext() ||
        llvm::isa<clang::CXXConstructorDecl, clang::CXXDestructorDecl>(&function))
        return recipe;
    if (llvm::isa<clang::CoroutineBodyStmt>(body)) {
        if (! is_rstd_coroutine_task(function.getReturnType())) return recipe;
        // Initial suspension defers the body, but copying frame parameters may run user code.
        recipe.complete        = llvm::all_of(function.parameters(), [&](const auto* parameter) {
            const auto type = parameter->getType();
            return type->isReferenceType() ||
                   type.isTriviallyCopyableType(function.getASTContext());
        });
        recipe.coroutine_entry = true;
        recipe.captures        = coroutine_captures(function);
        return recipe;
    }

    clang::CFG::BuildOptions options;
    options.AddEHEdges         = true;
    options.AddImplicitDtors   = true;
    options.AddTemporaryDtors  = true;
    options.AddCXXNewAllocator = true;
    options.AddLifetime        = true;
    options.AddInitializers    = has_lifetime_contract(function);
    options.setAlwaysAdd(clang::Stmt::DeclRefExprClass)
        .setAlwaysAdd(clang::Stmt::MemberExprClass)
        .setAlwaysAdd(clang::Stmt::ArraySubscriptExprClass)
        .setAlwaysAdd(clang::Stmt::UnaryOperatorClass);
    auto cfg = clang::CFG::buildCFG(&function, body, &function.getASTContext(), options);
    if (! cfg) return recipe;
    recipe.complete         = extract_invalidations(function, *cfg, recipe);
    recipe.returned_borrows = extract_return_borrows(function, *cfg);
    if (is_rstd_coroutine_task(function.getReturnType()))
        recipe.captures = collect_returned_places(
            function,
            *cfg,
            [](const clang::VarDecl& variable) {
                const auto type = variable.getType();
                return is_rstd_coroutine_task(type) || native_borrow(type) || is_borrowed(type);
            },
            [&](const auto* expression, const auto& bindings) {
                if (expression != nullptr && is_rstd_coroutine_task(expression->getType()))
                    return summarize_task(function, expression, bindings);
                auto borrowed           = summarize_return_borrow(function, expression, bindings);
                borrowed.borrow_sources = true;
                return borrowed;
            });
    recipe.objects = extract_object_flow(function, *cfg);
    extract_flow_effects(function, *cfg, recipe);
    return recipe;
}

auto selected_loan_constructor(const clang::Expr* expression) -> const clang::CXXConstructorDecl* {
    if (expression == nullptr) return nullptr;
    expression = expression->IgnoreParenImpCasts();
    if (const auto* cleanup = llvm::dyn_cast<clang::ExprWithCleanups>(expression))
        return selected_loan_constructor(cleanup->getSubExpr());
    if (const auto* temporary = llvm::dyn_cast<clang::MaterializeTemporaryExpr>(expression))
        return selected_loan_constructor(temporary->getSubExpr());
    if (const auto* temporary = llvm::dyn_cast<clang::CXXBindTemporaryExpr>(expression))
        return selected_loan_constructor(temporary->getSubExpr());
    if (const auto* constructor = llvm::dyn_cast<clang::CXXConstructExpr>(expression);
        constructor != nullptr && constructor->getConstructor()->isCopyOrMoveConstructor())
        return constructor->getConstructor();
    return nullptr;
}

auto can_have_aliased_parameters(const clang::FunctionDecl& function) -> bool {
    const auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(&function);
    unsigned    count  = method != nullptr && method->isImplicitObjectMemberFunction() ? 1 : 0;
    for (const auto* parameter : function.parameters())
        if (native_borrow(parameter->getType()) && ++count == 2) return true;
    return false;
}

auto is_alias_parameter(const clang::FunctionDecl& function, int slot) -> bool {
    return slot == -1 || (slot >= 0 && static_cast<unsigned>(slot) < function.getNumParams() &&
                          native_borrow(function.getParamDecl(slot)->getType()));
}

auto alias_source(const clang::FunctionDecl& function, const Place& place)
    -> std::optional<RelativePlace> {
    const auto* parameter = llvm::dyn_cast_or_null<clang::ParmVarDecl>(place.root);
    if (place.root != &function && (parameter == nullptr || ! native_borrow(parameter->getType())))
        return std::nullopt;
    return relative_source(function, place);
}

auto alias_overlap(const clang::FunctionDecl& function, const Place& first, const Place& second)
    -> std::optional<Overlap> {
    if (! first || ! second) return std::nullopt;
    if (first.root != second.root && alias_source(function, first) &&
        alias_source(function, second))
        return std::nullopt;
    return overlap(first, second);
}

auto alias_call(const clang::FunctionDecl& function, const Call& call) -> EffectCall {
    auto effect = summary_call(function, call);
    std::erase_if(effect.arguments, [&](const auto& argument) {
        const auto* actual = argument_for(call, argument.first);
        return ! is_alias_parameter(*call.function, argument.first) ||
               ! alias_source(function, resolve_place(function, actual, PlaceKind::Storage));
    });
    return effect;
}

auto remember_conflict(const clang::SourceManager& sources,
                       clang::SourceLocation       location,
                       auto&                       effect) -> void {
    location = sources.getExpansionLoc(location);
    if (location.isInvalid()) return;
    const auto [file, offset] = sources.getDecomposedLoc(location);
    if (const auto source = sources.getFileEntryRefForID(file)) {
        effect.file   = source->getName().str();
        effect.line   = sources.getLineNumber(file, offset);
        effect.column = sources.getColumnNumber(file, offset);
    }
}

auto conflict_location(clang::SourceManager& sources, const AliasConstraint& effect)
    -> clang::SourceLocation {
    if (effect.file.empty() || effect.line == 0 || effect.column == 0) return {};
    const auto source = sources.getFileManager().getOptionalFileRef(effect.file);
    if (! source) return {};
    const auto file = sources.getOrCreateFileID(*source, clang::SrcMgr::C_User);
    return sources.translateLineCol(file, effect.line, effect.column);
}

class FunctionAnalysis {
    const BorrowBounds*                                                 bounds_ {};
    const clang::FunctionDecl&                                          function_;
    const EffectIndex&                                                  effect_index_;
    const clang::Sema*                                                  sema_;
    EffectRecipe*                                                       alias_recipe_ {};
    EscapeRecipe*                                                       escape_recipe_ {};
    std::unordered_map<const clang::FunctionDecl*, const AliasEffects*> alias_effects_;
    std::unordered_map<const clang::FunctionDecl*, FunctionEffects>     effects_;
    LiveViews                                                           destructors_;
    std::unordered_set<Origin>                                          stable_;
    std::unordered_set<Origin>                                          consumed_on_return_;
    std::unordered_set<Origin>                                          preserved_;
    std::unordered_set<const clang::CallExpr*>                          preserved_moves_;
    std::unordered_map<const clang::Stmt*, LiveViews>                   live_at_move_;
    std::unordered_map<const Event*, LiveViews>                         live_at_event_;
    std::unordered_map<const ProgramPoint*, LiveViews>                  live_at_point_;
    const LiveViews                                                     empty_live_;
    const LiveViews*                                                    live_ = &empty_live_;
    SafetyDiagnostic                                                    diagnose_;
    bool                                                                reporting_ {};
    bool                                                                check_objects_ {};
    bool                                                                check_types_ {};
    bool                                                                check_loans_ {};
    bool                                                                check_native_borrows_ {};
    bool                                                                check_handles_ {};
    bool                                                                check_tasks_ {};
    bool                                                                check_pointers_ {};
    bool                                                                check_escapes_ {};
    bool                                                                coroutine_body_ {};
    LoanPermission returns_loan_ { LoanPermission::Legacy };

    auto alias_effects(const clang::FunctionDecl* function) -> const AliasEffects* {
        if (function == nullptr || ! can_have_aliased_parameters(*function)) return nullptr;
        if (const auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(function);
            method != nullptr && method->isVirtual())
            return nullptr;
        auto [at, inserted] = alias_effects_.try_emplace(function->getCanonicalDecl(), nullptr);
        if (inserted) {
            const auto found = effect_index_.aliases.find(effect_symbol(*function));
            if (found != effect_index_.aliases.end()) at->second = &found->second;
        }
        return at->second;
    }

    auto has_alias_checks(const clang::Stmt* statement) -> bool {
        if (statement == nullptr || llvm::isa<clang::LambdaExpr>(statement)) return false;
        if (const auto* call = llvm::dyn_cast<clang::CallExpr>(statement))
            if (const auto* summary = alias_effects(call->getDirectCallee());
                summary != nullptr && ! summary->constraints.empty())
                return true;
        return llvm::any_of(statement->children(), [&](const auto* child) {
            return has_alias_checks(child);
        });
    }

    auto diagnose(SafetyProblem         problem,
                  clang::SourceLocation location,
                  clang::SourceLocation related) -> void {
        if (reporting_) diagnose_(problem, location, related);
    }

    auto effects(const clang::FunctionDecl& function) -> const FunctionEffects& {
        auto [entry, inserted] = effects_.try_emplace(&function);
        if (inserted) {
            entry->second      = function_effects(function);
            const auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(&function);
            if (method == nullptr || ! method->isVirtual()) {
                auto       symbol  = effect_symbol(function);
                const auto summary = effect_index_.invalidations.find(symbol);
                if (summary != effect_index_.invalidations.end())
                    entry->second.inferred = &summary->second;
                const auto returned = effect_index_.returned_borrows.find(symbol);
                if (returned != effect_index_.returned_borrows.end())
                    entry->second.returned_borrow = &returned->second;
                entry->second.coroutine_entry =
                    effect_index_.coroutines.contains(symbol) ||
                    llvm::isa_and_nonnull<clang::CoroutineBodyStmt>(function.getBody());
                if (const auto frame = effect_index_.captures.find(symbol);
                    frame != effect_index_.captures.end())
                    entry->second.frame_captures = &frame->second;
            }
        }
        return entry->second;
    }

    auto scan_call_effects(const clang::Stmt* statement, bool& uses_owner) -> void {
        if (statement == nullptr || llvm::isa<clang::LambdaExpr>(statement)) return;
        const auto needs_native_borrows =
            ! check_native_borrows_ && ! effect_index_.returned_borrows.empty();
        if (uses_owner && check_loans_ && ! needs_native_borrows) return;

        if (const auto* callee = call_from(*statement).function) {
            if (! check_loans_) check_loans_ = has_loan_effect(*callee, effect_index_);
            if (! uses_owner) {
                const auto& summary = effects(*callee);
                uses_owner = summary.consumes_receiver || summary.consumes_parameters.any();
            }
            if (needs_native_borrows && llvm::isa<clang::CallExpr>(statement) &&
                native_borrow(callee->getReturnType())) {
                const auto* returned  = effects(*callee).returned_borrow;
                check_native_borrows_ = returned != nullptr && ! returned->places.empty();
            }
        }
        if (! check_loans_)
            if (const auto* member = llvm::dyn_cast<clang::MemberExpr>(statement))
                if (const auto* field = llvm::dyn_cast<clang::FieldDecl>(member->getMemberDecl()))
                    check_loans_ = ! field_lifetime(*field).empty();
        for (const auto* child : statement->children()) scan_call_effects(child, uses_owner);
    }

    auto field_borrows(const FunctionState&  state,
                       const clang::VarDecl* binding,
                       const clang::Expr*    value,
                       clang::QualType       type,
                       bool                  trace_loan) -> BorrowState {
        auto result = origins(state, value, binding, trace_loan);
        if (! result.empty() || ! binding || ! destructors_.contains(binding) ||
            ! native_borrow(type))
            return result;
        auto places = type->isPointerType() ? state.pointers.pointer(function_, value)
                                            : state.pointers.storage(function_, value);
        for (auto& place : places.places) {
            result.push_back(storage_borrow(binding, std::move(place)));
            result.back().lifetime_only = true;
        }
        return result;
    }

    auto origins(const FunctionState&  state,
                 const clang::Expr*    expression,
                 const clang::VarDecl* binding    = nullptr,
                 bool                  trace_loan = false) -> BorrowState {
        const auto* value = borrow_value(expression);
        BorrowState result;
        if (value == nullptr) return result;
        if (check_loans_)
            if (const auto* operand = owner_operand(value)) value = borrow_value(operand);
        if (const auto* choice = llvm::dyn_cast<clang::ConditionalOperator>(value)) {
            bool condition;
            if (choice->getCond()->EvaluateAsBooleanCondition(condition, function_.getASTContext()))
                return origins(state,
                               condition ? choice->getTrueExpr() : choice->getFalseExpr(),
                               binding,
                               trace_loan);
            result = origins(state, choice->getTrueExpr(), binding, trace_loan);
            merge_borrows(result, origins(state, choice->getFalseExpr(), binding, trace_loan));
            return result;
        }
        if (check_loans_ &&
            visit_borrow_initializers(
                function_.getASTContext(), *value, [&](const auto* init, auto type, auto part) {
                    auto path =
                        part ? effect_path({ *part }) : std::optional<EscapePath>(std::in_place);
                    if (! path) return;
                    auto values = field_borrows(state, binding, init, type, trace_loan);
                    merge_borrows(result, project_borrow_values(std::move(values), {}, *path));
                }))
            return result;
        const auto  call            = call_from(*value);
        const auto  permission      = check_loans_ && call.function != nullptr
                                          ? loan_permission(*call.function)
                                          : LoanPermission::Legacy;
        const auto* source_variable = local_variable(value);
        const auto  result_type     = binding ? binding->getType() : function_.getReturnType();
        const auto  native =
            binding != nullptr
                ? native_borrow(binding->getType()) && ! destructors_.contains(binding)
                : native_borrow(function_.getReturnType()) ||
                      (source_variable != nullptr && native_borrow(source_variable->getType())) ||
                      (call.function != nullptr && native_borrow(call.function->getReturnType()));
        auto record = [&](Place place, bool lifetime_only = false) {
            result.push_back(storage_borrow(binding, std::move(place)));
            result.back().lifetime_only = lifetime_only;
            extend_loan(result.back(), permission, *value, false);
        };
        auto copy = [&](const Borrow& borrow) {
            auto projected    = borrow;
            projected.view    = binding;
            projected.escaped = false;
            // Rebinding a by-value view leaves its caller-provided storage alive.
            if (projected.lifetime_only && ! native) {
                const auto* owner       = llvm::dyn_cast_or_null<clang::VarDecl>(borrow.owner.root);
                projected.lifetime_only = owner && borrows_from_caller(*owner);
            }
            if (call.function != nullptr) extend_loan(projected, permission, *value, true);
            result.push_back(std::move(projected));
        };
        if (call.function != nullptr) {
            if (lock_guard_access(*call.function) && ! result_type->isReferenceType() &&
                ! may_carry_borrow(function_.getASTContext(), value->getType()))
                return result;
            const auto transfers = borrow_transfers(*call.function, effect_index_);
            if (call.receiver && result_type->isReferenceType() &&
                element_access(*call.function).operation == ElementOperation::Read)
                for (auto& place : target_places(state, call.receiver).places) {
                    record(std::move(place));
                    result.back().slot_reference = true;
                }
            for (const auto& transfer : transfers) {
                const auto& input  = transfer.origin.input;
                const auto* source = argument_for(call, input.root);
                if (! source) continue;
                if (! transfer.origin.carried) {
                    auto targets = target_places(state, source, parameter_type(call, input.root));
                    for (auto& place : targets.places) {
                        record(std::move(place));
                        result.back().value_path = transfer.path;
                    }
                    continue;
                }
                // A carried borrow follows the payload, even when alias analysis traces storage.
                auto values = origins(state, source, binding);
                if (permission != LoanPermission::Legacy)
                    for (auto& item : values) extend_loan(item, permission, *value, true);
                merge_borrows(result,
                              project_borrow_values(std::move(values), input.path, transfer.path));
            }
            if (! result.empty() ||
                (! transfers.empty() && ! declared_borrow_transfers(*call.function).empty()))
                return result;
        }
        if (trace_loan)
            if (auto place = aggregate_loan_origin(function_, *value)) {
                record(std::move(*place));
                return result;
            }
        if (const auto* source = source_variable) {
            for (const auto& borrow : state.borrows)
                if (borrow.view == source &&
                    (! borrow.slot_reference || result_type->isReferenceType()))
                    copy(borrow);
            if (result.empty() && binding == nullptr && source->getType()->isReferenceType() &&
                check_objects_ && source->getInit() != nullptr)
                if (auto place = object_borrow_origin(function_, *source->getInit()))
                    record(std::move(*place));
            return result;
        }
        if (result_type->isReferenceType()) {
            const auto* base = value;
            while (const auto* field = llvm::dyn_cast<clang::MemberExpr>(base)) {
                if (! llvm::isa<clang::FieldDecl>(field->getMemberDecl())) break;
                base = field->getBase()->IgnoreParenImpCasts();
                if (const auto* accessor = call_from(*base).function;
                    accessor && lock_guard_access(*accessor))
                    return origins(state, base, binding, trace_loan);
                if (field->isArrow()) break;
            }
        }
        if (check_loans_)
            if (const auto* part = projection_base(*value)) {
                const auto place = resolve_place(function_, value, PlaceKind::Storage);
                if (! place.indirect && ! place.path.empty())
                    if (auto path = effect_path({ place.path.back() })) {
                        auto values = origins(state, part, binding, trace_loan);
                        if (! values.empty())
                            return project_borrow_values(std::move(values), *path, {});
                    }
            }
        if (expression->isPRValue() && value->getType()->isPointerType() &&
            llvm::isa<clang::MemberExpr>(value))
            return result;
        if (check_types_)
            if (auto place = payload_origin(function_, *value)) {
                record(std::move(*place));
                return result;
            }
        if (check_objects_ && binding == nullptr)
            if (auto place = object_borrow_origin(function_, *value)) {
                record(std::move(*place));
                return result;
            }
        if (native || is_borrowed(value->getType()) || trace_loan ||
            permission != LoanPermission::Legacy) {
            if (call.function == nullptr) {
                if (native || trace_loan) {
                    auto place = resolve_place(function_, expression, PlaceKind::Storage);
                    if (place && (place.temporary != nullptr || trace_loan))
                        record(std::move(place));
                }
                return result;
            }
            if (llvm::isa<clang::CXXConstructExpr>(value) && native) {
                auto place = resolve_place(function_, expression, PlaceKind::Storage);
                // A reference bound directly to a temporary depends on its lifetime.
                if (place.temporary != nullptr) record(std::move(place), true);
                return result;
            }
            auto add = [&](const clang::Expr*   source,
                           int                  root,
                           const RelativePlace* projection = nullptr) {
                if (source == nullptr) return;
                auto project = [&](Place place) {
                    if (projection == nullptr || projection->path.empty()) return place;
                    auto type = source->IgnoreParenImpCasts()->getType();
                    if (type->isPointerType()) type = type->getPointeeType();
                    return project_effect(function_, std::move(place), type, *projection, false);
                };
                auto nested = origins(state, source, binding, trace_loan);
                if (! nested.empty()) {
                    for (auto& borrow : nested) {
                        borrow.owner = project(std::move(borrow.owner));
                        borrow.lifetime_only &= native;
                        extend_loan(borrow, permission, *value, true);
                    }
                    merge_borrows(result, nested);
                    return;
                }
                auto targets = target_places(state, source, parameter_type(call, root));
                if (targets.places.empty() && check_handles_ &&
                    permission == LoanPermission::Legacy)
                    if (auto place = coroutine_promise_origin(source))
                        targets.places.push_back(std::move(place));
                for (auto& origin : targets.places) {
                    if (origin.temporary != nullptr && is_borrowed(source->getType())) continue;
                    const auto size = result.size();
                    for (const auto& borrow : state.borrows)
                        if (borrow.view != nullptr && borrow.view == origin.root) {
                            copy(borrow);
                            result.back().owner = project(std::move(result.back().owner));
                        }
                    if (result.size() == size && (! native || origin.temporary != nullptr ||
                                                  permission != LoanPermission::Legacy ||
                                                  trace_loan || projection != nullptr))
                        record(project(std::move(origin)), native && projection != nullptr);
                }
            };
            const auto& summary = effects(*call.function);
            if (summary.returned_borrow != nullptr)
                for (const auto& source : summary.returned_borrow->places)
                    add(argument_for(call, source.root), source.root, &source);
            const auto requires_fallback = [&](int root) {
                return summary.returned_borrow == nullptr || summary.returned_borrow->unknown ||
                       std::ranges::none_of(summary.returned_borrow->places,
                                            [&](const auto& source) {
                                                return source.root == root;
                                            });
            };
            if (summary.borrows_receiver && requires_fallback(-1)) add(call.receiver, -1);
            for (unsigned i = 0;
                 i < std::min<std::size_t>(call.arguments.size(), call.function->getNumParams());
                 ++i)
                if (summary.borrows_parameters[i] && requires_fallback(static_cast<int>(i)))
                    add(call.arguments[i], static_cast<int>(i));
            if (trace_loan && summary.returned_borrow != nullptr &&
                summary.returned_borrow->unknown && ! summary.borrows_receiver &&
                ! summary.borrows_parameters.any())
                result.push_back({ .view = binding, .unproven = true });
        }
        return result;
    }

    auto source_location(const Place& place) const -> clang::SourceLocation {
        if (place.root != nullptr) return place.root->getLocation();
        return place.temporary == nullptr ? clang::SourceLocation {}
                                          : place.temporary->getBeginLoc();
    }

    auto owned_here(const Place& place) const -> bool {
        if (place.temporary != nullptr)
            return place.temporary->getStorageDuration() == clang::SD_FullExpression ||
                   place.temporary->getStorageDuration() == clang::SD_Automatic;
        const auto* variable = llvm::dyn_cast_or_null<clang::VarDecl>(place.root);
        return variable != nullptr && variable->getDeclContext() == &function_ &&
               ! variable->getType()->isReferenceType() && ! borrows_from_caller(*variable) &&
               (! llvm::isa<clang::ParmVarDecl>(variable) ||
                ! variable->getType()->isPointerType());
    }

    auto capture_sources(const FunctionState& state, const clang::Expr* expression)
        -> FrameCaptures {
        const auto* value = owner_operand(borrow_value(expression));
        if (value == nullptr) return {};
        auto result = FrameCaptures {};
        if (const auto* choice = llvm::dyn_cast<clang::ConditionalOperator>(value)) {
            result = capture_sources(state, choice->getTrueExpr());
            merge_captures(result, capture_sources(state, choice->getFalseExpr()));
            return result;
        }
        if (const auto* variable = local_variable(value)) {
            for (const auto& capture : state.captures)
                if (capture.binding == variable) result.push_back(capture);
            return result;
        }
        const auto call = call_from(*value);
        if (call.function == nullptr || ! is_rstd_coroutine_task(value->getType())) return result;
        if (const auto* task = transferred_task(call)) return capture_sources(state, task);
        auto add = [&](const clang::Expr* argument,
                       bool               reference,
                       bool               writable,
                       bool               view = false) {
            if (argument == nullptr) return;
            auto tracked = capture_sources(state, argument);
            if (! tracked.empty()) {
                if (writable)
                    for (auto& capture : tracked) capture.writable = true;
                merge_captures(result, tracked);
                return;
            }
            auto borrowed = origins(state, argument);
            for (const auto& borrow : borrowed) {
                auto expired = borrow.invalidation;
                if (const auto* temporary = borrow.owner.temporary;
                    temporary != nullptr &&
                    temporary->getStorageDuration() == clang::SD_FullExpression &&
                    expired == temporary->getEndLoc() &&
                    local_variable(borrow_value(argument)) == nullptr)
                    expired = {};
                result.push_back(
                    { nullptr, borrow.owner, expired, view || ! borrow.lifetime_only, writable });
            }
            if (borrowed.empty() && reference) {
                auto place = resolve_place(function_, argument, PlaceKind::Storage);
                if (! place) return;
                result.push_back({ nullptr, std::move(place), {}, view, writable });
            }
        };
        const auto& summary  = effects(*call.function);
        const auto  dispatch = trait_dispatch_signature(*call.function);
        if (dispatch && ! dispatch->returns_task) return result;
        if (const auto* captures = summary.frame_captures) {
            const auto includes = [&](const Invalidations& properties,
                                      const RelativePlace& source) {
                return llvm::any_of(properties, [&](const auto& candidate) {
                    return source.root == candidate.root &&
                           std::ranges::equal(
                               llvm::ArrayRef(source.path)
                                   .take_front(std::min(source.path.size(), candidate.path.size())),
                               llvm::ArrayRef(candidate.path)
                                   .take_front(
                                       std::min(source.path.size(), candidate.path.size())));
                });
            };
            for (const auto& source : captures->places) {
                const auto* argument = argument_for(call, source.root);
                if (argument == nullptr ||
                    (source.root >= 0 &&
                     static_cast<unsigned>(source.root) >= call.function->getNumParams()))
                    continue;
                const auto type = source.root < 0
                                      ? clang::QualType {}
                                      : task_parameter_type(*call.function, dispatch, source.root);
                const auto view = includes(captures->views, source);
                const auto writable = includes(captures->writable, source);
                if (source.path.empty()) {
                    add(argument, source.root < 0 || native_borrow(type) || view, writable, view);
                } else if (auto place = instantiate_effect(function_, argument, source)) {
                    merge_captures(result, { { nullptr, std::move(place), {}, view, writable } });
                }
            }
            if (! captures->unknown) return result;
        }
        if (call.receiver != nullptr && (summary.coroutine_entry || summary.borrows_receiver)) {
            const auto* method = llvm::cast<clang::CXXMethodDecl>(call.function);
            add(call.receiver, true, ! method->isConst());
        }
        for (unsigned i = 0;
             i < std::min<std::size_t>(call.arguments.size(), call.function->getNumParams());
             ++i) {
            const auto parameter = task_parameter_type(*call.function, dispatch, i);
            if (native_borrow(parameter) || is_borrowed(parameter) ||
                is_rstd_coroutine_task(parameter))
                add(call.arguments[i], native_borrow(parameter), writable_pointee(parameter));
        }
        return result;
    }

    auto bind_capture(FunctionState& state, const Bind& bind_event) -> void {
        const auto* variable = bind_event.variable;
        const auto* value    = owner_operand(borrow_value(bind_event.expression));
        auto        captures = capture_sources(state, value);
        if (is_rstd_coroutine_task(variable->getType()) && value != nullptr) {
            const auto  call   = call_from(*value);
            const auto* source = local_variable(value);
            if (const auto* task = transferred_task(call))
                source = local_variable(owner_operand(borrow_value(task)));
            if (! variable->getType()->isReferenceType() && source != nullptr &&
                source != variable && is_rstd_coroutine_task(source->getType()))
                std::erase_if(state.captures, [&](const FrameCapture& capture) {
                    return capture.binding == source;
                });
        } else if (captures.empty() && value != nullptr) {
            auto place = resolve_place(function_, value, PlaceKind::Storage);
            if (place) captures.push_back({ variable, std::move(place), {} });
        }
        std::erase_if(state.captures, [&](const FrameCapture& capture) {
            return capture.binding == variable;
        });
        for (auto& capture : captures) {
            capture.binding = variable;
            if (const auto* temporary = capture.source.temporary;
                temporary != nullptr && capture.expired.isInvalid() &&
                temporary->getStorageDuration() == clang::SD_FullExpression)
                capture.expired = temporary->getEndLoc();
        }
        merge_captures(state.captures, captures);
    }

    auto expire_captures(FunctionState&        state,
                         const Place&          place,
                         clang::SourceLocation location,
                         bool                  views_only = false) -> void {
        for (auto& capture : state.captures)
            if ((! views_only || capture.view) && capture.expired.isInvalid() &&
                overlap(place, capture.source) != Overlap::Disjoint)
                capture.expired = location;
    }

    auto use_captures(FunctionState&        state,
                      const clang::Expr*    task,
                      clang::SourceLocation location,
                      FrameUse              use) -> void {
        for (const auto& capture : capture_sources(state, task)) {
            if (use != FrameUse::Resume &&
                (owned_here(capture.source) || capture.expired.isValid()))
                diagnose(
                    SafetyProblem::EscapingCoroutine, location, source_location(capture.source));
            else if (capture.expired.isValid())
                diagnose(SafetyProblem::ExpiredCoroutineCapture, location, capture.expired);
            if (use != FrameUse::Escape && capture.writable && capture.expired.isInvalid()) {
                permission_access(state.borrows, capture.source, nullptr, true, location);
                invalidate(state.borrows, capture.source, location);
                if (check_types_) state.types.forget(capture.source);
            }
        }
    }

    auto check_frame_result(const FunctionState& state, const clang::CoreturnStmt& returned)
        -> void {
        const auto* value = returned.getOperand();
        if (value == nullptr) return;
        const auto result = task_result_type(function_.getReturnType());
        if (is_borrowed(value->getType()) || (! result.isNull() && is_borrowed(result)))
            for (const auto& borrow : origins(state, value))
                if (owned_here(borrow.owner))
                    diagnose(SafetyProblem::CoroutineFrameBorrow,
                             returned.getBeginLoc(),
                             source_location(borrow.owner));
        if (value->getType()->isPointerType() || (! result.isNull() && result->isReferenceType())) {
            for (const auto& capture : capture_sources(state, value))
                if (owned_here(capture.source))
                    diagnose(SafetyProblem::CoroutineFrameBorrow,
                             returned.getBeginLoc(),
                             source_location(capture.source));
            auto place = resolve_place(function_, value, PlaceKind::Storage);
            if (owned_here(place))
                diagnose(SafetyProblem::CoroutineFrameBorrow,
                         returned.getBeginLoc(),
                         source_location(place));
        }
    }

    auto update_borrows(FunctionState&             flow,
                        const Place&               destination,
                        std::optional<BorrowInput> write) -> void {
        const auto* variable = llvm::dyn_cast_or_null<clang::VarDecl>(destination.root);
        if (! variable || ! variable->hasLocalStorage() || destination.indirect) return;
        const auto prefix = effect_path(destination.path);
        if (! prefix) return;
        if (! write) {
            expire_loan_binding(flow.borrows, *variable, false, *prefix);
            return;
        }
        const auto& [source, type, fact] = *write;
        const auto& input                = fact.origin.input;
        BorrowState values;
        if (fact.origin.carried) {
            values = project_borrow_values(origins(flow, &source, variable), input.path, fact.path);
        } else {
            auto targets = target_places(flow, &source, type, &input);
            for (auto& place : targets.places) {
                values.push_back(storage_borrow(variable, std::move(place)));
                values.back().value_path = fact.path;
            }
        }
        merge_borrows(flow.borrows, project_borrow_values(std::move(values), {}, *prefix));
    }

    // Reference bindings name storage. Its contents may change after the binding.
    static auto range_operand(const clang::Expr* expression) -> const clang::Expr* {
        for (unsigned depth = 0; expression && depth < 16; ++depth) {
            const auto* value = owner_operand(borrow_value(expression, true));
            const auto* var   = local_variable(value);
            if (! var || ! var->getType()->isReferenceType() || ! var->hasInit()) return value;
            const auto* init = owner_operand(borrow_value(var->getInit(), true));
            if (! init || ! init->isGLValue()) return value;
            expression = init;
        }
        return nullptr;
    }

    auto view_range(const ViewRanges&  ranges,
                    const clang::Expr* expression,
                    unsigned           depth = 0) const -> std::optional<ViewRange> {
        if (! expression || depth >= 16) return {};
        const auto* value = range_operand(expression);
        if (! value) return {};
        if (const auto* variable = local_variable(value)) {
            const auto it = ranges.find(variable);
            if (it != ranges.end()) return it->second;
            return {};
        }
        const auto call = call_from(*value);
        const auto op   = operation_for(call.function);
        if (op.range != RangeCall::Subrange && op.range != RangeCall::Part) return {};
        const auto* source = call.receiver ? call.receiver : argument_for(call, 0);
        auto        parent = view_range(ranges, source, depth + 1);
        if (! parent) return {};
        using Part = ViewRange::Part;
        if (op.range == RangeCall::Part) {
            if (parent->part != Part::Pair || op.argument > 1) return {};
            parent->part = op.argument == 0 ? Part::Left : Part::Right;
        } else if (parent->part == Part::Pair || ! bounds_->project(parent->interval, value)) {
            return {};
        }
        return parent;
    }

    void bind_range(ViewRanges& ranges, const Bind& binding) const {
        const auto* var  = binding.variable;
        auto        next = view_range(ranges, binding.expression);
        ranges.erase(var);
        if (! binding.expression || ! binding.value_path.empty() ||
            (binding.assignment && ! binding.assignment->isDefaulted()))
            return;
        if (binding.expression == var->getInit()) {
            // A new evaluation of a declaration in a loop has a new identity.
            std::erase_if(ranges, [&](const auto& item) {
                return item.second.base == var;
            });
            const auto op = operation_for(call_from(*borrow_value(binding.expression)).function);
            if (op.range == RangeCall::Split)
                next = ViewRange { .base = var, .part = ViewRange::Part::Pair };
            else if (! next && is_borrowed(var->getType()))
                next = ViewRange { .base = var };
        }
        // Stop adding facts when a generated function has too many live views.
        if (next && ranges.size() < 64) ranges.emplace(var, *next);
    }

    auto disjoint(const ViewRanges&        ranges,
                  const Invocation&        invocation,
                  const FunctionOperation& op) const -> bool {
        auto first  = view_range(ranges, argument_for(invocation.call, op.argument));
        auto second = view_range(ranges, argument_for(invocation.call, op.second));
        using Part  = ViewRange::Part;
        if (! first || ! second || first->part == Part::Pair || second->part == Part::Pair)
            return false;
        if (first->interval.empty || second->interval.empty) return true;
        if (first->base != second->base) return false;
        if (first->part != second->part)
            return first->part != Part::Whole && second->part != Part::Whole;
        const auto* site = llvm::cast<clang::Expr>(invocation.statement);
        return bounds_->precedes(first->interval, second->interval, site) ||
               bounds_->precedes(second->interval, first->interval, site);
    }

    auto bind(FunctionState& flow, const Bind& bind_event) -> void {
        if (bounds_) bind_range(flow.ranges, bind_event);
        auto&       state        = flow.borrows;
        const auto& variable     = *bind_event.variable;
        const auto* expression   = bind_event.expression;
        const auto  trace_native = ! bind_event.loan_value_only && alias_recipe_ != nullptr &&
                                   native_borrow(variable.getType());
        auto        binding =
            bind_event.value_path.empty()
                ? origins(flow, expression, &variable, trace_native)
                : field_borrows(flow, &variable, expression, expression->getType(), trace_native);
        const auto type = variable.getType();
        // The guard needs the lock's storage until unlock. Mutating protected data is allowed.
        if (type_annotation(type, "safety::lock_guard"))
            for (auto& borrow : binding) borrow.lifetime_only = true;
        const auto* binding_source = borrow_value(expression);
        const auto* call           = llvm::dyn_cast_or_null<clang::CallExpr>(binding_source);
        const auto* callee         = call == nullptr ? nullptr : call->getDirectCallee();
        const auto* record         = type->getAsCXXRecordDecl();
        // A value-only copy of a referenced aggregate does not retain its storage borrow.
        if (callee != nullptr && callee->getReturnType()->isReferenceType() && record != nullptr &&
            record->getDefinition() != nullptr && record->isAggregate() &&
            ! may_carry_borrow(function_.getASTContext(), type))
            std::erase_if(binding, [](const Borrow& borrow) {
                return borrow.permission == LoanPermission::Legacy;
            });
        if (bind_event.loan_value_only)
            std::erase_if(binding, [](const Borrow& borrow) {
                return borrow.loan == nullptr;
            });
        if (trace_native && binding.empty()) {
            auto place = resolve_place(function_, expression, PlaceKind::Storage);
            if (alias_source(function_, place))
                binding.push_back({ &variable, std::move(place), {} });
        }
        if (check_loans_ && ! binding.empty() && expression != nullptr) {
            const auto* source = local_variable(owner_operand(binding_source));
            if (source != nullptr && source != &variable) {
                const auto* constructor = selected_loan_constructor(expression);
                const auto* assignment  = bind_event.assignment;
                const auto  moving =
                    (constructor != nullptr && constructor->isMoveConstructor()) ||
                    (assignment != nullptr && assignment->isMoveAssignmentOperator());
                transfer_loan(state,
                              binding,
                              *source,
                              *expression,
                              moving,
                              [&](SafetyProblem problem, auto location, auto related) {
                                  diagnose(problem, location, related);
                              });
            }
        }
        expire_loan_binding(state, variable, bind_event.loan_value_only, bind_event.value_path);
        if (! bind_event.value_path.empty())
            binding = project_borrow_values(std::move(binding), {}, bind_event.value_path);
        merge_borrows(state, binding);
    }

    auto live_alias_sources(const FunctionState& state) const -> ReturnedPlaces {
        auto       result = ReturnedPlaces {};
        const auto valid  = [](const Borrow& borrow) {
            return borrow.invalidation.isInvalid() && borrow.moved.isInvalid();
        };
        auto views = std::vector<const clang::VarDecl*> {};
        for (const auto& [view, _] : *live_) views.push_back(view);
        std::ranges::sort(views, {}, [](const auto* view) {
            return view->getLocation().getRawEncoding();
        });
        for (const auto* view : views) {
            const auto source = state.alias_views.find(view);
            if (source == state.alias_views.end()) continue;
            bool has_valid   = false;
            bool has_expired = false;
            for (const auto& borrow : state.borrows)
                if (borrow.view == view && live_view(*live_, borrow)) {
                    has_valid |= valid(borrow);
                    has_expired |= ! valid(borrow);
                }
            if (has_valid || ! has_expired) merge_returned_places(result, source->second);
        }
        for (const auto& borrow : state.borrows)
            if (valid(borrow) && (borrow.escaped || (live_view(*live_, borrow) &&
                                                     ! state.alias_views.contains(borrow.view))))
                if (auto source = alias_source(function_, borrow.owner))
                    result.direct.places.insert(std::move(*source));
        std::erase_if(result.direct.places, [&](const auto& place) {
            return ! is_alias_parameter(function_, place.root);
        });
        return result;
    }

    auto record_alias_access(ReturnedPlaces                          sources,
                             std::variant<RelativePlace, EffectCall> modified,
                             clang::SourceLocation                   location) -> void {
        if (sources.forwarded.empty() && sources.direct.places.empty()) {
            alias_recipe_->aliases->unknown |= sources.direct.unknown;
            return;
        }
        auto access = AliasAccess { std::move(sources), std::move(modified) };
        remember_conflict(function_.getASTContext().getSourceManager(), location, access);
        alias_recipe_->alias_accesses.push_back(std::move(access));
    }

    auto record_alias_write(const FunctionState&  state,
                            const Place&          target,
                            clang::SourceLocation location) -> void {
        if (alias_recipe_ == nullptr || ! reporting_ || ! target) return;
        auto modified = alias_source(function_, target);
        if (! modified) {
            if (target.indirect && ! live_->empty()) alias_recipe_->aliases->unknown = true;
            return;
        }
        auto sources = live_alias_sources(state);
        std::erase_if(sources.direct.places, [&](const auto& source) {
            return source.root == modified->root;
        });
        record_alias_access(std::move(sources), std::move(*modified), location);
    }

    auto record_alias_call(const FunctionState& state, const Invocation& invocation, bool modeled)
        -> void {
        if (alias_recipe_ == nullptr || ! reporting_) return;
        const auto& call    = invocation.call;
        auto        sources = live_alias_sources(state);
        if (sources.forwarded.empty() && sources.direct.places.empty()) return;
        if (call.function == nullptr) {
            if (indirect_signature(*invocation.statement) != nullptr)
                alias_recipe_->aliases->unknown = true;
            return;
        }
        auto callee = alias_call(function_, call);

        const auto& attributes = effects(*call.function);
        std::erase_if(callee.arguments, [&](const auto& argument) {
            const auto slot           = argument.first;
            const auto first_argument = modeled && call.receiver == nullptr ? 1 : 0;
            if (slot == -1) {
                if (modeled || ! writable_receiver(call, attributes)) return true;
                if (! consuming_receiver(call, attributes)) return false;
            } else {
                const auto index = static_cast<unsigned>(slot);
                if (slot < first_argument || ! writable_argument(call, attributes, index))
                    return true;
                if (! consuming_argument(call, attributes, index)) return false;
            }
            record_alias_write(
                state,
                resolve_place(function_, argument_for(call, slot), PlaceKind::Storage),
                invocation.statement->getBeginLoc());
            return true;
        });
        if (callee.arguments.empty()) return;
        std::erase_if(sources.direct.places, [&](const auto& source) {
            return std::ranges::all_of(callee.arguments, [&](const auto& target) {
                return target.second.root == source.root;
            });
        });
        record_alias_access(
            std::move(sources), std::move(callee), invocation.statement->getBeginLoc());
    }

    auto target_places(const FunctionState& state,
                       const clang::Expr*   expression,
                       clang::QualType      parameter = {},
                       const RelativePlace* effect    = nullptr,
                       bool                 exact     = false) const -> PlaceSet {
        if (expression == nullptr) return { .unknown = true };
        if (check_pointers_) {
            const auto type            = parameter.isNull() ? expression->getType() : parameter;
            const auto follows_pointer = type->isPointerType();
            auto       targets = follows_pointer ? state.pointers.pointer(function_, expression)
                                                 : state.pointers.storage(function_, expression);
            if (! targets.unknown || ! targets.places.empty()) {
                if (effect == nullptr || effect->path.empty()) return targets;
                auto projected = PlaceSet { .unknown = targets.unknown, .null = targets.null };
                const auto object =
                    follows_pointer ? type->getPointeeType() : type.getNonReferenceType();
                for (auto& base : targets.places) {
                    auto place = project_effect(function_, std::move(base), object, *effect, exact);
                    if (place)
                        projected.places.push_back(std::move(place));
                    else
                        projected.unknown = true;
                }
                return projected;
            }
        }
        auto place = effect != nullptr ? instantiate_effect(function_, expression, *effect, exact)
                                       : resolve_place(function_, expression, PlaceKind::Storage);
        if (! place) return { .unknown = true };
        return { .places = { std::move(place) }, .unknown = check_pointers_ };
    }

    auto check_alias_call(const FunctionState& state, const Call& call) -> void {
        if (! reporting_ || effect_index_.aliases.empty()) return;
        const auto* summary = alias_effects(call.function);
        if (summary == nullptr) return;
        for (const auto& requirement : summary->constraints) {
            if (! is_alias_parameter(*call.function, requirement.borrowed.root)) continue;
            const auto* source = argument_for(call, requirement.borrowed.root);
            const auto* target = argument_for(call, requirement.modified.root);
            if (source == nullptr || target == nullptr) continue;
            const auto borrowed    = target_places(state,
                                                   source,
                                                   parameter_type(call, requirement.borrowed.root),
                                                   &requirement.borrowed,
                                                   true);
            const auto modified    = target_places(state,
                                                   target,
                                                   parameter_type(call, requirement.modified.root),
                                                   &requirement.modified,
                                                   true);
            auto       may_overlap = false;
            auto       must_overlap =
                ! borrowed.unknown && ! modified.unknown && ! borrowed.null && ! modified.null;
            for (const auto& first : borrowed.places)
                for (const auto& second : modified.places) {
                    const auto relation = alias_overlap(function_, first, second);
                    may_overlap |= relation && *relation != Overlap::Disjoint;
                    must_overlap &= relation == Overlap::Definite;
                }
            if (! may_overlap) continue;
            diagnose(must_overlap ? SafetyProblem::ParameterAlias
                                  : SafetyProblem::PossibleParameterAlias,
                     target->getExprLoc(),
                     conflict_location(function_.getASTContext().getSourceManager(), requirement));
        }
    }

    auto permission_access(BorrowState&          state,
                           Place                 place,
                           const clang::VarDecl* view,
                           bool                  writes,
                           clang::SourceLocation location,
                           const EscapePath&     path = {}) -> void {
        if (! check_loans_ || ! reporting_) return;
        check_loan_access(state,
                          *live_,
                          place,
                          view,
                          path,
                          writes,
                          location,
                          [&](SafetyProblem problem, auto at, auto related) {
                              diagnose(problem, at, related);
                          });
    }

    auto check_loan_call(FunctionState& state, const Invocation& invocation, bool modeled_target)
        -> void {
        if (! check_loans_) return;
        const auto* expression = llvm::dyn_cast<clang::CallExpr>(invocation.statement);
        if (expression == nullptr) return;
        const auto& call = invocation.call;
        if (bounds_ && reporting_) {
            const auto op = operation_for(call.function);
            if (op.range == RangeCall::Disjoint && ! disjoint(state.ranges, invocation, op))
                diagnose(SafetyProblem::UnknownDisjointness,
                         expression->getExprLoc(),
                         call.function->getLocation());
        }
        const auto permission =
            call.function != nullptr ? loan_permission(*call.function) : LoanPermission::Legacy;
        const auto report = [&](SafetyProblem problem, auto location, auto related) {
            diagnose(problem, location, related);
        };
        if (permission != LoanPermission::Legacy) {
            const auto formed = origins(state, expression, nullptr);
            if (formed.empty() && permission == LoanPermission::Exclusive) {
                diagnose(SafetyProblem::BorrowPermissionContract,
                         expression->getExprLoc(),
                         call.function->getLocation());
            } else if (reporting_) {
                for (const auto& borrow : formed)
                    check_new_loan(state.borrows, *live_, borrow, report);
            }
        }

        const auto* summary        = call.function != nullptr ? &effects(*call.function) : nullptr;
        const auto* method         = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(call.function);
        const auto  first_argument = modeled_target && call.receiver == nullptr ? 1u : 0u;
        if (method != nullptr && method->getOverloadedOperator() == clang::OO_Equal &&
            method->isDefaulted())
            return;
        const auto transfers =
            call.function == nullptr ? EscapeFacts {} : declared_borrow_transfers(*call.function);
        auto write = [&](const clang::Expr*   target,
                         int                  root,
                         clang::QualType      type   = {},
                         const RelativePlace* effect = nullptr) {
            auto targets = target_places(state, target, type, effect);
            if (targets.places.empty()) targets.places.emplace_back();
            const auto carrier_storage = llvm::any_of(transfers, [&](const auto& fact) {
                return fact.origin.input.root == root && ! fact.origin.input.path.empty();
            });
            for (auto& storage : targets.places)
                permission_access(state.borrows,
                                  std::move(storage),
                                  carrier_storage ? nullptr : borrow_binding(target),
                                  true,
                                  expression->getExprLoc());
        };
        if (summary != nullptr && summary->inferred != nullptr) {
            for (const auto& effect : *summary->inferred) {
                if (effect.root == -1 && ! modeled_target && call.receiver != nullptr &&
                    (permission == LoanPermission::Legacy || ! summary->borrows_receiver))
                    write(call.receiver, -1, {}, &effect);
                if (effect.root >= 0 && static_cast<unsigned>(effect.root) >= first_argument &&
                    static_cast<std::size_t>(effect.root) < call.arguments.size() &&
                    static_cast<unsigned>(effect.root) < call.function->getNumParams() &&
                    (permission == LoanPermission::Legacy ||
                     ! summary->borrows_parameters[effect.root]))
                    write(call.arguments[effect.root],
                          effect.root,
                          parameter_type(call, effect.root),
                          &effect);
            }
        } else if (! modeled_target && method != nullptr && ! method->isConst() &&
                   call.receiver != nullptr &&
                   (permission == LoanPermission::Legacy || ! summary->borrows_receiver)) {
            write(call.receiver, -1);
        }
        const auto* signature =
            call.function == nullptr ? indirect_signature(*expression) : nullptr;
        const auto params = call.function != nullptr ? call.function->getNumParams()
                            : signature != nullptr   ? signature->getNumParams()
                                                     : 0;
        for (auto index = first_argument;
             index < std::min<std::size_t>(params, call.arguments.size());
             ++index) {
            const auto* argument = call.arguments[index];
            const auto  type     = call.function != nullptr
                                       ? call.function->getParamDecl(index)->getType()
                                       : signature->getParamType(index);
            if (permission != LoanPermission::Legacy && summary->borrows_parameters[index])
                continue;
            if ((summary == nullptr || summary->inferred == nullptr ||
                 summary->invalidates_parameters[index]) &&
                writable_pointee(type))
                write(argument, static_cast<int>(index), type);
            const auto* operand = owner_operand(borrow_value(argument));
            const auto* address = llvm::dyn_cast_or_null<clang::UnaryOperator>(operand);
            if (address != nullptr && address->getOpcode() == clang::UO_AddrOf)
                operand = address->getSubExpr();
            const auto* source = local_variable(operand);
            if (source == nullptr) continue;
            const auto* construction = selected_loan_constructor(argument);
            const auto  by_value =
                construction != nullptr && ! type->isReferenceType() && ! type->isPointerType();
            if (by_value) {
                auto passed = origins(state, argument, nullptr);
                transfer_loan(state.borrows,
                              passed,
                              *source,
                              *argument,
                              construction->isMoveConstructor(),
                              report);
            }
            const auto noescape =
                call.function != nullptr &&
                call.function->getParamDecl(index)->hasAttr<clang::NoEscapeAttr>();
            if (! noescape && (by_value || type->isReferenceType() || type->isPointerType()))
                for (auto& borrow : state.borrows)
                    if (borrow.view == source && borrow.permission != LoanPermission::Legacy)
                        borrow.escaped = true;
        }
    }

    auto invalidate(BorrowState&          state,
                    const Place&          origin,
                    clang::SourceLocation location,
                    const LiveViews*      live          = nullptr,
                    bool                  content_write = false) -> void {
        if (! origin) return;
        if (origin.root != nullptr && stable_.contains(origin.root))
            diagnose(SafetyProblem::BorrowContract, location, origin.root->getLocation());
        for (auto& borrow : state) {
            // Writing into an object does not by itself end its lifetime.
            if (content_write && borrow.lifetime_only &&
                borrow.permission == LoanPermission::Legacy)
                continue;
            if (borrow.invalidation.isInvalid() &&
                overlap(borrow.owner, origin) != Overlap::Disjoint) {
                borrow.invalidation = location;
                if (live != nullptr && live_view(*live, borrow)) {
                    borrow.diagnosed_at_move = true;
                    diagnose(SafetyProblem::MoveWithBorrow, location, borrow.view->getLocation());
                }
            }
        }
    }

    auto apply_call(FunctionState&     state,
                    const clang::Stmt& statement,
                    const Call&        call,
                    bool               modeled_target) -> void {
        const bool changes_views = bounds_ && operation_for(call.function).range != RangeCall::Part;
        auto       targets_for   = [&](const clang::Expr*   target,
                                       clang::QualType      type   = {},
                                       const RelativePlace* effect = nullptr) {
            if (changes_views) {
                if (auto* value = range_operand(target); value && value->isGLValue()) {
                    const auto part = call_from(*value);
                    if (operation_for(part.function).range == RangeCall::Part)
                        state.ranges.erase(local_variable(range_operand(part.receiver)));
                }
            }
            return target_places(state, target, type, effect);
        };
        auto invalidates = [&](const PlaceSet& targets, bool consumes = false) {
            for (const auto& place : targets.places) {
                if (changes_views)
                    if (auto* var = llvm::dyn_cast_or_null<clang::VarDecl>(place.root))
                        state.ranges.erase(var);
                if (check_types_) state.types.forget(place);
                invalidate(state.borrows, place, statement.getBeginLoc(), nullptr, ! consumes);
                if (check_tasks_) expire_captures(state, place, statement.getBeginLoc(), true);
            }
        };
        if (call.function == nullptr) {
            const auto* signature = indirect_signature(statement);
            if (signature == nullptr) return;
            if (const auto* member = llvm::dyn_cast<clang::CXXMemberCallExpr>(&statement);
                member != nullptr && ! signature->getMethodQuals().hasConst())
                invalidates(targets_for(member->getImplicitObjectArgument()));
            for (unsigned i = 0;
                 i < std::min<std::size_t>(signature->getNumParams(), call.arguments.size());
                 ++i)
                if (writable_pointee(signature->getParamType(i)))
                    invalidates(targets_for(call.arguments[i], signature->getParamType(i)),
                                writable_rvalue_reference(signature->getParamType(i)));
            return;
        }
        const auto  first_argument = modeled_target && call.receiver == nullptr ? 1u : 0u;
        const auto& summary        = effects(*call.function);
        if (summary.inferred != nullptr) {
            for (const auto& effect : *summary.inferred) {
                const clang::Expr* target = nullptr;
                if (effect.root == -1 && ! modeled_target && writable_receiver(call, summary))
                    target = call.receiver;
                if (effect.root >= 0 && static_cast<unsigned>(effect.root) >= first_argument &&
                    static_cast<unsigned>(effect.root) < call.arguments.size() &&
                    static_cast<unsigned>(effect.root) < call.function->getNumParams() &&
                    writable_argument(call, summary, static_cast<unsigned>(effect.root)))
                    target = call.arguments[effect.root];
                if (target != nullptr)
                    invalidates(targets_for(target, parameter_type(call, effect.root), &effect));
            }
        }
        if (! modeled_target && writable_receiver(call, summary) &&
            (summary.inferred == nullptr || consuming_receiver(call, summary)))
            invalidates(targets_for(call.receiver), consuming_receiver(call, summary));

        for (auto i = first_argument;
             i < std::min<std::size_t>(call.arguments.size(), call.function->getNumParams());
             ++i) {
            if (writable_argument(call, summary, i) &&
                (summary.inferred == nullptr || summary.invalidates_parameters[i] ||
                 consuming_argument(call, summary, i)))
                invalidates(
                    targets_for(call.arguments[i], call.function->getParamDecl(i)->getType()),
                    summary.invalidates_parameters[i] || consuming_argument(call, summary, i));
        }
    }

    auto moving_place(const clang::Expr& expression, bool explicit_consumption) const -> Place {
        auto place = resolve_place(function_, &expression, PlaceKind::Owner);
        if (! place || explicit_consumption) return place;
        const bool has_contract =
            consumed_on_return_.contains(place.root) || preserved_.contains(place.root);
        if (place.path.empty() && has_contract) return place;
        if (place.root == &function_ && place.path.empty()) return {};
        if (llvm::isa<clang::ParmVarDecl>(place.root) && place.root->getType()->isReferenceType() &&
            ! has_contract)
            return {};
        return is_owner(expression.getType()) ? std::move(place) : Place {};
    }

    auto move_owner(FunctionState&     state,
                    const Place&       owner,
                    const clang::Stmt& statement,
                    bool               possible) -> void {
        if (! owner) return;
        possible |= std::ranges::any_of(owner.path, &Projection::is_unknown_index);
        const auto location = statement.getBeginLoc();
        const auto entry    = moved_owner(state.owners, owner);
        if (entry != state.owners.end() && ! entry->possible) return;
        if (preserved_.contains(owner.root))
            diagnose(SafetyProblem::PreserveOwnerContract, location, owner.root->getLocation());
        if (entry == state.owners.end())
            state.owners.push_back({ owner, location, possible });
        else if (! possible)
            *entry = { owner, location, false };
        record_alias_write(state, owner, location);
        permission_access(state.borrows, owner, nullptr, true, location);
        if (check_types_) state.types.forget(owner);
        if (check_tasks_) expire_captures(state, owner, location, true);
        const auto live = live_at_move_.find(&statement);
        invalidate(
            state.borrows, owner, location, live == live_at_move_.end() ? nullptr : &live->second);
    }

    auto move_from(FunctionState&     state,
                   const clang::Expr* source,
                   const clang::Stmt& statement,
                   bool               explicit_consumption,
                   const Place&       destination = {},
                   bool               possible    = false) -> void {
        source = owner_operand(source);
        if (source == nullptr) return;
        if (const auto* conditional = llvm::dyn_cast<clang::ConditionalOperator>(source);
            conditional != nullptr && conditional->isGLValue()) {
            const auto* first_operand  = owner_operand(conditional->getTrueExpr());
            const auto* second_operand = owner_operand(conditional->getFalseExpr());
            const auto  first =
                first_operand ? moving_place(*first_operand, explicit_consumption) : Place {};
            if (first && second_operand &&
                first == moving_place(*second_operand, explicit_consumption)) {
                if (first != destination || overlap(first, destination) != Overlap::Definite)
                    move_owner(state, first, statement, possible);
            } else {
                move_from(state,
                          conditional->getTrueExpr(),
                          statement,
                          explicit_consumption,
                          destination,
                          true);
                move_from(state,
                          conditional->getFalseExpr(),
                          statement,
                          explicit_consumption,
                          destination,
                          true);
            }
            return;
        }
        const auto origin = moving_place(*source, explicit_consumption);
        if (origin != destination || overlap(origin, destination) != Overlap::Definite)
            move_owner(state, origin, statement, possible);
    }

    static auto restore_owner(OwnerState& owners, const Place& target) -> void {
        if (target)
            std::erase_if(owners, [&](const MovedOwner& moved) {
                return covers(target, moved.owner);
            });
    }

    static auto consumes_assignment_target(const clang::CXXMethodDecl& method,
                                           const FunctionEffects&      summary) -> bool {
        return method.isExplicitObjectMemberFunction() ? summary.consumes_parameters[0]
                                                       : summary.consumes_receiver;
    }

    auto apply_ownership(FunctionState& state, const clang::Stmt& statement, const Call& call)
        -> void {
        if (call.function == nullptr) {
            const auto* signature = indirect_signature(statement);
            if (signature == nullptr) return;
            for (unsigned i = 0;
                 i < std::min<std::size_t>(signature->getNumParams(), call.arguments.size());
                 ++i) {
                if (writable_rvalue_reference(signature->getParamType(i)))
                    move_from(state, call.arguments[i], statement, false);
            }
            return;
        }
        const auto& summary = effects(*call.function);
        if (const auto* ctor = llvm::dyn_cast<clang::CXXConstructorDecl>(call.function);
            ctor != nullptr && ctor->isMoveConstructor() && ! call.arguments.empty() &&
            is_owner(ctor->getFunctionObjectParameterType())) {
            move_from(state, call.arguments.front(), statement, summary.consumes_parameters[0]);
            return;
        }

        const auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(call.function);
        if (method != nullptr &&
            (method->isMoveAssignmentOperator() || method->isCopyAssignmentOperator())) {
            const auto [lhs, rhs] = assignment_operands(call);
            const auto target     = resolve_place(function_, lhs, PlaceKind::Owner);
            const bool consumes =
                summary.consumes_parameters[method->isExplicitObjectMemberFunction() ? 1 : 0];
            if (consumes || (method->isMoveAssignmentOperator() &&
                             is_owner(method->getFunctionObjectParameterType())))
                move_from(state, rhs, statement, consumes, target);
            if (consumes_assignment_target(*method, summary))
                move_from(state, lhs, statement, true);
            else
                restore_owner(state.owners, target);
            return;
        }

        if (consuming_receiver(call, summary) ||
            (call.receiver != nullptr && task_call_kind(call) == TaskCallKind::IntoFuture)) {
            move_from(state, call.receiver, statement, summary.consumes_receiver);
        }
        for (unsigned i = 0;
             i < std::min<std::size_t>(call.arguments.size(), call.function->getNumParams());
             ++i) {
            if (consuming_argument(call, summary, i))
                move_from(state, call.arguments[i], statement, summary.consumes_parameters[i]);
        }
    }

    auto record_preserved_moves(const Call& call) -> void {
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

    auto write_only_assignment(const clang::Stmt& statement, const clang::Expr& target) -> bool {
        if (llvm::isa<clang::BinaryOperator>(statement)) return true;
        const auto* method =
            llvm::dyn_cast_or_null<clang::CXXMethodDecl>(call_from(statement).function);
        if (method != nullptr && consumes_assignment_target(*method, effects(*method)))
            return false;
        if (is_borrowed(target.getType()) && ! is_owner(target.getType())) return true;
        return method != nullptr &&
               (method->isCopyAssignmentOperator() || method->isMoveAssignmentOperator());
    }

    auto check_use(const OwnerState& state, const Place& place, clang::SourceLocation location)
        -> void {
        if (! place) return;
        clang::SourceLocation possible;
        for (const auto& moved : state) {
            const auto relation = overlap(moved.owner, place);
            if (relation == Overlap::Disjoint) continue;
            if (relation == Overlap::Definite && ! moved.possible) {
                diagnose(SafetyProblem::MovedOwner, location, moved.location);
                return;
            }
            if (possible.isInvalid()) possible = moved.location;
        }
        if (possible.isValid()) diagnose(SafetyProblem::PossiblyMovedOwner, location, possible);
    }

    auto check_return(FunctionState& state, clang::SourceLocation location) -> void {
        for (auto owner : consumed_on_return_) {
            const auto moved = moved_owner(state.owners, Place { owner, {} });
            if (moved == state.owners.end() || moved->possible)
                diagnose(SafetyProblem::ConsumeContract, location, owner->getLocation());
        }
    }

    auto validate_loan_return(const FunctionState& state, const clang::ReturnStmt& returned)
        -> void {
        if (returns_loan_ == LoanPermission::Legacy || returned.getRetValue() == nullptr ||
            ! reporting_)
            return;
        const auto& summary  = effects(function_);
        auto        expected = Origin {};
        if (summary.borrows_receiver) expected = &function_;
        for (unsigned i = 0; i < function_.getNumParams(); ++i)
            if (summary.borrows_parameters[i]) expected = function_.getParamDecl(i);
        const auto provided = origins(state, returned.getRetValue(), nullptr, true);
        if (provided.empty() || std::ranges::any_of(provided, [&](const Borrow& actual) {
                return ! actual.owner || actual.owner.root != expected || actual.unproven ||
                       actual.moved.isValid() || actual.invalidation.isValid() ||
                       (returns_loan_ == LoanPermission::Exclusive &&
                        actual.permission == LoanPermission::Shared);
            }))
            diagnose(SafetyProblem::BorrowPermissionContract,
                     returned.getReturnLoc(),
                     function_.getLocation());
    }

    auto
    build_events(const clang::CFG&                                                     cfg,
                 bool                                                                  uses_owner,
                 const std::unordered_map<const clang::Stmt*, const clang::CFGBlock*>& handlers)
        -> BlockEvents {
        std::unordered_set<const clang::Expr*>                      non_reads;
        std::unordered_map<const clang::Stmt*, std::vector<Access>> projected_reads;
        for (const auto* block : cfg)
            for (const auto& element : *block) {
                const auto item = element.getAs<clang::CFGStmt>();
                if (! item) continue;
                const auto& statement = *item->getStmt();
                if (const auto* expression = llvm::dyn_cast<clang::Expr>(&statement))
                    if (const auto* base = projection_base(*expression))
                        non_reads.insert(base->IgnoreParenImpCasts());
                if (const auto* target = summarized_assignment(statement).first;
                    target != nullptr && write_only_assignment(statement, *target))
                    non_reads.insert(target->IgnoreParenImpCasts());
                if (check_loans_ && llvm::isa<clang::CallExpr>(statement)) {
                    const auto call = call_from(statement);
                    // The receiver already has its own read, including its field path.
                    const auto* callee =
                        llvm::cast<clang::CallExpr>(statement).getCallee()->IgnoreParenImpCasts();
                    if (const auto* member = llvm::dyn_cast<clang::MemberExpr>(callee);
                        call.receiver && member && ! member->isArrow())
                        non_reads.insert(callee);
                    if (call.receiver &&
                        element_access(*call.function).operation == ElementOperation::Clear)
                        non_reads.insert(call.receiver->IgnoreParenImpCasts());
                    if (call.function != nullptr)
                        for (const auto& fact : borrow_transfers(*call.function, effect_index_)) {
                            const auto& input = fact.origin.input;
                            const auto* value =
                                owner_operand(borrow_value(argument_for(call, input.root)));
                            const auto* view = borrow_binding(value);
                            if (view == nullptr || input.path.empty()) continue;
                            auto storage = resolve_place(function_, value, PlaceKind::Storage);
                            auto path    = borrow_access_path(storage, view);
                            path.append_range(input.path);
                            non_reads.insert(value);
                            if (input.root == -1) non_reads.insert(callee);
                            auto owner = uses_owner
                                             ? resolve_place(function_, value, PlaceKind::Owner)
                                             : Place {};
                            projected_reads[&statement].push_back({ std::move(owner),
                                                                    view,
                                                                    value->getExprLoc(),
                                                                    std::move(storage),
                                                                    false,
                                                                    value,
                                                                    std::move(path) });
                        }
                }
                if (uses_owner) record_preserved_moves(call_from(statement));
            }

        BlockEvents result(cfg.getNumBlockIDs());
        for (const auto* block : cfg) {
            auto& points = result[block->getBlockID()];
            for (const auto& element : *block) {
                auto& events      = points.emplace_back(ProgramPoint { element, {} }).events;
                auto  add_binding = [&](const clang::VarDecl*       variable,
                                        const clang::Expr*          value,
                                        const clang::CXXMethodDecl* method          = nullptr,
                                        bool                        loan_value_only = false,
                                        EscapePath                  path            = {}) {
                    if (variable != nullptr && variable->hasLocalStorage() &&
                        (is_borrowed(variable->getType()) || native_borrow(variable->getType()) ||
                         (check_tasks_ && is_rstd_coroutine_task(variable->getType())) ||
                         (check_loans_ && variable->getType()->isRecordType() &&
                          (method == nullptr || method->isDefaulted() ||
                           type_annotation(variable->getType(), "safety::borrow_carrier")))))
                        events.emplace_back(
                            Bind { variable, value, method, loan_value_only, std::move(path) });
                };
                if (const auto end = element.getAs<clang::CFGLifetimeEnds>()) {
                    const auto* variable = end->getVarDecl();
                    const auto* trigger  = end->getTriggerStmt();
                    if (destructors_.contains(variable))
                        events.emplace_back(Destruction { variable });
                    events.emplace_back(LifetimeEnd { variable,
                                                      trigger == nullptr ? variable->getLocation()
                                                                         : trigger->getEndLoc() });
                    continue;
                }
                const auto item = element.getAs<clang::CFGStmt>();
                if (! item) continue;
                const auto* statement = item->getStmt();
                if (! destructors_.empty() &&
                    function_.getASTContext().getLangOpts().CXXExceptions) {
                    const auto* handler = static_cast<const clang::CFGBlock*>(nullptr);
                    if (auto found = handlers.find(statement); found != handlers.end())
                        handler = found->second;
                    else if (llvm::isa<clang::CXXThrowExpr>(statement))
                        handler = block->succ_empty() ? &cfg.getExit()
                                                      : block->succ_begin()->getReachableBlock();
                    else if (points.size() == block->size() && block->succ_size() >= 2 &&
                             exceptional_call_edge(*block, *block->succ_rbegin(), cfg.getExit()) &&
                             can_unwind(element))
                        handler = block->succ_rbegin()->getReachableBlock();
                    if (handler)
                        for (const auto& [variable, _] : destructors_)
                            if (destroyed_on_unwind(*variable, *statement, *handler))
                                events.emplace_back(Destruction { variable });
                }
                if (const auto reads = projected_reads.find(statement);
                    reads != projected_reads.end())
                    for (auto& read : reads->second) events.emplace_back(std::move(read));
                if (llvm::isa<clang::CallExpr, clang::CXXConstructExpr>(statement))
                    events.emplace_back(Invocation { statement, call_from(*statement) });
                if (check_loans_ || alias_recipe_ != nullptr) {
                    const auto* target = static_cast<const clang::Expr*>(nullptr);
                    if (const auto* binary = llvm::dyn_cast<clang::BinaryOperator>(statement);
                        binary != nullptr && binary->isAssignmentOp())
                        target = binary->getLHS();
                    if (const auto* unary = llvm::dyn_cast<clang::UnaryOperator>(statement);
                        unary != nullptr && unary->isIncrementDecrementOp())
                        target = unary->getSubExpr();
                    if (target != nullptr &&
                        (local_variable(target) == nullptr || ! target->getType()->isPointerType()))
                        events.emplace_back(
                            Access { {},
                                     borrow_binding(target),
                                     target->getExprLoc(),
                                     resolve_place(function_, target, PlaceKind::Storage),
                                     true,
                                     target });
                }
                if (const auto* declarations = llvm::dyn_cast<clang::DeclStmt>(statement)) {
                    for (const auto* declaration : declarations->decls())
                        if (const auto* variable = llvm::dyn_cast<clang::VarDecl>(declaration))
                            add_binding(variable, variable->getInit());
                } else if (auto [target, value] = summarized_assignment(*statement);
                           target != nullptr) {
                    if (uses_owner && llvm::isa<clang::BinaryOperator>(statement))
                        events.emplace_back(Reinitialization {
                            resolve_place(function_, target, PlaceKind::Owner) });
                    const auto* variable = local_variable(target);
                    const auto* method   = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(
                        call_from(*statement).function);
                    if (variable != nullptr) {
                        const auto type   = variable->getType();
                        const auto object = type.getNonReferenceType();
                        const auto carries_borrow =
                            object->isPointerType() || is_borrowed(object) ||
                            (check_tasks_ && is_rstd_coroutine_task(object));
                        // A record can carry an explicit loan without a type annotation.
                        const auto loan_value_only = type->isReferenceType() && ! carries_borrow &&
                                                     check_loans_ && object->isRecordType();
                        if (! type->isReferenceType() || carries_borrow || loan_value_only)
                            add_binding(variable, value, method, loan_value_only);
                    } else if (check_loans_) {
                        const auto place =
                            resolve_place(function_,
                                          target,
                                          target->getType()->isPointerType() ? PlaceKind::Owner
                                                                             : PlaceKind::Storage);
                        const auto* root = llvm::dyn_cast_or_null<clang::VarDecl>(place.root);
                        if (root && ! root->getType()->isReferenceType() && ! place.indirect &&
                            ! place.path.empty() && place.path.back().field &&
                            (destructors_.contains(root) ||
                             ! field_lifetime(*place.path.back().field).empty()) &&
                            std::ranges::none_of(place.path, [](const Projection& part) {
                                return part.is_unknown_index() ||
                                       (part.field && part.field->getType()->isReferenceType());
                            }))
                            if (auto path = effect_path(place.path))
                                add_binding(root, value, method, false, std::move(*path));
                    }
                } else if (const auto* ret = llvm::dyn_cast<clang::ReturnStmt>(statement)) {
                    events.emplace_back(ret);
                } else if (const auto* ret = llvm::dyn_cast<clang::CoreturnStmt>(statement)) {
                    events.emplace_back(ret);
                } else if (const auto* suspension =
                               llvm::dyn_cast<clang::CoroutineSuspendExpr>(statement)) {
                    events.emplace_back(suspension);
                } else if (const auto* deletion = llvm::dyn_cast<clang::CXXDeleteExpr>(statement)) {
                    events.emplace_back(Invalidation {
                        resolve_place(function_, deletion->getArgument(), PlaceKind::Storage),
                        deletion->getBeginLoc(),
                        deletion->getArgument() });
                } else if (const auto* use = llvm::dyn_cast<clang::Expr>(statement);
                           use != nullptr && ! non_reads.contains(use) &&
                           (llvm::isa<clang::DeclRefExpr>(use) ||
                            (llvm::isa<clang::MemberExpr>(use) &&
                             (check_types_ || check_loans_ || check_native_borrows_ ||
                              check_pointers_)) ||
                            (llvm::isa<clang::UnaryOperator>(use) &&
                             (check_types_ || check_loans_ || check_native_borrows_ ||
                              check_pointers_)) ||
                            (check_pointers_ && llvm::isa<clang::ArraySubscriptExpr>(use)) ||
                            projection_base(*use) != nullptr)) {
                    auto owner =
                        uses_owner ? resolve_place(function_, use, PlaceKind::Owner) : Place {};
                    const auto* view = borrow_binding(use);
                    if (view != nullptr && ! is_borrowed(view->getType()) && ! check_loans_ &&
                        ! (native_borrow(view->getType()) &&
                           (! view->getType()->isPointerType() ||
                            ! llvm::isa<clang::DeclRefExpr>(use))))
                        view = nullptr;
                    auto storage =
                        check_loans_ ? resolve_place(function_, use, PlaceKind::Storage) : Place {};
                    auto path = borrow_access_path(storage, view);
                    if (owner || view != nullptr || storage || (check_pointers_ && check_loans_))
                        events.emplace_back(Access { std::move(owner),
                                                     view,
                                                     use->getExprLoc(),
                                                     std::move(storage),
                                                     false,
                                                     use,
                                                     std::move(path) });
                }
            }
        }
        return result;
    }

    auto transfer(FunctionState& state, const Event& event, bool uses_owner, bool handled_call)
        -> void {
        if (const auto* destruction = std::get_if<Destruction>(&event)) {
            if (! reporting_) return;
            const auto* variable = destruction->variable;
            const auto  moved    = moved_owner(state.owners, Place { variable, {} });
            if (moved != state.owners.end() && ! moved->possible) return;
            for (const auto& borrow : state.borrows) {
                if (borrow.view != variable || borrow.diagnosed_at_move ||
                    ! live_view(destructors_, borrow))
                    continue;
                const auto expired = borrow.invalidation.isValid()
                                         ? borrow.invalidation
                                         : earlier_expiry(*variable, borrow.owner);
                if (expired.isValid()) {
                    diagnose(SafetyProblem::DestructorBorrow, variable->getLocation(), expired);
                    break;
                }
            }
        } else if (const auto* end = std::get_if<LifetimeEnd>(&event)) {
            const auto* variable = end->variable;
            if (bounds_) state.ranges.erase(variable);
            if (alias_recipe_ != nullptr) state.alias_views.erase(variable);
            if (! variable->getType()->isReferenceType() &&
                ! variable->getType()->isPointerType() && ! borrows_from_caller(*variable))
                invalidate(state.borrows, Place { variable, {} }, end->location);
            if (check_tasks_) {
                if (! variable->getType()->isReferenceType() && ! borrows_from_caller(*variable))
                    expire_captures(state, Place { variable, {} }, end->location);
                for (auto& capture : state.captures)
                    if (capture.source.temporary != nullptr && capture.expired.isInvalid() &&
                        capture.source.temporary->getExtendingDecl() == variable)
                        capture.expired = end->location;
                std::erase_if(state.captures, [&](const FrameCapture& capture) {
                    return capture.binding == variable;
                });
            }
            for (auto& borrow : state.borrows)
                if (borrow.owner.temporary != nullptr &&
                    borrow.owner.temporary->getExtendingDecl() == variable &&
                    borrow.invalidation.isInvalid())
                    borrow.invalidation = end->location;
            expire_loan_binding(state.borrows, *variable);
            if (! consumed_on_return_.contains(variable))
                std::erase_if(state.owners, [&](const MovedOwner& moved) {
                    return moved.owner.root == variable;
                });
        } else if (const auto* reset = std::get_if<Reinitialization>(&event)) {
            restore_owner(state.owners, reset->target);
        } else if (const auto* invocation = std::get_if<Invocation>(&event)) {
            const auto& statement = *invocation->statement;
            if (const auto* call = llvm::dyn_cast<clang::CallExpr>(&statement);
                call != nullptr && value_category_cast(*call)) {
                if (uses_owner && explicit_move(*call) && ! preserved_moves_.contains(call)) {
                    if (alias_recipe_ != nullptr && is_owner(call->getArg(0)->getType()))
                        record_alias_write(
                            state,
                            resolve_place(function_, call->getArg(0), PlaceKind::Storage),
                            statement.getBeginLoc());
                    move_from(state, call->getArg(0), statement, false);
                }
                return;
            }
            record_alias_call(state, *invocation, handled_call);
            check_alias_call(state, invocation->call);
            check_loan_call(state, *invocation, handled_call);
            if (check_tasks_) {
                const auto& call = invocation->call;
                const auto  kind = task_call_kind(call);
                if (kind == TaskCallKind::Poll)
                    use_captures(
                        state, task_poll_source(call), statement.getBeginLoc(), FrameUse::Resume);
                else if ((kind == TaskCallKind::BlockOn || kind == TaskCallKind::Spawn) &&
                         ! call.arguments.empty())
                    use_captures(state,
                                 call.arguments.front(),
                                 statement.getBeginLoc(),
                                 kind == TaskCallKind::Spawn ? FrameUse::Schedule
                                                             : FrameUse::Resume);
            }
            if (uses_owner) apply_ownership(state, statement, invocation->call);
            if (alias_recipe_ == nullptr)
                apply_call(state, statement, invocation->call, handled_call);
        } else if (const auto* binding = std::get_if<Bind>(&event)) {
            bind(state, *binding);
            if (! binding->value_path.empty()) return;
            const auto type = binding->variable->getType();
            if (alias_recipe_ != nullptr && (native_borrow(type) || is_borrowed(type)) &&
                (! type->isReferenceType() ||
                 binding->variable->getInit() == binding->expression)) {
                auto sources =
                    binding->assignment == nullptr || binding->assignment->isDefaulted()
                        ? summarize_return_borrow(function_, binding->expression, state.alias_views)
                        : ReturnedPlaces { .direct = { .unknown = true } };
                state.alias_views.insert_or_assign(binding->variable, std::move(sources));
            }
            if (check_tasks_ && ! binding->loan_value_only &&
                (native_borrow(type) || is_rstd_coroutine_task(type)))
                bind_capture(state, *binding);
        } else if (const auto* use = std::get_if<Access>(&event)) {
            if (bounds_ && use->writes)
                if (const auto* var = llvm::dyn_cast_or_null<clang::VarDecl>(use->storage.root))
                    state.ranges.erase(var);
            if (! reporting_) return;
            auto places = check_pointers_ && use->expression != nullptr
                              ? state.pointers.storage(function_, use->expression)
                              : PlaceSet {};
            if (places.places.empty()) places.places.push_back(use->storage);
            for (const auto& place : places.places) {
                if (use->writes) record_alias_write(state, place, use->location);
                permission_access(
                    state.borrows, place, use->view, use->writes, use->location, use->value_path);
            }
            check_use(state.owners, use->owner, use->location);
            if (use->view != nullptr)
                for (const auto& borrow : state.borrows)
                    if (borrow.view == use->view && borrow.invalidation.isValid() &&
                        (borrow_path_prefix(use->value_path, borrow.value_path) ||
                         borrow_path_prefix(borrow.value_path, use->value_path)) &&
                        ! borrow.diagnosed_at_move) {
                        diagnose(
                            SafetyProblem::InvalidatedBorrow, use->location, borrow.invalidation);
                        break;
                    }
        } else if (const auto* returned = std::get_if<const clang::ReturnStmt*>(&event)) {
            const auto& ret = **returned;
            if (reporting_) check_return(state, ret.getReturnLoc());
            if (reporting_ && check_tasks_ && is_rstd_coroutine_task(function_.getReturnType()))
                use_captures(state, ret.getRetValue(), ret.getReturnLoc(), FrameUse::Escape);
            validate_loan_return(state, ret);
            if (ret.getRetValue() != nullptr && (is_borrowed(ret.getRetValue()->getType()) ||
                                                 native_borrow(function_.getReturnType())))
                for (const auto& borrow : origins(state, ret.getRetValue())) {
                    if (const auto* temporary = borrow.owner.temporary;
                        temporary != nullptr &&
                        (temporary->getStorageDuration() == clang::SD_FullExpression ||
                         temporary->getStorageDuration() == clang::SD_Automatic)) {
                        diagnose(SafetyProblem::EscapingBorrow,
                                 ret.getReturnLoc(),
                                 temporary->getBeginLoc());
                    } else if (const auto* owner =
                                   llvm::dyn_cast_or_null<clang::VarDecl>(borrow.owner.root);
                               owner != nullptr && ! owner->getType()->isReferenceType() &&
                               ! owner->getType()->isPointerType() && ! borrows_from_caller(*owner))
                        diagnose(SafetyProblem::EscapingBorrow,
                                 ret.getReturnLoc(),
                                 owner->getLocation());
                }
        } else if (const auto* returned = std::get_if<const clang::CoreturnStmt*>(&event)) {
            if (reporting_) check_frame_result(state, **returned);
        } else if (const auto* suspension =
                       std::get_if<const clang::CoroutineSuspendExpr*>(&event)) {
            if (check_tasks_)
                use_captures(state,
                             (*suspension)->getOperand(),
                             (*suspension)->getKeywordLoc(),
                             FrameUse::Resume);
        } else if (const auto* invalidation = std::get_if<Invalidation>(&event)) {
            auto targets = check_pointers_ && invalidation->pointer != nullptr
                               ? target_places(state, invalidation->pointer)
                               : PlaceSet { { invalidation->place } };
            for (const auto& place : targets.places) {
                record_alias_write(state, place, invalidation->location);
                permission_access(state.borrows, place, nullptr, true, invalidation->location);
                invalidate(state.borrows, place, invalidation->location);
                if (check_tasks_) expire_captures(state, place, invalidation->location);
            }
        }
    }

    auto track_live_views(const clang::CFG& cfg, const BlockEvents& events) -> void {
        auto step = [&](LiveViews& live, const Event& event) {
            if (const auto* end = std::get_if<LifetimeEnd>(&event)) {
                live.erase(end->variable);
            } else if (const auto* destruction = std::get_if<Destruction>(&event)) {
                live[destruction->variable].insert_range(destructors_.at(destruction->variable));
            } else if (const auto* binding = std::get_if<Bind>(&event)) {
                if (binding->value_path.empty()) {
                    live.erase(binding->variable);
                } else if (auto it = live.find(binding->variable); it != live.end()) {
                    std::erase_if(it->second, [&](const EscapePath& path) {
                        return borrow_path_prefix(binding->value_path, path);
                    });
                    if (it->second.empty()) live.erase(it);
                }
            } else if (const auto* use = std::get_if<Access>(&event);
                       use != nullptr && use->view != nullptr) {
                live[use->view].insert(use->value_path);
            }
        };
        std::vector<LiveViews> inputs(cfg.getNumBlockIDs());
        auto                   live_out = [&](const clang::CFGBlock& block) {
            LiveViews live;
            for (const auto& edge : block.succs()) {
                if (const auto* successor = edge.getReachableBlock()) {
                    const auto& source = inputs[successor->getBlockID()];
                    for (const auto& [view, paths] : source)
                        live[view].insert(paths.begin(), paths.end());
                }
            }
            return live;
        };

        std::vector<const clang::CFGBlock*> worklist(cfg.begin(), cfg.end());
        while (! worklist.empty()) {
            const auto* block = worklist.back();
            worklist.pop_back();
            auto live = live_out(*block);
            for (const auto& point : llvm::reverse(events[block->getBlockID()]))
                for (const auto& event : llvm::reverse(point.events)) step(live, event);
            auto& input = inputs[block->getBlockID()];
            if (live == input) continue;
            input = std::move(live);
            for (const auto& edge : block->preds())
                if (const auto* predecessor = edge.getReachableBlock())
                    worklist.push_back(predecessor);
        }

        for (const auto* block : cfg) {
            auto live = live_out(*block);
            for (const auto& point : llvm::reverse(events[block->getBlockID()])) {
                for (const auto& event : llvm::reverse(point.events)) {
                    if (const auto* call = std::get_if<Invocation>(&event);
                        call != nullptr && ! live.empty())
                        live_at_move_.try_emplace(call->statement, live);
                    if ((check_loans_ || alias_recipe_ != nullptr) && ! live.empty())
                        live_at_event_.emplace(&event, live);
                    step(live, event);
                }
                if ((check_loans_ || alias_recipe_ != nullptr) && ! live.empty())
                    live_at_point_.emplace(&point, live);
            }
        }
    }

    static auto falls_through(const clang::CFGBlock& block, const clang::CFGBlock& exit) -> bool {
        if (block.hasNoReturnElement() ||
            std::ranges::none_of(block.succs(), [&](const auto& edge) {
                return edge.getReachableBlock() == &exit &&
                       ! exceptional_call_edge(block, edge, exit);
            }))
            return false;
        return std::ranges::none_of(block, [](const auto& element) {
            const auto statement = element.template getAs<clang::CFGStmt>();
            return statement &&
                   llvm::isa<clang::ReturnStmt, clang::CXXThrowExpr>(statement->getStmt());
        });
    }

public:
    FunctionAnalysis(const clang::FunctionDecl& function,
                     const EffectIndex&         effect_index,
                     const clang::Sema*         sema,
                     SafetyDiagnostic           diagnose,
                     EffectRecipe*              alias_recipe  = nullptr,
                     EscapeRecipe*              escape_recipe = nullptr)
        : function_(function),
          effect_index_(effect_index),
          sema_(sema),
          alias_recipe_(alias_recipe),
          escape_recipe_(escape_recipe),
          diagnose_(diagnose) {}

    auto run(bool                creates_borrow,
             bool                uses_owner,
             const clang::CFG*   cfg    = nullptr,
             const BorrowBounds* bounds = nullptr) -> void {
        bounds_ = bounds;
        if (function_.getBody() == nullptr) return;
        const auto extracting = alias_recipe_ != nullptr || escape_recipe_ != nullptr;
        if (! extracting) destructors_ = destructor_reads(function_);
        coroutine_body_ = llvm::isa<clang::CoroutineBodyStmt>(function_.getBody());
        check_objects_  = has_object_lifetime_operations(function_, effect_index_);
        check_types_    = sema_ != nullptr && has_type_state_operations(function_);
        check_handles_  = ! extracting && has_coroutine_frame_operations(function_);
        check_tasks_ =
            ! extracting && (coroutine_body_ || is_rstd_coroutine_task(function_.getReturnType()) ||
                             has_task_calls(function_.getBody()));
        check_pointers_ = has_local_pointer_bindings(function_);
        const auto declared_lifetimes =
            has_lifetime_contract(function_) || ! lifetime_captures(function_).empty();
        check_escapes_ =
            extracting ? escape_recipe_ != nullptr
                       : declared_lifetimes || has_escape_operations(function_, &effect_index_);
        returns_loan_ = loan_permission(function_);
        check_loans_ = bounds_ || ! destructors_.empty() || returns_loan_ != LoanPermission::Legacy;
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
        scan_call_effects(function_.getBody(), uses_owner);
        if (! uses_owner && ! creates_borrow && stable_.empty() && ! check_objects_ &&
            ! check_types_ && ! check_loans_ && ! check_handles_ && ! check_tasks_ &&
            ! check_native_borrows_ && ! check_escapes_ &&
            (effect_index_.aliases.empty() || ! has_alias_checks(function_.getBody())))
            return;

        clang::CFG::BuildOptions options;
        options.setAlwaysAdd(clang::Stmt::DeclRefExprClass);
        options.setAlwaysAdd(clang::Stmt::MemberExprClass);
        options.setAlwaysAdd(clang::Stmt::ArraySubscriptExprClass);
        if (check_native_borrows_ || check_pointers_)
            options.setAlwaysAdd(clang::Stmt::UnaryOperatorClass);
        if (check_objects_ || check_types_ || check_handles_ || coroutine_body_)
            options.setAlwaysAdd(clang::Stmt::ImplicitCastExprClass);
        if (coroutine_body_) {
            options.setAlwaysAdd(clang::Stmt::CoawaitExprClass);
            options.setAlwaysAdd(clang::Stmt::CoyieldExprClass);
            options.setAlwaysAdd(clang::Stmt::CoreturnStmtClass);
        }
        options.AddEHEdges = cfg != nullptr || check_objects_ || check_types_ || check_loans_ ||
                             check_tasks_ || check_pointers_ || check_escapes_;
        options.AddCXXNewAllocator = check_objects_;
        options.AddLifetime        = true;
        options.AddInitializers    = uses_owner || declared_lifetimes;
        auto owned_cfg             = std::unique_ptr<clang::CFG> {};
        if (cfg == nullptr) {
            owned_cfg = clang::CFG::buildCFG(
                &function_, function_.getBody(), &function_.getASTContext(), options);
            cfg = owned_cfg.get();
        }
        if (! cfg) return;

        const auto handlers =
            options.AddEHEdges && (! cfg->try_blocks().empty() || ! destructors_.empty())
                ? throwing_constructors(function_, *cfg)
                : std::unordered_map<const clang::Stmt*, const clang::CFGBlock*> {};
        const auto events = build_events(*cfg, uses_owner, handlers);
        if ((uses_owner && creates_borrow) || check_loans_ || alias_recipe_ != nullptr)
            track_live_views(*cfg, events);

        std::vector<std::optional<FunctionState>> inputs(cfg->getNumBlockIDs());
        std::vector<const clang::CFGBlock*>       worklist { &cfg->getEntry() };
        auto& entry = inputs[cfg->getEntry().getBlockID()].emplace();
        if (escape_recipe_ != nullptr || declared_lifetimes) entry.escapes.initialize(function_);
        if (bounds_)
            for (const auto* parameter : function_.parameters())
                if (is_borrowed(parameter->getType().getNonReferenceType()))
                    entry.ranges.emplace(parameter, ViewRange { .base = parameter });
        for (const auto* parameter : function_.parameters())
            if (borrows_from_caller(*parameter))
                entry.borrows.push_back(
                    { .view = parameter, .owner = { parameter, {} }, .lifetime_only = true });
        const auto recover = [&](FunctionState& state, const clang::CFGElement& element) {
            const auto invalidates = [&](const Place& place, auto location) {
                invalidate(state.borrows, place, location);
                if (check_tasks_) expire_captures(state, place, location);
            };
            if (check_objects_) {
                state.objects.exceptional_transfer(function_, element, invalidates);
                state.objects.apply_summary(
                    function_,
                    element,
                    effect_index_,
                    true,
                    [&](const Place& place, auto location) {
                        invalidates(place, location);
                        if (check_types_) state.types.forget(place);
                    },
                    [](SafetyProblem, auto, auto) {
                    });
            }
            if (check_types_) state.types.exceptional_transfer(function_, element, invalidates);
            if (check_pointers_ || check_escapes_) state.pointers.transfer(function_, element);
        };
        auto propagate = [&](const FunctionState& state, const clang::CFGBlock& successor) {
            auto& input = inputs[successor.getBlockID()];
            if (! input) {
                input = state;
                worklist.push_back(&successor);
            } else {
                const auto borrows_changed = merge_borrows(input->borrows, state.borrows);
                const auto owners_changed  = merge_owners(input->owners, state.owners);
                const auto objects_changed = check_objects_ && input->objects.merge(state.objects);
                const auto types_changed   = check_types_ && input->types.merge(state.types);
                const auto handles_changed = check_handles_ && input->frames.merge(state.frames);
                const auto captures_changed =
                    check_tasks_ && merge_captures(input->captures, state.captures);
                const auto alias_views_changed =
                    alias_recipe_ != nullptr &&
                    merge_returned_bindings(input->alias_views, state.alias_views);
                const auto pointers_changed =
                    (check_pointers_ || check_escapes_) && input->pointers.merge(state.pointers);
                const auto escapes_changed = check_escapes_ && input->escapes.merge(state.escapes);
                const auto ranges_changed =
                    bounds_ && std::erase_if(input->ranges, [&](const auto& item) {
                                   const auto it = state.ranges.find(item.first);
                                   return it == state.ranges.end() || it->second != item.second;
                               }) != 0;
                if (ranges_changed || borrows_changed || owners_changed || objects_changed ||
                    types_changed || handles_changed || captures_changed || alias_views_changed ||
                    pointers_changed || escapes_changed)
                    worklist.push_back(&successor);
            }
        };
        auto run_block = [&](const clang::CFGBlock& block, FunctionState* before_throw = nullptr) {
            auto state = *inputs[block.getBlockID()];
            for (const auto& point : events[block.getBlockID()]) {
                // Clang exposes EH edges for calls. A throwing constructor has a
                // CFG statement but needs a separate path to its lexical handler.
                if (! reporting_ && ! handlers.empty())
                    if (const auto statement = point.element.getAs<clang::CFGStmt>(); statement)
                        if (const auto handler = handlers.find(statement->getStmt());
                            handler != handlers.end() && handler->second != &cfg->getExit())
                            propagate(state, *handler->second);
                if (before_throw != nullptr && &point == &events[block.getBlockID()].back())
                    *before_throw = state;
                const auto checks_write = [&](const Place& place, auto location) {
                    record_alias_write(state, place, location);
                    permission_access(state.borrows, place, nullptr, true, location);
                };
                const auto invalidates = [&](const Place& place, auto location) {
                    checks_write(place, location);
                    invalidate(state.borrows, place, location);
                    if (check_tasks_) expire_captures(state, place, location);
                };
                const auto report = [&](SafetyProblem problem, auto location, auto related) {
                    diagnose(problem, location, related);
                };
                if (const auto found = live_at_point_.find(&point); found != live_at_point_.end())
                    live_ = &found->second;
                else
                    live_ = &empty_live_;
                if (check_objects_) {
                    state.objects.transfer(function_, point.element, invalidates, report);
                    state.objects.apply_summary(
                        function_,
                        point.element,
                        effect_index_,
                        false,
                        [&](const Place& place, auto location) {
                            invalidates(place, location);
                            if (check_types_) state.types.forget(place);
                        },
                        report);
                }
                if (check_handles_)
                    state.frames.transfer(function_, point.element, invalidates, report);
                const auto handled_call =
                    check_types_ &&
                    state.types.transfer(
                        function_, point.element, invalidates, checks_write, report, sema_);
                auto pointer_writes = std::vector<std::pair<Place, PlaceSet>> {};
                if (check_escapes_)
                    state.escapes.transfer(
                        function_,
                        point.element,
                        state.pointers,
                        [&](const clang::Expr* expression) {
                            auto sources = PlaceSet {};
                            for (const auto& borrow : origins(state, expression))
                                if (borrow.owner) sources.merge({ { borrow.owner } });
                            return sources;
                        },
                        report,
                        effect_index_,
                        escape_recipe_ != nullptr,
                        reporting_ ? escape_recipe_ : nullptr,
                        [&](const Place& slot, PlaceSet sources) {
                            sources.merge(state.pointers.value_at(slot));
                            pointer_writes.emplace_back(slot, std::move(sources));
                        },
                        [&](const Place& target, std::optional<BorrowInput> write) {
                            update_borrows(state, target, write);
                        });
                for (const auto& event : point.events) {
                    if (const auto found = live_at_event_.find(&event);
                        found != live_at_event_.end())
                        live_ = &found->second;
                    else
                        live_ = &empty_live_;
                    transfer(state, event, uses_owner, handled_call);
                }
                if (check_pointers_ || check_escapes_)
                    state.pointers.transfer(
                        function_, point.element, [&](const clang::Expr* expression) {
                            return check_escapes_
                                       ? state.escapes.pointer_field_origins(
                                             function_, expression, state.pointers, effect_index_)
                                       : PlaceSet {};
                        });
                for (const auto& [slot, sources] : pointer_writes)
                    state.pointers.merge_output(function_, slot, sources);
            }
            return state;
        };
        while (! worklist.empty()) {
            const auto* block = worklist.back();
            worklist.pop_back();
            auto before_throw = std::optional<FunctionState> {};
            if (options.AddEHEdges && block->succ_size() >= 2 &&
                exceptional_call_edge(*block, *block->succ_rbegin(), cfg->getExit()))
                before_throw.emplace();
            auto        state = run_block(*block, before_throw ? &*before_throw : nullptr);
            const auto* condition =
                block->succ_size() == 2 && block->getTerminatorStmt() != nullptr
                    ? llvm::dyn_cast_or_null<clang::Expr>(block->getTerminatorCondition())
                    : nullptr;
            for (const auto& adjacent : block->succs()) {
                const auto* successor = adjacent.getReachableBlock();
                if (successor == nullptr) continue;
                if (before_throw && exceptional_call_edge(*block, adjacent, cfg->getExit())) {
                    if (! can_unwind(block->back())) continue;
                    auto unwinding = std::move(*before_throw);
                    if (check_types_) unwinding.types = state.types;
                    recover(unwinding, block->back());
                    if (check_escapes_) {
                        unwinding.escapes.merge(state.escapes);
                        unwinding.pointers.merge(state.pointers);
                    }
                    propagate(unwinding, *successor);
                } else if ((check_types_ || check_handles_) && condition != nullptr) {
                    auto       branch    = state;
                    const bool true_edge = &adjacent == &*block->succ_begin();
                    if ((! check_types_ || branch.types.refine(function_, condition, true_edge)) &&
                        (! check_handles_ || branch.frames.refine(function_, condition, true_edge)))
                        propagate(branch, *successor);
                } else {
                    propagate(state, *successor);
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

auto extract_alias_effects(const clang::FunctionDecl& function,
                           const clang::CFG&          cfg,
                           EffectRecipe&              recipe) -> bool {
    if (! can_have_aliased_parameters(function)) return false;
    recipe.aliases.emplace();
    auto tracks_borrow = false;
    auto visited       = llvm::SmallBitVector(cfg.getNumBlockIDs());
    auto pending       = std::vector<const clang::CFGBlock*> { &cfg.getEntry() };
    while (! pending.empty()) {
        const auto* block = pending.back();
        pending.pop_back();
        if (visited[block->getBlockID()]) continue;
        visited.set(block->getBlockID());
        for (const auto& edge : block->succs())
            if (const auto* next = edge.getReachableBlock()) pending.push_back(next);
        for (const auto& element : *block) {
            auto item = element.getAs<clang::CFGStmt>();
            if (! item) continue;
            const auto* statement = item->getStmt();
            if (const auto* declarations = llvm::dyn_cast<clang::DeclStmt>(statement))
                for (const auto* declaration : declarations->decls())
                    if (const auto* variable = llvm::dyn_cast<clang::VarDecl>(declaration))
                        tracks_borrow |=
                            variable->hasLocalStorage() && (native_borrow(variable->getType()) ||
                                                            is_borrowed(variable->getType()));
            const auto call = call_from(*statement);
            if (call.function == nullptr || ! can_have_aliased_parameters(*call.function)) continue;
            auto effect = alias_call(function, call);
            if (effect.arguments.size() < 2) continue;
            const auto root = effect.arguments.begin()->second.root;
            if (std::ranges::any_of(effect.arguments, [&](const auto& argument) {
                    return argument.second.root != root;
                }))
                recipe.alias_calls.push_back(std::move(effect));
        }
    }
    return tracks_borrow;
}

auto extract_flow_effects(const clang::FunctionDecl& function,
                          const clang::CFG&          cfg,
                          EffectRecipe&              recipe) -> void {
    const auto aliases = extract_alias_effects(function, cfg, recipe);
    if (has_escape_operations(function)) recipe.escapes.emplace();
    if (! aliases && ! recipe.escapes) return;
    const auto index = EffectIndex {};
    FunctionAnalysis(
        function,
        index,
        nullptr,
        [](SafetyProblem, clang::SourceLocation, clang::SourceLocation) {
        },
        aliases ? &recipe : nullptr,
        recipe.escapes ? &*recipe.escapes : nullptr)
        .run(true, aliases, &cfg);
}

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

auto check_function_effects(const clang::FunctionDecl& function,
                            bool                       creates_borrow,
                            bool                       uses_owner,
                            const EffectIndex&         effects,
                            const clang::Sema&         sema,
                            const BorrowBounds*        bounds,
                            SafetyDiagnostic           diagnose) -> void {
    FunctionAnalysis(function, effects, &sema, diagnose)
        .run(creates_borrow, uses_owner, nullptr, bounds);
}

} // namespace safety_plugin
