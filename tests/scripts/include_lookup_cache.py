"""Check shared compilation after successful and missing __has_include queries."""

import argparse
import json
import os
from pathlib import Path
import re
import subprocess
import tempfile


def check(root, lito):
    env = dict(os.environ, XDG_CONFIG_HOME=str(root / "config"),
               XDG_DATA_HOME=str(root / "data"), XDG_CACHE_HOME=str(root / "cache"))
    config = root / "config/lito/config.toml"
    config.parent.mkdir(parents=True)
    config.write_text("[build-cache]\nglobal = true\n")
    config.chmod(0o600)
    (root / "lito.toml").write_text("""[package]
name = "lookup"
version = "0.1.0"

[[bin]]
name = "lookup"
sources = ["main.cpp"]
link-stdlib = false

[usage]
private-include-directories = ["high", "low"]
""")
    (root / "main.cpp").write_text("""#if __has_include(<lito_optional.hpp>)
int main() { return 0; }
#else
int main() { return 1; }
#endif
""")
    high = root / "high/lito_optional.hpp"
    low = root / "low/lito_optional.hpp"
    high.parent.mkdir()
    low.parent.mkdir()
    low.write_text("#error never included 1\n")

    def run(*args):
        result = subprocess.run([lito, *args], cwd=root, env=env, capture_output=True,
                                text=True, timeout=90)
        assert result.returncode == 0, result.stdout + result.stderr
        return result.stdout

    def build(directory, hits, published, exit_code=0, unavailable=0):
        report = root / "timing.txt"
        run("build", "--offline", "--build-dir", directory, "--timing-file", report)
        stats = dict(re.findall(r"^ +shared cache (.*?) +(\d+)$", report.read_text(), re.M))
        assert stats["dependencies unverified"] == "0", (directory, stats)
        assert int(stats["evidence unavailable"]) == unavailable, (directory, stats)
        assert int(stats["checks"]) == hits + published, (directory, stats)
        assert int(stats["hits"]) == hits, (directory, stats)
        assert int(stats["publications"]) == published, (directory, stats)
        executable = root / directory / "bin/lookup/lookup"
        assert subprocess.run([executable], cwd=root, timeout=10).returncode == exit_code

    assert not json.loads(run("scan", "--offline", "main.cpp"))["headers"]
    build("cold", hits=0, published=1)
    build("restored", hits=1, published=0)
    stamp = low.stat()
    low.write_text("#error never included 2\n")
    os.utime(low, ns=(stamp.st_atime_ns, stamp.st_mtime_ns))
    build("restored", hits=0, published=0)
    build("changed", hits=0, published=1)
    high.write_bytes(low.read_bytes())
    build("changed", hits=0, published=1)
    high.unlink()
    build("changed", hits=1, published=0)
    low.unlink()
    build("changed", hits=0, published=1, exit_code=1)
    build("still-missing", hits=1, published=0, exit_code=1)
    low.write_text("#define VOLATILE __TIME__\n")
    build("volatile", hits=0, published=0, unavailable=1)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--lito", required=True, type=Path)
    parser.add_argument("--llvm", type=Path, help="directory containing clang++, clang and llvm-ar")
    parser.add_argument("--work-dir", type=Path)
    args = parser.parse_args()
    if args.llvm:
        os.environ["PATH"] = str(args.llvm.resolve()) + os.pathsep + os.environ["PATH"]
    with tempfile.TemporaryDirectory(prefix="lito-lookup-", dir=args.work_dir) as work:
        check(Path(work).resolve(), args.lito.resolve())
