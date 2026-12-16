# Build the first project

Create a binary package:

```sh
lito init hello
cd hello
```

The command creates this layout:

```text
hello/
├── lito.toml
└── src/
    └── main.cpp
```

## Declare the package and targets

The generated `lito.toml` starts with a binary target. To expand the example with a library,
replace that manifest with the following one, remove `src/main.cpp`, and create the module sources
shown below:

```toml
[package]
name = "hello"
version = "0.1.0"
standard = "c++23"

[lib]
name = "hello"
module = "hello"
archive = "hello"

[[bin]]
name = "hello"
module = "hello.app"
```

`[lib]` creates `libhello.a` and owns the `hello` module. `[[bin]]` creates the executable. Because
neither target declares `sources`, Lito starts discovery at `src/lib.cppm` for the library and
`src/main.cppm` for the executable.

## Define the library module

Create `src/lib.cppm`:

```cpp
export module hello;

export auto answer() -> int {
    return 42;
}
```

## Define the executable

Create `src/main.cppm`:

```cpp
export module hello.app;
import hello;
import std;

auto main() -> int {
    std::cout << "Hello from Lito\n";
    return answer() == 42 ? 0 : 1;
}
```

`import hello;` makes the library's `answer()` function available. For `import std;`, Lito reads
the selected standard library's module manifest and builds the module automatically.

## Build and run

From `hello/`:

```sh
lito build
./build/debug/bin/hello/hello
```

The default profile is `debug`, and the default output root is `build/debug`. A successful run
prints:

```text
Hello from Lito
```

Build the built-in release profile with:

```sh
lito build --profile release
./build/release/bin/hello/hello
```

Use `--build-dir DIRECTORY` to choose a different output directory. See
[build command options](../reference/cli/build-and-install.md) and
[target fields](../reference/lito-toml/targets-and-sources.md).
