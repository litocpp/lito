#include <rstd/test/gtest.hpp>

import rstd;
import lito.tools;
import rstd.test;
import lito.core;
import lito.cpp;
import lito.system;
import lito.tools.cmake;
import lito.toolchain;
import lito.driver;
import lito.test.support;

using namespace rstd::prelude;
using namespace lito::system;
using namespace rstd::literals;
using namespace lito_test;
using PathBuf = rstd::path::PathBuf;

constexpr auto removed_scanner_config        = "[toolchain]\nscanner = \"clang-scan-deps\"\n"_str;
constexpr auto toolchain_config              = R"toml([toolchain]
cc = "custom-cc"
cxx = "custom-cxx"
ld = "lld"
ar = "custom-ar"
os = "windows"
arch = "x86_64"
stdlib = "libstdc++"
stdlib-runtime = "dynamic"

[tools]
cargo = "custom-cargo"
cmake = "custom-cmake"
tar = "custom-tar"
bsdtar = "custom-bsdtar"
clang-format = "custom-format"
curl = "custom-curl"
git = "custom-git"
pkg-config = "custom-pkg-config"
strip = "custom-strip"
)toml"_str;
constexpr auto toolchain_legacy_config       = "[toolchain]\ncompiler = \"custom-cxx\"\n"_str;
constexpr auto environment_valid_config      = "[environment]\nappend-path = [\".\", \"..\"]\n"_str;
constexpr auto environment_empty_config      = "[environment]\nappend-path = []\n"_str;
constexpr auto lock_local_config             = "[lock]\npath = \".lito/lito.lock\"\n"_str;
constexpr auto lock_missing_path_config      = "[lock]\n"_str;
constexpr auto pkg_config_config             = R"toml([tools.pkg-config]
executable = "custom-pkg-config"
search-path = ["."]
library-path = ["."]
sysroot = "."
)toml"_str;
constexpr auto cargo_config                  = R"toml([tools.cargo]
executable = "custom-cargo"
offline = true
)toml"_str;
constexpr auto pkg_config_search_only_config = "[tools.pkg-config]\nsearch-path = [\".\"]\n"_str;
constexpr auto cmake_config                  = R"toml([tools.cmake]
executable = "custom-cmake"
generator = "Unix Makefiles"
search-path = ["."]
)toml"_str;
constexpr auto cmake_override_config         = R"toml([tools.cmake.overrides.Eigen3]
source = "installed"
)toml"_str;

class Config : public ProjectFixture {
protected:
    auto config(ref<str> name, ref<str> contents)
        -> lito::source::SourceTreeResult<lito::source::SourceMaterialization> {
        const ProjectFile files[] = {
            { ".lito/config.toml"_str, contents },
        };
        return materialize(name, files);
    }

    auto empty_project(ref<str> name)
        -> lito::source::SourceTreeResult<lito::source::SourceMaterialization> {
        auto tree = lito::source::SourceTree::make();
        return materialize(name, tree);
    }
};

TEST(Config, BuildOptionClonePreservesOrderAndOwnership) {
    auto original = lito::config::ProjectBuildOptions {};
    original.cpp.push(lito::config::BuildOptionInput {
        .arguments = strings("-Wall"_str, "-Wextra"_str), .source = "first"_Str });
    original.cpp.push(
        lito::config::BuildOptionInput { .arguments = strings("-O2"_str), .source = "second"_Str });
    original.linker.push(
        lito::config::BuildOptionInput { .arguments = strings("-s"_str), .source = "link"_Str });
    auto copied                                = original.clone();
    original.cpp[usize {}].arguments[usize {}] = "changed"_Str;
    original.cpp[usize(1)].source              = "changed"_Str;
    original.linker[usize {}].arguments.clear();
    ASSERT_EQ(copied.cpp.len(), usize(2));
    ASSERT_EQ(copied.cpp[usize {}].arguments.len(), usize(2));
    EXPECT_EQ(copied.cpp[usize {}].arguments[usize {}], "-Wall"_str);
    EXPECT_EQ(copied.cpp[usize {}].arguments[usize(1)], "-Wextra"_str);
    EXPECT_EQ(copied.cpp[usize {}].source, "first"_str);
    EXPECT_EQ(copied.cpp[usize(1)].source, "second"_str);
    EXPECT_TRUE(copied.c.is_empty());
    ASSERT_EQ(copied.linker.len(), usize(1));
    ASSERT_EQ(copied.linker[usize {}].arguments.len(), usize(1));
    EXPECT_EQ(copied.linker[usize {}].arguments[usize {}], "-s"_str);
}

TEST_F(Config, PackageFeaturesDecodeAsOwnedRequests) {
    auto project = config("package-features"_str, R"toml([packages.luato]
features = ["vendored", "vendored"]
[packages.sqlito]
features = []
[packages.unused]
)toml"_str);
    ASSERT_TRUE(project.is_ok());
    auto loaded = lito::config::load_project_config(project->root.as_path());
    ASSERT_TRUE(loaded.is_ok());
    ASSERT_EQ(loaded->package_features.len(), usize(1));
    const auto& request = loaded->package_features[usize {}];
    EXPECT_EQ(request.package.as_str(), "luato"_str);
    ASSERT_EQ(request.features.len(), usize(1));
    EXPECT_EQ(request.features[usize {}].as_str(), "vendored"_str);
    EXPECT_EQ(request.source.as_str(), "config.packages.luato.features"_str);
    auto selection       = lito::package::FeatureSelection {};
    selection.configured = rstd::move(loaded->package_features);
    auto copied          = selection.clone();
    selection.configured[usize {}].features.clear();
    selection.configured[usize {}].source = "changed"_Str;
    EXPECT_EQ(copied.configured[usize {}].features.len(), usize(1));
    EXPECT_EQ(copied.configured[usize {}].source.as_str(), "config.packages.luato.features"_str);
}

TEST_F(Config, InvalidPackageFeaturesReportTheirConfigurationPath) {
    struct Case {
        ref<str> contents;
        ref<str> path;
    };
    const Case cases[] = {
        { "packages = []"_str, "$.packages"_str },
        { "[packages]\nluato = []"_str, "$.packages.luato"_str },
        { "[packages.luato]\nfeatures = 'vendored'"_str, "$.packages.luato.features"_str },
        { "[packages.luato]\nfeatures = [false]"_str, "$.packages.luato.features[0]"_str },
        { "[packages.luato]\nfeatures = ['']"_str, "$.packages.luato.features[0]"_str },
        { "[packages.luato]\nfeatures = ['luato/vendored']"_str,
          "$.packages.luato.features[0]"_str },
        { "[packages.luato]\nfeatures = ['a,b']"_str, "$.packages.luato.features[0]"_str },
        { "[packages.luato]\nfeatures = ['a b']"_str, "$.packages.luato.features[0]"_str },
        { "[packages.luato]\ndefault-features = false"_str,
          "$.packages.luato.default-features"_str },
        { "[packages.'bad/name']\nfeatures = ['vendored']"_str, "bad/name"_str },
    };
    auto index = usize {};
    for (const auto& item : cases) {
        auto project =
            config(rstd::format("package-features-invalid-{}", index++).as_str(), item.contents);
        ASSERT_TRUE(project.is_ok());
        auto loaded = lito::config::load_project_config(project->root.as_path());
        ASSERT_TRUE(loaded.is_err());
        EXPECT_TRUE(error_chain_text(loaded.unwrap_err()).as_str().contains(item.path));
    }
}

