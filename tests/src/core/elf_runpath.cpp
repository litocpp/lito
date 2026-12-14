#include <rstd/test/gtest.hpp>

import rstd;
import lito.core;

using namespace rstd::prelude;
using namespace rstd::literals;

namespace
{

constexpr auto BUILD_RUNPATH   = "/build/original/lib"_str;
constexpr auto DYNAMIC_STRINGS = "\0/build/original/lib\0probe\0libfixture.so\0"_str;
constexpr auto SECTION_NAMES =
    "\0.dynstr\0.dynsym\0.dynamic\0.hash\0.gnu.version_r\0.gnu.version\0.shstrtab\0"_str;

constexpr usize LOAD_HEADER(0x40), DYNAMIC_HEADER(0x78);
constexpr usize DYNSTR(0xb0), DYNSYM(0x100), HASH(0x130), VERSYM(0x148), VERNEED(0x150);
constexpr usize DYNAMIC(0x170), SHSTR(0x230), SECTION_HEADERS(0x280);
constexpr u64   LOAD_ADDRESS(0x400000);
constexpr usize SECTION_SIZE(64), DYNAMIC_SIZE(16), DYNAMIC_COUNT(12);
constexpr usize RUNPATH_INDEX(9);
constexpr u32   RUNPATH_TAG(29), RPATH_TAG(15);
constexpr u32   RUNPATH_NAME(1), SYMBOL_NAME(21), NEEDED_NAME(27), SHARED_SUFFIX(17);

template<typename T>
void put_le(Vec<u8>& bytes, usize offset, T value) {
    const auto encoded = value.to_le_bytes();
    for (usize index {}; index < encoded.len(); ++index) bytes[offset + index] = encoded[index];
}

void put_text(Vec<u8>& bytes, usize offset, ref<str> value) {
    for (usize index {}; index < value.len(); ++index)
        bytes[offset + index] = value.as_bytes()[index];
}

auto address(usize offset) -> u64 {
    return LOAD_ADDRESS + u64(offset.to_primitive());
}

void program_header(Vec<u8>& bytes,
                    usize    entry,
                    u32      kind,
                    usize    offset,
                    usize    size,
                    u64      alignment) {
    put_le(bytes, entry, kind);
    put_le(bytes, entry + usize(4), u32(6));
    put_le(bytes, entry + usize(8), u64(offset.to_primitive()));
    put_le(bytes, entry + usize(16), address(offset));
    put_le(bytes, entry + usize(24), address(offset));
    put_le(bytes, entry + usize(32), u64(size.to_primitive()));
    put_le(bytes, entry + usize(40), u64(size.to_primitive()));
    put_le(bytes, entry + usize(48), alignment);
}

void section(Vec<u8>& bytes,
             usize    index,
             u32      name,
             u32      kind,
             u64      flags,
             usize    offset,
             usize    size,
             u32      link,
             u32      info,
             u64      alignment,
             u64      element_size) {
    const auto entry = SECTION_HEADERS + SECTION_SIZE * index;
    put_le(bytes, entry, name);
    put_le(bytes, entry + usize(4), kind);
    put_le(bytes, entry + usize(8), flags);
    if (flags != u64 {}) put_le(bytes, entry + usize(16), address(offset));
    put_le(bytes, entry + usize(24), u64(offset.to_primitive()));
    put_le(bytes, entry + usize(32), u64(size.to_primitive()));
    put_le(bytes, entry + usize(40), link);
    put_le(bytes, entry + usize(44), info);
    put_le(bytes, entry + usize(48), alignment);
    put_le(bytes, entry + usize(56), element_size);
}

void dynamic_entry(Vec<u8>& bytes, usize index, u32 tag, u64 value) {
    const auto offset = DYNAMIC + index * DYNAMIC_SIZE;
    put_le(bytes, offset, u64(tag.to_primitive()));
    put_le(bytes, offset + usize(8), value);
}

auto elf_with_runpath() -> Vec<u8> {
    auto bytes = Vec<u8>::make();
    bytes.resize(SECTION_HEADERS + SECTION_SIZE * usize(8), u8 {});
    put_text(bytes,
             usize {},
             "\x7f"
             "ELF\x02\x01\x01"_str);
    put_le(bytes, usize(16), u16(3));
    put_le(bytes, usize(18), u16(62));
    put_le(bytes, usize(20), u32(1));
    put_le(bytes, usize(32), u64(LOAD_HEADER.to_primitive()));
    put_le(bytes, usize(40), u64(SECTION_HEADERS.to_primitive()));
    put_le(bytes, usize(52), u16(64));
    put_le(bytes, usize(54), u16(56));
    put_le(bytes, usize(56), u16(2));
    put_le(bytes, usize(58), u16(64));
    put_le(bytes, usize(60), u16(8));
    put_le(bytes, usize(62), u16(7));

    program_header(bytes, LOAD_HEADER, u32(1), usize {}, SHSTR, u64(0x1000));
    program_header(bytes, DYNAMIC_HEADER, u32(2), DYNAMIC, DYNAMIC_SIZE * DYNAMIC_COUNT, u64(8));

    put_text(bytes, DYNSTR, DYNAMIC_STRINGS);
    put_text(bytes, SHSTR, SECTION_NAMES);
    put_le(bytes, DYNSYM + usize(24), SYMBOL_NAME);
    bytes[DYNSYM + usize(28)] = u8(0x12);
    put_le(bytes, HASH, u32(1));
    put_le(bytes, HASH + usize(4), u32(2));

    put_le(bytes, VERSYM + usize(2), u16(2));
    put_le(bytes, VERNEED, u16(1));
    put_le(bytes, VERNEED + usize(2), u16(1));
    put_le(bytes, VERNEED + usize(4), NEEDED_NAME);
    put_le(bytes, VERNEED + usize(8), u32(16));
    put_le(bytes, VERNEED + usize(22), u16(2));
    put_le(bytes, VERNEED + usize(24), SYMBOL_NAME);

    dynamic_entry(bytes, usize(0), u32(1), u64(NEEDED_NAME.to_primitive()));
    dynamic_entry(bytes, usize(1), u32(4), address(HASH));
    dynamic_entry(bytes, usize(2), u32(5), address(DYNSTR));
    dynamic_entry(bytes, usize(3), u32(6), address(DYNSYM));
    dynamic_entry(bytes, usize(4), u32(10), u64(DYNAMIC_STRINGS.len().to_primitive()));
    dynamic_entry(bytes, usize(5), u32(11), u64(24));
    dynamic_entry(bytes, usize(6), u32(0x6ffffffe), address(VERNEED));
    dynamic_entry(bytes, usize(7), u32(0x6fffffff), u64(1));
    dynamic_entry(bytes, usize(8), u32(0x6ffffff0), address(VERSYM));
    dynamic_entry(bytes, RUNPATH_INDEX, RUNPATH_TAG, u64(RUNPATH_NAME.to_primitive()));

    section(bytes,
            usize(1),
            u32(1),
            u32(3),
            u64(2),
            DYNSTR,
            DYNAMIC_STRINGS.len(),
            u32(0),
            u32(0),
            u64(1),
            u64(0));
    section(bytes,
            usize(2),
            u32(9),
            u32(11),
            u64(2),
            DYNSYM,
            usize(48),
            u32(1),
            u32(1),
            u64(8),
            u64(24));
    section(bytes,
            usize(3),
            u32(17),
            u32(6),
            u64(3),
            DYNAMIC,
            DYNAMIC_SIZE * DYNAMIC_COUNT,
            u32(1),
            u32(0),
            u64(8),
            u64(16));
    section(
        bytes, usize(4), u32(26), u32(5), u64(2), HASH, usize(20), u32(2), u32(0), u64(4), u64(4));
    section(bytes,
            usize(5),
            u32(32),
            u32(0x6ffffffe),
            u64(2),
            VERNEED,
            usize(32),
            u32(1),
            u32(1),
            u64(4),
            u64(0));
    section(bytes,
            usize(6),
            u32(47),
            u32(0x6fffffff),
            u64(2),
            VERSYM,
            usize(4),
            u32(2),
            u32(0),
            u64(2),
            u64(2));
    section(bytes,
            usize(7),
            u32(60),
            u32(3),
            u64(0),
            SHSTR,
            SECTION_NAMES.len(),
            u32(0),
            u32(0),
            u64(1),
            u64(0));
    return bytes;
}

void expect_unchanged(Vec<u8>& bytes, ref<str> expected, ref<str> desired) {
    auto original = bytes.clone();
    EXPECT_TRUE(
        lito::artifact::replace_elf_runpath(bytes.as_mut_slice().as_mut_ref(), expected, desired)
            .is_some());
    EXPECT_EQ(bytes.as_slice(), original.as_slice());
}

} // namespace

