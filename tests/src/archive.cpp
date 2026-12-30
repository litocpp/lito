#include <rstd/test/gtest.hpp>
#include <rstd/macro.hpp>

import rstd;
import rstd.test;
import lito.pack;

using namespace rstd::prelude;
using namespace rstd::literals;
using PathBuf = rstd::path::PathBuf;

namespace
{

auto fixture_path(const rstd::test::TempDir& directory, ref<str> name) -> PathBuf {
    return PathBuf::from(directory.path()).join(PathBuf::from(name).as_path());
}

auto make_long_path() -> String {
    auto path = String::make();
    for (auto component = usize {}; component < usize(4); ++component) {
        for (auto character = usize {}; character < usize(60); ++character) {
            path.push_ascii(static_cast<char>('a' + component.to_primitive()));
        }
        path.push_ascii('/');
    }
    path.push_str("caf\u00e9.cpp"_str);
    return path;
}

auto make_large_contents() -> Vec<u8> {
    auto contents = Vec<u8>::with_capacity(usize(200000));
    for (auto index = usize {}; index < usize(200000); ++index) {
        contents.push(u8(index.to_primitive() % 251));
    }
    return contents;
}

auto write_fixture(ref<rstd::path::Path> path, ref<str> long_path, slice<u8> contents)
    -> lito::archive::ArchiveResult<empty> {
    auto writer = rstd_try(lito::archive::TarZstdWriter::create(path));
    rstd_try(writer.write_directory("package"_str.as_bytes()));
    rstd_try(
        writer.write_file("package/empty"_str.as_bytes(), lito::archive::TarFileMode::Regular, {}));
    rstd_try(
        writer.write_file(long_path.as_bytes(), lito::archive::TarFileMode::Executable, contents));
    return writer.finish();
}

} // namespace

TEST(Archive, ReadsLegacyZstdAndVerifiesTheWholeFile) {
    // libzstd 1.5.7 level 9, two blocks of "Lito Archive ! " repeated 10000 times.
    auto frame = "\x28\xb5\x2f\xfd\x04\x60\xbc\x00\x00\x78\x4c\x69\x74\x6f\x20\x41"
                 "\x72\x63\x68\x69\x76\x65\x20\x21\x20\x01\x00\xee\xff\x92\xcf\x3a"
                 "\x45\x00\x00\x00\x01\x00\xed\x89\xec\x13\x08\x97\x11\x52\xbf"_bytes;
    auto owner = rstd::test::TempDir::make().unwrap();
    auto path  = fixture_path(owner, "legacy.zst"_str);
    ASSERT_TRUE(rstd::fs::write(path.as_path(), frame).is_ok());
    {
        auto reader = lito::archive::ZstdReader::open(path.as_path(), u64(150000)).unwrap();
        array<u8, 15> prefix {};
        ASSERT_EQ(reader.read(prefix.as_mut_slice()).unwrap(), prefix.len());
        EXPECT_EQ(prefix.as_slice(), "Lito Archive ! "_bytes);
        ASSERT_TRUE(reader.finish().is_ok());
        EXPECT_TRUE(reader.finish().is_ok());
        EXPECT_EQ(reader.read(prefix.as_mut_slice()).unwrap(), usize {});
    }
    {
        auto reader = lito::archive::ZstdReader::open(path.as_path(), u64(149999)).unwrap();
        EXPECT_EQ(reader.finish().unwrap_err().kind, lito::archive::ArchiveErrorKind::Limit);
    }
    auto reject = [&](slice<u8> bytes) {
        ASSERT_TRUE(rstd::fs::write(path.as_path(), bytes).is_ok());
        auto reader = lito::archive::ZstdReader::open(path.as_path(), u64(300000)).unwrap();
        EXPECT_EQ(reader.finish().unwrap_err().kind, lito::archive::ArchiveErrorKind::Zstd);
    };
    reject(frame.subslice(usize {}, frame.len() - usize(1)));
    Vec<u8> bytes;
    bytes.extend_from_slice(frame);
    bytes.extend_from_slice(frame);
    reject(bytes.as_slice());
}

