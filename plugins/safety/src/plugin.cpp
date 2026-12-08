module safety;

import std;
import safety.ffi.clang;
import :borrow;
import :checker;
import :loans;

namespace safety_plugin
{

auto attribute_diagnostic(clang::Sema&          sema,
                          clang::SourceLocation location,
                          llvm::StringRef       message) -> void {
    sema.getDiagnostics().Report(location, clang::diag::err_fe_backend_plugin) << message;
}

class UnsafeAttribute final : public clang::ParsedAttrInfo {
public:
    UnsafeAttribute() {
        static constexpr Spelling spellings[] = { { clang::ParsedAttr::AS_CXX11, "unsafe" } };
        Spellings                             = spellings;
    }

    auto diagAppertainsToDecl(clang::Sema&             sema,
                              const clang::ParsedAttr& attribute,
                              const clang::Decl*       declaration) const -> bool override {
        if (llvm::isa<clang::FunctionDecl>(declaration)) return true;
        attribute_diagnostic(
            sema, attribute.getLoc(), "'unsafe' applies only to functions and compound statements");
        return false;
    }

    auto diagAppertainsToStmt(clang::Sema&             sema,
                              const clang::ParsedAttr& attribute,
                              const clang::Stmt*       statement) const -> bool override {
        if (llvm::isa<clang::CompoundStmt>(statement)) return true;
        attribute_diagnostic(
            sema, attribute.getLoc(), "'unsafe' applies only to functions and compound statements");
        return false;
    }

    auto handleDeclAttribute(clang::Sema&             sema,
                             clang::Decl*             declaration,
                             const clang::ParsedAttr& attribute) const -> AttrHandling override {
        if (! no_arguments(sema, attribute)) return AttributeNotApplied;
        declaration->addAttr(
            clang::AnnotateAttr::Create(sema.Context, "unsafe", nullptr, 0, attribute.getRange()));
        return AttributeApplied;
    }

    auto handleStmtAttribute(clang::Sema& sema,
                             clang::Stmt*,
                             const clang::ParsedAttr& attribute,
                             clang::Attr*&            result) const -> AttrHandling override {
        if (! no_arguments(sema, attribute)) return AttributeNotApplied;
        result =
            clang::AnnotateAttr::Create(sema.Context, "unsafe", nullptr, 0, attribute.getRange());
        return AttributeApplied;
    }

private:
    static auto no_arguments(clang::Sema& sema, const clang::ParsedAttr& attribute) -> bool {
        if (attribute.getNumArgs() == 0) return true;
        attribute_diagnostic(sema, attribute.getLoc(), "'unsafe' accepts no arguments");
        return false;
    }
};

enum class Marker
{
    Borrowed,
    NotInvalidating,
    Owner,
    Consumes,
    PreservesOwner,
    Retains
};

class BorrowAttribute final : public clang::ParsedAttrInfo {
    static auto permission(clang::Sema& sema, const clang::ParsedAttr& attribute) -> const char* {
        const auto& sources  = sema.getSourceManager();
        const auto& language = sema.getLangOpts();
        auto        location = clang::Lexer::getLocForEndOfToken(
            sources.getSpellingLoc(attribute.getRange().getEnd()), 0, sources, language);
        auto       token = clang::Token {};
        const auto next  = [&]() {
            do {
                if (location.isInvalid() ||
                    clang::Lexer::getRawToken(location, token, sources, language, true))
                    return false;
                location =
                    clang::Lexer::getLocForEndOfToken(token.getLocation(), 0, sources, language);
            } while (token.is(clang::tok::comment));
            return true;
        };
        // Clang preserves plugin attributes' argument tokens in the source range.
        if (! next() || ! token.is(clang::tok::l_paren) || ! next() ||
            ! token.is(clang::tok::raw_identifier))
            return nullptr;
        const auto name = token.getRawIdentifier();
        if (! next() || ! token.is(clang::tok::r_paren)) return nullptr;
        if (name == "shared") return shared_loan_annotation;
        if (name == "exclusive") return exclusive_loan_annotation;
        return nullptr;
    }

public:
    BorrowAttribute() {
        static constexpr Spelling spellings[] = { { clang::ParsedAttr::AS_CXX11,
                                                    "safety::borrow" } };
        Spellings                             = spellings;
    }

