"""Exercise compiler plugin outputs and generated C++ consumption through the Lito CLI."""

import argparse
import json
from pathlib import Path
import subprocess
import sys
import tempfile


PLUGIN = r'''
#include <clang/AST/ASTConsumer.h>
#include <clang/AST/ASTContext.h>
#include <clang/AST/Decl.h>
#include <clang/Frontend/FrontendPluginRegistry.h>
#include <fstream>
import lito.plugin;

static llvm::StringRef exported_component(clang::ASTContext& context) {
    using namespace lito::plugin;
    const auto functions = exported_functions(context);
    if (functions.size() != 2 || functions[0]->getNumParams() != 4 || functions[1]->getNumParams() != 1)
        return {};
    const auto& fn = *functions[0];
    auto name = fn.getName();
    if (name != functions[1]->getName() || !name.consume_front("component_") ||
        module_name(fn) != "example.producer" || target_triple(context).empty() ||
        declaration_location(fn).getLine() != 117)
        return {};
    auto arg = [&](unsigned i) { return fn.getParamDecl(i)->getType(); };
    const auto& record = *arg(0)->getAsCXXRecordDecl();
    if (!is_exported_tag(record) || !is_field_aggregate(record) ||
        is_field_aggregate(*arg(1)->getAsCXXRecordDecl()) ||
        !has_distinct_values(*arg(2)->getAsEnumDecl()) || has_distinct_values(*arg(3)->getAsEnumDecl()))
        return {};
    return name;
}

class Emit final : public clang::ASTConsumer {
    std::string components;
    std::string audit;

public:
    Emit(std::string components, std::string audit)
        : components(std::move(components)), audit(std::move(audit)) {}

    void HandleTranslationUnit(clang::ASTContext& context) override {
        if (components.empty() && audit.empty()) return;
        for (auto* decl : context.getTranslationUnitDecl()->decls()) {
            auto* alias = llvm::dyn_cast<clang::TypeAliasDecl>(decl);
            if (!alias || alias->isFromASTFile()) continue;
            auto name = alias->getName();
            if (!name.consume_front("component_")) continue;
            if (name == "from_exports") {
                name = exported_component(context);
                if (name.empty())
                    return lito::plugin::report_error(context.getDiagnostics(), alias->getLocation(),
                                                       "unexpected plugin SDK declaration results");
            }
            std::ofstream(components) << name.str();
            if (name != "16") std::ofstream(audit) << "audit:" << name.str();
            return;
        }
        std::ofstream(components) << "0";
        std::ofstream(audit) << "audit:0";
    }
};

class ExamplePlugin final : public clang::PluginASTAction {
    std::string components;
    std::string audit;

public:
    bool ParseArgs(const clang::CompilerInstance&, const std::vector<std::string>& args) override {
        for (const auto& arg : args) {
            llvm::StringRef value(arg);
            if (value.consume_front("output=components=")) components = value.str();
            else if (value.consume_front("output=audit=")) audit = value.str();
            else return false;
        }
        return true;
    }

    std::unique_ptr<clang::ASTConsumer> CreateASTConsumer(
        clang::CompilerInstance&, llvm::StringRef) override {
        return std::make_unique<Emit>(components, audit);
    }

    ActionType getActionType() override { return AddBeforeMainAction; }
};

static clang::FrontendPluginRegistry::Add<ExamplePlugin> plugin("example-plugin", "emit components");
'''

SCRIPT = r'''local target = lito.target({kind="bin", name="consumer"})
local function selected()
  return lito.plugin_outputs(target, "producer", "example-plugin", "components")
end
local units = selected()
assert(units == selected())
local result = lito.run({
  tool=lito.tool("python"), cwd=".", inputs={units}, outputs={"generated.cppm"},
  args={"-c", [[
from pathlib import Path
import sys

source, output = map(Path, sys.argv[1:])
assert source.is_dir(), f"expected a directory input, received {source} in {Path.cwd()}"
values = sorted(int(item.read_text()) for item in source.rglob("*") if item.is_file())
output.write_text('export module example.app:generated;\n'
                  'import helpers.extra;\n'
                  'export const char* components() { return label("' + ','.join(map(str, values)) + '"); }\n')
]], "@INPUT:1@", "@OUTPUT@"}
})
lito.target_add_generated_source(target, result.outputs[1])
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--lito", type=Path, required=True)
    parser.add_argument("--llvm", type=Path, help="directory containing clang++, clang and llvm-ar")
    parser.add_argument("--work-dir", type=Path, help="parent of the isolated test directory")
    args = parser.parse_args()
    root = Path(tempfile.mkdtemp(prefix="lito-plugin=outputs-", dir=args.work_dir)).resolve()
    print(f"Plugin output test files in {root}", flush=True)
    project = root / "project"
    build = root / "build"
    report = root / "outputs.json"
    command = [args.lito.resolve(), "build", "--offline", "--profile", "release",
               "--build-dir", build, "--outputs-json", report, "-j", "4"]

    def write(name, text):
        path = project / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text, encoding="utf-8")

    if args.llvm:
        write(".lito/config.toml",
              f'[environment]\nappend-path = [{json.dumps(str(args.llvm.resolve()))}]\n')
    manifest = f'''[package]
