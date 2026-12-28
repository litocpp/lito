"""Exercise the Windows SDK store without fetching any proprietary archives."""

import argparse
import os
from pathlib import Path
import subprocess
import tempfile


def check(root, lito):
    def run(*args, error=None):
        result = subprocess.run([lito, "sdk", "windows", *args], cwd=root,
                                env=dict(os.environ, XDG_DATA_HOME=str(root / "data")),
                                text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                timeout=20)
        if error is None:
            assert result.returncode == 0, result.stdout
        else:
            assert result.returncode != 0 and error in result.stdout, result.stdout
        return result.stdout

    version = "10.0.26100.7705"
    store = root / "data/lito/windows"
    run("install", version, error="--accept-license")
    run("install", "../escape", "--accept-license", error="unavailable")
    assert not store.exists()
    assert version in run("list")
    runtime = root / "wrong.lib"
    runtime.write_bytes(b"wrong target")
    run("install", version, "--accept-license", "--builtins", runtime, error="SHA-256")
    prefix = store / version
    assert not prefix.exists()
    assert not list((store / ".staging").iterdir())
    prefix.mkdir()
    (prefix / "sdk.json").write_text("{}", encoding="utf-8")
    assert "invalid" in run("list").lower()
    run("install", version, "--accept-license", error="does not match")
    run("uninstall", version)
    assert not prefix.exists()
    outside = root / "outside"
    outside.mkdir()
    prefix.symlink_to(outside, target_is_directory=True)
    run("uninstall", version, error="directory")
    assert outside.is_dir()
    prefix.unlink()
    partial = store / ".removing" / version
    partial.mkdir()
    run("uninstall", version)
    assert not partial.exists()
    partial.mkdir()
    run("install", version, "--accept-license", "--builtins", runtime, error="SHA-256")
    assert not partial.exists() and not prefix.exists()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--lito", required=True, type=Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="lito-windows-sdk-") as work:
        check(Path(work), args.lito.resolve())
