#include <rstd/test/gtest.hpp>

import rstd;
import rstd.serde;
import rstd.toml;
import rstd.test;
import lito.core;
import lito.pack;
import lito.system;
import lito.tools.cmake;
import lito.toolchain;
import lito.driver;
import lito.test.support;

using namespace rstd::prelude;
using namespace lito::system;
using namespace rstd::literals;
using namespace lito_test;
using PathBuf = rstd::path::PathBuf;

class Manifest : public ProjectFixture {
protected:
    auto manifest(ref<str> name, ref<str> contents, ref<str> filename = "lito.toml"_str)
        -> lito::source::SourceTreeResult<lito::source::SourceMaterialization> {
        const ProjectFile files[] = {
            { filename, contents },
        };
        return materialize(name, files);
    }
};

TEST_F(Manifest, NpmDependenciesAcceptExactVersionsAndScopedNames) {
    auto project = manifest("npm-dependencies"_str, R"toml([package]
name = "app"
version = "0.1.0"
[[bin]]
name = "app"
sources = ["main.cpp"]
link-stdlib = false
[npm-dependencies]
"highlight.js" = "11.12.0"
"@scope/ui-kit" = "2.0.0-rc.1"
)toml"_str);
    ASSERT_TRUE(project.is_ok());
    auto loaded = lito::manifest::load_package_manifest(project->root.as_path());
    ASSERT_TRUE(loaded.is_ok());
    EXPECT_TRUE(loaded->dependencies.is_empty());
    ASSERT_EQ(loaded->npm_dependencies.len(), usize(2));
    EXPECT_EQ(loaded->npm_dependencies[usize {}].name.as_str(), "@scope/ui-kit"_str);
    EXPECT_EQ(loaded->npm_dependencies[usize {}].version.as_str(), "2.0.0-rc.1"_str);
    EXPECT_EQ(loaded->npm_dependencies[usize(1)].name.as_str(), "highlight.js"_str);
    EXPECT_EQ(loaded->npm_dependencies[usize(1)].version.as_str(), "11.12.0"_str);
}

TEST_F(Manifest, NpmDependenciesRejectInvalidNamesAndVersionRanges) {
    constexpr ref<str> invalid[] = {
        R"("@scope" = "1.0.0")"_str,
        R"("@scope/name/other" = "1.0.0")"_str,
        R"("@scope/.." = "1.0.0")"_str,
        R"("foo/bar" = "1.0.0")"_str,
        R"("foo%2fbar" = "1.0.0")"_str,
        R"("node_modules" = "1.0.0")"_str,
        R"("favicon.ico" = "1.0.0")"_str,
        R"(pkg = "^1.0.0")"_str,
        R"(pkg = "1.0.0-alpha.01")"_str,
        R"(pkg = "latest")"_str,
        R"(pkg = "1.0")"_str,
        R"(pkg = { version = "1.0.0" })"_str,
    };
    usize index {};
    for (auto entry : invalid) {
        auto contents = rstd::format(R"toml([package]
name = "app"
version = "0.1.0"
[[bin]]
name = "app"
sources = ["main.cpp"]
link-stdlib = false
[npm-dependencies]
{}
)toml",
                                     entry);
        auto name     = rstd::format("invalid-npm-{}", index++);
        auto project  = manifest(name.as_str(), contents.as_str());
        ASSERT_TRUE(project.is_ok());
        auto loaded = lito::manifest::load_package_manifest(project->root.as_path());
        ASSERT_TRUE(loaded.is_err());
        EXPECT_TRUE(
            error_chain_text(loaded.unwrap_err()).as_str().contains("npm-dependencies"_str));
    }
}

TEST_F(Manifest, LinkStdlibRequiresLinkOnlyDependency) {
    auto project = manifest("link-stdlib-usage"_str, R"toml([package]
name = "app"
version = "0.1.0"

[[bin]]
name = "app"
sources = ["main.cpp"]

[dependencies]
runtime = { version = "1.0", usage = ["compile", "link"], condition = "false && build.link-stdlib" }
)toml"_str);
    ASSERT_TRUE(project.is_ok());
    auto loaded = lito::manifest::load_package_manifest(project->root.as_path());
    ASSERT_TRUE(loaded.is_err());
    EXPECT_TRUE(error_chain_text(loaded.unwrap_err()).as_str().contains("build.link-stdlib"_str));
}

TEST_F(Manifest, TypedFieldSchemasRejectInvalidModesAndKeepPaths) {
    using Kind = rstd::serde::ErrorKind;
    struct Case {
        ref<str> input;
        Kind     kind;
        ref<str> path;
    };
    const Case cases[] = {
        { R"toml(bin = [{name="bin", resources=[], attach=[]}])toml"_str,
          Kind::UnknownField,
          "bin[0].attach"_str },
        { R"toml(test = [{name="test", resources=[]}])toml"_str,
          Kind::UnknownField,
          "test[0].resources"_str },
        { R"toml(bench = [{name="bench", host-tool=false}])toml"_str,
          Kind::UnknownField,
          "bench[0].host-tool"_str },
        { R"toml(bench = [{name="bench", attach=[{package="dep", sources=[]}]}])toml"_str,
          Kind::InvalidValue,
          "bench[0].attach[0].sources"_str },
        { R"toml(bench = [{name="bench", attach=[{sources=["access.cppm"]}]}])toml"_str,
          Kind::MissingField,
          "bench[0].attach[0].package"_str },
        { R"toml(bench = [{name="bench", attach=[{package="dep", sources=["access.cppm"], other=true}]}])toml"_str,
          Kind::UnknownField,
          "bench[0].attach[0].other"_str },
        { R"toml(plugin = {module="plugin", name="other"})toml"_str,
          Kind::UnknownField,
          "plugin.name"_str },
        { R"toml(plugin.outputs.info = {extension="json", version=1, path="file"})toml"_str,
          Kind::UnknownField,
          "plugin.outputs.info.path"_str },
        { R"toml(plugin.outputs.info = {extension="json"})toml"_str,
          Kind::MissingField,
          "plugin.outputs.info.version"_str },
        { R"toml(plugin.outputs.info = {version=1})toml"_str,
          Kind::MissingField,
          "plugin.outputs.info.extension"_str },
        { R"toml(pmacro.outputs.info = {extension="json", version=1})toml"_str,
          Kind::UnknownField,
          "pmacro.outputs"_str },
        { R"toml(pmacro = {module="pmacro", link-stdlib=false})toml"_str,
          Kind::UnknownField,
          "pmacro.link-stdlib"_str },
        { R"toml(bin = [{sources=["main.cpp"]}])toml"_str, Kind::MissingField, "bin[0].name"_str },
        { R"toml(bin = [{name="bin", link-stdlib="false"}])toml"_str,
          Kind::TypeMismatch,
          "bin[0].link-stdlib"_str },
        { R"toml(usage = {threads="false"})toml"_str, Kind::TypeMismatch, "usage.threads"_str },
        { R"toml(features.bridge = {enables=true})toml"_str,
          Kind::TypeMismatch,
          "features.bridge.enables"_str },
        { R"toml(features.bridge = {enables=[true]})toml"_str,
          Kind::TypeMismatch,
          "features.bridge.enables[0]"_str },
        { R"toml(usage = {private-include-directories=[{path="inc", other=true}]})toml"_str,
          Kind::UnknownField,
          "usage.private-include-directories[0].other"_str },
        { R"toml(when = [{condition="os == \"linux\""}])toml"_str,
          Kind::MissingField,
          "when[0].usage"_str },
        { R"toml(when = [{condition="os == \"linux\"", usage={threads=1}}])toml"_str,
          Kind::TypeMismatch,
          "when[0].usage.threads"_str },
        { R"toml(compile-test = {})toml"_str, Kind::MissingField, "compile-test.cases"_str },
        { R"toml(dependencies.dep = {workspace=true, path="../dep"})toml"_str,
          Kind::UnknownField,
          "dependencies.dep.path"_str },
        { R"toml(dev-dependencies.dep = {path="../dep", visibility="private"})toml"_str,
          Kind::UnknownField,
          "dev-dependencies.dep.visibility"_str },
        { R"toml(dev-dependencies.dep = "0.1.0")toml"_str,
          Kind::TypeMismatch,
          "dev-dependencies.dep"_str },
        { R"toml(runtime-dependencies.dep = "0.1.0")toml"_str,
          Kind::TypeMismatch,
          "runtime-dependencies.dep"_str },
        { R"toml(runtime-dependencies.dep = {path="../dep", pub=false})toml"_str,
          Kind::UnknownField,
          "runtime-dependencies.dep.pub"_str },
        { R"toml(runtime-dependencies.dep = {workspace=true, features=true})toml"_str,
          Kind::TypeMismatch,
          "runtime-dependencies.dep.features"_str },
        { R"toml(runtime-dependencies.dep = {path="../dep", features={ignored=true}})toml"_str,
          Kind::TypeMismatch,
          "runtime-dependencies.dep.features"_str },
        { R"toml(runtime-dependencies.dep = {path="../dep", default-features="ignored"})toml"_str,
          Kind::TypeMismatch,
          "runtime-dependencies.dep.default-features"_str },
        { R"toml(runtime-dependencies.dep = {workspace=true, usage="runtime"})toml"_str,
          Kind::UnknownField,
          "runtime-dependencies.dep.usage"_str },
        { R"toml(external-sources.dep = {workspace=true, git="https://example.invalid/repo"})toml"_str,
          Kind::UnknownField,
          "external-sources.dep.git"_str },
        { R"toml(external-sources.dep.archives.x86_64 = {archive="https://example.invalid/archive"})toml"_str,
          Kind::MissingField,
          "external-sources.dep.archives.x86_64.sha256"_str },
        { R"toml(external-dependencies.pkg-config.dep = {workspace=true, module="dep"})toml"_str,
          Kind::UnknownField,
          "external-dependencies.pkg-config.dep.module"_str },
        { R"toml(external-dependencies.pkg-config.dep = {static=false})toml"_str,
          Kind::MissingField,
          "external-dependencies.pkg-config.dep.module"_str },
        { R"toml(external-dependencies.cmake.dep = {workspace=true, targets=[{name="dep"}], components=[]})toml"_str,
          Kind::UnknownField,
          "external-dependencies.cmake.dep.components"_str },
        { R"toml(external-dependencies.cmake.dep = {package="dep", targets=[{name="dep", extra=true}]})toml"_str,
          Kind::UnknownField,
          "external-dependencies.cmake.dep.targets[0].extra"_str },
        { R"toml(external-dependencies.cargo.dep = {workspace=true, source="dep"})toml"_str,
          Kind::UnknownField,
          "external-dependencies.cargo.dep.source"_str },
        { R"toml(external-dependencies.cargo.dep = {source="dep"})toml"_str,
          Kind::MissingField,
          "external-dependencies.cargo.dep.package"_str },
        { R"toml(profile.release = {unknown=true})toml"_str,
          Kind::UnknownField,
          "profile.release.unknown"_str },
        { R"toml(profile.base = {opt-level=1})toml"_str,
          Kind::UnknownField,
          "profile.base.opt-level"_str },
        { R"toml(unexpected = {})toml"_str, Kind::UnknownField, "unexpected"_str },
        { R"toml(dependencies.dep = {workspace=false})toml"_str,
          Kind::InvalidValue,
          "dependencies.dep.workspace"_str },
        { R"toml(external-sources.dep = {workspace=false})toml"_str,
          Kind::InvalidValue,
          "external-sources.dep.workspace"_str },
    };
    auto case_index = usize {};
    for (const auto& item : cases) {
        SCOPED_TRACE(item.input);
        auto contents =
            rstd::format("package = {{name=\"schema\", version=\"0.1.0\"}}\nlib = "
                         "{{name=\"schema\", module=\"schema\", archive=\"schema\"}}\n{}\n",
                         item.input);
        auto project =
            manifest(rstd::format("schema-invalid-{}", case_index++).as_str(), contents.as_str());
        ASSERT_TRUE(project.is_ok());
        auto loaded = lito::manifest::load_manifest_document(project->root.as_path());
        ASSERT_TRUE(loaded.is_err());
        const auto& error = loaded.unwrap_err();
        ASSERT_TRUE(error.is_File());
        ASSERT_TRUE(error.as_File().source.cause.is_Schema());
        const auto& schema = error.as_File().source.cause.as_Schema().source;
        ASSERT_TRUE(schema.is_Data());
        const auto& data = schema.as_Data().source;
        EXPECT_EQ(data.kind(), item.kind);
        auto path = String::make();
        for (const auto& segment : data.path().segments()) {
            if (segment.kind() == rstd::serde::PathSegmentKind::Index) {
                path.push_str(rstd::format("[{}]", segment.index()).as_str());
            } else {
                if (! path.is_empty()) path.push_str("."_str);
                path.push_str(segment.name().unwrap());
            }
        }
        EXPECT_EQ(path.as_str(), item.path);
    }
}

TEST_F(Manifest, TypedWorkspaceSchemasKeepDefinitionRestrictions) {
    const ref<str> cases[] = {
        R"toml(dependencies.dep = {version="0.1.0", workspace=true})toml"_str,
        R"toml(dependencies.dep = {path="../dep", features=[]})toml"_str,
        R"toml(external-sources.dep = {workspace=true})toml"_str,
        R"toml(external-dependencies.pkg-config.dep = {module="dep", usage="link"})toml"_str,
        R"toml(external-dependencies.cmake.dep = {package="dep", targets=[]})toml"_str,
        R"toml(external-dependencies.cargo.dep = {package="dep", source="dep", features=[]})toml"_str,
        R"toml(npm-dependencies.dep = "1.0.0")toml"_str,
        R"toml([npm-dependencies]
dep = "1.0.0")toml"_str,
        R"toml(package = {version={workspace=true}})toml"_str,
        R"toml(default-members = [])toml"_str,
    };
    auto case_index = usize {};
    for (auto input : cases) {
        SCOPED_TRACE(input);
        auto contents =
            rstd::format("[workspace]\nname=\"schema\"\nmembers=[\"pkg\"]\n{}\n", input);
        auto project = manifest(rstd::format("workspace-schema-invalid-{}", case_index++).as_str(),
                                contents.as_str());
        ASSERT_TRUE(project.is_ok());
        EXPECT_TRUE(lito::manifest::load_manifest_document(project->root.as_path()).is_err());
    }
}

TEST_F(Manifest, WorkspacePathsPreserveOrderAndFirstFailure) {
    auto project = manifest("workspace-path-order"_str, R"toml([workspace]
name = "paths"
members = ["second", "first"]
default-members = ["first", "second"]
)toml"_str);
    ASSERT_TRUE(project.is_ok());
    auto loaded = lito::manifest::load_manifest_document(project->root.as_path());
    ASSERT_TRUE(loaded.is_ok());
    ASSERT_TRUE(loaded->workspace.is_some());
    const auto& workspace = *loaded->workspace;
    ASSERT_EQ(workspace.members.len(), usize(2));
    EXPECT_EQ(workspace.members[usize {}].as_path(), PathBuf::from("second"_str).as_path());
    EXPECT_EQ(workspace.members[usize(1)].as_path(), PathBuf::from("first"_str).as_path());
    ASSERT_EQ(workspace.default_members.len(), usize(2));
    EXPECT_EQ(workspace.default_members[usize {}].as_path(), PathBuf::from("first"_str).as_path());
    EXPECT_EQ(workspace.default_members[usize(1)].as_path(), PathBuf::from("second"_str).as_path());

    auto invalid_project = manifest("workspace-path-first-error"_str, R"toml([workspace]
name = "paths"
members = ["valid", "", "/invalid"]
)toml"_str);
    ASSERT_TRUE(invalid_project.is_ok());
    auto invalid = lito::manifest::load_manifest_document(invalid_project->root.as_path());
    ASSERT_TRUE(invalid.is_err());
    auto error = error_chain_text(rstd::move(invalid).unwrap_err());
    EXPECT_TRUE(error.as_str().contains("workspace.members must not be empty"_str));
    EXPECT_FALSE(error.as_str().contains("must be a relative path"_str));
}

TEST_F(Manifest, TypedSchemasPreserveExplicitFalseEmptyAndLegacyScalarUsage) {
    auto project = manifest("schema-presence"_str, R"toml(
[package]
name = "schema"
version = "0.1.0"
readme = false
[lib]
name = "schema"
module = "schema"
archive = "schema"
[dependencies.dep]
workspace = true
features = []
default-features = false
pub = false
[usage]
threads = false
[runtime-dependencies.runtime]
path = "../runtime"
features = []
default-features = false
[[when]]
condition = 'target.os == "linux"'
usage = {threads=false}
[external-dependencies.pkg-config.sys]
module = "sys"
visibility = "private"
usage = "compile"
[external-dependencies.cargo.rust]
source = "rust"
package = "rust"
visibility = "private"
usage = "link"
[external-sources.rust]
path = "../rust"
)toml"_str);
    ASSERT_TRUE(project.is_ok());
    auto package = lito::manifest::load_package_manifest(project->root.as_path());
    ASSERT_TRUE(package.is_ok()) << (package.is_err() ? rstd::format("{}", package.unwrap_err())
                                                      : String::make());
    EXPECT_EQ(package->readme.source, lito::manifest::PackageReadmeSource::Disabled);
    ASSERT_EQ(package->workspace_dependencies.len(), usize(1));
    const auto& dependency = package->workspace_dependencies[usize {}];
    ASSERT_TRUE(dependency.features.is_some());
    EXPECT_TRUE(dependency.features->is_empty());
    ASSERT_TRUE(dependency.default_features.is_some());
    EXPECT_FALSE(*dependency.default_features);
    ASSERT_TRUE(dependency.is_public.is_some());
    EXPECT_FALSE(*dependency.is_public);
    ASSERT_EQ(package->runtime_dependencies.len(), usize(1));
    const auto& runtime = package->runtime_dependencies[usize {}];
    ASSERT_TRUE(runtime.features.is_some());
    EXPECT_TRUE(runtime.features->is_empty());
    ASSERT_TRUE(runtime.default_features.is_some());
    EXPECT_FALSE(*runtime.default_features);
    ASSERT_EQ(package->conditions.len(), usize(1));
    EXPECT_TRUE(package->conditions[usize {}].usage.declares_threads);
    EXPECT_FALSE(package->conditions[usize {}].usage.values.threads);
}

TEST_F(Manifest, EmbeddedManifestKeepsSourceRootOwnedByItsSourceTree) {
    const ProjectFile files[] = {
        { "lito.toml"_str, R"toml(
[package]
name = "embedded"
version = "0.1.0"
source-root = {ignored = true}
readme = false
[lib]
name = "embedded"
module = "embedded"
archive = "embedded"
)toml"_str },
    };
    auto tree = source_tree(files);
    ASSERT_TRUE(tree.is_ok());
    auto embedded = lito::manifest::load_package_manifest_from_source_tree("embedded"_str, *tree);
    ASSERT_TRUE(embedded.is_ok());
    EXPECT_EQ(embedded->source_root.as_path(), embedded->root.as_path());
    auto project = materialize("local-source-root"_str, *tree);
    ASSERT_TRUE(project.is_ok());
    auto local = lito::manifest::load_package_manifest(project->root.as_path());
    ASSERT_TRUE(local.is_err());
    const auto& error = local.unwrap_err();
    ASSERT_TRUE(error.is_File());
    ASSERT_TRUE(error.as_File().source.cause.is_Schema());
    const auto& schema = error.as_File().source.cause.as_Schema().source;
    ASSERT_TRUE(schema.is_Data());
    EXPECT_EQ(schema.as_Data().source.kind(), rstd::serde::ErrorKind::TypeMismatch);
}

TEST_F(Manifest, PackageAndWorkspaceMetadataAreOwnedByManifest) {
    auto package_project = manifest("package-license"_str, R"toml([package]
name = "fixture-package-license"
version = "0.1.0"
license = "MIT OR Apache-2.0"
authors = ["Lito Authors <authors@example.invalid>", "Lito Contributors"]
description = "Manifest metadata fixture"
readme = false
repository = "https://example.invalid/fixture"
documentation = "https://docs.example.invalid/fixture"

[lib]
name = "fixture-package-license"
module = "fixture.package_license"
archive = "fixture-package-license"
)toml"_str);
    ASSERT_TRUE(package_project.is_ok());
    auto package = lito::manifest::load_package_manifest(package_project->root.as_path());
    ASSERT_TRUE(package.is_ok());
    EXPECT_EQ(package->license.source, lito::manifest::PackageLicenseSource::Explicit);
    ASSERT_TRUE(package->license.value.is_some());
    EXPECT_EQ(package->license.value->as_str(), "MIT OR Apache-2.0"_str);
    EXPECT_EQ(package->authors.source, lito::manifest::PackageAuthorsSource::Explicit);
    ASSERT_EQ(package->authors.values.len(), usize(2));
    EXPECT_EQ(package->authors.values[usize {}].as_str(),
              "Lito Authors <authors@example.invalid>"_str);
    EXPECT_EQ(package->authors.values[usize(1)].as_str(), "Lito Contributors"_str);
    EXPECT_EQ(package->description.source, lito::manifest::PackageMetadataSource::Explicit);
    ASSERT_TRUE(package->description.value.is_some());
    EXPECT_EQ(package->description.value->as_str(), "Manifest metadata fixture"_str);
    ASSERT_TRUE(package->repository.value.is_some());
    EXPECT_EQ(package->repository.value->as_str(), "https://example.invalid/fixture"_str);
    ASSERT_TRUE(package->documentation.value.is_some());
    EXPECT_EQ(package->documentation.value->as_str(), "https://docs.example.invalid/fixture"_str);
    EXPECT_EQ(package->readme.source, lito::manifest::PackageReadmeSource::Disabled);
    EXPECT_TRUE(package->readme.path.is_none());

    auto workspace_project = manifest("workspace-license"_str, R"toml([workspace]
name = "fixture-workspace-license"
members = ["package"]

[workspace.package]
version = "0.1.0"
license = "MIT OR Apache-2.0"
authors = ["Lito Authors <authors@example.invalid>"]
description = "Workspace metadata fixture"
readme = "README.md"
repository = "https://example.invalid/workspace"
documentation = "https://docs.example.invalid/workspace"
)toml"_str);
    ASSERT_TRUE(workspace_project.is_ok());
    auto workspace = lito::manifest::load_manifest_document(workspace_project->root.as_path());
    ASSERT_TRUE(workspace.is_ok());
    ASSERT_TRUE(workspace->workspace.is_some());
    ASSERT_TRUE(workspace->workspace->package.license.is_some());
    EXPECT_EQ(workspace->workspace->package.license->as_str(), "MIT OR Apache-2.0"_str);
    ASSERT_TRUE(workspace->workspace->package.authors.is_some());
    ASSERT_EQ(workspace->workspace->package.authors->len(), usize(1));
    EXPECT_EQ((*workspace->workspace->package.authors)[usize {}].as_str(),
              "Lito Authors <authors@example.invalid>"_str);
    ASSERT_TRUE(workspace->workspace->package.description.is_some());
    EXPECT_EQ(workspace->workspace->package.description->as_str(),
              "Workspace metadata fixture"_str);
    ASSERT_TRUE(workspace->workspace->package.repository.is_some());
    EXPECT_EQ(workspace->workspace->package.repository->as_str(),
              "https://example.invalid/workspace"_str);
    ASSERT_TRUE(workspace->workspace->package.documentation.is_some());
    EXPECT_EQ(workspace->workspace->package.documentation->as_str(),
              "https://docs.example.invalid/workspace"_str);
    ASSERT_TRUE(workspace->workspace->package.readme.is_some());
    EXPECT_TRUE(workspace->workspace->package.readme->enabled);
    EXPECT_EQ(workspace->workspace->package.readme->path.as_path(),
              workspace_project->root.join(PathBuf::from("README.md"_str).as_path()).as_path());
}

