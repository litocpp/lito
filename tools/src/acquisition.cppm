module;
#include <rstd/enum.hpp>
#include <rstd/macro.hpp>

export module lito.tools:acquisition;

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

export namespace lito::tools::acquisition
{

class AcquisitionError {
    RSTD_ENUM(AcquisitionError,
              (Crypto, (licrypto::Error source;)),
              (System, (String operation; SystemError source;)),
              (Tools, (String operation; lito::tools::ToolError source;)),
              (Io, (String operation; PathBuf path; rstd::io::error::Error source;)),
              (Message, (String message;)))
};

template<typename T>
using AcquisitionResult = Result<T, AcquisitionError>;

enum class AcquisitionEventKind
{
    Fetch,
    Extract,
};

struct AcquisitionEvent {
    AcquisitionEventKind  kind { AcquisitionEventKind::Fetch };
    ref<str>              label;
    ref<str>              source;
    ref<rstd::path::Path> destination;
    rstd::time::Duration  elapsed;
    bool                  completed { false };
};

struct AcquisitionEventSink {
    void* context {};
    void (*notify)(void*, const AcquisitionEvent&) noexcept {};
};

struct VerifiedArchiveRequest {
    String                           label;
    lito::parse::FetchUrl            url;
    licrypto::Sha256Digest           sha256;
    Option<u64>                      expected_size;
    Option<PathBuf>                  provided_source;
    lito::tools::HostToolRequirement download_requirement;
    lito::tools::HostToolRequirement extraction_requirement;
};

struct ContentArchiveRequest {
    String                           label;
    lito::parse::FetchUrl            url;
    licrypto::Sha512Digest           sha512;
    Option<u64>                      expected_size;
    Option<PathBuf>                  provided_source;
    lito::tools::HostToolRequirement download_requirement;
};

struct VerifiedFile {
    String  identity;
    PathBuf path;
    u64     size {};

    auto clone() const -> VerifiedFile {
        return VerifiedFile {
            .identity = identity.clone(),
            .path     = path.clone(),
            .size     = size,
        };
    }
};

enum class ArchiveExtractorKind
{
    BsdTar,
    Tar,
    CMakeTar,
};

struct ArchiveExtractor {
    ArchiveExtractorKind      kind { ArchiveExtractorKind::BsdTar };
    lito::tools::ResolvedTool tool;

    auto clone() const -> ArchiveExtractor {
        return ArchiveExtractor {
            .kind = kind,
            .tool = tool.clone(),
        };
    }

    auto provider_name() const noexcept -> ref<str> {
        if (kind == ArchiveExtractorKind::BsdTar) return "bsdtar"_str;
        if (kind == ArchiveExtractorKind::Tar) return "tar"_str;
        return "cmake -E tar"_str;
    }
};

struct ExtractedArchive {
    PathBuf root;
    String  identity;
};

auto acquire_content_archive(const ContentArchiveRequest&      request,
                             lito::tools::ToolResolver&        resolver,
                             const ResolvedProcessEnvironment& environment,
                             bool                              offline,
                             AcquisitionEventSink observer = {}) -> AcquisitionResult<VerifiedFile>;

auto materialize_content_tree(VerifiedFile                            file,
                              ref<str>                                expected_root,
                              const lito::tools::HostToolRequirement& requirement,
                              lito::tools::ToolResolver&              resolver,
                              const ResolvedProcessEnvironment&       environment,
                              AcquisitionEventSink                    observer = {})
    -> AcquisitionResult<ExtractedArchive>;

auto acquire_verified_files(Vec<VerifiedArchiveRequest>       requests,
                            usize                             jobs,
                            lito::tools::ToolResolver&        resolver,
                            const ResolvedProcessEnvironment& environment,
                            bool                              offline  = false,
                            AcquisitionEventSink              observer = {})
    -> AcquisitionResult<Vec<VerifiedFile>>;

auto select_archive_extractor(lito::tools::ToolResolver&              resolver,
                              const lito::tools::HostToolRequirement& requirement,
                              bool zip = false) -> AcquisitionResult<ArchiveExtractor>;

auto extract_verified_archive(VerifiedFile                      file,
                              ref<rstd::path::Path>             destination,
                              Option<ref<str>>                  expected_root,
                              const ArchiveExtractor&           extractor,
                              const ResolvedProcessEnvironment& environment,
                              AcquisitionEventSink              observer = {})
    -> AcquisitionResult<ExtractedArchive>;

} // namespace lito::tools::acquisition

export namespace rstd
{

template<>
struct Impl<convert::From<licrypto::Error>, lito::tools::acquisition::AcquisitionError> {
    static auto from(licrypto::Error error) -> lito::tools::acquisition::AcquisitionError {
        return lito::tools::acquisition::AcquisitionError::Crypto(rstd::move(error));
    }
};

template<>
struct Impl<convert::From<lito::system::SystemError>, lito::tools::acquisition::AcquisitionError> {
    static auto from(lito::system::SystemError error)
        -> lito::tools::acquisition::AcquisitionError {
        return lito::tools::acquisition::AcquisitionError::System("acquisition operation"_Str,
                                                                  rstd::move(error));
    }
};

template<>
struct Impl<fmt::Display, lito::tools::acquisition::AcquisitionError>
    : ImplBase<lito::tools::acquisition::AcquisitionError> {
    auto fmt(fmt::Formatter& formatter) const -> bool {
        const auto& error = this->self();
        if (error.is_Crypto()) return as<fmt::Display>(error.as_Crypto().source).fmt(formatter);
        if (error.is_System()) return formatter.write_str(error.as_System().operation.as_str());
        if (error.is_Tools()) return formatter.write_str(error.as_Tools().operation.as_str());
        if (error.is_Io()) {
            const auto& value = error.as_Io();
            return formatter.write_fmt(
                fmt::Arguments::make("cannot {} '{}'", value.operation, value.path.as_path()));
        }
        return formatter.write_str(error.as_Message().message.as_str());
    }
};

template<>
struct Impl<fmt::Debug, lito::tools::acquisition::AcquisitionError>
    : ImplBase<lito::tools::acquisition::AcquisitionError> {
    auto fmt(fmt::Formatter& formatter) const -> bool {
        return as<fmt::Display>(this->self()).fmt(formatter);
    }
};

template<>
struct Impl<error::Error, lito::tools::acquisition::AcquisitionError>
    : ImplBase<lito::tools::acquisition::AcquisitionError> {
    auto source() const noexcept -> Option<error::ErrorRef> {
        const auto& error = this->self();
        if (error.is_Crypto()) return Some(dyn<error::Error>::from_ref(error.as_Crypto().source));
        if (error.is_System()) {
            return Some(dyn<error::Error>::from_ref(error.as_System().source));
        }
        if (error.is_Tools()) {
            return Some(dyn<error::Error>::from_ref(error.as_Tools().source));
        }
        if (error.is_Io()) return Some(dyn<error::Error>::from_ref(error.as_Io().source));
        return None();
    }
};

} // namespace rstd
