export module lito.core:registry.archive;

import rstd;
import :parse.value;
import :registry.digest;
import :registry.error;

using namespace rstd::prelude;
using namespace rstd::literals;

export namespace lito::registry
{

class RegistryBlobSize : public DefaultInClass<RegistryBlobSize, Clone> {
    u64 value_ {};

public:
    RegistryBlobSize() = default;
    explicit RegistryBlobSize(u64 value): value_(value) {}

    static auto parse(ref<str> value) -> RegistryValueResult<RegistryBlobSize> {
        auto parsed = lito::parse::parse_canonical_u64_decimal(value);
        if (parsed.is_err()) {
            return Err(RegistryValueError::Message(
                "blob size must be a canonical unsigned decimal string"_Str));
        }
        return Ok(RegistryBlobSize(*parsed));
    }

    auto value() const noexcept -> u64 { return value_; }
    auto text() const -> String { return rstd::format("{}", value_); }
    auto clone() const -> RegistryBlobSize { return RegistryBlobSize(value_); }

    friend auto operator==(const RegistryBlobSize& left, const RegistryBlobSize& right) noexcept
        -> bool {
        return left.value_ == right.value_;
    }
};

class RegistryArchiveFormat : public DefaultInClass<RegistryArchiveFormat, Clone> {
public:
    static constexpr auto TAR_ZSTD_V1 = "lito.package.tar-zstd.v1"_str;

    static auto parse(ref<str> value) -> RegistryValueResult<RegistryArchiveFormat> {
        if (value != TAR_ZSTD_V1) {
            return Err(
                RegistryValueError::Message("archive format is not supported by this Lito"_Str));
        }
        return Ok(RegistryArchiveFormat {});
    }

    auto as_str() const noexcept -> ref<str> { return TAR_ZSTD_V1; }
    auto clone() const -> RegistryArchiveFormat { return RegistryArchiveFormat {}; }

    friend auto operator==(const RegistryArchiveFormat&, const RegistryArchiveFormat&) noexcept
        -> bool {
        return true;
    }
};

struct RegistryPackageArchive {
    PackageChecksum       checksum;
    RegistryBlobSize      size;
    RegistryArchiveFormat format;

    auto clone() const -> RegistryPackageArchive {
        return RegistryPackageArchive {
            .checksum = checksum.clone(),
            .size     = size.clone(),
            .format   = format.clone(),
        };
    }
};

} // namespace lito::registry

export namespace rstd
{
template<mtp::any<lito::registry::RegistryBlobSize, lito::registry::RegistryArchiveFormat> T>
struct Impl<cmp::PartialEq<T>, T> : cmp::PartialEqFromOperator<T> {};

template<mtp::any<lito::registry::RegistryBlobSize, lito::registry::RegistryArchiveFormat> T>
struct Impl<cmp::Eq, T> {};
} // namespace rstd
