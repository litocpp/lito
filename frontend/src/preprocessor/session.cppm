export module lito.frontend.preprocessor:session;

import rstd;
import lito.frontend.lexical;
import lito.frontend.memory;
import lito.frontend.result;
import :builtin;
import :traits;
import :macro;
import :expression;

using namespace rstd::prelude;
using namespace rstd::literals;

using namespace lito::frontend::lexical;

namespace lito::frontend::preprocessor
{

struct ScanDirectiveReader {
    const ScanFileStorage& storage;
    SourceId               source;

    auto kind(usize index) const noexcept -> TokenKind {
        return storage.token(source, index).kind();
    }
    auto text(usize index) const noexcept -> TokenText {
        return storage.token(source, index).text();
    }
    auto start_of_line(usize index) const noexcept -> bool {
        return storage.token(source, index).start_of_line();
    }
    auto comment(usize) const noexcept -> bool { return false; }
};

} // namespace lito::frontend::preprocessor

export namespace lito::frontend::preprocessor
{

using ScratchTokenVec    = Vec<Token, FrontendScratchAllocator>;
using ScratchTokenVecVec = Vec<ScratchTokenVec, FrontendScratchAllocator>;

struct PreprocessRequest {
    rstd::path::PathBuf source;
    String              environment_identity;
    usize               maximum_include_depth { usize(200) };
    bool                retain_active_comments { true };
    bool                collect_source_snapshots {};
};

struct PreprocessedTranslationUnit {
    SourceManager                               sources;
    SourceId                                    main_source {};
    Vec<Token>                                  tokens;
    Vec<SourceId>                               system_sources;
    Vec<CommentTrivia>                          active_comments;
    Vec<rstd::path::PathBuf>                    header_inputs;
    Vec<frontend::EmbeddedInput>                embedded_inputs;
    Vec<frontend::ExternalMacroMaterialization> external_macros;
    String                                      environment_identity;
    frontend::AttributeScopeUsage               attribute_scopes;
    usize                                       input_bytes {};
    PreprocessorStatistics                      statistics;
    Vec<frontend::SourceSnapshotObservation>    source_snapshots;
};

template<typename Sources,
         typename Includes,
         typename Embeds,
         typename Builtins,
         typename Externals,
         typename Identifiers,
         typename Pragmas,
         typename Events,
         typename Consumer,
         typename Observer>
    requires Impled<Identifiers, TokenMatcher>
class PreprocessorSession {
    struct ConditionalFrame {
        bool           parent_active { false };
        bool           branch_taken { false };
        bool           active { false };
        bool           saw_else { false };
        SourceLocation location;
    };

    struct IncludeFrame {
        SourceId      source {};
        Option<usize> search_index;
        bool          system { false };
    };

    struct PresumedLineMapping {
        SourceId                    source {};
        usize                       begin_offset {};
        usize                       physical_line {};
        usize                       presumed_line {};
        Option<rstd::path::PathBuf> path;
    };

    struct DisabledMacro {
        MacroDefinitionHandle definition;
        bool                  dynamic_builtin { false };
    };

    using ScratchConditionalVec = Vec<ConditionalFrame, FrontendScratchAllocator>;
    using ScratchDisabledVec    = Vec<DisabledMacro, FrontendScratchAllocator>;

    struct EmbedDirective {
        String        name;
        EmbedKind     kind { EmbedKind::Quoted };
        usize         offset {};
        Option<usize> limit;
        Vec<Token>    prefix;
        Vec<Token>    suffix;
        Vec<Token>    if_empty;
    };

    struct ResolvedEmbed {
        EmbedResolution resource;
        usize           length {};
    };

    class DisabledMacros {
    public:
        explicit DisabledMacros(FrontendScratchAllocator allocator)
            : values_(ScratchDisabledVec::new_in(allocator)) {}

        auto contains(ref<str> value) const -> bool {
            return values_.iter().any([&](auto macro) {
                return macro->definition->name.as_str() == value;
            });
        }

        auto contains_dynamic(ref<str> value) const -> bool {
            if (dynamic_builtins_ == usize {}) return false;
            return values_.iter().any([&](auto macro) {
                return macro->dynamic_builtin && macro->definition->name.as_str() == value;
            });
        }

        auto push(MacroDefinitionHandle definition, bool dynamic_builtin) -> void {
            if (dynamic_builtin) ++dynamic_builtins_;
            values_.push(DisabledMacro { .definition      = rstd::move(definition),
                                         .dynamic_builtin = dynamic_builtin });
        }

        auto pop() -> void {
            auto macro = values_.pop().unwrap();
            if (macro.dynamic_builtin) --dynamic_builtins_;
        }

    private:
        ScratchDisabledVec values_;
        usize              dynamic_builtins_ {};
    };

    class ExpansionInput {
        struct Frame {
            ScratchTokenVec tokens;
            usize           index {};
            bool            macro { false };
        };

    public:
        ExpansionInput(ScratchTokenVec          tokens,
                       DisabledMacros&          disabled,
                       FrontendScratchAllocator allocator)
            : frames_(Vec<Frame, FrontendScratchAllocator>::new_in(allocator)),
              disabled_(disabled) {
            frames_.push(Frame { .tokens = rstd::move(tokens) });
        }

        ~ExpansionInput() {
            while (! frames_.is_empty()) pop();
        }

        auto peek(bool skip_newlines = false) const -> const Token* {
            // Lookahead must not re-enable the macro producing the current token.
            for (auto frame = frames_.len(); frame != usize {};) {
                const auto& current = frames_[--frame];
                for (auto index = current.index; index < current.tokens.len(); ++index) {
                    const auto& token = current.tokens[index];
                    if (! skip_newlines || token.kind != TokenKind::Newline)
                        return rstd::addressof(token);
                }
            }
            return nullptr;
        }

        auto next() -> Option<Token> {
            while (! frames_.is_empty()) {
                auto& frame = frames_[frames_.len() - usize(1)];
                if (frame.index < frame.tokens.len())
                    return Some(rstd::move(frame.tokens[frame.index++]));
                pop();
            }
            return None();
        }

        auto push(ScratchTokenVec tokens, MacroDefinitionHandle macro) -> void {
            auto dynamic = macro->is_dynamic_builtin();
            disabled_.push(rstd::move(macro), dynamic);
            frames_.push(Frame { .tokens = rstd::move(tokens), .macro = true });
        }

    private:
        auto pop() -> void {
            if (frames_.pop().unwrap().macro) disabled_.pop();
        }

        Vec<Frame, FrontendScratchAllocator> frames_;
        DisabledMacros&                      disabled_;
    };

    enum class TokenCloneKind
    {
        SourceMaterialization,
        MacroLiteral,
        MacroRawArgument,
        MacroExpansionInput,
        MacroExpandedArgumentReuse,
        Other,
    };

    struct RawStatistics {
        size_t files {};
        size_t source_tokens {};
        size_t source_comments {};
        size_t active_comments {};
        size_t token_clones {};
        size_t source_token_materializations {};
        size_t macro_literal_clones {};
        size_t macro_raw_argument_clones {};
        size_t macro_expansion_input_clones {};
        size_t macro_expanded_argument_reuse_clones {};
        size_t other_token_clones {};
        size_t synthetic_tokens {};
        size_t directives {};
        size_t conditionals {};
        size_t macro_lookups {};
        size_t macro_negative_cache_hits {};
        size_t macro_expansions {};
        size_t macro_definitions {};
        size_t macro_operations {};
        size_t macro_expanded_parameter_uses {};
        size_t macro_raw_parameter_uses {};
        size_t macro_stringifications {};
        size_t macro_token_pastes {};
        size_t macro_va_opt_uses {};
        size_t pragma_fragment_lexes {};
        size_t macro_identifier_validations {};
        size_t include_attempts {};
        size_t include_hits {};
        size_t consumer_batches {};
        size_t consumer_tokens {};
    };

    class ActivityGuard {
    public:
        ActivityGuard(PreprocessorSession& session, PreprocessorActivity activity) noexcept
            : session_(&session), activity_(activity) {
            session_->begin_activity(activity_);
        }

        ActivityGuard(const ActivityGuard&)                    = delete;
        auto operator=(const ActivityGuard&) -> ActivityGuard& = delete;

        ~ActivityGuard() { session_->end_activity(activity_); }

    private:
        PreprocessorSession* session_;
        PreprocessorActivity activity_;
    };

public:
    PreprocessorSession(PreprocessRequest        request,
                        FrontendScratchAllocator scratch_allocator,
                        Sources&                 sources,
                        Includes&                includes,
                        Embeds&                  embeds,
                        Builtins&                builtins,
                        Externals&               externals,
                        Identifiers&             identifiers,
                        Pragmas&                 pragmas,
                        Events&                  events,
                        Consumer&                consumer,
                        Observer&                observer)
        : request_(rstd::move(request)),
          scratch_allocator_(scratch_allocator),
          source_provider_(sources),
          include_resolver_(includes),
          embed_resolver_(embeds),
          builtin_provider_(builtins),
          external_macro_provider_(externals),
          identifier_matcher_(identifiers),
          pragma_handler_(pragmas),
          event_sink_(events),
          consumer_(consumer),
          observer_(observer),
          macros_(MacroTable::make(scratch_allocator)) {}

    auto run() -> Result<PreprocessedTranslationUnit> {
        {
            auto activity   = ActivityGuard(*this, PreprocessorActivity::PredefinedMacros);
            auto predefined = as<BuiltinProvider>(builtin_provider_).predefined_macros();
            if (predefined.is_err()) return Err(rstd::move(predefined).unwrap_err());
            for (auto& operation : *predefined) {
                if (operation.kind == PredefinedMacroOperationKind::Define) {
                    if (operation.definition.is_none()) {
                        return Err(
                            Error::make("predefined macro define operation has no definition"_str));
                    }
                    record_macro_definition(**operation.definition);
                    (void)macros_.define_shared(rstd::move(operation.definition).unwrap());
                } else {
                    (void)macros_.undefine(operation.name.as_str());
                }
            }
        }

        {
            auto activity  = ActivityGuard(*this, PreprocessorActivity::TranslationUnit);
            auto processed = process_file(request_.source.as_path(), None());
            if (processed.is_err()) {
                auto error = rstd::move(processed).unwrap_err();
                if (error.path.is_none() && error.location.is_some() &&
                    error.location->source < sources_.len()) {
                    error.path =
                        Some(rstd::path::PathBuf::from(sources_.path(error.location->source)));
                }
                return Err(rstd::move(error));
            }
        }
        auto statistics = finish_statistics();
        return Ok(PreprocessedTranslationUnit {
            .sources              = rstd::move(sources_),
            .main_source          = main_source_,
            .tokens               = Vec<Token>::make(),
            .system_sources       = rstd::move(system_sources_),
            .active_comments      = rstd::move(active_comments_),
            .header_inputs        = Vec<rstd::path::PathBuf>::make(),
            .embedded_inputs      = rstd::move(embedded_inputs_),
            .external_macros      = rstd::move(external_macros_),
            .environment_identity = environment_identity(),
            .attribute_scopes     = rstd::move(attribute_scopes_),
            .input_bytes          = input_bytes_,
            .statistics           = statistics,
            .source_snapshots     = rstd::move(source_snapshots_),
        });
    }

private:
    auto scratch_tokens() -> ScratchTokenVec { return ScratchTokenVec::new_in(scratch_allocator_); }

    auto scratch_tokens(usize capacity) -> ScratchTokenVec {
        return ScratchTokenVec::with_capacity_in(capacity, scratch_allocator_);
    }

    auto scratch_token_vectors(usize capacity = usize {}) -> ScratchTokenVecVec {
        return ScratchTokenVecVec::with_capacity_in(capacity, scratch_allocator_);
    }

    auto disabled_macros() -> DisabledMacros { return DisabledMacros(scratch_allocator_); }

    auto begin_activity(PreprocessorActivity activity) -> void {
        as<PreprocessorObserver>(observer_).begin(activity);
    }

    auto end_activity(PreprocessorActivity activity) -> void {
        as<PreprocessorObserver>(observer_).end(activity);
    }

