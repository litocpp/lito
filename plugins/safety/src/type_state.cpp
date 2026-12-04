module;

#include <clang/AST/ASTContext.h>
#include <clang/AST/Attr.h>
#include <clang/AST/DeclCXX.h>
#include <clang/AST/DeclTemplate.h>
#include <clang/AST/ExprCXX.h>
#include <clang/Analysis/CFG.h>
#include <clang/Basic/Module.h>
#include <clang/Sema/Sema.h>
#include <llvm/ADT/SmallVector.h>

module safety;

import std;

#include "type_state.hpp"

namespace safety_plugin
{
namespace
{

auto value_expression(const clang::Expr* expression) -> const clang::Expr* {
    while (expression != nullptr) {
        expression = expression->IgnoreParenImpCasts();
        if (const auto* cleanups = llvm::dyn_cast<clang::ExprWithCleanups>(expression))
            expression = cleanups->getSubExpr();
        else if (const auto* temporary =
                     llvm::dyn_cast<clang::MaterializeTemporaryExpr>(expression))
            expression = temporary->getSubExpr();
        else if (const auto* bind = llvm::dyn_cast<clang::CXXBindTemporaryExpr>(expression))
            expression = bind->getSubExpr();
        else
            break;
    }
    return expression;
}

auto record(clang::QualType type) -> const clang::CXXRecordDecl* {
    if (type.isNull()) return nullptr;
    return type.getNonReferenceType()->getAsCXXRecordDecl();
}

auto is_variant(const clang::CXXRecordDecl* decl) -> bool {
    return decl != nullptr && decl->getIdentifier() != nullptr && decl->getName() == "variant" &&
           decl->isInStdNamespace();
}

auto is_vec(const clang::CXXRecordDecl* decl) -> bool {
    return decl != nullptr && decl->getIdentifier() != nullptr && decl->getName() == "Vec" &&
           decl->getQualifiedNameAsString() == "alloc::vec::Vec";
}

auto argument_record(const clang::Expr& expression) -> const clang::CXXRecordDecl* {
    const auto type = expression.getType();
    return record(type->isPointerType() ? type->getPointeeType() : type);
}

auto unsigned_value(const llvm::APSInt& integer) -> std::optional<std::uint64_t> {
    if (integer.isNegative() || integer.getActiveBits() > 64) return std::nullopt;
    return integer.getZExtValue();
}

auto constant_size(const clang::FunctionDecl& function, const clang::Expr* expression)
    -> std::optional<std::uint64_t> {
    expression = value_expression(expression);
    if (expression == nullptr) return std::nullopt;
    if (auto value = expression->getIntegerConstantExpr(function.getASTContext()))
        return unsigned_value(*value);
    const auto* wrapper = record(expression->getType());
    if (wrapper == nullptr || wrapper->getQualifiedNameAsString() != "Usize") return std::nullopt;
    const auto* owner = wrapper->getOwningModuleForLinkage();
    if (owner == nullptr || owner->getPrimaryModuleInterfaceName() != "rstd.core")
        return std::nullopt;
    if (const auto* cast = llvm::dyn_cast<clang::CXXFunctionalCastExpr>(expression);
        cast != nullptr && cast->getCastKind() == clang::CK_ConstructorConversion)
        expression = cast->getSubExpr();
    const auto* construct = llvm::dyn_cast<clang::CXXConstructExpr>(expression);
    if (construct == nullptr || construct->getNumArgs() != 1 ||
        ! construct->getArg(0)->getType()->isIntegerType())
        return std::nullopt;
    auto&      context = function.getASTContext();
    const auto value   = construct->getArg(0)->getIntegerConstantExpr(context);
    if (! value || value->getActiveBits() > context.getTypeSize(context.getSizeType()))
        return std::nullopt;
    return unsigned_value(*value);
}

auto find_alternative(const clang::CXXRecordDecl* variant, clang::QualType type)
    -> std::optional<std::uint64_t> {
    const auto* specialization =
        llvm::dyn_cast_or_null<clang::ClassTemplateSpecializationDecl>(variant);
    if (specialization == nullptr) return std::nullopt;
    const auto arguments = specialization->getTemplateArgs().asArray();
    const auto types =
        arguments.size() == 1 && arguments.front().getKind() == clang::TemplateArgument::Pack
            ? arguments.front().getPackAsArray()
            : arguments;
    std::optional<std::uint64_t> found;
    for (std::size_t index = 0; index < types.size(); ++index) {
        if (types[index].getKind() != clang::TemplateArgument::Type ||
            ! variant->getASTContext().hasSameType(types[index].getAsType(), type))
            continue;
        if (found) return std::nullopt;
        found = index;
    }
    return found;
}

auto alternative(const clang::CXXRecordDecl* variant, const clang::TemplateArgument& argument)
    -> std::optional<std::uint64_t> {
    if (argument.getKind() == clang::TemplateArgument::Integral)
        return unsigned_value(argument.getAsIntegral());
    if (argument.getKind() == clang::TemplateArgument::Type)
        return find_alternative(variant, argument.getAsType());
    return std::nullopt;
}

auto alternative(const clang::CXXRecordDecl* variant, const clang::FunctionDecl& function)
    -> std::optional<std::uint64_t> {
    const auto* arguments = function.getTemplateSpecializationArgs();
    if (arguments == nullptr || arguments->size() == 0) return std::nullopt;
    return alternative(variant, arguments->get(0));
}

auto variant_accessor(const Call& call) -> bool {
    return call.function != nullptr && call.function->isInStdNamespace() &&
           call.function->getIdentifier() != nullptr && ! call.arguments.empty() &&
           (call.function->getName() == "get" || call.function->getName() == "get_if" ||
            call.function->getName() == "holds_alternative") &&
           is_variant(argument_record(*call.arguments.front()));
}

auto vector_borrow(llvm::StringRef name) -> bool {
    return name == "as_slice" || name == "as_mut_slice" || name == "deref" || name == "deref_mut" ||
           name == "as_ptr" || name == "as_mut_ptr" || name == "data" || name == "first" ||
           name == "last" || name == "first_mut" || name == "last_mut" || name == "at" ||
           name == "operator[]";
}

auto union_field(const Projection& projection) -> bool {
    return projection.field != nullptr && projection.field->getParent()->isUnion();
}

auto affects_payload(const Place& target, const Place& payload) -> bool {
    if (! target || overlap(target, payload) == Overlap::Disjoint) return false;
    return target.indirect || target.path.size() <= payload.path.size() ||
           union_field(target.path[payload.path.size()]);
}

auto permits_implicit_start(const clang::FieldDecl& field) -> bool {
    auto type = field.getASTContext().getBaseElementType(field.getType());
    if (type->isReferenceType()) return false;
    const auto* declared = record(type);
    if (declared == nullptr) return true;
    const auto* definition = declared->getDefinition();
    if (definition == nullptr || ! definition->hasTrivialDefaultConstructor()) return false;
    for (const auto* constructor : definition->ctors())
        if (constructor->isDefaultConstructor()) return ! constructor->isDeleted();
    return ! definition->hasUninitializedReferenceMember() &&
           llvm::none_of(definition->fields(), [&](const auto* field) {
               const auto member = field->getASTContext().getBaseElementType(field->getType());
               return member.isConstQualified() && member->isScalarType() &&
                      ! field->hasInClassInitializer();
           });
}

auto common_initial_field(const clang::FieldDecl& inactive,
                          const clang::FieldDecl& active,
                          const clang::FieldDecl& read_field,
                          const clang::Sema*      sema) -> bool {
    const auto* left  = record(inactive.getType());
    const auto* right = record(active.getType());
    if (left == nullptr || right == nullptr || (left = left->getDefinition()) == nullptr ||
        (right = right->getDefinition()) == nullptr || left->isUnion() || right->isUnion() ||
        ! left->isStandardLayout() || ! right->isStandardLayout())
        return false;
    const auto* owner = llvm::dyn_cast<clang::CXXRecordDecl>(inactive.getParent());
    if (owner == nullptr || ! owner->isStandardLayout()) return false;
    auto& context = inactive.getASTContext();
    for (auto [a, b] : llvm::zip(left->fields(), right->fields())) {
        auto a_type     = a->getType().getUnqualifiedType();
        auto b_type     = b->getType().getUnqualifiedType();
        auto compatible = sema != nullptr ? sema->IsLayoutCompatible(a_type, b_type)
                                          : context.hasSameType(a_type, b_type);
        if (! compatible || context.getDeclAlign(a, true) != context.getDeclAlign(b, true) ||
            a->hasAttr<clang::NoUniqueAddressAttr>() || b->hasAttr<clang::NoUniqueAddressAttr>() ||
            a->isBitField() != b->isBitField() ||
            (a->isBitField() && a->getBitWidthValue() != b->getBitWidthValue()))
            return false;
        if (a == &read_field) return true;
    }
    return false;
}

auto object_operation(const clang::Stmt& statement) -> bool {
    if (const auto* member = llvm::dyn_cast<clang::MemberExpr>(&statement)) {
        if (const auto* field = llvm::dyn_cast<clang::FieldDecl>(member->getMemberDecl()))
            return field->getParent()->isUnion();
    }
    if (const auto* declarations = llvm::dyn_cast<clang::DeclStmt>(&statement))
        for (const auto* declaration : declarations->decls())
            if (const auto* variable = llvm::dyn_cast<clang::VarDecl>(declaration)) {
                const auto* type = record(variable->getType());
                if (type != nullptr && (type->isUnion() || is_variant(type) || is_vec(type)))
                    return true;
            }
    const auto call = call_from(statement);
    if (variant_accessor(call)) return true;
    const auto* method = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(call.function);
    return method != nullptr && (is_variant(method->getParent()) || is_vec(method->getParent()));
}

auto has_object_operations(const clang::Stmt* statement) -> bool {
    if (statement == nullptr) return false;
    if (object_operation(*statement)) return true;
    if (llvm::isa<clang::LambdaExpr>(statement)) return false;
    return llvm::any_of(statement->children(), has_object_operations);
}

auto assignment_target(const clang::Stmt& statement) -> const clang::Expr* {
    if (const auto* assignment = llvm::dyn_cast<clang::BinaryOperator>(&statement);
        assignment != nullptr && assignment->getOpcode() == clang::BO_Assign)
        return assignment->getLHS();
    const auto  call   = call_from(statement);
    const auto* method = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(call.function);
    if (method != nullptr && method->isTrivial() &&
        (method->isCopyAssignmentOperator() || method->isMoveAssignmentOperator()))
        return call.receiver;
    return nullptr;
}

} // namespace

auto has_type_state_operations(const clang::FunctionDecl& function) -> bool {
    return has_object_operations(function.getBody());
}

auto payload_origin(const clang::FunctionDecl& function, const clang::Expr& expression)
    -> std::optional<Place> {
    const auto* value = value_expression(&expression);
    const auto  call  = call_from(*value);
    if (variant_accessor(call) && call.function->getName() != "holds_alternative") {
        const auto* source = call.arguments.front();
        auto        place  = resolve_place(function, source, PlaceKind::Storage);
        if (! place) return std::nullopt;
        if (! place.indirect) {
            const auto index = alternative(argument_record(*source), *call.function);
            place.path.push_back({ .index = index });
        }
        return place;
    }

    if (call.receiver != nullptr) {
        const auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(call.function);
        if (method != nullptr) {
            auto place = resolve_place(function, call.receiver, PlaceKind::Storage);
            if (place && is_variant(method->getParent()) && method->getIdentifier() != nullptr &&
                method->getName() == "emplace") {
                if (! place.indirect)
                    place.path.push_back({ .index = alternative(method->getParent(), *method) });
                return place;
            }
            if (place && is_vec(method->getParent()) && vector_borrow(method->getNameAsString()))
                return place;
        }
    }
    auto place = resolve_place(function, value, PlaceKind::Storage);
    if (! place || ! llvm::any_of(place.path, union_field)) return std::nullopt;
    return place;
}

auto TypeState::payload(const Place& place) const -> const Payload* {
    auto found = std::ranges::find(payloads_, place, &Payload::base);
    return found == payloads_.end() ? nullptr : &*found;
}

auto TypeState::set_payload(Place                 place,
                            std::set<Member>      active,
                            clang::SourceLocation location,
                            bool                  unknown) -> void {
    for (auto& item : payloads_)
        if (item.base == place) {
            item.active     = std::move(active);
            item.transition = location;
            item.unknown    = unknown;
            return;
        }
    payloads_.push_back({ std::move(place), std::move(active), location, unknown });
}

auto TypeState::forget(const Place& target) -> void {
    std::erase_if(payloads_, [&](const auto& fact) {
        return affects_payload(target, fact.base);
    });
    std::erase_if(capacities_, [&](const auto& fact) {
        return target && overlap(target, fact.vector) != Overlap::Disjoint;
    });
}

auto TypeState::merge(const TypeState& incoming) -> bool {
    bool changed = false;
    for (auto& fact : payloads_) {
        const auto* other = incoming.payload(fact.base);
        if (other == nullptr) {
            changed |= ! fact.unknown;
            fact.unknown = true;
            continue;
        }
        const auto size = fact.active.size();
        fact.active.insert(other->active.begin(), other->active.end());
        changed |= fact.active.size() != size || (other->unknown && ! fact.unknown);
        fact.unknown |= other->unknown;
    }
    for (const auto& other : incoming.payloads_) {
        if (payload(other.base) != nullptr) continue;
        set_payload(other.base, other.active, other.transition, true);
        changed = true;
    }
    std::erase_if(capacities_, [&](Capacity& fact) {
        const auto other = std::ranges::find(incoming.capacities_, fact.vector, &Capacity::vector);
        if (other == incoming.capacities_.end()) {
            changed = true;
            return true;
        }
        if (other->guaranteed < fact.guaranteed) {
            fact.guaranteed = other->guaranteed;
            changed         = true;
        }
        if (fact.length && other->length != fact.length) {
            fact.length.reset();
            changed = true;
        }
        return false;
    });
    return changed;
}

auto TypeState::initialize(const clang::FunctionDecl& function,
                           Place                      place,
                           clang::QualType            type,
                           const clang::Expr*         expression,
                           clang::SourceLocation      location) -> void {
    const auto* declared = record(type);
    expression           = value_expression(expression);
    const auto* list     = llvm::dyn_cast_or_null<clang::InitListExpr>(expression);
    if (list != nullptr && list->getSemanticForm() != nullptr) list = list->getSemanticForm();
    const auto* construct   = llvm::dyn_cast_or_null<clang::CXXConstructExpr>(expression);
    const auto* constructor = construct == nullptr ? nullptr : construct->getConstructor();
    if (declared != nullptr && declared->isUnion()) {
        if (list != nullptr) {
            const auto* field = list->getInitializedFieldInUnion();
            set_payload(place,
                        { field == nullptr ? Member { std::monostate {} } : Member { field } },
                        location);
            if (field != nullptr && list->getNumInits() != 0) {
                place.path.push_back({ .field = field });
                initialize(
                    function, std::move(place), field->getType(), list->getInit(0), location);
            }
        } else if (constructor == nullptr || constructor->isTrivial()) {
            if (constructor != nullptr && constructor->isCopyOrMoveConstructor()) {
                const auto* source =
                    payload(resolve_place(function, construct->getArg(0), PlaceKind::Storage));
                if (source != nullptr)
                    set_payload(std::move(place), source->active, location, source->unknown);
            } else if (! function.getASTContext().getLangOpts().CPlusPlus26) {
                set_payload(std::move(place), { std::monostate {} }, location);
            }
        }
        return;
    }
    if (is_variant(declared) && construct != nullptr) {
        const auto* source =
            construct->getNumArgs() == 0 ? nullptr : value_expression(construct->getArg(0));
        if (constructor->isDefaultConstructor()) {
            set_payload(std::move(place), { std::uint64_t {} }, location);
        } else if (constructor->isCopyOrMoveConstructor() && source != nullptr) {
            const auto* original = payload(resolve_place(function, source, PlaceKind::Storage));
            if (original != nullptr)
                set_payload(std::move(place), original->active, location, original->unknown);
        } else if (source != nullptr) {
            std::optional<std::uint64_t> index;
            const auto* tag = llvm::dyn_cast_or_null<clang::ClassTemplateSpecializationDecl>(
                record(source->getType()));
            if (tag != nullptr && tag->isInStdNamespace() && tag->getTemplateArgs().size() != 0 &&
                (tag->getName() == "in_place_index_t" || tag->getName() == "in_place_type_t"))
                index = alternative(declared, tag->getTemplateArgs().get(0));
            else if (source->getType()->isScalarType())
                index = find_alternative(declared, source->getType().getUnqualifiedType());
            if (index) set_payload(std::move(place), { *index }, location);
        }
        return;
    }
    if (is_vec(declared)) {
        if (constructor != nullptr && constructor->isDefaultConstructor()) {
            capacities_.push_back({ std::move(place), 0, 0 });
            return;
        }
        const auto  call   = expression == nullptr ? Call {} : call_from(*expression);
        const auto* method = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(call.function);
        if (method == nullptr || ! method->isStatic() || ! is_vec(method->getParent()) ||
            method->getIdentifier() == nullptr)
            return;
        const auto name = method->getName();
        if (name == "make" || name == "make_in") {
            capacities_.push_back({ std::move(place), 0, 0 });
        } else if ((name == "with_capacity" || name == "with_capacity_in" ||
                    name == "with_capacity_aligned_in") &&
                   ! call.arguments.empty()) {
            auto capacity = constant_size(function, call.arguments.front());
            if (capacity) capacities_.push_back({ std::move(place), *capacity, 0 });
        }
        return;
    }

    if (list == nullptr) return;
    if (const auto* array = function.getASTContext().getAsConstantArrayType(type)) {
        for (unsigned index = 0; index < list->getNumInits(); ++index) {
            auto element = place;
            element.path.push_back({ .index = index });
            initialize(function,
                       std::move(element),
                       array->getElementType(),
                       list->getInit(index),
                       location);
        }
    } else if (declared != nullptr && declared->getDefinition() != nullptr) {
        auto index = declared->getDefinition()->getNumBases();
        for (const auto* field : declared->getDefinition()->fields()) {
            if (field->isUnnamedBitField()) continue;
            if (index >= list->getNumInits()) break;
            auto member = place;
            member.path.push_back({ .field = field });
            initialize(
                function, std::move(member), field->getType(), list->getInit(index++), location);
        }
    }
}

auto TypeState::check_union(const Place&          place,
                            clang::SourceLocation location,
                            SafetyDiagnostic      diagnose,
                            const clang::Sema*    sema,
                            bool                  read_common_initial) const -> void {
    if (! place || place.indirect) return;
    auto base = place;
    base.path.clear();
    for (std::size_t index = 0; index < place.path.size(); ++index) {
        const auto& part = place.path[index];
        if (union_field(part)) {
            const auto* fact = payload(base);
            if (fact != nullptr) {
                const auto* child        = read_common_initial && index + 1 == place.path.size() - 1
                                               ? place.path.back().field
                                               : nullptr;
                bool        incompatible = llvm::any_of(fact->active, [&](const Member& active) {
                    const auto* member = std::get_if<const clang::FieldDecl*>(&active);
                    return member == nullptr ||
                           (*member != part.field &&
                            (child == nullptr ||
                             ! common_initial_field(*part.field, **member, *child, sema)));
                });
                if (incompatible) {
                    diagnose(SafetyProblem::InactivePayload, location, fact->transition);
                    return;
                }
            }
        }
        base.path.push_back(part);
    }
}

auto TypeState::change_union(const Place&          place,
                             clang::SourceLocation location,
                             InvalidatePlace       invalidate,
                             SafetyDiagnostic      diagnose,
                             bool                  ends) -> void {
    if (! place || place.indirect) return;
    auto base = place;
    base.path.clear();
    for (std::size_t index = 0; index < place.path.size(); ++index) {
        const auto& part = place.path[index];
        if (union_field(part)) {
            const auto* fact     = payload(base);
            const bool  last     = index + 1 == place.path.size();
            const bool  existing = fact != nullptr && ! fact->unknown && fact->active.size() == 1 &&
                                   fact->active.contains(part.field);
            if (ends) {
                if (last) {
                    invalidate(place, location);
                    forget(place);
                    set_payload(base, { std::monostate {} }, location);
                }
            } else if (! existing) {
                if (! permits_implicit_start(*part.field)) {
                    if (fact != nullptr)
                        diagnose(SafetyProblem::InactivePayload, location, fact->transition);
                    return;
                }
                if (fact == nullptr || fact->unknown) {
                    invalidate(base, location);
                } else {
                    for (const auto& previous : fact->active) {
                        if (const auto* member = std::get_if<const clang::FieldDecl*>(&previous);
                            member != nullptr && *member != part.field) {
                            auto replaced = base;
                            replaced.path.push_back({ .field = *member });
                            invalidate(replaced, location);
                        }
                    }
                }
                forget(base);
                set_payload(base, { part.field }, location);
            }
        }
        base.path.push_back(part);
    }
}

auto TypeState::variant_call(const clang::FunctionDecl& function,
                             const clang::Stmt&         statement,
                             const Call&                call,
                             InvalidatePlace            invalidate,
                             CheckPlaceWrite            write,
                             SafetyDiagnostic           diagnose) -> bool {
    const auto location = statement.getBeginLoc();
    if (variant_accessor(call)) {
        if (call.function->getName() == "get") {
            const auto* source = call.arguments.front();
            const auto  index  = alternative(argument_record(*source), *call.function);
            const auto* fact   = payload(resolve_place(function, source, PlaceKind::Storage));
            if (fact != nullptr && index &&
                (fact->active.size() != 1 || ! fact->active.contains(*index)))
                diagnose(SafetyProblem::InactivePayload, location, fact->transition);
        }
        return true;
    }

    const auto* method = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(call.function);
    if (method == nullptr || call.receiver == nullptr || ! is_variant(method->getParent()))
        return false;
    const auto place = resolve_place(function, call.receiver, PlaceKind::Storage);
    if (! place || place.indirect) return false;
    std::set<Member> next;
    bool             unknown = false;
    if (method->getIdentifier() != nullptr && method->getName() == "emplace") {
        const auto index = alternative(method->getParent(), *method);
        if (index) next.insert(*index);
    } else if (method->getOverloadedOperator() == clang::OO_Equal && ! call.arguments.empty()) {
        const auto* source   = call.arguments.front();
        const auto* original = payload(resolve_place(function, source, PlaceKind::Storage));
        if (original != nullptr && is_variant(argument_record(*source))) {
            next    = original->active;
            unknown = original->unknown;
        } else if (source->getType()->isScalarType()) {
            const auto index =
                find_alternative(method->getParent(), source->getType().getUnqualifiedType());
            if (index) next.insert(*index);
        }
        const auto* previous = payload(place);
        if (previous != nullptr && ! previous->unknown && ! unknown && next.size() == 1 &&
            previous->active == next) {
            // Assignment to the active value preserves that object itself.
            write(place, location);
            return true;
        }
    } else {
        return false;
    }

    if (const auto* previous = payload(place)) replacement_ = Replacement { &statement, *previous };
    invalidate(place, location);
    forget(place);
    if (! next.empty()) set_payload(place, std::move(next), location, unknown);
    return true;
}

auto TypeState::vector_call(const clang::FunctionDecl& function,
                            const clang::Stmt&         statement,
                            const Call&                call,
                            InvalidatePlace            invalidate,
                            CheckPlaceWrite            write) -> bool {
    const auto* method = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(call.function);
    if (method == nullptr || call.receiver == nullptr || ! is_vec(method->getParent()))
        return false;
    const auto name     = method->getNameAsString();
    const auto place    = resolve_place(function, call.receiver, PlaceKind::Storage);
    const auto location = statement.getBeginLoc();
    if (vector_borrow(name)) {
        if (! method->isConst() && place) write(place, location);
        return true;
    }

    if (! place || place.indirect) return false;
    auto       current = std::ranges::find(capacities_, place, &Capacity::vector);
    const bool push    = name == "push" || name == "push_back" || name == "emplace_back";
    const bool reserve = name == "reserve" || name == "reserve_exact";
    if (push || reserve) {
        const auto additional = push ? std::optional<std::uint64_t> { 1 }
                                : call.arguments.empty()
                                    ? std::nullopt
                                    : constant_size(function, call.arguments.front());
        if (current == capacities_.end() || ! current->length || ! additional ||
            std::numeric_limits<std::uint64_t>::max() - *current->length < *additional) {
            if (reserve && additional == 0) return true;
            invalidate(place, location);
            forget(place);
            return true;
        }
        const auto required = *current->length + *additional;
        if (required > current->guaranteed) invalidate(place, location);
        current->guaranteed = std::max(current->guaranteed, required);
        if (push) current->length = required;
        return true;
    }

    if (name == "clear") {
        if (current != capacities_.end()) current->length = 0;
        invalidate(place, location);
        return true;
    }
    if (name == "truncate" || name == "pop" || name == "pop_back") {
        if (current != capacities_.end() && current->length) {
            if (name == "truncate") {
                const auto length = call.arguments.empty()
                                        ? std::nullopt
                                        : constant_size(function, call.arguments.front());
                if (length && *length >= *current->length) return true;
                current->length = length;
            } else {
                if (*current->length == 0) return true;
                --*current->length;
            }
        }
        invalidate(place, location);
        return true;
    }
    return false;
}

auto TypeState::transfer(const clang::FunctionDecl& function,
                         const clang::CFGElement&   element,
                         InvalidatePlace            invalidate,
                         CheckPlaceWrite            write,
                         SafetyDiagnostic           diagnose,
                         const clang::Sema*         sema) -> bool {
    if (const auto lifetime = element.getAs<clang::CFGLifetimeEnds>()) {
        forget(Place { lifetime->getVarDecl(), {} });
        return false;
    }

    const auto item = element.getAs<clang::CFGStmt>();
    if (! item) return false;
    const auto& statement = *item->getStmt();
    if (const auto* declarations = llvm::dyn_cast<clang::DeclStmt>(&statement)) {
        for (const auto* declaration : declarations->decls()) {
            const auto* variable = llvm::dyn_cast<clang::VarDecl>(declaration);
            if (variable == nullptr || ! variable->hasLocalStorage() ||
                variable->getType()->isReferenceType())
                continue;
            auto place = Place { variable, {} };
            forget(place);
            initialize(function,
                       std::move(place),
                       variable->getType(),
                       variable->getInit(),
                       variable->getLocation());
        }
    } else if (const auto* cast = llvm::dyn_cast<clang::ImplicitCastExpr>(&statement);
               cast != nullptr && cast->getCastKind() == clang::CK_LValueToRValue &&
               ! llvm::isa<clang::DeclRefExpr>(cast->getSubExpr()->IgnoreParenImpCasts())) {
        check_union(resolve_place(function, cast->getSubExpr(), PlaceKind::Storage),
                    cast->getExprLoc(),
                    diagnose,
                    sema,
                    true);
    } else if (const auto* compound = llvm::dyn_cast<clang::CompoundAssignOperator>(&statement)) {
        check_union(resolve_place(function, compound->getLHS(), PlaceKind::Storage),
                    compound->getExprLoc(),
                    diagnose,
                    sema,
                    false);
    } else if (const auto* unary = llvm::dyn_cast<clang::UnaryOperator>(&statement)) {
        const auto place = resolve_place(function, unary->getSubExpr(), PlaceKind::Storage);
        if (unary->isIncrementDecrementOp())
            check_union(place, unary->getExprLoc(), diagnose, sema, false);
        if (unary->getOpcode() == clang::UO_AddrOf && place)
            std::erase_if(capacities_, [&](const auto& fact) {
                return overlap(place, fact.vector) != Overlap::Disjoint;
            });
    } else if (const auto* assignment = assignment_target(statement)) {
        const auto place = resolve_place(function, assignment, PlaceKind::Storage);
        if (place && ! place.indirect && llvm::any_of(place.path, union_field)) {
            change_union(place, statement.getBeginLoc(), invalidate, diagnose, false);
        } else if (place && ! place.indirect) {
            const auto* assigned = record(assignment->getType());
            if (assigned != nullptr && assigned->isUnion())
                invalidate(place, statement.getBeginLoc());
            forget(place);
        }
    } else if (const auto* allocation = llvm::dyn_cast<clang::CXXNewExpr>(&statement);
               allocation != nullptr && allocation->getNumPlacementArgs() == 1 &&
               allocation->getOperatorNew() != nullptr &&
               allocation->getOperatorNew()->isReservedGlobalPlacementOperator()) {
        const auto place =
            resolve_place(function, allocation->getPlacementArg(0), PlaceKind::Storage);
        if (place && llvm::any_of(place.path, union_field)) {
            auto       base   = place;
            const auto member = base.path.pop_back_val();
            if (union_field(member)) {
                invalidate(base, statement.getBeginLoc());
                forget(base);
                set_payload(std::move(base), { member.field }, statement.getBeginLoc());
            }
        }
    }

    const auto call = call_from(statement);
    if (call.function == nullptr) {
        const auto* invocation = llvm::dyn_cast<clang::CallExpr>(&statement);
        if (invocation != nullptr)
            if (const auto* pseudo = llvm::dyn_cast<clang::CXXPseudoDestructorExpr>(
                    invocation->getCallee()->IgnoreParens()))
                change_union(resolve_place(function, pseudo->getBase(), PlaceKind::Storage),
                             statement.getBeginLoc(),
                             invalidate,
                             diagnose,
                             true);
        return false;
    }
    if (variant_call(function, statement, call, invalidate, write, diagnose) ||
        vector_call(function, statement, call, invalidate, write))
        return true;
    const auto* destructor = llvm::dyn_cast<clang::CXXDestructorDecl>(call.function);
    if (destructor != nullptr && call.receiver != nullptr) {
        check_union(resolve_place(function, call.receiver, PlaceKind::Storage),
                    statement.getBeginLoc(),
                    diagnose,
                    sema,
                    false);
        change_union(resolve_place(function, call.receiver, PlaceKind::Storage),
                     statement.getBeginLoc(),
                     invalidate,
                     diagnose,
                     true);
    } else if (call.receiver != nullptr && assignment_target(statement) == nullptr) {
        check_union(resolve_place(function, call.receiver, PlaceKind::Storage),
                    statement.getBeginLoc(),
                    diagnose,
                    sema,
                    false);
    } else if (call.function->getIdentifier() != nullptr && call.function->isInStdNamespace() &&
               ! call.arguments.empty()) {
        const auto name  = call.function->getName();
        auto       place = resolve_place(function, call.arguments.front(), PlaceKind::Storage);
        if (place && ! place.path.empty() && union_field(place.path.back())) {
            if (name == "destroy_at") {
                change_union(place, statement.getBeginLoc(), invalidate, diagnose, true);
                return true;
            }
            if (name == "construct_at") {
                auto       base   = place;
                const auto member = base.path.pop_back_val();
                invalidate(base, statement.getBeginLoc());
                forget(base);
                set_payload(std::move(base), { member.field }, statement.getBeginLoc());
                return true;
            }
        }
    }
    return false;
}

auto TypeState::refine(const clang::FunctionDecl& function,
                       const clang::Expr*         condition,
                       bool                       true_edge) -> bool {
    condition = value_expression(condition);
    if (condition == nullptr) return true;
    if (const auto* unary = llvm::dyn_cast<clang::UnaryOperator>(condition);
        unary != nullptr && unary->getOpcode() == clang::UO_LNot)
        return refine(function, unary->getSubExpr(), ! true_edge);

    const auto call = call_from(*condition);
    if (call.function == nullptr || call.function->getIdentifier() == nullptr) return true;
    auto               expected = Member { std::monostate {} };
    const clang::Expr* target   = nullptr;
    if (call.function->getName() == "holds_alternative" && variant_accessor(call)) {
        target           = call.arguments.front();
        const auto index = alternative(argument_record(*target), *call.function);
        if (! index) return true;
        expected = *index;
    } else if (call.function->getName() == "valueless_by_exception" && call.receiver != nullptr &&
               is_variant(argument_record(*call.receiver))) {
        target = call.receiver;
    } else {
        return true;
    }

    auto place = resolve_place(function, target, PlaceKind::Storage);
    if (! place || place.indirect) return true;
    const auto* previous = payload(place);
    if (true_edge) {
        if (previous != nullptr && ! previous->unknown && ! previous->active.contains(expected))
            return false;
        set_payload(std::move(place), { expected }, condition->getExprLoc());
    } else if (previous != nullptr) {
        auto active = previous->active;
        active.erase(expected);
        if (active.empty()) {
            if (! previous->unknown) return false;
            std::erase_if(payloads_, [&](const auto& fact) {
                return fact.base == place;
            });
        } else {
            set_payload(
                std::move(place), std::move(active), previous->transition, previous->unknown);
        }
    }
    return true;
}

auto TypeState::exceptional_transfer(const clang::FunctionDecl& function,
                                     const clang::CFGElement&   element,
                                     InvalidatePlace            invalidate) -> void {
    const auto item = element.getAs<clang::CFGStmt>();
    if (! item) return;
    const auto& statement = *item->getStmt();
    const auto  call      = call_from(statement);
    const auto  location  = statement.getBeginLoc();
    const auto* method    = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(call.function);
    if (method != nullptr && is_variant(method->getParent()) && call.receiver != nullptr &&
        ((method->getIdentifier() != nullptr && method->getName() == "emplace") ||
         method->getOverloadedOperator() == clang::OO_Equal)) {
        auto place = resolve_place(function, call.receiver, PlaceKind::Storage);
        if (! place || place.indirect) return;
        if (replacement_ && replacement_->statement == &statement) {
            auto options = replacement_->previous.active;
            options.insert(std::monostate {});
            forget(place);
            set_payload(
                std::move(place), std::move(options), location, replacement_->previous.unknown);
        } else {
            forget(place);
        }
    } else if (method != nullptr && is_vec(method->getParent()) && call.receiver != nullptr) {
        auto place = resolve_place(function, call.receiver, PlaceKind::Storage);
        forget(place);
    } else {
        const clang::Expr* target = nullptr;
        if (const auto* allocation = llvm::dyn_cast<clang::CXXNewExpr>(&statement);
            allocation != nullptr && allocation->getNumPlacementArgs() == 1)
            target = allocation->getPlacementArg(0);
        if (call.function != nullptr && call.function->getIdentifier() != nullptr &&
            call.function->getName() == "construct_at" && call.function->isInStdNamespace() &&
            ! call.arguments.empty())
            target = call.arguments.front();
        if (target != nullptr) {
            auto place = resolve_place(function, target, PlaceKind::Storage);
            if (place && ! place.path.empty() && union_field(place.path.back())) {
                place.path.pop_back();
                invalidate(place, location);
                forget(place);
                set_payload(std::move(place), { std::monostate {} }, location);
            }
        }
    }
}

} // namespace safety_plugin