TEST(Archive, StreamsUstarPaxAndZstdRoundTrip) {
    auto temporary = rstd::test::TempDir::make();
    ASSERT_TRUE(temporary.is_ok());
    auto owner     = rstd::move(temporary).unwrap();
    auto archive   = fixture_path(owner, "fixture.tar.zst"_str);
    auto long_path = make_long_path();
    auto contents  = make_large_contents();
    ASSERT_TRUE(write_fixture(archive.as_path(), long_path.as_str(), contents.as_slice()).is_ok());

    auto opened = lito::archive::TarZstdReader::open(archive.as_path(), u64(300000));
    ASSERT_TRUE(opened.is_ok());
    auto reader = rstd::move(opened).unwrap();

    auto directory = reader.next_entry();
    ASSERT_TRUE(directory.is_ok());
    ASSERT_TRUE(directory->is_some());
    EXPECT_EQ((**directory).kind, lito::archive::TarEntryKind::Directory);
    EXPECT_EQ((**directory).path.as_slice(), "package"_str.as_bytes());
    EXPECT_EQ((**directory).mode, u32(0755));
    EXPECT_EQ((**directory).uid, u64 {});
    EXPECT_EQ((**directory).gid, u64 {});
    EXPECT_EQ((**directory).mtime, u64 {});
    ASSERT_TRUE(reader.skip_entry_data().is_ok());

    auto empty = reader.next_entry();
    ASSERT_TRUE(empty.is_ok());
    ASSERT_TRUE(empty->is_some());
    EXPECT_EQ((**empty).size, u64 {});
    EXPECT_EQ((**empty).path.as_slice(), "package/empty"_str.as_bytes());
    EXPECT_EQ((**empty).mode, u32(0644));
    EXPECT_EQ((**empty).uid, u64 {});
    EXPECT_EQ((**empty).gid, u64 {});
    EXPECT_EQ((**empty).mtime, u64 {});
    ASSERT_TRUE(reader.skip_entry_data().is_ok());

    auto file = reader.next_entry();
    ASSERT_TRUE(file.is_ok());
    ASSERT_TRUE(file->is_some());
    EXPECT_EQ((**file).path.as_slice(), long_path.as_str().as_bytes());
    EXPECT_EQ((**file).mode, u32(0755));
    EXPECT_EQ((**file).uid, u64 {});
    EXPECT_EQ((**file).gid, u64 {});
    EXPECT_EQ((**file).mtime, u64 {});
    EXPECT_EQ((**file).size, u64(contents.len().to_primitive()));
    EXPECT_TRUE(reader.next_entry().is_err());

    auto decoded = Vec<u8>::with_capacity(contents.len());
    auto buffer  = array<u8, 7000> {};
    while (decoded.len() < contents.len()) {
        auto read = reader.read_entry_data(buffer.as_mut_slice());
        ASSERT_TRUE(read.is_ok());
        ASSERT_NE(*read, usize {});
        decoded.extend_from_slice(slice<u8>::from_raw_parts(buffer.as_ptr().as_raw_ptr(), *read));
    }
    EXPECT_EQ(decoded.as_slice(), contents.as_slice());
    auto end = reader.next_entry();
    ASSERT_TRUE(end.is_ok());
    EXPECT_TRUE(end->is_none());
    EXPECT_TRUE(reader.finish().is_ok());
}

TEST(Archive, RejectsTrailingCompressedBytesAndDecodedLimit) {
    auto temporary = rstd::test::TempDir::make();
    ASSERT_TRUE(temporary.is_ok());
    auto owner     = rstd::move(temporary).unwrap();
    auto archive   = fixture_path(owner, "fixture.tar.zst"_str);
    auto long_path = make_long_path();
    auto contents  = make_large_contents();
    ASSERT_TRUE(write_fixture(archive.as_path(), long_path.as_str(), contents.as_slice()).is_ok());

    auto limited = lito::archive::TarZstdReader::open(archive.as_path(), u64(511));
    ASSERT_TRUE(limited.is_ok());
    EXPECT_TRUE(limited->next_entry().is_err());

    auto bytes = rstd::fs::read(archive.as_path());
    ASSERT_TRUE(bytes.is_ok());
    bytes->push(u8 {});
    auto trailing = fixture_path(owner, "trailing.tar.zst"_str);
    ASSERT_TRUE(rstd::fs::write(trailing.as_path(), bytes->as_slice()).is_ok());

    auto opened = lito::archive::TarZstdReader::open(trailing.as_path(), u64(300000));
    ASSERT_TRUE(opened.is_ok());
    auto reader = rstd::move(opened).unwrap();
    auto failed = false;
    while (! failed) {
        auto entry = reader.next_entry();
        if (entry.is_err()) {
            failed = true;
            break;
        }
        if (entry->is_none()) break;
        auto skipped = reader.skip_entry_data();
        if (skipped.is_err()) failed = true;
    }
    EXPECT_TRUE(failed);
}
