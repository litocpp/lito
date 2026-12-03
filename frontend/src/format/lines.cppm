export module lito.frontend.format:lines;

import rstd;
import lito.frontend.lexical;
import :style;
import :syntax;

using namespace rstd::prelude;
using namespace rstd::literals;

export namespace lito::frontend::format
{

enum class GapBreak
{
    Never,
    Soft,
    Hard
};

struct PlannedGap {
    TextRange      span;
    Option<String> replacement;
    GapBreak       breaking { GapBreak::Never };
    usize          indent {};
    usize          anchor { usize::MAX };
    usize          group { usize::MAX };
    usize          paired { usize::MAX };
    usize          indent_anchor { usize::MAX };
    usize          indent_offset {};
    unsigned       anchor_offset {};
    unsigned       flat_spaces { 1 };
    bool           editable {};
    bool           broken {};
    bool           member_access {};
};

struct PlannedLine {
    TokenRange extent;
    usize      width {};
    usize      scope_id { usize::MAX };
    unsigned   newlines_before {};
    bool       multiline_token {};
};

struct WhitespaceEdit {
    TextRange span;
    String    replacement;
};

struct PlannedGroup {
    usize base_indent {};
    usize continuation_indent {};
    usize base_anchor { usize::MAX };
    bool  after_open {};
    bool  before_close {};
    bool  hang_initializer {};
    bool  expanded {};
    bool  tried_next_line {};
};

struct PlannedLambda {
    usize signature { usize::MAX };
    usize open { usize::MAX };
    usize close { usize::MAX };
    usize scope { usize::MAX };
    usize outer_offset {};
};

struct LayoutPlan {
    Vec<PlannedGap>     gaps;
    Vec<PlannedLine>    lines;
    Vec<usize>          token_columns;
    Vec<usize>          token_lines;
    Vec<WhitespaceEdit> extra_edits;
    Vec<PlannedGroup>   groups;
    Vec<PlannedLambda>  lambdas;
    ref<str>            newline { "\n"_str };
};

auto layout_newlines(ref<str> text) -> unsigned {
    unsigned count {};
    for (auto index = usize {}; index < text.len(); ++index) {
        if (text[index] == u8('\r')) {
            ++count;
            if (index + usize(1) < text.len() && text[index + usize(1)] == u8('\n')) ++index;
        } else if (text[index] == u8('\n'))
            ++count;
    }
    return count;
}

auto advance_columns(ref<str> text, usize column, unsigned tab_width) -> usize {
    for (auto value : text.as_bytes()) {
        if (value == u8('\r') || value == u8('\n'))
            column = usize {};
        else if (value == u8('\t'))
            column += usize(tab_width) - column % usize(tab_width);
        else if ((value.to_primitive() & 0xc0) != 0x80)
            ++column;
    }
    return column;
}

auto append_layout_indent(String& output, usize columns, const FormatStyle& style) -> void {
    if (style.use_tab == UseTab::ForIndentation) {
        auto tabs = columns / usize(style.tab_width);
        for (auto count = usize {}; count < tabs; ++count) output.push_ascii('\t');
        columns = columns % usize(style.tab_width);
    }
    for (auto count = usize {}; count < columns; ++count) output.push_ascii(' ');
}

auto gap_text(const FormatSyntax& syntax, const PlannedGap& gap) -> ref<str> {
    return gap.replacement.is_some() ? gap.replacement->as_str()
                                     : syntax.text(gap.span.begin, gap.span.end);
}

auto set_gap_spaces(LayoutPlan& plan, usize index, unsigned spaces) -> void {
    auto text = String::make();
    for (unsigned count {}; count < spaces; ++count) text.push_ascii(' ');
    plan.gaps[index].replacement = Some(rstd::move(text));
    plan.gaps[index].broken      = false;
    plan.gaps[index].flat_spaces = spaces;
}

auto set_gap_break(LayoutPlan&        plan,
                   usize              index,
                   usize              columns,
                   const FormatStyle& style,
                   unsigned           count = 1) -> void {
    auto text = String::make();
    for (unsigned line {}; line < count; ++line) text.push_str(plan.newline);
    append_layout_indent(text, columns, style);
    plan.gaps[index].replacement = Some(rstd::move(text));
    plan.gaps[index].broken      = true;
}

auto rebuild_lines(const FormatSyntax& syntax, LayoutPlan& plan, const FormatStyle& style) -> void {
    plan.lines.clear();
    plan.token_columns.clear();
    plan.token_lines.clear();
    auto     column = usize {};
    auto     begin  = usize {};
    unsigned preceding {};
    bool     multiline_token {};
    for (auto index = usize {}; index < syntax.tokens.len(); ++index) {
        auto gap   = gap_text(syntax, plan.gaps[index]);
        auto count = layout_newlines(gap);
        if (count != 0 && index != begin) {
            plan.lines.push(PlannedLine {
                .extent          = { begin, index },
                .width           = column,
                .scope_id        = syntax.tokens[begin].syntax.scope_id,
                .newlines_before = preceding,
                .multiline_token = multiline_token,
            });
            begin           = index;
            preceding       = count;
            multiline_token = false;
        }
        column = advance_columns(gap, column, style.tab_width);
        plan.token_columns.push(usize(column));
        plan.token_lines.push(usize(plan.lines.len()));
        auto token_text = syntax.text(index);
        multiline_token |= layout_newlines(token_text) != 0;
        column = advance_columns(token_text, column, style.tab_width);
    }
    if (begin < syntax.tokens.len())
        plan.lines.push(PlannedLine {
            .extent          = { begin, syntax.tokens.len() },
            .width           = column,
            .scope_id        = syntax.tokens[begin].syntax.scope_id,
            .newlines_before = preceding,
            .multiline_token = multiline_token,
        });
}

auto continuation_column(const LayoutPlan& plan, usize index) -> usize {
    const auto& gap = plan.gaps[index];
    return gap.anchor != index && gap.anchor < plan.token_columns.len()
               ? plan.token_columns[gap.anchor] + usize(gap.anchor_offset)
               : gap.indent;
}

auto template_list(const FormatGroup& group) -> bool {
    return group.kind == GroupKind::TemplateArguments ||
           group.kind == GroupKind::TemplateParameters;
}

auto group_one_per_line(const FormatGroup& group, const FormatStyle& style) -> bool {
    if (group.kind == GroupKind::Inheritance) return true;
    if (group.kind == GroupKind::Control && group.control == ControlKind::For) return true;
    if (group.kind == GroupKind::Arguments || group.kind == GroupKind::TemplateArguments)
        return ! style.bin_pack_arguments;
    if (group.kind == GroupKind::Parameters || group.kind == GroupKind::TemplateParameters)
        return style.bin_pack_parameters != ParameterPacking::BinPack;
    if (group.kind == GroupKind::ConstructorInitializers)
        return style.pack_constructor_initializers != ConstructorPacking::BinPack ||
               style.break_constructor_initializers == ConstructorBreak::BeforeComma;
    return group.kind == GroupKind::Initializer &&
           (group.trailing_separator() || style.braced_list_style == BracedListStyle::Block ||
            ! style.bin_pack_arguments);
}

auto group_next_line(const FormatGroup& group, const FormatStyle& style) -> bool {
    if (group.kind == GroupKind::Parameters)
        return style.allow_all_parameters_of_declaration_on_next_line &&
               style.bin_pack_parameters != ParameterPacking::AlwaysOnePerLine;
    if (group.kind == GroupKind::ConstructorInitializers)
        return style.pack_constructor_initializers == ConstructorPacking::NextLine ||
               style.pack_constructor_initializers == ConstructorPacking::NextLineOnly;
    return (group.kind == GroupKind::Arguments ||
            (group.kind == GroupKind::Initializer && ! group.trailing_separator())) &&
           style.allow_all_arguments_on_next_line;
}

auto token_range_width(const FormatSyntax& syntax,
                       const LayoutPlan&   plan,
                       TokenRange          extent,
                       const FormatStyle&  style,
                       bool                require_flat) -> Option<usize> {
    auto width = usize {};
    for (auto index = extent.begin; index < extent.end; ++index) {
        if (syntax.tokens[index].source.comment || layout_newlines(syntax.text(index)) != 0)
            return None();
        if (index != extent.begin) {
            const auto& gap = plan.gaps[index];
            if (require_flat && gap.breaking == GapBreak::Hard) return None();
            if (gap.editable)
                width += usize(gap.flat_spaces);
            else {
                auto fixed = gap_text(syntax, gap);
                if (layout_newlines(fixed) != 0) return None();
                width = advance_columns(fixed, width, style.tab_width);
            }
        }
        width = advance_columns(syntax.text(index), width, style.tab_width);
    }
    return Some(width);
}

auto group_content_width(const FormatSyntax& syntax,
                         const LayoutPlan&   plan,
                         const FormatGroup&  group,
                         const FormatStyle&  style,
                         bool                include_close,
                         bool                require_flat) -> Option<usize> {
    if (group.items.is_empty() || group.close >= syntax.tokens.len()) return None();
    auto first = group.items[usize {}].begin;
    if (first >= group.close) return None();
    auto end = group.close + usize(include_close ? 1 : 0);
    return token_range_width(syntax, plan, { first, end }, style, require_flat);
}

auto group_flat_width(const FormatSyntax& syntax,
                      const LayoutPlan&   plan,
                      const FormatGroup&  group,
                      const FormatStyle&  style,
                      bool                include_close = true) -> Option<usize> {
    return group_content_width(syntax, plan, group, style, include_close, true);
}

auto group_unwrapped_width(const FormatSyntax& syntax,
                           const LayoutPlan&   plan,
                           const FormatGroup&  group,
                           const FormatStyle&  style) -> Option<usize> {
    return group_content_width(syntax, plan, group, style, true, false);
}

auto closing_punctuation_end(const FormatSyntax& syntax, const LayoutPlan& plan, usize end)
    -> usize {
    while (end < syntax.tokens.len() && ! plan.gaps[end].broken &&
           (syntax.is(end, ")"_str) || syntax.is(end, "]"_str) || syntax.is(end, ";"_str) ||
            syntax.is(end, ","_str) || syntax.is(end, "}"_str)))
        ++end;
    return end;
}

auto group_next_line_width(const FormatSyntax& syntax,
                           const LayoutPlan&   plan,
                           usize               group_index,
                           const FormatStyle&  style) -> Option<usize> {
    const auto& group = syntax.groups[group_index];
    if (group.kind == GroupKind::Arguments && ! group.items.is_empty()) {
        auto last  = group.items[group.items.len() - usize(1)];
        auto close = last.end - usize(1);
        if (syntax.tokens[last.begin].syntax.square_role == SquareRole::Capture &&
            syntax.tokens[close].syntax.lambda_signature_begin == last.begin) {
            auto open = syntax.tokens[close].syntax.pair;
            if (open < close && plan.token_lines[open] != plan.token_lines[close])
                return token_range_width(
                    syntax, plan, { group.items[usize {}].begin, open + usize(1) }, style, true);
        }
    }
    auto separate_close = plan.groups[group_index].before_close &&
                          group.close < syntax.tokens.len() && plan.gaps[group.close].editable;
    auto condition      = group.if_condition_close;
    if (! separate_close && condition < syntax.tokens.len() &&
        plan.token_lines[group.close] == plan.token_lines[condition]) {
        auto end = condition + usize(1);
        if (syntax.is(end, "{"_str) && ! plan.gaps[end].broken) ++end;
        return token_range_width(syntax, plan, { group.items[usize {}].begin, end }, style, true);
    }
    if (! separate_close &&
        (group.kind == GroupKind::Arguments || group.kind == GroupKind::Initializer)) {
        auto end = closing_punctuation_end(syntax, plan, group.close + usize(1));
        if (end > group.close + usize(1))
            return token_range_width(
                syntax, plan, { group.items[usize {}].begin, end }, style, true);
    }
    if (! separate_close && group.kind == GroupKind::Parameters &&
        group.close < plan.token_lines.len()) {
        auto end = plan.lines[plan.token_lines[group.close]].extent.end;
        if (end > group.close + usize(1))
            return token_range_width(
                syntax, plan, { group.items[usize {}].begin, end }, style, true);
    }
    if (group.kind == GroupKind::ConstructorInitializers &&
        group.close + usize(1) < syntax.tokens.len() &&
        syntax.tokens[group.close].syntax.pair == group.close + usize(1) &&
        ! plan.gaps[group.close + usize(1)].broken)
        return token_range_width(
            syntax, plan, { group.items[usize {}].begin, group.close + usize(2) }, style, true);
    return group_flat_width(syntax, plan, group, style, ! separate_close);
}

auto argument_items_fit(const FormatSyntax& syntax,
                        const LayoutPlan&   plan,
                        const FormatGroup&  group,
                        usize               column,
                        const FormatStyle&  style) -> bool {
    for (const auto& item : group.items) {
        auto width =
            token_range_width(syntax, plan, { item.begin, item.end + usize(1) }, style, true);
        if (width.is_none() || column + *width > usize(style.column_limit)) return false;
    }
    return true;
}

auto can_align_arguments(const FormatSyntax& syntax,
                         const LayoutPlan&   plan,
                         usize               group_index,
                         const FormatStyle&  style) -> bool {
    const auto& group = syntax.groups[group_index];
    if (group.kind != GroupKind::Arguments || style.bin_pack_arguments ||
        ! style.align_after_open_bracket || group.items.len() < usize(2) ||
        style.column_limit == 0 || plan.groups[group_index].after_open)
        return false;
    auto first = group.items[usize {}].begin;
    if (plan.gaps[first].broken || plan.token_lines[first] != plan.token_lines[group.open])
        return false;
    return argument_items_fit(syntax, plan, group, plan.token_columns[first], style);
}

auto prefer_hanging_pair(const FormatSyntax& syntax,
                         const LayoutPlan&   plan,
                         usize               group_index,
                         const FormatStyle&  style) -> bool {
    const auto& group = syntax.groups[group_index];
    return group.items.len() == usize(2) && can_align_arguments(syntax, plan, group_index, style);
}

auto prefer_hanging_initializer(const FormatSyntax& syntax,
                                const LayoutPlan&   plan,
                                usize               index,
                                const FormatStyle&  style) -> bool {
    const auto& group = syntax.groups[index];
    if (! plan.groups[index].hang_initializer || group.items.len() < usize(2) ||
        group.items.len() > usize(3) || style.column_limit == 0)
        return false;
    auto first = group.items[usize {}].begin;
    if (plan.gaps[first].broken || plan.token_lines[first] != plan.token_lines[group.open])
        return false;
    if (group.items.len() > usize(2) && group_next_line(group, style) &&
        syntax.is(group.close + usize(1), ")"_str)) {
        auto end    = closing_punctuation_end(syntax, plan, group.close + usize(1));
        auto packed = token_range_width(syntax, plan, { first, end }, style, true);
        if (packed.is_some() &&
            plan.groups[index].continuation_indent + *packed <= usize(style.column_limit))
            return false;
    }
    auto width  = group_next_line_width(syntax, plan, index, style);
    auto column = plan.token_columns[first];
    return width.is_some() && column + *width > usize(style.column_limit) &&
           argument_items_fit(syntax, plan, group, column, style);
}

auto before_list_comma(const FormatGroup& group, const FormatStyle& style) -> bool {
    return group.kind == GroupKind::ConstructorInitializers
               ? style.break_constructor_initializers == ConstructorBreak::BeforeComma
               : group.kind == GroupKind::Inheritance &&
                     style.break_inheritance_list == InheritanceBreak::BeforeComma;
}

auto after_list_colon(const FormatGroup& group, const FormatStyle& style) -> bool {
    return group.kind == GroupKind::ConstructorInitializers
               ? style.break_constructor_initializers == ConstructorBreak::AfterColon
               : group.kind == GroupKind::Inheritance &&
                     style.break_inheritance_list == InheritanceBreak::AfterColon;
}

auto break_list_leading(const FormatSyntax& syntax,
                        LayoutPlan&         plan,
                        usize               group_index,
                        const FormatStyle&  style) -> void {
    const auto& group = syntax.groups[group_index];
    auto&       state = plan.groups[group_index];
    if (group.kind == GroupKind::Inheritance &&
        style.break_inheritance_list == InheritanceBreak::AfterComma) {
        state.expanded = true;
        return;
    }
    auto index = after_list_colon(group, style) ? group.items[usize {}].begin : group.open;
    if (index < syntax.tokens.len() && plan.gaps[index].editable)
        set_gap_break(plan, index, state.continuation_indent, style);
    state.expanded = true;
    rebuild_lines(syntax, plan, style);
}

auto refresh_lambda_indents(const FormatSyntax& syntax, LayoutPlan& plan, const FormatStyle& style)
    -> bool {
    auto changed = false;
    for (const auto& lambda : plan.lambdas) {
        auto desired = lambda.outer_offset;
        if (style.lambda_body_indentation == LambdaIndentation::Signature &&
            lambda.signature < plan.token_lines.len()) {
            auto line = plan.token_lines[lambda.signature];
            desired   = plan.token_columns[plan.lines[line].extent.begin];
        } else if (lambda.scope < syntax.tokens.len())
            desired += plan.gaps[lambda.scope].indent;
        auto wrapping = style.effective_brace_wrapping();
        if (wrapping.before_lambda_body && wrapping.indent_braces && plan.gaps[lambda.open].broken)
            desired += usize(style.indent_width);
        auto current = plan.gaps[lambda.open].indent;
        if (current == desired) continue;
        auto increase = current < desired;
        auto delta    = increase ? desired - current : current - desired;
        for (auto index = lambda.open; index <= lambda.close; ++index) {
            auto& gap  = plan.gaps[index];
            gap.indent = increase              ? gap.indent + delta
                         : gap.indent >= delta ? gap.indent - delta
                                               : usize {};
            if (! gap.editable || ! gap.broken) continue;
            auto original = gap_text(syntax, gap);
            auto column   = advance_columns(original, usize {}, style.tab_width);
            auto target   = increase ? column + delta : column >= delta ? column - delta : usize {};
            set_gap_break(plan, index, target, style, layout_newlines(original));
        }
        changed = true;
        rebuild_lines(syntax, plan, style);
    }
    return changed;
}

auto refresh_group_indents(const FormatSyntax& syntax, LayoutPlan& plan, const FormatStyle& style)
    -> bool {
    auto changed = false;
    for (auto index = usize {}; index < syntax.groups.len(); ++index) {
        const auto& group = syntax.groups[index];
        auto&       state = plan.groups[index];
        if (! group.safe || group.open >= plan.token_lines.len() || group.items.is_empty() ||
            (group.kind != GroupKind::Arguments && group.kind != GroupKind::Parameters &&
             group.kind != GroupKind::Control && group.kind != GroupKind::Initializer &&
             ! template_list(group)))
            continue;
        auto line   = plan.token_lines[group.open];
        auto first  = plan.lines[line].extent.begin;
        auto anchor = state.base_anchor < syntax.tokens.len() ? state.base_anchor : first;
        auto owner  = plan.gaps[first].group;
        if (owner < syntax.groups.len() &&
            syntax.tokens[first].syntax.colon_role == ColonRole::Constructor &&
            ! syntax.groups[owner].items.is_empty()) {
            auto item = syntax.groups[owner].items[usize {}];
            if (item.begin <= group.open && group.close < item.end) anchor = item.begin;
        }
        auto base  = plan.token_columns[anchor];
        auto width = state.continuation_indent - state.base_indent;
        changed |= state.base_indent != base;
        state.base_indent         = base;
        state.continuation_indent = base + width;
        for (const auto& item : group.items) {
            if (item.begin >= group.close || item.begin >= syntax.tokens.len()) continue;
            auto& gap = plan.gaps[item.begin];
            if (gap.group != index) continue;
            gap.indent = state.continuation_indent;
            if (gap.editable && gap.broken)
                set_gap_break(plan, item.begin, continuation_column(plan, item.begin), style);
        }
        if (group.close < syntax.tokens.len()) plan.gaps[group.close].indent = base;
    }
    return changed;
}

auto refresh_expression_indents(const FormatSyntax& syntax,
                                LayoutPlan&         plan,
                                const FormatStyle&  style) -> bool {
    auto changed = false;
    for (auto index = usize {}; index < syntax.tokens.len(); ++index) {
        auto& gap    = plan.gaps[index];
        auto  indent = usize::MAX;
        if (gap.indent_anchor < plan.token_lines.len()) {
            auto line = plan.token_lines[gap.indent_anchor];
            indent    = plan.token_columns[plan.lines[line].extent.begin] + gap.indent_offset;
            changed |= gap.indent != indent;
            gap.indent = indent;
        } else if (gap.anchor < plan.token_columns.len())
            indent = continuation_column(plan, index);
        if (indent == usize::MAX) continue;
        auto original = gap_text(syntax, gap);
        if (gap.editable && gap.broken &&
            advance_columns(original, usize {}, style.tab_width) != indent) {
            set_gap_break(plan, index, indent, style, layout_newlines(original));
            changed = true;
            rebuild_lines(syntax, plan, style);
        }
    }
    return changed;
}

auto sync_group_closes(const FormatSyntax& syntax, LayoutPlan& plan, const FormatStyle& style)
    -> void {
    for (auto index = usize {}; index < syntax.groups.len(); ++index) {
        const auto& group = syntax.groups[index];
        const auto& state = plan.groups[index];
        if (! group.safe || ! state.before_close || group.items.is_empty() ||
            group.close >= syntax.tokens.len())
            continue;
        auto first = group.items[usize {}].begin;
        if (first < group.close && plan.gaps[first].broken && plan.gaps[group.close].editable)
            set_gap_break(plan, group.close, state.base_indent, style);
    }
}

auto refresh_layout_indents(const FormatSyntax& syntax, LayoutPlan& plan, const FormatStyle& style)
    -> void {
    auto passes = syntax.groups.len() + syntax.expressions.len() + syntax.conditionals.len() +
                  plan.lambdas.len() + usize(1);
    for (auto pass = usize {}; pass < passes; ++pass) {
        rebuild_lines(syntax, plan, style);
        auto changed = refresh_lambda_indents(syntax, plan, style);
        changed |= refresh_group_indents(syntax, plan, style);
        rebuild_lines(syntax, plan, style);
        changed |= refresh_expression_indents(syntax, plan, style);
        sync_group_closes(syntax, plan, style);
        if (! changed) break;
    }
    rebuild_lines(syntax, plan, style);
}

auto break_after_group_open(const FormatSyntax& syntax,
                            LayoutPlan&         plan,
                            usize               group_index,
                            const FormatStyle&  style) -> void {
    const auto& group = syntax.groups[group_index];
    auto&       state = plan.groups[group_index];
    auto        first = group.items[usize {}].begin;
    for (auto index = group.open + usize(1); index < group.close; ++index) {
        auto& gap = plan.gaps[index];
        if (gap.group != group_index) continue;
        gap.anchor = usize::MAX;
        gap.indent = state.continuation_indent;
        if (gap.editable && gap.broken) set_gap_break(plan, index, gap.indent, style);
    }
    set_gap_break(plan, first, state.continuation_indent, style);
    state.expanded = true;
}

auto break_group(const FormatSyntax& syntax,
                 LayoutPlan&         plan,
                 usize               group_index,
                 usize               chosen,
                 const FormatStyle&  style) -> void {
    if (group_index >= syntax.groups.len()) return;
    const auto& group = syntax.groups[group_index];
    if (! group.safe || group.items.is_empty()) return;
    auto list =
        group.kind == GroupKind::ConstructorInitializers || group.kind == GroupKind::Inheritance;
    if (list) break_list_leading(syntax, plan, group_index, style);
    auto& state    = plan.groups[group_index];
    auto  all_next = group_next_line(group, style) && ! state.tried_next_line &&
                     ! prefer_hanging_pair(syntax, plan, group_index, style) &&
                     ! prefer_hanging_initializer(syntax, plan, group_index, style);
    if (all_next && group.items[usize {}].begin < plan.gaps.len()) {
        state.tried_next_line = true;
        auto first            = group.items[usize {}].begin;
        auto width            = group_next_line_width(syntax, plan, group_index, style);
        auto constructor      = group.kind == GroupKind::ConstructorInitializers;
        auto indent =
            constructor ? plan.token_columns[first] : plan.groups[group_index].continuation_indent;
        if (width.is_some() &&
            (style.column_limit == 0 || indent + *width <= usize(style.column_limit))) {
            if (state.hang_initializer && state.before_close &&
                ! style.break_before_close_bracket_braced_list && plan.gaps[group.close].editable &&
                ! plan.gaps[group.close].broken && syntax.is(group.close + usize(1), ")"_str)) {
                auto end    = closing_punctuation_end(syntax, plan, group.close + usize(1));
                auto packed = token_range_width(syntax, plan, { first, end }, style, true);
                if (packed.is_some() &&
                    (style.column_limit == 0 || indent + *packed <= usize(style.column_limit)))
                    state.before_close = false;
            }
            if (plan.gaps[first].editable) {
                if (constructor && ! after_list_colon(group, style))
                    set_gap_spaces(plan, first, 1);
                else if (! constructor)
                    break_after_group_open(syntax, plan, group_index, style);
            }
            for (auto separator : group.separators)
                if (before_list_comma(group, style) && plan.gaps[separator].editable)
                    set_gap_spaces(plan, separator, 0);
            for (auto item = usize(1); item < group.items.len(); ++item) {
                auto index = group.items[item].begin;
                if (plan.gaps[index].editable && plan.gaps[index].breaking != GapBreak::Hard)
                    set_gap_spaces(plan, index, 1);
            }
            return;
        }
    }
    if (! group_one_per_line(group, style)) return;
    if (group.kind == GroupKind::Parameters && ! state.expanded && style.column_limit != 0) {
        auto first = group.items[usize {}].begin;
        if (plan.gaps[first].editable && ! plan.gaps[first].broken) {
            auto limit  = usize(style.column_limit);
            auto column = plan.token_columns[first];
            if (column > state.continuation_indent)
                for (const auto& item : group.items) {
                    auto width = token_range_width(syntax, plan, item, style, true);
                    if (width.is_some() && column + *width >= limit &&
                        state.continuation_indent + *width < limit) {
                        break_after_group_open(syntax, plan, group_index, style);
                        break;
                    }
                }
        }
    }
    auto block_initializer =
        group.kind == GroupKind::Initializer && style.braced_list_style == BracedListStyle::Block;
    if (block_initializer && ! state.hang_initializer) {
        auto first = group.items[usize {}].begin;
        if (plan.gaps[first].editable) set_gap_break(plan, first, plan.gaps[first].indent, style);
    }
    for (auto item = usize(1); item < group.items.len(); ++item) {
        auto index = before_list_comma(group, style) && item - usize(1) < group.separators.len()
                         ? group.separators[item - usize(1)]
                         : group.items[item].begin;
        if (plan.gaps[index].editable)
            set_gap_break(plan, index, continuation_column(plan, index), style);
    }
    if (block_initializer && ! state.hang_initializer && group.close < syntax.tokens.len() &&
        plan.gaps[group.close].editable)
        set_gap_break(plan, group.close, plan.gaps[group.close].indent, style);
    (void)chosen;
}

auto pending_list(const FormatSyntax& syntax,
                  const LayoutPlan&   plan,
                  usize               token,
                  const FormatStyle&  style) -> usize {
    auto result = usize::MAX;
    for (auto index = usize {}; index < syntax.groups.len(); ++index) {
        const auto& group    = syntax.groups[index];
        auto        selected = group.kind == GroupKind::Inheritance ||
                               (group.kind == GroupKind::ConstructorInitializers &&
                                style.pack_constructor_initializers != ConstructorPacking::BinPack);
        if (group.safe && selected && group.open <= token && token < group.close &&
            plan.gaps[group.open].editable && ! plan.groups[index].expanded)
            result = index;
    }
    return result;
}

auto expand_long_lambda(const FormatSyntax& syntax, LayoutPlan& plan, const FormatStyle& style)
    -> bool {
    for (const auto& lambda : plan.lambdas) {
        if (plan.gaps[lambda.close].broken ||
            plan.token_lines[lambda.signature] != plan.token_lines[lambda.close] ||
            plan.token_columns[lambda.close] +
                    advance_columns(syntax.text(lambda.close), usize {}, style.tab_width) <=
                usize(style.column_limit))
            continue;
        auto base = plan.gaps[lambda.open].indent;
        if (style.effective_brace_wrapping().before_lambda_body &&
            plan.gaps[lambda.open].editable) {
            set_gap_break(plan, lambda.open, base, style);
            plan.gaps[lambda.open].breaking = GapBreak::Hard;
        }
        auto first = lambda.open + usize(1);
        if (first < lambda.close && plan.gaps[first].editable) {
            set_gap_break(plan, first, base + usize(style.indent_width), style);
            plan.gaps[first].breaking = GapBreak::Hard;
        }
        if (plan.gaps[lambda.close].editable) {
            set_gap_break(plan, lambda.close, base, style);
            plan.gaps[lambda.close].breaking = GapBreak::Hard;
            return true;
        }
    }
    return false;
}

auto fitting_expression_break(const LayoutPlan&  plan,
                              usize              line_index,
                              usize              group_open,
                              usize              end_column,
                              const FormatStyle& style) -> Option<usize> {
    const auto& line    = plan.lines[line_index];
    auto        fitting = Option<usize> {};
    for (auto index = line.extent.begin + usize(1); index < group_open; ++index) {
        const auto& gap = plan.gaps[index];
        if (! gap.editable || gap.broken || gap.breaking != GapBreak::Soft ||
            gap.group != usize::MAX || gap.paired != usize::MAX || gap.member_access ||
            (gap.indent_anchor == usize::MAX && gap.anchor >= index))
            continue;
        auto remaining = end_column - plan.token_columns[index];
        if (continuation_column(plan, index) + remaining <= usize(style.column_limit))
            fitting = Some(usize(index));
    }
    return fitting;
}

auto fitting_return_break(const FormatSyntax& syntax,
                          const LayoutPlan&   plan,
                          usize               line_index,
                          const FormatStyle&  style) -> Option<usize> {
    const auto& line  = plan.lines[line_index];
    auto        limit = usize(style.column_limit);
    for (auto index = line.extent.begin + usize(1); index < line.extent.end; ++index) {
        const auto& gap = plan.gaps[index];
        if (syntax.tokens[index].syntax.arrow_role != ArrowRole::TrailingReturn || ! gap.editable ||
            gap.broken || gap.breaking != GapBreak::Soft)
            continue;
        auto prefix    = plan.token_columns[index] - usize(gap.flat_spaces);
        auto suffix    = line.width - plan.token_columns[index];
        auto qualifier = syntax.previous_token(index);
        auto owner     = syntax.tokens[index].syntax.statement_id;
        if (style.align_after_open_bracket && owner < syntax.statements.len() &&
            (syntax.is(qualifier, "&"_str) || syntax.is(qualifier, "&&"_str))) {
            auto id = syntax.statements[owner].parameters_group;
            if (id < syntax.groups.len()) {
                const auto& group = syntax.groups[id];
                if (group.safe && group_one_per_line(group, style) &&
                    group.items.len() > usize(1) && plan.token_lines[group.open] == line_index &&
                    ! plan.groups[id].after_open) {
                    auto column = plan.token_columns[group.items[usize {}].begin];
                    auto last   = group.items[group.items.len() - usize(1)].begin;
                    auto width =
                        token_range_width(syntax, plan, { last, line.extent.end }, style, true);
                    if (width.is_some() && column + *width <= limit &&
                        argument_items_fit(syntax, plan, group, column, style))
                        continue;
                }
            }
        }
        if (prefix <= limit && continuation_column(plan, index) + suffix <= limit)
            return Some(index);
    }
    return None();
}

auto wrap_single_argument_expression(const FormatSyntax& syntax,
                                     LayoutPlan&         plan,
                                     usize               group_index,
                                     usize               line_index,
                                     const FormatStyle&  style) -> bool {
    const auto& group = syntax.groups[group_index];
    if (group.kind != GroupKind::Arguments || group.items.len() != usize(1)) return false;
    auto        item = group.items[usize {}];
    const auto& line = plan.lines[line_index];
    if (line.multiline_token || group.close >= line.extent.end) return false;
    auto limit = usize(style.column_limit);
    for (const auto& expression : syntax.expressions) {
        if (expression.extent.begin != item.begin || expression.extent.end != item.end ||
            expression.operators.len() != usize(1))
            continue;
        auto op = expression.operators[usize {}];
        if (syntax.tokens[op].syntax.operator_role != OperatorRole::Binary) continue;
        auto index =
            style.break_before_binary_operators == BinaryOperatorBreak::None ? op + usize(1) : op;
        const auto& gap = plan.gaps[index];
        if (! gap.editable || gap.broken || gap.breaking != GapBreak::Soft ||
            gap.group != usize::MAX || gap.paired != usize::MAX)
            continue;
        auto column = plan.token_columns[index];
        auto indent = continuation_column(plan, index);
        if (column - usize(gap.flat_spaces) > limit || indent + line.width - column > limit)
            continue;
        set_gap_break(plan, index, indent, style);
        return true;
    }
    return false;
}

auto pending_parameter_group(const FormatSyntax& syntax,
                             const LayoutPlan&   plan,
                             usize               line_index,
                             const FormatStyle&  style) -> Option<usize> {
    for (auto id = usize {}; id < syntax.groups.len(); ++id) {
        const auto& group = syntax.groups[id];
        if (group.kind != GroupKind::Parameters || ! group.safe || group.items.len() < usize(2) ||
            ! group_one_per_line(group, style) || plan.token_lines[group.open] != line_index ||
            plan.token_columns[group.open] >= usize(style.column_limit))
            continue;
        for (auto item = usize(1); item < group.items.len(); ++item) {
            auto        index = group.items[item].begin;
            const auto& gap   = plan.gaps[index];
            if (plan.token_lines[index] == line_index && gap.group == id && gap.editable &&
                ! gap.broken && gap.breaking == GapBreak::Soft)
                return Some(id);
        }
    }
    return None();
}

auto wrap_declarator_name(const FormatSyntax& syntax,
                          LayoutPlan&         plan,
                          usize               group_id,
                          usize               line_index,
                          const FormatStyle&  style) -> bool {
    const auto& group = syntax.groups[group_id];
    auto        owner = syntax.tokens[group.open].syntax.statement_id;
    if (group.items.len() < usize(3) || owner >= syntax.statements.len() ||
        style.break_after_return_type != ReturnTypeBreakStyle::Automatic)
        return false;
    const auto& statement = syntax.statements[owner];
    const auto& line      = plan.lines[line_index];
    auto        name      = statement.name_index;
    if (statement.kind != StatementKind::Function || name <= line.extent.begin ||
        name >= group.open || syntax.is(name - usize(1), "::"_str) ||
        syntax.is(name - usize(1), "~"_str))
        return false;
    const auto& gap = plan.gaps[name];
    if (! gap.editable || gap.broken || gap.breaking != GapBreak::Soft) return false;
    auto limit  = usize(style.column_limit);
    auto indent = continuation_column(plan, name);
    auto column = plan.token_columns[name];
    if (column <= indent + usize(style.continuation_indent_width) + usize(gap.flat_spaces) ||
        column - usize(gap.flat_spaces) > limit)
        return false;
    if (indent + line.width - column > limit) {
        if (group.items.len() < usize(4)) return false;
        auto arrow = group.close + usize(1);
        while (arrow < line.extent.end &&
               syntax.tokens[arrow].syntax.arrow_role != ArrowRole::TrailingReturn)
            ++arrow;
        if (arrow >= line.extent.end) return false;
        const auto& arrow_gap    = plan.gaps[arrow];
        auto        arrow_column = plan.token_columns[arrow];
        if (! arrow_gap.editable || arrow_gap.broken || arrow_gap.breaking != GapBreak::Soft ||
            indent + arrow_column - usize(arrow_gap.flat_spaces) - column > limit ||
            continuation_column(plan, arrow) + line.width - arrow_column > limit)
            return false;
        set_gap_break(plan, arrow, continuation_column(plan, arrow), style);
    }
    set_gap_break(plan, name, indent, style);
    return true;
}

auto pending_one_per_line_list(const FormatSyntax& syntax,
                               const LayoutPlan&   plan,
                               usize               line,
                               const FormatStyle&  style) -> usize {
    auto outer = usize::MAX;
    for (auto id = usize {}; id < syntax.groups.len(); ++id) {
        const auto& group  = syntax.groups[id];
        auto        angles = template_list(group);
        if (! group.safe || (group.kind != GroupKind::Initializer && ! angles) ||
            group.items.len() < usize(2) || ! group_one_per_line(group, style) ||
            plan.token_lines[group.open] != line ||
            plan.token_lines[group.close - usize(1)] != line ||
            plan.token_columns[group.open] >= usize(style.column_limit) ||
            (outer < syntax.groups.len() && syntax.groups[outer].open < group.open))
            continue;
        auto        second = group.items[usize(1)].begin;
        const auto& gap    = plan.gaps[second];
        if (! gap.editable || gap.broken || gap.breaking != GapBreak::Soft) continue;
        if (angles) {
            if (plan.token_columns[group.close] >= usize(style.column_limit)) outer = id;
            continue;
        }
        if (prefer_hanging_initializer(syntax, plan, id, style)) {
            outer = id;
            continue;
        }
        auto width = group_next_line_width(syntax, plan, id, style);
        if (width.is_some() &&
            plan.groups[id].continuation_indent + *width > usize(style.column_limit))
            outer = id;
    }
    return outer;
}

auto wrap_type_alias(const FormatSyntax& syntax,
                     LayoutPlan&         plan,
                     usize               group_id,
                     const FormatStyle&  style) -> bool {
    const auto& group = syntax.groups[group_id];
    if (group.kind != GroupKind::TemplateArguments || ! style.align_after_open_bracket ||
        style.break_before_binary_operators == BinaryOperatorBreak::All)
        return false;
    auto owner = syntax.tokens[group.open].syntax.statement_id;
    if (owner >= syntax.statements.len()) return false;
    const auto& statement = syntax.statements[owner];
    if (! statement.type_alias || statement.assignment_index >= group.open) return false;
    auto        rhs = statement.assignment_index + usize(1);
    const auto& gap = plan.gaps[rhs];
    if (! gap.editable || gap.broken || gap.breaking != GapBreak::Soft ||
        plan.token_lines[rhs] != plan.token_lines[group.open])
        return false;
    auto first   = group.items[usize {}].begin;
    auto column  = plan.token_columns[first];
    auto indent  = continuation_column(plan, rhs);
    auto shifted = indent + column - plan.token_columns[rhs];
    if (column <= shifted || argument_items_fit(syntax, plan, group, column, style) ||
        ! argument_items_fit(syntax, plan, group, shifted, style))
        return false;
    set_gap_break(plan, rhs, indent, style);
    return true;
}

auto fitting_argument_operand_break(const FormatSyntax& syntax,
                                    const LayoutPlan&   plan,
                                    const FormatGroup&  group,
                                    usize               column,
                                    const FormatStyle&  style) -> usize {
    auto selected = usize::MAX;
    auto limit    = usize(style.column_limit);
    for (const auto& item : group.items) {
        auto end   = item.end + usize(1);
        auto width = token_range_width(syntax, plan, { item.begin, end }, style, true);
        if (width.is_some() && column + *width <= limit) continue;
        if (selected != usize::MAX || width.is_none()) return usize::MAX;
        for (auto index = item.begin + usize(1); index < item.end; ++index) {
            const auto& gap = plan.gaps[index];
            if (! gap.editable || gap.broken || gap.breaking != GapBreak::Soft ||
                gap.anchor != item.begin || gap.anchor_offset == 0 || gap.group != usize::MAX ||
                gap.paired != usize::MAX || gap.member_access)
                continue;
            auto prefix = token_range_width(syntax, plan, { item.begin, index }, style, true);
            auto suffix = token_range_width(syntax, plan, { index, end }, style, true);
            if (prefix.is_some() && suffix.is_some() && column + *prefix <= limit &&
                column + usize(gap.anchor_offset) + *suffix <= limit)
                selected = index;
        }
        if (selected == usize::MAX) return usize::MAX;
    }
    return selected;
}

struct HangingArguments {
    usize group { usize::MAX };
    usize operator_break { usize::MAX };
};

auto is_final_negated_if_operand(const FormatSyntax& syntax, const FormatGroup& group) -> bool {
    if (group.close + usize(1) != group.if_condition_close) return false;
    auto callee   = member_receiver_start(syntax, group.close);
    auto negation = syntax.previous_token(callee);
    if (! syntax.is(negation, "!"_str)) return false;
    auto op = syntax.previous_token(negation);
    return syntax.is(op, "&&"_str) || syntax.is(op, "||"_str);
}

auto pending_hanging_arguments(const FormatSyntax& syntax,
                               const LayoutPlan&   plan,
                               usize               line,
                               const FormatStyle&  style) -> HangingArguments {
    HangingArguments choice;
    if (style.bin_pack_arguments || ! style.align_after_open_bracket) return choice;
    for (auto id = usize {}; id < syntax.groups.len(); ++id) {
        const auto& group       = syntax.groups[id];
        auto        conditional = group.if_condition_close < syntax.tokens.len();
        auto        many        = group.items.len() > usize(2);
        if (! group.safe || group.kind != GroupKind::Arguments || group.items.len() < usize(2) ||
            plan.groups[id].after_open ||
            (! conditional && many &&
             (plan.token_lines[group.open] != line || plan.token_lines[group.close] != line)) ||
            plan.token_lines[group.open] > line || plan.token_lines[group.close] < line ||
            (choice.group < syntax.groups.len() && syntax.groups[choice.group].open < group.open))
            continue;
        auto first = group.items[usize {}].begin;
        if (plan.gaps[first].broken || plan.token_lines[first] != plan.token_lines[group.open])
            continue;
        auto column      = plan.token_columns[first];
        auto inner_break = usize::MAX;
        if (! argument_items_fit(syntax, plan, group, column, style)) {
            if (plan.token_lines[group.open] != line || plan.token_lines[group.close] != line)
                continue;
            inner_break = fitting_argument_operand_break(syntax, plan, group, column, style);
            if (inner_break == usize::MAX) continue;
        }
        if ((inner_break != usize::MAX || (many && ! is_final_negated_if_operand(syntax, group))) &&
            group_next_line(group, style)) {
            auto width = group_next_line_width(syntax, plan, id, style);
            if (width.is_some() &&
                plan.groups[id].continuation_indent + *width <= usize(style.column_limit))
                continue;
        }
        for (auto item = usize(1); item < group.items.len(); ++item) {
            auto        index = group.items[item].begin;
            const auto& gap   = plan.gaps[index];
            if (plan.token_lines[index] == line && gap.group == id && gap.editable &&
                ! gap.broken && gap.breaking == GapBreak::Soft) {
                choice = HangingArguments { id, inner_break };
                break;
            }
        }
    }
    return choice;
}

auto pending_expanded_arguments(const FormatSyntax& syntax,
                                const LayoutPlan&   plan,
                                usize               line,
                                const FormatStyle&  style) -> usize {
    if (style.bin_pack_arguments) return usize::MAX;
    auto outer = usize::MAX;
    for (auto id = usize {}; id < syntax.groups.len(); ++id) {
        const auto& group = syntax.groups[id];
        const auto& state = plan.groups[id];
        if (! group.safe || group.kind != GroupKind::Arguments || group.items.len() < usize(2) ||
            state.expanded || plan.token_lines[group.open] != line ||
            plan.token_columns[group.open] >= usize(style.column_limit) ||
            (outer < syntax.groups.len() && syntax.groups[outer].open < group.open))
            continue;
        auto        first = group.items[usize {}];
        const auto& gap   = plan.gaps[first.begin];
        if (! gap.editable || gap.broken) continue;
        if (! argument_items_fit(syntax, plan, group, plan.token_columns[first.begin], style) &&
            argument_items_fit(syntax, plan, group, state.continuation_indent, style))
            outer = id;
    }
    return outer;
}

auto direct_argument_call(const FormatSyntax& syntax, TokenRange item) -> usize {
    auto close = item.end - usize(1);
    if (! syntax.is(close, ")"_str)) return usize::MAX;
    auto open = syntax.tokens[close].syntax.pair;
    if (open <= item.begin || open >= close || member_receiver_start(syntax, close) != item.begin)
        return usize::MAX;
    auto id = syntax.tokens[open].syntax.group_id;
    if (id < syntax.groups.len() && syntax.groups[id].safe &&
        syntax.groups[id].kind == GroupKind::Arguments)
        return id;
    return usize::MAX;
}

auto nested_call_after_assignment(const FormatSyntax& syntax,
                                  const LayoutPlan&   plan,
                                  usize               call,
                                  usize               current,
                                  usize               indent,
                                  const FormatStyle&  style) -> usize {
    auto limit = usize(style.column_limit);
    while (call < syntax.groups.len()) {
        const auto& group = syntax.groups[call];
        if (group.items.len() != usize(1) || plan.groups[call].expanded ||
            plan.groups[call].after_open)
            break;
        call = direct_argument_call(syntax, group.items[usize {}]);
        if (call >= syntax.groups.len()) break;
        const auto& child = syntax.groups[call];
        auto        open  = plan.token_columns[child.open] + usize(1);
        if (child.items.len() == usize(1) && ! plan.groups[call].expanded &&
            ! plan.groups[call].after_open && open > limit && indent + open - current <= limit &&
            plan.gaps[child.items[usize {}].begin].editable &&
            ! plan.gaps[child.items[usize {}].begin].broken) {
            auto rest = group_next_line_width(syntax, plan, call, style);
            if (rest.is_some() && indent + usize(style.continuation_indent_width) + *rest <= limit)
                return call;
        }
    }
    return usize::MAX;
}

auto wrap_before_call_operand(const FormatSyntax& syntax,
                              LayoutPlan&         plan,
                              usize               line_index,
                              const FormatStyle&  style) -> bool {
    const auto& line  = plan.lines[line_index];
    auto        limit = usize(style.column_limit);
    if (line.multiline_token || style.bin_pack_arguments) return false;
    for (const auto& expression : syntax.expressions) {
        if (expression.extent.begin < line.extent.begin ||
            expression.extent.end + usize(1) != line.extent.end ||
            ! syntax.is(expression.extent.end, ";"_str) || expression.operators.is_empty())
            continue;
        auto op         = expression.operators[expression.operators.len() - usize(1)];
        auto assignment = syntax.tokens[op].syntax.operator_role == OperatorRole::Assignment;
        auto owner      = syntax.tokens[op].syntax.statement_id;
        if (owner >= syntax.statements.len()) continue;
        const auto& statement = syntax.statements[owner];
        if (statement.extent.begin != line.extent.begin || statement.extent.end != line.extent.end)
            continue;
        if (assignment ? statement.assignment_index != op || statement.type_alias
                       : (! syntax.is(op, "&&"_str) && ! syntax.is(op, "||"_str)) ||
                             ! syntax.starts_statement_value(expression.extent.begin))
            continue;
        auto rhs = syntax.next_token(op);
        if (rhs >= expression.extent.end) continue;
        auto call = direct_argument_call(syntax, { rhs, expression.extent.end });
        if (call >= syntax.groups.len()) continue;
        auto before = style.break_before_binary_operators == BinaryOperatorBreak::All ||
                      (! assignment &&
                       style.break_before_binary_operators == BinaryOperatorBreak::NonAssignment);
        auto index  = before ? op : rhs;
        const auto& gap = plan.gaps[index];
        if (! gap.editable || gap.broken || gap.breaking != GapBreak::Soft ||
            gap.group != usize::MAX || gap.paired != usize::MAX)
            continue;
        auto column = plan.token_columns[index];
        auto indent = continuation_column(plan, index);
        if (column - usize(gap.flat_spaces) > limit) continue;
        if (indent + line.width - column > limit) {
            const auto& group = syntax.groups[call];
            if (! assignment || ! style.align_after_open_bracket || plan.groups[call].after_open ||
                indent >= column)
                continue;
            if (statement.kind == StatementKind::Assignment) {
                auto nested =
                    nested_call_after_assignment(syntax, plan, call, column, indent, style);
                if (nested < syntax.groups.len()) {
                    set_gap_break(plan, index, indent, style);
                    break_after_group_open(syntax, plan, nested, style);
                    plan.groups[nested].tried_next_line = true;
                    return true;
                }
            }
            if (group.items.len() < usize(3)) continue;
            auto argument = plan.token_columns[group.items[usize {}].begin];
            if (argument_items_fit(syntax, plan, group, argument, style) ||
                ! argument_items_fit(syntax, plan, group, indent + argument - column, style))
                continue;
        }
        set_gap_break(plan, index, indent, style);
        return true;
    }
    return false;
}

auto wrap_direct_initializer(const FormatSyntax& syntax,
                             LayoutPlan&         plan,
                             usize               line_index,
                             const FormatStyle&  style) -> bool {
    const auto& line  = plan.lines[line_index];
    auto        owner = syntax.tokens[line.extent.begin].syntax.statement_id;
    if (owner >= syntax.statements.len()) return false;
    const auto& statement = syntax.statements[owner];
    auto        name      = statement.name_index;
    if (statement.kind != StatementKind::Declaration || name >= line.extent.end ||
        name <= line.extent.begin || statement.extent.end != line.extent.end ||
        ! syntax.is(syntax.next_token(name), "("_str))
        return false;
    const auto& gap    = plan.gaps[name];
    auto        column = plan.token_columns[name];
    auto        indent = continuation_column(plan, name);
    auto        limit  = usize(style.column_limit);
    if (! gap.editable || gap.broken || gap.breaking != GapBreak::Soft ||
        gap.indent_anchor != statement.declaration_begin ||
        column - usize(gap.flat_spaces) > limit || indent + line.width - column > limit)
        return false;
    set_gap_break(plan, name, indent, style);
    return true;
}

auto wrap_return_operands(const FormatSyntax& syntax,
                          LayoutPlan&         plan,
                          usize               line_index,
                          const FormatStyle&  style) -> bool {
    const auto& line = plan.lines[line_index];
    if (line.multiline_token) return false;
    auto owner = syntax.tokens[line.extent.begin].syntax.statement_id;
    if (owner >= syntax.statements.len() ||
        syntax.statements[owner].kind != StatementKind::Return ||
        syntax.statements[owner].extent.begin != line.extent.begin)
        return false;
    auto limit = usize(style.column_limit);
    for (const auto& expression : syntax.expressions) {
        auto begin = expression.first_operand;
        if (begin != syntax.next_token(line.extent.begin) ||
            expression.extent.end + usize(1) != line.extent.end)
            continue;
        auto     selected        = usize::MAX;
        auto     selected_anchor = begin;
        unsigned selected_offset {};
        auto     priority        = 4u;
        auto     logical_operand = begin;
        for (auto op : expression.operators) {
            auto op_priority = syntax.is(op, "||"_str)                              ? 0u
                               : syntax.is(op, "&&"_str)                            ? 1u
                               : syntax.is(op, "=="_str) || syntax.is(op, "!="_str) ? 2u
                               : syntax.is(op, "+"_str) || syntax.is(op, "-"_str)   ? 3u
                                                                                    : 4u;
            auto rhs         = syntax.next_token(op);
            auto anchor      = op_priority < 2u ? begin : logical_operand;
            if (op_priority < 2u) logical_operand = rhs;
            if (op_priority > priority || op_priority == 4u || rhs >= line.extent.end ||
                syntax.tokens[op].syntax.operator_role != OperatorRole::Binary)
                continue;
            auto index =
                style.break_before_binary_operators == BinaryOperatorBreak::None ? rhs : op;
            const auto& gap = plan.gaps[index];
            if (! gap.editable || gap.broken || gap.breaking != GapBreak::Soft ||
                gap.group != usize::MAX || gap.paired != usize::MAX)
                continue;
            auto column = plan.token_columns[index];
            auto offset = anchor == begin ? 0u : style.continuation_indent_width;
            auto indent = style.align_operands == OperandAlignment::Align
                              ? plan.token_columns[anchor] + usize(offset)
                              : continuation_column(plan, index);
            if (column - usize(gap.flat_spaces) > limit || indent + line.width - column > limit)
                continue;
            selected        = index;
            selected_anchor = anchor;
            selected_offset = offset;
            priority        = op_priority;
        }
        if (selected >= syntax.tokens.len()) continue;
        if (style.align_operands == OperandAlignment::Align) {
            plan.gaps[selected].anchor        = selected_anchor;
            plan.gaps[selected].anchor_offset = selected_offset;
        }
        set_gap_break(plan, selected, continuation_column(plan, selected), style);
        return true;
    }
    return false;
}

auto nested_argument_payload(const FormatSyntax& syntax, TokenRange item, bool descend) -> bool {
    for (auto inner = direct_argument_call(syntax, item); inner < syntax.groups.len();
         inner      = direct_argument_call(syntax, item)) {
        const auto& call = syntax.groups[inner];
        if (call.items.len() > usize(1)) return true;
        if (call.items.is_empty()) return false;
        item = call.items[usize {}];
        for (const auto& conditional : syntax.conditionals)
            if (conditional.condition_begin == item.begin && conditional.extent.end == item.end)
                return true;
        if (! descend) return false;
    }
    if (! descend) return false;
    auto close = item.end - usize(1);
    if (! syntax.tokens[close].syntax.initializer_close) return false;
    auto open = syntax.tokens[close].syntax.pair;
    if (open <= item.begin || open >= close ||
        member_receiver_start(syntax, open - usize(1)) != item.begin)
        return false;
    auto id = syntax.tokens[open].syntax.group_id;
    if (id >= syntax.groups.len()) return false;
    const auto& list = syntax.groups[id];
    const auto& type = syntax.tokens[open - usize(1)].syntax;
    return list.safe && ! list.trailing_separator() && list.items.len() > usize(1) &&
           (list.items.len() > usize(2) || type.template_closes != 0 ||
            type.opaque_template_open < open - usize(1) ||
            syntax.designated_assignment(list.items[usize {}]) < list.close);
}

auto wrap_nested_member_suffix(const FormatSyntax& syntax,
                               LayoutPlan&         plan,
                               usize               line_index,
                               const FormatStyle&  style) -> bool {
    if (! style.align_after_open_bracket || style.bin_pack_arguments) return false;
    auto limit = usize(style.column_limit);
    for (auto id = usize {}; id < syntax.groups.len(); ++id) {
        const auto& call  = syntax.groups[id];
        const auto& state = plan.groups[id];
        if (! call.safe || call.kind != GroupKind::Arguments || call.items.len() != usize(1) ||
            plan.token_lines[call.open] != line_index || state.expanded || state.after_open)
            continue;
        auto item = call.items[usize {}];
        auto last = direct_argument_call(syntax, item);
        if (last >= syntax.groups.len() || ! syntax.groups[last].items.is_empty() ||
            ! plan.gaps[item.begin].editable || plan.gaps[item.begin].broken)
            continue;
        auto member = usize::MAX;
        for (auto index = item.begin + usize(1); index < syntax.groups[last].open; ++index)
            if (plan.gaps[index].member_access && plan.gaps[index].indent_anchor == item.begin &&
                syntax.is(syntax.next_token(index), "template"_str))
                member = index;
        if (member >= item.end || ! plan.gaps[member].editable ||
            plan.token_lines[member - usize(1)] != line_index)
            continue;
        auto prefix = token_range_width(syntax, plan, { item.begin, member }, style, true);
        auto end    = closing_punctuation_end(syntax, plan, call.close + usize(1));
        auto suffix = token_range_width(syntax, plan, { member, end }, style, true);
        auto offset = style.continuation_indent_width;
        auto indent = state.continuation_indent;
        if (prefix.is_none() || suffix.is_none() ||
            plan.token_columns[item.begin] + *prefix <= limit || indent + *prefix > limit ||
            indent + usize(offset) + *suffix > limit)
            continue;
        break_after_group_open(syntax, plan, id, style);
        plan.groups[id].tried_next_line = true;
        auto& gap                       = plan.gaps[member];
        gap.anchor                      = item.begin;
        gap.anchor_offset               = offset;
        gap.indent_anchor               = usize::MAX;
        set_gap_break(plan, member, indent + usize(offset), style);
        return true;
    }
    return false;
}

auto wrap_flat_nested_argument(const FormatSyntax& syntax,
                               LayoutPlan&         plan,
                               usize               line_index,
                               const FormatStyle&  style) -> bool {
    if (style.bin_pack_arguments || ! style.align_after_open_bracket) return false;
    const auto& line        = plan.lines[line_index];
    auto        owner       = plan.gaps[line.extent.begin].group;
    auto        constructor = owner < syntax.groups.len() &&
                              syntax.groups[owner].kind == GroupKind::ConstructorInitializers;
    if (line.multiline_token || (! constructor && ! syntax.is(line.extent.end - usize(1), ";"_str)))
        return false;
    auto selected = usize::MAX;
    auto limit    = usize(style.column_limit);
    for (auto id = usize {}; id < syntax.groups.len(); ++id) {
        const auto& group = syntax.groups[id];
        const auto& state = plan.groups[id];
        if (group.kind != GroupKind::Arguments || ! group.safe || state.expanded ||
            group.items.len() != usize(1) || plan.token_lines[group.open] != line_index ||
            plan.token_lines[group.close] != line_index ||
            plan.token_columns[group.open] + usize(1) > limit)
            continue;
        auto        item = group.items[usize {}];
        const auto& gap  = plan.gaps[item.begin];
        if (! gap.editable || gap.broken || gap.breaking != GapBreak::Soft) continue;
        auto suffix = group.close + usize(1);
        while (suffix < line.extent.end &&
               (syntax.is(suffix, ")"_str) || syntax.is(suffix, "}"_str) ||
                syntax.is(suffix, ";"_str) ||
                (constructor && (syntax.is(suffix, ","_str) || syntax.is(suffix, "{"_str)))))
            ++suffix;
        if (suffix != line.extent.end) continue;
        auto enclosing_brace = group.close + usize(1);
        auto enclosing_list  = usize::MAX;
        if (enclosing_brace < line.extent.end &&
            syntax.tokens[enclosing_brace].syntax.initializer_close) {
            auto open      = syntax.tokens[enclosing_brace].syntax.pair;
            enclosing_list = syntax.tokens[open].syntax.group_id;
        }
        auto single_enclosing_item = enclosing_list < syntax.groups.len() &&
                                     syntax.groups[enclosing_list].items.len() == usize(1);
        auto braced_call           = (constructor || single_enclosing_item) &&
                                     syntax.tokens[item.end - usize(1)].syntax.initializer_close;
        auto descend               = single_enclosing_item || enclosing_list >= syntax.groups.len();
        if (! braced_call && ! nested_argument_payload(syntax, item, descend)) continue;
        auto width = group_next_line_width(syntax, plan, id, style);
        if (width.is_none() || plan.token_columns[item.begin] + *width <= limit ||
            state.continuation_indent + *width > limit)
            continue;
        if (selected == usize::MAX || group.open < syntax.groups[selected].open) selected = id;
    }
    if (selected == usize::MAX) return false;
    break_after_group_open(syntax, plan, selected, style);
    plan.groups[selected].tried_next_line = true;
    return true;
}

auto wrap_call_in_braced_list(const FormatSyntax& syntax,
                              LayoutPlan&         plan,
                              usize               line,
                              const FormatStyle&  style) -> bool {
    auto limit = usize(style.column_limit);
    for (auto id = usize {}; id < syntax.groups.len(); ++id) {
        const auto& group = syntax.groups[id];
        auto&       state = plan.groups[id];
        if (! group.safe || ! state.hang_initializer || state.expanded ||
            group.items.len() < usize(2) || plan.token_lines[group.open] != line ||
            plan.token_lines[group.close] != line)
            continue;
        auto last  = group.items[group.items.len() - usize(1)];
        auto inner = direct_argument_call(syntax, last);
        if (inner >= syntax.groups.len()) continue;
        const auto& call = syntax.groups[inner];
        if (call.items.is_empty() ||
            (call.items.len() > usize(1) && ! group_next_line(call, style)))
            continue;
        auto first    = group.items[usize {}].begin;
        auto argument = call.items[usize {}].begin;
        if (plan.gaps[first].broken || ! plan.gaps[argument].editable || plan.gaps[argument].broken)
            continue;
        auto column = plan.token_columns[first];
        auto prefix = token_range_width(syntax, plan, { last.begin, argument }, style, true);
        auto suffix =
            token_range_width(syntax, plan, { argument, plan.lines[line].extent.end }, style, true);
        if (prefix.is_none() || suffix.is_none() || column + *prefix > limit ||
            column + *prefix + usize(plan.gaps[argument].flat_spaces) + *suffix <= limit ||
            column + usize(style.continuation_indent_width) + *suffix > limit)
            continue;
        bool fits = true;
        for (auto item = usize {}; item + usize(1) < group.items.len(); ++item) {
            auto extent = group.items[item];
            auto width  = token_range_width(
                syntax, plan, { extent.begin, extent.end + usize(1) }, style, true);
            if (! plan.gaps[extent.begin].editable || width.is_none() || column + *width > limit) {
                fits = false;
                break;
            }
        }
        if (! fits || ! plan.gaps[last.begin].editable) continue;
        state.tried_next_line = true;
        state.expanded        = true;
        break_group(syntax, plan, id, last.begin, style);
        break_after_group_open(syntax, plan, inner, style);
        plan.groups[inner].tried_next_line = true;
        return true;
    }
    return false;
}

enum class ArgumentBreak
{
    Hanging,
    Packed,
    Indented
};

struct ArgumentLayout {
    usize         group { usize::MAX };
    ArgumentBreak breaking { ArgumentBreak::Hanging };
    usize         breaks { usize::MAX };
    usize         column { usize::MAX };
    bool          can_hang_pair {};