TEST_F(Config, PackageFeatureLayersReplaceArraysAndPreserveOtherPackages) {
    const ProjectFile files[] = {
        { "lito-config.toml"_str, R"toml([packages.luato]
features = ["shared", "extra"]
[packages.sqlito]
features = ["vendored"]
)toml"_str },
        { ".lito/config.toml"_str, "[packages.luato]\nfeatures = ['local']\n"_str },
    };
    auto project = materialize("package-features-layers"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto loaded = lito::config::load_project_config(project->root.as_path());
    ASSERT_TRUE(loaded.is_ok());
    ASSERT_EQ(loaded->package_features.len(), usize(2));
    EXPECT_EQ(loaded->package_features[usize {}].package.as_str(), "luato"_str);
    ASSERT_EQ(loaded->package_features[usize {}].features.len(), usize(1));
    EXPECT_EQ(loaded->package_features[usize {}].features[usize {}].as_str(), "local"_str);
    EXPECT_EQ(loaded->package_features[usize(1)].package.as_str(), "sqlito"_str);
    auto shared = lito::config::load_project_config(project->root.as_path(),
                                                    lito::config::ConfigLoadMode::LocalDisabled);
    ASSERT_TRUE(shared.is_ok());
    ASSERT_EQ(shared->package_features[usize {}].features.len(), usize(2));
    EXPECT_EQ(shared->package_features[usize {}].features[usize {}].as_str(), "shared"_str);
    auto cleared = lito::config::load_project_config(
        project->root.as_path(),
        lito::config::ProjectConfigRequest {
            .overrides = strings("packages.luato.features=[]"_str),
        });
    ASSERT_TRUE(cleared.is_ok());
    ASSERT_EQ(cleared->package_features.len(), usize(1));
    EXPECT_EQ(cleared->package_features[usize {}].package.as_str(), "sqlito"_str);
    auto invoked = lito::config::load_project_config(
        project->root.as_path(),
        lito::config::ProjectConfigRequest {
            .mode      = lito::config::ConfigLoadMode::LocalDisabled,
            .overrides = strings("packages.luato.features=['invocation']"_str),
        });
    ASSERT_TRUE(invoked.is_ok());
    ASSERT_EQ(invoked->package_features[usize {}].features.len(), usize(1));
    EXPECT_EQ(invoked->package_features[usize {}].features[usize {}].as_str(), "invocation"_str);
}

TEST_F(Config, InstallRunpathOverridesUseProfileInheritanceAndConfigPrecedence) {
    const ProjectFile files[] = {
        { "lito.toml"_str, R"toml([package]
name = "fixture-runpath-override"
version = "0.1.0"

[[bin]]
name = "fixture-runpath-override"
link-stdlib = false
sources = ["main.cpp"]

[profile.release]
runpath = ["/opt/manifest"]

[profile.ship]
inherits = "release"
)toml"_str },
        { "main.cpp"_str, "int main() { return 0; }\n"_str },
        { "lito-config.toml"_str, R"toml([profile.release]
runpath = ["/opt/shared"]
[profile.debug]
runpath = ["/opt/debug"]
[profile.unknown]
runpath = ["/opt/unknown"]
)toml"_str },
        { ".lito/config.toml"_str, "[profile.release]\nrunpath = ['/opt/local']\n"_str },
    };
    auto project = materialize("install-runpath-override"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto graph = lito::package::resolve_package_graph(project->root.as_path());
    ASSERT_TRUE(graph.is_ok());
    auto root = project->root.as_path();

    auto local = lito::config::load_project_config(root);
    ASSERT_TRUE(local.is_ok());
    auto options   = local->build_options.clone();
    auto inherited = lito::manifest::resolve_build_profile(
        graph->profile, build_profile("ship"_str), options.profile_runpaths);
    ASSERT_TRUE(inherited.is_ok() && inherited->runpath.is_some());
    ASSERT_EQ(inherited->runpath->paths().len(), usize(1));
    EXPECT_EQ(inherited->runpath->paths()[usize {}], "/opt/local"_str);

    auto shared =
        lito::config::load_project_config(root, lito::config::ConfigLoadMode::LocalDisabled);
    ASSERT_TRUE(shared.is_ok());
    auto shared_profile = lito::manifest::resolve_build_profile(
        graph->profile, build_profile("ship"_str), shared->build_options.profile_runpaths);
    ASSERT_TRUE(shared_profile.is_ok() && shared_profile->runpath.is_some());
    ASSERT_EQ(shared_profile->runpath->paths().len(), usize(1));
    EXPECT_EQ(shared_profile->runpath->paths()[usize {}], "/opt/shared"_str);

    auto debug = lito::manifest::resolve_build_profile(
        graph->profile, build_profile("debug"_str), shared->build_options.profile_runpaths);
    ASSERT_TRUE(debug.is_ok() && debug->runpath.is_some());
    ASSERT_EQ(debug->runpath->paths().len(), usize(1));
    EXPECT_EQ(debug->runpath->paths()[usize {}], "/opt/debug"_str);
    EXPECT_TRUE(lito::manifest::resolve_build_profile(graph->profile,
                                                      build_profile("unknown"_str),
                                                      shared->build_options.profile_runpaths)
                    .is_err());

    auto cleared =
        lito::config::load_project_config(root,
                                          lito::config::ProjectConfigRequest {
                                              .overrides = strings("profile.ship.runpath=[]"_str),
                                          });
    ASSERT_TRUE(cleared.is_ok());
    auto cleared_profile = lito::manifest::resolve_build_profile(
        graph->profile, build_profile("ship"_str), cleared->build_options.profile_runpaths);
    ASSERT_TRUE(cleared_profile.is_ok() && cleared_profile->runpath.is_some());
    EXPECT_TRUE(cleared_profile->runpath->paths().is_empty());
}

TEST_F(Config, InstallRunpathRejectsInvalidEntries) {
    const ref<str> invalid[] = {
        "''"_str,
        "'relative/lib'"_str,
        "'$ORIGIN_extra'"_str,
        "'/opt/path:/opt/other'"_str,
        R"toml("/opt/\u0000lib")toml"_str,
    };
    auto index = usize {};
    for (auto item : invalid) {
        auto name     = rstd::format("invalid-install-runpath-{}", index++);
        auto contents = rstd::format("[profile.release]\nrunpath = [{}]\n", item);
        auto project  = config(name.as_str(), contents.as_str());
        ASSERT_TRUE(project.is_ok());
        auto result = lito::config::load_project_config(project->root.as_path());
        ASSERT_TRUE(result.is_err());
        EXPECT_TRUE(error_chain_text(result.unwrap_err()).as_str().contains("runpath"_str));
    }
}

TEST_F(Config, PersistedPackageFeaturesValidateBeforeWriting) {
    auto project = empty_project("package-features-persisted"_str);
    ASSERT_TRUE(project.is_ok());
    auto root = project->root.as_path();
    ASSERT_TRUE(
        lito::config::set_persisted_config(root, "packages.luato.features"_str, "['vendored']"_str)
            .is_ok());
    EXPECT_TRUE(
        lito::config::set_persisted_config(root, "packages.luato.features"_str, "['bad/name']"_str)
            .is_err());
    auto query = lito::config::get_persisted_config(root, Some("packages.luato.features"_Str));
    ASSERT_TRUE(query.is_ok());
    EXPECT_TRUE(query->output.as_str().contains("vendored"_str));
    auto loaded = lito::config::load_project_config(root);
    ASSERT_TRUE(loaded.is_ok());
    ASSERT_EQ(loaded->package_features.len(), usize(1));
    EXPECT_TRUE(lito::config::unset_persisted_config(root, "packages.luato.features"_str).is_ok());
    auto unset = lito::config::load_project_config(root);
    ASSERT_TRUE(unset.is_ok());
    EXPECT_TRUE(unset->package_features.is_empty());
    auto host = config("package-features-host"_str, "[packages.luato]\nfeatures = false\n"_str);
    ASSERT_TRUE(host.is_ok());
    EXPECT_TRUE(lito::config::load_host_tool_command_config(host->root.as_path(), {}).is_ok());
    EXPECT_TRUE(lito::config::load_project_config(host->root.as_path()).is_err());
}

TEST_F(Config, RemovedConfigFieldsAreRejectedByConfigOwner) {
    struct RemovedField {
        ref<str> name;
        ref<str> contents;
    };
    constexpr RemovedField fields[] = {
        { "removed-scanner"_str, removed_scanner_config },
        { "removed-toolchain-format"_str, "[toolchain]\nformat = \"clang-format\"\n"_str },
        { "removed-toolchain-strip"_str, "[toolchain]\nstrip = \"llvm-strip\"\n"_str },
        { "removed-cmake"_str, "[cmake]\ngenerator = \"Ninja\"\n"_str },
        { "removed-pkg-config"_str, "[pkg-config]\nsearch-path = []\n"_str },
    };
    for (const auto& field : fields) {
        auto project = config(field.name, field.contents);
        ASSERT_TRUE(project.is_ok());
        auto loaded = lito::config::load_project_config(project->root.as_path());
        EXPECT_TRUE(loaded.is_err());
    }
}

TEST_F(Config, InvalidHostToolProviderConfigurationReportsTheNestedKey) {
    struct ConfigCase {
        ref<str> name;
        ref<str> contents;
        ref<str> expected;
    };
    constexpr ConfigCase cases[] = {
        { "integer-cmake"_str,
          "[tools]\ncmake = 7\n"_str,
          "type mismatch: expected map, found signed integer at $.tools.cmake"_str },
        { "array-pkg-config"_str,
          "[tools]\npkg-config = []\n"_str,
          "type mismatch: expected map, found sequence at $.tools.pkg-config"_str },
        { "empty-cmake-executable"_str,
          "[tools.cmake]\nexecutable = \"\"\n"_str,
          "invalid value: executable must not be empty at $.tools.cmake.executable"_str },
        { "unknown-pkg-config-field"_str,
          "[tools.pkg-config]\nargs = []\n"_str,
          "unknown field: args at $.tools.pkg-config.args"_str },
        { "invalid-cargo-offline"_str,
          "[tools.cargo]\noffline = \"yes\"\n"_str,
          "type mismatch: expected boolean, found string at $.tools.cargo.offline"_str },
    };
    for (const auto& item : cases) {
        SCOPED_TRACE(item.name);
        auto project = config(item.name, item.contents);
        ASSERT_TRUE(project.is_ok());
        auto loaded = lito::config::load_project_config(project->root.as_path());
        ASSERT_TRUE(loaded.is_err());
        auto error = rstd::move(loaded).unwrap_err();
        EXPECT_TRUE(error_chain_text(error).as_str().contains(item.expected));
    }
}

TEST_F(Config, CargoProviderConfigurationControlsOfflineMode) {
    auto project = config("cargo-provider"_str, cargo_config);
    ASSERT_TRUE(project.is_ok());
    auto loaded = lito::config::load_project_config(project->root.as_path());
    ASSERT_TRUE(loaded.is_ok());
    EXPECT_EQ(loaded->tools.cargo.as_path(), PathBuf::from("custom-cargo"_str).as_path());
    EXPECT_TRUE(loaded->tools.explicitly_configured(lito::tools::Tool::Cargo));
    EXPECT_TRUE(loaded->cargo.offline);

    auto shorthand =
        config("cargo-provider-shorthand"_str, "[tools]\ncargo = \"shorthand-cargo\"\n"_str);
    ASSERT_TRUE(shorthand.is_ok());
    auto shorthand_loaded = lito::config::load_project_config(shorthand->root.as_path());
    ASSERT_TRUE(shorthand_loaded.is_ok());
    EXPECT_EQ(shorthand_loaded->tools.cargo.as_path(),
              PathBuf::from("shorthand-cargo"_str).as_path());
    EXPECT_FALSE(shorthand_loaded->cargo.offline);
}

TEST_F(Config, ToolchainAndToolsConfigurationUseCommandLineNames) {
    auto project = config("toolchain"_str, toolchain_config);
    ASSERT_TRUE(project.is_ok());
    auto loaded = lito::config::load_project_config(project->root.as_path());
    ASSERT_TRUE(loaded.is_ok());
    EXPECT_EQ(loaded->toolchain.cc.as_path(), PathBuf::from("custom-cc"_str).as_path());
    EXPECT_EQ(loaded->toolchain.cxx.as_path(), PathBuf::from("custom-cxx"_str).as_path());
    EXPECT_EQ(loaded->toolchain.ld.as_path(), PathBuf::from("lld"_str).as_path());
    EXPECT_EQ(loaded->toolchain.ar.as_path(), PathBuf::from("custom-ar"_str).as_path());
    EXPECT_EQ(loaded->tools.cargo.as_path(), PathBuf::from("custom-cargo"_str).as_path());
    EXPECT_EQ(loaded->tools.cmake.as_path(), PathBuf::from("custom-cmake"_str).as_path());
    EXPECT_EQ(loaded->tools.tar.as_path(), PathBuf::from("custom-tar"_str).as_path());
    EXPECT_EQ(loaded->tools.bsdtar.as_path(), PathBuf::from("custom-bsdtar"_str).as_path());
    EXPECT_EQ(loaded->tools.clang_format.as_path(), PathBuf::from("custom-format"_str).as_path());
    EXPECT_EQ(loaded->tools.curl.as_path(), PathBuf::from("custom-curl"_str).as_path());
    EXPECT_EQ(loaded->tools.git.as_path(), PathBuf::from("custom-git"_str).as_path());
    EXPECT_EQ(loaded->tools.pkg_config.as_path(), PathBuf::from("custom-pkg-config"_str).as_path());
    EXPECT_EQ(loaded->tools.strip.as_path(), PathBuf::from("custom-strip"_str).as_path());
    ASSERT_TRUE(loaded->toolchain.target.is_Config());
    EXPECT_EQ(loaded->toolchain.target.as_Config().os.as_str(), "windows"_str);
    EXPECT_EQ(loaded->toolchain.target.as_Config().architecture,
              lito::system::Architecture::X86_64);
    EXPECT_TRUE(loaded->tools.explicitly_configured(lito::tools::Tool::Cargo));
    EXPECT_TRUE(loaded->tools.explicitly_configured(lito::tools::Tool::CMake));
    EXPECT_TRUE(loaded->tools.explicitly_configured(lito::tools::Tool::PkgConfig));
    EXPECT_EQ(loaded->standard_library, lito::config::StandardLibrarySelection::Libstdcxx);
    EXPECT_EQ(loaded->standard_library_runtime, lito::config::StandardLibraryRuntime::Dynamic);

    auto legacy_project = config("toolchain-legacy"_str, toolchain_legacy_config);
    ASSERT_TRUE(legacy_project.is_ok());
    auto legacy = lito::config::load_project_config(legacy_project->root.as_path());
    EXPECT_TRUE(legacy.is_err());

    auto default_project = empty_project("defaults"_str);
    ASSERT_TRUE(default_project.is_ok());
    auto defaults = lito::config::load_project_config(default_project->root.as_path());
    ASSERT_TRUE(defaults.is_ok());
    EXPECT_EQ(defaults->standard_library, lito::config::StandardLibrarySelection::Auto);
    EXPECT_EQ(defaults->standard_library_runtime, lito::config::StandardLibraryRuntime::Dynamic);
    EXPECT_EQ(defaults->toolchain.ld.as_path(), PathBuf::from("lld"_str).as_path());
    EXPECT_EQ(defaults->tools.cargo.as_path(), PathBuf::from("cargo"_str).as_path());
    EXPECT_EQ(defaults->tools.cmake.as_path(), PathBuf::from("cmake"_str).as_path());
    EXPECT_EQ(defaults->tools.pkg_config.as_path(), PathBuf::from("pkg-config"_str).as_path());
    EXPECT_EQ(defaults->cmake.generator.as_str(), "Ninja"_str);
    EXPECT_FALSE(defaults->cargo.offline);
    EXPECT_FALSE(defaults->tools.explicitly_configured(lito::tools::Tool::Cargo));
    EXPECT_FALSE(defaults->tools.explicitly_configured(lito::tools::Tool::CMake));
    EXPECT_FALSE(defaults->tools.explicitly_configured(lito::tools::Tool::PkgConfig));

    auto automatic_project = config("toolchain-auto"_str, "[toolchain]\nstdlib = \"auto\"\n"_str);
    ASSERT_TRUE(automatic_project.is_ok());
    auto automatic = lito::config::load_project_config(automatic_project->root.as_path());
    ASSERT_TRUE(automatic.is_ok());
    EXPECT_EQ(automatic->standard_library, lito::config::StandardLibrarySelection::Auto);

    auto unsupported_linker =
        config("unsupported-linker"_str, "[toolchain]\nld = \"ld.lld\"\n"_str);
    ASSERT_TRUE(unsupported_linker.is_ok());
    auto unsupported = lito::config::load_project_config(unsupported_linker->root.as_path());
    ASSERT_TRUE(unsupported.is_err());
    EXPECT_TRUE(error_chain_text(unsupported.unwrap_err())
                    .as_str()
                    .contains("must be 'lld' or an absolute path to LLD"_str));
}

TEST_F(Config, ToolchainOperatingSystemAndArchitectureAreConfiguredTogether) {
    struct ConfigCase {
        ref<str> name;
        ref<str> contents;
        ref<str> expected;
    };
    constexpr ConfigCase cases[] = {
        { "missing-arch"_str,
          "[toolchain]\nos = \"linux\"\n"_str,
          "must be configured together with toolchain.os at $.toolchain.arch"_str },
        { "missing-os"_str,
          "[toolchain]\narch = \"x86_64\"\n"_str,
          "must be configured together with toolchain.arch at $.toolchain.os"_str },
        { "invalid-os"_str,
          "[toolchain]\nos = \"plan9\"\narch = \"x86_64\"\n"_str,
          "must be 'unknown' or one of 'linux', 'android', 'macos', 'windows', 'freebsd', "
          "'netbsd', 'openbsd' "
          "at "
          "$.toolchain.os"_str },
        { "architecture-alias"_str,
          "[toolchain]\nos = \"linux\"\narch = \"amd64\"\n"_str,
          "is not a canonical Clang architecture name"_str },
    };
    for (const auto& item : cases) {
        SCOPED_TRACE(item.name);
        auto project = config(item.name, item.contents);
        ASSERT_TRUE(project.is_ok());
        auto loaded = lito::config::load_project_config(project->root.as_path());
        ASSERT_TRUE(loaded.is_err());
        EXPECT_TRUE(error_chain_text(loaded.unwrap_err()).as_str().contains(item.expected));
    }
}

TEST_F(Config, BareWasmTargetAndProcessorConfigurationAreTyped) {
    auto project = config("bare-wasm-target"_str, R"toml([toolchain]
arch = "wasm32"
vendor = "unknown"
os = "unknown"
env = "unknown"
stdlib = "libc++"

[toolchain.wasm]
entry = "none"
export-memory = false
processor = "wasmto-bindgen"
)toml"_str);
    ASSERT_TRUE(project.is_ok());
    auto loaded = lito::config::load_project_config(project->root.as_path());
    ASSERT_TRUE(loaded.is_ok());
    ASSERT_TRUE(loaded->toolchain.target.is_Config());
    const auto& target = loaded->toolchain.target.as_Config();
    EXPECT_EQ(target.architecture, lito::system::Architecture::Wasm32);
    EXPECT_EQ(target.os.as_str(), "unknown"_str);
    ASSERT_TRUE(target.vendor.is_some());
    EXPECT_EQ(target.vendor->as_str(), "unknown"_str);
    ASSERT_TRUE(target.environment.is_some());
    EXPECT_EQ(target.environment->as_str(), "unknown"_str);
    ASSERT_TRUE(loaded->toolchain.wasm.is_some());
    EXPECT_EQ(loaded->toolchain.wasm->entry, lito::config::WasmEntry::None);
    EXPECT_FALSE(loaded->toolchain.wasm->export_memory);
    ASSERT_TRUE(loaded->toolchain.wasm->processor.is_some());
    EXPECT_EQ(loaded->toolchain.wasm->processor->as_str(), "wasmto-bindgen"_str);

    constexpr ref<str> invalid[] = {
        "[toolchain]\nvendor = \"unknown\"\n"_str,
        "[toolchain]\nenv = \"gnu\"\n"_str,
        "[toolchain]\narch = \"wasm32\"\nos = \"unknown\"\n"
        "[toolchain.wasm]\nentry = \"start\"\n"_str,
        "[toolchain]\narch = \"wasm32\"\nos = \"unknown\"\n"
        "[toolchain.wasm]\nprocessor = \"Invalid Name\"\n"_str,
        "[toolchain.wasm]\nunknown = true\n"_str,
    };
    auto index = usize {};
    for (const auto contents : invalid) {
        auto invalid_project =
            config(rstd::format("bare-wasm-invalid-{}", index).as_str(), contents);
        ASSERT_TRUE(invalid_project.is_ok());
        EXPECT_TRUE(lito::config::load_project_config(invalid_project->root.as_path()).is_err());
        ++index;
    }
}

TEST_F(Config, LlvmAndTargetSdkAreIndependentSelections) {
    auto project = config("llvm-sdk"_str, R"toml([toolchain.llvm]
version = "22.1.8"
[toolchain.sdk]
kind = "windows"
path = "/opt/windows"
)toml"_str);
    ASSERT_TRUE(project.is_ok());
    auto loaded = lito::config::load_project_config(project->root.as_path());
    ASSERT_TRUE(loaded.is_ok());
    ASSERT_TRUE(loaded->llvm.is_some() && loaded->llvm->is_Managed());
    EXPECT_EQ(loaded->llvm->as_Managed().version.as_str(), "22.1.8"_str);
    ASSERT_TRUE(loaded->toolchain.sdk.is_some());
    EXPECT_EQ(loaded->toolchain.sdk->kind, lito::config::TargetSdkKind::Windows);
    EXPECT_TRUE(loaded->toolchain.sdk->source.is_Directory());

    auto overrides = strings("toolchain.llvm.path=/opt/llvm"_str);
    overrides.push("toolchain.sdk.version='10.0.26100.7705'"_Str);
    auto changed = lito::config::load_project_config(
        project->root.as_path(),
        lito::config::ProjectConfigRequest { .overrides = rstd::move(overrides) });
    ASSERT_TRUE(changed.is_ok());
    ASSERT_TRUE(changed->llvm.is_some() && changed->llvm->is_Directory());
    EXPECT_EQ(changed->llvm->as_Directory().path.as_path(),
              PathBuf::from("/opt/llvm"_str).as_path());
    ASSERT_TRUE(changed->toolchain.sdk.is_some());
    EXPECT_EQ(changed->toolchain.sdk->kind, lito::config::TargetSdkKind::Windows);
    EXPECT_TRUE(changed->toolchain.sdk->source.is_Managed());
}

TEST_F(Config, RejectsInvalidLlvmSelections) {
    constexpr ref<str> invalid[] = {
        "[toolchain.llvm]\n"_str,
        "[toolchain.llvm]\nversion = ''\n"_str,
        "[toolchain.llvm]\npath = 'relative'\n"_str,
        "[toolchain.llvm]\nversion = '22.1.8'\npath = '/opt/llvm'\n"_str,
        "[toolchain.llvm]\nkind = 'windows'\nversion = '22.1.8'\n"_str,
        "[toolchain.sdk]\nkind = 'llvm'\nversion = '22.1.8'\n"_str,
    };
    auto index = usize {};
    for (const auto contents : invalid) {
        auto project = config(rstd::format("llvm-invalid-{}", index).as_str(), contents);
        ASSERT_TRUE(project.is_ok());
        EXPECT_TRUE(lito::config::load_project_config(project->root.as_path()).is_err());
        ++index;
    }
}

TEST_F(Config, AndroidTargetAndSdkSelectionAreTyped) {
    auto project = config("android-target"_str, R"toml([build.target]
kind = "android"
abi = "arm64-v8a"
min-api = 21

[toolchain]
stdlib-runtime = "static"

[toolchain.sdk]
kind = "android-ndk"
version = "29.0.14206865"
)toml"_str);
    ASSERT_TRUE(project.is_ok());
    auto loaded = lito::config::load_project_config(project->root.as_path());
    ASSERT_TRUE(loaded.is_ok());
    ASSERT_TRUE(loaded->build_target.is_Android());
    EXPECT_EQ(loaded->build_target.as_Android().target.abi.as_str(), "arm64-v8a"_str);
    EXPECT_EQ(loaded->build_target.as_Android().target.minimum_api, u32(21));
    EXPECT_EQ(loaded->standard_library_runtime, lito::config::StandardLibraryRuntime::Static);
    ASSERT_TRUE(loaded->toolchain.sdk.is_some());
    ASSERT_TRUE(loaded->toolchain.sdk->source.is_Managed());
    EXPECT_EQ(loaded->toolchain.sdk->kind, lito::config::TargetSdkKind::AndroidNdk);
    EXPECT_EQ(loaded->toolchain.sdk->source.as_Managed().version.as_str(), "29.0.14206865"_str);

    constexpr ref<str> invalid[] = {
        "[build.target]\nkind = \"android\"\nabi = \"arm64-v8a\"\n"_str,
        "[build.target]\nkind = \"android\"\nmin-api = 21\n"_str,
        "[build.target]\nkind = \"android\"\nabi = \"arm64-v8a\"\nmin-api = \"21\"\n"_str,
        "[toolchain.sdk]\nkind = \"android-ndk\"\n"_str,
        "[toolchain.sdk]\nkind = \"android-ndk\"\nversion = \"29.0.14206865\"\npath = \"/tmp/ndk\"\n"_str,
        "[toolchain.sdk]\nkind = \"android-ndk\"\npath = \"relative/ndk\"\n"_str,
    };
    auto index = usize {};
    for (const auto contents : invalid) {
        auto invalid_project = config(rstd::format("android-invalid-{}", index).as_str(), contents);
        ASSERT_TRUE(invalid_project.is_ok());
        EXPECT_TRUE(lito::config::load_project_config(invalid_project->root.as_path()).is_err());
        ++index;
    }
}

TEST(Config, BuildCacheSizeParsesBytesAndCaseInsensitiveUnits) {
    using lito::config::parse_cache_size;
    EXPECT_EQ(parse_cache_size("0"_str).unwrap(), u64 {});
    EXPECT_EQ(parse_cache_size("123B"_str).unwrap(), u64(123));
    EXPECT_EQ(parse_cache_size("2kb"_str).unwrap(), u64(2000));
    EXPECT_EQ(parse_cache_size("2KiB"_str).unwrap(), u64(2048));
    EXPECT_EQ(parse_cache_size("4MB"_str).unwrap(), u64(4000000));
    EXPECT_EQ(parse_cache_size("4miB"_str).unwrap(), u64(4194304));
    EXPECT_EQ(parse_cache_size("50GB"_str).unwrap(), u64(50000000000ULL));
    EXPECT_EQ(parse_cache_size("50GiB"_str).unwrap(), u64(53687091200ULL));
    EXPECT_EQ(parse_cache_size("1TB"_str).unwrap(), u64(1000000000000ULL));
    EXPECT_EQ(parse_cache_size("1TIB"_str).unwrap(), u64(1099511627776ULL));
    EXPECT_EQ(parse_cache_size("18446744073709551615"_str).unwrap(), u64::MAX);
    for (auto text : { ""_str,
                       "GB"_str,
                       "-1"_str,
                       "1.5GB"_str,
                       "50 GB"_str,
                       "1G"_str,
                       "1PB"_str,
                       "18446744073709551616"_str,
                       "16777216TiB"_str })
        EXPECT_TRUE(parse_cache_size(text).is_err());
}

TEST_F(Config, BuildCacheSizeLoadsGlobalLimit) {
    auto project = empty_project("build-cache-size"_str);
    ASSERT_TRUE(project.is_ok());
    auto path = project->root.join("config.toml"_str);
    auto load = [&](ref<str> value) {
        auto text = rstd::format("[build-cache]\nglobal = true\nmax-size = {}\n", value);
        rstd::fs::write(path.as_path(), text.as_str().as_bytes()).unwrap();
#if ! defined(_WIN32)
        rstd::fs::set_permissions(path.as_path(), rstd::fs::Permissions::from_mode(u32(0600)))
            .unwrap();
#endif
        return lito::config::load_registry_bootstrap_config(
            lito::config::RegistryBootstrapConfigRequest { .path = Some(path.clone()) });
    };
    EXPECT_EQ(load("1024"_str).unwrap().build_cache().automatic_limit().unwrap(), u64(1024));
    EXPECT_EQ(load("\"50GiB\""_str).unwrap().build_cache().automatic_limit().unwrap(),
              u64(53687091200ULL));
    EXPECT_TRUE(load("0"_str).unwrap().build_cache().automatic_limit().is_none());
    EXPECT_TRUE(load("\"0GB\""_str).unwrap().build_cache().automatic_limit().is_none());
    for (auto invalid : { "-1"_str, "false"_str, "1.5"_str, "\"1.5GB\""_str, "\"1PB\""_str })
        EXPECT_TRUE(load(invalid).is_err());
}

TEST_F(Config, RegistryGlobalConfigMergesLitocppDefaultsMirrorAndCredential) {
    auto project = empty_project("registry-global"_str);
    ASSERT_TRUE(project.is_ok());
    auto           path     = project->root.join(PathBuf::from("config.toml"_str).as_path());
    constexpr auto contents = R"toml(
[registries.litocpp]
token = "secret-value"
prefix-map-name = "example"

[registries.litocpp.mirror]
index = "https://mirror.example/v1/index/{package}.json"
download = "https://mirror.example/packages/{package}/{package}-{version}.tar.zst"
)toml"_str;
    ASSERT_TRUE(rstd::fs::write(path.as_path(), contents.as_bytes()).is_ok());
#if ! defined(_WIN32)
    ASSERT_TRUE(
        rstd::fs::set_permissions(path.as_path(), rstd::fs::Permissions::from_mode(u32(0600)))
            .is_ok());
#endif

    auto loaded = lito::config::load_registry_bootstrap_config(
        lito::config::RegistryBootstrapConfigRequest { .path = Some(path.clone()) });
    ASSERT_TRUE(loaded.is_ok());
    ASSERT_TRUE(loaded->default_registry().is_some());
    const auto& registry = **loaded->default_registry();
    auto        package  = lito::registry::RegistryPackageName::parse("luato"_str).unwrap();
    auto        version  = lito::registry::SemanticVersion::parse("1.2.3"_str).unwrap();
    EXPECT_EQ(registry.name.as_str(), "litocpp"_str);
    EXPECT_EQ(registry.effective_prefix_map_name(), "example"_str);
    EXPECT_EQ(registry.identity.as_str(), "https://registry.litocpp.org/"_str);
    EXPECT_EQ(registry.api.as_str(), "https://registry.litocpp.org/api/"_str);
    EXPECT_EQ(registry.endpoints.index.render(package).as_str(),
              "https://registry.litocpp.org/v1/index/luato.json"_str);
    EXPECT_EQ(registry.effective_endpoints()->index.render(package).as_str(),
              "https://mirror.example/v1/index/luato.json"_str);
    EXPECT_EQ(registry.effective_endpoints()->download.render(package, version).as_str(),
              "https://mirror.example/packages/luato/luato-1.2.3.tar.zst"_str);
    ASSERT_TRUE(registry.token.is_some());
    EXPECT_EQ(registry.token->authorization_header().as_str(), "Bearer secret-value"_str);
}

TEST_F(Config, RegistryGlobalConfigRejectsUnknownFieldsAndInvalidValues) {
    constexpr ref<str> invalid[] = {
        "[registries.litocpp]\nprefix-map-name = \"../escape\"\n"_str,
        "[registries.litocpp]\nprefix-map-name = \"\"\n"_str,
        "[registries.litocpp]\nprefix-map-name = 0\n"_str,
        R"toml([registries.litocpp]
index = "https://registry.litocpp.org/v1/index/fixed.json"
)toml"_str,
        R"toml([registries.litocpp]
blob = "https://registry.litocpp.org/v1/blobs/sha256/{checksum}.tar.zst"
)toml"_str,
        R"toml([registries.litocpp]
token = "contains whitespace"
)toml"_str,
        "unexpected = true\n"_str,
    };
    auto index = usize {};
    for (auto contents : invalid) {
        auto project = empty_project(rstd::format("registry-bootstrap-invalid-{}", index).as_str());
        ASSERT_TRUE(project.is_ok());
        auto path = project->root.join(PathBuf::from("config.toml"_str).as_path());
        ASSERT_TRUE(rstd::fs::write(path.as_path(), contents.as_bytes()).is_ok());
#if ! defined(_WIN32)
        ASSERT_TRUE(
            rstd::fs::set_permissions(path.as_path(), rstd::fs::Permissions::from_mode(u32(0600)))
                .is_ok());
#endif
        auto loaded = lito::config::load_registry_bootstrap_config(
            lito::config::RegistryBootstrapConfigRequest { .path = Some(rstd::move(path)) });
        EXPECT_TRUE(loaded.is_err());
        ++index;
    }
}

