#include <rstd/test/gtest.hpp>
#include <rstd/macro.hpp>

import rstd;
import licrypto;
import rstd.json;
import rstd.test;
import lito.core;
import lito.pack;
import lito.driver;
import lito.test.support;

using namespace rstd::prelude;
using namespace rstd::literals;
using PathBuf = rstd::path::PathBuf;

constexpr auto package_index_fixture =
    R"json({"schema":"lito.registry.package-index.v1","registry":"https://registry.example/","package":"sample","releases":[{"version":"1.2.3","checksum":"1111111111111111111111111111111111111111111111111111111111111111","dependencies":[{"alias":"helper","registry":"https://registry.example/","package":"helper","requirement":"^1.0.0","kind":"normal","pub":true,"usage":["compile","link"],"features":["fast"],"default_features":true}],"yanked":false,"published_at":"2026-08-20T12:34:56Z"}]})json"_str;

constexpr auto changed_package_index_fixture =
    R"json({"schema":"lito.registry.package-index.v1","registry":"https://registry.example/","package":"sample","releases":[{"version":"1.2.3","checksum":"2222222222222222222222222222222222222222222222222222222222222222","dependencies":[],"yanked":false,"published_at":"2026-08-20T12:34:56Z"}]})json"_str;

constexpr auto solver_sample_fixture =
    R"json({"schema":"lito.registry.package-index.v1","registry":"https://registry.example/","package":"sample","releases":[{"version":"2.0.0","checksum":"6666666666666666666666666666666666666666666666666666666666666666","dependencies":[],"yanked":true,"published_at":"2026-08-20T12:34:56Z"},{"version":"1.5.0","checksum":"3333333333333333333333333333333333333333333333333333333333333333","dependencies":[{"alias":"helper","registry":"https://registry.example/","package":"helper","requirement":"^2.0.0","kind":"normal","pub":true,"usage":["compile","link"],"features":[],"default_features":true}],"yanked":false,"published_at":"2026-08-20T12:34:56Z"},{"version":"1.2.3","checksum":"9999999999999999999999999999999999999999999999999999999999999999","dependencies":[{"alias":"helper","registry":"https://registry.example/","package":"helper","requirement":"^1.0.0","kind":"normal","pub":true,"usage":["compile","link"],"features":[],"default_features":true}],"yanked":false,"published_at":"2026-08-20T12:34:56Z"}]})json"_str;

constexpr auto solver_helper_fixture =
    R"json({"schema":"lito.registry.package-index.v1","registry":"https://registry.example/","package":"helper","releases":[{"version":"2.0.0","checksum":"cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc","dependencies":[],"yanked":false,"published_at":"2026-08-20T12:34:56Z"},{"version":"1.0.0","checksum":"ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff","dependencies":[],"yanked":false,"published_at":"2026-08-20T12:34:56Z"}]})json"_str;

auto registry_package(ref<str> name) -> lito::registry::RegistryPackageId {
    return lito::registry::RegistryPackageId {
        .registry = lito::registry::RegistryId::parse("https://registry.example/"_str).unwrap(),
        .name     = lito::registry::RegistryPackageName::parse(name).unwrap(),
    };
}

auto registry_package_from(ref<str> registry, ref<str> name) -> lito::registry::RegistryPackageId {
    return lito::registry::RegistryPackageId {
        .registry = lito::registry::RegistryId::parse(registry).unwrap(),
        .name     = lito::registry::RegistryPackageName::parse(name).unwrap(),
    };
}

auto registry_version(ref<str> value) -> lito::registry::SemanticVersion {
    return rstd::move(lito::registry::SemanticVersion::parse(value)).unwrap();
}

auto package_checksum(ref<str> value) -> lito::registry::PackageChecksum {
    return rstd::move(lito::registry::PackageChecksum::parse(value)).unwrap();
}

auto registry_pin(const lito::registry::RegistryPackageId& package,
                  const lito::registry::SemanticVersion&   version,
                  const lito::registry::PackageChecksum&   checksum)
    -> lito::registry::RegistryReleasePin {
    return lito::registry::RegistryReleasePin {
        .release =
            lito::registry::RegistryReleaseId {
                .package = package.clone(),
                .version = version.clone(),
            },
        .checksum = checksum.clone(),
    };
}

auto registry_fixed_endpoint(ref<str> value) -> lito::registry::RegistryFixedEndpoint {
    return lito::registry::RegistryFixedEndpoint::parse(value).unwrap();
}

auto registry_index_endpoint(ref<str> value) -> lito::registry::RegistryIndexEndpointTemplate {
    return lito::registry::RegistryIndexEndpointTemplate::parse(value).unwrap();
}

auto registry_download_endpoint(ref<str> value)
    -> lito::registry::RegistryDownloadEndpointTemplate {
    return lito::registry::RegistryDownloadEndpointTemplate::parse(value).unwrap();
}

auto registry_test_config() -> lito::config::NamedRegistryConfig {
    return lito::config::NamedRegistryConfig {
        .name     = "fixture"_Str,
        .identity = lito::registry::RegistryId::parse("https://registry.example/"_str).unwrap(),
        .endpoints =
            lito::registry::RegistryDataEndpoints {
                .index =
                    registry_index_endpoint("https://registry.example/v1/index/{package}.json"_str),
                .download = registry_download_endpoint(
                    "https://registry.example/packages/{package}/{package}-{version}.tar.zst"_str),
            },
        .api   = registry_fixed_endpoint("https://registry.example/"_str),
        .token = {},
    };
}

struct SolverFixtureProvider {
    usize loads {};

    static auto load(void*                                    context,
                     const lito::registry::RegistryPackageId& package,
                     Option<ref<lito::registry::SemanticVersion>>) noexcept
        -> lito::registry::RegistryIndexLoadResult {
        auto& self = *static_cast<SolverFixtureProvider*>(context);
        ++self.loads;
        auto fixture = package.name.as_str() == "sample"_str   ? solver_sample_fixture
                       : package.name.as_str() == "helper"_str ? solver_helper_fixture
                                                               : ""_str;
        if (fixture.is_empty()) {
            return Err(lito::registry::RegistryIndexError {
                .kind    = lito::registry::RegistryIndexErrorKind::NotFound,
                .package = package.clone(),
                .message = "fixture is missing"_Str,
            });
        }
        auto parsed = lito::registry::parse_package_index(fixture.as_bytes(), package);
        if (parsed.is_err()) {
            return Err(lito::registry::RegistryIndexError {
                .kind    = lito::registry::RegistryIndexErrorKind::Schema,
                .package = package.clone(),
                .message = rstd::format("{}", rstd::move(parsed).unwrap_err()),
            });
        }
        return Ok(rstd::move(parsed).unwrap());
    }

    auto provider() noexcept -> lito::registry::RegistryIndexProvider {
        return lito::registry::RegistryIndexProvider {
            .context = this,
            .load    = load,
        };
    }
};

struct IndexHttpFixture {
    String body;
    String last_url;
    usize  calls {};
    bool   not_modified {};
    bool   saw_condition {};

    static auto get(void* context, const lito::registry::RegistryHttpRequest& request) noexcept
        -> lito::registry::RegistryHttpResult {
        auto& self = *static_cast<IndexHttpFixture*>(context);
        ++self.calls;
        self.saw_condition = request.if_none_match.is_some();
        self.last_url      = request.url.clone();
        auto not_modified  = self.not_modified && self.saw_condition;
        return Ok(lito::registry::RegistryHttpResponse {
            .status = not_modified ? u16(304) : u16(200),
            .body   = not_modified ? String::make() : self.body.clone(),
            .etag   = Some("\"fixture-etag\""_Str),
        });
    }

    auto transport() -> lito::registry::RegistryHttpTransport {
        return lito::registry::RegistryHttpTransport {
            .context = this,
            .get     = get,
        };
    }
};

struct BlobTransportFixture {
    String bytes;
    String last_url;
    usize  calls {};

    static auto download(void*                                              context,
                         const lito::registry::RegistryBlobDownloadRequest& request) noexcept
        -> lito::registry::RegistryArtifactResult<empty> {
        auto& self = *static_cast<BlobTransportFixture*>(context);
        ++self.calls;
        self.last_url = request.url.clone();
        auto written =
            rstd::fs::write(request.destination.as_path(), self.bytes.as_str().as_bytes());
        if (written.is_err()) {
            return Err(lito::registry::RegistryArtifactError {
                .kind    = lito::registry::RegistryArtifactErrorKind::Io,
                .package = request.package.clone(),
                .message = "fixture write failed"_Str,
            });
        }
        return Ok(empty {});
    }

    auto transport() -> lito::registry::RegistryBlobTransport {
        return lito::registry::RegistryBlobTransport {
            .context  = this,
            .download = download,
        };
    }
};

struct CopyBlobTransportFixture {
    PathBuf source;
    usize   calls {};

    static auto download(void*                                              context,
                         const lito::registry::RegistryBlobDownloadRequest& request) noexcept
        -> lito::registry::RegistryArtifactResult<empty> {
        auto& self = *static_cast<CopyBlobTransportFixture*>(context);
        ++self.calls;
        auto copied = rstd::fs::copy(self.source.as_path(), request.destination.as_path());
        if (copied.is_err()) {
            return Err(lito::registry::RegistryArtifactError {
                .kind    = lito::registry::RegistryArtifactErrorKind::Io,
                .package = request.package.clone(),
                .message = "fixture copy failed"_Str,
            });
        }
        return Ok(empty {});
    }

    auto transport() -> lito::registry::RegistryBlobTransport {
        return lito::registry::RegistryBlobTransport {
            .context  = this,
            .download = download,
        };
    }
};

struct PublishTransportFixture {
    Vec<lito::registry::RegistryPublishHttpResponse> responses;
    Vec<String>                                      methods;
    Vec<String>                                      urls;
    bool                                             api_authorized { true };
    bool                                             upload_uses_archive {};

    static auto execute(void*                                             context,
                        const lito::registry::RegistryPackageId&          package,
                        const lito::registry::RegistryPublishHttpRequest& request) noexcept
        -> lito::registry::RegistryPublishResult<lito::registry::RegistryPublishHttpResponse> {
        auto& self = *static_cast<PublishTransportFixture*>(context);
        self.methods.push(request.method.clone());
        self.urls.push(request.url.clone());
        auto authorized = false;
        for (const auto& header : request.headers) {
            if (header.name.as_str() == "Authorization"_str &&
                header.value.as_str() == "Bearer fixture-token"_str) {
                authorized = true;
            }
        }
        if (request.upload.is_some())
            self.upload_uses_archive = true;
        else if (! authorized)
            self.api_authorized = false;
        auto index = self.methods.len() - usize(1);
        if (index >= self.responses.len()) {
            return Err(lito::registry::RegistryPublishError {
                .kind    = lito::registry::RegistryPublishErrorKind::Network,
                .package = package.clone(),
                .message = "fixture response is missing"_Str,
            });
        }
        return Ok(lito::registry::RegistryPublishHttpResponse {
            .status = self.responses[index].status,
            .body   = self.responses[index].body.clone(),
        });
    }

    auto transport() -> lito::registry::RegistryPublishHttpTransport {
        return lito::registry::RegistryPublishHttpTransport {
            .context = this,
            .execute = execute,
        };
    }
};

