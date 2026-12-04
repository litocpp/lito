module safety;

import std;
import safety.ffi.clang;
import :borrow;
import :borrow_escape;
import :local_pointers;
import :place;

namespace safety_plugin
{
namespace
{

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
        cast != nullptr && cast->getCastKind() == clang::CK_NoOp)
        return escape_value(cast->getSubExpr());
    if (const auto* call = llvm::dyn_cast<clang::CallExpr>(expression);
        call != nullptr && value_category_cast(*call))
        return escape_value(call->getArg(0));
    if (const auto* binary = llvm::dyn_cast<clang::BinaryOperator>(expression);
        binary != nullptr && binary->getOpcode() == clang::BO_Comma)
        return escape_value(binary->getRHS());
    return expression;
}

auto may_carry_borrow(const clang::ASTContext& context, clang::QualType type, unsigned depth)
    -> bool {
    if (type.isNull() || type->isDependentType()) return false;
    if (type->isPointerType() || type->isReferenceType() || is_borrowed(type)) return true;
    if (depth == 0) return true;
    if (const auto* array = context.getAsArrayType(type))
        return may_carry_borrow(context, array->getElementType(), depth - 1);
    const auto* record = type->getAsCXXRecordDecl();
    if (record == nullptr || (record = record->getDefinition()) == nullptr) return false;
    if (record->isLambda()) return true;
    if (! record->isAggregate()) return false;
    return llvm::any_of(record->bases(),
                        [&](const auto& base) {
                            return may_carry_borrow(context, base.getType(), depth - 1);
                        }) ||
           llvm::any_of(record->fields(), [&](const auto* field) {
               return may_carry_borrow(context, field->getType(), depth - 1);
           });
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

auto append_projection(Place& place, llvm::ArrayRef<Projection> path) -> void {
    constexpr auto limit = 16;
    if (place.path.size() + path.size() > limit) {
        place.path.clear();
        place.indirect = true;
    } else {
        place.path.append(path.begin(), path.end());
    }
}

} // namespace

auto has_escape_operations(const clang::FunctionDecl& function) -> bool {
    return may_carry_borrow(function.getASTContext(), function.getReturnType(), 8) ||
           mentions_static_storage(function.getBody());
}

auto BorrowEscapes::merge(const BorrowEscapes& incoming) -> bool {
    auto size = bindings_.size();
    for (const auto& binding : incoming.bindings_)
        if (! llvm::is_contained(bindings_, binding)) bindings_.push_back(binding);
    return bindings_.size() != size;
}

auto BorrowEscapes::read(const Place& place) const -> Value {
    Value result;
    for (const auto& binding : bindings_) {
        if (overlap(place, binding.destination) == Overlap::Disjoint) continue;
        Source source { {}, binding.borrowed, binding.caller_storage };
        if (covers(place, binding.destination))
            source.path.append(binding.destination.path.begin() + place.path.size(),
                               binding.destination.path.end());
        result.push_back(std::move(source));
    }
    return result;
}

