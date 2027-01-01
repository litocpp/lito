# External dependencies

Use package dependencies for software built as Lito packages. External dependencies adapt
installed SDK metadata or a CMake project into typed compile and link requirements.

## pkg-config

A pkg-config dependency names the module queried by `pkg-config`:

```toml
[external-dependencies.pkg-config.openssl]
module = "openssl"
version = ">= 3.0"
```

`static = true` requests static metadata. Configure the provider under `tools.pkg-config` in
[project config](../reference/config/keys.md), including its executable, search paths, library
paths, and sysroot. Do not insert shell variables into the manifest. The scalar
`tools.pkg-config = "pkg-config"` form changes only the provider executable.

Pkg-config dependencies default to compile plus link usage. `usage = "compile"` selects cflags
only, `usage = "link"` selects libraries only, and `usage = ["compile", "link"]` spells the default
explicitly. `pub = true` propagates the selected facets through a library. The same scalar/array
syntax applies to CMake selected targets.

For pkg-config compile usage, Lito takes header search paths, macro definitions and
undefinitions, and the POSIX threading requirement from `Cflags`. Keep target, ABI and profile
settings in the project's own configuration. Lito warns about unsupported flags and leaves
them out of the compiler invocation.

Use [source-options](../reference/lito-toml/targets-and-sources.md#source-options) to request
additional file-local options on the translation unit that includes the library's headers.

```toml
[external-dependencies.pkg-config.audio]
module = "libpipewire-0.3"

[source-options]
"src/audio/ffi.cppm" = [{ pkg-config = "audio" }]
```

For example, if the provider supplies `-fno-strict-aliasing` and `-fno-strict-overflow`, the
first option applies to the selected file. The second affects language semantics. It applies
to a standalone C or C++ file. For a module unit or an importer, Lito skips it with a warning.
File-local options stay private even when the dependency uses `pub = true`.

## CMake packages

A CMake dependency names the package and the targets Lito consumes:

```toml
[external-dependencies.cmake.vulkan]
package = "Vulkan"
targets = [
  { name = "Vulkan::Vulkan", pub = true },
]
```

`vulkan` is the dependency alias local to the manifest. `package = "Vulkan"` is the CMake package
identity: generic integration passes it to `find_package(Vulkan REQUIRED)`, adapters receive it as
`LITO_CMAKE_DEPENDENCY_PACKAGE`, and `tools.cmake.overrides` matches it globally. An override key
therefore uses `Vulkan`, not the local `vulkan` alias.

The provider may use an installed package or build a declared external source. `source` names a
package-owned `[external-sources.NAME]`. `cache` applies only while building a path or Git source.
`adapter` and `config-directory` are alternative ways to locate/shape package configuration and
cannot be combined.

Configure the CMake provider under `tools.cmake` in
[project config](../reference/config/keys.md). The scalar `tools.cmake = "/path/to/cmake"` form
changes only the provider executable and preserves generator, search path, sysroot, and override
fields supplied by other configuration sources.

Lito keeps provider metadata as raw compile options until the consuming package language is known,
then parses it in the C or C++ option domain selected by that package. Ambient `CFLAGS`, `CXXFLAGS`,
and `LDFLAGS` are removed from CMake subprocess environments; even an invocation using
`--use-env-flags` does not leak those values into the external CMake project.

Workspace declarations keep the package identity and omit target consumption. A member referencing
the workspace declaration supplies its selected targets, usage, and publicity:

```toml
[workspace.external-dependencies.cmake.vulkan]
package = "Vulkan"

[external-dependencies.cmake.vulkan]
workspace = true
targets = [
  { name = "Vulkan::Vulkan", usage = "compile" },
]
```

Registry source packaging with `lito pack` or `lito publish` preserves CMake dependency
declarations without running CMake.
Registry/Action checks decide whether those dependencies can be used in the check environment.
External source declarations and Cargo dependencies remain disallowed in Registry archives.

A CMake package or adapter can also publish runtime files as a named asset set while Lito queries
the dependency:

```cmake
if(COMMAND lito_export_asset_set)
  lito_export_asset_set(
    NAME runtime
    ROOT "${PACKAGE_PREFIX_DIR}/lib"
    FILES libexample.so data/registry.bin
  )
endif()
```

`FILES` are logical relative paths below `ROOT`. Lito validates their ownership and records the
set under the CMake dependency alias. A package `install.lua` can materialize that set and use its
destination to derive an install-only Linux `RUNPATH`; exporting it does not copy files by itself.

## Cargo static libraries

A Cargo dependency builds one library package as a Rust `staticlib` and links its C ABI into the
consuming C or C++ target:

```toml
# Cargo.toml
[lib]
crate-type = ["staticlib"]
```

```toml
# lito.toml
[external-sources.rust-math]
path = "../rust-math"

[external-dependencies.cargo.rust-math]
source = "rust-math"
package = "rust-math-ffi"
features = ["simd"]
default-features = false
```

`manifest-path` is relative to the external source and defaults to `Cargo.toml`. `profile` selects
the Cargo profile that supplies Cargo-only policy; it defaults to `dev` for Lito debug and plain
profiles and to `release` for Lito release profiles. Lito selects a generated Cargo profile that
inherits that base and projects the consuming package's effective optimization, debug info, LTO,
assertion, and runtime strip settings. Thus a plain profile can receive values from Lito's parsed
global build options without declaring a Cargo profile or passing native flags through
`RUSTFLAGS`. Cargo dependencies require an existing workspace `Cargo.lock`, and Lito invokes Cargo
with `--locked` and a Lito-owned target directory.

Cargo defaults to `usage = "link"`; `pub = true` may propagate that link interface. Runtime usage
is exclusive, remains private, and may also be written as `usage = ["runtime"]`.

The Cargo package owns its foreign ABI. Export stable `extern "C"` symbols, use C-compatible data
representations, keep allocation and deallocation under one owner, and do not let Rust panic or C++
exceptions cross an ordinary C ABI boundary. Lito does not generate headers or validate Rust ABI;
declare headers through normal package usage, including an external-source include directory when
appropriate.

Lito obtains the exact archive and ordered native library closure from Cargo and rustc's public JSON
and `native-static-libs` output. One final native link may contain only one distinct Rust static
runtime closure. If several Rust crates are needed, aggregate them behind one Cargo façade crate
that produces the single `staticlib`.

A Cargo package can instead publish its binary targets as runtime assets without entering the C++
link closure:

```toml
[external-dependencies.cargo.daemon]
source = "rust-application"
package = "rust-application"
usage = "runtime"
```

Lito obtains the bin list and executable paths from Cargo metadata and build JSON. Every emitted
binary is exposed as an external asset set named after the Cargo target. The package install recipe
selects the required executables, for example `dependency = "daemon", set = "rust-application"`.

Cargo source and build scripts are trusted build inputs. Lito fixes the package, features, profile,
native target, lock policy, and output location, but it does not sandbox `build.rs`, proc macros, or
Cargo registry access. Native Linux, macOS, and Windows MSVC builds are supported; cross targets,
Android, Windows GNU, `rlib`, `dylib`, and `cdylib` are rejected in this contract.

## External source roots

An external source has exactly one recipe:

- `path`;
- `git` with at most one selector;
- `archive` plus `sha256`;
- architecture-specific `archives` with a digest for each canonical architecture.

The same prepared source can back a CMake dependency, Cargo dependency, source group, or include
directory. The package owner resolves it once and passes typed roots to each consumer.

Archive acquisition checks an existing materialization, read-only source bundles, and the global file
cache before resolving download or extraction tools. Fresh downloads use `tools.curl`; extraction
tries `tools.bsdtar`, `tools.tar`, then the public `cmake -E tar` interface. An archive used only as
a source group does not require a CMake package query.

## System libraries and threads

Use `usage.system-libraries` for logical OS/SDK names such as `dl` or `user32`. Do not place `-l`,
paths, or linker options in that list. Use `usage.threads = true` for the platform threading model;
do not spell it as raw `-pthread` in compile or link options.

See [external input fields](../reference/lito-toml/build-tools-and-external-inputs.md) and
[usage fields](../reference/lito-toml/usage-and-linking.md). Installation is covered by
[Install and resources](../reference/lito-toml/install-and-resources.md).
