#include <rstd/test/gtest.hpp>

import rstd;
import rstd.test;
import lito.cpp;
import lito.core;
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

class BuildProfile : public ProjectFixture {
protected:
    auto profile_project(ref<str> name)
        -> lito::source::SourceTreeResult<lito::source::SourceMaterialization> {
        auto tree = build_profile_project_tree();
        if (tree.is_err()) return Err(rstd::move(tree).unwrap_err());
        return materialize(name, *tree);
    }

    auto manifest_project(ref<str> name, ref<str> contents)
        -> lito::source::SourceTreeResult<lito::source::SourceMaterialization> {
        const ProjectFile files[] = {
            { "lito.toml"_str, contents },
        };
        return materialize(name, files);
    }
};

auto profile_bool(const lito::manifest::BooleanProfileSetting& setting) -> bool {
    return setting.default_value();
}

TEST_F(BuildProfile, ProjectProfileDefaultsAndRootOwnershipAreTyped) {
    auto default_project = profile_project("defaults"_str);
    ASSERT_TRUE(default_project.is_ok());
    auto defaults = lito::package::resolve_package_graph(default_project->root.as_path());
    ASSERT_TRUE(defaults.is_ok());
    auto default_profile =
        lito::manifest::resolve_build_profile(defaults->profile, build_profile("debug"_str));
    ASSERT_TRUE(default_profile.is_ok());
    EXPECT_TRUE(profile_bool(default_profile->exceptions));
    EXPECT_TRUE(profile_bool(default_profile->rtti));
    EXPECT_FALSE(default_profile->safety);

    auto disabled_project = manifest_project("disabled"_str, R"toml([package]
name = "fixture-profile-disabled"
version = "0.1.0"

[[bin]]
link-stdlib = false
name = "profile-disabled"
sources = ["main.cpp"]

[profile]
exceptions = false
rtti = false
)toml"_str);
    ASSERT_TRUE(disabled_project.is_ok());
    auto disabled = lito::package::resolve_package_graph(disabled_project->root.as_path());
    ASSERT_TRUE(disabled.is_ok());
    auto disabled_profile =
        lito::manifest::resolve_build_profile(disabled->profile, build_profile("release"_str));
    ASSERT_TRUE(disabled_profile.is_ok());
    EXPECT_FALSE(profile_bool(disabled_profile->exceptions));
    EXPECT_FALSE(profile_bool(disabled_profile->rtti));

    const ProjectFile workspace_files[] = {
        {
            "lito.toml"_str,
            R"toml([workspace]
name = "fixture-workspace-profile"
members = ["app"]

[workspace.package]
version = "0.1.0"

[profile]
rtti = false

[profile.plain]
safety = true
)toml"_str,
        },
        {
            "app/lito.toml"_str,
            R"toml([package]
name = "fixture-workspace-profile-app"
version.workspace = true

[[bin]]
link-stdlib = false
name = "workspace-profile-app"
sources = ["main.cpp"]
)toml"_str,
        },
    };
    auto workspace_project = materialize("workspace"_str, workspace_files);
    ASSERT_TRUE(workspace_project.is_ok());
    auto workspace = lito::package::resolve_package_graph(workspace_project->root.as_path());
    ASSERT_TRUE(workspace.is_ok());
    auto workspace_profile =
        lito::manifest::resolve_build_profile(workspace->profile, build_profile("plain"_str));
    ASSERT_TRUE(workspace_profile.is_ok());
    EXPECT_TRUE(workspace_profile->exceptions.is_delegated());
    EXPECT_TRUE(workspace_profile->rtti.is_delegated());
    EXPECT_TRUE(profile_bool(workspace_profile->exceptions));
    EXPECT_FALSE(profile_bool(workspace_profile->rtti));
    EXPECT_TRUE(workspace_profile->safety);

    const ProjectFile dependency_files[] = {
        {
            "root/lito.toml"_str,
            R"toml([package]
name = "fixture-profile-dependency-root"
version = "0.1.0"

[[bin]]
link-stdlib = false
name = "profile-dependency-root"
sources = ["main.cpp"]

[dependencies.fixture-profile-dependency]
path = "../dependency"
)toml"_str,
        },
        {
            "dependency/lito.toml"_str,
            R"toml([package]
name = "fixture-profile-dependency"
version = "0.1.0"

[lib]
name = "fixture-profile-dependency"
module = "fixture.profile_dependency"
archive = "fixture-profile-dependency"
sources = ["library.cppm"]

[profile]
exceptions = false
rtti = false

[profile.debug]
safety = true
)toml"_str,
        },
    };
    auto dependency_project = materialize("dependency"_str, dependency_files);
    ASSERT_TRUE(dependency_project.is_ok());
    auto dependency_root = dependency_project->root.join(PathBuf::from("root"_str).as_path());
    auto dependency      = lito::package::resolve_package_graph(dependency_root.as_path());
    ASSERT_TRUE(dependency.is_ok());
    auto dependency_profile =
        lito::manifest::resolve_build_profile(dependency->profile, build_profile("debug"_str));
    ASSERT_TRUE(dependency_profile.is_ok());
    EXPECT_TRUE(profile_bool(dependency_profile->exceptions));
    EXPECT_TRUE(profile_bool(dependency_profile->rtti));
    EXPECT_FALSE(dependency_profile->safety);
}

TEST_F(BuildProfile, InstallRunpathPreservesInheritanceAndExplicitEmpty) {
    auto project = manifest_project("install-runpath"_str, R"toml([package]
name = "fixture-install-runpath"
version = "0.1.0"

[[bin]]
name = "fixture-install-runpath"
link-stdlib = false
sources = ["main.cpp"]

[profile.release]
runpath = ["$ORIGIN/../lib", "/opt/project/lib", "$ORIGIN"]

[profile.inherited]
inherits = "release"

[profile.own]
inherits = "release"
runpath = ["/opt/own"]

[profile.cleared]
inherits = "release"
runpath = []
)toml"_str);
    ASSERT_TRUE(project.is_ok());
    auto graph = lito::package::resolve_package_graph(project->root.as_path());
    ASSERT_TRUE(graph.is_ok());
    auto inherited =
        lito::manifest::resolve_build_profile(graph->profile, build_profile("inherited"_str));
    ASSERT_TRUE(inherited.is_ok() && inherited->runpath.is_some());
    auto& paths = inherited->runpath->paths();
    ASSERT_EQ(paths.len(), usize(3));
    EXPECT_EQ(paths[usize {}], "$ORIGIN/../lib"_str);
    EXPECT_EQ(paths[usize(1)], "/opt/project/lib"_str);
    EXPECT_EQ(paths[usize(2)], "$ORIGIN"_str);

    auto own = lito::manifest::resolve_build_profile(graph->profile, build_profile("own"_str));
    ASSERT_TRUE(own.is_ok() && own->runpath.is_some());
    ASSERT_EQ(own->runpath->paths().len(), usize(1));
    EXPECT_EQ(own->runpath->paths()[usize {}], "/opt/own"_str);

    auto cleared =
        lito::manifest::resolve_build_profile(graph->profile, build_profile("cleared"_str));
    ASSERT_TRUE(cleared.is_ok() && cleared->runpath.is_some());
    EXPECT_TRUE(cleared->runpath->paths().is_empty());

    auto omitted =
        lito::manifest::resolve_build_profile(graph->profile, build_profile("debug"_str));
    ASSERT_TRUE(omitted.is_ok());
    EXPECT_TRUE(omitted->runpath.is_none());
}

TEST_F(BuildProfile, ManifestDiagnosesInvalidInstallRunpathEntries) {
    auto project = manifest_project("invalid-install-runpath"_str, R"toml([package]
name = "fixture-invalid-install-runpath"
version = "0.1.0"

[[bin]]
name = "fixture-invalid-install-runpath"
link-stdlib = false
sources = ["main.cpp"]

[profile.release]
runpath = ["$ORIGIN", "relative/lib"]
)toml"_str);
    ASSERT_TRUE(project.is_ok());
    auto result = lito::manifest::load_package_manifest(project->root.as_path());
    ASSERT_TRUE(result.is_err());
    EXPECT_TRUE(error_chain_text(result.unwrap_err())
                    .as_str()
                    .contains("manifest.profile.release.runpath[1]"_str));
}

TEST_F(BuildProfile, SafetyIsInheritedAndProjectConfigurationCanOverrideIt) {
    auto project = manifest_project("profile-safety"_str, R"toml([package]
name = "fixture-profile-safety"
version = "0.1.0"

[[bin]]
name = "profile-safety"
sources = ["main.cpp"]

[profile.ci]
inherits = "debug"
safety = true

[profile.extended]
inherits = "ci"

[profile.unchecked]
inherits = "ci"
safety = false
)toml"_str);
    ASSERT_TRUE(project.is_ok());
    auto graph = lito::package::resolve_package_graph(project->root.as_path());
    ASSERT_TRUE(graph.is_ok());
    auto parser = lito::make_clang_cpp_argument_parser();
    ASSERT_TRUE(parser.is_ok());

    const struct {
        ref<str>     name;
        Option<bool> override_value;
        bool         expected;
    } cases[] = {
        { "debug"_str, None(), false },   { "ci"_str, None(), true },
        { "extended"_str, None(), true }, { "unchecked"_str, None(), false },
        { "ci"_str, Some(false), false }, { "unchecked"_str, Some(true), true },
    };
    for (const auto& test : cases) {
        auto input                  = configuration();
        input.global_options.safety = test.override_value;
        auto resolved =
            lito::cpp::make_profile_spec(input, graph->profile, build_profile(test.name), *parser);
        ASSERT_TRUE(resolved.is_ok());
        EXPECT_EQ(resolved->safety, test.expected);
    }
}

TEST_F(BuildProfile, HostExceptionsOverrideIsInheritedAndIsolated) {
    auto project = manifest_project("host-profile"_str, R"toml([package]
name = "host-profile"
version = "0.1.0"
[lib]
module = "host.profile"

[profile.base]
exceptions = true
rtti = false

[profile.tools]
inherits = "release"
host-exceptions = false

[profile.web]
inherits = "tools"
)toml"_str);
    ASSERT_TRUE(project.is_ok());
    auto graph = lito::package::resolve_package_graph(project->root.as_path());
    ASSERT_TRUE(graph.is_ok());
    const auto profiles = graph->profile.clone();
    auto       resolve  = [&](ref<str> name, lito::cpp::ProfileRole role) {
        return lito::cpp::make_profile_spec(configuration(),
                                            profiles,
                                            build_profile(name),
                                            lito::cpp::ParsedGlobalBuildOptions {},
                                            role);
    };
    auto target = resolve("web"_str, lito::cpp::ProfileRole::Target);
    auto host   = resolve("web"_str, lito::cpp::ProfileRole::Host);
    auto normal = resolve("release"_str, lito::cpp::ProfileRole::Host);
    ASSERT_TRUE(target.is_ok());
    ASSERT_TRUE(host.is_ok());
    ASSERT_TRUE(normal.is_ok());
    EXPECT_TRUE(target->cpp.language.exceptions);
    EXPECT_FALSE(host->cpp.language.exceptions);
    EXPECT_TRUE(normal->cpp.language.exceptions);
    EXPECT_FALSE(host->cpp.language.rtti);
    EXPECT_TRUE(lito::cpp::check_build_environment(*target, *host).is_some());
}

