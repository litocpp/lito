"""Exercise npm packages, PnP isolation and incremental esbuild actions offline."""

import argparse
import base64
from concurrent.futures import ThreadPoolExecutor
import gzip
import hashlib
import io
import json
import os
from pathlib import Path
import shutil
import subprocess
import tarfile
import tempfile


SCRIPT = '''local target = lito.target({kind="bin", name="app"})
local packages = lito.npm_dependencies(target)
local esbuild = lito.tool("esbuild")
lito.copy({input=packages.file("@example/sample", "LICENSE"), output="license.txt"})
lito.run({tool=esbuild, cwd="web", npm=packages,
  inputs={"app.ts", "local"}, outputs={"bundle.js"},
  args={"@INPUT:1@", "--bundle", "--outfile=@OUTPUT@"}})
lito.run({tool=esbuild, cwd="web", inputs={"plain.js"}, outputs={"plain.js"},
  args={"plain.js", "--bundle", "--outfile=@OUTPUT@"}})
'''


def archive(version, extra=None, *, name="@example/sample", fields=None, entry=None):
    manifest = {"name": name, "version": version, "exports": {
        ".": {"import": "./entry.mjs", "require": "./entry.cjs"},
        "./other": "./other.mjs",
    }}
    manifest.update(fields or {})
    files = {
        "package.json": json.dumps(manifest),
        "LICENSE": f"License {version}\n",
        "entry.mjs": entry or f'export default "esm-{version}"',
        "entry.cjs": f'module.exports = "cjs-{version}"',
        "other.mjs": 'export default "package-subpath"',
    }
    buf = io.BytesIO()
    with tarfile.open(fileobj=buf, mode="w", format=tarfile.USTAR_FORMAT) as tar:
        if extra is not None:
            tar.addfile(extra)
        for name, content in files.items():
            entry = tarfile.TarInfo("package/" + name)
            data = content.encode()
            entry.size = len(data)
            tar.addfile(entry, io.BytesIO(data))
    return gzip.compress(buf.getvalue(), mtime=0)


