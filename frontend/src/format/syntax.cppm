export module lito.frontend.format:syntax;

import rstd;
import lito.frontend.lexical;
export import :model;

using namespace rstd::prelude;
using namespace rstd::literals;

export namespace lito::frontend::format
{

class FormatSink {
    FormatSyntax syntax_;

public:
    explicit FormatSink(lexical::SharedSourceSnapshot snapshot)
        : syntax_ { .snapshot = rstd::move(snapshot) } {}

    auto push_token(const lexical::SourceFile& source,
                    lexical::TokenKind         kind,
                    usize                      offset,
                    usize                      length,
                    lexical::SourceLocation,
                    bool start_of_line,
                    bool) -> void {
        if (kind == lexical::TokenKind::Newline) return;
        auto end   = offset + length;
        auto bytes = source.contents();
        if (offset == usize {} && end >= usize(3) && bytes[usize {}] == u8(0xef) &&
            bytes[usize(1)] == u8(0xbb) && bytes[usize(2)] == u8(0xbf))
            offset = usize(3);
        if (offset != end)
            syntax_.tokens.push(FormatToken {
                .source = { .begin         = offset,
                            .end           = end,
                            .kind          = kind,
                            .start_of_line = start_of_line },
            });
    }

    auto push_comment(const lexical::SourceFile&,
                      lexical::CommentKind,
                      lexical::CommentStyle style,
                      usize                 begin,
                      usize                 end,
                      lexical::SourceLocation,
                      lexical::SourceLocation,
                      bool start_of_line) -> void {
        syntax_.tokens.push(FormatToken {
            .source = {
                .begin = begin,
                .end = end,
                .kind = lexical::TokenKind::Punctuation,
                .comment = true,
                .line_comment = style == lexical::CommentStyle::Line,
                .start_of_line = start_of_line,
            },
        });
    }

    auto finish() -> FormatSyntax { return rstd::move(syntax_); }
};

auto whitespace(u8 value) -> bool {
    return value == u8(' ') || value == u8('\t') || value == u8('\r') || value == u8('\n') ||
           value == u8('\v') || value == u8('\f');
}

struct DirectiveReader {
    const FormatSyntax& syntax;