TEST_F(BuildProfile, BaseProfileIsInheritedAndSelectableProfilesCanOverrideIt) {
    auto project = manifest_project("base-profile"_str, R"toml([package]
name = "fixture-base-profile"
version = "0.1.0"

[[bin]]
link-stdlib = false
name = "base-profile"
sources = ["main.cpp"]

[profile.base]
exceptions = false
host-exceptions = true
rtti = false
safety = true

[profile.release]
host-exceptions = false
rtti = true
safety = false

[profile.perf]
inherits = "release"
exceptions = true
)toml"_str);
    ASSERT_TRUE(project.is_ok());
    auto graph = lito::package::resolve_package_graph(project->root.as_path());
    ASSERT_TRUE(graph.is_ok());

    auto debug = lito::manifest::resolve_build_profile(graph->profile, build_profile("debug"_str));
    auto plain = lito::manifest::resolve_build_profile(graph->profile, build_profile("plain"_str));
    auto release =
        lito::manifest::resolve_build_profile(graph->profile, build_profile("release"_str));
    auto perf = lito::manifest::resolve_build_profile(graph->profile, build_profile("perf"_str));
    ASSERT_TRUE(debug.is_ok());
    ASSERT_TRUE(plain.is_ok());
    ASSERT_TRUE(release.is_ok());
    ASSERT_TRUE(perf.is_ok());
    EXPECT_TRUE(debug->host_exceptions && *debug->host_exceptions);
    EXPECT_TRUE(plain->host_exceptions && *plain->host_exceptions);
    EXPECT_TRUE(release->host_exceptions && ! *release->host_exceptions);
    EXPECT_TRUE(perf->host_exceptions && ! *perf->host_exceptions);
    EXPECT_FALSE(debug->exceptions.is_delegated());
    EXPECT_FALSE(debug->rtti.is_delegated());
    EXPECT_FALSE(profile_bool(debug->exceptions));
    EXPECT_FALSE(profile_bool(debug->rtti));
    EXPECT_TRUE(debug->safety);
    EXPECT_TRUE(plain->exceptions.is_delegated());
    EXPECT_TRUE(plain->rtti.is_delegated());
    EXPECT_FALSE(profile_bool(plain->exceptions));
    EXPECT_FALSE(profile_bool(plain->rtti));
    EXPECT_TRUE(plain->safety);
    EXPECT_FALSE(release->exceptions.is_delegated());
    EXPECT_FALSE(release->rtti.is_delegated());
    EXPECT_FALSE(profile_bool(release->exceptions));
    EXPECT_TRUE(profile_bool(release->rtti));
    EXPECT_FALSE(release->safety);
    EXPECT_FALSE(perf->exceptions.is_delegated());
    EXPECT_FALSE(perf->rtti.is_delegated());
    EXPECT_TRUE(profile_bool(perf->exceptions));
    EXPECT_TRUE(profile_bool(perf->rtti));
    EXPECT_FALSE(perf->safety);
}

TEST_F(BuildProfile, LegacyDottedProfilePolicyMapsToBaseAndConflictsAreRejected) {
    auto legacy_project =
        manifest_project("legacy-dotted-profile"_str, R"toml(profile.exceptions = false
profile.rtti = false

[package]
name = "fixture-legacy-dotted-profile"
version = "0.1.0"

[[bin]]
link-stdlib = false
name = "legacy-dotted-profile"
sources = ["main.cpp"]
)toml"_str);
    ASSERT_TRUE(legacy_project.is_ok());
    auto legacy_graph = lito::package::resolve_package_graph(legacy_project->root.as_path());
    ASSERT_TRUE(legacy_graph.is_ok());
    auto legacy =
        lito::manifest::resolve_build_profile(legacy_graph->profile, build_profile("release"_str));
    ASSERT_TRUE(legacy.is_ok());
    EXPECT_FALSE(profile_bool(legacy->exceptions));
    EXPECT_FALSE(profile_bool(legacy->rtti));

    auto conflict_project = manifest_project("profile-base-conflict"_str, R"toml([package]
name = "fixture-profile-base-conflict"
version = "0.1.0"

[[bin]]
link-stdlib = false
name = "profile-base-conflict"
sources = ["main.cpp"]

[profile]
exceptions = false

[profile.base]
exceptions = false
)toml"_str);
    ASSERT_TRUE(conflict_project.is_ok());
    auto loaded = lito::manifest::load_manifest_document(conflict_project->root.as_path());
    ASSERT_TRUE(loaded.is_err());
    auto error = rstd::move(loaded).unwrap_err();
    ASSERT_TRUE(error.is_File());
    const auto& cause = error.as_File().source.cause;
    ASSERT_TRUE(cause.is_Schema());
    const auto& schema = cause.as_Schema().source;
    ASSERT_TRUE(schema.is_Domain());
    EXPECT_TRUE(schema.as_Domain().message.as_str().contains("manifest.profile.exceptions"_str));
    EXPECT_TRUE(
        schema.as_Domain().message.as_str().contains("manifest.profile.base.exceptions"_str));
}

TEST_F(BuildProfile, ProjectProfileKeepsCppPolicyAndOneCommonCodegenPolicy) {
    auto parser = lito::make_clang_cpp_argument_parser();
    ASSERT_TRUE(parser.is_ok());
    auto project = lito::manifest::ProjectProfile {
        .base =
            lito::manifest::BaseProfileDefinition {
                .exceptions = Some<bool>(false),
                .rtti       = Some<bool>(false),
            },
    };
    auto debug =
        lito::cpp::make_profile_spec(configuration(), project, build_profile("debug"_str), *parser);
    auto release = lito::cpp::make_profile_spec(
        configuration(), project, build_profile("release"_str), *parser);
    auto relwithdebinfo = lito::cpp::make_profile_spec(
        configuration(), project, build_profile("relwithdebinfo"_str), *parser);
    ASSERT_TRUE(debug.is_ok());
    ASSERT_TRUE(release.is_ok());
    ASSERT_TRUE(relwithdebinfo.is_ok());
    EXPECT_TRUE(debug->c_ndebug.is_none());
    EXPECT_TRUE(debug->cpp_ndebug.is_none());
    ASSERT_TRUE(release->c_ndebug.is_some());
    ASSERT_TRUE(release->cpp_ndebug.is_some());
    EXPECT_TRUE(*release->c_ndebug);
    EXPECT_TRUE(*release->cpp_ndebug);
    EXPECT_FALSE(debug->cpp.language.exceptions);
    EXPECT_FALSE(debug->cpp.language.rtti);
    EXPECT_FALSE(release->cpp.language.exceptions);
    EXPECT_FALSE(release->cpp.language.rtti);
    EXPECT_EQ(debug->c.standard, lito::manifest::CStandard::C99);
    EXPECT_EQ(release->c.standard, lito::manifest::CStandard::C99);
    ASSERT_EQ(debug->c.diagnostics.warnings.len(), usize(4));
    EXPECT_EQ(debug->c.diagnostics.warnings[usize {}].warning,
              lito::compiler::CompilerWarning::All);
    EXPECT_EQ(debug->c.diagnostics.warnings[usize(3)].warning,
              lito::compiler::CompilerWarning::ReturnTypeError);
    EXPECT_TRUE(debug->c.diagnostics.warnings[usize(3)].enabled);
    EXPECT_NE(debug->cpp.common.codegen.optimization, release->cpp.common.codegen.optimization);
    EXPECT_EQ(relwithdebinfo->family, lito::manifest::BuildProfileFamily::Release);
    ASSERT_TRUE(relwithdebinfo->cpp.common.codegen.optimization.is_some());
    ASSERT_TRUE(relwithdebinfo->cpp.common.codegen.debug_info.is_some());
    ASSERT_TRUE(relwithdebinfo->cpp.common.codegen.lto.is_some());
    EXPECT_EQ(*relwithdebinfo->cpp.common.codegen.optimization,
              lito::manifest::Optimization::Level2);
    EXPECT_EQ(*relwithdebinfo->cpp.common.codegen.debug_info, lito::manifest::DebugInfo::Full);
    EXPECT_EQ(*relwithdebinfo->cpp.common.codegen.lto, lito::manifest::Lto::Off);
    ASSERT_TRUE(relwithdebinfo->cpp_ndebug.is_some());
    EXPECT_TRUE(*relwithdebinfo->cpp_ndebug);
    EXPECT_EQ(debug->cpp.common.codegen.position_independent_code,
              lito::compiler::PositionIndependentMode::Default);
    EXPECT_EQ(release->cpp.common.codegen.position_independent_code,
              lito::compiler::PositionIndependentMode::Default);
}

TEST_F(BuildProfile, PthreadBuildOptionOwnsCompileAndLinkRequirements) {
    auto parser = lito::make_clang_cpp_argument_parser();
    ASSERT_TRUE(parser.is_ok());
    auto build_configuration = configuration();
    build_configuration.global_options.cpp.push(lito::config::BuildOptionInput {
        .arguments = strings("-pthread"_str),
        .source    = "config.build.options"_Str,
    });
    auto profile = lito::cpp::make_profile_spec(build_configuration,
                                                lito::manifest::ProjectProfile {},
                                                build_profile("debug"_str),
                                                *parser);
    ASSERT_TRUE(profile.is_ok());
    EXPECT_TRUE(lito::compiler::uses_posix_threads(profile->cpp.common));
    EXPECT_FALSE(lito::compiler::uses_posix_threads(profile->c.common));
    EXPECT_TRUE(profile->cpp_link_requirements.posix_threads);
    EXPECT_FALSE(profile->c_link_requirements.posix_threads);
    ASSERT_EQ(profile->cpp_link_requirements.thread_sources.len(), usize(1));
    EXPECT_EQ(profile->cpp_link_requirements.thread_sources[usize {}].as_str(),
              "config.build.options"_str);
}

