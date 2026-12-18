#include <rstd/test/gtest.hpp>

import rstd;
import rstd.test;
import lito.cpp;
import lito.core;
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

TEST(DependencyUsage, AssetClonePreservesOrderAndOwnership) {
    auto original = lito::dependency::ExternalAssetSet {
        .alias       = "vendor"_Str,
        .name        = "assets"_Str,
        .disposition = lito::dependency::ExternalAssetDisposition::Provided,
    };
    EXPECT_TRUE(original.clone().entries.is_empty());
    original.entries.push(lito::dependency::ExternalAssetEntry {
        .logical_path = PathBuf::from("second"_str), .source = PathBuf::from("src/second"_str) });
    original.entries.push(lito::dependency::ExternalAssetEntry {
        .logical_path = PathBuf::from("first"_str), .source = PathBuf::from("src/first"_str) });
    auto copied                             = original.clone();
    original.alias                          = "changed"_Str;
    original.name                           = "changed"_Str;
    original.entries[usize {}].logical_path = PathBuf::from("changed"_str);
    original.entries[usize(1)].source       = PathBuf::from("changed"_str);
    EXPECT_EQ(copied.alias, "vendor"_str);
    EXPECT_EQ(copied.name, "assets"_str);
    EXPECT_EQ(copied.disposition, lito::dependency::ExternalAssetDisposition::Provided);
    ASSERT_EQ(copied.entries.len(), usize(2));
    EXPECT_EQ(copied.entries[usize {}].logical_path.as_path(),
              PathBuf::from("second"_str).as_path());
    EXPECT_EQ(copied.entries[usize {}].source.as_path(), PathBuf::from("src/second"_str).as_path());
    EXPECT_EQ(copied.entries[usize(1)].logical_path.as_path(),
              PathBuf::from("first"_str).as_path());
    EXPECT_EQ(copied.entries[usize(1)].source.as_path(), PathBuf::from("src/first"_str).as_path());
}

TEST(DependencyUsage, ExternalUsageSeparatesCompileVisibilityFromStaticLinkClosure) {
    auto parser = lito::make_clang_cpp_argument_parser();
    ASSERT_TRUE(parser.is_ok());

    auto private_metadata =
        external_usage_metadata(lito::dependency::DependencyConsumption {}, *parser);
    ASSERT_TRUE(private_metadata.is_ok());
    auto private_plan =
        lito::cpp::resolve_native_targets(*private_metadata, "debug"_str, Vec<String>::make());
    ASSERT_TRUE(private_plan.is_ok());
    EXPECT_TRUE(has_external_macro(private_plan->contexts[usize {}]));
    EXPECT_FALSE(has_external_macro(private_plan->contexts[usize(1)]));
    ASSERT_EQ(private_plan->link_inputs[usize(1)].len(), usize(2));
    EXPECT_TRUE(private_plan->link_inputs[usize(1)][usize {}].is_Target());
    EXPECT_TRUE(private_plan->link_inputs[usize(1)][usize(1)].is_External());

    auto public_metadata = external_usage_metadata(
        lito::dependency::DependencyConsumption { .is_public = true }, *parser);
    ASSERT_TRUE(public_metadata.is_ok());
    auto public_plan =
        lito::cpp::resolve_native_targets(*public_metadata, "debug"_str, Vec<String>::make());
    ASSERT_TRUE(public_plan.is_ok());
    EXPECT_TRUE(has_external_macro(public_plan->contexts[usize {}]));
    EXPECT_TRUE(has_external_macro(public_plan->contexts[usize(1)]));

    auto link_only_metadata = external_usage_metadata(
        lito::dependency::DependencyConsumption {
            .usage = lito::dependency::DependencyUsage::link_only(),
        },
        *parser);
    ASSERT_TRUE(link_only_metadata.is_ok());
    auto link_only_plan =
        lito::cpp::resolve_native_targets(*link_only_metadata, "debug"_str, Vec<String>::make());
    ASSERT_TRUE(link_only_plan.is_ok());
    EXPECT_FALSE(has_external_macro(link_only_plan->contexts[usize {}]));
    EXPECT_FALSE(has_external_macro(link_only_plan->contexts[usize(1)]));
    ASSERT_EQ(link_only_plan->link_inputs[usize(1)].len(), usize(2));
    EXPECT_TRUE(link_only_plan->link_inputs[usize(1)][usize(1)].is_External());
}

