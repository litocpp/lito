#include <rstd/test/gtest.hpp>
#include <rstd/macro.hpp>

import rstd;
import rstd.json;
import rstd.test;
import lito.driver;
import lito.core;
import lito.test.support;

using namespace rstd::prelude;
using namespace rstd::literals;
using PathBuf = rstd::path::PathBuf;

using namespace lito_test;

class BuildCommand : public ProjectFixture {
protected:
    auto verify_standard_library_module(lito::config::StandardLibrary family,
                                        ref<str>                      name,
                                        ref<str> logical_name = "std"_str) -> void;
};

struct ScanPackageEvents {
    Vec<lito::BuildProgress> values;
    usize                    finished {};
    usize                    failed {};
    usize                    files {};
    usize                    late_file_at {};
    usize                    all_packages_at {};
    usize                    sequence {};
    usize                    finalize_at {};
    usize                    finalize_started_at {};
    usize                    finalize_starts {};
    usize                    plan_at {};
    usize                    graph_at {};
    usize                    check_at {};
    usize                    summaries {};
    usize                    scan_units {};
    usize                    plan_units {};
    usize                    dependencies {};
    usize                    actions {};
    usize                    artifacts {};
};

void capture_scan_packages(void* raw, const lito::BuildEvent& event) noexcept {
    auto& capture = *static_cast<ScanPackageEvents*>(raw);
    ++capture.sequence;
    if (event.kind == lito::BuildEventKind::ScanFinalize && ! event.completed) {
        capture.finalize_started_at = capture.sequence;
        ++capture.finalize_starts;
    }
    if (event.kind == lito::BuildEventKind::Preparation && event.completed &&
        event.preparation.is_some()) {
        ++capture.summaries;
        const auto& summary = *event.preparation;
        if (summary.is_ScanFinalize()) {
            capture.finalize_at = capture.sequence;
            capture.scan_units  = summary.as_ScanFinalize().units;
        } else if (summary.is_CompilePlan()) {
            capture.plan_at      = capture.sequence;
            capture.plan_units   = summary.as_CompilePlan().units;
            capture.dependencies = summary.as_CompilePlan().dependencies;
        } else {
            capture.graph_at  = capture.sequence;
            capture.actions   = summary.as_ExecutionGraph().actions;
            capture.artifacts = summary.as_ExecutionGraph().artifacts;
        }
    }
    if (event.kind == lito::BuildEventKind::CacheCheck && capture.check_at == usize {})
        capture.check_at = capture.sequence;
    if (event.kind == lito::BuildEventKind::Scan || event.kind == lito::BuildEventKind::ScanReuse) {
        ++capture.files;
        if (event.path.to_string_lossy().as_str().ends_with("late.cppm"_str))
            capture.late_file_at = capture.sequence;
    }
    if (event.kind != lito::BuildEventKind::ScanPackages || event.progress.is_none()) return;
    capture.values.emplace_back(*event.progress);
    if (event.progress->current == event.progress->total && capture.all_packages_at == usize {})
        capture.all_packages_at = capture.sequence;
    if (event.completed) ++capture.finished;
    if (event.failed) ++capture.failed;
}

