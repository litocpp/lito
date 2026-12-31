module;
#include <rstd/macro.hpp>

export module lito.toolchain.clang:preprocessor_provider;

import rstd;
import licrypto;
import lito.core;
import lito.frontend;
import :preprocessor_model;
import :preprocessor_query;

using namespace rstd::prelude;
using namespace rstd::literals;

export namespace lito::toolchain
{

auto include_candidate_path(ref<rstd::path::Path> directory,
                            ref<str>              name,
                            bool                  framework,
                            bool                  private_headers = false) -> PathBuf {
    if (! framework) return PathBuf::from(directory).join(PathBuf::from(name).as_path());

    auto parts = name.split_once("/"_str);
    if (parts.is_none() || parts->get<0>().is_empty() || parts->get<1>().is_empty()) {
        return PathBuf::from(directory).join(PathBuf::from(name).as_path());
    }

    auto framework_name   = parts->get<0>();
    auto framework_header = parts->get<1>();
    auto framework_bundle = rstd::format("{}.framework", framework_name);
    auto framework_headers =
        PathBuf::from(directory)
            .join(PathBuf::from(framework_bundle.as_str()).as_path())
            .join(PathBuf::from(private_headers ? "PrivateHeaders"_str : "Headers"_str).as_path());
    return framework_headers.join(PathBuf::from(framework_header).as_path());
}

class ClangIncludeResolver {
public:
    explicit ClangIncludeResolver(const PreprocessorEnvironment& environment)
        : environment_(environment) {}

    auto resolve(const preprocessor::IncludeRequest& request)
        -> preprocessor::Result<Option<preprocessor::IncludeResolution>> {
        auto dependency = frontend::IncludeLookupDependency {
            .kind                  = request.kind,
            .name                  = request.name.clone(),
            .including_path        = request.including_path.clone(),
            .previous_search_index = request.previous_search_index,
        };
        // Clang interprets backslashes in Windows header names even on a POSIX host.
        auto name       = request.name.as_str();
        auto normalized = String::make();
        if (environment_.semantic_context.windows_target && name.contains("\\"_str)) {
            while (auto part = name.split_once("\\"_str)) {
                normalized.push_str(part->get<0>());
                normalized.push_ascii('/');
                name = part->get<1>();
            }
            normalized.push_str(name);
            name = normalized.as_str();
        }
        auto next   = request.kind == preprocessor::IncludeKind::NextQuoted ||
                      request.kind == preprocessor::IncludeKind::NextAngled;
        auto quoted = request.kind == preprocessor::IncludeKind::Quoted ||
                      request.kind == preprocessor::IncludeKind::NextQuoted;
        auto start  = next && request.previous_search_index.is_some()
                          ? *request.previous_search_index + usize(1)
                          : usize {};
        if (quoted && ! next && start == usize {}) {
            auto parent = request.including_path.as_path().parent();
            if (parent.is_some()) {
                auto resolved =
                    candidate(*parent,
                              name,
                              usize {},
                              ! request.contexts.is_empty() && request.contexts[usize {}].system,
                              false,
                              dependency);
                if (resolved.is_err()) return resolved;
                if (resolved->is_some()) {
                    dependencies_.push(rstd::move(dependency));
                    return resolved;
                }
            }
            start = usize(1);
        }
        if (start == usize {}) start = usize(1);
        const auto from_angle_start = ! quoted && start == usize(1);
        for (auto index = start; index <= environment_.include_search.len(); ++index) {
            const auto& entry = environment_.include_search[index - usize(1)];
            if (from_angle_start && entry.quote_only) continue;
            auto resolved = candidate(
                entry.directory.as_path(), name, index, entry.system, entry.framework, dependency);
            if (resolved.is_err()) return resolved;
            if (resolved->is_some()) {
                dependencies_.push(rstd::move(dependency));
                return resolved;
            }
        }
        if (request.contexts.is_empty()) {
            auto resolved = subframework(request.including_path.as_path(), name, false, dependency);
            if (resolved.is_err()) return resolved;
            if (resolved->is_some()) {
                dependencies_.push(rstd::move(dependency));
                return resolved;
            }
        } else {
            for (const auto& context : request.contexts) {
                auto resolved =
                    subframework(context.path.as_path(), name, context.system, dependency);
                if (resolved.is_err()) return resolved;
                if (resolved->is_some()) {
                    dependencies_.push(rstd::move(dependency));
                    return resolved;
                }
            }
        }
        dependencies_.push(rstd::move(dependency));
        return Ok(None());
    }

