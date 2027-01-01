# Targets and sources

## `[lib]`

A package has at most one library target.

- `name` is a package-style target name and defaults to the package name.
- `llvm-dev = true` gives this C++ library private access to LLVM and Clang headers
  from the selected compiler SDK. The default is `false`. Lito locates the headers with
  `llvm-config --includedir` and includes their SDK identity in the compilation cache key.
  The library needs no Clang CMake package or link library. The option adds no link inputs
  and exports no include path.
- Static output uses `archive`, which defaults to the library target name. `kind = "shared"`
  specifies a shared library with an optional `artifact` basename that has the same default. Output
  basenames are safe names; `.` and `..` are rejected.
- `linker-options` is an optional array for a shared library's own link action. It is rejected for a
  static library and never becomes consumer usage.
- `module` is optional for an explicit source list and required for module convention discovery.
- `sources` is an optional non-empty array of package-relative paths. Presence selects explicit
  source ownership.
- `source-groups` is an optional non-empty array naming `[source-groups.NAME]` entries.
- `when` is an optional non-empty array of target source conditions.
- `path` and `source-root` override the discovery entry and module directory. They can be combined
  with `source-groups` and `when`, but not with explicit `sources`.

With discovery, the library entry is `src/lib.cppm` and provides `module`.
Direct `source-groups` and active `when` groups supplement discovery without disabling it. Discovery
still follows active imports and companion implementations, rather than compiling every file in
the module directory. Setting `sources` selects explicit mode instead.

For a C package selected by `[package].standard`, `module` is forbidden and either `sources` or
`source-groups` is required. The same restriction applies to C runnable targets.

For `kind = "shared"`, Lito builds an ELF `.so`, a macOS `.dylib`, or a Windows `.dll` with the
Clang MSVC target. A package dependency with `usage = "link"` can consume the shared library.
Declare exported DLL symbols with `__declspec(dllexport)`. Lito generates a `.lib` import library
for the link action. On macOS, Lito gives a dylib the install name `@rpath/<filename>`. Use `SDKROOT`
to select an installed macOS SDK supported by the configured `ld64.lld`.

## `[plugin]`

A package has at most one compiler plugin target and cannot also declare `[lib]` or `[pmacro]`.
The package name is also the registered Clang plugin name. The target accepts `module`, `sources`,
`source-groups`, and `when` with the same source ownership rules as a C++ library, and requires a
C++ package standard. `attribute-only` is an optional boolean and defaults to `false`.

Lito builds plugin sources with the host toolchain as PIC objects. The resulting support archive
is linked into a loadable library and retained with the action and host compiler identity as one
compiler plugin product. Plugin targets may use ordinary static host C/C++ and external
dependencies, but cannot depend on another compiler plugin.

An ordinary dependency that resolves to `[plugin]` is a host-only compiler dependency. Lito builds
it before target compilation and attaches the completed product to the dependent target's compile
invocations. It does not contribute target include directories, modules, archives, shared
libraries, or install artifacts. `pub` and `usage` are therefore rejected for a plugin dependency.