def check(root, args):
    project = root / "project"
    bundle = root / "bundle"
    generated = project / "build/release/generated/app"
    env = dict(os.environ, XDG_DATA_HOME=str(root / "data"),
               XDG_CONFIG_HOME=str(root / "config"), XDG_CACHE_HOME=str(root / "cache"))

    def write(name, text):
        path = project / name
        path.parent.mkdir(exist_ok=True, parents=True)
        path.write_text(text, encoding="utf-8")

    def store(data):
        digest = hashlib.sha512(data)
        integrity = base64.b64encode(digest.digest()).decode()
        path = bundle / "v1/npm/sha512" / f"{digest.hexdigest()}.tgz"
        path.parent.mkdir(exist_ok=True, parents=True)
        path.write_bytes(data)
        return "sha512-" + integrity

    def pin(version, data=None):
        integrity = store(archive(version) if data is None else data)
        write("lito.toml", f'''[package]
name = "app"
version = "0.1.0"

[[bin]]
name = "app"
sources = ["main.cpp"]
link-stdlib = false

[build-tools.esbuild]
path = {json.dumps(str(args.esbuild.resolve()))}

[npm-dependencies]
"@example/sample" = "{version}"
''')
        write("lito.lock", f'''version = 1

[[packages]]
name = "app"
version = "0.1.0"

[[packages.npm]]
name = "@example/sample"
version = "{version}"
url = "https://registry.npmjs.org/@example/sample/-/sample-{version}.tgz"
integrity = "{integrity}"
''')

    def build(error=None, *, cwd=project):
        result = subprocess.run([args.lito.resolve(), "build", "--profile", "release", "--frozen", "--verbose",
                                 "--source-bundle", bundle], cwd=cwd, env=env, text=True,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=90)
        if error is None:
            assert result.returncode == 0, result.stdout
        else:
            assert result.returncode != 0 and error in result.stdout, result.stdout
        return result.stdout

    def verify(version):
        output = (generated / "bundle.js").read_text()
        assert f"esm-{version}" in output and f"cjs-{version}" in output, output
        assert "package-subpath" in output and "from-local" in output, output
        assert "explicit-path" in output and "explicit-browser" in output, output
        assert "ambient" not in output, output
        assert (generated / "license.txt").read_text() == f"License {version}\n"
        assert not (project / ".pnp.data.json").exists()
        assert not (project / "web/.pnp.data.json").exists()

    write(".lito/config.toml", f'[environment]\nappend-path = [{json.dumps(args.llvm)}]\n')
    write("main.cpp", "int main() { return 0; }\n")
    write("build.lua", SCRIPT)
    # Undeclared ancestor aliases take precedence over PnP in esbuild.
    write("ambient.js", 'export default "ambient"')
    write("tsconfig.json", json.dumps({"compilerOptions": {
        "paths": {"@example/sample": ["./ambient.js"]},
    }}))
    write("package.json", json.dumps({"browser": {"@example/sample/other": "./ambient.js"}}))
    # The declared subtree can supply its own aliases but cannot replace the active PnP map.
    write("web/local/.pnp.data.json", "{}")
    write("web/local/node_modules/ambient/index.js", 'export default "ambient"')
    write("web/local/tsconfig.json", json.dumps({"compilerOptions": {
        "paths": {"local-path": ["./path.ts"]},
    }}))
    write("web/local/package.json", json.dumps({"browser": {"local-browser": "./browser.js"}}))
    write("web/local/path.ts", 'export default "explicit-path"')
    write("web/local/browser.js", 'export default "explicit-browser"')
    write("web/local/lib.ts", '''import path from "local-path"
import browser from "local-browser"
export const local = ["from-local", path, browser]
''')
    write("web/app.ts", '''import sample from "@example/sample"
import other from "@example/sample/other"
import { local } from "./local/lib"
console.log(sample, other, require("@example/sample"), local)
''')
    write("web/plain.js", 'console.log("plain")')
    write("node_modules/@example/sample/index.js", 'export default "ambient"')
    write("node_modules/ambient/index.js", 'export default "ambient"')
    pin("1.0.0")
    second = root / "second"
    shutil.copytree(project, second)
    with ThreadPoolExecutor(max_workers=2) as executor:
        other = executor.submit(build, cwd=second)
        build()
        other.result()
    cache = root / "data/lito/archives"
    assert len(list(cache.glob("sha512/*/source"))) == 1
    assert len(list(cache.glob("trees/*/contents/complete"))) == 1
    license_file = next(cache.glob("trees/*/contents/package/LICENSE"))
    license_file.chmod(0o644)
    license_file.write_text("corrupt")
    build()
    assert license_file.read_text() == "License 1.0.0\n"
    verify("1.0.0")
    assert "[build-tool-run]" not in build()
    explicit = '''lito.run({tool=esbuild, cwd="web", npm=packages,
  inputs={"plain.js"}, outputs={"mapping.js"},
  args={"@NPM_PNP@", "--bundle", "--format=esm", "--outfile=@OUTPUT@"}})
'''
    write("build.lua", SCRIPT + explicit)
    build()
    mapping = (generated / "mapping.js").read_text()
    assert "packageRegistryData" in mapping and "@example/sample" in mapping
    write("build.lua", SCRIPT + explicit.replace(", npm=packages", ""))
    build("@NPM_PNP@ requires an npm dependency set")
    write("build.lua", SCRIPT)
    pin("1.0.1")
    updated = build()
    verify("1.0.1")
    assert any("[build-tool-run-reuse]" in line and "plain.js" in line
               for line in updated.splitlines()), updated
    for name in (".pnp.data.json", ".pnp.cjs", ".pnp.js"):
        write(f"web/{name}", "{}")
        write("build.lua", SCRIPT.replace('"app.ts", "local"', f'"app.ts", "local", "{name}"'))
        build("shadows the generated PnP manifest")
        original = project / "web" / name
        assert original.read_text() == "{}"
        original.unlink()
    write("build.lua", SCRIPT)
    write("web/local/lib.ts", 'import value from "ambient"; export const local = value')
    build("not listed as a dependency")
    verify("1.0.1")
    write("build.lua", SCRIPT.replace('"LICENSE"', '"../LICENSE"'))
    build("non-normal path component")
    write("build.lua", SCRIPT.replace('packages.file("@example/sample"', 'packages.file("unknown"'))
    build("no direct npm dependency")
    write("build.lua", SCRIPT)
    pin("1.0.1", archive("1.0.2"))
    build("package identity does not match")
    link = tarfile.TarInfo("package/link")
    link.type = tarfile.SYMTYPE
    link.linkname = "LICENSE"
    for extra, error in ((link, "link or unsupported entry"),
                         (tarfile.TarInfo("package/../wrong"), "unsafe path"),
                         (tarfile.TarInfo("other/file"), "unsafe path"),
                         (tarfile.TarInfo("package/LICENSE"), "duplicate path")):
        pin("1.0.1", archive("1.0.1", extra))
        build(error)
    assert not list(cache.glob("trees/*/staging"))

    sample = archive("2.0.0", fields={"dependencies": {"leaf": "1.0.0"}},
                     entry='export { default } from "leaf"')
    pin("2.0.0", sample)
    write("web/app.ts", 'import sample from "@example/sample"; console.log(sample)')
    with (project / "lito.toml").open("a") as manifest:
        manifest.write('host = "1.0.0"\n')
    leaf = archive("1.0.0", name="leaf", fields={"peerDependencies": {"host": "1.0.0"}},
                   entry='import host from "host"; export default host + "-leaf"')
    host = archive("1.0.0", name="host", entry='export default "provided-host"')
    with (project / "lito.lock").open("a") as output:
        output.write('dependencies = [\n  "leaf@1.0.0",\n]\n')
        for name, data in (("host", host), ("leaf", leaf)):
            output.write(f"""
[[packages.npm]]
name = "{name}"
version = "1.0.0"
url = "https://registry.npmjs.org/{name}/-/{name}-1.0.0.tgz"
integrity = "{store(data)}"
""")
            if name == "leaf":
                output.write('peer-dependencies = [\n  "host@1.0.0",\n]\n')
    build()
    assert "provided-host" in (generated / "bundle.js").read_text()
    assert "[build-tool-run]" not in build()
    write("build.lua", SCRIPT.replace('packages.file("@example/sample"', 'packages.file("leaf"'))
    build("no direct npm dependency")
    write("build.lua", SCRIPT)
    write("web/app.ts", 'import value from "leaf"; console.log(value)')
    build("not listed as a dependency")
    manifest = (project / "lito.toml").read_text()
    write("lito.toml", manifest + 'leaf = "1.0.0"\n')
    build()
    write("lito.toml", manifest)
    build("not listed as a dependency")
    lock = (project / "lito.lock").read_text()
    write("lito.lock", lock.replace('  "leaf@1.0.0",', '  "host@1.0.0",\n  "leaf@1.0.0",'))
    build("package dependencies do not match the lock")
    undeclared = archive("2.0.0", fields={"dependencies": {"leaf": "1.0.0"}},
                         entry='export { default } from "host"')
    write("lito.lock", lock.replace(store(sample), store(undeclared)))
    write("web/app.ts", 'import sample from "@example/sample"; console.log(sample)')
    build("not listed as a dependency")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--lito", type=Path, required=True)
    parser.add_argument("--esbuild", type=Path, required=True)
    parser.add_argument("--llvm", default="/nix/opt/llvm/22/bin")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="lito-npm-esbuild-") as directory:
        check(Path(directory), args)
    print("Offline npm esbuild checks passed")


if __name__ == "__main__":
    main()
