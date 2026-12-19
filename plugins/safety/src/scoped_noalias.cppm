module safety:scoped_noalias;

import std;
import lito.plugin;

namespace safety_plugin
{
inline constexpr llvm::StringLiteral begin_name = "__lito_safety_noalias_begin";
inline constexpr llvm::StringLiteral end_name   = "__lito_safety_noalias_end";

struct ScopeKey {
    std::string   function;
    std::uint64_t id;

    auto operator<=>(const ScopeKey&) const = default;
};

template<class Site>
struct MarkerPair {
    Site begin {};
    Site end {};
};

enum class Separation
{
    Guarded,
    Fields,
    Locals
};

struct StorageAddress {
    int           parameter;
    std::uint64_t offset;
    std::uint64_t bytes;
    auto          operator<=>(const StorageAddress&) const = default;
};

struct AliasProof {
    Separation     kind;
    StorageAddress write;
    StorageAddress read;
    auto           operator<=>(const AliasProof&) const = default;
};

struct ScopeProofs {
    std::set<ScopeKey>                          marked;
    std::map<std::string, std::set<AliasProof>> inferred;
};

auto take_scoped_noalias_proofs() -> ScopeProofs;
auto infer_scoped_noalias(const clang::FunctionDecl&) -> void;
auto is_scoped_noalias_marker(const clang::FunctionDecl&) -> bool;
auto reset_scoped_noalias_proofs() -> void;
auto publish_scoped_noalias_proofs(clang::CompilerInstance&, llvm::ArrayRef<const clang::CallExpr*>)
    -> void;
} // namespace safety_plugin
