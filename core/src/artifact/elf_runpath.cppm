export module lito.core:artifact.elf_runpath;

import rstd;

using namespace rstd::prelude;
using namespace rstd::literals;

namespace lito::artifact
{

using ElfWord = rstd::uint64_t;

constexpr ElfWord ELF_HEADER_SIZE     = 64;
constexpr ElfWord PROGRAM_HEADER_SIZE = 56;
constexpr ElfWord SECTION_HEADER_SIZE = 64;
constexpr ElfWord DYNAMIC_ENTRY_SIZE  = 16;
constexpr ElfWord SYMBOL_ENTRY_SIZE   = 24;

constexpr ElfWord PT_LOAD    = 1;
constexpr ElfWord PT_DYNAMIC = 2;
constexpr ElfWord PT_INTERP  = 3;

constexpr ElfWord SHT_STRTAB      = 3;
constexpr ElfWord SHT_HASH        = 5;
constexpr ElfWord SHT_DYNAMIC     = 6;
constexpr ElfWord SHT_NOTE        = 7;
constexpr ElfWord SHT_NOBITS      = 8;
constexpr ElfWord SHT_DYNSYM      = 11;
constexpr ElfWord SHF_ALLOC       = 2;
constexpr ElfWord SHF_INFO_LINK   = 0x40;
constexpr ElfWord SHT_GNU_HASH    = 0x6ffffff6;
constexpr ElfWord SHT_GNU_VERDEF  = 0x6ffffffd;
constexpr ElfWord SHT_GNU_VERNEED = 0x6ffffffe;
constexpr ElfWord SHT_GNU_VERSYM  = 0x6fffffff;

constexpr ElfWord DT_NULL       = 0;
constexpr ElfWord DT_NEEDED     = 1;
constexpr ElfWord DT_HASH       = 4;
constexpr ElfWord DT_STRTAB     = 5;
constexpr ElfWord DT_SYMTAB     = 6;
constexpr ElfWord DT_STRSZ      = 10;
constexpr ElfWord DT_SYMENT     = 11;
constexpr ElfWord DT_SONAME     = 14;
constexpr ElfWord DT_RPATH      = 15;
constexpr ElfWord DT_TEXTREL    = 22;
constexpr ElfWord DT_RUNPATH    = 29;
constexpr ElfWord DT_FLAGS      = 30;
constexpr ElfWord DF_TEXTREL    = 4;
constexpr ElfWord DT_GNU_HASH   = 0x6ffffef5;
constexpr ElfWord DT_VERSYM     = 0x6ffffff0;
constexpr ElfWord DT_VERDEF     = 0x6ffffffc;
constexpr ElfWord DT_VERDEFNUM  = 0x6ffffffd;
constexpr ElfWord DT_VERNEED    = 0x6ffffffe;
constexpr ElfWord DT_VERNEEDNUM = 0x6fffffff;

struct ElfRange {
    ElfWord offset {};
    ElfWord size {};

    auto end() const -> ElfWord { return offset + size; }

    auto fits(ElfWord file_size) const -> bool {
        return offset <= file_size && size <= file_size - offset;
    }

    auto overlaps(ElfRange other) const -> bool {
        return size != 0 && other.size != 0 && offset < other.end() && other.offset < end();
    }

    auto operator==(const ElfRange&) const -> bool = default;
};

struct ElfSegment {
    ElfWord  type;
    ElfRange file;
    ElfWord  address;
    ElfWord  memory_size;
};

struct ElfSection {
    ElfWord  type;
    ElfWord  flags;
    ElfWord  address;
    ElfRange file;
    ElfWord  link;
    ElfWord  info;
    ElfWord  entry_size;
    ElfWord  name;
};

struct ElfImage {
    slice<u8>       bytes;
    ElfRange        program_headers;
    ElfRange        section_headers;
    ElfRange        dynamic;
    Vec<ElfSegment> segments;
    Vec<ElfSection> sections;
    ElfWord         section_names {};

    auto read(ElfWord offset, unsigned width) const -> ElfWord {
        ElfWord value = 0;
        for (unsigned i = 0; i < width; ++i)
            value |= ElfWord(bytes[usize(offset + i)].to_primitive()) << (8 * i);
        return value;
    }

