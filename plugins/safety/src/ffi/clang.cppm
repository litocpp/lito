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
#include <clang/Basic/DiagnosticFrontend.h>
#include <clang/Basic/FileManager.h>
#include <clang/Basic/Module.h>
#include <clang/Basic/SourceLocation.h>
#include <clang/Basic/SourceManager.h>
#include <clang/Basic/TokenKinds.h>
#include <clang/Frontend/CompilerInstance.h>
#include <clang/Frontend/FrontendPluginRegistry.h>
#include <clang/Index/USRGeneration.h>
#include <clang/Lex/Lexer.h>
#include <clang/Lex/Token.h>
#include <clang/Sema/ParsedAttr.h>
#include <clang/Sema/Sema.h>

#include <llvm/ADT/APSInt.h>
#include <llvm/ADT/ArrayRef.h>
#include <llvm/ADT/STLFunctionalExtras.h>
#include <llvm/ADT/SmallBitVector.h>
#include <llvm/ADT/SmallString.h>
#include <llvm/ADT/SmallVector.h>
#include <llvm/ADT/StringRef.h>
#include <llvm/ADT/Twine.h>
#include <llvm/Support/Casting.h>
#include <llvm/Support/Error.h>
#include <llvm/Support/JSON.h>
#include <llvm/Support/MemoryBuffer.h>
#include <llvm/Support/raw_ostream.h>

export module safety.ffi.clang;

namespace clang
{
export using clang::ASTConsumer;
export using clang::ASTContext;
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
export using clang::BO_Assign;
export using clang::BO_Comma;
export using clang::BO_PtrMemD;
export using clang::BO_PtrMemI;
export using clang::BO_Sub;
export using clang::BO_SubAssign;
export using clang::BinaryOperator;
export using clang::BuiltinBitCastExpr;
export using clang::BuiltinType;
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
export using clang::CK_IntegralToPointer;
export using clang::CK_LValueBitCast;
export using clang::CK_LValueToRValue;
export using clang::CK_NoOp;
export using clang::CK_NullToPointer;
export using clang::CK_PointerToIntegral;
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
export using clang::ChooseExpr;
export using clang::ConstantExpr;
export using clang::ClassTemplateSpecializationDecl;
export using clang::CompilerInstance;
export using clang::CompoundAssignOperator;
export using clang::CompoundStmt;
export using clang::ConstEvaluatedExprVisitor;
export using clang::ConditionalOperator;
export using clang::CoreturnStmt;
export using clang::CoroutineBodyStmt;
export using clang::CoroutineSuspendExpr;
export using clang::Decl;
export using clang::DeclRefExpr;
export using clang::DeclStmt;
export using clang::DiagnosticsEngine;
export using clang::EnumType;
export using clang::ExplicitCastExpr;
export using clang::Expr;
export using clang::ExprWithCleanups;
export using clang::FieldDecl;
export using clang::FrontendPluginRegistry;
export using clang::FunctionDecl;
export using clang::FunctionProtoType;
export using clang::GenericSelectionExpr;
export using clang::IfStmt;
export using clang::ImplicitCastExpr;
export using clang::InitListExpr;
export using clang::LambdaExpr;
export using clang::LCK_ByRef;
export using clang::LCK_This;
export using clang::Lexer;
export using clang::LifetimeBoundAttr;
export using clang::LifetimeCaptureByAttr;
export using clang::MaterializeTemporaryExpr;
export using clang::MemberExpr;
export using clang::NamespaceDecl;
export using clang::NoEscapeAttr;
export using clang::NoUniqueAddressAttr;
export using clang::OO_Arrow;
export using clang::OO_Call;
export using clang::OO_Equal;
export using clang::OO_Star;
export using clang::ObjCMessageExpr;
export using clang::ParmVarDecl;
export using clang::ParsedAttr;
export using clang::ParsedAttrInfo;
export using clang::ParsedAttrInfoRegistry;
export using clang::PluginASTAction;
export using clang::QualType;
export using clang::RQ_RValue;
export using clang::RecursiveASTVisitor;
export using clang::RequiresExpr;
export using clang::ReturnStmt;
export using clang::SD_Automatic;
export using clang::SD_FullExpression;
export using clang::Sema;
export using clang::SourceLocation;
export using clang::SourceManager;
export using clang::Stmt;
export using clang::StringLiteral;
export using clang::StringLiteralKind;
export using clang::TagType;
export using clang::TemplateArgument;
export using clang::Token;
export using clang::TypeLoc;
export using clang::UO_AddrOf;
export using clang::UO_Deref;
export using clang::UO_LNot;
export using clang::UnaryExprOrTypeTraitExpr;
export using clang::UnaryOperator;
export using clang::ValueDecl;
export using clang::VarDecl;
export using clang::operator==;
} // namespace clang

namespace clang::diag
{
export using clang::diag::err_fe_backend_plugin;
} // namespace clang::diag

namespace clang::index
{
export using clang::index::generateUSRForDecl;
export using clang::index::generateUSRForType;
} // namespace clang::index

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
export using clang::tok::comma;
export using clang::tok::comment;
export using clang::tok::equal;
export using clang::tok::l_paren;
export using clang::tok::r_paren;
export using clang::tok::raw_identifier;
} // namespace clang::tok

namespace llvm
{
export using llvm::APSInt;
export using llvm::ArrayRef;
export using llvm::MemoryBuffer;
export using llvm::SmallBitVector;
export using llvm::SmallString;
export using llvm::SmallVector;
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
export using llvm::is_contained;
export using llvm::isa;
export using llvm::isa_and_nonnull;
export using llvm::none_of;
export using llvm::operator+;
export using llvm::operator==;
export using llvm::raw_fd_ostream;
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