name = "consumer"
version = "0.1.0"

[[bin]]
name = "consumer"
module = "example.app"
sources = ["app.cppm", "main.cpp"]
link-stdlib = false

[dependencies]
producer = {{ path = "producer" }}
helpers = {{ path = "helpers" }}

[build-tools.python]
path = {json.dumps(sys.executable)}

[profile.base]
exceptions = false
rtti = false
'''
    write("lito.toml", manifest)
    write("app.cppm", "export module example.app;\nimport example.producer;\nexport import :generated;\n")
    write("main.cpp", '''#include <stdio.h>
import example.app;
int main() { return puts(components()) < 0; }
''')
    write("build.lua", SCRIPT)
    write("helpers/lito.toml", '''[package]
name = "helpers"
version = "0.1.0"

[lib]
name = "helpers"
module = "helpers"
archive = "helpers"
''')
    write("helpers/src/lib.cppm", "export module helpers;\nexport using Value = int;\n")
    write("helpers/src/extra.cppm", "export module helpers.extra;\nexport const char* label(const char*);\n")
    write("helpers/src/extra.cpp", '''module helpers.extra;
const char* label(const char* value) { return value; }
''')
    write("plugin/lito.toml", '''[package]
name = "example-plugin"
version = "0.1.0"

[plugin]
module = "example.plugin"
sources = ["plugin.cppm", "emit.cpp"]

[plugin.outputs]
components = { extension = "componentunit", version = 1 }
audit = { extension = "auditunit", version = 2 }
''')
    write("plugin/plugin.cppm", "export module example.plugin;\n")
    write("plugin/emit.cpp", PLUGIN)

    def select(*sources, explicit=True, macro=False):
        provider = 'example-macro = { path = "../provider" }' if macro else ""
        source_list = 'sources = ' + json.dumps(["producer.cppm", *sources]) if explicit else ""
        write("producer/lito.toml", f'''[package]
name = "producer"
version = "0.1.0"

[lib]
name = "producer"
module = "example.producer"
archive = "producer"
{source_list}

[dependencies]
example-plugin = {{ path = "../plugin" }}
helpers = {{ path = "../helpers" }}
{provider}
''')

    write("producer/producer.cppm", '''export module example.producer;