    auto finish_statistics() const noexcept -> PreprocessorStatistics {
        return PreprocessorStatistics {
            .files                         = usize(raw_statistics_.files),
            .source_tokens                 = usize(raw_statistics_.source_tokens),
            .source_comments               = usize(raw_statistics_.source_comments),
            .active_comments               = usize(raw_statistics_.active_comments),
            .token_clones                  = usize(raw_statistics_.token_clones),
            .source_token_materializations = usize(raw_statistics_.source_token_materializations),
            .macro_literal_clones          = usize(raw_statistics_.macro_literal_clones),
            .macro_raw_argument_clones     = usize(raw_statistics_.macro_raw_argument_clones),
            .macro_expansion_input_clones  = usize(raw_statistics_.macro_expansion_input_clones),
            .macro_expanded_argument_reuse_clones =
                usize(raw_statistics_.macro_expanded_argument_reuse_clones),
            .other_token_clones            = usize(raw_statistics_.other_token_clones),
            .synthetic_tokens              = usize(raw_statistics_.synthetic_tokens),
            .directives                    = usize(raw_statistics_.directives),
            .conditionals                  = usize(raw_statistics_.conditionals),
            .macro_lookups                 = usize(raw_statistics_.macro_lookups),
            .macro_negative_cache_hits     = usize(raw_statistics_.macro_negative_cache_hits),
            .macro_expansions              = usize(raw_statistics_.macro_expansions),
            .macro_definitions             = usize(raw_statistics_.macro_definitions),
            .macro_operations              = usize(raw_statistics_.macro_operations),
            .macro_expanded_parameter_uses = usize(raw_statistics_.macro_expanded_parameter_uses),
            .macro_raw_parameter_uses      = usize(raw_statistics_.macro_raw_parameter_uses),
            .macro_stringifications        = usize(raw_statistics_.macro_stringifications),
            .macro_token_pastes            = usize(raw_statistics_.macro_token_pastes),
            .macro_va_opt_uses             = usize(raw_statistics_.macro_va_opt_uses),
            .pragma_fragment_lexes         = usize(raw_statistics_.pragma_fragment_lexes),
            .macro_identifier_validations  = usize(raw_statistics_.macro_identifier_validations),
            .include_attempts              = usize(raw_statistics_.include_attempts),
            .include_hits                  = usize(raw_statistics_.include_hits),
            .consumer_batches              = usize(raw_statistics_.consumer_batches),
            .consumer_tokens               = usize(raw_statistics_.consumer_tokens),
        };
    }

    auto failure(ref<str> message, SourceLocation location) -> Error {
        auto error = Error::at(message.into(), location);
        if (location.source < sources_.len()) {
            error.path = Some(rstd::path::PathBuf::from(sources_.path(location.source)));
        }
        return error;
    }

    auto failure(String message, SourceLocation location) -> Error {
        auto error = Error::at(rstd::move(message), location);
        if (location.source < sources_.len()) {
            error.path = Some(rstd::path::PathBuf::from(sources_.path(location.source)));
        }
        return error;
    }

    auto path_text(ref<rstd::path::Path> path, SourceLocation location) -> Result<String> {
        auto text = path.to_str();
        if (text.is_none()) {
            return Err(
                failure(rstd::format("source path '{}' is not valid UTF-8", path), location));
        }
        return Ok(String::make(*text));
    }

    auto emit(Event event) -> Result<empty> {
        if (! as<PreprocessorEventSink>(event_sink_).wants(event.kind)) return Ok(empty {});
        return as<PreprocessorEventSink>(event_sink_).on_event(event);
    }

    auto emit_name(EventKind kind, ref<str> name, SourceLocation location) -> Result<empty> {
        if (! as<PreprocessorEventSink>(event_sink_).wants(kind)) return Ok(empty {});
        auto event = Event { .kind = kind, .name = String::make(name), .location = location };
        return as<PreprocessorEventSink>(event_sink_).on_event(event);
    }

    auto active(const ScratchConditionalVec& conditions) const -> bool {
        return conditions.is_empty() || conditions[conditions.len() - usize(1)].active;
    }

    auto clone_token(const Token& token, TokenCloneKind kind = TokenCloneKind::Other) -> Token {
        ++raw_statistics_.token_clones;
        switch (kind) {
        case TokenCloneKind::SourceMaterialization:
            ++raw_statistics_.source_token_materializations;
            break;
        case TokenCloneKind::MacroLiteral: ++raw_statistics_.macro_literal_clones; break;
        case TokenCloneKind::MacroRawArgument: ++raw_statistics_.macro_raw_argument_clones; break;
        case TokenCloneKind::MacroExpansionInput:
            ++raw_statistics_.macro_expansion_input_clones;
            break;
        case TokenCloneKind::MacroExpandedArgumentReuse:
            ++raw_statistics_.macro_expanded_argument_reuse_clones;
            break;
        case TokenCloneKind::Other: ++raw_statistics_.other_token_clones; break;
        }
        return token.clone();
    }

    auto materialize_source_token(const ScanFileStorage& storage, SourceId source, usize index)
        -> Token {
        ++raw_statistics_.token_clones;
        ++raw_statistics_.source_token_materializations;
        auto token  = storage.token(source, index).materialize();
        auto cursor = line_mappings_.len();
        while (cursor > usize {}) {
            --cursor;
            const auto& mapping = line_mappings_[cursor];
            if (mapping.source != source || token.expansion.offset < mapping.begin_offset ||
                token.expansion.line < mapping.physical_line) {
                continue;
            }
            auto line = mapping.presumed_line + (token.expansion.line - mapping.physical_line);
            token.spelling.line  = line;
            token.expansion.line = line;
            if (mapping.path.is_some()) {
                token.presumed_path = Some(rstd::path::PathBuf::from(mapping.path->as_path()));
            }
            break;
        }
        return token;
    }

    template<typename Allocator>
    auto clone_tokens_counted(const Vec<Token, Allocator>& tokens, TokenCloneKind kind)
        -> ScratchTokenVec {
        auto result = scratch_tokens(tokens.len());
        for (const auto& token : tokens) result.push(clone_token(token, kind));
        return result;
    }

    auto record_macro_definition(const MacroDefinition& macro) -> void {
        ++raw_statistics_.macro_definitions;
        raw_statistics_.macro_operations += macro.operations().len().to_primitive();
    }

    auto number_token(i64 value, const Token& origin) -> Token {
        auto token = clone_token(origin);
        ++raw_statistics_.synthetic_tokens;
        token.kind          = TokenKind::PpNumber;
        token.text          = rstd::format("{}", value);
        token.start_of_line = origin.start_of_line;
        return token;
    }

    auto string_token(ref<str> value, const Token& origin) -> Token {
        auto text = String::make();
        text.push_ascii('"');
        auto begin = usize {};
        for (auto index = usize {}; index < value.len(); ++index) {
            auto byte = value[index];
            if (byte == u8('\\') || byte == u8('"')) {
                text.push_str(value.get(begin, index).unwrap());
                text.push_ascii('\\');
                text.push_ascii(byte);
                begin = index + usize(1);
            }
        }
        text.push_str(value.get(begin, value.len()).unwrap());
        text.push_ascii('"');
        auto token = clone_token(origin);
        ++raw_statistics_.synthetic_tokens;
        token.kind = TokenKind::StringLiteral;
        token.text = rstd::move(text);
        return token;
    }

    auto environment_identity() const -> String {
        if (builtin_identity_.is_empty()) return request_.environment_identity.clone();
        return rstd::format(
            "{}:{}", request_.environment_identity.as_str(), builtin_identity_.as_str());
    }

    auto prepare_external_macro(ref<str> name, SourceLocation location) -> Result<empty> {
        if (resolved_external_macros_.contains_key(name)) return Ok(empty {});
        auto resolved = as<ExternalMacroProvider>(external_macro_provider_).resolve(name, location);
        if (resolved.is_err()) return Err(rstd::move(resolved).unwrap_err());
        if (resolved->is_none()) return Ok(empty {});
        auto value = rstd::move(resolved).unwrap().unwrap();
        if (value.dependency_key.is_empty() || value.value_identity.is_empty()) {
            return Err(failure("external macro resolution has an empty identity"_str, location));
        }
        if (value.state == frontend::ExternalMacroState::Defined) {
            if (value.definition.is_none() || value.compiler_definition.is_none() ||
                (**value.definition).name.as_str() != name) {
                return Err(
                    failure("defined external macro has an invalid definition"_str, location));
            }
            record_macro_definition(**value.definition);
            (void)macros_.define_shared(value.definition->clone());
        } else if (value.definition.is_some() || value.compiler_definition.is_some()) {
            return Err(failure("undefined external macro carries a definition"_str, location));
        }
        resolved_external_macros_.insert(String::make(name), empty {});
        external_macros_.push(frontend::ExternalMacroMaterialization {
            .name                = String::make(name),
            .dependency_key      = rstd::move(value.dependency_key),
            .value_identity      = rstd::move(value.value_identity),
            .state               = value.state,
            .compiler_definition = rstd::move(value.compiler_definition),
        });
        return Ok(empty {});
    }

    auto lookup_macro(ref<str> name, SourceLocation location)
        -> Result<Option<MacroDefinitionHandle>> {
        auto found = macros_.get(name);
        if (found.is_some() || resolved_external_macros_.contains_key(name)) {
            return Ok(rstd::move(found));
        }
        auto prepared = prepare_external_macro(name, location);
        if (prepared.is_err()) return Err(rstd::move(prepared).unwrap_err());
        return Ok(macros_.get(name));
    }

    auto contains_macro(ref<str> name, SourceLocation location) -> Result<bool> {
        auto found = lookup_macro(name, location);
        if (found.is_err()) return Err(rstd::move(found).unwrap_err());
        return Ok(found->is_some());
    }

    auto move_range(ScratchTokenVec& input, usize begin, usize end) -> ScratchTokenVec {
        auto result = scratch_tokens(end - begin);
        for (auto index = begin; index < end; ++index) result.push(rstd::move(input[index]));
        return result;
    }

    auto stringify(slice<Token> argument, const Token& origin) -> Token {
        auto text = Vec<u8>::make();
        text.push(u8('"'));
        auto first = true;
        for (const auto& token : argument) {
            if (token.kind == TokenKind::Newline) continue;
            if (! first && token.leading_space) text.push(u8(' '));
            auto value = token.text.as_bytes();
            for (auto byte : value) {
                if ((token.kind == TokenKind::StringLiteral ||
                     token.kind == TokenKind::CharacterLiteral) &&
                    (byte == u8('\\') || byte == u8('"')))
                    text.push(u8('\\'));
                text.push(u8(byte));
            }
            first = false;
        }
        text.push(u8('"'));
        auto result = clone_token(origin);
        ++raw_statistics_.synthetic_tokens;
        result.kind = TokenKind::StringLiteral;
        result.text = TokenText(rstd::move(text));
        return result;
    }

    auto string_contents(const Token& token, ref<str> purpose) -> Result<String> {
        if (token.text.utf8().is_err())
            return Err(failure(rstd::format("{} requires UTF-8 text", purpose), token.expansion));
        if (token.kind != TokenKind::StringLiteral || token.text.len() < usize(2) ||
            token.text.utf8().unwrap().as_bytes()[usize {}] != u8('"') ||
            token.text.utf8().unwrap().as_bytes()[token.text.len() - usize(1)] != u8('"')) {
            return Err(failure(rstd::format("{} requires an ordinary string literal", purpose),
                               token.expansion));
        }
        auto contents = token.text.utf8().unwrap().get(usize(1), token.text.len() - usize(1));
        if (contents.is_none()) {
            return Err(failure(rstd::format("{} has an invalid string literal", purpose),
                               token.expansion));
        }
        return Ok(String::make(*contents));
    }

    auto pragma_macro_name(const ScratchTokenVec& tokens, SourceLocation location)
        -> Result<String> {
        if (tokens.len() != usize(4) || tokens[usize(1)].text != "("_str ||
            tokens[usize(3)].text != ")"_str) {
            return Err(failure("macro stack pragma requires one string literal"_str, location));
        }
        auto name = string_contents(tokens[usize(2)], "macro stack pragma"_str);
        if (name.is_err()) return name;
        ++raw_statistics_.macro_identifier_validations;
        if (! is_identifier_spelling(name->as_str())) {
            return Err(failure("macro stack pragma requires an identifier name"_str, location));
        }
        return name;
    }

