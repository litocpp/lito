module safety;

import std;
import lito.plugin;
import :bounds;
import :operations;
import :place;

namespace safety_plugin
{
namespace
{
// Both endpoints of any <=64-bit integer fit, as do their sum and difference.
using Integer = __int128;

constexpr unsigned max_depth    = 32;
constexpr unsigned max_nodes    = 256;
constexpr unsigned max_guards   = 32;
constexpr unsigned max_bindings = 32;

struct Range {
    Integer low;
    Integer high;

    auto includes(Range other) const -> bool { return low <= other.low && other.high <= high; }
    auto fits(std::uint64_t extent) const -> bool { return low >= 0 && high < extent; }
};

auto domain(const clang::ASTContext& context, clang::QualType type) -> std::optional<Range> {
    if (type.isNull() || ! type->isIntegerType()) return {};
    auto bits = context.getIntWidth(type);
    if (bits == 0 || bits > 64) return {};
    if (type->isUnsignedIntegerType()) return Range { 0, (Integer(1) << bits) - 1 };
    if (! type->isSignedIntegerType()) return {};
    const auto sign = Integer(1) << (bits - 1);
    return Range { -sign, sign - 1 };
}

// Do not fold a call whose value can differ during constant evaluation.
auto fixed_integer(const clang::Expr& expression, unsigned& remaining) -> bool {
    if (! remaining) return false;
    --remaining;
    const auto* node = expression.IgnoreParenImpCasts();
    if (auto* ref = llvm::dyn_cast<clang::DeclRefExpr>(node)) {
        auto* var = llvm::dyn_cast<clang::VarDecl>(ref->getDecl());
        return ! var || var->getType().isConstQualified();
    }
    if (auto* op = llvm::dyn_cast<clang::BinaryOperator>(node))
        return fixed_integer(*op->getLHS(), remaining) && fixed_integer(*op->getRHS(), remaining);
    if (auto* cast = llvm::dyn_cast<clang::ExplicitCastExpr>(node))
        return cast->getType()->isIntegerType() &&
               cast->getSubExpr()->getType()->isIntegralOrEnumerationType() &&
               fixed_integer(*cast->getSubExpr(), remaining);
    return llvm::isa<clang::IntegerLiteral,
                     clang::SubstNonTypeTemplateParmExpr,
                     clang::UnaryExprOrTypeTraitExpr>(node);
}

auto constant(const clang::ASTContext& context, const clang::Expr& expression)
    -> std::optional<Integer> {
    if (expression.isValueDependent()) return {};
    auto value = expression.getIntegerConstantExpr(context);
    if (! value || value->getBitWidth() > 64) return {};
    if (value->isNegative()) return value->getSExtValue();
    return value->getZExtValue();
}

auto variable(const clang::Expr* expression) -> const clang::VarDecl* {
    if (! expression) return nullptr;
    auto* ref = llvm::dyn_cast<clang::DeclRefExpr>(expression->IgnoreParens());
    return ref ? llvm::dyn_cast<clang::VarDecl>(ref->getDecl()) : nullptr;
}

auto counter(const clang::ForStmt& loop) -> const clang::VarDecl* {
    auto* init = llvm::dyn_cast_or_null<clang::DeclStmt>(loop.getInit());
    auto* step = llvm::dyn_cast_or_null<clang::UnaryOperator>(loop.getInc());
    if (! init || ! init->isSingleDecl() || ! step || ! step->isIncrementOp()) return nullptr;
    auto* var = llvm::dyn_cast<clang::VarDecl>(init->getSingleDecl());
    if (! var || ! var->hasInit() || variable(step->getSubExpr()) != var) return nullptr;
    return var;
}

auto exits(const clang::Stmt* statement) -> bool {
    while (statement) {
        if (auto* block = llvm::dyn_cast<clang::CompoundStmt>(statement);
            block && ! block->body_empty())
            statement = block->body_back();
        else if (auto* attr = llvm::dyn_cast<clang::AttributedStmt>(statement))
            statement = attr->getSubStmt();
        else
            return llvm::isa<clang::ReturnStmt, clang::BreakStmt, clang::ContinueStmt>(statement);
    }
    return false;
}

auto copied_count(const clang::Stmt* node) -> const clang::Expr* {
    const auto* ctor = llvm::dyn_cast<clang::CXXConstructExpr>(node);
    if (! ctor || ctor->getNumArgs() != 1 || ! ctor->getConstructor()->isCopyConstructor() ||
        ! ctor->getConstructor()->isTrivial())
        return nullptr;
    const auto* source = ctor->getArg(0)->IgnoreParenImpCasts();
    return variable(source) && source->getType()->isRecordType() ? source : nullptr;
}

struct Locals {
    const clang::FunctionDecl&                function;
    std::unordered_set<const clang::VarDecl*> unstable_;
    std::unordered_set<const clang::VarDecl*> counters_;
    std::unordered_set<const clang::Stmt*>    case_entries_;
    bool                                      jumps_ {};

