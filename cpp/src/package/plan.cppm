module;
#include <rstd/macro.hpp>

export module lito.cpp:package.plan;

import rstd;
import licrypto;
import lito.core;
import :bmi;
import :build.plan;
import :build.scan;
import :compiler.binding;
import :compiler.option;
import :header;
import :package.metadata;
import :package.spec;
import :package.target;
import :usage;
import :c.compiler;

using namespace rstd::prelude;
using namespace rstd::literals;

export namespace lito::cpp
{

auto refresh_compile_context_identity(CompileContext& context) -> void;

auto source_compile_context(const CompileContext&                      base,
                            const lito::manifest::FixedSourceStandard& standard)
    -> lito::package::PackageResult<CompileContext>;

auto source_compile_context(const CompileContext&                              base,
                            const Option<lito::manifest::FixedSourceStandard>& standard,
                            const SourceOptions&                               options,
                            ref<rstd::path::Path>                              path,
                            bool                                               local,
                            const LanguageScanResult*                          scan = nullptr)
    -> lito::package::PackageResult<Option<CompileContext>>;

auto preprocessor_projection(const CompileContext& context)
    -> licrypto::CryptoResult<PreprocessorProjection>;

auto resolve_header_ownership(const PackageMetadata&  package,
                              slice<TargetId>         targets,
                              Vec<ResolvedHeaderRoot> toolchain_roots) -> HeaderOwnershipIndex;

auto add_private_include_directory(CompileContext& context, PathBuf path) -> bool;

auto add_private_definition(ResolvedTarget& target, CompileContext& context, String definition)
    -> Result<bool, String>;

auto add_generated_artifact_identity(CompileContext& context, ref<str> identity) -> bool;

auto replace_generated_artifact_identity(ResolvedTarget& target,
                                         CompileContext& context,
                                         ref<str>        previous,
                                         ref<str>        replacement) -> bool;

auto replace_generated_artifact_identity(TargetSpec&     target,
                                         CompileContext& context,
                                         ref<str>        previous,
                                         ref<str>        replacement) -> bool;

auto compile_test_context(const CompileContext& base, const ResolvedCompileTestCase& test)
    -> lito::package::PackageResult<CompileContext>;

auto resolve_source_selection(const PackageMetadata&                     package,
                              ref<str>                                   requested_profile,
                              const Vec<String>&                         requested_targets,
                              const Vec<lito::package::PackageTargetId>& exact_targets = {})
    -> lito::package::PackageResult<SourceTargetSelection>;

auto resolve_build_script_packages(const PackageMetadata&       package,
                                   const SourceTargetSelection& selection)
    -> lito::package::PackageResult<Vec<String>>;

auto resolve_native_targets(const PackageMetadata& package, SourceTargetSelection selection)
    -> lito::package::PackageResult<ResolvedNativeTargetPlan>;

auto resolve_native_targets(const PackageMetadata& package,
                            ref<str>               requested_profile,
                            const Vec<String>&     requested_targets)
    -> lito::package::PackageResult<ResolvedNativeTargetPlan>;

auto snapshot_package_plan(const PackageSpec& package, const ResolvedNativeTargetPlan& discovery)
    -> lito::package::PackageResult<PackagePlan>;

auto finalize_package_plan(const PackageSpec& package, ResolvedNativeTargetPlan discovery)
    -> lito::package::PackageResult<PackagePlan>;

} // namespace lito::cpp