    auto handle_pragma(ScratchTokenVec tokens, SourceLocation location) -> Result<empty> {
        if (tokens.len() == usize(1) && tokens[usize {}].text == "once"_str) {
            if (include_stack_.is_empty()) {
                return Err(failure("pragma once has no current source"_str, location));
            }
            auto source = include_stack_[include_stack_.len() - usize(1)].source;
            auto text   = sources_.path(source).to_str();
            if (text.is_some()) once_files_.insert(String::make(*text), empty {});
            return Ok(empty {});
        }
        if (! tokens.is_empty() && (tokens[usize {}].text == "push_macro"_str ||
                                    tokens[usize {}].text == "pop_macro"_str)) {
            auto push = tokens[usize {}].text == "push_macro"_str;
            auto name = pragma_macro_name(tokens, location);
            if (name.is_err()) return Err(rstd::move(name).unwrap_err());
            if (push) {
                auto stored = lookup_macro(name->as_str(), location);
                if (stored.is_err()) return Err(rstd::move(stored).unwrap_err());
                auto stack = macro_stacks_.get_mut(name->as_str());
                if (stack.is_none()) {
                    auto values = Vec<Option<MacroDefinitionHandle>>::make();
                    values.push(rstd::move(stored).unwrap());
                    macro_stacks_.insert(rstd::move(name).unwrap(), rstd::move(values));
                } else {
                    (**stack).push(rstd::move(stored).unwrap());
                }
                return Ok(empty {});
            }
            auto stack = macro_stacks_.get_mut(name->as_str());
            if (stack.is_none() || (**stack).is_empty()) {
                return Err(failure(
                    rstd::format("no pushed definition for macro '{}'", name->as_str()), location));
            }
            auto restored = (**stack).pop().unwrap();
            if (restored.is_some()) {
                (void)macros_.define_handle(rstd::move(restored).unwrap());
            } else {
                (void)macros_.undefine(name->as_str());
            }
            return Ok(empty {});
        }
        if (tokens.len() >= usize(2) && tokens[usize {}].text == "clang"_str &&
            tokens[usize(1)].text == "attribute"_str) {
            attribute_scopes_.complete = false;
        }
        auto outcome =
            as<PragmaHandler>(pragma_handler_)
                .handle(PragmaRequest { .tokens = tokens.as_slice(), .location = location });
        if (outcome.is_err()) return Err(rstd::move(outcome).unwrap_err());
        return Ok(empty {});
    }

    auto destringize_pragma(const Token& token) -> Result<ScratchTokenVec> {
        auto encoded = string_contents(token, "_Pragma"_str);
        if (encoded.is_err()) return Err(rstd::move(encoded).unwrap_err());
        auto contents = Vec<u8>::make();
        auto bytes    = encoded->as_str().as_bytes();
        for (auto index = usize {}; index < bytes.len(); ++index) {
            if (bytes[index] == u8('\\') && index + usize(1) < bytes.len() &&
                (bytes[index + usize(1)] == u8('\\') || bytes[index + usize(1)] == u8('"'))) {
                ++index;
            }
            contents.push(bytes[index]);
        }
        auto decoded = String::from_utf8(rstd::move(contents));
        if (decoded.is_err())
            return Err(failure("_Pragma contents are not valid UTF-8"_str, token.spelling));
        ++raw_statistics_.pragma_fragment_lexes;
        auto lexed = lex_preprocessing_fragment(rstd::move(decoded).unwrap(), token.spelling);
        if (lexed.is_err()) return Err(rstd::move(lexed).unwrap_err());
        auto result = scratch_tokens();
        for (auto& item : *lexed) {
            if (item.kind == TokenKind::Newline) continue;
            item.expansion = token.expansion;
            result.push(rstd::move(item));
        }
        return Ok(rstd::move(result));
    }

    auto pasted(Token left, const Token& right) -> Result<Token> {
        ++raw_statistics_.macro_token_pastes;
        ++raw_statistics_.synthetic_tokens;
        left.text.push_bytes(right.text.as_bytes());
        if (left.text.is_empty()) {
            return Err(failure("token paste produced an empty token"_str, left.expansion));
        }
        auto classified = classify_preprocessing_token(left.text.clone_bytes(), left.expansion);
        if (classified.is_err()) {
            return Err(failure(rstd::format("token paste '{}' did not form one preprocessing token",
                                            left.text.display().as_str()),
                               left.expansion));
        }
        left.kind = *classified;
        return Ok(rstd::move(left));
    }

    auto parse_arguments(ExpansionInput& input, DisabledMacros& disabled)
        -> Result<ScratchTokenVecVec> {
        auto open = input.next().unwrap();
        while (open.kind == TokenKind::Newline) open = input.next().unwrap();
        auto arguments = scratch_token_vectors();
        auto argument  = scratch_tokens();
        auto depth     = usize {};
        for (;;) {
            auto next = input.next();
            if (next.is_none()) break;
            Token token = rstd::move(next).unwrap();
            if (token.kind == TokenKind::Newline) continue;
            if (token.text == "("_str) {
                ++depth;
            } else if (token.text == ")"_str) {
                if (depth == usize {}) {
                    arguments.push(rstd::move(argument));
                    return Ok(rstd::move(arguments));
                }
                --depth;
            } else if (token.text == ","_str && depth == usize {}) {
                arguments.push(rstd::move(argument));
                argument = scratch_tokens();
                continue;
            }
            if (token.kind == TokenKind::Identifier && token.text.utf8().is_ok() &&
                disabled.contains(token.text.utf8().unwrap()))
                token.disable_expand = true;
            argument.push(rstd::move(token));
        }
        return Err(failure("unterminated macro invocation"_str, open.expansion));
    }

    auto variadic_argument(const MacroDefinition& macro,
                           ScratchTokenVecVec&    arguments,
                           const Token&           origin,
                           bool                   consume_arguments) -> ScratchTokenVec {
        auto result = scratch_tokens();
        auto fixed  = macro.parameters.is_some() ? macro.parameters->len() : usize {};
        for (auto index = fixed; index < arguments.len(); ++index) {
            if (! result.is_empty()) {
                auto comma = clone_token(origin);
                ++raw_statistics_.synthetic_tokens;
                comma.kind = TokenKind::Punctuation;
                comma.text = ","_Str;
                result.push(rstd::move(comma));
            }
            for (auto& token : arguments[index]) {
                result.push(consume_arguments
                                ? rstd::move(token)
                                : clone_token(token, TokenCloneKind::MacroRawArgument));
            }
        }
        return result;
    }

    auto substitute_operations(const MacroDefinition& macro,
                               usize                  begin,
                               usize                  end,
                               ScratchTokenVecVec&    arguments,
                               ScratchTokenVec&       variadic,
                               const Token&           origin,
                               DisabledMacros&        disabled,
                               bool consume_arguments) -> Result<ScratchTokenVec> {
        auto fixed = macro.parameters.is_some() ? macro.parameters->len() : usize {};
        auto expanded_arguments =
            Vec<Option<ScratchTokenVec>, FrontendScratchAllocator>::with_capacity_in(
                fixed + usize(1), scratch_allocator_);
        for (auto index = usize {}; index <= fixed; ++index)
            expanded_arguments.emplace_back(None());
        auto expanded_argument = [&](usize            parameter,
                                     ScratchTokenVec& argument,
                                     bool             last_use) -> Result<ScratchTokenVec> {
            if (expanded_arguments[parameter].is_none()) {
                auto input =
                    consume_arguments && macro.can_consume_argument(parameter)
                        ? rstd::move(argument)
                        : clone_tokens_counted(argument, TokenCloneKind::MacroExpansionInput);
                auto expanded = expand(rstd::move(input), disabled);
                if (expanded.is_err()) return Err(rstd::move(expanded).unwrap_err());
                expanded_arguments[parameter] = Some(rstd::move(expanded).unwrap());
            }
            if (last_use) return Ok(rstd::move(expanded_arguments[parameter]).unwrap_unchecked());
            return Ok(clone_tokens_counted(*expanded_arguments[parameter],
                                           TokenCloneKind::MacroExpandedArgumentReuse));
        };
        auto        result     = scratch_tokens();
        const auto& operations = macro.operations();
        for (auto index = begin; index < end;) {
            const auto& operation = operations[index];
            const auto& token     = macro.replacement[operation.token_index];
            auto        piece     = scratch_tokens();
            if (operation.kind == MacroReplacementOperationKind::VaOpt) {
                ++raw_statistics_.macro_va_opt_uses;
                if (! operation.valid) {
                    return Err(failure("unterminated __VA_OPT__"_str, token.expansion));
                }
                if (! variadic.is_empty()) {
                    auto substituted = substitute_operations(macro,
                                                             index + usize(1),
                                                             operation.end,
                                                             arguments,
                                                             variadic,
                                                             origin,
                                                             disabled,
                                                             false);
                    if (substituted.is_err()) return Err(rstd::move(substituted).unwrap_err());
                    piece = rstd::move(substituted).unwrap();
                }
            } else if (operation.kind == MacroReplacementOperationKind::StringifyParameter) {
                ++raw_statistics_.macro_stringifications;
                auto* argument = &variadic;
                if (operation.parameter < fixed) argument = &arguments[operation.parameter];
                piece.push(stringify(argument->as_slice(), origin));
            } else if (operation.kind == MacroReplacementOperationKind::RawParameter) {
                ++raw_statistics_.macro_raw_parameter_uses;
                auto* argument = &variadic;
                if (operation.parameter < fixed) argument = &arguments[operation.parameter];
                piece = clone_tokens_counted(*argument, TokenCloneKind::MacroRawArgument);
            } else if (operation.kind == MacroReplacementOperationKind::ExpandedParameter) {
                ++raw_statistics_.macro_expanded_parameter_uses;
                auto* argument = &variadic;
                if (operation.parameter < fixed) argument = &arguments[operation.parameter];
                auto expanded =
                    expanded_argument(operation.parameter, *argument, operation.last_expanded_use);
                if (expanded.is_err()) return Err(rstd::move(expanded).unwrap_err());
                piece = rstd::move(expanded).unwrap();
            } else {
                piece.push(clone_token(token, TokenCloneKind::MacroLiteral));
            }

            auto raw_variadic = operation.kind == MacroReplacementOperationKind::RawParameter &&
                                operation.parameter == fixed;
            if (operation.paste_before) {
                auto comma_variadic = raw_variadic && ! result.is_empty() &&
                                      result[result.len() - usize(1)].text == ","_str;
                if (comma_variadic) {
                    if (piece.is_empty()) (void)result.pop();
                    for (auto& item : piece) result.push(rstd::move(item));
                } else if (piece.is_empty()) {
                    if (! result.is_empty() && result[result.len() - usize(1)].text.is_empty()) {
                        (void)result.pop();
                    }
                } else if (! result.is_empty()) {
                    auto left     = result.pop().unwrap();
                    auto combined = pasted(rstd::move(left), piece[usize {}]);
                    if (combined.is_err()) return Err(rstd::move(combined).unwrap_err());
                    result.push(rstd::move(combined).unwrap());
                    for (auto part = usize(1); part < piece.len(); ++part) {
                        result.push(rstd::move(piece[part]));
                    }
                } else {
                    for (auto& item : piece) result.push(rstd::move(item));
                }
            } else if (piece.is_empty() && operation.paste_after) {
                auto placemarker = clone_token(origin);
                ++raw_statistics_.synthetic_tokens;
                placemarker.kind = TokenKind::Punctuation;
                placemarker.text = String::make();
                result.push(rstd::move(placemarker));
            } else {
                for (auto& item : piece) result.push(rstd::move(item));
            }
            index = operation.kind == MacroReplacementOperationKind::VaOpt ? operation.end
                                                                           : index + usize(1);
        }
        for (auto& token : result) token.expansion = origin.expansion;
        return Ok(rstd::move(result));
    }

    auto substitute(const MacroDefinition& macro,
                    ScratchTokenVecVec&    arguments,
                    const Token&           origin,
                    DisabledMacros&        disabled,
                    bool                   consume_arguments = true) -> Result<ScratchTokenVec> {
        auto fixed          = macro.parameters.is_some() ? macro.parameters->len() : usize {};
        auto argument_count = arguments.len();
        if (! macro.variadic && fixed == usize {} && argument_count == usize(1) &&
            arguments[usize {}].is_empty()) {
            argument_count = usize {};
        }
        if ((! macro.variadic && argument_count != fixed) ||
            (macro.variadic && arguments.len() < fixed)) {
            return Err(failure(rstd::format("macro '{}' expects {} argument(s), got {}",
                                            macro.name.as_str(),
                                            fixed,
                                            argument_count),
                               origin.expansion));
        }
        auto variadic = variadic_argument(
            macro, arguments, origin, consume_arguments && macro.can_consume_argument(fixed));
        return substitute_operations(macro,
                                     usize {},
                                     macro.operations().len(),
                                     arguments,
                                     variadic,
                                     origin,
                                     disabled,
                                     consume_arguments);
    }

    auto joined_argument(const ScratchTokenVec& tokens) -> String {
        auto result = String::make();
        for (const auto& token : tokens) {
            if (token.kind != TokenKind::Newline) result.push_str(token.text.utf8().unwrap());
        }
        return result;
    }

