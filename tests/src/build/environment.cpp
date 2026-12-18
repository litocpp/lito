#include <rstd/test/gtest.hpp>

import rstd;
import lito.tools;
import rstd.test;
import lito.driver;
import lito.core;
import lito.cpp;
import lito.system;
import lito.toolchain;
import lito.test.support;

using namespace rstd::prelude;
using namespace rstd::literals;
using PathBuf = rstd::path::PathBuf;

using namespace lito_test;

class BuildEnvironment : public ProjectFixture {};

TEST_F(BuildEnvironment, HostProjectionKeepsPackageIndicesAndIndependentActiveInputs) {
    using namespace lito::package;
    auto graph = ResolvedPackageGraph {};
    graph.roots.push({ .name = "app"_Str });
    for (const auto& name : strings("app"_str, "generator"_str)) {
        auto package          = ResolvedPackage { .source_identity = name.clone() };
        package.manifest.name = name.clone();
        package.manifest.targets.push(lito::manifest::PackageTargetManifest::Library(
            name.clone(),
            lito::manifest::LibraryOutput::Static(name.clone()),
            lito::manifest::TargetSourceManifest {},
            false,
            Vec<String>::make()));
        graph.packages.push(rstd::move(package));
    }
    graph.packages[usize {}].dependencies.push(
        ResolvedRequiredDependency::Cpp(ResolvedCppDependency {
            .name = "generator"_Str,
            .consumption = {
                .usage = lito::dependency::DependencyUsage::from_facets(true, true, false, true).unwrap(),
            },
        }));
    auto& generator = graph.packages[usize(1)].manifest;
    generator.targets.push(lito::manifest::PackageTargetManifest::Binary(
        "codegen"_Str,
        lito::manifest::TargetSourceManifest {},
        false,
        lito::manifest::BinaryRole::HostTool,
        Vec<String>::make(),
        Vec<lito::manifest::RuntimeResourceManifest>::make(),
        Option<lito::system::TargetPredicate> {}));
    generator.cmake_external_dependencies.push({
        .alias     = "host-only"_Str,
        .condition = Some(lito::dependency::DependencyCondition {
            .source     = "!build.cross"_Str,
            .expression = lito::condition::parse("!build.cross"_str).unwrap(),
        }),
    });
    auto conditions = PackageConditionEnvironment {};
    conditions.target.set_bool("build.cross"_Str, true);
    conditions.host.set_bool("build.cross"_Str, false);
    auto project = select_resolved_packages(rstd::move(graph),
                                            {},
                                            PackageSelectionPurpose::Production,
                                            nullptr,
                                            None(),
                                            rstd::addressof(conditions));
    ASSERT_TRUE(project.is_ok());
    auto native = lito::system::parse_target_info("x86_64-unknown-linux-gnu"_str).unwrap();
    auto host   = project_host_selection(*project, native);
    ASSERT_TRUE(host.is_ok());
    ASSERT_EQ(host->active_graph.instances.len(), usize(1));
    EXPECT_EQ(host->active_graph.instances[usize {}].package, usize(1));
    ASSERT_EQ(host->selected_targets.len(), usize(1));
    EXPECT_EQ(host->selected_targets[usize {}].name.as_str(), "codegen"_str);
    auto&       instance = host->graph.packages[usize(1)];
    const auto& original = project->graph.packages[usize(1)];
    EXPECT_TRUE(instance.host_view);
    EXPECT_FALSE(original.host_view);
    EXPECT_EQ(instance.source_identity.as_str(), original.source_identity.as_str());
    ASSERT_EQ(instance.effective_cmake_dependencies().len(), usize(1));
    EXPECT_TRUE(original.effective_cmake_dependencies().is_empty());
    auto placements = merge_host_build_selection(*project, *host, None(), None());
    ASSERT_TRUE(placements.is_ok());
    ASSERT_EQ(placements->len(), usize(1));
    EXPECT_FALSE((*placements)[usize {}].shared);
    instance.effective_cmake_dependencies().clear();
    ASSERT_TRUE(original.host_inputs.external.is_some());
    EXPECT_EQ(original.host_inputs.external->cmake.len(), usize(1));
}

