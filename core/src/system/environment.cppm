module;
#include <rstd/macro.hpp>

export module lito.system:environment;

import rstd;
import :error;

using namespace rstd::prelude;
using PathBuf = rstd::path::PathBuf;
using namespace rstd::literals;

export namespace lito::system
{

struct ProcessEnvironmentSpec {
    Vec<PathBuf> append_path;

    auto clone() const -> ProcessEnvironmentSpec {
        return ProcessEnvironmentSpec {
            .append_path = as<Clone>(append_path).clone(),
        };
    }
};

auto is_searchable_executable_name(ref<rstd::path::Path> path) -> bool {
    auto components = path.components();
    auto first      = components.next();
    return first.is_some() && first->is_normal() && components.next().is_none();
}

} // namespace lito::system

namespace lito::system
{

auto same_path(ref<rstd::path::Path> left, ref<rstd::path::Path> right) -> bool {
    return left.as_os_str().as_encoded_bytes() == right.as_os_str().as_encoded_bytes();
}

auto single_component(ref<rstd::path::Path> path) -> bool {
    auto components = path.components();
    auto first      = components.next();
    return first.is_some() && first->is_normal() && components.next().is_none();
}

auto append_search_directories(String& output, const Vec<PathBuf>& directories) -> void {
    for (usize index {}; index < directories.len(); ++index) {
        if (index != usize {}) output.push_str(", "_str);
        output.push_str(directories[index].as_path().as_os_str().to_string_lossy().as_str());
    }
}

auto executable_candidate(ref<rstd::path::Path> path) -> SystemResult<bool> {
    auto exists = rstd::fs::exists(path);
    if (exists.is_err()) {
        return Err(SystemError::Io("inspect executable candidate"_Str,
                                   PathBuf::from(path),
                                   rstd::move(exists).unwrap_err()));
    }
    if (! *exists) return Ok(false);
    auto metadata = rstd::fs::metadata(path);
    if (metadata.is_err()) {
        return Err(SystemError::Io("inspect executable candidate"_Str,
                                   PathBuf::from(path),
                                   rstd::move(metadata).unwrap_err()));
    }
    if (! metadata->is_file()) return Ok(false);
#if RSTD_OS_UNIX
    return Ok((metadata->permissions().mode() & u32(0111)) != u32 {});
#else
    return Ok(true);
#endif
}

} // namespace lito::system

export namespace lito::system
{

class ResolvedProcessEnvironment {
public:
    static auto resolve(const ProcessEnvironmentSpec& specification)
        -> SystemResult<ResolvedProcessEnvironment> {
        auto cwd = rstd::fs::canonicalize(PathBuf::from("."_str).as_path());
        if (cwd.is_err()) {
            return Err(SystemError::Io("resolve Lito invocation directory"_Str,
                                       PathBuf::from(PathBuf::from("."_str).as_path()),
                                       rstd::move(cwd).unwrap_err()));
        }
        auto inherited  = rstd::env::var_os("PATH"_str);
        auto extensions = rstd::env::var_os("PATHEXT"_str);
        if (inherited.is_some()) {
            return resolve(specification,
                           Some(inherited->as_os_str()),
                           cwd->as_path(),
                           extensions.is_some() ? Some(extensions->as_os_str()) : None());
        }
        return resolve(specification,
                       None(),
                       cwd->as_path(),
                       extensions.is_some() ? Some(extensions->as_os_str()) : None());
    }

    static auto resolve(const ProcessEnvironmentSpec& specification,
                        Option<ref<rstd::ffi::OsStr>> inherited_path,
                        ref<rstd::path::Path>         invocation_directory,
                        Option<ref<rstd::ffi::OsStr>> executable_extensions = None())
        -> SystemResult<ResolvedProcessEnvironment> {
        auto cwd = rstd::fs::canonicalize(invocation_directory);
        if (cwd.is_err()) {
            return Err(SystemError::Io("resolve Lito invocation directory"_Str,
                                       PathBuf::from(invocation_directory),
                                       rstd::move(cwd).unwrap_err()));
        }

        auto directories = Vec<PathBuf>::make();
        if (inherited_path.is_some()) {
            auto paths = rstd::env::split_paths(*inherited_path);
            for (auto path : paths) {
                if (path.is_empty()) {
                    directories.push(cwd->clone());
                } else if (path.as_path().is_relative()) {
                    directories.push(cwd->join(path.as_path()));
                } else {
                    directories.push(rstd::move(path));
                }
            }
        }
        for (const auto& path : specification.append_path) directories.push(path.clone());

        auto child_path = rstd::env::join_paths(directories.as_slice());
        if (child_path.is_err()) {
            return Err(SystemError::PathJoin(rstd::move(child_path).unwrap_err()));
        }
        auto extensions = Vec<rstd::ffi::OsString>::make();
#if RSTD_OS_WINDOWS
        auto defaults = rstd::ffi::OsString::from(".COM;.EXE;.BAT;.CMD"_str);
        auto values =
            executable_extensions.is_some() ? *executable_extensions : defaults.as_os_str();
        auto parsed = rstd::env::split_paths(values);
        for (auto extension : parsed) {
            if (! extension.is_empty()) {
                extensions.push(rstd::ffi::OsString::from(extension.as_path().as_os_str()));
            }
        }
#else
        (void)executable_extensions;
#endif
        auto epoch = rstd::env::var_os("SOURCE_DATE_EPOCH"_str);
        return Ok(ResolvedProcessEnvironment(
            rstd::move(directories),
            rstd::move(child_path).unwrap(),
            rstd::move(extensions),
            rstd::move(epoch).unwrap_or(rstd::ffi::OsString::from("0"_str))));
    }