TEST_F(Config, RegistryGlobalConfigMustBePrivate) {
    auto project = empty_project("registry-global-permissions"_str);
    ASSERT_TRUE(project.is_ok());
    auto           path     = project->root.join(PathBuf::from("config.toml"_str).as_path());
    constexpr auto contents = "[registries.litocpp]\n"
                              "token = \"secret-value\"\n"_str;
    ASSERT_TRUE(rstd::fs::write(path.as_path(), contents.as_bytes()).is_ok());
#if ! defined(_WIN32)
    ASSERT_TRUE(
        rstd::fs::set_permissions(path.as_path(), rstd::fs::Permissions::from_mode(u32(0644)))
            .is_ok());
    EXPECT_TRUE(lito::config::load_registry_bootstrap_config(
                    lito::config::RegistryBootstrapConfigRequest { .path = Some(rstd::move(path)) })
                    .is_err());
#else
    EXPECT_TRUE(lito::config::load_registry_bootstrap_config(
                    lito::config::RegistryBootstrapConfigRequest { .path = Some(rstd::move(path)) })
                    .is_ok());
#endif
}

TEST_F(Config, CallerToolDefaultsRemainBelowProjectAndRuntimeOverrides) {
    auto project = config("caller-tool-defaults"_str,
                          "[toolchain]\n"
                          "cxx = \"project-cxx\"\n"
                          "[tools]\n"
                          "git = \"project-git\"\n"_str);
    ASSERT_TRUE(project.is_ok());
    auto defaults = [] {
        auto tools         = lito::tools::ToolSpec {};
        tools.strip        = PathBuf::from("sdk-strip"_str);
        tools.clang_format = PathBuf::from("sdk-format"_str);
        tools.mark_configured(lito::tools::Tool::Strip);
        tools.mark_configured(lito::tools::Tool::ClangFormat);
        return lito::config::ProjectConfigDefaults {
            .tools = rstd::move(tools),
            .toolchain =
                lito::config::ToolchainSpec {
                    .cc  = PathBuf::from("sdk-cc"_str),
                    .cxx = PathBuf::from("sdk-cxx"_str),
                    .ld  = PathBuf::from("lld"_str),
                    .ar  = PathBuf::from("sdk-ar"_str),
                },
        };
    };

    auto loaded = lito::config::load_project_config(project->root.as_path(),
                                                    lito::config::ProjectConfigRequest {
                                                        .defaults = Some(defaults()),
                                                    });
    ASSERT_TRUE(loaded.is_ok());
    EXPECT_EQ(loaded->toolchain.cc.as_path(), PathBuf::from("sdk-cc"_str).as_path());
    EXPECT_EQ(loaded->toolchain.cxx.as_path(), PathBuf::from("project-cxx"_str).as_path());
    EXPECT_EQ(loaded->toolchain.ld.as_path(), PathBuf::from("lld"_str).as_path());
    EXPECT_EQ(loaded->toolchain.ar.as_path(), PathBuf::from("sdk-ar"_str).as_path());
    EXPECT_EQ(loaded->tools.strip.as_path(), PathBuf::from("sdk-strip"_str).as_path());
    EXPECT_EQ(loaded->tools.clang_format.as_path(), PathBuf::from("sdk-format"_str).as_path());
    EXPECT_EQ(loaded->tools.git.as_path(), PathBuf::from("project-git"_str).as_path());
    EXPECT_TRUE(loaded->tools.explicitly_configured(lito::tools::Tool::Strip));

    auto overrides = Vec<String>::make();
    overrides.push("toolchain.ld=lld"_Str);
    overrides.push("tools.strip=runtime-strip"_Str);
    auto overridden = lito::config::load_project_config(project->root.as_path(),
                                                        lito::config::ProjectConfigRequest {
                                                            .overrides = rstd::move(overrides),
                                                            .defaults  = Some(defaults()),
                                                        });
    ASSERT_TRUE(overridden.is_ok());
    EXPECT_EQ(overridden->toolchain.ld.as_path(), PathBuf::from("lld"_str).as_path());
    EXPECT_EQ(overridden->tools.strip.as_path(), PathBuf::from("runtime-strip"_str).as_path());

    auto local_disabled =
        lito::config::load_project_config(project->root.as_path(),
                                          lito::config::ProjectConfigRequest {
                                              .mode = lito::config::ConfigLoadMode::LocalDisabled,
                                              .defaults = Some(defaults()),
                                          });
    ASSERT_TRUE(local_disabled.is_ok());
    EXPECT_EQ(local_disabled->toolchain.cxx.as_path(), PathBuf::from("sdk-cxx"_str).as_path());
    EXPECT_EQ(local_disabled->tools.strip.as_path(), PathBuf::from("sdk-strip"_str).as_path());
}

