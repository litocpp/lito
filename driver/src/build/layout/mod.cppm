module;
#include <rstd/macro.hpp>

export module lito.driver:build.layout;

import rstd;
import licrypto;
import lito.core;
import :build.layout.error;
import lito.cpp;

using namespace rstd::prelude;
using namespace rstd::literals;

namespace lito
{

auto join(ref<rstd::path::Path> base, ref<str> component) -> PathBuf {
    return PathBuf::from(base).join(PathBuf::from(component).as_path());
}

auto validated_relative_text(ref<rstd::path::Path> relative) -> BuildLayoutResult<String> {
    if (relative.is_empty() || relative.is_absolute() || relative.has_root()) {
        return Err(BuildLayoutError::Message(
            rstd::format("source artifact path '{}' is not relative", relative)));
    }
    if (! relative.components().all([](auto component) {
            return component.is_normal();
        })) {
        return Err(BuildLayoutError::Message(
            rstd::format("source artifact path '{}' contains a non-normal component", relative)));
    }
    auto text = relative.to_str();
    if (text.is_none()) {
        return Err(BuildLayoutError::Message(
            rstd::format("source artifact path '{}' is not valid UTF-8", relative)));
    }
    return Ok(String::make(*text));
}

auto module_filename(ref<str> logical_name) -> String {
    auto result = String::make();
    for (auto byte : logical_name) {
        const auto ascii =
            (byte >= u8('a') && byte <= u8('z')) || (byte >= u8('A') && byte <= u8('Z')) ||
            (byte >= u8('0') && byte <= u8('9')) || byte == u8('_') || byte == u8('.');
        result.push_ascii(ascii ? static_cast<char>(byte.to_primitive()) : '-');
    }
    result.push_str(".pcm"_str);
    return result;
}

auto canonical_build_path(ref<rstd::path::Path> path) -> BuildLayoutResult<PathBuf> {
    auto resolved = rstd::fs::canonicalize(path);
    if (resolved.is_ok()) return Ok(rstd::move(resolved).unwrap());
    auto error  = rstd::move(resolved).unwrap_err();
    auto parent = path.parent();
    auto name   = path.file_name();
    if (error.kind() != rstd::io::error::ErrorKind { rstd::io::error::ErrorKind::NotFound } ||
        parent.is_none() || (*parent).is_empty() || name.is_none()) {
        return Err(BuildLayoutError::Io(
            "resolve build lock scope"_Str, PathBuf::from(path), rstd::move(error)));
    }
    auto base = rstd_try(canonical_build_path(*parent));
    return Ok(base.join(PathBuf::from(rstd::ffi::OsString::from(*name)).as_path()));
}

auto build_cache_path_contains(ref<rstd::path::Path> parent, ref<rstd::path::Path> path) -> bool {
#if defined(_WIN32)
    auto parent_text = parent.as_os_str();
    auto path_text   = path.as_os_str();
    auto prefix      = parent_text.as_encoded_bytes();
    auto value       = path_text.as_encoded_bytes();
    if (prefix.is_empty() || value.len() < prefix.len()) return false;
    auto fold = [](u8 byte) {
        auto ch = byte.to_primitive();
        if (ch == '/') ch = '\\';
        return ch >= 'A' && ch <= 'Z' ? ch + ('a' - 'A') : ch;
    };
    for (usize index {}; index < prefix.len(); ++index)
        if (fold(prefix[index]) != fold(value[index])) return false;
    return value.len() == prefix.len() || fold(prefix[prefix.len() - usize(1)]) == '\\' ||
           fold(value[prefix.len()]) == '\\';
#else
    return path.strip_prefix(parent).is_some();
#endif
}

auto check_build_cache_separation(ref<rstd::path::Path> output, const Option<PathBuf>& global_cache)
    -> BuildLayoutResult<empty> {
    if (global_cache.is_none()) return Ok(empty {});
    auto cache = global_cache->as_path();
    if (build_cache_path_contains(output, cache) || build_cache_path_contains(cache, output)) {
        return Err(BuildLayoutError::Message(rstd::format(
            "build directory '{}' overlaps the global build cache directory '{}'", output, cache)));
    }
    return Ok(empty {});
}

auto acquire_build_scope(ref<rstd::path::Path>  scope,
                         ref<rstd::path::Path>  anchor,
                         rstd::fs::FileLockMode mode) -> BuildLayoutResult<rstd::fs::FileLock> {
    auto state  = join(anchor, ".lito"_str);
    auto locks  = join(state.as_path(), "build-locks"_str);
    auto parent = rstd_try(canonical_build_path(locks.as_path()));
    if (parent.as_path().strip_prefix(scope).is_some()) parent = PathBuf::from(anchor);
    auto created = rstd::fs::create_dir_all(parent.as_path());
    if (created.is_err()) {
        return Err(BuildLayoutError::Io(
            "create build lock parent"_Str, rstd::move(parent), rstd::move(created).unwrap_err()));
    }
    auto scope_os = scope.as_os_str();
    auto digest   = rstd_try(licrypto::sha256_hex(scope_os.as_encoded_bytes()));
    auto path =
        join(parent.as_path(), rstd::format(".lito-build-{}.lock", digest.as_str()).as_str());
    auto opened =
        rstd::fs::OpenOptions::make().read(true).write(true).create(true).open(path.as_path());
    if (opened.is_err()) {
        return Err(BuildLayoutError::Io(
            "open build lock"_Str, rstd::move(path), rstd::move(opened).unwrap_err()));
    }
    auto locked = rstd::fs::FileLock::try_acquire(rstd::move(opened).unwrap(), mode);
    if (locked.is_err()) {
        return Err(BuildLayoutError::Io(
            "acquire build lock"_Str, rstd::move(path), rstd::move(locked).unwrap_err()));
    }
    if (locked->is_none()) {
        return Err(BuildLayoutError::Message(
            rstd::format("build directory '{}' is in use by another Lito operation", scope)));
    }
    return Ok(rstd::move(*locked).unwrap());
}

} // namespace lito

