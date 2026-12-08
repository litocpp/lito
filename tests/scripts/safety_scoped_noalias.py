"""Verify Safety's scoped noalias proof, lowering, and optimization with Clang 22."""

import argparse
import json
import os
from pathlib import Path
import re
import shlex
import subprocess
import tempfile


MARKERS = """\
extern "C" void __lito_safety_noalias_begin(unsigned long long, unsigned&, const unsigned&) noexcept;
extern "C" void __lito_safety_noalias_end(unsigned long long) noexcept;
"""

PROBE = MARKERS + """\
#ifndef BASELINE
#define BEGIN(...) __lito_safety_noalias_begin(__VA_ARGS__)
#define END(id) __lito_safety_noalias_end(id)
#else
#define BEGIN(...)
#define END(id)
#endif

struct Pair { unsigned left, right; };

extern "C" unsigned fields(Pair& pair) {
    BEGIN(1, pair.left, pair.right);
    unsigned before = pair.right;
    pair.left = 17;
    unsigned diff = pair.right - before;
    END(1);
    return diff;
}

extern "C" unsigned locals(unsigned input) {
    unsigned out = 0;
    unsigned in = input;
    BEGIN(1, out, in);
    unsigned before = in;
    out = 17;
    unsigned diff = in - before;
    END(1);
    return diff + out;
}

extern "C" unsigned guarded(unsigned& out, const unsigned& in, const unsigned& after) {
    unsigned diff;
    if (&out != &in) {
        BEGIN(2, out, in);
        unsigned before = in;
        out = 17;
        diff = in - before;
        END(2);
    } else {
        unsigned before = in;
        out = 17;
        diff = in - before;
    }
    out = 23;
    return diff + after;
}
"""

DRIVER = """\
struct Pair { unsigned left, right; };
extern "C" unsigned fields(Pair&);
extern "C" unsigned locals(unsigned);
extern "C" unsigned guarded(unsigned&, const unsigned&, const unsigned&);

int main() {
    Pair pair {5, 9};
    if (fields(pair) != 0 || pair.left != 17 || pair.right != 9) return 1;
    if (locals(9) != 17) return 2;
    unsigned out = 5, in = 9;
    if (guarded(out, in, out) != 23 || out != 23 || in != 9) return 3;
    out = 5;
    if (guarded(out, out, out) != 35 || out != 23) return 4;
    pair.left = 5;
    if (guarded(pair.left, pair.right, pair.left) != 23 || pair.right != 9) return 5;
}
"""


