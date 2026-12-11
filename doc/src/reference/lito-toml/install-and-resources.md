# Install and resources

Installation is owned by the resolved package graph and an optional package-root `install.lua`.
The manifest declares runtime dependencies and generated build resources, while the install recipe
selects artifacts and maps materialized inputs to destinations.

## Binary `resources`

`[[bin]].resources` is an optional non-empty array. Every entry requires:

- `name`: a package-style logical name;
- `root = "generated"`;
- `path`: a relative path below the binary owner's generated root.

```toml
[[bin]]
name = "viewer"
resources = [
  { name = "frontend", root = "generated", path = "frontend/default" },
]
```

The resource path is not a source list and does not add files to compilation. It publishes a typed
build result for documentation and other integrations. It is not an install recipe input and Lito
does not copy it during installation.

## `[runtime-dependencies.NAME]`

Runtime dependencies use the package source forms documented in [Dependencies](dependencies.md).
They do not accept `pub`, `usage`, or feature fields. Installation resolves them as packages, installs
them dependency-first using their own recipes, and records their exact source identities in the
managed package catalog. They do not enter the compile or link closure merely because they are
runtime dependencies.

## Default recipe

A package without `install.lua` receives one artifact entry for every selected `[[bin]]`. The
destination is `bin/` followed by the target platform's binary filename, including `.exe` on Windows
and `.wasm` for WebAssembly targets. Repeated `lito install --bin NAME`
filters binary targets only for directly selected packages using this default recipe.

Every installable package must resolve a package version. On Windows and macOS, the default recipe
can also install a shared library package. It installs Windows DLLs in `bin/` and macOS dylibs in
`lib/`. Both `install` and `install --no-build` include Lito-built shared libraries required by
the installed artifacts, including transitive shared dependencies. Windows import libraries stay
in the build tree. External libraries can be published through the existing recipe asset fields.

If you set custom destinations, keep the filenames of the linked libraries. Place Windows DLLs
next to the executable that loads them. On macOS, a Lito-linked dylib can be in the consumer's
directory or in its `../lib` directory. `lito run --example` and `lito test` supply search paths for
shared libraries in the build tree.

## ELF RUNPATH

The selected build profile can declare the runtime library search paths for installed ELF binaries
and shared libraries.

```toml
[profile.release]
runpath = ["$ORIGIN/../lib"]
```

Lito passes the paths in order to the linker for a separate install artifact. Absolute paths and
`$ORIGIN` paths are accepted. The runtime loader expands `$ORIGIN` relative to each installed
executable or shared library. Use the same profile entry in `.lito/config.toml` to replace the list
with machine-specific paths. An empty list clears the install RUNPATH.

An explicitly configured list takes precedence over paths derived from the install recipe and the
ordinary build's linker arguments. With the field omitted, Lito uses the paths derived from the
recipe when available, followed by the existing linker behavior when the recipe supplies no paths.
Paths automatically derived for Lito-built shared libraries in the build directory apply to
ordinary build artifacts. With `--no-build`, installation reuses artifacts that already match the
requested install link policy. If an ELF artifact needs a different RUNPATH, Lito tries to replace
the existing value in an install copy. Lito prints `[runpath]` when it can safely rewrite that copy
and `[relink]` when it needs the recorded linker and inputs. Adding or removing a RUNPATH entry,
or replacing it with a longer value, requires relinking. Compilation and archiving are skipped.

## `install.lua`

An `install.lua` regular non-symlink file at the package root is discovered automatically. It
replaces the default recipe and must call `lito.install(TABLE)` exactly once. A direct package with
a custom script cannot be combined with `--bin`, because the script owns its complete recipe.

The `lito` Lua module exposes these values:

- `package_name` and `package_version`;
- `profile`;
- `target`, containing the effective target triple;
- `target_arch`, containing its canonical architecture.

It exposes these functions:

- `env(NAME)`, returning a UTF-8 string or `nil` when the variable is unset;
- `read_file(PATH)`, returning a package-owned UTF-8 file without interpreting its contents;
- `render_template({ input = PATH, values = TABLE })`, returning rendered text;
- `install(RECIPE)`, declaring the complete package recipe.

Template values are strings, integers, or booleans. Placeholder names must satisfy Lito's
configure-template name rules. Template inputs are regular non-symlink files inside the package.

## Recipe fields

The top-level recipe accepts only `artifacts`, `target_runtimes`, `external_assets`, `files`, `generated_files`,
`templates`, `pkg_config`, and `inventories`. Each is an optional array of tables.

### Artifacts

An artifact selects a binary, shared library, or cdylib owned by the recipe package:

```lua
artifacts = {{
  target = { kind = "bin", name = "viewer" },
  directory = "bin",
}}
```

An artifact requires exactly one of `directory` or `destination`:

- `directory` selects an install directory and retains the target platform's artifact filename.
  Binary suffixes and shared-library prefixes/suffixes use the same naming rules as build products,
  based on the effective target rather than the host system.
- `destination` selects an exact complete file path. It is not treated as a directory and no
  prefix or suffix is added, including on Windows and WebAssembly targets.

