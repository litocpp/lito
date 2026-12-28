#include <rstd/test/gtest.hpp>

import rstd;
import rstd.test;
import lito.frontend;

using namespace rstd::prelude;
using namespace rstd::literals;
using namespace lito::frontend::preprocessor;

template<typename T>
using PpResult = lito::frontend::preprocessor::Result<T>;

class MemorySources {
public:
    auto add(ref<str> path, ref<str> contents) -> void {
        add_bytes(path, Vec<u8>::from(contents.as_bytes()));
    }

    auto add_bytes(ref<str> path, Vec<u8> contents) -> void {
        files_.insert(String::make(path), rstd::move(contents));
    }
    auto contains(ref<str> path) const -> bool { return files_.contains_key(path); }

    auto load(ref<rstd::path::Path> path, SourceLoadRole role) -> PpResult<SharedScanFileStorage> {
        if (role == SourceLoadRole::Primary) {
            ++primary_loads;
        } else {
            ++include_loads;
        }
        auto text = path.to_str();
        if (text.is_none()) {
            return Err(
                lito::frontend::preprocessor::Error::make("memory source path is not UTF-8"_str));
        }
        auto contents = files_.get(*text);
        if (contents.is_none()) {
            return Err(lito::frontend::preprocessor::Error::make("memory source is missing"_str));
        }
        auto snapshot = make_source_snapshot(rstd::path::PathBuf::from(path),
                                             lito::frontend::lexical::SourceText::from_bytes(
                                                 Vec<u8>::from((**contents).as_slice())));
        auto source   = SourceFile { .snapshot = snapshot.clone() };
        auto lexed    = lex_scan_file(source);
        if (lexed.is_err()) return Err(rstd::move(lexed).unwrap_err());
        return Ok(rstd::sync::Arc<ScanFileStorage>::make(rstd::move(lexed).unwrap()));
    }

    usize primary_loads {};
    usize include_loads {};

private:
    rstd::collections::BTreeMap<String, Vec<u8>> files_;
};

class MemoryIncludes {
public:
    explicit MemoryIncludes(const MemorySources& sources, bool system = false)
        : sources_(sources), system_(system) {}

    auto resolve(const IncludeRequest& request) -> PpResult<Option<IncludeResolution>> {
        if (request.kind == IncludeKind::NextQuoted || request.kind == IncludeKind::NextAngled) {
            ++next_queries;
        }
        auto path = rstd::path::PathBuf::from("/"_str).join(
            rstd::path::PathBuf::from(request.name.as_str()).as_path());
        auto text = path.as_path().to_str();
        if (text.is_none() || ! sources_.contains(*text)) {
            return Ok(None());
        }
        return Ok(Some(IncludeResolution { .path = rstd::move(path), .system = system_ }));
    }

    usize next_queries {};

private:
    const MemorySources& sources_;
    bool                 system_ {};
};

class TestBuiltins {
public:
    auto predefined_macros() -> PpResult<Vec<PredefinedMacroOperation>> {
        return Ok(Vec<PredefinedMacroOperation>::make());
    }

    auto evaluate(const BuiltinQueryKey& query) -> PpResult<i64> {
        ++query_count;
        if (query.is<HasBuiltinQuery>() && query.argument.as_str() == "__builtin_assume"_str) {
            ++typed_queries;
        }
        if (query.is<IsTargetOsQuery>()) {
            ++target_queries;
            last_target_argument = Some(query.argument.clone());
        }
        return Ok(i64(1));
    }

    auto text(BuiltinTextKind kind) -> PpResult<String> {
        ++text_queries;
        return Ok(String::make(kind == BuiltinTextKind::Date ? "Aug  1 2026"_str : "00:00:00"_str));
    }

    auto file_path(ref<str>) -> Option<String> { return None(); }

    usize          text_queries {};
    usize          query_count {};
    usize          typed_queries {};
    usize          target_queries {};
    Option<String> last_target_argument;
};

auto external_object_macro(ref<str> name, TokenKind kind, ref<str> replacement)
    -> SharedMacroDefinition {
    auto token  = Token {};
    token.kind  = kind;
    token.text  = String::make(replacement);
    auto tokens = Vec<Token>::make();
    tokens.push(rstd::move(token));
    auto macro = MacroDefinition {};
    macro.set_name(String::make(name));
    macro.set_replacement(rstd::move(tokens));
    return share_macro_definition(rstd::move(macro));
}

class TestExternalMacros {
public:
    auto resolve(ref<str> name, SourceLocation location) const
        -> PpResult<Option<ExternalMacroResolution>> {
        if (name == "LITO_PKG_VERSION"_str) {
            ++version_queries;
            return Ok(Some(ExternalMacroResolution {
                .dependency_key      = "package.version"_Str,
                .value_identity      = "1.2.3"_Str,
                .state               = lito::frontend::ExternalMacroState::Defined,
                .compiler_definition = Some("LITO_PKG_VERSION=\"1.2.3\""_Str),
                .definition =
                    Some(external_object_macro(name, TokenKind::StringLiteral, "\"1.2.3\""_str)),
            }));
        }
        if (name == "LITO_FEAT_ON"_str) {
            ++enabled_queries;
            return Ok(Some(ExternalMacroResolution {
                .dependency_key      = "package.feature:on"_Str,
                .value_identity      = "on"_Str,
                .state               = lito::frontend::ExternalMacroState::Defined,
                .compiler_definition = Some("LITO_FEAT_ON=1"_Str),
                .definition = Some(external_object_macro(name, TokenKind::PpNumber, "1"_str)),
            }));
        }
        if (name == "LITO_FEAT_OFF"_str) {
            ++disabled_queries;
            return Ok(Some(ExternalMacroResolution {
                .dependency_key = "package.feature:off"_Str,
                .value_identity = "off"_Str,
                .state          = lito::frontend::ExternalMacroState::Undefined,
            }));
        }
        if (name.starts_with("LITO_FEAT_"_str)) {
            return Err(lito::frontend::lexical::Error::at(
                rstd::format("unknown package feature macro '{}'", name), location));
        }
        return Ok(None());
    }

    mutable usize version_queries {};
    mutable usize enabled_queries {};
    mutable usize disabled_queries {};
};

class TestEvents {
public:
    auto wants(EventKind kind) const -> bool {
        return kind == EventKind::IncludeResolved || kind == EventKind::IncludeProbeResolved;
    }

    auto on_event(const Event& event) -> PpResult<empty> {
        if (event.kind == EventKind::IncludeResolved) ++includes;
        if (event.kind == EventKind::IncludeProbeResolved) ++probes;
        if (event.kind != EventKind::IncludeResolved &&
            event.kind != EventKind::IncludeProbeResolved) {
            ++unexpected;
        }
        return Ok(empty {});
    }

    usize includes {};
    usize probes {};
    usize unexpected {};
};

auto contains_sequence(const Vec<Token>& tokens, ref<str> first, ref<str> second) -> bool {
    for (auto index = usize {}; index + usize(1) < tokens.len(); ++index) {
        if (tokens[index].text.utf8().unwrap() == first &&
            tokens[index + usize(1)].text.utf8().unwrap() == second) {
            return true;
        }
    }
    return false;
}

auto contains_token(const Vec<Token>& tokens, ref<str> value) -> bool {
    for (const auto& token : tokens) {
        if (token.text.utf8().unwrap() == value) return true;
    }
    return false;
}

auto contains_sequence(const Vec<Token>& tokens, ref<str> first, ref<str> second, ref<str> third)
    -> bool {
    for (auto index = usize {}; index + usize(2) < tokens.len(); ++index) {
        if (tokens[index].text.utf8().unwrap() == first &&
            tokens[index + usize(1)].text.utf8().unwrap() == second &&
            tokens[index + usize(2)].text.utf8().unwrap() == third) {
            return true;
        }
    }
    return false;
}

class ContextIncludes {
public:
    explicit ContextIncludes(const MemorySources& sources): includes_(sources) {}

    auto resolve(const IncludeRequest& request) -> PpResult<Option<IncludeResolution>> {
        auto trace = request.name.clone();
        for (const auto& context : request.contexts) {
            trace.push_str(
                rstd::format("|{}:{}", context.path.as_path(), context.system ? 1 : 0).as_str());
        }
        traces.push(rstd::move(trace));
        auto result = includes_.resolve(request);
        if (result.is_ok() && result->is_some()) (*result)->system = true;
        return result;
    }

    Vec<String> traces;

private:
    MemoryIncludes includes_;
};

