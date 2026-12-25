#include <rstd/test/gtest.hpp>

import rstd;
import rstd.test;
import lito.core;
import lito.cpp;
import lito.toolchain;

using namespace rstd::prelude;
using namespace rstd::literals;
using namespace lito;

namespace
{

auto context_with(Vec<String>                  options,
                  lito::manifest::Optimization optimization = lito::manifest::Optimization::Default,
                  lito::manifest::DebugInfo    debug_info   = lito::manifest::DebugInfo::None)
    -> cpp::CompileContext {
    auto parser = make_clang_cpp_argument_parser();
    if (parser.is_err()) return cpp::CompileContext {};
    auto arguments = parser->parse(options, "clang-builtin-context-test"_str);
    if (arguments.is_err()) return cpp::CompileContext {};
    auto normalized = cpp::make_cpp_options("c++20"_str,
                                            lito::config::StandardLibrary::Libcxx,
                                            false,
                                            false,
                                            optimization,
                                            debug_info,
                                            cpp::CppOptionLayer {
                                                .arguments = rstd::move(arguments).unwrap(),
                                            });
    if (normalized.is_err()) return cpp::CompileContext {};
    return cpp::CompileContext {
        .language = cpp::LanguageCompileContext::Cpp(
            cpp::BmiRequest {}, rstd::move(normalized).unwrap(), cpp::CppPublicRequirements {}),
    };
}

auto context_with_standard(ref<str> standard) -> cpp::CompileContext {
    auto normalized = cpp::make_cpp_options(standard,
                                            lito::config::StandardLibrary::Libcxx,
                                            false,
                                            false,
                                            lito::manifest::Optimization::Default,
                                            lito::manifest::DebugInfo::None);
    if (normalized.is_err()) return cpp::CompileContext {};
    return cpp::CompileContext {
        .language = cpp::LanguageCompileContext::Cpp(
            cpp::BmiRequest {}, rstd::move(normalized).unwrap(), cpp::CppPublicRequirements {}),
    };
}

template<typename... Values>
auto options(Values... values) -> Vec<String> {
    auto result = Vec<String>::with_capacity(usize(sizeof...(Values)));
    (result.push(String::make(values)), ...);
    return result;
}

auto same_command(const Vec<String>& left, const Vec<String>& right) -> bool {
    if (left.len() != right.len()) return false;
    for (auto index = usize {}; index < left.len(); ++index) {
        if (left[index].as_str() != right[index].as_str()) return false;
    }
    return true;
}

} // namespace

auto run_clang_builtin_context_test() -> int {
    auto created = ClangToolchain::create(lito::config::ToolchainSpec {
        .cxx = PathBuf::from("clang++"_str),
        .ar  = PathBuf::from("llvm-ar"_str),
    });
    if (created.is_err()) return 1;
    auto toolchain = rstd::move(created).unwrap();

    auto debug     = toolchain.builtin_context(context_with(options("-Wall"_str, "-fPIC"_str),
                                                            lito::manifest::Optimization::None,
                                                            lito::manifest::DebugInfo::Full));
    auto reordered = toolchain.builtin_context(
        context_with(options("-fPIC"_str, "-Wall"_str), lito::manifest::Optimization::None));
    if (debug.is_err() || reordered.is_err()) return 2;
    if (debug->key.as_str() != reordered->key.as_str() ||
        ! same_command(debug->query_command, reordered->query_command)) {
        return 3;
    }

    auto optimized = toolchain.builtin_context(
        context_with(options("-fPIC"_str), lito::manifest::Optimization::Level3));
    if (optimized.is_err()) return 4;
    if (optimized->key.as_str() == debug->key.as_str()) return 5;

    auto target_attached = toolchain.builtin_context(
        context_with(options("--target=x86_64-pc-linux-gnu"_str, "-fPIC"_str, "-fno-PIC"_str)));
    auto target_separate = toolchain.builtin_context(
        context_with(options("-target"_str, "x86_64-pc-linux-gnu"_str, "-fno-PIC"_str)));
    if (target_attached.is_err() || target_separate.is_err()) return 6;
    if (target_attached->key.as_str() != target_separate->key.as_str() ||
        ! same_command(target_attached->query_command, target_separate->query_command)) {
        return 7;
    }

    auto target_feature =
        toolchain.builtin_context(context_with(options("-mavx2"_str, "-mno-avx"_str)));
    auto target_feature_direct =
        toolchain.builtin_context(context_with(options("-mno-avx"_str, "-mavx2"_str)));
    if (target_feature.is_err() || target_feature_direct.is_err()) return 8;
    if (target_feature->key.as_str() == target_feature_direct->key.as_str()) return 9;

    auto llvm_debug = toolchain.builtin_context(context_with(options("-mllvm=lito-ignored"_str),
                                                             lito::manifest::Optimization::Default,
                                                             lito::manifest::DebugInfo::Full));
    auto llvm_debug_direct = toolchain.builtin_context(context_with(options()));
    if (llvm_debug.is_err() || llvm_debug_direct.is_err()) return 10;
    if (llvm_debug->key.as_str() != llvm_debug_direct->key.as_str() ||
        ! same_command(llvm_debug->query_command, llvm_debug_direct->query_command)) {
        return 11;
    }

    auto visibility =
        toolchain.builtin_context(context_with(options("-fvisibility=default"_str,
                                                       "-ftype-visibility=protected"_str,
                                                       "-fvisibility-inlines-hidden"_str)));
    if (visibility.is_err()) return 12;
    if (visibility->key.as_str() != llvm_debug_direct->key.as_str() ||
        ! same_command(visibility->query_command, llvm_debug_direct->query_command)) {
        return 13;
    }

    auto cxx23 = toolchain.builtin_context(context_with_standard("c++23"_str));
    auto cxx17 = toolchain.builtin_context(context_with_standard("c++17"_str));
    if (cxx23.is_err() || cxx23->key.as_str() == debug->key.as_str()) return 14;
    if (cxx17.is_ok()) return 15;
    return 0;
}