    template<typename Query>
    auto evaluate_builtin_query(const ScratchTokenVec& argument, const Token& origin)
        -> Result<i64> {
        for (const auto& token : argument) {
            if (token.text.utf8().is_err())
                return Err(failure("builtin argument requires UTF-8 text"_str, token.expansion));
        }
        using Handler = typename Query::Handler;

        auto value = String::make();
        if constexpr (Handler::form == BuiltinQueryArgumentForm::Identifier) {
            if (argument.len() != usize(1) || argument[usize {}].kind != TokenKind::Identifier) {
                return Err(
                    failure(rstd::format("builtin '{}' requires one identifier", Query::name),
                            origin.expansion));
            }
            value = String::make(argument[usize {}].text.utf8().unwrap());
        } else if constexpr (Handler::form == BuiltinQueryArgumentForm::StringLiteral) {
            if (argument.len() != usize(1)) {
                return Err(
                    failure(rstd::format("builtin '{}' requires one string literal", Query::name),
                            origin.expansion));
            }
            auto purpose  = rstd::format("builtin '{}'", Query::name);
            auto contents = string_contents(argument[usize {}], purpose.as_str());
            if (contents.is_err()) return Err(rstd::move(contents).unwrap_err());
            value = rstd::move(contents).unwrap();
        } else {
            value = joined_argument(argument);
        }
        auto key = BuiltinQueryKey::template make<Query>(value.as_str());
        if (key.template is<HasCppAttributeQuery>()) {
            auto scoped = key.argument.as_str().split_once("::"_str);
            if (scoped.is_some()) attribute_scopes_.observe(scoped->template get<0>());
        }
        return as<BuiltinProvider>(builtin_provider_).evaluate(key);
    }

    auto include_query(const Token& origin, bool include_next, const ScratchTokenVec& argument)
        -> Result<bool> {
        for (const auto& token : argument) {
            if (token.text.utf8().is_err())
                return Err(failure("header name requires UTF-8 text"_str, token.expansion));
        }
        if (include_stack_.is_empty()) {
            return Err(failure("include query has no current source"_str, origin.expansion));
        }
        auto kind   = include_next ? IncludeKind::NextQuoted : IncludeKind::Quoted;
        auto header = String::make();
        if (argument.len() == usize(1) && argument[usize {}].kind == TokenKind::StringLiteral) {
            auto text  = argument[usize {}].text.utf8().unwrap();
            auto bytes = text.as_bytes();
            if (bytes.len() < usize(2))
                return Err(failure("invalid include query"_str, origin.expansion));
            auto inside = text.get(usize(1), text.len() - usize(1));
            if (inside.is_none())
                return Err(failure("invalid include query"_str, origin.expansion));
            header = String::make(*inside);
        } else if (argument.len() >= usize(2) && argument[usize {}].text == "<"_str &&
                   argument[argument.len() - usize(1)].text == ">"_str) {
            kind = include_next ? IncludeKind::NextAngled : IncludeKind::Angled;
            for (auto index = usize(1); index + usize(1) < argument.len(); ++index) {
                header.push_str(argument[index].text.utf8().unwrap());
            }
        } else {
            return Err(
                failure("include query requires a quoted or angled header"_str, origin.expansion));
        }
        const auto& frame   = include_stack_[include_stack_.len() - usize(1)];
        auto        request = IncludeRequest {
            .name                  = rstd::move(header),
            .kind                  = kind,
            .including_path        = rstd::path::PathBuf::from(sources_.path(frame.source)),
            .previous_search_index = frame.search_index,
            .location              = origin.expansion,
            .contexts              = include_contexts(),
        };
        auto resolved = as<IncludeResolver>(include_resolver_).resolve(request);
        ++raw_statistics_.include_attempts;
        if (resolved.is_err()) return Err(rstd::move(resolved).unwrap_err());
        if (resolved->is_some()) ++raw_statistics_.include_hits;
        auto event = resolved->is_some() ? emit(Event {
                                               .kind     = EventKind::IncludeProbeResolved,
                                               .name     = request.name.clone(),
                                               .path     = Some((*resolved)->path.clone()),
                                               .location = origin.expansion,
                                           })
                                         : emit_name(EventKind::IncludeProbeNotFound,
                                                     request.name.as_str(),
                                                     origin.expansion);
        if (event.is_err()) return Err(rstd::move(event).unwrap_err());
        return Ok(resolved->is_some());
    }

    auto expand(ScratchTokenVec tokens, DisabledMacros& disabled, bool preserve_defined = false)
        -> Result<ScratchTokenVec> {
        auto input  = ExpansionInput(rstd::move(tokens), disabled, scratch_allocator_);
        auto output = scratch_tokens();
        for (;;) {
            auto next = input.next();
            if (next.is_none()) break;
            Token token = rstd::move(next).unwrap();
            if (preserve_defined && token.text == "defined"_str) {
                output.push(rstd::move(token));
                auto parenthesized = input.peek() && input.peek()->text == "("_str;
                if (parenthesized) {
                    output.push(input.next().unwrap());
                }
                if (input.peek()) {
                    auto operand           = input.next().unwrap();
                    operand.disable_expand = true;
                    output.push(rstd::move(operand));
                }
                if (parenthesized && input.peek() && input.peek()->text == ")"_str) {
                    output.push(input.next().unwrap());
                }
                continue;
            }
            if (token.kind != TokenKind::Identifier || token.disable_expand) {
                output.push(rstd::move(token));
                continue;
            }
            if (token.text.utf8().is_err())
                return Err(failure("invalid UTF-8 identifier"_str, token.expansion));
            auto revision = macros_.revision();
            if (token.is_known_unavailable_macro(revision)) {
                ++raw_statistics_.macro_negative_cache_hits;
                output.push(rstd::move(token));
                continue;
            }
            auto name       = token.text.utf8().unwrap();
            auto name_hash  = token.text.comparable_hash();
            auto name_bytes = name.as_bytes();
            if (! name_bytes.is_empty() && name_bytes[usize {}] == u8('_')) {
                if (disabled.contains_dynamic(name)) {
                    token.disable_expand = true;
                    output.push(rstd::move(token));
                    continue;
                }
                if (token.text.matches<LineBuiltin>()) {
                    output.push(number_token(as_cast<i64>(token.expansion.line), token));
                    continue;
                }
                if (token.text.matches<IncludeLevelBuiltin>()) {
                    auto level =
                        include_stack_.is_empty() ? usize {} : include_stack_.len() - usize(1);
                    output.push(number_token(as_cast<i64>(level), token));
                    continue;
                }
                if (token.text.matches<CounterBuiltin>()) {
                    output.push(number_token(as_cast<i64>(counter_), token));
                    ++counter_;
                    continue;
                }
                auto file      = token.text.matches<FileBuiltin>();
                auto file_name = token.text.matches<FileNameBuiltin>();
                auto base_file = token.text.matches<BaseFileBuiltin>();
                if (file || file_name || base_file) {
                    auto source =
                        base_file ? include_stack_[usize {}].source : token.expansion.source;
                    auto path = ! base_file && token.presumed_path.is_some()
                                    ? token.presumed_path->as_path()
                                    : sources_.path(source);
                    if (file_name && path.file_name().is_some()) {
                        auto text = (*path.file_name()).to_str();
                        if (text.is_some()) {
                            output.push(string_token(*text, token));
                            continue;
                        }
                    }
                    auto text = path.to_str();
                    if (text.is_none())
                        return Err(failure("source path is not valid UTF-8"_str, token.expansion));
                    output.push(string_token(*text, token));
                    continue;
                }
                auto date = token.text.matches<DateBuiltin>();
                auto time = token.text.matches<TimeBuiltin>();
                if (date || time) {
                    auto kind  = date ? BuiltinTextKind::Date : BuiltinTextKind::Time;
                    auto value = as<BuiltinProvider>(builtin_provider_).text(kind);
                    if (value.is_err()) return Err(rstd::move(value).unwrap_err());
                    builtin_identity_.push_str(name);
                    builtin_identity_.push_ascii('=');
                    builtin_identity_.push_str(value->as_str());
                    builtin_identity_.push_ascii(';');
                    output.push(string_token(value->as_str(), token));
                    continue;
                }
                if (token.text.matches<PragmaBuiltin>()) {
                    auto open = input.peek(true);
                    if (! open || open->text != "("_str) {
                        return Err(failure("_Pragma requires parentheses"_str, token.expansion));
                    }
                    auto parsed = parse_arguments(input, disabled);
                    if (parsed.is_err()) return Err(rstd::move(parsed).unwrap_err());
                    auto arguments = rstd::move(parsed).unwrap();
                    if (arguments.len() != usize(1)) {
                        return Err(
                            failure("_Pragma requires one string literal"_str, token.expansion));
                    }
                    auto expanded_argument =
                        expand(rstd::move(arguments[usize {}]), disabled, preserve_defined);
                    if (expanded_argument.is_err()) {
                        return Err(rstd::move(expanded_argument).unwrap_err());
                    }
                    if (expanded_argument->len() != usize(1)) {
                        return Err(
                            failure("_Pragma requires one string literal"_str, token.expansion));
                    }
                    auto pragma = destringize_pragma((*expanded_argument)[usize {}]);
                    if (pragma.is_err()) return Err(rstd::move(pragma).unwrap_err());
                    auto handled = handle_pragma(rstd::move(pragma).unwrap(), token.expansion);
                    if (handled.is_err()) return Err(rstd::move(handled).unwrap_err());
                    continue;
                }
                auto query_builtin      = BuiltinQuerySet::contains(name_hash, name);
                auto include_next       = token.text.matches<HasIncludeNextBuiltin>();
                auto include_builtin    = token.text.matches<HasIncludeBuiltin>() || include_next;
                auto embed_builtin      = token.text.matches<HasEmbedBuiltin>();
                auto identifier_builtin = token.text.matches<IsIdentifierBuiltin>();
                auto building_module    = token.text.matches<BuildingModuleBuiltin>();
                if (query_builtin || include_builtin || embed_builtin || identifier_builtin ||
                    building_module) {
                    auto open = input.peek(true);
                    if (! open || open->text != "("_str) {
                        return Err(failure(rstd::format("builtin '{}' requires parentheses", name),
                                           token.expansion));
                    }
                    auto parsed = parse_arguments(input, disabled);
                    if (parsed.is_err()) return Err(rstd::move(parsed).unwrap_err());
                    auto arguments = rstd::move(parsed).unwrap();
                    if (arguments.len() != usize(1)) {
                        return Err(failure(rstd::format("builtin '{}' requires one argument", name),
                                           token.expansion));
                    }
                    auto value = Result<i64>(Ok(i64 {}));
                    if (include_builtin) {
                        auto included = include_query(token, include_next, arguments[usize {}]);
                        if (included.is_err()) return Err(rstd::move(included).unwrap_err());
                        value = Ok(i64(*included));
                    } else if (embed_builtin) {
                        auto directive =
                            parse_embed(rstd::move(arguments[usize {}]), token.expansion);
                        if (directive.is_err()) return Err(rstd::move(directive).unwrap_err());
                        auto embedded = resolve_embed(*directive, token.expansion, true);
                        if (embedded.is_err()) return Err(rstd::move(embedded).unwrap_err());
                        if (embedded->is_none()) {
                            auto event = emit_name(EventKind::EmbedProbeNotFound,
                                                   directive->name.as_str(),
                                                   token.expansion);
                            if (event.is_err()) return Err(rstd::move(event).unwrap_err());
                            value = Ok(i64 {});
                        } else {
                            auto resolved = rstd::move(embedded).unwrap().unwrap();
                            record_embed(*directive, resolved);
                            auto event = emit(Event {
                                .kind     = EventKind::EmbedProbeResolved,
                                .name     = directive->name.clone(),
                                .path     = Some(resolved.resource.path.clone()),
                                .location = token.expansion,
                            });
                            if (event.is_err()) return Err(rstd::move(event).unwrap_err());
                            value = Ok(resolved.length == usize {} ? i64(2) : i64(1));
                        }
                    } else if (identifier_builtin || building_module) {
                        if (arguments[usize {}].len() != usize(1) ||
                            arguments[usize {}][usize {}].kind != TokenKind::Identifier) {
                            return Err(failure(
                                rstd::format("builtin '{}' requires one identifier token", name),
                                token.expansion));
                        }
                        value = building_module
                                    ? Ok(i64 {})
                                    : Ok(i64(matches_token(identifier_matcher_,
                                                           arguments[usize {}][usize {}])));
                    } else {
                        auto matched = BuiltinQuerySet::visit(name_hash, name, [&](auto query) {
                            using Query = typename decltype(query)::type;
                            value       = evaluate_builtin_query<Query>(arguments[usize {}], token);
                        });
                        if (! matched) rstd::unreachable();
                    }
                    if (value.is_err()) return Err(rstd::move(value).unwrap_err());
                    output.push(number_token(*value, token));
                    continue;
                }
            }

            ++raw_statistics_.macro_lookups;
            auto resolved = lookup_macro(name, token.expansion);
            if (resolved.is_err()) return Err(rstd::move(resolved).unwrap_err());
            auto found = rstd::move(resolved).unwrap();
            if (found.is_none()) {
                token.mark_unavailable_macro(revision);
                output.push(rstd::move(token));
                continue;
            }
            if (disabled.contains(name)) {
                token.disable_expand = true;
                output.push(rstd::move(token));
                continue;
            }
            if ((**found).parameters.is_some()) {
                auto open = input.peek(true);
                if (! open || open->text != "("_str) {
                    output.push(rstd::move(token));
                    continue;
                }
            }
            auto        macro      = rstd::move(found).unwrap();
            const auto& definition = *macro;
            ++raw_statistics_.macro_expansions;
            auto replacement = scratch_tokens();
            if (definition.parameters.is_some()) {
                auto parsed = parse_arguments(input, disabled);
                if (parsed.is_err()) return Err(rstd::move(parsed).unwrap_err());
                auto arguments   = rstd::move(parsed).unwrap();
                auto substituted = substitute(definition, arguments, token, disabled);
                if (substituted.is_err()) return substituted;
                replacement = rstd::move(substituted).unwrap();
            } else {
                auto arguments   = scratch_token_vectors();
                auto substituted = substitute(definition, arguments, token, disabled);
                if (substituted.is_err()) return substituted;
                replacement = rstd::move(substituted).unwrap();
            }
            auto event =
                emit_name(EventKind::MacroExpanded, definition.name.as_str(), token.expansion);
            if (event.is_err()) return Err(rstd::move(event).unwrap_err());
            input.push(rstd::move(replacement), rstd::move(macro));
        }
        return Ok(rstd::move(output));
    }

