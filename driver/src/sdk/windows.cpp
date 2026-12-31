module;
#include <rstd/macro.hpp>

module lito.driver;

import rstd;
import licrypto;
import rstd.json;
import lito.core;
import lito.system;
import lito.toolchain;
import lito.tools;
import :sdk;

using namespace rstd::prelude;
using namespace rstd::literals;
using Path      = rstd::path::Path;
using Json      = rstd::json::Value;
using StringSet = rstd::collections::BTreeMap<String, empty>;

namespace lito::windows_sdk
{
namespace
{
struct Payload {
    ref<str>       name;
    ref<str>       url;
    ref<str>       sha;
    rstd::uint64_t size;
};

constexpr Payload payloads[] = {
    { "headers"_str,
      "https://download.visualstudio.microsoft.com/download/pr/c610cd8c-801b-44b8-a80a-82cc382aeb43/852382a9aa73502b7849c1bcadfb603ba7175c4e8b60e6aba03c7de711d4ece5/Microsoft.VC.14.44.17.14.CRT.Headers.base.vsix"_str,
      "852382a9aa73502b7849c1bcadfb603ba7175c4e8b60e6aba03c7de711d4ece5"_str,
      2116223 },
    { "onecore"_str,
      "https://download.visualstudio.microsoft.com/download/pr/67cf767c-5e71-47c2-a54a-cd5631e28942/50d68caa9bba363d6209bf5fc8a572f013c9f370f6e203f36f04e3d84f5083ca/Microsoft.VC.14.44.17.14.CRT.x64.OneCore.Desktop.base.vsix"_str,
      "50d68caa9bba363d6209bf5fc8a572f013c9f370f6e203f36f04e3d84f5083ca"_str,
      54575650 },
    { "cpp"_str,
      "https://api.nuget.org/v3-flatcontainer/microsoft.windows.sdk.cpp/10.0.26100.7705/microsoft.windows.sdk.cpp.10.0.26100.7705.nupkg"_str,
      "ff455660bee071a744715a9665666fa29c07681579d3d815959a9eec5a556424"_str,
      160402494 },
    { "cpp.x64"_str,
      "https://api.nuget.org/v3-flatcontainer/microsoft.windows.sdk.cpp.x64/10.0.26100.7705/microsoft.windows.sdk.cpp.x64.10.0.26100.7705.nupkg"_str,
      "ad6ce90ff94010699d29548b3c2b1e52c89eb81143e2199155d9a5c38001b52b"_str,
      52949537 },
};
constexpr auto    webview2_version = "1.0.4443.33"_str;
constexpr Payload webview2[]       = {
    { "webview2-package"_str,
      "https://api.nuget.org/v3-flatcontainer/microsoft.web.webview2/1.0.4443.33/microsoft.web.webview2.1.0.4443.33.nupkg"_str,
      "a570cb0767db31c525040c4f889aa32cedbd71ff92d5fc2e0e98b85f9530d44b"_str,
      9863386 },
};
constexpr struct {
    ref<str> source;
    ref<str> destination;
} webview2_files[] = {
    { "build/native/include/WebView2.h"_str, "include/WebView2.h"_str },
    { "build/native/include/WebView2EnvironmentOptions.h"_str,
      "include/WebView2EnvironmentOptions.h"_str },
    { "build/native/x64/WebView2LoaderStatic.lib"_str, "lib/x86_64/WebView2LoaderStatic.lib"_str },
    { "LICENSE.txt"_str, "LICENSE.txt"_str },
    { "NOTICE.txt"_str, "NOTICE.txt"_str },
};
constexpr auto builtins_sha =
    "22fb8699144ab076d5e331b3deb804e591c43905ec7e0fa5c62ba28f8679d68b"_str;
constexpr auto builtins_path = "runtime/lib/windows/clang_rt.builtins-x86_64.lib"_str;

template<typename T>
auto io(Result<T, rstd::io::error::Error> result, ref<str> operation, ref<Path> path)
    -> SdkResult<T> {
    if (result.is_err())
        return Err(SdkError::Io(
            String::make(operation), PathBuf::from(path), rstd::move(result).unwrap_err()));
    return Ok(rstd::move(result).unwrap());
}

auto verify_builtins(ref<Path> path) -> SdkResult<empty> {
    auto contents = rstd_try(io(rstd::fs::read(path), "read Windows compiler runtime"_str, path));
    auto digest   = rstd_try(licrypto::sha256_digest(contents.as_slice()));
    if (digest.to_hex().as_str() != builtins_sha)
        return Err(SdkError::Message(rstd::format(
            "expected clang_rt.builtins-x86_64.lib from LLVM {} for Windows x64, got SHA-256 {}",
            llvm_version,
            digest.to_hex())));
    return Ok(empty {});
}

auto lowercase(ref<str> name) -> String {
    auto result = String::make(name);
    result.as_mut_str().make_ascii_lowercase();
    return result;
}

auto alias(ref<Path> parent, ref<str> original, ref<str> name) -> SdkResult<empty> {
    if (original == name) return Ok(empty {});
    auto destination = PathBuf::from(parent).join(PathBuf::from(name).as_path());
    if (! rstd_try(io(rstd::fs::exists(destination.as_path()),
                      "inspect Windows SDK alias"_str,
                      destination.as_path()))) {
        rstd_try(io(rstd::fs::soft_link(PathBuf::from(original).as_path(), destination.as_path()),
                    "create Windows SDK alias"_str,
                    destination.as_path()));
    }
    return Ok(empty {});
}

// SDK headers use mixed spellings even for their own includes.
auto collect_spellings(ref<Path> path, StringSet& names) -> SdkResult<empty> {
    auto bytes = rstd_try(io(rstd::fs::read(path), "read Windows SDK header"_str, path));
    for (usize i {}; i < bytes.len(); ++i) {
        if (bytes.as_slice()[i].to_primitive() >= 128) bytes[i] = u8(32);
    }
    auto text      = String::from_utf8(rstd::move(bytes)).unwrap();
    auto remaining = text.as_str();
    while (auto line = remaining.split_once("\n"_str)) {
        remaining      = line->get<1>();
        auto directive = line->get<0>().trim_ascii().strip_prefix("#"_str);
        if (directive.is_none()) continue;
        auto include = directive->trim_ascii().strip_prefix("include"_str);
        if (include.is_none()) continue;
        auto       operand = include->trim_ascii();
        const auto angle   = operand.starts_with("<"_str);
        if (! angle && ! operand.starts_with("\""_str)) continue;
        auto part = operand.split_at(usize(1)).get<1>().split_once(angle ? ">"_str : "\""_str);
        if (part.is_none()) continue;
        auto value = part->get<0>();
        if (value.contains("/"_str) || value.contains("\\"_str) || value.contains(" "_str) ||
            ! value.contains("."_str))
            continue;
        if (lowercase(value) != value) names.insert(String::make(value), empty {});
    }
    return Ok(empty {});
}

auto normalize(const WindowsSdk& sdk, ref<str> directory, bool library, StringSet& names)
    -> SdkResult<empty> {
    auto parent  = sdk.file(directory);
    auto entries = rstd_try(io(
        rstd::fs::read_dir(parent.as_path()), "read Windows SDK directory"_str, parent.as_path()));
    for (auto next : entries) {
        auto entry = rstd_try(io(rstd::move(next), "read Windows SDK entry"_str, parent.as_path()));
        auto type =
            rstd_try(io(entry.file_type(), "inspect Windows SDK file"_str, parent.as_path()));
        if (! type.is_file()) continue;
        auto filename = entry.file_name();
        auto name     = filename.as_os_str().to_string_lossy();
        auto lower    = lowercase(name.as_str());
        if (library && ! lower.as_str().ends_with(".lib"_str)) {
            auto path = entry.path();
            rstd_try(io(rstd::fs::remove_file(path.as_path()),
                        "prune Windows SDK symbols"_str,
                        path.as_path()));
            continue;
        }
        rstd_try(alias(parent.as_path(), name.as_str(), lower.as_str()));
        if (library) {
            auto upper = filename.as_os_str().to_ascii_uppercase();
            rstd_try(alias(
                parent.as_path(), name.as_str(), upper.as_os_str().to_string_lossy().as_str()));
        } else if (lower.as_str().ends_with(".h"_str)) {
            rstd_try(collect_spellings(entry.path().as_path(), names));
        }
    }
    return Ok(empty {});
}

auto organize(const WindowsSdk& sdk, const PathBuf& staging) -> SdkResult<empty> {
    constexpr struct {
        ref<str> source;
        ref<str> target;
        bool     library;
    } directories[] = {
        { "headers/Contents/VC/Tools/MSVC/14.44.35207/include"_str, "crt/include"_str, false },
        { "onecore/Contents/VC/Tools/MSVC/14.44.35207/lib/onecore/x64"_str,
          "crt/lib/x86_64"_str,
          true },
        { "cpp/c/Include/10.0.26100.0/shared"_str, "sdk/include/shared"_str, false },
        { "cpp/c/Include/10.0.26100.0/um"_str, "sdk/include/um"_str, false },
        { "cpp/c/Include/10.0.26100.0/ucrt"_str, "sdk/include/ucrt"_str, false },
        { "cpp/c/Include/10.0.26100.0/winrt"_str, "sdk/include/winrt"_str, false },
        { "cpp.x64/c/um/x64"_str, "sdk/lib/um/x86_64"_str, true },
        { "cpp.x64/c/ucrt/x64"_str, "sdk/lib/ucrt/x86_64"_str, true },
    };
    auto names = StringSet::make();
    names.insert("BaseTsd.h"_Str, empty {});
    names.insert("Mstcpip.h"_Str, empty {});
    for (auto dir : directories) {
        auto target = sdk.file(dir.target);
        auto parent = target.as_path().parent().unwrap();
        rstd_try(io(rstd::fs::create_dir_all(parent), "create Windows SDK directory"_str, parent));
        auto source = staging.join(PathBuf::from(dir.source).as_path());
        rstd_try(io(rstd::fs::rename(source.as_path(), target.as_path()),
                    "stage Windows SDK directory"_str,
                    source.as_path()));
        rstd_try(normalize(sdk, dir.target, dir.library, names));
    }
    for (auto key : names.keys()) {
        auto name  = key->as_str();
        auto lower = lowercase(name);
        for (auto dir : directories) {
            if (dir.library) continue;
            auto parent = sdk.file(dir.target);
            auto path   = parent.join(PathBuf::from(lower.as_str()).as_path());
            if (rstd_try(io(rstd::fs::exists(path.as_path()),
                            "inspect Windows SDK header"_str,
                            path.as_path()))) {
                rstd_try(alias(parent.as_path(), lower.as_str(), name));
                break;
            }
        }
    }
    return Ok(empty {});
}

auto fetch(const auto&                              sources,
           const PathBuf&                           staging,
           tools::ToolResolver&                     resolver,
           tools::acquisition::AcquisitionEventSink sink) -> SdkResult<empty> {
    namespace acq   = tools::acquisition;
    auto requests   = Vec<acq::VerifiedArchiveRequest>::make();
    auto extraction = tools::command_tool_requirement(tools::HostToolCapability::ArchiveExtraction,
                                                      "sdk windows install"_str);
    auto download   = tools::command_tool_requirement(tools::HostToolCapability::HttpDownload,
                                                      "sdk windows install"_str);
    for (auto payload : sources) {
        auto url = lito::parse::FetchUrl::parse(payload.url);
        auto sha = lito::parse::parse_sha256(payload.sha, lito::parse::Sha256TextMode::Canonical);
        if (url.is_err() || sha.is_err())
            return Err(
                SdkError::Message(rstd::format("invalid Windows SDK source '{}'", payload.name)));
        requests.push(
            acq::VerifiedArchiveRequest { .label  = rstd::format("Windows SDK {}", payload.name),
                                          .url    = rstd::move(url).unwrap(),
                                          .sha256 = rstd::move(sha).unwrap(),
                                          .expected_size          = Some(u64(payload.size)),
                                          .download_requirement   = download.clone(),
                                          .extraction_requirement = extraction.clone() });
    }
    auto files = acq::acquire_verified_files(
        rstd::move(requests), usize(4), resolver, resolver.environment(), false, sink);
    if (files.is_err()) return Err(SdkError::Acquisition(rstd::move(files).unwrap_err()));
    auto extractor = acq::select_archive_extractor(resolver, extraction, true);
    if (extractor.is_err()) return Err(SdkError::Acquisition(rstd::move(extractor).unwrap_err()));
    auto index = usize {};
    for (auto payload : sources) {
        auto output    = staging.join(PathBuf::from(payload.name).as_path());
        auto extracted = acq::extract_verified_archive(rstd::move((*files)[index]),
                                                       output.as_path(),
                                                       None(),
                                                       *extractor,
                                                       resolver.environment(),
                                                       sink);
        if (extracted.is_err())
            return Err(SdkError::Acquisition(rstd::move(extracted).unwrap_err()));
        ++index;
    }
    return Ok(empty {});
}
} // namespace

auto descriptor() -> String {
    auto root = rstd::json::Map::make();
    root.insert("kind"_Str, rstd::into<Json>("lito-windows-msvc-x64-v1"_str));
    root.insert("version"_Str, rstd::into<Json>(version));
    root.insert("llvm"_Str, rstd::into<Json>(llvm_version));
    root.insert("builtins"_Str, rstd::into<Json>(builtins_sha));
    for (auto payload : payloads)
        root.insert(String::make(payload.name), rstd::into<Json>(payload.sha));
    return rstd::json::to_string(Json::Object(rstd::move(root)));
}

auto validate(const WindowsSdk& sdk) -> SdkResult<empty> {
    for (auto path : { "crt/include/version"_str,
                       "crt/include/vcruntime.h"_str,
                       "crt/lib/x86_64/msvcprt.lib"_str,
                       "crt/lib/x86_64/vcruntime.lib"_str,
                       "crt/lib/x86_64/msvcrt.lib"_str,
                       "sdk/include/ucrt/corecrt.h"_str,
                       "sdk/include/shared/winerror.h"_str,
                       "sdk/include/um/windows.h"_str,
                       "sdk/include/winrt/roapi.h"_str,
                       "sdk/lib/um/x86_64/kernel32.lib"_str,
                       "sdk/lib/ucrt/x86_64/ucrt.lib"_str }) {
        auto file = sdk.file(path);
        auto info = rstd_try(io(rstd::fs::metadata(file.as_path()),
                                "inspect Windows SDK component"_str,
                                file.as_path()));
        if (! info.is_file() || info.len() == u64 {})
            return Err(SdkError::Message(
                rstd::format("invalid Windows SDK component '{}'", file.as_path())));
    }
    return verify_builtins(sdk.file(builtins_path).as_path());
}

auto webview2_descriptor() -> String {
    auto root = rstd::json::Map::make();
    root.insert("kind"_Str, rstd::into<Json>("lito-webview2-msvc-x64-v1"_str));
    root.insert("version"_Str, rstd::into<Json>(webview2_version));
    root.insert("sha256"_Str, rstd::into<Json>(webview2[0].sha));
    return rstd::json::to_string(Json::Object(rstd::move(root)));
}

auto validate_webview2(const PathBuf& root) -> SdkResult<empty> {
    for (auto entry : webview2_files) {
        auto path = root.join(PathBuf::from(entry.destination).as_path());
        auto info = rstd_try(io(rstd::fs::symlink_metadata(path.as_path()),
                                "inspect WebView2 SDK file"_str,
                                path.as_path()));
        if (! info.is_file() || info.len() == u64 {})
            return Err(
                SdkError::Message(rstd::format("invalid WebView2 SDK file '{}'", path.as_path())));
    }
    return Ok(empty {});
}

auto stage_webview2(const WindowsSdk&                        sdk,
                    const PathBuf&                           root,
                    const PathBuf&                           staging,
                    tools::ToolResolver&                     resolver,
                    tools::acquisition::AcquisitionEventSink sink) -> SdkResult<empty> {
    rstd_try(fetch(webview2, staging, resolver, sink));
    auto package = staging.join(PathBuf::from(webview2[0].name).as_path());
    for (auto entry : webview2_files) {
        auto source = package.join(PathBuf::from(entry.source).as_path());
        auto target = root.join(PathBuf::from(entry.destination).as_path());
        auto parent = target.as_path().parent().unwrap();
        rstd_try(io(rstd::fs::create_dir_all(parent), "create WebView2 SDK directory"_str, parent));
        rstd_try(io(rstd::fs::rename(source.as_path(), target.as_path()),
                    "stage WebView2 SDK file"_str,
                    source.as_path()));
        auto filename = target.as_path().file_name().unwrap().to_string_lossy();
        if (entry.destination.ends_with(".lib"_str) || entry.destination.ends_with(".h"_str))
            rstd_try(alias(parent, filename.as_str(), lowercase(filename.as_str()).as_str()));
    }
    rstd_try(validate_webview2(root));
    // WRL's nested implements.h uses a spelling missed by the original top-level SDK scan.
    auto winrt = sdk.file("sdk/include/winrt"_str);
    return alias(winrt.as_path(), "winstring.h"_str, "WinString.h"_str);
}

auto stage(const WindowsSdk&                        sdk,
           const PathBuf&                           staging,
           lito::tools::ToolResolver&               resolver,
           ref<Path>                                builtins,
           tools::acquisition::AcquisitionEventSink sink) -> SdkResult<empty> {
    rstd_try(verify_builtins(builtins));
    rstd_try(fetch(payloads, staging, resolver, sink));
    rstd_try(organize(sdk, staging));
    auto dest   = sdk.file(builtins_path);
    auto parent = dest.as_path().parent().unwrap();
    rstd_try(io(rstd::fs::create_dir_all(parent), "create Windows runtime directory"_str, parent));
    (void)rstd_try(io(rstd::fs::copy(builtins, dest.as_path()),
                      "install Windows compiler runtime"_str,
                      builtins));
    return Ok(empty {});
}
} // namespace lito::windows_sdk
