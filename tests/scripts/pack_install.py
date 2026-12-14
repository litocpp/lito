"""Check install trees and direct inputs through the public pack CLI."""

import argparse
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    lito = os.getenv("LITO_BIN")
    parser.add_argument("--lito", type=Path, default=lito, required=not lito)
    parser.add_argument("--llvm", default="/nix/opt/llvm/22/bin")
    args = parser.parse_args()
    root = Path(tempfile.mkdtemp(prefix="lito-pack-install-")).resolve()
    print(f"pack install checks in {root}", flush=True)

    def write(name, text):
        path = root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text)

    write(".lito/config.toml", f'[environment]\nappend-path = [{json.dumps(args.llvm)}]\n')
    write("lito.toml", '''[workspace]
name = "pack-tree"
members = ["app", "helper", "unused", "assets"]
default-members = ["app", "helper"]
''')
    for name in ("app", "helper", "unused"):
        write(f"{name}/lito.toml", f'''[package]
name = "{name}"
version = "0.1.0"
standard = "c17"
[[bin]]
name = "{name}"
sources = ["main.c"]
''')
    write("helper/main.c", "int main(void) { return 0; }\n")
    write("unused/main.c", '#error "unexpected build of non-default member"\n')
    write("app/main.c", r'''#include <stdio.h>
int main(int argc, char **argv) {
    if (argc < 2) return 1;
    FILE *trace = fopen(argv[1], "w");
    if (!trace) return 1;
    for (int i = 2; i < argc; ++i) fprintf(trace, "%s\n", argv[i]);
    return fclose(trace);
}
''')
    write("app/message.txt", "installed\n")
    write("app/install.lua", '''lito.install {
    artifacts = {{ target = { kind = "bin", name = "app" }, destination = "libexec/renamed" }},
    files = {{ source = "message.txt", destination = "share/message.txt" }},
}
''')
    write("app/pack.lua", '''local lito = require("@lito")
local function binary(path)
    if lito.file_kind(path) == "file" then return path end
    if lito.file_kind(path .. ".exe") == "file" then return path .. ".exe" end
end

local function tree(ctx, workspace)
    assert(ctx.target and ctx.target ~= "" and not ctx.artifacts["bin:app"])
    local prefix = ctx.install_prefix
    assert((binary(prefix .. "/bin/helper") ~= nil) == workspace)
    assert(not binary(prefix .. "/bin/unused") and not binary(prefix .. "/bin/app"))
    lito.run { tool = assert(binary(prefix .. "/libexec/renamed")),
               args = {"trace", ctx.work_dir, ctx.install_root, prefix} }
    lito.copy_file(prefix .. "/share/message.txt", ctx.output)
end

lito.pack { name = "tree", output = "tree.txt", install = {workspace = true, prefix = "usr"},
            run = function(ctx) tree(ctx, true) end }
lito.pack { name = "single", output = "single.txt", install = {},
            run = function(ctx) tree(ctx, false) end }
lito.pack { name = "fail", output = "fail.txt", install = {}, run = function(ctx)
    tree(ctx, false)
    error("intentional callback failure")
end }
lito.pack { name = "direct", output = "direct.bin", inputs = {"bin:app"}, run = function(ctx)
    assert(not ctx.install_root and not ctx.install_prefix)
    local path = ctx.artifacts["bin:app"]
    lito.run { tool = path, args = {"trace", path} }
    lito.copy_file(path, ctx.output)
end }
lito.pack { name = "external", output = "external.bin", tool = lito.env("PACK_PYTHON"),
            args = {"-c", "import shutil,sys; shutil.copyfile(*sys.argv[1:])",
                    {artifact = "bin:app"}, {output = true}} }
''')

    write("assets/lito.toml", '[package]\nname = "assets"\nversion = "0.1.0"\n')
    write("assets/data.txt", "resources only\n")
    write("assets/install.lua", '''lito.install {
    files = {{source = "data.txt", destination = "share/data.txt"}},
}
''')
    write("assets/pack.lua", '''local lito = require("@lito")
lito.pack { name = "resources", output = "data.txt", install = {}, run = function(ctx)
    lito.copy_file(ctx.install_root .. "/share/data.txt", ctx.output)
end }
''')
    output = root / "dist/result"
    trace = root / "app/trace"

    def pack(recipe, *, package="app", reuse=False, error=None):
        command = [str(args.lito.resolve()), "pack", "-p", package, "--recipe", recipe,
                   "--output", str(output), "--offline"]
        if reuse:
            command += ["--no-build", "-c", "toolchain.cc='missing-compiler'",
                        "-c", "toolchain.cxx='missing-compiler'"]
        if error:
            output.write_bytes(b"previous")
        trace.unlink(missing_ok=True)
        result = subprocess.run(command, cwd=root, env=dict(os.environ, PACK_PYTHON=sys.executable),
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        write(recipe + ("-reuse" if reuse else "") + ".log", result.stdout)
        if error:
            assert result.returncode != 0 and error in result.stdout, result.stdout
            assert output.read_bytes() == b"previous"
        else:
            assert result.returncode == 0, result.stdout
        assert list(output.parent.iterdir()) == [output]
        if recipe == "fail" or (not error and recipe in ("tree", "single")):
            work, tree, prefix = map(Path, trace.read_text().splitlines())
            assert work.is_absolute() and tree.is_absolute()
            assert prefix == (tree / "usr" if recipe == "tree" else tree)
            assert not tree.exists() and not work.exists()
            if not error:
                assert output.read_text() == "installed\n"

    pack("tree")
    pack("tree", reuse=True)
    pack("single")
    pack("fail", reuse=True, error="intentional callback failure")
    pack("direct")
    artifact = Path(trace.read_text().strip()).resolve()
    assert artifact.is_relative_to(root)
    assert output.read_bytes() == artifact.read_bytes()
    pack("external", reuse=True)
    assert output.read_bytes() == artifact.read_bytes()

    saved = artifact.rename(root / "original-app")
    try:
        artifact.write_bytes(b"changed")
        pack("single", reuse=True, error="size changed")
    finally:
        saved.replace(artifact)

    for index, (fields, diagnostic) in enumerate((
        ('install = {}, inputs = {"bin:app"}', "inputs"),
        ('install = {}, android_abis = {"x86_64"}', "android_abis"),
        ('install = {prefix = "../escape"}', "prefix"),
        ('install = {prefix = "/absolute"}', "prefix"),
        ('install = {workspace = "true"}', "workspace"),
        ('install = {unknown = true}', "unknown"),
        ('install = true', "install"),
    )):
        recipe = f"invalid-{index}"
        write("app/pack.lua", f'''lito.pack {{ name = "{recipe}", output = "test", {fields},
    run = function(ctx) lito.copy_file("message.txt", ctx.output) end }}
''')
        pack(recipe, reuse=True, error=diagnostic)

    for reuse in (False, True):
        pack("resources", package="assets", reuse=reuse)
        assert output.read_text() == "resources only\n"
    print("pack install checks passed")


if __name__ == "__main__":
    main()
