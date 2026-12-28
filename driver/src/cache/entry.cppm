module;
#include <rstd/macro.hpp>

module lito.driver:cache.entry;

import rstd;
import licrypto;
import lito.pack;
import :cache.common;
import :cache.compile_result;
import :cache.global;

using namespace rstd::prelude;
using namespace rstd::literals;
using Path    = rstd::path::Path;
using PathBuf = rstd::path::PathBuf;

namespace lito
{

constexpr auto max_cache_outputs = usize(4096);

auto global_cache_primary_role(ref<str> role) -> bool {
    return role == "object"_str || role == "bmi"_str;
}

auto global_cache_operation(ref<str> operation, ref<Path> path) {
    return [operation, path](rstd::io::error::Error error) -> CacheError {
        return CacheError::Io(String::make(operation), PathBuf::from(path), rstd::move(error));
    };
}

auto global_cache_hex(ref<str> text, usize size) -> bool {
    if (text.len() != size) return false;
    for (auto byte : text.as_bytes()) {
        auto value = byte.to_primitive();
        if ((value < '0' || value > '9') && (value < 'a' || value > 'f')) return false;
    }
    return true;
}

auto global_cache_plugin_role(ref<str> role) -> bool {
    auto digest = role.strip_prefix("plugin-"_str);
    return digest.is_some() && global_cache_hex(*digest, usize(64));
}

auto global_cache_outputs_valid(slice<GlobalCacheFile> outputs) -> bool {
    if (outputs.len() > max_cache_outputs) return false;
    auto has_primary = false;
    for (usize i {}; i < outputs.len(); ++i) {
        const auto& output = outputs[i];
        if (global_cache_primary_role(output.role))
            has_primary = true;
        else if (! global_cache_plugin_role(output.role))
            return false;
        for (usize j {}; j < i; ++j) {
            if (output.role == outputs[j].role || output.path == outputs[j].path) return false;
        }
    }
    return has_primary;
}

namespace cache
{

using File                               = rstd::fs::File;
using EntryDigest                        = array<u8, 32>;
using ErrorKind                          = rstd::io::error::ErrorKind;
constexpr rstd::size_t entry_prefix_size = 8 + 8 + 32;

constexpr auto entry_magic    = "LITOC001"_str;
constexpr auto metadata_limit = u64(1048576);
constexpr auto payload_limit  = u64(16) * u64(1073741824);

struct EntryOutput {
    String      role;
    u64         size {};
    EntryDigest digest {};
};

struct EntryHeader {
    CacheCompression compression {};
    String           generation;
    u64              created {};
    String           package;
    String           version;
    String           source_origin;
    String           target;
    String           toolchain;
    Vec<EntryOutput> outputs;
    u64              size {};

    auto find(ref<str> role) const -> const EntryOutput* {
        for (const auto& output : outputs)
            if (output.role.as_str() == role) return &output;
        return nullptr;
    }

    auto matches(const EntryHeader& other) const -> bool {
        if (outputs.len() != other.outputs.len()) return false;
        for (const auto& output : outputs) {
            auto previous = other.find(output.role.as_str());
            if (! previous || previous->size != output.size || previous->digest != output.digest)
                return false;
        }
        return true;
    }
};

auto invalid_entry() -> CacheError {
    return CacheError::Record("invalid global compile cache entry"_Str);
}

auto compression_error(archive::ArchiveError error) -> CacheError {
    return CacheError::Record(rstd::move(error.message));
}

class BinaryDecoder {
    slice<u8> data_;
    usize     offset_ {};

public:
    explicit BinaryDecoder(slice<u8> data): data_(data) {}

    auto exhausted() const -> bool { return offset_ == data_.len(); }

    template<rstd::size_t N>
    auto bytes() -> CacheResult<array<u8, N>> {
        if (usize(N) > data_.len() - offset_) return Err(invalid_entry());
        auto value = array<u8, N> {};
        for (usize i {}; i < usize(N); ++i) value[i] = data_[offset_++];
        return Ok(value);
    }

    auto number() -> CacheResult<u64> { return Ok(u64::from_le_bytes(rstd_try(bytes<8>()))); }