TEST(ElfInspect, ReadsOrderedDependenciesAndDistinctSearchPaths) {
    auto bytes = elf_with_runpath();
    dynamic_entry(bytes, usize(1), u32(1), u64(SYMBOL_NAME.to_primitive()));
    dynamic_entry(bytes, usize(10), u32(14), u64(SYMBOL_NAME.to_primitive()));
    auto info = lito::artifact::inspect_elf(bytes.as_slice()).unwrap();
    ASSERT_TRUE(info.is_some());
    EXPECT_EQ(info->arch.as_str(), "x86_64"_str);
    EXPECT_TRUE(info->dynamic);
    ASSERT_EQ(info->needed.len(), usize(2));
    EXPECT_EQ(info->needed[usize(0)].as_str(), "libfixture.so"_str);
    EXPECT_EQ(info->needed[usize(1)].as_str(), "probe"_str);
    ASSERT_TRUE(info->soname.is_some());
    EXPECT_EQ(info->soname->as_str(), "probe"_str);
    EXPECT_TRUE(info->interpreter.is_none());
    EXPECT_TRUE(info->rpath.is_none());
    ASSERT_TRUE(info->runpath.is_some());
    EXPECT_EQ(info->runpath->as_str(), BUILD_RUNPATH);

    dynamic_entry(bytes, RUNPATH_INDEX, RPATH_TAG, u64(RUNPATH_NAME.to_primitive()));
    auto legacy = lito::artifact::inspect_elf(bytes.as_slice()).unwrap();
    ASSERT_TRUE(legacy.is_some() && legacy->rpath.is_some());
    EXPECT_EQ(legacy->rpath->as_str(), BUILD_RUNPATH);
    EXPECT_TRUE(legacy->runpath.is_none());
}

