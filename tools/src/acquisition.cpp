module;
#include <rstd/enum.hpp>
#include <rstd/macro.hpp>

module lito.tools;

import :acquisition;

import rstd;
import licrypto;
import lito.core;
import lito.system;
import :error;
import :model;
import :resolver;

using namespace rstd::prelude;
using namespace rstd::literals;
using namespace lito::system;
using namespace lito::tools;
using PathBuf = rstd::path::PathBuf;

namespace lito::tools::acquisition
{

auto process_path(Vec<String>& arguments, ref<rstd::path::Path> path) -> AcquisitionResult<empty> {
    auto text = path.to_str();
    if (text.is_none()) {
        return Err(AcquisitionError::Message(
            rstd::format("acquisition path '{}' is not valid UTF-8", path)));
    }
    arguments.push(String::make(*text));
    return Ok(empty {});
}

auto archive_identity(const lito::parse::FetchUrl& url, const licrypto::Sha256Digest& sha256)
    -> String {
    return rstd::format("archive+{}#sha256:{}", url, sha256);
}

auto archive_identity(const lito::parse::FetchUrl&, const licrypto::Sha512Digest& sha512)
    -> String {
    return rstd::format("sha512:{}", sha512);
}

auto archive_digest(const VerifiedArchiveRequest& request) -> const licrypto::Sha256Digest& {
    return request.sha256;
}

auto archive_digest(const ContentArchiveRequest& request) -> const licrypto::Sha512Digest& {
    return request.sha512;
}

auto archive_fetch_key(const lito::parse::FetchUrl& url, const licrypto::Sha256Digest& sha256)
    -> AcquisitionResult<String> {
    auto identity = rstd::format("lito-fetch-v1\narchive\n{}\n{}", url, sha256);
    return Ok(rstd_try(licrypto::sha256_hex(identity.as_str())));
}

auto ordinary_file_metadata(ref<rstd::path::Path> path)
    -> AcquisitionResult<Option<rstd::fs::Metadata>> {
    auto metadata = rstd::fs::symlink_metadata(path);
    if (metadata.is_ok()) {
        if (! metadata->is_file() || metadata->is_symlink()) {
            return Err(AcquisitionError::Message(
                rstd::format("acquisition file '{}' must be an ordinary file", path)));
        }
        return Ok(Some(rstd::move(metadata).unwrap()));
    }
    auto error = rstd::move(metadata).unwrap_err();
    if (error.kind() == rstd::io::error::ErrorKind { rstd::io::error::ErrorKind::NotFound }) {
        return Ok(None());
    }
    return Err(AcquisitionError::Io(
        "inspect acquisition file"_Str, PathBuf::from(path), rstd::move(error)));
}

template<typename Digest>
auto file_digest(ref<rstd::path::Path> path) -> AcquisitionResult<Digest> {
    auto opened = rstd::fs::File::open(path);
    if (opened.is_err()) {
        return Err(AcquisitionError::Io(
            "open acquisition file"_Str, PathBuf::from(path), rstd::move(opened).unwrap_err()));
    }
    auto file   = rstd::move(opened).unwrap();
    auto state  = rstd_try([] {
        if constexpr (rstd::mtp::same_as<Digest, licrypto::Sha512Digest>) {
            return licrypto::Sha512::make();
        } else {
            return licrypto::Sha256::make();
        }
    }());
    auto buffer = array<u8, 65536> {};
    while (true) {
        auto read = file.read(buffer.as_mut_slice());
        if (read.is_err()) {
            return Err(AcquisitionError::Io(
                "read acquisition file"_Str, PathBuf::from(path), rstd::move(read).unwrap_err()));
        }
        if (*read == usize {}) break;
        rstd_try(state.update(slice<u8>::from_raw_parts(buffer.as_ptr(), *read)));
    }
    return Ok(rstd_try(rstd::move(state).finalize_digest()));
}

template<typename Digest>
auto file_digest_matches(ref<rstd::path::Path> path, const Digest& expected)
    -> AcquisitionResult<bool> {
    return Ok(rstd_try(file_digest<Digest>(path)) == expected);
}

template<typename Request>
auto verified_file(ref<rstd::path::Path> path, const Request& request)
    -> AcquisitionResult<Option<VerifiedFile>> {
    auto metadata = rstd_try(ordinary_file_metadata(path));
    if (metadata.is_none()) return Ok(None());
    if (request.expected_size.is_some() && metadata->len() != *request.expected_size) {
        return Ok(None());
    }
    if (! rstd_try(file_digest_matches(path, archive_digest(request)))) return Ok(None());
    return Ok(Some(VerifiedFile {
        .identity = archive_identity(request.url, archive_digest(request)),
        .path     = PathBuf::from(path),
        .size     = metadata->len(),
    }));
}

auto reserve_staging_path(ref<rstd::path::Path> bucket) -> AcquisitionResult<PathBuf> {
    for (usize index {}; index < usize(64); ++index) {
        auto candidate = PathBuf::from(bucket).join(
            PathBuf::from(rstd::format("source.tmp.{}", index)).as_path());
        auto created = rstd::fs::File::create_new(candidate.as_path());
        if (created.is_ok()) return Ok(rstd::move(candidate));
        auto error = rstd::move(created).unwrap_err();
        if (error.kind() !=
            rstd::io::error::ErrorKind { rstd::io::error::ErrorKind::AlreadyExists }) {
            return Err(AcquisitionError::Io("reserve acquisition staging file"_Str,
                                            PathBuf::from(candidate.as_path()),
                                            rstd::move(error)));
        }
    }
    return Err(AcquisitionError::Message("cannot reserve acquisition staging file"_Str));
}

template<typename Request>
auto download_archive(const Request&                    request,
                      ref<rstd::path::Path>             curl,
                      ref<rstd::path::Path>             staging,
                      ref<rstd::path::Path>             source,
                      const ResolvedProcessEnvironment& environment,
                      AcquisitionEventSink              observer) -> AcquisitionResult<empty> {
    auto arguments = Vec<String>::make();
    rstd_try(process_path(arguments, curl));
    if constexpr (rstd::mtp::same_as<Request, ContentArchiveRequest>) {
        arguments.push("--disable"_Str);
        arguments.push("--proto"_Str);
        arguments.push("=https"_Str);
    }
    arguments.push("--fail"_Str);
    if constexpr (! rstd::mtp::same_as<Request, ContentArchiveRequest>)
        arguments.push("--location"_Str);
    arguments.push("--silent"_Str);
    arguments.push("--show-error"_Str);
    arguments.push("--globoff"_Str);
    arguments.push("--output"_Str);
    rstd_try(process_path(arguments, staging));
    arguments.push("--"_Str);
    arguments.push(String::make(request.url.as_str()));
    if (observer.notify != nullptr) {
        observer.notify(observer.context,
                        AcquisitionEvent {
                            .kind        = AcquisitionEventKind::Fetch,
                            .label       = request.label.as_str(),
                            .source      = request.url.as_str(),
                            .destination = source,
                        });
    }
    auto started    = rstd::time::Instant::now();
    auto downloaded = run_command(arguments, environment);
    if (observer.notify != nullptr) {
        observer.notify(observer.context,
                        AcquisitionEvent {
                            .kind        = AcquisitionEventKind::Fetch,
                            .label       = request.label.as_str(),
                            .source      = request.url.as_str(),
                            .destination = source,
                            .elapsed     = started.elapsed(),
                            .completed   = true,
                        });
    }
    if (downloaded.is_err()) {
        return Err(AcquisitionError::System(rstd::format("download '{}'", request.url),
                                            rstd::move(downloaded).unwrap_err()));
    }
    if (downloaded->exit_code != i32 {}) {
        return Err(
            AcquisitionError::Message(rstd::format("download '{}' failed with exit code {}:\n{}{}",
                                                   request.url,
                                                   downloaded->exit_code,
                                                   downloaded->standard_output,
                                                   downloaded->standard_error)));
    }
    return Ok(empty {});
}

template<typename Request>
auto publish_archive(const Request&                    request,
                     PathBuf                           source,
                     Option<ref<rstd::path::Path>>     curl,
                     const ResolvedProcessEnvironment& environment,
                     AcquisitionEventSink observer) -> AcquisitionResult<VerifiedFile> {
    auto existing = rstd_try(ordinary_file_metadata(source.as_path()));
    auto staging  = rstd_try(reserve_staging_path(source.as_path().parent().unwrap()));
    struct StagingCleanup {
        ref<rstd::path::Path> path;
        bool                  published {};
        ~StagingCleanup() {
            if (! published) (void)rstd::fs::remove_file(path);
        }
    } cleanup { staging.as_path() };
    if (request.provided_source.is_some()) {
        auto path     = request.provided_source->as_path();
        auto metadata = rstd_try(ordinary_file_metadata(path));
        if (metadata.is_none())
            return Err(
                AcquisitionError::Message(rstd::format("missing source bundle file '{}'", path)));
        auto copied = rstd::fs::copy(path, staging.as_path());
        if (copied.is_err()) {
            return Err(AcquisitionError::Io("copy source bundle file"_Str,
                                            PathBuf::from(path),
                                            rstd::move(copied).unwrap_err()));
        }
    } else {
        rstd_try(download_archive(
            request, curl.unwrap(), staging.as_path(), source.as_path(), environment, observer));
    }
    auto staged_metadata = rstd_try(ordinary_file_metadata(staging.as_path()));
    if (staged_metadata.is_none()) {
        return Err(AcquisitionError::Message(
            rstd::format("download '{}' did not produce an ordinary file", request.url)));
    }
    if (request.expected_size.is_some() && staged_metadata->len() != *request.expected_size) {
        auto actual = staged_metadata->len();
        return Err(AcquisitionError::Message(rstd::format("download '{}' has size {}, expected {}",
                                                          request.url,
                                                          actual,
                                                          *request.expected_size)));
    }
    if (! rstd_try(file_digest_matches(staging.as_path(), archive_digest(request)))) {
        auto algorithm =
            rstd::mtp::same_as<Request, ContentArchiveRequest> ? "SHA-512"_str : "SHA-256"_str;
        return Err(AcquisitionError::Message(
            rstd::format("{} '{}' does not match {} '{}'",
                         request.provided_source.is_some() ? "source bundle"_str : "download"_str,
                         request.url,
                         algorithm,
                         archive_digest(request))));
    }
    if (existing.is_some()) {
        auto removed = rstd::fs::remove_file(source.as_path());
        if (removed.is_err()) {
            return Err(AcquisitionError::Io("replace cached acquisition file"_Str,
                                            PathBuf::from(source.as_path()),
                                            rstd::move(removed).unwrap_err()));
        }
    }
    auto published = rstd::fs::rename(staging.as_path(), source.as_path());
    if (published.is_err()) {
        return Err(AcquisitionError::Io("publish cached acquisition file"_Str,
                                        PathBuf::from(source.as_path()),
                                        rstd::move(published).unwrap_err()));
    }
    cleanup.published = true;
    return Ok(VerifiedFile {
        .identity = archive_identity(request.url, archive_digest(request)),
        .path     = rstd::move(source),
        .size     = staged_metadata->len(),
    });
}

auto acquire_cached_file(VerifiedArchiveRequest            request,
                         const SourceCacheSession&         session,
                         const FileCacheLayout&            layout,
                         ref<rstd::path::Path>             curl,
                         const ResolvedProcessEnvironment& environment,
                         AcquisitionEventSink observer) -> AcquisitionResult<VerifiedFile> {
    (void)session;
    auto key     = rstd_try(archive_fetch_key(request.url, request.sha256));
    auto bucket  = layout.bucket(key.as_str());
    auto created = rstd::fs::create_dir_all(bucket.as_path());
    if (created.is_err()) {
        return Err(AcquisitionError::Io("create acquisition cache bucket"_Str,
                                        PathBuf::from(bucket.as_path()),
                                        rstd::move(created).unwrap_err()));
    }
    auto source = layout.source(key.as_str());
    auto cached = rstd_try(verified_file(source.as_path(), request));
    if (cached.is_some()) return Ok(rstd::move(cached).unwrap());
    return publish_archive(request, rstd::move(source), Some(curl), environment, observer);
}

struct LockedContentEntry {
    PathBuf            root;
    rstd::fs::FileLock lock;
};

auto lock_content_entry(ref<str> name, ref<str> key) -> AcquisitionResult<LockedContentEntry> {
    auto data    = rstd_try(LitoDataRoot::resolve());
    auto cache   = rstd_try(data.open_archive_cache());
    auto area    = cache.join(PathBuf::from(name).as_path());
    auto root    = area.join(PathBuf::from(key).as_path());
    auto created = rstd::fs::create_dir_all(root.as_path());
    if (created.is_err()) {
        return Err(AcquisitionError::Io(
            "create archive cache entry"_Str, rstd::move(root), rstd::move(created).unwrap_err()));
    }
    auto path = root.join(PathBuf::from("lock"_str).as_path());
    rstd_try(ordinary_file_metadata(path.as_path()));
    auto opened =
        rstd::fs::OpenOptions::make().read(true).write(true).create(true).open(path.as_path());
    if (opened.is_err()) {
        return Err(AcquisitionError::Io(
            "open archive cache lock"_Str, rstd::move(path), rstd::move(opened).unwrap_err()));
    }
    auto lock =
        rstd::fs::FileLock::acquire(rstd::move(opened).unwrap(), rstd::fs::FileLockMode::Exclusive);
    if (lock.is_err()) {
        return Err(AcquisitionError::Io(
            "lock archive cache entry"_Str, rstd::move(path), rstd::move(lock).unwrap_err()));
    }
    return Ok(LockedContentEntry { .root = rstd::move(root), .lock = rstd::move(lock).unwrap() });
}

auto acquire_content_archive(const ContentArchiveRequest&      request,
                             lito::tools::ToolResolver&        resolver,
                             const ResolvedProcessEnvironment& environment,
                             bool                              offline,
                             AcquisitionEventSink observer) -> AcquisitionResult<VerifiedFile> {
    auto entry  = rstd_try(lock_content_entry("sha512"_str, request.sha512.to_hex().as_str()));
    auto source = entry.root.join(PathBuf::from("source"_str).as_path());
    auto cached = rstd_try(verified_file(source.as_path(), request));
    if (cached.is_some()) {
        resolver.report_not_required(request.download_requirement,
                                     "verified content archive is available"_str);
        return Ok(rstd::move(cached).unwrap());
    }
    if (request.provided_source.is_some()) {
        resolver.report_not_required(request.download_requirement,
                                     "source bundle entry is available"_str);
        return publish_archive(request, rstd::move(source), None(), environment, observer);
    }
    if (offline) {
        return Err(AcquisitionError::Message(rstd::format(
            "offline acquisition requires '{}' (missing or invalid SHA-512 archive '{}')",
            request.label,
            source.as_path())));
    }
    auto curl = resolver.require(lito::tools::Tool::Curl, request.download_requirement);
    if (curl.is_err()) {
        return Err(
            AcquisitionError::Tools("resolve curl executable"_Str, rstd::move(curl).unwrap_err()));
    }
    return publish_archive(
        request, rstd::move(source), Some(curl->executable.as_path()), environment, observer);
}

struct FetchTask {
    usize        request {};
    VerifiedFile file;
};

auto extractor_invocation(const ArchiveExtractor& extractor,
                          ref<rstd::path::Path>   archive,
                          ref<str> operation = "xvf"_str) -> AcquisitionResult<Vec<String>> {
    auto arguments = Vec<String>::make();
    rstd_try(process_path(arguments, extractor.tool.executable.as_path()));
    if (extractor.kind == ArchiveExtractorKind::CMakeTar) {
        arguments.push("-E"_Str);
        arguments.push("tar"_Str);
    }
    arguments.push(String::make(operation));
    rstd_try(process_path(arguments, archive));
    return Ok(rstd::move(arguments));
}

auto clean_extraction_destination(ref<rstd::path::Path> destination) -> AcquisitionResult<empty> {
    auto metadata = rstd::fs::symlink_metadata(destination);
    if (metadata.is_ok()) {
        if (! metadata->is_dir() || metadata->is_symlink()) {
            return Err(AcquisitionError::Message(rstd::format(
                "archive extraction destination '{}' must be a real directory", destination)));
        }
        auto removed = rstd::fs::remove_dir_all(destination);
        if (removed.is_err()) {
            return Err(AcquisitionError::Io("reset archive extraction"_Str,
                                            PathBuf::from(destination),
                                            rstd::move(removed).unwrap_err()));
        }
    } else {
        auto error = rstd::move(metadata).unwrap_err();
        if (error.kind() != rstd::io::error::ErrorKind { rstd::io::error::ErrorKind::NotFound }) {
            return Err(AcquisitionError::Io(
                "inspect archive extraction"_Str, PathBuf::from(destination), rstd::move(error)));
        }
    }
    auto created = rstd::fs::create_dir_all(destination);
    if (created.is_err()) {
        return Err(AcquisitionError::Io("create archive extraction"_Str,
                                        PathBuf::from(destination),
                                        rstd::move(created).unwrap_err()));
    }
    return Ok(empty {});
}

} // namespace lito::tools::acquisition

