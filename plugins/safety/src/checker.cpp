module safety;

import std;
import lito.plugin;
import :annotations;
import :borrow;
import :checker;
import :effects;
import :lifetimes;
import :loans;
import :object_lifetime;
import :operations;
import :scoped_noalias;

namespace safety_plugin
{

auto has_unsafe_annotation(const clang::Decl& declaration) -> bool {
    for (const auto* attribute : declaration.specific_attrs<clang::AnnotateAttr>())
        if (annotation_name(*attribute) == "unsafe") return true;
    return false;
}

auto own_unsafe_contract(const clang::FunctionDecl& function) -> bool {
    for (const auto* declaration : function.redecls())
        if (has_unsafe_annotation(*declaration)) return true;
    if (const auto* pattern = function.getTemplateInstantiationPattern();
        pattern != nullptr && pattern != &function)
        return own_unsafe_contract(*pattern);
    return false;
}

enum class Operation : unsigned
{
    Annotation,
    InvalidatedBorrow,
    DestructorBorrow,
    EscapingBorrow,
    StoredBorrow,
    OutputBorrow,
    BorrowContract,
    LifetimeContract,
    CaptureContract,
    MovedOwner,
    PossiblyMovedOwner,
    MoveWithBorrow,
    ConsumeContract,
    PreserveOwnerContract,
    OwnerDeclaration,
    ObjectLifetime,
    ObjectStorage,
    Launder,
    InactivePayload,
    BorrowConflict,
    ParameterAlias,
    ExclusiveBorrowCopy,
    MovedBorrow,
    BorrowPermissionContract,
    CoroutineHandle,
    CoroutineFrameBorrow,
    EscapingCoroutine,
    ExpiredCoroutineCapture,
    Dereference,
    Arrow,
    Subscript,
    Arithmetic,
    New,
    Delete,
    Cast,
    Call,
    Address,
    Override,
    Destructor
};

struct Evaluation {
    bool                  allowed {};
    bool                  range_lowering {};
    const clang::Expr*    direct_reference {};
    clang::SourceLocation use;
    bool*                 creates_borrow {};
    bool*                 uses_owner {};
};

class Checker : public clang::RecursiveASTVisitor<Checker> {
    using Visitor = clang::RecursiveASTVisitor<Checker>;

    clang::CompilerInstance&                             compiler_;
    Evaluation                                           evaluation_;
    std::unordered_set<const clang::FunctionDecl*>       functions_;
    std::unordered_map<const clang::FunctionDecl*, bool> contracts_;
    std::unordered_set<std::uint64_t>                    reported_;
    std::unordered_set<const clang::CXXCtorInitializer*> initializers_;
    std::vector<const clang::CallExpr*>                  scope_markers_;
    struct FunctionCheck {
        const clang::FunctionDecl* function;
        bool                       creates_borrow;
        bool                       uses_owner;
    };
    std::vector<FunctionCheck> checks_;

    auto local(clang::SourceLocation location) const -> bool {
        const auto& sources = compiler_.getSourceManager();
        return location.isValid() && ! sources.isInSystemHeader(sources.getExpansionLoc(location));
    }

    auto report(clang::SourceLocation location, Operation operation, llvm::StringRef message)
        -> bool {
        if (! local(location)) return false;
        const auto key = (static_cast<std::uint64_t>(location.getRawEncoding()) << 8) |
                         static_cast<unsigned>(operation);
        if (! reported_.insert(key).second) return false;
        lito::plugin::report_error(compiler_.getDiagnostics(), location, message);
        return true;
    }

    auto require(const clang::Stmt& statement,
                 Evaluation         evaluation,
                 Operation          operation,
                 llvm::StringRef    message) -> void {
        if (! evaluation.allowed)
            report(evaluation.use.isValid() ? evaluation.use : statement.getBeginLoc(),
                   operation,
                   message);
    }

    auto contract(const clang::FunctionDecl& function) -> bool {
        const auto* canonical = function.getCanonicalDecl();
        if (const auto found = contracts_.find(canonical); found != contracts_.end())
            return found->second;
        auto unsafe = own_unsafe_contract(function) || requires_unsafe_memory_call(function);
        if (const auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(&function))
            for (const auto* overridden : method->overridden_methods())
                unsafe |= contract(*overridden);
        contracts_.emplace(canonical, unsafe);
        return unsafe;
    }

