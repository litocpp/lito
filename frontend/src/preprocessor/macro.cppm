export module lito.frontend.preprocessor:macro;

import rstd;
import lito.frontend.memory;
import lito.frontend.lexical;
import :builtin;

using namespace rstd::prelude;
using namespace rstd::literals;

using namespace lito::frontend::lexical;

export namespace lito::frontend::preprocessor
{

enum class MacroReplacementOperationKind
{
    Literal,
    ExpandedParameter,
    RawParameter,
    StringifyParameter,
    VaOpt,
};

struct MacroReplacementOperation {
    MacroReplacementOperationKind kind { MacroReplacementOperationKind::Literal };
    usize                         token_index {};
    usize                         parameter {};
    usize                         end {};
    bool                          paste_before { false };
    bool                          paste_after { false };
    bool                          last_expanded_use { false };
    bool                          valid { true };
};

struct MacroDefinition {
    String                               name;
    Option<Vec<String>>                  parameters;
    bool                                 variadic { false };
    String                               variadic_name;
    Vec<Token, FrontendScratchAllocator> replacement;
    SourceLocation                       location;

    MacroDefinition(): MacroDefinition(rstd::alloc::allocator_ref(rstd::alloc::GLOBAL)) {}

    explicit MacroDefinition(FrontendScratchAllocator allocator)
        : replacement(Vec<Token, FrontendScratchAllocator>::new_in(allocator)),
          operations_(Vec<MacroReplacementOperation, FrontendScratchAllocator>::new_in(allocator)),
          unexpanded_parameter_uses_(Vec<bool, FrontendScratchAllocator>::new_in(allocator)) {}

    auto set_name(String value) -> void {
        dynamic_builtin_name_ = DynamicBuiltinSet::contains(value.as_str());
        name                  = rstd::move(value);
    }

    auto is_dynamic_builtin() const noexcept -> bool { return dynamic_builtin_name_; }

    template<typename Allocator>
    auto set_replacement(Vec<Token, Allocator> value) -> void;

    auto retain_source(SharedSourceSnapshot source) -> void {
        source_owner_ = Some(rstd::move(source));
    }

    auto operations() const noexcept -> slice<MacroReplacementOperation> {
        return operations_.as_slice();
    }

    auto can_consume_argument(usize parameter) const -> bool {
        return ! contains_va_opt_ && parameter < unexpanded_parameter_uses_.len() &&
               ! unexpanded_parameter_uses_[parameter];
    }

    auto clone() const -> MacroDefinition;

    static auto scratch(FrontendScratchAllocator allocator) -> MacroDefinition {
        return MacroDefinition(allocator);
    }

private:
    auto parameter_index(ref<str> value) const -> Option<usize>;
    auto paste_before(usize index, usize begin) const -> bool;
    auto paste_after(usize index, usize end) const -> bool;
    auto compile_range(usize token_begin, usize token_end) -> void;
    auto cloned_parameters() const -> Option<Vec<String>>;
    auto copied_replacement() const -> Vec<Token>;

    Vec<MacroReplacementOperation, FrontendScratchAllocator> operations_;
    Vec<bool, FrontendScratchAllocator>                      unexpanded_parameter_uses_;
    Option<SharedSourceSnapshot>                             source_owner_;
    bool                                                     contains_va_opt_ { false };
    bool                                                     dynamic_builtin_name_ { false };
};

using SharedMacroDefinition = rstd::sync::Arc<MacroDefinition>;

class MacroName {
    using Bytes = Vec<u8, FrontendScratchAllocator>;

    Bytes bytes_;

    explicit MacroName(Bytes bytes): bytes_(rstd::move(bytes)) {}

public:
    MacroName(const MacroName&)                        = delete;
    auto operator=(const MacroName&) -> MacroName&     = delete;
    MacroName(MacroName&&) noexcept                    = default;
    auto operator=(MacroName&&) noexcept -> MacroName& = default;

    static auto make(ref<str> value, FrontendScratchAllocator allocator) -> MacroName {
        auto bytes = Bytes::with_capacity_in(value.as_bytes().len(), allocator);
        for (auto byte : value.as_bytes()) bytes.push(rstd::move(byte));
        return MacroName(rstd::move(bytes));
    }

    auto as_str() const noexcept -> ref<str> {
        return rstd::str_::from_utf8_unchecked(bytes_.as_slice());
    }

    auto operator==(const MacroName& other) const noexcept -> bool {
        return as_str() == other.as_str();
    }

    auto operator==(ref<str> other) const noexcept -> bool { return as_str() == other; }
};

} // namespace lito::frontend::preprocessor

