module;
#include <rstd/macro.hpp>
#if defined(_WIN32)
#include <windows.h>
#elif defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#include <errno.h>
#include <string.h>
#include <sys/attr.h>
#include <sys/mount.h>
#include <unistd.h>

asm(".linker_option \"-framework\", \"CoreFoundation\"");
#endif

export module lito.driver:build.layout;

import rstd;
import licrypto;
import lito.core;
import lito.cpp;
import lito.system;
import :build.layout.error;
import :cache.global;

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
    if (error.kind() != rstd::io::error::ErrorKind { rstd::io::error::ErrorKind::NotFound } ||
        parent.is_none() || (*parent).is_empty()) {
        return Err(BuildLayoutError::Io(
            "resolve build lock scope"_Str, PathBuf::from(path), rstd::move(error)));
    }
    auto base  = rstd_try(canonical_build_path(*parent));
    auto parts = path.components();
    auto tail  = as<rstd::iter::Iterator>(parts).last();
    if (tail->is_parent_dir()) {
        if (! base.pop()) {
            return Err(BuildLayoutError::Message(
                rstd::format("build lock scope '{}' escapes its filesystem root", path)));
        }
    } else if (tail->is_normal()) {
        base.push(ref<rstd::path::Path>(tail->as_os_str()));
    }
    return Ok(rstd::move(base));
}

#if defined(__APPLE__)
struct AppleBuildPathRules {
    bool fold_case;
    bool normalize;
};

auto apple_build_path_rules(ref<rstd::path::Path> path) -> Option<AppleBuildPathRules> {
    auto native = path.to_cstring();
    if (native.is_err()) return None();
    struct attrlist attributes {};
    attributes.bitmapcount = ATTR_BIT_MAP_COUNT;
    attributes.volattr     = ATTR_VOL_INFO | ATTR_VOL_CAPABILITIES;
    struct VolumeCapabilities {
        rstd::uint32_t          length;
        vol_capabilities_attr_t value;
    } result {};
    if (::getattrlist(native->as_ptr(), &attributes, &result, sizeof(result), 0) != 0) {
        if (errno == ENOENT || errno == ENOTDIR) return None();
        return Some(AppleBuildPathRules { true, true });
    }
    auto valid = result.value.valid[VOL_CAPABILITIES_FORMAT];
    auto flags = result.value.capabilities[VOL_CAPABILITIES_FORMAT];
    if (! (valid & VOL_CAP_FMT_CASE_SENSITIVE) || ! (flags & VOL_CAP_FMT_CASE_SENSITIVE))
        return Some(AppleBuildPathRules { true, true });

    struct statfs volume {};
    auto          normalize = ::statfs(native->as_ptr(), &volume) != 0 ||
                              ::strcmp(volume.f_fstypename, "apfs") == 0 ||
                              ::strcmp(volume.f_fstypename, "hfs") == 0;
    return Some(AppleBuildPathRules { false, normalize });
}

auto apple_build_component(ref<rstd::path::Path> component, AppleBuildPathRules rules)
    -> BuildLayoutResult<PathBuf> {
    if (! rules.normalize && ! rules.fold_case) return Ok(PathBuf::from(component));
    auto invalid = [&] {
        return Err(BuildLayoutError::Message(
            rstd::format("cannot normalize Apple build lock component '{}'", component)));
    };
    auto native = component.to_cstring();
    if (native.is_err()) return invalid();
    auto text = ::CFStringCreateWithCString(nullptr, native->as_ptr(), kCFStringEncodingUTF8);
    if (text == nullptr) return invalid();
    auto folded = ::CFStringCreateMutableCopy(nullptr, 0, text);
    ::CFRelease(text);
    if (folded == nullptr) return invalid();
    if (rules.fold_case) ::CFStringFold(folded, kCFCompareCaseInsensitive, nullptr);
    if (rules.normalize) ::CFStringNormalize(folded, kCFStringNormalizationFormD);
    auto length   = ::CFStringGetLength(folded);
    auto capacity = ::CFStringGetMaximumSizeForEncoding(length, kCFStringEncodingUTF8);
    auto buffer   = Vec<UInt8>::with_capacity(usize(capacity));
    buffer.resize(usize(capacity), UInt8 {});
    auto written   = CFIndex {};
    auto converted = ::CFStringGetBytes(folded,
                                        CFRangeMake(0, length),
                                        kCFStringEncodingUTF8,
                                        0,
                                        false,
                                        buffer.as_mut_ptr(),
                                        capacity,
                                        &written);
    ::CFRelease(folded);
    if (converted != length) return invalid();
    auto bytes = Vec<u8>::with_capacity(usize(written));
    for (usize index {}; index < usize(written); ++index) bytes.push(u8(buffer[index]));
    auto normalized = String::from_utf8(rstd::move(bytes));
    if (normalized.is_err()) return invalid();
    return Ok(PathBuf::from(normalized->as_str()));
}
#endif