    auto validate_annotations(const clang::Decl& node) -> void {
        for (const auto* attr : node.specific_attrs<clang::AnnotateAttr>())
            if (const auto error = annotation_error(node, *attr); ! error.empty())
                report(attr->getLocation(),
                       Operation::Annotation,
                       std::format("safety: {} '{}'", error.str(), annotation_name(*attr).str()));
    }

    auto validate_function(clang::FunctionDecl& function) -> void {
        for (const auto* parameter : function.parameters()) validate_annotations(*parameter);
        if (! own_unsafe_contract(function) && ! requires_unsafe_memory_call(function)) return;
        if (llvm::isa<clang::CXXDestructorDecl>(function))
            report(function.getLocation(),
                   Operation::Destructor,
                   "safety: destructor declarations cannot have an unsafe contract");
        if (const auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(&function))
            for (const auto* overridden : method->overridden_methods())
                if (! contract(*overridden)) {
                    report(function.getLocation(),
                           Operation::Override,
                           "safety: override cannot strengthen a safe base contract");
                    break;
                }
    }

    auto declaration(clang::Decl* declaration, Evaluation evaluation) -> void {
        const auto saved = std::exchange(evaluation_, evaluation);
        TraverseDecl(declaration);
        evaluation_ = saved;
    }

    auto function(clang::FunctionDecl& function) -> void {
        validate_function(function);
        validate_owner_contract(function, [&](auto location, auto message, auto original) {
            if (report(location, Operation::OwnerDeclaration, message) && original.isValid())
                compiler_.getDiagnostics().Report(
                    original,
                    compiler_.getDiagnostics().getCustomDiagID(clang::DiagnosticsEngine::Note,
                                                               "first declaration is here"));
        });
        validate_loan_contract(function, [&](auto location, auto message, auto original) {
            if (report(location, Operation::BorrowPermissionContract, message) &&
                original.isValid())
                compiler_.getDiagnostics().Report(
                    original,
                    compiler_.getDiagnostics().getCustomDiagID(clang::DiagnosticsEngine::Note,
                                                               "first declaration is here"));
        });
        if (function.isDependentContext() || function.getDescribedFunctionTemplate() != nullptr ||
            ! function.isThisDeclarationADefinition() ||
            ! functions_.insert(function.getCanonicalDecl()).second)
            return;
        if (function.isImplicit() && ! llvm::isa<clang::CXXConstructorDecl>(function)) {
            const auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(&function);
            if (method == nullptr || ! method->getParent()->isLambda() ||
                method->getOverloadedOperator() != clang::OO_Call)
                return;
        }
        bool             creates_borrow = false;
        bool             uses_owner     = false;
        const Evaluation evaluation { .creates_borrow = &creates_borrow,
                                      .uses_owner     = &uses_owner };
        if (auto* constructor = llvm::dyn_cast<clang::CXXConstructorDecl>(&function))
            for (const auto* initializer : constructor->inits())
                if (! initializer->isInClassMemberInitializer())
                    statement(initializer->getInit(), evaluation);
        statement(function.getBody(), evaluation);
        checks_.push_back({ &function, creates_borrow, uses_owner });
    }