    auto map(ElfWord address, ElfWord size) const -> Option<ElfRange> {
        auto result = Option<ElfRange> {};
        if (size == 0 || ! ElfRange { address, size }.fits(ElfWord(-1))) return result;
        for (const auto& segment : segments) {
            if (segment.type != PT_LOAD ||
                ! ElfRange { segment.address, segment.memory_size }.overlaps({ address, size }))
                continue;
            if (result.is_some() || address < segment.address) return None();
            const auto delta = address - segment.address;
            if (delta > segment.file.size || size > segment.file.size - delta) return None();
            result = Some(ElfRange { segment.file.offset + delta, size });
        }
        return result;
    }

    auto find_section(ElfWord type, ElfWord address) const -> Option<ElfWord> {
        auto result = Option<ElfWord> {};
        for (usize i { 1 }; i < sections.len(); ++i) {
            if (sections[i].type != type || sections[i].address != address) continue;
            if (result.is_some()) return None();
            result = Some(ElfWord(i.to_primitive()));
        }
        return result;
    }

    auto section(ElfWord index) const -> const ElfSection& { return sections[usize(index)]; }

    auto is_mapped(const ElfSection& section) const -> bool {
        auto mapped = map(section.address, section.file.size);
        return (section.flags & SHF_ALLOC) != 0 && mapped.is_some() && *mapped == section.file;
    }

    auto string_at(ElfRange table, ElfWord index) const -> Option<ref<str>> {
        if (index >= table.size) return None();
        const auto begin = table.offset + index;
        auto       end   = begin;
        while (end < table.end() && bytes[usize(end)] != u8 {}) ++end;
        if (end == table.end()) return None();
        return rstd::str_::from_utf8(bytes.get(usize(begin), usize(end - begin)).unwrap()).ok();
    }

    auto string_equals(ElfRange table, ElfWord index, ref<str> string) const -> bool {
        auto value = string_at(table, index);
        return value.is_some() && *value == string;
    }

    auto parse_program_headers() -> bool {
        const auto file_size = bytes.len().to_primitive();
        if (file_size < ELF_HEADER_SIZE || read(0, 4) != 0x464c457f || read(4, 3) != 0x010102 ||
            (read(7, 1) != 0 && read(7, 1) != 3) || read(8, 1) != 0 ||
            (read(16, 2) != 2 && read(16, 2) != 3) || (read(18, 2) != 62 && read(18, 2) != 183) ||
            read(20, 4) != 1 || read(52, 2) != ELF_HEADER_SIZE ||
            read(54, 2) != PROGRAM_HEADER_SIZE)
            return false;

        program_headers = { read(32, 8), read(56, 2) * PROGRAM_HEADER_SIZE };
        if (program_headers.size == 0 || ! program_headers.fits(file_size) ||
            program_headers.offset < ELF_HEADER_SIZE)
            return false;

        bool loadable        = false;
        auto dynamic_address = ElfWord {};
        for (auto offset = program_headers.offset; offset < program_headers.end();
             offset += PROGRAM_HEADER_SIZE) {
            auto segment = ElfSegment {
                .type        = read(offset, 4),
                .file        = { read(offset + 8, 8), read(offset + 32, 8) },
                .address     = read(offset + 16, 8),
                .memory_size = read(offset + 40, 8),
            };
            if (! segment.file.fits(file_size) ||
                ! ElfRange { segment.address, segment.memory_size }.fits(ElfWord(-1)) ||
                (segment.type == PT_LOAD && segment.file.size > segment.memory_size))
                return false;
            if (segment.type == PT_LOAD) loadable = true;
            if (segment.type == PT_DYNAMIC) {
                if (dynamic.size != 0 || segment.file.size == 0 ||
                    segment.file.size != segment.memory_size ||
                    segment.file.size % DYNAMIC_ENTRY_SIZE != 0)
                    return false;
                dynamic         = segment.file;
                dynamic_address = segment.address;
            }
            segments.push(rstd::move(segment));
        }
        if (dynamic.size == 0) return loadable;
        auto mapped_dynamic = map(dynamic_address, dynamic.size);
        return mapped_dynamic.is_some() && *mapped_dynamic == dynamic;
    }