TEST_F(Config, HostToolCommandConfigDoesNotDecodeProjectOnlyDomains) {
    auto project = config("host-tool-command"_str,
                          "[tools]\n"
                          "curl = \"sdk-curl\"\n"
                          "[toolchain]\n"
                          "ld = \"lld\"\n"
                          "os = \"windows\"\n"
                          "arch = \"x86_64\"\n"
                          "[toolchain.sdk]\n"
                          "kind = \"windows\"\n"
                          "version = \"10.0.26100.7705\"\n"
                          "[lock]\n"
                          "path = 7\n"_str);
    ASSERT_TRUE(project.is_ok());
    auto command = lito::config::load_host_tool_command_config(
        project->root.as_path(), lito::config::ProjectConfigRequest {});
    ASSERT_TRUE(command.is_ok());
    EXPECT_EQ(command->tools.curl.as_path(), PathBuf::from("sdk-curl"_str).as_path());
    EXPECT_EQ(command->toolchain.ld.as_path(), PathBuf::from("lld"_str).as_path());
    EXPECT_TRUE(command->toolchain.sdk.is_none());
    EXPECT_TRUE(command->toolchain.target.is_CompilerDefault());
    EXPECT_EQ(command->toolchain.ld_origin, lito::config::ToolOrigin::Explicit);
    EXPECT_TRUE(command->tools.explicitly_configured(lito::tools::Tool::Curl));
    EXPECT_TRUE(lito::config::load_project_config(project->root.as_path()).is_err());

    auto overridden = lito::config::load_host_tool_command_config(
        project->root.as_path(),
        lito::config::ProjectConfigRequest {
            .overrides = strings("toolchain.ld=lld"_str),
        });
    ASSERT_TRUE(overridden.is_ok());
    EXPECT_EQ(overridden->toolchain.ld.as_path(), PathBuf::from("lld"_str).as_path());
}

