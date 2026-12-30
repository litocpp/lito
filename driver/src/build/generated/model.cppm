module;
#include <rstd/macro.hpp>

module lito.driver:build.generated.model;

import rstd;
import lito.core;
import lito.cpp;
import lito.system;
import :build.script.error;
import :build.action_graph;

using namespace rstd::prelude;
using namespace rstd::literals;
using namespace lito::system;

namespace lito
{

struct BuildScriptHandle {
    const void* identity {};
};

enum class GeneratedOutputKind
{
    Other,
    Header,
    Source,
    Directory,
};

struct DeclaredActionOutput {
    String              path;
    GeneratedOutputKind kind { GeneratedOutputKind::Other };
};

auto inferred_generated_output_kind(ref<str> path) noexcept -> GeneratedOutputKind {
    auto source    = PathBuf::from(path);
    auto extension = source.as_path().extension();
    if (extension.is_none()) return GeneratedOutputKind::Other;
    auto text = extension->to_str();
    if (text == Some("h"_str) || text == Some("hpp"_str) || text == Some("hh"_str) ||
        text == Some("hxx"_str) || text == Some("inc"_str) || text == Some("inl"_str))
        return GeneratedOutputKind::Header;
    if (text == Some("cpp"_str) || text == Some("cppm"_str)) return GeneratedOutputKind::Source;
    return GeneratedOutputKind::Other;
}

constexpr auto generated_output_kind_name(GeneratedOutputKind kind) noexcept -> ref<str> {
    switch (kind) {
    case GeneratedOutputKind::Other: return "file"_str;
    case GeneratedOutputKind::Header: return "header"_str;
    case GeneratedOutputKind::Source: return "source"_str;
    case GeneratedOutputKind::Directory: return "directory"_str;
    }
    return "file"_str;
}

struct GeneratedActionOutput {
    String                           package;
    PathBuf                          relative;
    String                           action_identity;
    usize                            producer {};
    GeneratedOutputKind              kind { GeneratedOutputKind::Other };
    cpp::GeneratedSourceAvailability availability {
        cpp::GeneratedSourceAvailability::BeforeHostTools
    };
};

struct ResolvedActionInput {
    PathBuf                 path;
    String                  digest;
    Option<usize>           producer;
    Option<BuildArtifactId> artifact;
};

struct ResolvedExternalSourceFile {
    const cpp::ExternalSourceRoot* source {};
    PathBuf                        relative;
    PathBuf                        path;
};

struct ResolvedActionTool {
    String                                 package;
    String                                 alias;
    String                                 identity;
    String                                 digest;
    PathBuf                                executable;
    Option<lito::package::PackageTargetId> target;
    Option<BuildArtifactId>                artifact;
};

struct ResolvedActionInputRoot {
    const cpp::ExternalSourceRoot* source {};
    PathBuf                        path;
};

struct NpmActionRoot {
    ResolvedActionInputRoot   input;
    const cpp::NpmSourceRoot* package;
};

struct NpmDependencySet {
    String             package;
    Vec<NpmActionRoot> roots;
};

enum class RegisteredActionKind
{
    Process,
    Write,
    Copy,
    CppLeadingPreamble,
    PluginOutputs,
};

enum class ActionDepfileFormat
{
    Make,
    NMake,
    Dxc,
};

struct PluginOutputSelection {
    cpp::TargetId target;
    String        plugin;
    String        name;
    String        version;
    String        extension;

    auto matches(const CompiledPluginOutput& output) const noexcept -> bool {
        return target == output.target && plugin == output.plugin.as_str() &&
               name == output.name.as_str();
    }
};

struct RegisteredAction {
    RegisteredActionKind             kind { RegisteredActionKind::Process };
    String                           package;
    String                           identity;
    String                           label;
    PathBuf                          working_directory;
    Option<ResolvedActionTool>       tool;
    Vec<ResolvedActionTool>          tools;
    Vec<ResolvedActionInputRoot>     input_roots;
    const NpmDependencySet*          npm {};
    Vec<String>                      arguments;
    Vec<ResolvedActionInput>         inputs;
    Vec<PathBuf>                     outputs;
    Vec<PathBuf>                     directory_outputs;
    Option<usize>                    output_working_directory;
    Option<usize>                    depfile_output;
    Option<usize>                    depfile_input;
    ActionDepfileFormat              depfile_format { ActionDepfileFormat::Make };
    Vec<PathBuf>                     depfile_roots;
    String                           content;
    Option<PluginOutputSelection>    plugin_outputs;
    Vec<cpp::TargetId>               consumers;
    usize                            batch { usize::MAX };
    cpp::GeneratedSourceAvailability availability {
        cpp::GeneratedSourceAvailability::BeforeHostTools
    };
};

struct ToolActionOutcome {
    bool                   changed { false };
    Vec<BuildScriptHandle> outputs;
};

struct PackageHostToolHandle {
    String                         package;
    lito::package::PackageTargetId target;
};

struct GeneratedActionWorkerResult {
    usize                    action {};
    BuildScriptResult<empty> outcome;
};

struct PublishedGeneratedAction {
    usize         action {};
    BuildActionId id;
};

struct DeclaredActionInput {
    Option<String>    path;
    BuildScriptHandle handle;
};
struct TargetScriptRequest {
    String package;
    String kind;
    String name;
};
struct WriteScriptRequest {
    String                   package;
    DeclaredActionOutput     output;
    String                   content;
    Vec<DeclaredActionInput> inputs;
};
struct CopyScriptRequest {
    String               package;
    DeclaredActionInput  input;
    DeclaredActionOutput output;
};
struct TransformScriptRequest {
    String                    package;
    String                    kind;
    BuildScriptHandle         input;
    Vec<DeclaredActionOutput> outputs;
};
struct ActionDepfileRequest {
    Option<i64> output;
    Option<i64> input;
    Vec<String> roots;
    String      format;
};
struct RunScriptRequest {
    BuildScriptHandle            tool;
    String                       package;
    String                       cwd;
    Vec<String>                  args;
    Vec<DeclaredActionInput>     inputs;
    Vec<DeclaredActionOutput>    outputs;
    Vec<BuildScriptHandle>       tools;
    Vec<BuildScriptHandle>       input_roots;
    Option<BuildScriptHandle>    npm;
    Option<i64>                  output_cwd;
    Option<ActionDepfileRequest> depfile;
};
struct ScriptDependencyInfo {
    String      alias;
    String      provider;
    String      version;
    String      identity;
    Vec<String> targets;
};
struct ScriptPreprocessorInfo {
    cpp::PreprocessorProjection projection;
    String                      compiler_flavor;
    String                      target;
};

} // namespace lito
