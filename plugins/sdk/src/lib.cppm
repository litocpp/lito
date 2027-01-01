module;

#include <clang/AST/ASTConsumer.h>
#include <clang/AST/ASTContext.h>
#include <clang/AST/Attr.h>
#include <clang/AST/Decl.h>
#include <clang/AST/DeclCXX.h>
#include <clang/AST/DeclTemplate.h>
#include <clang/AST/EvaluatedExprVisitor.h>
#include <clang/AST/Expr.h>
#include <clang/AST/ExprCXX.h>
#include <clang/AST/ExprConcepts.h>
#include <clang/AST/ParentMapContext.h>
#include <clang/AST/RecursiveASTVisitor.h>
#include <clang/AST/Stmt.h>
#include <clang/AST/StmtCXX.h>
#include <clang/AST/TypeLoc.h>
#include <clang/Analysis/Analyses/LifetimeSafety/LifetimeAnnotations.h>
#include <clang/Analysis/CFG.h>
#include <clang/Basic/Builtins.h>
#include <clang/Basic/DiagnosticFrontend.h>
#include <clang/Basic/FileManager.h>
#include <clang/Basic/Module.h>
#include <clang/Basic/SourceLocation.h>
#include <clang/Basic/SourceManager.h>
#include <clang/Basic/TokenKinds.h>
#include <clang/Frontend/CompilerInstance.h>
#include <clang/Frontend/FrontendPluginRegistry.h>
#if __has_include(<clang/UnifiedSymbolResolution/USRGeneration.h>)
#include <clang/UnifiedSymbolResolution/USRGeneration.h>
#else
#include <clang/Index/USRGeneration.h>
#endif
#include <clang/Lex/Lexer.h>
#include <clang/Lex/LiteralSupport.h>
#include <clang/Lex/PPCallbacks.h>
#include <clang/Lex/Preprocessor.h>
#include <clang/Lex/Token.h>
#include <clang/Sema/ParsedAttr.h>
#include <clang/Sema/Sema.h>
#include <clang/Sema/SemaConsumer.h>

#include <llvm/ADT/APSInt.h>
#include <llvm/ADT/ArrayRef.h>
#include <llvm/ADT/STLFunctionalExtras.h>
#include <llvm/ADT/SmallBitVector.h>
#include <llvm/ADT/SmallString.h>
#include <llvm/ADT/SmallVector.h>
#include <llvm/ADT/StringExtras.h>
#include <llvm/ADT/StringRef.h>
#include <llvm/ADT/Twine.h>
#include <llvm/Config/llvm-config.h>
#include <llvm/Support/Casting.h>
#include <llvm/Support/Error.h>
#include <llvm/Support/JSON.h>
#include <llvm/Support/MemoryBuffer.h>
#include <llvm/Support/raw_ostream.h>

#include <optional>
#include <string>

export module lito.plugin;

