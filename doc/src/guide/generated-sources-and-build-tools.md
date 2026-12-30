# Generated sources and build tools

Generated inputs are owned by the package or workspace that declares the build script. Lito runs
that script before source discovery, then passes a typed generated tree into the normal build
pipeline. Consumers do not inspect a build-script directory or reconstruct generated paths.

## Build scripts

A fixed `build.lua` at a package or workspace root declares generation actions through Lito's Lua
API. Common operations include running a declared tool, configuring a text file, and embedding a
file into a C++ source.

Generated files live under the generated root for that owner. Reference them through a source group
or runtime resource rather than a path that escapes the package:

```toml
[source-groups.generated]
root = "generated"
sources = ["src/version.cpp"]

[lib]
name = "core"
module = "core"
archive = "core"
source-groups = ["generated"]
```

The complete build receives the generated tree directly. Source discovery, scan cache identity,
compile actions, and resource publication therefore share one generation result.

## Target preprocessor environment

`lito.target_preprocessor_environment(target)` returns the selected target's include directories,
`definitions`, `undefinitions`, compiler flavor, target triple, and `identity`. Package metadata uses
the same resolved macro values as source discovery and compilation: enabled features appear as
`LITO_FEAT_NAME=1` in `definitions`, disabled declared features appear in `undefinitions`, and
`LITO_PKG_VERSION` is a quoted definition. These values are local to the selected target's package.
Feature and version changes also change the projection identity.

```lua
local target = lito.target({ kind = "lib", name = "media" })
local environment = lito.target_preprocessor_environment(target)
local video = false
for _, definition in ipairs(environment.definitions) do
  if definition == "LITO_FEAT_VIDEO=1" then video = true end
end
if not video then return end
```

## Version comparisons

Both `build.lua` and `install.lua` expose version utilities through `lito` or `require("@lito")`:

```lua
assert(lito.version_compare("6.10.0", "6.9.0") == 1)
assert(lito.version_matches("6.8.3", ">=6.8.0, <7.0.0"))
```

`version_compare(left, right)` returns `-1`, `0`, or `1`. `version_matches(version, requirement)`
uses the same version requirements as package dependencies. Both use Lito's existing semantic
version parser, not lexical string comparison or CMake's version grammar. Versions require
`major.minor.patch`; a leading `v`, leading zeroes in numeric components, and build metadata
(`+...`) are rejected. Invalid versions or requirements raise a Lua error rather than returning
`false`. Prereleases compare below the corresponding stable version; range matching excludes
prereleases unless the requirement explicitly admits their base version.

## Staged Qt QML modules

The external `lito-qt` script package stages a module under `lito-qml/<URI as directories>` by default.
QML, Protobuf, and translation generation require a CMake Qt 6 dependency at version 6.8 or newer.
Its `qmldir`, QML files, resources, and generated `module.qmltypes` are target metadata that can be
selected by `install.lua`. Generator intermediates live in the sibling `<output>.build` directory.
Use returned output handles for generated C++ and resource inputs instead of their physical paths.

Declare it as a regular dependency; `builtin = "qt"` is no longer provided:

```toml
[dependencies]
lito-qt = "0.1.0"
```

To allow another process to load the staged module from disk:

```lua
local qt = require("@lito.qt")
local target = lito.target({ kind = "lib", name = "ui" })
qt.qml_module({
  target = target,
  qt = lito.external_dependency(target, "qt6"),
  uri = "Example.Ui",
  qml_files = { "qml/StatusDot.qml" },
  resources = { "qml/status.svg" },
  prefer_resources = false,
  plugin = "none",
})
```

`prefer_resources` defaults to `true`. Setting it to `false` omits `prefer` only from the staged
`qmldir`; the embedded resource version still prefers the module's resource URL. The return value's
`qmldir` refers to the staged copy and `resource_qmldir` to the embedded copy. Cache generation
continues to use the resource version.

The corresponding `install.lua` is:

```lua
lito.install({
  generated_files = {{
    target = { kind = "lib", name = "ui" },
    source = "lito-qml/Example/Ui",
    destination = "share/qml/Example/Ui",
  }},
})
```

Add the installed `share/qml` directory to the consumer's QML import path. `module.qmltypes` is
generated when `moc_files` are provided; it describes C++ types for tooling, but does not implement
or register them at runtime. A consuming process must provide any backend types required by the
QML files. Pure-QML modules do not need a `.qmltypes` file.

## Host build tools

`[build-tools.ALIAS]` declares an executable for the host, not the target. To use an installed tool:

```toml
[build-tools.glslang]
path = "glslangValidator"
```

