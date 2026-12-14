"""Check required-features on ordinary binaries and package host tools."""

import argparse
from pathlib import Path
import subprocess
import tempfile


def check(root, lito):
    def write(name, text):
        path = root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text, encoding="utf-8")

    def run(command, *args, error=None):
        result = subprocess.run([lito, command, "--offline", *args], cwd=root,
                                text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                timeout=90)
        if error is None:
            assert result.returncode == 0, result.stdout
        else:
            assert result.returncode != 0 and error in result.stdout, result.stdout

    manifest = """[package]
name = "app"
version = "0.1.0"

[features.extra]
default = false

[features.full]
enables = ["extra"]

[[bin]]
name = "app"
sources = ["main.cpp"]
link-stdlib = false

[[bin]]
name = "extra"
required-features = ["extra", "full"]
sources = ["extra.cpp"]
link-stdlib = false
"""
    write("lito.toml", manifest)
    write("main.cpp", "int main() { return 0; }\n")
    write("extra.cpp", """#if !LITO_FEAT_FULL || !LITO_FEAT_EXTRA
#error Disabled source was compiled
#endif
int main() { return 0; }
""")
    run("build")
    run("build", "--features", "extra", "--target", "bin:extra", error="app/full")
    run("build", "--features", "full", "--target", "bin:extra")
    run("install", "--prefix", str(root / "prefix"))
    assert (root / "prefix/bin/app").exists()
    assert not (root / "prefix/bin/extra").exists()
    for names, error in [('[]', 'must not be empty'), ('["missing"]', 'unknown feature'),
                         ('["extra", "extra"]', 'repeats feature')]:
        write("lito.toml", manifest.replace('["extra", "full"]', names))
        run("build", error=error)

    write("tools/lito.toml", """[package]
name = "tools"
version = "0.1.0"

[features.first]
default = true

[features.second]
default = false

[[bin]]
name = "first"
required-features = ["first"]
sources = ["first.cpp"]
link-stdlib = false
host-tool = true

[[bin]]
name = "second"
required-features = ["second"]
sources = ["second.cpp"]
link-stdlib = false
host-tool = true
""")
    for name in ["first", "second"]:
        write(f"tools/{name}.cpp", f"""#if !LITO_FEAT_{name.upper()}
#error Disabled tool was compiled
#endif
#include <stdio.h>
int main(int, char **argv) {{
    FILE *out = fopen(argv[1], "w");
    if (!out) return 1;
    fputs("{name}", out);
    return fclose(out);
}}
""")
    for settings, name in [("", "first"), (', default-features = false, features = ["second"]', "second"),
                           (', features = ["second"]', "first")]:
        write("lito.toml", manifest + f"""
[dependencies]
tools = {{ path = "tools", usage = "tool"{settings} }}
""")
        write("build.lua", f"""local app = lito.target({{ kind = "bin", name = "app" }})
local tool = lito.host_tool(app, "tools", "{name}")
lito.run({{ tool = tool, cwd = ".", args = {{"@OUTPUT:1@"}}, outputs = {{"result.txt"}} }})
""")
        run("build", "--build-dir", str(root / "out"))
        assert (root / "out/generated/app/result.txt").read_text() == name
        if name == "second":
            write("build.lua", """local app = lito.target({ kind = "bin", name = "app" })
lito.host_tool(app, "tools", "first")
""")
            run("build", error="has no target 'first'")
    write("lito.toml", manifest + """
[dependencies]
tools = { path = "tools", usage = "tool", default-features = false }
""")
    run("build", error="requires feature")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--lito", required=True, type=Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="lito-bin-features-") as work:
        check(Path(work), args.lito.resolve())