auto publish_session_json(ref<str> state,
                          bool     prepare,
                          bool     upload,
                          bool     commit,
                          ref<str> package = "sample"_str,
                          ref<str> failure = ""_str) -> String {
    constexpr auto checksum =
        "1111111111111111111111111111111111111111111111111111111111111111"_str;
    auto prefix =
        prepare
            ? R"json({"schema":"lito.registry.prepare-publish-session.v1","outcome":"created",)json"_str
            : "{"_str;
    auto suffix = String::make();
    if (commit) {
        suffix.push_str(
            R"json(,"commit":{"sequence":"4","package_revision":"2","checksum":"1111111111111111111111111111111111111111111111111111111111111111"})json"_str);
    }
    if (upload) {
        suffix.push_str(
            R"json(,"upload":{"method":"PUT","url":"https://uploads.example/staging/session-1","headers":{"content-type":"application/zstd"},"expires_at":"2026-08-23T12:00:00Z"})json"_str);
    }
    if (! failure.is_empty()) {
        suffix.push_str(rstd::format(R"json(,"failure":"{}")json", failure).as_str());
    }
    return rstd::format(
        R"json({}"id":"session-1","state":"{}","registry":"https://registry.example/","package":"{}","version":"1.2.3","archive":{{"checksum":"{}","size":"42","format":"lito.package.tar-zstd.v1"}}{}}})json",
        prefix,
        state,
        package,
        checksum,
        suffix);
}

auto publish_request(ref<rstd::path::Path> archive, const lito::config::RegistryBearerToken& token)
    -> lito::registry::RegistryPublishRequest {
    return lito::registry::RegistryPublishRequest {
        .api     = registry_fixed_endpoint("https://registry.example/api/"_str),
        .token   = rstd::addressof(token),
        .package = registry_package("sample"_str),
        .version = registry_version("1.2.3"_str),
        .artifact =
            lito::registry::RegistryPackageArchive {
                .checksum = package_checksum(
                    "1111111111111111111111111111111111111111111111111111111111111111"_str),
                .size   = lito::registry::RegistryBlobSize(u64(42)),
                .format = lito::registry::RegistryArchiveFormat::parse(
                              lito::registry::RegistryArchiveFormat::TAR_ZSTD_V1)
                              .unwrap(),
            },
        .archive = PathBuf::from(archive),
    };
}

TEST(RegistryIdentity, AcceptsOnlyCanonicalCoordinates) {
    static_assert(rstd::Impled<lito::registry::RegistryId, Eq, Ord>);
    static_assert(rstd::Impled<lito::registry::RegistryPackageName, Eq, Ord>);
    static_assert(rstd::Impled<Option<lito::registry::RegistryReleasePin>, Eq>);
    static_assert(rstd::Impled<Vec<lito::registry::RegistryDependencyProjection>, Eq>);
    auto registry = lito::registry::RegistryId::parse("https://registry.litocpp.org/"_str);
    ASSERT_TRUE(registry.is_ok());
    EXPECT_EQ(registry->as_str(), "https://registry.litocpp.org/"_str);
    EXPECT_TRUE(lito::registry::RegistryId::parse("http://registry.litocpp.org/"_str).is_err());
    EXPECT_TRUE(lito::registry::RegistryId::parse("https://Registry.litocpp.org/"_str).is_err());
    EXPECT_TRUE(lito::registry::RegistryId::parse("https://registry.litocpp.org/v1"_str).is_err());

    auto name = lito::registry::RegistryPackageName::parse("lito_core-2"_str);
    ASSERT_TRUE(name.is_ok());
    EXPECT_EQ(name->collision_key().as_str(), "lito-core-2"_str);
    auto other = lito::registry::RegistryPackageName::parse("lito-core-2"_str).unwrap();
    EXPECT_FALSE(rstd::cmp::eq(*name, other));
    EXPECT_TRUE(rstd::cmp::compare(*name, other) > 0);
    EXPECT_TRUE(lito::registry::RegistryPackageName::parse("Lito"_str).is_err());
    EXPECT_TRUE(lito::registry::RegistryPackageName::parse("-lito"_str).is_err());
    EXPECT_TRUE(lito::registry::RegistryPackageName::parse("lito/codec"_str).is_err());
}

TEST(RegistryCacheLayout, UsesStableFlatReleasePaths) {
    auto root    = PathBuf::from("cache"_str);
    auto package = registry_package("sample"_str);
    auto version = registry_version("1.2.3-rc.1"_str);
    auto checksum =
        package_checksum("1111111111111111222222222222222233333333333333334444444444444444"_str);
    auto pin    = registry_pin(package, version, checksum);
    auto layout = lito::registry::RegistryCacheLayout(root.clone());

    EXPECT_EQ(lito::registry::registry_key(package.registry).unwrap().as_str(),
              "d318d75386e2bf8d0394a1d3126aabbc96d550ef8d4049c90cadb92b2f32b625"_str);
    EXPECT_EQ(lito::registry::registry_archive_filename(pin).as_str(),
              "sample-1.2.3-rc.1-1111111111111111.tar.zst"_str);
    EXPECT_EQ(
        layout.index(package).unwrap().as_path(),
        root.join(PathBuf::from("registry/index/"
                                "d318d75386e2bf8d0394a1d3126aabbc96d550ef8d4049c90cadb92b2f32b625/"
                                "sample.json"_str)
                      .as_path())
            .as_path());
    EXPECT_EQ(
        layout.index_lock(package).unwrap().as_path(),
        root.join(PathBuf::from("registry/index/"
                                "d318d75386e2bf8d0394a1d3126aabbc96d550ef8d4049c90cadb92b2f32b625/"
                                "sample.lock"_str)
                      .as_path())
            .as_path());
    EXPECT_EQ(layout.archive(pin).as_path(),
              root.join(PathBuf::from("registry/source/"
                                      "sample-1.2.3-rc.1-1111111111111111.tar.zst"_str)
                            .as_path())
                  .as_path());
    EXPECT_EQ(
        layout.tree(pin).as_path(),
        root.join(PathBuf::from("registry/tree/sample-1.2.3-rc.1-1111111111111111"_str).as_path())
            .as_path());
    EXPECT_EQ(
        layout.tree_marker(pin).as_path(),
        root.join(
                PathBuf::from("registry/tree/sample-1.2.3-rc.1-1111111111111111.ok"_str).as_path())
            .as_path());
    EXPECT_EQ(layout.release_lock(pin).as_path(),
              root.join(PathBuf::from("registry/lock/sample-1.2.3-rc.1-1111111111111111.lock"_str)
                            .as_path())
                  .as_path());

    auto mirror     = registry_package_from("https://mirror.example/"_str, "sample"_str);
    auto mirror_pin = registry_pin(mirror, version, checksum);
    EXPECT_FALSE(pin.release == mirror_pin.release);
    EXPECT_EQ(layout.archive(pin).as_path(), layout.archive(mirror_pin).as_path());
    EXPECT_EQ(layout.tree(pin).as_path(), layout.tree(mirror_pin).as_path());
    EXPECT_NE(lito::source::registry_source_identity(pin),
              lito::source::registry_source_identity(mirror_pin));
    EXPECT_NE(lito::source::fetch_identity_text(
                  lito::source::registry_package_fetch_identity(pin.clone())),
              lito::source::fetch_identity_text(
                  lito::source::registry_package_fetch_identity(mirror_pin.clone())));

    auto other_checksum = registry_pin(
        package,
        version,
        package_checksum("1111111111111111555555555555555566666666666666667777777777777777"_str));
    EXPECT_NE(lito::source::registry_source_identity(pin),
              lito::source::registry_source_identity(other_checksum));
}

TEST(RegistryCacheLayout, TruncatesOnlyLongVersionSpelling) {
    auto version = registry_version(
        "1.2.3-aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
        "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
        "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"_str);
    auto pin = registry_pin(
        registry_package("sample"_str),
        version,
        package_checksum("1111111111111111222222222222222233333333333333334444444444444444"_str));
    auto filename = lito::registry::registry_archive_filename(pin);
    EXPECT_TRUE(filename.len() <= lito::registry::REGISTRY_CACHE_COMPONENT_MAX_BYTES);
    EXPECT_TRUE(filename.as_str().starts_with("sample-1.2.3-"_str));
    EXPECT_TRUE(filename.as_str().ends_with("-1111111111111111.tar.zst"_str));
}

TEST(RegistryConfig, AllowsHttpOnlyForLoopbackApiEndpoints) {
    EXPECT_TRUE(
        lito::registry::RegistryFixedEndpoint::parse("https://registry.example/"_str).is_ok());
    EXPECT_TRUE(lito::registry::RegistryFixedEndpoint::parse("http://localhost:8080/"_str).is_ok());
    EXPECT_TRUE(lito::registry::RegistryFixedEndpoint::parse("http://127.0.0.1:8080/"_str).is_ok());
    EXPECT_TRUE(lito::registry::RegistryFixedEndpoint::parse("http://[::1]:8080/"_str).is_ok());
    EXPECT_TRUE(
        lito::registry::RegistryFixedEndpoint::parse("http://registry.example/"_str).is_err());
    EXPECT_TRUE(
        lito::registry::RegistryFixedEndpoint::parse("http://localhost.invalid/"_str).is_err());
}

TEST(RegistryConfig, DownloadEndpointRequiresPackageAndVersion) {
    auto endpoint = lito::registry::RegistryDownloadEndpointTemplate::parse(
        "https://registry.example/packages/{package}/{package}-{version}.tar.zst"_str);
    ASSERT_TRUE(endpoint.is_ok());
    auto package = lito::registry::RegistryPackageName::parse("sample"_str).unwrap();
    auto version = registry_version("1.2.3-rc.1"_str);
    EXPECT_EQ(endpoint->render(package, version).as_str(),
              "https://registry.example/packages/sample/sample-1.2.3-rc.1.tar.zst"_str);
    EXPECT_TRUE(lito::registry::RegistryDownloadEndpointTemplate::parse(
                    "https://registry.example/packages/{package}.tar.zst"_str)
                    .is_err());
    EXPECT_TRUE(lito::registry::RegistryDownloadEndpointTemplate::parse(
                    "https://registry.example/packages/{package}/{version}/{checksum}.tar.zst"_str)
                    .is_err());
}

TEST(RegistryPackageSpec, SeparatesVersionRequirementsFromCliOnlyTags) {
    auto implicit = lito::registry::RegistryPackageSpec::parse("sample"_str);
    ASSERT_TRUE(implicit.is_ok());
    ASSERT_TRUE(implicit->selector.is_Requirement());

    auto requirement = lito::registry::RegistryPackageSpec::parse("sample@0.4"_str);
    ASSERT_TRUE(requirement.is_ok());
    EXPECT_TRUE(
        requirement->selector.as_Requirement().requirement.matches(registry_version("0.4.7"_str)));

    auto tag = lito::registry::RegistryPackageSpec::parse("sample@latest"_str);
    ASSERT_TRUE(tag.is_ok());
    ASSERT_TRUE(tag->selector.is_NamedTag());
    EXPECT_EQ(tag->selector.as_NamedTag().tag.as_str(), "latest"_str);
}

TEST(RegistryChecksum, AcceptsOnlyRawLowercaseSha256) {
    constexpr auto value = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"_str;
    auto           checksum = lito::registry::PackageChecksum::parse(value);
    ASSERT_TRUE(checksum.is_ok());
    EXPECT_EQ(checksum->text().as_str(), value);
    EXPECT_TRUE(lito::registry::PackageChecksum::parse(
                    "sha256:0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"_str)
                    .is_err());
    EXPECT_TRUE(lito::registry::PackageChecksum::parse(
                    "0123456789ABCDEF0123456789abcdef0123456789abcdef0123456789abcdef"_str)
                    .is_err());
}

TEST(RegistryPublish, UploadsAndReturnsWhenSubmissionQueuesCheck) {
    auto fixture = PublishTransportFixture {};
    fixture.responses.push(lito::registry::RegistryPublishHttpResponse {
        .status = u16(201),
        .body   = publish_session_json("prepared"_str, true, true, false),
    });
    fixture.responses.push(lito::registry::RegistryPublishHttpResponse { .status = u16(200) });
    fixture.responses.push(lito::registry::RegistryPublishHttpResponse {
        .status = u16(200),
        .body   = publish_session_json("uploaded"_str, false, false, false),
    });
    auto token   = lito::config::RegistryBearerToken("fixture-token"_Str);
    auto request = publish_request(PathBuf::from("fixture.tar.zst"_str).as_path(), token);
    auto result  = lito::registry::RegistryPublishClient(fixture.transport()).publish(request);
    ASSERT_TRUE(result.is_ok());
    EXPECT_EQ(result->state, lito::registry::RegistryPublishState::Uploaded);
    EXPECT_EQ(lito::registry::registry_publish_state_name(result->state), "uploaded"_str);
    ASSERT_TRUE(result->checksum.is_none());
    ASSERT_EQ(fixture.methods.len(), usize(3));
    EXPECT_EQ(fixture.methods[usize {}].as_str(), "POST"_str);
    EXPECT_EQ(fixture.methods[usize(1)].as_str(), "PUT"_str);
    EXPECT_EQ(fixture.urls[usize {}].as_str(),
              "https://registry.example/api/v1/publish/sessions"_str);
    EXPECT_EQ(fixture.urls[usize(2)].as_str(),
              "https://registry.example/api/v1/publish/sessions/session-1/submit"_str);
    EXPECT_TRUE(fixture.api_authorized);
    EXPECT_TRUE(fixture.upload_uses_archive);
}

TEST(RegistryPublish, RejectsResponseContextMismatchBeforeUpload) {
    auto fixture = PublishTransportFixture {};
    fixture.responses.push(lito::registry::RegistryPublishHttpResponse {
        .status = u16(201),
        .body   = publish_session_json("prepared"_str, true, true, false, "other"_str),
    });
    auto token   = lito::config::RegistryBearerToken("fixture-token"_Str);
    auto request = publish_request(PathBuf::from("fixture.tar.zst"_str).as_path(), token);
    auto result  = lito::registry::RegistryPublishClient(fixture.transport()).publish(request);
    ASSERT_TRUE(result.is_err());
    EXPECT_EQ(result.unwrap_err().kind, lito::registry::RegistryPublishErrorKind::Protocol);
    EXPECT_FALSE(fixture.upload_uses_archive);
}

TEST(RegistryPublish, ReportsTerminalCheckInfrastructureFailure) {
    auto fixture = PublishTransportFixture {};
    fixture.responses.push(lito::registry::RegistryPublishHttpResponse {
        .status = u16(201),
        .body   = publish_session_json(
            "check_failed"_str, true, false, false, "sample"_str, "runner unavailable"_str),
    });
    auto token   = lito::config::RegistryBearerToken("fixture-token"_Str);
    auto request = publish_request(PathBuf::from("fixture.tar.zst"_str).as_path(), token);
    auto result  = lito::registry::RegistryPublishClient(fixture.transport()).publish(request);
    ASSERT_TRUE(result.is_err());
    auto error = rstd::move(result).unwrap_err();
    EXPECT_EQ(error.kind, lito::registry::RegistryPublishErrorKind::Infrastructure);
    EXPECT_TRUE(error.message.as_str().contains("runner unavailable"_str));
    EXPECT_FALSE(fixture.upload_uses_archive);
}

TEST(RegistryVersion, ParsesOrdersAndMatchesRequirements) {
    static_assert(rstd::Impled<lito::registry::SemanticVersion, Eq, Ord>);
    auto stable = lito::registry::SemanticVersion::parse("1.2.3"_str);
    ASSERT_TRUE(stable.is_ok());
    EXPECT_TRUE(lito::registry::SemanticVersion::parse("v1.2.3"_str).is_err());
    EXPECT_TRUE(lito::registry::SemanticVersion::parse("1.2"_str).is_err());
    EXPECT_TRUE(registry_version("1.0.0-alpha"_str) < registry_version("1.0.0"_str));
    auto earlier = registry_version("1.2.3-rc.2"_str);
    auto later   = registry_version("1.2.3-rc.10"_str);
    EXPECT_TRUE(rstd::cmp::compare(earlier, later) < 0);
    EXPECT_TRUE(rstd::cmp::compare(later, *stable) < 0);
    EXPECT_TRUE(rstd::cmp::eq(later, later.clone()));

    auto requirement = lito::registry::VersionRequirement::parse(">=1.2, <2"_str);
    ASSERT_TRUE(requirement.is_ok());
    EXPECT_TRUE(requirement->matches(registry_version("1.9.0"_str)));
    EXPECT_FALSE(requirement->matches(registry_version("2.0.0"_str)));
}

TEST(RegistryMetadata, ParsesTrustedRawIndexAndChecksRequestContext) {
    auto expected = registry_package("sample"_str);
    auto index    = lito::registry::parse_package_index(package_index_fixture.as_bytes(), expected);
    ASSERT_TRUE(index.is_ok());
    ASSERT_EQ(index->releases().len(), usize(1));
    const auto& release = index->releases()[usize {}];
    EXPECT_EQ(release.version.text().as_str(), "1.2.3"_str);
    EXPECT_EQ(release.checksum.text().as_str(),
              "1111111111111111111111111111111111111111111111111111111111111111"_str);
    ASSERT_EQ(release.dependencies.len(), usize(1));
    EXPECT_EQ(release.dependencies[usize {}].alias.as_str(), "helper"_str);
    EXPECT_TRUE(release.dependencies[usize {}].consumption.is_public);
    EXPECT_TRUE(release.dependencies[usize {}].consumption.usage.uses_compile());
    EXPECT_TRUE(release.dependencies[usize {}].consumption.usage.uses_link());

    constexpr auto legacy_visibility =
        R"json({"schema":"lito.registry.package-index.v1","registry":"https://registry.example/","package":"sample","releases":[{"version":"1.2.3","checksum":"1111111111111111111111111111111111111111111111111111111111111111","dependencies":[{"alias":"helper","registry":"https://registry.example/","package":"helper","requirement":"^1.0.0","kind":"normal","visibility":"link","features":[],"default_features":true}],"yanked":false,"published_at":"2026-08-20T12:34:56Z"}]})json"_str;
    EXPECT_TRUE(
        lito::registry::parse_package_index(legacy_visibility.as_bytes(), expected).is_err());

    constexpr auto public_development =
        R"json({"schema":"lito.registry.package-index.v1","registry":"https://registry.example/","package":"sample","releases":[{"version":"1.2.3","checksum":"1111111111111111111111111111111111111111111111111111111111111111","dependencies":[{"alias":"helper","registry":"https://registry.example/","package":"helper","requirement":"^1.0.0","kind":"development","pub":true,"usage":["compile","link"],"features":[],"default_features":true}],"yanked":false,"published_at":"2026-08-20T12:34:56Z"}]})json"_str;
    EXPECT_TRUE(
        lito::registry::parse_package_index(public_development.as_bytes(), expected).is_err());

    constexpr auto version_two =
        R"json({"schema":"lito.registry.package-index.v2","registry":"https://registry.example/","package":"sample","releases":[]})json"_str;
    EXPECT_TRUE(lito::registry::parse_package_index(version_two.as_bytes(), expected).is_err());

    EXPECT_TRUE(lito::registry::parse_package_index(package_index_fixture.as_bytes(),
                                                    registry_package("other"_str))
                    .is_err());
    EXPECT_TRUE(lito::registry::parse_package_index(
                    R"json({"signed":{},"signatures":[]})json"_str.as_bytes(), expected)
                    .is_err());
}

TEST(RegistryMetadata, ToolUsageAllowsLibraryFacetsButRejectsRuntimeAndPublicToolOnly) {
    struct Case {
        ref<str> usage;
        bool     public_edge;
        bool     valid;
    };
    const Case cases[] = {
        { "[\"tool\"]"_str, false, true },
        { "[\"tool\"]"_str, true, false },
        { "[\"tool\",\"compile\"]"_str, false, true },
        { "[\"tool\",\"link\"]"_str, true, true },
        { "[\"compile\",\"link\",\"tool\"]"_str, true, true },
        { "[\"tool\",\"runtime\"]"_str, false, false },
    };
    for (const auto& item : cases) {
        auto input = rstd::format(
            R"json({{"schema":"lito.registry.package-index.v1","registry":"https://registry.example/","package":"sample","releases":[{{"version":"1.2.3","checksum":"1111111111111111111111111111111111111111111111111111111111111111","dependencies":[{{"alias":"generator","registry":"https://registry.example/","package":"generator","requirement":"^1.0.0","kind":"normal","pub":{},"usage":{},"features":[],"default_features":true}}],"yanked":false,"published_at":"2026-10-13T00:00:00Z"}}]}})json",
            item.public_edge ? "true"_str : "false"_str,
            item.usage);
        auto parsed = lito::registry::parse_package_index(input.as_str().as_bytes(),
                                                          registry_package("sample"_str));
        EXPECT_EQ(parsed.is_ok(), item.valid);
        if (item.valid) {
            ASSERT_TRUE(parsed.is_ok());
            EXPECT_TRUE(
                parsed->releases()[usize {}].dependencies[usize {}].consumption.usage.uses_tool());
        }
    }
}

TEST(RegistryArchive, ToolUsageSurvivesInspectionProtocol) {
    auto tree = lito::source::SourceTree::make();
    ASSERT_TRUE(tree.add_text("lito.toml"_str, R"toml([package]
name = "sample"
version = "1.0.0"
standard = "c++23"
[lib]
name = "sample"
module = "sample"
archive = "sample"
[dependencies.generator]
version = "1.0.0"
usage = "tool"
[dependencies.resources]
version = "1.0.0"
usage = ["compile", "link", "tool"]
pub = true
)toml"_str)
                    .is_ok());
    ASSERT_TRUE(tree.add_text("src/lib.cppm"_str, "export module sample;\n"_str).is_ok());
    auto temporary = rstd::test::TempDir::make();
    ASSERT_TRUE(temporary.is_ok());
    auto owner   = rstd::move(temporary).unwrap();
    auto archive = lito::registry::PackageArchiveBuilder::build(
        tree,
        registry_package("sample"_str),
        registry_version("1.0.0"_str),
        PathBuf::from(owner.path()).join(PathBuf::from("tool.tar.zst"_str).as_path()));
    ASSERT_TRUE(archive.is_ok());
    auto protocol = lito::registry::serialize_verified_publish_candidate(*archive);
    auto parsed   = lito::registry::parse_verified_publish_candidate(protocol.as_str().as_bytes());
    ASSERT_TRUE(parsed.is_ok());
    ASSERT_EQ(parsed->dependencies.len(), usize(2));
    EXPECT_TRUE(parsed->dependencies[usize {}].consumption.usage.uses_tool());
    EXPECT_FALSE(parsed->dependencies[usize {}].consumption.is_public);
    const auto& combined = parsed->dependencies[usize(1)].consumption;
    EXPECT_TRUE(combined.usage.uses_tool());
    EXPECT_TRUE(combined.usage.uses_compile());
    EXPECT_TRUE(combined.usage.uses_link());
    EXPECT_TRUE(combined.is_public);
}

TEST(RegistrySolver, BacktracksAndUnifiesEachPackageToOneVersion) {
    auto fixture = SolverFixtureProvider {};
    auto roots   = Vec<lito::registry::RegistrySolverRequirement>::make();
    roots.push(lito::registry::RegistrySolverRequirement {
        .package     = registry_package("sample"_str),
        .requirement = lito::registry::VersionRequirement::parse(">=1, <2"_str).unwrap(),
        .source      = "workspace dependency 'sample'"_Str,
    });
    roots.push(lito::registry::RegistrySolverRequirement {
        .package     = registry_package("helper"_str),
        .requirement = lito::registry::VersionRequirement::parse("=1.0.0"_str).unwrap(),
        .source      = "workspace dependency 'helper'"_Str,
    });
    auto solved = lito::registry::RegistryVersionSolver::solve(
        lito::registry::RegistrySolverInput { .roots = rstd::move(roots) }, fixture.provider());
    ASSERT_TRUE(solved.is_ok());
    ASSERT_EQ(solved->packages.len(), usize(2));
    EXPECT_EQ(fixture.loads, usize(2));
    EXPECT_EQ(solved->packages[usize {}].release.version.text().as_str(), "1.0.0"_str);
    EXPECT_EQ(solved->packages[usize(1)].release.version.text().as_str(), "1.2.3"_str);
}

TEST(RegistrySolver, RejectsTheSameNameFromDifferentRegistries) {
    auto fixture = SolverFixtureProvider {};
    auto roots   = Vec<lito::registry::RegistrySolverRequirement>::make();
    roots.push(lito::registry::RegistrySolverRequirement {
        .package     = registry_package_from("https://registry.example/"_str, "sample"_str),
        .requirement = lito::registry::VersionRequirement::parse("^1"_str).unwrap(),
        .source      = "workspace dependency 'sample'"_Str,
    });
    roots.push(lito::registry::RegistrySolverRequirement {
        .package     = registry_package_from("https://mirror.example/"_str, "sample"_str),
        .requirement = lito::registry::VersionRequirement::parse("^1"_str).unwrap(),
        .source      = "package dependency 'sample'"_Str,
    });
    auto solved = lito::registry::RegistryVersionSolver::solve(
        lito::registry::RegistrySolverInput { .roots = rstd::move(roots) }, fixture.provider());
    ASSERT_TRUE(solved.is_err());
    EXPECT_TRUE(solved.unwrap_err().is_SourceConflict());
    EXPECT_EQ(fixture.loads, usize {});
}

TEST(RegistrySolver, PreservesAnExactlyLockedYankedVersion) {
    auto fixture = SolverFixtureProvider {};
    auto roots   = Vec<lito::registry::RegistrySolverRequirement>::make();
    roots.push(lito::registry::RegistrySolverRequirement {
        .package     = registry_package("sample"_str),
        .requirement = lito::registry::VersionRequirement::parse(">=2.0.0"_str).unwrap(),
        .source      = "workspace dependency 'sample'"_Str,
    });
    auto locked = Vec<lito::registry::RegistryLockedConstraint>::make();
    locked.push(lito::registry::RegistryLockedConstraint {
        .package  = registry_package("sample"_str),
        .version  = registry_version("2.0.0"_str),
        .checksum = package_checksum(
            "6666666666666666666666666666666666666666666666666666666666666666"_str),
    });
    auto solved = lito::registry::RegistryVersionSolver::solve(
        lito::registry::RegistrySolverInput {
            .roots  = rstd::move(roots),
            .locked = rstd::move(locked),
        },
        fixture.provider());
    ASSERT_TRUE(solved.is_ok());
    EXPECT_EQ(solved->packages[usize {}].release.version.text().as_str(), "2.0.0"_str);
}

TEST(RegistrySolver, RejectsChecksumChangeForLockedVersion) {
    auto fixture = SolverFixtureProvider {};
    auto roots   = Vec<lito::registry::RegistrySolverRequirement>::make();
    roots.push(lito::registry::RegistrySolverRequirement {
        .package     = registry_package("sample"_str),
        .requirement = lito::registry::VersionRequirement::parse("=2.0.0"_str).unwrap(),
        .source      = "workspace dependency 'sample'"_Str,
    });
    auto locked = Vec<lito::registry::RegistryLockedConstraint>::make();
    locked.push(lito::registry::RegistryLockedConstraint {
        .package  = registry_package("sample"_str),
        .version  = registry_version("2.0.0"_str),
        .checksum = package_checksum(
            "5555555555555555555555555555555555555555555555555555555555555555"_str),
    });
    auto solved = lito::registry::RegistryVersionSolver::solve(
        lito::registry::RegistrySolverInput {
            .roots  = rstd::move(roots),
            .locked = rstd::move(locked),
        },
        fixture.provider());
    ASSERT_TRUE(solved.is_err());
    auto error = rstd::move(solved).unwrap_err();
    ASSERT_TRUE(error.is_Provider());
    EXPECT_EQ(error.as_Provider().error.kind, lito::registry::RegistryIndexErrorKind::Integrity);
}

TEST(RegistrySolver, MissingLockedVersionDoesNotFallBackToCompatibleRelease) {
    auto fixture = SolverFixtureProvider {};
    auto roots   = Vec<lito::registry::RegistrySolverRequirement>::make();
    roots.push({ .package     = registry_package("sample"_str),
                 .requirement = lito::registry::VersionRequirement::parse("^1"_str).unwrap(),
                 .source      = "root"_Str });
    auto locked = Vec<lito::registry::RegistryLockedConstraint>::make();
    locked.push({ .package  = registry_package("sample"_str),
                  .version  = registry_version("1.8.0"_str),
                  .checksum = package_checksum(
                      "1111111111111111111111111111111111111111111111111111111111111111"_str) });
    auto solved = lito::registry::RegistryVersionSolver::solve(
        { .roots = rstd::move(roots), .locked = rstd::move(locked) }, fixture.provider());
    ASSERT_TRUE(solved.is_err());
    auto error = rstd::move(solved).unwrap_err();
    ASSERT_TRUE(error.is_Provider());
    EXPECT_EQ(error.as_Provider().error.kind,
              lito::registry::RegistryIndexErrorKind::LockedVersionMissing);
}

TEST(RegistrySolver, NewTransitiveConstraintCanInvalidateEarlierLock) {
    auto fixture = SolverFixtureProvider {};
    auto roots   = Vec<lito::registry::RegistrySolverRequirement>::make();
    roots.push({ .package     = registry_package("helper"_str),
                 .requirement = lito::registry::VersionRequirement::parse(">=1"_str).unwrap(),
                 .source      = "root helper"_Str });
    roots.push({ .package     = registry_package("sample"_str),
                 .requirement = lito::registry::VersionRequirement::parse("=1.5.0"_str).unwrap(),
                 .source      = "changed root sample"_Str });
    auto locked = Vec<lito::registry::RegistryLockedConstraint>::make();
    locked.push({ .package  = registry_package("helper"_str),
                  .version  = registry_version("1.0.0"_str),
                  .checksum = package_checksum(
                      "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"_str) });
    auto solved = lito::registry::RegistryVersionSolver::solve(
        { .roots = rstd::move(roots), .locked = rstd::move(locked) }, fixture.provider());
    ASSERT_TRUE(solved.is_ok());
    EXPECT_EQ(solved->packages[usize {}].release.version.text().as_str(), "2.0.0"_str);
}

TEST(RegistrySolver, ChangedRequirementDoesNotRequireMissingOldLock) {
    auto fixture = SolverFixtureProvider {};
    auto roots   = Vec<lito::registry::RegistrySolverRequirement>::make();
    roots.push({ .package     = registry_package("sample"_str),
                 .requirement = lito::registry::VersionRequirement::parse("=1.5.0"_str).unwrap(),
                 .source      = "changed root"_Str });
    auto locked = Vec<lito::registry::RegistryLockedConstraint>::make();
    locked.push({ .package  = registry_package("sample"_str),
                  .version  = registry_version("1.1.0"_str),
                  .checksum = package_checksum(
                      "1111111111111111111111111111111111111111111111111111111111111111"_str) });
    auto solved = lito::registry::RegistryVersionSolver::solve(
        { .roots = rstd::move(roots), .locked = rstd::move(locked) }, fixture.provider());
    ASSERT_TRUE(solved.is_ok());
    EXPECT_EQ(solved->packages[usize(1)].release.version.text().as_str(), "1.5.0"_str);
}

TEST(RegistrySolver, ChangedDependencyCanUnlockItsLockedParent) {
    auto fixture = SolverFixtureProvider {};
    auto roots   = Vec<lito::registry::RegistrySolverRequirement>::make();
    roots.push({ .package     = registry_package("sample"_str),
                 .requirement = lito::registry::VersionRequirement::parse("^1"_str).unwrap(),
                 .source      = "root sample"_Str });
    roots.push({ .package     = registry_package("helper"_str),
                 .requirement = lito::registry::VersionRequirement::parse("=1.0.0"_str).unwrap(),
                 .source      = "changed root helper"_Str });
    auto locked = Vec<lito::registry::RegistryLockedConstraint>::make();
    locked.push({ .package  = registry_package("sample"_str),
                  .version  = registry_version("1.5.0"_str),
                  .checksum = package_checksum(
                      "3333333333333333333333333333333333333333333333333333333333333333"_str) });
    locked.push({ .package  = registry_package("helper"_str),
                  .version  = registry_version("2.0.0"_str),
                  .checksum = package_checksum(
                      "cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc"_str) });
    auto solved = lito::registry::RegistryVersionSolver::solve(
        { .roots = rstd::move(roots), .locked = rstd::move(locked) }, fixture.provider());
    ASSERT_TRUE(solved.is_ok());
    EXPECT_EQ(solved->packages[usize {}].release.version.text().as_str(), "1.0.0"_str);
    EXPECT_EQ(solved->packages[usize(1)].release.version.text().as_str(), "1.2.3"_str);
}

TEST(RegistrySolver, MissingTransitiveLockCannotBeHiddenByBacktracking) {
    auto fixture = SolverFixtureProvider {};
    auto roots   = Vec<lito::registry::RegistrySolverRequirement>::make();
    roots.push({ .package     = registry_package("sample"_str),
                 .requirement = lito::registry::VersionRequirement::parse("^1"_str).unwrap(),
                 .source      = "root"_Str });
    auto locked = Vec<lito::registry::RegistryLockedConstraint>::make();
    locked.push({ .package  = registry_package("helper"_str),
                  .version  = registry_version("2.1.0"_str),
                  .checksum = package_checksum(
                      "cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc"_str) });
    auto solved = lito::registry::RegistryVersionSolver::solve(
        { .roots = rstd::move(roots), .locked = rstd::move(locked) }, fixture.provider());
    ASSERT_TRUE(solved.is_err());
    auto error = rstd::move(solved).unwrap_err();
    ASSERT_TRUE(error.is_Provider());
    EXPECT_EQ(error.as_Provider().error.kind,
              lito::registry::RegistryIndexErrorKind::LockedVersionMissing);
    EXPECT_EQ(error.as_Provider().error.package.name.as_str(), "helper"_str);
}

TEST(RegistryIndexCache, RefreshRevalidatesWhileReuseStaysLocal) {
    auto temporary = rstd::test::TempDir::make();
    ASSERT_TRUE(temporary.is_ok());
    auto owner   = rstd::move(temporary).unwrap();
    auto config  = registry_test_config();
    auto fixture = IndexHttpFixture { .body = String::make(package_index_fixture) };
    auto online =
        lito::registry::RegistryIndexClient(PathBuf::from(owner.path()),
                                            config,
                                            lito::registry::RegistryNetworkPolicy::Online,
                                            lito::registry::RegistryIndexUpdatePolicy::Refresh,
                                            fixture.transport());
    auto first = online.load(registry_package("sample"_str));
    ASSERT_TRUE(first.is_ok());
    EXPECT_EQ(fixture.calls, usize(1));
    auto layout = lito::registry::RegistryCacheLayout(PathBuf::from(owner.path()));
    EXPECT_TRUE(
        rstd::fs::exists(layout.index(registry_package("sample"_str)).unwrap().as_path()).unwrap());
    EXPECT_TRUE(
        rstd::fs::exists(layout.index_lock(registry_package("sample"_str)).unwrap().as_path())
            .unwrap());
    EXPECT_FALSE(fixture.saw_condition);

    fixture.not_modified = true;
    ASSERT_TRUE(online.load(registry_package("sample"_str)).is_ok());
    EXPECT_EQ(fixture.calls, usize(1));
    auto revalidate =
        lito::registry::RegistryIndexClient(PathBuf::from(owner.path()),
                                            config,
                                            lito::registry::RegistryNetworkPolicy::Online,
                                            lito::registry::RegistryIndexUpdatePolicy::Refresh,
                                            fixture.transport());
    ASSERT_TRUE(revalidate.load(registry_package("sample"_str)).is_ok());
    EXPECT_TRUE(fixture.saw_condition);
    EXPECT_EQ(fixture.calls, usize(2));

    auto reuse =
        lito::registry::RegistryIndexClient(PathBuf::from(owner.path()),
                                            config,
                                            lito::registry::RegistryNetworkPolicy::Online,
                                            lito::registry::RegistryIndexUpdatePolicy::Reuse,
                                            fixture.transport());
    ASSERT_TRUE(reuse.load(registry_package("sample"_str)).is_ok());
    EXPECT_EQ(fixture.calls, usize(2));

    auto offline =
        lito::registry::RegistryIndexClient(PathBuf::from(owner.path()),
                                            config,
                                            lito::registry::RegistryNetworkPolicy::Offline,
                                            lito::registry::RegistryIndexUpdatePolicy::Reuse,
                                            lito::registry::RegistryHttpTransport {});
    auto cached = offline.load(registry_package("sample"_str));
    ASSERT_TRUE(cached.is_ok());
    EXPECT_EQ(cached->releases()[usize {}].checksum.text().as_str(),
              "1111111111111111111111111111111111111111111111111111111111111111"_str);
}

TEST(RegistryIndexCache, SourceBundleRecordSupportsOfflineResolution) {
    auto temporary = rstd::test::TempDir::make();
    ASSERT_TRUE(temporary.is_ok());
    auto owner   = rstd::move(temporary).unwrap();
    auto config  = registry_test_config();
    auto package = registry_package("sample"_str);
    auto version = registry_version("1.2.3"_str);
    auto checksum =
        package_checksum("1111111111111111111111111111111111111111111111111111111111111111"_str);
    auto fixture      = IndexHttpFixture { .body = String::make(package_index_fixture) };
    auto online_cache = PathBuf::from(owner.path()).join(PathBuf::from("online"_str).as_path());
    auto online =
        lito::registry::RegistryIndexClient(rstd::move(online_cache),
                                            config,
                                            lito::registry::RegistryNetworkPolicy::Online,
                                            lito::registry::RegistryIndexUpdatePolicy::Reuse,
                                            fixture.transport());
    auto pin    = registry_pin(package, version, checksum);
    auto record = online.source_bundle_record(pin);
    ASSERT_TRUE(record.is_ok());
    EXPECT_EQ(fixture.calls, usize(1));

    auto bundle_root = PathBuf::from(owner.path()).join(PathBuf::from("bundle"_str).as_path());
    auto bundle_record =
        lito::source::SourceBundleLayout(bundle_root.clone()).registry_index(package).unwrap();
    ASSERT_TRUE(rstd::fs::create_dir_all(bundle_record.as_path().parent().unwrap()).is_ok());
    ASSERT_TRUE(
        rstd::fs::write_atomic(bundle_record.as_path(), record->as_str().as_bytes()).is_ok());

    auto bundles = Vec<PathBuf>::make();
    bundles.push(rstd::move(bundle_root));
    auto offline = lito::registry::RegistryIndexClient(
        PathBuf::from(owner.path()).join(PathBuf::from("offline"_str).as_path()),
        config,
        lito::registry::RegistryNetworkPolicy::Offline,
        lito::registry::RegistryIndexUpdatePolicy::Reuse,
        lito::registry::RegistryHttpTransport {},
        rstd::addressof(bundles));
    auto loaded = offline.load(package);
    ASSERT_TRUE(loaded.is_ok());
    ASSERT_EQ(loaded->releases().len(), usize(1));
    EXPECT_EQ(loaded->releases()[usize {}].version.text().as_str(), "1.2.3"_str);
    EXPECT_EQ(fixture.calls, usize(1));
    auto missing = registry_version("1.8.0"_str);
    auto absent =
        offline.load(package, Some(ref<lito::registry::SemanticVersion>::from_raw_parts(&missing)));
    ASSERT_TRUE(absent.is_err());
    EXPECT_EQ(absent.unwrap_err().kind,
              lito::registry::RegistryIndexErrorKind::LockedVersionMissing);
}

TEST(RegistryIndexCache, MissingLockedVersionRefreshesOnceAndRejectsStillMissing) {
    const bool responses[] = { false, true };
    for (auto not_modified : responses) {
        auto temporary = rstd::test::TempDir::make();
        ASSERT_TRUE(temporary.is_ok());
        auto owner   = rstd::move(temporary).unwrap();
        auto config  = registry_test_config();
        auto fixture = IndexHttpFixture { .body = String::make(package_index_fixture) };
        auto seed =
            lito::registry::RegistryIndexClient(PathBuf::from(owner.path()),
                                                config,
                                                lito::registry::RegistryNetworkPolicy::Online,
                                                lito::registry::RegistryIndexUpdatePolicy::Refresh,
                                                fixture.transport());
        auto package = registry_package("sample"_str);
        ASSERT_TRUE(seed.load(package).is_ok());
        fixture.not_modified = not_modified;
        auto client =
            lito::registry::RegistryIndexClient(PathBuf::from(owner.path()),
                                                config,
                                                lito::registry::RegistryNetworkPolicy::Online,
                                                lito::registry::RegistryIndexUpdatePolicy::Reuse,
                                                fixture.transport());
        auto version  = registry_version("1.8.0"_str);
        auto required = Some(ref<lito::registry::SemanticVersion>::from_raw_parts(&version));
        for (int attempt = 0; attempt < 2; ++attempt) {
            SCOPED_TRACE(attempt);
            auto loaded = client.load(package, required);
            ASSERT_TRUE(loaded.is_err());
            EXPECT_EQ(loaded.unwrap_err().kind,
                      lito::registry::RegistryIndexErrorKind::LockedVersionMissing);
            EXPECT_EQ(fixture.calls, usize(2));
            EXPECT_TRUE(fixture.saw_condition);
            client.refresh();
        }
    }
}

TEST(RegistryIndexCache, ExistingLockedVersionStaysLocalAndOfflineNeverRefreshes) {
    auto temporary = rstd::test::TempDir::make();
    ASSERT_TRUE(temporary.is_ok());
    auto owner   = rstd::move(temporary).unwrap();
    auto config  = registry_test_config();
    auto fixture = IndexHttpFixture { .body = String::make(package_index_fixture) };
    auto package = registry_package("sample"_str);
    auto seed =
        lito::registry::RegistryIndexClient(PathBuf::from(owner.path()),
                                            config,
                                            lito::registry::RegistryNetworkPolicy::Online,
                                            lito::registry::RegistryIndexUpdatePolicy::Refresh,
                                            fixture.transport());
    ASSERT_TRUE(seed.load(package).is_ok());
    const lito::registry::RegistryNetworkPolicy networks[] = {
        lito::registry::RegistryNetworkPolicy::Online,
        lito::registry::RegistryNetworkPolicy::Offline
    };
    for (auto network : networks) {
        auto client =
            lito::registry::RegistryIndexClient(PathBuf::from(owner.path()),
                                                config,
                                                network,
                                                lito::registry::RegistryIndexUpdatePolicy::Reuse,
                                                fixture.transport());
        auto version = registry_version("1.2.3"_str);
        ASSERT_TRUE(
            client
                .load(package, Some(ref<lito::registry::SemanticVersion>::from_raw_parts(&version)))
                .is_ok());
        EXPECT_EQ(fixture.calls, usize(1));
    }
    auto offline =
        lito::registry::RegistryIndexClient(PathBuf::from(owner.path()),
                                            config,
                                            lito::registry::RegistryNetworkPolicy::Offline,
                                            lito::registry::RegistryIndexUpdatePolicy::Reuse,
                                            fixture.transport());
    auto missing = registry_version("1.8.0"_str);
    auto loaded =
        offline.load(package, Some(ref<lito::registry::SemanticVersion>::from_raw_parts(&missing)));
    ASSERT_TRUE(loaded.is_err());
    EXPECT_EQ(loaded.unwrap_err().kind,
              lito::registry::RegistryIndexErrorKind::LockedVersionMissing);
    EXPECT_EQ(fixture.calls, usize(1));
}

TEST(RegistryIndexCache, FreshIndexMissingLockedVersionDoesNotFetchAgain) {
    auto temporary = rstd::test::TempDir::make();
    ASSERT_TRUE(temporary.is_ok());
    auto owner   = rstd::move(temporary).unwrap();
    auto config  = registry_test_config();
    auto fixture = IndexHttpFixture { .body = String::make(package_index_fixture) };
    auto client =
        lito::registry::RegistryIndexClient(PathBuf::from(owner.path()),
                                            config,
                                            lito::registry::RegistryNetworkPolicy::Online,
                                            lito::registry::RegistryIndexUpdatePolicy::Reuse,
                                            fixture.transport());
    auto missing = registry_version("1.8.0"_str);
    auto package = registry_package("sample"_str);
    ASSERT_TRUE(client.load(package).is_ok());
    auto loaded =
        client.load(package, Some(ref<lito::registry::SemanticVersion>::from_raw_parts(&missing)));
    ASSERT_TRUE(loaded.is_err());
    EXPECT_EQ(loaded.unwrap_err().kind,
              lito::registry::RegistryIndexErrorKind::LockedVersionMissing);
    EXPECT_EQ(fixture.calls, usize(1));
}

TEST(RegistryIndexCache, DoesNotSendAnEtagToAnotherEndpoint) {
    auto temporary = rstd::test::TempDir::make();
    ASSERT_TRUE(temporary.is_ok());
    auto owner   = rstd::move(temporary).unwrap();
    auto primary = registry_test_config();
    auto fixture = IndexHttpFixture { .body = String::make(package_index_fixture) };
    auto initial =
        lito::registry::RegistryIndexClient(PathBuf::from(owner.path()),
                                            primary,
                                            lito::registry::RegistryNetworkPolicy::Online,
                                            lito::registry::RegistryIndexUpdatePolicy::Refresh,
                                            fixture.transport());
    ASSERT_TRUE(initial.load(registry_package("sample"_str)).is_ok());
    EXPECT_EQ(fixture.calls, usize(1));

    auto mirror          = primary.clone();
    mirror.mirror        = Some(lito::registry::RegistryDataEndpoints {
        .index    = registry_index_endpoint("https://mirror.example/index/{package}.json"_str),
        .download = primary.endpoints.download.clone(),
    });
    fixture.not_modified = true;
    auto refreshed =
        lito::registry::RegistryIndexClient(PathBuf::from(owner.path()),
                                            mirror,
                                            lito::registry::RegistryNetworkPolicy::Online,
                                            lito::registry::RegistryIndexUpdatePolicy::Refresh,
                                            fixture.transport());
    ASSERT_TRUE(refreshed.load(registry_package("sample"_str)).is_ok());
    EXPECT_EQ(fixture.calls, usize(2));
    EXPECT_FALSE(fixture.saw_condition);
    EXPECT_EQ(fixture.last_url.as_str(), "https://mirror.example/index/sample.json"_str);

    ASSERT_TRUE(refreshed.load(registry_package("sample"_str)).is_ok());
    EXPECT_EQ(fixture.calls, usize(2));
    auto revalidate =
        lito::registry::RegistryIndexClient(PathBuf::from(owner.path()),
                                            mirror,
                                            lito::registry::RegistryNetworkPolicy::Online,
                                            lito::registry::RegistryIndexUpdatePolicy::Refresh,
                                            fixture.transport());
    ASSERT_TRUE(revalidate.load(registry_package("sample"_str)).is_ok());
    EXPECT_EQ(fixture.calls, usize(3));
    EXPECT_TRUE(fixture.saw_condition);
}

TEST(RegistryIndexCache, RejectsChangedChecksumAndCorruptCache) {
    auto temporary = rstd::test::TempDir::make();
    ASSERT_TRUE(temporary.is_ok());
    auto owner   = rstd::move(temporary).unwrap();
    auto config  = registry_test_config();
    auto fixture = IndexHttpFixture { .body = String::make(package_index_fixture) };
    auto online =
        lito::registry::RegistryIndexClient(PathBuf::from(owner.path()),
                                            config,
                                            lito::registry::RegistryNetworkPolicy::Online,
                                            lito::registry::RegistryIndexUpdatePolicy::Refresh,
                                            fixture.transport());
    ASSERT_TRUE(online.load(registry_package("sample"_str)).is_ok());
    fixture.body = String::make(changed_package_index_fixture);
    auto revalidate =
        lito::registry::RegistryIndexClient(PathBuf::from(owner.path()),
                                            config,
                                            lito::registry::RegistryNetworkPolicy::Online,
                                            lito::registry::RegistryIndexUpdatePolicy::Refresh,
                                            fixture.transport());
    auto changed = revalidate.load(registry_package("sample"_str));
    ASSERT_TRUE(changed.is_err());
    EXPECT_EQ(changed.unwrap_err().kind, lito::registry::RegistryIndexErrorKind::Integrity);

    auto record = lito::registry::RegistryCacheLayout(PathBuf::from(owner.path()))
                      .index(registry_package("sample"_str))
                      .unwrap();
    ASSERT_TRUE(rstd::fs::write_atomic(record.as_path(), "broken"_str.as_bytes()).is_ok());
    auto offline =
        lito::registry::RegistryIndexClient(PathBuf::from(owner.path()),
                                            config,
                                            lito::registry::RegistryNetworkPolicy::Offline,
                                            lito::registry::RegistryIndexUpdatePolicy::Reuse,
                                            lito::registry::RegistryHttpTransport {});
    auto corrupted = offline.load(registry_package("sample"_str));
    ASSERT_TRUE(corrupted.is_err());
    EXPECT_EQ(corrupted.unwrap_err().kind, lito::registry::RegistryIndexErrorKind::CorruptCache);
}

TEST(RegistryBlobCache, VerifiesNewBytesAndSharesCompletedContent) {
    auto temporary = rstd::test::TempDir::make();
    ASSERT_TRUE(temporary.is_ok());
    auto owner    = rstd::move(temporary).unwrap();
    auto bytes    = "fixture tar zstd bytes"_Str;
    auto checksum = lito::registry::PackageChecksum(
        licrypto::sha256_digest(bytes.as_str().as_bytes()).unwrap());
    auto fixture = BlobTransportFixture { .bytes = bytes.clone() };
    auto primary = lito::registry::RegistryBlobCache(
        PathBuf::from(owner.path()),
        registry_download_endpoint(
            "https://primary.example/packages/{package}/{package}-{version}.tar.zst"_str),
        lito::registry::RegistryNetworkPolicy::Online,
        fixture.transport());
    auto package = registry_package("sample"_str);
    auto version = registry_version("1.2.3"_str);
    auto pin     = registry_pin(package, version, checksum);
    auto first   = primary.acquire(pin);
    ASSERT_TRUE(first.is_ok());
    EXPECT_EQ(first->size, as_cast<u64>(bytes.len()));
    EXPECT_EQ(fixture.calls, usize(1));
    EXPECT_EQ(fixture.last_url.as_str(),
              "https://primary.example/packages/sample/sample-1.2.3.tar.zst"_str);
    auto layout = lito::registry::RegistryCacheLayout(PathBuf::from(owner.path()));
    EXPECT_EQ(first->path.as_path(), layout.archive(pin).as_path());
    auto metadata = rstd::fs::metadata(first->path.as_path());
    ASSERT_TRUE(metadata.is_ok());
    EXPECT_TRUE(metadata->permissions().readonly());
    EXPECT_FALSE(
        rstd::fs::exists(
            PathBuf::from(owner.path()).join(PathBuf::from("files"_str).as_path()).as_path())
            .unwrap());

    auto mirror = lito::registry::RegistryBlobCache(
        PathBuf::from(owner.path()),
        registry_download_endpoint(
            "https://mirror.example/packages/{package}/{version}/{package}.tar.zst"_str),
        lito::registry::RegistryNetworkPolicy::Offline,
        lito::registry::RegistryBlobTransport {});
    auto reused = mirror.acquire(pin);
    ASSERT_TRUE(reused.is_ok());
    EXPECT_EQ(reused->path.as_path(), first->path.as_path());
    EXPECT_EQ(fixture.calls, usize(1));
}

TEST(RegistryBlobCache, RejectsDownloadedBytesWithTheWrongChecksum) {
    auto temporary = rstd::test::TempDir::make();
    ASSERT_TRUE(temporary.is_ok());
    auto owner   = rstd::move(temporary).unwrap();
    auto fixture = BlobTransportFixture { .bytes = "wrong bytes"_Str };
    auto cache   = lito::registry::RegistryBlobCache(
        PathBuf::from(owner.path()),
        registry_download_endpoint(
            "https://primary.example/packages/{package}/{package}-{version}.tar.zst"_str),
        lito::registry::RegistryNetworkPolicy::Online,
        fixture.transport());
    auto package = registry_package("sample"_str);
    auto version = registry_version("1.2.3"_str);
    auto checksum =
        package_checksum("1111111111111111111111111111111111111111111111111111111111111111"_str);
    auto acquired = cache.acquire(registry_pin(package, version, checksum));
    ASSERT_TRUE(acquired.is_err());
    EXPECT_EQ(acquired.unwrap_err().kind, lito::registry::RegistryArtifactErrorKind::Digest);
}

TEST(RegistryBlobCache, RehashesCachedBytesAndRefetchesCorruption) {
    auto temporary = rstd::test::TempDir::make();
    ASSERT_TRUE(temporary.is_ok());
    auto owner  = rstd::move(temporary).unwrap();
    auto bytes  = "verified bytes"_Str;
    auto pin    = registry_pin(registry_package("sample"_str),
                               registry_version("1.2.3"_str),
                               lito::registry::PackageChecksum(
                                   licrypto::sha256_digest(bytes.as_str().as_bytes()).unwrap()));
    auto layout = lito::registry::RegistryCacheLayout(PathBuf::from(owner.path()));
    ASSERT_TRUE(rstd::fs::create_dir_all(layout.archive(pin).as_path().parent().unwrap()).is_ok());
    ASSERT_TRUE(rstd::fs::write(layout.archive(pin).as_path(), "corrupt"_str.as_bytes()).is_ok());

    auto offline = lito::registry::RegistryBlobCache(
        PathBuf::from(owner.path()),
        registry_download_endpoint(
            "https://primary.example/packages/{package}/{package}-{version}.tar.zst"_str),
        lito::registry::RegistryNetworkPolicy::Offline,
        lito::registry::RegistryBlobTransport {});
    auto rejected = offline.acquire(pin);
    ASSERT_TRUE(rejected.is_err());
    EXPECT_EQ(rejected.unwrap_err().kind, lito::registry::RegistryArtifactErrorKind::Digest);

    auto fixture = BlobTransportFixture { .bytes = bytes.clone() };
    auto online  = lito::registry::RegistryBlobCache(
        PathBuf::from(owner.path()),
        registry_download_endpoint(
            "https://primary.example/packages/{package}/{package}-{version}.tar.zst"_str),
        lito::registry::RegistryNetworkPolicy::Online,
        fixture.transport());
    auto repaired = online.acquire(pin);
    ASSERT_TRUE(repaired.is_ok());
    EXPECT_EQ(fixture.calls, usize(1));
    EXPECT_EQ(rstd::fs::read_to_string(repaired->path.as_path()).unwrap().as_str(), bytes.as_str());
    auto metadata = rstd::fs::metadata(repaired->path.as_path());
    ASSERT_TRUE(metadata.is_ok());
    EXPECT_TRUE(metadata->permissions().readonly());
}

TEST(RegistryBlobCache, RejectsShortChecksumCollisionWithoutOverwriting) {
    auto temporary = rstd::test::TempDir::make();
    ASSERT_TRUE(temporary.is_ok());
    auto owner = rstd::move(temporary).unwrap();
    auto bytes = "collision bytes"_Str;
    auto pin   = registry_pin(
        registry_package("sample"_str),
        registry_version("1.2.3"_str),
        package_checksum("1675e5a28f36bb11000000000000000000000000000000000000000000000000"_str));
    auto layout = lito::registry::RegistryCacheLayout(PathBuf::from(owner.path()));
    ASSERT_TRUE(rstd::fs::create_dir_all(layout.archive(pin).as_path().parent().unwrap()).is_ok());
    ASSERT_TRUE(rstd::fs::write(layout.archive(pin).as_path(), bytes.as_str().as_bytes()).is_ok());

    auto offline = lito::registry::RegistryBlobCache(
        PathBuf::from(owner.path()),
        registry_download_endpoint(
            "https://primary.example/packages/{package}/{package}-{version}.tar.zst"_str),
        lito::registry::RegistryNetworkPolicy::Offline,
        lito::registry::RegistryBlobTransport {});
    auto rejected = offline.acquire(pin);
    ASSERT_TRUE(rejected.is_err());
    auto error = rstd::move(rejected).unwrap_err();
    EXPECT_EQ(error.kind, lito::registry::RegistryArtifactErrorKind::Digest);
    EXPECT_TRUE(error.message.as_str().contains("short checksum collision"_str));
    EXPECT_EQ(rstd::fs::read_to_string(layout.archive(pin).as_path()).unwrap().as_str(),
              bytes.as_str());
}

TEST(RegistryBlobCache, VerifiesExternalSourceBundleBytes) {
    auto temporary = rstd::test::TempDir::make();
    ASSERT_TRUE(temporary.is_ok());
    auto owner = rstd::move(temporary).unwrap();
    auto checksum =
        package_checksum("1111111111111111111111111111111111111111111111111111111111111111"_str);
    auto package     = registry_package("sample"_str);
    auto version     = registry_version("1.2.3"_str);
    auto pin         = registry_pin(package, version, checksum);
    auto bundle_root = PathBuf::from(owner.path()).join(PathBuf::from("bundle"_str).as_path());
    auto bundled     = lito::source::SourceBundleLayout(bundle_root.clone()).registry_package(pin);
    ASSERT_TRUE(rstd::fs::create_dir_all(bundled.as_path().parent().unwrap()).is_ok());
    ASSERT_TRUE(rstd::fs::write(bundled.as_path(), "wrong bytes"_str.as_bytes()).is_ok());
    auto bundles = Vec<PathBuf>::make();
    bundles.push(rstd::move(bundle_root));
    auto cache = lito::registry::RegistryBlobCache(
        PathBuf::from(owner.path()).join(PathBuf::from("cache"_str).as_path()),
        registry_download_endpoint(
            "https://primary.example/packages/{package}/{package}-{version}.tar.zst"_str),
        lito::registry::RegistryNetworkPolicy::Offline,
        lito::registry::RegistryBlobTransport {},
        rstd::addressof(bundles));
    auto acquired = cache.acquire(pin);
    ASSERT_TRUE(acquired.is_err());
    EXPECT_EQ(acquired.unwrap_err().kind, lito::registry::RegistryArtifactErrorKind::Digest);
}

TEST(RegistryBlobCache, ImportsVerifiedSourceBundleBytesIntoTheGlobalCache) {
    auto temporary = rstd::test::TempDir::make();
    ASSERT_TRUE(temporary.is_ok());
    auto owner = rstd::move(temporary).unwrap();
    auto bytes = "source bundle bytes"_Str;
    auto pin   = registry_pin(registry_package("sample"_str),
                              registry_version("1.2.3"_str),
                              lito::registry::PackageChecksum(
                                  licrypto::sha256_digest(bytes.as_str().as_bytes()).unwrap()));
    auto bundle_root = PathBuf::from(owner.path()).join(PathBuf::from("bundle"_str).as_path());
    auto bundled     = lito::source::SourceBundleLayout(bundle_root.clone()).registry_package(pin);
    ASSERT_TRUE(rstd::fs::create_dir_all(bundled.as_path().parent().unwrap()).is_ok());
    ASSERT_TRUE(rstd::fs::write(bundled.as_path(), bytes.as_str().as_bytes()).is_ok());
    auto bundles = Vec<PathBuf>::make();
    bundles.push(rstd::move(bundle_root));
    auto cache_root = PathBuf::from(owner.path()).join(PathBuf::from("cache"_str).as_path());
    auto cache      = lito::registry::RegistryBlobCache(
        cache_root.clone(),
        registry_download_endpoint(
            "https://primary.example/packages/{package}/{package}-{version}.tar.zst"_str),
        lito::registry::RegistryNetworkPolicy::Offline,
        lito::registry::RegistryBlobTransport {},
        rstd::addressof(bundles));
    auto acquired = cache.acquire(pin);
    ASSERT_TRUE(acquired.is_ok());
    EXPECT_EQ(acquired->path.as_path(),
              lito::registry::RegistryCacheLayout(cache_root.clone()).archive(pin).as_path());
    EXPECT_NE(acquired->path.as_path(), bundled.as_path());
    auto metadata = rstd::fs::metadata(acquired->path.as_path());
    ASSERT_TRUE(metadata.is_ok());
    EXPECT_TRUE(metadata->permissions().readonly());
}

TEST(RegistrySourceResolver, MaterializesAReadOnlyCatalogAndReusesCaches) {
    auto temporary = rstd::test::TempDir::make();
    ASSERT_TRUE(temporary.is_ok());
    auto owner = rstd::move(temporary).unwrap();
    auto tree  = lito::source::SourceTree::make();
    ASSERT_TRUE(tree.add_text("lito.toml"_str,
                              R"toml([package]
name = "sample"
version = "1.2.3"

[lib]
name = "sample"
module = "sample"
archive = "sample"
)toml"_str)
                    .is_ok());
    ASSERT_TRUE(tree.add_text("src/lib.cppm"_str, "export module sample;\n"_str).is_ok());
    auto package = registry_package("sample"_str);
    auto version = registry_version("1.2.3"_str);
    auto archive = PathBuf::from(owner.path()).join(PathBuf::from("source.tar.zstd"_str).as_path());
    auto built =
        lito::registry::PackageArchiveBuilder::build(tree, package, version, archive.clone());
    ASSERT_TRUE(built.is_ok());
    auto pin     = registry_pin(package, version, built->archive.checksum);
    auto cache   = PathBuf::from(owner.path()).join(PathBuf::from("cache"_str).as_path());
    auto fixture = CopyBlobTransportFixture { .source = archive.clone() };
    auto online  = lito::registry::RegistrySourceResolver(
        cache.clone(),
        registry_download_endpoint(
            "https://primary.example/packages/{package}/{package}-{version}.tar.zst"_str),
        lito::registry::RegistryNetworkPolicy::Online,
        fixture.transport());
    auto first = online.materialize(pin);
    ASSERT_TRUE(first.is_ok());
    EXPECT_EQ(first->catalog.names()[usize {}].as_str(), "sample"_str);
    auto source_file =
        first->source.root_directory.join(PathBuf::from("src/lib.cppm"_str).as_path());
    auto metadata = rstd::fs::metadata(source_file.as_path());
    ASSERT_TRUE(metadata.is_ok());
    EXPECT_TRUE(metadata->permissions().readonly());
    EXPECT_EQ(fixture.calls, usize(1));
    auto layout          = lito::registry::RegistryCacheLayout(cache.clone());
    auto marker          = layout.tree_marker(pin);
    auto expected_marker = built->archive.checksum.text();
    expected_marker.push_ascii('\n');
    EXPECT_EQ(rstd::fs::read_to_string(marker.as_path()).unwrap().as_str(),
              expected_marker.as_str());
    EXPECT_FALSE(rstd::fs::exists(
                     first->source.root_directory.join(PathBuf::from("receipt.json"_str).as_path())
                         .as_path())
                     .unwrap());

    auto offline = lito::registry::RegistrySourceResolver(
        cache.clone(),
        registry_download_endpoint(
            "https://mirror.example/packages/{package}/{version}/{package}.tar.zst"_str),
        lito::registry::RegistryNetworkPolicy::Offline,
        lito::registry::RegistryBlobTransport {});
    auto reused = offline.materialize(pin);
    ASSERT_TRUE(reused.is_ok());
    EXPECT_EQ(reused->source.root_directory.as_path(), first->source.root_directory.as_path());
    EXPECT_EQ(fixture.calls, usize(1));

    auto permissions = metadata->permissions();
    permissions.set_readonly(false);
    ASSERT_TRUE(rstd::fs::set_permissions(source_file.as_path(), permissions).is_ok());
    ASSERT_TRUE(rstd::fs::write(source_file.as_path(), "corrupt\n"_str.as_bytes()).is_ok());
    ASSERT_TRUE(rstd::fs::remove_file(marker.as_path()).is_ok());
    auto rebuilt = offline.materialize(pin);
    ASSERT_TRUE(rebuilt.is_ok());
    EXPECT_EQ(rstd::fs::read_to_string(source_file.as_path()).unwrap().as_str(),
              "export module sample;\n"_str);
    EXPECT_EQ(rstd::fs::read_to_string(marker.as_path()).unwrap().as_str(),
              expected_marker.as_str());
    EXPECT_EQ(fixture.calls, usize(1));
}

TEST(RegistrySourceResolver, MaterializesOfflineFromAVersionOneSourceBundle) {
    auto temporary = rstd::test::TempDir::make();
    ASSERT_TRUE(temporary.is_ok());
    auto owner = rstd::move(temporary).unwrap();
    auto tree  = lito::source::SourceTree::make();
    ASSERT_TRUE(tree.add_text("lito.toml"_str,
                              R"toml([package]
name = "sample"
version = "1.2.3"

[lib]
name = "sample"
module = "sample"
archive = "sample"
)toml"_str)
                    .is_ok());
    ASSERT_TRUE(tree.add_text("src/lib.cppm"_str, "export module sample;\n"_str).is_ok());
    auto package = registry_package("sample"_str);
    auto version = registry_version("1.2.3"_str);
    auto archive = PathBuf::from(owner.path()).join(PathBuf::from("source.tar.zstd"_str).as_path());
    auto built =
        lito::registry::PackageArchiveBuilder::build(tree, package, version, archive.clone());
    ASSERT_TRUE(built.is_ok());
    auto pin         = registry_pin(package, version, built->archive.checksum);
    auto bundle_root = PathBuf::from(owner.path()).join(PathBuf::from("bundle"_str).as_path());
    auto bundled     = lito::source::SourceBundleLayout(bundle_root.clone()).registry_package(pin);
    ASSERT_TRUE(rstd::fs::create_dir_all(bundled.as_path().parent().unwrap()).is_ok());
    ASSERT_TRUE(rstd::fs::copy(archive.as_path(), bundled.as_path()).is_ok());
    auto bundles = Vec<PathBuf>::make();
    bundles.push(rstd::move(bundle_root));
    auto cache_root = PathBuf::from(owner.path()).join(PathBuf::from("cache"_str).as_path());
    auto resolver   = lito::registry::RegistrySourceResolver(
        cache_root.clone(),
        registry_download_endpoint(
            "https://primary.example/packages/{package}/{package}-{version}.tar.zst"_str),
        lito::registry::RegistryNetworkPolicy::Offline,
        lito::registry::RegistryBlobTransport {},
        rstd::addressof(bundles));
    auto materialized = resolver.materialize(pin);
    ASSERT_TRUE(materialized.is_ok());
    auto layout = lito::registry::RegistryCacheLayout(cache_root.clone());
    EXPECT_EQ(materialized->source.root_directory.as_path(), layout.tree(pin).as_path());
    EXPECT_TRUE(rstd::fs::exists(layout.archive(pin).as_path()).unwrap());
    EXPECT_TRUE(rstd::fs::exists(layout.tree_marker(pin).as_path()).unwrap());
}

TEST(RegistryGraphClient, LockedResolutionUsesOnlyLockAndBlob) {
    auto temporary = rstd::test::TempDir::make();
    ASSERT_TRUE(temporary.is_ok());
    auto owner = rstd::move(temporary).unwrap();
    auto tree  = lito::source::SourceTree::make();
    ASSERT_TRUE(tree.add_text("lito.toml"_str,
                              R"toml([package]
name = "sample"
version = "1.2.3"
authors = ["Lito Authors"]
license = "MIT"
description = "Registry metadata fixture"
readme = "README.md"
repository = "https://example.invalid/sample"
documentation = "https://docs.example.invalid/sample"

[lib]
name = "sample"
module = "sample"
archive = "sample"
)toml"_str)
                    .is_ok());
    ASSERT_TRUE(tree.add_text("README.md"_str, "# Sample\n\nRegistry README.\n"_str).is_ok());
    ASSERT_TRUE(tree.add_text("src/lib.cppm"_str, "export module sample;\n"_str).is_ok());
    auto package = registry_package("sample"_str);
    auto version = registry_version("1.2.3"_str);
    auto archive = PathBuf::from(owner.path()).join(PathBuf::from("source.tar.zstd"_str).as_path());
    auto built =
        lito::registry::PackageArchiveBuilder::build(tree, package, version, archive.clone());
    ASSERT_TRUE(built.is_ok());

    auto registries = Vec<lito::config::NamedRegistryConfig>::make();
    registries.push(registry_test_config());
    auto bootstrap = lito::config::LitoBootstrapConfig(rstd::move(registries), Some("fixture"_Str));
    auto pins      = Vec<lito::registry::RegistryReleasePin>::make();
    pins.push(registry_pin(package, version, built->archive.checksum));
    auto http   = IndexHttpFixture { .body = "must not be read"_Str };
    auto blob   = CopyBlobTransportFixture { .source = archive.clone() };
    auto client = lito::registry::RegistryGraphClient(
        PathBuf::from(owner.path()).join(PathBuf::from("cache"_str).as_path()),
        bootstrap,
        lito::registry::RegistryNetworkPolicy::Online,
        lito::registry::RegistryGraphPolicy {},
        http.transport(),
        blob.transport(),
        true,
        rstd::move(pins));
    auto requirements = Vec<lito::registry::RegistryGraphRequirement>::make();
    requirements.push(lito::registry::RegistryGraphRequirement {
        .package     = package.name.clone(),
        .requirement = lito::registry::VersionRequirement::parse("^1.0.0"_str).unwrap(),
        .source      = "root dependency 'sample'"_Str,
    });
    auto resolved = client.resolve(requirements.as_slice());
    ASSERT_TRUE(resolved.is_ok());
    ASSERT_EQ(resolved->len(), usize(1));
    EXPECT_EQ((*resolved)[usize {}].version.text().as_str(), "1.2.3"_str);
    EXPECT_EQ(http.calls, usize {});
    EXPECT_EQ(blob.calls, usize(1));
}

TEST(RegistryGraphClient, LockedResolutionAcceptsProvidedPackageOutsideLock) {
    auto temporary = rstd::test::TempDir::make();
    ASSERT_TRUE(temporary.is_ok());
    auto owner = rstd::move(temporary).unwrap();
    auto tree  = lito::source::SourceTree::make();
    ASSERT_TRUE(tree.add_text("lito.toml"_str,
                              R"toml([package]
name = "sample"
version = "1.2.3"
authors = ["Lito Authors"]
license = "MIT"
description = "Registry metadata fixture"
readme = "README.md"
repository = "https://example.invalid/sample"
documentation = "https://docs.example.invalid/sample"

[lib]
name = "sample"
module = "sample"
archive = "sample"
)toml"_str)
                    .is_ok());
    ASSERT_TRUE(tree.add_text("README.md"_str, "# Sample\n\nRegistry README.\n"_str).is_ok());
    ASSERT_TRUE(tree.add_text("src/lib.cppm"_str, "export module sample;\n"_str).is_ok());
    auto package = registry_package("sample"_str);
    auto version = registry_version("1.2.3"_str);
    auto archive = PathBuf::from(owner.path()).join(PathBuf::from("source.tar.zstd"_str).as_path());
    auto built =
        lito::registry::PackageArchiveBuilder::build(tree, package, version, archive.clone());
    ASSERT_TRUE(built.is_ok());

    auto registries = Vec<lito::config::NamedRegistryConfig>::make();
    registries.push(registry_test_config());
    auto bootstrap = lito::config::LitoBootstrapConfig(rstd::move(registries), Some("fixture"_Str));
    auto http      = IndexHttpFixture { .body = "must not be read"_Str };
    auto blob      = CopyBlobTransportFixture { .source = archive.clone() };
    auto client    = lito::registry::RegistryGraphClient(
        PathBuf::from(owner.path()).join(PathBuf::from("cache"_str).as_path()),
        bootstrap,
        lito::registry::RegistryNetworkPolicy::Online,
        lito::registry::RegistryGraphPolicy {},
        http.transport(),
        blob.transport(),
        true);
    auto index = lito::registry::RegistryPackageIndex::single(
        package.clone(), version.clone(), built->archive.checksum.clone(), {});
    ASSERT_TRUE(index.is_ok());
    client.add_index(rstd::move(index).unwrap());
    auto requirements = Vec<lito::registry::RegistryGraphRequirement>::make();
    requirements.push(lito::registry::RegistryGraphRequirement {
        .package     = package.name.clone(),
        .requirement = lito::registry::VersionRequirement::parse("^1.0.0"_str).unwrap(),
        .source      = "builtin dependency 'sample'"_Str,
    });
    auto resolved = client.resolve(requirements.as_slice());
    ASSERT_TRUE(resolved.is_ok());
    ASSERT_EQ(resolved->len(), usize(1));
    EXPECT_EQ((*resolved)[usize {}].version.text().as_str(), "1.2.3"_str);
    EXPECT_EQ(http.calls, usize {});
    EXPECT_EQ(blob.calls, usize(1));
}

auto check_graph_index_refresh(bool locked) -> void {
    auto temporary = rstd::test::TempDir::make();
    ASSERT_TRUE(temporary.is_ok());
    auto owner        = rstd::move(temporary).unwrap();
    auto cache        = PathBuf::from(owner.path()).join(PathBuf::from("cache"_str).as_path());
    auto config       = registry_test_config();
    auto initial_http = IndexHttpFixture { .body = String::make(package_index_fixture) };
    auto initial =
        lito::registry::RegistryIndexClient(cache.clone(),
                                            config,
                                            lito::registry::RegistryNetworkPolicy::Online,
                                            lito::registry::RegistryIndexUpdatePolicy::Refresh,
                                            initial_http.transport());
    ASSERT_TRUE(initial.load(registry_package("sample"_str)).is_ok());

    auto tree = lito::source::SourceTree::make();
    ASSERT_TRUE(tree.add_text("lito.toml"_str,
                              R"toml([package]
name = "sample"
version = "2.0.0"
authors = ["Lito Authors"]
license = "MIT"
description = "Registry refresh fixture"
readme = "README.md"

[lib]
name = "sample"
module = "sample"
archive = "sample"
)toml"_str)
                    .is_ok());
    ASSERT_TRUE(tree.add_text("README.md"_str, "# Sample\n"_str).is_ok());
    ASSERT_TRUE(tree.add_text("src/lib.cppm"_str, "export module sample;\n"_str).is_ok());
    auto package = registry_package("sample"_str);
    auto version = registry_version("2.0.0"_str);
    auto archive = PathBuf::from(owner.path()).join(PathBuf::from("sample.tar.zst"_str).as_path());
    auto built =
        lito::registry::PackageArchiveBuilder::build(tree, package, version, archive.clone());
    ASSERT_TRUE(built.is_ok());

    auto refreshed_index =
        rstd::format("{{\"schema\":\"lito.registry.package-index.v1\","
                     "\"registry\":\"https://registry.example/\",\"package\":\"sample\","
                     "\"releases\":[{{\"version\":\"2.0.0\",\"checksum\":\"{}\","
                     "\"dependencies\":[],\"yanked\":false,"
                     "\"published_at\":\"2026-09-03T12:00:00Z\"}}]}}",
                     built->archive.checksum.text().as_str());
    auto http       = IndexHttpFixture { .body = rstd::move(refreshed_index) };
    auto blob       = CopyBlobTransportFixture { .source = archive.clone() };
    auto registries = Vec<lito::config::NamedRegistryConfig>::make();
    registries.push(config.clone());
    auto bootstrap = lito::config::LitoBootstrapConfig(rstd::move(registries), Some("fixture"_Str));
    auto pins      = Vec<lito::registry::RegistryReleasePin>::make();
    if (locked) pins.push(registry_pin(package, version, built->archive.checksum));
    auto client = lito::registry::RegistryGraphClient(
        rstd::move(cache),
        bootstrap,
        lito::registry::RegistryNetworkPolicy::Online,
        lito::registry::RegistryGraphPolicy {
            .index                      = lito::registry::RegistryIndexUpdatePolicy::Reuse,
            .refresh_on_incompatibility = true,
        },
        http.transport(),
        blob.transport(),
        false,
        rstd::move(pins));
    auto requirements = Vec<lito::registry::RegistryGraphRequirement>::make();
    requirements.push(lito::registry::RegistryGraphRequirement {
        .package = package.name.clone(),
        .requirement =
            lito::registry::VersionRequirement::parse(locked ? ">=1.0.0"_str : ">=2.0.0"_str)
                .unwrap(),
        .source = "root dependency 'sample'"_Str,
    });
    auto resolved = client.resolve(requirements.as_slice());
    ASSERT_TRUE(resolved.is_ok());
    ASSERT_EQ(resolved->len(), usize(1));
    EXPECT_EQ((*resolved)[usize {}].version.text().as_str(), "2.0.0"_str);
    EXPECT_EQ(http.calls, usize(1));
    EXPECT_TRUE(http.saw_condition);
    EXPECT_EQ(blob.calls, usize(1));
    ASSERT_TRUE(client.resolve(requirements.as_slice()).is_ok());
    EXPECT_EQ(http.calls, usize(1));
    EXPECT_EQ(blob.calls, usize(1));
}

TEST(RegistryGraphClient, RefreshesOnceAfterCachedIndexIncompatibility) {
    check_graph_index_refresh(false);
}

TEST(RegistryGraphClient, RefreshesMissingLockedVersionInsteadOfDowngrading) {
    check_graph_index_refresh(true);
}

#if RSTD_OS_UNIX
TEST(RegistryCommands, BuildAndFetchPreserveLockWithOlderIndexCache) {
    auto temporary = rstd::test::TempDir::make();
    ASSERT_TRUE(temporary.is_ok());
    auto owner = rstd::move(temporary).unwrap();
    auto data_guard =
        lito_test::EnvironmentVariableGuard("XDG_DATA_HOME"_str, owner.path().as_os_str());
    auto cache  = PathBuf::from(owner.path()).join(PathBuf::from("lito"_str).as_path());
    auto config = registry_test_config();
    EXPECT_EQ(config.effective_prefix_map_name(), "fixture"_str);
    config.prefix_map_name = Some("upstream"_Str);
    auto bootstrap         = [&]() {
        auto registries = Vec<lito::config::NamedRegistryConfig>::make();
        registries.push(config.clone());
        return lito::config::LitoBootstrapConfig(rstd::move(registries), Some("fixture"_Str));
    };
    auto tree = lito::source::SourceTree::make();
    ASSERT_TRUE(tree.add_text("lito.toml"_str, R"toml([package]
name = "sample"
version = "0.1.4"
authors = ["Lito Authors"]
license = "MIT"
description = "Locked Registry dependency"
readme = "README.md"
[lib]
name = "sample"
module = "sample"
archive = "sample"
)toml"_str)
                    .is_ok());
    ASSERT_TRUE(tree.add_text("README.md"_str, "# Sample\n"_str).is_ok());
    ASSERT_TRUE(tree.add_text("src/lib.cppm"_str,
                              "export module sample;\nexport int answer() { return 0; }\n"_str)
                    .is_ok());
    auto package = registry_package("sample"_str);
    auto version = registry_version("0.1.4"_str);
    auto archive = PathBuf::from(owner.path()).join(PathBuf::from("sample.tar.zst"_str).as_path());
    auto built =
        lito::registry::PackageArchiveBuilder::build(tree, package, version, archive.clone());
    if (built.is_err()) {
        auto message = rstd::move(built).unwrap_err().message;
        rstd::test::fail_current(message.as_str(), __FILE__, __LINE__, true);
        return;
    }
    auto new_index = rstd::format(
        "{{\"schema\":\"lito.registry.package-index.v1\",\"registry\":\"https://registry.example/"
        "\","
        "\"package\":\"sample\",\"releases\":[{{\"version\":\"0.1.4\",\"checksum\":\"{}\","
        "\"dependencies\":[],\"yanked\":false,\"published_at\":\"2026-09-22T00:00:00Z\"}}]}}",
        built->archive.checksum.text());
    constexpr auto old_index =
        R"json({"schema":"lito.registry.package-index.v1","registry":"https://registry.example/","package":"sample","releases":[{"version":"0.1.3","checksum":"1111111111111111111111111111111111111111111111111111111111111111","dependencies":[],"yanked":false,"published_at":"2026-09-01T00:00:00Z"}]})json"_str;
    auto blob        = CopyBlobTransportFixture { .source = archive.clone() };
    auto seed_config = bootstrap();
    auto seed = lito::registry::RegistryGraphClient(cache.clone(),
                                                    seed_config,
                                                    lito::registry::RegistryNetworkPolicy::Online,
                                                    {},
                                                    {},
                                                    blob.transport(),
                                                    false);
    seed.add_index(
        lito::registry::parse_package_index(new_index.as_str().as_bytes(), package).unwrap());
    auto requirements = Vec<lito::registry::RegistryGraphRequirement>::make();
    requirements.push(
        { .package     = package.name.clone(),
          .requirement = lito::registry::VersionRequirement::parse("^0.1.0"_str).unwrap(),
          .source      = "root"_Str });
    ASSERT_TRUE(seed.resolve(requirements.as_slice()).is_ok());

    auto project_tree = lito::source::SourceTree::make();
    ASSERT_TRUE(project_tree
                    .add_text("lito.toml"_str, R"toml([package]
name = "locked-app"
version = "0.1.0"
[[bin]]
name = "locked-app"
sources = ["main.cpp"]
link-stdlib = false
[dependencies]
sample = "0.1.0"
)toml"_str)
                    .is_ok());
    ASSERT_TRUE(
        project_tree
            .add_text("main.cpp"_str, "import sample;\nint main() { return answer(); }\n"_str)
            .is_ok());
    ASSERT_TRUE(project_tree.add_text("index.json"_str, new_index.as_str()).is_ok());
    ASSERT_TRUE(project_tree
                    .add_text("curl"_str,
                              R"sh(#!/bin/sh
cd "$(dirname "$0")" || exit 1
printf x >> requests
test ! -f fail || exit 42
cat index.json
printf '\nLITO_REGISTRY_HTTP_V1\n200\n"test-etag"'
)sh"_str,
                              lito::source::SourceFileMode::Executable)
                    .is_ok());
    auto root = PathBuf::from(owner.path()).join(PathBuf::from("app"_str).as_path());
    ASSERT_TRUE(lito::source::materialize_source_tree(project_tree, root.as_path()).is_ok());
    auto curl           = root.join(PathBuf::from("curl"_str).as_path());
    auto fetch          = lito::FetchRequest { .selection  = { .root = root.clone() },
                                               .registries = Some(bootstrap()) };
    fetch.tools.curl    = curl.clone();
    fetch.configuration = lito::config::build_configuration_request(lito_test::configuration());
    fetch.locked        = true;
    EXPECT_TRUE(lito::fetch_dependencies(fetch).is_err());
    fetch.locked       = false;
    auto initial_fetch = lito::fetch_dependencies(fetch);
    if (initial_fetch.is_err()) {
        auto message = lito_test::error_chain_text(rstd::move(initial_fetch).unwrap_err());
        rstd::test::fail_current(message.as_str(), __FILE__, __LINE__, true);
        return;
    }
    auto lock_path = root.join(PathBuf::from("lito.lock"_str).as_path());
    auto lock_text = rstd::fs::read_to_string(lock_path.as_path()).unwrap();
    EXPECT_TRUE(lock_text.as_str().contains("0.1.4"_str));
    auto output  = PathBuf::from(owner.path()).join(PathBuf::from("build"_str).as_path());
    auto request = lito_test::build_request(
        root.as_path(), output.as_path(), {}, lito_test::build_profile("release"_str));
    request.registries = Some(bootstrap());
    request.tools.curl = curl.clone();
    auto reset_index   = [&]() {
        auto http = IndexHttpFixture { .body = String::make(old_index) };
        auto client =
            lito::registry::RegistryIndexClient(cache.clone(),
                                                config,
                                                lito::registry::RegistryNetworkPolicy::Online,
                                                lito::registry::RegistryIndexUpdatePolicy::Refresh,
                                                http.transport());
        ASSERT_TRUE(client.load(package).is_ok());
    };
    reset_index();
    auto fetched = lito::fetch_dependencies(fetch);
    if (fetched.is_err()) {
        auto message = lito_test::error_chain_text(rstd::move(fetched).unwrap_err());
        rstd::test::fail_current(message.as_str(), __FILE__, __LINE__, true);
        return;
    }
    EXPECT_EQ(fetched->lock, lito::lock::LockStatus::Unchanged);
    EXPECT_EQ(rstd::fs::read_to_string(lock_path.as_path()).unwrap(), lock_text);
    reset_index();
    auto compiled = lito::build(request);
    if (compiled.is_err()) {
        auto message = lito_test::error_chain_text(rstd::move(compiled).unwrap_err());
        rstd::test::fail_current(message.as_str(), __FILE__, __LINE__, true);
        return;
    }
    auto commands = rstd::fs::read_to_string(compiled->compilation_database.as_path()).unwrap();
    EXPECT_TRUE(commands.as_str().contains("=/upstream/sample/\""_str));
    EXPECT_TRUE(commands.as_str().contains("=/local/locked-app/\""_str));
    EXPECT_EQ(rstd::fs::read_to_string(lock_path.as_path()).unwrap(), lock_text);
    auto requests = root.join(PathBuf::from("requests"_str).as_path());
    EXPECT_EQ(rstd::fs::read_to_string(requests.as_path()).unwrap().as_str(), "xxx"_str);

    reset_index();
    fetch.locked = true;
    ASSERT_TRUE(lito::fetch_dependencies(fetch).is_ok());
    fetch.sources.network = lito::source::NetworkPolicy::Offline;
    ASSERT_TRUE(lito::fetch_dependencies(fetch).is_ok());
    fetch.locked = false;
    ASSERT_TRUE(lito::fetch_dependencies(fetch).is_ok());
    fetch.sources.network = lito::source::NetworkPolicy::Allow;
    EXPECT_EQ(rstd::fs::read_to_string(requests.as_path()).unwrap().as_str(), "xxx"_str);
    EXPECT_EQ(rstd::fs::read_to_string(lock_path.as_path()).unwrap(), lock_text);

    auto failure = root.join(PathBuf::from("fail"_str).as_path());
    ASSERT_TRUE(rstd::fs::write(failure.as_path(), "fail"_str.as_bytes()).is_ok());
    EXPECT_TRUE(lito::fetch_dependencies(fetch).is_err());
    EXPECT_EQ(rstd::fs::read_to_string(lock_path.as_path()).unwrap(), lock_text);
    ASSERT_TRUE(rstd::fs::remove_file(failure.as_path()).is_ok());
    auto response = root.join(PathBuf::from("index.json"_str).as_path());
    ASSERT_TRUE(rstd::fs::write(response.as_path(), old_index.as_bytes()).is_ok());
    EXPECT_TRUE(lito::fetch_dependencies(fetch).is_err());
    EXPECT_EQ(rstd::fs::read_to_string(lock_path.as_path()).unwrap(), lock_text);
    EXPECT_TRUE(lito::build(request).is_err());
    EXPECT_EQ(rstd::fs::read_to_string(lock_path.as_path()).unwrap(), lock_text);
}
#endif