namespace rstd
{

template<>
struct Impl<cmp::PartialEq<lito::frontend::preprocessor::MacroName>,
            lito::frontend::preprocessor::MacroName>
    : cmp::PartialEqFromOperator<lito::frontend::preprocessor::MacroName> {};

template<>
struct Impl<cmp::Eq, lito::frontend::preprocessor::MacroName> {};

template<>
struct Impl<cmp::PartialEq<ref<str>>, lito::frontend::preprocessor::MacroName>
    : cmp::PartialEqFromOperator<lito::frontend::preprocessor::MacroName, ref<str>> {};

template<>
struct Impl<hash::Hash, lito::frontend::preprocessor::MacroName>
    : ImplBase<lito::frontend::preprocessor::MacroName> {
    template<typename H>
        requires Impled<H, hash::Hasher>
    void hash(H& state) const noexcept {
        hash::hash_into(this->self().as_str(), state);
    }
};

template<>
struct Impl<borrow::Borrow<str>, lito::frontend::preprocessor::MacroName>
    : ImplBase<lito::frontend::preprocessor::MacroName> {
    auto borrow() const noexcept -> ref<str> { return this->self().as_str(); }
};

} // namespace rstd

export namespace lito::frontend::preprocessor
{

class MacroDefinitionHandle {
    enum class StorageKind : uint8_t
    {
        Shared,
        Session,
    };

    using SessionDefinition = rstd::rc::Rc<MacroDefinition>;
    using Storage = rstd::Choice<rstd::choice_case<StorageKind::Shared, SharedMacroDefinition>,
                                 rstd::choice_case<StorageKind::Session, SessionDefinition>>;

    Storage storage_;

    explicit MacroDefinitionHandle(Storage storage): storage_(rstd::move(storage)) {}

public:
    MacroDefinitionHandle(const MacroDefinitionHandle&)                        = delete;
    auto operator=(const MacroDefinitionHandle&) -> MacroDefinitionHandle&     = delete;
    MacroDefinitionHandle(MacroDefinitionHandle&&) noexcept                    = default;
    auto operator=(MacroDefinitionHandle&&) noexcept -> MacroDefinitionHandle& = default;

    static auto shared(SharedMacroDefinition definition) -> MacroDefinitionHandle {
        return MacroDefinitionHandle(Storage::with<StorageKind::Shared>(rstd::move(definition)));
    }

    static auto session(MacroDefinition definition, FrontendScratchAllocator allocator)
        -> MacroDefinitionHandle {
        return MacroDefinitionHandle(Storage::with<StorageKind::Session>(
            rstd::rc::make_rc_in<MacroDefinition>(allocator, rstd::move(definition))));
    }

    auto clone() const -> MacroDefinitionHandle {
        if (storage_.is<StorageKind::Shared>()) {
            return shared(storage_.as<StorageKind::Shared>().clone());
        }
        return MacroDefinitionHandle(
            Storage::with<StorageKind::Session>(storage_.as<StorageKind::Session>().clone()));
    }

    auto operator->() const noexcept -> const MacroDefinition* {
        if (storage_.is<StorageKind::Shared>()) {
            return storage_.as<StorageKind::Shared>().as_ptr().as_raw_ptr();
        }
        return storage_.as<StorageKind::Session>().get();
    }

    auto operator*() const noexcept -> const MacroDefinition& { return *operator->(); }
};

class MacroTable {
    using Values = rstd::collections::HashMap<MacroName,
                                              MacroDefinitionHandle,
                                              rstd::hash::RandomState,
                                              ::alloc::collections::DefaultHashEqual<MacroName>,
                                              FrontendScratchAllocator>;

public:
    explicit MacroTable(FrontendScratchAllocator allocator)
        : allocator_(allocator), values_(Values::new_in(allocator)) {}

    static auto make(FrontendScratchAllocator allocator) -> MacroTable {
        return MacroTable(allocator);
    }

    auto get(ref<str> name) const -> Option<MacroDefinitionHandle> {
        auto found = values_.get(name);
        return found.is_some() ? Some((**found).clone()) : Option<MacroDefinitionHandle> {};
    }

    auto contains(ref<str> name) const -> bool { return values_.contains_key(name); }

    auto define(MacroDefinition definition) -> Option<MacroDefinitionHandle> {
        auto name   = MacroName::make(definition.name.as_str(), allocator_);
        auto shared = MacroDefinitionHandle::session(rstd::move(definition), allocator_);
        ++revision_;
        return values_.insert(rstd::move(name), rstd::move(shared));
    }