TEST_F(BuildCommand, ScanProgressCountsPackagesAcrossTargetsAndImportDiscovery) {
    const ProjectFile files[] = {
        { "lito.toml"_str, R"toml([package]
name = "scan-app"
version = "0.1.0"
[lib]
name = "scan-app"
module = "progress.app"
archive = "scan-app"
[[bin]]
name = "first"
sources = ["first.cpp"]
link-stdlib = false
[[bin]]
name = "second"
sources = ["second.cpp"]
link-stdlib = false
[dependencies]
scan-dep = { path = "dep", pub = true }
)toml"_str },
        { "src/lib.cppm"_str, "export module progress.app; export import progress.dep;\n"_str },
        { "first.cpp"_str,
          "import progress.app; int main() { return answer() == 42 ? 0 : 1; }\n"_str },
        { "second.cpp"_str,
          "import progress.app; int main() { return answer() == 42 ? 0 : 1; }\n"_str },
        { "dep/lito.toml"_str, R"toml([package]
name = "scan-dep"
version = "0.1.0"
[lib]
name = "scan-dep"
module = "progress.dep"
archive = "scan-dep"
)toml"_str },
        { "dep/src/lib.cppm"_str, "export module progress.dep; export import :late;\n"_str },
        { "dep/src/late.cppm"_str,
          "export module progress.dep:late; export int answer() { return 42; }\n"_str },
    };
    auto project = materialize("scan-package-progress"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto request = build_request(project->root.as_path(),
                                 build_root("scan-package-progress"_str).as_path(),
                                 strings("scan-app"_str));
    for (usize run {}; run < usize(2); ++run) {
        auto capture = ScanPackageEvents {};
        request.observer =
            Some(lito::BuildEventSink { .context = &capture, .notify = capture_scan_packages });
        auto built = lito::build(request);
        if (built.is_err()) {
            rstd::test::fail_current(
                error_chain_text(built.unwrap_err()).as_str(), __FILE__, __LINE__, true);
            return;
        }
        ASSERT_EQ(capture.values.len(), usize(4));
        EXPECT_EQ(capture.values[usize {}].current, usize {});
        EXPECT_EQ(capture.values[usize(1)].current, usize(1));
        EXPECT_EQ(capture.values[usize(2)].current, usize(2));
        EXPECT_EQ(capture.values[usize(3)].current, usize(2));
        for (const auto& value : capture.values) EXPECT_EQ(value.total, usize(2));
        EXPECT_EQ(capture.finished, usize(1));
        EXPECT_EQ(capture.failed, usize {});
        EXPECT_EQ(capture.files, usize(5));
        EXPECT_TRUE(capture.late_file_at > usize {});
        EXPECT_TRUE(capture.all_packages_at > capture.late_file_at);
        EXPECT_EQ(capture.summaries, usize(3));
        EXPECT_EQ(capture.finalize_starts, usize(1));
        EXPECT_TRUE(capture.finalize_started_at > capture.all_packages_at);
        EXPECT_TRUE(capture.finalize_at > capture.finalize_started_at);
        EXPECT_TRUE(capture.plan_at > capture.finalize_at);
        EXPECT_TRUE(capture.graph_at > capture.plan_at);
        EXPECT_TRUE(capture.check_at > capture.graph_at);
        EXPECT_EQ(capture.scan_units, usize(5));
        EXPECT_EQ(capture.plan_units, usize(5));
        EXPECT_EQ(capture.dependencies, usize(4));
        EXPECT_EQ(capture.actions, usize(9));
        EXPECT_EQ(capture.artifacts, usize(17));
        if (run != usize {}) EXPECT_EQ(built->compiled, usize {});
    }
    auto broken = project->root.join(PathBuf::from("dep/src/late.cppm"_str).as_path());
    ASSERT_TRUE(rstd::fs::write(broken.as_path(), "#error scan failure\n"_str.as_bytes()).is_ok());
    auto failure = ScanPackageEvents {};
    request.observer =
        Some(lito::BuildEventSink { .context = &failure, .notify = capture_scan_packages });
    EXPECT_TRUE(lito::build(request).is_err());
    EXPECT_EQ(failure.finished, usize(1));
    EXPECT_EQ(failure.failed, usize(1));
    EXPECT_EQ(failure.all_packages_at, usize {});
    EXPECT_EQ(failure.summaries, usize {});
    EXPECT_EQ(failure.finalize_starts, usize {});
}

TEST_F(BuildCommand, BuildsObjectiveCppSourceWithMatchingScanLanguage) {
    const ProjectFile files[] = {
        { "lito.toml"_str, R"toml([package]
name = "objective-cpp-source"
version = "0.1.0"

[[bin]]
name = "objective-cpp-source"
sources = ["main.mm"]
link-stdlib = false
)toml"_str },
        { "main.mm"_str, R"cpp(#ifndef __OBJC__
#error Objective-C++ language mode required
#endif
int main() { return 0; }
)cpp"_str },
    };
    auto project = materialize("objective-cpp-source"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto built = lito::build(build_request(project->root.as_path(),
                                           build_root("objective-cpp-source"_str).as_path(),
                                           Vec<String>::make(),
                                           build_profile("release"_str)));
    ASSERT_TRUE(built.is_ok());
}

TEST_F(BuildCommand, DiscoversConditionalSourceGroupsAlongsideModules) {
    const ProjectFile files[] = {
        { "lito.toml"_str, R"toml([package]
name = "conditional-module-sources"
version = "0.1.0"

[lib]
name = "conditional-module-sources"
module = "conditional.sources"
archive = "conditional-sources"
when = [
  { condition = 'feature.native', source-groups = ["native"] },
  { condition = 'feature.disabled', source-groups = ["disabled"] },
]

[features]
native = { default = true }
disabled = { default = false }

[source-groups.native]
sources = ["native.cpp", "bridge.mm"]

[source-groups.disabled]
sources = ["disabled.cpp"]

[[bin]]
name = "conditional-module-sources"
sources = ["main.cpp"]
link-stdlib = false
)toml"_str },
        { "src/lib.cppm"_str, "export module conditional.sources; export import :value;\n"_str },
        { "src/value.cppm"_str,
          "export module conditional.sources:value; export int answer();\n"_str },
        { "src/value.cpp"_str, R"cpp(module;
extern "C" int native_value();
extern "C" int bridge_value();
module conditional.sources;
int answer() { return native_value() + bridge_value(); }
)cpp"_str },
        { "native.cpp"_str, "extern \"C\" int native_value() { return 7; }\n"_str },
        { "bridge.mm"_str, R"cpp(#ifndef __OBJC__
#error Objective-C++ language mode required
#endif
extern "C" int bridge_value() { return 35; }
)cpp"_str },
        { "disabled.cpp"_str, "#error inactive source group must not be compiled\n"_str },
        { "main.cpp"_str,
          "import conditional.sources; int main() { return answer() == 42 ? 0 : 1; }\n"_str },
    };
    auto project = materialize("conditional-module-sources"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto request = build_request(project->root.as_path(),
                                 build_root("conditional-module-sources"_str).as_path(),
                                 strings("conditional-module-sources"_str),
                                 build_profile("release"_str));
    auto built   = lito::build(request);
    if (built.is_err())
        rstd::test::fail_current(
            error_chain_text(built.unwrap_err()).as_str(), __FILE__, __LINE__, false);
    ASSERT_TRUE(built.is_ok());
    EXPECT_EQ(built->scanned, usize(6));
    auto executed = false;
    for (const auto& artifact : built->product.artifacts) {
        if (artifact.target.kind != lito::package::PackageTargetKind::Binary) continue;
        auto status =
            rstd::process::Command::make(artifact.primary.path.as_path().as_os_str()).status();
        ASSERT_TRUE(status.is_ok());
        EXPECT_TRUE(status->success());
        executed = true;
    }
    EXPECT_TRUE(executed);
    auto warm = lito::build(request);
    ASSERT_TRUE(warm.is_ok());
    EXPECT_EQ(warm->compiled, usize());
}

TEST_F(BuildCommand, SourceOptionsMatchPackageFilesAndInvalidateOneObject) {
    const auto        manifest = R"toml([package]
name = "file-options"
version = "0.1.0"

[lib]
name = "file-options"
module = "file.options"
archive = "file-options"
source-groups = ["native"]

[source-groups.native]
standard = "c99"
sources = ["native/value.c"]

[[bin]]
name = "file-options"
sources = ["main.cpp", "other/main.cpp"]
link-stdlib = false

[source-options]
"src/lib.cppm" = ["-DMODULE_ONLY"]
"native/value.c" = ["-DC_ONLY"]
"main.cpp" = ["-DMAIN_ONLY", "-falign-loops=16"]
)toml"_str;
    const ProjectFile files[]  = {
        { "lito.toml"_str, manifest },
        { "src/lib.cppm"_str, R"cpp(export module file.options;
#ifdef MODULE_ONLY
export import :value;
#endif
)cpp"_str },
        { "src/value.cppm"_str, R"cpp(export module file.options:value;
#ifdef MODULE_ONLY
#error module options leaked to a partition
#endif
export int value() { return 42; }
)cpp"_str },
        { "native/value.c"_str, R"c(#ifndef C_ONLY
#error missing C options
#endif
int native_value(void) { return 0; }
)c"_str },
        { "main.cpp"_str, R"cpp(#ifndef MAIN_ONLY
#error missing main options
#endif
import file.options;
int main() { return value() == 42 ? 0 : 1; }
)cpp"_str },
        { "other/main.cpp"_str,
          R"cpp(#if defined(MAIN_ONLY) || defined(C_ONLY) || defined(MODULE_ONLY)
#error file options leaked
#endif
int other() { return 0; }
)cpp"_str },
    };
    auto project = materialize("file-options"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto request = project_build_request(
        "file-options"_str, project->root.as_path(), strings("file-options"_str));
    auto built = lito::build(request);
    if (built.is_err())
        rstd::test::fail_current(
            error_chain_text(built.unwrap_err()).as_str(), __FILE__, __LINE__, false);
    ASSERT_TRUE(built.is_ok());
    auto prefix  = manifest.strip_suffix("16\"]\n"_str).unwrap();
    auto changed = rstd::format("{}32\"]\n", prefix);
    ASSERT_TRUE(
        rstd::fs::write(project->root.join(PathBuf::from("lito.toml"_str).as_path()).as_path(),
                        changed.as_str().as_bytes())
            .is_ok());
    auto rebuilt = lito::build(request);
    ASSERT_TRUE(rebuilt.is_ok());
    EXPECT_EQ(rebuilt->compiled, usize(1));
}

TEST_F(BuildCommand, SourceOptionsSelectPkgConfigFlagsByScannedModuleUse) {
    constexpr auto        project_name = "file-pkg"_str;
    constexpr auto        pc           = R"pc(Name: test-ffi
Description: Local compiler requirements
Version: 1.0
Cflags: -I${pcfiledir}/headers -DFROM_PC=1 -fno-strict-aliasing -funknown-lito-flag -fshort-enums -fno-strict-overflow
)pc"_str;
    constexpr ProjectFile files[]      = {
        { "lito.toml"_str, R"toml([package]
name = "file-pkg"
version = "0.1.0"

[lib]
module = "file_pkg"
source-groups = ["native"]

[source-groups.native]
standard = "c99"
sources = ["native.c"]

[[bin]]
name = "file-pkg"
sources = ["main.cpp", "plain.cpp", "other.cpp"]
link-stdlib = false

[external-dependencies.pkg-config.audio]
module = "test-ffi"
usage = "compile"

[source-options]
"native.c" = [{ pkg-config = "audio" }]
"plain.cpp" = ["-DLOCAL", { pkg-config = "audio" }, "-Wno-unused-parameter"]
"main.cpp" = [{ pkg-config = "audio" }]
"src/lib.cppm" = [{ pkg-config = "audio" }]
"src/lib.cpp" = [{ pkg-config = "audio" }]
)toml"_str },
        { "test-ffi.pc"_str, pc },
        { "headers/ffi.h"_str, "#if FROM_PC != 1\n#error Missing configuration\n#endif\n"_str },
        { "src/lib.cppm"_str, "export module file_pkg;\nexport int value();\n"_str },
        { "src/lib.cpp"_str, "module file_pkg;\nint value() { return 0; }\n"_str },
        { "native.c"_str, "#include <ffi.h>\nint native(void) { return 0; }\n"_str },
        { "plain.cpp"_str, "#ifndef LOCAL\n#error missing manual option\n#endif\n"_str },
        { "other.cpp"_str, "#include <ffi.h>\n#ifdef LOCAL\n#error leaked options\n#endif\n"_str },
        { "main.cpp"_str,
          "#if FROM_PC == 1\nimport file_pkg;\n#endif\nint main() { return value(); }\n"_str },
    };
    auto project = materialize(project_name, files);
    ASSERT_TRUE(project.is_ok());
    auto request =
        project_build_request(project_name, project->root.as_path(), strings(project_name));
    request.pkg_config.executable = PathBuf::from("pkg-config"_str);
    request.pkg_config.library_paths.push(project->root.clone());
    auto built = lito::build(request);
    if (built.is_err())
        rstd::test::fail_current(
            error_chain_text(built.unwrap_err()).as_str(), __FILE__, __LINE__, false);
    ASSERT_TRUE(built.is_ok());
    auto commands = rstd::fs::read_to_string(built->compilation_database.as_path()).unwrap();
    auto database = rstd::json::from_str(commands.as_str()).unwrap();
    EXPECT_EQ(database.as_array().unwrap()->len(), usize(6));
    for (const auto& entry : *database.as_array().unwrap()) {
        auto source   = entry["file"_str].as_str().unwrap();
        bool aliasing = false, overflow = false;
        for (const auto& argument : *entry["arguments"_str].as_array().unwrap()) {
            auto text = argument.as_str().unwrap();
            EXPECT_NE(text, "-funknown-lito-flag"_str);
            EXPECT_NE(text, "-fshort-enums"_str);
            if (text == "-fno-strict-aliasing"_str) aliasing = true;
            if (text == "-fno-strict-overflow"_str) overflow = true;
        }
        EXPECT_EQ(aliasing, ! source.ends_with("other.cpp"_str));
        EXPECT_EQ(overflow, source.ends_with("plain.cpp"_str) || source.ends_with("native.c"_str));
    }
    auto warm = lito::build(request);
    ASSERT_TRUE(warm.is_ok());
    EXPECT_EQ(warm->compiled, usize {});
    auto changed = rstd::format("{}-fstrict-overflow\n",
                                pc.strip_suffix("-fno-strict-overflow\n"_str).unwrap());
    ASSERT_TRUE(
        rstd::fs::write(project->root.join(PathBuf::from("test-ffi.pc"_str).as_path()).as_path(),
                        changed.as_str().as_bytes())
            .is_ok());
    auto rebuilt = lito::build(request);
    ASSERT_TRUE(rebuilt.is_ok());
    EXPECT_EQ(rebuilt->compiled, usize(2));
}

TEST_F(BuildCommand, SourceOptionsRejectEscapingPaths) {
    const ProjectFile files[] = {
        { "lito.toml"_str, R"toml([package]
name = "bad-options"
version = "0.1.0"
[[bin]]
name = "bad-options"
sources = ["main.cpp"]
link-stdlib = false
[source-options]
"../main.cpp" = ["-Wall"]
)toml"_str },
        { "main.cpp"_str, "int main() {}\n"_str },
    };
    auto project = materialize("bad-options"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto built = lito::build(project_build_request(
        "bad-options"_str, project->root.as_path(), strings("bad-options"_str)));
    ASSERT_TRUE(built.is_err());
    EXPECT_TRUE(error_chain_text(built.unwrap_err()).as_str().contains("source-options"_str));
}

TEST_F(BuildCommand, FixedSourceGroupStandardsDoNotFollowPackageUpgrades) {
    const ProjectFile files[] = {
        { "lito.toml"_str, R"toml([package]
name = "fixed-group-standards"
version = "0.1.0"

[lib]
name = "fixed-group-standards"
module = "fixed.groups"
archive = "fixed-groups"
path = "src/lib.cppm"
source-root = "src"
source-groups = ["c-runtime", "cpp-runtime"]

[source-groups.c-runtime]
standard = "c99"
sources = ["vendor/value.c"]

[source-groups.cpp-runtime]
standard = "c++20"
sources = ["vendor/value.cpp"]

[usage]
private-include-directories = ["include"]
public-definitions = ["GROUP_PUBLIC=1"]
private-definitions = ["GROUP_PRIVATE=1"]

[[bin]]
name = "fixed-group-standards"
sources = ["main.cpp"]
link-stdlib = false

[dependencies]
raise-c = { path = "raise-c" }
raise-cpp = { path = "raise-cpp", pub = true }
)toml"_str },
        { "include/shared.h"_str, "#define GROUP_HEADER_VALUE 7\n"_str },
        { "src/lib.cppm"_str, R"cpp(module;
#if __cplusplus < 202400L
#error default sources must follow the selected C++ package requirement
#endif
#ifndef CPP_DOMAIN
#error C++ options must reach default sources
#endif
#ifdef C_DOMAIN
#error C options must not enter C++ sources
#endif
extern "C" int fixed_c_value();
extern "C" int fixed_cpp_value();
extern "C" int raised_c_value();
export module fixed.groups;
import raised.cpp;
export int answer() {
    return fixed_c_value() + fixed_cpp_value() + raised_c_value() + raised_cpp_value();
}
)cpp"_str },
        { "vendor/value.c"_str, R"c(#include "shared.h"
#if __STDC_VERSION__ != 199901L
#error source group must remain C99
#endif
#if !defined(C_DOMAIN) || defined(CPP_DOMAIN)
#error source group must use the C option domain
#endif
#if !defined(GROUP_PUBLIC) || !defined(GROUP_PRIVATE)
#error source group must retain target usage
#endif
int fixed_c_value(void) { return GROUP_HEADER_VALUE; }
)c"_str },
        { "vendor/value.cpp"_str, R"cpp(#include "shared.h"
#if __cplusplus != 202002L
#error source group must remain C++20
#endif
#if !defined(CPP_DOMAIN) || defined(C_DOMAIN)
#error source group must use the C++ option domain
#endif
#if !defined(GROUP_PUBLIC) || !defined(GROUP_PRIVATE)
#error source group must retain target usage
#endif
extern "C" int fixed_cpp_value() { return GROUP_HEADER_VALUE + 1; }
)cpp"_str },
        { "main.cpp"_str,
          "import fixed.groups;\nint main() { return answer() == 42 ? 0 : 1; }\n"_str },
        { "raise-c/lito.toml"_str, R"toml([package]
name = "raise-c"
version = "0.1.0"
standard = "c23"
[lib]
name = "raise-c"
archive = "raise-c"
sources = ["raised.c"]
)toml"_str },
        { "raise-c/raised.c"_str, R"c(#if __STDC_VERSION__ < 202311L
#error package sources must follow the C23 requirement
#endif
int raised_c_value(void) { return 9; }
)c"_str },
        { "raise-cpp/lito.toml"_str, R"toml([package]
name = "raise-cpp"
version = "0.1.0"
standard = "c++26"
[lib]
name = "raise-cpp"
module = "raised.cpp"
archive = "raise-cpp"
)toml"_str },
        { "raise-cpp/src/lib.cppm"_str,
          "export module raised.cpp;\nexport int raised_cpp_value() { return 18; }\n"_str },
    };
    auto project = materialize("fixed-group-standards"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto request = project_build_request(
        "fixed-group-standards"_str, project->root.as_path(), strings("fixed-group-standards"_str));
    request.configuration.global_options.cpp.push(lito::config::BuildOptionInput {
        .arguments = strings("-DCPP_DOMAIN=1"_str),
        .source    = "CXXFLAGS"_Str,
    });
    request.configuration.global_options.c.push(lito::config::BuildOptionInput {
        .arguments = strings("-DC_DOMAIN=1"_str),
        .source    = "CFLAGS"_Str,
    });
    auto built = lito::build(request);
    if (built.is_err())
        rstd::test::fail_current(
            error_chain_text(built.unwrap_err()).as_str(), __FILE__, __LINE__, false);
    ASSERT_TRUE(built.is_ok());
    auto executable_path = executable(*built);
    ASSERT_TRUE(executable_path.is_some());
    auto status = rstd::process::Command::make((*executable_path).as_os_str()).status();
    ASSERT_TRUE(status.is_ok());
    EXPECT_TRUE(status->success());

    auto commands = rstd::fs::read_to_string(built->compilation_database.as_path()).unwrap();
    auto database = rstd::json::from_str(commands.as_str()).unwrap();
    for (const auto& entry : *database.as_array().unwrap()) {
        auto source      = entry["file"_str].as_str().unwrap();
        auto expected    = source.ends_with("value.c"_str)     ? "-std=c99"_str
                           : source.ends_with("value.cpp"_str) ? "-std=c++20"_str
                           : source.ends_with("raised.c"_str)  ? "-std=c23"_str
                                                               : "-std=c++26"_str;
        auto standards   = usize {};
        auto package_map = false;
        for (const auto& argument : *entry["arguments"_str].as_array().unwrap()) {
            auto text = argument.as_str().unwrap();
            if (text.starts_with("-fmacro-prefix-map="_str) &&
                text.ends_with("=/local/fixed-group-standards/"_str))
                package_map = true;
            if (! text.starts_with("-std="_str)) continue;
            EXPECT_EQ(text, expected);
            ++standards;
        }
        EXPECT_EQ(standards, usize(1));
        if (source.ends_with("value.c"_str) || source.ends_with("value.cpp"_str))
            EXPECT_TRUE(package_map);
    }
    auto warm = lito::build(request);
    ASSERT_TRUE(warm.is_ok());
    EXPECT_EQ(warm->compiled, usize {});
}

TEST_F(BuildCommand, SourceGroupsRejectPhysicalOverlapWithDiscoveredSources) {
    struct Case {
        ref<str> name;
        ref<str> selection;
        ref<str> groups;
        ref<str> source;
        ref<str> second_group;
        bool     upgraded {};
    };
    constexpr Case cases[] = {
        { "entry"_str,
          "source-groups = ['first']\n"_str,
          "[source-groups.first]\nstandard = 'c++20'\nsources = ['src/lib.cppm']\n"_str,
          "lib.cppm"_str,
          ""_str },
        { "companion"_str,
          "when = [{ condition = 'feature.native', source-groups = ['first'] }]\n"_str,
          "[source-groups.first]\nstandard = 'c++20'\nsources = ['src/value.cpp']\n"_str,
          "value.cpp"_str,
          ""_str },
        { "groups"_str,
          "source-groups = ['first']\n"
          "when = [{ condition = 'feature.native', source-groups = ['second'] }]\n"_str,
          "[source-groups.first]\nstandard = 'c++20'\nsources = ['native.cpp']\n"
          "[source-groups.second]\nstandard = 'c++20'\nsources = ['native.cpp']\n"_str,
          "native.cpp"_str,
          "second"_str },
        { "partition"_str,
          "source-groups = ['first']\n"_str,
          "[source-groups.first]\nstandard = 'c++20'\nsources = ['src/value.cppm']\n"_str,
          "value.cppm"_str,
          ""_str,
          true },
    };
    for (const auto& item : cases) {
        SCOPED_TRACE(item.name);
        auto              manifest = rstd::format(R"toml([package]
name = "group-source-overlap"
version = "0.1.0"
{}
[lib]
name = "group-source-overlap"
module = "group.overlap"
archive = "group-overlap"
{}
[features.native]
default = true
{}
)toml",
                                                  item.upgraded ? "standard = 'c++23'"_str : ""_str,
                                                  item.selection,
                                                  item.groups);
        const ProjectFile files[]  = {
            { "lito.toml"_str, manifest.as_str() },
            { "src/lib.cppm"_str, "export module group.overlap; export import :value;\n"_str },
            { "src/value.cppm"_str,
              item.upgraded ? R"cpp(#if __cplusplus != 202002L
#error group scan facts must retain the fixed standard
#endif
export module group.overlap:value;
export int value();
)cpp"_str
                            : "export module group.overlap:value; export int value();\n"_str },
            { "src/value.cpp"_str, "module group.overlap; int value() { return 42; }\n"_str },
            { "native.cpp"_str, "int native_value() { return 0; }\n"_str },
        };
        auto project = materialize(item.name, files);
        ASSERT_TRUE(project.is_ok());
        auto built = lito::build(project_build_request(
            item.name, project->root.as_path(), strings("group-source-overlap"_str)));
        ASSERT_TRUE(built.is_err());
        auto message = error_chain_text(built.unwrap_err());
        if (! message.as_str().contains("physical source"_str) ||
            ! message.as_str().contains(item.source) || ! message.as_str().contains("first"_str) ||
            (! item.second_group.is_empty() && ! message.as_str().contains(item.second_group)))
            rstd::test::fail_current(message.as_str(), __FILE__, __LINE__, false);
        EXPECT_TRUE(message.as_str().contains("physical source"_str));
        EXPECT_TRUE(message.as_str().contains(item.source));
        EXPECT_TRUE(message.as_str().contains("first"_str));
        if (! item.second_group.is_empty())
            EXPECT_TRUE(message.as_str().contains(item.second_group));
    }
}

TEST_F(BuildCommand, SourceGroupOnlyLibraryDoesNotRequireConventionalEntry) {
    const ProjectFile files[] = {
        { "lito.toml"_str, R"toml([package]
name = "group-only-library"
version = "0.1.0"
[lib]
name = "group-only-library"
module = "group.only"
archive = "group-only"
source-groups = ["provided", "runtime"]
[source-groups.provided]
standard = "c++20"
sources = ["vendor/provided.cppm"]
[source-groups.runtime]
standard = "c99"
sources = ["vendor/value.c"]
[[bin]]
name = "group-only-library"
sources = ["main.cpp"]
link-stdlib = false
)toml"_str },
        { "vendor/provided.cppm"_str, R"cpp(module;
extern "C" int runtime_value(void);
export module group.only;
export int answer() { return runtime_value(); }
)cpp"_str },
        { "vendor/value.c"_str, R"c(#if __STDC_VERSION__ != 199901L
#error source group must remain C99 without a C package
#endif
int runtime_value(void) { return 42; }
)c"_str },
        { "main.cpp"_str,
          "import group.only; int main() { return answer() == 42 ? 0 : 1; }\n"_str },
    };
    auto project = materialize("group-only-library"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto built = lito::build(project_build_request(
        "group-only-library"_str, project->root.as_path(), strings("group-only-library"_str)));
    if (built.is_err())
        rstd::test::fail_current(
            error_chain_text(built.unwrap_err()).as_str(), __FILE__, __LINE__, false);
    ASSERT_TRUE(built.is_ok());
    auto executable_path = executable(*built);
    ASSERT_TRUE(executable_path.is_some());
    auto status = rstd::process::Command::make((*executable_path).as_os_str()).status();
    ASSERT_TRUE(status.is_ok());
    EXPECT_TRUE(status->success());
}

TEST_F(BuildCommand, FixedSourceGroupRejectsIncompatibleImportedBmiStandard) {
    const ProjectFile files[] = {
        { "lito.toml"_str, R"toml([package]
name = "fixed-group-bmi"
version = "0.1.0"
standard = "c++23"
[lib]
name = "fixed-group-bmi"
module = "fixed.bmi"
archive = "fixed-bmi"
source-groups = ["consumer"]
[source-groups.consumer]
standard = "c++20"
sources = ["consumer.cpp"]
)toml"_str },
        { "src/lib.cppm"_str, "export module fixed.bmi; export int answer() { return 42; }\n"_str },
        { "consumer.cpp"_str, R"cpp(#if __cplusplus != 202002L
#error fixed group standard must not be upgraded for its import
#endif
import fixed.bmi;
int consumer_value() { return answer(); }
)cpp"_str },
    };
    auto project = materialize("fixed-group-bmi"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto built = lito::build(project_build_request(
        "fixed-group-bmi"_str, project->root.as_path(), strings("fixed-group-bmi"_str)));
    ASSERT_TRUE(built.is_err());
    auto message = error_chain_text(built.unwrap_err());
    if (! message.as_str().contains("C++ language standard"_str) ||
        ! message.as_str().contains("c++20"_str) || ! message.as_str().contains("c++23"_str))
        rstd::test::fail_current(message.as_str(), __FILE__, __LINE__, false);
    EXPECT_TRUE(message.as_str().contains("C++ language standard"_str));
    EXPECT_TRUE(message.as_str().contains("c++20"_str));
    EXPECT_TRUE(message.as_str().contains("c++23"_str));
}

TEST_F(BuildCommand, SourceGroupsDoNotOverrideHigherPriorityModuleOwners) {
    const ProjectFile files[] = {
        { "lito.toml"_str, R"toml([package]
name = "group-owner-priority"
version = "0.1.0"
standard = "c++23"
[[bin]]
name = "group-owner-priority"
sources = ["main.cpp"]
link-stdlib = false
[dependencies]
foo = { path = "foo" }
foo-bar = { path = "foo-bar" }
)toml"_str },
        { "main.cpp"_str, R"cpp(#if __cplusplus != 202302L
#error the selected owner must use the default C++23 context
#endif
import foo.bar.value;
int main() { return answer() == 42 ? 0 : 1; }
)cpp"_str },
        { "foo/lito.toml"_str, R"toml([package]
name = "foo"
version = "0.1.0"
[lib]
name = "foo"
module = "foo"
archive = "foo"
source-groups = ["primary", "aux"]
[source-groups.primary]
standard = "c++20"
sources = ["vendor/root.cppm"]
[source-groups.aux]
standard = "c++20"
sources = ["src/bar/value.cppm"]
)toml"_str },
        { "foo/vendor/root.cppm"_str, "export module foo;\n"_str },
        { "foo/src/bar/value.cppm"_str, R"cpp(module;
#if __cplusplus != 202002L
#error an unselected owner candidate must not be rescanned with a different standard
#endif
export module foo:aux;
export int unused_value() { return 0; }
)cpp"_str },
        { "foo-bar/lito.toml"_str, R"toml([package]
name = "foo-bar"
version = "0.1.0"
[lib]
name = "foo-bar"
module = "foo.bar"
archive = "foo-bar"
)toml"_str },
        { "foo-bar/src/lib.cppm"_str, "export module foo.bar;\n"_str },
        { "foo-bar/src/value.cppm"_str,
          "export module foo.bar.value; export int answer() { return 42; }\n"_str },
    };
    auto project = materialize("group-owner-priority"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto built = lito::build(project_build_request(
        "group-owner-priority"_str, project->root.as_path(), strings("group-owner-priority"_str)));
    if (built.is_err())
        rstd::test::fail_current(
            error_chain_text(built.unwrap_err()).as_str(), __FILE__, __LINE__, false);
    ASSERT_TRUE(built.is_ok());
    auto executable_path = executable(*built);
    ASSERT_TRUE(executable_path.is_some());
    auto status = rstd::process::Command::make((*executable_path).as_os_str()).status();
    ASSERT_TRUE(status.is_ok());
    EXPECT_TRUE(status->success());
}

struct CMakeOverrideEvents {
    usize fetch {};
    usize source_operations {};
    usize query_operations {};
};

struct GeneratedScanOrderEvent {
    lito::BuildEventKind kind { lito::BuildEventKind::Scan };
    String               target;
    String               path;
};

struct GeneratedScanOrderCapture {
    CompileProgressCapture       progress;
    Vec<GeneratedScanOrderEvent> events;
};

void capture_generated_scan_order(void* context, const lito::BuildEvent& event) noexcept {
    auto& capture = *static_cast<GeneratedScanOrderCapture*>(context);
    capture_compile_progress(rstd::addressof(capture.progress), event);
    if (event.kind != lito::BuildEventKind::Scan && event.kind != lito::BuildEventKind::ScanReuse &&
        event.kind != lito::BuildEventKind::BuildToolRun &&
        event.kind != lito::BuildEventKind::BuildToolRunReuse &&
        event.kind != lito::BuildEventKind::Compile &&
        event.kind != lito::BuildEventKind::Archive) {
        return;
    }
    capture.events.push(GeneratedScanOrderEvent {
        .kind   = event.kind,
        .target = String::make(event.target),
        .path   = String::make(event.path.to_string_lossy().as_str()),
    });
}

void capture_cmake_override_events(void* context, const lito::BuildEvent& event) noexcept {
    auto& events = *static_cast<CMakeOverrideEvents*>(context);
    if (event.kind == lito::BuildEventKind::Fetch && ! event.completed) ++events.fetch;
    if (event.kind == lito::BuildEventKind::CMakeConfigure ||
        event.kind == lito::BuildEventKind::CMakeBuild ||
        event.kind == lito::BuildEventKind::CMakeInstall) {
        ++events.source_operations;
    }
    if (event.kind == lito::BuildEventKind::CMakeQuery ||
        event.kind == lito::BuildEventKind::CMakeQueryBuild ||
        event.kind == lito::BuildEventKind::CMakeSnapshot) {
        ++events.query_operations;
    }
}

#if RSTD_OS_UNIX
TEST_F(BuildCommand, GeneratedDepfileParsesCompilerRules) {
    const ProjectFile files[] = {
        { "lito.toml"_str, R"toml([package]
name = "depfile-rules"
version = "0.1.0"
[[bin]]
name = "depfile-rules"
sources = ["main.cpp"]
link-stdlib = false
[build-tools.generator]
path = "tools/generate"
)toml"_str },
        { "main.cpp"_str, "int main() { return 0; }\n"_str },
        { "tools/generate"_str,
          "#!/bin/sh\nset -eu\ncp \"$1\" \"$2\"\n"_str,
          lito::source::SourceFileMode::Executable },
    };
    auto project = materialize("depfile-rules"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto output             = build_root("depfile-rules"_str);
    auto request            = build_request(project->root.as_path(),
                                            output.as_path(),
                                            Vec<String>::make(),
                                            build_profile("release"_str));
    request.sources.network = lito::source::NetworkPolicy::Offline;
    struct Counts {
        rstd::sync::atomic::Atomic<usize> executed {};
        rstd::sync::atomic::Atomic<usize> reused {};
    } counts;
    request.observer = Some(lito::BuildEventSink {
        .context = rstd::addressof(counts),
        .notify =
            [](void* context, const lito::BuildEvent& event) noexcept {
                auto& counts = *static_cast<Counts*>(context);
                if (event.kind == lito::BuildEventKind::BuildToolRun)
                    counts.executed.fetch_add(usize(1));
                if (event.kind == lito::BuildEventKind::BuildToolRunReuse)
                    counts.reused.fetch_add(usize(1));
            },
    });
    auto write       = [&](ref<str> name, ref<str> contents) {
        return rstd::fs::write(project->root.join(PathBuf::from(name).as_path()).as_path(),
                               contents.as_bytes())
            .is_ok();
    };
    const ref<str> paths[] = {
        "plain.h"_str,          "space name.h"_str,    "值.h"_str,
        "cash$.h"_str,          "hash#.h"_str,         R"(back\slash.h)"_str,
        R"(back\ space.h)"_str, R"(back\#hash.h)"_str, R"(double\\slash.h)"_str,
        R"(trailing\\)"_str,    R"("quote".h)"_str,    "colon:name.h"_str,
        "second.h"_str,
    };
    for (auto path : paths) ASSERT_TRUE(write(path, "first\n"_str));
    auto script = [&](ref<str> format) {
        auto text = R"lua(lito.run({tool = lito.tool("generator"), cwd = ".",
  args = {"@INPUT:1@", "@OUTPUT@"}, inputs = {"source.d"}, outputs = {"result.d"},
  depfile = {output = 1, format = ")lua"_Str;
        text.push_str(format);
        text.push_str("\"}})\n"_str);
        return write("build.lua"_str, text.as_str());
    };
    auto check = [&](bool reused) {
        counts.executed.store(usize {});
        counts.reused.store(usize {});
        auto result = lito::build(request);
        if (result.is_err()) {
            rstd::test::fail_current(
                error_chain_text(result.unwrap_err()).as_str(), __FILE__, __LINE__, false);
            return false;
        }
        return (reused ? counts.reused.load() : counts.executed.load()) == usize(1);
    };
    ASSERT_TRUE(script("make"_str));
    ASSERT_TRUE(write("source.d"_str, R"dep(# ignored: not-a-dependency
C:\out\first.o second.o: plain.h\
space\ name.h 值.h cash$$.h hash\#.h back\slash.h back\\\ space.h \
 back\\#hash.h double\\slash.h trailing\\ "quote".h colon\:name.h # absent.h
another.o: second.h

phony\ target.h:
plain.h:
trailing\\:
)dep"_str));
    ASSERT_TRUE(check(false));
    ASSERT_TRUE(check(true));
    for (auto path : paths) {
        ASSERT_TRUE(write(path, "second\n"_str));
        ASSERT_TRUE(check(false));
        ASSERT_TRUE(check(true));
    }
    ASSERT_TRUE(
        write("source.d"_str, "C:/out/file.o: plain.h\\\r\nspace\\ name.h\r\nempty:\r\n"_str));
    ASSERT_TRUE(check(false));
    ASSERT_TRUE(check(true));

    ASSERT_TRUE(write("source.d"_str, "out: plain.h # ignored \\\r\n not-a-dependency\r\n"_str));
    ASSERT_TRUE(check(false));
    ASSERT_TRUE(write("source.d"_str, "empty:\n"_str));
    ASSERT_TRUE(check(false));
    ASSERT_TRUE(write("source.d"_str, "out: plain.h"_str));
    ASSERT_TRUE(check(false));
    ASSERT_TRUE(script("nmake"_str));
    ASSERT_TRUE(write("source.d"_str,
                      R"dep("C:\out dir\file.o": plain.h "space name.h" "hash#.h" "cash$.h" \
 back\slash.h "back\ space.h" "back\#hash.h"
"phony target.h":
)dep"_str));
    ASSERT_TRUE(check(false));
    ASSERT_TRUE(check(true));
    ASSERT_TRUE(write("space name.h"_str, "third\n"_str));
    ASSERT_TRUE(check(false));
    ASSERT_TRUE(check(true));
    ASSERT_TRUE(write("source.d"_str,
                      "\"C:\\out dir\\file.o\": \"space name.h\" \\\r\n \"cash$.h\"\r\n"_str));
    ASSERT_TRUE(check(false));

    struct Invalid {
        ref<str> format;
        ref<str> contents;
        ref<str> message;
    };
    const Invalid invalid[] = {
        { "make"_str, ""_str, "dependency rule"_str },
        { "make"_str, "# comment only\n"_str, "dependency rule"_str },
        { "make"_str, "missing separator\n"_str, "target separator"_str },
        { "make"_str, ": plain.h\n"_str, "no target"_str },
        { "make"_str, "out: plain.h\nbroken\n"_str, "target separator"_str },
        { "make"_str, "out: $(HEADERS)\n"_str, "Make variables"_str },
        { "make"_str, "out: ${HEADERS}\n"_str, "Make variables"_str },
        { "make"_str, "out: plain.h; recipe\n"_str, "compiler dependency rules"_str },
        { "make"_str, "out: plain.h | other.h\n"_str, "compiler dependency rules"_str },
        { "make"_str, "out: plain.h\rspace name.h"_str, "carriage return"_str },
        { "make"_str, "out: plain.h\0hidden.h\n"_str, "NUL"_str },
        { "nmake"_str, "out: \"space name.h\n"_str, "unterminated quote"_str },
        { "nmake"_str, "out: \"space name.h"_str, "unterminated quote"_str },
    };
    for (const auto& item : invalid) {
        ASSERT_TRUE(script(item.format));
        ASSERT_TRUE(write("source.d"_str, item.contents));
        auto result = lito::build(request);
        ASSERT_TRUE(result.is_err());
        auto message = error_chain_text(result.unwrap_err());
        EXPECT_TRUE(message.as_str().contains(item.message));
    }
}

TEST_F(BuildCommand, GeneratedInputDepfileTracksUnchangedDependencyLists) {
    const ProjectFile files[] = {
        { "lito.toml"_str, R"toml([package]
name = "input-depfile"
version = "0.1.0"
[[bin]]
name = "input-depfile"
sources = ["main.cpp"]
link-stdlib = false
[build-tools.generator]
path = "tools/generate"
)toml"_str },
        { "main.cpp"_str, "int main() { return 0; }\n"_str },
        { "source.txt"_str, "include first.txt\n"_str },
        { "first.txt"_str, "include 二 value.txt\n"_str },
        { "二 value.txt"_str, "first\n"_str },
        { "tools/generate"_str,
          R"sh(#!/bin/sh
set -eu
if [ "$1" = scan ]; then
  printf 'result: source.txt first.txt 二\\ value.txt\n' > "$2"
elif [ "$1" = dxc ]; then
  printf 'C:\\shader out.spv: source.txt \\\n first.txt \\\n 二 value.txt\n' > "$2"
else
  cat '二 value.txt' > "$2"
fi
)sh"_str,
          lito::source::SourceFileMode::Executable },
        { "build.lua"_str, R"lua(local tool = lito.tool("generator")
local scanned = lito.run({tool = tool, cwd = ".",
  args = {"scan", "@OUTPUT@"}, inputs = {"source.txt"},
  outputs = {"shader.d"}, depfile = {output = 1}})
local function invalid(depfile, inputs, output_cwd, expected)
  local ok, message = pcall(lito.run, {tool = tool, cwd = ".",
    args = {"compile", "@OUTPUT@"}, inputs = inputs,
    outputs = {"invalid.txt"}, depfile = depfile, output_cwd = output_cwd})
  assert(not ok, "expected rejection: " .. expected)
end
invalid({}, {scanned.outputs[1]}, nil, "exactly one")
invalid({input = 1, output = 1}, {scanned.outputs[1]}, nil, "exactly one")
invalid({input = 0}, {scanned.outputs[1]}, nil, "generated input")
invalid({input = -1}, {scanned.outputs[1]}, nil, "generated input")
invalid({input = 2}, {scanned.outputs[1]}, nil, "generated input")
invalid({input = 1}, {"source.txt"}, nil, "generated input")
invalid({input = 1}, {scanned.outputs[1]}, 1, "output_cwd")
invalid({input = 1, format = "unknown"}, {scanned.outputs[1]}, nil, "format")
lito.run({tool = tool, cwd = ".",
  args = {"compile", "@OUTPUT@"}, inputs = {"source.txt", scanned.outputs[1]},
  outputs = {"shader.txt"}, depfile = {input = 2}})
local dxc = lito.run({tool = tool, cwd = ".",
  args = {"dxc", "@OUTPUT@"}, inputs = {"source.txt"},
  outputs = {"dxc.d"}, depfile = {output = 1, format = "dxc"}})
lito.run({tool = tool, cwd = ".",
  args = {"compile", "@OUTPUT@"}, inputs = {"source.txt", dxc.outputs[1]},
  outputs = {"dxc.txt"}, depfile = {input = 2, format = "dxc"}})
)lua"_str },
    };
    auto project = materialize("input-depfile"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto output             = build_root("input-depfile"_str);
    auto request            = build_request(project->root.as_path(),
                                            output.as_path(),
                                            Vec<String>::make(),
                                            build_profile("release"_str));
    request.sources.network = lito::source::NetworkPolicy::Offline;
    struct Counts {
        rstd::sync::atomic::Atomic<usize> executed {};
        rstd::sync::atomic::Atomic<usize> reused {};
    };
    auto counts      = Counts {};
    request.observer = Some(lito::BuildEventSink {
        .context = rstd::addressof(counts),
        .notify =
            [](void* context, const lito::BuildEvent& event) noexcept {
                auto& counts = *static_cast<Counts*>(context);
                if (event.kind == lito::BuildEventKind::BuildToolRun)
                    counts.executed.fetch_add(usize(1));
                if (event.kind == lito::BuildEventKind::BuildToolRunReuse)
                    counts.reused.fetch_add(usize(1));
            },
    });
    auto check       = [&](lito::BuildEventKind expected) {
        counts.executed.store(usize {});
        counts.reused.store(usize {});
        auto built = lito::build(request);
        if (built.is_err()) {
            rstd::test::fail_current(
                error_chain_text(built.unwrap_err()).as_str(), __FILE__, __LINE__, false);
            return false;
        }
        return (expected == lito::BuildEventKind::BuildToolRun ? counts.executed.load()
                                                               : counts.reused.load()) == usize(4);
    };
    ASSERT_TRUE(check(lito::BuildEventKind::BuildToolRun));
    ASSERT_TRUE(check(lito::BuildEventKind::BuildToolRunReuse));
    auto generated = output.join(PathBuf::from("generated/input-depfile"_str).as_path());
    auto depfile   = generated.join(PathBuf::from("shader.d"_str).as_path());
    auto before    = rstd::fs::read_to_string(depfile.as_path());
    ASSERT_TRUE(before.is_ok());
    auto leaf = project->root.join(PathBuf::from("二 value.txt"_str).as_path());
    ASSERT_TRUE(rstd::fs::write(leaf.as_path(), "second\n"_str.as_bytes()).is_ok());
    ASSERT_TRUE(check(lito::BuildEventKind::BuildToolRun));
    auto after = rstd::fs::read_to_string(depfile.as_path());
    ASSERT_TRUE(after.is_ok());
    EXPECT_EQ(before->as_str(), after->as_str());
    auto artifact = rstd::fs::read_to_string(
        generated.join(PathBuf::from("shader.txt"_str).as_path()).as_path());
    ASSERT_TRUE(artifact.is_ok());
    EXPECT_EQ(artifact->as_str(), "second\n"_str);
    auto dxc_artifact =
        rstd::fs::read_to_string(generated.join(PathBuf::from("dxc.txt"_str).as_path()).as_path());
    ASSERT_TRUE(dxc_artifact.is_ok());
    EXPECT_EQ(dxc_artifact->as_str(), "second\n"_str);
    ASSERT_TRUE(check(lito::BuildEventKind::BuildToolRunReuse));
    ASSERT_TRUE(rstd::fs::remove_file(leaf.as_path()).is_ok());
    auto missing = lito::build(request);
    ASSERT_TRUE(missing.is_err());
    ASSERT_TRUE(rstd::fs::write(leaf.as_path(), "third\n"_str.as_bytes()).is_ok());
    ASSERT_TRUE(check(lito::BuildEventKind::BuildToolRun));

    const ref<str> invalid_depfiles[] = {
        "missing separator\n"_str,
        ": source.txt\n"_str,
        "result: source.txt\0hidden.txt\n"_str,
        "result: \n"_str,
        "result: source.txt\n first.txt\n"_str,
        "result: missing.txt\n"_str,
        "result: /etc/passwd\n"_str,
    };
    auto script_path = project->root.join(PathBuf::from("build.lua"_str).as_path());
    for (auto contents : invalid_depfiles) {
        auto script = "local dep = lito.write({output = 'broken.d', content = [=["_Str;
        script.push_str(contents);
        script.push_str(R"lua(]=]}).output
lito.run({tool = lito.tool("generator"), cwd = ".",
  args = {"compile", "@OUTPUT@"}, inputs = {dep}, outputs = {"broken.txt"},
  depfile = {input = 1, format = "dxc"}})
)lua"_str);
        ASSERT_TRUE(rstd::fs::write(script_path.as_path(), script.as_str().as_bytes()).is_ok());
        auto invalid = lito::build(request);
        EXPECT_TRUE(invalid.is_err());
    }
    auto crlf_script = R"lua(local dep = lito.write({output = "crlf.d",
  content = "C:\\output.spv: source.txt \\\r\n 二 value.txt\r\n"}).output
lito.run({tool = lito.tool("generator"), cwd = ".",
  args = {"compile", "@OUTPUT@"}, inputs = {dep}, outputs = {"crlf.txt"},
  depfile = {input = 1, format = "dxc"}})
)lua"_str;
    ASSERT_TRUE(rstd::fs::write(script_path.as_path(), crlf_script.as_bytes()).is_ok());
    auto crlf = lito::build(request);
    ASSERT_TRUE(crlf.is_ok());
}

TEST_F(BuildCommand, DirectoryActionsTrackNestedResourcesAndEmptyDirectories) {
    const ProjectFile files[] = {
        { "lito.toml"_str, R"toml([package]
name = "tree-tool"
version = "0.1.0"
[[bin]]
name = "tree-tool"
sources = ["main.cpp"]
link-stdlib = false
resources = [{ name = "site", root = "generated", path = "assets/site" }]
[build-tools.generator]
path = "tools/generate"
)toml"_str },
        { "build.lua"_str, R"lua(lito.run({tool = lito.tool("generator"), cwd = ".",
  args = {"@INPUT:1@", "@OUTPUT:1@"}, inputs = {"content"},
  outputs = {{path = "assets/site", directory = true}}})
)lua"_str },
        { "main.cpp"_str, "int main() { return 0; }\n"_str },
        { "content/nested/data"_str, "first\n"_str },
        { "tools/generate"_str,
          R"sh(#!/bin/sh
set -eu
mkdir -p "$2/nested" "$2/empty"
while IFS= read -r line; do printf '%s\n' "$line"; done < "$1/nested/data" > "$2/nested/data"
printf 'root\n' > "$2/z"
)sh"_str,
          lito::source::SourceFileMode::Executable },
    };
    auto project            = materialize("tree-tool"_str, files).unwrap();
    auto output             = build_root("tree-tool"_str);
    auto request            = build_request(project.root.as_path(),
                                            output.as_path(),
                                            Vec<String>::make(),
                                            build_profile("release"_str));
    request.sources.network = lito::source::NetworkPolicy::Offline;
    auto capture            = GeneratedScanOrderCapture {};
    request.observer        = Some(lito::BuildEventSink {
        .context = rstd::addressof(capture),
        .notify  = capture_generated_scan_order,
    });
    auto build              = [&](lito::BuildEventKind expected) {
        capture.events.clear();
        auto built = lito::build(request).unwrap();
        EXPECT_TRUE(capture.events.iter().any([&](auto event) {
            return event->kind == expected;
        }));
        return rstd::move(built.runtime_resources[usize {}]);
    };
    auto first = build(lito::BuildEventKind::BuildToolRun);
    ASSERT_EQ(first.files.len(), usize(2));
    EXPECT_EQ(first.files[usize {}].as_path(), ref<rstd::path::Path>("nested/data"_str));
    auto warm = build(lito::BuildEventKind::BuildToolRunReuse);
    EXPECT_EQ(first.identity, warm.identity);
    auto empty_dir = first.root.join("empty"_str);
    rstd::fs::remove_dir(empty_dir.as_path()).unwrap();
    auto restored = build(lito::BuildEventKind::BuildToolRun);
    EXPECT_TRUE(rstd::fs::metadata(empty_dir.as_path()).unwrap().is_dir());
    EXPECT_EQ(first.identity, restored.identity);
    auto input = project.root.join("content/nested/data"_str);
    rstd::fs::write(input.as_path(), "changed\n"_bytes).unwrap();
    auto changed = build(lito::BuildEventKind::BuildToolRun);
    EXPECT_NE(first.identity, changed.identity);
}

TEST_F(BuildCommand, PathToolActionsInvalidateOnInputsOutputsAndExecutableContent) {
    const ProjectFile files[] = {
        { "lito.toml"_str, R"toml([package]
name = "path-tool-action"
version = "0.1.0"
[[bin]]
name = "path-tool-action"
sources = ["main.cpp"]
link-stdlib = false
[build-tools.generator]
path = "tools/generate"
)toml"_str },
        { "build.lua"_str,
          R"lua(local target = lito.target({kind = "bin", name = "path-tool-action"})
lito.run({tool = lito.tool("generator"), cwd = ".",
  args = {"@INPUT:1@", "@OUTPUT:1@"},
  inputs = {"value.txt"}, outputs = {"include/value.h"}})
lito.target_add_generated_include(target, "include")
)lua"_str },
        { "main.cpp"_str, "#include \"value.h\"\nint main() { return value; }\n"_str },
        { "value.txt"_str, "constexpr int value = 0;\n"_str },
        { "tools/generate"_str,
          "#!/bin/sh\nwhile IFS= read -r line; do printf '%s\\n' \"$line\"; done < \"$1\" > \"$2\"\n"_str,
          lito::source::SourceFileMode::Executable },
    };
    auto project = materialize("path-tool-action"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto output             = build_root("path-tool-action"_str);
    auto request            = build_request(project->root.as_path(),
                                            output.as_path(),
                                            Vec<String>::make(),
                                            build_profile("release"_str));
    request.sources.network = lito::source::NetworkPolicy::Offline;
    auto capture            = GeneratedScanOrderCapture {};
    request.observer        = Some(lito::BuildEventSink {
        .context = rstd::addressof(capture),
        .notify  = capture_generated_scan_order,
    });
    auto check              = [&](lito::BuildEventKind expected) {
        capture.events.clear();
        auto built = lito::build(request);
        if (built.is_err()) {
            rstd::test::fail_current(
                error_chain_text(built.unwrap_err()).as_str(), __FILE__, __LINE__, false);
            return false;
        }
        for (const auto& event : capture.events) {
            if (event.kind == expected) return true;
        }
        return false;
    };
    ASSERT_TRUE(check(lito::BuildEventKind::BuildToolRun));
    ASSERT_TRUE(check(lito::BuildEventKind::BuildToolRunReuse));
    auto input = project->root.join(PathBuf::from("value.txt"_str).as_path());
    ASSERT_TRUE(
        rstd::fs::write(input.as_path(), "constexpr int value = 1;\n"_str.as_bytes()).is_ok());
    ASSERT_TRUE(check(lito::BuildEventKind::BuildToolRun));
    auto generated =
        output.join(PathBuf::from("generated/path-tool-action/include/value.h"_str).as_path());
    ASSERT_TRUE(rstd::fs::remove_file(generated.as_path()).is_ok());
    ASSERT_TRUE(check(lito::BuildEventKind::BuildToolRun));
    auto tool = project->root.join(PathBuf::from("tools/generate"_str).as_path());
    ASSERT_TRUE(
        rstd::fs::write(tool.as_path(),
                        "#!/bin/sh\nprintf 'constexpr int value = 2;\\n' > \"$2\"\n"_str.as_bytes())
            .is_ok());
    ASSERT_TRUE(check(lito::BuildEventKind::BuildToolRun));
    auto text = rstd::fs::read_to_string(generated.as_path());
    ASSERT_TRUE(text.is_ok());
    EXPECT_TRUE(text->as_str().contains("value = 2"_str));
}
#endif

auto build_command_tree() -> lito::source::SourceTreeResult<lito::source::SourceTree> {
    const ProjectFile files[] = {
        { "lito.toml"_str, R"build([workspace]
name = "build-command"
members = ["test-lib", "test-app"]

[workspace.package]
version = "0.1.0"

[profile]
exceptions = false
rtti = false
)build"_str },
        { "test-lib/lito.toml"_str, R"build([package]
name = "fixture-test-lib"
version = { workspace = true }

[lib]
name = "fixture-test-lib"
module = "fixture.test.lib"
archive = "fixture_test_lib"
sources = ["src/lib.cppm"]
)build"_str },
        { "test-lib/src/lib.cppm"_str, R"build(export module fixture.test.lib;

export namespace fixture::test
{

constexpr auto answer() noexcept -> int {
    return 42;
}

} // namespace fixture::test
)build"_str },
        { "test-app/lito.toml"_str, R"build([package]
name = "fixture-test-app"
version = { workspace = true }

[[bin]]
link-stdlib = false
name = "fixture-test-app"
sources = ["src/main.cpp"]
)build"_str },
        { "test-app/src/main.cpp"_str, R"build(int main() {
    return 0;
}
)build"_str },
    };
    return source_tree(files);
}

auto BuildCommand::verify_standard_library_module(lito::config::StandardLibrary family,
                                                  ref<str>                      name,
                                                  ref<str> logical_name) -> void {
    auto              source  = rstd::format(R"cpp(import {};

int main() {{
    std::vector<int> values {{ 1, 2, 3 }};
    return values.size() == 3 ? 0 : 1;
}}
)cpp",
                                             logical_name);
    const ProjectFile files[] = {
        { "lito.toml"_str, R"toml([package]
name = "fixture-standard-library-module"
version = "0.1.0"
standard = "c++23"

[[bin]]
name = "fixture-standard-library-module"
sources = ["src/main.cpp"]
)toml"_str },
        { "src/main.cpp"_str, source.as_str() },
    };
    auto project = materialize(name, files);
    ASSERT_TRUE(project.is_ok());
    auto request = project_build_request(
        name, project->root.as_path(), strings("fixture-standard-library-module"_str));
    request.configuration.standard_library = lito::config::standard_library_selection(family);
    auto result                            = lito::build(request);
    if (result.is_err()) {
        auto message = error_chain_text(result.unwrap_err());
        if (message.as_str().contains("has no module manifest"_str)) {
            GTEST_SKIP() << message.as_str();
        }
        rstd::test::fail_current(message.as_str(), __FILE__, __LINE__, true);
        return;
    }
    ASSERT_EQ(result->product.artifacts.len(), usize(1));
    auto commands = rstd::fs::read_to_string(result->compilation_database.as_path()).unwrap();
    auto database = rstd::json::from_str(commands.as_str()).unwrap();
    auto modules  = usize {};
    for (const auto& entry : *database.as_array().unwrap()) {
        if (entry["file"_str].as_str().unwrap().ends_with("main.cpp"_str)) continue;
        ++modules;
        const auto& arguments = *entry["arguments"_str].as_array().unwrap();
        ASSERT_TRUE(arguments.len() >= usize(2));
        EXPECT_EQ(arguments[arguments.len() - usize(2)].as_str().unwrap(), "-o"_str);
        auto output = entry["output"_str].as_str().unwrap();
        EXPECT_EQ(output, arguments[arguments.len() - usize(1)].as_str().unwrap());
        for (const auto& argument : arguments) {
            EXPECT_FALSE(argument.as_str().unwrap().starts_with("-fmacro-prefix-map="_str));
            if (argument.as_str().unwrap() == "--precompile-reduced-bmi"_str)
                EXPECT_TRUE(output.ends_with(".pcm.lito-building"_str));
        }
    }
    EXPECT_EQ(modules, logical_name == "std.compat"_str ? usize(2) : usize(1));
    auto status = rstd::process::Command::make(
                      result->product.artifacts[usize {}].primary.path.as_path().as_os_str())
                      .status();
    ASSERT_TRUE(status.is_ok());
    EXPECT_TRUE(status->success());
    auto repeated = lito::build(request);
    ASSERT_TRUE(repeated.is_ok());
    EXPECT_EQ(repeated->compiled, usize {});
    EXPECT_TRUE(repeated->reused >= usize(2));
}

TEST_F(BuildCommand, BuildsImportStdWithLibcxx) {
    verify_standard_library_module(lito::config::StandardLibrary::Libcxx,
                                   "standard-library-module-libcxx"_str);
}

TEST_F(BuildCommand, BuildsImportStdWithLibstdcxx) {
    verify_standard_library_module(lito::config::StandardLibrary::Libstdcxx,
                                   "standard-library-module-libstdcxx"_str);
}

TEST_F(BuildCommand, BuildsImportStdCompatClosureWithLibstdcxx) {
    verify_standard_library_module(lito::config::StandardLibrary::Libstdcxx,
                                   "standard-library-module-compat-libstdcxx"_str,
                                   "std.compat"_str);
}

TEST_F(BuildCommand, RejectsImportStdBeforeCxx23) {
    constexpr ProjectFile files[] = {
        { "lito.toml"_str, R"toml([package]
name = "fixture-standard-library-module-cxx20"
version = "0.1.0"

[[bin]]
name = "fixture-standard-library-module-cxx20"
sources = ["src/main.cpp"]
)toml"_str },
        { "src/main.cpp"_str, "import std;\nint main() { return 0; }\n"_str },
    };
    auto project = materialize("standard-library-module-cxx20"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto request = project_build_request("standard-library-module-cxx20"_str,
                                         project->root.as_path(),
                                         strings("fixture-standard-library-module-cxx20"_str));
    auto result  = lito::build(request);
    ASSERT_TRUE(result.is_err());
    auto error = rstd::move(result).unwrap_err();
    ASSERT_TRUE(error.is_StandardLibrary());
    auto message = error_chain_text(error);
    EXPECT_TRUE(message.as_str().contains("imports standard library module 'std'"_str));
    EXPECT_TRUE(message.as_str().contains("C++23 or later"_str));
}

TEST_F(BuildCommand, BuildSelectsProductionArtifacts) {
    auto tree = build_command_tree();
    ASSERT_TRUE(tree.is_ok());
    auto project = materialize("build"_str, *tree);
    ASSERT_TRUE(project.is_ok());
    auto root    = project->root.clone();
    auto output  = build_root("build"_str);
    auto request = build_request(
        root.as_path(), output.as_path(), strings("fixture-test-lib"_str, "fixture-test-app"_str));
    auto summary = lito::build(request);
    ASSERT_TRUE(summary.is_ok());
    EXPECT_EQ(artifact_count(*summary, lito::cpp::ArtifactKind::StaticLibrary), usize(1));
    EXPECT_EQ(artifact_count(*summary, lito::cpp::ArtifactKind::Executable), usize(1));
    EXPECT_EQ(artifact_count(*summary, lito::cpp::ArtifactKind::TestExecutable), usize {});
    EXPECT_TRUE(summary->documentation_units.is_empty());
}

TEST_F(BuildCommand, CacheChecksPreserveOutputIntegrityAndReuse) {
    const ProjectFile files[] = {
        { "lito.toml"_str, R"toml([package]
name = "cache-output-check"
version = "0.1.0"
[[bin]]
name = "cache-output-check"
link-stdlib = false
sources = ["value.cppm", "main.cpp"]
)toml"_str },
        { "value.cppm"_str, "export module value; export int answer() { return 42; }\n"_str },
        { "main.cpp"_str, "import value;\nint main() { return answer() == 42 ? 0 : 1; }\n"_str },
    };
    auto project = materialize("cache-output-check"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto output = build_root("cache-output-check"_str);
    auto request =
        build_request(project->root.as_path(), output.as_path(), strings("cache-output-check"_str));
    auto cold = lito::build(request);
    ASSERT_TRUE(cold.is_ok());
    auto warm = lito::build(request);
    ASSERT_TRUE(warm.is_ok());
    EXPECT_EQ(warm->compiled, usize {});
    EXPECT_EQ(warm->compile_execution.cache_check.hits, warm->reused);
    EXPECT_EQ(warm->compile_execution.cache_check.evaluations, warm->reused);
    EXPECT_TRUE(warm->stage_timing.attributed() <=
                warm->stage_timing.timing(lito::BuildStage::Total).total);
    auto paths = Vec<PathBuf>::make();
    auto walk  = rstd::fs::WalkDir::make(output.as_path()).min_depth(usize(1)).into_iter();
    for (auto item : walk) {
        ASSERT_TRUE(item.is_ok());
        auto entry = item.unwrap();
        if (entry.file_type().is_file()) paths.push(rstd::move(entry).into_path());
    }
    constexpr ref<str> suffixes[] = { ".o"_str, ".pcm"_str };
    for (auto suffix : suffixes) {
        auto found = false;
        for (const auto& path : paths) {
            auto name = path.as_path().to_str();
            if (name.is_none() || ! name->ends_with(suffix)) continue;
            auto bytes = rstd::fs::read(path.as_path());
            ASSERT_TRUE(bytes.is_ok());
            ASSERT_FALSE(bytes->is_empty());
            (*bytes)[usize {}] = (*bytes)[usize {}] ^ u8(1);
            ASSERT_TRUE(rstd::fs::write(path.as_path(), bytes->as_slice()).is_ok());
            auto repaired = lito::build(request);
            ASSERT_TRUE(repaired.is_ok());
            EXPECT_TRUE(repaired->compiled > usize {});
            EXPECT_TRUE(repaired->compile_execution.cache_check.misses > usize {});
            auto reused = lito::build(request);
            ASSERT_TRUE(reused.is_ok());
            EXPECT_EQ(reused->compiled, usize {});
            ASSERT_TRUE(rstd::fs::remove_file(path.as_path()).is_ok());
            auto missing = lito::build(request);
            ASSERT_TRUE(missing.is_ok());
            EXPECT_TRUE(missing->compiled > usize {});
            found = true;
            break;
        }
        EXPECT_TRUE(found);
    }
    auto layout =
        lito::BuildLayout::resolve(project->root.as_path(), output.as_path(), "debug"_str);
    auto target = lito::package::PackageTargetId {
        .package = "cache-output-check"_Str,
        .kind    = lito::package::PackageTargetKind::Binary,
        .name    = "cache-output-check"_Str,
    };
    auto receipt = layout.cache_unit(target, "main.cpp"_str);
    ASSERT_TRUE(receipt.is_ok());
    auto stale      = layout.cache_unit(target, "stale/deep/old.cpp"_str).unwrap();
    auto stale_root = stale.as_path().parent().unwrap().parent().unwrap();
    rstd::fs::create_dir_all(stale.as_path().parent().unwrap()).unwrap();
    rstd::fs::write(stale.as_path(), "{}"_bytes).unwrap();
    auto receipt_exists = rstd::fs::exists(receipt->as_path());
    ASSERT_TRUE(receipt_exists.is_ok() && *receipt_exists);
    ASSERT_TRUE(rstd::fs::write(receipt->as_path(), "{invalid"_str.as_bytes()).is_ok());
    auto repaired_receipt = lito::build(request);
    ASSERT_TRUE(repaired_receipt.is_ok());
    EXPECT_EQ(repaired_receipt->compiled, usize(1));
    EXPECT_FALSE(rstd::fs::exists(stale_root).unwrap());
    EXPECT_TRUE(rstd::fs::exists(receipt->as_path()).unwrap());
    auto after_receipt = lito::build(request);
    ASSERT_TRUE(after_receipt.is_ok());
    EXPECT_EQ(after_receipt->compiled, usize {});
}

TEST_F(BuildCommand, InstallLinkVariantReusesObjectsAndHasAnIndependentReceipt) {
#if RSTD_OS_WINDOWS
    GTEST_SKIP() << "ELF runpath link variants are not available for PE/COFF targets";
#endif
    constexpr ProjectFile files[] = {
        { "lito.toml"_str, R"toml([package]
name = "fixture-install-link"
version = "1.0.0"

[[bin]]
name = "fixture-install-link"
link-stdlib = false
sources = ["main.cpp"]

[usage]
linker-options = ["-Wl,-rpath,/tmp/lito-build-only"]
)toml"_str },
        { "main.cpp"_str, "int main() { return 0; }\n"_str },
    };
    auto project = materialize("install-link-variant"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto output = build_root("install-link-variant"_str);
    auto target = lito::package::PackageTargetId {
        .package = "fixture-install-link"_Str,
        .kind    = lito::package::PackageTargetKind::Binary,
        .name    = "fixture-install-link"_Str,
    };

    auto normal_request = build_request(
        project->root.as_path(), output.as_path(), strings("fixture-install-link"_str));
    normal_request.exact_targets.push(target.clone());
    auto normal = lito::build(rstd::move(normal_request));
    ASSERT_TRUE(normal.is_ok());
    ASSERT_EQ(normal->product.artifacts.len(), usize(1));
    ASSERT_EQ(normal->selected_targets.len(), usize(1));
    EXPECT_TRUE(normal->product.artifacts[usize {}].install_link.is_none());
    auto selected_target = normal->selected_targets[usize {}].clone();

    auto origin = lito::artifact::make_origin_relative_runtime_path(PathBuf::from("."_str));
    ASSERT_TRUE(origin.is_ok());
    auto paths = Vec<lito::artifact::OriginRelativeRuntimePath>::make();
    paths.push(rstd::move(origin).unwrap());
    auto runpath = lito::artifact::make_elf_runpath(rstd::move(paths));
    ASSERT_TRUE(runpath.is_ok());
    auto install_request = build_request(
        project->root.as_path(), output.as_path(), strings("fixture-install-link"_str));
    install_request.exact_targets.push(selected_target.clone());
    install_request.artifact_link_variants.push(lito::RequestedArtifactLinkVariant {
        .target = rstd::move(selected_target),
        .policy =
            lito::InstallArtifactLinkPolicy {
                .runtime_search = rstd::move(runpath).unwrap(),
                .identity       = "fixture-install-link-v1"_Str,
            },
    });
    auto installed = lito::build(rstd::move(install_request));
    ASSERT_TRUE(installed.is_ok());
    ASSERT_EQ(installed->product.artifacts.len(), usize(1));
    ASSERT_TRUE(installed->product.artifacts[usize {}].install_link.is_some());
    EXPECT_EQ(installed->product.artifacts[usize {}].install_link->identity.as_str(),
              "fixture-install-link-v1"_str);
    EXPECT_NE(installed->product.artifacts[usize {}].primary.path.as_path(),
              normal->product.artifacts[usize {}].primary.path.as_path());
    EXPECT_EQ(installed->compiled, usize {});
    EXPECT_TRUE(installed->reused > usize {});
}

TEST_F(BuildCommand, CArchiveFeedsCppExecutableWithoutEnteringModuleResolution) {
    const ProjectFile files[] = {
        { "lito.toml"_str, R"toml([workspace]
name = "c-cpp-build"
members = ["c-lib", "app"]

[workspace.package]
version = "0.1.0"
)toml"_str },
        { "c-lib/lito.toml"_str, R"toml([package]
name = "fixture-c-lib"
version.workspace = true
standard = "c17"

[lib]
name = "fixture-c-lib"
archive = "fixture_c_lib"
sources = ["src/value.c"]

[usage]
options = ["-fno-builtin"]
)toml"_str },
        { "c-lib/src/value.c"_str, R"c(#ifndef LITO_C_GLOBAL
#error LITO_C_GLOBAL must be provided by the C option domain
#endif
#ifdef LITO_CPP_GLOBAL
#error C++ options must not enter C compilation
#endif

int fixture_c_value(void) { return 42; }
)c"_str },
        { "app/lito.toml"_str, R"toml([package]
name = "fixture-cpp-consumer"
version.workspace = true

[[bin]]
name = "fixture-cpp-consumer"
link-stdlib = false
sources = ["src/main.cpp"]

[dependencies.fixture-c-lib]
path = "../c-lib"
)toml"_str },
        { "app/src/main.cpp"_str, R"cpp(#ifndef LITO_CPP_GLOBAL
#error LITO_CPP_GLOBAL must be provided by the C++ option domain
#endif
#ifdef LITO_C_GLOBAL
#error C options must not enter C++ compilation
#endif

extern "C" int fixture_c_value(void);

int main() {
    return fixture_c_value() == 42 ? 0 : 1;
}
)cpp"_str },
    };
    auto project = materialize("c-cpp-build"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto request = project_build_request(
        "c-cpp-build"_str, project->root.as_path(), strings("fixture-cpp-consumer"_str));
    request.configuration.global_options.cpp.push(lito::config::BuildOptionInput {
        .arguments =
            strings("-Xpreprocessor"_str, "-DLITO_CPP_GLOBAL=1"_str, "-ffunction-sections"_str),
        .source = "CXXFLAGS"_Str,
    });
    request.configuration.global_options.c.push(lito::config::BuildOptionInput {
        .arguments = strings("-Wp,-DLITO_C_GLOBAL=1"_str, "-fdata-sections"_str),
        .source    = "CFLAGS"_Str,
    });
    request.configuration.global_options.linker.push(lito::config::BuildOptionInput {
        .arguments = strings("-Wl,--as-needed"_str),
        .source    = "LDFLAGS"_Str,
    });
    auto result = lito::build(request);
    if (result.is_err()) {
        auto message = error_chain_text(result.unwrap_err());
        rstd::test::fail_current(message.as_str(), __FILE__, __LINE__, true);
        return;
    }
    EXPECT_EQ(artifact_count(*result, lito::cpp::ArtifactKind::StaticLibrary), usize(1));
    EXPECT_EQ(artifact_count(*result, lito::cpp::ArtifactKind::Executable), usize(1));

    auto commands = rstd::fs::read_to_string(result->compilation_database.as_path()).unwrap();
    auto database = rstd::json::from_str(commands.as_str()).unwrap();
    EXPECT_EQ(database.as_array().unwrap()->len(), usize(2));
    for (const auto& entry : *database.as_array().unwrap()) {
        auto c_source      = entry["file"_str].as_str().unwrap().ends_with("value.c"_str);
        auto c_flag        = false;
        auto cpp_flag      = false;
        auto library_maps  = usize {};
        auto consumer_maps = usize {};
        for (const auto& argument : *entry["arguments"_str].as_array().unwrap()) {
            if (argument.as_str().unwrap() == "-DLITO_C_GLOBAL=1"_str) c_flag = true;
            if (argument.as_str().unwrap() == "-DLITO_CPP_GLOBAL=1"_str) cpp_flag = true;
            auto flag = argument.as_str().unwrap();
            if (! flag.starts_with("-fmacro-prefix-map="_str)) continue;
            if (flag.ends_with("=/local/fixture-c-lib/"_str)) ++library_maps;
            if (flag.ends_with("=/local/fixture-cpp-consumer/"_str)) ++consumer_maps;
        }
        EXPECT_EQ(c_flag, c_source);
        EXPECT_EQ(cpp_flag, ! c_source);
        EXPECT_EQ(library_maps, usize(1));
        EXPECT_EQ(consumer_maps, c_source ? usize {} : usize(1));
    }

    auto& options                      = request.configuration.global_options;
    options.linker[usize {}].arguments = strings("-Wl,--no-as-needed"_str);
    auto relinked                      = lito::build(request);
    ASSERT_TRUE(relinked.is_ok());
    EXPECT_EQ(relinked->compiled, usize {});
    EXPECT_EQ(relinked->reused, usize(2));
    options.c[usize {}].arguments.push("-fno-data-sections"_Str);
    auto recompiled = lito::build(request);
    ASSERT_TRUE(recompiled.is_ok());
    EXPECT_EQ(recompiled->compiled, usize(1));
    EXPECT_EQ(recompiled->reused, usize(1));

    auto conflicting = project_build_request(
        "c-cpp-target-conflict"_str, project->root.as_path(), strings("fixture-cpp-consumer"_str));
    conflicting.configuration.global_options.c.push(lito::config::BuildOptionInput {
        .arguments = strings("--target=wasm32-unknown-unknown"_str),
        .source    = "CFLAGS"_Str,
    });
    auto rejected = lito::build(conflicting);
    ASSERT_TRUE(rejected.is_err());
    auto message = error_chain_text(rejected.unwrap_err());
    EXPECT_TRUE(message.as_str().contains("CFLAGS"_str));
    EXPECT_TRUE(message.as_str().contains("C++-owned effective target"_str));
}

TEST_F(BuildCommand, DependencyPackageBuildScriptGeneratesSourceBeforeDiscovery) {
    constexpr ProjectFile files[] = {
        { "lito.toml"_str, R"toml([workspace]
name = "generated-source-workspace"
members = ["app"]

[workspace.package]
version = "0.1.0"

[workspace.dependencies.fixture-generated-lib]
path = "generated"
)toml"_str },
        { "generated/lito.toml"_str, R"toml([package]
name = "fixture-generated-lib"
version = "0.1.0"

[lib]
name = "fixture-generated-lib"
module = "fixture.generated"
archive = "fixture_generated"
sources = ["src/lib.cppm"]
source-groups = ["generated"]

[source-groups.generated]
root = "generated"
sources = ["src/generated.cpp"]
)toml"_str },
        { "generated/build.lua"_str, R"lua(lito.configure_file({
  input = "src/generated.cpp.in",
  output = "src/generated.cpp",
  values = {}
})
)lua"_str },
        { "generated/src/lib.cppm"_str, R"cpp(export module fixture.generated;

export auto generated_answer() noexcept -> int;
)cpp"_str },
        { "generated/src/generated.cpp.in"_str, R"cpp(module fixture.generated;

auto generated_answer() noexcept -> int {
    return 42;
}
)cpp"_str },
        { "app/lito.toml"_str, R"toml([package]
name = "fixture-generated-app"
version = { workspace = true }

[[bin]]
link-stdlib = false
name = "fixture-generated-app"
sources = ["src/main.cpp"]

[dependencies.fixture-generated-lib]
workspace = true
)toml"_str },
        { "app/src/main.cpp"_str, R"cpp(import fixture.generated;

auto main() -> int {
    return generated_answer() == 42 ? 0 : 1;
}
)cpp"_str },
    };
    auto project = materialize("package-build-script-generated-source"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto output  = build_root("package-build-script-generated-source"_str);
    auto request = build_request(
        project->root.as_path(), output.as_path(), strings("fixture-generated-app"_str));
    auto summary = lito::build(request);
    if (summary.is_err()) {
        auto message = error_chain_text(summary.unwrap_err());
        rstd::test::fail_current(message.as_str(), __FILE__, __LINE__, true);
        return;
    }
    EXPECT_TRUE(summary->script.executed);
    ASSERT_EQ(summary->script.executions.len(), usize(1));
    EXPECT_EQ(summary->script.executions[usize {}].owner.as_str(),
              "package-fixture-generated-lib"_str);
    auto generated = output.join(
        PathBuf::from("generated/fixture-generated-lib/src/generated.cpp"_str).as_path());
    EXPECT_TRUE(rstd::fs::exists(generated.as_path()).unwrap_or(false));
    EXPECT_EQ(summary->compiled, usize(3));
}

TEST_F(BuildCommand, BuildScriptRunsDependencyHostToolTarget) {
    constexpr ProjectFile files[] = {
        { "lito.toml"_str, R"toml([workspace]
name = "package-host-tool-workspace"
members = ["app", "tool"]

[workspace.package]
version = "0.1.0"

[workspace.dependencies.fixture-host-tool]
path = "tool"
)toml"_str },
        { "tool/lito.toml"_str, R"toml([package]
name = "fixture-host-tool"
version = { workspace = true }

[[bin]]
name = "fixture-generate-header"
host-tool = true
link-stdlib = false
sources = ["src/main.cpp"]
)toml"_str },
        { "tool/src/main.cpp"_str, R"cpp(#include <stdio.h>

auto main(int argc, char** argv) -> int {
    if (argc != 2) return 2;
    auto* output = fopen(argv[1], "wb");
    if (output == nullptr) return 3;
    auto result = fputs("module fixture.host.generated;\n"
                        "auto generated_value() noexcept -> int { return 42; }\n",
                        output);
    return fclose(output) == 0 && result >= 0 ? 0 : 4;
}
)cpp"_str },
        { "app/lito.toml"_str, R"toml([package]
name = "fixture-host-tool-app"
version = { workspace = true }

[[bin]]
name = "fixture-host-tool-app"
link-stdlib = false
sources = ["src/lib.cppm", "src/main.cpp"]

[dependencies.fixture-host-tool]
workspace = true
usage = "tool"
)toml"_str },
        { "app/build.lua"_str, R"lua(local target = lito.target({
  kind = "bin",
  name = "fixture-host-tool-app",
})
local tool = lito.host_tool(target, "fixture-host-tool", "fixture-generate-header")
local generated = lito.run({
  tool = tool,
  cwd = ".",
  args = { "@OUTPUT:1@" },
  inputs = { "src/main.cpp" },
  outputs = { "src/generated.cpp" },
})
lito.target_add_generated_source(target, generated.outputs[1])
)lua"_str },
        { "app/src/lib.cppm"_str, R"cpp(export module fixture.host.generated;

export auto generated_value() noexcept -> int;
)cpp"_str },
        { "app/src/main.cpp"_str, R"cpp(import fixture.host.generated;

auto main() -> int {
    return generated_value() == 42 ? 0 : 1;
}
)cpp"_str },
    };
    auto project = materialize("package-host-tool"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto output  = build_root("package-host-tool"_str);
    auto request = build_request(
        project->root.as_path(), output.as_path(), strings("fixture-host-tool-app"_str));
    auto capture     = GeneratedScanOrderCapture {};
    request.observer = Some(lito::BuildEventSink {
        .context = rstd::addressof(capture),
        .notify  = capture_generated_scan_order,
    });
    auto first       = lito::build(request);
    if (first.is_err()) {
        auto message = error_chain_text(first.unwrap_err());
        rstd::test::fail_current(message.as_str(), __FILE__, __LINE__, true);
        return;
    }
    EXPECT_TRUE(first->script.executed);
    EXPECT_EQ(first->compiled, usize(4));
    EXPECT_FALSE(capture.progress.missing);
    ASSERT_EQ(capture.progress.values.len(), usize(4));
    EXPECT_EQ(capture.progress.values[usize {}].current, usize(1));
    EXPECT_EQ(capture.progress.values[usize {}].total, usize(1));
    for (auto index = usize(1); index < capture.progress.values.len(); ++index) {
        EXPECT_EQ(capture.progress.values[index].current, index + usize(1));
    }
    EXPECT_EQ(capture.progress.values[usize(3)].current, usize(4));
    EXPECT_EQ(capture.progress.values[usize(3)].total, usize(4));
    auto app_scan       = Option<usize> {};
    auto build_tool_run = Option<usize> {};
    auto generated_scan = Option<usize> {};
    for (usize index {}; index < capture.events.len(); ++index) {
        const auto& event = capture.events[index];
        if ((event.kind == lito::BuildEventKind::Scan ||
             event.kind == lito::BuildEventKind::ScanReuse) &&
            event.target.as_str().contains("fixture-host-tool-app"_str) &&
            event.path.as_str().ends_with("main.cpp"_str)) {
            app_scan = Some(index);
        }
        if (event.kind == lito::BuildEventKind::BuildToolRun ||
            event.kind == lito::BuildEventKind::BuildToolRunReuse) {
            build_tool_run = Some(index);
        }
        if ((event.kind == lito::BuildEventKind::Scan ||
             event.kind == lito::BuildEventKind::ScanReuse) &&
            event.path.as_str().ends_with("generated.cpp"_str)) {
            generated_scan = Some(index);
        }
    }
    ASSERT_TRUE(app_scan.is_some());
    ASSERT_TRUE(build_tool_run.is_some());
    ASSERT_TRUE(generated_scan.is_some());
    EXPECT_TRUE(*build_tool_run < *app_scan);
    EXPECT_TRUE(*build_tool_run < *generated_scan);
    auto scans_after_build_tool = usize {};
    for (usize index = *build_tool_run + usize(1); index < capture.events.len(); ++index) {
        if (capture.events[index].kind == lito::BuildEventKind::Scan ||
            capture.events[index].kind == lito::BuildEventKind::ScanReuse) {
            ++scans_after_build_tool;
        }
    }
    EXPECT_EQ(scans_after_build_tool, usize(3));
    ASSERT_EQ(first->product.artifacts.len(), usize(1));
    EXPECT_EQ(first->product.artifacts[usize {}].target.package.as_str(),
              "fixture-host-tool-app"_str);
    auto generated = output.join(
        PathBuf::from("generated/fixture-host-tool-app/src/generated.cpp"_str).as_path());
    EXPECT_TRUE(rstd::fs::exists(generated.as_path()).unwrap_or(false));
    auto commands = rstd::fs::read_to_string(first->compilation_database.as_path()).unwrap();
    auto database = rstd::json::from_str(commands.as_str()).unwrap();
    EXPECT_EQ(database.as_array().unwrap()->len(), usize(4));
    EXPECT_TRUE(commands.as_str().contains("generated.cpp"_str));
    EXPECT_TRUE(commands.as_str().contains("tool/src/main.cpp"_str));

    auto second = lito::build(request);
    ASSERT_TRUE(second.is_ok());
    EXPECT_EQ(second->compiled, usize {});
    EXPECT_EQ(rstd::fs::read_to_string(second->compilation_database.as_path()).unwrap(), commands);
}

TEST_F(BuildCommand, HostToolsShareOnlyMatchingBuildEnvironments) {
    constexpr ProjectFile files[] = {
        { "lito.toml"_str, R"toml([package]
name = "scan-consumer"
version = "0.1.0"
[lib]
name = "scan-consumer"
module = "scan.consumer"
archive = "scan.consumer"
sources = ["lib.cppm"]
[dependencies.generator]
path = "generator"
usage = "tool"
[dependencies.shared]
path = "shared"
)toml"_str },
        { "lib.cppm"_str, R"cpp(export module scan.consumer;
import scan.shared;
export import :generated;
export int value() { return shared_value() + generated_value; }
)cpp"_str },
        { "build.lua"_str, R"lua(local target = lito.target({kind = "lib", name = "scan-consumer"})
local tool = lito.host_tool(target, "generator", "generate")
local generated = lito.run({tool = tool, cwd = ".", args = {"@OUTPUT@"},
                           inputs = {"lib.cppm"}, outputs = {"generated.cppm"}})
lito.target_add_generated_source(target, generated.outputs[1])
)lua"_str },
        { "shared/lito.toml"_str, R"toml([package]
name = "shared"
version = "0.1.0"
[lib]
name = "shared"
module = "scan.shared"
archive = "scan.shared"
sources = ["lib.cppm"]
)toml"_str },
        { "shared/lib.cppm"_str, R"cpp(export module scan.shared;
export int shared_value() { return 42; }
)cpp"_str },
        { "generator/lito.toml"_str, R"toml([package]
name = "generator"
version = "0.1.0"
[[bin]]
name = "generate"
host-tool = true
link-stdlib = false
sources = ["main.cpp"]
[dependencies.shared]
path = "../shared"
)toml"_str },
        { "generator/main.cpp"_str, R"cpp(#include <stdio.h>
import scan.shared;
int main(int argc, char** argv) {
    if (argc != 2) return 1;
    auto* output = fopen(argv[1], "wb");
    if (!output) return 2;
    auto written = fprintf(output, "export module scan.consumer:generated;\nexport constexpr int generated_value = %d;\n", shared_value());
    return fclose(output) == 0 && written > 0 ? 0 : 3;
}
)cpp"_str },
    };
    auto project = materialize("host-scan-reuse"_str, files);
    ASSERT_TRUE(project.is_ok());
    const int environments[] = { 0, 1, 2 };
    for (int environment : environments) {
        const auto cross    = environment == 1;
        const auto isolated = environment != 0;
        auto       request  = build_request(project->root.as_path(),
                                            build_root(cross      ? "cross-scan"_str
                                                       : isolated ? "option-scan"_str
                                                                  : "native-scan"_str)
                                                .as_path(),
                                            Vec<String>::make());
        if (cross) {
            request.configuration.toolchain.target = lito::config::ToolchainTargetSelection::Config(
                "unknown"_Str,
                lito::system::require_architecture("wasm32"_str).unwrap(),
                None(),
                None());
            request.configuration.toolchain.wasm   = Some(lito::config::WasmToolchainSpec {});
            request.configuration.standard_library = lito::config::StandardLibrarySelection::Libcxx;
        }
        if (environment == 2)
            request.configuration.global_options.cpp.push(lito::config::BuildOptionInput {
                .arguments = strings("-DTARGET_ONLY=1"_str),
                .source    = "environment test"_Str,
            });
        auto capture     = GeneratedScanOrderCapture {};
        request.observer = Some(lito::BuildEventSink {
            .context = rstd::addressof(capture),
            .notify  = capture_generated_scan_order,
        });
        auto result      = lito::build(request);
        if (result.is_err())
            rstd::test::fail_current(
                error_chain_text(result.unwrap_err()).as_str(), __FILE__, __LINE__, false);
        ASSERT_TRUE(result.is_ok());
        auto scans           = usize {};
        auto reused          = usize {};
        auto compiled_shared = usize {};
        auto archived_shared = usize {};
        auto generated       = false;
        for (const auto& event : capture.events) {
            if (event.kind == lito::BuildEventKind::BuildToolRun ||
                event.kind == lito::BuildEventKind::BuildToolRunReuse)
                generated = true;
            if (event.path.as_str().ends_with("shared/lib.cppm"_str)) {
                if (event.kind == lito::BuildEventKind::Scan) ++scans;
                if (event.kind == lito::BuildEventKind::ScanReuse) ++reused;
                if (event.kind == lito::BuildEventKind::Compile) ++compiled_shared;
            }
            if (event.target == "shared::lib::shared"_str &&
                event.kind == lito::BuildEventKind::Archive)
                ++archived_shared;
            if (event.target == "scan-consumer::lib::scan-consumer"_str &&
                (event.kind == lito::BuildEventKind::Scan ||
                 event.kind == lito::BuildEventKind::ScanReuse))
                EXPECT_TRUE(generated);
        }
        EXPECT_EQ(scans, isolated ? usize(2) : usize(1));
        EXPECT_EQ(reused, usize {});
        EXPECT_EQ(compiled_shared, isolated ? usize(2) : usize(1));
        EXPECT_EQ(archived_shared, isolated ? usize(2) : usize(1));
        ASSERT_EQ(result->product.artifacts.len(), usize(2));
        auto shared_artifact = false;
        for (const auto& artifact : result->product.artifacts) {
            if (artifact.target.package == "shared"_str) shared_artifact = true;
            EXPECT_NE(artifact.target.package.as_str(), "generator"_str);
        }
        EXPECT_TRUE(shared_artifact);
        auto host_directory =
            result->product.build_directory.join(PathBuf::from("plugin-host"_str).as_path());
        EXPECT_EQ(rstd::fs::exists(host_directory.as_path()).unwrap_or(false), isolated);
        auto commands = rstd::fs::read_to_string(result->compilation_database.as_path()).unwrap();
        EXPECT_EQ(commands.as_str().contains("generator/main.cpp"_str), ! isolated);
        if (isolated) {
            auto host_commands = rstd::fs::read_to_string(
                host_directory.join(PathBuf::from("compile_commands.json"_str).as_path())
                    .as_path());
            ASSERT_TRUE(host_commands.is_ok());
            EXPECT_TRUE(host_commands->as_str().contains("generator/main.cpp"_str));
            EXPECT_TRUE(host_commands->as_str().contains("shared/lib.cppm"_str));
            EXPECT_FALSE(host_commands->as_str().contains("consumer.cppm"_str));
        }
        auto warm = lito::build(request);
        ASSERT_TRUE(warm.is_ok());
        EXPECT_EQ(warm->compiled, usize {});
        EXPECT_EQ(rstd::fs::read_to_string(warm->compilation_database.as_path()).unwrap(),
                  commands);
    }
}

TEST_F(BuildCommand, CombinedToolDependencySharesOrIsolatesItsOwnLibrary) {
    constexpr ProjectFile files[] = {
        { "lito.toml"_str, R"toml([package]
name = "combined-consumer"
version = "0.1.0"
[lib]
name = "combined-consumer"
module = "combined.consumer"
archive = "combined.consumer"
sources = ["lib.cppm"]
[dependencies.generator]
path = "generator"
usage = ["compile", "link", "tool"]
pub = true
)toml"_str },
        { "lib.cppm"_str, R"cpp(export module combined.consumer;
export import combined.generator;
export import :generated;
export int value() { return generated_value + generator_value(); }
)cpp"_str },
        { "build.lua"_str,
          R"lua(local target = lito.target({kind = "lib", name = "combined-consumer"})
local generated = lito.run({tool = lito.host_tool(target, "generator", "generate"), cwd = ".",
  args = {"@OUTPUT@"}, inputs = {"lib.cppm"}, outputs = {"generated.cppm"}})
lito.target_add_generated_source(target, generated.outputs[1])
)lua"_str },
        { "generator/lito.toml"_str, R"toml([package]
name = "generator"
version = "0.1.0"
[lib]
name = "generator"
module = "combined.generator"
archive = "combined.generator"
sources = ["lib.cppm"]
[[bin]]
name = "generate"
host-tool = true
link-stdlib = false
sources = ["main.cpp"]
)toml"_str },
        { "generator/lib.cppm"_str, R"cpp(export module combined.generator;
export int generator_value() { return 42; }
)cpp"_str },
        { "generator/main.cpp"_str, R"cpp(#include <stdio.h>
import combined.generator;
int main(int argc, char** argv) {
    if (argc != 2) return 1;
    auto* output = fopen(argv[1], "wb");
    if (!output) return 2;
    auto written = fprintf(output, "export module combined.consumer:generated;\nexport constexpr int generated_value = %d;\n", generator_value());
    return fclose(output) == 0 && written > 0 ? 0 : 3;
}
)cpp"_str },
        { "downstream/lito.toml"_str, R"toml([package]
name = "downstream"
version = "0.1.0"
[[bin]]
name = "downstream"
sources = ["main.cpp"]
link-stdlib = false
[dependencies.combined-consumer]
path = ".."
)toml"_str },
        { "downstream/main.cpp"_str, R"cpp(import combined.consumer;
import combined.generator;
int main() { return value() == 84 && generator_value() == 42 ? 0 : 1; }
)cpp"_str },
        { "downstream/build.lua"_str,
          R"lua(local target = lito.target({kind = "bin", name = "downstream"})
assert(not pcall(lito.host_tool, target, "generator", "generate"))
)lua"_str },
    };
    auto project = materialize("combined-tool"_str, files);
    ASSERT_TRUE(project.is_ok());
    const int environments[] = { 0, 1, 2 };
    for (int environment : environments) {
        auto request = build_request(
            project->root.as_path(),
            build_root(rstd::format("combined-tool-{}", environment).as_str()).as_path(),
            {});
        if (environment == 1) {
            request.configuration.toolchain.target = lito::config::ToolchainTargetSelection::Config(
                "unknown"_Str,
                lito::system::require_architecture("wasm32"_str).unwrap(),
                None(),
                None());
            request.configuration.toolchain.wasm   = Some(lito::config::WasmToolchainSpec {});
            request.configuration.standard_library = lito::config::StandardLibrarySelection::Libcxx;
        }
        if (environment == 2)
            request.configuration.global_options.cpp.push(lito::config::BuildOptionInput {
                .arguments = strings("-DTARGET_ONLY=1"_str),
                .source    = "combined tool test"_Str,
            });
        auto capture     = GeneratedScanOrderCapture {};
        request.observer = Some(lito::BuildEventSink {
            .context = rstd::addressof(capture),
            .notify  = capture_generated_scan_order,
        });
        auto result      = lito::build(request);
        if (result.is_err())
            rstd::test::fail_current(
                error_chain_text(result.unwrap_err()).as_str(), __FILE__, __LINE__, false);
        ASSERT_TRUE(result.is_ok());
        auto compiled  = usize {};
        auto generated = false;
        for (const auto& event : capture.events) {
            if (event.kind == lito::BuildEventKind::BuildToolRun) generated = true;
            if (event.kind == lito::BuildEventKind::Compile &&
                event.path.as_str().ends_with("generator/lib.cppm"_str))
                ++compiled;
            if (event.kind == lito::BuildEventKind::Scan &&
                event.target == "combined-consumer::lib::combined-consumer"_str)
                EXPECT_TRUE(generated);
        }
        EXPECT_EQ(compiled, environment == 0 ? usize(1) : usize(2));
        auto host =
            result->product.build_directory.join(PathBuf::from("plugin-host"_str).as_path());
        EXPECT_EQ(rstd::fs::exists(host.as_path()).unwrap_or(false), environment != 0);
        auto warm = lito::build(request);
        ASSERT_TRUE(warm.is_ok());
        EXPECT_EQ(warm->compiled, usize {});
    }
    auto downstream = project->root.join(PathBuf::from("downstream"_str).as_path());
    auto request =
        build_request(downstream.as_path(), build_root("combined-public"_str).as_path(), {});
    auto result = lito::build(request);
    if (result.is_err())
        rstd::test::fail_current(
            error_chain_text(result.unwrap_err()).as_str(), __FILE__, __LINE__, false);
    ASSERT_TRUE(result.is_ok());
    auto executed = false;
    for (const auto& artifact : result->product.artifacts) {
        if (artifact.target.package != "downstream"_str) continue;
        auto status =
            rstd::process::Command::make(artifact.primary.path.as_path().as_os_str()).status();
        ASSERT_TRUE(status.is_ok());
        EXPECT_TRUE(status->success());
        executed = true;
    }
    EXPECT_TRUE(executed);
}

TEST_F(BuildCommand, BareWasmLibraryResolvesNoStdLinkDependencies) {
    constexpr ProjectFile files[] = {
        { "lito.toml"_str, R"toml([package]
name = "wasm-root"
version = "0.1.0"
standard = "c++23"
[lib]
module = "wasm.root"
sources = ["lib.cppm"]
[dependencies]
runtime = { path = "runtime", usage = "link", condition = "!build.link-stdlib" }
)toml"_str },
        { "lib.cppm"_str, R"cpp(export module wasm.root;
extern "C" int runtime_value();
extern "C" [[clang::export_name("answer")]] int answer() { return runtime_value(); }
)cpp"_str },
        { "runtime/lito.toml"_str, R"toml([package]
name = "runtime"
version = "0.1.0"
standard = "c++23"
[lib]
module = "wasm.runtime"
sources = ["lib.cppm"]
)toml"_str },
        { "runtime/lib.cppm"_str,
          "export module wasm.runtime;\nextern \"C\" int runtime_value() { return 42; }\n"_str },
    };
    auto project = materialize("wasm-root"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto request = build_request(
        project->root.as_path(), build_root("wasm-root"_str).as_path(), Vec<String>::make());
    request.configuration.toolchain.target = lito::config::ToolchainTargetSelection::Config(
        "unknown"_Str, lito::system::require_architecture("wasm32"_str).unwrap(), None(), None());
    request.configuration.toolchain.wasm   = Some(lito::config::WasmToolchainSpec {});
    request.configuration.standard_library = lito::config::StandardLibrarySelection::Libcxx;
    auto result                            = lito::build(request);
    if (result.is_err()) {
        rstd::test::fail_current(
            error_chain_text(result.unwrap_err()).as_str(), __FILE__, __LINE__, true);
        return;
    }
    auto found = false;
    for (const auto& artifact : result->product.artifacts) {
        if (artifact.target.package != "wasm-root"_str) continue;
        EXPECT_EQ(artifact.format, lito::artifact::Format::WebAssembly);
        EXPECT_EQ(artifact.primary.content_type, "application/wasm"_str);
        found = true;
    }
    EXPECT_TRUE(found);
}

TEST_F(BuildCommand, ToolDependencyRunsOnHostWhileGeneratingWasmSources) {
    constexpr ProjectFile files[] = {
        { "lito.toml"_str, R"toml([package]
name = "wasm-tool-consumer"
version = "0.1.0"
standard = "c++23"
[[bin]]
name = "consumer"
module = "consumer.bindings"
link-stdlib = false
sources = ["lib.cppm", "main.cpp"]
[dependencies.generator]
path = "generator"
usage = "tool"
)toml"_str },
        { "lib.cppm"_str,
          "export module consumer.bindings;\nexport auto generated_value() -> int;\n"_str },
        { "main.cpp"_str, R"cpp(#ifndef __wasm__
#error consumer must compile for WebAssembly
#endif
#ifdef GENERATOR_INTERFACE
#error tool library interface leaked into the consumer
#endif
import consumer.bindings;
extern "C" [[clang::export_name("answer")]] auto answer() -> int {
    return generated_value();
}

)cpp"_str },
        { "build.lua"_str, R"lua(local target = lito.target({kind = "bin", name = "consumer"})
local tool = lito.host_tool(target, "generator", "generate")
local generated = lito.run({tool = tool, cwd = ".", args = {"@OUTPUT@"},
                           inputs = {"main.cpp"}, outputs = {"generated.cpp"}})
lito.target_add_generated_source(target, generated.outputs[1])
)lua"_str },
        { "generator/lito.toml"_str, R"toml([package]
name = "generator"
version = "0.1.0"
standard = "c++23"
[lib]
name = "generator-core"
module = "generator.core"
archive = "generator.core"
sources = ["lib.cppm"]
[[bin]]
name = "generate"
host-tool = true
link-stdlib = false
sources = ["main.cpp"]
[usage]
public-definitions = ["GENERATOR_INTERFACE=1"]
)toml"_str },
        { "generator/lib.cppm"_str, R"cpp(module;
#ifdef __wasm__
#error generator library must compile for the host
#endif
export module generator.core;
export auto generator_value() -> int { return 42; }
)cpp"_str },
        { "generator/main.cpp"_str, R"cpp(#include <stdio.h>
#ifdef __wasm__
#error generator executable must compile for the host
#endif
import generator.core;
auto main(int argc, char** argv) -> int {
    if (argc != 2) return 1;
    auto* output = fopen(argv[1], "wb");
    if (output == nullptr) return 2;
    auto written = fprintf(output, "module consumer.bindings;\nauto generated_value() -> int { return %d; }\n", generator_value());
    return fclose(output) == 0 && written > 0 ? 0 : 3;
}
)cpp"_str },
    };
    auto project = materialize("wasm-tool-consumer"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto request = build_request(project->root.as_path(),
                                 build_root("wasm-tool-consumer"_str).as_path(),
                                 Vec<String>::make());
    request.configuration.toolchain.target = lito::config::ToolchainTargetSelection::Config(
        "unknown"_Str, lito::system::require_architecture("wasm32"_str).unwrap(), None(), None());
    request.configuration.toolchain.wasm   = Some(lito::config::WasmToolchainSpec {});
    request.configuration.standard_library = lito::config::StandardLibrarySelection::Libcxx;
    auto first                             = lito::build(request);
    if (first.is_err()) {
        rstd::test::fail_current(
            error_chain_text(first.unwrap_err()).as_str(), __FILE__, __LINE__, true);
        return;
    }
    ASSERT_EQ(first->product.artifacts.len(), usize(1));
    EXPECT_EQ(first->product.artifacts[usize {}].format, lito::artifact::Format::WebAssembly);
    EXPECT_TRUE(first->script.executed);
    auto second = lito::build(request);
    ASSERT_TRUE(second.is_ok());
    EXPECT_EQ(second->compiled, usize {});
}

TEST_F(BuildCommand, BuildScriptRejectsToolCallsThroughLibraryDependencies) {
    constexpr ProjectFile files[] = {
        { "lito.toml"_str, R"toml([package]
name = "library-tool-consumer"
version = "0.1.0"
standard = "c++23"
[[bin]]
name = "consumer"
link-stdlib = false
sources = ["main.cpp"]
[dependencies.provider]
path = "provider"
)toml"_str },
        { "main.cpp"_str, "auto main() -> int { return 0; }\n"_str },
        { "build.lua"_str, R"lua(local target = lito.target({kind = "bin", name = "consumer"})
lito.host_tool(target, "provider", "generate")
)lua"_str },
        { "provider/lito.toml"_str, R"toml([package]
name = "provider"
version = "0.1.0"
standard = "c++23"
[lib]
name = "provider-core"
module = "provider.core"
archive = "provider.core"
sources = ["lib.cppm"]
[[bin]]
name = "generate"
host-tool = true
link-stdlib = false
sources = ["main.cpp"]
)toml"_str },
        { "provider/lib.cppm"_str, "export module provider.core;\n"_str },
        { "provider/main.cpp"_str, "auto main() -> int { return 0; }\n"_str },
    };
    auto project = materialize("library-tool-consumer"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto built = lito::build(build_request(project->root.as_path(),
                                           build_root("library-tool-consumer"_str).as_path(),
                                           Vec<String>::make()));
    ASSERT_TRUE(built.is_err());
    EXPECT_TRUE(error_chain_text(built.unwrap_err()).as_str().contains("usage = 'tool'"_str));
}

TEST_F(BuildCommand, GeneratedWriteMarkersPreserveUtf8AndXmlEscaping) {
    const ProjectFile files[] = {
        { "lito.toml"_str, R"toml([package]
name = "utf8-write"
version = "0.1.0"
[[bin]]
name = "utf8-write"
sources = ["main.cpp"]
link-stdlib = false
)toml"_str },
        { "main.cpp"_str, "#include \"value.h\"\nint main() { return value; }\n"_str },
        { "данные&一.txt"_str, "input one\n"_str },
        { "数据二.txt"_str, "input two\n"_str },
        { "build.lua"_str, R"lua(local target = lito.target({kind = "bin", name = "utf8-write"})
lito.write({output = "include/value.h", inputs = {"данные&一.txt", "数据二.txt"},
  content = "constexpr int value = 0;\n// 中文 @INPUT:1@|@INPUT:1@|@INPUT:2@\n// XML @INPUT_XML:1@|@INPUT_XML:1@|@INPUT_XML:2@\n// 尾部\n"})
lito.target_add_generated_include(target, "include")
)lua"_str },
    };
    auto project = materialize("生成-тест"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto output  = build_root("生成-тест"_str);
    auto request = build_request(project->root.as_path(), output.as_path(), Vec<String>::make());
    auto built   = lito::build(request);
    if (built.is_err()) {
        rstd::test::fail_current(
            error_chain_text(built.unwrap_err()).as_str(), __FILE__, __LINE__, true);
        return;
    }
    auto first   = project->root.join(PathBuf::from("данные&一.txt"_str).as_path());
    auto second  = project->root.join(PathBuf::from("数据二.txt"_str).as_path());
    auto escaped = project->root.join(PathBuf::from("данные&amp;一.txt"_str).as_path());
    auto expected =
        rstd::format("constexpr int value = 0;\n// 中文 {}|{}|{}\n// XML {}|{}|{}\n// 尾部\n",
                     first.as_path(),
                     first.as_path(),
                     second.as_path(),
                     escaped.as_path(),
                     escaped.as_path(),
                     second.as_path());
    auto generated =
        output.join(PathBuf::from("generated/utf8-write/include/value.h"_str).as_path());
    auto text = rstd::fs::read_to_string(generated.as_path());
    ASSERT_TRUE(text.is_ok());
    EXPECT_EQ(text->as_str(), expected.as_str());
    auto repeated = lito::build(request);
    ASSERT_TRUE(repeated.is_ok());
    EXPECT_EQ(repeated->compiled, usize {});
    EXPECT_EQ(rstd::fs::read_to_string(generated.as_path()).unwrap().as_str(), expected.as_str());
}

#if RSTD_OS_UNIX
TEST_F(BuildCommand, GeneratedToolMarkersPreserveUtf8Arguments) {
    const ProjectFile files[] = {
        { "lito.toml"_str, R"toml([package]
name = "utf8-tool"
version = "0.1.0"
[[bin]]
name = "utf8-tool"
sources = ["main.cpp"]
link-stdlib = false
[build-tools.generator]
path = "tools/generate"
)toml"_str },
        { "main.cpp"_str, "#include \"value.h\"\nint main() { return value; }\n"_str },
        { "输入.txt"_str, "input\n"_str },
        { "tools/generate"_str,
          "#!/bin/sh\nprintf 'constexpr int value = 0;\\n// %s\\n// %s\\n' \"$1\" \"$3\" > \"$2\"\n"_str,
          lito::source::SourceFileMode::Executable },
        { "build.lua"_str, R"lua(local target = lito.target({kind = "bin", name = "utf8-tool"})
lito.run({tool = lito.tool("generator"), cwd = ".", inputs = {"输入.txt"}, outputs = {"include/value.h"},
  args = {"前缀 @INPUT:1@|@INPUT:1@ 后缀", "@OUTPUT:1@", "имя @OUTPUT_NAME:1@|@OUTPUT_NAME:1@"}})
lito.target_add_generated_include(target, "include")
)lua"_str },
    };
    auto project = materialize("工具-путь"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto output  = build_root("工具-путь"_str);
    auto request = build_request(project->root.as_path(), output.as_path(), Vec<String>::make());
    auto built   = lito::build(request);
    if (built.is_err()) {
        rstd::test::fail_current(
            error_chain_text(built.unwrap_err()).as_str(), __FILE__, __LINE__, true);
        return;
    }
    auto input = project->root.join(PathBuf::from("输入.txt"_str).as_path());
    auto expected =
        rstd::format("constexpr int value = 0;\n// 前缀 {}|{} 后缀\n// имя value.h|value.h\n",
                     input.as_path(),
                     input.as_path());
    auto generated =
        output.join(PathBuf::from("generated/utf8-tool/include/value.h"_str).as_path());
    auto text = rstd::fs::read_to_string(generated.as_path());
    ASSERT_TRUE(text.is_ok());
    EXPECT_EQ(text->as_str(), expected.as_str());
}

TEST_F(BuildCommand, GeneratedWriteDoesNotRecursivelyExpandReplacement) {
    const ProjectFile files[] = {
        { "lito.toml"_str, R"toml([package]
name = "marker-input"
version = "0.1.0"
[[bin]]
name = "marker-input"
sources = ["main.cpp"]
link-stdlib = false
)toml"_str },
        { "main.cpp"_str, "int main() { return 0; }\n"_str },
        { "input.txt"_str, "input\n"_str },
        { "build.lua"_str, R"lua(lito.write({output = "value.txt", inputs = {"input.txt"},
  content = "@INPUT:1@|@INPUT:1@"})
)lua"_str },
    };
    auto project = materialize("replacement-@INPUT:1@"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto output = build_root("replacement-marker"_str);
    auto result =
        lito::build(build_request(project->root.as_path(), output.as_path(), Vec<String>::make()));
    ASSERT_TRUE(result.is_err());
    EXPECT_TRUE(
        error_chain_text(result.unwrap_err()).as_str().contains("unresolved input marker"_str));
}
#endif

TEST_F(BuildCommand, BuildScriptGeneratedActionsPublishDependencyOrderedSources) {
    constexpr ProjectFile files[] = {
        { "lito.toml"_str, R"toml([package]
name = "fixture-action-lib"
version = "0.1.0"

[lib]
name = "fixture-action-lib"
module = "fixture.action"
archive = "fixture_action"
sources = ["src/lib.cppm"]
)toml"_str },
        { "build.lua"_str, R"lua(local target = lito.target({
  kind = "lib",
  name = "fixture-action-lib",
})
local written = lito.write({
  output = "intermediate/generated.cpp",
  content = [[module fixture.action;

auto generated_answer() noexcept -> int {
  return 42;
}
]],
})
local copied = lito.copy({
  input = written.output,
  output = "src/generated.cpp",
})
lito.target_add_generated_source(target, copied.output)
)lua"_str },
        { "src/lib.cppm"_str, R"cpp(export module fixture.action;

export auto generated_answer() noexcept -> int;
)cpp"_str },
    };
    auto project = materialize("build-script-action-dag"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto output = build_root("build-script-action-dag"_str);
    auto request =
        build_request(project->root.as_path(), output.as_path(), strings("fixture-action-lib"_str));
    auto first = lito::build(request);
    if (first.is_err()) {
        auto message = error_chain_text(first.unwrap_err());
        rstd::test::fail_current(message.as_str(), __FILE__, __LINE__, true);
        return;
    }
    EXPECT_EQ(first->compiled, usize(2));
    auto generated =
        output.join(PathBuf::from("generated/fixture-action-lib/src/generated.cpp"_str).as_path());
    EXPECT_TRUE(rstd::fs::exists(generated.as_path()).unwrap_or(false));

    auto second = lito::build(request);
    ASSERT_TRUE(second.is_ok());
    EXPECT_EQ(second->compiled, usize {});
    EXPECT_EQ(second->frontend.persistent_scan_hits, usize(2));
}

TEST_F(BuildCommand, BuildScriptScansGeneratedModuleInterfaceBeforeCompile) {
    constexpr ProjectFile files[] = {
        { "lito.toml"_str, R"toml([package]
name = "fixture-generated-module-extension"
version = "0.1.0"

[lib]
name = "fixture-generated-module-extension"
module = "fixture.generated.extension"
archive = "fixture_generated_extension"
sources = ["src/lib.cppm"]
)toml"_str },
        { "build.lua"_str, R"lua(local target = lito.target({
  kind = "lib",
  name = "fixture-generated-module-extension",
})
local generated = lito.write({
  output = "src/generated.cppm",
  content = "export module fixture.generated.provider;\n",
})
lito.target_add_generated_source(target, generated.output)
)lua"_str },
        { "src/lib.cppm"_str, R"cpp(export module fixture.generated.extension;

export import fixture.generated.provider;
)cpp"_str },
    };
    auto project = materialize("generated-module-extension"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto output  = build_root("generated-module-extension"_str);
    auto request = build_request(project->root.as_path(),
                                 output.as_path(),
                                 strings("fixture-generated-module-extension"_str));
    auto result  = lito::build(request);
    ASSERT_TRUE(result.is_ok());
    EXPECT_EQ(result->compiled, usize(2));
}

TEST_F(BuildCommand, BuildScriptScansHostGeneratedModuleInterface) {
    constexpr ProjectFile files[] = {
        { "lito.toml"_str, R"toml([workspace]
name = "fixture-generated-module-provider"
members = ["app", "tool"]

[workspace.package]
version = "0.1.0"

[workspace.dependencies.fixture-module-tool]
path = "tool"
)toml"_str },
        { "tool/lito.toml"_str, R"toml([package]
name = "fixture-module-tool"
version = { workspace = true }

[[bin]]
name = "fixture-module-tool"
host-tool = true
link-stdlib = false
sources = ["src/main.cpp"]
)toml"_str },
        { "tool/src/main.cpp"_str, R"cpp(#include <stdio.h>

auto main(int argc, char** argv) -> int {
    if (argc != 2) return 2;
    auto* output = fopen(argv[1], "wb");
    if (output == nullptr) return 3;
    auto result = fputs("export module fixture.generated.late;\n", output);
    return fclose(output) == 0 && result >= 0 ? 0 : 4;
}
)cpp"_str },
        { "app/lito.toml"_str, R"toml([package]
name = "fixture-generated-module-provider"
version = { workspace = true }

[lib]
name = "fixture-generated-module-provider"
module = "fixture.generated.owner"
archive = "fixture_generated_provider"
sources = ["src/lib.cppm"]

[dependencies.fixture-module-tool]
workspace = true
usage = "tool"
)toml"_str },
        { "app/build.lua"_str, R"lua(local target = lito.target({
  kind = "lib",
  name = "fixture-generated-module-provider",
})
local tool = lito.host_tool(target, "fixture-module-tool", "fixture-module-tool")
local generated = lito.run({
  tool = tool,
  cwd = ".",
  args = { "@OUTPUT:1@" },
  inputs = { "src/lib.cppm" },
  outputs = { "src/generated.cppm" },
})
lito.target_add_generated_source(target, generated.outputs[1])
)lua"_str },
        { "app/src/lib.cppm"_str, R"cpp(export module fixture.generated.owner;
)cpp"_str },
    };
    auto project = materialize("generated-module-provider"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto output  = build_root("generated-module-provider"_str);
    auto request = build_request(project->root.as_path(),
                                 output.as_path(),
                                 strings("fixture-generated-module-provider"_str));
    auto result  = lito::build(request);
    if (result.is_err())
        rstd::test::fail_current(
            error_chain_text(result.unwrap_err()).as_str(), __FILE__, __LINE__, false);
    ASSERT_TRUE(result.is_ok());
    auto generated = output.join(
        PathBuf::from("generated/fixture-generated-module-provider/src/generated.cppm"_str)
            .as_path());
    EXPECT_TRUE(rstd::fs::exists(generated.as_path()).unwrap_or(false));
}

TEST_F(BuildCommand, BuildScriptScansHostGeneratedExportedModule) {
    constexpr ProjectFile files[] = {
        { "lito.toml"_str, R"toml([workspace]
name = "fixture-generated-exported-module"
members = ["app", "tool"]

[workspace.package]
version = "0.1.0"

[workspace.dependencies.fixture-exported-module-tool]
path = "tool"
)toml"_str },
        { "tool/lito.toml"_str, R"toml([package]
name = "fixture-exported-module-tool"
version = { workspace = true }

[[bin]]
name = "fixture-exported-module-tool"
host-tool = true
link-stdlib = false
sources = ["src/main.cpp"]
)toml"_str },
        { "tool/src/main.cpp"_str, R"cpp(#include <stdio.h>

auto main(int argc, char** argv) -> int {
    if (argc != 2) return 2;
    auto* output = fopen(argv[1], "wb");
    if (output == nullptr) return 3;
    auto result = fputs("export module fixture.generated.exported;\n", output);
    return fclose(output) == 0 && result >= 0 ? 0 : 4;
}
)cpp"_str },
        { "app/lito.toml"_str, R"toml([package]
name = "fixture-generated-exported-module"
version = { workspace = true }

[lib]
name = "fixture-generated-exported-module"
module = "fixture.generated.owner"
archive = "fixture_generated_exported_module"
sources = ["src/lib.cppm"]

[dependencies.fixture-exported-module-tool]
workspace = true
usage = "tool"
)toml"_str },
        { "app/build.lua"_str, R"lua(local target = lito.target({
  kind = "lib",
  name = "fixture-generated-exported-module",
})
local tool = lito.host_tool(
  target,
  "fixture-exported-module-tool",
  "fixture-exported-module-tool"
)
local generated = lito.run({
  tool = tool,
  cwd = ".",
  args = { "@OUTPUT:1@" },
  inputs = { "src/lib.cppm" },
  outputs = { "src/generated.cpp" },
})
lito.target_add_generated_source(target, generated.outputs[1])
)lua"_str },
        { "app/src/lib.cppm"_str, R"cpp(export module fixture.generated.owner;
)cpp"_str },
    };
    auto project = materialize("generated-exported-module-after-scan"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto output  = build_root("generated-exported-module-after-scan"_str);
    auto request = build_request(project->root.as_path(),
                                 output.as_path(),
                                 strings("fixture-generated-exported-module"_str));
    auto result  = lito::build(request);
    if (result.is_err())
        rstd::test::fail_current(
            error_chain_text(result.unwrap_err()).as_str(), __FILE__, __LINE__, false);
    ASSERT_TRUE(result.is_ok());
    auto generated = output.join(
        PathBuf::from("generated/fixture-generated-exported-module/src/generated.cpp"_str)
            .as_path());
    EXPECT_TRUE(rstd::fs::exists(generated.as_path()).unwrap_or(false));
}

TEST_F(BuildCommand, BuildScriptRejectsHostGeneratedHeaders) {
    constexpr ProjectFile files[] = {
        { "lito.toml"_str, R"toml([workspace]
name = "fixture-generated-header"
members = ["app", "tool"]

[workspace.package]
version = "0.1.0"

[workspace.dependencies.fixture-header-tool]
path = "tool"
)toml"_str },
        { "tool/lito.toml"_str, R"toml([package]
name = "fixture-header-tool"
version = { workspace = true }

[[bin]]
name = "fixture-header-tool"
host-tool = true
link-stdlib = false
sources = ["src/main.cpp"]
)toml"_str },
        { "tool/src/main.cpp"_str, R"cpp(#include <stdio.h>

auto main(int argc, char** argv) -> int {
    if (argc != 2) return 2;
    auto* output = fopen(argv[1], "wb");
    if (output == nullptr) return 3;
    auto result = fputs("#pragma once\n#define GENERATED_VALUE 1\n", output);
    return fclose(output) == 0 && result >= 0 ? 0 : 4;
}
)cpp"_str },
        { "app/lito.toml"_str, R"toml([package]
name = "fixture-generated-header"
version = { workspace = true }

[[bin]]
name = "fixture-generated-header"
link-stdlib = false
sources = ["src/main.cpp"]

[dependencies.fixture-header-tool]
workspace = true
usage = "tool"
)toml"_str },
        { "app/build.lua"_str, R"lua(local target = lito.target({
  kind = "bin",
  name = "fixture-generated-header",
})
local tool = lito.host_tool(target, "fixture-header-tool", "fixture-header-tool")
lito.run({
  tool = tool,
  cwd = ".",
  args = { "@OUTPUT:1@" },
  inputs = { "src/main.cpp" },
  outputs = { "include/generated.hpp" },
})
lito.target_add_generated_include(target, "include")
)lua"_str },
        { "app/src/main.cpp"_str, R"cpp(#include "generated.hpp"
auto main() -> int {
    return 0;
}
)cpp"_str },
    };
    auto project = materialize("generated-header-after-scan"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto output  = build_root("generated-header-after-scan"_str);
    auto request = build_request(
        project->root.as_path(), output.as_path(), strings("fixture-generated-header"_str));
    auto       script   = project->root.join(PathBuf::from("app/build.lua"_str).as_path());
    auto       original = rstd::fs::read_to_string(script.as_path()).unwrap();
    const auto outputs  = strings("generated.hpp"_str, "generated.inc"_str, "generated"_str);
    for (const auto& output_name : outputs) {
        auto declaration = original.clone();
        auto marker      = declaration.as_str().find("generated.hpp"_str).unwrap();
        declaration.replace_range(marker, marker + usize(13), output_name.as_str());
        ASSERT_TRUE(rstd::fs::write_atomic(script.as_path(), declaration->as_bytes()).is_ok());
        auto result = lito::build(request);
        ASSERT_TRUE(result.is_err());
        EXPECT_TRUE(
            error_chain_text(result.unwrap_err())
                .as_str()
                .contains("cannot be a generated header; generate a module source instead"_str));
    }
    const auto copied_header =
        R"lua(local target = lito.target({kind = "bin", name = "fixture-generated-header"})
local tool = lito.host_tool(target, "fixture-header-tool", "fixture-header-tool")
local result = lito.run({tool = tool, cwd = ".", args = {"@OUTPUT@"},
                        inputs = {"src/main.cpp"}, outputs = {"intermediate/data"}})
lito.copy({input = result.outputs[1], output = "generated.hpp"})
)lua"_str;
    ASSERT_TRUE(rstd::fs::write_atomic(script.as_path(), copied_header.as_bytes()).is_ok());
    auto copied = lito::build(request);
    ASSERT_TRUE(copied.is_err());
    EXPECT_TRUE(
        error_chain_text(copied.unwrap_err())
            .as_str()
            .contains("cannot be a generated header; generate a module source instead"_str));
}

TEST_F(BuildCommand, BuildScriptScansHostGeneratedNonModuleSource) {
    constexpr ProjectFile files[] = {
        { "lito.toml"_str, R"toml([workspace]
name = "fixture-generated-non-module"
members = ["app", "tool"]

[workspace.package]
version = "0.1.0"

[workspace.dependencies.fixture-non-module-tool]
path = "tool"
)toml"_str },
        { "tool/lito.toml"_str, R"toml([package]
name = "fixture-non-module-tool"
version = { workspace = true }

[[bin]]
name = "fixture-non-module-tool"
host-tool = true
link-stdlib = false
sources = ["src/main.cpp"]
)toml"_str },
        { "tool/src/main.cpp"_str, R"cpp(#include <stdio.h>

auto main(int argc, char** argv) -> int {
    if (argc != 2) return 2;
    auto* output = fopen(argv[1], "wb");
    if (output == nullptr) return 3;
    auto result = fputs("auto generated_value() noexcept -> int { return 42; }\n", output);
    return fclose(output) == 0 && result >= 0 ? 0 : 4;
}
)cpp"_str },
        { "app/lito.toml"_str, R"toml([package]
name = "fixture-generated-non-module"
version = { workspace = true }

[[bin]]
name = "fixture-generated-non-module"
link-stdlib = false
sources = ["src/main.cpp"]

[dependencies.fixture-non-module-tool]
workspace = true
usage = "tool"
)toml"_str },
        { "app/build.lua"_str, R"lua(local target = lito.target({
  kind = "bin",
  name = "fixture-generated-non-module",
})
local tool = lito.host_tool(target, "fixture-non-module-tool", "fixture-non-module-tool")
local generated = lito.run({
  tool = tool,
  cwd = ".",
  args = { "@OUTPUT:1@" },
  inputs = { "src/main.cpp" },
  outputs = { "src/generated.cpp" },
})
lito.target_add_generated_source(target, generated.outputs[1])
)lua"_str },
        { "app/src/main.cpp"_str, R"cpp(auto main() -> int {
    return 0;
}
)cpp"_str },
    };
    auto project = materialize("generated-non-module-after-scan"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto output  = build_root("generated-non-module-after-scan"_str);
    auto request = build_request(
        project->root.as_path(), output.as_path(), strings("fixture-generated-non-module"_str));
    auto result = lito::build(request);
    if (result.is_err())
        rstd::test::fail_current(
            error_chain_text(result.unwrap_err()).as_str(), __FILE__, __LINE__, false);
    ASSERT_TRUE(result.is_ok());
    auto generated = output.join(
        PathBuf::from("generated/fixture-generated-non-module/src/generated.cpp"_str).as_path());
    EXPECT_TRUE(rstd::fs::exists(generated.as_path()).unwrap_or(false));
}