TEST(Preprocessor, IncludeAndProbeShareOrderedContextsAndPopFrames) {
    auto sources = MemorySources {};
    sources.add("/main.cpp"_str,
                "#include \"outer.h\"\n#if __has_include(\"leaf.h\")\n#endif\n"_str);
    sources.add("/outer.h"_str, "#include \"helper.h\"\n"_str);
    sources.add("/helper.h"_str,
                "#if __has_include(\"leaf.h\")\n#include \"leaf.h\"\n#endif\n"_str);
    sources.add("/leaf.h"_str, "LEAF\n"_str);
    auto includes    = ContextIncludes(sources);
    auto builtins    = TestBuiltins {};
    auto identifiers = lito::frontend::lexical::TokenKindMatcher { TokenKind::Identifier };
    auto pragmas     = IgnorePragmas {};
    auto events      = TestEvents {};
    auto result      = preprocess(
        PreprocessRequest {
            .source               = rstd::path::PathBuf::from("/main.cpp"_str),
            .environment_identity = "include-contexts"_Str,
        },
        sources,
        includes,
        builtins,
        identifiers,
        pragmas,
        events);
    ASSERT_TRUE(result.is_ok());
    ASSERT_EQ(includes.traces.len(), usize(5));
    EXPECT_EQ(includes.traces[usize(0)].as_str(), "outer.h|/main.cpp:0"_str);
    EXPECT_EQ(includes.traces[usize(1)].as_str(), "helper.h|/outer.h:1|/main.cpp:0"_str);
    EXPECT_EQ(includes.traces[usize(2)].as_str(), "leaf.h|/helper.h:1|/outer.h:1|/main.cpp:0"_str);
    EXPECT_EQ(includes.traces[usize(3)].as_str(), includes.traces[usize(2)].as_str());
    EXPECT_EQ(includes.traces[usize(4)].as_str(), "leaf.h|/main.cpp:0"_str);
}

auto invalid_source_bytes(ref<str> prefix, ref<str> suffix) -> Vec<u8> {
    auto bytes = Vec<u8>::from(prefix.as_bytes());
    bytes.push(u8(0xA9));
    bytes.extend_from_slice(suffix.as_bytes());
    return bytes;
}

TEST(Preprocessor, PreservesByteCommentsLiteralsAndMacroSpelling) {
    auto sources = MemorySources {};
    auto bytes   = invalid_source_bytes("/* "_str, " */\r\n#define RAW \""_str);
    bytes.push(u8(0xA9));
    bytes.extend_from_slice(
        "\"\n#define STR(x) #x\n#define CAT(a,b) a##b\nRAW STR(RAW) STR(\""_str.as_bytes());
    bytes.push(u8(0xA9));
    bytes.extend_from_slice("\") CAT(L,RAW)\n#if 0\nint "_str.as_bytes());
    bytes.push(u8(0xA9));
    bytes.extend_from_slice(";\n#endif\nint valid;\n"_str.as_bytes());
    sources.add_bytes("/main.cpp"_str, rstd::move(bytes));
    auto includes    = MemoryIncludes(sources);
    auto builtins    = TestBuiltins {};
    auto identifiers = lito::frontend::lexical::TokenKindMatcher { TokenKind::Identifier };
    auto pragmas     = IgnorePragmas {};
    auto events      = TestEvents {};
    auto result      = preprocess(
        PreprocessRequest {
            .source                 = rstd::path::PathBuf::from("/main.cpp"_str),
            .environment_identity   = "byte-source"_Str,
            .retain_active_comments = true,
        },
        sources,
        includes,
        builtins,
        identifiers,
        pragmas,
        events);
    ASSERT_TRUE(result.is_ok());
    ASSERT_EQ(result->active_comments.len(), usize(1));
    EXPECT_TRUE(result->active_comments[usize {}].text.utf8().is_err());
    EXPECT_EQ(result->active_comments[usize {}].text.display().as_str(), "/* \\xA9 */"_str);
    usize raw_literals {};
    bool  valid_identifier = false;
    for (const auto& token : result->tokens) {
        if (token.kind == TokenKind::StringLiteral && token.text.utf8().is_err()) ++raw_literals;
        if (token.text == "valid"_str) valid_identifier = true;
    }
    EXPECT_EQ(raw_literals, usize(2));
    EXPECT_TRUE(valid_identifier);
    auto facts = lito::frontend::parser::parse_module_dependencies(*result);
    ASSERT_TRUE(facts.is_ok());
    EXPECT_TRUE(facts->imports.is_empty());
    EXPECT_EQ(sources.primary_loads, usize(1));
}

TEST(Preprocessor, RejectsInvalidUtf8AtSemanticBoundaries) {
    struct Case {
        ref<str> prefix;
        ref<str> suffix;
    };
    const Case cases[] = {
        { "int "_str, ";\n"_str },         { "#"_str, "\n"_str },
        { "#include \""_str, "\"\n"_str }, { "#if defined("_str, ")\n#endif\n"_str },
        { "#if 1"_str, "\n#endif\n"_str }, { "#define "_str, " 1\n"_str },
    };
    for (const auto& item : cases) {
        auto sources = MemorySources {};
        sources.add_bytes("/main.cpp"_str, invalid_source_bytes(item.prefix, item.suffix));
        auto includes    = MemoryIncludes(sources);
        auto builtins    = TestBuiltins {};
        auto identifiers = lito::frontend::lexical::TokenKindMatcher { TokenKind::Identifier };
        auto pragmas     = IgnorePragmas {};
        auto events      = TestEvents {};
        auto result      = preprocess(
            PreprocessRequest {
                .source               = rstd::path::PathBuf::from("/main.cpp"_str),
                .environment_identity = "invalid-byte-source"_Str,
            },
            sources,
            includes,
            builtins,
            identifiers,
            pragmas,
            events);
        ASSERT_TRUE(result.is_err());
        EXPECT_TRUE(result.unwrap_err().message.as_str().contains("UTF-8"_str));
    }
}

TEST(Preprocessor, EscapesRawDiagnosticBytesWithoutChangingDirectiveMeaning) {
    const ref<str> directives[] = { "#error "_str, "#warning "_str };
    for (auto directive : directives) {
        auto sources = MemorySources {};
        sources.add_bytes("/main.cpp"_str, invalid_source_bytes(directive, "\n"_str));
        auto includes    = MemoryIncludes(sources);
        auto builtins    = TestBuiltins {};
        auto identifiers = lito::frontend::lexical::TokenKindMatcher { TokenKind::Identifier };
        auto pragmas     = IgnorePragmas {};
        auto events      = TestEvents {};
        auto result      = preprocess(
            PreprocessRequest {
                .source               = rstd::path::PathBuf::from("/main.cpp"_str),
                .environment_identity = "byte-diagnostic"_Str,
            },
            sources,
            includes,
            builtins,
            identifiers,
            pragmas,
            events);
        if (directive == "#error "_str) {
            ASSERT_TRUE(result.is_err());
            EXPECT_TRUE(result.unwrap_err().message.as_str().contains("\\xA9"_str));
        } else {
            EXPECT_TRUE(result.is_ok());
        }
    }
}

TEST(Preprocessor, ImportIncludesEachHeaderOnceAcrossIncludeDirectives) {
    auto sources = MemorySources {};
    sources.add("/first.hpp"_str, "FIRST\n#import \"first.hpp\"\n"_str);
    sources.add("/second.hpp"_str, "SECOND\n"_str);
    sources.add("/main.mm"_str,
                "#import \"first.hpp\"\n#include \"first.hpp\"\n#import \"first.hpp\"\n"
                "#include \"second.hpp\"\n#import \"second.hpp\"\n#include \"second.hpp\"\n"_str);
    auto includes    = MemoryIncludes(sources);
    auto builtins    = TestBuiltins {};
    auto identifiers = lito::frontend::lexical::TokenKindMatcher { TokenKind::Identifier };
    auto pragmas     = IgnorePragmas {};
    auto events      = TestEvents {};
    auto result      = preprocess(
        PreprocessRequest {
            .source               = rstd::path::PathBuf::from("/main.mm"_str),
            .environment_identity = "import-once"_Str,
        },
        sources,
        includes,
        builtins,
        identifiers,
        pragmas,
        events);
    ASSERT_TRUE(result.is_ok());
    usize first {}, second {};
    for (const auto& token : result->tokens) {
        if (token.text.utf8().unwrap() == "FIRST"_str) ++first;
        if (token.text.utf8().unwrap() == "SECOND"_str) ++second;
    }
    EXPECT_EQ(first, usize(1));
    EXPECT_EQ(second, usize(1));
}

