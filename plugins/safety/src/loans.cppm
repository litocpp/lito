module safety:loans;

import std;
import safety.ffi.clang;
import :borrow;
import :place;

namespace safety_plugin
{

inline constexpr char shared_loan_annotation[]    = "safety::borrow.shared";
inline constexpr char exclusive_loan_annotation[] = "safety::borrow.exclusive";

enum class LoanPermission
{
    Legacy,
    Shared,
    Exclusive
};

struct Borrow {
    const clang::VarDecl*                    view;
    Place                                    owner;
    clang::SourceLocation                    invalidation;
    bool                                     diagnosed_at_move {};
    LoanPermission                           permission { LoanPermission::Legacy };
    const clang::Expr*                       loan {};
    llvm::SmallVector<const clang::Expr*, 2> parents {};
    clang::SourceLocation                    moved {};
    bool                                     escaped {};
    bool                                     unproven {};
    bool                                     lifetime_only {};
};

using BorrowState = std::vector<Borrow>;
using LiveViews   = std::unordered_set<const clang::VarDecl*>;

auto loan_permission(const clang::FunctionDecl& function) -> LoanPermission;
auto aggregate_loan_origin(const clang::FunctionDecl& function, const clang::Expr& expression)
    -> std::optional<Place>;
auto validate_loan_contract(
    const clang::FunctionDecl& function,
    llvm::function_ref<void(clang::SourceLocation, llvm::StringRef, clang::SourceLocation)>
        diagnose) -> void;
auto extend_loan(Borrow& borrow, LoanPermission permission, const clang::Expr& site, bool reborrow)
    -> void;
auto check_loan_access(const BorrowState&    state,
                       const LiveViews&      live,
                       const Place&          storage,
                       const clang::VarDecl* view,
                       bool                  writes,
                       clang::SourceLocation location,
                       SafetyDiagnostic      diagnose) -> void;
auto check_new_loan(const BorrowState& state,
                    const LiveViews&   live,
                    const Borrow&      borrow,
                    SafetyDiagnostic   diagnose) -> void;
auto transfer_loan(BorrowState&          state,
                   BorrowState&          binding,
                   const clang::VarDecl& source,
                   const clang::Expr&    operation,
                   bool                  moving,
                   SafetyDiagnostic      diagnose) -> void;
auto expire_loan_binding(BorrowState& state, const clang::VarDecl& binding, bool loans_only = false)
    -> void;
auto same_loan(const Borrow& lhs, const Borrow& rhs) -> bool;

} // namespace safety_plugin