export namespace lito
{

class BuildDirectory {
    PathBuf base_;

    explicit BuildDirectory(PathBuf base): base_(rstd::move(base)) {}

public:
    static auto resolve_root(ref<rstd::path::Path> owner_root, ref<rstd::path::Path> requested)
        -> BuildDirectory {
        if (requested.is_empty()) return BuildDirectory(join(owner_root, "build"_str));
        if (requested.is_absolute()) return BuildDirectory(PathBuf::from(requested));
        return BuildDirectory(PathBuf::from(owner_root).join(requested));
    }

    static auto resolve(ref<rstd::path::Path> owner_root,
                        ref<rstd::path::Path> requested,
                        ref<str>              profile) -> BuildDirectory {
        if (requested.is_empty()) {
            auto root = resolve_root(owner_root, requested);
            return BuildDirectory(join(root.path(), profile));
        }
        return resolve_root(owner_root, requested);
    }

    auto path() const noexcept -> ref<rstd::path::Path> { return base_.as_path(); }
    auto clone() const -> BuildDirectory { return BuildDirectory(base_.clone()); }
};

class BuildOutputLock {
    struct State {
        PathBuf                    scope;
        Option<PathBuf>            global_cache_directory;
        Option<rstd::fs::FileLock> family;
        rstd::fs::FileLock         output;
    };

    rstd::sync::Arc<State> state_;

