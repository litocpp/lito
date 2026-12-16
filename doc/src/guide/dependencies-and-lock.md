# Dependencies and the lock file

`lito.toml` declares which packages you need. Lito resolves those requirements and records the
selected versions and sources in `lito.lock`.

## Add a registry package

Choose a package from the [Lito package registry](https://pkgs.litocpp.org/). For example,
run these commands in your package directory to add `licolor` and inspect the dependency tree.

```sh
lito add licolor
lito tree
```

`lito add` writes the dependency to `lito.toml`. To specify a version requirement, use
`lito add licolor@0.1.7` in place of `lito add licolor`. The package provides the `licolor`
module, so you can use `import licolor;` in your C++ sources.

Use [`lito fetch`](../reference/cli/update-lock-and-config.md#lito-fetch) to download
dependencies before building. Use [`lito update`](../reference/cli/update-lock-and-config.md#lito-update)
to refresh the lock file within the requirements in your manifest.

## Package dependencies

The dependency key must equal the provider package name:

```toml
[dependencies.geometry]
path = "../geometry"
```

Supported package sources are:

- `path`, resolved relative to the declaring manifest;
- `git`, optionally with exactly one of `branch`, `tag`, `rev`, or a full 40-digit `commit`;
- Registry `version`, optionally selecting a configured `registry`;
- `workspace = true`, which reuses the workspace declaration with the same name.

The dependency key is always the provider package name. Package aliases are not supported.

A C/C++ library dependency separates consumption from propagation:

- `usage` selects `compile`, `link`, or both. It accepts a scalar string or a non-empty unique
  string array and defaults to both facets;
- `pub` defaults to `false`; when true, the selected facets become part of the consuming library's
  public interface.

For example, `usage = "link", pub = true` propagates only the link interface. A private static
dependency still reaches the final linker as part of archive closure, while a shared library
boundary stops private implementation dependencies. Development dependencies may select usage but
remain private and are active for tests, benchmarks, and compile tests.
Runtime dependencies describe packages needed by installation/runtime handling and do not accept
compile feature requests.

Lito still reads the deprecated `visibility = "public" | "private" | "link"` field for existing
packages, but new manifests and generated output use only `pub` and `usage`. Legacy visibility
cannot be mixed with the new fields.

When a dependency provides a `[pmacro]` target, Lito builds and runs it on the host. Use the
provider package name in `lito.toml` and its public macro scope in C++. For example, the package
`rstd-macro` provides `rstd::Enum`. These dependencies accept source and feature fields but no
`pub` or `usage`. See [Procedural macros](procedural-macros.md) for a complete example.

## Features on dependencies

`features = ["name"]` requests provider features. `default-features = false` disables that
dependency edge's request for provider defaults. Features are resolved per package; a dependency's
`LITO_FEAT_*` macro does not leak into the consumer package.

## Lock lifecycle

Normal build-like commands create or update `lito.lock` when the resolved graph changes. Commit it
for reproducible applications and workspaces.

- `lito update` resolves the manifest and updates the lock without building targets.
- `--locked` requires the existing lock to match and refuses an update.
- `--offline` forbids network source acquisition but may update the lock from available inputs.
- `--frozen` combines `--locked` and `--offline`.
- repeated `--source-bundle DIRECTORY` adds read-only pre-populated sources for offline acquisition.

Registry packages keep the canonical Registry identity in `source`, while `name`, `version`, and
`checksum` identify the selected package release and archive bytes separately:

```toml
[[packages]]
name = "geometry"
version = "1.2.3"
source = "registry+https://registry.litocpp.org/"
checksum = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"
```

Registry package Index schema v1 stores every dependency as canonical `pub` plus an ordered usage
array. The former v1 dependency shape containing `visibility` is not accepted. Publishing uses
inspection protocol v5; a Registry service must advertise v5 support before a client with this
protocol is deployed, because v4 cannot represent public link-only dependencies and is not used as
a fallback.

The configured Index, blob, API, and mirror endpoints are transport details and are not written to
the lock. A normal build reuses its locked Registry releases and locally cached package Index
records without checking for newly published versions. If a cached Index is missing a still-applicable
locked version, an online build refreshes that package Index once. If the version is still missing,
resolution fails without replacing the lock with another compatible version. Changed dependency
requirements can invalidate a locked version and allow normal resolution to select a replacement.
If a manifest change cannot be resolved from the cache, an online build may refresh the Index.
Each package Index is refreshed at most once per resolution session. `lito update`
conditionally refreshes every package Index reached by resolution. `--locked` does not read the
Index at all; it may still download a missing archive by its locked checksum unless `--offline` is
also active.

Normal build and fetch may update the lock when dependency changes require it. `--locked` instead
rejects a missing or stale lock; it does not prohibit network access. `--offline` prohibits network
access, and `--frozen` combines both restrictions.

Offline resolution evaluates source availability before resolving network tools. A verified
archive file-cache entry can be extracted without `curl`, and a valid archive materialization
needs neither a downloader nor an extractor. Locked Git checkouts carry a Lito-owned receipt, so a
reusable checkout does not require Git merely to reinterpret Git's internal repository format.

`lito lock export --format flatpak-sources --output FILE` exports locked Git and archive inputs as
Flatpak source entries. Their destinations use the same versioned source-bundle layout consumed by
Lito, while `lito.lock` remains the only source identity index.

For a project that also has Rust inputs, add `--attach-cargo-lock FILE` explicitly. The export then
contains both Lito source-bundle entries and Cargo vendor entries, but the locks remain independent:
Cargo owns `Cargo.lock`, Lito owns `lito.lock`, and neither lock records the attachment. Lito does
not search for Cargo locks or attach one by default.

## Local package patches

Keep the Registry requirement in `lito.toml` and redirect selected packages locally through
config:

```toml
[patch.litocpp]
geometry = { path = "../geometry" }
geometry-codegen = { path = "../geometry" }
```

The outer key names the original Registry, and the inner keys identify the packages to replace.
Multiple entries may point at the same workspace root. Unlisted packages still resolve from the
Registry. The local package version must satisfy the original Registry requirement.

Git packages use the same package-specific shape:

```toml
[patch."https://github.com/example/geometry.git"]
geometry = { path = "../geometry" }
```

For a Git source whose complete package set should come from one local workspace, Lito also accepts
the source-wide form:

```toml
[patch."https://github.com/example/geometry.git"]
path = "../geometry"
```

This belongs in `.lito/config.toml` when it is a developer checkout override. `lito.toml` retains
the original requirement, but the matched package resolves as a Path source. Lito does not contact
a matched Git URL or require the patch directory to be a Git repository. Like an ordinary Path
dependency, the lock records neither the original source nor the machine-local path.

The patch config is therefore required whenever that local source should remain active. A normal
command can update the lock when a patch is enabled or removed; `--locked` rejects such a source
change. Local edits and uncommitted files participate directly in builds, just as they do for an
ordinary Path dependency.

See the [dependency reference](../reference/lito-toml/dependencies.md) and
[configuration keys](../reference/config/keys.md).
