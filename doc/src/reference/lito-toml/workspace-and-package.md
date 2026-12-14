# Workspace and package fields

## `[workspace]`

`name` is required and must be a non-empty string. It names the workspace in diagnostics and
generated documentation.

`members` is required and is a non-empty array of unique relative package/workspace directories.

`default-members` is an optional non-empty array of member paths selected when no package is named.
Every default member must belong to `members`.

`package` is an optional table of values inherited by member packages:

- `version` is a non-empty string;
- `license` is a non-empty string;
- `authors` is a non-empty array of unique, non-empty strings.

`dependencies`, `external-dependencies`, and `external-sources` contain declarations members may
reference with `workspace = true`. Their nested fields are documented in
[Dependencies](dependencies.md) and
[Build tools and external inputs](build-tools-and-external-inputs.md).

Example:

```toml
[workspace]
name = "graphics"
members = ["core", "viewer"]
default-members = ["viewer"]

[workspace.package]
version = "1.0.0"
license = "MIT OR Apache-2.0"
authors = ["Example Authors <authors@example.com>"]
```

## `[package]`

`name` is required. It contains only ASCII letters, digits, `-`, or `_`. It is the package identity;
dependency table keys must match it.

`version` is a non-empty string or `{ workspace = true }`. A production package containing a
library, binary, or benchmark must resolve a version. A test-only or compile-test-only package may
omit it. A package discovered through `install.lua` must also resolve a version, including when it
has no compile target.

Use `lito-version = "0.8.17"` to require that version of Lito or a newer one. The
field accepts a single semantic version with major, minor, and patch components.
Lito checks this lower bound when loading the package manifest, including manifests
of dependencies. It preserves the field in the published manifest. Omit it to leave
the minimum unspecified. This setting applies to all packages, including compiler
plugins and procedural macro providers.

`license` is a non-empty string or `{ workspace = true }`.

`authors` is a non-empty array of unique, non-empty strings or `{ workspace = true }`. Each entry
may contain a name, an email address, or both; Lito preserves the declared text as package metadata.

`source-root` is an optional relative base for package sources and usage paths. The resolved root
must contain the package directory. Without it, paths are based at the package manifest directory.

`standard` selects both the package language and its minimum language standard:

- `c99`, `c11`, `c17`, or `c23` selects C;
- `c++20`, `c++23`, or `c++26` selects C++.

A package with compile targets defaults to `c++20` when `standard` is omitted. An install-only
package without a compile target must omit `standard`. C++17 and earlier are not supported.

There are no separate `language` or `minimum-standard` fields; both legacy keys are rejected as
unknown manifest fields.

Selected dependency closures resolve an effective minimum per language. A C++ package may consume
a C package; a C package cannot depend on a C++ package.

`target` is an optional host/target predicate. It accepts `family`, `os`, `not-family`, and `not-os`.
Each field is either one string or an array. Families are `unix`, `windows`, and `unknown`. Operating
systems are `linux`, `windows`, `macos`, `android`, `freebsd`, `netbsd`, `openbsd`, and `unknown`.

Example:

```toml
[package]
name = "geometry"
version.workspace = true
license.workspace = true
authors.workspace = true
standard = "c++23"
target = { family = "unix", not-os = "android" }
```

## `[package.attribute-prefix]`

A registry package owns its exact package name as an attribute scope when the name is a valid
[plugin attribute scope](targets-and-sources.md#plugin). The owner can grant other plugin
packages in the same registry permission to declare attributes in that scope.

```toml
[package]
name = "ui"
version = "1.0.0"

[package.attribute-prefix]
allow = ["component-plugin", "ui-preview"]
```

The `ui` package can now authorize `component-plugin` to declare `ui::compose` in its
[plugin attributes](targets-and-sources.md#pluginattributes). Each full attribute name
belongs to one plugin package. Later versions of the same plugin can reuse it.

If the table is present, `allow` must contain unique registry package names and must exclude
the owner itself. The registry applies the list when the owner publishes a release. Omitting
the table preserves the current grants. An explicit `allow = []` revokes all grants for
future releases. Previously published releases and the assignment of full names are retained.

Publish the scope owner's grant before publishing a plugin that uses it. An existing
recipient is identified by its package in the same registry. If the recipient does not
exist yet, the owner who granted permission must also own and publish the recipient
to activate the grant. A matching author string or a similar package name grants no access.
A recipient cannot pass the grant to another plugin.

A grant adds no build dependency. Local builds and scans do not consult the registry for
permission. The registry checks grants and attribute ownership during publication.

## `[profile]`

Package and workspace manifests may both declare project profile policy. See
[Profiles, features, and conditions](profiles-features-and-conditions.md).

Dependency conditions belong to member references, not shared workspace definitions:

```toml
# Workspace manifest
[workspace.dependencies]
image-codec = "0.1"

# Member manifest
[dependencies]
image-codec = { workspace = true, condition = "feature.image" }
```

The member declares the `image` feature. The condition is evaluated in that member's environment.
This applies to normal, development, and runtime references; `workspace.dependencies` rejects
`condition`. Existing source inheritance and member feature-request rules are unchanged.