TEST_F(BuildProfile, GlobalVendorOptionsRemainInTheCppLanguageDomain) {
    auto parser = lito::make_clang_cpp_argument_parser();
    ASSERT_TRUE(parser.is_ok());
    auto build_configuration = configuration();
    build_configuration.global_options.cpp.push(lito::config::BuildOptionInput {
        .arguments = strings("-funknown-lito-option"_str),
        .source    = "config.build.options"_Str,
    });
    auto profile = lito::cpp::make_profile_spec(build_configuration,
                                                lito::manifest::ProjectProfile {},
                                                build_profile("debug"_str),
                                                *parser);
    ASSERT_TRUE(profile.is_ok());
    ASSERT_EQ(profile->cpp.vendor.len(), usize(1));
    EXPECT_EQ(profile->cpp.vendor[usize {}].value.as_str(), "-funknown-lito-option"_str);
    EXPECT_TRUE(profile->c.vendor.is_empty());
}

TEST_F(BuildProfile, GlobalCOptionsRemainInTheCLanguageDomain) {
    auto parser = lito::make_clang_cpp_argument_parser();
    ASSERT_TRUE(parser.is_ok());
    auto build_configuration = configuration();
    build_configuration.global_options.c.push(lito::config::BuildOptionInput {
        .arguments = strings("-pthread"_str),
        .source    = "CFLAGS"_Str,
    });
    auto profile = lito::cpp::make_profile_spec(build_configuration,
                                                lito::manifest::ProjectProfile {},
                                                build_profile("debug"_str),
                                                *parser);
    ASSERT_TRUE(profile.is_ok());
    EXPECT_TRUE(lito::compiler::uses_posix_threads(profile->c.common));
    EXPECT_FALSE(lito::compiler::uses_posix_threads(profile->cpp.common));
    EXPECT_TRUE(profile->c_link_requirements.posix_threads);
    EXPECT_FALSE(profile->cpp_link_requirements.posix_threads);
    ASSERT_EQ(profile->c_link_requirements.thread_sources.len(), usize(1));
    EXPECT_EQ(profile->c_link_requirements.thread_sources[usize {}].as_str(), "CFLAGS"_str);
}

TEST_F(BuildProfile, HostProjectionKeepsOnlyProfileOwnedOptions) {
    auto parser = lito::make_clang_cpp_argument_parser();
    ASSERT_TRUE(parser.is_ok());
    auto options   = lito::config::ProjectBuildOptions {};
    options.safety = Some(false);
    options.cpp.push(lito::config::BuildOptionInput {
        .arguments = strings("-O2"_str,
                             "-g"_str,
                             "-flto=thin"_str,
                             "-Wp,-DPROJECT,-DNDEBUG"_str,
                             "-fno-exceptions"_str,
                             "-fno-rtti"_str,
                             "--target=x86_64-unknown-linux-gnu"_str,
                             "-fno-builtin"_str),
        .source    = "CXXFLAGS"_Str,
    });
    options.c.push(lito::config::BuildOptionInput {
        .arguments = strings(
            "-O1"_str, "-DNDEBUG"_str, "--target=x86_64-unknown-linux-gnu"_str, "-fno-builtin"_str),
        .source = "CFLAGS"_Str,
    });
    options.linker.push(lito::config::BuildOptionInput {
        .arguments =
            strings("-flto=auto"_str, "-Wl,--as-needed,--strip-debug,-rpath,$ORIGIN/lib"_str),
        .source = "LDFLAGS"_Str,
    });

    auto parsed = lito::cpp::parse_build_arguments(options, *parser);
    ASSERT_TRUE(parsed.is_ok());
    auto        host      = lito::cpp::project_host_profile_options(*parsed, options.safety);
    const auto& projected = host.sources;
    ASSERT_TRUE(projected.safety.is_some());
    EXPECT_FALSE(*projected.safety);
    ASSERT_EQ(projected.cpp.len(), usize(6));
    EXPECT_EQ(projected.cpp[usize {}].arguments[usize {}].as_str(), "-O2"_str);
    EXPECT_EQ(projected.cpp[usize(1)].arguments[usize {}].as_str(), "-g"_str);
    EXPECT_EQ(projected.cpp[usize(2)].arguments[usize {}].as_str(), "-flto=thin"_str);
    EXPECT_EQ(projected.cpp[usize(3)].arguments[usize {}].as_str(), "-fno-exceptions"_str);
    EXPECT_EQ(projected.cpp[usize(4)].arguments[usize {}].as_str(), "-fno-rtti"_str);
    EXPECT_EQ(projected.cpp[usize(5)].arguments[usize {}].as_str(), "-DNDEBUG"_str);
    ASSERT_EQ(projected.c.len(), usize(2));
    EXPECT_EQ(projected.c[usize {}].arguments[usize {}].as_str(), "-O1"_str);
    EXPECT_EQ(projected.c[usize(1)].arguments[usize {}].as_str(), "-DNDEBUG"_str);
    ASSERT_EQ(projected.linker.len(), usize(2));
    EXPECT_EQ(projected.linker[usize {}].arguments[usize {}].as_str(), "-flto=auto"_str);
    EXPECT_EQ(projected.linker[usize(1)].arguments[usize {}].as_str(), "-Wl,--strip-debug"_str);
    ASSERT_EQ(host.arguments.linker.len(), usize(1));
    const auto& host_link = host.arguments.linker[usize {}];
    EXPECT_TRUE(host_link.requirements.runtime_search_paths.is_empty());
    ASSERT_EQ(host_link.arguments.tokens.len(), usize(2));
    EXPECT_EQ(host_link.arguments.tokens[usize(1)].as_str(), "-Wl,--strip-debug"_str);
    const auto& target_link = parsed->linker[usize {}];
    ASSERT_EQ(target_link.requirements.runtime_search_paths.len(), usize(1));
    ASSERT_EQ(target_link.arguments.tokens.len(), usize(2));
    EXPECT_EQ(target_link.arguments.tokens[usize(1)].as_str(), "-Wl,--as-needed,--strip-debug"_str);
}

TEST_F(BuildProfile, ForwardedNdebugFollowsOrdinaryMacrosAcrossOptionSources) {
    auto parser = lito::make_clang_cpp_argument_parser();
    ASSERT_TRUE(parser.is_ok());
    auto input = configuration();
    input.global_options.cpp.push(lito::config::BuildOptionInput {
        .arguments = strings("-Wp,-UNDEBUG"_str),
        .source    = "config.build.options"_Str,
    });
    input.global_options.cpp.push(lito::config::BuildOptionInput {
        .arguments = strings("-DNDEBUG"_str),
        .source    = "CXXFLAGS"_Str,
    });
    input.global_options.c.push(lito::config::BuildOptionInput {
        .arguments = strings("-Xpreprocessor"_str, "-DNDEBUG"_str),
        .source    = "config.build.c.options"_Str,
    });
    input.global_options.c.push(lito::config::BuildOptionInput {
        .arguments = strings("-UNDEBUG"_str),
        .source    = "CFLAGS"_Str,
    });
    auto profile = lito::cpp::make_profile_spec(
        input, lito::manifest::ProjectProfile {}, build_profile("plain"_str), *parser);
    ASSERT_TRUE(profile.is_ok());
    ASSERT_TRUE(profile->cpp_ndebug.is_some());
    EXPECT_FALSE(*profile->cpp_ndebug);
    ASSERT_TRUE(profile->c_ndebug.is_some());
    EXPECT_TRUE(*profile->c_ndebug);
    EXPECT_EQ(profile->cpp_sources.ndebug->as_str(), "config.build.options"_str);
    EXPECT_EQ(profile->c_sources.ndebug->as_str(), "config.build.c.options"_str);

    input.global_options.cpp.clear();
    auto fixed = lito::cpp::make_profile_spec(
        input, lito::manifest::ProjectProfile {}, build_profile("debug"_str), *parser);
    ASSERT_TRUE(fixed.is_err());
    auto error = rstd::move(fixed).unwrap_err();
    ASSERT_TRUE(error.is_Message());
    EXPECT_TRUE(error.as_Message().message.as_str().contains("NDEBUG"_str));
    EXPECT_TRUE(error.as_Message().message.as_str().contains("config.build.c.options"_str));
}

TEST_F(BuildProfile, ExceptionFlagsRespectLanguageOwnership) {
    auto parser = lito::make_clang_cpp_argument_parser();
    ASSERT_TRUE(parser.is_ok());

    auto equivalent = configuration();
    equivalent.global_options.cpp.push(lito::config::BuildOptionInput {
        .arguments = strings("-fexceptions"_str, "-frtti"_str),
        .source    = "CXXFLAGS"_Str,
    });
    auto equivalent_profile = lito::cpp::make_profile_spec(
        equivalent, lito::manifest::ProjectProfile {}, build_profile("debug"_str), *parser);
    ASSERT_TRUE(equivalent_profile.is_ok());
    EXPECT_TRUE(equivalent_profile->cpp.language.exceptions);
    EXPECT_TRUE(equivalent_profile->cpp.language.rtti);

    auto conflicting = configuration();
    conflicting.global_options.cpp.push(lito::config::BuildOptionInput {
        .arguments = strings("-fno-exceptions"_str),
        .source    = "CXXFLAGS"_Str,
    });
    auto conflicting_profile = lito::cpp::make_profile_spec(
        conflicting, lito::manifest::ProjectProfile {}, build_profile("debug"_str), *parser);
    ASSERT_TRUE(conflicting_profile.is_err());
    auto conflict = rstd::move(conflicting_profile).unwrap_err();
    ASSERT_TRUE(conflict.is_Message());
    EXPECT_TRUE(conflict.as_Message().message.as_str().contains("sets exceptions"_str));
    EXPECT_TRUE(conflict.as_Message().message.as_str().contains("selected profile 'debug'"_str));

    auto plain_project = lito::manifest::ProjectProfile {
        .base =
            lito::manifest::BaseProfileDefinition {
                .exceptions = Some<bool>(false),
                .rtti       = Some<bool>(false),
            },
    };
    auto plain_override = configuration();
    plain_override.global_options.cpp.push(lito::config::BuildOptionInput {
        .arguments = strings("-fexceptions"_str, "-frtti"_str),
        .source    = "CXXFLAGS"_Str,
    });
    auto plain_profile = lito::cpp::make_profile_spec(
        plain_override, plain_project, build_profile("plain"_str), *parser);
    ASSERT_TRUE(plain_profile.is_ok());
    EXPECT_TRUE(plain_profile->cpp.language.exceptions);
    EXPECT_TRUE(plain_profile->cpp.language.rtti);
    EXPECT_EQ(plain_profile->cpp_language_sources.exceptions.as_str(), "CXXFLAGS"_str);
    EXPECT_EQ(plain_profile->cpp_language_sources.rtti.as_str(), "CXXFLAGS"_str);

    auto c_flags = configuration();
    c_flags.global_options.c.push(lito::config::BuildOptionInput {
        .arguments = strings("-fexceptions"_str),
        .source    = "CFLAGS"_Str,
    });
    auto c_profile = lito::cpp::make_profile_spec(
        c_flags, lito::manifest::ProjectProfile {}, build_profile("debug"_str), *parser);
    ASSERT_TRUE(c_profile.is_ok());
    ASSERT_EQ(c_profile->c.vendor.len(), usize(1));
    EXPECT_EQ(c_profile->c.vendor[usize {}].value.as_str(), "-fexceptions"_str);
    EXPECT_EQ(c_profile->c.vendor[usize {}].effect, lito::c::CVendorOptionEffect::Codegen);
}