    auto fits_better_than(const ArgumentLayout& other) const -> bool {
        return breaks < other.breaks || (breaks == other.breaks && column < other.column);
    }
};

auto fit_nested_list(const FormatSyntax& syntax,
                     const LayoutPlan&   plan,
                     usize               id,
                     TokenRange          item,
                     usize               tail,
                     usize               column,
                     usize               line_indent,
                     bool                allow_indented,
                     const FormatStyle&  style) -> ArgumentLayout {
    const auto& group = syntax.groups[id];
    const auto& state = plan.groups[id];
    if (! group.safe || state.expanded || group.items.is_empty() ||
        (group.kind != GroupKind::Arguments && group.kind != GroupKind::Initializer))
        return {};
    auto first = group.items[usize {}].begin;
    if (! plan.gaps[first].editable || plan.gaps[first].broken) return {};
    auto limit  = usize(style.column_limit);
    auto prefix = token_range_width(syntax, plan, { item.begin, first }, style, true);
    if (prefix.is_none() || column + *prefix > limit) return {};
    auto           hanging    = column + *prefix + usize(plan.gaps[first].flat_spaces);
    auto           indent     = line_indent + (state.continuation_indent - state.base_indent);
    auto           last       = group.items[group.items.len() - usize(1)].begin;
    auto           last_width = token_range_width(syntax, plan, { last, tail }, style, true);
    ArgumentLayout best;
    if (! state.after_open && group.items.len() > usize(1) &&
        (group.kind == GroupKind::Arguments || state.hang_initializer) && last_width.is_some() &&
        hanging + *last_width <= limit && argument_items_fit(syntax, plan, group, hanging, style))
        best = { id, ArgumentBreak::Hanging, group.items.len() - usize(1), hanging };
    if (! allow_indented) return best;
    if (group.items.len() == usize(1) || group_next_line(group, style)) {
        auto packed = token_range_width(syntax, plan, { first, tail }, style, true);
        auto separate_close =
            state.before_close && (! state.hang_initializer || group.trailing_separator() ||
                                   style.break_before_close_bracket_braced_list);
        auto layout =
            ArgumentLayout { id, ArgumentBreak::Packed, usize(separate_close ? 2u : 1u), indent };
        layout.can_hang_pair =
            group.kind == GroupKind::Arguments && group.items.len() == usize(2) && best.group == id;
        if (packed.is_some() && indent + *packed <= limit && layout.fits_better_than(best))
            best = layout;
    }
    if (group.items.len() > usize(1) && group_one_per_line(group, style) && last_width.is_some() &&
        indent + *last_width <= limit && argument_items_fit(syntax, plan, group, indent, style)) {
        auto layout = ArgumentLayout { id, ArgumentBreak::Indented, group.items.len(), indent };
        if (layout.fits_better_than(best)) best = layout;
    }
    return best;
}

auto fit_nested_argument(const FormatSyntax& syntax,
                         const LayoutPlan&   plan,
                         TokenRange          item,
                         usize               tail,
                         usize               column,
                         usize               line_indent,
                         bool                allow_indented,
                         const FormatStyle&  style) -> ArgumentLayout {
    auto direct = direct_argument_call(syntax, item);
    if (direct >= syntax.groups.len()) {
        auto close = item.end - usize(1);
        auto open  = syntax.tokens[close].syntax.pair;
        if (! syntax.tokens[close].syntax.initializer_close || open < item.begin || open >= close)
            return {};
        direct = syntax.tokens[open].syntax.group_id;
        if (direct >= syntax.groups.len() || ! plan.groups[direct].hang_initializer) return {};
    }
    if (! allow_indented) {
        const auto& group = syntax.groups[direct];
        if (group.items.len() < usize(2) ||
            argument_items_fit(
                syntax, plan, group, plan.token_columns[group.items[usize {}].begin], style))
            return {};
        auto packed = group_next_line_width(syntax, plan, direct, style);
        if (group_next_line(group, style) && packed.is_some() &&
            plan.groups[direct].continuation_indent + *packed <= usize(style.column_limit))
            return {};
        return fit_nested_list(syntax, plan, direct, item, tail, column, line_indent, false, style);
    }
    ArgumentLayout best;
    for (auto index = item.end; index > item.begin;) {
        --index;
        if (! syntax.is(index, ")"_str) && ! syntax.is(index, "}"_str)) break;
        auto open = syntax.tokens[index].syntax.pair;
        if (open <= item.begin || open >= index) continue;
        auto id = syntax.tokens[open].syntax.group_id;
        if (id >= syntax.groups.len()) continue;
        auto candidate =
            fit_nested_list(syntax, plan, id, item, tail, column, line_indent, true, style);
        if (candidate.fits_better_than(best)) best = candidate;
    }
    return best;
}

auto fit_wrapped_leading_argument(const FormatSyntax& syntax,
                                  const LayoutPlan&   plan,
                                  const FormatGroup&  list,
                                  usize               nested,
                                  usize               column,
                                  const FormatStyle&  style) -> ArgumentLayout {
    for (auto index = usize(1); index < list.items.len(); ++index) {
        auto item  = list.items[index];
        auto end   = index + usize(1) == list.items.len()
                         ? closing_punctuation_end(syntax, plan, item.end + usize(1))
                         : item.end + usize(1);
        auto width = token_range_width(syntax, plan, { item.begin, end }, style, true);
        if (! plan.gaps[item.begin].editable || width.is_none() ||
            column + *width > usize(style.column_limit))
            return {};
    }
    auto first = list.items[usize {}];
    return fit_nested_list(
        syntax, plan, nested, first, first.end + usize(1), column, column, true, style);
}

auto apply_nested_argument_layout(const FormatSyntax& syntax,
                                  LayoutPlan&         plan,
                                  ArgumentLayout      layout,
                                  usize               anchor,
                                  const FormatStyle&  style) -> void {
    auto inner                         = layout.group;
    plan.groups[inner].tried_next_line = true;
    if (layout.breaking == ArgumentBreak::Packed && plan.groups[inner].hang_initializer &&
        ! syntax.groups[inner].trailing_separator() &&
        ! style.break_before_close_bracket_braced_list)
        plan.groups[inner].before_close = false;
    if (layout.breaking != ArgumentBreak::Hanging) {
        if (anchor < syntax.tokens.len()) plan.groups[inner].base_anchor = anchor;
        break_after_group_open(syntax, plan, inner, style);
    }
    if (layout.breaking != ArgumentBreak::Packed)
        break_group(syntax, plan, inner, usize::MAX, style);
}

auto wrap_nested_call_statement(const FormatSyntax& syntax,
                                LayoutPlan&         plan,
                                usize               line_index,
                                const FormatStyle&  style) -> bool {
    if (! style.align_after_open_bracket || style.bin_pack_arguments) return false;
    const auto& line  = plan.lines[line_index];
    auto        owner = syntax.tokens[line.extent.begin].syntax.statement_id;
    if (owner >= syntax.statements.len()) return false;
    const auto& statement = syntax.statements[owner];
    auto        end       = line.extent.end - usize(1);
    if (statement.kind != StatementKind::Expression ||
        statement.extent.begin != line.extent.begin || statement.extent.end != line.extent.end ||
        ! syntax.is(end, ";"_str))
        return false;
    auto outer = direct_argument_call(syntax, { line.extent.begin, end });
    if (outer >= syntax.groups.len()) return false;
    const auto& wrapper    = syntax.groups[outer];
    const auto& outer_plan = plan.groups[outer];
    if (wrapper.items.len() != usize(1) || outer_plan.expanded || outer_plan.after_open ||
        outer_plan.before_close)
        return false;
    auto value       = wrapper.items[usize {}];
    auto outer_width = group_next_line_width(syntax, plan, outer, style);
    auto limit       = usize(style.column_limit);
    if (! plan.gaps[value.begin].editable || plan.gaps[value.begin].broken ||
        outer_width.is_none() || outer_plan.continuation_indent + *outer_width <= limit)
        return false;
    auto id = direct_argument_call(syntax, value);
    if (id >= syntax.groups.len()) return false;
    const auto& list      = syntax.groups[id];
    const auto& list_plan = plan.groups[id];
    if (list.items.len() < usize(2) || list_plan.expanded || list_plan.after_open ||
        list_plan.before_close || plan.token_columns[list.open] + usize(1) > limit)
        return false;
    auto first  = list.items[usize {}];
    auto nested = direct_argument_call(syntax, first);
    if (nested >= syntax.groups.len() || syntax.groups[nested].items.len() < usize(2) ||
        plan.groups[nested].after_open || plan.groups[nested].before_close ||
        ! plan.gaps[first.begin].editable || plan.gaps[first.begin].broken)
        return false;
    if (fit_wrapped_leading_argument(
            syntax, plan, list, nested, plan.token_columns[first.begin], style)
            .group != usize::MAX)
        return false;

    auto fit = fit_wrapped_leading_argument(
        syntax, plan, list, nested, list_plan.continuation_indent, style);
    auto move_outer = fit.group == usize::MAX || fit.breaking != ArgumentBreak::Packed;
    if (move_outer) {
        auto width = token_range_width(syntax, plan, { value.begin, first.begin }, style, true);
        if (width.is_none()) return false;
        auto column =
            outer_plan.continuation_indent + *width + usize(plan.gaps[first.begin].flat_spaces);
        fit = fit_wrapped_leading_argument(syntax, plan, list, nested, column, style);
        if (fit.group == usize::MAX) return false;
        break_after_group_open(syntax, plan, outer, style);
    } else
        break_after_group_open(syntax, plan, id, style);

    plan.groups[id].tried_next_line = true;
    break_group(syntax, plan, id, first.begin, style);
    apply_nested_argument_layout(syntax, plan, fit, first.begin, style);
    return true;
}

auto wrap_nested_arguments(const FormatSyntax& syntax,
                           LayoutPlan&         plan,
                           usize               line,
                           const FormatStyle&  style) -> bool {
    if (! style.align_after_open_bracket || style.bin_pack_arguments) return false;
    auto limit       = usize(style.column_limit);
    auto first_token = plan.lines[line].extent.begin;
    auto statement   = syntax.tokens[first_token].syntax.statement_id;
    auto returned    = statement < syntax.statements.len() &&
                       syntax.statements[statement].kind == StatementKind::Return &&
                       syntax.statements[statement].extent.begin == first_token;
    for (auto id = usize {}; id < syntax.groups.len(); ++id) {
        const auto& outer = syntax.groups[id];
        const auto& state = plan.groups[id];
        if (! outer.safe || (outer.kind != GroupKind::Arguments && ! state.hang_initializer) ||
            outer.items.is_empty() || state.expanded || state.after_open ||
            plan.token_lines[outer.open] != line || plan.token_lines[outer.close] != line ||
            plan.token_columns[outer.open] + usize(1) > limit)
            continue;
        auto first = outer.items[usize {}].begin;
        if (! plan.gaps[first].editable || plan.gaps[first].broken) continue;
        auto packed = group_next_line_width(syntax, plan, id, style);
        if (group_next_line(outer, style) && packed.is_some() &&
            state.continuation_indent + *packed <= limit)
            continue;
        if (! state.hang_initializer &&
            argument_items_fit(syntax, plan, outer, state.continuation_indent, style))
            continue;
        auto           singleton   = outer.items.len() == usize(1);
        auto           hanging     = plan.token_columns[first];
        auto           line_indent = plan.token_columns[plan.lines[line].extent.begin];
        ArgumentLayout best;
        auto           break_outer_open = false;
        auto           best_dedents     = false;
        auto           best_anchor      = usize::MAX;
        for (bool move : { false, true }) {
            if ((singleton && ! move) || (state.hang_initializer && move)) continue;
            auto column = move ? state.continuation_indent : hanging;
            if (move && column >= hanging) continue;
            ArgumentLayout nested;
            auto           dedents = false;
            auto           anchor  = usize::MAX;
            for (auto index = usize {}; index < outer.items.len(); ++index) {
                auto item  = outer.items[index];
                auto tail  = index + usize(1) == outer.items.len()
                                 ? closing_punctuation_end(syntax, plan, item.end + usize(1))
                                 : item.end + usize(1);
                auto width = token_range_width(syntax, plan, { item.begin, tail }, style, true);
                if (width.is_some() && column + *width <= limit) continue;
                if (nested.group < syntax.groups.len() || width.is_none()) {
                    nested = {};
                    break;
                }
                auto hanging_first = ! move && index == usize {};
                auto base          = column;
                auto direct        = direct_argument_call(syntax, item);
                if (hanging_first && ! singleton && direct < syntax.groups.len() &&
                    syntax.groups[direct].items.len() == usize(1))
                    anchor = item.begin;
                else if (hanging_first)
                    base = line_indent;
                nested =
                    fit_nested_argument(syntax, plan, item, tail, column, base, ! singleton, style);
                if (nested.group >= syntax.groups.len()) break;
                dedents = returned && ! move && index + usize(1) < outer.items.len() &&
                          nested.column < column;
            }
            if (nested.group >= syntax.groups.len()) continue;
            nested.breaks += outer.items.len() - usize(move ? 0u : 1u);
            if (best.group >= syntax.groups.len() || (best_dedents && ! dedents) ||
                (best_dedents == dedents && nested.fits_better_than(best))) {
                best             = nested;
                break_outer_open = move;
                best_dedents     = dedents;
                best_anchor      = anchor;
            }
        }
        if (best.group >= syntax.groups.len()) continue;
        if (break_outer_open && best.can_hang_pair) best.breaking = ArgumentBreak::Hanging;
        plan.groups[id].tried_next_line = true;
        if (break_outer_open) break_after_group_open(syntax, plan, id, style);
        break_group(syntax, plan, id, first, style);
        apply_nested_argument_layout(syntax, plan, best, best_anchor, style);
        return true;
    }
    return false;
}

auto keep_braced_call_prefix(const FormatSyntax& syntax,
                             const LayoutPlan&   plan,
                             usize               group_id,
                             usize               line,
                             const FormatStyle&  style) -> bool {
    const auto& group = syntax.groups[group_id];
    if (group.kind != GroupKind::Initializer || group.items.len() != usize(1) ||
        ! plan.groups[group_id].hang_initializer)
        return false;
    auto inner = direct_argument_call(syntax, group.items[usize {}]);
    if (inner >= syntax.groups.len()) return false;
    if (syntax.groups[inner].items.len() > usize(1) && group_next_line(group, style) &&
        syntax.is(group.close + usize(1), ")"_str)) {
        auto first  = group.items[usize {}].begin;
        auto end    = closing_punctuation_end(syntax, plan, group.close + usize(1));
        auto packed = token_range_width(syntax, plan, { first, end }, style, true);
        if (packed.is_some() &&
            plan.groups[group_id].continuation_indent + *packed <= usize(style.column_limit))
            return false;
    }
    auto open = syntax.groups[inner].open;
    if (syntax.groups[inner].items.is_empty() || plan.groups[inner].tried_next_line ||
        plan.token_lines[open] != line || plan.token_columns[open] >= usize(style.column_limit))
        return false;
    auto width = group_next_line_width(syntax, plan, inner, style);
    return width.is_some() &&
           plan.groups[inner].continuation_indent + *width <= usize(style.column_limit);
}

auto wrap_multiline_constructors(const FormatSyntax& syntax,
                                 LayoutPlan&         plan,
                                 const FormatStyle&  style) -> bool {
    bool changed {};
    for (auto id = usize {}; id < syntax.groups.len(); ++id) {
        const auto& group = syntax.groups[id];
        if (group.kind != GroupKind::ConstructorInitializers || ! group.safe ||
            group.items.is_empty() || plan.groups[id].expanded)
            continue;
        auto statement = syntax.tokens[group.open].syntax.statement_id;
        if (statement >= syntax.statements.len()) continue;
        auto parameters = syntax.statements[statement].parameters_group;
        if (parameters >= syntax.groups.len()) continue;
        const auto& signature = syntax.groups[parameters];
        auto        multiline_item =
            group_one_per_line(group, style) &&
            plan.token_lines[group.open] != plan.token_lines[group.close - usize(1)];
        if (multiline_item ||
            plan.token_lines[signature.open] != plan.token_lines[signature.close]) {
            if (multiline_item) plan.groups[id].tried_next_line = true;
            break_group(syntax, plan, id, usize::MAX, style);
            rebuild_lines(syntax, plan, style);
            changed = true;
        }
    }
    return changed;
}

auto wrap_multiline_if_condition(const FormatSyntax& syntax,
                                 LayoutPlan&         plan,
                                 const FormatStyle&  style) -> bool {
    for (const auto& expression : syntax.expressions) {
        auto begin = expression.extent.begin;
        if (begin == usize {} || expression.operators.is_empty()) continue;
        auto owner = syntax.tokens[begin - usize(1)].syntax.group_id;
        if (owner >= syntax.groups.len()) continue;
        const auto& group = syntax.groups[owner];
        if (group.kind != GroupKind::Control || group.control != ControlKind::If ||
            group.close != expression.extent.end)
            continue;
        auto operand_line = plan.token_lines[begin];
        for (auto op : expression.operators) {
            if (! syntax.is(op, "&&"_str) && ! syntax.is(op, "||"_str)) continue;
            auto        index = style.break_before_binary_operators == BinaryOperatorBreak::None
                                    ? op + usize(1)
                                    : op;
            const auto& gap   = plan.gaps[index];
            if (plan.token_lines[op] > operand_line && gap.editable && ! gap.broken &&
                gap.breaking == GapBreak::Soft) {
                set_gap_break(plan, index, continuation_column(plan, index), style);
                return true;
            }
            operand_line = plan.token_lines[op + usize(1)];
        }
    }
    return false;
}

auto wrap_multiline_initializer_argument(const FormatSyntax& syntax,
                                         LayoutPlan&         plan,
                                         usize               id,
                                         usize               item,
                                         const FormatStyle&  style) -> bool {
    const auto& group  = syntax.groups[id];
    const auto& extent = group.items[item];
    auto        close  = extent.end - usize(1);
    if (style.bin_pack_arguments || group.items.len() < usize(2) ||
        ! plan.gaps[extent.begin].editable || plan.gaps[extent.begin].broken ||
        ! syntax.tokens[close].syntax.initializer_close)
        return false;
    auto open = syntax.tokens[close].syntax.pair;
    if (open < extent.begin || open >= close) return false;
    auto initializer = syntax.tokens[open].syntax.group_id;
    auto open_line   = plan.token_lines[open];
    auto close_line  = plan.token_lines[close];
    if (initializer >= syntax.groups.len() || ! syntax.groups[initializer].trailing_separator() ||
        open_line == close_line)
        return false;

    auto first      = group.items[usize {}].begin;
    auto move_first = item + usize(1) < group.items.len();
    auto hanging    = plan.token_columns[first];
    if (! move_first && style.align_after_open_bracket &&
        hanging > plan.groups[id].continuation_indent) {
        auto base  = plan.token_columns[plan.lines[open_line].extent.begin];
        auto limit = usize(style.column_limit);
        for (auto line = open_line + usize(1); line <= close_line; ++line) {
            if (plan.lines[line].width + hanging > limit + base) {
                move_first = true;
                break;
            }
        }
    }
    plan.groups[id].tried_next_line = true;
    if (move_first) break_after_group_open(syntax, plan, id, style);
    break_group(syntax, plan, id, extent.begin, style);
    return true;
}

auto wrap_returned_lambda_call(const FormatSyntax&  syntax,
                               LayoutPlan&          plan,
                               const FormatGroup&   call,
                               const PlannedLambda& lambda,
                               const FormatStyle&   style) -> bool {
    if (style.bin_pack_arguments || ! style.align_after_open_bracket ||
        call.items.len() != usize(1) || call.open < usize(3))
        return false;
    auto name = syntax.previous_token(call.open);
    if (name >= call.open) return false;
    auto member = syntax.previous_token(name);
    if (! syntax.is(member, "."_str) && ! syntax.is(member, "->"_str)) return false;
    auto receiver = syntax.previous_token(member);
    if (receiver >= member) return false;
    auto start = member_receiver_start(syntax, receiver);
    auto owner = syntax.tokens[start].syntax.statement_id;
    if (owner >= syntax.statements.len() ||
        syntax.statements[owner].kind != StatementKind::Return ||
        ! syntax.starts_statement_value(start))
        return false;

    auto anchor  = syntax.statements[owner].extent.begin;
    auto indent  = plan.token_columns[anchor] + usize(style.continuation_indent_width);
    auto next    = syntax.next_token(call.close);
    auto chained = (syntax.is(next, "."_str) || syntax.is(next, "->"_str)) &&
                   plan.gaps[next].member_access && plan.gaps[next].indent_anchor == start;
    auto limit   = usize(style.column_limit);
    if (! chained && plan.token_columns[lambda.open] + usize(1) <= limit) return false;
    auto width = token_range_width(syntax, plan, { member, lambda.open + usize(1) }, style, true);
    if (width.is_none() || indent + *width > limit || ! plan.gaps[member].editable ||
        plan.gaps[member].breaking == GapBreak::Hard)
        return false;

    auto changed = false;
    for (auto index : { member, chained ? next : member }) {
        auto& gap = plan.gaps[index];
        if (! gap.editable || gap.breaking == GapBreak::Hard ||
            (gap.broken && gap.anchor == anchor))
            continue;
        gap.anchor        = anchor;
        gap.anchor_offset = style.continuation_indent_width;
        gap.indent_anchor = usize::MAX;
        gap.breaking      = GapBreak::Soft;
        set_gap_break(plan, index, indent, style);
        changed = true;
    }
    return changed;
}

auto wrap_multiline_arguments(const FormatSyntax& syntax,
                              LayoutPlan&         plan,
                              const FormatStyle&  style) -> bool {
    for (auto id = usize {}; id < syntax.groups.len(); ++id) {
        const auto& group = syntax.groups[id];
        const auto& state = plan.groups[id];
        if (! group.safe || group.kind != GroupKind::Arguments || group.items.is_empty() ||
            state.expanded)
            continue;
        auto first = group.items[usize {}].begin;
        if (! plan.gaps[first].editable || plan.gaps[first].broken) continue;
        for (auto item = usize {}; item < group.items.len(); ++item) {
            if (wrap_multiline_initializer_argument(syntax, plan, id, item, style)) return true;
            const auto& extent = group.items[item];
            if (syntax.tokens[extent.begin].syntax.square_role != SquareRole::Capture) continue;
            for (const auto& lambda : plan.lambdas) {
                if (lambda.signature != extent.begin || lambda.close >= extent.end) continue;
                auto multiline = plan.token_lines[lambda.open] != plan.token_lines[lambda.close];
                if (multiline && ! state.after_open &&
                    wrap_returned_lambda_call(syntax, plan, group, lambda, style))
                    return true;
                auto followed = item + usize(1) < group.items.len();
                auto wrap     = ! style.bin_pack_arguments && multiline && followed;
                if (! wrap && item == usize {} &&
                    plan.token_lines[first] == plan.token_lines[lambda.open]) {
                    auto limit = usize(style.column_limit);
                    auto width =
                        plan.token_columns[lambda.open] + usize(1) - plan.token_columns[first];
                    wrap = plan.token_columns[first] + width > limit &&
                           state.continuation_indent + width <= limit;
                }
                if (wrap) {
                    break_after_group_open(syntax, plan, id, style);
                    break_group(syntax, plan, id, first, style);
                    return true;
                }
                break;
            }
        }
    }
    return false;
}

auto false_conditional_chain_end(const FormatSyntax& syntax, usize root) -> usize {
    if (syntax.conditionals[root].parent != usize::MAX) return usize::MAX;
    auto index = root;
    for (auto next = index + usize(1);
         next < syntax.conditionals.len() && syntax.conditionals[next].parent == index;
         ++next) {
        const auto& outer = syntax.conditionals[index];
        const auto& inner = syntax.conditionals[next];
        if (inner.condition_begin != outer.false_begin || inner.extent.end != outer.extent.end)
            return usize::MAX;
        index = next;
    }
    return index + usize(1);
}

auto wrap_aligned_conditional_chain(const FormatSyntax& syntax,
                                    LayoutPlan&         plan,
                                    const PlannedLine&  line,
                                    usize               begin,
                                    usize               end,
                                    const FormatStyle&  style) -> bool {
    auto anchor      = syntax.conditionals[begin].condition_begin;
    auto base        = plan.token_columns[anchor];
    auto limit       = usize(style.column_limit);
    auto question_at = [&](usize index) -> usize {
        const auto& arm    = syntax.conditionals[index];
        auto        column = plan.token_columns[arm.question];
        return index == begin ? column
                              : base + usize(2) + column - plan.token_columns[arm.condition_begin];
    };
    auto column = usize {};
    auto width  = usize {};
    for (auto index = begin; index < end; ++index) {
        const auto& arm      = syntax.conditionals[index];
        const auto& question = plan.gaps[arm.question];
        const auto& colon    = plan.gaps[arm.colon];
        if (arm.colon >= line.extent.end || question.paired != arm.colon || question.broken ||
            colon.broken || ! question.editable || ! colon.editable)
            return false;
        auto projected = question_at(index);
        if (projected > column) column = projected;
        auto arm_width = plan.token_columns[arm.colon] - usize(colon.flat_spaces) -
                         plan.token_columns[arm.question];
        if (projected + arm_width > limit) return false;
        if (arm_width > width) width = arm_width;
    }
    auto tail            = syntax.conditionals[end - usize(1)].colon;
    auto tail_width      = line.width - plan.token_columns[tail];
    auto align_questions = column + width <= limit && column + tail_width <= limit;
    auto last_question   = align_questions ? column : question_at(end - usize(1));
    if (last_question + tail_width > limit) return false;
    for (auto index = begin; index < end; ++index) {
        const auto& arm = syntax.conditionals[index];
        if (align_questions) {
            auto spaces = usize(plan.gaps[arm.question].flat_spaces) + column - question_at(index);
            set_gap_spaces(plan, arm.question, static_cast<unsigned>(spaces.to_primitive()));
        }
        auto  desired       = arm.colon == tail ? last_question : base;
        auto& colon         = plan.gaps[arm.colon];
        colon.anchor        = anchor;
        colon.anchor_offset = static_cast<unsigned>((desired - base).to_primitive());
        set_gap_break(plan, arm.colon, desired, style);
    }
    return true;
}

enum class ArmBreak
{
    Flat,
    HangArguments,
    MoveArguments,
    StackArguments
};

struct ArmLayout {
    ArmBreak breaking { ArmBreak::Flat };
    usize    call { usize::MAX };
};

auto fit_conditional_arm(const FormatSyntax& syntax,
                         const LayoutPlan&   plan,
                         TokenRange          arm,
                         usize               tail,
                         usize               column,
                         const FormatStyle&  style) -> Option<ArmLayout> {
    auto width = token_range_width(syntax, plan, { arm.begin, tail }, style, true);
    auto limit = usize(style.column_limit);
    if (width.is_some() && column + *width <= limit) return Some(ArmLayout {});
    auto call = direct_argument_call(syntax, arm);
    if (call >= syntax.groups.len()) return None();
    const auto& group = syntax.groups[call];
    const auto& state = plan.groups[call];
    if (group.items.is_empty() || state.expanded) return None();
    auto first  = group.items[usize {}].begin;
    auto prefix = token_range_width(syntax, plan, { arm.begin, first }, style, true);
    if (prefix.is_none() || column + *prefix > limit || ! plan.gaps[first].editable) return None();
    auto arguments  = column + *prefix + usize(plan.gaps[first].flat_spaces);
    auto last       = group.items[group.items.len() - usize(1)];
    auto last_width = token_range_width(syntax, plan, { last.begin, tail }, style, true);
    auto hanging    = ! state.after_open && group.items.len() > usize(1) && last_width.is_some() &&
                      arguments + *last_width <= limit &&
                      argument_items_fit(syntax, plan, group, arguments, style);
    if ((! hanging || group.items.len() > usize(2)) &&
        (group.items.len() == usize(1) || group_next_line(group, style))) {
        auto suffix = token_range_width(syntax, plan, { first, tail }, style, true);
        if (suffix.is_some() && column + usize(style.continuation_indent_width) + *suffix <= limit)
            return Some(ArmLayout { ArmBreak::MoveArguments, call });
    }
    if (hanging) return Some(ArmLayout { ArmBreak::HangArguments, call });
    auto indent = column + usize(style.continuation_indent_width);
    if (group.items.len() > usize(1) && group_one_per_line(group, style) && last_width.is_some() &&
        indent + *last_width <= limit && argument_items_fit(syntax, plan, group, indent, style)) {
        for (const auto& item : group.items)
            if (! plan.gaps[item.begin].editable) return None();
        return Some(ArmLayout { ArmBreak::StackArguments, call });
    }
    return None();
}

auto apply_conditional_arm(const FormatSyntax& syntax,
                           LayoutPlan&         plan,
                           ArmLayout           layout,
                           usize               begin,
                           const FormatStyle&  style) -> void {
    if (layout.breaking == ArmBreak::Flat) return;
    plan.groups[layout.call].tried_next_line = true;
    if (layout.breaking != ArmBreak::HangArguments) {
        plan.groups[layout.call].base_anchor = begin;
        break_after_group_open(syntax, plan, layout.call, style);
    }
    if (layout.breaking != ArmBreak::MoveArguments)
        break_group(syntax, plan, layout.call, usize::MAX, style);
}

auto conditional_arm_breaks(const FormatSyntax& syntax, ArmLayout arm) -> usize {
    if (arm.breaking == ArmBreak::HangArguments)
        return syntax.groups[arm.call].items.len() - usize(1);
    if (arm.breaking == ArmBreak::StackArguments) return syntax.groups[arm.call].items.len();
    return usize(arm.breaking == ArmBreak::MoveArguments ? 1u : 0u);
}

auto wrap_conditional_calls(const FormatSyntax&          syntax,
                            LayoutPlan&                  plan,
                            const PlannedLine&           line,
                            const ConditionalExpression& conditional,
                            const FormatStyle&           style) -> bool {
    if (style.bin_pack_arguments || ! style.align_after_open_bracket ||
        conditional.extent.end > line.extent.end)
        return false;
    auto yes = conditional.question, no = conditional.colon;
    auto tail = conditional.extent.end;
    for (; tail < line.extent.end; ++tail)
        if (! syntax.is(tail, ")"_str) && ! syntax.is(tail, "}"_str) && ! syntax.is(tail, ";"_str))
            return false;
    auto        yes_offset   = plan.token_columns[conditional.true_begin] - plan.token_columns[yes];
    auto        no_offset    = plan.token_columns[conditional.false_begin] - plan.token_columns[no];
    auto        first        = TokenRange { conditional.true_begin, no };
    auto        second       = TokenRange { conditional.false_begin, conditional.extent.end };
    auto        original     = plan.token_columns[yes];
    auto        condition    = conditional.condition_begin;
    auto        current      = plan.token_columns[condition];
    auto        continuation = continuation_column(plan, condition);
    const auto& condition_gap = plan.gaps[condition];
    auto        can_move_condition =
        condition > line.extent.begin &&
        syntax.tokens[condition - usize(1)].syntax.operator_role == OperatorRole::Assignment &&
        condition_gap.editable && condition_gap.breaking == GapBreak::Soft &&
        condition_gap.group == usize::MAX && continuation < current;
    struct Placement {
        bool move_condition;
        bool split_operators;
    };
    Placement selected {};
    usize     selected_column {};
    ArmLayout true_layout, false_layout;
    auto      breaks = usize::MAX;
    auto      stacks = usize::MAX;
    for (auto placement : { Placement { false, false },
                            Placement { false, true },
                            Placement { true, false },
                            Placement { true, true } }) {
        if (placement.move_condition && ! can_move_condition) continue;
        auto condition_column = placement.move_condition ? continuation : current;
        auto width            = original - current;
        auto column = condition_column +
                      (placement.split_operators ? usize(style.continuation_indent_width) : width);
        if (column >= usize(style.column_limit) ||
            (placement.split_operators &&
             condition_column + width - usize(plan.gaps[yes].flat_spaces) >
                 usize(style.column_limit)))
            continue;
        auto true_arm  = fit_conditional_arm(syntax, plan, first, no, column + yes_offset, style);
        auto false_arm = fit_conditional_arm(syntax, plan, second, tail, column + no_offset, style);
        if (true_arm.is_none() || false_arm.is_none()) continue;
        auto total =
            usize(placement.move_condition ? 1u : 0u) + usize(placement.split_operators ? 1u : 0u) +
            conditional_arm_breaks(syntax, *true_arm) + conditional_arm_breaks(syntax, *false_arm);
        auto stacked = usize(true_arm->breaking == ArmBreak::StackArguments ? 1u : 0u) +
                       usize(false_arm->breaking == ArmBreak::StackArguments ? 1u : 0u);
        if (total > breaks || (total == breaks && stacked >= stacks)) continue;
        breaks          = total;
        stacks          = stacked;
        selected        = placement;
        selected_column = column;
        true_layout     = *true_arm;
        false_layout    = *false_arm;
    }
    if (breaks == usize::MAX) return false;
    if (selected.move_condition) set_gap_break(plan, condition, continuation, style);
    if (selected.split_operators) {
        plan.gaps[yes].anchor_offset = style.continuation_indent_width;
        set_gap_break(plan, yes, selected_column, style);
    }
    plan.gaps[no].anchor        = yes;
    plan.gaps[no].anchor_offset = 0;
    set_gap_break(plan, no, selected_column, style);
    rebuild_lines(syntax, plan, style);
    apply_conditional_arm(syntax, plan, true_layout, first.begin, style);
    apply_conditional_arm(syntax, plan, false_layout, second.begin, style);
    return true;
}

auto conditional_argument_group(const FormatSyntax&          syntax,
                                const LayoutPlan&            plan,
                                const ConditionalExpression& conditional) -> usize {
    auto id = plan.gaps[conditional.condition_begin].group;
    if (id >= syntax.groups.len()) return usize::MAX;
    const auto& group = syntax.groups[id];
    if (group.kind != GroupKind::Arguments || ! group.safe || group.items.len() < usize(2))
        return usize::MAX;
    for (const auto& item : group.items)
        if (item.begin == conditional.condition_begin && item.end == conditional.extent.end)
            return id;
    return usize::MAX;
}

auto fit_conditional_argument(const FormatSyntax&          syntax,
                              const LayoutPlan&            plan,
                              const FormatGroup&           group,
                              const ConditionalExpression& conditional,
                              usize                        column,
                              const FormatStyle&           style) -> Option<usize> {
    auto begin = conditional.condition_begin;
    auto yes   = conditional.question;
    auto no    = conditional.colon;
    if (plan.gaps[yes].paired != no || ! plan.gaps[yes].editable || ! plan.gaps[no].editable ||
        plan.gaps[yes].broken || plan.gaps[no].broken)
        return None();
    auto limit  = usize(style.column_limit);
    auto prefix = token_range_width(syntax, plan, { begin, no }, style, true);
    if (prefix.is_none() || column + *prefix > limit) return None();
    auto question_column = column + plan.token_columns[yes] - plan.token_columns[begin];
    for (const auto& item : group.items) {
        auto end = item.end + usize(1);
        if (item.end == group.close) end = closing_punctuation_end(syntax, plan, end);
        auto split = item.begin == begin;
        auto width = token_range_width(syntax, plan, { split ? no : item.begin, end }, style, true);
        if (width.is_none() || (split ? question_column : column) + *width > limit) return None();
    }
    return Some(question_column);
}

auto wrap_conditional_arguments(const FormatSyntax& syntax,
                                LayoutPlan&         plan,
                                usize               line,
                                const FormatStyle&  style) -> bool {
    for (const auto& conditional : syntax.conditionals) {
        auto begin = conditional.condition_begin;
        auto id    = conditional_argument_group(syntax, plan, conditional);
        if (id >= syntax.groups.len()) continue;
        const auto& group = syntax.groups[id];
        const auto& state = plan.groups[id];
        if (state.expanded || state.tried_next_line || plan.token_lines[group.open] != line ||
            plan.token_lines[group.close] != line)
            continue;
        auto first    = group.items[usize {}].begin;
        auto width    = group_next_line_width(syntax, plan, id, style);
        auto can_pack = group_next_line(group, style) && width.is_some() &&
                        state.continuation_indent + *width <= usize(style.column_limit) &&
                        plan.gaps[first].editable;
        if (can_pack && group.items.len() > usize(2)) {
            break_group(syntax, plan, id, begin, style);
            return true;
        }
        if (can_align_arguments(syntax, plan, id, style)) {
            plan.groups[id].tried_next_line = true;
            break_group(syntax, plan, id, begin, style);
            return true;
        }
        if (can_pack) {
            break_group(syntax, plan, id, begin, style);
            return true;
        }
        if (style.bin_pack_arguments || ! style.align_after_open_bracket ||
            style.align_operands != OperandAlignment::Align ||
            ! style.break_before_ternary_operators || ! plan.gaps[first].editable ||
            plan.gaps[first].broken)
            continue;
        for (bool move : { false, true }) {
            if (! move && state.after_open) continue;
            auto column = move ? state.continuation_indent : plan.token_columns[first];
            auto colon  = fit_conditional_argument(syntax, plan, group, conditional, column, style);
            if (colon.is_none()) continue;
            plan.groups[id].tried_next_line = true;
            if (move) break_after_group_open(syntax, plan, id, style);
            break_group(syntax, plan, id, begin, style);
            auto& gap         = plan.gaps[conditional.colon];
            gap.anchor        = conditional.question;
            gap.anchor_offset = 0;
            set_gap_break(plan, conditional.colon, *colon, style);
            return true;
        }
    }
    return false;
}

auto wrap_aligned_conditional(const FormatSyntax& syntax,
                              LayoutPlan&         plan,
                              usize               line_index,
                              const FormatStyle&  style,
                              bool                flat_arms_only = false) -> bool {
    if (style.align_operands != OperandAlignment::Align || ! style.break_before_ternary_operators)
        return false;
    const auto& line = plan.lines[line_index];
    if (line.multiline_token) return false;
    auto limit = usize(style.column_limit);
    for (auto id = usize {}; id < syntax.conditionals.len(); ++id) {
        const auto& conditional = syntax.conditionals[id];
        if (conditional.condition_begin < line.extent.begin || conditional.colon >= line.extent.end)
            continue;
        if (flat_arms_only && ! syntax.starts_statement_value(conditional.condition_begin))
            continue;
        auto end = false_conditional_chain_end(syntax, id);
        if (end > syntax.conditionals.len()) continue;
        if (end > id + usize(1)) {
            if (! flat_arms_only &&
                wrap_aligned_conditional_chain(syntax, plan, line, id, end, style))
                return true;
            continue;
        }
        auto  question = conditional.question, colon = conditional.colon;
        auto& yes = plan.gaps[question];
        auto& no  = plan.gaps[colon];
        if (yes.paired != colon || ! yes.editable || ! no.editable || yes.broken || no.broken)
            continue;
        auto question_column = plan.token_columns[question];
        auto colon_column    = plan.token_columns[colon];
        auto prefix          = colon_column - usize(no.flat_spaces);
        auto suffix          = line.width - colon_column;
        if (prefix <= limit && question_column + suffix <= limit) {
            no.anchor        = question;
            no.anchor_offset = 0;
            set_gap_break(plan, colon, question_column, style);
            return true;
        }
        if (flat_arms_only) continue;
        auto condition        = conditional.condition_begin;
        auto condition_column = plan.token_columns[condition];
        auto first_line       = question_column - usize(yes.flat_spaces);
        auto indent           = condition_column + usize(style.continuation_indent_width);
        auto argument_group =
            conditional.condition_begin == usize {}
                ? usize::MAX
                : syntax.tokens[conditional.condition_begin - usize(1)].syntax.group_id;
        auto fits = [&](usize before, usize arm_indent) -> bool {
            return before <= limit && arm_indent + prefix - question_column <= limit &&
                   arm_indent + suffix <= limit;
        };
        if (first_line > limit && fits(usize {}, indent)) {
            for (auto index = condition + usize(1); index < question; ++index) {
                const auto& gap = plan.gaps[index];
                auto        op  = style.break_before_binary_operators == BinaryOperatorBreak::None
                                      ? index - usize(1)
                                      : index;
                auto        column = plan.token_columns[index];
                if ((! syntax.is(op, "&&"_str) && ! syntax.is(op, "||"_str)) || ! gap.editable ||
                    gap.broken || gap.breaking != GapBreak::Soft || gap.anchor != condition ||
                    gap.anchor_offset != style.continuation_indent_width * 2 ||
                    column - usize(gap.flat_spaces) > limit ||
                    continuation_column(plan, index) + first_line - column > limit)
                    continue;
                set_gap_break(plan, index, continuation_column(plan, index), style);
                set_gap_break(plan, question, indent, style);
                set_gap_break(plan, colon, indent, style);
                return true;
            }
        }
        if (! fits(first_line, indent) && argument_group < syntax.groups.len()) {
            const auto& call       = syntax.groups[argument_group];
            auto        next       = plan.groups[argument_group].continuation_indent;
            auto        arm_indent = next + usize(style.continuation_indent_width);
            if (call.kind == GroupKind::Arguments && call.safe &&
                ! plan.groups[argument_group].expanded && call.items.len() == usize(1) &&
                call.items[usize {}].begin == condition &&
                call.items[usize {}].end == conditional.extent.end &&
                plan.gaps[condition].editable && ! plan.gaps[condition].broken &&
                next < condition_column && next + line.width - condition_column > limit &&
                fits(next + first_line - condition_column, arm_indent)) {
                break_after_group_open(syntax, plan, argument_group, style);
                first_line = next + first_line - condition_column;
                indent     = arm_indent;
            }
        }
        if (! fits(first_line, indent)) {
            if (wrap_conditional_calls(syntax, plan, line, conditional, style)) return true;
            continue;
        }
        yes.anchor_offset = style.continuation_indent_width;
        no.anchor_offset  = style.continuation_indent_width;
        set_gap_break(plan, question, indent, style);
        set_gap_break(plan, colon, indent, style);
        return true;
    }
    return false;
}

auto break_fitting_initializer_close(const FormatSyntax& syntax,
                                     LayoutPlan&         plan,
                                     usize               group_index,
                                     usize               line_index,
                                     const FormatStyle&  style) -> bool {
    if (group_index >= syntax.groups.len() || style.braced_list_style != BracedListStyle::Block)
        return false;
    const auto& group = syntax.groups[group_index];
    auto        close = group.close;
    if (! group.safe || group.kind != GroupKind::Initializer ||
        plan.token_lines[close] != line_index || ! plan.gaps[close].editable ||
        plan.gaps[close].broken)
        return false;
    if (group.items.len() == usize(1)) {
        auto item = group.items[usize {}];
        if (item.end == item.begin + usize(1) &&
            syntax.tokens[item.begin].source.kind == lexical::TokenKind::StringLiteral)
            return false;
    }
    auto limit        = usize(style.column_limit);
    auto before_close = plan.token_columns[close - usize(1)] +
                        advance_columns(syntax.text(close - usize(1)), usize {}, style.tab_width);
    auto base         = plan.groups[group_index].base_indent;
    auto remaining    = plan.lines[line_index].width - plan.token_columns[close];
    if (before_close > limit || base + remaining > limit) return false;
    set_gap_break(plan, close, base, style);
    return true;
}

auto relax_aligned_continuation(const FormatSyntax& syntax,
                                LayoutPlan&         plan,
                                const PlannedLine&  line,
                                const FormatStyle&  style) -> bool {
    auto  first  = line.extent.begin;
    auto& gap    = plan.gaps[first];
    auto  column = plan.token_columns[first];
    if (! gap.editable || ! gap.broken || gap.anchor >= plan.token_columns.len() ||
        column <= gap.indent || gap.indent + line.width - column > usize(style.column_limit))
        return false;
    auto id = gap.group;
    if (id >= syntax.groups.len()) return false;
    const auto& group = syntax.groups[id];
    if (! group.safe ||
        (group.kind != GroupKind::Arguments && group.kind != GroupKind::Parameters &&
         ! plan.groups[id].hang_initializer && ! template_list(group)) ||
        group.items.is_empty() || plan.groups[id].expanded ||
        ! plan.gaps[group.items[usize {}].begin].editable)
        return false;
    break_after_group_open(syntax, plan, id, style);
    break_group(syntax, plan, id, first, style);
    return true;
}

auto wrap_empty_block_close(const FormatSyntax& syntax,
                            LayoutPlan&         plan,
                            const PlannedLine&  line,
                            const FormatStyle&  style) -> bool {
    auto close = line.extent.end - usize(1);
    if (syntax.is(close, ";"_str) && close > line.extent.begin) --close;
    if (! syntax.is(close, "}"_str) || close <= line.extent.begin ||
        syntax.tokens[close].syntax.pair != close - usize(1) || ! plan.gaps[close].editable ||
        plan.gaps[close].broken)
        return false;
    auto block = syntax.tokens[close].syntax.block;
    auto open  = close - usize(1);
    if ((! record(block) && block != BlockKind::Function) ||
        plan.token_columns[open] + usize(1) > usize(style.column_limit))
        return false;
    if (block == BlockKind::Function) {
        auto list = pending_list(syntax, plan, open - usize(1), style);
        if (list < syntax.groups.len() && syntax.groups[list].close == open) {
            break_group(syntax, plan, list, open, style);
            return true;
        }
    }
    set_gap_break(plan, close, plan.gaps[close].indent, style);
    plan.gaps[close].breaking = GapBreak::Hard;
    return true;
}

auto member_chain_in_returned_group(const FormatSyntax& syntax,
                                    const LayoutPlan&   plan,
                                    usize               anchor,
                                    const FormatStyle&  style) -> bool {
    auto id = plan.gaps[anchor].group;
    if (id >= syntax.groups.len()) return false;
    const auto& group = syntax.groups[id];
    if (! group.safe ||
        (group.kind != GroupKind::Arguments && ! plan.groups[id].hang_initializer) ||
        group.items.len() != usize(1) || group.items[usize {}].begin != anchor)
        return false;
    auto end = group.kind == GroupKind::Arguments ? group.close : syntax.previous_token(group.open);
    if (end >= syntax.tokens.len()) return false;
    auto callee    = member_receiver_start(syntax, end);
    auto statement = syntax.tokens[callee].syntax.statement_id;
    if (statement >= syntax.statements.len() ||
        syntax.statements[statement].kind != StatementKind::Return ||
        ! syntax.starts_statement_value(callee))
        return false;
    auto width = group_next_line_width(syntax, plan, id, style);
    return width.is_some() &&
           plan.groups[id].continuation_indent + *width > usize(style.column_limit);
}

auto anchor_existing_nested_member_breaks(const FormatSyntax& syntax,
                                          LayoutPlan&         plan,
                                          const FormatStyle&  style) -> void {
    if (style.column_limit == 0 || ! style.align_after_open_bracket) return;
    for (auto index = usize(1); index < syntax.tokens.len(); ++index) {
        auto& gap    = plan.gaps[index];
        auto  anchor = gap.indent_anchor;
        if (! gap.member_access || ! gap.broken || ! gap.editable || anchor >= index ||
            ! member_chain_in_returned_group(syntax, plan, anchor, style))
            continue;
        gap.anchor        = anchor;
        gap.anchor_offset = style.continuation_indent_width;
        gap.indent_anchor = usize::MAX;
    }
}

auto wrap_terminal_member_argument(const FormatSyntax& syntax,
                                   LayoutPlan&         plan,
                                   const PlannedLine&  line,
                                   usize               member,
                                   const FormatStyle&  style) -> bool {
    auto open = syntax.next_token(syntax.next_token(member));
    if (! syntax.is(open, "("_str) || style.bin_pack_arguments) return false;
    auto id = syntax.tokens[open].syntax.group_id;
    if (id >= syntax.groups.len()) return false;
    const auto& call  = syntax.groups[id];
    const auto& state = plan.groups[id];
    if (! call.safe || call.kind != GroupKind::Arguments || call.items.len() != usize(1) ||
        state.expanded || ! syntax.is(call.close + usize(1), ";"_str) ||
        call.close + usize(2) != line.extent.end)
        return false;
    auto first = call.items[usize {}].begin;
    auto width = group_next_line_width(syntax, plan, id, style);
    auto limit = usize(style.column_limit);
    if (! plan.gaps[first].editable || plan.gaps[first].broken ||
        plan.token_columns[open] + usize(1) > limit || width.is_none() ||
        state.continuation_indent + *width > limit)
        return false;
    plan.groups[id].tried_next_line = true;
    break_after_group_open(syntax, plan, id, style);
    return true;
}

auto wrap_member_access(const FormatSyntax& syntax,
                        LayoutPlan&         plan,
                        usize               line_index,
                        const FormatStyle&  style,
                        bool                indexed_receiver = false) -> bool {
    if (! style.align_after_open_bracket) return false;
    const auto& line = plan.lines[line_index];
    if (line.multiline_token) return false;
    auto limit = usize(style.column_limit);
    for (auto first = line.extent.begin + usize(1); first < line.extent.end; ++first) {
        const auto& gap    = plan.gaps[first];
        auto        anchor = gap.indent_anchor;
        if (! gap.member_access || ! gap.editable || gap.broken || anchor >= first ||
            plan.token_columns[first] > limit)
            continue;
        auto owner = syntax.tokens[anchor].syntax.statement_id;
        if (indexed_receiver &&
            (! syntax.is(first - usize(1), "]"_str) || owner >= syntax.statements.len() ||
             syntax.statements[owner].kind != StatementKind::Return))
            continue;
        auto statement_value = syntax.starts_statement_value(anchor);
        if (! statement_value && ! member_chain_in_returned_group(syntax, plan, anchor, style))
            continue;
        auto before = fitting_expression_break(plan, line_index, first, line.width, style);
        if (before.is_some()) {
            set_gap_break(plan, *before, continuation_column(plan, *before), style);
            return true;
        }
        if (statement_value && owner < syntax.statements.len() &&
            syntax.statements[owner].kind == StatementKind::Declaration &&
            wrap_terminal_member_argument(syntax, plan, line, first, style))
            return true;
        auto align = anchor;
        if (statement_value && owner < syntax.statements.len() &&
            syntax.statements[owner].kind == StatementKind::Return)
            align = syntax.statements[owner].extent.begin;
        auto indent  = plan.token_columns[align] + usize(style.continuation_indent_width);
        auto start   = plan.token_columns[first];
        auto matches = [&](usize index) -> bool {
            const auto& next = plan.gaps[index];
            return next.member_access && next.editable && ! next.broken &&
                   next.indent_anchor == anchor;
        };
        bool fits = true;
        for (auto index = first + usize(1); index < line.extent.end; ++index) {
            if (! matches(index)) continue;
            auto column = plan.token_columns[index];
            if (indent + column - start > limit) {
                fits = false;
                break;
            }
            start = column;
        }
        if (! fits || indent + line.width - start > limit) continue;
        for (auto index = first; index < line.extent.end; ++index) {
            if (! matches(index)) continue;
            auto& member         = plan.gaps[index];
            member.anchor        = align;
            member.anchor_offset = style.continuation_indent_width;
            member.indent_anchor = usize::MAX;
            set_gap_break(plan, index, indent, style);
        }
        return true;
    }
    return false;
}

auto break_constructor_parameter_attributes(const FormatSyntax& syntax,
                                            LayoutPlan&         plan,
                                            const FormatStyle&  style) -> void {
    if (style.break_after_attributes != AttributeBreakStyle::Always) return;
    for (const auto& statement : syntax.statements) {
        auto id   = statement.parameters_group;
        auto name = statement.name_index;
        if (id >= syntax.groups.len() || name >= syntax.tokens.len() ||
            syntax.is(syntax.previous_token(name), "~"_str) ||
            ! special_member_name(syntax, statement.scope_id, statement.extent.begin, name))
            continue;
        const auto& group = syntax.groups[id];
        if (! group.safe) continue;
        for (auto index = group.items.len(); index != usize {};) {
            const auto& item  = group.items[--index];
            auto        after = item.begin;
            while (after < item.end &&
                   syntax.tokens[after].syntax.square_role == SquareRole::Attribute &&
                   syntax.tokens[after].syntax.pair < item.end)
                after = syntax.next_token(syntax.tokens[after].syntax.pair);
            if (after == item.begin || after >= item.end || ! plan.gaps[after].editable) continue;
            auto& gap         = plan.gaps[after];
            gap.anchor        = item.begin;
            gap.anchor_offset = 0;
            gap.breaking      = GapBreak::Hard;
            set_gap_break(plan, after, plan.token_columns[item.begin], style);
            plan.groups[id].tried_next_line = true;
            break_group(syntax, plan, id, after, style);
            rebuild_lines(syntax, plan, style);
            break;
        }
    }
}

auto wrap_lines(const FormatSyntax& syntax, LayoutPlan& plan, const FormatStyle& style) -> void {
    rebuild_lines(syntax, plan, style);
    break_constructor_parameter_attributes(syntax, plan, style);
    anchor_existing_nested_member_breaks(syntax, plan, style);
    for (auto group_index = usize {}; group_index < syntax.groups.len(); ++group_index) {
        const auto& group = syntax.groups[group_index];
        if (group.safe && group.kind == GroupKind::Initializer && group.trailing_separator() &&
            ! group.items.is_empty() && plan.gaps[group.items[usize {}].begin].editable) {
            break_after_group_open(syntax, plan, group_index, style);
            break_group(syntax, plan, group_index, usize::MAX, style);
        }
        if (group.safe && group.kind == GroupKind::Parameters &&
            style.bin_pack_parameters == ParameterPacking::AlwaysOnePerLine) {
            for (auto item = usize(1); item < group.items.len(); ++item) {
                auto index = group.items[item].begin;
                if (plan.gaps[index].editable)
                    set_gap_break(plan, index, continuation_column(plan, index), style);
            }
        }
        auto attributed_constructor =
            group.kind == GroupKind::ConstructorInitializers && group.header_begin < group.open &&
            style.break_after_attributes == AttributeBreakStyle::Always &&
            syntax.tokens[group.header_begin].syntax.square_role == SquareRole::Attribute &&
            syntax.tokens[group.close].syntax.pair > group.close + usize(1);
        auto force_constructor =
            group.kind == GroupKind::ConstructorInitializers &&
            (attributed_constructor ||
             style.pack_constructor_initializers == ConstructorPacking::Never ||
             style.pack_constructor_initializers == ConstructorPacking::NextLineOnly ||
             (style.pack_constructor_initializers == ConstructorPacking::BinPack &&
              style.break_constructor_initializers == ConstructorBreak::BeforeComma));
        auto force_inheritance = group.kind == GroupKind::Inheritance &&
                                 (style.break_inheritance_list == InheritanceBreak::BeforeComma ||
                                  style.break_inheritance_list == InheritanceBreak::AfterComma);
        if (group.safe && (force_constructor || force_inheritance))
            break_group(syntax, plan, group_index, usize::MAX, style);
    }
    if (style.column_limit == 0) {
        refresh_layout_indents(syntax, plan, style);
        return;
    }
    auto max_passes = syntax.tokens.len() + syntax.groups.len() * usize(2);
    for (auto pass = usize {}; pass < max_passes; ++pass) {
        refresh_layout_indents(syntax, plan, style);
        if (wrap_multiline_arguments(syntax, plan, style)) continue;
        if (wrap_multiline_constructors(syntax, plan, style)) continue;
        if (wrap_multiline_if_condition(syntax, plan, style)) continue;
        auto opening = usize::MAX;
        for (auto index = usize {}; index < syntax.groups.len(); ++index) {
            const auto& group = syntax.groups[index];
            const auto& state = plan.groups[index];
            if (! group.safe || ! state.after_open || state.expanded || group.items.is_empty())
                continue;
            auto first = group.items[usize {}].begin;
            if (first >= group.close || ! plan.gaps[first].editable || plan.gaps[first].broken)
                continue;
            auto width = group_unwrapped_width(syntax, plan, group, style);
            if (width.is_some() && plan.token_columns[first] + *width > usize(style.column_limit) &&
                (opening == usize::MAX || group.open < syntax.groups[opening].open))
                opening = index;
        }
        if (opening != usize::MAX) {
            auto constructor = pending_list(syntax, plan, syntax.groups[opening].open, style);
            if (constructor != usize::MAX) {
                break_group(syntax, plan, constructor, usize::MAX, style);
                continue;
            }
            break_after_group_open(syntax, plan, opening, style);
            break_group(syntax, plan, opening, usize::MAX, style);
            continue;
        }
        auto chosen        = usize::MAX;
        auto overflow_line = usize::MAX;
        auto line_index    = usize {};
        bool realigned {};
        for (const auto& line : plan.lines) {
            if (line.width <= usize(style.column_limit)) {
                ++line_index;
                continue;
            }
            if (wrap_empty_block_close(syntax, plan, line, style) ||
                relax_aligned_continuation(syntax, plan, line, style)) {
                realigned = true;
                break;
            }
            auto fallback = usize::MAX;
            auto member   = usize::MAX;
            for (auto index = line.extent.begin + usize(1); index < line.extent.end; ++index) {
                const auto& gap = plan.gaps[index];
                if (gap.editable && ! gap.broken && gap.breaking == GapBreak::Soft) {
                    if (gap.member_access) {
                        if (plan.token_columns[index] <= usize(style.column_limit)) member = index;
                        continue;
                    }
                    if (fallback == usize::MAX) fallback = index;
                    if (plan.token_columns[index] <= usize(style.column_limit)) chosen = index;
                }
            }
            if (chosen == usize::MAX) chosen = member < syntax.tokens.len() ? member : fallback;
            if (chosen != usize::MAX) {
                overflow_line = line_index;
                break;
            }
            ++line_index;
        }
        if (realigned) continue;
        if (chosen == usize::MAX) {
            if (expand_long_lambda(syntax, plan, style)) continue;
            break;
        }
        auto arrow = fitting_return_break(syntax, plan, overflow_line, style);
        if (arrow.is_some()) {
            set_gap_break(plan, *arrow, continuation_column(plan, *arrow), style);
            continue;
        }
        if (wrap_direct_initializer(syntax, plan, overflow_line, style)) continue;
        if (wrap_before_call_operand(syntax, plan, overflow_line, style)) continue;
        if (wrap_return_operands(syntax, plan, overflow_line, style)) continue;
        auto constructor = pending_list(syntax, plan, chosen, style);
        if (constructor != usize::MAX) {
            break_group(syntax, plan, constructor, chosen, style);
            continue;
        }
        if (wrap_aligned_conditional(syntax, plan, overflow_line, style, true)) continue;
        if (wrap_nested_call_statement(syntax, plan, overflow_line, style)) continue;
        if (wrap_nested_member_suffix(syntax, plan, overflow_line, style)) continue;
        if (wrap_flat_nested_argument(syntax, plan, overflow_line, style)) continue;
        if (wrap_conditional_arguments(syntax, plan, overflow_line, style)) continue;
        if (wrap_aligned_conditional(syntax, plan, overflow_line, style)) continue;
        if (wrap_member_access(syntax, plan, overflow_line, style, true)) continue;
        auto parameters = pending_parameter_group(syntax, plan, overflow_line, style);
        if (parameters.is_some()) {
            if (! wrap_declarator_name(syntax, plan, *parameters, overflow_line, style))
                break_group(syntax, plan, *parameters, chosen, style);
            continue;
        }
        auto condition = pending_hanging_arguments(syntax, plan, overflow_line, style);
        auto expanded  = pending_expanded_arguments(syntax, plan, overflow_line, style);
        if (expanded < syntax.groups.len() && condition.group < syntax.groups.len() &&
            syntax.groups[expanded].open < syntax.groups[condition.group].open &&
            syntax.groups[condition.group].close < syntax.groups[expanded].close) {
            break_after_group_open(syntax, plan, expanded, style);
            break_group(syntax, plan, expanded, chosen, style);
            continue;
        }
        if (condition.group < syntax.groups.len()) {
            if (is_final_negated_if_operand(syntax, syntax.groups[condition.group]))
                plan.groups[condition.group].tried_next_line = true;
            if (condition.operator_break < syntax.tokens.len()) {
                plan.groups[condition.group].tried_next_line = true;
                auto first  = syntax.groups[condition.group].items[usize {}].begin;
                auto indent = plan.token_columns[first] +
                              usize(plan.gaps[condition.operator_break].anchor_offset);
                set_gap_break(plan, condition.operator_break, indent, style);
            }
            break_group(syntax, plan, condition.group, chosen, style);
            continue;
        }
        if (wrap_nested_arguments(syntax, plan, overflow_line, style)) continue;
        if (wrap_call_in_braced_list(syntax, plan, overflow_line, style)) continue;
        if (expanded < syntax.groups.len()) {
            break_after_group_open(syntax, plan, expanded, style);
            break_group(syntax, plan, expanded, chosen, style);
            continue;
        }
        auto list = pending_one_per_line_list(syntax, plan, overflow_line, style);
        if (list < syntax.groups.len()) {
            if (! wrap_type_alias(syntax, plan, list, style))
                break_group(syntax, plan, list, chosen, style);
            continue;
        }
        if (wrap_member_access(syntax, plan, overflow_line, style)) continue;
        auto next_line     = usize::MAX;
        auto next_line_end = usize {};
        for (auto index = usize {}; index < syntax.groups.len(); ++index) {
            const auto& group = syntax.groups[index];
            const auto& state = plan.groups[index];
            if (! group.safe || group.items.is_empty() || state.tried_next_line ||
                ! group_next_line(group, style) || group.open >= plan.token_lines.len() ||
                plan.token_lines[group.open] != overflow_line)
                continue;
            auto first = group.items[usize {}].begin;
            if (first >= group.close || ! plan.gaps[first].editable || plan.gaps[first].broken)
                continue;
            if (keep_braced_call_prefix(syntax, plan, index, overflow_line, style)) continue;
            auto width      = group_flat_width(syntax, plan, group, style);
            auto next_width = group_next_line_width(syntax, plan, index, style);
            if (next_width.is_some() && (width.is_none() || *next_width > *width))
                width = next_width;
            if (width.is_some() && plan.token_columns[first] + *width > usize(style.column_limit) &&
                next_width.is_some() &&
                state.continuation_indent + *next_width <= usize(style.column_limit) &&
                (next_line == usize::MAX || group.open < syntax.groups[next_line].open)) {
                next_line     = index;
                next_line_end = plan.token_columns[first] + *width;
            }
        }
        if (next_line != usize::MAX && syntax.groups[next_line].kind == GroupKind::Arguments &&
            plan.token_columns[syntax.groups[next_line].open] + usize(1) >
                usize(style.column_limit)) {
            // Breaking inside the call cannot shorten the prefix through the opening paren.
            auto outer = fitting_expression_break(
                plan, overflow_line, syntax.groups[next_line].open, next_line_end, style);
            if (outer.is_some()) {
                chosen    = *outer;
                next_line = usize::MAX;
            }
        }
        auto group = plan.gaps[chosen].group;
        if (break_fitting_initializer_close(
                syntax, plan, next_line != usize::MAX ? next_line : group, overflow_line, style))
            continue;
        if (next_line != usize::MAX) {
            if (! wrap_single_argument_expression(syntax, plan, next_line, overflow_line, style))
                break_group(syntax, plan, next_line, chosen, style);
            continue;
        }
        if (group < syntax.groups.len() &&
            (syntax.groups[group].if_condition_close < syntax.tokens.len() ||
             syntax.groups[group].items.len() == usize(2)) &&
            can_align_arguments(syntax, plan, group, style) &&
            chosen == syntax.groups[group].items[usize {}].begin) {
            auto following = syntax.groups[group].items[usize(1)].begin;
            if (plan.gaps[following].editable) chosen = following;
        }
        set_gap_break(plan, chosen, continuation_column(plan, chosen), style);
        auto paired = plan.gaps[chosen].paired;
        if (paired < syntax.tokens.len() && plan.gaps[paired].editable)
            set_gap_break(plan, paired, continuation_column(plan, paired), style);
        break_group(syntax, plan, group, chosen, style);
    }
    refresh_layout_indents(syntax, plan, style);
}

auto pack_array_initializer(const FormatSyntax& syntax,
                            LayoutPlan&         plan,
                            usize               id,
                            const FormatStyle&  style) -> void {
    const auto& group = syntax.groups[id];
    if (! group.safe || group.kind != GroupKind::Initializer || group.items.len() < usize(5) ||
        ! group.trailing_separator())
        return;
    auto owner = syntax.tokens[group.open].syntax.statement_id;
    if (owner >= syntax.statements.len()) return;
    const auto& declaration = syntax.statements[owner];
    auto        assign      = syntax.previous_token(group.open);
    if (declaration.kind != StatementKind::Declaration || assign != declaration.assignment_index ||
        ! syntax.is(assign, "="_str) || ! syntax.is(syntax.previous_token(assign), "]"_str))
        return;

    Vec<usize> widths;
    for (const auto& item : group.items) {
        const auto& gap = plan.gaps[item.begin];
        if (! gap.editable || gap.breaking == GapBreak::Hard || syntax.is(item.begin, "."_str))
            return;
        for (auto token = item.begin; token < item.end; ++token)
            if (syntax.is(token, "{"_str) || syntax.is(token, "("_str) || syntax.is(token, "["_str))
                return;
        auto width =
            token_range_width(syntax, plan, { item.begin, item.end + usize(1) }, style, true);
        if (width.is_none()) return;
        widths.push(usize(*width));
    }
    auto indent = plan.groups[id].continuation_indent;
    auto limit  = usize(style.column_limit);
    if (indent >= limit) return;
    auto available = limit - indent;
    struct ColumnWidths {
        usize maximum {};
        usize minimum { usize::MAX };
    };
    Vec<ColumnWidths> best;
    auto              best_rows = widths.len();
    for (auto count = usize(2); count <= widths.len() && count <= limit / usize(3); ++count) {
        auto rows = (widths.len() + count - usize(1)) / count;
        if (rows >= best_rows) continue;
        Vec<ColumnWidths> columns;
        for (auto column = usize {}; column < count; ++column) columns.push(ColumnWidths {});
        for (auto index = usize {}; index < widths.len(); ++index) {
            auto& column = columns[index % count];
            auto  width  = widths[index];
            if (width > column.maximum) column.maximum = width;
            if (width < column.minimum) column.minimum = width;
        }
        auto required = count - usize(1);
        bool balanced = true;
        for (auto column = usize {}; column < count; ++column) {
            const auto& width = columns[column];
            required += width.maximum;
            if (column + usize(1) < count && width.maximum - width.minimum > usize(10))
                balanced = false;
        }
        if (balanced && required <= available) {
            best      = rstd::move(columns);
            best_rows = rows;
        }
    }
    if (best.is_empty()) return;
    for (auto index = usize(1); index < widths.len(); ++index) {
        auto column = index % best.len();
        auto begin  = group.items[index].begin;
        if (column == usize {})
            set_gap_break(plan, begin, indent, style);
        else {
            auto spaces = best[column - usize(1)].maximum - widths[index - usize(1)] + usize(1);
            set_gap_spaces(plan, begin, static_cast<unsigned>(spaces.to_primitive()));
        }
    }
}

auto pack_array_initializers(const FormatSyntax& syntax, LayoutPlan& plan, const FormatStyle& style)
    -> void {
    if (style.column_limit == 0 || ! style.align_after_open_bracket ||
        style.braced_list_style != BracedListStyle::Block)
        return;
    for (auto id = usize {}; id < syntax.groups.len(); ++id)
        pack_array_initializer(syntax, plan, id, style);
}

auto emit_layout(const FormatSyntax& syntax, LayoutPlan& plan) -> lexical::Result<String> {
    auto edits = Vec<WhitespaceEdit>::make();
    for (auto& gap : plan.gaps)
        if (gap.replacement.is_some() &&
            gap.replacement->as_str() != syntax.text(gap.span.begin, gap.span.end))
            edits.push(WhitespaceEdit { .span        = gap.span,
                                        .replacement = rstd::move(gap.replacement).unwrap() });
    for (auto& edit : plan.extra_edits) edits.push(rstd::move(edit));
    rstd::slice_::sort_unstable_by(
        edits.as_mut_slice().as_mut_ref(), [](const WhitespaceEdit& a, const WhitespaceEdit& b) {
            return a.span.begin != b.span.begin ? a.span.begin < b.span.begin
                                                : a.span.end < b.span.end;
        });
    auto output          = String::make();
    auto cursor          = usize {};
    auto previous_insert = usize::MAX;
    for (const auto& edit : edits) {
        if (edit.span.begin < cursor || edit.span.end < edit.span.begin ||
            edit.span.end > syntax.bytes().len() ||
            (edit.span.begin == edit.span.end && edit.span.begin == previous_insert))
            return Err(lexical::Error::make("overlapping format whitespace edits"_str));
        auto original = syntax.text(edit.span.begin, edit.span.end);
        for (auto byte : original.as_bytes())
            if (byte != u8(' ') && byte != u8('\t') && byte != u8('\r') && byte != u8('\n') &&
                byte != u8('\f') && byte != u8('\v'))
                return Err(lexical::Error::make("format edit would change a source token"_str));
        output.push_str(syntax.text(cursor, edit.span.begin));
        output.push_str(edit.replacement.as_str());
        cursor          = edit.span.end;
        previous_insert = edit.span.begin == edit.span.end ? edit.span.begin : usize::MAX;
    }
    output.push_str(syntax.text(cursor, syntax.bytes().len()));
    return Ok(rstd::move(output));
}

} // namespace lito::frontend::format