TEST(ElfInspect, UsesProgramHeadersWithoutRequiringSections) {
    auto           bytes  = elf_with_runpath();
    constexpr auto loader = "/lib/ld-linux-aarch64.so.1\0"_str;
    put_le(bytes, usize(18), u16(183));
    put_le(bytes, usize(32), u64(SECTION_HEADERS.to_primitive()));
    put_le(bytes, usize(40), u64 {});
    put_le(bytes, usize(56), u16(3));
    put_le(bytes, usize(58), u16 {});
    put_le(bytes, usize(60), u16 {});
    put_le(bytes, usize(62), u16 {});
    put_text(bytes, SHSTR, loader);
    program_header(bytes, SECTION_HEADERS, u32(1), usize {}, bytes.len(), u64(0x1000));
    program_header(
        bytes, SECTION_HEADERS + usize(56), u32(2), DYNAMIC, DYNAMIC_SIZE * DYNAMIC_COUNT, u64(8));
    program_header(bytes, SECTION_HEADERS + usize(112), u32(3), SHSTR, loader.len(), u64(1));
    auto info = lito::artifact::inspect_elf(bytes.as_slice()).unwrap();
    ASSERT_TRUE(info.is_some());
    EXPECT_EQ(info->arch.as_str(), "aarch64"_str);
    ASSERT_TRUE(info->interpreter.is_some());
    EXPECT_EQ(info->interpreter->as_str(), "/lib/ld-linux-aarch64.so.1"_str);
    ASSERT_TRUE(info->runpath.is_some());
    EXPECT_EQ(info->runpath->as_str(), BUILD_RUNPATH);
    expect_unchanged(bytes, BUILD_RUNPATH, "$ORIGIN/lib"_str);
    bytes[SHSTR + loader.len() - usize(1)] = u8(42);
    EXPECT_TRUE(lito::artifact::inspect_elf(bytes.as_slice()).is_err());
}