TEST(RegistryGraphClient, ProvidedIndexMissingLockDoesNotUseNetwork) {
    auto temporary = rstd::test::TempDir::make();
    ASSERT_TRUE(temporary.is_ok());
    auto owner      = rstd::move(temporary).unwrap();
    auto config     = registry_test_config();
    auto registries = Vec<lito::config::NamedRegistryConfig>::make();
    registries.push(config.clone());
    auto bootstrap = lito::config::LitoBootstrapConfig(rstd::move(registries), Some("fixture"_Str));
    auto package   = registry_package("sample"_str);
    auto pins      = Vec<lito::registry::RegistryReleasePin>::make();
    pins.push(registry_pin(
        package,
        registry_version("1.8.0"_str),
        package_checksum("1111111111111111111111111111111111111111111111111111111111111111"_str)));
    auto http   = IndexHttpFixture { .body = String::make(package_index_fixture) };
    auto blob   = BlobTransportFixture {};
    auto client = lito::registry::RegistryGraphClient(PathBuf::from(owner.path()),
                                                      bootstrap,
                                                      lito::registry::RegistryNetworkPolicy::Online,
                                                      {},
                                                      http.transport(),
                                                      blob.transport(),
                                                      false,
                                                      rstd::move(pins));
    client.add_index(
        lito::registry::parse_package_index(package_index_fixture.as_bytes(), package).unwrap());
    auto requirements = Vec<lito::registry::RegistryGraphRequirement>::make();
    requirements.push({ .package     = package.name.clone(),
                        .requirement = lito::registry::VersionRequirement::parse("^1"_str).unwrap(),
                        .source      = "root"_Str });
    auto resolved = client.resolve(requirements.as_slice());
    ASSERT_TRUE(resolved.is_err());
    EXPECT_TRUE(resolved.unwrap_err().message.as_str().contains("1.8.0"_str));
    EXPECT_EQ(http.calls, usize {});
    EXPECT_EQ(blob.calls, usize {});
}

