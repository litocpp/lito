#include <rstd/test/gtest.hpp>

import rstd;
import rstd.test;
import lito.frontend.lexical;
import lito.frontend.format;

using namespace rstd::prelude;
using namespace rstd::literals;
using namespace lito::frontend::lexical;
using lito::frontend::format::format_source;
using lito::frontend::format::FormatLanguage;
using lito::frontend::format::parse_style_configuration;

auto format_test_source(ref<str> contents, ref<str> path = "format.cpp"_str) -> SourceFile {
    return SourceFile::make(usize {},
                            SourceBuffer {
                                .path     = rstd::path::PathBuf::from(path),
                                .contents = String::make(contents),
                            });
}

TEST(BuiltinFormat, FormatsBasicStructureAndIsIdempotent) {
    auto source = format_test_source("export module demo;\nimport rstd;\n"
                                     "namespace sample{auto f(int x)->int{"
                                     "if(x>0){return x;}return 0;}}\n"_str);
    auto result = format_source(source);
    ASSERT_TRUE(result.is_ok());
    constexpr auto expected = "export module demo;\n"
                              "import rstd;\n"
                              "namespace sample {\n"
                              "    auto f(int x) -> int {\n"
                              "        if (x > 0) {\n"
                              "            return x;\n"
                              "        }\n"
                              "        return 0;\n"
                              "    }\n"
                              "}\n"_str;
    EXPECT_EQ(result->as_str(), expected);
    auto repeated = format_source(format_test_source(result->as_str()));
    ASSERT_TRUE(repeated.is_ok());
    EXPECT_EQ(repeated->as_str(), result->as_str());
}

TEST(BuiltinFormat, PreservesRawTextCommentsAndDisabledRegions) {
    constexpr auto directive = "#include <vector>  // preserve directive\n"_str;
    constexpr auto disabled  = "// clang-format off\n"
                               "  int   untouched( ){return   2;}\n"
                               "// clang-format on\n"_str;
    auto           contents  = String::make(directive);
    contents.push_str(disabled);
    contents.push_str(R"cpp(// keep   comment spacing
/* keep block
   comment spacing */
auto text = R"tag({ raw text
  // lito-format off
})tag";
auto marker="lito-format off";
auto after()->int{return 1;}
)cpp"_str);
    auto result = format_source(format_test_source(contents.as_str()));
    ASSERT_TRUE(result.is_ok());
    EXPECT_TRUE(result->as_str().contains(directive));
    EXPECT_TRUE(result->as_str().contains(disabled));
    EXPECT_TRUE(result->as_str().contains("// keep   comment spacing\n"_str));
    EXPECT_TRUE(result->as_str().contains("/* keep block\n   comment spacing */"_str));
    EXPECT_TRUE(result->as_str().contains("R\"tag({ raw text\n"
                                          "  // lito-format off\n"
                                          "})tag\""_str));
    EXPECT_TRUE(result->as_str().contains("auto after() -> int {\n    return 1;\n}"_str));
    auto repeated = format_source(format_test_source(result->as_str()));
    ASSERT_TRUE(repeated.is_ok());
    EXPECT_EQ(repeated->as_str(), result->as_str());
}

TEST(BuiltinFormat, PreservesMacroSpellingContinuationsAndConditionalRegions) {
    const ref<str> endings[] = { "\n"_str, "\r\n"_str, "\r"_str };
    for (auto ending : endings) {
        auto macros      = rstd::format("#define stringify(x) #x{}"
                                        "#define ADD_ONE(x) ((x) + \\{}"
                                        "    1){}",
                                        ending,
                                        ending,
                                        ending);
        auto conditional = rstd::format("#if 1{}"
                                        "  int   selected = 1 ;{}"
                                        "#else{}"
                                        "int alternate=  2;{}"
                                        "#endif{}",
                                        ending,
                                        ending,
                                        ending,
                                        ending,
                                        ending);
        auto contents    = macros.clone();
        contents.push_str(conditional.as_str());
        contents.push_str(rstd::format("auto text=stringify(a+b);{}", ending).as_str());
        contents.push_str(
            rstd::format("auto other=stringify /* trivia */ (c+d);{}", ending).as_str());
        contents.push_str("auto tail()->int{return 0;}"_str);
        contents.push_str(ending);
        auto result = format_source(format_test_source(contents.as_str()));
        ASSERT_TRUE(result.is_ok());
        EXPECT_TRUE(result->as_str().contains(macros.as_str()));
        EXPECT_TRUE(result->as_str().contains(conditional.as_str()));
        EXPECT_TRUE(result->as_str().contains("stringify(a+b)"_str));
        EXPECT_TRUE(result->as_str().contains("stringify /* trivia */ (c+d)"_str));
        EXPECT_TRUE(result->as_str().contains(
            rstd::format("auto tail() -> int {{{}    return 0;{}}}{}", ending, ending, ending)
                .as_str()));
        auto repeated = format_source(format_test_source(result->as_str()));
        ASSERT_TRUE(repeated.is_ok());
        EXPECT_EQ(repeated->as_str(), result->as_str());
    }
}

TEST(BuiltinFormat, LeavesSourceAndScanStorageUnchangedAndOwnsOutput) {
    Option<String> output;
    {
        constexpr auto original = "// original comment\r\nauto f()->int{return 7;}\r\n"_str;
        auto           source   = format_test_source(original);
        auto           before   = lex_scan_file(source);
        ASSERT_TRUE(before.is_ok());
        auto formatted = format_source(source);
        ASSERT_TRUE(formatted.is_ok());
        EXPECT_EQ(rstd::str_::from_utf8(source.contents()).unwrap(), original);
        EXPECT_EQ(rstd::str_::from_utf8(before->snapshot->contents.as_bytes()).unwrap(), original);
        auto after = lex_scan_file(source);
        ASSERT_TRUE(after.is_ok());
        ASSERT_EQ(after->tokens.len(), before->tokens.len());
        ASSERT_EQ(after->comments.len(), before->comments.len());
        for (usize index {}; index < before->tokens.len(); ++index) {
            auto old_token = before->token(source.id, index);
            auto new_token = after->token(source.id, index);
            EXPECT_EQ(new_token.kind(), old_token.kind());
            EXPECT_EQ(new_token.offset(), old_token.offset());
            EXPECT_TRUE(new_token.text().same_bytes(old_token.text()));
        }
        EXPECT_EQ(before->comment(source.id, usize {}).text.utf8().unwrap(),
                  "// original comment"_str);
        output = Some(rstd::move(formatted).unwrap());
    }
    ASSERT_TRUE(output.is_some());
    EXPECT_EQ(output->as_str(),
              "// original comment\r\nauto f() -> int {\r\n    return 7;\r\n}\r\n"_str);
}

TEST(BuiltinFormat, AppliesSupportedStyleOptionsToFinalOutput) {
    struct Case {
        ref<str> configuration;
        ref<str> source;
        ref<str> expected;
    };
    const Case cases[] = {
        { "\xef\xbb\xbfIndentWidth: '2'\nUseTab: \"Never\" # indentation\nNamespaceIndentation: "
          "All\n"
          "BreakBeforeBraces: Attach\nSpaceBeforeAssignmentOperators: true\n"_str,
          "namespace outer\n{\nnamespace inner\n{\nint value=1;\n}\n}\n"_str,
          "namespace outer {\n  namespace inner {\n    int value = 1;\n  }\n}\n"_str },
        { "IndentWidth: 2\nNamespaceIndentation: Inner\n"_str,
          "namespace outer{namespace inner{int value;}}\r\n"_str,
          "namespace outer {\r\nnamespace inner {\r\n  int value;\r\n}\r\n}\r\n"_str },
        { "IndentWidth: 2\nNamespaceIndentation: None\n"_str,
          "namespace sample{int f(){return 1;}}\n"_str,
          "namespace sample {\nint f() {\n  return 1;\n}\n}\n"_str },
        { "IndentWidth: 10\nTabWidth: 8\nUseTab: ForIndentation\n"_str,
          "// lito-format off\n  int   untouched( ){return   2;}\n// lito-format on\n"
          "int f(){return 1;}\n"_str,
          "// lito-format off\n  int   untouched( ){return   2;}\n// lito-format on\n"
          "int f() {\n\t  return 1;\n}\n"_str },
        { "BreakBeforeBraces: Allman\nSpaceBeforeParens: Always\n"
          "SpaceInEmptyParentheses: true\n"_str,
          "int f(){return 1;}\n"_str,
          "int f ( )\n{\n    return 1;\n}\n"_str },
        { "BreakBeforeBraces: Allman\n"_str,
          "void f(){if(true){run();}else{stop();}try{run();}catch(...){stop();}}\n"_str,
          "void f()\n{\n    if (true)\n    {\n        run();\n    }\n"
          "    else\n    {\n        stop();\n    }\n    try\n    {\n        run();\n    }\n"
          "    catch (...)\n    {\n        stop();\n    }\n}\n"_str },
        { "SpaceBeforeParens: Never\nSpacesInParentheses: true\n"
          "SpaceBeforeAssignmentOperators: false\n"_str,
          "int f(int x){int y=-x;y+=-1;if(x>0){return y;}return 0;}\n"_str,
          "int f( int x ) {\n    int y= -x;\n    y+= -1;\n    if( x > 0 ) {\n"
          "        return y;\n    }\n    return 0;\n}\n"_str },
        { "AllowShortFunctionsOnASingleLine: All\nAllowShortBlocksOnASingleLine: Never\n"
          "SpaceInEmptyParentheses: false\n"_str,
          "int f( ){return 1;}\n"_str,
          "int f() { return 1; }\n"_str },
        { "AllowShortFunctionsOnASingleLine: Empty\nAllowShortBlocksOnASingleLine: Empty\n"
          "SpacesInParentheses: false\n"_str,
          "void empty(){}\nint full( int x ){return x;}\nvoid blocks(){if(true){}}\n"_str,
          "void empty() {}\nint full(int x) {\n    return x;\n}\n"
          "void blocks() {\n    if (true) {}\n}\n"_str },
        { "AllowShortFunctionsOnASingleLine: None\nAllowShortBlocksOnASingleLine: Always\n"
          "KeepEmptyLinesAtTheStartOfBlocks: false\nSpaceBeforeParens: ControlStatements\n"_str,
          "int f(){\n\nif(true){return 1;}return 0;}\nint g(){return 2;}\n"_str,
          "int f() {\n    if (true) { return 1; }\n    return 0;\n}\n"
          "int g() {\n    return 2;\n}\n"_str },
        { "MaxEmptyLinesToKeep: 1\nKeepEmptyLines:\n  AtStartOfFile: false\n"
          "  AtEndOfFile: false\n  AtStartOfBlock: false\n  AtEndOfBlock: false\n"_str,
          "\n\nint f(){\n\n\nint x;\n\n\nreturn 1;\n\n\n}\n\n\n"_str,
          "int f() {\n    int x;\n\n    return 1;\n}\n"_str },
        { "IndentWidth: 2\nMaxEmptyLinesToKeep: 2\nKeepEmptyLines:\n  AtStartOfFile: true\n"
          "  AtEndOfFile: true\n  AtStartOfBlock: true\n  AtEndOfBlock: true\n"_str,
          "\n\nint f(){\n\n\nreturn 1;\n\n\n}\n\n\n"_str,
          "\n\nint f() {\n\n\n  return 1;\n\n\n}\n\n\n"_str },
        { "---\nLanguage: Cpp\nColumnLimit: 0\nBasedOnStyle: LLVM\n...\n"_str,
          "namespace sample{int f(){return 1;}}\n"_str,
          "namespace sample {\nint f() { return 1; }\n}\n"_str },
    };
    for (const auto& test : cases) {
        auto configuration = parse_style_configuration(test.configuration);
        ASSERT_TRUE(configuration.is_ok()) << test.configuration;
        auto style     = configuration->apply();
        auto formatted = format_source(format_test_source(test.source), style);
        ASSERT_TRUE(formatted.is_ok()) << test.configuration;
        EXPECT_EQ(formatted->as_str(), test.expected) << test.configuration;
        auto repeated = format_source(format_test_source(formatted->as_str()), style);
        ASSERT_TRUE(repeated.is_ok());
        EXPECT_EQ(repeated->as_str(), formatted->as_str()) << test.configuration;
    }
}

struct FormatStyleCase {
    ref<str> configuration;
    ref<str> source;
    ref<str> expected;
};

struct FormatMessageText {
    ref<str> text;
    auto     data() const -> const char* {
        return reinterpret_cast<const char*>(text.as_bytes().as_ptr().as_raw_ptr());
    }
    auto size() const -> rstd::size_t { return text.len().to_primitive(); }
};

auto report_format_text(const char* label, ref<str> text) -> void {
    for (usize begin {}; begin < text.len();) {
        auto end = begin + usize(768);
        if (end > text.len()) end = text.len();
        auto chunk = text.get(begin, end);
        while (chunk.is_none()) chunk = text.get(begin, --end);
        ADD_FAILURE() << label << " [" << begin.to_primitive() << "]:\n"
                      << FormatMessageText { *chunk };
        begin = end;
    }
}

auto expect_style_output(const FormatStyleCase& test, ref<str> path = "format.cpp"_str) -> void {
    auto configuration = parse_style_configuration(test.configuration);
    ASSERT_TRUE(configuration.is_ok()) << FormatMessageText { test.configuration };
    auto style     = configuration->apply();
    auto formatted = format_source(format_test_source(test.source, path), style);
    ASSERT_TRUE(formatted.is_ok()) << FormatMessageText { test.configuration };
    if (formatted->as_str() != test.expected) {
        report_format_text("configuration", test.configuration);
        report_format_text("source", test.source);
        report_format_text("expected", test.expected);
        report_format_text("actual", formatted->as_str());
    }
    auto repeated = format_source(format_test_source(formatted->as_str(), path), style);
    ASSERT_TRUE(repeated.is_ok()) << FormatMessageText { test.configuration };
    if (repeated->as_str() != formatted->as_str()) {
        report_format_text("idempotence configuration", test.configuration);
        report_format_text("idempotence source", test.source);
        report_format_text("idempotence expected", formatted->as_str());
        report_format_text("idempotence actual", repeated->as_str());
    }
}

TEST(BuiltinFormat, FormatsObjCAutoreleasePoolsAndFastEnumeration) {
    expect_style_output(
        { "IndentWidth: 4\nColumnLimit: 82\nPointerAlignment: Left\n"
          "AlignAfterOpenBracket: Align\nBinPackArguments: false\n"
          "AllowShortIfStatementsOnASingleLine: true\n"_str,
          "bool enumerate(){@autoreleasepool{[[unsafe]]{"
          "auto manager=[Manager defaultManager];auto home=[[manager roots]firstObject];"
          "for(Path *directory in[manager roots]){"
          "if(!receive(context,Kind::LocalApplicationSupport,directory.fileSystemRepresentation))"
          "return false;}}}return true;}\n"_str,
          "bool enumerate() {\n"
          "    @autoreleasepool {\n"
          "        [[unsafe]] {\n"
          "            auto manager = [Manager defaultManager];\n"
          "            auto home = [[manager roots] firstObject];\n"
          "            for (Path* directory in [manager roots]) {\n"
          "                if (!receive(context,\n"
          "                             Kind::LocalApplicationSupport,\n"
          "                             directory.fileSystemRepresentation))\n"
          "                    return false;\n"
          "            }\n"
          "        }\n"
          "    }\n"
          "    return true;\n"
          "}\n"_str },
        "format.mm"_str);
}

TEST(BuiltinFormat, KeepsDeclarationSuffixesAndBlankLinesAfterShortControls) {
    expect_style_output({
        "BasedOnStyle: LLVM\nColumnLimit: 100\nIndentWidth: 4\nPointerAlignment: Left\n"
        "BreakTemplateDeclarations: Yes\nBreakAfterAttributes: Always\n"
        "AllowShortIfStatementsOnASingleLine: true\nAllowShortFunctionsOnASingleLine: None\n"_str,
        "template<typename T> requires Good<T>\nstruct Tagged;\n"
        "template<typename... Args>\nvoid relay(Args&& ... args){send(args...);}\n"
        "void run(const int& value [[clang::lifetimebound]], int y [[clang::lifetimebound]]){"
        "if(done())return;\n\nfor ( ; ; ) {consume(value,y);}}\n"_str,
        "template <typename T>\n    requires Good<T>\nstruct Tagged;\n"
        "template <typename... Args>\nvoid relay(Args&&... args) {\n    send(args...);\n}\n"
        "void run(const int& value [[clang::lifetimebound]], int y [[clang::lifetimebound]]) {\n"
        "    if (done()) return;\n\n    for (;;) {\n        consume(value, y);\n    }\n}\n"_str,
    });
    expect_style_output({
        "BasedOnStyle: LLVM\nIndentRequiresClause: false\nBreakTemplateDeclarations: Yes\n"_str,
        "template<typename T> requires Good<T>\nstruct Tagged;\n"_str,
        "template <typename T>\nrequires Good<T>\nstruct Tagged;\n"_str,
    });
}

TEST(BuiltinFormat, ClassifiesBlocksAndInitializersInsideCallArguments) {
    expect_style_output({
        "BasedOnStyle: LLVM\nColumnLimit: 100\nIndentWidth: 4\n"
        "AllowShortIfStatementsOnASingleLine: true\nAllowShortFunctionsOnASingleLine: None\n"
        "AllowShortLambdasOnASingleLine: None\nCpp11BracedListStyle: false\n"
        "SpaceBeforeCpp11BracedList: true\n"_str,
        "void run(){consume([&]{if(ready()){use(1);}{use(2);if(done())return;}});"
        "auto result=[&]{if(ready()){return 1;}return 2;}\n();"
        "if(result)return use(Result{1,2});use({1,2});}\n"_str,
        "void run() {\n    consume([&] {\n        if (ready()) {\n            use(1);\n"
        "        }\n        {\n            use(2);\n            if (done()) return;\n        }\n"
        "    });\n    auto result = [&] {\n        if (ready()) {\n            return 1;\n"
        "        }\n        return 2;\n    }();\n    if (result) return use(Result { 1, 2 });\n"
        "    use({ 1, 2 });\n}\n"_str,
    });
}

TEST(BuiltinFormat, AlignsHangingBraceListsAndSplitsOverwideAssignmentGroups) {
    expect_style_output({
        "BasedOnStyle: LLVM\nColumnLimit: 40\nIndentWidth: 4\nAlignAfterOpenBracket: Align\n"
        "Cpp11BracedListStyle: false\nSpaceBeforeCpp11BracedList: true\nBinPackArguments: false\n"
        "AllowShortFunctionsOnASingleLine: None\n"_str,
        "void f(){int values[]{first_long_value,second_long_value,third_long_value};}\n"_str,
        "void f() {\n    int values[] { first_long_value,\n                   second_long_value,\n"
        "                   third_long_value };\n}\n"_str,
    });
    expect_style_output({
        "BasedOnStyle: LLVM\nColumnLimit: 37\nAlignConsecutiveAssignments: true\n"_str,
        "int a=1;\nint bb=g_with_an_int_long_enough();\nint longer=2;\nint x=3;\n"_str,
        "int a  = 1;\nint bb = g_with_an_int_long_enough();\nint longer = 2;\nint x      = 3;\n"_str,
    });
}

TEST(BuiltinFormat, PacksArgumentsAroundLambdasAndTrailingCommas) {
    expect_style_output({
        "BasedOnStyle: LLVM\nIndentWidth: 4\nColumnLimit: 75\nBinPackArguments: false\n"
        "AlignAfterOpenBracket: Align\nAllowShortLambdasOnASingleLine: None\n"
        "AllowShortFunctionsOnASingleLine: None\nCpp11BracedListStyle: false\n"
        "SpaceBeforeCpp11BracedList: true\n"_str,
        "void run(){Entry entry{1,2,};auto value=make({.first=1,.second=2,});"
        "slightly_longer_call(first_important_argument,second_important_argument);"
        "defer([]{work();},stamp);defer(stamp,[]{work();});}\n"
        "auto longer(){return Ref::from_raw_parts_unchecked("
        "reinterpret_cast<const byte*>(pointer),usize(library::strlen(pointer)));}\n"_str,
        "void run() {\n    Entry entry {\n        1,\n        2,\n    };\n"
        "    auto value = make({\n        .first = 1,\n        .second = 2,\n    });\n"
        "    slightly_longer_call(first_important_argument,\n"
        "                         second_important_argument);\n"
        "    defer(\n        [] {\n            work();\n        },\n        stamp);\n"
        "    defer(stamp, [] {\n        work();\n    });\n}\n"
        "auto longer() {\n    return Ref::from_raw_parts_unchecked(\n"
        "        reinterpret_cast<const byte*>(pointer),\n"
        "        usize(library::strlen(pointer)));\n}\n"_str,
    });
}

TEST(BuiltinFormat, WrapsLongDeclaratorsAndAlignsFluentCallsAtTheirReceiver) {
    expect_style_output({
        "BasedOnStyle: LLVM\nIndentWidth: 4\nColumnLimit: 85\nAlignAfterOpenBracket: Align\n"
        "BinPackArguments: false\nBinPackParameters: OnePerLine\n"
        "AllowShortFunctionsOnASingleLine: None\n"_str,
        "struct Handler{static auto set(LongContextName context,FileHandle handle,Type single,"
        "Unsigned and_more)->bool{return true;}};\n"
        "void chain(){auto destination_result=OpenOptions::make().write(true).create(true)"
        ".truncate(true).mode(permissions.mode()).open(destination);}\n"_str,
        "struct Handler {\n    static auto\n"
        "    set(LongContextName context, FileHandle handle, Type single, Unsigned and_more)\n"
        "        -> bool {\n        return true;\n    }\n};\n"
        "void chain() {\n    auto destination_result = OpenOptions::make()\n"
        "                                  .write(true)\n"
        "                                  .create(true)\n"
        "                                  .truncate(true)\n"
        "                                  .mode(permissions.mode())\n"
        "                                  .open(destination);\n}\n"_str,
    });
}

TEST(BuiltinFormat, PacksShortArgumentsBeforeATrailingLambdaAndAlignsDesignators) {
    expect_style_output({
        "BasedOnStyle: LLVM\nIndentWidth: 4\nColumnLimit: 85\nAlignAfterOpenBracket: Align\n"
        "BinPackArguments: false\nAllowAllArgumentsOnNextLine: true\n"
        "AllowShortLambdasOnASingleLine: None\nAllowShortFunctionsOnASingleLine: None\n"
        "PointerAlignment: Left\n"
        "Cpp11BracedListStyle: false\nSpaceBeforeCpp11BracedList: true\n"
        "AlignConsecutiveAssignments: true\n"_str,
        "void wait(){auto waited=state->work_available.wait_timeout_while("
        "fields,fields->keep_alive,[](const PoolFields& value){"
        "return value.queued==usize()&&value.accepting;});}\n"
        "void configure(){auto values=Data{.foo=first_argument_for_the_example,"
        ".description=second_argument_for_the_example,.other=third_argument_for_the_example,};}\n"_str,
        "void wait() {\n    auto waited = state->work_available.wait_timeout_while(\n"
        "        fields, fields->keep_alive, [](const PoolFields& value) {\n"
        "            return value.queued == usize() && value.accepting;\n        });\n}\n"
        "void configure() {\n    auto values = Data {\n"
        "        .foo         = first_argument_for_the_example,\n"
        "        .description = second_argument_for_the_example,\n"
        "        .other       = third_argument_for_the_example,\n    };\n}\n"_str,
    });
}

TEST(BuiltinFormat, ChoosesTheBreakInNestedCallsAndBracedArguments) {
    expect_style_output({
        "BasedOnStyle: LLVM\nIndentWidth: 4\nColumnLimit: 85\nAlignAfterOpenBracket: Align\n"
        "BinPackArguments: false\nCpp11BracedListStyle: false\n"
        "SpaceBeforeCpp11BracedList: true\nAllowShortFunctionsOnASingleLine: None\n"_str,
        "auto wrap(){return Wrapper{Storage::set<OperationKind::Transmission>("
        "NativeMessage{pointer})};}\n"_str,
        "auto wrap() {\n    return Wrapper { Storage::set<OperationKind::Transmission>(\n"
        "        NativeMessage { pointer }) };\n}\n"_str,
    });
    expect_style_output({
        "BasedOnStyle: LLVM\nIndentWidth: 4\nColumnLimit: 100\nAlignAfterOpenBracket: Align\n"
        "BinPackArguments: false\nAllowShortFunctionsOnASingleLine: None\n"_str,
        "auto create(){[[unsafe]] {return PollEventOwner::from_raw("
        "RawPollEventOwner::from_raw_parts(rstd::move(owned).into_raw().into_raw(),"
        "rstd::addressof(COMPLETION_SOURCE_OWNER_VTABLE)));}}\n"_str,
        "auto create() {\n    [[unsafe]] {\n        return PollEventOwner::from_raw(\n"
        "            RawPollEventOwner::from_raw_parts(rstd::move(owned).into_raw().into_raw(),\n"
        "                                              "
        "rstd::addressof(COMPLETION_SOURCE_OWNER_VTABLE)));\n"
        "    }\n}\n"_str,
    });
}

