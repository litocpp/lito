export module lito.toolchain.common:invocation;

import rstd;
import lito.core;

using namespace rstd::prelude;
using namespace rstd::literals;

export namespace lito
{

struct CompileCommandResult {
    i32                  exit_code {};
    String               standard_output;
    String               standard_error;
    rstd::time::Duration elapsed;
};

struct CompileSharedCacheArgument : DefaultInClass<CompileSharedCacheArgument, Clone> {
    usize  index;
    String identity;

    auto clone() const -> CompileSharedCacheArgument {
        return { .index = index, .identity = identity.clone() };
    }
};

struct CompilePluginOutput : DefaultInClass<CompilePluginOutput, Clone> {
    String  plugin;
    String  name;
    String  version;
    String  role;
    PathBuf staged_path;
    PathBuf final_path;

    auto clone() const -> CompilePluginOutput {
        return {
            .plugin      = plugin.clone(),
            .name        = name.clone(),
            .version     = version.clone(),
            .role        = role.clone(),
            .staged_path = staged_path.clone(),
            .final_path  = final_path.clone(),
        };
    }

    auto retained_bytes() const noexcept -> usize {
        return plugin.capacity() + name.capacity() + version.capacity() + role.capacity() +
               staged_path.capacity() + final_path.capacity();
    }
};

struct CompileInvocation {
    Vec<String>                     arguments;
    Vec<String>                     identity_inputs;
    PathBuf                         working_directory;
    String                          identity_working_directory;
    Option<PathBuf>                 staged_object;
    Option<PathBuf>                 final_object;
    Option<PathBuf>                 staged_bmi;
    Option<PathBuf>                 final_bmi;
    Vec<CompilePluginOutput>        plugin_outputs;
    Vec<PathBuf>                    shared_cache_inputs;
    Vec<CompileSharedCacheArgument> relocatable_cache_arguments;
    bool                            supports_project_cache {};
    bool                            supports_shared_cache {};

    auto primary_output() const noexcept -> const PathBuf& {
        return staged_object.is_some() ? *staged_object : *staged_bmi;
    }

    auto primary_output() noexcept -> PathBuf& {
        return staged_object.is_some() ? *staged_object : *staged_bmi;
    }

    auto clone() const -> CompileInvocation {
        return CompileInvocation {
            .arguments                  = arguments.clone(),
            .identity_inputs            = identity_inputs.clone(),
            .working_directory          = working_directory.clone(),
            .identity_working_directory = identity_working_directory.clone(),
            .staged_object       = staged_object.is_some() ? Some(staged_object->clone()) : None(),
            .final_object        = final_object.is_some() ? Some(final_object->clone()) : None(),
            .staged_bmi          = staged_bmi.is_some() ? Some(staged_bmi->clone()) : None(),
            .final_bmi           = final_bmi.is_some() ? Some(final_bmi->clone()) : None(),
            .plugin_outputs      = as<Clone>(plugin_outputs).clone(),
            .shared_cache_inputs = as<Clone>(shared_cache_inputs).clone(),
            .relocatable_cache_arguments = as<Clone>(relocatable_cache_arguments).clone(),
            .supports_project_cache      = supports_project_cache,
            .supports_shared_cache       = supports_shared_cache,
        };
    }

private:
    auto command_identity(bool shared) const -> String {
        auto result = "lito-clang-compile-invocation-v1\n"_Str;
        result.push_str(rstd::format("{}:{}\n",
                                     identity_working_directory.size(),
                                     identity_working_directory.as_str())
                            .as_str());
        auto relocate_modules = shared && relocates_shared_cache_modules();
        auto normalize_object =
            shared && (relocate_modules || (final_bmi.is_none() && shared_cache_inputs.is_empty()));
        auto staged_path = staged_object.is_some() ? staged_object->as_path().to_str() : None();
        auto relocated   = usize {};
        for (usize index {}; index < arguments.len(); ++index) {
            auto argument = arguments[index].as_str();
            if (relocate_modules && relocated < relocatable_cache_arguments.len() &&
                relocatable_cache_arguments[relocated].index == index) {
                argument = relocatable_cache_arguments[relocated].identity.as_str();
                ++relocated;
            } else if (normalize_object && index != usize {} && staged_path.is_some() &&
                       arguments[index - usize(1)].as_str() == "-o"_str &&
                       argument == *staged_path) {
                argument = "<object-output>"_str;
            }
            result.push_str(rstd::format("{}:{}\n", argument.len(), argument).as_str());
        }
        for (const auto& input : identity_inputs) {
            result.push_str(
                rstd::format("identity:{}:{}\n", input.size(), input.as_str()).as_str());
        }
        for (const auto& output : plugin_outputs) {
            result.push_str(rstd::format("output:{}:{}:{}\n",
                                         output.role.as_str(),
                                         output.version.len(),
                                         output.version.as_str())
                                .as_str());
        }
        return result;
    }

public:
    auto identity() const -> String { return command_identity(false); }

    auto relocates_shared_cache_modules() const noexcept -> bool {
        auto module_arguments =
            shared_cache_inputs.len() + (staged_bmi.is_some() ? usize(1) : usize {});
        return module_arguments != usize {} &&
               relocatable_cache_arguments.len() == module_arguments;
    }

    auto shared_cache_identity() const -> String { return command_identity(true); }

    auto retained_bytes() const noexcept -> usize {
        auto result = arguments.capacity() * usize(sizeof(String)) +
                      identity_inputs.capacity() * usize(sizeof(String)) +
                      working_directory.capacity() + identity_working_directory.capacity();
        for (const auto& argument : arguments) result += argument.capacity();
        for (const auto& input : identity_inputs) result += input.capacity();
        if (staged_object.is_some()) result += staged_object->capacity();
        if (final_object.is_some()) result += final_object->capacity();
        if (staged_bmi.is_some()) result += staged_bmi->capacity();
        if (final_bmi.is_some()) result += final_bmi->capacity();
        result += plugin_outputs.capacity() * usize(sizeof(CompilePluginOutput));
        for (const auto& output : plugin_outputs) result += output.retained_bytes();
        for (const auto& path : shared_cache_inputs) result += path.capacity();
        result +=
            relocatable_cache_arguments.capacity() * usize(sizeof(CompileSharedCacheArgument));
        for (const auto& argument : relocatable_cache_arguments)
            result += argument.identity.capacity();
        return result;
    }
};

struct ResolvedCompilerPluginUsage {
    PathBuf     plugin;
    String      name;
    Vec<String> arguments;
    String      identity;
    bool        llvm_pass {};
};

struct FrontendPluginInvocation {
    Vec<String> arguments;
    PathBuf     working_directory;
    PathBuf     source;
    String      action;
};

} // namespace lito
