#include <rstd/test/gtest.hpp>

import rstd;
import rstd.test;
import lito.test.cpp;
import lito.core;
import lito.cpp;
import lito.toolchain;

using namespace rstd::prelude;
using namespace rstd::literals;
using namespace lito;
using namespace lito_test;
using PathBuf = rstd::path::PathBuf;

TEST(CompilerArguments, ProjectsSharedTargetUsageToCWithoutCppOrOpaqueOptions) {
    auto parser = make_clang_cpp_argument_parser();
    ASSERT_TRUE(parser.is_ok());
    auto parsed = parser->parse(strings("-msse2"_str,
                                        "-fvisibility=default"_str,
                                        "-Wall"_str,
                                        "-Wno-unused-variable"_str,
                                        "-fsanitize=undefined"_str,
                                        "-std=c++23"_str,
                                        "-ftype-visibility=hidden"_str,
                                        "-fvisibility-inlines-hidden"_str,
                                        "-unknown-driver-option"_str),
                                "compiler.c-projection"_str);
    ASSERT_TRUE(parsed.is_ok());
    auto layer = c::CArgumentLayer {};
    for (usize index {}; index < parsed->occurrences.len(); ++index) {
        const auto& occurrence = parsed->occurrences[index];
        auto        projected  = cpp::project_cpp_compiler_argument_to_c(occurrence);
        EXPECT_EQ(projected.is_some(), index < usize(5));
        if (projected.is_none()) continue;
        EXPECT_EQ(projected->range.begin, occurrence.range.begin);
        EXPECT_EQ(projected->range.end, occurrence.range.end);
        EXPECT_EQ(projected->source.as_str(), "compiler.c-projection"_str);
        layer.occurrences.push(rstd::move(projected).unwrap());
    }
    cpp::CppCompilerArgumentOccurrence codegen {
        .argument   = cpp::CppCompilerArgument::Family(cpp::CppOptionFamilyDomain::Codegen,
                                                       "function-sections"_Str,
                                                       "-ffunction-sections"_Str),
        .raw_tokens = strings("-ffunction-sections"_str),
        .source     = "compiler.c-projection"_Str,
    };
    auto projected = cpp::project_cpp_compiler_argument_to_c(codegen);
    ASSERT_TRUE(projected.is_some());
    EXPECT_EQ(projected->argument.as_Vendor().option.effect, c::CVendorOptionEffect::Codegen);
    layer.occurrences.push(rstd::move(projected).unwrap());
    auto options =
        c::apply_c_option_layer(c::make_c_options({}, manifest::CStandard::C99), rstd::move(layer));
    ASSERT_TRUE(options.is_ok());
    EXPECT_TRUE(options->vendor.iter().any([](auto option) {
        return option->value == "-msse2"_str && option->effect == c::CVendorOptionEffect::Target;
    }));
    EXPECT_TRUE(options->vendor.iter().any([](auto option) {
        return option->value == "-fvisibility=default"_str &&
               option->effect == c::CVendorOptionEffect::Codegen;
    }));
    EXPECT_TRUE(options->vendor.iter().any([](auto option) {
        return option->value == "-fsanitize=undefined"_str;
    }));
    EXPECT_TRUE(options->diagnostics.warnings.iter().any([](auto warning) {
        return warning->warning == compiler::CompilerWarning::All && warning->enabled;
    }));
    EXPECT_TRUE(options->diagnostics.options.iter().any([](auto diagnostic) {
        return *diagnostic == "-Wno-unused-variable"_str;
    }));
}

TEST(CompilerArguments, PreservesTokenRangesAndDoesNotGuessUnknownArity) {
    auto parser = make_clang_cpp_argument_parser();
    ASSERT_TRUE(parser.is_ok());
    auto parsed = parser->parse(
        strings("-D"_str, "VALUE=1"_str, "-unknown-driver-option"_str, "unknown-value"_str),
        "compiler.arguments"_str);
    ASSERT_TRUE(parsed.is_ok());
    ASSERT_EQ(parsed->occurrences.len(), usize(3));
    EXPECT_EQ(parsed->occurrences[usize {}].range.begin, usize {});
    EXPECT_EQ(parsed->occurrences[usize {}].range.end, usize(2));
    EXPECT_EQ(parsed->occurrences[usize(1)].range.begin, usize(2));
    EXPECT_EQ(parsed->occurrences[usize(1)].range.end, usize(3));
    EXPECT_EQ(parsed->occurrences[usize(2)].range.begin, usize(3));
    EXPECT_EQ(parsed->occurrences[usize(2)].range.end, usize(4));
    EXPECT_TRUE(parsed->occurrences[usize(1)].argument.as_Vendor().option.preserve_raw_tokens);
}

