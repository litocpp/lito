# Profiles, features, and conditions

Profiles choose code-generation policy. Features choose package capabilities. Conditions apply
usage or source groups for the selected target environment. They are separate inputs and remain in
the build and BMI identities when they affect compilation.

## Built-in profiles

`debug` has no optimization, full debug information, no stripping, and no LTO. It is the default
for build-oriented commands other than `install`. `release` uses optimization level 3, no debug
information, no stripping, and no LTO. It also defines `NDEBUG` and is the default for `install`.

`plain` delegates optimization, debug information, LTO, `NDEBUG`, link-time stripping, exceptions,
and RTTI to global build inputs. An unspecified code-generation field uses the compiler default:
Lito does not translate it to `-O0`, `-g0`, or `-fno-lto`. Exceptions and RTTI instead retain the
values inherited from `base` as fallbacks. `plain` does not delegate the language standard, target,
sysroot, standard library, BMI policy, or PIC.

Every selectable profile inherits exception and RTTI policy from the non-selectable `base` profile:

```toml
[profile.base]
exceptions = false
rtti = false
```

Set `host-exceptions` in `[profile.base]` to give host tools a common exception policy.
For example, a project can enable `exceptions` for the application and set
`host-exceptions = false` for its generators. A named profile can override this setting.

`base` cannot be selected or used as an explicit `inherits` target. A built-in or custom profile
may fix `exceptions` or `rtti`. Otherwise `plain` and profiles inheriting it allow global C++ build inputs
to override the inherited fallback; the effective result still applies consistently to the
complete build graph. The legacy `profile.exceptions` and `profile.rtti` spellings remain accepted
for this version but are deprecated.

Create a named profile by inheriting an existing one:

```toml
[profile.perf]
inherits = "release"
debug = "line-tables-only"
lto = "thin"
```

Built-in `debug`, `release`, `relwithdebinfo`, and `plain` inherit `base`. They may be customized
directly but cannot declare `inherits`.
Every other profile must inherit another profile, and inheritance cycles are rejected. A packaging
profile can keep selected fields fixed while delegating the others:

```toml
[profile.packaging]
inherits = "plain"
lto = "thin"
```

## Project build options

Profiles own fixed optimization, debug information, stripping, LTO, exceptions, and RTTI settings.
Project config can provide fields delegated by `plain` without moving that policy into package
manifests:

```toml
[build]
options = ["-DPROJECT_CPP=1"]
linker-options = ["-Wl,--as-needed"]

[build.c]
options = ["-DPROJECT_C=1"]
```

Lito keeps C, C++, and link options in separate domains. It parses them before planning, rejects an
attempt to override profile- or toolchain-owned settings, and includes relevant options in cache and
compatibility identities. Use `--use-env-flags` to append `CFLAGS`, `CXXFLAGS`, and `LDFLAGS` for
one invocation; ambient values are otherwise ignored. With `plain`, these inputs can provide the
delegated code-generation fields:

```sh
CFLAGS="-O2 -g -fexceptions" CXXFLAGS="-O2 -g -fexceptions -frtti" \
  LDFLAGS="-Wl,-z,relro" \
  lito --use-env-flags build --profile plain
```

For `debug`, `release`, or a field explicitly fixed by a `plain`-derived profile, an equal typed
value is normalized and a different value remains an error. C `-fexceptions` is a C code-generation
option and does not modify the C++ exception policy. Package `usage.options` cannot provide
delegated profile fields.

## Package features

Declare features in a package:

```toml
[features.tracing]
default = false
```

Enable them with `--features tracing`; repeat the option or separate names with commas or quoted
whitespace. A bare name enables that feature only on selected root packages declaring it. It is an
error if none of the selected roots declares the requested feature.

Use `--features media/tracing` to select one root package's feature, or to request a feature of a
direct dependency of a selected root. This does not select additional roots or search arbitrary
transitive dependencies. Dependency requests apply only through active edges; an inactive condition
or an unused development dependency stays inactive. Requests for a shared dependency are unified
with its manifest feature requests.

```sh
lito build -p player -p media --features media/tracing
lito build --features luato/vendored
```

The second command requires `luato` to be a direct dependency of a selected root. Disable all root
default features with `--no-default-features`; this does not disable defaults requested by dependencies.

Use `enables` to combine local features and forward requests to dependencies:

```toml
[features.tracing]
enables = ["media/tracing"]

[features.full]
enables = ["tracing"]

[dependencies]
media = { version = "0.1" }
```

Now `--features full` enables the local `tracing` feature, which requests `media`'s `tracing` feature.
Lito expands local requests before it evaluates dependency conditions. The same expansion and
forwarding occur when a feature is enabled by defaults, configuration, or another dependency.
Dependency conditions and development target selection determine which requests are forwarded.
Lito unifies requests from active consumers.
Runtime dependencies accept the same feature requests, including `enables` forwarding and qualified
CLI selectors, but contribute them only when their consumer is being installed.

To persist package-specific preferences, use project configuration rather than manifest feature
declarations:

```toml
# lito-config.toml or .lito/config.toml
[packages.luato]
features = ["vendored"]
```

Unlike CLI selectors, these requests also reach active transitive dependencies. They never activate
an otherwise inactive package and are ignored when the package is not used. Manifest, CLI, and
configured requests are unified. Clear only the configured request for an invocation with
`-c 'packages.luato.features=[]'`; `--no-config` skips the local file but still loads shared config.

For each declared feature, Lito owns a package-local integer macro. The default spelling uppercases
the feature, changes `-` to `_`, and prefixes `LITO_FEAT_`, so `fast-path` becomes
`LITO_FEAT_FAST_PATH`. Its value is available while preprocessing that package and does not escape
across module/package boundaries.

`LITO_PKG_VERSION` similarly expands to the current package version when a preprocessor expression
queries it. Lito records these semantic macro queries during scanning and passes matching values to
the compiler.

## Conditional usage

Use `[[when]]` to add usage requirements after a condition evaluates true:

```toml
[[when]]
condition = 'target.os == "linux" && feature.tracing'

[when.usage]
private-definitions = ["HAVE_LINUX_TRACING=1"]
system-libraries = ["dl"]
```

Conditions support booleans, feature names, and target family/OS comparisons. Conflicting settings
from multiple active conditions are diagnosed with both declaration sources.

Targets may instead use their `when` array to add named `source-groups`. See the exact
[profile, feature, and condition fields](../reference/lito-toml/profiles-features-and-conditions.md).
