export module lito.driver:command.lint;

import rstd;
import :build.error;
import :build.request;

using namespace rstd::prelude;

export namespace lito
{

struct LintRequest {
    BuildRequest    build;
    Option<PathBuf> clang_tidy;
    Option<String>  checks;
    Option<String>  warnings_as_errors;
};

struct LintSummary {
    usize  checked {};
    String output;
    String diagnostics;
    bool   failed {};
};

auto lint(LintRequest request) -> BuildResult<LintSummary>;

} // namespace lito
