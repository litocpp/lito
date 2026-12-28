#include <rstd/test/gtest.hpp>

import rstd;
import rstd.test;
import lito.test.cpp;
import lito.core;
import lito.cpp;
import lito.frontend.preprocessor;
import lito.frontend.result;
import lito.toolchain;

using namespace rstd::prelude;
using namespace rstd::literals;
using namespace lito;
using namespace lito::toolchain;
using namespace lito_test;

TEST(ClangPreprocessor, PreservesBuiltinAndEnvironmentIdentityBytes) {
    if (! rstd::fs::exists(PathBuf::from("/bin/sh"_str).as_path()).unwrap_or(false)) {
        GTEST_SKIP() << "Requires /bin/sh";
    }
    auto directory = rstd::fs::TempDir::make("lito-hash-probe"_str);
    ASSERT_TRUE(directory.is_ok());
    auto environment =
        lito::system::ResolvedProcessEnvironment::resolve(lito::system::ProcessEnvironmentSpec {});
    ASSERT_TRUE(environment.is_ok());
    auto command  = strings("/bin/sh"_str,
                            "-c"_str,
                            R"sh(
case " $* " in
  *" -dM "*) printf '#define FIXTURE_VALUE 7\n#define EMPTY\n' ;;
  *" -v "*) printf '#include <...> search starts here:\nEnd of search list.\n' >&2 ;;
  *) while IFS= read -r line; do
       case "$line" in
         LITO_BUILTIN_DATE*) printf 'LITO_BUILTIN_DATE "Sep 11 2026"\nLITO_BUILTIN_TIME "00:00:00"\n' ;;
         LITO_BUILTIN_QUERY_*) printf '%s 0\n' "${line%% *}" ;;
       esac
     done ;;
esac
)sh"_str,
                            "fixture"_str);
    auto semantic = BuiltinSemanticContext {};
    auto builtin  = query_clang_builtin_environment_snapshot(command,
                                                             "fixture-key"_str,
                                                             semantic,
                                                             PreprocessorLanguage::C,
                                                             directory->path(),
                                                             *environment);
    ASSERT_TRUE(builtin.is_ok()) << (builtin.is_err()
                                         ? rstd::format("{}", builtin.unwrap_err()).as_str()
                                         : ""_str);
    EXPECT_EQ((*builtin)->identity.as_str(), "52a75aa7b7e79368"_str);
    EXPECT_EQ((*builtin)->clang_macro_count, usize(2));
    auto queried = query_preprocessor_environment(
        command,
        PreprocessorEnvironmentKey::make(
            "fixture-context"_str, directory->path(), PreprocessorLanguage::C),
        rstd::move(*builtin),
        rstd::move(semantic),
        PreprocessorLanguage::C,
        Vec<PreprocessorMacroDirective>::make(),
        *environment);
    ASSERT_TRUE(queried.is_ok()) << (queried.is_err()
                                         ? rstd::format("{}", queried.unwrap_err()).as_str()
                                         : ""_str);
    EXPECT_EQ(queried->identity.as_str(), "fe637b187f13a4fa"_str);
}

TEST(ClangPreprocessor, ResolvesFrameworkHeaderSearchEntries) {
    auto directory = rstd::fs::TempDir::make("lito-framework-include-test"_str);
    ASSERT_TRUE(directory.is_ok());
    auto root       = PathBuf::from(directory->path());
    auto headers    = root.join(PathBuf::from("Frameworks/Foo.framework/Headers"_str).as_path());
    auto header     = headers.join(PathBuf::from("Foo.h"_str).as_path());
    auto search_dir = root.join(PathBuf::from("Frameworks"_str).as_path());
    ASSERT_TRUE(rstd::fs::create_dir_all(headers.as_path()).is_ok());
    ASSERT_TRUE(rstd::fs::write(header.as_path(), "#pragma once\n"_str.as_bytes()).is_ok());

    auto include_search = Vec<IncludeSearchEntry>::make();
    include_search.push(IncludeSearchEntry {
        .directory = search_dir.clone(),
        .system    = true,
        .framework = true,
    });
    auto environment = PreprocessorEnvironment {
        .key = PreprocessorEnvironmentKey::make("framework-test"_str, root.as_path()),
        .builtin_environment = rstd::sync::Arc<ClangBuiltinEnvironmentSnapshot>::make(
            ClangBuiltinEnvironmentSnapshot {}),
        .native_definitions  = Vec<lito::frontend::preprocessor::SharedMacroDefinition>::make(),
        .command_line_macros = Vec<lito::frontend::preprocessor::PredefinedMacroOperation>::make(),
        .semantic_context    = BuiltinSemanticContext {},
        .include_search      = rstd::move(include_search),
        .query_command       = Vec<String>::make(),
        .identity            = String::make(),
        .date                = String::make(),
        .time                = String::make(),
    };
    auto resolver = ClangIncludeResolver(environment);
    auto result   = resolver.resolve(lito::frontend::preprocessor::IncludeRequest {
        .name           = "Foo/Foo.h"_Str,
        .kind           = lito::frontend::preprocessor::IncludeKind::Angled,
        .including_path = root.join(PathBuf::from("main.cpp"_str).as_path()),
    });
    ASSERT_TRUE(result.is_ok());
    ASSERT_TRUE(result->is_some());
    auto canonical = rstd::fs::canonicalize(header.as_path());
    ASSERT_TRUE(canonical.is_ok());
    EXPECT_EQ(result->as_ref()->path.as_path(), canonical->as_path());
    EXPECT_EQ(result->as_ref()->search_index, usize(1));
    EXPECT_TRUE(result->as_ref()->system);
}

auto framework_environment(ref<rstd::path::Path> root) -> PreprocessorEnvironment {
    return PreprocessorEnvironment {
        .key                 = PreprocessorEnvironmentKey::make("subframework-test"_str, root),
        .builtin_environment = rstd::sync::Arc<ClangBuiltinEnvironmentSnapshot>::make(
            ClangBuiltinEnvironmentSnapshot {}),
    };
}

auto write_test_header(ref<rstd::path::Path> path) -> bool {
    auto parent = path.parent();
    return parent.is_some() && rstd::fs::create_dir_all(*parent).is_ok() &&
           rstd::fs::write(path, "#pragma once\n"_str.as_bytes()).is_ok();
}

TEST(ClangToolchain, PreservesIncludeDirectoryKindsForCAndCpp) {
    auto parser = make_clang_cpp_argument_parser();
    ASSERT_TRUE(parser.is_ok());
    auto arguments = strings("-iquoteprivate"_str, "-idirafter"_str, "fallback"_str);
    auto cpp_layer = parser->parse(arguments, "CXXFLAGS"_str);
    auto c_layer   = parser->parse_c(arguments, "CFLAGS"_str);
    ASSERT_TRUE(cpp_layer.is_ok() && c_layer.is_ok());
    ASSERT_EQ(cpp_layer->occurrences.len(), usize(2));
    ASSERT_EQ(c_layer->occurrences.len(), usize(2));
    for (usize index {}; index < usize(2); ++index) {
        auto projected = cpp::project_cpp_compiler_argument_to_c(cpp_layer->occurrences[index]);
        ASSERT_TRUE(projected.is_some() && projected->argument.is_IncludeDirectory());
        const auto& direct = c_layer->occurrences[index].argument;
        ASSERT_TRUE(direct.is_IncludeDirectory());
        const auto& directory = direct.as_IncludeDirectory().directory;
        EXPECT_EQ(directory.kind,
                  index == usize {} ? compiler::IncludeDirectoryKind::Quote
                                    : compiler::IncludeDirectoryKind::After);
        EXPECT_EQ(directory.kind, projected->argument.as_IncludeDirectory().directory.kind);
        EXPECT_EQ(directory.path.as_path(),
                  projected->argument.as_IncludeDirectory().directory.path.as_path());
    }
    auto cpp_options_with = [&](ref<str> flag) {
        return cpp_options("c++20"_str,
                           manifest::Optimization::None,
                           manifest::DebugInfo::None,
                           strings(flag, "include"_str));
    };
    auto cpp_quote = cpp_options_with("-iquote"_str);
    auto cpp_user  = cpp_options_with("-I"_str);
    EXPECT_NE(cpp::cpp_scan_identity(cpp_quote).as_str(),
              cpp::cpp_scan_identity(cpp_user).as_str());
    EXPECT_NE(cpp::cpp_compile_identity(cpp_quote).as_str(),
              cpp::cpp_compile_identity(cpp_user).as_str());
    auto c_options_with = [&](ref<str> flag) {
        auto layer = parser->parse_c(strings(flag, "include"_str), "CFLAGS"_str);
        return c::apply_c_option_layer(
            c::make_c_options(compiler::CommonCompileOptions {}, manifest::CStandard::C17),
            rstd::move(layer).unwrap());
    };
    auto after  = c_options_with("-idirafter"_str);
    auto system = c_options_with("-isystem"_str);
    ASSERT_TRUE(after.is_ok() && system.is_ok());
    EXPECT_NE(c::c_scan_identity(*after).as_str(), c::c_scan_identity(*system).as_str());
    EXPECT_NE(c::c_compile_identity(*after).as_str(), c::c_compile_identity(*system).as_str());
    EXPECT_TRUE(parser->parse_c(strings("-iquote"_str), "CFLAGS"_str).is_err());
    EXPECT_TRUE(parser->parse(strings("-idirafter"_str), "CXXFLAGS"_str).is_err());
}

TEST(ClangPreprocessor, SearchesQuoteUserAndAfterDirectories) {
    namespace pp   = lito::frontend::preprocessor;
    auto directory = rstd::fs::TempDir::make("lito-include-search"_str);
    ASSERT_TRUE(directory.is_ok());
    auto       root = PathBuf::from(directory->path());
    const auto path = [&](ref<str> name) {
        return root.join(PathBuf::from(name).as_path());
    };
    ASSERT_TRUE(write_test_header(path("quoted/choice.h"_str).as_path()));
    ASSERT_TRUE(write_test_header(path("user/choice.h"_str).as_path()));
    ASSERT_TRUE(write_test_header(path("system/fallback.h"_str).as_path()));
    ASSERT_TRUE(write_test_header(path("after/fallback.h"_str).as_path()));
    ASSERT_TRUE(write_test_header(path("after/last.h"_str).as_path()));

    auto created = ClangToolchain::create(lito::config::ToolchainSpec {
        .cxx = PathBuf::from("clang++"_str),
        .ar  = PathBuf::from("llvm-ar"_str),
    });
    ASSERT_TRUE(created.is_ok());
    auto& toolchain              = *created;
    auto  options                = cpp_options("c++20"_str,
                                               manifest::Optimization::None,
                                               manifest::DebugInfo::None,
                                               strings("-idirafterafter"_str,
                                                       "-Iuser"_str,
                                                       "-iquote"_str,
                                                       "quoted"_str,
                                                       "-isystem"_str,
                                                       "system"_str,
                                                       "-nostdinc++"_str));
    options.abi.standard_library = toolchain.compile_target().standard_library;
    ASSERT_TRUE(options.vendor.is_empty());
    auto library = toolchain.resolve_standard_library(options, toolchain.target_info(), {});
    ASSERT_TRUE(library.is_ok()) << (library.is_err()
                                         ? rstd::format("{}", library.unwrap_err()).as_str()
                                         : ""_str);
    auto context = cpp::CompileContext {
        .language = cpp::LanguageCompileContext::Cpp(
            cpp::BmiRequest {}, rstd::move(options), cpp::CppPublicRequirements {}),
    };
    cpp::refresh_compile_context_identity(context);
    auto scan = toolchain.prepare_scan_input(
        context, cpp::PackageCompileMetadata {}, cpp::CppSourceDialect::Cpp, directory->path());
    ASSERT_TRUE(scan.is_ok()) << (scan.is_err() ? rstd::format("{}", scan.unwrap_err()).as_str()
                                                : ""_str);
    EXPECT_TRUE(has_argument(scan->environment->query_command, "-nostdinc++"_str));
    auto projection = toolchain.build_tool_preprocessor_projection(
        context, cpp::PackageCompileMetadata {}, directory->path());
    ASSERT_TRUE(projection.is_ok());
    EXPECT_TRUE(has_argument(projection->quote_include_directories, "quoted"_str));
    EXPECT_TRUE(has_argument(projection->after_include_directories, "after"_str));
    EXPECT_FALSE(has_argument(projection->user_include_directories, "quoted"_str));

    auto resolver = ClangIncludeResolver(*scan->environment);
    auto lookup   = [&](pp::IncludeKind kind, ref<str> name, ref<str> expected, bool system) {
        auto result = resolver.resolve(pp::IncludeRequest {
            .name           = String::make(name),
            .kind           = kind,
            .including_path = path("main.cpp"_str),
        });
        ASSERT_TRUE(result.is_ok() && result->is_some());
        EXPECT_EQ((*result)->path.as_path(),
                  rstd::fs::canonicalize(path(expected).as_path())->as_path());
        EXPECT_EQ((*result)->system, system);
    };
    lookup(pp::IncludeKind::Quoted, "choice.h"_str, "quoted/choice.h"_str, false);
    lookup(pp::IncludeKind::Angled, "choice.h"_str, "user/choice.h"_str, false);
    lookup(pp::IncludeKind::Angled, "fallback.h"_str, "system/fallback.h"_str, true);
    lookup(pp::IncludeKind::Angled, "last.h"_str, "after/last.h"_str, true);
    auto dependencies = resolver.take_dependencies();
    ASSERT_EQ(dependencies.len(), usize(4));
    ASSERT_TRUE(write_test_header(path("quoted/last.h"_str).as_path()));
    auto valid = frontend::validate(dependencies[usize(3)]);
    ASSERT_TRUE(valid.is_ok() && *valid);
    ASSERT_TRUE(write_test_header(path("user/last.h"_str).as_path()));
    valid = frontend::validate(dependencies[usize(3)]);
    ASSERT_TRUE(valid.is_ok());
    EXPECT_FALSE(*valid);
}

