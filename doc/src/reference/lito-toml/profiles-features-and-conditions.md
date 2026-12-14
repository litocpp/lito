# Profiles, features, and conditions

## `[profile]`

The table contains the non-selectable `base` profile and selectable profile definitions.

The legacy `profile.exceptions` and `profile.rtti` boolean fields both default to `true`. They remain
accepted for compatibility but are deprecated; use `[profile.base]` instead. A legacy field and its
replacement cannot both be declared in one manifest.

## `[profile.base]`

`exceptions` and `rtti` are booleans and both default to `true`. `base` is the common root inherited
by `debug`, `release`, `relwithdebinfo`, `plain`, and all custom profiles. It cannot declare
`inherits`, serve as an explicit parent, or be selected with `--profile`.

`host-exceptions` is an optional boolean. It sets the C++ exception policy for host tools
and their dependencies across all profiles. A more specific profile can override it. When
the inheritance chain contains no override, the host follows the selected profile's
`exceptions` setting. The target keeps its own setting.

```toml
[profile.base]
exceptions = true
host-exceptions = false
rtti = false
```

`safety` is a boolean and defaults to `false`. A selectable profile can override the inherited value.

A selectable profile may fix `exceptions` and `rtti` individually. Otherwise `plain` treats
their inherited values as fallbacks that global C++ build inputs may override. An explicit
`host-exceptions` value fixes the host exception setting even for `plain`. Effective settings
participate in compiler, BMI, and artifact identities.

## `[profile.NAME]`

- `inherits` names a parent. It is required for custom profiles and forbidden for built-in `debug`,
  `release`, `relwithdebinfo`, and `plain`.