TEST_F(BuildCommand, BuildScriptScansHostGeneratedImplementationWithoutExtension) {
    constexpr ProjectFile files[] = {
        { "lito.toml"_str, R"toml([workspace]
name = "fixture-generated-implementation"
members = ["app", "tool"]

[workspace.package]
version = "0.1.0"

[workspace.dependencies.fixture-implementation-tool]
path = "tool"
)toml"_str },
        { "tool/lito.toml"_str, R"toml([package]
name = "fixture-implementation-tool"
version = { workspace = true }

[[bin]]
name = "fixture-implementation-tool"
host-tool = true
link-stdlib = false
sources = ["src/main.cpp"]
)toml"_str },
        { "tool/src/main.cpp"_str, R"cpp(#include <stdio.h>

auto main(int argc, char** argv) -> int {
    if (argc != 3) return 2;
    auto* output = fopen(argv[1], "wb");
    if (output == nullptr) return 3;
    auto result = fputs("module fixture.generated.implementation;\n"
                        "auto generated_value() noexcept -> int { return 42; }\n",
                        output);
    if (fclose(output) != 0 || result < 0) return 4;
    auto* metadata = fopen(argv[2], "wb");
    if (metadata == nullptr) return 5;
    result = fputs("not a compile input\n", metadata);
    return fclose(metadata) == 0 && result >= 0 ? 0 : 6;
}
)cpp"_str },
        { "app/lito.toml"_str, R"toml([package]
name = "fixture-generated-implementation"
version = { workspace = true }

[[bin]]
name = "fixture-generated-implementation"
link-stdlib = false
sources = ["src/lib.cppm", "src/main.cpp"]

[dependencies.fixture-implementation-tool]
workspace = true
usage = "tool"
)toml"_str },
        { "app/build.lua"_str, R"lua(local target = lito.target({
  kind = "bin",
  name = "fixture-generated-implementation",
})
local tool = lito.host_tool(
  target,
  "fixture-implementation-tool",
  "fixture-implementation-tool"
)
local generated = lito.run({
  tool = tool,
  cwd = ".",
  args = { "@OUTPUT:1@", "@OUTPUT:2@" },
  inputs = { "src/lib.cppm" },
  outputs = {
    { path = "src/generated-unit", source = true },
    { path = "src/generated.txt", source = false },
  },
})
lito.target_add_generated_source(target, generated.outputs[1])
)lua"_str },
        { "app/src/lib.cppm"_str, R"cpp(export module fixture.generated.implementation;

export auto generated_value() noexcept -> int;
)cpp"_str },
        { "app/src/main.cpp"_str, R"cpp(import fixture.generated.implementation;

auto main() -> int {
    return generated_value() == 42 ? 0 : 1;
}
)cpp"_str },
    };
    auto project = materialize("generated-implementation-after-scan"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto output  = build_root("generated-implementation-after-scan"_str);
    auto request = build_request(
        project->root.as_path(), output.as_path(), strings("fixture-generated-implementation"_str));
    auto result = lito::build(request);
    if (result.is_err()) {
        auto message = error_chain_text(result.unwrap_err());
        rstd::test::fail_current(message.as_str(), __FILE__, __LINE__, true);
        return;
    }
    EXPECT_EQ(result->compiled, usize(4));
}