    auto check(const FunctionCheck& entry, const EffectIndex& index) -> void {
        const auto& function = *entry.function;
        check_function_effects(
            function,
            entry.creates_borrow,
            entry.uses_owner,
            index,
            compiler_.getSema(),
            [&](SafetyProblem problem, auto location, auto related) {
                auto&      diagnostics        = compiler_.getDiagnostics();
                const auto report_with_origin = [&](Operation operation, llvm::StringRef message) {
                    if (report(location, operation, message) && related.isValid())
                        diagnostics.Report(
                            related,
                            diagnostics.getCustomDiagID(clang::DiagnosticsEngine::Note,
                                                        "related operation is here"));
                };
                switch (problem) {
                case SafetyProblem::CoroutineHandle:
                    report_with_origin(
                        Operation::CoroutineHandle,
                        "safety: coroutine handle operation requires a live suspended frame");
                    break;
                case SafetyProblem::CoroutineFrameBorrow:
                    report_with_origin(Operation::CoroutineFrameBorrow,
                                       "safety: returning a borrow of a coroutine frame");
                    break;
                case SafetyProblem::EscapingCoroutine:
                    report_with_origin(Operation::EscapingCoroutine,
                                       "safety: coroutine can outlive a captured local borrow");
                    break;
                case SafetyProblem::ExpiredCoroutineCapture:
                    report_with_origin(Operation::ExpiredCoroutineCapture,
                                       "safety: use of a coroutine with an expired capture");
                    break;
                case SafetyProblem::ObjectLifetime:
                    report_with_origin(Operation::ObjectLifetime,
                                       "safety: access outside the lifetime of an object");
                    break;
                case SafetyProblem::ObjectStorage:
                    report_with_origin(Operation::ObjectStorage,
                                       "safety: storage does not fit the object");
                    break;
                case SafetyProblem::Launder:
                    report_with_origin(
                        Operation::Launder,
                        "safety: launder requires a live object of the requested type");
                    break;
                case SafetyProblem::InactivePayload:
                    report_with_origin(Operation::InactivePayload,
                                       "safety: access to a possibly inactive payload");
                    break;
                case SafetyProblem::BorrowConflict:
                    report_with_origin(Operation::BorrowConflict,
                                       "safety: access conflicts with a live borrow");
                    break;
                case SafetyProblem::ParameterAlias:
                case SafetyProblem::PossibleParameterAlias:
                    if (report(location,
                               Operation::ParameterAlias,
                               problem == SafetyProblem::ParameterAlias
                                   ? "safety: arguments overlap where the callee requires disjoint "
                                     "storage"
                                   : "safety: arguments may overlap where the callee requires "
                                     "disjoint storage") &&
                        related.isValid())
                        diagnostics.Report(related,
                                           diagnostics.getCustomDiagID(
                                               clang::DiagnosticsEngine::Note,
                                               "conflicting operation in the callee is here"));
                    break;
                case SafetyProblem::ExclusiveBorrowCopy:
                    report_with_origin(Operation::ExclusiveBorrowCopy,
                                       "safety: cannot copy an exclusive borrow");
                    break;
                case SafetyProblem::MovedBorrow:
                    report_with_origin(Operation::MovedBorrow, "safety: use of a moved borrow");
                    break;
                case SafetyProblem::BorrowPermissionContract:
                    report_with_origin(
                        Operation::BorrowPermissionContract,
                        "safety: borrowed result does not satisfy its permission contract");
                    break;
                case SafetyProblem::DestructorBorrow:
                    if (report(location,
                               Operation::DestructorBorrow,
                               "safety: destructor may use an invalidated borrow"))
                        diagnostics.Report(
                            related,
                            diagnostics.getCustomDiagID(clang::DiagnosticsEngine::Note,
                                                        "borrowed source may expire here"));
                    break;
                case SafetyProblem::InvalidatedBorrow:
                    if (report(location,
                               Operation::InvalidatedBorrow,
                               "safety: use of a potentially invalidated borrow"))
                        diagnostics.Report(
                            related,
                            diagnostics.getCustomDiagID(clang::DiagnosticsEngine::Note,
                                                        "the borrow can become invalid here"));
                    break;
                case SafetyProblem::EscapingBorrow:
                    if (report(location,
                               Operation::EscapingBorrow,
                               "safety: returning a borrow of a local object"))
                        diagnostics.Report(
                            related,
                            diagnostics.getCustomDiagID(clang::DiagnosticsEngine::Note,
                                                        "borrowed object is declared here"));
                    break;
                case SafetyProblem::StoredBorrow:
                    report_with_origin(
                        Operation::StoredBorrow,
                        "safety: storing a borrow that may not outlive static storage");
                    break;
                case SafetyProblem::RetainedBorrow:
                    report_with_origin(Operation::StoredBorrow,
                                       "safety: retained argument can outlive a captured borrow");
                    break;
                case SafetyProblem::OutputBorrow:
                    report_with_origin(
                        Operation::OutputBorrow,
                        "safety: storing a borrow in an output that may outlive its source");
                    break;
                case SafetyProblem::CaptureContract:
                    report_with_origin(
                        Operation::CaptureContract,
                        "safety: borrow is stored outside the declared capture targets");
                    break;
                case SafetyProblem::LifetimeContract:
                    report_with_origin(
                        Operation::LifetimeContract,
                        "safety: borrow source does not match the declared lifetime");
                    break;
                case SafetyProblem::BorrowContract:
                    if (report(location,
                               Operation::BorrowContract,
                               "safety: operation can invalidate a borrow protected by "
                               "'safety::not_invalidating'"))
                        diagnostics.Report(related,
                                           diagnostics.getCustomDiagID(
                                               clang::DiagnosticsEngine::Note,
                                               "protected receiver or parameter is declared here"));
                    break;
                case SafetyProblem::MovedOwner:
                case SafetyProblem::PossiblyMovedOwner: {
                    const auto possible = problem == SafetyProblem::PossiblyMovedOwner;
                    if (report(location,
                               possible ? Operation::PossiblyMovedOwner : Operation::MovedOwner,
                               possible ? "safety: use of a possibly moved owner"
                                        : "safety: use of a moved owner"))
                        diagnostics.Report(
                            related,
                            possible
                                ? diagnostics.getCustomDiagID(clang::DiagnosticsEngine::Note,
                                                              "the owner may have been moved here")
                                : diagnostics.getCustomDiagID(clang::DiagnosticsEngine::Note,
                                                              "the owner was moved here"));
                    break;
                }
                case SafetyProblem::MoveWithBorrow:
                    if (report(location,
                               Operation::MoveWithBorrow,
                               "safety: cannot move an owner while a borrow is still live"))
                        diagnostics.Report(
                            related,
                            diagnostics.getCustomDiagID(clang::DiagnosticsEngine::Note,
                                                        "the live borrow is declared here"));
                    break;
                case SafetyProblem::ConsumeContract:
                    if (report(location,
                               Operation::ConsumeContract,
                               "safety: 'safety::consumes' contract does not leave the owner moved "
                               "on every normal return"))
                        diagnostics.Report(
                            related,
                            diagnostics.getCustomDiagID(
                                clang::DiagnosticsEngine::Note,
                                "the consumed receiver or parameter is declared here"));
                    break;
                case SafetyProblem::PreserveOwnerContract:
                    if (report(location,
                               Operation::PreserveOwnerContract,
                               "safety: operation can move an owner protected by "
                               "'safety::preserves_owner'"))
                        diagnostics.Report(
                            related,
                            diagnostics.getCustomDiagID(
                                clang::DiagnosticsEngine::Note,
                                "the protected receiver or parameter is declared here"));
                    break;
                }
            });
    }