def function(ir, name):
    match = re.search(rf"^define [^\n]*@{name}\([^\n]*\{{\n.*?^}}", ir, re.M | re.S)
    assert match, name
    body = match[0]
    assert "noalias" not in body.splitlines()[0], body
    return body


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--lito", type=Path, required=True)
    parser.add_argument("--llvm", type=Path, default=Path("/nix/opt/llvm/22/bin"))
    parser.add_argument("--work-dir", type=Path)
    args = parser.parse_args()
    root = Path(tempfile.mkdtemp(prefix="lito-scoped-noalias-", dir=args.work_dir))
    llvm = args.llvm.resolve()
    safety = os.path.relpath(Path(__file__).resolve().parents[2] / "plugins/safety", root)
    env = os.environ | {"PATH": f"{llvm}{os.pathsep}{os.environ['PATH']}"}
    print(f"scoped noalias artifacts: {root}", flush=True)

    def run(command, log, error=None, environment=env):
        result = subprocess.run(command, cwd=root, env=environment, text=True,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        (root / f"{log}.log").write_text(result.stdout)
        if error is None:
            assert result.returncode == 0, result.stdout
        else:
            assert result.returncode != 0 and error in result.stdout, result.stdout

    (root / "lito.toml").write_text(f'''[package]
name = "scoped-noalias-probe"
version = "0.1.0"
[[bin]]
name = "scoped-noalias-probe"
sources = ["driver.cpp", "probe.cpp"]
link-stdlib = false
[dependencies]
safety = {{ path = {json.dumps(safety)} }}
[profile.base]
exceptions = false
rtti = false
''')
    (root / "driver.cpp").write_text(DRIVER)
    (root / "probe.cpp").write_text("#define BASELINE\n" + PROBE)
    build = [args.lito.resolve(), "build", "--profile", "release", "--offline", "-j", "8"]
    run(build, "build-plugin")
    build_dir = root / "build/release"
    commands = json.loads((build_dir / "compile_commands.json").read_text())
    probe = next(entry for entry in commands if Path(entry["file"]).name == "probe.cpp")
    argv = probe.get("arguments") or shlex.split(probe["command"])
    ast = next(flag for flag in argv if flag.startswith("-fplugin=") and "safety" in flag)
    backend = ast.replace("-fplugin=", "-fpass-plugin=", 1)
    (root / "probe.cpp").write_text(PROBE)
    clang = [llvm / "clang++", "-std=c++23", "-fno-exceptions"]
    compile_ir = [*clang, "-S", "-emit-llvm", "probe.cpp"]
    run([*compile_ir, "-O0", ast, backend, "-o", "proof-o0.ll"], "proof-o0")
    run([*compile_ir, "-O2", ast, backend, "-o", "proof-o2.ll"], "proof-o2")
    run([*compile_ir, "-O2", "-DBASELINE", "-o", "baseline-o2.ll"], "baseline-o2")
    run([*compile_ir, "-O2", ast, backend, "-fplugin-arg-safety-defer-flow",
         "-o", "proof-defer-flow.ll"], "proof-defer-flow")
    assert (root / "proof-defer-flow.ll").read_bytes() == (root / "proof-o2.ll").read_bytes()

    proof = (root / "proof-o0.ll").read_text()
    for name in ("fields", "locals", "guarded"):
        body = function(proof, name)
        scope = re.search(r"@llvm.experimental.noalias.scope.decl\(metadata (!\d+)\)", body)
        assert scope and f"!alias.scope {scope[1]}" in body and f"!noalias {scope[1]}" in body, body
        assert "__lito_safety_noalias_" not in body, body
    guarded_proof = function(proof, "guarded")
    assert guarded_proof.count("!alias.scope") == 2 and guarded_proof.count("!noalias") == 1, guarded_proof
    baseline = function((root / "baseline-o2.ll").read_text(), "guarded")
    optimized = function((root / "proof-o2.ll").read_text(), "guarded")
    assert "icmp " not in baseline and baseline.count("load i32") == 3, baseline
    assert re.search(r"phi i32 [^\n]*\[ 0, %", optimized), optimized
    assert optimized.count("load i32") == 3 and optimized.count("store i32 17") == 1, optimized

    for kind in ("proof-o0", "proof-o2", "baseline-o2"):
        run([llvm / "opt", "-passes=verify", "-disable-output", f"{kind}.ll"], f"verify-{kind}")
        run([*clang, "driver.cpp", f"{kind}.ll", "-o", kind], f"link-{kind}")
        run([root / kind], f"run-{kind}")

    run([*compile_ir, "-O0", "-o", "unproven.ll"], "unproven")
    run([*clang, backend, "-x", "ir", "-O2", "-S", "-emit-llvm", "unproven.ll", "-o", os.devnull],
        "no-ast", "IR marker lacks a matching proof")
    run([*compile_ir, "-O2", ast, backend, "-fplugin-arg-safety-annotations-only", "-o", os.devnull],
        "annotations-only", "IR marker lacks a matching proof")
    pair = "__lito_safety_noalias_begin(1, out, in); out = 17; __lito_safety_noalias_end(1);"
    disjoint = "borrow ranges are not proven disjoint"
    cases = {
        "unguarded": (pair, disjoint),
        "same-place": (pair.replace("out, in", "out, out"), disjoint),
        "wrong-guard": ("if (&out == &in) { " + pair + " }", disjoint),
        "bypassed-guard": ("goto enter; if (&out != &in) { enter: ; " + pair + " }", disjoint),
        "consteval": ("if consteval { " + pair + " }", disjoint),
        "raw-pointer": (
            "if (&out != &in) { " + pair.replace("out, in", "*(&out), in") + " }",
            "dereference requires an unsafe block",
        ),
        "unmatched": ("if (&out != &in) { " + pair.split(" out =")[0] + " }", "unmatched scoped noalias"),
        "unknown-effect": (
            "if (&out != &in) { " + pair.replace("out = 17;", "effect(); out = in;") + " }",
            "cannot map scoped noalias proof",
        ),
    }
    for name, (body, error) in cases.items():
        (root / f"{name}.cpp").write_text(
            MARKERS + 'void effect() noexcept;\nextern "C" void rejected(unsigned& out, '
            + "const unsigned& in) { " + body + " }\n"
        )
        run([*clang, "-O2", ast, backend, "-S", "-emit-llvm", f"{name}.cpp", "-o", os.devnull],
            name, error)

    run([*build, "--use-env-flags"], "build-proof", environment=env | {"CXXFLAGS": shlex.quote(backend)})
    run([build_dir / "bin/scoped-noalias-probe/scoped-noalias-probe"], "run-lito-proof")
    print("Safety scoped noalias checks passed")


if __name__ == "__main__":
    main()