TEST_F(BuildEnvironment, HostPlacementKeepsWholeClosuresInTwoEnvironments) {
    using namespace lito::package;
    auto       project = ResolvedPackageSelection {};
    auto       host    = ResolvedPackageSelection {};
    const auto names =
        strings("shared-tool"_str, "isolated-tool"_str, "common"_str, "different"_str);
    for (const auto& name : names) {
        ResolvedPackageSelection* selections[] = { &project, &host };
        for (auto* selection : selections) {
            auto package            = ResolvedPackage {};
            package.manifest.name   = name.clone();
            package.manifest.root   = PathBuf::from(name.as_str());
            package.source_identity = name.clone();
            selection->graph.packages.push(rstd::move(package));
        }
        host.selected_package_names.push(name.clone());
    }
    project.selected_package_names                = strings("common"_str, "different"_str);
    host.graph.packages[usize(3)].source_identity = "different-host-source"_Str;
    for (usize index {}; index < usize(4); ++index) {
        auto id = PackageTargetId {
            .package = names[index].clone(),
            .kind    = index < usize(2) ? PackageTargetKind::Binary : PackageTargetKind::Library,
            .name    = names[index].clone(),
        };
        host.effective_targets.push(id.clone());
        if (index < usize(2))
            host.selected_targets.push(rstd::move(id));
        else
            project.effective_targets.push(rstd::move(id));
    }
    for (usize index {}; index < usize(2); ++index)
        host.active_graph.dependencies.push(SelectedPackageDependency {
            .consumer = { index, true },
            .provider = { index + usize(2), true },
            .kind     = DependencyKind::Normal,
            .type     = DependencyType::Cpp,
        });
    auto placements = merge_host_build_selection(project, host, None(), None());
    ASSERT_TRUE(placements.is_ok());
    ASSERT_EQ(placements->len(), usize(2));
    EXPECT_TRUE((*placements)[usize {}].shared);
    EXPECT_FALSE((*placements)[usize(1)].shared);
    EXPECT_TRUE((*placements)[usize(1)].reason.as_str().contains("package source differs"_str));
    EXPECT_TRUE(project.graph.packages[usize {}].host_view);
    EXPECT_FALSE(project.graph.packages[usize(2)].host_view);
    EXPECT_TRUE(project.selected_targets.is_empty());
    ASSERT_EQ(project.host_tool_targets.len(), usize(1));
    EXPECT_EQ(project.host_tool_targets[usize {}].package.as_str(), "shared-tool"_str);
    ASSERT_EQ(host.host_tool_targets.len(), usize(1));
    EXPECT_EQ(host.host_tool_targets[usize {}].package.as_str(), "isolated-tool"_str);
    ASSERT_EQ(host.selected_targets.len(), usize(1));
    EXPECT_EQ(host.selected_targets[usize {}].package.as_str(), "isolated-tool"_str);
    ASSERT_EQ(host.selected_package_names.len(), usize(2));
    EXPECT_EQ(host.selected_package_names[usize(1)].as_str(), "different"_str);
}

TEST_F(BuildEnvironment, CompilerPluginAndToolLinkingOneLibraryRequireSeparateOptions) {
    using namespace lito::package;
    auto       project = ResolvedPackageSelection {};
    auto       host    = ResolvedPackageSelection {};
    const auto names   = strings("generator"_str, "marker"_str, "support"_str);
    for (const auto& name : names) {
        ResolvedPackageSelection* selections[] = { &project, &host };
        for (auto* selection : selections) {
            auto package            = ResolvedPackage {};
            package.manifest.name   = name.clone();
            package.manifest.root   = PathBuf::from(name.as_str());
            package.source_identity = name.clone();
            if (name == "support"_str)
                package.manifest.targets.push(lito::manifest::PackageTargetManifest::Library(
                    name.clone(),
                    lito::manifest::LibraryOutput::Static(name.clone()),
                    lito::manifest::TargetSourceManifest {},
                    false,
                    Vec<String>::make()));
            selection->graph.packages.push(rstd::move(package));
        }
        host.selected_package_names.push(name.clone());
    }
    for (usize index {}; index < usize(2); ++index) {
        auto id = PackageTargetId { names[index].clone(),
                                    index == usize {} ? PackageTargetKind::Binary
                                                      : PackageTargetKind::Plugin,
                                    names[index].clone() };
        host.effective_targets.push(id.clone());
        host.selected_targets.push(rstd::move(id));
        host.active_graph.dependencies.push(SelectedPackageDependency {
            .consumer     = { index, true },
            .provider     = { usize(2), true },
            .kind         = DependencyKind::Normal,
            .type         = DependencyType::Cpp,
            .uses_library = true,
        });
    }
    auto placements = merge_host_build_selection(project, host, None(), Some("RTTI differs"_str));
    ASSERT_TRUE(placements.is_ok());
    ASSERT_EQ(placements->len(), usize(2));
    EXPECT_TRUE((*placements)[usize {}].shared);
    EXPECT_FALSE((*placements)[usize(1)].shared);
    EXPECT_EQ((*placements)[usize(1)].reason.as_str(), "support: RTTI differs"_str);
}

