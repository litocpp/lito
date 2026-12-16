export module lito.core:registry.release;

import rstd;
import :registry.digest;
import :registry.identity;
import :registry.version;

export namespace lito::registry
{

struct RegistryReleaseId {
    RegistryPackageId package;
    SemanticVersion   version;

    auto clone() const -> RegistryReleaseId {
        return RegistryReleaseId {
            .package = package.clone(),
            .version = version.clone(),
        };
    }

    auto operator==(const RegistryReleaseId&) const noexcept -> bool = default;
};

struct RegistryReleasePin {
    RegistryReleaseId release;
    PackageChecksum   checksum;

    auto clone() const -> RegistryReleasePin {
        return RegistryReleasePin {
            .release  = release.clone(),
            .checksum = checksum.clone(),
        };
    }

    auto operator==(const RegistryReleasePin&) const noexcept -> bool = default;
};

} // namespace lito::registry

export namespace rstd
{
template<mtp::any<lito::registry::RegistryReleaseId, lito::registry::RegistryReleasePin> T>
struct Impl<cmp::PartialEq<T>, T> : cmp::PartialEqFromOperator<T> {};

template<mtp::any<lito::registry::RegistryReleaseId, lito::registry::RegistryReleasePin> T>
struct Impl<cmp::Eq, T> {};
} // namespace rstd
