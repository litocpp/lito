export module lito.test.support.safety;

import rstd;
import rstd.test;
import lito.driver;
import lito.pack;
import lito.test.base_support;
import lito.test.support.project;

using namespace rstd::prelude;
using namespace rstd::literals;
using PathBuf = rstd::path::PathBuf;

namespace
{
auto each_line(ref<str> text, auto visit) -> void {
    while (auto line = text.split_once("\n"_str)) {
        const auto [head, tail] = *line;
        visit(head.strip_suffix("\r"_str).unwrap_or(head));
        text = tail;
    }
    if (! text.is_empty()) visit(text);
}

auto diagnostic_lines(ref<str> text, ref<str> marker) -> Vec<String> {
    auto entries = Vec<String>::make();
    auto line    = usize(1);
    each_line(text, [&](ref<str> item) {
        if (auto match = item.split_once(marker); match.is_some())
            entries.push(rstd::format("{} {}", line, match->get<1>()));
        ++line;
    });
    rstd::slice_::sort_unstable(entries.as_mut_slice().as_mut_ref());
    return entries;
}

auto compiler_diagnostics(ref<str> text) -> Vec<String> {
    auto entries = Vec<String>::make();
    each_line(text, [&](ref<str> item) {
        auto file = item.rsplit_once("probe.cpp:"_str);
        if (file.is_none()) return;
        auto error = file->get<1>().split_once(": error: "_str);
        if (error.is_none()) return;
        auto location = error->get<0>().split_once(":"_str);
        if (location.is_none()) return;
        auto diagnostic = rstd::format("{} {}", location->get<0>(), error->get<1>());
        for (const auto& entry : entries)
            if (entry == diagnostic) return;
        entries.push(rstd::move(diagnostic));
    });
    rstd::slice_::sort_unstable(entries.as_mut_slice().as_mut_ref());
    return entries;
}

} // namespace

export namespace lito_test
{
auto replace_text(ref<str> text, ref<str> from, ref<str> to) -> String {
    auto result = String::make();
    while (auto match = text.split_once(from)) {
        const auto [head, tail] = *match;
        result.push_str(head);
        result.push_str(to);
        text = tail;
    }
    result.push_str(text);
    return result;
}

class SafetyBuild : public ProjectFixture {
    struct EmbeddedSource {
        Vec<u8> archive;
        String  descriptor;
    };
    EmbeddedSource safety_, plugin_sdk_;

    static auto report_failure(ref<str> message) -> bool {
        rstd::test::fail_current(message, __FILE__, __LINE__, false);
        return false;
    }

    static auto resolve_package(void* context, ref<str> name) noexcept
        -> Option<lito::registry::EmbeddedPackageInput> {
        if (name != "safety"_str && name != "lito-plugin-sdk"_str) return None();
        const auto& fixture = *static_cast<const SafetyBuild*>(context);
        const auto& source  = name == "safety"_str ? fixture.safety_ : fixture.plugin_sdk_;
        return Some(lito::registry::EmbeddedPackageInput {
            .archive    = source.archive.as_slice(),
            .descriptor = source.descriptor.as_str().as_bytes(),
        });
    }

    auto package_source(ref<str> name, EmbeddedSource& source) -> bool {
        auto root =
            rstd::fs::canonicalize(PathBuf::from(rstd::format("../plugins/{}", name)).as_path());
        if (root.is_err())
            root =
                rstd::fs::canonicalize(PathBuf::from(rstd::format("plugins/{}", name)).as_path());
        if (root.is_err()) return report_failure(error_chain_text(root.unwrap_err()).as_str());

        auto output  = PathBuf::from(temp_root())
                           .join(PathBuf::from(rstd::format("{}.tar.zst", name)).as_path());
        auto package = lito::pack_package(lito::PackPackageRequest {
            .root   = rstd::move(root).unwrap(),
            .output = Some(output.clone()),
            .registry =
                lito::PackageRegistryContext {
                    .owner = lito::registry::RegistryId::parse("https://registry.litocpp.org/"_str)
                                 .unwrap(),
                },
        });
        if (package.is_err())
            return report_failure(error_chain_text(package.unwrap_err()).as_str());
        if (package->artifact.is_none())
            return report_failure("missing Safety package archive"_str);
        auto archive = rstd::fs::read(output.as_path());
        if (archive.is_err())
            return report_failure(error_chain_text(archive.unwrap_err()).as_str());
        source.archive = rstd::move(archive).unwrap();
        source.descriptor =
            lito::registry::serialize_verified_publish_candidate(*package->artifact);
        return true;
    }

