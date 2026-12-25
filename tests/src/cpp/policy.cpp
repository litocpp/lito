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

TEST(Cpp, MaterializesTypedDefaultWarnings) {
    auto defaults = cpp_options(
        "c++20"_str, lito::manifest::Optimization::None, lito::manifest::DebugInfo::None);
    ASSERT_EQ(defaults.diagnostics.warnings.len(), usize(6));
    EXPECT_EQ(defaults.diagnostics.warnings[usize {}].warning, compiler::CompilerWarning::All);
    EXPECT_TRUE(defaults.diagnostics.warnings[usize {}].enabled);
    EXPECT_EQ(defaults.diagnostics.warnings[usize(1)].warning, compiler::CompilerWarning::Pedantic);
    EXPECT_TRUE(defaults.diagnostics.warnings[usize(1)].enabled);
    EXPECT_EQ(defaults.diagnostics.warnings[usize(2)].warning,
              compiler::CompilerWarning::GnuStatementExpression);
    EXPECT_FALSE(defaults.diagnostics.warnings[usize(2)].enabled);
    EXPECT_EQ(defaults.diagnostics.warnings[usize(3)].warning,
              compiler::CompilerWarning::DeprecatedDeclarations);
    EXPECT_FALSE(defaults.diagnostics.warnings[usize(3)].enabled);
    EXPECT_EQ(defaults.diagnostics.warnings[usize(4)].warning,
              compiler::CompilerWarning::UnknownAttributes);
    EXPECT_TRUE(defaults.diagnostics.warnings[usize(4)].enabled);

    auto parsed = argument_layer(strings("-Wall"_str, "-Wno-deprecated-declarations"_str));
    ASSERT_EQ(parsed.occurrences.len(), usize(2));
    ASSERT_TRUE(parsed.occurrences[usize {}].argument.is_Common());
    ASSERT_TRUE(parsed.occurrences[usize(1)].argument.is_Common());
    EXPECT_TRUE(parsed.occurrences[usize {}].argument.as_Common().argument.is_Warning());
    EXPECT_TRUE(parsed.occurrences[usize(1)].argument.as_Common().argument.is_Warning());
}

TEST(C, MaterializesTypedCommonOptions) {
    auto options =
        c::make_c_options(compiler::CommonCompileOptions {}, lito::manifest::CStandard::C23);
    ASSERT_EQ(options.diagnostics.warnings.len(), usize(4));
    EXPECT_EQ(options.diagnostics.warnings[usize {}].warning, compiler::CompilerWarning::All);
    EXPECT_EQ(options.diagnostics.warnings[usize(1)].warning, compiler::CompilerWarning::Pedantic);
    EXPECT_EQ(options.diagnostics.warnings[usize(2)].warning,
              compiler::CompilerWarning::UnknownAttributes);

    auto       layer       = c::CArgumentLayer {};
    const auto push_common = [&](compiler::CommonCompilerArgument argument) {
        layer.occurrences.push(c::CCompilerArgumentOccurrence {
            .argument = c::CCompilerArgument::Common(rstd::move(argument)),
        });
    };
    push_common(compiler::CommonCompilerArgument::Target("aarch64-linux-gnu"_Str));
    push_common(compiler::CommonCompilerArgument::Sysroot("/opt/aarch64-sysroot"_Str));
    push_common(compiler::CommonCompilerArgument::Threading(compiler::ThreadingModel::Posix));
    push_common(compiler::CommonCompilerArgument::PositionIndependentCode(
        compiler::PositionIndependentMode::Disabled));
    push_common(compiler::CommonCompilerArgument::Warning(compiler::CompilerWarningOption {
        .warning = compiler::CompilerWarning::Pedantic,
        .enabled = false,
    }));
    auto applied = c::apply_c_option_layer(rstd::move(options), rstd::move(layer));
    ASSERT_TRUE(applied.is_ok());
    options = rstd::move(applied).unwrap();

    ASSERT_TRUE(options.common.target.target.is_some());
    EXPECT_EQ(options.common.target.target->as_str(), "aarch64-linux-gnu"_str);
    ASSERT_TRUE(options.common.target.sysroot.is_some());
    EXPECT_EQ(options.common.target.sysroot->as_str(), "/opt/aarch64-sysroot"_str);
    EXPECT_TRUE(compiler::uses_posix_threads(options.common));
    EXPECT_EQ(options.common.codegen.position_independent_code,
              compiler::PositionIndependentMode::Disabled);
    EXPECT_FALSE(options.diagnostics.enabled(compiler::CompilerWarning::Pedantic));
}