Both forms use the relative-path restrictions below. Directory entries are resolved to complete
file paths while reading the recipe, before build requirements, runtime search paths, and install
destination conflicts are processed. A directory entry must select a declared binary or shared
library; static libraries are not installable artifacts.

`kind` accepts `bin`, `lib`, or `cdylib`. An artifact of kind `lib` must be a shared library. Targets and
destinations cannot be repeated within the recipe. Artifact and generated-file selections determine
which targets are built.

On Linux, an artifact may request an install-specific ELF `RUNPATH` through declared external
asset sets:

```lua
artifacts = {{
  target = { kind = "bin", name = "viewer" },
  destination = "bin/viewer",
  runtime_search = {{
    external_asset = { dependency = "cef", set = "runtime" },
  }},
}}
```

Every reference must match exactly one `external_assets` entry in the same recipe. Lito derives an
origin-relative path from the artifact and asset destinations, then links a separate install
variant. The normal build artifact is unchanged.

### Generated metadata files

`generated_files` selects files registered by `lito.target_add_metadata` in `build.lua`:

```lua
generated_files = {{
  target = { kind = "lib", name = "ui" },
  source = "lito-qml/Example/Ui",
  destination = "share/qml/Example/Ui",
}}
```

`target` belongs to the recipe package; `kind` accepts `bin` or `lib`, including static libraries.
The target is built even when its binary or library is not selected by `artifacts`.
`source` is a directory relative to the package's generated root, not a physical build path.
Only that target's declared metadata below the directory is copied, preserving relative paths.
Lito does not recursively scan the directory or include undeclared files, generated sources,
resources, or auxiliary artifacts. A selection matching no metadata is an error.

Both paths must be safe relative paths. Destination conflicts with any other recipe entry are
errors. Completed build products retain the declared paths and file stamps, so `--no-build`
uses the same selection without rerunning generation and rejects missing or changed files.
Products written before this metadata format was introduced must be rebuilt once.

See [staged Qt QML modules](../../guide/generated-sources-and-build-tools.md#staged-qt-qml-modules)
for a complete producer and install recipe.

### External assets

External assets select a named asset set exported by a CMake dependency:

```lua
external_assets = {{
  dependency = "cef",
  set = "runtime",
  destination = "lib/cef",
  strip = {
    mode = "debuginfo",
    files = { "libcef.so" },
  },
}}
```

`strip` is optional. Its mode is `debuginfo` or `symbols`, and `files` is a non-empty list of
logical paths within the asset set. Lito runs the configured LLVM strip tool only on staged
copies, never on dependency-owned source files.

### Package files and templates

Package files copy a regular non-symlink source inside the package root:

```lua
files = {{ source = "LICENSE", destination = "share/viewer/LICENSE" }}
```

Templates render a package-owned input with scalar values and materialize the result:

```lua
templates = {{
  input = "viewer.conf.in",
  destination = "share/viewer/viewer.conf",
  values = { package = lito.package_name, version = lito.package_version },
}}
```

### pkg-config files

A `pkg_config` entry generates a relocatable `.pc` file for a shared library selected by the same
recipe:

```lua
pkg_config = {{
  target = { kind = "lib", name = "viewer" },
  description = "Viewer integration library",
  include_directory = "include",
  dependencies = { "graphics" },
}}
```

The target must also appear in `artifacts`. Lito derives `Version` from the package, `Libs` from
the target artifact name and installed library directory, and the default destination as
`LIBRARY_DIRECTORY/pkgconfig/ARTIFACT.pc`. `include_directory` is optional and adds the
relocatable `includedir` variable and `Cflags` entry.

`dependencies` is an optional non-empty list of aliases declared by the package under
`external-dependencies.pkg-config`. Lito reuses each declaration's module and version requirement.
Public dependencies are emitted as `Requires`; private and link-only dependencies are emitted as
`Requires.private`.

The optional `module`, `name`, and `destination` fields override the `.pc` module filename, its
display name, and its install destination. `description` is required. Generated paths remain
relative to `${pcfiledir}`, so prefix installs can be relocated without regenerating the file.

### Inventories

An inventory writes the installed file list to `destination`. `relative_to` selects the relative
base within the package's published layout and may be an empty string for its root:

```lua
inventories = {{
  destination = "share/viewer/files.txt",
  relative_to = "",
}}
```

## Path and destination rules

Recipe paths are normalized relative paths without `.` or `..` components. They are non-empty
except that inventory `relative_to` may select the package root with `""`. They cannot target
`.lito`. Package file and template sources must remain within the package root. Asset sources must
remain within dependency-owned source, install, or query-build roots.

`lito install --root DIRECTORY` selects the managed store; `--prefix DIRECTORY` writes an untracked
prefix tree and conflicts with `--root`. Managed-root precedence is:

1. `--root`;
2. `LITO_INSTALL_ROOT`;
3. config `[install].root`;
4. `LITO_HOME`;
5. `$HOME/.lito`.

`--force` permits replacements allowed by the selected destination mode, but does not make
ambiguous ownership valid. See the [`install` command](../cli/build-and-install.md) and
[configuration keys](../config/keys.md).