TEST(BuiltinFormat, ChoosesOuterArgumentAndInitializerBreaksBeforeInnerCalls) {
    expect_style_output({
        "BasedOnStyle: LLVM\nIndentWidth: 4\nColumnLimit: 100\nAlignAfterOpenBracket: Align\n"
        "BinPackArguments: false\nCpp11BracedListStyle: false\n"
        "SpaceBeforeCpp11BracedList: true\n"_str,
        "auto from_initialized(mut_ref<u8[]> bytes)->BorrowedBuf{[[unsafe]]{"
        "return BorrowedBuf(mut_ref<MaybeUninit<byte>[]>::from_bytes(bytes.as_byte_ptr(),"
        "bytes.len()),bytes.len());}}\n"
        "auto make_calendar(){return Ok(CalendarDate{i32(civil.year),"
        "Month(static_cast<Month::Value>(civil.month)),u8(civil.day)});}\n"
        "auto build_message(){return Ok(IoOperation{IoOperationArc::make("
        "source.clone(),rstd::move(data),rstd::move(message))});}\n"
        "auto adopt(){return Ok(tuple<OwnedSocket, SocketAddr>{"
        "rstd::move(owned),rstd::move(addr).unwrap_unchecked()});}\n"_str,
        R"cpp(auto from_initialized(mut_ref<u8[]> bytes) -> BorrowedBuf {
    [[unsafe]] {
        return BorrowedBuf(
            mut_ref<MaybeUninit<byte>[]>::from_bytes(bytes.as_byte_ptr(), bytes.len()),
            bytes.len());
    }
}
auto make_calendar() {
    return Ok(CalendarDate {
        i32(civil.year), Month(static_cast<Month::Value>(civil.month)), u8(civil.day) });
}
auto build_message() {
    return Ok(IoOperation {
        IoOperationArc::make(source.clone(), rstd::move(data), rstd::move(message)) });
}
auto adopt() {
    return Ok(
        tuple<OwnedSocket, SocketAddr> { rstd::move(owned), rstd::move(addr).unwrap_unchecked() });
}
)cpp"_str,
    });
}

TEST(BuiltinFormat, WrapsReturnedExpressionsBeforeSplittingTheirOperands) {
    expect_style_output({
        "BasedOnStyle: LLVM\nIndentWidth: 4\nColumnLimit: 100\nAlignAfterOpenBracket: Align\n"
        "BinPackArguments: false\nAlignOperands: true\nSpaceAfterLogicalNot: true\n"_str,
        "struct Queue{auto is_empty()const noexcept->bool{return !state_||"
        "state_->read.load(Ordering::Acquire)==state_->write.load(Ordering::Relaxed);}"
        "auto is_full()const noexcept->bool{return state_&&"
        "opposite_cursor(state_->write.load(Ordering::Relaxed),state_->capacity)=="
        "state_->read.load(Ordering::Acquire);}"
        "constexpr auto days_since_unix_epoch()const noexcept->i64{return "
        "*days_from_calendar_date(year_,Month::January,u8(1))+i64(ordinal_.to_primitive())-i64(1);}};\n"_str,
        R"cpp(struct Queue {
    auto is_empty() const noexcept -> bool {
        return ! state_ ||
               state_->read.load(Ordering::Acquire) == state_->write.load(Ordering::Relaxed);
    }
    auto is_full() const noexcept -> bool {
        return state_ && opposite_cursor(state_->write.load(Ordering::Relaxed), state_->capacity) ==
                             state_->read.load(Ordering::Acquire);
    }
    constexpr auto days_since_unix_epoch() const noexcept -> i64 {
        return *days_from_calendar_date(year_, Month::January, u8(1)) +
               i64(ordinal_.to_primitive()) - i64(1);
    }
};
)cpp"_str,
    });
}

TEST(BuiltinFormat, AnchorsNestedDesignatorsAndKeepsNamespaceAliasesSeparate) {
    expect_style_output({
        "BasedOnStyle: LLVM\nIndentWidth: 4\nColumnLimit: 100\nAlignAfterOpenBracket: Align\n"
        "PointerAlignment: Left\nAlignConsecutiveDeclarations: true\n"
        "Cpp11BracedListStyle: false\nSpaceBeforeCpp11BracedList: true\n"_str,
        "namespace socket=rstd::sys::socket;inline auto "
        "stream_is_error_kind(rstd::io::Error const&error,rstd::io::ErrorKind kind)->bool{"
        "return error.kind()==kind;}\n"
        "struct Builder{static auto make()->Builder{"
        "return {.d={.name{},.stack_size{},.no_hooks=false,}};}};\n"_str,
        R"cpp(namespace socket = rstd::sys::socket;
inline auto stream_is_error_kind(rstd::io::Error const& error, rstd::io::ErrorKind kind) -> bool {
    return error.kind() == kind;
}
struct Builder {
    static auto make() -> Builder {
        return { .d = {
                     .name {},
                     .stack_size {},
                     .no_hooks = false,
                 } };
    }
};
)cpp"_str,
    });
}

TEST(BuiltinFormat, WrapsConditionCallsAndOperatorsAtTheirOwnBoundaries) {
    expect_style_output({
        "BasedOnStyle: LLVM\nIndentWidth: 4\nColumnLimit: 100\n"
        "AlignAfterOpenBracket: Align\nBinPackArguments: false\nAlignOperands: true\n"
        "SpaceAfterLogicalNot: true\n"_str,
        R"cpp(auto inspect() {
    if (ready) {
        for (auto index = usize(); index < env_actions_.len(); ++index) {
            if (sys::process_impl::environment_keys_equal(env_actions_[index].key.as_os_str(), key)) {
                return result;
            }
        }
    }
    for (auto support : directories) {
        if (support != nil && ! receive(context, AppleDirectory::ApplicationSupport, support.fileSystemRepresentation))
            return false;
    }
}

auto pointer_range() {
    if (ready) {
        [[unsafe]] {
            auto before = slice<u8>::from_raw_parts(bytes.as_raw_ptr() + (index - length).to_primitive(), length);
            return before;
        }
    }
}

auto format_value(Formatter& f, const Address& a) {
    return a.is_ipv6() ? f.write_fmt(fmt::Arguments::make("]:{}", a.port())) : f.write_fmt(fmt::Arguments::make(":{}", a.port()));
}
)cpp"_str,
        R"cpp(auto inspect() {
    if (ready) {
        for (auto index = usize(); index < env_actions_.len(); ++index) {
            if (sys::process_impl::environment_keys_equal(env_actions_[index].key.as_os_str(),
                                                          key)) {
                return result;
            }
        }
    }
    for (auto support : directories) {
        if (support != nil && ! receive(context,
                                        AppleDirectory::ApplicationSupport,
                                        support.fileSystemRepresentation))
            return false;
    }
}

auto pointer_range() {
    if (ready) {
        [[unsafe]] {
            auto before = slice<u8>::from_raw_parts(
                bytes.as_raw_ptr() + (index - length).to_primitive(), length);
            return before;
        }
    }
}

auto format_value(Formatter &f, const Address &a) {
    return a.is_ipv6() ? f.write_fmt(fmt::Arguments::make("]:{}", a.port()))
                       : f.write_fmt(fmt::Arguments::make(":{}", a.port()));
}
)cpp"_str,
    });
}

TEST(BuiltinFormat, KeepsNestedArgumentPairsAndReturnedMemberChainsAligned) {
    expect_style_output({
        "BasedOnStyle: LLVM\nIndentWidth: 4\nColumnLimit: 100\n"
        "AlignAfterOpenBracket: Align\nBinPackArguments: false\n"
        "AllowShortFunctionsOnASingleLine: InlineOnly\n"_str,
        R"cpp(auto create() {
    [[unsafe]] {
        return FacilityEndpoint::from_raw(id, RawFacilityEndpoint::from_raw_parts(rstd::move(owned).into_raw().into_raw(), executor_endpoint_vtable<E>()));
    }
}

struct Owner {
    auto take_operation_owner() -> PollEventOwner {
        return rstd::move(m_storage.as<PollCommandKind::SubmitOperation>().owner.as<OperationOwnerTag::Attached>());
    }
};
)cpp"_str,
        R"cpp(auto create() {
    [[unsafe]] {
        return FacilityEndpoint::from_raw(
            id,
            RawFacilityEndpoint::from_raw_parts(rstd::move(owned).into_raw().into_raw(),
                                                executor_endpoint_vtable<E>()));
    }
}

struct Owner {
    auto take_operation_owner() -> PollEventOwner {
        return rstd::move(m_storage.as<PollCommandKind::SubmitOperation>()
                              .owner.as<OperationOwnerTag::Attached>());
    }
};
)cpp"_str,
    });
}

TEST(BuiltinFormat, CountsEmptyConstructorBodiesWhenPackingInitializers) {
    expect_style_output({
        "BasedOnStyle: LLVM\nIndentWidth: 4\nColumnLimit: 100\n"
        "AlignAfterOpenBracket: Align\nBinPackArguments: false\n"
        "AllowShortFunctionsOnASingleLine: InlineOnly\n"
        "ConstructorInitializerAllOnOneLineOrOnePerLine: true\n"
        "SpaceBeforeCtorInitializerColon: false\n"_str,
        R"cpp(struct RegistrationDeregisterFuture {
    RegistrationDeregisterFuture(RegistrationDeregisterFuture&& other) noexcept :m_state(rstd::move(other.m_state)), m_completed(rstd::exchange(other.m_completed,true)){}
};
)cpp"_str,
        R"cpp(struct RegistrationDeregisterFuture {
    RegistrationDeregisterFuture(RegistrationDeregisterFuture &&other) noexcept
        : m_state(rstd::move(other.m_state)),
          m_completed(rstd::exchange(other.m_completed, true)) {}
};
)cpp"_str,
    });
}

TEST(BuiltinFormat, PacksFlatCommaTerminatedArraysInColumns) {
    expect_style_output({
        "BasedOnStyle: LLVM\nIndentWidth: 4\nColumnLimit: 100\n"
        "AlignAfterOpenBracket: Align\nBinPackArguments: false\n"
        "Cpp11BracedListStyle: false\nSpaceBeforeCpp11BracedList: true\n"_str,
        R"cpp(void verify() {
    constexpr rstd::uint8_t required[] = {libc::IORING_OP_READ, libc::IORING_OP_WRITE, libc::IORING_OP_RECV, libc::IORING_OP_SEND, libc::IORING_OP_CONNECT, libc::IORING_OP_ACCEPT, libc::IORING_OP_ASYNC_CANCEL, libc::IORING_OP_RECVMSG, libc::IORING_OP_SENDMSG, };
}
)cpp"_str,
        R"cpp(void verify() {
    constexpr rstd::uint8_t required[] = {
        libc::IORING_OP_READ,         libc::IORING_OP_WRITE,   libc::IORING_OP_RECV,
        libc::IORING_OP_SEND,         libc::IORING_OP_CONNECT, libc::IORING_OP_ACCEPT,
        libc::IORING_OP_ASYNC_CANCEL, libc::IORING_OP_RECVMSG, libc::IORING_OP_SENDMSG,
    };
}
)cpp"_str,
    });
}

TEST(BuiltinFormat, AlignsFunctionHeadersWithoutPaddingRecordForwardDeclarations) {
    expect_style_output({
        "BasedOnStyle: LLVM\nIndentWidth: 4\nAlignConsecutiveDeclarations: true\n"
        "AllowShortFunctionsOnASingleLine: None\n"_str,
        "class C;struct Longer;static int count=1;auto get()->int{return count;}\n"_str,
        "class C;\nstruct Longer;\nstatic int count = 1;\n"
        "auto       get() -> int {\n    return count;\n}\n"_str,
    });
}

TEST(BuiltinFormat, ComparesBreaksAcrossNestedArgumentLists) {
    expect_style_output({
        "BasedOnStyle: LLVM\nIndentWidth: 4\nColumnLimit: 100\nAlignAfterOpenBracket: Align\n"
        "BinPackArguments: false\nCpp11BracedListStyle: false\n"
        "SpaceBeforeCpp11BracedList: true\n"_str,
        "void notify(){if(pending){finish_completion_source_release(state,"
        "Some(rstd::io::error::Error::from_kind("
        "rstd::io::error::ErrorKind{rstd::io::error::ErrorKind::NotConnected})));}}\n"
        "void store(){if(pending){store_io_operation_error(state,"
        "rstd::io::error::Error::from_kind("
        "rstd::io::error::ErrorKind{rstd::io::error::ErrorKind::InvalidInput}));}}\n"_str,
        R"cpp(void notify() {
    if (pending) {
        finish_completion_source_release(
            state,
            Some(rstd::io::error::Error::from_kind(
                rstd::io::error::ErrorKind { rstd::io::error::ErrorKind::NotConnected })));
    }
}
void store() {
    if (pending) {
        store_io_operation_error(state,
                                 rstd::io::error::Error::from_kind(rstd::io::error::ErrorKind {
                                     rstd::io::error::ErrorKind::InvalidInput }));
    }
}
)cpp"_str,
    });
}

TEST(BuiltinFormat, AlignsParametersAndHangingDesignators) {
    expect_style_output({
        "BasedOnStyle: LLVM\nIndentWidth: 4\nColumnLimit: 100\nAlignAfterOpenBracket: Align\n"
        "BinPackArguments: false\nBinPackParameters: OnePerLine\n"
        "AllowAllParametersOfDeclarationOnNextLine: false\nPointerAlignment: Left\n"
        "Cpp11BracedListStyle: false\nSpaceBeforeCpp11BracedList: true\n"
        "AlignConsecutiveDeclarations: true\nAlignConsecutiveAssignments: true\n"_str,
        "struct Capture{static auto from(Task& task)->Capture;auto id()const noexcept->Id;"
        "void state(State state,bool terminal=false,size_t worker=~size_t(0),"
        "bool external=false)const;void cancel()const;};\n"
        "auto config()->Config{return "
        "Config{.enable_io=false,.blocking_thread_pool=standard_options,"
        ".enable_tracing_for_all_tasks=true};}\n"_str,
        R"cpp(struct Capture {
    static auto from(Task& task) -> Capture;
    auto        id() const noexcept -> Id;
    void        state(State  state,
                      bool   terminal = false,
                      size_t worker   = ~size_t(0),
                      bool   external = false) const;
    void        cancel() const;
};
auto config() -> Config {
    return Config { .enable_io                    = false,
                    .blocking_thread_pool         = standard_options,
                    .enable_tracing_for_all_tasks = true };
}
)cpp"_str,
    });
}

TEST(BuiltinFormat, CountsDeclarationSuffixWhenPackingParameters) {
    expect_style_output({
        "BasedOnStyle: LLVM\nIndentWidth: 4\nColumnLimit: 100\nAlignAfterOpenBracket: Align\n"
        "AllowAllParametersOfDeclarationOnNextLine: true\nBinPackParameters: OnePerLine\n"
        "PointerAlignment: Left\nAlignConsecutiveDeclarations: true\n"
        "AlignConsecutiveAssignments: true\n"_str,
        "struct Capture{static auto from(Task& task)->Capture;auto id()const noexcept->Id;"
        "void state(State state,bool terminal=false,size_t worker=~size_t(0),"
        "bool external=false)const;void cancel()const;};\n"_str,
        R"cpp(struct Capture {
    static auto from(Task& task) -> Capture;
    auto        id() const noexcept -> Id;
    void        state(State  state,
                      bool   terminal = false,
                      size_t worker   = ~size_t(0),
                      bool   external = false) const;
    void        cancel() const;
};
)cpp"_str,
    });
}

TEST(BuiltinFormat, WrapsCommaTerminatedInitializersInArgumentLists) {
    expect_style_output({
        "BasedOnStyle: LLVM\nIndentWidth: 4\nColumnLimit: 100\nAlignAfterOpenBracket: Align\n"
        "BinPackArguments: false\nCpp11BracedListStyle: false\n"
        "SpaceBeforeCpp11BracedList: true\n"_str,
        "void apply(){consume(Payload{first,second,},options);consume({first,second,},options);"
        "consume(options,Payload{first,second,});consume(Payload{first,second,});}\n"_str,
        R"cpp(void apply() {
    consume(
        Payload {
            first,
            second,
        },
        options);
    consume(
        {
            first,
            second,
        },
        options);
    consume(options,
            Payload {
                first,
                second,
            });
    consume(Payload {
        first,
        second,
    });
}
)cpp"_str,
    });
}

TEST(BuiltinFormat, KeepsClosingDelimitersWithPackedInitializerArguments) {
    expect_style_output({
        "BasedOnStyle: LLVM\nIndentWidth: 4\nColumnLimit: 100\nAlignAfterOpenBracket: Align\n"
        "BinPackArguments: false\nCpp11BracedListStyle: false\n"
        "SpaceBeforeCpp11BracedList: true\n"_str,
        "auto prepare()->PollOperation{return PollOperation{PollSourceKind::Socket,fd,"
        "Storage::with<PollOperationKind::Accept>(Accept{accepted_fd,address,address_buffer,"
        "address_buffer_len})};}\n"_str,
        R"cpp(auto prepare() -> PollOperation {
    return PollOperation { PollSourceKind::Socket,
                           fd,
                           Storage::with<PollOperationKind::Accept>(Accept {
                               accepted_fd, address, address_buffer, address_buffer_len }) };
}
)cpp"_str,
    });
}

TEST(BuiltinFormat, AlignsSimpleConditionalBranchesWithinTheColumnLimit) {
    constexpr auto source =
        "value_t select(){return is_eligible_for_treatment?compute_primary_value():"
        "compute_alternative_value();}\n"_str;
    expect_style_output({
        "BasedOnStyle: LLVM\nIndentWidth: 4\nColumnLimit: 75\n"
        "AllowShortFunctionsOnASingleLine: None\n"_str,
        source,
        "value_t select() {\n    return is_eligible_for_treatment ? compute_primary_value()\n"
        "                                     : compute_alternative_value();\n}\n"_str,
    });
    expect_style_output({
        "BasedOnStyle: LLVM\nIndentWidth: 4\nColumnLimit: 55\n"
        "AllowShortFunctionsOnASingleLine: None\n"_str,
        source,
        "value_t select() {\n    return is_eligible_for_treatment\n"
        "               ? compute_primary_value()\n"
        "               : compute_alternative_value();\n}\n"_str,
    });
}

TEST(BuiltinFormat, FormatsLeadingAndTrailingConstraintsOnDeclarations) {
    expect_style_output({
        "BasedOnStyle: LLVM\nIndentWidth: 4\nColumnLimit: 100\nPointerAlignment: Left\n"
        "SpaceAfterTemplateKeyword: false\nBreakTemplateDeclarations: Yes\n"
        "AllowShortFunctionsOnASingleLine: None\n"_str,
        "template<typename T>requires Eligible<T> struct Wrapper{void run(T*value){call(value);}};"
        "template<typename T>auto collect(const T&value)->int "
        "requires requires(const T&item){ item.get(); }{return value.get();}"
        "void next(int*p){call(p);}\n"_str,
        "template<typename T>\n    requires Eligible<T>\nstruct Wrapper {\n"
        "    void run(T* value) {\n        call(value);\n    }\n};\n"
        "template<typename T>\nauto collect(const T& value) -> int\n"
        "    requires requires(const T& item) { item.get(); }\n"
        "{\n    return value.get();\n}\nvoid next(int* p) {\n    call(p);\n}\n"_str,
    });
}

TEST(BuiltinFormat, FormatsPointerDeclaratorsAndPlacementNew) {
    expect_style_output({
        "BasedOnStyle: LLVM\nIndentWidth: 4\nPointerAlignment: Left\n"
        "AllowShortFunctionsOnASingleLine: None\n"_str,
        "struct Callbacks{void(*call)(void*);using Fn=void(*)(void*);};"
        "void use(){callback(*fn)(1);auto*p=::new(mem)Type;}\n"_str,
        "struct Callbacks {\n    void (*call)(void*);\n    using Fn = void (*)(void*);\n};\n"
        "void use() {\n    callback(*fn)(1);\n    auto* p = ::new (mem) Type;\n}\n"_str,
    });
}

TEST(BuiltinFormat, FormatsMembersAfterMacrosAndWrapsAttributedConstructors) {
    expect_style_output({
        "BasedOnStyle: LLVM\nIndentWidth: 4\nColumnLimit: 100\nPointerAlignment: Left\n"
        "BreakAfterAttributes: Always\nAllowShortFunctionsOnASingleLine: InlineOnly\n"
        "ConstructorInitializerAllOnOneLineOrOnePerLine: true\n"
        "SpaceBeforeCtorInitializerColon: false\n"_str,
        R"cpp(struct LongCompletionHandle{
    USE_TRAIT(LongCompletionHandle)

    /// Acquire a lock.
auto lock()->Lock{return {};}
explicit LongCompletionHandle(AnExcessivelyLongIncomingStateWithSomeName value):state(rstd::move(value)){}
[[unsafe]] LongCompletionHandle(sys_mutex_t*l,T*d):m_lock(l),m_data(d){m_lock->lock();}
[[unsafe]] static auto from_raw(RawFacilityJob job)->FacilityJob{return FacilityJob(job);}
operator ref<Path>()const noexcept [[clang::lifetimebound]] {return as_path();}
};
)cpp"_str,
        R"cpp(struct LongCompletionHandle {
    USE_TRAIT(LongCompletionHandle)

    /// Acquire a lock.
    auto lock() -> Lock { return {}; }
    explicit LongCompletionHandle(AnExcessivelyLongIncomingStateWithSomeName value)
        : state(rstd::move(value)) {}
    [[unsafe]]
    LongCompletionHandle(sys_mutex_t* l, T* d)
        : m_lock(l), m_data(d) {
        m_lock->lock();
    }
    [[unsafe]]
    static auto from_raw(RawFacilityJob job) -> FacilityJob {
        return FacilityJob(job);
    }
    operator ref<Path>() const noexcept [[clang::lifetimebound]] { return as_path(); }
};
)cpp"_str,
    });
}

TEST(BuiltinFormat, KeepsBracedPlacementNewAndRefQualifiedReturnTypesAttached) {
    expect_style_output({
        "BasedOnStyle: LLVM\nIndentWidth: 4\nColumnLimit: 100\nAlignAfterOpenBracket: Align\n"
        "BinPackParameters: OnePerLine\nAllowAllParametersOfDeclarationOnNextLine: false\n"
        "AlignConsecutiveDeclarations: true\nPointerAlignment: Left\n"
        "Cpp11BracedListStyle: false\nSpaceBeforeCpp11BracedList: true\n"_str,
        "auto UdpSocketBuilder::bind(SocketAddr address,UdpSocketOptions options)"
        "&&->io::Result<UdpSocket>{return create_socket();}\n"
        "void create(){auto*ptr=storage.as_ptr();"
        "::new(ptr) Inner{.name{rstd::move(thread_name)},.id{id},.parker{}};}\n"_str,
        R"cpp(auto UdpSocketBuilder::bind(SocketAddr       address,
                            UdpSocketOptions options) && -> io::Result<UdpSocket> {
    return create_socket();
}
void create() {
    auto* ptr = storage.as_ptr();
    ::new (ptr) Inner { .name { rstd::move(thread_name) }, .id { id }, .parker {} };
}
)cpp"_str,
    });
}

TEST(BuiltinFormat, WrapsNestedCallsAndReturnedMemberChains) {
    expect_style_output({
        "BasedOnStyle: LLVM\nIndentWidth: 4\nColumnLimit: 100\nAlignAfterOpenBracket: Align\n"
        "BinPackArguments: false\nCpp11BracedListStyle: false\n"
        "SpaceBeforeCpp11BracedList: true\n"_str,
        "auto build_task(){return TaskAction::schedule("
        "ScheduleTicket{rstd::move(task),state.owner_worker,state.schedule_generation});}\n"
        "auto socket_v6(){return Ok(UdpSocketBuilder("
        "rstd_try(socket::udp(SocketAddr::ipv6(Ipv6Addr::loopback(),u16())))));}\n"
        "auto current(){return packet.get_mut()"
        ".expect(\"threads should not terminate unexpectedly\"_str)->result.take().unwrap();}\n"_str,
        R"cpp(auto build_task() {
    return TaskAction::schedule(
        ScheduleTicket { rstd::move(task), state.owner_worker, state.schedule_generation });
}
auto socket_v6() {
    return Ok(
        UdpSocketBuilder(rstd_try(socket::udp(SocketAddr::ipv6(Ipv6Addr::loopback(), u16())))));
}
auto current() {
    return packet.get_mut()
        .expect("threads should not terminate unexpectedly"_str)
        ->result.take()
        .unwrap();
}
)cpp"_str,
    });
}