TEST_F(BuildCommand, BuildScriptConsumesDeclaredExternalSourceObjects) {
    constexpr ProjectFile files[] = {
        { "lito.toml"_str, R"toml([package]
name = "fixture-build-script-external-source"
version = "0.1.0"

[[bin]]
link-stdlib = false
name = "fixture-build-script-external-source"
sources = ["main.cpp"]

[external-sources.fixture]
path = "external"
)toml"_str },
        { "build.lua"_str, R"lua(local target = lito.target({
  kind = "bin",
  name = "fixture-build-script-external-source",
})
local source = lito.external_source(target, "fixture")
local copied = lito.copy({
  input = source.file("generated.hpp"),
  output = "include/generated.hpp",
})
lito.target_add_generated_include(target, "include")
lito.target_add_generated_definition(target, "FIXTURE_GENERATED=42")
)lua"_str },
        { "external/generated.hpp"_str, R"cpp(#pragma once

constexpr auto fixture_generated_value() noexcept -> int {
    return FIXTURE_GENERATED;
}
)cpp"_str },
        { "main.cpp"_str, R"cpp(#include <generated.hpp>

auto main() -> int {
    return fixture_generated_value() == 42 ? 0 : 1;
}
)cpp"_str },
    };
    auto project = materialize("build-script-external-source"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto output  = build_root("build-script-external-source"_str);
    auto request = build_request(project->root.as_path(),
                                 output.as_path(),
                                 strings("fixture-build-script-external-source"_str));
    auto first   = lito::build(request);
    if (first.is_err()) {
        auto message = error_chain_text(first.unwrap_err());
        rstd::test::fail_current(message.as_str(), __FILE__, __LINE__, true);
        return;
    }
    EXPECT_TRUE(first->script.executed);
    EXPECT_EQ(first->compiled, usize(1));
    auto generated = output.join(
        PathBuf::from("generated/fixture-build-script-external-source/include/generated.hpp"_str)
            .as_path());
    EXPECT_TRUE(rstd::fs::exists(generated.as_path()).unwrap_or(false));

    auto second = lito::build(request);
    ASSERT_TRUE(second.is_ok());
    EXPECT_EQ(second->compiled, usize {});
}