TEST(ClangPreprocessor, SubframeworkSearchOrderAndCacheInvalidation) {
    namespace pp   = lito::frontend::preprocessor;
    auto directory = rstd::fs::TempDir::make("lito-subframework-test"_str);
    ASSERT_TRUE(directory.is_ok());
    auto root   = PathBuf::from(directory->path());
    auto normal = root.join(PathBuf::from("include/AE/AE.h"_str).as_path());
    auto near   = root.join(
        PathBuf::from("Near.framework/Frameworks/AE.framework/Headers/AE.h"_str).as_path());
    auto far = root.join(
        PathBuf::from("Far.framework/Frameworks/AE.framework/PrivateHeaders/AE.h"_str).as_path());
    ASSERT_TRUE(write_test_header(far.as_path()));
    auto environment = framework_environment(root.as_path());
    environment.include_search.push(IncludeSearchEntry {
        .directory = root.join(PathBuf::from("include"_str).as_path()),
        .system    = false,
    });
    auto request = pp::IncludeRequest {
        .name                  = "AE/AE.h"_Str,
        .kind                  = pp::IncludeKind::Angled,
        .including_path        = root.join(PathBuf::from("helper.h"_str).as_path()),
        .previous_search_index = Some(usize(1)),
    };
    request.contexts.push(pp::IncludeContext { .path = request.including_path.clone() });
    request.contexts.push(pp::IncludeContext {
        .path = root.join(PathBuf::from("Near.framework/Versions/A/Headers/Near.h"_str).as_path()),
    });
    request.contexts.push(pp::IncludeContext {
        .path   = root.join(PathBuf::from("Far.framework/Headers/Far.h"_str).as_path()),
        .system = true,
    });
    auto resolver = ClangIncludeResolver(environment);
    auto result   = resolver.resolve(request);
    ASSERT_TRUE(result.is_ok() && result->is_some());
    EXPECT_EQ((*result)->path.as_path(), rstd::fs::canonicalize(far.as_path())->as_path());
    EXPECT_TRUE((*result)->system);
    EXPECT_EQ((*result)->search_index, usize {});
    auto dependencies = resolver.take_dependencies();
    ASSERT_EQ(dependencies.len(), usize(1));
    auto valid = frontend::validate(dependencies[usize {}]);
    ASSERT_TRUE(valid.is_ok() && *valid);
    ASSERT_TRUE(write_test_header(near.as_path()));
    valid = frontend::validate(dependencies[usize {}]);
    ASSERT_TRUE(valid.is_ok());
    EXPECT_FALSE(*valid);
    result = resolver.resolve(request);
    ASSERT_TRUE(result.is_ok() && result->is_some());
    EXPECT_EQ((*result)->path.as_path(), rstd::fs::canonicalize(near.as_path())->as_path());
    EXPECT_FALSE((*result)->system);
    ASSERT_TRUE(write_test_header(normal.as_path()));
    result = resolver.resolve(request);
    ASSERT_TRUE(result.is_ok() && result->is_some());
    EXPECT_EQ((*result)->path.as_path(), rstd::fs::canonicalize(normal.as_path())->as_path());
    EXPECT_EQ((*result)->search_index, usize(1));
    request.kind = pp::IncludeKind::NextAngled;
    result       = resolver.resolve(request);
    ASSERT_TRUE(result.is_ok() && result->is_some());
    EXPECT_EQ((*result)->path.as_path(), rstd::fs::canonicalize(near.as_path())->as_path());
}

TEST(ClangPreprocessor, FrameworkPrivateHeadersAndExactBoundary) {
    namespace pp   = lito::frontend::preprocessor;
    auto directory = rstd::fs::TempDir::make("lito-framework-private-test"_str);
    ASSERT_TRUE(directory.is_ok());
    auto root = PathBuf::from(directory->path());
    auto private_header =
        root.join(PathBuf::from("Foo.framework/PrivateHeaders/Foo.h"_str).as_path());
    auto public_header = root.join(PathBuf::from("Foo.framework/Headers/Foo.h"_str).as_path());
    ASSERT_TRUE(write_test_header(private_header.as_path()));
    auto environment = framework_environment(root.as_path());
    environment.include_search.push(IncludeSearchEntry {
        .directory = root.clone(),
        .system    = true,
        .framework = true,
    });
    auto resolver = ClangIncludeResolver(environment);
    auto request  = pp::IncludeRequest {
        .name           = "Foo/Foo.h"_Str,
        .kind           = pp::IncludeKind::Angled,
        .including_path = root.join(PathBuf::from("main.cpp"_str).as_path()),
    };
    auto result = resolver.resolve(request);
    ASSERT_TRUE(result.is_ok() && result->is_some());
    EXPECT_EQ((*result)->path.as_path(),
              rstd::fs::canonicalize(private_header.as_path())->as_path());
    auto dependencies = resolver.take_dependencies();
    ASSERT_TRUE(write_test_header(public_header.as_path()));
    auto valid = frontend::validate(dependencies[usize {}]);
    ASSERT_TRUE(valid.is_ok());
    EXPECT_FALSE(*valid);
    result = resolver.resolve(request);
    ASSERT_TRUE(result.is_ok() && result->is_some());
    EXPECT_EQ((*result)->path.as_path(),
              rstd::fs::canonicalize(public_header.as_path())->as_path());
    environment.include_search.clear();
    auto child = root.join(
        PathBuf::from("Parent.framework/Frameworks/Child.framework/Headers/Child.h"_str).as_path());
    ASSERT_TRUE(write_test_header(child.as_path()));
    request.name = "Child/Child.h"_Str;
    request.including_path =
        root.join(PathBuf::from("Parent.framework/Versions/A/Headers/Parent.h"_str).as_path());
    result = resolver.resolve(request);
    ASSERT_TRUE(result.is_ok() && result->is_some());
    EXPECT_EQ((*result)->path.as_path(), rstd::fs::canonicalize(child.as_path())->as_path());
    request.including_path =
        root.join(PathBuf::from("Parent.framework.extra/Headers/Parent.h"_str).as_path());
    result = resolver.resolve(request);
    ASSERT_TRUE(result.is_ok());
    EXPECT_TRUE(result->is_none());
    request.including_path =
        root.join(PathBuf::from("Parent.framework/Headers/Parent.h"_str).as_path());
    request.name = "Child.h"_Str;
    result       = resolver.resolve(request);
    ASSERT_TRUE(result.is_ok());
    EXPECT_TRUE(result->is_none());
}

TEST(ClangPreprocessor, SupportsTargetBuiltinSourceForms) {
    const auto arch                = __is_target_arch(x86_64);
    const auto vendor              = __is_target_vendor(unknown);
    const auto os                  = __is_target_os(linux);
    const auto environment         = __is_target_environment(gnu);
    const auto variant_os          = __is_target_variant_os(macos);
    const auto variant_environment = __is_target_variant_environment(macabi);
    EXPECT_TRUE(arch == 0 || arch == 1);
    EXPECT_TRUE(vendor == 0 || vendor == 1);
    EXPECT_TRUE(os == 0 || os == 1);
    EXPECT_TRUE(environment == 0 || environment == 1);
    EXPECT_TRUE(variant_os == 0 || variant_os == 1);
    EXPECT_TRUE(variant_environment == 0 || variant_environment == 1);
    EXPECT_EQ(__is_target_vendor(APPLE), __is_target_vendor(apple));
}

TEST(ToolchainStandardLibrary, ResolvesAutomaticSelectionFromEffectiveTarget) {
    const auto resolve = [](ref<str> triple) {
        auto target = lito::system::parse_target_info(triple).unwrap();
        return resolve_standard_library_selection(lito::config::StandardLibrarySelection::Auto,
                                                  target);
    };
    auto linux = resolve("x86_64-unknown-linux-gnu"_str);
    ASSERT_TRUE(linux.is_ok());
    EXPECT_EQ(*linux, lito::config::StandardLibrary::Libstdcxx);
    auto android = resolve("aarch64-unknown-linux-android"_str);
    ASSERT_TRUE(android.is_ok());
    EXPECT_EQ(*android, lito::config::StandardLibrary::Libcxx);
    auto macos = resolve("aarch64-apple-darwin"_str);
    ASSERT_TRUE(macos.is_ok());
    EXPECT_EQ(*macos, lito::config::StandardLibrary::Libcxx);
    auto windows = resolve("x86_64-pc-windows-msvc"_str);
    ASSERT_TRUE(windows.is_ok());
    EXPECT_EQ(*windows, lito::config::StandardLibrary::Msvc);

    auto explicit_target = lito::system::parse_target_info("wasm32-unknown-unknown"_str).unwrap();
    auto explicit_selection = resolve_standard_library_selection(
        lito::config::StandardLibrarySelection::Libcxx, explicit_target);
    ASSERT_TRUE(explicit_selection.is_ok());
    EXPECT_EQ(*explicit_selection, lito::config::StandardLibrary::Libcxx);
}

TEST(ToolchainTarget, UsesClangCanonicalArchitectureNamesWithUnknownFallback) {
    using lito::system::Architecture;
    EXPECT_EQ(lito::system::parse_architecture("x86_64"_str), Architecture::X86_64);
    EXPECT_EQ(lito::system::parse_architecture("i386"_str), Architecture::X86);
    EXPECT_EQ(lito::system::parse_architecture("s390x"_str), Architecture::Systemz);
    EXPECT_EQ(lito::system::parse_architecture("amd64"_str), Architecture::Unknown);
    EXPECT_EQ(lito::system::parse_target_architecture("amd64"_str), Architecture::X86_64);
    EXPECT_EQ(lito::system::parse_target_architecture("arm64"_str), Architecture::Aarch64);

    auto unknown = lito::system::parse_target_info("future64-unknown-linux-gnu"_str);
    ASSERT_TRUE(unknown.is_ok());
    EXPECT_EQ(unknown->architecture, Architecture::Unknown);
    auto encoded = lito::system::encode_target_candidate(
        "linux"_str, Architecture::Unknown, None(), Some("gnu"_str));
    EXPECT_TRUE(encoded.is_err());
}