    auto kind(usize index) const -> lexical::TokenKind { return syntax.tokens[index].source.kind; }
    auto text(usize index) const -> lexical::TokenText {
        return lexical::TokenText::borrowed(syntax.text(index));
    }
    auto comment(usize index) const -> bool { return syntax.tokens[index].source.comment; }
    auto start_of_line(usize index) const -> bool {
        const auto& source = syntax.tokens[index].source;
        if (source.start_of_line) return true;
        auto bytes = syntax.bytes();
        for (auto offset = syntax.line_begin(source.begin); offset < source.begin; ++offset) {
            if (offset == usize {} && source.begin >= usize(3) && bytes[offset] == u8(0xef) &&
                bytes[usize(1)] == u8(0xbb) && bytes[usize(2)] == u8(0xbf)) {
                offset = usize(2);
                continue;
            }
            if (! whitespace(bytes[offset])) return false;
        }
        return true;
    }
};

auto normalize_ranges(Vec<TextRange>& ranges) -> void {
    rstd::slice_::sort_unstable_by(ranges.as_mut_slice().as_mut_ref(),
                                   [](const TextRange& a, const TextRange& b) {
                                       return a.begin < b.begin;
                                   });
    auto merged = Vec<TextRange>::make();
    for (const auto& range : ranges) {
        if (! merged.is_empty() && range.begin <= merged[merged.len() - usize(1)].end) {
            auto& previous = merged[merged.len() - usize(1)];
            if (range.end > previous.end) previous.end = range.end;
        } else
            merged.push(TextRange { range.begin, range.end });
    }
    ranges = rstd::move(merged);
}

auto marker(ref<str> text, ref<str> name, bool on) -> bool {
    auto length = text.len();
    while (length != usize {}) {
        auto value = text.as_bytes()[length - usize(1)];
        if (value != u8(' ') && value != u8('\t') && value != u8('\v') && value != u8('\f')) break;
        --length;
    }
    text       = text.get(usize {}, length).unwrap();
    auto line  = rstd::format("// {} {}", name, on ? "on"_str : "off"_str);
    auto block = rstd::format("/* {} {} */", name, on ? "on"_str : "off"_str);
    return text == block.as_str() || text == line.as_str() ||
           text.starts_with(rstd::format("{}:", line).as_str());
}

auto collect_protection(FormatSyntax& syntax) -> void {
    auto     reader      = DirectiveReader { syntax };
    auto     disabled    = Option<usize> {};
    auto     conditional = Option<usize> {};
    unsigned conditional_depth {};
    for (auto index = usize {}; index < syntax.tokens.len(); ++index) {
        const auto& token = syntax.tokens[index];
        auto        text  = syntax.text(index);
        if (token.source.comment) {
            auto off =
                marker(text, "clang-format"_str, false) || marker(text, "lito-format"_str, false);
            auto on =
                marker(text, "clang-format"_str, true) || marker(text, "lito-format"_str, true);
            if (off && disabled.is_none()) disabled = Some(syntax.line_begin(token.source.begin));
            if (on && disabled.is_some()) {
                syntax.protected_ranges.push({ *disabled, syntax.line_end(token.source.end) });
                syntax.locked_ranges.push({ *disabled, syntax.line_end(token.source.end) });
                disabled = None();
            }
            continue;
        }
        if (text != "#"_str && text != "%:"_str) continue;
        if (! reader.start_of_line(index)) continue;
        auto begin     = syntax.line_begin(token.source.begin);
        auto end       = lexical::continued_line_end(syntax.bytes(), token.source.end);
        auto token_end = index + usize(1);
        while (token_end < syntax.tokens.len() && syntax.tokens[token_end].source.begin < end)
            ++token_end;
        auto head = lexical::recognize_directive_head(
            reader, index, token_end, lexical::DirectiveMarkerPolicy::HashAndDigraph);
        if (head.is_none()) continue;
        syntax.directives.push(FormatDirective { .begin         = begin,
                                                 .end           = end,
                                                 .kind          = head->kind,
                                                 .marker_index  = index,
                                                 .keyword_index = head->keyword_index,
                                                 .name_index    = head->name_index });
        syntax.protected_ranges.push({ begin, end });
        if (head->kind == lexical::DirectiveKind::If ||
            head->kind == lexical::DirectiveKind::Ifdef ||
            head->kind == lexical::DirectiveKind::Ifndef) {
            if (conditional_depth++ == 0) conditional = Some(begin);
        } else if (head->kind == lexical::DirectiveKind::Endif) {
            if (conditional_depth == 0) {
                syntax.preserve_all = true;
                continue;
            }
            if (--conditional_depth == 0) {
                syntax.protected_ranges.push({ *conditional, end });
                syntax.locked_ranges.push({ *conditional, end });
                conditional = None();
            }
        } else if (head->kind == lexical::DirectiveKind::Define && head->name_index != usize::MAX) {
            syntax.macros.push(String::make(syntax.text(head->name_index)));
        }
    }
    if (disabled.is_some()) {
        syntax.protected_ranges.push({ *disabled, syntax.bytes().len() });
        syntax.locked_ranges.push({ *disabled, syntax.bytes().len() });
    }
    if (conditional.is_some()) syntax.preserve_all = true;
    for (auto index = usize {}; index + usize(1) < syntax.bytes().len(); ++index) {
        if (lexical::escaped_newline_length(syntax.bytes(), index) == usize {}) continue;
        auto begin = syntax.line_begin(index);
        auto end   = syntax.line_end(syntax.line_end(index));
        syntax.protected_ranges.push({ begin, end });
    }
    normalize_ranges(syntax.protected_ranges);
}

auto merge_whitespace_sensitive_macros(FormatSyntax& syntax, slice<String> names) -> void {
    if (names.is_empty()) return;
    auto write         = usize {};
    auto directive     = usize {};
    auto directive_end = usize {};
    for (auto read = usize {}; read < syntax.tokens.len(); ++read) {
        auto token = syntax.tokens[read];
        // Directives retain their tokens, but earlier merged calls shift their indices.
        if (directive < syntax.directives.len() &&
            syntax.directives[directive].marker_index == read) {
            auto& entry   = syntax.directives[directive++];
            auto  shift   = read - write;
            directive_end = entry.end;
            entry.marker_index -= shift;
            if (entry.keyword_index != usize::MAX) entry.keyword_index -= shift;
            if (entry.name_index != usize::MAX) entry.name_index -= shift;
        }
        auto limit = directive < syntax.directives.len() ? syntax.directives[directive].begin
                                                         : syntax.bytes().len();
        auto open  = read + usize(1);
        if (token.source.begin >= directive_end && ! token.source.comment &&
            token.source.kind == lexical::TokenKind::Identifier && syntax.is(open, "("_str) &&
            syntax.tokens[open].source.end <= limit) {
            for (const auto& name : names) {
                if (name != syntax.text(read)) continue;
                auto depth = usize(1);
                for (auto end = open + usize(1);
                     end < syntax.tokens.len() && syntax.tokens[end].source.end <= limit;
                     ++end) {
                    if (syntax.is(end, "("_str)) ++depth;
                    if (! syntax.is(end, ")"_str) || --depth != usize {}) continue;
                    token.source.end                        = syntax.tokens[end].source.end;
                    token.source.whitespace_sensitive_macro = true;
                    read                                    = end;
                    break;
                }
                break;
            }
        }
        syntax.tokens[write++] = token;
    }
    syntax.tokens.truncate(write);
}

auto opening(ref<str> text) -> bool {
    return text == "("_str || text == "["_str || text == "{"_str;
}
auto closing(ref<str> text) -> bool {
    return text == ")"_str || text == "]"_str || text == "}"_str;
}
auto corresponding(ref<str> left, ref<str> right) -> bool {
    return (left == "("_str && right == ")"_str) || (left == "["_str && right == "]"_str) ||
           (left == "{"_str && right == "}"_str);
}

auto overloadable_symbol(ref<str> text) -> bool {
    return text == "+"_str || text == "-"_str || text == "*"_str || text == "/"_str ||
           text == "%"_str || text == "^"_str || text == "&"_str || text == "|"_str ||
           text == "~"_str || text == "!"_str || text == "="_str || text == "<"_str ||
           text == ">"_str || text == "+="_str || text == "-="_str || text == "*="_str ||
           text == "/="_str || text == "%="_str || text == "^="_str || text == "&="_str ||
           text == "|="_str || text == "<<"_str || text == ">>"_str || text == "<<="_str ||
           text == ">>="_str || text == "=="_str || text == "!="_str || text == "<="_str ||
           text == ">="_str || text == "<=>"_str || text == "&&"_str || text == "||"_str ||
           text == "++"_str || text == "--"_str || text == ","_str || text == "->*"_str ||
           text == "->"_str;
}

auto annotate_operator_names(FormatSyntax& syntax) -> void {
    for (auto index = usize {}; index < syntax.tokens.len(); ++index) {
        if (! syntax.is(index, "operator"_str)) continue;
        auto name = syntax.next_token(index);
        if (name == syntax.tokens.len()) break;
        auto text = syntax.text(name);
        auto end  = name;
        if (text == "\"\""_str) {
            end = syntax.next_token(name);
            if (end >= syntax.tokens.len() ||
                syntax.tokens[end].source.kind != lexical::TokenKind::Identifier)
                continue;
        } else if (text == "new"_str || text == "delete"_str) {
            auto open  = syntax.next_token(name);
            auto close = syntax.next_token(open);
            if (syntax.is(open, "["_str) && syntax.is(close, "]"_str)) end = close;
        } else if (text == "("_str || text == "["_str) {
            end = syntax.next_token(name);
            if (end == syntax.tokens.len() || ! corresponding(text, syntax.text(end))) continue;
        } else if (! overloadable_symbol(text) && text != "co_await"_str && text != "and"_str &&
                   text != "and_eq"_str && text != "bitand"_str && text != "bitor"_str &&
                   text != "compl"_str && text != "not"_str && text != "not_eq"_str &&
                   text != "or"_str && text != "or_eq"_str && text != "xor"_str &&
                   text != "xor_eq"_str) {
            continue;
        }
        if (syntax.overlaps(syntax.tokens[index].source.begin, syntax.tokens[end].source.end))
            continue;
        for (auto suffix = name; suffix <= end; ++suffix)
            if (! syntax.tokens[suffix].source.comment)
                syntax.tokens[suffix].syntax.operator_name = true;
        index = end;
    }
}

auto inline_protected_template(const FormatSyntax& syntax, usize index, usize limit) -> bool;

auto add_group(FormatSyntax& syntax, GroupKind kind, usize open, usize close) -> usize {
    auto group = FormatGroup {
        .kind = kind, .open = open, .close = close, .scope_id = syntax.tokens[open].syntax.scope_id
    };
    auto begin = open + usize(1);
    for (auto index = begin; index < close; ++index) {
        const auto& token = syntax.tokens[index];
        if (token.source.comment || (syntax.overlaps(token.source.begin, token.source.end) &&
                                     ! inline_protected_template(syntax, index, close)))
            group.safe = false;
        if (kind == GroupKind::ConstructorInitializers && syntax.directive(token.source.begin))
            group.has_directives = true;
        if (token.source.comment || token.syntax.operator_name) continue;
        if (syntax.is(index, ","_str)) {
            if (begin < index) group.items.push({ begin, index });
            group.separators.push(usize(index));
            begin = index + usize(1);
        } else if (token.syntax.pair != usize::MAX && token.syntax.pair > index)
            index = token.syntax.pair;
    }
    if (begin < close) group.items.push({ begin, close });
    auto result = syntax.groups.len();
    syntax.groups.push(rstd::move(group));
    syntax.tokens[open].syntax.group_id = result;
    return result;
}

auto builtin_type(ref<str> text) -> bool;

auto named_cast_keyword(ref<str> text) -> bool {
    return text == "static_cast"_str || text == "reinterpret_cast"_str ||
           text == "dynamic_cast"_str || text == "const_cast"_str;
}

auto simple_atom(const FormatSyntax& syntax, usize index) -> bool {
    if (index >= syntax.tokens.len()) return false;
    auto kind = syntax.tokens[index].source.kind;
    return kind == lexical::TokenKind::Identifier || kind == lexical::TokenKind::PpNumber ||
           kind == lexical::TokenKind::StringLiteral ||
           kind == lexical::TokenKind::CharacterLiteral;
}

auto comparison_chain(const FormatSyntax& syntax, usize open, usize close, usize condition_end)
    -> bool {
    auto first   = syntax.next_token(open);
    auto logical = syntax.next_token(first);
    auto second  = syntax.next_token(logical);
    auto end     = syntax.next_token(second);
    auto right   = syntax.next_token(close);
    if (! simple_atom(syntax, syntax.previous_token(open)) || ! simple_atom(syntax, first) ||
        (! syntax.is(logical, "&&"_str) && ! syntax.is(logical, "||"_str)) ||
        ! simple_atom(syntax, second) || end != close || ! simple_atom(syntax, right))
        return false;
    auto tail = syntax.next_token(right);
    return tail == condition_end || syntax.is(tail, "&&"_str) || syntax.is(tail, "||"_str);
}

auto objc_message_selector(const FormatSyntax& syntax, usize open, usize close) -> usize {
    auto receiver = syntax.next_token(open);
    if (receiver >= close) return usize::MAX;
    auto receiver_end = receiver;
    if (syntax.is(receiver, "["_str) || syntax.is(receiver, "("_str))
        receiver_end = syntax.tokens[receiver].syntax.pair;
    else if (syntax.tokens[receiver].source.kind != lexical::TokenKind::Identifier)
        return usize::MAX;
    if (receiver_end >= close) return usize::MAX;
    auto selector = syntax.next_token(receiver_end);
    if (selector >= close || syntax.tokens[selector].source.kind != lexical::TokenKind::Identifier)
        return usize::MAX;
    auto after = syntax.next_token(selector);
    return after == close || syntax.is(after, ":"_str) ? selector : usize::MAX;
}

auto known_simple_type(const FormatSyntax& syntax, ref<str> name) -> bool {
    for (auto type : syntax.simple_types)
        if (type == name) return true;
    return false;
}

auto record_simple_type(FormatSyntax& syntax, usize index) -> void {
    auto spelling = syntax.text(index);
    if (! known_simple_type(syntax, spelling)) syntax.simple_types.push(ref<str>(spelling));
}

auto annotate_delimiters(FormatSyntax& syntax, bool objective_c) -> void {
    Vec<usize> conditions;
    for (auto index = usize {}; index < syntax.tokens.len(); ++index) {
        while (! conditions.is_empty() && conditions[conditions.len() - usize(1)] < index)
            (void)conditions.pop();
        auto& token = syntax.tokens[index];
        if (token.source.comment || token.syntax.operator_name ||
            syntax.overlaps(token.source.begin, token.source.end))
            continue;
        auto previous = syntax.previous_token(index);
        if (syntax.is(index, "("_str) && token.syntax.pair != usize::MAX) {
            auto keyword = previous;
            if (syntax.is(keyword, "constexpr"_str)) keyword = syntax.previous_token(keyword);
            if (syntax.is(keyword, "if"_str) || syntax.is(keyword, "for"_str) ||
                syntax.is(keyword, "while"_str) || syntax.is(keyword, "switch"_str))
                conditions.push(usize(token.syntax.pair));
        }
        if (syntax.is(index, "["_str) && token.syntax.pair != usize::MAX) {
            auto close = token.syntax.pair;
            if (syntax.is(index + usize(1), "["_str) &&
                syntax.tokens[index + usize(1)].syntax.pair + usize(1) == close) {
                token.syntax.square_role                           = SquareRole::Attribute;
                syntax.tokens[index + usize(1)].syntax.square_role = SquareRole::Attribute;
                syntax.tokens[close].syntax.square_role            = SquareRole::Attribute;
                syntax.tokens[close].syntax.attribute_end          = true;
                if (syntax.is(previous, "class"_str) || syntax.is(previous, "struct"_str) ||
                    syntax.is(previous, "union"_str) || syntax.is(previous, "enum"_str) ||
                    (previous < index && syntax.tokens[previous].syntax.attribute_placement ==
                                             AttributePlacement::Record))
                    syntax.tokens[close].syntax.attribute_placement = AttributePlacement::Record;
                (void)add_group(syntax, GroupKind::Attribute, index, close);
                index = close;
                continue;
            }
            auto selector = objective_c ? objc_message_selector(syntax, index, close) : usize::MAX;
            if (selector < close) {
                token.syntax.square_role                           = SquareRole::ObjCMessage;
                syntax.tokens[close].syntax.square_role            = SquareRole::ObjCMessage;
                syntax.tokens[selector].syntax.objc_selector_start = true;
                continue;
            }
            auto after      = syntax.next_token(close);
            auto expression = previous == usize::MAX || syntax.is(previous, "="_str) ||
                              syntax.is(previous, "("_str) || syntax.is(previous, ","_str) ||
                              syntax.is(previous, "return"_str) || syntax.is(previous, "{"_str) ||
                              syntax.is(previous, "+"_str) || syntax.is(previous, "-"_str);
            auto capture = expression && (syntax.is(after, "("_str) || syntax.is(after, "{"_str) ||
                                          syntax.is(after, "mutable"_str) ||
                                          syntax.is(after, "->"_str) || syntax.is(after, "<"_str));
            auto binding = previous;
            while (binding != usize::MAX &&
                   (syntax.is(binding, "&"_str) || syntax.is(binding, "&&"_str) ||
                    syntax.is(binding, "const"_str) || syntax.is(binding, "volatile"_str)))
                binding = syntax.previous_token(binding);
            token.syntax.square_role = capture                          ? SquareRole::Capture
                                       : syntax.is(binding, "auto"_str) ? SquareRole::Binding
                                                                        : SquareRole::Subscript;
            token.syntax.square_chain_first =
                token.syntax.square_role == SquareRole::Subscript &&
                (! syntax.is(previous, "]"_str) ||
                 syntax.tokens[previous].syntax.square_role != SquareRole::Subscript);
            syntax.tokens[close].syntax.square_role = token.syntax.square_role;
            if (capture) (void)add_group(syntax, GroupKind::LambdaCapture, index, close);
        }
        if (! syntax.is(index, "<"_str) || previous == usize::MAX) continue;
        auto declaration = syntax.is(previous, "template"_str);
        auto candidate   = declaration ||
                           syntax.tokens[previous].source.kind == lexical::TokenKind::Identifier ||
                           syntax.is(previous, "]"_str);
        if (! candidate) continue;
        Vec<usize>                     opens;
        Vec<rstd::tuple<usize, usize>> pairs;
        opens.push(usize(index));
        auto end = usize::MAX;
        bool expression {};
        for (auto scan = index + usize(1); scan < syntax.tokens.len(); ++scan) {
            if (syntax.tokens[scan].source.comment || syntax.tokens[scan].syntax.operator_name)
                continue;
            if (syntax.is(scan, ";"_str) || syntax.is(scan, "{"_str) || syntax.is(scan, "}"_str))
                break;
            if (syntax.is(scan, "||"_str) || syntax.is(scan, "&&"_str) ||
                syntax.is(scan, "=="_str) || syntax.is(scan, "!="_str) || syntax.is(scan, "?"_str))
                expression = true;
            if ((syntax.is(scan, "("_str) || syntax.is(scan, "["_str)) &&
                syntax.tokens[scan].syntax.pair > scan &&
                syntax.tokens[scan].syntax.pair != usize::MAX) {
                scan = syntax.tokens[scan].syntax.pair;
                continue;
            }
            if (syntax.is(scan, "<"_str)) opens.push(usize(scan));
            if (syntax.is(scan, ">"_str) || syntax.is(scan, ">>"_str)) {
                auto count = syntax.is(scan, ">>"_str) ? 2u : 1u;
                while (count-- != 0 && ! opens.is_empty())
                    pairs.push({ opens.pop().unwrap(), usize(scan) });
                if (opens.is_empty()) {
                    end = scan;
                    break;
                }
            }
        }
        if (end == usize::MAX) continue;
        auto name          = syntax.text(previous);
        auto named_cast    = named_cast_keyword(name);
        auto type_argument = named_cast;
        for (auto scan = index + usize(1); scan < end; ++scan)
            if (syntax.is(scan, "class"_str) || syntax.is(scan, "typename"_str) ||
                syntax.is(scan, "auto"_str) || builtin_type(syntax.text(scan)))
                type_argument = true;
        if (! declaration && ! type_argument && expression && ! conditions.is_empty() &&
            end < conditions[conditions.len() - usize(1)] &&
            comparison_chain(syntax, index, end, conditions[conditions.len() - usize(1)])) {
            token.syntax.operator_role              = OperatorRole::Binary;
            syntax.tokens[end].syntax.operator_role = OperatorRole::Binary;
            continue;
        }
        if (expression || (! declaration && ! type_argument)) {
            auto simple = ! expression;
            for (auto scan = index + usize(1); simple && scan < end; ++scan) {
                const auto& part = syntax.tokens[scan];
                if ((syntax.is(scan, "("_str) || syntax.is(scan, "["_str)) &&
                    part.syntax.pair > scan && part.syntax.pair < end) {
                    scan = part.syntax.pair;
                    continue;
                }
                if (part.source.comment ||
                    (part.source.kind != lexical::TokenKind::Identifier &&
                     part.source.kind != lexical::TokenKind::PpNumber &&
                     ! syntax.is(scan, ","_str) && ! syntax.is(scan, "::"_str) &&
                     ! syntax.is(scan, "*"_str) && ! syntax.is(scan, "&"_str) &&
                     ! syntax.is(scan, "<"_str) && ! syntax.is(scan, ">"_str) &&
                     ! syntax.is(scan, ">>"_str) && ! syntax.is(scan, "..."_str)))
                    simple = false;
            }
            if (simple) {
                for (const auto& pair : pairs) {
                    auto open = pair.template get<0>(), close = pair.template get<1>();
                    syntax.tokens[open].syntax.ambiguous_angle = true;
                    syntax.tokens[open].syntax.pair            = close;
                }
                syntax.tokens[end].syntax.opaque_template_open = index;
            }
            syntax.protected_ranges.push({ token.source.begin, syntax.tokens[end].source.end });
            index = end;
            continue;
        }
        for (const auto& pair : pairs) {
            auto open = pair.template get<0>(), close = pair.template get<1>();
            syntax.tokens[open].syntax.template_open = true;
            syntax.tokens[open].syntax.pair          = close;
            ++syntax.tokens[close].syntax.template_closes;
            syntax.tokens[close].syntax.pair = open;
        }
        for (auto scan = index; scan <= end; ++scan)
            if (syntax.tokens[scan].syntax.template_open)
                (void)add_group(syntax,
                                scan == index && declaration ? GroupKind::TemplateParameters
                                                             : GroupKind::TemplateArguments,
                                scan,
                                syntax.tokens[scan].syntax.pair);
        if (declaration) syntax.tokens[end].syntax.template_declaration_end = true;
        if (named_cast) {
            auto type = syntax.next_token(index);
            auto tail = syntax.next_token(type);
            if (type < end && syntax.tokens[type].source.kind == lexical::TokenKind::Identifier &&
                (tail == end || (syntax.is(tail, "*"_str) && syntax.next_token(tail) == end)))
                record_simple_type(syntax, type);
        }
        index = end;
    }
}

auto horizontal(const FormatSyntax& syntax, usize begin, usize end) -> bool {
    for (auto offset = begin; offset < end; ++offset)
        if (syntax.bytes()[offset] != u8(' ') && syntax.bytes()[offset] != u8('\t')) return false;
    return true;
}

auto annotate_directives(FormatSyntax& syntax) -> void {
    for (auto& directive : syntax.directives) {
        for (const auto& locked : syntax.locked_ranges)
            if (locked.begin < directive.end && directive.begin < locked.end)
                directive.locked = true;
        const auto slot =
            [&](WhitespaceSlotKind kind, usize begin, usize end, usize line, bool nonempty) {
                auto safe = ! directive.locked && begin <= end && (! nonempty || begin != end) &&
                            horizontal(syntax, begin, end);
                directive.safe_slots.push({ kind, { begin, end }, line, safe });
            };
        const auto& marker  = syntax.tokens[directive.marker_index];
        auto        leading = directive.begin;
        if (leading == usize {} && marker.source.begin >= usize(3) &&
            syntax.bytes()[usize {}] == u8(0xef) && syntax.bytes()[usize(1)] == u8(0xbb) &&
            syntax.bytes()[usize(2)] == u8(0xbf))
            leading = usize(3);
        slot(WhitespaceSlotKind::Leading, leading, marker.source.begin, directive.begin, false);
        if (directive.keyword_index != usize::MAX)
            slot(WhitespaceSlotKind::AfterMarker,
                 marker.source.end,
                 syntax.tokens[directive.keyword_index].source.begin,
                 directive.begin,
                 false);
        if (directive.kind == lexical::DirectiveKind::Define &&
            directive.name_index != usize::MAX) {
            auto last = directive.name_index;
            auto next = last + usize(1);
            if (syntax.is(next, "("_str) &&
                syntax.tokens[last].source.end == syntax.tokens[next].source.begin) {
                directive.function_like = true;
                unsigned depth {};
                for (auto scan = next;
                     scan < syntax.tokens.len() && syntax.tokens[scan].source.begin < directive.end;
                     ++scan) {
                    if (syntax.tokens[scan].source.comment) continue;
                    if (syntax.is(scan, "("_str)) ++depth;
                    if (syntax.is(scan, ")"_str) && --depth == 0) {
                        last = scan;
                        break;
                    }
                }
            }
            directive.prefix_end = syntax.tokens[last].source.end;
            next                 = last + usize(1);
            if (next < syntax.tokens.len() && syntax.tokens[next].source.begin < directive.end) {
                directive.replacement_begin = syntax.tokens[next].source.begin;
                slot(WhitespaceSlotKind::MacroReplacement,
                     directive.prefix_end,
                     directive.replacement_begin,
                     directive.begin,
                     true);
            }
            for (auto scan = next;
                 scan < syntax.tokens.len() && syntax.tokens[scan].source.begin < directive.end;
                 ++scan) {
                if (syntax.is(scan, "#"_str)) directive.has_stringize = true;
                if (syntax.is(scan, "##"_str) || syntax.is(scan, "%:%:"_str))
                    directive.has_paste = true;
            }
        }
        for (auto offset = directive.begin; offset < directive.end; ++offset) {
            if (lexical::escaped_newline_length(syntax.bytes(), offset) == usize {}) continue;
            bool opaque {};
            for (const auto& token : syntax.tokens) {
                if (token.source.begin > offset) break;
                if (token.source.end > offset &&
                    (token.source.comment ||
                     token.source.kind == lexical::TokenKind::StringLiteral ||
                     token.source.kind == lexical::TokenKind::CharacterLiteral))
                    opaque = true;
            }
            if (opaque) continue;
            auto begin = offset;
            while (begin != directive.begin && (syntax.bytes()[begin - usize(1)] == u8(' ') ||
                                                syntax.bytes()[begin - usize(1)] == u8('\t')))
                --begin;
            slot(WhitespaceSlotKind::Continuation, begin, offset, syntax.line_begin(offset), true);
        }
    }
}

auto pair_tokens(FormatSyntax& syntax) -> void {
    Vec<usize> stack;
    for (auto index = usize {}; index < syntax.tokens.len(); ++index) {
        auto& token = syntax.tokens[index];
        if (token.source.comment || syntax.directive(token.source.begin)) continue;
        auto text = syntax.text(index);
        if (opening(text))
            stack.push(usize(index));
        else if (closing(text)) {
            if (stack.is_empty() ||
                ! corresponding(syntax.text(stack[stack.len() - usize(1)]), text)) {
                syntax.preserve_all = true;
                return;
            }
            auto other                       = stack.pop().unwrap();
            token.syntax.pair                = other;
            syntax.tokens[other].syntax.pair = index;
        }
    }
    if (! stack.is_empty()) syntax.preserve_all = true;
    for (const auto& range : syntax.protected_ranges) {
        for (const auto& token : syntax.tokens) {
            if (token.source.begin >= range.end) break;
            if (token.source.begin < range.begin || token.syntax.pair == usize::MAX) continue;
            const auto& pair = syntax.tokens[token.syntax.pair];
            if (pair.source.begin < range.begin || pair.source.end > range.end)
                syntax.preserve_all = true;
        }
    }
}

auto control(ref<str> text) -> bool {
    return text == "if"_str || text == "for"_str || text == "while"_str || text == "switch"_str ||
           text == "catch"_str;
}

auto control_kind(ref<str> text) -> ControlKind {
    if (text == "if"_str) return ControlKind::If;
    if (text == "for"_str) return ControlKind::For;
    if (text == "while"_str) return ControlKind::While;
    if (text == "switch"_str) return ControlKind::Switch;
    if (text == "catch"_str) return ControlKind::Catch;
    if (text == "else"_str) return ControlKind::Else;
    if (text == "do"_str) return ControlKind::Do;
    if (text == "try"_str) return ControlKind::Try;
    return ControlKind::None;
}

auto expression_prefix(ref<str> text) -> bool {
    return text == "return"_str || text == "co_return"_str || text == "co_yield"_str ||
           text == "throw"_str;
}

auto record(BlockKind kind) -> bool {
    return kind == BlockKind::Class || kind == BlockKind::Struct || kind == BlockKind::Union;
}

auto label_scope(const FormatSyntax& syntax, usize scope) -> bool {
    while (scope != usize::MAX) {
        auto kind = syntax.tokens[scope].syntax.block;
        if (record(kind) || kind == BlockKind::Enum || kind == BlockKind::Namespace) return false;
        if (kind == BlockKind::Function || kind == BlockKind::Lambda) return true;
        scope = syntax.tokens[scope].syntax.scope_id;
    }
    return false;
}

auto label_head(FormatSyntax& syntax, usize index) -> Option<usize> {
    if (syntax.tokens[index].source.kind != lexical::TokenKind::Identifier ||
        syntax.tokens[index].syntax.access_label || syntax.is(index, "case"_str) ||
        syntax.is(index, "default"_str) ||
        ! label_scope(syntax, syntax.tokens[index].syntax.scope_id))
        return None();
    auto colon = syntax.next_token(index);
    if (! syntax.is(colon, ":"_str) ||
        (syntax.tokens[colon].syntax.colon_role != ColonRole::Unknown &&
         syntax.tokens[colon].syntax.colon_role != ColonRole::Label))
        return None();
    syntax.tokens[index].syntax.label_name = true;
    syntax.tokens[colon].syntax.colon_role = ColonRole::Label;
    syntax.tokens[colon].syntax.label_end  = true;
    return Some(usize(colon));
}

auto case_head(FormatSyntax& syntax, usize begin, usize limit) -> Option<usize> {
    auto cached = syntax.tokens[begin].syntax.case_colon;
    if (cached != usize::MAX) return cached < limit ? Some(usize(cached)) : None();
    auto scope = syntax.tokens[begin].syntax.scope_id;
    while (scope != usize::MAX && syntax.tokens[scope].syntax.control != ControlKind::Switch) {
        if (syntax.tokens[scope].syntax.block == BlockKind::Function ||
            syntax.tokens[scope].syntax.block == BlockKind::Lambda)
            return None();
        scope = syntax.tokens[scope].syntax.scope_id;
    }
    if (scope == usize::MAX) return None();
    unsigned questions {};
    for (auto index = begin + usize(1); index < limit; ++index) {
        if (syntax.tokens[index].source.comment) continue;
        if (syntax.is(index, ";"_str) || syntax.is(index, "}"_str)) return None();
        if (syntax.is(index, "?"_str)) ++questions;
        if (syntax.is(index, ":"_str)) {
            if (questions == 0) {
                syntax.tokens[begin].syntax.case_colon = index;
                syntax.tokens[index].syntax.colon_role = ColonRole::Case;
                return Some(usize(index));
            }
            --questions;
        }
        auto pair = syntax.tokens[index].syntax.pair;
        if (pair != usize::MAX && pair > index) index = pair;
    }
    return None();
}

auto contains_newline(ref<str> text) -> bool {
    for (auto byte : text.as_bytes())
        if (byte == u8('\r') || byte == u8('\n')) return true;
    return false;
}

auto binary_operator(const FormatSyntax& syntax, usize index) -> bool {
    if (index == usize {} || index + usize(1) >= syntax.tokens.len()) return false;
    auto text = syntax.text(index);
    if (text == "="_str || text == "+="_str || text == "-="_str || text == "*="_str ||
        text == "/="_str || text == "%="_str || text == "=="_str || text == "!="_str ||
        text == "||"_str || text == "<="_str || text == ">="_str || text == "<=>"_str)
        return true;
    auto left = index - usize(1), right = index + usize(1);
    if (syntax.tokens[left].syntax.expression_prefix) return false;
    if (! (syntax.tokens[left].syntax.word_like || syntax.is(left, ")"_str) ||
           syntax.is(left, "]"_str)) ||
        ! (syntax.tokens[right].syntax.word_like || syntax.is(right, "("_str)))
        return false;
    if (text == "+"_str || text == "-"_str || text == "/"_str || text == "%"_str || text == "^"_str)
        return true;
    return (text == "<"_str || text == ">"_str) &&
           syntax.tokens[right].source.kind == lexical::TokenKind::PpNumber;
}

auto assignment_operator(ref<str> text) -> bool {
    return text == "="_str || text == "+="_str || text == "-="_str || text == "*="_str ||
           text == "/="_str || text == "%="_str || text == "&="_str || text == "^="_str ||
           text == "|="_str || text == "<<="_str || text == ">>="_str;
}

auto trailing_return_arrow(const FormatSyntax& syntax, usize index, usize end) -> usize {
    while (index < end) {
        const auto& token = syntax.tokens[index].syntax;
        auto        text  = syntax.text(index);
        if (text == "->"_str) return index;
        if (token.square_role == SquareRole::Attribute && token.pair > index && token.pair < end)
            index = token.pair;
        else if (text == "noexcept"_str) {
            auto next = syntax.next_token(index);
            if (syntax.is(next, "("_str) && syntax.tokens[next].syntax.pair < end)
                index = syntax.tokens[next].syntax.pair;
        } else if (text != "const"_str && text != "volatile"_str && text != "&"_str &&
                   text != "&&"_str && text != "mutable"_str && text != "constexpr"_str &&
                   text != "consteval"_str && text != "static"_str) {
            break;
        }
        index = syntax.next_token(index);
    }
    return usize::MAX;
}

auto annotate_auto_return(FormatSyntax& syntax, usize keyword) -> void {
    auto index = syntax.next_token(keyword);
    if (syntax.is(index, "::"_str)) index = syntax.next_token(index);
    while (index < syntax.tokens.len() &&
           syntax.tokens[index].source.kind == lexical::TokenKind::Identifier) {
        auto name = index;
        index     = syntax.next_token(index);
        if (syntax.is(name, "operator"_str))
            while (index < syntax.tokens.len() && syntax.tokens[index].syntax.operator_name)
                index = syntax.next_token(index);
        if (index < syntax.tokens.len()) {
            const auto& token = syntax.tokens[index].syntax;
            if (token.template_open || token.ambiguous_angle) index = syntax.next_token(token.pair);
        }
        if (! syntax.is(index, "::"_str)) break;
        index = syntax.next_token(index);
    }
    if (index == syntax.next_token(keyword) || ! syntax.is(index, "("_str)) return;
    auto close = syntax.tokens[index].syntax.pair;
    if (close >= syntax.tokens.len()) return;
    auto arrow = trailing_return_arrow(syntax, syntax.next_token(close), syntax.tokens.len());
    if (arrow < syntax.tokens.len())
        syntax.tokens[arrow].syntax.arrow_role = ArrowRole::TrailingReturn;
}

auto annotate_roles(FormatSyntax& syntax) -> void {
    for (auto index = usize {}; index < syntax.tokens.len(); ++index) {
        auto& token                    = syntax.tokens[index];
        auto  text                     = syntax.text(index);
        token.syntax.word_like         = token.source.kind == lexical::TokenKind::Identifier ||
                                         token.source.kind == lexical::TokenKind::PpNumber ||
                                         token.source.kind == lexical::TokenKind::StringLiteral ||
                                         token.source.kind == lexical::TokenKind::CharacterLiteral;
        token.syntax.expression_prefix = expression_prefix(text);
        token.syntax.block_continuation =
            token.syntax.block_continuation || text == "else"_str || text == "catch"_str;
        token.syntax.brace_continuation = text == "else"_str || text == "catch"_str;
        token.syntax.else_continuation  = text == "else"_str;
    }
    for (auto index = usize {}; index < syntax.tokens.len(); ++index) {
        auto& token = syntax.tokens[index];
        if (token.syntax.operator_name) continue;
        if (assignment_operator(syntax.text(index)))
            token.syntax.operator_role = OperatorRole::Assignment;
        else if (binary_operator(syntax, index))
            token.syntax.operator_role = OperatorRole::Binary;
        if ((syntax.is(index, "+"_str) || syntax.is(index, "-"_str)) &&
            syntax.is(index + usize(1), "["_str) &&
            syntax.tokens[index + usize(1)].syntax.square_role == SquareRole::Capture) {
            auto previous = syntax.previous_token(index);
            token.syntax.operator_role =
                previous < index &&
                        (syntax.tokens[previous].syntax.word_like || syntax.is(previous, ")"_str) ||
                         syntax.is(previous, "]"_str)) &&
                        ! syntax.tokens[previous].syntax.expression_prefix
                    ? OperatorRole::Binary
                    : OperatorRole::Unary;
        }
        if (syntax.is(index, "auto"_str)) annotate_auto_return(syntax, index);
        if (syntax.is(index, "->"_str) && token.syntax.arrow_role == ArrowRole::None)
            token.syntax.arrow_role = ArrowRole::Member;
        if (! syntax.is(index, "("_str) || token.syntax.pair == usize::MAX) continue;
        auto before = syntax.previous_token(index);
        auto role   = ParenRole::Unknown;
        auto text   = before == usize::MAX ? ""_str : syntax.text(before);
        bool template_call {};
        if (before < syntax.tokens.len()) {
            auto angle = syntax.tokens[before].syntax.opaque_template_open;
            if (angle < syntax.tokens.len()) {
                auto name      = syntax.previous_token(angle);
                auto qualifier = syntax.previous_token(name);
                template_call =
                    syntax.is(qualifier, "::"_str) || syntax.is(qualifier, "template"_str) ||
                    syntax.is(qualifier, "."_str) || syntax.is(qualifier, "->"_str) ||
                    (syntax.tokens[name].source.end == syntax.tokens[angle].source.begin &&
                     syntax.tokens[before].source.end == token.source.begin);
            }
        }
        if (control(text) || text == "constexpr"_str)
            role = ParenRole::Control;
        else if (text == "new"_str && ! syntax.tokens[before].syntax.operator_name)
            role = ParenRole::NewExpression;
        else if (before != usize::MAX && syntax.tokens[before].syntax.expression_prefix)
            role = ParenRole::Expression;
        else if ((before != usize::MAX &&
                  (syntax.tokens[before].source.kind == lexical::TokenKind::Identifier ||
                   syntax.tokens[before].syntax.operator_name ||
                   syntax.tokens[before].syntax.template_closes != 0 || template_call)) ||
                 text == ")"_str || text == "]"_str ||
                 (text == "}"_str && syntax.tokens[before].syntax.block == BlockKind::Lambda))
            role = ParenRole::Call;
        token.syntax.paren_role = role;
        auto close              = token.syntax.pair;
        token.syntax.paren_spacing =
            role == ParenRole::Control ? ParenSpacing::Conditional : ParenSpacing::Other;
        syntax.tokens[close].syntax.paren_spacing = token.syntax.paren_spacing;
        auto inner                                = index + usize(1);
        if (syntax.is(inner, "("_str) && syntax.tokens[inner].syntax.pair != usize::MAX &&
            syntax.tokens[inner].syntax.pair + usize(1) == close) {
            token.syntax.double_paren                = true;
            syntax.tokens[close].syntax.double_paren = true;
        }
    }
}

auto inline_protected_template(const FormatSyntax& syntax, usize index, usize limit) -> bool {
    const auto& open  = syntax.tokens[index];
    auto        close = open.syntax.pair;
    if (! open.syntax.ambiguous_angle || index == usize {} || close >= limit || close <= index ||
        close + usize(1) >= syntax.tokens.len())
        return false;
    auto end = syntax.tokens[close].source.end;
    if (contains_newline(syntax.text(syntax.tokens[index - usize(1)].source.end,
                                     syntax.tokens[close + usize(1)].source.begin)))
        return false;
    bool exact {};
    for (const auto& range : syntax.protected_ranges) {
        if (range.begin >= end || range.end <= open.source.begin) continue;
        if (range.begin != open.source.begin || range.end != end) return false;
        exact = true;
    }
    return exact;
}

auto has_only_inline_template_protection(const FormatSyntax& syntax, usize begin, usize end)
    -> bool {
    if (begin >= end || ! syntax.overlaps(syntax.tokens[begin].source.begin,
                                          syntax.tokens[end - usize(1)].source.end))
        return true;
    for (auto index = begin; index < end; ++index) {
        const auto& token = syntax.tokens[index];
        if (! syntax.overlaps(token.source.begin, token.source.end)) continue;
        if (! inline_protected_template(syntax, index, end)) return false;
        index = token.syntax.pair;
    }
    return true;
}

auto annotate_simple_blocks(FormatSyntax& syntax) -> void {
    for (auto index = usize {}; index < syntax.tokens.len(); ++index) {
        auto& open = syntax.tokens[index];
        if (! syntax.is(index, "{"_str) ||
            (open.syntax.block != BlockKind::Function && open.syntax.block != BlockKind::Control &&
             open.syntax.block != BlockKind::Attributed &&
             open.syntax.block != BlockKind::Lambda) ||
            open.syntax.pair == usize::MAX)
            continue;
        auto close  = open.syntax.pair;
        auto begin  = open.syntax.header_begin == usize::MAX ? index : open.syntax.header_begin;
        auto simple = ! open.syntax.protected_text && ! syntax.tokens[close].syntax.protected_text;
        for (auto scan = begin; simple && scan < index; ++scan)
            if (syntax.directive(syntax.tokens[scan].source.begin) ||
                (syntax.tokens[scan].source.comment &&
                 (open.syntax.block != BlockKind::Attributed ||
                  syntax.tokens[scan].source.line_comment)))
                simple = false;
        unsigned statements {};
        unsigned parens {};
        for (auto scan = index + usize(1); simple && scan < close; ++scan) {
            const auto& token = syntax.tokens[scan];
            if (token.syntax.protected_text && inline_protected_template(syntax, scan, close)) {
                scan = token.syntax.pair;
                continue;
            }
            auto text = syntax.text(scan);
            if (token.source.comment || token.syntax.protected_text || token.syntax.label_end ||
                (text == "{"_str && ! token.syntax.initializer_open) ||
                (text == "}"_str && ! token.syntax.initializer_close) ||
                (text == ":"_str && token.syntax.colon_role != ColonRole::Conditional) ||
                control(text) || text == "else"_str || text == "do"_str || text == "try"_str)
                simple = false;
            if (text == "("_str || text == "["_str) ++parens;
            if ((text == ")"_str || text == "]"_str) && parens != 0) --parens;
            if (text == ";"_str && parens == 0) ++statements;
        }
        if (close != index + usize(1) && ! syntax.is(close - usize(1), ";"_str)) simple = false;
        open.syntax.simple_block                     = simple;
        open.syntax.block_statements                 = statements;
        syntax.tokens[close].syntax.simple_block     = simple;
        syntax.tokens[close].syntax.block_statements = statements;
    }
}

auto builtin_type(ref<str> text) -> bool {
    return text == "void"_str || text == "bool"_str || text == "char"_str ||
           text == "char8_t"_str || text == "char16_t"_str || text == "char32_t"_str ||
           text == "wchar_t"_str || text == "short"_str || text == "int"_str ||
           text == "long"_str || text == "float"_str || text == "double"_str ||
           text == "signed"_str || text == "unsigned"_str || text == "__int128"_str;
}

auto storage_word(ref<str> text) -> bool {
    return text == "const"_str || text == "volatile"_str || text == "static"_str ||
           text == "inline"_str || text == "constexpr"_str || text == "consteval"_str ||
           text == "constinit"_str || text == "extern"_str || text == "mutable"_str ||
           text == "virtual"_str || text == "friend"_str || text == "typename"_str;
}

auto annotate_casts(FormatSyntax& syntax) -> void {
    for (auto index = usize {}; index < syntax.tokens.len(); ++index) {
        auto& token = syntax.tokens[index];
        if (token.syntax.operator_name || ! syntax.is(index, "("_str) ||
            token.syntax.pair == usize::MAX || token.syntax.paren_role == ParenRole::Control ||
            token.syntax.paren_role == ParenRole::Call)
            continue;
        auto close = token.syntax.pair;
        auto first = syntax.next_token(index);
        if (syntax.is(first, "*"_str) || syntax.is(first, "&"_str)) continue;
        auto after = syntax.next_token(close);
        if (after == syntax.tokens.len()) continue;
        auto following = syntax.text(after);
        auto word      = syntax.tokens[after].syntax.word_like && following != "const"_str &&
                         following != "noexcept"_str && following != "override"_str &&
                         following != "final"_str;
        auto unary     = following == "*"_str || following == "&"_str || following == "+"_str ||
                         following == "-"_str || following == "!"_str || following == "~"_str;
        if (! word && ! unary && following != "("_str) continue;
        auto     simple = index + usize(1) < close;
        bool     builtin {};
        unsigned names {};
        for (auto scan = index + usize(1); scan < close; ++scan) {
            const auto& item = syntax.tokens[scan];
            if (item.source.comment) continue;
            auto text = syntax.text(scan);
            if (text == "const"_str || text == "volatile"_str) continue;
            if (builtin_type(text)) {
                builtin = true;
                continue;
            }
            if (text == "*"_str || text == "&"_str || text == "&&"_str || text == "::"_str)
                continue;
            if (item.source.kind == lexical::TokenKind::Identifier && text != "this"_str &&
                text != "true"_str && text != "false"_str && text != "nullptr"_str) {
                auto previous = syntax.previous_token(scan);
                if (! syntax.is(previous, "::"_str)) ++names;
            } else
                simple = false;
        }
        simple       = simple && (builtin || names != 0) && names <= 1 && ! (builtin && names != 0);
        auto cast    = simple && (word || builtin);
        auto spacing = cast ? ParenSpacing::Cast : ParenSpacing::Unknown;
        token.syntax.paren_spacing                = spacing;
        syntax.tokens[close].syntax.paren_spacing = spacing;
        if (cast) syntax.tokens[after].syntax.cast_operand = true;
        if (! cast)
            syntax.protected_ranges.push({ token.source.begin, syntax.tokens[close].source.end });
    }
}

auto recognize_type_angles(FormatSyntax& syntax, usize begin, usize end) -> void {
    for (auto index = begin; index < end; ++index) {
        auto& candidate = syntax.tokens[index];
        auto  close     = candidate.syntax.pair;
        if (index < close && close < end &&
            (syntax.is(index, "("_str) || syntax.is(index, "["_str) || syntax.is(index, "{"_str))) {
            index = close;
            continue;
        }
        if (! candidate.syntax.ambiguous_angle || close == usize::MAX || close >= end) continue;
        auto ranges = Vec<TextRange>::make();
        for (const auto& range : syntax.protected_ranges)
            if (range.begin != candidate.source.begin ||
                range.end != syntax.tokens[close].source.end)
                ranges.push(TextRange { range.begin, range.end });
        syntax.protected_ranges = rstd::move(ranges);
        for (auto nested = index; nested <= close; ++nested) {
            auto& token = syntax.tokens[nested];
            if (! token.syntax.ambiguous_angle) continue;
            token.syntax.ambiguous_angle = false;
            token.syntax.template_open   = true;
            auto matching                = token.syntax.pair;
            ++syntax.tokens[matching].syntax.template_closes;
            syntax.tokens[matching].syntax.pair = nested;
        }
        for (auto nested = index; nested <= close; ++nested)
            if (syntax.tokens[nested].syntax.template_open)
                (void)add_group(syntax,
                                GroupKind::TemplateArguments,
                                nested,
                                syntax.tokens[nested].syntax.pair);
        index = close;
    }
}

auto attribute_sequence_begin(const FormatSyntax& syntax, usize index) -> usize {
    for (auto previous = syntax.previous_token(index);
         previous < index && syntax.tokens[previous].syntax.attribute_end;
         previous = syntax.previous_token(index))
        index = syntax.tokens[previous].syntax.pair;
    return index;
}

auto requires_expression_body(const FormatSyntax& syntax, usize keyword) -> usize {
    auto next = syntax.next_token(keyword);
    if (syntax.is(next, "{"_str)) return next;
    if (! syntax.is(next, "("_str)) return usize::MAX;
    auto close = syntax.tokens[next].syntax.pair;
    auto body  = syntax.next_token(close);
    if (! syntax.is(body, "{"_str)) return usize::MAX;
    auto preceding = syntax.previous_token(keyword);
    if (syntax.is(preceding, "requires"_str) || syntax.is(preceding, "="_str) ||
        syntax.is(preceding, "("_str) || syntax.is(preceding, "&&"_str) ||
        syntax.is(preceding, "||"_str) || syntax.is(preceding, "!"_str) ||
        (preceding < syntax.tokens.len() && expression_prefix(syntax.text(preceding))))
        return body;
    return usize::MAX;
}

auto constraint_operand_end(const FormatSyntax& syntax, usize begin) -> usize {
    if (syntax.is(begin, "requires"_str)) {
        auto close = syntax.tokens[begin].syntax.requires_expression_end;
        return close < syntax.tokens.len() ? syntax.next_token(close) : usize::MAX;
    }
    if (syntax.is(begin, "("_str)) return syntax.next_token(syntax.tokens[begin].syntax.pair);
    auto index = syntax.is(begin, "::"_str) ? syntax.next_token(begin) : begin;
    while (index < syntax.tokens.len() &&
           syntax.tokens[index].source.kind == lexical::TokenKind::Identifier) {
        index = syntax.next_token(index);
        if (syntax.is(index, "<"_str) && (syntax.tokens[index].syntax.template_open ||
                                          syntax.tokens[index].syntax.ambiguous_angle))
            index = syntax.next_token(syntax.tokens[index].syntax.pair);
        if (! syntax.is(index, "::"_str)) return index;
        index = syntax.next_token(index);
        if (syntax.is(index, "template"_str)) index = syntax.next_token(index);
    }
    return usize::MAX;
}

auto annotate_constraints(FormatSyntax& syntax) -> void {
    for (auto index = usize {}; index < syntax.tokens.len(); ++index) {
        auto& token = syntax.tokens[index];
        if (! syntax.is(index, "requires"_str) ||
            syntax.overlaps(token.source.begin, token.source.end))
            continue;
        auto body = requires_expression_body(syntax, index);
        if (body >= syntax.tokens.len()) continue;
        auto close = syntax.tokens[body].syntax.pair;
        if (close >= syntax.tokens.len()) continue;
        token.syntax.requires_expression_end                = close;
        syntax.tokens[body].syntax.requires_expression_open = true;
        syntax.protected_ranges.push(
            { syntax.tokens[body].source.begin, syntax.tokens[close].source.end });
    }
    for (auto index = usize {}; index < syntax.tokens.len(); ++index) {
        auto& token = syntax.tokens[index];
        if (! syntax.is(index, "requires"_str) ||
            syntax.overlaps(token.source.begin, token.source.end))
            continue;
        auto preceding = syntax.previous_token(index);
        auto leading =
            preceding < index && syntax.tokens[preceding].syntax.template_declaration_end;
        auto concept_name =
            syntax.is(preceding, "="_str) ? syntax.previous_token(preceding) : usize::MAX;
        auto concept_definition =
            concept_name < index && syntax.is(syntax.previous_token(concept_name), "concept"_str);
        auto requires_expression = token.syntax.requires_expression_end < syntax.tokens.len();
        if (requires_expression && ! concept_definition) continue;
        auto first = requires_expression ? index : syntax.next_token(index);
        auto chain = ExpressionChain { .extent        = { first, first },
                                       .first_operand = first,
                                       .constraint    = true };
        auto end   = constraint_operand_end(syntax, first);
        while (syntax.is(end, "&&"_str) || syntax.is(end, "||"_str)) {
            chain.operators.push(usize(end));
            end = constraint_operand_end(syntax, syntax.next_token(end));
        }
        if (! requires_expression) token.syntax.constraint_end = end;
        if (leading && end < syntax.tokens.len() &&
            (syntax.tokens[end].source.kind == lexical::TokenKind::Identifier ||
             syntax.is(end, "["_str) || syntax.is(end, "::"_str)))
            syntax.tokens[end].syntax.after_leading_requires = true;
        if (chain.operators.is_empty() || end >= syntax.tokens.len() ||
            (concept_definition ? ! syntax.is(end, ";"_str)
                                : ! leading && ! syntax.is(end, "{"_str) &&
                                      ! syntax.is(end, ";"_str) && ! syntax.is(end, "="_str)))
            continue;
        chain.extent.end = end;
        for (auto op : chain.operators) {
            syntax.tokens[op].syntax.constraint_operator = true;
            syntax.tokens[op].syntax.operator_role       = OperatorRole::Binary;
        }
        syntax.expressions.push(rstd::move(chain));
    }
    normalize_ranges(syntax.protected_ranges);
}

auto classify_blocks(FormatSyntax& syntax,
                     bool          objective_c,
                     TokenRange    extent,
                     usize         scope,
                     unsigned      depth) -> void;

auto classify_initializer(FormatSyntax& syntax, usize open, usize close) -> void {
    syntax.tokens[open].syntax.block              = BlockKind::Initializer;
    syntax.tokens[open].syntax.initializer_open   = true;
    syntax.tokens[close].syntax.block             = BlockKind::Initializer;
    syntax.tokens[close].syntax.initializer_close = true;
    (void)add_group(syntax, GroupKind::Initializer, open, close);
}

auto embedded_initializer(const FormatSyntax& syntax, usize open, usize close) -> bool {
    auto prefix = syntax.previous_token(open);
    if (prefix >= open) return false;
    const auto& token = syntax.tokens[prefix];
    if (token.source.kind != lexical::TokenKind::Identifier && token.syntax.template_closes == 0 &&
        token.syntax.opaque_template_open >= prefix && ! syntax.is(prefix, "("_str) &&
        ! syntax.is(prefix, ","_str) && ! syntax.is(prefix, "="_str))
        return false;
    for (auto index = open + usize(1); index < close; ++index) {
        if (syntax.is(index, ";"_str)) return false;
        auto pair = syntax.tokens[index].syntax.pair;
        if (index < pair && pair < close) index = pair;
    }
    return true;
}

auto classify_embedded_blocks(FormatSyntax& syntax,
                              bool          objective_c,
                              TokenRange    extent,
                              usize         scope,
                              unsigned      depth) -> void {
    if (depth >= 128) return;
    for (auto index = extent.begin; index < extent.end; ++index) {
        auto& token = syntax.tokens[index];
        auto  close = token.syntax.pair;
        if (! syntax.is(index, "{"_str) || close >= extent.end ||
            syntax.overlaps(token.source.begin, token.source.end))
            continue;
        if (token.syntax.block == BlockKind::Lambda) {
            token.syntax.scope_id = scope;
            classify_blocks(syntax, objective_c, { index + usize(1), close }, index, depth + 1);
            index = close;
        } else if (token.syntax.block == BlockKind::None &&
                   embedded_initializer(syntax, index, close))
            classify_initializer(syntax, index, close);
    }
}

auto macro_like_identifier(ref<str> text) -> bool {
    bool upper {};
    for (auto value : text.as_bytes()) {
        if (value >= u8('a') && value <= u8('z')) return false;
        if (value >= u8('A') && value <= u8('Z')) upper = true;
    }
    return upper;
}

auto record_member_macro_end(const FormatSyntax& syntax, usize index, usize owner, usize limit)
    -> usize {
    if (owner >= index || ! record(syntax.tokens[owner].syntax.block) ||
        syntax.tokens[index].source.kind != lexical::TokenKind::Identifier ||
        ! macro_like_identifier(syntax.text(index)))
        return usize::MAX;
    auto arguments = syntax.next_token(index);
    if (! syntax.is(arguments, "("_str)) return usize::MAX;
    auto close     = syntax.tokens[arguments].syntax.pair;
    auto following = syntax.next_token(close);
    if (following >= limit ||
        ! contains_newline(
            syntax.text(syntax.tokens[close].source.end, syntax.tokens[following].source.begin)))
        return usize::MAX;
    while (following < limit &&
           syntax.tokens[following].syntax.square_role == SquareRole::Attribute)
        following = syntax.next_token(syntax.tokens[following].syntax.pair);
    if (following >= limit) return usize::MAX;
    auto name      = syntax.tokens[owner].syntax.record_name_index;
    auto next_text = syntax.text(following);
    if (next_text == "template"_str || next_text == "auto"_str || next_text == "explicit"_str ||
        builtin_type(next_text) || storage_word(next_text) ||
        (name < owner && syntax.is(following, syntax.text(name)) &&
         syntax.is(syntax.next_token(following), "("_str)))
        return close;
    return usize::MAX;
}

auto classify_blocks(FormatSyntax& syntax,
                     bool          objective_c,
                     TokenRange    extent,
                     usize         scope,
                     unsigned      depth) -> void {
    auto       head = extent.begin;
    Vec<usize> scopes;
    if (scope != usize::MAX) scopes.push(usize(scope));
    for (auto index = extent.begin; index < extent.end; ++index) {
        auto& token = syntax.tokens[index];
        if (token.source.comment || syntax.overlaps(token.source.begin, token.source.end)) continue;
        auto text             = syntax.text(index);
        auto next             = syntax.next_token(index);
        auto owner            = scopes.is_empty() ? usize::MAX : scopes[scopes.len() - usize(1)];
        token.syntax.scope_id = owner;
        if ((text == "public"_str || text == "protected"_str || text == "private"_str) &&
            owner != usize::MAX && record(syntax.tokens[owner].syntax.block) &&
            syntax.is(next, ":"_str)) {
            token.syntax.access_label               = true;
            syntax.tokens[next].syntax.access_colon = true;
            syntax.tokens[next].syntax.access_end   = true;
            auto trivia                             = next + usize(1);
            auto row_end                            = syntax.tokens[next].source.end;
            while (trivia < syntax.tokens.len() && syntax.tokens[trivia].source.comment &&
                   ! contains_newline(syntax.text(row_end, syntax.tokens[trivia].source.begin))) {
                row_end                                   = syntax.tokens[trivia].source.end;
                syntax.tokens[trivia++].syntax.access_end = true;
            }
            head  = next + usize(1);
            index = next;
            continue;
        }
        if ((text == "public"_str || text == "protected"_str || text == "private"_str) &&
            owner != usize::MAX && record(syntax.tokens[owner].syntax.block) && index == head) {
            syntax.protected_ranges.push(
                { syntax.line_begin(token.source.begin), syntax.line_end(token.source.end) });
            continue;
        }
        if (text == ","_str && ! token.syntax.operator_name && owner != usize::MAX &&
            syntax.tokens[owner].syntax.block == BlockKind::Enum)
            token.syntax.enum_separator = true;
        while (head < index &&
               (syntax.tokens[head].source.comment ||
                syntax.overlaps(syntax.tokens[head].source.begin, syntax.tokens[head].source.end)))
            ++head;
        if (head == index) {
            auto macro_end = record_member_macro_end(syntax, index, owner, extent.end);
            if (macro_end < extent.end) {
                token.syntax.standalone_macro_end = macro_end;
                syntax.protected_ranges.push(
                    { token.source.begin, syntax.tokens[macro_end].source.end });
                index = macro_end;
                head  = macro_end + usize(1);
                continue;
            }
            if (text == "case"_str || text == "default"_str) {
                auto colon = case_head(syntax, index, syntax.tokens.len());
                if (colon.is_some()) {
                    head  = *colon + usize(1);
                    index = *colon;
                    continue;
                }
            }
            auto label = label_head(syntax, index);
            if (label.is_some()) {
                head  = *label + usize(1);
                index = *label;
                continue;
            }
        }
        if (text == "import"_str && next < syntax.tokens.len() &&
            (syntax.is(next, "<"_str) ||
             syntax.tokens[next].source.kind == lexical::TokenKind::StringLiteral)) {
            auto end = next;
            while (end < syntax.tokens.len() && ! syntax.is(end, ";"_str)) ++end;
            if (end < syntax.tokens.len())
                syntax.protected_ranges.push({ token.source.begin, syntax.tokens[end].source.end });
            index = end;
            head  = end + usize(1);
            continue;
        }
        if (text == "("_str || text == "["_str) {
            if (token.syntax.pair < extent.end) {
                classify_embedded_blocks(
                    syntax, objective_c, { index + usize(1), token.syntax.pair }, owner, depth);
                index = token.syntax.pair;
            }
            continue;
        }
        if (text == ";"_str || text == "}"_str) {
            if (text == "}"_str &&
                (record(token.syntax.block) || token.syntax.block == BlockKind::Enum) &&
                next < extent.end &&
                syntax.tokens[next].source.kind == lexical::TokenKind::Identifier) {
                auto after = syntax.next_token(next);
                if (syntax.is(after, ";"_str) || syntax.is(after, ","_str) ||
                    syntax.is(after, "="_str) || syntax.is(after, "["_str) ||
                    syntax.is(after, "{"_str)) {
                    syntax.tokens[next].syntax.declarator_name    = true;
                    syntax.tokens[next].syntax.block_continuation = true;
                }
            }
            if (text == "}"_str && owner != usize::MAX && syntax.tokens[owner].syntax.pair == index)
                (void)scopes.pop();
            head = index + usize(1);
            continue;
        }
        if (text != "{"_str || token.syntax.pair == usize::MAX) continue;
        auto attributes_begin  = attribute_sequence_begin(syntax, index);
        auto preceding         = syntax.previous_token(attributes_begin);
        auto kind              = BlockKind::None;
        auto function_paren    = usize::MAX;
        auto trailing_requires = usize::MAX;
        bool unsafe            = false;
        bool assignment        = false;
        bool namespace_seen    = false;
        auto record_seen       = BlockKind::None;
        auto record_name       = usize::MAX;
        bool record_name_pending {};
        auto control_seen      = ControlKind::None;
        auto ctor_colon        = usize::MAX;
        auto inheritance_colon = usize::MAX;
        bool lambda_seen {};
        bool expression {};
        bool conversion_operator {};
        for (auto scan = head; scan < index; ++scan) {
            if (syntax.tokens[scan].source.comment || syntax.tokens[scan].syntax.operator_name ||
                syntax.overlaps(syntax.tokens[scan].source.begin, syntax.tokens[scan].source.end))
                continue;
            auto value = syntax.text(scan);
            if (expression_prefix(value) || value == "new"_str) expression = true;
            if (value == "operator"_str &&
                ! syntax.tokens[syntax.next_token(scan)].syntax.operator_name)
                conversion_operator = true;
            if (syntax.tokens[scan].syntax.template_open ||
                (value == "["_str &&
                 syntax.tokens[scan].syntax.square_role == SquareRole::Attribute) ||
                (value == "{"_str && syntax.tokens[scan].syntax.initializer_open)) {
                scan = syntax.tokens[scan].syntax.pair;
                continue;
            }
            if (value == "["_str && syntax.tokens[scan].syntax.square_role == SquareRole::Capture) {
                lambda_seen = true;
                scan        = syntax.tokens[scan].syntax.pair;
                continue;
            }
            if (value == "namespace"_str) namespace_seen = true;
            if (value == "enum"_str) {
                record_seen         = BlockKind::Enum;
                record_name_pending = false;
            } else if (record_seen != BlockKind::Enum) {
                if (value == "class"_str || value == "struct"_str || value == "union"_str) {
                    record_seen         = value == "class"_str    ? BlockKind::Class
                                          : value == "struct"_str ? BlockKind::Struct
                                                                  : BlockKind::Union;
                    record_name_pending = true;
                } else if (record_name_pending) {
                    auto next = syntax.next_token(scan);
                    if (value == "alignas"_str && syntax.is(next, "("_str) &&
                        syntax.tokens[next].syntax.pair != usize::MAX) {
                        scan = syntax.tokens[next].syntax.pair;
                        continue;
                    }
                    if (syntax.tokens[scan].source.kind == lexical::TokenKind::Identifier) {
                        record_name         = scan;
                        record_name_pending = false;
                    }
                }
            }
            if (value == "requires"_str) {
                const auto& constraint = syntax.tokens[scan].syntax;
                if (constraint.requires_expression_end < index) {
                    scan = constraint.requires_expression_end;
                    continue;
                }
                auto previous = syntax.previous_token(scan);
                if (constraint.constraint_end <= index && previous < scan &&
                    syntax.tokens[previous].syntax.template_declaration_end) {
                    scan = constraint.constraint_end - usize(1);
                    continue;
                }
                if (constraint.constraint_end == index && function_paren < scan) {
                    trailing_requires = scan;
                    break;
                }
                if (constraint.constraint_end < index && function_paren < scan &&
                    syntax.is(constraint.constraint_end, ":"_str)) {
                    trailing_requires = scan;
                    scan              = constraint.constraint_end - usize(1);
                    continue;
                }
                unsafe = true;
            }
            if (value == "="_str) assignment = true;
            if (value == "("_str && syntax.tokens[scan].syntax.pair < index) {
                if (function_paren == usize::MAX &&
                    ! syntax.is(syntax.previous_token(scan), "decltype"_str))
                    function_paren = scan;
                scan = syntax.tokens[scan].syntax.pair;
            } else if (value == ":"_str) {
                if (function_paren != usize::MAX)
                    ctor_colon = scan;
                else if (record_seen != BlockKind::None)
                    inheritance_colon = scan;
            }
        }
        if ((record_seen == BlockKind::Class || record_seen == BlockKind::Struct ||
             record_seen == BlockKind::Union) &&
            record_name < preceding && syntax.next_token(record_name) == preceding &&
            syntax.tokens[preceding].source.kind == lexical::TokenKind::Identifier &&
            ! syntax.is(preceding, "final"_str))
            record_seen = BlockKind::None;
        if (syntax.is(head, "export"_str) && syntax.next_token(head) == index)
            kind = BlockKind::Export;
        else if (objective_c && syntax.is(preceding, "autoreleasepool"_str) &&
                 syntax.is(syntax.previous_token(preceding), "@"_str))
            kind = BlockKind::Control;
        else if (! unsafe && lambda_seen)
            kind = BlockKind::Lambda;
        else if (! unsafe && ! assignment && ! expression) {
            if (namespace_seen)
                kind = BlockKind::Namespace;
            else if (record_seen != BlockKind::None)
                kind = record_seen;
            else if (function_paren != usize::MAX && function_paren != usize {}) {
                auto before = syntax.previous_token(function_paren);
                if (syntax.is(before, "constexpr"_str)) before = syntax.previous_token(before);
                if (before != usize::MAX && control(syntax.text(before))) {
                    if (syntax.is(preceding, ")"_str) &&
                        syntax.tokens[preceding].syntax.pair < preceding) {
                        auto keyword = syntax.previous_token(syntax.tokens[preceding].syntax.pair);
                        if (syntax.is(keyword, "constexpr"_str))
                            keyword = syntax.previous_token(keyword);
                        if (keyword < syntax.tokens.len() && control(syntax.text(keyword))) {
                            kind         = BlockKind::Control;
                            control_seen = control_kind(syntax.text(keyword));
                        }
                    }
                } else if (before != usize::MAX &&
                           (syntax.tokens[before].source.kind == lexical::TokenKind::Identifier ||
                            syntax.tokens[before].syntax.operator_name || conversion_operator))
                    kind = BlockKind::Function;
            } else if (syntax.is(preceding, "else"_str) || syntax.is(preceding, "do"_str) ||
                       syntax.is(preceding, "try"_str)) {
                kind         = BlockKind::Control;
                control_seen = control_kind(syntax.text(preceding));
            } else if (index == head)
                kind = BlockKind::Control;
            else if (attributes_begin == head)
                kind = BlockKind::Attributed;
        }
        auto before = syntax.previous_token(index);
        auto initialized_member =
            kind == BlockKind::Function && ctor_colon != usize::MAX && before != usize::MAX &&
            (syntax.tokens[before].source.kind == lexical::TokenKind::Identifier ||
             syntax.tokens[before].syntax.template_closes != 0);
        if (initialized_member ||
            (kind == BlockKind::None && ! unsafe && before != usize::MAX &&
             (syntax.tokens[before].source.kind == lexical::TokenKind::Identifier ||
              syntax.is(before, "="_str) || syntax.tokens[before].syntax.template_closes != 0 ||
              syntax.is(before, "]"_str) ||
              (syntax.tokens[before].syntax.opaque_template_open < before &&
               embedded_initializer(syntax, index, token.syntax.pair))))) {
            classify_initializer(syntax, index, token.syntax.pair);
            classify_embedded_blocks(
                syntax, objective_c, { index + usize(1), token.syntax.pair }, owner, depth);
            index = token.syntax.pair;
            continue;
        }
        if (kind == BlockKind::None) {
            syntax.protected_ranges.push(
                { token.source.begin, syntax.tokens[token.syntax.pair].source.end });
            index = token.syntax.pair;
            continue;
        }
        auto header = head;
        while (header < index && (syntax.tokens[header].source.comment ||
                                  syntax.directive(syntax.tokens[header].source.begin) ||
                                  syntax.overlaps(syntax.tokens[header].source.begin,
                                                  syntax.tokens[header].source.end)))
            ++header;
        token.syntax.block             = kind;
        token.syntax.record_name_index = record_name;
        token.syntax.header_begin      = header;
        token.syntax.control           = control_seen;
        if (kind == BlockKind::Function && trailing_requires < index) {
            token.syntax.trailing_requires                            = ctor_colon == usize::MAX;
            syntax.tokens[trailing_requires].syntax.trailing_requires = true;
        }
        token.syntax.inline_record_scope = kind == BlockKind::Function && owner != usize::MAX &&
                                           record(syntax.tokens[owner].syntax.block);
        if (ctor_colon != usize::MAX && kind == BlockKind::Function) {
            auto& colon             = syntax.tokens[ctor_colon].syntax;
            colon.colon_role        = ColonRole::Constructor;
            colon.trailing_requires = trailing_requires < ctor_colon;
            auto group = add_group(syntax, GroupKind::ConstructorInitializers, ctor_colon, index);
            syntax.groups[group].header_begin = header;
        }
        if (inheritance_colon != usize::MAX && record(kind)) {
            recognize_type_angles(syntax, inheritance_colon + usize(1), index);
            syntax.tokens[inheritance_colon].syntax.colon_role = ColonRole::Inheritance;
            auto group = add_group(syntax, GroupKind::Inheritance, inheritance_colon, index);
            syntax.groups[group].header_begin = header;
        }
        auto last_header = syntax.previous_token(index);
        token.syntax.header_multiline =
            last_header != usize::MAX && header <= last_header &&
            contains_newline(syntax.text(syntax.tokens[header].source.begin,
                                         syntax.tokens[last_header].source.end));
        syntax.tokens[token.syntax.pair].syntax.block             = kind;
        syntax.tokens[token.syntax.pair].syntax.record_name_index = record_name;
        syntax.tokens[token.syntax.pair].syntax.header_begin      = header;
        syntax.tokens[token.syntax.pair].syntax.header_multiline  = token.syntax.header_multiline;
        syntax.tokens[token.syntax.pair].syntax.control           = control_seen;
        scopes.push(usize(index));
        head = index + usize(1);
    }
}

auto annotate_nested_attributed_blocks(FormatSyntax& syntax) -> void {
    for (auto index = usize {}; index < syntax.tokens.len(); ++index) {
        auto& open  = syntax.tokens[index];
        auto  close = open.syntax.pair;
        if (open.syntax.block != BlockKind::None || close >= syntax.tokens.len() ||
            ! syntax.is(index, "{"_str))
            continue;
        auto begin = attribute_sequence_begin(syntax, index);
        if (begin == index || syntax.overlaps(syntax.tokens[begin].source.begin, open.source.end))
            continue;
        auto before = syntax.previous_token(begin);
        if (before != usize::MAX && ! syntax.is(before, ";"_str) && ! syntax.is(before, "{"_str) &&
            ! syntax.is(before, "}"_str))
            continue;
        open.syntax.block                        = BlockKind::Attributed;
        open.syntax.header_begin                 = begin;
        syntax.tokens[close].syntax.block        = BlockKind::Attributed;
        syntax.tokens[close].syntax.header_begin = begin;
    }
}

auto declaration_name(const FormatSyntax& syntax, usize index) -> bool {
    auto id = syntax.tokens[index].syntax.statement_id;
    if (id >= syntax.statements.len()) return false;
    const auto& statement = syntax.statements[id];
    if (statement.name_index != index) return false;
    if (statement.kind == StatementKind::Declaration) return true;
    if (statement.kind != StatementKind::Function) return false;
    if (statement.return_type_end > statement.extent.begin) return true;
    auto scope = statement.scope_id;
    if (scope == usize::MAX || ! record(syntax.tokens[scope].syntax.block)) return false;
    auto name = syntax.tokens[scope].syntax.record_name_index;
    return name != usize::MAX && syntax.text(name) == syntax.text(index);
}

auto protect_constructs(FormatSyntax& syntax, bool inferred) -> void {
    for (auto index = usize {}; index < syntax.tokens.len(); ++index) {
        const auto& token = syntax.tokens[index];
        if (token.source.comment || token.source.whitespace_sensitive_macro ||
            syntax.directive(token.source.begin))
            continue;
        auto text  = syntax.text(index);
        auto next  = syntax.next_token(index);
        bool macro = false;
        if (! inferred) {
            for (const auto& name : syntax.macros)
                if (name == text) {
                    macro = true;
                    break;
                }
        }
        if (inferred && syntax.is(next, "("_str) && ! declaration_name(syntax, index))
            macro = macro_like_identifier(text);
        if (macro) {
            auto end = token.source.end;
            if (syntax.is(next, "("_str) && syntax.tokens[next].syntax.pair != usize::MAX)
                end = syntax.tokens[syntax.tokens[next].syntax.pair].source.end;
            syntax.protected_ranges.push({ token.source.begin, end });
        }
    }
    normalize_ranges(syntax.protected_ranges);
}

auto annotate_module_statements(FormatSyntax& syntax) -> void {
    unsigned parens {};
    auto     module_begin = usize::MAX;
    for (auto index = usize {}; index < syntax.tokens.len(); ++index) {
        auto& token                 = syntax.tokens[index];
        token.syntax.protected_text = syntax.overlaps(token.source.begin, token.source.end);
        auto text                   = syntax.text(index);
        if (! token.source.comment && ! token.syntax.protected_text) {
            if ((text == ")"_str || text == "]"_str) && parens != 0) --parens;
        }
        if (token.source.comment || token.syntax.protected_text) continue;
        if (text == "("_str || text == "["_str) ++parens;
        if ((text == "module"_str || text == "import"_str) && parens == 0) module_begin = index;
        if (module_begin != usize::MAX) token.syntax.module_statement = true;
        if (text == ";"_str || text == "{"_str || text == "}"_str) module_begin = usize::MAX;
    }
}

auto annotate_lambda_blocks(FormatSyntax& syntax) -> void {
    for (const auto& group : syntax.groups) {
        if (group.kind != GroupKind::LambdaCapture) continue;
        for (auto index = group.close + usize(1); index < syntax.tokens.len(); ++index) {
            if (syntax.tokens[index].source.comment) continue;
            if (syntax.is(index, ";"_str) || syntax.is(index, "requires"_str)) break;
            if (syntax.is(index, "{"_str)) {
                auto close = syntax.tokens[index].syntax.pair;
                if (close == usize::MAX) break;
                syntax.tokens[index].syntax.block                  = BlockKind::Lambda;
                syntax.tokens[index].syntax.header_begin           = group.open;
                syntax.tokens[index].syntax.lambda_signature_begin = group.open;
                syntax.tokens[close].syntax.block                  = BlockKind::Lambda;
                syntax.tokens[close].syntax.header_begin           = group.open;
                syntax.tokens[close].syntax.lambda_signature_begin = group.open;
                auto suffix                                        = syntax.next_token(group.close);
                if (suffix < index && syntax.tokens[suffix].syntax.template_open)
                    suffix = syntax.next_token(syntax.tokens[suffix].syntax.pair);
                if (syntax.is(suffix, "("_str) && syntax.tokens[suffix].syntax.pair < index)
                    suffix = syntax.next_token(syntax.tokens[suffix].syntax.pair);
                auto arrow = trailing_return_arrow(syntax, suffix, index);
                if (arrow < index)
                    syntax.tokens[arrow].syntax.arrow_role = ArrowRole::TrailingReturn;
                break;
            }
            auto pair = syntax.tokens[index].syntax.pair;
            if (pair != usize::MAX && pair > index) index = pair;
        }
    }
}

auto annotate_scopes(FormatSyntax& syntax) -> void {
    Vec<usize> scopes;
    for (auto index = usize {}; index < syntax.tokens.len(); ++index) {
        auto& token           = syntax.tokens[index];
        auto  scope           = scopes.is_empty() ? usize::MAX : scopes[scopes.len() - usize(1)];
        token.syntax.scope_id = scope;
        if (token.source.comment || token.syntax.protected_text) continue;
        if (syntax.is(index, "{"_str) && token.syntax.block != BlockKind::None &&
            token.syntax.block != BlockKind::Initializer) {
            token.syntax.inline_record_scope = token.syntax.block == BlockKind::Function &&
                                               scope != usize::MAX &&
                                               record(syntax.tokens[scope].syntax.block);
            scopes.push(usize(index));
        }
        if (syntax.is(index, "}"_str) && ! scopes.is_empty() &&
            syntax.tokens[scopes[scopes.len() - usize(1)]].syntax.pair == index)
            (void)scopes.pop();
    }
    for (auto& group : syntax.groups) group.scope_id = syntax.tokens[group.open].syntax.scope_id;
}

auto annotate_initializer_groups(FormatSyntax& syntax) -> void {
    for (auto index = usize {}; index < syntax.tokens.len(); ++index) {
        if (! syntax.tokens[index].syntax.initializer_open) continue;
        auto close = syntax.tokens[index].syntax.pair;
        for (auto nested = index + usize(1); nested < close; ++nested) {
            auto& token = syntax.tokens[nested];
            if (! syntax.is(nested, "{"_str) || token.syntax.pair == usize::MAX ||
                token.syntax.block != BlockKind::None || token.syntax.protected_text)
                continue;
            classify_initializer(syntax, nested, token.syntax.pair);
        }
    }
}

auto pointer_declarator(FormatSyntax& syntax, usize begin, usize end) -> void {
    for (auto index = begin; index < end; ++index) {
        auto& token = syntax.tokens[index];
        if (token.source.comment || token.syntax.operator_name ||
            token.syntax.constraint_operator ||
            syntax.overlaps(token.source.begin, token.source.end))
            continue;
        if (token.syntax.pair != usize::MAX && token.syntax.pair > index) {
            index = token.syntax.pair;
            continue;
        }
        auto text = syntax.text(index);
        if (text == "const"_str || text == "volatile"_str) token.syntax.pointer_qualifier = true;
        auto kind = text == "*"_str    ? PointerKind::Pointer
                    : text == "&"_str  ? PointerKind::LValueReference
                    : text == "&&"_str ? PointerKind::RValueReference
                                       : PointerKind::None;
        if (kind != PointerKind::None) {
            token.syntax.operator_role = OperatorRole::PointerReference;
            token.syntax.pointer_kind  = kind;
        }
    }
}

auto qualifier_name(const FormatSyntax& syntax, usize separator, usize begin) -> usize {
    auto owner = syntax.previous_token(separator);
    if (owner >= syntax.tokens.len()) return owner;
    if (syntax.tokens[owner].syntax.template_closes != 0)
        return syntax.previous_token(syntax.tokens[owner].syntax.pair);
    if (syntax.is(owner, ">"_str) || syntax.is(owner, ">>"_str))
        for (auto index = begin; index < owner; ++index)
            if (syntax.tokens[index].syntax.ambiguous_angle &&
                syntax.tokens[index].syntax.pair == owner)
                return syntax.previous_token(index);
    return owner;
}

auto declarator_name_begin(const FormatSyntax& syntax, usize begin, usize name) -> usize {
    auto previous = syntax.previous_token(name);
    if (syntax.is(previous, "~"_str)) {
        name     = previous;
        previous = syntax.previous_token(name);
    }
    while (previous < name && previous >= begin && syntax.is(previous, "::"_str)) {
        name           = previous;
        auto qualifier = qualifier_name(syntax, previous, begin);
        if (qualifier >= name || qualifier < begin ||
            syntax.tokens[qualifier].source.kind != lexical::TokenKind::Identifier ||
            storage_word(syntax.text(qualifier)) || builtin_type(syntax.text(qualifier)) ||
            syntax.is(qualifier, "auto"_str))
            break;
        name     = qualifier;
        previous = syntax.previous_token(name);
    }
    return name;
}

auto special_member_name(const FormatSyntax& syntax, usize scope, usize begin, usize name) -> bool {
    auto before = syntax.previous_token(name);
    if (syntax.is(before, "~"_str)) before = syntax.previous_token(before);
    if (syntax.is(before, "::"_str))
        return syntax.is(qualifier_name(syntax, before, begin), syntax.text(name));
    return scope < syntax.tokens.len() && record(syntax.tokens[scope].syntax.block) &&
           syntax.is(syntax.tokens[scope].syntax.record_name_index, syntax.text(name));
}

auto annotate_indirect_declarator(FormatSyntax& syntax, usize open, usize end, bool allow_abstract)
    -> bool {
    if (open >= end || ! syntax.is(open, "("_str)) return false;
    auto close      = syntax.tokens[open].syntax.pair;
    auto parameters = syntax.next_token(close);
    if (close >= end || ! syntax.is(parameters, "("_str) ||
        syntax.tokens[parameters].syntax.pair >= end)
        return false;
    auto pointer = syntax.next_token(open);
    if (! syntax.is(pointer, "*"_str) && ! syntax.is(pointer, "&"_str) &&
        ! syntax.is(pointer, "&&"_str))
        return false;
    auto name = syntax.next_token(pointer);
    if (name == close
            ? ! allow_abstract
            : name >= close || syntax.tokens[name].source.kind != lexical::TokenKind::Identifier ||
                  syntax.next_token(name) != close)
        return false;
    syntax.tokens[open].syntax.paren_role       = ParenRole::IndirectDeclarator;
    syntax.tokens[pointer].syntax.operator_role = OperatorRole::IndirectPointer;
    auto group                                  = syntax.tokens[parameters].syntax.group_id;
    if (group == usize::MAX)
        (void)add_group(
            syntax, GroupKind::Parameters, parameters, syntax.tokens[parameters].syntax.pair);
    else
        syntax.groups[group].kind = GroupKind::Parameters;
    return true;
}

auto annotate_alias_type(FormatSyntax& syntax, usize begin, usize end) -> void {
    recognize_type_angles(syntax, begin, end);
    for (auto index = begin; index < end; ++index) {
        if (syntax.is(index, "("_str)) {
            (void)annotate_indirect_declarator(syntax, index, end, true);
            return;
        }
        auto pair = syntax.tokens[index].syntax.pair;
        if (index < pair && pair < end) index = pair;
    }
}

auto attached_pointer_declaration(const FormatSyntax& syntax,
                                  usize               first,
                                  usize               name,
                                  usize               assignment,
                                  usize               boundary) -> bool {
    if (first >= name || syntax.tokens[first].source.kind != lexical::TokenKind::Identifier)
        return false;
    auto star = syntax.previous_token(name);
    if (! syntax.is(star, "*"_str) || syntax.previous_token(star) != first) return false;
    auto type_attached = syntax.tokens[first].source.end == syntax.tokens[star].source.begin;
    auto name_attached = syntax.tokens[star].source.end == syntax.tokens[name].source.begin;
    if (type_attached == name_attached) return false;
    if (assignment >= syntax.tokens.len())
        return boundary < syntax.tokens.len() &&
               (syntax.is(boundary, ";"_str) || syntax.tokens[boundary].syntax.initializer_open) &&
               known_simple_type(syntax, syntax.text(first));
    auto initial = syntax.text(first).as_bytes()[usize {}];
    return (initial >= u8('A') && initial <= u8('Z')) ||
           syntax.is(syntax.next_token(assignment), "nullptr"_str);
}

auto declaration_facts(FormatSyntax&    syntax,
                       FormatStatement& statement,
                       usize            end,
                       bool             parameter = false) -> void {
    auto begin = statement.extent.begin;
    while (begin < end && syntax.tokens[begin].source.comment) ++begin;
    if (begin == end) return;
    if (statement.kind == StatementKind::Return || syntax.is(begin, "throw"_str)) return;
    if (syntax.is(begin, "new"_str) ||
        (syntax.is(begin, "::"_str) && syntax.is(syntax.next_token(begin), "new"_str)))
        return;
    auto head = syntax.is(begin, "export"_str) ? syntax.next_token(begin) : begin;
    auto body = statement.body_open;
    if ((head < end && syntax.tokens[head].syntax.module_statement) ||
        (body < syntax.tokens.len() && (record(syntax.tokens[body].syntax.block) ||
                                        syntax.tokens[body].syntax.block == BlockKind::Enum)))
        return;
    auto declaration_scope =
        statement.scope_id == usize::MAX ||
        (statement.scope_id < syntax.tokens.len() &&
         (record(syntax.tokens[statement.scope_id].syntax.block) ||
          syntax.tokens[statement.scope_id].syntax.block == BlockKind::Namespace ||
          syntax.tokens[statement.scope_id].syntax.block == BlockKind::Export));
    auto start = head;
    if (syntax.is(head, "extern"_str) && (syntax.is(syntax.next_token(head), "\"C\""_str) ||
                                          syntax.is(syntax.next_token(head), "\"C++\""_str)))
        start = syntax.next_token(syntax.next_token(head));
    auto first      = start;
    auto boundary   = end;
    auto paren      = usize::MAX;
    auto name       = usize::MAX;
    auto using_kw   = usize::MAX;
    auto conversion = usize::MAX;
    bool valid = true, explicit_type = false, pointer = false;
    bool auto_type {};
    for (auto index = start; index < end; ++index) {
        auto& token = syntax.tokens[index];
        if (token.source.comment || token.syntax.operator_name) continue;
        auto text  = syntax.text(index);
        auto angle = token.syntax.ambiguous_angle && index > start &&
                     syntax.tokens[index - usize(1)].source.end == token.source.begin &&
                     inline_protected_template(syntax, index, end);
        if (parameter && token.syntax.square_role == SquareRole::Attribute &&
            token.syntax.pair > index && token.syntax.pair < end)
            syntax.tokens[token.syntax.pair].syntax.attribute_placement =
                AttributePlacement::Parameter;
        if (token.syntax.template_open || token.syntax.square_role == SquareRole::Attribute ||
            ((declaration_scope || parameter || angle) && token.syntax.ambiguous_angle)) {
            if (token.syntax.pair != usize::MAX && token.syntax.pair > index)
                index = token.syntax.pair;
            continue;
        }
        if (text == "template"_str) {
            first = index + usize(1);
            continue;
        }
        auto previous = syntax.previous_token(index);
        if (token.syntax.constraint_end < end && previous < index &&
            syntax.tokens[previous].syntax.template_declaration_end) {
            first = token.syntax.constraint_end;
            index = first - usize(1);
            continue;
        }
        if (text == "using"_str) {
            using_kw = index;
            valid    = false;
            continue;
        }
        if (text == "operator"_str && syntax.next_token(index) < end &&
            ! syntax.tokens[syntax.next_token(index)].syntax.operator_name)
            conversion = index;
        if (text == "decltype"_str && syntax.is(syntax.next_token(index), "("_str)) {
            auto close = syntax.tokens[syntax.next_token(index)].syntax.pair;
            if (close < end) {
                explicit_type = true;
                index         = close;
                continue;
            }
        }
        if (token.syntax.operator_role == OperatorRole::Assignment) {
            statement.assignment_index    = index;
            statement.compound_assignment = text != "="_str;
            statement.type_alias          = text == "="_str && using_kw < index;
            if (statement.type_alias) {
                statement.declaration_begin = using_kw;
                annotate_alias_type(syntax, syntax.next_token(index), end);
            }
            boundary = index;
            break;
        }
        if (text == "("_str) {
            paren    = index;
            boundary = index;
            break;
        }
        if (token.syntax.initializer_open || text == ";"_str || text == ","_str) {
            boundary = index;
            break;
        }
        if (syntax.is(index, "["_str) && token.syntax.pair != usize::MAX) {
            index = token.syntax.pair;
            continue;
        }
        if (text == "*"_str || text == "&"_str || text == "&&"_str) {
            pointer = true;
            continue;
        }
        if (text == "::"_str || text == "~"_str) continue;
        if (text == "auto"_str) auto_type = true;
        if (builtin_type(text) || text == "auto"_str || storage_word(text)) explicit_type = true;
        if (token.source.kind == lexical::TokenKind::Identifier && ! storage_word(text) &&
            ! builtin_type(text) && text != "auto"_str)
            name = index;
        else if (token.source.kind != lexical::TokenKind::Identifier)
            valid = false;
    }
    if (valid && (explicit_type || declaration_scope || parameter) &&
        annotate_indirect_declarator(syntax, paren, end, parameter)) {
        pointer_declarator(syntax, begin, paren);
        return;
    }
    if (name < end && syntax.is(boundary, ";"_str)) {
        auto keyword = syntax.previous_token(name);
        auto next    = syntax.next_token(name);
        if (next < boundary && (syntax.tokens[next].syntax.template_open ||
                                syntax.tokens[next].syntax.ambiguous_angle))
            next = syntax.next_token(syntax.tokens[next].syntax.pair);
        if (next == boundary &&
            (syntax.is(keyword, "class"_str) || syntax.is(keyword, "struct"_str) ||
             syntax.is(keyword, "union"_str) || syntax.is(keyword, "enum"_str)))
            return;
    }
    auto special_member = ! parameter && (valid || declaration_scope) && paren < end &&
                          name < paren &&
                          special_member_name(syntax, statement.scope_id, begin, name);
    auto confirmed =
        valid && name != usize::MAX && name > first &&
        declarator_name_begin(syntax, first, name) > first &&
        (! pointer || explicit_type || declaration_scope || parameter ||
         attached_pointer_declaration(syntax, first, name, statement.assignment_index, boundary));
    auto direct_initializer = false;
    if (confirmed && ! parameter && paren < end && syntax.tokens[paren].syntax.pair < end) {
        auto argument      = syntax.next_token(paren);
        auto suffix        = syntax.next_token(syntax.tokens[paren].syntax.pair);
        direct_initializer = argument < syntax.tokens.len() && syntax.is(suffix, ";"_str) &&
                             named_cast_keyword(syntax.text(argument));
    }
    auto function =
        statement.kind == StatementKind::Function || statement.kind == StatementKind::Lambda ||
        ((confirmed || special_member || (! parameter && valid && conversion < paren)) &&
         ! direct_initializer && paren < end && statement.assignment_index == usize::MAX);
    auto arrow = usize::MAX;
    if (paren < end && syntax.tokens[paren].syntax.pair < end) {
        auto suffix     = syntax.next_token(syntax.tokens[paren].syntax.pair);
        auto declarator = syntax.next_token(paren);
        auto indirect   = auto_type && valid && (declaration_scope || parameter) &&
                          (syntax.is(declarator, "*"_str) || syntax.is(declarator, "&"_str) ||
                           syntax.is(declarator, "&&"_str)) &&
                          syntax.is(suffix, "("_str) && syntax.tokens[suffix].syntax.pair < end;
        if (indirect) suffix = syntax.next_token(syntax.tokens[suffix].syntax.pair);
        auto candidate = trailing_return_arrow(syntax, suffix, end);
        if (candidate < end) {
            auto target = syntax.next_token(candidate);
            auto guide  = declaration_scope && valid && ! explicit_type && name < paren &&
                          syntax.is(target, syntax.text(name)) &&
                          syntax.is(syntax.next_token(target), "<"_str);
            if (guide || indirect ||
                syntax.tokens[candidate].syntax.arrow_role == ArrowRole::TrailingReturn) {
                arrow                                  = candidate;
                syntax.tokens[arrow].syntax.arrow_role = ArrowRole::TrailingReturn;
                function                               = function || guide;
            }
        }
    }
    if (function && paren < end && syntax.tokens[paren].syntax.pair < end) {
        statement.name_index = name == usize::MAX ? syntax.previous_token(paren) : name;
        if (conversion < paren) {
            statement.name_index = conversion;
            statement.type_end   = conversion;
        } else if (special_member) {
            auto tilde = syntax.previous_token(name);
            if (syntax.is(tilde, "~"_str)) syntax.tokens[tilde].syntax.destructor_name = true;
        } else {
            statement.type_end        = statement.name_index;
            statement.return_type_end = statement.name_index;
        }
        syntax.tokens[statement.name_index].syntax.declarator_name = true;
        auto group = syntax.tokens[paren].syntax.group_id;
        if (group == usize::MAX)
            group =
                add_group(syntax, GroupKind::Parameters, paren, syntax.tokens[paren].syntax.pair);
        else
            syntax.groups[group].kind = GroupKind::Parameters;
        statement.parameters_group = group;
        if (statement.kind != StatementKind::Lambda) statement.kind = StatementKind::Function;
        for (auto index = syntax.next_token(syntax.tokens[paren].syntax.pair); index < end;
             index      = syntax.next_token(index)) {
            if (syntax.is(index, "="_str)) {
                auto value = syntax.next_token(index);
                if (syntax.is(value, "default"_str) || syntax.is(value, "delete"_str) ||
                    syntax.is(value, "0"_str))
                    statement.assignment_index = index;
                break;
            }
            auto pair = syntax.tokens[index].syntax.pair;
            if (pair > index && pair < end) index = pair;
        }
    } else if (confirmed && statement.kind != StatementKind::Lambda) {
        if (syntax.next_token(first) == name &&
            syntax.tokens[first].source.kind == lexical::TokenKind::Identifier &&
            ! builtin_type(syntax.text(first)) && ! storage_word(syntax.text(first)) &&
            ! syntax.is(first, "auto"_str))
            record_simple_type(syntax, first);
        statement.kind                             = StatementKind::Declaration;
        statement.name_index                       = name;
        statement.type_end                         = name;
        syntax.tokens[name].syntax.declarator_name = true;
        auto declaration                           = start;
        while (declaration < name &&
               syntax.tokens[declaration].syntax.square_role == SquareRole::Attribute)
            declaration = syntax.next_token(syntax.tokens[declaration].syntax.pair);
        statement.declaration_begin = declaration;
    } else if (statement.assignment_index != usize::MAX &&
               statement.kind == StatementKind::Expression)
        statement.kind = StatementKind::Assignment;
    if (confirmed || parameter) pointer_declarator(syntax, begin, boundary);
    if (statement.kind == StatementKind::Lambda && arrow == usize::MAX)
        for (auto index = begin; index < end; ++index)
            if (syntax.tokens[index].syntax.arrow_role == ArrowRole::TrailingReturn) {
                arrow = index;
                break;
            }
    if (arrow < end) pointer_declarator(syntax, arrow + usize(1), end);
}

auto statement_simple(const FormatSyntax& syntax, usize begin, usize end) -> bool {
    if (begin >= end || ! has_only_inline_template_protection(syntax, begin, end)) return false;
    for (auto index = begin; index < end; ++index) {
        const auto& token = syntax.tokens[index];
        if (token.source.comment || token.syntax.label_name || token.syntax.label_end ||
            (syntax.is(index, "{"_str) && ! token.syntax.initializer_open) ||
            control(syntax.text(index)))
            return false;
    }
    return true;
}

auto bit_field_facts(FormatSyntax& syntax, FormatStatement& statement, usize end) -> bool {
    auto scope = statement.scope_id;
    if (scope == usize::MAX || ! record(syntax.tokens[scope].syntax.block)) return false;
    auto begin = statement.extent.begin;
    for (auto colon = begin; colon < end; ++colon) {
        const auto& token = syntax.tokens[colon];
        if (token.source.comment) continue;
        if (assignment_operator(syntax.text(colon)) || syntax.is(colon, "?"_str)) return false;
        if (token.syntax.pair != usize::MAX && token.syntax.pair > colon) {
            colon = token.syntax.pair;
            continue;
        }
        if (! syntax.is(colon, ":"_str) || token.syntax.colon_role != ColonRole::Unknown) continue;
        auto declaration = FormatStatement { .kind     = StatementKind::Expression,
                                             .extent   = { begin, colon },
                                             .scope_id = scope };
        declaration_facts(syntax, declaration, colon);
        auto anonymous = declaration.name_index == usize::MAX;
        bool builtin {};
        if (declaration.kind != StatementKind::Declaration) {
            for (auto index = begin; index < colon; ++index) {
                if (syntax.tokens[index].source.comment) continue;
                auto text = syntax.text(index);
                if (builtin_type(text))
                    builtin = true;
                else if (! storage_word(text)) {
                    anonymous = false;
                    break;
                }
            }
            if (! anonymous || ! builtin) return false;
        }
        auto width     = syntax.next_token(colon);
        auto width_end = end;
        if (width_end > width && syntax.is(width_end - usize(1), ";"_str)) --width_end;
        if (width >= width_end) return false;
        syntax.tokens[colon].syntax.colon_role = ColonRole::BitField;
        statement.kind                         = StatementKind::BitField;
        statement.name_index                   = declaration.name_index;
        statement.type_end                     = anonymous ? colon : declaration.type_end;
        syntax.bit_fields.push(BitField { .extent     = statement.extent,
                                          .type       = { begin, statement.type_end },
                                          .name_index = statement.name_index,
                                          .colon      = colon,
                                          .width      = { width, width_end } });
        return true;
    }
    return false;
}

auto parse_statement(FormatSyntax& syntax, usize begin, usize limit, unsigned depth) -> usize;
auto parse_statements(FormatSyntax& syntax, usize begin, usize end, unsigned depth) -> void {
    while (begin < end && depth < 128) {
        const auto& token = syntax.tokens[begin];
        if (token.syntax.standalone_macro_end < end) {
            begin = token.syntax.standalone_macro_end + usize(1);
            continue;
        }
        if (token.syntax.protected_text) {
            auto old = begin;
            for (const auto& range : syntax.locked_ranges) {
                if (token.source.begin < range.begin || token.source.begin >= range.end) continue;
                while (begin < end && syntax.tokens[begin].source.begin < range.end) ++begin;
                break;
            }
            if (begin != old) continue;
        }
        if (token.source.comment || syntax.directive(token.source.begin)) {
            ++begin;
            continue;
        }
        if (syntax.tokens[begin].syntax.access_label) {
            auto colon = syntax.next_token(begin);
            begin      = syntax.next_token(colon);
            continue;
        }
        auto id   = parse_statement(syntax, begin, end, depth + 1);
        auto next = syntax.statements[id].extent.end;
        if (syntax.statements[id].kind == StatementKind::CaseLabel ||
            syntax.statements[id].kind == StatementKind::Label)
            next = syntax.statements[id].body_end;
        begin = next > begin ? next : begin + usize(1);
    }
}

auto parse_statement(FormatSyntax& syntax, usize begin, usize limit, unsigned depth) -> usize {
    auto id        = syntax.statements.len();
    auto scope     = syntax.tokens[begin].syntax.scope_id;
    auto kind      = control_kind(syntax.text(begin));
    auto statement = FormatStatement { .kind     = StatementKind::Expression,
                                       .extent   = { begin, begin + usize(1) },
                                       .scope_id = scope };
    syntax.statements.push(rstd::move(statement));
    if (kind != ControlKind::None && depth < 128) {
        auto header = syntax.next_token(begin);
        if (syntax.is(header, "constexpr"_str)) header = syntax.next_token(header);
        if (kind == ControlKind::For && syntax.is(header, "("_str)) {
            auto     close = syntax.tokens[header].syntax.pair;
            unsigned conditional {};
            for (auto index = header + usize(1); close != usize::MAX && index < close; ++index) {
                if (syntax.is(index, "?"_str))
                    ++conditional;
                else if (syntax.is(index, ":"_str)) {
                    if (conditional != 0)
                        --conditional;
                    else
                        syntax.tokens[index].syntax.colon_role = ColonRole::RangeFor;
                }
                auto pair = syntax.tokens[index].syntax.pair;
                if (pair != usize::MAX && pair > index) index = pair;
            }
        }
        auto body = kind == ControlKind::Else || kind == ControlKind::Do || kind == ControlKind::Try
                        ? header
                    : syntax.is(header, "("_str) && syntax.tokens[header].syntax.pair != usize::MAX
                        ? syntax.next_token(syntax.tokens[header].syntax.pair)
                        : limit;
        if (body < limit) {
            syntax.statements[id].kind    = StatementKind::Control;
            syntax.statements[id].control = kind;
            auto end                      = body;
            auto brace                    = body;
            while (brace < limit &&
                   syntax.tokens[brace].syntax.square_role == SquareRole::Attribute &&
                   syntax.tokens[brace].syntax.pair > brace &&
                   syntax.tokens[brace].syntax.pair < limit)
                brace = syntax.next_token(syntax.tokens[brace].syntax.pair);
            if (syntax.is(brace, "{"_str) && syntax.tokens[brace].syntax.pair < limit) {
                auto close                       = syntax.tokens[brace].syntax.pair;
                syntax.statements[id].body_open  = brace;
                syntax.statements[id].body_begin = brace + usize(1);
                syntax.statements[id].body_end   = close;
                end                              = close + usize(1);
                parse_statements(syntax, brace + usize(1), close, depth + 1);
            } else {
                auto child = parse_statement(syntax, body, limit, depth + 1);
                end        = syntax.statements[child].extent.end;
                if (syntax.statements[child].kind == StatementKind::Label)
                    end = syntax.statements[child].body_end;
                syntax.statements[id].body_begin = body;
                syntax.statements[id].body_end   = end;
                syntax.statements[id].simple =
                    syntax.statements[child].simple &&
                    syntax.statements[child].kind != StatementKind::Control;
            }
            auto following = end;
            while (following < limit && syntax.tokens[following].source.comment) ++following;
            if (kind == ControlKind::If && syntax.is(following, "else"_str)) {
                auto otherwise = parse_statement(syntax, following, limit, depth + 1);
                syntax.statements[id].else_statement = otherwise;
                syntax.statements[id].has_else       = true;
                end                                  = syntax.statements[otherwise].extent.end;
            } else if (kind == ControlKind::Do && syntax.is(following, "while"_str)) {
                auto paren = syntax.next_token(following);
                if (syntax.is(paren, "("_str) && syntax.tokens[paren].syntax.pair != usize::MAX) {
                    auto terminator = syntax.next_token(syntax.tokens[paren].syntax.pair);
                    if (terminator < limit && syntax.is(terminator, ";"_str)) {
                        syntax.tokens[following].syntax.block_continuation = true;
                        syntax.tokens[following].syntax.do_while_tail      = true;
                        end                                                = terminator + usize(1);
                    }
                }
            }
            syntax.statements[id].extent.end = end;
            for (auto index = begin; index < end; ++index)
                if (syntax.tokens[index].syntax.statement_id == usize::MAX)
                    syntax.tokens[index].syntax.statement_id = id;
            return id;
        }
    }
    if (syntax.is(begin, "case"_str) || syntax.is(begin, "default"_str)) {
        auto label = case_head(syntax, begin, limit);
        if (label.is_some()) {
            auto     colon = *label;
            auto     end   = colon + usize(1);
            unsigned statements {};
            while (end < limit && ! syntax.is(end, "case"_str) && ! syntax.is(end, "default"_str)) {
                if (syntax.is(end, ";"_str)) ++statements;
                auto pair = syntax.tokens[end].syntax.pair;
                if (pair != usize::MAX && pair > end) end = pair;
                ++end;
            }
            syntax.statements[id].kind       = StatementKind::CaseLabel;
            syntax.statements[id].extent.end = colon + usize(1);
            syntax.statements[id].body_begin = colon + usize(1);
            syntax.statements[id].body_end   = end;
            auto direct                      = colon + usize(1);
            if (direct < end && ! syntax.tokens[direct].source.comment &&
                syntax.is(direct, "{"_str) &&
                syntax.tokens[direct].syntax.block == BlockKind::Control &&
                syntax.tokens[direct].syntax.pair < end) {
                syntax.statements[id].body_open         = direct;
                syntax.tokens[direct].syntax.case_body  = true;
                syntax.tokens[direct].syntax.case_label = id;
                auto close                              = syntax.tokens[direct].syntax.pair;
                syntax.tokens[close].syntax.case_body   = true;
                syntax.tokens[close].syntax.case_label  = id;
            }
            syntax.statements[id].simple =
                statements <= 2 && statement_simple(syntax, colon + usize(1), end);
            for (auto index = begin; index <= colon; ++index)
                syntax.tokens[index].syntax.statement_id = id;
            parse_statements(syntax, colon + usize(1), end, depth + 1);
            return id;
        }
    }
    if (auto label = label_head(syntax, begin); label.is_some()) {
        auto colon                       = *label;
        auto body                        = syntax.next_token(colon);
        syntax.statements[id].kind       = StatementKind::Label;
        syntax.statements[id].extent.end = colon + usize(1);
        syntax.statements[id].name_index = begin;
        syntax.statements[id].body_begin = body;
        syntax.statements[id].body_end   = colon + usize(1);
        for (auto index = begin; index <= colon; ++index)
            syntax.tokens[index].syntax.statement_id = id;
        if (body < limit && depth < 128) {
            auto child                     = parse_statement(syntax, body, limit, depth + 1);
            syntax.statements[id].body_end = syntax.statements[child].kind == StatementKind::Label
                                                 ? syntax.statements[child].body_end
                                                 : syntax.statements[child].extent.end;
        }
        return id;
    }
    auto end  = begin;
    auto body = usize::MAX;
    while (end < limit) {
        auto& token = syntax.tokens[end];
        if (syntax.is(end, ";"_str)) {
            ++end;
            break;
        }
        if (syntax.is(end, "{"_str) && token.syntax.block != BlockKind::None &&
            token.syntax.block != BlockKind::Initializer &&
            token.syntax.block != BlockKind::Lambda) {
            body = end;
            end  = token.syntax.pair + usize(1);
            break;
        }
        auto pair = token.syntax.pair;
        if (pair != usize::MAX && pair > end) end = pair;
        ++end;
    }
    if (end > limit) end = limit;
    syntax.statements[id].extent.end = end;
    if (syntax.is(begin, "return"_str) || syntax.is(begin, "co_return"_str))
        syntax.statements[id].kind = StatementKind::Return;
    if (body != usize::MAX) {
        auto block                       = syntax.tokens[body].syntax.block;
        syntax.statements[id].kind       = block == BlockKind::Function ? StatementKind::Function
                                           : block == BlockKind::Lambda ? StatementKind::Lambda
                                                                        : StatementKind::Unknown;
        syntax.statements[id].body_open  = body;
        syntax.statements[id].body_begin = body + usize(1);
        syntax.statements[id].body_end   = syntax.tokens[body].syntax.pair;
        syntax.statements[id].inline_record_scope = syntax.tokens[body].syntax.inline_record_scope;
    }
    if (body != usize::MAX || ! bit_field_facts(syntax, syntax.statements[id], end))
        declaration_facts(syntax, syntax.statements[id], body == usize::MAX ? end : body);
    syntax.statements[id].simple = body == usize::MAX && statement_simple(syntax, begin, end);
    auto header_end              = body == usize::MAX ? end : body + usize(1);
    for (auto index = begin; index < header_end; ++index)
        if (syntax.tokens[index].syntax.statement_id == usize::MAX)
            syntax.tokens[index].syntax.statement_id = id;
    if (body != usize::MAX) {
        syntax.tokens[syntax.tokens[body].syntax.pair].syntax.statement_id = id;
        parse_statements(syntax, body + usize(1), syntax.tokens[body].syntax.pair, depth + 1);
    }
    return id;
}

auto annotate_nested_lambdas(FormatSyntax& syntax) -> void {
    for (auto index = usize {}; index < syntax.tokens.len(); ++index) {
        auto& token = syntax.tokens[index];
        if (! syntax.is(index, "{"_str) || token.syntax.block != BlockKind::Lambda) continue;
        auto current = token.syntax.statement_id;
        if (current != usize::MAX && syntax.statements[current].kind == StatementKind::Lambda &&
            syntax.statements[current].body_open == index)
            continue;
        auto begin = token.syntax.header_begin;
        auto close = token.syntax.pair;
        if (begin == usize::MAX || close == usize::MAX) continue;
        auto id = syntax.statements.len();
        syntax.statements.push(FormatStatement { .kind       = StatementKind::Lambda,
                                                 .extent     = { begin, close + usize(1) },
                                                 .scope_id   = token.syntax.scope_id,
                                                 .body_begin = index + usize(1),
                                                 .body_open  = index,
                                                 .body_end   = close });
        declaration_facts(syntax, syntax.statements[id], index);
        for (auto header = begin; header <= index; ++header)
            syntax.tokens[header].syntax.statement_id = id;
        syntax.tokens[close].syntax.statement_id = id;
        for (auto body = index + usize(1); body < close; ++body)
            syntax.tokens[body].syntax.statement_id = usize::MAX;
        parse_statements(syntax, index + usize(1), close, 0);
    }
}

auto requires_parameters(const FormatSyntax& syntax, usize open) -> bool {
    auto keyword = syntax.previous_token(open);
    return syntax.is(keyword, "requires"_str) &&
           syntax.tokens[keyword].syntax.requires_expression_end < syntax.tokens.len();
}

auto function_type_parameters(const FormatSyntax& syntax, usize open) -> bool {
    auto type = syntax.previous_token(open);
    if (type >= open || ! builtin_type(syntax.text(type))) return false;
    auto angle = syntax.previous_token(type);
    if (! syntax.is(angle, "<"_str) || ! syntax.tokens[angle].syntax.template_open) return false;
    auto close = syntax.tokens[open].syntax.pair;
    if (close >= syntax.tokens[angle].syntax.pair) return false;
    auto last = syntax.previous_token(close);
    return syntax.is(last, "&"_str) || syntax.is(last, "&&"_str) || syntax.is(last, "*"_str);
}

auto annotate_groups_and_expressions(FormatSyntax& syntax, bool objective_c) -> void {
    Vec<usize> if_conditions;
    for (auto index = usize {}; index < syntax.tokens.len(); ++index) {
        while (! if_conditions.is_empty() &&
               syntax.groups[if_conditions[if_conditions.len() - usize(1)]].close <= index)
            (void)if_conditions.pop();
        auto& token = syntax.tokens[index];
        if (token.source.comment || token.syntax.protected_text) continue;
        if (syntax.is(index, "("_str) && token.syntax.pair != usize::MAX &&
            token.syntax.group_id == usize::MAX && token.syntax.paren_role == ParenRole::Control) {
            auto keyword = syntax.previous_token(index);
            if (syntax.is(keyword, "constexpr"_str)) keyword = syntax.previous_token(keyword);
            auto kind  = control_kind(syntax.text(keyword));
            auto group = FormatGroup { .kind     = GroupKind::Control,
                                       .open     = index,
                                       .close    = token.syntax.pair,
                                       .scope_id = token.syntax.scope_id,
                                       .control  = kind };
            auto begin = index + usize(1);
            for (auto scan = begin; scan < group.close; ++scan) {
                if (syntax.tokens[scan].source.comment || syntax.tokens[scan].syntax.protected_text)
                    group.safe = false;
                if (kind == ControlKind::For && syntax.is(scan, ";"_str)) {
                    group.items.push({ begin, scan });
                    group.separators.push(usize(scan));
                    begin = scan + usize(1);
                }
                auto pair = syntax.tokens[scan].syntax.pair;
                if (pair != usize::MAX && pair > scan) scan = pair;
            }
            if (begin < group.close || ! group.separators.is_empty())
                group.items.push({ begin, group.close });
            token.syntax.group_id = syntax.groups.len();
            syntax.groups.push(rstd::move(group));
            if (kind == ControlKind::If) if_conditions.push(usize(token.syntax.group_id));
        }
        if (syntax.is(index, "("_str) && token.syntax.pair < syntax.tokens.len() &&
            (syntax.is(syntax.previous_token(index), "alignof"_str) ||
             syntax.is(syntax.previous_token(index), "sizeof"_str))) {
            auto begin = syntax.next_token(index);
            auto type  = false;
            auto valid = true;
            for (auto part = begin; part < token.syntax.pair; part = syntax.next_token(part)) {
                auto spelling = syntax.text(part);
                if (builtin_type(spelling))
                    type = true;
                else if (spelling != "const"_str && spelling != "volatile"_str &&
                         spelling != "*"_str && spelling != "&"_str && spelling != "&&"_str)
                    valid = false;
            }
            if (valid && type) pointer_declarator(syntax, begin, token.syntax.pair);
        }
        if (syntax.is(index, "("_str) && token.syntax.pair != usize::MAX &&
            token.syntax.group_id == usize::MAX &&
            (token.syntax.paren_role == ParenRole::Call ||
             token.syntax.paren_role == ParenRole::NewExpression) &&
            ! syntax.is(syntax.previous_token(index), "sizeof"_str) &&
            ! syntax.is(syntax.previous_token(index), "alignof"_str)) {
            auto kind =
                requires_parameters(syntax, index) || function_type_parameters(syntax, index)
                    ? GroupKind::Parameters
                    : GroupKind::Arguments;
            auto group = add_group(syntax, kind, index, token.syntax.pair);
            if (kind == GroupKind::Arguments && ! if_conditions.is_empty()) {
                auto owner = if_conditions[if_conditions.len() - usize(1)];
                if (syntax.groups[owner].scope_id == token.syntax.scope_id)
                    syntax.groups[group].if_condition_close = syntax.groups[owner].close;
            }
        }
        if (syntax.is(index, "!"_str) && ! token.syntax.operator_name) {
            token.syntax.logical_not   = true;
            token.syntax.operator_role = OperatorRole::Unary;
        }
    }
    auto count = syntax.groups.len();
    for (auto group_id = usize {}; group_id < count; ++group_id) {
        if (syntax.groups[group_id].kind != GroupKind::LambdaCapture) continue;
        auto open = syntax.next_token(syntax.groups[group_id].close);
        if (! syntax.is(open, "("_str) || syntax.tokens[open].syntax.pair == usize::MAX) continue;
        auto group = syntax.tokens[open].syntax.group_id;
        if (group == usize::MAX)
            (void)add_group(syntax, GroupKind::Parameters, open, syntax.tokens[open].syntax.pair);
        else
            syntax.groups[group].kind = GroupKind::Parameters;
    }
    count = syntax.groups.len();
    for (auto group_id = usize {}; group_id < count; ++group_id) {
        auto kind = syntax.groups[group_id].kind;
        if (kind == GroupKind::Control && ! syntax.groups[group_id].items.is_empty()) {
            const auto& group = syntax.groups[group_id];
            auto        item  = group.items[usize {}];
            auto        end   = item.end;
            auto        objc_for =
                objective_c && group.control == ControlKind::For && group.separators.is_empty();
            for (auto index = item.begin; index < item.end; ++index) {
                if (syntax.tokens[index].syntax.colon_role == ColonRole::RangeFor) {
                    end = index;
                    break;
                }
                if (objc_for && index > item.begin && syntax.is(index, "in"_str) &&
                    syntax.next_token(index) < item.end) {
                    auto previous = syntax.previous_token(index);
                    if (syntax.tokens[previous].source.kind == lexical::TokenKind::Identifier)
                        end = index;
                }
                auto pair = syntax.tokens[index].syntax.pair;
                if (pair != usize::MAX && pair > index) index = pair;
            }
            auto declaration = FormatStatement { .kind     = StatementKind::Expression,
                                                 .extent   = { item.begin, end },
                                                 .scope_id = group.scope_id };
            declaration_facts(
                syntax, declaration, end, end < item.end || group.control == ControlKind::Catch);
            if (declaration.kind != StatementKind::Declaration &&
                declaration.assignment_index != usize::MAX) {
                for (auto index = item.begin; index < declaration.assignment_index; ++index)
                    if ((syntax.is(index, "*"_str) || syntax.is(index, "&"_str) ||
                         syntax.is(index, "&&"_str)) &&
                        syntax.tokens[index].syntax.operator_role == OperatorRole::Unknown) {
                        syntax.protected_ranges.push(
                            { syntax.tokens[item.begin].source.begin,
                              syntax.tokens[declaration.assignment_index].source.begin });
                        break;
                    }
            }
        }
        if (kind != GroupKind::Parameters) continue;
        auto item_count = syntax.groups[group_id].items.len();
        for (auto item_id = usize {}; item_id < item_count; ++item_id) {
            auto item      = syntax.groups[group_id].items[item_id];
            auto parameter = FormatStatement { .extent   = { item.begin, item.end },
                                               .scope_id = syntax.groups[group_id].scope_id };
            declaration_facts(syntax, parameter, item.end, true);
            auto name = usize::MAX;
            if (parameter.kind == StatementKind::Declaration && parameter.name_index < item.end) {
                auto type = syntax.previous_token(parameter.name_index);
                while (type < syntax.tokens.len() && type >= item.begin &&
                       storage_word(syntax.text(type)))
                    type = syntax.previous_token(type);
                if (type < syntax.tokens.len() && type >= item.begin && ! syntax.is(type, "::"_str))
                    name = parameter.name_index;
            }
            syntax.groups[group_id].parameters.push({ name, parameter.assignment_index });
        }
    }
}

auto expression_binary(ref<str> text) -> bool {
    return text == "+"_str || text == "-"_str || text == "*"_str || text == "/"_str ||
           text == "%"_str || text == "&"_str || text == "|"_str || text == "^"_str ||
           text == "&&"_str || text == "||"_str || text == "=="_str || text == "!="_str ||
           text == "<"_str || text == ">"_str || text == "<="_str || text == ">="_str ||
           text == "<=>"_str || text == "<<"_str || text == ">>"_str;
}

class ExpressionParser {
    FormatSyntax& syntax_;
    Vec<bool>     parsed_groups_;