TEST(Cpp, MaterializesTypedDefaultPositionIndependentCode) {
    auto defaults = cpp_options(
        "c++20"_str, lito::manifest::Optimization::None, lito::manifest::DebugInfo::None);
    EXPECT_EQ(defaults.common.codegen.position_independent_code,
              compiler::PositionIndependentMode::Default);

    auto parsed = argument_layer(strings("-fno-PIC"_str));
    ASSERT_EQ(parsed.occurrences.len(), usize(1));
    ASSERT_TRUE(parsed.occurrences[usize {}].argument.is_Common());
    EXPECT_TRUE(
        parsed.occurrences[usize {}].argument.as_Common().argument.is_PositionIndependentCode());

    auto disabled = cpp_options("c++20"_str,
                                lito::manifest::Optimization::None,
                                lito::manifest::DebugInfo::None,
                                strings("-fno-PIC"_str));
    EXPECT_EQ(disabled.common.codegen.position_independent_code,
              compiler::PositionIndependentMode::Disabled);
}

TEST(Cpp, PreservesTargetInstrumentationAndDiagnosticOrder) {
    auto first = cpp_options("c++20"_str,
                             manifest::Optimization::None,
                             manifest::DebugInfo::None,
                             strings("-mavx2"_str,
                                     "-mno-avx"_str,
                                     "-mavx2"_str,
                                     "-fsanitize=address"_str,
                                     "-fno-sanitize=address"_str,
                                     "-fsanitize=address"_str,
                                     "-Werror=unused"_str,
                                     "-Wno-error=unused"_str,
                                     "-Werror=unused"_str));
    ASSERT_EQ(first.target.features.len(), usize(3));
    EXPECT_EQ(first.target.features[usize(1)].value.as_str(), "-mno-avx"_str);
    EXPECT_EQ(first.target.features[usize(2)].value.as_str(), "-mavx2"_str);
    EXPECT_EQ(
        first.codegen.instrumentation,
        strings("-fsanitize=address"_str, "-fno-sanitize=address"_str, "-fsanitize=address"_str));
    EXPECT_EQ(first.diagnostics.options,
              strings("-Werror=unused"_str, "-Wno-error=unused"_str, "-Werror=unused"_str));
    auto other = cpp_options(
        "c++20"_str,
        manifest::Optimization::None,
        manifest::DebugInfo::None,
        strings(
            "-mavx2"_str, "-mno-avx"_str, "-fsanitize=address"_str, "-fno-sanitize=address"_str));
    EXPECT_NE(cpp::cpp_scan_identity(first).as_str(), cpp::cpp_scan_identity(other).as_str());
    EXPECT_NE(cpp::cpp_abi_compatibility_identity(first).as_str(),
              cpp::cpp_abi_compatibility_identity(other).as_str());
    auto merged = cpp::merge_cpp_options(first.clone(), first);
    ASSERT_TRUE(merged.is_ok());
    EXPECT_EQ(merged->target.features.len(), first.target.features.len());
    EXPECT_EQ(merged->codegen.instrumentation, first.codegen.instrumentation);
}

TEST(Cpp, ExplicitMacroMapsOverridePackageDefaultsAcrossLayers) {
    auto       configured  = cpp_options("c++20"_str,
                                         manifest::Optimization::None,
                                         manifest::DebugInfo::None,
                                         strings("-fdebug-prefix-map=/work=/debug"_str));
    auto&      common      = configured.common;
    const auto add_package = [&](ref<str> root, ref<str> name) {
        common.append_prefix_map(compiler::PathPrefixMap {
            .kind            = compiler::PrefixMapKind::Macro,
            .from            = String::make(root),
            .to              = String::make(name),
            .package_default = true,
        });
    };
    add_package("/work/app/"_str, "/local/app/"_str);
    add_package("/work/app/"_str, "/local/app/"_str);
    add_package("/work/app/core/"_str, "/local/core/"_str);
    add_package("/work/app2/"_str, "/local/app2/"_str);
    ASSERT_EQ(common.prefix_maps.len(), usize(4));
    auto other  = cpp_options("c++20"_str,
                              manifest::Optimization::None,
                              manifest::DebugInfo::None,
                              strings("-ffile-prefix-map=/work/app/=/override/"_str));
    auto merged = cpp::merge_cpp_options(configured.clone(), other);
    ASSERT_TRUE(merged.is_ok());
    ASSERT_EQ(merged->common.prefix_maps.len(), usize(3));
    EXPECT_EQ(merged->common.prefix_maps[usize(1)].to.as_str(), "/local/app2/"_str);
    EXPECT_EQ(merged->common.prefix_maps[usize(2)].to.as_str(), "/override/"_str);
    auto reversed = cpp::merge_cpp_options(other.clone(), configured);
    ASSERT_TRUE(reversed.is_ok());
    ASSERT_EQ(reversed->common.prefix_maps.len(), usize(3));
    EXPECT_EQ(reversed->common.prefix_maps[usize(2)].to.as_str(), "/local/app2/"_str);
}