TEST(ClangBuiltinContext, RelevantOptionsOnly) {
    EXPECT_EQ(run_clang_builtin_context_test(), 0);
}

TEST(ClangBuiltinContext, NormalizesMappedMacroPathsForTheTarget) {
    auto context = context_with(options("-ffile-prefix-map=old/=src/./"_str));
    ASSERT_TRUE(context.language.is_Cpp());
    auto common = context.language.as_Cpp().options.common.clone();
    auto target = lito::system::TargetInfo { .family = lito::system::TargetFamily::Unix };
    auto paths  = toolchain::MacroFilePaths::make(common, target);
    auto posix  = paths.remap("old/lib//../main.cpp"_str);
    ASSERT_TRUE(posix.is_some());
    EXPECT_EQ(posix->as_str(), "src/lib/../main.cpp"_str);
    auto unmapped = paths.remap("other//./main.cpp"_str);
    ASSERT_TRUE(unmapped.is_some());
    EXPECT_EQ(unmapped->as_str(), "other/main.cpp"_str);
    target.family = lito::system::TargetFamily::Windows;
    auto windows  = toolchain::MacroFilePaths::make(common, target).remap("old/lib/main.cpp"_str);
    ASSERT_TRUE(windows.is_some());
    EXPECT_EQ(windows->as_str(), "src\\lib\\main.cpp"_str);
    common.file_reproducible = Some(false);
    auto literal = toolchain::MacroFilePaths::make(common, target).remap("old/lib//file.cpp"_str);
    ASSERT_TRUE(literal.is_some());
    EXPECT_EQ(literal->as_str(), "src/./lib//file.cpp"_str);
}

TEST(ClangBuiltinContext, StandardLibraryIgnoresOnlyAutomaticPackageMaps) {
    auto base = context_with(options("-fmacro-prefix-map=/work/sdk=/sdk"_str));
    cpp::refresh_compile_context_identity(base);
    auto package = base.clone();
    package.language.as_Cpp().options.common.append_prefix_map(compiler::PathPrefixMap {
        .kind            = compiler::PrefixMapKind::Macro,
        .from            = "/work/app/"_Str,
        .to              = "/local/app/"_Str,
        .package_default = true,
    });
    cpp::refresh_compile_context_identity(package);
    EXPECT_NE(base.id.as_str(), package.id.as_str());
    EXPECT_NE(base.scan_id.as_str(), package.scan_id.as_str());
    EXPECT_EQ(base.standard_library_identity(), package.standard_library_identity());
    auto standard = package.for_standard_library();
    EXPECT_EQ(standard.id.as_str(), package.standard_library_identity());
    EXPECT_FALSE(standard.allows_build_plugin());
    const auto& maps = standard.language.as_Cpp().options.common.prefix_maps;
    ASSERT_EQ(maps.len(), usize(1));
    EXPECT_EQ(maps[usize {}].to.as_str(), "/sdk"_str);
}