TEST(ElfInspect, SkipsNonElfAndRelocatableFilesAndIdentifiesStaticBinaries) {
    EXPECT_TRUE(lito::artifact::inspect_elf("text"_str.as_bytes()).unwrap().is_none());
    auto bytes = elf_with_runpath();
    put_le(bytes, usize(16), u16(1));
    EXPECT_TRUE(lito::artifact::inspect_elf(bytes.as_slice()).unwrap().is_none());
    put_le(bytes, usize(16), u16(2));
    put_le(bytes, usize(56), u16(1));
    auto info = lito::artifact::inspect_elf(bytes.as_slice()).unwrap();
    ASSERT_TRUE(info.is_some());
    EXPECT_FALSE(info->dynamic);
    EXPECT_TRUE(info->needed.is_empty());
    EXPECT_TRUE(info->runpath.is_none());
}

TEST(ElfInspect, RejectsTruncatedHeadersAndInvalidDynamicData) {
    auto bytes = elf_with_runpath();
    EXPECT_TRUE(
        lito::artifact::inspect_elf(bytes.as_slice().subslice(usize {}, usize(16))).is_err());
    dynamic_entry(bytes, usize(0), u32(1), u64(DYNAMIC_STRINGS.len().to_primitive()));
    EXPECT_TRUE(lito::artifact::inspect_elf(bytes.as_slice()).is_err());

    bytes = elf_with_runpath();
    dynamic_entry(bytes, usize(2), u32(5), address(SECTION_HEADERS));
    EXPECT_TRUE(lito::artifact::inspect_elf(bytes.as_slice()).is_err());

    bytes = elf_with_runpath();
    dynamic_entry(bytes, usize(10), RUNPATH_TAG, u64(RUNPATH_NAME.to_primitive()));
    EXPECT_TRUE(lito::artifact::inspect_elf(bytes.as_slice()).is_err());
    dynamic_entry(bytes, usize(10), u32(1), u64(NEEDED_NAME.to_primitive()));
    dynamic_entry(bytes, usize(11), u32(1), u64(NEEDED_NAME.to_primitive()));
    EXPECT_TRUE(lito::artifact::inspect_elf(bytes.as_slice()).is_err());
}

TEST(ElfRunpath, AddsRunpathWhenOnlyOneTerminatorRemains) {
    auto bytes = elf_with_runpath();
    dynamic_entry(bytes, RUNPATH_INDEX, u32(14), u64(SYMBOL_NAME.to_primitive()));
    dynamic_entry(bytes, DYNAMIC_COUNT - usize(2), u32(0x6ffffffb), u64 {});
    constexpr auto desired = "$ORIGIN/../lib"_str;
    ASSERT_TRUE(lito::artifact::set_elf_runpath(bytes, desired).unwrap());

    auto info = lito::artifact::inspect_elf(bytes.as_slice()).unwrap();
    ASSERT_TRUE(info.is_some() && info->runpath.is_some());
    EXPECT_EQ(info->runpath->as_str(), desired);
    EXPECT_TRUE(info->rpath.is_none());
    ASSERT_TRUE(info->soname.is_some());
    EXPECT_EQ(info->soname->as_str(), "probe"_str);
    ASSERT_EQ(info->needed.len(), usize(1));
    EXPECT_EQ(info->needed[usize {}].as_str(), "libfixture.so"_str);

    auto installed = bytes.clone();
    EXPECT_FALSE(lito::artifact::set_elf_runpath(bytes, desired).unwrap());
    EXPECT_EQ(bytes.as_slice(), installed.as_slice());
}