    auto function_address(const clang::FunctionDecl& function,
                          const clang::Stmt&         expression,
                          Evaluation                 evaluation) -> void {
        if (&expression == evaluation.direct_reference) return;
        if (contract(function))
            require(expression,
                    evaluation,
                    Operation::Address,
                    "safety: taking an unsafe function address requires an unsafe block");
    }

    static auto pointer(clang::QualType type) -> bool {
        return ! type.isNull() && ! type->isDependentType() && type->isPointerType();
    }

    // Constant evaluation of a call can differ from its runtime result.
    static auto fixed_integer(const clang::Expr& expression) -> bool {
        const auto* node = expression.IgnoreParenImpCasts();
        if (const auto* binary = llvm::dyn_cast<clang::BinaryOperator>(node))
            return fixed_integer(*binary->getLHS()) && fixed_integer(*binary->getRHS());
        return llvm::isa<clang::IntegerLiteral,
                         clang::DeclRefExpr,
                         clang::SubstNonTypeTemplateParmExpr>(node);
    }

    auto bounded_subscript(const clang::ArraySubscriptExpr& subscript) const -> bool {
        const auto* decay =
            llvm::dyn_cast<clang::ImplicitCastExpr>(subscript.getBase()->IgnoreParens());
        if (! decay || decay->getCastKind() != clang::CK_ArrayToPointerDecay) return false;
        auto&       context = compiler_.getASTContext();
        const auto* array   = context.getAsConstantArrayType(decay->getSubExpr()->getType());
        if (! array) return false;
        const auto extent = array->getZExtSize();
        auto       bound  = [&](const clang::Expr& expression) -> std::optional<std::uint64_t> {
            if (expression.isValueDependent() || ! fixed_integer(expression)) return std::nullopt;
            const auto value = expression.getIntegerConstantExpr(context);
            if (! value || value->isNegative() || value->getActiveBits() > 64) return std::nullopt;
            return value->getZExtValue();
        };
        const auto* index = subscript.getIdx()->IgnoreParens();
        if (auto value = bound(*index)) return *value < extent;

        const auto* binary = llvm::dyn_cast<clang::BinaryOperator>(index);
        if (! binary || ! binary->getType()->isUnsignedIntegerType()) return false;
        if (binary->getOpcode() == clang::BO_Rem) {
            auto divisor = bound(*binary->getRHS());
            return divisor && *divisor != 0 && *divisor <= extent;
        }
        if (binary->getOpcode() == clang::BO_And) {
            for (const auto* operand : { binary->getLHS(), binary->getRHS() })
                if (auto mask = bound(*operand); mask && *mask < extent) return true;
        }
        return false;
    }

