module safety:lifetimes;

import std;
import safety.ffi.clang;

namespace safety_plugin
{

inline constexpr char lifetimes_annotation[] = "safety::lifetimes";
inline constexpr char lifetime_annotation[]  = "safety::lifetime";

struct LifetimeBinding {
    // An empty target is the whole result. Source -1 is the receiver.
    std::string target;
    int         source { -1 };
    std::string lifetime;

    auto operator<=>(const LifetimeBinding&) const = default;
};

auto lifetime_params(clang::QualType) -> std::vector<std::string>;
auto field_lifetime(const clang::FieldDecl&) -> std::string;
auto lifetime_bindings(const clang::FunctionDecl&) -> std::vector<LifetimeBinding>;
auto has_lifetime_contract(const clang::FunctionDecl&) -> bool;
auto validate_lifetimes(const clang::Decl&, clang::Sema&) -> void;

} // namespace safety_plugin