TEST(CompilerArguments, BindsForwardedMacrosAfterDriverDefinitions) {
    auto parser = make_clang_cpp_argument_parser();
    ASSERT_TRUE(parser.is_ok());
    auto tokens    = strings("-Wp,-UMARK,-D,MARK=2"_str,
                             "-DMARK=1"_str,
                             "-Xpreprocessor"_str,
                             "-D"_str,
                             "-Wall"_str,
                             "-Xpreprocessor"_str,
                             "OTHER"_str);
    auto cpp_layer = parser->parse(tokens, "CXXFLAGS"_str);
    auto c_layer   = parser->parse_c(tokens, "CFLAGS"_str);
    ASSERT_TRUE(cpp_layer.is_ok());
    ASSERT_TRUE(c_layer.is_ok());
    ASSERT_EQ(cpp_layer->occurrences.len(), usize(5));
    ASSERT_EQ(c_layer->occurrences.len(), usize(5));
    const auto& clear = cpp_layer->occurrences[usize(2)];
    EXPECT_EQ(clear.argument.as_Macro().directive.action, cpp::CppMacroAction::Undefine);
    EXPECT_TRUE(clear.argument.as_Macro().directive.forwarded);
    EXPECT_EQ(clear.raw_tokens[usize {}].as_str(), tokens[usize {}].as_str());
    const auto& last = c_layer->occurrences[usize(4)];
    EXPECT_EQ(last.range.begin, usize(2));
    EXPECT_EQ(last.range.end, usize(7));
    EXPECT_EQ(last.raw_tokens.len(), usize(4));
    EXPECT_EQ(last.argument.as_Macro().directive.value.as_str(), "OTHER"_str);
    auto options = c::apply_c_option_layer(c::make_c_options({}, manifest::CStandard::C17),
                                           rstd::move(c_layer).unwrap());
    ASSERT_TRUE(options.is_ok());
    auto extra = parser->parse_c(strings("-DMARK=3"_str), "usage.options"_str);
    ASSERT_TRUE(extra.is_ok());
    auto merged = c::apply_c_option_layer(rstd::move(options).unwrap(), rstd::move(extra).unwrap());
    ASSERT_TRUE(merged.is_ok());
    ASSERT_EQ(merged->macros.len(), usize(5));
    EXPECT_EQ(merged->macros[usize(1)].value.as_str(), "MARK=3"_str);
    EXPECT_EQ(merged->macros[usize(2)].action, c::CMacroAction::Undefine);
    EXPECT_EQ(merged->macros[usize(3)].value.as_str(), "MARK=2"_str);
}

TEST(CompilerArguments, KeepsForwardedPairsAndRejectsUnsupportedActions) {
    auto parser = make_clang_cpp_argument_parser();
    ASSERT_TRUE(parser.is_ok());
    auto flags     = strings("-Xlinker"_str,
                             "-Werror"_str,
                             "-Wa,--noexecstack"_str,
                             "-Xassembler"_str,
                             "-g"_str,
                             "-Wl,--as-needed"_str);
    auto cpp_layer = parser->parse(flags, "CXXFLAGS"_str);
    auto c_layer   = parser->parse_c(flags, "CFLAGS"_str);
    ASSERT_TRUE(cpp_layer.is_ok());
    ASSERT_TRUE(c_layer.is_ok());
    ASSERT_EQ(cpp_layer->occurrences.len(), usize(4));
    ASSERT_EQ(c_layer->occurrences.len(), usize(4));
    for (auto i = usize {}; i < cpp_layer->occurrences.len(); ++i) {
        const auto& cpp_option = cpp_layer->occurrences[i].argument.as_Vendor().option;
        const auto& c_option   = c_layer->occurrences[i].argument.as_Vendor().option;
        EXPECT_TRUE(cpp_option.preserve_raw_tokens);
        EXPECT_TRUE(c_option.preserve_raw_tokens);
        EXPECT_EQ(cpp_option.raw_tokens, c_option.raw_tokens);
    }
    EXPECT_EQ(cpp_layer->occurrences[usize {}].range.end, usize(2));
    EXPECT_EQ(c_layer->occurrences[usize(2)].raw_tokens[usize(1)].as_str(), "-g"_str);
    constexpr ref<str> invalid[] = {
        "-Wp,"_str,
        "-Wp,-D"_str,
        "-Wp,-DMARK,-MD,other.d"_str,
        "-Xassembler"_str,
        "-Xlinker"_str,
        "-Xpreprocessor"_str,
        "-Xclang=-emit-obj"_str,
        "-oother.o"_str,
        "-E"_str,
        "-c"_str,
        "-S"_str,
        "-xc++"_str,
        "-MD"_str,
        "-MFother.d"_str,
        "-fmodule-output=file.pcm"_str,
        "--precompile-reduced-bmi"_str,
        "-fuse-ld=other"_str,
        "--ld-path=other"_str,
        "-gsplit-dwarf"_str,
        "-gz=invalid"_str,
    };
    for (auto value : invalid) {
        auto rejected = parser->parse(strings(value), "CXXFLAGS"_str);
        ASSERT_TRUE(rejected.is_err()) << value;
        EXPECT_TRUE(rstd::format("{}", rejected.unwrap_err()).as_str().contains("CXXFLAGS"_str));
        EXPECT_TRUE(parser->parse_c(strings(value), "CFLAGS"_str).is_err());
    }
}