    explicit Locals(const clang::FunctionDecl& function): function(function) {
        if (auto* ctor = llvm::dyn_cast<clang::CXXConstructorDecl>(&function))
            for (const auto* init : ctor->inits()) scan(init->getInit());
        scan(function.getBody());
    }

    auto scan(const clang::Stmt*) -> bool;
    auto symbol(const clang::Expr& expression) const -> const clang::VarDecl* {
        const auto* var = variable(expression.IgnoreParenImpCasts());
        if (! var || ! llvm::isa<clang::ParmVarDecl>(var) || var->getDeclContext() != &function ||
            var->getType().isVolatileQualified() || unstable_.contains(var) ||
            ! function.getASTContext().hasSameUnqualifiedType(var->getType(), expression.getType()))
            return nullptr;
        return var;
    }

    auto stable(const clang::VarDecl& var) const -> bool {
        return var.getDeclContext() == &function && var.hasLocalStorage() &&
               var.getType()->isIntegerType() && ! var.getType().isVolatileQualified() &&
               ! unstable_.contains(&var);
    }
};

// Only unaliased locals read by value qualify. The increment of a loop-local
// counter runs outside the body and is covered by its next condition.
auto Locals::scan(const clang::Stmt* node) -> bool {
    if (! node || jumps_) return false;
    if (llvm::isa<clang::LabelStmt>(node)) {
        jumps_ = true;
        return false;
    }
    if (auto* cast = llvm::dyn_cast<clang::ImplicitCastExpr>(node);
        cast && cast->getCastKind() == clang::CK_LValueToRValue && variable(cast->getSubExpr()))
        return false;
    if (copied_count(node)) return false;
    if (auto* ref = llvm::dyn_cast<clang::DeclRefExpr>(node)) {
        if (auto* var = llvm::dyn_cast<clang::VarDecl>(ref->getDecl());
            var && var->hasLocalStorage() &&
            (var->getType()->isIntegerType() ||
             (llvm::isa<clang::ParmVarDecl>(var) && var->getType()->isRecordType())))
            unstable_.insert(var);
        return false;
    }
    if (auto* lambda = llvm::dyn_cast<clang::LambdaExpr>(node)) {
        for (auto* init : lambda->capture_inits()) scan(init);
        return false;
    }
    auto*       loop      = llvm::dyn_cast<clang::ForStmt>(node);
    const auto* induction = loop ? counter(*loop) : nullptr;
    if (induction) counters_.insert(induction);
    const auto* step  = induction ? loop->getInc() : nullptr;
    bool        entry = llvm::isa<clang::SwitchCase>(node);
    for (auto* child : node->children())
        if (child != step) entry |= scan(child);
    // A case may bypass a lexical guard, but only within its own switch.
    if (! entry || llvm::isa<clang::SwitchStmt>(node)) return false;
    case_entries_.insert(node);
    return true;
}

struct Binding {
    const clang::VarDecl* var;
    Range                 range;
};

class Ranges {
    const clang::ASTContext&      context_;
    const Locals*                 locals_ {};
    llvm::SmallVector<Binding, 8> facts_;
    // Bound one proof even on generated expression trees or long chains of guards.
    unsigned budget_ { max_nodes };

