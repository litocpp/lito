module;
#include <rstd/macro.hpp>

export module lito.driver:package.resolver;

import rstd;
import lito.core;
import lito.tools;
import lito.system;
import :source.manager;
import :registry.graph;

using namespace rstd::prelude;
using PathBuf = rstd::path::PathBuf;
using namespace lito::system;
using namespace lito::tools;
using namespace rstd::literals;
using StringSet = rstd::collections::BTreeMap<String, empty>;
using namespace lito;

using namespace lito::package;

export namespace lito::package
{

auto resolve_package_graph_with_environment_impl(
    ref<rstd::path::Path>                     requested_root,
    lito::source::SourceResolutionOptions     options,
    lito::tools::ToolResolver*                tool_resolver,
    const ResolvedProcessEnvironment&         environment,
    usize                                     jobs     = usize(1),
    lito::source::SourceEventSink             observer = {},
    Option<lito::workspace::WorkspaceCatalog> catalog  = None(),
    lito::registry::RegistryGraphProvider     registry = {}) -> PackageResult<ResolvedPackageGraph>;

auto resolve_package_graph_with_environment(
    ref<rstd::path::Path>                     requested_root,
    lito::source::SourceResolutionOptions     options,
    lito::tools::ToolResolver&                tool_resolver,
    const ResolvedProcessEnvironment&         environment,
    usize                                     jobs     = usize(1),
    lito::source::SourceEventSink             observer = {},
    Option<lito::workspace::WorkspaceCatalog> catalog  = None(),
    lito::registry::RegistryGraphProvider     registry = {}) -> PackageResult<ResolvedPackageGraph>;

auto resolve_package_graph(ref<rstd::path::Path>                 requested_root,
                           lito::source::SourceResolutionOptions options = {})
    -> PackageResult<ResolvedPackageGraph>;

} // namespace lito::package