The build script consumes the same `lito.tool("glslang")` handle as a downloaded tool.
Lito resolves the effective host PATH and includes the executable path and content in the action
cache identity. A local tool is a host prerequisite, not part of a source bundle.

Alternatively, declare a fixed downloaded tool. Each host
platform/architecture archive has an HTTPS URL and SHA-256 digest:

```toml
[build-tools.litobook]
version = "0.1.0"
executable = "litobook-linux-x86_64/bin/litobook"

[build-tools.litobook.archives.linux-x86_64]
url = "https://github.com/litocpp/litodoc/releases/download/v0.1.0/litobook-linux-x86_64.tar.gz"
sha256 = "29ebc2b57803df70c2dfe80936336ec1e15bead3adea50e1c4a2a22c745b77a0"
```

The alias is used by `build.lua`; the script does not discover an arbitrary executable from a
download directory. Host tool downloads participate in source acquisition and offline/source-bundle
policy.

## Bundling JavaScript with esbuild

Declare a host esbuild and the JavaScript packages in the same `lito.toml`. This example uses
a local esbuild. The downloaded host tool form also works.

```toml
[build-tools.esbuild]
path = "esbuild"

[npm-dependencies]
"highlight.js" = "11.12.0"
```

For a library named `web`, use the package handle in `build.lua` to bundle the application and
copy the license alongside it.

```lua
local target = lito.target({ kind = "lib", name = "web" })
local packages = lito.npm_dependencies(target)
local app = lito.run({
  tool = lito.tool("esbuild"),
  cwd = "src",
  npm = packages,
  inputs = { "app.ts", "highlight.ts" },
  args = { "app.ts", "--bundle", "--outfile=@OUTPUT@" },
  outputs = { "static/app.js" },
})
local license = lito.copy({
  input = packages.file("highlight.js", "LICENSE"),
  output = "static/highlight-LICENSE.txt",
})
```

In `src/highlight.ts` use imports such as `import core from "highlight.js/lib/core"`.
The `npm` field gives this action a private working directory. List all local inputs, including
imported files and any required configuration, relative to `cwd`. Lito stages them with their
relative paths and writes an action-local `.pnp.data.json`. For tools that require the manifest
path explicitly, pass an argument such as `"--pnp=@NPM_PNP@"` to `lito.run`. This marker requires
the `npm` field and expands to the absolute path of the action's manifest. Explicitly include any
`tsconfig.json` or `package.json` that supplies local aliases. A working-directory input named
`.pnp.data.json`, `.pnp.js` or `.pnp.cjs` would shadow the mapping and is rejected. This mode is
incompatible with `output_cwd`. The package handle belongs to the target's package.

esbuild 0.28.1 can read this mapping directly. It handles package exports, conditions and
subpaths without a Node.js runtime or a project `node_modules` directory. The entry script can import the
owner's direct packages. Each npm package can import its own declared dependencies and peers.
No top-level fallback is enabled. Changing package visibility or dependency edges invalidates
actions that use the mapping. `packages.file(name, path)` returns an input handle for a regular
file inside a direct dependency. Pass `app.outputs[1]` and `license.output` to downstream actions.

## Compiler plugin outputs