TEST_F(Manifest, WorkspaceMetadataResolvesBeforeStandalonePackaging) {
    const ProjectFile files[] = {
        { "lito.toml"_str, R"toml([workspace]
name = "fixture-workspace-metadata"
members = ["package"]

[workspace.package]
version = "1.2.3"
description = "Inherited package description"
readme = "README.md"
repository = "https://example.invalid/inherited"
documentation = "https://docs.example.invalid/inherited"
)toml"_str },
        { "README.md"_str, "# Inherited README\n"_str },
        { "package/lito.toml"_str, R"toml([package]
name = "fixture-inherited-metadata"
version.workspace = true
description.workspace = true
readme.workspace = true
repository.workspace = true
documentation.workspace = true

[lib]
name = "fixture-inherited-metadata"
module = "fixture.inherited_metadata"
archive = "fixture-inherited-metadata"
sources = ["src/lib.cppm"]
)toml"_str },
        { "package/src/lib.cppm"_str, "export module fixture.inherited_metadata;\n"_str },
    };
    auto project = materialize("workspace-metadata"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto document = lito::manifest::load_manifest_document(project->root.as_path());
    ASSERT_TRUE(document.is_ok());
    ASSERT_TRUE(document->workspace.is_some());
    auto catalog =
        lito::workspace::load_workspace_catalog(rstd::move(document->workspace).unwrap());
    ASSERT_TRUE(catalog.is_ok());
    auto package = catalog->package("fixture-inherited-metadata"_str);
    ASSERT_TRUE(package.is_some());
    ASSERT_TRUE((**package).description.value.is_some());
    EXPECT_EQ((**package).description.value->as_str(), "Inherited package description"_str);
    ASSERT_TRUE((**package).repository.value.is_some());
    EXPECT_EQ((**package).repository.value->as_str(), "https://example.invalid/inherited"_str);
    ASSERT_TRUE((**package).documentation.value.is_some());
    EXPECT_EQ((**package).documentation.value->as_str(),
              "https://docs.example.invalid/inherited"_str);
    EXPECT_EQ((**package).readme.source, lito::manifest::PackageReadmeSource::Workspace);
    ASSERT_TRUE((**package).readme.path.is_some());
    EXPECT_EQ((**package).readme.path->as_path(),
              project->root.join(PathBuf::from("README.md"_str).as_path()).as_path());
    ASSERT_TRUE((**package).readme.archive_path.is_some());
    EXPECT_EQ((**package).readme.archive_path->as_str(), "README.md"_str);

    auto file_set = lito::manifest::PackageFileSetResolver::resolve(**package);
    ASSERT_TRUE(file_set.is_ok());
    auto paths      = file_set->paths();
    auto has_readme = false;
    for (const auto& path : paths) {
        if (path.as_str() == "README.md"_str) has_readme = true;
    }
    EXPECT_TRUE(has_readme);

    auto standalone = lito::manifest::serialize_standalone_package_manifest(
        **package,
        lito::manifest::StandaloneManifestOptions {
            .owner_registry =
                lito::registry::RegistryId::parse("https://registry.example/"_str).unwrap(),
        });
    ASSERT_TRUE(standalone.is_ok());
    EXPECT_TRUE(standalone->as_str().contains("readme = \"README.md\""_str));
    EXPECT_FALSE(standalone->as_str().contains("workspace = true"_str));
}

TEST_F(Manifest, RegistryDependencyUsesDependencyName) {
    auto project = manifest("registry-dependency"_str, R"toml([package]
name = "fixture-registry-dependency"
version = "0.1.0"

[lib]
name = "fixture-registry-dependency"
module = "fixture.registry_dependency"
archive = "fixture-registry-dependency"

[dependencies.upstream-package]
version = "^1.4"
registry = "internal"
)toml"_str);
    ASSERT_TRUE(project.is_ok());
    auto loaded = lito::manifest::load_package_manifest(project->root.as_path());
    ASSERT_TRUE(loaded.is_ok());
    ASSERT_EQ(loaded->dependencies.len(), usize(1));
    const auto& dependency = loaded->dependencies[usize {}];
    EXPECT_EQ(dependency.name.as_str(), "upstream-package"_str);
    ASSERT_TRUE(dependency.source.resolution.is_Registry());
    ASSERT_TRUE(dependency.source.publication.is_some());
    const auto& source = dependency.source.resolution.as_Registry();
    ASSERT_TRUE(source.registry.is_some());
    EXPECT_EQ(source.registry->as_str(), "internal"_str);
    EXPECT_EQ(source.package.as_str(), "upstream-package"_str);
    auto matching = lito::registry::SemanticVersion::parse("1.9.0"_str);
    auto rejected = lito::registry::SemanticVersion::parse("2.0.0"_str);
    ASSERT_TRUE(matching.is_ok());
    ASSERT_TRUE(rejected.is_ok());
    EXPECT_TRUE(source.requirement.matches(*matching));
    EXPECT_FALSE(source.requirement.matches(*rejected));
}

TEST_F(Manifest, RegistryDependencyVersionShorthandMatchesTableDeclaration) {
    auto project = manifest("registry-dependency-version-shorthand"_str, R"toml([package]
name = "fixture-registry-dependency-version-shorthand"
version = "0.1.0"

[[bin]]
name = "fixture-registry-dependency-version-shorthand"
link-stdlib = false

[dependencies]
shorthand-package = "^1.4"
table-package = { version = "^1.4" }
)toml"_str);
    ASSERT_TRUE(project.is_ok());
    auto loaded = lito::manifest::load_package_manifest(project->root.as_path());
    ASSERT_TRUE(loaded.is_ok());
    ASSERT_EQ(loaded->dependencies.len(), usize(2));
    for (const auto& dependency : loaded->dependencies) {
        ASSERT_TRUE(dependency.source.resolution.is_Registry());
        ASSERT_TRUE(dependency.source.publication.is_some());
        const auto& source = dependency.source.resolution.as_Registry();
        EXPECT_TRUE(source.registry.is_none());
        EXPECT_EQ(source.package.as_str(), dependency.name.as_str());
        EXPECT_EQ(source.requirement.text(), "^1.4"_str);
        EXPECT_TRUE(dependency.usage.is_none());
        EXPECT_TRUE(dependency.is_public.is_none());
        EXPECT_TRUE(dependency.features.is_none());
        EXPECT_TRUE(dependency.default_features.is_none());
    }

    auto standalone = lito::manifest::serialize_standalone_package_manifest(
        *loaded,
        lito::manifest::StandaloneManifestOptions {
            .owner_registry =
                lito::registry::RegistryId::parse("https://registry.example/"_str).unwrap(),
        });
    ASSERT_TRUE(standalone.is_ok());
    EXPECT_TRUE(standalone->as_str().contains("[dependencies.shorthand-package]"_str));
    EXPECT_TRUE(standalone->as_str().contains("version = \"^1.4\""_str));
}

TEST_F(Manifest, RegistryDependencyVersionShorthandRejectsUnsupportedShapes) {
    constexpr ref<str> declarations[] = {
        "[dependencies]\ndependency = \"\"\n"_str,
        "[dependencies]\ndependency = 1\n"_str,
        "[dev-dependencies]\ndependency = \"0.1.0\"\n"_str,
        "[runtime-dependencies]\ndependency = \"0.1.0\"\n"_str,
    };
    auto index = usize {};
    for (auto declaration : declarations) {
        auto contents = rstd::format(R"toml([package]
name = "fixture-registry-dependency-version-shorthand-{}"
version = "0.1.0"

[[bin]]
name = "fixture-registry-dependency-version-shorthand-{}"
link-stdlib = false

{})toml",
                                     index,
                                     index,
                                     declaration);
        auto name     = rstd::format("registry-dependency-version-shorthand-invalid-{}", index);
        auto project  = manifest(name.as_str(), contents.as_str());
        ASSERT_TRUE(project.is_ok());
        auto loaded = lito::manifest::load_package_manifest(project->root.as_path());
        EXPECT_TRUE(loaded.is_err());
        ++index;
    }
}

TEST_F(Manifest, DependencyUsageNormalizesScalarAndArrayForms) {
    auto project = manifest("dependency-usage-facets"_str, R"toml([package]
name = "fixture-dependency-usage-facets"
version = "0.1.0"

[lib]
name = "fixture-dependency-usage-facets"
module = "fixture.dependency_usage_facets"
archive = "fixture-dependency-usage-facets"

[dependencies.combined]
version = "1.0.0"
usage = ["link", "compile"]

[dependencies.link-public]
version = "1.0.0"
usage = "link"
pub = true

[dependencies.scalar]
version = "1.0.0"
usage = "compile"

[dependencies.singleton]
version = "1.0.0"
usage = ["compile"]
)toml"_str);
    ASSERT_TRUE(project.is_ok());
    auto loaded = lito::manifest::load_package_manifest(project->root.as_path());
    ASSERT_TRUE(loaded.is_ok());
    ASSERT_EQ(loaded->dependencies.len(), usize(4));
    ASSERT_TRUE(loaded->dependencies[usize {}].usage.is_some());
    EXPECT_TRUE(loaded->dependencies[usize {}].usage->uses_compile());
    EXPECT_TRUE(loaded->dependencies[usize {}].usage->uses_link());
    ASSERT_TRUE(loaded->dependencies[usize(1)].is_public.is_some());
    EXPECT_TRUE(*loaded->dependencies[usize(1)].is_public);
    EXPECT_EQ(*loaded->dependencies[usize {}].usage,
              lito::dependency::DependencyUsage::compile_and_link());
    EXPECT_EQ(*loaded->dependencies[usize(2)].usage, *loaded->dependencies[usize(3)].usage);

    auto standalone = lito::manifest::serialize_standalone_package_manifest(
        *loaded,
        lito::manifest::StandaloneManifestOptions {
            .owner_registry =
                lito::registry::RegistryId::parse("https://registry.example/"_str).unwrap(),
        });
    ASSERT_TRUE(standalone.is_ok());
    EXPECT_TRUE(standalone->as_str().contains("usage = \"compile\""_str));
    EXPECT_TRUE(standalone->as_str().contains("usage = \"link\""_str));
    EXPECT_TRUE(standalone->as_str().contains("pub = true"_str));
    EXPECT_FALSE(standalone->as_str().contains("visibility"_str));
    EXPECT_FALSE(standalone->as_str().contains("usage = [\"compile\", \"link\"]"_str));
}

TEST_F(Manifest, LegacyNormalDependencyInputIsNormalizedAtTheManifestBoundary) {
    auto project = manifest("legacy-dependency-visibility"_str, R"toml([package]
name = "fixture-legacy-dependency-visibility"
version = "0.1.0"

[lib]
name = "fixture-legacy-dependency-visibility"
module = "fixture.legacy_dependency_visibility"
archive = "fixture-legacy-dependency-visibility"

[dependencies.public-dependency]
version = "1.0.0"
visibility = "public"

[dependencies.private-dependency]
version = "1.0.0"
visibility = "private"

[dependencies.link-dependency]
version = "1.0.0"
visibility = "link"
)toml"_str);
    ASSERT_TRUE(project.is_ok());
    auto loaded = lito::manifest::load_package_manifest(project->root.as_path());
    ASSERT_TRUE(loaded.is_ok());
    ASSERT_EQ(loaded->dependencies.len(), usize(3));
    const auto find = [&](ref<str> name) -> const lito::manifest::DeclaredDependency* {
        for (const auto& dependency : loaded->dependencies) {
            if (dependency.name == name) return &dependency;
        }
        return nullptr;
    };
    const auto* public_dependency  = find("public-dependency"_str);
    const auto* private_dependency = find("private-dependency"_str);
    const auto* link_dependency    = find("link-dependency"_str);
    ASSERT_NE(public_dependency, nullptr);
    ASSERT_NE(private_dependency, nullptr);
    ASSERT_NE(link_dependency, nullptr);
    ASSERT_TRUE(public_dependency->is_public.is_some());
    EXPECT_TRUE(*public_dependency->is_public);
    EXPECT_TRUE(public_dependency->usage.is_none());
    ASSERT_TRUE(private_dependency->is_public.is_some());
    EXPECT_FALSE(*private_dependency->is_public);
    EXPECT_TRUE(private_dependency->usage.is_none());
    ASSERT_TRUE(link_dependency->is_public.is_some());
    EXPECT_FALSE(*link_dependency->is_public);
    ASSERT_TRUE(link_dependency->usage.is_some());
    EXPECT_FALSE(link_dependency->usage->uses_compile());
    EXPECT_TRUE(link_dependency->usage->uses_link());
}

TEST_F(Manifest, DependencyUsageRejectsInvalidAndMixedShapes) {
    constexpr ref<str> declarations[] = {
        "usage = \"\""_str,
        "usage = []"_str,
        "usage = [\"compile\", \"compile\"]"_str,
        "usage = [\"compile\", \"unknown\"]"_str,
        "usage = [\"tool\", \"runtime\"]"_str,
        "usage = [\"tool\", \"tool\"]"_str,
        "usage = \"tool\"\npub = true"_str,
        "usage = 1"_str,
        "visibility = \"public\"\npub = true"_str,
        "visibility = \"link\"\nusage = [\"link\"]"_str,
    };
    auto index = usize {};
    for (const auto declaration : declarations) {
        auto contents = rstd::format(R"toml([package]
name = "fixture-invalid-dependency-usage"
version = "0.1.0"
[lib]
name = "fixture-invalid-dependency-usage"
module = "fixture.invalid_dependency_usage"
archive = "fixture-invalid-dependency-usage"
[dependencies.fixture]
version = "1.0.0"
{}
)toml",
                                     declaration);
        auto project  = manifest(rstd::format("invalid-dependency-usage-{}", index).as_str(),
                                 contents.as_str());
        ASSERT_TRUE(project.is_ok());
        auto loaded = lito::manifest::load_package_manifest(project->root.as_path());
        EXPECT_TRUE(loaded.is_err());
        ++index;
    }
}

TEST_F(Manifest, ToolDependencyUsageSurvivesStandaloneSerialization) {
    auto project = manifest("tool-dependency-usage"_str, R"toml([package]
name = "fixture-tool-dependency-usage"
version = "0.1.0"
[lib]
name = "fixture-tool-dependency-usage"
module = "fixture.tool_usage"
archive = "fixture-tool-dependency-usage"
[dependencies.scalar]
version = "1.0.0"
usage = "tool"
[dependencies.singleton]
version = "1.0.0"
usage = ["tool"]
[dev-dependencies.development]
version = "1.0.0"
usage = "tool"
)toml"_str);
    ASSERT_TRUE(project.is_ok());
    auto loaded = lito::manifest::load_package_manifest(project->root.as_path());
    ASSERT_TRUE(loaded.is_ok());
    ASSERT_EQ(loaded->dependencies.len(), usize(2));
    ASSERT_EQ(loaded->dev_dependencies.len(), usize(1));
    EXPECT_EQ(*loaded->dependencies[usize {}].usage, *loaded->dependencies[usize(1)].usage);
    auto serialized = lito::manifest::serialize_standalone_package_manifest(
        *loaded,
        lito::manifest::StandaloneManifestOptions {
            .owner_registry =
                lito::registry::RegistryId::parse("https://registry.example/"_str).unwrap(),
        });
    ASSERT_TRUE(serialized.is_ok());
    auto roundtrip = manifest("tool-dependency-roundtrip"_str, serialized->as_str());
    ASSERT_TRUE(roundtrip.is_ok());
    auto restored = lito::manifest::load_package_manifest(roundtrip->root.as_path());
    ASSERT_TRUE(restored.is_ok());
    for (const auto& dependency : restored->dependencies) {
        ASSERT_TRUE(dependency.usage.is_some());
        EXPECT_TRUE(dependency.usage->uses_tool());
        EXPECT_FALSE(dependency.usage->uses_compile());
        EXPECT_FALSE(dependency.usage->uses_link());
    }
    ASSERT_EQ(restored->dev_dependencies.len(), usize(1));
    EXPECT_TRUE(restored->dev_dependencies[usize {}].usage->uses_tool());
}

TEST_F(Manifest, CombinedToolUsagePreservesLibraryFacetsAndVisibility) {
    constexpr ref<str> usages[] = {
        "[\"compile\", \"tool\"]"_str,
        "[\"link\", \"tool\"]"_str,
        "[\"tool\", \"link\", \"compile\"]"_str,
    };
    auto index = usize {};
    for (auto usage : usages) {
        auto contents = rstd::format(R"toml([package]
name = "combined-tool"
version = "0.1.0"
[lib]
name = "combined-tool"
module = "combined.tool"
archive = "combined.tool"
[dependencies.generator]
version = "1.0.0"
usage = {}
pub = true
[dev-dependencies.helper]
version = "1.0.0"
usage = {}
)toml",
                                     usage,
                                     usage);
        auto name     = rstd::format("combined-tool-{}", index++);
        auto project  = manifest(name.as_str(), contents.as_str());
        ASSERT_TRUE(project.is_ok());
        auto loaded = lito::manifest::load_package_manifest(project->root.as_path());
        ASSERT_TRUE(loaded.is_ok());
        auto serialized = lito::manifest::serialize_standalone_package_manifest(
            *loaded,
            lito::manifest::StandaloneManifestOptions {
                .owner_registry =
                    lito::registry::RegistryId::parse("https://registry.example/"_str).unwrap(),
            });
        ASSERT_TRUE(serialized.is_ok());
        auto roundtrip =
            manifest(rstd::format("{}-roundtrip", name).as_str(), serialized->as_str());
        ASSERT_TRUE(roundtrip.is_ok());
        auto restored = lito::manifest::load_package_manifest(roundtrip->root.as_path());
        ASSERT_TRUE(restored.is_ok());
        const auto& edge = restored->dependencies[usize {}];
        ASSERT_TRUE(edge.usage.is_some());
        EXPECT_TRUE(edge.usage->uses_tool());
        EXPECT_EQ(edge.usage->uses_compile(), usage.contains("compile"_str));
        EXPECT_EQ(edge.usage->uses_link(), usage.contains("link"_str));
        ASSERT_TRUE(edge.is_public.is_some());
        EXPECT_TRUE(*edge.is_public);
        EXPECT_EQ(*edge.usage, *restored->dev_dependencies[usize {}].usage);
    }
}

TEST_F(Manifest, PublicDependenciesRequireALibraryConsumer) {
    struct InvalidCase {
        ref<str> name;
        ref<str> declaration;
    };
    constexpr InvalidCase cases[] = {
        { "package"_str, R"toml([dependencies.helper]
version = "1.0.0"
pub = true
)toml"_str },
        { "pkg-config"_str, R"toml([external-dependencies.pkg-config.helper]
module = "helper"
pub = true
)toml"_str },
        { "cmake"_str, R"toml([external-dependencies.cmake.helper]
package = "Helper"
targets = [{ name = "Helper::Helper", pub = true }]
)toml"_str },
        { "cargo"_str, R"toml([external-sources.rust]
path = "rust"

[external-dependencies.cargo.helper]
source = "rust"
package = "helper"
pub = true
)toml"_str },
    };
    for (const auto& item : cases) {
        auto contents = rstd::format(R"toml([package]
name = "fixture-public-dependency-without-library"
version = "0.1.0"

[[bin]]
name = "fixture-public-dependency-without-library"
link-stdlib = false

{}
)toml",
                                     item.declaration);
        auto project =
            manifest(rstd::format("public-dependency-without-library-{}", item.name).as_str(),
                     contents.as_str());
        ASSERT_TRUE(project.is_ok());
        auto loaded = lito::manifest::load_package_manifest(project->root.as_path());
        ASSERT_TRUE(loaded.is_err());
        EXPECT_TRUE(error_chain_text(rstd::move(loaded).unwrap_err())
                        .as_str()
                        .contains("requires the consuming package to have a library target"_str));
    }
}

