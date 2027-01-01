export module lito.toolchain.clang:arguments;

import rstd;
import lito.core;
import lito.cpp;
import :options;

using namespace rstd::prelude;
using namespace rstd::literals;

namespace lito
{

auto definition(ref<str> name) -> cpp::CompilerArgumentDefinition {
    return cpp::CompilerArgumentDefinition {
        .name      = String::make(name),
        .spellings = Vec<cpp::CompilerArgumentSpelling>::make(),
    };
}

auto spelling(cpp::CompilerArgumentDefinition& definition,
              ref<str>                         value,
              cpp::CompilerArgumentValueForm form = cpp::CompilerArgumentValueForm::None) -> void {
    definition.spellings.push(cpp::CompilerArgumentSpelling {
        .value = String::make(value),
        .form  = form,
    });
}

auto add(cpp::CppArgumentSchema&        schema,
         cpp::CppCompilerArgumentKind   kind,
         ref<str>                       name,
         ref<str>                       value,
         cpp::CompilerArgumentValueForm form,
         ref<str>                       family = {}) -> void {
    auto item = definition(name);
    spelling(item, value, form);
    schema.add(kind, rstd::move(item), family);
}

auto add_toggles(cpp::CppArgumentSchema&      schema,
                 cpp::CppCompilerArgumentKind kind,
                 ref<str>                     name,
                 ref<str>                     family,
                 ref<str>                     enabled,
                 ref<str>                     disabled) -> void {
    auto item = definition(name);
    spelling(item, enabled);
    spelling(item, disabled);
    schema.add(kind, rstd::move(item), family);
}

auto add_warning(cpp::CppArgumentSchema&   schema,
                 compiler::CompilerWarning warning,
                 bool                      enabled,
                 ref<str>                  name,
                 ref<str>                  spelling_value) -> void {
    auto item = definition(name);
    spelling(item, spelling_value);
    schema.add_typed(cpp::CppCompilerArgument::Common(
                         compiler::CommonCompilerArgument::Warning(compiler::CompilerWarningOption {
                             .warning = warning,
                             .enabled = enabled,
                         })),
                     rstd::move(item));
}

auto add_position_independent_options(cpp::CppArgumentSchema& schema) -> void {
    using Mode      = compiler::PositionIndependentMode;
    const auto bind = [&](ref<str> value, Mode mode) {
        auto item = definition(value);
        spelling(item, value);
        schema.add_typed(cpp::CppCompilerArgument::Common(
                             compiler::CommonCompilerArgument::PositionIndependentCode(mode)),
                         rstd::move(item));
    };
    bind("-fPIC"_str, Mode::Pic);
    bind("-fpic"_str, Mode::SmallPic);
    bind("-fPIE"_str, Mode::Pie);
    bind("-fpie"_str, Mode::SmallPie);
    bind("-fno-PIC"_str, Mode::Disabled);
    bind("-fno-pic"_str, Mode::Disabled);
    bind("-fno-PIE"_str, Mode::Disabled);
    bind("-fno-pie"_str, Mode::Disabled);
}

auto add_path_mapping_options(cpp::CppArgumentSchema& schema) -> void {
    using Kind             = compiler::PrefixMapKind;
    constexpr Kind kinds[] = { Kind::Debug, Kind::Macro, Kind::File };
    for (auto kind : kinds) {
        auto name = toolchain::clang_options::prefix_map(kind);
        auto item = definition(name);
        spelling(item, name, cpp::CompilerArgumentValueForm::Equals);
        schema.add_binding(rstd::move(item),
                           cpp::CppCompilerArgumentBinding {
                               .kind            = cpp::CppCompilerArgumentKind::PrefixMap,
                               .prefix_map_kind = kind,
                           });
    }
    constexpr bool modes[] = { true, false };
    for (auto enabled : modes) {
        auto name = toolchain::clang_options::file_reproducible(enabled);
        auto item = definition(name);
        spelling(item, name);
        schema.add_typed(cpp::CppCompilerArgument::Common(
                             compiler::CommonCompilerArgument::FileReproducible(enabled)),
                         rstd::move(item));
    }
}

auto add_common_codegen_options(cpp::CppArgumentSchema& schema) -> void {
    using Kind                   = cpp::CppCompilerArgumentKind;
    using Form                   = cpp::CompilerArgumentValueForm;
    constexpr ref<str> codegen[] = {
        "-fstrict-aliasing"_str,
        "-fno-strict-aliasing"_str,
        "-ffunction-sections"_str,
        "-fno-function-sections"_str,
        "-fdata-sections"_str,
        "-fno-data-sections"_str,
        "-fomit-frame-pointer"_str,
        "-fno-omit-frame-pointer"_str,
        "-fplt"_str,
        "-fno-plt"_str,
        "-fasynchronous-unwind-tables"_str,
        "-fno-asynchronous-unwind-tables"_str,
        "-ffat-lto-objects"_str,
        "-fno-fat-lto-objects"_str,
        "-fstack-clash-protection"_str,
        "-fno-stack-clash-protection"_str,
        "-pipe"_str,
    };
    for (auto flag : codegen) add(schema, Kind::DriverCodegen, flag, flag, Form::None);
    add(schema, Kind::DriverCodegen, "align-loops"_str, "-falign-loops"_str, Form::Equals);
    auto veclib = definition("veclib"_str);
    spelling(veclib, "-fveclib"_str, Form::Equals);
    veclib.allowed_values.push("Accelerate"_Str);
    veclib.allowed_values.push("AMDLIBM"_Str);
    veclib.allowed_values.push("ArmPL"_Str);
    veclib.allowed_values.push("Darwin_libsystem_m"_Str);
    veclib.allowed_values.push("libmvec"_Str);
    veclib.allowed_values.push("MASSV"_Str);
    veclib.allowed_values.push("none"_Str);
    veclib.allowed_values.push("SLEEF"_Str);
    veclib.allowed_values.push("SVML"_Str);
    schema.add(Kind::DriverCodegen, rstd::move(veclib));

    constexpr ref<str> protector[] = {
        "-fstack-protector"_str,
        "-fstack-protector-strong"_str,
        "-fstack-protector-all"_str,
        "-fno-stack-protector"_str,
    };
    for (auto flag : protector) add(schema, Kind::DriverPreprocessor, flag, flag, Form::None);
    auto control_flow = definition("control-flow-protection"_str);
    spelling(control_flow, "-fcf-protection"_str, Form::OptionalEquals);
    control_flow.allowed_values.push("none"_Str);
    control_flow.allowed_values.push("branch"_Str);
    control_flow.allowed_values.push("return"_Str);
    control_flow.allowed_values.push("full"_Str);
    schema.add(Kind::DriverPreprocessor, rstd::move(control_flow));

    add_toggles(schema,
                Kind::DriverLanguage,
                "strict-overflow"_str,
                {},
                "-fstrict-overflow"_str,
                "-fno-strict-overflow"_str);
    add_toggles(
        schema, Kind::DriverLanguage, "builtin"_str, {}, "-fbuiltin"_str, "-fno-builtin"_str);
    add(schema, Kind::DriverLanguage, "no-builtin-function"_str, "-fno-builtin-"_str, Form::Joined);
    add_toggles(
        schema, Kind::DriverLanguage, "fast-math"_str, {}, "-ffast-math"_str, "-fno-fast-math"_str);
    auto contraction = definition("fp-contract"_str);
    spelling(contraction, "-ffp-contract"_str, Form::Equals);
    contraction.allowed_values.push("fast"_Str);
    contraction.allowed_values.push("on"_Str);
    contraction.allowed_values.push("off"_Str);
    contraction.allowed_values.push("fast-honor-pragmas"_Str);
    schema.add(Kind::DriverLanguage, rstd::move(contraction));
}

auto add_visibility(cpp::CppArgumentSchema&      schema,
                    cpp::CppCompilerArgumentKind kind,
                    ref<str>                     name,
                    ref<str>                     value) -> void {
    auto item = definition(name);
    spelling(item, value, cpp::CompilerArgumentValueForm::Equals);
    item.allowed_values.push("default"_Str);
    item.allowed_values.push("hidden"_Str);
    item.allowed_values.push("internal"_Str);
    item.allowed_values.push("protected"_Str);
    schema.add(kind, rstd::move(item));
}

auto add_forwarding_and_actions(cpp::CppArgumentSchema& schema) -> void {
    using Form     = cpp::CompilerArgumentValueForm;
    using Kind     = cpp::CppCompilerArgumentKind;
    using Handling = cpp::CompilerArgumentHandling;
    auto forward   = [&](ref<str> group, ref<str> single, Handling handling) {
        auto item = definition(single);
        spelling(item, group, Form::CommaJoined);
        spelling(item, single, Form::Separate);
        schema.add_binding(rstd::move(item),
                           cpp::CppCompilerArgumentBinding {
                               .kind     = Kind::VendorCodegen,
                               .handling = handling,
                           });
    };
    forward("-Wp,"_str, "-Xpreprocessor"_str, Handling::ForwardPreprocessor);
    forward("-Wl,"_str, "-Xlinker"_str, Handling::ForwardLinker);
    forward("-Wa,"_str, "-Xassembler"_str, Handling::Bind);

    auto reject = [&](cpp::CompilerArgumentDefinition item, ref<str> reason) {
        schema.add_binding(rstd::move(item),
                           cpp::CppCompilerArgumentBinding {
                               .handling = Handling::Reject,
                               .reason   = String::make(reason),
                           });
    };
    compiler::driver::visit_managed_arguments(
        [&](ref<str> name, const auto& spellings, ref<str> reason) {
            auto item = definition(name);
            for (auto [value, form] : spellings) spelling(item, value, form);
            reject(rstd::move(item), reason);
        });
    add(schema,
        Kind::VendorCodegen,
        "object-file-name"_str,
        compiler::driver::OBJECT_FILE_NAME,
        Form::Equals);

    auto cc1 = definition("frontend-forwarding"_str);
    spelling(cc1, "-Xclang"_str, Form::SeparateOrEquals);
    reject(rstd::move(cc1),
           "direct frontend arguments cannot be applied by the native scanner"_str);
}

auto add_debug_arguments(cpp::CppArgumentSchema& schema) -> void {
    using Kind  = cpp::CppCompilerArgumentKind;
    using Form  = cpp::CompilerArgumentValueForm;
    using Level = manifest::DebugInfo;
    add(schema, Kind::OwnedDebugInfo, "debug-info"_str, "-g"_str, Form::OptionalJoined);
    auto format = [&](ref<str> name, Level level) {
        auto item = definition(name);
        spelling(item, name);
        schema.add_binding(rstd::move(item),
                           cpp::CppCompilerArgumentBinding {
                               .kind        = Kind::DriverDebugFormat,
                               .debug_level = Some(level),
                           });
    };
    format("-ggdb"_str, Level::Full);
    format("-ggdb0"_str, Level::None);
    format("-ggdb1"_str, Level::Limited);
    format("-ggdb2"_str, Level::Full);
    format("-ggdb3"_str, Level::Full);
    format("-gdwarf"_str, Level::Full);
    format("-gdwarf-4"_str, Level::Full);
    format("-gdwarf-5"_str, Level::Full);

    auto compression = definition("debug-compression"_str);
    spelling(compression, "-gz"_str, Form::OptionalEquals);
    compression.allowed_values.push("none"_Str);
    compression.allowed_values.push("zlib"_Str);
    compression.allowed_values.push("zstd"_Str);
    schema.add(Kind::DriverCodegen, rstd::move(compression));

    auto record = definition("record-command-line"_str);
    spelling(record, "-grecord-gcc-switches"_str);
    spelling(record, "-gno-record-gcc-switches"_str);
    spelling(record, "-grecord-command-line"_str);
    spelling(record, "-gno-record-command-line"_str);
    schema.add(Kind::VendorCodegen, rstd::move(record));
}

auto add_preprocessor_arguments(cpp::CppArgumentSchema& schema) -> void {
    using Kind = cpp::CppCompilerArgumentKind;
    using Form = cpp::CompilerArgumentValueForm;
    add(schema, Kind::MacroDefine, "define"_str, "-D"_str, Form::SeparateOrJoined);
    add(schema, Kind::MacroUndefine, "undefine"_str, "-U"_str, Form::SeparateOrJoined);
    add(schema,
        Kind::IncludeDirectory,
        "include-directory"_str,
        toolchain::clang_options::include_directory(compiler::IncludeDirectoryKind::User),
        Form::SeparateOrJoined);
    add(schema,
        Kind::SystemIncludeDirectory,
        "system-include-directory"_str,
        toolchain::clang_options::include_directory(compiler::IncludeDirectoryKind::System),
        Form::SeparateOrJoined);
    add(schema,
        Kind::QuoteIncludeDirectory,
        "quote-include-directory"_str,
        toolchain::clang_options::include_directory(compiler::IncludeDirectoryKind::Quote),
        Form::SeparateOrJoined);
    add(schema,
        Kind::AfterIncludeDirectory,
        "after-include-directory"_str,
        toolchain::clang_options::include_directory(compiler::IncludeDirectoryKind::After),
        Form::SeparateOrJoined);
    add(schema,
        Kind::LanguageMode,
        toolchain::clang_options::STANDARD_CPP_INCLUDES,
        "-nostdinc++"_str,
        Form::None,
        toolchain::clang_options::STANDARD_CPP_INCLUDES);
}

auto add_profile_arguments(cpp::CppArgumentSchema& schema) -> void {
    using Kind  = cpp::CppCompilerArgumentKind;
    using Form  = cpp::CompilerArgumentValueForm;
    auto target = definition("target"_str);
    spelling(target, "--target"_str, Form::SeparateOrEquals);
    spelling(target, "-target"_str, Form::SeparateOrEquals);
    schema.add(Kind::Target, rstd::move(target));

    auto sysroot = definition("sysroot"_str);
    spelling(sysroot, "--sysroot"_str, Form::SeparateOrEquals);
    spelling(sysroot, "-isysroot"_str, Form::SeparateOrEquals);
    schema.add(Kind::Sysroot, rstd::move(sysroot));

    add(schema,
        Kind::OwnedLanguageStandard,
        "language-standard"_str,
        "-std"_str,
        Form::SeparateOrEquals);
    add(schema, Kind::OwnedStandardLibrary, "standard-library"_str, "-stdlib"_str, Form::Equals);

    auto microsoft_runtime = definition("microsoft-runtime-library"_str);
    spelling(microsoft_runtime, "-fms-runtime-lib"_str, Form::Equals);
    microsoft_runtime.allowed_values.push("static"_Str);
    microsoft_runtime.allowed_values.push("static_dbg"_Str);
    microsoft_runtime.allowed_values.push("dll"_Str);
    microsoft_runtime.allowed_values.push("dll_dbg"_Str);
    schema.add(Kind::MicrosoftRuntime, rstd::move(microsoft_runtime));

    auto bmi = definition("bmi-representation"_str);
    spelling(bmi, "-fmodules-reduced-bmi"_str);
    spelling(bmi, "-fno-modules-reduced-bmi"_str);
    schema.add(Kind::OwnedBmiRepresentation, rstd::move(bmi));

    add_toggles(schema, Kind::OwnedRtti, "rtti"_str, {}, "-frtti"_str, "-fno-rtti"_str);
    add_toggles(schema,
                Kind::OwnedExceptions,
                "exceptions"_str,
                {},
                "-fexceptions"_str,
                "-fno-exceptions"_str);

    auto optimization = definition("optimization"_str);
    spelling(optimization, "-O"_str, Form::OptionalJoined);
    schema.add(Kind::OwnedOptimization, rstd::move(optimization));
    auto lto = definition("lto"_str);
    spelling(lto, "-flto"_str, Form::OptionalEquals);
    spelling(lto, "-fno-lto"_str);
    schema.add(Kind::OwnedLto, rstd::move(lto));
}

auto add_language_and_abi_arguments(cpp::CppArgumentSchema& schema) -> void {
    using Kind = cpp::CppCompilerArgumentKind;
    add_visibility(schema, Kind::SymbolVisibility, "symbol-visibility"_str, "-fvisibility"_str);
    add_visibility(schema, Kind::TypeVisibility, "type-visibility"_str, "-ftype-visibility"_str);
    auto inline_visibility = definition("inline-visibility-hidden"_str);
    spelling(inline_visibility, "-fvisibility-inlines-hidden"_str);
    schema.add_typed(cpp::CppCompilerArgument::InlineVisibilityHidden(true),
                     rstd::move(inline_visibility));
    auto no_inline_visibility = definition("no-inline-visibility-hidden"_str);
    spelling(no_inline_visibility, "-fno-visibility-inlines-hidden"_str);
    schema.add_typed(cpp::CppCompilerArgument::InlineVisibilityHidden(false),
                     rstd::move(no_inline_visibility));

    add_toggles(schema,
                Kind::CodegenMode,
                "direct-access-external-data"_str,
                "direct-access-external-data"_str,
                "-fdirect-access-external-data"_str,
                "-fno-direct-access-external-data"_str);

    add_toggles(
        schema, Kind::LanguageMode, "blocks"_str, "blocks"_str, "-fblocks"_str, "-fno-blocks"_str);
    add_toggles(schema,
                Kind::LanguageMode,
                "coroutines"_str,
                "coroutines"_str,
                "-fcoroutines"_str,
                "-fno-coroutines"_str);
    add_toggles(schema,
                Kind::LanguageMode,
                "hosted"_str,
                "hosted"_str,
                "-fhosted"_str,
                "-ffreestanding"_str);
    add_toggles(schema,
                Kind::LanguageMode,
                "char8-t"_str,
                "char8-t"_str,
                "-fchar8_t"_str,
                "-fno-char8_t"_str);

    auto sized_deallocation = definition("sized-deallocation"_str);
    spelling(sized_deallocation, "-fsized-deallocation"_str);
    schema.add_typed(
        cpp::CppCompilerArgument::SizedDeallocation(cpp::CppSizedDeallocation::Enabled),
        rstd::move(sized_deallocation));
    auto no_sized_deallocation = definition("no-sized-deallocation"_str);
    spelling(no_sized_deallocation, "-fno-sized-deallocation"_str);
    schema.add_typed(
        cpp::CppCompilerArgument::SizedDeallocation(cpp::CppSizedDeallocation::Disabled),
        rstd::move(no_sized_deallocation));
    add_toggles(schema,
                Kind::AbiMode,
                "char-signedness"_str,
                "char-signedness"_str,
                "-fsigned-char"_str,
                "-funsigned-char"_str);
    add_toggles(schema,
                Kind::AbiMode,
                "short-enums"_str,
                "short-enums"_str,
                "-fshort-enums"_str,
                "-fno-short-enums"_str);
    add_toggles(schema,
                Kind::AbiMode,
                "short-wchar"_str,
                "short-wchar"_str,
                "-fshort-wchar"_str,
                "-fno-short-wchar"_str);
}

auto add_target_arguments(cpp::CppArgumentSchema& schema) -> void {
    using Kind = cpp::CppCompilerArgumentKind;
    using Form = cpp::CompilerArgumentValueForm;
    add(schema,
        Kind::TargetMode,
        "architecture"_str,
        "-march"_str,
        Form::SeparateOrEquals,
        "arch"_str);
    add(schema, Kind::TargetMode, "cpu"_str, "-mcpu"_str, Form::SeparateOrEquals, "cpu"_str);
    add(schema, Kind::TargetMode, "tune"_str, "-mtune"_str, Form::SeparateOrEquals, "tune"_str);
    add(schema, Kind::TargetMode, "target-abi"_str, "-mabi"_str, Form::SeparateOrEquals, "abi"_str);

    add(schema, Kind::VendorCodegen, "llvm-backend"_str, "-mllvm"_str, Form::SeparateOrEquals);
    add(schema, Kind::Threading, "posix-threads"_str, "-pthread"_str, Form::None);
    add(schema, Kind::TargetMode, "target-mode"_str, "-m"_str, Form::Joined);
}

auto add_instrumentation_arguments(cpp::CppArgumentSchema& schema) -> void {
    using Kind = cpp::CppCompilerArgumentKind;
    using Form = cpp::CompilerArgumentValueForm;
    add(schema, Kind::Instrumentation, "sanitizer"_str, "-fsanitize"_str, Form::Equals);
    add(schema, Kind::Instrumentation, "no-sanitizer"_str, "-fno-sanitize"_str, Form::Equals);
    add(schema, Kind::Instrumentation, "sanitizer-trap"_str, "-fsanitize-trap"_str, Form::Equals);
    add(schema,
        Kind::Instrumentation,
        "no-sanitizer-trap"_str,
        "-fno-sanitize-trap"_str,
        Form::Equals);
    add(schema, Kind::Instrumentation, "openmp"_str, "-fopenmp"_str, Form::OptionalEquals);
    add(schema, Kind::Instrumentation, "no-openmp"_str, "-fno-openmp"_str, Form::OptionalEquals);
    add(schema,
        Kind::Instrumentation,
        "pointer-authentication"_str,
        "-fptrauth"_str,
        Form::OptionalJoined);
    add(schema,
        Kind::Instrumentation,
        "no-pointer-authentication"_str,
        "-fno-ptrauth"_str,
        Form::OptionalJoined);
}

auto add_diagnostic_arguments(cpp::CppArgumentSchema& schema) -> void {
    using Kind       = cpp::CppCompilerArgumentKind;
    using Form       = cpp::CompilerArgumentValueForm;
    auto return_type = definition("return-type-error"_str);
    spelling(return_type, "-Wreturn-type"_str);
    spelling(return_type, "-Wno-return-type"_str);
    spelling(return_type, "-Werror=return-type"_str);
    spelling(return_type, "-Wno-error=return-type"_str);
    schema.add_ignored(rstd::move(return_type));

    add_warning(schema, compiler::CompilerWarning::All, true, "all-warnings"_str, "-Wall"_str);
    add_warning(
        schema, compiler::CompilerWarning::Deprecated, true, "deprecated"_str, "-Wdeprecated"_str);
    add_warning(schema,
                compiler::CompilerWarning::Deprecated,
                false,
                "no-deprecated"_str,
                "-Wno-deprecated"_str);
    add_warning(schema,
                compiler::CompilerWarning::Pedantic,
                true,
                "pedantic-warnings"_str,
                "-Wpedantic"_str);
    add_warning(schema,
                compiler::CompilerWarning::GnuStatementExpression,
                false,
                "gnu-statement-expression-warnings"_str,
                "-Wno-gnu-statement-expression"_str);
    add_warning(schema,
                compiler::CompilerWarning::DeprecatedDeclarations,
                false,
                "deprecated-declaration-warnings"_str,
                "-Wno-deprecated-declarations"_str);
    add_warning(schema,
                compiler::CompilerWarning::UnknownAttributes,
                true,
                "unknown-attribute-warnings"_str,
                "-Wunknown-attributes"_str);
    add_warning(schema,
                compiler::CompilerWarning::UnknownAttributes,
                false,
                "no-unknown-attribute-warnings"_str,
                "-Wno-unknown-attributes"_str);
    add(schema, Kind::Diagnostic, "warning"_str, "-W"_str, Form::Joined);
    auto pedantic = definition("pedantic"_str);
    spelling(pedantic, "-pedantic"_str);
    spelling(pedantic, "-pedantic-errors"_str);
    schema.add(Kind::Diagnostic, rstd::move(pedantic));
}

auto add_vendor_arguments(cpp::CppArgumentSchema& schema) -> void {
    using Kind = cpp::CppCompilerArgumentKind;
    using Form = cpp::CompilerArgumentValueForm;
    add(schema, Kind::VendorLanguage, "microsoft-language"_str, "-fms-"_str, Form::Joined);
    add(schema, Kind::VendorLanguage, "no-microsoft-language"_str, "-fno-ms-"_str, Form::Joined);

    auto native_preprocessor = [&](ref<str> name, ref<str> value) {
        add(schema, Kind::VendorPreprocessorUnsupported, name, value, Form::SeparateOrEquals);
    };
    native_preprocessor("forced-include"_str, "-include"_str);
    native_preprocessor("forced-macros"_str, "-imacros"_str);
    native_preprocessor("precompiled-header"_str, "-include-pch"_str);
    native_preprocessor("module-map"_str, "-fmodule-map-file"_str);
    native_preprocessor("module-file"_str, "-fmodule-file"_str);
    native_preprocessor("module-cache"_str, "-fmodules-cache-path"_str);
}

} // namespace lito

export namespace lito
{

using NormalizedClangLinkArguments = lito::link::NormalizedArguments;

auto normalize_clang_link_arguments(lito::link::ArgumentSequence input,
                                    lito::artifact::Format format = lito::artifact::Format::Elf)
    -> lito::link::ArgumentResult<NormalizedClangLinkArguments> {
    return lito::link::normalize_arguments(
        rstd::move(input), format, lito::link::LibraryPolicy::ExternalRequirements);
}

auto make_clang_cpp_argument_parser() -> cpp::CppOptionResult<cpp::CppArgumentParser> {
    auto schema = cpp::CppArgumentSchema::make();
    add_forwarding_and_actions(schema);
    add_preprocessor_arguments(schema);
    add_profile_arguments(schema);
    add_debug_arguments(schema);
    add_position_independent_options(schema);
    add_path_mapping_options(schema);
    add_common_codegen_options(schema);
    add_language_and_abi_arguments(schema);
    add_target_arguments(schema);
    add_instrumentation_arguments(schema);
    add_diagnostic_arguments(schema);
    add_vendor_arguments(schema);
    return rstd::move(schema).build();
}

} // namespace lito
