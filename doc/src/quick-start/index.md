# Quick Start

This path creates one library module, one executable, and one associated test package. It uses
source discovery, so the manifest does not need a hand-maintained source list for the production
targets.

1. [Install Lito](installation.md).
2. [Build the first project](first-project.md).
3. [Add a test](testing.md).

You need Clang 22 or newer, LLD, LLVM `ar` and `strip`, and either libc++ or libstdc++ with its
[standard library module manifest and sources](../guide/modules-and-source-discovery.md#standard-library-modules).
Lito uses the Clang command-line interface. GCC, MSVC, and clang-cl are unsupported.

Lito defaults to C++20. This project sets `standard = "c++23"` in
[`[package]`](../reference/lito-toml/workspace-and-package.md) so the executable can use
`import std;`.