TEST_F(Manifest, LocalDependencyCarriesAnIndependentRegistryRequirement) {
    auto project = manifest("local-registry-dependency"_str, R"toml([package]
name = "fixture-local-registry-dependency"
version = "0.1.0"

[lib]
name = "fixture-local-registry-dependency"
module = "fixture.local_registry_dependency"
archive = "fixture-local-registry-dependency"

[dependencies.upstream-package]
path = "vendor/upstream"
version = "^1.4"
registry = "internal"

[dependencies.git-package]
git = "https://example.invalid/git-package.git"
tag = "v2.0.0"
version = "2.0.0"
)toml"_str);
    ASSERT_TRUE(project.is_ok());
    auto loaded = lito::manifest::load_package_manifest(project->root.as_path());
    ASSERT_TRUE(loaded.is_ok());
    ASSERT_EQ(loaded->dependencies.len(), usize(2));
    const auto& dependency = loaded->dependencies[usize(1)];
    ASSERT_TRUE(dependency.source.resolution.is_Path());
    EXPECT_EQ(dependency.source.resolution.as_Path().path.as_path().to_str().unwrap(),
              "vendor/upstream"_str);
    ASSERT_TRUE(dependency.source.publication.is_some());
    EXPECT_EQ(dependency.source.publication->registry->as_str(), "internal"_str);
    EXPECT_EQ(dependency.source.publication->package.as_str(), "upstream-package"_str);
    EXPECT_EQ(dependency.source.publication->requirement.text(), "^1.4"_str);
    const auto& git = loaded->dependencies[usize {}];
    ASSERT_TRUE(git.source.resolution.is_Git());
    EXPECT_EQ(git.source.resolution.as_Git().reference.kind, lito::source::GitReferenceKind::Tag);
    ASSERT_TRUE(git.source.publication.is_some());
    EXPECT_EQ(git.source.publication->requirement.text(), "2.0.0"_str);
}

TEST_F(Manifest, PackageDependencySourceCombinationsAreValidated) {
    constexpr ref<str> invalid_dependencies[] = {
        "path = \"dependency\"\ngit = \"https://example.invalid/dependency.git\""_str,
        "builtin = \"dependency\"\nversion = \"0.1.0\""_str,
        "path = \"dependency\"\nregistry = \"litocpp\""_str,
    };
    auto index = usize {};
    for (auto declaration : invalid_dependencies) {
        auto contents = rstd::format(R"toml([package]
name = "fixture-invalid-package-dependency-{}"
version = "0.1.0"

[[bin]]
name = "fixture-invalid-package-dependency-{}"
link-stdlib = false

[dependencies.dependency]
{}
)toml",
                                     index,
                                     index,
                                     declaration);
        auto fixture  = rstd::format("invalid-package-dependency-{}", index);
        auto project  = manifest(fixture.as_str(), contents.as_str());
        ASSERT_TRUE(project.is_ok());
        auto loaded = lito::manifest::load_package_manifest(project->root.as_path());
        ASSERT_TRUE(loaded.is_err());
        ++index;
    }
}

TEST_F(Manifest, StandalonePackageExpandsPublishMetadataAndRegistryAliases) {
    auto project = manifest("standalone-publish"_str, R"toml([package]
name = "fixture-standalone-publish"
version = "1.2.3"
license = "MIT"
authors = ["Lito Authors"]

[package.publish]
include = ["src/**", "LICENSE"]
exclude = ["src/generated/**"]

[lib]
name = "fixture-standalone-publish"
module = "fixture.standalone_publish"
archive = "fixture-standalone-publish"

[dependencies.same-registry]
version = "^2.0"
registry = "litocpp"
pub = true

[dependencies.local-versioned]
path = "vendor/local-versioned"
version = "1.2.0"

[dev-dependencies.other-registry]
version = "~3.1"
registry = "community"
usage = "compile"

[dev-dependencies.local-only]
path = "vendor/local-only"

[dev-dependencies.git-versioned]
git = "https://example.invalid/git-versioned.git"
rev = "v4"
version = "4.0.0"

[dev-dependencies.builtin-only]
builtin = "example"
)toml"_str);
    ASSERT_TRUE(project.is_ok());
    auto loaded = lito::manifest::load_package_manifest(project->root.as_path());
    ASSERT_TRUE(loaded.is_ok());
    ASSERT_TRUE(loaded->publish.include.is_some());
    ASSERT_EQ(loaded->publish.include->len(), usize(2));
    ASSERT_EQ(loaded->publish.exclude.len(), usize(1));

    auto primary   = lito::registry::RegistryId::parse("https://registry.example/"_str).unwrap();
    auto community = lito::registry::RegistryId::parse("https://community.example/"_str).unwrap();
    auto aliases   = Vec<lito::manifest::StandaloneRegistryAlias>::make();
    aliases.push(lito::manifest::StandaloneRegistryAlias {
        .name     = "litocpp"_Str,
        .identity = rstd::move(primary),
    });
    aliases.push(lito::manifest::StandaloneRegistryAlias {
        .name     = "community"_Str,
        .identity = rstd::move(community),
    });
    auto serialized = lito::manifest::serialize_standalone_package_manifest(
        *loaded,
        lito::manifest::StandaloneManifestOptions {
            .owner_registry =
                lito::registry::RegistryId::parse("https://registry.example/"_str).unwrap(),
            .registry_aliases = rstd::move(aliases),
        });
    ASSERT_TRUE(serialized.is_ok());
    EXPECT_TRUE(serialized->as_str().contains("[dependencies.same-registry]"_str));
    EXPECT_TRUE(serialized->as_str().contains("[dependencies.local-versioned]"_str));
    EXPECT_TRUE(serialized->as_str().contains("version = \"1.2.0\""_str));
    EXPECT_FALSE(serialized->as_str().contains("vendor/local-versioned"_str));
    EXPECT_FALSE(serialized->as_str().contains("local-only"_str));
    EXPECT_TRUE(serialized->as_str().contains("[dev-dependencies.git-versioned]"_str));
    EXPECT_TRUE(serialized->as_str().contains("usage = \"compile\""_str));
    EXPECT_FALSE(serialized->as_str().contains("example.invalid/git-versioned"_str));
    EXPECT_FALSE(serialized->as_str().contains("builtin-only"_str));
    EXPECT_FALSE(serialized->as_str().contains("registry = \"https://registry.example/\""_str));
    EXPECT_TRUE(serialized->as_str().contains("registry = \"https://community.example/\""_str));

    auto parsed = rstd::toml::from_str(serialized->as_str());
    ASSERT_TRUE(parsed.is_ok());
}

TEST_F(Manifest, StandalonePackageRejectsVersionlessNormalLocalDependency) {
    auto project = manifest("standalone-versionless-normal"_str, R"toml([package]
name = "fixture-standalone-versionless-normal"
version = "0.1.0"

[lib]
name = "fixture-standalone-versionless-normal"
module = "fixture.standalone_versionless_normal"
archive = "fixture-standalone-versionless-normal"

[dependencies.local-only]
path = "vendor/local-only"
)toml"_str);
    ASSERT_TRUE(project.is_ok());
    auto loaded = lito::manifest::load_package_manifest(project->root.as_path());
    ASSERT_TRUE(loaded.is_ok());
    auto serialized = lito::manifest::serialize_standalone_package_manifest(
        *loaded,
        lito::manifest::StandaloneManifestOptions {
            .owner_registry =
                lito::registry::RegistryId::parse("https://registry.example/"_str).unwrap(),
        });
    ASSERT_TRUE(serialized.is_err());
    auto error = rstd::move(serialized).unwrap_err();
    EXPECT_TRUE(error_chain_text(error).as_str().contains("must declare a Registry version"_str));
}