TEST(ToolchainTarget, PreservesCanonicalComponentsAndValidatesStandardLibrary) {
    auto info   = lito::system::parse_target_info("x86_64-pc-windows-msvc"_str).unwrap();
    auto target = resolve_compile_target(
        rstd::move(info), lito::config::StandardLibrary::Msvc, CompileTargetSource::Config);
    ASSERT_TRUE(target.is_ok());
    EXPECT_EQ(target->info.triple.as_str(), "x86_64-pc-windows-msvc"_str);
    EXPECT_EQ(target->info.vendor.as_str(), "pc"_str);
    EXPECT_EQ(target->info.operating_system.as_str(), "windows"_str);
    ASSERT_TRUE(target->info.environment.is_some());
    EXPECT_EQ(target->info.environment->as_str(), "msvc"_str);
    EXPECT_EQ(target->standard_library, lito::config::StandardLibrary::Msvc);
    EXPECT_EQ(target->source, CompileTargetSource::Config);

    auto linux   = lito::system::parse_target_info("x86_64-unknown-linux-gnu"_str).unwrap();
    auto invalid = resolve_compile_target(
        rstd::move(linux), lito::config::StandardLibrary::Msvc, CompileTargetSource::Config);
    ASSERT_TRUE(invalid.is_err());
    auto error = invalid.unwrap_err();
    ASSERT_TRUE(error.is_Message());
    EXPECT_TRUE(error.as_Message().message.as_str().contains("requires an MSVC"_str));
}

TEST(ClangToolchain, SelectsLldFrontendFromCompileTarget) {
    struct TargetCase {
        ref<str> triple;
        ref<str> executable;
    };
    constexpr TargetCase cases[] = {
        { "x86_64-windows-msvc"_str, "lld-link"_str },
        { "aarch64-windows-msvc"_str, "lld-link"_str },
        { "x86_64-windows-gnu"_str, "ld.lld"_str },
        { "x86_64-linux-gnu"_str, "ld.lld"_str },
        { "aarch64-linux-gnu"_str, "ld.lld"_str },
        { "aarch64-linux-android"_str, "ld.lld"_str },
        { "x86_64-unknown-freebsd"_str, "ld.lld"_str },
        { "aarch64-apple-darwin"_str, "ld64.lld"_str },
        { "wasm32-unknown-unknown"_str, "wasm-ld"_str },
    };
    for (const auto& item : cases) {
        auto target = lito::system::parse_target_info(item.triple).unwrap();
        EXPECT_EQ(lld_executable_name(target), item.executable);
    }
}

TEST(ClangToolchain, ParsesAndValidatesSupportedTargets) {
    auto targets = ClangSupportedTargets::parse(
        "Registered Targets:\n  aarch64 - AArch64\n  x86-64 - X86-64\n"_str);
    ASSERT_TRUE(targets.is_ok());
    auto x86  = lito::system::require_architecture("x86_64"_str).unwrap();
    auto arm  = lito::system::require_architecture("aarch64"_str).unwrap();
    auto wasm = lito::system::require_architecture("wasm32"_str).unwrap();
    EXPECT_TRUE(targets->validate(x86, "x86_64-linux-gnu"_str).is_ok());
    EXPECT_TRUE(targets->validate(arm, "aarch64-linux-gnu"_str).is_ok());
    EXPECT_TRUE(targets->validate(wasm, "wasm32-unknown-unknown"_str).is_err());
}

TEST(ClangToolchain, QueriesAndCanonicalizesDefaultAndConfiguredTargets) {
#if RSTD_OS_UNIX
    auto directory = rstd::fs::TempDir::make("lito-clang-target-probe-test"_str);
    ASSERT_TRUE(directory.is_ok());
    auto root          = PathBuf::from(directory->path());
    auto resource      = root.join(PathBuf::from("resource"_str).as_path());
    auto log           = root.join(PathBuf::from("compiler.log"_str).as_path());
    auto compiler      = root.join(PathBuf::from("clang"_str).as_path());
    auto archiver      = root.join(PathBuf::from("llvm-ar"_str).as_path());
    auto linker        = root.join(PathBuf::from("custom-linker"_str).as_path());
    auto log_text      = log.as_path().to_str().unwrap();
    auto resource_text = resource.as_path().to_str().unwrap();
    ASSERT_TRUE(rstd::fs::create_dir_all(resource.as_path()).is_ok());
    auto compiler_script =
        rstd::format("#!/bin/sh\n"
                     "printf '%s\\n' \"$*\" >> '{}'\n"
                     "case \"$1\" in\n"
                     "  --version) printf '%s\\n' 'clang version 22.1.8' ;;\n"
                     "  --print-targets) printf '%s\\n' 'Registered Targets:' '  x86-64 - X86' ;;\n"
                     "  -print-target-triple) printf '%s\\n' 'x86_64-unknown-linux-gnu' ;;\n"
                     "  --target=x86_64-unknown-windows) printf '%s\\n' "
                     "'x86_64-unknown-windows-msvc' ;;\n"
                     "  -print-resource-dir) printf '%s\\n' '{}' ;;\n"
                     "  --help) printf '%s\\n' '-fmodule-output' '-fmodule-file' "
                     "'-fmodules-reduced-bmi' '--precompile ' '--precompile-reduced-bmi' "
                     "'-fmodules-embed-all-files' ;;\n"
                     "  *) exit 91 ;;\n"
                     "esac\n",
                     log_text,
                     resource_text);
    auto write_script = [](ref<rstd::path::Path> path, ref<str> contents) {
        if (rstd::fs::write(path, contents.as_bytes()).is_err()) return false;
        return rstd::fs::set_permissions(path, rstd::fs::Permissions::from_mode(u32(0755))).is_ok();
    };
    ASSERT_TRUE(write_script(compiler.as_path(), compiler_script.as_str()));
    ASSERT_TRUE(
        write_script(archiver.as_path(), "#!/bin/sh\nprintf '%s\\n' 'LLVM version 22.1.8'\n"_str));
    ASSERT_TRUE(write_script(linker.as_path(), "#!/bin/sh\nprintf '%s\\n' 'LLD 22.1.8'\n"_str));

    auto environment =
        lito::system::ResolvedProcessEnvironment::resolve(lito::system::ProcessEnvironmentSpec {});
    ASSERT_TRUE(environment.is_ok());
    auto architecture       = lito::system::require_architecture("x86_64"_str).unwrap();
    auto explicit_toolchain = ClangToolchain::create(
        lito::config::ToolchainSpec {
            .cc     = compiler.clone(),
            .cxx    = compiler.clone(),
            .ld     = linker.clone(),
            .ar     = archiver.clone(),
            .target = lito::config::ToolchainTargetSelection::Config(
                "windows"_Str, rstd::move(architecture), None(), None()),
        },
        lito::config::StandardLibrarySelection::Msvc,
        *environment);
    ASSERT_TRUE(explicit_toolchain.is_ok());
    EXPECT_EQ(explicit_toolchain->target(), "x86_64-unknown-windows-msvc"_str);
    EXPECT_EQ(explicit_toolchain->ld_path(), linker.as_path());
    auto explicit_log = rstd::fs::read_to_string(log.as_path());
    ASSERT_TRUE(explicit_log.is_ok());
    EXPECT_TRUE(explicit_log->as_str().contains("--print-targets"_str));
    auto explicit_supported = explicit_log->as_str().split_once("--print-targets"_str);
    ASSERT_TRUE(explicit_supported.is_some());
    EXPECT_FALSE(explicit_supported->get<1>().contains("--print-targets"_str));
    EXPECT_TRUE(explicit_log->as_str().contains(
        "--target=x86_64-unknown-windows -print-target-triple"_str));

    ASSERT_TRUE(rstd::fs::write(log.as_path(), ""_str.as_bytes()).is_ok());
    auto compiler_default = ClangToolchain::create(
        lito::config::ToolchainSpec {
            .cc  = compiler.clone(),
            .cxx = compiler.clone(),
            .ld  = linker.clone(),
            .ar  = archiver.clone(),
        },
        lito::config::StandardLibrarySelection::Auto,
        *environment);
    ASSERT_TRUE(compiler_default.is_ok());
    EXPECT_EQ(compiler_default->target(), "x86_64-unknown-linux-gnu"_str);
    auto default_log = rstd::fs::read_to_string(log.as_path());
    ASSERT_TRUE(default_log.is_ok());
    EXPECT_TRUE(default_log->as_str().contains("--print-targets"_str));
    EXPECT_TRUE(default_log->as_str().contains("-print-target-triple"_str));
    auto default_supported = default_log->as_str().split_once("--print-targets"_str);
    ASSERT_TRUE(default_supported.is_some());
    EXPECT_FALSE(default_supported->get<1>().contains("--print-targets"_str));
    auto default_target = default_log->as_str().split_once("-print-target-triple"_str);
    ASSERT_TRUE(default_target.is_some());
    EXPECT_FALSE(default_target->get<1>().contains("-print-target-triple"_str));
#endif
}

TEST(ClangToolchain, FindsLldBesideCompilerWithoutPath) {
    auto inherited =
        lito::system::ResolvedProcessEnvironment::resolve(lito::system::ProcessEnvironmentSpec {});
    ASSERT_TRUE(inherited.is_ok());
    auto cxx = inherited->locate_executable(PathBuf::from("clang++"_str).as_path(), "clang++"_str);
    auto cc  = inherited->locate_executable(PathBuf::from("clang"_str).as_path(), "clang"_str);
    auto ar  = inherited->locate_executable(PathBuf::from("llvm-ar"_str).as_path(), "llvm-ar"_str);
    ASSERT_TRUE(cxx.is_ok());
    ASSERT_TRUE(cc.is_ok());
    ASSERT_TRUE(ar.is_ok());
    ASSERT_TRUE(cxx->is_some());
    ASSERT_TRUE(cc->is_some());
    ASSERT_TRUE(ar->is_some());
    auto compiler = rstd::move(cxx).unwrap().unwrap();
    auto parent   = compiler.as_path().parent();
    ASSERT_TRUE(parent.is_some());
    auto probe = ClangToolchain::create(lito::config::ToolchainSpec {
        .cc  = cc->as_ref().unwrap().clone(),
        .cxx = compiler.clone(),
        .ar  = ar->as_ref().unwrap().clone(),
    });
    ASSERT_TRUE(probe.is_ok());
    auto linker_name = PathBuf::from(lld_executable_name(probe->target_info()));
    auto expected =
        inherited->locate_executable_in_directory(*parent, linker_name.as_path(), "LLD linker"_str);
    ASSERT_TRUE(expected.is_ok());
    if (expected->is_none()) return;
    auto managed = lito::config::ToolchainSpec {
        .cc        = cc->as_ref().unwrap().clone(),
        .cxx       = compiler.clone(),
        .ld        = PathBuf::from(*parent).join(PathBuf::from("other-frontend"_str).as_path()),
        .ar        = ar->as_ref().unwrap().clone(),
        .ld_origin = lito::config::ToolOrigin::ProjectLlvm,
    };
    auto selected = ClangToolchain::create(managed.clone(), *inherited);
    ASSERT_TRUE(selected.is_ok());
    EXPECT_EQ(selected->ld_path(), expected->as_ref().unwrap().as_path());
    managed.ld = PathBuf::from(*parent).join(PathBuf::from("missing-bin/ld.lld"_str).as_path());
    EXPECT_TRUE(ClangToolchain::create(rstd::move(managed), *inherited).is_err());

    auto isolated = lito::system::ResolvedProcessEnvironment::resolve(
        lito::system::ProcessEnvironmentSpec {}, None(), *parent);
    ASSERT_TRUE(isolated.is_ok());
    auto created = ClangToolchain::create(
        lito::config::ToolchainSpec {
            .cc  = rstd::move(cc).unwrap().unwrap(),
            .cxx = rstd::move(compiler),
            .ld  = PathBuf::from("lld"_str),
            .ar  = rstd::move(ar).unwrap().unwrap(),
        },
        *isolated);
    ASSERT_TRUE(created.is_ok());
    EXPECT_EQ(created->ld_path(), expected->as_ref().unwrap().as_path());
}

