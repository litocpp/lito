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


def check_module_initializers(root, run, clang, ast, backend):
    (root / "state.cppm").write_text("""\
export module state;
extern "C" int next_id();
export int first = next_id();
export template<class T> [[unsafe]] T bump(T n) { return n + 1; }
""")
    (root / "api.cppm").write_text("""\
export module api;
export import state;
extern "C" int next_id();
export int second = next_id();
""")
    flags = [*clang, "-O3", "-fmodules-reduced-bmi"]
    for module in ("state", "api"):
        run([*flags, ast, backend, "-c", f"{module}.cppm", f"-fmodule-output={module}.pcm",
             "-o", f"{module}.o"], f"init-{module}")
        flags.append(f"-fmodule-file={module}={module}.pcm")

    (root / "init.cpp").write_text("""\
import api;
static int count;
extern "C" int next_id() { return ++count; }
int main() { return first != 1 || second != 2 || count != 2; }
""")
    for label, plugins in (("off", []), ("on", [ast, backend])):
        output = f"init-{label}"
        run([*flags, *plugins, "-S", "-emit-llvm", "init.cpp", "-o", f"{output}.ll"], output)
        ir = (root / f"{output}.ll").read_text()
        calls = re.findall(r"call void @(_ZGI\w+)\(", ir)
        assert calls == ["_ZGIW3api"], (label, calls)
        run([clang[0], f"{output}.ll", "api.o", "state.o", "-o", output], f"link-{output}")
        run([root / output], f"run-{output}")

    (root / "bad-init.cpp").write_text("""\
import api;
template<class T> T local(T n) { return bump(n); }
int use() { return local(3); }
""")
    run([*flags, ast, backend, "-fsyntax-only", "bad-init.cpp"], "init-invalid",
        "unsafe function call requires an unsafe block")


def check_annotations(root, run, clang, ast, backend):
    source = root / "tag.cpp"
    source.write_text("""\
template<class T> [[unsafe]] inline T inc(T n) { return n + 1; }
int use(int n) { [[unsafe]] { return inc(n); } }
""")
    emit = [*clang, "-O3", "-S", "-emit-llvm", "tag.cpp"]
    run([*emit, ast, "-o", "tag-frontend.ll"], "tag-frontend")
    run([*emit, ast, backend, "-o", "tag-clean.ll"], "tag-clean")
    frontend = (root / "tag-frontend.ll").read_text()
    cleaned = (root / "tag-clean.ll").read_text()
    assert "@llvm.global.annotations" in frontend and "define linkonce_odr" in frontend
    assert "@llvm.global.annotations" not in cleaned and "define linkonce_odr" not in cleaned
    source.write_text("""\
[[clang::annotate("unsafe")]] inline int native(int n) { return n + 1; }
[[unsafe, clang::annotate("keep", 42)]] inline int mixed(int n) { return n - 2; }
[[clang::annotate("__lito_safety_check.foreign")]] int user() { return 1; }
int use(int n) { [[unsafe]] { return mixed(native(n)); } }
""")
    run([*emit, ast, backend, "-o", "tag-mixed.ll"], "tag-mixed")
    mixed = (root / "tag-mixed.ll").read_text()
    assert "@llvm.global.annotations = appending global [3 x " in mixed
    assert all(f'c"{tag}\\00"' in mixed for tag in ("unsafe", "keep", "__lito_safety_check.foreign"))
    assert "i32 42" in mixed and "__lito_safety_check.unsafe" not in mixed

    (root / "contracts.cppm").write_text("""\
export module contracts;
export template<class T> [[unsafe]] inline T inc(T n) { return n + 1; }
export struct View { int* data; };
export struct Cell {
    int n;
    [[safety::borrow(exclusive), safety::not_invalidating]]
    View write() [[clang::lifetimebound]] { [[unsafe]] { return {&n}; } }
};
""")
    run([*clang, ast, backend, "-O3", "--precompile", "contracts.cppm", "-o", "contracts.pcm"], "tag-bmi")
    consumer = [*emit, ast, backend, "-fmodule-file=contracts=contracts.pcm"]
    source.write_text("import contracts;\nint use(int n) { return inc(n); }\n")
    run([*consumer, "-o", os.devnull], "tag-invalid", "unsafe function call requires an unsafe block")
    source.write_text("""\
import contracts;
int use(Cell& c) {
    auto view = c.write();
    [[unsafe]] { return inc(*view.data); }
}
""")
    run([*consumer, "-o", "tag-import.ll"], "tag-import")
    assert "@llvm.global.annotations" not in (root / "tag-import.ll").read_text()
    for case in ("clean", "mixed", "import"):
        run([clang[0].parent / "opt", "-passes=verify", "-disable-output", f"tag-{case}.ll"],
            f"verify-tag-{case}")