auto BorrowEscapes::collect(const clang::FunctionDecl& function,
                            const clang::Expr*         expression,
                            clang::QualType            value_type,
                            const LocalPointers&       pointers,
                            EscapeOrigins              origins) const -> Value {
    const auto* value = escape_value(expression);
    if (value == nullptr) return {};
    if (value_type.isNull()) value_type = value->getType();
    Value      result;
    const auto add = [&](const PlaceSet& places) {
        for (const auto& place : places.places) result.push_back({ {}, place });
    };
    const auto add_borrowed = [&] {
        if (! origins) return;
        for (const auto& place : origins(expression).places) {
            const auto* parameter = llvm::dyn_cast_or_null<clang::ParmVarDecl>(place.root);
            const auto  caller_storage =
                parameter != nullptr &&
                (parameter->getType()->isPointerType() || is_borrowed(parameter->getType()));
            result.push_back({ {}, place, caller_storage });
        }
    };
    const auto append = [&](Value children, std::optional<Projection> projection = {}) {
        for (auto& child : children) {
            if (projection) child.path.insert(child.path.begin(), *projection);
            result.push_back(std::move(child));
        }
    };
    const auto& context = function.getASTContext();
    if (const auto* choice = llvm::dyn_cast<clang::ConditionalOperator>(value)) {
        bool selected;
        if (choice->getCond()->EvaluateAsBooleanCondition(selected, context))
            return collect(function,
                           selected ? choice->getTrueExpr() : choice->getFalseExpr(),
                           value_type,
                           pointers,
                           origins);
        append(collect(function, choice->getTrueExpr(), value_type, pointers, origins));
        append(collect(function, choice->getFalseExpr(), value_type, pointers, origins));
        return result;
    }
    if (const auto* member = llvm::dyn_cast<clang::MemberExpr>(value);
        member != nullptr && ! member->isArrow() && ! member->getBase()->isLValue()) {
        if (const auto* field = llvm::dyn_cast<clang::FieldDecl>(member->getMemberDecl())) {
            auto contents = collect(function, member->getBase(), {}, pointers, origins);
            for (auto& source : contents)
                if (! source.path.empty() && source.path.front().field == field) {
                    source.path.erase(source.path.begin());
                    result.push_back(std::move(source));
                }
        }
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
            if (targets.unknown) add_borrowed();
        }
        return result;
    }
    if (value_type->isPointerType()) {
        auto targets = pointers.pointer(function, expression);
        add(targets);
        if (! targets.unknown) return result;
        // Copying a pointer field does not borrow the aggregate that stores it.
        if (! llvm::isa<clang::MemberExpr>(value)) add_borrowed();
        for (const auto& place : pointers.storage(function, expression).places) append(read(place));
        return result;
    }
    if (const auto* lambda = llvm::dyn_cast<clang::LambdaExpr>(value)) {
        auto initializer = lambda->capture_init_begin();
        for (const auto& capture : lambda->captures()) {
            const auto* init = *initializer++;
            if (capture.getCaptureKind() == clang::LCK_This) {
                result.push_back({ {}, Place { &function, {} } });
            } else if (capture.capturesVariable()) {
                auto type = capture.getCapturedVar()->getType().getNonReferenceType();
                if (capture.getCaptureKind() == clang::LCK_ByRef)
                    type = context.getLValueReferenceType(type);
                append(collect(function, init, type, pointers, origins));
            }
        }
        return result;
    }
    const auto aggregate_value = [&](llvm::ArrayRef<clang::Expr*> inits,
                                     const clang::FieldDecl*      union_field) {
        if (const auto* array = context.getAsArrayType(value->getType())) {
            for (unsigned i = 0; i < inits.size(); ++i)
                append(collect(function, inits[i], array->getElementType(), pointers, origins),
                       Projection { .index = i });
        } else if (const auto* record = value->getType()->getAsCXXRecordDecl()) {
            if (union_field != nullptr) {
                if (! inits.empty())
                    append(
                        collect(function, inits.front(), union_field->getType(), pointers, origins),
                        Projection { .field = union_field });
            } else {
                unsigned index = 0;
                for (const auto& base : record->bases()) {
                    if (index >= inits.size()) break;
                    append(collect(function, inits[index++], base.getType(), pointers, origins));
                }
                for (const auto* field : record->fields()) {
                    if (field->isUnnamedBitField()) continue;
                    if (index >= inits.size()) break;
                    append(collect(function, inits[index++], field->getType(), pointers, origins),
                           Projection { .field = field });
                }
            }
        }
    };
    if (const auto* list = llvm::dyn_cast<clang::InitListExpr>(value)) {
        if (const auto* semantic = list->getSemanticForm()) list = semantic;
        aggregate_value(list->inits(), list->getInitializedFieldInUnion());
        return result;
    }
    if (const auto* list = llvm::dyn_cast<clang::CXXParenListInitExpr>(value)) {
        aggregate_value(list->getInitExprs(), list->getInitializedFieldInUnion());
        return result;
    }
    if (const auto* init = llvm::dyn_cast<clang::CXXDefaultInitExpr>(value))
        return collect(function, init->getExpr(), value_type, pointers, origins);
    if (const auto* construction = llvm::dyn_cast<clang::CXXConstructExpr>(value);
        construction != nullptr && construction->getConstructor()->isCopyOrMoveConstructor() &&
        (construction->getConstructor()->isDefaulted() ||
         construction->getConstructor()->isTrivial()))
        return collect(function, construction->getArg(0), value_type, pointers, origins);
    if (value_type->isRecordType() || value_type->isArrayType()) {
        for (const auto& place : pointers.storage(function, expression).places) append(read(place));
        if (result.empty()) add_borrowed();
    }
    return result;
}