TEST_F(BuildProfile, GlobalLanguageAndLinkOptionsHaveIndependentIdentities) {
    auto parser = lito::make_clang_cpp_argument_parser();
    ASSERT_TRUE(parser.is_ok());
    auto baseline = lito::cpp::make_profile_spec(
        configuration(), lito::manifest::ProjectProfile {}, build_profile("debug"_str), *parser);
    ASSERT_TRUE(baseline.is_ok());

    auto cpp_configuration = configuration();
    cpp_configuration.global_options.cpp.push(lito::config::BuildOptionInput {
        .arguments = strings("-DCPP_IDENTITY=1"_str),
        .source    = "CXXFLAGS"_Str,
    });
    auto cpp = lito::cpp::make_profile_spec(
        cpp_configuration, lito::manifest::ProjectProfile {}, build_profile("debug"_str), *parser);
    ASSERT_TRUE(cpp.is_ok());
    EXPECT_NE(lito::cpp::cpp_compile_identity(cpp->cpp).as_str(),
              lito::cpp::cpp_compile_identity(baseline->cpp).as_str());
    EXPECT_NE(lito::cpp::cpp_scan_identity(cpp->cpp).as_str(),
              lito::cpp::cpp_scan_identity(baseline->cpp).as_str());
    EXPECT_EQ(lito::c::c_compile_identity(cpp->c).as_str(),
              lito::c::c_compile_identity(baseline->c).as_str());

    auto c_configuration = configuration();
    c_configuration.global_options.c.push(lito::config::BuildOptionInput {
        .arguments = strings("-DC_IDENTITY=1"_str),
        .source    = "CFLAGS"_Str,
    });
    auto c = lito::cpp::make_profile_spec(
        c_configuration, lito::manifest::ProjectProfile {}, build_profile("debug"_str), *parser);
    ASSERT_TRUE(c.is_ok());
    EXPECT_NE(lito::c::c_compile_identity(c->c).as_str(),
              lito::c::c_compile_identity(baseline->c).as_str());
    EXPECT_NE(lito::c::c_scan_identity(c->c).as_str(),
              lito::c::c_scan_identity(baseline->c).as_str());
    EXPECT_EQ(lito::cpp::cpp_compile_identity(c->cpp).as_str(),
              lito::cpp::cpp_compile_identity(baseline->cpp).as_str());

    auto link_configuration = configuration();
    link_configuration.global_options.linker.push(lito::config::BuildOptionInput {
        .arguments = strings("-Wl,--as-needed"_str),
        .source    = "LDFLAGS"_Str,
    });
    auto link = lito::cpp::make_profile_spec(
        link_configuration, lito::manifest::ProjectProfile {}, build_profile("debug"_str), *parser);
    ASSERT_TRUE(link.is_ok());
    EXPECT_EQ(lito::cpp::cpp_compile_identity(link->cpp).as_str(),
              lito::cpp::cpp_compile_identity(baseline->cpp).as_str());
    EXPECT_EQ(lito::c::c_compile_identity(link->c).as_str(),
              lito::c::c_compile_identity(baseline->c).as_str());
}

TEST_F(BuildProfile, BuildProfilesResolveCargoStyleValuesAndInheritance) {
    auto project = profile_project("profile-values"_str);
    ASSERT_TRUE(project.is_ok());
    auto graph = lito::package::resolve_package_graph(project->root.as_path());
    ASSERT_TRUE(graph.is_ok());

    auto perf = lito::manifest::resolve_build_profile(graph->profile, build_profile("perf"_str));
    ASSERT_TRUE(perf.is_ok());
    EXPECT_EQ(perf->family, lito::manifest::BuildProfileFamily::Release);
    ASSERT_TRUE(perf->optimization.fixed.is_some());
    ASSERT_TRUE(perf->debug_info.fixed.is_some());
    ASSERT_TRUE(perf->strip.fixed.is_some());
    ASSERT_TRUE(perf->lto.fixed.is_some());
    ASSERT_TRUE(perf->ndebug.fixed.is_some());
    EXPECT_EQ(*perf->optimization.fixed, lito::manifest::Optimization::Level2);
    EXPECT_EQ(*perf->debug_info.fixed, lito::manifest::DebugInfo::LineTablesOnly);
    EXPECT_EQ(*perf->strip.fixed, lito::artifact::StripMode::None);
    EXPECT_EQ(*perf->lto.fixed, lito::manifest::Lto::Off);
    EXPECT_TRUE(*perf->ndebug.fixed);

    auto aliases =
        lito::manifest::resolve_build_profile(graph->profile, build_profile("aliases"_str));
    ASSERT_TRUE(aliases.is_ok());
    EXPECT_EQ(*aliases->optimization.fixed, lito::manifest::Optimization::SizeMin);
    EXPECT_EQ(*aliases->debug_info.fixed, lito::manifest::DebugInfo::Limited);
    EXPECT_EQ(*aliases->strip.fixed, lito::artifact::StripMode::Symbols);
    EXPECT_EQ(*aliases->lto.fixed, lito::manifest::Lto::Fat);

    auto packaging =
        lito::manifest::resolve_build_profile(graph->profile, build_profile("packaging"_str));
    ASSERT_TRUE(packaging.is_ok());
    EXPECT_EQ(packaging->family, lito::manifest::BuildProfileFamily::Plain);
    EXPECT_TRUE(packaging->optimization.is_delegated());
    EXPECT_TRUE(packaging->debug_info.is_delegated());
    EXPECT_TRUE(packaging->strip.is_delegated());
    EXPECT_TRUE(packaging->lto.is_delegated());
    EXPECT_TRUE(packaging->ndebug.is_delegated());

    auto packaging_lto =
        lito::manifest::resolve_build_profile(graph->profile, build_profile("packaging-lto"_str));
    ASSERT_TRUE(packaging_lto.is_ok());
    EXPECT_TRUE(packaging_lto->optimization.is_delegated());
    ASSERT_TRUE(packaging_lto->lto.fixed.is_some());
    EXPECT_EQ(*packaging_lto->lto.fixed, lito::manifest::Lto::Thin);
}

TEST_F(BuildProfile, PlainProfileAcceptsTypedGlobalCodegenIndependentlyByLanguage) {
    auto parser = lito::make_clang_cpp_argument_parser();
    ASSERT_TRUE(parser.is_ok());
    auto build_configuration = configuration();
    build_configuration.global_options.cpp.push(lito::config::BuildOptionInput {
        .arguments = strings("-O2"_str, "-g"_str, "-flto=auto"_str),
        .source    = "CXXFLAGS"_Str,
    });
    build_configuration.global_options.c.push(lito::config::BuildOptionInput {
        .arguments = strings("-O3"_str, "-g0"_str),
        .source    = "CFLAGS"_Str,
    });
    auto profile = lito::cpp::make_profile_spec(build_configuration,
                                                lito::manifest::ProjectProfile {},
                                                build_profile("plain"_str),
                                                *parser);
    ASSERT_TRUE(profile.is_ok());
    ASSERT_TRUE(profile->cpp.common.codegen.optimization.is_some());
    ASSERT_TRUE(profile->cpp.common.codegen.debug_info.is_some());
    ASSERT_TRUE(profile->cpp.common.codegen.lto.is_some());
    ASSERT_TRUE(profile->c.common.codegen.optimization.is_some());
    ASSERT_TRUE(profile->c.common.codegen.debug_info.is_some());
    EXPECT_EQ(*profile->cpp.common.codegen.optimization, lito::manifest::Optimization::Level2);
    EXPECT_EQ(*profile->cpp.common.codegen.debug_info, lito::manifest::DebugInfo::Full);
    EXPECT_EQ(*profile->cpp.common.codegen.lto, lito::manifest::Lto::Fat);
    EXPECT_EQ(*profile->c.common.codegen.optimization, lito::manifest::Optimization::Level3);
    EXPECT_EQ(*profile->c.common.codegen.debug_info, lito::manifest::DebugInfo::None);
    EXPECT_TRUE(profile->c.common.codegen.lto.is_none());
    EXPECT_TRUE(profile->c_ndebug.is_none());
    EXPECT_TRUE(profile->cpp_ndebug.is_none());
    EXPECT_EQ(profile->strip, lito::artifact::StripMode::None);
}

TEST_F(BuildProfile, PlainProfileKeepsUnspecifiedDistinctFromExplicitDisabledCodegen) {
    auto parser = lito::make_clang_cpp_argument_parser();
    ASSERT_TRUE(parser.is_ok());
    auto plain = lito::cpp::make_profile_spec(
        configuration(), lito::manifest::ProjectProfile {}, build_profile("plain"_str), *parser);
    ASSERT_TRUE(plain.is_ok());
    EXPECT_TRUE(plain->cpp.common.codegen.optimization.is_none());
    EXPECT_TRUE(plain->cpp.common.codegen.debug_info.is_none());
    EXPECT_TRUE(plain->cpp.common.codegen.lto.is_none());
    EXPECT_TRUE(plain->c.common.codegen.optimization.is_none());
    EXPECT_TRUE(plain->c.common.codegen.debug_info.is_none());
    EXPECT_TRUE(plain->c.common.codegen.lto.is_none());

    auto explicit_configuration = configuration();
    explicit_configuration.global_options.cpp.push(lito::config::BuildOptionInput {
        .arguments = strings("-O0"_str, "-g0"_str, "-fno-lto"_str),
        .source    = "CXXFLAGS"_Str,
    });
    auto explicit_profile = lito::cpp::make_profile_spec(explicit_configuration,
                                                         lito::manifest::ProjectProfile {},
                                                         build_profile("plain"_str),
                                                         *parser);
    ASSERT_TRUE(explicit_profile.is_ok());
    EXPECT_NE(lito::cpp::cpp_compile_identity(plain->cpp).as_str(),
              lito::cpp::cpp_compile_identity(explicit_profile->cpp).as_str());
}