TEST_F(Manifest, PackageFileSetAppliesPortablePatternsAndFixedExcludes) {
    const ProjectFile files[] = {
        { "lito.toml"_str, R"toml([package]
name = "fixture-file-set"
version = "1.0.0"

[package.publish]
include = ["src/**", "LICENSE"]
exclude = ["src/generated/**"]

[lib]
name = "fixture-file-set"
module = "fixture.file_set"
archive = "fixture-file-set"
sources = ["src/lib.cppm"]
)toml"_str },
        { "src/lib.cppm"_str, "export module fixture.file_set;\n"_str },
        { "src/generated/unused.cpp"_str, "int unused;\n"_str },
        { "LICENSE"_str, "fixture license\n"_str },
        { ".git/config"_str, "ignored\n"_str },
        { "notes.txt"_str, "not selected\n"_str },
    };
    auto project = materialize("package-file-set"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto loaded = lito::manifest::load_package_manifest(project->root.as_path());
    ASSERT_TRUE(loaded.is_ok());
    auto resolved = lito::manifest::PackageFileSetResolver::resolve(*loaded);
    ASSERT_TRUE(resolved.is_ok());
    auto paths = resolved->paths();
    ASSERT_EQ(paths.len(), usize(3));
    EXPECT_EQ(paths[usize {}].as_str(), "LICENSE"_str);
    EXPECT_EQ(paths[usize(1)].as_str(), "lito.toml"_str);
    EXPECT_EQ(paths[usize(2)].as_str(), "src/lib.cppm"_str);
}

TEST_F(Manifest, PackageFileSetRejectsPatternsCrossingNestedPackages) {
    const ProjectFile files[] = {
        { "lito.toml"_str, R"toml([package]
name = "fixture-nested-file-set"
version = "1.0.0"

[package.publish]
include = ["**"]

[lib]
name = "fixture-nested-file-set"
module = "fixture.nested_file_set"
archive = "fixture-nested-file-set"
sources = ["src/lib.cppm"]
)toml"_str },
        { "src/lib.cppm"_str, "export module fixture.nested_file_set;\n"_str },
        { "vendor/lito.toml"_str, R"toml([package]
name = "nested"
version = "1.0.0"

[lib]
name = "nested"
module = "nested"
archive = "nested"
)toml"_str },
        { "vendor/src/lib.cppm"_str, "export module nested;\n"_str },
    };
    auto project = materialize("nested-package-file-set"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto loaded = lito::manifest::load_package_manifest(project->root.as_path());
    ASSERT_TRUE(loaded.is_ok());
    auto resolved = lito::manifest::PackageFileSetResolver::resolve(*loaded);
    ASSERT_TRUE(resolved.is_err());
    EXPECT_TRUE(resolved.unwrap_err().message.as_str().contains("nested package root"_str));
}

TEST_F(Manifest, PackageFileSetRequiresDeclaredSourcesToBeSelected) {
    auto project = manifest("missing-published-source"_str, R"toml([package]
name = "fixture-missing-published-source"
version = "1.0.0"

[package.publish]
include = ["LICENSE"]

[lib]
name = "fixture-missing-published-source"
module = "fixture.missing_published_source"
archive = "fixture-missing-published-source"
sources = ["src/lib.cppm"]
)toml"_str);
    ASSERT_TRUE(project.is_ok());
    auto license = project->root.join(PathBuf::from("LICENSE"_str).as_path());
    ASSERT_TRUE(rstd::fs::write(license.as_path(), "license\n"_str.as_bytes()).is_ok());
    auto source_directory = project->root.join(PathBuf::from("src"_str).as_path());
    ASSERT_TRUE(rstd::fs::create_dir(source_directory.as_path()).is_ok());
    auto source = source_directory.join(PathBuf::from("lib.cppm"_str).as_path());
    ASSERT_TRUE(
        rstd::fs::write(source.as_path(), "export module fixture;\n"_str.as_bytes()).is_ok());
    auto loaded = lito::manifest::load_package_manifest(project->root.as_path());
    ASSERT_TRUE(loaded.is_ok());
    auto resolved = lito::manifest::PackageFileSetResolver::resolve(*loaded);
    ASSERT_TRUE(resolved.is_err());
    EXPECT_TRUE(resolved.unwrap_err().message.as_str().contains("target source"_str));
}

TEST_F(Manifest, PackPackageBuildsAndReinspectsStandaloneArchive) {
    const ProjectFile files[] = {
        { "lito.toml"_str, R"toml([package]
name = "fixture-pack-package"
version = "1.2.3"

[lib]
name = "fixture-pack-package"
module = "fixture.pack_package"
archive = "fixture-pack-package"
sources = ["src/lib.cppm"]
)toml"_str },
        { "src/lib.cppm"_str, "export module fixture.pack_package;\n"_str },
    };
    auto project = materialize("pack-package"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto output = build_root("pack-package"_str)
                      .join(PathBuf::from("fixture-pack-package-1.2.3.tar.zst"_str).as_path());
    auto packed = lito::pack_package(lito::PackPackageRequest {
        .root   = project->root.clone(),
        .output = Some(output.clone()),
        .registry =
            lito::PackageRegistryContext {
                .owner =
                    lito::registry::RegistryId::parse("https://registry.example/"_str).unwrap(),
            },
    });
    ASSERT_TRUE(packed.is_ok());
    ASSERT_TRUE(packed->artifact.is_some());
    EXPECT_EQ(packed->files.len(), usize(2));
    EXPECT_TRUE(rstd::fs::exists(output.as_path()).unwrap());
    EXPECT_EQ(packed->artifact->candidate.manifest.name.as_str(), "fixture-pack-package"_str);
    EXPECT_EQ(packed->artifact->candidate.version.text(), "1.2.3"_str);
}

TEST_F(Manifest, PackPackageTracksWorkspaceManifestsAndPhysicalInputs) {
    const ProjectFile files[] = {
        { "lito.toml"_str, R"toml([workspace]
name = "pack-inputs"
members = ["library", "other"]

[workspace.package]
version = "1.2.3"
readme = "README.md"

[workspace.dependencies]
dependency = "0.1.0"
)toml"_str },
        { "README.md"_str, "Shared package documentation\n"_str },
        { "library/lito.toml"_str, R"toml([package]
name = "sample"
version.workspace = true
readme.workspace = true

[lib]
name = "sample"
module = "sample"
archive = "sample"

[dependencies]
dependency.workspace = true
)toml"_str },
        { "library/src/lib.cppm"_str, "export module sample;\n"_str },
        { "library/assets/data.bin"_str, "data"_str },
        { "library/build/output.bin"_str, "generated data"_str },
        { "library/.git/index"_str, "ignored data"_str },
        { "library/nested/lito.toml"_str, R"toml([package]
name = "nested"
version = "0.1.0"

[lib]
name = "nested"
module = "nested"
archive = "nested"
)toml"_str },
        { "library/nested/src/lib.cppm"_str, "export module nested;\n"_str },
        { "other/lito.toml"_str, R"toml([package]
name = "other"
version = "0.1.0"

[lib]
name = "other"
module = "other"
archive = "other"
)toml"_str },
        { "other/src/lib.cppm"_str, "export module other;\n"_str },
    };
    auto project = materialize("pack-inputs"_str, files);
    ASSERT_TRUE(project.is_ok());
    const auto library = project->root.join(PathBuf::from("library"_str).as_path());
    const auto output =
        build_root("pack-inputs"_str).join(PathBuf::from("sample.tar.zst"_str).as_path());
    const PathBuf roots[] = { project->root.clone(), library.clone() };
    for (const auto& root : roots) {
        auto packed = lito::pack_package(lito::PackPackageRequest {
            .root    = root.clone(),
            .package = Some("sample"_Str),
            .output  = Some(output.clone()),
            .list    = true,
            .registry =
                lito::PackageRegistryContext {
                    .owner =
                        lito::registry::RegistryId::parse("https://registry.example/"_str).unwrap(),
                },
        });
        if (packed.is_err()) {
            auto message = error_chain_text(rstd::move(packed).unwrap_err());
            rstd::test::fail_current(message.as_str(), __FILE__, __LINE__, true);
            return;
        }
        const auto contains = [&](ref<str> relative) {
            const auto path = project->root.join(PathBuf::from(relative).as_path());
            return packed->inputs.iter().any([&](auto input) {
                return input->as_path() == path.as_path();
            });
        };
        EXPECT_TRUE(contains("lito.toml"_str));
        EXPECT_TRUE(contains("library/lito.toml"_str));
        EXPECT_TRUE(contains("other/lito.toml"_str));
        EXPECT_TRUE(contains("README.md"_str));
        EXPECT_TRUE(contains("library/src/lib.cppm"_str));
        EXPECT_TRUE(contains("library/assets/data.bin"_str));
        EXPECT_TRUE(contains("library"_str));
        EXPECT_TRUE(contains("library/src"_str));
        EXPECT_TRUE(contains("library/assets"_str));
        EXPECT_TRUE(contains("library/nested"_str));
        EXPECT_FALSE(contains("library/README.md"_str));
        EXPECT_FALSE(contains("library/nested/lito.toml"_str));
        EXPECT_FALSE(contains("library/nested/src/lib.cppm"_str));
        EXPECT_FALSE(contains("library/build"_str));
        EXPECT_FALSE(contains("library/.git"_str));
        EXPECT_FALSE(contains("other/src/lib.cppm"_str));
        EXPECT_FALSE(packed->inputs.iter().any([&](auto input) {
            return input->as_path() == output.as_path();
        }));
    }
}

TEST_F(Manifest, PackPackagePreservesWorkspacePkgConfigDependencies) {
    const ProjectFile files[] = {
        { "lito.toml"_str, R"toml([workspace]
name = "pack-workspace-pkg-config"
members = ["library"]

[workspace.external-dependencies.pkg-config.curl]
module = "lito-test-uninstalled-libcurl"
version = ">= 8.0"
)toml"_str },
        { "library/lito.toml"_str, R"toml([package]
name = "sample"
version = "1.2.3"

[lib]
name = "sample"
module = "sample"
archive = "sample"

[external-dependencies.pkg-config.curl]
workspace = true
pub = true
)toml"_str },
        { "library/src/lib.cppm"_str, "export module sample;\n"_str },
    };
    auto project = materialize("pack-workspace-pkg-config"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto output = build_root("pack-workspace-pkg-config"_str)
                      .join(PathBuf::from("sample.tar.zst"_str).as_path());
    auto packed = lito::pack_package(lito::PackPackageRequest {
        .root    = project->root.clone(),
        .package = Some("sample"_Str),
        .output  = Some(rstd::move(output)),
        .registry =
            lito::PackageRegistryContext {
                .owner =
                    lito::registry::RegistryId::parse("https://registry.example/"_str).unwrap(),
            },
    });
    ASSERT_TRUE(packed.is_ok());
    ASSERT_TRUE(packed->artifact.is_some());
    const auto& manifest = packed->artifact->candidate.manifest;
    EXPECT_TRUE(manifest.workspace_pkg_config_external_dependencies.is_empty());
    ASSERT_EQ(manifest.pkg_config_external_dependencies.len(), usize(1));
    const auto& dependency = manifest.pkg_config_external_dependencies[usize {}];
    EXPECT_EQ(dependency.requirement.module.as_str(), "lito-test-uninstalled-libcurl"_str);
    ASSERT_TRUE(dependency.requirement.version.is_some());
    EXPECT_EQ(dependency.requirement.version->value.as_str(), "8.0"_str);
}

TEST_F(Manifest, PackPackagePreservesWorkspaceCMakeDependenciesWithoutExecutingAdapters) {
    const ProjectFile files[] = {
        { "lito.toml"_str, R"toml([workspace]
name = "pack-workspace-cmake"
members = ["library"]

[workspace.external-dependencies.cmake.sdk]
package = "LitoTestUninstalledSDK"
components = ["Core"]
adapter = "library/cmake/adapter.cmake"
host-tools = [{ name = "generator", target = "SDK::generator" }]
)toml"_str },
        { "library/lito.toml"_str, R"toml([package]
name = "sample"
version = "1.2.3"

[lib]
name = "sample"
module = "sample"
archive = "sample"

[external-dependencies.cmake.sdk]
workspace = true
condition = "true"
targets = [{ name = "SDK::Core", pub = true }]
)toml"_str },
        { "library/src/lib.cppm"_str, "export module sample;\n"_str },
        { "library/cmake/adapter.cmake"_str,
          "message(FATAL_ERROR \"package publishing must not execute adapters\")\n"_str },
    };
    auto project = materialize("pack-workspace-cmake"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto output =
        build_root("pack-workspace-cmake"_str).join(PathBuf::from("sample.tar.zst"_str).as_path());
    auto packed = lito::pack_package(lito::PackPackageRequest {
        .root    = project->root.clone(),
        .package = Some("sample"_Str),
        .output  = Some(rstd::move(output)),
        .registry =
            lito::PackageRegistryContext {
                .owner =
                    lito::registry::RegistryId::parse("https://registry.example/"_str).unwrap(),
            },
    });
    if (packed.is_err()) {
        auto message = error_chain_text(rstd::move(packed).unwrap_err());
        rstd::test::fail_current(message.as_str(), __FILE__, __LINE__, true);
        return;
    }
    ASSERT_TRUE(packed->artifact.is_some());
    const auto& manifest = packed->artifact->candidate.manifest;
    EXPECT_TRUE(manifest.workspace_cmake_external_dependencies.is_empty());
    ASSERT_EQ(manifest.cmake_external_dependencies.len(), usize(1));
    const auto& dependency = manifest.cmake_external_dependencies[usize {}];
    EXPECT_EQ(dependency.package.as_str(), "LitoTestUninstalledSDK"_str);
    ASSERT_EQ(dependency.components.len(), usize(1));
    EXPECT_EQ(dependency.components[usize {}].as_str(), "Core"_str);
    ASSERT_TRUE(dependency.condition.is_some());
    EXPECT_EQ(dependency.condition->source.as_str(), "true"_str);
    ASSERT_TRUE(dependency.adapter.is_some());
    EXPECT_EQ(dependency.adapter->as_path(), PathBuf::from("cmake/adapter.cmake"_str).as_path());
    ASSERT_EQ(dependency.targets.len(), usize(1));
    EXPECT_EQ(dependency.targets[usize {}].name.as_str(), "SDK::Core"_str);
    EXPECT_TRUE(dependency.targets[usize {}].consumption.is_public);
    ASSERT_EQ(dependency.host_tools.len(), usize(1));
    EXPECT_EQ(dependency.host_tools[usize {}].name.as_str(), "generator"_str);
    EXPECT_EQ(dependency.host_tools[usize {}].target.as_str(), "SDK::generator"_str);
    EXPECT_TRUE(packed->files.iter().any([](auto path) {
        return path->as_str() == "cmake/adapter.cmake"_str;
    }));
}

TEST_F(Manifest, PackPackageNormalizesFilesystemMetadata) {
    const ProjectFile files[] = {
        { "lito.toml"_str, R"toml([package]
name = "fixture-reproducible-package"
version = "1.2.3"

[lib]
name = "fixture-reproducible-package"
module = "fixture.reproducible_package"
archive = "fixture-reproducible-package"
sources = ["src/lib.cppm"]
)toml"_str },
        { "src/lib.cppm"_str, "export module fixture.reproducible_package;\n"_str },
        { "tools/generate"_str, "#!/bin/sh\n"_str, lito::source::SourceFileMode::Executable },
    };
    auto project = materialize("reproducible-package"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto source = project->root.join(PathBuf::from("src/lib.cppm"_str).as_path());
    auto tool   = project->root.join(PathBuf::from("tools/generate"_str).as_path());
#if RSTD_OS_UNIX
    ASSERT_TRUE(
        rstd::fs::set_permissions(source.as_path(), rstd::fs::Permissions::from_mode(u32(0644)))
            .is_ok());
    ASSERT_TRUE(
        rstd::fs::set_permissions(tool.as_path(), rstd::fs::Permissions::from_mode(u32(0755)))
            .is_ok());
#endif
    auto first_output =
        build_root("reproducible-package"_str).join(PathBuf::from("first.tar.zst"_str).as_path());
    auto first = lito::pack_package(lito::PackPackageRequest {
        .root   = project->root.clone(),
        .output = Some(first_output.clone()),
        .registry =
            lito::PackageRegistryContext {
                .owner =
                    lito::registry::RegistryId::parse("https://registry.example/"_str).unwrap(),
            },
    });
    ASSERT_TRUE(first.is_ok());
    ASSERT_TRUE(first->artifact.is_some());

    auto metadata = rstd::fs::metadata(source.as_path());
    ASSERT_TRUE(metadata.is_ok());
    auto modified = metadata->modified();
    ASSERT_TRUE(modified.is_ok());
    auto source_file = rstd::fs::OpenOptions::make().read(true).write(true).open(source.as_path());
    ASSERT_TRUE(source_file.is_ok());
    ASSERT_TRUE(
        source_file->set_modified(*modified + rstd::time::Duration::from_secs(u64(60))).is_ok());
#if RSTD_OS_UNIX
    ASSERT_TRUE(
        rstd::fs::set_permissions(source.as_path(), rstd::fs::Permissions::from_mode(u32(0600)))
            .is_ok());
    ASSERT_TRUE(
        rstd::fs::set_permissions(tool.as_path(), rstd::fs::Permissions::from_mode(u32(0700)))
            .is_ok());
#endif
    auto second_output =
        build_root("reproducible-package"_str).join(PathBuf::from("second.tar.zst"_str).as_path());
    auto second = lito::pack_package(lito::PackPackageRequest {
        .root   = project->root.clone(),
        .output = Some(second_output.clone()),
        .registry =
            lito::PackageRegistryContext {
                .owner =
                    lito::registry::RegistryId::parse("https://registry.example/"_str).unwrap(),
            },
    });
    ASSERT_TRUE(second.is_ok());
    ASSERT_TRUE(second->artifact.is_some());
    EXPECT_EQ(first->artifact->archive.checksum, second->artifact->archive.checksum);
}

struct InvalidManifestCase {
    ref<str> name;
    ref<str> contents;
};

constexpr InvalidManifestCase invalid_manifest_cases[] = {
    { "manifest-empty-target-array"_str, R"lito(bin = []

[package]
name = "fixture-empty-target-array"
version = "0.1.0"

[lib]
name = "fixture-empty-target-array"
module = "fixture.empty_target_array"
archive = "fixture-empty-target-array"
sources = ["lib.cppm"]
)lito"_str },
    { "manifest-discovery-field"_str, R"lito([package]
name = "discovery-field"
version = "0.1.0"

[lib]
name = "discovery-field"
module = "fixture.discovery.field"
archive = "fixture.discovery.field"
discovery = "module"
)lito"_str },
    { "manifest-empty-authors"_str, R"lito([package]
name = "fixture-empty-authors"
version = "0.1.0"
authors = []
[lib]
name = "fixture-empty-authors"
module = "fixture.empty_authors"
archive = "fixture-empty-authors"
)lito"_str },
    { "manifest-empty-author"_str, R"lito([package]
name = "fixture-empty-author"
version = "0.1.0"
authors = [""]
[lib]
name = "fixture-empty-author"
module = "fixture.empty_author"
archive = "fixture-empty-author"
)lito"_str },
    { "manifest-duplicate-authors"_str, R"lito([package]
name = "fixture-duplicate-authors"
version = "0.1.0"
authors = ["Lito Authors", "Lito Authors"]
[lib]
name = "fixture-duplicate-authors"
module = "fixture.duplicate_authors"
archive = "fixture-duplicate-authors"
)lito"_str },
    { "manifest-git-commit-invalid"_str, R"lito([package]
name = "fixture-git-commit-invalid"
version = "0.1.0"

[lib]
name = "fixture-git-commit-invalid"
module = "fixture.git.commit_invalid"
archive = "fixture.git.commit_invalid"
sources = ["source.cppm"]

[dependencies.fixture-dependency]
git = "https://example.invalid/dependency.git"
commit = "0123456789abcdef"
)lito"_str },
    { "manifest-git-multiple-selectors"_str, R"lito([package]
name = "fixture-git-multiple-selectors"
version = "0.1.0"

[lib]
name = "fixture-git-multiple-selectors"
module = "fixture.git.multiple_selectors"
archive = "fixture.git.multiple_selectors"
sources = ["source.cppm"]

[dependencies.fixture-dependency]
git = "https://example.invalid/dependency.git"
branch = "main"
rev = "0123456789abcdef"
)lito"_str },
    { "manifest-git-path-and-git"_str, R"lito([package]
name = "fixture-git-path-and-git"
version = "0.1.0"

[lib]
name = "fixture-git-path-and-git"
module = "fixture.git.path_and_git"
archive = "fixture.git.path_and_git"
sources = ["source.cppm"]

[dependencies.fixture-dependency]
path = "../dependency"
git = "https://example.invalid/dependency.git"
)lito"_str },
    { "manifest-git-url-fragment"_str, R"lito([package]
name = "fixture-git-url-fragment"
version = "0.1.0"

[lib]
name = "fixture-git-url-fragment"
module = "fixture.git.url_fragment"
archive = "fixture.git.url_fragment"
sources = ["source.cppm"]

[dependencies.fixture-dependency]
git = "https://example.invalid/dependency.git#main"
)lito"_str },
    { "manifest-build-tools-duplicate-host"_str, R"lito([package]
name = "build-tool-duplicate-host"

[build-tools.generator]
version = "1.2.3"
executable = "bin/generator"

[build-tools.generator.archives.linux-x86_64]
url = "https://example.com/generator-x86_64.tgz"
sha256 = "0000000000000000000000000000000000000000000000000000000000000000"

[build-tools.generator.archives.linux-amd64]
url = "https://example.com/generator-amd64.tgz"
sha256 = "1111111111111111111111111111111111111111111111111111111111111111"
)lito"_str },
    { "manifest-build-tools-invalid-executable"_str, R"lito([package]
name = "build-tool-invalid-executable"

[build-tools.generator]
version = "1.2.3"
executable = "../generator"

[build-tools.generator.archives.linux-x86_64]
url = "https://example.com/generator.tgz"
sha256 = "0000000000000000000000000000000000000000000000000000000000000000"
)lito"_str },
    { "manifest-build-tools-invalid-resource"_str, R"lito([package]
name = "build-tool-invalid-resource"

[[bin]]
link-stdlib = false
name = "tool-consumer"
sources = ["main.cpp"]
resources = [
  { name = "frontend", root = "source", path = "frontend/default" },
]
)lito"_str },
    { "manifest-build-tools-cross-package-resource"_str, R"lito([package]
name = "build-tool-cross-package-resource"

[[bin]]
link-stdlib = false
name = "tool-consumer"
sources = ["main.cpp"]
resources = [
  { name = "frontend", package = "provider", root = "generated", path = "frontend/default" },
]
)lito"_str },
    { "manifest-build-tools-invalid-version"_str, R"lito([package]
name = "build-tool-invalid-version"

[build-tools.generator]
version = "latest"
executable = "bin/generator"

[build-tools.generator.archives.linux-x86_64]
url = "https://example.com/generator.tgz"
sha256 = "0000000000000000000000000000000000000000000000000000000000000000"
)lito"_str },
    { "manifest-build-tools-unknown-field"_str, R"lito([package]
name = "build-tool-unknown-field"

[build-tools.generator]
version = "1.2.3"
executable = "bin/generator"
command = "generator"

[build-tools.generator.archives.linux-x86_64]
url = "https://example.com/generator.tgz"
sha256 = "0000000000000000000000000000000000000000000000000000000000000000"
)lito"_str },
    { "manifest-script-invalid-host"_str, R"lito([package]
name = "script-invalid-host"
version = "0.1.0"

[script]
supports = ["unknown"]
)lito"_str },
    { "manifest-dependency-conflicting-source"_str, R"lito([package]
name = "dependency-conflicting-source"
version = "0.1.0"

[lib]
name = "dependency-conflicting-source"
module = "fixture.dependency_conflicting_source"
archive = "fixture.dependency_conflicting_source"

[dependencies.lito-example]
builtin = "example"
path = "../example"
)lito"_str },
    { "manifest-legacy-target-schema"_str, R"lito([package]
name = "fixture-legacy-target-schema"
version = "0.1.0"
module = "fixture.legacy"

[library]
archive = "fixture-legacy"
sources = ["lib.cppm"]
)lito"_str },
    { "manifest-feature-invalid-name"_str, R"lito([package]
name = "fixture-feature-invalid-name"
version = "0.1.0"

[features."1invalid"]
default = false
)lito"_str },
    { "manifest-feature-macro-collision"_str, R"lito([package]
name = "fixture-feature-macro-collision"
version = "0.1.0"

[features.foo-bar]
default = false

[features.foo_bar]
default = false
)lito"_str },
    { "manifest-feature-custom-macro"_str, R"lito([package]
name = "fixture-feature-custom-macro"
version = "0.1.0"

[features.ffi]
default = false
macro = "FIXTURE_FEATURE_FFI"
)lito"_str },
    { "manifest-when-invalid-expression"_str, R"lito([package]
name = "fixture-when-invalid-expression"
version = "0.1.0"

[[when]]
condition = "target.os =="

[when.usage]
private-definitions = ["FIXTURE_CONDITION"]
)lito"_str },
    { "manifest-package-name-dot"_str, R"lito([package]
name = "fixture.package.dot"
version = "0.1.0"

[lib]
name = "fixture.package.dot"
module = "fixture.package.dot"
archive = "fixture.package.dot"
sources = ["source.cppm"]
)lito"_str },
    { "manifest-package-name-empty"_str, R"lito([package]
name = ""
version = "0.1.0"

[lib]
name = ""
module = "fixture.package.empty"
archive = "fixture.package.empty"
sources = ["source.cppm"]
)lito"_str },
    { "manifest-package-version-missing"_str, R"lito([package]
name = "fixture-package-version-missing"

[lib]
name = "fixture-package-version-missing"
module = "fixture.package_version_missing"
archive = "fixture-package-version-missing"
sources = ["lib.cppm"]
)lito"_str },
    { "manifest-profile-cycle"_str, R"lito([package]
name = "fixture-profile-cycle"
version = "0.1.0"

[[bin]]
link-stdlib = false
name = "profile-cycle"
sources = ["main.cpp"]

[profile.first]
inherits = "second"

[profile.second]
inherits = "first"
)lito"_str },
    { "manifest-profile-base-inherits"_str, R"lito([package]
name = "fixture-profile-base-inherits"
version = "0.1.0"

[[bin]]
link-stdlib = false
name = "profile-base-inherits"
sources = ["main.cpp"]

[profile.base]
inherits = "debug"
)lito"_str },
    { "manifest-profile-type"_str, R"lito([package]
name = "fixture-profile-type"
version = "0.1.0"

[[bin]]
link-stdlib = false
name = "profile-type"
sources = ["main.cpp"]

[profile]
rtti = "disabled"
)lito"_str },
    { "manifest-public-usage-without-lib"_str, R"lito([package]
name = "fixture-public-usage-without-lib"
version = "0.1.0"

[[bin]]
link-stdlib = false
name = "fixture-public-usage-without-lib"
sources = ["main.cpp"]

[usage]
public-definitions = ["FIXTURE_PUBLIC=1"]
)lito"_str },
    { "install-manifest-runtime-path-and-git"_str, R"lito([package]
name = "fixture-runtime-path-and-git"
version = "0.1.0"

[runtime-dependencies.helper]
path = "../../install-only"
git = "https://example.invalid/runtime-helper.git"
)lito"_str },
    { "install-manifest-runtime-unknown-field"_str, R"lito([package]
name = "fixture-runtime-unknown-field"
version = "0.1.0"

[runtime-dependencies.helper]
path = "../../install-only"
unknown = true
)lito"_str },
    { "install-manifest-runtime-visibility"_str, R"lito([package]
name = "fixture-runtime-visibility"
version = "0.1.0"

[runtime-dependencies.helper]
path = "../../install-only"
visibility = "private"
)lito"_str },
    { "install-manifest-runtime-workspace-and-path"_str, R"lito([package]
name = "fixture-runtime-workspace-and-path"
version = "0.1.0"

[runtime-dependencies.helper]
workspace = true
path = "../../install-only"
)lito"_str },
    { "manifest-source-root-descendant"_str, R"lito([package]
name = "fixture-source-root-descendant"
version = "0.1.0"
source-root = "src"

[[bin]]
link-stdlib = false
name = "fixture-source-root-descendant"
sources = ["main.cpp"]
)lito"_str },
    { "manifest-legacy-minimum-standard"_str, R"lito([package]
name = "fixture-legacy-minimum-standard"
version = "0.1.0"
minimum-standard = "c17"

[lib]
name = "fixture-legacy-minimum-standard"
archive = "fixture-legacy-minimum-standard"
sources = ["lib.c"]
)lito"_str },
    { "manifest-legacy-language"_str, R"lito([package]
name = "fixture-legacy-language"
version = "0.1.0"
language = "c"

[lib]
name = "fixture-legacy-language"
archive = "fixture-legacy-language"
sources = ["lib.c"]
)lito"_str },
    { "manifest-unsupported-cpp-standard"_str, R"lito([package]
name = "fixture-unsupported-cpp-standard"
version = "0.1.0"
standard = "c++17"

[lib]
name = "fixture-unsupported-cpp-standard"
module = "fixture.unsupported_cpp_standard"
archive = "fixture-unsupported-cpp-standard"
sources = ["lib.cppm"]
)lito"_str },
    { "manifest-standard-without-compile-target"_str, R"lito([package]
name = "fixture-standard-without-compile-target"
version = "0.1.0"
standard = "c17"

[runtime-dependencies.helper]
path = "../install-only"
)lito"_str },
    { "manifest-c-module"_str, R"lito([package]
name = "fixture-c-module"
version = "0.1.0"
standard = "c99"

[lib]
name = "fixture-c-module"
module = "fixture.c_module"
archive = "fixture-c-module"
sources = ["lib.c"]
)lito"_str },
    { "manifest-c-implicit-source-discovery"_str, R"lito([package]
name = "fixture-c-implicit-source-discovery"
version = "0.1.0"
standard = "c99"

[lib]
name = "fixture-c-implicit-source-discovery"
archive = "fixture-c-implicit-source-discovery"
)lito"_str },
    { "manifest-source-group-condition"_str, R"lito([package]
name = "fixture-source-group-condition"
version = "0.1.0"

[source-groups.runtime]
sources = ["runtime.cpp"]
condition = 'target.os == "linux"'

[lib]
name = "fixture-source-group-condition"
module = "fixture.source_group_condition"
archive = "fixture-source-group-condition"
source-groups = ["runtime"]
)lito"_str },
    { "manifest-target-link-stdlib-type"_str, R"lito([package]
name = "fixture-target-link-stdlib-type"
version = "0.1.0"

[[bin]]
name = "fixture-target-link-stdlib-type"
sources = ["main.cpp"]
link-stdlib = "disabled"
)lito"_str },
    { "manifest-test-attach-unknown-key"_str, R"lito([package]
name = "invalid-test-attach"

[[test]]
link-stdlib = false
name = "invalid-test-attach"
sources = ["main.cpp"]

[[test.attach]]
package = "fixture-library"
sources = ["attached.cppm"]
unknown = true
)lito"_str },
    { "manifest-toml-explicit-dependency"_str, R"lito([package]
name = "fixture-dependency"
version = "0.1.0"

[lib]
name = "fixture-dependency"
module = "fixture.dependency"
archive = "fixture.dependency"
sources = ["source.cppm"]

[dependencies."fixture.base"]
path = "../base"
pub = true
)lito"_str },
    { "manifest-toml-explicit-version-workspace-false"_str, R"lito([package]
name = "fixture-version_workspace_false"
version.workspace = false

[lib]
name = "fixture-version_workspace_false"
module = "fixture.version_workspace_false"
archive = "fixture.version_workspace_false"
sources = ["source.cppm"]
)lito"_str },
    { "workspace-cmake-definition-targets"_str, R"lito([workspace]
name = "fixture-workspace-cmake-definition-targets"
members = ["member"]

[workspace.external-dependencies.cmake.fixture]
package = "LitoFixture"
path = "member"
targets = [{ name = "LitoFixture::fixture" }]
)lito"_str },
    { "workspace-dependency-definition-visibility"_str, R"lito([workspace]
name = "fixture-workspace-dependency-definition-visibility"
members = ["member"]

[workspace.dependencies.member]
path = "member"
visibility = "private"
)lito"_str },
    { "workspace-dependency-reference-mixed"_str, R"lito([package]
name = "fixture-workspace-dependency-reference-mixed"
version = "0.1.0"

[lib]
name = "fixture-workspace-dependency-reference-mixed"
module = "fixture.workspace_dependency_reference_mixed"
archive = "fixture-workspace-dependency-reference-mixed"

[dependencies.mixed]
workspace = true
path = "../mixed"
)lito"_str },
    { "workspace-mixed"_str, R"lito([workspace]
name = "fixture-mixed-workspace"
members = ["member"]

[package]
name = "fixture-workspace-mixed"
version = "0.1.0"
)lito"_str },
    { "registry-package-alias"_str, R"lito([package]
name = "fixture-registry-package-alias"
version = "0.1.0"

[lib]
name = "fixture-registry-package-alias"
module = "fixture.registry_package_alias"
archive = "fixture-registry-package-alias"

[dependencies.local-name]
version = "1.0.0"
package = "upstream-package"
)lito"_str },
};

TEST_F(Manifest, InvalidManifestDocumentsAreRejectedByManifestOwner) {
    for (const auto& item : invalid_manifest_cases) {
        SCOPED_TRACE(item.name);
        auto project = manifest(item.name, item.contents);
        ASSERT_TRUE(project.is_ok());
        auto loaded = lito::manifest::load_manifest_document(project->root.as_path());
        EXPECT_TRUE(loaded.is_err());
    }
}

TEST_F(Manifest, ManifestSchemaErrorRetainsFileAndNodeOwnership) {
    auto project = manifest("discovery-field"_str, invalid_manifest_cases[1].contents);
    ASSERT_TRUE(project.is_ok());
    auto loaded = lito::manifest::load_manifest_document(project->root.as_path());
    ASSERT_TRUE(loaded.is_err());
    auto error = rstd::move(loaded).unwrap_err();
    ASSERT_TRUE(error.is_File());
    const auto& file = error.as_File().source;
    EXPECT_EQ(file.path.as_path(),
              project->root.join(PathBuf::from("lito.toml"_str).as_path()).as_path());
    ASSERT_TRUE(file.cause.is_Schema());
    const auto& schema = file.cause.as_Schema().source;
    ASSERT_TRUE(schema.is_Data());
    const auto& data = schema.as_Data().source;
    EXPECT_EQ(data.kind(), rstd::serde::ErrorKind::UnknownField);
    auto segments = data.path().segments();
    ASSERT_EQ(segments.len(), usize(2));
    EXPECT_EQ(segments[usize {}].name().unwrap(), "lib"_str);
    EXPECT_EQ(segments[usize(1)].name().unwrap(), "discovery"_str);

    auto manifest_source = as<rstd::error::Error>(error).source();
    ASSERT_TRUE(manifest_source.is_some());
    EXPECT_TRUE(rstd::error::is<lito::manifest::ManifestFileError>(*manifest_source));
    auto file_source = (*manifest_source)->source();
    ASSERT_TRUE(file_source.is_some());
    EXPECT_TRUE(rstd::error::is<lito::manifest::ManifestFileCause>(*file_source));
    auto cause_source = (*file_source)->source();
    ASSERT_TRUE(cause_source.is_some());
    EXPECT_TRUE(rstd::error::is<lito::manifest::ManifestSchemaError>(*cause_source));
}

TEST_F(Manifest, TypedManifestDataKeepsItsStructuralPath) {
    auto project = manifest("typed-data-path"_str, R"lito([package]
name = "typed-data-path"
version = "0.1.0"

[[bin]]
name = "typed-data-path"
sources = ["main.cpp"]
link-stdlib = false

[build-tools.generator]
version = "1.2.3"
executable = "bin/generator"
command = "generator"

[build-tools.generator.archives.linux-x86_64]
url = "https://example.com/generator.tgz"
sha256 = "0000000000000000000000000000000000000000000000000000000000000000"
)lito"_str);
    ASSERT_TRUE(project.is_ok());
    auto loaded = lito::manifest::load_manifest_document(project->root.as_path());
    ASSERT_TRUE(loaded.is_err());
    auto error = rstd::move(loaded).unwrap_err_unchecked();
    ASSERT_TRUE(error.is_File());
    const auto& file = error.as_File().source;
    ASSERT_TRUE(file.cause.is_Schema());
    const auto& schema = file.cause.as_Schema().source;
    ASSERT_TRUE(schema.is_Data());
    const auto& data = schema.as_Data().source;
    EXPECT_EQ(data.kind(), rstd::serde::ErrorKind::UnknownField);
    auto path = data.path().segments();
    ASSERT_EQ(path.len(), usize(3));
    EXPECT_EQ(path[usize {}].name().unwrap(), "build-tools"_str);
    EXPECT_EQ(path[usize(1)].name().unwrap(), "generator"_str);
    EXPECT_EQ(path[usize(2)].name().unwrap(), "command"_str);

    auto source = as<rstd::error::Error>(schema).source();
    ASSERT_TRUE(source.is_some());
    EXPECT_TRUE(rstd::error::is<rstd::serde::Error>(*source));
}

TEST_F(Manifest, PackageManifestOwnsTypedTargetCollection) {
    auto multi_target = manifest("multi-target"_str, R"toml([package]
name = "fixture-multi-target"
version = "0.1.0"

[lib]
name = "shared"
module = "fixture.multi"
archive = "fixture_multi"
sources = ["src/lib.cppm"]

[[bin]]
link-stdlib = false
name = "shared"
sources = ["src/main.cpp"]

[[bin]]
name = "tool"
sources = ["src/main.cpp"]
link-stdlib = false

[[test]]
link-stdlib = false
name = "shared"
sources = ["src/main.cpp"]

[[test]]
name = "unit"
sources = ["src/main.cpp"]
link-stdlib = false

[[bench]]
link-stdlib = false
name = "shared"
sources = ["src/main.cpp"]

[[bench]]
name = "speed"
sources = ["src/main.cpp"]
link-stdlib = false

[[bench.attach]]
package = "library"
sources = ["src/access.cppm"]

[[bench.attach]]
package = "library"
sources = ["src/more.cppm"]
)toml"_str);
    ASSERT_TRUE(multi_target.is_ok());
    auto loaded = lito::manifest::load_package_manifest(multi_target->root.as_path());
    ASSERT_TRUE(loaded.is_ok());
    ASSERT_EQ(loaded->targets.len(), usize(7));

    auto libraries  = usize {};
    auto binaries   = usize {};
    auto tests      = usize {};
    auto benchmarks = usize {};
    auto no_stdlib  = usize {};
    for (const auto& target : loaded->targets) {
        switch (lito::manifest::package_target_kind(target)) {
        case lito::package::PackageTargetKind::Library: ++libraries; break;
        case lito::package::PackageTargetKind::Plugin: break;
        case lito::package::PackageTargetKind::Binary: ++binaries; break;
        case lito::package::PackageTargetKind::Test: ++tests; break;
        case lito::package::PackageTargetKind::Benchmark: ++benchmarks; break;
        case lito::package::PackageTargetKind::Cdylib:
        case lito::package::PackageTargetKind::Example:
        case lito::package::PackageTargetKind::ProcMacro:
        case lito::package::PackageTargetKind::Attachment:
        case lito::package::PackageTargetKind::CompileTest: break;
        }
        if (! lito::manifest::package_target_links_stdlib(target)) ++no_stdlib;
    }
    EXPECT_EQ(libraries, usize(1));
    EXPECT_EQ(binaries, usize(2));
    EXPECT_EQ(tests, usize(2));
    EXPECT_EQ(benchmarks, usize(2));
    EXPECT_EQ(no_stdlib, usize(6));

    for (const auto& target : loaded->targets) {
        EXPECT_EQ(lito::manifest::package_target_source(target).discovery,
                  lito::manifest::SourceDiscoveryMode::Explicit);
        auto attachments = lito::manifest::package_target_attachments(target);
        if (target.is_Benchmark() && target.as_Benchmark().name == "speed"_str) {
            ASSERT_TRUE(attachments.is_some());
            ASSERT_EQ((*attachments)->len(), usize(1));
            const auto& attachment = (**attachments)[usize {}];
            EXPECT_EQ(attachment.package.as_str(), "library"_str);
            ASSERT_EQ(attachment.sources.len(), usize(2));
            EXPECT_EQ(attachment.sources[usize {}].as_path(),
                      PathBuf::from("src/access.cppm"_str).as_path());
        }
    }

    auto module_project = manifest("directory-markers"_str, R"toml([package]
name = "fixture-convention-markers"
version = "0.1.0"

[lib]
name = "fixture-convention-markers"
module = "fixture.convention.markers"
archive = "fixture.convention.markers"
)toml"_str);
    ASSERT_TRUE(module_project.is_ok());
    auto module = lito::manifest::load_package_manifest(module_project->root.as_path());
    ASSERT_TRUE(module.is_ok());
    ASSERT_EQ(module->targets.len(), usize(1));
    EXPECT_EQ(lito::manifest::package_target_source(module->targets[usize {}]).discovery,
              lito::manifest::SourceDiscoveryMode::Module);
}

TEST_F(Manifest, LibraryOutputDistinguishesStaticArchivesAndSharedArtifacts) {
    auto shared_project = manifest("shared-library"_str, R"toml([package]
name = "fixture-shared-library"
version = "0.1.0"

[lib]
name = "shared-target"
kind = "shared"
artifact = "fixture_shared"
module = "fixture.shared_library"
linker-options = ["-Wl,--version-script=fixture.map"]
)toml"_str);
    ASSERT_TRUE(shared_project.is_ok());
    auto shared = lito::manifest::load_package_manifest(shared_project->root.as_path());
    ASSERT_TRUE(shared.is_ok());
    ASSERT_EQ(shared->targets.len(), usize(1));
    ASSERT_TRUE(shared->targets[usize {}].is_Library());
    EXPECT_EQ(lito::manifest::package_target_name(shared->targets[usize {}]), "shared-target"_str);
    EXPECT_TRUE(shared->targets[usize {}].as_Library().output.is_Shared());
    EXPECT_EQ(shared->targets[usize {}].as_Library().output.as_Shared().artifact.as_str(),
              "fixture_shared"_str);
    ASSERT_EQ(shared->targets[usize {}].as_Library().linker_options.len(), usize(1));
    EXPECT_EQ(shared->targets[usize {}].as_Library().linker_options[usize {}].as_str(),
              "-Wl,--version-script=fixture.map"_str);

    auto default_shared_project = manifest("default-shared-artifact"_str, R"toml([package]
name = "fixture-default-shared-artifact"
version = "0.1.0"

[lib]
name = "renamed-library"
module = "fixture.default_shared_artifact"
kind = "shared"
)toml"_str);
    ASSERT_TRUE(default_shared_project.is_ok());
    auto default_shared =
        lito::manifest::load_package_manifest(default_shared_project->root.as_path());
    ASSERT_TRUE(default_shared.is_ok());
    EXPECT_EQ(lito::manifest::package_target_artifact_name(default_shared->targets[usize {}]),
              "renamed-library"_str);

    constexpr ref<str> invalid[] = {
        R"toml([package]
name = "fixture-shared-archive"
[lib]
name = "fixture-shared-archive"
kind = "shared"
archive = "fixture"
)toml"_str,
        R"toml([package]
name = "fixture-static-artifact"
[lib]
name = "fixture-static-artifact"
kind = "static"
artifact = "fixture"
)toml"_str,
        R"toml([package]
name = "fixture-static-linker-options"
[lib]
name = "fixture-static-linker-options"
archive = "fixture"
linker-options = ["-Wl,--as-needed"]
)toml"_str,
        R"toml([package]
name = "fixture-two-library-outputs"
[lib]
name = "fixture-two-library-outputs"
archive = "fixture"
artifact = "fixture"
)toml"_str,
        R"toml([package]
name = "fixture-wasm-library-kind"
[lib]
name = "fixture-wasm-library-kind"
kind = "wasm"
artifact = "fixture"
)toml"_str,
        R"toml([package]
name = "fixture-wasm-target"
[wasm]
name = "fixture-wasm-target"
)toml"_str,
    };
    auto index = usize {};
    for (const auto contents : invalid) {
        auto project =
            manifest(rstd::format("invalid-library-output-{}", index).as_str(), contents);
        ASSERT_TRUE(project.is_ok());
        EXPECT_TRUE(lito::manifest::load_package_manifest(project->root.as_path()).is_err());
        ++index;
    }
}

