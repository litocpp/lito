# `build`, `run`, `install`, and `pack`

## Shared package/profile selection

Both commands accept:

- repeated `-p/--package NAME`;
- `--profile PROFILE`;
- repeated `--features FEATURES`, with comma/quoted whitespace-separated names or `package/feature`
  selectors (see [feature selection](../lito-toml/profiles-features-and-conditions.md#featuresname));
- `--no-default-features`.

Both accept source acquisition policy:

- `--locked` requires an unchanged lock;
- `--offline` forbids network acquisition;
- `--frozen` combines locked and offline;
- repeated `--source-bundle DIRECTORY` adds read-only seeded sources.

Both accept execution/reporting options:

- `--verbose` prints build events;
- `--timing-file FILE` writes detailed timings;
- `--no-timing` hides the stdout timing summary;
- `-j/--jobs N` bounds scan, compile-cache check, and compile workers.

Without `--verbose`, interactive terminals show append-only `=` bars for source scanning and
compile-cache checks. Scan progress counts packages, not files or targets: a package advances
only when its selected targets and any possible further import discovery have finished in the
current batch. Shared host-tool and remaining source scans have separate batches. Cache checks
validate existing object and BMI contents before scheduling compilation.

The bar width is chosen at the start of each batch. It never rewrites earlier output or moves the
cursor backwards. Redirected output reports only batch start and finish. `--verbose` prints
per-file scan/scan-reuse events without progress bars; cache checks use plain start/finish lines.
`--no-timing` does not hide this progress.

Preparation work prints plain summary lines in both normal and verbose output:
`[scan-finalize]` reports compilation units and unique headers, `[compile-plan]` reports
compilation units and direct dependency edges, and `[execution-graph]` reports actions and
artifacts in the current execution graph. Each line includes the elapsed preparation time;
counts describe the current graph or plan, including retained host-tool work, not only new
items. These summaries do not use progress bars and remain visible with `--no-timing`.
The `[scan-finalize]` label appears as soon as finalization starts; counts and elapsed time
are appended when it completes. If another message interrupts the line, completion prints
a new labeled line without rewriting earlier output.

Timing stages report exclusive wall time, except for the inclusive `build.total` row. Cache checks
have their own `build.compile-cache-check` stage. Worker totals and nested action timings can
overlap and must not be added to the stage totals. Shared host-tool and target checks are combined
in the cache-check statistics.

The global `--use-env-flags` option appends `CFLAGS`, `CXXFLAGS`, and `LDFLAGS` to their respective
build domains. Lito ignores those variables unless this option is present.

## `lito build`

Synopsis:

```text
lito build [OPTIONS]
```

Additional options:

- repeated `--target NAME` selects package targets. Use a kind prefix, such as `bin:viewer`,
  `lib:viewer`, or `cdylib:viewer-android`, to disambiguate names;
- repeated `--example NAME` selects example targets instead of production targets;
- `--examples` builds all examples in the selected packages;
- `--build-dir DIRECTORY` overrides the profile output root.

Examples:

```sh
lito build
lito build --profile release --package viewer
lito build --target codegen --target viewer -j 8
```

Without explicit package/target selection, Lito uses package defaults or workspace
`default-members`. `build` uses the `debug` profile when `--profile` is omitted.
Binary and cdylib targets may declare their own platform predicates. Default selection skips an
unsupported target. Selecting such a target explicitly reports an error.

Builds automatically write `compile_commands.json` in the effective build directory, such as
`build/debug/` or `build/release/`. The database contains the selected dependency closure, including
cached units, with the actual compiler arguments, source, working directory, and staging output.
Shared host tools and generated sources appear in the same database; isolated host environments
have their own database. It is published after the full scan and plugin preparation, before target
compilation. Unchanged contents are not rewritten. `--outputs-json` is a separate artifact report.

`--example`, `--examples`, and `--target` are mutually exclusive selection modes. An example name
shared by multiple selected packages requires `-p` to disambiguate. Example executables are stored
under `examples/PACKAGE/`, separately from ordinary binaries and tests.

## `lito run --example`

```sh
lito run -p ui-examples --example gallery -- --theme dark
```

Build and run exactly one example. The current run command requires `--example NAME`; it does not
select ordinary binaries or a default executable. Build package/profile, source acquisition,
`--build-dir`, job, feature, and reporting options are supported. Arguments after `--` are passed
to the program, which runs in its package directory with inherited standard streams and the
resolved runtime environment. A normal child exit code is returned unchanged; termination by a
signal returns `128 + signal`. Cross-target execution without a configured runner is rejected.

## `lito install`

Synopsis:

```text
lito install [OPTIONS]
```

Additional options:

- repeated `--bin NAME` installs only selected binaries;
- `--root DIRECTORY` selects the Lito-managed install root;
- `--prefix DIRECTORY` writes an untracked prefix tree;
- `--no-build` installs artifacts from a completed build. When the ELF runtime search paths differ
  from the install policy, it updates RUNPATH on an install copy when safe or relinks with the
  recorded build inputs;
- `--force` replaces conflicting files where supported.

`--root` and `--prefix` conflict. Project config `[install].root` can provide the managed default.
`install` uses the `release` profile when `--profile` is omitted.

Without `install.lua`, Lito installs selected binary artifacts under `bin/`. On Windows and macOS
it also installs Lito-built runtime shared libraries, with DLLs under `bin/` and dylibs under
`lib/`. A package install script sets explicit destinations. `--bin` cannot partially filter a
directly selected package with a custom recipe.

Examples:

```sh
lito install --root .local-install
lito install --prefix package-root --bin viewer
lito install --profile release --prefix package-root --force
```

For a separate build and package workflow, use the same profile and build directory for both commands.

```sh
lito build --profile release --build-dir packaging-build
lito install --no-build --profile release --build-dir packaging-build --prefix "$pkgdir/usr"
```

See [Install and runtime resources](../../guide/install-and-runtime-resources.md).

## `lito pack --recipe`

```sh
lito pack -p viewer --recipe apk --output dist/viewer.apk
```

Select one local package with `-p` and one recipe from its package-root `pack.lua` with `--recipe`.
The command uses the existing build target configuration and builds the targets required by the
recipe. It defaults to the `release` profile. `--profile` and `--build-dir` select a different build.
Use `--no-build` with the matching profile, target configuration, and build directory to package an
existing completed build. The original `lito pack` syntax for Registry source archives is available
without `--recipe`.

The default output is `pack/PACKAGE/RECIPE/FILENAME` inside the effective build directory.
`--output FILE` overrides it. Relative output paths are resolved from the command's working
directory. The tool writes a temporary file and Lito publishes it at the destination after a
successful exit.

### `pack.lua`

The script may declare multiple named recipes. A tool recipe specifies a host executable, its
arguments, and an output filename. `tool` accepts an executable name on the host `PATH`, an
absolute path, or a package-relative path with a directory component. The tool runs from the
package directory with the resolved host environment.

```lua
lito.pack {
    name = "apk",
    tool = "python3",
    output = "viewer.apk",
    args = {
        "android/package.py",
        "--library", { artifact = "cdylib:viewer-android" },
        "--abi", { android_abi = true },
        "--min-api", { android_min_api = true },
        "--output", { output = true },
    },
}
```

Each argument is a string or one of the following references.

- `{ artifact = "bin:NAME" }` or `{ artifact = "cdylib:NAME" }` passes the actual artifact path and
  selects that package-owned target for the build. Each tool recipe needs at least one artifact input.
- `{ android_abi = true }` and `{ android_min_api = true }` pass the ABI and native minimum API from
  the Android build configuration. These references require an Android build.
- `{ output = true }` passes the temporary output path and must appear exactly once. The tool must
  create a regular file at that path.

`lito.env(NAME)` returns a UTF-8 environment value or `nil` when the variable is unset.
The tool and its arguments are passed directly as a process invocation.

### Lua recipes and script packages

A Lua recipe declares a `run` callback and chooses exactly one input mode. Use `inputs` for
individual build artifacts or `install` for a temporary installation tree. Lito runs the
selected callback once its inputs are ready. Only tool recipes accept `tool` and `args`.

```lua
local lito = require("@lito")
lito.pack {
    name = "copy",
    output = "viewer.bin",
    inputs = { "bin:viewer" },
    run = function(ctx)
        lito.copy_file(ctx.artifacts["bin:viewer"], ctx.output)
    end,
}
```

The callback receives `package_root`, `work_dir`, `output`, the effective target triple in
`target`, and an `artifacts` table mapping each input selector to its validated runtime file.
Android builds additionally provide `android_abi` and the integer `android_min_api`.
Lito removes `work_dir` after the recipe and publishes `output` only if the callback succeeds.

Packages declaring `[script] supports = ["pack"]` can be normal version or path dependencies.
Load modules with `require()` during recipe declaration and capture their exports in the callback.
Use the package's script name, such as `require("@lito.apk")` for `lito-apk`.
For direct inputs, `--no-build` uses the completed target configuration and resolves script
dependencies from local sources and the existing lock without configuring a compiler.

During the callback, `lito.run { tool = ..., args = {...}, cwd = ... }` runs a host executable
directly and reports any nonzero exit. `cwd` defaults to the package root. File helpers provide
`file_kind(path)`, `list_dir(path)`, `mkdir(path)`, `copy_file(source, destination)`, and
`link_file(source, destination)`. `list_dir` returns sorted names, and `link_file` returns `false`
when the destination already exists. `temp_dir(parent)` allocates a temporary directory on the
parent's filesystem and removes it after the callback.

### Installation trees

Use `install` to package runtime files and resources with the layout defined by
[`lito install`](#lito-install). For example, this recipe archives a workspace under `usr/`.

```lua
local lito = require("@lito")
lito.pack {
    name = "tar",
    output = "viewer.tar",
    install = { workspace = true, prefix = "usr" },
    run = function(ctx)
        lito.run { tool = "tar", args = { "-cf", ctx.output, "-C", ctx.install_root, "." } }
    end,
}
```

- `install = {}` selects the package that owns the recipe and its runtime dependencies.
  With `workspace = true`, Lito uses the default selection of a workspace-root install.
  The package passed to `-p` still owns `pack.lua`.
- `ctx.install_root` is the absolute path of the temporary tree. `ctx.install_prefix` is the
  directory where Lito installed the files. In the example it is `ctx.install_root .. "/usr"`.
  Omit `prefix` to use the root itself. An explicit prefix must be a nonempty relative path
  with ordinary components separated by `/`.
- The callback receives an empty `ctx.artifacts` table and may modify the temporary tree.
  Lito removes the tree on success or failure. `install` cannot be combined with `inputs`
  or `android_abis`.
- `--no-build` reuses a completed build and still prepares a fresh installation tree.
  The usual install rules for ELF search paths and relinking apply.

### ELF deployment

Pack scripts can load `local elf = require("@lito.elf")`. Use these functions on trusted
native Linux artifacts in the recipe callback. Relative filenames and library directories
resolve from the package root.

- `elf.inspect(file)` returns `nil` for non-ELF files and relocatable objects. For little-endian
  x86_64 and AArch64 ELF64 executables and shared libraries it returns `arch`, `dynamic`,
  `canonical_path`, ordered `needed` names and any `interpreter`, `soname`, `rpath` and `runpath`.
- `elf.dependencies(file, { library_paths = {dir} })` uses the host glibc loader's `--list`
  with an isolated environment. It returns the resolved dependency closure as entries with
  `name`, `path` and `canonical_path`. Missing libraries fail the recipe. Pass `{}` for default
  lookup. Resolve all inputs before copying libraries that might change the search results.
- `elf.set_runpath(file, {"$ORIGIN/../lib"})` adds or replaces `DT_RUNPATH`, converting a
  legacy `DT_RPATH`. Pass `{}` to remove the search path. Entries are stored literally.
  Lito edits a regular file atomically, preserving permissions. Unsupported layouts, including
  a full RELRO-protected dynamic table with no reusable relocation count, fail without
  replacing the file. Apply this to staged copies after stripping symbols.

## Build cache

`lito clean` removes project outputs. Choose `--profile PROFILE` or
`--build-dir DIRECTORY` to clean a specific output directory.

The [user build cache](../config/precedence-and-locations.md#global-user-config) is shared across
build directories. A build checks its project cache first and can restore compatible compile
outputs from the user cache after a project miss.

Lito verifies the selected C and C++ compiler drivers independently. Compiler wrappers whose
underlying driver cannot be verified still run normally. Lito recompiles their units on each
build and bypasses both compile caches. On macOS this includes the standard
`/usr/bin/clang` and `/usr/bin/clang++` launchers. A direct LLVM or Command Line Tools compiler
can be used for cache reuse.

Ordinary object files without module or plugin inputs can be restored into different build
directories. Different projects can reuse an ordinary dependency object when its source and
effective compiler inputs match. Native x86-64 Linux builds with Clang 22 or 23 can also reuse
compatible BMIs and their dependent objects across build directories. Lito restores files into
the current project's output directory and passes its module paths to Clang. Imported BMI contents
participate in the cache key. Other toolchains and plugin invocations retain their build paths
in the compile key.

For containers sharing a cache volume, use consistent mount paths for sources, toolchains, and
SDKs. On a cold scan, Lito checks the exact source and header bytes read by the frontend before
writing the scan record. It also rechecks scan inputs around shared-cache restoration and
compilation. A detected input change stops the affected action. If the inputs cannot be verified,
Lito skips the shared cache.
Before publishing a result, Lito checks the compiler's dependency file against its tracked inputs.

The timing file includes shared-cache hits, misses, skips, restore errors, publications, restored
bytes, and accumulated restore and lock-wait time. Use `--verbose` for individual cache errors,
including corrupt entries and different outputs produced for the same key.

Concurrent Lito processes can share the user cache. A build or `clean` operation reserves its
output directory and any outputs below it. An operation on a parent or child directory reports
that the output is busy. Sibling directories can be used simultaneously. Processes coordinating
access to the same output must see the same Lito user data directory and equivalent canonical
output paths. The output locks live in `build-output-locks/v1` under that data directory.
Containers that mount distinct outputs at the same path can use separate Lito user data
directories and share the same global build cache.

For `build`, `install` and `clean`, Lito rejects build directories that overlap the cache
root's `compile` directory, even when sharing is disabled. Sibling directories can hold
project outputs.

```sh
lito cache stats
lito cache stats --recount
lito cache prune --package example --dry-run
lito cache prune --package example --package-version 0.1.0
lito cache prune --package example --older-than 604800
lito cache prune --max-size 10GiB
lito cache prune --all
```

Each action stores its object, BMI and plugin outputs together in
`compile/v1/<shard>/entries/<key>.cache` under the user cache directory.

`--package`, `--package-version`, `--source`, `--target`, and `--toolchain` match fields in
the uncompressed entry header. Filtering does not decompress the outputs.
Package versions match exactly. Entries without a recorded version can be pruned by the other
filters.
`--older-than` takes an age in seconds.

`--max-size` accepts a byte count or a whole number with a
[size unit](../config/precedence-and-locations.md#global-user-config). For example,
`10GB` means 10,000,000,000 bytes and `10GiB` means 10,737,418,240 bytes. Lito removes
the oldest eligible entries first until the cache fits the requested size or no eligible
entries remain. An explicit `--max-size 0` targets zero bytes.

Without a filter, `--max-size`, or `--all`, pruning requires a positive `max-size` set
explicitly in the user's `[build-cache]` table. Use `--dry-run` to preview removal totals.
Pruning leaves project outputs in place.

`lito cache stats` reports entry count, logical bytes and the automatic limit. It rebuilds
missing or damaged shard counters on demand. Use `--recount` to refresh all counters after
editing cache files manually. Both operations leave cache entries in place. Logical bytes
include entry headers and encoded outputs. The total excludes locks, counters, temporary
files and filesystem allocation overhead.

All 64 shards share a single soft limit of 50 GiB by default. Lito checks capacity
periodically as it publishes entries and once more at the end of a build that published
entries, even on failure. Set `max-size = 0` in `[build-cache]` to turn off automatic cleanup.

Each pass repairs up to four shard counters and cleans up to four populated shards,
skipping busy locks. It prioritizes shards by both entry count and encoded size. Within
each selected shard, it removes a batch of the least recently used files. Only successful
restores refresh the entry modification time. Manual pruning still uses creation time.

A large cache or a reduced limit may take several publishing builds to converge.
To reclaim space immediately, preview with
`lito cache prune --max-size 50GiB --dry-run` and repeat without `--dry-run` to apply.
