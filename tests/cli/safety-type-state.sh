#!/usr/bin/env bash
set -euo pipefail

lito_cli=${1:?usage: safety-type-state.sh /path/to/lito [path/to/rstd]}
case "$lito_cli" in
  /*) ;;
  *) lito_cli="$PWD/$lito_cli" ;;
esac
workspace=$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)
rstd_dir=${2:-"$workspace/rstd"}
scratch=${TMPDIR:-"$workspace/tmp"}
mkdir -p "$scratch"
test_root=$(mktemp -d "$scratch/lito-safety-type-state.XXXXXX")
trap 'rm -rf -- "$test_root"' EXIT
rstd_alloc=$(python3 -c 'import os, sys; print(os.path.relpath(sys.argv[1], sys.argv[2]))' \
  "$rstd_dir/src/alloc" "$test_root")

cat >"$test_root/lito.toml" <<TOML
[package]
name = "type-state-probe"
version = "0.1.0"
standard = "c++23"

[lib]
name = "type-state-probe"
module = "type.state.probe"
archive = "type-state-probe"
sources = ["lib.cppm", "probe.cpp"]

[dependencies.rstd-alloc]
path = "$rstd_alloc"

[profile.ci]
inherits = "debug"
safety = true
exceptions = true
TOML

printf '%s\n' 'export module type.state.probe;' >"$test_root/lib.cppm"
cat >"$test_root/probe.cpp" <<'CPP'
#include <variant>
import rstd.alloc;
import rstd.core;
using namespace rstd::prelude;

struct Left { int tag; int count; };
struct Right { const int discriminant; float ratio; };
struct TrivialRight { int discriminant; float ratio; };
union Payload { Left left; Right right; TrivialRight trivial; };
struct Throwing { Throwing(int); };

int common_sequence() {
    Payload payload{.left = {1, 2}};
    return payload.right.discriminant + payload.trivial.discriminant;
}

int union_rebind(int replacement) {
    Payload payload{.left = {1, 2}};
    int& before = payload.left.count;
    before += 1;
    payload.trivial.discriminant = replacement;
    payload.trivial.ratio = 2.0f;
    return payload.trivial.discriminant;
}

long fresh_variant_reference() {
    std::variant<int, long> payload;
    auto& before = std::get<0>(payload);
    const auto first = before;
    payload.emplace<1>(4L);
    auto& after = std::get<long>(payload);
    return first + after;
}

long guarded_variant(bool choose) {
    std::variant<int, long> payload;
    if (choose) payload.emplace<1>(4L);
    if (std::holds_alternative<long>(payload)) return std::get<1>(payload);
    return std::get<0>(payload);
}

int guard_after_throw() {
    std::variant<int, Throwing> payload;
    try {
        payload.emplace<1>(2);
    } catch (...) {
        if (!payload.valueless_by_exception()) return std::get<int>(payload);
    }
    return 0;
}

int non_growing_push() {
    auto vector = alloc::vec::Vec<u8>::with_capacity(usize(2));
    vector.push(u8(1));
    auto old = vector.as_slice();
    vector.push(u8(2));
    return old[usize(0)].to_primitive();
}

int shared_non_growing_push() {
    auto vector = alloc::vec::Vec<u8>::with_capacity(usize(2));
    vector.push(u8(1));
    auto old = vector.deref();
    vector.push(u8(2));
    return old[usize(0)].to_primitive();
}

int rebinding_vec_view() {
    auto vector = alloc::vec::Vec<u8>::make();
    vector.push(u8(1));
    auto view = vector.as_slice();
    vector.reserve(usize(4096));
    view = vector.as_slice();
    return view[usize(0)].to_primitive();
}

struct State { alloc::vec::Vec<u8> bytes; int status; };
void change_status(State& state) { state.status = 4; }

int independent_effect() {
    State state{alloc::vec::Vec<u8>::with_capacity(usize(2)), 0};
    state.bytes.push(u8(1));
    auto view = state.bytes.as_slice();
    change_status(state);
    state.bytes.push(u8(2));
    return view[usize(0)].to_primitive();
}
CPP

build() {
  "$lito_cli" -C "$test_root" --no-config build --offline --profile ci \
    --build-dir "$test_root/build" --no-timing -j 8 >"$test_root/build.log" 2>&1
}

if ! build; then
  cat "$test_root/build.log"
  exit 1
fi

cat >>"$test_root/probe.cpp" <<'CPP'

float inactive_union() {
    Payload payload{.left = {1, 2}};
    return payload.right.ratio; // expect: safety: access to a possibly inactive payload
}

float union_old_reference() {
    Payload payload{.left = {1, 2}};
    auto& old = payload.left.count;
    payload.trivial.discriminant = 3;
    return old; // expect: safety: use of a potentially invalidated borrow
}

long variant_old_reference() {
    std::variant<int, long> payload;
    auto& old = std::get<0>(payload);
    payload.emplace<1>(3L);
    return old; // expect: safety: use of a potentially invalidated borrow
}

long variant_inactive_member() {
    std::variant<int, long> payload;
    payload.emplace<1>(3L);
    return std::get<int>(payload); // expect: safety: access to a possibly inactive payload
}

int variant_exceptional_member() {
    std::variant<int, Throwing> payload;
    try {
        payload.emplace<1>(2);
    } catch (...) {
        return std::get<0>(payload); // expect: safety: access to a possibly inactive payload
    }
    return 0;
}

void opaque_change(alloc::vec::Vec<u8>&);

int forgotten_capacity() {
    auto vector = alloc::vec::Vec<u8>::with_capacity(usize(5));
    vector.push(u8(1));
    opaque_change(vector);
    auto view = vector.as_slice();
    vector.push(u8(2));
    return view[usize(0)].to_primitive(); // expect: safety: use of a potentially invalidated borrow
}

int growing_vec() {
    auto vector = alloc::vec::Vec<u8>::with_capacity(usize(1));
    vector.push(u8(1));
    auto view = vector.as_slice();
    vector.reserve(usize(4096));
    return view[usize(0)].to_primitive(); // expect: safety: use of a potentially invalidated borrow
}

int shared_growth() {
    auto vector = alloc::vec::Vec<u8>::with_capacity(usize(1));
    vector.push(u8(1));
    auto view = vector.deref();
    vector.reserve(usize(4096)); // expect: safety: access conflicts with a live borrow
    return view[usize(0)].to_primitive(); // expect: safety: use of a potentially invalidated borrow
}
CPP

if build; then
  cat "$test_root/build.log"
  exit 1
fi

awk -F '// expect: ' 'NF > 1 { print NR, $2 }' "$test_root/probe.cpp" >"$test_root/expected"
sed -nE 's/^.*\/probe\.cpp:([0-9]+):[0-9]+: error: (.*)$/\1 \2/p' "$test_root/build.log" |
  sort -n >"$test_root/diagnostics"
if ! diff -u "$test_root/expected" "$test_root/diagnostics"; then
  cat "$test_root/build.log"
  exit 1
fi
printf '%s\n' 'safety type-state CLI checks passed'