TEST_F(Manifest, PlatformTargetsAndLibraryDefaultsShareOneManifest) {
    auto project = manifest("platform-targets"_str, R"toml([package]
name = "fixture-platform-targets"
version = "0.1.0"
target = { family = "unix" }

[lib]
module = "fixture.platform_targets"

[[bin]]
name = "desktop"
sources = ["src/desktop.cpp"]
target = { os = ["linux", "macos"] }

[[bin]]
name = "inspect"
sources = ["src/inspect.cpp"]
target = { not-os = "android" }

[[cdylib]]
name = "mobile"
artifact = "viewer_android"
sources = ["src/mobile.cpp"]
target = { os = "android" }
link-stdlib = false
linker-options = ["-Wl,--as-needed"]

[[cdylib]]
name = "probe"
module = "fixture.probe"
)toml"_str);
    ASSERT_TRUE(project.is_ok());
    auto package = lito::manifest::load_package_manifest(project->root.as_path());
    ASSERT_TRUE(package.is_ok());
    ASSERT_EQ(package->targets.len(), usize(5));
    const auto& library = package->targets[usize {}];
    const auto& desktop = package->targets[usize(1)];
    const auto& inspect = package->targets[usize(2)];
    const auto& mobile  = package->targets[usize(3)];
    const auto& probe   = package->targets[usize(4)];
    using namespace lito::manifest;
    EXPECT_EQ(package_target_name(library), "fixture-platform-targets"_str);
    EXPECT_EQ(package_target_artifact_name(library), "fixture-platform-targets"_str);
    EXPECT_EQ(package_target_kind(mobile), lito::package::PackageTargetKind::Cdylib);
    EXPECT_EQ(package_target_artifact_name(mobile), "viewer_android"_str);
    EXPECT_EQ(package_target_artifact_name(probe), "probe"_str);
    EXPECT_FALSE(package_target_links_stdlib(mobile));
    auto linker_options = package_target_linker_options(mobile);
    ASSERT_TRUE(linker_options.is_some());
    ASSERT_EQ((*linker_options)->len(), usize(1));
    EXPECT_EQ((**linker_options)[usize {}].as_str(), "-Wl,--as-needed"_str);
    EXPECT_EQ(package_target_source(probe).discovery, SourceDiscoveryMode::Module);
    EXPECT_TRUE(package_target_predicate(library).is_none());
    EXPECT_TRUE(package_target_predicate(probe).is_none());

    auto linux_target   = parse_target_info("x86_64-unknown-linux-gnu"_str).unwrap();
    auto android_target = parse_target_info("aarch64-linux-android29"_str).unwrap();
    ASSERT_TRUE(package_target_predicate(desktop).is_some());
    ASSERT_TRUE(package_target_predicate(inspect).is_some());
    ASSERT_TRUE(package_target_predicate(mobile).is_some());
    EXPECT_TRUE(package_target_predicate(desktop).unwrap()->matches(linux_target));
    EXPECT_FALSE(package_target_predicate(desktop).unwrap()->matches(android_target));
    EXPECT_FALSE(package_target_predicate(inspect).unwrap()->matches(android_target));
    EXPECT_TRUE(package_target_predicate(mobile).unwrap()->matches(android_target));
    EXPECT_FALSE(package_target_predicate(mobile).unwrap()->matches(linux_target));
}

TEST_F(Manifest, PackageStandardDefaultsToCpp20AndAcceptsExplicitCpp) {
    auto implicit_project = manifest("implicit-cpp20-standard"_str, R"toml([package]
name = "fixture-implicit-cpp20-standard"
version = "0.1.0"

[lib]
name = "fixture-implicit-cpp20-standard"
module = "fixture.implicit_cpp20_standard"
archive = "fixture-implicit-cpp20-standard"
sources = ["src/lib.cppm"]
)toml"_str);
    ASSERT_TRUE(implicit_project.is_ok());
    auto implicit = lito::manifest::load_package_manifest(implicit_project->root.as_path());
    ASSERT_TRUE(implicit.is_ok());
    ASSERT_TRUE(implicit->standard.is_some());
    ASSERT_TRUE(implicit->standard->is_Cpp());
    EXPECT_EQ(implicit->standard->as_Cpp().minimum, lito::manifest::CppStandard::Cpp20);

    auto explicit_project = manifest("explicit-cpp23-standard"_str, R"toml([package]
name = "fixture-explicit-cpp23-standard"
version = "0.1.0"
standard = "c++23"

[lib]
name = "fixture-explicit-cpp23-standard"
module = "fixture.explicit_cpp23_standard"
archive = "fixture-explicit-cpp23-standard"
sources = ["src/lib.cppm"]
)toml"_str);
    ASSERT_TRUE(explicit_project.is_ok());
    auto explicit_standard =
        lito::manifest::load_package_manifest(explicit_project->root.as_path());
    ASSERT_TRUE(explicit_standard.is_ok());
    ASSERT_TRUE(explicit_standard->standard.is_some());
    ASSERT_TRUE(explicit_standard->standard->is_Cpp());
    EXPECT_EQ(explicit_standard->standard->as_Cpp().minimum, lito::manifest::CppStandard::Cpp23);
}

TEST_F(Manifest, SourceOptionsAcceptPkgConfigReferences) {
    auto project = manifest("source-options"_str, R"toml([package]
name = "app"
version = "0.1.0"
[[bin]]
name = "app"
sources = ["main.cpp"]
[external-dependencies.pkg-config.audio]
module = "libpipewire-0.3"
[source-options]
"main.cpp" = ["-DLOCAL", { pkg-config = "audio" }, "-Wextra"]
)toml"_str);
    ASSERT_TRUE(project.is_ok());
    auto loaded = lito::manifest::load_package_manifest(project->root.as_path());
    ASSERT_TRUE(loaded.is_ok());
    ASSERT_EQ(loaded->source_options.len(), usize(1));
    auto entry = loaded->source_options[usize {}].clone();
    ASSERT_EQ(entry.options.len(), usize(3));
    EXPECT_FALSE(entry.options[usize {}].pkg_config);
    EXPECT_EQ(entry.options[usize {}].value.as_str(), "-DLOCAL"_str);
    EXPECT_TRUE(entry.options[usize(1)].pkg_config);
    EXPECT_EQ(entry.options[usize(1)].value.as_str(), "audio"_str);
    EXPECT_FALSE(entry.options[usize(2)].pkg_config);
    EXPECT_EQ(entry.options[usize(2)].value.as_str(), "-Wextra"_str);
}

TEST_F(Manifest, SourceOptionsAllowConditionalWorkspacePkgConfigReferences) {
    auto project = manifest("source-options-workspace"_str, R"toml([package]
name = "app"
version = "0.1.0"
[[bin]]
name = "app"
sources = ["main.cpp"]
[external-dependencies.pkg-config.audio]
workspace = true
usage = "compile"
condition = 'target.os == "linux"'
[source-options]
"main.cpp" = [{ pkg-config = "audio" }]
)toml"_str);
    ASSERT_TRUE(project.is_ok());
    auto loaded = lito::manifest::load_package_manifest(project->root.as_path());
    ASSERT_TRUE(loaded.is_ok());
    ASSERT_EQ(loaded->workspace_pkg_config_external_dependencies.len(), usize(1));
    ASSERT_EQ(loaded->source_options.len(), usize(1));
    EXPECT_TRUE(loaded->source_options[usize {}].options[usize {}].pkg_config);
}

TEST_F(Manifest, SourceOptionsRequirePkgConfigCompileUsage) {
    constexpr ref<str> declarations[] = {
        ""_str,
        R"(audio = { module = "libpipewire-0.3", usage = "link" })"_str,
        R"(audio = { workspace = true, usage = "link" })"_str,
        R"(other = { module = "audio" })"_str,
    };
    usize index {};
    for (auto entry : declarations) {
        SCOPED_TRACE(entry);
        auto contents = rstd::format(R"toml([package]
name = "app"
version = "0.1.0"
[[bin]]
name = "app"
sources = ["main.cpp"]
[external-dependencies.pkg-config]
{}
[source-options]
"main.cpp" = [{{ pkg-config = "audio" }}]
)toml",
                                     entry);
        auto name     = rstd::format("missing-compile-usage-{}", index++);
        auto project  = manifest(name.as_str(), contents.as_str());
        ASSERT_TRUE(project.is_ok());
        auto loaded = lito::manifest::load_package_manifest(project->root.as_path());
        ASSERT_TRUE(loaded.is_err());
        EXPECT_TRUE(error_chain_text(loaded.unwrap_err()).as_str().contains("compile usage"_str));
    }
}

TEST_F(Manifest, SourceOptionsRejectMalformedReferences) {
    constexpr ref<str> invalid[] = {
        R"({ pkg-config = "" })"_str,
        R"({ pkg-config = "libpipewire-0.3" })"_str,
        R"({ pkg-config = true })"_str,
        R"({ pkg-config = "audio", extra = true })"_str,
        R"({})"_str,
        "7"_str,
    };
    usize index {};
    for (auto entry : invalid) {
        SCOPED_TRACE(entry);
        auto contents = rstd::format(R"toml([package]
name = "app"
version = "0.1.0"
[[bin]]
name = "app"
sources = ["main.cpp"]
[source-options]
"main.cpp" = ["-DLOCAL", {}]
)toml",
                                     entry);
        auto name     = rstd::format("invalid-source-option-{}", index++);
        auto project  = manifest(name.as_str(), contents.as_str());
        ASSERT_TRUE(project.is_ok());
        auto loaded = lito::manifest::load_package_manifest(project->root.as_path());
        ASSERT_TRUE(loaded.is_err());
        EXPECT_TRUE(error_chain_text(loaded.unwrap_err()).as_str().contains("source-options"_str));
    }
}

TEST_F(Manifest, PackageStandardAndSourceGroupsAreTyped) {
    auto project = manifest("language-source-groups"_str, R"toml([package]
name = "fixture-language-source-groups"
version = "0.1.0"
standard = "c17"

[external-sources.vendor]
path = "vendor"

[source-groups.runtime]
external-source = "vendor"
standard = "c99"
sources = ["src/runtime.c"]

[source-groups.linux]
sources = ["src/linux.c"]

[lib]
name = "fixture-language-source-groups"
archive = "fixture-language-source-groups"
source-groups = ["runtime"]

[[lib.when]]
condition = 'target.os == "linux"'
source-groups = ["linux"]

[[lib.when]]
condition = 'target.os == "macos"'
source-groups = ["runtime", "linux"]

[usage]
public-include-directories = [
  { external-source = "vendor", path = "src" },
]
)toml"_str);
    ASSERT_TRUE(project.is_ok());
    auto loaded = lito::manifest::load_package_manifest(project->root.as_path());
    ASSERT_TRUE(loaded.is_ok());
    ASSERT_TRUE(loaded->standard.is_some());
    ASSERT_TRUE(loaded->standard->is_C());
    EXPECT_EQ(loaded->standard->as_C().minimum, lito::manifest::CStandard::C17);
    ASSERT_EQ(loaded->external_sources.len(), usize(1));
    EXPECT_EQ(loaded->external_sources[usize {}].name.as_str(), "vendor"_str);
    ASSERT_EQ(loaded->source_groups.len(), usize(2));
    auto fixed_c_group = false;
    for (const auto& group : loaded->source_groups) {
        if (group.name != "runtime"_str) continue;
        ASSERT_TRUE(group.standard.is_some());
        ASSERT_TRUE(group.standard->is_C());
        EXPECT_EQ(group.standard->as_C().standard, lito::manifest::CStandard::C99);
        fixed_c_group = true;
    }
    EXPECT_TRUE(fixed_c_group);
    ASSERT_EQ(loaded->targets.len(), usize(1));
    const auto& source = lito::manifest::package_target_source(loaded->targets[usize {}]);
    EXPECT_EQ(source.discovery, lito::manifest::SourceDiscoveryMode::Explicit);
    ASSERT_EQ(source.source_groups.len(), usize(1));
    EXPECT_EQ(source.source_groups[usize {}].as_str(), "runtime"_str);
    ASSERT_EQ(source.conditions.len(), usize(2));
    EXPECT_EQ(source.conditions[usize {}].source.as_str(), "target.os == \"linux\""_str);
    ASSERT_EQ(source.conditions[usize {}].source_groups.len(), usize(1));
    EXPECT_EQ(source.conditions[usize {}].source_groups[usize {}].as_str(), "linux"_str);
    EXPECT_EQ(source.conditions[usize(1)].source.as_str(), "target.os == \"macos\""_str);
    ASSERT_EQ(source.conditions[usize(1)].source_groups.len(), usize(2));
    EXPECT_EQ(source.conditions[usize(1)].source_groups[usize {}].as_str(), "runtime"_str);
    EXPECT_EQ(source.conditions[usize(1)].source_groups[usize(1)].as_str(), "linux"_str);
    ASSERT_EQ(loaded->usage.public_include_directory_requirements.len(), usize(1));
    const auto& include = loaded->usage.public_include_directory_requirements[usize {}];
    EXPECT_EQ(include.root, lito::dependency::IncludeDirectoryRoot::ExternalSource);
    ASSERT_TRUE(include.external_source.is_some());
    EXPECT_EQ(include.external_source->as_str(), "vendor"_str);
}

