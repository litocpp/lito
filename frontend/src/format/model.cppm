export module lito.frontend.format:model;

import rstd;
import lito.frontend.lexical;

using namespace rstd::prelude;
using namespace rstd::literals;

export namespace lito::frontend::format
{

enum class BlockKind
{
    None,
    Function,
    Control,
    Attributed,
    Export,
    Namespace,
    Class,
    Struct,
    Union,
    Enum,
    Lambda,
    Initializer
};
enum class OperatorRole
{
    Unknown,
    Binary,
    Assignment,
    PointerReference,
    IndirectPointer,
    Unary,
    Conditional
};
enum class PointerKind
{
    None,
    Pointer,
    LValueReference,
    RValueReference
};
enum class PointerEvidence
{
    None,
    Left,
    Right
};
enum class ParenRole
{
    Unknown,
    Control,
    Call,
    IndirectDeclarator,
    NewExpression,
    Expression
};
enum class ArrowRole
{
    None,
    Member,
    TrailingReturn
};
enum class ParenSpacing
{
    Unknown,
    Other,
    Conditional,
    Cast
};
enum class ControlKind
{
    None,
    If,
    For,
    While,
    Switch,
    Catch,
    Else,
    Do,
    Try
};
enum class ColonRole
{
    Unknown,
    Constructor,
    Inheritance,
    RangeFor,
    Case,
    Conditional,
    BitField,
    Label
};
enum class SquareRole
{
    Unknown,
    Subscript,
    Capture,
    Attribute,
    Binding,
    ObjCMessage
};
enum class AttributePlacement
{
    Declaration,
    Record,
    Parameter
};
enum class GroupKind
{
    Arguments,
    Parameters,
    TemplateParameters,
    TemplateArguments,
    Initializer,
    ConstructorInitializers,
    Inheritance,
    Attribute,
    LambdaCapture,
    Control,
    Enumerators
};
enum class StatementKind
{
    Unknown,
    Declaration,
    Assignment,
    Function,
    Lambda,
    Control,
    CaseLabel,
    Return,
    Expression,
    BitField,
    Label
};
enum class WhitespaceSlotKind
{
    Leading,
    AfterMarker,
    MacroReplacement,
    Continuation
};

struct TextRange {
    usize begin;
    usize end;
};
// Token ranges are half-open. Text ranges and editable slots use byte offsets.
struct TokenRange {
    usize begin;
    usize end;
};

struct TokenSource {
    usize              begin;
    usize              end;
    lexical::TokenKind kind;
    bool               comment {};
    bool               line_comment {};
    bool               start_of_line {};
    bool               whitespace_sensitive_macro {};
};

struct TokenSyntax {
    usize        pair { usize::MAX };
    usize        header_begin { usize::MAX };
    usize        scope_id { usize::MAX };
    usize        statement_id { usize::MAX };
    usize        group_id { usize::MAX };
    usize        conditional_pair { usize::MAX };
    usize        record_name_index { usize::MAX };
    usize        lambda_signature_begin { usize::MAX };
    usize        requires_expression_end { usize::MAX };
    usize        constraint_end { usize::MAX };
    usize        standalone_macro_end { usize::MAX };
    BlockKind    block { BlockKind::None };
    ControlKind  control { ControlKind::None };
    OperatorRole operator_role { OperatorRole::Unknown };
    PointerKind  pointer_kind { PointerKind::None };
    ParenRole    paren_role { ParenRole::Unknown };
    ParenSpacing paren_spacing { ParenSpacing::Unknown };
    ArrowRole    arrow_role { ArrowRole::None };
    ColonRole    colon_role { ColonRole::Unknown };
    SquareRole   square_role { SquareRole::Unknown };
    bool         protected_text {};
    bool         module_statement {};
    bool         word_like {};
    bool         operator_name {};
    bool         destructor_name {};
    bool         expression_prefix {};
    bool         block_continuation {};
    bool         brace_continuation {};
    bool         else_continuation {};
    bool         header_multiline {};
    bool         trailing_requires {};
    bool         after_leading_requires {};
    bool         requires_expression_open {};
    bool         constraint_operator {};
    bool         access_label {};
    bool         access_colon {};
    bool         access_end {};
    bool         enum_separator {};
    bool         double_paren {};
    bool         cast_operand {};
    bool         simple_block {};
    unsigned     block_statements {};
    bool         template_open {};
    unsigned     template_closes {};
    bool         template_declaration_end {};
    bool         attribute_end {};
    bool         logical_not {};
    bool         inline_record_scope {};
    bool         initializer_open {};
    bool         initializer_close {};
    bool         pointer_qualifier {};
    bool         square_chain_first {};
    bool         objc_selector_start {};
    bool         label_name {};
    bool         label_end {};
    bool         case_body {};
    usize        case_label { usize::MAX };
    bool         do_while_tail {};
    bool         ambiguous_angle {};
    usize        opaque_template_open { usize::MAX };
    bool         declarator_name {};
    usize        case_colon { usize::MAX };