TEST(ElfRunpath, PreservesRelroWhenTheDynamicTableIsFull) {
    auto bytes = elf_with_runpath();
    put_le(bytes, usize(32), u64(SECTION_HEADERS.to_primitive()));
    put_le(bytes, usize(40), u64 {});
    put_le(bytes, usize(56), u16(3));
    put_le(bytes, usize(58), u16 {});
    put_le(bytes, usize(60), u16 {});
    put_le(bytes, usize(62), u16 {});
    program_header(bytes, SECTION_HEADERS, u32(1), usize {}, SHSTR, u64(0x1000));
    program_header(
        bytes, SECTION_HEADERS + usize(56), u32(2), DYNAMIC, DYNAMIC_SIZE * DYNAMIC_COUNT, u64(8));
    program_header(bytes,
                   SECTION_HEADERS + usize(112),
                   u32(0x6474e552),
                   DYNAMIC,
                   DYNAMIC_SIZE * DYNAMIC_COUNT,
                   u64(1));
    dynamic_entry(bytes, RUNPATH_INDEX, u32(14), u64(SYMBOL_NAME.to_primitive()));
    const auto last = DYNAMIC_COUNT - usize(2);
    dynamic_entry(bytes, last, u32(0x6ffffffb), u64 {});
    auto original = bytes.clone();
    EXPECT_TRUE(lito::artifact::set_elf_runpath(bytes, "$ORIGIN"_str).is_err());
    EXPECT_EQ(bytes.as_slice(), original.as_slice());

    dynamic_entry(bytes, last, u32(0x6ffffff9), u64 {});
    ASSERT_TRUE(lito::artifact::set_elf_runpath(bytes, "$ORIGIN"_str).unwrap());
    EXPECT_EQ(bytes[DYNAMIC + last * DYNAMIC_SIZE], u8(29));
    auto info = lito::artifact::inspect_elf(bytes.as_slice()).unwrap();
    ASSERT_TRUE(info.is_some() && info->runpath.is_some());
    EXPECT_EQ(info->runpath->as_str(), "$ORIGIN"_str);
}

TEST(ElfRunpath, ConvertsLegacyPathEvenWhenTheValueIsUnchanged) {
    auto bytes = elf_with_runpath();
    dynamic_entry(bytes, RUNPATH_INDEX, RPATH_TAG, u64(RUNPATH_NAME.to_primitive()));
    ASSERT_TRUE(lito::artifact::set_elf_runpath(bytes, BUILD_RUNPATH).unwrap());
    auto info = lito::artifact::inspect_elf(bytes.as_slice()).unwrap();
    ASSERT_TRUE(info.is_some() && info->runpath.is_some());
    EXPECT_EQ(info->runpath->as_str(), BUILD_RUNPATH);
    EXPECT_TRUE(info->rpath.is_none());
}

TEST(ElfRunpath, PreservesSharedStringsAndFollowingEntriesAcrossEdits) {
    auto bytes = elf_with_runpath();
    dynamic_entry(bytes, RUNPATH_INDEX + usize(1), u32(14), u64(SHARED_SUFFIX.to_primitive()));
    for (auto desired : { "$ORIGIN"_str, "$ORIGIN/../../../../../lib:$ORIGIN"_str, ""_str }) {
        ASSERT_TRUE(lito::artifact::set_elf_runpath(bytes, desired).unwrap());
        auto info = lito::artifact::inspect_elf(bytes.as_slice()).unwrap();
        ASSERT_TRUE(info.is_some() && info->soname.is_some());
        EXPECT_EQ(info->soname->as_str(), "lib"_str);
        ASSERT_EQ(info->needed.len(), usize(1));
        EXPECT_EQ(info->needed[usize {}].as_str(), "libfixture.so"_str);
        EXPECT_TRUE(info->rpath.is_none());
        ASSERT_EQ(info->runpath.is_none(), desired.is_empty());
        if (! desired.is_empty()) EXPECT_EQ(info->runpath->as_str(), desired);
    }
    auto removed = bytes.clone();
    EXPECT_FALSE(lito::artifact::set_elf_runpath(bytes, ""_str).unwrap());
    EXPECT_EQ(bytes.as_slice(), removed.as_slice());
}

TEST(ElfRunpath, RejectsUnterminatedDynamicTableWithoutModifyingInput) {
    auto bytes = elf_with_runpath();
    for (auto i = RUNPATH_INDEX + usize(1); i < DYNAMIC_COUNT; ++i)
        dynamic_entry(bytes, i, u32(1), u64(NEEDED_NAME.to_primitive()));
    auto original = bytes.clone();
    EXPECT_TRUE(lito::artifact::set_elf_runpath(bytes, "$ORIGIN"_str).is_err());
    EXPECT_EQ(bytes.as_slice(), original.as_slice());
}

TEST(ElfRunpath, ReplacesAnEqualOrShorterStringAndClearsTheOldTail) {
    for (auto desired : { "/stage/released/lib"_str, "$ORIGIN/lib"_str }) {
        auto       bytes    = elf_with_runpath();
        auto       expected = bytes.clone();
        const auto offset   = DYNSTR + usize(RUNPATH_NAME.to_primitive());
        for (usize index {}; index < BUILD_RUNPATH.len(); ++index) expected[offset + index] = u8 {};
        put_text(expected, offset, desired);
        auto reason = lito::artifact::replace_elf_runpath(
            bytes.as_mut_slice().as_mut_ref(), BUILD_RUNPATH, desired);
        ASSERT_TRUE(reason.is_none()) << (reason.is_some() ? *reason : ""_str);
        EXPECT_EQ(bytes.as_slice(), expected.as_slice());
    }
}

