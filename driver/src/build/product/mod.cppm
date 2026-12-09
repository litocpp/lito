module;
#include <rstd/macro.hpp>

export module lito.driver:build.product;

import rstd;
import lito.core;
import lito.cpp;
import lito.toolchain;
import :build.product.error;
import :build.request;
import :build.artifact;
import :build.layout;
import :dependency.preparation;
import :dependency.cmake;

using namespace rstd::prelude;
using namespace rstd::literals;

export namespace lito
{

struct BuildProductFileStamp {
    PathBuf path;
    u64     size {};
    i64     modified_seconds {};
    u32     modified_nanoseconds {};
};

struct CompletedBuildProduct {
    lito::package::PackageConditionEnvironment conditions;
    String                                     generation;
    String                                     profile;
    String                                     target;
    String                                     target_kind;
    String                                     android_abi;
    u32                                        android_minimum_api {};
    PathBuf                                    base_directory;
    PathBuf                                    build_directory;
    Vec<BuiltArtifact>                         artifacts;
    Vec<BuiltCompilerPlugin>                   compiler_plugins;
    Vec<BuiltProcMacroProvider>                proc_macro_providers;
    Vec<BuiltProcMacroAggregate>               proc_macro_aggregates;
    Vec<BuiltTargetRuntime>                    target_runtimes;
    ExternalAssetCatalog                       external_assets;
    Vec<BuildProductFileStamp>                 install_files;
    Vec<BuildProductFileStamp>                 link_files;
};

struct BuildProductPublication {
    PathBuf         base_directory;
    PathBuf         state;
    PathBuf         lock;
    String          generation;
    Option<PathBuf> latest_state;
};

auto resolve_build_base_directory(ref<rstd::path::Path> project_root,
                                  ref<rstd::path::Path> requested,
                                  ref<str>              profile) -> PathBuf;

auto begin_build_product_publication(ref<rstd::path::Path>                   project_root,
                                     ref<rstd::path::Path>                   requested,
                                     ref<str>                                profile,
                                     const lito::config::BuildTargetRequest& target = {})
    -> BuildProductResult<BuildProductPublication>;

auto finalize_completed_build_product(CompletedBuildProduct product)
    -> BuildProductResult<CompletedBuildProduct>;

auto record_relinked_build_product_file(CompletedBuildProduct& product,
                                        ref<rstd::path::Path>  output) -> BuildProductResult<empty>;

auto validate_recorded_elf_link_inputs(const CompletedBuildProduct& product,
                                       const RecordedElfLink& link) -> BuildProductResult<empty>;

auto complete_build_product_publication(const BuildProductPublication& publication,
                                        const CompletedBuildProduct&   product)
    -> BuildProductResult<empty>;

auto load_completed_build_product(ref<rstd::path::Path>                   project_root,
                                  ref<rstd::path::Path>                   requested,
                                  ref<str>                                profile,
                                  const lito::config::BuildTargetRequest& target = {})
    -> BuildProductResult<CompletedBuildProduct>;

auto validate_completed_build_product(const CompletedBuildProduct& product,
                                      const BuildRequest&          request,
                                      ref<str>                     profile,
                                      ref<str> target) -> BuildProductResult<empty>;

auto validate_completed_build_product_file(const CompletedBuildProduct& product,
                                           ref<rstd::path::Path>        path,
                                           ref<str> context) -> BuildProductResult<empty>;

} // namespace lito