TEST(BuiltinFormat, AlignsMultilineConstraintOperands) {
    expect_style_output({
        "BasedOnStyle: LLVM\nIndentWidth: 4\nColumnLimit: 100\n"
        "SpaceAfterTemplateKeyword: false\nBreakTemplateDeclarations: Yes\n"
        "AllowShortFunctionsOnASingleLine: InlineOnly\n"_str,
        "template<typename A>concept FutureInput = requires { typename future::future_output_t<A>; "
        "} "
        "&& Impled<mtp::rm_cvf<A>, future::Future<future::future_output_t<A>>>;"
        "template<class T>requires CompatibleWithType<T, expected_result_type, "
        "alternative_result_type> && EligibleForConversion<T, result_type>\n"
        "struct Wrapper{template<class U>void store(U value){data.insert(move(value).take());}};\n"_str,
        "template<typename A>\n"
        "concept FutureInput = requires { typename future::future_output_t<A>; } &&\n"
        "                      Impled<mtp::rm_cvf<A>, "
        "future::Future<future::future_output_t<A>>>;\n"
        "template<class T>\n"
        "    requires CompatibleWithType<T, expected_result_type, alternative_result_type> &&\n"
        "             EligibleForConversion<T, result_type>\n"
        "struct Wrapper {\n"
        "    template<class U>\n"
        "    void store(U value) {\n"
        "        data.insert(move(value).take());\n"
        "    }\n};\n"_str,
    });
}

TEST(BuiltinFormat, RecognizesLinkageDeclarationsAndTypeOperands) {
    expect_style_output({
        "IndentWidth: 4\nPointerAlignment: Left\nAlignConsecutiveDeclarations: true\n"
        "AlignConsecutiveAssignments: true\nAllowShortLambdasOnASingleLine: None\n"_str,
        "void set_callback(){auto callback=+[](void*context){handle(context);};}\n"
        "extern \"C\" auto call(void*data,Other&arg)->int;\n"
        "extern \"C\" void* start(void*ptr) noexcept;\n"
        "decltype(auto) status=query();\nauto alignment=alignof(void*);\n"
        "auto value=sizeof(index*width);\n"_str,
        "void set_callback() {\n"
        "    auto callback = +[](void* context) {\n"
        "        handle(context);\n"
        "    };\n}\n"
        "extern \"C\" auto  call(void* data, Other& arg) -> int;\n"
        "extern \"C\" void* start(void* ptr) noexcept;\n"
        "decltype(auto)   status    = query();\n"
        "auto             alignment = alignof(void*);\n"
        "auto             value     = sizeof(index * width);\n"_str,
    });
}

TEST(BuiltinFormat, KeepsAlignmentWithinTheUnbracedStatementIndent) {
    expect_style_output({
        "IndentWidth: 4\nColumnLimit: 100\nAlignConsecutiveAssignments: true\n"
        "AlignConsecutiveDeclarations: true\nAllowShortIfStatementsOnASingleLine: true\n"
        "AllowShortLoopsOnASingleLine: true\n"_str,
        "struct Names {Type a,b,c; LongType d; int e,f;};\n"
        "void run(bool ready){for(auto item:items)if(item)return;"
        "if(ready)a_very_long_name_to_force_the_assignment_on_another_line="
        "make_the_value_to_test_alignment();b=1;ccc=2;}\n"_str,
        "struct Names {\n    Type     a, b, c;\n    LongType d;\n    int      e, f;\n};\n"
        "void run(bool ready) {\n"
        "    for (auto item : items)\n"
        "        if (item) return;\n"
        "    if (ready)\n"
        "        a_very_long_name_to_force_the_assignment_on_another_line =\n"
        "            make_the_value_to_test_alignment();\n"
        "    b   = 1;\n"
        "    ccc = 2;\n}\n"_str,
    });
}

TEST(BuiltinFormat, FormatsConstructorListAroundProtectedDirectives) {
    expect_style_output({
        "IndentWidth: 4\nConstructorInitializerIndentWidth: 4\nPointerAlignment: Left\n"
        "AllowShortFunctionsOnASingleLine: InlineOnly\n"
        "BreakConstructorInitializers: BeforeColon\nPackConstructorInitializers: NextLine\n"_str,
        "Completion::Completion(Completion&& other) noexcept:\n"
        "#if ENABLE_LOG\n"
        "      log_(move( other.log_ )),\n"
        "#endif\n"
        "      registered_(other.registered_),\n"
        "completed_(other.completed_),\n"
        "status_(other.status_) {}\n"_str,
        "Completion::Completion(Completion&& other) noexcept\n"
        "    :\n"
        "#if ENABLE_LOG\n"
        "      log_(move( other.log_ )),\n"
        "#endif\n"
        "      registered_(other.registered_),\n"
        "      completed_(other.completed_),\n"
        "      status_(other.status_) {\n}\n"_str,
    });
}

TEST(BuiltinFormat, WrapsBinaryExpressionInsideOneArgument) {
    expect_style_output({
        "IndentWidth: 4\nColumnLimit: 100\nAlignAfterOpenBracket: Align\nAlignOperands: true\n"
        "AllowAllArgumentsOnNextLine: true\n"_str,
        "auto encode() -> u64 {"
        "return u64((static_cast<rstd::uint64_t>(generation.to_primitive()) << 32) "
        "| slot.to_primitive());}\n"_str,
        "auto encode() -> u64 {\n"
        "    return u64((static_cast<rstd::uint64_t>(generation.to_primitive()) << 32) |\n"
        "               slot.to_primitive());\n}\n"_str,
    });
}

TEST(BuiltinFormat, KeepsHangingBracedItemsAroundAWrappedCall) {
    expect_style_output({
        "IndentWidth: 4\nColumnLimit: 100\nPointerAlignment: Left\n"
        "AlignAfterOpenBracket: Align\nBinPackArguments: false\n"
        "AllowAllArgumentsOnNextLine: true\n"
        "Cpp11BracedListStyle: false\nSpaceBeforeCpp11BracedList: true\n"_str,
        "auto recv(Fd fd,void* message)->PollOperation {"
        "return PollOperation {PollSourceKind::Socket,fd,"
        "Storage::with<PollOperationKind::RecvMessage>(NativeMessage {message})};}\n"_str,
        "auto recv(Fd fd, void* message) -> PollOperation {\n"
        "    return PollOperation { PollSourceKind::Socket,\n"
        "                           fd,\n"
        "                           Storage::with<PollOperationKind::RecvMessage>(\n"
        "                               NativeMessage { message }) };\n}\n"_str,
    });
}

TEST(BuiltinFormat, MovesConditionalArgumentToFitBothBranches) {
    expect_style_output({
        "IndentWidth: 4\nColumnLimit: 100\nAlignAfterOpenBracket: Align\n"
        "AlignOperands: true\nBinPackArguments: false\nBreakBeforeTernaryOperators: true\n"_str,
        "auto write(Source source,Buffer buffer){[[unsafe]]{"
        "return attach_source(source.kind()==CompletionSourceKind::Socket"
        "?PollOperation::write_socket(source.as_raw_fd(),buffer.data(),buffer.len())"
        ":PollOperation::write(source.as_raw_fd(),buffer.data(),buffer.len()));}}\n"_str,
        "auto write(Source source, Buffer buffer) {\n"
        "    [[unsafe]] {\n"
        "        return attach_source(\n"
        "            source.kind() == CompletionSourceKind::Socket\n"
        "                ? PollOperation::write_socket(source.as_raw_fd(), buffer.data(), "
        "buffer.len())\n"
        "                : PollOperation::write(source.as_raw_fd(), buffer.data(), "
        "buffer.len()));\n"
        "    }\n}\n"_str,
    });
}

TEST(BuiltinFormat, AlignsLocalTemplateDeclarationsAndCastAssignments) {
    expect_style_output({
        "IndentWidth: 4\nPointerAlignment: Left\n"
        "AlignConsecutiveAssignments: true\nAlignConsecutiveDeclarations: true\n"_str,
        "void declarations(){Option<FrameAllocatorRef> submit_allocator;"
        "bool wake=false;usize next_generation{};"
        "static_cast<Status&>(out)=status_from(value);out.next_cursor=after;}\n"_str,
        "void declarations() {\n"
        "    Option<FrameAllocatorRef> submit_allocator;\n"
        "    bool                      wake = false;\n"
        "    usize                     next_generation{};\n"
        "    static_cast<Status&>(out) = status_from(value);\n"
        "    out.next_cursor           = after;\n}\n"_str,
    });
}

TEST(BuiltinFormat, KeepsShortMemberBodiesWithCallsAndTemplateInitializers) {
    expect_style_output({
        "IndentWidth: 4\nAllowShortFunctionsOnASingleLine: InlineOnly\n"
        "Cpp11BracedListStyle: false\nSpaceBeforeCpp11BracedList: true\n"_str,
        "struct Nested{auto call(){return (*callback)();}"
        "auto lock()const->MutexLock<T>{return MutexLock<T>{state.clone()};}};\n"_str,
        "struct Nested {\n"
        "    auto call() { return (*callback)(); }\n"
        "    auto lock() const -> MutexLock<T> { return MutexLock<T> { state.clone() }; }\n};\n"_str,
    });
}

TEST(BuiltinFormat, LimitsShortCaseLabelsToTwoStatements) {
    expect_style_output({
        "IndentWidth: 4\nAllowShortCaseLabelsOnASingleLine: true\nIndentCaseLabels: false\n"_str,
        "void cases(int value){switch(value){case 0:run();break;"
        "case 1:run();wait();break;case 2:run();return;default:return;}}\n"_str,
        "void cases(int value) {\n    switch (value) {\n"
        "    case 0: run(); break;\n"
        "    case 1:\n        run();\n        wait();\n        break;\n"
        "    case 2: run(); return;\n"
        "    default: return;\n    }\n}\n"_str,
    });
}

TEST(BuiltinFormat, KeepsParameterAttributesAndLambdaOperatorsInline) {
    expect_style_output({
        "IndentWidth: 4\nPointerAlignment: Left\nBreakAfterAttributes: Always\n"
        "AllowShortLambdasOnASingleLine: None\n"_str,
        "[[nodiscard]] auto query([[maybe_unused]]int key,int other)->bool;\n"
        "void set_callback(){auto callback=+[](void*context){handle(context);};"
        "auto fallback=object+[](void*context){handle(context);};}\n"_str,
        "[[nodiscard]]\nauto query([[maybe_unused]] int key, int other) -> bool;\n"
        "void set_callback() {\n"
        "    auto callback = +[](void* context) {\n        handle(context);\n    };\n"
        "    auto fallback = object + [](void* context) {\n        handle(context);\n    };\n"
        "}\n"_str,
    });
}

TEST(BuiltinFormat, WrapsCompleteNestedArgumentsTogether) {
    expect_style_output({
        "BasedOnStyle: LLVM\nIndentWidth: 4\nColumnLimit: 100\nBinPackArguments: false\n"
        "AlignAfterOpenBracket: Align\nAlignOperands: true\nCpp11BracedListStyle: false\n"
        "SpaceBeforeCpp11BracedList: true\nAllowShortFunctionsOnASingleLine: None\n"_str,
        "auto accepted(){return FacilityCompletionSubmitResult::accepted("
        "make_io_operation_cancellation(m_state,identity));}\n"
        "auto error(){return Some(Error::from_raw_os_error("
        "i32(error==libc::ERROR_IO_PENDING?libc::GetLastError():error)));}\n"
        "auto timer(){return PollCommand{Storage::with<PollCommandKind::ArmTimer>("
        "ArmTimer{key,deadline,rstd::move(owner)})};}\n"_str,
        "auto accepted() {\n"
        "    return FacilityCompletionSubmitResult::accepted(\n"
        "        make_io_operation_cancellation(m_state, identity));\n}\n"
        "auto error() {\n"
        "    return Some(Error::from_raw_os_error(\n"
        "        i32(error == libc::ERROR_IO_PENDING ? libc::GetLastError() : error)));\n}\n"
        "auto timer() {\n"
        "    return PollCommand { Storage::with<PollCommandKind::ArmTimer>(\n"
        "        ArmTimer { key, deadline, rstd::move(owner) }) };\n}\n"_str,
    });
}

TEST(BuiltinFormat, WrapsLogicalCallOperandAndOverwideAssignment) {
    expect_style_output({
        "BasedOnStyle: LLVM\nIndentWidth: 4\nColumnLimit: 100\nBinPackArguments: false\n"
        "AlignAfterOpenBracket: Align\nAlignOperands: true\n"
        "AllowShortFunctionsOnASingleLine: None\n"_str,
        "auto finish(){return state.m_kind==PollStateKind::Active&&"
        "state.m_operations.reserve_at(key,rstd::move(owner));}\n"
        "void query(){if(ready){auto count=libc::GetFinalPathNameByHandleW(handle,"
        "wide.as_mut_ptr(),static_cast<libc::DWORD>(wide.len().to_primitive()),"
        "libc::M_FILE_NAME_NORMALIZED|libc::M_VOLUME_NAME_DOS);}}\n"_str,
        "auto finish() {\n"
        "    return state.m_kind == PollStateKind::Active &&\n"
        "           state.m_operations.reserve_at(key, rstd::move(owner));\n}\n"
        "void query() {\n    if (ready) {\n"
        "        auto count =\n"
        "            libc::GetFinalPathNameByHandleW(handle,\n"
        "                                            wide.as_mut_ptr(),\n"
        "                                            "
        "static_cast<libc::DWORD>(wide.len().to_primitive()),\n"
        "                                            libc::M_FILE_NAME_NORMALIZED | "
        "libc::M_VOLUME_NAME_DOS);\n"
        "    }\n}\n"_str,
    });
}

TEST(BuiltinFormat, AlignsHangingCallsWithSeveralArguments) {
    expect_style_output({
        "BasedOnStyle: LLVM\nIndentWidth: 4\nColumnLimit: 100\nPointerAlignment: Left\n"
        "BinPackArguments: false\nAlignAfterOpenBracket: Align\n"
        "AllowShortFunctionsOnASingleLine: None\n"_str,
        "void many(){rstd::mem::memcpy(reinterpret_cast<byte*>(memory)+"
        "__builtin_offsetof(Info,FileName),name.as_ptr(),usize(bytes));"
        "auto status=libc::NtSetInformationFile(handle.as_raw_fd(),&io_status,info,"
        "static_cast<libc::DWORD>(size),libc::M_FILE_RENAME_INFORMATION);}\n"_str,
        "void many() {\n"
        "    rstd::mem::memcpy(reinterpret_cast<byte*>(memory) + __builtin_offsetof(Info, "
        "FileName),\n"
        "                      name.as_ptr(),\n"
        "                      usize(bytes));\n"
        "    auto status = libc::NtSetInformationFile(handle.as_raw_fd(),\n"
        "                                             &io_status,\n"
        "                                             info,\n"
        "                                             static_cast<libc::DWORD>(size),\n"
        "                                             libc::M_FILE_RENAME_INFORMATION);\n}\n"_str,
    });
}

TEST(BuiltinFormat, FormatsDeclarationsAfterRecordMacrosAndConditionals) {
    expect_style_output({
        "BasedOnStyle: LLVM\nIndentWidth: 4\nAccessModifierOffset: -4\nPointerAlignment: Left\n"
        "BreakAfterAttributes: Always\nBreakTemplateDeclarations: Yes\n"
        "SpaceAfterTemplateKeyword: false\nAllowShortFunctionsOnASingleLine: None\n"_str,
        "struct [[safety::owner]] Handle{\npublic:\n    USE_TRAIT(Handle)\n"
        "    Handle(const Handle &)=delete;\n"
        "    template<typename Value>static auto make(Value && value)->Handle{return build(value);}"
        "};\n#if ENABLE_BACKEND\n    static int  backend_count;\n#endif\n"
        "auto prepare(const Command & command)->bool{return command.ready();}\n"_str,
        "struct [[safety::owner]] Handle {\npublic:\n    USE_TRAIT(Handle)\n"
        "    Handle(const Handle&) = delete;\n"
        "    template<typename Value>\n"
        "    static auto make(Value&& value) -> Handle {\n"
        "        return build(value);\n    }\n};\n"
        "#if ENABLE_BACKEND\n    static int  backend_count;\n#endif\n"
        "auto prepare(const Command& command) -> bool {\n"
        "    return command.ready();\n}\n"_str,
    });
}

TEST(BuiltinFormat, FormatsPointersAndFunctionTypeArguments) {
    expect_style_output({
        "BasedOnStyle: LLVM\nIndentWidth: 4\nPointerAlignment: Left\n"
        "AlignConsecutiveDeclarations: true\nAlignConsecutiveAssignments: true\n"_str,
        "void invoke(){invoke_once<void(State const &)>(callback,state);"
        "addrinfo* list=nullptr;Type* source=lookup();auto multiplied=a*b;}\n"_str,
        "void invoke() {\n"
        "    invoke_once<void(State const&)>(callback, state);\n"
        "    addrinfo* list       = nullptr;\n"
        "    Type*     source     = lookup();\n"
        "    auto      multiplied = a * b;\n}\n"_str,
    });
}

TEST(BuiltinFormat, AlignsMultilineDesignatedValuesAndCommentedEnumerators) {
    expect_style_output({
        "BasedOnStyle: LLVM\nIndentWidth: 4\nColumnLimit: 100\nBinPackArguments: false\n"
        "Cpp11BracedListStyle: false\nSpaceBeforeCpp11BracedList: true\n"
        "AlignConsecutiveAssignments: true\nBreakBeforeBraces: Custom\n"
        "BraceWrapping:\n  AfterEnum: true\n"_str,
        "enum class Value{NotReady=0,Busy=1,Committed=3, // documented\n"
        "Last=4,};\n"
        "auto describe(){return MetadataData{.file_type=file_type_from_mode(mode),"
        ".len=u64(stat.st_size),.permissions=u32(mode&0777u),"
        ".accessed=rstd::time::SystemTime::from_unix_time(i64(stat._RSTD_STAT_ATIM.tv_sec),"
        "u32(stat._RSTD_STAT_ATIM.tv_nsec)),.created=None(),};}\n"_str,
        "enum class Value\n{\n"
        "    NotReady  = 0,\n    Busy      = 1,\n    Committed = 3, // documented\n"
        "    Last      = 4,\n};\n"
        "auto describe() {\n    return MetadataData {\n"
        "        .file_type   = file_type_from_mode(mode),\n"
        "        .len         = u64(stat.st_size),\n"
        "        .permissions = u32(mode & 0777u),\n"
        "        .accessed    = "
        "rstd::time::SystemTime::from_unix_time(i64(stat._RSTD_STAT_ATIM.tv_sec),\n"
        "                                                              "
        "u32(stat._RSTD_STAT_ATIM.tv_nsec)),\n"
        "        .created     = None(),\n    };\n}\n"_str,
    });
}

TEST(BuiltinFormat, WrapsBinaryOperandsWithinHangingArguments) {
    expect_style_output({
        "BasedOnStyle: LLVM\nIndentWidth: 4\nColumnLimit: 100\nBinPackArguments: false\n"
        "AlignAfterOpenBracket: Align\nAlignOperands: true\nSpaceAfterLogicalNot: true\n"
        "AllowShortIfStatementsOnASingleLine: true\n"_str,
        "bool "
        "check(){flags(options,FILE_SHARE_MODE_FIRST_LONG_LONG|FILE_SHARE_MODE_SECOND_LONG_LONG|"
        "FILE_SHARE_MODE_THIRD_LONG_LONG,result);"
        "if(!checked_add(bytes,sizeof(CaptureSlot)+sizeof(Box<CaptureSlot>)+sizeof(Option<Record>)+"
        "sizeof(IndexEntry)+3*sizeof(usize)+64,count)||"
        "!checked_add(bytes,sizeof(Option<Event>),o.max_events))return false;return true;}\n"_str,
        "bool check() {\n"
        "    flags(options,\n"
        "          FILE_SHARE_MODE_FIRST_LONG_LONG | FILE_SHARE_MODE_SECOND_LONG_LONG |\n"
        "              FILE_SHARE_MODE_THIRD_LONG_LONG,\n          result);\n"
        "    if (! checked_add(bytes,\n"
        "                      sizeof(CaptureSlot) + sizeof(Box<CaptureSlot>) + "
        "sizeof(Option<Record>) +\n"
        "                          sizeof(IndexEntry) + 3 * sizeof(usize) + 64,\n"
        "                      count) ||\n"
        "        ! checked_add(bytes, sizeof(Option<Event>), o.max_events))\n"
        "        return false;\n"
        "    return true;\n}\n"_str,
    });
}

TEST(BuiltinFormat, WrapsConditionalCallArmsWithoutUnnecessaryArgumentBreaks) {
    expect_style_output({
        "BasedOnStyle: LLVM\nIndentWidth: 4\nColumnLimit: 100\nBinPackArguments: false\n"
        "AlignAfterOpenBracket: Align\nAlignOperands: true\n"_str,
        "void selected(bool active){if(active){auto rc=operation.kind()==OperationKind::Read"
        "?WSARecv(socket,&buffer,1,&transferred,&flags,&record->overlapped,nullptr)"
        ":WSASend(socket,&buffer,1,&transferred,flags,&record->overlapped,nullptr);}}\n"_str,
        "void selected(bool active) {\n    if (active) {\n"
        "        auto rc =\n"
        "            operation.kind() == OperationKind::Read\n"
        "                ? WSARecv(socket, &buffer, 1, &transferred, &flags, &record->overlapped, "
        "nullptr)\n"
        "                : WSASend(socket, &buffer, 1, &transferred, flags, &record->overlapped, "
        "nullptr);\n"
        "    }\n}\n"_str,
    });
}

TEST(BuiltinFormat, WrapsConditionalArgumentsWithTheirSiblings) {
    expect_style_output({
        "BasedOnStyle: LLVM\nIndentWidth: 4\nColumnLimit: 100\nAlignAfterOpenBracket: Align\n"
        "BinPackArguments: false\nAlignOperands: true\nBreakBeforeTernaryOperators: true\n"_str,
        "auto multicast_hops(RawSocket socket,bool ipv6,bool multicast,Value ttl)->Result{"
        "return datagram_option(socket,ipv6?IPPROTO_IPV6:IPPROTO_IP,"
        "ipv6?(multicast?IPV6_MULTICAST_HOPS:IPV6_UNICAST_HOPS)"
        ":(multicast?IP_MULTICAST_TTL:IP_TTL),static_cast<int>(ttl.to_primitive()));}\n"
        "void collect(){for(size_t i=0;i<capacity();++i){"
        "auto ok=GetQueuedCompletionStatus(port(),&transferred,&completion_key,"
        "&overlapped,i==0?timeout:0);}}\n"_str,
        R"cpp(auto multicast_hops(RawSocket socket, bool ipv6, bool multicast, Value ttl) -> Result {
    return datagram_option(socket,
                           ipv6 ? IPPROTO_IPV6 : IPPROTO_IP,
                           ipv6 ? (multicast ? IPV6_MULTICAST_HOPS : IPV6_UNICAST_HOPS)
                                : (multicast ? IP_MULTICAST_TTL : IP_TTL),
                           static_cast<int>(ttl.to_primitive()));
}
void collect() {
    for (size_t i = 0; i < capacity(); ++i) {
        auto ok = GetQueuedCompletionStatus(
            port(), &transferred, &completion_key, &overlapped, i == 0 ? timeout : 0);
    }
}
)cpp"_str,
    });
}

TEST(BuiltinFormat, KeepsConditionalChainArmsInlineWhenPaddingWouldOverflow) {
    expect_style_output({
        "BasedOnStyle: LLVM\nIndentWidth: 4\nColumnLimit: 100\n"
        "AlignOperands: true\nBreakBeforeTernaryOperators: true\n"_str,
        "void set_offsets(bool pending,bool valid){if(pending){if(valid){"
        "submission.off=operation.source_kind()==SourceKind::Socket?rstd::uint64_t():"
        "operation.offset().is_some()?operation.offset()->to_primitive():rstd::uint64_t(-1);}}}\n"_str,
        R"cpp(void set_offsets(bool pending, bool valid) {
    if (pending) {
        if (valid) {
            submission.off = operation.source_kind() == SourceKind::Socket ? rstd::uint64_t()
                             : operation.offset().is_some() ? operation.offset()->to_primitive()
                                                            : rstd::uint64_t(-1);
        }
    }
}
)cpp"_str,
    });
}

TEST(BuiltinFormat, WrapsCallsInConditionalArmsWithAnInlineQuestion) {
    expect_style_output({
        "BasedOnStyle: LLVM\nIndentWidth: 4\nColumnLimit: 100\nAlignAfterOpenBracket: Align\n"
        "BinPackArguments: false\nAlignOperands: true\nBreakBeforeTernaryOperators: true\n"
        "PointerAlignment: Left\n"_str,
        "void settle_events(){for(const auto& event:events){if(event.active()){if(event.ready()){"
        "auto completion=event.is_error()?"
        "PollCompletion::failure(IoError::from_raw_os_error(event.error()),event.flags()):"
        "PollCompletion::success(event.result(),event.flags(),rstd::move(resource));}}}}\n"_str,
        R"cpp(void settle_events() {
    for (const auto& event : events) {
        if (event.active()) {
            if (event.ready()) {
                auto completion =
                    event.is_error() ? PollCompletion::failure(
                                           IoError::from_raw_os_error(event.error()), event.flags())
                                     : PollCompletion::success(
                                           event.result(), event.flags(), rstd::move(resource));
            }
        }
    }
}
)cpp"_str,
    });
}

