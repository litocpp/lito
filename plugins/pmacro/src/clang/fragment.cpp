module;

#include <clang/AST/ASTImporter.h>
#include <clang/AST/DeclLookups.h>
#include <clang/Basic/CharInfo.h>
#include <clang/Basic/Module.h>
#include <clang/Frontend/CompilerInvocation.h>
#include <clang/Frontend/FrontendAction.h>
#include <clang/Lex/HeaderSearchOptions.h>
#include <clang/Lex/PreprocessorOptions.h>
#include <clang/Sema/ExternalSemaSource.h>
#include <clang/Sema/Lookup.h>

module pmacro;

import std;
import lito.plugin;

#include "declarations.hpp"

namespace pmacro::clang_bridge
{

class FragmentDiagnostics final : public clang::DiagnosticConsumer {
public:
    auto HandleDiagnostic(clang::DiagnosticsEngine::Level level,
                          const clang::Diagnostic&        diagnostic) -> void override {
        clang::DiagnosticConsumer::HandleDiagnostic(level, diagnostic);
        if (level < clang::DiagnosticsEngine::Error) return;
        llvm::SmallString<256> text;
        diagnostic.FormatDiagnostic(text);
        errors.emplace_back(text.str());
    }
    std::vector<std::string> errors;
};

class FragmentImporter final : public clang::ASTImporter {
public:
    using clang::ASTImporter::ASTImporter;

    auto import_named(clang::NamedDecl* declaration) -> clang::NamedDecl* {
        auto imported = Import(declaration);
        if (! imported) {
            llvm::consumeError(imported.takeError());
            return nullptr;
        }
        return llvm::dyn_cast<clang::NamedDecl>(*imported);
    }

    auto host_definition(const clang::DeclContext* context) const -> clang::RecordDecl* {
        auto* record = llvm::dyn_cast<clang::RecordDecl>(context);
        if (! record || record->isFromASTFile()) return nullptr;
        auto* original = getImportedFromDecl(record).value_or(nullptr);
        if (! original || original->isFromASTFile()) return nullptr;
        return original->getDefinition();
    }

    auto lookup(clang::RecordDecl& record, clang::DeclarationName name)
        -> clang::DeclContext::lookup_result {
        if (name.isIdentifier())
            return record.lookup(&getFromContext().Idents.get(name.getAsString()));
        // Constructor and operator names belong to their AST context.
        const auto lookups = record.lookups();
        for (auto it = lookups.begin(); it != lookups.end(); ++it) {
            auto candidate = it.getLookupName();
            if (candidate.getNameKind() != name.getNameKind()) continue;
            auto imported = Import(candidate);
            if (! imported) {
                llvm::consumeError(imported.takeError());
                continue;
            }
            if (*imported == name) return *it;
        }
        return {};
    }

protected:
    auto ImportImpl(clang::Decl* declaration) -> llvm::Expected<clang::Decl*> override {
        if (llvm::isa<clang::ExportDecl>(declaration)) {
            auto context = ImportContext(declaration->getDeclContext());
            if (! context) return context.takeError();
            // Export affects module visibility, not the fragment's lexical lookup context.
            return MapImported(declaration, clang::Decl::castFromDeclContext(*context));
        }
        auto result = clang::ASTImporter::ImportImpl(declaration);
        if (! result || ! isMinimalImport() || declaration->isFromASTFile()) return result;
        // A reference to a local type must not reimport its members' module specializations.
        if (auto* record = llvm::dyn_cast<clang::RecordDecl>(*result);
            record && record->isCompleteDefinition() && ! record->isFromASTFile()) {
            record->setHasExternalVisibleStorage();
            record->setHasExternalLexicalStorage();
        }
        return result;
    }
};

class FragmentDependencies final : public clang::ExternalSemaSource {
public:
    FragmentDependencies(clang::Sema&             host,
                         clang::CompilerInstance& child,
                         const clang::Decl&       input,
                         bool                     methods)
        : host_(host),
          child_(child),
          input_(input),
          scope_(host.getCurScope()),
          importer_(child.getASTContext(),
                    child.getFileManager(),
                    host.Context,
                    host.getSourceManager().getFileManager(),
                    methods) {}

