export module lito.cpp:bmi.plan;

import rstd;
import :bmi.artifact;
import :bmi.compatibility;
import :build.scan;
import :build.unit;
import :modules.error;
import :package.spec;

using namespace rstd::prelude;

export namespace lito::cpp
{

struct ModuleCompilePlan {
    CppCompileDisposition         disposition { CppCompileDisposition::ObjectOnly };
    Option<BmiArtifact>           output;
    Vec<ModuleArtifactDependency> direct_imports;
    Vec<ModuleArtifactDependency> module_files;
};

class BmiPlanner {
public:
    explicit BmiPlanner(const BmiFormatIdentity& format);

    auto format_key() const noexcept -> ref<str> { return format_key_.as_str(); }

    auto plan(const PackageSpec&  package,
              slice<PreparedUnit> units,
              const ScanResult&   scan,
              slice<UnitId>       direct_inputs,
              slice<UnitId>       resolved_inputs,
              Option<ref<str>> compiler_plugin_identity) const -> ModuleResult<ModuleCompilePlan>;

private:
    const BmiFormatIdentity& format_;
    String                   format_identity_;
    String                   format_key_;
};

} // namespace lito::cpp
