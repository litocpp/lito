module;

#include <clang/Lex/Lexer.h>
#include <clang/Lex/LiteralSupport.h>
#include <clang/Lex/Preprocessor.h>
#include <clang/Parse/Parser.h>
#include <clang/Parse/RAIIObjectsForParser.h>
#include <llvm/ADT/SmallVector.h>

#include <algorithm>
#include <memory>
#include <optional>
#include <string>

module lito.plugin;

namespace lito::plugin
{

auto string_literal(clang::Preprocessor& pp, const clang::Token& token)
    -> std::optional<std::string> {
    if (! token.is(clang::tok::string_literal)) return {};
    const clang::StringLiteralParser parser(llvm::ArrayRef<clang::Token>(&token, 1), pp);
    if (parser.hadError) return {};
    return parser.GetString().str();
}

auto lex_attribute_arguments(llvm::function_ref<const clang::Token*()> next,
                             llvm::SmallVectorImpl<clang::Token>&      tokens) -> bool {
    tokens.clear();
    const auto* first = next();
    if (! first || ! first->is(clang::tok::l_paren)) return true;
    llvm::SmallVector<clang::tok::TokenKind, 8> closing;
    for (auto* current = first; current; current = next()) {
        const auto& token = *current;
        switch (token.getKind()) {
        case clang::tok::l_paren: closing.push_back(clang::tok::r_paren); break;
        case clang::tok::l_square: closing.push_back(clang::tok::r_square); break;
        case clang::tok::l_brace: closing.push_back(clang::tok::r_brace); break;
        case clang::tok::r_paren:
        case clang::tok::r_square:
        case clang::tok::r_brace:
            if (closing.back() != token.getKind()) return false;
            closing.pop_back();
            break;
        case clang::tok::eof: return false;
        default: break;
        }
        tokens.push_back(token);
        if (closing.empty()) return true;
    }
    return false;
}

auto lex_attribute_arguments(clang::Preprocessor&                 pp,
                             clang::SourceLocation                name_end,
                             llvm::SmallVectorImpl<clang::Token>& tokens) -> bool {
    const auto&  manager  = pp.getSourceManager();
    const auto&  language = pp.getLangOpts();
    auto         location = name_end;
    clang::Token token;
    return lex_attribute_arguments(
        [&]() -> const clang::Token* {
            location = clang::Lexer::getLocForEndOfToken(location, 0, manager, language);
            if (location.isInvalid() ||
                clang::Lexer::getRawToken(location, token, manager, language, true))
                return nullptr;
            location = token.getLocation();
            return &token;
        },
        tokens);
}

auto lex_file(clang::Preprocessor& pp, clang::FileID file) -> llvm::SmallVector<clang::Token> {
    auto& manager = pp.getSourceManager();
    auto  buffer  = manager.getBufferOrNone(file);
    if (! buffer) return {};
    clang::Lexer                    lexer(file, *buffer, manager, pp.getLangOpts());
    llvm::SmallVector<clang::Token> tokens;
    bool                            directive = false;
    for (;;) {
        clang::Token token;
        lexer.LexFromRawLexer(token);
        if (token.is(clang::tok::eof)) break;
        if (token.isAtStartOfLine()) directive = token.is(clang::tok::hash);
        if (directive || token.is(clang::tok::comment)) continue;
        if (token.is(clang::tok::raw_identifier)) pp.LookUpIdentifierInfo(token);
        tokens.push_back(token);
    }
    return tokens;
}

namespace
{
// ParseAST installs its Parser as the completion handler only while parsing.
auto active_parser(clang::Preprocessor& pp) -> clang::Parser* {
    return static_cast<clang::Parser*>(pp.getCodeCompletionHandler());
}
} // namespace

auto current_token(clang::Preprocessor& pp) -> const clang::Token* {
    auto* parser = active_parser(pp);
    return parser ? &parser->getCurToken() : nullptr;
}

auto enter_tokens(clang::Preprocessor& pp, llvm::ArrayRef<clang::Token> tokens) -> void {
    if (tokens.empty()) return;
    auto owned = std::make_unique<clang::Token[]>(tokens.size());
    std::copy(tokens.begin(), tokens.end(), owned.get());
    pp.EnterTokenStream(std::move(owned), tokens.size(), true, true);
}

auto insert_before_current(clang::Preprocessor& pp, llvm::ArrayRef<clang::Token> tokens) -> bool {
    if (tokens.empty()) return true;
    auto* parser = active_parser(pp);
    if (! parser) return false;
    llvm::SmallVector<clang::Token> replay(tokens);
    replay.push_back(parser->getCurToken());
    enter_tokens(pp, replay);
    clang::ParenBraceBracketBalancer delimiters(*parser);
    parser->ConsumeAnyToken();
    return true;
}

namespace
{
auto insert_tokens(clang::Preprocessor&                                             pp,
                   clang::SourceLocation                                            anchor,
                   llvm::ArrayRef<clang::Token>                                     tokens,
                   bool                                                             after,
                   llvm::function_ref<clang::SourceLocation(clang::SourceLocation)> spelling)
    -> bool {
    if (tokens.empty()) return true;
    const auto* current = current_token(pp);
    if (! current || anchor.isInvalid()) return false;
    if (spelling) anchor = spelling(anchor);
    if (anchor.isInvalid()) return false;
    const auto matches = [&](const clang::Token& token) {
        auto loc = token.getLocation();
        return (spelling ? spelling(loc) : loc) == anchor;
    };
    if (matches(*current)) {
        if (! after) return insert_before_current(pp, tokens);
        enter_tokens(pp, tokens);
        return true;
    }
    llvm::SmallVector<clang::Token> replay;
    for (;;) {
        clang::Token token;
        pp.Lex(token);
        if (token.is(clang::tok::eof)) {
            // A failed lookup must leave the original parser input intact.
            replay.push_back(token);
            enter_tokens(pp, replay);
            return false;
        }
        if (matches(token)) {
            if (after) replay.push_back(token);
            replay.append(tokens.begin(), tokens.end());
            if (! after) replay.push_back(token);
            enter_tokens(pp, replay);
            return true;
        }
        replay.push_back(token);
    }
}
} // namespace

auto insert_before(clang::Preprocessor&                                             pp,
                   clang::SourceLocation                                            anchor,
                   llvm::ArrayRef<clang::Token>                                     tokens,
                   llvm::function_ref<clang::SourceLocation(clang::SourceLocation)> spelling)
    -> bool {
    return insert_tokens(pp, anchor, tokens, false, spelling);
}

auto insert_after(clang::Preprocessor&                                             pp,
                  clang::SourceLocation                                            anchor,
                  llvm::ArrayRef<clang::Token>                                     tokens,
                  llvm::function_ref<clang::SourceLocation(clang::SourceLocation)> spelling)
    -> bool {
    return insert_tokens(pp, anchor, tokens, true, spelling);
}
} // namespace lito::plugin