    auto diagAppertainsToDecl(clang::Sema&             sema,
                              const clang::ParsedAttr& attribute,
                              const clang::Decl*       declaration) const -> bool override {
        if (llvm::isa<clang::FunctionDecl>(declaration) &&
            ! llvm::isa<clang::CXXConstructorDecl, clang::CXXDestructorDecl>(declaration))
            return true;
        attribute_diagnostic(
            sema, attribute.getLoc(), "'safety::borrow' applies to functions returning a view");
        return false;
    }

    auto handleDeclAttribute(clang::Sema&             sema,
                             clang::Decl*             declaration,
                             const clang::ParsedAttr& attribute) const -> AttrHandling override {
        const auto* annotation = permission(sema, attribute);
        if (annotation == nullptr) {
            attribute_diagnostic(
                sema, attribute.getLoc(), "'safety::borrow' requires shared or exclusive");
            return AttributeNotApplied;
        }
        declaration->addAttr(clang::AnnotateAttr::Create(
            sema.Context, annotation, nullptr, 0, attribute.getRange()));
        return AttributeApplied;
    }
};

template<Marker Kind>
class MarkerAttribute final : public clang::ParsedAttrInfo {
    static constexpr auto name = [] {
        if constexpr (Kind == Marker::Borrowed) return borrowed_annotation;
        if constexpr (Kind == Marker::NotInvalidating) return not_invalidating_annotation;
        if constexpr (Kind == Marker::Owner) return owner_annotation;
        if constexpr (Kind == Marker::Consumes) return consumes_annotation;
        if constexpr (Kind == Marker::Retains) return retains_annotation;
        return preserves_owner_annotation;
    }();

public:
    MarkerAttribute() {
        static constexpr Spelling spellings[] = { { clang::ParsedAttr::AS_CXX11, name } };
        Spellings                             = spellings;
    }

    auto diagAppertainsToDecl(clang::Sema&             sema,
                              const clang::ParsedAttr& attribute,
                              const clang::Decl*       declaration) const -> bool override {
        if constexpr (Kind == Marker::Retains) {
            if (llvm::isa<clang::ParmVarDecl>(declaration)) return true;
            attribute_diagnostic(
                sema, attribute.getLoc(), "'safety::retains' applies to parameters");
        } else if constexpr (Kind == Marker::Borrowed || Kind == Marker::Owner) {
            if (llvm::isa<clang::CXXRecordDecl>(declaration)) return true;
            attribute_diagnostic(
                sema, attribute.getLoc(), std::format("'{}' applies to class types", name));
        } else {
            if (const auto* parameter = llvm::dyn_cast<clang::ParmVarDecl>(declaration)) {
                auto type = parameter->getType();
                if constexpr (Kind == Marker::Consumes) {
                    if (type->isReferenceType() && ! type.getNonReferenceType().isConstQualified())
                        return true;
                } else if constexpr (Kind == Marker::PreservesOwner) {
                    if (type->isRValueReferenceType() &&
                        ! type.getNonReferenceType().isConstQualified())
                        return true;
                } else {
                    if (type->isReferenceType() || type->isPointerType()) return true;
                }
            }
            if (const auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(declaration);
                method != nullptr && method->isImplicitObjectMemberFunction() &&
                ! llvm::isa<clang::CXXConstructorDecl, clang::CXXDestructorDecl>(method) &&
                (Kind == Marker::NotInvalidating || ! method->isConst())) {
                if constexpr (Kind != Marker::PreservesOwner) return true;
                if (method->getRefQualifier() == clang::RQ_RValue) return true;
            }
            if constexpr (Kind == Marker::Consumes) {
                attribute_diagnostic(sema,
                                     attribute.getLoc(),
                                     "'safety::consumes' applies to a non-const implicit-object "
                                     "method or a writable reference parameter");
            } else if constexpr (Kind == Marker::PreservesOwner) {
                attribute_diagnostic(
                    sema,
                    attribute.getLoc(),
                    "'safety::preserves_owner' applies to a non-const implicit-object "
                    "'&&' method or a writable rvalue-reference parameter");
            } else {
                attribute_diagnostic(sema,
                                     attribute.getLoc(),
                                     "'safety::not_invalidating' applies to an implicit-object "
                                     "method or a pointer or reference parameter");
            }
        }
        return false;
    }

