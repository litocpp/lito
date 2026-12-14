module lito.core;

import rstd;
import :artifact.elf_runpath;

using namespace rstd::prelude;
using namespace rstd::literals;

namespace lito::artifact
{
namespace
{
constexpr ElfWord PT_PHDR      = 6;
constexpr ElfWord PT_GNU_RELRO = 0x6474e552;
constexpr ElfWord PF_R         = 4;
constexpr ElfWord PF_W         = 2;

auto put(Vec<u8>& bytes, ElfWord offset, ElfWord value, unsigned width = 8) -> void {
    for (unsigned i = 0; i < width; ++i) bytes[usize(offset + i)] = u8((value >> (8 * i)) & 255);
}

auto copy_range(Vec<u8>& out, ElfWord offset, const ElfImage& image, ElfRange source) -> void {
    for (ElfWord i = 0; i < source.size; ++i)
        out[usize(offset + i)] = image.bytes[usize(source.offset + i)];
}

auto write_string(Vec<u8>& out, ElfWord offset, ref<str> value, ElfWord capacity) -> void {
    for (ElfWord i = 0; i <= capacity; ++i)
        out[usize(offset + i)] = i < value.len().to_primitive() ? value[usize(i)] : u8 {};
}

auto align_up(ElfWord value, ElfWord alignment) -> ElfWord {
    return (value + alignment - 1) & ~(alignment - 1);
}

struct Region {
    ElfRange file;
    ElfWord  address;

    auto set_segment(Vec<u8>& out, ElfWord entry) const -> void {
        put(out, entry + 8, file.offset);
        put(out, entry + 16, address);
        put(out, entry + 24, address);
        put(out, entry + 32, file.size);
        put(out, entry + 40, file.size);
    }

    auto set_section(Vec<u8>& out, ElfWord entry) const -> void {
        if (entry == 0) return;
        put(out, entry + 16, address);
        put(out, entry + 24, file.offset);
        put(out, entry + 32, file.size);
    }

    auto add_load(Vec<u8>& out, ElfWord entry, ElfWord flags, ElfWord page) const -> void {
        put(out, entry, PT_LOAD, 4);
        put(out, entry + 4, flags, 4);
        set_segment(out, entry);
        put(out, entry + 48, page);
    }
};

struct Edit {
    const ElfImage&        image;
    const ElfDynamicTable& table;
    ElfWord                string_section {};
    ElfWord                dynamic_section {};
    ElfWord                dynamic_flags {};
    ElfWord                last_address {};
    ElfWord                base {};
    bool                   relro {};