TEST(RegistryIndexCache, ResolutionRefreshDoesNotRepeatAlreadyFetchedPackages) {
    auto temporary = rstd::test::TempDir::make();
    ASSERT_TRUE(temporary.is_ok());
    auto owner  = rstd::move(temporary).unwrap();
    auto config = registry_test_config();
    auto http   = IndexHttpFixture { .body = String::make(package_index_fixture) };
    auto seed =
        lito::registry::RegistryIndexClient(PathBuf::from(owner.path()),
                                            config,
                                            lito::registry::RegistryNetworkPolicy::Online,
                                            lito::registry::RegistryIndexUpdatePolicy::Refresh,
                                            http.transport());
    auto sample = registry_package("sample"_str);
    auto helper = registry_package("helper"_str);
    ASSERT_TRUE(seed.load(sample).is_ok());
    http.body = String::make(solver_helper_fixture);
    ASSERT_TRUE(seed.load(helper).is_ok());
    auto client =
        lito::registry::RegistryIndexClient(PathBuf::from(owner.path()),
                                            config,
                                            lito::registry::RegistryNetworkPolicy::Online,
                                            lito::registry::RegistryIndexUpdatePolicy::Reuse,
                                            http.transport());
    ASSERT_TRUE(client.load(helper).is_ok());
    EXPECT_EQ(http.calls, usize(2));
    http.body = String::make(
        R"json({"schema":"lito.registry.package-index.v1","registry":"https://registry.example/","package":"sample","releases":[{"version":"1.8.0","checksum":"1111111111111111111111111111111111111111111111111111111111111111","dependencies":[],"yanked":false,"published_at":"2026-09-22T00:00:00Z"}]})json"_str);
    auto version  = registry_version("1.8.0"_str);
    auto required = Some(ref<lito::registry::SemanticVersion>::from_raw_parts(&version));
    ASSERT_TRUE(client.load(sample, required).is_ok());
    EXPECT_EQ(http.calls, usize(3));
    client.refresh();
    ASSERT_TRUE(client.load(sample, required).is_ok());
    EXPECT_EQ(http.calls, usize(3));
    http.body = String::make(solver_helper_fixture);
    ASSERT_TRUE(client.load(helper).is_ok());
    EXPECT_EQ(http.calls, usize(4));
    ASSERT_TRUE(client.load(helper).is_ok());
    EXPECT_EQ(http.calls, usize(4));
}

TEST(RegistryIndexCache, InvalidRefreshIsNotRetriedWithinSession) {
    auto temporary = rstd::test::TempDir::make();
    ASSERT_TRUE(temporary.is_ok());
    auto owner  = rstd::move(temporary).unwrap();
    auto config = registry_test_config();
    auto http   = IndexHttpFixture { .body = "invalid json"_Str };
    auto client =
        lito::registry::RegistryIndexClient(PathBuf::from(owner.path()),
                                            config,
                                            lito::registry::RegistryNetworkPolicy::Online,
                                            lito::registry::RegistryIndexUpdatePolicy::Reuse,
                                            http.transport());
    auto package  = registry_package("sample"_str);
    auto version  = registry_version("1.8.0"_str);
    auto required = Some(ref<lito::registry::SemanticVersion>::from_raw_parts(&version));
    for (int attempt = 0; attempt < 2; ++attempt) {
        auto loaded = client.load(package, required);
        ASSERT_TRUE(loaded.is_err());
        auto error = rstd::move(loaded).unwrap_err();
        EXPECT_EQ(error.kind, lito::registry::RegistryIndexErrorKind::Schema);
        EXPECT_TRUE(error.message.as_str().contains("1.8.0"_str));
    }
    EXPECT_EQ(http.calls, usize(1));
}

TEST(RegistrySourcePath, PreservesUtf8SpellingWithoutUnicodeCollisionRules) {
    EXPECT_TRUE(lito::source::SourcePath::parse("caf\u00e9.cpp"_str).is_ok());
    EXPECT_TRUE(lito::source::SourcePath::parse("cafe\u0301.cpp"_str).is_ok());
    EXPECT_TRUE(lito::source::SourcePath::parse("CON.txt"_str).is_err());
    EXPECT_TRUE(lito::source::SourcePath::parse("trailing. "_str).is_err());

    auto ascii = lito::source::SourceTree::make();
    ASSERT_TRUE(ascii.add_text("Src/File.cpp"_str, "first"_str).is_ok());
    EXPECT_TRUE(ascii.add_text("src/file.cpp"_str, "second"_str).is_ok());
    EXPECT_TRUE(ascii.add_text("Src/File.cpp"_str, "duplicate"_str).is_err());
}

TEST(RegistrySourcePath, EncodesPlatformRelativePathWithPortableSeparators) {
    auto path = PathBuf::from("src"_str);
    path.push(PathBuf::from("module"_str).as_path());
    path.push(PathBuf::from("lib.cppm"_str).as_path());
    auto portable = lito::source::SourcePath::from_relative_path(path.as_path());
    ASSERT_TRUE(portable.is_ok());
    EXPECT_EQ(portable->as_str(), "src/module/lib.cppm"_str);
}

TEST(RegistryArchive, BuildsAndInspectsDeterministicTarZstd) {
    auto temporary = rstd::test::TempDir::make();
    ASSERT_TRUE(temporary.is_ok());
    auto owner = rstd::move(temporary).unwrap();
    auto tree  = lito::source::SourceTree::make();
    ASSERT_TRUE(tree.add_text("lito.toml"_str,
                              R"toml([package]
name = "sample"
version = "1.2.3"
authors = ["Lito Authors"]
license = "MIT"
description = "Registry metadata fixture"
readme = "README.md"
repository = "https://example.invalid/sample"
documentation = "https://docs.example.invalid/sample"

[lib]
name = "sample"
module = "sample"
archive = "sample"
)toml"_str)
                    .is_ok());
    ASSERT_TRUE(tree.add_text("README.md"_str, "# Sample\n\nRegistry README.\n"_str).is_ok());
    ASSERT_TRUE(tree.add_text("src/lib.cppm"_str, "export module sample;\n"_str).is_ok());
    ASSERT_TRUE(tree.add_text("tools/generate"_str,
                              "#!/bin/sh\n"_str,
                              lito::source::SourceFileMode::Executable)
                    .is_ok());
    auto package = registry_package("sample"_str);
    auto version = registry_version("1.2.3"_str);
    auto first_path =
        PathBuf::from(owner.path()).join(PathBuf::from("first.tar.zst"_str).as_path());
    auto second_path =
        PathBuf::from(owner.path()).join(PathBuf::from("second.tar.zst"_str).as_path());
    auto first =
        lito::registry::PackageArchiveBuilder::build(tree, package, version, first_path.clone());
    ASSERT_TRUE(first.is_ok());
    auto second =
        lito::registry::PackageArchiveBuilder::build(tree, package, version, second_path.clone());
    ASSERT_TRUE(second.is_ok());
    EXPECT_EQ(first->archive.checksum.text(), second->archive.checksum.text());
    EXPECT_EQ(first->candidate.file_count, usize(4));
    ASSERT_TRUE(first->candidate.metadata.description.is_some());
    EXPECT_EQ(first->candidate.metadata.description->as_str(), "Registry metadata fixture"_str);
    ASSERT_TRUE(first->candidate.metadata.repository.is_some());
    EXPECT_EQ(first->candidate.metadata.repository->as_str(), "https://example.invalid/sample"_str);
    ASSERT_TRUE(first->candidate.metadata.documentation.is_some());
    EXPECT_EQ(first->candidate.metadata.documentation->as_str(),
              "https://docs.example.invalid/sample"_str);
    ASSERT_TRUE(first->candidate.metadata.readme.is_some());
    EXPECT_EQ(first->candidate.metadata.readme->path.as_str(), "README.md"_str);
    EXPECT_EQ(first->candidate.metadata.readme->contents.as_str(),
              "# Sample\n\nRegistry README.\n"_str);

    auto protocol = lito::registry::serialize_verified_publish_candidate(*first);
    auto json     = rstd::json::from_str(protocol.as_str()).unwrap();
    EXPECT_EQ(json["schema"_str].as_str().unwrap(),
              lito::registry::REGISTRY_INSPECTION_CANDIDATE_SCHEMA);
    EXPECT_EQ(json["archive"_str]["checksum"_str].as_str().unwrap(),
              first->archive.checksum.text().as_str());
    auto parsed = lito::registry::parse_verified_publish_candidate(protocol.as_str().as_bytes());
    ASSERT_TRUE(parsed.is_ok());
    EXPECT_EQ(parsed->package, package);
    EXPECT_EQ(parsed->version, version);
    EXPECT_EQ(parsed->archive.checksum, first->archive.checksum);
    EXPECT_TRUE(parsed->attribute_prefix.allow.is_none());
    EXPECT_TRUE(parsed->attribute_prefix.attributes.is_empty());
    ASSERT_TRUE(parsed->metadata.readme.is_some());
    EXPECT_EQ(parsed->metadata.readme->checksum, first->candidate.metadata.readme->checksum);

    auto rejects = [](const rstd::json::Value& value) {
        auto bytes = rstd::json::to_string(value);
        return lito::registry::parse_verified_publish_candidate(bytes.as_str().as_bytes()).is_err();
    };
    auto legacy = json.clone();
    legacy.as_object_mut().unwrap()->insert(
        "protocol"_Str, rstd::json::Value::String("lito.registry.inspect.v6"_Str));
    EXPECT_TRUE(rejects(legacy));
    auto missing = json.clone();
    missing.as_object_mut().unwrap()->remove("attribute_prefix"_str);
    EXPECT_TRUE(rejects(missing));
    constexpr ref<str> invalid[] = {
        R"({"attributes":[]})"_str,
        R"({"allow":null})"_str,
        R"({"allow":["z","a"],"attributes":[]})"_str,
        R"({"allow":["sample"],"attributes":[]})"_str,
        R"({"allow":[],"attributes":["ui::compose","ui::compose"]})"_str,
        R"({"allow":null,"attributes":["ui::compose","ui0::open"]})"_str,
        R"({"allow":null,"attributes":["Bad::compose"]})"_str,
        R"({"allow":null,"attributes":["ui::bad-name"]})"_str,
    };
    for (auto entry : invalid) {
        SCOPED_TRACE(entry);
        auto bad = json.clone();
        bad.as_object_mut().unwrap()->insert("attribute_prefix"_Str,
                                             rstd::json::from_str(entry).unwrap());
        EXPECT_TRUE(rejects(bad));
    }

    constexpr auto version_four_candidate =
        R"json({"schema":"lito.registry.verified-publish-candidate.v4"})json"_str;
    EXPECT_TRUE(lito::registry::parse_verified_publish_candidate(version_four_candidate.as_bytes())
                    .is_err());

    auto capabilities =
        rstd::json::from_str(lito::registry::registry_inspector_capabilities_json().as_str())
            .unwrap();
    EXPECT_EQ(capabilities["schema"_str].as_str().unwrap(),
              "lito.registry.inspector-capabilities.v7"_str);
}

TEST(RegistryArchive, PreservesAttributePrefixGrantsAndClaims) {
    auto temporary = rstd::test::TempDir::make();
    ASSERT_TRUE(temporary.is_ok());
    auto               owner   = rstd::move(temporary).unwrap();
    constexpr ref<str> lists[] = { R"(["z-preview", "a-widget"])"_str, "[]"_str };
    for (auto list : lists) {
        SCOPED_TRACE(list);
        auto tree     = lito::source::SourceTree::make();
        auto manifest = rstd::format(R"toml([package]
name = "sample"
version = "1.0.0"
[package.attribute-prefix]
allow = {}
[plugin]
module = "sample"
sources = ["plugin.cppm"]
attributes = ["ui::content", "ui::compose", "ui0::open"]
)toml",
                                     list);
        ASSERT_TRUE(tree.add_text("lito.toml"_str, manifest.as_str()).is_ok());
        ASSERT_TRUE(tree.add_text("plugin.cppm"_str, "export module sample;\n"_str).is_ok());
        auto clear   = list == "[]"_str;
        auto file    = PathBuf::from(clear ? "clear.tar.zst"_str : "allow.tar.zst"_str);
        auto archive = lito::registry::PackageArchiveBuilder::build(
            tree,
            registry_package("sample"_str),
            registry_version("1.0.0"_str),
            PathBuf::from(owner.path()).join(file.as_path()));
        ASSERT_TRUE(archive.is_ok());
        auto protocol = lito::registry::serialize_verified_publish_candidate(*archive);
        auto parsed =
            lito::registry::parse_verified_publish_candidate(protocol.as_str().as_bytes());
        ASSERT_TRUE(parsed.is_ok());
        const auto& prefix = parsed->attribute_prefix;
        ASSERT_TRUE(prefix.allow.is_some());
        if (clear) {
            EXPECT_TRUE(prefix.allow->is_empty());
        } else {
            ASSERT_EQ(prefix.allow->len(), usize(2));
            EXPECT_EQ((*prefix.allow)[usize {}].as_str(), "a-widget"_str);
            EXPECT_EQ((*prefix.allow)[usize(1)].as_str(), "z-preview"_str);
        }
        ASSERT_EQ(prefix.attributes.len(), usize(3));
        EXPECT_EQ(prefix.attributes[usize {}].as_str(), "ui0::open"_str);
        EXPECT_EQ(prefix.attributes[usize(1)].as_str(), "ui::compose"_str);
        EXPECT_EQ(prefix.attributes[usize(2)].as_str(), "ui::content"_str);
    }
}