TEST(DependencyUsage, LinkStdlibFiltersTransitiveArchivesAndTheirRequirements) {
    auto parser = lito::make_clang_cpp_argument_parser();
    ASSERT_TRUE(parser.is_ok());
    auto metadata = external_usage_metadata(lito::dependency::DependencyConsumption {}, *parser);
    ASSERT_TRUE(metadata.is_ok());
    auto& provider = metadata->targets[usize {}];
    provider.usage.link_requirements.system_libraries.push(
        lito::link::SystemLibraryRequirement { .name = "unwinder"_Str, .source = "runtime"_Str });
    auto bridge = lito::cpp::ResolvedTarget {
        .id            = { .package = "bridge"_Str,
                           .kind    = lito::package::PackageTargetKind::Library,
                           .name    = "bridge"_Str },
        .artifact_name = "bridge"_Str,
    };
    bridge.dependencies.push(lito::cpp::DependencySpec {
        .target      = provider.id.clone(),
        .consumption = { .usage = lito::dependency::DependencyUsage::link_only() },
        .links       = { .with_stdlib = false },
    });
    auto& app                         = metadata->targets[usize(1)];
    app.dependencies[usize {}].target = bridge.id.clone();
    auto other                        = lito::cpp::ResolvedTarget {
        .id            = { .package = app.id.package.clone(),
                           .kind    = lito::package::PackageTargetKind::Binary,
                           .name    = "other"_Str },
        .artifact_kind = lito::cpp::ArtifactKind::Executable,
        .artifact_name = "other"_Str,
        .link_stdlib   = false,
    };
    other.dependencies.push(app.dependencies[usize {}].clone());
    metadata->default_targets.push(other.id.clone());
    metadata->available_targets.push(other.id.clone());
    metadata->targets.push(rstd::move(bridge));
    metadata->targets.push(rstd::move(other));
    auto plan = lito::cpp::resolve_native_targets(*metadata, "debug"_str, Vec<String>::make());
    ASSERT_TRUE(plan.is_ok());
    EXPECT_EQ(plan->target_order.len(), usize(4));
    EXPECT_EQ(plan->link_inputs[usize(1)].len(), usize(1));
    EXPECT_TRUE(plan->link_requirements[usize(1)].system_libraries.is_empty());
    EXPECT_EQ(plan->link_inputs[usize(3)].len(), usize(3));
    ASSERT_EQ(plan->link_requirements[usize(3)].system_libraries.len(), usize(1));
    EXPECT_EQ(plan->link_requirements[usize(3)].system_libraries[usize {}].name.as_str(),
              "unwinder"_str);
}