auto run_preprocessor_test() -> int {
    auto sources = MemorySources {};
    sources.add("/config.hpp"_str, "#pragma once\n#define LITO_VALUE 7\n"_str);
    sources.add("/effects.hpp"_str,
                "#define LITO_HEADER_COUNTER __COUNTER__\n"
                "LITO_HEADER_COUNTER\n"
                "#define LITO_HEADER_PRAGMA(value) _Pragma(#value)\n"
                "#define LITO_HEADER_STACK 1\n"
                "LITO_HEADER_PRAGMA(push_macro(\"LITO_HEADER_STACK\"))\n"
                "#undef LITO_HEADER_STACK\n"
                "#define LITO_HEADER_STACK 0\n"
                "LITO_HEADER_PRAGMA(pop_macro(\"LITO_HEADER_STACK\"))\n"
                "__DATE__\n"_str);
    sources.add("/main.cppm"_str,
                "#include \"config.hpp\"\n"
                "#include \"config.hpp\"\n"
                "#include \"effects.hpp\"\n"
                "#define LITO_DEFINED_CHECK defined(LITO_VALUE)\n"
                "#if LITO_DEFINED_CHECK\n"
                "#else\n"
                "#error macro-generated defined operator was not evaluated\n"
                "#endif\n"
                "#define LITO_PRAGMA(value) _Pragma(#value)\n"
                "#define LITO_STACK 1\n"
                "LITO_PRAGMA(push_macro(\"LITO_STACK\"))\n"
                "#undef LITO_STACK\n"
                "#define LITO_STACK 0\n"
                "LITO_PRAGMA(pop_macro(\"LITO_STACK\"))\n"
                "#define LITO_MODULE module\n"
                "#define LITO_IMPORT import\n"
                "#if 0\n"
                "/// hidden documentation\n"
                "#endif\n"
                "#if 0L\n"
                "#error zero with an integer suffix must remain false\n"
                "#endif\n"
                "#if LITO_VALUE == 7 && LITO_STACK == 1 && LITO_HEADER_STACK == 1 && "
                "__COUNTER__ == 1 && __has_include(\"config.hpp\") && "
                "__has_include_next(<config.hpp>) && "
                "__has_builtin(__builtin_assume) && "
                "!__building_module(_Builtin_stddef)\n"
                "/// active documentation\n"
                "export LITO_MODULE fixture.memory;\n"
                "export LITO_IMPORT :dependency;\n"
                "struct [[pmacro::attr(\"fixture::attr\")]] MacroAttribute {};\n"
                "struct [[pmacro::derive(\"fixture::derive\")]] MacroDerive {};\n"
                "[[pmacro::invoke(\"fixture::input\", Input, { name: String })]];\n"
                "struct [[other::marker]] OtherAttribute {};\n"
                "#endif\n"
                "#define LITO_DUP(value) value + value\n"
                "LITO_DUP(__COUNTER__)\n"
                "#define LITO_CAT_INNER(left, right) left ## right\n"
                "#define LITO_CAT(left, right) LITO_CAT_INNER(left, right)\n"
                "#define LITO_PREFIX LITO_\n"
                "#define LITO_JOINED 9\n"
                "LITO_CAT(LITO_PREFIX, JOINED);\n"
                "#define LITO_MULTILINE_CAT(left, right) left ## right\n"
                "LITO_MULTILINE_CAT(LITO_,\n"
                "JOINED);\n"
                "#define LITO_TOKEN(value) value\n"
                "#define LITO_EMPTY_PASTE(value, empty) LITO_TOKEN(empty ## value)\n"
                "LITO_EMPTY_PASTE(LITO_JOINED,);\n"
                "#define LITO_STRINGIFY(value) #value\n"
                "LITO_STRINGIFY(alpha   beta);\n"
                "#define LITO_OPTIONAL(prefix, ...) prefix __VA_OPT__(+ __VA_ARGS__)\n"
                "LITO_OPTIONAL(LITO_EMPTY_OPTIONAL);\n"
                "LITO_OPTIONAL(LITO_FULL_OPTIONAL, 31);\n"
                "#define LITO_NESTED(...) "
                "__VA_OPT__(LITO_NESTED_OUTER __VA_OPT__(LITO_NESTED_INNER __VA_ARGS__))\n"
                "LITO_NESTED();\n"
                "LITO_NESTED(41);\n"
                "#define LITO_VA_SUFFIX(root, ...) root ## __VA_OPT__(__VA_ARGS__)\n"
                "LITO_VA_SUFFIX(LITO_, JOINED);\n"
                "LITO_VA_SUFFIX(LITO_EMPTY_SUFFIX);\n"
                "#define LITO_GNU(prefix, ...) prefix, ## __VA_ARGS__\n"
                "LITO_GNU(LITO_GNU_EMPTY);\n"
                "LITO_GNU(LITO_GNU_FULL, 43);\n"
                "LITO_LATE\n"
                "#define LITO_LATE 42\n"
                "LITO_LATE\n"
                "#define __$lito_extension(value) value\n"
                "__$lito_extension(17)\n"
                "#define LITO_REDEFINED 19\n"
                "#define LITO_REDEFINED 23\n"
                "LITO_REDEFINED\n"
                "#line 200 \"virtual.cpp\"\n"
                "LITO_LINE __LINE__\n"
                "LITO_FILE __FILE__\n"
                "#line 300\n"
                "LITO_INHERITED_LINE __LINE__\n"
                "LITO_INHERITED_FILE __FILE__\n"_str);
    auto includes    = MemoryIncludes(sources);
    auto builtins    = TestBuiltins {};
    auto identifiers = lito::frontend::lexical::TokenKindMatcher { TokenKind::Identifier };
    auto pragmas     = IgnorePragmas {};
    auto events      = TestEvents {};
    auto result      = preprocess(
        PreprocessRequest {
            .source               = rstd::path::PathBuf::from("/main.cppm"_str),
            .environment_identity = "memory-v1"_Str,
        },
        sources,
        includes,
        builtins,
        identifiers,
        pragmas,
        events);
    if (result.is_err()) return 1;
    if (sources.primary_loads != usize(1) || sources.include_loads != usize(2)) return 28;
    if (! contains_sequence(result->tokens, "module"_str, "fixture"_str)) return 2;
    if (! contains_sequence(result->tokens, "import"_str, ":"_str)) return 3;
    if (result->sources.len() != usize(3)) return 4;
    if (events.includes != usize(3) || events.probes != usize(2)) return 5;
    if (includes.next_queries != usize(1)) return 16;
    if (events.unexpected != usize {}) return 13;
    if (builtins.text_queries != usize(1)) return 6;
    if (builtins.query_count != usize(1) || builtins.typed_queries != usize(1)) return 15;
    if (! contains_sequence(result->tokens, "2"_str, "+"_str, "2"_str)) return 7;
    auto joined = usize {};
    for (const auto& token : result->tokens) {
        if (token.text.utf8().unwrap() == "9"_str) ++joined;
    }
    if (joined != usize(4)) return 11;
    if (! contains_token(result->tokens, "\"alpha beta\""_str)) return 19;
    if (! contains_sequence(result->tokens, "LITO_FULL_OPTIONAL"_str, "+"_str, "31"_str)) {
        return 20;
    }
    if (! contains_token(result->tokens, "LITO_EMPTY_OPTIONAL"_str)) return 21;
    if (! contains_sequence(
            result->tokens, "LITO_NESTED_OUTER"_str, "LITO_NESTED_INNER"_str, "41"_str)) {
        return 22;
    }
    if (! contains_token(result->tokens, "LITO_EMPTY_SUFFIX"_str)) return 23;
    if (contains_sequence(result->tokens, "LITO_GNU_EMPTY"_str, ","_str)) return 24;
    if (! contains_sequence(result->tokens, "LITO_GNU_FULL"_str, ","_str, "43"_str)) return 25;
    const auto& statistics = result->statistics;
    if (statistics.token_clones !=
        statistics.source_token_materializations + statistics.macro_literal_clones +
            statistics.macro_raw_argument_clones + statistics.macro_expansion_input_clones +
            statistics.macro_expanded_argument_reuse_clones + statistics.other_token_clones) {
        return 26;
    }
    if (statistics.macro_definitions == usize {} || statistics.macro_operations == usize {} ||
        statistics.macro_stringifications < usize(3) || statistics.macro_token_pastes < usize(4) ||
        statistics.macro_va_opt_uses < usize(5)) {
        return 27;
    }
    if (statistics.scratch_live_bytes != usize {} ||
        statistics.scratch_live_bytes_peak == usize {} ||
        statistics.scratch_reserved_bytes == usize {} ||
        statistics.scratch_mapped_bytes_peak == usize {} ||
        statistics.scratch_allocations == usize {} || statistics.scratch_reuses == usize {} ||
        statistics.scratch_releases != usize(1)) {
        return 33;
    }
    if (! contains_token(result->tokens, "LITO_LATE"_str) ||
        ! contains_token(result->tokens, "42"_str)) {
        return 12;
    }
    if (! contains_token(result->tokens, "17"_str)) return 17;
    if (! contains_token(result->tokens, "23"_str)) return 18;
    if (! contains_sequence(result->tokens, "LITO_LINE"_str, "200"_str)) return 29;
    if (! contains_sequence(result->tokens, "LITO_FILE"_str, "\"virtual.cpp\""_str)) return 30;
    if (! contains_sequence(result->tokens, "LITO_INHERITED_LINE"_str, "300"_str)) return 31;
    if (! contains_sequence(result->tokens, "LITO_INHERITED_FILE"_str, "\"virtual.cpp\""_str)) {
        return 32;
    }
    if (result->active_comments.len() != usize(1) ||
        result->active_comments[usize {}].kind != CommentKind::OuterDocumentation ||
        ! result->active_comments[usize {}].text.utf8().unwrap().contains(
            "active documentation"_str)) {
        return 14;
    }

    auto stream_builtins = TestBuiltins {};
    auto stream_pragmas  = IgnorePragmas {};
    auto stream_events   = TestEvents {};
    auto consumer        = lito::frontend::parser::ModuleDependencyConsumer::make();
    auto streamed        = preprocess_to(
        PreprocessRequest {
            .source               = rstd::path::PathBuf::from("/main.cppm"_str),
            .environment_identity = "memory-v1"_Str,
        },
        sources,
        includes,
        stream_builtins,
        identifiers,
        stream_pragmas,
        stream_events,
        consumer);
    if (streamed.is_err()) return 8;
    auto facts = consumer.finish(*streamed);
    if (facts.is_err() || facts->provided.is_none() ||
        facts->provided->logical_name.as_str() != "fixture.memory"_str) {
        return 9;
    }
    if (facts->imports.len() != usize(1) ||
        facts->imports[usize {}].logical_name.as_str() != "fixture.memory:dependency"_str ||
        ! facts->imports[usize {}].exported) {
        return 10;
    }
    if (facts->scoped_attributes.len() != usize(4) ||
        facts->scoped_attributes[usize {}].scope != "pmacro"_str ||
        facts->scoped_attributes[usize {}].name != "attr"_str ||
        facts->scoped_attributes[usize(1)].scope != "pmacro"_str ||
        facts->scoped_attributes[usize(1)].name != "derive"_str ||
        facts->scoped_attributes[usize(2)].scope != "pmacro"_str ||
        facts->scoped_attributes[usize(2)].name != "invoke"_str ||
        facts->scoped_attributes[usize(3)].scope != "other"_str ||
        facts->scoped_attributes[usize(3)].name != "marker"_str) {
        return 35;
    }
    if (streamed->statistics.scratch_releases != usize(1)) return 34;
    return 0;
}