TEST(ElfRunpath, DeclinesWhenTheExistingPathDoesNotMatchOrTheReplacementDoesNotFit) {
    auto bytes = elf_with_runpath();
    expect_unchanged(bytes, "/old/receipt/lib"_str, "$ORIGIN/lib"_str);
    expect_unchanged(bytes, BUILD_RUNPATH, "/much/longer/installed/release/lib"_str);
    expect_unchanged(bytes, BUILD_RUNPATH, ""_str);
}

TEST(ElfRunpath, DeclinesMissingLegacyAndDuplicateTags) {
    auto bytes = elf_with_runpath();
    dynamic_entry(bytes, RUNPATH_INDEX, u32(0), u64(0));
    expect_unchanged(bytes, BUILD_RUNPATH, "$ORIGIN/lib"_str);

    dynamic_entry(bytes, RUNPATH_INDEX, RPATH_TAG, u64(RUNPATH_NAME.to_primitive()));
    expect_unchanged(bytes, BUILD_RUNPATH, "$ORIGIN/lib"_str);

    dynamic_entry(bytes, RUNPATH_INDEX, RUNPATH_TAG, u64(RUNPATH_NAME.to_primitive()));
    dynamic_entry(bytes, RUNPATH_INDEX + usize(1), RUNPATH_TAG, u64(RUNPATH_NAME.to_primitive()));
    expect_unchanged(bytes, BUILD_RUNPATH, "$ORIGIN/lib"_str);
}

TEST(ElfRunpath, DeclinesMalformedRangesAndMismatchedSections) {
    auto bytes = elf_with_runpath();
    put_le(bytes, LOAD_HEADER + usize(32), u64(0x10000));
    expect_unchanged(bytes, BUILD_RUNPATH, "$ORIGIN/lib"_str);

    bytes = elf_with_runpath();
    put_le(bytes, SECTION_HEADERS + SECTION_SIZE + usize(24), u64(DYNSTR.to_primitive() + 1));
    expect_unchanged(bytes, BUILD_RUNPATH, "$ORIGIN/lib"_str);

    bytes = elf_with_runpath();
    put_le(bytes, VERNEED + usize(8), u32(0xfffffff0));
    expect_unchanged(bytes, BUILD_RUNPATH, "$ORIGIN/lib"_str);
}

TEST(ElfRunpath, DeclinesAnotherLoaderAddressPointingIntoTheStringTable) {
    auto bytes = elf_with_runpath();
    dynamic_entry(bytes, RUNPATH_INDEX + usize(1), u32(12), address(DYNSTR + usize(10)));
    expect_unchanged(bytes, BUILD_RUNPATH, "$ORIGIN/lib"_str);
}

TEST(ElfRunpath, DeclinesSharedDynamicStringsAndSuffixes) {
    auto bytes = elf_with_runpath();
    dynamic_entry(bytes, RUNPATH_INDEX + usize(1), u32(14), u64(RUNPATH_NAME.to_primitive()));
    expect_unchanged(bytes, BUILD_RUNPATH, "$ORIGIN/lib"_str);

    bytes = elf_with_runpath();
    put_le(bytes, DYNSYM + usize(24), SHARED_SUFFIX);
    expect_unchanged(bytes, BUILD_RUNPATH, "$ORIGIN/lib"_str);

    bytes = elf_with_runpath();
    dynamic_entry(bytes, RUNPATH_INDEX, RUNPATH_TAG, u64(RUNPATH_NAME.to_primitive() + 6));
    put_le(bytes, DYNSYM + usize(24), RUNPATH_NAME);
    expect_unchanged(bytes, "/original/lib"_str, "$ORIGIN/lib"_str);

    bytes = elf_with_runpath();
    put_le(bytes, VERNEED + usize(24), SHARED_SUFFIX);
    expect_unchanged(bytes, BUILD_RUNPATH, "$ORIGIN/lib"_str);
}