    AttributePlacement attribute_placement { AttributePlacement::Declaration };
};

struct FormatToken {
    TokenSource source;
    TokenSyntax syntax;
};

struct ParameterDeclaration {
    usize name { usize::MAX };
    usize assignment { usize::MAX };
};

struct FormatGroup {
    GroupKind                 kind { GroupKind::Arguments };
    usize                     open { usize::MAX };
    usize                     close { usize::MAX };
    usize                     scope_id { usize::MAX };
    ControlKind               control { ControlKind::None };
    usize                     header_begin { usize::MAX };
    Vec<TokenRange>           items;
    Vec<usize>                separators;
    Vec<ParameterDeclaration> parameters;
    bool                      safe { true };
    bool                      has_directives {};
    usize                     if_condition_close { usize::MAX };

    auto trailing_separator() const -> bool {
        return ! separators.is_empty() &&
               separators[separators.len() - usize(1)] + usize(1) == close;
    }
};

struct FormatStatement {
    StatementKind kind { StatementKind::Unknown };
    TokenRange    extent;
    usize         scope_id { usize::MAX };
    usize         name_index { usize::MAX };
    usize         declaration_begin { usize::MAX };
    usize         type_end { usize::MAX };
    usize         assignment_index { usize::MAX };
    usize         parameters_group { usize::MAX };
    usize         return_type_end { usize::MAX };
    usize         body_begin { usize::MAX };
    usize         body_open { usize::MAX };
    usize         body_end { usize::MAX };
    usize         else_statement { usize::MAX };
    ControlKind   control { ControlKind::None };
    bool          simple {};
    bool          inline_record_scope {};
    bool          compound_assignment {};
    bool          type_alias {};
    bool          has_else {};
};

struct ExpressionChain {
    TokenRange extent;
    usize      scope_id { usize::MAX };
    usize      first_operand { usize::MAX };
    Vec<usize> operators;
    bool       constraint {};
};

struct ConditionalExpression {
    TokenRange extent;
    usize      question { usize::MAX };
    usize      colon { usize::MAX };
    usize      condition_begin { usize::MAX };
    usize      true_begin { usize::MAX };
    usize      false_begin { usize::MAX };
    usize      parent { usize::MAX };
    unsigned   depth {};
};

struct PointerChain {
    TokenRange      extent;
    PointerEvidence alignment { PointerEvidence::None };
};

struct BitField {
    TokenRange extent;
    TokenRange type;
    usize      name_index { usize::MAX };
    usize      colon { usize::MAX };
    TokenRange width;
};

struct AccessLabel {
    TokenRange extent;
    usize      record { usize::MAX };
    usize      name_index { usize::MAX };
    usize      colon_index { usize::MAX };
    usize      after_index { usize::MAX };
    bool       at_record_start {};
    bool       at_record_end {};
    bool       previous_access {};
    bool       next_access {};
    bool       completed_member {};
    bool       comment_before {};
    bool       comment_after {};
};

struct LambdaBody {
    TokenRange signature;
    usize      body_open { usize::MAX };
    usize      body_close { usize::MAX };
    usize      scope { usize::MAX };
    usize      parent { usize::MAX };
};

struct EnumBody {
    usize      header_begin { usize::MAX };
    usize      open { usize::MAX };
    usize      close { usize::MAX };
    usize      group_index { usize::MAX };
    bool       safe {};
    bool       trailing_comma {};
    bool       exported {};
    Vec<usize> initializers;
};

struct WhitespaceSlot {
    WhitespaceSlotKind kind { WhitespaceSlotKind::Leading };
    TextRange          span;
    usize              line_begin {};
    bool               editable {};
};

struct FormatDirective {
    usize                  begin;
    usize                  end;
    lexical::DirectiveKind kind { lexical::DirectiveKind::Empty };
    usize                  marker_index { usize::MAX };
    usize                  keyword_index { usize::MAX };
    usize                  name_index { usize::MAX };
    usize                  prefix_end { usize::MAX };
    usize                  replacement_begin { usize::MAX };
    Vec<WhitespaceSlot>    safe_slots;
    bool                   function_like {};
    bool                   has_stringize {};
    bool                   has_paste {};
    bool                   locked {};
};

struct FormatSyntax {
    lexical::SharedSourceSnapshot snapshot;
    Vec<FormatToken>              tokens;
    Vec<TextRange>                protected_ranges;
    Vec<TextRange>                locked_ranges;
    Vec<FormatDirective>          directives;
    Vec<String>                   macros;
    Vec<ref<str>>                 simple_types;
    Vec<FormatStatement>          statements;
    Vec<FormatGroup>              groups;
    Vec<ExpressionChain>          expressions;
    Vec<ConditionalExpression>    conditionals;
    Vec<PointerChain>             pointer_chains;
    Vec<BitField>                 bit_fields;
    Vec<AccessLabel>              access_labels;
    Vec<LambdaBody>               lambdas;
    Vec<EnumBody>                 enums;
    bool                          preserve_all {};

