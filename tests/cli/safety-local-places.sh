#!/usr/bin/env bash
set -euo pipefail

lito_cli=${1:?usage: safety-local-places.sh /path/to/lito}
case "$lito_cli" in
  /*) ;;
  *) lito_cli="$PWD/$lito_cli" ;;
esac
workspace=$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)
test_parent=${TMPDIR:-"$workspace/tmp"}
mkdir -p "$test_parent"
test_root=$(mktemp -d "$test_parent/lito-safety-local-places.XXXXXX")
trap 'rm -rf -- "$test_root"' EXIT
mkdir -p "$test_root/model"

cat >"$test_root/lito.toml" <<'TOML'
[package]
name = "safety-consumer"
version = "0.1.0"
[lib]
name = "safety-consumer"
module = "safety.consumer"
archive = "safety-consumer"
sources = ["lib.cppm", "probe.cpp"]
[dependencies.safety-model]
path = "model"
[profile.ci]
inherits = "debug"
safety = true
TOML
cat >"$test_root/model/lito.toml" <<'TOML'
[package]
name = "safety-model"
version = "0.1.0"
[lib]
name = "safety-model"
module = "safety.model"
archive = "safety-model"
sources = ["model.cppm", "model.cpp"]
TOML
cat >"$test_root/model/model.cppm" <<'CPP'
export module safety.model;

export struct [[safety::borrowed]] View {
    int value;
};

export struct [[safety::owner]] Token {
    int value = 1;
    Token() = default;
    Token(Token&&) = default;
    Token& operator=(Token&&) = default;
    auto borrow() const [[clang::lifetimebound]] -> View { return View{value}; }
    void touch() { value = 2; }
    int read() const { return value; }
};

export struct Pair { Token left; Token right; };
export void consume(Token& source [[safety::consumes]]);
export void inspect(const Pair&) {}
CPP
cat >"$test_root/model/model.cpp" <<'CPP'
module safety.model;

void consume(Token& source) {
    Token destination(static_cast<Token&&>(source));
}
CPP
printf '%s\n' 'export module safety.consumer;' >"$test_root/lib.cppm"
cat >"$test_root/probe.cpp" <<'CPP'
import safety.model;

int disjoint() {
    Pair value;
    auto view = value.right.borrow();
    consume(value.left);
    value.left = Token{};
    return value.left.read() + view.value;
}

int array_elements() {
    Token values[2];
    auto& alias = values;
    [[unsafe]] {
        consume(alias[0]);
        int untouched = values[1].read();
        values[0] = Token{};
        return untouched + values[0].read();
    }
}

int loop_restore(int count) {
    Pair value;
    while (count-- > 0) {
        consume(value.left);
        value.left = Token{};
    }
    return value.left.read();
}
CPP
build() {
  "$lito_cli" -C "$test_root" --no-config build --offline --profile ci \
    --build-dir "$test_root/build" --no-timing -j 2 >"$test_root/build.log" 2>&1
}
if ! build; then
  cat "$test_root/build.log"
  exit 1
fi

cat >"$test_root/probe.cpp" <<'CPP'
import safety.model;

void partial_move() {
    Pair value;
    consume(value.left);
    inspect(value); // expect: safety: use of a moved owner
}

int possible_move(bool condition) {
    Pair value;
    if (condition) consume(value.left);
    return value.left.read(); // expect: safety: use of a possibly moved owner
}

int unknown_index(unsigned i) {
    Token values[2];
    [[unsafe]] {
        consume(values[0]);
        values[i] = Token{};
        return values[i].read(); // expect: safety: use of a possibly moved owner
    }
}

int live_borrow() {
    Pair value;
    auto view = value.left.borrow();
    consume(value.left); // expect: safety: cannot move an owner while a borrow is still live
    return view.value;
}

int old_borrow() {
    Pair value;
    auto old = value.left.borrow();
    value.left = Token{};
    auto fresh = value.left.borrow();
    return old.value + fresh.value; // expect: safety: use of a potentially invalidated borrow
}

int aliased_members() {
    struct Fields { Token& left; Token& right; };
    Token token;
    Fields fields{token, token};
    auto view = fields.left.borrow();
    fields.right.touch();
    return view.value; // expect: safety: use of a potentially invalidated borrow
}
CPP
if build; then
  cat "$test_root/build.log"
  exit 1
fi
awk -F '// expect: ' 'NF > 1 {print NR, $2}' "$test_root/probe.cpp" >"$test_root/expected"
sed -nE 's/^.*\/probe\.cpp:([0-9]+):[0-9]+: error: (.*)$/\1 \2/p' "$test_root/build.log" |
  sort -n >"$test_root/actual"
if ! diff -u "$test_root/expected" "$test_root/actual"; then
  cat "$test_root/build.log"
  exit 1
fi
printf '%s\n' 'safety local places CLI checks passed'
