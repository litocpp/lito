# Safety checks

The built-in `safety` plugin checks C++ code during a build. It can flag a raw pointer
dereference without an explicit unsafe block, a read after a move, or a view that outlives
its source. You can start with existing code and add ownership and borrowing annotations to
describe your own types.

## Enable the checker

Checks are off by default. Try them for one build from the project root.

```sh
lito build -c build.safety=true
```

Lito builds and caches the bundled plugin on the host. You need a native Clang SDK matching
the selected compiler, including the development headers and libraries. Building the plugin
also requires a C++23 standard library with [module support](modules-and-source-discovery.md#standard-library-modules).
There is no package dependency to add.

For a repeatable check, add a profile to the root `lito.toml`. In a workspace, use the
workspace manifest.

```toml
[profile.checked]
inherits = "debug"
safety = true
```

```sh
lito build --profile checked
lito test --profile checked
```

Set `safety = true` in `[profile.base]` to enable checks for profiles that inherit it.
An explicit [`build.safety`](../reference/config/keys.md#build) setting overrides the profile.
For example, use `lito build --profile checked -c build.safety=false` to disable checks for
one invocation.

The root setting applies to the C++ targets Lito compiles, including dependencies. Compiler
extensions, targets built exclusively for those extensions, and standard library modules are
exempt. External CMake projects use their own build settings.

## Code generation

When the built-in safety checks are enabled, Lito loads the same library as a Clang
frontend plugin and an LLVM pass plugin for C++ object generation. Lito supplies both
flags. Preprocessing and syntax checks need only the frontend. Setting
`build.safety=false` disables both parts of the built-in plugin.

The frontend preserves contracts in the AST for templates and module imports. Before
LLVM optimizes the code, the pass removes the plugin's private function entries from
`llvm.global.annotations`. This lets LLVM discard inlined copies while retaining user
annotations.

Safety can also prove that individual reads and writes access disjoint storage.
For example, the two references below can alias on entry. Inside the true branch the
comparison proves that they refer to distinct unsigned integers.

```cpp
unsigned difference(unsigned& out, const unsigned& in) {
    if (&out != &in) {
        unsigned before = in;
        out = 17;
        return in - before;
    }
    return 0;
}
```

The LLVM pass checks the branch, address origins, byte offsets and access widths before
attaching scoped alias metadata to the matching loads and stores. It also handles
separate local objects and disjoint ordinary fields when their storage can be identified.
Automatic inference covers simple scalar accesses in free functions and static methods.
Unknown mappings, volatile or atomic operations, and calls limit the region. The
function's parameter aliasing contract stays unchanged. A borrowing annotation on its
own does not establish that two different inputs refer to disjoint memory.

## Mark the unsafe operation

Try adding this function before `main` in the [first project](../quick-start/first-project.md)
and building with the checked profile.

```cpp
int read_value(const int* value) {
    return *value;
}
```

Clang reports `safety: dereference requires an unsafe block` at `*value`. If the caller
already has an integer, consider taking a reference or passing the value directly. For an
interface that must take a raw pointer, make the precondition explicit.

```cpp
// The caller must supply a pointer to a live, readable int.
[[unsafe]] int read_value(const int* value) {
    [[unsafe]] {
        return *value;
    }
}

int read_local() {
    int value = 42;
    [[unsafe]] {
        return read_value(&value);
    }
}
```

The function attribute tells callers that they must establish the precondition. The block
inside `read_value` covers the dereference. The block in `read_local` covers the call, where
`value` is known to be alive. Removing either block produces a diagnostic at that operation.

Keep each block small. An enclosing unsafe block does not cover the body of a nested lambda
or a local class method. The checker also requires explicit blocks for pointer arithmetic
and raw indirect calls. An unsafe block adds no runtime checks.

## Copy and reinterpret bytes

Calls to the C and C++ `memcpy`, `memmove` and `memset` functions and their Clang
builtins require an unsafe block. Check the byte count and the lifetime of both
ranges. Use `memmove` when the ranges can overlap.

The checker accepts `std::bit_cast` and `__builtin_bit_cast` between equal-sized
integers without padding (except `bool`), 32-bit `float`, 64-bit `double` and
unpadded vectors of those types. Other representations require an unsafe block.
With rstd, prefer the constrained `rstd::bit_cast` for types that declare their
representation guarantees.

Lifetime checks still run inside an unsafe block. For tracked local storage, a
complete byte fill can initialize an existing scalar that accepts all bit patterns.
A partial fill does not suffice. Filling bytes after destruction does not recreate
the object.

## Index fixed-size arrays

The checker accepts a built-in array subscript when it can prove the index is in bounds.
For example, the unsigned remainder below is always less than the array extent.

```cpp
int lookup(const int (&entries)[8], unsigned key) {
    return entries[key % 8u];
}
```

The checker recognizes in-range integer constants such as literals and named constants.
It also accepts unsigned remainders with a positive constant divisor at most the extent,
and unsigned bitwise AND with a constant mask smaller than the extent. A signed remainder
can be negative. Ordinary pointer parameters, including array parameters adjusted to
pointers, have no array extent. These cases still require an unsafe block or a checked
container. The checker continues to check both operands for unsafe operations and moves.

## Track ownership across moves

Mark a class with `[[safety::owner]]` when transferring a value should prevent further use of
the original binding. This example uses `std::move` from `import std;`.

```cpp
struct [[safety::owner]] Ticket {
    int number = 42;
};

int transfer() {
    Ticket original;
    Ticket next = std::move(original);
    return original.number; // The move consumed original.
}
```

The checker reports `safety: use of a moved owner`. Read `next.number` instead.
If the original variable needs to hold a new ticket, assign
`original = Ticket{};` before reading it again. A move along only one branch can produce
`safety: use of a possibly moved owner`. Check that every path reaching the read has a
valid owner.

The checker tracks individual fields and known array elements. Moving one field leaves
independent fields usable, but reading the entire object also reads its moved parts.
For a tracked owner, an explicit `std::move` or `rstd::move` relinquishes the binding even
when overload resolution selects a copy.

## Keep a view valid until its last use

A view needs both a source and a rule for accessing it. Here `View` borrows storage,
`clang::lifetimebound` ties the result to the receiver, and `safety::borrow(shared)`
allows multiple readers to borrow the cell at the same time.

```cpp
struct [[safety::borrowed]] View {
    const int* value;

    int get() const {
        [[unsafe]] { return *value; }
    }
};

struct Cell {
    int value = 1;

    [[safety::borrow(shared)]]
    View read() const [[clang::lifetimebound]] {
        return View{&value};
    }
};
```

The following write conflicts with the later use of `view`. The checker reports
`safety: access conflicts with a live borrow` at the assignment.

```cpp
int replace() {
    Cell cell;
    auto view = cell.read();
    cell.value = 2;
    return view.get();
}
```

To return the old value, finish reading through the view before changing the cell.

```cpp
int replace() {
    Cell cell;
    auto view = cell.read();
    int previous = view.get();
    cell.value = 2;
    return previous;
}
```

The view is still in scope, but its last use precedes the write. A copy used later can keep
the borrow live. If you want the updated value, create a fresh view after the write.

Use `[[safety::borrow(exclusive)]]` for a view that needs exclusive access to a writable
source. An exclusive borrow prevents overlapping reads and writes through other paths.
Move the view to transfer its permission. Copying it is diagnosed.

## Describe effects at API boundaries

Put contracts on the first declaration visible to callers. Export that declaration from a
module and build both sides with safety enabled so the contract travels through the compiled
module interface.

| What the API does | How to describe it |
| --- | --- |
| Returns a view into a parameter or receiver | Mark the source with `[[clang::lifetimebound]]`. |
| Returns a value whose fields borrow from different inputs | Name the lifetimes with `[[safety::lifetimes(...)]]` and map each field with `[[safety::lifetime(name)]]`. |
| Saves an input borrow in an existing output object | Mark the input with `[[clang::lifetime_capture_by(out)]]`. |
| May keep a callback's captures after the call | Mark the callback parameter with `[[safety::retains]]`. |
| Consumes a writable reference on every normal return | Use `[[safety::consumes]]` on the parameter or receiver. |
| Inspects an owner through a writable rvalue reference without taking ownership | Use `[[safety::preserves_owner]]` on the parameter or receiver. |
| Preserves existing borrows across a writable call | Use `[[safety::not_invalidating]]` on the parameter or receiver. |

Preserving ownership and preserving borrows are separate promises. For example, a container
can keep its identity while reallocating the buffer behind a view. When Lito cannot determine
the effects of a call, it treats writable inputs as possible sources of invalidation.

## Investigate a diagnostic

1. Read the reported operation and any related location. For a move or write, look for a
   later read through the original binding, a copied view, or a destructor.
2. Check which object owns the storage. A local variable, a temporary, a lock guard, or a
   coroutine frame may end its lifetime before the last use.
3. Shorten the borrow, take a fresh view, or return an owned value. If the implementation
   already guarantees the required lifetime, describe it on the declaration callers see.
4. Rebuild with the same profile. Lito caches function effects and rechecks callers when
   the combined effects change.

The checker models specific C++ operations and library types. It cannot prove every lifetime
or check container bounds. With safety disabled, Lito's scanner accepts `[[unsafe]]` and
`[[safety::...]]` spellings without unknown-attribute warnings. A successful scan alone does
not establish that the checker ran.

See the [safety reference](../reference/lito-toml/targets-and-sources.md#project-safety-checks)
for named lifetimes, destructor reads, vector reallocation, lock guards, and coroutines.