TEST_F(BuildProfile, FixedProfilesDeduplicateEqualCodegenAndRejectDifferentValues) {
    auto parser = lito::make_clang_cpp_argument_parser();
    ASSERT_TRUE(parser.is_ok());
    auto equal_configuration = configuration();
    equal_configuration.global_options.cpp.push(lito::config::BuildOptionInput {
        .arguments = strings("-O0"_str, "-g2"_str, "-fno-lto"_str, "-UNDEBUG"_str),
        .source    = "CXXFLAGS"_Str,
    });
    auto equal = lito::cpp::make_profile_spec(equal_configuration,
                                              lito::manifest::ProjectProfile {},
                                              build_profile("debug"_str),
                                              *parser);
    ASSERT_TRUE(equal.is_ok());
    EXPECT_TRUE(equal->cpp.preprocessor.macros.is_empty());

    auto conflicting_configuration = configuration();
    conflicting_configuration.global_options.cpp.push(lito::config::BuildOptionInput {
        .arguments = strings("-O2"_str),
        .source    = "CXXFLAGS"_Str,
    });
    auto conflicting = lito::cpp::make_profile_spec(conflicting_configuration,
                                                    lito::manifest::ProjectProfile {},
                                                    build_profile("debug"_str),
                                                    *parser);
    ASSERT_TRUE(conflicting.is_err());
    auto error = rstd::move(conflicting).unwrap_err();
    ASSERT_TRUE(error.is_Message());
    EXPECT_TRUE(error.as_Message().message.as_str().contains("optimization"_str));
    EXPECT_TRUE(error.as_Message().message.as_str().contains("CXXFLAGS"_str));

    auto project = profile_project("fixed-link-settings"_str);
    ASSERT_TRUE(project.is_ok());
    auto graph = lito::package::resolve_package_graph(project->root.as_path());
    ASSERT_TRUE(graph.is_ok());
    auto link_configuration = configuration();
    link_configuration.global_options.linker.push(lito::config::BuildOptionInput {
        .arguments = strings("-flto=thin"_str, "-Wl,-s,--as-needed"_str),
        .source    = "LDFLAGS"_Str,
    });
    auto equal_link = lito::cpp::make_profile_spec(
        link_configuration, graph->profile, build_profile("codegen-variant"_str), *parser);
    ASSERT_TRUE(equal_link.is_ok());
    EXPECT_EQ(equal_link->strip, lito::artifact::StripMode::None);
    ASSERT_TRUE(equal_link->link_lto.is_some());
    ASSERT_TRUE(equal_link->linker_strip.is_some());
    EXPECT_EQ(*equal_link->link_lto, lito::manifest::Lto::Thin);
    EXPECT_EQ(*equal_link->linker_strip, lito::artifact::StripMode::Symbols);
    ASSERT_EQ(equal_link->linker_options.len(), usize(2));
    EXPECT_EQ(equal_link->linker_options[usize {}].as_str(), "-flto=thin"_str);
    EXPECT_EQ(equal_link->linker_options[usize(1)].as_str(), "-Wl,-s,--as-needed"_str);
}

TEST_F(BuildProfile, BuildProfileCatalogRejectsUnknownParentsAndCycles) {
    auto selected_base = lito::manifest::parse_build_profile("base"_str);
    ASSERT_TRUE(selected_base.is_err());
    EXPECT_TRUE(selected_base.unwrap_err().as_Message().message.as_str().contains(
        "cannot be selected"_str));

    auto inherited_base = lito::manifest::ProjectProfile {};
    inherited_base.build_profiles.push(lito::manifest::BuildProfileDefinition {
        .name     = build_profile("base-child"_str),
        .inherits = Some(lito::manifest::BuildProfileName {
            .value = "base"_Str,
        }),
    });
    auto inherited_base_result = lito::manifest::validate_build_profiles(inherited_base);
    ASSERT_TRUE(inherited_base_result.is_err());
    EXPECT_TRUE(inherited_base_result.unwrap_err().as_Message().message.as_str().contains(
        "cannot be selected or inherited"_str));

    auto missing_parent = lito::manifest::ProjectProfile {};
    missing_parent.build_profiles.push(lito::manifest::BuildProfileDefinition {
        .name = build_profile("no-parent"_str),
    });
    auto missing_parent_result = lito::manifest::validate_build_profiles(missing_parent);
    ASSERT_TRUE(missing_parent_result.is_err());
    EXPECT_TRUE(missing_parent_result.unwrap_err().as_Message().message.as_str().contains(
        "must declare inherits"_str));

    auto invalid_plain = lito::manifest::ProjectProfile {};
    invalid_plain.build_profiles.push(lito::manifest::BuildProfileDefinition {
        .name     = build_profile("plain"_str),
        .inherits = Some(build_profile("debug"_str)),
    });
    auto invalid_plain_result = lito::manifest::validate_build_profiles(invalid_plain);
    ASSERT_TRUE(invalid_plain_result.is_err());
    EXPECT_TRUE(invalid_plain_result.unwrap_err().as_Message().message.as_str().contains(
        "cannot declare inherits"_str));

    auto unknown = lito::manifest::ProjectProfile {};
    unknown.build_profiles.push(lito::manifest::BuildProfileDefinition {
        .name     = build_profile("custom"_str),
        .inherits = Some(build_profile("missing"_str)),
    });
    auto unknown_result = lito::manifest::validate_build_profiles(unknown);
    ASSERT_TRUE(unknown_result.is_err());
    auto unknown_error = rstd::move(unknown_result).unwrap_err();
    ASSERT_TRUE(unknown_error.is_Message());
    EXPECT_TRUE(unknown_error.as_Message().message.as_str().contains("unknown profile"_str));

    auto cycle = lito::manifest::ProjectProfile {};
    cycle.build_profiles.push(lito::manifest::BuildProfileDefinition {
        .name     = build_profile("first"_str),
        .inherits = Some(build_profile("second"_str)),
    });
    cycle.build_profiles.push(lito::manifest::BuildProfileDefinition {
        .name     = build_profile("second"_str),
        .inherits = Some(build_profile("first"_str)),
    });
    auto cycle_result = lito::manifest::validate_build_profiles(cycle);
    ASSERT_TRUE(cycle_result.is_err());
    auto cycle_error = rstd::move(cycle_result).unwrap_err();
    ASSERT_TRUE(cycle_error.is_Message());
    EXPECT_TRUE(cycle_error.as_Message().message.as_str().contains("inheritance cycle"_str));
}

TEST_F(BuildProfile, CodegenProfilesMaterializeTypedClangOptionsAndCacheIdentities) {
    EXPECT_EQ(lito::cpp::cpp_optimization_option(lito::manifest::Optimization::Level2), "-O2"_str);
    EXPECT_EQ(lito::cpp::cpp_optimization_option(lito::manifest::Optimization::Size), "-Os"_str);
    EXPECT_EQ(lito::cpp::cpp_optimization_option(lito::manifest::Optimization::SizeMin), "-Oz"_str);
    EXPECT_EQ(lito::cpp::cpp_debug_option(lito::manifest::DebugInfo::LineDirectivesOnly),
              "-gline-directives-only"_str);
    EXPECT_EQ(lito::cpp::cpp_debug_option(lito::manifest::DebugInfo::LineTablesOnly),
              "-gline-tables-only"_str);
    EXPECT_EQ(lito::cpp::cpp_debug_option(lito::manifest::DebugInfo::Limited), "-g1"_str);
    EXPECT_EQ(lito::cpp::cpp_lto_option(lito::manifest::Lto::Off), "-fno-lto"_str);
    EXPECT_EQ(lito::cpp::cpp_lto_option(lito::manifest::Lto::Thin), "-flto=thin"_str);
    EXPECT_EQ(lito::cpp::cpp_lto_option(lito::manifest::Lto::Fat), "-flto=full"_str);

    auto project = profile_project("profile-codegen"_str);
    ASSERT_TRUE(project.is_ok());
    auto graph = lito::package::resolve_package_graph(project->root.as_path());
    ASSERT_TRUE(graph.is_ok());
    auto parser = lito::make_clang_cpp_argument_parser();
    ASSERT_TRUE(parser.is_ok());
    auto perf = lito::cpp::make_profile_spec(
        configuration(), graph->profile, build_profile("perf"_str), *parser);
    auto variant = lito::cpp::make_profile_spec(
        configuration(), graph->profile, build_profile("codegen-variant"_str), *parser);
    ASSERT_TRUE(perf.is_ok());
    ASSERT_TRUE(variant.is_ok());
    EXPECT_NE(lito::cpp::cpp_compile_identity(perf->cpp).as_str(),
              lito::cpp::cpp_compile_identity(variant->cpp).as_str());
    EXPECT_EQ(lito::cpp::cpp_scan_identity(perf->cpp).as_str(),
              lito::cpp::cpp_scan_identity(variant->cpp).as_str());
    EXPECT_EQ(lito::cpp::cpp_bmi_compatibility_identity(perf->cpp).as_str(),
              lito::cpp::cpp_bmi_compatibility_identity(variant->cpp).as_str());

    auto aliases = lito::cpp::make_profile_spec(
        configuration(), graph->profile, build_profile("aliases"_str), *parser);
    ASSERT_TRUE(aliases.is_ok());
    EXPECT_NE(lito::cpp::cpp_scan_identity(perf->cpp).as_str(),
              lito::cpp::cpp_scan_identity(aliases->cpp).as_str());
}

