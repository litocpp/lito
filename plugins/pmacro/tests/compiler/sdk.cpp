#include <memory>
#include <string>

import lito.plugin;

namespace
{
class Mirror final : public clang::ParsedAttrInfo {
public:
    Mirror() {
        static constexpr Spelling spellings[] { { clang::ParsedAttr::AS_CXX11, "sdk::mirror" } };
        Spellings = spellings;
    }

    auto handleDeclAttribute(clang::Sema&             sema,
                             clang::Decl*             declaration,
                             const clang::ParsedAttr& attr) const -> AttrHandling override {
        const auto fail = [&](llvm::StringRef message) {
            lito::plugin::report_error(sema.getDiagnostics(), attr.getLoc(), message);
            return AttributeNotApplied;
        };
        auto&       pp       = sema.getPreprocessor();
        const auto* anchor   = lito::plugin::current_token(pp);
        const auto* function = declaration->getAsFunction();
        if (! anchor || ! anchor->is(clang::tok::semi) || ! function ||
            function->getNumParams() != 1 ||
            ! lito::plugin::lexical_context(*declaration)->isFileContext())
            return fail("expected a function declaration");

        auto type = lito::plugin::type_id(function->getParamDecl(0)->getType(), sema.Context);
        if (type.empty()) return fail("parameter type is unavailable");
        auto source = "using mirrored = " + type + ";";
        auto file   = sema.getSourceManager().createFileID(
            llvm::MemoryBuffer::getMemBufferCopy(source, "<mirror>"));
        auto tokens = lito::plugin::lex_file(pp, file);
        if (lito::plugin::insert_before(pp, function->getLocation(), tokens))
            return fail("unexpected match for a consumed token");
        if (! lito::plugin::insert_after(pp, anchor->getLocation(), tokens))
            return fail("failed to insert alias");
        return AttributeApplied;
    }
};
clang::ParsedAttrInfoRegistry::Add<Mirror> mirror("sdk_mirror", "mirror a parameter type");
} // namespace
