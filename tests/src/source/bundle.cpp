#include <rstd/test/gtest.hpp>

import rstd;
import licrypto;
import lito.tools;
import rstd.test;
import lito.core;
import lito.system;
import lito.driver;
import lito.test.support;

using namespace rstd::prelude;
using namespace lito::system;
using namespace rstd::literals;
using namespace lito_test;
using PathBuf = rstd::path::PathBuf;

class SourceBundle : public ProjectFixture {};

TEST_F(SourceBundle, LayoutOwnsVersionedReadOnlyLookup) {
    auto directory = cache_root("source-bundle-layout"_str);
    auto identity  = lito::source::git_fetch_identity(
        "https://example.invalid/source.git"_str, "0123456789abcdef0123456789abcdef01234567"_str);
    auto payload = lito::source::SourceBundleLayout(directory.clone()).git(identity).unwrap();
    ASSERT_TRUE(rstd::fs::create_dir_all(payload.as_path()).is_ok());

    auto roots = Vec<PathBuf>::make();
    roots.push(directory.clone());
    auto located = lito::source::locate_source_bundle(roots, identity);
    ASSERT_TRUE(located.is_ok());
    ASSERT_TRUE(located->is_some());
    EXPECT_EQ((**located).as_path(), payload.as_path());

    auto unrelated = directory.join(PathBuf::from("git/source"_str).as_path());
    ASSERT_TRUE(rstd::fs::create_dir_all(unrelated.as_path()).is_ok());
    auto missing = lito::source::git_fetch_identity("https://example.invalid/other.git"_str,
                                                    "0123456789abcdef0123456789abcdef01234567"_str);
    auto absent  = lito::source::locate_source_bundle(roots, missing);
    ASSERT_TRUE(absent.is_ok());
    EXPECT_TRUE(absent->is_none());

    auto layout   = lito::source::SourceBundleLayout(directory.clone());
    auto manifest = PathBuf::from("rust/Cargo.toml"_str);
    auto cargo    = layout
                        .cargo("external-source-identity"_str,
                               manifest.as_path(),
                               "x86_64-unknown-linux-gnu"_str)
                        .unwrap();
    EXPECT_EQ(layout
                  .cargo_config("external-source-identity"_str,
                                manifest.as_path(),
                                "x86_64-unknown-linux-gnu"_str)
                  .unwrap()
                  .as_path(),
              cargo.join(PathBuf::from("config.toml"_str).as_path()).as_path());

    auto registry = lito::registry::RegistryPackageId {
        .registry = lito::registry::RegistryId::parse("https://registry.example/"_str).unwrap(),
        .name     = lito::registry::RegistryPackageName::parse("sample"_str).unwrap(),
    };
    auto registry_key = lito::registry::registry_key(registry.registry).unwrap();
    EXPECT_EQ(layout.registry_index(registry).unwrap().as_path(),
              directory.join(PathBuf::from("v1/registry/index"_str).as_path())
                  .join(PathBuf::from(registry_key.as_str()).as_path())
                  .join(PathBuf::from("sample.json"_str).as_path())
                  .as_path());

    auto pin = lito::registry::RegistryReleasePin {
        .release =
            lito::registry::RegistryReleaseId {
                .package = registry.clone(),
                .version = lito::registry::SemanticVersion::parse("1.2.3"_str).unwrap(),
            },
        .checksum = lito::registry::PackageChecksum::parse(
                        "1111111111111111222222222222222233333333333333334444444444444444"_str)
                        .unwrap(),
    };
    EXPECT_EQ(
        layout.registry_package(pin).as_path(),
        directory
            .join(PathBuf::from("v1/registry/source/sample-1.2.3-1111111111111111.tar.zst"_str)
                      .as_path())
            .as_path());

    auto patched = lito::source::acquired_git_fetch_identity(
        lito::source::AcquiredSource {
            .root     = directory.clone(),
            .identity = "path+../patched-source"_Str,
        },
        "https://example.invalid/source.git"_str);
    ASSERT_TRUE(patched.is_ok());
    EXPECT_TRUE(patched->is_none());
}