A build script can consume files produced while compiling a direct library dependency.
Declare the files in the producer's compiler plugin under
[`[plugin.outputs]`](../reference/lito-toml/targets-and-sources.md#pluginoutputs).
The consuming application selects the library package, plugin package and output name.

For example, an application depends on the library `widgets` and on a package
`binding-tools` with `usage = "tool"`. The library uses the plugin `widget-plugin`,
which declares an output named `components`.

```lua
local app = lito.target({ kind = "bin", name = "app" })
local units = lito.plugin_outputs(app, "widgets", "widget-plugin", "components")
local bindings = lito.run({
  tool = lito.host_tool(app, "binding-tools", "generate"),
  cwd = ".",
  inputs = { units },
  outputs = { "bindings.cppm", "widgets.d.ts" },
  args = { "@INPUT:1@", "@OUTPUT:1@", "@OUTPUT:2@" },
})
lito.target_add_generated_source(app, bindings.outputs[1])
lito.target_add_metadata(app, bindings.outputs[2])
```

`lito.plugin_outputs` returns a directory handle. Declare it in `inputs` and treat the
directory passed to the tool as read-only. It contains one file per selected compilation
unit for this output, with the declared extension. An attribute-only plugin may yield an
empty directory. The file names are opaque. Encode any required module, symbol and format
information in the files and order the records by their semantic keys in the generator.

The script declares this dependency before compilation. Lito builds the producer and the
required tools, assembles the directory from the current compilation graph, runs the
generator and scans downstream sources. Adding or removing a unit changes the input set.
A damaged compiler output is restored or rebuilt. If the resulting contents are unchanged,
the generator can still reuse its previous result.

Select a direct dependency of the given target. Transitive dependencies do not contribute
files automatically. The producer can depend on pmacro expansion or on sources from
an earlier generation action. For example, a tool can read declarations, generate a module
partition, then read plugin outputs from the compiled partition to generate the final bindings.
Declare the partition on a separate target and pass that target's outputs to the second action.
A generated source cannot feed back into the target supplying its inputs.
For convention-based discovery, import all output-producing modules from the producer's
entry module or declare them in its source list. Adding a selected output after the
generator has run fails the build. Ordinary dependencies can still gain modules from
downstream imports until their archives are needed by a host tool or the final link.
The existing restrictions on [host-tool generation](../reference/lito-toml/dependencies.md)
also apply to deferred sources. In particular, use a module source for generated C++.
Compiler outputs describe compiled units. Link-time selection of symbols still requires the
linked artifact.

## Generated directories

`lito.run` can declare a complete directory tree as one output. Pass its handle to a later
action through `inputs`; the producer runs before the consumer, even when the directory does
not exist during script evaluation:

```lua
local site = lito.run({
  tool = frontend,
  cwd = ".",
  args = { "--output", "@OUTPUT@" },
  inputs = { "frontend" },
  outputs = { { path = "site", directory = true } },
})
local packed = lito.run({
  tool = packer,
  cwd = ".",
  args = { "@INPUT:1@", "@OUTPUT@" },
  inputs = { site.outputs[1] },
  outputs = { "resources.bin" },
})
```

Ordinary directory inputs and generated directory handles are recursively content-tracked,
including names and empty directories. Symlinks and non-regular entries are rejected. A changed
tree replaces the previous tree, so deleted files do not survive publication. Outputs may not
overlap: do not also declare a file or another action's output beneath a declared directory.
Directory handles are not C++ source files and cannot select `depfile.output` or `output_cwd`.
Package host tools still cannot generate headers, including headers inside directory outputs.

`inputs` may be omitted for an action whose dependencies are declared through external
`input_roots` and a depfile. Tools must still declare every dependency they read.

## Tool dependency files

`lito.run` accepts a Make-style dependency file through `depfile`. A compiler that emits its
dependency file together with its output uses `depfile = { output = 2 }`, where `2` indexes
the declared `outputs` array.

A separate dependency-scanning action can instead pass its generated output to another action:

```lua
local compiled = lito.run({
  tool = compiler,
  cwd = ".",
  args = { "@INPUT:1@", "-o", "@OUTPUT@" },
  inputs = { "source.txt", scanned.outputs[1] },
  outputs = { "compiled.bin" },
  depfile = { input = 2, roots = { "include" } },
})
```

Exactly one of `input` and `output` is required. `input` is a one-based index into `inputs`
and must select a generated output handle. Its producer runs before the consuming action.
Relative dependency paths are resolved against the consuming action's `cwd`; input dependency
files cannot be combined with `output_cwd`. Optional `roots` extends the allowed dependency
directories beyond the package and generated roots, using the same rules as output dependency
files. Dependencies are content-tracked by the consuming action even when the dependency file's
list of paths does not change. The scanner must track its own dependencies as well.

`format` defaults to `"make"`, for compiler-generated Make dependency rules. It supports
multiple targets and rules, empty phony rules (`-MP`), comments, LF/CRLF continuations,
escaped spaces and `#`, and `$$` for a literal dollar sign. Backslashes before ordinary
characters are preserved; escaping follows compiler output rather than a full Make interpreter.
Continuations separate paths, and only prerequisites are tracked, not rule targets.
Variables, recipes and order-only prerequisites are not supported.

Use `format = "nmake"` for Clang's `-MV` output: double quotes protect paths containing
spaces or `#`, while backslashes and dollar signs remain literal. In `"make"` mode,
quotes are ordinary filename characters. Formats are never inferred from existing files.

Use `format = "dxc"` on both actions when consuming DXC's
`-M/-MF` output: DXC writes one raw path per continuation line without Make-style escaping.
The explicit format preserves spaces and backslashes instead of guessing from existing files.

## Generated versus external roots

`root = "generated"` selects the build-script result owned by this package. `external-source =
"NAME"` selects a prepared external source owned by the package manifest. These roots are mutually
exclusive; a caller should never guess which filesystem path backs either root.

See [build tools and external inputs](../reference/lito-toml/build-tools-and-external-inputs.md).
