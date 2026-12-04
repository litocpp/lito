#!/usr/bin/env bash
set -euo pipefail

lito_cli=${1:?usage: safety-object-lifetime.sh /path/to/lito [rstd source]}
case "$lito_cli" in
  /*) ;;
  *) lito_cli="$PWD/$lito_cli" ;;
esac
workspace=$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)
rstd_source=$(cd "${2:-"$workspace/rstd"}" && pwd)
test_parent=${TMPDIR:-"$workspace/tmp"}
mkdir -p "$test_parent"
test_root=$(mktemp -d "$test_parent/lito-safety-object-lifetime.XXXXXX")
trap 'rm -rf -- "$test_root"' EXIT
ln -s "$rstd_source" "$test_root/rstd"

cat >"$test_root/lito.toml" <<'TOML'
[package]
name = "safety-object-lifetime"
version = "0.1.0"
standard = "c++23"
[lib]
name = "safety-object-lifetime"
module = "lifetime.probe"
archive = "lifetime"
sources = ["lib.cppm", "probe.cpp"]
[dependencies.rstd-core]
path = "rstd/src/core"
[profile.ci]
inherits = "debug"
safety = true
exceptions = true
TOML
printf '%s\n' 'export module lifetime.probe;' >"$test_root/lib.cppm"
cat >"$test_root/probe.cpp" <<'CPP'
#include <bit>
#include <cstddef>
#include <cstring>
#include <memory>
#include <new>

import rstd.core;

using rstd::mem::MaybeUninit;

struct Payload {
    int value;
    explicit Payload(int n): value(n) {}
    ~Payload() {}
};

struct Throws {
    int value;
    explicit Throws(int n): value(n) {}
    Throws(Throws&& other): value(other.value) {
        if (value < 0) throw value;
    }
};

int rebuild() {
    alignas(Payload) std::byte storage[sizeof(Payload)] {};
    [[unsafe]] {
        auto* old = new (storage) Payload(1);
        std::destroy_at(old);
        auto* fresh = std::construct_at(old, 2);
        return std::launder(old)->value + fresh->value;
    }
}

int disjoint_payloads() {
    alignas(Payload) std::byte storage[2 * sizeof(Payload)] {};
    [[unsafe]] {
        auto* first = new (storage) Payload(1);
        auto* second = new (storage + sizeof(Payload)) Payload(2);
        std::destroy_at(first);
        return second->value;
    }
}

int copied_bytes() {
    alignas(int) unsigned char storage[sizeof(int)];
    int source = 3;
    [[unsafe]] {
        std::memcpy(storage, &source, sizeof(source));
        return *reinterpret_cast<int*>(storage);
    }
}

int implicit_scalar() {
    alignas(int) unsigned char storage[sizeof(int)];
    [[unsafe]] {
        auto* pointer = reinterpret_cast<int*>(storage);
        *pointer = 7;
        return *pointer;
    }
}

#if defined(__cpp_lib_start_lifetime_as)
unsigned start_lifetime() {
    alignas(unsigned) std::byte storage[sizeof(unsigned)] {};
    [[unsafe]] {
        return *std::start_lifetime_as<unsigned>(storage);
    }
}
#endif

int maybe_uninit_slot() {
    auto slot = MaybeUninit<int>::uninit();
    [[unsafe]] {
        slot.write(7);
        slot.assume_init_drop();
        slot.write(8);
        return slot.assume_init_ref();
    }
}

void write_slot(MaybeUninit<int>& slot, int value) { slot.write(static_cast<int&&>(value)); }

void drop_slot(MaybeUninit<int>& slot) {
    [[unsafe]] { slot.assume_init_drop(); }
}

int summarized_slot_write() {
    MaybeUninit<int> slot;
    write_slot(slot, 7);
    [[unsafe]] { return slot.assume_init_ref(); }
}

int extended_temporary() {
    const auto& value = Payload(9);
    return value.value;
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

int unconstructed() {
    alignas(Payload) std::byte storage[sizeof(Payload)] {};
    [[unsafe]] {
        auto* pointer = reinterpret_cast<Payload*>(storage);
        return pointer->value; // expect: safety: access outside the lifetime of an object
    }
}

int bad_alignment() {
    alignas(Payload) std::byte storage[sizeof(Payload) + 1] {};
    [[unsafe]] {
        new (storage + 1) Payload(2); // expect: safety: storage does not fit the object
    }
    return 0;
}

int invalid_launder() {
    int value = 0;
    [[unsafe]] {
        std::launder(reinterpret_cast<float*>(&value)); // expect: safety: launder requires a live object of the requested type
    }
    return 0;
}

int read_bits_without_source() {
    alignas(int) std::byte storage[sizeof(int)];
    [[unsafe]] {
        return std::bit_cast<unsigned>(*reinterpret_cast<int*>(storage)); // expect: safety: access outside the lifetime of an object
    }
}

int empty_slot() {
    auto slot = MaybeUninit<int>::zeroed();
    [[unsafe]] {
        return slot.assume_init_ref(); // expect: safety: access outside the lifetime of an object
    }
}

int summarized_slot_drop() {
    MaybeUninit<int> slot;
    write_slot(slot, 7);
    drop_slot(slot);
    [[unsafe]] {
        return slot.assume_init_ref(); // expect: safety: access outside the lifetime of an object
    }
}

int old_slot_reference() {
    MaybeUninit<int> slot;
    [[unsafe]] {
        const auto& previous = slot.write(1);
        slot.assume_init_drop();
        slot.write(2);
        return previous; // expect: safety: access outside the lifetime of an object
    }
}

int write_failed() {
    MaybeUninit<Throws> slot;
    try {
        slot.write(Throws(-1));
    } catch (...) {
        [[unsafe]] {
            return slot.assume_init_ref().value; // expect: safety: access outside the lifetime of an object
        }
    }
    return 0;
}

int placement_failed() {
    alignas(Throws) std::byte storage[sizeof(Throws)] {};
    Throws source(-1);
    try {
        [[unsafe]] { new (storage) Throws(static_cast<Throws&&>(source)); }
    } catch (...) {
        [[unsafe]] {
            return reinterpret_cast<Throws*>(storage)->value; // expect: safety: access outside the lifetime of an object
        }
    }
    return 0;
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
printf '%s\n' 'safety object lifetime CLI checks passed'
