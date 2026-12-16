"""Check that fetch evaluates transitive dependencies on the consuming platform."""

import argparse
from pathlib import Path
import subprocess
import sys
import tempfile


def check(root, lito):
    def package(name, target, dependencies=""):
        directory = root / name
        directory.mkdir()
        (directory / "lito.toml").write_text(f"""[package]
name = "{name}"
version = "0.1.0"

{target}

[dependencies]
{dependencies}
""", encoding="utf-8")

    def fetch(directory, *args, error=None):
        result = subprocess.run([lito, "fetch", "--offline", *args], cwd=root / directory,
                                text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                timeout=30)
        if error is None:
            assert result.returncode == 0, result.stdout
        else:
            assert result.returncode != 0 and error in result.stdout, result.stdout

    def binary(name):
        return f"""[[bin]]
name = "{name}"
sources = ["main.cpp"]
link-stdlib = false"""

    def library(name):
        return f"""[lib]
module = "{name}"
sources = ["lib.cppm"]"""

    package("app", binary("app"), 'generator = { path = "../generator", usage = "tool" }')
    package("generator", binary("generator") + "\nhost-tool = true",
            'support = { path = "../support", usage = "link", condition = "!build.link-stdlib" }')
    package("support", library("support"), """
runtime = { path = "../runtime", condition = 'target.triple == "wasm32-unknown-unknown"' }
""")
    # The invalid key is evaluated only when the Wasm runtime is selected.
    package("runtime", library("runtime"), 'leaf = { path = "../leaf", condition = "wasm.probe" }')
    package("leaf", library("leaf"))

    wasm = ["-c", 'toolchain.os="unknown"', "-c", 'toolchain.arch="wasm32"',
            "-c", 'toolchain.stdlib="libc++"']
    fetch("app")
    fetch("app", *wasm)
    fetch("support", *wasm, error="unknown condition key 'wasm.probe'")

    package("cargoapp", library("cargoapp") + """
[features.rust]
default = false
[external-sources.rust]
path = "rust"
[external-dependencies.cargo.ffi]
source = "rust"
package = "native-ffi"
condition = "feature.rust"
""")
    (root / "cargoapp/rust").mkdir()
    fetch("cargoapp")

    # A deliberately unavailable archive makes host selection observable offline.
    other_host = "linux-x86_64" if sys.platform == "win32" else "windows-x86_64"
    package("archiver", binary("archiver") + f"""
host-tool = true
[build-tools.codegen]
version = "1.0"
executable = "bin/codegen"
condition = "!build.cross"
[build-tools.codegen.archives.{other_host}]
url = "https://example.invalid/codegen.tar.gz"
sha256 = "{'a' * 64}"
""")
    package("toolapp", library("toolapp"), 'archiver = { path = "../archiver", usage = "tool" }')
    fetch("toolapp", *wasm, error="build-tool 'codegen' has no archive for host")

    package("hybrid", library("hybrid") + "\n" + binary("generate") + f"""
host-tool = true
[external-sources.native.archives.wasm32]
archive = "https://example.invalid/native.tar.gz"
sha256 = "{'b' * 64}"
[external-dependencies.cmake.native]
package = "Native"
source = "native"
targets = [{{ name = "Native::Native" }}]
condition = "!build.cross"
""")
    package("targetapp", library("targetapp"), 'hybrid = { path = "../hybrid", usage = "link" }')
    package("dualapp", library("dualapp"),
            'hybrid = { path = "../hybrid", usage = ["compile", "link", "tool"] }')
    fetch("targetapp", *wasm)
    fetch("dualapp", *wasm, error="external source 'hybrid:native' has no archive for architecture")
    fetch("dualapp", *wasm, "-c", 'tools.cmake.overrides.Native.source="installed"')

    package("overrides", library("overrides") + """
[external-dependencies.cmake.target]
package = "TargetOnly"
targets = [{ name = "TargetOnly::TargetOnly" }]
condition = "build.cross"
""", 'generator = { path = "../generator", usage = "tool" }')
    fetch("overrides", *wasm, "-c", 'tools.cmake.overrides.TargetOnly.source="installed"')


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--lito", required=True, type=Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="lito-fetch-conditions-") as work:
        check(Path(work), args.lito.resolve())
