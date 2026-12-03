export module lito.frontend.format:alignment;

import rstd;
import lito.frontend.lexical;
import :model;
import :style;
import :lines;

using namespace rstd::prelude;
using namespace rstd::literals;

export namespace lito::frontend::format
{

enum class AlignmentKind
{
    Declaration,
    Assignment,
    TrailingComment
};

struct AlignmentCandidate {
    usize token { usize::MAX };
    usize end {};
    bool  ends_group {};
};

auto alignment_candidate(const FormatSyntax& syntax,
                         const LayoutPlan&   plan,
                         const PlannedLine&  line,
                         AlignmentKind       kind) -> AlignmentCandidate {
    if (line.multiline_token) return {};
    if (kind == AlignmentKind::TrailingComment) {
        if (line.extent.end <= line.extent.begin + usize(1)) return {};
        auto last = line.extent.end - usize(1);
        return { syntax.tokens[last].source.line_comment ? last : usize::MAX, line.extent.end };
    }
    if (kind == AlignmentKind::Declaration && syntax.is(line.extent.begin, "namespace"_str))
        return {};
    for (const auto& statement : syntax.statements) {
        if (statement.extent.begin != line.extent.begin &&
            statement.declaration_begin != line.extent.begin)
            continue;
        auto has_body = statement.body_open < syntax.tokens.len();
        if (kind == AlignmentKind::Assignment && ! statement.compound_assignment &&
            statement.assignment_index < line.extent.end - usize(1) &&
            (! has_body || statement.extent.end <= line.extent.end))
            return { statement.assignment_index, statement.extent.end };
        if (kind == AlignmentKind::Declaration &&
            (statement.kind == StatementKind::Declaration ||
             statement.kind == StatementKind::Function) &&
            statement.type_end < line.extent.end &&
            (statement.name_index > statement.extent.begin ||
             syntax.is(statement.name_index, "operator"_str)) &&
            statement.name_index < line.extent.end) {
            auto assignment  = statement.assignment_index;
            auto split_value = assignment < line.extent.end && syntax.is(assignment, "="_str) &&
                               syntax.next_token(assignment) >= line.extent.end;
            if (split_value && plan.token_lines[statement.extent.end - usize(1)] >
                                   plan.token_lines[assignment] + usize(1))
                continue;
            return { statement.name_index,
                     has_body ? statement.body_open + usize(1) : statement.extent.end,
                     split_value };
        }
    }
    return {};
}

auto alignment_limit(const FormatSyntax& syntax,
                     const LayoutPlan&   plan,
                     usize               index,
                     const FormatStyle&  style) -> usize {
    if (style.column_limit == 0) return usize::MAX;
    auto line      = plan.token_lines[index];
    auto width     = plan.lines[line].width;
    auto statement = syntax.tokens[index].syntax.statement_id;
    auto end       = statement < syntax.statements.len() ? syntax.statements[statement].extent.end
                                                         : syntax.tokens.len();
    for (auto next = line + usize(1); next < plan.lines.len(); ++next) {
        const auto& continuation = plan.lines[next];
        auto        first        = continuation.extent.begin;
        if (first >= end) break;
        const auto& gap = plan.gaps[first];
        if (! gap.editable || ! gap.broken || gap.breaking != GapBreak::Soft ||
            gap.anchor == first || gap.anchor < index || gap.anchor >= plan.token_lines.len() ||
            plan.token_lines[gap.anchor] != line)
            continue;
        auto projected =
            continuation_column(plan, first) + continuation.width - plan.token_columns[first];
        if (projected > width) width = projected;
    }
    auto limit = usize(style.column_limit);
    return plan.token_columns[index] + (width < limit ? limit - width : usize {});
}

auto pad_token_group(const FormatSyntax& syntax,
                     LayoutPlan&         plan,
                     slice<usize>        group,
                     usize               target,
                     const FormatStyle&  style) -> void {
    if (group.len() < usize(2)) return;
    for (auto index : group) {
        if (plan.gaps[index].broken) {
            auto count = layout_newlines(gap_text(syntax, plan.gaps[index]));
            set_gap_break(plan, index, target, style, count);
            continue;
        }
        auto delta    = target - plan.token_columns[index];
        auto left_end = plan.token_columns[index - usize(1)] +
                        advance_columns(syntax.text(index - usize(1)), usize {}, style.tab_width);
        auto spaces   = plan.token_columns[index] - left_end + delta;
        set_gap_spaces(plan, index, static_cast<unsigned>(spaces.to_primitive()));
    }
}

auto align_token_group(const FormatSyntax& syntax,
                       LayoutPlan&         plan,
                       const Vec<usize>&   group,
                       const FormatStyle&  style) -> void {
    if (group.len() < usize(2)) return;
    auto begin  = usize {};
    auto target = plan.token_columns[group[begin]];
    auto limit  = alignment_limit(syntax, plan, group[begin], style);
    for (auto offset = usize(1); offset < group.len(); ++offset) {
        auto index       = group[offset];
        auto column      = plan.token_columns[index];
        auto allowed     = alignment_limit(syntax, plan, index, style);
        auto next_target = column > target ? column : target;
        auto next_limit  = allowed < limit ? allowed : limit;
        if (next_target > next_limit) {
            pad_token_group(
                syntax, plan, group.as_slice().get(begin, offset - begin).unwrap(), target, style);
            begin  = offset;
            target = column;
            limit  = allowed;
        } else {
            target = next_target;
            limit  = next_limit;
        }
    }
    pad_token_group(
        syntax, plan, group.as_slice().get(begin, group.len() - begin).unwrap(), target, style);
}

auto align_token_lines(const FormatSyntax& syntax,
                       LayoutPlan&         plan,
                       const FormatStyle&  style,
                       AlignmentKind       kind) -> void {
    rebuild_lines(syntax, plan, style);
    auto group            = Vec<usize>::make();
    auto scope            = usize::MAX;
    auto indent           = usize {};
    auto continuation_end = usize {};
    for (const auto& line : plan.lines) {
        if (line.extent.begin < continuation_end && line.extent.end <= continuation_end &&
            line.scope_id == scope) {
            const auto& gap      = plan.gaps[line.extent.begin];
            auto        group_id = gap.group;
            auto moved_list = group_id < syntax.groups.len() && plan.groups[group_id].expanded &&
                              (syntax.groups[group_id].kind == GroupKind::Arguments ||
                               syntax.groups[group_id].kind == GroupKind::Initializer) &&
                              ! syntax.groups[group_id].items.is_empty() &&
                              syntax.groups[group_id].items[usize {}].begin == line.extent.begin;
            if (kind == AlignmentKind::Assignment && gap.breaking == GapBreak::Soft &&
                (gap.anchor == line.extent.begin || moved_list)) {
                align_token_group(syntax, plan, group, style);
                group.clear();
            } else if (kind == AlignmentKind::Declaration &&
                       ((moved_list && syntax.next_token(syntax.groups[group_id].close) ==
                                           continuation_end - usize(1)) ||
                        syntax.tokens[line.extent.begin].syntax.arrow_role ==
                            ArrowRole::TrailingReturn)) {
                align_token_group(syntax, plan, group, style);
                group.clear();
            }
            continue;
        }
        auto match     = alignment_candidate(syntax, plan, line, kind);
        auto column    = plan.token_columns[line.extent.begin];
        auto candidate = match.token;
        auto leading_conversion =
            candidate == line.extent.begin && kind == AlignmentKind::Declaration &&
            syntax.is(candidate, "operator"_str) && plan.gaps[candidate].broken;
        auto eligible = candidate < line.extent.end && plan.gaps[candidate].editable &&
                        (leading_conversion ||
                         (candidate > line.extent.begin && ! plan.gaps[candidate].broken));
        if (! eligible || line.newlines_before > 1 ||
            (! group.is_empty() &&
             (line.scope_id != scope ||
              (kind != AlignmentKind::TrailingComment && column != indent)))) {
            align_token_group(syntax, plan, group, style);
            group.clear();
            continuation_end = usize {};
        }
        if (eligible) {
            scope  = line.scope_id;
            indent = column;
            group.push(usize(candidate));
            continuation_end = match.end;
            if (match.ends_group) {
                align_token_group(syntax, plan, group, style);
                group.clear();
            }
        }
    }
    align_token_group(syntax, plan, group, style);
    rebuild_lines(syntax, plan, style);
}

auto align_enum_initializers(const FormatSyntax& syntax, LayoutPlan& plan, const FormatStyle& style)
    -> void {
    for (const auto& body : syntax.enums) {
        if (body.initializers.len() < usize(2)) continue;
        Vec<usize> candidates;
        auto       previous_line = usize::MAX;
        for (auto index : body.initializers) {
            auto editable = index < syntax.tokens.len() && plan.gaps[index].editable &&
                            ! plan.gaps[index].broken;
            auto line     = editable ? plan.token_lines[index] : usize::MAX;
            if (! editable || candidates.is_empty() || line != previous_line + usize(1) ||
                plan.lines[line].newlines_before > 1) {
                align_token_group(syntax, plan, candidates, style);
                candidates.clear();
            }
            if (editable) candidates.push(usize(index));
            previous_line = line;
        }
        align_token_group(syntax, plan, candidates, style);
        rebuild_lines(syntax, plan, style);
    }
}

auto align_for_assignments(const FormatSyntax& syntax, LayoutPlan& plan, const FormatStyle& style)
    -> void {
    for (const auto& group : syntax.groups) {
        if (group.kind != GroupKind::Control || group.control != ControlKind::For ||
            group.has_directives || group.items.len() != usize(3))
            continue;
        const auto& init   = group.items[usize {}];
        const auto& update = group.items[usize(2)];
        if (init.begin >= init.end || update.begin >= update.end ||
            plan.token_lines[init.begin] == plan.token_lines[update.begin] ||
            plan.lines[plan.token_lines[update.begin]].extent.begin != update.begin)
            continue;
        Vec<usize> assignments;
        for (auto item : { init, update }) {
            auto op = syntax.direct_assignment(item);
            if (syntax.is(op, "="_str) && plan.gaps[op].editable && ! plan.gaps[op].broken &&
                plan.token_lines[op] == plan.token_lines[item.begin])
                assignments.push(usize(op));
        }
        if (assignments.len() == usize(2)) {
            align_token_group(syntax, plan, assignments, style);
            rebuild_lines(syntax, plan, style);
        }
    }
}

auto align_parameter_lines(const FormatSyntax& syntax,
                           LayoutPlan&         plan,
                           const FormatStyle&  style,
                           AlignmentKind       kind) -> void {
    for (const auto& group : syntax.groups) {
        if (! group.safe || group.parameters.len() < usize(2)) continue;
        Vec<usize> candidates;
        auto       previous_end = usize::MAX;
        for (auto index = usize {}; index < group.parameters.len(); ++index) {
            const auto& parameter = group.parameters[index];
            const auto& item      = group.items[index];
            auto        line      = plan.token_lines[item.begin];
            auto        end_line  = plan.token_lines[item.end - usize(1)];
            auto        next      = index + usize(1);
            auto token = kind == AlignmentKind::Declaration ? parameter.name : parameter.assignment;
            auto eligible =
                line == end_line && line != previous_end &&
                (next == group.items.len() || plan.token_lines[group.items[next].begin] != line) &&
                token < plan.gaps.len() && plan.gaps[token].editable && ! plan.gaps[token].broken;
            if (! eligible || candidates.is_empty() || line != previous_end + usize(1)) {
                align_token_group(syntax, plan, candidates, style);
                candidates.clear();
            }
            if (eligible) candidates.push(usize(token));
            previous_end = end_line;
        }
        align_token_group(syntax, plan, candidates, style);
        rebuild_lines(syntax, plan, style);
    }
}

auto initializer_assignment(const FormatSyntax& syntax, const FormatGroup& group, TokenRange item)
    -> usize {
    if (group.kind == GroupKind::Initializer) return syntax.designated_assignment(item);
    auto name   = syntax.is(item.begin, "&"_str) ? syntax.next_token(item.begin) : item.begin;
    auto assign = syntax.next_token(name);
    return assign < item.end && syntax.tokens[name].source.kind == lexical::TokenKind::Identifier &&
                   syntax.is(assign, "="_str)
               ? assign
               : usize::MAX;
}

auto align_list_initializers(const FormatSyntax& syntax, LayoutPlan& plan, const FormatStyle& style)
    -> void {
    for (const auto& group : syntax.groups) {
        if ((group.kind != GroupKind::Initializer && group.kind != GroupKind::LambdaCapture) ||
            ! group.safe || group.items.len() < usize(2))
            continue;
        Vec<usize> candidates;
        auto       previous_end = usize::MAX;
        auto       first        = group.items[usize {}].begin;
        for (const auto& item : group.items) {
            auto assignment    = initializer_assignment(syntax, group, item);
            auto line          = plan.token_lines[item.begin];
            auto hanging_first = item.begin == first && plan.token_lines[group.open] == line;
            auto eligible = assignment < syntax.tokens.len() && plan.gaps[assignment].editable &&
                            ! plan.gaps[assignment].broken &&
                            (hanging_first || plan.lines[line].extent.begin == item.begin);
            if (! eligible || candidates.is_empty() || line != previous_end + usize(1) ||
                plan.lines[line].newlines_before > 1) {
                align_token_group(syntax, plan, candidates, style);
                candidates.clear();
            }
            if (eligible) candidates.push(usize(assignment));
            previous_end = plan.token_lines[item.end - usize(1)];
        }
        align_token_group(syntax, plan, candidates, style);
        rebuild_lines(syntax, plan, style);
    }
}

auto set_slot(const FormatSyntax& syntax, LayoutPlan& plan, TextRange span, String text) -> void {
    for (auto& edit : plan.extra_edits)
        if (edit.span.begin == span.begin && edit.span.end == span.end) {
            edit.replacement = rstd::move(text);
            return;
        }
    if (text.as_str() != syntax.text(span.begin, span.end))
        plan.extra_edits.push(WhitespaceEdit { .span = span, .replacement = rstd::move(text) });
}

auto slot_column(const FormatSyntax& syntax,
                 const LayoutPlan&   plan,
                 usize               begin,
                 usize               end,
                 const FormatStyle&  style) -> usize {
    auto                  column      = usize {};
    auto                  cursor      = begin;
    const WhitespaceEdit* last_insert = nullptr;
    for (;;) {
        const WhitespaceEdit* next = nullptr;
        for (const auto& edit : plan.extra_edits)
            if (rstd::addressof(edit) != last_insert && edit.span.begin >= cursor &&
                edit.span.end <= end && (next == nullptr || edit.span.begin < next->span.begin))
                next = rstd::addressof(edit);
        if (next == nullptr) break;
        column = advance_columns(syntax.text(cursor, next->span.begin), column, style.tab_width);
        column = advance_columns(next->replacement.as_str(), column, style.tab_width);
        if (next->span.end == cursor && next->span.begin == cursor) {
            last_insert = next;
        } else
            cursor = next->span.end;
    }
    return advance_columns(syntax.text(cursor, end), column, style.tab_width);
}

auto padding(usize count) -> String {
    auto text = String::make();
    for (auto index = usize {}; index < count; ++index) text.push_ascii(' ');
    return text;
}

auto macro_slot(const FormatDirective& directive) -> const WhitespaceSlot* {
    if (directive.locked) return nullptr;
    for (const auto& slot : directive.safe_slots)
        if (slot.editable && slot.kind == WhitespaceSlotKind::MacroReplacement)
            return rstd::addressof(slot);
    return nullptr;
}

auto align_macro_group(const FormatSyntax& syntax,
                       LayoutPlan&         plan,
                       const Vec<usize>&   group,
                       const FormatStyle&  style) -> void {
    if (group.len() < usize(2)) return;
    auto target = usize {};
    for (auto index : group) {
        const auto& directive = syntax.directives[index];
        auto        slot      = macro_slot(directive);
        auto        column =
            slot_column(syntax, plan, slot->line_begin, slot->span.begin, style) + usize(1);
        if (column > target) target = column;
    }
    for (auto index : group) {
        auto slot   = macro_slot(syntax.directives[index]);
        auto column = slot_column(syntax, plan, slot->line_begin, slot->span.begin, style);
        set_slot(syntax, plan, slot->span, padding(target - column));
    }
}

auto align_directives(const FormatSyntax& syntax, LayoutPlan& plan, const FormatStyle& style)
    -> void {
    if (style.indent_pp_directives == PreprocessorIndent::None)
        for (const auto& directive : syntax.directives)
            if (! directive.locked)
                for (const auto& slot : directive.safe_slots)
                    if (slot.editable && (slot.kind == WhitespaceSlotKind::Leading ||
                                          slot.kind == WhitespaceSlotKind::AfterMarker))
                        set_slot(syntax, plan, slot.span, String::make());
    if (style.align_consecutive_macros) {
        auto group        = Vec<usize>::make();
        auto previous_end = usize::MAX;
        for (auto index = usize {}; index < syntax.directives.len(); ++index) {
            const auto& directive = syntax.directives[index];
            auto        slot      = macro_slot(directive);
            if (slot == nullptr || directive.kind != lexical::DirectiveKind::Define ||
                (! group.is_empty() && previous_end != directive.begin)) {
                align_macro_group(syntax, plan, group, style);
                group.clear();
            }
            if (slot != nullptr && directive.kind == lexical::DirectiveKind::Define) {
                group.push(usize(index));
                previous_end = directive.end;
            }
        }
        align_macro_group(syntax, plan, group, style);
    }
    if (style.align_escaped_newlines != EscapedNewlineAlignment::DontAlign)
        for (const auto& directive : syntax.directives) {
            if (directive.locked) continue;
            auto target = usize {};
            for (const auto& slot : directive.safe_slots)
                if (slot.editable && slot.kind == WhitespaceSlotKind::Continuation &&
                    slot.span.begin != slot.span.end) {
                    auto column =
                        slot_column(syntax, plan, slot.line_begin, slot.span.begin, style) +
                        usize(1);
                    if (column > target) target = column;
                }
            if (target == usize {}) continue;
            if (style.align_escaped_newlines == EscapedNewlineAlignment::Right &&
                style.column_limit != 0 && usize(style.column_limit) > target)
                target = usize(style.column_limit - 1);
            for (const auto& slot : directive.safe_slots)
                if (slot.editable && slot.kind == WhitespaceSlotKind::Continuation &&
                    slot.span.begin != slot.span.end) {
                    auto column =
                        slot_column(syntax, plan, slot.line_begin, slot.span.begin, style);
                    set_slot(syntax, plan, slot.span, padding(target - column));
                }
        }
}

auto align_layout(const FormatSyntax& syntax, LayoutPlan& plan, const FormatStyle& style) -> void {
    if (style.align_consecutive_declarations) {
        align_token_lines(syntax, plan, style, AlignmentKind::Declaration);
        refresh_layout_indents(syntax, plan, style);
        align_parameter_lines(syntax, plan, style, AlignmentKind::Declaration);
    }
    if (style.align_consecutive_assignments) {
        align_token_lines(syntax, plan, style, AlignmentKind::Assignment);
        align_parameter_lines(syntax, plan, style, AlignmentKind::Assignment);
        align_for_assignments(syntax, plan, style);
        align_enum_initializers(syntax, plan, style);
        align_list_initializers(syntax, plan, style);
    }
    refresh_layout_indents(syntax, plan, style);
    if (style.align_trailing_comments == TrailingCommentAlignment::Always)
        align_token_lines(syntax, plan, style, AlignmentKind::TrailingComment);
    align_directives(syntax, plan, style);
}

} // namespace lito::frontend::format
