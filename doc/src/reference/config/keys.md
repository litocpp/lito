# Configuration keys

## Global Registry configuration

The global `config.toml` accepts `default` and `registries`. `default` names the Registry used when
a command does not pass `--registry`. Each `registries.<name>` table accepts `identity`, `index`,
`download`, `api`, `mirror`, `token`, and `prefix-map-name`. Lito selects the built-in `litocpp`
entry by default. To publish to it, supply your token.

```toml
[registries.litocpp]
token = "..."
```

`prefix-map-name` sets the first directory in source file macros for packages from this
Registry. It defaults to the Registry configuration name and accepts 1 to 64 lowercase ASCII
letters, digits, hyphens or underscores. For example, the following global configuration changes
`/litocpp/rstd-basic/src/lib.cppm` to `/team/rstd-basic/src/lib.cppm`.

```toml
[registries.litocpp]
prefix-map-name = "team"
```

This affects compilation of the package and targets that can include its headers. The Registry
identity, lock file and download URLs stay the same.

`mirror` may override only the immutable index and blob endpoints. Publish requests continue to use
`api`. The `identity` remains the package provenance written to `lito.lock`; changing a mirror does
not change that identity. Cached Index validators belong to the rendered endpoint, so the first
refresh after changing a mirror is unconditional.

## Global data root

Lito keeps reusable Git sources, downloaded archives, and automatically built tools under one
global data root. An absolute `XDG_DATA_HOME` selects `$XDG_DATA_HOME/lito` on every platform.
Without that override, the root is `$HOME/.local/share/lito` on Unix and `%LOCALAPPDATA%\lito` on
Windows.

## `[environment]`

`append-path` is an array of existing directories. Lito canonicalizes them relative to the project
root and appends them to the process search path used for tools and build-script actions.

```toml
[environment]
append-path = ["tools/bin"]
```

Lito passes the caller's `SOURCE_DATE_EPOCH` to tools and defaults it to `0` when unset.
Scanning, compilation, and linking use the same value. This fixes the time used by Clang's
`__DATE__`, `__TIME__`, and `__TIMESTAMP__` macros. To supply a release timestamp in Unix
seconds, set the variable in the shell. No `--use-env-flags` option is needed.

```sh
SOURCE_DATE_EPOCH=1735689600 lito build --profile release
```

Changing this value changes the Clang build identity. Programs launched by `lito run`,
`lito test`, and `lito bench` inherit the caller's variable without the tool default.

## `[toolchain]`

Compiler and archiver fields accept a searchable name or an absolute path:

- `cc`, default `clang`;
- `cxx`, default `clang++`;
- `ar`, default `llvm-ar`.

For Android builds, the selected NDK supplies the default tools unless the project pins LLVM.
Explicit compiler fields override those defaults independently. The NDK still owns the ABI,
minimum API, sysroot, and target runtime libraries. Compiler builtin headers come from the
selected driver; the NDK's compiler runtime resource directory is used only for linking.
CMake dependencies receive the same compiler and target selections.

`os` and `arch` select the compile target and must be configured together. `arch` uses the
canonical names returned by LLVM's target triple API, such as `x86_64`, `i386`, and `aarch64`;
aliases such as `amd64`, `x64`, and `arm64` are rejected. If both fields are omitted, Lito obtains
the default target from the C++ compiler. Lito always queries the compiler's registered targets and
rejects a selected architecture without a corresponding backend.

The linker frontend depends on the final target. Lito selects `lld-link`, `ld64.lld`,
`wasm-ld` or `ld.lld`. A selected LLVM toolchain supplies the frontend from its own
tool directory. Explicit `ld = "lld"` searches PATH and then the compiler directories.
An absolute `ld` selects that exact LLD executable. Lito verifies the linker with `--version`.

`stdlib` accepts `"auto"`, `"libc++"`, `"libstdc++"`, or `"msvc"` and defaults to `"auto"`.
Automatic selection uses the resolved toolchain operating system before the compile target is
materialized:

- Android and macOS select libc++;
- Linux selects libstdc++;
- Windows selects MSVC STL.

The build setup reports the resolved library. `auto` is only a configuration selection; compiler,
BMI, link, and cache identities use the resolved concrete library.

```toml
[toolchain]
cxx = "clang++"
os = "linux"
arch = "x86_64"
stdlib = "auto"
```