TEST(BuiltinFormat, WrapsEmptyRecordClosesAndKeepsEnumDeclaratorsAttached) {
    expect_style_output({
        "BasedOnStyle: LLVM\nIndentWidth: 4\nColumnLimit: 39\nBreakBeforeBraces: Custom\n"
        "BraceWrapping:\n  AfterEnum: true\n"_str,
        "struct LongerType:VeryLongBaseType{};\nenum class Error{Busy,Failed,}\ncode;\n"_str,
        "struct LongerType : VeryLongBaseType {\n};\n"
        "enum class Error\n{\n    Busy,\n    Failed,\n} code;\n"_str,
    });
}

TEST(BuiltinFormat, PreservesLiteralOperatorSuffixTokenBoundaries) {
    expect_style_output({
        "BasedOnStyle: LLVM\nIndentWidth: 4\nAllowShortFunctionsOnASingleLine: None\n"_str,
        "consteval auto operator \"\"_a(unsigned long long n)->int{return n;}\n"
        "consteval auto operator \"\" _b(unsigned long long n)->int{return n;}\n"_str,
        "consteval auto operator\"\"_a(unsigned long long n) -> int {\n    return n;\n}\n"
        "consteval auto operator\"\" _b(unsigned long long n) -> int {\n    return n;\n}\n"_str,
    });
}

TEST(BuiltinFormat, PrefersOuterTemplateSeparatorsAndFitsTheAliasOnANewLine) {
    expect_style_output({
        "BasedOnStyle: LLVM\nIndentWidth: 4\nColumnLimit: 75\nAlignAfterOpenBracket: Align\n"
        "BinPackArguments: false\n"_str,
        "using Cases=Choice<Case<Kind::Ready,Ready>,Case<Kind::Timer,Timer>,"
        "Case<Kind::Close,Close>,Case<Kind::Watch,void>>;\n"
        "using LongerName=AnExcessivelyLongTypeName<Case<Kind::FirstCustom,VeryLongPayload>,"
        "Case<Kind::SecondCustom,VeryLongPayload>>;\n"_str,
        "using Cases = Choice<Case<Kind::Ready, Ready>,\n"
        "                     Case<Kind::Timer, Timer>,\n"
        "                     Case<Kind::Close, Close>,\n"
        "                     Case<Kind::Watch, void>>;\n"
        "using LongerName =\n    AnExcessivelyLongTypeName<Case<Kind::FirstCustom, "
        "VeryLongPayload>,\n"
        "                              Case<Kind::SecondCustom, VeryLongPayload>>;\n"_str,
    });
}

TEST(BuiltinFormat, GroupsDeclarationsWithLambdaInitializersAndRightAssociatedConditionals) {
    expect_style_output({
        "BasedOnStyle: LLVM\nIndentWidth: 4\nColumnLimit: 55\n"
        "AlignConsecutiveDeclarations: true\nAlignConsecutiveAssignments: true\n"
        "AllowShortLambdasOnASingleLine: None\nAllowShortFunctionsOnASingleLine: None\n"_str,
        "constexpr auto Small=AAA;constexpr auto Other=BBB;"
        "inline const auto Longer=[]{return CCC;}();constexpr auto Following=DDD;"
        "int choose(){return check_first_condition?result_one:"
        "check_second_condition?result_two:result_three;}\n"_str,
        "constexpr auto    Small  = AAA;\nconstexpr auto    Other  = BBB;\n"
        "inline const auto Longer = [] {\n    return CCC;\n}();\n"
        "constexpr auto Following = DDD;\n"
        "int            choose() {\n"
        "    return check_first_condition    ? result_one\n"
        "           : check_second_condition ? result_two\n"
        "                                    : result_three;\n}\n"_str,
    });
}

TEST(BuiltinFormat, NormalizesReferenceAliasesAndParenthesisRoles) {
    constexpr auto        source  = "using Value=int;int f(int x){int a=(int)x;int b=(Value)x;"
                                    "if(x>0){return ((x));}return (x);}void empty(){}\n"_str;
    constexpr auto        never   = "using Value = int;\nint f(int x) {\n    int a = (int)x;\n"
                                    "    int b = (Value)x;\n    if (x > 0) {\n        return ((x));\n"
                                    "    }\n    return (x);\n}\nvoid empty() {\n}\n"_str;
    constexpr auto        all     = "using Value = int;\nint f( int x ) {\n    int a = ( int )x;\n"
                                    "    int b = ( Value )x;\n    if ( x > 0 ) {\n        return ( ( x ) );\n"
                                    "    }\n    return ( x );\n}\nvoid empty( ) {\n}\n"_str;
    const FormatStyleCase cases[] = {
        { "SpacesInParens: Custom\nSpacesInParensOptions:\n  Other: true\n"
          "  InConditionalStatements: true\n  InCStyleCasts: true\n"
          "  InEmptyParentheses: true\n  ExceptDoubleParentheses: false\n"_str,
          source,
          all },
        { "SpacesInParens: Custom\nSpacesInParensOptions:\n  Other: true\n"
          "  InConditionalStatements: true\n  InCStyleCasts: true\n"
          "  InEmptyParentheses: true\n  ExceptDoubleParentheses: true\n"_str,
          source,
          "using Value = int;\nint f( int x ) {\n    int a = ( int )x;\n"
          "    int b = ( Value )x;\n    if ( x > 0 ) {\n        return (( x ));\n"
          "    }\n    return ( x );\n}\nvoid empty( ) {\n}\n"_str },
        { "SpacesInParentheses: true\nSpaceInEmptyParentheses: true\n"
          "SpacesInCStyleCastParentheses: true\nSpacesInConditionalStatement: true\n"
          "SpacesInParens: Custom\n"_str,
          source,
          never },
        { "SpacesInParens: Custom\nSpacesInConditionalStatement: true\n"
          "SpacesInCStyleCastParentheses: true\nSpaceInEmptyParentheses: true\n"
          "SpacesInParentheses: true\n"_str,
          source,
          never },
        { "SpacesInParens: Never\nSpacesInParentheses: true\n"
          "SpaceInEmptyParentheses: true\nSpacesInCStyleCastParentheses: true\n"_str,
          source,
          all },
        { "SpacesInCStyleCastParentheses: true\nSpaceInEmptyParentheses: true\n"
          "SpacesInParentheses: true\nSpacesInParens: Never\n"_str,
          source,
          all },
        { "SpacesInParens: Never\nSpacesInParensOptions:\n  Other: true\n"
          "  InCStyleCasts: true\n  InEmptyParentheses: true\n"_str,
          source,
          never },
        { "SpacesInConditionalStatement: true\n"_str,
          "int f(int x){if(x){return x;}return 0;}\n"_str,
          "int f(int x) {\n    if ( x ) {\n        return x;\n    }\n    return 0;\n}\n"_str },
        { "SpacesInCStyleCastParentheses: true\n"_str,
          "int f(double x){return (int)x;}\n"_str,
          "int f(double x) {\n    return ( int )x;\n}\n"_str },
        { "AllowShortFunctionsOnASingleLine: true\nAllowShortBlocksOnASingleLine: true\n"_str,
          "int f(){return 1;}void g(){if(true){run();}}\n"_str,
          "int f() { return 1; }\nvoid g() {\n    if (true) { run(); }\n}\n"_str },
        { "AllowShortFunctionsOnASingleLine: false\nAllowShortBlocksOnASingleLine: false\n"_str,
          "int f(){return 1;}void g(){if(true){run();}}\n"_str,
          "int f() {\n    return 1;\n}\nvoid g() {\n    if (true) {\n        run();\n    }\n}\n"_str },
        { "KeepEmptyLinesAtEOF: false\nKeepEmptyLinesAtTheStartOfBlocks: true\n"
          "KeepEmptyLines:\n  AtEndOfFile: true\n  AtStartOfBlock: false\n"_str,
          "int f(){\n\nreturn 1;}\n\n\n"_str,
          "int f() {\n    return 1;\n}\n\n\n"_str },
        { "KeepEmptyLines:\n  AtEndOfFile: true\n  AtStartOfBlock: false\n"
          "KeepEmptyLinesAtTheStartOfBlocks: true\nKeepEmptyLinesAtEOF: false\n"_str,
          "int f(){\n\nreturn 1;}\n\n\n"_str,
          "int f() {\n    return 1;\n}\n\n\n"_str },
        { "KeepEmptyLinesAtEOF: true\n"_str,
          "int f(){return 1;}\n\n\n"_str,
          "int f() {\n    return 1;\n}\n\n\n"_str },
        { "KeepEmptyLinesAtEOF: true\nKeepEmptyLinesAtTheStartOfBlocks: false\n"
          "KeepEmptyLines:\n  AtEndOfFile: false\n  AtStartOfBlock: true\n"_str,
          "int f(){\n\nreturn 1;}\n\n\n"_str,
          "int f() {\n\n    return 1;\n}\n"_str },
    };
    for (const auto& test : cases) expect_style_output(test);
}

TEST(BuiltinFormat, AppliesCustomWrappingWithoutLeakingInactiveFields) {
    constexpr auto records  = "class C{int c;};struct S{int s;};union U{int u;};"
                              "enum E{Value};namespace N{int n;}int f(){return 1;}\n"_str;
    constexpr auto wrapped  = "class C\n{\n    int c;\n};\nstruct S\n{\n    int s;\n};\n"
                              "union U\n{\n    int u;\n};\nenum E\n{\n    Value\n};\n"
                              "namespace N\n{\n    int n;\n}\nint f()\n{\n    return 1;\n}\n"_str;
    constexpr auto attached = "class C {\n    int c;\n};\nstruct S {\n    int s;\n};\n"
                              "union U {\n    int u;\n};\nenum E {\n    Value\n};\n"
                              "namespace N {\n    int n;\n}\nint f() {\n    return 1;\n}\n"_str;
    constexpr auto controls = "void f(){if(true){run();}else{stop();}"
                              "try{run();}catch(...){stop();}}\n"_str;
    constexpr auto indented_controls =
        "void f() {\n    if (true)\n        {\n            run();\n        }\n"
        "    else\n        {\n            stop();\n        }\n"
        "    try\n        {\n            run();\n        }\n"
        "    catch (...)\n        {\n            stop();\n        }\n}\n"_str;
    constexpr auto attached_controls =
        "void f() {\n    if (true) {\n        run();\n    } else {\n        stop();\n    }\n"
        "    try {\n        run();\n    } catch (...) {\n        stop();\n    }\n}\n"_str;
    constexpr auto        empty   = "class C{};struct S{};union U{};namespace N{};void f(){}\n"_str;
    const FormatStyleCase cases[] = {
        { "BreakBeforeBraces: Custom\nBraceWrapping:\n  AfterClass: true\n"
          "  AfterStruct: true\n  AfterUnion: true\n  AfterEnum: true\n"
          "  AfterNamespace: true\n  AfterFunction: true\n  IndentBraces: true\n"_str,
          records,
          wrapped },
        { "BreakBeforeBraces: Custom\nBraceWrapping:\n  AfterClass: false\n"
          "  AfterStruct: false\n  AfterUnion: false\n  AfterEnum: false\n"
          "  AfterNamespace: false\n  AfterFunction: false\n"_str,
          wrapped,
          attached },
        { "BreakBeforeBraces: Attach\nBraceWrapping:\n  AfterClass: true\n"
          "  AfterStruct: true\n  AfterUnion: true\n  AfterEnum: true\n"
          "  AfterNamespace: true\n  AfterFunction: true\n  IndentBraces: true\n"_str,
          records,
          attached },
        { "BreakBeforeBraces: Allman\nBraceWrapping:\n  AfterClass: false\n"
          "  AfterStruct: false\n  AfterUnion: false\n  AfterEnum: false\n"
          "  AfterNamespace: false\n  AfterFunction: false\n"_str,
          records,
          wrapped },
        { "BreakBeforeBraces: Custom\nBraceWrapping:\n  AfterControlStatement: Always\n"
          "  BeforeElse: true\n  BeforeCatch: true\n  IndentBraces: true\n"_str,
          controls,
          indented_controls },
        { "BreakBeforeBraces: Custom\nBraceWrapping:\n  AfterControlStatement: true\n"
          "  BeforeElse: true\n  BeforeCatch: true\n  IndentBraces: true\n"_str,
          controls,
          indented_controls },
        { "BreakBeforeBraces: Custom\nBraceWrapping:\n  AfterControlStatement: false\n"
          "  BeforeElse: false\n  BeforeCatch: false\n"_str,
          controls,
          attached_controls },
        { "BreakBeforeBraces: Custom\nBraceWrapping:\n  AfterControlStatement: Never\n"
          "  BeforeElse: false\n  BeforeCatch: false\n"_str,
          controls,
          attached_controls },
        { "BreakBeforeBraces: Custom\nBraceWrapping:\n  AfterControlStatement: MultiLine\n"_str,
          "void f(){if(true\n        && false){run();}if(true)\n{stop();}"
          "if constexpr(true){run();}}\n"_str,
          "void f() {\n    if (true\n        && false)\n    {\n        run();\n    }\n"
          "    if (true) {\n        stop();\n    }\n    if constexpr (true) {\n        run();\n    }\n}\n"_str },
        { "BreakBeforeBraces: Custom\nBraceWrapping:\n  AfterClass: true\n"
          "  AfterStruct: true\n  AfterUnion: true\n  AfterNamespace: true\n  AfterFunction: true\n"
          "  SplitEmptyFunction: false\n  SplitEmptyRecord: false\n  SplitEmptyNamespace: false\n"_str,
          empty,
          "class C\n{};\nstruct S\n{};\nunion U\n{};\nnamespace N\n{};\nvoid f()\n{}\n"_str },
        { "BreakBeforeBraces: Custom\nBraceWrapping:\n  AfterClass: true\n"
          "  AfterStruct: true\n  AfterUnion: true\n  AfterNamespace: true\n  AfterFunction: true\n"
          "  SplitEmptyFunction: true\n  SplitEmptyRecord: true\n  SplitEmptyNamespace: true\n"_str,
          empty,
          "class C\n{\n};\nstruct S\n{\n};\nunion U\n{\n};\nnamespace N\n{\n};\nvoid f()\n{\n}\n"_str },
        { "BreakBeforeBraces: Custom\nBraceWrapping:\n  AfterClass: false\n"
          "  AfterNamespace: false\n  AfterFunction: false\n  SplitEmptyFunction: true\n"
          "  SplitEmptyRecord: true\n  SplitEmptyNamespace: true\n"_str,
          "class C{};namespace N{};void f(){}\n"_str,
          "class C {\n};\nnamespace N {\n};\nvoid f() {\n}\n"_str },
        { "BreakBeforeBraces: Custom\nAllowShortFunctionsOnASingleLine: Empty\n"
          "BraceWrapping:\n  AfterFunction: true\n  SplitEmptyFunction: true\n"_str,
          "void empty(){}int full(){return 1;}void comment(){/* keep */}\n"_str,
          "void empty() {}\nint full()\n{\n    return 1;\n}\n"
          "void comment()\n{\n    /* keep */\n}\n"_str },
    };
    for (const auto& test : cases) expect_style_output(test);
}

TEST(BuiltinFormat, FormatsDirectRecordLabelsAndMembers) {
    constexpr auto        source  = "class C{public:int a;protected:int b;private:int c;};\n"_str;
    const FormatStyleCase cases[] = {
        { "IndentWidth: 4\n"_str,
          source,
          "class C {\n  public:\n    int a;\n  protected:\n    int b;\n  private:\n    int c;\n};\n"_str },
        { "AccessModifierOffset: 2\n"_str,
          "class C{public:int value;};\n"_str,
          "class C {\n      public:\n    int value;\n};\n"_str },
        { "AccessModifierOffset: -8\n"_str,
          "class C{public:int value;};\n"_str,
          "class C {\n    public:\n    int value;\n};\n"_str },
        { "IndentAccessModifiers: true\nAccessModifierOffset: 1000\n"_str,
          "class C{int before;public:int after;};struct S{int value;};enum class E{Value};\n"_str,
          "class C {\n        int before;\n    public:\n        int after;\n};\n"
          "struct S {\n        int value;\n};\nenum class E {\n    Value\n};\n"_str },
        { "IndentAccessModifiers: true\nAccessModifierOffset: -8\n"
          "UseTab: ForIndentation\nTabWidth: 4\n"_str,
          "class C{public:int value;};struct S{int value;};\n"_str,
          "class C {\n\tpublic:\n\t\tint value;\n};\nstruct S {\n\t\tint value;\n};\n"_str },
        { "IndentAccessModifiers: false\nAccessModifierOffset: -2\n"_str,
          "struct Base{int base;};class C : public Base{public:class Inner{public:int value;};};\n"_str,
          "struct Base {\n    int base;\n};\nclass C : public Base {\n  public:\n"
          "    class Inner {\n      public:\n        int value;\n    };\n};\n"_str },
    };
    for (const auto& test : cases) expect_style_output(test);
}

TEST(BuiltinFormat, WrapsArgumentsParametersAndOperandsAtFiniteColumns) {
    const FormatStyleCase cases[] = {
        { "ColumnLimit: 32\nAlignAfterOpenBracket: Align\nBinPackArguments: false\n"_str,
          "void f(){consume(first_long_value,second_long_value,third_long_value);}\n"_str,
          "void f() {\n    consume(first_long_value,\n            second_long_value,\n"
          "            third_long_value);\n}\n"_str },
        { "ColumnLimit: 40\nAlignAfterOpenBracket: Align\nBinPackParameters: OnePerLine\n"
          "AllowAllParametersOfDeclarationOnNextLine: false\nAlwaysBreakAfterReturnType: None\n"
          "IndentWrappedFunctionNames: false\n"_str,
          "int combine(int first_parameter,int second_parameter,int third_parameter){return first_parameter;}\n"_str,
          "int combine(int first_parameter,\n            int second_parameter,\n"
          "            int third_parameter) {\n    return first_parameter;\n}\n"_str },
        { "ColumnLimit: 32\nAlignAfterOpenBracket: Align\nBinPackParameters: OnePerLine\n"
          "AllowAllParametersOfDeclarationOnNextLine: false\nAlwaysBreakAfterReturnType: None\n"
          "IndentWrappedFunctionNames: false\n"_str,
          "SomeLongReturnTypeName function_name(int first,int second);\n"_str,
          "SomeLongReturnTypeName\nfunction_name(int first,\n              int second);\n"_str },
        { "ColumnLimit: 40\nAlignOperands: true\n"_str,
          "int f(){return first_operand+second_operand+third_operand;}\n"_str,
          "int f() {\n    return first_operand +\n           second_operand +\n"
          "           third_operand;\n}\n"_str },
    };
    for (const auto& test : cases) expect_style_output(test);
}

TEST(BuiltinFormat, KeepsThreeWayComparisonTogetherWhenWrapping) {
    expect_style_output({
        "ColumnLimit: 40\n"_str,
        "auto compare(){return first_long_operand<=>second_long_operand;}\n"_str,
        "auto compare() {\n    return first_long_operand <=>\n        second_long_operand;\n}\n"_str,
    });
}

TEST(BuiltinFormat, WrapsOuterExpressionBeforeBreakingCallArguments) {
    expect_style_output({
        "ColumnLimit: 40\nBinPackArguments: false\nAllowAllArgumentsOnNextLine: true\n"_str,
        "void f(){auto variable_with_long_name=lookup(first,second);}\n"_str,
        "void f() {\n    auto variable_with_long_name =\n        lookup(first, second);\n}\n"_str,
    });
}

TEST(BuiltinFormat, WrapsLongStringInitializersBeforeTheirValue) {
    expect_style_output({
        "ColumnLimit: 40\nBinPackArguments: false\nAllowAllArgumentsOnNextLine: true\n"
        "Cpp11BracedListStyle: false\nSpaceBeforeCpp11BracedList: true\n"_str,
        "void f(){assertion { \"abcdef0123456789abcde\" };}\n"_str,
        "void f() {\n    assertion {\n        \"abcdef0123456789abcde\"\n    };\n}\n"_str,
    });
}

TEST(BuiltinFormat, AlignsConsecutiveGroupsAndOnlySafeMacroSlots) {
    const FormatStyleCase cases[] = {
        { "AlignConsecutiveAssignments: true\n"_str,
          "int a=1;\nint longer=2;\n\nint z=3;\n"_str,
          "int a      = 1;\nint longer = 2;\n\nint z = 3;\n"_str },
        { "AlignConsecutiveDeclarations: true\n"_str,
          "int a;\nlong longer;\n\nchar z;\n"_str,
          "int  a;\nlong longer;\n\nchar z;\n"_str },
        { "AlignTrailingComments: true\n"_str,
          "int a; // one\nint longer; // two\n\nint z; // three\n"_str,
          "int a;      // one\nint longer; // two\n\nint z; // three\n"_str },
        { "AlignConsecutiveMacros: true\n"_str,
          "#define A 1\n#define LONGER 2\n#define F(x) #x\n\nauto text = F(a+b);\n"_str,
          "#define A      1\n#define LONGER 2\n#define F(x)   #x\n\nauto text = F(a+b);\n"_str },
        { "AlignEscapedNewlines: Left\n"_str,
          "#define SUM(x) x +   \\\n  x + 1 \\\n  2\n\n#define WORD A\\\n1\n"_str,
          "#define SUM(x) x + \\\n  x + 1            \\\n  2\n\n#define WORD A\\\n1\n"_str },
    };
    for (const auto& test : cases) expect_style_output(test);
}

TEST(BuiltinFormat, AppliesDeclarationAndExpressionSpacing) {
    const FormatStyleCase cases[] = {
        { "PointerAlignment: Left\n"_str,
          "int *pointer;int f(int x){return *pointer*x;}\n"_str,
          "int* pointer;\nint f(int x) {\n    return *pointer * x;\n}\n"_str },
        { "SpaceAfterCStyleCast: false\n"_str,
          "int f(double value){return (int) value;}\n"_str,
          "int f(double value) {\n    return (int)value;\n}\n"_str },
        { "SpaceAfterLogicalNot: true\n"_str,
          "bool f(bool value){return !value;}\n"_str,
          "bool f(bool value) {\n    return ! value;\n}\n"_str },
        { "SpacesInAngles: false\n"_str, "Box< int > value;\n"_str, "Box<int> value;\n"_str },
        { "SpaceBeforeCpp11BracedList: true\nCpp11BracedListStyle: false\n"
          "SpacesInSquareBrackets: false\n"_str,
          "int f(){int values[ ]{1,2};return values[ 0 ];}\n"_str,
          "int f() {\n    int values[] { 1, 2 };\n    return values[0];\n}\n"_str },
        { "SpaceBeforeInheritanceColon: true\n"_str,
          "struct Base{int base;};struct Child:Base{int value;};\n"_str,
          "struct Base {\n    int base;\n};\nstruct Child : Base {\n    int value;\n};\n"_str },
        { "SpaceBeforeCtorInitializerColon: false\n"_str,
          "struct Pair{int x;int y;Pair(int a,int b) : x(a),y(b){}};\n"_str,
          "struct Pair {\n    int x;\n    int y;\n    Pair(int a, int b): x(a), y(b) {\n    }\n};\n"_str },
        { "SpaceBeforeRangeBasedForLoopColon: true\n"_str,
          "void f(){for(auto value:values){run(value);}}\n"_str,
          "void f() {\n    for (auto value : values) {\n        run(value);\n    }\n}\n"_str },
    };
    for (const auto& test : cases) expect_style_output(test);
}

TEST(BuiltinFormat, SpacesTrailingReturnArrowsAfterFunctionQualifiers) {
    expect_style_output({
        "BreakAfterAttributes: Always\nPointerAlignment: Left\n"_str,
        "struct Sample{auto read() const->int;auto take() noexcept->int;"
        "auto view() const& noexcept(false) [[clang::lifetimebound]]->const int &;"
        "auto bits() volatile&& noexcept->unsigned;};\n"
        "auto read(Sample* value) noexcept(true)->int{return value -> read();}\n"
        "auto callback(){return [](int value) mutable noexcept->int{return value;};}\n"_str,
        "struct Sample {\n"
        "    auto read() const -> int;\n"
        "    auto take() noexcept -> int;\n"
        "    auto view() const& noexcept(false) [[clang::lifetimebound]] -> const int&;\n"
        "    auto bits() volatile&& noexcept -> unsigned;\n"
        "};\n"
        "auto read(Sample* value) noexcept(true) -> int {\n    return value->read();\n}\n"
        "auto callback() {\n    return [](int value) mutable noexcept -> int {\n"
        "        return value;\n    };\n}\n"_str,
    });
}