TEST(DependencyUsage, StaticLinkRequirementsReachTheFinalLinkClosure) {
    auto parser = lito::make_clang_cpp_argument_parser();
    ASSERT_TRUE(parser.is_ok());
    auto metadata = external_usage_metadata(lito::dependency::DependencyConsumption {}, *parser);
    ASSERT_TRUE(metadata.is_ok());

    auto parsed = parser->parse(strings("-pthread"_str), "static library usage"_str);
    ASSERT_TRUE(parsed.is_ok());
    metadata->targets[usize {}].usage.arguments =
        lito::cpp::LanguageArgumentLayer::Cpp(as<Clone>(*parsed).clone());
    metadata->targets[usize {}].usage.interface_arguments =
        lito::cpp::LanguageArgumentLayer::Cpp(rstd::move(parsed).unwrap());
    metadata->targets[usize {}].usage.link_requirements.posix_threads = true;
    metadata->targets[usize {}].usage.link_requirements.thread_sources.push(
        "static library usage"_Str);
    metadata->targets[usize {}].usage.link_requirements.system_libraries.push(
        lito::link::SystemLibraryRequirement {
            .name   = "platform-api"_Str,
            .source = "static library usage"_Str,
        });
    metadata->targets[usize {}].usage.link_requirements.frameworks.push(
        lito::link::FrameworkRequirement {
            .name   = "CoreAudio"_Str,
            .source = "static library usage"_Str,
        });
    metadata->targets[usize {}].external_dependencies[usize {}].link_requirements.frameworks.push(
        lito::link::FrameworkRequirement {
            .name   = "CoreAudio"_Str,
            .source = "external static library usage"_Str,
        });

    auto planned = lito::cpp::resolve_native_targets(*metadata, "debug"_str, Vec<String>::make());
    ASSERT_TRUE(planned.is_ok());
    EXPECT_TRUE(lito::compiler::uses_posix_threads(
        planned->contexts[usize {}].language.as_Cpp().options.common));
    EXPECT_TRUE(lito::compiler::uses_posix_threads(
        planned->contexts[usize(1)].language.as_Cpp().options.common));
    EXPECT_TRUE(planned->link_requirements[usize(1)].posix_threads);
    ASSERT_EQ(planned->link_requirements[usize(1)].system_libraries.len(), usize(1));
    EXPECT_EQ(planned->link_requirements[usize(1)].system_libraries[usize {}].name.as_str(),
              "platform-api"_str);
    ASSERT_EQ(planned->link_requirements[usize(1)].frameworks.len(), usize(1));
    EXPECT_EQ(planned->link_requirements[usize(1)].frameworks[usize {}].name.as_str(),
              "CoreAudio"_str);
    EXPECT_EQ(planned->link_requirements[usize(1)].frameworks[usize {}].source.as_str(),
              "static library usage"_str);

    metadata->targets[usize(1)].dependencies[usize {}].consumption.usage =
        lito::dependency::DependencyUsage::link_only();
    auto link_only = lito::cpp::resolve_native_targets(*metadata, "debug"_str, Vec<String>::make());
    ASSERT_TRUE(link_only.is_ok());
    EXPECT_FALSE(lito::compiler::uses_posix_threads(
        link_only->contexts[usize(1)].language.as_Cpp().options.common));
    EXPECT_TRUE(link_only->link_requirements[usize(1)].posix_threads);
    ASSERT_EQ(link_only->link_requirements[usize(1)].system_libraries.len(), usize(1));
    EXPECT_EQ(link_only->link_requirements[usize(1)].system_libraries[usize {}].name.as_str(),
              "platform-api"_str);
    ASSERT_EQ(link_only->link_requirements[usize(1)].frameworks.len(), usize(1));
}

TEST(DependencyUsage, SharedLibraryStopsPrivateNativeLinkClosure) {
    auto parser = lito::make_clang_cpp_argument_parser();
    ASSERT_TRUE(parser.is_ok());
    auto metadata = external_usage_metadata(lito::dependency::DependencyConsumption {}, *parser);
    ASSERT_TRUE(metadata.is_ok());

    auto& library         = metadata->targets[usize {}];
    library.artifact_kind = lito::cpp::ArtifactKind::SharedLibrary;
    library.usage.linker_options.push("-Wl,--version-script=library.map"_Str);
    library.usage.link_requirements.system_libraries.push(lito::link::SystemLibraryRequirement {
        .name   = "private-platform-api"_Str,
        .source = "shared library usage"_Str,
    });
    library.external_dependencies[usize {}].link_requirements.system_libraries.push(
        lito::link::SystemLibraryRequirement {
            .name   = "private-external-api"_Str,
            .source = "shared library external usage"_Str,
        });

    auto planned = lito::cpp::resolve_native_targets(*metadata, "debug"_str, Vec<String>::make());
    ASSERT_TRUE(planned.is_ok());
    ASSERT_EQ(planned->link_inputs[usize {}].len(), usize(1));
    EXPECT_TRUE(planned->link_inputs[usize {}][usize {}].is_External());
    ASSERT_EQ(planned->link_requirements[usize {}].system_libraries.len(), usize(2));
    ASSERT_EQ(planned->linker_options[usize {}].len(), usize(1));

    ASSERT_EQ(planned->link_inputs[usize(1)].len(), usize(1));
    EXPECT_TRUE(planned->link_inputs[usize(1)][usize {}].is_Target());
    EXPECT_TRUE(planned->link_requirements[usize(1)].system_libraries.is_empty());
    EXPECT_TRUE(planned->linker_options[usize(1)].is_empty());
}