Each plugin automatically receives the host static library `lito-plugin-sdk` embedded
in the Lito executable. Import `lito.plugin` to use selected declarations in the
`clang` and `llvm` namespaces. The `lito::plugin` namespace provides `llvm_version_major`,
`declaration_usr`, and `type_usr` alongside [Clang plugin helpers](#clang-plugin-sdk).
The USR helpers return an empty buffer
when Clang cannot generate a unified symbol resolution identifier. Rebuild plugins
with the selected toolchain when changing LLVM versions.

For example, a plugin can depend on an ordinary host support library.

```toml
[package]
name = "widget-plugin"
version = "1.0.0"
standard = "c++23"
lito-version = "0.8.18"

[plugin]
module = "widget.plugin"

[dependencies]
widget-support = { path = "../widget-support" }
```

The support library can include raw SDK headers in its own implementation.

```toml
[package]
name = "widget-support"
version = "1.0.0"
standard = "c++23"

[lib]
module = "widget.support"
llvm-dev = true
```

The plugin target owns the platform-specific Clang link inputs. The application does
not inherit these inputs from its plugin. Lito omits the implicit library dependency
from package archives and lock files. To develop the builtin locally, set
`builtin.packages.lito-plugin-sdk.path` in Lito configuration. The override must
provide a static library named `lito-plugin-sdk`. Declaring that dependency again
in the plugin manifest is an error.

By default, the plugin is loaded for every source in the dependent target. Opt in to scope-based
loading with:

```toml
[package]
name = "example_plugin"
version = "0.1.0"

[plugin]
module = "example.plugin"
attribute-only = true
```

An attribute-only plugin with an explicit `attributes` list loads when a compile unit uses
any declared scope. Selection operates on scopes, so an unknown name in a declared scope also
triggers loading. With the list omitted, the scope defaults to the exact package name, such as
`[[example_plugin::marker]]` or `[[using example_plugin: marker]]`. A hyphenated package
such as `example-plugin` needs explicit attributes to opt in.

A scope must start with an ASCII letter and contain only ASCII letters, digits, and underscores,
without `__`. The scopes `clang`, `gnu`, `msvc`, `gsl`, `omp`, and `std` are reserved.

Lito uses frontend facts from the source, expanded macros, and included headers to choose plugins
per compile unit. A scoped `__has_cpp_attribute` query also keeps that plugin loaded. Missing or
incomplete facts, module imports, and `#pragma clang attribute` keep plugins loaded conservatively.
This controls loading only; plugin dependencies are still resolved and built on the host.
Attribute-only plugins must not require execution on sources without their scope. Lito validates
the manifest name, but does not inspect or enforce attribute registrations inside a plugin's code.

### Clang plugin SDK

A plugin can inspect Clang declarations directly. For example, a declaration attribute
can read a function parameter and emit an alias immediately after its semicolon.
The following helper runs inside the attribute's `handleDeclAttribute` callback.

```cpp
#include <string>

import lito.plugin;

auto mirror_parameter(clang::Sema& sema, clang::Decl& decl) -> bool {
    auto& pp = sema.getPreprocessor();
    const auto* token = lito::plugin::current_token(pp);
    const auto* function = decl.getAsFunction();
    if (!token || !token->is(clang::tok::semi) || !function || function->getNumParams() != 1)
        return false;

    auto type = lito::plugin::type_id(function->getParamDecl(0)->getType(), sema.Context);
    if (type.empty()) return false;
    auto text = "using mirrored = " + type + ";";
    auto file = sema.getSourceManager().createFileID(
        llvm::MemoryBuffer::getMemBufferCopy(text, "<mirror>"));
    auto tokens = lito::plugin::lex_file(pp, file);
    return lito::plugin::insert_after(pp, token->getLocation(), tokens);
}
```

Clang owns the declarations, types and source buffers for each compiler invocation.
Keep any cache or source mapping local to that invocation. The helpers in
`lito::plugin` operate directly on those objects.

- `report` takes a Clang diagnostic level and source location. `report_error` emits an error.
- `module_name` returns the primary interface name of a declaration's owning module,
  or an empty string if the declaration has no owner. `target_triple` returns the current
  compilation target. `declaration_location` returns Clang's presumed file and line
  location. Check `isValid()` before using it.
- `exported_functions(context)` lists named, non-template free functions exported
  by the current interface unit. It visits namespace, export and linkage scopes,
  skips implicit, invalid, deleted, consteval and variadic declarations, and picks
  the first matching declaration for each canonical function. Imported declarations
  are excluded. Call it in `HandleTranslationUnit` to see the completed unit.
- `is_exported_tag` checks the visibility and public nesting of an exported tag.
  `is_field_aggregate` accepts a non-union aggregate with no bases whose fields
  are public, named and addressable. `has_distinct_values` checks for enum aliases.
  Pass the record or enum definition to these last two helpers.
- `lexical_context` skips enclosing export and language linkage declarations.
  `type_name` prints a type for display. `type_id` requests a qualified C++ type spelling
  and returns an empty string for null, dependent, undeduced or unnameable types.
  The plugin still needs to check visibility and access at the insertion site.
- `file_char_range` converts a range to a half-open character range in a single file.
  It returns an invalid range for macro locations, cross-file ranges or invalid offsets.
- `lex_attribute_arguments` takes the location of the final token of the attribute
  name and returns raw tokens including the balanced outer parentheses. An absent
  argument list yields an empty vector. Check the Boolean result before reading it.
  The callback overload accepts a token reader starting just after the attribute name.
  Return a pointer valid until the next read, or null at the end of the stream.
  `string_literal` decodes one ordinary string literal token.
- `lex_file` reads a Clang file buffer, resolves identifiers and skips comments and
  directive lines. It does not run the preprocessor. `enter_tokens` queues a copy
  for the preprocessor with macro expansion disabled.

Use `current_token`, `insert_before_current`, `insert_before` and `insert_after` only
while Clang's normal `ParseAST` parser is installed as the preprocessor's code
completion handler. The current token is borrowed and can change as parsing advances.
Anchor-based insertion searches the current and upcoming tokens. Its optional callback
maps both the anchor and token locations to comparable source locations. A failed
lookup replays the tokens it read and returns false. Lookahead can trigger preprocessor
callbacks, so prefer anchoring at the current token when possible.

### `[plugin].attributes`

A plugin can declare the exact scoped attributes it handles. This lets a package named
`component-plugin` provide `[[ui::compose]]` and `[[using ui: content]]` while keeping
warnings for misspellings such as `[[ui::comopse]]`.

```toml
[plugin]
module = "component.plugin"
attributes = ["ui::compose", "ui::content"]
```

The list must be nonempty and contain unique `scope::name` entries. Each part follows the
identifier rules above. The reserved scopes remain unavailable. When publishing a plugin
using another package's scope, that package must have
[granted permission](workspace-and-package.md#packageattribute-prefix) in the same registry.

Declaring attributes affects diagnostics in `lito scan` and builds for targets depending on
that plugin. With the field omitted, the scanner retains the original behavior of accepting
all attributes under the plugin's exact package name. The declaration leaves the result of
`__has_cpp_attribute` queries unchanged.

Lito reports unknown attributes during source scanning and suppresses duplicate warnings
from Clang. It recognizes LLVM 23 attribute spellings. Even when safety checks are disabled,
the scanner skips unknown-attribute warnings
for unscoped `[[unsafe]]` and all attributes in the `safety` namespace, including
`[[safety::borrowed]]` and `[[using safety: owner]]`. Support queries such as
`__has_cpp_attribute` still use the active compiler, language mode, and target.
`-Wno-unknown-attributes` disables Lito's warnings too.

### `[plugin.outputs]`

A plugin can declare one or more files per compile unit. Each entry names a distinct output
and declares its file extension and format version.

```toml
[plugin]
module = "example.plugin"

[plugin.outputs]
components = { extension = "vui", version = 1 }
```

Names must match `[a-z][a-z0-9_-]*`. Extensions must match `[a-z0-9][a-z0-9_-]*` and omit the
leading dot. The version must be a positive 32-bit unsigned integer. Increment it when changing
the output format. Lito orders entries by name and chooses each file's path.

During compilation the plugin receives one `output=<name>=<path>` argument per declared
output in `PluginASTAction::ParseArgs`. Split only at the first two equals signs. Write each
requested file to the supplied path, including a valid empty result for a unit with no matching
declarations. Lito verifies the files before publishing them with the compile result. Only
units selected for this plugin produce files. Other frontend invocations can omit these arguments.
Use [`lito.plugin_outputs`](../../guide/generated-sources-and-build-tools.md#compiler-plugin-outputs)
to aggregate the files of a direct library dependency in a build script.

### Project safety checks

See [Safety checks](../../guide/safety-checks.md) for a walkthrough with diagnostics and fixes.

Enable the `safety` checker in the selected [root profile](profiles-features-and-conditions.md#profilename)
or set `build.safety` in `lito-config.toml` to override the profile:

```toml
[build]
safety = true
```

Use `-c build.safety=true` or `-c build.safety=false` to override the setting for one
invocation. Lito runs the checker on the C++ targets it compiles, including dependencies and
sources without annotations. Compiler extensions, targets built only for them, and
compiler-provided standard library modules are exempt. External CMake projects use their own
build settings. Safety checks require a Clang SDK matching the compiler, and Lito builds and
caches its bundled host plugin on demand.

The checker diagnoses raw-pointer operations and calls to unsafe functions. An unsafe function
declaration imposes a requirement on its callers, and its body still needs explicit unsafe blocks.

```cpp
[[unsafe]] int load(const int* pointer);

int consume(const int* pointer) {
    [[unsafe]] {
        return load(pointer);
    }
}
```

Build the producer and consumer modules with the same safety setting. With safety enabled,
function contracts are preserved in BMI files. With safety disabled, Lito ignores `[[unsafe]]`.
Unsafe blocks do not authorize the bodies of nested lambdas or local-class methods.

`[[safety::borrowed]]` marks a non-owning class type. For a returned view,
`[[clang::lifetimebound]]` associates the result with the receiver or a parameter. The checker
tracks recognized local origins through copies, assignments and control flow. It reports a use
after possible invalidation, and a return of a view that borrows from a local object.
Known field and built-in array projections let the checker distinguish borrows of independent
parts of the same local object. An unknown array index can overlap any element of its array.

Use named lifetimes when different fields of a value borrow from independent sources.
`[[safety::lifetimes(key, value)]]` declares the names on a class. It also tells the checker
that the class carries borrows. Mark each borrowing field with `[[safety::lifetime(name)]]`.
Fields can share a name.

```cpp
struct [[safety::borrowed]] Text { int size() const; };

struct [[safety::lifetimes(key, value)]] Entry {
    [[safety::lifetime(key)]] Text k;
    [[safety::lifetime(value)]] Text v;

    [[safety::lifetimes(key = x, value = y)]]
    Entry(Text x, Text y) : k(x), v(y) {}

    [[safety::lifetimes(return = key)]]
    Text get_key() const { return k; }

    [[safety::lifetimes(return = this)]]
    const Text& key_field() const { return k; }

    [[safety::lifetimes(key = value, value = key)]]
    Entry swapped() const { return Entry(v, k); }
};
```

On a constructor or function, each `target = source` maps a lifetime of the constructed
object or result to an input. Map each named result lifetime exactly once. Use `return`
for a result with no named lifetimes. A source can name a
parameter, a lifetime of the receiver, or the receiver itself (`this`). In this example,
`get_key()` copies a view that can outlive the entry as long as its key source remains valid.
`key_field()` returns a reference to the field itself, so the entry must also stay alive.
The two mappings on `swapped()` exchange the sources of the returned entry.

Put the mapping on the first declaration so callers can use it across module boundaries.
Keep parameter names distinct from the receiver's lifetime names. Without a mapping
or a known source, a call involving named lifetimes can retain multiple possible sources.
For example, a function declared as `Text select(const Entry&)` can depend on both fields.
The checker verifies constructor initializers and returned borrows against the declared
sources when it sees the definition. A lifetime name does not extend an object's lifetime
or grant exclusive access.

`[[safety::borrow(shared)]]` and `[[safety::borrow(exclusive)]]` grant permissions to a view
returned from one `[[clang::lifetimebound]]` source. Put the attribute on the first declaration.
An exclusive borrow requires a writable source. Shared borrows can coexist, and a conflicting
write is diagnosed while any shared borrow is still live. An exclusive borrow also prevents
overlapping reads outside that borrow. Moving the exclusive view transfers its permission.

```cpp
struct View;

struct Buffer {
    [[safety::borrow(shared)]]
    View read() const& [[clang::lifetimebound]];

    [[safety::borrow(exclusive)]]
    View write() & [[clang::lifetimebound]];
};
```

A view derived from an existing borrow can use the parent's permissions within its own access
range. Conflicting accesses through the parent resume after the last use of its child borrow.
The permissions take effect at creation, and liveness follows reachable control-flow paths.
Exclusive calls require a source the checker can resolve.

Use `[[clang::lifetime_capture_by(out)]]` on an input when a call can save its borrow
in an existing object. The declaration is enough to check callers across modules.

```cpp
struct Slot { const int* value; };
void save(const int& x [[clang::lifetime_capture_by(out)]], Slot& out);

Slot bad() {
    Slot slot{};
    int local = 1;
    save(local, slot);
    return slot; // The saved borrow would outlive local.
}
```

The caller can use `slot` while `local` is alive. Each call adds possible sources to
the target. A complete assignment replaces them. List multiple targets with
`lifetime_capture_by(a, b)`. Lito also recognizes Clang's receiver, global and unknown
targets. An unknown target can outlive the caller. When the definition is available,
the checker diagnoses writes of the annotated borrow to an undeclared target.

`[[safety::retains]]` on a parameter states that borrows carried by the argument can
outlive the call. Task submission APIs use it to check captured references and views
before enqueueing a closure. The checker also propagates that effect through forwarding
functions whose definitions are available.

Calls through a writable receiver, reference, or pointer can invalidate known borrows.
Lito uses function definitions in the current build to identify which parts a call may
invalidate, including through other calls. When a definition or call target is unknown,
the checker uses the writable inputs as possible sources of invalidation.
Lito caches the summaries and reruns checks when the combined effects change.
`[[safety::not_invalidating]]` applies to a receiver or a pointer or reference parameter. The
checker checks that contract against the modeled effects when it visits the function definition.

The checker follows known local storage through explicit object creation, destruction and
replacement. Recognized operations include placement construction, `construct_at`,
`destroy_at`, `launder`, and rstd `MaybeUninit` operations. The analysis follows Clang's
temporary lifetime extension and checks for views that outlive their temporary source.
It also tracks active union members and supported `std::variant` alternatives. For local
rstd `Vec` values with a known capacity bound, an append within the bound preserves existing
buffer borrows. A possible reallocation invalidates those borrows.

For a `Vec` of views, a reference to a slot also depends on the buffer. A view copied
from `at()` or `operator[]` keeps its external sources across reallocation. The checker
combines possible sources across all elements, including insertions and replacements
through an index. A read can therefore report an expired source from another element.
`clear()` removes the vector's dependencies on its elements. Previously copied views
and values taken out with `pop()` still depend on their sources.

For rstd's synchronous `Mutex` and `RwLock`, the lock must outlive its guard. A view
or reference into the protected data depends on the current guard. Moving the guard,
replacing it or leaving its scope can end that borrow. A `Condvar` wait can release
the lock and reacquire it, even when the call returns a timeout. Take a fresh borrow
before using the data again.

```cpp
auto guard = mutex.lock().unwrap();
auto view = guard.deref();
int before = view.get();
changed.wait(guard);
int after = guard.deref().get(); // Using the old view here would be diagnosed.
```

The checker also treats a local object's destructor as a use of the borrows it may
read. For example, if a destructor logs a view, its source must still be alive when
the object is destroyed. This includes early returns and exceptions that can bypass
a later assignment. Declaring the source first lets it outlive the observer. Replacing
the view before every exit also ends the dependency on the previous source.

Trivial views have no such use at scope exit. When a destructor body is visible,
the checker tracks the fields it may read, including through member destructors.
An unavailable destructor body can keep all tracked borrows live.

Coroutine suspension preserves the lifetime of objects still in scope in the frame. A
`co_return` that exposes a pointer or a view into the frame is diagnosed. For rstd
`async::coro<T>` and `CoroFuture<T>`, Lito follows known captured sources across local
ownership transfers. Blocking execution, polling, and awaiting check those sources before
resuming a frame. Returning or scheduling a task checks that its captures can outlive the
current function. Coroutine entry summaries distinguish deferred execution from an ordinary
function that creates a task.

For recognized `std::coroutine_handle` values, aliases created by copying, erasing the
promise type, or round-tripping the address refer to the same frame. Destroying the frame
invalidates those handles and known promise borrows. A `done()` test can establish final
suspension, where resumption is diagnosed and destruction remains valid.

`[[safety::owner]]` opts a class into move checking. The checker tracks local objects and
by-value parameters, including owner fields and built-in array elements. Evaluating `std::move(x)`
or `rstd::move(x)` gives up the tracked binding `x`,
even if overload resolution selects a copy. The checker also tracks the source of a selected move
constructor or move assignment operator, including moves that initialize by-value arguments.
A writable rvalue-reference parameter or a non-const `&&`-qualified receiver consumes its tracked
source by default. `std::forward` preserves the value category for the selected operation. A
complete assignment restores the moved parts it covers. Reading a whole object also checks its
moved fields or elements. A read reports a possible use after move when a move occurs on only some
reachable paths or when an array index may refer to a moved element.

`[[safety::preserves_owner]]` marks an rvalue-reference parameter or receiver that borrows its
argument. Apply it to a writable `T&&` parameter or a non-const `&&`-qualified implicit-object
method. An explicit `move` passed directly to that parameter or receiver leaves the original
binding available after the call. Lito checks the definition for ownership transfers involving the
marked parameter or receiver. Borrow invalidation follows the separate `not_invalidating` contract.

`[[safety::consumes]]` describes a writable reference parameter or the implicit receiver of a
non-const method that is consumed on every normal return. Use it to describe consumption through a
writable lvalue-reference parameter or a method callable on an lvalue. Lito checks explicitly
declared consumption in the definition and applies it at the call site.

Put either ownership effect on the first declaration, and export that declaration to carry the
contract through the BMI. Virtual functions cannot declare either effect. The same receiver or
parameter cannot both consume and preserve ownership.

```cpp
class [[safety::owner]] Handle {
public:
    Handle();
    Handle(Handle&&);
    Handle& operator=(Handle&&);
    int read() const;
    Handle take() &&;
    [[safety::preserves_owner]] int inspect() &&;
};

Handle Handle::take() && {
    return std::move(*this);
}

int Handle::inspect() && {
    return read();
}

int read_after_inspection() {
    Handle handle;
    auto value = std::move(handle).inspect();
    return value + handle.read();
}

int read_after_transfer() {
    Handle handle;
    auto next = std::move(handle).take();
    return next.read() + handle.read(); // Error on handle.read().
}
```

A move or consuming call is diagnosed at the transfer if a known borrow of that owner can still
be used afterward. A borrow whose last use comes before the transfer allows the move. These
checks preserve normal C++ destruction. The analysis covers local owners, recognized subobjects,
and borrow origins with resolvable access paths.

Bounds checks are the responsibility of the container. Raw indirect function calls require an
unsafe block, and unsafe destructors are rejected. System-header and imported implementation
bodies remain library trust boundaries.

## `[pmacro]`

See [Procedural macros](../../guide/procedural-macros.md) to build a provider and call it from
another package.

A package has at most one pmacro target and cannot also declare `[lib]`. The target accepts
`module`, `sources`, `source-groups`, and `when` with the same source ownership rules as a C++
library. It does not accept output names, linker options, install fields, or runtime resources.

Use `attributes` to list additional attributes a provider consumes in its input. Lito checks
these names when scanning or building a consumer with a direct dependency on the provider.
Each entry must be a unique `scope::name` with a non-reserved scope. Omit the list if the
provider uses only the built-in pmacro attributes. A misspelling still produces a warning.
The list affects diagnostics only. It does not register macro callbacks.

```toml
[pmacro]
module = "example.macros"
attributes = ["example::payload", "example::default_"]
```

Lito always builds this target for the build host as a PIC archive. The bootstrap pmacro plugin
generates registrations during normal provider compilation; callbacks and registrations belong to
the same source objects in that archive. Lito links the support archive and the providers selected
by a consumer into its aggregate Clang plugin. The target automatically receives Lito's `pmacro`
compiler-support package. A provider may use ordinary C/C++ library dependencies, but cannot depend
on another pmacro provider. An override for the builtin `pmacro` package must still provide `[plugin]`.
The compiler-support plugin receives `lito-plugin-sdk` through the same implicit dependency
as other plugins. Providers continue to use `import pmacro;` for their public interface.

Provider functions use `[[pmacro::define]]`. An optional string literal selects their public macro
scope: `[[pmacro::define("wasmto")]]` on `bindgen` registers `wasmto::bindgen`. Without an argument,
the scope is the provider package name. The scope must be non-empty and must not contain `::`.
Registration and dependency selection retain the actual provider package identity.
`AttributeInput` definitions are invoked through `pmacro::attr`; `DeriveInput` definitions are invoked
through `pmacro::derive`; `FunctionInput` definitions are invoked through `pmacro::invoke`. All three
receive and return token streams. Provider code and the public pmacro module use C++23 and `import std`.
Each combination of scope, name, and invocation form must be unique. A provider can use
separate C++ namespaces for callbacks with the same name and different forms. Overloaded
provider functions in one C++ namespace are rejected.

A function macro can be invoked as a standalone attribute declaration at global or namespace scope.

```cpp
[[pmacro::invoke("entity::entity_input", AlbumInput, AlbumFields, album, {
    name: String,
    sort_name: Option<String>,
    track_count: i32
})]];
```

Its provider is an ordinary `[[pmacro::define("entity")]]` function named `entity_input`, taking
`FunctionInput` and `Context&`, returning `host::MacroResult`, and declared `noexcept`. Lito selects
providers from the consumer's declared pmacro dependencies; the public scope does not replace the
provider package identity. Raw scanning recognizes `pmacro::invoke` without interpreting the DSL or
mistaking its argument tokens for module declarations or imports.

The first argument must be the macro's string-literal identity. The remaining balanced tokens are
passed as `FunctionInput::arguments`, excluding that identity and its separating comma. They need not
be C++ expressions or declarations; their syntax belongs to the provider. `attribute_span` identifies
the control attribute, while `invocation_span` includes the standalone declaration and its terminating
semicolon. `scope` and `after_item_export` describe the real lexical and export context, without a
host declaration. `Context::declaration()` returns `UnsupportedDeclaration` for this callback.

At namespace scope, the returned tokens produce zero or more declarations. Inside a function body,
write `[[pmacro::invoke(...)]];` as a standalone statement in a braced block. The returned tokens may
produce statements and local declarations in that block. The generated code can refer to parameters
and local variables, and later statements can use the generated declarations. `FunctionInput::scope`
is `DeclarationScope::Block` and `after_item_export` is `NotExported`. `Context::emit(AfterItem, ...)`
appends tokens in the same block. `NamespaceEnd` is unavailable in this context.

Clang expands a function macro when it parses the function body. In a template the callback receives
the written tokens, and all instantiations use the already-expanded body. Clang performs normal
substitution on that generated C++. Use braces to put an invocation in a control-flow arm or after a
label. An invocation occupies a full statement, so it cannot be used as an expression, a type, or a
standalone class member.

Write the invocation and its arguments directly in source. Combining it with preprocessing macros,
whether as an outer wrapper or inside its arguments, is unsupported. Such combinations have no
expansion or diagnostic guarantees; source-spelling checks may reject them.
Conditional directives such as `#if` and `#ifdef` may surround an invocation or select tokens
inside its arguments. Clang selects active branches before expansion. The provider receives only
active tokens, with their original source positions. Keep the macro identity and enclosing attribute
unconditional.

Expansion runs inside the consumer's normal Clang compilation. The active Parser and Sema consume
generated tokens, and that compilation produces the object and BMI. Lito scans the original source
dependencies and prepares the plugins; it does not receive rewritten C++ or rescan macro output.
Macros must preserve the module declaration and direct imports. Preprocessing within macro-handled
source fragments is unsupported and remains the caller's responsibility.

Use `[[pmacro::f(...)]]` as a complete argument to a formatting function. For example, if `num` is
41, this call produces the C++ source `int count = 42;`.

```cpp
auto source = rstd::format([[pmacro::f("int count = ${num + 1};")]]);
```

The same syntax works with `std::format`. The macro expands to a format string followed by one
parenthesized C++ argument per `${expression}`, in source order. Plain braces are escaped for the
formatter. Write `$${` to produce literal `${`. Each expression uses the caller's scope and is
evaluated when the formatting call runs, with ordinary C++ argument evaluation rules.

The builtin pmacro plugin expands this syntax in the main source before Clang parses it, including
in template bodies. Use a single ordinary narrow string or raw string. Write the entire argument
directly in the main source, with preprocessing directives outside the call. In a package with no
proc-macro dependencies, add `pmacro = { builtin = "pmacro" }` to `[dependencies]`.

An attribute macro returns a complete item. Record transformations retain the existing declaration,
type identity, and declaration head, and replace the unparsed definition contents. Renaming or
deleting the record is rejected. Ordinary free-function declarations can produce a matching
definition and auxiliary declarations; function-definition transformations retain the parsed head.
This is not a general rollback interface for declarations already processed by Sema.

`pmacro::derive` retains the original complete record, union, or enum and appends each provider's
output in argument order. A fixed `pmacro::helper("scope::derive", ...)` attribute carries
provider-owned arguments on that item or its members. The pmacro plugin validates helper ownership
and consumes its control attributes during compilation.

`Context::declaration()` returns a shared, immutable, owned snapshot whose `data` is a variant of
`RecordInfo`, `EnumInfo`, and `FunctionInfo`. It includes fields, enumerators or function parameters,
types, attributes, and source information; record/enum helpers retain their existing ownership. A
record attribute can request an analysis of its input before its members enter the main Sema;
derive reads the completed declaration. Repeated queries reuse the snapshot, and a changed record
input gets a new snapshot.

For an attribute or derive on a named C++ record, `Context::parse_members(members, type_parameters)`
analyzes a separate member list in a nested record and returns `RecordInfo`. Its `fields` and
`methods` describe the parsed members. `has_other_members` reports explicit declarations
such as aliases and static data members that these two lists omit. Use `Context::parse_methods`
to request just the methods. Pass a token stream containing ordinary C++
member declarations, including their semicolons or bodies. The optional second argument is a
span of additional type parameter names. The fragment sees the enclosing record's template
parameters and the translation unit's named module imports, including interface and
implementation partitions imported with `import :part;`. Include any local type aliases needed
by the signatures in the member list.

```cpp
const std::string_view parameters[] { "Item" };
auto members = ctx.parse("void put(Item value); void put(Item value, int count = 1);");
if (!members) return std::unexpected(members.error());
auto methods = ctx.parse_methods(*members, parameters);
if (!methods) return std::unexpected(pmacro::Error::Failure);
auto count = ctx.tokens(methods->back().function.parameters[1].source);
```

The result owns one `MethodInfo` per method in declaration order, including overloads.
The example recovers the tokens for `int count = 1`. Use `Context::tokens(source)` to read
the available spelling and `source.diagnostic` to point back to the original input after
splicing. The query returns `DeclarationError::InvalidDeclaration` on failed analysis and
`UnsupportedDeclaration` outside a named record. It leaves the current declaration unchanged.

In pmacro 0.13.0, `AttributeInput` also exposes `scope`, `after_item_export` and the optional
`template_head` for a class template. The head covers the template parameter list, including
`template`. `FunctionInfo::has_trailing_return` distinguishes `auto f();` from `auto f() -> auto;`.
`ParameterInfo::declared_type.source` follows the written type, while `ParameterInfo::source`
covers the parameter declaration. An attribute can generate `pmacro::helper` along with its
owning `pmacro::derive` on the replacement record. Rebuild providers and aggregate plugins
with the matching builtin package after the host ABI change.

Ordinary named free functions reuse the host's current declaration without a second parse. Parameters
retain optional names, original and adjusted types, default-argument states, attributes and source
locations. The function includes its return type, declaration/definition form, language linkage,
default calling convention flag, exception state and storage/template flags. This is a snapshot at
the attribute callback: the body has not been analyzed, inherited defaults may not yet be merged,
and an undeduced return type reports `RepresentationError::UndeducedType`. Dependent or deferred
exception information is kept explicit. Methods and special function names return
`UnsupportedDeclaration`. A function input changed by an earlier attribute returns `ChangedInput`
on later model queries instead of pairing new tokens with the old AST. The existing snapshot remains
readable. Function attributes require an unconsumed semicolon or body; deleted/defaulted forms are
outside this invocation boundary. A completed declaration can still describe `FunctionForm::Deleted`.

The function model changes the host C++ ABI in pmacro 0.6.0. Providers must be rebuilt; Lito's aggregate
recipe identity invalidates previous plugin artifacts.

`Declaration::scope` describes the lexical declaration scope. `Declaration::after_item_export`
describes whether declarations emitted after the item are already exported, require an explicit
`export`, or are not exported. These fields change the host C++ ABI in pmacro 0.8.0; providers must
be rebuilt with the matching builtin pmacro package.

`FunctionInput`, `host::MacroKind::Function`, and `host::FunctionCallback` extend the host C++ ABI in
pmacro 0.9.0. Providers and aggregate plugins must be rebuilt with the matching builtin package;
Lito's aggregate recipe identity invalidates previous plugin artifacts.

`TokenStream::slice(begin, end)` copies the half-open range of top-level tokens into a new stream.
It preserves spans, spacing, and group boundaries. Nested groups retain their original child
streams. Empty ranges are valid. Invalid streams and out-of-bounds or reversed ranges return
`Error::InvalidArgument`.

`TokenStream::append` separates the input from preceding tokens and preserves the spacing inside
an appended stream. Use `Context::parse` to create compounds such as `::` as single tokens.
`Context::splice(input, replacements)` accepts `TokenSplice` bindings from identifier names to
individual tokens or streams. It replaces matching identifiers inside nested groups and preserves
source locations on both the surrounding tokens and the replacements. Inserted tokens are copied
as supplied, without applying the replacement rules to them. An empty replacement stream removes
the identifier. Duplicate or empty binding names and invalid or foreign inputs return
`Error::InvalidArgument`.

These changes extend the host C++ ABI in pmacro 0.10.0. Build providers and aggregate plugins with
the matching builtin package.

`TypeInfo::display` is diagnostic text. Available `type_id` fragments are C++ code representations,
not stable type identities. `Context::tokens(fragment)` validates the fragment's source context and
preserves its available diagnostic location. The model does not expose Clang objects, global type
lookup, target layout, or arbitrary template instantiation.

`Context::emit(OutputLocation::AfterItem, tokens)` appends declarations after the complete declaration
group. `NamespaceEnd` inserts them before the enclosing lexical namespace block closes, where they
can refer to later declarations in that block. It requires an enclosing namespace. A derive's
returned tokens precede its `AfterItem` emissions; emissions from a failed callback are discarded.
These outputs enter the same compilation and do not write external files.

Use `pmacro::invoke` as a standalone declaration or a complete statement in a braced block.
It cannot replace an expression or a type. Providers have no mutable AST access or arbitrary
side-file output. The expansion depth is limited to 64 and generated output to 16 MiB per compilation.

## `[[bin]]`

A package can declare multiple binaries.

- `name` is required.
- `host-tool` defaults to `false` for ordinary binaries. Use `true` for a tool available only to
  build scripts. Use `"both"` to also build, run and install the same binary as an ordinary target.
  Both tool modes exclude `resources`. A tool dependency always runs on the host. Lito can reuse
  the same executable when the target and host build environments match.
- `required-features` is an optional non-empty array of distinct features declared by this package.
  All listed features must be enabled after feature resolution. Listing a feature does not enable it.
  Lito skips disabled binaries during builds, host-tool discovery and installation. Selecting a
  disabled binary with `--target bin:NAME` is an error.
- `module`, `sources`, `source-groups`, and `when` have the same roles as for a library.
- `target` is an optional [platform predicate](workspace-and-package.md#package) that further
  restricts the package's supported platforms.
- `link-stdlib` is a boolean and defaults to `true`.
- `resources` is a non-empty array of generated runtime resources when present.

With discovery, the runnable entry is `src/main.cppm`. When the entry imports the runnable target's
declared root module, that root module uses `src/mod.cppm`. A convention-discovered `main.cppm`
must itself declare a named module. If the target declares `module`, the provided name must match.

Use `required-features` to select the whole binary and `when` to add source groups to an enabled
binary. Platform predicates still apply. Dependencies are package-wide, so gate dependencies used
only by one binary with the matching `condition`.

```toml
[features.codegen]
default = false

[dependencies]
schema = { version = "1.0.0", condition = "feature.codegen" }

[[bin]]
name = "generate"
host-tool = true
required-features = ["codegen"]
sources = ["generate.cpp"]
```

A consumer selects this tool using `usage = "tool"` and `features = ["codegen"]` on the
[dependency](dependencies.md#tool-dependencies).

## `[[cdylib]]`

A package can declare multiple shared libraries intended for loading by an external host. Binaries
and cdylibs can use the package's `[lib]`, which remains the library exposed to package dependencies.

- `name` is a required target name. `artifact` is an optional output basename and defaults to `name`.
- `module`, `sources`, `source-groups`, and `when` specify the target's sources.
- `target` is an optional platform predicate with the same behavior as for `[[bin]]`.
- `linker-options` applies to this target's link action. `link-stdlib` defaults to `true`.

Module discovery uses `src/lib.cppm` by default and requires `module`. Use `path` to choose a
distinct entry when the package declares more than one library or cdylib entry.

The target's sources define its exported ABI, including exported C entry points where the host
requires them. The native toolchain determines the supported output format and filename suffix.
An Android target with `artifact = "viewer_native"` produces `libviewer_native.so`.

```toml
[package]
name = "viewer"
version = "0.1.0"

[lib]
module = "viewer"

[[bin]]
name = "viewer"
target = { os = ["linux", "windows", "macos"] }
sources = ["src/desktop.cpp"]

[[cdylib]]
name = "viewer-android"
target = { os = "android" }
artifact = "viewer_native"
sources = ["src/android.cpp"]
```

The current target must satisfy both the package predicate and any target predicate. By default,
`lito build` selects supported production targets. An explicit selector for a disabled target is an
error. Use `--target bin:NAME` or `--target cdylib:NAME` to select a particular entry. `when` selects
additional source groups within an enabled target.

## `[[example]]`

Examples are package-owned executables, separate from normal binaries. They accept `name`,
`module`, `path`, `source-root`, `sources`, `source-groups`, `when`, `link-stdlib`, and `resources`.
They use the package's library, ordinary dependencies, and development dependencies. They do not
accept `attach`, `host-tool`, or library output settings.

```toml
[[example]]
name = "gallery"
path = "gallery/main.cppm"
source-root = "gallery"
link-stdlib = false
```

By default, Lito discovers `examples/NAME.cppm`, `.cpp`, `.cc`, or `.cxx`, and
`examples/NAME/main` with those extensions. A directory without a main entry is not a target.
Nested packages are not traversed. Set `[package].autoexamples = false` to disable automatic
discovery while keeping explicit declarations. A same-name explicit declaration overrides an
automatic target; without an explicit path or source list, it uses the unique conventional entry.
Ambiguous file/directory names and multiple main entries are errors.

Module examples follow imports from their entry, with its parent directory as the default module
source root. Ordinary C++ entries are single-source targets; use `sources` for multiple translation
units. A virtual workspace cannot directly own example targets.

Use `lito build --example gallery`, `lito build --examples`, or `lito run --example gallery`.
Normal build, test, install, and documentation selection do not include examples. Examples from
dependency packages are not built implicitly.

## `[[test]]` and `[[bench]]`

Tests and benchmarks accept the runnable fields `name`, `module`, `sources`, `source-groups`, `when`,
and `link-stdlib`.

Tests and benchmarks also accept `attach`. Each attachment requires:

- `package`: the name of a direct package dependency with a library target;
- `sources`: a non-empty array of sources, relative to the declaring package, compiled into an
  attachment archive for the selected test or benchmark.

Attachment sources never enter the production library archive or a normal build.
They inherit the library's private compile settings and can import its internal module partitions.
The selected executable links the attachment archive in whole; test and benchmark attachments
remain isolated even when their targets have the same name.

```toml
[[bench]]
name = "runtime"
sources = ["benches/main.cpp"]

[[bench.attach]]
package = "runtime-lib"
sources = ["benches/runtime_access.cppm"]
```

## `[compile-test]`

`cases` is required and non-empty. Declare cases as `[[compile-test.cases]]`:

- `name` is required and identifies the case;
- `source` is a required relative source path;
- `outcome` is `"success"` or `"failure"`;
- `options` is an optional array of additional case compiler options;
- `diagnostic-contains` requires every listed substring for a failure;
- `diagnostic-contains-any` requires at least one listed substring for a failure.

Success cases cannot declare diagnostic expectations.

## `[source-options]`

Use a quoted file path to add compiler options to a single source in this package.

```toml
[source-options]
"src/codec.cpp" = ["-falign-loops=32"]
"src/codec.cppm" = ["-DCODEC_INTERFACE"]
"native/filter.c" = ["-Wno-unused-parameter"]
```

Paths are relative to the package source root, including the module directory when applicable.
Use the actual path of the file, even for a package-local source group. Each entry applies to
every target compiling that file. It does not add the file to a target or enable a conditional
source group. Automatic discovery and explicit source lists use the same matching rules.
Globs, parent components, generated sources and external source roots are unsupported.

Lito applies these options after the target's usage options, using the source's language.
They are private to the file. Keep target-wide settings such as `-pthread` on the package.
Explicit compiler options that affect preprocessing also apply during dependency scanning.
Code generation options such as `-falign-loops=32` only change the object's compilation key.

Use an inline table to request additional compiler options from a pkg-config dependency.
The table names the package's local dependency alias, including a workspace dependency referenced
by the package. The dependency must provide compile usage. A dependency disabled by its condition
contributes no options. You can mix references and explicit options in one array.

```toml
[external-dependencies.pkg-config.audio]
module = "libpipewire-0.3"

[source-options]
"src/audio.cpp" = [{ pkg-config = "audio" }, "-Wno-unused-parameter"]
```

Lito applies the additional options after dependency scanning. The package author must ensure
that they do not change which headers or modules the source uses. For files that provide,
implement or import a C++ module, Lito filters out options that would conflict with module
compatibility and reports a warning. Use a separate translation unit without module dependencies
for code that requires those options.

## `[source-groups.NAME]`

`sources` is required and non-empty.

Choose one root form:

- omit `root` for package-relative sources, or set `root = "package"`;
- set `root = "generated"` for the current owner's build-script result;
- set `external-source = "NAME"` for a package external source.

`external-source` cannot be combined with a generated root.

An optional `standard` fixes the group's actual language and standard, such as `"c99"` or
`"c++20"`. Unlike the package's minimum standard, this value is not raised by dependency package
requirements. Without it, the group inherits the package's effective language and standard.
A C++ package can use a C-standard group, whose sources compile as C. A C package cannot declare a
C++-standard group, even when that group is not selected.

The same physical file cannot belong to both discovery and a selected source group, or to two
selected groups. Lito reports the conflicting sources even when their standards match. A file
outside the actual discovery closure does not conflict merely because it is in the module directory.

## Target source conditions

Each inline item in a target's `when` array requires:

- `condition`: a non-empty condition expression;
- `source-groups`: a non-empty array of group names.

Example:

```toml
[source-groups.linux]
sources = ["src/linux.cpp"]

[[bin]]
name = "viewer"
sources = ["src/main.cpp"]
when = [
  { condition = 'target.os == "linux"', source-groups = ["linux"] },
]
```

## Module discovery

For a declared root module, Lito maps the remaining logical module/partition segments to `src/`.
It tries `NAME.cppm` before `NAME/mod.cppm`, and then includes a same-name `.cpp` companion when it
exists. See [Modules and source discovery](../../guide/modules-and-source-discovery.md).
