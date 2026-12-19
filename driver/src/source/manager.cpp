module;
#include <rstd/enum.hpp>
#include <rstd/macro.hpp>

module lito.driver;

import :source.manager;

import rstd;
import licrypto;
import lito.core;
import lito.tools;
import lito.system;
import :source.acquisition;

using namespace rstd::prelude;
using PathBuf = rstd::path::PathBuf;
using namespace lito::system;
using namespace lito::tools;
using namespace rstd::literals;
using IndexMap = rstd::collections::BTreeMap<String, usize>;

using namespace lito::source;

auto path_components(ref<rstd::path::Path> path) -> SourceResult<Vec<String>> {
    auto result     = Vec<String>::make();
    auto components = path.components();
    for (auto component : components) {
        if (component.is_root_dir() || component.is_cur_dir()) continue;
        if (component.is_parent_dir()) {
            return Err(SourceError::Message(
                rstd::format("canonical path '{}' contains a parent component", path)));
        }
        auto text = component.as_os_str().to_str();
        if (text.is_none()) {
            return Err(SourceError::Message(
                rstd::format("canonical path '{}' contains a non-UTF-8 component", path)));
        }
        result.push(String::make(*text));
    }
    return Ok(rstd::move(result));
}

auto relative_path(ref<rstd::path::Path> root, ref<rstd::path::Path> target)
    -> SourceResult<PathBuf> {
    auto root_components   = path_components(root);
    auto target_components = path_components(target);
    if (root_components.is_err()) return Err(rstd::move(root_components).unwrap_err());
    if (target_components.is_err()) {
        return Err(rstd::move(target_components).unwrap_err());
    }
    auto  roots   = rstd::move(root_components).unwrap();
    auto  targets = rstd::move(target_components).unwrap();
    usize common {};
    while (common < roots.len() && common < targets.len() && roots[common] == targets[common]) {
        ++common;
    }
    auto relative = PathBuf::make();
    for (auto index = common; index < roots.len(); ++index) {
        relative.push(PathBuf::from(".."_str).as_path());
    }
    for (auto index = common; index < targets.len(); ++index) {
        relative.push(PathBuf::from(targets[index].as_str()).as_path());
    }
    return Ok(relative.is_empty() ? PathBuf::from("."_str) : rstd::move(relative));
}

template<typename T>
auto source_tool_result(ref<str> operation, lito::tools::ToolResult<T> result) -> SourceResult<T> {
    if (result.is_err()) {
        return Err(SourceError::Operation(
            operation.into(), Box<dyn<rstd::error::Error>>::make(rstd::move(result).unwrap_err())));
    }
    return Ok(rstd::move(result).unwrap());
}

auto GitRepositoryId::from_url(ref<str> url) -> SourceResult<GitRepositoryId> {
    auto source = url;
    auto end    = source.len();
    auto query  = source.find("?"_str);
    if (query.is_some() && *query < end) end = *query;
    auto fragment = source.find("#"_str);
    if (fragment.is_some() && *fragment < end) end = *fragment;
    source         = *source.get(usize {}, end);
    auto component = ""_str;
    auto scheme    = source.split_once("://"_str);
    if (scheme.is_some()) {
        auto path = scheme->get<1>().split_once("/"_str);
        if (path.is_some()) component = path->get<1>();
    } else {
        component = source;
    }
    while (component.ends_with("/"_str)) {
        component = *component.get(usize {}, component.len() - usize(1));
    }
    auto slash = component.rsplit_once("/"_str);
    if (slash.is_some()) component = slash->get<1>();
    if (slash.is_none() && scheme.is_none()) {
        auto colon = component.rsplit_once(":"_str);
        if (colon.is_some()) component = colon->get<1>();
    }
    auto without_suffix = component.strip_suffix(".git"_str);
    if (without_suffix.is_some()) component = *without_suffix;

    auto prefix = String::make();
    for (auto value : component) {
        if (prefix.len() == usize(32)) break;
        const auto ascii = value.to_primitive();
        const auto safe  = (ascii >= 'a' && ascii <= 'z') || (ascii >= 'A' && ascii <= 'Z') ||
                           (ascii >= '0' && ascii <= '9') || ascii == '-' || ascii == '_';
        prefix.push_ascii(safe ? static_cast<char>(ascii) : '-');
    }
    if (prefix.is_empty() || prefix.as_str() == "-"_str) {
        prefix = "repository"_Str;
    }
    constexpr usize lengths[] = { usize(16), usize(32), usize(48) };
    auto            digest    = rstd_try(licrypto::sha256_hex(url));
    auto            keys      = Vec<String>::make();
    for (auto length : lengths) {
        keys.push(rstd::format("{}-{}", prefix.as_str(), *digest.as_str().get(usize {}, length)));
    }
    auto short_hash = *digest.as_str().get(usize {}, lengths[0]);
    return Ok(GitRepositoryId { String::make(url), String::make(short_hash), rstd::move(keys) });
}