    // Only rewriting requires section headers to establish ownership of the string.
    auto parse_sections() -> bool {
        const auto file_size = bytes.len().to_primitive();
        section_headers      = { read(40, 8), read(60, 2) * SECTION_HEADER_SIZE };
        section_names        = read(62, 2);
        if (read(58, 2) != SECTION_HEADER_SIZE || section_headers.size == 0 ||
            ! section_headers.fits(file_size) || section_headers.offset < ELF_HEADER_SIZE ||
            program_headers.overlaps(section_headers) || section_names >= read(60, 2))
            return false;

        for (auto offset = section_headers.offset; offset < section_headers.end();
             offset += SECTION_HEADER_SIZE) {
            auto section = ElfSection {
                .type       = read(offset + 4, 4),
                .flags      = read(offset + 8, 8),
                .address    = read(offset + 16, 8),
                .file       = { read(offset + 24, 8), read(offset + 32, 8) },
                .link       = read(offset + 40, 4),
                .info       = read(offset + 44, 4),
                .entry_size = read(offset + 56, 8),
                .name       = read(offset, 4),
            };
            if ((section.type != SHT_NOBITS && ! section.file.fits(file_size)) ||
                section.link >= read(60, 2))
                return false;
            sections.push(rstd::move(section));
        }
        return section(0).type == 0 &&
               (section_names == 0 || section(section_names).type == SHT_STRTAB);
    }
};

using ElfDynamicValues = rstd::collections::HashMap<u64, u64>;

constexpr auto string_tag(ElfWord tag) -> bool {
    return tag == DT_NEEDED || tag == DT_SONAME || tag == 0x6ffffefa || tag == 0x6ffffefb ||
           tag == 0x6ffffefc || tag == 0x7ffffffd || tag == 0x7fffffff;
}

constexpr auto supported_dynamic_tag(ElfWord tag) -> bool {
    if (tag <= 30) return true;
    switch (tag) {
    case 32:
    case 33:
    case 34: // Preinit array and symbol section indexes.
    case 35:
    case 36:
    case 37: // RELR table.
    case DT_GNU_HASH:
    case 0x6ffffef6:
    case 0x6ffffef7: // TLS descriptors.
    case DT_VERSYM:
    case 0x6ffffff9:
    case 0x6ffffffa:
    case 0x6ffffffb: // RELACOUNT, RELCOUNT, FLAGS_1.
    case DT_VERDEF:
    case DT_VERDEFNUM:
    case DT_VERNEED:
    case DT_VERNEEDNUM: return true;
    default: return string_tag(tag);
    }
}

auto dynamic_value(const ElfDynamicValues& values, ElfWord tag) -> ElfWord {
    auto found = values.get(u64(tag));
    return found.is_some() ? (*found)->to_primitive() : 0;
}

struct ElfStringReference {
    ElfWord tag;
    ElfWord index;
};

enum class ElfAccess
{
    Inspect,
    Rewrite,
    Edit
};

struct ElfDynamicTable {
    ElfDynamicValues        values = ElfDynamicValues::make();
    Vec<ElfStringReference> references;
    ElfRange                strings;
    ElfWord                 terminator {};
    ElfWord                 path_entry {};
    ElfWord                 count_hint {};