TEST_F(SourceBundle, OfflineArchiveAcquisitionUsesVerifiedBundleWithoutDownloadTool) {
    auto directory = cache_root("offline-archive-bundle"_str);
    auto contents  = "source bundle archive bytes"_str;
    auto url       = lito::parse::FetchUrl::parse("https://example.invalid/source.tar.gz"_str);
    ASSERT_TRUE(url.is_ok());
    auto digest   = licrypto::sha256_digest(contents).unwrap();
    auto identity = lito::source::archive_fetch_identity(url->clone(), digest.clone());
    auto payload  = lito::source::SourceBundleLayout(directory.clone()).archive(identity).unwrap();
    ASSERT_TRUE(rstd::fs::create_dir_all(payload.as_path().parent().unwrap()).is_ok());
    ASSERT_TRUE(rstd::fs::write_atomic(payload.as_path(), contents.as_bytes()).is_ok());

    auto roots = Vec<PathBuf>::make();
    roots.push(directory.clone());
    auto located = lito::source::locate_source_bundle(roots, identity);
    ASSERT_TRUE(located.is_ok());
    ASSERT_TRUE(located->is_some());

    auto environment =
        lito::system::ResolvedProcessEnvironment::resolve(lito::system::ProcessEnvironmentSpec {});
    ASSERT_TRUE(environment.is_ok());
    auto resolver = lito::tools::ToolResolver(*environment);
    auto requests = Vec<lito::tools::acquisition::VerifiedArchiveRequest>::make();
    requests.push(lito::tools::acquisition::VerifiedArchiveRequest {
        .label                = "archive bundle"_Str,
        .url                  = rstd::move(url).unwrap(),
        .sha256               = rstd::move(digest),
        .provided_source      = Some(rstd::move(located).unwrap().unwrap()),
        .download_requirement = lito::tools::external_source_tool_requirement(
            lito::tools::HostToolCapability::HttpDownload, "bundle-fixture"_str, "archive"_str),
    });
    auto acquired = lito::tools::acquisition::acquire_verified_files(
        rstd::move(requests), usize(1), resolver, *environment, true);
    ASSERT_TRUE(acquired.is_ok());
    ASSERT_EQ(acquired->len(), usize(1));
    EXPECT_EQ((*acquired)[usize {}].path.as_path(), payload.as_path());
}

TEST_F(SourceBundle, NpmArchiveVerifiesOriginalBytesAndSharesReadOnlyTreeOffline) {
    auto                     directory = cache_root("offline-npm-bundle"_str);
    auto                     data      = directory.join(PathBuf::from("data"_str).as_path());
    EnvironmentVariableGuard data_home("XDG_DATA_HOME"_str, data.as_path().to_str().unwrap());
    auto environment = ResolvedProcessEnvironment::resolve(ProcessEnvironmentSpec {});
    ASSERT_TRUE(environment.is_ok());
    auto resolver = lito::tools::ToolResolver(*environment);
    auto cmake    = resolver.resolve(PathBuf::from("cmake"_str).as_path(), "CMake executable"_str);
    ASSERT_TRUE(cmake.is_ok());
    auto package = directory.join(PathBuf::from("package"_str).as_path());
    ASSERT_TRUE(rstd::fs::create_dir_all(package.as_path()).is_ok());
    auto file     = package.join(PathBuf::from("package.json"_str).as_path());
    auto contents = R"({"name":"example","version":"1.0.0"})"_str;
    ASSERT_TRUE(rstd::fs::write(file.as_path(), contents.as_bytes()).is_ok());
    auto tar     = directory.join(PathBuf::from("pack.tgz"_str).as_path());
    auto command = rstd::process::Command::make(cmake->executable.as_path().as_os_str());
    command.arg("-E"_str)
        .arg("tar"_str)
        .arg("czf"_str)
        .arg(tar.as_path().as_os_str())
        .arg("package"_str)
        .current_dir(directory.as_path());
    auto status = command.status();
    ASSERT_TRUE(status.is_ok());
    ASSERT_TRUE(status->success());
    auto bytes = rstd::fs::read(tar.as_path()).unwrap();
    auto pin   = lito::npm::Pin {
        .name    = "example"_Str,
        .version = "1.0.0"_Str,
        .url     = lito::parse::FetchUrl::parse(
                       "https://registry.npmjs.org/example/-/example-1.0.0.tgz"_str)
                       .unwrap(),
        .sha512  = licrypto::sha512_digest(bytes.as_slice()).unwrap(),
    };
    auto offline =
        lito::source::PackageSourceConfig { .network = lito::source::NetworkPolicy::Offline };
    EXPECT_TRUE(lito::source::cache_npm_archive(pin, resolver, *environment, offline).is_err());
    auto bundle  = directory.join(PathBuf::from("bundle"_str).as_path());
    auto payload = lito::source::SourceBundleLayout(bundle.clone()).npm_archive(pin.sha512);
    ASSERT_TRUE(rstd::fs::create_dir_all(payload.as_path().parent().unwrap()).is_ok());
    auto provided = offline.clone();
    provided.source_bundles.push(bundle.clone());
    ASSERT_TRUE(rstd::fs::write(payload.as_path(), "wrong"_str.as_bytes()).is_ok());
    EXPECT_TRUE(lito::source::cache_npm_archive(pin, resolver, *environment, provided).is_err());
    ASSERT_TRUE(rstd::fs::write(payload.as_path(), bytes.as_slice()).is_ok());
    auto cached = lito::source::cache_npm_archive(pin, resolver, *environment, provided);
    ASSERT_TRUE(cached.is_ok());
    EXPECT_NE(cached->path.as_path(), payload.as_path());
    EXPECT_FALSE(
        rstd::fs::exists(data.join(PathBuf::from("lito/archives/trees"_str).as_path()).as_path())
            .unwrap());
    auto source = lito::source::materialize_npm_archive(pin, resolver, *environment, offline);
    ASSERT_TRUE(source.is_ok());
    auto actual = source->root.join(PathBuf::from("package.json"_str).as_path());
    EXPECT_EQ(rstd::fs::read_to_string(actual.as_path()).unwrap().as_str(), contents);
    EXPECT_TRUE(rstd::fs::metadata(actual.as_path()).unwrap().permissions().readonly());
    auto mirror = pin.clone();
    mirror.url =
        lito::parse::FetchUrl::parse("https://registry.npmjs.org/mirror/example.tgz"_str).unwrap();
    auto second = lito::source::materialize_npm_archive(mirror, resolver, *environment, offline);
    ASSERT_TRUE(second.is_ok());
    EXPECT_EQ(source->root.as_path(), second->root.as_path());
    EXPECT_EQ(source->identity.as_str(), second->identity.as_str());
    ASSERT_TRUE(rstd::fs::write(cached->path.as_path(), "corrupt"_str.as_bytes()).is_ok());
    EXPECT_TRUE(lito::source::cache_npm_archive(pin, resolver, *environment, offline).is_err());
    EXPECT_TRUE(lito::source::cache_npm_archive(pin, resolver, *environment, provided).is_ok());
    EXPECT_EQ(
        licrypto::sha512_digest(rstd::fs::read(payload.as_path()).unwrap().as_slice()).unwrap(),
        pin.sha512);
}