namespace lito::source
{

auto SourceManager::source_request_key(const EffectivePackageSource& source) -> String {
    if (source.is_Path()) {
        return rstd::format("path\n{}", source.as_Path().root.as_path());
    }
    const auto& git = source.as_Git();
    return git_requirement_identity(git.repository.url.as_str(), git.reference);
}

auto SourceManager::source_work_groups(const Vec<EffectiveSourceFetchRequest>& requests)
    -> Vec<Vec<usize>> {
    auto groups     = Vec<Vec<usize>>::make();
    auto git_groups = rstd::collections::BTreeMap<String, usize>::make();
    for (usize index {}; index < requests.len(); ++index) {
        if (requests[index].source.is_Git()) {
            // Workers sharing a short directory key must agree on its owner before writing.
            const auto& prefix   = requests[index].source.as_Git().repository.hash_prefix;
            auto        existing = git_groups.get(prefix.as_str());
            if (existing.is_some()) {
                groups[**existing].push(usize(index));
                continue;
            }
            git_groups.insert(prefix.clone(), groups.len());
        }
        auto group = Vec<usize>::make();
        group.push(usize(index));
        groups.push(rstd::move(group));
    }
    return groups;
}

auto SourceManager::absorb_entry(ManagedSourceEntry entry) -> usize {
    auto existing = source_identities_.get(entry.source.identity.as_str());
    if (existing.is_some()) return **existing;
    auto root_text = entry.source.root_directory.as_path().to_str();
    if (root_text.is_some()) {
        auto by_root = roots_.get(*root_text);
        if (by_root.is_some()) {
            return **by_root;
        }
    }
    auto index = entries_.len();
    if (root_text.is_some()) roots_.insert(String::make(*root_text), index);
    source_identities_.insert(entry.source.identity.clone(), index);
    entries_.push(rstd::move(entry));
    return index;
}

auto SourceManager::clone_external_outcome(const ExternalSourceFetchOutcome& outcome)
    -> ExternalSourceFetchOutcome {
    auto sources = outcome.sources.iter()
                       .map([this](auto source) {
                           return clone_source(*source);
                       })
                       .collect<Vec<ResolvedPackageSource>>();
    return ExternalSourceFetchOutcome {
        .acquired =
            AcquiredSource {
                .root      = outcome.acquired.root.clone(),
                .identity  = outcome.acquired.identity.clone(),
                .cacheable = outcome.acquired.cacheable,
            },
        .sources = rstd::move(sources),
    };
}

auto SourceManager::git_client(ref<str> source, ref<str> owner)
    -> SourceResult<lito::tools::GitClient> {
    if (git_.is_none()) {
        if (resolver_ == nullptr) {
            return Err(SourceError::Message(rstd::format(
                "existing-only source resolution cannot resolve Git for '{}'", source)));
        }
        const auto requirement = lito::tools::external_source_tool_requirement(
            lito::tools::HostToolCapability::GitCheckout, owner, source);
        auto resolved = resolver_->require(lito::tools::Tool::Git, requirement);
        if (resolved.is_err()) {
            return Err(SourceError::Operation(
                "resolve Git executable"_Str,
                Box<dyn<rstd::error::Error>>::make(rstd::move(resolved).unwrap_err())));
        }
        git_ = Some(rstd::move(resolved).unwrap().executable);
    }
    return Ok(lito::tools::GitClient(git_->clone(), *environment_));
}

auto SourceManager::emit_fetch(ref<str>              source,
                               ref<rstd::path::Path> destination,
                               rstd::time::Duration  elapsed,
                               bool                  completed) const noexcept -> void {
    if (observer_.notify == nullptr) return;
    observer_.notify(observer_.context,
                     SourceEvent {
                         .kind        = SourceEventKind::Fetch,
                         .source      = source,
                         .destination = destination,
                         .elapsed     = elapsed,
                         .completed   = completed,
                     });
}

auto SourceManager::bundle_checkout(ref<str> url, ref<str> commit, ref<str> owner, ref<str> source)
    -> SourceResult<Option<PathBuf>> {
    auto identity = git_fetch_identity(url, commit);
    auto located  = rstd_try(locate_source_bundle(options_.sources.source_bundles, identity));
    if (located.is_none()) return Ok(None());
    auto canonical = rstd::fs::canonicalize(located->as_path());
    if (canonical.is_err()) {
        return Err(SourceError::Io("resolve Git source bundle entry"_Str,
                                   PathBuf::from(located->as_path()),
                                   rstd::move(canonical).unwrap_err()));
    }
    auto git = rstd_try(
        git_client(source.is_empty() ? url : source, owner.is_empty() ? "Git"_str : owner));
    auto current = rstd_try(
        source_tool_result("inspect Git source bundle entry"_str,
                           git.head(canonical->as_path(), "Git source bundle inspection"_str)));
    if (current.as_str() != commit) {
        return Err(SourceError::Message(
            rstd::format("Git source bundle HEAD '{}' does not match locked commit '{}'",
                         current.as_str(),
                         commit)));
    }
    return Ok(Some(rstd::move(canonical).unwrap()));
}

auto SourceManager::patched_package_path(ref<str> source, ref<str> package)
    -> SourceResult<Option<ref<rstd::path::Path>>> {
    auto matched = Option<ref<rstd::path::Path>> {};
    for (const auto& patch : options_.sources.package_patches) {
        if (patch.source.as_str() != source || patch.package.as_str() != package) continue;
        if (matched.is_some()) {
            return Err(SourceError::Message(rstd::format(
                "source configuration contains more than one patch for package '{}' from '{}'",
                package,
                source)));
        }
        matched = Some(patch.path.as_path());
    }
    return Ok(matched);
}

auto SourceManager::patched_path(ref<str> url) -> SourceResult<Option<ref<rstd::path::Path>>> {
    auto matched = Option<ref<rstd::path::Path>> {};
    for (const auto& patch : options_.sources.patches) {
        if (patch.git.as_str() != url) continue;
        if (matched.is_some()) {
            return Err(SourceError::Message(
                rstd::format("source configuration contains more than one patch for '{}'", url)));
        }
        matched = Some(patch.path.as_path());
    }
    return Ok(matched);
}

auto SourceManager::canonical_path_source(ref<rstd::path::Path> requested)
    -> SourceResult<PathBuf> {
    auto canonical = rstd::fs::canonicalize(requested);
    if (canonical.is_err()) {
        return Err(SourceError::Io("resolve path source"_Str,
                                   PathBuf::from(requested),
                                   rstd::move(canonical).unwrap_err()));
    }
    return Ok(rstd::move(canonical).unwrap());
}

auto SourceManager::select_effective_source(const PackageSourceRequirement& requirement,
                                            ref<rstd::path::Path>           declaring_root,
                                            Option<ref<str>>                package)
    -> SourceResult<EffectivePackageSource> {
    if (requirement.is_Registry()) {
        return Err(SourceError::Message(
            "Registry dependency requires RegistrySourceResolver materialization"_Str));
    }
    if (requirement.is_Builtin()) {
        return Err(
            SourceError::Message("Builtin dependency requires builtin source resolution"_Str));
    }
    if (requirement.is_Path()) {
        auto requested = PathBuf::from(declaring_root).join(requirement.as_Path().path.as_path());
        return Ok(
            EffectivePackageSource::Path(rstd_try(canonical_path_source(requested.as_path()))));
    }
    const auto& git = requirement.as_Git();
    if (package.is_some()) {
        auto patch = rstd_try(patched_package_path(git.url.as_str(), *package));
        if (patch.is_some()) {
            return Ok(EffectivePackageSource::Path(rstd_try(canonical_path_source(*patch))));
        }
    }
    auto patch = rstd_try(patched_path(git.url.as_str()));
    if (patch.is_some()) {
        return Ok(EffectivePackageSource::Path(rstd_try(canonical_path_source(*patch))));
    }
    return Ok(EffectivePackageSource::Git(rstd_try(GitRepositoryId::from_url(git.url.as_str())),
                                          git.reference.clone()));
}

auto SourceManager::select_effective_request(PackageSourceFetchRequest request)
    -> SourceResult<EffectiveSourceFetchRequest> {
    auto source = rstd_try(select_effective_source(
        request.source, request.declaring_root.as_path(), Some(request.name.as_str())));
    return Ok(EffectiveSourceFetchRequest {
        .owner  = rstd::move(request.owner),
        .name   = rstd::move(request.name),
        .source = rstd::move(source),
    });
}

auto git_cache_metadata(ref<rstd::path::Path> path) -> SourceResult<Option<rstd::fs::Metadata>> {
    auto metadata = rstd::fs::symlink_metadata(path);
    if (metadata.is_ok()) return Ok(Some(rstd::move(metadata).unwrap()));
    auto error = rstd::move(metadata).unwrap_err();
    if (error.kind() == rstd::io::error::ErrorKind { rstd::io::error::ErrorKind::NotFound }) {
        return Ok(None());
    }
    return Err(
        SourceError::Io("inspect Git cache entry"_Str, PathBuf::from(path), rstd::move(error)));
}

enum class GitCheckoutState
{
    Vacant,
    StaleReceipt,
    Unverified,
    Occupied,
    Ready
};

auto inspect_git_checkout(const GitCheckoutPaths& paths, ref<str> expected)
    -> SourceResult<GitCheckoutState> {
    auto receipt = rstd_try(git_cache_metadata(paths.receipt.as_path()));
    if (receipt.is_some()) {
        if (! receipt->is_file()) {
            return Err(SourceError::Message(rstd::format(
                "Git checkout receipt '{}' must be an ordinary file", paths.receipt.as_path())));
        }
        auto contents = rstd::fs::read_to_string(paths.receipt.as_path());
        if (contents.is_err()) {
            return Err(SourceError::Io("read Git checkout receipt"_Str,
                                       paths.receipt.clone(),
                                       rstd::move(contents).unwrap_err()));
        }
        if (contents->as_str() != expected) return Ok(GitCheckoutState::Occupied);
    }
    auto directory = rstd_try(git_cache_metadata(paths.directory.as_path()));
    if (directory.is_none()) {
        return Ok(receipt.is_some() ? GitCheckoutState::StaleReceipt : GitCheckoutState::Vacant);
    }
    if (! directory->is_dir()) {
        return Err(SourceError::Message(
            rstd::format("Git checkout '{}' must be a directory", paths.directory.as_path())));
    }
    return Ok(receipt.is_some() ? GitCheckoutState::Ready : GitCheckoutState::Unverified);
}

auto canonical_git_checkout(ref<rstd::path::Path> checkout) -> SourceResult<PathBuf> {
    auto canonical = rstd::fs::canonicalize(checkout);
    if (canonical.is_err()) {
        return Err(SourceError::Io("resolve Git checkout"_Str,
                                   PathBuf::from(checkout),
                                   rstd::move(canonical).unwrap_err()));
    }
    return Ok(rstd::move(canonical).unwrap());
}

auto git_checkout_receipt(ref<str> url, ref<str> commit) -> String {
    return rstd::format("lito-git-checkout-v1\n{}\n{}\n", url, commit);
}

constexpr usize git_commit_lengths[] = { usize(12), usize(20), usize(40) };

auto SourceManager::cached_git_checkout(const GitRepositoryId& id, ref<str> commit)
    -> SourceResult<Option<PathBuf>> {
    if (! git_commit_is_valid(commit)) return Ok(None());
    auto session = rstd_try(source_cache_session());
    auto cache   = session.open_git_cache();
    if (cache.is_err()) return Err(rstd::into<SourceError>(rstd::move(cache).unwrap_err()));
    auto expected = git_checkout_receipt(id.url.as_str(), commit);
    for (const auto& key : id.keys) {
        auto parent   = cache->checkout_root(key.as_str());
        auto metadata = rstd_try(git_cache_metadata(parent.as_path()));
        if (metadata.is_none() || ! metadata->is_dir()) continue;
        for (auto length : git_commit_lengths) {
            auto paths = cache->checkout_paths(key.as_str(), *commit.get(usize {}, length));
            if (rstd_try(inspect_git_checkout(paths, expected.as_str())) ==
                GitCheckoutState::Ready) {
                return Ok(Some(rstd_try(canonical_git_checkout(paths.directory.as_path()))));
            }
        }
    }
    return Ok(None());
}

auto SourceManager::prepared_exact_git_input(const GitRepositoryId& id,
                                             Option<ref<str>>       commit,
                                             ref<str>               owner,
                                             ref<str>               source)
    -> SourceResult<Option<ResolvedGitInput>> {
    if (commit.is_none()) return Ok(None());
    auto bundled = rstd_try(bundle_checkout(id.url.as_str(), *commit, owner, source));
    if (bundled.is_some()) {
        return Ok(Some(ResolvedGitInput {
            .kind   = ResolvedGitInput::Kind::SourceBundle,
            .commit = String::make(*commit),
            .path   = rstd::move(bundled).unwrap(),
        }));
    }
    auto cached = rstd_try(cached_git_checkout(id, *commit));
    if (cached.is_none()) return Ok(None());
    return Ok(Some(ResolvedGitInput {
        .kind   = ResolvedGitInput::Kind::Cache,
        .commit = String::make(*commit),
        .path   = rstd::move(cached).unwrap(),
    }));
}

auto SourceManager::prepared_git_input(const EffectiveSourceFetchRequest& request)
    -> SourceResult<Option<ResolvedGitInput>> {
    if (! request.source.is_Git()) return Ok(None());
    const auto& git = request.source.as_Git();
    auto        selection =
        rstd_try(select_git_source(options_, git.repository.url.as_str(), git.reference));
    auto commit = selection.exact_commit.is_some() ? Some(selection.exact_commit->as_str())
                                                   : Option<ref<str>> {};
    return prepared_exact_git_input(
        git.repository, commit, request.owner.as_str(), request.name.as_str());
}

auto SourceManager::prepare_frontier_inputs(const Vec<EffectiveSourceFetchRequest>& requests)
    -> SourceResult<Vec<Option<ResolvedGitInput>>> {
    auto inputs      = Vec<Option<ResolvedGitInput>>::with_capacity(requests.len());
    auto needs_cache = false;
    for (const auto& request : requests) {
        auto input = rstd_try(prepared_git_input(request));
        if (request.source.is_Git() && input.is_none()) needs_cache = true;
        inputs.push(rstd::move(input));
    }
    if (needs_cache) (void)rstd_try(source_cache_session());

    auto git_request = Option<usize> {};
    for (usize index {}; index < requests.len(); ++index) {
        const auto& request = requests[index];
        if (! request.source.is_Git()) continue;
        if (inputs[index].is_none()) {
            if (git_request.is_none()) git_request = Some(usize(index));
            continue;
        }
        if (inputs[index]->kind != ResolvedGitInput::Kind::Cache) continue;
        const auto requirement = lito::tools::external_source_tool_requirement(
            lito::tools::HostToolCapability::GitCheckout,
            request.owner.is_empty() ? "Git"_str : request.owner.as_str(),
            request.name.is_empty() ? request.source.as_Git().repository.url.as_str()
                                    : request.name.as_str());
        if (resolver_ != nullptr) {
            resolver_->report_not_required(requirement, "Git checkout cache is reusable"_str);
        }
    }
    if (git_request.is_some() && git_.is_none()) {
        const auto& request = requests[*git_request];
        (void)rstd_try(git_client(request.name.is_empty()
                                      ? request.source.as_Git().repository.url.as_str()
                                      : request.name.as_str(),
                                  request.owner.is_empty() ? "Git"_str : request.owner.as_str()));
    }
    return Ok(rstd::move(inputs));
}

auto SourceManager::source_cache_session() -> SourceResult<SourceCacheSession> {
    if (cache_session_.is_none()) {
        auto root = LitoDataRoot::resolve();
        if (root.is_err()) {
            return Err(rstd::into<SourceError>(rstd::move(root).unwrap_err()));
        }
        auto acquired = options_.materialization == SourceMaterializationPolicy::ExistingOnly
                            ? root->open_source_cache()
                            : root->acquire_source_cache();
        if (acquired.is_err()) {
            return Err(rstd::into<SourceError>(rstd::move(acquired).unwrap_err()));
        }
        cache_session_ = Some(rstd::move(acquired).unwrap());
    }
    return Ok(cache_session_->clone());
}

auto SourceManager::fetch(ref<rstd::path::Path> repository, ref<str> url, ref<str> revision)
    -> SourceResult<String> {
    auto local_reference =
        rstd::format("refs/lito/fetch/{}", rstd_try(licrypto::sha256_hex(revision)).as_str());
    auto source = rstd::format("{}#{}", url, revision);
    auto git    = rstd_try(git_client(url));
    emit_fetch(source.as_str(), repository);
    auto started = rstd::time::Instant::now();
    auto fetched = source_tool_result("fetch Git source"_str,
                                      git.fetch(repository, revision, local_reference.as_str()));
    emit_fetch(source.as_str(), repository, started.elapsed(), true);
    if (fetched.is_err()) return Err(rstd::move(fetched).unwrap_err());
    return Ok(rstd::move(local_reference));
}

auto git_fetch_revision(const GitReference& reference, Option<ref<str>> exact) -> String {
    if (exact.is_some()) return String::make(*exact);
    if (reference.kind == GitReferenceKind::Branch) {
        return rstd::format("refs/heads/{}", reference.value.as_str());
    }
    if (reference.kind == GitReferenceKind::Tag) {
        return rstd::format("refs/tags/{}", reference.value.as_str());
    }
    if (reference.kind == GitReferenceKind::Rev) return reference.value.clone();
    return "HEAD"_Str;
}

auto SourceManager::resolve_revision(const GitCacheLayout&  layout,
                                     const GitRepositoryId& id,
                                     const GitReference&    reference,
                                     Option<ref<str>> exact) -> SourceResult<CachedGitRevision> {
    auto url = id.url.as_str();
    auto git = rstd_try(git_client(url));
    for (const auto& key : id.keys) {
        auto path     = layout.repository(key.as_str());
        auto metadata = rstd_try(git_cache_metadata(path.as_path()));
        if (metadata.is_some()) {
            if (! metadata->is_dir()) continue;
            auto origin = rstd_try(source_tool_result("inspect Git cache remote"_str,
                                                      git.remote_origin(path.as_path())));
            if (origin.is_none() || origin->as_str() != url) continue;
        }

        const auto present =
            metadata.is_some() && exact.is_some() &&
            rstd_try(source_tool_result("inspect Git object"_str,
                                        git.commit_exists(path.as_path(), *exact)));
        if (! present && options_.sources.network == NetworkPolicy::Offline) {
            return Err(SourceError::Message(
                rstd::format("offline source resolution cannot fetch Git source '{}'",
                             git_requirement_identity(url, reference).as_str())));
        }
        if (metadata.is_none()) {
            auto database = layout.database();
            auto created  = rstd::fs::create_dir_all(database.as_path());
            if (created.is_err()) {
                return Err(SourceError::Io("create Git database cache"_Str,
                                           rstd::move(database),
                                           rstd::move(created).unwrap_err()));
            }
            rstd_try(source_tool_result("initialize Git cache"_str,
                                        git.initialize_bare(path.as_path())));
            rstd_try(source_tool_result("configure Git cache remote"_str,
                                        git.set_remote_origin(path.as_path(), url)));
        }
        auto revision = git_fetch_revision(reference, exact);
        if (! present) {
            auto fetched = rstd_try(fetch(path.as_path(), url, revision.as_str()));
            if (exact.is_none()) revision = rstd::move(fetched);
        }
        auto commit =
            rstd_try(source_tool_result("resolve Git source revision"_str,
                                        git.rev_parse_commit(path.as_path(), revision.as_str())));
        return Ok(CachedGitRevision { key.clone(), rstd::move(path), rstd::move(commit) });
    }
    return Err(SourceError::Message(rstd::format("Git cache key collision for '{}'", url)));
}

auto SourceManager::checkout(const GitCacheLayout&    layout,
                             const CachedGitRevision& revision,
                             ref<str>                 url) -> SourceResult<PathBuf> {
    auto git      = rstd_try(git_client());
    auto commit   = revision.commit.as_str();
    auto expected = git_checkout_receipt(url, commit);
    auto parent   = layout.checkout_root(revision.key.as_str());
    auto metadata = rstd_try(git_cache_metadata(parent.as_path()));
    if (metadata.is_some() && ! metadata->is_dir()) {
        return Err(SourceError::Message(
            rstd::format("Git checkout root '{}' must be a directory", parent.as_path())));
    }
    for (auto length : git_commit_lengths) {
        auto paths = layout.checkout_paths(revision.key.as_str(), *commit.get(usize {}, length));
        auto directory = paths.directory.as_path();
        auto state     = rstd_try(inspect_git_checkout(paths, expected.as_str()));
        if (state == GitCheckoutState::Ready) return canonical_git_checkout(directory);
        if (state == GitCheckoutState::Occupied) continue;
        if (state == GitCheckoutState::Unverified) {
            auto origin = rstd_try(source_tool_result("inspect Git checkout remote"_str,
                                                      git.worktree_remote_origin(directory)));
            if (origin.is_none() || origin->as_str() != url) continue;
            auto current = rstd_try(
                source_tool_result("inspect Git checkout"_str,
                                   git.try_head(directory, "Git checkout inspection"_str)));
            if (current.is_none() || current->as_str() != commit) continue;
        } else {
            if (state == GitCheckoutState::StaleReceipt) {
                // A failed clone must not inherit a receipt for a removed checkout.
                auto removed = rstd::fs::remove_file(paths.receipt.as_path());
                if (removed.is_err()) {
                    return Err(SourceError::Io("remove stale Git checkout receipt"_Str,
                                               rstd::move(paths.receipt),
                                               rstd::move(removed).unwrap_err()));
                }
            }
            auto created = rstd::fs::create_dir_all(parent.as_path());
            if (created.is_err()) {
                return Err(SourceError::Io("create Git checkout cache"_Str,
                                           rstd::move(parent),
                                           rstd::move(created).unwrap_err()));
            }
            rstd_try(
                source_tool_result("create Git source checkout"_str,
                                   git.clone_shared(revision.repository.as_path(), directory)));
            rstd_try(source_tool_result("configure Git source checkout remote"_str,
                                        git.set_worktree_remote_origin(directory, url)));
            rstd_try(source_tool_result("checkout Git source commit"_str,
                                        git.checkout_detached(directory, commit)));
        }
        auto written =
            rstd::fs::write_atomic(paths.receipt.as_path(), expected.as_str().as_bytes());
        if (written.is_err()) {
            return Err(SourceError::Io("write Git checkout receipt"_Str,
                                       rstd::move(paths.receipt),
                                       rstd::move(written).unwrap_err()));
        }
        return canonical_git_checkout(directory);
    }
    return Err(
        SourceError::Message(rstd::format("Git checkout key collision for commit '{}'", commit)));
}

auto SourceManager::acquire_path_root(PathBuf source_root) -> SourceResult<usize> {
    auto root_text = source_root.as_path().to_str();
    if (root_text.is_none()) {
        return Err(SourceError::Message(
            rstd::format("normalized source root '{}' is not valid UTF-8", source_root.as_path())));
    }
    auto existing = roots_.get(*root_text);
    if (existing.is_some()) return Ok(**existing);
    auto root_key = String::make(*root_text);
    auto relative = relative_path(graph_root_.as_path(), source_root.as_path());
    if (relative.is_err()) return Err(rstd::move(relative).unwrap_err());
    auto normalized = rstd::move(relative).unwrap();
    auto id         = path_source_identity(normalized.as_path());
    auto index      = entries_.len();
    entries_.push(ManagedSourceEntry {
        .source =
            ResolvedPackageSource {
                .identity       = rstd::move(id),
                .kind           = PackageSourceKind::Path,
                .root_directory = rstd::move(source_root),
                .path           = rstd::move(normalized),
            },
    });
    roots_.insert(rstd::move(root_key), index);
    source_identities_.insert(entries_[index].source.identity.clone(), index);
    return Ok(index);
}

auto SourceManager::register_git_source(ref<str>            url,
                                        const GitReference& reference,
                                        String              precise_commit,
                                        PathBuf             checkout_root) -> SourceResult<usize> {
    auto id       = git_source_identity(url, precise_commit.as_str());
    auto existing = source_identities_.get(id.as_str());
    if (existing.is_some()) return Ok(**existing);

    auto root_text = checkout_root.as_path().to_str();
    if (root_text.is_none()) {
        return Err(SourceError::Message(
            rstd::format("Git checkout '{}' is not valid UTF-8", checkout_root.as_path())));
    }
    auto root_key = String::make(*root_text);
    auto index    = entries_.len();
    entries_.push(ManagedSourceEntry {
        .source =
            ResolvedPackageSource {
                .identity       = id.clone(),
                .kind           = PackageSourceKind::Git,
                .root_directory = rstd::move(checkout_root),
                .git            = String::make(url),
                .reference =
                    GitReference {
                        .kind  = reference.kind,
                        .value = reference.value.clone(),
                    },
                .commit = rstd::move(precise_commit),
            },
    });
    roots_.insert(rstd::move(root_key), index);
    source_identities_.insert(rstd::move(id), index);
    return Ok(index);
}

auto SourceManager::acquire_git(const GitRepositoryId& id, const GitReference& reference)
    -> SourceResult<usize> {
    auto url         = id.url.as_str();
    auto request_key = git_requirement_identity(url, reference);
    auto requested   = source_requests_.get(request_key.as_str());
    if (requested.is_some()) return Ok(**requested);
    auto selection    = rstd_try(select_git_source(options_, url, reference));
    auto exact_commit = selection.exact_commit.is_some() ? Some(selection.exact_commit->as_str())
                                                         : Option<ref<str>> {};
    auto input        = rstd_try(prepared_exact_git_input(id, exact_commit));
    if (input.is_some()) {
        auto resolved   = rstd::move(input).unwrap();
        auto registered = rstd_try(register_git_source(
            url, reference, rstd::move(resolved.commit), rstd::move(resolved.path)));
        source_requests_.insert(rstd::move(request_key), registered);
        return Ok(registered);
    }

    if (options_.materialization == SourceMaterializationPolicy::ExistingOnly) {
        return Err(SourceError::Message(
            rstd::format("existing-only source resolution cannot materialize Git source '{}'",
                         request_key.as_str())));
    }

    auto session = rstd_try(source_cache_session());
    auto cache   = session.open_git_cache();
    if (cache.is_err()) {
        return Err(rstd::into<SourceError>(rstd::move(cache).unwrap_err()));
    }
    auto layout     = rstd::move(cache).unwrap();
    auto revision   = rstd_try(resolve_revision(layout, id, reference, exact_commit));
    auto canonical  = rstd_try(checkout(layout, revision, url));
    auto registered = rstd_try(
        register_git_source(url, reference, rstd::move(revision.commit), rstd::move(canonical)));
    source_requests_.insert(rstd::move(request_key), registered);
    return Ok(registered);
}

auto SourceManager::acquire_effective(EffectivePackageSource source) -> SourceResult<usize> {
    if (source.is_Path()) {
        return acquire_path_root(rstd::move(source).as_Path().root);
    }
    auto git = rstd::move(source).as_Git();
    return acquire_git(git.repository, git.reference);
}

auto SourceManager::acquire_prepared_git(const EffectivePackageSource& source,
                                         ResolvedGitInput input) -> SourceResult<usize> {
    const auto& git         = source.as_Git();
    auto        registered  = rstd_try(register_git_source(git.repository.url.as_str(),
                                                           git.reference,
                                                           rstd::move(input.commit),
                                                           rstd::move(input.path)));
    auto        request_key = git_requirement_identity(git.repository.url.as_str(), git.reference);
    source_requests_.insert(rstd::move(request_key), registered);
    return Ok(registered);
}

auto SourceManager::external_source(usize index) const -> AcquiredSource {
    const auto& source = entries_[index].source;
    return AcquiredSource {
        .root      = source.root_directory.clone(),
        .identity  = source.identity.clone(),
        .cacheable = source.kind == PackageSourceKind::Git,
    };
}

auto SourceManager::resolve_git(const GitRepositoryId& id, const GitReference& reference)
    -> SourceResult<ResolvedPackageSource> {
    auto url            = id.url.as_str();
    auto selection      = rstd_try(select_git_source(options_, url, reference));
    auto precise_commit = String::make();
    if (selection.exact_commit.is_some()) {
        precise_commit = rstd::move(selection.exact_commit).unwrap();
    } else {
        if (options_.materialization == SourceMaterializationPolicy::ExistingOnly) {
            return Err(SourceError::Message(
                rstd::format("existing-only source resolution cannot materialize Git source '{}'",
                             git_requirement_identity(url, reference).as_str())));
        }
        auto session = rstd_try(source_cache_session());
        auto cache   = session.open_git_cache();
        if (cache.is_err()) {
            return Err(rstd::into<SourceError>(rstd::move(cache).unwrap_err()));
        }
        auto layout    = rstd::move(cache).unwrap();
        auto revision  = rstd_try(resolve_revision(layout, id, reference, None()));
        precise_commit = rstd::move(revision.commit);
    }
    return Ok(ResolvedPackageSource {
        .identity = git_source_identity(url, precise_commit.as_str()),
        .kind     = PackageSourceKind::Git,
        .git      = String::make(url),
        .reference =
            GitReference {
                .kind  = reference.kind,
                .value = reference.value.clone(),
            },
        .commit = rstd::move(precise_commit),
    });
}

auto SourceManager::resolve_external_source(const PackageSourceRequirement& requirement,
                                            ref<rstd::path::Path>           declaring_root)
    -> SourceResult<ResolvedPackageSource> {
    auto source = rstd_try(select_effective_source(requirement, declaring_root));
    if (source.is_Git()) {
        const auto& git = source.as_Git();
        return resolve_git(git.repository, git.reference);
    }
    auto acquired = rstd_try(acquire_path_root(rstd::move(source).as_Path().root));
    return Ok(clone_source(entries_[acquired].source));
}

auto SourceManager::acquire_resolved(ResolvedPackageSource source) -> SourceResult<usize> {
    if (source.identity.is_empty()) {
        return Err(SourceError::Message("resolved package source has no identity"_Str));
    }
    auto metadata = rstd::fs::symlink_metadata(source.root_directory.as_path());
    if (metadata.is_err()) {
        return Err(SourceError::Io("inspect resolved package source"_Str,
                                   PathBuf::from(source.root_directory.as_path()),
                                   rstd::move(metadata).unwrap_err()));
    }
    if (! metadata->is_dir() || metadata->is_symlink()) {
        return Err(SourceError::Message(
            rstd::format("resolved package source '{}' is not an ordinary directory",
                         source.root_directory.as_path())));
    }
    return Ok(absorb_entry(ManagedSourceEntry { .source = rstd::move(source) }));
}

auto SourceManager::replace_resolved(usize source_index, ResolvedPackageSource source)
    -> SourceResult<empty> {
    if (source_index >= entries_.len() || source.identity.is_empty()) {
        return Err(SourceError::Message("resolved package source replacement is invalid"_Str));
    }
    const auto& existing = entries_[source_index].source;
    if (! (existing.root_directory.as_path().starts_with(source.root_directory.as_path()) &&
           source.root_directory.as_path().starts_with(existing.root_directory.as_path()))) {
        return Err(SourceError::Message(
            "resolved package source replacement changes the source root"_Str));
    }
    auto collision = source_identities_.get(source.identity.as_str());
    if (collision.is_some() && **collision != source_index) {
        return Err(SourceError::Message(
            "resolved package source replacement collides with another source"_Str));
    }
    (void)source_identities_.remove(existing.identity.as_str());
    source_identities_.insert(source.identity.clone(), source_index);
    entries_[source_index].source = rstd::move(source);
    return Ok(empty {});
}

template<SourceManager::FrontierKind Kind>
auto SourceManager::fetch_frontier(Vec<PackageSourceFetchRequest> requests, usize jobs)
    -> SourceResult<FetchedFrontier<Kind>> {
    if (jobs == usize {}) {
        return Err(SourceError::Message("source fetch jobs must be greater than zero"_Str));
    }
    auto frontier     = FetchedFrontier<Kind> {};
    auto unique       = Vec<EffectiveSourceFetchRequest>::make();
    auto request_keys = IndexMap::make();
    frontier.bindings.reserve(requests.len());
    for (auto& raw : requests) {
        auto request = rstd_try(select_effective_request(rstd::move(raw)));
        auto key     = source_request_key(request.source);
        if constexpr (Kind == FrontierKind::Package) {
            auto resolved = source_requests_.get(key.as_str());
            if (resolved.is_some()) {
                frontier.bindings.push(RequestBinding { .existing = true, .index = **resolved });
                continue;
            }
        }
        auto existing = request_keys.get(key.as_str());
        if (existing.is_some()) {
            frontier.bindings.push(RequestBinding { .index = **existing });
            continue;
        }
        auto index = unique.len();
        if constexpr (Kind == FrontierKind::Package) frontier.keys.push(key.clone());
        request_keys.insert(rstd::move(key), index);
        frontier.bindings.push(RequestBinding { .index = index });
        unique.push(rstd::move(request));
    }
    if (unique.is_empty()) return Ok(rstd::move(frontier));

    struct FetchedSource {
        usize                                 request;
        typename FetchedFrontier<Kind>::Entry entry;
    };
    const auto label        = Kind == FrontierKind::Package ? "package"_str : "external"_str;
    auto       inputs       = rstd_try(prepare_frontier_inputs(unique));
    auto       work_groups  = source_work_groups(unique);
    auto       worker_count = jobs < work_groups.len() ? jobs : work_groups.len();
    auto       created = rstd::thread::BlockingTaskGroup<SourceResult<Vec<FetchedSource>>>::make(
        worker_count, work_groups.len());
    if (created.is_err()) {
        auto action = rstd::format("create {} source fetch executor", label);
        auto error  = SystemError::Io(
            action.clone(), PathBuf::make(), rstd::move(created).unwrap_err_unchecked());
        return Err(SourceError::System(rstd::move(action), rstd::move(error)));
    }
    auto group = rstd::move(created).unwrap_unchecked();
    for (auto& indices : work_groups) {
        auto work = Vec<SourceWork>::with_capacity(indices.len());
        for (auto index : indices) {
            work.push(SourceWork {
                .request = index,
                .source  = rstd::move(unique[index].source),
                .input   = rstd::move(inputs[index]),
            });
        }
        auto graph_root  = graph_root_.clone();
        auto options     = options_.clone();
        auto environment = environment_->clone();
        auto observer    = observer_;
        auto cache       = clone_cache_session();
        auto git         = git_.is_some() ? Some(git_->clone()) : None();
        auto submitted =
            group.submit([work        = rstd::move(work),
                          graph_root  = rstd::move(graph_root),
                          options     = rstd::move(options),
                          environment = rstd::move(environment),
                          observer,
                          cache = rstd::move(cache),
                          git   = rstd::move(git)]() mutable -> SourceResult<Vec<FetchedSource>> {
                auto results = Vec<FetchedSource>::with_capacity(work.len());
                for (auto& item : work) {
                    auto resolver   = lito::tools::ToolResolver(environment);
                    auto item_cache = cache.is_some() ? Some(cache->clone()) : None();
                    auto item_git   = git.is_some() ? Some(git->clone()) : None();
                    auto manager    = SourceManager(graph_root.as_path(),
                                                    options.clone(),
                                                    resolver,
                                                    environment,
                                                    observer,
                                                    rstd::move(item_cache),
                                                    rstd::move(item_git));
                    auto acquired   = item.input.is_some()
                                          ? manager.acquire_prepared_git(
                                                item.source, rstd::move(item.input).unwrap())
                                          : manager.acquire_effective(rstd::move(item.source));
                    if (acquired.is_err()) return Err(rstd::move(acquired).unwrap_err());
                    if constexpr (Kind == FrontierKind::Package) {
                        results.push(FetchedSource { item.request, manager.take_entry(*acquired) });
                    } else {
                        results.push(FetchedSource {
                            item.request,
                            ExternalSourceFetchOutcome {
                                .acquired = manager.external_source(*acquired),
                                .sources  = manager.finish(),
                            },
                        });
                    }
                }
                return Ok(rstd::move(results));
            });
        if (submitted.is_err()) {
            return Err(
                SourceError::Message(rstd::format("cannot submit {} source fetch task", label)));
        }
    }
    auto  outcomes = rstd::move(group).join();
    auto& fetched  = frontier.entries;
    fetched.reserve(unique.len());
    for (usize index {}; index < unique.len(); ++index) fetched.push(None());
    for (auto& outcome : outcomes) {
        auto value = rstd::move(outcome).into_value();
        if (value.is_none()) {
            return Err(
                SourceError::Message(rstd::format("{} source fetch task was cancelled", label)));
        }
        auto task = rstd::move(value).unwrap_unchecked();
        if (task.is_err()) return Err(rstd::move(task).unwrap_err());
        auto sources = rstd::move(task).unwrap();
        for (auto& source : sources) {
            fetched[source.request] = Some(rstd::move(source.entry));
        }
    }
    for (const auto& source : fetched) {
        if (source.is_none()) {
            return Err(
                SourceError::Message(rstd::format("{} source fetch result is missing", label)));
        }
    }
    return Ok(rstd::move(frontier));
}

auto SourceManager::acquire_frontier(Vec<PackageSourceFetchRequest> requests, usize jobs)
    -> SourceResult<Vec<usize>> {
    auto frontier = rstd_try(fetch_frontier<FrontierKind::Package>(rstd::move(requests), jobs));
    auto indices  = Vec<usize>::with_capacity(frontier.entries.len());
    for (auto& entry : frontier.entries) {
        indices.push(absorb_entry(rstd::move(entry).unwrap()));
    }
    for (usize index {}; index < frontier.keys.len(); ++index) {
        source_requests_.insert(rstd::move(frontier.keys[index]), indices[index]);
    }
    auto result = Vec<usize>::with_capacity(frontier.bindings.len());
    for (const auto binding : frontier.bindings) {
        result.push(binding.existing ? usize(binding.index) : usize(indices[binding.index]));
    }
    return Ok(rstd::move(result));
}

auto SourceManager::acquire_external_frontier(Vec<PackageSourceFetchRequest> requests, usize jobs)
    -> SourceResult<Vec<ExternalSourceFetchOutcome>> {
    auto frontier = rstd_try(fetch_frontier<FrontierKind::External>(rstd::move(requests), jobs));
    auto result   = Vec<ExternalSourceFetchOutcome>::with_capacity(frontier.bindings.len());
    for (const auto binding : frontier.bindings) {
        result.push(clone_external_outcome(*frontier.entries[binding.index]));
    }
    if (! frontier.bindings.is_empty()) cache_session_ = None();
    return Ok(rstd::move(result));
}

auto SourceManager::acquire_external(const PackageSourceRequirement& requirement,
                                     ref<rstd::path::Path>           declaring_root)
    -> SourceResult<AcquiredSource> {
    auto index = rstd_try(acquire(requirement, declaring_root));
    return Ok(external_source(index));
}

auto SourceManager::finish() -> Vec<ResolvedPackageSource> {
    auto sources = Vec<ResolvedPackageSource>::with_capacity(entries_.len());
    for (auto& entry : entries_) sources.push(rstd::move(entry.source));
    rstd::slice_::sort_unstable_by(
        sources.as_mut_slice().as_mut_ref(),
        [](const ResolvedPackageSource& left, const ResolvedPackageSource& right) {
            return left.identity < right.identity;
        });
    return sources;
}

} // namespace lito::source