TEST(CompilerArguments, SeparatesDebugLevelFromFormatCompressionAndRecording) {
    auto parser = make_clang_cpp_argument_parser();
    ASSERT_TRUE(parser.is_ok());
    auto flags = strings(
        "-ggdb1"_str, "-gdwarf-5"_str, "-g0"_str, "-gz=zstd"_str, "-grecord-gcc-switches"_str);
    auto cpp_layer = parser->parse(flags, "CXXFLAGS"_str);
    auto c_layer   = parser->parse_c(flags, "CFLAGS"_str);
    ASSERT_TRUE(cpp_layer.is_ok());
    ASSERT_TRUE(c_layer.is_ok());
    auto check = [](const auto& items) {
        ASSERT_EQ(items.len(), usize(7));
        EXPECT_EQ(items[usize {}].argument.as_CodegenSetting().setting.as_DebugInfo().value,
                  manifest::DebugInfo::Limited);
        EXPECT_EQ(items[usize(2)].argument.as_CodegenSetting().setting.as_DebugInfo().value,
                  manifest::DebugInfo::Full);
        EXPECT_EQ(items[usize(3)].argument.as_Common().argument.as_DriverOption().option.effect,
                  compiler::CompilerDriverOptionEffect::DebugFormat);
        EXPECT_EQ(items[usize(4)].argument.as_CodegenSetting().setting.as_DebugInfo().value,
                  manifest::DebugInfo::None);
        EXPECT_EQ(
            items[usize(5)].argument.as_Common().argument.as_DriverOption().option.value.as_str(),
            "-gz=zstd"_str);
        EXPECT_TRUE(items[usize(6)].argument.is_Vendor());
    };
    check(cpp_layer->occurrences);
    check(c_layer->occurrences);
}

TEST(CompilerArguments, RejectsInvalidAndDuplicateSchemaDefinitions) {
    auto invalid_schema = cpp::CompilerArgumentSchema::make();
    invalid_schema.add(cpp::CompilerArgumentDefinition {
        .name      = "invalid"_Str,
        .spellings = Vec<cpp::CompilerArgumentSpelling>::make(),
    });
    auto invalid = rstd::move(invalid_schema).build();
    ASSERT_TRUE(invalid.is_err());
    EXPECT_TRUE(invalid.unwrap_err().is_InvalidDefinition());

    auto duplicate_schema = cpp::CompilerArgumentSchema::make();
    auto first_spellings  = Vec<cpp::CompilerArgumentSpelling>::make();
    first_spellings.push(cpp::CompilerArgumentSpelling {
        .value = "-duplicate"_Str,
    });
    duplicate_schema.add(cpp::CompilerArgumentDefinition {
        .name      = "first"_Str,
        .spellings = rstd::move(first_spellings),
    });
    auto second_spellings = Vec<cpp::CompilerArgumentSpelling>::make();
    second_spellings.push(cpp::CompilerArgumentSpelling {
        .value = "-duplicate"_Str,
    });
    duplicate_schema.add(cpp::CompilerArgumentDefinition {
        .name      = "second"_Str,
        .spellings = rstd::move(second_spellings),
    });
    auto duplicate = rstd::move(duplicate_schema).build();
    ASSERT_TRUE(duplicate.is_err());
    EXPECT_TRUE(duplicate.unwrap_err().is_DuplicateSpelling());
}

TEST(CompilerArguments, ReportsMissingAndEmptyValuesAtTheParserBoundary) {
    auto parser = make_clang_cpp_argument_parser();
    ASSERT_TRUE(parser.is_ok());
    auto missing = parser->parse(strings("-I"_str), "compiler.arguments"_str);
    auto empty   = parser->parse(strings("--target="_str), "compiler.arguments"_str);
    ASSERT_TRUE(missing.is_err());
    ASSERT_TRUE(empty.is_err());
    auto missing_error = rstd::move(missing).unwrap_err();
    auto empty_error   = rstd::move(empty).unwrap_err();
    ASSERT_TRUE(missing_error.is_Argument());
    ASSERT_TRUE(empty_error.is_Argument());
    EXPECT_TRUE(missing_error.as_Argument().source.is_MissingValue());
    EXPECT_TRUE(empty_error.as_Argument().source.is_EmptyValue());
}

