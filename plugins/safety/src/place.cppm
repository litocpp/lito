module safety:place;

import std;
import safety.ffi.clang;

namespace safety_plugin
{

// -1 denotes the implicit receiver. Remaining roots are parameter indices.
struct RelativePlace {
    int                      root {};
    std::vector<std::string> path;

    auto operator<=>(const RelativePlace&) const = default;
};

using Origin = const clang::ValueDecl*;

struct Projection {
    const clang::FieldDecl*      field {};
    std::optional<std::uint64_t> index;

    auto operator==(const Projection&) const -> bool = default;

    inline auto is_unknown_index() const -> bool { return field == nullptr && ! index; }
};

struct Place {
    Origin                                 root {};
    llvm::SmallVector<Projection, 2>       path;
    bool                                   indirect {};
    const clang::MaterializeTemporaryExpr* temporary {};

    inline explicit operator bool() const { return root != nullptr || temporary != nullptr; }
    auto            operator==(const Place&) const -> bool = default;
};

enum class Overlap
{
    Disjoint,
    Possible,
    Definite
};

struct Call {
    const clang::FunctionDecl*         function {};
    const clang::Expr*                 receiver {};
    llvm::ArrayRef<const clang::Expr*> arguments;
};

enum class PlaceKind
{
    Owner,
    Storage
};

using InvalidatePlace = llvm::function_ref<void(const Place&, clang::SourceLocation)>;

auto local_variable(const clang::Expr*) -> const clang::VarDecl*;
auto overlap(const Place&, const Place&) -> Overlap;
auto covers(const Place&, const Place&) -> bool;
auto call_from(const clang::Stmt&) -> Call;
auto value_category_cast(const clang::CallExpr&) -> bool;
auto argument_for(const Call&, int) -> const clang::Expr*;
auto parameter_type(const Call&, int) -> clang::QualType;
auto effect_path(llvm::ArrayRef<Projection>) -> std::optional<std::vector<std::string>>;
auto relative_source(const clang::FunctionDecl&, const Place&) -> std::optional<RelativePlace>;
auto project_effect(const clang::FunctionDecl&, Place, clang::QualType, const RelativePlace&, bool)
    -> Place;
auto instantiate_effect(const clang::FunctionDecl&,
                        const clang::Expr*,
                        const RelativePlace&,
                        bool exact = false) -> Place;
auto resolve_place(const clang::FunctionDecl&            function,
                   const clang::Expr*                    expression,
                   PlaceKind                             kind,
                   llvm::ArrayRef<const clang::VarDecl*> aliases = {}) -> Place;

} // namespace safety_plugin