TEST(Preprocessor, Core) {
    EXPECT_EQ(run_preprocessor_test(), 0);
}

auto preprocess_macro_source(ref<str> source) -> PpResult<PreprocessedTranslationUnit> {
    auto sources = MemorySources {};
    sources.add("/macros.cpp"_str, source);
    sources.add("/config.hpp"_str, ""_str);
    auto includes    = MemoryIncludes(sources);
    auto builtins    = TestBuiltins {};
    auto identifiers = lito::frontend::lexical::TokenKindMatcher { TokenKind::Identifier };
    auto pragmas     = IgnorePragmas {};
    auto events      = TestEvents {};
    return preprocess(
        PreprocessRequest {
            .source               = rstd::path::PathBuf::from("/macros.cpp"_str),
            .environment_identity = "macro-rescan"_Str,
        },
        sources,
        includes,
        builtins,
        identifiers,
        pragmas,
        events);
}

TEST(Preprocessor, AttributeScopesIncludeHeadersMacrosAndUsingSyntax) {
    auto sources = MemorySources {};
    sources.add("/macros.cpp"_str, R"cpp(
#include "attributes.hpp"
#define MARK [[example_plugin::macro]]
MARK int value;
[[using example_plugin: first, second(1, 2)]] int other;
#if ! __has_cpp_attribute(queried_plugin::marker)
[[queried_plugin::marker]] int queried;
#endif
#if 0
[[inactive_plugin::marker]] int inactive;
#endif
)cpp"_str);
    sources.add("/attributes.hpp"_str, "[[header_plugin::marker]] int header;\n"_str);
    auto includes    = MemoryIncludes(sources);
    auto builtins    = TestBuiltins {};
    auto identifiers = lito::frontend::lexical::TokenKindMatcher { TokenKind::Identifier };
    auto pragmas     = IgnorePragmas {};
    auto events      = TestEvents {};
    auto consumer    = lito::frontend::parser::ModuleDependencyConsumer::make();
    auto translation =
        preprocess_to(PreprocessRequest { .source = rstd::path::PathBuf::from("/macros.cpp"_str),
                                          .environment_identity = "attribute-scopes"_Str },
                      sources,
                      includes,
                      builtins,
                      identifiers,
                      pragmas,
                      events,
                      consumer);
    ASSERT_TRUE(translation.is_ok());
    auto facts = consumer.finish(*translation);
    ASSERT_TRUE(facts.is_ok());
    EXPECT_TRUE(facts->attribute_scopes.complete);
    EXPECT_TRUE(facts->attribute_scopes.may_use("example_plugin"_str));
    EXPECT_TRUE(facts->attribute_scopes.may_use("header_plugin"_str));
    EXPECT_TRUE(facts->attribute_scopes.may_use("queried_plugin"_str));
    EXPECT_FALSE(facts->attribute_scopes.may_use("example"_str));
    EXPECT_FALSE(facts->attribute_scopes.may_use("Example_plugin"_str));
    EXPECT_FALSE(facts->attribute_scopes.may_use("inactive_plugin"_str));
    auto using_first = false, using_second = false;
    for (const auto& attribute : facts->scoped_attributes) {
        EXPECT_NE(attribute.scope.as_str(), "header_plugin"_str);
        EXPECT_NE(attribute.scope.as_str(), "queried_plugin"_str);
        using_first |= attribute.scope == "example_plugin"_str && attribute.name == "first"_str;
        using_second |= attribute.scope == "example_plugin"_str && attribute.name == "second"_str;
    }
    EXPECT_TRUE(using_first);
    EXPECT_TRUE(using_second);
    auto restored = lito::frontend::restore(lito::frontend::snapshot(*facts));
    ASSERT_TRUE(restored.is_some());
    EXPECT_TRUE(restored->attribute_scopes.complete);
    EXPECT_TRUE(restored->attribute_scopes.may_use("header_plugin"_str));
    EXPECT_FALSE(restored->attribute_scopes.may_use("absent"_str));
}

TEST(Preprocessor, AttributeScopesRemainConservativeForImportsAndPragmas) {
    constexpr ref<str> cases[] = {
        "export module example; import dependency;"_str,
        "module example;"_str,
        "#pragma clang attribute push(__attribute__((annotate(\"tag\"))), apply_to = function)\n"_str,
        "_Pragma(\"clang attribute pop\")\n"_str,
        "[[using example: marker"_str,
    };
    for (auto source : cases) {
        auto translation = preprocess_macro_source(source);
        ASSERT_TRUE(translation.is_ok());
        auto facts = lito::frontend::parser::parse_module_dependencies(*translation);
        ASSERT_TRUE(facts.is_ok());
        EXPECT_FALSE(facts->attribute_scopes.complete);
        EXPECT_TRUE(facts->attribute_scopes.may_use("absent"_str));
    }
    EXPECT_TRUE(lito::frontend::AttributeScopeUsage {}.may_use("absent"_str));
}

TEST(Preprocessor, InvokeSelectsPmacroWithoutInferringProviderScopesFromArguments) {
    auto sources = MemorySources {};
    sources.add("/invocations.cpp"_str, R"cpp(
#include "invocations.hpp"
[[pmacro::invoke("entity_provider::entity_input", Input, Fields, model, {
    name: String,
    nested: (value, [first, second], { third; fourth; })
})]];
#if 0
[[inactive_plugin::marker]];
#endif
)cpp"_str);
    sources.add("/invocations.hpp"_str,
                "[[pmacro::invoke(\"header_provider::declare\", Header)]];\n"_str);
    auto includes    = MemoryIncludes(sources);
    auto builtins    = TestBuiltins {};
    auto identifiers = lito::frontend::lexical::TokenKindMatcher { TokenKind::Identifier };
    auto pragmas     = IgnorePragmas {};
    auto events      = TestEvents {};
    auto consumer    = lito::frontend::parser::ModuleDependencyConsumer::make();
    auto translation = preprocess_to(
        PreprocessRequest {
            .source               = rstd::path::PathBuf::from("/invocations.cpp"_str),
            .environment_identity = "invoke-scopes"_Str,
        },
        sources,
        includes,
        builtins,
        identifiers,
        pragmas,
        events,
        consumer);
    ASSERT_TRUE(translation.is_ok());
    auto facts = consumer.finish(*translation);
    ASSERT_TRUE(facts.is_ok());
    EXPECT_TRUE(facts->attribute_scopes.complete);
    EXPECT_TRUE(facts->attribute_scopes.may_use("pmacro"_str));
    EXPECT_FALSE(facts->attribute_scopes.may_use("entity_provider"_str));
    EXPECT_FALSE(facts->attribute_scopes.may_use("header_provider"_str));
    EXPECT_FALSE(facts->attribute_scopes.may_use("inactive_plugin"_str));
    ASSERT_EQ(facts->scoped_attributes.len(), usize(1));
    EXPECT_EQ(facts->scoped_attributes[usize {}].scope, "pmacro"_str);
    EXPECT_EQ(facts->scoped_attributes[usize {}].name, "invoke"_str);
    auto restored = lito::frontend::restore(lito::frontend::snapshot(*facts));
    ASSERT_TRUE(restored.is_some());
    EXPECT_TRUE(restored->attribute_scopes.complete);
    EXPECT_TRUE(restored->attribute_scopes.may_use("pmacro"_str));
    ASSERT_EQ(restored->scoped_attributes.len(), usize(1));
    EXPECT_EQ(restored->scoped_attributes[usize {}].name, "invoke"_str);
}

