# Build tools and external inputs

## `[build-tools.NAME]`

Each host build tool selects either a local executable or a downloaded archive:

```toml
[build-tools.glslang]
path = "glslangValidator"
```

A single executable name is resolved from the effective host PATH. An absolute path selects that
file; a relative path containing a directory is resolved against the declaring package root.
Paths are not shell expressions and do not expand environment variables or `~`. Arguments belong
in `lito.run`. `path` cannot be combined with `version`, `executable`, or `archives`.

Local tools are checked for executability, including symlinks, but are not queried with
`--version`. Their resolved path and executable content participate in build-action identity.
Dynamic libraries and script interpreters are not pinned. Absolute paths are machine-specific;
local tools are neither downloaded nor included in source bundles or download lock entries.
Offline builds still require them to be installed on the host, including during cross-compilation.

An optional `condition` uses the consuming package instance's dependency condition context,
including `target.os`, features, host, profile, and toolchain values. An inactive tool is not
looked up, downloaded, or executed. `lito.tool("ALIAS")` returns `nil` for a declared inactive
tool; unknown or ambiguous aliases remain errors. The condition selects whether the tool is
needed for the target; archive selection still uses the build host.

```toml
[build-tools.wayland-scanner]
path = "wayland-scanner"
condition = 'target.os == "linux"'
```

```lua
local scanner = lito.tool("wayland-scanner")
if not scanner then return end
```

A downloaded host build tool requires:

- `version`: a non-empty identity string;
- `executable`: a relative path inside the acquired archive;
- `archives`: one or more host platform entries.

An archive key has the form `OS-ARCHITECTURE`, for example `linux-x86_64`. Each entry requires an
HTTPS `url` and a full hexadecimal `sha256` digest.

Build tools are available to `build.lua`; they are host tools and do not become target package
dependencies.

## `[npm-dependencies]`

Declare JavaScript packages from the public npm registry in the package that uses
them. Quote names containing dots or a scope such as `"@scope/widgets"`.

```toml
[npm-dependencies]
"highlight.js" = "11.12.0"
```

Lito resolves exact semantic versions from the declaring package and recursively follows
`dependencies`. Each name must resolve to one version within that Lito package. Two workspace
members can use different versions. For each `peerDependencies` entry, the declaring Lito
package must provide the matching exact version directly in `[npm-dependencies]`. For example,
if a plugin requires `@example/host` at `2.0.0` as a peer, declare both the plugin and
`"@example/host" = "2.0.0"` here.

Tags, ranges, aliases, other registries, optional dependencies, optional peers and bundled
dependencies are unsupported. Lito rejects `preinstall`, `install` and `postinstall` hooks
and never runs npm package scripts.

Each declaring package has its own `[[packages.npm]]` entries in `lito.lock`. Each entry pins
the name, version, HTTPS tarball URL and SHA-512 integrity. The optional `dependencies` and
`peer-dependencies` arrays list outgoing edges as `name@version`. Builds check these edges
against each extracted package manifest. `lito tree` marks npm entries with `[npm]` and adds
`[transitive]` for packages that the member does not declare directly. Change the manifest
version and run `lito update` to select a new version.

