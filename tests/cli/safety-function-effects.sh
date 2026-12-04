#!/usr/bin/env bash
set -euo pipefail

lito_cli=${1:?usage: safety-function-effects.sh /path/to/lito}
case "$lito_cli" in
  /*) ;;
  *) lito_cli="$PWD/$lito_cli" ;;
esac
workspace=$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)
test_parent=${TMPDIR:-"$workspace/tmp"}
mkdir -p "$test_parent"
test_root=$(mktemp -d "$test_parent/lito-safety-effects.XXXXXX")
trap 'rm -rf -- "$test_root"' EXIT
mkdir -p "$test_root/model"

cat >"$test_root/lito.toml" <<'TOML'
[package]
name = "effect-consumer"
version = "0.1.0"
[lib]
name = "effect-consumer"
module = "effect.consumer"
archive = "effect-consumer"
sources = ["lib.cppm", "probe.cpp", "ordinary.cpp"]
[dependencies.effect-model]
path = "model"
[profile.ci]
inherits = "debug"
safety = true
TOML
cat >"$test_root/model/lito.toml" <<'TOML'
[package]
name = "effect-model"
version = "0.1.0"
[lib]
name = "effect-model"
module = "effect.model"
archive = "effect-model"
sources = ["model.cppm", "model.cpp"]
TOML
cat >"$test_root/model/model.cppm" <<'CPP'
export module effect.model;

export struct [[safety::borrowed]] View { int value; };
export struct Token {
    int value = 0;
    auto borrow() const [[clang::lifetimebound]] -> View { return View{value}; }
};
export struct Pair { Token left; Token right; Token slots[3]; };
export void update(Pair&, int);
export void update(Pair&, char);
export void chain(Pair&);
export void unavailable(Pair&);
export auto selected_view(const Pair& value [[clang::lifetimebound]]) -> View;
export auto unavailable_view(const Pair& value [[clang::lifetimebound]]) -> View;
export auto declared_view(const View& value [[clang::lifetimebound]]) -> View;
CPP
write_model() {
  cat >"$test_root/model/model.cpp" <<CPP
module effect.model;

void update(Pair& value, int) { value.left.value = 1; }
void update(Pair& value, char) { value.$1.value = 2; }

static void walk(Pair& value, bool again) {
    if (again) walk(value, false);
    else update(value, 'r');
}
void chain(Pair& value) { walk(value, true); }

static auto field_view(const Pair& value) -> View {
    const auto& token = value.$2;
    auto view = token.borrow();
    auto copy = view;
    return copy;
}
auto selected_view(const Pair& value) -> View { return field_view(value); }
CPP
}
printf '%s\n' 'export module effect.consumer;' >"$test_root/lib.cppm"
cat >"$test_root/ordinary.cpp" <<'CPP'
import effect.model;

void ordinary(Pair& value) { value.right.value = 3; }
auto ordinary_view(const Pair& value) -> View { return value.left.borrow(); }
auto ordinary_reference(Pair& value) -> int& {
    [[unsafe]] { return value.slots[0].value; }
}
auto ordinary_pointer(Pair& value) -> int* {
    [[unsafe]] { return &value.slots[0].value; }
}
CPP
cat >"$test_root/probe.cpp" <<'CPP'
import effect.model;

void ordinary(Pair&);
auto ordinary_view(const Pair&) -> View;
auto ordinary_reference(Pair&) -> int&;
auto ordinary_pointer(Pair&) -> int*;

static void local(Pair& value) {
    if (false) value.left.value = 4;
    value.right.value = 4;
}

template<bool Left>
void template_effect(Pair& value) {
    if constexpr (Left) value.left.value = 5;
    else value.right.value = 6;
}

template<unsigned Index>
auto slot_view(const Pair& pair) -> View {
    [[unsafe]] { return pair.slots[Index].borrow(); }
}

static auto recursive_view(const Pair& pair, bool repeat) -> View {
    if (repeat) return recursive_view(pair, false);
    return ordinary_view(pair);
}

static auto identity_view(View view) -> View { return view; }

static auto nested_view(const Pair& pair) -> View {
    auto first = ordinary_view(pair);
    return identity_view(first);
}

static auto nested_declared_view(const Pair& pair) -> View {
    return declared_view(ordinary_view(pair));
}

static auto pointer_view(const Pair* pair) -> View {
    [[unsafe]] { return pair->left.borrow(); }
}

static void change_other_slot(Pair& pair) {
    [[unsafe]] { pair.slots[2].value = 19; }
}

int disjoint_overload() {
    Pair value;
    auto view = value.right.borrow();
    update(value, 0);
    return view.value;
}

int imported_effect() {
    Pair value;
    auto view = value.left.borrow();
    update(value, 'r');
    return view.value; // changed: safety: use of a potentially invalidated borrow
}

int recursive_effect() {
    Pair value;
    auto view = value.left.borrow();
    chain(value);
    return view.value; // changed: safety: use of a potentially invalidated borrow
}

int local_and_ordinary() {
    Pair value;
    auto view = value.left.borrow();
    ordinary(value);
    local(value);
    template_effect<false>(value);
    return view.value;
}

int projected_returns() {
    Pair value;
    auto direct = slot_view<0>(value);
    change_other_slot(value);
    int a = direct.value;
    auto forwarded = recursive_view(value, true);
    auto nested = nested_view(value);
    auto declared = nested_declared_view(value);
    auto through_pointer = pointer_view(&value);
    ordinary(value);
    return a + forwarded.value + nested.value + declared.value + through_pointer.value;
}

int changed_return_borrow() {
    Pair value;
    auto view = selected_view(value);
    ordinary(value);
    return view.value; // changed: safety: use of a potentially invalidated borrow
}

int native_reference_projection() {
    Pair value;
    auto& item = ordinary_reference(value);
    change_other_slot(value);
    unavailable(value);
    return item;
}

struct Block {
    int coefficients[64];
};

struct Component {
    Block block;
    auto coefficients() & [[clang::lifetimebound]] -> Block& { return block; }
};

static int advance(Block& block) {
    [[unsafe]] { return ++block.coefficients[0]; }
}

int assign_through_native_reference(Component& component, bool clear) {
    auto& block = component.coefficients();
    if (clear) block = Block{};
    return advance(block);
}
CPP

build() {
  "$lito_cli" -C "$test_root" --no-config build --offline --profile ci \
    --build-dir "$test_root/$1" --no-timing -j 4 >"$test_root/$1.log" 2>&1
}
require_pass() {
  if ! build "$1"; then
    cat "$test_root/$1.log"
    exit 1
  fi
}
diagnoses() {
  if build "$1"; then
    cat "$test_root/$1.log"
    exit 1
  fi
  sed -nE 's/^.*\/probe\.cpp:([0-9]+):[0-9]+: error: (.*)$/\1 \2/p' "$test_root/$1.log" |
    sort -n >"$test_root/$1.diagnostics"
}

write_model right left
require_pass incremental
touch "$test_root/warm-start"
require_pass incremental
if find "$test_root/incremental/safety-effects" -type f ! -name build.lock \
    -newer "$test_root/warm-start" | rg -q .; then
  printf '%s\n' 'unchanged build rewrote the safety effect cache'
  exit 1
fi
index=$(printf '%s\n' "$test_root"/incremental/safety-effects/index-*.json)
cp "$index" "$test_root/good-index.json"
recipes=("$test_root"/incremental/safety-effects/tu-*.json)
recipe=${recipes[0]}
cp "$recipe" "$test_root/good-recipe.json"
sed -E 's/("version":"lito-safety-effects-v)[0-9]+"/\12"/' \
  "$test_root/good-index.json" >"$index"
sed -E 's/("version":"lito-safety-recipes-v)[0-9]+"/\12"/' \
  "$test_root/good-recipe.json" >"$recipe"
if cmp -s "$test_root/good-index.json" "$index" ||
   cmp -s "$test_root/good-recipe.json" "$recipe"; then
  printf '%s\n' 'could not prepare an older safety cache schema'
  exit 1
fi
require_pass incremental
cmp "$test_root/good-index.json" "$index"
cmp "$test_root/good-recipe.json" "$recipe"

printf '%s\n' 'invalid cache content' >"$index"
require_pass incremental
cmp "$test_root/good-index.json" "$index"

write_model left right
diagnoses incremental
diagnoses clean
awk -F '// changed: ' 'NF > 1 { print NR, $2 }' "$test_root/probe.cpp" >"$test_root/expected"
diff -u "$test_root/expected" "$test_root/incremental.diagnostics"
diff -u "$test_root/clean.diagnostics" "$test_root/incremental.diagnostics"

write_model right left
require_pass incremental
cat >>"$test_root/probe.cpp" <<'CPP'

int invalidated_by_definitions() {
    Pair value;
    auto from_local = value.right.borrow();
    local(value);
    int a = from_local.value; // final: safety: use of a potentially invalidated borrow
    auto from_ordinary = value.right.borrow();
    ordinary(value);
    int b = from_ordinary.value; // final: safety: use of a potentially invalidated borrow
    auto from_module = value.right.borrow();
    update(value, 'r');
    return a + b + from_module.value; // final: safety: use of a potentially invalidated borrow
}

int missing_effect() {
    Pair value;
    auto view = value.left.borrow();
    unavailable(value);
    return view.value; // final: safety: use of a potentially invalidated borrow
}

int indirect_effect(void (*callback)(Pair&)) {
    Pair value;
    auto view = value.left.borrow();
    [[unsafe]] { callback(value); }
    return view.value; // final: safety: use of a potentially invalidated borrow
}

int indirect_receiver(void (Token::*callback)()) {
    Pair value;
    auto view = value.left.borrow();
    [[unsafe]] { (value.left.*callback)(); }
    return view.value; // final: safety: use of a potentially invalidated borrow
}

int projected_return_is_invalidated() {
    Pair value;
    auto view = selected_view(value);
    update(value, 0);
    return view.value; // final: safety: use of a potentially invalidated borrow
}

int nested_return_is_invalidated() {
    Pair value;
    auto view = nested_view(value);
    update(value, 0);
    return view.value; // final: safety: use of a potentially invalidated borrow
}

int native_source_goes_out_of_scope() {
    int* pointer = nullptr;
    {
        Pair value;
        pointer = ordinary_pointer(value);
    }
    [[unsafe]] {
        return *pointer; // final: safety: use of a potentially invalidated borrow
    }
}

int& native_reference_cannot_escape_after_assignment() {
    Pair value;
    auto& item = ordinary_reference(value);
    item = 1;
    return item; // final: safety: returning a borrow of a local object
}

struct [[safety::borrowed]] PointerView {
    const int* pointer;
};

struct Slot {
    int value;
    PointerView borrow() const [[clang::lifetimebound]] { return {&value}; }
};

PointerView view_replaced_through_reference(const Slot& caller) {
    auto view = caller.borrow();
    auto& alias = view;
    Slot local{1};
    alias = local.borrow();
    return alias; // final: safety: returning a borrow of a local object
}

static auto branch_view(const Pair& value, bool left) -> View {
    auto view = value.right.borrow();
    const auto& alias = view;
    if (left) view = value.left.borrow();
    return alias;
}

int branch_return_is_invalidated(bool left) {
    Pair value;
    auto view = branch_view(value, left);
    update(value, 0);
    return view.value; // final: safety: use of a potentially invalidated borrow
}

static auto incomplete_view(const Pair& value, bool left) -> View {
    if (left) return value.left.borrow();
    return unavailable_view(value);
}

int missing_return_summary(bool left) {
    Pair value;
    auto view = incomplete_view(value, left);
    ordinary(value);
    return view.value; // final: safety: use of a potentially invalidated borrow
}
CPP
diagnoses incremental
awk -F '// final: ' 'NF > 1 { print NR, $2 }' "$test_root/probe.cpp" >"$test_root/expected"
diff -u "$test_root/expected" "$test_root/incremental.diagnostics"
printf '%s\n' 'safety function effects CLI checks passed'