    auto search_directories() const noexcept -> const Vec<PathBuf>& { return directories_; }
    auto child_path() const noexcept -> ref<rstd::ffi::OsStr> { return child_path_.as_os_str(); }
    auto source_date_epoch() const noexcept -> ref<rstd::ffi::OsStr> {
        return source_date_epoch_.as_os_str();
    }
    auto executable_extensions() const noexcept -> const Vec<rstd::ffi::OsString>& {
        return executable_extensions_;
    }
    auto removed_variables() const noexcept -> const Vec<String>& { return removed_variables_; }
    auto locate_executable(ref<rstd::path::Path> requested, ref<str> description) const
        -> SystemResult<Option<PathBuf>> {
        auto selected = Option<PathBuf> {};
        if (requested.is_absolute()) {
            auto executable = executable_candidate(requested);
            if (executable.is_err()) return Err(rstd::move(executable).unwrap_err());
            if (*executable) selected = Some(PathBuf::from(requested));
        } else if (single_component(requested)) {
            for (const auto& directory : search_directories()) {
                auto candidate = directory.join(requested);
#if RSTD_OS_WINDOWS
                auto executable = requested.extension().is_some()
                                      ? executable_candidate(candidate.as_path())
                                      : Ok(false);
#else
                auto executable = executable_candidate(candidate.as_path());
#endif
                if (executable.is_err()) return Err(rstd::move(executable).unwrap_err());
                if (*executable) {
                    selected = Some(rstd::move(candidate));
                    break;
                }
#if RSTD_OS_WINDOWS
                for (const auto& extension : executable_extensions()) {
                    auto name = rstd::ffi::OsString::from(requested.as_os_str());
                    name.push(extension.as_os_str());
                    auto extended_name = PathBuf::from(rstd::move(name));
                    candidate          = directory.join(extended_name.as_path());
                    executable         = executable_candidate(candidate.as_path());
                    if (executable.is_err()) return Err(rstd::move(executable).unwrap_err());
                    if (*executable) {
                        selected = Some(rstd::move(candidate));
                        break;
                    }
                }
                if (selected.is_some()) break;
#endif
            }
        } else {
            return Err(SystemError::Environment(
                rstd::format("cannot resolve {} '{}': expected an executable name or absolute path",
                             description,
                             requested)));
        }
        return Ok(rstd::move(selected));
    }
    auto locate_executable_in_directory(ref<rstd::path::Path> directory,
                                        ref<rstd::path::Path> requested,
                                        ref<str>              description) const
        -> SystemResult<Option<PathBuf>> {
        if (! single_component(requested)) {
            return Err(SystemError::Environment(
                rstd::format("cannot resolve {} '{}' in '{}': expected an executable name",
                             description,
                             requested,
                             directory)));
        }
        auto candidate  = PathBuf::from(directory).join(requested);
        auto executable = executable_candidate(candidate.as_path());
        if (executable.is_err()) return Err(rstd::move(executable).unwrap_err());
        if (*executable) return Ok(Some(rstd::move(candidate)));
#if RSTD_OS_WINDOWS
        if (requested.extension().is_none()) {
            for (const auto& extension : executable_extensions()) {
                auto name = rstd::ffi::OsString::from(requested.as_os_str());
                name.push(extension.as_os_str());
                auto extended_name = PathBuf::from(rstd::move(name));
                candidate          = PathBuf::from(directory).join(extended_name.as_path());
                executable         = executable_candidate(candidate.as_path());
                if (executable.is_err()) return Err(rstd::move(executable).unwrap_err());
                if (*executable) return Ok(Some(rstd::move(candidate)));
            }
        }
#endif
        return Ok(None());
    }
    auto without_variable(ref<str> key) const -> ResolvedProcessEnvironment {
        auto result = clone();
        for (const auto& existing : result.removed_variables_) {
            if (existing.as_str() == key) return result;
        }
        result.removed_variables_.push(String::make(key));
        return result;
    }
    auto clone() const -> ResolvedProcessEnvironment {
        auto extensions = executable_extensions_.iter()
                              .map([](auto extension) {
                                  return rstd::ffi::OsString::from(extension->as_os_str());
                              })
                              .collect<Vec<rstd::ffi::OsString>>();
        auto result = ResolvedProcessEnvironment(as<Clone>(directories_).clone(),
                                                 rstd::ffi::OsString::from(child_path_.as_os_str()),
                                                 rstd::move(extensions),
                                                 rstd::ffi::OsString::from(source_date_epoch()));
        result.removed_variables_ = removed_variables_.clone();
        return result;
    }

private:
    ResolvedProcessEnvironment(Vec<PathBuf>             directories,
                               rstd::ffi::OsString      child_path,
                               Vec<rstd::ffi::OsString> executable_extensions,
                               rstd::ffi::OsString      source_date_epoch)
        : directories_(rstd::move(directories)),
          child_path_(rstd::move(child_path)),
          executable_extensions_(rstd::move(executable_extensions)),
          source_date_epoch_(rstd::move(source_date_epoch)) {}

    Vec<PathBuf>             directories_;
    rstd::ffi::OsString      child_path_;
    Vec<rstd::ffi::OsString> executable_extensions_;
    rstd::ffi::OsString      source_date_epoch_;
    Vec<String>              removed_variables_;
};

} // namespace lito::system