    auto take_dependencies() -> Vec<frontend::IncludeLookupDependency> {
        return rstd::move(dependencies_);
    }

private:
    auto subframework(ref<rstd::path::Path>              context,
                      ref<str>                           name,
                      bool                               system,
                      frontend::IncludeLookupDependency& dependency)
        -> preprocessor::Result<Option<preprocessor::IncludeResolution>> {
        auto parts = name.split_once("/"_str);
        if (parts.is_none() || parts->get<0>().is_empty() || parts->get<1>().is_empty())
            return Ok(None());
        auto text = context.to_str();
        if (text.is_none()) return Ok(None());
        auto boundary = text->split_once(".framework"_str);
        if (boundary.is_none()) return Ok(None());
        auto rest = boundary->get<1>();
        if (! rest.starts_with("/"_str) && ! rest.starts_with("\\"_str)) return Ok(None());
        auto directory =
            PathBuf::from(rstd::format("{}.framework/Frameworks", boundary->get<0>()).as_str());
        // Clang leaves the normal search-directory cursor unset for subframeworks.
        return candidate(directory.as_path(), name, usize {}, system, true, dependency);
    }

    auto candidate(ref<rstd::path::Path>              directory,
                   ref<str>                           name,
                   usize                              search_index,
                   bool                               system,
                   bool                               framework,
                   frontend::IncludeLookupDependency& dependency)
        -> preprocessor::Result<Option<preprocessor::IncludeResolution>> {
        auto requested = include_candidate_path(directory, name, framework);
        auto result    = candidate_path(rstd::move(requested), search_index, system, dependency);
        if (result.is_err() || result->is_some() || ! framework ||
            name.split_once("/"_str).is_none())
            return result;
        return candidate_path(
            include_candidate_path(directory, name, true, true), search_index, system, dependency);
    }

    auto candidate_path(PathBuf                            requested,
                        usize                              search_index,
                        bool                               system,
                        frontend::IncludeLookupDependency& dependency)
        -> preprocessor::Result<Option<preprocessor::IncludeResolution>> {
        auto exists = frontend::lookup_candidate_exists(requested.as_path());
        if (exists.is_err()) {
            return Err(
                preprocessor::Error::make(rstd::format("cannot inspect include candidate '{}': {}",
                                                       requested.as_path(),
                                                       rstd::move(exists).unwrap_err())));
        }
        if (! *exists) {
            dependency.missing_candidates.push(requested.clone());
            return Ok(None());
        }
        auto canonical = rstd::fs::canonicalize(requested.as_path());
        if (canonical.is_err()) {
            return Err(
                preprocessor::Error::make(rstd::format("cannot resolve include candidate '{}': {}",
                                                       requested.as_path(),
                                                       rstd::move(canonical).unwrap_err())));
        }
        auto canonical_path = rstd::move(canonical).unwrap();
        dependency.resolved = Some(frontend::ResolvedIncludeCandidate {
            .requested_path = requested.clone(),
            .canonical_path = canonical_path.clone(),
            .search_index   = search_index,
        });
        return Ok(Some(preprocessor::IncludeResolution {
            .path         = rstd::move(canonical_path),
            .search_index = search_index,
            .system       = system,
        }));
    }

    const PreprocessorEnvironment&         environment_;
    Vec<frontend::IncludeLookupDependency> dependencies_;
};

class ClangEmbedResolver {
public:
    explicit ClangEmbedResolver(const PreprocessorEnvironment& environment)
        : environment_(environment) {}