TEST(BuiltinFormat, KeepsMemberArrowsAttachedAfterCalls) {
    expect_style_output({
        "AllowShortFunctionsOnASingleLine: None\nPointerAlignment: Left\n"_str,
        "auto read()->decltype(make() -> get()){"
        "ns::make() -> reset();"
        "auto n=make<int>() -> value;"
        "return (make()) -> child() -> get(n);}\n"
        "auto callback(){return []->int *{return make() -> data();};}\n"_str,
        "auto read() -> decltype(make()->get()) {\n"
        "    ns::make()->reset();\n"
        "    auto n = make<int>()->value;\n"
        "    return (make())->child()->get(n);\n"
        "}\n"
        "auto callback() {\n    return [] -> int* {\n        return make()->data();\n    };\n}\n"_str,
    });
}

TEST(BuiltinFormat, AttachesAttributesToCompoundStatements) {
    expect_style_output({
        "BreakAfterAttributes: Always\nAllowShortFunctionsOnASingleLine: None\n"
        "AllowShortBlocksOnASingleLine: Never\n"_str,
        "[[unsafe]] auto f()->int{[[unsafe]]\n{return make() -> value;}}\n"
        "void run(){[[unsafe]]{first();second();}[[unsafe]]{}"
        "[[unsafe]] [[vendor::flag]] /* explain */ {third();}"
        "if(ready()) [[unsafe]] {third();}}\n"_str,
        "[[unsafe]]\nauto f() -> int {\n    [[unsafe]] { return make()->value; }\n}\n"
        "void run() {\n"
        "    [[unsafe]] {\n        first();\n        second();\n    }\n"
        "    [[unsafe]] {}\n"
        "    [[unsafe]] [[vendor::flag]] /* explain */ { third(); }\n"
        "    if (ready()) [[unsafe]] {\n        third();\n    }\n"
        "}\n"_str,
    });
    expect_style_output({
        "BreakAfterAttributes: Always\nAllowShortFunctionsOnASingleLine: None\n"_str,
        "void run(){invoke([&]{[[unsafe]]{first();second();}});}\n"_str,
        "void run() {\n"
        "    invoke([&] {\n"
        "        [[unsafe]] {\n"
        "            first();\n            second();\n"
        "        }\n    });\n}\n"_str,
    });
}

TEST(BuiltinFormat, FormatsOverloadedOperatorDeclarators) {
    expect_style_output({
        "PointerAlignment: Left\nAllowShortFunctionsOnASingleLine: None\n"_str,
        "struct X{auto operator = (const X & other)->X & {return *this;}"
        "bool operator == (const X & other) const;"
        "auto operator ( )(int * value) const->int &;"
        "auto operator [ ] (int index) const->int &;"
        "bool operator < (const X & other) const;"
        "auto operator -> ()->int *;"
        "auto operator * ()->int &;"
        "void * operator new [ ](unsigned long size);"
        "explicit operator bool() const;};\n"
        "auto X::operator [ ] (int index) const->int & {return value[index];}\n"_str,
        "struct X {\n"
        "    auto operator=(const X& other) -> X& {\n        return *this;\n    }\n"
        "    bool operator==(const X& other) const;\n"
        "    auto operator()(int* value) const -> int&;\n"
        "    auto operator[](int index) const -> int&;\n"
        "    bool operator<(const X& other) const;\n"
        "    auto operator->() -> int*;\n"
        "    auto operator*() -> int&;\n"
        "    void* operator new[](unsigned long size);\n"
        "    explicit operator bool() const;\n"
        "};\n"
        "auto X::operator[](int index) const -> int& {\n    return value[index];\n}\n"_str,
    });
    expect_style_output({
        "SpaceBeforeParens: Always\nSpacesInParens: Custom\n"
        "SpacesInParensOptions:\n  InEmptyParentheses: true\n"_str,
        "struct X{int operator ()() const;int operator [] (int i) const;};\n"_str,
        "struct X {\n    int operator( ) ( ) const;\n    int operator[] (int i) const;\n};\n"_str,
    });
}

TEST(BuiltinFormat, FormatsAndAlignsSpecialMemberDeclarations) {
    expect_style_output({
        "PointerAlignment: Left\nAlignConsecutiveAssignments: true\n"
        "AlignConsecutiveDeclarations: true\nColumnLimit: 100\n"_str,
        "struct Item{Item(const Item &)=delete;Item(Item &&) noexcept=default;"
        "auto operator=(const Item &)->Item & =delete;"
        "auto operator=(Item &&) noexcept->Item & =default;"
        "~ Item()=default;int field;};\nvoid read(int *,const int &,int &&);\n"_str,
        "struct Item {\n"
        "    Item(const Item&)                        = delete;\n"
        "    Item(Item&&) noexcept                    = default;\n"
        "    auto operator=(const Item&) -> Item&     = delete;\n"
        "    auto operator=(Item&&) noexcept -> Item& = default;\n"
        "    ~Item()                                  = default;\n"
        "    int field;\n};\nvoid read(int*, const int&, int&&);\n"_str,
    });
}

TEST(BuiltinFormat, WrapsTrailingReturnTypesAndWholeParameters) {
    expect_style_output({
        "ColumnLimit: 85\nAlignAfterOpenBracket: Align\nBinPackParameters: OnePerLine\n"
        "AllowAllParametersOfDeclarationOnNextLine: false\nAlignConsecutiveAssignments: true\n"
        "AlignConsecutiveDeclarations: true\n"_str,
        "auto describe(Widget first_parameter, int second_parameter, int size)->LongResultType;\n\n"
        "auto convert(Widget first_parameter, int second_parameter=DEFAULT_SIZE, "
        "Value third_parameter=Value{})->Result;\n"_str,
        "auto describe(Widget first_parameter, int second_parameter, int size)\n"
        "    -> LongResultType;\n\n"
        "auto convert(Widget first_parameter,\n"
        "             int    second_parameter = DEFAULT_SIZE,\n"
        "             Value  third_parameter  = Value{}) -> Result;\n"_str,
    });
    expect_style_output({
        "ColumnLimit: 100\nAlignAfterOpenBracket: Align\nBinPackParameters: OnePerLine\n"
        "AllowAllParametersOfDeclarationOnNextLine: false\nAlignConsecutiveAssignments: true\n"
        "AlignConsecutiveDeclarations: true\nPointerAlignment: Left\n"
        "AllowShortFunctionsOnASingleLine: InlineOnly\nSpaceBeforeCtorInitializerColon: false\n"_str,
        "struct AwaitContext{explicit constexpr AwaitContext(task::Context& cx, "
        "ExecutionDomainKind execution_domain=ExecutionDomainKind::RuntimeWorker, "
        "AwaitMode mode=AwaitMode::Native) noexcept:context(cx){}task::Context &context;};\n"_str,
        "struct AwaitContext {\n"
        "    explicit constexpr AwaitContext(\n"
        "        task::Context&      cx,\n"
        "        ExecutionDomainKind execution_domain = ExecutionDomainKind::RuntimeWorker,\n"
        "        AwaitMode           mode             = AwaitMode::Native) noexcept\n"
        "        : context(cx) {}\n"
        "    task::Context& context;\n};\n"_str,
    });
}

TEST(BuiltinFormat, DistinguishesInitializersShortMembersAndStandaloneBlocks) {
    expect_style_output({
        "ColumnLimit: 100\nAllowShortFunctionsOnASingleLine: InlineOnly\n"
        "AllowShortIfStatementsOnASingleLine: true\n"
        "Cpp11BracedListStyle: false\nSpaceBeforeCpp11BracedList: true\nBreakBeforeBraces: Custom\n"
        "BraceWrapping:\n  SplitEmptyRecord: false\nSpaceBeforeCtorInitializerColon: false\n"_str,
        "struct Empty{};struct Flags{Flags(int b):bits{b}{}int bits;"
        "auto readable()const->bool{return (bits&1)!=int{};}"
        "auto value()const->int{return bits==0?1:bits;}};\n"
        "void work(){if(first){one();}else if(second){two();}auto "
        "value=Flags{0};{change(value);}}\n"
        "auto read(bool skip)->int{if(skip)return {};return 1;}\n"_str,
        "struct Empty {};\nstruct Flags {\n"
        "    Flags(int b): bits { b } {}\n    int bits;\n"
        "    auto readable() const -> bool { return (bits & 1) != int {}; }\n"
        "    auto value() const -> int { return bits == 0 ? 1 : bits; }\n};\n"
        "void work() {\n    if (first) {\n        one();\n    } else if (second) {\n"
        "        two();\n    }\n    auto value = Flags { 0 };\n"
        "    {\n        change(value);\n    }\n}\n"
        "auto read(bool skip) -> int {\n    if (skip) return {};\n    return 1;\n}\n"_str,
    });
}

TEST(BuiltinFormat, FormatsExplicitOperatorCallsAndPreservesComments) {
    expect_style_output({
        "AllowShortFunctionsOnASingleLine: None\n"_str,
        "void f(X a,X b){a.operator = (b);consume(a.operator ,(b), a.operator ( )(1));"
        "a.operator -> (); a.operator /* name */ = (b);"
        "auto same=a==b;}\n"_str,
        "void f(X a, X b) {\n"
        "    a.operator=(b);\n"
        "    consume(a.operator,(b), a.operator()(1));\n"
        "    a.operator->();\n"
        "    a.operator /* name */ =(b);\n"
        "    auto same = a == b;\n"
        "}\n"_str,
    });
}

TEST(BuiltinFormat, SpacesGlobalScopePrefixes) {
    expect_style_output({
        "SpacesInAngles: Never\nAllowShortFunctionsOnASingleLine: None\n"_str,
        "using T=::ns :: Type;\nusing::ns::name;\nnamespace alias=::ns;\n"
        "using B=Box< ::ns::Type>;\nauto qualified()->::ns::Type;\n"
        "auto nested()->Box<::ns::Result<int>>;\n"
        "int read(){return::ns::read() +::ns::value;}\n"
        "Task task(){co_return::ns::read();}\n"
        "void fail(){throw::ns::error();}\n"
        "int call(){return f( ::ns::value,ns :: other);}\n"_str,
        "using T = ::ns::Type;\nusing ::ns::name;\nnamespace alias = ::ns;\n"
        "using B = Box<::ns::Type>;\nauto qualified() -> ::ns::Type;\n"
        "auto nested() -> Box<::ns::Result<int>>;\n"
        "int read() {\n    return ::ns::read() + ::ns::value;\n}\n"
        "Task task() {\n    co_return ::ns::read();\n}\n"
        "void fail() {\n    throw ::ns::error();\n}\n"
        "int call() {\n    return f(::ns::value, ns::other);\n}\n"_str,
    });
    expect_style_output({
        "SortUsingDeclarations: Never\nAlignConsecutiveDeclarations: true\n"
        "AlignConsecutiveAssignments: true\n"_str,
        "using::ns::name;\nusing ::longer_namespace::other;\nusing namespace ns::detail;\n"
        "using A=::ns::Type;\nusing Alias=::ns::Type;\n"_str,
        "using ::ns::name;\nusing ::longer_namespace::other;\nusing namespace ns::detail;\n"
        "using A     = ::ns::Type;\nusing Alias = ::ns::Type;\n"_str,
    });
}

TEST(BuiltinFormat, PlacesTemplateAttributesAndConstructorInitializers) {
    const FormatStyleCase cases[] = {
        { "AlwaysBreakTemplateDeclarations: true\nSpaceAfterTemplateKeyword: false\n"
          "SpacesInAngles: false\n"_str,
          "template < class T > T f(T value){return value;}\n"_str,
          "template<class T>\nT f(T value) {\n    return value;\n}\n"_str },
        { "BreakAfterAttributes: Always\n"_str,
          "[[nodiscard]] int f(){return 1;}\n"_str,
          "[[nodiscard]]\nint f() {\n    return 1;\n}\n"_str },
        { "BasedOnStyle: LLVM\nIndentWidth: 4\nColumnLimit: 60\n"
          "ConstructorInitializerAllOnOneLineOrOnePerLine: true\n"_str,
          "struct Pair{Pair():first(11111111),second(22222222),third(33333333){}};\n"_str,
          "struct Pair {\n    Pair()\n        : first(11111111),\n          second(22222222),\n"
          "          third(33333333) {}\n};\n"_str },
    };
    for (const auto& test : cases) expect_style_output(test);
}

TEST(BuiltinFormat, DistinguishesShortStatementsCasesLambdasAndInlineMembers) {
    const FormatStyleCase cases[] = {
        { "AllowShortFunctionsOnASingleLine: InlineOnly\n"_str,
          "int f(){return 1;}struct S{int g(){return 2;}void h(){}};\n"_str,
          "int f() {\n    return 1;\n}\nstruct S {\n    int g() { return 2; }\n    void h() {}\n};\n"_str },
        { "AllowShortIfStatementsOnASingleLine: true\n"_str,
          "void f(){if(ready)\nrun();if(ready)\nrun();else\nstop();}\n"_str,
          "void f() {\n    if (ready) run();\n    if (ready)\n        run();\n"
          "    else\n        stop();\n}\n"_str },
        { "AllowShortLoopsOnASingleLine: true\n"_str,
          "void f(){for(int i=0;i<3;++i)\nrun(i);while(ready)\nwait();}\n"_str,
          "void f() {\n    for (int i = 0; i < 3; ++i) run(i);\n    while (ready) wait();\n}\n"_str },
        { "AllowShortLambdasOnASingleLine: false\nAllowShortFunctionsOnASingleLine: All\n"_str,
          "void f(){auto fn=[](int x){return x;};}\n"_str,
          "void f() {\n    auto fn = [](int x) {\n        return x;\n    };\n}\n"_str },
        { "AllowShortCaseLabelsOnASingleLine: true\nIndentCaseLabels: false\n"_str,
          "int f(int value){switch(value){case 0:return 1;case 1:return 2;default:return 0;}}\n"_str,
          "int f(int value) {\n    switch (value) {\n    case 0: return 1;\n"
          "    case 1: return 2;\n    default: return 0;\n    }\n}\n"_str },
    };
    for (const auto& test : cases) expect_style_output(test);
}

TEST(BuiltinFormat, PreservesExplicitOrderingAndOpaqueTextPolicies) {
    const FormatStyleCase cases[] = {
        { "SortIncludes: Never\nSortUsingDeclarations: Never\nReflowComments: false\n"
          "CompactNamespaces: false\nStandard: Latest\nSpacesInContainerLiterals: false\n"_str,
          "#include \"z.hpp\"\n#include \"a.hpp\"\nusing Z=int;using A=int;\n"
          "// keep    every   word and a deliberately long comment without wrapping or reflow\n"
          "namespace a{namespace b{int value;}}\n"_str,
          "#include \"z.hpp\"\n#include \"a.hpp\"\nusing Z = int;\nusing A = int;\n"
          "// keep    every   word and a deliberately long comment without wrapping or reflow\n"
          "namespace a {\n    namespace b {\n        int value;\n    }\n}\n"_str },
        { "IndentPPDirectives: None\n"_str,
          "    #  define VALUE 1\n\t# include \"header.hpp\"\n\nint f(){return VALUE;}\n"_str,
          "#define VALUE 1\n#include \"header.hpp\"\n\nint f() {\n    return VALUE;\n}\n"_str },
    };
    for (const auto& test : cases) expect_style_output(test);
}

TEST(BuiltinFormat, PreservesConfiguredWhitespaceSensitiveMacros) {
    expect_style_output({
        "WhitespaceSensitiveMacros:\n  - RSTD_ENUM\n  - 'keep_raw' # keep the argument spelling\n"
        "IndentPPDirectives: None\n"_str,
        "auto  decl=RSTD_ENUM  ( Type, (Field, (int   value;)) )   ;\n"
        "auto x=call(  keep_raw( x+( 2 ), \")\", /* ) */ {\n"
        "      text),  ordinary(1+2) );\n"
        "    #  define AFTER 1\nauto   keep_raw=1;\n"_str,
        "auto decl = RSTD_ENUM  ( Type, (Field, (int   value;)) );\n"
        "auto x = call(keep_raw( x+( 2 ), \")\", /* ) */ {\n"
        "      text), ordinary(1 + 2));\n"
        "#define AFTER 1\nauto keep_raw = 1;\n"_str,
    });

    auto parent = parse_style_configuration("WhitespaceSensitiveMacros: [parent_macro]"_str);
    auto child  = parse_style_configuration(
        "BasedOnStyle: InheritParentConfig\nWhitespaceSensitiveMacros: ['keep_raw', RSTD_ENUM]\n"_str);
    ASSERT_TRUE(parent.is_ok());
    ASSERT_TRUE(child.is_ok());
    auto formatted = format_source(
        format_test_source("auto parent=parent_macro(1+2); auto child=keep_raw(  1+  2 );\n"_str),
        child->apply(parent->apply()));
    ASSERT_TRUE(formatted.is_ok());
    EXPECT_EQ(formatted->as_str(),
              "auto parent = parent_macro(1 + 2);\nauto child = keep_raw(  1+  2 );\n"_str);
}

TEST(BuiltinFormat, SelectsStyleDocumentsByLanguage) {
    constexpr auto configuration = "\xef\xbb\xbf---\nIndentWidth: 6\nColumnLimit: 100\n...\n"
                                   "---\nIndentWidth: 3\nLanguage: Cpp\n"
                                   "---\nLanguage: ObjC\nBasedOnStyle: LLVM\n"_str;
    auto           cpp           = parse_style_configuration(configuration);
    auto           c             = parse_style_configuration(configuration, FormatLanguage::C);
    auto           objc          = parse_style_configuration(configuration, FormatLanguage::ObjC);
    ASSERT_TRUE(cpp.is_ok());
    ASSERT_TRUE(c.is_ok());
    ASSERT_TRUE(objc.is_ok());
    EXPECT_EQ(cpp->apply().indent_width, 3u);
    EXPECT_EQ(cpp->apply().column_limit, 100u);
    EXPECT_EQ(c->apply().indent_width, 6u);
    EXPECT_EQ(objc->apply().indent_width, 2u);
    EXPECT_EQ(objc->apply().column_limit, 80u);

    constexpr auto cpp_only = "---\n---\nLanguage: Cpp\nIndentWidth: 3\n---\n"_str;
    auto           c_compat = parse_style_configuration(cpp_only, FormatLanguage::C);
    ASSERT_TRUE(c_compat.is_ok());
    EXPECT_EQ(c_compat->apply().indent_width, 3u);
    EXPECT_TRUE(parse_style_configuration(cpp_only, FormatLanguage::ObjC).is_err());
}

auto test_repository_style_configuration() -> ref<str> {
    return "\xef\xbb\xbf"
           R"yaml(---
BasedOnStyle: LLVM

AccessModifierOffset: -4

AlignAfterOpenBracket: Align
AlignConsecutiveMacros: true
AlignConsecutiveAssignments: true
AlignConsecutiveDeclarations: true
AlignEscapedNewlines: Left
AlignOperands: true
AlignTrailingComments: true

AllowAllParametersOfDeclarationOnNextLine: false
AllowShortBlocksOnASingleLine: false
AllowShortCaseLabelsOnASingleLine: true
AllowShortIfStatementsOnASingleLine: true
AllowShortLoopsOnASingleLine: true
AllowShortLambdasOnASingleLine: false
AllowShortFunctionsOnASingleLine: InlineOnly

AlwaysBreakAfterReturnType: None
AlwaysBreakTemplateDeclarations: true

BreakBeforeBraces: Custom
BraceWrapping:
  AfterEnum: true
  AfterNamespace: true
  SplitEmptyFunction: false
  SplitEmptyRecord: false
BinPackArguments: false
BinPackParameters: OnePerLine
CompactNamespaces: false
ConstructorInitializerAllOnOneLineOrOnePerLine: true
Cpp11BracedListStyle: false
IndentCaseLabels: false
IndentPPDirectives: None
IndentWidth: 4
IndentWrappedFunctionNames: false
KeepEmptyLinesAtTheStartOfBlocks: false
PointerAlignment: Left
ReflowComments: false
SortIncludes: Never
SortUsingDeclarations: Never
SpaceAfterCStyleCast: false
SpaceAfterLogicalNot: true
SpaceAfterTemplateKeyword: false
SpaceBeforeAssignmentOperators: true
SpaceBeforeCpp11BracedList: true
SpaceBeforeCtorInitializerColon: false
SpaceBeforeInheritanceColon: true
SpaceBeforeRangeBasedForLoopColon: true
SpaceInEmptyParentheses: false
SpacesInAngles: false
SpacesInCStyleCastParentheses: false
SpacesInContainerLiterals: false
SpacesInParentheses: false
SpacesInSquareBrackets: false
Standard: Latest
TabWidth: 4
UseTab: Never
ColumnLimit: 100

BreakAfterAttributes: Always
WhitespaceSensitiveMacros:
  - RSTD_ENUM

---
Language: Cpp

---
Language: ObjC
)yaml"_str;
}

auto test_repository_style_source() -> ref<str> {
    return R"cpp(#include "z.hpp"
#include "a.hpp"

using Zulu=int;
using Alfa=int;

#define A 1
#define LONGER 2

namespace demo{
template<class T>[[nodiscard]] T *identity(T *value){if(!value)return nullptr;return value;}
struct Pair:Base{int first;long second;public:Pair(int a,int b):first(a),second(b){}int get(){return first;}};
int plain(){return 1;}
void run(){int values[ ]{1,2};for(auto value:values)use(value);while(!ready)wait();auto fn=[](int value){return value;};switch(values[ 0 ]){case 0:break;default:use(values[0]);}invoke(first_argument_name_with_extra_padding_000000000000,second_argument_name_with_extra_padding_000000000000,third_argument_name_with_extra_padding_000000000000);}
}
)cpp"_str;
}

auto test_repository_style_expected() -> ref<str> {
    return R"cpp(#include "z.hpp"
#include "a.hpp"

using Zulu = int;
using Alfa = int;

#define A      1
#define LONGER 2

namespace demo
{
template<class T>
[[nodiscard]]
T* identity(T* value) {
    if (! value) return nullptr;
    return value;
}
struct Pair : Base {
    int  first;
    long second;

public:
    Pair(int a, int b): first(a), second(b) {}
    int get() { return first; }
};
int plain() {
    return 1;
}
void run() {
    int values[] { 1, 2 };
    for (auto value : values) use(value);
    while (! ready) wait();
    auto fn = [](int value) {
        return value;
    };
    switch (values[0]) {
    case 0: break;
    default: use(values[0]);
    }
    invoke(first_argument_name_with_extra_padding_000000000000,
           second_argument_name_with_extra_padding_000000000000,
           third_argument_name_with_extra_padding_000000000000);
}
}
)cpp"_str;
}

TEST(BuiltinFormat, AppliesTheCompleteRepositoryConfiguration) {
    expect_style_output(FormatStyleCase {
        test_repository_style_configuration(),
        test_repository_style_source(),
        test_repository_style_expected(),
    });
}

TEST(BuiltinFormat, PreservesAmbiguousAnglesWithoutFreezingSurroundingCode) {
    const FormatStyleCase cases[] = {
        { "SpacesInAngles: false\n"_str,
          "vector< T > value;\nvoid f(){if(check<T &&>::value){run();}if(check<T &&>()){run();}}\n"_str,
          "vector< T > value;\nvoid f() {\n    if (check<T &&>::value) {\n        run();\n    }\n"
          "    if (check<T &&>()) {\n        run();\n    }\n}\n"_str },
        { "SpacesInAngles: false\n"_str,
          "auto x=box<T &&>{};\n"_str,
          "auto x = box<T &&>{};\n"_str },
        { "SpacesInAngles: false\n"_str,
          "template<bool B = X && Y> using selected=int;\n"_str,
          "template<bool B = X && Y> using selected = int;\n"_str },
        { "SpacesInAngles: false\n"_str,
          "void f(){if(a<b && c>d){run();}}\n"_str,
          "void f() {\n    if (a < b && c > d) {\n        run();\n    }\n}\n"_str },
    };
    for (const auto& test : cases) expect_style_output(test);
}