TEST_F(SourceBundle, OfflineGitResolutionUsesLockedAndExactCommitBundleWithoutFetch) {
    auto directory = cache_root("offline-git-bundle"_str);
    auto work      = directory.join(PathBuf::from("work"_str).as_path());
    ASSERT_TRUE(rstd::fs::create_dir_all(work.as_path()).is_ok());
    ASSERT_TRUE(git_succeeds(work.as_path(), "init"_str));
    ASSERT_TRUE(git_succeeds(work.as_path(), "config"_str, "user.name"_str, "Lito Test"_str));
    ASSERT_TRUE(
        git_succeeds(work.as_path(), "config"_str, "user.email"_str, "lito@example.invalid"_str));
    auto content = work.join(PathBuf::from("source.txt"_str).as_path());
    ASSERT_TRUE(rstd::fs::write(content.as_path(), "bundle\n"_str.as_bytes()).is_ok());
    ASSERT_TRUE(git_succeeds(work.as_path(), "add"_str, "source.txt"_str));
    ASSERT_TRUE(git_succeeds(work.as_path(),
                             "-c"_str,
                             "commit.gpgsign=false"_str,
                             "commit"_str,
                             "-m"_str,
                             "bundle"_str));
    auto commit = git_revision(work.as_path(), "HEAD"_str);
    ASSERT_TRUE(commit.is_some());
    auto url      = "https://example.invalid/bundle-only.git"_str;
    auto identity = lito::source::git_fetch_identity(url, commit->as_str());
    auto checkout = lito::source::SourceBundleLayout(directory.clone()).git(identity).unwrap();
    ASSERT_TRUE(rstd::fs::create_dir_all(checkout.as_path().parent().unwrap()).is_ok());
    ASSERT_TRUE(git_succeeds(directory.as_path(),
                             "clone"_str,
                             "--no-checkout"_str,
                             work.as_path().as_os_str(),
                             checkout.as_path().as_os_str()));
    ASSERT_TRUE(git_succeeds(checkout.as_path(), "checkout"_str, "--detach"_str, commit->as_str()));

    auto environment =
        lito::system::ResolvedProcessEnvironment::resolve(lito::system::ProcessEnvironmentSpec {});
    ASSERT_TRUE(environment.is_ok());
    auto resolver = lito::tools::ToolResolver(*environment);
    auto pins     = Vec<lito::source::GitSourcePin>::make();
    pins.push(lito::source::GitSourcePin {
        .git    = String::make(url),
        .commit = commit->clone(),
    });
    auto bundles = Vec<PathBuf>::make();
    bundles.push(directory.clone());
    auto events = FetchEventCapture { .expected_url = url };
    auto manager =
        lito::source::SourceManager(directory.as_path(),
                                    lito::source::SourceResolutionOptions {
                                        .locked      = true,
                                        .git_sources = rstd::move(pins),
                                        .sources =
                                            lito::source::PackageSourceConfig {
                                                .source_bundles = rstd::move(bundles),
                                                .network = lito::source::NetworkPolicy::Offline,
                                            },
                                    },
                                    resolver,
                                    *environment,
                                    lito::source::SourceEventSink {
                                        .context = rstd::addressof(events),
                                        .notify  = capture_source_fetch,
                                    });
    auto acquired = manager.acquire_external(lito::source::PackageSourceRequirement::Git(
                                                 String::make(url), lito::source::GitReference {}),
                                             directory.as_path());
    ASSERT_TRUE(acquired.is_ok());
    EXPECT_EQ(acquired->root.as_path(), checkout.as_path());
    EXPECT_EQ(events.count, usize {});
}
