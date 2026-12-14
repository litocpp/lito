from pathlib import Path


def compile_plugin_sdk(run, flags, include, build):
    src = Path(__file__).resolve().parents[2] / "sdk" / "src"
    source_flags = flags + ["-isystem", str(include)]
    interface = build / "lito.plugin.pcm"
    run("sdk", source_flags + ["--precompile", str(src / "lib.cppm"), "-o", str(interface)])
    objects = []
    for source in (interface, src / "declaration.cpp", src / "tokens.cpp"):
        name = "sdk-" + source.stem
        command = flags if source == interface else source_flags
        run(name, command + ["-c", str(source), "-o", str(build / f"{name}.o")])
        objects.append(name)
    return objects
