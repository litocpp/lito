# Lito

Lito is a module-first build tool and package manager for C++.

Define your packages, workspaces, targets, and dependencies in `lito.toml`. Lito resolves
dependencies from registries, Git repositories, and local paths, then records the selected
versions and sources in `lito.lock`. It follows `import` declarations to discover C++ modules
and builds them in dependency order with Clang, LLD, and other LLVM tools.

## Get started

- [Quick Start](quick-start/index.md) builds and tests a small C++23 project that imports `std`.
- [Dependencies and the lock file](guide/dependencies-and-lock.md) shows how to add packages,
  update the lock file, and use local checkouts.
- Browse [published packages](https://pkgs.litocpp.org/) or use `lito publish` to share your own.

## Built-in compiler plugins

- [Use procedural macros](guide/procedural-macros.md) to interpolate strings, generate code
  with a macro package, or write a provider in C++.
- [Enable safety checks](guide/safety-checks.md) to catch invalid moves and conflicting
  borrows. Learn how to describe ownership and fix common diagnostics.

## Guide and reference

- [Guide](guide/index.md) explains how Lito's package, module, dependency, and build models fit
  together.
- [`lito.toml` Reference](reference/lito-toml/index.md) defines the manifest contract.
- [Configuration Reference](reference/config/index.md) defines shared, local, and command-line
  configuration.
- [Command-line Reference](reference/cli/index.md) documents every public command.

The documentation follows the current `main` branch. Lito rejects unknown manifest and
configuration keys, so examples intentionally use only the current public contract.