    auto define_macro(const ScratchTokenVec& line, bool send_event) -> Result<empty> {
        auto parsed = parse_macro_definition(line, MacroDefinition::scratch(scratch_allocator_));
        if (parsed.is_err()) return Err(rstd::move(parsed).unwrap_err());
        auto external =
            prepare_external_macro(line[usize {}].text.utf8().unwrap(), line[usize {}].expansion);
        if (external.is_err()) return Err(rstd::move(external).unwrap_err());
        auto macro = rstd::move(parsed).unwrap();
        record_macro_definition(macro);
        auto previous = macros_.define(rstd::move(macro));
        (void)previous;
        if (send_event) {
            auto event = emit_name(EventKind::MacroDefined,
                                   line[usize {}].text.utf8().unwrap(),
                                   line[usize {}].expansion);
            if (event.is_err()) return event;
        }
        return Ok(empty {});
    }

    auto replace_defined(const ScratchTokenVec& line) -> Result<ScratchTokenVec> {
        auto result = scratch_tokens();
        for (auto index = usize {}; index < line.len();) {
            const auto& token = line[index];
            if (token.text != "defined"_str) {
                result.push(clone_token(token));
                ++index;
                continue;
            }
            auto cursor        = index + usize(1);
            auto parenthesized = cursor < line.len() && line[cursor].text == "("_str;
            if (parenthesized) ++cursor;
            if (cursor >= line.len() || line[cursor].kind != TokenKind::Identifier) {
                return Err(failure("defined requires an identifier"_str, token.expansion));
            }
            const auto& identifier = line[cursor].text;
            if (identifier.utf8().is_err())
                return Err(failure("invalid UTF-8 identifier"_str, line[cursor].expansion));
            auto contains = contains_macro(identifier.utf8().unwrap(), line[cursor].expansion);
            if (contains.is_err()) return Err(rstd::move(contains).unwrap_err());
            auto value = *contains || DynamicBuiltinSet::contains(identifier.comparable_hash(),
                                                                  identifier.utf8().unwrap());
            ++cursor;
            if (parenthesized) {
                if (cursor >= line.len() || line[cursor].text != ")"_str) {
                    return Err(failure("defined requires a closing ')'"_str, token.expansion));
                }
                ++cursor;
            }
            result.push(number_token(i64(value), token));
            index = cursor;
        }
        return Ok(rstd::move(result));
    }

    auto condition_value(const ScratchTokenVec& line) -> Result<bool> {
        auto disabled     = disabled_macros();
        auto current      = clone_tokens_counted(line, TokenCloneKind::Other);
        auto seen         = scratch_token_vectors();
        auto tokens_equal = [](const ScratchTokenVec& left, const ScratchTokenVec& right) -> bool {
            if (left.len() != right.len()) return false;
            for (usize index = usize {}; index < left.len(); ++index) {
                const auto& lhs = left[index];
                const auto& rhs = right[index];
                if (lhs.kind != rhs.kind || lhs.text != rhs.text ||
                    lhs.disable_expand != rhs.disable_expand) {
                    return false;
                }
            }
            return true;
        };

        for (;;) {
            // A macro replacement may produce another `defined` operator. Keep
            // applying the two standard preprocessing steps until the token
            // stream reaches a fixed point; the state set is the termination
            // guard for the only case that cannot converge.
            auto defined = replace_defined(current);
            if (defined.is_err()) return Err(rstd::move(defined).unwrap_err());
            auto expanded = expand(rstd::move(defined).unwrap(), disabled, true);
            if (expanded.is_err()) return Err(rstd::move(expanded).unwrap_err());
            auto next = scratch_tokens();
            for (auto& token : *expanded) {
                if (token.kind != TokenKind::Newline) next.push(rstd::move(token));
            }
            if (tokens_equal(current, next)) {
                current = rstd::move(next);
                break;
            }
            for (const auto& previous : seen) {
                if (! tokens_equal(previous, next)) continue;
                auto location = next.is_empty() ? SourceLocation {} : next[usize {}].expansion;
                return Err(
                    failure("cyclic macro expansion in conditional expression"_str, location));
            }
            seen.push(clone_tokens_counted(current, TokenCloneKind::Other));
            current = rstd::move(next);
        }

        auto value = evaluate_expression(current.as_slice());
        if (value.is_err()) return Err(rstd::move(value).unwrap_err());
        return Ok(*value != i64 {});
    }

    auto directive_message(const ScratchTokenVec& line, usize begin) -> String {
        auto result = String::make();
        for (auto index = begin; index < line.len(); ++index) {
            if (! result.is_empty()) result.push_ascii(' ');
            result.push_str(line[index].text.display().as_str());
        }
        return result;
    }

    auto embed_parameter_name(ref<str> value) -> ref<str> {
        if (value.len() >= usize(4) && value.starts_with("__"_str) && value.ends_with("__"_str)) {
            auto inner = value.get(usize(2), value.len() - usize(2));
            if (inner.is_some()) return *inner;
        }
        return value;
    }

    auto embed_parameter_tokens(slice<Token> line, usize& cursor, SourceLocation location)
        -> Result<Vec<Token>> {
        if (cursor >= line.len() || line[cursor].text != "("_str) {
            return Err(failure("#embed parameter requires parentheses"_str, location));
        }
        ++cursor;
        auto depth  = usize(1);
        auto result = Vec<Token>::make();
        while (cursor < line.len()) {
            if (line[cursor].text == "("_str) {
                ++depth;
            } else if (line[cursor].text == ")"_str) {
                --depth;
                if (depth == usize {}) {
                    ++cursor;
                    return Ok(rstd::move(result));
                }
            }
            result.push(clone_token(line[cursor]));
            ++cursor;
        }
        return Err(failure("unterminated #embed parameter"_str, location));
    }

    auto embed_count(slice<Token> tokens, ref<str> parameter, SourceLocation location)
        -> Result<usize> {
        if (tokens.is_empty()) {
            return Err(
                failure(rstd::format("#embed {} requires an expression", parameter), location));
        }
        auto value = evaluate_expression(tokens);
        if (value.is_err()) return Err(rstd::move(value).unwrap_err());
        if (value->negative()) {
            return Err(
                failure(rstd::format("#embed {} must be non-negative", parameter), location));
        }
        if (value->bits() > as_cast<u64>(usize::MAX))
            return Err(failure(rstd::format("#embed {} exceeds size range", parameter), location));
        return Ok(as_cast<usize>(value->bits()));
    }

    auto parse_embed(ScratchTokenVec line, SourceLocation location) -> Result<EmbedDirective> {
        auto disabled = disabled_macros();
        auto expanded = expand(rstd::move(line), disabled);
        if (expanded.is_err()) return Err(rstd::move(expanded).unwrap_err());
        auto tokens = rstd::move(expanded).unwrap();
        if (tokens.is_empty()) {
            return Err(failure("#embed requires a resource"_str, location));
        }
        auto result = EmbedDirective {};
        auto cursor = usize {};
        if (tokens[cursor].kind == TokenKind::StringLiteral) {
            auto name = string_contents(tokens[cursor], "#embed"_str);
            if (name.is_err()) return Err(rstd::move(name).unwrap_err());
            result.name = rstd::move(name).unwrap();
            ++cursor;
        } else if (tokens[cursor].text == "<"_str) {
            result.kind = EmbedKind::Angled;
            ++cursor;
            while (cursor < tokens.len() && tokens[cursor].text != ">"_str) {
                if (tokens[cursor].text.utf8().is_err())
                    return Err(
                        failure("resource name requires UTF-8 text"_str, tokens[cursor].expansion));
                result.name.push_str(tokens[cursor].text.utf8().unwrap());
                ++cursor;
            }
            if (cursor >= tokens.len()) {
                return Err(failure("#embed has an unterminated angled resource"_str, location));
            }
            ++cursor;
        } else {
            return Err(failure("#embed requires a quoted or angled resource"_str, location));
        }
        if (result.name.is_empty()) {
            return Err(failure("#embed resource name is empty"_str, location));
        }

        auto saw_limit    = false;
        auto saw_offset   = false;
        auto saw_prefix   = false;
        auto saw_suffix   = false;
        auto saw_if_empty = false;
        while (cursor < tokens.len()) {
            if (tokens[cursor].kind != TokenKind::Identifier) {
                return Err(failure("invalid #embed parameter"_str, tokens[cursor].expansion));
            }
            auto component          = embed_parameter_name(tokens[cursor].text.utf8().unwrap());
            auto name               = String::make(component);
            auto parameter_location = tokens[cursor].expansion;
            ++cursor;
            if (cursor + usize(1) < tokens.len() && tokens[cursor].text == "::"_str &&
                tokens[cursor + usize(1)].kind == TokenKind::Identifier) {
                name.push_str("::"_str);
                name.push_str(embed_parameter_name(tokens[cursor + usize(1)].text.utf8().unwrap()));
                cursor += usize(2);
            }
            auto value = embed_parameter_tokens(tokens.as_slice(), cursor, parameter_location);
            if (value.is_err()) return Err(rstd::move(value).unwrap_err());
            if (name.as_str() == "limit"_str) {
                if (saw_limit)
                    return Err(failure("duplicate #embed limit parameter"_str, parameter_location));
                auto count = embed_count(value->as_slice(), "limit"_str, parameter_location);
                if (count.is_err()) return Err(rstd::move(count).unwrap_err());
                saw_limit    = true;
                result.limit = Some(*count);
            } else if (name.as_str() == "clang::offset"_str) {
                if (saw_offset)
                    return Err(
                        failure("duplicate #embed offset parameter"_str, parameter_location));
                auto count = embed_count(value->as_slice(), "offset"_str, parameter_location);
                if (count.is_err()) return Err(rstd::move(count).unwrap_err());
                saw_offset    = true;
                result.offset = *count;
            } else if (name.as_str() == "prefix"_str) {
                if (saw_prefix)
                    return Err(
                        failure("duplicate #embed prefix parameter"_str, parameter_location));
                saw_prefix    = true;
                result.prefix = rstd::move(value).unwrap();
            } else if (name.as_str() == "suffix"_str) {
                if (saw_suffix)
                    return Err(
                        failure("duplicate #embed suffix parameter"_str, parameter_location));
                saw_suffix    = true;
                result.suffix = rstd::move(value).unwrap();
            } else if (name.as_str() == "if_empty"_str) {
                if (saw_if_empty) {
                    return Err(
                        failure("duplicate #embed if_empty parameter"_str, parameter_location));
                }
                saw_if_empty    = true;
                result.if_empty = rstd::move(value).unwrap();
            } else {
                return Err(failure(rstd::format("unsupported #embed parameter '{}'", name.as_str()),
                                   parameter_location));
            }
        }
        return Ok(rstd::move(result));
    }