    auto protect(usize begin, usize end) -> void {
        if (begin < end)
            syntax_.protected_ranges.push(
                { syntax_.tokens[begin].source.begin, syntax_.tokens[end - usize(1)].source.end });
    }

    auto parse_group(usize id, usize parent, unsigned depth) -> void {
        if (depth >= 128 || id >= parsed_groups_.len() || parsed_groups_[id]) return;
        parsed_groups_[id] = true;
        const auto& group  = syntax_.groups[id];
        if (group.kind != GroupKind::Arguments && group.kind != GroupKind::Parameters &&
            group.kind != GroupKind::Initializer && group.kind != GroupKind::Control &&
            group.kind != GroupKind::Enumerators)
            return;
        for (const auto& item : group.items) parse(item.begin, item.end, parent, depth, true);
    }

    auto nested(usize index, usize parent, unsigned depth) -> usize {
        const auto& token = syntax_.tokens[index];
        auto        close = token.syntax.pair;
        if (close == usize::MAX || close <= index) return index;
        if (token.syntax.group_id != usize::MAX)
            parse_group(token.syntax.group_id, parent, depth + 1);
        else if ((syntax_.is(index, "("_str) && token.syntax.paren_spacing != ParenSpacing::Cast &&
                  token.syntax.paren_role != ParenRole::IndirectDeclarator) ||
                 (syntax_.is(index, "["_str) && token.syntax.square_role == SquareRole::Subscript))
            parse(index + usize(1), close, parent, depth + 1, true);
        return close;
    }