TEST_F(BuildProfile, CMakeProfileProjectionContainsOnlyLitoOwnedFlags) {
    auto parser = lito::make_clang_cpp_argument_parser();
    ASSERT_TRUE(parser.is_ok());
    auto build_configuration = configuration();
    build_configuration.global_options.cpp.push(lito::config::BuildOptionInput {
        .arguments = strings("-O2"_str, "-g"_str),
        .source    = "CXXFLAGS"_Str,
    });
    build_configuration.global_options.c.push(lito::config::BuildOptionInput {
        .arguments = strings("-O3"_str, "-g0"_str),
        .source    = "CFLAGS"_Str,
    });
    auto profile = lito::cpp::make_profile_spec(build_configuration,
                                                lito::manifest::ProjectProfile {},
                                                build_profile("plain"_str),
                                                *parser);
    ASSERT_TRUE(profile.is_ok());
    auto cmake_profile = lito::cmake_profile_configuration(*profile);
    EXPECT_TRUE(cmake_profile.c_flags.as_str().contains("-O3"_str));
    EXPECT_TRUE(cmake_profile.c_flags.as_str().contains("-g0"_str));
    EXPECT_FALSE(cmake_profile.c_flags.as_str().contains("NDEBUG"_str));
    EXPECT_TRUE(cmake_profile.cxx_flags.as_str().contains("-O2"_str));
    EXPECT_TRUE(cmake_profile.cxx_flags.as_str().contains("-g2"_str));
    EXPECT_FALSE(cmake_profile.cxx_flags.as_str().contains("-O3"_str));
    EXPECT_FALSE(cmake_profile.cxx_flags.as_str().contains("NDEBUG"_str));

    auto relwithdebinfo = lito::cpp::make_profile_spec(configuration(),
                                                       lito::manifest::ProjectProfile {},
                                                       build_profile("relwithdebinfo"_str),
                                                       *parser);
    ASSERT_TRUE(relwithdebinfo.is_ok());
    auto relwithdebinfo_cmake = lito::cmake_profile_configuration(*relwithdebinfo);
    EXPECT_TRUE(relwithdebinfo_cmake.c_flags.as_str().contains("-O2"_str));
    EXPECT_TRUE(relwithdebinfo_cmake.c_flags.as_str().contains("-g2"_str));
    EXPECT_TRUE(relwithdebinfo_cmake.c_flags.as_str().contains("-DNDEBUG"_str));
    EXPECT_TRUE(relwithdebinfo_cmake.cxx_flags.as_str().contains("-O2"_str));
    EXPECT_TRUE(relwithdebinfo_cmake.cxx_flags.as_str().contains("-g2"_str));
    EXPECT_TRUE(relwithdebinfo_cmake.cxx_flags.as_str().contains("-DNDEBUG"_str));
    EXPECT_FALSE(relwithdebinfo_cmake.cxx_flags.as_str().contains("-O3"_str));
}

TEST_F(BuildProfile, ProjectsMicrosoftRuntimeToCMakeConfiguration) {
    auto parser = lito::make_clang_cpp_argument_parser();
    ASSERT_TRUE(parser.is_ok());
    auto build_configuration             = configuration();
    build_configuration.standard_library = lito::config::StandardLibrary::Msvc;
    build_configuration.global_options.cpp.push(lito::config::BuildOptionInput {
        .arguments = strings("-fms-runtime-lib=dll_dbg"_str),
        .source    = "CXXFLAGS"_Str,
    });
    build_configuration.global_options.c.push(lito::config::BuildOptionInput {
        .arguments = strings("-fms-runtime-lib=dll_dbg"_str),
        .source    = "CFLAGS"_Str,
    });
    auto profile = lito::cpp::make_profile_spec(build_configuration,
                                                lito::manifest::ProjectProfile {},
                                                build_profile("debug"_str),
                                                *parser);
    ASSERT_TRUE(profile.is_ok());
    auto cmake_profile = lito::cmake_profile_configuration(*profile);
    EXPECT_EQ(cmake_profile.msvc_runtime.as_str(), "MultiThreadedDebugDLL"_str);
    EXPECT_TRUE(cmake_profile.c_flags.as_str().contains("-fms-runtime-lib=dll_dbg"_str));
    EXPECT_TRUE(cmake_profile.cxx_flags.as_str().contains("-fms-runtime-lib=dll_dbg"_str));
    EXPECT_FALSE(cmake_profile.cxx_flags.as_str().contains("-stdlib="_str));
}

TEST_F(BuildProfile, RawCompilerAndLinkerOptionsCannotOverrideOwnedSettings) {
    auto parser = lito::make_clang_cpp_argument_parser();
    ASSERT_TRUE(parser.is_ok());

    auto compiler_configuration = configuration();
    compiler_configuration.global_options.cpp.push(lito::config::BuildOptionInput {
        .arguments = strings("-flto=thin"_str),
        .source    = "config.build.options"_Str,
    });
    auto compiler = lito::cpp::make_profile_spec(compiler_configuration,
                                                 lito::manifest::ProjectProfile {},
                                                 build_profile("debug"_str),
                                                 *parser);
    ASSERT_TRUE(compiler.is_err());
    auto compiler_error = rstd::move(compiler).unwrap_err();
    ASSERT_TRUE(compiler_error.is_Message());
    EXPECT_TRUE(compiler_error.as_Message().message.as_str().contains("selected profile"_str));

    auto linker_configuration = configuration();
    linker_configuration.global_options.linker.push(lito::config::BuildOptionInput {
        .arguments = strings("-Wl,--strip-debug"_str),
        .source    = "config.build.linker-options"_Str,
    });
    auto linker = lito::cpp::make_profile_spec(linker_configuration,
                                               lito::manifest::ProjectProfile {},
                                               build_profile("debug"_str),
                                               *parser);
    ASSERT_TRUE(linker.is_err());
    auto linker_error = rstd::move(linker).unwrap_err();
    ASSERT_TRUE(linker_error.is_Message());
    EXPECT_TRUE(linker_error.as_Message().message.as_str().contains("selected profile"_str));

    auto stdlib_configuration = configuration();
    stdlib_configuration.global_options.linker.push(lito::config::BuildOptionInput {
        .arguments = strings("-nostdlib++"_str),
        .source    = "config.build.linker-options"_Str,
    });
    auto stdlib = lito::cpp::make_profile_spec(stdlib_configuration,
                                               lito::manifest::ProjectProfile {},
                                               build_profile("debug"_str),
                                               *parser);
    ASSERT_TRUE(stdlib.is_err());
    auto stdlib_error = rstd::move(stdlib).unwrap_err();
    ASSERT_TRUE(stdlib_error.is_Message());
    EXPECT_TRUE(stdlib_error.as_Message().message.as_str().contains("Lito-owned setting"_str));

    auto pthread_configuration = configuration();
    pthread_configuration.global_options.linker.push(lito::config::BuildOptionInput {
        .arguments = strings("-pthread"_str),
        .source    = "LDFLAGS"_Str,
    });
    auto pthread = lito::cpp::make_profile_spec(pthread_configuration,
                                                lito::manifest::ProjectProfile {},
                                                build_profile("debug"_str),
                                                *parser);
    ASSERT_TRUE(pthread.is_ok());
    EXPECT_TRUE(pthread->c_link_requirements.posix_threads);
    EXPECT_TRUE(pthread->cpp_link_requirements.posix_threads);
    EXPECT_TRUE(pthread->linker_options.is_empty());
}

TEST_F(BuildProfile, PlainProfileOwnsTypedLinkLtoAndStripFacts) {
    auto parser = lito::make_clang_cpp_argument_parser();
    ASSERT_TRUE(parser.is_ok());
    auto build_configuration = configuration();
    build_configuration.global_options.cpp.push(lito::config::BuildOptionInput {
        .arguments = strings("-flto=thin"_str),
        .source    = "CXXFLAGS"_Str,
    });
    build_configuration.global_options.linker.push(lito::config::BuildOptionInput {
        .arguments = strings("-flto=thin"_str, "-Wl,--strip-debug"_str),
        .source    = "LDFLAGS"_Str,
    });
    auto profile = lito::cpp::make_profile_spec(build_configuration,
                                                lito::manifest::ProjectProfile {},
                                                build_profile("plain"_str),
                                                *parser);
    ASSERT_TRUE(profile.is_ok());
    ASSERT_TRUE(profile->link_lto.is_some());
    ASSERT_TRUE(profile->linker_strip.is_some());
    EXPECT_EQ(*profile->link_lto, lito::manifest::Lto::Thin);
    EXPECT_EQ(*profile->linker_strip, lito::artifact::StripMode::DebugInfo);
    ASSERT_EQ(profile->linker_options.len(), usize(2));
    EXPECT_EQ(profile->linker_options[usize {}].as_str(), "-flto=thin"_str);
    EXPECT_EQ(profile->linker_options[usize(1)].as_str(), "-Wl,--strip-debug"_str);

    auto conflicting_configuration = configuration();
    conflicting_configuration.global_options.cpp.push(lito::config::BuildOptionInput {
        .arguments = strings("-flto=thin"_str),
        .source    = "CXXFLAGS"_Str,
    });
    conflicting_configuration.global_options.linker.push(lito::config::BuildOptionInput {
        .arguments = strings("-flto=full"_str),
        .source    = "LDFLAGS"_Str,
    });
    auto conflicting = lito::cpp::make_profile_spec(conflicting_configuration,
                                                    lito::manifest::ProjectProfile {},
                                                    build_profile("plain"_str),
                                                    *parser);
    ASSERT_TRUE(conflicting.is_err());
    auto error = rstd::move(conflicting).unwrap_err();
    ASSERT_TRUE(error.is_Message());
    EXPECT_TRUE(error.as_Message().message.as_str().contains("C++"_str));
    EXPECT_TRUE(error.as_Message().message.as_str().contains("LDFLAGS"_str));
}

TEST_F(BuildProfile, LinkerOperandsRetainTheirOriginalScopeAndOrder) {
    auto parser = lito::make_clang_cpp_argument_parser();
    ASSERT_TRUE(parser.is_ok());
    auto input   = configuration();
    auto options = strings("-Wl,-O1,--push-state,--as-needed,-z,relro,-z"_str,
                           "-Xlinker"_str,
                           "now"_str,
                           "-Wl,--gc-sections,--build-id=sha1,--wrap,--strip-debug"_str,
                           "-lrepeat"_str,
                           "-ldl"_str,
                           "-lrepeat"_str,
                           "-Wl,--pop-state"_str,
                           "-Wl,--start-group"_str,
                           "-l"_str,
                           "dl"_str,
                           "-Wl,--end-group"_str,
                           "-Xlinker"_str,
                           "-ldl"_str,
                           "-Xlinker"_str,
                           "-rpath-link"_str,
                           "-Wl,--strip-all"_str,
                           "-gz=zstd"_str);
    input.global_options.linker.push(lito::config::BuildOptionInput {
        .arguments = options.clone(),
        .source    = "LDFLAGS"_Str,
    });
    auto profile = lito::cpp::make_profile_spec(
        input, lito::manifest::ProjectProfile {}, build_profile("debug"_str), *parser);
    ASSERT_TRUE(profile.is_ok());
    EXPECT_TRUE(profile->linker_strip.is_none());
    EXPECT_TRUE(profile->cpp_link_requirements.runtime_search_paths.is_empty());
    EXPECT_TRUE(profile->cpp_link_requirements.system_libraries.is_empty());
    EXPECT_TRUE(profile->linker_options == options);

    auto alias = lito::link::normalize_arguments(lito::link::ArgumentSequence {
        .tokens = strings("-flto=fat"_str),
        .source = "LDFLAGS"_Str,
    });
    ASSERT_TRUE(alias.is_ok());
    ASSERT_EQ(alias->arguments.tokens.len(), usize(1));
    EXPECT_EQ(alias->arguments.tokens[usize {}].as_str(), "-flto=full"_str);
    auto host = lito::link::project_host_arguments(*alias);
    EXPECT_TRUE(host.arguments.tokens == alias->arguments.tokens);
}

