#pragma once

namespace safety_plugin
{

inline constexpr char borrowed_annotation[] = "safety::borrowed";
inline constexpr char not_invalidating_annotation[] = "safety::not_invalidating";

enum class BorrowProblem { Invalidated, Escaping, Contract };

auto is_borrowed(clang::QualType type) -> bool;

auto check_borrows(
    const clang::FunctionDecl& function,
    bool creates_borrow,
    llvm::function_ref<void(BorrowProblem, clang::SourceLocation, clang::SourceLocation)> diagnose)
    -> void;

} // namespace safety_plugin