    auto parse(const ElfImage& image, ElfAccess access) -> Option<ref<str>> {
        bool terminated = false;
        for (auto offset = image.dynamic.offset; offset < image.dynamic.end();
             offset += DYNAMIC_ENTRY_SIZE) {
            const auto tag   = image.read(offset, 8);
            const auto value = image.read(offset + 8, 8);
            if (tag == DT_NULL) {
                terminator = offset;
                terminated = true;
                break;
            }
            if (access != ElfAccess::Inspect) {
                if (tag == DT_RPATH && access == ElfAccess::Rewrite)
                    return Some("ELF contains a legacy RPATH tag"_str);
                if (tag == DT_TEXTREL || (tag == DT_FLAGS && (value & DF_TEXTREL) != 0))
                    return Some("ELF contains text relocations"_str);
                if (! supported_dynamic_tag(tag)) return Some("unsupported ELF dynamic tag"_str);
                if (tag == DT_RPATH || tag == DT_RUNPATH) {
                    if (path_entry != 0) return Some("ambiguous ELF runtime search path"_str);
                    path_entry = offset;
                }
                if (tag == 0x6ffffff9 || tag == 0x6ffffffa) count_hint = offset;
            }
            if (string_tag(tag) || tag == DT_RPATH || tag == DT_RUNPATH)
                references.push(ElfStringReference { tag, value });
            if (string_tag(tag)) continue;
            if (access == ElfAccess::Inspect && tag != DT_STRTAB && tag != DT_STRSZ) continue;
            if (values.get(u64(tag)).is_some()) return Some("duplicate ELF dynamic tag"_str);
            values.insert(u64(tag), u64(value));
        }
        if (! terminated) return Some("unterminated ELF dynamic table"_str);
        const auto address = dynamic_value(values, DT_STRTAB);
        const auto size    = dynamic_value(values, DT_STRSZ);
        if (references.is_empty() && address == 0 && size == 0 && access == ElfAccess::Inspect)
            return None();
        if (address == 0 || size == 0) return Some("missing ELF dynamic string table"_str);
        const auto mapped = image.map(address, size);
        if (mapped.is_none() || image.read(mapped->offset, 1) != 0 ||
            image.read(mapped->end() - 1, 1) != 0)
            return Some("invalid ELF dynamic string table"_str);
        strings = *mapped;
        return None();
    }
};

auto check_dynamic_addresses(const ElfImage&         image,
                             const ElfDynamicValues& values,
                             ElfRange                strings) -> bool {
    struct DynamicData {
        ElfWord address_tag;
        ElfWord size_tag;
    };
    constexpr DynamicData arrays[] = {
        { 7, 8 },   // RELA, RELASZ
        { 17, 18 }, // REL, RELSZ
        { 23, 2 },  // JMPREL, PLTRELSZ
        { 25, 27 }, // INIT_ARRAY, INIT_ARRAYSZ
        { 26, 28 }, // FINI_ARRAY, FINI_ARRAYSZ
        { 32, 33 }, // PREINIT_ARRAY, PREINIT_ARRAYSZ
        { 36, 35 }, // RELR, RELRSZ
    };
    for (auto array : arrays) {
        const auto address = dynamic_value(values, array.address_tag);
        const auto size    = dynamic_value(values, array.size_tag);
        if (address == 0 && size == 0) continue;
        const auto range = ElfRange { address, size == 0 ? 1 : size };
        if (address == 0 || ! range.fits(ElfWord(-1)) || range.overlaps(strings)) return false;
        if (size != 0 && image.map(address, size).is_none()) return false;
    }

    // PLTGOT, INIT, FINI, DEBUG, SYMTAB_SHNDX, TLSDESC_PLT and TLSDESC_GOT have no size tag.
    constexpr ElfWord pointers[] = { 3, 12, 13, 21, 34, 0x6ffffef6, 0x6ffffef7 };
    for (auto tag : pointers) {
        const auto address = dynamic_value(values, tag);
        if (address >= strings.offset && address < strings.end()) return false;
    }
    return true;
}

struct ElfStringUse {
    ElfRange strings;
    ElfWord  start;
    ElfWord  end;