    auto define_shared(SharedMacroDefinition definition) -> Option<MacroDefinitionHandle> {
        auto name = MacroName::make(definition->name.as_str(), allocator_);
        ++revision_;
        return values_.insert(rstd::move(name),
                              MacroDefinitionHandle::shared(rstd::move(definition)));
    }

    auto define_handle(MacroDefinitionHandle definition) -> Option<MacroDefinitionHandle> {
        auto name = MacroName::make(definition->name.as_str(), allocator_);
        ++revision_;
        return values_.insert(rstd::move(name), rstd::move(definition));
    }

    auto undefine(ref<str> name) -> Option<MacroDefinitionHandle> {
        auto removed = values_.remove(name);
        if (removed.is_some()) ++revision_;
        return removed;
    }

    auto revision() const noexcept -> u32 { return revision_; }

private:
    FrontendScratchAllocator allocator_;
    Values                   values_;
    u32                      revision_ {};
};

auto clone_tokens(const Vec<Token>& input) -> Vec<Token> {
    auto result = input.iter()
                      .map([](auto token) {
                          return token->clone();
                      })
                      .collect<Vec<Token>>();
    return result;
}

template<typename Allocator>
auto parse_macro_definition(const Vec<Token, Allocator>& line, MacroDefinition macro = {})
    -> lexical::Result<MacroDefinition> {
    if (line.is_empty() || line[usize {}].kind != TokenKind::Identifier) {
        auto location = line.is_empty() ? SourceLocation {} : line[usize {}].expansion;
        return Err(lexical::Error::at("#define requires an identifier"_Str, location));
    }
    for (const auto& token : line) {
        if (token.kind == TokenKind::Identifier && token.text.utf8().is_err())
            return Err(lexical::Error::at("invalid UTF-8 identifier"_Str, token.expansion));
    }
    macro.set_name(String::make(line[usize {}].text.utf8().unwrap()));
    macro.location = line[usize {}].expansion;
    auto index     = usize(1);
    if (index < line.len() && line[index].text == "("_str && ! line[index].leading_space) {
        auto parameters = Vec<String>::make();
        ++index;
        if (index < line.len() && line[index].text == ")"_str) {
            ++index;
        } else {
            while (index < line.len()) {
                if (line[index].text == "..."_str) {
                    macro.variadic      = true;
                    macro.variadic_name = "__VA_ARGS__"_Str;
                    ++index;
                    break;
                }
                if (line[index].kind != TokenKind::Identifier) {
                    return Err(
                        lexical::Error::at("invalid macro parameter"_Str, line[index].expansion));
                }
                auto name = String::make(line[index].text.utf8().unwrap());
                ++index;
                if (index < line.len() && line[index].text == "..."_str) {
                    macro.variadic      = true;
                    macro.variadic_name = rstd::move(name);
                    ++index;
                    break;
                }
                parameters.push(rstd::move(name));
                if (index < line.len() && line[index].text == ","_str) {
                    ++index;
                    continue;
                }
                break;
            }
            if (index >= line.len() || line[index].text != ")"_str) {
                auto location = index < line.len() ? line[index].expansion : macro.location;
                return Err(lexical::Error::at("unterminated macro parameter list"_Str, location));
            }
            ++index;
        }
        macro.parameters = Some(rstd::move(parameters));
    }
    auto replacement =
        Vec<Token, Allocator>::with_capacity_in(line.len() - index, line.allocator());
    for (; index < line.len(); ++index) replacement.push(line[index].clone());
    macro.set_replacement(rstd::move(replacement));
    return Ok(rstd::move(macro));
}

struct ParsedMacroSource {
    Vec<SharedMacroDefinition> definitions;
};

auto parse_macro_source(SourceBuffer buffer) -> lexical::Result<ParsedMacroSource> {
    auto snapshot = make_source_snapshot(rstd::move(buffer));
    auto source   = SourceFile { .snapshot = snapshot.clone() };
    auto tokens   = lex(source, true);
    if (tokens.is_err()) return Err(rstd::move(tokens).unwrap_err());

    auto definitions = Vec<SharedMacroDefinition>::make();
    for (auto cursor = usize {}; cursor < tokens->len();) {
        auto end = cursor;
        while (end < tokens->len() && (*tokens)[end].kind != TokenKind::Newline) ++end;
        if (cursor == end) {
            cursor = end < tokens->len() ? end + usize(1) : end;
            continue;
        }
        if (cursor + usize(2) > end || (*tokens)[cursor].text != "#"_str ||
            (*tokens)[cursor + usize(1)].text != "define"_str) {
            return Err(lexical::Error::at("macro source contains a non-define directive"_Str,
                                          (*tokens)[cursor].expansion));
        }
        auto line = Vec<Token>::with_capacity(end - cursor - usize(2));
        for (auto index = cursor + usize(2); index < end; ++index) {
            line.push((*tokens)[index].clone());
        }
        auto definition = parse_macro_definition(line);
        if (definition.is_err()) return Err(rstd::move(definition).unwrap_err());
        definition->retain_source(snapshot.clone());
        definitions.push(rstd::sync::Arc<MacroDefinition>::make(rstd::move(definition).unwrap()));
        cursor = end < tokens->len() ? end + usize(1) : end;
    }
    return Ok(ParsedMacroSource {
        .definitions = rstd::move(definitions),
    });
}

auto parse_command_line_macro_definition(ref<str> value) -> lexical::Result<MacroDefinition> {
    auto bytes = value.as_bytes();
    auto equal = usize {};
    while (equal < bytes.len() && bytes[equal] != u8('=')) ++equal;

    auto signature = value.get(usize {}, equal);
    if (signature.is_none() || signature->is_empty()) {
        return Err(lexical::Error::make("command-line macro has an empty signature"_str));
    }
    auto tokens = lex_preprocessing_fragment(String::make(*signature), SourceLocation {});
    if (tokens.is_err()) return Err(rstd::move(tokens).unwrap_err());

    auto replacement = "1"_Str;
    if (equal < bytes.len()) {
        auto text = value.get(equal + usize(1), bytes.len());
        if (text.is_none()) {
            return Err(lexical::Error::make("command-line macro has an invalid replacement"_str));
        }
        replacement = String::make(*text);
    }
    auto replacement_tokens =
        lex_preprocessing_fragment(rstd::move(replacement), SourceLocation {});
    if (replacement_tokens.is_err()) {
        return Err(rstd::move(replacement_tokens).unwrap_err());
    }
    for (auto& token : *replacement_tokens) tokens->push(rstd::move(token));
    return parse_macro_definition(*tokens);
}

auto share_macro_definition(MacroDefinition definition) -> SharedMacroDefinition {
    return rstd::sync::Arc<MacroDefinition>::make(rstd::move(definition));
}

} // namespace lito::frontend::preprocessor

