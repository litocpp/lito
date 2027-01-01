module;
#include <rstd/macro.hpp>

module lito.cpp;

import :package.adapter;

import rstd;
import lito.core;
import :build.configuration;
import lito.system;
import :compiler.option;
import :compiler.binding;
import :c.compiler;
import :compiler.identity;
import :package.metadata;
import :package.spec;
import :package.target;
import :compiler.parser;
import :compiler.policy;
import :build.profile;
import :header;
import :source.discovery;
import :usage;

using namespace rstd::prelude;
using namespace lito::system;
using namespace rstd::literals;
using lito::dependency::CppLanguageRequirements;
using lito::dependency::CppUsageRequirements;

namespace lito::cpp
{

auto make_package_condition_context(const lito::package::ResolvedPackage& package,
                                    const BuildConfiguration&             configuration,
                                    const ProfileSpec&                    profile,
                                    const BuildPlatform& platform) -> lito::condition::Context {
    auto environment = lito::package::make_condition_environment(
        platform,
        profile.name.as_str(),
        lito::config::standard_library_name(configuration.standard_library),
        lito::config::standard_library_runtime_name(configuration.standard_library_runtime));
    return lito::package::make_package_condition_context(package, environment);
}

auto resolve_target_source_groups(lito::package::ResolvedPackage& package,
                                  const lito::condition::Context& context)
    -> lito::package::PackageResult<empty> {
    for (auto& target : package.manifest.targets) {
        auto& source = lito::manifest::package_target_source(target);
        for (const auto& conditional : source.conditions) {
            auto matched = lito::condition::evaluate(conditional.condition, context);
            if (matched.is_err()) {
                return Err(lito::package::PackageError::Message(rstd::format(
                    "package '{}' manifest '{}' target '{}::{}' condition '{}' is invalid: {}",
                    package.manifest.name.as_str(),
                    package.manifest.manifest_path.as_path(),
                    package.manifest.name.as_str(),
                    lito::manifest::package_target_name(target),
                    conditional.source.as_str(),
                    rstd::move(matched).unwrap_err())));
            }
            if (! *matched) continue;
            for (const auto& group : conditional.source_groups) {
                auto present = false;
                for (const auto& existing : source.source_groups) {
                    if (existing == group.as_str()) present = true;
                }
                if (! present) source.source_groups.push(group.clone());
            }
        }
        source.conditions.clear();
    }
    return Ok(empty {});
}

auto resolve_external_dependency_conditions(lito::package::ResolvedPackage& package,
                                            const lito::condition::Context& context)
    -> lito::package::PackageResult<empty> {
    return lito::package::resolve_external_dependency_conditions(package, context);
}

auto parse_options(const CppArgumentParser&        parser,
                   const Vec<String>&              options,
                   String                          source,
                   lito::manifest::PackageLanguage language)
    -> lito::package::PackageResult<LanguageArgumentLayer> {
    if (language == lito::manifest::PackageLanguage::C) {
        auto parsed = parser.parse_c(options, source.as_str());
        if (parsed.is_err()) {
            return Err(lito::package::PackageError::Configuration(
                erase_error(rstd::move(parsed).unwrap_err())));
        }
        return Ok(LanguageArgumentLayer::C(rstd::move(parsed).unwrap()));
    }
    auto parsed = parser.parse(options, source.as_str());
    if (parsed.is_err()) {
        return Err(lito::package::PackageError::Configuration(
            erase_error(rstd::move(parsed).unwrap_err())));
    }
    return Ok(LanguageArgumentLayer::Cpp(rstd::move(parsed).unwrap()));
}

auto usage_source(const lito::manifest::PackageManifest& package, ref<str> field) -> String {
    return rstd::format("package '{}' manifest '{}' {}",
                        package.name.as_str(),
                        package.manifest_path.as_path(),
                        field);
}

auto definition_name(ref<str> value) -> ref<str> {
    auto separator = value.find("="_str);
    return separator.is_some() ? value.split_at(*separator).template get<0>() : value;
}

auto package_metadata_macro(ref<str> name) -> bool {
    return name == "LITO_PKG_VERSION"_str || name.starts_with("LITO_FEAT_"_str);
}

auto valid_system_library_name(ref<str> name) -> bool {
    return ! name.is_empty() && ! name.starts_with("-"_str) && ! name.starts_with("/"_str) &&
           ! name.contains("/"_str) && ! name.contains("\\"_str) && ! name.contains(":"_str) &&
           ! name.contains(" "_str) && ! name.contains("\t"_str) && ! name.contains("\n"_str) &&
           ! name.contains("\r"_str);
}

auto validate_usage(const lito::manifest::PackageManifest& package, bool has_link_action)
    -> lito::package::PackageResult<empty> {
    const auto& usage                = package.usage;
    auto        validate_definitions = [&](const Vec<String>& definitions,
                                           ref<str> field) -> lito::package::PackageResult<empty> {
        for (const auto& definition : definitions) {
            auto name = definition_name(definition.as_str());
            if (! is_profile_owned_definition(definition.as_str()) &&
                ! package_metadata_macro(name)) {
                continue;
            }
            return Err(lito::package::PackageError::Message(
                rstd::format("{} definition '{}' overrides a Lito-owned setting",
                             usage_source(package, field).as_str(),
                             definition.as_str())));
        }
        return Ok(empty {});
    };
    rstd_try(validate_definitions(usage.public_definitions, "public-definitions"_str));
    rstd_try(validate_definitions(usage.private_definitions, "private-definitions"_str));
    if (! has_link_action && ! usage.linker_options.is_empty()) {
        return Err(lito::package::PackageError::Message(
            rstd::format("{} requires a shared library, binary, test, or benchmark target",
                         usage_source(package, "usage.linker-options"_str).as_str())));
    }
    return Ok(empty {});
}

auto output_name(ArtifactKind                    kind,
                 ref<str>                        declared_name,
                 const lito::system::TargetInfo& target,
                 const Option<AttachmentTarget>& attachment) -> String {
    auto product_kind = lito::artifact::ProductKind::Executable;
    if (kind == ArtifactKind::StaticLibrary || kind == ArtifactKind::CompilerPlugin ||
        kind == ArtifactKind::ProcMacroProvider || kind == ArtifactKind::AttachmentArchive) {
        product_kind = lito::artifact::ProductKind::StaticLibrary;
    } else if (kind == ArtifactKind::SharedLibrary) {
        product_kind = lito::artifact::ProductKind::SharedLibrary;
    }
    auto result = lito::artifact::product_name(product_kind, declared_name, target);
    if (kind == ArtifactKind::AttachmentArchive) {
        auto suffix = target.family == lito::system::TargetFamily::Windows ? ".lib"_str : ".a"_str;
        result.truncate(result.len() - suffix.len());
        result.push_ascii('.');
        result.push_str(lito::package::package_target_kind_name(attachment->consumer_target.kind));
        result.push_str(suffix);
    }
    return result;
}

auto contains_source(const Vec<PathBuf>& sources, ref<rstd::path::Path> candidate) -> bool {
    return sources.iter().any([&](auto source) {
        return source->as_path() == candidate;
    });
}

auto append_conditional_unique(Vec<String>& output, const Vec<String>& input) -> void {
    for (const auto& value : input) {
        auto present = false;
        for (const auto& existing : output) {
            if (existing.as_str() == value.as_str()) {
                present = true;
                break;
            }
        }
        if (! present) output.push(value.clone());
    }
}

auto append_conditional_unique(Vec<PathBuf>& output, const Vec<PathBuf>& input) -> void {
    for (const auto& value : input) {
        auto present = false;
        for (const auto& existing : output) {
            if (existing.as_path() == value.as_path()) {
                present = true;
                break;
            }
        }
        if (! present) output.push(value.clone());
    }
}

auto append_conditional_unique(Vec<lito::dependency::IncludeDirectoryRequirement>&       output,
                               const Vec<lito::dependency::IncludeDirectoryRequirement>& input)
    -> void {
    for (const auto& value : input) {
        auto present = false;
        for (const auto& existing : output) {
            if (existing.root == value.root && existing.path.as_path() == value.path.as_path()) {
                present = true;
                break;
            }
        }
        if (! present) output.push(value.clone());
    }
}

auto append_conditional_unique(Vec<lito::dependency::DeclaredFrameworkRequirement>&       output,
                               const Vec<lito::dependency::DeclaredFrameworkRequirement>& input)
    -> void {
    for (const auto& value : input) {
        auto present = false;
        for (const auto& existing : output) {
            if (existing.name.as_str() == value.name.as_str()) {
                present = true;
                break;
            }
        }
        if (! present) output.push(value.clone());
    }
}

struct DefinitionRecord {
    String name;
    String value;
    String source;
};

auto add_cpp_requirements(CppLanguageRequirements&                           requirements,
                          const lito::dependency::DeclaredUsageRequirements& usage,
                          ref<str>                                           source) -> void {
    if (usage.exceptions.is_some() && *usage.exceptions && requirements.exceptions.is_none())
        requirements.exceptions = Some(rstd::format("{}.exceptions", source));
    if (usage.rtti.is_some() && *usage.rtti && requirements.rtti.is_none())
        requirements.rtti = Some(rstd::format("{}.rtti", source));
}

auto apply_package_configuration(lito::package::ResolvedPackage& package,
                                 const BuildConfiguration&       configuration,
                                 const ProfileSpec&              profile,
                                 const BuildPlatform&            platform,
                                 bool has_library) -> lito::package::PackageResult<empty> {
    if (package.cpp_usage_requirements.is_some()) return Ok(empty {});
    auto context = make_package_condition_context(package, configuration, profile, platform);

    rstd_try(lito::package::resolve_instance_conditions(package, context, package.host_view));

    auto       matched_threads        = Option<bool> {};
    auto       matched_threads_source = Option<String> {};
    auto       definitions            = Vec<DefinitionRecord>::make();
    const auto record_definitions = [&](const Vec<String>& values,
                                        ref<str> source) -> lito::package::PackageResult<empty> {
        for (const auto& value : values) {
            const auto name      = definition_name(value.as_str());
            auto       duplicate = false;
            for (const auto& existing : definitions) {
                if (existing.name.as_str() != name) continue;
                if (existing.value.as_str() == value.as_str()) {
                    duplicate = true;
                    break;
                }
                return Err(lito::package::PackageError::Message(
                    rstd::format("package '{}' defines macro '{}' as '{}' from {} and '{}' from {}",
                                 package.manifest.name.as_str(),
                                 name,
                                 existing.value.as_str(),
                                 existing.source.as_str(),
                                 value.as_str(),
                                 source)));
            }
            if (duplicate) continue;
            definitions.push(DefinitionRecord {
                .name   = String::make(name),
                .value  = value.clone(),
                .source = String::make(source),
            });
        }
        return Ok(empty {});
    };
    rstd_try(record_definitions(
        package.manifest.usage.public_definitions,
        usage_source(package.manifest, "usage.public-definitions"_str).as_str()));
    rstd_try(record_definitions(
        package.manifest.usage.private_definitions,
        usage_source(package.manifest, "usage.private-definitions"_str).as_str()));
    auto cpp_requirements = CppUsageRequirements {};
    auto base_source      = usage_source(package.manifest, "usage"_str);
    add_cpp_requirements(cpp_requirements.ordinary, package.manifest.usage, base_source.as_str());
    add_cpp_requirements(
        cpp_requirements.compiler_extension, package.manifest.usage, base_source.as_str());
    for (const auto& conditional : package.manifest.conditions) {
        auto matches =
            [&](const lito::condition::Context& environment) -> lito::package::PackageResult<bool> {
            auto matched = lito::condition::evaluate(conditional.condition, environment);
            if (matched.is_err()) {
                return Err(lito::package::PackageError::Message(
                    rstd::format("package '{}' manifest '{}' condition '{}' is invalid: {}",
                                 package.manifest.name.as_str(),
                                 package.manifest.manifest_path.as_path(),
                                 conditional.source.as_str(),
                                 rstd::move(matched).unwrap_err())));
            }
            return Ok(*matched);
        };
        const auto& overlay            = conditional.usage;
        auto&       usage              = package.manifest.usage;
        const auto  conditional_source = rstd::format("manifest '{}' condition '{}'",
                                                      package.manifest.manifest_path.as_path(),
                                                      conditional.source.as_str());
        if (conditional.exceptions_condition) {
            auto scoped_context = context.clone();
            auto source = rstd::format("{} usage.system-libraries", conditional_source.as_str());
            constexpr bool exception_states[] = { false, true };
            for (bool exceptions : exception_states) {
                scoped_context.set_bool("build.exceptions"_Str, exceptions);
                if (! rstd_try(matches(scoped_context))) continue;
                for (const auto& library : overlay.values.system_libraries) {
                    if (! valid_system_library_name(library.as_str())) {
                        return Err(lito::package::PackageError::Message(
                            rstd::format("{} contains invalid logical library name '{}'",
                                         source.as_str(),
                                         library.as_str())));
                    }
                    cpp_requirements.exception_system_libraries.push(
                        lito::dependency::ExceptionSystemLibrary {
                            .name       = library.clone(),
                            .source     = source.clone(),
                            .exceptions = exceptions,
                        });
                }
            }
            continue;
        }
        if (conditional.compiler_extension_condition) {
            auto scoped_context = context.clone();
            auto source         = rstd::format("{} usage", conditional_source.as_str());
            scoped_context.set_bool("build.compiler-extension"_Str, false);
            if (rstd_try(matches(scoped_context)))
                add_cpp_requirements(cpp_requirements.ordinary, overlay.values, source.as_str());
            scoped_context.set_bool("build.compiler-extension"_Str, true);
            if (rstd_try(matches(scoped_context)))
                add_cpp_requirements(
                    cpp_requirements.compiler_extension, overlay.values, source.as_str());
            continue;
        }
        if (! rstd_try(matches(context))) continue;
        if (overlay.values.exceptions.is_some() || overlay.values.rtti.is_some()) {
            auto source = rstd::format("{} usage", conditional_source.as_str());
            add_cpp_requirements(cpp_requirements.ordinary, overlay.values, source.as_str());
            add_cpp_requirements(
                cpp_requirements.compiler_extension, overlay.values, source.as_str());
        }
        rstd_try(
            record_definitions(overlay.values.public_definitions, conditional_source.as_str()));
        rstd_try(
            record_definitions(overlay.values.private_definitions, conditional_source.as_str()));
        append_conditional_unique(usage.public_include_directories,
                                  overlay.values.public_include_directories);
        append_conditional_unique(usage.private_include_directories,
                                  overlay.values.private_include_directories);
        append_conditional_unique(usage.public_definitions, overlay.values.public_definitions);
        append_conditional_unique(usage.private_definitions, overlay.values.private_definitions);
        for (const auto& option : overlay.values.options) usage.options.push(option.clone());
        for (const auto& option : overlay.values.linker_options)
            usage.linker_options.push(option.clone());
        append_conditional_unique(usage.system_libraries, overlay.values.system_libraries);
        append_conditional_unique(usage.frameworks, overlay.values.frameworks);
        append_conditional_unique(usage.private_include_directory_requirements,
                                  overlay.values.private_include_directory_requirements);
        append_conditional_unique(usage.public_include_directory_requirements,
                                  overlay.values.public_include_directory_requirements);
        if (overlay.declares_threads) {
            if (matched_threads.is_some() && *matched_threads != overlay.values.threads) {
                return Err(lito::package::PackageError::Message(
                    rstd::format("package '{}' has conflicting usage.threads values from {} and {}",
                                 package.manifest.name.as_str(),
                                 matched_threads_source->as_str(),
                                 conditional_source.as_str())));
            }
            matched_threads        = Some<bool>(overlay.values.threads);
            matched_threads_source = Some(conditional_source.clone());
            usage.threads          = overlay.values.threads;
        }
    }
    package.manifest.conditions.clear();

    rstd_try(resolve_target_source_groups(package, context));

    if (! has_library &&
        (! package.manifest.usage.public_include_directories.is_empty() ||
         ! package.manifest.usage.public_include_directory_requirements.is_empty() ||
         ! package.manifest.usage.public_definitions.is_empty())) {
        return Err(lito::package::PackageError::Message(
            rstd::format("package '{}' conditional public usage requires a library target",
                         package.manifest.name.as_str())));
    }
    package.cpp_usage_requirements = Some(rstd::move(cpp_requirements));
    return Ok(empty {});
}

auto validate_package_metadata_arguments(const lito::manifest::PackageManifest& package,
                                         const LanguageArgumentLayer&           arguments)
    -> lito::package::PackageResult<empty> {
    if (arguments.is_C()) {
        for (const auto& occurrence : arguments.as_C().layer.occurrences) {
            if (occurrence.argument.is_CodegenSetting()) {
                return Err(lito::package::PackageError::Message(rstd::format(
                    "package '{}' compiler option from {} overrides a Lito-owned codegen setting",
                    package.name.as_str(),
                    occurrence.source.as_str())));
            }
            if (! occurrence.argument.is_Macro()) continue;
            const auto& value = occurrence.argument.as_Macro().directive.value;
            auto        name  = definition_name(value.as_str());
            if (! is_profile_owned_definition(value.as_str()) && ! package_metadata_macro(name))
                continue;
            return Err(lito::package::PackageError::Message(
                rstd::format("package '{}' option from {} overrides Lito-owned macro '{}'",
                             package.name.as_str(),
                             occurrence.source.as_str(),
                             name)));
        }
        return Ok(empty {});
    }
    for (const auto& occurrence : arguments.as_Cpp().layer.occurrences) {
        if (occurrence.argument.is_CodegenSetting()) {
            return Err(lito::package::PackageError::Message(rstd::format(
                "package '{}' compiler option from {} overrides a Lito-owned codegen setting",
                package.name.as_str(),
                occurrence.source.as_str())));
        }
        if (! occurrence.argument.is_Macro()) continue;
        const auto& value = occurrence.argument.as_Macro().directive.value;
        auto        name  = definition_name(value.as_str());
        if (! is_profile_owned_definition(value.as_str()) && ! package_metadata_macro(name))
            continue;
        return Err(lito::package::PackageError::Message(
            rstd::format("package '{}' option from {} overrides Lito-owned macro '{}'",
                         package.name.as_str(),
                         occurrence.source.as_str(),
                         name)));
    }
    return Ok(empty {});
}

auto package_macro_path(const lito::package::ResolvedPackage& package,
                        slice<RegistryPrefixName>             registry_prefixes)
    -> Option<compiler::PathPrefixMap> {
    auto root = package.manifest.root.as_path().to_str();
    // Clang splits the mapping at the first '=' and has no escape for it.
    if (root.is_none() || root->is_empty() || root->contains("="_str)) return None();
    auto from = String::make(*root);
    if (! root->ends_with("/"_str) && ! root->ends_with("\\"_str)) from.push_str("/"_str);
    auto prefix = "local"_str;
    auto name   = package.manifest.name.as_str();
    if (package.source.registry.is_some()) {
        const auto& id = package.source.registry->release.package;
        prefix         = "registry"_str;
        name           = id.name.as_str();
        for (const auto& entry : registry_prefixes) {
            if (*entry.identity == id.registry) {
                prefix = entry.name;
                break;
            }
        }
    }
    return Some(compiler::PathPrefixMap {
        .kind            = compiler::PrefixMapKind::Macro,
        .from            = rstd::move(from),
        .to              = rstd::format("/{}/{}/", prefix, name),
        .package_default = true,
    });
}

auto package_compile_metadata(const lito::package::ResolvedPackage& package,
                              slice<RegistryPrefixName>             registry_prefixes)
    -> PackageCompileMetadata {
    auto result       = PackageCompileMetadata {};
    result.macro_path = package_macro_path(package, registry_prefixes);
    if (package.manifest.version.value.is_some()) {
        result.version = Some(package.manifest.version.value->clone());
    }
    result.features = Vec<PackageFeatureState>::with_capacity(package.features.len());
    for (const auto& feature : package.features) {
        result.features.push(PackageFeatureState {
            .name       = feature.name.clone(),
            .macro_name = feature.macro_name.clone(),
            .enabled    = feature.enabled,
        });
    }
    return result;
}

auto append_option_text(String& text, const Vec<String>& tokens) -> void {
    for (const auto& token : tokens) {
        text.push_str(" "_str);
        text.push_str(token.as_str());
    }
}

template<typename Layer>
auto split_pkg_config_options(Layer& arguments, ref<str> origin) -> Layer {
    using Scope  = PkgConfigOptionScope;
    auto local   = Layer {};
    auto ignored = String::make();
    arguments.occurrences.retain([&](const auto& occurrence) {
        auto scope = pkg_config_option_scope(occurrence.argument);
        if (scope == Scope::Usage) return true;
        if (scope == Scope::Unsupported)
            append_option_text(ignored, occurrence.raw_tokens);
        else
            local.occurrences.push(occurrence.clone());
        return false;
    });
    if (! ignored.is_empty())
        rstd::io::eprintln("lito: warning: {}: ignoring unsupported or target-wide Cflags:{}",
                           origin,
                           ignored.as_str());
    return local;
}

auto resolve_source_options(const CppArgumentParser&               parser,
                            const lito::manifest::PackageManifest& package,
                            Vec<ResolvedExternalDependency>&       external)
    -> lito::package::PackageResult<SourceOptions> {
    // File options belong to this package, even when the dependency itself is public.
    auto available = rstd::collections::BTreeMap<String, LanguageArgumentLayer>::make();
    for (auto& dependency : external) {
        if (dependency.provider != "pkg-config"_str) continue;
        for (auto& target : dependency.targets) {
            if (target.file_arguments.is_some())
                available.insert(dependency.alias.clone(), target.file_arguments.take().unwrap());
        }
    }
    auto referenced = rstd::collections::BTreeMap<String, empty>::make();
    auto result     = SourceOptions {};
    for (const auto& entry : package.source_options) {
        auto language = lito::manifest::c_manifest_source(entry.path.as_path())
                            ? lito::manifest::PackageLanguage::C
                            : lito::manifest::PackageLanguage::Cpp;
        auto field    = rstd::format("source-options.'{}'", entry.path.as_path());
        auto resolved =
            ResolvedSourceOptions { .path = package.source_root.join(entry.path.as_path()) };
        auto manual = Vec<String>::make();
        auto flush  = [&]() -> lito::package::PackageResult<empty> {
            if (manual.is_empty()) return Ok(empty {});
            auto arguments = rstd_try(
                parse_options(parser, manual, usage_source(package, field.as_str()), language));
            rstd_try(validate_package_metadata_arguments(package, arguments));
            const auto validate = [](const auto& layer) -> lito::package::PackageResult<empty> {
                for (const auto& occurrence : layer.occurrences) {
                    if (! occurrence.argument.is_Common()) continue;
                    const auto& common = occurrence.argument.as_Common().argument;
                    if (common.is_Threading() || common.is_Target() || common.is_Sysroot() ||
                        common.is_MicrosoftRuntime()) {
                        return Err(lito::package::PackageError::Message(
                            rstd::format("option from {} requires target-wide configuration",
                                         occurrence.source.as_str())));
                    }
                }
                return Ok(empty {});
            };
            if (arguments.is_C()) {
                rstd_try(validate(arguments.as_C().layer));
            } else {
                rstd_try(validate(arguments.as_Cpp().layer));
            }

            resolved.groups.push(SourceArgumentGroup { .arguments = rstd::move(arguments) });
            manual.clear();
            return Ok(empty {});
        };
        for (const auto& option : entry.options) {
            if (! option.pkg_config) {
                manual.push(option.value.clone());
                continue;
            }
            rstd_try(flush());
            auto source = available.get(option.value.as_str());
            if (source.is_none()) continue;
            referenced.insert(option.value.clone(), empty {});
            auto arguments = (*source)->is_Cpp() && language == lito::manifest::PackageLanguage::C
                                 ? LanguageArgumentLayer::C(
                                       project_cpp_arguments_to_c((*source)->as_Cpp().layer))
                                 : (*source)->clone();
            resolved.groups.push(SourceArgumentGroup { .arguments       = rstd::move(arguments),
                                                       .from_pkg_config = true });
        }
        rstd_try(flush());
        if (! resolved.groups.is_empty()) result.entries.push(rstd::move(resolved));
    }
    for (auto alias : available.keys()) {
        if (referenced.contains_key(alias->as_str())) continue;
        const auto& options = *available.get(alias->as_str()).unwrap();
        auto        flags   = String::make();
        const auto  append  = [&](const auto& layer) {
            for (const auto& item : layer.occurrences) append_option_text(flags, item.raw_tokens);
        };
        if (options.is_C())
            append(options.as_C().layer);
        else
            append(options.as_Cpp().layer);
        rstd::io::eprintln("lito: warning: package '{}' pkg-config '{}': these Cflags require a "
                           "[source-options] reference:{}",
                           package.name.as_str(),
                           alias->as_str(),
                           flags.as_str());
    }
    return Ok(rstd::move(result));
}

auto promoted_arguments(const LanguageArgumentLayer& arguments) -> LanguageArgumentLayer {
    if (arguments.is_C()) {
        auto result = lito::c::CArgumentLayer {};
        for (const auto& occurrence : arguments.as_C().layer.occurrences) {
            auto promoted = occurrence.argument.is_Common() &&
                            occurrence.argument.as_Common().argument.is_Threading();
            if (promoted) result.occurrences.push(occurrence.clone());
        }
        return LanguageArgumentLayer::C(rstd::move(result));
    }
    auto result = CppArgumentLayer {};
    for (const auto& occurrence : arguments.as_Cpp().layer.occurrences) {
        auto promoted = occurrence.argument.is_Common() &&
                        occurrence.argument.as_Common().argument.is_Threading();
        if (occurrence.argument.is_Macro()) {
            promoted = is_cpp_standard_library_mode_macro(
                occurrence.argument.as_Macro().directive.value.as_str());
        }
        if (promoted) result.occurrences.push(as<Clone>(occurrence).clone());
    }
    return LanguageArgumentLayer::Cpp(rstd::move(result));
}

struct UsageLinkResolution {
    lito::link::Requirements requirements;
    Vec<String>              options;
};

auto append_package_link_options(UsageLinkResolution&   result,
                                 const Vec<String>&     options,
                                 String                 source,
                                 lito::artifact::Format format)
    -> lito::package::PackageResult<empty> {
    if (options.is_empty()) return Ok(empty {});
    auto normalized = lito::link::normalize_arguments(
        lito::link::ArgumentSequence {
            .tokens   = options.clone(),
            .source   = source.clone(),
            .identity = source.clone(),
        },
        format);
    if (normalized.is_err())
        return Err(lito::package::PackageError::Message(
            rstd::format("{}", rstd::move(normalized).unwrap_err())));
    if (normalized->requirements.posix_threads)
        return Err(lito::package::PackageError::Message(
            rstd::format("{} option '-pthread' must be declared as usage.threads", source)));
    if (! normalized->profile_arguments.is_empty()) {
        const auto& occurrence = normalized->profile_arguments[usize {}];
        return Err(lito::package::PackageError::Message(
            rstd::format("{} option '{}' overrides a Lito-owned setting",
                         source,
                         occurrence.raw_tokens[usize {}].as_str())));
    }
    lito::link::append_requirements(result.requirements, normalized->requirements);
    for (auto& option : normalized->arguments.tokens) result.options.push(rstd::move(option));
    return Ok(empty {});
}

auto resolve_usage_link(const lito::manifest::PackageManifest& package,
                        const LanguageArgumentLayer&           arguments,
                        lito::artifact::Format                 format)
    -> lito::package::PackageResult<UsageLinkResolution> {
    const auto& usage  = package.usage;
    auto        result = lito::link::Requirements {};
    if (usage.threads) {
        result.posix_threads = true;
        result.thread_sources.push(usage_source(package, "usage.threads"_str));
    }
    if (arguments.is_C()) {
        for (const auto& occurrence : arguments.as_C().layer.occurrences) {
            if (! occurrence.argument.is_Common() ||
                ! occurrence.argument.as_Common().argument.is_Threading())
                continue;
            result.posix_threads = true;
            result.thread_sources.push(occurrence.source.clone());
        }
    } else {
        for (const auto& occurrence : arguments.as_Cpp().layer.occurrences) {
            if (! occurrence.argument.is_Common() ||
                ! occurrence.argument.as_Common().argument.is_Threading())
                continue;
            result.posix_threads = true;
            result.thread_sources.push(occurrence.source.clone());
        }
    }
    for (const auto& library : usage.system_libraries) {
        if (! valid_system_library_name(library.as_str())) {
            return Err(lito::package::PackageError::Message(
                rstd::format("{} contains invalid logical library name '{}'",
                             usage_source(package, "usage.system-libraries"_str).as_str(),
                             library.as_str())));
        }
        result.system_libraries.push(lito::link::SystemLibraryRequirement {
            .name   = library.clone(),
            .source = usage_source(package, "usage.system-libraries"_str),
        });
    }
    for (const auto& framework : usage.frameworks) {
        if (! valid_system_library_name(framework.name.as_str())) {
            return Err(lito::package::PackageError::Message(
                rstd::format("{} contains invalid framework name '{}'",
                             framework.source.as_str(),
                             framework.name.as_str())));
        }
        result.frameworks.push(lito::link::FrameworkRequirement {
            .name   = framework.name.clone(),
            .source = rstd::format("package '{}' manifest '{}' {}",
                                   package.name.as_str(),
                                   package.manifest_path.as_path(),
                                   framework.source.as_str()),
        });
    }
    auto link = UsageLinkResolution { .requirements = rstd::move(result) };
    rstd_try(append_package_link_options(
        link, usage.linker_options, usage_source(package, "usage.linker-options"_str), format));
    return Ok(rstd::move(link));
}

auto resolve_target_link(const lito::manifest::PackageManifest&       package,
                         const lito::manifest::PackageTargetManifest& target,
                         const UsageLinkResolution&                   package_link,
                         lito::artifact::Format                       format)
    -> lito::package::PackageResult<UsageLinkResolution> {
    auto result = UsageLinkResolution {
        .requirements = package_link.requirements.clone(),
        .options      = as<Clone>(package_link.options).clone(),
    };
    auto declared = lito::manifest::package_target_linker_options(target);
    if (declared.is_none() || (**declared).is_empty()) return Ok(rstd::move(result));
    auto source = rstd::format("package '{}' manifest '{}' target '{}' linker-options",
                               package.name.as_str(),
                               package.manifest_path.as_path(),
                               lito::manifest::package_target_name(target));
    rstd_try(append_package_link_options(result, **declared, rstd::move(source), format));
    return Ok(rstd::move(result));
}

auto materialize_external_include_requirements(usize                            package_index,
                                               lito::manifest::PackageManifest& manifest,
                                               const ExternalSourceRootCatalog& catalog)
    -> lito::package::PackageResult<empty> {
    const auto materialize = [&](Vec<PathBuf>&                                       output,
                                 Vec<lito::dependency::IncludeDirectoryRequirement>& requirements)
        -> lito::package::PackageResult<empty> {
        auto retained = Vec<lito::dependency::IncludeDirectoryRequirement>::make();
        for (const auto& requirement : requirements) {
            if (requirement.root != lito::dependency::IncludeDirectoryRoot::ExternalSource) {
                retained.push(requirement.clone());
                continue;
            }
            const ExternalSourceRoot* source = nullptr;
            for (const auto& candidate : catalog.sources) {
                if (candidate.package == package_index && requirement.external_source.is_some() &&
                    candidate.name == requirement.external_source->as_str()) {
                    source = rstd::addressof(candidate);
                    break;
                }
            }
            if (source == nullptr) {
                return Err(lito::package::PackageError::Message(rstd::format(
                    "package '{}' external include source '{}' was not prepared",
                    manifest.name.as_str(),
                    requirement.external_source.is_some() ? requirement.external_source->as_str()
                                                          : "<none>"_str)));
            }
            auto requested = source->root.join(requirement.path.as_path());
            auto canonical = rstd::fs::canonicalize(requested.as_path());
            if (canonical.is_err()) {
                return Err(lito::package::PackageError::Message(rstd::format(
                    "package '{}' cannot resolve external include directory '{}' from source '{}'",
                    manifest.name.as_str(),
                    requirement.path.as_path(),
                    source->name.as_str())));
            }
            if (canonical->as_path().strip_prefix(source->root.as_path()).is_none()) {
                return Err(lito::package::PackageError::Message(
                    rstd::format("package '{}' external include directory '{}' escapes source '{}'",
                                 manifest.name.as_str(),
                                 requirement.path.as_path(),
                                 source->name.as_str())));
            }
            auto metadata = rstd::fs::metadata(canonical->as_path());
            if (metadata.is_err() || ! metadata->is_dir()) {
                return Err(lito::package::PackageError::Message(
                    rstd::format("package '{}' external include directory '{}' is not a directory",
                                 manifest.name.as_str(),
                                 canonical->as_path())));
            }
            auto repeated = false;
            for (const auto& existing : output) {
                if (existing.as_path() == canonical->as_path()) repeated = true;
            }
            if (! repeated) output.push(rstd::move(canonical).unwrap());
        }
        requirements = rstd::move(retained);
        return Ok(empty {});
    };
    rstd_try(materialize(manifest.usage.public_include_directories,
                         manifest.usage.public_include_directory_requirements));
    return materialize(manifest.usage.private_include_directories,
                       manifest.usage.private_include_directory_requirements);
}

auto clone_usage(const lito::dependency::DeclaredUsageRequirements& usage,
                 const LanguageArgumentLayer&                       arguments,
                 const LanguageArgumentLayer&                       interface_arguments,
                 const CppUsageRequirements&                        cpp_requirements,
                 const UsageLinkResolution&                         link) -> UsageRequirements {
    auto include_requirements = usage.private_include_directory_requirements.iter()
                                    .map([](auto requirement) {
                                        return requirement->clone();
                                    })
                                    .collect<Vec<lito::dependency::IncludeDirectoryRequirement>>();
    auto public_definitions   = as<Clone>(usage.public_definitions).clone();
    for (const auto& definition : usage.private_definitions) {
        if (is_cpp_standard_library_mode_macro(definition.as_str())) {
            public_definitions.push(definition.clone());
        }
    }
    return UsageRequirements {
        .public_include_directories  = as<Clone>(usage.public_include_directories).clone(),
        .private_include_directories = as<Clone>(usage.private_include_directories).clone(),
        .public_definitions          = rstd::move(public_definitions),
        .private_definitions         = as<Clone>(usage.private_definitions).clone(),
        .arguments                   = as<Clone>(arguments).clone(),
        .interface_arguments         = as<Clone>(interface_arguments).clone(),
        .cpp_requirements            = cpp_requirements.clone(),
        .link_requirements           = link.requirements.clone(),
        .linker_options              = as<Clone>(link.options).clone(),
        .private_include_directory_requirements = rstd::move(include_requirements),
    };
}

auto clone_dependencies(const Vec<DependencySpec>& dependencies) -> Vec<DependencySpec> {
    auto result = Vec<DependencySpec>::with_capacity(dependencies.len());
    for (const auto& dependency : dependencies) {
        result.push(dependency.clone());
    }
    return result;
}

auto clone_host_tool_dependencies(const Vec<HostToolDependencySpec>& dependencies)
    -> Vec<HostToolDependencySpec> {
    auto result = dependencies.iter()
                      .map([](auto dependency) {
                          return dependency->clone();
                      })
                      .collect<Vec<HostToolDependencySpec>>();
    return result;
}

auto clone_proc_macro_dependencies(const Vec<ProcMacroDependencySpec>& dependencies)
    -> Vec<ProcMacroDependencySpec> {
    auto result = dependencies.iter()
                      .map([](auto dependency) {
                          return dependency->clone();
                      })
                      .collect<Vec<ProcMacroDependencySpec>>();
    return result;
}

auto proc_macro_dependency(const lito::package::ResolvedPmacroDependency& provider)
    -> ProcMacroDependencySpec {
    return { .package = provider.name.clone(), .attributes = provider.attributes.clone() };
}

auto compiler_plugin_dependency(const lito::package::ResolvedPluginDependency& plugin)
    -> CompilerPluginDependencySpec {
    return CompilerPluginDependencySpec {
        .package        = plugin.name.clone(),
        .attribute_only = plugin.attribute_only,
        .attributes     = as<Clone>(plugin.attributes).clone(),
        .outputs        = as<Clone>(plugin.outputs).clone(),
    };
}

auto clone_plugin_dependencies(const Vec<CompilerPluginDependencySpec>& dependencies)
    -> Vec<CompilerPluginDependencySpec> {
    auto result = dependencies.iter()
                      .map([](auto dependency) {
                          return dependency->clone();
                      })
                      .collect<Vec<CompilerPluginDependencySpec>>();
    return result;
}

auto clone_external_dependencies(const Vec<ResolvedExternalDependency>& dependencies)
    -> Vec<ResolvedExternalDependency> {
    auto result = dependencies.iter()
                      .map([](auto dependency) {
                          return dependency->clone();
                      })
                      .collect<Vec<ResolvedExternalDependency>>();
    return result;
}

auto clone_usage_requirements(const UsageRequirements& usage) -> UsageRequirements {
    auto include_requirements = usage.private_include_directory_requirements.iter()
                                    .map([](auto requirement) {
                                        return requirement->clone();
                                    })
                                    .collect<Vec<lito::dependency::IncludeDirectoryRequirement>>();
    return UsageRequirements {
        .public_include_directories  = as<Clone>(usage.public_include_directories).clone(),
        .private_include_directories = as<Clone>(usage.private_include_directories).clone(),
        .public_definitions          = as<Clone>(usage.public_definitions).clone(),
        .private_definitions         = as<Clone>(usage.private_definitions).clone(),
        .arguments                   = as<Clone>(usage.arguments).clone(),
        .interface_arguments         = as<Clone>(usage.interface_arguments).clone(),
        .cpp_requirements            = usage.cpp_requirements.clone(),
        .link_requirements           = usage.link_requirements.clone(),
        .linker_options              = as<Clone>(usage.linker_options).clone(),
        .private_include_directory_requirements = rstd::move(include_requirements),
    };
}

auto clone_profile(const ProfileSpec& profile) -> ProfileSpec {
    return ProfileSpec {
        .name                  = profile.name.clone(),
        .family                = profile.family,
        .safety                = profile.safety,
        .bmi                   = profile.bmi,
        .c                     = profile.c.clone(),
        .cpp                   = as<Clone>(profile.cpp).clone(),
        .c_link_requirements   = profile.c_link_requirements.clone(),
        .cpp_link_requirements = profile.cpp_link_requirements.clone(),
        .strip                 = profile.strip,
        .c_ndebug              = profile.c_ndebug,
        .cpp_ndebug            = profile.cpp_ndebug,
        .link_lto              = profile.link_lto,
        .linker_strip          = profile.linker_strip,
        .c_sources             = profile.c_sources.clone(),
        .cpp_sources           = profile.cpp_sources.clone(),
        .cpp_language_sources  = profile.cpp_language_sources.clone(),
        .strip_source          = as<Clone>(profile.strip_source).clone(),
        .link_lto_source       = as<Clone>(profile.link_lto_source).clone(),
        .linker_strip_source   = as<Clone>(profile.linker_strip_source).clone(),
        .linker_options        = as<Clone>(profile.linker_options).clone(),
    };
}

auto clone_compile_tests(const Vec<ResolvedCompileTestCase>& tests)
    -> Vec<ResolvedCompileTestCase> {
    auto result = Vec<ResolvedCompileTestCase>::with_capacity(tests.len());
    for (const auto& test : tests) {
        result.push(ResolvedCompileTestCase {
            .name                    = test.name.clone(),
            .source                  = test.source.clone(),
            .outcome                 = test.outcome,
            .arguments               = as<Clone>(test.arguments).clone(),
            .diagnostic_contains     = as<Clone>(test.diagnostic_contains).clone(),
            .diagnostic_contains_any = as<Clone>(test.diagnostic_contains_any).clone(),
        });
    }
    return result;
}

auto clone_generated_artifacts(const Vec<GeneratedArtifactContribution>& artifacts)
    -> Vec<GeneratedArtifactContribution> {
    auto result = Vec<GeneratedArtifactContribution>::with_capacity(artifacts.len());
    for (const auto& artifact : artifacts) {
        result.push(GeneratedArtifactContribution {
            .role            = artifact.role,
            .path            = artifact.path.clone(),
            .action_identity = artifact.action_identity.clone(),
        });
    }
    return result;
}

auto clone_attachment(const Option<AttachmentTarget>& attachment) -> Option<AttachmentTarget> {
    if (attachment.is_none()) return None();
    return Some(AttachmentTarget {
        .consumer_target = attachment->consumer_target.clone(),
        .library_target  = attachment->library_target.clone(),
    });
}

auto target_artifact_kind(const lito::manifest::PackageTargetManifest& target) -> ArtifactKind {
    auto kind = lito::manifest::package_target_kind(target);
    switch (kind) {
    case lito::package::PackageTargetKind::Library:
        return lito::manifest::package_library_is_shared(target) ? ArtifactKind::SharedLibrary
                                                                 : ArtifactKind::StaticLibrary;
    case lito::package::PackageTargetKind::Cdylib: return ArtifactKind::SharedLibrary;
    case lito::package::PackageTargetKind::Plugin: return ArtifactKind::CompilerPlugin;
    case lito::package::PackageTargetKind::ProcMacro: return ArtifactKind::ProcMacroProvider;
    case lito::package::PackageTargetKind::Binary: return ArtifactKind::Executable;
    case lito::package::PackageTargetKind::Test: return ArtifactKind::TestExecutable;
    case lito::package::PackageTargetKind::Benchmark: return ArtifactKind::BenchmarkExecutable;
    case lito::package::PackageTargetKind::Example: return ArtifactKind::ExampleExecutable;
    case lito::package::PackageTargetKind::Attachment: return ArtifactKind::AttachmentArchive;
    case lito::package::PackageTargetKind::CompileTest: return ArtifactKind::CompileTest;
    }
    return ArtifactKind::Executable;
}

auto development_target(lito::package::PackageTargetKind kind) noexcept -> bool {
    return kind == lito::package::PackageTargetKind::Test ||
           kind == lito::package::PackageTargetKind::Benchmark ||
           kind == lito::package::PackageTargetKind::Example ||
           kind == lito::package::PackageTargetKind::CompileTest;
}

auto library_targets(const lito::package::ResolvedPackageGraph& graph)
    -> rstd::collections::BTreeMap<String, lito::package::PackageTargetId> {
    auto result = rstd::collections::BTreeMap<String, lito::package::PackageTargetId>::make();
    for (const auto& package : graph.packages) {
        for (const auto& target : package.manifest.targets) {
            if (lito::manifest::package_target_kind(target) !=
                lito::package::PackageTargetKind::Library)
                continue;
            result.insert(package.manifest.name.clone(),
                          lito::package::PackageTargetId {
                              .package = package.manifest.name.clone(),
                              .kind    = lito::package::PackageTargetKind::Library,
                              .name    = String::make(lito::manifest::package_target_name(target)),
                          });
            break;
        }
    }
    return result;
}

auto selected_target(slice<lito::package::PackageTargetId> selected,
                     const lito::package::PackageTargetId& target) -> bool {
    for (const auto& candidate : selected)
        if (candidate == target) return true;
    return false;
}

auto resolve_source_groups(usize                                       package_index,
                           const lito::package::ResolvedPackage&       package,
                           const lito::manifest::TargetSourceManifest& target,
                           const ExternalSourceRootCatalog&            catalog)
    -> lito::package::PackageResult<Vec<ResolvedSourceGroup>> {
    auto result = Vec<ResolvedSourceGroup>::make();
    for (const auto& name : target.source_groups) {
        const lito::manifest::SourceGroupManifest* declaration = nullptr;
        for (const auto& group : package.manifest.source_groups) {
            if (group.name == name.as_str()) {
                declaration = rstd::addressof(group);
                break;
            }
        }
        if (declaration == nullptr) {
            return Err(lito::package::PackageError::Message(
                rstd::format("package '{}' target source group '{}' is not declared",
                             package.manifest.name.as_str(),
                             name.as_str())));
        }
        auto root      = package.manifest.root.clone();
        auto identity  = package.source_identity.clone();
        auto generated = declaration->root == lito::manifest::SourceGroupRoot::Generated;
        auto external  = false;
        if (declaration->external_source.is_some()) {
            const ExternalSourceRoot* source = nullptr;
            for (const auto& candidate : catalog.sources) {
                if (candidate.package == package_index &&
                    candidate.name == declaration->external_source->as_str()) {
                    source = rstd::addressof(candidate);
                    break;
                }
            }
            if (source == nullptr) {
                return Err(lito::package::PackageError::Message(rstd::format(
                    "package '{}' source group '{}' external source '{}' was not prepared",
                    package.manifest.name.as_str(),
                    declaration->name.as_str(),
                    declaration->external_source->as_str())));
            }
            root     = source->root.clone();
            identity = source->identity.clone();
            external = true;
        }
        result.push(ResolvedSourceGroup {
            .name      = declaration->name.clone(),
            .root      = rstd::move(root),
            .identity  = rstd::move(identity),
            .sources   = as<Clone>(declaration->sources).clone(),
            .standard  = as<Clone>(declaration->standard).clone(),
            .generated = generated,
            .external  = external,
        });
    }
    return Ok(rstd::move(result));
}

auto selected_source_languages(const lito::package::ResolvedPackageGraph& graph,
                               const Vec<lito::package::PackageTargetId>& effective_targets)
    -> SourceLanguages {
    auto result = SourceLanguages {};
    for (const auto& package : graph.packages) {
        if (package.manifest.standard.is_none()) continue;
        auto language = lito::manifest::package_standard_language(*package.manifest.standard);
        for (const auto& target : package.manifest.targets) {
            auto selected = effective_targets.iter().any([&](auto id) {
                return id->package == package.manifest.name.as_str() &&
                       id->kind == lito::manifest::package_target_kind(target) &&
                       id->name == lito::manifest::package_target_name(target);
            });
            if (! selected) continue;
            if (language == lito::manifest::PackageLanguage::C)
                result.c = true;
            else
                result.cpp = true;
            const auto& source = lito::manifest::package_target_source(target);
            for (const auto& name : source.source_groups) {
                for (const auto& group : package.manifest.source_groups) {
                    if (group.name != name.as_str() || group.standard.is_none()) continue;
                    if (group.standard->is_C())
                        result.c = true;
                    else
                        result.cpp = true;
                }
            }
        }
    }
    return result;
}

auto resolve_external_usage(Vec<ExternalDependencyUsage>    dependencies,
                            lito::manifest::PackageLanguage language,
                            const CppArgumentParser&        parser)
    -> lito::package::PackageResult<Vec<ResolvedExternalDependency>> {
    auto result = Vec<ResolvedExternalDependency>::with_capacity(dependencies.len());
    for (auto& dependency : dependencies) {
        auto targets = Vec<ResolvedExternalTargetUsage>::with_capacity(dependency.targets.len());
        for (auto& target : dependency.targets) {
            auto arguments      = rstd_try(parse_options(
                parser, target.compile_options, target.compile_source.clone(), language));
            auto file_arguments = Option<LanguageArgumentLayer> {};
            if (dependency.provider == "pkg-config"_str) {
                const auto origin = target.compile_source.as_str();
                auto local = arguments.is_C()
                                 ? LanguageArgumentLayer::C(
                                       split_pkg_config_options(arguments.as_C().layer, origin))
                                 : LanguageArgumentLayer::Cpp(
                                       split_pkg_config_options(arguments.as_Cpp().layer, origin));
                if (local.is_C() ? ! local.as_C().layer.occurrences.is_empty()
                                 : ! local.as_Cpp().layer.occurrences.is_empty())
                    file_arguments = Some(rstd::move(local));
            }
            auto       header_roots       = Vec<ResolvedHeaderRoot>::make();
            const auto append_header_root = [&](const auto& include) {
                auto kind =
                    include.is_system() ? HeaderIncludeKind::System : HeaderIncludeKind::User;
                header_roots.push(ResolvedHeaderRoot {
                    .root       = include.path.clone(),
                    .owner      = HeaderOwner::ExternalTarget(target.identity.clone()),
                    .access     = HeaderAccess::Public(),
                    .kind       = kind,
                    .provenance = rstd::format("external target '{}'", target.name.as_str()),
                });
            };
            if (arguments.is_C()) {
                const auto& layer = arguments.as_C().layer;
                for (const auto& include : layer.include_directories) {
                    header_roots.push(ResolvedHeaderRoot {
                        .root       = include.clone(),
                        .owner      = HeaderOwner::ExternalTarget(target.identity.clone()),
                        .access     = HeaderAccess::Public(),
                        .kind       = HeaderIncludeKind::User,
                        .provenance = rstd::format("external target '{}'", target.name.as_str()),
                    });
                }
                for (const auto& occurrence : layer.occurrences) {
                    if (! occurrence.argument.is_IncludeDirectory()) continue;
                    append_header_root(occurrence.argument.as_IncludeDirectory().directory);
                }
            } else {
                for (const auto& occurrence : arguments.as_Cpp().layer.occurrences) {
                    if (! occurrence.argument.is_IncludeDirectory()) continue;
                    append_header_root(occurrence.argument.as_IncludeDirectory().directory);
                }
            }
            targets.push(ResolvedExternalTargetUsage {
                .name              = rstd::move(target.name),
                .consumption       = target.consumption,
                .compile_arguments = rstd::move(arguments),
                .file_arguments    = rstd::move(file_arguments),
                .header_roots      = rstd::move(header_roots),
                .identity          = rstd::move(target.identity),
            });
        }
        result.push(ResolvedExternalDependency {
            .alias              = rstd::move(dependency.alias),
            .provider           = rstd::move(dependency.provider),
            .version            = rstd::move(dependency.version),
            .targets            = rstd::move(targets),
            .host_tools         = rstd::move(dependency.host_tools),
            .link_arguments     = rstd::move(dependency.link_arguments),
            .link_requirements  = rstd::move(dependency.link_requirements),
            .link_compatibility = rstd::move(dependency.link_compatibility),
            .identity           = rstd::move(dependency.identity),
        });
    }
    return Ok(rstd::move(result));
}

auto adapt_package_graph_metadata(lito::package::ResolvedPackageGraph        graph,
                                  const Vec<String>&                         selected_package_names,
                                  const Vec<lito::package::PackageTargetId>& selected_targets,
                                  const Vec<lito::package::PackageTargetId>& available_targets,
                                  const BuildConfiguration&                  configuration,
                                  ProfileSpec                                profile,
                                  const BuildPlatform&                       platform,
                                  ExternalUsageCatalog                       external_usage,
                                  ExternalSourceRootCatalog                  external_sources,
                                  const CppArgumentParser&                   argument_parser,
                                  slice<lito::package::PackageTargetId>      metadata_targets,
                                  slice<lito::package::PackageTargetId>      host_tool_targets,
                                  slice<RegistryPrefixName>                  registry_prefixes)
    -> lito::package::PackageResult<PackageMetadata> {
    if (! is_supported_cpp_standard(configuration.language_standard.as_str()) ||
        configuration.toolchain.cxx.is_empty() || configuration.toolchain.ld.is_empty() ||
        configuration.toolchain.ar.is_empty()) {
        return Err(lito::package::PackageError::Message(
            "invalid build configuration for package graph"_Str));
    }
    auto libraries = library_targets(graph);

    auto selected = rstd::collections::BTreeMap<String, empty>::make();
    for (const auto& name : selected_package_names) selected.insert(name.clone(), empty {});

    auto external_by_package =
        Vec<Vec<ResolvedExternalDependency>>::with_capacity(graph.packages.len());
    for (usize index {}; index < graph.packages.len(); ++index) {
        external_by_package.emplace_back();
        if (! selected.contains_key(graph.packages[index].manifest.name.as_str())) continue;
        auto unresolved =
            rstd_try(external_usage.take(graph.packages[index].manifest.name.as_str()));
        if (unresolved.is_empty()) continue;
        if (graph.packages[index].manifest.standard.is_none()) {
            return Err(lito::package::PackageError::Message(
                rstd::format("selected package '{}' has external usage but no language contract",
                             graph.packages[index].manifest.name.as_str())));
        }
        external_by_package[index] = rstd_try(resolve_external_usage(
            rstd::move(unresolved),
            lito::manifest::package_standard_language(*graph.packages[index].manifest.standard),
            argument_parser));
    }
    if (! external_usage.all_consumed()) {
        return Err(lito::package::PackageError::Message(
            "external usage catalog contains an unselected package"_Str));
    }

    for (const auto& package : graph.packages) {
        if (! selected.contains_key(package.manifest.name.as_str())) continue;
        for (const auto& dependency : package.active_dependencies()) {
            if (! dependency.is_Cpp()) continue;
            const auto& cpp_dependency = dependency.as_Cpp().value;
            if (! cpp_dependency.consumption.usage.uses_library()) continue;
            if (! libraries.contains_key(cpp_dependency.name.as_str())) {
                return Err(lito::package::PackageError::Message(
                    rstd::format("package '{}' depends on package '{}' which does not expose a "
                                 "library target",
                                 package.manifest.name.as_str(),
                                 cpp_dependency.name.as_str())));
            }
        }
        for (const auto& dependency : package.active_dev_dependencies()) {
            if (! dependency.is_Cpp()) continue;
            const auto& cpp_dependency = dependency.as_Cpp().value;
            if (! cpp_dependency.consumption.usage.uses_library()) continue;
            if (! libraries.contains_key(cpp_dependency.name.as_str())) {
                return Err(lito::package::PackageError::Message(
                    rstd::format("package '{}' has development dependency '{}' which does not "
                                 "expose a library target",
                                 package.manifest.name.as_str(),
                                 cpp_dependency.name.as_str())));
            }
        }
    }

    auto targets     = Vec<ResolvedTarget>::make();
    auto build_tools = Vec<PackageBuildToolRequirement>::make();
    auto format      = lito::artifact::product_format(lito::artifact::ProductKind::Executable,
                                                      platform.effective_target);
    for (usize package_index {}; package_index < graph.packages.len(); ++package_index) {
        auto& package = graph.packages[package_index];
        if (! selected.contains_key(package.manifest.name.as_str())) continue;
        if (! package.inputs(package.host_view).resolved()) {
            auto context =
                make_package_condition_context(package, configuration, profile, platform);
            rstd_try(
                lito::package::resolve_instance_conditions(package, context, package.host_view));
        }
        for (usize index {}; index < package.manifest.build_tools.len(); ++index) {
            auto& requirement = package.manifest.build_tools[index];
            build_tools.push(PackageBuildToolRequirement {
                .package     = package.manifest.name.clone(),
                .root        = package.manifest.root.clone(),
                .requirement = rstd::move(requirement),
                .enabled     = package.build_tool_is_active(index),
            });
        }
        if (package.manifest.standard.is_none()) continue;
        const auto package_language =
            lito::manifest::package_standard_language(*package.manifest.standard);
        auto has_link_action = false;
        auto has_library     = false;
        for (const auto& target : package.manifest.targets) {
            auto kind = lito::manifest::package_target_kind(target);
            if (kind == lito::package::PackageTargetKind::Library) has_library = true;
            if (lito::manifest::package_library_is_shared(target) ||
                kind == lito::package::PackageTargetKind::Cdylib)
                has_link_action = true;
            if (kind == lito::package::PackageTargetKind::Binary ||
                kind == lito::package::PackageTargetKind::Test ||
                kind == lito::package::PackageTargetKind::Benchmark ||
                kind == lito::package::PackageTargetKind::Example) {
                has_link_action = true;
            }
        }
        rstd_try(
            apply_package_configuration(package, configuration, profile, platform, has_library));
        const auto& cpp_requirements = *package.cpp_usage_requirements;
        rstd_try(materialize_external_include_requirements(
            package_index, package.manifest, external_sources));
        rstd_try(validate_usage(package.manifest, has_link_action));
        auto arguments = rstd_try(parse_options(argument_parser,
                                                package.manifest.usage.options,
                                                usage_source(package.manifest, "usage.options"_str),
                                                package_language));
        rstd_try(validate_package_metadata_arguments(package.manifest, arguments));
        if (package.manifest.usage.threads) {
            if (arguments.is_C()) {
                arguments.as_C().layer.occurrences.push(lito::c::CCompilerArgumentOccurrence {
                    .argument = lito::c::CCompilerArgument::Common(
                        lito::compiler::CommonCompilerArgument::Threading(
                            lito::compiler::ThreadingModel::Posix)),
                    .source = usage_source(package.manifest, "usage.threads"_str),
                });
            } else {
                arguments.as_Cpp().layer.occurrences.push(CppCompilerArgumentOccurrence {
                    .argument = CppCompilerArgument::Common(
                        lito::compiler::CommonCompilerArgument::Threading(
                            lito::compiler::ThreadingModel::Posix)),
                    .source = usage_source(package.manifest, "usage.threads"_str),
                });
            }
        }
        auto interface_arguments = promoted_arguments(arguments);
        auto link             = rstd_try(resolve_usage_link(package.manifest, arguments, format));
        auto source_options   = rstd_try(resolve_source_options(
            argument_parser, package.manifest, external_by_package[package_index]));
        auto compile_metadata = package_compile_metadata(package, registry_prefixes);
        auto compile_tests =
            Vec<ResolvedCompileTestCase>::with_capacity(package.manifest.compile_tests.len());
        for (const auto& test : package.manifest.compile_tests) {
            auto arguments = rstd_try(parse_options(argument_parser,
                                                    test.options,
                                                    rstd::format("package '{}'.compile-test '{}'",
                                                                 package.manifest.name.as_str(),
                                                                 test.name.as_str()),
                                                    package_language));
            rstd_try(validate_package_metadata_arguments(package.manifest, arguments));
            if (! arguments.is_Cpp()) {
                return Err(lito::package::PackageError::Message(
                    rstd::format("C package '{}' cannot declare compile tests",
                                 package.manifest.name.as_str())));
            }
            auto cpp_arguments = rstd::move(arguments.as_Cpp().layer);
            compile_tests.push(ResolvedCompileTestCase {
                .name                    = test.name.clone(),
                .source                  = test.source.clone(),
                .outcome                 = test.outcome,
                .arguments               = rstd::move(cpp_arguments),
                .diagnostic_contains     = test.diagnostic_contains.clone(),
                .diagnostic_contains_any = test.diagnostic_contains_any.clone(),
            });
        }
        auto dependencies = Vec<DependencySpec>::with_capacity(package.dependencies.len());
        auto host_tool_dependencies = Vec<HostToolDependencySpec>::make();
        for (const auto& dependency : package.active_dependencies()) {
            if (! dependency.is_Cpp()) continue;
            const auto& cpp_dependency = dependency.as_Cpp().value;
            if (cpp_dependency.consumption.usage.uses_tool()) {
                host_tool_dependencies.push(HostToolDependencySpec {
                    .package = cpp_dependency.name.clone(),
                    .targets = cpp_dependency.host_tools.iter()
                                   .map([](auto target) {
                                       return target->clone();
                                   })
                                   .collect<Vec<lito::package::PackageTargetId>>(),
                });
            }
            if (! cpp_dependency.consumption.usage.uses_library()) continue;
            if (! selected.contains_key(cpp_dependency.name.as_str())) {
                return Err(lito::package::PackageError::Message(rstd::format(
                    "resolved dependency '{}' is missing", cpp_dependency.name.as_str())));
            }
            auto library = libraries.get(cpp_dependency.name.as_str());
            if (library.is_none()) {
                return Err(lito::package::PackageError::Message(
                    rstd::format("resolved dependency '{}' has no library target",
                                 cpp_dependency.name.as_str())));
            }
            dependencies.push(DependencySpec {
                .target      = (**library).clone(),
                .consumption = {
                    .usage = cpp_dependency.consumption.usage.library_usage().unwrap(),
                    .is_public = cpp_dependency.consumption.is_public,
                },
                .links = dependency.activation.links(package.host_view),
            });
        }
        auto proc_macro_dependencies = Vec<ProcMacroDependencySpec>::make();
        auto plugin_dependencies     = Vec<CompilerPluginDependencySpec>::make();
        for (const auto& dependency : package.active_dependencies()) {
            if (dependency.is_Plugin()) {
                plugin_dependencies.push(compiler_plugin_dependency(dependency.as_Plugin().value));
                continue;
            }
            if (! dependency.is_Pmacro()) continue;
            proc_macro_dependencies.push(proc_macro_dependency(dependency.as_Pmacro().value));
        }
        auto development_selected = false;
        for (const auto& selected_target : selected_targets) {
            if (selected_target.package == package.manifest.name.as_str() &&
                development_target(selected_target.kind)) {
                development_selected = true;
                break;
            }
        }
        auto dev_dependencies = Vec<DependencySpec>::with_capacity(package.dev_dependencies.len());
        auto dev_host_tool_dependencies  = Vec<HostToolDependencySpec>::make();
        auto dev_plugin_dependencies     = Vec<CompilerPluginDependencySpec>::make();
        auto dev_proc_macro_dependencies = Vec<ProcMacroDependencySpec>::make();
        if (development_selected) {
            for (const auto& dependency : package.active_dev_dependencies()) {
                if (dependency.is_Plugin()) {
                    dev_plugin_dependencies.push(
                        compiler_plugin_dependency(dependency.as_Plugin().value));
                    continue;
                }
                if (dependency.is_Pmacro()) {
                    dev_proc_macro_dependencies.push(
                        proc_macro_dependency(dependency.as_Pmacro().value));
                    continue;
                }
                if (! dependency.is_Cpp()) continue;
                const auto& cpp_dependency = dependency.as_Cpp().value;
                if (cpp_dependency.consumption.usage.uses_tool()) {
                    dev_host_tool_dependencies.push(HostToolDependencySpec {
                        .package = cpp_dependency.name.clone(),
                        .targets = cpp_dependency.host_tools.iter()
                                       .map([](auto target) {
                                           return target->clone();
                                       })
                                       .collect<Vec<lito::package::PackageTargetId>>(),
                    });
                }
                if (! cpp_dependency.consumption.usage.uses_library()) continue;
                if (! selected.contains_key(cpp_dependency.name.as_str())) {
                    return Err(lito::package::PackageError::Message(
                        rstd::format("resolved development dependency '{}' is missing",
                                     cpp_dependency.name.as_str())));
                }
                auto library = libraries.get(cpp_dependency.name.as_str());
                if (library.is_none()) {
                    return Err(lito::package::PackageError::Message(
                        rstd::format("resolved development dependency '{}' has no library target",
                                     cpp_dependency.name.as_str())));
                }
                dev_dependencies.push(DependencySpec {
                    .target      = (**library).clone(),
                    .consumption = {
                        .usage = cpp_dependency.consumption.usage.library_usage().unwrap(),
                        .is_public = cpp_dependency.consumption.is_public,
                    },
                .links = dependency.activation.links(package.host_view),
                });
            }
        }
        auto own_library = libraries.get(package.manifest.name.as_str());
        for (auto& manifest_target : package.manifest.targets) {
            const auto kind = lito::manifest::package_target_kind(manifest_target);
            auto       id   = lito::package::PackageTargetId {
                .package = package.manifest.name.clone(),
                .kind    = kind,
                .name    = String::make(lito::manifest::package_target_name(manifest_target)),
            };
            if (lito::manifest::package_target_is_conditional(manifest_target) &&
                ! selected_target(available_targets.as_slice(), id)) {
                continue;
            }
            auto& source = lito::manifest::package_target_source(manifest_target);
            auto  source_groups =
                rstd_try(resolve_source_groups(package_index, package, source, external_sources));
            auto attachments = Vec<lito::manifest::TargetAttachmentManifest>::make();
            if (manifest_target.is_Test()) {
                attachments = rstd::move(manifest_target.as_Test().attachments);
            } else if (manifest_target.is_Benchmark()) {
                attachments = rstd::move(manifest_target.as_Benchmark().attachments);
            }
            auto runtime_resources = Vec<lito::manifest::RuntimeResourceManifest>::make();
            if (manifest_target.is_Binary()) {
                runtime_resources = rstd::move(manifest_target.as_Binary().resources);
            } else if (manifest_target.is_Example()) {
                runtime_resources = rstd::move(manifest_target.as_Example().resources);
            }
            auto target_dependencies = clone_dependencies(dependencies);
            auto target_host_tool_dependencies =
                clone_host_tool_dependencies(host_tool_dependencies);
            auto target_proc_macro_dependencies =
                clone_proc_macro_dependencies(proc_macro_dependencies);
            auto target_plugin_dependencies = clone_plugin_dependencies(plugin_dependencies);
            if (development_target(kind)) {
                for (const auto& dependency : dev_dependencies) {
                    target_dependencies.push(dependency.clone());
                }
                for (const auto& dependency : dev_proc_macro_dependencies) {
                    target_proc_macro_dependencies.push(dependency.clone());
                }
                for (const auto& dependency : dev_plugin_dependencies) {
                    target_plugin_dependencies.push(dependency.clone());
                }
                for (const auto& dependency : dev_host_tool_dependencies) {
                    target_host_tool_dependencies.push(dependency.clone());
                }
            }
            if (kind != lito::package::PackageTargetKind::Library && own_library.is_some()) {
                target_dependencies.push(DependencySpec {
                    .target = (**own_library).clone(),
                });
            }
            auto target_link =
                rstd_try(resolve_target_link(package.manifest, manifest_target, link, format));
            auto       target_usage  = clone_usage(package.manifest.usage,
                                                   arguments,
                                                   interface_arguments,
                                                   cpp_requirements,
                                                   target_link);
            const auto artifact_kind = target_artifact_kind(manifest_target);
            // A selected Wasm archive also produces a standalone module linked with -nostdlib.
            const bool wasm_archive = format == lito::artifact::Format::WebAssembly &&
                                      artifact_kind == ArtifactKind::StaticLibrary;
            const bool host_tool    = kind == lito::package::PackageTargetKind::Binary &&
                                      selected_target(host_tool_targets, id);
            targets.push(ResolvedTarget {
                .id                      = rstd::move(id),
                .package_source_identity = package.source_identity.clone(),
                .artifact_kind           = artifact_kind,
                .language                = package_language,
                .artifact_name =
                    String::make(lito::manifest::package_target_artifact_name(manifest_target)),
                .link_stdlib =
                    ! wasm_archive && lito::manifest::package_target_links_stdlib(manifest_target),
                .host_tool = host_tool,
                .llvm_dev = manifest_target.is_Plugin() ||
                            (manifest_target.is_Library() && manifest_target.as_Library().llvm_dev),
                .source   = rstd::move(source),
                .source_groups           = rstd::move(source_groups),
                .root                    = package.manifest.root.clone(),
                .source_root             = package.manifest.source_root.clone(),
                .usage                   = rstd::move(target_usage),
                .source_options          = source_options.clone(),
                .attachments             = rstd::move(attachments),
                .runtime_resources       = rstd::move(runtime_resources),
                .dependencies            = rstd::move(target_dependencies),
                .host_tool_dependencies  = rstd::move(target_host_tool_dependencies),
                .plugin_dependencies     = rstd::move(target_plugin_dependencies),
                .proc_macro_dependencies = rstd::move(target_proc_macro_dependencies),
                .external_dependencies =
                    clone_external_dependencies(external_by_package[package_index]),
                .compile_metadata = compile_metadata.clone(),
            });
        }
        if (! package.manifest.compile_tests.is_empty()) {
            auto sources              = package.manifest.compile_tests.iter()
                                            .map([](auto test) {
                                   return test->source.clone();
                                            })
                                            .collect<Vec<PathBuf>>();
            auto compile_dependencies = clone_dependencies(dependencies);
            auto compile_host_tool_dependencies =
                clone_host_tool_dependencies(host_tool_dependencies);
            auto compile_proc_macro_dependencies =
                clone_proc_macro_dependencies(proc_macro_dependencies);
            auto compile_plugin_dependencies = clone_plugin_dependencies(plugin_dependencies);
            for (const auto& dependency : dev_dependencies) {
                compile_dependencies.push(dependency.clone());
            }
            for (const auto& dependency : dev_proc_macro_dependencies) {
                compile_proc_macro_dependencies.push(dependency.clone());
            }
            for (const auto& dependency : dev_plugin_dependencies) {
                compile_plugin_dependencies.push(dependency.clone());
            }
            for (const auto& dependency : dev_host_tool_dependencies) {
                compile_host_tool_dependencies.push(dependency.clone());
            }
            if (own_library.is_some()) {
                compile_dependencies.push(DependencySpec {
                    .target = (**own_library).clone(),
                });
            }
            targets.push(ResolvedTarget {
                .id =
                    lito::package::PackageTargetId {
                        .package = package.manifest.name.clone(),
                        .kind    = lito::package::PackageTargetKind::CompileTest,
                        .name    = package.manifest.name.clone(),
                    },
                .package_source_identity = package.source_identity.clone(),
                .artifact_kind           = ArtifactKind::CompileTest,
                .language                = package_language,
                .artifact_name           = package.manifest.name.clone(),
                .source =
                    lito::manifest::TargetSourceManifest {
                        .discovery        = lito::manifest::SourceDiscoveryMode::Explicit,
                        .declared_sources = rstd::move(sources),
                    },
                .root        = package.manifest.root.clone(),
                .source_root = package.manifest.source_root.clone(),
                .usage       = clone_usage(
                    package.manifest.usage, arguments, interface_arguments, cpp_requirements, link),
                .source_options          = source_options.clone(),
                .compile_tests           = rstd::move(compile_tests),
                .dependencies            = rstd::move(compile_dependencies),
                .host_tool_dependencies  = rstd::move(compile_host_tool_dependencies),
                .plugin_dependencies     = rstd::move(compile_plugin_dependencies),
                .proc_macro_dependencies = rstd::move(compile_proc_macro_dependencies),
                .external_dependencies =
                    clone_external_dependencies(external_by_package[package_index]),
                .compile_metadata = compile_metadata.clone(),
            });
        }
    }

    const auto real_target_count = targets.len();
    auto       attachments       = Vec<ResolvedTarget>::make();
    for (usize consumer_index {}; consumer_index < real_target_count; ++consumer_index) {
        const auto& consumer = targets[consumer_index];
        if ((consumer.artifact_kind != ArtifactKind::TestExecutable &&
             consumer.artifact_kind != ArtifactKind::BenchmarkExecutable) ||
            ! selected_target(selected_targets.as_slice(), consumer.id)) {
            continue;
        }
        for (const auto& declaration : consumer.attachments) {
            auto direct = false;
            for (const auto& dependency : consumer.dependencies) {
                if (dependency.target.package == declaration.package.as_str()) {
                    direct = true;
                    break;
                }
            }
            if (! direct) {
                return Err(lito::package::PackageError::Message(rstd::format(
                    "target '{}::{}' can only attach a direct dependency, but '{}' is not one",
                    consumer.id.package.as_str(),
                    consumer.id.name.as_str(),
                    declaration.package.as_str())));
            }
            auto library_id = libraries.get(declaration.package.as_str());
            if (library_id.is_none()) {
                return Err(lito::package::PackageError::Message(rstd::format(
                    "target attachment dependency '{}' is missing", declaration.package.as_str())));
            }
            const ResolvedTarget* library = nullptr;
            for (const auto& candidate : targets) {
                if (candidate.id == **library_id) {
                    library = rstd::addressof(candidate);
                    break;
                }
            }
            if (library == nullptr || library->artifact_kind != ArtifactKind::StaticLibrary) {
                return Err(lito::package::PackageError::Message(
                    rstd::format("target '{}::{}' cannot attach non-library package '{}'",
                                 consumer.id.package.as_str(),
                                 consumer.id.name.as_str(),
                                 declaration.package.as_str())));
            }
            auto sources = Vec<PathBuf>::make();
            for (const auto& source : declaration.sources) {
                if (contains_source(sources, source.as_path())) {
                    return Err(lito::package::PackageError::Message(
                        rstd::format("target attachment '{}' repeats source '{}'",
                                     declaration.package.as_str(),
                                     source.as_path())));
                }
                if (contains_source(consumer.source.declared_sources, source.as_path())) {
                    return Err(lito::package::PackageError::Message(
                        rstd::format("target source '{}' cannot also attach to package '{}'",
                                     source.as_path(),
                                     declaration.package.as_str())));
                }
                sources.push(source.clone());
            }
            if (sources.is_empty()) continue;
            auto synthetic_name =
                rstd::format("{}@{}-attach@{}@{}",
                             consumer.id.name.as_str(),
                             lito::package::package_target_kind_name(consumer.id.kind),
                             library->id.package.as_str(),
                             library->id.name.as_str());
            attachments.push(ResolvedTarget {
                .id =
                    lito::package::PackageTargetId {
                        .package = consumer.id.package.clone(),
                        .kind    = lito::package::PackageTargetKind::Attachment,
                        .name    = rstd::move(synthetic_name),
                    },
                .package_source_identity = consumer.package_source_identity.clone(),
                .artifact_kind           = ArtifactKind::AttachmentArchive,
                .language                = library->language,
                .artifact_name           = library->artifact_name.clone(),
                .source =
                    lito::manifest::TargetSourceManifest {
                        .module           = library->source.module.clone(),
                        .discovery        = lito::manifest::SourceDiscoveryMode::Explicit,
                        .declared_sources = rstd::move(sources),
                    },
                .root             = consumer.root.clone(),
                .source_root      = consumer.source_root.clone(),
                .source_options   = consumer.source_options.clone(),
                .attachment       = Some(AttachmentTarget {
                    .consumer_target = consumer.id.clone(),
                    .library_target  = library->id.clone(),
                }),
                .compile_metadata = library->compile_metadata.clone(),
            });
        }
    }
    for (auto& attachment : attachments) targets.push(rstd::move(attachment));

    auto default_targets =
        Vec<lito::package::PackageTargetId>::with_capacity(selected_targets.len());
    for (const auto& target : selected_targets) {
        if (! selected.contains_key(target.package.as_str())) {
            return Err(lito::package::PackageError::Message(
                rstd::format("selected root package '{}' is missing", target.package.as_str())));
        }
        default_targets.push(target.clone());
    }
    auto selectable_targets =
        Vec<lito::package::PackageTargetId>::with_capacity(available_targets.len());
    for (const auto& target : available_targets) {
        if (! selected.contains_key(target.package.as_str())) {
            return Err(lito::package::PackageError::Message(
                rstd::format("available target package '{}' is missing", target.package.as_str())));
        }
        selectable_targets.push(target.clone());
    }
    auto resolved_script_packages = Vec<lito::package::ResolvedScriptPackageView>::make();
    for (const auto& provider : graph.packages) {
        if (! selected.contains_key(provider.manifest.name.as_str())) continue;
        auto script = lito::package::resolved_script_package_view(provider);
        if (script.is_some()) {
            resolved_script_packages.push(rstd::move(script).unwrap());
        }
    }
    const auto clone_script_packages = [&]() {
        auto result = Vec<lito::package::ResolvedScriptPackageView>::with_capacity(
            resolved_script_packages.len());
        for (const auto& package : resolved_script_packages) {
            result.push(lito::package::ResolvedScriptPackageView {
                .name            = package.name.clone(),
                .require_name    = package.require_name.clone(),
                .source_identity = package.source_identity.clone(),
                .supports        = package.supports.clone(),
                .root            = package.root.clone(),
                .embedded_source = package.embedded_source.is_some()
                                       ? Some(package.embedded_source->clone())
                                       : Option<lito::source::SourceTree> {},
                .dependencies    = package.dependencies.clone(),
            });
        }
        return result;
    };

    auto build_scripts = Vec<BuildScriptOwner>::make();
    if (graph.root_is_workspace) {
        build_scripts.push(BuildScriptOwner {
            .kind            = BuildScriptOwnerKind::Workspace,
            .package         = None(),
            .source_identity = "workspace"_Str,
            .root            = graph.root_directory.clone(),
            .script          = graph.root_directory.join(PathBuf::from("build.lua"_str).as_path()),
            .script_packages = clone_script_packages(),
        });
    }
    for (auto& package : graph.packages) {
        if (! selected.contains_key(package.manifest.name.as_str())) continue;
        build_scripts.push(BuildScriptOwner {
            .kind            = BuildScriptOwnerKind::Package,
            .package         = Some(package.manifest.name.clone()),
            .source_identity = package.source_identity.clone(),
            .root            = package.manifest.root.clone(),
            .script = package.manifest.build_script.is_some()
                          ? package.manifest.build_script->clone()
                          : package.manifest.root.join(PathBuf::from("build.lua"_str).as_path()),
            .script_dependencies = lito::package::resolved_script_dependency_names(package),
            .script_packages     = clone_script_packages(),
        });
    }
    auto selected_packages      = Vec<SelectedPackageMetadata>::make();
    auto selected_root_packages = rstd::collections::BTreeMap<String, empty>::make();
    for (const auto& target : selected_targets) {
        selected_root_packages.insert(target.package.clone(), empty {});
    }
    for (const auto& target : metadata_targets)
        selected_root_packages.insert(target.package.clone(), empty {});
    for (const auto& package : graph.packages) {
        if (selected.contains_key(package.manifest.name.as_str()) &&
            package.manifest.targets.is_empty() && package.manifest.build_script.is_some())
            selected_root_packages.insert(package.manifest.name.clone(), empty {});
    }
    for (const auto& package : graph.packages) {
        if (! selected_root_packages.contains_key(package.manifest.name.as_str())) continue;
        auto version = Option<String> {};
        if (package.manifest.version.value.is_some()) {
            version = Some(package.manifest.version.value->clone());
        }
        selected_packages.push(SelectedPackageMetadata {
            .name            = package.manifest.name.clone(),
            .version         = rstd::move(version),
            .source_identity = package.source_identity.clone(),
            .root            = package.manifest.root.clone(),
        });
    }
    auto profiles        = Vec<ProfileSpec>::make();
    auto default_profile = profile.name.clone();
    profiles.push(rstd::move(profile));
    return Ok(PackageMetadata {
        .name              = rstd::move(graph.name),
        .root              = rstd::move(graph.root_directory),
        .manifest_path     = rstd::move(graph.manifest_path),
        .build_scripts     = rstd::move(build_scripts),
        .default_profile   = rstd::move(default_profile),
        .default_targets   = rstd::move(default_targets),
        .available_targets = rstd::move(selectable_targets),
        .selected_packages = rstd::move(selected_packages),
        .external_sources  = rstd::move(external_sources.sources),
        .build_tools       = rstd::move(build_tools),
        .toolchain =
            lito::config::ToolchainSpec {
                .cc  = configuration.toolchain.cc.clone(),
                .cxx = configuration.toolchain.cxx.clone(),
                .ld  = configuration.toolchain.ld.clone(),
                .ar  = configuration.toolchain.ar.clone(),
                .sdk = as<Clone>(configuration.toolchain.sdk).clone(),
            },
        .profiles = rstd::move(profiles),
        .targets  = rstd::move(targets),
    });
}

auto append_package_sources(PackageSpec& package, Vec<ResolvedTargetSources> source_sets)
    -> lito::package::PackageResult<empty> {
    for (usize index {}; index < source_sets.len(); ++index) {
        for (usize prior {}; prior < index; ++prior) {
            if (source_sets[prior].target == source_sets[index].target) {
                return Err(lito::package::PackageError::Message(rstd::format(
                    "source discovery repeated target '{}::{}::{}'",
                    source_sets[index].target.package.as_str(),
                    lito::package::package_target_kind_name(source_sets[index].target.kind),
                    source_sets[index].target.name.as_str())));
            }
        }
    }
    for (auto& source_set : source_sets) {
        auto target_position = Option<TargetId> {};
        for (auto target = TargetId {}; target < package.targets.len(); ++target) {
            if (package.targets[target].id == source_set.target) {
                target_position = Some(target);
                break;
            }
        }
        if (target_position.is_none()) {
            return Err(lito::package::PackageError::Message(
                rstd::format("source discovery returned unknown target '{}::{}::{}'",
                             source_set.target.package.as_str(),
                             lito::package::package_target_kind_name(source_set.target.kind),
                             source_set.target.name.as_str())));
        }
        auto& target = package.targets[*target_position];
        for (auto& source : source_set.sources.sources) {
            for (const auto& existing : target.sources) {
                if (existing.path.as_path() == source.canonical_path.as_path()) {
                    return Err(lito::package::PackageError::Message(rstd::format(
                        "source discovery repeated source '{}' for target '{}::{}::{}'",
                        source.canonical_path.as_path(),
                        target.id.package.as_str(),
                        lito::package::package_target_kind_name(target.id.kind),
                        target.id.name.as_str())));
                }
            }
            target.sources.push(TargetSource {
                .relative_path   = rstd::move(source.relative_path),
                .path            = rstd::move(source.canonical_path),
                .source_root     = rstd::move(source.source_root),
                .origin_identity = rstd::move(source.origin_identity),
                .external        = source.external,
                .generated       = source.generated,
                .standard        = rstd::move(source.standard),
                .cpp_dialect     = source.cpp_dialect,
                .expected_module = rstd::move(source.expected_module),
                .scan_artifact   = rstd::move(source.scan_artifact),
            });
        }
    }
    return Ok(empty {});
}

auto snapshot_package(const PackageMetadata&          metadata,
                      Vec<ResolvedTargetSources>      source_sets,
                      const lito::system::TargetInfo& target_info)
    -> lito::package::PackageResult<PackageSpec> {
    auto targets = Vec<TargetSpec>::with_capacity(metadata.targets.len());
    for (const auto& target : metadata.targets) {
        auto artifact_name = output_name(
            target.artifact_kind, target.artifact_name.as_str(), target_info, target.attachment);
        auto archive_stem = target.artifact_name.clone();
        targets.push(TargetSpec {
            .id                      = target.id.clone(),
            .package_source_identity = target.package_source_identity.clone(),
            .artifact_kind           = target.artifact_kind,
            .language                = target.language,
            .artifact_name           = rstd::move(artifact_name),
            .link_stdlib             = target.link_stdlib,
            .host_tool               = target.host_tool,
            .archive_stem            = rstd::move(archive_stem),
            .module_affiliation      = as<Clone>(target.source.module).clone(),
            .root                    = target.root.clone(),
            .source_root             = target.source_root.clone(),
            .sources                 = Vec<TargetSource>::make(),
            .dependencies            = clone_dependencies(target.dependencies),
            .host_tool_dependencies  = clone_host_tool_dependencies(target.host_tool_dependencies),
            .plugin_dependencies     = clone_plugin_dependencies(target.plugin_dependencies),
            .proc_macro_dependencies =
                clone_proc_macro_dependencies(target.proc_macro_dependencies),
            .external_dependencies = clone_external_dependencies(target.external_dependencies),
            .generated_artifacts   = clone_generated_artifacts(target.generated_artifacts),
            .usage                 = clone_usage_requirements(target.usage),
            .source_options        = target.source_options.clone(),
            .compile_tests         = clone_compile_tests(target.compile_tests),
            .attachment            = clone_attachment(target.attachment),
            .compile_metadata      = target.compile_metadata.clone(),
        });
    }
    auto profiles        = metadata.profiles.iter()
                               .map([](auto profile) {
                            return clone_profile((*profile));
                               })
                               .collect<Vec<ProfileSpec>>();
    auto default_targets = metadata.default_targets.iter()
                               .map([](auto target) {
                                   return target->clone();
                               })
                               .collect<Vec<lito::package::PackageTargetId>>();
    auto result          = PackageSpec {
        .name            = metadata.name.clone(),
        .root            = metadata.root.clone(),
        .manifest_path   = metadata.manifest_path.clone(),
        .default_profile = metadata.default_profile.clone(),
        .default_targets = rstd::move(default_targets),
        .toolchain       = metadata.toolchain.clone(),
        .profiles        = rstd::move(profiles),
        .targets         = rstd::move(targets),
    };
    auto appended = append_package_sources(result, rstd::move(source_sets));
    if (appended.is_err()) return Err(rstd::move(appended).unwrap_err());
    return Ok(rstd::move(result));
}

auto finalize_package(PackageMetadata                 metadata,
                      Vec<ResolvedTargetSources>      source_sets,
                      const lito::system::TargetInfo& target_info)
    -> lito::package::PackageResult<PackageSpec> {
    return snapshot_package(metadata, rstd::move(source_sets), target_info);
}

auto ExternalUsageCatalog::take(ref<str> package)
    -> lito::package::PackageResult<Vec<ExternalDependencyUsage>> {
    for (auto& entry : packages) {
        if (entry.package.as_str() != package) continue;
        if (entry.consumed) {
            return Err(lito::package::PackageError::Message(rstd::format(
                "external usage for package '{}' was consumed more than once", package)));
        }
        entry.consumed = true;
        return Ok(rstd::move(entry.dependencies));
    }
    return Err(lito::package::PackageError::Message(
        rstd::format("external usage catalog has no package '{}'", package)));
}

auto ExternalUsageCatalog::all_consumed() const noexcept -> bool {
    return packages.iter().all([&](auto entry) {
        return entry->consumed;
    });
}

} // namespace lito::cpp