namespace lito::tools::acquisition
{

auto acquire_verified_files(Vec<VerifiedArchiveRequest>       requests,
                            usize                             jobs,
                            lito::tools::ToolResolver&        resolver,
                            const ResolvedProcessEnvironment& environment,
                            bool                              offline,
                            AcquisitionEventSink observer) -> AcquisitionResult<Vec<VerifiedFile>> {
    if (jobs == usize {}) {
        return Err(AcquisitionError::Message("acquisition jobs must be greater than zero"_Str));
    }
    auto files   = Vec<Option<VerifiedFile>>::with_capacity(requests.len());
    auto pending = Vec<usize>::make();
    for (usize index {}; index < requests.len(); ++index) {
        if (requests[index].provided_source.is_some()) {
            auto provided = rstd_try(
                verified_file(requests[index].provided_source->as_path(), requests[index]));
            if (provided.is_none()) {
                return Err(AcquisitionError::Message(
                    rstd::format("provided source '{}' does not match '{}'",
                                 requests[index].provided_source->as_path(),
                                 requests[index].label)));
            }
            resolver.report_not_required(requests[index].download_requirement,
                                         "verified source bundle entry is available"_str);
            files.push(Some(rstd::move(provided).unwrap()));
        } else {
            files.push(None());
            pending.push(usize(index));
        }
    }
    if (! pending.is_empty()) {
        auto data = LitoDataRoot::resolve();
        if (data.is_err()) return Err(rstd::into<AcquisitionError>(rstd::move(data).unwrap_err()));
        auto session = data->acquire_source_cache();
        if (session.is_err()) {
            return Err(rstd::into<AcquisitionError>(rstd::move(session).unwrap_err()));
        }
        auto layout = session->open_file_cache();
        if (layout.is_err()) {
            return Err(rstd::into<AcquisitionError>(rstd::move(layout).unwrap_err()));
        }
        auto downloads = Vec<usize>::make();
        for (const auto index : pending) {
            auto key = rstd_try(archive_fetch_key(requests[index].url, requests[index].sha256));
            auto cached =
                rstd_try(verified_file(layout->source(key.as_str()).as_path(), requests[index]));
            if (cached.is_some()) {
                resolver.report_not_required(requests[index].download_requirement,
                                             "verified file cache entry is available"_str);
                files[index] = Some(rstd::move(cached).unwrap());
            } else {
                downloads.push(usize(index));
            }
        }
        if (! downloads.is_empty() && offline) {
            return Err(AcquisitionError::Message(
                rstd::format("offline acquisition cannot fetch '{}'",
                             requests[downloads[usize {}]].url.as_str())));
        }
        if (! downloads.is_empty()) {
            auto curl = resolver.require(lito::tools::Tool::Curl,
                                         requests[downloads[usize {}]].download_requirement);
            if (curl.is_err()) {
                return Err(AcquisitionError::Tools("resolve curl executable"_Str,
                                                   rstd::move(curl).unwrap_err()));
            }
            const auto workers = jobs < downloads.len() ? jobs : downloads.len();
            auto created = rstd::thread::BlockingTaskGroup<AcquisitionResult<FetchTask>>::make(
                workers, downloads.len());
            if (created.is_err()) {
                return Err(AcquisitionError::Message("cannot create acquisition executor"_Str));
            }
            auto group = rstd::move(created).unwrap_unchecked();
            for (const auto index : downloads) {
                auto request      = rstd::move(requests[index]);
                auto task_session = session->clone();
                auto task_layout  = layout->clone();
                auto task_curl    = curl->executable.clone();
                auto task_env     = environment.clone();
                auto submitted = group.submit([index,
                                               request     = rstd::move(request),
                                               session     = rstd::move(task_session),
                                               layout      = rstd::move(task_layout),
                                               curl        = rstd::move(task_curl),
                                               environment = rstd::move(task_env),
                                               observer]() mutable -> AcquisitionResult<FetchTask> {
                    auto file = acquire_cached_file(rstd::move(request),
                                                    session,
                                                    layout,
                                                    curl.as_path(),
                                                    environment,
                                                    observer);
                    if (file.is_err()) return Err(rstd::move(file).unwrap_err());
                    return Ok(FetchTask {
                        .request = index,
                        .file    = rstd::move(file).unwrap(),
                    });
                });
                if (submitted.is_err()) {
                    return Err(AcquisitionError::Message("cannot submit acquisition task"_Str));
                }
            }
            auto outcomes = rstd::move(group).join();
            for (auto& outcome : outcomes) {
                auto value = rstd::move(outcome).into_value();
                if (value.is_none()) {
                    return Err(AcquisitionError::Message("acquisition task was cancelled"_Str));
                }
                auto task = rstd::move(value).unwrap_unchecked();
                if (task.is_err()) return Err(rstd::move(task).unwrap_err());
                auto complete           = rstd::move(task).unwrap();
                files[complete.request] = Some(rstd::move(complete.file));
            }
        }
    }
    auto result = Vec<VerifiedFile>::with_capacity(files.len());
    for (auto& file : files) {
        if (file.is_none())
            return Err(AcquisitionError::Message("acquisition result is missing"_Str));
        result.push(rstd::move(file).unwrap());
    }
    return Ok(rstd::move(result));
}

auto select_archive_extractor(lito::tools::ToolResolver&              resolver,
                              const lito::tools::HostToolRequirement& requirement,
                              bool zip) -> AcquisitionResult<ArchiveExtractor> {
    lito::tools::Tool first  = lito::tools::Tool::BsdTar;
    lito::tools::Tool second = lito::tools::Tool::Tar;
    if (resolver.tools().explicitly_configured(lito::tools::Tool::Tar) &&
        ! resolver.tools().explicitly_configured(lito::tools::Tool::BsdTar)) {
        first  = lito::tools::Tool::Tar;
        second = lito::tools::Tool::BsdTar;
    }
    const lito::tools::Tool candidates[] = { first, second };
    auto                    attempts     = String::make();
    for (const auto candidate : candidates) {
        if (zip && candidate == lito::tools::Tool::Tar) continue;
        if (candidate == second &&
            resolver.tools().requested(first).as_os_str().as_encoded_bytes() ==
                resolver.tools().requested(second).as_os_str().as_encoded_bytes()) {
            continue;
        }
        auto probed = resolver.probe(candidate);
        if (probed.is_err()) {
            return Err(AcquisitionError::Tools(
                rstd::format("probe {} archive extractor", lito::tools::tool_name(candidate)),
                rstd::move(probed).unwrap_err()));
        }
        if (probed->is_some()) {
            auto result = ArchiveExtractor {
                .kind = candidate == lito::tools::Tool::BsdTar ? ArchiveExtractorKind::BsdTar
                                                               : ArchiveExtractorKind::Tar,
                .tool = rstd::move(probed).unwrap().unwrap(),
            };
            resolver.report(requirement, result.provider_name(), result.tool);
            return Ok(rstd::move(result));
        }
        resolver.report_candidate_missing(
            requirement, lito::tools::tool_name(candidate), candidate);
        attempts.push_str(rstd::format("\n    {} '{}': not found",
                                       lito::tools::tool_name(candidate),
                                       resolver.tools().requested(candidate))
                              .as_str());
    }
    auto cmake = resolver.probe(lito::tools::Tool::CMake);
    if (cmake.is_err()) {
        return Err(AcquisitionError::Tools("probe CMake archive extractor"_Str,
                                           rstd::move(cmake).unwrap_err()));
    }
    if (cmake->is_some()) {
        auto result = ArchiveExtractor {
            .kind = ArchiveExtractorKind::CMakeTar,
            .tool = rstd::move(cmake).unwrap().unwrap(),
        };
        resolver.report(requirement, result.provider_name(), result.tool);
        return Ok(rstd::move(result));
    }
    resolver.report_candidate_missing(requirement, "cmake -E tar"_str, lito::tools::Tool::CMake);
    attempts.push_str(rstd::format("\n    cmake -E tar via '{}': not found",
                                   resolver.tools().requested(lito::tools::Tool::CMake))
                          .as_str());
    return Err(AcquisitionError::Message(
        rstd::format("cannot provide {} required by {}; tried:{}",
                     lito::tools::host_tool_capability_name(requirement.capability),
                     lito::tools::host_tool_requirement_origin_text(requirement.origin),
                     attempts.as_str())));
}

auto extract_verified_archive(VerifiedFile                      file,
                              ref<rstd::path::Path>             destination,
                              Option<ref<str>>                  expected_root,
                              const ArchiveExtractor&           extractor,
                              const ResolvedProcessEnvironment& environment,
                              AcquisitionEventSink              observer)
    -> AcquisitionResult<ExtractedArchive> {
    rstd_try(clean_extraction_destination(destination));
    auto arguments = rstd_try(extractor_invocation(extractor, file.path.as_path()));
    if (observer.notify != nullptr) {
        observer.notify(observer.context,
                        AcquisitionEvent {
                            .kind        = AcquisitionEventKind::Extract,
                            .label       = file.identity.as_str(),
                            .source      = file.identity.as_str(),
                            .destination = destination,
                        });
    }
    auto started = rstd::time::Instant::now();
    auto status  = run_command(arguments, environment, Some(destination));
    if (observer.notify != nullptr) {
        observer.notify(observer.context,
                        AcquisitionEvent {
                            .kind        = AcquisitionEventKind::Extract,
                            .label       = file.identity.as_str(),
                            .source      = file.identity.as_str(),
                            .destination = destination,
                            .elapsed     = started.elapsed(),
                            .completed   = true,
                        });
    }
    if (status.is_err()) {
        (void)rstd::fs::remove_dir_all(destination);
        return Err(AcquisitionError::System("extract verified archive"_Str,
                                            rstd::move(status).unwrap_err()));
    }
    if (status->exit_code != i32 {}) {
        (void)rstd::fs::remove_dir_all(destination);
        return Err(AcquisitionError::Message(
            rstd::format("archive extraction with {} failed with exit code {}:\n{}{}",
                         extractor.provider_name(),
                         status->exit_code,
                         status->standard_output,
                         status->standard_error)));
    }

    auto root = PathBuf::from(destination);
    if (expected_root.is_some()) {
        root.push(PathBuf::from(*expected_root).as_path());
        auto opened = rstd::fs::read_dir(destination);
        if (opened.is_err()) {
            return Err(AcquisitionError::Io("enumerate archive"_Str,
                                            PathBuf::from(destination),
                                            rstd::move(opened).unwrap_err()));
        }
        auto entries = rstd::move(opened).unwrap();
        auto count   = usize {};
        for (auto next : entries) {
            if (next.is_err()) {
                return Err(AcquisitionError::Io("enumerate archive"_Str,
                                                PathBuf::from(destination),
                                                rstd::move(next).unwrap_err()));
            }
            auto entry = rstd::move(next).unwrap();
            ++count;
            if (entry.file_name().as_os_str().as_encoded_bytes() !=
                PathBuf::from(*expected_root).as_path().as_os_str().as_encoded_bytes()) {
                return Err(AcquisitionError::Message(rstd::format(
                    "archive contains unexpected top-level entry '{}'", entry.path().as_path())));
            }
        }
        if (count != usize(1)) {
            return Err(AcquisitionError::Message(
                rstd::format("archive root '{}' is not the only top-level entry", *expected_root)));
        }
    } else {
        auto opened = rstd::fs::read_dir(destination);
        if (opened.is_err()) {
            return Err(AcquisitionError::Io("enumerate archive"_Str,
                                            PathBuf::from(destination),
                                            rstd::move(opened).unwrap_err()));
        }
        auto entries = rstd::move(opened).unwrap();
        auto only    = Option<PathBuf> {};
        auto count   = usize {};
        for (auto next : entries) {
            if (next.is_err()) {
                return Err(AcquisitionError::Io("enumerate archive"_Str,
                                                PathBuf::from(destination),
                                                rstd::move(next).unwrap_err()));
            }
            auto entry = rstd::move(next).unwrap();
            ++count;
            if (count == usize(1)) {
                auto type = entry.file_type();
                if (type.is_err()) {
                    auto path = entry.path();
                    return Err(AcquisitionError::Io("inspect archive entry"_Str,
                                                    PathBuf::from(path.as_path()),
                                                    rstd::move(type).unwrap_err()));
                }
                if (type->is_dir()) only = Some(entry.path());
            }
        }
        if (count == usize(1) && only.is_some()) root = rstd::move(only).unwrap();
    }
    auto canonical = rstd::fs::canonicalize(root.as_path());
    if (canonical.is_err()) {
        return Err(AcquisitionError::Io("resolve archive root"_Str,
                                        PathBuf::from(root.as_path()),
                                        rstd::move(canonical).unwrap_err()));
    }
    auto canonical_destination = rstd::fs::canonicalize(destination);
    if (canonical_destination.is_err()) {
        return Err(AcquisitionError::Io("resolve archive destination"_Str,
                                        PathBuf::from(destination),
                                        rstd::move(canonical_destination).unwrap_err()));
    }
    if (! canonical->as_path().starts_with(canonical_destination->as_path())) {
        return Err(AcquisitionError::Message(rstd::format(
            "archive root '{}' is outside extraction destination", canonical->as_path())));
    }
    auto metadata = rstd::fs::metadata(canonical->as_path());
    if (metadata.is_err()) {
        return Err(AcquisitionError::Io("inspect archive root"_Str,
                                        PathBuf::from(canonical->as_path()),
                                        rstd::move(metadata).unwrap_err()));
    }
    if (! metadata->is_dir()) {
        return Err(AcquisitionError::Message(
            rstd::format("archive root '{}' is not a directory", canonical->as_path())));
    }
    return Ok(ExtractedArchive {
        .root     = rstd::move(canonical).unwrap(),
        .identity = rstd::move(file.identity),
    });
}

auto inspect_content_archive(const ArchiveExtractor&           extractor,
                             ref<rstd::path::Path>             archive,
                             ref<str>                          expected_root,
                             const ResolvedProcessEnvironment& environment)
    -> AcquisitionResult<empty> {
    // Check the complete file list before allowing the extractor to write any paths.
    auto prefix = rstd::format("{}/", expected_root);
    auto names  = rstd::collections::BTreeMap<String, empty>::make();
    auto count  = usize {};
    for (auto mode : { "tf"_str, "tvf"_str }) {
        auto args    = rstd_try(extractor_invocation(extractor, archive, mode));
        auto listing = rstd_try(run_command(args, environment));
        if (listing.exit_code != i32 {}) {
            return Err(
                AcquisitionError::Message(rstd::format("cannot inspect archive '{}' with {}: {}",
                                                       archive,
                                                       extractor.provider_name(),
                                                       listing.standard_error)));
        }
        auto remaining = listing.standard_output.as_str();
        while (! remaining.is_empty()) {
            auto next = remaining.split_once("\n"_str);
            auto line = next.is_some() ? next->get<0>() : remaining;
            remaining = next.is_some() ? next->get<1>() : ""_str;
            if (auto normalized = line.strip_suffix("\r"_str); normalized.is_some()) {
                line = *normalized;
            }
            if (mode == "tvf"_str) {
                if (! line.starts_with("-"_str) && ! line.starts_with("d"_str)) {
                    return Err(AcquisitionError::Message(rstd::format(
                        "archive '{}' contains a link or unsupported entry: {}", archive, line)));
                }
                ++count;
                continue;
            }
            auto name = line.strip_suffix("/"_str).unwrap_or(line);
            if ((name != expected_root && ! name.starts_with(prefix.as_str())) ||
                lito::source::SourcePath::parse(name).is_err()) {
                return Err(AcquisitionError::Message(
                    rstd::format("archive '{}' contains unsafe path '{}', expected root '{}'",
                                 archive,
                                 name,
                                 expected_root)));
            }
            if (names.insert(String::make(name), empty {}).is_some()) {
                return Err(AcquisitionError::Message(
                    rstd::format("archive '{}' contains duplicate path '{}'", archive, name)));
            }
        }
    }
    if (count == usize {} || count != names.len()) {
        return Err(AcquisitionError::Message(
            rstd::format("archive '{}' has an empty or inconsistent file listing", archive)));
    }
    return Ok(empty {});
}

auto content_tree_digest(ref<rstd::path::Path> directory, bool seal) -> AcquisitionResult<String> {
    auto opened = rstd::fs::read_dir(directory);
    if (opened.is_err()) {
        return Err(AcquisitionError::Io("enumerate archive tree"_Str,
                                        PathBuf::from(directory),
                                        rstd::move(opened).unwrap_err()));
    }
    auto entries = rstd::move(opened).unwrap();
    auto records = Vec<String>::make();
    for (auto next : entries) {
        if (next.is_err()) {
            return Err(AcquisitionError::Io("enumerate archive tree"_Str,
                                            PathBuf::from(directory),
                                            rstd::move(next).unwrap_err()));
        }
        auto entry    = rstd::move(next).unwrap();
        auto path     = entry.path();
        auto metadata = rstd::fs::symlink_metadata(path.as_path());
        if (metadata.is_err()) {
            return Err(AcquisitionError::Io(
                "inspect archive entry"_Str, rstd::move(path), rstd::move(metadata).unwrap_err()));
        }
        auto component = entry.file_name();
        auto name      = component.as_os_str().to_str();
        if (name.is_none() || metadata->is_symlink() ||
            (! metadata->is_dir() && (! metadata->is_file() || metadata->nlink() > u64(1)))) {
            return Err(AcquisitionError::Message(
                rstd::format("unsupported archive entry '{}'", path.as_path())));
        }
        if (metadata->is_dir()) {
            auto digest = rstd_try(content_tree_digest(path.as_path(), seal));
            records.push(rstd::format("d {} {}\n", digest, *name));
        } else {
            auto permissions = metadata->permissions();
            if (seal) {
                permissions.set_readonly(true);
                auto changed = rstd::fs::set_permissions(path.as_path(), permissions);
                if (changed.is_err()) {
                    return Err(AcquisitionError::Io("make archive entry read-only"_Str,
                                                    rstd::move(path),
                                                    rstd::move(changed).unwrap_err()));
                }
            }
            auto digest = rstd_try(file_digest<licrypto::Sha256Digest>(path.as_path()));
            records.push(rstd::format("f {} {} {}\n", digest, permissions.readonly(), *name));
        }
    }
    rstd::slice_::sort_unstable_by(records.as_mut_slice().as_mut_ref(),
                                   [](const String& a, const String& b) {
                                       return a < b;
                                   });
    auto state = rstd_try(licrypto::Sha256::make());
    for (const auto& record : records) rstd_try(state.update(record.as_str().as_bytes()));
    return Ok(rstd_try(rstd::move(state).finalize_digest()).to_hex());
}

auto materialize_content_tree(VerifiedFile                            file,
                              ref<str>                                expected_root,
                              const lito::tools::HostToolRequirement& requirement,
                              lito::tools::ToolResolver&              resolver,
                              const ResolvedProcessEnvironment&       environment,
                              AcquisitionEventSink                    observer)
    -> AcquisitionResult<ExtractedArchive> {
    if (lito::source::SourcePath::parse(expected_root).is_err() ||
        expected_root.contains("/"_str)) {
        return Err(AcquisitionError::Message("invalid content archive root"_Str));
    }
    auto identity = rstd::format("lito-archive-tree-v1\n{}\n{}", file.identity, expected_root);
    auto key      = rstd_try(licrypto::sha256_hex(identity.as_str()));
    auto entry    = rstd_try(lock_content_entry("trees"_str, key.as_str()));
    auto tree     = entry.root.join(PathBuf::from("contents"_str).as_path());
    auto root     = tree.join(PathBuf::from(expected_root).as_path());
    auto marker   = tree.join(PathBuf::from("complete"_str).as_path());
    auto existing = rstd::fs::symlink_metadata(tree.as_path());
    auto replace  = existing.is_ok();
    if (replace) {
        if (! existing->is_dir() || existing->is_symlink()) {
            return Err(AcquisitionError::Message(
                rstd::format("invalid archive tree directory '{}'", tree.as_path())));
        }
        auto package = rstd::fs::symlink_metadata(root.as_path());
        if (package.is_ok() && package->is_dir() && ! package->is_symlink() &&
            rstd_try(ordinary_file_metadata(marker.as_path())).is_some()) {
            auto receipt = rstd::fs::read_to_string(marker.as_path());
            auto digest  = rstd_try(content_tree_digest(root.as_path(), false));
            if (receipt.is_ok() && *receipt == digest.as_str()) {
                resolver.report_not_required(requirement, "verified archive tree is available"_str);
                return Ok(ExtractedArchive { .root     = rstd::move(root),
                                             .identity = rstd::move(identity) });
            }
        }
    } else {
        auto error = rstd::move(existing).unwrap_err();
        if (error.kind() != rstd::io::error::ErrorKind { rstd::io::error::ErrorKind::NotFound }) {
            return Err(AcquisitionError::Io(
                "inspect archive tree"_Str, rstd::move(tree), rstd::move(error)));
        }
    }
    auto extractor = rstd_try(select_archive_extractor(resolver, requirement));
    rstd_try(inspect_content_archive(extractor, file.path.as_path(), expected_root, environment));
    auto staging = entry.root.join(PathBuf::from("staging"_str).as_path());
    struct StagingCleanup {
        ref<rstd::path::Path> path;
        bool                  published {};
        ~StagingCleanup() {
            if (! published) (void)rstd::fs::remove_dir_all(path);
        }
    } cleanup { staging.as_path() };
    auto prepared    = rstd_try(extract_verified_archive(rstd::move(file),
                                                         staging.as_path(),
                                                         Some(expected_root),
                                                         extractor,
                                                         environment,
                                                         observer));
    auto staged_root = staging.join(PathBuf::from(expected_root).as_path());
    auto metadata    = rstd::fs::symlink_metadata(staged_root.as_path());
    if (metadata.is_err() || ! metadata->is_dir() || metadata->is_symlink()) {
        return Err(AcquisitionError::Message("archive root is not an ordinary directory"_Str));
    }
    auto digest        = rstd_try(content_tree_digest(prepared.root.as_path(), true));
    auto staged_marker = staging.join(PathBuf::from("complete"_str).as_path());
    auto written       = rstd::fs::write(staged_marker.as_path(), digest.as_str().as_bytes());
    if (written.is_err()) {
        return Err(AcquisitionError::Io("write archive tree receipt"_Str,
                                        rstd::move(staged_marker),
                                        rstd::move(written).unwrap_err()));
    }
    if (replace) {
        auto removed = rstd::fs::remove_dir_all(tree.as_path());
        if (removed.is_err()) {
            return Err(AcquisitionError::Io("replace invalid archive tree"_Str,
                                            rstd::move(tree),
                                            rstd::move(removed).unwrap_err()));
        }
    }
    auto published = rstd::fs::rename(staging.as_path(), tree.as_path());
    if (published.is_err()) {
        return Err(AcquisitionError::Io(
            "publish archive tree"_Str, rstd::move(tree), rstd::move(published).unwrap_err()));
    }
    cleanup.published = true;
    return Ok(ExtractedArchive { .root = rstd::move(root), .identity = rstd::move(identity) });
}

} // namespace lito::tools::acquisition
