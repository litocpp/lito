module safety:borrow;

import lito.plugin;
import :effects;

namespace safety_plugin
{

inline constexpr char borrowed_annotation[]         = "safety::borrowed";
inline constexpr char not_invalidating_annotation[] = "safety::not_invalidating";

inline constexpr char owner_annotation[]           = "safety::owner";
inline constexpr char consumes_annotation[]        = "safety::consumes";
inline constexpr char preserves_owner_annotation[] = "safety::preserves_owner";
inline constexpr char retains_annotation[]         = "safety::retains";

class BorrowBounds;

enum class SafetyProblem
{
    InvalidatedBorrow,
    DestructorBorrow,
    EscapingBorrow,
    StoredBorrow,
    RetainedBorrow,
    OutputBorrow,
    BorrowContract,
    LifetimeContract,
    CaptureContract,
    MovedOwner,
    PossiblyMovedOwner,
    MoveWithBorrow,
    ConsumeContract,
    PreserveOwnerContract,
    ObjectLifetime,
    ObjectStorage,
    Launder,
    InactivePayload,
    BorrowConflict,
    UnknownDisjointness,
    ParameterAlias,
    PossibleParameterAlias,
    ExclusiveBorrowCopy,
    MovedBorrow,
    BorrowPermissionContract,
    CoroutineHandle,
    CoroutineFrameBorrow,
    EscapingCoroutine,
    ExpiredCoroutineCapture,
};

using SafetyDiagnostic =
    llvm::function_ref<void(SafetyProblem, clang::SourceLocation, clang::SourceLocation)>;

auto record_annotation(const clang::CXXRecordDecl*, llvm::StringRef) -> const clang::AnnotateAttr*;
auto type_annotation(clang::QualType, llvm::StringRef) -> const clang::AnnotateAttr*;
auto is_borrowed(clang::QualType type) -> bool;
auto has_lifetimebound_source(const clang::FunctionDecl&) -> bool;

auto is_owner(clang::QualType type) -> bool;
auto validate_owner_contract(
    const clang::FunctionDecl& function,
    llvm::function_ref<void(clang::SourceLocation, llvm::StringRef, clang::SourceLocation)>
        diagnose) -> void;
auto check_function_effects(const clang::FunctionDecl& function,
                            bool                       creates_borrow,
                            bool                       uses_owner,
                            const EffectIndex&         effects,
                            const clang::Sema&         sema,
                            const BorrowBounds*        bounds,
                            SafetyDiagnostic           diagnose) -> void;

} // namespace safety_plugin