    auto allows(ElfWord index) const -> bool {
        return index < strings.size && (index < start || index >= end);
    }
};

auto check_hash(const ElfImage& image, const ElfDynamicValues& dynamic, ElfWord symbol_index)
    -> bool {
    const auto symbol_count = image.section(symbol_index).file.size / SYMBOL_ENTRY_SIZE;
    const auto sysv_address = dynamic_value(dynamic, DT_HASH);
    const auto gnu_address  = dynamic_value(dynamic, DT_GNU_HASH);
    if (sysv_address == 0 && gnu_address == 0) return false;

    if (sysv_address != 0) {
        auto index = image.find_section(SHT_HASH, sysv_address);
        if (index.is_none()) return false;
        const auto& section = image.section(*index);
        if (section.link != symbol_index || ! image.is_mapped(section) || section.file.size < 8)
            return false;
        const auto buckets = image.read(section.file.offset, 4);
        const auto chains  = image.read(section.file.offset + 4, 4);
        if (buckets == 0 || chains != symbol_count ||
            section.file.size != (2 + buckets + chains) * 4)
            return false;
        for (auto offset = section.file.offset + 8; offset < section.file.end(); offset += 4)
            if (image.read(offset, 4) >= symbol_count) return false;
    }

    if (gnu_address != 0) {
        auto index = image.find_section(SHT_GNU_HASH, gnu_address);
        if (index.is_none()) return false;
        const auto& section = image.section(*index);
        if (section.link != symbol_index || ! image.is_mapped(section) || section.file.size < 16)
            return false;
        auto       begin         = section.file.offset;
        const auto buckets       = image.read(begin, 4);
        const auto symbol_offset = image.read(begin + 4, 4);
        const auto bloom         = image.read(begin + 8, 4);
        if (buckets == 0 || bloom == 0 || (bloom & (bloom - 1)) != 0 ||
            symbol_offset > symbol_count)
            return false;
        const auto chains = symbol_count - symbol_offset;
        if (section.file.size != 16 + bloom * 8 + buckets * 4 + chains * 4) return false;
        auto bucket_offset = begin + 16 + bloom * 8;
        for (ElfWord i = 0; i < buckets; ++i) {
            const auto symbol = image.read(bucket_offset + i * 4, 4);
            if (symbol != 0 && (symbol < symbol_offset || symbol >= symbol_count)) return false;
        }
        if (chains != 0 && (image.read(section.file.end() - 4, 4) & 1) == 0) return false;
    }
    return true;
}

auto check_versions(const ElfImage&     image,
                    const ElfSection&   section,
                    ElfWord             count,
                    const ElfStringUse& strings) -> bool {
    const auto version_need = section.type == SHT_GNU_VERNEED;
    const auto entry_size   = version_need ? ElfWord(16) : ElfWord(20);
    const auto aux_size     = version_need ? ElfWord(16) : ElfWord(8);
    auto       offset       = section.file.offset;
    const auto end          = section.file.end();
    if (count == 0 || count != section.info || count > section.file.size / entry_size ||
        ! image.is_mapped(section))
        return false;
    for (ElfWord i = 0; i < count; ++i) {
        if (end - offset < entry_size || image.read(offset, 2) != 1) return false;
        const auto aux_count = image.read(offset + (version_need ? 2 : 6), 2);
        const auto aux_delta = image.read(offset + (version_need ? 8 : 12), 4);
        const auto next      = image.read(offset + entry_size - 4, 4);
        if (version_need && ! strings.allows(image.read(offset + 4, 4))) return false;
        if (i + 1 == count ? next != 0 : next < entry_size || next > end - offset) return false;
        const auto entry_end = next == 0 ? end : offset + next;
        if (aux_count == 0 || aux_delta < entry_size || aux_delta > entry_end - offset)
            return false;
        auto aux_offset = offset + aux_delta;
        for (ElfWord j = 0; j < aux_count; ++j) {
            if (entry_end - aux_offset < aux_size ||
                ! strings.allows(image.read(aux_offset + (version_need ? 8 : 0), 4)))
                return false;
            const auto aux_next = image.read(aux_offset + aux_size - 4, 4);
            if (j + 1 == aux_count ? aux_next != 0
                                   : aux_next < aux_size || aux_next > entry_end - aux_offset)
                return false;
            aux_offset += aux_next;
        }
        offset += next;
    }
    return true;
}

auto check_version_section(const ElfImage&         image,
                           const ElfDynamicValues& dynamic,
                           ElfWord                 string_index,
                           const ElfStringUse&     strings,
                           ElfWord                 type,
                           ElfWord                 address_tag,
                           ElfWord                 count_tag) -> bool {
    const auto address = dynamic_value(dynamic, address_tag);
    const auto count   = dynamic_value(dynamic, count_tag);
    if (address == 0) return count == 0;
    auto index = image.find_section(type, address);
    if (index.is_none()) return false;
    const auto& section = image.section(*index);
    return section.link == string_index && check_versions(image, section, count, strings);
}

auto check_sections(const ElfImage&         image,
                    const ElfDynamicValues& dynamic,
                    ElfWord                 string_index,
                    const ElfStringUse&     strings) -> bool {
    const auto& string_section = image.section(string_index);
    if (string_index == image.section_names || string_section.flags != SHF_ALLOC ||
        strings.strings.overlaps({ 0, ELF_HEADER_SIZE }) ||
        strings.strings.overlaps(image.program_headers) ||
        strings.strings.overlaps(image.section_headers))
        return false;

    auto load_count = usize {};
    for (const auto& segment : image.segments) {
        if (! segment.file.overlaps(strings.strings)) continue;
        if (segment.type != PT_LOAD) return false;
        ++load_count;
    }
    if (load_count != usize(1)) return false;

    auto symbol_index = image.find_section(SHT_DYNSYM, dynamic_value(dynamic, DT_SYMTAB));
    if (symbol_index.is_none()) return false;
    const auto& symbols = image.section(*symbol_index);
    if (symbols.link != string_index || ! image.is_mapped(symbols) ||
        symbols.entry_size != SYMBOL_ENTRY_SIZE || symbols.file.size % SYMBOL_ENTRY_SIZE != 0 ||
        dynamic_value(dynamic, DT_SYMENT) != SYMBOL_ENTRY_SIZE)
        return false;
    for (auto offset = symbols.file.offset; offset < symbols.file.end();
         offset += SYMBOL_ENTRY_SIZE)
        if (! strings.allows(image.read(offset, 4))) return false;

    const auto version_symbols = dynamic_value(dynamic, DT_VERSYM);
    if (version_symbols != 0) {
        auto index = image.find_section(SHT_GNU_VERSYM, version_symbols);
        if (index.is_none()) return false;
        const auto& versions = image.section(*index);
        if (versions.link != *symbol_index || ! image.is_mapped(versions) ||
            versions.file.size != (symbols.file.size / SYMBOL_ENTRY_SIZE) * 2)
            return false;
    }

    bool found_dynamic = false;
    for (usize i { 1 }; i < image.sections.len(); ++i) {
        const auto& section = image.sections[i];
        if (i.to_primitive() == string_index) continue;
        if ((section.type != SHT_NOBITS && section.file.overlaps(strings.strings)) ||
            ((section.flags & SHF_INFO_LINK) != 0 && section.info == string_index))
            return false;
        if (section.type == SHT_NOTE && (section.flags & SHF_ALLOC) != 0) {
            if (image.section_names == 0) return false;
            const auto names = image.section(image.section_names).file;
            if (! image.string_equals(names, section.name, ".note.ABI-tag"_str) &&
                ! image.string_equals(names, section.name, ".note.gnu.build-id"_str) &&
                ! image.string_equals(names, section.name, ".note.gnu.property"_str))
                return false;
        }
        if (section.type == SHT_DYNAMIC) {
            if (found_dynamic || section.link != string_index || section.file != image.dynamic ||
                section.entry_size != DYNAMIC_ENTRY_SIZE || ! image.is_mapped(section))
                return false;
            found_dynamic = true;
        } else if (section.link == string_index && i.to_primitive() != *symbol_index) {
            if (section.type == SHT_GNU_VERDEF && section.address != 0 &&
                section.address == dynamic_value(dynamic, DT_VERDEF))
                continue;
            if (section.type == SHT_GNU_VERNEED && section.address != 0 &&
                section.address == dynamic_value(dynamic, DT_VERNEED))
                continue;
            return false;
        }
    }
    return found_dynamic && check_hash(image, dynamic, *symbol_index) &&
           check_version_section(
               image, dynamic, string_index, strings, SHT_GNU_VERDEF, DT_VERDEF, DT_VERDEFNUM) &&
           check_version_section(
               image, dynamic, string_index, strings, SHT_GNU_VERNEED, DT_VERNEED, DT_VERNEEDNUM);
}

auto owns_search_path(const ElfImage&        image,
                      const ElfDynamicTable& dynamic,
                      ElfWord                index,
                      ElfWord                path,
                      ElfWord                length) -> bool {
    const auto strings = dynamic.strings;
    const auto address = dynamic_value(dynamic.values, DT_STRTAB);
    if (! check_dynamic_addresses(image, dynamic.values, { address, strings.size })) return false;
    auto start = path;
    while (start > 0 && image.read(strings.offset + start - 1, 1) != 0) --start;
    const auto uses = ElfStringUse { strings, start, path + length };
    for (const auto& reference : dynamic.references)
        if (reference.tag != DT_RUNPATH && reference.tag != DT_RPATH &&
            ! uses.allows(reference.index))
            return false;
    return check_sections(image, dynamic.values, index, uses);
}

} // namespace lito::artifact

