#include <rstd/test/gtest.hpp>

import rstd;
import rstd.test;
import lito.cpp;
import lito.driver;
import lito.core;
import lito.system;
import lito.tools.cmake;
import lito.toolchain;
import lito.test.support;

using namespace rstd::prelude;
using namespace lito::system;
using namespace rstd::literals;
using namespace lito_test;
using PathBuf = rstd::path::PathBuf;

auto pkg_config_provider_tree() -> lito::source::SourceTreeResult<lito::source::SourceTree> {
    constexpr ProjectFile files[] = {
        {
            .path     = "lito-fixture.pc"_str,
            .contents = R"(prefix=${pcfiledir}
includedir=${prefix}/include
libdir=${prefix}/lib

Name: lito-fixture
Description: Controlled Lito pkg-config fixture
Version: 2.3.4
Requires.private: lito-private
Cflags: -I${includedir}/regular -isystem "${includedir}/system dir" -DLITO_PKG_CONFIG_FIXTURE=1
Libs: -L${libdir} -llito_fixture -Wl,--start-group -lrepeat -lrepeat -Wl,--end-group -pthread -ldl
)"_str,
        },
        {
            .path     = "lito-private.pc"_str,
            .contents = R"(prefix=${pcfiledir}
libdir=${prefix}/lib

Name: lito-private
Description: Controlled private pkg-config fixture
Version: 1.0.0
Libs: -L${libdir} -llito_private
)"_str,
        },
        {
            .path     = "counting-provider"_str,
            .contents = R"(#!/bin/sh
count_file="$PKG_CONFIG_SYSROOT_DIR/provider-count"
count=0
if [ -f "$count_file" ]; then
  read -r count < "$count_file"
fi
count=$((count + 1))
printf '%s\n' "$count" > "$count_file"

for argument in "$@"; do
  case "$argument" in
    --version)
      printf '%s\n' 'fixture-provider-1'
      exit 0
      ;;
    --modversion)
      query=modversion
      ;;
    --cflags)
      query=cflags
      ;;
    --libs)
      query=libs
      ;;
  esac
done

case "$query" in
  modversion)
    printf '%s\n' '1.0.0'
    ;;
  cflags)
    printf '%s\n' '-DLITO_COUNTING_PROVIDER=1'
    ;;
  libs)
    printf '%s\n' '-Wl,--push-state,--as-needed,-rpath,/opt/provider/lib -llito_counting_provider -Wl,--pop-state'
    ;;
  *)
    printf '%s\n' 'unsupported query' >&2
    exit 2
    ;;
esac
)"_str,
            .mode     = lito::source::SourceFileMode::Executable,
        },
    };
    return source_tree(files);
}

class PkgConfig : public ProjectFixture {
protected:
    auto SetUp() noexcept -> void {
        ProjectFixture::SetUp();
        auto tree = pkg_config_provider_tree();
        if (tree.is_err()) {
            rstd::test::fail_current(
                "cannot define pkg-config provider project"_str, __FILE__, __LINE__, true);
            return;
        }
        auto provider = materialize("pkg-config-provider"_str, *tree);
        if (provider.is_err()) {
            rstd::test::fail_current(
                "cannot materialize pkg-config provider project"_str, __FILE__, __LINE__, true);
        }
    }

    auto fixture_pkg_config() const -> lito::dependency::PkgConfigProviderConfig {
        auto library_paths = Vec<PathBuf>::make();
        library_paths.push(source_root("pkg-config-provider"_str));
        return lito::dependency::PkgConfigProviderConfig {
            .executable    = PathBuf::from("pkg-config"_str),
            .library_paths = rstd::move(library_paths),
        };
    }
};