TEST(Cpp, SeparatesDebugAndMacroPathIdentities) {
    auto parser = make_clang_cpp_argument_parser();
    ASSERT_TRUE(parser.is_ok());
    auto base  = cpp_options("c++20"_str, manifest::Optimization::None, manifest::DebugInfo::None);
    auto plain = c::make_c_options({}, manifest::CStandard::C17);
    const auto check = [&](ref<str> flag, bool affects_scan) {
        auto configured = cpp_options(
            "c++20"_str, manifest::Optimization::None, manifest::DebugInfo::None, strings(flag));
        EXPECT_TRUE(configured.vendor.is_empty());
        EXPECT_NE(cpp::cpp_compile_identity(base).as_str(),
                  cpp::cpp_compile_identity(configured).as_str());
        EXPECT_EQ(cpp::cpp_scan_identity(base).as_str() !=
                      cpp::cpp_scan_identity(configured).as_str(),
                  affects_scan);
        auto merged = cpp::merge_cpp_options(base.clone(), configured);
        ASSERT_TRUE(merged.is_ok());
        EXPECT_EQ(merged->common.file_reproducible, configured.common.file_reproducible);
        ASSERT_EQ(merged->common.prefix_maps.len(), configured.common.prefix_maps.len());
        for (const auto& mapping : merged->common.prefix_maps) {
            EXPECT_EQ(mapping.kind, configured.common.prefix_maps[usize {}].kind);
            EXPECT_EQ(mapping.from.as_str(), "/old"_str);
            EXPECT_EQ(mapping.to.as_str(), "/new"_str);
        }
        auto layer = parser->parse_c(strings(flag), "CFLAGS"_str);
        ASSERT_TRUE(layer.is_ok());
        auto applied = c::apply_c_option_layer(plain.clone(), rstd::move(layer).unwrap());
        ASSERT_TRUE(applied.is_ok());
        EXPECT_NE(c::c_compile_identity(plain).as_str(), c::c_compile_identity(*applied).as_str());
        EXPECT_EQ(c::c_scan_identity(plain).as_str() != c::c_scan_identity(*applied).as_str(),
                  affects_scan);
    };
    check("-fdebug-prefix-map=/old=/new"_str, false);
    check("-ffile-prefix-map=/old=/new"_str, true);
    check("-fmacro-prefix-map=/old=/new"_str, true);
    check("-fno-file-reproducible"_str, true);
}