    auto resolve_embed(const EmbedDirective& directive, SourceLocation location, bool probe)
        -> Result<Option<ResolvedEmbed>> {
        if (include_stack_.is_empty()) {
            return Err(failure("#embed has no current source"_str, location));
        }
        const auto& frame = include_stack_[include_stack_.len() - usize(1)];
        auto        resolved =
            as<EmbedResolver>(embed_resolver_)
                .resolve(EmbedRequest {
                    .name           = directive.name.clone(),
                    .kind           = directive.kind,
                    .including_path = rstd::path::PathBuf::from(sources_.path(frame.source)),
                    .location       = location,
                    .offset         = directive.offset,
                    .limit          = directive.limit,
                    .probe          = probe,
                });
        if (resolved.is_err()) return Err(rstd::move(resolved).unwrap_err());
        if (resolved->is_none()) return Ok(None());
        auto resource = rstd::move(resolved).unwrap().unwrap();
        if (resource.size > u64(usize::MAX.to_primitive())) {
            return Err(failure("embedded resource is too large for this host"_str, location));
        }
        auto size = usize(static_cast<size_t>(resource.size.to_primitive()));
        if (directive.offset > size) {
            return Err(failure("#embed offset exceeds the resource size"_str, location));
        }
        auto length = size - directive.offset;
        if (directive.limit.is_some() && *directive.limit < length) length = *directive.limit;
        return Ok(Some(ResolvedEmbed {
            .resource = rstd::move(resource),
            .length   = length,
        }));
    }

    auto record_embed(const EmbedDirective& directive, const ResolvedEmbed& resolved) -> void {
        embedded_inputs_.push(frontend::EmbeddedInput {
            .path   = resolved.resource.path.clone(),
            .size   = resolved.resource.size,
            .digest = resolved.resource.digest.clone(),
            .offset = directive.offset,
            .length = resolved.length,
        });
    }

    auto handle_embed(ScratchTokenVec line, SourceLocation location) -> Result<empty> {
        auto directive = parse_embed(rstd::move(line), location);
        if (directive.is_err()) return Err(rstd::move(directive).unwrap_err());
        auto resolved = resolve_embed(*directive, location, false);
        if (resolved.is_err()) return Err(rstd::move(resolved).unwrap_err());
        if (resolved->is_none()) {
            auto event = emit_name(EventKind::EmbedNotFound, directive->name.as_str(), location);
            if (event.is_err()) return Err(rstd::move(event).unwrap_err());
            return Err(failure(
                rstd::format("embedded resource '{}' was not found", directive->name.as_str()),
                location));
        }
        auto value = rstd::move(resolved).unwrap().unwrap();
        record_embed(*directive, value);
        auto event = emit(Event {
            .kind     = EventKind::EmbedResolved,
            .name     = directive->name.clone(),
            .path     = Some(value.resource.path.clone()),
            .location = location,
        });
        if (event.is_err()) return Err(rstd::move(event).unwrap_err());
        auto output = Vec<Token>::make();
        if (value.length == usize {}) {
            for (auto& token : directive->if_empty) output.push(rstd::move(token));
        } else {
            for (auto& token : directive->prefix) output.push(rstd::move(token));
            output.push(number_token(i64 {},
                                     Token {
                                         .kind      = TokenKind::PpNumber,
                                         .text      = "0"_Str,
                                         .spelling  = location,
                                         .expansion = location,
                                     }));
            for (auto& token : directive->suffix) output.push(rstd::move(token));
        }
        if (output.is_empty()) return Ok(empty {});
        ++raw_statistics_.consumer_batches;
        raw_statistics_.consumer_tokens += output.len().to_primitive();
        return as<PreprocessedTokenConsumer>(consumer_).consume(output.as_slice());
    }

    auto include_name(slice<Token> line, IncludeKind& kind, SourceLocation location)
        -> Result<String> {
        for (const auto& token : line) {
            if (token.text.utf8().is_err())
                return Err(failure("header name requires UTF-8 text"_str, token.expansion));
        }
        if (line.len() == usize(1) && line[usize {}].kind == TokenKind::StringLiteral) {
            auto text = line[usize {}].text.utf8().unwrap();
            if (text.len() < usize(2)) return Err(failure("invalid #include header"_str, location));
            auto inner = text.get(usize(1), text.len() - usize(1));
            if (inner.is_none()) return Err(failure("invalid #include header"_str, location));
            return Ok(String::make(*inner));
        }
        if (line.len() >= usize(2) && line[usize {}].text == "<"_str &&
            line[line.len() - usize(1)].text == ">"_str) {
            kind = kind == IncludeKind::NextQuoted ? IncludeKind::NextAngled : IncludeKind::Angled;
            auto name = String::make();
            for (auto index = usize(1); index + usize(1) < line.len(); ++index) {
                name.push_str(line[index].text.utf8().unwrap());
            }
            return Ok(rstd::move(name));
        }
        return Err(failure("#include requires a quoted or angled header"_str, location));
    }

    auto detected_include_guard(const ScanFileStorage& storage, SourceId source) -> Option<String> {
        auto reader = ScanDirectiveReader { storage, source };
        auto cursor = usize {};
        while (cursor < storage.tokens.len() &&
               storage.token(source, cursor).kind() == TokenKind::Newline) {
            ++cursor;
        }
        auto end  = logical_token_line_end(reader, cursor, storage.tokens.len());
        auto head = recognize_directive_head(reader, cursor, end, DirectiveMarkerPolicy::HashOnly);
        if (head.is_none() || head->kind != DirectiveKind::Ifndef ||
            head->name_index == usize::MAX) {
            return None();
        }
        auto name = storage.token(source, head->name_index);
        if (name.kind() != TokenKind::Identifier) return None();
        auto guard_text = name.text().utf8();
        if (guard_text.is_err()) return None();
        auto guard = String::make(*guard_text);
        cursor     = end;
        while (cursor < storage.tokens.len() &&
               storage.token(source, cursor).kind() == TokenKind::Newline) {
            ++cursor;
        }
        end  = logical_token_line_end(reader, cursor, storage.tokens.len());
        head = recognize_directive_head(reader, cursor, end, DirectiveMarkerPolicy::HashOnly);
        if (head.is_none() || head->kind != DirectiveKind::Define ||
            head->name_index == usize::MAX ||
            storage.token(source, head->name_index).text() != guard.as_str()) {
            return None();
        }
        auto last = storage.tokens.len();
        while (last > usize {} &&
               storage.token(source, last - usize(1)).kind() == TokenKind::Newline) {
            --last;
        }
        if (last < usize(2)) return None();
        auto line = last - usize(1);
        while (line > usize {} && ! storage.token(source, line).start_of_line()) --line;
        head = recognize_directive_head(reader, line, last, DirectiveMarkerPolicy::HashOnly);
        if (head.is_none() || head->kind != DirectiveKind::Endif) {
            return None();
        }
        return Some(rstd::move(guard));
    }

    auto handle_include(ScratchTokenVec line,
                        bool            next,
                        SourceLocation  location,
                        bool            import_once = false) -> Result<empty> {
        auto direct_header =
            line.len() == usize(1) && line[usize {}].kind == TokenKind::StringLiteral;
        direct_header =
            direct_header || (line.len() >= usize(2) && line[usize {}].text == "<"_str &&
                              line[line.len() - usize(1)].text == ">"_str);
        auto expanded = Result<ScratchTokenVec>(Ok(scratch_tokens()));
        if (! direct_header) {
            auto disabled = disabled_macros();
            expanded      = expand(rstd::move(line), disabled);
            if (expanded.is_err()) return Err(rstd::move(expanded).unwrap_err());
        } else {
            expanded = Ok(rstd::move(line));
        }
        auto kind = next ? IncludeKind::NextQuoted : IncludeKind::Quoted;
        auto name = include_name(expanded->as_slice(), kind, location);
        if (name.is_err()) return Err(rstd::move(name).unwrap_err());
        const auto& frame = include_stack_[include_stack_.len() - usize(1)];
        auto        resolved =
            as<IncludeResolver>(include_resolver_)
                .resolve(IncludeRequest {
                    .name                  = name->clone(),
                    .kind                  = kind,
                    .including_path        = rstd::path::PathBuf::from(sources_.path(frame.source)),
                    .previous_search_index = frame.search_index,
                    .location              = location,
                    .contexts              = include_contexts(),
                });
        ++raw_statistics_.include_attempts;
        if (resolved.is_err()) return Err(rstd::move(resolved).unwrap_err());
        if (resolved->is_none()) {
            auto event = emit_name(EventKind::IncludeNotFound, name->as_str(), location);
            if (event.is_err()) return Err(rstd::move(event).unwrap_err());
            return Err(
                failure(rstd::format("header '{}' was not found", name->as_str()), location));
        }
        ++raw_statistics_.include_hits;
        auto value = rstd::move(resolved).unwrap().unwrap();
        auto event = emit(Event {
            .kind     = EventKind::IncludeResolved,
            .name     = rstd::move(name).unwrap(),
            .path     = Some(value.path.clone()),
            .location = location,
        });
        if (event.is_err()) return Err(rstd::move(event).unwrap_err());
        return process_file(
            value.path.as_path(), Some(value.search_index), import_once, value.system);
    }

    auto handle_conditional(DirectiveKind          directive,
                            const ScratchTokenVec& rest,
                            SourceLocation         location,
                            ScratchConditionalVec& conditions) -> Result<bool> {
        if (directive == DirectiveKind::If || directive == DirectiveKind::Ifdef ||
            directive == DirectiveKind::Ifndef) {
            auto parent = active(conditions);
            auto value  = false;
            if (parent) {
                if (directive == DirectiveKind::If) {
                    auto evaluated = condition_value(rest);
                    if (evaluated.is_err()) return Err(rstd::move(evaluated).unwrap_err());
                    value = *evaluated;
                } else {
                    if (rest.len() != usize(1) || rest[usize {}].kind != TokenKind::Identifier) {
                        return Err(
                            failure("conditional directive requires one identifier"_str, location));
                    }
                    const auto& identifier = rest[usize {}].text;
                    if (identifier.utf8().is_err())
                        return Err(
                            failure("invalid UTF-8 identifier"_str, rest[usize {}].expansion));
                    auto contains =
                        contains_macro(identifier.utf8().unwrap(), rest[usize {}].expansion);
                    if (contains.is_err()) return Err(rstd::move(contains).unwrap_err());
                    value = *contains || DynamicBuiltinSet::contains(identifier.comparable_hash(),
                                                                     identifier.utf8().unwrap());
                    if (directive == DirectiveKind::Ifndef) value = ! value;
                }
            }
            conditions.push(ConditionalFrame {
                .parent_active = parent,
                .branch_taken  = parent && value,
                .active        = parent && value,
                .location      = location,
            });
            auto event =
                emit_name(EventKind::Conditional, value ? "true"_str : "false"_str, location);
            if (event.is_err()) return Err(rstd::move(event).unwrap_err());
            return Ok(true);
        }
        if (directive == DirectiveKind::Elif || directive == DirectiveKind::Elifdef ||
            directive == DirectiveKind::Elifndef) {
            if (conditions.is_empty()) return Err(failure("#elif without #if"_str, location));
            auto& frame = conditions[conditions.len() - usize(1)];
            if (frame.saw_else) return Err(failure("#elif after #else"_str, location));
            auto value = false;
            if (frame.parent_active && ! frame.branch_taken) {
                if (directive == DirectiveKind::Elif) {
                    auto evaluated = condition_value(rest);
                    if (evaluated.is_err()) return Err(rstd::move(evaluated).unwrap_err());
                    value = *evaluated;
                } else {
                    if (rest.len() != usize(1) || rest[usize {}].kind != TokenKind::Identifier) {
                        return Err(
                            failure("conditional directive requires one identifier"_str, location));
                    }
                    const auto& identifier = rest[usize {}].text;
                    if (identifier.utf8().is_err())
                        return Err(
                            failure("invalid UTF-8 identifier"_str, rest[usize {}].expansion));
                    auto contains =
                        contains_macro(identifier.utf8().unwrap(), rest[usize {}].expansion);
                    if (contains.is_err()) return Err(rstd::move(contains).unwrap_err());
                    value = *contains || DynamicBuiltinSet::contains(identifier.comparable_hash(),
                                                                     identifier.utf8().unwrap());
                    if (directive == DirectiveKind::Elifndef) value = ! value;
                }
            }
            frame.active       = frame.parent_active && ! frame.branch_taken && value;
            frame.branch_taken = frame.branch_taken || frame.active;
            return Ok(true);
        }
        if (directive == DirectiveKind::Else) {
            if (conditions.is_empty()) return Err(failure("#else without #if"_str, location));
            auto& frame = conditions[conditions.len() - usize(1)];
            if (frame.saw_else) return Err(failure("duplicate #else"_str, location));
            frame.saw_else     = true;
            frame.active       = frame.parent_active && ! frame.branch_taken;
            frame.branch_taken = true;
            return Ok(true);
        }
        if (directive == DirectiveKind::Endif) {
            if (conditions.is_empty()) return Err(failure("#endif without #if"_str, location));
            (void)conditions.pop();
            return Ok(true);
        }
        return Ok(false);
    }

