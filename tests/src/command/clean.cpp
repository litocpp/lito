#include <rstd/test/gtest.hpp>

import rstd;
import rstd.test;
import lito.driver;
import lito.test.support;

using namespace rstd::prelude;
using namespace rstd::literals;
using PathBuf = rstd::path::PathBuf;
using namespace lito_test;

class CleanCommand : public ProjectFixture {};

auto create_clean_file(ref<rstd::path::Path> root, ref<str> relative) -> bool {
    auto path    = PathBuf::from(root).join(PathBuf::from(relative).as_path());
    auto parent  = path.as_path().parent().unwrap();
    auto created = rstd::fs::create_dir_all(parent);
    if (created.is_err()) return false;
    return rstd::fs::write(path.as_path(), "output"_str.as_bytes()).is_ok();
}

TEST_F(CleanCommand, RemovesAllDefaultBuildProfiles) {
    auto project = source_root("clean-all"_str);
    ASSERT_TRUE(rstd::fs::create_dir(project.as_path()).is_ok());
    ASSERT_TRUE(create_clean_file(project.as_path(), "build/debug/debug.o"_str));
    ASSERT_TRUE(create_clean_file(project.as_path(), "build/release/release.o"_str));

    auto result = lito::clean(lito::CleanRequest {
        .root   = project.clone(),
        .target = lito::CleanTarget::All(),
    });
    ASSERT_TRUE(result.is_ok());
    EXPECT_TRUE(result->removed);
    EXPECT_FALSE(
        rstd::fs::exists(project.join(PathBuf::from("build"_str).as_path()).as_path()).unwrap());
}

TEST_F(CleanCommand, RemovesOnlySelectedDefaultProfile) {
    auto project = source_root("clean-profile"_str);
    ASSERT_TRUE(rstd::fs::create_dir(project.as_path()).is_ok());
    ASSERT_TRUE(create_clean_file(project.as_path(), "build/debug/debug.o"_str));
    ASSERT_TRUE(create_clean_file(project.as_path(), "build/release/release.o"_str));

    auto result = lito::clean(lito::CleanRequest {
        .root   = project.clone(),
        .target = lito::CleanTarget::Profile(build_profile("debug"_str)),
    });
    ASSERT_TRUE(result.is_ok());
    EXPECT_TRUE(result->removed);
    EXPECT_FALSE(
        rstd::fs::exists(project.join(PathBuf::from("build/debug"_str).as_path()).as_path())
            .unwrap());
    EXPECT_TRUE(
        rstd::fs::exists(project.join(PathBuf::from("build/release"_str).as_path()).as_path())
            .unwrap());
}

TEST_F(CleanCommand, RemovesExplicitBuildDirectory) {
    auto project = source_root("clean-explicit-project"_str);
    auto output  = build_root("clean-explicit-output"_str);
    ASSERT_TRUE(rstd::fs::create_dir(project.as_path()).is_ok());
    ASSERT_TRUE(create_clean_file(output.as_path(), "artifact.o"_str));

    auto result = lito::clean(lito::CleanRequest {
        .root   = project.clone(),
        .target = lito::CleanTarget::Directory(output.clone()),
    });
    ASSERT_TRUE(result.is_ok());
    EXPECT_TRUE(result->removed);
    EXPECT_FALSE(rstd::fs::exists(output.as_path()).unwrap());
}

TEST_F(CleanCommand, ProtectsCompileCacheButAllowsSiblingOutputs) {
    auto project = source_root("clean-cache"_str);
    auto root    = cache_root("shared"_str);
    auto cache   = root.join("compile"_str);
    auto entry   = cache.join("v1"_str);
    auto sibling = root.join("build"_str);
    ASSERT_TRUE(rstd::fs::create_dir(project.as_path()).is_ok());
    ASSERT_TRUE(create_clean_file(entry.as_path(), "keep"_str));
    ASSERT_TRUE(create_clean_file(sibling.as_path(), "artifact.o"_str));

    auto config = lito::config::UserBuildCacheConfig { .directory = Some(root.clone()) };
    auto clean  = [&](const PathBuf& path) {
        return lito::clean(lito::CleanRequest {
            .root                   = project.clone(),
            .target                 = lito::CleanTarget::Directory(path.clone()),
            .global_cache_directory = Some(config.resolve_directory().unwrap()),
        });
    };
    EXPECT_TRUE(clean(root).is_err());
    EXPECT_TRUE(clean(cache).is_err());
    EXPECT_TRUE(clean(entry).is_err());
    ASSERT_TRUE(clean(sibling).is_ok());
    EXPECT_FALSE(rstd::fs::exists(sibling.as_path()).unwrap());
    EXPECT_TRUE(rstd::fs::exists(entry.join("keep"_str).as_path()).unwrap());
}

TEST_F(CleanCommand, MissingTargetIsSuccessful) {
    auto project = source_root("clean-missing"_str);
    ASSERT_TRUE(rstd::fs::create_dir(project.as_path()).is_ok());

    auto result = lito::clean(lito::CleanRequest {
        .root   = project.clone(),
        .target = lito::CleanTarget::All(),
    });
    ASSERT_TRUE(result.is_ok());
    EXPECT_FALSE(result->removed);
}