- `exceptions` and `rtti` are booleans inherited from the parent profile.
- `host-exceptions` overrides the host exception setting inherited from the parent profile.
  It can also be set in [`profile.base`](#profilebase).
- `safety` is a boolean inherited from the parent profile. It defaults to `false`.
- `opt-level` is integer `0`, `1`, `2`, or `3`, or string `"s"` or `"z"`.
- `debug` is boolean; integer `0`, `1`, or `2`; or `"none"`, `"line-directives-only"`,
  `"line-tables-only"`, `"limited"`, or `"full"`.
- `strip` is boolean or `"none"`, `"debuginfo"`, or `"symbols"`.
- `lto` is boolean or `"off"`, `"thin"`, or `"fat"`.
- `runpath` is an ordered array of absolute or `$ORIGIN` paths for installed ELF artifacts.

Boolean `debug = true` means full debug information. Boolean `strip = true` strips symbols. Boolean
`lto = true` means fat LTO.

When a profile omits `runpath`, it inherits the parent's value. An explicit array replaces the
inherited array, and `runpath = []` clears the installed ELF's runtime search path. Ordinary build
outputs use their build layout. Project configuration can override a named profile's install
paths. See [Install and resources](install-and-resources.md) and
[Configuration keys](../config/keys.md#profilename).

The built-in `plain` profile delegates exceptions, RTTI, optimization, debug information, strip,
LTO, and `NDEBUG`. Custom profiles may use `inherits = "plain"` and fix only selected fields. For
exceptions and RTTI, the values inherited from `base` remain the fallback when global C++ build
configuration or explicitly enabled `CXXFLAGS` do not provide an option. Other unspecified
delegated fields remain at the compiler default. This does not delegate other Lito-owned C/C++
contracts. Package usage can require exceptions and RTTI. The profile controls their compiler
flags. See [Usage and linking](usage-and-linking.md#c-exceptions-and-rtti).

The built-in defaults are described in
[Profiles, features, and conditions](../../guide/profiles-features-and-conditions.md).

For a CI or test build, enable the C++ safety checker in a named profile.

```toml
[profile.ci]
inherits = "debug"
safety = true
```

Run `lito test --profile ci` from the project. Lito selects the profile from the build root, which
is the workspace manifest for a workspace build. Dependencies build with the consuming project's
effective setting. An explicit [`build.safety`](../config/keys.md#build) setting overrides the profile.

Lito defines `LITO_COMPILER_EXTENSION=1` in the C++ compilation of targets used exclusively
by compiler extensions. These targets use the extension policy with exceptions and RTTI
disabled. Ordinary targets have no such definition. A package feature can be active in both
builds, so use this Lito-owned macro for implementation choices specific to the extension build.

## `[features.NAME]`

Feature names start with an ASCII letter or `_`, followed by letters, digits, `-`, or `_`.

`default` is a boolean and defaults to `false`.

`enables` is an optional array of feature requests.

- `feature` enables a declared feature of the same package.
- `dependency/feature` requests a feature through an active direct dependency, development
  dependency, or runtime dependency.

For example:

```toml
[features.waywallen]
enables = ["shared-cli/waywallen"]

[features.full]
enables = ["waywallen"]

[dependencies]
shared-cli = { version = "0.1" }
```

Local requests are expanded transitively before conditions are evaluated. An enabled feature
activates every local feature reachable from it, including around cycles. A cycle with no incoming
request and no initially enabled member stays disabled.

The dependency remains available with or without the package feature. Its `condition` still controls
whether the edge is active; forwarding never activates a disabled edge, even if another consumer
uses the same provider. Development requests apply only when development targets are selected.
Fixed dependency `features` and forwarded requests are unified across consumers. Forwarding can
continue through the provider's own feature declarations.

Runtime requests apply only when the consumer is being installed. Forwarding to a runtime package
does not make it a compile/link dependency or activate it during an ordinary build.

Normal/development C++/plugin/pmacro dependencies and runtime dependencies support forwarded
requests. Qualified entries must reference a declared direct dependency. Script and external
dependencies, `dep:`, and `?/feature` are not supported. Duplicate entries are rejected. A
requested provider feature must exist.

Lito derives the package-local macro as `LITO_FEAT_` plus the uppercased feature name with `-`
changed to `_`. Two features that normalize to the same macro are rejected.

Feature macro names are not configurable. The manifest parser and JSON Schema accept `default`
and `enables` in a feature declaration and derive the macro from the feature name.

Command-line `--features` accepts repeated arguments, comma-separated names, and quoted ASCII
whitespace-separated names. Empty separator items are ignored and repeated selectors are deduplicated.
A bare feature name matches every selected root declaring it; at least one must match.
`package/feature` selects a selected root's feature or a direct C++/plugin/pmacro or runtime
dependency's feature.
Dependency requests are applied only through active edges, including development edges only when
their targets are selected and runtime edges only when their consumer is installed. A qualifier does
not add roots, search transitive dependencies, or bypass dependency conditions. Unknown selectors
and malformed or repeated slashes are errors.
`dep:` and weak dependency `?/feature` syntax are not supported.

## `[[when]]`

Each conditional configuration requires:

- `condition`: a non-empty expression;
- `[when.usage]`: the same fields accepted by `[usage]`.

Conditions can use `true`, `false`, `feature.NAME`, `target.family`, and `target.os`, boolean `!`,
`&&`, `||`, parentheses, and equality/inequality comparisons where applicable. Target family/OS
values use the same vocabulary as `[package].target`. Conditional usage blocks containing only
`exceptions` and `rtti` fields can also use `build.compiler-extension`. Blocks containing only
`system-libraries` can use `build.exceptions` to match the declaring target's final C++ policy.

Active conditional usage is merged with unconditional usage. Exception and RTTI requirements are
additive. Conflicting definitions or scalar settings cause errors.

Target-local conditional source groups use the target `when` field documented under
[Targets and sources](targets-and-sources.md).

## Dependency condition environment

Package and external dependency conditions share the same context:

- `feature.NAME`: a declared package-local feature's final boolean value;
- `target.os`, `target.vendor`, `target.family`, `target.environment`, `target.arch`,
  `target.triple`: the effective target of the consuming package instance;
- `host.os`, `host.arch`: the build host;
- `build.cross`: whether that instance is cross-compiled;
- `profile.name`: the selected profile;
- `toolchain.compiler`, `toolchain.stdlib`, `toolchain.stdlib-runtime`: the resolved toolchain policy.

Normal and development package dependencies with only `usage = "link"` also accept
`build.link-stdlib`. This boolean uses the final link target's `link-stdlib` value, including
through static dependencies. Each shared library evaluates its private dependencies for its own
link. When a static library is selected as the root of a bare WebAssembly module, the
implicit module link uses `build.link-stdlib = false`. A binary that consumes the same archive
still evaluates the dependency using its own link settings. Package selection retains the
dependency and its feature requests if either boolean value matches. Both modes share the same
compiled library. Only matching edges contribute archives, system libraries and other transitive
inputs to each link.

```toml
[dependencies]
rstd-nostd = { workspace = true, usage = "link", condition = "!build.link-stdlib" }
```

Host and target instances can select different edges while sharing the existing package feature
union. A dependency providing a host tool is still selected using its consumer's environment.
Unknown keys and incompatible value types are errors when evaluated; boolean operators retain
short-circuit evaluation. Conditions cannot inspect another package's features or probe results.

Completed build products preserve these environment values for installation without rebuilding.
Products from older schema versions must be rebuilt before they can be reused.
