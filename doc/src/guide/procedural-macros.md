# Procedural macros

The built-in `pmacro` plugin lets C++ code generate declarations and statements while Clang
parses a source file. You can start with string interpolation, use macros from another package,
or write your own provider.

Lito builds the plugin and providers for the **build host**, even when your application targets
another platform. The host needs a Clang SDK matching the compiler and a C++23 standard library
with [module support](modules-and-source-discovery.md#standard-library-modules). The generated
C++ is compiled for the application's target. Only use providers you trust to run during a build.

## Interpolate a string

In the [first project](../quick-start/first-project.md), add the built-in plugin to `lito.toml`.
If the package already depends on a procedural macro provider, Lito includes the plugin
automatically.

```toml
[dependencies]
pmacro = { builtin = "pmacro" }
```

Replace `main` in `src/main.cppm`. Keep both `import hello;` and `import std;`.

```cpp
auto main() -> int {
    auto message = std::format([[pmacro::f("The answer is ${answer()}.")]]);
    std::cout << message << '\n';
    return 0;
}
```

Build and run from the project root.

```sh
lito build
./build/debug/bin/hello/hello
```

The plugin expands the formatting call to the equivalent of
`std::format("The answer is {}.", (answer()))`. The expression runs in the caller's scope
when the program executes, and the program prints `The answer is 42.` Ordinary C++ argument
evaluation rules apply.

Write `[[pmacro::f(...)]]` directly in the source as a complete argument to a formatter such as
`std::format` or `rstd::format`. Use one ordinary or raw narrow string literal. Plain braces are
escaped for the formatter, and `$${` produces a literal `${`.

## Choose a macro form

The provider's first parameter determines how a macro is called and where its output goes.

| Invocation | Provider input | Expansion |
| --- | --- | --- |
| `[[pmacro::attr("scope::name")]]` | `pmacro::AttributeInput` | Transforms the annotated item. The callback receives the item and any attribute arguments. |
| `[[pmacro::derive("scope::name")]]` | `pmacro::DeriveInput` | Keeps a completed record, union, or enum and appends declarations after it. |
| `[[pmacro::invoke("scope::name", ...)]];` | `pmacro::FunctionInput` | Expands a standalone invocation into declarations or block statements. |

Use the **package name** for the manifest dependency and the **public scope** for the call.
By default the scope is the package name. A provider can change it with
`[[pmacro::define("scope")]]`. For example, `rstd-macro` registers `rstd::Enum` under `rstd`.
The consumer declares a dependency on `rstd-macro`. A provider can register the same public
name for several macro forms. For example, `rstd::Enum` accepts both a standalone
`pmacro::invoke("rstd::Enum", ...)` and a struct with `pmacro::attr("rstd::Enum")`.

```cpp
struct [[pmacro::attr("rstd::Enum")]] Message {
    auto Quit();
    auto Write(int);
    auto Move(int x, int y);
    auto done() const -> bool { return is_Quit(); }
};
```

Here the provider turns the three bare `auto` declarations into a unit variant, a tuple
variant and a record variant. A trailing return type keeps `done` an ordinary method.

## Write a provider

This example defines a macro that turns `answer, 42` into `constexpr auto answer = 42;`.
Create two sibling packages, `demo-macros/` and `app/`. They can be built without a workspace.

### Provider package

In `demo-macros/lito.toml`, declare a `[pmacro]` target. Lito supplies the `pmacro` module and
registers the provider's callbacks during compilation.

```toml
[package]
name = "demo-macros"
version = "0.1.0"
standard = "c++23"

[pmacro]
module = "demo.macros"
sources = ["src/lib.cppm"]
```

Create `demo-macros/src/lib.cppm`. The callback checks the argument tokens, parses a declaration
with two placeholders, and substitutes the caller's tokens.

```cpp
export module demo.macros;

import std;
import pmacro;

[[pmacro::define("demo")]]
auto constant(pmacro::FunctionInput input, pmacro::Context& ctx) noexcept
    -> std::expected<pmacro::TokenStream, pmacro::Error> {
    const auto args = input.arguments;
    if (args.size() != 3 || args[0].kind() != pmacro::TokenKind::Ident ||
        args[1].spelling() != "," || args[2].kind() != pmacro::TokenKind::Literal) {
        ctx.diagnostic(pmacro::DiagnosticLevel::Error, input.attribute_span,
                       "expected a name followed by a comma and a literal");
        return std::unexpected(pmacro::Error::InvalidArgument);
    }

    auto pattern = ctx.parse("constexpr auto Name = Value;", input.invocation_span);
    if (!pattern) return std::unexpected(pattern.error());
    const std::array bindings {
        pmacro::TokenSplice { "Name", args[0] },
        pmacro::TokenSplice { "Value", args[2] },
    };
    return ctx.splice(*pattern, bindings);
}
```

`input.arguments` starts after the macro identity and its separating comma. The comma between
`answer` and `42` is a token, so this invocation has three tokens. A balanced group such as
`(40 + 2)` is a single group token. This provider deliberately accepts only a literal value.

### Consumer package

In `app/lito.toml`, depend on the provider by its package name. A macro dependency runs on
the host and contributes no library to the application link. Omit `pub` and `usage`.

```toml
[package]
name = "app"
version = "0.1.0"

[[bin]]
name = "app"
sources = ["src/main.cpp"]

[dependencies]
demo-macros = { path = "../demo-macros" }
```

Create `app/src/main.cpp`. The public scope is `demo` and the callback name is `constant`.
The consumer needs no import of the provider module.

```cpp
[[pmacro::invoke("demo::constant", answer, 42)]];
static_assert(answer == 42);

int main() {
    return 0;
}
```

Run `lito -C app build` from the directory containing both packages. The `static_assert` checks
the generated declaration at compile time. To see the provider's diagnostic, replace `42` with
`(40 + 2)` and build again.

## Derive a function from a struct

Use a derive macro when the generated code depends on a completed declaration. Add this
callback to `demo-macros/src/lib.cppm`. It reads a snapshot of a named struct and generates
an overload of `field_count` for that type.

```cpp
[[pmacro::define("demo")]]
auto count_fields(pmacro::DeriveInput input, pmacro::Context& ctx) noexcept
    -> std::expected<pmacro::TokenStream, pmacro::Error> {
    auto item = ctx.declaration();
    if (!item) return std::unexpected(pmacro::Error::Failure);
    const auto& decl = **item;
    const auto* record = std::get_if<pmacro::RecordInfo>(&decl.data);
    if (!record || !decl.name) {
        ctx.diagnostic(pmacro::DiagnosticLevel::Error, input.item_span,
                       "count_fields requires a named record");
        return std::unexpected(pmacro::Error::InvalidArgument);
    }
    return ctx.parse("constexpr auto field_count(const " + *decl.name +
                     "&) { return " + std::to_string(record->fields.size()) + "; }",
                     input.attribute_span);
}
```

In `app/src/main.cpp`, add the following declaration before `main`.

```cpp
struct [[pmacro::derive("demo::count_fields")]] Point {
    int x;
    int y;
};

static_assert(field_count(Point{}) == 2);
```

Build again with `lito -C app build`. Clang sees the original `Point` followed by the generated
function. This example targets simple, non-template structs at namespace scope. For multiple
derives, the plugin appends their output in argument order.

## Where expansion happens

Lito discovers module dependencies from the original source and links the selected providers
into a Clang plugin. Clang parses the generated tokens in the current compilation. Write module
declarations and direct imports in the source so discovery can see them.

- At namespace scope, `pmacro::invoke` produces declarations. Inside a function, place it as a
  complete statement in a braced block. Later statements can use the generated locals.
- In a template, the callback receives the written tokens once. Clang instantiates the expanded
  C++ for each use of the template.
- Write invocations directly in the source. A surrounding `#if` can select an invocation.
  Preprocessor wrappers and directives inside the argument list are unsupported.
- For attribute and derive macros, `ctx.declaration()` provides a read-only declaration snapshot
  for supported items. A standalone invocation has no attached declaration.

See the [pmacro reference](../reference/lito-toml/targets-and-sources.md#pmacro) for helper
attributes, declaration models, token operations, and output locations. For a plugin that needs
direct access to Clang declarations, see the [Clang plugin SDK](../reference/lito-toml/targets-and-sources.md#clang-plugin-sdk).
