export module lito.toolchain.clang:options;

import rstd;
import lito.core;
import lito.cpp;
import lito.system;

using namespace rstd::prelude;
using namespace rstd::literals;

export namespace lito::toolchain::clang_options
{

inline constexpr auto VERSION             = "--version"_str;
inline constexpr auto HELP                = "--help"_str;
inline constexpr auto PRINT_COMPILER_PATH = "-print-prog-name=clang++"_str;
inline constexpr auto PRINT_COMMAND       = "-###"_str;
inline constexpr auto SYNTAX_ONLY         = compiler::driver::SYNTAX_ONLY;
inline constexpr auto PRINT_TARGET_TRIPLE = "-print-target-triple"_str;
inline constexpr auto PRINT_TARGETS       = "--print-targets"_str;
inline constexpr auto PRINT_RESOURCE_DIR  = "-print-resource-dir"_str;

inline constexpr auto RESOURCE_DIR          = "-resource-dir"_str;
inline constexpr auto STANDARD              = "-std="_str;
inline constexpr auto NO_RTTI               = "-fno-rtti"_str;
inline constexpr auto RTTI                  = "-frtti"_str;
inline constexpr auto NO_EXCEPTIONS         = "-fno-exceptions"_str;
inline constexpr auto EXCEPTIONS            = "-fexceptions"_str;
inline constexpr auto DEFINE                = "-D"_str;
inline constexpr auto INCLUDE               = "-I"_str;
inline constexpr auto STANDARD_CPP_INCLUDES = "standard-cpp-includes"_str;

constexpr auto prefix_map(compiler::PrefixMapKind kind) noexcept -> ref<str> {
    switch (kind) {
    case compiler::PrefixMapKind::Debug: return "-fdebug-prefix-map"_str;
    case compiler::PrefixMapKind::Macro: return "-fmacro-prefix-map"_str;
    case compiler::PrefixMapKind::File: return "-ffile-prefix-map"_str;
    }
    return {};
}

constexpr auto file_reproducible(bool enabled) noexcept -> ref<str> {
    return enabled ? "-ffile-reproducible"_str : "-fno-file-reproducible"_str;
}

constexpr auto include_directory(compiler::IncludeDirectoryKind kind) noexcept -> ref<str> {
    switch (kind) {
    case compiler::IncludeDirectoryKind::User: return INCLUDE;
    case compiler::IncludeDirectoryKind::System: return "-isystem"_str;
    case compiler::IncludeDirectoryKind::Quote: return "-iquote"_str;
    case compiler::IncludeDirectoryKind::After: return "-idirafter"_str;
    }
    return {};
}

inline constexpr auto DEPENDENCIES      = compiler::driver::DEPENDENCIES;
inline constexpr auto DEPENDENCY_TARGET = compiler::driver::DEPENDENCY_TARGET;
inline constexpr auto DEPENDENCY_FILE   = compiler::driver::DEPENDENCY_FILE;
inline constexpr auto PREPROCESS        = compiler::driver::PREPROCESS;
inline constexpr auto DUMP_MACROS       = "-dM"_str;
inline constexpr auto VERBOSE           = "-v"_str;
inline constexpr auto NO_LINE_MARKERS   = "-P"_str;
inline constexpr auto STANDARD_INPUT    = "-"_str;

inline constexpr auto LANGUAGE               = compiler::driver::LANGUAGE;
inline constexpr auto CXX_SOURCE             = "c++"_str;
inline constexpr auto OBJECTIVE_CXX_SOURCE   = "objective-c++"_str;
inline constexpr auto C_SOURCE               = "c"_str;
inline constexpr auto CXX_MODULE             = "c++-module"_str;
inline constexpr auto MODULE_OUTPUT          = "-fmodule-output="_str;
inline constexpr auto MODULE_FILE            = "-fmodule-file="_str;
inline constexpr auto EMBED_ALL_FILES        = "-fmodules-embed-all-files"_str;
inline constexpr auto COMPILE                = compiler::driver::COMPILE;
inline constexpr auto PRECOMPILE_REDUCED_BMI = compiler::driver::PRECOMPILE_REDUCED_BMI;
inline constexpr auto OUTPUT                 = compiler::driver::OUTPUT;
inline constexpr auto ARCHIVE_CREATE         = "rcs"_str;
inline constexpr auto WHOLE_ARCHIVE          = "-Wl,--whole-archive"_str;
inline constexpr auto NO_WHOLE_ARCHIVE       = "-Wl,--no-whole-archive"_str;
inline constexpr auto LINKER_ARGUMENT        = "-Xlinker"_str;
inline constexpr auto FORCE_LOAD             = "-force_load"_str;
inline constexpr auto NO_STANDARD_LIBRARY    = "-nostdlib++"_str;

inline void
push_system_library(Vec<String>& command, ref<str> name, const lito::system::TargetInfo& target) {
    if (target.is_msvc()) {
        // Bare .lib inputs are checked by the driver before the linker searches LIB.
        command.push(String::make(LINKER_ARGUMENT));
        command.push(rstd::format("{}.lib", name));
    } else {
        command.push(rstd::format("-l{}", name));
    }
}

constexpr auto standard_library(lito::config::StandardLibrary   value,
                                const lito::system::TargetInfo& target) noexcept -> ref<str> {
    if (target.is_msvc()) return {};
    switch (value) {
    case lito::config::StandardLibrary::Libstdcxx: return "-stdlib=libstdc++"_str;
    case lito::config::StandardLibrary::Libcxx: return "-stdlib=libc++"_str;
    case lito::config::StandardLibrary::Msvc: return {};
    }
    return {};
}

inline void
push_exception_options(Vec<String>& command, const lito::system::TargetInfo& target, bool enabled) {
    if (! enabled || target.triple.as_str() != "wasm32-unknown-unknown"_str) {
        command.push(String::make(enabled ? EXCEPTIONS : NO_EXCEPTIONS));
        return;
    }
    // Clang 22 still defaults to the legacy try/catch encoding.
    command.push("-fwasm-exceptions"_Str);
    command.push("-mllvm"_Str);
    command.push("-wasm-use-legacy-eh=false"_Str);
}

inline void push_wasm_exception_linker_options(Vec<String>& command) {
    // wasm-ld runs its own LLVM backend for bitcode, without the driver's cc1 options.
    command.push(
        "-Wl,-mllvm,-exception-model=wasm,-mllvm,-wasm-enable-eh,-mllvm,-wasm-use-legacy-eh=false"_Str);
}

inline void push_standard_library_linker_options(Vec<String>&                    command,
                                                 lito::config::StandardLibrary   value,
                                                 const lito::system::TargetInfo& target,
                                                 bool                            link) {
    if (link) {
        if (target.is_msvc()) {
            if (value == lito::config::StandardLibrary::Libcxx) command.push("-lc++"_Str);
        } else if (auto option = standard_library(value, target); ! option.is_empty()) {
            command.push(String::make(option));
        }
        return;
    }

    command.push(String::make(NO_STANDARD_LIBRARY));
    if (! target.is_msvc()) return;
    // COFF objects can request the C++ library through /DEFAULTLIB even with -nostdlib++.
    constexpr auto defaults = array<ref<str>, 6> { "msvcprt"_str,  "msvcprtd"_str, "libcpmt"_str,
                                                   "libcpmtd"_str, "c++"_str,      "libc++"_str };
    for (auto library : defaults) {
        command.push(String::make(LINKER_ARGUMENT));
        command.push(rstd::format("/nodefaultlib:{}.lib", library));
    }
}

constexpr auto bmi(cpp::BmiMode value) noexcept -> ref<str> {
    return value == cpp::BmiMode::Reduced ? "-fmodules-reduced-bmi"_str
                                          : "-fno-modules-reduced-bmi"_str;
}

} // namespace lito::toolchain::clang_options