TEST(BuiltinFormat, BreaksFunctionAndInitializerBracketsOnlyWhenNeeded) {
    constexpr auto call =
        "void f(){consume(first_long_value,second_long_value,third_long_value);}\n"_str;
    constexpr auto ordinary =
        "void f() {\n    consume(first_long_value,\n            second_long_value,\n"
        "            third_long_value);\n}\n"_str;
    constexpr auto values =
        "void f(){int values[]{first_long_value,second_long_value,third_long_value};}\n"_str;
    const FormatStyleCase cases[] = {
        { "ColumnLimit: 40\nBinPackArguments: false\nBinPackParameters: OnePerLine\n"
          "AllowAllParametersOfDeclarationOnNextLine: false\n"
          "BreakAfterOpenBracketFunction: true\nBreakBeforeCloseBracketFunction: true\n"_str,
          "int combine(int first_parameter,int second_parameter,int third_parameter);"
          "int combine(int first_parameter,int second_parameter,int third_parameter){return 0;}"
          "void f(){consume(first_long_value,second_long_value,third_long_value);}\n"_str,
          "int combine(\n    int first_parameter,\n    int second_parameter,\n    int "
          "third_parameter\n);\n"
          "int combine(\n    int first_parameter,\n    int second_parameter,\n    int "
          "third_parameter\n) {\n"
          "    return 0;\n}\nvoid f() {\n    consume(\n        first_long_value,\n"
          "        second_long_value,\n        third_long_value\n    );\n}\n"_str },
        { "ColumnLimit: 40\nBinPackArguments: false\nBreakAfterOpenBracketFunction: true\n"
          "BreakBeforeCloseBracketFunction: false\n"_str,
          call,
          "void f() {\n    consume(\n        first_long_value,\n        second_long_value,\n"
          "        third_long_value);\n}\n"_str },
        { "ColumnLimit: 40\nBinPackArguments: false\nAlignAfterOpenBracket: Align\n"
          "BreakAfterOpenBracketFunction: false\nBreakBeforeCloseBracketFunction: true\n"_str,
          call,
          ordinary },
        { "ColumnLimit: 40\nBinPackArguments: false\nAlignAfterOpenBracket: BlockIndent\n"
          "BreakAfterOpenBracketFunction: false\nBreakBeforeCloseBracketFunction: false\n"_str,
          call,
          ordinary },
        { "BreakBeforeCloseBracketFunction: false\nBreakAfterOpenBracketFunction: false\n"
          "AlignAfterOpenBracket: BlockIndent\nColumnLimit: 40\nBinPackArguments: false\n"_str,
          call,
          ordinary },
        { "ColumnLimit: 100\nBreakAfterOpenBracketFunction: true\n"
          "BreakBeforeCloseBracketFunction: true\n"_str,
          call,
          "void f() {\n    consume(first_long_value, second_long_value, third_long_value);\n}\n"_str },
        { "ColumnLimit: 0\nBreakAfterOpenBracketFunction: true\n"
          "BreakBeforeCloseBracketFunction: true\n"_str,
          call,
          "void f() {\n    consume(first_long_value, second_long_value, third_long_value);\n}\n"_str },
        { "ColumnLimit: 40\nBinPackArguments: false\nBreakAfterOpenBracketFunction: true\n"
          "BreakBeforeCloseBracketFunction: true\n"_str,
          "void f(){outer(inner(first_long_value,second_long_value),third_long_value);}\n"_str,
          "void f() {\n    outer(\n        inner(\n            first_long_value,\n"
          "            second_long_value\n        ),\n        third_long_value\n    );\n}\n"_str },
        { "ColumnLimit: 40\nBinPackArguments: false\nAlignOperands: false\n"
          "BreakAfterOpenBracketFunction: true\nBreakBeforeCloseBracketFunction: true\n"_str,
          "void f(){outer(inner(first_operand+second_operand),third_argument);}\n"_str,
          "void f() {\n    outer(\n        inner(\n            first_operand +\n"
          "            second_operand\n        ),\n        third_argument\n    );\n}\n"_str },
        { "ColumnLimit: 40\nBinPackArguments: false\nCpp11BracedListStyle: true\n"
          "SpaceBeforeCpp11BracedList: true\nBreakAfterOpenBracketBracedList: true\n"
          "BreakBeforeCloseBracketBracedList: true\n"_str,
          values,
          "void f() {\n    int values[] {\n        first_long_value,\n        second_long_value,\n"
          "        third_long_value\n    };\n}\n"_str },
        { "ColumnLimit: 40\nBinPackArguments: false\nCpp11BracedListStyle: true\n"
          "SpaceBeforeCpp11BracedList: true\nBreakAfterOpenBracketBracedList: true\n"
          "BreakBeforeCloseBracketBracedList: false\n"_str,
          values,
          "void f() {\n    int values[] {\n        first_long_value,\n        second_long_value,\n"
          "        third_long_value};\n}\n"_str },
        { "ColumnLimit: 40\nBinPackArguments: false\nCpp11BracedListStyle: true\n"
          "SpaceBeforeCpp11BracedList: true\nBreakAfterOpenBracketBracedList: false\n"
          "BreakBeforeCloseBracketBracedList: true\n"_str,
          values,
          "void f() {\n    int values[] {first_long_value,\n        second_long_value,\n"
          "        third_long_value};\n}\n"_str },
        { "ColumnLimit: 40\nBinPackArguments: false\nCpp11BracedListStyle: false\n"
          "SpaceBeforeCpp11BracedList: true\nBreakAfterOpenBracketBracedList: true\n"
          "BreakBeforeCloseBracketBracedList: true\n"_str,
          values,
          "void f() {\n    int values[] {\n        first_long_value,\n        second_long_value,\n"
          "        third_long_value\n    };\n}\n"_str },
        { "ColumnLimit: 40\nBinPackArguments: false\nCpp11BracedListStyle: false\n"
          "SpaceBeforeCpp11BracedList: true\nBreakAfterOpenBracketBracedList: false\n"
          "BreakBeforeCloseBracketBracedList: false\n"_str,
          values,
          "void f() {\n    int values[] {\n        first_long_value,\n        second_long_value,\n"
          "        third_long_value\n    };\n}\n"_str },
    };
    for (const auto& test : cases) expect_style_output(test);
}

TEST(BuiltinFormat, KeepsWholeNextLineArgumentsSeparateFromParametersAndConstructors) {
    constexpr auto call =
        "void f(){FunctionCallWithReallyLongName(first_value,second_value);}\n"_str;
    constexpr auto        values = "auto variable_with_long_name={first_value,second_value};\n"_str;
    const FormatStyleCase cases[] = {
        { "ColumnLimit: 40\nBinPackArguments: false\nAllowAllArgumentsOnNextLine: true\n"_str,
          call,
          "void f() {\n    FunctionCallWithReallyLongName(\n        first_value, second_value);\n}\n"_str },
        { "ColumnLimit: 40\nBinPackArguments: false\nAllowAllArgumentsOnNextLine: false\n"_str,
          call,
          "void f() {\n    FunctionCallWithReallyLongName(\n        first_value,\n        second_value);\n}\n"_str },
        { "ColumnLimit: 34\nBinPackArguments: false\nAllowAllArgumentsOnNextLine: true\n"_str,
          "void f(){consume(first_value,second_value);}\n"_str,
          "void f() {\n    consume(first_value,\n        second_value);\n}\n"_str },
        { "ColumnLimit: 40\nBinPackArguments: false\nAllowAllArgumentsOnNextLine: true\n"_str,
          values,
          "auto variable_with_long_name = {\n    first_value, second_value};\n"_str },
        { "ColumnLimit: 40\nBinPackArguments: false\nAllowAllArgumentsOnNextLine: false\n"_str,
          values,
          "auto variable_with_long_name = {\n    first_value,\n    second_value};\n"_str },
        { "ColumnLimit: 40\nBinPackParameters: OnePerLine\n"
          "AllowAllParametersOfDeclarationOnNextLine: false\nAllowAllArgumentsOnNextLine: true\n"_str,
          "void FunctionCallWithReallyLongName(int first,int second);\n"_str,
          "void FunctionCallWithReallyLongName(\n    int first,\n    int second);\n"_str },
        { "ColumnLimit: 40\nPackConstructorInitializers: Never\nAllowAllArgumentsOnNextLine: true\n"_str,
          "struct Pair{Pair():first(x),second(y){}};\n"_str,
          "struct Pair {\n    Pair()\n        : first(x),\n          second(y) {\n    }\n};\n"_str },
        { "ColumnLimit: 24\nBinPackArguments: false\nAllowAllArgumentsOnNextLine: true\n"
          "BreakBeforeCloseBracketFunction: true\n"_str,
          "void f(){very_long_call(first,secondxxx);}\n"_str,
          "void f() {\n    very_long_call(\n        first, secondxxx\n    );\n}\n"_str },
        { "ColumnLimit: 24\nBinPackArguments: false\nAllowAllArgumentsOnNextLine: true\n"
          "Cpp11BracedListStyle: false\nSpaceBeforeCpp11BracedList: true\n"_str,
          "void f(){int values[]{first,secondxxx};}\n"_str,
          "void f() {\n    int values[] {\n        first, secondxxx\n    };\n}\n"_str },
    };
    for (const auto& test : cases) expect_style_output(test);
}

TEST(BuiltinFormat, KeepsControlBracketKindsAndClosingStateSeparate) {
    constexpr auto source = "void f(){if(first_condition&&second_condition){run();}"
                            "while(first_condition&&second_condition){run();}"
                            "switch(first_operand+second_operand){default:run();}}\n"_str;
    constexpr auto only_if =
        "void f() {\n    if (\n        first_condition &&\n        second_condition\n    ) {\n"
        "        run();\n    }\n    while (first_condition &&\n        second_condition) {\n"
        "        run();\n    }\n    switch (first_operand +\n        second_operand) {\n"
        "    default: run();\n    }\n}\n"_str;
    const FormatStyleCase cases[] = {
        { "ColumnLimit: 40\nBreakAfterOpenBracketIf: true\nBreakBeforeCloseBracketIf: true\n"
          "BreakBeforeBraces: Custom\nBraceWrapping:\n  AfterControlStatement: MultiLine\n"_str,
          "void f(){if(first_condition&&second_condition){run();}}\n"_str,
          "void f() {\n    if (\n        first_condition &&\n        second_condition\n    )\n"
          "    {\n        run();\n    }\n}\n"_str },
        { "ColumnLimit: 100\nBreakBeforeBraces: Custom\n"
          "BraceWrapping:\n  AfterControlStatement: MultiLine\n"_str,
          "void f(){if(true\n && false){run();}}\n"_str,
          "void f() {\n    if (true && false) {\n        run();\n    }\n}\n"_str },
        { "ColumnLimit: 40\nAlignOperands: false\nAllowShortCaseLabelsOnASingleLine: true\n"
          "BreakAfterOpenBracketIf: true\nBreakBeforeCloseBracketIf: true\n"_str,
          source,
          only_if },
        { "ColumnLimit: 40\nAlignOperands: false\nAllowShortCaseLabelsOnASingleLine: true\n"
          "AlignAfterOpenBracket: BlockIndent\n"_str,
          source,
          only_if },
        { "ColumnLimit: 40\nAlignOperands: false\nAllowShortCaseLabelsOnASingleLine: true\n"
          "AlignAfterOpenBracket: AlwaysBreak\n"_str,
          source,
          "void f() {\n    if (\n        first_condition &&\n        second_condition) {\n"
          "        run();\n    }\n    while (first_condition &&\n        second_condition) {\n"
          "        run();\n    }\n    switch (first_operand +\n        second_operand) {\n"
          "    default: run();\n    }\n}\n"_str },
        { "ColumnLimit: 40\nAlignOperands: false\nAllowShortCaseLabelsOnASingleLine: true\n"
          "BreakAfterOpenBracketLoop: true\nBreakBeforeCloseBracketLoop: true\n"_str,
          source,
          "void f() {\n    if (first_condition &&\n        second_condition) {\n        run();\n   "
          " }\n"
          "    while (\n        first_condition &&\n        second_condition\n    ) {\n"
          "        run();\n    }\n    switch (first_operand +\n        second_operand) {\n"
          "    default: run();\n    }\n}\n"_str },
        { "ColumnLimit: 40\nAlignOperands: false\nAllowShortCaseLabelsOnASingleLine: true\n"
          "BreakAfterOpenBracketSwitch: true\nBreakBeforeCloseBracketSwitch: true\n"_str,
          source,
          "void f() {\n    if (first_condition &&\n        second_condition) {\n        run();\n   "
          " }\n"
          "    while (first_condition &&\n        second_condition) {\n        run();\n    }\n"
          "    switch (\n        first_operand + second_operand\n    ) {\n    default: run();\n    }\n}\n"_str },
        { "ColumnLimit: 40\nAlignOperands: false\nAllowShortCaseLabelsOnASingleLine: true\n"
          "BreakAfterOpenBracketIf: true\nBreakAfterOpenBracketLoop: true\n"
          "BreakAfterOpenBracketSwitch: true\nBreakBeforeCloseBracketIf: false\n"
          "BreakBeforeCloseBracketLoop: false\nBreakBeforeCloseBracketSwitch: false\n"_str,
          source,
          "void f() {\n    if (\n        first_condition &&\n        second_condition) {\n"
          "        run();\n    }\n    while (\n        first_condition &&\n        "
          "second_condition) {\n"
          "        run();\n    }\n    switch (\n        first_operand +\n        second_operand) "
          "{\n"
          "    default: run();\n    }\n}\n"_str },
        { "ColumnLimit: 40\nAlignOperands: false\nBreakAfterOpenBracketLoop: true\n"
          "BreakBeforeCloseBracketLoop: true\nBreakAfterOpenBracketIf: true\n"
          "BreakBeforeCloseBracketIf: true\n"_str,
          "void f(){for(int index=0;index<limit;++index){run();}for(auto item:items){run();}"
          "do{run();}while(first_condition&&second_condition);"
          "if constexpr(first_condition&&second_condition){run();}}\n"_str,
          "void f() {\n    for (\n        int index = 0;\n        index < limit;\n        ++index\n"
          "    ) {\n        run();\n    }\n    for (auto item : items) {\n        run();\n    }\n"
          "    do {\n        run();\n    } while (\n        first_condition &&\n        "
          "second_condition\n"
          "    );\n    if constexpr (\n        first_condition &&\n        second_condition\n    ) "
          "{\n"
          "        run();\n    }\n}\n"_str },
    };
    for (const auto& test : cases) expect_style_output(test);
}

TEST(BuiltinFormat, BreaksOnlyTheSelectedBinaryAndPairedTernarySides) {
    constexpr auto binary = "int long_result_variable=first_value;"
                            "int sum=first_value+second_value+third_value;\n"_str;
    constexpr auto conditional =
        "int result=long_condition?long_first_value:long_second_value;\n"_str;
    const FormatStyleCase cases[] = {
        { "ColumnLimit: 32\nAlignOperands: false\nBreakBeforeBinaryOperators: None\n"_str,
          binary,
          "int long_result_variable =\n    first_value;\nint sum = first_value +\n"
          "    second_value + third_value;\n"_str },
        { "ColumnLimit: 32\nAlignOperands: false\nBreakBeforeBinaryOperators: NonAssignment\n"_str,
          binary,
          "int long_result_variable =\n    first_value;\nint sum = first_value\n"
          "    + second_value\n    + third_value;\n"_str },
        { "ColumnLimit: 32\nAlignOperands: false\nBreakBeforeBinaryOperators: All\n"_str,
          binary,
          "int long_result_variable\n    = first_value;\nint sum = first_value\n"
          "    + second_value\n    + third_value;\n"_str },
        { "ColumnLimit: 32\nAlignOperands: false\nBreakBeforeBinaryOperators: All\n"
          "PointerAlignment: Left\n"_str,
          "void f(){long_result_variable+=first_value;int *pointer;int value=-*pointer;}\n"_str,
          "void f() {\n    long_result_variable\n        += first_value;\n    int* pointer;\n"
          "    int value = -*pointer;\n}\n"_str },
        { "ColumnLimit: 32\nAlignOperands: false\nBreakBeforeTernaryOperators: true\n"_str,
          conditional,
          "int result = long_condition\n    ? long_first_value\n    : long_second_value;\n"_str },
        { "ColumnLimit: 32\nAlignOperands: false\nBreakBeforeTernaryOperators: false\n"_str,
          conditional,
          "int result = long_condition ?\n    long_first_value :\n    long_second_value;\n"_str },
        { "ColumnLimit: 36\nAlignOperands: false\nBreakBeforeTernaryOperators: true\n"_str,
          "int result=outer_condition?first_value:inner_condition?second_value:third_value;\n"_str,
          "int result = outer_condition\n    ? first_value\n    : inner_condition\n"
          "        ? second_value\n        : third_value;\n"_str },
        { "ColumnLimit: 0\nBreakBeforeBinaryOperators: All\nBreakBeforeTernaryOperators: true\n"
          "PointerAlignment: Left\nBreakAfterOpenBracketLoop: true\nBreakBeforeCloseBracketLoop: true\n"_str,
          "void f(){for(int* p=first;p!=last;++p){run(p);}int x=+ +value;}\n"_str,
          "void f() {\n    for (int* p = first; p != last; ++p) {\n        run(p);\n    }\n"
          "    int x = + +value;\n}\n"_str },
        { "ColumnLimit: 0\nBreakBeforeBinaryOperators: All\nBreakBeforeTernaryOperators: true\n"
          "AllowShortCaseLabelsOnASingleLine: true\n"_str,
          "void f(){for(auto x:items){switch(x){case 0:break;default:run();}}}\n"_str,
          "void f() {\n    for (auto x : items) {\n        switch (x) {\n        case 0: break;\n"
          "        default: run();\n        }\n    }\n}\n"_str },
        { "ColumnLimit: 20\nBreakBeforeBinaryOperators: All\nBreakBeforeTernaryOperators: true\n"
          "PointerAlignment: Left\n"_str,
          "#define PICK(c,a,b) ((c)?(a):(b))\n// lito-format off\n"
          "int x=condition?first:second;\n// lito-format on\nint *pointer;\n"_str,
          "#define PICK(c,a,b) ((c)?(a):(b))\n// lito-format off\n"
          "int x=condition?first:second;\n// lito-format on\nint* pointer;\n"_str },
    };
    for (const auto& test : cases) expect_style_output(test);
}

TEST(BuiltinFormat, AlignsReferencesAndDerivesEachFileFromOriginalDeclarations) {
    constexpr auto        declarations = "int *pointer;int &lref;int &&rref;\n"_str;
    constexpr auto        left_votes   = "int* a;int* b;int* c;int *d;int &ref;\n"_str;
    const FormatStyleCase cases[]      = {
        { "PointerAlignment: Left\nReferenceAlignment: Pointer\n"_str,
          declarations,
          "int* pointer;\nint& lref;\nint&& rref;\n"_str },
        { "PointerAlignment: Right\nReferenceAlignment: Left\n"_str,
          declarations,
          "int *pointer;\nint& lref;\nint&& rref;\n"_str },
        { "PointerAlignment: Left\nReferenceAlignment: Right\n"_str,
          declarations,
          "int* pointer;\nint &lref;\nint &&rref;\n"_str },
        { "PointerAlignment: Left\nReferenceAlignment: Middle\n"_str,
          declarations,
          "int* pointer;\nint & lref;\nint && rref;\n"_str },
        { "PointerAlignment: Left\nReferenceAlignment: Right\n"_str,
          "int *f(int *p,int &r,int &&rr){return p;}\n"_str,
          "int* f(int* p, int &r, int &&rr) {\n    return p;\n}\n"_str },
        { "DerivePointerAlignment: true\nPointerAlignment: Right\nReferenceAlignment: Right\n"_str,
          left_votes,
          "int* a;\nint* b;\nint* c;\nint* d;\nint& ref;\n"_str },
        { "DerivePointerAlignment: true\nPointerAlignment: Left\nReferenceAlignment: Left\n"_str,
          "int *a;int *b;int *c;int*d;int& ref;\n"_str,
          "int *a;\nint *b;\nint *c;\nint *d;\nint &ref;\n"_str },
        { "DerivePointerAlignment: true\nPointerAlignment: Right\nReferenceAlignment: Left\n"_str,
          "int* left;int *right;int * middle;int*none;int & ref;\n"_str,
          "int *left;\nint *right;\nint *middle;\nint *none;\nint &ref;\n"_str },
        { "DerivePointerAlignment: false\nPointerAlignment: Right\nReferenceAlignment: Left\n"_str,
          left_votes,
          "int *a;\nint *b;\nint *c;\nint *d;\nint& ref;\n"_str },
        { "DerivePointerAlignment: true\nPointerAlignment: Left\nReferenceAlignment: Left\n"_str,
          "#define LEFT int* macro_a;int* macro_b;\n"
          "// lito-format off\nint* off_a;int* off_b;\n// lito-format on\n"
          "#if 1\nint* selected_a;int* selected_b;\n#endif\nint *editable;\n"_str,
          "#define LEFT int* macro_a;int* macro_b;\n"
          "// lito-format off\nint* off_a;int* off_b;\n// lito-format on\n"
          "#if 1\nint* selected_a;int* selected_b;\n#endif\nint *editable;\n"_str },
    };
    for (const auto& test : cases) expect_style_output(test);
}

TEST(BuiltinFormat, SpacesPointerQualifiersWithoutChangingExpressionRoles) {
    constexpr auto        declarations = "void * const * x;void * volatile * y;\n"_str;
    const FormatStyleCase cases[]      = {
        { "PointerAlignment: Left\nSpaceAroundPointerQualifiers: Default\n"_str,
          declarations,
          "void* const* x;\nvoid* volatile* y;\n"_str },
        { "PointerAlignment: Left\nSpaceAroundPointerQualifiers: Before\n"_str,
          declarations,
          "void* const* x;\nvoid* volatile* y;\n"_str },
        { "PointerAlignment: Left\nSpaceAroundPointerQualifiers: After\n"_str,
          declarations,
          "void* const * x;\nvoid* volatile * y;\n"_str },
        { "PointerAlignment: Left\nSpaceAroundPointerQualifiers: Both\n"_str,
          declarations,
          "void* const * x;\nvoid* volatile * y;\n"_str },
        { "PointerAlignment: Right\nSpaceAroundPointerQualifiers: Default\n"_str,
          declarations,
          "void *const *x;\nvoid *volatile *y;\n"_str },
        { "PointerAlignment: Right\nSpaceAroundPointerQualifiers: Both\n"_str,
          declarations,
          "void * const *x;\nvoid * volatile *y;\n"_str },
        { "PointerAlignment: Middle\nSpaceAroundPointerQualifiers: After\n"_str,
          declarations,
          "void * const * x;\nvoid * volatile * y;\n"_str },
        { "PointerAlignment: Left\nReferenceAlignment: Middle\n"
          "SpaceAroundPointerQualifiers: Both\n"_str,
          "int f(int a,int b){const int x=1;int *p=&a;int &&r=make();return a*b&&*p;}\n"_str,
          "int f(int a, int b) {\n    const int x = 1;\n    int* p = &a;\n"
          "    int && r = make();\n    return a * b && *p;\n}\n"_str },
    };
    for (const auto& test : cases) expect_style_output(test);
}

TEST(BuiltinFormat, SeparatesBitfieldCaseArrayAndGotoRoles) {
    constexpr auto fields = "struct S{unsigned bits:3;unsigned :0;};\n"_str;
    constexpr auto arrays =
        "[[nodiscard]] int f(){int values[2][3];auto [first, second] = values;"
        "auto pick=[](){return 0;};switch(values[0][1]){case 1:break;default:break;}"
        "return pick();}\n"_str;
    constexpr auto labels =
        "void f(){top:goto done;if(true){inner:again:;goto inner;}done:;}\n"_str;
    const FormatStyleCase cases[] = {
        { "BitFieldColonSpacing: Both\n"_str,
          fields,
          "struct S {\n    unsigned bits : 3;\n    unsigned : 0;\n};\n"_str },
        { "BitFieldColonSpacing: None\n"_str,
          fields,
          "struct S {\n    unsigned bits:3;\n    unsigned:0;\n};\n"_str },
        { "BitFieldColonSpacing: Before\n"_str,
          fields,
          "struct S {\n    unsigned bits :3;\n    unsigned :0;\n};\n"_str },
        { "BitFieldColonSpacing: After\n"_str,
          fields,
          "struct S {\n    unsigned bits: 3;\n    unsigned: 0;\n};\n"_str },
        { "SpaceBeforeSquareBrackets: true\nSpaceBeforeCaseColon: true\n"
          "AllowShortCaseLabelsOnASingleLine: true\nAllowShortLambdasOnASingleLine: All\n"_str,
          arrays,
          "[[nodiscard]] int f() {\n    int values [2][3];\n"
          "    auto [first, second] = values;\n    auto pick = []() { return 0; };\n"
          "    switch (values [0][1]) {\n    case 1 : break;\n    default : break;\n    }\n"
          "    return pick();\n}\n"_str },
        { "SpaceBeforeSquareBrackets: false\nSpacesInSquareBrackets: true\n"
          "SpaceBeforeCaseColon: false\nAllowShortCaseLabelsOnASingleLine: true\n"
          "AllowShortLambdasOnASingleLine: All\n"_str,
          "void f(){int values [2][3];switch(values [0][1]){case 1 :break;default :break;}"
          "auto pick=[](){return 0;};}\n"_str,
          "void f() {\n    int values[ 2 ][ 3 ];\n    switch (values[ 0 ][ 1 ]) {\n"
          "    case 1: break;\n    default: break;\n    }\n"
          "    auto pick = []() { return 0; };\n}\n"_str },
        { "IndentGotoLabels: true\n"_str,
          labels,
          "void f() {\ntop:\n    goto done;\n    if (true) {\n    inner:\n    again:\n"
          "        ;\n        goto inner;\n    }\ndone:\n    ;\n}\n"_str },
        { "IndentGotoLabels: false\n"_str,
          labels,
          "void f() {\ntop:\n    goto done;\n    if (true) {\ninner:\nagain:\n"
          "        ;\n        goto inner;\n    }\ndone:\n    ;\n}\n"_str },
        { "BitFieldColonSpacing: None\nSpaceBeforeCaseColon: true\nIndentGotoLabels: false\n"
          "AllowShortCaseLabelsOnASingleLine: true\n"_str,
          "struct S:Base{S():value(1){}int value;};"
          "void f(){for(auto item:items){switch(item){case 1:break;}}"
          "int value=condition?first:second;finish:goto finish;}\n"_str,
          "struct S : Base {\n    S() : value(1) {\n    }\n    int value;\n};\n"
          "void f() {\n    for (auto item : items) {\n        switch (item) {\n"
          "        case 1 : break;\n        }\n    }\n"
          "    int value = condition ? first : second;\nfinish:\n    goto finish;\n}\n"_str },
        { "PointerAlignment: Left\n"_str,
          "OPAQUE_MACRO( int* raw, value+value );\nstruct UPPER{UPPER(){}};\n"_str,
          "OPAQUE_MACRO( int* raw, value+value );\n"
          "struct UPPER {\n    UPPER() {\n    }\n};\n"_str },
    };
    for (const auto& test : cases) expect_style_output(test);
}