TEST(RegistryArchive, PreservesPkgConfigAndCMakeDependencies) {
    auto temporary = rstd::test::TempDir::make();
    ASSERT_TRUE(temporary.is_ok());
    auto               owner   = rstd::move(temporary).unwrap();
    constexpr ref<str> cases[] = { ""_str, "false"_str, "true"_str };
    for (const auto condition : cases) {
        auto tree     = lito::source::SourceTree::make();
        auto manifest = R"toml([package]
name = "sample"
version = "1.2.3"

[lib]
name = "sample"
module = "sample"
archive = "sample"

[external-dependencies.pkg-config.curl]
module = "lito-test-uninstalled-libcurl"
version = ">= 8.0"
static = true
pub = true
condition = 'target.os == "linux"'
)toml"_Str;
        if (! condition.is_empty()) {
            manifest.push_str(rstd::format(R"toml(
[external-dependencies.cmake.curl]
package = "LitoTestUninstalledCURL"
components = ["Core"]
condition = "{}"
targets = [{{ name = "CURL::libcurl", pub = true, usage = "compile" }}]
)toml",
                                           condition)
                                  .as_str());
        }
        ASSERT_TRUE(tree.add_text("lito.toml"_str, manifest.as_str()).is_ok());
        ASSERT_TRUE(tree.add_text("src/lib.cppm"_str, "export module sample;\n"_str).is_ok());
        auto package = registry_package("sample"_str);
        auto version = registry_version("1.2.3"_str);
        auto archive = PathBuf::from(owner.path())
                           .join(PathBuf::from(rstd::format("{}.tar.zst",
                                                            condition.is_empty() ? "pkg-config"_str
                                                                                 : condition))
                                     .as_path());
        auto built   = lito::registry::PackageArchiveBuilder::build(
            tree, package, version, rstd::move(archive));
        ASSERT_TRUE(built.is_ok());
        auto receipt = lito::registry::serialize_verified_publish_candidate(*built);
        auto decoded =
            lito::registry::parse_verified_publish_candidate(receipt.as_str().as_bytes());
        ASSERT_TRUE(decoded.is_ok());
        ASSERT_EQ(decoded->externals.len(), condition.is_empty() ? usize(1) : usize(2));
        const auto& pkg = decoded->externals[decoded->externals.len() - usize(1)].declaration();
        EXPECT_EQ(pkg["kind"_str].as_str().unwrap(), "pkg-config"_str);
        EXPECT_EQ(pkg["module"_str].as_str().unwrap(), "lito-test-uninstalled-libcurl"_str);
        EXPECT_EQ(pkg["alias"_str].as_str().unwrap(), "curl"_str);
        EXPECT_EQ(pkg["static"_str].as_bool().unwrap(), true);
        EXPECT_EQ(pkg["condition"_str].as_str().unwrap(), "target.os == \"linux\""_str);
        if (! condition.is_empty()) {
            const auto& cmake = decoded->externals[usize()].declaration();
            EXPECT_EQ(cmake["kind"_str].as_str().unwrap(), "cmake"_str);
            EXPECT_EQ(cmake["condition"_str].as_str().unwrap(), condition);
        }
        const auto& dependencies = built->candidate.manifest.pkg_config_external_dependencies;
        ASSERT_EQ(dependencies.len(), usize(1));
        const auto& dependency = dependencies[usize {}];
        EXPECT_EQ(dependency.requirement.module.as_str(), "lito-test-uninstalled-libcurl"_str);
        ASSERT_TRUE(dependency.requirement.version.is_some());
        EXPECT_EQ(dependency.requirement.version->value.as_str(), "8.0"_str);
        EXPECT_EQ(dependency.requirement.mode, lito::dependency::PkgConfigQueryMode::Static);
        ASSERT_TRUE(dependency.condition.is_some());
        EXPECT_EQ(dependency.condition->source.as_str(), "target.os == \"linux\""_str);
        const auto& cmake_dependencies = built->candidate.manifest.cmake_external_dependencies;
        if (condition.is_empty()) {
            EXPECT_TRUE(cmake_dependencies.is_empty());
        } else {
            ASSERT_EQ(cmake_dependencies.len(), usize(1));
            const auto& cmake = cmake_dependencies[usize {}];
            EXPECT_EQ(cmake.package.as_str(), "LitoTestUninstalledCURL"_str);
            ASSERT_EQ(cmake.components.len(), usize(1));
            EXPECT_EQ(cmake.components[usize {}].as_str(), "Core"_str);
            ASSERT_TRUE(cmake.condition.is_some());
            EXPECT_EQ(cmake.condition->source.as_str(), condition);
            ASSERT_EQ(cmake.targets.len(), usize(1));
            EXPECT_EQ(cmake.targets[usize {}].name.as_str(), "CURL::libcurl"_str);
            EXPECT_EQ(cmake.targets[usize {}].consumption.usage,
                      lito::dependency::DependencyUsage::compile_only());
            EXPECT_TRUE(cmake.targets[usize {}].consumption.is_public);
        }
    }
}

