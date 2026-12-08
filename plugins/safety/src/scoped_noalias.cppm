module safety:scoped_noalias;

import safety.ffi.clang;

namespace safety_plugin
{
auto is_scoped_noalias_marker(const clang::FunctionDecl&) -> bool;
auto reset_scoped_noalias_proofs() -> void;
auto publish_scoped_noalias_proofs(clang::CompilerInstance&, llvm::ArrayRef<const clang::CallExpr*>)
    -> void;
} // namespace safety_plugin
