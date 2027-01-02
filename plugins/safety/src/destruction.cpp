module safety;

import std;
import lito.plugin;
import :borrow;
import :borrow_escape;
import :destruction;
import :effects;
import :loans;
import :place;

namespace safety_plugin
{
namespace
{

using Reads = std::set<EscapePath>;

class DestructorReads : public clang::ConstEvaluatedExprVisitor<DestructorReads> {
    using Visitor = clang::ConstEvaluatedExprVisitor<DestructorReads>;

    const clang::CXXMethodDecl& method_;
    Reads&                      paths_;
    unsigned                    depth_;

    auto member_storage(const clang::MemberExpr& member) const -> Place {
        const auto* base = member.getBase();
        if (member.isArrow() && ! llvm::isa<clang::CXXThisExpr>(base->IgnoreParenImpCasts()))
            return {};
        auto place = resolve_place(method_, base, PlaceKind::Storage);
        if (place.root != &method_ || place.indirect) return {};
        return place;
    }

    auto replaces_field(const clang::Expr& target) const -> bool {
        const auto* member = llvm::dyn_cast<clang::MemberExpr>(target.IgnoreParenImpCasts());
        if (! member || ! member_storage(*member)) return false;
        const auto* field = llvm::dyn_cast<clang::FieldDecl>(member->getMemberDecl());
        return field && ! field->getType()->isReferenceType();
    }

public:
    DestructorReads(const clang::CXXMethodDecl& method, Reads& paths, unsigned depth)
        : Visitor(method.getASTContext()), method_(method), paths_(paths), depth_(depth) {}

    auto shouldVisitDiscardedStmt() const -> bool { return false; }

    auto VisitCXXThisExpr(const clang::CXXThisExpr*) -> void { paths_.emplace(); }

    auto VisitMemberExpr(const clang::MemberExpr* member) -> void {
        const auto* field = llvm::dyn_cast<clang::FieldDecl>(member->getMemberDecl());
        auto        place = member_storage(*member);
        if (! field || ! place) return Visit(member->getBase());
        if (! may_carry_borrow(Context, field->getType())) return;
        place.path.push_back({ .field = field });
        paths_.insert(effect_path(place.path).value_or(EscapePath {}));
    }

    auto VisitCXXMemberCallExpr(const clang::CXXMemberCallExpr* call) -> void {
        const auto* method = call->getMethodDecl();
        const auto* object = call->getImplicitObjectArgument();
        if (depth_ && method && ! method->isVirtual() && object &&
            llvm::isa<clang::CXXThisExpr>(object->IgnoreParenImpCasts())) {
            if (const auto* body = method->getBody()) {
                DestructorReads(*method, paths_, depth_ - 1).Visit(body);
                for (const auto* arg : call->arguments()) Visit(arg);
                return;
            }
        }
        Visitor::VisitCallExpr(call);
    }

    auto VisitBinAssign(const clang::BinaryOperator* op) -> void {
        if (! replaces_field(*op->getLHS())) Visit(op->getLHS());
        Visit(op->getRHS());
    }