    auto check_layout() -> Option<ref<str>> {
        const auto headers  = image.program_headers;
        const auto sections = image.section_headers;
        const auto dynamic  = image.dynamic;
        const auto strings  = table.strings;
        if (dynamic.overlaps(strings) || dynamic.overlaps(headers) || dynamic.overlaps(sections) ||
            dynamic.offset < ELF_HEADER_SIZE || strings.offset < ELF_HEADER_SIZE ||
            strings.overlaps(headers) || strings.overlaps(sections))
            return Some("overlapping ELF metadata"_str);
        bool first = true;
        bool phdr  = false;
        for (usize i {}; i < image.segments.len(); ++i) {
            const auto& segment = image.segments[i];
            if (segment.type == PT_LOAD) {
                if (first) {
                    if (segment.address < segment.file.offset)
                        return Some("invalid ELF load base"_str);
                    base  = segment.address - segment.file.offset;
                    first = false;
                }
                const auto end = segment.address + segment.memory_size;
                if (end > last_address) last_address = end;
            } else if (segment.type == PT_DYNAMIC) {
                dynamic_flags =
                    image.read(headers.offset + i.to_primitive() * PROGRAM_HEADER_SIZE + 4, 4);
            } else if (segment.type == PT_GNU_RELRO) {
                if (segment.file.overlaps(dynamic)) relro = true;
            } else if (segment.type == PT_PHDR) {
                if (phdr || ! first || segment.file != headers)
                    return Some("invalid ELF program header segment"_str);
                phdr = true;
            } else if (segment.file.overlaps(dynamic)) {
                return Some("ELF dynamic table overlaps another segment"_str);
            }
        }
        if (first || (dynamic_flags & ~(PF_R | PF_W)) != 0)
            return Some("unsupported ELF segment permissions"_str);
        if (image.sections.is_empty()) return None();
        const auto address = dynamic_value(table.values, DT_STRTAB);
        auto       index   = image.find_section(SHT_STRTAB, address);
        if (index.is_none() || *index == image.section_names ||
            image.section(*index).file != strings || ! image.is_mapped(image.section(*index)))
            return Some("inconsistent ELF string section"_str);
        string_section = sections.offset + *index * SECTION_HEADER_SIZE;
        for (usize i { 1 }; i < image.sections.len(); ++i) {
            const auto& section = image.sections[i];
            if (section.type == SHT_DYNAMIC) {
                if (dynamic_section != 0 || section.file != dynamic || section.link != *index ||
                    section.entry_size != DYNAMIC_ENTRY_SIZE || ! image.is_mapped(section))
                    return Some("inconsistent ELF dynamic section"_str);
                dynamic_section = sections.offset + i.to_primitive() * SECTION_HEADER_SIZE;
            } else if (section.type != SHT_NOBITS && section.file.overlaps(dynamic)) {
                return Some("ELF dynamic table overlaps another section"_str);
            }
        }
        if (dynamic_section == 0) return Some("missing ELF dynamic section"_str);
        return None();
    }

