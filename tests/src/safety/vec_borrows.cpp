#include <rstd/test/gtest.hpp>

import rstd;
import lito.test.support.safety;
import lito.test.support.project;

using namespace rstd::literals;
using lito_test::ProjectFile;
using lito_test::SafetyBuild;

TEST_F(SafetyBuild, TracksVecElementBorrows) {
    auto manifest = rstd_manifest(R"toml([package]
name = "vec-borrows"
version = "0.1.0"

[lib]
name = "vec-borrows"
module = "vec.borrows"
sources = ["lib.cppm", "impl.cpp", "probe.cpp"]

[dependencies]
rstd-alloc = { path = "@RSTD_SOURCE@/src/alloc", pub = true }

[profile.ci]
inherits = "debug"
safety = true
)toml"_str);
    ASSERT_TRUE(manifest.is_some());
    const ProjectFile files[] = {
        { "lito.toml"_str, manifest->as_str() },
        { "lib.cppm"_str, R"cpp(export module vec.borrows;
export import rstd.alloc;

export using Refs = alloc::vec::Vec<rstd::ref<int>>;
export void push_ref(Refs& out, rstd::ref<int> value);
)cpp"_str },
        { "impl.cpp"_str, R"cpp(module vec.borrows;

void push_ref(Refs& out, rstd::ref<int> value) {
    out.push(rstd::move(value));
}
)cpp"_str },
        { "probe.cpp"_str, R"cpp(import vec.borrows;

using namespace rstd::prelude;

int copy_survives_growth() {
    int source = 1;
    auto values = Refs::with_capacity(usize(1));
    values.push(ref<int>::from_ref(source));
    auto copy = values[usize(0)];
    values.reserve(usize(4096));
    return copy.get();
}

int slot_survives_non_growing_push() {
    int first = 1, second = 2;
    auto values = Refs::with_capacity(usize(2));
    values.push(ref<int>::from_ref(first));
    auto& slot = values.at(usize(0));
    values.push(ref<int>::from_ref(second));
    return slot.get();
}

int copy_through_slot_reference() {
    int source = 1;
    auto values = Refs::with_capacity(usize(1));
    values.push(ref<int>::from_ref(source));
    auto& slot = values[usize(0)];
    auto copy = slot;
    values.reserve(usize(4096));
    return copy.get();
}

ref<int> return_copy_through_slot(const int& source) {
    auto values = Refs::make();
    values.push(ref<int>::from_ref(source));
    auto& slot = values[usize(0)];
    return slot;
}

int clear_then_reuse() {
    int source = 1;
    auto values = Refs::make();
    {
        int local = 2;
        values.push(ref<int>::from_ref(local));
    }
    values.clear();
    values.push(ref<int>::from_ref(source));
    return values[usize(0)].get();
}

int replace_vector() {
    int source = 1;
    auto values = Refs::make();
    {
        int local = 2;
        values.emplace_back(ref<int>::from_ref(local));
    }
    values = Refs::make();
    values.insert(usize(0), ref<int>::from_ref(source));
    return values.at(usize(0)).get();
}

int popped_copy_survives_clear() {
    int source = 1;
    auto values = Refs::make();
    values.push_back(ref<int>::from_ref(source));
    auto copy = values.pop().unwrap();
    values.clear();
    return copy.get();
}

Refs forward_external(const int& source) {
    auto values = Refs::make();
    push_ref(values, ref<int>::from_ref(source));
    return values;
}

template<unsigned N, class T>
struct Nested { Nested<N - 1, T> value; };
template<class T>
struct Nested<0, T> { T value; };

void store_owned(alloc::vec::Vec<Nested<10, int>>& output) {
    Nested<10, int> local { 7 };
    output.push(rstd::move(local));
}

struct Owner {
    alloc::vec::Vec<int> values;
    Owner() = default;
    Owner(const Owner& other) : values(other.values.clone()) {}
    Owner(Owner&&) = default;
    auto operator=(Owner&&) -> Owner& = default;
    auto operator=(const Owner& other) -> Owner& {
        if (this != &other) *this = Owner(other);
        return *this;
    }
};

void replace_owner(Owner& output) { output = {}; }

int split_copies() {
    alloc::vec::Vec<int> values;
    values.push(3);
    auto [first, rest] = values->split_at(usize(1));
    auto [copy, empty] = rstd::tuple<int, bool>(first[usize(0)], rest.is_empty());
    values.clear();
    return empty ? copy : 0;
}

int scalar_elements() {
    auto values = alloc::vec::Vec<int>::make();
    values.push(5);
    auto copy = values[usize(0)];
    values.clear();
    return copy;
}
)cpp"_str },
    };
    ASSERT_TRUE(project(files));
    ASSERT_TRUE(passes());
    ASSERT_TRUE(append_probe(R"cpp(
void store_local_pointer(alloc::vec::Vec<Nested<10, const int*>>& output) {
    int local = 42;
    Nested<10, const int*> value { &local };
    output.push(rstd::move(value)); // expect: safety: storing a borrow in an output that may outlive its source
}

int split_expires_after_clear() {
    alloc::vec::Vec<int> values;
    values.push(1);
    auto [first, rest] = values->split_at(usize(0));
    values.clear();
    return rest[usize(0)]; // expect: safety: use of a potentially invalidated borrow
}

int slot_expires_on_growth() {
    int source = 1;
    auto values = Refs::with_capacity(usize(1));
    values.push(ref<int>::from_ref(source));
    auto& slot = values[usize(0)];
    values.reserve(usize(4096));
    return slot.get(); // expect: safety: use of a potentially invalidated borrow
}

int copy_through_slot_keeps_source() {
    ref<int> copy;
    {
        int local = 1;
        auto values = Refs::make();
        values.push(ref<int>::from_ref(local));
        auto& slot = values.at(usize(0));
        copy = slot;
    }
    return copy.get(); // expect: safety: use of a potentially invalidated borrow
}

int first_source_expires() {
    int source = 1;
    auto values = Refs::with_capacity(usize(2));
    {
        int local = 2;
        values.push(ref<int>::from_ref(local));
        values.push(ref<int>::from_ref(source));
    }
    return values.at(usize(0)).get(); // expect: safety: use of a potentially invalidated borrow
}

int conditional_push(bool append) {
    int source = 1;
    auto values = Refs::make();
    values.push(ref<int>::from_ref(source));
    if (append) {
        int local = 2;
        values.push(ref<int>::from_ref(local));
    }
    return values[usize(append ? 1 : 0)].get(); // expect: safety: use of a potentially invalidated borrow
}

int copied_before_clear() {
    auto values = Refs::make();
    ref<int> copy;
    {
        int local = 1;
        values.push(ref<int>::from_ref(local));
        copy = values.at(usize(0));
        values.clear();
    }
    return copy.get(); // expect: safety: use of a potentially invalidated borrow
}

int read_forwarded_element() {
    auto values = Refs::make();
    {
        int local = 1;
        push_ref(values, ref<int>::from_ref(local));
    }
    return values[usize(0)].get(); // expect: safety: use of a potentially invalidated borrow
}

int popped_source_expires() {
    ref<int> copy;
    {
        int local = 1;
        auto values = Refs::make();
        values.insert(usize(0), ref<int>::from_ref(local));
        copy = values.pop().unwrap();
    }
    return copy.get(); // expect: safety: use of a potentially invalidated borrow
}

int move_preserves_sources() {
    auto moved = Refs::make();
    {
        int local = 1;
        auto values = Refs::make();
        values.push(ref<int>::from_ref(local));
        moved = rstd::move(values);
    }
    return moved[usize(0)].get(); // expect: safety: use of a potentially invalidated borrow
}

int replace_element(usize index) {
    int source = 1;
    auto values = Refs::make();
    values.push(ref<int>::from_ref(source));
    {
        int local = 2;
        values[index] = ref<int>::from_ref(local);
    }
    return values[usize(0)].get(); // expect: safety: use of a potentially invalidated borrow
}

int keep_other_element(usize index) {
    int source = 1;
    auto values = Refs::make();
    {
        int local = 2;
        values.push(ref<int>::from_ref(local));
        values.push(ref<int>::from_ref(source));
        values[index] = ref<int>::from_ref(source);
    }
    return values[usize(0)].get(); // expect: safety: use of a potentially invalidated borrow
}

Refs return_local() {
    int local = 1;
    auto values = Refs::make();
    values.push(ref<int>::from_ref(local));
    return values; // expect: safety: returning a borrow of a local object
}

Refs return_forwarded_local() {
    int local = 1;
    auto values = Refs::make();
    push_ref(values, ref<int>::from_ref(local));
    return values; // expect: safety: returning a borrow of a local object
}

Refs return_cloned_local() {
    int local = 1;
    auto values = Refs::make();
    values.emplace_back(ref<int>::from_ref(local));
    return values.clone(); // expect: safety: returning a borrow of a local object
}
)cpp"_str));
    ASSERT_TRUE(diagnoses());
}