auto BorrowEscapes::pointer_field_origins(const clang::FunctionDecl& function,
                                          const clang::Expr*         expression,
                                          const LocalPointers&       pointers) const -> PlaceSet {
    auto result = PlaceSet {};
    for (const auto& source : collect(function, expression, {}, pointers, {}))
        if (source.path.empty() && ! source.caller_storage) result.merge({ { source.borrowed } });
    return result;
}

auto BorrowEscapes::write(const clang::FunctionDecl& function,
                          const PlaceSet&            destinations,
                          const Value&               value,
                          clang::SourceLocation      location,
                          SafetyDiagnostic           diagnose) -> void {
    const auto strong =
        destinations.places.size() == 1 && ! destinations.unknown && ! destinations.null;
    for (const auto& destination : destinations.places) {
        const auto* variable = llvm::dyn_cast_or_null<clang::VarDecl>(destination.root);
        if (static_storage(variable) && ! destination.indirect) {
            for (const auto& source : value)
                if (shorter_lifetime(function, source.borrowed, true)) {
                    diagnose(SafetyProblem::StoredBorrow, location, origin_site(source.borrowed));
                    break;
                }
            continue;
        }
        if (variable == nullptr || ! variable->hasLocalStorage() ||
            variable->getDeclContext() != &function || destination.indirect)
            continue;
        if (destination.path.empty() && variable->getType()->isPointerType()) continue;
        if (strong)
            std::erase_if(bindings_, [&](const Binding& previous) {
                return covers(destination, previous.destination);
            });
        for (const auto& source : value) {
            auto part = destination;
            append_projection(part, source.path);
            auto binding = Binding { std::move(part), source.borrowed, source.caller_storage };
            if (! llvm::is_contained(bindings_, binding)) bindings_.push_back(std::move(binding));
        }
    }
}

auto BorrowEscapes::transfer(const clang::FunctionDecl& function,
                             const clang::CFGElement&   element,
                             const LocalPointers&       pointers,
                             EscapeOrigins              origins,
                             SafetyDiagnostic           diagnose) -> void {
    if (const auto end = element.getAs<clang::CFGLifetimeEnds>()) {
        std::erase_if(bindings_, [&](const Binding& binding) {
            return binding.destination.root == end->getVarDecl();
        });
        return;
    }
    const auto item = element.getAs<clang::CFGStmt>();
    if (! item) return;
    const auto* statement = item->getStmt();
    if (const auto* returned = llvm::dyn_cast<clang::ReturnStmt>(statement)) {
        auto value =
            collect(function, returned->getRetValue(), function.getReturnType(), pointers, origins);
        for (const auto& source : value)
            if (! source.caller_storage && shorter_lifetime(function, source.borrowed, false)) {
                diagnose(SafetyProblem::EscapingBorrow,
                         returned->getReturnLoc(),
                         origin_site(source.borrowed));
                break;
            }
        return;
    }
    if (const auto* declarations = llvm::dyn_cast<clang::DeclStmt>(statement)) {
        for (const auto* declaration : declarations->decls())
            if (const auto* variable = llvm::dyn_cast<clang::VarDecl>(declaration);
                variable != nullptr && variable->hasInit() &&
                (static_storage(variable) || variable->getType()->isRecordType() ||
                 variable->getType()->isArrayType()))
                write(
                    function,
                    PlaceSet { { Place { variable, {} } } },
                    collect(function, variable->getInit(), variable->getType(), pointers, origins),
                    variable->getLocation(),
                    diagnose);
        return;
    }
    const clang::Expr* target = nullptr;
    const clang::Expr* value  = nullptr;
    if (const auto* assignment = llvm::dyn_cast<clang::BinaryOperator>(statement);
        assignment != nullptr && assignment->getOpcode() == clang::BO_Assign) {
        target = assignment->getLHS();
        value  = assignment->getRHS();
    } else if (const auto call = call_from(*statement);
               call.receiver != nullptr && call.arguments.size() == 1) {
        const auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(call.function);
        if (method->isDefaulted() &&
            (method->isCopyAssignmentOperator() || method->isMoveAssignmentOperator())) {
            target = call.receiver;
            value  = call.arguments.front();
        }
    }
    if (target == nullptr ||
        (! target->getType()->isPointerType() && ! target->getType()->isRecordType()))
        return;
    const auto destinations = pointers.storage(function, target);
    write(function,
          destinations,
          collect(function, value, target->getType(), pointers, origins),
          statement->getBeginLoc(),
          diagnose);
}

} // namespace safety_plugin
