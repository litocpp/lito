export module lito.toolchain.windows;

import rstd;
import lito.core;
import lito.system;
import lito.cpp;
import lito.toolchain.common;

using namespace rstd::prelude;
using namespace rstd::literals;

export namespace lito
{

struct WindowsSdk {
    PathBuf root;
    String  version;
    String  identity;
    bool    webview2 {};

    auto file(ref<str> relative) const -> PathBuf {
        return root.join(PathBuf::from(relative).as_path());
    }

    auto configure(config::ToolchainSpec& tools) const -> ToolchainResult<empty> {
        if (tools.target.is_Config()) {
            auto& target = tools.target.as_Config();
            if (target.os != "windows"_str || target.architecture != system::Architecture::X86_64 ||
                (target.environment.is_some() && *target.environment != "msvc"_str)) {
                return Err(ToolchainError::Message(
                    "Windows SDK requires a Windows x86_64 MSVC target"_Str));
            }
            if (target.environment.is_none()) target.environment = Some("msvc"_Str);
        } else {
            tools.target = config::ToolchainTargetSelection::Config(
                "windows"_Str, system::Architecture::X86_64, Some("pc"_Str), Some("msvc"_Str));
        }
        tools.runtime_resource_directory = Some(file("runtime"_str));
        return Ok(empty {});
    }

    void identify(system::BuildPlatform& platform) const {
        platform.sdk_kind     = Some("windows"_Str);
        platform.sdk_version  = Some(version.clone());
        platform.sdk_identity = Some(identity.clone());
    }

    void apply(cpp::ProfileSpec& profile) const {
        auto include_path = [&](ref<str> directory) {
            auto include = compiler::IncludeDirectory {
                .path = file(directory),
                // Clang supplies stddef.h and other builtin headers before the UCRT.
                .kind = compiler::IncludeDirectoryKind::After,
            };
            profile.c.include_directories.push(include.clone());
            profile.cpp.preprocessor.include_directories.push(rstd::move(include));
        };
        auto library_path = [&](ref<str> directory) {
            profile.linker_options.push("-Xlinker"_Str);
            profile.linker_options.push(rstd::format("/libpath:{}", file(directory).as_path()));
        };
        include_path("crt/include"_str);
        include_path("sdk/include/ucrt"_str);
        include_path("sdk/include/shared"_str);
        include_path("sdk/include/um"_str);
        include_path("sdk/include/winrt"_str);
        library_path("crt/lib/x86_64"_str);
        library_path("sdk/lib/ucrt/x86_64"_str);
        library_path("sdk/lib/um/x86_64"_str);
        if (webview2) {
            include_path("webview2/include"_str);
            library_path("webview2/lib/x86_64"_str);
        }
    }
};

} // namespace lito