TEST_F(Manifest, SourceGroupStandardsSurviveStandaloneSerialization) {
    auto project = manifest("fixed-source-standards"_str, R"toml([package]
name = "fixed-source-standards"
version = "0.1.0"
standard = "c++26"

[lib]
name = "fixed-source-standards"
module = "fixed.source.standards"
archive = "fixed-source-standards"
source-groups = ["c-runtime", "cpp-runtime"]

[source-groups.c-runtime]
standard = "c99"
sources = ["runtime.c"]

[source-groups.cpp-runtime]
standard = "c++20"
sources = ["legacy.cpp"]
)toml"_str);
    ASSERT_TRUE(project.is_ok());
    auto loaded = lito::manifest::load_package_manifest(project->root.as_path());
    ASSERT_TRUE(loaded.is_ok());
    ASSERT_EQ(loaded->source_groups.len(), usize(2));
    auto serialized = lito::manifest::serialize_standalone_package_manifest(
        *loaded,
        lito::manifest::StandaloneManifestOptions {
            .owner_registry =
                lito::registry::RegistryId::parse("https://registry.example/"_str).unwrap(),
        });
    ASSERT_TRUE(serialized.is_ok());
    auto roundtrip = manifest("fixed-source-standards-restored"_str, serialized->as_str());
    ASSERT_TRUE(roundtrip.is_ok());
    auto restored = lito::manifest::load_package_manifest(roundtrip->root.as_path());
    ASSERT_TRUE(restored.is_ok());
    ASSERT_TRUE(restored->standard.is_some());
    ASSERT_TRUE(restored->standard->is_Cpp());
    EXPECT_EQ(restored->standard->as_Cpp().minimum, lito::manifest::CppStandard::Cpp26);
    ASSERT_EQ(restored->source_groups.len(), usize(2));
    const auto& c_group = restored->source_groups[usize {}];
    EXPECT_EQ(c_group.name.as_str(), "c-runtime"_str);
    ASSERT_TRUE(c_group.standard.is_some());
    ASSERT_TRUE(c_group.standard->is_C());
    EXPECT_EQ(c_group.standard->as_C().standard, lito::manifest::CStandard::C99);
    const auto& cpp_group = restored->source_groups[usize(1)];
    EXPECT_EQ(cpp_group.name.as_str(), "cpp-runtime"_str);
    ASSERT_TRUE(cpp_group.standard.is_some());
    ASSERT_TRUE(cpp_group.standard->is_Cpp());
    EXPECT_EQ(cpp_group.standard->as_Cpp().standard, lito::manifest::CppStandard::Cpp20);
    const auto& source = lito::manifest::package_target_source(restored->targets[usize {}]);
    EXPECT_EQ(source.discovery, lito::manifest::SourceDiscoveryMode::Module);
    EXPECT_EQ(source.source_groups.len(), usize(2));
}

TEST_F(Manifest, SourceGroupStandardErrorsRetainTheGroupField) {
    constexpr ref<str> standards[] = { "\"c18\""_str, "\"c++17\""_str, "17"_str };
    auto               index       = usize {};
    for (auto standard : standards) {
        SCOPED_TRACE(standard);
        auto contents = rstd::format(R"toml([package]
name = "invalid-group-standard"
version = "0.1.0"

[lib]
name = "invalid-group-standard"
module = "invalid.group.standard"
archive = "invalid-group-standard"
source-groups = ["runtime"]

[source-groups.runtime]
standard = {}
sources = ["runtime.cpp"]
)toml",
                                     standard);
        auto project  = manifest(rstd::format("invalid-group-standard-{}", index++).as_str(),
                                 contents.as_str());
        ASSERT_TRUE(project.is_ok());
        auto loaded = lito::manifest::load_package_manifest(project->root.as_path());
        ASSERT_TRUE(loaded.is_err());
        auto message = error_chain_text(rstd::move(loaded).unwrap_err());
        EXPECT_TRUE(message.as_str().contains("runtime"_str));
        EXPECT_TRUE(message.as_str().contains("standard"_str));
    }
}

TEST_F(Manifest, CPackagesRejectUnusedCppSourceGroups) {
    constexpr ref<str> standards[] = { "c99"_str, "c11"_str, "c17"_str, "c23"_str };
    for (auto standard : standards) {
        SCOPED_TRACE(standard);
        auto contents = rstd::format(R"toml([package]
name = "c-package-cpp-group"
version = "0.1.0"
standard = "{}"

[lib]
name = "c-package-cpp-group"
archive = "c-package-cpp-group"
source-groups = ["runtime"]

[source-groups.runtime]
sources = ["runtime.c"]

[source-groups.unused]
standard = "c++20"
sources = ["unused.cpp"]
)toml",
                                     standard);
        auto project =
            manifest(rstd::format("c-package-cpp-group-{}", standard).as_str(), contents.as_str());
        ASSERT_TRUE(project.is_ok());
        auto loaded = lito::manifest::load_package_manifest(project->root.as_path());
        ASSERT_TRUE(loaded.is_err());
        auto message = error_chain_text(rstd::move(loaded).unwrap_err());
        EXPECT_TRUE(message.as_str().contains("unused"_str));
        EXPECT_TRUE(message.as_str().contains("C packages"_str));
    }
}

TEST_F(Manifest, ModuleLayoutsAllowDirectAndConditionalSourceGroups) {
    const ProjectFile files[] = {
        { "lito.toml"_str, R"toml([package]
name = "group-layout"
version = "0.1.0"

[lib]
name = "group-layout"
module = "group.layout"
archive = "group-layout"
path = "custom/entry.cppm"
source-root = "custom"
source-groups = ["native"]
when = [{ condition = 'target.os == "linux"', source-groups = ["optional"] }]

[source-groups.native]
standard = "c99"
sources = ["native.c"]

[source-groups.optional]
sources = ["optional.cpp"]
)toml"_str },
        { "custom/entry.cppm"_str, "export module group.layout;\n"_str },
    };
    auto project = materialize("group-layout"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto loaded = lito::manifest::load_package_manifest(project->root.as_path());
    ASSERT_TRUE(loaded.is_ok());
    const auto& source = lito::manifest::package_target_source(loaded->targets[usize {}]);
    EXPECT_EQ(source.discovery, lito::manifest::SourceDiscoveryMode::Module);
    ASSERT_TRUE(source.entry.is_some());
    EXPECT_EQ(source.entry->as_path(), PathBuf::from("custom/entry.cppm"_str).as_path());
    ASSERT_TRUE(source.module_root.is_some());
    EXPECT_EQ(source.module_root->as_path(), PathBuf::from("custom"_str).as_path());
    EXPECT_TRUE(source.declared_sources.is_empty());
    ASSERT_EQ(source.source_groups.len(), usize(1));
    EXPECT_EQ(source.source_groups[usize {}].as_str(), "native"_str);
    ASSERT_EQ(source.conditions.len(), usize(1));
    EXPECT_EQ(source.conditions[usize {}].source_groups[usize {}].as_str(), "optional"_str);
}

TEST_F(Manifest, ExplicitSourcesStillRejectModuleLayouts) {
    constexpr ref<str> layouts[] = {
        "path = \"custom/entry.cppm\""_str,
        "source-root = \"custom\""_str,
    };
    auto index = usize {};
    for (auto layout : layouts) {
        auto contents = rstd::format(R"toml([package]
name = "explicit-layout"
version = "0.1.0"

[lib]
name = "explicit-layout"
module = "explicit.layout"
archive = "explicit-layout"
sources = ["explicit.cppm"]
{}
)toml",
                                     layout);
        auto project =
            manifest(rstd::format("explicit-layout-{}", index++).as_str(), contents.as_str());
        ASSERT_TRUE(project.is_ok());
        auto loaded = lito::manifest::load_package_manifest(project->root.as_path());
        ASSERT_TRUE(loaded.is_err());
        auto message = error_chain_text(rstd::move(loaded).unwrap_err());
        EXPECT_TRUE(message.as_str().contains("cannot be combined with sources"_str));
    }
}

TEST_F(Manifest, CSourceGroupsRejectModuleLayouts) {
    constexpr ref<str> layouts[] = {
        "path = \"runtime.c\""_str,
        "source-root = \"native\""_str,
    };
    auto index = usize {};
    for (auto layout : layouts) {
        auto contents = rstd::format(R"toml([package]
name = "c-group-layout"
version = "0.1.0"
standard = "c17"

[lib]
name = "c-group-layout"
archive = "c-group-layout"
source-groups = ["runtime"]
{}

[source-groups.runtime]
standard = "c99"
sources = ["runtime.c"]
)toml",
                                     layout);
        auto project =
            manifest(rstd::format("c-group-layout-{}", index++).as_str(), contents.as_str());
        ASSERT_TRUE(project.is_ok());
        auto loaded = lito::manifest::load_package_manifest(project->root.as_path());
        ASSERT_TRUE(loaded.is_err());
        auto message = error_chain_text(rstd::move(loaded).unwrap_err());
        EXPECT_TRUE(message.as_str().contains("require a C++ package"_str));
    }
}

TEST_F(Manifest, TargetConditionsPreserveFirstFailureAndIndex) {
    struct InvalidCondition {
        ref<str> declaration;
        ref<str> diagnostic;
    };
    const InvalidCondition cases[] = {
        { "condition = 'target.os =='\nsource-groups = ['runtime']"_str,
          "lib.when[1].condition"_str },
        { "condition = 'target.os == \"macos\"'\nsource-groups = ['runtime', 'runtime']"_str,
          "lib.when[1].source-groups[1]"_str },
        { "condition = 'target.os == \"macos\"'\nsource-groups = []"_str,
          "lib.when[1].source-groups"_str },
    };
    auto index = usize {};
    for (const auto& item : cases) {
        SCOPED_TRACE(item.declaration);
        auto contents = rstd::format(R"toml([package]
name = "conditions"
version = "0.1.0"
[source-groups.runtime]
sources = ["src/runtime.c"]
[lib]
name = "conditions"
archive = "conditions"
source-groups = ["runtime"]
[[lib.when]]
condition = 'target.os == "linux"'
source-groups = ["runtime"]
[[lib.when]]
{}
[[lib.when]]
condition = 'target.os =='
source-groups = ["runtime"]
)toml",
                                     item.declaration);
        auto project =
            manifest(rstd::format("condition-first-error-{}", index++).as_str(), contents.as_str());
        ASSERT_TRUE(project.is_ok());
        auto loaded = lito::manifest::load_package_manifest(project->root.as_path());
        ASSERT_TRUE(loaded.is_err());
        auto error = error_chain_text(rstd::move(loaded).unwrap_err());
        EXPECT_TRUE(error.as_str().contains(item.diagnostic)) << error;
        EXPECT_FALSE(error.as_str().contains("lib.when[2]"_str));
    }
}

TEST_F(Manifest, ParsesConditionalUsageFeaturesAndDependencyRequests) {
    auto project = manifest("conditional-features"_str, R"toml([package]
name = "fixture-conditional-features"
version = "0.1.0"

[lib]
name = "fixture-conditional-features"
module = "fixture.conditional.features"
archive = "fixture_conditional_features"
sources = ["src/lib.cppm"]

[features.ffi]
default = true

[[when]]
condition = 'target.os == "linux" && feature.ffi'

[when.usage]
private-definitions = ["FIXTURE_LINUX"]

[dependencies.fixture-dependency]
path = "dependency"
features = ["api"]
default-features = false
)toml"_str);
    ASSERT_TRUE(project.is_ok());
    auto loaded = lito::manifest::load_package_manifest(project->root.as_path());
    ASSERT_TRUE(loaded.is_ok());
    ASSERT_EQ(loaded->conditions.len(), usize(1));
    ASSERT_EQ(loaded->features.len(), usize(1));
    EXPECT_TRUE(loaded->features[usize {}].default_enabled);
    EXPECT_EQ(loaded->features[usize {}].macro_name, "LITO_FEAT_FFI"_str);
    ASSERT_EQ(loaded->dependencies.len(), usize(1));
    ASSERT_TRUE(loaded->dependencies[usize {}].default_features.is_some());
    EXPECT_FALSE(*loaded->dependencies[usize {}].default_features);
    ASSERT_TRUE(loaded->dependencies[usize {}].features.is_some());
    ASSERT_EQ(loaded->dependencies[usize {}].features->len(), usize(1));
    EXPECT_EQ((*loaded->dependencies[usize {}].features)[usize {}], "api"_str);
}

TEST_F(Manifest, ParsesFeatureEnablesForWorkspaceAndDevelopmentDependencies) {
    auto project = manifest("feature-enables-workspace"_str, R"toml([package]
name = "consumer"
version = "0.1.0"

[[bin]]
name = "consumer"
link-stdlib = false

[features.bridge]
default = true
enables = ["normal/bridge", "development/check"]

[dependencies]
normal = { workspace = true }
[dev-dependencies]
development = { version = "0.1" }
)toml"_str);
    ASSERT_TRUE(project.is_ok());
    auto loaded = lito::manifest::load_package_manifest(project->root.as_path());
    ASSERT_TRUE(loaded.is_ok());
    ASSERT_EQ(loaded->features.len(), usize(1));
    const auto& feature = loaded->features[usize {}];
    EXPECT_TRUE(feature.default_enabled);
    ASSERT_EQ(feature.enables.len(), usize(2));
    EXPECT_EQ(feature.enables[usize {}].dependency, "normal"_str);
    EXPECT_EQ(feature.enables[usize {}].feature, "bridge"_str);
    EXPECT_EQ(feature.enables[usize(1)].dependency, "development"_str);
    EXPECT_EQ(feature.enables[usize(1)].feature, "check"_str);
}

TEST_F(Manifest, FeatureEnablesRejectInvalidReferences) {
    constexpr ref<str> entries[] = {
        "\"\""_str,
        "\"normal\""_str,
        "\"/bridge\""_str,
        "\"normal/\""_str,
        "\"normal/bridge/extra\""_str,
        "\"normal?/bridge\""_str,
        "\"dep:normal/bridge\""_str,
        "\"normal/1bridge\""_str,
        "\"normal/bridge\", \"normal/bridge\""_str,
        "\"absent/bridge\""_str,
        "\"external/bridge\""_str,
    };
    usize index {};
    for (auto entry : entries) {
        SCOPED_TRACE(entry);
        auto contents = rstd::format(R"toml([package]
name = "consumer"
version = "0.1.0"
[[bin]]
name = "consumer"
[features.bridge]
enables = [{}]
[dependencies.normal]
version = "0.1"
[runtime-dependencies.runtime]
version = "0.1"
[external-dependencies.pkg-config.external]
module = "external"
)toml",
                                     entry);
        auto project  = manifest(rstd::format("feature-enables-invalid-{}", index++).as_str(),
                                 contents.as_str());
        ASSERT_TRUE(project.is_ok());
        auto loaded = lito::manifest::load_package_manifest(project->root.as_path());
        ASSERT_TRUE(loaded.is_err());
        const auto& error = loaded.unwrap_err();
        ASSERT_TRUE(error.is_File());
        const auto& cause = error.as_File().source.cause;
        ASSERT_TRUE(cause.is_Schema());
        const auto& schema = cause.as_Schema().source;
        if (schema.is_Data()) {
            EXPECT_EQ(schema.as_Data().source.kind(), rstd::serde::ErrorKind::InvalidValue);
            auto path = schema.as_Data().source.path().segments();
            ASSERT_EQ(path.len(), usize(4));
            EXPECT_EQ(path[usize {}].name().unwrap(), "features"_str);
            EXPECT_EQ(path[usize(1)].name().unwrap(), "bridge"_str);
            EXPECT_EQ(path[usize(2)].name().unwrap(), "enables"_str);
        } else {
            ASSERT_TRUE(schema.is_Domain());
            EXPECT_TRUE(schema.as_Domain().message.as_str().contains("enables"_str));
        }
    }
}

TEST_F(Manifest, FeatureEnablesSurviveStandalonePackaging) {
    auto project = manifest("feature-enables"_str, R"toml([package]
name = "consumer"
version = "0.1.0"
[[bin]]
name = "consumer"
link-stdlib = false
[features.bridge]
default = true
enables = ["normal/bridge", "development/check"]
[dependencies]
normal = { version = "0.1", condition = "feature.bridge" }
[dev-dependencies]
development = { version = "0.1" }
)toml"_str);
    ASSERT_TRUE(project.is_ok());
    auto loaded = lito::manifest::load_package_manifest(project->root.as_path());
    ASSERT_TRUE(loaded.is_ok());
    auto serialized = lito::manifest::serialize_standalone_package_manifest(
        *loaded,
        lito::manifest::StandaloneManifestOptions {
            .owner_registry =
                lito::registry::RegistryId::parse("https://registry.example/"_str).unwrap(),
        });
    ASSERT_TRUE(serialized.is_ok());
    auto copy = manifest("feature-enables-copy"_str, serialized->as_str());
    ASSERT_TRUE(copy.is_ok());
    auto reloaded = lito::manifest::load_package_manifest(copy->root.as_path());
    ASSERT_TRUE(reloaded.is_ok());
    ASSERT_EQ(reloaded->features.len(), usize(1));
    const auto& feature = reloaded->features[usize {}];
    EXPECT_TRUE(feature.default_enabled);
    ASSERT_EQ(feature.enables.len(), usize(2));
    EXPECT_EQ(feature.enables[usize {}].dependency, "normal"_str);
    EXPECT_EQ(feature.enables[usize {}].feature, "bridge"_str);
    EXPECT_EQ(feature.enables[usize(1)].dependency, "development"_str);
    EXPECT_EQ(feature.enables[usize(1)].feature, "check"_str);
}

TEST_F(Manifest, UsageSeparatesLocalOptionsFromTypedLinkRequirements) {
    auto project = manifest("typed-usage"_str, R"toml([package]
name = "fixture-typed-usage"
version = "0.1.0"

[lib]
name = "fixture-typed-usage"
archive = "fixture.typed_usage"
module = "fixture.typed_usage"
sources = ["lib.cppm"]

[usage]
options = ["-Wall"]
linker-options = ["-Wl,--as-needed"]
threads = true
system-libraries = ["dl", "user32"]
frameworks = ["CoreAudio", "Foundation"]
)toml"_str);
    ASSERT_TRUE(project.is_ok());
    auto loaded = lito::manifest::load_package_manifest(project->root.as_path());
    ASSERT_TRUE(loaded.is_ok());
    ASSERT_EQ(loaded->usage.options.len(), usize(1));
    EXPECT_EQ(loaded->usage.options[usize {}].as_str(), "-Wall"_str);
    ASSERT_EQ(loaded->usage.linker_options.len(), usize(1));
    EXPECT_TRUE(loaded->usage.threads);
    ASSERT_EQ(loaded->usage.system_libraries.len(), usize(2));
    EXPECT_EQ(loaded->usage.system_libraries[usize {}].as_str(), "dl"_str);
    EXPECT_EQ(loaded->usage.system_libraries[usize(1)].as_str(), "user32"_str);
    ASSERT_EQ(loaded->usage.frameworks.len(), usize(2));
    EXPECT_EQ(loaded->usage.frameworks[usize {}].name.as_str(), "CoreAudio"_str);
    EXPECT_EQ(loaded->usage.frameworks[usize(1)].name.as_str(), "Foundation"_str);
    EXPECT_EQ(loaded->usage.frameworks[usize {}].source.as_str(), "manifest.usage.frameworks"_str);
}

TEST_F(Manifest, RejectsEmptyFrameworkUsage) {
    auto project = manifest("empty-framework-usage"_str, R"toml([package]
name = "fixture-empty-framework-usage"
version = "0.1.0"

[lib]
name = "fixture-empty-framework-usage"
archive = "fixture.empty_framework_usage"
module = "fixture.empty_framework_usage"
sources = ["lib.cppm"]

[usage]
frameworks = []
)toml"_str);
    ASSERT_TRUE(project.is_ok());
    auto loaded = lito::manifest::load_package_manifest(project->root.as_path());
    EXPECT_TRUE(loaded.is_err());
}

TEST_F(Manifest, PathBuildToolsHaveExplicitSources) {
    constexpr ref<str> paths[] = { "generator"_str,
                                   "tools/generator"_str,
                                   "/opt/tools/generator"_str };
    auto               index   = usize {};
    for (auto path : paths) {
        auto text =
            rstd::format("[package]\nname = \"path-tool\"\nversion = \"0.1.0\"\n"
                         "[[bin]]\nname = \"tool\"\nsources = [\"main.cpp\"]\nlink-stdlib = false\n"
                         "[build-tools.generator]\npath = \"{}\"\n",
                         path);
        auto project = manifest(rstd::format("path-tool-{}", index++).as_str(), text.as_str());
        ASSERT_TRUE(project.is_ok());
        auto loaded = lito::manifest::load_package_manifest(project->root.as_path());
        ASSERT_TRUE(loaded.is_ok());
        ASSERT_EQ(loaded->build_tools.len(), usize(1));
        const auto& tool = loaded->build_tools[usize {}];
        ASSERT_TRUE(tool.source.is_Path());
        EXPECT_EQ(tool.source.as_Path().requested.as_path(), PathBuf::from(path).as_path());
    }
}

TEST_F(Manifest, RejectsAmbiguousOrEmptyBuildToolSources) {
    constexpr ref<str> declarations[] = {
        "path = \"\""_str,
        "path = \"generator\"\nversion = \"\""_str,
        "path = \"generator\"\nexecutable = \"\""_str,
        "path = \"generator\"\narchives = {}"_str,
        ""_str,
    };
    auto index = usize {};
    for (auto declaration : declarations) {
        auto text =
            rstd::format("[package]\nname = \"invalid-tool\"\nversion = \"0.1.0\"\n"
                         "[[bin]]\nname = \"tool\"\nsources = [\"main.cpp\"]\nlink-stdlib = false\n"
                         "[build-tools.generator]\n{}\n",
                         declaration);
        auto project = manifest(rstd::format("invalid-tool-{}", index++).as_str(), text.as_str());
        ASSERT_TRUE(project.is_ok());
        EXPECT_TRUE(lito::manifest::load_package_manifest(project->root.as_path()).is_err());
    }
}
TEST_F(Manifest, WorkspaceDependencyDefinitionsRejectConditions) {
    auto project = manifest("workspace-condition-invalid"_str, R"toml([workspace]
name = "condition-workspace"
members = ["member"]
[workspace.dependencies]
dependency = { version = "0.1", condition = "true" }
)toml"_str);
    ASSERT_TRUE(project.is_ok());
    auto loaded = lito::manifest::load_manifest_document(project->root.as_path());
    ASSERT_TRUE(loaded.is_err());
    EXPECT_TRUE(error_chain_text(loaded.unwrap_err()).as_str().contains("condition"_str));
}

