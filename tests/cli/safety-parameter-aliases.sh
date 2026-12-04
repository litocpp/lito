#!/usr/bin/env bash
set -euo pipefail

lito_cli=${1:?usage: safety-parameter-aliases.sh /path/to/lito}
case "$lito_cli" in
  /*) ;;
  *) lito_cli="$PWD/$lito_cli" ;;
esac
workspace=$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)
test_parent=${TMPDIR:-"$workspace/tmp"}
mkdir -p "$test_parent"
test_root=$(mktemp -d "$test_parent/lito-safety-parameter-aliases.XXXXXX")
trap 'rm -rf -- "$test_root"' EXIT

cat >"$test_root/lito.toml" <<'TOML'
[package]
name = "safety-parameter-aliases"
version = "0.1.0"
[lib]
name = "safety-parameter-aliases"
module = "safety.parameter_aliases"
archive = "safety-parameter-aliases"
sources = ["lib.cppm", "model.cpp", "ordinary.cpp", "probe.cpp"]
[profile.ci]
inherits = "debug"
safety = true
TOML

cat >"$test_root/lib.cppm" <<'CPP'
export module safety.parameter_aliases;

export struct [[safety::borrowed]] View { int value; };
export struct Token {
    int value = 1;
    auto borrow() const [[clang::lifetimebound]] -> View { return {value}; }
};
export struct Pair { Token left, right; };
export int forwarded(const Pair&, Pair&);
export int forwarded_borrow(const Pair&, Pair&);
export int declared_borrow(const Pair&, Pair&);
export int used_before_write(const Pair&, Pair&);
export void unavailable(Pair&);
CPP

write_model() {
  cat >"$test_root/model.cpp" <<CPP
module safety.parameter_aliases;

static void change(Pair& target) { target.$1.value = 2; }

static int inspect(const Pair& source, Pair& target) {
    auto view = source.right.borrow();
    change(target);
    return view.value;
}

static int wrapper(const Pair& source, Pair& target) { return inspect(source, target); }
int forwarded(const Pair& source, Pair& target) { return wrapper(source, target); }

static auto right_view(const Pair& source) -> View { return source.right.borrow(); }

static auto bound_view(const Pair& source [[clang::lifetimebound]]) -> View {
    return right_view(source);
}

int forwarded_borrow(const Pair& source, Pair& target) {
    auto view = right_view(source);
    auto copy = view;
    change(target);
    return copy.value;
}

int declared_borrow(const Pair& source, Pair& target) {
    auto view = bound_view(source);
    target.$1.value = 2;
    return view.value;
}

int used_before_write(const Pair& source, Pair& target) {
    auto view = source.right.borrow();
    int result = view.value;
    change(target);
    return result;
}
CPP
}

cat >"$test_root/ordinary.cpp" <<'CPP'
import safety.parameter_aliases;

int ordinary(const Token& source, Token& target) {
    auto view = source.borrow();
    target.value = 3;
    return view.value;
}
CPP

cat >"$test_root/probe.cpp" <<'CPP'
import safety.parameter_aliases;

int ordinary(const Token&, Token&);

int switched() {
    Pair pair;
    return forwarded(pair, pair); // changed: safety: arguments overlap where the callee requires disjoint storage
}

int switched_borrow_path() {
    Pair pair;
    return forwarded_borrow(pair, pair); // changed: safety: arguments overlap where the callee requires disjoint storage
}

int switched_annotated_borrow_path() {
    Pair pair;
    return declared_borrow(pair, pair); // changed: safety: arguments overlap where the callee requires disjoint storage
}

int separate() {
    Pair first, second;
    return forwarded(first, second);
}

int dead_borrow() {
    Pair pair;
    return used_before_write(pair, pair);
}

int missing_summary(const Pair& source, Pair& target) {
    auto view = source.right.borrow();
    unavailable(target);
    return view.value;
}

int no_alias_guarantee() {
    Pair pair;
    return missing_summary(pair, pair);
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
require_diagnostics() {
  if build "$1"; then
    cat "$test_root/$1.log"
    exit 1
  fi
  sed -nE 's/^.*\/probe\.cpp:([0-9]+):[0-9]+: error: (.*)$/\1 \2/p' "$test_root/$1.log" |
    sort -n >"$test_root/$1.diagnostics"
  awk -v tag="// $2: " 'index($0, tag) { print NR, substr($0, index($0, tag) + length(tag)) }' \
    "$test_root/probe.cpp" >"$test_root/expected"
  diff -u "$test_root/expected" "$test_root/$1.diagnostics"
}

write_model left
require_pass incremental
write_model right
require_diagnostics incremental changed
require_diagnostics clean changed
rg -q 'model\.cpp:[0-9]+:[0-9]+: note: conflicting operation in the callee is here' \
  "$test_root/incremental.log"

write_model left
cat >>"$test_root/probe.cpp" <<'CPP'

static int local(const Token& source, Token& target) {
    const int& view = source.value;
    target.value = 4;
    return view;
}

int separate_fields() {
    Pair pair;
    return ordinary(pair.left, pair.right) + local(pair.left, pair.right);
}

int native_borrow() {
    Token token;
    return local(token, token); // final: safety: arguments overlap where the callee requires disjoint storage
}

int ordinary_definition() {
    Token token;
    return ordinary(token, token); // final: safety: arguments overlap where the callee requires disjoint storage
}

int array_overlaps(unsigned index) {
    Token items[2];
    [[unsafe]] {
        return ordinary(items[index], items[0]); // final: safety: arguments may overlap where the callee requires disjoint storage
    }
}
CPP
require_diagnostics incremental final
printf '%s\n' 'safety parameter aliases CLI checks passed'