    auto expand(Vec<u8>& bytes, ref<str> desired) const -> Result<bool, String> {
        auto slot = table.path_entry == 0 ? table.terminator : table.path_entry;
        bool full = slot == image.dynamic.end() - DYNAMIC_ENTRY_SIZE;
        // A relocation count is an optional loader optimization. Reuse its tag only when
        // a full table would otherwise have to move outside its original RELRO mapping.
        if (full && relro) {
            if (! table.count_hint)
                return Err("cannot grow a full ELF dynamic table without losing RELRO"_Str);
            slot = table.count_hint;
            full = false;
        }
        const auto page   = image.read(18, 2) == 183 ? ElfWord(65536) : ElfWord(4096);
        const auto phnum  = image.segments.len().to_primitive() + (full ? 2 : 1);
        const auto length = desired.len().to_primitive();
        // Keep all original mappings, including zero-filled tails, at their original VAs.
        // The appended read-only mapping holds the new PHDRs and a copy of .dynstr
        // whose existing string indices stay valid.
        constexpr auto limit = ElfWord(-1) / 8;
        if (phnum >= 0xffff || image.bytes.len().to_primitive() > limit || length > limit ||
            last_address > limit || (base % page) != 0)
            return Err("unsupported ELF expansion range"_Str);
        auto offset  = align_up(image.bytes.len().to_primitive(), page);
        auto address = align_up(last_address, page);
        if (base + offset > address) address = base + offset;
        const Region phdr { { offset, phnum * PROGRAM_HEADER_SIZE }, address };
        const Region strings { { phdr.file.end(), table.strings.size + length + 1 },
                               address + phdr.file.size };
        const Region metadata { { offset, strings.file.end() - offset }, address };
        const auto   new_offset = align_up(strings.file.end(), page);
        const Region dynamic { { new_offset, image.dynamic.size + DYNAMIC_ENTRY_SIZE },
                               address + new_offset - offset };
        const auto   size = full ? dynamic.file.end() : metadata.file.end();
        auto         out  = Vec<u8>::make();
        if (out.try_reserve_exact(usize(size)).is_err()) return Err("ELF output too large"_Str);
        out.extend_from_slice(image.bytes);
        out.resize(usize(size), u8 {});
        put(out, 32, phdr.file.offset);
        put(out, 56, phnum, 2);
        copy_range(out, offset, image, image.program_headers);
        auto header = offset;
        for (const auto& segment : image.segments) {
            if (segment.type == PT_PHDR) phdr.set_segment(out, header);
            if (segment.type == PT_DYNAMIC && full) dynamic.set_segment(out, header);
            header += PROGRAM_HEADER_SIZE;
        }
        metadata.add_load(out, header, PF_R, page);
        copy_range(out, strings.file.offset, image, table.strings);
        write_string(out, strings.file.offset + table.strings.size, desired, length);
        strings.set_section(out, string_section);
        auto start = image.dynamic.offset;
        if (full) {
            dynamic.add_load(out, header + PROGRAM_HEADER_SIZE, dynamic_flags, page);
            dynamic.set_section(out, dynamic_section);
            start = dynamic.file.offset;
            copy_range(out, start, image, image.dynamic);
        }
        const auto delta = start - image.dynamic.offset;
        for (auto i = image.dynamic.offset; i < table.terminator; i += DYNAMIC_ENTRY_SIZE) {
            const auto tag = image.read(i, 8);
            if (tag == DT_STRTAB) put(out, i + delta + 8, strings.address);
            if (tag == DT_STRSZ) put(out, i + delta + 8, strings.file.size);
        }
        put(out, slot + delta, DT_RUNPATH);
        put(out, slot + delta + 8, table.strings.size);
        if (slot == table.terminator) {
            put(out, slot + delta + DYNAMIC_ENTRY_SIZE, DT_NULL);
            put(out, slot + delta + DYNAMIC_ENTRY_SIZE + 8, 0);
        }
        bytes = rstd::move(out);
        return Ok(true);
    }
};
} // namespace

auto set_elf_runpath(Vec<u8>& bytes, ref<str> desired) -> Result<bool, String> {
    if (desired.contains("\0"_str)) return Err("ELF RUNPATH contains NUL"_Str);
    auto image = ElfImage { .bytes = bytes.as_slice() };
    if (! image.parse_program_headers() || image.dynamic.size == 0)
        return Err("expected a dynamically linked ELF64 file"_Str);
    if ((image.read(40, 8) != 0 || image.read(60, 2) != 0) && ! image.parse_sections())
        return Err("invalid ELF section headers"_Str);
    auto table = ElfDynamicTable {};
    if (auto error = table.parse(image, ElfAccess::Edit); error.is_some())
        return Err(String::make(*error));
    auto edit = Edit { image, table };
    if (auto error = edit.check_layout(); error.is_some()) return Err(String::make(*error));
    for (const auto& reference : table.references) {
        if (image.string_at(table.strings, reference.index).is_none())
            return Err("invalid ELF string reference"_Str);
    }
    const auto entry = table.path_entry;
    if (entry == 0 && desired.is_empty()) return Ok(false);
    if (entry != 0) {
        const auto path    = image.read(entry + 8, 8);
        const auto current = image.string_at(table.strings, path).unwrap();
        if (desired.is_empty()) {
            for (auto i = entry; i < table.terminator; i += DYNAMIC_ENTRY_SIZE) {
                put(bytes, i, image.read(i + DYNAMIC_ENTRY_SIZE, 8));
                put(bytes, i + 8, image.read(i + DYNAMIC_ENTRY_SIZE + 8, 8));
            }
            return Ok(true);
        }
        if (current == desired) {
            if (image.read(entry, 8) == DT_RUNPATH) return Ok(false);
            put(bytes, entry, DT_RUNPATH);
            return Ok(true);
        }
        const auto index = image.find_section(SHT_STRTAB, dynamic_value(table.values, DT_STRTAB));
        if (index.is_some() && path != 0 && current.len() >= desired.len() &&
            owns_search_path(image, table, *index, path, current.len().to_primitive())) {
            write_string(bytes, table.strings.offset + path, desired, current.len().to_primitive());
            put(bytes, entry, DT_RUNPATH);
            return Ok(true);
        }
    }
    return edit.expand(bytes, desired);
}
} // namespace lito::artifact