    auto bytes() const -> slice<u8> { return snapshot->contents.as_bytes(); }
    auto text(usize begin, usize end) const -> ref<str> {
        return rstd::str_::from_utf8(
                   slice<u8>::from_raw_parts(bytes().as_ptr() + begin.to_primitive(), end - begin))
            .unwrap();
    }
    auto text(usize index) const -> ref<str> {
        return text(tokens[index].source.begin, tokens[index].source.end);
    }
    auto is(usize index, ref<str> spelling) const -> bool {
        return index < tokens.len() && text(index) == spelling;
    }
    auto designated_assignment(TokenRange item) const -> usize {
        auto assignment = item.begin + usize(2);
        if (assignment < item.end && is(item.begin, "."_str) &&
            tokens[item.begin + usize(1)].source.kind == lexical::TokenKind::Identifier &&
            is(assignment, "="_str))
            return assignment;
        return usize::MAX;
    }
    auto direct_assignment(TokenRange item) const -> usize {
        auto assignment = usize::MAX;
        for (auto index = item.begin; index < item.end; ++index) {
            const auto& token = tokens[index].syntax;
            if (token.pair > index && token.pair < item.end) {
                index = token.pair;
                continue;
            }
            if (is(index, ","_str)) return usize::MAX;
            if (token.operator_role != OperatorRole::Assignment) continue;
            if (assignment != usize::MAX) return usize::MAX;
            assignment = index;
        }
        return assignment;
    }
    auto starts_statement_value(usize index) const -> bool {
        auto owner = tokens[index].syntax.statement_id;
        if (owner >= statements.len()) return false;
        const auto& statement = statements[owner];
        if (statement.assignment_index < index)
            return next_token(statement.assignment_index) == index;
        if (statement.kind == StatementKind::Return)
            return next_token(statement.extent.begin) == index;
        return statement.kind == StatementKind::Expression && statement.extent.begin == index;
    }
    auto next_token(usize index, usize end = usize::MAX) const -> usize {
        if (index < tokens.len()) ++index;
        while (index < tokens.len() && tokens[index].source.comment) ++index;
        return index < tokens.len() && tokens[index].source.begin < end ? index : tokens.len();
    }
    auto previous_token(usize index) const -> usize {
        while (index != usize {}) {
            --index;
            if (! tokens[index].source.comment) return index;
        }
        return usize::MAX;
    }
    auto line_begin(usize offset) const -> usize {
        return lexical::physical_line_begin(bytes(), offset);
    }
    auto line_end(usize offset) const -> usize {
        return lexical::physical_line_end(bytes(), offset);
    }
    auto overlaps(usize begin, usize end) const -> bool {
        for (const auto& range : protected_ranges)
            if (range.begin < end && begin < range.end) return true;
        return false;
    }
    auto directive(usize offset) const -> bool {
        for (const auto& range : directives) {
            if (range.begin > offset) break;
            if (offset < range.end) return true;
        }
        return false;
    }
};

} // namespace lito::frontend::format