TEST_F(Manifest, PackageManifestOwnsHostBuildToolsAndRuntimeResources) {
    auto project = manifest("build-tools"_str, R"toml([package]
name = "build-tool-valid"
version = "0.1.0"

[[bin]]
link-stdlib = false
name = "tool-consumer"
sources = ["main.cpp"]
resources = [
  { name = "frontend", root = "generated", path = "frontend/default" },
]

[build-tools.generator]
version = "1.2.3"
executable = "bin/generator"

[build-tools.generator.archives.linux-x86_64]
url = "https://example.com/generator-x86_64.tgz"
sha256 = "0000000000000000000000000000000000000000000000000000000000000000"

[build-tools.generator.archives.linux-aarch64]
url = "https://example.com/generator-aarch64.tgz"
sha256 = "1111111111111111111111111111111111111111111111111111111111111111"
)toml"_str);
    ASSERT_TRUE(project.is_ok());
    auto loaded = lito::manifest::load_package_manifest(project->root.as_path());
    ASSERT_TRUE(loaded.is_ok());
    ASSERT_EQ(loaded->build_tools.len(), usize(1));
    const auto& tool = loaded->build_tools[usize {}];
    EXPECT_EQ(tool.alias.as_str(), "generator"_str);
    EXPECT_EQ(tool.source.as_Archive().recipe.version.as_str(), "1.2.3"_str);
    EXPECT_EQ(tool.source.as_Archive().recipe.executable.as_path(),
              PathBuf::from("bin/generator"_str).as_path());
    ASSERT_EQ(tool.source.as_Archive().recipe.archives.len(), usize(2));
    auto has_x86_64  = false;
    auto has_aarch64 = false;
    for (const auto& archive : tool.source.as_Archive().recipe.archives) {
        EXPECT_EQ(archive.host.os.as_str(), "linux"_str);
        if (archive.host.architecture == lito::system::Architecture::X86_64) has_x86_64 = true;
        if (archive.host.architecture == lito::system::Architecture::Aarch64) has_aarch64 = true;
    }
    EXPECT_TRUE(has_x86_64);
    EXPECT_TRUE(has_aarch64);

    ASSERT_EQ(loaded->targets.len(), usize(1));
    auto resources = lito::manifest::package_target_resources(loaded->targets[usize {}]);
    ASSERT_TRUE(resources.is_some());
    ASSERT_EQ((**resources).len(), usize(1));
    EXPECT_EQ((**resources)[usize {}].name.as_str(), "frontend"_str);
    EXPECT_EQ((**resources)[usize {}].path.as_path(),
              PathBuf::from("frontend/default"_str).as_path());

    auto selected = lito::select_host_build_tool_archive(
        tool,
        lito::system::HostInfo {
            .architecture = lito::system::Architecture::Aarch64,
            .os           = "linux"_Str,
        });
    ASSERT_TRUE(selected.is_ok());
    EXPECT_EQ((**selected).sha256.to_hex().as_str(),
              "1111111111111111111111111111111111111111111111111111111111111111"_str);

    auto unsupported =
        lito::select_host_build_tool_archive(tool,
                                             lito::system::HostInfo {
                                                 .architecture = lito::system::Architecture::X86_64,
                                                 .os           = "windows"_Str,
                                             });
    ASSERT_TRUE(unsupported.is_err());
    EXPECT_TRUE(unsupported.unwrap_err().is_UnsupportedHost());
    loaded->build_tools.push(lito::manifest::BuildToolRequirement {
        .alias  = "local"_Str,
        .source = lito::manifest::BuildToolSource::Path(PathBuf::from("missing-local-tool"_str)),
    });
    auto graph = lito::package::ResolvedPackageGraph {};
    graph.packages.push(lito::package::ResolvedPackage {
        .manifest = rstd::move(loaded).unwrap(),
    });
    auto host = lito::system::HostInfo {
        .architecture = lito::system::Architecture::X86_64,
        .os           = "linux"_Str,
    };
    auto requests =
        lito::resolve_host_build_tool_archives(graph, strings("build-tool-valid"_str), host);
    ASSERT_TRUE(requests.is_ok());
    ASSERT_EQ(requests->len(), usize(1));
    EXPECT_EQ((*requests)[usize {}].name.as_str(), "generator"_str);
    graph.packages[usize {}].manifest.build_tools.clear();
    graph.packages[usize {}].manifest.build_tools.push(lito::manifest::BuildToolRequirement {
        .alias  = "local"_Str,
        .source = lito::manifest::BuildToolSource::Path(PathBuf::from("missing-local-tool"_str)),
    });
    auto local_only =
        lito::resolve_host_build_tool_archives(graph, strings("build-tool-valid"_str), host);
    ASSERT_TRUE(local_only.is_ok());
    EXPECT_TRUE(local_only->is_empty());
}

TEST_F(Manifest, ScriptPackageHasFixedEntryAndBuiltinDependencySource) {
    constexpr ProjectFile files[] = {
        {
            "lito.toml"_str,
            R"toml([package]
name = "fixture-lua-package"
version = "0.1.0"

[script]
supports = ["build", "install"]

[dependencies.lito-example]
builtin = "example"
)toml"_str,
        },
        { "lib.lua"_str, "return { enabled = true }\n"_str },
    };
    auto project = materialize("lua-package"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto loaded = lito::manifest::load_package_manifest(project->root.as_path());
    ASSERT_TRUE(loaded.is_ok());
    EXPECT_TRUE(loaded->targets.is_empty());
    ASSERT_TRUE(loaded->script.is_some());
    ASSERT_EQ(loaded->script->supports.len(), usize(2));
    ASSERT_EQ(loaded->dependencies.len(), usize(1));
    EXPECT_EQ(loaded->dependencies[usize {}].name.as_str(), "lito-example"_str);
    EXPECT_TRUE(loaded->dependencies[usize {}].source.resolution.is_Builtin());
    EXPECT_EQ(loaded->dependencies[usize {}].source.resolution.as_Builtin().id.as_str(),
              "example"_str);
}

TEST_F(Manifest, ManifestLocatorPrefersLitoAndAcceptsLegacyTenon) {
    auto legacy_project = manifest("legacy-name"_str,
                                   R"toml([package]
name = "legacy-manifest"
version = "0.1.0"

[lib]
name = "legacy-manifest"
module = "fixture.manifest.legacy"
archive = "fixture.manifest.legacy"
)toml"_str,
                                   "tenon.toml"_str);
    ASSERT_TRUE(legacy_project.is_ok());
    auto legacy = lito::manifest::load_package_manifest(legacy_project->root.as_path());
    ASSERT_TRUE(legacy.is_ok());
    EXPECT_EQ(legacy->name.as_str(), "legacy-manifest"_str);

    auto preferred_project = manifest("preferred-name"_str, R"toml([package]
name = "preferred-manifest"
version = "0.1.0"

[lib]
name = "preferred-manifest"
module = "fixture.manifest.preferred"
archive = "fixture.manifest.preferred"
)toml"_str);
    ASSERT_TRUE(preferred_project.is_ok());
    auto preferred = lito::manifest::load_package_manifest(preferred_project->root.as_path());
    ASSERT_TRUE(preferred.is_ok());
    EXPECT_EQ(preferred->name.as_str(), "preferred-manifest"_str);
}

TEST_F(Manifest, PackageSourceRootIsIndependentFromWorkspaceMemberDirectory) {
    const ProjectFile files[] = {
        {
            "lito.toml"_str,
            R"toml([workspace]
name = "fixture-shared-source-root"
members = ["packages/library"]

[workspace.package]
version = "0.1.0"
)toml"_str,
        },
        {
            "packages/library/lito.toml"_str,
            R"toml([package]
name = "fixture-shared-source-root-library"
version.workspace = true
source-root = "../.."

[lib]
name = "fixture-shared-source-root-library"
module = "fixture.shared_source_root"
archive = "fixture-shared-source-root"
sources = ["src/shared.cppm"]
)toml"_str,
        },
    };
    auto project = materialize("shared-source-root"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto package = project->root.join(PathBuf::from("packages/library"_str).as_path());
    auto loaded  = lito::manifest::load_package_manifest(package.as_path());
    ASSERT_TRUE(loaded.is_ok());
    EXPECT_NE(loaded->root.as_path(), loaded->source_root.as_path());
    EXPECT_EQ(loaded->source_root.as_path(), project->root.as_path());
}

TEST_F(Manifest, ManifestGitCommitIsTypedAndValidated) {
    auto project = manifest("git-commit"_str, R"toml([package]
name = "fixture-git-commit"
version = "0.1.0"

[lib]
name = "fixture-git-commit"
module = "fixture.git.commit"
archive = "fixture.git.commit"
sources = ["source.cppm"]

[dependencies.fixture-dependency]
git = "https://example.invalid/dependency.git"
commit = "0123456789abcdef0123456789abcdef01234567"
)toml"_str);
    ASSERT_TRUE(project.is_ok());
    auto loaded = lito::manifest::load_package_manifest(project->root.as_path());
    ASSERT_TRUE(loaded.is_ok());
    ASSERT_EQ(loaded->dependencies.len(), usize(1));
    const auto& source = loaded->dependencies[usize {}].source.resolution;
    ASSERT_TRUE(source.is_Git());
    EXPECT_EQ(source.as_Git().reference.kind, lito::source::GitReferenceKind::Commit);
    EXPECT_EQ(source.as_Git().reference.value.as_str(),
              "0123456789abcdef0123456789abcdef01234567"_str);
}

TEST_F(Manifest, RegistryDependencyEditReplacesOnlyTheSourceSelection) {
    auto project = manifest("registry-dependency-edit"_str, R"toml(# normalized by manifest edits
[package]
name = "fixture-registry-dependency-edit"
version = "0.1.0"

[lib]
name = "fixture-registry-dependency-edit"
module = "fixture.registry_dependency_edit"
archive = "fixture-registry-dependency-edit"

[dependencies.sample]
git = "https://example.invalid/sample.git"
tag = "v1"
pub = true
)toml"_str);
    ASSERT_TRUE(project.is_ok());
    auto package     = lito::registry::RegistryPackageName::parse("sample"_str);
    auto requirement = lito::registry::VersionRequirement::parse("0.4"_str);
    ASSERT_TRUE(package.is_ok());
    ASSERT_TRUE(requirement.is_ok());
    auto edited = lito::manifest::add_registry_dependency(
        project->root.as_path(), *package, *requirement, Some("litocpp"_Str));
    ASSERT_TRUE(edited.is_ok());

    auto loaded = lito::manifest::load_package_manifest(project->root.as_path());
    ASSERT_TRUE(loaded.is_ok());
    ASSERT_EQ(loaded->dependencies.len(), usize(1));
    const auto& dependency = loaded->dependencies[usize {}];
    ASSERT_TRUE(dependency.source.resolution.is_Registry());
    EXPECT_EQ(dependency.name.as_str(), "sample"_str);
    EXPECT_EQ(dependency.source.resolution.as_Registry().registry->as_str(), "litocpp"_str);
    EXPECT_EQ(dependency.source.resolution.as_Registry().requirement.text(), "0.4"_str);
    EXPECT_TRUE(dependency.usage.is_none());
    ASSERT_TRUE(dependency.is_public.is_some());
    EXPECT_TRUE(*dependency.is_public);

    auto contents = rstd::fs::read_to_string(edited->path.as_path());
    ASSERT_TRUE(contents.is_ok());
    EXPECT_FALSE(contents->as_str().contains("example.invalid"_str));
    EXPECT_FALSE(contents->as_str().contains("# normalized"_str));
}

TEST_F(Manifest, RegistryDependencyEditUsesAndPromotesVersionShorthand) {
    auto project = manifest("registry-dependency-shorthand-edit"_str, R"toml([package]
name = "fixture-registry-dependency-shorthand-edit"
version = "0.1.0"

[[bin]]
name = "fixture-registry-dependency-shorthand-edit"
link-stdlib = false
)toml"_str);
    ASSERT_TRUE(project.is_ok());
    auto package = lito::registry::RegistryPackageName::parse("sample"_str);
    ASSERT_TRUE(package.is_ok());

    auto initial_requirement = lito::registry::VersionRequirement::parse("0.4"_str);
    ASSERT_TRUE(initial_requirement.is_ok());
    auto added = lito::manifest::add_registry_dependency(
        project->root.as_path(), *package, *initial_requirement);
    ASSERT_TRUE(added.is_ok());
    auto contents = rstd::fs::read_to_string(added->path.as_path());
    ASSERT_TRUE(contents.is_ok());
    EXPECT_TRUE(contents->as_str().contains("sample = \"0.4\""_str));

    auto updated_requirement = lito::registry::VersionRequirement::parse("^0.5"_str);
    ASSERT_TRUE(updated_requirement.is_ok());
    auto updated = lito::manifest::add_registry_dependency(
        project->root.as_path(), *package, *updated_requirement);
    ASSERT_TRUE(updated.is_ok());
    contents = rstd::fs::read_to_string(updated->path.as_path());
    ASSERT_TRUE(contents.is_ok());
    EXPECT_TRUE(contents->as_str().contains("sample = \"^0.5\""_str));

    auto promoted = lito::manifest::add_registry_dependency(
        project->root.as_path(), *package, *updated_requirement, Some("litocpp"_Str));
    ASSERT_TRUE(promoted.is_ok());
    auto loaded = lito::manifest::load_package_manifest(project->root.as_path());
    ASSERT_TRUE(loaded.is_ok());
    ASSERT_EQ(loaded->dependencies.len(), usize(1));
    ASSERT_TRUE(loaded->dependencies[usize {}].source.resolution.is_Registry());
    const auto& source = loaded->dependencies[usize {}].source.resolution.as_Registry();
    ASSERT_TRUE(source.registry.is_some());
    EXPECT_EQ(source.registry->as_str(), "litocpp"_str);
    EXPECT_EQ(source.requirement.text(), "^0.5"_str);
}

TEST_F(Manifest, ProjectInitializationCreatesALoadableBinaryPackage) {
    auto root        = source_root("initialized-package"_str);
    auto initialized = lito::manifest::initialize_project(root.as_path());
    ASSERT_TRUE(initialized.is_ok());
    EXPECT_EQ(initialized->package.as_str(), "initialized-package"_str);
    EXPECT_EQ(initialized->root.as_path(), root.as_path());

    auto manifest =
        rstd::fs::read_to_string(root.join(PathBuf::from("lito.toml"_str).as_path()).as_path());
    ASSERT_TRUE(manifest.is_ok());
    EXPECT_TRUE(manifest->as_str().contains("name = \"initialized-package\""_str));
    auto source =
        rstd::fs::read_to_string(root.join(PathBuf::from("src/main.cpp"_str).as_path()).as_path());
    ASSERT_TRUE(source.is_ok());
    EXPECT_TRUE(source->as_str().contains("Hello, world!"_str));

    auto package = lito::manifest::load_package_manifest(root.as_path());
    ASSERT_TRUE(package.is_ok());
    EXPECT_EQ(package->name.as_str(), "initialized-package"_str);
    ASSERT_EQ(package->targets.len(), usize(1));
    EXPECT_TRUE(package->targets[usize {}].is_Binary());
}

TEST_F(Manifest, ProjectInitializationAcceptsAnEmptyDirectoryAndRejectsContent) {
    auto empty = source_root("invalid.directory"_str);
    ASSERT_TRUE(rstd::fs::create_dir(empty.as_path()).is_ok());
    auto initialized =
        lito::manifest::initialize_project(empty.as_path(), Some("explicit-name"_Str));
    ASSERT_TRUE(initialized.is_ok());
    EXPECT_EQ(initialized->package.as_str(), "explicit-name"_str);

    auto occupied = source_root("occupied"_str);
    ASSERT_TRUE(rstd::fs::create_dir(occupied.as_path()).is_ok());
    auto sentinel = occupied.join(PathBuf::from("keep.txt"_str).as_path());
    ASSERT_TRUE(rstd::fs::write(sentinel.as_path(), "keep"_str.as_bytes()).is_ok());
    auto rejected = lito::manifest::initialize_project(occupied.as_path());
    ASSERT_TRUE(rejected.is_err());
    EXPECT_EQ(rstd::fs::read_to_string(sentinel.as_path()).unwrap().as_str(), "keep"_str);
}

TEST_F(Manifest, PluginTargetUsesThePackageName) {
    auto project = manifest("compiler-plugin"_str, R"toml([package]
name = "fixture-compiler-plugin"
version = "0.1.0"

[plugin]
module = "fixture.compiler_plugin"
sources = ["src/lib.cppm", "src/plugin.cpp"]
)toml"_str);
    ASSERT_TRUE(project.is_ok());
    auto loaded = lito::manifest::load_package_manifest(project->root.as_path());
    ASSERT_TRUE(loaded.is_ok());
    ASSERT_EQ(loaded->targets.len(), usize(1));
    ASSERT_TRUE(loaded->targets[usize {}].is_Plugin());
    EXPECT_EQ(loaded->targets[usize {}].as_Plugin().name.as_str(), "fixture-compiler-plugin"_str);
    EXPECT_FALSE(loaded->targets[usize {}].as_Plugin().attribute_only);
    EXPECT_TRUE(loaded->targets[usize {}].as_Plugin().attributes.is_empty());
    EXPECT_TRUE(loaded->targets[usize {}].as_Plugin().outputs.is_empty());

    constexpr ref<str> invalid[] = {
        R"toml([package]
name = "fixture-plugin-with-action"
version = "0.1.0"
[plugin]
module = "fixture.plugin_with_action"
action = "legacy-action"
)toml"_str,
        R"toml([package]
name = "fixture-c-plugin"
version = "0.1.0"
standard = "c17"
[plugin]
sources = ["src/plugin.c"]
)toml"_str,
        R"toml([package]
name = "fixture-mixed-plugin"
version = "0.1.0"
[lib]
module = "fixture.mixed_plugin"
[plugin]
module = "fixture.mixed_plugin_support"
)toml"_str,
    };
    auto index = usize {};
    for (auto contents : invalid) {
        auto invalid_project =
            manifest(rstd::format("invalid-plugin-{}", index).as_str(), contents);
        ASSERT_TRUE(invalid_project.is_ok());
        EXPECT_TRUE(
            lito::manifest::load_package_manifest(invalid_project->root.as_path()).is_err());
        ++index;
    }
}

TEST_F(Manifest, LitoVersionAndLlvmDevSurvivePackaging) {
    auto make = [&](ref<str> name, ref<str> fields, ref<str> target) {
        return manifest(name,
                        rstd::format("[package]\nname = \"example\"\nversion = \"0.1.0\"\n{}\n{}\n",
                                     fields,
                                     target)
                            .as_str());
    };
    auto check = [&](ref<str> name, bool enabled) {
        auto project = make(name,
                            enabled ? "lito-version = \"0.8.17\""_str : ""_str,
                            enabled ? "[lib]\nmodule = \"example\"\nllvm-dev = true"_str
                                    : "[lib]\nmodule = \"example\""_str);
        ASSERT_TRUE(project.is_ok());
        auto loaded = lito::manifest::load_package_manifest(project->root.as_path());
        ASSERT_TRUE(loaded.is_ok());
        auto serialized = lito::manifest::serialize_standalone_package_manifest(
            *loaded,
            lito::manifest::StandaloneManifestOptions {
                .owner_registry =
                    lito::registry::RegistryId::parse("https://registry.example/"_str).unwrap(),
            });
        ASSERT_TRUE(serialized.is_ok());
        auto copy = manifest(rstd::format("{}-copy", name).as_str(), serialized->as_str());
        ASSERT_TRUE(copy.is_ok());
        auto restored = lito::manifest::load_package_manifest(copy->root.as_path());
        ASSERT_TRUE(restored.is_ok());
        ASSERT_EQ(restored->lito_version.is_some(), enabled);
        if (enabled) EXPECT_EQ(restored->lito_version->text().as_str(), "0.8.17"_str);
        ASSERT_EQ(restored->targets.len(), usize(1));
        EXPECT_EQ(restored->targets[usize {}].as_Library().llvm_dev, enabled);
    };
    check("private-sdk"_str, true);
    check("plain-library"_str, false);
    const struct {
        ref<str> fields;
        ref<str> target;
        ref<str> error;
    } cases[] = {
        { "lito-version = \"9999.0.0\""_str,
          "[plugin]\nmodule = \"example\""_str,
          "requires Lito 9999.0.0"_str },
        { "lito-version = \"0.8\""_str,
          "[pmacro]\nmodule = \"example\""_str,
          "package.lito-version"_str },
        { "lito-version = \">=0.1.0\""_str,
          "[lib]\nmodule = \"example\""_str,
          "package.lito-version"_str },
        { "standard = \"c17\""_str,
          "[lib]\nllvm-dev = true"_str,
          "llvm-dev requires a C++ library"_str },
        { ""_str, "[plugin]\nmodule = \"example\"\nllvm-dev = true"_str, "llvm-dev"_str },
    };
    auto index = usize {};
    for (const auto& item : cases) {
        SCOPED_TRACE(item.fields);
        auto project =
            make(rstd::format("invalid-compiler-{}", index++).as_str(), item.fields, item.target);
        ASSERT_TRUE(project.is_ok());
        auto loaded = lito::manifest::load_package_manifest(project->root.as_path());
        ASSERT_TRUE(loaded.is_err());
        auto error = error_chain_text(loaded.unwrap_err());
        EXPECT_TRUE(error.as_str().contains(item.error)) << error.as_str();
    }
}