AUTOMATIC = """\
extern "C" void observe(unsigned&, const unsigned&);
extern "C" unsigned escaped(unsigned n) {
    unsigned out = 0;
    unsigned in = n;
    observe(out, in);
    auto before = in;
    out = 17;
    return in - before;
}
extern "C" unsigned unguarded(unsigned& out, const unsigned& in) {
    auto before = in;
    out = 17;
    return in - before;
}
extern "C" unsigned wrong(unsigned& out, const unsigned& in) {
    if (&out == &in) {
        auto before = in;
        out = 17;
        return in - before;
    }
    return 0;
}
extern "C" unsigned unknown(unsigned& out, const unsigned& in) {
    if (&out != &in) {
        auto before = in;
        observe(out, in);
        out = 17;
        return before;
    }
    return 0;
}
extern "C" unsigned same(unsigned& value) {
    auto before = value;
    value = 17;
    return value - before;
}
union Overlay { unsigned first, second; };
extern "C" unsigned overlay(Overlay& values) {
    auto before = values.first;
    values.second = 17;
    return before;
}
extern "C" unsigned different(unsigned& out, const unsigned& in, const unsigned& other) {
    if (&out != &other) {
        auto before = in;
        out = 17;
        return in - before;
    }
    return 0;
}
extern "C" unsigned volatile_input(unsigned& out, const volatile unsigned& in) {
    if (&out != &in) {
        auto before = in;
        out = 17;
        return in - before;
    }
    return 0;
}
template<typename T> T borrowed(T& a, const T& b) {
    if (&a != &b) {
        T& out = a;
        const T& in = b;
        T first = in;
        out = 17;
        return in - first;
    }
    return 0;
}
template unsigned char borrowed(unsigned char&, const unsigned char&);
template unsigned short borrowed(unsigned short&, const unsigned short&);
template int borrowed(int&, const int&);
template double borrowed(double&, const double&);
"""


def check_inferred(root, run, clang, ast, backend):
    (root / "auto.cpp").write_text("#define BASELINE\n" + PROBE + AUTOMATIC)
    (root / "observe.cpp").write_text('extern "C" void observe(unsigned&, const unsigned&) {}\n')
    command = [*clang, ast, backend, "-S", "-emit-llvm", "auto.cpp"]
    for level in (0, 2):
        name = f"auto-o{level}"
        run([*command, f"-O{level}", "-o", f"{name}.ll"], name)
        run([clang[0].parent / "opt", "-passes=verify", "-disable-output", f"{name}.ll"],
            f"verify-{name}")
        run([*clang, "driver.cpp", "observe.cpp", f"{name}.ll", "-o", name], f"link-{name}")
        run([root / name], f"run-{name}")
    initial = (root / "auto-o0.ll").read_text()
    assert "__lito_safety_noalias_" not in initial
    for name in ("fields", "guarded", "escaped"):
        body = function(initial, name)
        assert body.count("!alias.scope") == 2 and body.count("!noalias") == 1, body
    for name in ("unguarded", "wrong", "different", "same", "volatile_input", "unknown", "overlay"):
        body = function(initial, name)
        assert "!alias.scope" not in body and "!noalias" not in body, body
    templates = re.findall(r"^define [^\n]*@[^ (]*borrowed[^ (]*\(.*?^}", initial, re.M | re.S)
    assert len(templates) == 4
    for body in templates:
        assert body.count("!alias.scope") == 2 and body.count("!noalias") == 1, body
    optimized = function((root / "auto-o2.ll").read_text(), "guarded")
    assert re.search(r"phi i32 [^\n]*\[ 0, %", optimized), optimized
    assert optimized.count("store i32 17") == 1 and optimized.count("load i32") == 3, optimized
    run([*command, "-O0", "-fplugin-arg-safety-annotations-only", "-o", "auto-tags.ll"],
        "auto-tags")
    assert "!alias.scope" not in (root / "auto-tags.ll").read_text()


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
    check_annotations(root, run, clang, ast, backend)
    check_module_initializers(root, run, clang, ast, backend)
    check_inferred(root, run, clang, ast, backend)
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
    # Exercise the embedded plugin with the profile switch and no manually supplied flags.
    (root / "lito.toml").write_text("""[package]
name = "scoped-noalias-probe"
version = "0.1.0"
[[bin]]
name = "scoped-noalias-probe"
sources = ["driver.cpp", "probe.cpp"]
link-stdlib = false
[profile.base]
exceptions = false
rtti = false
safety = true
""")
    for enabled in (True, False):
        label = "on" if enabled else "off"
        (root / "probe.cpp").write_text(PROBE if enabled else "#define BASELINE\n" + PROBE)
        options = [] if enabled else ["-c", "build.safety=false"]
        run([*build, *options], f"build-profile-{label}")
        commands = json.loads((build_dir / "compile_commands.json").read_text())
        probe = next(item for item in commands if Path(item["file"]).name == "probe.cpp")
        argv = probe.get("arguments") or shlex.split(probe["command"])
        frontend = [arg.split("=", 1)[1] for arg in argv if arg.startswith("-fplugin=")]
        passes = [arg.split("=", 1)[1] for arg in argv if arg.startswith("-fpass-plugin=")]
        assert frontend == passes and len(passes) == int(enabled)
        run([build_dir / "bin/scoped-noalias-probe/scoped-noalias-probe"], f"run-profile-{label}")
    print("Safety scoped noalias checks passed")


if __name__ == "__main__":
    main()
