# Configuration precedence and locations

## Global user config

`$XDG_CONFIG_HOME/lito/config.toml`, or `$HOME/.config/lito/config.toml` when
`XDG_CONFIG_HOME` is unset on Unix, owns Registry selection, endpoint overrides, mirrors, publish
tokens, and the shared build cache. Windows uses `%LOCALAPPDATA%/lito/config.toml` when
`XDG_CONFIG_HOME` is unset. The file must not be accessible by group or other users on Unix.

The `litocpp` Registry and its endpoints are built in and selected by default. A user who only
publishes to it needs:

```toml
[registries.litocpp]
token = "..."
```

The global file is independent of project configuration. `--no-config` does not disable it.

The shared build cache is disabled by default. Enable it in the global file.

```toml
[build-cache]
global = true
compression = "zstd"
max-size = "50GiB"
```

`directory` sets an absolute cache root. The default is `~/.cache/lito` on Linux
(`$XDG_CACHE_HOME/lito` when set), `~/Library/Caches/lito` on macOS, and
`%LOCALAPPDATA%/lito` on Windows. Lito stores compile entries under `compile/v1` within
that root. For example, `directory = "/mnt/cache"` stores entries in `/mnt/cache/compile/v1`.

When sharing is enabled, `max-size` sets a soft limit on shared compile entries. The default
is 50 GiB. Set `max-size = 0` to disable automatic cleanup. Project outputs, source archives
and toolchains are outside this limit.

Use an integer for bytes or a quoted string for a whole number with an optional unit.
Units are case-insensitive and must immediately follow the number. Fractions, negative
values and sizes that overflow a 64-bit unsigned byte count are rejected.

| Unit | Example setting | Bytes |
| --- | --- | ---: |
| Bytes, with or without `B` | `max-size = 1024` or `max-size = "1024B"` | 1,024 |
| Decimal (`KB`, `MB`, `GB`, `TB`) | `max-size = "50GB"` | 50,000,000,000 |
| Binary (`KiB`, `MiB`, `GiB`, `TiB`) | `max-size = "50GiB"` | 53,687,091,200 |

If your user config contains `max-size-bytes`, rename it to `max-size`. The existing integer
value keeps the same limit. [`lito cache prune --max-size`](../cli/build-and-install.md#build-cache)
accepts the same units.

`compression` controls new entries. By default, Lito uses `"zstd"` with fast compression.
Use `"none"` to store uncompressed outputs. Lito can read both encodings in the same cache. Changing the
setting keeps existing entries usable and leaves the compile key unchanged. The size limit
counts the encoded file lengths, including headers, before any filesystem compression.

### Experimental non-cascading module builds

Set this option in the global user config to limit recompilation within a build directory.
It defaults to `false` and works independently of `global`.

```toml
[build-cache]
non-cascading-bmi = true
```

After each directly imported module is ready, Lito compares its compiled module interface
(`.pcm`) with the content used by the previous build. For example, if B imports A and C
imports B, a change to A may recompile B. If B produces the same PCM and C's other inputs
are unchanged, Lito can reuse C. A changed object file still participates in archiving
and linking. The shared cache continues to check the full set of module inputs.

This mode uses [Clang's experimental non-cascading changes](https://clang.llvm.org/docs/StandardCPlusPlusModules.html#experimental-non-cascading-changes)
with verified Clang 22 or 23 drivers and reduced BMIs. Builds with the safety plugin,
other compilers or full BMIs retain the conservative behavior. Switching modes can cause
a one-time rebuild. Set the option to `false` to restore the default behavior.

## Project config

Lito builds one typed project configuration in this order:

```text
built-in defaults
  -> lito-config.toml
  -> .lito/config.toml
  -> repeated -c/--config assignments
```

Later values replace earlier scalar/array values. Nested tables merge by key.
For `toolchain.llvm` and `toolchain.sdk` a higher priority `path` replaces a previous `version`
and vice versa. Setting both in the same table is an error.

The scalar
`tools.cmake` and `tools.pkg-config` forms are executable shorthands: Lito normalizes them to the
provider table before merging, so they replace only `executable` rather than the complete provider.

`--use-env-flags` is an opt-in append operation after configuration decoding rather than another
config file. It adds `CFLAGS`, `CXXFLAGS`, and `LDFLAGS` after configured build-option arrays while
preserving each source as a separate diagnostic input. Without the option, those ambient variables
do not affect Lito compile or link actions.

## Shared project config

`lito-config.toml` is read from the resolved project root. It expresses choices that every checkout
should share, such as the standard library contract or a project-wide CMake generator.

The shared file may not contain `tools.cmake.overrides`. Installed-package substitution is local
machine state; put it in `.lito/config.toml` or pass it with `--config`.

Both project files may declare `packages.NAME.features`. A local array replaces the shared array
for that package; it does not replace other packages' settings. These configured requests are then
unified with manifest and CLI feature requests, rather than overriding them.

## Local persisted config

`.lito/config.toml` is read after the shared file. It is suitable for absolute tool paths, SDK
locations, local Git patches, and installed CMake package overrides.

`--no-config` ignores only `.lito/config.toml`. It still loads `lito-config.toml`, then applies
command-line overrides.

The `config` command operates on the local file:

```sh
lito config path
lito config get
lito config get toolchain.stdlib
lito config set toolchain.stdlib libstdc++
lito config unset toolchain.stdlib
lito config set packages.luato.features '["vendored"]'
lito config unset packages.luato.features
```

`set` parses `VALUE` as TOML when possible and otherwise stores it as an unquoted string. It
validates the complete resulting config before writing atomically. `unset` errors when the key is
missing. Dotted and quoted TOML key paths are supported.

## Invocation overrides

`-c KEY=VALUE` applies only to the current process and may be repeated:

```sh
lito -c toolchain.stdlib=libstdc++ -c build.options='["-Wall"]' build
```

Assignments are applied left to right. As with `config set`, the value is parsed as TOML when
possible, then falls back to a string.

Toolchain keys use the same override path as every other config value:

```sh
lito -c toolchain.cxx=/opt/llvm/bin/clang++ \
     -c toolchain.stdlib=libc++ build
```

Lito has no separate `--toolchain.*` option family. Repeated `-c` assignments are the highest
precedence configuration input and are applied left to right.

For build-oriented commands, ambient language and linker flags can be appended explicitly:

```sh
CFLAGS='-DPROJECT_C=1' \
CXXFLAGS='-DPROJECT_CPP=1' \
LDFLAGS='-Wl,--as-needed' \
lito --use-env-flags build
```

The option is accepted by `build`, `install`, `test`, `bench`, `doc`, and `scan`. Lito removes the
three ambient variables from CMake subprocess environments, so the opt-in flags affect Lito-owned
targets but do not leak into external CMake configuration or builds.

## Relative paths

Relative directories and files in either config file or `-c` are resolved against the project root.
Directory search fields are canonicalized and must already exist. Executable fields accept either a
searchable executable name or an absolute path; a relative path containing directories is rejected.