TEST(ClangToolchain, ProjectsLanguageSpecificScanFacts) {
    auto facts = frontend::FrontendResult {};
    facts.header_inputs.push(PathBuf::from("/tmp/c-header.h"_str));
    auto c_scan = cpp::project_frontend_analysis(
        frontend::FrontendAnalysis { .result = as<Clone>(facts).clone() },
        lito::manifest::PackageLanguage::C);
    ASSERT_TRUE(c_scan.is_ok());
    ASSERT_TRUE(c_scan->language.is_C());
    EXPECT_EQ(c_scan->language.as_C().facts.common.header_inputs.len(), usize(1));

    facts.provided = Some(frontend::ProvidedModule {
        .logical_name = "invalid.c.module"_Str,
        .is_interface = true,
    });
    auto invalid =
        cpp::project_frontend_analysis(frontend::FrontendAnalysis { .result = rstd::move(facts) },
                                       lito::manifest::PackageLanguage::C);
    ASSERT_TRUE(invalid.is_err());
    EXPECT_TRUE(invalid.unwrap_err().as_str().contains("C++ module facts"_str));
}

TEST(ClangToolchain, ProjectsTypedCCompileOptions) {
    auto created = ClangToolchain::create(lito::config::ToolchainSpec {
        .cxx = PathBuf::from("clang++"_str),
        .ar  = PathBuf::from("llvm-ar"_str),
    });
    ASSERT_TRUE(created.is_ok());
    auto toolchain = rstd::move(created).unwrap();

    auto       layer       = c::CArgumentLayer {};
    const auto push_common = [&](compiler::CommonCompilerArgument argument) {
        layer.occurrences.push(c::CCompilerArgumentOccurrence {
            .argument = c::CCompilerArgument::Common(rstd::move(argument)),
        });
    };
    push_common(compiler::CommonCompilerArgument::Threading(compiler::ThreadingModel::Posix));
    push_common(compiler::CommonCompilerArgument::PositionIndependentCode(
        compiler::PositionIndependentMode::Disabled));
    push_common(compiler::CommonCompilerArgument::Warning(compiler::CompilerWarningOption {
        .warning = compiler::CompilerWarning::Pedantic,
        .enabled = false,
    }));
    layer.occurrences.push(c::CCompilerArgumentOccurrence {
        .argument = c::CCompilerArgument::Vendor(c::CVendorOption {
            .value               = "-fno-builtin"_Str,
            .raw_tokens          = strings("-fno-builtin"_str),
            .preserve_raw_tokens = true,
        }),
    });
    auto options = c::apply_c_option_layer(
        c::make_c_options(compiler::CommonCompileOptions {}, lito::manifest::CStandard::C23),
        rstd::move(layer));
    ASSERT_TRUE(options.is_ok());
    auto context = cpp::CompileContext {
        .id = "c-context"_Str,
        .language =
            cpp::LanguageCompileContext::C(rstd::move(options).unwrap(), c::CPublicRequirements {}),
    };
    auto prepared = cpp::PreparedUnit {
        .unit =
            cpp::UnitSpec {
                .source   = PathBuf::from("/tmp/lito-c-source.c"_str),
                .object   = PathBuf::from("/tmp/lito-c-source.o"_str),
                .language = cpp::LanguageSourceUnit::C(),
                .context  = rstd::addressof(context),
            },
        .working_directory = PathBuf::from("/tmp"_str),
    };
    auto invocation =
        toolchain.prepare_compile(prepared,
                                  cpp::ScanResult {
                                      .language = cpp::LanguageScanResult::C(cpp::CScanResult {}),
                                  },
                                  Vec<cpp::ModuleArtifactDependency>::make());
    ASSERT_TRUE(invocation.is_ok());
    EXPECT_TRUE(has_argument(invocation->arguments, "-std=c23"_str));
    EXPECT_TRUE(has_argument(invocation->arguments, "-pthread"_str));
    EXPECT_EQ(has_argument(invocation->arguments, "-fno-PIC"_str),
              toolchain.target_info().family != lito::system::TargetFamily::Windows);
    EXPECT_TRUE(has_argument(invocation->arguments, "-fno-builtin"_str));
    EXPECT_TRUE(has_argument(invocation->arguments, "-Wall"_str));
    EXPECT_TRUE(has_argument(invocation->arguments, "-Wno-pedantic"_str));
    EXPECT_TRUE(has_argument(invocation->arguments, "-Wno-unknown-attributes"_str));
}

TEST(ClangToolchain, EmitsObjectiveCppLanguageForObjectiveCppUnits) {
    auto created = ClangToolchain::create(lito::config::ToolchainSpec {
        .cxx = PathBuf::from("clang++"_str),
        .ar  = PathBuf::from("llvm-ar"_str),
    });
    ASSERT_TRUE(created.is_ok());
    auto toolchain = rstd::move(created).unwrap();
    auto options   = cpp_options(
        "c++20"_str, lito::manifest::Optimization::None, lito::manifest::DebugInfo::None);
    auto context = cpp::CompileContext {
        .id       = "objective-cpp-context"_Str,
        .language = cpp::LanguageCompileContext::Cpp(
            cpp::BmiRequest {}, rstd::move(options), cpp::CppPublicRequirements {}),
    };
    auto prepared = cpp::PreparedUnit {
        .unit =
            cpp::UnitSpec {
                .source      = PathBuf::from("/tmp/lito-objective-cpp-source.mm"_str),
                .object      = PathBuf::from("/tmp/lito-objective-cpp-source.o"_str),
                .cpp_dialect = cpp::CppSourceDialect::ObjectiveCpp,
                .context     = rstd::addressof(context),
            },
        .working_directory = PathBuf::from("/tmp"_str),
    };
    auto invocation = toolchain.prepare_compile(
        prepared, cpp::ScanResult {}, Vec<cpp::ModuleArtifactDependency>::make());
    ASSERT_TRUE(invocation.is_ok());
    EXPECT_TRUE(has_argument(invocation->arguments, "-x"_str));
    EXPECT_TRUE(has_argument(invocation->arguments, "objective-c++"_str));
}

TEST(ClangPreprocessor, NamesObjectiveCppLanguageMode) {
    EXPECT_EQ(toolchain::preprocessor_language_name(PreprocessorLanguage::ObjectiveCpp),
              "objective-c++"_str);
}

TEST(ClangToolchain, EmitsExactResolvedModuleMapping) {
    auto created = ClangToolchain::create(lito::config::ToolchainSpec {
        .cxx = PathBuf::from("clang++"_str),
        .ar  = PathBuf::from("llvm-ar"_str),
    });
    ASSERT_TRUE(created.is_ok());
    auto toolchain = rstd::move(created).unwrap();
    EXPECT_TRUE(toolchain.capabilities().reduced_bmi);
    EXPECT_TRUE(toolchain.capabilities().one_phase_bmi);
    EXPECT_TRUE(toolchain.capabilities().exact_module_mapping);
    auto cpp = cpp_options(
        "c++20"_str, lito::manifest::Optimization::None, lito::manifest::DebugInfo::None);
    auto context = cpp::CompileContext {
        .id       = "context"_Str,
        .language = cpp::LanguageCompileContext::Cpp(
            cpp::BmiRequest {}, rstd::move(cpp), cpp::CppPublicRequirements {}),
    };
    EXPECT_TRUE(toolchain.validate(context.language.as_Cpp().options, context.language.as_Cpp().bmi)
                    .is_ok());
    auto prepared = cpp::PreparedUnit {
        .unit =
            cpp::UnitSpec {
                .source  = PathBuf::from("/tmp/lito-bmi-consumer.cpp"_str),
                .object  = PathBuf::from("/tmp/lito-bmi-consumer.o"_str),
                .context = rstd::addressof(context),
            },
        .working_directory = PathBuf::from("/tmp"_str),
    };
    auto dependencies = Vec<cpp::ModuleArtifactDependency>::make();
    dependencies.push(cpp::ModuleArtifactDependency {
        .logical_name = "sample.module"_Str,
        .artifact_key = cpp::BmiArtifactKey { .value = "artifact-key"_Str },
        .path         = PathBuf::from("/tmp/sample.module.pcm"_str),
    });
    auto invocation = toolchain.prepare_compile(prepared, cpp::ScanResult {}, dependencies);
    ASSERT_TRUE(invocation.is_ok());
    EXPECT_TRUE(has_argument(invocation->arguments,
                             rstd::format("--target={}", toolchain.target()).as_str()));
    EXPECT_EQ(has_argument(invocation->arguments, "-fPIC"_str),
              toolchain.target_info().family != lito::system::TargetFamily::Windows);
    EXPECT_TRUE(has_argument(invocation->arguments, "-fvisibility=hidden"_str));
    EXPECT_FALSE(has_prefix(invocation->arguments, "-ftype-visibility="_str));
    EXPECT_FALSE(has_argument(invocation->arguments, "-fvisibility-inlines-hidden"_str));
    EXPECT_FALSE(has_argument(invocation->arguments, "-fsized-deallocation"_str));
    EXPECT_FALSE(has_argument(invocation->arguments, "-fno-sized-deallocation"_str));
    EXPECT_TRUE(has_argument(invocation->arguments, "-Wall"_str));
    EXPECT_TRUE(has_argument(invocation->arguments, "-Wpedantic"_str));
    EXPECT_TRUE(has_argument(invocation->arguments, "-Wno-gnu-statement-expression"_str));
    EXPECT_TRUE(has_argument(invocation->arguments, "-Wno-deprecated-declarations"_str));
    EXPECT_TRUE(has_argument(invocation->arguments, "-Wno-unknown-attributes"_str));
    EXPECT_TRUE(has_argument(invocation->arguments,
                             "-fmodule-file=sample.module=/tmp/sample.module.pcm"_str));
    EXPECT_FALSE(has_prefix(invocation->arguments, "-fprebuilt-module-path="_str));

    context.language.as_Cpp().options.language.sized_deallocation =
        cpp::CppSizedDeallocation::Disabled;
    auto disabled_invocation =
        toolchain.prepare_compile(prepared, cpp::ScanResult {}, dependencies);
    ASSERT_TRUE(disabled_invocation.is_ok());
    EXPECT_TRUE(has_argument(disabled_invocation->arguments, "-fno-sized-deallocation"_str));

    context.language.as_Cpp().options.codegen.visibility.symbols =
        cpp::CppSymbolVisibility::Default;
    context.language.as_Cpp().options.codegen.visibility.types =
        Some(cpp::CppSymbolVisibility::Protected);
    context.language.as_Cpp().options.codegen.visibility.inlines_hidden = true;
    auto visibility_invocation =
        toolchain.prepare_compile(prepared, cpp::ScanResult {}, dependencies);
    ASSERT_TRUE(visibility_invocation.is_ok());
    EXPECT_TRUE(has_argument(visibility_invocation->arguments, "-fvisibility=default"_str));
    EXPECT_TRUE(has_argument(visibility_invocation->arguments, "-ftype-visibility=protected"_str));
    EXPECT_TRUE(has_argument(visibility_invocation->arguments, "-fvisibility-inlines-hidden"_str));

    context.language.as_Cpp().options.common.codegen.optimization = None();
    context.language.as_Cpp().options.common.codegen.debug_info   = None();
    context.language.as_Cpp().options.common.codegen.lto          = None();
    auto plain_invocation = toolchain.prepare_compile(prepared, cpp::ScanResult {}, dependencies);
    ASSERT_TRUE(plain_invocation.is_ok());
    EXPECT_FALSE(has_prefix(plain_invocation->arguments, "-O"_str));
    EXPECT_FALSE(has_prefix(plain_invocation->arguments, "-g"_str));
    EXPECT_FALSE(has_prefix(plain_invocation->arguments, "-flto"_str));
    EXPECT_FALSE(has_argument(plain_invocation->arguments, "-fno-lto"_str));

    context.language.as_Cpp().options.common.codegen.lto =
        Some<lito::manifest::Lto>(lito::manifest::Lto::Thin);
    auto lto_invocation = toolchain.prepare_compile(prepared, cpp::ScanResult {}, dependencies);
    ASSERT_TRUE(lto_invocation.is_ok());
    EXPECT_TRUE(has_argument(lto_invocation->arguments, "-flto=thin"_str));
    EXPECT_TRUE(has_argument(lto_invocation->arguments, "-fvisibility=default"_str));
}

