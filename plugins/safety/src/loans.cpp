module safety;

import std;
import lito.plugin;
import :annotations;
import :borrow;
import :borrow_escape;
import :loans;
import :place;

namespace safety_plugin
{

namespace
{

auto has_loan_annotation(const clang::FunctionDecl& function, llvm::StringRef name) -> bool {
    return llvm::any_of(function.specific_attrs<clang::AnnotateAttr>(), [&](const auto* attr) {
        return annotation_name(*attr) == name;
    });
}

auto declared_permission(const clang::FunctionDecl& function) -> LoanPermission {
    const auto shared    = has_loan_annotation(function, shared_loan_annotation);
    const auto exclusive = has_loan_annotation(function, exclusive_loan_annotation);
    if (shared == exclusive) return LoanPermission::Legacy;
    return shared ? LoanPermission::Shared : LoanPermission::Exclusive;
}

auto loan_location(const Borrow& borrow) -> clang::SourceLocation {
    if (borrow.loan != nullptr) return borrow.loan->getExprLoc();
    if (borrow.view != nullptr) return borrow.view->getLocation();
    return {};
}

auto live_loan(const Borrow& borrow, const LiveViews& live) -> bool {
    return borrow.invalidation.isInvalid() &&
           (borrow.escaped || (borrow.moved.isInvalid() && live_view(live, borrow)));
}

auto check_access(const BorrowState&    state,
                  const LiveViews&      live,
                  const Place&          storage,
                  const Borrow*         through,
                  bool                  writes,
                  bool                  creates,
                  clang::SourceLocation location,
                  SafetyDiagnostic      diagnose) -> void {
    if (! storage) return;
    if (through != nullptr && through->permission != LoanPermission::Exclusive && writes &&
        ! creates &&
        (through->permission == LoanPermission::Shared || ! through->parents.empty())) {
        diagnose(SafetyProblem::BorrowConflict, location, loan_location(*through));
        return;
    }
    for (const auto& live_borrow : state) {
        if (! live_loan(live_borrow, live) ||
            overlap(live_borrow.owner, storage) == Overlap::Disjoint)
            continue;
        if (through != nullptr && live_borrow.loan != nullptr &&
            ((! creates && through->loan == live_borrow.loan && ! live_borrow.escaped) ||
             llvm::is_contained(through->parents, live_borrow.loan)))
            continue;
        if (live_borrow.permission == LoanPermission::Exclusive ||
            (writes && live_borrow.permission == LoanPermission::Shared) ||
            (creates && writes && live_borrow.permission == LoanPermission::Legacy)) {
            diagnose(SafetyProblem::BorrowConflict, location, loan_location(live_borrow));
            return;
        }
    }
}

} // namespace

auto loan_permission(const clang::FunctionDecl& function) -> LoanPermission {
    auto permission = declared_permission(*function.getCanonicalDecl());
    if (permission != LoanPermission::Legacy) return permission;
    const auto* pattern = function.getTemplateInstantiationPattern();
    if (pattern == nullptr || pattern == &function) return LoanPermission::Legacy;
    return declared_permission(*pattern->getCanonicalDecl());
}

auto aggregate_loan_origin(const clang::FunctionDecl& function, const clang::Expr& expression)
    -> std::optional<Place> {
    const auto* list = llvm::dyn_cast<clang::InitListExpr>(expression.IgnoreParenImpCasts());
    if (list == nullptr) return std::nullopt;
    if (const auto* semantic = list->getSemanticForm()) list = semantic;
    const auto* record = list->getType()->getAsCXXRecordDecl();
    if (record == nullptr || record->isUnion() || record->getNumBases() != 0 ||
        ! record->isAggregate())
        return std::nullopt;

    auto     storage = std::optional<Place> {};
    unsigned index   = 0;
    for (const auto* field : record->fields()) {
        if (field->isUnnamedBitField()) continue;
        if (index >= list->getNumInits()) return std::nullopt;
        const auto* value = list->getInit(index++);
        const auto  type  = field->getType();
        if (type->isIntegralOrEnumerationType() || type->isFloatingType()) continue;
        if (storage || value == nullptr || (! type->isPointerType() && ! type->isReferenceType()))
            return std::nullopt;
        auto place = resolve_place(function, value, PlaceKind::Storage);
        if (! place || place.indirect) return std::nullopt;
        storage.emplace(std::move(place));
    }
    return storage;
}

auto validate_loan_contract(
    const clang::FunctionDecl& function,
    llvm::function_ref<void(clang::SourceLocation, llvm::StringRef, clang::SourceLocation)>
        diagnose) -> void {
    const auto shared    = has_loan_annotation(function, shared_loan_annotation);
    const auto exclusive = has_loan_annotation(function, exclusive_loan_annotation);
    if (! shared && ! exclusive) return;
    const auto& first = *function.getCanonicalDecl();
    if (shared && exclusive) {
        diagnose(function.getLocation(), "safety: conflicting borrowing permissions", {});
        return;
    }
    if (declared_permission(first) != declared_permission(function)) {
        diagnose(function.getLocation(),
                 "safety: borrowing permission belongs on the first declaration",
                 first.getLocation());
        return;
    }
    if (function.isDependentContext()) return;
    const auto result = function.getReturnType();
    if (! result.isNull() && ! result->isDependentType() && ! result->getContainedAutoType() &&
        ! result->isRecordType()) {
        diagnose(function.getLocation(),
                 "safety: borrowing permission requires a returned view value",
                 {});
        return;
    }
    unsigned sources  = 0;
    bool     writable = false;
    if (const auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(&function)) {
        if (method->isVirtual()) {
            diagnose(function.getLocation(),
                     "safety: virtual functions cannot declare a borrowing permission",
                     {});
            return;
        }
        if (method->isImplicitObjectMemberFunction() &&
            clang::lifetimes::implicitObjectParamIsLifetimeBound(method)) {
            ++sources;
            writable = ! method->isConst();
        }
    }
    for (const auto* parameter : function.parameters()) {
        if (! parameter->hasAttr<clang::LifetimeBoundAttr>()) continue;
        ++sources;
        auto storage = parameter->getType()->getPointeeType();
        writable |= ! storage.isNull() && ! storage.isConstQualified();
    }
    if (sources != 1 || (exclusive && ! writable))
        diagnose(function.getLocation(),
                 exclusive
                     ? "safety: exclusive borrowing requires one writable lifetimebound source"
                     : "safety: shared borrowing requires one lifetimebound source",
                 {});
}

auto extend_loan(Borrow& borrow, LoanPermission permission, const clang::Expr& site, bool reborrow)
    -> void {
    if (permission == LoanPermission::Legacy && (! reborrow || borrow.loan == nullptr)) return;
    borrow.unproven |= reborrow && permission == LoanPermission::Exclusive &&
                       borrow.permission != LoanPermission::Exclusive;
    if (borrow.loan != nullptr && ! llvm::is_contained(borrow.parents, borrow.loan))
        borrow.parents.push_back(borrow.loan);
    borrow.permission = permission;
    borrow.loan       = &site;
    borrow.escaped    = false;
}

auto live_view(const LiveViews& live, const Borrow& borrow) -> bool {
    const auto entry = live.find(borrow.view);
    return entry != live.end() && llvm::any_of(entry->second, [&](const auto& path) {
               return borrow_path_prefix(path, borrow.value_path) ||
                      borrow_path_prefix(borrow.value_path, path);
           });
}

auto check_loan_access(const BorrowState&    state,
                       const LiveViews&      live,
                       const Place&          storage,
                       const clang::VarDecl* view,
                       const EscapePath&     path,
                       bool                  writes,
                       clang::SourceLocation location,
                       SafetyDiagnostic      diagnose) -> void {
    bool through_view = false;
    for (const auto& borrow : state) {
        if (view == nullptr || borrow.view != view ||
            (! borrow_path_prefix(path, borrow.value_path) &&
             ! borrow_path_prefix(borrow.value_path, path)))
            continue;
        through_view = true;
        if (borrow.moved.isValid())
            diagnose(SafetyProblem::MovedBorrow, location, borrow.moved);
        else if (borrow.invalidation.isInvalid())
            check_access(state, live, borrow.owner, &borrow, writes, false, location, diagnose);
    }
    if (! through_view)
        check_access(state, live, storage, nullptr, writes, false, location, diagnose);
}

auto check_new_loan(const BorrowState& state,
                    const LiveViews&   live,
                    const Borrow&      borrow,
                    SafetyDiagnostic   diagnose) -> void {
    if (borrow.loan == nullptr) return;
    const auto location = borrow.loan->getExprLoc();
    if (borrow.unproven || ! borrow.owner) {
        diagnose(SafetyProblem::BorrowPermissionContract, location, loan_location(borrow));
        return;
    }
    check_access(state,
                 live,
                 borrow.owner,
                 &borrow,
                 borrow.permission == LoanPermission::Exclusive,
                 true,
                 location,
                 diagnose);
}

auto transfer_loan(BorrowState&          state,
                   BorrowState&          binding,
                   const clang::VarDecl& source,
                   const clang::Expr&    operation,
                   bool                  moving,
                   SafetyDiagnostic      diagnose) -> void {
    for (auto& borrow : binding) {
        if (borrow.permission != LoanPermission::Exclusive || borrow.moved.isValid()) continue;
        const auto location = operation.getExprLoc();
        if (! moving) {
            diagnose(SafetyProblem::ExclusiveBorrowCopy, location, loan_location(borrow));
            continue;
        }
        for (auto& previous : state)
            if (previous.view == &source && previous.loan == borrow.loan &&
                ! previous.moved.isValid())
                previous.moved = location;
    }
}

auto expire_loan_binding(BorrowState&          state,
                         const clang::VarDecl& binding,
                         bool                  loans_only,
                         const EscapePath&     path) -> void {
    const auto matches = [&](const Borrow& borrow) {
        return borrow.view == &binding && (! loans_only || borrow.loan != nullptr) &&
               borrow_path_prefix(path, borrow.value_path);
    };
    for (auto& borrow : state)
        if (matches(borrow) && borrow.escaped) borrow.view = nullptr;
    std::erase_if(state, matches);
}

auto same_loan(const Borrow& lhs, const Borrow& rhs) -> bool {
    return lhs.permission == rhs.permission && lhs.loan == rhs.loan && lhs.parents == rhs.parents &&
           lhs.moved.isValid() == rhs.moved.isValid() && lhs.escaped == rhs.escaped &&
           lhs.unproven == rhs.unproven;
}

} // namespace safety_plugin
