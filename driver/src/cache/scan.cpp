module;
#include <rstd/macro.hpp>
#include <string_view>
#include <cstring>
#if RSTD_OS_LINUX || RSTD_OS_MACOS
#include <sys/stat.h>
#endif

module lito.driver;

import :cache.scan;

import rstd;
import rstd.json;
import licrypto;
import lito.core;
import lito.cpp;
import lito.frontend;
import lito.toolchain;
import :build.layout;
import :cache.common;
import :cache.hash;
import :cache.scan_wire;

using namespace rstd::prelude;
using namespace rstd::literals;

namespace lito
{
namespace
{

constexpr auto SCAN_CACHE_VERSION = u64(13);

auto scan_input_changed(ref<rstd::path::Path> path) -> CacheError {
    return CacheError::Record(
        rstd::format("scan input '{}' changed while being read; retry the build", path));
}

auto compile_stamp(const rstd::fs::Metadata& metadata) -> CompileFileStamp {
    return CompileFileStamp {
        .size     = metadata.size(),
        .device   = metadata.dev(),
        .inode    = metadata.ino(),
        .modified = metadata.modified().ok(),
        .regular  = metadata.is_file(),
    };
}

#if RSTD_OS_LINUX || RSTD_OS_MACOS
auto compile_stamp(const struct stat& metadata) -> CompileFileStamp {
#if RSTD_OS_MACOS
    const auto& modified = metadata.st_mtimespec;
    const auto& changed  = metadata.st_ctimespec;
#else
    const auto& modified = metadata.st_mtim;
    const auto& changed  = metadata.st_ctim;
#endif
    return CompileFileStamp {
        .size   = u64(metadata.st_size),
        .device = u64(metadata.st_dev),
        .inode  = u64(metadata.st_ino),
        .modified =
            rstd::time::SystemTime::from_unix_time(i64(modified.tv_sec), u32(modified.tv_nsec)),
        .changed =
            rstd::time::SystemTime::from_unix_time(i64(changed.tv_sec), u32(changed.tv_nsec)),
        .regular = S_ISREG(metadata.st_mode),
    };
}
#endif

auto inspect_compile_file(const rstd::fs::File& file) -> rstd::io::Result<CompileFileStamp> {
#if RSTD_OS_LINUX || RSTD_OS_MACOS
    struct stat metadata {};
    if (::fstat(file.as_raw_fd(), &metadata) == 0) return Ok(compile_stamp(metadata));
#endif
    return file.metadata().map([](rstd::fs::Metadata value) {
        return compile_stamp(value);
    });
}

auto inspect_compile_file(ref<rstd::path::Path> path) -> rstd::io::Result<CompileFileStamp> {
#if RSTD_OS_LINUX || RSTD_OS_MACOS
    auto native_path = path.to_cstring();
    if (native_path.is_ok()) {
        struct stat metadata {};
        if (::stat(native_path->as_ptr(), &metadata) == 0) return Ok(compile_stamp(metadata));
    }
#endif
    return rstd::fs::metadata(path).map([](rstd::fs::Metadata value) {
        return compile_stamp(value);
    });
}

auto compile_stamp_differs(const CompileFileStamp& before, const CompileFileStamp& after) -> bool {
    return before.regular != after.regular || before.device != after.device ||
           before.inode != after.inode || before.size != after.size ||
           (before.modified.is_some() && after.modified.is_some() &&
            *before.modified != *after.modified) ||
           (before.changed.is_some() && after.changed.is_some() &&
            *before.changed != *after.changed);
}

auto compile_stamp_is_fresh(const CompileFileStamp& stamp) -> bool {
    if (stamp.changed.is_none()) return true;
    auto age = rstd::time::SystemTime::now().duration_since(*stamp.changed);
    // Rehash recent inputs to cover changes within a coarse timestamp tick.
    return age.is_err() || *age < rstd::time::Duration::from_secs(u64(2));
}

auto missing_compile_file(const rstd::io::error::Error& error) -> CompileInputStatus {
    using Kind = rstd::io::error::ErrorKind;
    auto kind  = error.kind();
    return kind == Kind { Kind::NotFound } || kind == Kind { Kind::NotADirectory }
               ? CompileInputStatus::Changed
               : CompileInputStatus::Unavailable;
}

auto validate_compile_file(const FileFingerprint& input,
                           ref<rstd::path::Path>  path,
                           bool                   freshly_hashed = false) -> CompileInputStatus {
    using Status = CompileInputStatus;
    auto current = inspect_compile_file(path);
    if (current.is_err()) return missing_compile_file(current.unwrap_err());
    if (! current->regular || current->size != input.size) return Status::Changed;
    if (input.stamp.is_some() && compile_stamp_differs(*input.stamp, *current))
        return Status::Changed;
    if (freshly_hashed || (! input.recheck_content && current->changed.is_some()))
        return Status::Stable;

    auto file = rstd::fs::File::open(path);
    if (file.is_err()) return missing_compile_file(file.unwrap_err());
    auto before = inspect_compile_file(*file);
    if (before.is_err()) return Status::Unavailable;
    if (compile_stamp_differs(*current, *before)) return Status::Changed;
    auto digest = cache::content_sha256(*file, path);
    auto after  = inspect_compile_file(*file);
    if (after.is_err()) return Status::Unavailable;
    if (compile_stamp_differs(*before, *after)) return Status::Changed;
    auto latest = inspect_compile_file(path);
    if (latest.is_err()) return missing_compile_file(latest.unwrap_err());
    if (compile_stamp_differs(*after, *latest)) return Status::Changed;
    if (digest.is_err()) return Status::Unavailable;
    return digest->as_str() == input.fingerprint.as_str() ? Status::Stable : Status::Changed;
}

auto parse_include_kind(ref<str> value) -> Option<frontend::IncludeLookupKind> {
    if (value == "quoted"_str) return Some(frontend::IncludeLookupKind::Quoted);
    if (value == "angled"_str) return Some(frontend::IncludeLookupKind::Angled);
    if (value == "next-quoted"_str) return Some(frontend::IncludeLookupKind::NextQuoted);
    if (value == "next-angled"_str) return Some(frontend::IncludeLookupKind::NextAngled);
    return None();
}

auto parse_embed_kind(ref<str> value) -> Option<frontend::EmbedLookupKind> {
    if (value == "quoted"_str) return Some(frontend::EmbedLookupKind::Quoted);
    if (value == "angled"_str) return Some(frontend::EmbedLookupKind::Angled);
    return None();
}

auto parse_external_macro_state(ref<str> value) -> Option<frontend::ExternalMacroState> {
    if (value == "defined"_str) return Some(frontend::ExternalMacroState::Defined);
    if (value == "undefined"_str) return Some(frontend::ExternalMacroState::Undefined);
    return None();
}

auto restore_external_macro(scan_cache_wire::ExternalMacro value)
    -> Option<frontend::ExternalMacroMaterialization> {
    if (value.name.is_empty() || value.dependency_key.is_empty() ||
        value.value_identity.is_empty()) {
        return None();
    }
    auto state = parse_external_macro_state(value.state.as_str());
    if (state.is_none() ||
        (*state == frontend::ExternalMacroState::Defined) != value.compiler_definition.is_some()) {
        return None();
    }
    return Some(frontend::ExternalMacroMaterialization {
        .name                = rstd::move(value.name),
        .dependency_key      = rstd::move(value.dependency_key),
        .value_identity      = rstd::move(value.value_identity),
        .state               = *state,
        .compiler_definition = rstd::move(value.compiler_definition),
    });
}

auto restore_resolved_include(scan_cache_wire::ResolvedLookup value)
    -> frontend::ResolvedIncludeCandidate {
    return frontend::ResolvedIncludeCandidate {
        .requested_path = PathBuf::from(value.requested.as_str()),
        .canonical_path = PathBuf::from(value.canonical.as_str()),
        .search_index   = usize(static_cast<size_t>(value.search_index.to_primitive())),
    };
}

auto restore_include_lookup(scan_cache_wire::IncludeLookup value)
    -> Option<frontend::IncludeLookupDependency> {
    auto kind = parse_include_kind(value.kind.as_str());
    if (kind.is_none() || value.name.is_empty()) return None();
    auto missing = Vec<PathBuf>::with_capacity(value.missing.len());
    for (auto& path : value.missing) missing.push(PathBuf::from(path.as_str()));
    auto previous = Option<usize> {};
    if (value.previous_search_index.is_some()) {
        previous = Some(usize(static_cast<size_t>(value.previous_search_index->to_primitive())));
    }
    auto resolved = Option<frontend::ResolvedIncludeCandidate> {};
    if (value.resolved.is_some()) {
        resolved = Some(restore_resolved_include(rstd::move(value.resolved).unwrap_unchecked()));
    }
    return Some(frontend::IncludeLookupDependency {
        .kind                  = *kind,
        .name                  = rstd::move(value.name),
        .including_path        = PathBuf::from(value.including.as_str()),
        .previous_search_index = previous,
        .missing_candidates    = rstd::move(missing),
        .resolved              = rstd::move(resolved),
    });
}

auto restore_embed_lookup(scan_cache_wire::EmbedLookup value)
    -> Option<frontend::EmbedLookupDependency> {
    auto kind = parse_embed_kind(value.kind.as_str());
    if (kind.is_none() || value.name.is_empty()) return None();
    auto missing = Vec<PathBuf>::with_capacity(value.missing.len());
    for (auto& path : value.missing) missing.push(PathBuf::from(path.as_str()));
    auto resolved = Option<frontend::ResolvedEmbedCandidate> {};
    if (value.resolved.is_some()) {
        auto stored = rstd::move(value.resolved).unwrap_unchecked();
        resolved    = Some(frontend::ResolvedEmbedCandidate {
            .requested_path = PathBuf::from(stored.requested.as_str()),
            .canonical_path = PathBuf::from(stored.canonical.as_str()),
            .search_index   = usize(static_cast<size_t>(stored.search_index.to_primitive())),
        });
    }
    return Some(frontend::EmbedLookupDependency {
        .kind               = *kind,
        .name               = rstd::move(value.name),
        .including_path     = PathBuf::from(value.including.as_str()),
        .missing_candidates = rstd::move(missing),
        .resolved           = rstd::move(resolved),
    });
}

auto restore_snapshot(scan_cache_wire::Snapshot value) -> Option<frontend::FrontendSnapshot> {
    auto provided = Option<frontend::ProvidedModule> {};
    if (value.provided.is_some()) {
        auto stored = rstd::move(value.provided).unwrap_unchecked();
        provided    = Some(frontend::ProvidedModule {
            .logical_name = rstd::move(stored.logical_name),
            .is_interface = stored.interface,
        });
    }
    auto imports = Vec<frontend::ModuleImport>::with_capacity(value.imports.len());
    for (auto& stored : value.imports) {
        imports.push(frontend::ModuleImport {
            .logical_name = rstd::move(stored.logical_name),
            .location =
                frontend::DependencyLocation {
                    .path = PathBuf::from(stored.location.path.as_str()),
                    .line = usize(static_cast<size_t>(stored.location.line.to_primitive())),
                },
            .exported = stored.exported,
        });
    }
    auto scoped_attributes =
        Vec<frontend::ScopedAttributeUse>::with_capacity(value.scoped_attributes.len());
    for (auto& stored : value.scoped_attributes) {
        if (stored.scope.is_empty() || stored.name.is_empty()) return None();
        scoped_attributes.push(frontend::ScopedAttributeUse {
            .scope = rstd::move(stored.scope),
            .name  = rstd::move(stored.name),
        });
    }
    auto attribute_uses = Vec<frontend::AttributeUse>::with_capacity(value.attribute_uses.len());
    for (auto& stored : value.attribute_uses) {
        if (stored.syntax > u64(2) || stored.name.is_empty() || stored.location.path.is_empty() ||
            stored.location.line == u64 {} || stored.column == u64 {} ||
            stored.location.line > u64(usize::MAX.to_primitive()) ||
            stored.column > u64(usize::MAX.to_primitive()))
            return None();
        attribute_uses.push(frontend::AttributeUse {
            .syntax = static_cast<frontend::AttributeSyntax>(stored.syntax.to_primitive()),
            .scope  = rstd::move(stored.scope),
            .name   = rstd::move(stored.name),
            .location =
                frontend::DependencyLocation {
                    .path = PathBuf::from(stored.location.path.as_str()),
                    .line = usize(static_cast<size_t>(stored.location.line.to_primitive())),
                },
            .column = usize(static_cast<size_t>(stored.column.to_primitive())),
        });
    }
    auto headers = Vec<PathBuf>::with_capacity(value.header_inputs.len());
    for (auto& path : value.header_inputs) headers.push(PathBuf::from(path.as_str()));
    auto embedded = Vec<frontend::EmbeddedInput>::with_capacity(value.embedded_inputs.len());
    for (auto& stored : value.embedded_inputs) {
        if (stored.digest.is_empty()) return None();
        embedded.push(frontend::EmbeddedInput {
            .path   = PathBuf::from(stored.path.as_str()),
            .size   = stored.size,
            .digest = rstd::move(stored.digest),
            .offset = usize(static_cast<size_t>(stored.offset.to_primitive())),
            .length = usize(static_cast<size_t>(stored.length.to_primitive())),
        });
    }
    auto macros =
        Vec<frontend::ExternalMacroMaterialization>::with_capacity(value.external_macros.len());
    for (auto& stored : value.external_macros) {
        auto macro = restore_external_macro(rstd::move(stored));
        if (macro.is_none()) return None();
        macros.push(rstd::move(macro).unwrap_unchecked());
    }
    return Some(frontend::FrontendSnapshot {
        .source                = PathBuf::from(value.source.as_str()),
        .provided              = rstd::move(provided),
        .implementation_module = rstd::move(value.implementation_module),
        .imports               = rstd::move(imports),
        .scoped_attributes     = rstd::move(scoped_attributes),
        .attribute_uses        = rstd::move(attribute_uses),
        .attribute_scopes =
            frontend::AttributeScopeUsage {
                .scopes   = rstd::move(value.attribute_scopes),
                .complete = value.attribute_scopes_complete,
            },
        .header_inputs            = rstd::move(headers),
        .embedded_inputs          = rstd::move(embedded),
        .external_macros          = rstd::move(macros),
        .preprocessor_environment = rstd::move(value.preprocessor_environment),
        .input_bytes              = usize(static_cast<size_t>(value.input_bytes.to_primitive())),
    });
}

} // namespace

auto ScanCacheSession::clone_error(const SharedFingerprintError& error) -> CacheError {
    if (error->is_Crypto()) return CacheError::Crypto(error->as_Crypto().source.clone());
    if (error->is_Record()) return CacheError::Record(error->as_Record().message.clone());
    const auto& value = error->as_SharedIo();
    return CacheError::SharedIo(value.operation.clone(), value.path.clone(), value.source.clone());
}

auto ScanCacheSession::clone_fingerprint_result(const FingerprintResult& value)
    -> CacheResult<FileFingerprint> {
    auto borrowed = value.as_ref();
    if (borrowed.is_err()) return Err(clone_error(borrowed.unwrap_err_unchecked()));
    return Ok(borrowed.unwrap_unchecked().clone());
}

auto ScanCacheSession::record_miss(ScanCacheMissReason reason) -> void {
    auto statistics = state_->statistics.lock().unwrap_unchecked();
    ++statistics->misses;
    switch (reason) {
    case ScanCacheMissReason::Absent: ++statistics->absent; break;
    case ScanCacheMissReason::Refresh: ++statistics->refresh; break;
    case ScanCacheMissReason::Version: ++statistics->version; break;
    case ScanCacheMissReason::Recipe: ++statistics->recipe; break;
    case ScanCacheMissReason::Corrupt: ++statistics->corrupt; break;
    case ScanCacheMissReason::Environment: ++statistics->environment; break;
    case ScanCacheMissReason::Context: ++statistics->context; break;
    case ScanCacheMissReason::Source: ++statistics->source; break;
    case ScanCacheMissReason::FileDependency: ++statistics->file_dependency; break;
    case ScanCacheMissReason::IncludeLookup: ++statistics->include_lookup; break;
    case ScanCacheMissReason::EmbedLookup: ++statistics->embed_lookup; break;
    case ScanCacheMissReason::ExternalMacro: ++statistics->external_macro; break;
    case ScanCacheMissReason::Receipt: ++statistics->receipt; break;
    case ScanCacheMissReason::None: __builtin_unreachable();
    }
}

auto ScanCacheSession::miss(ScanCacheMissReason reason) -> CacheResult<ScanCacheLookup> {
    record_miss(reason);
    return Ok(ScanCacheLookup { .reason = reason });
}

auto ScanCacheSession::file_fingerprint(ref<rstd::path::Path> path, bool verify_current) const
    -> CacheResult<FileFingerprint> {
    auto text = path_string(path);
    if (text.is_err()) return Err(rstd::move(text).unwrap_err());
    auto resolved = state_->sources.resolve(path);
    if (resolved.is_err()) {
        return Err(CacheError::Record(rstd::move(resolved).unwrap_err().message));
    }
    auto content = resolved->physical.as_path();
    auto key     = rstd::format("{}:{}{}", text->len(), text->as_str(), content);
    struct Entry {
        SharedFingerprintCell cell;
        bool                  existing {};
    };
    auto entry = [&] {
        auto fields = state_->fingerprints.lock().unwrap_unchecked();
        auto found  = fields->entries.get(key.as_str());
        if (found.is_some()) return Entry { .cell = (**found).clone(), .existing = true };
        auto created = SharedFingerprintCell::make();
        fields->entries.insert(key.clone(), created.clone());
        return Entry { .cell = rstd::move(created) };
    }();
    auto waiting     = entry.existing && entry.cell->get().is_none();
    auto started     = rstd::time::Instant::now();
    auto initialized = false;
    auto stored      = entry.cell->get_or_init([&]() -> FingerprintResult {
        initialized   = true;
        auto metadata = inspect_compile_file(content);
        if (metadata.is_err()) {
            return Err(rstd::sync::Arc<CacheError>::make(CacheError::SharedIo(
                "inspect scan cache input"_Str,
                PathBuf::from(path),
                rstd::sync::Arc<rstd::io::error::Error>::make(rstd::move(metadata).unwrap_err()))));
        }
        if (! metadata->regular) {
            return Err(rstd::sync::Arc<CacheError>::make(
                CacheError::Record(rstd::format("scan cache input '{}' is not a file", path))));
        }
        auto opened = rstd::fs::File::open(content);
        if (opened.is_err()) {
            return Err(rstd::sync::Arc<CacheError>::make(CacheError::SharedIo(
                "hash scan cache input"_Str,
                PathBuf::from(path),
                rstd::sync::Arc<rstd::io::error::Error>::make(rstd::move(opened).unwrap_err()))));
        }
        auto file    = rstd::move(opened).unwrap_unchecked();
        auto stamp   = inspect_compile_file(file);
        auto changed = [&]() -> FingerprintResult {
            return Err(rstd::sync::Arc<CacheError>::make(scan_input_changed(path)));
        };
        if (stamp.is_err()) {
            return Err(rstd::sync::Arc<CacheError>::make(CacheError::SharedIo(
                "inspect open scan cache input"_Str,
                PathBuf::from(path),
                rstd::sync::Arc<rstd::io::error::Error>::make(rstd::move(stamp).unwrap_err()))));
        }
        if (compile_stamp_differs(*metadata, *stamp)) return changed();
        auto digest = rstd_try(licrypto::Sha256::make().map_err([](licrypto::Error error) {
            return rstd::sync::Arc<CacheError>::make(
                CacheError::Crypto(rstd::sync::Arc<licrypto::Error>::make(rstd::move(error))));
        }));
        constexpr auto overlap         = usize(12);
        auto           buffer          = array<u8, 65536 + 12> {};
        auto           previous        = usize {};
        auto           volatile_macros = false;
        while (true) {
            auto block = mut_ref<u8[]> {};
            [[unsafe]] {
                block = mut_ref<u8[]>::from_raw_parts(buffer.as_mut_ptr() + overlap, usize(65536));
            }
            auto read = file.read(block);
            if (read.is_err()) {
                return Err(rstd::sync::Arc<CacheError>::make(CacheError::SharedIo(
                    "hash scan cache input"_Str,
                    PathBuf::from(path),
                    rstd::sync::Arc<rstd::io::error::Error>::make(rstd::move(read).unwrap_err()))));
            }
            if (*read == usize {}) break;
            auto bytes = buffer.as_ptr() + overlap;
            if (state_->collect_compile_evidence && ! volatile_macros) {
                auto view = std::string_view(
                    reinterpret_cast<const char*>(bytes.as_raw_ptr() - previous.to_primitive()),
                    (*read + previous).to_primitive());
                volatile_macros = view.find("__DATE__") != std::string_view::npos ||
                                  view.find("__TIME__") != std::string_view::npos ||
                                  view.find("__TIMESTAMP__") != std::string_view::npos;
                previous        = *read + previous < overlap ? *read + previous : overlap;
                std::memmove(buffer.as_mut_ptr().as_raw_ptr() + (overlap - previous).to_primitive(),
                             bytes.as_raw_ptr() + read->to_primitive() - previous.to_primitive(),
                             previous.to_primitive());
            }
            rstd_try(digest.update(slice<u8>::from_raw_parts(bytes, *read))
                         .map_err([](licrypto::Error error) {
                             return rstd::sync::Arc<CacheError>::make(CacheError::Crypto(
                                 rstd::sync::Arc<licrypto::Error>::make(rstd::move(error))));
                         }));
        }
        auto after = inspect_compile_file(file);
        if (after.is_err()) {
            return Err(rstd::sync::Arc<CacheError>::make(CacheError::SharedIo(
                "reinspect scan cache input"_Str,
                PathBuf::from(path),
                rstd::sync::Arc<rstd::io::error::Error>::make(rstd::move(after).unwrap_err()))));
        }
        if (compile_stamp_differs(*stamp, *after)) return changed();
        return Ok(FileFingerprint {
            .path        = PathBuf::from(path),
            .size        = stamp->size,
            .fingerprint = licrypto::sha256_hex(
                rstd_try(rstd::move(digest).finalize().map_err([](licrypto::Error error) {
                    return rstd::sync::Arc<CacheError>::make(CacheError::Crypto(
                        rstd::sync::Arc<licrypto::Error>::make(rstd::move(error))));
                }))),
            .physical = state_->collect_compile_evidence ? PathBuf::from(content) : PathBuf::make(),
            .stamp    = Some(*stamp),
            .recheck_content = compile_stamp_is_fresh(*stamp) || after->changed.is_none(),
            .volatile_macros = volatile_macros,
        });
    });
    {
        auto statistics = state_->statistics.lock().unwrap_unchecked();
        ++statistics->fingerprint_requests;
        if (entry.existing) ++statistics->fingerprint_hits;
        if (initialized) ++statistics->fingerprint_builds;
        if (waiting && ! initialized) {
            ++statistics->fingerprint_waits;
            statistics->fingerprint_wait =
                statistics->fingerprint_wait.saturating_add(started.elapsed());
        }
    }
    if (stored->is_err()) {
        auto fields  = state_->fingerprints.lock().unwrap_unchecked();
        auto current = fields->entries.get(key.as_str());
        if (current.is_some() && SharedFingerprintCell::ptr_eq(**current, entry.cell)) {
            (void)fields->entries.remove(key.as_str());
        }
    }
    if (verify_current && stored->is_ok()) {
        auto status = validate_compile_file(**stored, content, initialized);
        if (status == CompileInputStatus::Changed) return Err(scan_input_changed(path));
        if (status == CompileInputStatus::Unavailable) {
            return Err(
                CacheError::Record(rstd::format("cannot verify current scan input '{}'", path)));
        }
    }
    return clone_fingerprint_result(*stored);
}

auto ScanCacheSession::snapshot_matches(const frontend::lexical::SharedSourceSnapshot& snapshot,
                                        ref<str> fingerprint) -> CacheResult<bool> {
    auto path = rstd_try(path_string(snapshot->path.as_path()));
    auto cell = [&] {
        auto fields = state_->fingerprints.lock().unwrap_unchecked();
        auto found  = fields->snapshots.get(path.as_str());
        if (found.is_some() && (*found)->source.as_ptr() == snapshot.as_ptr())
            return (*found)->cell.clone();
        auto created = SharedSnapshotCell::make();
        fields->snapshots.insert(rstd::move(path),
                                 SnapshotDigest { snapshot.downgrade(), created.clone() });
        return created;
    }();
    auto digest   = cell->get_or_init([&]() -> SnapshotDigestResult {
        return licrypto::sha256_hex(snapshot->contents.as_bytes())
            .map_err([](licrypto::Error error) {
                return rstd::sync::Arc<CacheError>::make(
                    CacheError::Crypto(rstd::sync::Arc<licrypto::Error>::make(rstd::move(error))));
            });
    });
    auto borrowed = digest->as_ref();
    if (borrowed.is_err()) return Err(clone_error(borrowed.unwrap_err_unchecked()));
    return Ok(borrowed.unwrap_unchecked() == fingerprint);
}

auto ScanCacheSession::validate_source_snapshots(
    const FileFingerprint&                                      source,
    const rstd::collections::BTreeMap<String, FileFingerprint>& files,
    const Vec<frontend::SourceSnapshotObservation>&             snapshots) -> CacheResult<empty> {
    if (snapshots.is_empty() || snapshots[usize {}].path() != source.path.as_path()) {
        return Err(CacheError::Record(
            rstd::format("missing frontend snapshot for scan input '{}'", source.path.as_path())));
    }
    for (const auto& observed : snapshots) {
        auto        path = observed.path();
        const auto* file = rstd::addressof(source);
        if (path != source.path.as_path()) {
            auto text  = rstd_try(path_string(path));
            auto found = files.get(text.as_str());
            if (found.is_none()) {
                return Err(CacheError::Record(
                    rstd::format("missing fingerprint for frontend scan input '{}'", path)));
            }
            file = rstd::addressof(**found);
        }
        if (file->size != observed.snapshot->contents.len().as_cast<u64>()) {
            return Err(scan_input_changed(path));
        }
        if (! rstd_try(snapshot_matches(observed.snapshot, file->fingerprint.as_str()))) {
            return Err(scan_input_changed(path));
        }
    }
    return Ok(empty {});
}

auto ScanCacheSession::receipt(const ScanCacheInput&                                       input,
                               const FileFingerprint&                                      source,
                               const rstd::collections::BTreeMap<String, FileFingerprint>& files,
                               const Vec<frontend::IncludeLookupDependency>&               lookups,
                               const Vec<frontend::EmbedLookupDependency>& embed_lookups,
                               const frontend::FrontendResult& result) -> CacheResult<String> {
    auto hash     = rstd_try(cache::StrongCacheIdentity::create());
    auto add_path = [&](ref<rstd::path::Path> path) -> CacheResult<empty> {
        auto text = path.to_str();
        if (text.is_none()) {
            return Err(CacheError::Record(rstd::format("path '{}' is not valid UTF-8", path)));
        }
        hash.add(*text);
        return Ok(empty {});
    };
    // The project environment scopes the stored record, while this receipt identifies its inputs.
    hash.add("lito-scan-receipt-v4"_str);
    hash.add(SCAN_RECIPE);
    hash.add(input.target.as_str());
    hash.add(input.context_identity.as_str());
    hash.add(input.external_macro_schema.as_str());
    rstd_try(add_path(input.working_directory.as_path()));
    rstd_try(add_path(input.source.as_path()));
    rstd_try(add_path(input.relative_source.as_path()));
    hash.add(input.source_origin_identity.as_str());
    hash.add(source.fingerprint.as_str());
    hash.add(rstd::format("{}", files.len()).as_str());
    auto file_iter = files.iter();
    for (auto item : file_iter) {
        const auto& file = *item.template get<1>();
        rstd_try(add_path(file.path.as_path()));
        hash.add(file.fingerprint.as_str());
    }
    hash.add(rstd::format("{}", lookups.len()).as_str());
    for (const auto& lookup : lookups) {
        hash.add(scan_cache_wire::include_kind_name(lookup.kind));
        hash.add(lookup.name.as_str());
        rstd_try(add_path(lookup.including_path.as_path()));
        hash.add(lookup.previous_search_index.is_some()
                     ? rstd::format("{}", *lookup.previous_search_index).as_str()
                     : "none"_str);
        hash.add(rstd::format("{}", lookup.missing_candidates.len()).as_str());
        for (const auto& candidate : lookup.missing_candidates) {
            rstd_try(add_path(candidate.as_path()));
        }
        if (lookup.resolved.is_some()) {
            rstd_try(add_path(lookup.resolved->requested_path.as_path()));
            rstd_try(add_path(lookup.resolved->canonical_path.as_path()));
            hash.add(rstd::format("{}", lookup.resolved->search_index).as_str());
        } else {
            hash.add("unresolved"_str);
        }
    }
    hash.add(rstd::format("{}", embed_lookups.len()).as_str());
    for (const auto& lookup : embed_lookups) {
        hash.add(scan_cache_wire::embed_kind_name(lookup.kind));
        hash.add(lookup.name.as_str());
        rstd_try(add_path(lookup.including_path.as_path()));
        hash.add(rstd::format("{}", lookup.missing_candidates.len()).as_str());
        for (const auto& candidate : lookup.missing_candidates) {
            rstd_try(add_path(candidate.as_path()));
        }
        if (lookup.resolved.is_some()) {
            rstd_try(add_path(lookup.resolved->requested_path.as_path()));
            rstd_try(add_path(lookup.resolved->canonical_path.as_path()));
            hash.add(rstd::format("{}", lookup.resolved->search_index).as_str());
        } else {
            hash.add("unresolved"_str);
        }
    }
    auto encoded = rstd::json::encode_direct(scan_cache_wire::WriteSnapshot {
        rstd::addressof(result),
    });
    if (encoded.is_err()) {
        return Err(CacheError::Record(
            rstd::format("serialize scan cache result: {}", rstd::move(encoded).unwrap_err())));
    }
    hash.add(encoded->as_str());
    return rstd::move(hash).finish();
}

auto ScanCacheSession::create(const CacheEnvironment&              environment,
                              const frontend::FrontendSourceStore& sources,
                              bool collect_compile_evidence) -> ScanCacheSession {
    return ScanCacheSession { rstd::sync::Arc<State>::make(environment.scan_key_.clone(),
                                                           environment.force_refresh_,
                                                           sources.clone(),
                                                           collect_compile_evidence) };
}

void ScanCacheSession::retain_compile_evidence(
    ref<str>                                             receipt,
    FileFingerprint                                      source,
    rstd::collections::BTreeMap<String, FileFingerprint> files,
    Vec<frontend::IncludeLookupDependency>               includes,
    Vec<frontend::EmbedLookupDependency>                 embeds) {
    // Clang's depfile also lists successful __has_include queries, even for unread headers.
    auto lookup_paths = Vec<PathBuf>::make();
    auto seen         = rstd::collections::HashMap<String, empty>::make();
    for (const auto& lookup : includes) {
        if (lookup.resolved.is_none()) continue;
        auto path = lookup.resolved->canonical_path.as_path();
        auto text = path.to_str();
        if (text.is_none()) return;
        if (path == source.path.as_path() || files.contains_key(*text) || seen.contains_key(*text))
            continue;
        seen.insert(String::make(*text), empty {});
        lookup_paths.push(PathBuf::from(path));
    }
    auto captured = Vec<FileFingerprint>::with_capacity(files.len() + usize(1));
    captured.push(rstd::move(source));
    for (auto file : rstd::move(files).into_iter())
        captured.push(rstd::move(file).template get<1>());
    auto evidence = CompileScanEvidence {
        .files        = rstd::move(captured),
        .lookup_paths = rstd::move(lookup_paths),
        .includes     = rstd::move(includes),
        .embeds       = rstd::move(embeds),
    };
    auto stored = state_->compile_evidence.lock().unwrap_unchecked();
    stored->insert(String::make(receipt),
                   rstd::sync::Arc<CompileScanEvidence>::make(rstd::move(evidence)));
}

auto ScanCacheSession::compile_evidence(ref<str> receipt) const
    -> Option<rstd::sync::Arc<CompileScanEvidence>> {
    if (! state_->collect_compile_evidence) return None();
    auto stored = state_->compile_evidence.lock().unwrap_unchecked();
    auto value  = stored->get(receipt);
    if (value.is_none()) return None();
    return Some((**value).clone());
}

auto ScanCacheSession::compile_inputs(ref<str> receipt) const -> Option<CompileInputs> {
    auto evidence = compile_evidence(receipt);
    if (evidence.is_none()) return None();
    auto inputs = CompileInputs { .scan = rstd::move(evidence).unwrap() };
    for (const auto& path : inputs.scan->lookup_paths) {
        auto file = file_fingerprint(path.as_path());
        if (file.is_err()) break;
        inputs.lookup_files.push(rstd::move(file).unwrap());
    }
    return Some(rstd::move(inputs));
}

auto ScanCacheSession::validate_compile_inputs(const CompileInputs& inputs) const
    -> CompileInputStatus {
    using Status = CompileInputStatus;
    auto status  = inputs.lookup_files.len() == inputs.scan->lookup_paths.len()
                       ? Status::Stable
                       : Status::Unavailable;
    for (auto file : inputs.files()) {
        auto resolved = state_->sources.resolve(file->path.as_path());
        if (resolved.is_ok() && resolved->physical.as_path() != file->physical.as_path())
            return Status::Changed;
        auto checked = validate_compile_file(*file, file->physical.as_path());
        if (checked == Status::Changed) return Status::Changed;
        if (checked == Status::Unavailable || resolved.is_err() || file->volatile_macros)
            status = Status::Unavailable;
    }
    for (const auto& lookup : inputs.scan->includes) {
        auto valid = frontend::validate(lookup);
        if (valid.is_err())
            status = Status::Unavailable;
        else if (! *valid)
            return Status::Changed;
    }
    for (const auto& lookup : inputs.scan->embeds) {
        auto valid = frontend::validate(lookup);
        if (valid.is_err())
            status = Status::Unavailable;
        else if (! *valid)
            return Status::Changed;
    }
    return status;
}

auto ScanCacheSession::statistics() const -> ScanCacheStatistics {
    return *state_->statistics.lock().unwrap_unchecked();
}

auto ScanCacheSession::lookup(const ScanCacheInput& input) -> CacheResult<ScanCacheLookup> {
    if (state_->force_refresh) return miss(ScanCacheMissReason::Refresh);
    auto exists = rstd::fs::exists(input.record.as_path());
    if (exists.is_err()) {
        return Err(CacheError::Io(
            "inspect scan record"_Str, input.record.clone(), rstd::move(exists).unwrap_err()));
    }
    if (! *exists) return miss(ScanCacheMissReason::Absent);
    auto contents = rstd::fs::read_to_string(input.record.as_path());
    if (contents.is_err()) {
        return Err(CacheError::Io(
            "read scan record"_Str, input.record.clone(), rstd::move(contents).unwrap_err()));
    }
    auto decoded = rstd::json::decode_direct<scan_cache_wire::Receipt>(contents->as_str());
    if (decoded.is_err()) return miss(ScanCacheMissReason::Corrupt);
    auto document    = rstd::move(decoded).unwrap_unchecked();
    auto source_path = path_string(input.source.as_path());
    auto relative    = path_string(input.relative_source.as_path());
    auto working     = path_string(input.working_directory.as_path());
    if (source_path.is_err()) return Err(rstd::move(source_path).unwrap_err());
    if (relative.is_err()) return Err(rstd::move(relative).unwrap_err());
    if (working.is_err()) return Err(rstd::move(working).unwrap_err());
    if (document.state.as_str() != "complete"_str || document.recipe.is_empty() ||
        document.environment.is_empty() || document.target.is_empty() ||
        document.context.is_empty() || document.source_origin.is_empty() ||
        document.working_directory.is_empty() || document.receipt.is_empty() ||
        document.external_macro_schema.is_empty()) {
        return miss(ScanCacheMissReason::Corrupt);
    }
    if (document.version != SCAN_CACHE_VERSION) return miss(ScanCacheMissReason::Version);
    if (document.recipe.as_str() != SCAN_RECIPE) return miss(ScanCacheMissReason::Recipe);
    if (document.environment.as_str() != state_->environment.as_str()) {
        return miss(ScanCacheMissReason::Environment);
    }
    if (document.target.as_str() != input.target.as_str() ||
        document.context.as_str() != input.context_identity.as_str() ||
        document.source_origin.as_str() != input.source_origin_identity.as_str() ||
        document.working_directory.as_str() != working->as_str()) {
        return miss(ScanCacheMissReason::Context);
    }
    if (document.external_macro_schema.as_str() != input.external_macro_schema.as_str()) {
        return miss(ScanCacheMissReason::ExternalMacro);
    }
    if (document.source.path.as_str() != source_path->as_str() ||
        document.source.relative.as_str() != relative->as_str() ||
        document.source.fingerprint.is_empty()) {
        return miss(ScanCacheMissReason::Source);
    }
    auto source_file = file_fingerprint(input.source.as_path());
    if (source_file.is_err()) return Err(rstd::move(source_file).unwrap_err());
    if (source_file->size != document.source.size ||
        source_file->fingerprint.as_str() != document.source.fingerprint.as_str()) {
        return miss(ScanCacheMissReason::Source);
    }
    auto files = rstd::collections::BTreeMap<String, FileFingerprint>::make();
    for (auto& item : document.files) {
        if (item.path.is_empty() || item.fingerprint.is_empty() ||
            files.contains_key(item.path.as_str())) {
            return miss(ScanCacheMissReason::Corrupt);
        }
        auto path   = PathBuf::from(item.path.as_str());
        auto exists = rstd::fs::exists(path.as_path());
        if (exists.is_err()) {
            return Err(CacheError::Io("inspect scan input"_Str,
                                      PathBuf::from(path.as_path()),
                                      rstd::move(exists).unwrap_err()));
        }
        if (! *exists) return miss(ScanCacheMissReason::FileDependency);
        auto metadata = rstd::fs::metadata(path.as_path());
        if (metadata.is_err()) {
            return Err(CacheError::Io("inspect scan input"_Str,
                                      PathBuf::from(path.as_path()),
                                      rstd::move(metadata).unwrap_err()));
        }
        if (! metadata->is_file()) return miss(ScanCacheMissReason::FileDependency);
        auto current = file_fingerprint(path.as_path());
        if (current.is_err()) return Err(rstd::move(current).unwrap_err());
        if (current->size != item.size ||
            current->fingerprint.as_str() != item.fingerprint.as_str()) {
            return miss(ScanCacheMissReason::FileDependency);
        }
        files.insert(rstd::move(item.path), rstd::move(current).unwrap());
    }
    auto lookups =
        Vec<frontend::IncludeLookupDependency>::with_capacity(document.include_lookups.len());
    for (auto& item : document.include_lookups) {
        auto lookup = restore_include_lookup(rstd::move(item));
        if (lookup.is_none()) return miss(ScanCacheMissReason::Corrupt);
        auto valid = frontend::validate(*lookup);
        if (valid.is_err()) {
            return Err(CacheError::Record(rstd::move(valid).unwrap_err()));
        }
        if (! *valid) {
            return miss(ScanCacheMissReason::IncludeLookup);
        }
        lookups.push(rstd::move(lookup).unwrap());
    }
    auto embed_lookups =
        Vec<frontend::EmbedLookupDependency>::with_capacity(document.embed_lookups.len());
    for (auto& item : document.embed_lookups) {
        auto lookup = restore_embed_lookup(rstd::move(item));
        if (lookup.is_none()) return miss(ScanCacheMissReason::Corrupt);
        auto valid = frontend::validate(*lookup);
        if (valid.is_err()) {
            return Err(CacheError::Record(rstd::move(valid).unwrap_err()));
        }
        if (! *valid) return miss(ScanCacheMissReason::EmbedLookup);
        embed_lookups.push(rstd::move(lookup).unwrap());
    }
    auto stored_snapshot = restore_snapshot(rstd::move(document.result));
    if (stored_snapshot.is_none()) {
        return miss(ScanCacheMissReason::Corrupt);
    }
    auto restored = frontend::restore(rstd::move(stored_snapshot).unwrap());
    if (restored.is_none() || restored->source.as_path() != input.source.as_path() ||
        restored->preprocessor_environment.as_str() != input.preprocessor_environment.as_str()) {
        return miss(ScanCacheMissReason::Environment);
    }
    for (const auto& macro : restored->external_macros) {
        if (! input.external_macros->validates(macro)) {
            return miss(ScanCacheMissReason::ExternalMacro);
        }
    }
    auto header_paths = rstd::collections::BTreeMap<String, empty>::make();
    for (const auto& header : restored->header_inputs) {
        auto path = path_string(header.as_path());
        if (path.is_err()) return Err(rstd::move(path).unwrap_err());
        if (header_paths.contains_key(path->as_str()) || ! files.contains_key(path->as_str())) {
            return miss(ScanCacheMissReason::Corrupt);
        }
        header_paths.insert(rstd::move(path).unwrap(), empty {});
    }
    auto dependency_paths = rstd::move(header_paths);
    for (const auto& embedded : restored->embedded_inputs) {
        auto path = path_string(embedded.path.as_path());
        if (path.is_err()) return Err(rstd::move(path).unwrap_err());
        if (! files.contains_key(path->as_str())) return miss(ScanCacheMissReason::Corrupt);
        dependency_paths.insert(rstd::move(path).unwrap(), empty {});
    }
    if (dependency_paths.len() != files.len()) {
        return miss(ScanCacheMissReason::Corrupt);
    }
    auto expected_receipt = receipt(input, *source_file, files, lookups, embed_lookups, *restored);
    if (expected_receipt.is_err()) return Err(rstd::move(expected_receipt).unwrap_err());
    if (expected_receipt->as_str() != document.receipt.as_str()) {
        return miss(ScanCacheMissReason::Receipt);
    }
    {
        auto statistics = state_->statistics.lock().unwrap_unchecked();
        ++statistics->hits;
    }
    if (state_->collect_compile_evidence)
        retain_compile_evidence(expected_receipt->as_str(),
                                rstd::move(source_file).unwrap(),
                                rstd::move(files),
                                rstd::move(lookups),
                                rstd::move(embed_lookups));
    return Ok(ScanCacheLookup {
        .hit    = Some(frontend::FrontendAnalysis {
            .result           = rstd::move(restored).unwrap(),
            .context_identity = input.context_identity.clone(),
            .receipt          = rstd::move(expected_receipt).unwrap(),
            .origin           = frontend::FrontendAnalysisOrigin::PersistentCache,
        }),
        .reason = ScanCacheMissReason::None,
    });
}

auto ScanCacheSession::publish(const ScanCacheInput&              input,
                               frontend::UncachedFrontendAnalysis value)
    -> CacheResult<frontend::FrontendAnalysis> {
    auto source_file = file_fingerprint(input.source.as_path(), true);
    if (source_file.is_err()) return Err(rstd::move(source_file).unwrap_err());
    auto files = rstd::collections::BTreeMap<String, FileFingerprint>::make();
    for (const auto& header : value.result.header_inputs) {
        auto path = path_string(header.as_path());
        if (path.is_err()) return Err(rstd::move(path).unwrap_err());
        if (files.contains_key(path->as_str())) continue;
        auto file = file_fingerprint(header.as_path(), true);
        if (file.is_err()) return Err(rstd::move(file).unwrap_err());
        files.insert(rstd::move(path).unwrap(), rstd::move(file).unwrap());
    }
    for (const auto& embedded : value.result.embedded_inputs) {
        auto path = rstd_try(path_string(embedded.path.as_path()));
        if (! files.contains_key(path.as_str())) {
            auto file = rstd_try(file_fingerprint(embedded.path.as_path(), true));
            files.insert(path.clone(), rstd::move(file));
        }
        const auto& file = **files.get(path.as_str());
        if (file.size != embedded.size || file.fingerprint.as_str() != embedded.digest.as_str()) {
            return Err(scan_input_changed(embedded.path.as_path()));
        }
    }
    rstd_try(validate_source_snapshots(*source_file, files, value.source_snapshots));
    auto validate_lookups = [](const auto& lookups) -> CacheResult<empty> {
        for (const auto& lookup : lookups) {
            auto valid = frontend::validate(lookup);
            if (valid.is_err()) return Err(CacheError::Record(rstd::move(valid).unwrap_err()));
            if (! *valid) {
                return Err(CacheError::Record(
                    rstd::format("lookup for '{}' changed while scanning '{}'; retry the build",
                                 lookup.name.as_str(),
                                 lookup.including_path.as_path())));
            }
        }
        return Ok(empty {});
    };
    rstd_try(validate_lookups(value.include_lookups));
    rstd_try(validate_lookups(value.embed_lookups));
    auto scan_receipt = receipt(
        input, *source_file, files, value.include_lookups, value.embed_lookups, value.result);
    if (scan_receipt.is_err()) return Err(rstd::move(scan_receipt).unwrap_err());
    auto cacheable =
        value.result.preprocessor_environment.as_str() == input.preprocessor_environment.as_str();
    if (cacheable) {
        auto working = input.working_directory.as_path().to_str();
        if (working.is_none()) {
            return Err(CacheError::Record(
                rstd::format("path '{}' is not valid UTF-8", input.working_directory.as_path())));
        }
        auto document = scan_cache_wire::WriteReceipt<decltype(files)> {
            .version               = SCAN_CACHE_VERSION,
            .state                 = "complete"_str,
            .recipe                = SCAN_RECIPE,
            .environment           = state_->environment.as_str(),
            .target                = input.target.as_str(),
            .context               = input.context_identity.as_str(),
            .source_origin         = input.source_origin_identity.as_str(),
            .working_directory     = *working,
            .external_macro_schema = input.external_macro_schema.as_str(),
            .source =
                scan_cache_wire::WriteSource {
                    .path =
                        scan_cache_wire::WritePath {
                            input.source.as_path(),
                        },
                    .relative =
                        scan_cache_wire::WritePath {
                            input.relative_source.as_path(),
                        },
                    .size        = source_file->size,
                    .fingerprint = source_file->fingerprint.as_str(),
                },
            .files           = rstd::addressof(files),
            .include_lookups = rstd::addressof(value.include_lookups),
            .embed_lookups   = rstd::addressof(value.embed_lookups),
            .result          = rstd::addressof(value.result),
            .receipt         = scan_receipt->as_str(),
        };
        auto written = write_typed_json(input.record.as_path(), document);
        if (written.is_err()) return Err(rstd::move(written).unwrap_err());
    } else {
        auto statistics = state_->statistics.lock().unwrap_unchecked();
        ++statistics->uncacheable;
    }
    if (state_->collect_compile_evidence && cacheable)
        retain_compile_evidence(scan_receipt->as_str(),
                                rstd::move(source_file).unwrap(),
                                rstd::move(files),
                                rstd::move(value.include_lookups),
                                rstd::move(value.embed_lookups));
    return Ok(frontend::FrontendAnalysis {
        .result           = rstd::move(value.result),
        .context_identity = input.context_identity.clone(),
        .receipt          = rstd::move(scan_receipt).unwrap(),
        .origin           = cacheable ? frontend::FrontendAnalysisOrigin::Native
                                      : frontend::FrontendAnalysisOrigin::Uncacheable,
    });
}

auto ScanCacheSession::begin(ScanCacheInput input) const -> ScanCacheTransaction {
    return ScanCacheTransaction(clone(), rstd::move(input));
}

} // namespace lito