    auto text() -> CacheResult<String> {
        auto length = rstd_try(number());
        if (length > (data_.len() - offset_).as_cast<u64>()) return Err(invalid_entry());
        auto value = rstd::str_::from_utf8(data_.get(offset_, length.as_cast<usize>()).unwrap());
        if (value.is_err()) return Err(invalid_entry());
        offset_ += length.as_cast<usize>();
        return Ok(String::make(*value));
    }
};

auto encode_metadata(ref<str> key, const EntryHeader& header) -> Vec<u8> {
    auto data   = Vec<u8>::make();
    auto number = [&](u64 n) {
        data.extend_from_slice(n.to_le_bytes().as_slice());
    };
    auto text = [&](ref<str> value) {
        number(value.len().as_cast<u64>());
        data.extend_from_slice(value.as_bytes());
    };
    number(header.compression == CacheCompression::Zstd ? u64(1) : u64 {});
    text(key);
    text(header.generation.as_str());
    number(header.created);
    text(header.package.as_str());
    text(header.version.as_str());
    text(header.source_origin.as_str());
    text(header.target.as_str());
    text(header.toolchain.as_str());
    number(header.outputs.len().as_cast<u64>());
    for (const auto& output : header.outputs) {
        text(output.role.as_str());
        number(output.size);
        data.extend_from_slice(output.digest.as_slice());
    }
    return data;
}

auto read_header(File& file, ref<Path> path, ref<str> key) -> CacheResult<EntryHeader> {
    auto read = [&](mut_ref<u8[]> bytes) -> CacheResult<empty> {
        return rstd::io::read_exact(file, bytes).map_err([&](rstd::io::error::Error error) {
            if (error.kind() == ErrorKind { ErrorKind::UnexpectedEof }) return invalid_entry();
            return global_cache_operation("read entry header"_str, path)(rstd::move(error));
        });
    };
    auto prefix = array<u8, entry_prefix_size> {};
    rstd_try(read(prefix.as_mut_slice()));
    auto fields = BinaryDecoder(prefix.as_slice());
    auto magic  = rstd_try(fields.bytes<8>());
    auto size   = rstd_try(fields.number());
    auto digest = rstd_try(fields.bytes<32>());
    if (magic.as_slice() != entry_magic.as_bytes() || size > metadata_limit)
        return Err(invalid_entry());
    auto data = Vec<u8>::make();
    data.resize(size.as_cast<usize>(), u8 {});
    rstd_try(read(data.as_mut_slice().as_mut_ref()));
    if (rstd_try(licrypto::sha256(data.as_slice())) != digest) return Err(invalid_entry());

    auto decoder  = BinaryDecoder(data.as_slice());
    auto encoding = rstd_try(decoder.number());
    if (encoding > u64(1) || rstd_try(decoder.text()).as_str() != key) return Err(invalid_entry());
    auto header = EntryHeader {
        .compression   = encoding == u64(1) ? CacheCompression::Zstd : CacheCompression::None,
        .generation    = rstd_try(decoder.text()),
        .created       = rstd_try(decoder.number()),
        .package       = rstd_try(decoder.text()),
        .version       = rstd_try(decoder.text()),
        .source_origin = rstd_try(decoder.text()),
        .target        = rstd_try(decoder.text()),
        .toolchain     = rstd_try(decoder.text()),
    };
    auto count = rstd_try(decoder.number());
    if (count > max_cache_outputs.as_cast<u64>() || header.generation.is_empty())
        return Err(invalid_entry());
    auto primary = false;
    for (u64 i {}; i < count; ++i) {
        auto role = rstd_try(decoder.text());
        if (global_cache_primary_role(role.as_str()))
            primary = true;
        else if (! global_cache_plugin_role(role.as_str()))
            return Err(invalid_entry());
        auto bytes = rstd_try(decoder.number());
        if (header.find(role.as_str()) || bytes > payload_limit - header.size)
            return Err(invalid_entry());
        header.size += bytes;
        header.outputs.push(EntryOutput { rstd::move(role), bytes, rstd_try(decoder.bytes<32>()) });
    }
    if (! primary || ! decoder.exhausted()) return Err(invalid_entry());
    return Ok(rstd::move(header));
}

auto inspect_entry(ref<rstd::path::Path> path, ref<str> key) -> Option<EntryHeader> {
    auto file = File::open(path);
    if (file.is_err()) return None();
    return read_header(*file, path, key).ok();
}

void record_digest(CompileOutputDigests& outputs, const EntryOutput& output, String digest) {
    auto role = output.role.as_str();
    if (role == "object"_str) {
        outputs.object_digest = Some(rstd::move(digest));
    } else if (role == "bmi"_str) {
        outputs.bmi_digest = Some(rstd::move(digest));
        outputs.bmi_sha256 = Some(licrypto::sha256_hex(output.digest));
    } else {
        outputs.plugin_digests.insert(String::make(role), rstd::move(digest));
    }
}

auto write_entry(ref<rstd::path::Path>        path,
                 ref<str>                     key,
                 ref<str>                     generation,
                 const GlobalCompileMetadata& metadata,
                 slice<GlobalCacheFile>       outputs,
                 CacheCompression             compression,
                 CompileOutputDigests&        digests) -> CacheResult<EntryHeader> {
    auto header = EntryHeader {
        .compression = compression,
        .generation  = String::make(generation),
        .created = rstd::time::SystemTime::now().as_unix_time().seconds.max(i64 {}).as_cast<u64>(),
        .package = String::make(metadata.package),
        .version =
            String::make(metadata.package_version.is_some() ? *metadata.package_version : ""_str),
        .source_origin = String::make(metadata.source_origin),
        .target        = String::make(metadata.target),
        .toolchain     = String::make(metadata.toolchain),
    };
    for (const auto& output : outputs)
        header.outputs.push(EntryOutput { String::make(output.role) });
    auto reserved = encode_metadata(key, header).len().as_cast<u64>();
    if (reserved > metadata_limit) return Err(invalid_entry());
    auto error = global_cache_operation("write compile entry"_str, path);
    {
        auto file = rstd_try(File::create_new(path).map_err(error));
        // Sizes and digests have fixed widths, so the payload never has to move.
        rstd_try(file.seek(rstd::io::SeekFrom::from_start(reserved + u64(entry_prefix_size)))
                     .map_err(error));
        auto writer = Option<archive::ZstdWriter> {};
        if (compression == CacheCompression::Zstd)
            writer = Some(rstd_try(
                archive::ZstdWriter::create(rstd::move(file), 1, 0).map_err(compression_error)));
        auto buffer = array<u8, 65536> {};
        for (usize i {}; i < outputs.len(); ++i) {
            auto& item       = header.outputs[i];
            auto  input      = outputs[i].path;
            auto  read_error = global_cache_operation("read artifact"_str, input);
            auto  source     = rstd_try(File::open(input).map_err(read_error));
            auto  hash       = rstd_try(licrypto::Sha256::make());
            auto  project    = output_content_hasher();
            while (true) {
                auto count = rstd_try(source.read(buffer.as_mut_slice()).map_err(read_error));
                if (count == usize {}) break;
                auto bytes = buffer.as_slice().get(usize {}, count).unwrap();
                if (count.as_cast<u64>() > payload_limit - header.size) return Err(invalid_entry());
                header.size += count.as_cast<u64>();
                item.size += count.as_cast<u64>();
                rstd_try(hash.update(bytes));
                project.write(bytes);
                if (writer.is_some())
                    rstd_try(writer->write(bytes).map_err(compression_error));
                else
                    rstd_try(file.write_all(bytes).map_err(error));
            }
            item.digest = rstd_try(rstd::move(hash).finalize());
            record_digest(digests, item, project.hex64());
        }
        if (writer.is_some())
            rstd_try(writer->finish().map_err(compression_error));
        else
            rstd_try(file.flush().map_err(error));
    }
    auto data   = encode_metadata(key, header);
    auto length = data.len().as_cast<u64>().to_le_bytes();
    auto digest = rstd_try(licrypto::sha256(data.as_slice()));
    auto file   = rstd_try(File::options().write(true).open(path).map_err(error));
    rstd_try(file.write_all(entry_magic.as_bytes()).map_err(error));
    rstd_try(file.write_all(length.as_slice()).map_err(error));
    rstd_try(file.write_all(digest.as_slice()).map_err(error));
    rstd_try(file.write_all(data.as_slice()).map_err(error));
    rstd_try(file.flush().map_err(error));
    return Ok(rstd::move(header));
}

auto read_entry(ref<rstd::path::Path>  path,
                ref<str>               key,
                slice<GlobalCacheFile> outputs,
                CompileOutputDigests*  digests) -> CacheResult<EntryHeader> {
    auto error    = global_cache_operation("read compile entry"_str, path);
    auto metadata = rstd_try(rstd::fs::symlink_metadata(path).map_err(error));
    if (! metadata.is_file()) return Err(invalid_entry());
    auto file    = rstd_try(File::open(path).map_err(error));
    auto header  = rstd_try(read_header(file, path, key));
    auto targets = Vec<ref<Path>>::make();
    if (digests) {
        if (header.outputs.len() != outputs.len()) return Err(invalid_entry());
        for (const auto& item : header.outputs) {
            for (const auto& output : outputs) {
                if (output.role == item.role.as_str()) {
                    targets.push(ref<Path>(output.path));
                    break;
                }
            }
        }
        if (targets.len() != outputs.len()) return Err(invalid_entry());
    }
    auto reader       = Option<archive::ZstdReader> {};
    auto stream_error = [path](archive::ArchiveError e) {
        return CacheError::Io(rstd::move(e.message),
                              PathBuf::from(path),
                              rstd::io::error::Error::from_kind(ErrorKind { ErrorKind::Other }));
    };
    if (header.compression == CacheCompression::Zstd)
        reader = Some(rstd_try(archive::ZstdReader::open(rstd::move(file), header.size.max(u64(1)))
                                   .map_err(stream_error)));
    auto read = [&](mut_ref<u8[]> bytes) -> CacheResult<usize> {
        if (reader.is_none()) return file.read(bytes).map_err(error);
        return reader->read(bytes).map_err([&](archive::ArchiveError e) {
            if (e.kind == archive::ArchiveErrorKind::Io) return stream_error(rstd::move(e));
            return compression_error(rstd::move(e));
        });
    };
    auto written = usize {};
    auto result  = [&]() -> CacheResult<empty> {
        auto buffer = array<u8, 65536> {};
        for (usize i {}; i < header.outputs.len(); ++i) {
            const auto& item        = header.outputs[i];
            auto        destination = Option<File> {};
            if (digests) {
                auto target = targets[i];
                auto parent = target.parent();
                if (parent.is_none())
                    return Err(CacheError::Record("cache destination has no parent"_Str));
                rstd_try(rstd::fs::create_dir_all(*parent).map_err(
                    global_cache_operation("create destination directory"_str, *parent)));
                destination = Some(rstd_try(File::create_new(target).map_err(
                    global_cache_operation("create staged output"_str, target))));
                ++written;
            }
            auto hash      = rstd_try(licrypto::Sha256::make());
            auto project   = output_content_hasher();
            auto remaining = item.size;
            while (remaining != u64 {}) {
                auto take  = remaining.min(buffer.len().as_cast<u64>()).as_cast<usize>();
                auto count = rstd_try(read(buffer.as_mut_slice().get_mut(usize {}, take).unwrap()));
                if (count == usize {}) return Err(invalid_entry());
                auto bytes = buffer.as_slice().get(usize {}, count).unwrap();
                rstd_try(hash.update(bytes));
                if (destination.is_some()) {
                    project.write(bytes);
                    rstd_try(destination->write_all(bytes).map_err(
                        global_cache_operation("write staged output"_str, targets[i])));
                }
                remaining -= count.as_cast<u64>();
            }
            if (rstd_try(rstd::move(hash).finalize()) != item.digest) return Err(invalid_entry());
            if (digests) {
                rstd_try(destination->flush().map_err(
                    global_cache_operation("flush staged output"_str, targets[i])));
                record_digest(*digests, item, project.hex64());
            }
        }
        auto extra = array<u8, 1> {};
        if (rstd_try(read(extra.as_mut_slice())) != usize {}) return Err(invalid_entry());
        return Ok(empty {});
    }();
    if (result.is_err()) {
        for (usize i {}; i < written; ++i) (void)rstd::fs::remove_file(targets[i]);
        return Err(rstd::move(result).unwrap_err());
    }
    return Ok(rstd::move(header));
}

} // namespace cache
} // namespace lito