TEST_F(BuildCommand, BuildScriptRendersSecondaryToolsAndExternalInputRoots) {
    constexpr ProjectFile files[] = {
        { "lito.toml"_str, R"toml([package]
name = "fixture-build-script-secondary-tool"
version = "0.1.0"

[[bin]]
link-stdlib = false
name = "fixture-build-script-secondary-tool"
sources = ["main.cpp"]

[external-sources.payload]
path = "payload"

[external-sources.tools]
path = "tools"

[external-dependencies.cmake.fixture-tools]
package = "FixtureTools"
source = "tools"
adapter = "tools/adapter.cmake"
host-tools = [
  { name = "shell", target = "FixtureTools::shell" },
  { name = "copy", target = "FixtureTools::copy" },
]
)toml"_str },
        { "tools/adapter.cmake"_str, R"cmake(find_program(FIXTURE_SHELL sh REQUIRED)
find_program(FIXTURE_COPY cp REQUIRED)
add_executable(FixtureTools::shell IMPORTED GLOBAL)
set_property(TARGET FixtureTools::shell PROPERTY IMPORTED_LOCATION "${FIXTURE_SHELL}")
add_executable(FixtureTools::copy IMPORTED GLOBAL)
set_property(TARGET FixtureTools::copy PROPERTY IMPORTED_LOCATION "${FIXTURE_COPY}")
set(FixtureTools_VERSION "1.0.0")
)cmake"_str },
        { "payload/generated.hpp"_str, R"cpp(#pragma once

constexpr auto fixture_action_value() noexcept -> int {
    return 7;
}
)cpp"_str },
        { "payload/transitive.txt"_str, "tracked\n"_str },
        { "build.lua"_str, R"lua(local target = lito.target({
  kind = "bin",
  name = "fixture-build-script-secondary-tool",
})
local dependency = lito.external_dependency(target, "fixture-tools")
local source = lito.external_source(target, "payload")
local command = "'@TOOL:1@' '@INPUT:1@' '@OUTPUT:1@'; " ..
    "printf '%s: %s/transitive.txt\\n' '@OUTPUT:1@' '@INPUT_ROOT:1@' > '@OUTPUT:2@'"
local generated = lito.run({
  tool = lito.external_tool(dependency, "shell"),
  tools = { lito.external_tool(dependency, "copy") },
  input_roots = { source },
  cwd = ".",
  args = { "-c", command },
  inputs = { source.file("generated.hpp") },
  outputs = { "include/generated.hpp", "include/generated.d" },
  depfile = { output = 2 },
})
lito.target_add_generated_include(target, "include")
)lua"_str },
        { "main.cpp"_str, R"cpp(#include <generated.hpp>

auto main() -> int {
    return fixture_action_value() == 7 ? 0 : 1;
}
)cpp"_str },
    };
    auto project = materialize("build-script-secondary-tool"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto output   = build_root("build-script-secondary-tool"_str);
    auto request  = build_request(project->root.as_path(),
                                  output.as_path(),
                                  strings("fixture-build-script-secondary-tool"_str));
    request.cmake = fixture_cmake();
    auto first    = lito::build(request);
    if (first.is_err()) {
        auto message = error_chain_text(first.unwrap_err());
        rstd::test::fail_current(message.as_str(), __FILE__, __LINE__, true);
        return;
    }
    EXPECT_EQ(first->compiled, usize(1));
    auto generated = output.join(
        PathBuf::from("generated/fixture-build-script-secondary-tool/include/generated.hpp"_str)
            .as_path());
    EXPECT_TRUE(rstd::fs::exists(generated.as_path()).unwrap_or(false));

    auto second = lito::build(request);
    ASSERT_TRUE(second.is_ok());
    EXPECT_EQ(second->compiled, usize {});
}