TEST(DependencyUsage, SharedLibraryRetainsPublicLinkOnlyInterface) {
    auto parser = lito::make_clang_cpp_argument_parser();
    ASSERT_TRUE(parser.is_ok());
    auto metadata = external_usage_metadata(
        lito::dependency::DependencyConsumption {
            .usage     = lito::dependency::DependencyUsage::link_only(),
            .is_public = true,
        },
        *parser);
    ASSERT_TRUE(metadata.is_ok());
    metadata->targets[usize {}].artifact_kind = lito::cpp::ArtifactKind::SharedLibrary;

    auto planned = lito::cpp::resolve_native_targets(*metadata, "debug"_str, Vec<String>::make());
    ASSERT_TRUE(planned.is_ok());
    EXPECT_FALSE(has_external_macro(planned->contexts[usize {}]));
    EXPECT_FALSE(has_external_macro(planned->contexts[usize(1)]));
    ASSERT_EQ(planned->link_inputs[usize(1)].len(), usize(2));
    EXPECT_TRUE(planned->link_inputs[usize(1)][usize {}].is_Target());
    EXPECT_TRUE(planned->link_inputs[usize(1)][usize(1)].is_External());
}

TEST(DependencyUsage, ProfileThreadRequirementReachesTheFinalLink) {
    auto parser = lito::make_clang_cpp_argument_parser();
    ASSERT_TRUE(parser.is_ok());
    auto metadata = external_usage_metadata(lito::dependency::DependencyConsumption {}, *parser);
    ASSERT_TRUE(metadata.is_ok());

    metadata->profiles[usize {}].cpp.common.threading = lito::compiler::ThreadingModel::Posix;
    metadata->profiles[usize {}].cpp_link_requirements.posix_threads = true;
    metadata->profiles[usize {}].cpp_link_requirements.thread_sources.push("build.options"_Str);

    auto planned = lito::cpp::resolve_native_targets(*metadata, "debug"_str, Vec<String>::make());
    ASSERT_TRUE(planned.is_ok());
    EXPECT_TRUE(planned->link_requirements[usize(1)].posix_threads);
}

TEST(DependencyUsage, ExternalCompileOptionsResolveInTheConsumerLanguage) {
    auto parser = lito::make_clang_cpp_argument_parser();
    ASSERT_TRUE(parser.is_ok());
    auto targets = Vec<lito::cpp::ExternalTargetUsage>::make();
    targets.push(lito::cpp::ExternalTargetUsage {
        .name            = "fixture"_Str,
        .compile_options = strings("-fno-builtin"_str, "-pthread"_str, "-I/tmp/fixture"_str),
        .compile_source  = "external fixture"_Str,
        .identity        = "external-fixture"_Str,
    });
    auto dependencies = Vec<lito::cpp::ExternalDependencyUsage>::make();
    dependencies.push(lito::cpp::ExternalDependencyUsage {
        .alias   = "fixture"_Str,
        .targets = rstd::move(targets),
    });

    auto resolved = lito::cpp::resolve_external_usage(
        rstd::move(dependencies), lito::manifest::PackageLanguage::C, *parser);
    ASSERT_TRUE(resolved.is_ok());
    ASSERT_EQ(resolved->len(), usize(1));
    ASSERT_EQ((*resolved)[usize {}].targets.len(), usize(1));
    const auto& arguments = (*resolved)[usize {}].targets[usize {}].compile_arguments;
    ASSERT_TRUE(arguments.is_C());
    ASSERT_EQ(arguments.as_C().layer.occurrences.len(), usize(3));
    ASSERT_TRUE(arguments.as_C().layer.occurrences[usize {}].argument.is_Common());
    EXPECT_TRUE(arguments.as_C()
                    .layer.occurrences[usize {}]
                    .argument.as_Common()
                    .argument.is_DriverOption());
    EXPECT_TRUE(arguments.as_C().layer.occurrences[usize(1)].argument.is_Common());
    const auto& roots = (*resolved)[usize {}].targets[usize {}].header_roots;
    ASSERT_EQ(roots.len(), usize(1));
    auto expected_root = PathBuf::from("/tmp/fixture"_str);
    EXPECT_EQ(roots[usize {}].root.as_path(), expected_root.as_path());
    ASSERT_TRUE(roots[usize {}].owner.is_ExternalTarget());
    EXPECT_EQ(roots[usize {}].owner.as_ExternalTarget().identity.as_str(), "external-fixture"_str);
    EXPECT_TRUE(roots[usize {}].access.is_Public());
}