    auto lookup(const clang::VarDecl* var, Range fallback) const -> Range {
        for (auto& fact : facts_)
            if (fact.var == var) return fact.range;
        return fallback;
    }

    auto arithmetic(const clang::BinaryOperator& op, Range type, unsigned depth) -> Range {
        const auto left  = infer(*op.getLHS(), depth);
        const auto right = infer(*op.getRHS(), depth);
        if (! left || ! right) return type;
        const auto a      = *left;
        const auto b      = *right;
        Range      result = type;
        switch (op.getOpcode()) {
        case clang::BO_Add: result = { a.low + b.low, a.high + b.high }; break;
        case clang::BO_Sub: result = { a.low - b.high, a.high - b.low }; break;
        case clang::BO_Mul:
            if (a.low < 0 || b.low < 0 || __builtin_mul_overflow(a.high, b.high, &result.high))
                return type;
            result.low = a.low * b.low;
            break;
        case clang::BO_And:
            if (a.low >= 0) result = { 0, a.high };
            if (b.low >= 0) result = { 0, std::min(result.high, b.high) };
            break;
        case clang::BO_Rem:
            if (a.low >= 0 && b.low > 0) result = { 0, std::min(a.high, b.high - 1) };
            break;
        case clang::BO_Shr:
            if (a.low >= 0 && b.low >= 0 && b.high < context_.getIntWidth(op.getType()))
                result = { a.low >> b.high, a.high >> b.low };
            break;
        default:
            if (fixed_integer(op, budget_))
                if (auto known = constant(context_, op)) return { *known, *known };
            break;
        }
        return type.includes(result) ? result : type;
    }

public:
    explicit Ranges(const clang::ASTContext& context): context_(context) {}
    explicit Ranges(const Locals& locals)
        : context_(locals.function.getASTContext()), locals_(&locals) {}

    auto count(const clang::Expr& expression) -> CountBounds {
        budget_ = max_nodes;
        if (expression.getType()->isIntegerType()) {
            auto value = infer(expression);
            if (! value || value->low < 0 || value->low > value->high) return {};
            return { static_cast<std::uint64_t>(value->low),
                     static_cast<std::uint64_t>(value->high),
                     locals_->symbol(expression) };
        }

        const auto* value = expression.IgnoreParenImpCasts();
        if (auto* cast = llvm::dyn_cast<clang::CXXFunctionalCastExpr>(value))
            value = cast->getSubExpr()->IgnoreParenImpCasts();
        if (const auto* source = copied_count(value)) value = source;
        if (const auto* var = variable(value)) {
            if (! var->isConstexpr()) return { .symbol = locals_->symbol(*value) };
        } else if (auto* ctor = llvm::dyn_cast<clang::CXXConstructExpr>(value)) {
            if (ctor->getNumArgs() == 0) {
                if (! ctor->getConstructor()->isDefaulted()) return {};
            } else if (ctor->getNumArgs() != 1 || ! fixed_integer(*ctor->getArg(0), budget_))
                return {};
        } else if (auto* call = llvm::dyn_cast<clang::CallExpr>(value)) {
            if (! call->getDirectCallee() || ! call->getDirectCallee()->isConsteval()) return {};
        } else if (! llvm::isa<clang::ConstantExpr>(value)) {
            return {};
        }
        if (auto size = constant_size(locals_->function, &expression)) return { *size, *size };
        return {};
    }