TEST_F(Manifest, AttributePrefixGrantsSurviveStandalonePackaging) {
    auto make = [&](ref<str> name, ref<str> owner, ref<str> fields) {
        return manifest(
            name,
            rstd::format(
                "[package]\nname = \"{}\"\nversion = \"0.1.0\"\n{}\n[lib]\nmodule = \"ui\"\n",
                owner,
                fields)
                .as_str());
    };
    const ref<str> declarations[] = {
        ""_str,
        "[package.attribute-prefix]\nallow = []"_str,
        "[package.attribute-prefix]\nallow = [\"widget-plugin\", \"ui_preview\"]"_str,
    };
    auto index = usize {};
    for (auto fields : declarations) {
        SCOPED_TRACE(fields);
        auto project = make(rstd::format("attribute-grants-{}", index).as_str(), "ui"_str, fields);
        ASSERT_TRUE(project.is_ok());
        auto loaded = lito::manifest::load_package_manifest(project->root.as_path());
        ASSERT_TRUE(loaded.is_ok());
        EXPECT_TRUE(loaded->dependencies.is_empty());
        auto serialized = lito::manifest::serialize_standalone_package_manifest(
            *loaded,
            lito::manifest::StandaloneManifestOptions {
                .owner_registry =
                    lito::registry::RegistryId::parse("https://registry.example/"_str).unwrap(),
            });
        ASSERT_TRUE(serialized.is_ok());
        auto copy = manifest(rstd::format("grants-copy-{}", index).as_str(), serialized->as_str());
        ASSERT_TRUE(copy.is_ok());
        auto restored = lito::manifest::load_package_manifest(copy->root.as_path());
        ASSERT_TRUE(restored.is_ok());
        const auto& allow = restored->attribute_prefix_allow;
        ASSERT_EQ(allow.is_some(), index != usize {});
        if (index == usize(1)) EXPECT_TRUE(allow->is_empty());
        if (index == usize(2)) {
            ASSERT_EQ(allow->len(), usize(2));
            EXPECT_EQ((*allow)[usize {}].as_str(), "widget-plugin"_str);
            EXPECT_EQ((*allow)[usize(1)].as_str(), "ui_preview"_str);
        }
        ++index;
    }
    const struct {
        ref<str> owner;
        ref<str> fields;
    } invalid[] = {
        { "ui"_str, ""_str },
        { "ui"_str, "allow = true"_str },
        { "ui"_str, "allow = [\"ui\"]"_str },
        { "ui"_str, "allow = [\"plugin\", \"plugin\"]"_str },
        { "ui"_str, "allow = [\"bad/name\"]"_str },
        { "ui"_str, "allow = [\"Plugin\"]"_str },
        { "ui"_str, "allow = []\nprefix = \"other\""_str },
        { "clang"_str, "allow = [\"plugin\"]"_str },
        { "bad-name"_str, "allow = [\"plugin\"]"_str },
    };
    for (auto item : invalid) {
        SCOPED_TRACE(item.fields);
        auto project = make(rstd::format("invalid-grant-{}", index++).as_str(),
                            item.owner,
                            rstd::format("[package.attribute-prefix]\n{}", item.fields).as_str());
        ASSERT_TRUE(project.is_ok());
        EXPECT_TRUE(lito::manifest::load_package_manifest(project->root.as_path()).is_err());
    }
}

TEST_F(Manifest, PluginAttributesDescribeScopedSpellings) {
    constexpr auto prefix = R"toml([package]
name = "component-plugin"
version = "0.1.0"
[plugin]
module = "component.plugin"
attribute-only = true
attributes = )toml"_str;
    auto           create = [&](ref<str> name, ref<str> entries) {
        return manifest(name, rstd::format("{}{}\n", prefix, entries).as_str());
    };
    auto project = create("plugin-attributes"_str, R"(["ui::compose", "ui::content"])"_str);
    ASSERT_TRUE(project.is_ok());
    auto loaded = lito::manifest::load_package_manifest(project->root.as_path());
    ASSERT_TRUE(loaded.is_ok());
    EXPECT_TRUE(loaded->targets[usize {}].as_Plugin().attribute_only);
    const auto& attributes = loaded->targets[usize {}].as_Plugin().attributes;
    ASSERT_EQ(attributes.len(), usize(2));
    EXPECT_EQ(attributes[usize {}].scope.as_str(), "ui"_str);
    EXPECT_EQ(attributes[usize {}].name.as_str(), "compose"_str);
    EXPECT_EQ(attributes[usize(1)].name.as_str(), "content"_str);
    auto serialized = lito::manifest::serialize_standalone_package_manifest(
        *loaded,
        lito::manifest::StandaloneManifestOptions {
            .owner_registry =
                lito::registry::RegistryId::parse("https://registry.example/"_str).unwrap(),
        });
    ASSERT_TRUE(serialized.is_ok());
    EXPECT_TRUE(serialized->as_str().contains("ui::compose"_str));
    EXPECT_TRUE(serialized->as_str().contains("ui::content"_str));

    constexpr ref<str> invalid[] = {
        "[]"_str,
        R"(["compose"])"_str,
        R"(["ui::"])"_str,
        R"(["ui::compose::extra"])"_str,
        R"(["ui::bad-name"])"_str,
        R"(["clang::compose"])"_str,
        R"(["ui::compose", "ui::compose"])"_str,
    };
    auto index = usize {};
    for (auto entry : invalid) {
        SCOPED_TRACE(entry);
        auto bad = create(rstd::format("invalid-attribute-{}", index++).as_str(), entry);
        ASSERT_TRUE(bad.is_ok());
        EXPECT_TRUE(lito::manifest::load_package_manifest(bad->root.as_path()).is_err());
    }
}

TEST_F(Manifest, PluginOutputsAreTypedAndOrdered) {
    constexpr auto prefix = R"toml([package]
name = "example_plugin"
version = "0.1.0"
[plugin]
module = "example.plugin"
[plugin.outputs]
)toml"_str;

    auto create = [&](ref<str> name, ref<str> entries) {
        return manifest(name, rstd::format("{}{}", prefix, entries).as_str());
    };
    auto project = create("plugin-outputs"_str, R"toml(types = { extension = "json", version = 2 }
components = { extension = "json", version = 1 }
)toml"_str);
    ASSERT_TRUE(project.is_ok());
    auto loaded = lito::manifest::load_package_manifest(project->root.as_path());
    ASSERT_TRUE(loaded.is_ok());
    const auto& outputs = loaded->targets[usize {}].as_Plugin().outputs;
    ASSERT_EQ(outputs.len(), usize(2));
    EXPECT_EQ(outputs[usize {}].name.as_str(), "components"_str);
    EXPECT_EQ(outputs[usize {}].extension.as_str(), "json"_str);
    EXPECT_EQ(outputs[usize {}].version, u32(1));
    EXPECT_EQ(outputs[usize(1)].name.as_str(), "types"_str);
    EXPECT_EQ(outputs[usize(1)].version, u32(2));

    constexpr ref<str> invalid[] = {
        R"toml("../data" = { extension = "json", version = 1 })toml"_str,
        R"toml("data=part" = { extension = "json", version = 1 })toml"_str,
        R"toml(Data = { extension = "json", version = 1 })toml"_str,
        R"toml(data = { extension = "../file", version = 1 })toml"_str,
        R"toml(data = { extension = ".json", version = 1 })toml"_str,
        R"toml(data = { extension = "json", version = 0 })toml"_str,
        R"toml(data = { extension = "json", version = -1 })toml"_str,
        R"toml(data = { extension = "json", version = 4294967296 })toml"_str,
    };
    auto index = usize {};
    for (auto entry : invalid) {
        SCOPED_TRACE(entry);
        auto bad = create(rstd::format("invalid-output-{}", index++).as_str(), entry);
        ASSERT_TRUE(bad.is_ok());
        EXPECT_TRUE(lito::manifest::load_package_manifest(bad->root.as_path()).is_err());
    }
}

TEST_F(Manifest, AttributeOnlyPluginUsesAnExactPackageScope) {
    auto project = manifest("attribute-plugin"_str, R"toml([package]
name = "example_plugin"
version = "0.1.0"
[plugin]
module = "example.plugin"
attribute-only = true
)toml"_str);
    ASSERT_TRUE(project.is_ok());
    auto loaded = lito::manifest::load_package_manifest(project->root.as_path());
    ASSERT_TRUE(loaded.is_ok());
    EXPECT_TRUE(loaded->targets[usize {}].as_Plugin().attribute_only);
    auto serialized = lito::manifest::serialize_standalone_package_manifest(
        *loaded,
        lito::manifest::StandaloneManifestOptions {
            .owner_registry =
                lito::registry::RegistryId::parse("https://registry.example/"_str).unwrap(),
        });
    ASSERT_TRUE(serialized.is_ok());
    EXPECT_TRUE(serialized->as_str().contains("attribute-only = true"_str));

    constexpr ref<str> invalid_names[] = {
        "example-plugin"_str,
        "1plugin"_str,
        "_plugin"_str,
        "example__plugin"_str,
        "clang"_str,
        "gnu"_str,
        "msvc"_str,
        "gsl"_str,
        "omp"_str,
        "std"_str,
    };
    for (auto name : invalid_names) {
        auto invalid =
            manifest(name,
                     rstd::format("[package]\nname = \"{}\"\nversion = \"0.1.0\"\n"
                                  "[plugin]\nmodule = \"example.plugin\"\nattribute-only = true\n",
                                  name)
                         .as_str());
        ASSERT_TRUE(invalid.is_ok());
        EXPECT_TRUE(lito::manifest::load_package_manifest(invalid->root.as_path()).is_err());
    }
    constexpr ref<str> invalid_fields[] = {
        "[plugin]\nmodule = \"example.plugin\"\nattribute-only = \"true\"\n"_str,
        "[plugin]\nmodule = \"example.plugin\"\nattribute-prefix = \"custom\"\n"_str,
        "[pmacro]\nmodule = \"example.plugin\"\nattribute-only = true\n"_str,
        "[lib]\nmodule = \"example.plugin\"\nattribute-only = true\n"_str,
    };
    auto index = usize {};
    for (auto fields : invalid_fields) {
        auto invalid = manifest(
            rstd::format("invalid-attribute-field-{}", index++).as_str(),
            rstd::format("[package]\nname = \"example_plugin\"\nversion = \"0.1.0\"\n{}", fields)
                .as_str());
        ASSERT_TRUE(invalid.is_ok());
        EXPECT_TRUE(lito::manifest::load_package_manifest(invalid->root.as_path()).is_err());
    }
}

TEST_F(Manifest, PmacroTargetUsesOrdinaryDependencyDomain) {
    auto provider_project = manifest("proc-macro-provider"_str, R"toml([package]
name = "fixture-proc-macro-provider"
version = "0.1.0"

[pmacro]
module = "fixture.proc_macro.provider"
sources = ["src/lib.cppm"]
)toml"_str);
    ASSERT_TRUE(provider_project.is_ok());
    auto provider = lito::manifest::load_package_manifest(provider_project->root.as_path());
    ASSERT_TRUE(provider.is_ok());
    ASSERT_EQ(provider->targets.len(), usize(1));
    ASSERT_TRUE(provider->targets[usize {}].is_ProcMacro());
    EXPECT_EQ(provider->targets[usize {}].as_ProcMacro().name.as_str(),
              "fixture-proc-macro-provider"_str);
    ASSERT_TRUE(provider->targets[usize {}].as_ProcMacro().source.module.is_some());
    EXPECT_EQ(provider->targets[usize {}].as_ProcMacro().source.module->as_str(),
              "fixture.proc_macro.provider"_str);

    auto consumer_project = manifest("proc-macro-consumer"_str, R"toml([package]
name = "fixture-proc-macro-consumer"
version = "0.1.0"

[lib]
name = "fixture-proc-macro-consumer"
module = "fixture.proc_macro.consumer"
archive = "fixture-proc-macro-consumer"

[dependencies.fixture-proc-macro-provider]
version = "^0.1"
features = ["diagnostics"]
default-features = false
)toml"_str);
    ASSERT_TRUE(consumer_project.is_ok());
    auto consumer = lito::manifest::load_package_manifest(consumer_project->root.as_path());
    ASSERT_TRUE(consumer.is_ok());
    ASSERT_EQ(consumer->dependencies.len(), usize(1));
    const auto& dependency = consumer->dependencies[usize {}];
    EXPECT_EQ(dependency.name.as_str(), "fixture-proc-macro-provider"_str);
    ASSERT_TRUE(dependency.features.is_some());
    ASSERT_EQ(dependency.features->len(), usize(1));
    EXPECT_EQ((*dependency.features)[usize {}].as_str(), "diagnostics"_str);
    ASSERT_TRUE(dependency.default_features.is_some());
    EXPECT_FALSE(*dependency.default_features);
}

TEST_F(Manifest, PmacroManifestRejectsMixedAndLegacyTargets) {
    constexpr ref<str> invalid[] = {
        R"toml([package]
name = "fixture-mixed-proc-macro"
version = "0.1.0"
[lib]
module = "fixture.mixed"
[pmacro]
module = "fixture.mixed.macros"
)toml"_str,
        R"toml([package]
name = "fixture-c-pmacro"
version = "0.1.0"
standard = "c17"
[pmacro]
sources = ["src/lib.c"]
)toml"_str,
        R"toml([package]
name = "fixture-legacy-proc-macro"
version = "0.1.0"
[proc-macro]
module = "fixture.legacy"
)toml"_str,
        R"toml([package]
name = "fixture-legacy-proc-macro-dependency"
version = "0.1.0"
[lib]
module = "fixture.legacy_dependency"
[proc-macro-dependencies.other]
version = "1.0"
)toml"_str,
    };
    auto index = usize {};
    for (auto contents : invalid) {
        auto project = manifest(rstd::format("invalid-proc-macro-{}", index).as_str(), contents);
        ASSERT_TRUE(project.is_ok());
        EXPECT_TRUE(lito::manifest::load_package_manifest(project->root.as_path()).is_err());
        ++index;
    }
}

TEST_F(Manifest, StandaloneManifestPreservesPmacroAsOrdinaryDependency) {
    auto project = manifest("standalone-proc-macro"_str, R"toml([package]
name = "fixture-standalone-proc-macro"
version = "1.2.3"

[pmacro]
module = "fixture.standalone.proc_macro"

[dependencies.fixture-proc-macro-provider]
version = "^2.0"
features = ["diagnostics"]
default-features = false
)toml"_str);
    ASSERT_TRUE(project.is_ok());
    auto loaded = lito::manifest::load_package_manifest(project->root.as_path());
    ASSERT_TRUE(loaded.is_ok());
    auto serialized = lito::manifest::serialize_standalone_package_manifest(
        *loaded,
        lito::manifest::StandaloneManifestOptions {
            .owner_registry =
                lito::registry::RegistryId::parse("https://registry.example/"_str).unwrap(),
        });
    ASSERT_TRUE(serialized.is_ok());
    EXPECT_TRUE(serialized->as_str().contains("[pmacro]"_str));
    EXPECT_FALSE(serialized->as_str().contains("[proc-macro]"_str));
    EXPECT_TRUE(serialized->as_str().contains("[dependencies.fixture-proc-macro-provider]"_str));
    EXPECT_FALSE(serialized->as_str().contains("proc-macro-dependencies"_str));
    auto reparsed = rstd::toml::from_str(serialized->as_str());
    ASSERT_TRUE(reparsed.is_ok());
}

TEST_F(Manifest, DependencyConditionsSurviveStandalonePackaging) {
    auto project = manifest("dependency-conditions"_str, R"toml([package]
name = "fixture-dependency-conditions"
version = "0.1.0"

[[bin]]
name = "fixture-dependency-conditions"
link-stdlib = false

[features.extra]
default = false

[dependencies]
normal = { version = "0.1", condition = "feature.extra" }
[dev-dependencies]
development = { version = "0.1", condition = "!feature.extra" }
[runtime-dependencies]
runtime = { version = "0.1", condition = 'target.os == "linux"' }
)toml"_str);
    ASSERT_TRUE(project.is_ok());
    auto loaded = lito::manifest::load_package_manifest(project->root.as_path());
    ASSERT_TRUE(loaded.is_ok());
    ASSERT_TRUE(loaded->dependencies[usize {}].condition.is_some());
    ASSERT_TRUE(loaded->dev_dependencies[usize {}].condition.is_some());
    ASSERT_TRUE(loaded->runtime_dependencies[usize {}].condition.is_some());
    auto serialized = lito::manifest::serialize_standalone_package_manifest(
        *loaded,
        lito::manifest::StandaloneManifestOptions {
            .owner_registry =
                lito::registry::RegistryId::parse("https://registry.example/"_str).unwrap(),
        });
    ASSERT_TRUE(serialized.is_ok());
    auto copy = manifest("dependency-conditions-copy"_str, serialized->as_str());
    ASSERT_TRUE(copy.is_ok());
    auto reloaded = lito::manifest::load_package_manifest(copy->root.as_path());
    ASSERT_TRUE(reloaded.is_ok());
    EXPECT_EQ(reloaded->dependencies[usize {}].condition->source, "feature.extra"_str);
    EXPECT_EQ(reloaded->dev_dependencies[usize {}].condition->source, "!feature.extra"_str);
    EXPECT_EQ(reloaded->runtime_dependencies[usize {}].condition->source,
              "target.os == \"linux\""_str);
}

TEST_F(Manifest, DependencyConditionsRejectEmptyAndWorkspaceDefinitions) {
    constexpr ref<str> declarations[] = {
        "[dependencies]\ndep = { version = \"0.1\", condition = \"\" }\n"_str,
        "[dependencies]\ndep = { version = \"0.1\", condition = true }\n"_str,
        "[dependencies]\ndep = { version = \"0.1\", condition = \"feature.\" }\n"_str,
    };
    usize index {};
    for (auto declaration : declarations) {
        auto contents = rstd::format(
            "[package]\nname = \"condition-invalid\"\n[[bin]]\nname = \"condition-invalid\"\n{}",
            declaration);
        auto project =
            manifest(rstd::format("condition-invalid-{}", index++).as_str(), contents.as_str());
        ASSERT_TRUE(project.is_ok());
        EXPECT_TRUE(lito::manifest::load_package_manifest(project->root.as_path()).is_err());
    }
}

TEST_F(Manifest, BuildScriptOnlyPackageKeepsTheDiscoveredOwner) {
    const ProjectFile files[] = {
        { "lito.toml"_str, "[package]\nname = \"assets\"\nversion = \"0.1.0\"\n"_str },
        { "build.lua"_str, "return\n"_str },
    };
    auto tree = source_tree(files);
    ASSERT_TRUE(tree.is_ok());
    auto embedded = lito::manifest::load_package_manifest_from_source_tree("assets"_str, *tree);
    ASSERT_TRUE(embedded.is_ok());
    EXPECT_TRUE(embedded->targets.is_empty());
    EXPECT_TRUE(embedded->build_script.is_some());
    auto project = materialize("assets"_str, files);
    ASSERT_TRUE(project.is_ok());
    auto local = lito::manifest::load_package_manifest(project->root.as_path());
    ASSERT_TRUE(local.is_ok());
    EXPECT_TRUE(local->targets.is_empty());
    ASSERT_TRUE(local->build_script.is_some());
    EXPECT_EQ(local->build_script->as_path().file_name()->to_str(), Some("build.lua"_str));
    auto empty = manifest("empty-assets"_str, files[0].contents);
    ASSERT_TRUE(empty.is_ok());
    EXPECT_TRUE(lito::manifest::load_package_manifest(empty->root.as_path()).is_err());
}

TEST_F(Manifest, RuntimeFeaturesSurviveStandalonePackaging) {
    auto project = manifest("runtime-features"_str, R"toml([package]
name = "plugin"
version = "0.1.0"
[[bin]]
name = "plugin"
link-stdlib = false
[features.integration]
enables = ["renderer/extra"]
[runtime-dependencies.renderer]
version = "0.1"
features = ["bridge"]
default-features = false
condition = "feature.integration"
)toml"_str);
    ASSERT_TRUE(project.is_ok());
    auto loaded = lito::manifest::load_package_manifest(project->root.as_path());
    ASSERT_TRUE(loaded.is_ok());
    auto serialized = lito::manifest::serialize_standalone_package_manifest(
        *loaded,
        lito::manifest::StandaloneManifestOptions {
            .owner_registry =
                lito::registry::RegistryId::parse("https://registry.example/"_str).unwrap(),
        });
    ASSERT_TRUE(serialized.is_ok());
    auto copy = manifest("runtime-features-copy"_str, serialized->as_str());
    ASSERT_TRUE(copy.is_ok());
    auto reloaded = lito::manifest::load_package_manifest(copy->root.as_path());
    ASSERT_TRUE(reloaded.is_ok());
    ASSERT_EQ(reloaded->runtime_dependencies.len(), usize(1));
    const auto& runtime = reloaded->runtime_dependencies[usize {}];
    ASSERT_TRUE(runtime.features.is_some());
    ASSERT_EQ(runtime.features->len(), usize(1));
    EXPECT_EQ((*runtime.features)[usize {}], "bridge"_str);
    ASSERT_TRUE(runtime.default_features.is_some());
    EXPECT_FALSE(*runtime.default_features);
    ASSERT_TRUE(runtime.condition.is_some());
    EXPECT_EQ(runtime.condition->source, "feature.integration"_str);
    ASSERT_EQ(reloaded->features.len(), usize(1));
    ASSERT_EQ(reloaded->features[usize {}].enables.len(), usize(1));
    EXPECT_EQ(reloaded->features[usize {}].enables[usize {}].dependency, "renderer"_str);
}
