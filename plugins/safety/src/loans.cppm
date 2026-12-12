module safety:loans;

import std;
import safety.ffi.clang;
import :borrow;
import :effects;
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
    bool                                     slot_reference {};
    EscapePath                               value_path;
};

using BorrowState = std::vector<Borrow>;
using LiveViews   = std::unordered_map<const clang::VarDecl*, std::set<EscapePath>>;

auto loan_permission(const clang::FunctionDecl& function) -> LoanPermission;
auto aggregate_loan_origin(const clang::FunctionDecl& function, const clang::Expr& expression)
    -> std::optional<Place>;
auto validate_loan_contract(
    const clang::FunctionDecl& function,
    llvm::function_ref<void(clang::SourceLocation, llvm::StringRef, clang::SourceLocation)>
        diagnose) -> void;
auto extend_loan(Borrow& borrow, LoanPermission permission, const clang::Expr& site, bool reborrow)
    -> void;
auto live_view(const LiveViews&, const Borrow&) -> bool;
auto check_loan_access(const BorrowState&    state,
                       const LiveViews&      live,
                       const Place&          storage,
                       const clang::VarDecl* view,
                       const EscapePath&     path,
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
auto expire_loan_binding(BorrowState&          state,
                         const clang::VarDecl& binding,
                         bool                  loans_only = false,
                         const EscapePath&     path       = {}) -> void;
auto same_loan(const Borrow& lhs, const Borrow& rhs) -> bool;

} // namespace safety_plugin
