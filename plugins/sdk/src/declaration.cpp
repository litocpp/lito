module;

#include <clang/AST/ASTContext.h>
#include <clang/AST/DeclTemplate.h>
#include <clang/AST/PrettyPrinter.h>
#include <clang/Basic/Module.h>
#include <clang/Basic/SourceManager.h>
#include <clang/Basic/TargetInfo.h>
#include <clang/Frontend/CompilerInstance.h>
#include <clang/Lex/Lexer.h>
#include <llvm/ADT/DenseSet.h>
#include <llvm/ADT/SmallPtrSet.h>

#include <limits>
#include <string>

module lito.plugin;

namespace lito::plugin
{
auto file_char_range(const clang::CompilerInstance& compiler,
                     clang::CharSourceRange         range,
                     bool*                          non_contiguous) -> clang::CharSourceRange {
    if (non_contiguous) *non_contiguous = false;
    if (range.isInvalid()) return {};
    const auto& manager = compiler.getSourceManager();
    const auto  begin = range.getBegin(), end = range.getEnd();
    if (! begin.isFileID() || ! end.isFileID() || ! manager.isWrittenInSameFile(begin, end)) {
        if (non_contiguous) *non_contiguous = true;
        return {};
    }
    const auto chars = clang::Lexer::getAsCharRange(range, manager, compiler.getLangOpts());
    if (chars.isInvalid() || ! manager.isWrittenInSameFile(begin, chars.getEnd())) return {};
    bool       invalid = false;
    const auto buffer  = manager.getBufferData(manager.getFileID(begin), &invalid);
    const auto limit   = manager.getFileOffset(chars.getEnd());
    if (invalid || buffer.size() > std::numeric_limits<unsigned>::max() ||
        manager.getFileOffset(begin) > limit || limit > buffer.size())
        return {};
    return chars;
}

auto target_triple(const clang::ASTContext& context) -> std::string {
    return context.getTargetInfo().getTriple().str();
}

auto module_name(const clang::Decl& declaration) -> llvm::StringRef {
    const auto* module = declaration.getOwningModule();
    return module ? module->getPrimaryModuleInterfaceName() : llvm::StringRef {};
}

auto declaration_location(const clang::Decl& declaration) -> clang::PresumedLoc {
    const auto& sources = declaration.getASTContext().getSourceManager();
    return sources.getPresumedLoc(declaration.getLocation());
}

auto exported_functions(const clang::ASTContext& context)
    -> llvm::SmallVector<const clang::FunctionDecl*> {
    llvm::SmallVector<const clang::FunctionDecl*> functions;
    const auto*                                   module = context.getCurrentNamedModule();
    if (! module || ! module->isModuleInterfaceUnit()) return functions;
    llvm::SmallPtrSet<const clang::FunctionDecl*, 16> seen;
    auto visit = [&](auto&& self, const clang::DeclContext& scope) -> void {
        for (const auto* decl : scope.noload_decls()) {
            if (decl->isFromASTFile()) continue;
            if (const auto* fn = llvm::dyn_cast<clang::FunctionDecl>(decl)) {
                if (fn->getOwningModule() == module && ! fn->isImplicit() &&
                    ! fn->isInvalidDecl() && fn->getIdentifier() &&
                    ! llvm::isa<clang::CXXMethodDecl>(fn) &&
                    fn->getTemplatedKind() == clang::FunctionDecl::TK_NonTemplate &&
                    fn->isInExportDeclContext() && fn->isExternallyVisible() && ! fn->isDeleted() &&
                    ! fn->isConsteval() && ! fn->isVariadic() &&
                    seen.insert(fn->getCanonicalDecl()).second)
                    functions.push_back(fn);
            } else if (llvm::isa<clang::NamespaceDecl, clang::ExportDecl, clang::LinkageSpecDecl>(
                           decl)) {
                self(self, *llvm::cast<clang::DeclContext>(decl));
            }
        }
    };
    visit(visit, *context.getTranslationUnitDecl());
    return functions;
}

auto is_exported_tag(const clang::TagDecl& tag) -> bool {
    if (! tag.getIdentifier() || ! tag.isExternallyVisible() || tag.isInAnonymousNamespace())
        return false;
    const auto* outer = &tag;
    while (const auto* parent = llvm::dyn_cast<clang::CXXRecordDecl>(outer->getDeclContext())) {
        if (outer->getAccess() != clang::AS_public) return false;
        outer = parent;
    }
    return outer->getDeclContext()->isFileContext() &&
           (outer->isInExportDeclContext() || outer->getCanonicalDecl()->isInExportDeclContext());
}

auto is_field_aggregate(const clang::CXXRecordDecl& record) -> bool {
    if (! record.isAggregate() || record.getNumBases() || record.isUnion()) return false;
    for (const auto* field : record.fields())
        if (! field->getIdentifier() || field->isBitField() ||
            field->getAccess() != clang::AS_public)
            return false;
    return true;
}

auto has_distinct_values(const clang::EnumDecl& enumeration) -> bool {
    llvm::SmallDenseSet<llvm::APSInt, 8> values;
    for (const auto* entry : enumeration.enumerators())
        if (! values.insert(entry->getInitVal()).second) return false;
    return true;
}

auto lexical_context(const clang::Decl& declaration) -> const clang::DeclContext* {
    auto* lexical = declaration.getLexicalDeclContext();
    while (lexical &&
           (llvm::isa<clang::ExportDecl>(lexical) || llvm::isa<clang::LinkageSpecDecl>(lexical)))
        lexical = lexical->getLexicalParent();
    return lexical;
}

namespace
{
auto nameable_type(clang::QualType type) -> bool;

auto nameable_argument(const clang::TemplateArgument& argument) -> bool {
    if (argument.getKind() == clang::TemplateArgument::Type)
        return nameable_type(argument.getAsType());
    if (argument.getKind() == clang::TemplateArgument::Pack)
        for (const auto& item : argument.pack_elements())
            if (! nameable_argument(item)) return false;
    return true;
}

auto nameable_type(clang::QualType type) -> bool {
    const auto* value = type.getTypePtr();
    if (const auto* pointer = llvm::dyn_cast<clang::PointerType>(value))
        return nameable_type(pointer->getPointeeType());
    if (const auto* reference = llvm::dyn_cast<clang::ReferenceType>(value))
        return nameable_type(reference->getPointeeType());
    if (const auto* array = llvm::dyn_cast<clang::ArrayType>(value))
        return nameable_type(array->getElementType());
    if (const auto* paren = llvm::dyn_cast<clang::ParenType>(value))
        return nameable_type(paren->getInnerType());
    if (const auto* function = llvm::dyn_cast<clang::FunctionProtoType>(value)) {
        if (! nameable_type(function->getReturnType())) return false;
        for (auto parameter : function->param_types())
            if (! nameable_type(parameter)) return false;
    }
    if (const auto* specialization = llvm::dyn_cast<clang::TemplateSpecializationType>(value))
        for (const auto& argument : specialization->template_arguments())
            if (! nameable_argument(argument)) return false;
    if (const auto* tag = llvm::dyn_cast<clang::TagType>(value)) {
        if (! tag->getDecl()->getIdentifier()) return false;
        for (const clang::DeclContext* context = tag->getDecl()->getDeclContext(); context;
             context                           = context->getParent())
            if (const auto* record = llvm::dyn_cast<clang::RecordDecl>(context))
                if (! record->getIdentifier()) return false;
        if (const auto* specialization =
                llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(tag->getDecl()))
            for (const auto& argument : specialization->getTemplateArgs().asArray())
                if (! nameable_argument(argument)) return false;
    }
    return true;
}

auto type_policy(const clang::ASTContext& context) -> clang::PrintingPolicy {
    auto policy                   = context.getPrintingPolicy();
    policy.SuppressTagKeyword     = true;
    policy.SuppressUnwrittenScope = true;
    return policy;
}
} // namespace

auto type_name(clang::QualType type, const clang::ASTContext& context) -> std::string {
    if (type.isNull()) return {};
    return type.getAsString(type_policy(context));
}

auto type_id(clang::QualType type, const clang::ASTContext& context) -> std::string {
    if (type.isNull() || type->isUndeducedType() || type->isDependentType() ||
        ! nameable_type(type))
        return {};
    auto policy               = type_policy(context);
    policy.SuppressScope      = false;
    policy.FullyQualifiedName = true;
    return type.getAsString(policy);
}
} // namespace lito::plugin