TEST(CompilerArguments, ParsesOrderedPathMappingsForBothLanguages) {
    auto parser = make_clang_cpp_argument_parser();
    ASSERT_TRUE(parser.is_ok());
    auto flags  = strings("-fdebug-prefix-map=/checkout=/virtual=root"_str,
                          "-ffile-prefix-map=/checkout/="_str,
                          "-fmacro-prefix-map==src/"_str,
                          "-fmacro-prefix-map==second/"_str,
                          "-ffile-reproducible"_str,
                          "-fno-file-reproducible"_str);
    auto parsed = parser->parse(flags, "CXXFLAGS"_str);
    auto direct = parser->parse_c(flags, "CFLAGS"_str);
    ASSERT_TRUE(parsed.is_ok() && direct.is_ok());
    auto projected = c::CArgumentLayer {};
    for (const auto& occurrence : parsed->occurrences) {
        auto item = cpp::project_cpp_compiler_argument_to_c(occurrence);
        ASSERT_TRUE(item.is_some());
        projected.occurrences.push(rstd::move(item).unwrap());
    }
    auto base   = c::make_c_options({}, manifest::CStandard::C17);
    auto first  = c::apply_c_option_layer(base.clone(), rstd::move(direct).unwrap());
    auto second = c::apply_c_option_layer(base.clone(), rstd::move(projected));
    ASSERT_TRUE(first.is_ok() && second.is_ok());
    EXPECT_EQ(c::c_compile_identity(*first).as_str(), c::c_compile_identity(*second).as_str());
    EXPECT_TRUE(first->vendor.is_empty());
    auto common = first->common.clone();
    EXPECT_EQ(common.file_reproducible, Some(false));
    ASSERT_EQ(common.prefix_maps.len(), usize(4));
    EXPECT_EQ(common.prefix_maps[usize {}].kind, compiler::PrefixMapKind::Debug);
    EXPECT_EQ(common.prefix_maps[usize {}].to.as_str(), "/virtual=root"_str);
    EXPECT_EQ(common.prefix_maps[usize(1)].kind, compiler::PrefixMapKind::File);
    EXPECT_TRUE(common.prefix_maps[usize(1)].to.is_empty());
    EXPECT_TRUE(common.prefix_maps[usize(2)].from.is_empty());
    EXPECT_EQ(common.prefix_maps[usize(2)].to.as_str(), "src/"_str);
    EXPECT_EQ(common.prefix_maps[usize(3)].to.as_str(), "second/"_str);

    auto invalid = parser->parse(strings("-ffile-prefix-map=bad"_str), "CXXFLAGS"_str);
    ASSERT_TRUE(invalid.is_err());
    auto error = rstd::move(invalid).unwrap_err();
    ASSERT_TRUE(error.is_Message());
    EXPECT_TRUE(error.as_Message().message.as_str().contains("CXXFLAGS"_str));
    EXPECT_TRUE(error.as_Message().message.as_str().contains("OLD=NEW"_str));
    EXPECT_TRUE(parser->parse_c(strings("-fmacro-prefix-map=bad"_str), "CFLAGS"_str).is_err());
}