    explicit BuildOutputLock(rstd::sync::Arc<State> state): state_(rstd::move(state)) {}

public:
    static auto acquire(ref<rstd::path::Path> owner_root,
                        ref<rstd::path::Path> output,
                        Option<PathBuf>       global_cache_directory = None())
        -> BuildLayoutResult<BuildOutputLock> {
        auto physical_root = rstd_try(canonical_build_path(owner_root));
        auto family_path   = join(physical_root.as_path(), "build"_str);
        auto family        = rstd_try(canonical_build_path(family_path.as_path()));
        auto scope         = rstd_try(canonical_build_path(output));
        if (global_cache_directory.is_some())
            global_cache_directory =
                Some(rstd_try(canonical_build_path(global_cache_directory->as_path())));
        rstd_try(check_build_cache_separation(scope.as_path(), global_cache_directory));
        if (scope.as_path().parent().is_none() ||
            physical_root.as_path().strip_prefix(scope.as_path()).is_some()) {
            return Err(BuildLayoutError::Message(
                rstd::format("build directory '{}' contains the project root", scope.as_path())));
        }
        auto family_relative = scope.as_path().strip_prefix(family.as_path());
        auto anchor          = PathBuf::from(*scope.as_path().parent());
        auto family_lock     = Option<rstd::fs::FileLock> {};
        if (family_relative.is_some()) {
            auto family_parent = family.as_path().parent();
            if (family_parent.is_none()) {
                return Err(BuildLayoutError::Message(
                    rstd::format("build directory '{}' has no lock parent", family.as_path())));
            }
            anchor = PathBuf::from(*family_parent);
            if (! (*family_relative).is_empty()) {
                auto parts   = (*family_relative).components();
                auto profile = parts.next();
                if (profile.is_none() || ! profile->is_normal()) {
                    return Err(BuildLayoutError::Message(
                        rstd::format("cannot resolve build lock for '{}'", scope.as_path())));
                }
                scope = family.join(
                    PathBuf::from(rstd::ffi::OsString::from(profile->as_os_str())).as_path());
                family_lock = Some(rstd_try(acquire_build_scope(
                    family.as_path(), anchor.as_path(), rstd::fs::FileLockMode::Shared)));
            }
        }
        auto output_lock = rstd_try(acquire_build_scope(
            scope.as_path(), anchor.as_path(), rstd::fs::FileLockMode::Exclusive));
        return Ok(BuildOutputLock(rstd::sync::Arc<State>::make(State {
            .scope                  = rstd::move(scope),
            .global_cache_directory = rstd::move(global_cache_directory),
            .family                 = rstd::move(family_lock),
            .output                 = rstd::move(output_lock),
        })));
    }

    auto covers(ref<rstd::path::Path> output) const -> BuildLayoutResult<bool> {
        auto path = rstd_try(canonical_build_path(output));
        return Ok(path.as_path().strip_prefix(state_->scope.as_path()).is_some());
    }

    auto check_output(ref<rstd::path::Path> output) const -> BuildLayoutResult<empty> {
        if (state_->global_cache_directory.is_none()) return Ok(empty {});
        auto canonical = rstd_try(canonical_build_path(output));
        return check_build_cache_separation(canonical.as_path(), state_->global_cache_directory);
    }

    auto global_cache_directory() const noexcept -> const Option<PathBuf>& {
        return state_->global_cache_directory;
    }

    auto clone() const -> BuildOutputLock { return BuildOutputLock(state_.clone()); }
};

class BuildLayout {
    PathBuf                 base_;
    PathBuf                 output_;
    Option<BuildOutputLock> output_lock_;

    explicit BuildLayout(PathBuf base, PathBuf output, Option<BuildOutputLock> output_lock = None())
        : base_(rstd::move(base)),
          output_(rstd::move(output)),
          output_lock_(rstd::move(output_lock)) {}

    auto relative_source_path(ref<rstd::path::Path> directory,
                              ref<rstd::path::Path> relative_source,
                              ref<str>              suffix) const -> BuildLayoutResult<PathBuf> {
        auto relative = validated_relative_text(relative_source);
        if (relative.is_err()) return Err(rstd::move(relative).unwrap_err());
        relative->push_str(suffix);
        return Ok(
            PathBuf::from(directory).join(PathBuf::from(rstd::move(relative).unwrap()).as_path()));
    }

    auto source_path(ref<rstd::path::Path>                 root,
                     const lito::package::PackageTargetId& target,
                     ref<rstd::path::Path>                 relative_source,
                     ref<str> suffix) const -> BuildLayoutResult<PathBuf> {
        auto directory = target_directory(root, target);
        return relative_source_path(directory.as_path(), relative_source, suffix);
    }

    auto target_directory(ref<rstd::path::Path>                 root,
                          const lito::package::PackageTargetId& target) const -> PathBuf {
        auto package_directory = join(root, target.package.as_str());
        auto kind_directory =
            join(package_directory.as_path(), lito::package::package_target_kind_name(target.kind));
        return join(kind_directory.as_path(), target.name.as_str());
    }