TEST(BuiltinFormat, OwnsAccessModifierEmptyLinesBeforeAndAfterLabels) {
    constexpr auto        source  = "class C{\npublic:\n\nint a;\n\nprotected:\n\nprivate:\n\n"
                                    "int b;\npublic:\n};\n"_str;
    const FormatStyleCase cases[] = {
        { "AccessModifierOffset: -4\nEmptyLineBeforeAccessModifier: Never\n"
          "EmptyLineAfterAccessModifier: Never\n"_str,
          source,
          "class C {\npublic:\n    int a;\nprotected:\nprivate:\n    int b;\npublic:\n};\n"_str },
        { "AccessModifierOffset: -4\nEmptyLineBeforeAccessModifier: Leave\n"
          "EmptyLineAfterAccessModifier: Leave\n"_str,
          source,
          "class C {\npublic:\n\n    int a;\n\nprotected:\n\nprivate:\n\n"
          "    int b;\npublic:\n};\n"_str },
        { "AccessModifierOffset: -4\nEmptyLineBeforeAccessModifier: LogicalBlock\n"
          "EmptyLineAfterAccessModifier: Never\nMaxEmptyLinesToKeep: 0\n"_str,
          source,
          "class C {\npublic:\n    int a;\n\nprotected:\nprivate:\n    int b;\n\npublic:\n};\n"_str },
        { "AccessModifierOffset: -4\nEmptyLineBeforeAccessModifier: Always\n"
          "EmptyLineAfterAccessModifier: Never\nMaxEmptyLinesToKeep: 0\n"_str,
          source,
          "class C {\npublic:\n    int a;\n\nprotected:\n\nprivate:\n    int b;\n\npublic:\n};\n"_str },
        { "AccessModifierOffset: -4\nEmptyLineBeforeAccessModifier: Never\n"
          "EmptyLineAfterAccessModifier: Always\nMaxEmptyLinesToKeep: 0\n"_str,
          source,
          "class C {\npublic:\n\n    int a;\nprotected:\nprivate:\n\n    int b;\npublic:\n};\n"_str },
        { "AccessModifierOffset: -4\nEmptyLineBeforeAccessModifier: LogicalBlock\n"
          "EmptyLineAfterAccessModifier: Always\n"_str,
          "class C{public:int a;\n// keep member comment\nprotected:int b;private:};\n"_str,
          "class C {\npublic:\n\n    int a;\n    // keep member comment\nprotected:\n\n"
          "    int b;\n\nprivate:\n};\n"_str },
        { "IndentAccessModifiers: true\nAccessModifierOffset: -100\n"
          "EmptyLineBeforeAccessModifier: Always\nEmptyLineAfterAccessModifier: Always\n"
          "MaxEmptyLinesToKeep: 0\n"_str,
          "class C{int before;public:int after;protected:};\n"_str,
          "class C {\n        int before;\n\n    public:\n\n        int after;\n\n"
          "    protected:\n};\n"_str },
    };
    for (const auto& test : cases) expect_style_output(test);
}

TEST(BuiltinFormat, SeparatesConstructorBreakPositionsFromPacking) {
    constexpr auto        short_list  = "struct S{S():first(1),second(2){}};\n"_str;
    constexpr auto        long_header = "struct S{S(int value):first(111),second(222){}};\n"_str;
    const FormatStyleCase cases[]     = {
        { "ColumnLimit: 0\nPackConstructorInitializers: Never\n"
          "BreakConstructorInitializers: BeforeColon\n"_str,
          short_list,
          "struct S {\n    S()\n        : first(1),\n          second(2) {\n    }\n};\n"_str },
        { "ColumnLimit: 0\nPackConstructorInitializers: Never\n"
          "BreakConstructorInitializers: BeforeComma\n"_str,
          short_list,
          "struct S {\n    S()\n        : first(1)\n        , second(2) {\n    }\n};\n"_str },
        { "ColumnLimit: 0\nPackConstructorInitializers: Never\n"
          "BreakConstructorInitializers: AfterColon\n"_str,
          short_list,
          "struct S {\n    S() :\n        first(1),\n        second(2) {\n    }\n};\n"_str },
        { "ColumnLimit: 0\nPackConstructorInitializers: NextLineOnly\n"
          "BreakConstructorInitializers: BeforeColon\n"_str,
          short_list,
          "struct S {\n    S()\n        : first(1), second(2) {\n    }\n};\n"_str },
        { "ColumnLimit: 100\nPackConstructorInitializers: NextLineOnly\n"
          "BreakConstructorInitializers: BeforeComma\n"_str,
          short_list,
          "struct S {\n    S()\n        : first(1), second(2) {\n    }\n};\n"_str },
        { "ColumnLimit: 28\nPackConstructorInitializers: NextLineOnly\n"
          "BreakConstructorInitializers: AfterColon\n"_str,
          "struct S{S():first(11111111),second(22222222){}};\n"_str,
          "struct S {\n    S() :\n        first(11111111),\n        second(22222222) {\n    }\n};\n"_str },
        { "ColumnLimit: 36\nPackConstructorInitializers: NextLine\n"
          "BreakConstructorInitializers: BeforeColon\n"_str,
          long_header,
          "struct S {\n    S(int value)\n        : first(111), second(222) {\n    }\n};\n"_str },
        { "ColumnLimit: 36\nPackConstructorInitializers: CurrentLine\n"
          "BreakConstructorInitializers: BeforeColon\n"_str,
          long_header,
          "struct S {\n    S(int value)\n        : first(111),\n          second(222) {\n    }\n};\n"_str },
        { "ColumnLimit: 100\nPackConstructorInitializers: BinPack\n"
          "BreakConstructorInitializers: AfterColon\n"_str,
          short_list,
          "struct S {\n    S() : first(1), second(2) {\n    }\n};\n"_str },
        { "ColumnLimit: 100\nPackConstructorInitializers: BinPack\n"
          "BreakConstructorInitializers: BeforeComma\n"_str,
          short_list,
          "struct S {\n    S()\n        : first(1)\n        , second(2) {\n    }\n};\n"_str },
    };
    for (const auto& test : cases) expect_style_output(test);
}

TEST(BuiltinFormat, SelectsInheritanceColonAndCommaBreaksWithoutRewritingBases) {
    constexpr auto        source  = "class Derived:public First,public Second{int value;};\n"_str;
    const FormatStyleCase cases[] = {
        { "ColumnLimit: 32\nBreakInheritanceList: BeforeColon\n"_str,
          "class Derived:public Base<int>,public Second{int value;};\n"_str,
          "class Derived\n    : public Base<int>,\n      public Second {\n    int value;\n};\n"_str },
        { "ColumnLimit: 32\nBreakInheritanceList: BeforeComma\n"_str,
          source,
          "class Derived\n    : public First\n    , public Second {\n    int value;\n};\n"_str },
        { "ColumnLimit: 100\nBreakInheritanceList: BeforeComma\n"_str,
          source,
          "class Derived\n    : public First\n    , public Second {\n    int value;\n};\n"_str },
        { "ColumnLimit: 32\nBreakInheritanceList: AfterColon\n"_str,
          source,
          "class Derived :\n    public First,\n    public Second {\n    int value;\n};\n"_str },
        { "ColumnLimit: 32\nBreakInheritanceList: BeforeColon\n"
          "ConstructorInitializerIndentWidth: 2\nContinuationIndentWidth: 8\n"_str,
          source,
          "class Derived\n  : public First,\n    public Second {\n    int value;\n};\n"_str },
        { "ColumnLimit: 100\nBreakInheritanceList: AfterComma\n"_str,
          source,
          "class Derived : public First,\n                public Second {\n    int value;\n};\n"_str },
        { "ColumnLimit: 0\nBreakInheritanceList: BeforeColon\n"_str,
          "// lito-format off\nclass Raw:public A,public B{};\n// lito-format on\n"
          "class Short:public Base<int>{};\n"_str,
          "// lito-format off\nclass Raw:public A,public B{};\n// lito-format on\n"
          "class Short : public Base<int> {\n};\n"_str },
        { "ColumnLimit: 40\nBreakInheritanceList: BeforeColon\n"_str,
          "class Derived:public Base<int,Value>,public Second{int value;};\n"_str,
          "class Derived\n    : public Base<int, Value>,\n      public Second {\n"
          "    int value;\n};\n"_str },
    };
    for (const auto& test : cases) expect_style_output(test);
}

TEST(BuiltinFormat, SpacesOnlyEmptyBracesAlreadySelectedForTheSameLine) {
    constexpr auto source =
        "void f(){}class C{};namespace n{};auto action=[](){};int value{};\n"_str;
    const FormatStyleCase cases[] = {
        { "SpaceInEmptyBraces: Always\nAllowShortFunctionsOnASingleLine: All\n"
          "AllowShortLambdasOnASingleLine: All\nCpp11BracedListStyle: false\n"
          "SpaceBeforeCpp11BracedList: true\nBreakBeforeBraces: Custom\nBraceWrapping:\n"
          "  AfterClass: true\n  AfterNamespace: true\n  SplitEmptyRecord: false\n"
          "  SplitEmptyNamespace: false\n"_str,
          source,
          "void f() { }\nclass C\n{ };\nnamespace n\n{ };\nauto action = []() { };\n"
          "int value { };\n"_str },
        { "SpaceInEmptyBraces: Block\nAllowShortFunctionsOnASingleLine: All\n"
          "AllowShortLambdasOnASingleLine: All\nCpp11BracedListStyle: false\n"
          "SpaceBeforeCpp11BracedList: true\nBreakBeforeBraces: Custom\nBraceWrapping:\n"
          "  AfterClass: true\n  AfterNamespace: true\n  SplitEmptyRecord: false\n"
          "  SplitEmptyNamespace: false\n"_str,
          source,
          "void f() { }\nclass C\n{ };\nnamespace n\n{ };\nauto action = []() { };\n"
          "int value {};\n"_str },
        { "SpaceInEmptyBraces: Never\nAllowShortFunctionsOnASingleLine: All\n"
          "AllowShortLambdasOnASingleLine: All\nCpp11BracedListStyle: false\n"
          "SpaceBeforeCpp11BracedList: true\nBreakBeforeBraces: Custom\nBraceWrapping:\n"
          "  AfterClass: true\n  AfterNamespace: true\n  SplitEmptyRecord: false\n"
          "  SplitEmptyNamespace: false\n"_str,
          source,
          "void f() {}\nclass C\n{};\nnamespace n\n{};\nauto action = []() {};\n"
          "int value {};\n"_str },
        { "SpaceInEmptyBraces: Always\nSpaceInEmptyBlock: false\n"
          "Cpp11BracedListStyle: true\nSpaceInEmptyParentheses: false\n"
          "AllowShortFunctionsOnASingleLine: All\n"_str,
          "void f(){}int value{};\n"_str,
          "void f() { }\nint value{};\n"_str },
        { "SpaceInEmptyBraces: Never\nCpp11BracedListStyle: true\n"
          "SpaceInEmptyParentheses: true\n"_str,
          "int value{};\n"_str,
          "int value{ };\n"_str },
        { "SpaceInEmptyBraces: Never\nSpaceInEmptyBlock: true\n"
          "AllowShortFunctionsOnASingleLine: All\nCpp11BracedListStyle: false\n"_str,
          "void f(){}int value{};\n"_str,
          "void f() { }\nint value{};\n"_str },
        { "SpaceInEmptyBlock: true\nSpaceInEmptyBraces: Never\n"
          "AllowShortFunctionsOnASingleLine: All\nCpp11BracedListStyle: false\n"_str,
          "void f(){}int value{};\n"_str,
          "void f() { }\nint value{};\n"_str },
        { "SpaceInEmptyBraces: Always\n"_str,
          "void f(){}class C{};namespace n{};auto action=[](){};\n"_str,
          "void f() {\n}\nclass C {\n};\nnamespace n {\n};\nauto action = []() {\n};\n"_str },
    };
    for (const auto& test : cases) expect_style_output(test);
}

TEST(BuiltinFormat, KeepsShortEnumsBoundedByCommentsProtectionAndColumns) {
    constexpr auto        enumerators = "enum E{A=1,B=2,};enum Empty{};\n"_str;
    const FormatStyleCase cases[]     = {
        { "AllowShortEnumsOnASingleLine: true\nBreakBeforeBraces: Custom\n"
          "BraceWrapping:\n  AfterEnum: true\n"_str,
          enumerators,
          "enum E\n{\n    A = 1,\n    B = 2,\n};\nenum Empty\n{\n};\n"_str },
        { "AllowShortEnumsOnASingleLine: false\nBreakBeforeBraces: Custom\n"
          "BraceWrapping:\n  AfterEnum: true\n"_str,
          enumerators,
          "enum E\n{\n    A = 1,\n    B = 2,\n};\nenum Empty\n{\n};\n"_str },
        { "AllowShortEnumsOnASingleLine: true\nColumnLimit: 24\n"_str,
          "enum Long{FirstLongValue,SecondLongValue,ThirdLongValue};\n"_str,
          "enum Long {\n    FirstLongValue,\n    SecondLongValue,\n    ThirdLongValue\n};\n"_str },
        { "AllowShortEnumsOnASingleLine: true\nBreakBeforeBraces: Custom\n"
          "BraceWrapping:\n  AfterEnum: true\nAlignConsecutiveDeclarations: true\n"_str,
          "export module sample;enum class Plain{A,B};export enum class Short{A,B};"
          "export enum class Trailing{A,B,};\n"_str,
          "export module sample;\nenum class Plain\n{\n    A,\n    B\n};\n"
          "export enum class Short { A, B };\nexport enum class Trailing {\n    A,\n    B,\n};\n"_str },
        { "AllowShortEnumsOnASingleLine: true\n"_str,
          "// lito-format off\nenum Raw{A,B};\n// lito-format on\n"
          "enum E{\nA,\n// keep separator\nB,\n};\n"_str,
          "// lito-format off\nenum Raw{A,B};\n// lito-format on\n"
          "enum E {\n    A,\n    // keep separator\n    B,\n};\n"_str },
    };
    for (const auto& test : cases) expect_style_output(test);
}

TEST(BuiltinFormat, AppliesNamespaceEmptyLinePolicies) {
    const FormatStyleCase cases[] = {
        { "NamespaceIndentation: None\nWrapNamespaceBodyWithEmptyLines: Leave\n"
          "KeepEmptyLines:\n  AtStartOfBlock: false\n  AtEndOfBlock: false\n"_str,
          "namespace keep{\n\nint a;\n\n}\nnamespace tight{int b;}\nvoid f(){\n\nrun();\n\n}\n"_str,
          "namespace keep {\n\nint a;\n\n}\nnamespace tight {\nint b;\n}\n"
          "void f() {\n    run();\n}\n"_str },
        { "NamespaceIndentation: None\nWrapNamespaceBodyWithEmptyLines: Always\n"_str,
          "namespace outer{namespace inner{int a;}}\nnamespace empty{}\n"_str,
          "namespace outer {\nnamespace inner {\n\nint a;\n\n}\n}\nnamespace empty {\n\n}\n"_str },
        { "NamespaceIndentation: None\nWrapNamespaceBodyWithEmptyLines: Never\n"_str,
          "namespace n{\n\nint a;\n\n}\n"_str,
          "namespace n {\nint a;\n}\n"_str },
    };
    for (const auto& test : cases) expect_style_output(test);
}

TEST(BuiltinFormat, FormatsAroundProtectedTemplateSpellings) {
    expect_style_output({
        "AlignConsecutiveAssignments: true\nAllowShortFunctionsOnASingleLine: InlineOnly\n"
        "ColumnLimit: 80\n"_str,
        "using A=Box< T , U >;\nusing Longer=Box< T , U >;\n"
        "struct Bridge{auto get()->int{\nreturn trait_call< 0 >(this);\n}};\n"_str,
        "using A      = Box<T, U>;\nusing Longer = Box<T, U>;\n"
        "struct Bridge {\n    auto get() -> int { return trait_call< 0 >(this); }\n};\n"_str,
    });
}

TEST(BuiltinFormat, KeepsQualifiedCallsInExpressionLayout) {
    expect_style_output({
        "PointerAlignment: Left\n"_str,
        "void fire(Task* value){rstd::move(* value).wake();::ns::notify(& value);"
        "consume(* value);}\nauto ns::read(Task * value)->Task &;\n"_str,
        "void fire(Task* value) {\n    rstd::move(*value).wake();\n    ::ns::notify(&value);\n"
        "    consume(*value);\n}\nauto ns::read(Task* value) -> Task&;\n"_str,
    });
}

TEST(BuiltinFormat, DistinguishesExportBlocksAndBracedControlBodies) {
    expect_style_output({
        "AlignConsecutiveAssignments: true\nCpp11BracedListStyle: false\n"
        "SpaceBeforeCpp11BracedList: true\nAllowShortIfStatementsOnASingleLine: true\n"_str,
        "export module sample;\nexport{using A=int;using Longer=View<unsigned>;void run();}\n"
        "void check(bool ok){if(!ok) rstd::panic{\"completion source is not bound\"};}\n"_str,
        "export module sample;\nexport {\n    using A      = int;\n"
        "    using Longer = View<unsigned>;\n    void run();\n}\n"
        "void check(bool ok) {\n    if (!ok) rstd::panic { \"completion source is not bound\" };\n}\n"_str,
    });
}

TEST(BuiltinFormat, AlignsTemplateFieldsEnumInitializersAndWrappedAssignments) {
    expect_style_output({
        "ColumnLimit: 100\nPointerAlignment: Left\nAlignAfterOpenBracket: Align\n"
        "BinPackArguments: false\nAlignConsecutiveDeclarations: true\n"
        "AlignConsecutiveAssignments: true\n"_str,
        "struct Fields{void* data;size_t length;Option<Count> offset;unsigned flags;};\n"
        "enum class Mode{Read=1,Write=2,Completion=Read|Write,Wake=8,};\n"
        "void assignments(){auto first=1;auto result=outer_call(long_first_argument_name,"
        "second_argument_name_with_a_long_suffix,third_argument_name_with_a_long_suffix);"
        "auto last=2;}\n"_str,
        "struct Fields {\n    void*         data;\n    size_t        length;\n"
        "    Option<Count> offset;\n    unsigned      flags;\n};\n"
        "enum class Mode {\n    Read       = 1,\n    Write      = 2,\n"
        "    Completion = Read | Write,\n    Wake       = 8,\n};\n"
        "void assignments() {\n    auto first  = 1;\n"
        "    auto result = outer_call(long_first_argument_name,\n"
        "                             second_argument_name_with_a_long_suffix,\n"
        "                             third_argument_name_with_a_long_suffix);\n"
        "    auto last   = 2;\n}\n"_str,
    });
    expect_style_output({
        "ColumnLimit: 48\nAlignConsecutiveAssignments: true\n"
        "AlignOperands: Align\nBreakBeforeTernaryOperators: true\n"_str,
        "void "
        "configure(){entry.offset=ready()?primary():has_valid_offset()?stored_offset():missing();"
        "entry.read_write_flags=flags();}\n"_str,
        "void configure() {\n    entry.offset = ready()\n"
        "                   ? primary()\n                   : has_valid_offset()\n"
        "                     ? stored_offset()\n                     : missing();\n"
        "    entry.read_write_flags = flags();\n}\n"_str,
    });
}

TEST(BuiltinFormat, WrapsOuterInitializersAroundProtectedTemplates) {
    expect_style_output({
        "ColumnLimit: 100\nAlignAfterOpenBracket: Align\nBinPackArguments: false\n"
        "AllowAllArgumentsOnNextLine: false\n"
        "Cpp11BracedListStyle: false\nSpaceBeforeCpp11BracedList: true\n"_str,
        "auto read()->Operation{return Operation{PollSourceKind::Socket,descriptor,"
        "Storage::with< PollOperationKind::Read >(Read{data,length,None<u64>(),flags})};}\n"_str,
        "auto read() -> Operation {\n"
        "    return Operation { PollSourceKind::Socket,\n"
        "                       descriptor,\n"
        "                       Storage::with< PollOperationKind::Read >(\n"
        "                           Read { data, length, None<u64>(), flags }) };\n}\n"_str,
    });
}

TEST(BuiltinFormat, WrapsLongOperandsAndCallsAroundProtectedTemplates) {
    auto configuration = parse_style_configuration(
        "ColumnLimit: 88\nAlignAfterOpenBracket: Align\nBinPackArguments: false\n"
        "AllowAllArgumentsOnNextLine: true\n"_str);
    ASSERT_TRUE(configuration.is_ok());
    auto style = configuration->apply();
    auto source =
        "auto forward_message()->Result{"
        "return attach_source(PollOperation::recv_message(source.as_raw_fd(),"
        "payload.as<PollOperationKind::RecvMessage>().message->native_message()));}\n"
        "bool owns_operation(){return kind()==PollCommandKind::SubmitOperation && "
        "storage.as<PollCommandKind::SubmitOperation>() "
        ".owner.is<OperationOwnerTag::Attached>();}\n"
        "auto parse()->Result{return Some(tuple<ref<ffi::OsStr>, ref<ffi::OsStr>>("
        "ref<ffi::OsStr>(p,i),ref<ffi::OsStr>(p+i.to_primitive()+1,length-i-usize(1))));}\n"_str;
    auto formatted = format_source(format_test_source(source), style);
    ASSERT_TRUE(formatted.is_ok());
    EXPECT_TRUE(formatted->as_str().contains("tuple<ref<ffi::OsStr>, ref<ffi::OsStr>>"_str));
    auto width = usize {};
    for (auto byte : formatted->as_str().as_bytes()) {
        if (byte == u8('\n')) {
            EXPECT_LE(width, usize(88)) << FormatMessageText { formatted->as_str() };
            width = usize {};
        } else
            ++width;
    }
    EXPECT_LE(width, usize(88)) << FormatMessageText { formatted->as_str() };
    auto repeated = format_source(format_test_source(formatted->as_str()), style);
    ASSERT_TRUE(repeated.is_ok());
    EXPECT_EQ(repeated->as_str(), formatted->as_str());
}

TEST(BuiltinFormat, KeepsFirstArgumentWhenAnIfCallCanAlign) {
    expect_style_output({
        "ColumnLimit: 100\nAlignAfterOpenBracket: Align\nBinPackArguments: false\n"
        "AllowAllArgumentsOnNextLine: true\n"_str,
        "bool direct(){return m_state.compare_exchange_strong(expected,REGISTERING,"
        "sync::atomic::Ordering::Acquire,sync::atomic::Ordering::Acquire);}\n"
        "bool conditional(){if(m_state.compare_exchange_strong(expected,REGISTERING,"
        "sync::atomic::Ordering::Acquire,sync::atomic::Ordering::Acquire)){return true;}return false;}\n"_str,
        "bool direct() {\n    return m_state.compare_exchange_strong(\n"
        "        expected, REGISTERING, sync::atomic::Ordering::Acquire, "
        "sync::atomic::Ordering::Acquire);\n}\n"
        "bool conditional() {\n    if (m_state.compare_exchange_strong(expected,\n"
        "                                        REGISTERING,\n"
        "                                        sync::atomic::Ordering::Acquire,\n"
        "                                        sync::atomic::Ordering::Acquire)) {\n"
        "        return true;\n    }\n    return false;\n}\n"_str,
    });
    expect_style_output({
        "ColumnLimit: 100\nAlignAfterOpenBracket: Align\nBinPackArguments: false\n"
        "AllowAllArgumentsOnNextLine: true\n"_str,
        "bool conditional(){if(engine.compare_exchange_strong(first,second,"
        "Ordering::AcquireRelease,Ordering::AcquireRelease)){return true;}return false;}\n"_str,
        "bool conditional() {\n    if (engine.compare_exchange_strong(\n"
        "            first, second, Ordering::AcquireRelease, Ordering::AcquireRelease)) {\n"
        "        return true;\n    }\n    return false;\n}\n"_str,
    });
}

