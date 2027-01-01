module safety:annotations;

import std;
import lito.plugin;
import :borrow;
import :lifetimes;
import :loans;

namespace safety_plugin
{

// The AST and serialized modules keep the contracts. Only private function tags are
// consumed by the LLVM pass; a user's clang::annotate("unsafe") must survive.
inline constexpr char function_tag[] = "__lito_safety_check.";

inline auto is_function_tag(llvm::StringRef name) -> bool {
    if (! name.consume_front(function_tag)) return false;
    return name == "safety::borrow_range" || name == "safety::borrow_split" ||
           name == "safety::borrow_part" || name == "unsafe" || name == shared_loan_annotation ||
           name == exclusive_loan_annotation || name == lifetimes_annotation ||
           name == consumes_annotation || name == preserves_owner_annotation ||
           name == not_invalidating_annotation;
}

inline auto annotation_name(const clang::AnnotateAttr& attribute) -> llvm::StringRef {
    auto name = attribute.getAnnotation();
    if (is_function_tag(name)) name.consume_front(function_tag);
    return name;
}

inline auto add_contract(clang::Sema&             sema,
                         clang::Decl&             declaration,
                         const clang::ParsedAttr& attribute,
                         llvm::StringRef          name,
                         clang::Expr**            args  = nullptr,
                         unsigned                 count = 0) -> void {
    std::string tagged;
    if (llvm::isa<clang::FunctionDecl>(declaration)) {
        tagged = function_tag;
        tagged.append(name.data(), name.size());
        name = tagged;
    }
    declaration.addAttr(
        clang::AnnotateAttr::Create(sema.Context, name, args, count, attribute.getRange()));
}

} // namespace safety_plugin
