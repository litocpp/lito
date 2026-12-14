"""Round-trip a conditional SDK dependency through a local Registry mirror."""

import argparse
from functools import partial
import hashlib
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import ssl
import subprocess
import tempfile
from threading import Thread


def check(root, lito):
    env = dict(os.environ, XDG_CONFIG_HOME=str(root / "config"), XDG_DATA_HOME=str(root / "data"))

    def write(path, text):
        target = root / path
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_text(text, encoding="utf-8")

    def run(project, *args):
        return subprocess.run([lito, *args], cwd=root / project, env=env, check=True,
                              stdout=subprocess.PIPE, text=True, timeout=60).stdout

    write("library/lito.toml", """[package]
name = "frontend"
version = "0.1.0"

[lib]
module = "frontend"

[[bin]]
name = "frontend"
sources = ["main.cpp"]
link-stdlib = false

[features.clang]
default = false

[dependencies]
lito-plugin-sdk = { builtin = "lito-plugin-sdk", condition = "feature.clang" }

[runtime-dependencies]
frontend-helper = { builtin = "helper", condition = "feature.clang" }
""")
    write("library/src/lib.cppm", "export module frontend;\n")
    write("library/main.cpp", "int main() { return 0; }\n")

    def consumer(section):
        write("consumer/lito.toml", f"""[package]
name = "consumer"
version = "0.1.0"

[[bin]]
name = "consumer"
sources = ["main.cpp"]
link-stdlib = false

[features.bindings]
enables = ["frontend/clang"]

[{section}]
frontend = {{ version = "0.1.0" }}
""")

    consumer("dependencies")
    write("consumer/main.cpp", "int main() { return 0; }\n")

    write("helper/lito.toml", """[package]
name = "frontend-helper"
version = "0.1.0"

[[bin]]
name = "frontend-helper"
sources = ["main.cpp"]
link-stdlib = false
""")
    write("helper/main.cpp", "int main() { return 0; }\n")
    write("consumer/.lito/config.toml", '[builtin.packages.helper]\npath = "../helper"\n')

    mirror = root / "mirror"
    mirror.mkdir()
    archive = mirror / "frontend-0.1.0.tar.zst"
    run("library", "pack", "--output", str(archive))
    write("mirror/frontend.json", json.dumps({
        "schema": "lito.registry.package-index.v1",
        "registry": "https://registry.litocpp.org/",
        "package": "frontend",
        "releases": [{
            "version": "0.1.0", "checksum": hashlib.sha256(archive.read_bytes()).hexdigest(),
            "dependencies": [], "yanked": False, "published_at": "2026-12-15T00:00:00Z",
        }],
    }))
    cert = root / "mirror.pem"
    key = root / "mirror.key"
    subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "1",
                    "-subj", "/CN=127.0.0.1", "-addext", "subjectAltName=IP:127.0.0.1",
                    "-keyout", key, "-out", cert], check=True, stderr=subprocess.PIPE)
    env.update(SSL_CERT_FILE=str(cert), CURL_CA_BUNDLE=str(cert), NO_PROXY="127.0.0.1", no_proxy="127.0.0.1")
    tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    tls.load_cert_chain(cert, key)
    handler = partial(SimpleHTTPRequestHandler, directory=str(mirror))
    with ThreadingHTTPServer(("127.0.0.1", 0), handler) as server:
        server.socket = tls.wrap_socket(server.socket, server_side=True)
        url = f"https://127.0.0.1:{server.server_port}"
        write("config/lito/config.toml", f"""[registries.litocpp.mirror]
index = "{url}/{{package}}.json"
download = "{url}/{{package}}-{{version}}.tar.zst"
""")
        thread = Thread(target=server.serve_forever)
        thread.start()
        try:
            run("consumer", "update")
        finally:
            server.shutdown()
            thread.join()

    assert "lito-plugin-sdk" not in (root / "consumer/lito.lock").read_text()
    assert "lito-plugin-sdk" not in run("consumer", "tree", "--frozen")
    enabled = run("consumer", "tree", "--frozen", "--features", "bindings")
    assert enabled.count("lito-plugin-sdk") == 1, enabled
    consumer("runtime-dependencies")
    run("consumer", "update", "--offline")
    assert "frontend-helper" not in run("consumer", "tree", "--frozen", "--purpose", "install")
    installed = run("consumer", "tree", "--frozen", "--purpose", "install", "--features", "bindings")
    assert "frontend-helper" in installed, installed


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--lito", type=Path, required=True)
    parser.add_argument("--root", type=Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="lito-pack-builtin-", dir=args.root) as work:
        check(Path(work).resolve(), args.lito.resolve())