TEST_F(Config, SharedConfigurationIsTheBaseOfLocalConfiguration) {
    auto directory       = source_root("config-shared-layer"_str);
    auto local_directory = directory.join(PathBuf::from(".lito"_str).as_path());
    ASSERT_TRUE(rstd::fs::create_dir_all(local_directory.as_path()).is_ok());
    auto shared = directory.join(PathBuf::from("lito-config.toml"_str).as_path());
    ASSERT_TRUE(rstd::fs::write(shared.as_path(),
                                "[toolchain]\n"
                                "cxx = \"project-cxx\"\n"
                                "stdlib = \"libstdc++\"\n"
                                "[tools.cmake]\n"
                                "generator = \"Ninja\"\n"
                                "search-path = [\".\"]\n"_str.as_bytes())
                    .is_ok());
    auto local = local_directory.join(PathBuf::from("config.toml"_str).as_path());
    ASSERT_TRUE(rstd::fs::write(local.as_path(),
                                "[toolchain]\n"
                                "cxx = \"local-cxx\"\n"
                                "[tools]\n"
                                "cmake = \"local-cmake\"\n"_str.as_bytes())
                    .is_ok());

    auto loaded = lito::config::load_project_config(directory.as_path());
    ASSERT_TRUE(loaded.is_ok());
    EXPECT_EQ(loaded->toolchain.cxx.as_path(), PathBuf::from("local-cxx"_str).as_path());
    EXPECT_EQ(loaded->standard_library, lito::config::StandardLibrarySelection::Libstdcxx);
    EXPECT_EQ(loaded->cmake.generator.as_str(), "Ninja"_str);
    ASSERT_EQ(loaded->cmake.search_paths.len(), usize(1));
    EXPECT_EQ(loaded->cmake.search_paths[usize {}].as_path(), directory.as_path());
    EXPECT_EQ(loaded->tools.cmake.as_path(), PathBuf::from("local-cmake"_str).as_path());
    EXPECT_TRUE(loaded->tools.explicitly_configured(lito::tools::Tool::CMake));

    auto shared_only = lito::config::load_project_config(
        directory.as_path(), lito::config::ConfigLoadMode::LocalDisabled);
    ASSERT_TRUE(shared_only.is_ok());
    EXPECT_EQ(shared_only->toolchain.cxx.as_path(), PathBuf::from("project-cxx"_str).as_path());
    EXPECT_EQ(shared_only->standard_library, lito::config::StandardLibrarySelection::Libstdcxx);
    EXPECT_EQ(shared_only->cmake.generator.as_str(), "Ninja"_str);
    ASSERT_EQ(shared_only->cmake.search_paths.len(), usize(1));
    EXPECT_EQ(shared_only->cmake.search_paths[usize {}].as_path(), directory.as_path());
    EXPECT_FALSE(shared_only->tools.explicitly_configured(lito::tools::Tool::CMake));
}

TEST_F(Config, EnvironmentAppendPathBelongsToProjectConfig) {
    auto valid_project = config("environment-valid"_str, environment_valid_config);
    ASSERT_TRUE(valid_project.is_ok());
    auto loaded = lito::config::load_project_config(valid_project->root.as_path());
    ASSERT_TRUE(loaded.is_ok());
    ASSERT_EQ(loaded->environment.append_path.len(), usize(2));
    EXPECT_EQ(loaded->environment.append_path[usize {}].as_path(), valid_project->root.as_path());
    EXPECT_EQ(loaded->environment.append_path[usize(1)].as_path(),
              valid_project->root.as_path().parent().unwrap());

    auto empty_project_root = config("environment-empty"_str, environment_empty_config);
    ASSERT_TRUE(empty_project_root.is_ok());
    auto empty = lito::config::load_project_config(empty_project_root->root.as_path());
    ASSERT_TRUE(empty.is_ok());
    EXPECT_TRUE(empty->environment.append_path.is_empty());

    auto unconfigured_project = empty_project("environment-unconfigured"_str);
    ASSERT_TRUE(unconfigured_project.is_ok());
    auto unconfigured = lito::config::load_project_config(unconfigured_project->root.as_path());
    ASSERT_TRUE(unconfigured.is_ok());
    EXPECT_TRUE(unconfigured->environment.append_path.is_empty());
}