## `[toolchain.llvm]`

Select the host LLVM installation separately from the build target. This example pins
the [installed toolchain](../cli/toolchain.md) for native tools and target compilation.

```toml
[toolchain.llvm]
version = "22.1.8"
```

Set exactly one of `version` and `path`. A version selects an installed release and holds
a shared lock during the command. A path selects an absolute installation root containing
Lito's `sdk.json`. Keep that directory available for the entire command.

Explicit `cc`, `cxx`, `ar`, `ld`, `tools.strip` and `tools.clang-format` settings take priority
over the corresponding LLVM tools. Without a project pin Lito uses the active LLVM
installation, falling back to PATH when none is active. For Android, the NDK's bundled
target tools take priority over a globally active LLVM.

## `[toolchain.sdk]`

A target SDK supplies the platform headers, libraries and runtime. Choose `windows` or
`android-ndk` with exactly one of `version` and `path`. This selection can coexist with
`[toolchain.llvm]`. Host tools and compiler plugins use the native target.

For Android provide the ABI and API level in `[build.target]`. A directory selection
points to the NDK root. An active NDK can supply the SDK when the table is omitted.

```toml
[build.target]
kind = "android"
abi = "arm64-v8a"
min-api = 26

[toolchain.sdk]
kind = "android-ndk"
version = "30.0.16248370"
```

