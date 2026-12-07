module;
#include <rstd/macro.hpp>

module lito.driver:cache.hash;

import rstd;
import licrypto;
import lito.core;
import :cache.error;

using namespace rstd::prelude;
using namespace rstd::literals;

namespace lito::cache
{

class StrongCacheIdentity {
    licrypto::Sha256        digest_;
    Option<licrypto::Error> error_;

    explicit StrongCacheIdentity(licrypto::Sha256 digest): digest_(rstd::move(digest)) {}

public:
    static auto create() -> CacheResult<StrongCacheIdentity> {
        return Ok(StrongCacheIdentity(rstd_try(licrypto::Sha256::make())));
    }

    void add(ref<str> text) {
        if (error_.is_some()) return;
        auto size   = text.len().to_primitive();
        auto prefix = array<u8, 8> {};
        for (usize index {}; index < usize(8); ++index) {
            prefix[index] = u8(static_cast<rstd::uint8_t>(static_cast<rstd::uint64_t>(size) >>
                                                          (8 * index.to_primitive())));
        }
        auto result = digest_.update(prefix.as_slice());
        if (result.is_ok()) result = digest_.update(text.as_bytes());
        if (result.is_err()) error_ = Some(rstd::move(result).unwrap_err());
    }

    auto finish() && -> CacheResult<String> {
        if (error_.is_some()) return Err(rstd::into<CacheError>(rstd::move(*error_)));
        return Ok(licrypto::sha256_hex(rstd_try(rstd::move(digest_).finalize())));
    }
};

auto content_sha256(rstd::fs::File& file, ref<rstd::path::Path> path) -> CacheResult<String> {
    auto hash   = rstd_try(licrypto::Sha256::make());
    auto buffer = array<u8, 65536> {};
    while (true) {
        auto read = file.read(buffer.as_mut_slice());
        if (read.is_err()) {
            return Err(CacheError::Io(String::make("read for hashing"_str),
                                      rstd::path::PathBuf::from(path),
                                      rstd::move(read).unwrap_err()));
        }
        if (*read == usize {}) break;
        [[unsafe]] { rstd_try(hash.update(slice<u8>::from_raw_parts(buffer.as_ptr(), *read))); }
    }
    return Ok(licrypto::sha256_hex(rstd_try(rstd::move(hash).finalize())));
}

auto content_sha256(ref<rstd::path::Path> path) -> CacheResult<String> {
    auto opened = rstd::fs::File::open(path);
    if (opened.is_err()) {
        return Err(CacheError::Io(String::make("open for hashing"_str),
                                  rstd::path::PathBuf::from(path),
                                  rstd::move(opened).unwrap_err()));
    }
    return content_sha256(*opened, path);
}

auto text_identity(ref<str> recipe, ref<str> value) -> String {
    auto hash = lito::hash::Fnv1a64 {};
    hash.write_zero_terminated(recipe);
    hash.write_zero_terminated(value);
    return hash.hex64();
}

} // namespace lito::cache
