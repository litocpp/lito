module safety:destruction;

import std;
import safety.ffi.clang;
import :loans;
import :place;

namespace safety_plugin
{

auto destructor_reads(const clang::FunctionDecl&) -> LiveViews;
auto destroyed_on_unwind(const clang::VarDecl&, const clang::Stmt&, const clang::CFGBlock&) -> bool;
auto earlier_expiry(const clang::VarDecl&, const Place&) -> clang::SourceLocation;

} // namespace safety_plugin