TEST_F(BuildEnvironment, SharedBuildRequiresMoreThanBmiCompatibility) {
    auto project = lito::cpp::ProfileSpec {};
    auto host    = lito::cpp::ProfileSpec {};
    EXPECT_TRUE(lito::cpp::check_build_environment(project, host).is_none());
    host.cpp.common.codegen.optimization = Some(lito::manifest::Optimization::Level3);
    EXPECT_EQ(lito::cpp::check_build_environment(project, host).unwrap(),
              lito::cpp::BuildEnvironmentDifference::CppOptions);
    host = lito::cpp::ProfileSpec {};
    host.linker_options.push("-Wl,--as-needed"_Str);
    EXPECT_EQ(lito::cpp::check_build_environment(project, host).unwrap(),
              lito::cpp::BuildEnvironmentDifference::Link);
    host      = lito::cpp::ProfileSpec {};
    host.name = "other-profile"_Str;
    EXPECT_EQ(lito::cpp::check_build_environment(project, host).unwrap(),
              lito::cpp::BuildEnvironmentDifference::Profile);
}

TEST_F(BuildEnvironment, HostPlacementSeparatesProductsOfTheSamePackage) {
    using namespace lito::package;
    auto                      project      = ResolvedPackageSelection {};
    auto                      host         = ResolvedPackageSelection {};
    ResolvedPackageSelection* selections[] = { &project, &host };
    for (auto* selection : selections) {
        auto package            = ResolvedPackage {};
        package.manifest.name   = "support"_Str;
        package.manifest.root   = PathBuf::from("support"_str);
        package.source_identity = "support-source"_Str;
        selection->graph.packages.push(rstd::move(package));
        selection->selected_package_names = strings("support"_str);
    }
    auto tool   = PackageTargetId { "support"_Str, PackageTargetKind::Binary, "generator"_Str };
    auto plugin = PackageTargetId { "support"_Str, PackageTargetKind::Plugin, "marker"_Str };
    host.selected_targets.push(tool.clone());
    host.selected_targets.push(plugin.clone());
    host.effective_targets.push(tool.clone());
    host.effective_targets.push(plugin.clone());
    auto placements = merge_host_build_selection(project, host, None(), Some("RTTI differs"_str));
    ASSERT_TRUE(placements.is_ok());
    EXPECT_TRUE((*placements)[usize {}].shared);
    EXPECT_FALSE((*placements)[usize(1)].shared);
    ASSERT_EQ(project.effective_targets.len(), usize(1));
    EXPECT_EQ(project.effective_targets[usize {}], tool);
    ASSERT_EQ(host.effective_targets.len(), usize(1));
    EXPECT_EQ(host.effective_targets[usize {}], plugin);
}