TEST(CompilerArguments, DecodesFiniteVisibilityValuesAtTheBindingBoundary) {
    auto parser = make_clang_cpp_argument_parser();
    ASSERT_TRUE(parser.is_ok());
    auto parsed = parser->parse(strings("-fvisibility=default"_str,
                                        "-fvisibility=hidden"_str,
                                        "-fvisibility=internal"_str,
                                        "-fvisibility=protected"_str,
                                        "-ftype-visibility=default"_str,
                                        "-ftype-visibility=hidden"_str,
                                        "-ftype-visibility=internal"_str,
                                        "-ftype-visibility=protected"_str,
                                        "-fvisibility-inlines-hidden"_str,
                                        "-fno-visibility-inlines-hidden"_str),
                                "compiler.visibility"_str);
    ASSERT_TRUE(parsed.is_ok());
    ASSERT_EQ(parsed->occurrences.len(), usize(10));
    EXPECT_EQ(parsed->occurrences[usize {}].argument.as_SymbolVisibility().value,
              cpp::CppSymbolVisibility::Default);
    EXPECT_EQ(parsed->occurrences[usize(1)].argument.as_SymbolVisibility().value,
              cpp::CppSymbolVisibility::Hidden);
    EXPECT_EQ(parsed->occurrences[usize(2)].argument.as_SymbolVisibility().value,
              cpp::CppSymbolVisibility::Internal);
    EXPECT_EQ(parsed->occurrences[usize(3)].argument.as_SymbolVisibility().value,
              cpp::CppSymbolVisibility::Protected);
    EXPECT_EQ(parsed->occurrences[usize(4)].argument.as_TypeVisibility().value,
              cpp::CppSymbolVisibility::Default);
    EXPECT_EQ(parsed->occurrences[usize(5)].argument.as_TypeVisibility().value,
              cpp::CppSymbolVisibility::Hidden);
    EXPECT_EQ(parsed->occurrences[usize(6)].argument.as_TypeVisibility().value,
              cpp::CppSymbolVisibility::Internal);
    EXPECT_EQ(parsed->occurrences[usize(7)].argument.as_TypeVisibility().value,
              cpp::CppSymbolVisibility::Protected);
    EXPECT_TRUE(parsed->occurrences[usize(8)].argument.as_InlineVisibilityHidden().enabled);
    EXPECT_FALSE(parsed->occurrences[usize(9)].argument.as_InlineVisibilityHidden().enabled);

    auto invalid = parser->parse(strings("-fvisibility=public"_str), "compiler.visibility"_str);
    ASSERT_TRUE(invalid.is_err());
    auto error = rstd::move(invalid).unwrap_err();
    ASSERT_TRUE(error.is_Argument());
    ASSERT_TRUE(error.as_Argument().source.is_InvalidValue());
    EXPECT_TRUE(rstd::format("{}", error).as_str().contains("compiler.visibility"_str));
    auto invalid_source = rstd::format("{}", error.as_Argument().source);
    EXPECT_TRUE(invalid_source.as_str().contains("public"_str));
    EXPECT_TRUE(invalid_source.as_str().contains("protected"_str));

    auto empty = parser->parse(strings("-ftype-visibility="_str), "compiler.visibility"_str);
    ASSERT_TRUE(empty.is_err());
    auto empty_error = rstd::move(empty).unwrap_err();
    ASSERT_TRUE(empty_error.is_Argument());
    EXPECT_TRUE(empty_error.as_Argument().source.is_EmptyValue());
    EXPECT_TRUE(rstd::format("{}", empty_error).as_str().contains("compiler.visibility"_str));
    EXPECT_TRUE(
        rstd::format("{}", empty_error.as_Argument().source).as_str().contains("protected"_str));
}

TEST(CompilerArguments, CarriesTypedNativePreprocessorEffects) {
    auto parser = make_clang_cpp_argument_parser();
    ASSERT_TRUE(parser.is_ok());
    auto arguments =
        parser->parse(strings("-include"_str, "forced.hpp"_str), "compiler.arguments"_str);
    ASSERT_TRUE(arguments.is_ok());
    auto options = cpp::make_cpp_options("c++20"_str,
                                         lito::config::StandardLibrary::Libcxx,
                                         false,
                                         false,
                                         lito::manifest::Optimization::None,
                                         lito::manifest::DebugInfo::None,
                                         cpp::CppOptionLayer {
                                             .arguments = rstd::move(arguments).unwrap(),
                                         });
    ASSERT_TRUE(options.is_ok());
    ASSERT_EQ(options->vendor.len(), usize(1));
    EXPECT_EQ(options->vendor[usize {}].effect, cpp::CppVendorOptionEffect::Preprocessor);
    EXPECT_TRUE(options->vendor[usize {}].native_preprocessor_unsupported);
    EXPECT_EQ(options->vendor[usize {}].raw_tokens.len(), usize(2));
}

TEST(CompilerArguments, ClassifiesPthreadAsThreadRequirement) {
    auto parser = make_clang_cpp_argument_parser();
    ASSERT_TRUE(parser.is_ok());
    auto arguments =
        parser->parse(strings("-pthread"_str, "-pthread"_str), "compiler.arguments"_str);
    ASSERT_TRUE(arguments.is_ok());
    auto options = cpp::make_cpp_options("c++20"_str,
                                         lito::config::StandardLibrary::Libcxx,
                                         false,
                                         false,
                                         lito::manifest::Optimization::None,
                                         lito::manifest::DebugInfo::None,
                                         cpp::CppOptionLayer {
                                             .arguments = rstd::move(arguments).unwrap(),
                                         });
    ASSERT_TRUE(options.is_ok());
    EXPECT_TRUE(compiler::uses_posix_threads(options->common));
    EXPECT_TRUE(options->language.modes.is_empty());

    auto normalized = normalize_clang_link_arguments(lito::link::ArgumentSequence {
        .tokens   = strings("-pthread"_str, "-ldl"_str, "-lm"_str),
        .source   = "compiler arguments test"_Str,
        .identity = "link-v1"_Str,
    });
    ASSERT_TRUE(normalized.is_ok());
    EXPECT_TRUE(normalized->requirements.posix_threads);
    ASSERT_EQ(normalized->requirements.system_libraries.len(), usize(1));
    EXPECT_EQ(normalized->requirements.system_libraries[usize {}].name.as_str(), "dl"_str);
    ASSERT_EQ(normalized->arguments.tokens.len(), usize(1));
    EXPECT_EQ(normalized->arguments.tokens[usize {}].as_str(), "-lm"_str);
}

