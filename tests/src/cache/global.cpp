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
    static constexpr auto unversioned_key =
        "cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc"_str;

    static auto entry_file(const PathBuf& directory, ref<str> key) -> PathBuf {
        return directory.join("compile/v1/2a/entries"_str)
            .join(rstd::format("{}.cache", key).as_str());
    }

    static auto fixture_metadata() -> lito::GlobalCompileMetadata {
        return { .package       = "example"_str,
                 .source_origin = "fixture"_str,
                 .target        = "test"_str,
                 .toolchain     = "test clang"_str };
    }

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

TEST_F(GlobalCompileCacheTest, UsesLitoUnderNativeCacheDirectoryByDefault) {
    auto user = rstd::dirs::BaseDirs::detect().unwrap();
    auto base = user.cache_dir();
    ASSERT_TRUE(base.is_some());
    auto root = lito::config::UserBuildCacheConfig {}.resolve_directory().unwrap();
    EXPECT_EQ(root.as_path(), PathBuf::from(*base).join("lito"_str).as_path());
}

TEST_F(GlobalCompileCacheTest, PrunesOneExactPackageVersionAndRetainsUnversionedEntries) {
    auto cache = lito::GlobalCompileCache(cache_root("shared"_str));
    ASSERT_TRUE(publish(cache, first_key, Some("0.1.0"_str)));
    ASSERT_TRUE(publish(cache, second_key, Some("0.1.1"_str)));
    ASSERT_TRUE(publish(cache, unversioned_key));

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
        auto path = directory.join(PathBuf::from("compile/v1/locks/2e"_str).as_path());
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

TEST_F(GlobalCompileCacheTest, LimitsAutomaticWorkAndRepairsMissingCounters) {
    auto directory = cache_root("shared"_str);
    auto cache     = lito::GlobalCompileCache(directory.clone());
    for (auto prefix : "012345"_str.as_bytes()) {
        auto key = String::make();
        key.push_ascii(prefix);
        key.push_str(first_key.get(usize(1), usize(64)).unwrap());
        ASSERT_TRUE(publish(cache, key.as_str()));
    }
    EXPECT_EQ(cache.stats().unwrap().entries, u64(6));
    auto counters = directory.join("compile/v1/02/stats"_str);
    ASSERT_TRUE(rstd::fs::remove_file(counters.as_path()).is_ok());
    auto removed = cache.maintain(u64(1)).unwrap();
    EXPECT_EQ(removed.entries, u64(4));
    EXPECT_EQ(cache.stats().unwrap().entries, u64(2));
    EXPECT_EQ(cache.maintain(u64(1)).unwrap().entries, u64(2));
    EXPECT_EQ(cache.stats(true).unwrap().bytes, u64 {});
}

TEST_F(GlobalCompileCacheTest, RepairsCountersAndTracksPruning) {
    auto directory = cache_root("shared"_str);
    auto cache     = lito::GlobalCompileCache(directory.clone());
    ASSERT_TRUE(publish(cache, first_key));
    ASSERT_TRUE(publish(cache, second_key));
    auto stats = cache.stats().unwrap();
    EXPECT_EQ(stats.entries, u64(2));
    EXPECT_EQ(stats.bytes, cache.prune({ .dry_run = true }).unwrap().bytes);
    auto counters = directory.join("compile/v1/2a/stats"_str);
    auto data     = rstd::fs::read(counters.as_path()).unwrap();
    ASSERT_EQ(data.len(), usize(32));
    data[usize(16)] = data[usize(16)] ^ u8(1);
    ASSERT_TRUE(rstd::fs::write(counters.as_path(), data.as_slice()).is_ok());
    EXPECT_EQ(cache.stats().unwrap().bytes, stats.bytes);
    ASSERT_TRUE(rstd::fs::write(counters.as_path(), "broken"_str.as_bytes()).is_ok());
    EXPECT_EQ(cache.stats().unwrap().bytes, stats.bytes);
    ASSERT_TRUE(rstd::fs::remove_file(counters.as_path()).is_ok());
    EXPECT_EQ(cache.stats().unwrap().entries, u64(2));
    EXPECT_EQ(cache.stats(true).unwrap().bytes, stats.bytes);
    auto removed = cache.prune({ .max_size_bytes = Some(stats.bytes - u64(1)) }).unwrap();
    EXPECT_EQ(removed.entries, u64(1));
    EXPECT_EQ(cache.stats().unwrap().bytes, stats.bytes - removed.bytes);
}

TEST_F(GlobalCompileCacheTest, RecountsReplacedBrokenOutputs) {
    auto directory = cache_root("shared"_str);
    auto cache     = lito::GlobalCompileCache(directory.clone());
    ASSERT_TRUE(publish(cache, first_key));
    auto object = entry_file(directory, first_key);
    ASSERT_TRUE(rstd::fs::write(object.as_path(), "bad"_str.as_bytes()).is_ok());
    ASSERT_TRUE(publish(cache, first_key));
    auto stats = cache.stats().unwrap();
    EXPECT_EQ(stats.entries, u64(1));
    EXPECT_EQ(stats.bytes, cache.prune({ .dry_run = true }).unwrap().bytes);
}

TEST_F(GlobalCompileCacheTest, HitProtectsAnOlderEntryInTheSameShard) {
    auto directory = cache_root("shared"_str);
    auto cache     = lito::GlobalCompileCache(directory.clone());
    auto other     = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaab"_str;
    ASSERT_TRUE(publish(cache, first_key));
    ASSERT_TRUE(publish(cache, other));
    auto       hot  = entry_file(directory, first_key);
    auto       cold = entry_file(directory, other);
    const auto age  = [](const PathBuf& entry, i64 seconds) {
        auto file = rstd::fs::File::options().write(true).open(entry.as_path()).unwrap();
        return file.set_modified(rstd::time::SystemTime::from_unix_time(seconds, u32 {}).unwrap())
            .is_ok();
    };
    ASSERT_TRUE(age(hot, i64(1000000000)));
    ASSERT_TRUE(age(cold, i64(1100000000)));
    auto restored = build_root("restored.o"_str);
    auto outputs  = array<lito::GlobalCacheFile, 1> {
        lito::GlobalCacheFile { .role = "object"_str, .path = restored.as_path() },
    };
    ASSERT_TRUE(cache.restore(first_key, outputs.as_slice()).unwrap().outputs.is_some());
    auto before  = cache.stats().unwrap();
    auto removed = cache.maintain(before.bytes - u64(1)).unwrap();
    EXPECT_EQ(removed.entries, u64(1));
    EXPECT_TRUE(rstd::fs::exists(hot.as_path()).unwrap());
    EXPECT_FALSE(rstd::fs::exists(cold.as_path()).unwrap());
    EXPECT_EQ(cache.stats().unwrap().bytes, before.bytes - removed.bytes);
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
    EXPECT_EQ(cache.stats().unwrap().bytes, published->bytes);
    EXPECT_EQ(cache.stats(true).unwrap().bytes, published->bytes);
    EXPECT_FALSE(cache.publish(first_key, data, outputs.as_slice()).unwrap().inserted);
    EXPECT_EQ(cache.stats().unwrap().entries, u64(1));
    for (const auto& output : outputs) ASSERT_TRUE(rstd::fs::remove_file(output.path).is_ok());
    outputs[usize(2)].role = effects_role.as_str();
    EXPECT_TRUE(cache.restore(first_key, outputs.as_slice()).is_err());
    outputs[usize(2)].role = "plugin-../unsafe"_str;
    EXPECT_TRUE(cache.restore(first_key, outputs.as_slice()).is_err());
    outputs[usize(2)].role = ui_role.as_str();
    auto first             = outputs[usize {}];
    outputs[usize {}]      = outputs[usize(3)];
    outputs[usize(3)]      = first;
    ASSERT_TRUE(rstd::fs::write(effects.as_path(), "keep"_str.as_bytes()).is_ok());
    EXPECT_TRUE(cache.restore(first_key, outputs.as_slice()).is_err());
    EXPECT_FALSE(rstd::fs::exists(object.as_path()).unwrap());
    EXPECT_FALSE(rstd::fs::exists(bmi.as_path()).unwrap());
    EXPECT_FALSE(rstd::fs::exists(ui.as_path()).unwrap());
    EXPECT_EQ(rstd::fs::read_to_string(effects.as_path()).unwrap().as_str(), "keep"_str);
    ASSERT_TRUE(rstd::fs::remove_file(effects.as_path()).is_ok());
    auto restored = cache.restore(first_key, outputs.as_slice());
    ASSERT_TRUE(restored.is_ok());
    ASSERT_TRUE(restored->outputs.is_some());
    EXPECT_EQ(restored->bytes, u64(18));
    EXPECT_TRUE(restored->outputs->bmi_sha256.is_some());
    EXPECT_EQ(restored->outputs->plugin_digests.len(), usize(2));
    EXPECT_EQ(rstd::fs::read_to_string(ui.as_path()).unwrap().as_str(), "ui"_str);
    EXPECT_EQ(rstd::fs::read_to_string(effects.as_path()).unwrap().as_str(), "effects"_str);
}

TEST_F(GlobalCompileCacheTest, SharesOneBudgetAndReadsMixedEncodings) {
    auto directory  = cache_root("shared"_str);
    auto compressed = lito::GlobalCompileCache(directory.clone());
    auto raw        = lito::GlobalCompileCache(directory.clone(), lito::CacheCompression::None);
    auto other      = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaab"_str;
    auto data       = Vec<u8>::make();
    data.resize(usize(262145), u8(42));
    auto object = build_root("long.o"_str);
    ASSERT_TRUE(rstd::fs::write(object.as_path(), data.as_slice()).is_ok());
    auto files = array<lito::GlobalCacheFile, 1> {
        lito::GlobalCacheFile { .role = "object"_str, .path = object.as_path() },
    };
    auto stored = compressed.publish(first_key, fixture_metadata(), files.as_slice()).unwrap();
    EXPECT_LT(stored.bytes, data.len().as_cast<u64>());
    EXPECT_FALSE(raw.publish(first_key, fixture_metadata(), files.as_slice()).unwrap().inserted);
    auto plain = raw.publish(other, fixture_metadata(), files.as_slice()).unwrap();
    EXPECT_GT(plain.bytes, data.len().as_cast<u64>());
    auto total = stored.bytes + plain.bytes;
    EXPECT_EQ(raw.stats().unwrap().bytes, total);
    EXPECT_EQ(compressed.maintain(total).unwrap().entries, u64 {});
    ASSERT_TRUE(rstd::fs::remove_file(object.as_path()).is_ok());
    EXPECT_EQ(raw.restore(first_key, files.as_slice()).unwrap().bytes, data.len().as_cast<u64>());
    EXPECT_EQ(rstd::fs::read(object.as_path()).unwrap().as_slice(), data.as_slice());
    ASSERT_TRUE(rstd::fs::remove_file(object.as_path()).is_ok());
    EXPECT_EQ(compressed.restore(other, files.as_slice()).unwrap().bytes,
              data.len().as_cast<u64>());
    EXPECT_EQ(rstd::fs::read(object.as_path()).unwrap().as_slice(), data.as_slice());
    ASSERT_TRUE(rstd::fs::write(object.as_path(), "different"_str.as_bytes()).is_ok());
    EXPECT_TRUE(compressed.publish(other, fixture_metadata(), files.as_slice()).is_err());
    EXPECT_EQ(raw.stats(true).unwrap().bytes, total);
}

TEST_F(GlobalCompileCacheTest, RejectsCorruptionAndCleansOnlyNewStagedFiles) {
    auto directory = cache_root("shared"_str);
    auto path      = entry_file(directory, first_key);
    auto restored  = build_root("restored.o"_str);
    auto files     = array<lito::GlobalCacheFile, 1> {
        lito::GlobalCacheFile { .role = "object"_str, .path = restored.as_path() },
    };
    for (auto encoding : { lito::CacheCompression::None, lito::CacheCompression::Zstd }) {
        auto cache = lito::GlobalCompileCache(directory.clone(), encoding);
        ASSERT_TRUE(publish(cache, first_key));
        auto bytes   = rstd::fs::read(path.as_path()).unwrap();
        auto corrupt = [&](slice<u8> data) {
            ASSERT_TRUE(rstd::fs::write(path.as_path(), data).is_ok());
            EXPECT_TRUE(cache.restore(first_key, files.as_slice()).is_err());
            EXPECT_FALSE(rstd::fs::exists(restored.as_path()).unwrap());
        };
        corrupt(bytes.as_slice().get(usize {}, usize(20)).unwrap());
        corrupt(bytes.as_slice().get(usize {}, bytes.len() - usize(1)).unwrap());
        auto last   = bytes.len() - usize(1);
        bytes[last] = bytes[last] ^ u8(1);
        corrupt(bytes.as_slice());
        bytes[last] = bytes[last] ^ u8(1);
        bytes.push(u8(1));
        corrupt(bytes.as_slice());
        bytes[usize(48)] = bytes[usize(48)] ^ u8(1);
        corrupt(bytes.as_slice());
        EXPECT_EQ(cache.prune({ .package = Some("example"_Str), .dry_run = true }).unwrap().entries,
                  u64 {});
        EXPECT_EQ(cache.prune({}).unwrap().entries, u64(1));
    }
    auto cache = lito::GlobalCompileCache(directory.clone());
    ASSERT_TRUE(publish(cache, first_key));
    ASSERT_TRUE(rstd::fs::write(restored.as_path(), "keep"_str.as_bytes()).is_ok());
    EXPECT_TRUE(cache.restore(first_key, files.as_slice()).is_err());
    EXPECT_EQ(rstd::fs::read_to_string(restored.as_path()).unwrap().as_str(), "keep"_str);
}

TEST_F(GlobalCompileCacheTest, ConcurrentPublishersKeepOneEntry) {
    auto directory = cache_root("shared"_str);
    auto object    = build_root("same.o"_str);
    ASSERT_TRUE(rstd::fs::write(object.as_path(), "same"_str.as_bytes()).is_ok());
    auto worker = [&]() {
        return rstd::thread::spawn([root = directory.clone(), input = object.clone()] {
                   auto cache = lito::GlobalCompileCache(root.clone());
                   auto files = array<lito::GlobalCacheFile, 1> {
                       lito::GlobalCacheFile { .role = "object"_str, .path = input.as_path() },
                   };
                   return cache.publish(first_key, fixture_metadata(), files.as_slice());
               })
            .unwrap();
    };
    auto first  = worker();
    auto second = worker();
    auto a      = rstd::move(first).join().unwrap();
    auto b      = rstd::move(second).join().unwrap();
    ASSERT_TRUE(a.is_ok());
    ASSERT_TRUE(b.is_ok());
    EXPECT_NE(a->inserted, b->inserted);
    auto cache = lito::GlobalCompileCache(directory.clone());
    EXPECT_EQ(cache.stats().unwrap().entries, u64(1));
    EXPECT_EQ(cache.stats(true).unwrap().bytes, a->bytes + b->bytes);
    EXPECT_EQ(cache.prune({}).unwrap().entries, u64(1));
}

TEST_F(GlobalCompileCacheTest, EmptyPayloadAndDifferentRoleSet) {
    auto directory = cache_root("shared"_str);
    auto input     = build_root("empty.o"_str);
    auto files     = array<lito::GlobalCacheFile, 1> {
        lito::GlobalCacheFile { .role = "object"_str, .path = input.as_path() },
    };
    for (auto encoding : { lito::CacheCompression::None, lito::CacheCompression::Zstd }) {
        auto cache = lito::GlobalCompileCache(directory.clone(), encoding);
        ASSERT_TRUE(rstd::fs::write(input.as_path(), ""_str.as_bytes()).is_ok());
        ASSERT_TRUE(
            cache.publish(first_key, fixture_metadata(), files.as_slice()).unwrap().inserted);
        files[usize {}].role = "bmi"_str;
        EXPECT_TRUE(cache.publish(first_key, fixture_metadata(), files.as_slice()).is_err());
        files[usize {}].role = "object"_str;
        ASSERT_TRUE(rstd::fs::remove_file(input.as_path()).is_ok());
        auto restored = cache.restore(first_key, files.as_slice()).unwrap();
        EXPECT_TRUE(restored.outputs.is_some());
        EXPECT_EQ(restored.bytes, u64 {});
        EXPECT_EQ(rstd::fs::metadata(input.as_path()).unwrap().size(), u64 {});
        EXPECT_EQ(cache.prune({}).unwrap().entries, u64(1));
    }
}