    auto fits(const clang::Expr& index, std::uint64_t extent) -> bool {
        budget_          = max_nodes;
        const auto range = infer(index);
        return range && range->fits(extent);
    }

private:
    auto infer(const clang::Expr& expression, unsigned depth = 0) -> std::optional<Range> {
        if (! budget_ || depth >= max_depth) return {};
        --budget_;
        const auto* node = expression.IgnoreParens();
        auto        type = domain(context_, node->getType());
        if (! type) return {};
        if (const auto* var = variable(node)) {
            const auto range = lookup(var, *type);
            if (range.low != type->low || range.high != type->high) return range;
            // A loop counter's initializer only describes its first iteration.
            if (locals_ && ! llvm::isa<clang::ParmVarDecl>(var) && var->hasInit() &&
                locals_->stable(*var) && ! locals_->counters_.contains(var)) {
                const auto initial = infer(*var->getInit(), depth + 1);
                if (initial && type->includes(*initial)) return initial;
            }
            if (! var->getType().isConstQualified()) return type;
        }
        if (llvm::isa<clang::IntegerLiteral,
                      clang::DeclRefExpr,
                      clang::SubstNonTypeTemplateParmExpr,
                      clang::UnaryExprOrTypeTraitExpr>(node))
            if (auto known = constant(context_, *node)) return Range { *known, *known };
        if (auto* cast = llvm::dyn_cast<clang::CastExpr>(node)) {
            if (cast->getCastKind() == clang::CK_LValueToRValue ||
                cast->getCastKind() == clang::CK_IntegralCast ||
                cast->getCastKind() == clang::CK_NoOp) {
                auto input = infer(*cast->getSubExpr(), depth + 1);
                if (input && type->includes(*input)) return input;
            }
        } else if (auto* list = llvm::dyn_cast<clang::InitListExpr>(node)) {
            if (list->getNumInits() == 0) return Range { 0, 0 };
            if (list->getNumInits() == 1) {
                auto input = infer(*list->getInit(0), depth + 1);
                if (input && type->includes(*input)) return input;
            }
        } else if (auto* unary = llvm::dyn_cast<clang::UnaryOperator>(node);
                   unary && unary->getOpcode() == clang::UO_Minus) {
            if (auto input = infer(*unary->getSubExpr(), depth + 1)) {
                const Range result { -input->high, -input->low };
                if (type->includes(result)) return result;
            }
        } else if (auto* binary = llvm::dyn_cast<clang::BinaryOperator>(node)) {
            return arithmetic(*binary, *type, depth + 1);
        }
        return type;
    }

    auto bind(const clang::VarDecl* var, Range current) -> void {
        if (! locals_ || ! locals_->stable(*var)) return;
        for (auto& fact : facts_)
            if (fact.var == var) {
                fact.range = current;
                return;
            }
        if (facts_.size() < max_bindings) facts_.push_back({ var, current });
    }

    auto constrain(const clang::Expr& expression, Range limit) -> void {
        auto* var = variable(expression.IgnoreParenImpCasts());
        if (! var) return;
        const auto type = domain(context_, var->getType());
        if (! type) return;
        auto current = lookup(var, *type);
        // A promotion may preserve both bounds. A signed-to-unsigned conversion
        // can wrap, so a comparison in that domain need not constrain the source.
        auto* expr = expression.IgnoreParens();
        while (const auto* cast = llvm::dyn_cast<clang::ImplicitCastExpr>(expr)) {
            auto target = domain(context_, cast->getType());
            if (! target || ! target->includes(current) ||
                (cast->getCastKind() != clang::CK_LValueToRValue &&
                 cast->getCastKind() != clang::CK_IntegralCast &&
                 cast->getCastKind() != clang::CK_NoOp))
                return;
            expr = cast->getSubExpr()->IgnoreParens();
        }
        current.low  = std::max(current.low, limit.low);
        current.high = std::min(current.high, limit.high);
        if (current.low > current.high) return;
        bind(var, current);
    }