TEST(CompilerArguments, ClassifiesExternalDataAccessAsCodegen) {
    auto parser = make_clang_cpp_argument_parser();
    ASSERT_TRUE(parser.is_ok());
    auto arguments =
        parser->parse(strings("-fno-direct-access-external-data"_str), "compiler arguments"_str);
    ASSERT_TRUE(arguments.is_ok());
    ASSERT_EQ(arguments->occurrences.len(), usize(1));
    const auto& argument = arguments->occurrences[usize {}].argument;
    ASSERT_TRUE(argument.is_Family());
    EXPECT_EQ(argument.as_Family().domain, cpp::CppOptionFamilyDomain::Codegen);
    EXPECT_EQ(argument.as_Family().family.as_str(), "direct-access-external-data"_str);
}

TEST(CompilerArguments, NormalizesRuntimeSearchRequirements) {
    auto normalized = normalize_clang_link_arguments(lito::link::ArgumentSequence {
        .tokens   = strings("-Wl,-rpath,$ORIGIN"_str,
                            "-Wl,--push-state,--as-needed,--rpath,/tmp/build-lib,--pop-state"_str,
                            "-Wl,-rpath-link,/tmp/link-lib,-rpath=$ORIGIN"_str,
                            "-Xlinker"_str,
                            "-rpath"_str,
                            "-Wl,/tmp/local,--no-as-needed"_str,
                            "-lm"_str),
        .source   = "runtime search test"_Str,
        .identity = "runtime-search-v1"_Str,
    });
    ASSERT_TRUE(normalized.is_ok());
    ASSERT_EQ(normalized->requirements.runtime_search_paths.len(), usize(3));
    EXPECT_EQ(normalized->requirements.runtime_search_paths[usize {}].path.as_str(), "$ORIGIN"_str);
    EXPECT_EQ(normalized->requirements.runtime_search_paths[usize(1)].path.as_str(),
              "/tmp/build-lib"_str);
    EXPECT_EQ(normalized->requirements.runtime_search_paths[usize(2)].path.as_str(),
              "/tmp/local"_str);
    auto retained = strings("-Wl,--push-state,--as-needed,--pop-state"_str,
                            "-Wl,-rpath-link,/tmp/link-lib"_str,
                            "-Wl,--no-as-needed"_str,
                            "-lm"_str);
    ASSERT_EQ(normalized->arguments.tokens.len(), retained.len());
    for (usize index {}; index < retained.len(); ++index)
        EXPECT_EQ(normalized->arguments.tokens[index].as_str(), retained[index].as_str());

    auto legacy = normalize_clang_link_arguments(lito::link::ArgumentSequence {
        .tokens   = strings("-Wl,--disable-new-dtags,-rpath,$ORIGIN"_str),
        .source   = "legacy runtime search test"_Str,
        .identity = "runtime-search-v1"_Str,
    });
    ASSERT_TRUE(legacy.is_err());
    EXPECT_TRUE(legacy.unwrap_err().is_LegacyRpath());

    auto invalid =
        lito::artifact::make_origin_relative_runtime_path(PathBuf::from("../lib:other"_str));
    ASSERT_TRUE(invalid.is_err());
}