auto build_path_identity(ref<rstd::path::Path> path) -> BuildLayoutResult<PathBuf> {
#if defined(_WIN32)
    using namespace rstd::os::windows::ffi;
    auto input  = Vec<wchar_t>::make();
    auto native = path.as_os_str();
    auto units  = OsStrExt::encode_wide(native);
    while (auto unit = units.next()) {
        auto value = unit->to_primitive();
        input.push(value == L'/' ? L'\\' : static_cast<wchar_t>(value));
    }
    if (input.len() > usize(32767)) {
        return Err(BuildLayoutError::Message(
            rstd::format("build lock scope '{}' exceeds the Windows path length limit", path)));
    }
    auto input_size = static_cast<int>(input.len().to_primitive());
    auto needed     = ::LCMapStringEx(LOCALE_NAME_INVARIANT,
                                      LCMAP_UPPERCASE,
                                      input.as_ptr(),
                                      input_size,
                                      nullptr,
                                      0,
                                      nullptr,
                                      nullptr,
                                      0);
    auto mapped     = Vec<wchar_t>::make();
    if (needed > 0) {
        mapped.resize(usize(needed), wchar_t {});
        if (::LCMapStringEx(LOCALE_NAME_INVARIANT,
                            LCMAP_UPPERCASE,
                            input.as_ptr(),
                            input_size,
                            mapped.as_mut_ptr(),
                            needed,
                            nullptr,
                            nullptr,
                            0) == needed) {
            auto normalized = Vec<u16>::with_capacity(mapped.len());
            for (usize index {}; index < mapped.len(); ++index) normalized.push(u16(mapped[index]));
            return Ok(PathBuf::from(OsStringExt::from_wide(normalized.as_slice())));
        }
    }
    return Err(BuildLayoutError::Message(
        rstd::format("cannot normalize Windows build lock scope '{}'", path)));
#elif defined(__APPLE__)
    auto physical = PathBuf::from("/"_str);
    auto identity = physical.clone();
    auto rules    = AppleBuildPathRules { true, true };
    bool missing {};
    auto parts = path.components();
    while (auto part = parts.next()) {
        if (! part->is_normal()) continue;
        if (! missing) {
            auto volume = apple_build_path_rules(physical.as_path());
            if (volume.is_some())
                rules = *volume;
            else
                missing = true;
        }
        auto component  = ref<rstd::path::Path>(part->as_os_str());
        auto normalized = rstd_try(apple_build_component(component, rules));
        identity.push(normalized.as_path());
        physical.push(component);
    }
    return Ok(rstd::move(identity));
#else
    return Ok(PathBuf::from(path));
#endif
}

auto build_path_contains(ref<rstd::path::Path> parent, ref<rstd::path::Path> path) -> bool {
#if defined(_WIN32)
    auto parent_text = parent.as_os_str();
    auto path_text   = path.as_os_str();
    auto prefix      = parent_text.as_encoded_bytes();
    auto value       = path_text.as_encoded_bytes();
    if (prefix.is_empty() || value.len() < prefix.len()) return false;
    for (usize index {}; index < prefix.len(); ++index)
        if (prefix[index] != value[index]) return false;
    return value.len() == prefix.len() || prefix[prefix.len() - usize(1)] == u8('\\') ||
           value[prefix.len()] == u8('\\');
#else
    return path.strip_prefix(parent).is_some();
#endif
}

auto check_build_cache_separation(ref<rstd::path::Path> output, const Option<PathBuf>& global_cache)
    -> BuildLayoutResult<empty> {
    if (global_cache.is_none()) return Ok(empty {});
    auto directory       = GlobalCompileCache::compile_directory(global_cache->as_path());
    auto canonical       = rstd_try(canonical_build_path(directory.as_path()));
    auto cache           = rstd_try(build_path_identity(canonical.as_path()));
    auto output_identity = rstd_try(build_path_identity(output));
    if (build_path_contains(output_identity.as_path(), cache.as_path()) ||
        build_path_contains(cache.as_path(), output_identity.as_path())) {
        return Err(BuildLayoutError::Message(
            rstd::format("build directory '{}' overlaps the global build cache directory '{}'",
                         output,
                         canonical.as_path())));
    }
    return Ok(empty {});
}

auto build_lock_directory() -> BuildLayoutResult<PathBuf> {
    auto data = system::LitoDataRoot::resolve();
    if (data.is_err()) {
        return Err(BuildLayoutError::Message(rstd::format("cannot resolve build lock directory: {}",
                                                          rstd::move(data).unwrap_err())));
    }
    auto base    = join(data->root(), "build-output-locks"_str);
    auto version = join(base.as_path(), "v1"_str);
    return canonical_build_path(version.as_path());
}

