"""Compare Lito's P1689 imports and compile commands with Clang's direct and all PCM dependencies."""

import argparse
import json
import os
from pathlib import Path
import shlex
import subprocess
import tempfile


def run(cwd, *command):
    result = subprocess.run(command, cwd=cwd, capture_output=True, text=True, timeout=90)
    if result.returncode:
        raise RuntimeError(f"{command}\n{result.stdout}{result.stderr}")
    return result.stdout


def clang_deps(entry, mode):
    # Replay without writing the object or the BMI owned by the build.
    arguments = []
    command = iter(entry["arguments"])
    for arg in command:
        if arg == "-o":
            output = next(command)
            assert output == entry["output"]
        elif arg != "-c" and not arg.startswith("-fmodule-output="):
            arguments.append(arg)
    depfile = run(entry["directory"], *arguments, "-fsyntax-only", "-MD", "-MF", "-", "-MT", "test",
                  f"-fmodule-file-deps={mode}")
    # The header-free sources give one rule with just the source and PCM paths.
    target, *paths = shlex.split(depfile.replace("\\\n", " "))
    assert target == "test:", depfile
    return set(paths)


def check(root, lito):
    if "-fmodule-file-deps=" not in run(root, "clang++", "--help"):
        print("SKIP clang++ does not support -fmodule-file-deps=direct/all")
        return

    sources = {
        "base.cppm": "export module base;\nexport int answer() { return 42; }\n",
        "api-part.cppm": "export module api:part;\nexport import base;\nexport int value();\n",
        "internal.cppm": "module api:internal;\nimport base;\nint private_value() { return answer(); }\n",
        "api.cppm": "export module api;\nexport import :part;\n",
        "api.cpp": "module api;\nimport :internal;\nint value() { return private_value(); }\n",
        "main.cpp": "import api;\nint main() { return value() == answer() ? 0 : 1; }\n",
    }
    for name, text in sources.items():
        (root / name).write_text(text, encoding="utf-8")
    (root / "lito.toml").write_text(f"""[package]
name = "module-deps"
version = "0.1.0"
standard = "c++23"

[[bin]]
name = "module-deps"
sources = {json.dumps(list(sources))}
link-stdlib = false
""", encoding="utf-8")

    run(root, lito, "build", "--offline", "--build-dir", "out")
    commands = json.loads((root / "out/compile_commands.json").read_text(encoding="utf-8"))
    assert {Path(entry["file"]).name for entry in commands} == sources.keys()
    edges = {"direct": 0, "all": 0}
    for entry in commands:
        name = Path(entry["file"]).name
        scan = run(root, lito, "scan", "--offline", "--format", "p1689", name)
        rule, = json.loads(scan)["rules"]
        direct = {item["logical-name"] for item in rule.get("requires", [])}
        modules = {}
        for arg in entry["arguments"]:
            if arg.startswith("-fmodule-file="):
                _, module, path = arg.split("=", 2)
                modules[module] = path

        if name == "api.cpp":
            assert direct == {"api", "api:internal"}, direct
        if name == "main.cpp":
            assert direct == {"api"}, direct
            assert modules.keys() == {"api", "api:part", "base"}, modules
        for mode, names in (("direct", direct), ("all", modules)):
            expected = {entry["file"]} | {modules[module] for module in names}
            actual = clang_deps(entry, mode)
            assert actual == expected, (name, mode, expected, actual)
            edges[mode] += len(names)
    print(f"Clang PCM dependencies match Lito for {len(commands)} sources, "
          f"{edges['direct']} direct and {edges['all']} total edges")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--lito", required=True, type=Path)
    parser.add_argument("--llvm", type=Path, help="directory containing clang++, clang and llvm-ar")
    parser.add_argument("--work-dir", type=Path, help="parent of the isolated test directory")
    args = parser.parse_args()
    if args.llvm:
        os.environ["PATH"] = str(args.llvm.resolve()) + os.pathsep + os.environ["PATH"]
    with tempfile.TemporaryDirectory(prefix="lito module-deps=", dir=args.work_dir) as work:
        root = Path(work).resolve()
        os.environ.update(XDG_CONFIG_HOME=str(root / "config"), XDG_DATA_HOME=str(root / "data"),
                          XDG_CACHE_HOME=str(root / "cache"))
        check(root, args.lito.resolve())