    auto flush_normal(ScratchTokenVec& normal) -> Result<empty> {
        if (normal.is_empty()) return Ok(empty {});
        for (const auto& token : normal) {
            if (token.kind == TokenKind::Identifier && token.text.utf8().is_err())
                return Err(failure("invalid UTF-8 identifier"_str, token.expansion));
        }
        auto module_names = validate_module_name_macros(normal);
        if (module_names.is_err()) return Err(rstd::move(module_names).unwrap_err());
        auto disabled = disabled_macros();
        auto expanded = expand(rstd::move(normal), disabled);
        normal        = scratch_tokens();
        if (expanded.is_err()) return Err(rstd::move(expanded).unwrap_err());
        ++raw_statistics_.consumer_batches;
        raw_statistics_.consumer_tokens += expanded->len().to_primitive();
        return as<PreprocessedTokenConsumer>(consumer_).consume(expanded->as_slice());
    }

    auto validate_module_name_macros(const ScratchTokenVec& tokens) -> Result<empty> {
        for (auto index = usize {}; index < tokens.len(); ++index) {
            if (! tokens[index].start_of_line || tokens[index].kind != TokenKind::Identifier) {
                continue;
            }
            auto cursor = index;
            if (tokens[cursor].text == "export"_str) {
                ++cursor;
                while (cursor < tokens.len() && tokens[cursor].kind == TokenKind::Newline) ++cursor;
            }
            if (cursor >= tokens.len() ||
                (tokens[cursor].text != "module"_str && tokens[cursor].text != "import"_str)) {
                continue;
            }
            ++cursor;
            while (cursor < tokens.len() && tokens[cursor].kind == TokenKind::Newline) ++cursor;
            if (cursor >= tokens.len() || tokens[cursor].text == ";"_str ||
                tokens[cursor].text == "<"_str || tokens[cursor].kind == TokenKind::StringLiteral ||
                tokens[cursor].kind == TokenKind::HeaderName) {
                continue;
            }
            if (tokens[cursor].text == ":"_str) ++cursor;
            while (cursor < tokens.len()) {
                while (cursor < tokens.len() && tokens[cursor].kind == TokenKind::Newline) ++cursor;
                if (cursor >= tokens.len() || tokens[cursor].kind != TokenKind::Identifier) break;
                auto macro =
                    lookup_macro(tokens[cursor].text.utf8().unwrap(), tokens[cursor].expansion);
                if (macro.is_err()) return Err(rstd::move(macro).unwrap_err());
                if (macro->is_some() && (***macro).parameters.is_none()) {
                    return Err(failure(
                        rstd::format(
                            "module name identifier '{}' is defined as an object-like macro",
                            tokens[cursor].text.utf8().unwrap()),
                        tokens[cursor].expansion));
                }
                ++cursor;
                while (cursor < tokens.len() && tokens[cursor].kind == TokenKind::Newline) ++cursor;
                if (cursor >= tokens.len() ||
                    (tokens[cursor].text != "."_str && tokens[cursor].text != ":"_str)) {
                    break;
                }
                ++cursor;
            }
        }
        return Ok(empty {});
    }

    auto collect_comments_through(const ScanFileStorage& storage,
                                  usize&                 cursor,
                                  usize                  offset,
                                  SourceId               source,
                                  bool                   enabled) -> void {
        while (cursor < storage.comments.len()) {
            auto comment = storage.comment(source, cursor);
            if (comment.begin.offset > offset) break;
            if (enabled) {
                ++raw_statistics_.active_comments;
                if (request_.retain_active_comments) active_comments_.push(rstd::move(comment));
            }
            ++cursor;
        }
    }

    auto include_contexts() const -> Vec<IncludeContext> {
        auto contexts = Vec<IncludeContext>::with_capacity(include_stack_.len());
        for (auto index = include_stack_.len(); index > usize {}; --index) {
            const auto& frame = include_stack_[index - usize(1)];
            contexts.push(IncludeContext {
                .path   = rstd::path::PathBuf::from(sources_.path(frame.source)),
                .system = frame.system,
            });
        }
        return contexts;
    }

    auto process_file(ref<rstd::path::Path> path,
                      Option<usize>         search_index,
                      bool                  import_once = false,
                      bool                  system      = false) -> Result<empty> {
        if (include_stack_.len() >= request_.maximum_include_depth) {
            return Err(Error::make(rstd::format("maximum include depth exceeded at '{}'", path)));
        }
        auto path_value = path.to_str();
        if (path_value.is_some() && once_files_.contains_key(*path_value)) {
            return Ok(empty {});
        }
        if (path_value.is_some() && import_once) {
            once_files_.insert(String::make(*path_value), empty {});
            if (entered_files_.contains_key(*path_value)) return Ok(empty {});
        }
        if (path_value.is_some()) {
            auto guard = include_guards_.get(*path_value);
            if (guard.is_some()) {
                auto defined = contains_macro((**guard).as_str(), SourceLocation {});
                if (defined.is_err()) return Err(rstd::move(defined).unwrap_err());
                if (*defined) return Ok(empty {});
            }
        }
        auto main_file = include_stack_.is_empty();
        auto loaded =
            as<SourceProvider>(source_provider_)
                .load(path, main_file ? SourceLoadRole::Primary : SourceLoadRole::Include);
        if (loaded.is_err()) return Err(rstd::move(loaded).unwrap_err());
        if (path_value.is_some()) entered_files_.insert(String::make(*path_value), empty {});
        input_bytes_ += (*loaded)->snapshot->contents.len();
        ++raw_statistics_.files;
        raw_statistics_.source_tokens += (*loaded)->tokens.len().to_primitive();
        raw_statistics_.source_comments += (*loaded)->comments.len().to_primitive();
        auto snapshot = (*loaded)->snapshot.clone();
        if (request_.collect_source_snapshots) {
            source_snapshots_.push(frontend::SourceSnapshotObservation {
                .snapshot       = snapshot.clone(),
                .requested_path = path != snapshot->path.as_path()
                                      ? Some(rstd::path::PathBuf::from(path))
                                      : None<rstd::path::PathBuf>(),
            });
        }
        auto source = sources_.add(rstd::move(snapshot));
        if (main_file) main_source_ = source;
        if (system) system_sources_.push(SourceId(source));
        if (path_value.is_some()) {
            auto guard = detected_include_guard(**loaded, source);
            if (guard.is_some()) {
                include_guards_.insert(String::make(*path_value), rstd::move(guard).unwrap());
            }
        }
        include_stack_.push(
            IncludeFrame { .source = source, .search_index = search_index, .system = system });
        auto entered = emit(Event {
            .kind     = EventKind::EnterFile,
            .path     = Some(rstd::path::PathBuf::from(sources_.path(source))),
            .location = SourceLocation { .source = source },
        });
        if (entered.is_err()) return Err(rstd::move(entered).unwrap_err());

        auto normal         = scratch_tokens();
        auto conditions     = ScratchConditionalVec::new_in(scratch_allocator_);
        auto comment_cursor = usize {};
        auto reader         = ScanDirectiveReader { **loaded, source };
        for (auto cursor = usize {}; cursor < (*loaded)->tokens.len();) {
            auto end = logical_token_line_end(reader, cursor, (*loaded)->tokens.len());
            auto directive =
                recognize_directive_head(reader, cursor, end, DirectiveMarkerPolicy::HashOnly);
            auto line_end = end < (*loaded)->tokens.len() ? (*loaded)->token(source, end).offset()
                                                          : (*loaded)->snapshot->contents.len();
            collect_comments_through(**loaded,
                                     comment_cursor,
                                     line_end,
                                     source,
                                     directive.is_none() && active(conditions));
            if (directive.is_none()) {
                if (active(conditions)) {
                    for (auto index = cursor; index < end; ++index)
                        normal.push(materialize_source_token(**loaded, source, index));
                    if (end < (*loaded)->tokens.len()) {
                        normal.push(materialize_source_token(**loaded, source, end));
                    }
                }
                cursor = end < (*loaded)->tokens.len() ? end + usize(1) : end;
                continue;
            }

            ++raw_statistics_.directives;

            auto flushed = flush_normal(normal);
            if (flushed.is_err()) return Err(rstd::move(flushed).unwrap_err());
            if (directive->kind == DirectiveKind::Empty) {
                cursor = end < (*loaded)->tokens.len() ? end + usize(1) : end;
                continue;
            }
            auto line = scratch_tokens(end - directive->keyword_index);
            for (auto index = directive->keyword_index; index < end; ++index) {
                line.push(materialize_source_token(**loaded, source, index));
            }
            if (directive->kind == DirectiveKind::InvalidKeyword) {
                return Err(
                    failure("invalid preprocessing directive"_str, line[usize {}].expansion));
            }
            if (directive->kind == DirectiveKind::InvalidUtf8)
                return Err(failure("invalid UTF-8 directive"_str, line[usize {}].expansion));
            auto kind     = directive->kind;
            auto location = line[usize {}].expansion;
            auto rest =
                move_range(line, directive->arguments_begin - directive->keyword_index, line.len());
            auto conditional = handle_conditional(kind, rest, location, conditions);
            if (conditional.is_err()) return Err(rstd::move(conditional).unwrap_err());
            if (*conditional) {
                ++raw_statistics_.conditionals;
                cursor = end < (*loaded)->tokens.len() ? end + usize(1) : end;
                continue;
            }
            if (! active(conditions)) {
                cursor = end < (*loaded)->tokens.len() ? end + usize(1) : end;
                continue;
            }

            for (const auto& token : rest) {
                if (kind != DirectiveKind::Error && kind != DirectiveKind::Warning &&
                    token.kind == TokenKind::Identifier && token.text.utf8().is_err())
                    return Err(failure("invalid UTF-8 identifier"_str, token.expansion));
            }
            if (kind == DirectiveKind::Define) {
                auto result = define_macro(rest, true);
                if (result.is_err()) return Err(rstd::move(result).unwrap_err());
            } else if (kind == DirectiveKind::Undef) {
                if (rest.len() != usize(1) || rest[usize {}].kind != TokenKind::Identifier) {
                    return Err(failure("#undef requires one identifier"_str, location));
                }
                auto external = prepare_external_macro(rest[usize {}].text.utf8().unwrap(),
                                                       rest[usize {}].expansion);
                if (external.is_err()) return Err(rstd::move(external).unwrap_err());
                auto removed = macros_.undefine(rest[usize {}].text.utf8().unwrap());
                (void)removed;
                auto event = emit_name(
                    EventKind::MacroUndefined, rest[usize {}].text.utf8().unwrap(), location);
                if (event.is_err()) return Err(rstd::move(event).unwrap_err());
            } else if (kind == DirectiveKind::Include || kind == DirectiveKind::IncludeNext ||
                       kind == DirectiveKind::Import) {
                auto included = handle_include(rstd::move(rest),
                                               kind == DirectiveKind::IncludeNext,
                                               location,
                                               kind == DirectiveKind::Import);
                if (included.is_err()) return Err(rstd::move(included).unwrap_err());
            } else if (kind == DirectiveKind::Embed) {
                auto embedded = handle_embed(rstd::move(rest), location);
                if (embedded.is_err()) return Err(rstd::move(embedded).unwrap_err());
            } else if (kind == DirectiveKind::Pragma) {
                auto handled = handle_pragma(rstd::move(rest), location);
                if (handled.is_err()) return Err(rstd::move(handled).unwrap_err());
            } else if (kind == DirectiveKind::Error) {
                return Err(
                    failure(rstd::format("#error {}", directive_message(rest, usize {}).as_str()),
                            location));
            } else if (kind == DirectiveKind::Warning) {
                auto event = emit_name(
                    EventKind::Diagnostic, directive_message(rest, usize {}).as_str(), location);
                if (event.is_err()) return Err(rstd::move(event).unwrap_err());
            } else if (kind == DirectiveKind::Line) {
                auto disabled = disabled_macros();
                auto expanded = expand(rstd::move(rest), disabled);
                if (expanded.is_err()) return Err(rstd::move(expanded).unwrap_err());
                if (expanded->is_empty() || (*expanded)[usize {}].kind != TokenKind::PpNumber) {
                    return Err(failure("#line requires a line number"_str, location));
                }
                auto number = scratch_tokens();
                number.push(clone_token((*expanded)[usize {}]));
                auto value = evaluate_expression(number.as_slice());
                if (value.is_err() || *value <= i64 {}) {
                    return Err(failure("#line requires a positive line number"_str, location));
                }
                auto presumed = Option<rstd::path::PathBuf> {};
                if (expanded->len() > usize(1)) {
                    if ((*expanded)[usize(1)].kind != TokenKind::StringLiteral) {
                        return Err(
                            failure("#line file name must be a string literal"_str, location));
                    }
                    auto decoded = (*expanded)[usize(1)].text.utf8();
                    if (decoded.is_err())
                        return Err(failure("#line file name requires UTF-8 text"_str, location));
                    auto text = *decoded;
                    if (text.len() < usize(2)) {
                        return Err(failure("invalid #line file name"_str, location));
                    }
                    auto inner = text.get(usize(1), text.len() - usize(1));
                    if (inner.is_none()) {
                        return Err(failure("invalid #line file name"_str, location));
                    }
                    presumed = Some(rstd::path::PathBuf::from(*inner));
                } else {
                    auto mapping_cursor = line_mappings_.len();
                    while (mapping_cursor > usize {}) {
                        --mapping_cursor;
                        const auto& mapping = line_mappings_[mapping_cursor];
                        if (mapping.source == source && mapping.path.is_some()) {
                            presumed = Some(rstd::path::PathBuf::from(mapping.path->as_path()));
                            break;
                        }
                    }
                }
                auto physical  = end < (*loaded)->tokens.len()
                                     ? (*loaded)->token(source, end).location().line + usize(1)
                                     : (*loaded)->token(source, cursor).location().line + usize(1);
                auto requested = as_cast<usize>(value->bits());
                auto next      = end < (*loaded)->tokens.len() ? end + usize(1) : end;
                auto begin_offset = next < (*loaded)->tokens.len()
                                        ? (*loaded)->token(source, next).offset()
                                        : (*loaded)->snapshot->contents.len();
                line_mappings_.push(PresumedLineMapping {
                    .source        = source,
                    .begin_offset  = begin_offset,
                    .physical_line = physical,
                    .presumed_line = requested,
                    .path          = rstd::move(presumed),
                });
            } else {
                return Err(failure(rstd::format("unsupported preprocessing directive '#{}'",
                                                line[usize {}].text.utf8().unwrap()),
                                   location));
            }
            cursor = end < (*loaded)->tokens.len() ? end + usize(1) : end;
        }
        collect_comments_through(**loaded,
                                 comment_cursor,
                                 (*loaded)->snapshot->contents.len(),
                                 source,
                                 active(conditions));
        auto flushed = flush_normal(normal);
        if (flushed.is_err()) return Err(rstd::move(flushed).unwrap_err());
        if (! conditions.is_empty()) {
            return Err(failure("unterminated conditional directive"_str,
                               conditions[conditions.len() - usize(1)].location));
        }
        auto exited = emit(Event {
            .kind     = EventKind::ExitFile,
            .path     = Some(rstd::path::PathBuf::from(sources_.path(source))),
            .location = SourceLocation { .source = source },
        });
        if (exited.is_err()) return Err(rstd::move(exited).unwrap_err());
        (void)include_stack_.pop();
        return Ok(empty {});
    }

