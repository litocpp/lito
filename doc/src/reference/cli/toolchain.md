# `toolchain`

Manage the LLVM tools that run on the build host. The same installation can compile native
code, build host plugins and cross-compile with a [target SDK](sdk.md).

```sh
lito toolchain llvm list
lito toolchain llvm install 22.1.8
lito toolchain llvm activate 22.1.8
```

`list` combines releases available for the current host with local installations. It works
offline and outside a project. Status is `available`, `installed`, `installed, unavailable`
or `invalid`.

`install` takes an exact release version. Lito verifies the archive size and SHA-256 digest,
certifies the tools and publishes the installation at `<LitoDataRoot>/llvm/<version>`.
A matching installation can be certified and reused from disk. Conflicting directories are
left intact. Select download and extraction tools through `[tools]` or `-c tools.<name>=...`.

`activate` sets the default for future Lito invocations. It leaves the shell PATH unchanged.
Pin a project with [`toolchain.llvm`](../config/keys.md#toolchainllvm) or select both
a compiler and a target SDK for one build.

```sh
lito build -c 'toolchain.llvm={version="22.1.8"}' \
  -c 'toolchain.sdk={kind="windows",version="10.0.26100.7705"}'
```

Clear the default or remove a version with the following commands.

```sh
lito toolchain llvm deactivate
lito toolchain llvm uninstall 22.1.8
```
