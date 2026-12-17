# Dependencies

Dependency table keys are package names and must match the package found at the declared source.

## `[dependencies.NAME]`

A normal package dependency has exactly one source. `NAME` is always the provider package name;
package aliases are not supported:

- `path = "RELATIVE"`;
- `builtin = "ID"` for a package supplied by Lito;
- `git = "URL"`, optionally with exactly one of `branch`, `tag`, `rev`, or `commit`;
- `version = "REQUIREMENT"` for a Registry package, optionally with `registry = "NAME"`;
- `workspace = true` to reuse `[workspace.dependencies.NAME]`.

An explicit builtin dependency has no Registry version. For example, a library that provides
Clang support to plugins can request the embedded SDK when its `clang` feature is active.

```toml
[features.clang]
default = false

[dependencies]
lito-plugin-sdk = { builtin = "lito-plugin-sdk", condition = "feature.clang" }
```

Source archives retain explicit normal and runtime builtin dependencies, including their
conditions and feature requests. The Registry index lists only Registry dependencies. Lito
resolves builtins from the archived manifest using the consumer's toolchain and configuration.
Development dependencies without a Registry version stay local. A `[plugin]` target already
receives the SDK implicitly and must not declare it again.

A dependency from the default Registry may use its version requirement directly as a string:

```toml
[dependencies]
geometry = "^1.4"
```

This is equivalent to `geometry = { version = "^1.4" }`. Use the table form when selecting a
named Registry or declaring `pub`, `usage`, `features`, or `default-features`. The string form is not
accepted by `dev-dependencies` or `runtime-dependencies`.

`commit` is a full 40-digit hexadecimal Git object ID. Git URLs and selectors must be non-empty, may
not start with `-`, and URLs may not contain a fragment.

After resolving the provider package, Lito classifies the dependency as a C/C++ library or tool,
script, plugin, or pmacro contract. A C/C++ library edge accepts two independent settings:

- `usage = "compile" | "link"`, or a non-empty unique array containing those facets. Omitting it
  selects both compile and link usage;
- `pub = true | false`, defaulting to `false`. A public edge propagates the selected facets through
  the consuming library.

`usage = "compile"` and `usage = ["compile"]` are equivalent. Array order is not significant.
An empty, duplicate, or unknown facet is rejected. Public link-only dependencies are valid: they
propagate link requirements without exposing headers, definitions, or modules.

The deprecated `visibility = "public" | "private" | "link"` spelling is still read for existing
packages, but cannot be mixed with `pub` or new usage syntax and is never emitted. Plugin, pmacro,
and script dependencies do not accept `pub` or `usage` because their lifecycle is determined by
the provider target kind.

`features` is an optional array of provider feature names. `default-features` is a boolean and
defaults to `true`.

Examples:

```toml
[dependencies.geometry]
path = "../geometry"

[dependencies.rstd-std]
git = "https://github.com/litocpp/rstd.git"
branch = "main"
pub = true

[dependencies.geometry-codec]
version = "^1.4"
registry = "internal"
usage = "link"
```

## `[dev-dependencies.NAME]`

Development dependencies use the same package sources, feature fields, and compile/link usage
selection. They are always private, so `pub = true` is rejected. They are considered when selected
targets are tests, benchmarks, or compile tests.

## Tool dependencies

Use `usage = "tool"` to consume a package's host executables:

```toml
[dependencies.generator]
version = "1.0.0"
usage = "tool"
```