TEST(Preprocessor, RescansMacroReplacementsWithFollowingTokens) {
    struct Case {
        ref<str> source;
        ref<str> expected;
    };
    const Case cases[] = {
        { "#define QUERY __has_attribute\nQUERY(__pure__) QUERY(__malloc__)\n"_str, "1 1"_str },
        { "#define QUERY __has_builtin\n#define ALIAS QUERY\nALIAS(__builtin_assume)\n"_str,
          "1"_str },
        { "#define QUERY __has_include\nQUERY(\"config.hpp\")\n"_str, "1"_str },
        { "#define QUERY() __has_cpp_attribute\nQUERY()(nodiscard)\n"_str, "1"_str },
        { "#define QUERY __has_attribute(\nQUERY __pure__)\n"_str, "1"_str },
        { "#define QUERY __has_attribute\n#if QUERY(__pure__)\nPASSED\n#endif\n"_str,
          "PASSED"_str },
        { "#define F(x) x\n#define A F\nA(7) A(8)\n"_str, "7 8"_str },
        { "#define F(x) x\n#define A F\nA\n(7)\n"_str, "7"_str },
        { "#define F(x) x\n#define A F\nA A(7)\n"_str, "F 7"_str },
        { "#define F(x) x\n#define A F(\nA 7)\n"_str, "7"_str },
        { "#define F(x) x\n#define A F\nA(A(7))\n"_str, "7"_str },
        { "#define F(x) x\nF(F(7))\n"_str, "7"_str },
        { "#define F(x,y) x y\n#define A F(A,\nA 7)\n"_str, "A 7"_str },
        { "#define F(x,y) x y\n#define E\n#define A F\nA(E, E)\n"_str, ""_str },
        { "#define A F\n#define F(x) A\nA(0)\n"_str, "F"_str },
        { "#define F(x) G x\nF(F)(2)\n"_str, "G F ( 2 )"_str },
        { "#define A B\n#define B A\nA A\n"_str, "A A"_str },
        { "#define A A\nA A\n"_str, "A A"_str },
        { "#define CAT(a,b) a##b\nCAT(__has_,attribute)(__pure__)\n"_str, "1"_str },
        { "#define P _Pragma\n#define X 7\nP(\"push_macro(\\\"X\\\")\")\n"
          "#undef X\nP(\"pop_macro(\\\"X\\\")\")\nX\n"_str,
          "7"_str },
    };
    for (const auto& test : cases) {
        auto result = preprocess_macro_source(test.source);
        ASSERT_TRUE(result.is_ok()) << test.source;
        auto actual = String::make();
        for (const auto& token : result->tokens) {
            if (token.kind == TokenKind::Newline) continue;
            if (! actual.is_empty()) actual.push_ascii(' ');
            actual.push_str(token.text.utf8().unwrap());
        }
        EXPECT_EQ(actual.as_str(), test.expected) << test.source;
    }
}

TEST(Preprocessor, MacroDefinitionsPreserveCommentContinuations) {
    const ref<str> endings[] = { "\n"_str, "\r\n"_str, "\r"_str };
    for (auto ending : endings) {
        auto           source  = String::make();
        const ref<str> lines[] = {
            "#define INNER(KIND, CODE) void KIND() CODE"_str,
            "#define OUTER(KIND) \\"_str,
            "  INNER(KIND, { \\"_str,
            "    /* first line \\"_str,
            "       second line */ \\"_str,
            "  })"_str,
            "OUTER(example)"_str,
            "#define VALUE 1 // comment \\"_str,
            " + 2"_str,
            "VALUE"_str,
        };
        for (auto line : lines) {
            source.push_str(line);
            source.push_str(ending);
        }
        auto result = preprocess_macro_source(source.as_str());
        ASSERT_TRUE(result.is_ok()) << source;
        auto actual = String::make();
        for (const auto& token : result->tokens) {
            if (token.kind == TokenKind::Newline) continue;
            if (! actual.is_empty()) actual.push_ascii(' ');
            actual.push_str(token.text.utf8().unwrap());
        }
        EXPECT_EQ(actual.as_str(), "void example ( ) { } 1"_str);
    }
    EXPECT_TRUE(preprocess_macro_source("#define F(X) X\nF(\n"_str).is_err());
}

TEST(Preprocessor, RejectsMalformedAliasedBuiltinInvocations) {
    const ref<str> sources[] = {
        "#define QUERY __has_attribute\nQUERY\n"_str,
        "#define QUERY __has_attribute\nQUERY(__pure__\n"_str,
        "#define QUERY __has_attribute\nQUERY(__pure__, __malloc__)\n"_str,
        "#define QUERY _Pragma\nQUERY\n"_str,
    };
    for (auto source : sources) EXPECT_TRUE(preprocess_macro_source(source).is_err()) << source;
}

auto preprocess_integer_expression(ref<str> expression) -> PpResult<PreprocessedTranslationUnit> {
    auto sources = MemorySources {};
    auto source  = rstd::format(
        "#if {}\nPASSED\n#else\n#error incorrect integer expression\n#endif\n", expression);
    sources.add("/integer.cpp"_str, source.as_str());
    auto includes    = MemoryIncludes(sources);
    auto builtins    = TestBuiltins {};
    auto identifiers = lito::frontend::lexical::TokenKindMatcher { TokenKind::Identifier };
    auto pragmas     = IgnorePragmas {};
    auto events      = TestEvents {};
    return preprocess(
        PreprocessRequest {
            .source               = rstd::path::PathBuf::from("/integer.cpp"_str),
            .environment_identity = "integer-expression"_Str,
        },
        sources,
        includes,
        builtins,
        identifiers,
        pragmas,
        events);
}

TEST(Preprocessor, UnsignedIntegerExpressions) {
    const ref<str> expressions[] = {
        "0xFFFFFFFFFFFFFFFFUL > 0xFFFFFFFFUL && 0xFFFFFFFFFFFFFFFFUL == 18446744073709551615ULL"_str,
        "(-1L * 2UL + 1UL) == 0xFFFFFFFFFFFFFFFFUL"_str,
        "0xffffffffffffffff > 0 && 01777777777777777777777 > 0"_str,
        "0xffffffff > 0 && -1 < 0 && -1L < 1LL"_str,
        "-1 > 1U && -1 == 0xffffffffffffffffULL"_str,
        "0xffffffffffffffffULL / 2 == 0x7fffffffffffffff"_str,
        "0xffffffffffffffffULL % 2 == 1"_str,
        "-7 / 2 == -3 && -7 % 2 == -1"_str,
        "(0xffffffffffffffffULL >> 63) == 1 && (-2 >> 1U) == -1"_str,
        "(1U << 63) > 0 && (1ULL << 63) >= 0x8000000000000000"_str,
        "~0UL > 0 && (0U - 1) > 0 && -1U > 0"_str,
        "((~0U & -1) ^ 1) == 0xfffffffffffffffeULL"_str,
        "((1 ? -1 : 0U) > 0) && ((0 ? 0U : -1) > 0)"_str,
        "(1 ? -1 : (0U / 0)) > 0"_str,
        "(1 ? -1 : (0U << 99)) > 0"_str,
        "(1 ? -1 : (0U >> -1)) > 0"_str,
        "(1 ? -1 : (0 ? 0U : 0)) > 0"_str,
        "(1 ? -1 : (0U % 0)) > 0"_str,
        "(1 || 1 / 0) && !(0 && 1 / 0) && (1 ? 1 : 1 / 0)"_str,
        "(1 ? -1 : (1U == 0)) < 0 && (1 ? -1 : !0U) < 0"_str,
        "(1 ? -1 : (0U || 0)) < 0 && (1 ? -1 : (0U && 0)) < 0"_str,
        "0xFFFF'FFFF'FFFF'FFFFuLL == ~0U && 0b101u == 5"_str,
        "1uL == 1Lu && 1ULL == 1LLU && 1uz == 1zu"_str,
    };
    for (auto expression : expressions) {
        auto result = preprocess_integer_expression(expression);
        ASSERT_TRUE(result.is_ok()) << expression;
        EXPECT_TRUE(contains_token(result->tokens, "PASSED"_str));
    }
}

TEST(Preprocessor, RejectsInvalidIntegerExpressions) {
    const ref<str> expressions[] = {
        "18446744073709551616ULL"_str,
        "0x10000000000000000"_str,
        "1UU"_str,
        "1.0"_str,
        "09"_str,
        "1U / 0"_str,
        "1U << 64"_str,
        "1U >> -1"_str,
    };
    for (auto expression : expressions)
        EXPECT_TRUE(preprocess_integer_expression(expression).is_err());
}

auto module_translation(ref<str> contents) -> PreprocessedTranslationUnit {
    auto result        = PreprocessedTranslationUnit {};
    result.main_source = result.sources.add(SourceBuffer {
        .path     = rstd::path::PathBuf::from("/modules.cppm"_str),
        .contents = String::make(contents),
    });
    result.tokens      = lex(result.sources.file(result.main_source)).unwrap();
    result.input_bytes = contents.len();
    return result;
}

