export module lito.cpp:compiler.driver;

import rstd;
import :compiler.argument;

using namespace rstd::prelude;
using namespace rstd::literals;

export namespace lito::compiler::driver
{

struct ManagedArgument {
    ref<str>                       value;
    cpp::CompilerArgumentValueForm form { cpp::CompilerArgumentValueForm::None };
};

inline constexpr auto SYNTAX_ONLY            = "-fsyntax-only"_str;
inline constexpr auto COMPILE                = "-c"_str;
inline constexpr auto PREPROCESS             = "-E"_str;
inline constexpr auto PRECOMPILE_REDUCED_BMI = "--precompile-reduced-bmi"_str;
inline constexpr auto LANGUAGE               = "-x"_str;
inline constexpr auto OUTPUT                 = "-o"_str;
inline constexpr auto DEPENDENCIES           = "-MD"_str;
inline constexpr auto DEPENDENCY_TARGET      = "-MT"_str;
inline constexpr auto DEPENDENCY_FILE        = "-MF"_str;
inline constexpr auto OBJECT_FILE_NAME       = "-object-file-name"_str;

template<typename Visit>
auto visit_managed_arguments(Visit visit) -> void {
    using Form                         = cpp::CompilerArgumentValueForm;
    constexpr ManagedArgument action[] = {
        { COMPILE },
        { PREPROCESS },
        { "-S"_str },
        { SYNTAX_ONLY },
        { "-shared"_str },
        { "--precompile"_str },
        { PRECOMPILE_REDUCED_BMI },
        { LANGUAGE, Form::SeparateOrJoined },
        { "-fmodule-output"_str, Form::OptionalEquals },
        { OUTPUT, Form::SeparateOrJoined },
        { "--output"_str, Form::SeparateOrEquals },
    };
    constexpr ManagedArgument dependencies[] = {
        { "-M"_str },
        { "-MM"_str },
        { DEPENDENCIES },
        { "-MMD"_str },
        { DEPENDENCY_FILE, Form::SeparateOrJoined },
        { DEPENDENCY_TARGET, Form::SeparateOrJoined },
        { "-MQ"_str, Form::SeparateOrJoined },
        { "-MJ"_str, Form::SeparateOrJoined },
    };
    constexpr ManagedArgument linker[] = {
        { "-fuse-ld"_str, Form::Equals },
        { "--ld-path"_str, Form::Equals },
    };
    constexpr ManagedArgument split[] = { { "-gsplit-dwarf"_str, Form::OptionalEquals } };
    visit("driver-action"_str, action, "Lito owns the build action, language and output paths"_str);
    visit("dependency-output"_str,
          dependencies,
          "Lito manages dependency and compilation database outputs"_str);
    visit("linker-selection"_str, linker, "Lito selects the linker through the toolchain"_str);
    visit("split-dwarf"_str, split, "split DWARF outputs (.dwo) are not tracked by Lito"_str);
}

auto is_managed_argument(ref<str> token) -> bool {
    if (cpp::attached_argument_value(
            token, OBJECT_FILE_NAME, cpp::CompilerArgumentValueForm::Equals)
            .is_some())
        return false;
    bool managed = false;
    visit_managed_arguments([&](ref<str>, const auto& spellings, ref<str>) {
        for (auto [value, form] : spellings) {
            if (token == value || cpp::attached_argument_value(token, value, form).is_some()) {
                managed = true;
                return;
            }
        }
    });
    return managed;
}

} // namespace lito::compiler::driver