TEST(Cpp, SeparatesDriverOptionsByEffect) {
    auto base   = cpp_options("c++20"_str, manifest::Optimization::None, manifest::DebugInfo::None);
    auto parser = make_clang_cpp_argument_parser();
    ASSERT_TRUE(parser.is_ok());
    auto codegen    = strings("-ffunction-sections"_str,
                              "-falign-loops=32"_str,
                              "-fdata-sections"_str,
                              "-fomit-frame-pointer"_str,
                              "-fno-omit-frame-pointer"_str,
                              "-fno-plt"_str,
                              "-fasynchronous-unwind-tables"_str,
                              "-pipe"_str,
                              "-ffat-lto-objects"_str,
                              "-fstack-clash-protection"_str);
    auto configured = cpp_options("c++20"_str,
                                  manifest::Optimization::None,
                                  manifest::DebugInfo::None,
                                  as<Clone>(codegen).clone());
    ASSERT_EQ(configured.common.driver_options.len(), codegen.len());
    EXPECT_TRUE(configured.vendor.is_empty());
    EXPECT_NE(cpp::cpp_compile_identity(base).as_str(),
              cpp::cpp_compile_identity(configured).as_str());
    EXPECT_EQ(cpp::cpp_scan_identity(base).as_str(), cpp::cpp_scan_identity(configured).as_str());
    EXPECT_EQ(cpp::cpp_bmi_compatibility_identity(base).as_str(),
              cpp::cpp_bmi_compatibility_identity(configured).as_str());
    auto c_flags = parser->parse_c(codegen, "CFLAGS"_str);
    ASSERT_TRUE(c_flags.is_ok());
    auto plain   = c::make_c_options({}, manifest::CStandard::C17);
    auto applied = c::apply_c_option_layer(plain.clone(), rstd::move(c_flags).unwrap());
    ASSERT_TRUE(applied.is_ok());
    EXPECT_TRUE(applied->vendor.is_empty());
    EXPECT_NE(c::c_compile_identity(plain).as_str(), c::c_compile_identity(*applied).as_str());
    EXPECT_EQ(c::c_scan_identity(plain).as_str(), c::c_scan_identity(*applied).as_str());
    auto math = cpp_options("c++20"_str,
                            manifest::Optimization::None,
                            manifest::DebugInfo::None,
                            strings("-ffast-math"_str,
                                    "-ffp-contract=off"_str,
                                    "-fno-builtin"_str,
                                    "-fno-builtin-strlen"_str));
    ASSERT_EQ(math.common.driver_options.len(), usize(4));
    EXPECT_NE(cpp::cpp_scan_identity(base).as_str(), cpp::cpp_scan_identity(math).as_str());
    EXPECT_NE(cpp::cpp_bmi_compatibility_identity(base).as_str(),
              cpp::cpp_bmi_compatibility_identity(math).as_str());
    auto identity = format();
    EXPECT_FALSE(cpp::check_bmi_compatibility(identity, base, {}, identity, math).compatible());
    EXPECT_TRUE(parser->parse(strings("-ffp-contract=bad"_str), "CXXFLAGS"_str).is_err());
    EXPECT_TRUE(parser->parse_c(strings("-fcf-protection=bad"_str), "CFLAGS"_str).is_err());
}

TEST(Cpp, LoopAlignmentOnlyChangesCodegen) {
    auto parser = make_clang_cpp_argument_parser();
    ASSERT_TRUE(parser.is_ok());
    const auto configured = [](ref<str> flag) {
        return cpp_options(
            "c++20"_str, manifest::Optimization::None, manifest::DebugInfo::None, strings(flag));
    };
    auto first  = configured("-falign-loops=16"_str);
    auto second = configured("-falign-loops=32"_str);
    ASSERT_EQ(second.common.driver_options.len(), usize(1));
    EXPECT_EQ(second.common.driver_options[usize {}].effect,
              compiler::CompilerDriverOptionEffect::Codegen);
    EXPECT_TRUE(second.vendor.is_empty());
    EXPECT_NE(cpp::cpp_compile_identity(first).as_str(),
              cpp::cpp_compile_identity(second).as_str());
    EXPECT_EQ(cpp::cpp_scan_identity(first).as_str(), cpp::cpp_scan_identity(second).as_str());
    EXPECT_EQ(cpp::cpp_bmi_compatibility_identity(first).as_str(),
              cpp::cpp_bmi_compatibility_identity(second).as_str());
    EXPECT_TRUE(parser->parse(strings("-falign-loops"_str), "CXXFLAGS"_str).is_err());
    EXPECT_TRUE(parser->parse_c(strings("-falign-loops="_str), "CFLAGS"_str).is_err());
}

