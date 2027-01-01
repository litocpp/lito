module safety:bounds;

import std;
import lito.plugin;

namespace safety_plugin
{

class IndexBounds {
    struct Guard {
        const clang::Stmt*    region;
        const clang::Expr*    condition;
        bool                  truth;
        const clang::VarDecl* counter {};
    };

    const clang::FunctionDecl&  function_;
    llvm::SmallVector<Guard, 8> guards_;
    struct Analysis;
    std::unique_ptr<Analysis> analysis_;

    auto restore(std::size_t) -> void;
    auto push(const clang::Stmt*, const clang::Expr*, bool, const clang::VarDecl* = nullptr)
        -> void;

public:
    explicit IndexBounds(const clang::FunctionDecl&);
    ~IndexBounds();
    auto traverse(clang::Stmt*, llvm::function_ref<void(clang::Stmt*)>) -> bool;
    auto prove(const clang::Expr&, std::uint64_t extent) -> bool;
};

auto bounded_subscript(const clang::ASTContext&, const clang::ArraySubscriptExpr&, IndexBounds*)
    -> bool;

} // namespace safety_plugin
