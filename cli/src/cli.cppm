module;
#include <rstd/enum.hpp>

export module lito.executable:cli;

import rstd;
import lito.driver;

using namespace rstd::prelude;

export namespace lito::cli
{

struct BuildOptions {
    Vec<String>                              examples;
    bool                                     all_examples {};
    Vec<String>                              arguments;
    Vec<String>                              packages;
    Option<lito::manifest::BuildProfileName> profile;
    Vec<String>                              targets;
    Option<PathBuf>                          build_directory;
    Option<PathBuf>                          outputs_json;
    bool                                     locked {};
    bool                                     offline {};
    bool                                     frozen {};
    Vec<PathBuf>                             source_bundles;
    bool                                     verbose {};
    Option<PathBuf>                          timing_file;
    bool                                     no_timing {};
    Option<usize>                            jobs;
    lito::package::FeatureSelection          features;
};

struct CleanOptions {
    Option<lito::manifest::BuildProfileName> profile;
    Option<PathBuf>                          build_directory;
};

struct CachePruneOptions {
    lito::BuildCachePruneRequest request;
    bool                         all {};
};

struct ScanOptions {
    PathBuf                                  source;
    Vec<String>                              packages;
    Option<lito::manifest::BuildProfileName> profile;
    Vec<String>                              targets;
    ScanOutputFormat                         format { ScanOutputFormat::Lito };
    bool                                     locked {};
    bool                                     offline {};
    bool                                     frozen {};
    Vec<PathBuf>                             source_bundles;
    lito::package::FeatureSelection          features;
};

struct DocOptions {
    Vec<String>                              packages;
    Option<lito::manifest::BuildProfileName> profile;
    Vec<String>                              targets;
    Option<PathBuf>                          output;
    Option<PathBuf>                          data_output;
    Option<PathBuf>                          publication_dir;
    Option<PathBuf>                          frontend;
    Option<PathBuf>                          litodoc_executable;
    bool                                     data_only {};
    bool                                     locked {};
    bool                                     offline {};
    bool                                     frozen {};
    Vec<PathBuf>                             source_bundles;
    bool                                     verbose {};
    Option<PathBuf>                          timing_file;
    bool                                     no_timing {};
    Option<usize>                            jobs;
    lito::package::FeatureSelection          features;
};

struct LintOptions {
    Vec<String>                              packages;
    Option<lito::manifest::BuildProfileName> profile;
    Vec<String>                              targets;
    Option<PathBuf>                          build_directory;
    Option<PathBuf>                          clang_tidy;
    Option<String>                           checks;
    Option<String>                           warnings_as_errors;
    bool                                     locked {};
    bool                                     offline {};
    bool                                     frozen {};
    Vec<PathBuf>                             source_bundles;
    bool                                     verbose {};
    Option<usize>                            jobs;
    lito::package::FeatureSelection          features;
};

struct InstallOptions {
    Option<String>                           source;
    Option<String>                           registry;
    Vec<String>                              packages;
    Option<lito::manifest::BuildProfileName> profile;
    Vec<String>                              binaries;
    Option<PathBuf>                          build_directory;
    InstallDestinationRequirement            destination;
    bool                                     no_build {};
    bool                                     force {};
    bool                                     locked {};
    bool                                     offline {};
    bool                                     frozen {};
    Vec<PathBuf>                             source_bundles;
    bool                                     verbose {};
    Option<PathBuf>                          timing_file;
    bool                                     no_timing {};
    Option<usize>                            jobs;
    lito::package::FeatureSelection          features;
};

struct TestOptions {
    Vec<String>                              packages;
    Option<lito::manifest::BuildProfileName> profile;
    Vec<String>                              targets;
    Option<PathBuf>                          build_directory;
    Vec<String>                              arguments;
    bool                                     locked {};
    bool                                     offline {};
    bool                                     frozen {};
    Vec<PathBuf>                             source_bundles;
    bool                                     no_run {};
    bool                                     verbose {};
    Option<PathBuf>                          timing_file;
    bool                                     no_timing {};
    Option<usize>                            jobs;
    lito::package::FeatureSelection          features;
};

struct BenchOptions {
    Vec<String>                              packages;
    Option<lito::manifest::BuildProfileName> profile;
    Vec<String>                              targets;
    Option<PathBuf>                          build_directory;
    Vec<String>                              arguments;
    bool                                     locked {};
    bool                                     offline {};
    bool                                     frozen {};
    Vec<PathBuf>                             source_bundles;
    bool                                     no_run {};
    bool                                     verbose {};
    Option<PathBuf>                          timing_file;
    bool                                     no_timing {};
    Option<usize>                            jobs;
    lito::package::FeatureSelection          features;
};

struct FormatOptions {
    Vec<String>         packages;
    bool                check {};
    lito::FormatBackend backend { lito::FormatBackend::ClangFormat };
};

struct UpdateOptions {
    bool         offline {};
    Vec<PathBuf> source_bundles;
};

struct TreeOptions {
    Vec<String>                              packages;
    Option<lito::manifest::BuildProfileName> profile;
    lito::package::FeatureSelection          features;
    lito::package::PackageSelectionPurpose   purpose {
        lito::package::PackageSelectionPurpose::Production
    };
    TreeRenderOptions render;
    bool              locked {};
    bool              offline {};
    bool              frozen {};
    Vec<PathBuf>      source_bundles;
};

struct FetchOptions {
    bool                            locked {};
    bool                            offline {};
    bool                            frozen {};
    Option<PathBuf>                 output;
    Option<usize>                   jobs;
    lito::package::FeatureSelection features;
};

struct InitOptions {
    Option<PathBuf> path;
    Option<String>  name;
};

struct AddOptions {
    String         source;
    Option<String> registry;
};

struct PackOptions {
    Option<String>  package;
    Option<String>  registry;
    Option<PathBuf> output;
    bool            list {};
};

struct PackRecipeOptions {
    Vec<String>                              packages;
    String                                   recipe;
    Option<PathBuf>                          output;
    Option<lito::manifest::BuildProfileName> profile;
    Option<PathBuf>                          build_directory;
    bool                                     no_build {};
    bool                                     locked {};
    bool                                     offline {};
    bool                                     frozen {};
    Vec<PathBuf>                             source_bundles;
    bool                                     verbose {};
    Option<usize>                            jobs;
    lito::package::FeatureSelection          features;
};

struct PublishOptions {
    Option<String> package;
    Option<String> registry;
};

struct LockExportOptions {
    lito::lock::LockExportFormat format { lito::lock::LockExportFormat::FlatpakSources };
    PathBuf                      output;
    Option<PathBuf>              cargo_lock;
};

struct ConfigGetOptions {
    Option<String> key;
};

struct ConfigSetOptions {
    String key;
    String value;
};

struct ConfigUnsetOptions {
    String key;
};

struct SdkListOptions {};

struct SdkInstallOptions {
    String version;
    bool   accept_license { false };
};

struct SdkActivateOptions {
    String version;
};

struct SdkDeactivateOptions {};

struct SdkUninstallOptions {
    String version;
};

struct RegistryInspectOptions {
    bool            capabilities {};
    Option<String>  protocol;
    Option<PathBuf> archive;
    Option<String>  request_json;
};

struct RegistryMaterializeOptions {
    String  protocol;
    PathBuf archive;
    String  request_json;
    PathBuf output;
};

class LockCommand {
    RSTD_ENUM(LockCommand, (Export, (LockExportOptions options;)))
};

class ConfigCommand {
    RSTD_ENUM(ConfigCommand,
              (Path),
              (Get, (ConfigGetOptions options;)),
              (Set, (ConfigSetOptions options;)),
              (Unset, (ConfigUnsetOptions options;)))
};

class SdkActionCommand {
    RSTD_ENUM(SdkActionCommand,
              (List, (SdkListOptions options;)),
              (Install, (SdkInstallOptions options;)),
              (Activate, (SdkActivateOptions options;)),
              (Deactivate, (SdkDeactivateOptions options;)),
              (Uninstall, (SdkUninstallOptions options;)))
};

class SdkCommand {
    RSTD_ENUM(SdkCommand,
              (Llvm, (SdkActionCommand command;)),
              (AndroidNdk, (SdkActionCommand command;)))
};

class RegistryCommand {
    RSTD_ENUM(RegistryCommand,
              (Inspect, (RegistryInspectOptions options;)),
              (Materialize, (RegistryMaterializeOptions options;)))
};

class CliCommand {
    RSTD_ENUM(CliCommand,
              (Build, (BuildOptions options;)),
              (Run, (BuildOptions options;)),
              (Clean, (CleanOptions options;)),
              (CachePrune, (CachePruneOptions options;)),
              (Install, (InstallOptions options;)),
              (Test, (TestOptions options;)),
              (Bench, (BenchOptions options;)),
              (Doc, (DocOptions options;)),
              (Lint, (LintOptions options;)),
              (Scan, (ScanOptions options;)),
              (Format, (FormatOptions options;)),
              (Update, (UpdateOptions options;)),
              (Fetch, (FetchOptions options;)),
              (Tree, (TreeOptions options;)),
              (Init, (InitOptions options;)),
              (Add, (AddOptions options;)),
              (Pack, (PackOptions options;)),
              (PackRecipe, (PackRecipeOptions options;)),
              (Publish, (PublishOptions options;)),
              (Lock, (LockCommand command;)),
              (Config, (ConfigCommand command;)),
              (Sdk, (SdkCommand command;)),
              (Registry, (RegistryCommand command;)))
};

class CliOutcome {
    RSTD_ENUM(CliOutcome,
              (Parsed,
               (PathBuf working_directory; bool no_config; bool use_env_flags;
                Vec<String>                                     config_overrides;
                CliCommand                                      command;)),
              (Exit, (String output; bool standard_error; i32 exit_code;)))
};

auto parse() -> CliOutcome;

} // namespace lito::cli
