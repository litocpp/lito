export module lito.core:package.identity;

import rstd;

using namespace rstd::prelude;
using namespace rstd::literals;

export namespace lito::package
{

enum class PackageTargetKind
{
    Library,
    Plugin,
    ProcMacro,
    Binary,
    Cdylib,
    Test,
    Benchmark,
    Attachment,
    CompileTest,
    Example,
};

auto package_target_kind_name(PackageTargetKind kind) noexcept -> ref<str> {
    switch (kind) {
    case PackageTargetKind::Library: return "lib"_str;
    case PackageTargetKind::Plugin: return "plugin"_str;
    case PackageTargetKind::ProcMacro: return "proc-macro"_str;
    case PackageTargetKind::Binary: return "bin"_str;
    case PackageTargetKind::Cdylib: return "cdylib"_str;
    case PackageTargetKind::Test: return "test"_str;
    case PackageTargetKind::Benchmark: return "bench"_str;
    case PackageTargetKind::Attachment: return "attachment"_str;
    case PackageTargetKind::CompileTest: return "compile-test"_str;
    case PackageTargetKind::Example: return "example"_str;
    }
    return "unknown"_str;
}

struct PackageTargetId {
    String            package;
    PackageTargetKind kind { PackageTargetKind::Library };
    String            name;

    auto clone() const -> PackageTargetId {
        return PackageTargetId {
            .package = package.clone(),
            .kind    = kind,
            .name    = name.clone(),
        };
    }

    auto operator==(const PackageTargetId&) const noexcept -> bool = default;
};

auto package_target_id_text(const PackageTargetId& id) -> String {
    return rstd::format(
        "{}::{}::{}", id.package.as_str(), package_target_kind_name(id.kind), id.name.as_str());
}

} // namespace lito::package

export namespace rstd
{
template<>
struct Impl<cmp::PartialEq<lito::package::PackageTargetId>, lito::package::PackageTargetId>
    : cmp::PartialEqFromOperator<lito::package::PackageTargetId> {};

template<>
struct Impl<cmp::Eq, lito::package::PackageTargetId> {};
} // namespace rstd