    auto chains(usize begin, usize end, usize parent, unsigned depth, bool expression) -> void {
        auto assignments = ExpressionChain { .extent        = { begin, end },
                                             .scope_id      = syntax_.tokens[begin].syntax.scope_id,
                                             .first_operand = begin };
        auto binary      = ExpressionChain { .extent        = { begin, end },
                                             .scope_id      = assignments.scope_id,
                                             .first_operand = begin };
        bool operand     = true;
        for (auto index = begin; index < end; ++index) {
            auto& token = syntax_.tokens[index];
            if (token.syntax.operator_name) continue;
            auto text = syntax_.text(index);
            if (token.syntax.pair != usize::MAX && token.syntax.pair > index) {
                auto cast = token.syntax.paren_spacing == ParenSpacing::Cast;
                index     = nested(index, parent, depth);
                operand   = cast;
                continue;
            }
            if (token.syntax.operator_role == OperatorRole::PointerReference) continue;
            if (assignment_operator(text)) {
                token.syntax.operator_role = OperatorRole::Assignment;
                assignments.operators.push(usize(index));
                if (! binary.operators.is_empty()) {
                    binary.extent.end = index;
                    syntax_.expressions.push(rstd::move(binary));
                }
                auto next = syntax_.next_token(index);
                binary    = ExpressionChain { .extent        = { next, end },
                                              .scope_id      = assignments.scope_id,
                                              .first_operand = next };
                operand   = true;
                continue;
            }
            if (expression_binary(text)) {
                auto ambiguous = text == "*"_str || text == "&"_str || text == "&&"_str;
                if (operand) {
                    auto next = syntax_.next_token(index);
                    if ((text == "+"_str || text == "-"_str || text == "*"_str ||
                         text == "&"_str) &&
                        (simple_atom(syntax_, next) || syntax_.is(next, "("_str)))
                        token.syntax.operator_role = OperatorRole::Unary;
                    continue;
                }
                if (ambiguous && ! expression && token.syntax.operator_role != OperatorRole::Binary)
                    continue;
                token.syntax.operator_role = OperatorRole::Binary;
                binary.operators.push(usize(index));
                operand = true;
            } else if (token.syntax.word_like || text == ")"_str || text == "]"_str)
                operand = false;
        }
        if (! assignments.operators.is_empty()) {
            auto statement = syntax_.tokens[begin].syntax.statement_id;
            if (statement < syntax_.statements.len()) {
                auto& owner = syntax_.statements[statement];
                if (owner.kind == StatementKind::Expression && owner.extent.begin == begin &&
                    end + usize(1) == owner.extent.end && syntax_.is(end, ";"_str) &&
                    assignments.operators.len() == usize(1)) {
                    auto index                = assignments.operators[usize {}];
                    owner.kind                = StatementKind::Assignment;
                    owner.assignment_index    = index;
                    owner.compound_assignment = ! syntax_.is(index, "="_str);
                }
            }
            syntax_.expressions.push(rstd::move(assignments));
        }
        if (! binary.operators.is_empty()) syntax_.expressions.push(rstd::move(binary));
    }

