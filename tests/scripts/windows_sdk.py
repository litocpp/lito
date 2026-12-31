"""Exercise the Windows SDK store without fetching any proprietary archives."""

import argparse
import os
from pathlib import Path
import shutil
import subprocess
import tempfile


def check_webview_build(root, lito, version):
    (root / "lito.toml").write_text("""[package]
name = "webview-check"
version = "0.1.0"

[[bin]]
name = "webview-check"
sources = ["main.cpp"]
link-stdlib = false

[usage]
system-libraries = ["WebView2LoaderStatic", "version", "ole32", "uuid"]
""", encoding="utf-8")
    (root / "main.cpp").write_text("""#include <windows.h>
#include <WebView2.h>
#include <WebView2EnvironmentOptions.h>

int main() {
    LPWSTR version {};
    auto result = GetAvailableCoreWebView2BrowserVersionString(nullptr, &version);
    CoTaskMemFree(version);
    return FAILED(result);
}
""", encoding="utf-8")
    sdk = 'toolchain.sdk={kind="windows",version="' + version + '"}'
    subprocess.run([lito, "build", "--offline", "-c", sdk], cwd=root,
                   env=dict(os.environ, XDG_DATA_HOME=str(root / "data")),
                   check=True, timeout=60)


def check(root, lito, installed_sdk):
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

    if installed_sdk is None:
        return
    shutil.copytree(installed_sdk, prefix, symlinks=True)
    web = prefix / "webview2"
    for file in ["WebView2.h", "WebView2EnvironmentOptions.h"]:
        assert (web / "include" / file).is_file()
    loader = web / "lib/x86_64/WebView2LoaderStatic.lib"
    assert loader.is_file()
    assert not list(web.rglob("*.dll")) and not list(web.rglob("*.dll.lib"))
    assert "reused" in run("install", version, "--accept-license")
    check_webview_build(root, lito, version)
    component = web / "sdk.json"
    manifest = component.read_bytes()
    component.write_text("{}", encoding="utf-8")
    assert "invalid" in run("list").lower()
    run("install", version, "--accept-license", error="does not match")
    component.write_bytes(manifest)
    loader.rename(root / loader.name)
    assert "invalid" in run("list").lower()
    web.rename(root / "component")
    legacy = run("list")
    assert "installed" in legacy.lower() and "WebView2 SDK missing" in legacy
    web.symlink_to(root / "component", target_is_directory=True)
    run("install", version, "--accept-license", error="directory")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--lito", required=True, type=Path)
    parser.add_argument("--installed-sdk", type=Path,
                        help="also test a copy of an installed Windows SDK with WebView2")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="lito-windows-sdk-") as work:
        check(Path(work), args.lito.resolve(), args.installed_sdk)