    auto attachment_directory(const cpp::AttachmentTarget& attachment) const -> PathBuf {
        auto attachment_root = join(
            output_.as_path(),
            rstd::format("{}-attachments",
                         lito::package::package_target_kind_name(attachment.consumer_target.kind))
                .as_str());
        auto consumer_package =
            join(attachment_root.as_path(), attachment.consumer_target.package.as_str());
        auto consumer_directory =
            join(consumer_package.as_path(), attachment.consumer_target.name.as_str());
        auto library_package =
            join(consumer_directory.as_path(), attachment.library_target.package.as_str());
        return join(library_package.as_path(), attachment.library_target.name.as_str());
    }

public:
    static auto resolve(ref<rstd::path::Path> owner_root,
                        ref<rstd::path::Path> requested_output,
                        ref<str>              profile,
                        ref<str>              target_output_key = ""_str) -> BuildLayout {
        auto directory = BuildDirectory::resolve(owner_root, requested_output, profile);
        auto output    = PathBuf::from(directory.path());
        if (! target_output_key.is_empty()) {
            output = join(join(output.as_path(), "targets"_str).as_path(), target_output_key);
        }
        return BuildLayout(PathBuf::from(directory.path()), rstd::move(output));
    }

    static auto create(ref<rstd::path::Path>  owner_root,
                       ref<rstd::path::Path>  requested_output,
                       ref<str>               profile,
                       ref<str>               target_output_key      = ""_str,
                       const BuildOutputLock* inherited_output_lock  = nullptr,
                       Option<PathBuf>        global_cache_directory = None())
        -> BuildLayoutResult<BuildLayout> {
        if (! target_output_key.is_empty()) {
            auto component = PathBuf::from(target_output_key);
            auto parts     = component.as_path().components();
            auto first     = parts.next();
            if (first.is_none() || ! first->is_normal() || parts.next().is_some()) {
                return Err(BuildLayoutError::Message(rstd::format(
                    "target output key '{}' is not a normal path component", target_output_key)));
            }
        }
        auto layout = resolve(owner_root, requested_output, profile, target_output_key);
        auto output_lock =
            inherited_output_lock != nullptr &&
                    rstd_try(inherited_output_lock->covers(layout.base_directory()))
                ? inherited_output_lock->clone()
                : rstd_try(BuildOutputLock::acquire(
                      owner_root, layout.base_directory(), rstd::move(global_cache_directory)));
        if (! target_output_key.is_empty()) rstd_try(output_lock.check_output(layout.output()));
        auto created = rstd::fs::create_dir_all(layout.output());
        if (created.is_err()) {
            return Err(BuildLayoutError::Io("create output directory"_Str,
                                            PathBuf::from(layout.output()),
                                            rstd::move(created).unwrap_err()));
        }
        auto canonical = rstd::fs::canonicalize(layout.output());
        if (canonical.is_err()) {
            return Err(BuildLayoutError::Io("resolve output directory"_Str,
                                            PathBuf::from(layout.output()),
                                            rstd::move(canonical).unwrap_err()));
        }
        auto scan_cache   = layout.scan_cache_directory();
        auto scan_created = rstd::fs::create_dir_all(scan_cache.as_path());
        if (scan_created.is_err()) {
            return Err(BuildLayoutError::Io("create scan cache directory"_Str,
                                            PathBuf::from(scan_cache.as_path()),
                                            rstd::move(scan_created).unwrap_err()));
        }
        auto canonical_scan = rstd::fs::canonicalize(scan_cache.as_path());
        if (canonical_scan.is_err()) {
            return Err(BuildLayoutError::Io("resolve scan cache directory"_Str,
                                            PathBuf::from(scan_cache.as_path()),
                                            rstd::move(canonical_scan).unwrap_err()));
        }
        auto base = rstd::fs::canonicalize(layout.base_.as_path());
        if (base.is_err()) {
            return Err(BuildLayoutError::Io("resolve build directory"_Str,
                                            PathBuf::from(layout.base_.as_path()),
                                            rstd::move(base).unwrap_err()));
        }
        return Ok(BuildLayout(rstd::move(base).unwrap(),
                              rstd::move(canonical).unwrap(),
                              Some(rstd::move(output_lock))));
    }

    auto base_directory() const -> ref<rstd::path::Path> { return base_.as_path(); }
    auto directory() const -> ref<rstd::path::Path> { return output_.as_path(); }
    auto output() const -> ref<rstd::path::Path> { return output_.as_path(); }