    static auto implicit_range_operand(const clang::Expr& expression, Evaluation evaluation)
        -> bool {
        if (! evaluation.range_lowering) return false;
        const auto* reference =
            llvm::dyn_cast<clang::DeclRefExpr>(expression.IgnoreParenImpCasts());
        return reference != nullptr && reference->getDecl()->isImplicit();
    }

    static auto safe_arrow_base(const clang::Expr& expression) -> bool {
        const auto* base = expression.IgnoreParenImpCasts();
        if (llvm::isa<clang::CXXThisExpr>(base)) return true;
        const auto* call   = llvm::dyn_cast<clang::CallExpr>(base);
        const auto* callee = call == nullptr ? nullptr : call->getDirectCallee();
        return callee != nullptr && callee->getOverloadedOperator() == clang::OO_Arrow;
    }

    static auto removes_qualifiers(clang::QualType from, clang::QualType to) -> bool {
        if (to->isReferenceType()) to = to->getPointeeType();
        while (! from.isNull() && ! to.isNull()) {
            if ((from.getCVRQualifiers() & ~to.getCVRQualifiers()) != 0) return true;
            if (! from->isPointerType() || ! to->isPointerType()) break;
            from = from->getPointeeType();
            to   = to->getPointeeType();
        }
        return false;
    }

    static auto unsafe_cast(const clang::ExplicitCastExpr& cast) -> bool {
        const auto from = cast.getSubExpr()->getType();
        const auto to   = cast.getTypeAsWritten();
        if (from->isDependentType() || to->isDependentType()) return false;
        const auto pointer_or_reference = pointer(from) || pointer(to) || to->isReferenceType();
        if (! pointer_or_reference) return false;
        if (llvm::isa<clang::CXXReinterpretCastExpr>(cast)) return true;
        if (removes_qualifiers(from, to)) return true;
        if (llvm::isa<clang::CXXConstCastExpr, clang::CXXDynamicCastExpr>(cast)) return false;
        switch (cast.getCastKind()) {
        case clang::CK_BitCast:
            return ! (pointer(to) && to->getPointeeType()->isVoidType() && pointer(from) &&
                      from->getPointeeType()->isObjectType());
        case clang::CK_LValueBitCast:
        case clang::CK_IntegralToPointer:
        case clang::CK_PointerToIntegral:
        case clang::CK_BaseToDerived: return true;
        default: return false;
        }
    }

    auto call(clang::CallExpr& call, Evaluation evaluation) -> void {
        if (call.isTypeDependent() || call.isValueDependent()) return;
        if (call.isUnevaluatedBuiltinCall(compiler_.getASTContext())) return;
        auto* callee = call.getDirectCallee();
        if (callee != nullptr && is_scoped_noalias_marker(*callee) &&
            ! llvm::is_contained(scope_markers_, &call))
            scope_markers_.push_back(&call);
        if (evaluation.creates_borrow != nullptr && ! *evaluation.creates_borrow &&
            call.isPRValue() && is_borrowed(call.getType()))
            *evaluation.creates_borrow = true;
        if (callee == nullptr || contract(*callee))
            require(call,
                    evaluation,
                    Operation::Call,
                    callee == nullptr ? "safety: indirect call requires an unsafe block"
                                      : "safety: unsafe function call requires an unsafe block");
        auto callee_evaluation             = evaluation;
        callee_evaluation.direct_reference = call.getCallee()->IgnoreParenImpCasts();
        statement(call.getCallee(), callee_evaluation);
        for (auto* argument : call.arguments()) statement(argument, evaluation);
    }

    auto construction(clang::CXXConstructExpr& expression, Evaluation evaluation) -> void {
        if (expression.isTypeDependent()) return;
        if (evaluation.creates_borrow != nullptr && ! *evaluation.creates_borrow &&
            is_borrowed(expression.getType()))
            *evaluation.creates_borrow = true;
        const auto* constructor = expression.getConstructor();
        if (constructor != nullptr && contract(*constructor))
            require(expression,
                    evaluation,
                    Operation::Call,
                    "safety: unsafe constructor call requires an unsafe block");
        for (auto* argument : expression.arguments()) statement(argument, evaluation);
        if (constructor != nullptr)
            for (const auto* initializer : constructor->inits())
                if (initializer->isInClassMemberInitializer() &&
                    initializers_.insert(initializer).second) {
                    auto use = evaluation;
                    use.use  = expression.getExprLoc();
                    statement(initializer->getInit(), use);
                    initializers_.erase(initializer);
                }
    }

