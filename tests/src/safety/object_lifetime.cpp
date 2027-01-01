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
)cpp"_str));
    ASSERT_TRUE(diagnoses());
    ASSERT_TRUE(write_project("probe.cpp"_str, R"cpp(#include <new>
#include <string.h>
import rstd.core;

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

TEST_F(SafetyBuild, ChecksNativeMemoryEntriesWithoutBuiltinRecognition) {
    const ProjectFile files[] = {
        { "lito.toml"_str, R"toml([package]
name = "native-memory"
version = "0.1.0"
standard = "c++23"
[lib]
name = "native-memory"
module = "native.memory"
sources = ["lib.cppm", "probe.cpp"]
[usage]
options = ["-fno-builtin"]
[profile.ci]
inherits = "debug"
safety = true
)toml"_str },
        { "lib.cppm"_str, "export module native.memory;\n"_str },
        { "probe.cpp"_str, R"cpp(#include <cstring>
#include <memory>
#include <new>
namespace user {
void memcpy(void*, const void*, decltype(sizeof(0)));
}
void memcpy(int&, int, int);

void valid(int& x, int& y) {
    user::memcpy(&x, &y, sizeof(x));
    memcpy(x, 1, 2);
    [[unsafe]] {
        std::memmove(&x, &y, sizeof(x));
        __builtin___memcpy_chk(&x, &y, sizeof(x), sizeof(x));
        __builtin_memset_inline(&x, 0, sizeof(x));
    }
}
)cpp"_str },
    };
    ASSERT_TRUE(project(files));
    ASSERT_TRUE(passes());
    ASSERT_TRUE(append_probe(R"cpp(
extern "C" void* __memcpy_chk(void*, const void*, decltype(sizeof(0)), decltype(sizeof(0)));
void native(int& x, int& y) {
    __memcpy_chk(&x, &y, 1, 4); // expect: safety: unsafe function call requires an unsafe block
    using std::memcpy;
    memcpy(&x, &y, sizeof(x)); // expect: safety: unsafe function call requires an unsafe block
    (void)&std::memcpy; // expect: safety: taking an unsafe function address requires an unsafe block
    std::memmove(&x, &y, sizeof(x)); // expect: safety: unsafe function call requires an unsafe block
    ::memset(&x, 0, sizeof(x)); // expect: safety: unsafe function call requires an unsafe block
    __builtin_memcpy_inline(&x, &y, sizeof(x)); // expect: safety: unsafe function call requires an unsafe block
    __builtin___memcpy_chk(&x, &y, 1, 4); // expect: safety: unsafe function call requires an unsafe block
    __builtin___memmove_chk(&x, &y, 1, 4); // expect: safety: unsafe function call requires an unsafe block
    __builtin___memset_chk(&x, 0, 1, 4); // expect: safety: unsafe function call requires an unsafe block
    __builtin_bzero(&x, sizeof(x)); // expect: safety: unsafe function call requires an unsafe block
    __builtin_bcopy(&x, &y, sizeof(x)); // expect: safety: unsafe function call requires an unsafe block
    __builtin_mempcpy(&x, &y, sizeof(x)); // expect: safety: unsafe function call requires an unsafe block
}
)cpp"_str));
    ASSERT_TRUE(diagnoses());
    ASSERT_TRUE(write_project("probe.cpp"_str, R"cpp(#include <memory>
#include <new>

void ranges() {
    char src[1]{};
    int x = 1;
    [[unsafe]] {
        __builtin___memmove_chk(&x, src, sizeof(x), sizeof(x)); // expect: safety: storage does not fit the object
        __builtin___memset_chk(&x, 0, sizeof(x), 1); // expect: safety: storage does not fit the object
        __builtin_bzero(&x, sizeof(x) + 1); // expect: safety: storage does not fit the object
        std::destroy_at(&x);
        (void)__builtin_launder(&x); // expect: safety: launder requires a live object of the requested type
    }
}
)cpp"_str));
    ASSERT_TRUE(diagnoses());
}

TEST_F(SafetyBuild, ChecksLibraryOperationsAcrossModulesWithoutRstd) {
    const ProjectFile files[] = {
        { "lito.toml"_str, R"toml([package]
name = "library-operations"
version = "0.1.0"
standard = "c++23"
[lib]
name = "library-operations"
module = "library.operations"
sources = ["lib.cppm", "probe.cpp"]
[profile.ci]
inherits = "debug"
safety = true
)toml"_str },
        { "lib.cppm"_str, R"cpp(export module library.operations;
export namespace library {
struct [[clang::annotate("safety::count")]] Count {
    unsigned value;
    constexpr Count(unsigned n) : value(n > 256 ? 256 : n) {}
};
[[clang::annotate("safety::copy_bytes", 1, 0, 2)]]
void duplicate(const void* in, void* out, Count size);
[[clang::annotate("safety::fill_bytes", 1, 0)]]
void reset(unsigned size, void* out);
[[clang::annotate("safety::destroy")]] void end(int* value);

template<class Tag, class T>
struct [[clang::annotate("safety::slot", 1)]] Storage {
    alignas(T) unsigned char bytes[sizeof(T)];
    [[clang::annotate("safety::slot_write")]] T& put(T value);
    [[clang::annotate("safety::slot_read")]] T copy() const;
    [[clang::annotate("safety::slot_consume")]] void finish();
};
struct [[clang::annotate("safety::sequence")]] Buffer {
    [[clang::annotate("safety::sequence_capacity", 1)]] static Buffer create(int tag, Count count);
    [[clang::annotate("safety::sequence_borrow")]] const int& view() const [[clang::lifetimebound]];
    [[clang::annotate("safety::sequence_push")]] void append(int);
    [[clang::annotate("safety::reserve_total", 0)]] void ensure(Count);
    [[clang::annotate("safety::reserve_additional", 0)]] void extend(Count);
};
}
)cpp"_str },
        { "probe.cpp"_str, R"cpp(import library.operations;

int valid() {
    int x = 1, y = 2;
    [[unsafe]] { library::duplicate(&x, &y, sizeof(x)); }
    char bytes[256]{}, out[256]{};
    [[unsafe]] { library::duplicate(bytes, out, 300); }
    library::Storage<void, int> store;
    store.put(x);
    return store.copy() + store.copy();
}

int stable() {
    auto b = library::Buffer::create(0, 2);
    b.append(1);
    const auto& view = b.view();
    b.ensure(2);
    b.append(2);
    return view;
}
)cpp"_str },
    };
    ASSERT_TRUE(project(files));
    ASSERT_TRUE(passes());
    ASSERT_TRUE(append_probe(R"cpp(
void unchecked(int& x, int& y) {
    library::duplicate(&x, &y, 1); // expect: safety: unsafe function call requires an unsafe block
    (void)&library::reset; // expect: safety: taking an unsafe function address requires an unsafe block
}

[[clang::annotate("safety::copy_bytes", 1, 0, 8)]] void bad(void*, void*); // expect: safety: invalid parameter index for 'safety::copy_bytes'
[[clang::annotate("safety::fill_bytes", 0, 1)]] void bad(const int*, unsigned); // expect: safety: expected a writable destination pointer for 'safety::fill_bytes'
[[clang::annotate("safety::copy_bytes", 0, 0, 1)]] void repeated(int*, unsigned); // expect: safety: duplicate parameter index for 'safety::copy_bytes'
[[clang::annotate("safety::construct")]] // expect: safety: conflicting operation annotations including 'safety::construct'
[[clang::annotate("safety::launder")]] // expect: safety: conflicting operation annotations including 'safety::launder'
int* ambiguous(int*);
struct [[clang::annotate("safety::owneer")]] Typo {}; // expect: safety: unknown annotation 'safety::owneer'
struct [[clang::annotate("safety::borrow_carrier", 4)]] BadCarrier {}; // expect: safety: invalid template payload index for 'safety::borrow_carrier'
[[clang::annotate("safety::borrow_transfer", 1, "", "")]] int& ref(int&); // expect: safety: invalid borrow source or path for 'safety::borrow_transfer'
)cpp"_str));
    ASSERT_TRUE(diagnoses());
    ASSERT_TRUE(write_project("probe.cpp"_str, R"cpp(import library.operations;

int outside() {
    char src[1]{};
    int x = 0;
    [[unsafe]] {
        library::duplicate(src, &x, sizeof(x)); // expect: safety: storage does not fit the object
        library::reset(sizeof(x) + 1, &x); // expect: safety: storage does not fit the object
        library::end(&x);
    }
    return x; // expect: safety: access outside the lifetime of an object
}

int consumed() {
    library::Storage<void, int> store;
    store.put(1);
    store.finish();
    return store.copy(); // expect: safety: access outside the lifetime of an object
}

int growth() {
    auto b = library::Buffer::create(0, 2);
    b.append(1);
    const auto& view = b.view();
    b.extend(2);
    return view; // expect: safety: use of a potentially invalidated borrow
}
)cpp"_str));
    ASSERT_TRUE(diagnoses());
}