TEST_F(BuildProfile, ElfLibraryOrderExtendsAcrossOptionSources) {
    auto parser = lito::make_clang_cpp_argument_parser();
    ASSERT_TRUE(parser.is_ok());
    auto input = configuration();
    input.global_options.linker.push(lito::config::BuildOptionInput {
        .arguments = strings("-ldl"_str, "-Wl,--push-state,--as-needed,--push-state,-Bstatic"_str),
        .source    = "config.build.linker-options"_Str,
    });
    input.global_options.linker.push(lito::config::BuildOptionInput {
        .arguments = strings("-l"_str,
                             "dl"_str,
                             "-Xlinker"_str,
                             "--pop-state"_str,
                             "-ldl"_str,
                             "-Wl,--pop-state,--wrap,--as-needed"_str,
                             "-ldl"_str),
        .source    = "LDFLAGS"_Str,
    });
    auto profile = lito::cpp::make_profile_spec(
        input, lito::manifest::ProjectProfile {}, build_profile("debug"_str), *parser);
    ASSERT_TRUE(profile.is_ok());
    auto expected = strings("-ldl"_str,
                            "-Wl,--push-state,--as-needed,--push-state,-Bstatic"_str,
                            "-l"_str,
                            "dl"_str,
                            "-Xlinker"_str,
                            "--pop-state"_str,
                            "-ldl"_str,
                            "-Wl,--pop-state,--wrap,--as-needed"_str,
                            "-ldl"_str);
    EXPECT_TRUE(profile->linker_options == expected);
    EXPECT_TRUE(profile->cpp_link_requirements.system_libraries.is_empty());

    for (auto flag : { "-Wl,--as-needed"_str, "-Wl,-Bstatic"_str, "-Wl,-Bdynamic"_str }) {
        auto options = strings("-ldl"_str, flag, "-Wl,--push-state,--pop-state"_str);
        auto link    = lito::normalize_clang_link_arguments(lito::link::ArgumentSequence {
            .tokens = options.clone(),
            .source = "LDFLAGS"_Str,
        });
        ASSERT_TRUE(link.is_ok());
        EXPECT_TRUE(link->arguments.tokens == options);
        EXPECT_TRUE(link->requirements.system_libraries.is_empty());
    }
}

TEST_F(BuildProfile, RejectsMissingLinkArgumentsAndOwnedOutputsAtTheSource) {
    auto parser = lito::make_clang_cpp_argument_parser();
    ASSERT_TRUE(parser.is_ok());
    auto check = [&](Vec<String> arguments) {
        auto input = configuration();
        input.global_options.linker.push(lito::config::BuildOptionInput {
            .arguments = rstd::move(arguments),
            .source    = "config.build.linker-options"_Str,
        });
        input.global_options.linker.push(lito::config::BuildOptionInput {
            .arguments = strings("-Wl,now"_str),
            .source    = "LDFLAGS"_Str,
        });
        auto parsed = lito::cpp::parse_build_arguments(input, *parser);
        ASSERT_TRUE(parsed.is_err());
        auto error = rstd::move(parsed).unwrap_err();
        ASSERT_TRUE(error.is_Message());
        EXPECT_TRUE(
            error.as_Message().message.as_str().contains("config.build.linker-options"_str));
    };
    check(strings("-Xlinker"_str));
    check(strings("-Wl,--as-needed,-z"_str));
    check(strings("-Xlinker"_str, "--wrap"_str));
    check(strings("-Wl,--wrap="_str));
    check(strings("-Wl,-rpath-link"_str));
    check(strings("-o"_str, "other"_str));
    check(strings("-S"_str));
    check(strings("-xc++"_str));
    check(strings("-MMD"_str));
    check(strings("-gsplit-dwarf"_str));
    check(strings("-Xlinker"_str, "-o"_str));
    check(strings("-Wl,--gc-sections,--output=other"_str));
    check(strings("-fuse-ld=bfd"_str));
    check(strings("--ld-path=/custom"_str));
}

TEST_F(BuildProfile, LinkerForwardingRespectsTheTargetFormat) {
    using Format   = lito::artifact::Format;
    auto normalize = [](Format format, Vec<String> tokens) {
        return lito::link::normalize_arguments(
            lito::link::ArgumentSequence {
                .tokens = rstd::move(tokens),
                .source = "LDFLAGS"_Str,
            },
            format);
    };
    auto macho =
        normalize(Format::MachO, strings("-Wl,-order_file,-S,-rpath,@loader_path/lib:demo,-S"_str));
    ASSERT_TRUE(macho.is_ok());
    ASSERT_EQ(macho->requirements.runtime_search_paths.len(), usize(1));
    EXPECT_EQ(macho->requirements.runtime_search_paths[usize {}].path.as_str(),
              "@loader_path/lib:demo"_str);
    ASSERT_EQ(macho->profile_arguments.len(), usize(1));
    EXPECT_TRUE(macho->profile_arguments[usize {}].argument.is_Strip());
    EXPECT_TRUE(normalize(Format::PeCoff, strings("-Wl,/OUT:other.exe"_str)).is_err());
    EXPECT_TRUE(
        normalize(Format::PeCoff, strings("-Xlinker"_str, "/implib:other.lib"_str)).is_err());
    auto wasm = normalize(Format::WebAssembly, strings("-Wl,-z,stack-size=4194304"_str));
    ASSERT_TRUE(wasm.is_ok());
    EXPECT_TRUE(wasm->requirements.runtime_search_paths.is_empty());
    EXPECT_EQ(wasm->arguments.tokens[usize {}].as_str(), "-Wl,-z,stack-size=4194304"_str);
}

TEST_F(BuildProfile, GlobalAndPackageLinkerOptionsPreserveOrderAndDuplicates) {
    auto project = manifest_project("linker-option-order"_str, R"toml([package]
name = "fixture-linker-option-order"
version = "0.1.0"

[[bin]]
link-stdlib = false
name = "linker-option-order"
sources = ["main.cpp"]

[usage]
linker-options = ["-Wl,--pop-state"]

[[when]]
condition = "true"

[when.usage]
options = ["-D", "FIRST", "-D", "SECOND"]
linker-options = ["-Xlinker", "--push-state", "-lrepeat", "-lrepeat", "-Xlinker", "--pop-state"]
)toml"_str);
    ASSERT_TRUE(project.is_ok());
    auto graph = lito::package::resolve_package_graph(project->root.as_path());
    ASSERT_TRUE(graph.is_ok());
    ASSERT_EQ(graph->packages.len(), usize(1));
    auto parser = lito::make_clang_cpp_argument_parser();
    ASSERT_TRUE(parser.is_ok());
    auto build_configuration = configuration();
    build_configuration.global_options.linker.push(lito::config::BuildOptionInput {
        .arguments = strings("-Wl,--push-state"_str, "-Wl,--as-needed"_str),
        .source    = "config.build.linker-options"_Str,
    });
    build_configuration.global_options.linker.push(lito::config::BuildOptionInput {
        .arguments = strings("-Wl,--as-needed"_str),
        .source    = "LDFLAGS"_Str,
    });
    auto profile = lito::cpp::make_profile_spec(
        build_configuration, graph->profile, build_profile("debug"_str), *parser);
    ASSERT_TRUE(profile.is_ok());
    auto packages = strings("fixture-linker-option-order"_str);
    auto targets  = Vec<lito::package::PackageTargetId>::make();
    targets.push(lito::package::PackageTargetId {
        .package = "fixture-linker-option-order"_Str,
        .kind    = lito::package::PackageTargetKind::Binary,
        .name    = "linker-option-order"_Str,
    });
    auto external_usage = lito::cpp::ExternalUsageCatalog {};
    external_usage.packages.push(lito::cpp::ExternalPackageUsage {
        .package = "fixture-linker-option-order"_Str,
    });
    auto metadata = lito::cpp::adapt_package_graph_metadata(rstd::move(graph).unwrap(),
                                                            packages,
                                                            targets,
                                                            targets,
                                                            build_configuration,
                                                            rstd::move(profile).unwrap(),
                                                            native_platform(),
                                                            rstd::move(external_usage),
                                                            lito::cpp::ExternalSourceRootCatalog {},
                                                            *parser);
    ASSERT_TRUE(metadata.is_ok());
    auto planned = lito::cpp::resolve_native_targets(*metadata, "debug"_str, Vec<String>::make());
    ASSERT_TRUE(planned.is_ok());
    ASSERT_EQ(planned->linker_options.len(), usize(1));
    auto expected = strings("-Wl,--push-state"_str,
                            "-Wl,--as-needed"_str,
                            "-Wl,--as-needed"_str,
                            "-Wl,--pop-state"_str,
                            "-Xlinker"_str,
                            "--push-state"_str,
                            "-lrepeat"_str,
                            "-lrepeat"_str,
                            "-Xlinker"_str,
                            "--pop-state"_str);
    EXPECT_TRUE(planned->linker_options[usize {}] == expected);
    const auto& macros = planned->contexts[usize {}].language.as_Cpp().options.preprocessor.macros;
    EXPECT_TRUE(macros.iter().any([](auto macro) {
        return macro->value == "SECOND"_str;
    }));
}