TEST_F(BuildEnvironment, ResolvesHeadersWithoutPluginLinkInputs) {
    if (! rstd::fs::exists(PathBuf::from("/bin/sh"_str).as_path()).unwrap_or(false))
        GTEST_SKIP() << "Requires /bin/sh";
    const ProjectFile files[] = {
        { "bin/llvm-config"_str,
          "#!/bin/sh\n[ \"$1\" = --includedir ] || exit 1\necho include\n"_str,
          lito::source::SourceFileMode::Executable },
        { "include/llvm/Config/llvm-config.h"_str, "#define LLVM_VERSION_MAJOR 22\n"_str },
    };
    auto project = materialize("llvm-headers"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto compiler = lito::CompilerIdentity {
        .path           = project->root.join(PathBuf::from("bin/clang++"_str).as_path()),
        .target         = "x86_64-unknown-linux-gnu"_Str,
        .build_identity = "local-compiler"_Str,
    };
    auto environment =
        lito::system::ResolvedProcessEnvironment::resolve(lito::system::ProcessEnvironmentSpec {});
    ASSERT_TRUE(environment.is_ok());
    auto headers = lito::resolve_llvm_headers(compiler, *environment);
    ASSERT_TRUE(headers.is_ok());
    EXPECT_EQ(headers->include_directory.as_path(),
              headers->prefix.join(PathBuf::from("include"_str).as_path()).as_path());
    EXPECT_TRUE(lito::resolve_clang_sdk(compiler, *environment).is_err());
}

TEST_F(BuildEnvironment, ResolvesWrappedClangHeadersAndPluginSdkFromResourceDirectory) {
    if (! rstd::fs::exists(PathBuf::from("/bin/sh"_str).as_path()).unwrap_or(false))
        GTEST_SKIP() << "Requires /bin/sh";
    const ProjectFile files[] = {
        { "usr/lib/ccache/bin/clang++"_str, ""_str },
        { "usr/bin/llvm-config"_str,
          "#!/bin/sh\ncase \"$1\" in\n--includedir) echo include;;\n"
          "--cxxflags) echo -fno-rtti;;\n*) exit 1;;\nesac\n"_str,
          lito::source::SourceFileMode::Executable },
        { "usr/lib/clang/23/include/stddef.h"_str, ""_str },
        { "usr/include/llvm/Config/llvm-config.h"_str, "#define LLVM_VERSION_MAJOR 23\n"_str },
        { "usr/include/clang/Frontend/FrontendPluginRegistry.h"_str, ""_str },
        { "usr/lib/cmake/clang/ClangConfig.cmake"_str, ""_str },
        { "usr/lib/libclang-cpp.so"_str, ""_str },
    };
    auto project = materialize("wrapped-clang"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto root     = rstd::fs::canonicalize(project->root.as_path()).unwrap();
    auto compiler = lito::CompilerIdentity {
        .path               = root.join("usr/lib/ccache/bin/clang++"_str),
        .target             = "x86_64-unknown-linux-gnu"_Str,
        .resource_directory = root.join("usr/lib/clang/23"_str),
        .build_identity     = "wrapped-compiler"_Str,
    };
    auto environment =
        lito::system::ResolvedProcessEnvironment::resolve(lito::system::ProcessEnvironmentSpec {});
    ASSERT_TRUE(environment.is_ok());
    auto headers = lito::resolve_llvm_headers(compiler, *environment);
    ASSERT_TRUE(headers.is_ok());
    EXPECT_EQ(headers->llvm_config.as_path(), root.join("usr/bin/llvm-config"_str).as_path());
    auto sdk = lito::resolve_clang_sdk(compiler, *environment);
    ASSERT_TRUE(sdk.is_ok());
    EXPECT_EQ(sdk->headers.prefix.as_path(), headers->prefix.as_path());
    EXPECT_EQ(sdk->clang_cpp.as_path(), root.join("usr/lib/libclang-cpp.so"_str).as_path());
    EXPECT_FALSE(sdk->rtti);
}

TEST_F(BuildEnvironment, PrefersCompilerSdkAndOnlyFallsBackForKnownResourceLayouts) {
    const ProjectFile files[] = {
        { "llvm-22/bin/llvm-config"_str, "invalid"_str },
        { "llvm-23/bin/llvm-config"_str, ""_str },
        { "wrapper/bin/clang++"_str, ""_str },
    };
    auto project = materialize("llvm-prefixes"_str, files);
    ASSERT_TRUE(project.is_ok());
    const auto& root     = project->root;
    auto        compiler = lito::CompilerIdentity {
        .path               = root.join("llvm-22/bin/clang++"_str),
        .target             = "x86_64-unknown-linux-gnu"_Str,
        .resource_directory = root.join("llvm-23/lib64/clang/23"_str),
    };
    EXPECT_EQ(lito::compiler_sdk_prefix(compiler).unwrap(), root.join("llvm-22"_str).as_path());
    compiler.path = root.join("wrapper/bin/clang++"_str);
    EXPECT_EQ(lito::compiler_sdk_prefix(compiler).unwrap(), root.join("llvm-23"_str).as_path());
    compiler.resource_directory = root.join("llvm-23/share/clang/23"_str);
    EXPECT_EQ(lito::compiler_sdk_prefix(compiler).unwrap(), root.join("wrapper"_str).as_path());
    compiler.resource_directory = root.join("llvm-23/lib/clang/custom"_str);
    EXPECT_EQ(lito::compiler_sdk_prefix(compiler).unwrap(), root.join("wrapper"_str).as_path());
}

TEST_F(BuildEnvironment, PathBuildToolsUseOwnerAndEffectivePathIdentity) {
    const ProjectFile files[] = {
        { "first/lito-fixture-generator"_str,
          "first\n"_str,
          lito::source::SourceFileMode::Executable },
        { "second/lito-fixture-generator"_str,
          "second\n"_str,
          lito::source::SourceFileMode::Executable },
        { "owner/tools/generate"_str, "owned\n"_str, lito::source::SourceFileMode::Executable },
        { "owner/tools/not-executable"_str, "data\n"_str },
    };
    auto project = materialize("path-tool-resolution"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto first    = project->root.join(PathBuf::from("first"_str).as_path());
    auto second   = project->root.join(PathBuf::from("second"_str).as_path());
    auto owner    = project->root.join(PathBuf::from("owner"_str).as_path());
    auto metadata = lito::cpp::PackageMetadata {};
    auto add      = [&](ref<str> package, ref<str> requested) {
        metadata.build_tools.push(lito::cpp::PackageBuildToolRequirement {
            .package = String::make(package),
            .root    = owner.clone(),
            .requirement =
                lito::manifest::BuildToolRequirement {
                    .alias  = "generator"_Str,
                    .source = lito::manifest::BuildToolSource::Path(PathBuf::from(requested)),
                },
        });
    };
    add("first-owner"_str, "lito-fixture-generator"_str);
    add("second-owner"_str, "tools/generate"_str);
    auto host = lito::system::HostInfo {
        .architecture = lito::system::Architecture::X86_64,
        .os           = "linux"_Str,
    };
    auto layout = lito::BuildLayout::resolve(
        project->root.as_path(), build_root("path-tool-resolution"_str).as_path(), "release"_str);
    auto resolve =
        [&](const PathBuf& directory) -> lito::HostBuildToolResult<lito::ResolvedHostBuildTools> {
        auto environment = lito::system::ResolvedProcessEnvironment::resolve(
            {}, Some(directory.as_path().as_os_str()), project->root.as_path());
        if (environment.is_err())
            return Err(lito::HostBuildToolError::System(rstd::move(environment).unwrap_err()));
        auto resolver = lito::tools::ToolResolver(*environment);
        return lito::resolve_host_build_tools(metadata,
                                              strings("first-owner"_str, "second-owner"_str),
                                              host,
                                              layout,
                                              resolver,
                                              *environment,
                                              {},
                                              usize(1));
    };
    auto initial = resolve(first);
    ASSERT_TRUE(initial.is_ok());
    auto tool = initial->get("first-owner"_str, "generator"_str);
    ASSERT_TRUE(tool.is_some());
    EXPECT_TRUE(initial->get("generator"_str).is_none());
    auto owned = initial->get("second-owner"_str, "generator"_str);
    ASSERT_TRUE(owned.is_some());
    auto expected =
        rstd::fs::canonicalize(owner.join(PathBuf::from("tools/generate"_str).as_path()).as_path());
    ASSERT_TRUE(expected.is_ok());
    EXPECT_EQ((**owned).executable.as_path(), expected->as_path());
    auto repeated = resolve(first);
    ASSERT_TRUE(repeated.is_ok());
    EXPECT_EQ((**repeated->get("first-owner"_str, "generator"_str)).identity.as_str(),
              (**tool).identity.as_str());
    auto switched = resolve(second);
    ASSERT_TRUE(switched.is_ok());
    EXPECT_NE((**switched->get("first-owner"_str, "generator"_str)).identity.as_str(),
              (**tool).identity.as_str());
    auto executable = first.join(PathBuf::from("lito-fixture-generator"_str).as_path());
    ASSERT_TRUE(rstd::fs::write(executable.as_path(), "changed\n"_str.as_bytes()).is_ok());
    auto updated = resolve(first);
    ASSERT_TRUE(updated.is_ok());
    EXPECT_NE((**updated->get("first-owner"_str, "generator"_str)).identity.as_str(),
              (**tool).identity.as_str());
    metadata.build_tools.clear();
    add("first-owner"_str, executable.as_path().to_string_lossy().as_str());
    auto absolute = resolve(second);
    ASSERT_TRUE(absolute.is_ok());
    EXPECT_EQ((**absolute->get("first-owner"_str, "generator"_str)).executable.as_path(),
              executable.as_path());
    metadata.build_tools.clear();
    add("first-owner"_str, "tools/missing"_str);
    EXPECT_TRUE(resolve(first).is_err());
#if RSTD_OS_UNIX
    metadata.build_tools.clear();
    add("first-owner"_str, "tools/not-executable"_str);
    EXPECT_TRUE(resolve(first).is_err());
#endif
}

TEST_F(BuildEnvironment, EnvironmentIsSharedWithinBuild) {
    const ProjectFile files[] = {
        {
            "lito.toml"_str,
            R"toml([package]
name = "fixture-environment-cache"
version = "0.1.0"

[lib]
name = "fixture-environment-cache"
module = "fixture.environment"
archive = "fixture_environment_cache"
sources = ["one.cpp", "two.cpp"]
)toml"_str,
        },
        { "shared.hpp"_str, "inline constexpr int fixture_environment_shared = 0;\n"_str },
        {
            "one.cpp"_str,
            R"cpp(#include "shared.hpp"

extern "C" auto fixture_environment_one() -> int {
    return 1 + fixture_environment_shared;
}
)cpp"_str,
        },
        {
            "two.cpp"_str,
            R"cpp(#include "shared.hpp"

extern "C" auto fixture_environment_two() -> int {
    return 2 + fixture_environment_shared;
}
)cpp"_str,
        },
    };
    auto project = materialize("environment"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto root   = project->root.clone();
    auto output = build_root("environment"_str);
    auto request =
        build_request(root.as_path(), output.as_path(), strings("fixture-environment-cache"_str));
    request.configuration.global_options.cpp.push(lito::config::BuildOptionInput {
        .arguments = strings("-DFIXTURE_CPP=1"_str),
        .source    = "config.build.options"_Str,
    });
    request.configuration.global_options.c.push(lito::config::BuildOptionInput {
        .arguments = strings("-DFIXTURE_C=1"_str),
        .source    = "CFLAGS"_Str,
    });
    request.configuration.global_options.linker.push(lito::config::BuildOptionInput {
        .arguments = strings("-Wl,--as-needed"_str),
        .source    = "config.build.linker-options"_Str,
    });
    request.execution.scan.jobs    = Some(usize(2));
    request.execution.compile.jobs = Some(usize(2));
    auto progress                  = CompileProgressCapture {};
    request.observer               = Some(lito::BuildEventSink {
        .context = rstd::addressof(progress),
        .notify  = capture_compile_progress,
    });
    request.setup_reporter         = Some(lito::BuildSetupReportSink {
        .context = rstd::addressof(progress),
        .notify  = capture_build_setup,
    });
    request.tool_reporter          = Some(lito::tools::HostToolResolutionSink {
        .context = rstd::addressof(progress),
        .notify  = capture_host_tool,
    });
    auto summary                   = lito::build(request);
    ASSERT_TRUE(summary.is_ok());
    ASSERT_EQ(progress.requested_tools.len(), usize(4));
    ASSERT_EQ(progress.resolved_tools.len(), usize(4));
    EXPECT_TRUE(progress.host_tools.is_empty());
    for (const auto& path : progress.requested_tools) EXPECT_FALSE(path.is_empty());
    for (const auto& path : progress.resolved_tools) EXPECT_TRUE(path.as_path().is_absolute());
    ASSERT_EQ(progress.option_domains.len(), usize(3));
    EXPECT_EQ(progress.option_domains[usize {}], lito::BuildOptionReportDomain::Cpp);
    EXPECT_EQ(progress.option_domains[usize(1)], lito::BuildOptionReportDomain::C);
    EXPECT_EQ(progress.option_domains[usize(2)], lito::BuildOptionReportDomain::Link);
    EXPECT_EQ(progress.option_sources[usize {}].as_str(), "config.build.options"_str);
    EXPECT_EQ(progress.option_sources[usize(1)].as_str(), "CFLAGS"_str);
    EXPECT_EQ(progress.option_sources[usize(2)].as_str(), "config.build.linker-options"_str);
    EXPECT_EQ(progress.profile.as_str(), "debug"_str);
    ASSERT_EQ(progress.profile_values.len(), usize(11));
    EXPECT_FALSE(progress.missing);
    ASSERT_EQ(progress.values.len(), usize(2));
    EXPECT_EQ(progress.values[usize {}].current, usize(1));
    EXPECT_EQ(progress.values[usize(1)].current, usize(2));
    EXPECT_EQ(progress.values[usize {}].total, usize(2));
    EXPECT_EQ(progress.values[usize(1)].total, usize(2));
    EXPECT_EQ(summary->toolchain.preprocessor_environment_entries, usize(1));
    EXPECT_EQ(summary->toolchain.preprocessor_environment_queries, usize(1));
    EXPECT_GE(summary->toolchain.preprocessor_environment_hits, usize(1));
    EXPECT_EQ(summary->scan_profile.execution().jobs, usize(2));
    EXPECT_EQ(summary->scan_profile.execution().tasks, usize(2));
    EXPECT_EQ(summary->scan_profile.execution().max_active, usize(2));
    EXPECT_FALSE(summary->scan_profile.execution().task_work.is_zero());
    EXPECT_FALSE(summary->scan_profile.execution().completion_wait.is_zero());
    EXPECT_EQ(summary->compile_execution.jobs, usize(2));
    EXPECT_EQ(summary->compile_execution.tasks, usize(2));
    EXPECT_EQ(summary->compile_execution.max_active, usize(2));
    EXPECT_EQ(summary->compile_execution.plan_nodes, usize(2));
    EXPECT_GT(summary->compile_execution.plan_retained_bytes, usize {});
    EXPECT_GT(summary->compile_execution.plan_invocation_bytes, usize {});
    EXPECT_EQ(summary->compile_execution.cache_evaluations, usize(2));
    EXPECT_FALSE(summary->compile_execution.task_work.is_zero());
    EXPECT_FALSE(summary->compile_execution.wall.is_zero());
    EXPECT_EQ(summary->frontend.source_requests, usize(4));
    EXPECT_EQ(summary->frontend.source_reads, usize(3));
    EXPECT_EQ(summary->frontend.lex_builds, usize(3));
    EXPECT_EQ(summary->frontend.persistent_fingerprint_requests, usize(4));
    EXPECT_EQ(summary->frontend.persistent_fingerprint_hits, usize(1));
    EXPECT_EQ(summary->frontend.persistent_fingerprint_builds, usize(3));
    EXPECT_EQ(summary->scan_graph.headers, usize(1));
    EXPECT_EQ(summary->scan_graph.header_edges, usize(2));
    EXPECT_EQ(summary->scan_graph.pending_peak, usize(2));
    EXPECT_EQ(summary->scan_graph.unknown_headers, usize(1));
    auto report  = output.join(PathBuf::from("timing.txt"_str).as_path());
    auto emitted = lito::timing_output::emit(*summary,
                                             lito::timing_output::OutputOptions {
                                                 .file = Some(report.clone()),
                                             });
    ASSERT_TRUE(emitted.is_ok());
    auto contents = rstd::fs::read_to_string(report.as_path());
    ASSERT_TRUE(contents.is_ok());
    EXPECT_TRUE(contents->as_str().contains("frontend"_str));
    EXPECT_TRUE(contents->as_str().contains("scan graph"_str));
    EXPECT_TRUE(contents->as_str().contains("compile execution"_str));
    EXPECT_TRUE(contents->as_str().contains("build.compile"_str));
    EXPECT_TRUE(contents->as_str().contains("aggregate timing"_str));
}

TEST_F(BuildEnvironment, CompilerDefaultHeadersKeepToolchainOwnership) {
    constexpr ProjectFile files[] = {
        { "lito.toml"_str, R"toml([package]
name = "fixture-toolchain-header-owner"
version = "0.1.0"

[[bin]]
name = "fixture-toolchain-header-owner"
link-stdlib = false
sources = ["main.cpp"]
)toml"_str },
        { "main.cpp"_str, R"cpp(#include <stddef.h>

auto main() -> int {
    return sizeof(size_t) == 0;
}
)cpp"_str },
    };
    auto project = materialize("toolchain-header-owner"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto request = project_build_request(
        "toolchain-header-owner"_str, project->root.as_path(), Vec<String>::make());
    auto summary = lito::build(request);

    ASSERT_TRUE(summary.is_ok());
    EXPECT_GT(summary->scan_graph.toolchain_headers, usize {});
    EXPECT_EQ(summary->scan_graph.unknown_headers, usize {});
}

TEST_F(BuildEnvironment, ExplicitGlobalIncludeRemainsUnknown) {
    constexpr ProjectFile files[] = {
        { "lito.toml"_str, R"toml([package]
name = "fixture-unknown-header-owner"
version = "0.1.0"

[[bin]]
name = "fixture-unknown-header-owner"
link-stdlib = false
sources = ["main.cpp"]
)toml"_str },
        { "include/value.hpp"_str, "inline constexpr int fixture_value = 0;\n"_str },
        { "main.cpp"_str, R"cpp(#include "value.hpp"

auto main() -> int {
    return fixture_value;
}
)cpp"_str },
    };
    auto project = materialize("unknown-header-owner"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto request = project_build_request(
        "unknown-header-owner"_str, project->root.as_path(), Vec<String>::make());
    auto include = project->root.join(PathBuf::from("include"_str).as_path());
    request.configuration.global_options.cpp.push(lito::config::BuildOptionInput {
        .arguments = strings(rstd::format("-I{}", include.as_path()).as_str()),
        .source    = "CXXFLAGS"_Str,
    });
    auto summary = lito::build(request);

    ASSERT_TRUE(summary.is_ok());
    EXPECT_EQ(summary->scan_graph.headers, usize(1));
    EXPECT_EQ(summary->scan_graph.unknown_headers, usize(1));
    EXPECT_EQ(summary->scan_graph.toolchain_headers, usize {});
}

TEST_F(BuildEnvironment, BuildEventsUseReadablePackageTargets) {
    constexpr ProjectFile files[] = {
        { "lito.toml"_str, R"toml([package]
name = "fixture-visible-events"
version = "0.1.0"

[lib]
name = "fixture-visible-events"
module = "fixture.visible.events"
archive = "fixture_visible_events"
sources = ["lib.cpp"]

[[bin]]
name = "fixture-visible-events"
sources = ["main.cpp"]
link-stdlib = false
)toml"_str },
        { "lib.cpp"_str, "extern \"C\" auto fixture_visible_events() -> int { return 0; }\n"_str },
        { "main.cpp"_str, "int main() { return 0; }\n"_str },
    };
    auto project = materialize("visible-build-events"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto output  = build_root("visible-build-events"_str);
    auto request = build_request(
        project->root.as_path(), output.as_path(), strings("fixture-visible-events"_str));
    auto captured    = CompileProgressCapture {};
    request.observer = Some(lito::BuildEventSink {
        .context = rstd::addressof(captured),
        .notify  = capture_compile_progress,
    });
    auto summary     = lito::build(request);
    ASSERT_TRUE(summary.is_ok());
    ASSERT_EQ(captured.target_event_kinds.len(), captured.target_names.len());
    auto saw_scan    = false;
    auto saw_compile = false;
    auto saw_archive = false;
    auto saw_link    = false;
    for (usize index {}; index < captured.target_names.len(); ++index) {
        const auto& target = captured.target_names[index];
        EXPECT_FALSE(target.as_str().contains("lito-pkg-"_str));
        if (captured.target_event_kinds[index] == lito::BuildEventKind::Archive) {
            saw_archive = true;
            EXPECT_EQ(target.as_str(), "fixture-visible-events::lib::fixture-visible-events"_str);
        } else if (captured.target_event_kinds[index] == lito::BuildEventKind::Link) {
            saw_link = true;
            EXPECT_EQ(target.as_str(), "fixture-visible-events::bin::fixture-visible-events"_str);
        } else if (captured.target_event_kinds[index] == lito::BuildEventKind::Scan) {
            saw_scan = true;
        } else if (captured.target_event_kinds[index] == lito::BuildEventKind::Compile) {
            saw_compile = true;
        }
    }
    EXPECT_TRUE(saw_scan);
    EXPECT_TRUE(saw_compile);
    EXPECT_TRUE(saw_archive);
    EXPECT_TRUE(saw_link);

    auto repeated_capture = CompileProgressCapture {};
    request.observer      = Some(lito::BuildEventSink {
        .context = rstd::addressof(repeated_capture),
        .notify  = capture_compile_progress,
    });
    auto repeated         = lito::build(request);
    ASSERT_TRUE(repeated.is_ok());
    auto saw_archive_reuse = false;
    saw_archive            = false;
    for (auto kind : repeated_capture.target_event_kinds) {
        if (kind == lito::BuildEventKind::ArchiveReuse) saw_archive_reuse = true;
        if (kind == lito::BuildEventKind::Archive) saw_archive = true;
    }
    EXPECT_TRUE(saw_archive_reuse);
    EXPECT_FALSE(saw_archive);

    const lito::BuiltArtifact* archive = nullptr;
    for (const auto& artifact : repeated->product.artifacts) {
        if (artifact.kind == lito::cpp::ArtifactKind::StaticLibrary) {
            archive = rstd::addressof(artifact);
            break;
        }
    }
    ASSERT_NE(archive, nullptr);
    ASSERT_TRUE(rstd::fs::write(archive->primary.path.as_path(), "damaged"_str.as_bytes()).is_ok());
    auto repaired_capture = CompileProgressCapture {};
    request.observer      = Some(lito::BuildEventSink {
        .context = rstd::addressof(repaired_capture),
        .notify  = capture_compile_progress,
    });
    auto repaired         = lito::build(request);
    ASSERT_TRUE(repaired.is_ok());
    saw_archive       = false;
    saw_archive_reuse = false;
    for (auto kind : repaired_capture.target_event_kinds) {
        if (kind == lito::BuildEventKind::Archive) saw_archive = true;
        if (kind == lito::BuildEventKind::ArchiveReuse) saw_archive_reuse = true;
    }
    EXPECT_TRUE(saw_archive);
    EXPECT_FALSE(saw_archive_reuse);
}