TEST_F(CleanCommand, RejectsTargetContainingProjectRoot) {
    auto project = source_root("clean-project-root"_str);
    ASSERT_TRUE(rstd::fs::create_dir(project.as_path()).is_ok());

    auto result = lito::clean(lito::CleanRequest {
        .root   = project.clone(),
        .target = lito::CleanTarget::Directory(PathBuf::from(temp_root())),
    });
    ASSERT_TRUE(result.is_err());
    EXPECT_TRUE(
        error_chain_text(result.unwrap_err()).as_str().contains("contains project root"_str));
    EXPECT_TRUE(rstd::fs::exists(project.as_path()).unwrap());
}

TEST_F(CleanCommand, RejectsParentOfAnotherProjectsActiveOutput) {
    auto first  = source_root("first"_str);
    auto second = source_root("second"_str);
    auto parent = build_root("external"_str);
    auto child  = parent.join(PathBuf::from("nested/debug"_str).as_path());
    ASSERT_TRUE(rstd::fs::create_dir(first.as_path()).is_ok());
    ASSERT_TRUE(rstd::fs::create_dir(second.as_path()).is_ok());
    ASSERT_TRUE(create_clean_file(child.as_path(), "artifact.o"_str));

    {
        auto active = lito::BuildOutputLock::acquire(first.as_path(), child.as_path());
        ASSERT_TRUE(active.is_ok());
        auto refused = lito::clean(lito::CleanRequest {
            .root   = second.clone(),
            .target = lito::CleanTarget::Directory(parent.clone()),
        });
        ASSERT_TRUE(refused.is_err());
        EXPECT_TRUE(error_chain_text(refused.unwrap_err()).as_str().contains("in use"_str));
        auto artifact = child.join(PathBuf::from("artifact.o"_str).as_path());
        EXPECT_TRUE(rstd::fs::exists(artifact.as_path()).unwrap());
    }
    auto cleaned = lito::clean(lito::CleanRequest {
        .root   = second.clone(),
        .target = lito::CleanTarget::Directory(parent.clone()),
    });
    ASSERT_TRUE(cleaned.is_ok());
    EXPECT_TRUE(cleaned->removed);
}

TEST_F(CleanCommand, ParentOutputBlocksItsDescendantsAndAllowsSiblings) {
    auto first   = source_root("first"_str);
    auto second  = source_root("second"_str);
    auto parent  = build_root("external"_str);
    auto child   = parent.join(PathBuf::from("not-created/debug"_str).as_path());
    auto sibling = build_root("external-next"_str);
    ASSERT_TRUE(rstd::fs::create_dir(first.as_path()).is_ok());
    ASSERT_TRUE(rstd::fs::create_dir(second.as_path()).is_ok());
    auto active = lito::BuildOutputLock::acquire(first.as_path(), parent.as_path());
    ASSERT_TRUE(active.is_ok());
    EXPECT_TRUE(lito::BuildOutputLock::acquire(second.as_path(), child.as_path()).is_err());
    EXPECT_TRUE(lito::BuildOutputLock::acquire(second.as_path(), parent.as_path()).is_err());
    EXPECT_TRUE(lito::BuildOutputLock::acquire(second.as_path(), sibling.as_path()).is_ok());
}

TEST_F(CleanCommand, DefaultProfilesCoordinateWithExternalOutputRequests) {
    auto project = source_root("profiles"_str);
    auto other   = source_root("external-owner"_str);
    ASSERT_TRUE(rstd::fs::create_dir(project.as_path()).is_ok());
    ASSERT_TRUE(rstd::fs::create_dir(other.as_path()).is_ok());
    auto build   = project.join(PathBuf::from("build"_str).as_path());
    auto debug   = build.join(PathBuf::from("debug"_str).as_path());
    auto release = build.join(PathBuf::from("release"_str).as_path());
    auto target  = debug.join(PathBuf::from("targets/tool"_str).as_path());
    auto active  = lito::BuildOutputLock::acquire(other.as_path(), target.as_path());
    ASSERT_TRUE(active.is_ok());
    EXPECT_TRUE(lito::BuildOutputLock::acquire(project.as_path(), release.as_path()).is_ok());
    EXPECT_TRUE(lito::BuildOutputLock::acquire(project.as_path(), debug.as_path()).is_err());
    EXPECT_TRUE(lito::clean(lito::CleanRequest {
                                .root   = project.clone(),
                                .target = lito::CleanTarget::All(),
                            })
                    .is_err());
}

#if defined(__APPLE__) || defined(_WIN32)
TEST_F(CleanCommand, CoordinatesCaseAliasesBeforeOutputExists) {
    auto project = source_root("case-owner"_str);
    auto other   = source_root("other-owner"_str);
    ASSERT_TRUE(rstd::fs::create_dir(project.as_path()).is_ok());
    ASSERT_TRUE(rstd::fs::create_dir(other.as_path()).is_ok());
    ASSERT_TRUE(create_clean_file(project.as_path(), "CaseProbe"_str));
    auto alias = project.join(PathBuf::from("caseprobe"_str).as_path());
    if (! rstd::fs::exists(alias.as_path()).unwrap()) return;

    auto output     = build_root("OutputÄ"_str);
    auto other_case = build_root("outputä"_str);
    auto descendant = other_case.join(PathBuf::from("nested/debug"_str).as_path());
    auto active     = lito::BuildOutputLock::acquire(project.as_path(), output.as_path());
    ASSERT_TRUE(active.is_ok());
    EXPECT_TRUE(lito::BuildOutputLock::acquire(other.as_path(), other_case.as_path()).is_err());
    EXPECT_TRUE(lito::BuildOutputLock::acquire(other.as_path(), descendant.as_path()).is_err());
}
#endif