TEST(FrontendModules, KeepsDeclarationsAndImportsAcrossTokenChunks) {
    auto translation = module_translation(
        "module;\r\nexport module demo.core;\r\nimport dep;\r\nexport import dep;\r\n"
        "import :part.inner;\r\nmodule :private;\r\nvoid f() { import ignored; }\r\n"_str);
    const int chunks[] = { 1, 2, 7, 100 };
    for (auto chunk : chunks) {
        auto consumer = lito::frontend::parser::ModuleDependencyConsumer::make();
        for (auto offset = usize(); offset < translation.tokens.len();) {
            auto length = translation.tokens.len() - offset;
            if (length > usize(chunk)) length = usize(chunk);
            ASSERT_TRUE(consumer
                            .consume(slice<Token>::from_raw_parts(
                                translation.tokens.as_ptr() + offset.to_primitive(), length))
                            .is_ok());
            offset += length;
        }
        auto facts = consumer.finish(translation);
        ASSERT_TRUE(facts.is_ok());
        ASSERT_TRUE(facts->provided.is_some());
        EXPECT_EQ(facts->provided->logical_name, "demo.core"_str);
        EXPECT_TRUE(facts->provided->is_interface);
        EXPECT_TRUE(facts->implementation_module.is_none());
        ASSERT_EQ(facts->imports.len(), usize(2));
        EXPECT_EQ(facts->imports[usize()].logical_name, "dep"_str);
        EXPECT_TRUE(facts->imports[usize()].exported);
        EXPECT_EQ(facts->imports[usize()].location.line, usize(3));
        EXPECT_EQ(facts->imports[usize(1)].logical_name, "demo.core:part.inner"_str);
        EXPECT_FALSE(facts->imports[usize(1)].exported);
        EXPECT_EQ(facts->imports[usize(1)].location.line, usize(5));
        EXPECT_EQ(facts->imports[usize(1)].location.path.as_path().to_str().unwrap(),
                  "/modules.cppm"_str);
    }
}

TEST(FrontendModules, InvokeArgumentsDoNotDeclareModulesOrImportsAcrossTokenChunks) {
    auto      translation = module_translation(R"cpp(
[[pmacro::invoke("fixture::declare", {
    export module hidden;
    import hidden;
    { import nested; }
    import :hidden;
}, [module, import, export], R"text(import literal;)text")]];
export module fixture.invocations;
[[pmacro::invoke("fixture::entity_input", Input, Fields, model, {
    name: String,
    values: [first, second, { import hidden_again; }]
})]];
import visible;
namespace nested {
    [[pmacro::invoke("fixture::declare", { module ignored; import ignored; })]];
}
export import :part;
)cpp"_str);
    const int chunks[]    = { 1, 2, 7, 100 };
    for (auto chunk : chunks) {
        auto consumer = lito::frontend::parser::ModuleDependencyConsumer::make();
        for (auto offset = usize {}; offset < translation.tokens.len();) {
            auto length = translation.tokens.len() - offset;
            if (length > usize(chunk)) length = usize(chunk);
            ASSERT_TRUE(consumer
                            .consume(slice<Token>::from_raw_parts(
                                translation.tokens.as_ptr() + offset.to_primitive(), length))
                            .is_ok());
            offset += length;
        }
        auto facts = consumer.finish(translation);
        ASSERT_TRUE(facts.is_ok());
        ASSERT_TRUE(facts->provided.is_some());
        EXPECT_EQ(facts->provided->logical_name, "fixture.invocations"_str);
        EXPECT_TRUE(facts->provided->is_interface);
        ASSERT_EQ(facts->imports.len(), usize(2));
        EXPECT_EQ(facts->imports[usize {}].logical_name, "visible"_str);
        EXPECT_FALSE(facts->imports[usize {}].exported);
        EXPECT_EQ(facts->imports[usize(1)].logical_name, "fixture.invocations:part"_str);
        EXPECT_TRUE(facts->imports[usize(1)].exported);
        ASSERT_EQ(facts->scoped_attributes.len(), usize(1));
        EXPECT_EQ(facts->scoped_attributes[usize {}].scope, "pmacro"_str);
        EXPECT_EQ(facts->scoped_attributes[usize {}].name, "invoke"_str);
    }
}

TEST(FrontendModules, PreservesImplementationAndMalformedCandidateBehavior) {
    const ref<str> declarations[] = { "module demo;"_str,
                                      "module demo:part;"_str,
                                      "export module demo:part;"_str };
    for (auto declaration : declarations) {
        auto translation = module_translation(declaration);
        auto facts       = lito::frontend::parser::parse_module_dependencies(translation).unwrap();
        if (declaration == "module demo;"_str) {
            EXPECT_TRUE(facts.provided.is_none());
            EXPECT_EQ(facts.implementation_module.unwrap(), "demo"_str);
        } else {
            EXPECT_EQ(facts.provided->logical_name, "demo:part"_str);
            EXPECT_EQ(facts.provided->is_interface, declaration == "export module demo:part;"_str);
        }
    }
    auto translation = module_translation(
        "export module demo; import bad.; import :; import 42; import a::b; import missing x; "
        "import good; import legacy:part:inner; import unfinished"_str);
    auto facts = lito::frontend::parser::parse_module_dependencies(translation).unwrap();
    ASSERT_EQ(facts.imports.len(), usize(2));
    EXPECT_EQ(facts.imports[usize()].logical_name, "good"_str);
    EXPECT_EQ(facts.imports[usize(1)].logical_name, "legacy:part:inner"_str);
}

TEST(FrontendModules, PreservesCommittedSemanticErrors) {
    struct Case {
        ref<str> source;
        ref<str> error;
    };
    const Case cases[] = {
        { "export module a; module b;"_str, "multiple named module"_str },
        { "import :part;"_str, "relative partition import"_str },
        { "export import dep;"_str, "module interface unit"_str },
        { "import <header>;"_str, "unsupported header unit"_str },
        { "import \"header\";"_str, "unsupported header unit"_str },
    };
    for (const auto& item : cases) {
        auto translation = module_translation(item.source);
        auto facts       = lito::frontend::parser::parse_module_dependencies(translation);
        ASSERT_TRUE(facts.is_err());
        EXPECT_TRUE(facts.unwrap_err().message.as_str().contains(item.error));
    }
}

TEST(FrontendModules, KeepsIncludeOriginsWithoutReloadingSources) {
    auto sources = MemorySources {};
    sources.add("/main.cppm"_str, "export module demo;\r\n#include \"part.hpp\"\r\n"_str);
    sources.add("/part.hpp"_str, "#line 50 \"generated.cppm\"\nimport :dep;\n"_str);
    auto includes    = MemoryIncludes(sources);
    auto builtins    = TestBuiltins {};
    auto identifiers = lito::frontend::lexical::TokenKindMatcher { TokenKind::Identifier };
    auto pragmas     = IgnorePragmas {};
    auto events      = TestEvents {};
    auto translation = preprocess(
        PreprocessRequest {
            .source = rstd::path::PathBuf::from("/main.cppm"_str),
        },
        sources,
        includes,
        builtins,
        identifiers,
        pragmas,
        events);
    ASSERT_TRUE(translation.is_ok());
    auto facts = lito::frontend::parser::parse_module_dependencies(*translation);
    ASSERT_TRUE(facts.is_ok());
    ASSERT_EQ(facts->imports.len(), usize(1));
    EXPECT_EQ(facts->imports[usize()].logical_name, "demo:dep"_str);
    EXPECT_EQ(facts->imports[usize()].location.line, usize(50));
    EXPECT_EQ(facts->imports[usize()].location.path.as_path().to_str().unwrap(),
              "generated.cppm"_str);
    EXPECT_EQ(sources.primary_loads, usize(1));
    EXPECT_EQ(sources.include_loads, usize(1));
    EXPECT_EQ(facts->input_bytes, translation->input_bytes);
}

TEST(FrontendModules, MapsHeaderUnitErrorsToExpansionLocations) {
    auto translation = module_translation("\r\nimport \"header\";\r\n"_str);
    for (auto& token : translation.tokens) {
        token.presumed_path = Some(rstd::path::PathBuf::from("virtual.cppm"_str));
    }
    auto facts = lito::frontend::parser::parse_module_dependencies(translation);
    ASSERT_TRUE(facts.is_err());
    auto error = rstd::move(facts).unwrap_err();
    ASSERT_TRUE(error.location.is_some());
    EXPECT_EQ(error.location->line, usize(2));
    EXPECT_EQ(error.location->column, usize(8));
    ASSERT_TRUE(error.path.is_some());
    EXPECT_EQ(error.path->as_path().to_str().unwrap(), "virtual.cppm"_str);
}

TEST(PreprocessorMacro, MacroNameMatchesOwnedAndBorrowedKeys) {
    static_assert(rstd::Impled<MacroName, Eq, PartialEq<ref<str>>, rstd::hash::Hash>);
    auto scratch = lito::frontend::FrontendScratchDomain::make();
    auto name    = MacroName::make("FEATURE"_str, scratch.allocator());
    auto other   = MacroName::make("FEATURE"_str, scratch.allocator());
    EXPECT_TRUE(rstd::cmp::eq(name, other));
    EXPECT_TRUE(rstd::cmp::eq(name, "FEATURE"_str));
    auto values = rstd::collections::HashMap<MacroName, usize>::make();
    values.insert(rstd::move(name), usize(1));
    EXPECT_TRUE(values.contains_key(other));
    EXPECT_TRUE(values.contains_key("FEATURE"_str));
    EXPECT_FALSE(values.contains_key("feature"_str));
}