TEST(RegistryArchive, RejectsIncompleteExternalInventories) {
    auto valid =
        rstd::json::from_str(
            R"json([{"kind":"pkg-config","alias":"curl","module":"libcurl","condition":null,"version":null,"static":false,"pub":false,"usage":["compile","link"]}])json"_str)
            .unwrap();
    EXPECT_TRUE(lito::registry::parse_registry_external_inventory(valid).is_ok());
    auto duplicate = valid.clone();
    duplicate.as_array_mut().unwrap()->push(valid.as_array()->get()[usize()].clone());
    EXPECT_TRUE(lito::registry::parse_registry_external_inventory(duplicate).is_err());
    auto unknown = valid.clone();
    (*unknown.as_array_mut().unwrap())[usize()].as_object_mut().unwrap()->insert(
        "probe"_Str, rstd::json::Value::Bool(true));
    EXPECT_TRUE(lito::registry::parse_registry_external_inventory(unknown).is_err());
    auto missing = rstd::json::from_str(
                       R"json([{"kind":"pkg-config","alias":"curl","module":"libcurl"}])json"_str)
                       .unwrap();
    EXPECT_TRUE(lito::registry::parse_registry_external_inventory(missing).is_err());
}

TEST(RegistryArchive, RejectsExternalInputsWithAStableCheckCode) {
    auto temporary = rstd::test::TempDir::make();
    ASSERT_TRUE(temporary.is_ok());
    auto owner = rstd::move(temporary).unwrap();
    auto tree  = lito::source::SourceTree::make();
    ASSERT_TRUE(tree.add_text("lito.toml"_str,
                              R"toml([package]
name = "sample"
version = "1.2.3"

[external-sources.vendor]
path = "vendor"

[lib]
name = "sample"
module = "sample"
archive = "sample"
)toml"_str)
                    .is_ok());
    ASSERT_TRUE(tree.add_text("src/lib.cppm"_str, "export module sample;\n"_str).is_ok());
    ASSERT_TRUE(tree.add_text("vendor/input.txt"_str, "external"_str).is_ok());
    auto package = registry_package("sample"_str);
    auto version = registry_version("1.2.3"_str);
    auto archive =
        PathBuf::from(owner.path()).join(PathBuf::from("external.tar.zst"_str).as_path());
    auto built =
        lito::registry::PackageArchiveBuilder::build(tree, package, version, archive.clone());
    ASSERT_TRUE(built.is_err());
    auto error = rstd::move(built).unwrap_err();
    EXPECT_EQ(error.code, lito::registry::RegistryArtifactFailureCode::ExternalInputsNotAllowed);
    auto failure =
        rstd::json::from_str(lito::registry::serialize_registry_inspection_failure(error).as_str());
    ASSERT_TRUE(failure.is_ok());
    EXPECT_EQ((*failure)["schema"_str].as_str().unwrap(),
              lito::registry::REGISTRY_INSPECTION_FAILURE_SCHEMA);
    EXPECT_EQ((*failure)["code"_str].as_str().unwrap(), "external_inputs_not_allowed"_str);
}