TEST(CompilerArguments, NormalizesMachORpathWithoutSplittingValues) {
    auto normalized = normalize_clang_link_arguments(
        lito::link::ArgumentSequence {
            .tokens   = strings("-Wl,-dead_strip,-rpath,@loader_path/../lib,-bind_at_load"_str,
                                "-Xlinker"_str,
                                "-rpath"_str,
                                "-Xlinker"_str,
                                "/tmp/local:lib,mac"_str,
                                "-Wl,-rpath,@loader_path/../lib"_str,
                                "-lm"_str),
            .source   = "Mach-O runtime search test"_Str,
            .identity = "runtime-search-v1"_Str,
        },
        lito::artifact::Format::MachO);
    ASSERT_TRUE(normalized.is_ok());
    auto& requirements = normalized->requirements;
    ASSERT_EQ(normalized->arguments.tokens.len(), usize(2));
    EXPECT_EQ(normalized->arguments.tokens[usize {}].as_str(), "-Wl,-dead_strip,-bind_at_load"_str);
    EXPECT_EQ(normalized->arguments.tokens[usize(1)].as_str(), "-lm"_str);
    ASSERT_EQ(requirements.runtime_search_paths.len(), usize(2));
    EXPECT_EQ(requirements.runtime_search_paths[usize {}].path.as_str(), "@loader_path/../lib"_str);
    EXPECT_EQ(requirements.runtime_search_paths[usize(1)].path.as_str(), "/tmp/local:lib,mac"_str);
    lito::link::append_mach_o_loader_paths(requirements);
    ASSERT_EQ(requirements.runtime_search_paths.len(), usize(3));
    EXPECT_EQ(requirements.runtime_search_paths[usize(2)].path.as_str(), "@loader_path"_str);
}

TEST(CompilerArguments, ExplicitRuntimeSearchPathsKeepOrderAndIdentity) {
    auto layout = lito::link::Requirements {};
    lito::link::append_runtime_search(layout, "/build/lib"_str, "test"_str);
    lito::link::replace_runtime_search_paths(
        layout, strings("/runtime/lib,extra"_str, "$ORIGIN"_str, "$ORIGIN"_str), "test"_str);
    ASSERT_EQ(layout.runtime_search_paths.len(), usize(3));
    EXPECT_EQ(layout.runtime_search_paths[usize {}].path.as_str(), "/runtime/lib,extra"_str);
    EXPECT_EQ(layout.runtime_search_paths[usize(1)].path.as_str(), "$ORIGIN"_str);
    EXPECT_EQ(layout.runtime_search_paths[usize(2)].path.as_str(), "$ORIGIN"_str);

    auto single = lito::link::Requirements {};
    lito::link::replace_runtime_search_paths(
        single, strings("/runtime/lib\nruntime-search=/other"_str), "test"_str);
    auto multiple = lito::link::Requirements {};
    lito::link::replace_runtime_search_paths(
        multiple, strings("/runtime/lib"_str, "/other"_str), "test"_str);
    EXPECT_NE(lito::link::requirements_identity(single),
              lito::link::requirements_identity(multiple));
}

TEST(CompilerArguments, PreservesTypedLinkProfileArguments) {
    auto normalized = normalize_clang_link_arguments(lito::link::ArgumentSequence {
        .tokens =
            strings("-Wl,--as-needed"_str, "-flto=auto"_str, "-Wl,--strip-debug"_str, "-lm"_str),
        .source   = "LDFLAGS"_Str,
        .identity = "profile-link-v1"_Str,
    });
    ASSERT_TRUE(normalized.is_ok());
    ASSERT_EQ(normalized->profile_arguments.len(), usize(2));
    EXPECT_EQ(normalized->profile_arguments[usize {}].argument.as_Lto().value,
              lito::manifest::Lto::Fat);
    EXPECT_EQ(normalized->profile_arguments[usize(1)].argument.as_Strip().value,
              lito::artifact::StripMode::DebugInfo);
    ASSERT_EQ(normalized->arguments.tokens.len(), usize(4));
    EXPECT_EQ(normalized->arguments.tokens[usize(1)].as_str(), "-flto=auto"_str);
    EXPECT_EQ(normalized->arguments.tokens[usize(2)].as_str(), "-Wl,--strip-debug"_str);
}

TEST(CompilerArguments, KeepsCVendorOptionsInTheCLanguageDomain) {
    auto parser = make_clang_cpp_argument_parser();
    ASSERT_TRUE(parser.is_ok());
    auto arguments = parser->parse_c(strings("-unknown-driver-option"_str, "-pthread"_str),
                                     "C compiler arguments"_str);
    ASSERT_TRUE(arguments.is_ok());
    ASSERT_EQ(arguments->occurrences.len(), usize(2));
    ASSERT_TRUE(arguments->occurrences[usize {}].argument.is_Vendor());
    EXPECT_EQ(arguments->occurrences[usize {}].argument.as_Vendor().option.effect,
              c::CVendorOptionEffect::Unknown);
    EXPECT_TRUE(arguments->occurrences[usize {}].argument.as_Vendor().option.preserve_raw_tokens);
    ASSERT_TRUE(arguments->occurrences[usize(1)].argument.is_Common());
    EXPECT_TRUE(arguments->occurrences[usize(1)].argument.as_Common().argument.is_Threading());

    auto options = c::apply_c_option_layer(
        c::make_c_options(compiler::CommonCompileOptions {}, lito::manifest::CStandard::C17),
        rstd::move(arguments).unwrap());
    ASSERT_TRUE(options.is_ok());
    ASSERT_EQ(options->vendor.len(), usize(1));
    EXPECT_EQ(options->vendor[usize {}].value.as_str(), "-unknown-driver-option"_str);
    EXPECT_TRUE(compiler::uses_posix_threads(options->common));
}