namespace clang
{
export using clang::ASTConsumer;
export using clang::ASTContext;
export using clang::AS_private;
export using clang::AS_protected;
export using clang::AnnotateAttr;
export using clang::ArrayInitIndexExpr;
export using clang::ArraySubscriptExpr;
export using clang::AsmStmt;
export using clang::AtomicExpr;
export using clang::Attr;
export using clang::AttributedStmt;
export using clang::AttributedTypeLoc;
export using clang::BO_Add;
export using clang::BO_AddAssign;
export using clang::BO_And;
export using clang::BO_Assign;
export using clang::BO_Comma;
export using clang::BO_EQ;
export using clang::BO_GE;
export using clang::BO_GT;
export using clang::BO_LAnd;
export using clang::BO_LE;
export using clang::BO_LOr;
export using clang::BO_LT;
export using clang::BO_Mul;
export using clang::BO_NE;
export using clang::BO_PtrMemD;
export using clang::BO_PtrMemI;
export using clang::BO_Rem;
export using clang::BO_Shr;
export using clang::BO_Sub;
export using clang::BO_SubAssign;
export using clang::BinaryOperator;
export using clang::BindingDecl;
export using clang::BreakStmt;
export using clang::BuiltinBitCastExpr;
export using clang::BuiltinType;
export using clang::CC_C;
export using clang::CFG;
export using clang::CFGBlock;
export using clang::CFGElement;
export using clang::CFGImplicitDtor;
export using clang::CFGInitializer;
export using clang::CFGLifetimeEnds;
export using clang::CFGNewAllocator;
export using clang::CFGStmt;
export using clang::CK_ArrayToPointerDecay;
export using clang::CK_BaseToDerived;
export using clang::CK_BitCast;
export using clang::CK_ConstructorConversion;
export using clang::CK_DerivedToBase;
export using clang::CK_UncheckedDerivedToBase;
export using clang::CK_IntegralCast;
export using clang::CK_IntegralToBoolean;
export using clang::CK_IntegralToPointer;
export using clang::CK_LValueBitCast;
export using clang::CK_LValueToRValue;
export using clang::CK_NoOp;
export using clang::CK_NullToPointer;
export using clang::CK_PointerToIntegral;
export using clang::CLanguageLinkage;
export using clang::CXXBindTemporaryExpr;
export using clang::CXXConstCastExpr;
export using clang::CXXConstructExpr;
export using clang::CXXConstructorDecl;
export using clang::CXXConversionDecl;
export using clang::CXXCtorInitializer;
export using clang::CXXDefaultArgExpr;
export using clang::CXXDefaultInitExpr;
export using clang::CXXDeleteExpr;
export using clang::CXXDestructorDecl;
export using clang::CXXDynamicCastExpr;
export using clang::CXXForRangeStmt;
export using clang::CXXFunctionalCastExpr;
export using clang::CXXMemberCallExpr;
export using clang::CXXMethodDecl;
export using clang::CXXNewExpr;
export using clang::CXXNewInitializationStyle;
export using clang::CXXNoexceptExpr;
export using clang::CXXOperatorCallExpr;
export using clang::CXXParenListInitExpr;
export using clang::CXXPseudoDestructorExpr;
export using clang::CXXRecordDecl;
export using clang::CXXReinterpretCastExpr;
export using clang::CXXThisExpr;
export using clang::CXXThrowExpr;
export using clang::CXXTryStmt;
export using clang::CXXTypeidExpr;
export using clang::CXXUuidofExpr;
export using clang::CallExpr;
export using clang::CastExpr;
export using clang::CharSourceRange;
export using clang::ChooseExpr;
export using clang::ConstantExpr;
export using clang::ClassTemplateSpecializationDecl;
export using clang::CompilerInstance;
export using clang::CompoundAssignOperator;
export using clang::CompoundStmt;
export using clang::ConstEvaluatedExprVisitor;
export using clang::ConditionalOperator;
export using clang::ContinueStmt;
export using clang::CoreturnStmt;
export using clang::CoroutineBodyStmt;
export using clang::CoroutineSuspendExpr;
export using clang::Decl;
export using clang::DeclContext;
export using clang::DeclGroupRef;
export using clang::DeclRefExpr;
export using clang::DeclStmt;
export using clang::DiagnosticsEngine;
export using clang::EST_DependentNoexcept;
export using clang::EST_Unevaluated;
export using clang::EST_Uninstantiated;
export using clang::EST_Unparsed;
export using clang::EmptyDecl;
export using clang::EnumDecl;
export using clang::EnumType;
export using clang::ExplicitCastExpr;
export using clang::ExportDecl;
export using clang::Expr;
export using clang::ExprWithCleanups;
export using clang::FieldDecl;
export using clang::FileID;
export using clang::FrontendPluginRegistry;
export using clang::ForStmt;
export using clang::FunctionDecl;
export using clang::FunctionProtoType;
export using clang::FunctionTemplateDecl;
export using clang::GenericSelectionExpr;
export using clang::IfStmt;
export using clang::ImplicitCastExpr;
export using clang::InitListExpr;
export using clang::IntegerLiteral;
export using clang::LabelStmt;
export using clang::LambdaExpr;
export using clang::LCK_ByRef;
export using clang::LCK_This;
export using clang::LangOptions;
export using clang::Lexer;
export using clang::LifetimeBoundAttr;
export using clang::LifetimeCaptureByAttr;
export using clang::LinkageSpecDecl;
export using clang::MaterializeTemporaryExpr;
export using clang::MemberExpr;
export using clang::NamedDecl;
export using clang::NamespaceDecl;
export using clang::NoEscapeAttr;
export using clang::NoUniqueAddressAttr;
export using clang::NullStmt;
export using clang::OO_Arrow;
export using clang::OO_Call;
export using clang::OO_Equal;
export using clang::OO_Star;
export using clang::ObjCMessageExpr;
export using clang::PPCallbacks;
export using clang::ParmVarDecl;
export using clang::ParsedAttr;
export using clang::ParsedAttrInfo;
export using clang::ParsedAttrInfoRegistry;
export using clang::PluginASTAction;
export using clang::Preprocessor;
export using clang::PresumedLoc;
export using clang::PrintingPolicy;
export using clang::QualType;
export using clang::RQ_LValue;
export using clang::RQ_RValue;
export using clang::RecordDecl;
export using clang::RecordType;
export using clang::RecursiveASTVisitor;
export using clang::RequiresExpr;
export using clang::ReturnStmt;
export using clang::SC_Static;
export using clang::SD_Automatic;
export using clang::SD_FullExpression;
export using clang::Sema;
export using clang::SemaConsumer;
export using clang::SourceLocation;
export using clang::SourceManager;
export using clang::SourceRange;
export using clang::Stmt;
export using clang::StringLiteral;
export using clang::StringLiteralKind;
export using clang::StringLiteralParser;
export using clang::SubstNonTypeTemplateParmExpr;
export using clang::TagDecl;
export using clang::TagType;
export using clang::SwitchCase;
export using clang::SwitchStmt;
export using clang::TemplateArgument;
export using clang::TemplateDecl;
export using clang::Token;
export using clang::TranslationUnitDecl;
export using clang::TypeLoc;
export using clang::UO_AddrOf;
export using clang::UO_Deref;
export using clang::UO_LNot;
export using clang::UO_Minus;
export using clang::UnaryExprOrTypeTraitExpr;
export using clang::UnaryOperator;
export using clang::ValueDecl;
export using clang::VarDecl;
export using clang::VectorType;
export using clang::WhileStmt;
export using clang::operator==;
} // namespace clang