TEST(BuiltinFormat, AnchorsLambdaBodiesToPlannedSignaturesOrLexicalScopes) {
    constexpr auto nested =
        "void f(){consume_long_argument_list(invoke_long_callback_name([](){run();}),"
        "third_argument);}\n"_str;
    const FormatStyleCase cases[] = {
        { "ColumnLimit: 40\nAlignAfterOpenBracket: DontAlign\nBinPackArguments: false\n"
          "BreakAfterOpenBracketFunction: true\nBreakBeforeCloseBracketFunction: true\n"
          "AllowShortLambdasOnASingleLine: None\nLambdaBodyIndentation: Signature\n"_str,
          nested,
          "void f() {\n    consume_long_argument_list(\n        invoke_long_callback_name(\n"
          "            []() {\n                run();\n            }\n        ),\n"
          "        third_argument\n    );\n}\n"_str },
        { "ColumnLimit: 40\nAlignAfterOpenBracket: DontAlign\nBinPackArguments: false\n"
          "BreakAfterOpenBracketFunction: true\nBreakBeforeCloseBracketFunction: true\n"
          "AllowShortLambdasOnASingleLine: None\nLambdaBodyIndentation: Signature\n"_str,
          "void f(){consume_long_argument_list(invoke_long_callback_name([](){run();\n"
          "                stop();}),third_argument);}\n"_str,
          "void f() {\n    consume_long_argument_list(\n        invoke_long_callback_name(\n"
          "            []() {\n                run();\n                stop();\n            }\n"
          "        ),\n        third_argument\n    );\n}\n"_str },
        { "ColumnLimit: 40\nAlignAfterOpenBracket: DontAlign\nBinPackArguments: false\n"
          "BreakAfterOpenBracketFunction: true\nBreakBeforeCloseBracketFunction: true\n"
          "AllowShortLambdasOnASingleLine: None\nLambdaBodyIndentation: OuterScope\n"_str,
          nested,
          "void f() {\n    consume_long_argument_list(\n        invoke_long_callback_name(\n"
          "            []() {\n        run();\n    }\n        ),\n"
          "        third_argument\n    );\n}\n"_str },
        { "BreakBeforeBraces: Custom\nBraceWrapping:\n  BeforeLambdaBody: true\n"
          "  AfterControlStatement: Always\n  IndentBraces: true\n"
          "LambdaBodyIndentation: Signature\nAllowShortLambdasOnASingleLine: None\n"_str,
          "void f(){auto action=[](){if(true){run();}};}\n"_str,
          "void f() {\n    auto action = []()\n        {\n            if (true)\n                "
          "{\n"
          "                    run();\n                }\n        };\n}\n"_str },
        { "BreakBeforeBraces: Custom\nBraceWrapping:\n  BeforeLambdaBody: true\n"
          "  IndentBraces: true\nLambdaBodyIndentation: OuterScope\n"
          "AllowShortLambdasOnASingleLine: None\n"_str,
          "void f(){auto action=[](){run();};}\n"_str,
          "void f() {\n    auto action = []()\n        {\n            run();\n        };\n}\n"_str },
        { "BreakBeforeBraces: Custom\nBraceWrapping:\n  BeforeLambdaBody: true\n"
          "LambdaBodyIndentation: OuterScope\nAllowShortLambdasOnASingleLine: All\n"_str,
          "void f(){auto action=[](){return 1;};}\n"_str,
          "void f() {\n    auto action = []() { return 1; };\n}\n"_str },
    };
    for (const auto& test : cases) expect_style_output(test);
}

TEST(BuiltinFormat, WrapsReturnedMemberChainsBeforeTheirArguments) {
    expect_style_output({
        "ColumnLimit: 100\nAlignAfterOpenBracket: Align\nBinPackArguments: false\n"
        "AllowShortFunctionsOnASingleLine: None\nAllowShortLambdasOnASingleLine: None\n"_str,
        R"cpp(auto create(int input_value,int other_value)->Value<int>{
return other::ValueFactory::create_from_normalized_input(input_value,other_value).map([](other::ClassName value){return value;});
}
auto post(Job job)->bool{
return queue.post([job=move(job)]()mutable{job.run();}).is_ok();
}
auto get()->int{
return slots[slot_index(read.load(AtomicOrdering::Relaxed),max_allowed_capacity_slots)].get_registered_value();
}
)cpp"_str,
        R"cpp(auto create(int input_value, int other_value) -> Value<int> {
    return other::ValueFactory::create_from_normalized_input(input_value, other_value)
        .map([](other::ClassName value) {
            return value;
        });
}
auto post(Job job) -> bool {
    return queue
        .post([job = move(job)]() mutable {
            job.run();
        })
        .is_ok();
}
auto get() -> int {
    return slots[slot_index(read.load(AtomicOrdering::Relaxed), max_allowed_capacity_slots)]
        .get_registered_value();
}
)cpp"_str,
    });
}

TEST(BuiltinFormat, FormatsConstrainedConstructorsAndWrappedAlignedDeclarations) {
    expect_style_output({
        "ColumnLimit: 100\nAlignAfterOpenBracket: Align\nBinPackArguments: false\n"
        "BreakTemplateDeclarations: Yes\nAlignConsecutiveDeclarations: true\n"
        "AlignConsecutiveAssignments: true\nBreakAfterAttributes: Always\n"
        "AllowShortIfStatementsOnASingleLine: WithoutElse\n"
        "AllowShortLambdasOnASingleLine: None\nAllowShortFunctionsOnASingleLine: InlineOnly\n"
        "AlignOperands: Align\nBreakBeforeTernaryOperators: true\n"
        "Cpp11BracedListStyle: false\nSpaceBeforeCpp11BracedList: true\n"_str,
        R"cpp(struct Sink {
template<class T> using Value=Wrapper<T>;
using Status=int;
    USE_TRAIT(Sink)

    /// Delegate initialization to the implementation.
explicit Sink(int n) requires Comparable<int> : Sink(make(n)) {}
};
[[maybe_unused]] inline constexpr auto Main=42;
inline constexpr auto Secondary=0;

void save(){
decltype(source.read(0,0)) value{};
if(ready())consume();
else if(valid())flush();
if(retry())retry_action();
}
auto select() -> bool{
return output.write_text(this_value.state == LookupResult::NotFound ? "the requested item was not found" : "the requested item has an invalid encoding");
}
auto capture(int x,int y){
return enqueue(
  [x=wrap(x),
   &handle=prepare_long_capture_that_limits_the_column_for_another_capture(y)]{ handle.run(x); });
}
)cpp"_str,
        R"cpp(struct Sink {
    template <class T>
    using Value  = Wrapper<T>;
    using Status = int;
    USE_TRAIT(Sink)

    /// Delegate initialization to the implementation.
    explicit Sink(int n)
        requires Comparable<int>
        : Sink(make(n)) {}
};
[[maybe_unused]]
inline constexpr auto Main      = 42;
inline constexpr auto Secondary = 0;

void save() {
    decltype(source.read(0, 0)) value {};
    if (ready())
        consume();
    else if (valid())
        flush();
    if (retry()) retry_action();
}
auto select() -> bool {
    return output.write_text(this_value.state == LookupResult::NotFound
                                 ? "the requested item was not found"
                                 : "the requested item has an invalid encoding");
}
auto capture(int x, int y) {
    return enqueue([x       = wrap(x),
                    &handle = prepare_long_capture_that_limits_the_column_for_another_capture(y)] {
        handle.run(x);
    });
}
)cpp"_str,
    });
}

TEST(BuiltinFormat, FitsConditionalCallArgumentsAndConstructorInitializers) {
    expect_style_output({
        "ColumnLimit: 100\nAlignAfterOpenBracket: Align\nBinPackArguments: false\n"
        "AlignOperands: Align\nBreakBeforeTernaryOperators: true\n"
        "AllowShortFunctionsOnASingleLine: InlineOnly\n"
        "ConstructorInitializerAllOnOneLineOrOnePerLine: true\n"
        "SpaceBeforeCtorInitializerColon: false\n"_str,
        R"cpp(struct CompletionDriver {
    void submit() {
        if (active) {
            auto record=result.is_err()?PollCompletion::failure(rstd::move(result).unwrap_err_unchecked(),completion.flags):PollCompletion::success(isize(rstd::move(result).unwrap_unchecked().to_primitive()),completion.flags);
        }
    }
};
struct Flag {
    constexpr Flag() noexcept:m_once(),m_value(mtp::is_constant_evaluated()?MaybeUninit<T>::zeroed():MaybeUninit<T>::uninit()){}
};
)cpp"_str,
        R"cpp(struct CompletionDriver {
    void submit() {
        if (active) {
            auto record = result.is_err()
                              ? PollCompletion::failure(rstd::move(result).unwrap_err_unchecked(),
                                                        completion.flags)
                              : PollCompletion::success(
                                    isize(rstd::move(result).unwrap_unchecked().to_primitive()),
                                    completion.flags);
        }
    }
};
struct Flag {
    constexpr Flag() noexcept
        : m_once(),
          m_value(mtp::is_constant_evaluated() ? MaybeUninit<T>::zeroed()
                                               : MaybeUninit<T>::uninit()) {}
};
)cpp"_str,
    });
}

TEST(BuiltinFormat, AlignsElaboratedDeclarationsAndWrappedForAssignments) {
    expect_style_output({
        "ColumnLimit: 100\nAlignAfterOpenBracket: Align\nBinPackArguments: false\n"
        "AlignConsecutiveDeclarations: true\nAlignConsecutiveAssignments: true\n"
        "AlignConsecutiveMacros: true\nPointerAlignment: Left\n"
        "AllowShortFunctionsOnASingleLine: InlineOnly\n"
        "Cpp11BracedListStyle: false\nSpaceBeforeCpp11BracedList: true\n"_str,
        R"cpp(#define RSTD_FIRST_HEADER(msg) first(msg)
#define RSTD_NEXT_HEADER(msg, hdr) next(msg, hdr)

void wait(){
    array<struct kevent, Batch::capacity()> events;
    struct timespec zero{};
    struct Cleanup{void* ptr;~Cleanup(){cleanup(ptr);}}prefix{current};
    if(active){
        for (auto* header = RSTD_FIRST_HEADER(&message_); header != nullptr;
             header = RSTD_NEXT_HEADER(&message_, header)) {consume(header);}
    }
}
)cpp"_str,
        R"cpp(#define RSTD_FIRST_HEADER(msg)     first(msg)
#define RSTD_NEXT_HEADER(msg, hdr) next(msg, hdr)

void wait() {
    array<struct kevent, Batch::capacity()> events;
    struct timespec                         zero {};
    struct Cleanup {
        void* ptr;
        ~Cleanup() { cleanup(ptr); }
    } prefix { current };
    if (active) {
        for (auto* header = RSTD_FIRST_HEADER(&message_); header != nullptr;
             header       = RSTD_NEXT_HEADER(&message_, header)) {
            consume(header);
        }
    }
}
)cpp"_str,
    });
}

TEST(BuiltinFormat, AlignsConversionOperatorsAndKnownPointerTypes) {
    expect_style_output({
        "AlignConsecutiveDeclarations: true\nAlignConsecutiveAssignments: true\n"
        "PointerAlignment: Left\nAllowShortFunctionsOnASingleLine: InlineOnly\n"
        "Cpp11BracedListStyle: false\nSpaceBeforeCpp11BracedList: true\n"_str,
        R"cpp(struct Selected {
    unsigned value;

    operator unsigned() const {return value;}
    static Selected from_value(unsigned x) {return Selected{x};}
};
void cleanup() {
    unsigned offset{};
    auto status=load();
    byte* base;
    Selected* record;
    Duration age;
    base=static_cast<byte*>(storage);
    record=reinterpret_cast<Selected*>(base);
}
struct Roots {
    Option<OsString> config_home,data_home,cache_home,state_home,runtime_dir,config_dirs,
    data_dirs;
};
)cpp"_str,
        R"cpp(struct Selected {
    unsigned value;

                    operator unsigned() const { return value; }
    static Selected from_value(unsigned x) { return Selected { x }; }
};
void cleanup() {
    unsigned  offset {};
    auto      status = load();
    byte*     base;
    Selected* record;
    Duration  age;
    base   = static_cast<byte*>(storage);
    record = reinterpret_cast<Selected*>(base);
}
struct Roots {
    Option<OsString> config_home, data_home, cache_home, state_home, runtime_dir, config_dirs,
        data_dirs;
};
)cpp"_str,
    });
}

TEST(BuiltinFormat, KeepsNestedCallAndInitializerContinuationsAtTheirArguments) {
    expect_style_output({
        "ColumnLimit: 100\nAlignAfterOpenBracket: Align\nBinPackArguments: false\n"
        "AlignConsecutiveAssignments: true\nAllowShortFunctionsOnASingleLine: InlineOnly\n"
        "PointerAlignment: Left\nCpp11BracedListStyle: false\nSpaceBeforeCpp11BracedList: true\n"_str,
        R"cpp(void handle(){
    if(ready){
        if(pending){
            if(socket){
                auto send =
                    async::timeout(async::into_future(socket.send_all(bytes::Bytes::copy_from_slice(response->as_bytes()))), state->options.idle_timeout);
            }
        }
    }
}
auto lifecycle() -> State {
    auto&& init=Box<ThreadInit>::make(ThreadInit{.handle=as<clone::Clone>(thread).clone(),.start=Box<dyn<FnMut<void()>>>::make(rstd::move(start))});
    return launch(init);
}
)cpp"_str,
        R"cpp(void handle() {
    if (ready) {
        if (pending) {
            if (socket) {
                auto send =
                    async::timeout(async::into_future(socket.send_all(
                                       bytes::Bytes::copy_from_slice(response->as_bytes()))),
                                   state->options.idle_timeout);
            }
        }
    }
}
auto lifecycle() -> State {
    auto&& init = Box<ThreadInit>::make(
        ThreadInit { .handle = as<clone::Clone>(thread).clone(),
                     .start  = Box<dyn<FnMut<void()>>>::make(rstd::move(start)) });
    return launch(init);
}
)cpp"_str,
    });
}

TEST(BuiltinFormat, FitsNestedLeadingCallArgumentsBeforeKeepingTheirSiblings) {
    expect_style_output({
        "ColumnLimit: 100\nAlignAfterOpenBracket: Align\nBinPackArguments: false\n"
        "AllowAllArgumentsOnNextLine: true\nAllowShortFunctionsOnASingleLine: None\n"
        "Cpp11BracedListStyle: false\nSpaceBeforeCpp11BracedList: true\n"_str,
        R"cpp(struct Poller {
    void drain() {
        if (stopping) {
            batch.push(PollEvent::owned(PollEventData::deregistered(registration.key,IoError::from_kind(IoErrorKind{IoErrorKind::NotConnected})),rstd::move(registration.owner)));
            batch.push(PollEvent::owned(PollEventData::backend_error(timer.key,IoError::from_kind(IoErrorKind{IoErrorKind::NotConnected})),rstd::move(timer.owner)));
        }
    }
};
)cpp"_str,
        R"cpp(struct Poller {
    void drain() {
        if (stopping) {
            batch.push(
                PollEvent::owned(PollEventData::deregistered(
                                     registration.key,
                                     IoError::from_kind(IoErrorKind { IoErrorKind::NotConnected })),
                                 rstd::move(registration.owner)));
            batch.push(PollEvent::owned(
                PollEventData::backend_error(
                    timer.key, IoError::from_kind(IoErrorKind { IoErrorKind::NotConnected })),
                rstd::move(timer.owner)));
        }
    }
};
)cpp"_str,
    });
}

TEST(BuiltinFormat, WrapsConstructorParameterAttributesAndDirectInitializers) {
    expect_style_output({
        "BasedOnStyle: LLVM\n"
        "IndentWidth: 4\n"
        "ColumnLimit: 100\n"
        "AlignAfterOpenBracket: Align\n"
        "BinPackArguments: false\n"
        "BinPackParameters: OnePerLine\n"
        "AllowAllParametersOfDeclarationOnNextLine: false\n"
        "AlignConsecutiveDeclarations: true\n"
        "AlignConsecutiveAssignments: true\n"
        "AllowShortFunctionsOnASingleLine: InlineOnly\n"
        "AllowShortLambdasOnASingleLine: None\n"
        "PointerAlignment: Left\n"
        "BreakAfterAttributes: Always\n"
        "ConstructorInitializerAllOnOneLineOrOnePerLine: true\n"
        "SpaceBeforeCtorInitializerColon: false\n"
        "Cpp11BracedListStyle: false\n"
        "SpaceBeforeCpp11BracedList: true\n"_str,
        R"cpp(struct TaskStateBase {
    TaskStateBase(TaskRefControl& ref_control, sync::Weak<RuntimeInner> runtime, [[maybe_unused]] TaskCreationInfo creation={}) : ref_control(rstd::addressof(ref_control)), runtime(rstd::move(runtime)), control(TaskControl{}) {}
};
struct WindowsOperation {
    explicit WindowsOperation(const Operation& operation): flags(operation.flags()), message(operation.kind()==OperationKind::RecvMessage||operation.kind()==OperationKind::SendMessage?operation.native_message():nullptr) {
        if (operation.offset().is_some()) {
            apply_offset(operation.offset());
        }
    }
};
inline constexpr u128 QPC_NANOS_PER_SEC(static_cast<rstd::uint128_t>(rstd::time::NANOS_PER_SEC.to_primitive()));
inline constexpr u128 FILETIME_INTERVALS_PER_SEC(static_cast<rstd::uint128_t>(10'000'000));
inline constexpr u32 FILETIME_NANOS_PER_INTERVAL(rstd::uint32_t(100));
)cpp"_str,
        R"cpp(struct TaskStateBase {
    TaskStateBase(TaskRefControl&          ref_control,
                  sync::Weak<RuntimeInner> runtime,
                  [[maybe_unused]]
                  TaskCreationInfo creation = {})
        : ref_control(rstd::addressof(ref_control)),
          runtime(rstd::move(runtime)),
          control(TaskControl {}) {}
};
struct WindowsOperation {
    explicit WindowsOperation(const Operation& operation)
        : flags(operation.flags()),
          message(operation.kind() == OperationKind::RecvMessage ||
                          operation.kind() == OperationKind::SendMessage
                      ? operation.native_message()
                      : nullptr) {
        if (operation.offset().is_some()) {
            apply_offset(operation.offset());
        }
    }
};
inline constexpr u128
    QPC_NANOS_PER_SEC(static_cast<rstd::uint128_t>(rstd::time::NANOS_PER_SEC.to_primitive()));
inline constexpr u128 FILETIME_INTERVALS_PER_SEC(static_cast<rstd::uint128_t>(10'000'000));
inline constexpr u32  FILETIME_NANOS_PER_INTERVAL(rstd::uint32_t(100));
)cpp"_str,
    });
}

TEST(BuiltinFormat, WrapsDependentCallSuffixesAndLambdaBodyAssignments) {
    expect_style_output({
        "BasedOnStyle: LLVM\n"
        "IndentWidth: 4\n"
        "ColumnLimit: 100\n"
        "AlignAfterOpenBracket: Align\n"
        "BinPackArguments: false\n"
        "BinPackParameters: OnePerLine\n"
        "AllowAllParametersOfDeclarationOnNextLine: false\n"
        "AlignConsecutiveDeclarations: true\n"
        "AlignConsecutiveAssignments: true\n"
        "AllowShortFunctionsOnASingleLine: InlineOnly\n"
        "AllowShortLambdasOnASingleLine: None\n"
        "BreakAfterAttributes: Always\n"
        "ConstructorInitializerAllOnOneLineOrOnePerLine: true\n"
        "SpaceBeforeCtorInitializerColon: false\n"
        "Cpp11BracedListStyle: false\n"
        "SpaceBeforeCpp11BracedList: true\n"_str,
        R"cpp(void read() {
    if (pending) {
        auto buffer = BorrowedBuf::from_uninit(rstd::slice_::split_at_mut(output.spare_capacity_mut().as_uninit(), count).template get<0>());
        auto segment = [&](rstd::size_t index) {
            auto high = libc::in6_addr_octet(native.sin6_addr, static_cast<unsigned int>(index * 2));
            auto low = libc::in6_addr_octet(native.sin6_addr, static_cast<unsigned int>(index * 2 + 1));
            return u16((rstd::uint16_t(high) << 8) | low);
        };
    }
}
)cpp"_str,
        R"cpp(void read() {
    if (pending) {
        auto buffer = BorrowedBuf::from_uninit(
            rstd::slice_::split_at_mut(output.spare_capacity_mut().as_uninit(), count)
                .template get<0>());
        auto segment = [&](rstd::size_t index) {
            auto high =
                libc::in6_addr_octet(native.sin6_addr, static_cast<unsigned int>(index * 2));
            auto low =
                libc::in6_addr_octet(native.sin6_addr, static_cast<unsigned int>(index * 2 + 1));
            return u16((rstd::uint16_t(high) << 8) | low);
        };
    }
}
)cpp"_str,
    });
}

TEST(BuiltinFormat, HonorsInsertNewlineAtEOF) {
    const FormatStyleCase cases[] = {
        { "BasedOnStyle: LLVM\n"_str, "int count;  "_str, "int count;"_str },
        { "BasedOnStyle: LLVM\nInsertNewlineAtEOF: true\n"_str,
          "int count;"_str,
          "int count;\n"_str },
        { "InsertNewlineAtEOF: false\n"_str, "int count;\n"_str, "int count;\n"_str },
    };
    for (const auto& test : cases) expect_style_output(test);
}

TEST(BuiltinFormat, KeepsCaseLambdaAndDoWhileBraceFlagsInTheirOwnRoles) {
    constexpr auto source = "void f(){switch(kind){case 1:{run();}default:stop();}"
                            "do{run();}while(ready);while(ready){stop();}"
                            "auto action=[](){run();};label:{run();}}\n"_str;
    constexpr auto attached =
        "void f() {\n    switch (kind) {\n    case 1: {\n        run();\n    }\n"
        "    default:\n        stop();\n    }\n    do {\n        run();\n    } while (ready);\n"
        "    while (ready) {\n        stop();\n    }\n    auto action = []() {\n        run();\n"
        "    };\nlabel:\n    {\n        run();\n    }\n}\n"_str;
    const FormatStyleCase cases[] = {
        { "BreakBeforeBraces: Custom\nBraceWrapping:\n  AfterCaseLabel: true\n"
          "  BeforeLambdaBody: true\n  BeforeWhile: true\n"_str,
          source,
          "void f() {\n    switch (kind) {\n    case 1:\n    {\n        run();\n    }\n"
          "    default:\n        stop();\n    }\n    do {\n        run();\n    }\n"
          "    while (ready);\n    while (ready) {\n        stop();\n    }\n"
          "    auto action = []()\n    {\n        run();\n    };\nlabel:\n    {\n"
          "        run();\n    }\n}\n"_str },
        { "BreakBeforeBraces: Custom\nBraceWrapping:\n  AfterCaseLabel: false\n"
          "  BeforeLambdaBody: false\n  BeforeWhile: false\n"_str,
          source,
          attached },
        { "BreakBeforeBraces: Attach\nBraceWrapping:\n  AfterCaseLabel: true\n"
          "  BeforeLambdaBody: true\n  BeforeWhile: true\n"_str,
          source,
          attached },
        { "BreakBeforeBraces: Allman\nBraceWrapping:\n  AfterCaseLabel: false\n"
          "  BeforeLambdaBody: false\n  BeforeWhile: true\n"_str,
          "void f(){switch(kind){case 1:{run();}}do{run();}while(ready);"
          "auto action=[](){run();};}\n"_str,
          "void f()\n{\n    switch (kind)\n    {\n    case 1:\n    {\n        run();\n    }\n"
          "    }\n    do\n    {\n        run();\n    } while (ready);\n"
          "    auto action = []()\n    {\n        run();\n    };\n}\n"_str },
        { "IndentCaseLabels: true\nBreakBeforeBraces: Custom\nBraceWrapping:\n"
          "  AfterCaseLabel: true\n"_str,
          "void f(){switch(kind){case 1:{run();}default:{stop();}}}\n"_str,
          "void f() {\n    switch (kind) {\n        case 1:\n        {\n            run();\n"
          "        }\n        default:\n        {\n            stop();\n        }\n    }\n}\n"_str },
    };
    for (const auto& test : cases) expect_style_output(test);
}