TEST_F(BuildCommand, BuildScriptVersionUtilities) {
    constexpr ProjectFile files[] = {
        { "lito.toml"_str, R"toml([package]
name = "script-version"
version = "0.1.0"

[[bin]]
name = "script-version"
sources = ["main.cpp"]
link-stdlib = false
)toml"_str },
        { "main.cpp"_str, "int main() { return 0; }\n"_str },
        { "build.lua"_str, R"lua(local api = require("@lito")
assert(api.version_compare("6.8.3", "6.9.0") == -1)
assert(api.version_compare("6.10.0", "6.9.0") == 1)
assert(api.version_compare("6.8.3", "6.8.3") == 0)
assert(api.version_compare("6.8.0-rc.2", "6.8.0-rc.10") == -1)
assert(api.version_compare("6.8.0-rc.10", "6.8.0") == -1)
assert(api.version_compare("9007199254740992.0.0", "9007199254740993.0.0") == -1)
for _, version in ipairs({ "6.8.0", "6.8.3", "6.9.0", "6.10.0", "6.11.1", "6.12.0" }) do
  assert(api.version_matches(version, ">=6.8.0, <7.0.0"), version)
end
for _, version in ipairs({ "5.15.2", "6.7.9", "7.0.0", "6.8.0-rc.1", "6.9.0-beta.1" }) do
  assert(not api.version_matches(version, ">=6.8.0, <7.0.0"), version)
end
assert(api.version_matches("6.8.0-rc.2", ">=6.8.0-rc.1, <7.0.0"))
assert(api.version_matches("6.8.3", "~6.8"))
assert(not api.version_matches("6.9.0", "~6.8"))
for _, version in ipairs({ "", "6.8", "6.08.0", "6.8.x", "v6.8.0", "6.8.0+build", "6.8.0-01" }) do
  assert(not pcall(api.version_compare, version, "6.8.0"))
  assert(not pcall(api.version_compare, "6.8.0", version))
  assert(not pcall(api.version_matches, version, ">=6.8.0"))
end
assert(not pcall(api.version_matches, "6.8.0", ">=broken"))
assert(not pcall(api.version_compare, {}, "6.8.0"))
assert(not pcall(api.version_matches, "6.8.0"))
)lua"_str },
    };
    auto project = materialize("script-version"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto built = lito::build(build_request(project->root.as_path(),
                                           build_root("script-version"_str).as_path(),
                                           strings("script-version"_str)));
    if (built.is_err()) {
        auto message = error_chain_text(built.unwrap_err());
        rstd::test::fail_current(message.as_str(), __FILE__, __LINE__, true);
    }
}

TEST_F(BuildCommand, BuildScriptLoadsRequiredScriptPackageAndSourceRootFiles) {
    constexpr ProjectFile files[] = {
        { "lito.toml"_str, R"toml([package]
name = "fixture-script-host"
version = "0.1.0"

[lib]
name = "fixture-script-host"
module = "fixture.script.host"
archive = "fixture-script-host"
sources = ["lib.cppm"]

[dependencies.fixture-script-helper]
path = "tools/helper"
)toml"_str },
        { "lib.cppm"_str, "export module fixture.script.host;\n"_str },
        { "build.lua"_str, R"lua(local host = require("@lito")
assert(host == lito)
host.write({output = "identity.txt", content = "unchanged"})
local helper = require("@fixture.script.helper")
local own = require("scripts/value.lua")
assert(helper.answer == 42)
assert(own == "consumer")
)lua"_str },
        { "scripts/value.lua"_str, "return \"consumer\"\n"_str },
        { "tools/helper/lito.toml"_str, R"toml([package]
name = "fixture-script-helper"
version = "0.1.0"

[script]
supports = ["build"]
)toml"_str },
        { "tools/helper/lib.lua"_str, R"lua(local value = require("internal/value.lua")
return { answer = value }
)lua"_str },
        { "tools/helper/internal/value.lua"_str, "return 42\n"_str },
    };
    auto project = materialize("required-script-package"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto output  = build_root("required-script-package"_str);
    auto request = build_request(
        project->root.as_path(), output.as_path(), strings("fixture-script-host"_str));
    auto capture     = GeneratedScanOrderCapture {};
    request.observer = Some(lito::BuildEventSink {
        .context = rstd::addressof(capture),
        .notify  = capture_generated_scan_order,
    });
    auto summary     = lito::build(request);
    if (summary.is_err()) {
        auto message = error_chain_text(summary.unwrap_err());
        rstd::test::fail_current(message.as_str(), __FILE__, __LINE__, true);
        return;
    }
    EXPECT_TRUE(summary->script.executed);
    EXPECT_EQ(summary->compiled, usize(1));
    auto check_action = [&](lito::BuildEventKind expected) {
        capture.events.clear();
        auto built = lito::build(request);
        if (built.is_err()) {
            rstd::test::fail_current(
                error_chain_text(built.unwrap_err()).as_str(), __FILE__, __LINE__, false);
            return false;
        }
        for (const auto& event : capture.events) {
            if (event.kind == expected) return true;
        }
        return false;
    };
    ASSERT_TRUE(check_action(lito::BuildEventKind::BuildToolRunReuse));
    auto helper =
        project->root.join(PathBuf::from("tools/helper/internal/value.lua"_str).as_path());
    ASSERT_TRUE(rstd::fs::write(helper.as_path(), "return 42 -- changed\n"_str.as_bytes()).is_ok());
    ASSERT_TRUE(check_action(lito::BuildEventKind::BuildToolRun));
    ASSERT_TRUE(check_action(lito::BuildEventKind::BuildToolRunReuse));
}

TEST_F(BuildCommand, CMakeInstalledOverrideBuildsFromSearchPathAndPreservesLockSource) {
    constexpr ProjectFile files[] = {
        { "lito.toml"_str, R"toml([package]
name = "fixture-cmake-installed-override"
version = "0.1.0"

[[bin]]
link-stdlib = false
name = "fixture-cmake-installed-override"
sources = ["main.cpp"]

[external-sources.fixture]
git = "https://example.invalid/lito-override-fixture.git"
commit = "0123456789abcdef0123456789abcdef01234567"

[external-dependencies.cmake.fixture]
package = "LitoOverrideFixture"
source = "fixture"
targets = [{ name = "LitoOverrideFixture::fixture" }]
)toml"_str },
        { "main.cpp"_str, R"cpp(#ifndef LITO_SYSTEM_OVERRIDE_FIXTURE
#error expected system CMake package usage
#endif

auto main() -> int {
    return 0;
}
)cpp"_str },
        { "system/lib/cmake/LitoOverrideFixture/LitoOverrideFixtureConfig.cmake"_str,
          R"cmake(set(LitoOverrideFixture_VERSION "1.0.0")
add_library(LitoOverrideFixture::fixture INTERFACE IMPORTED)
set_property(TARGET LitoOverrideFixture::fixture PROPERTY
  INTERFACE_COMPILE_DEFINITIONS LITO_SYSTEM_OVERRIDE_FIXTURE=1)
)cmake"_str },
    };
    auto project = materialize("cmake-installed-override-build"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto output  = build_root("cmake-installed-override-build"_str);
    auto request = build_request(
        project->root.as_path(), output.as_path(), strings("fixture-cmake-installed-override"_str));
    request.cmake = fixture_cmake();
    request.cmake.search_paths.push(project->root.join(PathBuf::from("system"_str).as_path()));
    request.cmake_build_overrides.entries.push(lito::dependency::CMakeBuildOverride {
        .package = "LitoOverrideFixture"_Str,
    });
    auto events      = CMakeOverrideEvents {};
    request.observer = Some(lito::BuildEventSink {
        .context = rstd::addressof(events),
        .notify  = capture_cmake_override_events,
    });

    auto summary = lito::build(request);
    if (summary.is_err()) {
        auto message = error_chain_text(summary.unwrap_err());
        rstd::test::fail_current(message.as_str(), __FILE__, __LINE__, true);
        return;
    }
    EXPECT_EQ(events.fetch, usize {});
    EXPECT_EQ(events.source_operations, usize {});
    EXPECT_TRUE(events.query_operations > usize {});
    EXPECT_EQ(summary->compiled, usize(1));

    auto lock = rstd::fs::read_to_string(
        project->root.join(PathBuf::from("lito.lock"_str).as_path()).as_path());
    ASSERT_TRUE(lock.is_ok());
    EXPECT_TRUE(lock->as_str().contains("https://example.invalid/lito-override-fixture.git"_str));
    EXPECT_TRUE(lock->as_str().contains("0123456789abcdef0123456789abcdef01234567"_str));
    EXPECT_FALSE(lock->as_str().contains("kind = \"installed\""_str));

    auto locked_contents    = lock->clone();
    request.locked          = true;
    request.sources.network = lito::source::NetworkPolicy::Offline;
    events                  = CMakeOverrideEvents {};
    auto locked             = lito::build(request);
    ASSERT_TRUE(locked.is_ok());
    EXPECT_EQ(events.fetch, usize {});
    EXPECT_EQ(events.source_operations, usize {});
    auto unchanged = rstd::fs::read_to_string(
        project->root.join(PathBuf::from("lito.lock"_str).as_path()).as_path());
    ASSERT_TRUE(unchanged.is_ok());
    EXPECT_EQ(unchanged->as_str(), locked_contents.as_str());

    request.build_directory = build_root("cmake-installed-override-missing"_str);
    request.cmake.search_paths.clear();
    events       = CMakeOverrideEvents {};
    auto missing = lito::build(request);
    ASSERT_TRUE(missing.is_err());
    auto error = error_chain_text(missing.unwrap_err());
    EXPECT_TRUE(error.as_str().contains(
        "tools.cmake.overrides.LitoOverrideFixture.source = 'installed'"_str));
    EXPECT_EQ(events.fetch, usize {});
    EXPECT_EQ(events.source_operations, usize {});
}

TEST_F(BuildCommand, CMakeGitPatchPathRunsIncrementalSourceWorkflow) {
    auto tree = cmake_package_project_tree();
    ASSERT_TRUE(tree.is_ok());
    auto source = materialize("cmake-git-patch-source"_str, *tree);
    ASSERT_TRUE(source.is_ok());
    constexpr ProjectFile files[] = {
        { "lito.toml"_str, R"toml([package]
name = "fixture-cmake-git-patch"
version = "0.1.0"

[[bin]]
link-stdlib = false
name = "fixture-cmake-git-patch"
sources = ["main.cpp"]

[external-sources.fixture]
git = "https://example.invalid/lito-cmake-git-patch.git"
commit = "0123456789abcdef0123456789abcdef01234567"

[external-dependencies.cmake.fixture]
package = "LitoFixture"
components = ["Core"]
source = "fixture"
config-directory = "lib/cmake/LitoFixture"
targets = [{ name = "LitoFixture::fixture" }]
)toml"_str },
        { "main.cpp"_str, R"cpp(int lito_fixture_value();

auto main() -> int {
    return lito_fixture_value();
}
)cpp"_str },
    };
    auto project = materialize("cmake-git-patch-build"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto output  = build_root("cmake-git-patch-build"_str);
    auto request = build_request(
        project->root.as_path(), output.as_path(), strings("fixture-cmake-git-patch"_str));
    request.cmake           = fixture_cmake();
    request.sources.network = lito::source::NetworkPolicy::Offline;
    request.sources.patches.push(lito::source::GitSourcePatch {
        .git  = "https://example.invalid/lito-cmake-git-patch.git"_Str,
        .path = source->root.clone(),
    });
    auto events      = CMakeOverrideEvents {};
    request.observer = Some(lito::BuildEventSink {
        .context = rstd::addressof(events),
        .notify  = capture_cmake_override_events,
    });

    auto first = lito::build(request);
    if (first.is_err()) {
        auto message = error_chain_text(first.unwrap_err());
        rstd::test::fail_current(message.as_str(), __FILE__, __LINE__, true);
        return;
    }
    EXPECT_TRUE(events.source_operations > usize {});
    ASSERT_EQ(first->product.artifacts.len(), usize(1));
    auto first_status = rstd::process::Command::make(
                            first->product.artifacts[usize {}].primary.path.as_path().as_os_str())
                            .status();
    ASSERT_TRUE(first_status.is_ok());
    ASSERT_TRUE(first_status->code().is_some());
    EXPECT_EQ(*first_status->code(), i32(42));

    auto implementation = source->root.join(PathBuf::from("src/fixture.cpp"_str).as_path());
    ASSERT_TRUE(rstd::fs::write_atomic(implementation.as_path(),
                                       "#include <lito_fixture.hpp>\n"
                                       "int lito_fixture_value() { return 43; }\n"_str.as_bytes())
                    .is_ok());
    events      = CMakeOverrideEvents {};
    auto second = lito::build(request);
    if (second.is_err()) {
        auto message = error_chain_text(second.unwrap_err());
        rstd::test::fail_current(message.as_str(), __FILE__, __LINE__, true);
        return;
    }
    EXPECT_TRUE(events.source_operations > usize {});
    ASSERT_EQ(second->product.artifacts.len(), usize(1));
    auto second_status = rstd::process::Command::make(
                             second->product.artifacts[usize {}].primary.path.as_path().as_os_str())
                             .status();
    ASSERT_TRUE(second_status.is_ok());
    ASSERT_TRUE(second_status->code().is_some());
    EXPECT_EQ(*second_status->code(), i32(43));
}

TEST_F(BuildCommand, DocumentationSelectsOnlyLibraryArtifacts) {
    auto tree = build_command_tree();
    ASSERT_TRUE(tree.is_ok());
    auto project = materialize("build-doc"_str, *tree);
    ASSERT_TRUE(project.is_ok());
    auto root    = project->root.clone();
    auto output  = build_root("build-doc"_str);
    auto request = build_request(root.as_path(), output.as_path(), strings("fixture-test-lib"_str));
    request.purpose              = lito::package::PackageSelectionPurpose::Documentation;
    request.result.documentation = true;
    auto summary                 = lito::build(request);
    ASSERT_TRUE(summary.is_ok());
    EXPECT_EQ(artifact_count(*summary, lito::cpp::ArtifactKind::StaticLibrary), usize(1));
    EXPECT_EQ(artifact_count(*summary, lito::cpp::ArtifactKind::Executable), usize {});
    ASSERT_FALSE(summary->documentation_units.is_empty());
    for (const auto& unit : summary->documentation_units) {
        EXPECT_EQ(unit.target.kind, lito::package::PackageTargetKind::Library);
        ASSERT_TRUE(unit.root_module.is_some());
        EXPECT_EQ(unit.root_module->as_str(), "fixture.test.lib"_str);
    }
}

TEST_F(BuildCommand, FeatureChangesInvalidateDiscoveryAndCompileCaches) {
    const ProjectFile files[] = {
        { "lito.toml"_str, R"toml([package]
name = "fixture-feature-build"
version = "0.1.0"

[lib]
name = "fixture-feature-build"
module = "fixture.feature"
archive = "fixture_feature"

[features.optional]
default = false

[[when]]
condition = "feature.optional"

[when.usage]
private-definitions = ["FIXTURE_FEATURE_CONDITION=1"]
)toml"_str },
        { "build.lua"_str,
          R"lua(local target = lito.target({kind = "lib", name = "fixture-feature-build"})
local environment = lito.target_preprocessor_environment(target)
local enabled, disabled, version = false, false, false
for _, definition in ipairs(environment.definitions) do
    if definition == "LITO_FEAT_OPTIONAL=1" then enabled = true end
    if definition == 'LITO_PKG_VERSION="0.1.0"' then version = true end
end
for _, name in ipairs(environment.undefinitions) do
    if name == "LITO_FEAT_OPTIONAL" then disabled = true end
end
assert(version and enabled ~= disabled)
lito.write({output = "identity.txt", content = environment.identity})
lito.write({output = "include/feature.h", content = "#define SCRIPT_OPTIONAL " .. (enabled and "1" or "0") .. "\n"})
lito.target_add_generated_include(target, "include")
)lua"_str },
        { "src/lib.cppm"_str, R"cpp(module;
#include "feature.h"
export module fixture.feature;
#if LITO_FEAT_OPTIONAL
export import :optional;
#endif
#if LITO_FEAT_OPTIONAL
static_assert(SCRIPT_OPTIONAL == 1);
#else
static_assert(SCRIPT_OPTIONAL == 0);
#endif
)cpp"_str },
        { "src/optional.cppm"_str, R"cpp(module;

#if LITO_FEAT_OPTIONAL
#ifndef FIXTURE_FEATURE_CONDITION
#error feature condition did not contribute to the scan context
#endif
#endif

export module fixture.feature:optional;
)cpp"_str },
    };
    auto project = materialize("feature-build"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto output  = build_root("feature-build"_str);
    auto request = build_request(
        project->root.as_path(), output.as_path(), strings("fixture-feature-build"_str));

    auto disabled = lito::build(request);
    ASSERT_TRUE(disabled.is_ok());
    EXPECT_EQ(disabled->compiled, usize(1));
    auto identity_path =
        output.join(PathBuf::from("generated/fixture-feature-build/identity.txt"_str).as_path());
    auto disabled_identity = rstd::fs::read_to_string(identity_path.as_path()).unwrap();

    request.selection.features.enabled.push("optional"_Str);
    auto enabled = lito::build(request);
    if (enabled.is_err()) {
        auto message = error_chain_text(enabled.unwrap_err());
        rstd::test::fail_current(message.as_str(), __FILE__, __LINE__, true);
        return;
    }
    EXPECT_EQ(enabled->compiled, usize(2));
    EXPECT_EQ(enabled->scanned, usize(2));
    auto enabled_identity = rstd::fs::read_to_string(identity_path.as_path()).unwrap();
    EXPECT_NE(enabled_identity.as_str(), disabled_identity.as_str());

    request.selection.features.enabled.clear();
    auto disabled_again = lito::build(request);
    if (disabled_again.is_err()) {
        auto message = error_chain_text(disabled_again.unwrap_err());
        rstd::test::fail_current(message.as_str(), __FILE__, __LINE__, true);
        return;
    }
    EXPECT_EQ(disabled_again->compiled, usize(1));
    EXPECT_EQ(rstd::fs::read_to_string(identity_path.as_path()).unwrap().as_str(),
              disabled_identity.as_str());
}

TEST_F(BuildCommand, ConditionalConflictsReportBothSources) {
    const ProjectFile definition_files[] = {
        { "lito.toml"_str, R"toml([package]
name = "fixture-condition-definition-conflict"
version = "0.1.0"

[lib]
name = "fixture-condition-definition-conflict"
module = "fixture.condition.definition_conflict"
archive = "fixture_condition_definition_conflict"

[[when]]
condition = "true"

[when.usage]
private-definitions = ["FIXTURE_CONFLICT=1"]

[[when]]
condition = "target.os == host.os"

[when.usage]
private-definitions = ["FIXTURE_CONFLICT=2"]
)toml"_str },
        { "src/lib.cppm"_str, "export module fixture.condition.definition_conflict;\n"_str },
    };
    auto definition_project = materialize("condition-definition-conflict"_str, definition_files);
    ASSERT_TRUE(definition_project.is_ok());
    auto definition_request =
        project_build_request("condition-definition-conflict"_str,
                              definition_project->root.as_path(),
                              strings("fixture-condition-definition-conflict"_str));
    auto definition_result = lito::build(definition_request);
    ASSERT_TRUE(definition_result.is_err());
    auto definition_error = error_chain_text(definition_result.unwrap_err());
    EXPECT_TRUE(definition_error.as_str().contains("condition 'true'"_str));
    EXPECT_TRUE(definition_error.as_str().contains("condition 'target.os == host.os'"_str));

    const ProjectFile scalar_files[] = {
        { "lito.toml"_str, R"toml([package]
name = "fixture-condition-scalar-conflict"
version = "0.1.0"

[lib]
name = "fixture-condition-scalar-conflict"
module = "fixture.condition.scalar_conflict"
archive = "fixture_condition_scalar_conflict"

[[when]]
condition = "true"

[when.usage]
threads = true

[[when]]
condition = "target.os == host.os"

[when.usage]
threads = false
)toml"_str },
        { "src/lib.cppm"_str, "export module fixture.condition.scalar_conflict;\n"_str },
    };
    auto scalar_project = materialize("condition-scalar-conflict"_str, scalar_files);
    ASSERT_TRUE(scalar_project.is_ok());
    auto scalar_request = project_build_request("condition-scalar-conflict"_str,
                                                scalar_project->root.as_path(),
                                                strings("fixture-condition-scalar-conflict"_str));
    auto scalar_result  = lito::build(scalar_request);
    ASSERT_TRUE(scalar_result.is_err());
    auto scalar_error = error_chain_text(scalar_result.unwrap_err());
    EXPECT_TRUE(scalar_error.as_str().contains("condition 'true'"_str));
    EXPECT_TRUE(scalar_error.as_str().contains("condition 'target.os == host.os'"_str));
}

TEST_F(BuildCommand, PackageFeatureMacrosRemainOwnedByTheirPackage) {
    const ProjectFile files[] = {
        { "lito.toml"_str, R"toml([workspace]
name = "fixture-dependency-features"
members = ["provider", "consumer"]

[workspace.package]
version = "0.1.0"

)toml"_str },
        { "provider/lito.toml"_str, R"toml([package]
name = "fixture-feature-provider"
version.workspace = true

[lib]
name = "fixture-feature-provider"
module = "fixture.feature.provider"
archive = "fixture_feature_provider"

[features.api]
default = false
)toml"_str },
        { "provider/src/lib.cppm"_str, "export module fixture.feature.provider;\n"_str },
        { "provider/src/api.cppm"_str, R"cpp(export module fixture.feature.provider.api;

export constexpr auto fixture_feature_value() -> int {
#ifdef LITO_FEAT_API
    return LITO_FEAT_API;
#else
    return 0;
#endif
}
)cpp"_str },
        { "consumer/lito.toml"_str, R"toml([package]
name = "fixture-feature-consumer"
version.workspace = true

[[bin]]
name = "fixture-feature-consumer"
link-stdlib = false
sources = ["src/main.cpp"]

[features.api]
default = false

[dependencies.fixture-feature-provider]
path = "../provider"
default-features = false
)toml"_str },
        { "consumer/src/main.cpp"_str, R"cpp(import fixture.feature.provider.api;

#ifdef LITO_FEAT_API
#error dependency feature macro escaped its package
#endif

static_assert(fixture_feature_value() == 1);

auto main() -> int {
    return fixture_feature_value() == 1 ? 0 : 1;
}
)cpp"_str },
    };
    auto project = materialize("dependency-features"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto request = project_build_request("dependency-features"_str,
                                         project->root.as_path(),
                                         strings("fixture-feature-consumer"_str));
    request.selection.features.enabled.push("fixture-feature-provider/api"_Str);
    auto result = lito::build(request);
    if (result.is_err()) {
        auto message = error_chain_text(result.unwrap_err());
        rstd::test::fail_current(message.as_str(), __FILE__, __LINE__, true);
        return;
    }
    EXPECT_EQ(artifact_count(*result, lito::cpp::ArtifactKind::StaticLibrary), usize(1));
    EXPECT_EQ(artifact_count(*result, lito::cpp::ArtifactKind::Executable), usize(1));
}

TEST_F(BuildCommand, VisibilityRemainsTargetLocalAcrossModulesAndStaticLinks) {
    const ProjectFile files[] = {
        { "lito.toml"_str, R"toml([workspace]
name = "fixture-visibility"
members = ["hidden-lib", "default-app", "default-lib", "hidden-app"]

[workspace.package]
version = "0.1.0"

[profile.visibility-lto]
inherits = "release"
lto = "thin"
)toml"_str },
        { "hidden-lib/lito.toml"_str, R"toml([package]
name = "fixture-hidden-lib"
version.workspace = true

[lib]
name = "fixture-hidden-lib"
module = "fixture.visibility.hidden"
archive = "fixture_hidden_lib"

[usage]
options = ["-fvisibility=hidden"]
)toml"_str },
        { "hidden-lib/src/lib.cppm"_str, R"cpp(export module fixture.visibility.hidden;

export extern "C" auto fixture_hidden_symbol() -> int {
    return 21;
}

export extern "C" __attribute__((visibility("default")))
auto fixture_explicit_public_symbol() -> int {
    return 21;
}
)cpp"_str },
        { "default-app/lito.toml"_str, R"toml([package]
name = "fixture-default-app"
version.workspace = true

[[bin]]
name = "fixture-default-app"
link-stdlib = false
sources = ["src/main.cpp"]

[usage]
options = ["-fvisibility=default"]

[dependencies.fixture-hidden-lib]
path = "../hidden-lib"
)toml"_str },
        { "default-app/src/main.cpp"_str, R"cpp(import fixture.visibility.hidden;

auto main() -> int {
    return fixture_hidden_symbol() + fixture_explicit_public_symbol() == 42 ? 0 : 1;
}
)cpp"_str },
        { "default-lib/lito.toml"_str, R"toml([package]
name = "fixture-default-lib"
version.workspace = true

[lib]
name = "fixture-default-lib"
module = "fixture.visibility.public_"
archive = "fixture_default_lib"

[usage]
options = ["-fvisibility=default"]
)toml"_str },
        { "default-lib/src/lib.cppm"_str, R"cpp(export module fixture.visibility.public_;

export extern "C" auto fixture_default_symbol() -> int {
    return 42;
}
)cpp"_str },
        { "hidden-app/lito.toml"_str, R"toml([package]
name = "fixture-hidden-app"
version.workspace = true

[[bin]]
name = "fixture-hidden-app"
link-stdlib = false
sources = ["src/main.cpp"]

[dependencies.fixture-default-lib]
path = "../default-lib"
)toml"_str },
        { "hidden-app/src/main.cpp"_str, R"cpp(import fixture.visibility.public_;

auto main() -> int {
    return fixture_default_symbol() == 42 ? 0 : 1;
}
)cpp"_str },
    };
    auto project = materialize("visibility"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto request =
        project_build_request("visibility"_str,
                              project->root.as_path(),
                              strings("fixture-default-app"_str, "fixture-hidden-app"_str));
    auto result = lito::build(request);
    if (result.is_err()) {
        auto message = error_chain_text(result.unwrap_err());
        rstd::test::fail_current(message.as_str(), __FILE__, __LINE__, true);
        return;
    }
    EXPECT_EQ(artifact_count(*result, lito::cpp::ArtifactKind::StaticLibrary), usize(2));
    EXPECT_EQ(artifact_count(*result, lito::cpp::ArtifactKind::Executable), usize(2));

#if RSTD_OS_LINUX
    for (const auto& artifact : result->product.artifacts) {
        if (artifact.kind != lito::cpp::ArtifactKind::StaticLibrary) continue;
        auto command = rstd::process::Command::make("/nix/opt/llvm/22/bin/llvm-readelf"_str);
        command.arg("--symbols"_str).arg(artifact.primary.path.as_path().as_os_str());
        auto output = command.output();
        ASSERT_TRUE(output.is_ok());
        ASSERT_TRUE(output->status.success());
        auto text = String::from_utf8(rstd::move(output->stdout_buf));
        ASSERT_TRUE(text.is_ok());
        if (artifact.target.package.as_str() == "fixture-hidden-lib"_str) {
            EXPECT_TRUE(text->as_str().contains("HIDDEN"_str));
            EXPECT_TRUE(text->as_str().contains("fixture_hidden_symbol"_str));
            EXPECT_TRUE(text->as_str().contains("DEFAULT"_str));
            EXPECT_TRUE(text->as_str().contains("fixture_explicit_public_symbol"_str));
        } else if (artifact.target.package.as_str() == "fixture-default-lib"_str) {
            EXPECT_TRUE(text->as_str().contains("DEFAULT"_str));
            EXPECT_TRUE(text->as_str().contains("fixture_default_symbol"_str));
        }
    }
#endif

    auto hidden_manifest = project->root.join(PathBuf::from("hidden-lib/lito.toml"_str).as_path());
    auto changed         = rstd::fs::write(hidden_manifest.as_path(),
                                           R"toml([package]
name = "fixture-hidden-lib"
version.workspace = true

[lib]
name = "fixture-hidden-lib"
module = "fixture.visibility.hidden"
archive = "fixture_hidden_lib"

[usage]
options = ["-fvisibility=default"]
)toml"_str.as_bytes());
    ASSERT_TRUE(changed.is_ok());
    auto rebuilt = lito::build(request);
    ASSERT_TRUE(rebuilt.is_ok());
    EXPECT_EQ(rebuilt->frontend.persistent_scan_hits, usize(4));
    EXPECT_EQ(rebuilt->frontend.persistent_scan_misses, usize {});
    EXPECT_EQ(rebuilt->frontend.analyze_builds, usize {});
    EXPECT_TRUE(rebuilt->compiled > usize {});

    auto lto_request =
        project_build_request("visibility-lto"_str,
                              project->root.as_path(),
                              strings("fixture-default-app"_str, "fixture-hidden-app"_str),
                              build_profile("visibility-lto"_str));
    auto lto = lito::build(lto_request);
    ASSERT_TRUE(lto.is_ok());
    EXPECT_EQ(artifact_count(*lto, lito::cpp::ArtifactKind::StaticLibrary), usize(2));
    EXPECT_EQ(artifact_count(*lto, lito::cpp::ArtifactKind::Executable), usize(2));
}

TEST_F(BuildCommand, DependencyConditionsChangeImportsAndCachedBuildInputs) {
    const ProjectFile files[] = {
        { "lito.toml"_str, R"toml([package]
name = "fixture-condition-root"
version = "0.1.0"
[lib]
name = "fixture-condition-root"
archive = "fixture-condition-root"
module = "fixture.condition.root"
[features.extra]
default = false
[dependencies]
fixture-condition-extra = { path = "extra", pub = true, condition = 'feature.extra && profile.name == "debug"' }
)toml"_str },
        { "src/lib.cppm"_str, R"cpp(export module fixture.condition.root;
#if LITO_FEAT_EXTRA
export import fixture.condition.extra;
#endif
)cpp"_str },
        { "extra/lito.toml"_str, R"toml([package]
name = "fixture-condition-extra"
version = "0.1.0"
[lib]
name = "fixture-condition-extra"
archive = "fixture-condition-extra"
module = "fixture.condition.extra"
)toml"_str },
        { "extra/src/lib.cppm"_str, "export module fixture.condition.extra;\n"_str },
    };
    auto project = materialize("dependency-condition-build"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto output  = build_root("dependency-condition-build"_str);
    auto request = build_request(
        project->root.as_path(), output.as_path(), strings("fixture-condition-root"_str));
    auto disabled = lito::build(request);
    if (disabled.is_err()) {
        auto message = error_chain_text(disabled.unwrap_err());
        rstd::test::fail_current(message.as_str(), __FILE__, __LINE__, true);
        return;
    }
    EXPECT_EQ(disabled->compiled, usize(1));
    request.locked = true;
    request.selection.features.enabled.push("extra"_Str);
    auto enabled = lito::build(request);
    if (enabled.is_err()) {
        auto message = error_chain_text(enabled.unwrap_err());
        rstd::test::fail_current(message.as_str(), __FILE__, __LINE__, true);
        return;
    }
    EXPECT_EQ(enabled->compiled, usize(2));
    auto cached = lito::build(request);
    if (cached.is_err()) {
        auto message = error_chain_text(cached.unwrap_err());
        rstd::test::fail_current(message.as_str(), __FILE__, __LINE__, true);
        return;
    }
    EXPECT_EQ(cached->compiled, usize {});
    request.selection.features.enabled.clear();
    auto disabled_again = lito::build(request);
    if (disabled_again.is_err()) {
        auto message = error_chain_text(disabled_again.unwrap_err());
        rstd::test::fail_current(message.as_str(), __FILE__, __LINE__, true);
        return;
    }
    EXPECT_EQ(disabled_again->compiled, usize(1));
}

TEST_F(BuildCommand, InactiveDependencyDoesNotExecuteBuildScript) {
    const ProjectFile files[] = {
        { "lito.toml"_str, R"toml([package]
name = "fixture-condition-script-root"
version = "0.1.0"
[lib]
name = "fixture-condition-script-root"
archive = "fixture-condition-script-root"
module = "fixture.condition.script_root"
[features.extra]
default = false
[dependencies]
fixture-condition-script-extra = { path = "extra", condition = "feature.extra" }
)toml"_str },
        { "src/lib.cppm"_str, "export module fixture.condition.script_root;\n"_str },
        { "extra/lito.toml"_str, R"toml([package]
name = "fixture-condition-script-extra"
version = "0.1.0"
[lib]
name = "fixture-condition-script-extra"
archive = "fixture-condition-script-extra"
module = "fixture.condition.script_extra"
)toml"_str },
        { "extra/src/lib.cppm"_str, "export module fixture.condition.script_extra;\n"_str },
        { "extra/build.lua"_str, "error('condition dependency build script executed')\n"_str },
    };
    auto project = materialize("dependency-condition-script"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto output  = build_root("dependency-condition-script"_str);
    auto request = build_request(
        project->root.as_path(), output.as_path(), strings("fixture-condition-script-root"_str));
    auto disabled = lito::build(request);
    if (disabled.is_err()) {
        auto message = error_chain_text(disabled.unwrap_err());
        rstd::test::fail_current(message.as_str(), __FILE__, __LINE__, true);
        return;
    }
    request.selection.features.enabled.push("extra"_Str);
    auto enabled = lito::build(request);
    ASSERT_TRUE(enabled.is_err());
    EXPECT_TRUE(error_chain_text(enabled.unwrap_err())
                    .as_str()
                    .contains("condition dependency build script executed"_str));
}

TEST_F(BuildCommand, DependencyConditionsControlScriptRequireVisibility) {
    const ProjectFile files[] = {
        { "lito.toml"_str, R"toml([package]
name = "fixture-script-condition"
version = "0.1.0"
[lib]
name = "fixture-script-condition"
archive = "fixture-script-condition"
module = "fixture.script.condition"
[features.helper]
default = false
[dependencies]
fixture-condition-helper = { path = "helper", condition = "feature.helper" }
)toml"_str },
        { "src/lib.cppm"_str, "export module fixture.script.condition;\n"_str },
        { "build.lua"_str, "assert(require('@fixture.condition.helper').value == 42)\n"_str },
        { "helper/lito.toml"_str, R"toml([package]
name = "fixture-condition-helper"
version = "0.1.0"
[script]
supports = ["build"]
)toml"_str },
        { "helper/lib.lua"_str, "return { value = 42 }\n"_str },
    };
    auto project = materialize("script-condition"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto output  = build_root("script-condition"_str);
    auto request = build_request(
        project->root.as_path(), output.as_path(), strings("fixture-script-condition"_str));
    auto disabled = lito::build(request);
    ASSERT_TRUE(disabled.is_err());
    request.selection.features.enabled.push("helper"_Str);
    auto enabled = lito::build(request);
    if (enabled.is_err()) {
        auto message = error_chain_text(enabled.unwrap_err());
        rstd::test::fail_current(message.as_str(), __FILE__, __LINE__, true);
        return;
    }
    request.selection.features.enabled.clear();
    auto disabled_again = lito::build(request);
    EXPECT_TRUE(disabled_again.is_err());
}

TEST_F(BuildCommand, BuildsAndReusesBuildScriptOnlyPackage) {
    const ProjectFile files[] = {
        { "lito.toml"_str, "[package]\nname = \"web-assets\"\nversion = \"0.1.0\"\n"_str },
        { "input.txt"_str, "built asset\n"_str },
        { "build.lua"_str,
          R"lua(lito.configure_file({input="input.txt", output="site/index.html", values={}}))lua"_str },
    };
    auto project = materialize("web-assets"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto request = build_request(project->root.as_path(),
                                 build_root("web-assets"_str).as_path(),
                                 Vec<String>::make(),
                                 build_profile("release"_str));
    auto built   = lito::build(request);
    ASSERT_TRUE(built.is_ok()) << (built.is_err() ? rstd::format("{}", built.unwrap_err())
                                                  : String::make());
    EXPECT_TRUE(built->product.artifacts.is_empty());
    ASSERT_EQ(built->script.files.len(), usize(1));
    auto contents = rstd::fs::read_to_string(built->script.files[usize()].output.as_path());
    ASSERT_TRUE(contents.is_ok());
    EXPECT_EQ(contents->as_str(), "built asset\n"_str);
    auto report = lito::build_output::render(built->product, built->script);
    ASSERT_TRUE(report.is_ok());
    EXPECT_TRUE(report->as_str().contains("web-assets"_str));
    EXPECT_TRUE(report->as_str().contains("generated-packages"_str));
    auto reused = lito::build(request);
    ASSERT_TRUE(reused.is_ok());
    EXPECT_EQ(reused->script.unchanged, usize(1));
}

TEST_F(BuildCommand, ReportsWorkspaceGeneratedPackagesOnBuildAndReuse) {
    const ProjectFile files[] = {
        { "lito.toml"_str, R"toml([workspace]
name = "workspace-output-report"
members = ["alpha", "beta", "empty"]
)toml"_str },
        { "build.lua"_str, R"lua(
lito.configure_file({package="alpha-assets", input="input.txt", output="site/index.html", values={}})
lito.write({package="beta-assets", output="site/main.js", content="workspace script\n"})
)lua"_str },
        { "alpha/lito.toml"_str, "[package]\nname = \"alpha-assets\"\nversion = \"0.1.0\"\n"_str },
        { "alpha/input.txt"_str, "workspace asset\n"_str },
        { "alpha/build.lua"_str,
          R"lua(lito.configure_file({input="input.txt", output="extra.txt", values={}}))lua"_str },
        { "beta/lito.toml"_str, "[package]\nname = \"beta-assets\"\nversion = \"0.1.0\"\n"_str },
        { "beta/build.lua"_str, "return\n"_str },
        { "empty/lito.toml"_str, "[package]\nname = \"empty-assets\"\nversion = \"0.1.0\"\n"_str },
        { "empty/build.lua"_str, "return\n"_str },
    };
    auto project = materialize("workspace-output-report"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto request = build_request(project->root.as_path(),
                                 build_root("workspace-output-report"_str).as_path(),
                                 Vec<String>::make(),
                                 build_profile("release"_str));
    auto built   = lito::build(request);
    if (built.is_err()) {
        auto message = error_chain_text(rstd::move(built).unwrap_err());
        rstd::test::fail_current(message.as_str(), __FILE__, __LINE__, true);
        return;
    }
    ASSERT_EQ(built->script.generated_packages.len(), usize(2));
    ASSERT_EQ(built->script.executions.len(), usize(4));
    EXPECT_TRUE(built->script.executions[usize {}].package.is_none());
    const auto& alpha = built->script.generated_packages[usize {}];
    const auto& beta  = built->script.generated_packages[usize(1)];
    EXPECT_EQ(alpha.package.as_str(), "alpha-assets"_str);
    EXPECT_EQ(beta.package.as_str(), "beta-assets"_str);
    auto html = rstd::fs::read_to_string(
        alpha.directory.join(PathBuf::from("site/index.html"_str).as_path()).as_path());
    auto js = rstd::fs::read_to_string(
        beta.directory.join(PathBuf::from("site/main.js"_str).as_path()).as_path());
    ASSERT_TRUE(html.is_ok());
    ASSERT_TRUE(js.is_ok());
    EXPECT_EQ(html->as_str(), "workspace asset\n"_str);
    EXPECT_EQ(js->as_str(), "workspace script\n"_str);
    auto report = lito::build_output::render(built->product, built->script);
    ASSERT_TRUE(report.is_ok());
    auto        document = rstd::json::from_str(report->as_str()).unwrap();
    const auto& packages = *document["generated-packages"_str].as_array().unwrap();
    ASSERT_EQ(packages.len(), usize(2));
    EXPECT_EQ(packages[usize {}]["package"_str].as_str().unwrap(), "alpha-assets"_str);
    EXPECT_EQ(packages[usize(1)]["package"_str].as_str().unwrap(), "beta-assets"_str);
    EXPECT_EQ(packages[usize {}]["directory"_str].as_str().unwrap(),
              alpha.directory.as_path().to_str().unwrap());
    EXPECT_EQ(packages[usize(1)]["directory"_str].as_str().unwrap(),
              beta.directory.as_path().to_str().unwrap());
    auto reused = lito::build(request);
    ASSERT_TRUE(reused.is_ok());
    EXPECT_EQ(reused->script.unchanged, usize(2));
    auto repeated = lito::build_output::render(reused->product, reused->script);
    ASSERT_TRUE(repeated.is_ok());
    EXPECT_EQ(repeated->as_str(), report->as_str());
}

TEST_F(BuildCommand, CompilerPluginDependencyChangesInvalidateConsumers) {
    const ProjectFile files[] = {
        { "lito.toml"_str, R"toml([package]
name = "plugin-consumer"
version = "0.1.0"
[lib]
name = "plugin-consumer"
archive = "plugin-consumer"
module = "plugin.consumer"
sources = ["lib.cppm", "marked.cpp"]
[dependencies.marker_plugin]
path = "plugin"
[dependencies.marker-support]
path = "support"
[profile.base]
exceptions = false
rtti = false
)toml"_str },
        { "lib.cppm"_str, "export module plugin.consumer;\nimport marker.support;\n"_str },
        { "marked.cpp"_str, "[[marker_plugin::required]] int marked;\n"_str },
        { "plugin/lito.toml"_str, R"toml([package]
name = "marker_plugin"
version = "0.1.0"
[plugin]
module = "marker.plugin"
sources = ["lib.cppm", "plugin.cpp"]
attribute-only = true
[dependencies.marker-support]
path = "../support"
)toml"_str },
        { "plugin/lib.cppm"_str, "export module marker.plugin;\n"_str },
        { "support/lito.toml"_str, R"toml([package]
name = "marker-support"
version = "0.1.0"
[lib]
name = "marker-support"
archive = "marker-support"
llvm-dev = true
module = "marker.support"
sources = ["lib.cppm", "value.cpp"]
[dependencies.marker-generator]
path = "../generator"
usage = "tool"
)toml"_str },
        { "support/lib.cppm"_str,
          "export module marker.support;\nexport import :generated;\nexport bool marker_support_enabled();\n"_str },
        { "support/value.cpp"_str,
          "module;\n#include <llvm/Config/llvm-config.h>\nmodule marker.support;\nbool marker_support_enabled() { return generated_value != 0 && LLVM_VERSION_MAJOR > 0; }\n"_str },
        { "generator/lito.toml"_str, R"toml([package]
name = "marker-generator"
version = "0.1.0"
[[bin]]
name = "marker-generator"
host-tool = true
link-stdlib = false
sources = ["main.cpp"]
)toml"_str },
        { "generator/main.cpp"_str, R"cpp(#include <stdio.h>
int main(int argc, char** argv) {
    if (argc != 2) return 1;
    auto* source = fopen(argv[1], "wb");
    if (!source) return 2;
    if (fputs("export module marker.support:generated;\nexport constexpr int generated_value = 1;\n", source) < 0 || fclose(source)) return 3;
    return 0;
}
)cpp"_str },
        { "support/build.lua"_str,
          R"lua(local target = lito.target({ kind = "lib", name = "marker-support" })
local tool = lito.host_tool(target, "marker-generator", "marker-generator")
local result = lito.run({
  tool = tool,
  cwd = ".",
  args = { "@OUTPUT:1@" },
  inputs = { "lib.cppm" },
  outputs = { "generated.cppm" },
})
lito.target_add_generated_source(target, result.outputs[1])
)lua"_str },
        { "plugin/plugin.cpp"_str, R"cpp(
#include <clang/AST/ASTConsumer.h>
#include <clang/Frontend/CompilerInstance.h>
#include <clang/Frontend/FrontendPluginRegistry.h>
#include <clang/Sema/ParsedAttr.h>
#include <clang/Sema/Sema.h>
import lito.plugin;
import marker.support;
static_assert(lito::plugin::llvm_version_major == LLVM_VERSION_MAJOR);
class MarkerAttribute final : public clang::ParsedAttrInfo {
public:
    MarkerAttribute() {
        static constexpr Spelling spellings[] {{clang::ParsedAttr::AS_CXX11,"marker_plugin::required"}};
        Spellings = spellings;
    }
    AttrHandling handleDeclAttribute(clang::Sema&,clang::Decl*,const clang::ParsedAttr&) const override { return AttributeApplied; }
};
class MarkerPlugin final : public clang::PluginASTAction {
public:
    std::unique_ptr<clang::ASTConsumer> CreateASTConsumer(clang::CompilerInstance& compiler,llvm::StringRef) override {
        if (!marker_support_enabled()) {
            auto& diagnostics = compiler.getDiagnostics();
            lito::plugin::report_error(diagnostics, {}, "marker support changed");
        }
        return std::make_unique<clang::ASTConsumer>();
    }
    bool ParseArgs(const clang::CompilerInstance&,const std::vector<std::string>&) override { return true; }
    ActionType getActionType() override { return AddBeforeMainAction; }
};
static clang::ParsedAttrInfoRegistry::Add<MarkerAttribute> attribute("marker_plugin_required","test attribute");
static clang::FrontendPluginRegistry::Add<MarkerPlugin> plugin("marker_plugin","test plugin");
)cpp"_str }
    };
    auto project = materialize("plugin-dependency-change"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto request = build_request(project->root.as_path(),
                                 build_root("plugin-dependency-change"_str).as_path(),
                                 Vec<String>::make());
    use_plugin_sdk(request.sources);
    auto cold = lito::build(request);
    if (cold.is_err())
        rstd::test::fail_current(
            error_chain_text(cold.unwrap_err()).as_str(), __FILE__, __LINE__, false);
    ASSERT_TRUE(cold.is_ok());
    EXPECT_FALSE(rstd::fs::exists(build_root("plugin-dependency-change"_str)
                                      .join(PathBuf::from("plugin-host"_str).as_path())
                                      .as_path())
                     .unwrap_or(false));
    auto warm = lito::build(request);
    ASSERT_TRUE(warm.is_ok());
    EXPECT_EQ(warm->compiled, usize {});
    auto tool_source = project->root.join(PathBuf::from("generator/main.cpp"_str).as_path());
    auto contents    = rstd::fs::read_to_string(tool_source.as_path()).unwrap();
    auto marker      = contents.as_str().find("generated_value = 1"_str).unwrap();
    contents.replace_range(marker, marker + usize(19), "generated_value = 2"_str);
    ASSERT_TRUE(rstd::fs::write_atomic(tool_source.as_path(), contents->as_bytes()).is_ok());
    auto regenerated = lito::build(request);
    if (regenerated.is_err())
        rstd::test::fail_current(
            error_chain_text(regenerated.unwrap_err()).as_str(), __FILE__, __LINE__, false);
    ASSERT_TRUE(regenerated.is_ok());
    const auto sources = strings("generated/marker-support/generated.cppm"_str);
    for (const auto& relative : sources) {
        auto generated = build_root("plugin-dependency-change"_str)
                             .join(PathBuf::from(relative.as_str()).as_path());
        auto text      = rstd::fs::read_to_string(generated.as_path());
        ASSERT_TRUE(text.is_ok());
        EXPECT_TRUE(text->as_str().contains("generated_value = 2"_str));
    }
    auto implementation = project->root.join(PathBuf::from("support/value.cpp"_str).as_path());
    ASSERT_TRUE(rstd::fs::write(
                    implementation.as_path(),
                    "module marker.support;\nbool marker_support_enabled() { return false; }\n"_str
                        .as_bytes())
                    .is_ok());
    auto changed = lito::build(request);
    ASSERT_TRUE(changed.is_err());
    EXPECT_TRUE(
        error_chain_text(changed.unwrap_err()).as_str().contains("marker support changed"_str));
}

TEST_F(BuildCommand, AttributeOnlyPluginsSelectCompileUnitsAndReuseScanFacts) {
    const ProjectFile files[] = {
        { "lito.toml"_str, R"toml([package]
name = "attribute-consumer"
version = "0.1.0"
[lib]
name = "attribute-consumer"
archive = "attribute-consumer"
module = "attribute.consumer"
sources = ["lib.cppm", "main_attr.cpp", "header_attr.cpp", "using_attr.cpp", "plain.cpp"]
[dependencies.marker_plugin]
path = "plugin"
[dependencies.marker-generator]
path = "generator"
usage = "tool"
[usage]
options = ["-Werror=unknown-attributes"]
)toml"_str },
        { "build.lua"_str,
          R"lua(local target = lito.target({ kind = "lib", name = "attribute-consumer" })
local tool = lito.host_tool(target, "marker-generator", "marker-generator")
lito.run({ tool = tool, cwd = ".", args = { "@OUTPUT:1@" }, inputs = { "lib.cppm" }, outputs = { "generated.txt" } })
)lua"_str },
        { "generator/lito.toml"_str, R"toml([package]
name = "marker-generator"
version = "0.1.0"
[[bin]]
name = "marker-generator"
host-tool = true
link-stdlib = false
sources = ["main.cpp"]
[dependencies.marker_plugin]
path = "../plugin"
[usage]
options = ["-Werror=unknown-attributes"]
)toml"_str },
        { "generator/main.cpp"_str, R"cpp(#include <stdio.h>
[[marker_plugin::required]] int marker;
int main(int argc, char** argv) {
    if (argc != 2) return 1;
    auto* output = fopen(argv[1], "wb");
    if (!output) return 2;
    return fputs("generated\n", output) < 0 || fclose(output) ? 3 : 0;
}
)cpp"_str },
        { "lib.cppm"_str, "export module attribute.consumer;\n"_str },
        { "main_attr.cpp"_str,
          "#define MARK [[marker_plugin::required]]\nMARK int main_attr;\n"_str },
        { "marked.hpp"_str, "[[marker_plugin::required]] int header_attr;\n"_str },
        { "header_attr.cpp"_str, "#include \"marked.hpp\"\n"_str },
        { "using_attr.cpp"_str, "[[using marker_plugin: required]] int using_attr;\n"_str },
        { "plain.cpp"_str, "int plain;\n"_str },
        { "plugin/lito.toml"_str, R"toml([package]
name = "marker_plugin"
version = "0.1.0"
[plugin]
module = "marker.plugin"
sources = ["lib.cppm", "plugin.cpp"]
attribute-only = true
)toml"_str },
        { "plugin/lib.cppm"_str, "export module marker.plugin;\n"_str },
        { "plugin/plugin.cpp"_str, R"cpp(
#include <clang/AST/ASTConsumer.h>
#include <clang/Frontend/CompilerInstance.h>
#include <clang/Frontend/FrontendPluginRegistry.h>
#include <clang/Sema/ParsedAttr.h>
#include <clang/Sema/Sema.h>

class MarkerAttribute final : public clang::ParsedAttrInfo {
public:
    MarkerAttribute() {
        static constexpr Spelling spellings[] = {
            { clang::ParsedAttr::AS_CXX11, "marker_plugin::required" },
            { clang::ParsedAttr::AS_CXX11, "ui::required" },
        };
        Spellings = spellings;
    }
    auto handleDeclAttribute(clang::Sema&, clang::Decl*, const clang::ParsedAttr&) const
        -> AttrHandling override {
        return AttributeApplied;
    }
};

class MarkerPlugin final : public clang::PluginASTAction {
public:
    auto CreateASTConsumer(clang::CompilerInstance& compiler, llvm::StringRef)
        -> std::unique_ptr<clang::ASTConsumer> override {
        if (compiler.getFrontendOpts().Inputs.front().getFile().ends_with("plain.cpp")) {
            auto& diagnostics = compiler.getDiagnostics();
            auto id = diagnostics.getCustomDiagID(clang::DiagnosticsEngine::Error,
                                                    "marker_plugin loaded for plain.cpp");
            diagnostics.Report(id);
        }
        return std::make_unique<clang::ASTConsumer>();
    }
    auto ParseArgs(const clang::CompilerInstance&, const std::vector<std::string>&)
        -> bool override { return true; }
    auto getActionType() -> ActionType override { return AddBeforeMainAction; }
};

static clang::ParsedAttrInfoRegistry::Add<MarkerAttribute>
    attribute("marker_plugin_required", "test attribute");
static clang::FrontendPluginRegistry::Add<MarkerPlugin>
    plugin("marker_plugin", "test plugin");
)cpp"_str },
    };
    auto project = materialize("attribute-plugin-selection"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto request = build_request(project->root.as_path(),
                                 build_root("attribute-plugin-selection"_str).as_path(),
                                 Vec<String>::make());
    use_plugin_sdk(request.sources);
    auto build_ok = [&]() {
        auto built = lito::build(request);
        if (built.is_err()) {
            rstd::test::fail_current(
                error_chain_text(built.unwrap_err()).as_str(), __FILE__, __LINE__, false);
        }
        return built;
    };
    auto cold = build_ok();
    ASSERT_TRUE(cold.is_ok());
    EXPECT_EQ(cold->compiler_plugins.len(), usize(1));
    auto commands = rstd::fs::read_to_string(cold->compilation_database.as_path()).unwrap();
    auto database = rstd::json::from_str(commands.as_str()).unwrap();
    for (const auto& entry : *database.as_array().unwrap()) {
        auto source = entry["file"_str].as_str().unwrap();
        if (! source.ends_with("main_attr.cpp"_str) && ! source.ends_with("plain.cpp"_str))
            continue;
        auto loaded = false;
        for (const auto& argument : *entry["arguments"_str].as_array().unwrap())
            if (argument.as_str().unwrap().starts_with("-fplugin="_str)) loaded = true;
        EXPECT_EQ(loaded, source.ends_with("main_attr.cpp"_str));
    }
    EXPECT_FALSE(rstd::fs::exists(build_root("attribute-plugin-selection"_str)
                                      .join(PathBuf::from("plugin-host"_str).as_path())
                                      .as_path())
                     .unwrap());
    auto warm = build_ok();
    ASSERT_TRUE(warm.is_ok());
    EXPECT_EQ(warm->compiled, usize {});
    EXPECT_TRUE(warm->frontend.persistent_scan_hits > usize {});

    EXPECT_EQ(rstd::fs::read_to_string(warm->compilation_database.as_path()).unwrap(), commands);
    auto plain = project->root.join(PathBuf::from("plain.cpp"_str).as_path());
    ASSERT_TRUE(rstd::fs::write(plain.as_path(), "int plain = 1;\n"_str.as_bytes()).is_ok());
    auto cached_selection = build_ok();
    ASSERT_TRUE(cached_selection.is_ok());
    EXPECT_EQ(cached_selection->compiled, usize(1));

    ASSERT_TRUE(rstd::fs::write(plain.as_path(),
                                "[[using marker_plugin: required]] int plain;\n"_str.as_bytes())
                    .is_ok());
    auto now_required = lito::build(request);
    ASSERT_TRUE(now_required.is_err());
    EXPECT_TRUE(error_chain_text(now_required.unwrap_err())
                    .as_str()
                    .contains("marker_plugin loaded for plain.cpp"_str));

    auto plugin_manifest = project->root.join(PathBuf::from("plugin/lito.toml"_str).as_path());
    auto contents        = rstd::fs::read_to_string(plugin_manifest.as_path());
    ASSERT_TRUE(contents.is_ok());
    auto prefix = contents->as_str().strip_suffix("attribute-only = true\n"_str);
    ASSERT_TRUE(prefix.is_some());
    auto delegated = contents->clone();
    delegated.push_str("attributes = [\"marker_plugin::required\", \"ui::required\"]\n"_str);
    ASSERT_TRUE(rstd::fs::write(plugin_manifest.as_path(), delegated.as_str().as_bytes()).is_ok());
    ASSERT_TRUE(
        rstd::fs::write(plain.as_path(), "[[using ui: required]] int plain;\n"_str.as_bytes())
            .is_ok());
    auto delegated_required = lito::build(request);
    ASSERT_TRUE(delegated_required.is_err());
    EXPECT_TRUE(error_chain_text(delegated_required.unwrap_err())
                    .as_str()
                    .contains("marker_plugin loaded for plain.cpp"_str));

    auto always = String::make(*prefix);
    always.push_str("attribute-only = false\n"_str);
    ASSERT_TRUE(rstd::fs::write(plugin_manifest.as_path(), always.as_str().as_bytes()).is_ok());
    ASSERT_TRUE(rstd::fs::write(plain.as_path(), "int plain;\n"_str.as_bytes()).is_ok());
    auto default_loaded = lito::build(request);
    ASSERT_TRUE(default_loaded.is_err());
    EXPECT_TRUE(error_chain_text(default_loaded.unwrap_err())
                    .as_str()
                    .contains("marker_plugin loaded for plain.cpp"_str));
}

TEST_F(BuildCommand, CompilerPluginStandardModulesCompleteOnce) {
    const ref<str> names[] { "std"_str, "std.compat"_str };
    for (auto logical_name : names) {
        auto              name    = rstd::format("plugin-{}-completion", logical_name);
        auto              source  = rstd::format(R"cpp(export module std_plugin;
import {};
export auto value() -> int {{ return std::vector<int>{{42}}.front(); }}
)cpp",
                                                 logical_name);
        const ProjectFile files[] = {
            { "lito.toml"_str, R"toml([package]
name = "std_plugin"
version = "0.1.0"
standard = "c++23"
[plugin]
module = "std_plugin"
sources = ["plugin.cppm"]
)toml"_str },
            { "plugin.cppm"_str, source.as_str() },
        };
        auto project = materialize(name.as_str(), files);
        ASSERT_TRUE(project.is_ok());
        auto request = build_request(
            project->root.as_path(), build_root(name.as_str()).as_path(), Vec<String>::make());
        use_plugin_sdk(request.sources);
        struct Events {
            usize compiled {};
            usize reused {};
        } events;
        request.observer = Some(lito::BuildEventSink {
            .context = rstd::addressof(events),
            .notify =
                [](void* raw, const lito::BuildEvent& event) noexcept {
                    if (! event.target.starts_with("standard-library::"_str)) return;
                    auto& counts = *static_cast<Events*>(raw);
                    if (event.kind == lito::BuildEventKind::Compile) ++counts.compiled;
                    if (event.kind == lito::BuildEventKind::Reuse) ++counts.reused;
                },
        });
        auto cold        = lito::build(request);
        if (cold.is_err()) {
            auto message = error_chain_text(cold.unwrap_err());
            if (message.as_str().contains("has no module manifest"_str)) {
                GTEST_SKIP() << message.as_str();
            }
            rstd::test::fail_current(message.as_str(), __FILE__, __LINE__, true);
            return;
        }
        auto expected = logical_name == "std"_str ? usize(1) : usize(2);
        EXPECT_EQ(events.compiled, expected);
        EXPECT_EQ(events.reused, usize {});
        events    = {};
        auto warm = lito::build(request);
        ASSERT_TRUE(warm.is_ok());
        EXPECT_EQ(events.compiled, usize {});
        EXPECT_EQ(events.reused, expected);
        source.push_str("export int changed() { return 7; }\n"_str);
        ASSERT_TRUE(rstd::fs::write(
                        project->root.join(PathBuf::from("plugin.cppm"_str).as_path()).as_path(),
                        source.as_str().as_bytes())
                        .is_ok());
        events       = {};
        auto changed = lito::build(request);
        ASSERT_TRUE(changed.is_ok());
        EXPECT_EQ(events.compiled, usize {});
        EXPECT_EQ(events.reused, expected);
    }
}