namespace clang::Builtin
{
export using clang::Builtin::BI__builtin_addressof;
export using clang::Builtin::BI__builtin_launder;
export using clang::Builtin::BI__builtin_memcpy_inline;
export using clang::Builtin::BI__builtin_memset_inline;
export using clang::Builtin::BIbcopy;
export using clang::Builtin::BIbzero;
export using clang::Builtin::BImemcpy;
export using clang::Builtin::BImemmove;
export using clang::Builtin::BImempcpy;
export using clang::Builtin::BImemset;
} // namespace clang::Builtin

namespace clang::diag
{
export using clang::diag::err_fe_backend_plugin;
} // namespace clang::diag

namespace clang::lifetimes
{
export using clang::lifetimes::implicitObjectParamIsLifetimeBound;
} // namespace clang::lifetimes

namespace clang::SrcMgr
{
export using clang::SrcMgr::C_User;
} // namespace clang::SrcMgr

namespace clang::tok
{
export using clang::tok::TokenKind;
export using clang::tok::colon;
export using clang::tok::coloncolon;
export using clang::tok::comma;
export using clang::tok::comment;
export using clang::tok::eof;
export using clang::tok::equal;
export using clang::tok::hash;
export using clang::tok::hashhash;
export using clang::tok::l_brace;
export using clang::tok::l_paren;
export using clang::tok::l_square;
export using clang::tok::r_brace;
export using clang::tok::r_paren;
export using clang::tok::r_square;
export using clang::tok::raw_identifier;
export using clang::tok::semi;
export using clang::tok::string_literal;
export using clang::tok::unknown;
} // namespace clang::tok

namespace llvm
{
export using llvm::APSInt;
export using llvm::ArrayRef;
export using llvm::MemoryBuffer;
export using llvm::SmallBitVector;
export using llvm::SmallString;
export using llvm::SmallVector;
export using llvm::SmallVectorImpl;
export using llvm::StringLiteral;
export using llvm::StringRef;
export using llvm::all_of;
export using llvm::any_of;
export using llvm::cast;
export using llvm::consumeError;
export using llvm::drop_begin;
export using llvm::dyn_cast;
export using llvm::dyn_cast_or_null;
export using llvm::find_if;
export using llvm::function_ref;
export using llvm::isSpace;
export using llvm::is_contained;
export using llvm::isa;
export using llvm::isa_and_nonnull;
export using llvm::none_of;
export using llvm::operator+;
export using llvm::operator==;
export using llvm::printEscapedString;
export using llvm::raw_fd_ostream;
export using llvm::raw_string_ostream;
export using llvm::reverse;
export using llvm::zip;
} // namespace llvm

namespace llvm::json
{
export using llvm::json::Array;
export using llvm::json::Object;
export using llvm::json::Value;
export using llvm::json::operator<<;
export using llvm::json::parse;
} // namespace llvm::json