TEST(RegistryArchive, RejectsNpmDependencies) {
    auto temporary = rstd::test::TempDir::make();
    ASSERT_TRUE(temporary.is_ok());
    auto tree = lito::source::SourceTree::make();
    ASSERT_TRUE(tree.add_text("lito.toml"_str, R"toml([package]
name = "sample"
version = "1.2.3"
[lib]
name = "sample"
module = "sample"
archive = "sample"
[npm-dependencies]
"highlight.js" = "11.12.0"
)toml"_str)
                    .is_ok());
    ASSERT_TRUE(tree.add_text("src/lib.cppm"_str, "export module sample;\n"_str).is_ok());
    auto archive =
        PathBuf::from(temporary->path()).join(PathBuf::from("npm.tar.zst"_str).as_path());
    auto built = lito::registry::PackageArchiveBuilder::build(
        tree, registry_package("sample"_str), registry_version("1.2.3"_str), rstd::move(archive));
    ASSERT_TRUE(built.is_err());
    EXPECT_EQ(built.unwrap_err().code,
              lito::registry::RegistryArtifactFailureCode::ExternalInputsNotAllowed);
}

TEST(RegistryMetadata, RuntimeFeaturesSurviveSourceInspection) {
    auto tree = lito::source::SourceTree::make();
    ASSERT_TRUE(tree.add_text("lito.toml"_str, R"toml([package]
name = "sample"
version = "1.2.3"
[[bin]]
name = "sample"
sources = ["main.cpp"]
link-stdlib = false
[features.integration]
enables = ["renderer/extra"]
[runtime-dependencies.renderer]
version = "0.1"
features = ["bridge"]
default-features = false
)toml"_str)
                    .is_ok());
    ASSERT_TRUE(tree.add_text("main.cpp"_str, "int main() { return 0; }\n"_str).is_ok());
    auto inspected = lito::registry::inspect_registry_source_tree(
        tree, registry_package("sample"_str), registry_version("1.2.3"_str));
    if (inspected.is_err()) rstd::io::eprintln("{}", inspected.unwrap_err().message);
    ASSERT_TRUE(inspected.is_ok());
    ASSERT_EQ(inspected->dependencies.len(), usize(1));
    const auto& runtime = inspected->dependencies[usize {}];
    EXPECT_EQ(runtime.kind, lito::registry::RegistryDependencyKind::Runtime);
    ASSERT_EQ(runtime.features.len(), usize(1));
    EXPECT_EQ(runtime.features[usize {}], "bridge"_str);
    EXPECT_FALSE(runtime.default_features);
    EXPECT_TRUE(runtime.consumption.usage.uses_runtime());
    EXPECT_FALSE(runtime.consumption.usage.uses_library());
}
