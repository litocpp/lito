export module lito.core:dependency.usage;

import rstd;

using namespace rstd::prelude;
using PathBuf = rstd::path::PathBuf;

export namespace lito::dependency
{

enum class IncludeDirectoryRoot
{
    Package,
    Generated,
    ExternalSource,
};

struct IncludeDirectoryRequirement {
    IncludeDirectoryRoot root { IncludeDirectoryRoot::Package };
    PathBuf              path;
    Option<String>       external_source;

    auto clone() const -> IncludeDirectoryRequirement {
        auto result = IncludeDirectoryRequirement { .root = root, .path = path.clone() };
        if (external_source.is_some()) result.external_source = Some(external_source->clone());
        return result;
    }
};

struct DeclaredFrameworkRequirement {
    String name;
    String source;

    auto clone() const -> DeclaredFrameworkRequirement {
        return DeclaredFrameworkRequirement { .name = name.clone(), .source = source.clone() };
    }
};

struct DeclaredUsageRequirements {
    Vec<PathBuf>                      public_include_directories;
    Vec<PathBuf>                      private_include_directories;
    Vec<String>                       public_definitions;
    Vec<String>                       private_definitions;
    Vec<String>                       options;
    Vec<String>                       linker_options;
    Option<bool>                      exceptions;
    Option<bool>                      rtti;
    bool                              threads { false };
    Vec<String>                       system_libraries;
    Vec<DeclaredFrameworkRequirement> frameworks;
    Vec<IncludeDirectoryRequirement>  private_include_directory_requirements;
    Vec<IncludeDirectoryRequirement>  public_include_directory_requirements;
};

struct CppLanguageRequirements {
    Option<String> exceptions;
    Option<String> rtti;

    auto clone() const -> CppLanguageRequirements {
        return { .exceptions = exceptions.clone(), .rtti = rtti.clone() };
    }
};

struct ExceptionSystemLibrary : DefaultInClass<ExceptionSystemLibrary, Clone> {
    String name;
    String source;
    bool   exceptions {};

    auto clone() const -> ExceptionSystemLibrary {
        return { .name = name.clone(), .source = source.clone(), .exceptions = exceptions };
    }
};

struct CppUsageRequirements {
    CppLanguageRequirements     ordinary;
    CppLanguageRequirements     compiler_extension;
    Vec<ExceptionSystemLibrary> exception_system_libraries;

    auto clone() const -> CppUsageRequirements {
        return {
            .ordinary                   = ordinary.clone(),
            .compiler_extension         = compiler_extension.clone(),
            .exception_system_libraries = as<Clone>(exception_system_libraries).clone(),
        };
    }
};

} // namespace lito::dependency
