module;
#include <rstd/enum.hpp>
#include <rstd/macro.hpp>

export module lito.cpp:compiler.parser;

import rstd;
import :compiler.common;
import :compiler.argument;
import :compiler.binding;
import :compiler.option;
import :c.compiler;

using namespace rstd::prelude;
using namespace rstd::literals;

export namespace lito::cpp
{

class CppArgumentParser {
public:
    auto parse(const Vec<String>& arguments, ref<str> source) const
        -> CppOptionResult<CppArgumentLayer>;

    auto parse_c(const Vec<String>& arguments, ref<str> source) const
        -> CompilerOptionResult<lito::c::CArgumentLayer>;

private:
    friend class CppArgumentSchema;

    CppArgumentParser(CompilerArgumentParser parser, Vec<CppCompilerArgumentBinding> bindings)
        : parser_(rstd::move(parser)), bindings_(rstd::move(bindings)) {}

    auto parse_driver_arguments(const Vec<String>& arguments, ref<str> source) const
        -> CompilerOptionResult<Vec<CompilerArgumentMatch>>;

    template<typename Layer, typename Occurrence, typename Bind>
    auto parse_layer(const Vec<String>& arguments, ref<str> source, Bind bind) const
        -> CompilerOptionResult<Layer>;

    CompilerArgumentParser          parser_;
    Vec<CppCompilerArgumentBinding> bindings_;
};

class CppArgumentSchema {
public:
    static auto make() -> CppArgumentSchema;

    auto add(CppCompilerArgumentKind    kind,
             CompilerArgumentDefinition definition,
             ref<str>                   family = {}) -> void;

    auto add_binding(CompilerArgumentDefinition definition, CppCompilerArgumentBinding binding)
        -> void;

    auto add_typed(CppCompilerArgument argument, CompilerArgumentDefinition definition) -> void;

    auto add_ignored(CompilerArgumentDefinition definition) -> void;