    auto resolve(const preprocessor::EmbedRequest& request)
        -> preprocessor::Result<Option<preprocessor::EmbedResolution>> {
        auto dependency = frontend::EmbedLookupDependency {
            .kind           = request.kind,
            .name           = request.name.clone(),
            .including_path = request.including_path.clone(),
        };
        if (request.kind == preprocessor::EmbedKind::Quoted) {
            auto parent = request.including_path.as_path().parent();
            if (parent.is_some()) {
                auto resolved =
                    candidate(*parent, request.name.as_str(), usize {}, false, dependency);
                if (resolved.is_err()) return resolved;
                if (resolved->is_some()) {
                    dependencies_.push(rstd::move(dependency));
                    return resolved;
                }
            }
        }
        for (auto index = usize(1); index <= environment_.include_search.len(); ++index) {
            const auto& entry = environment_.include_search[index - usize(1)];
            if (request.kind != preprocessor::EmbedKind::Quoted && entry.quote_only) continue;
            auto resolved = candidate(entry.directory.as_path(),
                                      request.name.as_str(),
                                      index,
                                      entry.framework,
                                      dependency);
            if (resolved.is_err()) return resolved;
            if (resolved->is_some()) {
                dependencies_.push(rstd::move(dependency));
                return resolved;
            }
        }
        dependencies_.push(rstd::move(dependency));
        return Ok(None());
    }

    auto take_dependencies() -> Vec<frontend::EmbedLookupDependency> {
        return rstd::move(dependencies_);
    }

private:
    auto candidate(ref<rstd::path::Path>            directory,
                   ref<str>                         name,
                   usize                            search_index,
                   bool                             framework,
                   frontend::EmbedLookupDependency& dependency)
        -> preprocessor::Result<Option<preprocessor::EmbedResolution>> {
        auto requested = include_candidate_path(directory, name, framework);
        auto exists    = frontend::lookup_candidate_exists(requested.as_path());
        if (exists.is_err()) {
            return Err(
                preprocessor::Error::make(rstd::format("cannot inspect embed candidate '{}': {}",
                                                       requested.as_path(),
                                                       rstd::move(exists).unwrap_err())));
        }
        if (! *exists) {
            dependency.missing_candidates.push(requested.clone());
            return Ok(None());
        }
        auto canonical = rstd::fs::canonicalize(requested.as_path());
        if (canonical.is_err()) {
            return Err(
                preprocessor::Error::make(rstd::format("cannot resolve embed candidate '{}': {}",
                                                       requested.as_path(),
                                                       rstd::move(canonical).unwrap_err())));
        }
        auto metadata = rstd::fs::metadata(canonical->as_path());
        if (metadata.is_err()) {
            return Err(
                preprocessor::Error::make(rstd::format("cannot inspect embedded resource '{}': {}",
                                                       canonical->as_path(),
                                                       rstd::move(metadata).unwrap_err())));
        }
        if (! metadata->is_file()) {
            return Err(preprocessor::Error::make(rstd::format(
                "embedded resource '{}' is not a regular file", canonical->as_path())));
        }
        auto contents = rstd::fs::read(canonical->as_path());
        if (contents.is_err()) {
            return Err(
                preprocessor::Error::make(rstd::format("cannot read embedded resource '{}': {}",
                                                       canonical->as_path(),
                                                       rstd::move(contents).unwrap_err())));
        }
        auto canonical_path = rstd::move(canonical).unwrap();
        dependency.resolved = Some(frontend::ResolvedEmbedCandidate {
            .requested_path = requested.clone(),
            .canonical_path = canonical_path.clone(),
            .search_index   = search_index,
        });
        return Ok(Some(preprocessor::EmbedResolution {
            .path         = rstd::move(canonical_path),
            .search_index = search_index,
            .size         = contents->len().as_cast<u64>(),
            .digest       = rstd_try(
                licrypto::sha256_hex(contents->as_slice()).map_err([](licrypto::Error error) {
                    return preprocessor::Error::make(
                        rstd::format("cannot hash embed contents: {}", error));
                })),
        }));
    }

    const PreprocessorEnvironment&       environment_;
    Vec<frontend::EmbedLookupDependency> dependencies_;
};

class ClangBuiltinProvider {
public:
    ClangBuiltinProvider(const PreprocessorEnvironment&            environment,
                         ref<rstd::path::Path>                     working_directory,
                         const system::ResolvedProcessEnvironment& process_environment)
        : environment_(environment),
          working_directory_(PathBuf::from(working_directory)),
          process_environment_(rstd::addressof(process_environment)) {}