auto acquire_build_scope(ref<rstd::path::Path>  scope,
                         ref<rstd::path::Path>  directory,
                         ref<rstd::path::Path>  output,
                         rstd::fs::FileLockMode mode) -> BuildLayoutResult<rstd::fs::FileLock> {
    auto scope_os = scope.as_os_str();
    auto digest   = rstd_try(licrypto::sha256_hex(scope_os.as_encoded_bytes()));
    auto path     = join(directory, rstd::format("{}.lock", digest.as_str()).as_str());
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
            rstd::format("build directory '{}' is in use by another Lito operation", output)));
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
        PathBuf                 scope;
        Option<PathBuf>         global_cache_directory;
        Vec<rstd::fs::FileLock> locks;
    };

    rstd::sync::Arc<State> state_;

    explicit BuildOutputLock(rstd::sync::Arc<State> state): state_(rstd::move(state)) {}

public:
    static auto acquire(ref<rstd::path::Path> owner_root,
                        ref<rstd::path::Path> output,
                        Option<PathBuf>       global_cache_directory = None())
        -> BuildLayoutResult<BuildOutputLock> {
        auto physical_root = rstd_try(canonical_build_path(owner_root));
        auto scope         = rstd_try(canonical_build_path(output));
        auto root_identity = rstd_try(build_path_identity(physical_root.as_path()));
        auto identity      = rstd_try(build_path_identity(scope.as_path()));
        if (global_cache_directory.is_some())
            global_cache_directory =
                Some(rstd_try(canonical_build_path(global_cache_directory->as_path())));
        rstd_try(check_build_cache_separation(scope.as_path(), global_cache_directory));
        if (identity.as_path().parent().is_none() ||
            build_path_contains(identity.as_path(), root_identity.as_path())) {
            return Err(BuildLayoutError::Message(
                rstd::format("build directory '{}' contains project root '{}'",
                             scope.as_path(),
                             physical_root.as_path())));
        }
        auto directory          = rstd_try(build_lock_directory());
        auto directory_identity = rstd_try(build_path_identity(directory.as_path()));
        if (build_path_contains(identity.as_path(), directory_identity.as_path()) ||
            build_path_contains(directory_identity.as_path(), identity.as_path())) {
            return Err(BuildLayoutError::Message(
                rstd::format("build directory '{}' overlaps the build lock directory '{}'",
                             scope.as_path(),
                             directory.as_path())));
        }
        auto created = rstd::fs::create_dir_all(directory.as_path());
        if (created.is_err()) {
            return Err(BuildLayoutError::Io("create build lock directory"_Str,
                                            rstd::move(directory),
                                            rstd::move(created).unwrap_err()));
        }

        auto hierarchy = Vec<ref<rstd::path::Path>>::make();
        auto ancestor  = identity.as_path();
        while (auto parent = ancestor.parent()) {
            hierarchy.emplace_back(ancestor);
            ancestor = *parent;
        }
        auto locks = Vec<rstd::fs::FileLock>::with_capacity(hierarchy.len());
        while (auto entry = hierarchy.pop()) {
            auto mode = hierarchy.is_empty() ? rstd::fs::FileLockMode::Exclusive
                                             : rstd::fs::FileLockMode::Shared;
            locks.push(
                rstd_try(acquire_build_scope(*entry, directory.as_path(), scope.as_path(), mode)));
        }
        return Ok(BuildOutputLock(rstd::sync::Arc<State>::make(State {
            .scope                  = rstd::move(identity),
            .global_cache_directory = rstd::move(global_cache_directory),
            .locks                  = rstd::move(locks),
        })));
    }

    auto covers(ref<rstd::path::Path> output) const -> BuildLayoutResult<bool> {
        auto path     = rstd_try(canonical_build_path(output));
        auto identity = rstd_try(build_path_identity(path.as_path()));
        return Ok(build_path_contains(state_->scope.as_path(), identity.as_path()));
    }

    auto check_output(ref<rstd::path::Path> output) const -> BuildLayoutResult<empty> {
        auto canonical = rstd_try(canonical_build_path(output));
        auto identity  = rstd_try(build_path_identity(canonical.as_path()));
        if (! build_path_contains(state_->scope.as_path(), identity.as_path())) {
            return Err(BuildLayoutError::Message(
                rstd::format("build output '{}' escapes the locked directory", output)));
        }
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
        rstd_try(output_lock.check_output(canonical->as_path()));
        layout.output_    = rstd::move(canonical).unwrap();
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
        return Ok(BuildLayout(
            rstd::move(base).unwrap(), rstd::move(layout.output_), Some(rstd::move(output_lock))));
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

    auto import_library(const lito::package::PackageTargetId& target, ref<str> archive_stem) const
        -> PathBuf {
        auto directory =
            join(join(output_.as_path(), "imports"_str).as_path(), target.package.as_str());
        auto filename = rstd::format("{}.lib", archive_stem);
        return directory.join(PathBuf::from(filename.as_str()).as_path());
    }

    auto executable(const lito::package::PackageTargetId& target, ref<str> artifact_name) const
        -> PathBuf {
        auto directory =
            join(join(output_.as_path(), "bin"_str).as_path(), target.package.as_str());
        return directory.join(PathBuf::from(artifact_name).as_path());
    }

    auto install_artifact(const lito::package::PackageTargetId& target,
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