TEST(ClangBuiltinContext, ProjectsOrderedDriverOptionsForCAndCpp) {
    auto created = ClangToolchain::create(lito::config::ToolchainSpec {
        .cxx = PathBuf::from("clang++"_str),
        .ar  = PathBuf::from("llvm-ar"_str),
    });
    ASSERT_TRUE(created.is_ok());
    auto       toolchain        = rstd::move(created).unwrap();
    const auto contains_ordered = [](const Vec<String>& args, const Vec<String>& values) {
        auto index = usize {};
        for (const auto& arg : args) {
            if (index < values.len() && arg == values[index].as_str()) ++index;
        }
        return index == values.len();
    };
    auto flags = options("-fmacro-prefix-map=/old=/one"_str,
                         "-fdebug-prefix-map=/old=/two"_str,
                         "-ffile-prefix-map=/old=/three"_str,
                         "-ffunction-sections"_str,
                         "-fveclib=libmvec"_str,
                         "-falign-loops=32"_str,
                         "-fdata-sections"_str,
                         "-fveclib=none"_str,
                         "-fstack-protector-strong"_str,
                         "-fcf-protection=full"_str,
                         "-ffast-math"_str,
                         "-ffp-contract=off"_str,
                         "-fno-builtin"_str,
                         "-mavx2"_str,
                         "-mno-avx"_str,
                         "-fsanitize=address"_str,
                         "-fno-sanitize=address"_str,
                         "-Werror=unused"_str,
                         "-Wno-deprecated"_str,
                         "-Wno-error=unused"_str,
                         "-Werror=unused"_str);
    auto layer = toolchain.argument_parser().parse_c(flags, "CFLAGS"_str);
    ASSERT_TRUE(layer.is_ok());
    auto applied = c::apply_c_option_layer(c::make_c_options({}, manifest::CStandard::C17),
                                           rstd::move(layer).unwrap());
    ASSERT_TRUE(applied.is_ok());
    auto c_context = cpp::CompileContext {
        .language =
            cpp::LanguageCompileContext::C(rstd::move(applied).unwrap(), c::CPublicRequirements {}),
    };
    auto       cpp_context = context_with(as<Clone>(flags).clone());
    const auto check       = [&](const cpp::CompileContext& context, usize default_warnings) {
        auto builtin = toolchain.builtin_context(context);
        ASSERT_TRUE(builtin.is_ok());
        EXPECT_EQ(builtin->ignored_options, default_warnings + usize(9));
        EXPECT_TRUE(contains_ordered(
            builtin->query_command,
            options("-fmacro-prefix-map=/old=/one"_str, "-ffile-prefix-map=/old=/three"_str)));
        EXPECT_FALSE(
            contains_ordered(builtin->query_command, options("-fdebug-prefix-map=/old=/two"_str)));
        EXPECT_TRUE(contains_ordered(builtin->query_command,
                                     options("-fstack-protector-strong"_str,
                                             "-fcf-protection=full"_str,
                                             "-ffast-math"_str,
                                             "-ffp-contract=off"_str,
                                             "-fno-builtin"_str,
                                             "-mavx2"_str,
                                             "-mno-avx"_str,
                                             "-fsanitize=address"_str,
                                             "-fno-sanitize=address"_str,
                                             "-Wno-deprecated"_str)));
        EXPECT_FALSE(contains_ordered(builtin->query_command, options("-ffunction-sections"_str)));
        EXPECT_FALSE(contains_ordered(builtin->query_command, options("-fveclib=libmvec"_str)));
        EXPECT_FALSE(contains_ordered(builtin->query_command, options("-falign-loops=32"_str)));
        EXPECT_FALSE(contains_ordered(builtin->query_command, options("-fveclib=none"_str)));
        EXPECT_FALSE(contains_ordered(builtin->query_command, options("-Werror=unused"_str)));
    };
    check(c_context, usize(4));
    check(cpp_context, usize(6));
    auto prepared = cpp::PreparedUnit {
        .unit =
            cpp::UnitSpec {
                .source  = PathBuf::from("flags.cpp"_str),
                .object  = rstd::env::temp_dir().join(PathBuf::from("flags.o"_str).as_path()),
                .context = rstd::addressof(cpp_context),
            },
        .working_directory = rstd::env::temp_dir(),
    };
    auto invocation = toolchain.prepare_compile(prepared, cpp::ScanResult {}, {});
    ASSERT_TRUE(invocation.is_ok());
    EXPECT_TRUE(contains_ordered(invocation->arguments, flags));
    EXPECT_FALSE(invocation->supports_shared_cache);
    auto base             = context_with(options());
    prepared.unit.context = rstd::addressof(base);
    auto original         = toolchain.prepare_compile(prepared, cpp::ScanResult {}, {});
    ASSERT_TRUE(original.is_ok());
    auto sections         = context_with(options("-ffunction-sections"_str, "-fdata-sections"_str));
    prepared.unit.context = rstd::addressof(sections);
    auto configured       = toolchain.prepare_compile(prepared, cpp::ScanResult {}, {});
    ASSERT_TRUE(configured.is_ok());
    EXPECT_EQ(original->supports_shared_cache, configured->supports_shared_cache);
    auto mapped           = context_with(options("-fdebug-prefix-map=/old=/new"_str));
    prepared.unit.context = rstd::addressof(mapped);
    auto remapped         = toolchain.prepare_compile(prepared, cpp::ScanResult {}, {});
    ASSERT_TRUE(remapped.is_ok());
    EXPECT_FALSE(remapped->supports_shared_cache);
    auto package = context_with(options());
    package.language.as_Cpp().options.common.append_prefix_map(compiler::PathPrefixMap {
        .kind            = compiler::PrefixMapKind::Macro,
        .from            = "/work/app/"_Str,
        .to              = "/local/app/"_Str,
        .package_default = true,
    });
    prepared.unit.context = rstd::addressof(package);
    auto automatic        = toolchain.prepare_compile(prepared, cpp::ScanResult {}, {});
    ASSERT_TRUE(automatic.is_ok());
    EXPECT_EQ(original->supports_shared_cache, automatic->supports_shared_cache);
    EXPECT_NE(original->shared_cache_identity().as_str(),
              automatic->shared_cache_identity().as_str());
    EXPECT_NE(original->shared_cache_identity().as_str(),
              configured->shared_cache_identity().as_str());
}
