module;
#include <rstd/macro.hpp>

module lito.driver;

import rstd;
import lito.system;
import lito.toolchain.clang;
import lito.tools;
import :build;
import :build.compile;
import :command.lint;

using namespace rstd::prelude;
using namespace rstd::literals;
using namespace lito::system;

namespace lito
{
namespace
{

struct CheckInvocation {
    Vec<String>           arguments;
    ref<rstd::path::Path> source;
    ref<rstd::path::Path> directory;
};

auto reported_version(ref<str> output, ref<str> marker) -> Option<ref<str>> {
    auto matching = output.split_once(marker);
    if (matching.is_none()) return None();
    auto version = matching->get<1>().trim_ascii();
    for (auto separator : { " "_str, "\t"_str, "\r"_str, "\n"_str }) {
        auto end = version.split_once(separator);
        if (end.is_some()) version = end->get<0>();
    }
    return version.is_empty() ? None() : Some(version);
}

auto find_clang_tidy(const LintRequest&                request,
                     ref<rstd::path::Path>             compiler_path,
                     const ResolvedProcessEnvironment& environment) -> BuildResult<PathBuf> {
    if (request.clang_tidy.is_some()) {
        auto path = request.clang_tidy->clone();
        if (! path.as_path().is_absolute()) {
            path = request.build.selection.root.join(path.as_path());
            if (! path.as_path().is_absolute()) {
                auto resolved = rstd::fs::canonicalize(path.as_path());
                if (resolved.is_err())
                    return Err(
                        BuildError::System(SystemError::Io("resolve clang-tidy"_Str,
                                                           rstd::move(path),
                                                           rstd::move(resolved).unwrap_err())));
                path = rstd::move(resolved).unwrap();
            }
        }
        auto found = rstd_try(environment.locate_executable(path.as_path(), "clang-tidy"_str));
        if (found.is_some()) return Ok(rstd::move(*found));
        return Err(
            BuildError::Message(rstd::format("clang-tidy '{}' is not executable", path.as_path())));
    }

    auto directory = compiler_path.parent();
    if (directory.is_none())
        return Err(BuildError::Message(
            rstd::format("cannot find clang-tidy beside compiler '{}'", compiler_path)));
#if RSTD_OS_WINDOWS
    auto name = "clang-tidy.exe"_str;
#else
    auto name = "clang-tidy"_str;
#endif
    auto path  = PathBuf::from(*directory).join(PathBuf::from(name).as_path());
    auto found = rstd_try(environment.locate_executable(path.as_path(), "clang-tidy"_str));
    if (found.is_some()) return Ok(rstd::move(*found));
    return Err(BuildError::Message(
        rstd::format("clang-tidy '{}' is not executable for compiler '{}'; set --clang-tidy",
                     path.as_path(),
                     compiler_path)));
}

auto clang_tidy_version(ref<rstd::path::Path>             executable,
                        const ResolvedProcessEnvironment& environment) -> BuildResult<String> {
    auto arguments = Vec<String>::make();
    rstd_try(tools::command::push_path(arguments, executable));
    arguments.push("--version"_Str);
    auto output  = rstd_try(tools::command::tool_output(
        rstd::move(arguments), "clang-tidy --version"_str, environment));
    auto version = reported_version(output.as_str(), "LLVM version "_str);
    if (version.is_none()) version = reported_version(output.as_str(), "clang-tidy version "_str);
    if (version.is_none())
        return Err(BuildError::Message(
            rstd::format("cannot read the LLVM version from clang-tidy '{}'", executable)));
    return Ok(String::make(*version));
}

auto semantic_arguments(const CompileInvocation& invocation) -> Vec<String> {
    auto arguments = Vec<String>::with_capacity(invocation.arguments.len());
    auto object    = invocation.staged_object.as_path().to_str();
    auto bmi       = Option<String> {};
    if (invocation.staged_bmi.is_some()) {
        auto path = invocation.staged_bmi->as_path().to_str();
        if (path.is_some())
            bmi = Some(rstd::format("{}{}", toolchain::clang_options::MODULE_OUTPUT, *path));
    }
    for (usize index {}; index < invocation.arguments.len(); ++index) {
        auto argument = invocation.arguments[index].as_str();
        if (argument == toolchain::clang_options::OUTPUT && object.is_some() &&
            index + usize(1) < invocation.arguments.len() &&
            invocation.arguments[index + usize(1)].as_str() == *object) {
            ++index;
            continue;
        }
        if (bmi.is_some() && argument == bmi->as_str()) continue;
        arguments.push(String::make(argument));
    }
    return arguments;
}

auto check_identity(const AnalysisBuildUnit& unit, ref<str> source, const Vec<String>& arguments)
    -> String {
    auto identity = String::make();
    auto add      = [&](ref<str> value) {
        identity.push_str(rstd::format("{}:{}\n", value.size(), value).as_str());
    };
    add(unit.compiler.build_identity.as_str());
    add(source);
    add(unit.invocation.identity_working_directory.as_str());
    for (const auto& argument : arguments) {
        identity.push_str("arg "_str);
        add(argument.as_str());
    }
    for (const auto& input : unit.invocation.identity_inputs) {
        identity.push_str("input "_str);
        add(input.as_str());
    }
    return identity;
}

auto prepare_checks(const LintRequest&                request,
                    const Vec<AnalysisBuildUnit>&     units,
                    const ResolvedProcessEnvironment& environment)
    -> BuildResult<Vec<CheckInvocation>> {
    auto checks            = Vec<CheckInvocation>::with_capacity(units.len());
    auto seen              = rstd::collections::BTreeMap<String, empty>::make();
    auto tools_by_compiler = rstd::collections::BTreeMap<String, PathBuf>::make();
    auto versions_by_tool  = rstd::collections::BTreeMap<String, String>::make();
    for (const auto& unit : units) {
        if (unit.invocation.arguments.is_empty()) {
            return Err(BuildError::Message(
                rstd::format("lint unit '{}' has no compiler invocation", unit.source.as_path())));
        }
        auto source = unit.source.as_path().to_str();
        if (source.is_none())
            return Err(BuildError::Message(
                rstd::format("lint source '{}' is not valid UTF-8", unit.source.as_path())));
        auto semantic = semantic_arguments(unit.invocation);
        auto identity = check_identity(unit, *source, semantic);
        if (seen.contains_key(identity.as_str())) continue;
        seen.insert(rstd::move(identity), empty {});

        auto compiler_path = PathBuf::from(semantic[usize {}].as_str());
        auto is_c          = compiler_path.as_path() == unit.compiler.c_path.as_path();
        auto version_text =
            is_c ? unit.compiler.c_version.as_str() : unit.compiler.version.as_str();
        auto expected = reported_version(version_text, "clang version "_str);
        if (expected.is_none()) {
            return Err(BuildError::Message(
                rstd::format("cannot read the Clang version for '{}'", compiler_path.as_path())));
        }
        auto compiler_key = rstd::format("{}\n{}", compiler_path.as_path(), *expected);
        if (! tools_by_compiler.contains_key(compiler_key.as_str())) {
            auto tool = rstd_try(find_clang_tidy(request, compiler_path.as_path(), environment));
            auto key  = tool.as_path().to_str();
            if (key.is_none())
                return Err(BuildError::Message(
                    rstd::format("clang-tidy path '{}' is not valid UTF-8", tool.as_path())));
            if (! versions_by_tool.contains_key(*key)) {
                auto version = rstd_try(clang_tidy_version(tool.as_path(), environment));
                versions_by_tool.insert(String::make(*key), rstd::move(version));
            }
            const auto& actual = **versions_by_tool.get(*key);
            if (actual.as_str() != *expected) {
                return Err(BuildError::Message(
                    rstd::format("clang-tidy '{}' uses LLVM {}, but compiler '{}' uses Clang {}",
                                 tool.as_path(),
                                 actual.as_str(),
                                 compiler_path.as_path(),
                                 *expected)));
            }
            tools_by_compiler.insert(compiler_key.clone(), rstd::move(tool));
        }

        auto arguments = Vec<String>::with_capacity(semantic.len() + usize(5));
        rstd_try(tools::command::push_path(
            arguments, (*tools_by_compiler.get(compiler_key.as_str()))->as_path()));
        if (request.checks.is_some()) {
            arguments.push(rstd::format("--checks={}", request.checks->as_str()));
        }
        if (request.warnings_as_errors.is_some()) {
            arguments.push(
                rstd::format("--warnings-as-errors={}", request.warnings_as_errors->as_str()));
        }
        arguments.push(String::make(*source));
        arguments.push("--"_Str);
        for (usize index(1); index < semantic.len(); ++index)
            arguments.push(rstd::move(semantic[index]));
        checks.push(CheckInvocation {
            .arguments = rstd::move(arguments),
            .source    = unit.source.as_path(),
            .directory = unit.invocation.working_directory.as_path(),
        });
    }
    return Ok(rstd::move(checks));
}

auto run_check(const CheckInvocation& check, const ResolvedProcessEnvironment& environment)
    -> CommandOutput {
    auto result =
        run_command(check.arguments, environment, Some(ref<rstd::path::Path>(check.directory)));
    if (result.is_err()) {
        auto error = rstd::move(result).unwrap_err();
        return CommandOutput {
            .exit_code      = i32(-1),
            .standard_error = rstd::format("lito: cannot lint '{}': {}\n", check.source, error),
        };
    }
    if (result->exit_code == i32(-1)) {
        result->standard_error.push_str(
            rstd::format("lito: clang-tidy terminated while checking '{}'\n", check.source)
                .as_str());
    } else if (result->exit_code != i32 {} && result->standard_output.is_empty() &&
               result->standard_error.is_empty()) {
        result->standard_error =
            rstd::format("lito: clang-tidy failed for '{}' with exit code {}\n",
                         check.source,
                         result->exit_code);
    }
    return rstd::move(result).unwrap();
}

auto run_checks(const Vec<CheckInvocation>&       checks,
                const ResolvedProcessEnvironment& environment,
                ResolvedCompileExecution          policy) -> BuildResult<LintSummary> {
    auto count = checks.len();
    if (count == usize {}) return Ok(LintSummary {});
    auto jobs = count < policy.jobs ? count : policy.jobs;
    if (policy.max_in_flight < jobs) jobs = policy.max_in_flight;
    auto created = rstd::thread::ThreadPoolBuilder::make()
                       .worker_count(jobs)
                       .thread_name("lito-lint"_Str)
                       .build();
    if (created.is_err())
        return Err(BuildError::System(SystemError::Io(
            "create lint worker pool"_Str, PathBuf::make(), rstd::move(created).unwrap_err())));
    auto pool          = rstd::move(created).unwrap();
    auto created_tasks = rstd::thread::BlockingTaskSet<CommandOutput>::make(pool.handle(), jobs);
    if (created_tasks.is_err()) {
        rstd::move(pool).join();
        return Err(BuildError::System(SystemError::Io(
            "create lint task set"_Str, PathBuf::make(), rstd::move(created_tasks).unwrap_err())));
    }

    auto tasks   = rstd::move(created_tasks).unwrap();
    auto results = Vec<Option<CommandOutput>>::with_capacity(count);
    for (usize index {}; index < count; ++index) results.emplace_back();
    auto summary = LintSummary {};
    auto next    = usize {};
    auto active  = usize {};
    auto stopped = false;
    while ((! stopped && next < count) || active != usize {}) {
        while (! stopped && next < count && active < jobs) {
            auto submitted = tasks.try_submit([&checks, &environment, index = next] {
                return run_check(checks[index], environment);
            });
            if (submitted.is_err()) {
                summary.failed = true;
                summary.diagnostics.push_str("lito: cannot submit lint task\n"_str);
                stopped = true;
                break;
            }
            ++next;
            ++active;
        }
        if (active == usize {}) break;
        auto completed = tasks.recv();
        if (completed.is_none()) {
            summary.failed = true;
            summary.diagnostics.push_str("lito: lint task set closed before completion\n"_str);
            break;
        }
        --active;
        auto index     = completed->id();
        results[index] = rstd::move(*completed).into_value();
    }
    tasks.close();
    rstd::move(pool).join();
    for (usize index {}; index < next; ++index) {
        if (results[index].is_none()) {
            summary.failed = true;
            summary.diagnostics.push_str(
                rstd::format("lito: lint task for '{}' did not complete\n", checks[index].source)
                    .as_str());
            continue;
        }
        const auto& result = *results[index];
        ++summary.checked;
        summary.output.push_str(result.standard_output.as_str());
        summary.diagnostics.push_str(result.standard_error.as_str());
        summary.failed |= result.exit_code != i32 {};
    }
    return Ok(rstd::move(summary));
}

} // namespace

auto lint(LintRequest request) -> BuildResult<LintSummary> {
    auto policy      = rstd_try(resolve_compile_execution(request.build.execution.compile));
    auto environment = rstd_try(ResolvedProcessEnvironment::resolve(request.build.environment));
    auto resolver =
        tools::ToolResolver(environment, request.build.tools.clone(), request.build.tool_reporter);
    auto prepared = rstd_try(prepare_analysis_build(request.build, resolver));
    auto checks   = rstd_try(prepare_checks(request, prepared.units, environment));
    return run_checks(checks, environment, policy);
}

} // namespace lito