    auto parse(usize begin, usize end, usize parent, unsigned depth, bool expression) -> void {
        if (depth >= 128) return;
        while (begin < end && syntax_.tokens[begin].source.comment) ++begin;
        while (begin < end && (syntax_.tokens[end - usize(1)].source.comment ||
                               syntax_.is(end - usize(1), ";"_str)))
            --end;
        if (begin >= end || ! has_only_inline_template_protection(syntax_, begin, end)) return;
        for (auto index = begin; index < end; ++index)
            if (syntax_.tokens[index].source.comment) return;
        auto     question = usize::MAX, colon = usize::MAX, condition = begin;
        unsigned questions {};
        for (auto index = begin; index < end; ++index) {
            const auto& token = syntax_.tokens[index];
            if (token.syntax.operator_name) continue;
            auto pair = token.syntax.pair;
            if (pair != usize::MAX && pair > index) {
                index = pair;
                continue;
            }
            if (syntax_.is(index, ","_str) && questions == 0) {
                parse(begin, index, parent, depth + 1, expression);
                parse(index + usize(1), end, parent, depth + 1, expression);
                return;
            }
            if (token.syntax.colon_role == ColonRole::RangeFor) {
                parse(index + usize(1), end, parent, depth + 1, true);
                return;
            }
            if (question == usize::MAX && token.syntax.operator_role == OperatorRole::Assignment)
                condition = syntax_.next_token(index);
            if (syntax_.is(index, "?"_str)) {
                if (question == usize::MAX) question = index;
                ++questions;
            } else if (syntax_.is(index, ":"_str) &&
                       (token.syntax.colon_role == ColonRole::Unknown ||
                        token.syntax.colon_role == ColonRole::Conditional) &&
                       questions != 0) {
                if (--questions == 0 && colon == usize::MAX) colon = index;
            }
        }
        if (question == usize::MAX) {
            chains(begin, end, parent, depth, expression);
            return;
        }
        auto yes = syntax_.next_token(question), no = syntax_.next_token(colon);
        if (colon == usize::MAX || questions != 0 || condition >= question || yes >= colon ||
            no >= end) {
            protect(begin, end);
            return;
        }
        auto id = syntax_.conditionals.len();
        syntax_.conditionals.push(ConditionalExpression {
            .extent          = { condition, end },
            .question        = question,
            .colon           = colon,
            .condition_begin = condition,
            .true_begin      = yes,
            .false_begin     = no,
            .parent          = parent,
            .depth = parent == usize::MAX ? 0u : syntax_.conditionals[parent].depth + 1u });
        syntax_.tokens[question].syntax.operator_role    = OperatorRole::Conditional;
        syntax_.tokens[question].syntax.conditional_pair = colon;
        syntax_.tokens[colon].syntax.operator_role       = OperatorRole::Conditional;
        syntax_.tokens[colon].syntax.colon_role          = ColonRole::Conditional;
        syntax_.tokens[colon].syntax.conditional_pair    = question;
        parse(begin, question, id, depth + 1, expression);
        parse(yes, colon, id, depth + 1, true);
        parse(no, end, id, depth + 1, true);
    }

public:
    explicit ExpressionParser(FormatSyntax& syntax): syntax_(syntax) {
        for (auto index = usize {}; index < syntax.groups.len(); ++index)
            parsed_groups_.push(false);
    }