    PreprocessRequest                           request_;
    FrontendScratchAllocator                    scratch_allocator_;
    Sources&                                    source_provider_;
    Includes&                                   include_resolver_;
    Embeds&                                     embed_resolver_;
    Builtins&                                   builtin_provider_;
    Externals&                                  external_macro_provider_;
    Identifiers&                                identifier_matcher_;
    Pragmas&                                    pragma_handler_;
    Events&                                     event_sink_;
    Consumer&                                   consumer_;
    Observer&                                   observer_;
    SourceManager                               sources_;
    MacroTable                                  macros_;
    rstd::collections::BTreeMap<String, empty>  resolved_external_macros_;
    Vec<frontend::ExternalMacroMaterialization> external_macros_;
    Vec<frontend::EmbeddedInput>                embedded_inputs_;
    Vec<frontend::SourceSnapshotObservation>    source_snapshots_;
    frontend::AttributeScopeUsage               attribute_scopes_ { .complete = true };
    Vec<SourceId>                               system_sources_;
    Vec<IncludeFrame>                           include_stack_;
    Vec<PresumedLineMapping>                    line_mappings_;
    Vec<CommentTrivia>                          active_comments_;
    rstd::collections::BTreeMap<String, empty>  once_files_;
    rstd::collections::BTreeMap<String, empty>  entered_files_;
    rstd::collections::BTreeMap<String, String> include_guards_;
    rstd::collections::BTreeMap<String, Vec<Option<MacroDefinitionHandle>>> macro_stacks_;
    usize                                                                   counter_ {};
    usize                                                                   input_bytes_ {};
    SourceId                                                                main_source_ {};
    String                                                                  builtin_identity_;
    RawStatistics                                                           raw_statistics_;
};

class CollectPreprocessedTokens {
public:
    auto consume(slice<Token> tokens) -> Result<empty> {
        for (const auto& token : tokens) tokens_.push(token.clone());
        return Ok(empty {});
    }

    auto take() -> Vec<Token> { return rstd::move(tokens_); }

private:
    Vec<Token> tokens_;
};

template<typename Sources,
         typename Includes,
         typename Embeds,
         typename Builtins,
         typename Externals,
         typename Identifiers,
         typename Pragmas,
         typename Events,
         typename Consumer,
         typename Observer>
    requires Impled<Identifiers, TokenMatcher>
auto preprocess_with_embeds_to(PreprocessRequest request,
                               Sources&          sources,
                               Includes&         includes,
                               Embeds&           embeds,
                               Builtins&         builtins,
                               Externals&        externals,
                               Identifiers&      identifiers,
                               Pragmas&          pragmas,
                               Events&           events,
                               Consumer&         consumer,
                               Observer&         observer) -> Result<PreprocessedTranslationUnit> {
    auto scratch_statistics = FrontendScratchStatistics {};
    auto result             = [&]() {
        auto scratch       = FrontendScratchDomain::make();
        auto result        = PreprocessorSession<Sources,
                                                 Includes,
                                                 Embeds,
                                                 Builtins,
                                                 Externals,
                                                 Identifiers,
                                                 Pragmas,
                                                 Events,
                                                 Consumer,
                                                 Observer>(rstd::move(request),
                                                           scratch.allocator(),
                                                           sources,
                                                           includes,
                                                           embeds,
                                                           builtins,
                                                           externals,
                                                           identifiers,
                                                           pragmas,
                                                           events,
                                                           consumer,
                                                           observer)
                                 .run();
        scratch_statistics = scratch.statistics();
        return result;
    }();
    if (result.is_ok()) {
        result->statistics.scratch_live_bytes          = scratch_statistics.live_bytes;
        result->statistics.scratch_live_bytes_peak     = scratch_statistics.live_bytes_peak;
        result->statistics.scratch_reserved_bytes      = scratch_statistics.reserved_bytes;
        result->statistics.scratch_free_bytes          = scratch_statistics.free_bytes;
        result->statistics.scratch_reused_bytes        = scratch_statistics.reused_bytes;
        result->statistics.scratch_ordinary_blocks     = scratch_statistics.ordinary_blocks;
        result->statistics.scratch_large_blocks        = scratch_statistics.large_blocks;
        result->statistics.scratch_allocations         = scratch_statistics.allocations;
        result->statistics.scratch_reuses              = scratch_statistics.reuses;
        result->statistics.scratch_layout_classes      = scratch_statistics.layout_classes;
        result->statistics.scratch_layout_classes_peak = scratch_statistics.layout_classes;
        result->statistics.scratch_recycled_capacity   = scratch_statistics.recycled_capacity;
        result->statistics.scratch_metadata_used_bytes = scratch_statistics.metadata_used_bytes;
        result->statistics.scratch_metadata_reserved_bytes =
            scratch_statistics.metadata_reserved_bytes;
        result->statistics.scratch_metadata_blocks   = scratch_statistics.metadata_blocks;
        result->statistics.scratch_mapped_bytes_peak = scratch_statistics.mapped_bytes_peak;
        result->statistics.scratch_mappings_peak     = scratch_statistics.mappings_peak;
        result->statistics.scratch_releases          = usize(1);
        as<PreprocessorObserver>(observer).record(result->statistics);
    }
    return result;
}

template<typename Sources,
         typename Includes,
         typename Builtins,
         typename Externals,
         typename Identifiers,
         typename Pragmas,
         typename Events,
         typename Consumer,
         typename Observer>
    requires Impled<Identifiers, TokenMatcher>
auto preprocess_to(PreprocessRequest request,
                   Sources&          sources,
                   Includes&         includes,
                   Builtins&         builtins,
                   Externals&        externals,
                   Identifiers&      identifiers,
                   Pragmas&          pragmas,
                   Events&           events,
                   Consumer&         consumer,
                   Observer&         observer) -> Result<PreprocessedTranslationUnit> {
    auto embeds = UnsupportedEmbedResolver {};
    return preprocess_with_embeds_to(rstd::move(request),
                                     sources,
                                     includes,
                                     embeds,
                                     builtins,
                                     externals,
                                     identifiers,
                                     pragmas,
                                     events,
                                     consumer,
                                     observer);
}

template<typename Sources,
         typename Includes,
         typename Builtins,
         typename Externals,
         typename Identifiers,
         typename Pragmas,
         typename Events,
         typename Consumer>
    requires Impled<Identifiers, TokenMatcher>
auto preprocess_to(PreprocessRequest request,
                   Sources&          sources,
                   Includes&         includes,
                   Builtins&         builtins,
                   Externals&        externals,
                   Identifiers&      identifiers,
                   Pragmas&          pragmas,
                   Events&           events,
                   Consumer&         consumer) -> Result<PreprocessedTranslationUnit> {
    auto observer = IgnorePreprocessorObserver {};
    return preprocess_to(rstd::move(request),
                         sources,
                         includes,
                         builtins,
                         externals,
                         identifiers,
                         pragmas,
                         events,
                         consumer,
                         observer);
}

template<typename Sources,
         typename Includes,
         typename Builtins,
         typename Identifiers,
         typename Pragmas,
         typename Events,
         typename Consumer,
         typename Observer>
    requires Impled<Identifiers, TokenMatcher>
auto preprocess_to(PreprocessRequest request,
                   Sources&          sources,
                   Includes&         includes,
                   Builtins&         builtins,
                   Identifiers&      identifiers,
                   Pragmas&          pragmas,
                   Events&           events,
                   Consumer&         consumer,
                   Observer&         observer) -> Result<PreprocessedTranslationUnit> {
    auto externals = EmptyExternalMacroProvider {};
    return preprocess_to(rstd::move(request),
                         sources,
                         includes,
                         builtins,
                         externals,
                         identifiers,
                         pragmas,
                         events,
                         consumer,
                         observer);
}

template<typename Sources,
         typename Includes,
         typename Builtins,
         typename Identifiers,
         typename Pragmas,
         typename Events,
         typename Consumer>
    requires Impled<Identifiers, TokenMatcher>
auto preprocess_to(PreprocessRequest request,
                   Sources&          sources,
                   Includes&         includes,
                   Builtins&         builtins,
                   Identifiers&      identifiers,
                   Pragmas&          pragmas,
                   Events&           events,
                   Consumer&         consumer) -> Result<PreprocessedTranslationUnit> {
    auto externals = EmptyExternalMacroProvider {};
    auto observer  = IgnorePreprocessorObserver {};
    return preprocess_to(rstd::move(request),
                         sources,
                         includes,
                         builtins,
                         externals,
                         identifiers,
                         pragmas,
                         events,
                         consumer,
                         observer);
}

template<typename Sources,
         typename Includes,
         typename Builtins,
         typename Externals,
         typename Identifiers,
         typename Pragmas,
         typename Events>
    requires Impled<Identifiers, TokenMatcher>
auto preprocess(PreprocessRequest request,
                Sources&          sources,
                Includes&         includes,
                Builtins&         builtins,
                Externals&        externals,
                Identifiers&      identifiers,
                Pragmas&          pragmas,
                Events&           events) -> Result<PreprocessedTranslationUnit> {
    auto consumer = CollectPreprocessedTokens {};
    auto result   = preprocess_to(rstd::move(request),
                                  sources,
                                  includes,
                                  builtins,
                                  externals,
                                  identifiers,
                                  pragmas,
                                  events,
                                  consumer);
    if (result.is_err()) return Err(rstd::move(result).unwrap_err());
    result->tokens = consumer.take();
    return result;
}

template<typename Sources,
         typename Includes,
         typename Builtins,
         typename Identifiers,
         typename Pragmas,
         typename Events>
    requires Impled<Identifiers, TokenMatcher>
auto preprocess(PreprocessRequest request,
                Sources&          sources,
                Includes&         includes,
                Builtins&         builtins,
                Identifiers&      identifiers,
                Pragmas&          pragmas,
                Events&           events) -> Result<PreprocessedTranslationUnit> {
    auto externals = EmptyExternalMacroProvider {};
    return preprocess(
        rstd::move(request), sources, includes, builtins, externals, identifiers, pragmas, events);
}

} // namespace lito::frontend::preprocessor
