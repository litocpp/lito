#pragma once

auto interpolation_end(llvm::StringRef           expression,
                       clang::SourceLocation     location,
                       const clang::LangOptions& language) -> std::optional<std::size_t> {
    const auto*                        start = expression.data();
    clang::Lexer                       lexer(location, language, start, start, expression.end());
    std::vector<clang::tok::TokenKind> groups;
    bool                               has_expression = false;
    for (;;) {
        clang::Token token;
        lexer.LexFromRawLexer(token);
        switch (token.getKind()) {
        case clang::tok::l_paren: groups.push_back(clang::tok::r_paren); break;
        case clang::tok::l_square: groups.push_back(clang::tok::r_square); break;
        case clang::tok::l_brace: groups.push_back(clang::tok::r_brace); break;
        case clang::tok::r_brace:
            if (groups.empty()) {
                if (! has_expression) return {};
                return lexer.getBufferLocation() - start - token.getLength();
            }
            [[fallthrough]];
        case clang::tok::r_paren:
        case clang::tok::r_square:
            if (groups.empty() || groups.back() != token.getKind()) return {};
            groups.pop_back();
            break;
        case clang::tok::hash:
        case clang::tok::hashhash:
        case clang::tok::unknown:
        case clang::tok::eof: return {};
        default: break;
        }
        has_expression = true;
    }
}

auto append_format_character(std::string& output, unsigned char ch) -> void {
    if (ch == '"' || ch == '\\') output.push_back('\\');
    if (ch == '{' || ch == '}') output.push_back(static_cast<char>(ch));
    if (ch < 0x20 || ch == 0x7f) {
        output.push_back('\\');
        output.push_back(static_cast<char>('0' + (ch >> 6)));
        output.push_back(static_cast<char>('0' + ((ch >> 3) & 7)));
        output.push_back(static_cast<char>('0' + (ch & 7)));
    } else {
        output.push_back(static_cast<char>(ch));
    }
}

auto interpolate(const clang::Token& literal, clang::CompilerInstance& compiler)
    -> std::optional<std::string> {
    const auto&                language = compiler.getLangOpts();
    clang::StringLiteralParser parsed(
        llvm::ArrayRef(literal), compiler.getSourceManager(), language, compiler.getTarget());
    if (parsed.hadError || ! parsed.isOrdinary() || ! parsed.getUDSuffix().empty()) return {};
    // The raw lexer over a hole requires a NUL-terminated buffer.
    const auto  text   = parsed.GetString().str();
    auto        rest   = llvm::StringRef(text);
    std::string format = "\"";
    std::string arguments;
    while (! rest.empty()) {
        if (rest.consume_front("$${")) {
            format += "${{";
        } else if (rest.consume_front("${")) {
            const auto end = interpolation_end(rest, literal.getLocation(), language);
            if (! end) return {};
            format += "{}";
            arguments += ", (";
            arguments.append(rest.data(), *end);
            arguments += ')';
            rest = rest.drop_front(*end + 1);
        } else {
            append_format_character(format, rest.front());
            rest = rest.drop_front();
        }
    }
    format += '"';
    format += arguments;
    return format;
}

auto expand_interpolations(clang::CompilerInstance& compiler) -> void {
    const auto& inputs = compiler.getFrontendOpts().Inputs;
    if (! compiler.getLangOpts().CPlusPlus || inputs.empty() ||
        inputs.front().getKind().isPreprocessed())
        return;
    auto&      manager = compiler.getSourceManager();
    const auto file    = manager.getMainFileID();
    const auto buffer  = manager.getBufferOrNone(file);
    if (! buffer) return;
    const auto source = buffer->getBuffer();
    if (! source.contains('[') || ! source.contains("pmacro") || ! source.contains("::")) return;
    clang::Lexer              lexer(file, *buffer, manager, compiler.getLangOpts());
    std::vector<clang::Token> tokens;
    bool                      directive = false;
    for (;;) {
        clang::Token token;
        lexer.LexFromRawLexer(token);
        if (token.is(clang::tok::eof)) break;
        if (token.isAtStartOfLine()) {
            directive = token.is(clang::tok::hash);
            if (directive) tokens.push_back(token);
        }
        if (! directive) tokens.push_back(token);
    }
    const auto named = [](const clang::Token& token, llvm::StringRef name) {
        return token.is(clang::tok::raw_identifier) && token.getRawIdentifier() == name;
    };
    const auto position = [&](const clang::Token& token) {
        return manager.getFileOffset(token.getLocation());
    };
    std::string output;
    std::size_t copied = 0;
    for (std::size_t index = 1; index + 10 < tokens.size(); ++index) {
        const auto* at = tokens.data() + index;
        if (! at[-1].isOneOf(clang::tok::l_paren, clang::tok::comma) ||
            ! at[0].is(clang::tok::l_square) || ! at[1].is(clang::tok::l_square) ||
            ! named(at[2], "pmacro") || ! at[3].is(clang::tok::coloncolon) || ! named(at[4], "f") ||
            ! at[5].is(clang::tok::l_paren) || ! at[6].is(clang::tok::string_literal) ||
            ! at[7].is(clang::tok::r_paren) || ! at[8].is(clang::tok::r_square) ||
            ! at[9].is(clang::tok::r_square) ||
            ! at[10].isOneOf(clang::tok::r_paren, clang::tok::comma))
            continue;
        auto expansion = interpolate(at[6], compiler);
        if (! expansion) continue;
        const auto begin          = position(at[0]);
        const auto end            = position(at[9]) + at[9].getLength();
        const auto original       = source.slice(begin, end);
        const auto lines          = original.count('\n');
        const auto expanded_lines = llvm::StringRef(*expansion).count('\n');
        if (expanded_lines > lines) continue;
        output += source.slice(copied, begin);
        output += *expansion;
        output.append(lines - expanded_lines, '\n');
        if (lines == 0 && original.size() > expansion->size())
            output.append(original.size() - expansion->size(), ' ');
        copied = end;
        index += 9;
    }
    if (copied == 0) return;
    output += source.drop_front(copied);

    auto replacement = llvm::MemoryBuffer::getMemBufferCopy(output, buffer->getBufferIdentifier());
    const auto kind  = manager.getFileCharacteristic(manager.getLocForStartOfFile(file));
    if (auto entry = manager.getFileEntryRefForID(file)) {
        manager.overrideFileContents(*entry, std::move(replacement));
        manager.setMainFileID(manager.createFileID(*entry, {}, kind));
    } else {
        manager.setMainFileID(manager.createFileID(std::move(replacement), kind));
    }
}