TEST_F(Config, LockPathBelongsToProjectConfig) {
    auto project = config("lock-local"_str, lock_local_config);
    ASSERT_TRUE(project.is_ok());
    auto root_path = project->root.clone();
    auto loaded    = lito::config::load_project_config(root_path.as_path());
    ASSERT_TRUE(loaded.is_ok());
    EXPECT_EQ(loaded->lock.path.as_path(),
              root_path.join(rstd::path::PathBuf::from(".lito/lito.lock"_str).as_path()).as_path());

    auto disabled = lito::config::load_project_config(root_path.as_path(),
                                                      lito::config::ConfigLoadMode::LocalDisabled);
    ASSERT_TRUE(disabled.is_ok());
    EXPECT_EQ(disabled->lock.path.as_path(),
              root_path.join(rstd::path::PathBuf::from("lito.lock"_str).as_path()).as_path());

    auto invalid_project = config("lock-missing-path"_str, lock_missing_path_config);
    ASSERT_TRUE(invalid_project.is_ok());
    auto invalid_root = invalid_project->root.clone();
    auto ignored = lito::config::load_project_config(invalid_root.as_path(),
                                                     lito::config::ConfigLoadMode::LocalDisabled);
    ASSERT_TRUE(ignored.is_ok());
    EXPECT_EQ(ignored->lock.path.as_path(),
              invalid_root.join(rstd::path::PathBuf::from("lito.lock"_str).as_path()).as_path());
}

TEST_F(Config, ProjectConfigParsesInstallRootRelativeToProject) {
    auto directory        = source_root("install-config"_str);
    auto config_directory = directory.join(PathBuf::from(".lito"_str).as_path());
    ASSERT_TRUE(rstd::fs::create_dir_all(config_directory.as_path()).is_ok());
    auto config = config_directory.join(PathBuf::from("config.toml"_str).as_path());
    ASSERT_TRUE(
        rstd::fs::write(config.as_path(), "[install]\nroot = \"tools\"\n"_str.as_bytes()).is_ok());
    auto loaded = lito::config::load_project_config(directory.as_path());
    ASSERT_TRUE(loaded.is_ok());
    ASSERT_TRUE(loaded->install.root.is_some());
    EXPECT_EQ(loaded->install.root->as_path(),
              directory.join(PathBuf::from("tools"_str).as_path()).as_path());
}

TEST_F(Config, ProjectConfigResolvesLitodocSourcePath) {
    auto project = empty_project("litodoc-source"_str);
    ASSERT_TRUE(project.is_ok());
    auto overrides = Vec<String>::make();
    overrides.push("doc.litodoc-path=."_Str);
    auto loaded = lito::config::load_project_config(
        project->root.as_path(),
        lito::config::ProjectConfigRequest { .overrides = rstd::move(overrides) });
    ASSERT_TRUE(loaded.is_ok());
    ASSERT_TRUE(loaded->doc.litodoc_path.is_some());
    EXPECT_EQ(loaded->doc.litodoc_path->as_path(), project->root.as_path());
}

TEST_F(Config, InvalidLockPathsAreRejectedByConfigOwner) {
    struct ConfigCase {
        ref<str> name;
        ref<str> contents;
    };
    constexpr ConfigCase cases[] = {
        { "lock-empty"_str, "[lock]\npath = \"\"\n"_str },
        { "lock-missing-path"_str, "[lock]\n"_str },
        { "lock-missing-parent"_str, "[lock]\npath = \".local/lito.lock\"\n"_str },
        { "lock-directory"_str, "[lock]\npath = \".lito\"\n"_str },
    };
    for (const auto& item : cases) {
        SCOPED_TRACE(item.name);
        auto project = config(item.name, item.contents);
        ASSERT_TRUE(project.is_ok());
        EXPECT_TRUE(lito::config::load_project_config(project->root.as_path()).is_err());
    }
}

TEST_F(Config, InvalidEnvironmentAppendPathIsRejectedByConfigOwner) {
    struct ConfigCase {
        ref<str> name;
        ref<str> contents;
    };
    constexpr ConfigCase cases[] = {
        { "environment-wrong-type"_str, "[environment]\nappend-path = \"tools\"\n"_str },
        { "environment-empty-entry"_str, "[environment]\nappend-path = [\"\"]\n"_str },
        { "environment-missing"_str, "[environment]\nappend-path = [\"missing\"]\n"_str },
        { "environment-file"_str, "[environment]\nappend-path = [\".lito/config.toml\"]\n"_str },
        { "environment-unknown"_str, "[environment]\nappend-path = []\nprepend-path = []\n"_str },
    };
    for (const auto& item : cases) {
        SCOPED_TRACE(item.name);
        auto project = config(item.name, item.contents);
        ASSERT_TRUE(project.is_ok());
        EXPECT_TRUE(lito::config::load_project_config(project->root.as_path()).is_err());
    }
}

TEST_F(Config, PkgConfigProviderConfigurationBelongsToProjectConfig) {
    auto project = config("pkg-config"_str, pkg_config_config);
    ASSERT_TRUE(project.is_ok());
    auto loaded = lito::config::load_project_config(project->root.as_path());
    ASSERT_TRUE(loaded.is_ok());
    EXPECT_TRUE(loaded->pkg_config.target_configured);
    EXPECT_EQ(loaded->tools.pkg_config.as_path().to_str().unwrap(), "custom-pkg-config"_str);
    EXPECT_TRUE(loaded->tools.explicitly_configured(lito::tools::Tool::PkgConfig));
    EXPECT_EQ(loaded->pkg_config.search_paths.len(), usize(1));
    EXPECT_EQ(loaded->pkg_config.library_paths.len(), usize(1));
    EXPECT_TRUE(loaded->pkg_config.sysroot.is_some());

    auto search_project = config("pkg-config-search-only"_str, pkg_config_search_only_config);
    ASSERT_TRUE(search_project.is_ok());
    auto search_only = lito::config::load_project_config(search_project->root.as_path());
    ASSERT_TRUE(search_only.is_ok());
    EXPECT_FALSE(search_only->pkg_config.target_configured);
    EXPECT_FALSE(search_only->tools.explicitly_configured(lito::tools::Tool::PkgConfig));
}

TEST_F(Config, CMakeProviderConfigurationBelongsToProjectConfig) {
    auto project = config("cmake"_str, cmake_config);
    ASSERT_TRUE(project.is_ok());
    auto loaded = lito::config::load_project_config(project->root.as_path());
    ASSERT_TRUE(loaded.is_ok());
    EXPECT_EQ(loaded->tools.cmake.as_path().to_str().unwrap(), "custom-cmake"_str);
    EXPECT_TRUE(loaded->tools.explicitly_configured(lito::tools::Tool::CMake));
    EXPECT_EQ(loaded->cmake.generator.as_str(), "Unix Makefiles"_str);
    ASSERT_EQ(loaded->cmake.search_paths.len(), usize(1));
    EXPECT_EQ(loaded->cmake.search_paths[usize {}].as_path(), project->root.as_path());
}

TEST_F(Config, CMakeBuildOverridesBelongToLocalAndInvocationConfiguration) {
    auto project = config("cmake-build-override"_str, cmake_override_config);
    ASSERT_TRUE(project.is_ok());
    auto loaded = lito::config::load_project_config(project->root.as_path());
    ASSERT_TRUE(loaded.is_ok());
    ASSERT_EQ(loaded->cmake_build_overrides.entries.len(), usize(1));
    EXPECT_EQ(loaded->cmake_build_overrides.entries[usize {}].package.as_str(), "Eigen3"_str);

    auto invocation_project = empty_project("cmake-build-override-invocation"_str);
    ASSERT_TRUE(invocation_project.is_ok());
    auto overrides = Vec<String>::make();
    overrides.push("tools.cmake.overrides.LitoFixture.source=\"installed\""_Str);
    auto invocation =
        lito::config::load_project_config(invocation_project->root.as_path(),
                                          lito::config::ProjectConfigRequest {
                                              .mode = lito::config::ConfigLoadMode::LocalDisabled,
                                              .overrides = rstd::move(overrides),
                                          });
    ASSERT_TRUE(invocation.is_ok());
    ASSERT_EQ(invocation->cmake_build_overrides.entries.len(), usize(1));
    EXPECT_EQ(invocation->cmake_build_overrides.entries[usize {}].package.as_str(),
              "LitoFixture"_str);
}

TEST_F(Config, SharedConfigurationCannotDeclareCMakeBuildOverrides) {
    auto project = empty_project("cmake-build-override-shared"_str);
    ASSERT_TRUE(project.is_ok());
    auto shared = project->root.join(PathBuf::from("lito-config.toml"_str).as_path());
    ASSERT_TRUE(rstd::fs::write(shared.as_path(), cmake_override_config.as_bytes()).is_ok());

    auto loaded = lito::config::load_project_config(project->root.as_path());
    ASSERT_TRUE(loaded.is_err());
    auto error = rstd::move(loaded).unwrap_err();
    EXPECT_TRUE(
        error_chain_text(error).as_str().contains("cannot contain tools.cmake.overrides"_str));

    auto disabled = lito::config::load_project_config(project->root.as_path(),
                                                      lito::config::ConfigLoadMode::LocalDisabled);
    EXPECT_TRUE(disabled.is_err());
}

TEST_F(Config, InvalidCMakeBuildOverridesAreRejectedByConfigOwner) {
    struct ConfigCase {
        ref<str> name;
        ref<str> contents;
    };
    constexpr ConfigCase cases[] = {
        { "cmake-override-missing-source"_str, "[tools.cmake.overrides.Eigen3]\n"_str },
        { "cmake-override-unknown-source"_str,
          "[tools.cmake.overrides.Eigen3]\nsource = \"managed\"\n"_str },
        { "cmake-override-unknown-field"_str,
          "[tools.cmake.overrides.Eigen3]\nsource = \"installed\"\nfallback = true\n"_str },
        { "cmake-override-unsafe-package"_str,
          "[tools.cmake.overrides.'-Eigen3']\nsource = \"installed\"\n"_str },
    };
    for (const auto& item : cases) {
        SCOPED_TRACE(item.name);
        auto project = config(item.name, item.contents);
        ASSERT_TRUE(project.is_ok());
        EXPECT_TRUE(lito::config::load_project_config(project->root.as_path()).is_err());
    }
}

