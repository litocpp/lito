module;
#include <rstd/macro.hpp>

module lito.driver:pack.elf;

import rstd;
import lito.core;
import lito.system;

using namespace rstd::prelude;
using namespace rstd::literals;
using PathBuf = rstd::path::PathBuf;

namespace lito::elf
{

struct Dependency {
    String name;
    String path;
    String canonical_path;
};

auto loader_path() -> Result<ref<str>, String> {
    auto host = rstd_try(system::detect_host_info().map_err([](const auto& error) {
        return rstd::format("cannot determine ELF host: {}", error);
    }));
    // Never execute the interpreter named by the input's PT_INTERP.
    if (host.os == "linux"_str) {
        if (host.architecture == system::Architecture::X86_64)
            return Ok("/lib64/ld-linux-x86-64.so.2"_str);
        if (host.architecture == system::Architecture::Aarch64)
            return Ok("/lib/ld-linux-aarch64.so.1"_str);
    }
    return Err("ELF deployment requires a native x86_64 or aarch64 Linux glibc host"_Str);
}

auto path_text(ref<rstd::path::Path> path) -> Result<String, String> {
    auto text = path.to_str();
    if (text.is_none()) return Err(rstd::format("ELF path '{}' is not valid UTF-8", path));
    return Ok(String::make(*text));
}

auto join_paths(const Vec<String>& paths) -> Result<String, String> {
    auto joined = String::make();
    for (const auto& path : paths) {
        auto text = path.as_str();
        if (text.is_empty() || text.contains("\0"_str) || text.contains(":"_str) ||
            text.contains(";"_str) || text.contains("\n"_str))
            return Err(rstd::format("invalid ELF library path '{}'", text));
        if (! joined.is_empty()) joined.push_str(":"_str);
        joined.push_str(text);
    }
    return Ok(rstd::move(joined));
}

auto is_loader_address(ref<str> field) -> bool {
    auto address = field.strip_prefix("(0x"_str);
    if (! address) return false;
    auto digits = address->strip_suffix(")"_str);
    if (! digits || digits->is_empty()) return false;
    for (auto byte : *digits)
        if (! rstd::ascii::is_hex_digit(byte)) return false;
    return true;
}

auto dependencies(const system::ResolvedProcessEnvironment& env,
                  ref<rstd::path::Path>                     file,
                  const Vec<String>& library_paths) -> Result<Vec<Dependency>, String> {
    auto loader = rstd_try(loader_path());
    auto args   = Vec<String>::make();
    args.push(String::make(loader));
    args.push("--list"_Str);
    if (! library_paths.is_empty()) {
        args.push("--library-path"_Str);
        args.push(rstd_try(join_paths(library_paths)));
    }
    args.push(rstd_try(path_text(file)));
    // Inherited LD_* variables must not change the resolved libraries or trace format.
    auto clean = system::CommandEnvironment { .clear = true };
    auto output =
        rstd_try(system::run_command(
                     args,
                     env,
                     None(),
                     Some(ref<system::CommandEnvironment>::from_raw_parts(rstd::addressof(clean))))
                     .map_err([&](const auto& error) {
                         return rstd::format("ELF '{}': {}", file, error);
                     }));
    if (output.exit_code != i32 {}) {
        return Err(rstd::format("{} failed for '{}' (exit {}): {}",
                                args[usize {}],
                                file,
                                output.exit_code,
                                output.standard_error.as_str().trim_ascii()));
    }
    auto remaining = output.standard_output.as_str();
    auto result    = Vec<Dependency>::make();
    while (! remaining.is_empty()) {
        auto split = remaining.split_once("\n"_str);
        auto line  = (split.is_some() ? split->get<0>() : remaining).trim_ascii();
        remaining  = split.is_some() ? split->get<1>() : ""_str;
        if (line.is_empty() || line == "statically linked"_str) continue;
        if (line.ends_with(" => not found"_str))
            return Err(rstd::format("missing dependency of '{}': {}", file, line));

        // Only the final address delimits the path, which may contain spaces.
        auto fields = line.rsplit_once(" "_str);
        if (! is_loader_address(fields ? fields->get<1>() : line))
            return Err(rstd::format("unexpected loader output for '{}': {}", file, line));
        // glibc can list an unnamed vDSO as just an address.
        if (! fields) continue;
        auto entry = fields->get<0>();
        if (entry == "linux-vdso.so.1"_str || entry == loader) continue;
        auto mapped = entry.split_once(" => "_str);
        if (mapped.is_none())
            return Err(rstd::format("unrelocatable dependency of '{}': {}", file, entry));
        auto name = mapped->get<0>();
        auto path = mapped->get<1>();
        if (path == loader) continue;
        if (name.is_empty() || name.contains("/"_str) || ! path.starts_with("/"_str))
            return Err(rstd::format("unrelocatable dependency of '{}': {}", file, entry));
        auto canonical = rstd_try(
            rstd::fs::canonicalize(PathBuf::from(path).as_path()).map_err([&](const auto& error) {
                return rstd::format("resolve '{}' for '{}': {}", path, file, error);
            }));
        result.push(Dependency { .name           = String::make(name),
                                 .path           = String::make(path),
                                 .canonical_path = rstd_try(path_text(canonical.as_path())) });
    }
    return Ok(rstd::move(result));
}

auto publish(const rstd::fs::Dir&  dir,
             ref<rstd::path::Path> name,
             slice<u8>             contents,
             rstd::fs::Permissions permissions) -> rstd::io::Result<empty> {
    auto options = rstd::fs::File::options();
    options.write(true).create_new(true).mode(u32(0600));
    for (usize attempt {}; attempt < usize(64); ++attempt) {
        auto tmp     = PathBuf::from(rstd::format(".lito-elf-{}-{}", rstd::process::id(), attempt));
        auto created = dir.open_file_with(tmp.as_path(), options);
        if (created.is_err()) {
            auto error = rstd::move(created).unwrap_err();
            if (error.kind() == rstd::io::ErrorKind { rstd::io::ErrorKind::AlreadyExists })
                continue;
            return Err(rstd::move(error));
        }
        auto result = [&](rstd::fs::File out) -> rstd::io::Result<empty> {
            rstd_try(out.write_all(contents));
            rstd_try(out.set_permissions(permissions));
            return out.sync_all();
        }(rstd::move(created).unwrap());
        if (result.is_ok()) result = dir.rename(tmp.as_path(), dir, name);
        if (result.is_err()) (void)dir.remove_file(tmp.as_path());
        return result;
    }
    return Err(
        rstd::io::Error::from_kind(rstd::io::ErrorKind { rstd::io::ErrorKind::AlreadyExists }));
}

auto set_runpath(ref<rstd::path::Path> file, const Vec<String>& paths) -> Result<empty, String> {
    auto desired = rstd_try(join_paths(paths));
    auto parent  = file.parent();
    auto name    = file.file_name();
    if (parent.is_none() || name.is_none()) return Err(rstd::format("invalid ELF path '{}'", file));
    auto failure = [&](const auto& error) {
        return rstd::format("set ELF RUNPATH for '{}': {}", file, error);
    };
    auto dir     = rstd_try(rstd::fs::Dir::open_nofollow(*parent).map_err(failure));
    auto target  = ref<rstd::path::Path>(*name);
    auto options = rstd::fs::File::options();
    options.read(true).nofollow(true).nonblock(true);
    auto input    = rstd_try(dir.open_file_with(target, options).map_err(failure));
    auto metadata = rstd_try(input.metadata().map_err(failure));
    if (! metadata.is_file()) return Err(rstd::format("not a regular file: '{}'", file));
    auto bytes = Vec<u8>::make();
    rstd_try(rstd::io::read_to_end(input, bytes).map_err(failure));
    auto changed = rstd_try(artifact::set_elf_runpath(bytes, desired.as_str()).map_err(failure));
    if (! changed) return Ok(empty {});
    return publish(dir, target, bytes.as_slice(), metadata.permissions()).map_err(failure);
}

} // namespace lito::elf
