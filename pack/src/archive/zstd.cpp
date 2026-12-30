module;
#include <rstd/macro.hpp>

module lito.pack;

import rstd;
import licompto;
import :archive.zstd;
import :archive.error;

using namespace rstd::prelude;
using namespace rstd::literals;

namespace lito::archive
{

auto zstd_error(ref<str> operation) {
    return [operation](licompto::Error error) {
        auto kind = ArchiveErrorKind::Zstd;
        if (error.is_Io())
            kind = ArchiveErrorKind::Io;
        else if (error.is_LimitExceeded())
            kind = ArchiveErrorKind::Limit;
        else if (error.is_InvalidState() || error.is_InvalidOptions())
            kind = ArchiveErrorKind::State;
        return ArchiveError { .kind = kind, .message = rstd::format("{}: {}", operation, error) };
    };
}

auto io_error(ref<str> operation, const auto& error) -> ArchiveError {
    return ArchiveError {
        .kind    = ArchiveErrorKind::Io,
        .message = rstd::format("{}: {}", operation, error),
    };
}

auto state_error(ref<str> message) -> ArchiveError {
    return ArchiveError {
        .kind    = ArchiveErrorKind::State,
        .message = message.into(),
    };
}

auto ZstdReader::open(ref<rstd::path::Path> path, u64 maximum_decoded_size)
    -> ArchiveResult<ZstdReader> {
    auto opened = rstd::fs::File::open(path);
    if (opened.is_err()) {
        return Err(io_error("cannot open zstd input"_str, opened.as_ref().unwrap_err()));
    }
    return open(rstd::move(opened).unwrap(), maximum_decoded_size);
}

auto ZstdReader::open(rstd::fs::File file, u64 maximum_decoded_size) -> ArchiveResult<ZstdReader> {
    if (maximum_decoded_size == u64 {}) {
        return Err(state_error("zstd decoded size limit must be greater than zero"_str));
    }
    auto options = licompto::ZstdDecodeOptions {
        .max_output_bytes = maximum_decoded_size,
        .max_window_bytes = u64(128u << 20),
    };
    auto decoder = rstd_try(
        licompto::ZstdDecoder::make(options).map_err(zstd_error("cannot create zstd decoder"_str)));
    return Ok(ZstdReader(Source(rstd::move(decoder), Input(rstd::move(file), usize(131072)))));
}

auto ZstdReader::verify_frame_end() -> ArchiveResult<empty> {
    // The decoder stops at one frame. The archive must also end there.
    auto input    = rstd::move(source_.take().unwrap()).into_inner();
    auto trailing = input.peek_prefix(usize(1));
    if (trailing.is_err()) {
        return Err(io_error("cannot verify zstd input end"_str, trailing.as_ref().unwrap_err()));
    }
    if (! trailing->is_empty()) {
        return Err(ArchiveError {
            .kind    = ArchiveErrorKind::Zstd,
            .message = "zstd input contains a second frame or trailing bytes"_Str,
        });
    }
    return Ok(empty {});
}

auto ZstdReader::read(mut_ref<u8[]> output) -> ArchiveResult<usize> {
    if (! source_) return Ok(usize {});
    auto count =
        rstd_try(source_->read(output).map_err(zstd_error("cannot decompress zstd frame"_str)));
    if (source_->verified()) rstd_try(verify_frame_end());
    return Ok(count);
}

auto ZstdReader::finish() -> ArchiveResult<empty> {
    if (! source_) return Ok(empty {});
    rstd_try(source_->finish().map_err(zstd_error("cannot finish zstd input"_str)));
    return verify_frame_end();
}

auto ZstdWriter::create(ref<rstd::path::Path> path) -> ArchiveResult<ZstdWriter> {
    auto opened = rstd::fs::File::create(path);
    if (opened.is_err()) {
        return Err(io_error("cannot create zstd output"_str, opened.as_ref().unwrap_err()));
    }
    return create(rstd::move(opened).unwrap(), licompto::Compression::Best);
}

auto ZstdWriter::create_fast(rstd::fs::File file) -> ArchiveResult<ZstdWriter> {
    return create(rstd::move(file), licompto::Compression::Fast);
}

auto ZstdWriter::create(rstd::fs::File file, licompto::Compression compression)
    -> ArchiveResult<ZstdWriter> {
    auto options = licompto::ZstdEncodeOptions { .checksum = true, .compression = compression };
    auto encoder = rstd_try(
        licompto::ZstdEncoder::make(options).map_err(zstd_error("cannot create zstd encoder"_str)));
    return Ok(ZstdWriter(Sink(rstd::move(encoder), rstd::move(file))));
}

auto ZstdWriter::write(slice<u8> input) -> ArchiveResult<empty> {
    if (! sink_) return Err(state_error("cannot write a finished zstd stream"_str));
    return sink_->write_all(input).map_err(zstd_error("cannot write zstd output"_str));
}

auto ZstdWriter::finish() -> ArchiveResult<empty> {
    if (! sink_) return Ok(empty {});
    rstd_try(sink_->finish().map_err(zstd_error("cannot finish zstd frame"_str)));
    sink_.take();
    return Ok(empty {});
}

} // namespace lito::archive