    auto predefined_macros() -> preprocessor::Result<Vec<preprocessor::PredefinedMacroOperation>> {
        auto definitions =
            environment_.builtin_environment->definitions.iter()
                .chain(environment_.native_definitions.iter())
                .map([](auto definition) {
                    return preprocessor::PredefinedMacroOperation::define(definition->clone());
                });
        auto command_line = environment_.command_line_macros.iter().map([](auto operation) {
            if (operation->kind == preprocessor::PredefinedMacroOperationKind::Define)
                return preprocessor::PredefinedMacroOperation::define(
                    operation->definition->clone());
            return preprocessor::PredefinedMacroOperation::undefine(operation->name.clone());
        });
        auto result       = rstd::move(definitions)
                                .chain(rstd::move(command_line))
                                .collect<Vec<preprocessor::PredefinedMacroOperation>>();
        return Ok(rstd::move(result));
    }

    auto evaluate(const preprocessor::BuiltinQueryKey& query) -> preprocessor::Result<i64> {
        auto native = native_capability(query, environment_.semantic_context);
        if (native.is_some()) return Ok(*native);
        auto key    = capability_key(query);
        auto cached = environment_.builtin_environment->capabilities.get(key.as_str());
        if (cached.is_some()) return Ok(**cached);
        if (target_capability(query) || library_builtin(query)) {
            auto state = environment_.queried_capabilities->state.lock().unwrap_unchecked();
            auto value = state->values.get(key.as_str());
            if (value.is_some()) return Ok(**value);
            ++state->processes;
            auto queried = query_clang_builtin_capability(environment_.query_command,
                                                          query,
                                                          environment_.semantic_context,
                                                          environment_.language,
                                                          working_directory_.as_path(),
                                                          *process_environment_);
            if (queried.is_err()) {
                return Err(preprocessor::Error::make(
                    rstd::format("cannot evaluate Clang builtin '{}({})': {}",
                                 query.name(),
                                 query.argument.as_str(),
                                 rstd::move(queried).unwrap_err())));
            }
            state->input_bytes += queried->input_bytes;
            state->output_bytes += queried->output_bytes;
            state->values.insert(rstd::move(key), queried->value);
            return Ok(queried->value);
        }
        return Ok(i64 {});
    }

    auto file_path(ref<str> path) -> Option<String> {
        return environment_.semantic_context.file_paths.remap(path);
    }

    auto text(preprocessor::BuiltinTextKind kind) -> preprocessor::Result<String> {
        const auto& value =
            kind == preprocessor::BuiltinTextKind::Date ? environment_.date : environment_.time;
        return Ok(value.clone());
    }

private:
    const PreprocessorEnvironment&            environment_;
    PathBuf                                   working_directory_;
    const system::ResolvedProcessEnvironment* process_environment_ {};
};

class ClangPragmaHandler {
public:
    auto handle(const preprocessor::PragmaRequest&)
        -> preprocessor::Result<preprocessor::PragmaOutcome> {
        return Ok(preprocessor::PragmaOutcome::Ignored);
    }
};

class DependencyEvents {
public:
    auto wants(preprocessor::EventKind kind) const -> bool {
        return kind == preprocessor::EventKind::IncludeResolved;
    }

    auto on_event(const preprocessor::Event& event) -> preprocessor::Result<empty> {
        if (event.kind != preprocessor::EventKind::IncludeResolved || event.path.is_none()) {
            return Ok(empty {});
        }
        auto text = event.path->as_path().to_str();
        if (text.is_none()) {
            return Err(preprocessor::Error::at("resolved include path is not valid UTF-8"_Str,
                                               event.location));
        }
        if (! paths_.contains_key(*text)) {
            paths_.insert(String::make(*text), empty {});
            headers_.push(event.path->clone());
        }
        return Ok(empty {});
    }

    auto take_headers() -> Vec<PathBuf> {
        auto result = rstd::move(headers_);
        headers_    = Vec<PathBuf>::make();
        paths_      = rstd::collections::BTreeMap<String, empty>::make();
        return result;
    }

private:
    rstd::collections::BTreeMap<String, empty> paths_;
    Vec<PathBuf>                               headers_;
};

} // namespace lito::toolchain