TEST(PreprocessorMacro, OwnsParsedSourceAndCompilesCommandLineReplacement) {
    auto retained = []() -> Option<SharedMacroDefinition> {
        auto parsed = parse_macro_source(SourceBuffer {
            .path     = rstd::path::PathBuf::from("/predefined.txt"_str),
            .contents = "#define LITO_RETAINED(value) value + 17\n"_Str,
        });
        if (parsed.is_err() || parsed->definitions.len() != usize(1)) return None();
        return Some(parsed->definitions[usize {}].clone());
    }();
    ASSERT_TRUE(retained.is_some());
    ASSERT_EQ((**retained).replacement.len(), usize(3));
    EXPECT_EQ((**retained).replacement[usize(2)].text.utf8().unwrap(), "17"_str);
    EXPECT_EQ((**retained).operations().len(), usize(3));

    auto function = parse_command_line_macro_definition(
        "LITO_COMMAND(value, ...)=value __VA_OPT__(+ __VA_ARGS__)"_str);
    ASSERT_TRUE(function.is_ok());
    ASSERT_TRUE(function->parameters.is_some());
    EXPECT_EQ(function->parameters->len(), usize(1));
    EXPECT_TRUE(function->variadic);
    EXPECT_EQ(function->operations().len(), usize(4));

    auto empty = parse_command_line_macro_definition("LITO_EMPTY="_str);
    ASSERT_TRUE(empty.is_ok());
    EXPECT_TRUE(empty->replacement.is_empty());
    auto defaulted = parse_command_line_macro_definition("LITO_DEFAULT"_str);
    ASSERT_TRUE(defaulted.is_ok());
    ASSERT_EQ(defaulted->replacement.len(), usize(1));
    EXPECT_EQ(defaulted->replacement[usize {}].text.utf8().unwrap(), "1"_str);
}

TEST(Preprocessor, LookupCandidateTreatsRegularAncestorAsAbsent) {
    auto directory = rstd::fs::TempDir::make("lito-frontend-lookup"_str);
    ASSERT_TRUE(directory.is_ok());
    auto ancestor = rstd::path::PathBuf::from(directory->path())
                        .join(rstd::path::PathBuf::from("QtCore"_str).as_path());
    ASSERT_TRUE(rstd::fs::write(ancestor.as_path(), "aggregate header"_str.as_bytes()).is_ok());
    auto candidate = ancestor.join(rstd::path::PathBuf::from("qtcoreglobal.h"_str).as_path());

    auto exists = lito::frontend::lookup_candidate_exists(candidate.as_path());
    ASSERT_TRUE(exists.is_ok());
    EXPECT_FALSE(*exists);
}

TEST(Preprocessor, LazilyMaterializesExternalMacros) {
    auto sources = MemorySources {};
    sources.add("/metadata.hpp"_str,
                "#if defined(LITO_PKG_VERSION)\n"
                "LITO_PKG_VERSION\n"
                "#endif\n"_str);
    sources.add("/main.cpp"_str,
                "#include \"metadata.hpp\"\n"
                "#if defined LITO_FEAT_ON && !defined(LITO_FEAT_OFF)\n"
                "LITO_PKG_VERSION\n"
                "#else\n"
                "#error external macro state mismatch\n"
                "#endif\n"
                "#if 0\n"
                "LITO_FEAT_NEVER\n"
                "#endif\n"
                "#undef LITO_FEAT_ON\n"
                "#ifdef LITO_FEAT_ON\n"
                "#error external macro undef failed\n"
                "#endif\n"
                "#define LITO_FEAT_OFF 7\n"
                "#if LITO_FEAT_OFF != 7\n"
                "#error external macro redefine failed\n"
                "#endif\n"_str);
    auto includes    = MemoryIncludes(sources);
    auto builtins    = TestBuiltins {};
    auto externals   = TestExternalMacros {};
    auto identifiers = lito::frontend::lexical::TokenKindMatcher { TokenKind::Identifier };
    auto pragmas     = IgnorePragmas {};
    auto events      = TestEvents {};
    auto result      = preprocess(
        PreprocessRequest {
            .source               = rstd::path::PathBuf::from("/main.cpp"_str),
            .environment_identity = "external-v1"_Str,
        },
        sources,
        includes,
        builtins,
        externals,
        identifiers,
        pragmas,
        events);
    ASSERT_TRUE(result.is_ok());
    EXPECT_EQ(externals.version_queries, usize(1));
    EXPECT_EQ(externals.enabled_queries, usize(1));
    EXPECT_EQ(externals.disabled_queries, usize(1));
    ASSERT_EQ(result->external_macros.len(), usize(3));
    EXPECT_EQ(result->external_macros[usize {}].name, "LITO_PKG_VERSION"_str);
    EXPECT_EQ(result->external_macros[usize(1)].name, "LITO_FEAT_ON"_str);
    EXPECT_EQ(result->external_macros[usize(2)].name, "LITO_FEAT_OFF"_str);
    EXPECT_EQ(result->external_macros[usize(2)].state,
              lito::frontend::ExternalMacroState::Undefined);
    EXPECT_TRUE(result->external_macros[usize(2)].compiler_definition.is_none());

    auto invalid_sources = MemorySources {};
    invalid_sources.add("/invalid.cpp"_str,
                        "#ifdef LITO_FEAT_TYPO\n"
                        "#endif\n"_str);
    auto invalid_includes  = MemoryIncludes(invalid_sources);
    auto invalid_builtins  = TestBuiltins {};
    auto invalid_externals = TestExternalMacros {};
    auto invalid_pragmas   = IgnorePragmas {};
    auto invalid_events    = TestEvents {};
    auto invalid           = preprocess(
        PreprocessRequest {
            .source               = rstd::path::PathBuf::from("/invalid.cpp"_str),
            .environment_identity = "external-v1"_Str,
        },
        invalid_sources,
        invalid_includes,
        invalid_builtins,
        invalid_externals,
        identifiers,
        invalid_pragmas,
        invalid_events);
    ASSERT_TRUE(invalid.is_err());
    EXPECT_TRUE(invalid.unwrap_err().message.as_str().contains(
        "unknown package feature macro 'LITO_FEAT_TYPO'"_str));
}

TEST(Preprocessor, ValidatesExternalMacrosInModuleNames) {
    auto sources = MemorySources {};
    sources.add("/defined.cppm"_str, "export module LITO_PKG_VERSION;\n"_str);
    auto includes    = MemoryIncludes(sources);
    auto builtins    = TestBuiltins {};
    auto externals   = TestExternalMacros {};
    auto identifiers = lito::frontend::lexical::TokenKindMatcher { TokenKind::Identifier };
    auto pragmas     = IgnorePragmas {};
    auto events      = TestEvents {};
    auto defined     = preprocess(
        PreprocessRequest {
            .source               = rstd::path::PathBuf::from("/defined.cppm"_str),
            .environment_identity = "external-v1"_Str,
        },
        sources,
        includes,
        builtins,
        externals,
        identifiers,
        pragmas,
        events);
    ASSERT_TRUE(defined.is_err());
    EXPECT_TRUE(defined.unwrap_err().message.as_str().contains(
        "module name identifier 'LITO_PKG_VERSION' is defined as an object-like macro"_str));

    auto disabled_sources = MemorySources {};
    disabled_sources.add("/disabled.cppm"_str, "export module LITO_FEAT_OFF;\n"_str);
    auto disabled_includes  = MemoryIncludes(disabled_sources);
    auto disabled_builtins  = TestBuiltins {};
    auto disabled_externals = TestExternalMacros {};
    auto disabled_pragmas   = IgnorePragmas {};
    auto disabled_events    = TestEvents {};
    auto disabled           = preprocess(
        PreprocessRequest {
            .source               = rstd::path::PathBuf::from("/disabled.cppm"_str),
            .environment_identity = "external-v1"_Str,
        },
        disabled_sources,
        disabled_includes,
        disabled_builtins,
        disabled_externals,
        identifiers,
        disabled_pragmas,
        disabled_events);
    ASSERT_TRUE(disabled.is_ok());
    EXPECT_TRUE(contains_sequence(disabled->tokens, "module"_str, "LITO_FEAT_OFF"_str));
    ASSERT_EQ(disabled->external_macros.len(), usize(1));
    EXPECT_EQ(disabled->external_macros[usize {}].state,
              lito::frontend::ExternalMacroState::Undefined);
}