TEST(CompilerArguments, DecodesCommonCodegenSettingsForCAndCpp) {
    auto parser = make_clang_cpp_argument_parser();
    ASSERT_TRUE(parser.is_ok());
    auto values = strings("-O2"_str, "-gline-tables-only"_str, "-flto=auto"_str);
    auto cpp    = parser->parse(values, "CXXFLAGS"_str);
    auto c      = parser->parse_c(values, "CFLAGS"_str);
    ASSERT_TRUE(cpp.is_ok());
    ASSERT_TRUE(c.is_ok());
    ASSERT_EQ(cpp->occurrences.len(), usize(3));
    ASSERT_EQ(c->occurrences.len(), usize(3));
    EXPECT_EQ(
        cpp->occurrences[usize {}].argument.as_CodegenSetting().setting.as_Optimization().value,
        lito::manifest::Optimization::Level2);
    EXPECT_EQ(cpp->occurrences[usize(1)].argument.as_CodegenSetting().setting.as_DebugInfo().value,
              lito::manifest::DebugInfo::LineTablesOnly);
    EXPECT_EQ(cpp->occurrences[usize(2)].argument.as_CodegenSetting().setting.as_Lto().value,
              lito::manifest::Lto::Fat);
    EXPECT_EQ(c->occurrences[usize {}].argument.as_CodegenSetting().setting.as_Optimization().value,
              lito::manifest::Optimization::Level2);
    EXPECT_EQ(c->occurrences[usize(1)].argument.as_CodegenSetting().setting.as_DebugInfo().value,
              lito::manifest::DebugInfo::LineTablesOnly);
    EXPECT_EQ(c->occurrences[usize(2)].argument.as_CodegenSetting().setting.as_Lto().value,
              lito::manifest::Lto::Fat);
}

TEST(CompilerArguments, DecodesMicrosoftRuntimeForCAndCppWithLastValueWins) {
    auto parser = make_clang_cpp_argument_parser();
    ASSERT_TRUE(parser.is_ok());
    auto values        = strings("-fms-runtime-lib=static"_str, "-fms-runtime-lib=dll_dbg"_str);
    auto cpp_arguments = parser->parse(values, "CXXFLAGS"_str);
    auto c_arguments   = parser->parse_c(values, "CFLAGS"_str);
    ASSERT_TRUE(cpp_arguments.is_ok());
    ASSERT_TRUE(c_arguments.is_ok());
    auto cpp_options = cpp::make_cpp_options("c++20"_str,
                                             lito::config::StandardLibrary::Msvc,
                                             false,
                                             false,
                                             lito::manifest::Optimization::None,
                                             lito::manifest::DebugInfo::None,
                                             cpp::CppOptionLayer {
                                                 .arguments = rstd::move(cpp_arguments).unwrap(),
                                             });
    auto c_options   = c::apply_c_option_layer(
        c::make_c_options(compiler::CommonCompileOptions {}, lito::manifest::CStandard::C17),
        rstd::move(c_arguments).unwrap());
    ASSERT_TRUE(cpp_options.is_ok());
    ASSERT_TRUE(c_options.is_ok());
    ASSERT_TRUE(cpp_options->common.microsoft_runtime_library.is_some());
    ASSERT_TRUE(c_options->common.microsoft_runtime_library.is_some());
    EXPECT_EQ(*cpp_options->common.microsoft_runtime_library,
              compiler::MicrosoftRuntimeLibrary::DynamicDebug);
    EXPECT_EQ(*c_options->common.microsoft_runtime_library,
              compiler::MicrosoftRuntimeLibrary::DynamicDebug);

    auto invalid = parser->parse(strings("-fms-runtime-lib=dynamic"_str), "CXXFLAGS"_str);
    ASSERT_TRUE(invalid.is_err());
    auto error = invalid.unwrap_err();
    ASSERT_TRUE(error.is_Argument());
    ASSERT_TRUE(error.as_Argument().source.is_InvalidValue());
    const auto& source = error.as_Argument().source.as_InvalidValue();
    EXPECT_EQ(source.value.as_str(), "dynamic"_str);
    EXPECT_TRUE(source.expected.as_str().contains("dll_dbg"_str));
}