import helpers;
using component_from_exports = Value;
export namespace api {
struct Outer { struct Point { Value x; }; };
struct Bits { unsigned tag : 2; };
enum class Mode { A = -1, B = 1 };
enum class Alias { A, B = 0 };
#line 117
int component_1(Outer::Point, Bits, Mode, Alias);
int component_1(Outer::Point, Bits, Mode, Alias) { return 0; }
int component_1(int);
template<class T> int generic(T);
consteval int constant() { return 0; }
int removed() = delete;
int variadic(...);
}
int hidden();
''')
    write("producer/first.cpp", "using component_2 = int;\n")
    write("producer/second.cpp", "using component_4 = int;\n")

    def run(label, expected=None, *, error=None, warm=False, repaired=False):
        result = subprocess.run(command, cwd=project, text=True, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT)
        (root / f"{label}.log").write_text(result.stdout, encoding="utf-8")
        if error is not None:
            assert result.returncode != 0 and error in result.stdout, result.stdout
            return
        assert result.returncode == 0, result.stdout
        if warm:
            assert "0 compiled" in result.stdout, result.stdout
        if warm or repaired:
            assert "[build-tool-run]" not in result.stdout, result.stdout
        artifacts = json.loads(report.read_text(encoding="utf-8"))["artifacts"]
        executable, = (file["path"] for item in artifacts
                       if item["package"] == "consumer" and item["kind"] == "bin"
                       for file in item["files"] if file["role"] == "runtime")
        actual = subprocess.check_output([executable], cwd=project, text=True).strip()
        assert actual == expected, (label, expected, actual)

    select("first.cpp")
    run("initial", "1,2")
    run("cached", "1,2", warm=True)
    audit, = (path for path in build.rglob("*.auditunit") if path.read_bytes() == b"audit:2")
    audit.unlink()
    run("deleted", "1,2", repaired=True)
    assert audit.read_bytes() == b"audit:2"
    audit.write_bytes(b"audit:9")
    run("corrupt", "1,2", repaired=True)
    assert audit.read_bytes() == b"audit:2"

    select("first.cpp", "second.cpp")
    run("added", "1,2,4")
    select("second.cpp")
    run("removed", "1,4")
    write("producer/second.cpp", "using component_8 = int;\n")
    run("changed", "1,8")
    write("producer/second.cpp", "using component_16 = int;\n")
    run("incomplete", error="did not produce a regular output 'audit'")
    assert not any(file.read_bytes() == b"16" for file in build.rglob("*.componentunit"))
    write("producer/second.cpp", "using component_9 = int;\n")
    run("recovered", "1,9")

    for label, old, unknown in [
        ("unknown-role", "components", "missing-role"),
        ("unknown-plugin", "example-plugin", "missing-plugin"),
        ("self", "producer", "consumer"),
    ]:
        write("build.lua", SCRIPT.replace(f'"{old}"', f'"{unknown}"', 1))
        run(label, error="not a direct library dependency" if label == "self" else unknown)

    write("lito.toml", manifest + '''
[lib]
name = "feedback"
module = "example.feedback"
archive = "feedback"
sources = ["feedback.cppm"]

[dependencies.example-plugin]
path = "plugin"
''')
    write("feedback.cppm", "export module example.feedback;\nusing component_10 = int;\n")
    cycle = SCRIPT.replace('"producer"', '"consumer"').replace("example.app", "example.feedback")
    feedback = 'lito.target({kind="lib", name="feedback"})'
    write("build.lua", cycle.replace("target, result.outputs", f"{feedback}, result.outputs"))
    run("cycle", error="plugin output generation cycle: target 'consumer::lib::feedback'")

    write("provider/lito.toml", '''[package]
name = "example-macro"
version = "0.1.0"

[pmacro]
module = "example.macro"
sources = ["macro.cppm"]
''')

    def expand(value):
        write("provider/macro.cppm", f'''export module example.macro;
import std;
import pmacro;

[[pmacro::define]]
auto component(pmacro::FunctionInput, pmacro::Context& context) noexcept
    -> std::expected<pmacro::TokenStream, pmacro::Error> {{
    return context.parse("using component_{value} = int;");
}}
''')

    def macro_producer():
        select("second.cpp", macro=True)
        write("producer/producer.cppm", '''export module example.producer;
[[pmacro::invoke("example-macro::component")]];
''')

    def aggregate(kind, name, source):
        return f'''local owner = lito.target({{kind="{kind}", name="{name}"}})
local units = lito.plugin_outputs(owner, "producer", "example-plugin", "components")
local generated = lito.run({{
  tool=lito.tool("python"), cwd=".", inputs={{units}}, outputs={{"value.cpp"}},
  args={{"-c", [[
from pathlib import Path
import sys
source, output = map(Path, sys.argv[1:])
value = sum(int(item.read_text()) for item in source.rglob("*") if item.is_file())
output.write_text({source!r} % value)
]], "@INPUT:1@", "@OUTPUT@"}}
}})
lito.target_add_generated_source(owner, generated.outputs[1])
'''

    expand(11)
    macro_producer()
    intermediate = aggregate("lib", "feedback", "using component_%d = int;")
    write("build.lua", intermediate + SCRIPT.replace('"producer"', '"consumer"'))
    run("nested", "10,20")
    run("nested-cached", "10,20", warm=True)
    expand(15)
    run("nested-changed", "10,24")
    run("nested-recached", "10,24", warm=True)
    select("second.cpp")
    write("producer/producer.cppm",
          "export module example.producer;\nimport helpers;\nusing component_1 = Value;\n")
    write("lito.toml", manifest)
    write("build.lua", SCRIPT)
    run("final", "1,9")
    write("helpers/src/extra.cpp", '''module helpers.extra;
