# Command-line Reference

## Invocation

```text
lito [GLOBAL OPTIONS] COMMAND [COMMAND OPTIONS] [ARGUMENTS]
```

Lito requires a subcommand. `-h/--help` prints generated help; `-V/--version` prints the installed
package version.

## Global options

`-C DIRECTORY` changes the effective working directory before manifest discovery. It defaults to
`.`.

`--no-config` ignores `.lito/config.toml` but still reads `lito-config.toml`.

`-c/--config KEY=VALUE` overrides one config value for the invocation and may be repeated.

`--use-env-flags` appends ambient `CFLAGS`, `CXXFLAGS`, and `LDFLAGS` to the C, C++, and link option
domains. It is valid for `build`, `run`, `install`, `test`, `bench`, `doc`, `lint`, `scan`, `fetch`, `tree`,
and `pack --recipe` when building. The variables are otherwise ignored.

Toolchain values are configuration keys rather than dedicated CLI options. Override one invocation
with `-c toolchain.cxx=/opt/llvm/bin/clang++` or persist the value in a config file.

The `config` subcommand cannot be combined with `--no-config` or `--config`; it reads or mutates the
persisted local config directly.

## Commands

- `init [DIRECTORY] [--name NAME]` creates a binary package in a new or empty directory. The
  package name defaults to the directory name.
- `add PACKAGE[@REQUIREMENT] [--registry NAME]` adds a Registry dependency to `lito.toml`.
- [`publish` and Registry source archives](#publishing-with-provenance)
- [`build`, `run --example`, `install`, and `pack --recipe`](build-and-install.md)
- [`clean`, `cache stats` and `cache prune`](build-and-install.md#build-cache)
- [`test` and `bench`](test-and-bench.md)
- [`doc`, `lint`, `scan`, and `format`](doc-scan-and-format.md)
- [`update`, `lock`, and `config`](update-lock-and-config.md)
- [`tree`](tree.md)
- [`toolchain`](toolchain.md)
- [`sdk`](sdk.md)

Lito reports errors as a cause chain on stderr and returns a non-zero exit status. Commands that
emit JSON or config values reserve stdout for that result.

## Publishing with provenance

Use `lito pack` to produce the Registry archive. Generate a GitHub Actions SLSA v1
attestation for that file and pass the resulting Sigstore JSON bundle to the publisher.
Keep both files outside the package sources.

```sh
lito pack --output ../package.tar.zst
# Attest ../package.tar.zst in the build workflow.
lito publish --archive ../package.tar.zst --provenance ../package.sigstore.json
```

Use the same `--package` and `--registry` selections for both commands. With
`--archive`, Lito checks the existing archive against the selected package name and version
and uploads its bytes. Without it, Lito packs the current sources. Paths are relative to
the effective working directory. The Registry checks the signed SHA-256 against the
archive. A changed archive needs a new attestation.

Provenance is optional. The publish credential is still required. The Registry exposes
the entire submitted bundle publicly once the release is visible. Supply only a public
Sigstore bundle. A verified workflow identity identifies the signer of the build statement.
Check that its repository and workflow are the ones you trust for the package.

## Trusted publishing from GitHub Actions

Publish the first version with a Registry key. On the Registry website, open
**Your packages → Packages → Trusted publishing** as an owner. Enable both keys
and GitHub Actions while migrating. Enter the public repository (for example,
`team/sample`), the caller workflow filename (`publish.yml`) and optionally an
environment. Protect the release tags and environment in GitHub before enabling
the workflow. A job with permission to create an accepted tag can run the workflow
from that tag.

On a GitHub-hosted runner, use a release event or tag push. Grant the job
`id-token: write` and omit the Registry key. Lito uses the configured key if one
is present. Otherwise it requests a GitHub OIDC identity for the built-in Litocpp
Registry and exchanges it for a ten-minute credential scoped to the package and
archive digest. Each publish requests its own identity. The package manifest needs
no credentials or new metadata.

For a direct workflow, leave the reusable workflow field empty. For a reusable
workflow, enter its complete path and pinned 40-character commit SHA, matching the
caller's `uses` line. For example, replace both placeholders below with a published
workflow revision and a Lito release that supports Trusted Publishing.

```yaml
name: Publish
on:
  release:
    types: [published]
permissions:
  contents: read
  id-token: write
  attestations: write
jobs:
  publish:
    uses: hypengw/lito-action/.github/workflows/publish.yml@<commit-sha>
    with:
      lito-version: <release-tag>
      environment: release
```

The reusable workflow packs and attests one archive. Supply the optional `package`
input to select a workspace member. The environment defaults to `release`.
Once the workflow succeeds, select **GitHub Actions only** to disable key-based
uploads. **Require verified provenance** applies to all publishing methods. When
publishing via OIDC the proof must match the same repository, revision, workflow
and run attempt. A direct workflow using only `lito publish` supplies no proof.