TEST(ClangToolchain, ParsesStandardLibraryModuleManifest) {
    auto directory = rstd::env::temp_dir().join(
        PathBuf::from(rstd::format("lito-stdlib-manifest-{}", rstd::process::id()).as_str())
            .as_path());
    auto exists = rstd::fs::exists(directory.as_path());
    ASSERT_TRUE(exists.is_ok());
    if (*exists) {
        ASSERT_TRUE(rstd::fs::remove_dir_all(directory.as_path()).is_ok());
    }
    auto include = directory.join(PathBuf::from("include"_str).as_path());
    ASSERT_TRUE(rstd::fs::create_dir_all(include.as_path()).is_ok());
    auto source = directory.join(PathBuf::from("std.cppm"_str).as_path());
    ASSERT_TRUE(rstd::fs::write(source.as_path(), "export module std;\n"_str.as_bytes()).is_ok());
    auto manifest = directory.join(PathBuf::from("libc++.modules.json"_str).as_path());
    ASSERT_TRUE(
        rstd::fs::write(manifest.as_path(),
                        "{\n"
                        "  \"version\": 1,\n"
                        "  \"revision\": 1,\n"
                        "  \"modules\": [\n"
                        "    {\"logical-name\": \"ignored\", \"source-path\": \"std.cppm\", "
                        "\"is-std-library\": false},\n"
                        "    {\"logical-name\": \"std\", \"source-path\": \"std.cppm\", "
                        "\"is-std-library\": true, \"local-arguments\": "
                        "{\"system-include-directories\": [\"include\"]}}\n"
                        "  ]\n"
                        "}\n"_str.as_bytes())
            .is_ok());
    auto candidates = Vec<PathBuf>::make();
    candidates.push(manifest.clone());
    auto catalog = read_standard_library_module_catalog(cpp::ResolvedStandardLibrary {
        .family   = lito::config::StandardLibrary::Libcxx,
        .target   = "x86_64-unknown-linux-gnu"_Str,
        .artifact = directory.join(PathBuf::from("libc++.so"_str).as_path()),
        .module_manifest =
            cpp::StandardLibraryModuleManifestCandidate {
                .paths = rstd::move(candidates),
            },
    });
    ASSERT_TRUE(catalog.is_ok());
    EXPECT_EQ(catalog->modules.len(), usize(1));
    auto entry = catalog->get("std"_str);
    ASSERT_TRUE(entry.is_some());
    EXPECT_EQ((*entry)->source.as_path(),
              rstd::fs::canonicalize(source.as_path()).unwrap().as_path());
    ASSERT_EQ((*entry)->system_include_directories.len(), usize(1));
    EXPECT_EQ((*entry)->system_include_directories[usize {}].as_path(),
              rstd::fs::canonicalize(include.as_path()).unwrap().as_path());
    EXPECT_FALSE((*entry)->source_identity.is_empty());
    EXPECT_TRUE(rstd::fs::remove_dir_all(directory.as_path()).is_ok());
}

TEST(ClangToolchain, ReportsTypedMissingStandardLibraryModuleManifest) {
    auto candidates = Vec<PathBuf>::make();
    candidates.push(PathBuf::from("/tmp/lito-missing-stdlib.modules.json"_str));
    auto catalog = read_standard_library_module_catalog(cpp::ResolvedStandardLibrary {
        .family   = lito::config::StandardLibrary::Libstdcxx,
        .target   = "x86_64-unknown-linux-gnu"_Str,
        .artifact = PathBuf::from("/tmp/libstdc++.so"_str),
        .module_manifest =
            cpp::StandardLibraryModuleManifestCandidate {
                .paths = rstd::move(candidates),
            },
    });
    ASSERT_TRUE(catalog.is_err());
    auto error = rstd::move(catalog).unwrap_err();
    ASSERT_TRUE(error.is_StandardLibraryModule());
    EXPECT_TRUE(error.as_StandardLibraryModule().source.is_Missing());
}

TEST(ClangToolchain, ReportsTypedAmbiguousStandardLibraryModuleManifest) {
    auto directory = rstd::env::temp_dir().join(
        PathBuf::from(rstd::format("lito-stdlib-ambiguous-{}", rstd::process::id()).as_str())
            .as_path());
    auto exists = rstd::fs::exists(directory.as_path());
    ASSERT_TRUE(exists.is_ok());
    if (*exists) {
        ASSERT_TRUE(rstd::fs::remove_dir_all(directory.as_path()).is_ok());
    }
    auto first_directory  = directory.join(PathBuf::from("first"_str).as_path());
    auto second_directory = directory.join(PathBuf::from("second"_str).as_path());
    ASSERT_TRUE(rstd::fs::create_dir_all(first_directory.as_path()).is_ok());
    ASSERT_TRUE(rstd::fs::create_dir_all(second_directory.as_path()).is_ok());
    auto first  = first_directory.join(PathBuf::from("libc++.modules.json"_str).as_path());
    auto second = second_directory.join(PathBuf::from("libc++.modules.json"_str).as_path());
    ASSERT_TRUE(rstd::fs::write(first.as_path(), "{}"_str.as_bytes()).is_ok());
    ASSERT_TRUE(rstd::fs::write(second.as_path(), "{}"_str.as_bytes()).is_ok());
    auto candidates = Vec<PathBuf>::make();
    candidates.push(rstd::move(first));
    candidates.push(rstd::move(second));
    auto catalog = read_standard_library_module_catalog(cpp::ResolvedStandardLibrary {
        .family   = lito::config::StandardLibrary::Libcxx,
        .target   = "x86_64-unknown-linux-gnu"_Str,
        .artifact = directory.join(PathBuf::from("libc++.so"_str).as_path()),
        .module_manifest =
            cpp::StandardLibraryModuleManifestCandidate {
                .paths = rstd::move(candidates),
            },
    });
    ASSERT_TRUE(catalog.is_err());
    auto error = rstd::move(catalog).unwrap_err();
    ASSERT_TRUE(error.is_StandardLibraryModule());
    EXPECT_TRUE(error.as_StandardLibraryModule().source.is_Ambiguous());
    EXPECT_TRUE(rstd::fs::remove_dir_all(directory.as_path()).is_ok());
}

TEST(ClangToolchain, RejectsUnsupportedStandardLibraryModuleManifestVersion) {
    auto directory = rstd::env::temp_dir().join(
        PathBuf::from(rstd::format("lito-stdlib-version-{}", rstd::process::id()).as_str())
            .as_path());
    auto exists = rstd::fs::exists(directory.as_path());
    ASSERT_TRUE(exists.is_ok());
    if (*exists) {
        ASSERT_TRUE(rstd::fs::remove_dir_all(directory.as_path()).is_ok());
    }
    ASSERT_TRUE(rstd::fs::create_dir_all(directory.as_path()).is_ok());
    auto manifest = directory.join(PathBuf::from("libstdc++.modules.json"_str).as_path());
    ASSERT_TRUE(rstd::fs::write(manifest.as_path(),
                                "{\"version\":2,\"revision\":1,\"modules\":[]}"_str.as_bytes())
                    .is_ok());
    auto candidates = Vec<PathBuf>::make();
    candidates.push(rstd::move(manifest));
    auto catalog = read_standard_library_module_catalog(cpp::ResolvedStandardLibrary {
        .family   = lito::config::StandardLibrary::Libstdcxx,
        .target   = "x86_64-unknown-linux-gnu"_Str,
        .artifact = directory.join(PathBuf::from("libstdc++.so"_str).as_path()),
        .module_manifest =
            cpp::StandardLibraryModuleManifestCandidate {
                .paths = rstd::move(candidates),
            },
    });
    ASSERT_TRUE(catalog.is_err());
    auto error = rstd::move(catalog).unwrap_err();
    ASSERT_TRUE(error.is_StandardLibraryModule());
    const auto& source = error.as_StandardLibraryModule().source;
    ASSERT_TRUE(source.is_Manifest());
    EXPECT_TRUE(source.as_Manifest().message.as_str().contains("unsupported version/revision"_str));
    EXPECT_TRUE(rstd::fs::remove_dir_all(directory.as_path()).is_ok());
}

TEST(ClangToolchain, ReportsManifestEntryForMissingStandardLibraryModuleSource) {
    auto directory = rstd::env::temp_dir().join(
        PathBuf::from(rstd::format("lito-stdlib-source-{}", rstd::process::id()).as_str())
            .as_path());
    auto exists = rstd::fs::exists(directory.as_path());
    ASSERT_TRUE(exists.is_ok());
    if (*exists) {
        ASSERT_TRUE(rstd::fs::remove_dir_all(directory.as_path()).is_ok());
    }
    ASSERT_TRUE(rstd::fs::create_dir_all(directory.as_path()).is_ok());
    auto manifest = directory.join(PathBuf::from("libstdc++.modules.json"_str).as_path());
    ASSERT_TRUE(
        rstd::fs::write(
            manifest.as_path(),
            R"json({"version":1,"revision":1,"modules":[{"logical-name":"std","source-path":"missing.cc","is-std-library":true}]})json"_str
                .as_bytes())
            .is_ok());
    auto candidates = Vec<PathBuf>::make();
    candidates.push(manifest.clone());
    auto catalog = read_standard_library_module_catalog(cpp::ResolvedStandardLibrary {
        .family   = lito::config::StandardLibrary::Libstdcxx,
        .target   = "x86_64-unknown-linux-gnu"_Str,
        .artifact = directory.join(PathBuf::from("libstdc++.so"_str).as_path()),
        .module_manifest =
            cpp::StandardLibraryModuleManifestCandidate {
                .paths = rstd::move(candidates),
            },
    });
    ASSERT_TRUE(catalog.is_err());
    auto error = rstd::move(catalog).unwrap_err();
    ASSERT_TRUE(error.is_StandardLibraryModule());
    const auto& source = error.as_StandardLibraryModule().source;
    ASSERT_TRUE(source.is_Io());
    EXPECT_TRUE(source.as_Io().manifest.is_some());
    EXPECT_EQ(source.as_Io().manifest->as_path(), manifest.as_path());
    EXPECT_TRUE(source.as_Io().entry.is_some());
    EXPECT_EQ(source.as_Io().entry->as_str(), "manifest.modules[0]"_str);
    EXPECT_TRUE(rstd::fs::remove_dir_all(directory.as_path()).is_ok());
}