TEST_F(BuildProfile, HostOnlyToolDependenciesStayOutsideTargetMetadata) {
    constexpr ProjectFile files[] = {
        { "lito.toml"_str, R"toml([package]
name = "host-only-tool-consumer"
version = "0.1.0"
standard = "c++23"

[[bin]]
name = "consumer"
link-stdlib = false
sources = ["main.cpp"]

[dependencies.processor]
path = "processor"
usage = "tool"
)toml"_str },
        { "main.cpp"_str, "auto main() -> int { return 0; }\n"_str },
        { "processor/lito.toml"_str, R"toml([package]
name = "processor"
version = "0.1.0"
standard = "c++23"

[lib]
name = "processor-core"
module = "processor.core"
archive = "processor.core"
sources = ["lib.cppm"]

[[bin]]
name = "processor"
host-tool = true
link-stdlib = false
sources = ["main.cpp"]
)toml"_str },
        { "processor/lib.cppm"_str, "export module processor.core;\n"_str },
        { "processor/main.cpp"_str, "auto main() -> int { return 0; }\n"_str },
    };
    auto project = materialize("host-only-tool-consumer"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto graph = lito::package::resolve_package_graph(project->root.as_path());
    ASSERT_TRUE(graph.is_ok());
    auto parser = lito::make_clang_cpp_argument_parser();
    ASSERT_TRUE(parser.is_ok());
    auto build_configuration = configuration();
    auto profile             = lito::cpp::make_profile_spec(
        build_configuration, graph->profile, build_profile("debug"_str), *parser);
    ASSERT_TRUE(profile.is_ok());
    auto packages = strings("host-only-tool-consumer"_str);
    auto targets  = Vec<lito::package::PackageTargetId>::make();
    targets.push(lito::package::PackageTargetId {
        .package = "host-only-tool-consumer"_Str,
        .kind    = lito::package::PackageTargetKind::Binary,
        .name    = "consumer"_Str,
    });
    auto external_usage = lito::cpp::ExternalUsageCatalog {};
    external_usage.packages.push(lito::cpp::ExternalPackageUsage {
        .package = "host-only-tool-consumer"_Str,
    });
    auto metadata = lito::cpp::adapt_package_graph_metadata(rstd::move(graph).unwrap(),
                                                            packages,
                                                            targets,
                                                            targets,
                                                            build_configuration,
                                                            rstd::move(profile).unwrap(),
                                                            native_platform(),
                                                            rstd::move(external_usage),
                                                            lito::cpp::ExternalSourceRootCatalog {},
                                                            *parser);
    ASSERT_TRUE(metadata.is_ok());
    auto planned = lito::cpp::resolve_native_targets(*metadata, "debug"_str, Vec<String>::make());
    ASSERT_TRUE(planned.is_ok());
    ASSERT_EQ(metadata->targets.len(), usize(1));
    EXPECT_TRUE(metadata->targets[usize {}].dependencies.is_empty());
    ASSERT_EQ(metadata->targets[usize {}].host_tool_dependencies.len(), usize(1));
    const auto& tool = metadata->targets[usize {}].host_tool_dependencies[usize {}];
    EXPECT_EQ(tool.package, "processor"_str);
    ASSERT_EQ(tool.targets.len(), usize(1));
    EXPECT_EQ(tool.targets[usize {}].name, "processor"_str);
}

TEST_F(BuildProfile, PackageCodegenOptionsRemainRejectedUnderPlainProfile) {
    auto project = manifest_project("owned-option"_str, R"toml([package]
name = "fixture-profile-owned_option"
version = "0.1.0"

[[bin]]
link-stdlib = false
name = "profile-owned-option"
sources = ["main.cpp"]

[usage]
options = ["-O2"]
)toml"_str);
    ASSERT_TRUE(project.is_ok());
    auto graph = lito::package::resolve_package_graph(project->root.as_path());
    ASSERT_TRUE(graph.is_ok());

    auto parser = lito::make_clang_cpp_argument_parser();
    ASSERT_TRUE(parser.is_ok());
    auto packages = strings("fixture-profile-owned_option"_str);
    auto targets  = Vec<lito::package::PackageTargetId>::make();
    targets.push(lito::package::PackageTargetId {
        .package = "fixture-profile-owned_option"_Str,
        .kind    = lito::package::PackageTargetKind::Binary,
        .name    = "profile-owned-option"_Str,
    });
    auto build_configuration = configuration();
    auto build_arguments     = lito::cpp::parse_build_arguments(build_configuration, *parser);
    ASSERT_TRUE(build_arguments.is_ok());
    auto profile = lito::cpp::make_profile_spec(build_configuration,
                                                graph->profile,
                                                build_profile("plain"_str),
                                                rstd::move(build_arguments).unwrap());
    ASSERT_TRUE(profile.is_ok());
    auto external_usage = lito::cpp::ExternalUsageCatalog {};
    external_usage.packages.push(lito::cpp::ExternalPackageUsage {
        .package = "fixture-profile-owned_option"_Str,
    });
    auto metadata = lito::cpp::adapt_package_graph_metadata(rstd::move(graph).unwrap(),
                                                            packages,
                                                            targets,
                                                            targets,
                                                            build_configuration,
                                                            rstd::move(profile).unwrap(),
                                                            native_platform(),
                                                            rstd::move(external_usage),
                                                            lito::cpp::ExternalSourceRootCatalog {},
                                                            *parser);
    ASSERT_TRUE(metadata.is_err());
    auto metadata_error = rstd::move(metadata).unwrap_err();
    ASSERT_TRUE(metadata_error.is_Message());
    EXPECT_TRUE(metadata_error.as_Message().message.as_str().contains("codegen setting"_str));

    auto c_project = manifest_project("owned-c-option"_str, R"toml([package]
name = "fixture-profile-owned-c-option"
version = "0.1.0"
standard = "c17"

[[bin]]
link-stdlib = false
name = "profile-owned-c-option"
sources = ["main.c"]

[usage]
options = ["-O2"]
)toml"_str);
    ASSERT_TRUE(c_project.is_ok());
    auto c_graph = lito::package::resolve_package_graph(c_project->root.as_path());
    ASSERT_TRUE(c_graph.is_ok());
    auto c_profile = lito::cpp::make_profile_spec(
        build_configuration, c_graph->profile, build_profile("plain"_str), *parser);
    ASSERT_TRUE(c_profile.is_ok());
    auto c_packages = strings("fixture-profile-owned-c-option"_str);
    auto c_targets  = Vec<lito::package::PackageTargetId>::make();
    c_targets.push(lito::package::PackageTargetId {
        .package = "fixture-profile-owned-c-option"_Str,
        .kind    = lito::package::PackageTargetKind::Binary,
        .name    = "profile-owned-c-option"_Str,
    });
    auto c_external_usage = lito::cpp::ExternalUsageCatalog {};
    c_external_usage.packages.push(lito::cpp::ExternalPackageUsage {
        .package = "fixture-profile-owned-c-option"_Str,
    });
    auto c_metadata =
        lito::cpp::adapt_package_graph_metadata(rstd::move(c_graph).unwrap(),
                                                c_packages,
                                                c_targets,
                                                c_targets,
                                                build_configuration,
                                                rstd::move(c_profile).unwrap(),
                                                native_platform(),
                                                rstd::move(c_external_usage),
                                                lito::cpp::ExternalSourceRootCatalog {},
                                                *parser);
    ASSERT_TRUE(c_metadata.is_err());
    auto c_error = rstd::move(c_metadata).unwrap_err();
    ASSERT_TRUE(c_error.is_Message());
    EXPECT_TRUE(c_error.as_Message().message.as_str().contains("codegen setting"_str));
}

TEST_F(BuildProfile, UsageSettingsAreValidatedByCppAdapter) {
    struct Case {
        ref<str> manifest;
        ref<str> package;
        ref<str> target;
    };
    constexpr Case cases[] = {
        {
            R"toml([package]
name = "fixture-profile-linker-owned"
version = "0.1.0"

[[bin]]
link-stdlib = false
name = "profile-linker-owned"
sources = ["main.cpp"]

[usage]
linker-options = ["-Wl,--as-needed,--strip-all"]
)toml"_str,
            "fixture-profile-linker-owned"_str,
            "profile-linker-owned"_str,
        },
        {
            R"toml([package]
name = "fixture-profile-owned_definition"
version = "0.1.0"

[[bin]]
link-stdlib = false
name = "profile-owned-definition"
sources = ["main.cpp"]

[usage]
private-definitions = ["NDEBUG"]
)toml"_str,
            "fixture-profile-owned_definition"_str,
            "profile-owned-definition"_str,
        },
        {
            R"toml([package]
name = "fixture-forwarded-owned"
version = "0.1.0"

[[bin]]
link-stdlib = false
name = "forwarded-owned"
sources = ["main.cpp"]

[usage]
options = ["-Wp,-DOTHER,-DNDEBUG"]
)toml"_str,
            "fixture-forwarded-owned"_str,
            "forwarded-owned"_str,
        },
        {
            R"toml([package]
name = "fixture-package-version-definition"
version = "0.1.0"

[[bin]]
link-stdlib = false
name = "package-version-definition"
sources = ["main.cpp"]

[usage]
private-definitions = ["LITO_PKG_VERSION=\"override\""]
)toml"_str,
            "fixture-package-version-definition"_str,
            "package-version-definition"_str,
        },
        {
            R"toml([package]
name = "fixture-package-feature-option"
version = "0.1.0"

[[bin]]
link-stdlib = false
name = "package-feature-option"
sources = ["main.cpp"]

[usage]
options = ["-ULITO_FEAT_API"]
)toml"_str,
            "fixture-package-feature-option"_str,
            "package-feature-option"_str,
        },
    };

    auto parser = lito::make_clang_cpp_argument_parser();
    ASSERT_TRUE(parser.is_ok());
    for (auto index = usize {}; index < usize(5); ++index) {
        const auto& item = cases[index.to_primitive()];
        auto project = manifest_project(rstd::format("usage-{}", index).as_str(), item.manifest);
        ASSERT_TRUE(project.is_ok());
        auto graph = lito::package::resolve_package_graph(project->root.as_path());
        ASSERT_TRUE(graph.is_ok());
        auto packages = strings(item.package);
        auto targets  = Vec<lito::package::PackageTargetId>::make();
        targets.push(lito::package::PackageTargetId {
            .package = String::make(item.package),
            .kind    = lito::package::PackageTargetKind::Binary,
            .name    = String::make(item.target),
        });
        auto build_configuration = configuration();
        auto build_arguments     = lito::cpp::parse_build_arguments(build_configuration, *parser);
        ASSERT_TRUE(build_arguments.is_ok());
        auto profile = lito::cpp::make_profile_spec(build_configuration,
                                                    graph->profile,
                                                    build_profile("debug"_str),
                                                    rstd::move(build_arguments).unwrap());
        ASSERT_TRUE(profile.is_ok());
        auto external_usage = lito::cpp::ExternalUsageCatalog {};
        external_usage.packages.push(lito::cpp::ExternalPackageUsage {
            .package = String::make(item.package),
        });
        auto metadata =
            lito::cpp::adapt_package_graph_metadata(rstd::move(graph).unwrap(),
                                                    packages,
                                                    targets,
                                                    targets,
                                                    build_configuration,
                                                    rstd::move(profile).unwrap(),
                                                    native_platform(),
                                                    rstd::move(external_usage),
                                                    lito::cpp::ExternalSourceRootCatalog {},
                                                    *parser);
        ASSERT_TRUE(metadata.is_err());
        auto error = rstd::move(metadata).unwrap_err();
        ASSERT_TRUE(error.is_Message());
        EXPECT_TRUE(error.as_Message().message.as_str().contains("Lito-owned"_str));
    }
}
