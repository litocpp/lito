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
export struct Pair { Token left; Token right; };
export void update(Pair&, int);
export void update(Pair&, char);
export void chain(Pair&);
export void unavailable(Pair&);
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
CPP
}
printf '%s\n' 'export module effect.consumer;' >"$test_root/lib.cppm"
cat >"$test_root/ordinary.cpp" <<'CPP'
import effect.model;

void ordinary(Pair& value) { value.right.value = 3; }
CPP
cat >"$test_root/probe.cpp" <<'CPP'
import effect.model;

void ordinary(Pair&);

static void local(Pair& value) {
    if (false) value.left.value = 4;
    value.right.value = 4;
}

template<bool Left>
void template_effect(Pair& value) {
    if constexpr (Left) value.left.value = 5;
    else value.right.value = 6;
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

write_model right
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
printf '%s\n' 'invalid cache content' >"$index"
require_pass incremental
cmp "$test_root/good-index.json" "$index"

write_model left
diagnoses incremental
diagnoses clean
awk -F '// changed: ' 'NF > 1 { print NR, $2 }' "$test_root/probe.cpp" >"$test_root/expected"
diff -u "$test_root/expected" "$test_root/incremental.diagnostics"
diff -u "$test_root/clean.diagnostics" "$test_root/incremental.diagnostics"

write_model right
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
CPP
diagnoses incremental
awk -F '// final: ' 'NF > 1 { print NR, $2 }' "$test_root/probe.cpp" >"$test_root/expected"
diff -u "$test_root/expected" "$test_root/incremental.diagnostics"
printf '%s\n' 'safety function effects CLI checks passed'