TEST_F(PkgConfig, PkgConfigManifestIsTypedBeforeResolution) {
    constexpr ProjectFile files[] = {
        {
            .path     = "lito.toml"_str,
            .contents = R"([package]
name = "pkg-config-valid"
version = "0.1.0"

[features.qt]
default = false

[lib]
name = "pkg-config-valid"
module = "pkg_config_valid"
archive = "pkg_config_valid"

[external-dependencies.pkg-config.curl]
module = "libcurl"
version = ">= 7.86.0"
usage = "compile"
condition = "!feature.qt"

[external-dependencies.pkg-config.openssl]
module = "openssl"
static = true
pub = true
)"_str,
        },
    };
    auto project = materialize("valid-manifest"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto loaded = lito::manifest::load_package_manifest(project->root.as_path());
    ASSERT_TRUE(loaded.is_ok());
    EXPECT_TRUE(loaded->dependencies.is_empty());
    ASSERT_EQ(loaded->pkg_config_external_dependencies.len(), usize(2));
    const auto& curl = loaded->pkg_config_external_dependencies[usize {}];
    EXPECT_EQ(curl.alias.as_str(), "curl"_str);
    const auto& requirement = curl.requirement;
    EXPECT_EQ(requirement.module.as_str(), "libcurl"_str);
    ASSERT_TRUE(requirement.version.is_some());
    EXPECT_EQ(requirement.version->comparison,
              lito::dependency::PkgConfigVersionOperator::GreaterEqual);
    EXPECT_EQ(requirement.version->value.as_str(), "7.86.0"_str);
    EXPECT_EQ(requirement.mode, lito::dependency::PkgConfigQueryMode::Shared);
    EXPECT_TRUE(curl.consumption.usage.uses_compile());
    EXPECT_FALSE(curl.consumption.usage.uses_link());
    ASSERT_TRUE(curl.condition.is_some());
    EXPECT_EQ(curl.condition->source.as_str(), "!feature.qt"_str);
    EXPECT_TRUE(
        loaded->pkg_config_external_dependencies[usize(1)].consumption.usage.uses_compile());
    EXPECT_TRUE(loaded->pkg_config_external_dependencies[usize(1)].consumption.usage.uses_link());
    EXPECT_TRUE(loaded->pkg_config_external_dependencies[usize(1)].consumption.is_public);

    auto standalone = lito::manifest::serialize_standalone_package_manifest(
        *loaded,
        lito::manifest::StandaloneManifestOptions {
            .owner_registry =
                lito::registry::RegistryId::parse("https://registry.example/"_str).unwrap(),
        });
    ASSERT_TRUE(standalone.is_ok());
    EXPECT_TRUE(standalone->as_str().contains("usage = \"compile\""_str));
    EXPECT_TRUE(standalone->as_str().contains("pub = true"_str));

    auto graph = lito::package::resolve_package_graph(project->root.as_path());
    ASSERT_TRUE(graph.is_ok());
    ASSERT_EQ(graph->packages.len(), usize(1));
    EXPECT_TRUE(graph->packages[usize {}].dependencies.is_empty());
    EXPECT_EQ(graph->packages[usize {}].manifest.pkg_config_external_dependencies.len(), usize(2));
}