    auto compilation_database() const -> PathBuf {
        return join(output_.as_path(), "compile_commands.json"_str);
    }

    auto output_lock() const noexcept -> const BuildOutputLock* {
        return output_lock_.is_some() ? rstd::addressof(*output_lock_) : nullptr;
    }

    auto clone() const -> BuildLayout {
        return BuildLayout { base_.clone(),
                             output_.clone(),
                             output_lock_.is_some() ? Some(output_lock_->clone())
                                                    : Option<BuildOutputLock> {} };
    }

    auto generated_root() const -> PathBuf { return join(output_.as_path(), "generated"_str); }

    auto artifact_processor_raw(const lito::package::PackageTargetId& target,
                                ref<str>                              filename) const -> PathBuf {
        auto root      = join(generated_root().as_path(), "artifact-processors"_str);
        auto raw       = join(root.as_path(), "raw"_str);
        auto directory = target_directory(raw.as_path(), target);
        return directory.join(PathBuf::from(filename).as_path());
    }

    auto artifact_processor_result(const lito::package::PackageTargetId& target,
                                   ref<str> identity) const -> PathBuf {
        auto root      = join(generated_root().as_path(), "artifact-processors"_str);
        auto results   = join(root.as_path(), "results"_str);
        auto directory = target_directory(results.as_path(), target);
        return join(directory.as_path(), identity);
    }

    auto proc_macro_root() const -> PathBuf {
        return join(generated_root().as_path(), "proc-macro"_str);
    }

    auto compiler_plugin(const lito::package::PackageTargetId& target, ref<str> filename) const
        -> PathBuf {
        auto root      = join(generated_root().as_path(), "plugins"_str);
        auto directory = target_directory(root.as_path(), target);
        return directory.join(PathBuf::from(filename).as_path());
    }

    auto proc_macro_aggregate(ref<str> identity, ref<str> filename) const -> PathBuf {
        auto directory = join(proc_macro_root().as_path(), "aggregates"_str);
        return join(join(directory.as_path(), identity).as_path(), filename);
    }

    auto source_materialization_root() const -> PathBuf {
        return join(output_.as_path(), "sources"_str);
    }

    auto archive_materialization(ref<str> identity) const -> BuildLayoutResult<PathBuf> {
        auto archives = join(source_materialization_root().as_path(), "archives"_str);
        return Ok(join(archives.as_path(), rstd_try(licrypto::sha256_hex(identity)).as_str()));
    }

    auto dependency_work_root() const -> PathBuf {
        return join(output_.as_path(), "dependencies"_str);
    }

    auto cmake_work_root() const -> PathBuf {
        return join(dependency_work_root().as_path(), "cmake"_str);
    }

    auto cmake_work_root(ref<str> recipe_identity) const -> PathBuf {
        return join(cmake_work_root().as_path(), recipe_identity);
    }

    auto cargo_work_root() const -> PathBuf {
        return join(dependency_work_root().as_path(), "cargo"_str);
    }

    auto cargo_work_root(ref<str> request_identity) const -> PathBuf {
        return join(cargo_work_root().as_path(), request_identity);
    }

    auto scan_cache_directory() const -> PathBuf {
        return join(output_.as_path(), "lito-scan-cache"_str);
    }

    auto generated_package_directory(ref<str> package) const -> BuildLayoutResult<PathBuf> {
        auto component = PathBuf::from(package);
        auto parts     = component.as_path().components();
        auto first     = parts.next();
        if (package.is_empty() || first.is_none() || ! first->is_normal() ||
            parts.next().is_some()) {
            return Err(BuildLayoutError::Message(
                rstd::format("generated package name '{}' is invalid", package)));
        }
        auto root = generated_root();
        return Ok(join(root.as_path(), package));
    }