const char* label(const char*) { return "relinked"; }
''')
    run("relinked", "relinked")
    write("helpers/src/extra.cpp", "module helpers.extra;\nconst char* label(const char* value) { return value; }\n")
    select(explicit=False)
    write("producer/src/lib.cppm", "export module example.producer;\nusing component_1 = int;\n")
    write("producer/src/extra.cppm", "export module example.producer.extra;\nusing component_5 = int;\n")
    write("build.lua", SCRIPT.replace("import helpers.extra;", r"import helpers.extra;\nimport example.producer.extra;"))
    run("late-producer", error="after aggregation")
    write("producer/src/lib.cppm",
          "export module example.producer;\nimport example.producer.extra;\nusing component_1 = int;\n")
    run("complete-producer", "1,5")

    def generator(package, dependencies=""):
        content = f'''[package]
name = "{package}"
version = "0.1.0"

[[bin]]
name = "{package}"
host-tool = true
link-stdlib = false
sources = ["main.cpp"]
'''
        write(f"{package}/lito.toml", content + dependencies)

    def generate(package, dependency, output):
        return f'''local target = lito.target({{kind="bin", name="{package}"}})
local tool = lito.host_tool(target, "{dependency}", "{dependency}")
local result = lito.run({{tool=tool, cwd=".", inputs={{"main.cpp"}}, outputs={{"{output}"}},
                         args={{"@OUTPUT@"}}}})
lito.target_add_generated_source(target, result.outputs[1])
'''

    def seed(number):
        write("seed/main.cpp", f'''#include <stdio.h>
int main(int, char** argv) {{
    auto file = fopen(argv[1], "w");
    if (!file) return 1;
    fputs("int value() {{return {number};}}", file);
    return fclose(file);
}}
''')

    generator("seed")
    generator("generate", '[dependencies.seed]\npath = "../seed"\nusage = "tool"\n')
    write("generate/main.cpp", r'''#include <stdio.h>
int value();
int main(int, char** argv) {
    auto file = fopen(argv[1], "w");
    if (!file) return 1;
    fprintf(file, "export module example.app:generated;\n"
                  "export const char* components() { return \"%d\"; }\n", value());
    return fclose(file);
}
''')
    write("generate/build.lua", generate("generate", "seed", "value.cpp"))
    write("build.lua", generate("consumer", "generate", "generated.cppm"))
    host_manifest = (manifest.split("[dependencies]")[0] +
                     '[dependencies.generate]\npath = "generate"\nusage = "tool"\n')
    write("lito.toml", host_manifest)
    write("app.cppm", "export module example.app;\nexport import :generated;\n")
    seed(17)
    run("host-chain", "17")
    run("host-chain-cached", "17", warm=True)
    seed(26)
    run("host-chain-changed", "26")
    run("host-chain-recached", "26", warm=True)

    macro_producer()
    generator("generate", f'''
[dependencies.producer]
path = "../producer"

[build-tools.python]
path = {json.dumps(sys.executable)}
''')
    write("generate/build.lua", aggregate("bin", "generate", "int value() { return %d; }"))
    write("lito.toml", host_manifest + '''
[profile.release]
exceptions = true
host-exceptions = false
rtti = false
''')
    run("host-aggregate", "24")
    run("host-aggregate-cached", "24", warm=True)

    write("other/lito.toml", '''[package]
name = "other-macro"
version = "0.1.0"

[pmacro]
module = "other.macro"
sources = ["macro.cppm"]
''')
    write("other/macro.cppm", "export module other.macro;\n")
    other = '\n[dependencies.other-macro]\npath = "../other"\n'
    for directory, owner in [("provider", "pmacro provider 'example-macro'"),
                             ("plugin", "plugin 'example-plugin'")]:
        name = f"{directory}/lito.toml"
        original = (project / name).read_text(encoding="utf-8")
        write(name, original + other)
        run(f"reject-{directory}", error=f"{owner} cannot depend on pmacro provider 'other-macro'")
        write(name, original)

    for directory, dependency in [("provider", '\n[dependencies.helpers]\npath = "../helpers"\n'),
                                  ("helpers", other)]:
        with (project / directory / "lito.toml").open("a", encoding="utf-8") as package:
            package.write(dependency)
    run("reject-indirect",
        error="compiler extension library 'helpers' cannot depend on pmacro provider 'other-macro'")
    print("Plugin output checks passed")


if __name__ == "__main__":
    main()
