module;

#include <clang/AST/ASTContext.h>
#include <clang/AST/Attr.h>
#include <clang/AST/DeclCXX.h>
#include <clang/AST/DeclTemplate.h>
#include <clang/AST/ExprCXX.h>
#include <clang/Analysis/CFG.h>
#include <llvm/ADT/SmallVector.h>

module safety;

import std;

#include "object_lifetime.hpp"

namespace safety_plugin
{
namespace
{

enum class LifetimeCall
{
    None,
    Address,
    Construct,
    Destroy,
    Launder,
    Start,
    BitCast,
    CopyBytes,
    SlotMake,
    SlotAddress,
    SlotWrite,
    SlotRead,
    SlotBorrow,
    SlotConsume,
};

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
    if (function->getBuiltinID() != 0 &&
        (name == "__builtin_memcpy" || name == "__builtin_memmove" || name == "memcpy" ||
         name == "memmove"))
        return LifetimeCall::CopyBytes;
    if (! function->isInStdNamespace()) {
        const auto* names = llvm::dyn_cast<clang::NamespaceDecl>(function->getDeclContext());
        if (names == nullptr || names->getName() != "rstd" ||
            ! names->getDeclContext()->isTranslationUnit())
            return LifetimeCall::None;
    }
    if (name == "addressof") return LifetimeCall::Address;
    if (name == "construct_at") return LifetimeCall::Construct;
    if (name == "destroy_at") return LifetimeCall::Destroy;
    if (name == "launder") return LifetimeCall::Launder;
    if (name == "start_lifetime_as") return LifetimeCall::Start;
    if (name == "bit_cast") return LifetimeCall::BitCast;
    if (name == "memcpy" || name == "memmove") return LifetimeCall::CopyBytes;
    return LifetimeCall::None;
}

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

} // namespace

auto has_object_lifetime_operations(const clang::FunctionDecl& function) -> bool {
    auto pending = llvm::SmallVector<const clang::Stmt*, 32> { function.getBody() };
    while (! pending.empty()) {
        const auto* statement = pending.pop_back_val();
        if (statement == nullptr) continue;
        if (const auto* call = llvm::dyn_cast<clang::CallExpr>(statement);
            call != nullptr && lifetime_call(call->getDirectCallee()) != LifetimeCall::None)
            return true;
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
    auto        check_storage =
        [&](const Target& target, clang::QualType type, clang::SourceLocation loc) {
            const auto& address = target.address;
            const auto  width   = static_size(context, type);
            if (width <= 0) return false;
            const auto alignment = context.getTypeAlignInChars(type).getQuantity();
            if ((address.place.path.empty() && ! address.declared_type.isNull() &&
                 address.declared_type.isConstQualified()) ||
                address.offset < 0 || address.offset > address.size ||
                width > address.size - address.offset || address.alignment < alignment ||
                address.offset % alignment != 0) {
                diagnose(SafetyProblem::ObjectStorage, loc, address.place.root->getLocation());
                return false;
            }
            for (const auto& fact : state_at(address, type))
                if (fact.status == Status::StorageEnded) {
                    diagnose(SafetyProblem::ObjectLifetime, loc, fact.transition);
                    return false;
                }
            return true;
        };

    if (const auto allocator = element.getAs<clang::CFGNewAllocator>()) {
        const auto* expr = allocator->getAllocatorExpr();
        for (const auto& target : address_of(function, placement(*expr)))
            if (check_storage(target, expr->getAllocatedType(), expr->getBeginLoc()))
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
        auto type = allocation->getAllocatedType();
        auto status =
            allocation->hasInitializer() &&
                    (type->isScalarType() || opaque_construction(*allocation->getInitializer()) ||
                     allocation->getInitializationStyle() != clang::CXXNewInitializationStyle::None)
                ? Status::Live
                : Status::Uninitialized;
        for (const auto& target : address_of(function, placement(*allocation)))
            if (check_storage(target, type, location))
                change(function, target, type, status, location, invalidate);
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
            if (initializes && check_storage(target, type, location)) {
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
    if (operation == LifetimeCall::CopyBytes) {
        if (call.arguments.size() != 3) return;
        const auto  size   = signed_constant(function, call.arguments[2]);
        const auto* source = call.arguments[1]->IgnoreParenImpCasts();
        const auto  type   = source->getType()->getPointeeType();
        if (! size || type.isNull() || ! type->isScalarType() ||
            *size != static_size(context, type))
            return;
        const auto sources = address_of(function, source);
        if (sources.empty()) return;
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
        for (const auto& target : address_of(function, call.arguments.front()))
            if (target.address.implicit_objects && check_storage(target, type, location))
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
            if (check_storage(target, type, location))
                change(function,
                       target,
                       type,
                       operation == LifetimeCall::Start && ! target.address.initialized_storage
                           ? Status::Uninitialized
                           : Status::Live,
                       location,
                       invalidate);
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