    auto run() -> void {
        for (const auto& statement : syntax_.statements) {
            if (! statement.simple || statement.body_open != usize::MAX ||
                statement.kind == StatementKind::Control ||
                statement.kind == StatementKind::CaseLabel ||
                statement.kind == StatementKind::Label ||
                statement.kind == StatementKind::BitField ||
                statement.kind == StatementKind::Function)
                continue;
            if (statement.scope_id != usize::MAX &&
                syntax_.tokens[statement.scope_id].syntax.block == BlockKind::Enum)
                continue;
            auto begin = statement.kind == StatementKind::Return
                             ? syntax_.next_token(statement.extent.begin)
                             : statement.extent.begin;
            parse(begin,
                  statement.extent.end,
                  usize::MAX,
                  0,
                  statement.kind != StatementKind::Expression);
        }
        for (const auto& field : syntax_.bit_fields)
            parse(field.width.begin, field.width.end, usize::MAX, 0, true);
        for (auto index = usize {}; index < syntax_.groups.len(); ++index)
            parse_group(index, usize::MAX, 0);
    }
};

auto annotate_pointer_evidence(FormatSyntax& syntax) -> void {
    for (auto index = usize {}; index < syntax.tokens.len(); ++index) {
        if (syntax.tokens[index].syntax.pointer_kind == PointerKind::None) continue;
        auto last = index;
        while (last + usize(1) < syntax.tokens.len() &&
               syntax.tokens[last + usize(1)].syntax.pointer_kind != PointerKind::None)
            ++last;
        auto evidence = PointerEvidence::None;
        auto before_name =
            index != usize {} &&
            syntax.tokens[index - usize(1)].source.kind == lexical::TokenKind::Identifier &&
            ! syntax.tokens[index - usize(1)].source.comment;
        auto after_name =
            last + usize(1) < syntax.tokens.len() &&
            syntax.tokens[last + usize(1)].source.kind == lexical::TokenKind::Identifier &&
            ! syntax.tokens[last + usize(1)].source.comment;
        auto before_space = index != usize {} && syntax.tokens[index - usize(1)].source.end !=
                                                     syntax.tokens[index].source.begin;
        auto after_space =
            last + usize(1) < syntax.tokens.len() &&
            syntax.tokens[last].source.end != syntax.tokens[last + usize(1)].source.begin;
        if (! syntax.overlaps(syntax.tokens[index].source.begin, syntax.tokens[last].source.end) &&
            (before_name || after_name) &&
            (! (before_name && after_name) || before_space != after_space))
            evidence = (before_name && before_space) || (after_name && ! after_space)
                           ? PointerEvidence::Right
                           : PointerEvidence::Left;
        syntax.pointer_chains.push(
            PointerChain { .extent = { index, last + usize(1) }, .alignment = evidence });
        index = last;
    }
}

auto annotate_access_labels(FormatSyntax& syntax) -> void {
    for (auto index = usize {}; index < syntax.tokens.len(); ++index) {
        const auto& token = syntax.tokens[index];
        auto        scope = token.syntax.scope_id;
        if (! token.syntax.access_label || scope == usize::MAX ||
            ! record(syntax.tokens[scope].syntax.block))
            continue;
        auto colon   = syntax.next_token(index);
        auto after   = colon + usize(1);
        auto row_end = syntax.tokens[colon].source.end;
        while (after < syntax.tokens.len() && syntax.tokens[after].source.comment &&
               ! contains_newline(syntax.text(row_end, syntax.tokens[after].source.begin))) {
            row_end = syntax.tokens[after].source.end;
            ++after;
        }
        auto label = AccessLabel {
            .extent        = { index, after },
            .record        = scope,
            .name_index    = index,
            .colon_index   = colon,
            .after_index   = after,
            .at_record_end = after == syntax.tokens[scope].syntax.pair,
            .next_access = after < syntax.tokens.len() && syntax.tokens[after].syntax.access_label,
            .comment_before = index != usize {} && syntax.tokens[index - usize(1)].source.comment,
            .comment_after  = after < syntax.tokens.len() && syntax.tokens[after].source.comment
        };
        for (auto previous = syntax.access_labels.len(); previous != usize {};) {
            const auto& candidate = syntax.access_labels[--previous];
            if (candidate.record != scope) continue;
            label.previous_access = candidate.extent.end == index;
            break;
        }
        auto prior = scope;
        while (prior + usize(1) < index && syntax.tokens[prior + usize(1)].source.comment &&
               ! contains_newline(syntax.text(syntax.tokens[prior].source.end,
                                              syntax.tokens[prior + usize(1)].source.begin)))
            ++prior;
        label.at_record_start = prior + usize(1) == index;
        if (index != usize {} && ! label.comment_before) {
            auto        previous   = index - usize(1);
            const auto& ended      = syntax.tokens[previous];
            label.completed_member = syntax.is(previous, ";"_str) && ended.syntax.scope_id == scope;
            if (syntax.is(previous, "}"_str) && ended.syntax.pair != usize::MAX &&
                syntax.tokens[ended.syntax.pair].syntax.scope_id == scope)
                label.completed_member = true;
        }
        syntax.access_labels.push(rstd::move(label));
    }
}

auto annotate_block_bodies(FormatSyntax& syntax) -> void {
    Vec<usize> parents;
    for (auto index = usize {}; index < syntax.tokens.len(); ++index) {
        const auto& token = syntax.tokens[index];
        if (! parents.is_empty() &&
            syntax.lambdas[parents[parents.len() - usize(1)]].body_close == index)
            (void)parents.pop();
        if (! syntax.is(index, "{"_str) || token.syntax.pair == usize::MAX) continue;
        auto close = token.syntax.pair;
        if (token.syntax.block == BlockKind::Lambda &&
            token.syntax.lambda_signature_begin != usize::MAX) {
            auto parent = parents.is_empty() ? usize::MAX : parents[parents.len() - usize(1)];
            auto id     = syntax.lambdas.len();
            syntax.lambdas.push(
                LambdaBody { .signature  = { token.syntax.lambda_signature_begin, index },
                             .body_open  = index,
                             .body_close = close,
                             .scope      = token.syntax.scope_id,
                             .parent     = parent });
            parents.push(usize(id));
        }
        if (token.syntax.block != BlockKind::Enum) continue;
        auto group                        = add_group(syntax, GroupKind::Enumerators, index, close);
        syntax.groups[group].header_begin = token.syntax.header_begin;
        auto safe = token.syntax.header_begin != usize::MAX &&
                    ! syntax.overlaps(token.source.begin, syntax.tokens[close].source.end);
        for (auto scan = token.syntax.header_begin; safe && scan < close; ++scan) {
            const auto& part = syntax.tokens[scan];
            if (part.source.comment || part.syntax.protected_text || syntax.is(scan, ";"_str) ||
                (scan != index && (syntax.is(scan, "{"_str) || syntax.is(scan, "}"_str))))
                safe = false;
        }
        Vec<usize> initializers;
        for (const auto& item : syntax.groups[group].items) {
            auto name = item.begin;
            while (name < item.end && syntax.tokens[name].source.comment) ++name;
            if (name >= item.end ||
                syntax.tokens[name].source.kind != lexical::TokenKind::Identifier ||
                syntax.tokens[name].syntax.protected_text) {
                safe = false;
                initializers.push(usize(usize::MAX));
                continue;
            }
            auto after = syntax.next_token(name);
            initializers.push(
                usize(after < item.end && syntax.is(after, "="_str) ? after : usize::MAX));
            if (after < item.end &&
                (! syntax.is(after, "="_str) || syntax.next_token(after) >= item.end)) {
                safe = false;
                break;
            }
        }
        syntax.groups[group].safe = syntax.groups[group].safe && safe;
        auto exported =
            token.syntax.header_begin < index && syntax.is(token.syntax.header_begin, "export"_str);
        syntax.enums.push(
            EnumBody { .header_begin   = token.syntax.header_begin,
                       .open           = index,
                       .close          = close,
                       .group_index    = group,
                       .safe           = safe,
                       .trailing_comma = syntax.is(syntax.previous_token(close), ","_str),
                       .exported       = exported,
                       .initializers   = rstd::move(initializers) });
    }
}

auto parse_source(const lexical::SourceFile& source,
                  slice<String>              whitespace_sensitive_macros,
                  bool                       objective_c) -> lexical::Result<FormatSyntax> {
    if (rstd::str_::from_utf8(source.contents()).is_err())
        return Err(lexical::Error::make("format source is not UTF-8"_str));
    auto sink  = FormatSink(source.snapshot.clone());
    auto lexed = lexical::lex_into(source, sink);
    if (lexed.is_err()) return Err(rstd::move(lexed).unwrap_err());
    auto syntax = sink.finish();
    collect_protection(syntax);
    if (! syntax.preserve_all)
        merge_whitespace_sensitive_macros(syntax, whitespace_sensitive_macros);
    pair_tokens(syntax);
    if (! syntax.preserve_all) {
        protect_constructs(syntax, false);
        annotate_operator_names(syntax);
        annotate_delimiters(syntax, objective_c);
        annotate_constraints(syntax);
        annotate_lambda_blocks(syntax);
        classify_blocks(syntax, objective_c, { usize {}, syntax.tokens.len() }, usize::MAX, 0);
        normalize_ranges(syntax.protected_ranges);
        annotate_nested_attributed_blocks(syntax);
        annotate_roles(syntax);
        annotate_casts(syntax);
        normalize_ranges(syntax.protected_ranges);
        annotate_module_statements(syntax);
        annotate_initializer_groups(syntax);
        annotate_scopes(syntax);
        parse_statements(syntax, usize {}, syntax.tokens.len(), 0);
        annotate_nested_lambdas(syntax);
        annotate_groups_and_expressions(syntax, objective_c);
        protect_constructs(syntax, true);
        for (auto& token : syntax.tokens)
            token.syntax.protected_text = syntax.overlaps(token.source.begin, token.source.end);
        for (auto& statement : syntax.statements) {
            auto end = statement.kind == StatementKind::CaseLabel ? statement.body_end
                                                                  : statement.extent.end;
            if (statement.simple &&
                ! has_only_inline_template_protection(syntax, statement.extent.begin, end))
                statement.simple = false;
        }
        annotate_block_bodies(syntax);
        ExpressionParser(syntax).run();
        normalize_ranges(syntax.protected_ranges);
        for (auto& token : syntax.tokens)
            token.syntax.protected_text = syntax.overlaps(token.source.begin, token.source.end);
        annotate_simple_blocks(syntax);
        annotate_pointer_evidence(syntax);
        annotate_access_labels(syntax);
    }
    annotate_directives(syntax);
    return Ok(rstd::move(syntax));
}

auto member_receiver_start(const FormatSyntax& syntax, usize close) -> usize {
    auto index = close;
    while (index < syntax.tokens.len()) {
        const auto& token = syntax.tokens[index].syntax;
        auto        pair  = token.pair;
        if (syntax.is(index, ")"_str) && pair < index) {
            if (syntax.tokens[pair].syntax.paren_role != ParenRole::Call) return pair;
            auto callee = syntax.previous_token(pair);
            if (callee >= pair) return pair;
            index = callee;
            continue;
        }
        if (syntax.is(index, "]"_str) && pair < index &&
            token.square_role == SquareRole::Subscript) {
            auto receiver = syntax.previous_token(pair);
            if (receiver >= pair) return pair;
            index = receiver;
            continue;
        }
        auto angle = token.template_closes != 0 ? pair : token.opaque_template_open;
        if (angle < index) {
            auto name = syntax.previous_token(angle);
            if (name >= angle) return angle;
            index = name;
            continue;
        }
        auto separator = syntax.previous_token(index);
        if (syntax.is(separator, "template"_str)) separator = syntax.previous_token(separator);
        if (! syntax.is(separator, "."_str) && ! syntax.is(separator, "->"_str) &&
            ! syntax.is(separator, "::"_str))
            break;
        auto receiver = syntax.previous_token(separator);
        if (receiver >= separator) return separator;
        if (syntax.is(separator, "::"_str) && ! syntax.is(receiver, ">"_str) &&
            ! syntax.is(receiver, ">>"_str) &&
            (! syntax.tokens[receiver].syntax.word_like ||
             syntax.tokens[receiver].syntax.expression_prefix))
            return separator;
        index = receiver;
    }
    return index;
}

} // namespace lito::frontend::format
