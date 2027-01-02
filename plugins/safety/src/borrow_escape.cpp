module safety;

import std;
import lito.plugin;
import :borrow;
import :borrow_escape;
import :effects;
import :lifetimes;
import :local_pointers;
import :place;

namespace safety_plugin
{

auto borrow_path_prefix(const EscapePath& prefix, const EscapePath& path) -> bool {
    return prefix.size() <= path.size() &&
           std::equal(prefix.begin(), prefix.end(), path.begin(), [](const auto& a, const auto& b) {
               return a == b || (a == "i" && b.starts_with('i')) ||
                      (b == "i" && a.starts_with('i'));
           });
}

auto valid_borrow_payload(const clang::TemplateArgument& argument) -> bool {
    if (argument.getKind() == clang::TemplateArgument::Type) return true;
    return argument.getKind() == clang::TemplateArgument::Pack &&
           llvm::all_of(argument.pack_elements(), [](const auto& element) {
               return element.getKind() == clang::TemplateArgument::Type;
           });
}

auto borrow_payloads(clang::QualType type) -> std::optional<BorrowPayloads> {
    const auto* annotation = type_annotation(type, "safety::borrow_carrier");
    if (! annotation) return std::nullopt;
    if (! annotation->args_size()) return BorrowPayloads { .opaque = true };
    const auto* specialization =
        llvm::dyn_cast_or_null<clang::ClassTemplateSpecializationDecl>(type->getAsCXXRecordDecl());
    if (! specialization) return BorrowPayloads { .opaque = true };
    const auto&    arguments = specialization->getTemplateArgs();
    BorrowPayloads payloads;
    for (const auto* argument : annotation->args()) {
        const auto index = argument->getIntegerConstantExpr(specialization->getASTContext());
        if (! index || index->isNegative() || index->uge(arguments.size()))
            return BorrowPayloads { .opaque = true };
        const auto& payload = arguments.get(index->getZExtValue());
        if (! valid_borrow_payload(payload)) return BorrowPayloads { .opaque = true };
        if (payload.getKind() == clang::TemplateArgument::Pack) {
            for (const auto& element : payload.pack_elements())
                payloads.types.push_back(element.getAsType());
        } else {
            payloads.types.push_back(payload.getAsType());
        }
    }
    return payloads;
}

auto may_carry_borrow(const clang::ASTContext& context, clang::QualType type) -> bool {
    // A recursive carrier can refer back to itself through its payload. Visit each
    // type once so a deeply nested owned value never becomes a borrow by depth alone.
    llvm::SmallVector<clang::QualType, 8> pending { type };
    llvm::SmallVector<clang::QualType, 8> visited;
    while (! pending.empty()) {
        auto current = pending.pop_back_val();
        if (current.isNull() || current->isDependentType()) continue;
        if (current->isPointerType() || current->isReferenceType()) return true;
        if (const auto* array = context.getAsArrayType(current)) {
            pending.push_back(array->getElementType());
            continue;
        }
        const auto* record = current->getAsCXXRecordDecl();
        if (! record) continue;
        auto canonical = current.getCanonicalType().getUnqualifiedType();
        if (llvm::is_contained(visited, canonical)) continue;
        visited.push_back(canonical);
        if (is_borrowed(current)) return true;
        if (const auto payloads = borrow_payloads(current)) {
            if (payloads->opaque) return true;
            pending.append(payloads->types.begin(), payloads->types.end());
            continue;
        }
        record = record->getDefinition();
        if (! record) continue;
        if (record->isLambda()) return true;
        if (! record->isAggregate()) continue;
        for (const auto& base : record->bases()) pending.push_back(base.getType());
        for (const auto* field : record->fields()) pending.push_back(field->getType());
    }
    return false;
}

auto element_access(const clang::FunctionDecl& function) -> ElementAccess {
    const auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(&function);
    if (! method || ! method->isImplicitObjectMemberFunction()) return {};
    const auto read = [&](const clang::FunctionDecl& declaration) -> ElementAccess {
        for (const auto* attr : declaration.specific_attrs<clang::AnnotateAttr>()) {
            const auto name = attr->getAnnotation();
            if (name == "safety::borrow_element") return { ElementOperation::Read };
            if (name == "safety::borrow_clear") return { ElementOperation::Clear };
            if (name != "safety::borrow_append" || attr->args_size() != 1) continue;
            const auto first =
                (*attr->args_begin())->getIntegerConstantExpr(function.getASTContext());
            if (first && ! first->isNegative() && first->ult(function.getNumParams()))
                return { ElementOperation::Append, static_cast<unsigned>(first->getZExtValue()) };
        }
        return {};
    };
    auto access = read(*method);
    if (access.operation == ElementOperation::None)
        if (const auto* pattern = method->getTemplateInstantiationPattern())
            access = read(*pattern);
    if (access.operation != ElementOperation::None &&
        ! may_carry_borrow(function.getASTContext(), method->getThisType()->getPointeeType()))
        return {};
    return access;
}

auto has_borrow_writes(const clang::FunctionDecl& function, const EffectIndex& index) -> bool {
    if (! lifetime_captures(function).empty()) return true;
    const auto operation = element_access(function).operation;
    if (operation == ElementOperation::Append || operation == ElementOperation::Clear) return true;
    if (index.escapes.empty()) return false;
    const auto effect = index.escapes.find(effect_symbol(function));
    return effect != index.escapes.end() && ! effect->second.writes.empty();
}

namespace
{

const EscapePath element_path { "v:Element" };

auto captured_input(const clang::FunctionDecl& function, int slot) -> std::optional<EscapeOrigin> {
    const auto type =
        slot < 0 ? llvm::cast<clang::CXXMethodDecl>(function).getThisType()->getPointeeType()
                 : function.getParamDecl(static_cast<unsigned>(slot))->getType();
    const auto carried = ! type->isPointerType() &&
                         may_carry_borrow(function.getASTContext(), type.getNonReferenceType());
    if (slot >= 0 && ! carried && ! type->isPointerType() && ! type->isReferenceType())
        return std::nullopt;
    return EscapeOrigin { { slot, {} }, carried };
}

auto escape_value(const clang::Expr* expression) -> const clang::Expr* {
    if (expression == nullptr) return nullptr;
    expression = expression->IgnoreParenImpCasts();
    if (const auto* cleanup = llvm::dyn_cast<clang::ExprWithCleanups>(expression))
        return escape_value(cleanup->getSubExpr());
    if (const auto* temporary = llvm::dyn_cast<clang::MaterializeTemporaryExpr>(expression))
        return escape_value(temporary->getSubExpr());
    if (const auto* temporary = llvm::dyn_cast<clang::CXXBindTemporaryExpr>(expression))
        return escape_value(temporary->getSubExpr());
    if (const auto* cast = llvm::dyn_cast<clang::CastExpr>(expression);
        cast != nullptr && (cast->getCastKind() == clang::CK_NoOp ||
                            cast->getCastKind() == clang::CK_ConstructorConversion))
        return escape_value(cast->getSubExpr());
    if (const auto* call = llvm::dyn_cast<clang::CallExpr>(expression);
        call != nullptr && value_category_cast(*call))
        return escape_value(call->getArg(0));
    if (const auto* binary = llvm::dyn_cast<clang::BinaryOperator>(expression);
        binary != nullptr && binary->getOpcode() == clang::BO_Comma)
        return escape_value(binary->getRHS());
    return expression;
}

auto static_storage(const clang::VarDecl* variable) -> bool {
    return variable != nullptr && variable->hasGlobalStorage();
}

auto mentions_static_storage(const clang::Stmt* statement) -> bool {
    if (statement == nullptr || llvm::isa<clang::LambdaExpr>(statement)) return false;
    if (const auto* reference = llvm::dyn_cast<clang::DeclRefExpr>(statement);
        reference != nullptr &&
        static_storage(llvm::dyn_cast<clang::VarDecl>(reference->getDecl())))
        return true;
    if (const auto* member = llvm::dyn_cast<clang::MemberExpr>(statement);
        member != nullptr &&
        static_storage(llvm::dyn_cast<clang::VarDecl>(member->getMemberDecl())))
        return true;
    if (const auto* declarations = llvm::dyn_cast<clang::DeclStmt>(statement))
        for (const auto* declaration : declarations->decls())
            if (const auto* variable = llvm::dyn_cast<clang::VarDecl>(declaration);
                static_storage(variable) && variable->hasInit())
                return true;
    return llvm::any_of(statement->children(), mentions_static_storage);
}

auto shorter_lifetime(const clang::FunctionDecl& function, const Place& source, bool static_sink)
    -> bool {
    if (source.temporary != nullptr)
        return source.temporary->getStorageDuration() == clang::SD_Automatic ||
               source.temporary->getStorageDuration() == clang::SD_FullExpression;
    if (source.root == &function) return static_sink;
    const auto* variable = llvm::dyn_cast_or_null<clang::VarDecl>(source.root);
    if (variable == nullptr || static_storage(variable) || ! variable->hasLocalStorage())
        return false;
    if (static_sink) return true;
    return variable->getDeclContext() == &function && ! variable->getType()->isReferenceType();
}

auto origin_site(const Place& place) -> clang::SourceLocation {
    if (place.root != nullptr) return place.root->getLocation();
    return place.temporary != nullptr ? place.temporary->getBeginLoc() : clang::SourceLocation {};
}

constexpr std::size_t max_path       = 16;
constexpr std::size_t max_call_depth = 4;

auto declared_path(const clang::Expr& expression) -> std::optional<EscapePath> {
    const auto* value = &expression;
    if (const auto* constant = llvm::dyn_cast<clang::ConstantExpr>(value))
        value = constant->getSubExpr();
    const auto* literal = llvm::dyn_cast<clang::StringLiteral>(value->IgnoreParenImpCasts());
    if (literal == nullptr || ! literal->isOrdinary()) return std::nullopt;
    auto path      = EscapePath {};
    auto remaining = literal->getString();
    if (remaining.ends_with(".")) return std::nullopt;
    while (! remaining.empty()) {
        const auto [part, rest] = remaining.split('.');
        if (part.empty() || path.size() == max_path || ! llvm::all_of(part, [](char ch) {
                return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                       (ch >= '0' && ch <= '9') || ch == '_';
            }))
            return std::nullopt;
        path.push_back("v:" + part.str());
        remaining = rest;
    }
    return path;
}

auto join_path(EscapePath& first, const EscapePath& second) -> void {
    if (first.size() + second.size() > max_path)
        first.clear();
    else
        first.append_range(second);
}

auto merge_value(EscapeValueRecipe& target, EscapeValueRecipe incoming) -> void {
    target.direct.merge(incoming.direct);
    for (auto& call : incoming.calls)
        if (! llvm::is_contained(target.calls, call)) target.calls.push_back(std::move(call));
    target.unknown |= incoming.unknown;
}

auto bounded_call(const EscapeCall& call, std::size_t depth) -> bool {
    return depth != 0 && llvm::all_of(call.carried, [&](const auto& input) {
               return llvm::all_of(input.second.calls, [&](const auto& nested) {
                   return bounded_call(nested, depth - 1);
               });
           });
}

auto active_call(const Call& call) -> bool {
    if (call.function == nullptr) return false;
    const auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(call.function);
    return method == nullptr || ! method->isVirtual();
}

auto may_have_external_storage(const clang::FunctionDecl& function) -> bool {
    const auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(&function);
    return (method != nullptr && method->isImplicitObjectMemberFunction()) ||
           llvm::any_of(function.parameters(), [](const auto* parameter) {
               const auto type = parameter->getType();
               return type->isReferenceType() || type->isPointerType();
           });
}

auto retained_parameter(const clang::FunctionDecl& function, unsigned slot) -> bool {
    const auto declared = [slot](const clang::FunctionDecl& declaration) {
        return slot < declaration.getNumParams() &&
               llvm::any_of(
                   declaration.getParamDecl(slot)->specific_attrs<clang::AnnotateAttr>(),
                   [](const auto* attr) {
                       return attr->getAnnotation() == retains_annotation;
                   });
    };
    if (llvm::any_of(function.redecls(), [&](const auto* decl) {
            return declared(*decl);
        }))
        return true;
    const auto* pattern = function.getTemplateInstantiationPattern();
    return pattern != nullptr && pattern != &function &&
           llvm::any_of(pattern->redecls(), [&](const auto* decl) {
               return declared(*decl);
           });
}

auto mentions_escape_call(const clang::Stmt* statement, const EffectIndex* index) -> bool {
    if (statement == nullptr || llvm::isa<clang::LambdaExpr>(statement)) return false;
    if (llvm::isa<clang::CallExpr, clang::CXXConstructExpr>(statement)) {
        const auto call = call_from(*statement);
        if (active_call(call)) {
            if (! lifetime_captures(*call.function).empty() ||
                element_access(*call.function).operation != ElementOperation::None)
                return true;
            for (unsigned slot = 0; slot < call.function->getNumParams(); ++slot)
                if (retained_parameter(*call.function, slot)) return true;
            if (index != nullptr && ! index->escapes.empty()) {
                const auto effect = index->escapes.find(effect_symbol(*call.function));
                if (effect != index->escapes.end() &&
                    (! effect->second.returned.empty() || ! effect->second.writes.empty()))
                    return true;
            }
        }
    }
    return llvm::any_of(statement->children(), [&](const auto* child) {
        return mentions_escape_call(child, index);
    });
}

auto formal_storage(const clang::FunctionDecl& function,
                    const clang::Expr*         expression,
                    bool                       pointer) -> std::optional<RelativePlace> {
    const auto* value = escape_value(expression);
    if (value == nullptr) return std::nullopt;
    if (llvm::isa<clang::CXXThisExpr>(value)) return RelativePlace { -1, {} };
    if (const auto* reference = llvm::dyn_cast<clang::DeclRefExpr>(value)) {
        const auto* parameter = llvm::dyn_cast<clang::ParmVarDecl>(reference->getDecl());
        if (parameter == nullptr || parameter->getDeclContext() != &function ||
            (pointer ? ! parameter->getType()->isPointerType()
                     : ! parameter->getType()->isReferenceType()))
            return std::nullopt;
        return RelativePlace { static_cast<int>(parameter->getFunctionScopeIndex()), {} };
    }
    if (const auto* unary = llvm::dyn_cast<clang::UnaryOperator>(value)) {
        if ((pointer && unary->getOpcode() == clang::UO_AddrOf) ||
            (! pointer && unary->getOpcode() == clang::UO_Deref))
            return formal_storage(function, unary->getSubExpr(), ! pointer);
    }
    if (pointer) return std::nullopt;
    if (const auto* member = llvm::dyn_cast<clang::MemberExpr>(value)) {
        const auto* field = llvm::dyn_cast<clang::FieldDecl>(member->getMemberDecl());
        if (field == nullptr || field->getType()->isReferenceType()) return std::nullopt;
        auto base = formal_storage(function, member->getBase(), member->isArrow());
        auto path = effect_path({ Projection { .field = field } });
        if (! base || ! path) return std::nullopt;
        join_path(base->path, *path);
        return base;
    }
    if (const auto* element = llvm::dyn_cast<clang::ArraySubscriptExpr>(value)) {
        const auto* base  = element->getBase()->IgnoreParenImpCasts();
        const auto  index = element->getIdx()->getIntegerConstantExpr(function.getASTContext());
        if (! base->getType()->isArrayType())
            return index && index->isZero() ? formal_storage(function, base, true) : std::nullopt;
        auto source = formal_storage(function, base, false);
        if (! source) return std::nullopt;
        auto projection = Projection {};
        if (index && ! index->isNegative() && index->getActiveBits() <= 64)
            projection.index = index->getZExtValue();
        if (auto path = effect_path({ projection })) join_path(source->path, *path);
        return source;
    }
    return std::nullopt;
}

auto output_root(const clang::FunctionDecl& function, const Place& place)
    -> std::optional<RelativePlace> {
    if (place.root == &function) return relative_source(function, place);
    const auto* parameter = llvm::dyn_cast_or_null<clang::ParmVarDecl>(place.root);
    if (parameter == nullptr || ! parameter->getType()->isReferenceType()) return std::nullopt;
    return relative_source(function, place);
}

auto argument_uses_pointer(const Call& call, int slot) -> bool {
    if (slot < 0) return call.receiver != nullptr && call.receiver->getType()->isPointerType();
    return call.function->getParamDecl(static_cast<unsigned>(slot))->getType()->isPointerType();
}

auto writable_carrier(const Call& call, int slot) -> clang::QualType {
    if (slot < 0) {
        const auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(call.function);
        if (method != nullptr && method->isImplicitObjectMemberFunction() && ! method->isConst())
            return method->getThisType()->getPointeeType();
        return {};
    }
    const auto type = call.function->getParamDecl(static_cast<unsigned>(slot))->getType();
    if (type->isPointerType() || type->isReferenceType()) return type->getPointeeType();
    return {};
}

auto root_type(const clang::FunctionDecl& function, const Place& place) -> clang::QualType {
    if (place.root == &function) {
        const auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(&function);
        if (method != nullptr) return method->getThisType()->getPointeeType();
    }
    if (place.root != nullptr) return place.root->getType().getNonReferenceType();
    return place.temporary == nullptr ? clang::QualType {} : place.temporary->getType();
}

auto storage_type(const clang::FunctionDecl& function, const Place& place) -> clang::QualType {
    auto type = root_type(function, place);
    for (const auto& part : place.path) {
        if (part.field != nullptr) {
            type = part.field->getType();
        } else if (! type.isNull()) {
            const auto* array = function.getASTContext().getAsArrayType(type);
            type              = array == nullptr ? clang::QualType {} : array->getElementType();
        }
    }
    return type;
}

struct LifetimePath {
    EscapePath      path;
    clang::QualType type;
};

auto lifetime_paths(clang::QualType type, const std::string& lifetime)
    -> std::vector<LifetimePath> {
    if (lifetime.empty()) return { { {}, type } };
    std::vector<LifetimePath> paths;
    const auto*               record = type.isNull() ? nullptr : type->getAsCXXRecordDecl();
    if (record != nullptr && (record = record->getDefinition()) != nullptr)
        for (const auto* field : record->fields())
            if (field_lifetime(*field) == lifetime)
                if (auto path = effect_path({ Projection { .field = field } }))
                    paths.push_back({ std::move(*path), field->getType() });
    return paths;
}

auto lifetime_transfers(const clang::FunctionDecl&   function,
                        std::vector<LifetimeBinding> bindings = {}) -> EscapeFacts {
    const auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(&function);
    const auto* ctor   = llvm::dyn_cast<clang::CXXConstructorDecl>(&function);
    const auto  owner  = method != nullptr && method->isImplicitObjectMemberFunction()
                             ? method->getThisType()->getPointeeType()
                             : clang::QualType {};
    const auto& ast    = function.getASTContext();
    const auto  result = ctor ? ctor->getThisType()->getPointeeType() : function.getReturnType();
    if (bindings.empty()) {
        if (ctor && ctor->isCopyOrMoveConstructor()) return {};
        auto targets = lifetime_params(result);
        if (targets.empty()) {
            if (ctor) return {};
            const auto named = [](const auto* parameter) {
                return ! lifetime_params(parameter->getType().getNonReferenceType()).empty();
            };
            if (lifetime_params(owner).empty() && ! llvm::any_of(function.parameters(), named))
                return {};
            targets.emplace_back();
        }
        if (! may_carry_borrow(ast, result) || (! ctor && has_lifetimebound_source(function)))
            return {};
        for (const auto& target : targets) {
            if (! ctor && ! owner.isNull()) bindings.push_back({ target, -1, {} });
            for (const auto* parameter : function.parameters())
                if (may_carry_borrow(ast, parameter->getType()))
                    bindings.push_back(
                        { target, static_cast<int>(parameter->getFunctionScopeIndex()), {} });
        }
    }
    EscapeFacts facts;
    for (const auto& binding : bindings) {
        const auto slot = binding.source;
        for (const auto& [target, output] : lifetime_paths(result, binding.target)) {
            if (slot == -1) {
                if (binding.lifetime.empty()) facts.insert({ target, { { -1, {} }, false } });
                for (const auto& source : lifetime_paths(owner, binding.lifetime))
                    facts.insert({ target, { { -1, source.path }, true } });
            } else {
                const auto type = function.getParamDecl(static_cast<unsigned>(slot))->getType();
                const auto carries =
                    ! type->isPointerType() && may_carry_borrow(ast, type.getNonReferenceType());
                if (carries) facts.insert({ target, { { slot, {} }, true } });
                if (! carries || (type->isReferenceType() &&
                                  (output->isReferenceType() || output->isPointerType())))
                    facts.insert({ target, { { slot, {} }, false } });
            }
        }
    }
    return facts;
}

} // namespace

auto lock_guard_access(const clang::FunctionDecl& function) -> bool {
    const auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(&function);
    return method && method->isImplicitObjectMemberFunction() && method->getNumParams() == 0 &&
           (method->getOverloadedOperator() == clang::OO_Star ||
            method->getOverloadedOperator() == clang::OO_Arrow) &&
           type_annotation(method->getThisType()->getPointeeType(), "safety::lock_guard");
}

auto borrow_transfer(const clang::FunctionDecl& function, const clang::AnnotateAttr& annotation)
    -> std::optional<EscapeFact> {
    const bool carried = annotation.getAnnotation() == "safety::borrow_transfer";
    if ((! carried && annotation.getAnnotation() != "safety::borrow_storage") ||
        annotation.args_size() != 3)
        return std::nullopt;
    const auto args = annotation.args_begin();
    if ((*args)->isValueDependent()) return std::nullopt;
    const auto slot = (*args)->getIntegerConstantExpr(function.getASTContext());
    if (! slot || ! slot->isSignedIntN(32)) return std::nullopt;
    const auto  root     = static_cast<int>(slot->getSExtValue());
    const auto* method   = llvm::dyn_cast<clang::CXXMethodDecl>(&function);
    const bool  receiver = method && method->isImplicitObjectMemberFunction();
    if (root < (receiver ? -1 : 0) || root >= static_cast<int>(function.getNumParams()))
        return std::nullopt;
    auto from = declared_path(**(args + 1));
    auto to   = declared_path(**(args + 2));
    if (! from || ! to) return std::nullopt;
    return EscapeFact { std::move(*to), { { root, std::move(*from) }, carried } };
}

auto declared_borrow_transfers(const clang::FunctionDecl& function) -> EscapeFacts {
    if (has_lifetime_contract(function))
        return lifetime_transfers(function, lifetime_bindings(function));
    if (llvm::isa<clang::CXXConstructorDecl>(function)) {
        EscapeFacts facts;
        for (const auto& capture : lifetime_captures(function))
            if (capture.target == -1)
                if (auto input = captured_input(function, capture.source))
                    facts.insert({ {}, *input });
        if (! facts.empty()) return facts;
        return lifetime_transfers(function);
    }
    if (element_access(function).operation == ElementOperation::Read)
        return { EscapeFact { {}, { { -1, element_path }, true } } };
    if (lock_guard_access(function)) return { EscapeFact { {}, { { -1, {} }, false } } };
    const auto*        pattern = function.getTemplateInstantiationPattern();
    std::optional<int> pack;
    if (pattern && pattern->getNumParams()) {
        auto last = pattern->getNumParams() - 1;
        if (pattern->getParamDecl(last)->isParameterPack()) pack = static_cast<int>(last);
    }
    auto       facts = EscapeFacts {};
    const auto read  = [&](const clang::FunctionDecl& source) {
        for (const auto* annotation : source.specific_attrs<clang::AnnotateAttr>()) {
            auto fact = borrow_transfer(function, *annotation);
            if (! fact) continue;
            facts.insert(*fact);
            if (! pack || fact->origin.input.root != *pack) continue;
            // One declared trailing pack represents every expanded argument.
            for (auto slot = *pack + 1; slot < static_cast<int>(function.getNumParams()); ++slot) {
                fact->origin.input.root = slot;
                facts.insert(*fact);
            }
        }
    };
    for (const auto* declaration : function.redecls()) read(*declaration);
    if (facts.empty() && pattern != nullptr && pattern != &function &&
        (pattern->getNumParams() == function.getNumParams() || pack.has_value()))
        for (const auto* declaration : pattern->redecls()) read(*declaration);
    if (! facts.empty() && ! may_carry_borrow(function.getASTContext(), function.getReturnType()))
        return {};
    return facts;
}

auto borrow_transfers(const clang::FunctionDecl& function, const EffectIndex& index)
    -> EscapeFacts {
    auto facts = declared_borrow_transfers(function);
    if (! facts.empty() || ! active_call({ &function }) ||
        ! may_carry_borrow(function.getASTContext(), function.getReturnType()))
        return facts;
    if (! index.escapes.empty()) {
        const auto summary = index.escapes.find(effect_symbol(function));
        if (summary == index.escapes.end()) return lifetime_transfers(function);
        for (const auto& fact : summary->second.returned)
            if (fact.origin.carried) facts.insert(fact);
        if (! summary->second.unknown) return facts;
    }
    facts.merge(lifetime_transfers(function));
    return facts;
}

auto visit_borrow_initializers(const clang::ASTContext& ast,
                               const clang::Expr&       value,
                               BorrowInitializer        visit) -> bool {
    auto        inits       = llvm::ArrayRef<clang::Expr*> {};
    const auto* union_field = static_cast<const clang::FieldDecl*>(nullptr);
    if (const auto* list = llvm::dyn_cast<clang::InitListExpr>(&value)) {
        if (const auto* semantic = list->getSemanticForm()) list = semantic;
        inits       = list->inits();
        union_field = list->getInitializedFieldInUnion();
    } else if (const auto* list = llvm::dyn_cast<clang::CXXParenListInitExpr>(&value)) {
        inits       = list->getInitExprs();
        union_field = list->getInitializedFieldInUnion();
    } else {
        return false;
    }
    if (const auto* array = ast.getAsArrayType(value.getType())) {
        for (unsigned i = 0; i < inits.size(); ++i)
            visit(inits[i], array->getElementType(), Projection { .index = i });
    } else if (const auto* record = value.getType()->getAsCXXRecordDecl()) {
        if (union_field != nullptr) {
            if (! inits.empty())
                visit(inits.front(), union_field->getType(), Projection { .field = union_field });
        } else {
            unsigned index = 0;
            for (const auto& base : record->bases()) {
                if (index >= inits.size()) break;
                visit(inits[index++], base.getType(), {});
            }
            for (const auto* field : record->fields()) {
                if (field->isUnnamedBitField()) continue;
                if (index >= inits.size()) break;
                visit(inits[index++], field->getType(), Projection { .field = field });
            }
        }
    }
    return true;
}

auto has_escape_operations(const clang::FunctionDecl& function, const EffectIndex* index) -> bool {
    const auto& context = function.getASTContext();
    if (may_carry_borrow(context, function.getReturnType()) ||
        mentions_static_storage(function.getBody()) || may_have_external_storage(function))
        return true;
    if (mentions_escape_call(function.getBody(), index)) return true;
    if (index != nullptr) return false;
    return llvm::any_of(function.parameters(), [&](const auto* parameter) {
        return may_carry_borrow(context, parameter->getType());
    });
}

auto BorrowEscapes::origin_for(const clang::FunctionDecl& function, const Source& source)
    -> std::optional<EscapeOrigin> {
    if (const auto* symbolic = std::get_if<EscapeOrigin>(&source.origin)) return *symbolic;
    const auto* borrowed = std::get_if<BorrowedPlace>(&source.origin);
    if (borrowed == nullptr) return std::nullopt;
    const auto& place = borrowed->place;
    if (auto output = output_root(function, place)) return EscapeOrigin { std::move(*output) };
    if (! borrowed->caller_storage) return std::nullopt;
    auto relative = relative_source(function, place);
    if (! relative) return std::nullopt;
    return EscapeOrigin { std::move(*relative), is_borrowed(place.root->getType()) };
}

auto BorrowEscapes::prefix(Value& value, const EscapePath& path) -> void {
    if (path.empty()) return;
    for (auto& source : value) {
        auto joined = path;
        join_path(joined, source.path);
        source.path = std::move(joined);
    }
}

auto BorrowEscapes::select(Value value, const EscapePath& path) -> Value {
    if (path.empty()) return value;
    std::erase_if(value, [&](auto& source) {
        if (borrow_path_prefix(path, source.path)) {
            source.path.erase(source.path.begin(), source.path.begin() + path.size());
            return false;
        }
        if (! borrow_path_prefix(source.path, path)) return true;
        auto remainder = EscapePath(path.begin() + source.path.size(), path.end());
        source.path.clear();
        if (auto* symbolic = std::get_if<EscapeOrigin>(&source.origin);
            symbolic != nullptr && symbolic->carried) {
            join_path(symbolic->input.path, remainder);
            return false;
        }
        if (auto* call = std::get_if<EscapeCall>(&source.origin)) {
            join_path(call->select, remainder);
            return false;
        }
        return true;
    });
    return value;
}

auto BorrowEscapes::recipe_for(const clang::FunctionDecl& function, const Value& value)
    -> EscapeValueRecipe {
    auto recipe = EscapeValueRecipe {};
    for (const auto& source : value) {
        if (auto origin = origin_for(function, source)) {
            recipe.direct.insert({ source.path, std::move(*origin) });
        } else if (const auto* edge = std::get_if<EscapeCall>(&source.origin)) {
            if (! bounded_call(*edge, max_call_depth)) {
                recipe.unknown = true;
                continue;
            }
            auto call = *edge;
            auto path = source.path;
            join_path(path, call.prefix);
            call.prefix = std::move(path);
            if (! llvm::is_contained(recipe.calls, call)) recipe.calls.push_back(std::move(call));
        }
    }
    return recipe;
}

auto BorrowEscapes::merge(const BorrowEscapes& incoming) -> bool {
    auto size = bindings_.size();
    for (const auto& binding : incoming.bindings_)
        if (! llvm::is_contained(bindings_, binding)) bindings_.push_back(binding);
    return bindings_.size() != size;
}

auto BorrowEscapes::initialize(const clang::FunctionDecl& function) -> void {
    const auto& context = function.getASTContext();
    const auto  seed    = [&](Place destination, int root, clang::QualType type, bool carried) {
        auto       place     = destination;
        auto       remaining = 32u;
        const auto walk      = [&](auto&& self, clang::QualType shape, unsigned depth) -> void {
            if (! may_carry_borrow(context, shape)) return;
            const auto* record = shape->getAsCXXRecordDecl();
            if (depth > 0 && remaining > 0 && record != nullptr && ! is_borrowed(shape) &&
                ! record->isLambda() && record->getDefinition() != nullptr &&
                record->getDefinition()->isAggregate() &&
                record->getDefinition()->getNumBases() == 0) {
                for (const auto* field : record->getDefinition()->fields()) {
                    if (field->isUnnamedBitField()) continue;
                    place.path.push_back({ .field = field });
                    self(self, field->getType(), depth - 1);
                    place.path.pop_back();
                    if (remaining == 0) break;
                }
                if (remaining != 0) return;
            } else if (depth > 0 && remaining > 0) {
                if (const auto* array = context.getAsArrayType(shape)) {
                    const auto* fixed = context.getAsConstantArrayType(shape);
                    if (fixed != nullptr && fixed->getSize().getLimitedValue() <= remaining) {
                        const auto count = fixed->getSize().getLimitedValue();
                        for (std::uint64_t i = 0; i < count; ++i) {
                            place.path.push_back({ .index = i });
                            self(self, array->getElementType(), depth - 1);
                            place.path.pop_back();
                            if (remaining == 0) break;
                        }
                        if (remaining != 0) return;
                    } else {
                        place.path.push_back({});
                        self(self, array->getElementType(), depth - 1);
                        place.path.pop_back();
                        return;
                    }
                }
            }
            if (remaining > 0) --remaining;
            if (auto path = effect_path(place.path))
                bindings_.push_back(
                    { place, { {}, EscapeOrigin { { root, std::move(*path) }, carried } } });
        };
        walk(walk, type, 8);
    };
    for (const auto* parameter : function.parameters())
        seed({ parameter, {} },
             static_cast<int>(parameter->getFunctionScopeIndex()),
             parameter->getType().getNonReferenceType(),
             ! parameter->getType()->isPointerType());
    if (const auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(&function);
        method != nullptr && method->isImplicitObjectMemberFunction() &&
        ! (llvm::isa<clang::CXXConstructorDecl>(method) && has_lifetime_contract(function)))
        seed({ &function, {} }, -1, method->getThisType()->getPointeeType(), true);
}

auto BorrowEscapes::read(const Place& place) const -> Value {
    Value result;
    auto  queried = effect_path(place.path);
    if (! queried) return result;
    for (const auto& binding : bindings_) {
        if (binding.destination.root != place.root ||
            binding.destination.temporary != place.temporary)
            continue;
        auto selection = effect_path(binding.destination.path);
        if (! selection) continue;
        Value value { binding.source };
        prefix(value, *selection);
        result.append_range(select(std::move(value), *queried));
    }
    return result;
}

// A mixin's implicit object conversion can hide the annotated derived carrier.
static auto carried_type(const clang::Expr* expression, int slot) -> clang::QualType {
    const auto type = expression->getType();
    if (slot != -1 || type->isPointerType()) return type;
    const auto* cast = llvm::dyn_cast<clang::ImplicitCastExpr>(expression->IgnoreParens());
    if (! cast || (cast->getCastKind() != clang::CK_DerivedToBase &&
                   cast->getCastKind() != clang::CK_UncheckedDerivedToBase))
        return type;
    const auto derived = cast->IgnoreParenImpCasts()->getType();
    return is_borrowed(derived) || type_annotation(derived, "safety::borrow_carrier") ? derived
                                                                                      : type;
}

auto BorrowEscapes::make_call(const Context& context, const Call& call) const -> EscapeCall {
    auto result = EscapeCall { .symbol = effect_symbol(*call.function) };
    for (int slot = -1; slot < static_cast<int>(call.function->getNumParams()); ++slot) {
        const auto* expression = argument_for(call, slot);
        if (expression == nullptr) continue;
        const auto pointer   = argument_uses_pointer(call, slot);
        auto       positions = pointer ? context.pointers.pointer(context.function, expression)
                                       : context.pointers.storage(context.function, expression);
        // A pointer passed by value names its pointee here. A reference argument names its slot.
        const auto external =
            slot < 0 || pointer ||
            call.function->getParamDecl(static_cast<unsigned>(slot))->getType()->isReferenceType();
        if (external) {
            if (positions.unknown)
                if (auto formal = formal_storage(context.function, expression, pointer)) {
                    result.storage[slot].insert(*formal);
                    result.outputs[slot].insert(std::move(*formal));
                }
            for (const auto& place : positions.places) {
                if (auto formal = output_root(context.function, place)) {
                    result.storage[slot].insert(*formal);
                    result.outputs[slot].insert(std::move(*formal));
                } else if (static_storage(llvm::dyn_cast_or_null<clang::VarDecl>(place.root))) {
                    result.outputs[slot].insert(std::nullopt);
                }
            }
        }
        const auto type = carried_type(expression, slot);
        if (! may_carry_borrow(context.function.getASTContext(), type)) continue;
        auto value = recipe_for(context.function, collect(context, expression, type));
        if (! value.direct.empty() || ! value.calls.empty() || value.unknown)
            result.carried.emplace(slot, std::move(value));
    }
    return result;
}

auto BorrowEscapes::instantiate(const Context&    context,
                                const Call&       call,
                                const EscapeFact& fact) const -> Value {
    const auto  slot       = fact.origin.input.root;
    const auto* expression = argument_for(call, slot);
    if (expression == nullptr) return {};
    if (fact.origin.carried) {
        Value value;
        if (slot == -1 && expression->getType()->isPointerType()) {
            for (const auto& base : context.pointers.pointer(context.function, expression).places)
                value.append_range(read(base));
        } else {
            value = collect(context, expression, carried_type(expression, slot));
        }
        value = select(std::move(value), fact.origin.input.path);
        prefix(value, fact.path);
        return value;
    }
    const auto pointer = argument_uses_pointer(call, slot);
    auto       targets = pointer ? context.pointers.pointer(context.function, expression)
                                 : context.pointers.storage(context.function, expression);
    auto       type    = expression->getType();
    if (pointer && type->isPointerType()) type = type->getPointeeType();
    Value value;
    for (auto& place : targets.places)
        if (auto projected =
                project_effect(context.function, std::move(place), type, fact.origin.input, true))
            value.push_back({ fact.path, BorrowedPlace { std::move(projected) } });
    if (targets.unknown)
        if (auto formal = formal_storage(context.function, expression, pointer)) {
            join_path(formal->path, fact.origin.input.path);
            value.push_back({ fact.path, EscapeOrigin { std::move(*formal) } });
        }
    return value;
}

auto BorrowEscapes::collect(const Context&     context,
                            const clang::Expr* expression,
                            clang::QualType    value_type) const -> Value {
    const auto* value = escape_value(expression);
    if (value == nullptr) return {};
    if (value_type.isNull()) value_type = value->getType();
    Value      result;
    const auto append = [&](Value children, std::optional<Projection> projection = {}) {
        if (projection)
            if (auto path = effect_path({ *projection })) prefix(children, *path);
        result.append_range(std::move(children));
    };
    const auto add = [&](const PlaceSet& places) {
        for (const auto& place : places.places) result.push_back({ {}, BorrowedPlace { place } });
    };
    const auto add_borrowed = [&] {
        if (! context.origins) return;
        for (const auto& place : context.origins(expression).places) {
            // Materializing an owned RHS for assignment does not borrow the RHS itself.
            if (place.temporary && value_type->isRecordType() &&
                escape_value(place.temporary) == value &&
                ! may_carry_borrow(context.function.getASTContext(), value_type))
                continue;
            const auto* parameter = llvm::dyn_cast_or_null<clang::ParmVarDecl>(place.root);
            const auto  caller_storage =
                parameter != nullptr &&
                (parameter->getType()->isPointerType() || is_borrowed(parameter->getType()));
            result.push_back({ {}, BorrowedPlace { place, caller_storage } });
        }
    };
    const auto& function = context.function;
    const auto& pointers = context.pointers;
    const auto& ast      = function.getASTContext();

    if (const auto* choice = llvm::dyn_cast<clang::ConditionalOperator>(value)) {
        bool selected;
        if (choice->getCond()->EvaluateAsBooleanCondition(selected, ast))
            return collect(
                context, selected ? choice->getTrueExpr() : choice->getFalseExpr(), value_type);
        append(collect(context, choice->getTrueExpr(), value_type));
        append(collect(context, choice->getFalseExpr(), value_type));
        return result;
    }
    if (const auto* construction = llvm::dyn_cast<clang::CXXConstructExpr>(value);
        construction != nullptr && construction->getConstructor()->isCopyOrMoveConstructor() &&
        (construction->getConstructor()->isDefaulted() ||
         construction->getConstructor()->isTrivial() ||
         type_annotation(construction->getType(), "safety::borrow_carrier")))
        return collect(context, construction->getArg(0), value_type);

    if (llvm::isa<clang::CallExpr, clang::CXXConstructExpr>(value)) {
        const auto call = call_from(*value);
        if (active_call(call) &&
            (may_carry_borrow(ast, value_type) || ! lifetime_captures(*call.function).empty())) {
            const auto declared = declared_borrow_transfers(*call.function);
            if (! declared.empty()) {
                for (const auto& fact : declared) append(instantiate(context, call, fact));
                if (value_type->isReferenceType() &&
                    element_access(*call.function).operation == ElementOperation::Read)
                    add(pointers.storage(function, call.receiver));
                return result;
            }
            if (llvm::isa<clang::CallExpr>(value) && context.extracting) {
                auto edge = make_call(context, call);
                if (bounded_call(edge, max_call_depth)) result.push_back({ {}, std::move(edge) });
            } else if (llvm::isa<clang::CallExpr>(value)) {
                const auto effect = context.index.escapes.find(effect_symbol(*call.function));
                if (effect != context.index.escapes.end())
                    for (const auto& fact : effect->second.returned)
                        append(instantiate(context, call, fact));
                if (effect == context.index.escapes.end() || effect->second.unknown)
                    for (const auto& fact : lifetime_transfers(*call.function))
                        append(instantiate(context, call, fact));
            }
        }
    }

    if (const auto* member = llvm::dyn_cast<clang::MemberExpr>(value);
        member != nullptr && ! member->isArrow() && ! member->getBase()->isLValue()) {
        if (const auto* field = llvm::dyn_cast<clang::FieldDecl>(member->getMemberDecl()))
            if (auto path = effect_path({ Projection { .field = field } }))
                append(select(collect(context, member->getBase()), *path));
    }
    if (value_type->isReferenceType()) {
        if (const auto* member = llvm::dyn_cast<clang::MemberExpr>(value);
            member != nullptr && member->getMemberDecl()->getType()->isReferenceType()) {
            auto bases = member->isArrow() ? pointers.pointer(function, member->getBase())
                                           : pointers.storage(function, member->getBase());
            if (const auto* field = llvm::dyn_cast<clang::FieldDecl>(member->getMemberDecl()))
                for (auto& base : bases.places) {
                    base.path.push_back({ .field = field });
                    append(read(base));
                }
            if (result.empty()) add_borrowed();
        } else {
            auto targets = pointers.storage(function, expression);
            add(targets);
            if (targets.unknown) {
                if (auto formal = formal_storage(function, expression, false))
                    result.push_back({ {}, EscapeOrigin { std::move(*formal) } });
                add_borrowed();
            }
        }
        return result;
    }
    if (value_type->isPointerType()) {
        auto targets = pointers.pointer(function, expression);
        add(targets);
        if (! targets.unknown) return result;
        // Copying a pointer field does not borrow the aggregate that stores it.
        if (! llvm::isa<clang::MemberExpr>(value)) add_borrowed();
        if (! context.extracting || ! llvm::isa<clang::DeclRefExpr>(value))
            if (auto formal = formal_storage(function, expression, true))
                result.push_back({ {}, EscapeOrigin { std::move(*formal) } });
        for (const auto& place : pointers.storage(function, expression).places) append(read(place));
        return result;
    }
    if (const auto* lambda = llvm::dyn_cast<clang::LambdaExpr>(value)) {
        auto initializer = lambda->capture_init_begin();
        for (const auto& capture : lambda->captures()) {
            const auto* init = *initializer++;
            if (capture.getCaptureKind() == clang::LCK_This) {
                result.push_back({ {}, BorrowedPlace { Place { &function, {} } } });
            } else if (capture.capturesVariable()) {
                auto type = capture.getCapturedVar()->getType().getNonReferenceType();
                if (capture.getCaptureKind() == clang::LCK_ByRef)
                    type = ast.getLValueReferenceType(type);
                auto captures = collect(context, init, type);
                for (auto& source : captures) source.path.clear();
                append(std::move(captures));
            }
        }
        return result;
    }
    if (visit_borrow_initializers(ast, *value, [&](const auto* init, auto type, auto projection) {
            append(collect(context, init, type), projection);
        }))
        return result;
    if (const auto* init = llvm::dyn_cast<clang::CXXDefaultInitExpr>(value))
        return collect(context, init->getExpr(), value_type);
    if (value_type->isRecordType() || value_type->isArrayType()) {
        for (const auto& place : pointers.storage(function, expression).places) append(read(place));
        if (result.empty()) add_borrowed();
    }
    return result;
}

auto BorrowEscapes::pointer_field_origins(const clang::FunctionDecl& function,
                                          const clang::Expr*         expression,
                                          const LocalPointers&       pointers,
                                          const EffectIndex&         index) const -> PlaceSet {
    auto result = PlaceSet {};
    for (const auto& source : collect(Context { function, pointers, {}, index }, expression))
        if (const auto* place = std::get_if<BorrowedPlace>(&source.origin);
            source.path.empty() && place != nullptr && ! place->caller_storage)
            result.merge({ { place->place } });
    return result;
}

auto BorrowEscapes::check_sink(const Context&                      context,
                               const std::optional<RelativePlace>& output,
                               const Value&                        value,
                               clang::SourceLocation               location,
                               SafetyProblem                       storage_problem,
                               bool                                unknown_target) const -> void {
    if (context.recipe != nullptr) {
        auto recipe = recipe_for(context.function, value);
        recipe.unknown |= unknown_target;
        if (! recipe.direct.empty() || ! recipe.calls.empty() || recipe.unknown) {
            auto& writes = context.recipe->writes;
            auto  found  = std::ranges::find(writes, output, &EscapeWriteRecipe::output);
            if (found == writes.end())
                writes.push_back({ output, std::move(recipe) });
            else
                merge_value(found->value, std::move(recipe));
        }
    }
    if (! context.diagnose) return;
    const auto captures = lifetime_captures(context.function);
    if (! captures.empty()) {
        const auto target = output ? output->root : capture_global;
        for (const auto& source : value) {
            const auto origin = origin_for(context.function, source);
            if (! origin) continue;
            const auto root = origin->input.root;
            if (root == target ||
                std::ranges::find(captures, root, &LifetimeCapture::source) == captures.end())
                continue;
            if (! llvm::is_contained(captures, LifetimeCapture { root, target }) &&
                ! llvm::is_contained(captures, LifetimeCapture { root, capture_unknown })) {
                context.diagnose(
                    SafetyProblem::CaptureContract, location, context.function.getLocation());
                return;
            }
        }
    }
    const auto static_sink = ! output.has_value();
    const auto deferred    = [&](const Source& source) {
        if (! static_sink) return false;
        auto origin = origin_for(context.function, source);
        if (! origin) return false;
        const auto own = context.index.escapes.find(effect_symbol(context.function));
        return own != context.index.escapes.end() &&
               std::ranges::any_of(own->second.writes, [&](const auto& write) {
                   return ! write.output && write.fact.origin == *origin;
               });
    };
    for (const auto& source : value)
        if (const auto* place = std::get_if<BorrowedPlace>(&source.origin);
            place != nullptr && shorter_lifetime(context.function, place->place, static_sink) &&
            (static_sink || ! place->caller_storage) && ! deferred(source)) {
            context.diagnose(static_sink ? storage_problem : SafetyProblem::OutputBorrow,
                             location,
                             origin_site(place->place));
            break;
        }
}

auto BorrowEscapes::check_lifetime(const Context&        context,
                                   const Value&          value,
                                   clang::SourceLocation location) const -> void {
    if (context.extracting || ! context.diagnose || ! has_lifetime_contract(context.function))
        return;
    const auto allowed = declared_borrow_transfers(context.function);
    for (const auto& source : value) {
        const auto actual = origin_for(context.function, source);
        if (! actual) {
            const auto* place = std::get_if<BorrowedPlace>(&source.origin);
            if (place && ! shorter_lifetime(context.function, place->place, false)) continue;
        } else if (std::ranges::any_of(allowed, [&](const EscapeFact& fact) {
                       return borrow_path_prefix(fact.path, source.path) &&
                              fact.origin.carried == actual->carried &&
                              fact.origin.input.root == actual->input.root &&
                              borrow_path_prefix(fact.origin.input.path, actual->input.path);
                   })) {
            continue;
        }
        context.diagnose(SafetyProblem::LifetimeContract, location, context.function.getLocation());
        return;
    }
}

auto BorrowEscapes::write(const Context&                 context,
                          const PlaceSet&                destinations,
                          const std::set<RelativePlace>& outward,
                          const Value&                   value,
                          clang::SourceLocation          location,
                          bool                           weak) -> void {
    const auto strong =
        ! weak && destinations.places.size() == 1 && ! destinations.unknown && ! destinations.null;
    for (const auto& output : outward) check_sink(context, output, value, location);
    for (const auto& destination : destinations.places) {
        const auto* variable = llvm::dyn_cast_or_null<clang::VarDecl>(destination.root);
        if (destination.indirect) continue;
        if (static_storage(variable)) {
            check_sink(context, std::nullopt, value, location);
            continue;
        }
        if (destination.root == &context.function &&
            llvm::isa<clang::CXXConstructorDecl>(context.function) &&
            has_lifetime_contract(context.function)) {
            auto projected = value;
            if (auto path = effect_path(destination.path)) prefix(projected, *path);
            check_lifetime(context, projected, location);
        } else if (auto output = output_root(context.function, destination);
                   output && ! outward.contains(*output)) {
            check_sink(context, output, value, location);
        }
        if (destination.root != &context.function &&
            (variable == nullptr || ! variable->hasLocalStorage() ||
             variable->getDeclContext() != &context.function))
            continue;
        if (strong)
            std::erase_if(bindings_, [&](const Binding& previous) {
                return covers(destination, previous.destination);
            });
        const auto pointer_slot =
            variable != nullptr && destination.path.empty() && variable->getType()->isPointerType();
        if (pointer_slot && weak && context.pointer_output) {
            auto candidates = PlaceSet {};
            for (const auto& source : value)
                if (const auto* place = std::get_if<BorrowedPlace>(&source.origin);
                    source.path.empty() && place != nullptr && ! place->caller_storage)
                    candidates.merge({ { place->place } });
            if (! candidates.places.empty())
                context.pointer_output(destination, std::move(candidates));
        }
        const auto type = storage_type(context.function, destination);
        for (auto source : value) {
            if (pointer_slot && std::holds_alternative<BorrowedPlace>(source.origin)) continue;
            if (type.isNull() && ! source.path.empty()) continue;
            auto part =
                project_effect(context.function, destination, type, { 0, source.path }, false);
            // Logical variant paths survive even when the carrier's storage has no matching field.
            const auto resolved = part.path.size() - destination.path.size();
            source.path.erase(source.path.begin(), source.path.begin() + resolved);
            auto binding = Binding { std::move(part), std::move(source) };
            if (! llvm::is_contained(bindings_, binding)) bindings_.push_back(std::move(binding));
        }
    }
}

auto BorrowEscapes::apply_call(const Context&     context,
                               const clang::Stmt& statement,
                               const Call&        call) -> void {
    if (! active_call(call)) return;
    if (const auto* expression = llvm::dyn_cast<clang::CallExpr>(&statement);
        expression != nullptr && value_category_cast(*expression))
        return;
    const auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(call.function);
    if (method != nullptr && method->isDefaulted()) return;

    for (unsigned slot = 0; slot < call.function->getNumParams(); ++slot) {
        const auto* input = argument_for(call, static_cast<int>(slot));
        if (input != nullptr && retained_parameter(*call.function, slot))
            check_sink(context,
                       std::nullopt,
                       collect(context, input),
                       statement.getBeginLoc(),
                       SafetyProblem::RetainedBorrow);
    }

    const auto apply_write = [&](const EscapeWrite& write_effect) {
        auto value = instantiate(context, call, write_effect.fact);
        if (! write_effect.output) {
            check_sink(context, std::nullopt, value, statement.getBeginLoc());
            return;
        }
        const auto  slot       = write_effect.output->root;
        const auto* expression = argument_for(call, slot);
        if (expression == nullptr) return;
        const auto pointer = argument_uses_pointer(call, slot);
        auto       targets = pointer ? context.pointers.pointer(context.function, expression)
                                     : context.pointers.storage(context.function, expression);
        auto       type    = expression->getType();
        if (pointer && type->isPointerType()) type = type->getPointeeType();
        auto projected = PlaceSet { .unknown = targets.unknown, .null = targets.null };
        for (auto& place : targets.places)
            if (auto target = project_effect(
                    context.function, std::move(place), type, *write_effect.output, true))
                projected.places.push_back(std::move(target));
        auto outward = std::set<RelativePlace> {};
        if (targets.unknown)
            if (auto formal = formal_storage(context.function, expression, pointer)) {
                join_path(formal->path, write_effect.output->path);
                outward.insert(std::move(*formal));
            }
        write(context, projected, outward, value, statement.getBeginLoc(), true);
        const auto  root   = write_effect.fact.origin.input.root;
        const auto* source = argument_for(call, root);
        if (context.update && source)
            for (const auto& target : projected.places)
                context.update(
                    target, BorrowInput { *source, parameter_type(call, root), write_effect.fact });
    };

    for (const auto& capture : lifetime_captures(*call.function)) {
        if (capture.target == -1 && ! call.receiver) continue;
        auto source = captured_input(*call.function, capture.source);
        if (! source) continue;
        auto output = std::optional<RelativePlace> {};
        if (capture.target >= -1) output = RelativePlace { capture.target, {} };
        if (capture.target == capture_unknown)
            check_sink(context,
                       std::nullopt,
                       instantiate(context, call, { {}, *source }),
                       statement.getBeginLoc(),
                       SafetyProblem::StoredBorrow,
                       true);
        else
            apply_write({ output, { {}, *source } });
    }
    const auto access = element_access(*call.function);
    if (access.operation == ElementOperation::Append) {
        for (unsigned i = access.first_argument; i < call.function->getNumParams(); ++i)
            if (auto source = captured_input(*call.function, static_cast<int>(i)))
                apply_write({ RelativePlace { -1, {} }, { element_path, *source } });
        return;
    }
    if (access.operation == ElementOperation::Clear && call.receiver) {
        auto targets = argument_uses_pointer(call, -1)
                           ? context.pointers.pointer(context.function, call.receiver)
                           : context.pointers.storage(context.function, call.receiver);
        write(context, targets, {}, {}, statement.getBeginLoc());
        if (context.update && targets.places.size() == 1 && ! targets.unknown && ! targets.null)
            context.update(targets.places.front(), std::nullopt);
        return;
    }
    if (context.extracting) {
        auto recipe = make_call(context, call);
        if (recipe.storage.empty() && recipe.carried.empty()) return;
        if (context.recipe != nullptr && ! llvm::is_contained(context.recipe->calls, recipe))
            context.recipe->calls.push_back(recipe);
        if (! bounded_call(recipe, max_call_depth)) return;
        for (int slot = -1; slot < static_cast<int>(call.function->getNumParams()); ++slot) {
            const auto* expression = argument_for(call, slot);
            const auto  type       = writable_carrier(call, slot);
            if (expression == nullptr || type.isNull() || type.isConstQualified() ||
                ! may_carry_borrow(context.function.getASTContext(), type))
                continue;
            auto places = argument_uses_pointer(call, slot)
                              ? context.pointers.pointer(context.function, expression)
                              : context.pointers.storage(context.function, expression);
            std::erase_if(places.places, [&](const auto& place) {
                const auto* variable = llvm::dyn_cast_or_null<clang::VarDecl>(place.root);
                return variable == nullptr || ! variable->hasLocalStorage() ||
                       variable->getDeclContext() != &context.function ||
                       output_root(context.function, place).has_value();
            });
            if (places.places.empty()) continue;
            auto output   = recipe;
            output.output = slot;
            write(
                context, places, {}, { { {}, std::move(output) } }, statement.getBeginLoc(), true);
        }
        return;
    }

    const auto effect = context.index.escapes.find(effect_symbol(*call.function));
    if (effect == context.index.escapes.end()) return;
    for (const auto& write_effect : effect->second.writes) apply_write(write_effect);
}

auto BorrowEscapes::transfer(const clang::FunctionDecl& function,
                             const clang::CFGElement&   element,
                             const LocalPointers&       pointers,
                             EscapeOrigins              origins,
                             SafetyDiagnostic           diagnose,
                             const EffectIndex&         index,
                             bool                       extracting,
                             EscapeRecipe*              recipe,
                             EscapePointerOutput        pointer_output,
                             EscapeUpdate               update) -> void {
    const auto context = Context { function, pointers, origins,        index, extracting,
                                   recipe,   diagnose, pointer_output, update };
    if (const auto end = element.getAs<clang::CFGLifetimeEnds>()) {
        std::erase_if(bindings_, [&](const Binding& binding) {
            return binding.destination.root == end->getVarDecl();
        });
        return;
    }
    if (const auto init = element.getAs<clang::CFGInitializer>()) {
        if (extracting || ! has_lifetime_contract(function)) return;
        const auto* initializer = init->getInitializer();
        const auto* field       = initializer->getMember();
        if (! initializer->isDelegatingInitializer() &&
            (field == nullptr || field_lifetime(*field).empty()))
            return;
        auto destination = Place { &function, {} };
        if (field != nullptr) destination.path.push_back({ .field = field });
        write(context,
              { { destination } },
              {},
              collect(context, initializer->getInit(), storage_type(function, destination)),
              initializer->getSourceLocation());
        return;
    }
    const auto item = element.getAs<clang::CFGStmt>();
    if (! item) return;
    const auto* statement = item->getStmt();
    if (const auto* returned = llvm::dyn_cast<clang::ReturnStmt>(statement)) {
        auto value = collect(context, returned->getRetValue(), function.getReturnType());
        check_lifetime(context, value, returned->getReturnLoc());
        if (recipe != nullptr) merge_value(recipe->returned, recipe_for(function, value));
        for (const auto& source : value)
            if (const auto* place = std::get_if<BorrowedPlace>(&source.origin);
                place != nullptr && ! place->caller_storage &&
                shorter_lifetime(function, place->place, false)) {
                diagnose(SafetyProblem::EscapingBorrow,
                         returned->getReturnLoc(),
                         origin_site(place->place));
                break;
            }
        return;
    }
    if (const auto* declarations = llvm::dyn_cast<clang::DeclStmt>(statement)) {
        for (const auto* declaration : declarations->decls())
            if (const auto* variable = llvm::dyn_cast<clang::VarDecl>(declaration);
                variable != nullptr && variable->hasInit() &&
                (static_storage(variable) || variable->getType()->isRecordType() ||
                 variable->getType()->isArrayType() || variable->getType()->isPointerType()))
                write(context,
                      { { Place { variable, {} } } },
                      {},
                      collect(context, variable->getInit(), variable->getType()),
                      variable->getLocation());
        return;
    }
    const auto call = call_from(*statement);
    if (call.function != nullptr) apply_call(context, *statement, call);
    const clang::Expr* target = nullptr;
    const clang::Expr* value  = nullptr;
    if (const auto* assignment = llvm::dyn_cast<clang::BinaryOperator>(statement);
        assignment != nullptr && assignment->getOpcode() == clang::BO_Assign) {
        target = assignment->getLHS();
        value  = assignment->getRHS();
    } else if (call.receiver != nullptr && call.arguments.size() == 1) {
        const auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(call.function);
        if ((method->isDefaulted() ||
             type_annotation(call.receiver->getType(), "safety::borrow_carrier")) &&
            (method->isCopyAssignmentOperator() || method->isMoveAssignmentOperator())) {
            target = call.receiver;
            value  = call.arguments.front();
        }
    }
    if (target == nullptr ||
        (! target->getType()->isPointerType() && ! target->getType()->isRecordType()))
        return;
    const auto accessor = call_from(*target->IgnoreParenImpCasts());
    if (accessor.receiver &&
        element_access(*accessor.function).operation == ElementOperation::Read) {
        const auto containers = argument_uses_pointer(accessor, -1)
                                    ? pointers.pointer(function, accessor.receiver)
                                    : pointers.storage(function, accessor.receiver);
        auto       elements   = collect(context, value, target->getType());
        prefix(elements, element_path);
        write(context, containers, {}, elements, statement->getBeginLoc(), true);
        if (update) {
            const auto type = target->getType();
            const auto fact = EscapeFact { element_path, { { 0, {} }, ! type->isPointerType() } };
            for (const auto& destination : containers.places)
                update(destination, BorrowInput { *value, type, fact });
        }
        return;
    }
    const auto destinations = pointers.storage(function, target);
    auto       outward      = std::set<RelativePlace> {};
    if (destinations.unknown)
        if (auto formal = formal_storage(function, target, false))
            outward.insert(std::move(*formal));
    write(context,
          destinations,
          outward,
          collect(context, value, target->getType()),
          statement->getBeginLoc());
}

} // namespace safety_plugin