    auto VisitCXXOperatorCallExpr(const clang::CXXOperatorCallExpr* call) -> void {
        const auto* method = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(call->getDirectCallee());
        if (method && method->isTrivial() && call->getOperator() == clang::OO_Equal &&
            call->getNumArgs() == 2 && replaces_field(*call->getArg(0)))
            return Visit(call->getArg(1));
        Visitor::VisitCallExpr(call);
    }
};

auto collect_reads(clang::QualType type, unsigned depth) -> Reads {
    if (type.isNull() || type->isDependentType()) return {};
    const auto* record = type->getBaseElementTypeUnsafe()->getAsCXXRecordDecl();
    if (! record || ! (record = record->getDefinition()) || record->hasTrivialDestructor())
        return {};
    if (! depth || type_annotation(type, "safety::lock_guard")) return { EscapePath {} };
    if (auto payloads = borrow_payloads(type); payloads && ! payloads->opaque) {
        for (auto payload : payloads->types)
            if (! collect_reads(payload, depth - 1).empty()) return { EscapePath {} };
        return {};
    }
    const auto& ast = record->getASTContext();
    if (! may_carry_borrow(ast, type) && ! (record->hasUserDeclaredDestructor() &&
                                            llvm::any_of(record->fields(), [&](const auto* field) {
                                                return may_carry_borrow(ast, field->getType());
                                            })))
        return {};
    Reads      result;
    const auto add = [&](clang::QualType part, Projection projection) {
        auto paths = collect_reads(part, depth - 1);
        if (paths.empty()) return;
        auto prefix = effect_path({ projection });
        if (! prefix) {
            result.emplace();
            return;
        }
        for (const auto& path : paths) {
            auto joined = *prefix;
            joined.append_range(path);
            result.insert(std::move(joined));
        }
    };
    if (const auto* array = ast.getAsArrayType(type)) {
        add(array->getElementType(), {});
        return result;
    }
    if (const auto* dtor = record->getDestructor(); dtor && ! dtor->isDefaulted()) {
        const auto* body = dtor->getBody();
        if (! body) return { EscapePath {} };
        DestructorReads(*dtor, result, depth).Visit(body);
        if (result.contains(EscapePath {})) return { EscapePath {} };
    }
    if (! record->isUnion()) {
        for (const auto& base : record->bases())
            result.merge(collect_reads(base.getType(), depth - 1));
        for (const auto* field : record->fields()) add(field->getType(), { .field = field });
    }
    return result;
}

} // namespace

auto destructor_reads(const clang::FunctionDecl& function) -> LiveViews {
    LiveViews  result;
    const auto visit = [&](auto&& self, const clang::Stmt* statement) -> void {
        if (! statement || llvm::isa<clang::LambdaExpr>(statement)) return;
        if (const auto* decls = llvm::dyn_cast<clang::DeclStmt>(statement))
            for (const auto* decl : decls->decls()) {
                const auto* variable = llvm::dyn_cast<clang::VarDecl>(decl);
                if (! variable || ! variable->hasLocalStorage()) continue;
                auto type = variable->getType();
                if (type->isReferenceType()) {
                    const auto* init = variable->getInit();
                    if (const auto* cleanup = llvm::dyn_cast_or_null<clang::ExprWithCleanups>(init))
                        init = cleanup->getSubExpr();
                    const auto* temporary =
                        llvm::dyn_cast_or_null<clang::MaterializeTemporaryExpr>(init);
                    if (! temporary || temporary->getExtendingDecl() != variable) continue;
                    type = temporary->getType();
                }
                auto paths = collect_reads(type, 8);
                if (! paths.empty()) result.emplace(variable, std::move(paths));
            }
        for (const auto* child : statement->children()) self(self, child);
    };
    visit(visit, function.getBody());
    return result;
}

auto destroyed_on_unwind(const clang::VarDecl&  holder,
                         const clang::Stmt&     site,
                         const clang::CFGBlock& handler) -> bool {
    const auto& sources = holder.getASTContext().getSourceManager();
    if (! sources.isBeforeInTranslationUnit(holder.getLocation(), site.getBeginLoc())) return false;
    const auto* statement = llvm::dyn_cast_or_null<clang::CXXTryStmt>(handler.getTerminatorStmt());
    if (! statement || statement->getHandler(statement->getNumHandlers() - 1)->getExceptionDecl())
        return true;
    return sources.isBeforeInTranslationUnit(statement->getTryLoc(), holder.getLocation());
}

auto earlier_expiry(const clang::VarDecl& holder, const Place& place) -> clang::SourceLocation {
    // Clang can group trivial lifetime ends separately or omit them on exception edges.
    const auto* source = llvm::dyn_cast_or_null<clang::VarDecl>(
        place.temporary ? place.temporary->getExtendingDecl() : place.root);
    if (! source || ! source->isLocalVarDecl() || ! source->hasLocalStorage() ||
        source->getDeclContext() != holder.getDeclContext() ||
        (! place.temporary && source->getType()->isReferenceType()))
        return {};
    const auto& sources = holder.getASTContext().getSourceManager();
    if (sources.isBeforeInTranslationUnit(holder.getLocation(), source->getLocation()))
        return source->getLocation();
    return {};
}

} // namespace safety_plugin