The provider must expose a [binary](targets-and-sources.md#bin) with `host-tool = true`
or `host-tool = "both"`. Lito builds the tool and its library
dependencies for the host, including during cross-compilation. Tool consumption contributes no
target headers, modules, definitions, or link inputs, even when the provider also exposes a library.
Combine `tool` with `compile` and/or `link` to also consume the provider's library:

```toml
[dependencies.resources]
version = "1.0.0"
usage = ["compile", "link", "tool"]
```

The library is consumed in the consumer's build domain; the executable and its dependencies are
built for the host. Compatible host and target builds share one environment, otherwise they remain
isolated. The provider must expose both the requested library and a host-tool binary. `pub = true`
propagates only the library facets, never tool access; it is rejected for tool-only dependencies.
`runtime` remains exclusive. Scalar `"tool"` and singleton array `["tool"]` forms are equivalent.

Normal and development dependencies accept tool usage. Workspace members set it on their dependency
reference; `[workspace.dependencies]` continues to declare only the source. Development tool inputs
are activated for development targets under the same rules as other development dependencies.

Host binaries can require package features through [`required-features`](targets-and-sources.md#bin).
Only binaries enabled by the resolved provider features and host platform are available. Set
`default-features = false` and request specific `features` on the tool dependency to opt out of
default tools. Other active consumers can still enable them. At least one host binary must remain
enabled.

A build script selects a declared tool through its consumer target:

```lua
local target = lito.target({ kind = "bin", name = "app" })
local generator = lito.host_tool(target, "generator", "generate")
```

When a package host tool needs compilation, Lito first scans and builds the tool and its library
dependencies. Its consumers are scanned after the tool's generation actions finish, so generated
`.cppm` interfaces and partitions participate in the complete module dependency graph. Register
these outputs with `lito.target_add_generated_source`. Explicit generated sources use the declared
C++ source kind even without a file extension.

Package host tools cannot generate headers, including `.inc` and `.inl` include fragments. This
restriction also applies to outputs derived from their generated files and files exposed through
`lito.target_add_generated_include`. It applies whether the tool was just compiled or already built.
Preconfigured external tools and configure actions retain their existing output support.

Action identities include the executable digest, so rebuilding a generator invalidates its outputs.
Compatible native host tools share the project's build environment and output directory. Their
common libraries are scanned, compiled, and archived once, including across the generation boundary.
Tools whose platform, effective profile, global options, or dependency requirements cannot coexist
with the project use a separate `plugin-host/` environment. Each environment builds one version of
each library; scan records, BMIs, and object files are not reused across these environments.
Compiler plugin requirements apply to the plugin's dependency closure, not unrelated project targets.
Lito prepares compiler plugins and pmacro providers before compiling their consumers, including
libraries that supply compiler outputs to a host tool. A tool or one of its dependencies may
use module sources generated by another tool. Lito schedules compilation and generation in
dependency order and rejects cycles. A generator cannot depend on a target that needs that
generator's own output.

Ordinary library dependencies never authorize tool calls. A tool-only provider therefore requires
explicit tool usage; a mixed library/tool provider can still be consumed as a library through
compile/link usage. `toolchain.wasm.processor` also requires an active tool dependency and does not
change the execution domain of an ordinary dependency.

## Pmacro dependencies

A normal dependency that resolves to a package containing `[pmacro]` is a compiler-host input. Its
dependency key is the provider package name, which is also the default invocation scope:

```toml
[dependencies.model-macros]
path = "../model-macros"
features = ["diagnostics"]
default-features = false
```

```cpp
struct [[pmacro::attr("model-macros::validate")]] Model {};
struct [[pmacro::derive("model-macros::equal")]] Value {};
```

Source, feature, and workspace fields match other dependencies. A pmacro dependency does not
accept `pub` or `usage` and never enters target compile or link usage. A `[pmacro]` provider may
depend on host C/C++ libraries through ordinary dependencies, but cannot recursively depend on
another `[pmacro]` provider.

A provider can select a public scope with `pmacro::define("scope")`. The invocation then uses that
scope, while dependency resolution and aggregate selection still use the actual package name.
See [pmacro targets](targets-and-sources.md#pmacro) for compilation and macro interfaces.

## `[runtime-dependencies.NAME]`

Runtime dependencies use the same package sources and accept `features` and `default-features`,
including on workspace references. They do not accept `pub` or `usage` and belong to runtime/install
planning rather than the consumer's compile or link usage.

```toml
[runtime-dependencies.renderer]
workspace = true
features = ["bridge"]
default-features = false
```

An active runtime edge requests its features only when its consumer is being installed. Ordinary
builds, host instances, and false dependency conditions do not contribute runtime requests. Fixed,
forwarded, CLI, and other consumer requests are unified before configuring the runtime package.
`default-features` defaults to `true`; `false` does not cancel default requests from other edges,
and `--no-default-features` disables only root defaults.

## `[workspace.dependencies.NAME]`

The workspace declaration provides exactly one package source. It does not contain `pub`, `usage`,
or feature requests:

```toml
[workspace.dependencies]
geometry = "^1.4"
```

The string form declares a package from the default Registry and is equivalent to
`geometry = { version = "^1.4" }`. Use a dependency table for path, Git, builtin, or named Registry
sources:

```toml
[workspace.dependencies.geometry]
path = "geometry"
```

Members opt in and own edge-local settings:

```toml
[dependencies.geometry]
workspace = true
pub = true
features = ["simd"]
```

For a workspace pmacro dependency, the member may set features and `default-features`, but omits
`pub` and `usage`. Workspace development dependencies may select usage but remain private.
Workspace runtime dependencies may select features and `default-features`, but omit `pub` and `usage`.

## Source and package conflicts

Lito resolves the complete graph by package name. Two requirements that resolve the same name from
incompatible sources are a package conflict; they do not become two hidden identities. A child
package's relative path and external declarations remain owned by the package source that declared
them.

See [Dependencies and the lock file](../../guide/dependencies-and-lock.md).

## Dependency conditions

Normal, development, and runtime dependency tables accept `condition`:

```toml
[features.image]
default = false

[dependencies]
image-codec = { version = "0.1", condition = "feature.image", features = ["decode"] }

[runtime-dependencies]
image-tool = { version = "0.1", condition = 'feature.image && target.os == "linux"' }
```

An omitted condition is true. Version-string shorthand is unconditional; use a table to add a
condition. Conditions use the consuming package's final features and build environment, with
the same expression language as external dependencies. They do not create implicit features.

Only active edges contribute their `features` and `default-features` requests. A provider selected
by another consumer does not make an inactive edge visible to this package. Development and
runtime conditions do not override the command's existing dependency-purpose rules. Script
dependencies support conditions without gaining C++ feature-request fields.

Conditions may negate features. Consequently, enabling a feature or selecting another root can
remove a dependency guarded by `!feature.NAME`. All upstream feature requests are collected before
the consuming package's conditions are evaluated.

Conditions select build and install inputs, not candidate version resolution: inactive dependencies
may still be fetched, validated, locked, and involved in version conflicts. Missing paths and
candidate dependency cycles are not hidden by false conditions. Packaging preserves every
declared condition, including inactive dependencies.
