#include <rstd/test/gtest.hpp>

import rstd;
import lito.test.support.safety;
import lito.test.support.project;

using namespace rstd::prelude;
using namespace rstd::literals;
using lito_test::ProjectFile;
using lito_test::SafetyBuild;

TEST_F(SafetyBuild, ChecksObjectLifetimeAndStorageReuse) {
    auto manifest = rstd_manifest(R"toml([package]
name = "safety-object-lifetime"
version = "0.1.0"
standard = "c++23"
[lib]
name = "safety-object-lifetime"
module = "lifetime.probe"
archive = "lifetime"
sources = ["lib.cppm", "probe.cpp"]
[dependencies.rstd-core]
path = '@RSTD_SOURCE@/src/core'
[profile.ci]
inherits = "debug"
safety = true
exceptions = true
)toml"_str);
    if (manifest.is_none()) GTEST_SKIP() << "rstd sources are unavailable (LITO_TEST_RSTD_SOURCE)";
    const ProjectFile files[] = {
        { "lib.cppm"_str, "export module lifetime.probe;\n"_str },
        { "lito.toml"_str, manifest->as_str() },
        { "probe.cpp"_str, R"cpp(#include <memory>
#include <new>
#include <string.h>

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
    alignas(Payload) rstd::byte storage[sizeof(Payload)] {};
    [[unsafe]] {
        auto* old = new (storage) Payload(1);
        rstd::destroy_at(old);
        auto* fresh = rstd::construct_at(old, 2);
        return rstd::launder(old)->value + fresh->value;
    }
}

int disjoint_payloads() {
    alignas(Payload) rstd::byte storage[2 * sizeof(Payload)] {};
    [[unsafe]] {
        auto* first = new (storage) Payload(1);
        auto* second = new (storage + sizeof(Payload)) Payload(2);
        rstd::destroy_at(first);
        return second->value;
    }
}

int copied_bytes() {
    alignas(int) unsigned char storage[sizeof(int)];
    int source = 3;
    [[unsafe]] {
        ::memcpy(storage, &source, sizeof(source));
        return *reinterpret_cast<int*>(storage);
    }
}

int copied_rstd_bytes() {
    alignas(int) rstd::byte storage[sizeof(int)];
    int source = 3;
    [[unsafe]] {
        rstd::mem::memcpy(storage, &source, rstd::usize(sizeof(source)));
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
    alignas(unsigned) rstd::byte storage[sizeof(unsigned)] {};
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
)cpp"_str },
    };
    ASSERT_TRUE(project(files));
    ASSERT_TRUE(passes());
    ASSERT_TRUE(append_probe(R"cpp(
int unconstructed() {
    alignas(Payload) rstd::byte storage[sizeof(Payload)] {};
    [[unsafe]] {
        auto* pointer = reinterpret_cast<Payload*>(storage);
        return pointer->value; // expect: safety: access outside the lifetime of an object
    }
}

int bad_alignment() {
    alignas(Payload) rstd::byte storage[sizeof(Payload) + 1] {};
    [[unsafe]] {
        new (storage + 1) Payload(2); // expect: safety: storage does not fit the object
    }
    return 0;
}

int invalid_launder() {
    int value = 0;
    [[unsafe]] {
        static_cast<void>(rstd::launder(reinterpret_cast<float*>(&value))); // expect: safety: launder requires a live object of the requested type
    }
    return 0;
}

void copy_dead_source() {
    alignas(int) rstd::byte storage[sizeof(int)];
    int destination = 0;
    [[unsafe]] {
        auto* source = new (storage) int(42);
        rstd::destroy_at(source);
        rstd::mem::memcpy(&destination, source, rstd::usize(sizeof(destination))); // expect: safety: access outside the lifetime of an object
    }
}

int read_bits_without_source() {
    alignas(int) rstd::byte storage[sizeof(int)];
    [[unsafe]] {
        return rstd::bit_cast<unsigned>(*reinterpret_cast<int*>(storage)); // expect: safety: access outside the lifetime of an object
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
    alignas(Throws) rstd::byte storage[sizeof(Throws)] {};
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
)cpp"_str));
    ASSERT_TRUE(diagnoses());
}

TEST_F(SafetyBuild, ChecksByteOperationsAndRepresentations) {
    auto manifest = rstd_manifest(R"toml([package]
name = "safety-byte-operations"
version = "0.1.0"
standard = "c++23"
[lib]
name = "safety-byte-operations"
module = "lifetime.probe"
archive = "lifetime"
sources = ["lib.cppm", "probe.cpp"]
[dependencies.rstd-core]
path = '@RSTD_SOURCE@/src/core'
[profile.ci]
inherits = "debug"
safety = true
exceptions = true
)toml"_str);
    if (manifest.is_none()) GTEST_SKIP() << "rstd sources are unavailable (LITO_TEST_RSTD_SOURCE)";
    const ProjectFile files[] = {
        { "lib.cppm"_str, "export module lifetime.probe;\n"_str },
        { "lito.toml"_str, manifest->as_str() },
        { "probe.cpp"_str, R"cpp(#include <bit>
#include <new>
#include <string.h>

import rstd.core;

namespace user {
void memset(int&, int, int) {}
}

unsigned numeric_cast(float value) {
    auto bits = std::bit_cast<unsigned>(value);
    return __builtin_bit_cast(unsigned, value) ^ bits;
}

using Lanes = int __attribute__((ext_vector_type(4)));
using Words = unsigned __attribute__((ext_vector_type(4)));
Words vector_cast(Lanes value) { return __builtin_bit_cast(Words, value); }

int initialized_bytes() {
    alignas(int) unsigned char storage[sizeof(int)];
    [[unsafe]] {
        auto* p = new (storage) int;
        ::memset(p, 0, sizeof(int));
        return *p;
    }
}

int filled_value() {
    alignas(int) unsigned char storage[sizeof(int)];
    [[unsafe]] {
        auto* p = new (storage) int;
        rstd::mem::fill(*p, rstd::u8(0));
        return *p;
    }
}

void ordinary_function(int& value) { user::memset(value, 0, 1); }
)cpp"_str },
    };
    ASSERT_TRUE(project(files));
    ASSERT_TRUE(passes());
    ASSERT_TRUE(append_probe(R"cpp(
void unchecked_bytes(int& a, int& b) {
    ::memcpy(&a, &b, sizeof(a)); // expect: safety: unsafe function call requires an unsafe block
    __builtin_memmove(&a, &b, sizeof(a)); // expect: safety: unsafe function call requires an unsafe block
    ::memset(&a, 0, sizeof(a)); // expect: safety: unsafe function call requires an unsafe block
}

bool unchecked_bool(unsigned char value) {
    return __builtin_bit_cast(bool, value); // expect: safety: unchecked bit cast requires an unsafe block
}

bool standard_bool(unsigned char value) {
    return std::bit_cast<bool>(value); // expect: safety: unsafe function call requires an unsafe block
}

using Padded = int __attribute__((ext_vector_type(3)));
Words padded_cast(Padded value) {
    return __builtin_bit_cast(Words, value); // expect: safety: unchecked bit cast requires an unsafe block
}

int guarded(int* p) {
    if (p) return *p; // expect: safety: dereference requires an unsafe block
    return 0;
}

unsigned missing_source() {
    alignas(int) rstd::byte storage[sizeof(int)];
    [[unsafe]] {
        return rstd::mem::transmute<unsigned>(*reinterpret_cast<int*>(storage)); // expect: safety: access outside the lifetime of an object
    }
}

int partial_fill() {
    alignas(int) unsigned char storage[sizeof(int)];
    [[unsafe]] {
        auto* p = new (storage) int;
        __builtin_memset(p, 0, sizeof(int) - 1);
        return *p; // expect: safety: access outside the lifetime of an object
    }
}

void fill_too_far() {
    int n = 0;
    [[unsafe]] {
        rstd::mem::memset(&n, rstd::u8(0), rstd::usize(sizeof(n) + 1)); // expect: safety: storage does not fit the object
    }
}

void copy_from_short_buffer() {
    int value = 0;
    unsigned char data[sizeof(int) - 1] {};
    [[unsafe]] {
        __builtin_memcpy(&value, data, sizeof(value)); // expect: safety: storage does not fit the object
    }
}

int fill_after_destruction() {
    alignas(int) unsigned char storage[sizeof(int)];
    [[unsafe]] {
        auto* p = new (storage) int(1);
        rstd::destroy_at(p);
        ::memset(p, 0, sizeof(int));
        return *p; // expect: safety: access outside the lifetime of an object
    }
}

void fill_dead() {
    int n = 0;
    [[unsafe]] {
        rstd::destroy_at(&n);
        rstd::mem::fill(n, rstd::u8(0)); // expect: safety: access outside the lifetime of an object
    }
}
)cpp"_str));
    ASSERT_TRUE(diagnoses());
}
