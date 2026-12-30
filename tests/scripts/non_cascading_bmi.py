"""Check local PCM invalidation independently of shared cache hits."""

import argparse
import json
import os
from pathlib import Path
import re
import subprocess
import tempfile


def check(root, lito):
    env = dict(os.environ, XDG_CONFIG_HOME=str(root / "config"),
               XDG_DATA_HOME=str(root / "data"), XDG_CACHE_HOME=str(root / "cache"),
               TMPDIR=str(root))
    config = root / "config/lito/config.toml"
    config.parent.mkdir(parents=True)

    def configure(enabled, shared=False):
        key = "" if enabled is None else f"non-cascading-bmi = {json.dumps(enabled)}\n"
        config.write_text(f"[build-cache]\nglobal = {json.dumps(shared)}\n{key}")
        config.chmod(0o600)

    (root / "lito.toml").write_text("""[package]
name = "cascade"
version = "0.1.0"
standard = "c++23"

[[bin]]
name = "cascade"
sources = ["A.cppm", "B.cppm", "C.cppm", "main.cpp"]
link-stdlib = false
""")
    a = root / "A.cppm"
    b = root / "B.cppm"
    c = root / "C.cppm"
    main = root / "main.cpp"

    def update(value):
        a.write_text(f"export module A;\nexport inline int a() {{ return {value}; }}\n")

    b.write_text("export module B;\nimport A;\nexport int b() { return a(); }\n")
    c.write_text("export module C;\nimport B;\nexport int c() { return b(); }\n")
    main.write_text("import C;\nint main() { return c(); }\n")

    def build(compiled, value, *, directory="out", shared_hits=0, failure=None):
        report = root / "timing.txt"
        result = subprocess.run([lito, "build", "--offline", "--build-dir", directory,
                                 "--timing-file", report], cwd=root, env=env,
                                capture_output=True, text=True, timeout=90)
        log = result.stdout + result.stderr
        if failure:
            assert result.returncode and failure in log, log
            return
        assert result.returncode == 0, log
        assert f"4 scanned, {compiled} compiled, {4 - compiled} reused" in log, log
        timing = report.read_text()
        checks = timing.split("\ncompile cache check\n")[1].split("\n\n")[0]
        stats = dict(re.findall(r"^ +([a-z ]+?) +(\d+)$", checks, re.M))
        assert int(stats["misses"]) == compiled + shared_hits, timing
        assert int(stats["hits"]) == 4 - compiled - shared_hits, timing
        assert int(re.search(r"shared cache hits +(\d+)", timing)[1]) == shared_hits, timing
        exe = root / directory / "bin/cascade/cascade"
        assert subprocess.run([exe], cwd=root, timeout=10).returncode == value, log

    def modules():
        commands = json.loads((root / "out/compile_commands.json").read_text())
        consumer = next(e for e in commands if Path(e["file"]).name == "main.cpp")
        files = {}
        for arg in consumer["arguments"]:
            if arg.startswith("-fmodule-file="):
                _, name, path = arg.split("=", 2)
                files[name] = Path(path)
        assert files.keys() == {"A", "B", "C"} and all(p.is_file() for p in files.values())
        return files

    update(1)
    configure("true")
    build(None, None, failure="build-cache.non-cascading-bmi must be a boolean")
    configure(None)
    build(4, 1)
    update(2)
    build(4, 2)
    configure(True)
    build(4, 2)
    build(0, 2)
    files = modules()
    old = {name: path.read_bytes() for name, path in files.items()}
    update(3)
    build(2, 3)
    assert modules() == files
    assert files["A"].read_bytes() != old["A"]
    assert files["B"].read_bytes() == old["B"]
    build(0, 3)
    main.write_text("import C;\nint main() { return c() + 1; }\n")
    build(1, 4)
    main.write_text("import C;\nimport A;\nint main() { return c() + a(); }\n")
    build(1, 6)
    update(9)
    build(3, 18)
    main.write_text("import C;\nint main() { return c(); }\n")
    build(1, 9)

    # A repaired provider can preserve a downstream hit.
    files["B"].write_bytes(b"damaged")
    build(1, 9)
    files["C"].unlink()
    build(1, 9)
    update("missing")
    build(None, None, failure="missing")
    update(4)
    build(2, 4)
    build(0, 4)

    # Re-exporting the inline definition must propagate its changes through both BMIs.
    b.write_text("export module B;\nexport import A;\n")
    c.write_text("export module C;\nexport import B;\n")
    main.write_text("import C;\nint main() { return a(); }\n")
    build(3, 4)
    update(5)
    build(4, 5)
    build(0, 5)
    configure(False)
    build(4, 5)
    build(0, 5)

    configure(True, shared=True)
    build(4, 5, directory="shared")
    build(0, 5, directory="restored", shared_hits=4)
    build(0, 5, directory="restored")
    update(6)
    build(4, 6, directory="restored")
    update(5)
    build(0, 5, directory="restored", shared_hits=4)
    build(0, 5, directory="restored")

    # Keep the library archive current even when its public PCM is unchanged.
    (root / "lito.toml").write_text("""[package]
name = "cascade"
version = "0.1.0"
standard = "c++23"

[lib]
name = "cascade"
module = "C"
archive = "cascade"

[[bin]]
name = "cascade"
sources = ["main.cpp"]
link-stdlib = false
""")
    src = root / "src"
    src.mkdir()
    (src / "B.cppm").write_text("export module C:B;\nimport :A;\nexport int b() { return a(); }\n")
    (src / "lib.cppm").write_text("export module C;\nimport :B;\nexport int c() { return b(); }\n")
    main.write_text("import C;\nint main() { return c(); }\n")
    for value, count in [(7, 4), (8, 2)]:
        (src / "A.cppm").write_text(f"export module C:A;\nexport inline int a() {{ return {value}; }}\n")
        build(count, value, directory="partitions")
    build(0, 8, directory="partitions")
    print("Non-cascading BMI reuse, propagation, repair, shared restores and archives passed")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--lito", required=True, type=Path)
    parser.add_argument("--llvm", type=Path, help="directory containing clang++, clang and llvm-ar")
    parser.add_argument("--work-dir", type=Path)
    args = parser.parse_args()
    if args.llvm:
        os.environ["PATH"] = str(args.llvm.resolve()) + os.pathsep + os.environ["PATH"]
    with tempfile.TemporaryDirectory(prefix="lito bmi=", dir=args.work_dir) as work:
        check(Path(work).resolve(), args.lito.resolve())