    auto LookupUnqualified(clang::LookupResult& result, clang::Scope*) -> bool override {
        if (! result.getLookupName().isIdentifier()) return false;
        map_contexts();
        auto                name = result.getLookupName().getAsString();
        clang::LookupResult found(host_,
                                  clang::DeclarationName(&host_.Context.Idents.get(name)),
                                  {},
                                  result.getLookupKind());
        found.suppressDiagnostics();
        if (! host_.LookupName(found, scope_) || found.empty()) return false;
        // Sema combines this source with the fragment's module reader after imports.
        auto& ast    = child_.getASTContext();
        auto* source = child_.getSema().getExternalSource();
        if (importer_.isMinimalImport() && ast.getExternalSource() != source)
            ast.setExternalSource(source);
        for (auto* declaration : found) {
            if (llvm::isa<clang::TemplateTypeParmDecl,
                          clang::NonTypeTemplateParmDecl,
                          clang::TemplateTemplateParmDecl>(declaration))
                continue;
            if (auto* record = llvm::dyn_cast<clang::CXXRecordDecl>(declaration))
                if (record->isBeingDefined() || record->isInjectedClassName()) continue;
            bool enclosing = false;
            for (auto* context = input_.getLexicalDeclContext(); context;
                 context       = context->getLexicalParent())
                if (clang::Decl::castFromDeclContext(context) == declaration) enclosing = true;
            if (enclosing) continue;
            if (auto* named = importer_.import_named(declaration)) result.addDecl(named);
        }
        result.resolveKind();
        return ! result.empty();
    }

    auto FindExternalVisibleDeclsByName(const clang::DeclContext* context,
                                        clang::DeclarationName    name,
                                        const clang::DeclContext*) -> bool override {
        auto* record = importer_.host_definition(context);
        if (! record) return false;
        // Importing a member may look it up again in the destination context.
        SetNoExternalVisibleDeclsForName(context, name);
        llvm::SmallVector<clang::NamedDecl*, 4> matches;
        for (auto* member : importer_.lookup(*record, name))
            if (auto* named = importer_.import_named(member)) matches.push_back(named);
        if (matches.empty()) return false;
        SetExternalVisibleDeclsForName(context, name, matches);
        return true;
    }

    auto FindExternalLexicalDecls(const clang::DeclContext*                   context,
                                  llvm::function_ref<bool(clang::Decl::Kind)> want,
                                  llvm::SmallVectorImpl<clang::Decl*>& result) -> void override {
        // Aggregate initialization requests fields in order. A full lexical walk at
        // the end of parsing has already cleared the external storage flag.
        if (! context->hasExternalLexicalStorage() || ! want(clang::Decl::Field)) return;
        auto* record = importer_.host_definition(context);
        if (! record) return;
        context->setHasExternalLexicalStorage(false);
        // ASTImporter attaches fields in lookup order. Let Clang attach the complete
        // sequence in declaration order, including fields already found by name.
        for (auto* field : record->fields()) {
            auto* imported = importer_.import_named(field);
            if (! imported) continue;
            if (context->isDeclInLexicalTraversal(imported))
                imported->getLexicalDeclContext()->removeDecl(imported);
            result.push_back(imported);
        }
    }

private:
    auto map_contexts() -> void {
        // Reuse the lexical contexts parsed for this input instead of importing incomplete records.
        for (auto* to = child_.getSema().CurContext; to; to = to->getLexicalParent()) {
            auto* named_to = llvm::dyn_cast<clang::NamedDecl>(to);
            if (! named_to) continue;
            for (auto* from = llvm::dyn_cast<clang::DeclContext>(&input_); from;
                 from       = from->getLexicalParent()) {
                const auto* named_from = llvm::dyn_cast<clang::NamedDecl>(from);
                if (! named_from || named_from->getKind() != named_to->getKind() ||
                    named_from->getQualifiedNameAsString() != named_to->getQualifiedNameAsString())
                    continue;
                auto* declaration = const_cast<clang::NamedDecl*>(named_from);
                if (! importer_.GetAlreadyImportedOrNull(declaration))
                    importer_.MapImported(declaration, named_to);
                if (! importer_.GetAlreadyImportedOrNull(declaration->getCanonicalDecl()))
                    importer_.MapImported(declaration->getCanonicalDecl(),
                                          named_to->getCanonicalDecl());
                break;
            }
        }
    }
    clang::Sema&             host_;
    clang::CompilerInstance& child_;
    const clang::Decl&       input_;
    clang::Scope*            scope_;
    FragmentImporter         importer_;
};

class FragmentConsumer final : public clang::ASTConsumer {
public:
    using Snapshot = std::expected<std::shared_ptr<const Declaration>, DeclarationError>;
    FragmentConsumer(clang::CompilerInstance& compiler,
                     SourceRegistry&          parent,
                     std::uint32_t            offset,
                     Span                     input,
                     std::string              name,
                     Snapshot&                result)
        : sources_(compiler, parent, offset, input),
          declarations_(compiler, sources_),
          name_(std::move(name)),
          result_(result) {}