TEST(Cpp, VectorLibraryOnlyChangesCodegen) {
    auto parser = make_clang_cpp_argument_parser();
    ASSERT_TRUE(parser.is_ok());
    const auto configured = [](ref<str> flag) {
        return cpp_options(
            "c++20"_str, manifest::Optimization::None, manifest::DebugInfo::None, strings(flag));
    };
    auto plain = configured("-fveclib=none"_str);
    auto math  = configured("-fveclib=libmvec"_str);
    ASSERT_EQ(math.common.driver_options.len(), usize(1));
    EXPECT_EQ(math.common.driver_options[usize {}].effect,
              compiler::CompilerDriverOptionEffect::Codegen);
    EXPECT_TRUE(math.vendor.is_empty());
    EXPECT_NE(cpp::cpp_compile_identity(plain).as_str(), cpp::cpp_compile_identity(math).as_str());
    EXPECT_EQ(cpp::cpp_scan_identity(plain).as_str(), cpp::cpp_scan_identity(math).as_str());
    EXPECT_EQ(cpp::cpp_bmi_compatibility_identity(plain).as_str(),
              cpp::cpp_bmi_compatibility_identity(math).as_str());

    auto c_flags = parser->parse_c(strings("-fveclib=Accelerate"_str), "CFLAGS"_str);
    ASSERT_TRUE(c_flags.is_ok());
    auto base    = c::make_c_options({}, manifest::CStandard::C17);
    auto applied = c::apply_c_option_layer(base.clone(), rstd::move(c_flags).unwrap());
    ASSERT_TRUE(applied.is_ok());
    EXPECT_TRUE(applied->vendor.is_empty());
    EXPECT_NE(c::c_compile_identity(base).as_str(), c::c_compile_identity(*applied).as_str());
    EXPECT_EQ(c::c_scan_identity(base).as_str(), c::c_scan_identity(*applied).as_str());

    auto invalid = parser->parse(strings("-fveclib=Libmvec"_str), "build.options"_str);
    ASSERT_TRUE(invalid.is_err());
    auto error = rstd::move(invalid).unwrap_err();
    ASSERT_TRUE(error.is_Argument());
    EXPECT_TRUE(error.as_Argument().source.is_InvalidValue());
    EXPECT_EQ(error.as_Argument().context.as_str(), "build.options"_str);
    EXPECT_TRUE(rstd::format("{}", error.as_Argument().source).as_str().contains("libmvec"_str));
    EXPECT_TRUE(parser->parse_c(strings("-fveclib="_str), "CFLAGS"_str).is_err());
    EXPECT_TRUE(parser->parse(strings("-fveclib"_str, "libmvec"_str), "CXXFLAGS"_str).is_err());
}

TEST(Cpp, SharesRelocationAndPreprocessorOptionsWithC) {
    auto parser = make_clang_cpp_argument_parser();
    ASSERT_TRUE(parser.is_ok());
    using Mode = compiler::PositionIndependentMode;
    auto base  = cpp_options("c++20"_str, manifest::Optimization::None, manifest::DebugInfo::None);
    auto plain = c::make_c_options({}, manifest::CStandard::C17);
    const auto check = [&](Vec<String> flags, Mode expected) {
        auto layer = parser->parse_c(flags, "CFLAGS"_str);
        ASSERT_TRUE(layer.is_ok());
        auto applied = c::apply_c_option_layer(plain.clone(), rstd::move(layer).unwrap());
        ASSERT_TRUE(applied.is_ok());
        EXPECT_EQ(applied->common.codegen.position_independent_code, expected);
        EXPECT_NE(c::c_scan_identity(plain).as_str(), c::c_scan_identity(*applied).as_str());
        auto configured = cpp_options("c++20"_str,
                                      manifest::Optimization::None,
                                      manifest::DebugInfo::None,
                                      rstd::move(flags));
        EXPECT_EQ(configured.common.codegen.position_independent_code, expected);
        EXPECT_NE(cpp::cpp_scan_identity(base).as_str(),
                  cpp::cpp_scan_identity(configured).as_str());
    };
    check(strings("-fPIC"_str, "-fPIE"_str), Mode::Pie);
    check(strings("-fPIE"_str, "-fPIC"_str), Mode::Pic);
    check(strings("-fpie"_str, "-fpic"_str), Mode::SmallPic);
    check(strings("-fpic"_str, "-fpie"_str), Mode::SmallPie);
    check(strings("-fPIE"_str, "-fno-pic"_str), Mode::Disabled);
    check(strings("-fPIC"_str, "-fno-PIE"_str), Mode::Disabled);
    check(strings("-Wno-deprecated"_str), Mode::Default);
    check(strings("-fcf-protection=full"_str), Mode::Default);
    check(strings("-fstack-protector-strong"_str), Mode::Default);
    check(strings("-fsanitize=address"_str), Mode::Default);
}

