# `sdk`

Use `lito sdk` to manage platform files for a build target. Use
[`lito toolchain llvm`](toolchain.md) to manage the compiler that runs on the host.
The two selections can be combined in the same project.

## Android targets

Review the Android SDK License before passing `--accept-license`.

```sh
lito sdk android-ndk list
lito sdk android-ndk install 30.0.16248370 --accept-license
lito sdk android-ndk activate 30.0.16248370
lito build -c 'build.target={kind="android",abi="arm64-v8a",min-api=26}'
```

Activation supplies a default NDK only for Android builds. A project can select a different
[NDK and target](../config/keys.md#toolchainsdk). The NDK supplies the default Android
compilers, sysroot, ABI and runtime. Host tools continue to use the host compiler.

```sh
lito sdk android-ndk deactivate
lito sdk android-ndk uninstall 30.0.16248370
```

## Windows targets on Linux

Use Linux Clang and LLD with their matching Linux development files for compiler plugins.
The Windows SDK supplies target headers, import libraries and compiler builtins. The initial
distribution targets x86-64 Windows with the MSVC ABI and dynamic CRT.

Review the [Microsoft license](https://go.microsoft.com/fwlink/?LinkId=2086102) before
passing `--accept-license`. The install command needs curl and either bsdtar or CMake.

```sh
lito sdk windows list
lito sdk windows install 10.0.26100.7705 --accept-license
lito build -c 'toolchain.sdk={kind="windows",version="10.0.26100.7705"}'
```

Install downloads the Microsoft Windows SDK C++ and x64 NuGet packages, the Visual Studio
2022 CRT headers and x64 libraries, and the Windows LLVM 22.1.8 archive for compiler builtins.
To skip the LLVM download, add `--builtins PATH` pointing to that archive's
`lib/clang/22/lib/windows/clang_rt.builtins-x86_64.lib`. Both paths check the same SHA-256
digest. Only the target runtime file from LLVM is installed.

The command publishes the SDK under `<LitoDataRoot>/windows/10.0.26100.7705`.
Use [toolchain.sdk](../config/keys.md#toolchainsdk) to select it explicitly. Installing it
leaves the default build target unchanged. Run the resulting executable on Windows.
Use `lito sdk windows uninstall 10.0.26100.7705` to remove the installation.

### WebView2 on Windows x64

The Linux cross SDK includes the native headers and static loader from
[Microsoft.Web.WebView2 1.0.4443.33](https://www.nuget.org/packages/Microsoft.Web.WebView2/1.0.4443.33).
The compiler and linker search the component directories when this SDK is selected.
Only applications using WebView2 need to link the loader. For example, a Windows target
using COM can declare the following libraries.

```toml
[[when]]
condition = 'target.os == "windows"'
[when.usage]
system-libraries = ["WebView2LoaderStatic", "version", "ole32", "uuid"]
```

For an existing installation, `lito sdk windows list` reports a missing WebView2 component.
Rerun `lito sdk windows install 10.0.26100.7705 --accept-license` after reviewing the license.
This adds the component under `webview2/` and reuses the Windows SDK, CRT and compiler
builtins. The component has its own `sdk.json` and participates in the build cache identity.
Older installations still work for projects that do not need WebView2.

The component keeps `LICENSE.txt` and `NOTICE.txt` alongside its include and library
directories. Ship the appropriate notices with applications using the static loader.
The target machine still needs the [WebView2 Runtime](https://learn.microsoft.com/en-us/microsoft-edge/webview2/concepts/distribution).
Native Windows builds use the developer's own WebView2 SDK installation.