    auto create_generated_package_directory(ref<str> package) const -> BuildLayoutResult<PathBuf> {
        auto requested = generated_package_directory(package);
        if (requested.is_err()) return Err(rstd::move(requested).unwrap_err());
        auto created = rstd::fs::create_dir_all(requested->as_path());
        if (created.is_err()) {
            return Err(BuildLayoutError::Io("create generated package directory"_Str,
                                            PathBuf::from(requested->as_path()),
                                            rstd::move(created).unwrap_err()));
        }
        auto canonical = rstd::fs::canonicalize(requested->as_path());
        if (canonical.is_err()) {
            return Err(BuildLayoutError::Io("resolve generated package directory"_Str,
                                            PathBuf::from(requested->as_path()),
                                            rstd::move(canonical).unwrap_err()));
        }
        return Ok(rstd::move(canonical).unwrap());
    }

    auto configure_receipt(ref<str> owner) const -> PathBuf {
        auto directory = join(output_.as_path(), "lito-configure"_str);
        auto name      = String::make(owner);
        name.push_str(".json"_str);
        return join(directory.as_path(), name.as_str());
    }

    auto build_tool_action_root() const -> PathBuf {
        return join(output_.as_path(), "lito-build-tools"_str);
    }

    auto host_build_tool_root() const -> PathBuf {
        return join(output_.as_path(), "lito-host-tools"_str);
    }

    auto runtime_resource_receipt(const lito::package::PackageTargetId& target, ref<str> name) const
        -> PathBuf {
        auto root      = join(output_.as_path(), "lito-resources"_str);
        auto directory = target_directory(root.as_path(), target);
        auto filename  = String::make(name);
        filename.push_str(".receipt"_str);
        return directory.join(PathBuf::from(rstd::move(filename)).as_path());
    }

    auto object(const lito::package::PackageTargetId& target,
                ref<rstd::path::Path> relative_source) const -> BuildLayoutResult<PathBuf> {
        return source_path(
            join(output_.as_path(), "obj"_str).as_path(), target, relative_source, ".o"_str);
    }

    auto standard_module_object(ref<str> context_identity, ref<str> logical_name) const
        -> BuildLayoutResult<PathBuf> {
        auto root = join(join(output_.as_path(), "obj"_str).as_path(), "standard-library"_str);
        auto context =
            join(root.as_path(), rstd_try(licrypto::sha256_hex(context_identity)).as_str());
        auto filename = module_filename(logical_name);
        filename.push_str(".o"_str);
        return Ok(context.join(PathBuf::from(rstd::move(filename)).as_path()));
    }

    auto compile_cache_directory() const -> PathBuf {
        return join(output_.as_path(), "lito-cache"_str);
    }

    auto cache_environment(ref<str> key) const -> PathBuf {
        auto directory = join(compile_cache_directory().as_path(), "environments"_str);
        auto filename  = String::make(key);
        filename.push_str(".json"_str);
        return directory.join(PathBuf::from(rstd::move(filename)).as_path());
    }

    auto cache_target_directory(const lito::package::PackageTargetId& target) const -> PathBuf {
        auto targets = join(compile_cache_directory().as_path(), "targets"_str);
        return target_directory(targets.as_path(), target);
    }

    auto cache_scan(const lito::package::PackageTargetId& target,
                    ref<rstd::path::Path> relative_source) const -> BuildLayoutResult<PathBuf> {
        auto scan_cache = scan_cache_directory();
        return source_path(scan_cache.as_path(), target, relative_source, ".json"_str);
    }

    auto cache_unit(const lito::package::PackageTargetId& target,
                    ref<rstd::path::Path> relative_source) const -> BuildLayoutResult<PathBuf> {
        auto directory = cache_target_directory(target);
        return relative_source_path(directory.as_path(), relative_source, ".json"_str);
    }

    auto cache_archive(const lito::package::PackageTargetId& target) const -> PathBuf {
        auto directory = join(cache_target_directory(target).as_path(), "artifacts"_str);
        return join(directory.as_path(), "archive.json"_str);
    }

    auto standard_module_cache_directory(ref<str> context_identity) const
        -> BuildLayoutResult<PathBuf> {
        auto root = join(compile_cache_directory().as_path(), "standard-library"_str);
        return Ok(join(root.as_path(), rstd_try(licrypto::sha256_hex(context_identity)).as_str()));
    }

    auto cache_standard_module_unit(ref<str> context_identity, ref<str> logical_name) const
        -> BuildLayoutResult<PathBuf> {
        auto directory = rstd_try(standard_module_cache_directory(context_identity));
        auto filename  = module_filename(logical_name);
        filename.push_str(".json"_str);
        return Ok(directory.join(PathBuf::from(rstd::move(filename)).as_path()));
    }