TEST(ClangToolchain, MaterializesStandardLibraryModuleAsBmiOnly) {
    auto directory = rstd::fs::TempDir::make("lito-std-compile"_str);
    ASSERT_TRUE(directory.is_ok());
    auto root    = PathBuf::from(directory->path());
    auto objects = root.join(PathBuf::from("objects"_str).as_path());
    auto created = ClangToolchain::create(lito::config::ToolchainSpec {
        .cxx = PathBuf::from("clang++"_str),
        .ar  = PathBuf::from("llvm-ar"_str),
    });
    ASSERT_TRUE(created.is_ok());
    auto toolchain = rstd::move(created).unwrap();
    auto options   = cpp_options(
        "c++23"_str, lito::manifest::Optimization::None, lito::manifest::DebugInfo::None);
    auto context = cpp::CompileContext {
        .id       = "standard-context"_Str,
        .language = cpp::LanguageCompileContext::Cpp(
            cpp::BmiRequest {}, rstd::move(options), cpp::CppPublicRequirements {}),
    };
    auto artifact = cpp::BmiArtifact {
        .logical_name      = "std"_Str,
        .provider_identity = "standard-library:std"_Str,
        .key               = cpp::BmiArtifactKey { .value = "standard-library-key"_Str },
        .format            = format(),
        .path              = root.join(PathBuf::from("std.pcm"_str).as_path()),
    };
    auto prepared = cpp::PreparedUnit {
        .unit =
            cpp::UnitSpec {
                .owner    = cpp::CompileUnitOwner::StandardLibrary(cpp::StandardLibraryModuleUnit {
                    .logical_name = "std"_Str,
                }),
                .source   = root.join(PathBuf::from("std.cc"_str).as_path()),
                .object   = objects.join(PathBuf::from("std.o"_str).as_path()),
                .language = cpp::LanguageSourceUnit::Cpp(Some(rstd::move(artifact))),
                .context  = rstd::addressof(context),
            },
        .working_directory = root.clone(),
    };
    auto scan = cpp::ScanResult {
        .language = cpp::LanguageScanResult::Cpp(cpp::CppScanResult {
            .provided = Some(frontend::ProvidedModule {
                .logical_name = "std"_Str,
                .is_interface = true,
            }),
        }),
    };
    auto prepare = [&](cpp::CppCompileDisposition disposition) {
        return toolchain.prepare_compile(
            prepared, scan, Vec<cpp::ModuleArtifactDependency>::make(), disposition);
    };
    context.language.as_Cpp().bmi.source_embedding = cpp::BmiSourceEmbeddingPolicy::EmbedAll;
    auto invocation                                = prepare(cpp::CppCompileDisposition::BmiOnly);
    ASSERT_TRUE(invocation.is_ok());
    const auto precompile = toolchain.capabilities().reduced_bmi_precompile;
    ASSERT_EQ(invocation->staged_object.is_none(), precompile);
    EXPECT_EQ(rstd::fs::exists(objects.as_path()).unwrap(), ! precompile);
    EXPECT_TRUE(invocation->final_object.is_none());
    ASSERT_TRUE(invocation->staged_bmi.is_some());
    EXPECT_TRUE(invocation->final_bmi.is_some());
    EXPECT_TRUE(has_argument(invocation->arguments, "-x"_str));
    EXPECT_TRUE(has_argument(invocation->arguments, "c++-module"_str));
    EXPECT_TRUE(has_argument(invocation->arguments, "-Wno-reserved-module-identifier"_str));
    EXPECT_TRUE(has_argument(invocation->arguments, "-fmodules-reduced-bmi"_str));
    EXPECT_TRUE(has_argument(invocation->arguments, "-fmodules-embed-all-files"_str));
    EXPECT_EQ(has_argument(invocation->arguments, "--precompile-reduced-bmi"_str), precompile);
    EXPECT_EQ(has_argument(invocation->arguments, "-c"_str), ! precompile);
    EXPECT_EQ(has_prefix(invocation->arguments, "-fmodule-output="_str), ! precompile);
    const auto& output = precompile ? *invocation->staged_bmi : *invocation->staged_object;
    const auto& args   = invocation->arguments;
    EXPECT_EQ(args[args.len() - usize(2)].as_str(), "-o"_str);
    EXPECT_EQ(args[args.len() - usize(1)].as_str(), output.as_path().to_str().unwrap());
    auto analysis = ClangToolchain::prepare_frontend_plugin(
        *invocation, prepared.unit.source.as_path(), "check"_str);
    EXPECT_FALSE(has_argument(analysis.arguments, "--precompile-reduced-bmi"_str));
    EXPECT_FALSE(has_argument(analysis.arguments, "-c"_str));
    EXPECT_FALSE(has_argument(analysis.arguments, "-o"_str));
    EXPECT_FALSE(has_prefix(analysis.arguments, "-fmodule-output="_str));
    EXPECT_TRUE(has_argument(analysis.arguments, "-fsyntax-only"_str));

    prepared.unit.language.as_Cpp().bmi->path = root.join(PathBuf::from("other.pcm"_str).as_path());
    auto other                                = prepare(cpp::CppCompileDisposition::BmiOnly);
    ASSERT_TRUE(other.is_ok());
    EXPECT_NE(other->identity().as_str(), invocation->identity().as_str());
    EXPECT_EQ(other->shared_cache_identity().as_str() ==
                  invocation->shared_cache_identity().as_str(),
              invocation->relocates_shared_cache_modules());

    auto combined = prepare(cpp::CppCompileDisposition::ObjectAndBmi);
    ASSERT_TRUE(combined.is_ok());
    EXPECT_TRUE(combined->staged_object.is_some());
    EXPECT_TRUE(combined->final_object.is_some());
    EXPECT_TRUE(has_argument(combined->arguments, "-c"_str));
    EXPECT_TRUE(has_prefix(combined->arguments, "-fmodule-output="_str));
    EXPECT_FALSE(has_argument(combined->arguments, "--precompile-reduced-bmi"_str));

    context.language.as_Cpp().bmi.representation = cpp::BmiRepresentation::Full;
    auto full                                    = prepare(cpp::CppCompileDisposition::BmiOnly);
    ASSERT_TRUE(full.is_ok());
    EXPECT_TRUE(full->staged_object.is_some());
    EXPECT_TRUE(full->final_object.is_none());
    EXPECT_TRUE(has_argument(full->arguments, "-c"_str));
    EXPECT_TRUE(has_prefix(full->arguments, "-fmodule-output="_str));
    EXPECT_FALSE(has_argument(full->arguments, "--precompile-reduced-bmi"_str));
}

TEST(ClangToolchain, PublishesOnlySuccessfulPrivateBmiOutput) {
    if (! rstd::fs::exists(PathBuf::from("/bin/sh"_str).as_path()).unwrap_or(false)) {
        GTEST_SKIP() << "Requires /bin/sh";
    }
    auto directory = rstd::fs::TempDir::make("lito-bmi-only"_str);
    ASSERT_TRUE(directory.is_ok());
    auto root   = PathBuf::from(directory->path());
    auto staged = root.join(PathBuf::from("std.pcm.building"_str).as_path());
    auto final  = root.join(PathBuf::from("std.pcm"_str).as_path());
    auto environment =
        lito::system::ResolvedProcessEnvironment::resolve(lito::system::ProcessEnvironmentSpec {});
    ASSERT_TRUE(environment.is_ok());
    auto executor = ClangCompileExecutor(*environment);
    auto compile  = [&](ref<str> script) {
        return executor.execute(CompileInvocation {
            .arguments         = strings("/bin/sh"_str,
                                         "-c"_str,
                                         script,
                                         "compiler"_str,
                                         "-o"_str,
                                         staged.as_path().to_str().unwrap()),
            .working_directory = root.clone(),
            .staged_bmi        = Some(staged.clone()),
            .final_bmi         = Some(final.clone()),
        });
    };
    ASSERT_TRUE(rstd::fs::write(staged.as_path(), "other"_str.as_bytes()).is_ok());
    auto result = compile(R"(printf complete > "$2")"_str);
    ASSERT_TRUE(result.is_ok());
    EXPECT_EQ(result->exit_code, i32 {});
    auto failed = compile(R"(printf partial > "$2"; exit 1)"_str);
    ASSERT_TRUE(failed.is_ok());
    EXPECT_NE(failed->exit_code, i32 {});
    EXPECT_TRUE(compile("exit 0"_str).is_err());
    EXPECT_EQ(rstd::fs::read_to_string(final.as_path()).unwrap().as_str(), "complete"_str);
    EXPECT_EQ(rstd::fs::read_to_string(staged.as_path()).unwrap().as_str(), "other"_str);
}

TEST(ClangToolchain, RemovesTransientBmiOnlyObject) {
    auto created = ClangToolchain::create(lito::config::ToolchainSpec {
        .cxx = PathBuf::from("clang++"_str),
        .ar  = PathBuf::from("llvm-ar"_str),
    });
    ASSERT_TRUE(created.is_ok());
    auto toolchain = rstd::move(created).unwrap();
    auto directory = rstd::env::temp_dir().join(
        PathBuf::from(rstd::format("lito-bmi-only-toolchain-{}", rstd::process::id()).as_str())
            .as_path());
    auto exists = rstd::fs::exists(directory.as_path());
    ASSERT_TRUE(exists.is_ok());
    if (*exists) {
        ASSERT_TRUE(rstd::fs::remove_dir_all(directory.as_path()).is_ok());
    }
    ASSERT_TRUE(rstd::fs::create_dir_all(directory.as_path()).is_ok());
    auto staged_object = directory.join(PathBuf::from("std.o.building"_str).as_path());
    auto staged_bmi    = directory.join(PathBuf::from("std.pcm.building"_str).as_path());
    auto final_bmi     = directory.join(PathBuf::from("std.pcm"_str).as_path());
    auto script        = rstd::format(
        "printf object > '{}'; printf bmi > '{}'", staged_object.as_path(), staged_bmi.as_path());
    auto result = toolchain.execute_compile_capture(CompileInvocation {
        .arguments                  = strings("/bin/sh"_str, "-c"_str, script.as_str()),
        .working_directory          = directory.clone(),
        .identity_working_directory = "bmi-only-output"_Str,
        .staged_object              = Some(staged_object.clone()),
        .staged_bmi                 = Some(staged_bmi.clone()),
        .final_bmi                  = Some(final_bmi.clone()),
    });
    ASSERT_TRUE(result.is_ok());
    auto object_exists = rstd::fs::exists(staged_object.as_path());
    auto bmi_exists    = rstd::fs::exists(final_bmi.as_path());
    ASSERT_TRUE(object_exists.is_ok());
    ASSERT_TRUE(bmi_exists.is_ok());
    EXPECT_FALSE(*object_exists);
    EXPECT_TRUE(*bmi_exists);
    EXPECT_TRUE(rstd::fs::remove_dir_all(directory.as_path()).is_ok());
}

TEST(ClangToolchain, SelectsStandardWasmExceptionsForBareCpp) {
    auto wasm    = lito::system::parse_target_info("wasm32-unknown-unknown"_str).unwrap();
    auto native  = lito::system::parse_target_info("x86_64-unknown-linux-gnu"_str).unwrap();
    auto options = Vec<String>::make();
    toolchain::clang_options::push_exception_options(options, wasm, true);
    ASSERT_EQ(options.len(), usize(3));
    EXPECT_EQ(options[usize(0)].as_str(), "-fwasm-exceptions"_str);
    EXPECT_EQ(options[usize(1)].as_str(), "-mllvm"_str);
    EXPECT_EQ(options[usize(2)].as_str(), "-wasm-use-legacy-eh=false"_str);

    options.clear();
    toolchain::clang_options::push_exception_options(options, wasm, false);
    ASSERT_EQ(options.len(), usize(1));
    EXPECT_EQ(options[usize(0)].as_str(), "-fno-exceptions"_str);
    options.clear();
    toolchain::clang_options::push_exception_options(options, native, true);
    ASSERT_EQ(options.len(), usize(1));
    EXPECT_EQ(options[usize(0)].as_str(), "-fexceptions"_str);

    options.clear();
    toolchain::clang_options::push_wasm_exception_linker_options(options);
    ASSERT_EQ(options.len(), usize(1));
    EXPECT_EQ(
        options[usize(0)].as_str(),
        "-Wl,-mllvm,-exception-model=wasm,-mllvm,-wasm-enable-eh,-mllvm,-wasm-use-legacy-eh=false"_str);
}

TEST(ClangToolchain, MapsStandardLibraryLinkPolicy) {
    using Library = lito::config::StandardLibrary;
    auto linux    = lito::system::parse_target_info("x86_64-unknown-linux-gnu"_str).unwrap();
    auto msvc     = lito::system::parse_target_info("x86_64-pc-windows-msvc"_str).unwrap();
    auto mingw    = lito::system::parse_target_info("x86_64-w64-windows-gnu"_str).unwrap();
    auto check =
        [](Library value, const lito::system::TargetInfo& target, bool link, ref<str> expected) {
            auto command = Vec<String>::make();
            toolchain::clang_options::push_standard_library_linker_options(
                command, value, target, link);
            if (expected.is_empty()) {
                EXPECT_TRUE(command.is_empty());
                return;
            }
            ASSERT_EQ(command.len(), usize(1));
            EXPECT_EQ(command[usize {}].as_str(), expected);
        };
    check(Library::Libcxx, linux, false, "-nostdlib++"_str);
    check(Library::Libstdcxx, linux, true, "-stdlib=libstdc++"_str);
    check(Library::Msvc, msvc, true, ""_str);
    check(Library::Libcxx, msvc, true, "-lc++"_str);
    check(Library::Libcxx, mingw, true, "-stdlib=libc++"_str);
    check(Library::Libcxx, mingw, false, "-nostdlib++"_str);
}