    auto statement(clang::Stmt* node, Evaluation evaluation) -> void {
        if (node == nullptr) return;
        if (auto* attributes = llvm::dyn_cast<clang::AttributedStmt>(node)) {
            for (const auto* attribute : attributes->getAttrs())
                if (const auto* annotation = llvm::dyn_cast<clang::AnnotateAttr>(attribute);
                    annotation != nullptr && annotation->getAnnotation() == "unsafe") {
                    if (llvm::isa<clang::CompoundStmt>(attributes->getSubStmt()))
                        evaluation.allowed = true;
                    else
                        report(attribute->getLocation(),
                               Operation::Annotation,
                               "safety: a statement annotation requires a compound block");
                }
            statement(attributes->getSubStmt(), evaluation);
            return;
        }
        if (llvm::isa<clang::UnaryExprOrTypeTraitExpr,
                      clang::CXXNoexceptExpr,
                      clang::RequiresExpr,
                      clang::CXXUuidofExpr>(node))
            return;
        if (evaluation.uses_owner != nullptr && ! *evaluation.uses_owner)
            if (const auto* expression = llvm::dyn_cast<clang::Expr>(node);
                expression != nullptr && is_owner(expression->getType()))
                *evaluation.uses_owner = true;
        if (auto* typeid_expression = llvm::dyn_cast<clang::CXXTypeidExpr>(node)) {
            if (typeid_expression->isPotentiallyEvaluated())
                statement(typeid_expression->getExprOperand(), evaluation);
            return;
        }
        if (auto* lambda = llvm::dyn_cast<clang::LambdaExpr>(node)) {
            for (auto* initializer : lambda->capture_inits()) statement(initializer, evaluation);
            declaration(lambda->getLambdaClass(), {});
            return;
        }
        if (auto* declarations = llvm::dyn_cast<clang::DeclStmt>(node)) {
            for (auto* child : declarations->decls()) declaration(child, evaluation);
            return;
        }
        if (auto* argument = llvm::dyn_cast<clang::CXXDefaultArgExpr>(node)) {
            evaluation.use = argument->getUsedLocation();
            statement(argument->getExpr(), evaluation);
            return;
        }
        if (auto* initializer = llvm::dyn_cast<clang::CXXDefaultInitExpr>(node)) {
            if (evaluation.use.isInvalid()) evaluation.use = initializer->getUsedLocation();
            statement(initializer->getExpr(), evaluation);
            return;
        }
        if (auto* conditional = llvm::dyn_cast<clang::IfStmt>(node);
            conditional != nullptr && conditional->isConstexpr()) {
            statement(conditional->getInit(), evaluation);
            statement(conditional->getConditionVariableDeclStmt(), evaluation);
            statement(conditional->getCond(), evaluation);
            if (const auto chosen = conditional->getNondiscardedCase(compiler_.getASTContext());
                chosen.has_value())
                statement(*chosen, evaluation);
            return;
        }
        if (auto* range = llvm::dyn_cast<clang::CXXForRangeStmt>(node)) {
            statement(range->getInit(), evaluation);
            statement(range->getRangeStmt(), evaluation);
            auto lowered           = evaluation;
            lowered.range_lowering = true;
            statement(range->getBeginStmt(), lowered);
            statement(range->getEndStmt(), lowered);
            statement(range->getCond(), lowered);
            statement(range->getInc(), lowered);
            statement(range->getLoopVarStmt(), lowered);
            statement(range->getBody(), evaluation);
            return;
        }
        if (auto* selection = llvm::dyn_cast<clang::GenericSelectionExpr>(node)) {
            if (! selection->isResultDependent()) statement(selection->getResultExpr(), evaluation);
            return;
        }
        if (auto* selection = llvm::dyn_cast<clang::ChooseExpr>(node)) {
            if (! selection->isConditionDependent())
                statement(selection->getChosenSubExpr(), evaluation);
            return;
        }
        if (auto* invocation = llvm::dyn_cast<clang::CallExpr>(node)) {
            call(*invocation, evaluation);
            return;
        }
        if (auto* expression = llvm::dyn_cast<clang::CXXConstructExpr>(node)) {
            construction(*expression, evaluation);
            return;
        }
        if (const auto* unary = llvm::dyn_cast<clang::UnaryOperator>(node)) {
            const auto& operand = *unary->getSubExpr();
            const auto  raw =
                pointer(operand.getType()) && ! implicit_range_operand(operand, evaluation);
            if (unary->getOpcode() == clang::UO_Deref && raw &&
                ! llvm::isa<clang::CXXThisExpr>(operand.IgnoreParenImpCasts()))
                require(*unary,
                        evaluation,
                        Operation::Dereference,
                        "safety: dereference requires an unsafe block");
            if (unary->isIncrementDecrementOp() && raw)
                require(*unary,
                        evaluation,
                        Operation::Arithmetic,
                        "safety: pointer arithmetic requires an unsafe block");
        }
        if (const auto* binary = llvm::dyn_cast<clang::BinaryOperator>(node)) {
            const auto opcode = binary->getOpcode();
            if ((opcode == clang::BO_Add || opcode == clang::BO_Sub ||
                 opcode == clang::BO_AddAssign || opcode == clang::BO_SubAssign) &&
                ((pointer(binary->getLHS()->getType()) &&
                  ! implicit_range_operand(*binary->getLHS(), evaluation)) ||
                 (pointer(binary->getRHS()->getType()) &&
                  ! implicit_range_operand(*binary->getRHS(), evaluation))))
                require(*binary,
                        evaluation,
                        Operation::Arithmetic,
                        "safety: pointer arithmetic requires an unsafe block");
            if (opcode == clang::BO_PtrMemI)
                require(*binary,
                        evaluation,
                        Operation::Arrow,
                        "safety: raw pointer arrow requires an unsafe block");
        }
        if (const auto* member = llvm::dyn_cast<clang::MemberExpr>(node)) {
            if (member->isArrow() && pointer(member->getBase()->getType()) &&
                ! safe_arrow_base(*member->getBase()))
                require(*member,
                        evaluation,
                        Operation::Arrow,
                        "safety: raw pointer arrow requires an unsafe block");
            if (const auto* method = llvm::dyn_cast<clang::FunctionDecl>(member->getMemberDecl()))
                function_address(*method, *member, evaluation);
        }
        if (const auto* reference = llvm::dyn_cast<clang::DeclRefExpr>(node))
            if (const auto* function = llvm::dyn_cast<clang::FunctionDecl>(reference->getDecl()))
                function_address(*function, *reference, evaluation);
        if (const auto* subscript = llvm::dyn_cast<clang::ArraySubscriptExpr>(node);
            subscript != nullptr && ! evaluation.allowed && ! subscript->isTypeDependent() &&
            ! llvm::isa<clang::ArrayInitIndexExpr>(subscript->getIdx()->IgnoreParenImpCasts()) &&
            ! bounded_subscript(*subscript))
            require(*subscript,
                    evaluation,
                    Operation::Subscript,
                    "safety: built-in subscript requires an unsafe block");
        if (const auto* allocation = llvm::dyn_cast<clang::CXXNewExpr>(node))
            require(
                *allocation, evaluation, Operation::New, "safety: new requires an unsafe block");
        if (const auto* deletion = llvm::dyn_cast<clang::CXXDeleteExpr>(node))
            require(*deletion,
                    evaluation,
                    Operation::Delete,
                    "safety: delete requires an unsafe block");
        if (const auto* bits = llvm::dyn_cast<clang::BuiltinBitCastExpr>(node)) {
            if (! bits->isTypeDependent() && ! bits->getSubExpr()->isTypeDependent() &&
                ! safe_bit_cast(
                    compiler_.getASTContext(), bits->getSubExpr()->getType(), bits->getType()))
                require(*bits,
                        evaluation,
                        Operation::Cast,
                        "safety: unchecked bit cast requires an unsafe block");
        } else if (const auto* cast = llvm::dyn_cast<clang::ExplicitCastExpr>(node);
                   cast != nullptr && unsafe_cast(*cast))
            require(*cast,
                    evaluation,
                    Operation::Cast,
                    "safety: pointer or reference cast requires an unsafe block");
        for (auto* child : node->children()) statement(child, evaluation);
    }

public:
    explicit Checker(clang::CompilerInstance& compiler): compiler_(compiler) {}

