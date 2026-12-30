"""Exercise npm resolution and acquisition against a local stand-in for curl."""

import argparse
import base64
import hashlib
import io
import json
import os
from pathlib import Path
import subprocess
import sys
import tarfile
import tempfile


def make_archive(package):
    buffer = io.BytesIO()
    with tarfile.open(fileobj=buffer, mode="w:gz") as archive:
        for name, data in (("package.json", json.dumps(package).encode()),
                           ("app.js", b"export default 42;")):
            info = tarfile.TarInfo(f"package/{name}")
            info.size = len(data)
            archive.addfile(info, io.BytesIO(data))
    return buffer.getvalue()


def check(root, lito):
    project = root / "app"
    project.mkdir()
    (project / "main.cpp").write_text("int main() {}\n")
    manifest = project / "lito.toml"
    lock = project / "lito.lock"
    data = root / "data"
    log = root / "requests"
    log.touch()
    curl = root / "curl"
    curl.write_text(f"""#!{sys.executable}
import json
from pathlib import Path
import sys

root = Path(__file__).parent
if "--version" in sys.argv:
    print("curl 8.0.0")
    sys.exit(0)
url = sys.argv[-1]
with (root / "requests").open("a") as log:
    print(url, file=log)
source = json.loads((root / "routes").read_text())[url]
if "--output" in sys.argv:
    Path(sys.argv[sys.argv.index("--output") + 1]).write_bytes((root / source).read_bytes())
else:
    sys.stdout.buffer.write((root / source).read_bytes())
""")
    curl.chmod(0o755)
    env = dict(os.environ, HOME=str(root), XDG_CONFIG_HOME=str(root / "config"),
               XDG_DATA_HOME=str(data), TMPDIR=str(root), PATH=f"{root}{os.pathsep}{os.environ['PATH']}")

    def run(command, *args, error=None, requests=()):
        log.write_text("")
        result = subprocess.run([lito, command, "-c", f'tools.curl="{curl}"', *args],
                                cwd=project, env=env, text=True, timeout=30,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        if error is None:
            assert result.returncode == 0, result.stdout
        else:
            assert result.returncode != 0 and error in result.stdout, result.stdout
        actual = log.read_text().splitlines()
        assert actual == list(requests), (actual, requests, result.stdout)
        return result.stdout

    def require(version):
        manifest.write_text(f"""[package]
name = "app"
version = "0.1.0"

[[bin]]
name = "app"
sources = ["main.cpp"]
link-stdlib = false

[npm-dependencies]
"@scope/widgets" = "{version}"
""")

    package = {"name": "@scope/widgets", "version": "1.2.3"}
    archive = make_archive(package)
    digest = hashlib.sha512(archive)
    integrity = "sha512-" + base64.b64encode(digest.digest()).decode()
    metadata = "https://registry.npmjs.org/@scope%2fwidgets/1.2.3"
    tarball = "https://registry.npmjs.org/@scope/widgets/-/widgets-1.2.3.tgz"
    dist = {"tarball": tarball, "integrity": integrity}
    (root / "routes").write_text(json.dumps({metadata: "metadata", tarball: "source.tgz"}))
    (root / "source.tgz").write_bytes(archive)
    (root / "metadata").write_text(json.dumps(dict(package, dist=dist)))

    require("1.2.3")
    run("fetch", "--offline", error="offline resolution requires a lock")
    run("update", requests=[metadata])
    locked = lock.read_text()
    for field in ("[[packages.npm]]", "@scope/widgets", "1.2.3", tarball, integrity):
        assert field in locked, locked
    tree = run("tree", "--frozen")
    assert "@scope/widgets v1.2.3 [npm]" in tree, tree
    run("fetch", "--frozen", error="missing or invalid SHA-512 archive")
    run("fetch", "--locked", requests=[tarball])
    run("fetch", "--frozen")
    run("update", "--offline")
    assert lock.read_text() == locked

    bundle = root / "bundle"
    run("fetch", "--frozen", "--output", bundle)
    bundled = bundle / "v1/npm/sha512" / f"{digest.hexdigest()}.tgz"
    assert bundled.read_bytes() == archive
    cached = data / "lito/archives/sha512" / digest.hexdigest() / "source"
    assert cached.read_bytes() == archive
    cached.write_bytes(b"broken")
    run("fetch", "--frozen", error="missing or invalid SHA-512 archive")
    (root / "source.tgz").write_bytes(b"broken download")
    run("fetch", "--locked", error="does not match SHA-512", requests=[tarball])
    (root / "source.tgz").write_bytes(archive)
    run("fetch", "--locked", requests=[tarball])
    assert cached.read_bytes() == archive

    require("1.2.4")
    run("fetch", "--locked", error="--locked has no npm source")
    assert lock.read_text() == locked
    require("1.2.3")
    lock.unlink()
    for field in ("dependencies", "optionalDependencies", "peerDependencies", "scripts"):
        value = {"install": "exit 1"} if field == "scripts" else {"leaf": "^1.0.0"}
        error = "lifecycle script 'install'" if field == "scripts" else f"{field} entry 'leaf'"
        (root / "metadata").write_text(json.dumps({**package, "dist": dist, field: value}))
        run("fetch", requests=[metadata], error=error)
        assert not lock.exists()
    for field in ("bundleDependencies", "bundledDependencies"):
        (root / "metadata").write_text(json.dumps({**package, "dist": dist, field: ["leaf"]}))
        run("fetch", requests=[metadata], error=f"unsupported npm '{field}'")
        assert not lock.exists()
    for key, value in (("name", "other"), ("version", "1.2.4")):
        (root / "metadata").write_text(json.dumps({**package, "dist": dist, key: value}))
        run("fetch", requests=[metadata], error="package identity does not match")
        assert not lock.exists()

    runtime = {"leaf": "2.0.0"}
    peer = {"@scope/widgets": "1.2.3"}
    leaf = {"name": "leaf", "version": "2.0.0", "peerDependencies": peer,
            "dependencies": peer}
    leaf_metadata = "https://registry.npmjs.org/leaf/2.0.0"
    leaf_tarball = "https://registry.npmjs.org/leaf/-/leaf-2.0.0.tgz"
    routes = {metadata: "metadata", tarball: "source.tgz",
              leaf_metadata: "leaf.json", leaf_tarball: "leaf.tgz"}
    (root / "routes").write_text(json.dumps(routes))

    def publish(name, url, info):
        payload = make_archive(info)
        (root / routes[url]).write_bytes(payload)
        checksum = base64.b64encode(hashlib.sha512(payload).digest()).decode()
        (root / routes[name]).write_text(json.dumps(dict(info, dist={
            "tarball": url, "integrity": "sha512-" + checksum})))

    publish(metadata, tarball, dict(package, dependencies=runtime))
    publish(leaf_metadata, leaf_tarball, leaf)
    run("update", requests=[metadata, leaf_metadata])
    graph = lock.read_text()
    assert graph.count("[[packages.npm]]") == 2 and '"leaf@2.0.0"' in graph
    assert "peer-dependencies = [" in graph and '"@scope/widgets@1.2.3"' in graph
    assert "leaf v2.0.0 [npm] [transitive]" in run("tree", "--frozen")
    run("fetch", "--locked", requests=[tarball, leaf_tarball])
    run("fetch", "--frozen", "--output", root / "closure")
    assert len(list((root / "closure/v1/npm/sha512").glob("*.tgz"))) == 2
    run("update", "--offline")
    assert lock.read_text() == graph
    lock.write_text(graph[:graph.rindex("[[packages.npm]]")])
    run("fetch", "--frozen", error="--locked has no npm source")
    lock.write_text(graph.replace('"leaf@2.0.0"', '"leaf@^2.0.0"'))
    run("fetch", "--frozen", error="expected a unique npm dependency")
    lock.write_text(graph)
    manifest.write_text(manifest.read_text() + 'leaf = "1.0.0"\n')
    run("update", "--offline", error="conflicting npm versions")
    require("1.2.3")
    lock.unlink()
    for requirement in ({"missing": "1.0.0"}, {"@scope/widgets": "2.0.0"}):
        publish(leaf_metadata, leaf_tarball, dict(leaf, peerDependencies=requirement))
        run("update", requests=[metadata, leaf_metadata], error="requires direct peer")
        assert not lock.exists()
    publish(metadata, tarball, dict(package, peerDependencies=runtime,
                                    peerDependenciesMeta={"leaf": {"optional": True}}))
    run("update", requests=[metadata], error="unsupported optional npm peer")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--lito", required=True, type=Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="lito-npm-dependencies-") as work:
        check(Path(work).resolve(), args.lito.resolve())
