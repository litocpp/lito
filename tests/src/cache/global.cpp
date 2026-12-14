#include <rstd/test/gtest.hpp>

import rstd;
import rstd.test;
import lito.driver;
import lito.test.support;

using namespace rstd::prelude;
using namespace rstd::literals;
using PathBuf = rstd::path::PathBuf;

class GlobalCompileCacheTest : public lito_test::ProjectFixture {
protected:
    static constexpr auto first_key =
        "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"_str;
    static constexpr auto second_key =
        "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"_str;
    static constexpr auto legacy_key =
        "cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc"_str;

    auto publish(const lito::GlobalCompileCache& cache,
                 ref<str>                        key,
                 Option<ref<str>>                version = None()) -> bool {
        auto object = build_root("fixture.o"_str);
        if (rstd::fs::write(object.as_path(), "object data"_str.as_bytes()).is_err()) return false;
        auto outputs = array<lito::GlobalCacheFile, 1> {
            lito::GlobalCacheFile { .role = "object"_str, .path = object.as_path() },
        };
        auto result = cache.publish(key,
                                    lito::GlobalCompileMetadata {
                                        .package         = "example"_str,
                                        .package_version = version,
                                        .source_origin   = "fixture"_str,
                                        .target          = "test"_str,
                                        .toolchain       = "test clang"_str,
                                    },
                                    outputs.as_slice());
        return result.is_ok() && result->inserted;
    }
};

TEST_F(GlobalCompileCacheTest, PrunesOneExactPackageVersionAndRetainsLegacyEntries) {
    auto cache = lito::GlobalCompileCache(cache_root("shared"_str));
    ASSERT_TRUE(publish(cache, first_key, Some("0.1.0"_str)));
    ASSERT_TRUE(publish(cache, second_key, Some("0.1.1"_str)));
    ASSERT_TRUE(publish(cache, legacy_key));

    auto filter = lito::BuildCachePruneRequest {
        .package         = Some("example"_Str),
        .package_version = Some("0.1.0"_Str),
        .dry_run         = true,
    };
    auto preview = cache.prune(filter);
    ASSERT_TRUE(preview.is_ok());
    EXPECT_EQ(preview->entries, u64(1));

    filter.dry_run = false;
    auto removed   = cache.prune(filter);
    ASSERT_TRUE(removed.is_ok());
    EXPECT_EQ(removed->entries, u64(1));

    auto remaining = cache.prune(lito::BuildCachePruneRequest { .dry_run = true });
    ASSERT_TRUE(remaining.is_ok());
    EXPECT_EQ(remaining->entries, u64(2));
    filter.package_version = Some("0.1.1"_Str);
    filter.dry_run         = true;
    auto newer             = cache.prune(filter);
    ASSERT_TRUE(newer.is_ok());
    EXPECT_EQ(newer->entries, u64(1));
}

TEST_F(GlobalCompileCacheTest, MaintainsCapacityAndSkipsBusyShard) {
    auto directory = cache_root("shared"_str);
    auto cache     = lito::GlobalCompileCache(directory.clone());
    ASSERT_TRUE(publish(cache, first_key));
    ASSERT_TRUE(publish(cache, second_key));

    auto within_limit = cache.maintain(u64::MAX);
    ASSERT_TRUE(within_limit.is_ok());
    EXPECT_EQ(within_limit->entries, u64 {});
    {
        auto path = directory.join(PathBuf::from("compile/v1/locks/bb"_str).as_path());
        auto file = rstd::fs::File::open(path.as_path());
        ASSERT_TRUE(file.is_ok());
        auto lease =
            rstd::fs::FileLock::acquire(rstd::move(file).unwrap(), rstd::fs::FileLockMode::Shared);
        ASSERT_TRUE(lease.is_ok());
        auto first = cache.maintain(u64 {});
        ASSERT_TRUE(first.is_ok());
        EXPECT_EQ(first->entries, u64(1));
        EXPECT_EQ(first->busy, u64(1));
    }
    auto second = cache.maintain(u64 {});
    ASSERT_TRUE(second.is_ok());
    EXPECT_EQ(second->entries, u64(1));
    EXPECT_EQ(second->busy, u64 {});

    auto remaining = cache.prune(lito::BuildCachePruneRequest { .dry_run = true });
    ASSERT_TRUE(remaining.is_ok());
    EXPECT_EQ(remaining->entries, u64 {});
}

TEST_F(GlobalCompileCacheTest, RestoresAndValidatesPluginOutputs) {
    auto cache = lito::GlobalCompileCache(cache_root("shared"_str));
    auto data  = lito::GlobalCompileMetadata {
        .package       = "example"_str,
        .source_origin = "fixture"_str,
        .target        = "test"_str,
        .toolchain     = "test clang"_str,
    };
    auto object  = build_root("widget.o"_str);
    auto bmi     = build_root("widget.pcm"_str);
    auto ui      = build_root("widget.vui"_str);
    auto effects = build_root("widget.json"_str);
    ASSERT_TRUE(rstd::fs::write(object.as_path(), "object"_str.as_bytes()).is_ok());
    ASSERT_TRUE(rstd::fs::write(bmi.as_path(), "bmi"_str.as_bytes()).is_ok());
    ASSERT_TRUE(rstd::fs::write(ui.as_path(), "ui"_str.as_bytes()).is_ok());
    ASSERT_TRUE(rstd::fs::write(effects.as_path(), "effects"_str.as_bytes()).is_ok());
    auto ui_role      = rstd::format("plugin-{}", first_key);
    auto effects_role = rstd::format("plugin-{}", second_key);
    auto outputs      = array<lito::GlobalCacheFile, 4> {
        lito::GlobalCacheFile { .role = "object"_str, .path = object.as_path() },
        lito::GlobalCacheFile { .role = "bmi"_str, .path = bmi.as_path() },
        lito::GlobalCacheFile { .role = ui_role.as_str(), .path = ui.as_path() },
        lito::GlobalCacheFile { .role = effects_role.as_str(), .path = effects.as_path() },
    };
    auto published = cache.publish(first_key, data, outputs.as_slice());
    ASSERT_TRUE(published.is_ok());
    ASSERT_TRUE(published->inserted);
    for (const auto& output : outputs) ASSERT_TRUE(rstd::fs::remove_file(output.path).is_ok());
    outputs[usize(2)].role = effects_role.as_str();
    EXPECT_TRUE(cache.restore(first_key, outputs.as_slice()).is_err());
    outputs[usize(2)].role = "plugin-../unsafe"_str;
    EXPECT_TRUE(cache.restore(first_key, outputs.as_slice()).is_err());
    outputs[usize(2)].role = ui_role.as_str();
    auto restored          = cache.restore(first_key, outputs.as_slice());
    ASSERT_TRUE(restored.is_ok());
    ASSERT_TRUE(restored->outputs.is_some());
    EXPECT_EQ(restored->bytes, u64(18));
    EXPECT_TRUE(restored->outputs->bmi_sha256.is_some());
    EXPECT_EQ(restored->outputs->plugin_digests.len(), usize(2));
    EXPECT_EQ(rstd::fs::read_to_string(ui.as_path()).unwrap().as_str(), "ui"_str);
    EXPECT_EQ(rstd::fs::read_to_string(effects.as_path()).unwrap().as_str(), "effects"_str);
}