TEST(ClangToolchain, SuppressesCoffStandardLibraryDirectivesWithoutDisablingCrt) {
    using Library  = lito::config::StandardLibrary;
    auto target    = lito::system::parse_target_info("x86_64-pc-windows-msvc"_str).unwrap();
    auto libraries = array<Library, 2> { Library::Msvc, Library::Libcxx };
    auto expected  = strings("/nodefaultlib:msvcprt.lib"_str,
                             "/nodefaultlib:msvcprtd.lib"_str,
                             "/nodefaultlib:libcpmt.lib"_str,
                             "/nodefaultlib:libcpmtd.lib"_str,
                             "/nodefaultlib:c++.lib"_str,
                             "/nodefaultlib:libc++.lib"_str);
    for (auto library : libraries) {
        auto command = Vec<String>::make();
        toolchain::clang_options::push_standard_library_linker_options(
            command, library, target, false);
        ASSERT_EQ(command.len(), usize(1) + usize(2) * expected.len());
        EXPECT_EQ(command[usize {}].as_str(), "-nostdlib++"_str);
        auto index = usize(1);
        for (const auto& option : expected) {
            EXPECT_EQ(command[index].as_str(), "-Xlinker"_str);
            EXPECT_EQ(command[index + usize(1)].as_str(), option.as_str());
            index += usize(2);
        }
    }
}

TEST(ClangToolchain, PassesSystemLibrariesToTheLinker) {
    auto msvc    = lito::system::parse_target_info("x86_64-pc-windows-msvc"_str).unwrap();
    auto command = strings("clang++"_str);
    toolchain::clang_options::push_system_library(command, "ntdll"_str, msvc);
    toolchain::clang_options::push_system_library(command, "ws2_32"_str, msvc);
    ASSERT_EQ(command.len(), usize(5));
    EXPECT_EQ(command[usize(1)].as_str(), "-Xlinker"_str);
    EXPECT_EQ(command[usize(2)].as_str(), "ntdll.lib"_str);
    EXPECT_EQ(command[usize(3)].as_str(), "-Xlinker"_str);
    EXPECT_EQ(command[usize(4)].as_str(), "ws2_32.lib"_str);
    auto targets = array<ref<str>, 3> { "x86_64-w64-windows-gnu"_str,
                                        "x86_64-unknown-linux-gnu"_str,
                                        "arm64-apple-darwin"_str };
    for (auto triple : targets) {
        auto target = lito::system::parse_target_info(triple).unwrap();
        auto args   = Vec<String>::make();
        toolchain::clang_options::push_system_library(args, "example"_str, target);
        ASSERT_EQ(args.len(), usize(1));
        EXPECT_EQ(args[usize {}].as_str(), "-lexample"_str);
    }
}

TEST(ClangToolchain, RejectsNonLldLinkers) {
    auto environment =
        lito::system::ResolvedProcessEnvironment::resolve(lito::system::ProcessEnvironmentSpec {});
    ASSERT_TRUE(environment.is_ok());
    auto clang =
        environment->locate_executable(PathBuf::from("clang++"_str).as_path(), "clang++"_str);
    ASSERT_TRUE(clang.is_ok());
    ASSERT_TRUE(clang->is_some());
    auto created = ClangToolchain::create(
        lito::config::ToolchainSpec {
            .cxx = PathBuf::from("clang++"_str),
            .ld  = rstd::move(clang).unwrap().unwrap(),
            .ar  = PathBuf::from("llvm-ar"_str),
        },
        *environment);
    ASSERT_TRUE(created.is_err());
    auto error = rstd::move(created).unwrap_err();
    ASSERT_TRUE(error.is_Message());
    EXPECT_TRUE(error.as_Message().message.as_str().contains("unsupported"_str));
}

TEST(LinkerIdentity, StrictlyClassifiesLldAndGnuLdVersionSignatures) {
#if RSTD_OS_UNIX
    struct SignatureCase {
        ref<str>                   name;
        ref<str>                   version;
        Option<lito::LinkerFamily> family;
    };
    constexpr SignatureCase cases[] = {
        { "lld"_str, "LLD 22.1.8"_str, Some(lito::LinkerFamily::Lld) },
        { "ubuntu-lld"_str,
          "Ubuntu LLD 22.1.8 (compatible with GNU linkers)"_str,
          Some(lito::LinkerFamily::Lld) },
        { "gnu-ld"_str, "GNU ld (GNU Binutils) 2.47"_str, Some(lito::LinkerFamily::GnuLd) },
        { "gold"_str, "GNU gold (GNU Binutils 2.47) 1.16"_str, None() },
        { "mold"_str, "mold 2.40.0 (compatible with GNU ld)"_str, None() },
        { "clang"_str, "clang version 22.1.8"_str, None() },
    };
    auto directory = rstd::fs::TempDir::make("lito-linker-probe-test"_str);
    ASSERT_TRUE(directory.is_ok());
    auto environment =
        lito::system::ResolvedProcessEnvironment::resolve(lito::system::ProcessEnvironmentSpec {});
    ASSERT_TRUE(environment.is_ok());
    for (const auto& item : cases) {
        auto executable = PathBuf::from(directory->path()).join(PathBuf::from(item.name).as_path());
        auto script     = rstd::format("#!/bin/sh\nprintf '%s\\n' '{}'\n", item.version);
        ASSERT_TRUE(rstd::fs::write(executable.as_path(), script.as_str().as_bytes()).is_ok());
        ASSERT_TRUE(rstd::fs::set_permissions(executable.as_path(),
                                              rstd::fs::Permissions::from_mode(u32(0755)))
                        .is_ok());
        auto identity = lito::probe_linker(executable.as_path(), *environment);
        if (item.family.is_some()) {
            ASSERT_TRUE(identity.is_ok());
            EXPECT_EQ(identity->family, *item.family);
        } else {
            EXPECT_TRUE(identity.is_err());
        }
    }
#endif
}

TEST(ClangToolchain, RejectsAbsoluteGnuLd) {
#if RSTD_OS_UNIX
    if (! rstd::fs::exists(PathBuf::from("/usr/bin/ld"_str).as_path()).unwrap()) return;
    auto build_configuration         = configuration();
    build_configuration.toolchain.ld = PathBuf::from("/usr/bin/ld"_str);
    auto created                     = ClangToolchain::create(build_configuration.toolchain);
    ASSERT_TRUE(created.is_err());
    EXPECT_TRUE(rstd::format("{}", created.unwrap_err()).as_str().contains("expected LLD"_str));
#endif
}

TEST(ClangToolchain, DoesNotPublishOneOutputWhenAnotherIsMissing) {
    auto created = ClangToolchain::create(lito::config::ToolchainSpec {
        .cxx = PathBuf::from("clang++"_str),
        .ar  = PathBuf::from("llvm-ar"_str),
    });
    ASSERT_TRUE(created.is_ok());
    auto toolchain = rstd::move(created).unwrap();
    auto directory = rstd::env::temp_dir().join(
        PathBuf::from(rstd::format("lito-bmi-toolchain-{}", rstd::process::id()).as_str())
            .as_path());
    auto removed = rstd::fs::exists(directory.as_path());
    ASSERT_TRUE(removed.is_ok());
    if (*removed) {
        ASSERT_TRUE(rstd::fs::remove_dir_all(directory.as_path()).is_ok());
    }
    ASSERT_TRUE(rstd::fs::create_dir_all(directory.as_path()).is_ok());

    auto staged_object = directory.join(PathBuf::from("object.building"_str).as_path());
    auto final_object  = directory.join(PathBuf::from("object.o"_str).as_path());
    auto staged_bmi    = directory.join(PathBuf::from("module.building"_str).as_path());
    auto final_bmi     = directory.join(PathBuf::from("module.pcm"_str).as_path());
    auto script        = rstd::format("printf bmi > '{}'", staged_bmi.as_path());
    auto invocation    = CompileInvocation {
        .arguments                  = strings("/bin/sh"_str, "-c"_str, script.as_str()),
        .working_directory          = directory.clone(),
        .identity_working_directory = "partial-output"_Str,
        .staged_object              = Some(staged_object.clone()),
        .final_object               = Some(final_object.clone()),
        .staged_bmi                 = Some(staged_bmi.clone()),
        .final_bmi                  = Some(final_bmi.clone()),
    };
    auto result = toolchain.execute_compile_capture(invocation);
    EXPECT_TRUE(result.is_err());
    auto object_exists = rstd::fs::exists(final_object.as_path());
    auto bmi_exists    = rstd::fs::exists(final_bmi.as_path());
    ASSERT_TRUE(object_exists.is_ok());
    ASSERT_TRUE(bmi_exists.is_ok());
    EXPECT_FALSE(*object_exists);
    EXPECT_FALSE(*bmi_exists);
    EXPECT_TRUE(rstd::fs::remove_dir_all(directory.as_path()).is_ok());
}

TEST(ClangToolchain, AttachesResolvedCompilerPluginUsageToCompileIdentity) {
    auto created = ClangToolchain::create(lito::config::ToolchainSpec {
        .cxx = PathBuf::from("clang++"_str),
        .ar  = PathBuf::from("llvm-ar"_str),
    });
    ASSERT_TRUE(created.is_ok());
    auto toolchain  = rstd::move(created).unwrap();
    auto invocation = CompileInvocation {
        .arguments                  = strings("clang++"_str, "-c"_str, "source.cpp"_str),
        .working_directory          = PathBuf::from("workspace"_str),
        .identity_working_directory = "workspace"_Str,
        .staged_object              = Some(PathBuf::from("object.o.building"_str)),
    };
    auto original_identity = invocation.identity();
    auto arguments         = strings("mode=define"_str, "provider=fixture"_str);
    auto attached = toolchain.attach_compile_plugin(invocation,
                                                    ResolvedCompilerPluginUsage {
                                                        .plugin = PathBuf::from("fixture.so"_str),
                                                        .name   = "fixture"_Str,
                                                        .arguments = rstd::move(arguments),
                                                        .identity  = "fixture-plugin-identity"_Str,
                                                    });
    ASSERT_TRUE(attached.is_ok());
    EXPECT_TRUE(has_argument(invocation.arguments, "-fplugin=fixture.so"_str));
    EXPECT_FALSE(has_argument(invocation.arguments, "-fpass-plugin=fixture.so"_str));
    EXPECT_TRUE(has_argument(invocation.arguments, "-fplugin-arg-fixture-mode=define"_str));
    EXPECT_TRUE(has_argument(invocation.arguments, "-fplugin-arg-fixture-provider=fixture"_str));
    ASSERT_EQ(invocation.identity_inputs.len(), usize(1));
    EXPECT_EQ(invocation.identity_inputs[usize {}].as_str(), "fixture-plugin-identity"_str);
    EXPECT_NE(invocation.identity().as_str(), original_identity.as_str());
}

TEST(ClangToolchain, LoadsPluginPassOnlyForObjectGeneration) {
    auto created = ClangToolchain::create(lito::config::ToolchainSpec {
        .cxx = PathBuf::from("clang++"_str),
        .ar  = PathBuf::from("llvm-ar"_str),
    });
    ASSERT_TRUE(created.is_ok());
    auto toolchain  = rstd::move(created).unwrap();
    auto invocation = CompileInvocation {
        .arguments     = strings("clang++"_str, "-c"_str, "source.cpp"_str),
        .staged_object = Some(PathBuf::from("object.o.building"_str)),
    };
    auto plain        = invocation.clone();
    auto manual       = invocation.clone();
    auto bmi          = invocation.clone();
    bmi.staged_object = None();
    bmi.staged_bmi    = Some(PathBuf::from("module.pcm.building"_str));
    auto usage        = ResolvedCompilerPluginUsage {
        .plugin   = PathBuf::from("both.so"_str),
        .name     = "both"_Str,
        .identity = "both"_Str,
    };
    ASSERT_TRUE(toolchain.attach_compile_plugin(plain, usage).is_ok());
    usage.llvm_pass = true;
    ASSERT_TRUE(toolchain.attach_compile_plugin(invocation, usage).is_ok());
    EXPECT_NE(plain.identity().as_str(), invocation.identity().as_str());
    EXPECT_TRUE(has_argument(invocation.arguments, "-fpass-plugin=both.so"_str));
    auto frontend = ClangToolchain::analysis_arguments(invocation);
    EXPECT_TRUE(has_argument(frontend, "-fplugin=both.so"_str));
    EXPECT_FALSE(has_argument(frontend, "-fpass-plugin=both.so"_str));
    manual.arguments.push("-fpass-plugin=both.so"_Str);
    ASSERT_TRUE(toolchain.attach_compile_plugin(manual, usage).is_ok());
    EXPECT_EQ(manual.arguments.len(), invocation.arguments.len());
    ASSERT_TRUE(toolchain.attach_compile_plugin(bmi, usage).is_ok());
    EXPECT_FALSE(has_argument(bmi.arguments, "-fpass-plugin=both.so"_str));
}