    auto extract() const -> EffectRecipes {
        auto recipes = EffectRecipes {};
        for (const auto& entry : checks_) {
            const auto& function = *entry.function;
            auto        symbol   = effect_symbol(function);
            if (symbol.empty()) continue;
            auto recipe         = extract_effect_recipe(function);
            auto [at, inserted] = recipes.try_emplace(std::move(symbol), std::move(recipe));
            if (! inserted) at->second.complete = false;
        }
        return recipes;
    }

    auto check_functions(const EffectIndex& index) -> void {
        for (const auto& entry : checks_) check(entry, index);
    }

    auto publish_scope_proofs() const -> void {
        publish_scoped_noalias_proofs(compiler_, scope_markers_);
        if (compiler_.getDiagnostics().hasErrorOccurred()) return;
        for (const auto& entry : checks_) infer_scoped_noalias(*entry.function);
    }

    auto shouldVisitTemplateInstantiations() const -> bool { return true; }
    auto shouldVisitImplicitCode() const -> bool { return true; }
    auto TraverseTypeLoc(clang::TypeLoc, bool = true) -> bool { return true; }
    auto TraverseStmt(clang::Stmt* node, Visitor::DataRecursionQueue* = nullptr) -> bool {
        statement(node, evaluation_);
        return true;
    }

