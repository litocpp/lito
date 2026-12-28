# Command-line Reference

## Invocation

```text
lito [GLOBAL OPTIONS] COMMAND [COMMAND OPTIONS] [ARGUMENTS]
```

Lito requires a subcommand. `-h/--help` prints generated help; `-V/--version` prints the installed
package version.

## Global options

`-C DIRECTORY` changes the effective working directory before manifest discovery. It defaults to
`.`.

`--no-config` ignores `.lito/config.toml` but still reads `lito-config.toml`.

`-c/--config KEY=VALUE` overrides one config value for the invocation and may be repeated.

`--use-env-flags` appends ambient `CFLAGS`, `CXXFLAGS`, and `LDFLAGS` to the C, C++, and link option
domains. It is valid for `build`, `run`, `install`, `test`, `bench`, `doc`, `lint`, `scan`, `fetch`, `tree`,
and `pack --recipe` when building. The variables are otherwise ignored.

Toolchain values are configuration keys rather than dedicated CLI options. Override one invocation
with `-c toolchain.cxx=/opt/llvm/bin/clang++` or persist the value in a config file.

The `config` subcommand cannot be combined with `--no-config` or `--config`; it reads or mutates the
persisted local config directly.

## Commands

- `init [DIRECTORY] [--name NAME]` creates a binary package in a new or empty directory. The
  package name defaults to the directory name.
- `add PACKAGE[@REQUIREMENT] [--registry NAME]` adds a Registry dependency to `lito.toml`.
- [`build`, `run --example`, `install`, and `pack --recipe`](build-and-install.md)
- [`clean`, `cache stats` and `cache prune`](build-and-install.md#build-cache)
- [`test` and `bench`](test-and-bench.md)
- [`doc`, `lint`, `scan`, and `format`](doc-scan-and-format.md)
- [`update`, `lock`, and `config`](update-lock-and-config.md)
- [`tree`](tree.md)
- [`toolchain`](toolchain.md)
- [`sdk`](sdk.md)

Lito reports errors as a cause chain on stderr and returns a non-zero exit status. Commands that
emit JSON or config values reserve stdout for that result.