TEST(Cpp, AppliesTargetLocalVisibilityWithLastValueWins) {
    auto defaults = cpp_options(
        "c++20"_str, lito::manifest::Optimization::None, lito::manifest::DebugInfo::None);
    EXPECT_EQ(defaults.codegen.visibility.symbols, cpp::CppSymbolVisibility::Hidden);
    EXPECT_TRUE(defaults.codegen.visibility.types.is_none());
    EXPECT_FALSE(defaults.codegen.visibility.inlines_hidden);

    auto configured = cpp_options("c++20"_str,
                                  lito::manifest::Optimization::None,
                                  lito::manifest::DebugInfo::None,
                                  strings("-fvisibility=internal"_str,
                                          "-fvisibility=default"_str,
                                          "-ftype-visibility=protected"_str,
                                          "-fvisibility-inlines-hidden"_str,
                                          "-fno-visibility-inlines-hidden"_str));
    EXPECT_EQ(configured.codegen.visibility.symbols, cpp::CppSymbolVisibility::Default);
    ASSERT_TRUE(configured.codegen.visibility.types.is_some());
    EXPECT_EQ(*configured.codegen.visibility.types, cpp::CppSymbolVisibility::Protected);
    EXPECT_FALSE(configured.codegen.visibility.inlines_hidden);

    auto cloned = as<Clone>(configured).clone();
    ASSERT_TRUE(cloned.codegen.visibility.types.is_some());
    EXPECT_EQ(*cloned.codegen.visibility.types, cpp::CppSymbolVisibility::Protected);
    auto merged = cpp::merge_cpp_options(as<Clone>(defaults).clone(), configured);
    ASSERT_TRUE(merged.is_ok());
    EXPECT_EQ(merged->codegen.visibility.symbols, cpp::CppSymbolVisibility::Default);
    ASSERT_TRUE(merged->codegen.visibility.types.is_some());
    EXPECT_EQ(*merged->codegen.visibility.types, cpp::CppSymbolVisibility::Protected);
    auto reset = cpp::merge_cpp_options(rstd::move(cloned), defaults);
    ASSERT_TRUE(reset.is_ok());
    EXPECT_EQ(reset->codegen.visibility.symbols, cpp::CppSymbolVisibility::Hidden);
    EXPECT_TRUE(reset->codegen.visibility.types.is_none());

    EXPECT_NE(cpp::cpp_compile_identity(defaults).as_str(),
              cpp::cpp_compile_identity(configured).as_str());
    EXPECT_EQ(cpp::cpp_scan_identity(defaults).as_str(),
              cpp::cpp_scan_identity(configured).as_str());
    EXPECT_EQ(cpp::cpp_bmi_compatibility_identity(defaults).as_str(),
              cpp::cpp_bmi_compatibility_identity(configured).as_str());
    EXPECT_EQ(cpp::cpp_abi_compatibility_identity(defaults).as_str(),
              cpp::cpp_abi_compatibility_identity(configured).as_str());
    EXPECT_EQ(
        cpp::cpp_public_requirements_identity(cpp::cpp_public_requirements(defaults)).as_str(),
        cpp::cpp_public_requirements_identity(cpp::cpp_public_requirements(configured)).as_str());
}

TEST(Cpp, MaterializesTypedSizedDeallocationPolicy) {
    auto automatic = cpp_options(
        "c++20"_str, lito::manifest::Optimization::None, lito::manifest::DebugInfo::None);
    EXPECT_EQ(automatic.language.sized_deallocation, cpp::CppSizedDeallocation::Auto);

    auto enabled  = cpp_options("c++20"_str,
                                lito::manifest::Optimization::None,
                                lito::manifest::DebugInfo::None,
                                strings("-fsized-deallocation"_str));
    auto disabled = cpp_options("c++20"_str,
                                lito::manifest::Optimization::None,
                                lito::manifest::DebugInfo::None,
                                strings("-fno-sized-deallocation"_str));
    EXPECT_EQ(enabled.language.sized_deallocation, cpp::CppSizedDeallocation::Enabled);
    EXPECT_EQ(disabled.language.sized_deallocation, cpp::CppSizedDeallocation::Disabled);
    EXPECT_NE(cpp::cpp_compile_identity(automatic).as_str(),
              cpp::cpp_compile_identity(enabled).as_str());
    EXPECT_NE(cpp::cpp_scan_identity(automatic).as_str(), cpp::cpp_scan_identity(enabled).as_str());
    EXPECT_NE(cpp::cpp_bmi_compatibility_identity(automatic).as_str(),
              cpp::cpp_bmi_compatibility_identity(enabled).as_str());

    auto parsed =
        argument_layer(strings("-fsized-deallocation"_str, "-fno-sized-deallocation"_str));
    ASSERT_EQ(parsed.occurrences.len(), usize(2));
    EXPECT_TRUE(parsed.occurrences[usize {}].argument.is_SizedDeallocation());
    EXPECT_TRUE(parsed.occurrences[usize(1)].argument.is_SizedDeallocation());
}