TEST(ClangToolchain, TracksPluginOutputsWithoutWritingDuringAnalysis) {
    auto planned = CompileInvocation {
        .arguments     = strings("clang++"_str, "-c"_str, "source.cpp"_str),
        .staged_object = Some(PathBuf::from("object.o.building"_str)),
        .final_object  = Some(PathBuf::from("object.o"_str)),
    };
    auto initial  = planned.identity();
    auto metadata = PathBuf::from("widget.vui"_str);
    auto attach   = [&](ref<str> plugin, ref<str> role, const PathBuf& path) {
        return ClangToolchain::attach_plugin_output(planned, plugin, role, "1"_str, path.as_path());
    };
    ASSERT_TRUE(attach("custom-ui"_str, "components"_str, metadata).is_ok());
    EXPECT_NE(initial.as_str(), planned.identity().as_str());
    EXPECT_TRUE(attach("custom-ui"_str, "components"_str, PathBuf::from("other"_str)).is_err());
    EXPECT_TRUE(attach("other"_str, "components"_str, metadata).is_err());
    EXPECT_TRUE(attach("other"_str, "components"_str, *planned.final_object).is_err());
    auto next = planned.clone();
    ASSERT_EQ(next.plugin_outputs.len(), usize(1));
    EXPECT_EQ(next.identity().as_str(), planned.identity().as_str());
    next.plugin_outputs[usize {}].version = "2"_Str;
    EXPECT_NE(next.shared_cache_identity().as_str(), planned.shared_cache_identity().as_str());
    auto analysis = ClangToolchain::prepare_frontend_plugin(
        planned, PathBuf::from("source.cpp"_str).as_path(), "check"_str);
    EXPECT_FALSE(has_argument(analysis.arguments, "-plugin-arg-custom-ui"_str));
}

TEST(ClangToolchain, PublishesOnlyCompletePluginOutputs) {
    if (! rstd::fs::exists(PathBuf::from("/bin/sh"_str).as_path()).unwrap_or(false)) {
        GTEST_SKIP() << "Requires /bin/sh";
    }
    auto directory = rstd::fs::TempDir::make("lito-plugin-outputs"_str);
    ASSERT_TRUE(directory.is_ok());
    auto root     = PathBuf::from(directory->path());
    auto staged   = root.join(PathBuf::from("widget.o.building"_str).as_path());
    auto object   = root.join(PathBuf::from("widget.o"_str).as_path());
    auto metadata = root.join(PathBuf::from("plugin dir/widget.vui"_str).as_path());
    auto missing  = root.join(PathBuf::from("widget.other"_str).as_path());
    auto environment =
        lito::system::ResolvedProcessEnvironment::resolve(lito::system::ProcessEnvironmentSpec {});
    ASSERT_TRUE(environment.is_ok());
    auto executor = ClangCompileExecutor(*environment);
    auto script   = R"sh(
printf object > "$2"
for arg do
  case "$arg" in
    -plugin-arg-custom-ui) plugin=enabled ;;
    output=components=*) test "$plugin" = enabled || exit 3
      printf metadata > "${arg#output=components=}" ;;
  esac
done
)sh"_str;
    auto planned  = CompileInvocation {
        .arguments         = strings("/bin/sh"_str,
                                     "-c"_str,
                                     script,
                                     "compiler"_str,
                                     "-o"_str,
                                     staged.as_path().to_str().unwrap()),
        .working_directory = root.clone(),
        .staged_object     = Some(staged.clone()),
        .final_object      = Some(object.clone()),
    };
    ASSERT_TRUE(ClangToolchain::attach_plugin_output(
                    planned, "custom-ui"_str, "components"_str, "1"_str, metadata.as_path())
                    .is_ok());
    auto partial = planned.clone();
    ASSERT_TRUE(ClangToolchain::attach_plugin_output(
                    partial, "custom-ui"_str, "other"_str, "1"_str, missing.as_path())
                    .is_ok());
    EXPECT_TRUE(executor.execute(partial).is_err());
    EXPECT_FALSE(rstd::fs::exists(object.as_path()).unwrap());
    EXPECT_FALSE(rstd::fs::exists(metadata.as_path()).unwrap());
    auto result = executor.execute(planned);
    ASSERT_TRUE(result.is_ok());
    EXPECT_EQ(result->exit_code, i32 {});
    EXPECT_EQ(rstd::fs::read_to_string(object.as_path()).unwrap().as_str(), "object"_str);
    EXPECT_EQ(rstd::fs::read_to_string(metadata.as_path()).unwrap().as_str(), "metadata"_str);
}

TEST(ClangToolchain, ResolvesAndAttachesCompilerPluginSdkFromCompilerPrefix) {
    auto environment =
        lito::system::ResolvedProcessEnvironment::resolve(lito::system::ProcessEnvironmentSpec {});
    ASSERT_TRUE(environment.is_ok());
    auto created = ClangToolchain::create(
        lito::config::ToolchainSpec {
            .cxx = PathBuf::from("clang++"_str),
            .ar  = PathBuf::from("llvm-ar"_str),
        },
        *environment);
    ASSERT_TRUE(created.is_ok());
    auto toolchain = rstd::move(created).unwrap();
    auto sdk       = resolve_clang_sdk(toolchain.compiler_identity(), *environment);
    ASSERT_TRUE(sdk.is_ok());
    auto headers = resolve_llvm_headers(toolchain.compiler_identity(), *environment);
    ASSERT_TRUE(headers.is_ok());
    EXPECT_TRUE(headers->include_directory.as_path().is_absolute());
    EXPECT_EQ(sdk->headers.include_directory.as_path(), headers->include_directory.as_path());
    EXPECT_EQ(sdk->headers.identity.as_str(), headers->identity.as_str());
    EXPECT_TRUE(sdk->clang_cpp.as_path().is_absolute());

    auto options = cpp_options(
        "c++23"_str, lito::manifest::Optimization::None, lito::manifest::DebugInfo::None);
    auto context = cpp::CompileContext {
        .language = cpp::LanguageCompileContext::Cpp(
            cpp::BmiRequest {}, rstd::move(options), cpp::CppPublicRequirements {}),
    };
    ASSERT_TRUE(attach_llvm_headers(context, *headers, true).is_ok());
    ASSERT_EQ(context.language.as_Cpp().options.preprocessor.include_directories.len(), usize(1));
    const auto& include =
        context.language.as_Cpp().options.preprocessor.include_directories[usize {}];
    EXPECT_EQ(include.path.as_path(), headers->include_directory.as_path());
    EXPECT_EQ(include.kind, cpp::CppIncludeDirectoryKind::System);
    ASSERT_EQ(context.external_identities.len(), usize(1));
    EXPECT_EQ(context.external_identities[usize {}].as_str(), headers->identity.as_str());

    ASSERT_TRUE(attach_llvm_headers(context, *headers, true).is_ok());
    EXPECT_EQ(context.language.as_Cpp().options.preprocessor.include_directories.len(), usize(1));
    EXPECT_EQ(context.external_identities.len(), usize(1));
}

TEST(ClangPreprocessor, ReportsUnknownAttributesAndKeepsUnsafeIndependentOfSupportQueries) {
    auto directory = rstd::fs::TempDir::make("lito-attribute-diagnostics"_str);
    ASSERT_TRUE(directory.is_ok());
    auto source =
        PathBuf::from(directory->path()).join(PathBuf::from("attributes.cpp"_str).as_path());
    ASSERT_TRUE(rstd::fs::write(source.as_path(), R"cpp(
#if __has_cpp_attribute(nodiscard) != 201907 || !__has_cpp_attribute(gnu::cold) || !__has_cpp_attribute(_Clang::__annotate__)
#error missing attribute support
#endif
#if __has_cpp_attribute(unsafe) || __has_cpp_attribute(safety::borrowed) || __has_cpp_attribute(attribute_typo)
#error unexpected attribute support
#endif
[[nodiscard]] int known();
[[unsafe, __unsafe__]] int permitted();
[[attribute_typo]] int unknown();
[[example::marker]] int provided;
[[using clang: annotate("tag")]] int annotated;
__attribute__((attribute_typo)) int gnu;
[[other::unsafe]] int scoped_unsafe;
struct [[safety::borrowed]] View {};
struct [[using safety: owner]] Owner {};
struct [[safety_extra::borrowed]] Unknown {};
[[ui::compose]] void panel();
[[using ui: content]] int slot;
[[ui::comopse]] void typo();
[[legacy::marker]] int from_legacy;
)cpp"_str.as_bytes())
                    .is_ok());
    auto created = ClangToolchain::create(lito::config::ToolchainSpec {
        .cxx = PathBuf::from("clang++"_str),
        .ar  = PathBuf::from("llvm-ar"_str),
    });
    ASSERT_TRUE(created.is_ok());
    auto options = cpp_options(
        "c++23"_str, lito::manifest::Optimization::None, lito::manifest::DebugInfo::None);
    auto context = cpp::CompileContext {
        .id       = "attribute-context"_Str,
        .scan_id  = "attribute-context"_Str,
        .language = cpp::LanguageCompileContext::Cpp(
            cpp::BmiRequest {}, rstd::move(options), cpp::CppPublicRequirements {}),
    };
    auto frontend = lito::frontend::FrontendService::make();
    auto analyzed = created->preprocess(
        source.as_path(), context, cpp::PackageCompileMetadata {}, directory->path(), frontend);
    ASSERT_TRUE(analyzed.is_ok()) << (analyzed.is_err()
                                          ? rstd::format("{}", analyzed.unwrap_err()).as_str()
                                          : ""_str);
    auto  scopes         = strings("example"_str);
    auto& diagnostics    = context.language.as_Cpp().options.diagnostics;
    auto  uses           = analyzed->result.attribute_uses.as_slice();
    auto  without_plugin = clang_attribute_warnings(uses, scopes.as_slice(), diagnostics);
    ASSERT_EQ(without_plugin.len(), usize(8));
    EXPECT_TRUE(without_plugin[usize(4)].as_str().contains("unknown attribute 'ui::compose'"_str));
    auto plugin = cpp::CompilerPluginDependencySpec { .package = "component-plugin"_Str };
    plugin.attributes.push({ .scope = "ui"_Str, .name = "compose"_Str });
    plugin.attributes.push({ .scope = "ui"_Str, .name = "content"_Str });
    auto plugins = Vec<cpp::CompilerPluginDependencySpec>::make();
    plugins.push(plugin.clone());
    plugins.push({ .package = "legacy"_Str });
    auto warnings =
        clang_attribute_warnings(uses, scopes.as_slice(), diagnostics, plugins.as_slice());
    ASSERT_EQ(warnings.len(), usize(5));
    EXPECT_TRUE(warnings[usize(4)].as_str().contains("unknown attribute 'ui::comopse'"_str));
    EXPECT_TRUE(warnings[usize {}].as_str().contains(
        ":10:3: warning: unknown attribute 'attribute_typo'"_str));
    EXPECT_TRUE(warnings[usize(1)].as_str().contains("unknown attribute 'attribute_typo'"_str));
    EXPECT_TRUE(warnings[usize(2)].as_str().contains("unknown attribute 'other::unsafe'"_str));
    EXPECT_TRUE(
        warnings[usize(3)].as_str().contains("unknown attribute 'safety_extra::borrowed'"_str));
    compiler::set_warning(diagnostics,
                          compiler::CompilerWarningOption {
                              .warning = compiler::CompilerWarning::UnknownAttributes,
                              .enabled = false,
                          });
    EXPECT_TRUE(clang_attribute_warnings(
                    analyzed->result.attribute_uses.as_slice(), scopes.as_slice(), diagnostics)
                    .is_empty());
}
