# `sdk`

Lito stores managed SDKs under its global data directory. Select a distribution with
`lito sdk llvm`, `lito sdk android-ndk` or `lito sdk windows`. The installed Lito executable
specifies the available versions and their source digests.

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

## `lito sdk llvm list`

```text
lito sdk llvm list
```

List LLVM releases supported by the current host and merge them with locally installed SDK
descriptors. Status is one of `available`, `installed`, `installed, unavailable`, or `invalid`.
This command does not require a project, network access, or host tools.

## `lito sdk llvm install VERSION`

```text
lito sdk llvm install 22.1.8
```

`VERSION` is required and must be an exact `major.minor.patch` release for the current host.
Lito downloads the archive through the verified global file cache, checks its
size and SHA-256 digest, extracts and certifies the LLVM tools, and atomically publishes it at:

```text
<LitoDataRoot>/llvm/<version>
```

Each installed version contains a deterministic `sdk.json` descriptor. A matching installation is
re-certified and reused without requiring the download cache. An existing directory with a missing,
invalid, or mismatched descriptor is reported as a conflict and is not overwritten.

The command does not change `PATH`, project configuration, or the active toolchain. Host-tool
providers such as curl and an archive extractor can be selected through `[tools]` configuration or
`-c tools.<name>=...`. `--no-config` ignores `.lito/config.toml`; `--use-env-flags` is not valid for
SDK commands.