    auto handleDeclAttribute(clang::Sema&             sema,
                             clang::Decl*             declaration,
                             const clang::ParsedAttr& attribute) const -> AttrHandling override {
        if (attribute.getNumArgs() != 0) {
            attribute_diagnostic(
                sema, attribute.getLoc(), std::format("'{}' accepts no arguments", name));
            return AttributeNotApplied;
        }
        declaration->addAttr(
            clang::AnnotateAttr::Create(sema.Context, name, nullptr, 0, attribute.getRange()));
        return AttributeApplied;
    }
};

class Plugin final : public clang::PluginASTAction {
    bool    annotations_only_ { false };
    Options options_;

public:
    auto CreateASTConsumer(clang::CompilerInstance& compiler, llvm::StringRef)
        -> std::unique_ptr<clang::ASTConsumer> override {
        if (annotations_only_) return std::make_unique<clang::ASTConsumer>();
        return make_consumer(compiler, std::move(options_));
    }

    auto ParseArgs(const clang::CompilerInstance&  compiler,
                   const std::vector<std::string>& arguments) -> bool override {
        if (arguments.empty()) return true;
        if (arguments.size() == 1 && arguments.front() == "annotations-only") {
            annotations_only_ = true;
            return true;
        }
        if (arguments.size() == 1) {
            const auto& argument = arguments.front();
            if (argument == "defer-flow") {
                options_.mode = Mode::DeferFlow;
                return true;
            }
            if (argument.starts_with("extract=") && argument.size() > 8) {
                options_ = { Mode::Extract, {}, argument.substr(8) };
                return true;
            }
            if (argument.starts_with("check=") && argument.size() > 6) {
                options_ = { Mode::IndexedCheck, argument.substr(6), {} };
                return true;
            }
        }
        if (arguments.size() == 2 && arguments[0].starts_with("merge=") &&
            arguments[0].size() > 6 && arguments[1].starts_with("out=") &&
            arguments[1].size() > 4) {
            options_ = { Mode::Merge, arguments[0].substr(6), arguments[1].substr(4) };
            return true;
        }
        compiler.getDiagnostics().Report(clang::diag::err_fe_backend_plugin)
            << "safety plugin received invalid arguments";
        return false;
    }

    auto getActionType() -> ActionType override { return AddBeforeMainAction; }
};

} // namespace safety_plugin

static clang::ParsedAttrInfoRegistry::Add<safety_plugin::UnsafeAttribute>
    unsafe_attribute("unsafe", "marks unsafe functions and compound statements");
static clang::ParsedAttrInfoRegistry::Add<
    safety_plugin::MarkerAttribute<safety_plugin::Marker::Borrowed>>
    borrowed_attribute("safety::borrowed", "marks a non-owning borrow type");
static clang::ParsedAttrInfoRegistry::Add<
    safety_plugin::MarkerAttribute<safety_plugin::Marker::NotInvalidating>>
    not_invalidating_attribute("safety::not_invalidating", "marks a non-invalidating effect");
static clang::ParsedAttrInfoRegistry::Add<
    safety_plugin::MarkerAttribute<safety_plugin::Marker::Owner>>
    owner_attribute("safety::owner", "marks a type whose move operations consume the source");
static clang::ParsedAttrInfoRegistry::Add<
    safety_plugin::MarkerAttribute<safety_plugin::Marker::Consumes>>
    consumes_attribute("safety::consumes", "marks a consuming receiver or reference parameter");
static clang::ParsedAttrInfoRegistry::Add<
    safety_plugin::MarkerAttribute<safety_plugin::Marker::PreservesOwner>>
    preserves_owner_attribute("safety::preserves_owner", "marks a non-consuming rvalue input");
static clang::ParsedAttrInfoRegistry::Add<
    safety_plugin::MarkerAttribute<safety_plugin::Marker::Retains>>
    retains_attribute("safety::retains", "marks an input whose contents can outlive the call");
static clang::ParsedAttrInfoRegistry::Add<safety_plugin::BorrowAttribute>
    borrow_attribute("safety::borrow", "declares the borrowing permission of a returned view");
static clang::FrontendPluginRegistry::Add<safety_plugin::Plugin>
    safety_plugin_registration("safety", "checks explicit unsafe operations");
