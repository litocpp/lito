# Usage and linking

`[usage]` declares package compile and link requirements. `[[when]].usage` accepts the same fields.

## C++ exceptions and RTTI

`exceptions = true` and `rtti = true` require the corresponding C++ capabilities. The selected
build profile still controls the compiler flags. Lito checks each selected target after resolving
its compiler policy and reports unmet requirements before scanning its sources.

Omit either field when the package has no requirement for it. An explicit `false` has the same
effect as omission and emits a warning, including in an inactive conditional declaration. Matching
conditional requirements are additive.

Use `build.compiler-extension` in a conditional usage block containing only `exceptions` and
`rtti` fields. It is true for targets built for a compiler extension. Ordinary host tools follow
the same rules as other ordinary targets. A target serving both roles must meet the requirements
for both roles.

```toml
[[when]]
condition = "feature.unwind && !build.compiler-extension"

[when.usage]
exceptions = true
```

## Include directories

`public-include-directories` and `private-include-directories` are arrays. Each entry is one of:

- a relative string path, based at the package source root;
- `{ path = "...", root = "package" }`;
- `{ path = "...", root = "generated" }`;
- `{ path = "...", external-source = "NAME" }`.

Public include directories require a library target because they must have a public consumer.
Private directories apply only while compiling the package.

## Definitions

`public-definitions` and `private-definitions` are arrays of compiler definition strings. Public
definitions propagate through public usage; private definitions do not.

Lito owns profile and package metadata macros. A manifest cannot override settings such as
`NDEBUG`, exception/RTTI state, `LITO_PKG_VERSION`, or `LITO_FEAT_*` through raw definitions.

## Compiler and linker options

`options` is an array of compiler options local to the package. Lito parses the array in the
language selected by `[package].standard`, so C packages retain C vendor options without exposing
them to C++ targets, and vice versa. Known options enter typed compatibility domains. Conflicting
standard library, threading, language-standard, exception, RTTI, visibility, LTO, and other owned
settings are diagnosed.

For example, a package can opt into [Clang's vector math libraries](../config/keys.md#build)
on Linux targets that provide libmvec. Enable the `vector` feature only for those targets.

```toml
[features.vector]
default = false

[[when]]
condition = 'target.os == "linux" && feature.vector'

[when.usage]
options = ["-fveclib=libmvec"]
```

`linker-options` is an array applied to the package's own link actions. It is not a public usage
requirement and is never copied to a consuming target. A package without a shared library, binary,
test, or benchmark cannot declare linker options.

Use `[lib].linker-options` or `[[cdylib]].linker-options` when an option belongs only to one shared
library link action, such as an ELF symbol version script. Package `[usage].linker-options` applies
to every link action owned by the package.

A shared library is a native link boundary. Its private and link-only dependencies are consumed
while producing the shared object, but their link arguments and typed link requirements are not
replayed when another target links that shared object. Dependencies declared public remain part of
the shared library's explicit consumer interface. Static libraries retain their native link closure
because the final linker must resolve archive members.

Raw `-pthread` is not accepted as a substitute for `threads`.

Lito normalizes supported linker runtime-search forms, including common `-Wl,-rpath,...`,
`-Wl,--as-needed,-rpath,...`, `-Wl,--rpath=...`, and `-Xlinker` forms, into typed requirements
for ELF output. In ordinary builds, Lito derives `$ORIGIN` paths from the locations of shared
libraries it builds and links into the current target. These paths precede the other runtime
search requirements, with the first occurrence of each path retained.

Lito emits ELF `RUNPATH` with new dynamic tags. `--disable-new-dtags` requests legacy
`DT_RPATH` and is rejected for ELF links. Installation selects its runtime search paths using the
profile and recipe. See [Install and resources](install-and-resources.md).

Project-wide compiler and linker arguments belong to config `[build]`, where C, C++, and link
inputs are separate. They do not turn package-private `options` into public usage requirements.

## Threads

`threads` is a boolean. It selects the platform threading compile/link policy as one typed setting,
so a provider and consumer cannot silently use incompatible models.

## System libraries

`system-libraries` is an array of logical operating-system or SDK library names. Entries are
non-empty names such as `dl` or `user32`; they cannot be paths, `-l` options, whitespace-containing
arguments, or colon-qualified values.

In a conditional usage block containing only `system-libraries`, `build.exceptions` tests whether
the declaring target is compiled with C++ exceptions. It is false for C targets and for compiler
extensions with exceptions disabled. The selected system libraries follow the existing link
requirements of that target, including through static archives.

```toml
[[when]]
condition = 'target.os == "linux" && build.exceptions'

[when.usage]
system-libraries = ["c++abi", "unwind"]
```

## Visibility and standard library linking

Lito builds with hidden symbol visibility by default and derives exported behavior from module/API
definitions and explicit compiler policy.

Runnable target `link-stdlib` defaults to `true`. Set it to `false` only when the target owns a
freestanding/no-standard-library link closure. On Microsoft ABI targets, disabling standard library
linking also suppresses MSVC STL and libc++ default library directives from COFF inputs. The
configured C runtime and VCRuntime remain available. See [Configuration keys](../config/keys.md) to select
the toolchain standard library outside the manifest.