    auto HandleTagDeclDefinition(clang::TagDecl* declaration) -> void override {
        if (declaration->getQualifiedNameAsString() == name_) record_ = declaration;
    }

    auto HandleTranslationUnit(clang::ASTContext& context) -> void override {
        // Nested method defaults are parsed after the enclosing class has closed.
        if (record_ && ! context.getDiagnostics().hasErrorOccurred())
            result_ = declarations_.get(*record_);
    }

private:
    SourceRegistry   sources_;
    DeclarationStore declarations_;
    std::string      name_;
    Snapshot&        result_;
    clang::TagDecl*  record_ {};
};

class FragmentAction final : public clang::ASTFrontendAction {
public:
    FragmentAction(clang::Sema&                host,
                   SourceRegistry&             parent,
                   std::uint32_t               offset,
                   Span                        input,
                   const clang::Decl&          declaration,
                   std::string                 name,
                   FragmentConsumer::Snapshot& result,
                   bool                        methods)
        : host_(host),
          parent_(parent),
          offset_(offset),
          input_(input),
          declaration_(declaration),
          name_(std::move(name)),
          result_(result),
          methods_(methods) {}

    auto CreateASTConsumer(clang::CompilerInstance& child, llvm::StringRef)
        -> std::unique_ptr<clang::ASTConsumer> override {
        child.setExternalSemaSource(llvm::IntrusiveRefCntPtr<clang::ExternalSemaSource>(
            new FragmentDependencies(host_, child, declaration_, methods_)));
        return std::make_unique<FragmentConsumer>(child, parent_, offset_, input_, name_, result_);
    }

private:
    clang::Sema&                host_;
    SourceRegistry&             parent_;
    std::uint32_t               offset_;
    Span                        input_;
    const clang::Decl&          declaration_;
    std::string                 name_;
    FragmentConsumer::Snapshot& result_;
    bool                        methods_;
};

auto analyze_record(clang::CompilerInstance&                         host,
                    SourceRegistry&                                  sources,
                    const clang::CXXRecordDecl&                      record,
                    std::string_view                                 input,
                    Span                                             span,
                    std::optional<std::span<const std::string_view>> method_scope)
    -> FragmentConsumer::Snapshot {
    auto contexts = std::vector<const clang::DeclContext*> {};
    for (auto* context = record.getLexicalDeclContext(); context && ! context->isTranslationUnit();
         context       = context->getLexicalParent())
        contexts.push_back(context);
    std::string prefix, suffix;
    if (method_scope) {
        // A partition import is relative to its primary module, even in a method fragment.
        std::string imports;
        for (const auto* imported : host.getASTContext().local_imports()) {
            const auto* module = imported->getImportedModule();
            if (! module || ! module->isInterfaceOrPartition()) continue;
            auto name = module->getFullModuleName();
            if (module->isModulePartition()) {
                auto primary = module->getPrimaryModuleInterfaceName();
                if (prefix.empty()) prefix = "module " + primary.str() + ":__pmacro_fragment;\n";
                name.erase(0, primary.size());
            }
            imports += "import " + name + ";\n";
        }
        prefix += imports;
    }
    for (auto context = contexts.rbegin(); context != contexts.rend(); ++context) {
        if (const auto* ns = llvm::dyn_cast<clang::NamespaceDecl>(*context))
            prefix += std::string(ns->isInline() ? "inline namespace " : "namespace ") +
                      ns->getNameAsString() + " {\n";
        else if (const auto* outer = llvm::dyn_cast<clang::RecordDecl>(*context))
            prefix += std::string(outer->isUnion()   ? "union "
                                  : outer->isClass() ? "class "
                                                     : "struct ") +
                      outer->getNameAsString() + " {\n";
        else
            continue;
        suffix = (llvm::isa<clang::RecordDecl>(*context) ? "};\n" : "}\n") + suffix;
    }
    if (auto* templated = record.getDescribedClassTemplate()) {
        llvm::raw_string_ostream out(prefix);
        templated->getTemplateParameters()->print(out, host.getASTContext());
        out.flush();
    }
    auto name = record.getQualifiedNameAsString();
    if (method_scope) {
        prefix += "struct " + record.getNameAsString() + " {\n";
        if (! method_scope->empty()) {
            prefix += "template<";
            for (auto parameter : *method_scope) {
                if (! clang::isValidAsciiIdentifier(parameter))
                    return std::unexpected(DeclarationError::InvalidDeclaration);
                prefix += "class ";
                prefix += parameter;
                prefix += ',';
            }
            prefix.back() = '>';
        }
        prefix += "struct __pmacro_methods {\n";
        suffix = "};\n};\n" + suffix;
        name += "::__pmacro_methods";
    }
    const auto              offset     = static_cast<std::uint32_t>(prefix.size());
    auto                    source     = prefix + std::string(input) + "\n" + suffix;
    auto                    invocation = std::make_shared<clang::CompilerInvocation>();
    clang::CompilerInstance child(invocation);
    auto*                   diagnostics = new FragmentDiagnostics;
    child.createDiagnostics(diagnostics);
    auto        triple      = host.getTarget().getTriple().str();
    const char* arguments[] = { "-x",      "c++",         "-std=c++23", "-fsyntax-only",
                                "-triple", triple.c_str() };
    if (! clang::CompilerInvocation::CreateFromArgs(*invocation, arguments, child.getDiagnostics()))
        return std::unexpected(DeclarationError::InvalidDeclaration);
    invocation->getDiagnosticOpts().ShowCarets = false;
    invocation->getTargetOpts()                = host.getInvocation().getTargetOpts();
    if (method_scope) {
        // Clang validates the exception model when loading the translation unit's modules.
        invocation->getCodeGenOpts().setExceptionHandling(
            host.getInvocation().getCodeGenOpts().getExceptionHandling());
        invocation->getHeaderSearchOpts().PrebuiltModuleFiles =
            host.getInvocation().getHeaderSearchOpts().PrebuiltModuleFiles;
        invocation->getHeaderSearchOpts().PrebuiltModulePaths =
            host.getInvocation().getHeaderSearchOpts().PrebuiltModulePaths;
        invocation->getFrontendOpts().ModuleFiles = host.getFrontendOpts().ModuleFiles;
    }
    auto& language = invocation->getLangOpts();
    language       = host.getLangOpts();
    language.setCompilingModule(clang::LangOptions::CMK_None);
    language.ModuleName.clear();
    language.CurrentModule.clear();
    language.IsHeaderFile = false;
    // Clang's module map needs a FileEntryRef for a named module's main file.
    constexpr auto filename = "__lito_pmacro_input.cpp";
    auto           buffer   = llvm::MemoryBuffer::getMemBufferCopy(source, filename);
    invocation->getPreprocessorOpts().addRemappedFile(filename, buffer.release());
    invocation->getFrontendOpts().Inputs.clear();
    invocation->getFrontendOpts().Inputs.emplace_back(filename,
                                                      clang::InputKind(clang::Language::CXX));
    FragmentConsumer::Snapshot result = std::unexpected(DeclarationError::InvalidDeclaration);
    FragmentAction             action(host.getSema(),
                                      sources,
                                      offset,
                                      span,
                                      record,
                                      std::move(name),
                                      result,
                                      method_scope.has_value());
    if (! child.ExecuteAction(action) || child.getDiagnostics().hasErrorOccurred())
        return std::unexpected(DeclarationError::InvalidDeclaration);
    return result;
}

auto analyze_declaration(clang::CompilerInstance& host,
                         SourceRegistry&          sources,
                         const clang::Decl&       declaration,
                         std::string_view         input,
                         Span                     span)
    -> std::expected<std::shared_ptr<const Declaration>, DeclarationError> {
    const auto* record = llvm::dyn_cast<clang::CXXRecordDecl>(&declaration);
    if (! record || ! record->isBeingDefined())
        return std::unexpected(DeclarationError::IncompleteDefinition);
    return analyze_record(host, sources, *record, input, span, std::nullopt);
}

auto analyze_members(clang::CompilerInstance&          host,
                     SourceRegistry&                   sources,
                     const clang::CXXRecordDecl&       record,
                     RenderedOutput                    members,
                     std::span<const std::string_view> type_parameters)
    -> std::expected<RecordInfo, DeclarationError> {
    auto span     = sources.register_fragment(members.text, std::move(members.origins));
    auto snapshot = analyze_record(host, sources, record, members.text, span, type_parameters);
    if (! snapshot) return std::unexpected(snapshot.error());
    const auto* parsed = std::get_if<RecordInfo>(&(*snapshot)->data);
    if (! parsed) return std::unexpected(DeclarationError::InvalidDeclaration);
    return *parsed;
}

} // namespace pmacro::clang_bridge