TEST_F(Config, RuntimeOverridesShareOneSchemaDecode) {
    auto directory        = source_root("config-runtime-overrides"_str);
    auto config_directory = directory.join(PathBuf::from(".lito"_str).as_path());
    ASSERT_TRUE(rstd::fs::create_dir_all(config_directory.as_path()).is_ok());
    auto config = config_directory.join(PathBuf::from("config.toml"_str).as_path());
    ASSERT_TRUE(rstd::fs::write(config.as_path(),
                                "[toolchain]\n"
                                "cxx = 7\n"
                                "[build]\n"
                                "safety = true\n"
                                "[tools.cmake]\n"
                                "generator = \"Ninja\"\n"_str.as_bytes())
                    .is_ok());

    auto overrides = Vec<String>::make();
    overrides.push("toolchain.cxx=generic-cxx"_Str);
    overrides.push("toolchain.cc=generic-cc"_Str);
    overrides.push("toolchain.os=linux"_Str);
    overrides.push("toolchain.arch=x86_64"_Str);
    overrides.push("toolchain.stdlib=libstdc++"_Str);
    overrides.push("toolchain.stdlib-runtime=dynamic"_Str);
    overrides.push("build.options=[\"-pthread\"]"_Str);
    overrides.push("build.safety=false"_Str);
    overrides.push("build.c.options=[\"-Wstrict-prototypes\"]"_Str);
    overrides.push("build.linker-options=[\"-Wl,--as-needed\"]"_Str);
    overrides.push("tools.cmake=runtime-cmake"_Str);
    overrides.push("tools.cmake={generator=\"Unix Makefiles\"}"_Str);
    overrides.push("tools.cmake.search-path=[\".\"]"_Str);
    overrides.push("tools.pkg-config.library-path=[\".\"]"_Str);
    overrides.push("tools.pkg-config=runtime-pkg-config"_Str);
    auto loaded = lito::config::load_project_config(directory.as_path(),
                                                    lito::config::ProjectConfigRequest {
                                                        .overrides = rstd::move(overrides),
                                                    });
    ASSERT_TRUE(loaded.is_ok());
    EXPECT_EQ(loaded->toolchain.cc.as_path(), PathBuf::from("generic-cc"_str).as_path());
    EXPECT_EQ(loaded->toolchain.cxx.as_path(), PathBuf::from("generic-cxx"_str).as_path());
    ASSERT_TRUE(loaded->toolchain.target.is_Config());
    EXPECT_EQ(loaded->toolchain.target.as_Config().os.as_str(), "linux"_str);
    EXPECT_EQ(loaded->toolchain.target.as_Config().architecture,
              lito::system::Architecture::X86_64);
    EXPECT_EQ(loaded->standard_library, lito::config::StandardLibrarySelection::Libstdcxx);
    EXPECT_EQ(loaded->standard_library_runtime, lito::config::StandardLibraryRuntime::Dynamic);
    ASSERT_EQ(loaded->build_options.cpp.len(), usize(1));
    ASSERT_TRUE(loaded->build_options.safety.is_some());
    EXPECT_FALSE(*loaded->build_options.safety);
    EXPECT_EQ(loaded->build_options.cpp[usize {}].source.as_str(), "config.build.options"_str);
    EXPECT_EQ(loaded->build_options.cpp[usize {}].arguments[usize {}].as_str(), "-pthread"_str);
    ASSERT_EQ(loaded->build_options.c.len(), usize(1));
    EXPECT_EQ(loaded->build_options.c[usize {}].arguments[usize {}].as_str(),
              "-Wstrict-prototypes"_str);
    ASSERT_EQ(loaded->build_options.linker.len(), usize(1));
    EXPECT_EQ(loaded->build_options.linker[usize {}].arguments[usize {}].as_str(),
              "-Wl,--as-needed"_str);
    EXPECT_EQ(loaded->tools.cmake.as_path(), PathBuf::from("runtime-cmake"_str).as_path());
    EXPECT_EQ(loaded->cmake.generator.as_str(), "Unix Makefiles"_str);
    ASSERT_EQ(loaded->cmake.search_paths.len(), usize(1));
    EXPECT_EQ(loaded->cmake.search_paths[usize {}].as_path(), directory.as_path());
    EXPECT_EQ(loaded->tools.pkg_config.as_path(),
              PathBuf::from("runtime-pkg-config"_str).as_path());
    ASSERT_EQ(loaded->pkg_config.library_paths.len(), usize(1));
    EXPECT_EQ(loaded->pkg_config.library_paths[usize {}].as_path(), directory.as_path());

    auto disabled_overrides = Vec<String>::make();
    disabled_overrides.push("toolchain.cxx=no-config-cxx"_Str);
    disabled_overrides.push("toolchain.stdlib=libstdc++"_Str);
    auto disabled =
        lito::config::load_project_config(directory.as_path(),
                                          lito::config::ProjectConfigRequest {
                                              .mode = lito::config::ConfigLoadMode::LocalDisabled,
                                              .overrides = rstd::move(disabled_overrides),
                                          });
    ASSERT_TRUE(disabled.is_ok());
    EXPECT_EQ(disabled->toolchain.cxx.as_path(), PathBuf::from("no-config-cxx"_str).as_path());
    EXPECT_EQ(disabled->standard_library, lito::config::StandardLibrarySelection::Libstdcxx);

    auto invalid_standard_library = Vec<String>::make();
    invalid_standard_library.push("toolchain.stdlib=unknown"_Str);
    auto invalid =
        lito::config::load_project_config(directory.as_path(),
                                          lito::config::ProjectConfigRequest {
                                              .mode = lito::config::ConfigLoadMode::LocalDisabled,
                                              .overrides = rstd::move(invalid_standard_library),
                                          });
    EXPECT_TRUE(invalid.is_err());

    auto incomplete_target = Vec<String>::make();
    incomplete_target.push("toolchain.os=linux"_Str);
    auto incomplete =
        lito::config::load_project_config(directory.as_path(),
                                          lito::config::ProjectConfigRequest {
                                              .mode = lito::config::ConfigLoadMode::LocalDisabled,
                                              .overrides = rstd::move(incomplete_target),
                                          });
    EXPECT_TRUE(incomplete.is_err());

    auto msvc_standard_library = Vec<String>::make();
    msvc_standard_library.push("toolchain.stdlib=msvc"_Str);
    auto msvc =
        lito::config::load_project_config(directory.as_path(),
                                          lito::config::ProjectConfigRequest {
                                              .mode = lito::config::ConfigLoadMode::LocalDisabled,
                                              .overrides = rstd::move(msvc_standard_library),
                                          });
    ASSERT_TRUE(msvc.is_ok());
    EXPECT_EQ(msvc->standard_library, lito::config::StandardLibrarySelection::Msvc);

    auto static_runtime = Vec<String>::make();
    static_runtime.push("toolchain.stdlib-runtime=static"_Str);
    auto unsupported =
        lito::config::load_project_config(directory.as_path(),
                                          lito::config::ProjectConfigRequest {
                                              .mode = lito::config::ConfigLoadMode::LocalDisabled,
                                              .overrides = rstd::move(static_runtime),
                                          });
    ASSERT_TRUE(unsupported.is_ok());
    EXPECT_EQ(unsupported->standard_library_runtime, lito::config::StandardLibraryRuntime::Static);

    auto patch_directory = directory.join(PathBuf::from("rstd-patch"_str).as_path());
    ASSERT_TRUE(rstd::fs::create_dir_all(patch_directory.as_path()).is_ok());
    auto patch_overrides = Vec<String>::make();
    patch_overrides.push(rstd::format("patch.\"https://example.com/source?a=b\".path={}",
                                      patch_directory.as_path()));
    auto patched =
        lito::config::load_project_config(directory.as_path(),
                                          lito::config::ProjectConfigRequest {
                                              .mode = lito::config::ConfigLoadMode::LocalDisabled,
                                              .overrides = rstd::move(patch_overrides),
                                          });
    ASSERT_TRUE(patched.is_ok());
    ASSERT_EQ(patched->sources.patches.len(), usize(1));
    EXPECT_EQ(patched->sources.patches[usize {}].git.as_str(),
              "https://example.com/source?a=b"_str);
    EXPECT_EQ(patched->sources.patches[usize {}].path.as_path(), patch_directory.as_path());
}

