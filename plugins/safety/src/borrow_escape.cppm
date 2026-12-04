module safety:borrow_escape;

import std;
import safety.ffi.clang;
import :borrow;
import :local_pointers;
import :place;

namespace safety_plugin
{

using EscapeOrigins = llvm::function_ref<PlaceSet(const clang::Expr*)>;

auto has_escape_operations(const clang::FunctionDecl&) -> bool;

class BorrowEscapes {
    struct Source {
        llvm::SmallVector<Projection, 2> path;
        Place                            borrowed;
        bool                             caller_storage {};
    };

    struct Binding {
        Place destination;
        Place borrowed;
        bool  caller_storage {};

        auto operator==(const Binding&) const -> bool = default;
    };

    using Value = std::vector<Source>;
    std::vector<Binding> bindings_;

    auto read(const Place&) const -> Value;
    auto write(const clang::FunctionDecl&,
               const PlaceSet&,
               const Value&,
               clang::SourceLocation,
               SafetyDiagnostic) -> void;
    auto collect(const clang::FunctionDecl&,
                 const clang::Expr*,
                 clang::QualType,
                 const LocalPointers&,
                 EscapeOrigins) const -> Value;

public:
    auto merge(const BorrowEscapes&) -> bool;
    auto pointer_field_origins(const clang::FunctionDecl&,
                               const clang::Expr*,
                               const LocalPointers&) const -> PlaceSet;
    auto transfer(const clang::FunctionDecl&,
                  const clang::CFGElement&,
                  const LocalPointers&,
                  EscapeOrigins,
                  SafetyDiagnostic) -> void;
};

} // namespace safety_plugin