    auto TraverseTranslationUnitDecl(clang::TranslationUnitDecl* unit) -> bool {
        const auto scope = unit->getASTContext().getTraversalScope();
        if (scope.size() != 1 || scope.front() != unit)
            return Visitor::TraverseTranslationUnitDecl(unit);

        if (! shouldTraversePostOrder() && ! WalkUpFromTranslationUnitDecl(unit)) return false;
        // Loading imported top-level declarations here also adds their module initializers to IR.
        for (auto* child : unit->noload_decls()) {
            if (! canIgnoreChildDeclWhileTraversingDeclContext(child) && ! TraverseDecl(child))
                return false;
        }
        for (auto* attribute : unit->attrs()) {
            if (! TraverseAttr(attribute)) return false;
        }
        return ! shouldTraversePostOrder() || WalkUpFromTranslationUnitDecl(unit);
    }

    auto TraverseDecl(clang::Decl* node) -> bool {
        if (node == nullptr || node->isInvalidDecl() || node->isFromASTFile() ||
            (node->getLocation().isValid() && ! local(node->getLocation())))
            return true;
        validate_annotations(*node);
        if (has_unsafe_annotation(*node) && ! llvm::isa<clang::FunctionDecl>(node))
            report(node->getLocation(),
                   Operation::Annotation,
                   "safety: declaration annotation requires a function");
        if (auto* callable = llvm::dyn_cast<clang::FunctionDecl>(node)) {
            validate_lifetimes(*callable, compiler_.getSema());
            function(*callable);
            return true;
        }
        if (llvm::isa<clang::ParmVarDecl, clang::FieldDecl>(node)) return true;
        if (auto* variable = llvm::dyn_cast<clang::VarDecl>(node)) {
            if (! variable->getDeclContext()->isDependentContext())
                statement(variable->getInit(), evaluation_);
            return true;
        }
        if (const auto* record = llvm::dyn_cast<clang::CXXRecordDecl>(node)) {
            validate_lifetimes(*record, compiler_.getSema());
            if (record->isDependentContext()) return true;
            const auto saved  = std::exchange(evaluation_, Evaluation {});
            const auto result = Visitor::TraverseDecl(node);
            evaluation_       = saved;
            return result;
        }
        return Visitor::TraverseDecl(node);
    }
};

class SafetyConsumer final : public clang::ASTConsumer {
    clang::CompilerInstance& compiler_;
    Checker                  checker_;
    Options                  options_;

    auto failure(llvm::StringRef message) -> void {
        compiler_.getDiagnostics().Report(clang::diag::err_fe_backend_plugin) << message;
    }

public:
    SafetyConsumer(clang::CompilerInstance& compiler, Options options)
        : compiler_(compiler), checker_(compiler), options_(std::move(options)) {
        reset_scoped_noalias_proofs();
    }

    auto HandleTranslationUnit(clang::ASTContext& context) -> void override {
        if (options_.mode == Mode::Merge) {
            if (! merge_effect_recipes(options_.input, options_.output))
                failure("safety: could not merge function effect summaries");
            return;
        }
        OperationTable operations;
        checker_.TraverseAST(context);
        if (options_.mode == Mode::DeferFlow) {
            checker_.publish_scope_proofs();
            return;
        }
        if (options_.mode == Mode::Extract) {
            if (! write_effect_recipes(options_.output, checker_.extract()))
                failure("safety: could not write function effect summary");
        } else if (options_.mode == Mode::IndexedCheck) {
            auto index = read_effect_index(options_.input);
            if (! index)
                failure("safety: could not read function effect index");
            else
                checker_.check_functions(*index);
        } else {
            const auto index = infer_effects(checker_.extract());
            checker_.check_functions(index);
        }
        checker_.publish_scope_proofs();
    }
};

auto make_consumer(clang::CompilerInstance& compiler, Options options)
    -> std::unique_ptr<clang::ASTConsumer> {
    return std::make_unique<SafetyConsumer>(compiler, std::move(options));
}

} // namespace safety_plugin
