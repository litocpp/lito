#!/usr/bin/env bash
set -euo pipefail

lito_cli=${1:?usage: safety-local-pointers-and-borrow-escape.sh /path/to/lito}
case "$lito_cli" in
  /*) ;;
  *) lito_cli="$PWD/$lito_cli" ;;
esac
workspace=$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)
test_parent=${TMPDIR:-"$workspace/tmp"}
mkdir -p "$test_parent"
test_root=$(mktemp -d "$test_parent/lito-safety-pointer-escape.XXXXXX")
trap 'rm -rf -- "$test_root"' EXIT

cat >"$test_root/lito.toml" <<'TOML'
[package]
name = "safety-pointer-escape"
version = "0.1.0"
standard = "c++23"
[lib]
name = "safety-pointer-escape"
module = "safety.pointer_escape"
archive = "safety-pointer-escape"
sources = ["lib.cppm", "model.cpp", "probe.cpp"]
[profile.ci]
inherits = "debug"
safety = true
TOML

cat >"$test_root/lib.cppm" <<'CPP'
export module safety.pointer_escape;

export struct [[safety::borrowed]] View {
    const int* pointer {};
    int read() const { [[unsafe]] { return *pointer; } }
};

export struct Token {
    int value {};
    [[safety::borrow(shared)]]
    View view() const [[clang::lifetimebound]] { return {&value}; }
};

export struct Pair { Token left, right; };
export int inspect(const Token& source, Token& target);
export void inout(Token**);
export void clear_pointer(const int** slot);
CPP

cat >"$test_root/model.cpp" <<'CPP'
module safety.pointer_escape;

int inspect(const Token& source, Token& target) {
    auto view = source.view();
    target.value = 2;
    return view.read();
}

void clear_pointer(const int** slot) {
    [[unsafe]] { *slot = nullptr; }
}
CPP

cat >"$test_root/probe.cpp" <<'CPP'
import safety.pointer_escape;

struct RefBox { const int& value; };
struct PointerBox { const int* value; };
struct StaticPointer { static inline const int* value; };
struct ViewBox { View value; };
struct Nested { ViewBox inner; };
struct ValueBox { int value; };

static const int stable_value = 1;
static const Token stable_token{1};
static View saved_view;
static PointerBox saved_pointer;

int rebind_to_disjoint() {
    Pair pair;
    auto* pointer = &pair.left;
    pointer = &pair.right;
    [[unsafe]] { return inspect(pair.left, *pointer); }
}

int copies_keep_their_original_target() {
    Pair pair;
    auto* pointer = &pair.left;
    auto* copy = pointer;
    pointer = &pair.right;
    [[unsafe]] { return inspect(pair.right, *copy); }
}

int rebind_through_reference() {
    Pair pair;
    auto* pointer = &pair.left;
    auto& alias = pointer;
    alias = &pair.right;
    [[unsafe]] { return inspect(pair.left, *pointer); }
}

int a_reference_keeps_its_disjoint_target() {
    Pair pair;
    auto* pointer = &pair.left;
    [[unsafe]] {
        auto& reference = *pointer;
        pointer = &pair.right;
        return inspect(pair.right, reference);
    }
}

int opaque_rebind_forgets_the_previous_target() {
    Pair pair;
    auto* pointer = &pair.left;
    inout(&pointer);
    [[unsafe]] { return inspect(pair.left, *pointer); }
}

int joined_targets_then_rebound(bool choose_left) {
    Pair pair;
    auto* pointer = &pair.right;
    if (choose_left) pointer = &pair.left;
    pointer = &pair.right;
    [[unsafe]] { return inspect(pair.left, *pointer); }
}

int disjoint_array_elements() {
    Token values[2] {};
    [[unsafe]] {
        auto* pointer = &values[1];
        return inspect(values[0], *pointer);
    }
}

int write_to_disjoint_place() {
    Pair pair;
    auto view = pair.left.view();
    auto* pointer = &pair.right;
    [[unsafe]] { pointer->value = 2; }
    return view.read();
}

int borrow_through_pointer_to_disjoint_place() {
    Pair pair;
    auto* pointer = &pair.left;
    [[unsafe]] {
        auto view = pointer->view();
        pair.right.value = 2;
        return view.read();
    }
}

RefBox return_reference_parameter(const int& value) { return {value}; }
RefBox return_parenthesized_reference_parameter(const int& value) { return RefBox(value); }
View return_view_parameter(View value) { return value; }
ValueBox return_independent_value() {
    int value = 1;
    return {value};
}

PointerBox return_rebound_static_pointer() {
    int value = 1;
    const int* pointer = &value;
    pointer = &stable_value;
    return {pointer};
}

PointerBox static_pointer_box() { return {&stable_value}; }

const int* copy_pointer_from_temporary_aggregate() {
    auto* pointer = static_pointer_box().value;
    return pointer;
}

const int* return_aggregate_pointer_after_writable_call() {
    int local = 1;
    PointerBox box{&local};
    auto* pointer = box.value;
    clear_pointer(&pointer);
    return pointer;
}

auto own_capture() {
    int value = 1;
    return [value] { return value; };
}

auto capture_callers_reference(int& value) {
    return [&value] { return value; };
}

int use_capture_locally() {
    int value = 1;
    auto read = [&value] { return value; };
    return read();
}

ViewBox replace_aggregate_with_static_borrow() {
    Token local{1};
    ViewBox box{local.view()};
    box = ViewBox{stable_token.view()};
    return box;
}

void store_static_borrows() {
    saved_view = stable_token.view();
    saved_pointer.value = &stable_value;
}

void store_static_reference_in_static() {
    auto& value = stable_value;
    static RefBox saved{value};
    (void)saved;
}
CPP

build() {
  CFLAGS= CXXFLAGS=-ferror-limit=0 LDFLAGS= \
    "$lito_cli" -C "$test_root" --no-config build --offline --profile ci --use-env-flags \
    --build-dir "$test_root/build" --no-timing -j 4 >"$test_root/build.log" 2>&1
}

if ! build; then
  cat "$test_root/build.log"
  exit 1
fi

cat >>"$test_root/probe.cpp" <<'CPP'

int mutable_pointer_overlaps() {
    Pair pair;
    auto* pointer = &pair.left;
    [[unsafe]] { return inspect(pair.left, *pointer); } // expect: safety: arguments overlap where the callee requires disjoint storage
}

int old_copy_overlaps_after_rebind() {
    Pair pair;
    auto* pointer = &pair.left;
    auto* copy = pointer;
    pointer = &pair.right;
    [[unsafe]] { return inspect(pair.left, *copy); } // expect: safety: arguments overlap where the callee requires disjoint storage
}

int frozen_reference_overlaps_after_pointer_rebind() {
    Pair pair;
    auto* pointer = &pair.left;
    [[unsafe]] {
        auto& reference = *pointer;
        pointer = &pair.right;
        return inspect(pair.left, reference); // expect: safety: arguments overlap where the callee requires disjoint storage
    }
}

int both_branches_overlap(bool choose_left) {
    Pair pair;
    Token* pointer {};
    if (choose_left) pointer = &pair.left;
    else pointer = &pair.left;
    [[unsafe]] { return inspect(pair.left, *pointer); } // expect: safety: arguments overlap where the callee requires disjoint storage
}

int one_branch_overlaps(bool choose_left) {
    Pair pair;
    auto* pointer = &pair.right;
    if (choose_left) pointer = &pair.left;
    [[unsafe]] { return inspect(pair.left, *pointer); } // expect: safety: arguments may overlap where the callee requires disjoint storage
}

int known_and_unknown_targets(bool forget) {
    Pair pair;
    auto* pointer = &pair.left;
    if (forget) inout(&pointer);
    [[unsafe]] { return inspect(pair.left, *pointer); } // expect: safety: arguments may overlap where the callee requires disjoint storage
}

int loop_can_rebind(unsigned turns) {
    Pair pair;
    auto* pointer = &pair.right;
    while (turns != 0) {
        --turns;
        pointer = &pair.left;
    }
    [[unsafe]] { return inspect(pair.left, *pointer); } // expect: safety: arguments may overlap where the callee requires disjoint storage
}

int known_rebind_after_opaque_call() {
    Pair pair;
    Token* pointer = nullptr;
    inout(&pointer);
    auto& alias = pointer;
    alias = &pair.left;
    [[unsafe]] { return inspect(pair.left, *pointer); } // expect: safety: arguments overlap where the callee requires disjoint storage
}

int same_array_element_overlaps() {
    Token values[2] {};
    [[unsafe]] {
        auto* pointer = &values[1];
        return inspect(values[1], *pointer); // expect: safety: arguments overlap where the callee requires disjoint storage
    }
}

int write_through_alias_to_shared_borrow() {
    Pair pair;
    auto view = pair.left.view();
    auto* pointer = &pair.left;
    [[unsafe]] { pointer->value = 2; } // expect: safety: access conflicts with a live borrow
    return view.read();
}

int borrow_through_pointer_then_write_source() {
    Pair pair;
    auto* pointer = &pair.left;
    [[unsafe]] {
        auto view = pointer->view();
        pair.left.value = 2; // expect: safety: access conflicts with a live borrow
        return view.read();
    }
}

RefBox escape_reference_field() {
    int local = 1;
    return {local}; // expect: safety: returning a borrow of a local object
}

RefBox escape_parenthesized_reference_field() {
    int local = 1;
    return RefBox(local); // expect: safety: returning a borrow of a local object
}

PointerBox escape_copied_pointer_field() {
    int local = 1;
    const int* pointer = &local;
    PointerBox box{pointer};
    pointer = &stable_value;
    auto copy = box;
    return copy; // expect: safety: returning a borrow of a local object
}

const int* escape_pointer_from_temporary_aggregate() {
    int local = 1;
    return PointerBox{&local}.value; // expect: safety: returning a borrow of a local object
}

const int* escape_pointer_copied_from_local_aggregate() {
    int local = 1;
    PointerBox box{&local};
    auto* pointer = box.value;
    return pointer; // expect: safety: returning a borrow of a local object
}

int** escape_pointer_parameter_slot(int* pointer) {
    return &pointer; // expect: safety: returning a borrow of a local object
}

Nested escape_nested_view(bool capture) {
    Token local{1};
    Nested nested{};
    if (capture) nested = Nested{{local.view()}};
    return nested; // expect: safety: returning a borrow of a local object
}

auto escape_reference_capture() {
    int local = 1;
    auto read = [&local] { return local; };
    return read; // expect: safety: returning a borrow of a local object
}

auto escape_pointer_capture() {
    int local = 1;
    auto* pointer = &local;
    return [pointer] { [[unsafe]] { return *pointer; } }; // expect: safety: returning a borrow of a local object
}

auto escape_view_capture() {
    Token local{1};
    return [view = local.view()] { return view.read(); }; // expect: safety: returning a borrow of a local object
}

void store_local_view() {
    Token local{1};
    saved_view = local.view(); // expect: safety: storing a borrow that may not outlive static storage
}

void store_local_pointer_through_alias_to_global_member() {
    int local = 1;
    auto** member = &saved_pointer.value;
    [[unsafe]] { *member = &local; } // expect: safety: storing a borrow that may not outlive static storage
}

void store_in_instance_qualified_static_member() {
    int local = 1;
    StaticPointer instance;
    instance.value = &local; // expect: safety: storing a borrow that may not outlive static storage
}

void store_caller_borrow_in_global(const int& value) {
    saved_pointer.value = &value;
}

void store_local_borrow_via_global_setter() {
    int local = 1;
    store_caller_borrow_in_global(local); // expect: safety: storing a borrow that may not outlive static storage
}

void store_local_view_in_static() {
    Token local{1};
    static ViewBox saved{local.view()}; // expect: safety: storing a borrow that may not outlive static storage
    (void)saved;
}

void store_local_reference_in_static() {
    int local = 1;
    static const int& saved = local; // expect: safety: storing a borrow that may not outlive static storage
    (void)saved;
}
CPP

if build; then
  cat "$test_root/build.log"
  exit 1
fi
awk -F '// expect: ' 'NF > 1 { print NR, $2 }' "$test_root/probe.cpp" >"$test_root/expected"
sed -nE 's/^.*\/probe\.cpp:([0-9]+):[0-9]+: error: (.*)$/\1 \2/p' "$test_root/build.log" |
  sort -n >"$test_root/actual"
if ! diff -u "$test_root/expected" "$test_root/actual"; then
  cat "$test_root/build.log"
  exit 1
fi
printf '%s\n' 'safety local pointer and borrow escape CLI checks passed'