TEST(Cpp, NormalizesCommonOptionsBeforeToolchainMapping) {
    auto first = cpp_options(
        "c++20"_str,
        lito::manifest::Optimization::None,
        lito::manifest::DebugInfo::Full,
        strings(
            "-Wall"_str, "-fPIC"_str, "--target=x86_64-unknown-linux-gnu"_str, "-mno-sse2"_str));
    auto second = cpp_options("c++20"_str,
                              lito::manifest::Optimization::None,
                              lito::manifest::DebugInfo::Full,
                              strings("-Wall"_str,
                                      "--target"_str,
                                      "x86_64-unknown-linux-gnu"_str,
                                      "-mno-sse2"_str,
                                      "-fPIC"_str));
    EXPECT_EQ(cpp::cpp_compile_identity(first).as_str(),
              cpp::cpp_compile_identity(second).as_str());

    auto ordered =
        cpp::make_cpp_options("c++20"_str,
                              lito::config::StandardLibrary::Libcxx,
                              false,
                              false,
                              lito::manifest::Optimization::None,
                              lito::manifest::DebugInfo::None,
                              cpp::CppOptionLayer {
                                  .include_directories = paths("first"_str, "second"_str),
                              });
    auto reversed =
        cpp::make_cpp_options("c++20"_str,
                              lito::config::StandardLibrary::Libcxx,
                              false,
                              false,
                              lito::manifest::Optimization::None,
                              lito::manifest::DebugInfo::None,
                              cpp::CppOptionLayer {
                                  .include_directories = paths("second"_str, "first"_str),
                              });
    ASSERT_TRUE(ordered.is_ok());
    ASSERT_TRUE(reversed.is_ok());
    EXPECT_NE(cpp::cpp_compile_identity(*ordered).as_str(),
              cpp::cpp_compile_identity(*reversed).as_str());

    auto draft_standard = cpp_options(
        "c++2b"_str, lito::manifest::Optimization::None, lito::manifest::DebugInfo::None);
    auto published_standard = cpp_options(
        "c++23"_str, lito::manifest::Optimization::None, lito::manifest::DebugInfo::None);
    EXPECT_EQ(cpp::cpp_compile_identity(draft_standard).as_str(),
              cpp::cpp_compile_identity(published_standard).as_str());
}

TEST(Cpp, RejectsRawOverridesOfTypedSettings) {
    auto standard =
        cpp::make_cpp_options("c++20"_str,
                              lito::config::StandardLibrary::Libcxx,
                              false,
                              false,
                              lito::manifest::Optimization::None,
                              lito::manifest::DebugInfo::Full,
                              cpp::CppOptionLayer {
                                  .arguments = argument_layer(strings("-std=c++23"_str)),
                              });
    auto optimization = cpp::make_cpp_options("c++20"_str,
                                              lito::config::StandardLibrary::Libcxx,
                                              false,
                                              false,
                                              lito::manifest::Optimization::None,
                                              lito::manifest::DebugInfo::Full,
                                              cpp::CppOptionLayer {
                                                  .arguments = argument_layer(strings("-O3"_str)),
                                              });
    auto rtti = cpp::make_cpp_options("c++20"_str,
                                      lito::config::StandardLibrary::Libcxx,
                                      false,
                                      false,
                                      lito::manifest::Optimization::None,
                                      lito::manifest::DebugInfo::Full,
                                      cpp::CppOptionLayer {
                                          .arguments = argument_layer(strings("-frtti"_str)),
                                      });
    EXPECT_TRUE(standard.is_err());
    EXPECT_TRUE(optimization.is_err());
    EXPECT_TRUE(rtti.is_err());
    auto optimization_error = rstd::move(optimization).unwrap_err();
    ASSERT_TRUE(optimization_error.is_Message());
    EXPECT_TRUE(optimization_error.as_Message().message.as_str().contains("optimization"_str));
}
