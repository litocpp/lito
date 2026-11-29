module lito.driver:config.schema;

import rstd;
import rstd.toml;
import lito.core;
import lito.tools;
import :config.project;
import lito.system;

using namespace rstd::prelude;
using namespace rstd::literals;
using namespace lito::config;
using namespace lito::system;
using namespace lito::tools;
using PathBuf = rstd::path::PathBuf;
using Toml    = rstd::toml::Value;

auto normalize_host_tool_provider_shorthand(Toml& document) -> void;

auto decode_project_config(PathBuf               root,
                           const Toml&           document,
                           EnvironmentFlagPolicy environment_flags = EnvironmentFlagPolicy::Ignore,
                           Option<ProjectConfigDefaults> defaults  = None())
    -> ConfigResult<ProjectConfig>;

auto decode_host_tool_command_config(PathBuf                       root,
                                     const Toml&                   document,
                                     Option<ProjectConfigDefaults> defaults = None())
    -> ConfigResult<HostToolCommandConfig>;