TEST(DependencyUsage, LinkOnlyDependencyStillChecksArtifactAbi) {
    auto parser = lito::make_clang_cpp_argument_parser();
    ASSERT_TRUE(parser.is_ok());
    auto metadata = external_usage_metadata(
        lito::dependency::DependencyConsumption {
            .usage = lito::dependency::DependencyUsage::link_only(),
        },
        *parser);
    ASSERT_TRUE(metadata.is_ok());

    auto parsed = parser->parse(strings("-D_GLIBCXX_DEBUG=1"_str), "library ABI"_str);
    ASSERT_TRUE(parsed.is_ok());
    metadata->targets[usize {}].usage.arguments =
        lito::cpp::LanguageArgumentLayer::Cpp(rstd::move(parsed).unwrap());

    auto planned = lito::cpp::resolve_native_targets(*metadata, "debug"_str, Vec<String>::make());
    ASSERT_TRUE(planned.is_err());
    auto error = rstd::move(planned).unwrap_err();
    ASSERT_TRUE(error.is_Message());
    EXPECT_TRUE(error.as_Message().message.as_str().contains("standard library ABI modes"_str));
    EXPECT_TRUE(error.as_Message().message.as_str().contains("_GLIBCXX_DEBUG"_str));
}

auto rust_runtime_dependency(ref<str> identity, ref<str> source)
    -> lito::cpp::ResolvedExternalDependency {
    return lito::cpp::ResolvedExternalDependency {
        .alias    = String::make(source),
        .provider = "cargo"_Str,
        .link_arguments =
            lito::link::ArgumentSequence {
                .tokens   = strings(rstd::format("/tmp/{}.a", identity).as_str()),
                .source   = String::make(source),
                .identity = String::make(identity),
            },
        .link_compatibility =
            lito::link::Compatibility {
                .rust_static_runtime = Some(lito::link::RustStaticRuntimeUsage {
                    .artifact_identity = String::make(identity),
                    .source            = String::make(source),
                }),
            },
        .identity = String::make(identity),
    };
}

TEST(DependencyUsage, RustStaticRuntimeDeduplicatesAnIdenticalClosure) {
    auto parser = lito::make_clang_cpp_argument_parser();
    ASSERT_TRUE(parser.is_ok());
    auto metadata = external_usage_metadata(lito::dependency::DependencyConsumption {}, *parser);
    ASSERT_TRUE(metadata.is_ok());
    auto& external = metadata->targets[usize {}].external_dependencies;
    external.clear();
    external.push(rust_runtime_dependency("rust-runtime-a"_str, "Cargo first"_str));
    external.push(rust_runtime_dependency("rust-runtime-a"_str, "Cargo second"_str));

    auto planned = lito::cpp::resolve_native_targets(*metadata, "debug"_str, Vec<String>::make());
    ASSERT_TRUE(planned.is_ok());
    ASSERT_EQ(planned->link_inputs[usize(1)].len(), usize(2));
    EXPECT_TRUE(planned->link_inputs[usize(1)][usize {}].is_Target());
    EXPECT_TRUE(planned->link_inputs[usize(1)][usize(1)].is_External());
}

TEST(DependencyUsage, RustStaticRuntimeRejectsDifferentClosuresInOneFinalTarget) {
    auto parser = lito::make_clang_cpp_argument_parser();
    ASSERT_TRUE(parser.is_ok());
    auto metadata = external_usage_metadata(lito::dependency::DependencyConsumption {}, *parser);
    ASSERT_TRUE(metadata.is_ok());
    auto& external = metadata->targets[usize {}].external_dependencies;
    external.clear();
    external.push(rust_runtime_dependency("rust-runtime-a"_str, "Cargo first"_str));
    external.push(rust_runtime_dependency("rust-runtime-b"_str, "Cargo second"_str));

    auto planned = lito::cpp::resolve_native_targets(*metadata, "debug"_str, Vec<String>::make());
    ASSERT_TRUE(planned.is_err());
    auto error = rstd::move(planned).unwrap_err();
    ASSERT_TRUE(error.is_Message());
    EXPECT_TRUE(error.as_Message().message.as_str().contains("Rust static runtime conflict"_str));
    EXPECT_TRUE(error.as_Message().message.as_str().contains("Cargo first"_str));
    EXPECT_TRUE(error.as_Message().message.as_str().contains("Cargo second"_str));
}