TEST_F(Config, PackagePatchesKeepSourceAndPackageIdentity) {
    const ProjectFile files[] = {
        { ".lito/config.toml"_str, R"toml([patch.litocpp]
rstd-std = { path = "rstd" }
licrypto = { path = "licrypto" }
)toml"_str },
        { "rstd/.keep"_str, ""_str },
        { "licrypto/.keep"_str, ""_str },
    };
    auto project = materialize("package-patches"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto loaded = lito::config::load_project_config(project->root.as_path());
    ASSERT_TRUE(loaded.is_ok());
    ASSERT_EQ(loaded->sources.package_patches.len(), usize(2));

    const auto& licrypto = loaded->sources.package_patches[usize {}];
    EXPECT_EQ(licrypto.source.as_str(), "litocpp"_str);
    EXPECT_EQ(licrypto.package.as_str(), "licrypto"_str);
    EXPECT_EQ(licrypto.path.as_path(),
              project->root.join(PathBuf::from("licrypto"_str).as_path()).as_path());

    const auto& rstd = loaded->sources.package_patches[usize(1)];
    EXPECT_EQ(rstd.source.as_str(), "litocpp"_str);
    EXPECT_EQ(rstd.package.as_str(), "rstd-std"_str);
    EXPECT_EQ(rstd.path.as_path(),
              project->root.join(PathBuf::from("rstd"_str).as_path()).as_path());
}

TEST_F(Config, EnvironmentFlagsAppendToTheirLanguageAndLinkDomains) {
    auto c_flags   = EnvironmentVariableGuard("CFLAGS"_str, "-DC_ENV=1"_str);
    auto cxx_flags = EnvironmentVariableGuard("CXXFLAGS"_str, "-DCPP_ENV='two words'"_str);
    auto ld_flags  = EnvironmentVariableGuard("LDFLAGS"_str, "-Wl,--gc-sections"_str);
    auto project   = config("environment-build-flags"_str, R"toml([build]
options = ["-DCPP_CONFIG=1"]
linker-options = ["-Wl,--as-needed"]

[build.c]
options = ["-DC_CONFIG=1"]
)toml"_str);
    ASSERT_TRUE(project.is_ok());

    auto ignored = lito::config::load_project_config(project->root.as_path());
    ASSERT_TRUE(ignored.is_ok());
    EXPECT_EQ(ignored->build_options.cpp.len(), usize(1));
    EXPECT_EQ(ignored->build_options.c.len(), usize(1));
    EXPECT_EQ(ignored->build_options.linker.len(), usize(1));

    auto appended = lito::config::load_project_config(
        project->root.as_path(),
        lito::config::ProjectConfigRequest {
            .environment_flags = lito::config::EnvironmentFlagPolicy::Append,
        });
    ASSERT_TRUE(appended.is_ok());
    ASSERT_EQ(appended->build_options.cpp.len(), usize(2));
    EXPECT_EQ(appended->build_options.cpp[usize(1)].source.as_str(), "CXXFLAGS"_str);
    ASSERT_EQ(appended->build_options.cpp[usize(1)].arguments.len(), usize(1));
    EXPECT_EQ(appended->build_options.cpp[usize(1)].arguments[usize {}].as_str(),
              "-DCPP_ENV=two words"_str);
    ASSERT_EQ(appended->build_options.c.len(), usize(2));
    EXPECT_EQ(appended->build_options.c[usize(1)].source.as_str(), "CFLAGS"_str);
    ASSERT_EQ(appended->build_options.linker.len(), usize(2));
    EXPECT_EQ(appended->build_options.linker[usize(1)].source.as_str(), "LDFLAGS"_str);
}

TEST_F(Config, InvalidBuildOptionConfigurationAndEnvironmentAreSourceAware) {
    auto unknown = config("build-options-unknown"_str, "[build.c]\nunknown = true\n"_str);
    ASSERT_TRUE(unknown.is_ok());
    auto unknown_result = lito::config::load_project_config(unknown->root.as_path());
    ASSERT_TRUE(unknown_result.is_err());
    EXPECT_TRUE(error_chain_text(unknown_result.unwrap_err())
                    .as_str()
                    .contains("unknown field: unknown at $.build.c.unknown"_str));

    auto invalid = config("build-options-invalid"_str, "[build]\noptions = [\"\"]\n"_str);
    ASSERT_TRUE(invalid.is_ok());
    auto invalid_result = lito::config::load_project_config(invalid->root.as_path());
    ASSERT_TRUE(invalid_result.is_err());
    EXPECT_TRUE(error_chain_text(invalid_result.unwrap_err())
                    .as_str()
                    .contains("invalid value: compiler option must not be empty at "
                              "$.build.options[0]"_str));

    auto cxx_flags   = EnvironmentVariableGuard("CXXFLAGS"_str, "-DVALUE='unterminated"_str);
    auto environment = lito::config::load_project_config(
        invalid->root.as_path(),
        lito::config::ProjectConfigRequest {
            .mode              = lito::config::ConfigLoadMode::LocalDisabled,
            .environment_flags = lito::config::EnvironmentFlagPolicy::Append,
        });
    ASSERT_TRUE(environment.is_err());
    auto message = error_chain_text(environment.unwrap_err());
    EXPECT_TRUE(message.as_str().contains("CXXFLAGS"_str));
    EXPECT_TRUE(message.as_str().contains("unclosed quote"_str));
}

TEST_F(Config, NonUtf8EnvironmentFlagsAreRejectedWithTheirVariableName) {
    auto bytes = Vec<u8>::make();
    bytes.push(u8(0xff));
    auto value   = rstd::ffi::OsString::from_encoded_bytes_unchecked(rstd::move(bytes));
    auto c_flags = EnvironmentVariableGuard("CFLAGS"_str, value.as_os_str());
    auto project = empty_project("non-utf8-environment-build-flags"_str);
    ASSERT_TRUE(project.is_ok());
    auto loaded = lito::config::load_project_config(
        project->root.as_path(),
        lito::config::ProjectConfigRequest {
            .environment_flags = lito::config::EnvironmentFlagPolicy::Append,
        });
    ASSERT_TRUE(loaded.is_err());
    auto message = error_chain_text(loaded.unwrap_err());
    EXPECT_TRUE(message.as_str().contains("CFLAGS"_str));
    EXPECT_TRUE(message.as_str().contains("not valid UTF-8"_str));
}

TEST_F(Config, RuntimeOverridesReplaceScalarWithTable) {
    auto directory        = source_root("config-runtime-conflict"_str);
    auto config_directory = directory.join(PathBuf::from(".lito"_str).as_path());
    ASSERT_TRUE(rstd::fs::create_dir_all(config_directory.as_path()).is_ok());
    auto config = config_directory.join(PathBuf::from("config.toml"_str).as_path());
    ASSERT_TRUE(
        rstd::fs::write(config.as_path(), "toolchain = \"scalar\"\n"_str.as_bytes()).is_ok());
    auto original = lito::config::load_project_config(directory.as_path());
    ASSERT_TRUE(original.is_err());
    EXPECT_TRUE(error_chain_text(original.unwrap_err())
                    .as_str()
                    .contains("type mismatch: expected map, found string at $.toolchain"_str));
    auto overrides = Vec<String>::make();
    overrides.push("toolchain.cxx=clang++"_Str);
    auto loaded = lito::config::load_project_config(directory.as_path(),
                                                    lito::config::ProjectConfigRequest {
                                                        .overrides = rstd::move(overrides),
                                                    });
    ASSERT_TRUE(loaded.is_ok());
    EXPECT_EQ(loaded->toolchain.cxx.as_path(), PathBuf::from("clang++"_str).as_path());
    auto persisted = lito::config::load_project_config(directory.as_path());
    EXPECT_TRUE(persisted.is_err());
}

TEST_F(Config, PersistedConfigSetGetUnsetIsAtomicAndValidated) {
    auto directory = source_root("config-persistence"_str);
    ASSERT_TRUE(rstd::fs::create_dir_all(directory.as_path()).is_ok());

    auto path = lito::config::project_config_path(directory.as_path());
    ASSERT_TRUE(path.is_ok());
    EXPECT_EQ(path->as_path(),
              directory.join(PathBuf::from(".lito/config.toml"_str).as_path()).as_path());

    auto set = lito::config::set_persisted_config(
        directory.as_path(), "lock.path"_str, ".lito/lito.lock"_str);
    ASSERT_TRUE(set.is_ok());
    EXPECT_EQ(set->key.as_str(), "lock.path"_str);

    auto get = lito::config::get_persisted_config(directory.as_path(), Some("lock.path"_Str));
    ASSERT_TRUE(get.is_ok());
    EXPECT_EQ(get->output.as_str(), "\".lito/lito.lock\"\n"_str);

    auto before_invalid = rstd::fs::read_to_string(path->as_path());
    ASSERT_TRUE(before_invalid.is_ok());
    auto invalid =
        lito::config::set_persisted_config(directory.as_path(), "unknown"_str, "value"_str);
    EXPECT_TRUE(invalid.is_err());
    auto after_invalid = rstd::fs::read_to_string(path->as_path());
    ASSERT_TRUE(after_invalid.is_ok());
    EXPECT_EQ(after_invalid->as_str(), before_invalid->as_str());

    ASSERT_TRUE(rstd::fs::write(path->as_path(), "[lock]\npath = 7\n"_str.as_bytes()).is_ok());
    auto repaired = lito::config::set_persisted_config(
        directory.as_path(), "lock.path"_str, ".lito/lito.lock"_str);
    ASSERT_TRUE(repaired.is_ok());

    auto unset = lito::config::unset_persisted_config(directory.as_path(), "lock.path"_str);
    ASSERT_TRUE(unset.is_ok());
    auto whole = lito::config::get_persisted_config(directory.as_path(), None());
    ASSERT_TRUE(whole.is_ok());
    EXPECT_EQ(whole->output.as_str(), "\n"_str);

    ASSERT_TRUE(rstd::fs::write(path->as_path(), "unknown = 1\n"_str.as_bytes()).is_ok());
    auto repaired_unknown =
        lito::config::unset_persisted_config(directory.as_path(), "unknown"_str);
    ASSERT_TRUE(repaired_unknown.is_ok());
    whole = lito::config::get_persisted_config(directory.as_path(), None());
    ASSERT_TRUE(whole.is_ok());
    EXPECT_EQ(whole->output.as_str(), "\n"_str);

    auto missing = lito::config::get_persisted_config(directory.as_path(), Some("lock.path"_Str));
    EXPECT_TRUE(missing.is_err());
}

TEST_F(Config, PersistedHostToolShorthandOnlyUpdatesExecutable) {
    auto project =
        config("persisted-host-tool-shorthand"_str, "[tools]\ncmake = \"initial-cmake\"\n"_str);
    ASSERT_TRUE(project.is_ok());

    auto generator = lito::config::set_persisted_config(
        project->root.as_path(), "tools.cmake.generator"_str, "Ninja"_str);
    ASSERT_TRUE(generator.is_ok());
    auto executable = lito::config::set_persisted_config(
        project->root.as_path(), "tools.cmake"_str, "updated-cmake"_str);
    ASSERT_TRUE(executable.is_ok());

    auto loaded = lito::config::load_project_config(project->root.as_path());
    ASSERT_TRUE(loaded.is_ok());
    EXPECT_EQ(loaded->tools.cmake.as_path(), PathBuf::from("updated-cmake"_str).as_path());
    EXPECT_EQ(loaded->cmake.generator.as_str(), "Ninja"_str);
}

TEST_F(Config, PersistedConfigRejectsSymlinkFiles) {
    auto directory        = source_root("config-symlink"_str);
    auto config_directory = directory.join(PathBuf::from(".lito"_str).as_path());
    ASSERT_TRUE(rstd::fs::create_dir_all(config_directory.as_path()).is_ok());
    auto target = directory.join(PathBuf::from("target.toml"_str).as_path());
    ASSERT_TRUE(
        rstd::fs::write(target.as_path(), "[lock]\npath = \"safe.lock\"\n"_str.as_bytes()).is_ok());
    auto config = config_directory.join(PathBuf::from("config.toml"_str).as_path());
    ASSERT_TRUE(rstd::fs::soft_link(target.as_path(), config.as_path()).is_ok());

    EXPECT_TRUE(lito::config::get_persisted_config(directory.as_path(), None()).is_err());
    EXPECT_TRUE(lito::config::set_persisted_config(
                    directory.as_path(), "lock.path"_str, ".lito/lito.lock"_str)
                    .is_err());
    auto unchanged = rstd::fs::read_to_string(target.as_path());
    ASSERT_TRUE(unchanged.is_ok());
    EXPECT_EQ(unchanged->as_str(), "[lock]\npath = \"safe.lock\"\n"_str);
}