export namespace lito::plugin
{
inline constexpr unsigned llvm_version_major = LLVM_VERSION_MAJOR;

inline auto report(clang::DiagnosticsEngine&       diagnostics,
                   clang::SourceLocation           location,
                   clang::DiagnosticsEngine::Level level,
                   llvm::StringRef                 message) -> void {
    // Custom warning IDs do not survive PCM diagnostic mapping serialization.
    using Engine = clang::DiagnosticsEngine;
    unsigned id;
    switch (level) {
    case Engine::Ignored: return;
    case Engine::Note: id = clang::diag::note_fe_backend_plugin; break;
    case Engine::Remark: id = clang::diag::remark_fe_backend_plugin; break;
    case Engine::Warning: id = clang::diag::warn_fe_backend_plugin; break;
    case Engine::Error: id = clang::diag::err_fe_backend_plugin; break;
    case Engine::Fatal: id = diagnostics.getCustomDiagID(level, "%0"); break;
    }
    diagnostics.Report(location, id) << message;
}

inline auto report_error(clang::DiagnosticsEngine& diagnostics,
                         clang::SourceLocation     location,
                         llvm::StringRef           message) -> void {
    report(diagnostics, location, clang::DiagnosticsEngine::Error, message);
}

inline auto declaration_usr(const clang::Decl& declaration) -> llvm::SmallString<128> {
    llvm::SmallString<128> usr;
    if (clang::index::generateUSRForDecl(&declaration, usr)) return {};
    return usr;
}

inline auto type_usr(clang::QualType type, clang::ASTContext& context) -> llvm::SmallString<128> {
    llvm::SmallString<128> usr;
    if (clang::index::generateUSRForType(type, context, usr)) return {};
    return usr;
}

auto file_char_range(const clang::CompilerInstance& compiler,
                     clang::CharSourceRange         range,
                     bool* non_contiguous = nullptr) -> clang::CharSourceRange;
auto target_triple(const clang::ASTContext& context) -> std::string;
auto module_name(const clang::Decl& declaration) -> llvm::StringRef;
auto declaration_location(const clang::Decl& declaration) -> clang::PresumedLoc;
auto exported_functions(const clang::ASTContext& context)
    -> llvm::SmallVector<const clang::FunctionDecl*>;
auto is_exported_tag(const clang::TagDecl& tag) -> bool;
auto is_field_aggregate(const clang::CXXRecordDecl& record) -> bool;
auto has_distinct_values(const clang::EnumDecl& enumeration) -> bool;
auto lexical_context(const clang::Decl& declaration) -> const clang::DeclContext*;
auto type_name(clang::QualType type, const clang::ASTContext& context) -> std::string;
auto type_id(clang::QualType type, const clang::ASTContext& context) -> std::string;

auto string_literal(clang::Preprocessor& pp, const clang::Token& token)
    -> std::optional<std::string>;
auto lex_attribute_arguments(llvm::function_ref<const clang::Token*()> next,
                             llvm::SmallVectorImpl<clang::Token>&      tokens) -> bool;
auto lex_attribute_arguments(clang::Preprocessor&                 pp,
                             clang::SourceLocation                name_end,
                             llvm::SmallVectorImpl<clang::Token>& tokens) -> bool;
auto lex_file(clang::Preprocessor& pp, clang::FileID file) -> llvm::SmallVector<clang::Token>;
// The parser helpers require ParseAST's original completion handler.
auto current_token(clang::Preprocessor& pp) -> const clang::Token*;
auto enter_tokens(clang::Preprocessor& pp, llvm::ArrayRef<clang::Token> tokens) -> void;
auto insert_before_current(clang::Preprocessor& pp, llvm::ArrayRef<clang::Token> tokens) -> bool;
auto insert_before(
    clang::Preprocessor&                                             pp,
    clang::SourceLocation                                            anchor,
    llvm::ArrayRef<clang::Token>                                     tokens,
    llvm::function_ref<clang::SourceLocation(clang::SourceLocation)> spelling = nullptr) -> bool;
auto insert_after(
    clang::Preprocessor&                                             pp,
    clang::SourceLocation                                            anchor,
    llvm::ArrayRef<clang::Token>                                     tokens,
    llvm::function_ref<clang::SourceLocation(clang::SourceLocation)> spelling = nullptr) -> bool;
} // namespace lito::plugin
