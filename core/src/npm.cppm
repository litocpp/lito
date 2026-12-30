export module lito.core:npm;

import rstd;
import licrypto;
import :parse.value;
import :registry.version;

using namespace rstd::prelude;
using namespace rstd::literals;

export namespace lito::npm
{

struct Requirement {
    String name;
    String version;

    auto clone() const -> Requirement { return { name.clone(), version.clone() }; }
};

struct Edge {
    Requirement target;
    bool        peer {};

    auto clone() const -> Edge { return { target.clone(), peer }; }
};

auto sort_edges(Vec<Edge>& edges) -> void {
    rstd::slice_::sort_unstable_by(edges.as_mut_slice().as_mut_ref(),
                                   [](const Edge& a, const Edge& b) {
                                       if (a.peer != b.peer) return ! a.peer;
                                       return a.target.name < b.target.name;
                                   });
}

struct Pin {
    String                 name;
    String                 version;
    lito::parse::FetchUrl  url;
    licrypto::Sha512Digest sha512;

    Vec<Edge> edges {};

    auto matches(const Vec<Edge>& other) const -> bool {
        if (edges.len() != other.len()) return false;
        for (usize i {}; i < edges.len(); ++i) {
            if (edges[i].peer != other[i].peer ||
                edges[i].target.name != other[i].target.name.as_str() ||
                edges[i].target.version != other[i].target.version.as_str())
                return false;
        }
        return true;
    }

    auto clone() const -> Pin {
        Pin result { name.clone(), version.clone(), url.clone(), sha512.clone() };
        for (const auto& edge : edges) result.edges.push(edge.clone());
        return result;
    }
};

struct LockedPin {
    String owner;
    Pin    pin;

    auto clone() const -> LockedPin { return { owner.clone(), pin.clone() }; }
};

auto valid_name(ref<str> name) noexcept -> bool {
    auto valid_part = [](ref<str> part) {
        if (part.is_empty() || part.starts_with("."_str) || part.starts_with("_"_str)) return false;
        for (auto character : part) {
            auto c = character.to_primitive();
            if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '.' ||
                c == '_')
                continue;
            return false;
        }
        return true;
    };
    if (name.len() > usize(214)) return false;
    if (! name.starts_with("@"_str)) {
        return name != "node_modules"_str && name != "favicon.ico"_str && valid_part(name);
    }
    auto scoped = name.get(usize(1), name.len()).unwrap().split_once("/"_str);
    return scoped.is_some() && valid_part(scoped->get<0>()) && valid_part(scoped->get<1>());
}

auto valid_exact_version(ref<str> version) -> bool {
    return lito::registry::SemanticVersion::parse(version).is_ok();
}

auto parse_tarball_url(ref<str> value) -> Result<lito::parse::FetchUrl, String> {
    auto url = lito::parse::FetchUrl::parse(value);
    if (url.is_err() || url->url()->scheme() != "https"_str ||
        url->url()->authority() != "registry.npmjs.org"_str ||
        ! url->url()->path().ends_with(".tgz"_str) || value.contains("?"_str)) {
        return Err("npm tarball URL must be an HTTPS .tgz URL on registry.npmjs.org"_Str);
    }
    return Ok(rstd::move(url).unwrap());
}

auto parse_integrity(ref<str> value) -> Result<licrypto::Sha512Digest, String> {
    constexpr auto prefix = "sha512-"_str;
    if (! value.starts_with(prefix) || value.len() != prefix.len() + usize(88)) {
        return Err("npm integrity requires a SHA-512 SRI digest"_Str);
    }
    auto decoded = licrypto::base64_decode(value.get(prefix.len(), value.len()).unwrap());
    if (decoded.is_err() || decoded->len() != usize(64)) {
        return Err("invalid base64 in npm SHA-512 integrity"_Str);
    }
    auto bytes = array<u8, 64> {};
    for (usize i {}; i < usize(64); ++i) bytes[i] = (*decoded)[i];
    return Ok(licrypto::Sha512Digest::from_bytes(bytes));
}

auto format_integrity(const licrypto::Sha512Digest& digest) -> String {
    return rstd::format("sha512-{}", licrypto::base64_encode(digest.as_bytes()).as_str());
}

} // namespace lito::npm