export namespace lito::artifact
{

struct ElfInfo {
    String         arch;
    bool           dynamic;
    Vec<String>    needed;
    Option<String> soname;
    Option<String> interpreter;
    Option<String> rpath;
    Option<String> runpath;
};

auto inspect_elf(ref<u8[]> bytes) -> Result<Option<ElfInfo>, String> {
    auto image = ElfImage { .bytes = bytes };
    if (bytes.len() < usize(4) || image.read(0, 4) != 0x464c457f) return Ok(None());
    if (bytes.len() < usize(ELF_HEADER_SIZE)) return Err("truncated ELF header"_Str);
    const auto type = image.read(16, 2);
    if (type == 1 || type == 4) return Ok(None());
    if (! image.parse_program_headers())
        return Err("unsupported or invalid ELF program headers"_Str);

    auto info = ElfInfo {
        .arch    = image.read(18, 2) == 62 ? "x86_64"_Str : "aarch64"_Str,
        .dynamic = image.dynamic.size != 0,
    };
    for (const auto& segment : image.segments) {
        if (segment.type != PT_INTERP) continue;
        auto path = image.string_at(segment.file, 0);
        if (info.interpreter.is_some() || path.is_none() || path->is_empty() ||
            path->len().to_primitive() + 1 != segment.file.size)
            return Err("invalid ELF interpreter"_Str);
        info.interpreter = Some(String::make(*path));
    }
    if (! info.dynamic) return Ok(Some(rstd::move(info)));

    auto table = ElfDynamicTable {};
    auto error = table.parse(image, ElfAccess::Inspect);
    if (error.is_some()) return Err(String::make(*error));
    for (const auto& entry : table.references) {
        auto name = image.string_at(table.strings, entry.index);
        if (name.is_none()) return Err("invalid ELF dynamic string"_Str);
        if (entry.tag == DT_NEEDED) {
            if (name->is_empty()) return Err("empty ELF dependency name"_Str);
            info.needed.push(String::make(*name));
        } else if (entry.tag == DT_SONAME || entry.tag == DT_RPATH || entry.tag == DT_RUNPATH) {
            auto& field = entry.tag == DT_SONAME  ? info.soname
                          : entry.tag == DT_RPATH ? info.rpath
                                                  : info.runpath;
            if (field.is_some()) return Err("duplicate ELF dynamic string tag"_Str);
            field = Some(String::make(*name));
        }
    }
    return Ok(Some(rstd::move(info)));
}

auto set_elf_runpath(Vec<u8>& bytes, ref<str> desired) -> Result<bool, String>;

// Declines without changing any bytes when the RUNPATH string cannot be replaced safely.
auto replace_elf_runpath(mut_ref<u8[]> bytes, ref<str> expected, ref<str> desired)
    -> Option<ref<str>> {
    if (desired.is_empty()) return Some("removing the RUNPATH tag requires linking"_str);
    if (desired.contains("\0"_str) || expected.contains("\0"_str))
        return Some("RUNPATH contains a zero byte"_str);

    auto image = ElfImage { .bytes = bytes.as_ref() };
    if (! image.parse_program_headers() || image.dynamic.size == 0 || ! image.parse_sections())
        return Some("unsupported ELF layout"_str);

    auto dynamic = ElfDynamicTable {};
    auto error   = dynamic.parse(image, ElfAccess::Rewrite);
    if (error.is_some()) return error;
    const auto& values = dynamic.values;
    if (values.get(u64(DT_RUNPATH)).is_none()) return Some("ELF has no RUNPATH tag"_str);

    const auto address = dynamic_value(values, DT_STRTAB);
    if (address == 0) return Some("unsupported ELF dynamic string table"_str);
    auto index = image.find_section(SHT_STRTAB, address);
    if (index.is_none()) return Some("unsupported ELF dynamic string table"_str);
    const auto& table   = image.section(*index);
    const auto  strings = dynamic.strings;
    if (strings != table.file || ! image.is_mapped(table))
        return Some("unsupported ELF dynamic string table"_str);

    const auto path = dynamic_value(values, DT_RUNPATH);
    if (path == 0 || expected.is_empty() || ! image.string_equals(strings, path, expected))
        return Some("ELF RUNPATH does not match the build record"_str);
    if (desired.len() > expected.len())
        return Some("replacement RUNPATH does not fit in the existing string"_str);
    if (! owns_search_path(image, dynamic, *index, path, expected.len().to_primitive()))
        return Some("RUNPATH string ownership could not be verified"_str);

    const auto output = strings.offset + path;
    for (usize i {}; i < desired.len(); ++i) bytes[usize(output) + i] = desired[i];
    for (auto i = desired.len(); i < expected.len(); ++i) bytes[usize(output) + i] = u8 {};
    return None();
}

} // namespace lito::artifact