Select the [managed Windows SDK](../cli/sdk.md#windows-targets-on-linux) for Linux cross builds
with the following configuration in `.lito/config.toml`.

```toml
[toolchain.sdk]
kind = "windows"
version = "10.0.26100.7705"
```

The SDK selects `x86_64-pc-windows-msvc` when the target is omitted. Explicit target fields
must be compatible.
Use `path` in place of `version` to select an absolute path to a Lito-installed distribution
containing its `sdk.json` descriptor. Keep that directory available for the entire build.

## `[toolchain.wasm]`

`entry = "none" | "main"` selects the WebAssembly entry policy. `export-memory` controls the
linear-memory export. `processor` optionally names a package that is an active `usage = "tool"`
dependency of the target build and exposes exactly one host-tool executable.

For `wasm32-unknown-unknown`, the C++ profile setting `exceptions = true` selects native
WebAssembly exception handling with `try_table`. The engine must support these instructions,
and the package must supply the C++ exception ABI. Use `exceptions = false` to compile without
C++ exceptions. When targeting LLVM 22 with a runtime that defines `__cpp_exception` in inline
assembly, set `lto = false`. Otherwise wasm-ld can classify the tag as a function in bitcode.
See [LLVM issue 195311](https://github.com/llvm/llvm-project/issues/195311).

The processor runs after linking through artifact processor protocol 1. Its returned file set
becomes the final artifact, including companion files such as JavaScript modules and TypeScript
declarations. Processing participates in build caching and the public outputs report. Setting
`processor` never changes an ordinary dependency's execution domain or grants tool access.

## `[tools]`

Simple host tool fields accept a searchable name or an absolute path:

- `cargo`, default `cargo`;
- `tar`, default `tar`;
- `bsdtar`, default `bsdtar`;
- `clang-format`, default `clang-format`;
- `curl`, default `curl`;
- `git`, default `git`;
- `strip`, default `llvm-strip`.

```toml
[tools]
cargo = "/opt/rust/bin/cargo"
clang-format = "clang-format"
git = "/opt/git/bin/git"
```

Tools with provider configuration use nested tables. Their `executable` field also accepts a
searchable name or an absolute path:

```toml
[tools.cmake]
executable = "/opt/cmake/bin/cmake"
generator = "Ninja"
search-path = ["../install/lib/cmake"]

[tools.pkg-config]
executable = "pkg-config"
search-path = []
library-path = []
sysroot = "target/sysroot"
```

When only the executable is configured, CMake and pkg-config also accept a scalar shorthand:

```toml
[tools]
cmake = "/opt/cmake/bin/cmake"
pkg-config = "pkg-config"
```

Each shorthand is exactly an alias for the corresponding `executable` field. Lito normalizes it to
the provider table before merging shared, local, and invocation configuration, so it never removes
generator, search path, sysroot, or override fields supplied elsewhere. Repeated `-c` assignments
also merge provider fields from left to right.

The tools namespace declares executable requests and provider settings; it does not make every tool
a prerequisite. Lito resolves a role only when the selected command, package, external input,
profile, or install entry produces an action that needs it. A configured executable may therefore
be absent when the current invocation does not use its capability.

`tools.cargo` is a scalar executable request. Lito resolves it only when a selected package has an
active Cargo external dependency, then obtains the provider identity and host target from
`cargo --version --verbose`. Cargo project configuration and registry credentials remain owned by
Cargo; Lito has no Cargo argument or environment escape table.

Archive extraction selects the first available provider. An explicitly configured `bsdtar` or
`tar` is considered first, followed by the other archive tool and `cmake -E tar`. A valid
materialization needs none of them, and a source-bundle or verified file-cache hit does not require
`curl`.

### `[tools.pkg-config]`

- `executable` defaults to `pkg-config`;
- `search-path` is an array of existing directories used to find package metadata;
- `library-path` is an array of existing directories used for target library metadata;
- `sysroot` is an existing path, canonicalized relative to the project root.

Setting `executable`, `library-path`, or `sysroot` marks pkg-config as explicitly target-configured.
Setting only `search-path` does not. In a cross build, isolated host tools use the host's
`pkg-config` from the effective PATH and do not inherit the target provider's executable,
search paths, library paths or sysroot. Native builds share the configured provider.

### `[tools.cmake]`

- `executable` defaults to `cmake`;
- `generator` is a non-empty string and defaults to `Ninja`;
- `search-path` is an array of existing directories;
- `overrides` is a table of local installed-package substitutions.

An override currently supports only `source = "installed"`:

```toml
[tools.cmake.overrides.Vulkan]
source = "installed"
```

`Vulkan` must equal the `package = "Vulkan"` value of the affected
`[external-dependencies.cmake.NAME]` declarations. It is not the manifest-local `NAME` alias. The
override applies to every selected dependency with that CMake package identity.

`tools.cmake.overrides` is forbidden in `lito-config.toml`; use `.lito/config.toml` or `-c`.

## `[packages.NAME]`

`features` is an array of ordinary package-local feature names. Entries may omit the field or use
an empty array to request nothing. Names must follow the manifest's feature-name rules; command-line
`package/feature` selectors and comma/space-separated lists are not accepted inside array items.

```toml
[packages.luato]
features = ["vendored"]

[packages.sqlito]
features = ["vendored"]
```

Requests apply to active packages, including transitive dependencies and host tools, before their
dependency and external-provider conditions are evaluated. They do not select roots, acquire an
otherwise absent package, or activate an incoming dependency edge. Entries for absent or inactive
packages are ignored; an active package missing a requested feature produces an error identifying
`config.packages.NAME.features`.

Configured requests are unified with manifest and command-line requests. They cannot disable features
requested elsewhere or override default features. Across config files and `-c`, the later array for
the same package replaces the earlier array, while different packages merge independently.
`-c 'packages.luato.features=[]'` clears only that package's configured requests.

## `[build]`

Global build options are split by language and link domain:

```toml
[build]
options = ["-Wall", "-DPROJECT_CPP=1"]
linker-options = ["-Wl,--as-needed"]

[build.c]
options = ["-Wstrict-prototypes", "-DPROJECT_C=1"]
```

- `build.options` is an array of non-empty C++ compiler option strings;
- `build.c.options` is an array of non-empty C compiler option strings;
- `build.linker-options` is an array of non-empty options for link actions.

The C and C++ streams are independent: a C option does not enter C++ compilation and a C++ option
does not enter C compilation. Link options do not change compile identities. Lito parses known
options into its typed policy, includes relevant values in scan/compile/link identities, and reports
the originating config key when an option conflicts with the selected target, profile, standard
library, or another Lito-owned setting.

Use `-falign-loops=N` to request loop alignment in bytes for C or C++ sources. For example,
`-falign-loops=32` requests 32-byte alignment. Supply the value after `=`. Clang validates
the numeric value. Changing it affects the object cache key but leaves dependency scanning
and C++ module compatibility unchanged.

Use `-fveclib=NAME` to select a vector math library for Clang. For example, on x86-64 Linux
with glibc and libmvec available, the following enables libmvec for C++ sources.

```toml
[build]
options = ["-fveclib=libmvec"]
```

Use `build.c.options` for C. Lito leaves the choice to Clang by default. Valid names are
`Accelerate`, `AMDLIBM`, `ArmPL`, `Darwin_libsystem_m`, `libmvec`, `MASSV`, `none`, `SLEEF`,
and `SVML`. Names are case-sensitive. Use `none` to disable a previous selection. Clang
determines which functions it can vectorize for the target. The target must provide the
library and any required link inputs.

Changing the selection affects compilation and the object cache key. It leaves dependency
scanning and C++ module compatibility unchanged. For a package-specific choice, use
[`usage.options` or `when.usage.options`](../lito-toml/usage-and-linking.md#compiler-and-linker-options).

Ambient `CFLAGS`, `CXXFLAGS`, and `LDFLAGS` are ignored by default. The global `--use-env-flags`
option appends them to the C, C++, and link streams respectively for build-oriented commands. Their
contents use command-fragment tokenization. Errors for malformed quoting or non-UTF-8 values name
the variable.

```sh
CFLAGS='-ffunction-sections -fdata-sections' \
CXXFLAGS='-ffunction-sections -fdata-sections -iquote src' \
LDFLAGS='-Wl,--gc-sections,-z,relro' lito build --use-env-flags
```

The native scanner follows Clang's header search order, including quote-only directories
(`-iquote`), late system directories (`-idirafter`), and `-nostdinc++` for C++. For example,
`-nostdinc++` disables the default C++ header directories and leaves the runtime library selection
unchanged. Clang applies `-D` and `-U` forwarded by `-Wp,` or `-Xpreprocessor` after ordinary
definitions and undefinitions. Lito uses this order for scanning and compilation. Other
preprocessor forwarding and direct `-Xclang` arguments are unsupported.

Lito passes `-fmacro-prefix-map` by default for C and C++ package sources and headers.
File macros such as `__FILE__` and `__BASE_FILE__` use `/<prefix>/<package>/<relative-path>`.
The path stays stable across package upgrades. Debug information keeps local paths, so GDB
can open the original sources.

| Source | Example macro value |
| --- | --- |
| Built-in Registry | `/litocpp/rstd-basic/src/lib.cppm` |
| Registry with `prefix-map-name = "team"` | `/team/util/include/util.h` |
| Local package, path override or other non-Registry source | `/local/fern/src/main.cpp` |

The compiler receives a map for the current package and each dependency visible during
compilation. A dependency header therefore keeps its own package prefix. Lito omits automatic
package maps when compiling `std` and `std.compat` so packages with compatible options can
share the standard library modules. Clang uses the target's path separators. Lito skips
automatic mapping for a package directory containing `=`, which Clang treats as the separator
between the old and new prefixes.

To customize paths, use `build.options` for C++ and `build.c.options` for C, or pass flags
through the corresponding environment variables with `--use-env-flags`. An explicit macro or
file map covering the package directory replaces its default. A debug map leaves it in place.

Code that opens `__FILE__` or uses `#include __FILE__` may require a physical path.
To keep one package's on-disk name, map its directory to itself, for example
`-fmacro-prefix-map=/home/me/fern/=/home/me/fern/`.

| Option | Effect |
| --- | --- |
| `-fmacro-prefix-map=OLD=NEW` | Changes file macros such as `__FILE__` while keeping local debug paths. |
| `-fdebug-prefix-map=OLD=NEW` | Changes debug paths while keeping file macros unchanged. |
| `-ffile-prefix-map=OLD=NEW` | Applies to both, and to Clang coverage paths. |

For example, run this from the project root to record `src/main.cpp` as
`/sources/fern/src/main.cpp` in both `__FILE__` and debug information.

```sh
map="-ffile-prefix-map=$(pwd -P)=/sources/fern"
CFLAGS="\"$map\"" CXXFLAGS="\"$map\"" lito build --profile debug --use-env-flags
```

To view the corresponding checkout in
[GDB](https://sourceware.org/gdb/current/onlinedocs/gdb.html/Source-Path.html), substitute the
recorded directory with the local one.

```gdb
set substitute-path /sources/fern /home/me/fern
list main
```

Lito preserves the order of the maps. Clang matches textual prefixes, so `/work/app` can
also match `/work/app2`. Use a trailing slash on both sides to match only files below a
directory. The native scanner applies macro and file maps when expanding file macros, including
those used in `#include`. Header search directories and dependency records retain their physical
paths. Changing only a debug map can reuse the scan. Automatic maps preserve shared cache
eligibility. Explicit maps currently disable cross-project artifact sharing for the affected units.

Put `-Wl,` and `-Xlinker` in the link stream. When they appear in a compiler stream, Lito warns
once per input and keeps them on the compile command. Ordered linker groups and repeated libraries
retain their positions. On ELF, `-rpath` contributes to the runtime search path and `-rpath-link`
affects only link-time lookup.

The selected [profile](../lito-toml/profiles-features-and-conditions.md#profilename) still controls
optimization, debug information, LTO, and `NDEBUG`. For example, `-gdwarf-5` enables debug information
and conflicts with a profile that fixes it to `-g0`. Use `--profile plain` to delegate these settings.
Lito rejects overrides of managed actions, output paths, dependency files and linker selection.
Split DWARF (`-gsplit-dwarf`) requires additional output tracking and is currently unsupported.

`build.safety` overrides the C++ safety setting from the selected [root profile](../lito-toml/profiles-features-and-conditions.md#profilename).
When both settings are omitted, safety checks are off. Enable them in `lito-config.toml` or
`.lito/config.toml`:

```toml
[build]
safety = true
```

Use `lito build -c build.safety=true` to enable checks for one invocation or
`lito build -c build.safety=false` to override a project setting. Lito checks the C++ targets it
compiles, including dependencies. Compiler extensions and targets built only for them are exempt.
The selected Clang compiler needs a matching SDK to load the checker.

## `[profile.NAME]`

`runpath` overrides the named built-in or manifest profile's ordered ELF runtime search path for
installed artifacts. For example, set a machine-specific runtime directory in `.lito/config.toml`.

```toml
[profile.release]
runpath = ["/opt/runtime/lib", "$ORIGIN/../lib"]
```

The override participates in profile inheritance. Each entry is an absolute path, `$ORIGIN`, or a
path starting with `$ORIGIN/`. An empty array explicitly clears the installed artifact's runtime
search path. See [Profiles, features, and conditions](../lito-toml/profiles-features-and-conditions.md#profilename).

## `[lock]`

`path` is a non-empty file path and defaults to `lito.lock` in the project root. A relative path is
based at the project root. Its parent must exist; if the target exists, it must be a file.

```toml
[lock]
path = ".lito/lito.lock"
```

## `[install]`

`root` is a non-empty directory path used as the default Lito-managed install root. A relative value
is based at the project root. Managed-root precedence is `--root`, `LITO_INSTALL_ROOT`, this config
value, `LITO_HOME`, then `$HOME/.lito`.

## `[doc]`

`litodoc-path` is an existing directory containing a local Litodoc project. Lito canonicalizes it
when loading config.

## `[patch.SOURCE]`

Like Cargo, the outer key selects the original Registry or source and each inner key selects one
package from that source. Every package entry requires `path`, an existing local directory. The
path may name either the package root or a workspace containing that package; Lito selects the
package by its manifest name.

The built-in and default Registry is named `litocpp`:

```toml
[patch.litocpp]
rstd-std = { path = "../rstd" }
licrypto = { path = "../licrypto" }
```

A Registry patch matches the canonical identity behind the configured Registry name, so it also
applies to dependencies that omit `registry` and use that Registry as the default. Only the named
package is replaced; other packages from the same Registry continue through Registry resolution.
The local package must satisfy the dependency's declared version requirement.

A Git source URL uses the same package-specific form and matches the declared URL exactly:

```toml
[patch."https://github.com/litocpp/rstd.git"]
rstd-std = { path = "../rstd" }
```

Lito also retains its source-wide Git replacement form for external sources and repositories whose
packages should all come from one local workspace:

```toml
[patch."https://github.com/litocpp/rstd.git"]
path = "../rstd"
```

Once matched, the directory is resolved as an independent Path source before Git pin, cache, tool,
or network resolution. It needs a valid package manifest but does not need a Git repository or
`HEAD`. The lock omits both the original source and the local path, following the ordinary
Path-source rule. Keep this machine-local config active while using that lock; enabling or removing
the patch changes the resolved source and therefore requires a normal lock update rather than
`--locked`.
