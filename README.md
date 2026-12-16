# Lito

Lito is a module-first build tool and package manager for C++.

Define packages, workspaces, targets, and dependencies in `lito.toml`. Lito resolves dependencies
from registries, Git repositories, and local paths, then records the result in `lito.lock`.
It follows C++ `import` declarations to discover modules and builds them in dependency order
with Clang, LLD, and other LLVM tools.

[Documentation](https://lito.litocpp.org/) · [Packages](https://pkgs.litocpp.org/)

## Requirements

- LLVM/Clang 22+
- CMake and Ninja when bootstrapping or building a CMake dependency

## Install
To install Lito, if you are running Unix, run the following in your terminal.  
```sh
curl --proto '=https' --tlsv1.2 -sSf https://lito.litocpp.org/install.sh | sh
```

## Bootstrap

```sh
cmake --preset release
cmake --build --preset release
cmake --install build/cmake-release --prefix build/install

./build/install/bin/lito --version
```

## First project

This example uses C++23 and `import std;`. Your libc++ or libstdc++ installation must include
the [standard library module manifest and sources](doc/src/guide/modules-and-source-discovery.md#standard-library-modules).

Create a `hello` directory with these two files.

```text
hello/
├── lito.toml
└── src/
    └── main.cppm
```

Declare the package and its executable in `lito.toml`.

```toml
[package]
name = "hello"
version = "0.1.0"
standard = "c++23"

[[bin]]
name = "hello"
module = "hello"
```

Define the `hello` module in `src/main.cppm`.

```cpp
export module hello;
import std;

auto main() -> int {
    std::cout << "Hello from Lito\n";
    return 0;
}
```

Build and run the program from `hello/`.

```sh
lito build
./build/debug/bin/hello/hello
```

Because the target omits `sources`, Lito uses the runnable entry convention at `src/main.cppm` and
discovers its module dependencies. Use explicit `sources` for targets that do not follow the module
convention.

## Manage packages

From `hello/`, add `licolor` from the [Lito package registry](https://pkgs.litocpp.org/) and
inspect the project's dependency tree.

```sh
lito add licolor
lito tree
```

`lito add` writes the dependency to `lito.toml`. You can now use `import licolor;` in your
source files. Use `lito update` to refresh [locked dependencies](doc/src/guide/dependencies-and-lock.md)
and `lito publish` to share your own package through a registry.

See the [manifest schema](schema/lito.schema.json) for the machine-readable structure and the
[documentation](https://lito.litocpp.org/) for package, workspace, configuration, and CLI details.

## Built-in compiler plugins

- [Procedural macros (`pmacro`)](doc/src/guide/procedural-macros.md) expand C++ tokens during
  compilation. Use `pmacro::f` for string interpolation or add a macro package to derive
  implementations and generate declarations.
- [Safety checks (`safety`)](doc/src/guide/safety-checks.md) catch uses of moved owners,
  conflicting borrows, and raw pointer operations that need an explicit `[[unsafe]]` block.
  Try them with `lito build -c build.safety=true`.

## License

[MIT](LICENSE-MIT) OR [Apache-2.0](LICENSE-APACHE)
