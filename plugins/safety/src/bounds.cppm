module safety:bounds;

import std;
import lito.plugin;

namespace safety_plugin
{

struct CountBounds {
    std::uint64_t                low {};
    std::optional<std::uint64_t> high;
    const clang::VarDecl*        symbol {};
};

struct BorrowInterval {
    std::uint64_t                min_start {};
    std::optional<std::uint64_t> max_start { 0 };
    std::optional<std::uint64_t> max_end;
    const clang::VarDecl*        start_symbol {};
    const clang::VarDecl*        end_symbol {};
    bool                         empty {};

    auto operator==(const BorrowInterval&) const -> bool = default;
};

class BorrowBounds {
    friend class IndexBounds;
    struct Span {
        CountBounds start;
        CountBounds count;
    };
    std::unordered_map<const clang::Expr*, Span> spans;
    std::unordered_map<const clang::Expr*,
                       std::vector<std::pair<const clang::VarDecl*, const clang::VarDecl*>>>
        ordered;

public:
    auto project(BorrowInterval&, const clang::Expr*) const -> bool;
    auto precedes(const BorrowInterval&, const BorrowInterval&, const clang::Expr*) const -> bool;
};

class IndexBounds {
    struct Guard {
        const clang::Stmt*    region;
        const clang::Expr*    condition;
        bool                  truth;
        const clang::VarDecl* counter {};
    };

    const clang::FunctionDecl&  function_;
    llvm::SmallVector<Guard, 8> guards_;
    struct RangeSite {
        const clang::CallExpr* site;
        std::vector<Guard>     guards;
    };
    std::vector<RangeSite> sites_;
    bool                   requires_disjoint_ {};
    struct Analysis;
    std::unique_ptr<Analysis> analysis_;

    auto collect(const clang::CallExpr&, BorrowBounds&) -> void;
    auto prepare() -> bool;
    auto restore(std::size_t) -> void;
    auto push(const clang::Stmt*, const clang::Expr*, bool, const clang::VarDecl* = nullptr)
        -> void;

public:
    explicit IndexBounds(const clang::FunctionDecl&);
    ~IndexBounds();
    auto traverse(clang::Stmt*, llvm::function_ref<void(clang::Stmt*)>) -> bool;
    auto observe(const clang::CallExpr&) -> void;
    auto take_borrow_bounds() && -> std::unique_ptr<BorrowBounds>;
    auto prove(const clang::Expr&, std::uint64_t extent) -> bool;
};

auto bounded_subscript(const clang::ASTContext&, const clang::ArraySubscriptExpr&, IndexBounds*)
    -> bool;

} // namespace safety_plugin