    auto request(ref<str> configuration) -> lito::BuildRequest {
        auto registries = lito::config::LitoBootstrapConfig({}, None());
        registries.set_embedded_packages({ .context = this, .resolve = resolve_package });
        auto build                        = lito::BuildRequest {};
        build.selection.root              = source_root("project"_str);
        build.build_directory             = build_root(configuration);
        build.registries                  = Some(rstd::move(registries));
        build.profile                     = Some(build_profile("ci"_str));
        build.sources.network             = lito::source::NetworkPolicy::Offline;
        build.execution.compile.jobs      = Some(usize(8));
        build.configuration.toolchain.cxx = PathBuf::from("clang++"_str);
        build.configuration.toolchain.ar  = PathBuf::from("llvm-ar"_str);
        build.configuration.global_options.cpp.push(lito::config::BuildOptionInput {
            .arguments = strings("-ferror-limit=0"_str),
            .source    = "Safety tests"_Str,
        });
        return build;
    }

    auto probe_path() const -> PathBuf {
        return source_root("project"_str).join(PathBuf::from("probe.cpp"_str).as_path());
    }

protected:
    auto rstd_manifest(ref<str> manifest) const -> Option<String> {
        auto configured = rstd::env::var_os("LITO_TEST_RSTD_SOURCE"_str);
        auto root   = PathBuf::from(configured.is_some() ? configured->as_os_str()
                                                         : ref<rstd::ffi::OsStr>("../../rstd"_str));
        auto source = rstd::fs::canonicalize(root.as_path());
        if (source.is_err() && configured.is_none())
            source = rstd::fs::canonicalize(PathBuf::from("../rstd"_str).as_path());
        auto temporary = rstd::fs::canonicalize(temp_root());
        if (source.is_err() || temporary.is_err()) return None();
        auto relative = PathBuf::from("../.."_str);
        for (auto base = Some(temporary->as_path()); base.is_some(); base = base->parent()) {
            if (auto suffix = source->as_path().strip_prefix(*base); suffix.is_some()) {
                relative.push(*suffix);
                auto path =
                    replace_text(relative.as_path().to_string_lossy().as_str(), "\\"_str, "/"_str);
                return Some(replace_text(manifest, "@RSTD_SOURCE@"_str, path.as_str()));
            }
            relative.push(PathBuf::from(".."_str).as_path());
        }
        return None();
    }

    template<rstd::size_t Size>
    auto project(const ProjectFile (&files)[Size]) -> bool {
        auto added = materialize("project"_str, files);
        if (added.is_err()) return report_failure(error_chain_text(added.unwrap_err()).as_str());
        return package_source("safety"_str, safety_) && package_source("sdk"_str, plugin_sdk_);
    }

    auto passes(ref<str> configuration = "incremental"_str) -> bool {
        auto built = lito::build(request(configuration));
        if (built.is_ok()) return true;
        return report_failure(error_chain_text(built.unwrap_err()).as_str());
    }

    auto runs_test() -> bool {
        auto tested = lito::test({ .build = request("incremental"_str) });
        if (tested.is_err()) return report_failure(error_chain_text(tested.unwrap_err()).as_str());
        if (tested->executions.len() == usize(1) && tested->success()) return true;
        return report_failure("Safety runtime test did not execute successfully"_str);
    }

    auto write_project(ref<str> name, ref<str> text) -> bool {
        auto file    = source_root("project"_str).join(PathBuf::from(name).as_path());
        auto written = rstd::fs::write(file.as_path(), text.as_bytes());
        if (written.is_ok()) return true;
        return report_failure(
            rstd::format("{}: {}", file.as_path(), written.unwrap_err()).as_str());
    }

    auto append_probe(ref<str> text) -> bool {
        auto path = probe_path();
        auto body = rstd::fs::read_to_string(path.as_path());
        if (body.is_err())
            return report_failure(
                rstd::format("cannot read probe.cpp: {}", body.unwrap_err()).as_str());
        body->push_str(text);
        return write_project("probe.cpp"_str, body->as_str());
    }

    auto diagnoses(ref<str> marker = "// expect: "_str, ref<str> configuration = "incremental"_str)
        -> bool {
        auto path   = probe_path();
        auto source = rstd::fs::read_to_string(path.as_path());
        if (source.is_err())
            return report_failure(
                rstd::format("cannot read probe.cpp: {}", source.unwrap_err()).as_str());
        auto expected = diagnostic_lines(source->as_str(), marker);
        if (expected.is_empty())
            return report_failure(
                rstd::format("no '{}' annotations in probe.cpp", marker).as_str());
        auto built = lito::build(request(configuration));
        if (built.is_ok()) return report_failure("Safety build unexpectedly succeeded"_str);
        auto error = error_chain_text(built.unwrap_err());
        if (compiler_diagnostics(error.as_str()) == expected) return true;
        auto message = "Expected Safety diagnostics:\n"_Str;
        for (const auto& item : expected) {
            message.push_str(item.as_str());
            message.push_str("\n"_str);
        }
        message.push_str(error.as_str());
        return report_failure(message.as_str());
    }
};
} // namespace lito_test