TEST(BuiltinQuery, BorrowsAndErasesBuiltinProvider) {
    auto provider = TestBuiltins {};
    auto view     = rstd::trait_view<BuiltinProvider>(provider);
    auto erased   = dyn<BuiltinProvider>::from_ref(provider);
    auto query    = BuiltinQueryKey::make<HasBuiltinQuery>("__builtin_assume"_str);

    EXPECT_TRUE(view.predefined_macros().unwrap().is_empty());
    EXPECT_EQ(erased->evaluate(query).unwrap(), i64(1));
    auto date = view.text(BuiltinTextKind::Date).unwrap();
    EXPECT_EQ(date.as_str(), "Aug  1 2026"_str);
    EXPECT_TRUE(erased->file_path("test.cpp"_str).is_none());
    EXPECT_EQ(provider.typed_queries, usize(1));
    EXPECT_EQ(provider.text_queries, usize(1));
}

TEST(BuiltinQuery, TypedDefinition) {
    static_assert(HasBuiltinQuery::name == "__has_builtin"_str);
    static_assert(HasBuiltinQuery::Handler::form == BuiltinQueryArgumentForm::Tokens);
    static_assert(HasWarningQuery::Handler::form == BuiltinQueryArgumentForm::StringLiteral);
    static_assert(IsTargetOsQuery::Handler::form == BuiltinQueryArgumentForm::Identifier);
    static_assert(DynamicBuiltinSet::contains("__has_builtin"_str));
    static_assert(DynamicBuiltinSet::contains("__building_module"_str));
    static_assert(DynamicBuiltinSet::contains("__DATE__"_str));
    static_assert(! DynamicBuiltinSet::contains("__not_a_builtin"_str));

    auto attribute = BuiltinQueryKey::make<HasCppAttributeQuery>("__gnu__::__cold__"_str);
    EXPECT_TRUE(attribute.is<HasCppAttributeQuery>());
    EXPECT_EQ(attribute.name(), HasCppAttributeQuery::name);
    EXPECT_EQ(attribute.argument.as_str(), "gnu::cold"_str);

    auto warning = BuiltinQueryKey::make<HasWarningQuery>("-Winvalid-specialization"_str);
    EXPECT_EQ(warning.render_argument().as_str(), "\"-Winvalid-specialization\""_str);
}

TEST(BuiltinQuery, TargetQueriesRequireOneUnexpandedIdentifier) {
    auto sources = MemorySources {};
    sources.add("/target.cpp"_str,
                "#define TARGET_OS linux\n"
                "#if __is_target_os(MACOS)\n"
                "TARGET_MATCH\n"
                "#endif\n"
                "TARGET_QUERY __is_target_os(TARGET_OS)\n"
                "#if 0\n"
                "#if __is_target_os(inactive)\n"
                "#endif\n"
                "#endif\n"_str);
    auto includes    = MemoryIncludes(sources);
    auto builtins    = TestBuiltins {};
    auto identifiers = lito::frontend::lexical::TokenKindMatcher { TokenKind::Identifier };
    auto pragmas     = IgnorePragmas {};
    auto events      = TestEvents {};
    auto result      = preprocess(
        PreprocessRequest {
            .source               = rstd::path::PathBuf::from("/target.cpp"_str),
            .environment_identity = "target-builtin-v1"_Str,
        },
        sources,
        includes,
        builtins,
        identifiers,
        pragmas,
        events);
    ASSERT_TRUE(result.is_ok());
    EXPECT_TRUE(contains_token(result->tokens, "TARGET_MATCH"_str));
    EXPECT_EQ(builtins.target_queries, usize(2));
    ASSERT_TRUE(builtins.last_target_argument.is_some());
    EXPECT_EQ(builtins.last_target_argument->as_str(), "target_os"_str);

    const auto rejected = [](ref<str> invocation) {
        auto rejected_sources = MemorySources {};
        auto text             = rstd::format("#if {}\n#endif\n", invocation);
        rejected_sources.add("/invalid-target.cpp"_str, text.as_str());
        auto rejected_includes = MemoryIncludes(rejected_sources);
        auto rejected_builtins = TestBuiltins {};
        auto rejected_identifiers =
            lito::frontend::lexical::TokenKindMatcher { TokenKind::Identifier };
        auto rejected_pragmas = IgnorePragmas {};
        auto rejected_events  = TestEvents {};
        return preprocess(
            PreprocessRequest {
                .source               = rstd::path::PathBuf::from("/invalid-target.cpp"_str),
                .environment_identity = "invalid-target-builtin-v1"_Str,
            },
            rejected_sources,
            rejected_includes,
            rejected_builtins,
            rejected_identifiers,
            rejected_pragmas,
            rejected_events);
    };
    EXPECT_TRUE(rejected("__is_target_os()"_str).is_err());
    EXPECT_TRUE(rejected("__is_target_os(linux, macos)"_str).is_err());
    EXPECT_TRUE(rejected("__is_target_os(\"linux\")"_str).is_err());
    EXPECT_TRUE(rejected("__is_target_os(linux::gnu)"_str).is_err());
}

auto attribute_source_facts(bool system_header, bool c_source)
    -> PpResult<lito::frontend::FrontendResult> {
    auto sources = MemorySources {};
    sources.add("/main.cpp"_str, R"cpp(#include "attributes.hpp"
#define ATTR(name) [[name]]
ATTR(unsafe) int value;
[[using clang: annotate("ignored::argument", (1, 2)), no_destroy]] int other;
__attribute__((__unused__, missing_gnu(1, "nested::argument"))) int third;
__declspec(noinline missing_declspec) int fourth;
[[missing_cpp, plugin::marker]] int fifth;
#if 0
[[inactive]] int hidden;
#endif
)cpp"_str);
    sources.add("/attributes.hpp"_str, "[[header_missing]] int header;\n"_str);
    auto includes    = MemoryIncludes(sources, system_header);
    auto builtins    = TestBuiltins {};
    auto identifiers = lito::frontend::lexical::TokenKindMatcher { TokenKind::Identifier };
    auto pragmas     = IgnorePragmas {};
    auto events      = TestEvents {};
    auto translation = preprocess(
        PreprocessRequest {
            .source               = rstd::path::PathBuf::from("/main.cpp"_str),
            .environment_identity = "attributes-test"_Str,
        },
        sources,
        includes,
        builtins,
        identifiers,
        pragmas,
        events);
    if (translation.is_err()) return Err(rstd::move(translation).unwrap_err());
    if (! c_source) return lito::frontend::parser::parse_module_dependencies(*translation);
    auto consumer = lito::frontend::parser::HeaderDependencyConsumer::make();
    auto consumed = consumer.consume(translation->tokens.as_slice());
    if (consumed.is_err()) return Err(rstd::move(consumed).unwrap_err());
    return consumer.finish(*translation);
}

TEST(Preprocessor, AttributeUsesShareOneParserAcrossLanguagesAndCacheSnapshots) {
    for (auto c_source : { false, true }) {
        auto result = attribute_source_facts(false, c_source);
        ASSERT_TRUE(result.is_ok());
        const auto& uses = result->attribute_uses;
        ASSERT_EQ(uses.len(), usize(10));
        EXPECT_EQ(uses[usize {}].name.as_str(), "header_missing"_str);
        EXPECT_EQ(uses[usize {}].location.path.as_path(),
                  rstd::path::PathBuf::from("/attributes.hpp"_str).as_path());
        EXPECT_EQ(uses[usize(1)].name.as_str(), "unsafe"_str);
        EXPECT_EQ(uses[usize(1)].location.line, usize(3));
        EXPECT_EQ(uses[usize(2)].scope.as_str(), "clang"_str);
        EXPECT_EQ(uses[usize(2)].name.as_str(), "annotate"_str);
        EXPECT_EQ(uses[usize(3)].name.as_str(), "no_destroy"_str);
        EXPECT_EQ(uses[usize(4)].syntax, lito::frontend::AttributeSyntax::Gnu);
        EXPECT_EQ(uses[usize(5)].name.as_str(), "missing_gnu"_str);
        EXPECT_EQ(uses[usize(6)].name.as_str(), "noinline"_str);
        EXPECT_EQ(uses[usize(7)].syntax, lito::frontend::AttributeSyntax::Declspec);
        EXPECT_EQ(uses[usize(8)].name.as_str(), "missing_cpp"_str);
        EXPECT_EQ(uses[usize(9)].scope.as_str(), "plugin"_str);
        auto restored = lito::frontend::restore(lito::frontend::snapshot(*result));
        ASSERT_TRUE(restored.is_some());
        ASSERT_EQ(restored->attribute_uses.len(), uses.len());
        EXPECT_EQ(restored->attribute_uses[usize(7)].name.as_str(), "missing_declspec"_str);
        EXPECT_EQ(restored->attribute_uses[usize(9)].location.line, usize(7));
    }
}

TEST(Preprocessor, AttributeUsesExcludeSystemHeadersButKeepPluginScopes) {
    auto result = attribute_source_facts(true, false);
    ASSERT_TRUE(result.is_ok());
    ASSERT_EQ(result->attribute_uses.len(), usize(9));
    EXPECT_EQ(result->attribute_uses[usize {}].name.as_str(), "unsafe"_str);
    EXPECT_EQ(result->scoped_attributes.len(), usize(3));
    EXPECT_TRUE(result->attribute_scopes.may_use("plugin"_str));
}