    auto build() && -> CppOptionResult<CppArgumentParser>;

private:
    CompilerArgumentSchema          schema_;
    Vec<CppCompilerArgumentBinding> bindings_;
};

auto CppArgumentSchema::make() -> CppArgumentSchema {
    auto result      = CppArgumentSchema {};
    result.schema_   = CompilerArgumentSchema::make();
    result.bindings_ = Vec<CppCompilerArgumentBinding>::make();
    return result;
}

auto CppArgumentSchema::add(CppCompilerArgumentKind    kind,
                            CompilerArgumentDefinition definition,
                            ref<str>                   family) -> void {
    add_binding(rstd::move(definition),
                CppCompilerArgumentBinding {
                    .kind   = kind,
                    .family = String::make(family),
                });
}

auto CppArgumentSchema::add_binding(CompilerArgumentDefinition definition,
                                    CppCompilerArgumentBinding binding) -> void {
    schema_.add(rstd::move(definition));
    bindings_.push(rstd::move(binding));
}

auto CppArgumentSchema::add_typed(CppCompilerArgument        argument,
                                  CompilerArgumentDefinition definition) -> void {
    add_binding(rstd::move(definition),
                CppCompilerArgumentBinding {
                    .typed = Some(rstd::move(argument)),
                });
}

auto CppArgumentSchema::add_ignored(CompilerArgumentDefinition definition) -> void {
    add_binding(rstd::move(definition),
                CppCompilerArgumentBinding {
                    .handling = CompilerArgumentHandling::Ignore,
                });
}

auto CppArgumentSchema::build() && -> CppOptionResult<CppArgumentParser> {
    auto parser = rstd_try(rstd::move(schema_).build());
    return Ok(CppArgumentParser(rstd::move(parser), rstd::move(bindings_)));
}

auto CppArgumentParser::parse_driver_arguments(const Vec<String>& arguments, ref<str> source) const
    -> CompilerOptionResult<Vec<CompilerArgumentMatch>> {
    auto parsed = parser_.parse(arguments);
    if (parsed.is_err()) {
        return Err(CompilerOptionError::Argument(rstd::move(parsed).unwrap_err(), source.into()));
    }
    struct ForwardedValue {
        CompilerArgumentSourceRange range;
        usize                       component;
    };
    auto forwarded     = Vec<String>::make();
    auto origins       = Vec<ForwardedValue>::make();
    auto matches       = Vec<CompilerArgumentMatch>::with_capacity(parsed->len());
    auto warned_linker = false;
    for (auto& matched : *parsed) {
        if (matched.definition.is_some()) {
            const auto& binding = bindings_[*matched.definition];
            switch (binding.handling) {
            case CompilerArgumentHandling::Bind: break;
            case CompilerArgumentHandling::Ignore:
                rstd::io::eprintln(
                    "lito: warning: {} arguments {}..{}: ignoring compiler option '{}' "
                    "managed by Lito",
                    source,
                    matched.range.begin,
                    matched.range.end,
                    matched.spelling.as_str());
                continue;
            case CompilerArgumentHandling::Reject:
                return Err(CompilerOptionError::Message(
                    rstd::format("{} arguments {}..{}: compiler option '{}': {}",
                                 source,
                                 matched.range.begin,
                                 matched.range.end,
                                 matched.raw_tokens[usize {}].as_str(),
                                 binding.reason)));
            case CompilerArgumentHandling::ForwardLinker:
                if (! warned_linker) {
                    rstd::io::eprintln(
                        "lito: warning: {} arguments {}..{}: '{}' stays in the compile command; "
                        "use LDFLAGS or build.linker-options for linking",
                        source,
                        matched.range.begin,
                        matched.range.end,
                        matched.raw_tokens[usize {}].as_str());
                    warned_linker = true;
                }
                break;
            case CompilerArgumentHandling::ForwardPreprocessor: {
                if (matched.values.is_empty())
                    matched.values.push(rstd::move(matched.value).unwrap());
                auto component = usize {};
                for (auto& value : matched.values) {
                    origins.push(ForwardedValue { matched.range, component++ });
                    forwarded.push(rstd::move(value));
                }
                continue;
            }
            }
        }
        matches.push(rstd::move(matched));
    }
    if (forwarded.is_empty()) return Ok(rstd::move(matches));

    // Clang passes the collected -Wp, and -Xpreprocessor values as one trailing sequence.
    auto nested = parser_.parse(forwarded);
    if (nested.is_err()) {
        auto        error  = rstd::move(nested).unwrap_err();
        auto        index  = error.is_MissingValue()   ? error.as_MissingValue().index
                             : error.is_EmptyValue()   ? error.as_EmptyValue().index
                             : error.is_InvalidValue() ? error.as_InvalidValue().index
                                                       : usize {};
        const auto& origin = origins[index];
        return Err(
            CompilerOptionError::Argument(rstd::move(error),
                                          rstd::format("{} arguments {}..{} forwarded item {}",
                                                       source,
                                                       origin.range.begin,
                                                       origin.range.end,
                                                       origin.component)));
    }
    for (auto& item : *nested) {
        const auto& first = origins[item.range.begin];
        auto        end   = origins[item.range.end - usize(1)].range.end;
        const auto* binding =
            item.definition.is_some() ? rstd::addressof(bindings_[*item.definition]) : nullptr;
        if (binding == nullptr || (binding->kind != CppCompilerArgumentKind::MacroDefine &&
                                   binding->kind != CppCompilerArgumentKind::MacroUndefine)) {
            return Err(CompilerOptionError::Message(
                rstd::format("{} arguments {}..{}: forwarded preprocessor item {} '{}' is "
                             "unsupported by the native scanner; expected -D or -U",
                             source,
                             first.range.begin,
                             end,
                             first.component,
                             item.raw_tokens[usize {}].as_str())));
        }
        item.raw_tokens.clear();
        auto next = first.range.begin;
        for (auto i = item.range.begin; i < item.range.end; ++i) {
            auto range = origins[i].range;
            if (range.begin < next) continue;
            for (auto j = range.begin; j < range.end; ++j)
                item.raw_tokens.push(arguments[j].clone());
            next = range.end;
        }
        item.range     = { first.range.begin, end };
        item.forwarded = true;
        matches.push(rstd::move(item));
    }
    return Ok(rstd::move(matches));
}

template<typename Layer, typename Occurrence, typename Bind>
auto CppArgumentParser::parse_layer(const Vec<String>& arguments, ref<str> source, Bind bind) const
    -> CompilerOptionResult<Layer> {
    auto parsed = rstd_try(parse_driver_arguments(arguments, source));
    auto result = Layer {};
    for (auto& matched : parsed) {
        const auto* binding = matched.definition.is_some()
                                  ? rstd::addressof(bindings_[*matched.definition])
                                  : nullptr;
        if (binding != nullptr && binding->debug_level.is_some()) {
            using Argument = decltype(Occurrence::argument);
            result.occurrences.push(Occurrence {
                .argument = Argument::CodegenSetting(
                    compiler::CodegenCompilerSetting::DebugInfo(*binding->debug_level)),
                .raw_tokens = as<Clone>(matched.raw_tokens).clone(),
                .range      = matched.range,
                .source     = String::make(source),
            });
        }
        auto argument = rstd_try(bind(matched, binding, source));
        result.occurrences.push(Occurrence {
            .argument   = rstd::move(argument),
            .raw_tokens = rstd::move(matched.raw_tokens),
            .range      = matched.range,
            .source     = String::make(source),
        });
    }
    return Ok(rstd::move(result));
}

auto CppArgumentParser::parse(const Vec<String>& arguments, ref<str> source) const
    -> CppOptionResult<CppArgumentLayer> {
    return parse_layer<CppArgumentLayer, CppCompilerArgumentOccurrence>(
        arguments, source, make_cpp_compiler_argument);
}

auto CppArgumentParser::parse_c(const Vec<String>& arguments, ref<str> source) const
    -> CompilerOptionResult<lito::c::CArgumentLayer> {
    return parse_layer<lito::c::CArgumentLayer, lito::c::CCompilerArgumentOccurrence>(
        arguments, source, make_c_compiler_argument);
}

struct ExplicitTargetOption {
    ref<str> value;
    ref<str> source;
};

struct ExplicitTargetOptions {
    Option<ExplicitTargetOption> target;
    Option<ExplicitTargetOption> sysroot;
};

template<typename Layer>
auto explicit_target_options(const Layer& arguments) -> ExplicitTargetOptions {
    auto result = ExplicitTargetOptions {};
    for (const auto& occurrence : arguments.occurrences) {
        if (! occurrence.argument.is_Common()) continue;
        const auto& common = occurrence.argument.as_Common().argument;
        if (common.is_Target()) {
            result.target = Some(ExplicitTargetOption {
                .value  = common.as_Target().value.as_str(),
                .source = occurrence.source.as_str(),
            });
        } else if (common.is_Sysroot()) {
            result.sysroot = Some(ExplicitTargetOption {
                .value  = common.as_Sysroot().value.as_str(),
                .source = occurrence.source.as_str(),
            });
        }
    }
    return result;
}

auto explicit_cpp_target_options(const CppArgumentLayer& arguments) -> ExplicitTargetOptions {
    return explicit_target_options(arguments);
}

auto explicit_cpp_target(const CppArgumentLayer& arguments) -> Option<ref<str>> {
    auto options = explicit_cpp_target_options(arguments);
    return options.target.is_some() ? Some(options.target->value) : Option<ref<str>> {};
}

auto explicit_c_target_options(const lito::c::CArgumentLayer& arguments) -> ExplicitTargetOptions {
    return explicit_target_options(arguments);
}

auto explicit_c_target(const lito::c::CArgumentLayer& arguments) -> Option<ExplicitTargetOption> {
    return explicit_c_target_options(arguments).target;
}

} // namespace lito::cpp