    auto cache_standard_module_scan(ref<str> context_identity, ref<str> logical_name) const
        -> BuildLayoutResult<PathBuf> {
        auto root = join(scan_cache_directory().as_path(), "standard-library"_str);
        auto directory =
            join(root.as_path(), rstd_try(licrypto::sha256_hex(context_identity)).as_str());
        auto filename = module_filename(logical_name);
        filename.push_str(".json"_str);
        return Ok(directory.join(PathBuf::from(rstd::move(filename)).as_path()));
    }

    auto cache_compile_test(const lito::package::PackageTargetId& target,
                            ref<rstd::path::Path>                 relative_source) const
        -> BuildLayoutResult<PathBuf> {
        auto directory = cache_target_directory(target);
        return relative_source_path(directory.as_path(), relative_source, ".test.json"_str);
    }

    auto bmi_directory() const -> PathBuf { return join(output_.as_path(), "bmi"_str); }

    auto bmi(ref<str> format_key, ref<str> artifact_key, ref<str> logical_name) const -> PathBuf {
        auto format_directory   = join(bmi_directory().as_path(), format_key);
        auto artifact_directory = join(format_directory.as_path(), artifact_key);
        return artifact_directory.join(PathBuf::from(module_filename(logical_name)).as_path());
    }

    auto attachment_archive(const cpp::AttachmentTarget& attachment, ref<str> archive_stem) const
        -> PathBuf {
        auto filename = "lib"_Str;
        filename.push_str(archive_stem);
        filename.push_ascii('.');
        filename.push_str(lito::package::package_target_kind_name(attachment.consumer_target.kind));
        filename.push_str(".a"_str);
        return attachment_directory(attachment).join(PathBuf::from(rstd::move(filename)).as_path());
    }

    auto archive(const lito::package::PackageTargetId& target, ref<str> artifact_name) const
        -> PathBuf {
        auto directory =
            join(join(output_.as_path(), "lib"_str).as_path(), target.package.as_str());
        return directory.join(PathBuf::from(artifact_name).as_path());
    }

    auto shared_library(const lito::package::PackageTargetId& target, ref<str> artifact_name) const
        -> PathBuf {
        auto directory =
            join(join(output_.as_path(), "lib"_str).as_path(), target.package.as_str());
        return directory.join(PathBuf::from(artifact_name).as_path());
    }

    auto executable(const lito::package::PackageTargetId& target, ref<str> artifact_name) const
        -> PathBuf {
        auto directory =
            join(join(output_.as_path(), "bin"_str).as_path(), target.package.as_str());
        return directory.join(PathBuf::from(artifact_name).as_path());
    }

    auto install_executable(const lito::package::PackageTargetId& target,
                            ref<str>                              artifact_name,
                            ref<str> variant_identity) const -> BuildLayoutResult<PathBuf> {
        auto install_root = join(output_.as_path(), "install-artifacts"_str);
        auto package      = join(install_root.as_path(), target.package.as_str());
        auto variant =
            join(package.as_path(), rstd_try(licrypto::sha256_hex(variant_identity)).as_str());
        return Ok(variant.join(PathBuf::from(artifact_name).as_path()));
    }

    auto test(const lito::package::PackageTargetId& target, ref<str> artifact_name) const
        -> PathBuf {
        auto directory =
            join(join(output_.as_path(), "test"_str).as_path(), target.package.as_str());
        return directory.join(PathBuf::from(artifact_name).as_path());
    }

    auto benchmark(const lito::package::PackageTargetId& target, ref<str> artifact_name) const
        -> PathBuf {
        auto directory =
            join(join(output_.as_path(), "bench"_str).as_path(), target.package.as_str());
        return directory.join(PathBuf::from(artifact_name).as_path());
    }
    auto example(const lito::package::PackageTargetId& target, ref<str> artifact_name) const
        -> PathBuf {
        auto directory =
            join(join(output_.as_path(), "examples"_str).as_path(), target.package.as_str());
        return directory.join(PathBuf::from(artifact_name).as_path());
    }
};

} // namespace lito
