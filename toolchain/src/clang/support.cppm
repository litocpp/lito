module;
#include <rstd/macro.hpp>

export module lito.toolchain.clang:support;

import rstd;
import lito.core;
import lito.cpp;
import lito.toolchain.common;
import lito.system;
import lito.frontend;
import :arguments;
import :options;
import :preprocessor_environment;

using namespace rstd::prelude;
using namespace lito::system;
using namespace rstd::literals;

namespace lito
{
namespace preprocessor = frontend::preprocessor;
}

namespace lito
{

auto create_parent(ref<rstd::path::Path> path) -> ToolchainResult<empty> {
    auto parent = path.parent();
    if (parent.is_none()) {
        return Err(ToolchainError::Message(rstd::format("output path '{}' has no parent", path)));
    }
    auto created = rstd::fs::create_dir_all(*parent);
    if (created.is_err()) {
        return Err(ToolchainError::Io(
            "create directory"_Str, PathBuf::from(*parent), rstd::move(created).unwrap_err()));
    }
    return Ok(empty {});
}

auto staging_path(ref<rstd::path::Path> output) -> ToolchainResult<PathBuf> {
    auto text = output.to_str();
    if (text.is_none()) {
        return Err(
            ToolchainError::Message(rstd::format("output path '{}' is not valid UTF-8", output)));
    }
    auto value = String::make(*text);
    value.push_str(".lito-building"_str);
    return Ok(PathBuf::from(rstd::move(value)));
}

auto compile_staging_path(ref<rstd::path::Path> output) -> ToolchainResult<PathBuf> {
    rstd_try(create_parent(output));
    return staging_path(output);
}

auto process_compile_staging_suffix() -> ref<str> {
    static const auto suffix = [] {
        auto bytes = array<u8, 8> {};
        if (rstd::random::fill_secure(bytes.as_mut_slice()).is_err()) {
            auto time = rstd::time::SystemTime::now().as_unix_time();
            return rstd::format(".{}-{}-{}", rstd::process::id(), time.seconds, time.nanoseconds);
        }
        auto        result  = "."_Str;
        auto        digits  = "0123456789abcdef"_str;
        const auto& entropy = bytes;
        for (auto byte : entropy) {
            auto value = byte.to_primitive();
            result.push_ascii(digits[usize(value >> 4)]);
            result.push_ascii(digits[usize(value & 0x0f)]);
        }
        return result;
    }();
    return suffix.as_str();
}

auto with_private_compile_staging(const CompileInvocation& invocation) -> CompileInvocation {
    auto runtime = invocation.clone();
    auto primary = invocation.primary_output().as_path().to_str();
    auto bmi     = invocation.staged_bmi.is_some() ? invocation.staged_bmi->as_path().to_str()
                                                   : Option<ref<str>> {};
    for (auto index = usize(1); index < runtime.arguments.len(); ++index) {
        auto& argument = runtime.arguments[index];
        if (primary.is_some() && argument.as_str() == *primary &&
            runtime.arguments[index - usize(1)].as_str() == toolchain::clang_options::OUTPUT) {
            argument = rstd::format("{}{}", *primary, process_compile_staging_suffix());
            runtime.primary_output() = PathBuf::from(argument.as_str());
        }
        if (bmi.is_some() &&
            argument.as_str().strip_prefix(toolchain::clang_options::MODULE_OUTPUT) == bmi) {
            auto private_path = rstd::format("{}{}", *bmi, process_compile_staging_suffix());
            argument          = rstd::format(
                "{}{}", toolchain::clang_options::MODULE_OUTPUT, private_path.as_str());
            runtime.staged_bmi = Some(PathBuf::from(private_path.as_str()));
        }
    }
    for (auto& output : runtime.plugin_outputs) {
        auto path =
            rstd::format("{}{}", output.staged_path.as_path(), process_compile_staging_suffix());
        output.staged_path = PathBuf::from(path.as_str());
        runtime.arguments.push("-Xclang"_Str);
        runtime.arguments.push(rstd::format("-plugin-arg-{}", output.plugin.as_str()));
        runtime.arguments.push("-Xclang"_Str);
        runtime.arguments.push(rstd::format("output={}={}", output.name.as_str(), path.as_str()));
    }
    return runtime;
}

auto clear_staged_output(ref<rstd::path::Path> path) -> ToolchainResult<empty> {
    auto exists = rstd::fs::exists(path);
    if (exists.is_err()) {
        return Err(ToolchainError::Io(
            "inspect staged output"_Str, PathBuf::from(path), exists.unwrap_err()));
    }
    if (! *exists) return Ok(empty {});
    auto removed = rstd::fs::remove_file(path);
    if (removed.is_err()) {
        return Err(ToolchainError::Io(
            "remove stale staged output"_Str, PathBuf::from(path), removed.unwrap_err()));
    }
    return Ok(empty {});
}

auto publish_output(ref<rstd::path::Path> staged, ref<rstd::path::Path> final)
    -> ToolchainResult<empty> {
    auto exists = rstd::fs::exists(staged);
    if (exists.is_err()) {
        return Err(ToolchainError::Io(
            "inspect staged output"_Str, PathBuf::from(staged), exists.unwrap_err()));
    }
    if (! *exists) {
        return Err(ToolchainError::Message(
            rstd::format("compiler did not produce staged output '{}'", staged)));
    }
    auto published = rstd::fs::rename(staged, final);
    if (published.is_err()) {
        return Err(ToolchainError::Io(
            (rstd::format("publish compiler output as '{}'", final).as_str()).into(),
            PathBuf::from(staged),
            published.unwrap_err()));
    }
    return Ok(empty {});
}

auto verify_staged_output(ref<rstd::path::Path> path) -> ToolchainResult<empty> {
    auto exists = rstd::fs::exists(path);
    if (exists.is_err()) {
        return Err(ToolchainError::Io(
            "inspect staged output"_Str, PathBuf::from(path), exists.unwrap_err()));
    }
    if (! *exists) {
        return Err(ToolchainError::Message(
            rstd::format("compiler did not produce staged output '{}'", path)));
    }
    return Ok(empty {});
}

auto invocation_working_directory(ref<rstd::path::Path> working_directory)
    -> ToolchainResult<String> {
    auto working = working_directory.to_str();
    if (working.is_none()) {
        return Err(ToolchainError::Message(
            rstd::format("compile working directory '{}' is not valid UTF-8", working_directory)));
    }
    return Ok(String::make(*working));
}

auto argument_identity(ref<str> recipe, const Vec<String>& arguments) -> String {
    auto identity = String::make(recipe);
    identity.push_ascii('\n');
    for (const auto& argument : arguments) {
        identity.push_str(rstd::format("{}:{}\n", argument.size(), argument.as_str()).as_str());
    }
    return identity;
}

auto clang_warning_option(compiler::CompilerWarningOption option) noexcept -> ref<str> {
    switch (option.warning) {
    case compiler::CompilerWarning::All: return option.enabled ? "-Wall"_str : "-Wno-all"_str;
    case compiler::CompilerWarning::Pedantic:
        return option.enabled ? "-Wpedantic"_str : "-Wno-pedantic"_str;
    case compiler::CompilerWarning::GnuStatementExpression:
        return option.enabled ? "-Wgnu-statement-expression"_str
                              : "-Wno-gnu-statement-expression"_str;
    case compiler::CompilerWarning::DeprecatedDeclarations:
        return option.enabled ? "-Wdeprecated-declarations"_str
                              : "-Wno-deprecated-declarations"_str;
    case compiler::CompilerWarning::Deprecated:
        return option.enabled ? "-Wdeprecated"_str : "-Wno-deprecated"_str;
    case compiler::CompilerWarning::UnknownAttributes:
        // Lito reports unknown attributes from the native frontend facts.
        return "-Wno-unknown-attributes"_str;
    case compiler::CompilerWarning::ReturnTypeError: return "-Werror=return-type"_str;
    }
    return {};
}

auto position_independent_option(compiler::PositionIndependentMode mode) -> ref<str> {
    using Mode = compiler::PositionIndependentMode;
    switch (mode) {
    case Mode::Default:
    case Mode::Pic: return "-fPIC"_str;
    case Mode::Disabled: return "-fno-PIC"_str;
    case Mode::SmallPic: return "-fpic"_str;
    case Mode::Pie: return "-fPIE"_str;
    case Mode::SmallPie: return "-fpie"_str;
    }
    rstd::unreachable();
}

auto append_diagnostics(Vec<String>&                       command,
                        const compiler::DiagnosticOptions& options,
                        bool                               semantic_only) -> void {
    options.visit(
        [&](compiler::CompilerWarningOption warning) {
            if (! semantic_only || warning.affects_scan())
                toolchain::command::push_option(command, clang_warning_option(warning));
        },
        [&](const String& option) {
            if (! semantic_only) command.push(option.clone());
        });
}

auto append_common_options(Vec<String>&                          command,
                           const compiler::CommonCompileOptions& options,
                           const TargetInfo&                     target,
                           bool                                  semantic_only) -> void {
    command.push(rstd::format("--target={}", target.triple.as_str()));
    if ((target.architecture == Architecture::Wasm32 ||
         target.architecture == Architecture::Wasm64) &&
        target.operating_system == "unknown"_str) {
        toolchain::command::push_option(command, "-ffreestanding"_str);
    }
    if (options.target.sysroot.is_some()) {
        command.push(rstd::format("--sysroot={}", options.target.sysroot->as_str()));
    }
    auto optimization = cpp::cpp_optimization_option(options.codegen.optimization);
    if (! optimization.is_empty()) toolchain::command::push_option(command, optimization);
    if (! semantic_only) {
        // Clang may enable debug information when the format follows -g0.
        for (const auto& option : options.driver_options) {
            if (option.effect == compiler::CompilerDriverOptionEffect::DebugFormat)
                command.push(option.value.clone());
        }
        auto debug = cpp::cpp_debug_option(options.codegen.debug_info);
        if (! debug.is_empty()) toolchain::command::push_option(command, debug);
        auto lto = cpp::cpp_lto_option(options.codegen.lto);
        if (! lto.is_empty()) toolchain::command::push_option(command, lto);
    }
    if (target.family != TargetFamily::Windows) {
        toolchain::command::push_option(
            command, position_independent_option(options.codegen.position_independent_code));
    }
    for (const auto& mapping : options.prefix_maps) {
        if (semantic_only && ! mapping.affects_scan()) continue;
        command.push(rstd::format("{}={}={}",
                                  toolchain::clang_options::prefix_map(mapping.kind),
                                  mapping.from.as_str(),
                                  mapping.to.as_str()));
    }
    if (options.file_reproducible.is_some())
        toolchain::command::push_option(
            command, toolchain::clang_options::file_reproducible(*options.file_reproducible));
    for (const auto& option : options.driver_options) {
        if (option.effect == compiler::CompilerDriverOptionEffect::DebugFormat) continue;
        if (! semantic_only || option.affects_scan()) command.push(option.value.clone());
    }
    if (target.is_msvc() && options.microsoft_runtime_library.is_some()) {
        command.push(rstd::format(
            "-fms-runtime-lib={}",
            compiler::microsoft_runtime_library_name(*options.microsoft_runtime_library)));
    }
    if (compiler::uses_posix_threads(options)) command.push("-pthread"_Str);
}

auto append_typed_options(Vec<String>&                  command,
                          const cpp::CppCompileOptions& options,
                          const TargetInfo&             target,
                          bool                          semantic_only) -> void {
    append_common_options(command, options.common, target, semantic_only);
    if (! semantic_only) {
        command.push(
            rstd::format("-fvisibility={}",
                         cpp::cpp_symbol_visibility_name(options.codegen.visibility.symbols)));
        if (options.codegen.visibility.types.is_some()) {
            command.push(
                rstd::format("-ftype-visibility={}",
                             cpp::cpp_symbol_visibility_name(*options.codegen.visibility.types)));
        }
        if (options.codegen.visibility.inlines_hidden) {
            toolchain::command::push_option(command, "-fvisibility-inlines-hidden"_str);
        }
    }
    switch (options.language.sized_deallocation) {
    case cpp::CppSizedDeallocation::Auto: break;
    case cpp::CppSizedDeallocation::Enabled:
        toolchain::command::push_option(command, "-fsized-deallocation"_str);
        break;
    case cpp::CppSizedDeallocation::Disabled:
        toolchain::command::push_option(command, "-fno-sized-deallocation"_str);
        break;
    }
    for (const auto& option : options.language.modes) command.push(option.value.clone());
    for (const auto& option : options.abi.modes) command.push(option.value.clone());
    for (const auto& option : options.target.features) command.push(option.value.clone());
    for (const auto& option : options.codegen.modes) command.push(option.value.clone());
    for (const auto& option : options.codegen.instrumentation) command.push(option.clone());
    toolchain::command::push_option(command,
                                    options.language.rtti ? toolchain::clang_options::RTTI
                                                          : toolchain::clang_options::NO_RTTI);
    toolchain::clang_options::push_exception_options(command, target, options.language.exceptions);
    for (const auto& option : options.vendor) {
        if (semantic_only && (option.effect == cpp::CppVendorOptionEffect::Codegen ||
                              option.effect == cpp::CppVendorOptionEffect::Diagnostic)) {
            continue;
        }
        if (option.preserve_raw_tokens) {
            for (const auto& token : option.raw_tokens) command.push(token.clone());
        } else {
            command.push(option.value.clone());
        }
    }
    append_diagnostics(command, options.diagnostics, semantic_only);
}

auto append_c_typed_options(Vec<String>&                    command,
                            const lito::c::CCompileOptions& options,
                            const TargetInfo&               target,
                            bool                            semantic_only) -> void {
    append_common_options(command, options.common, target, semantic_only);
    for (const auto& option : options.vendor) {
        if (semantic_only && (option.effect == lito::c::CVendorOptionEffect::Codegen ||
                              option.effect == lito::c::CVendorOptionEffect::Diagnostic)) {
            continue;
        }
        if (option.preserve_raw_tokens) {
            for (const auto& token : option.raw_tokens) command.push(token.clone());
        } else {
            command.push(option.value.clone());
        }
    }
    append_diagnostics(command, options.diagnostics, semantic_only);
}

} // namespace lito
