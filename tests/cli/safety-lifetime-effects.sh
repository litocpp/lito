#!/usr/bin/env bash
set -euo pipefail

lito_cli=${1:?usage: safety-lifetime-effects.sh /path/to/lito}
case "$lito_cli" in
  /*) ;;
  *) lito_cli="$PWD/$lito_cli" ;;
esac
workspace=$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)
test_parent=${TMPDIR:-"$workspace/tmp"}
mkdir -p "$test_parent"
test_root=$(mktemp -d "$test_parent/lito-safety-lifetime-effects.XXXXXX")
trap 'rm -rf -- "$test_root"' EXIT

cat >"$test_root/lito.toml" <<'TOML'
[package]
name = "safety-lifetime-effects"
version = "0.1.0"
standard = "c++23"
[lib]
name = "safety-lifetime-effects"
module = "lifetime.effects"
archive = "lifetime-effects"
sources = ["model.cppm", "model.cpp", "ordinary.cpp", "probe.cpp"]
[profile.ci]
inherits = "debug"
safety = true
exceptions = true
TOML
cat >"$test_root/model.cppm" <<'CPP'
export module lifetime.effects;

export struct Payload {
    int value;
    explicit Payload(int n): value(n) { if (n < 0) throw n; }
};

export struct Pair { Payload values[2] { Payload(0), Payload(0) }; };
export void place(void*, int);
export void begin(Payload*, int);
export void replace(Payload*, Payload*);
export void retire(Payload*);
export void retire_both(Payload*, Payload*);
export void retire_if(Payload*, bool);
export void retire_left(Pair&);
export void retire_or_throw(int*, bool);
export void update(Payload*);
CPP
cat >"$test_root/model.cpp" <<'CPP'
module;
#include <memory>
#include <new>
module lifetime.effects;

void place(void* storage, int value) { [[unsafe]] { new (storage) Payload(value); } }
void begin(Payload* object, int value) { std::construct_at(object, value); }
void replace(Payload* old, Payload* fresh) {
    std::destroy_at(old);
    std::construct_at(fresh, 3);
}
void retire(Payload* object) { std::destroy_at(object); }
void retire_both(Payload* first, Payload* second) {
    std::destroy_at(first);
    std::destroy_at(second);
}
void retire_if(Payload* object, bool condition) {
    if (condition) std::destroy_at(object);
}
void retire_left(Pair& objects) { [[unsafe]] { std::destroy_at(&objects.values[0]); } }
void retire_or_throw(int* value, bool fail) {
    if (fail) throw 1;
    using Int = int;
    [[unsafe]] { value->~Int(); }
}
CPP
write_update() {
  printf 'void update(Payload* object) { %s(object%s); }\n' "$1" "$2" >>"$test_root/model.cpp"
}
cp "$test_root/model.cpp" "$test_root/model-prefix.cpp"
write_update begin ', 4'
cat >"$test_root/ordinary.cpp" <<'CPP'
import lifetime.effects;
void retire_indirect(Payload* object) { retire(object); }
CPP
cat >"$test_root/probe.cpp" <<'CPP'
#include <memory>
import lifetime.effects;

void retire_indirect(Payload*);

static void start_local(Payload* object) { begin(object, 1); }

int replacement() {
    alignas(Payload) unsigned char storage[sizeof(Payload)];
    [[unsafe]] {
        auto* object = reinterpret_cast<Payload*>(storage);
        start_local(object);
        replace(object, object);
        return object->value;
    }
}

int placement() {
    alignas(Payload) unsigned char storage[sizeof(Payload)];
    [[unsafe]] {
        place(storage, 3);
        return reinterpret_cast<Payload*>(storage)->value;
    }
}

int independent() {
    Pair pair;
    retire_left(pair);
    [[unsafe]] { return pair.values[1].value; }
}

int early_throw_preserves_object(bool fail) {
    int value = 1;
    try { retire_or_throw(&value, fail); }
    catch (...) { return value; }
    return 0;
}

int changes_with_provider() {
    Payload value(2);
    update(&value);
    return value.value; // incremental: safety: access outside the lifetime of an object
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
  awk -F "// $2: " 'NF > 1 { print NR, $2 }' "$test_root/probe.cpp" >"$test_root/expected"
  sed -nE 's/^.*\/probe\.cpp:([0-9]+):[0-9]+: error: (.*)$/\1 \2/p' "$test_root/$1.log" |
    sort -n >"$test_root/actual"
  if ! diff -u "$test_root/expected" "$test_root/actual"; then
    cat "$test_root/$1.log"
    exit 1
  fi
}
require_pass incremental
cp "$test_root/model-prefix.cpp" "$test_root/model.cpp"
write_update retire ''
require_diagnostics incremental incremental
require_diagnostics clean incremental
cp "$test_root/model-prefix.cpp" "$test_root/model.cpp"
write_update begin ', 4'

cat >>"$test_root/probe.cpp" <<'CPP'

int use_after_retire() {
    Payload value(1);
    retire_indirect(&value);
    return value.value; // expected: safety: access outside the lifetime of an object
}

int perhaps_retired(bool condition) {
    Payload value(1);
    retire_if(&value, condition);
    return value.value; // expected: safety: access outside the lifetime of an object
}

int use_after_retiring_field() {
    Pair pair;
    retire_left(pair);
    [[unsafe]] { return pair.values[0].value; } // expected: safety: access outside the lifetime of an object
}

void two_destructions() {
    Payload value(1);
    retire_both(&value, &value); // expected: safety: access outside the lifetime of an object
}

int init_failed() {
    Payload value(1);
    try {
        begin(&value, -1);
    } catch (...) {
        return value.value; // expected: safety: access outside the lifetime of an object
    }
    return 0;
}

int placement_failed() {
    Payload value(1);
    try {
        place(&value, -1);
    } catch (...) {
        return value.value; // expected: safety: access outside the lifetime of an object
    }
    return 0;
}
CPP
require_diagnostics incremental expected
printf '%s\n' 'safety lifetime effects CLI checks passed'