namespace lito::frontend::preprocessor
{

auto MacroDefinition::parameter_index(ref<str> value) const -> Option<usize> {
    if (parameters.is_some()) {
        for (auto index = usize {}; index < parameters->len(); ++index) {
            if ((*parameters)[index].as_str() == value) return Some(index);
        }
    }
    if (variadic && (value == "__VA_ARGS__"_str || value == variadic_name.as_str())) {
        return Some(parameters.is_some() ? parameters->len() : usize {});
    }
    return None();
}

template<typename Allocator>
auto MacroDefinition::set_replacement(Vec<Token, Allocator> value) -> void {
    replacement.clear();
    replacement.reserve(value.len());
    for (auto& token : value) replacement.push(rstd::move(token));
    operations_.clear();
    auto count = parameters.is_some() ? parameters->len() : usize {};
    if (variadic) ++count;
    unexpanded_parameter_uses_.clear();
    unexpanded_parameter_uses_.reserve(count);
    for (auto index = usize {}; index < count; ++index) unexpanded_parameter_uses_.push(false);
    contains_va_opt_ = false;
    compile_range(usize {}, replacement.len());
}

auto MacroDefinition::paste_before(usize index, usize begin) const -> bool {
    return index > begin && replacement[index - usize(1)].text == "##"_str;
}

auto MacroDefinition::paste_after(usize index, usize end) const -> bool {
    return index + usize(1) < end && replacement[index + usize(1)].text == "##"_str;
}

auto MacroDefinition::compile_range(usize token_begin, usize token_end) -> void {
    auto operation_begin = operations_.len();
    for (auto index = token_begin; index < token_end;) {
        const auto& token = replacement[index];
        if (variadic && token.text == "__VA_OPT__"_str && index + usize(1) < token_end &&
            replacement[index + usize(1)].text == "("_str) {
            contains_va_opt_ = true;
            auto closing     = Option<usize> {};
            auto depth       = usize {};
            for (auto cursor = index + usize(2); cursor < token_end; ++cursor) {
                const auto& text = replacement[cursor].text;
                if (text == "("_str) {
                    ++depth;
                } else if (text == ")"_str) {
                    if (depth == usize {}) {
                        closing = Some(cursor);
                        break;
                    }
                    --depth;
                }
            }
            auto operation_index = operations_.len();
            operations_.push(MacroReplacementOperation {
                .kind         = MacroReplacementOperationKind::VaOpt,
                .token_index  = index,
                .paste_before = paste_before(index, token_begin),
                .valid        = closing.is_some(),
            });
            if (closing.is_none()) {
                operations_[operation_index].end = operations_.len();
                index                            = token_end;
                continue;
            }
            compile_range(index + usize(2), *closing);
            operations_[operation_index].end = operations_.len();
            operations_[operation_index].paste_after =
                *closing + usize(1) < token_end &&
                replacement[*closing + usize(1)].text == "##"_str;
            index = *closing + usize(1);
            continue;
        }
        if (token.text == "#"_str && index + usize(1) < token_end) {
            auto parameter =
                replacement[index + usize(1)].kind == TokenKind::Identifier
                    ? parameter_index(replacement[index + usize(1)].text.utf8().unwrap())
                    : Option<usize> {};
            if (parameter.is_some()) {
                unexpanded_parameter_uses_[*parameter] = true;
                operations_.push(MacroReplacementOperation {
                    .kind         = MacroReplacementOperationKind::StringifyParameter,
                    .token_index  = index,
                    .parameter    = *parameter,
                    .paste_before = paste_before(index, token_begin),
                    .paste_after  = index + usize(2) < token_end &&
                                    replacement[index + usize(2)].text == "##"_str,
                });
                index += usize(2);
                continue;
            }
        }
        if (token.text == "##"_str) {
            ++index;
            continue;
        }
        auto parameter = token.kind == TokenKind::Identifier
                             ? parameter_index(token.text.utf8().unwrap())
                             : Option<usize> {};
        if (parameter.is_some()) {
            auto before = paste_before(index, token_begin);
            auto after  = paste_after(index, token_end);
            auto raw    = before || after;
            if (raw) unexpanded_parameter_uses_[*parameter] = true;
            operations_.push(MacroReplacementOperation {
                .kind         = raw ? MacroReplacementOperationKind::RawParameter
                                    : MacroReplacementOperationKind::ExpandedParameter,
                .token_index  = index,
                .parameter    = *parameter,
                .paste_before = before,
                .paste_after  = after,
            });
        } else {
            operations_.push(MacroReplacementOperation {
                .kind         = MacroReplacementOperationKind::Literal,
                .token_index  = index,
                .paste_before = paste_before(index, token_begin),
                .paste_after  = paste_after(index, token_end),
            });
        }
        ++index;
    }

    auto operation_end = operations_.len();
    auto last_uses = Vec<Option<usize>, FrontendScratchAllocator>::new_in(operations_.allocator());
    last_uses.reserve(unexpanded_parameter_uses_.len());
    for (auto index = usize {}; index < unexpanded_parameter_uses_.len(); ++index) {
        last_uses.push(Option<usize> {});
    }
    for (auto index = operation_begin; index < operation_end;) {
        const auto& operation = operations_[index];
        if (operation.kind == MacroReplacementOperationKind::VaOpt) {
            index = operation.end;
            continue;
        }
        if (operation.kind == MacroReplacementOperationKind::ExpandedParameter) {
            last_uses[operation.parameter] = Some(index);
        }
        ++index;
    }
    for (const auto& last : last_uses) {
        if (last.is_some()) operations_[*last].last_expanded_use = true;
    }
}

auto MacroDefinition::cloned_parameters() const -> Option<Vec<String>> {
    auto copied_parameters = Option<Vec<String>> {};
    if (parameters.is_some()) {
        auto values       = (*parameters)
                                .iter()
                                .map([](auto parameter) {
                              return parameter->clone();
                                })
                                .collect<Vec<String>>();
        copied_parameters = Some(rstd::move(values));
    }
    return copied_parameters;
}

auto MacroDefinition::copied_replacement() const -> Vec<Token> {
    auto copied_replacement = replacement.iter()
                                  .map([](auto token) {
                                      return token->clone();
                                  })
                                  .collect<Vec<Token>>();
    return copied_replacement;
}

auto MacroDefinition::clone() const -> MacroDefinition {
    auto result = MacroDefinition {};
    result.set_name(name.clone());
    result.parameters    = cloned_parameters();
    result.variadic      = variadic;
    result.variadic_name = variadic_name.clone();
    result.location      = location;
    result.source_owner_ = as<Clone>(source_owner_).clone();
    result.set_replacement(copied_replacement());
    return result;
}

} // namespace lito::frontend::preprocessor