TEST_F(PkgConfig, LegacyPkgConfigConsumptionIsNormalizedAtTheManifestBoundary) {
    constexpr ProjectFile files[] = {
        { .path = "lito.toml"_str, .contents = R"toml([package]
name = "pkg-config-legacy-consumption"
version = "0.1.0"
[lib]
name = "pkg-config-legacy-consumption"
module = "pkg_config_legacy_consumption"
archive = "pkg_config_legacy_consumption"
[external-dependencies.pkg-config.compile-private]
module = "compile-private"
usage = "compile"
visibility = "private"
[external-dependencies.pkg-config.complete-public]
module = "complete-public"
usage = "link"
visibility = "public"
[external-dependencies.pkg-config.link-private]
module = "link-private"
usage = "link"
visibility = "link"
)toml"_str },
    };
    auto project = materialize("legacy-consumption"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto loaded = lito::manifest::load_package_manifest(project->root.as_path());
    ASSERT_TRUE(loaded.is_ok());
    ASSERT_EQ(loaded->pkg_config_external_dependencies.len(), usize(3));
    const auto& compile = loaded->pkg_config_external_dependencies[usize {}].consumption;
    EXPECT_TRUE(compile.usage.uses_compile());
    EXPECT_FALSE(compile.usage.uses_link());
    EXPECT_FALSE(compile.is_public);
    const auto& complete = loaded->pkg_config_external_dependencies[usize(1)].consumption;
    EXPECT_TRUE(complete.usage.uses_compile());
    EXPECT_TRUE(complete.usage.uses_link());
    EXPECT_TRUE(complete.is_public);
    const auto& link = loaded->pkg_config_external_dependencies[usize(2)].consumption;
    EXPECT_FALSE(link.usage.uses_compile());
    EXPECT_TRUE(link.usage.uses_link());
    EXPECT_FALSE(link.is_public);
}

TEST_F(PkgConfig, PkgConfigInvalidManifestDocumentsAreRejectedByManifestOwner) {
    struct InvalidManifest {
        ref<str> name;
        ref<str> contents;
    };
    constexpr InvalidManifest manifests[] = {
        { "legacy-pub-mix"_str, R"([package]
name = "pkg-config-legacy-pub-mix"
version = "0.1.0"
[lib]
name = "pkg-config-legacy-pub-mix"
module = "pkg_config_legacy_pub_mix"
archive = "pkg_config_legacy_pub_mix"
[external-dependencies.pkg-config.curl]
module = "libcurl"
visibility = "public"
pub = true
)"_str },
        { "legacy-array-mix"_str, R"([package]
name = "pkg-config-legacy-array-mix"
version = "0.1.0"
[lib]
name = "pkg-config-legacy-array-mix"
module = "pkg_config_legacy_array_mix"
archive = "pkg_config_legacy_array_mix"
[external-dependencies.pkg-config.curl]
module = "libcurl"
visibility = "link"
usage = ["link"]
)"_str },
        { "legacy-dependency"_str, R"([package]
name = "pkg-config-legacy-dependency"
version = "0.1.0"
[lib]
name = "pkg-config-legacy-dependency"
module = "pkg_config_legacy_dependency"
archive = "pkg_config_legacy_dependency"
[dependencies.fixture]
pkg-config = "lito-fixture"
)"_str },
        { "invalid-condition"_str, R"([package]
name = "pkg-config-invalid-condition"
version = "0.1.0"
[lib]
name = "pkg-config-invalid-condition"
module = "pkg_config_invalid_condition"
archive = "pkg_config_invalid_condition"
[external-dependencies.pkg-config.curl]
module = "libcurl"
condition = "feature.qt ||"
)"_str },
        { "path-version"_str, R"([package]
name = "pkg-config-path-version"
version = "0.1.0"
[lib]
name = "pkg-config-path-version"
module = "pkg_config_path_version"
archive = "pkg_config_path_version"
[dependencies.local]
path = "../valid"
version = ">= 1"
)"_str },
        { "selector"_str, R"([package]
name = "pkg-config-selector"
version = "0.1.0"
[lib]
name = "pkg-config-selector"
module = "pkg_config_selector"
archive = "pkg_config_selector"
[external-dependencies.pkg-config.curl]
module = "libcurl"
tag = "v1"
)"_str },
        { "source-mix"_str, R"([package]
name = "pkg-config-source-mix"
version = "0.1.0"
[lib]
name = "pkg-config-source-mix"
module = "pkg_config_source_mix"
archive = "pkg_config_source_mix"
[external-dependencies.pkg-config.curl]
path = "../valid"
module = "libcurl"
)"_str },
        { "static-type"_str, R"([package]
name = "pkg-config-static-type"
version = "0.1.0"
[lib]
name = "pkg-config-static-type"
module = "pkg_config_static_type"
archive = "pkg_config_static_type"
[external-dependencies.pkg-config.curl]
module = "libcurl"
static = "yes"
)"_str },
        { "version"_str, R"([package]
name = "pkg-config-version"
version = "0.1.0"
[lib]
name = "pkg-config-version"
module = "pkg_config_version"
archive = "pkg_config_version"
[external-dependencies.pkg-config.curl]
module = "libcurl"
version = ">> 7.86.0"
)"_str },
        { "usage"_str, R"([package]
name = "pkg-config-usage"
version = "0.1.0"
[lib]
name = "pkg-config-usage"
module = "pkg_config_usage"
archive = "pkg_config_usage"
[external-dependencies.pkg-config.curl]
module = "libcurl"
usage = "runtime"
)"_str },
        { "compile-link-visibility"_str, R"([package]
name = "pkg-config-compile-link-visibility"
version = "0.1.0"
[lib]
name = "pkg-config-compile-link-visibility"
module = "pkg_config_compile_link_visibility"
archive = "pkg_config_compile_link_visibility"
[external-dependencies.pkg-config.curl]
module = "libcurl"
usage = "compile"
visibility = "link"
)"_str },
    };
    for (const auto& manifest : manifests) {
        const ProjectFile files[] = {
            { .path = "lito.toml"_str, .contents = manifest.contents },
        };
        auto project = materialize(manifest.name, files);
        ASSERT_TRUE(project.is_ok());
        auto loaded = lito::manifest::load_manifest_document(project->root.as_path());
        EXPECT_TRUE(loaded.is_err());
    }
}

TEST_F(PkgConfig, PkgConfigFragmentTokenizerPreservesArgumentsWithoutExecutingThem) {
    auto parsed = lito::tools::pkg_config::tokenize_fragments(
        "-I'/path with spaces' -DVALUE=\\\"quoted\\\" '' '$()' ';'"_str);
    ASSERT_TRUE(parsed.is_ok());
    ASSERT_EQ(parsed->len(), usize(5));
    EXPECT_EQ((*parsed)[usize {}].as_str(), "-I/path with spaces"_str);
    EXPECT_EQ((*parsed)[usize(1)].as_str(), "-DVALUE=\"quoted\""_str);
    EXPECT_TRUE((*parsed)[usize(2)].is_empty());
    EXPECT_EQ((*parsed)[usize(3)].as_str(), "$()"_str);
    EXPECT_EQ((*parsed)[usize(4)].as_str(), ";"_str);

    EXPECT_TRUE(lito::tools::pkg_config::tokenize_fragments("'unterminated"_str).is_err());
    EXPECT_TRUE(lito::tools::pkg_config::tokenize_fragments("dangling\\"_str).is_err());

    auto double_quoted = lito::tools::pkg_config::tokenize_fragments("\"double\\literal\""_str);
    ASSERT_TRUE(double_quoted.is_ok());
    ASSERT_EQ(double_quoted->len(), usize(1));
    EXPECT_EQ((*double_quoted)[usize {}].as_str(), "double\\literal"_str);
}

TEST_F(PkgConfig, PkgConfigProviderProducesCompileAndOrderedLinkRequirements) {
    auto parser = lito::make_clang_cpp_argument_parser();
    ASSERT_TRUE(parser.is_ok());
    auto config       = fixture_pkg_config();
    auto declarations = Vec<lito::dependency::PkgConfigExternalDependency>::make();
    declarations.push(versioned_fixture("fixture"_str,
                                        lito::dependency::PkgConfigVersionOperator::GreaterEqual,
                                        "2.0.0"_str,
                                        lito::dependency::PkgConfigQueryMode::Static));
    auto resolved = lito::resolve_external_dependencies(declarations,
                                                        config,
                                                        fixture_cmake(),
                                                        configuration(),
                                                        default_profile(*parser),
                                                        native_platform());
    ASSERT_TRUE(resolved.is_ok());
    ASSERT_EQ(resolved->len(), usize(1));
    EXPECT_EQ((*resolved)[usize {}].version.as_str(), "2.3.4"_str);

    auto compile_arguments =
        parser->parse((*resolved)[usize {}].targets[usize {}].compile_options,
                      (*resolved)[usize {}].targets[usize {}].compile_source.as_str());
    ASSERT_TRUE(compile_arguments.is_ok());
    auto user_include   = false;
    auto system_include = false;
    for (const auto& occurrence : compile_arguments->occurrences) {
        if (! occurrence.argument.is_IncludeDirectory()) continue;
        const auto& include = occurrence.argument.as_IncludeDirectory().directory;
        user_include = user_include || include.kind == lito::cpp::CppIncludeDirectoryKind::User;
        system_include =
            system_include || include.kind == lito::cpp::CppIncludeDirectoryKind::System;
    }
    EXPECT_TRUE(user_include);
    EXPECT_TRUE(system_include);

    auto repeat_count = usize {};
    auto has_private  = false;
    for (const auto& token : (*resolved)[usize {}].link_arguments.tokens) {
        if (token.as_str() == "-lrepeat"_str) ++repeat_count;
        if (token.as_str() == "-llito_private"_str) has_private = true;
    }
    EXPECT_EQ(repeat_count, usize(2));
    EXPECT_TRUE(has_private);
    EXPECT_TRUE((*resolved)[usize {}].link_requirements.posix_threads);
    ASSERT_EQ((*resolved)[usize {}].link_requirements.system_libraries.len(), usize(1));
    for (const auto& token : (*resolved)[usize {}].link_arguments.tokens) {
        EXPECT_NE(token.as_str(), "-pthread"_str);
        EXPECT_NE(token.as_str(), "-ldl"_str);
    }

    declarations[usize {}].requirement.mode = lito::dependency::PkgConfigQueryMode::Shared;
    auto shared = lito::resolve_external_dependencies(declarations,
                                                      config,
                                                      fixture_cmake(),
                                                      configuration(),
                                                      default_profile(*parser),
                                                      native_platform());
    ASSERT_TRUE(shared.is_ok());
    for (const auto& token : (*shared)[usize {}].link_arguments.tokens) {
        EXPECT_NE(token.as_str(), "-llito_private"_str);
    }

    declarations[usize {}].consumption.usage = lito::dependency::DependencyUsage::compile_only();
    auto compile_only = lito::resolve_external_dependencies(declarations,
                                                            config,
                                                            fixture_cmake(),
                                                            configuration(),
                                                            default_profile(*parser),
                                                            native_platform());
    ASSERT_TRUE(compile_only.is_ok());
    EXPECT_FALSE((*compile_only)[usize {}].targets[usize {}].compile_options.is_empty());
    EXPECT_TRUE((*compile_only)[usize {}].link_arguments.tokens.is_empty());
    EXPECT_TRUE((*compile_only)[usize {}].link_requirements.system_libraries.is_empty());
    EXPECT_FALSE((*compile_only)[usize {}].link_requirements.posix_threads);

    declarations[usize {}].consumption.usage = lito::dependency::DependencyUsage::link_only();
    auto link_only = lito::resolve_external_dependencies(declarations,
                                                         config,
                                                         fixture_cmake(),
                                                         configuration(),
                                                         default_profile(*parser),
                                                         native_platform());
    ASSERT_TRUE(link_only.is_ok());
    EXPECT_TRUE((*link_only)[usize {}].targets[usize {}].compile_options.is_empty());
    EXPECT_FALSE((*link_only)[usize {}].link_arguments.tokens.is_empty());
}

TEST_F(PkgConfig, PkgConfigProviderSupportsVersionOperatorsAndReportsDependencyContext) {
    auto parser = lito::make_clang_cpp_argument_parser();
    ASSERT_TRUE(parser.is_ok());
    auto config       = fixture_pkg_config();
    auto declarations = Vec<lito::dependency::PkgConfigExternalDependency>::make();
    declarations.push(versioned_fixture(
        "equal"_str, lito::dependency::PkgConfigVersionOperator::Equal, "2.3.4"_str));
    declarations.push(versioned_fixture(
        "less"_str, lito::dependency::PkgConfigVersionOperator::Less, "3.0.0"_str));
    declarations.push(versioned_fixture(
        "greater"_str, lito::dependency::PkgConfigVersionOperator::Greater, "2.0.0"_str));
    declarations.push(versioned_fixture(
        "less-equal"_str, lito::dependency::PkgConfigVersionOperator::LessEqual, "2.3.4"_str));
    declarations.push(versioned_fixture("greater-equal"_str,
                                        lito::dependency::PkgConfigVersionOperator::GreaterEqual,
                                        "2.3.4"_str));
    auto resolved = lito::resolve_external_dependencies(declarations,
                                                        config,
                                                        fixture_cmake(),
                                                        configuration(),
                                                        default_profile(*parser),
                                                        native_platform());
    ASSERT_TRUE(resolved.is_ok());
    EXPECT_EQ(resolved->len(), usize(5));

    auto incompatible = Vec<lito::dependency::PkgConfigExternalDependency>::make();
    incompatible.push(versioned_fixture(
        "incompatible"_str, lito::dependency::PkgConfigVersionOperator::Greater, "99.0.0"_str));
    auto failed = lito::resolve_external_dependencies(incompatible,
                                                      config,
                                                      fixture_cmake(),
                                                      configuration(),
                                                      default_profile(*parser),
                                                      native_platform());
    ASSERT_TRUE(failed.is_err());
    auto error = rstd::move(failed).unwrap_err();
    ASSERT_TRUE(error.is_Provider());
    EXPECT_TRUE(error_chain_text(error).as_str().contains("incompatible"_str));
    EXPECT_TRUE(error_chain_text(error).as_str().contains("lito-fixture"_str));
}

TEST_F(PkgConfig, PkgConfigProviderFailsClosedForCrossTargetsAndMissingInputs) {
    auto parser = lito::make_clang_cpp_argument_parser();
    ASSERT_TRUE(parser.is_ok());
    auto config       = fixture_pkg_config();
    auto declarations = Vec<lito::dependency::PkgConfigExternalDependency>::make();
    declarations.push(versioned_fixture(
        "fixture"_str, lito::dependency::PkgConfigVersionOperator::GreaterEqual, "2.0.0"_str));

    auto implicit_cross =
        lito::resolve_external_dependencies(declarations,
                                            config,
                                            fixture_cmake(),
                                            configuration(),
                                            default_profile(*parser),
                                            explicit_platform("aarch64-unknown-linux-gnu"_str));
    EXPECT_TRUE(implicit_cross.is_err());

    config.target_configured = true;
    auto explicit_cross =
        lito::resolve_external_dependencies(declarations,
                                            config,
                                            fixture_cmake(),
                                            configuration(),
                                            default_profile(*parser),
                                            explicit_platform("aarch64-unknown-linux-gnu"_str));
    EXPECT_TRUE(explicit_cross.is_ok());

    config.executable     = rstd::path::PathBuf::from("lito-missing-pkg-config-provider"_str);
    auto missing_provider = lito::resolve_external_dependencies(declarations,
                                                                config,
                                                                fixture_cmake(),
                                                                configuration(),
                                                                default_profile(*parser),
                                                                native_platform());
    ASSERT_TRUE(missing_provider.is_err());
    auto provider_error = rstd::move(missing_provider).unwrap_err();
    EXPECT_TRUE(error_chain_text(provider_error).as_str().contains("fixture"_str));
    EXPECT_TRUE(error_chain_text(provider_error).as_str().contains("lito-fixture"_str));

    config                                    = fixture_pkg_config();
    declarations[usize {}].alias              = "missing-module"_Str;
    declarations[usize {}].requirement.module = "lito-module-does-not-exist"_Str;
    auto missing_module = lito::resolve_external_dependencies(declarations,
                                                              config,
                                                              fixture_cmake(),
                                                              configuration(),
                                                              default_profile(*parser),
                                                              native_platform());
    ASSERT_TRUE(missing_module.is_err());
    auto module_error = rstd::move(missing_module).unwrap_err();
    ASSERT_TRUE(module_error.is_Provider());
    EXPECT_TRUE(error_chain_text(module_error).as_str().contains("missing-module"_str));
    EXPECT_TRUE(error_chain_text(module_error).as_str().contains("lito-module-does-not-exist"_str));
}

TEST_F(PkgConfig, PkgConfigProviderCachesEquivalentQueriesWithinResolution) {
#if defined(_WIN32)
    GTEST_SKIP() << "the counting provider fixture is a POSIX shell executable";
#endif
    auto parser = lito::make_clang_cpp_argument_parser();
    ASSERT_TRUE(parser.is_ok());
    auto directory = cache_root("pkg-config-counting-provider"_str);
    ASSERT_TRUE(rstd::fs::create_dir_all(directory.as_path()).is_ok());
    auto config = lito::dependency::PkgConfigProviderConfig {
        .executable        = source_root("pkg-config-provider"_str)
                                 .join(PathBuf::from("counting-provider"_str).as_path()),
        .sysroot           = Some(directory.clone()),
        .target_configured = true,
    };
    auto declarations = Vec<lito::dependency::PkgConfigExternalDependency>::make();
    declarations.push(versioned_fixture(
        "first"_str, lito::dependency::PkgConfigVersionOperator::GreaterEqual, "1.0.0"_str));
    declarations.push(versioned_fixture(
        "second"_str, lito::dependency::PkgConfigVersionOperator::GreaterEqual, "1.0.0"_str));
    auto resolved = lito::resolve_external_dependencies(declarations,
                                                        config,
                                                        fixture_cmake(),
                                                        configuration(),
                                                        default_profile(*parser),
                                                        native_platform());
    ASSERT_TRUE(resolved.is_ok());
    ASSERT_EQ(resolved->len(), usize(2));
    auto expected = strings(
        "-Wl,--push-state,--as-needed"_str, "-llito_counting_provider"_str, "-Wl,--pop-state"_str);
    for (const auto& dependency : *resolved) {
        EXPECT_TRUE(dependency.link_arguments.tokens == expected);
        const auto& paths = dependency.link_requirements.runtime_search_paths;
        ASSERT_EQ(paths.len(), usize(1));
        EXPECT_EQ(paths[usize {}].path.as_str(), "/opt/provider/lib"_str);
    }
    auto count = rstd::fs::read_to_string(
        directory.join(rstd::path::PathBuf::from("provider-count"_str).as_path()).as_path());
    ASSERT_TRUE(count.is_ok());
    EXPECT_EQ(count->as_str(), "4\n"_str);
}