Use [an esbuild action](../../guide/generated-sources-and-build-tools.md#bundling-javascript-with-esbuild)
to bundle modules or read a file such as a license from a direct dependency.
Publishing a package with npm dependencies to the Lito Registry and exporting such a lock as
`flatpak-sources` are currently unsupported.

## `[external-sources.NAME]`

A package external source is one of:

- `path = "RELATIVE"`;
- `git = "URL"` and at most one selector: `branch`, `tag`, `rev`, or `commit`;
- `archive = "URL"` plus `sha256`;
- `archives.ARCHITECTURE` entries, each with `archive` and `sha256`;
- `workspace = true`, referring to `[workspace.external-sources.NAME]`.

Archive URLs must be safe for the generated CMake project and may not contain fragments, quotes,
backslashes, semicolons, or newlines. Architecture keys must use Lito's canonical spelling; aliases
such as `amd64`, `x64`, and `arm64` are rejected in favor of canonical names.

Workspace external sources use the same concrete recipes but cannot themselves use
`workspace = true`.

## pkg-config external dependencies

`[external-dependencies.pkg-config.NAME]` requires:

- `module`: a non-empty pkg-config module name that does not start with `-`;
- optional `version`, beginning with `=`, `<`, `>`, `<=`, or `>=`;
- optional boolean `static`;
- optional `usage = "compile" | "link"` or a non-empty unique array of those facets, defaulting to
  both compile and link;
- optional `pub`, defaulting to `false`.

The compile facet consumes the recognized include paths, macro directives and threading
requirement from `Cflags`. [Source options](targets-and-sources.md#source-options) can select
additional diagnostic, code generation and language flags per file. Lito never forwards unknown
flags from `Cflags`. The link facet consumes libraries. `usage = "compile"` is
therefore suitable for an ABI loaded dynamically while its headers remain build inputs;
`usage = "link"` is genuinely link-only. Use `usage = ["compile", "link"]` to spell the complete
interface explicitly. Scalar and singleton-array forms are equivalent, and array order has no
meaning.

`[workspace.external-dependencies.pkg-config.NAME]` declares `module`, `version`, and `static` but
omits usage and publicity. A member reference sets `workspace = true` and owns optional `usage`
and `pub`.

Deprecated manifests containing `visibility` are still read. In that legacy shape, pkg-config
`usage = "link"` meant compile plus link; migrating it mechanically to new `usage = "link"` would
change behavior. Omit usage for the old complete interface, and use new link-only only when that is
the intended consumption.

## CMake external dependencies

`[external-dependencies.cmake.NAME]` requires `package` and at least one target or host tool:

```toml
[external-dependencies.cmake.vulkan]
package = "Vulkan"
targets = [
  { name = "Vulkan::Vulkan", usage = ["compile", "link"], pub = true },
]
```

`NAME` is a manifest-local dependency alias. `package` is the actual CMake package identity. Generic
integration passes it to `find_package`; an adapter receives it through
`LITO_CMAKE_DEPENDENCY_PACKAGE`. It is also the identity matched by
`tools.cmake.overrides.PACKAGE`, independently of the local alias. Every target entry has `name`;
it may also select compile/link `usage` and `pub` with the same semantics and defaults as a normal
C/C++ dependency.

Optional fields are:

- `host-tools`: executable targets exposed to `build.lua` through
  `lito.external_tool(lito.external_dependency(target, NAME), tool_name)`. Each entry has
  `name` and `target`. A dependency supplying only host tools may omit `targets` or use
  `targets = []`; it contributes no target compile or link requirements;
- `source`: the name of a package external source;
- `adapter`: a relative adapter source used by the generated consumer project;
- `cache`: CMake cache values whose keys contain letters, digits, or `_` and whose values are
  strings, booleans, or integers;
- `config-directory`: a relative package configuration directory.

`adapter` and `config-directory` are mutually exclusive. `cache` is used only when building a path
or Git source.

`[workspace.external-dependencies.cmake.NAME]` declares `package`, `source`, `adapter`, `cache`, and
`config-directory` but omits targets. A package reference uses `workspace = true` and supplies its
selected target names, usage, and publicity. The package identity comes from the workspace declaration;
the member reference does not repeat it. Host tools belong to the workspace declaration.
A member may omit targets when it inherits host tools; the resolved dependency must still
provide at least one target or host tool.

### CMake asset sets

During Lito's CMake query, a package configuration or adapter may call the injected function:

```cmake
lito_export_asset_set(
  NAME runtime
  ROOT "${PACKAGE_PREFIX_DIR}/lib"
  FILES libexample.so resources/data.bin
)
```

`NAME` and `ROOT` are required. Every `FILES` entry is a normal relative path below `ROOT` and must
resolve to an existing regular non-symlink file owned by the dependency source, its staged install
prefix, or the CMake query build. Set names are unique within one dependency alias. Lito stores the
logical path and canonical source for later selection by `install.lua`; the function does not make
the files compile or link inputs.

## Cargo external dependencies

`[external-dependencies.cargo.NAME]` requires:

- `source`: a package external source name;
- `package`: the exact Cargo workspace package name.

Optional fields are:

- `manifest-path`, a normal relative path below the external source, defaulting to `Cargo.toml`;
- `usage = "link" | "runtime"`, or an equivalent singleton array, defaulting to `link`;
- `features`, a unique list of Cargo feature names;
- `default-features`, defaulting to `true`;
- `profile`, the Cargo profile used as the inheritance base for Cargo-only policy;
- `pub`, defaulting to `false` for link usage and required to remain false for runtime usage;
- `condition`, evaluated in the consuming Lito package context.

Cargo features are sorted before they enter the request. Without `profile`, Lito debug and plain
families use Cargo `dev` as their inheritance base and release families use `release`. Lito creates
a generated config-only Cargo profile that inherits this base and overlays the consuming package's
effective typed optimization, debug info, LTO, assertion, and runtime strip settings. Explicit
`profile` changes only the inheritance base; it does not bypass these Lito-owned settings. Native
flags are parsed by Lito's compiler and linker owners and are never forwarded through `RUSTFLAGS`.
There is no manifest target override. For link usage, Lito discovers the package library target
and requires Cargo metadata to report `staticlib` among its crate types. For runtime usage, Lito
builds the package binary targets and publishes each emitted executable as a materialized external
asset set named after the Cargo binary target. Static libraries are not stripped by Cargo; final
native artifact stripping remains owned by Lito. Lito validates Cargo's reported host triple
against the effective native target.

`[workspace.external-dependencies.cargo.NAME]` owns `source`, `package`, and `manifest-path`. A
member reference sets `workspace = true` and owns `usage`, `features`, `default-features`, `profile`,
`pub`, and `condition`. The referenced external source must also be declared by the
workspace.

The Cargo workspace must already contain `Cargo.lock`. Lito never creates or updates it. Link usage
contributes only the discovered static library and its native link closure; headers, C++ wrappers,
and compile usage remain normal package usage. Runtime usage contributes no C++ compile or
link requirements. An `install.lua` recipe selects its binary asset sets through `external_assets`.

## Owner boundary

External source paths are resolved by the package or workspace that declares them. CMake, Cargo,
source-group, and include-directory consumers receive that resolved source; they do not reinterpret
the declaration relative to the root application.