    auto exclude(const clang::Expr& source, Range range, Range other) -> void {
        if (other.low != other.high) return;
        if (range.low == other.low) ++range.low;
        if (range.high == other.low) --range.high;
        constrain(source, range);
    }

public:
    auto assume(const clang::Expr&    expression,
                bool                  truth,
                const clang::VarDecl* induction,
                unsigned              depth = 0) -> void {
        if (! budget_ || depth >= max_depth) return;
        --budget_;
        const auto* node = expression.IgnoreParens();
        if (auto* unary = llvm::dyn_cast<clang::UnaryOperator>(node);
            unary && unary->getOpcode() == clang::UO_LNot) {
            assume(*unary->getSubExpr(), ! truth, nullptr, depth + 1);
            return;
        }
        if (auto* cast = llvm::dyn_cast<clang::ImplicitCastExpr>(node);
            cast && cast->getCastKind() == clang::CK_IntegralToBoolean) {
            const auto& input = *cast->getSubExpr();
            if (! truth)
                constrain(input, { 0, 0 });
            else if (auto range = infer(input))
                exclude(input, *range, { 0, 0 });
            return;
        }
        auto* op = llvm::dyn_cast<clang::BinaryOperator>(node);
        if (! op) return;
        const auto kind = op->getOpcode();
        if ((kind == clang::BO_LAnd && truth) || (kind == clang::BO_LOr && ! truth)) {
            assume(*op->getLHS(), truth, nullptr, depth + 1);
            assume(*op->getRHS(), truth, nullptr, depth + 1);
            return;
        }
        if (! op->isComparisonOp()) return;
        auto* lhs = op->getLHS();
        auto* rhs = op->getRHS();
        if (kind == clang::BO_GT || kind == clang::BO_GE) std::swap(lhs, rhs);
        auto a = infer(*lhs);
        auto b = infer(*rhs);
        if (! a || ! b) return;
        if (kind == clang::BO_EQ || kind == clang::BO_NE) {
            if (truth == (kind == clang::BO_EQ)) {
                constrain(*lhs, *b);
                constrain(*rhs, *a);
            } else {
                exclude(*lhs, *a, *b);
                exclude(*rhs, *b, *a);
            }
            return;
        }
        if (kind != clang::BO_LT && kind != clang::BO_LE && kind != clang::BO_GT &&
            kind != clang::BO_GE)
            return;
        bool strict = kind == clang::BO_LT || kind == clang::BO_GT;
        if (! truth) {
            std::swap(a, b);
            std::swap(lhs, rhs);
            strict = ! strict;
        }
        a->high = std::min(a->high, b->high - strict);
        b->low  = std::max(b->low, a->low + strict);
        if (induction && variable(lhs->IgnoreParenImpCasts()) == induction) {
            const auto type = domain(context_, induction->getType());
            // The increment must stay representable before testing the bound again.
            if (type && a->high < type->high) {
                const auto start = infer(*induction->getInit());
                if (start && type->includes(*start)) a->low = std::max(a->low, start->low);
            }
        }
        constrain(*lhs, *a);
        constrain(*rhs, *b);
    }
};
} // namespace

struct IndexBounds::Analysis {
    explicit Analysis(const clang::FunctionDecl& function): locals(function) {}
    Locals                locals;
    std::optional<Ranges> ranges;
};

IndexBounds::IndexBounds(const clang::FunctionDecl& function): function_(function) {
}
IndexBounds::~IndexBounds() = default;

auto IndexBounds::restore(std::size_t depth) -> void {
    if (guards_.size() == depth) return;
    guards_.resize(depth);
    if (analysis_) analysis_->ranges.reset();
}

auto IndexBounds::push(const clang::Stmt*    region,
                       const clang::Expr*    condition,
                       bool                  truth,
                       const clang::VarDecl* induction) -> void {
    if (! condition || guards_.size() >= max_guards) return;
    guards_.push_back({ region, condition, truth, induction });
    if (analysis_) analysis_->ranges.reset();
}

auto IndexBounds::traverse(clang::Stmt* node, llvm::function_ref<void(clang::Stmt*)> visit)
    -> bool {
    const auto saved  = guards_.size();
    const auto branch = [&](const clang::Expr*    test,
                            bool                  truth,
                            clang::Stmt*          body,
                            const clang::VarDecl* induction = nullptr) {
        if (! body) return;
        push(body, test, truth, induction);
        visit(body);
        restore(saved);
    };
    if (auto* block = llvm::dyn_cast<clang::CompoundStmt>(node)) {
        for (auto* child : block->body()) {
            visit(child);
            auto* guard = llvm::dyn_cast<clang::IfStmt>(child);
            if (! guard || guard->isConstexpr() || guard->isConsteval()) continue;
            if (exits(guard->getThen()))
                push(block, guard->getCond(), false);
            else if (exits(guard->getElse()))
                push(block, guard->getCond(), true);
        }
        restore(saved);
    } else if (auto* guard = llvm::dyn_cast<clang::IfStmt>(node)) {
        if (guard->isConsteval()) return false;
        visit(guard->getInit());
        visit(guard->getConditionVariableDeclStmt());
        visit(guard->getCond());
        branch(guard->getCond(), true, guard->getThen());
        branch(guard->getCond(), false, guard->getElse());
    } else if (auto* loop = llvm::dyn_cast<clang::ForStmt>(node)) {
        visit(loop->getInit());
        visit(loop->getConditionVariableDeclStmt());
        visit(loop->getCond());
        visit(loop->getInc());
        branch(loop->getCond(), true, loop->getBody(), counter(*loop));
    } else if (auto* loop = llvm::dyn_cast<clang::WhileStmt>(node)) {
        visit(loop->getConditionVariableDeclStmt());
        visit(loop->getCond());
        branch(loop->getCond(), true, loop->getBody());
    } else if (auto* choose = llvm::dyn_cast<clang::ConditionalOperator>(node)) {
        visit(choose->getCond());
        branch(choose->getCond(), true, choose->getTrueExpr());
        branch(choose->getCond(), false, choose->getFalseExpr());
    } else if (auto* op = llvm::dyn_cast<clang::BinaryOperator>(node); op && op->isLogicalOp()) {
        visit(op->getLHS());
        branch(op->getLHS(), op->getOpcode() == clang::BO_LAnd, op->getRHS());
    } else {
        return false;
    }
    return true;
}

auto IndexBounds::prepare() -> bool {
    if (! analysis_) analysis_ = std::make_unique<Analysis>(function_);
    auto& [locals, ranges] = *analysis_;
    if (locals.jumps_) return false;
    if (! ranges) {
        ranges.emplace(locals);
        for (const auto& guard : guards_)
            if (! locals.case_entries_.contains(guard.region))
                ranges->assume(*guard.condition, guard.truth, guard.counter);
    }
    return true;
}

auto IndexBounds::prove(const clang::Expr& index, std::uint64_t extent) -> bool {
    return prepare() && analysis_->ranges->fits(index, extent);
}

auto IndexBounds::observe(const clang::CallExpr& site) -> void {
    const auto op = operation_for(site.getDirectCallee());
    if (op.range != RangeCall::Subrange && op.range != RangeCall::Disjoint) return;
    requires_disjoint_ |= op.range == RangeCall::Disjoint;
    sites_.push_back({ &site, { guards_.begin(), guards_.end() } });
}

auto IndexBounds::take_borrow_bounds() && -> std::unique_ptr<BorrowBounds> {
    if (! requires_disjoint_) return {};
    auto facts = std::make_unique<BorrowBounds>();
    for (const auto& site : sites_) {
        guards_.assign(site.guards.begin(), site.guards.end());
        if (analysis_) analysis_->ranges.reset();
        collect(*site.site, *facts);
    }
    return facts;
}

auto IndexBounds::collect(const clang::CallExpr& site, BorrowBounds& facts) -> void {
    const auto op = operation_for(site.getDirectCallee());
    if (! prepare()) return;
    const auto& locals = analysis_->locals;
    if (op.range == RangeCall::Disjoint) {
        for (const auto& guard : guards_) {
            if (locals.case_entries_.contains(guard.region)) continue;
            const auto* op = llvm::dyn_cast<clang::BinaryOperator>(guard.condition->IgnoreParens());
            if (! op || ! op->isRelationalOp()) continue;
            const auto* a = locals.symbol(*op->getLHS());
            const auto* b = locals.symbol(*op->getRHS());
            if (! a || ! b) continue;
            if ((op->getOpcode() == clang::BO_GT || op->getOpcode() == clang::BO_GE) == guard.truth)
                std::swap(a, b);
            facts.ordered[&site].emplace_back(a, b);
        }
        return;
    }
    const auto call = call_from(site);
    if (call.arguments.size() < op.argument + 2) return;
    facts.spans[&site] = { analysis_->ranges->count(*call.arguments[op.argument]),
                           analysis_->ranges->count(*call.arguments[op.argument + 1]) };
}

auto BorrowBounds::project(BorrowInterval& interval, const clang::Expr* site) const -> bool {
    auto it = spans.find(site);
    if (it == spans.end()) return false;
    const auto& [offset, count] = it->second;
    using Limit                 = std::optional<std::uint64_t>;
    auto add                    = [](Limit base, Limit delta) -> Limit {
        if (! base || ! delta || *delta > ~std::uint64_t {} - *base) return {};
        return *base + *delta;
    };
    auto start = add(interval.min_start, offset.low);
    if (! start) return false;
    interval.start_symbol = interval.max_start == 0 ? offset.symbol : nullptr;
    interval.min_start    = *start;
    interval.max_start    = add(interval.max_start, offset.high);
    interval.end_symbol   = interval.max_start == 0 ? count.symbol : nullptr;
    interval.empty |= count.high == 0;
    // A subrange stays inside its parent even when its own upper bound is unknown.
    if (auto end = add(interval.max_start, count.high);
        end && (! interval.max_end || *end < *interval.max_end))
        interval.max_end = *end;
    return true;
}

auto BorrowBounds::precedes(const BorrowInterval& left,
                            const BorrowInterval& right,
                            const clang::Expr*    site) const -> bool {
    if (left.max_end && *left.max_end <= right.min_start) return true;
    if (! left.end_symbol || ! right.start_symbol) return false;
    if (left.end_symbol == right.start_symbol) return true;
    auto it = ordered.find(site);
    return it != ordered.end() &&
           llvm::is_contained(it->second, std::pair { left.end_symbol, right.start_symbol });
}

auto bounded_subscript(const clang::ASTContext&         context,
                       const clang::ArraySubscriptExpr& subscript,
                       IndexBounds*                     bounds) -> bool {
    const auto* decay =
        llvm::dyn_cast<clang::ImplicitCastExpr>(subscript.getBase()->IgnoreParens());
    if (! decay || decay->getCastKind() != clang::CK_ArrayToPointerDecay) return false;
    const auto* array = context.getAsConstantArrayType(decay->getSubExpr()->getType());
    if (! array) return false;
    const auto  extent = array->getZExtSize();
    const auto& index  = *subscript.getIdx();
    if (Ranges(context).fits(index, extent)) return true;
    unsigned remaining = max_nodes;
    if (fixed_integer(index, remaining))
        if (auto value = constant(context, index)) return *value >= 0 && *value < extent;
    return bounds && bounds->prove(index, extent);
}
} // namespace safety_plugin
