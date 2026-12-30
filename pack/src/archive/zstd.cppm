export module lito.pack:archive.zstd;

import rstd;
import licompto;
import :archive.error;

using namespace rstd::prelude;

export namespace lito::archive
{

class ZstdReader {
    using Input  = rstd::io::BufReader<rstd::fs::File>;
    using Source = licompto::BufReader<licompto::ZstdDecoder, Input>;
    Option<Source> source_;

    explicit ZstdReader(Source source) noexcept: source_(Some(rstd::move(source))) {}
    auto verify_frame_end() -> ArchiveResult<empty>;

public:
    static auto open(ref<rstd::path::Path> path, u64 maximum_decoded_size)
        -> ArchiveResult<ZstdReader>;
    static auto open(rstd::fs::File file, u64 maximum_decoded_size) -> ArchiveResult<ZstdReader>;
    auto        read(mut_ref<u8[]> output) -> ArchiveResult<usize>;
    auto        finish() -> ArchiveResult<empty>;
};

class ZstdWriter {
    using Sink = licompto::Writer<licompto::ZstdEncoder, rstd::fs::File>;
    Option<Sink> sink_;

    explicit ZstdWriter(Sink sink) noexcept: sink_(Some(rstd::move(sink))) {}
    static auto create(rstd::fs::File file, licompto::Compression compression)
        -> ArchiveResult<ZstdWriter>;

public:
    static auto create(ref<rstd::path::Path> path) -> ArchiveResult<ZstdWriter>;
    static auto create_fast(rstd::fs::File file) -> ArchiveResult<ZstdWriter>;
    auto        write(slice<u8> input) -> ArchiveResult<empty>;
    auto        finish() -> ArchiveResult<empty>;
};

} // namespace lito::archive
