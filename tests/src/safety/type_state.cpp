#include <rstd/test/gtest.hpp>

import rstd;
import lito.test.support.safety;
import lito.test.support.project;

using namespace rstd::prelude;
using namespace rstd::literals;
using lito_test::ProjectFile;
using lito_test::SafetyBuild;

TEST_F(SafetyBuild, ChecksUnionAndVariantTypeState) {
    auto manifest = rstd_manifest(R"toml([package]
name = "type-state-probe"
version = "0.1.0"
standard = "c++23"

[lib]
name = "type-state-probe"
module = "type.state.probe"
archive = "type-state-probe"
sources = ["lib.cppm", "probe.cpp"]

[dependencies.rstd-alloc]
path = '@RSTD_SOURCE@/src/alloc'

[profile.ci]
inherits = "debug"
safety = true
exceptions = true
)toml"_str);
    if (manifest.is_none()) GTEST_SKIP() << "rstd sources are unavailable (LITO_TEST_RSTD_SOURCE)";
    const ProjectFile files[] = {
        { "lib.cppm"_str, "export module type.state.probe;\n"_str },
        { "lito.toml"_str, manifest->as_str() },
        { "probe.cpp"_str, R"cpp(#include <variant>
import rstd.alloc;
import rstd.core;
using namespace rstd::prelude;

struct Left { int tag; int count; };
struct Right { const int discriminant; float ratio; };
struct TrivialRight { int discriminant; float ratio; };
union Payload { Left left; Right right; TrivialRight trivial; };
struct Throwing { Throwing(int); };
union ThrowingPayload { int left; Throwing right; };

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

float union_construct_active() {
    Payload payload{.left = {1, 2}};
    [[unsafe]] { rstd::construct_at(&payload.trivial, 3, 2.0f); }
    return payload.trivial.ratio;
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

usize advance_slice(slice<u8> input) {
    auto original = input;
    while (input.len() >= usize(32))
        input = input.subslice(usize(32), input.len() - usize(32));
    return original.len() - input.len();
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
)cpp"_str },
    };
    ASSERT_TRUE(project(files));
    ASSERT_TRUE(passes());
    ASSERT_TRUE(append_probe(R"cpp(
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

int union_after_construct() {
    Payload payload{.left = {1, 2}};
    [[unsafe]] { rstd::construct_at(&payload.trivial, 3, 2.0f); }
    return payload.left.count; // expect: safety: access to a possibly inactive payload
}

int union_after_destroy() {
    Payload payload{.left = {1, 2}};
    [[unsafe]] { rstd::destroy_at(&payload.left); }
    return payload.trivial.discriminant; // expect: safety: access to a possibly inactive payload
}

int union_after_failed_construct() {
    ThrowingPayload payload{.left = 1};
    try {
        [[unsafe]] { rstd::construct_at(&payload.right, 2); }
    } catch (...) {
        return payload.left; // expect: safety: access to a possibly inactive payload
    }
    return 0;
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

usize rebound_slice_after_growth(slice<u8> input) {
    auto vector = alloc::vec::Vec<u8>::with_capacity(usize(2));
    vector.push(u8(1));
    vector.push(u8(2));
    input = vector.as_slice();
    input = input.subslice(usize(1), usize(1));
    vector.reserve(usize(4096));
    return input.len(); // expect: safety: use of a potentially invalidated borrow
}

void invalidate(slice<u8>& value [[clang::annotate("safety::invalidates")]]);

usize invalidated_slice_copy(slice<u8> input) {
    auto copy = input.subslice(usize(), input.len());
    invalidate(input);
    return copy.len(); // expect: safety: use of a potentially invalidated borrow
}

int shared_growth() {
    auto vector = alloc::vec::Vec<u8>::with_capacity(usize(1));
    vector.push(u8(1));
    auto view = vector.deref();
    vector.reserve(usize(4096)); // expect: safety: access conflicts with a live borrow
    return view[usize(0)].to_primitive(); // expect: safety: use of a potentially invalidated borrow
}
)cpp"_str));
    ASSERT_TRUE(diagnoses());
}
