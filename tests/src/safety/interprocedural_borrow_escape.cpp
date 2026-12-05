#include <rstd/test/gtest.hpp>

import rstd;
import lito.test.support.safety;
import lito.test.support.project;

using namespace rstd::prelude;
using namespace rstd::literals;
using lito_test::ProjectFile;
using lito_test::SafetyBuild;

TEST_F(SafetyBuild, TracksBorrowEscapesAcrossModules) {
    constexpr auto    implementation = R"cpp(module escape.provider;

static const int stable = 7;
static const int* saved_pointer {};

void split_ref(Box& out, const int& source) { out.pointer = &@BORROW_SOURCE@; }
void split_ptr(Box* out, const int& source) {
    [[unsafe]] { out->pointer = &@BORROW_SOURCE@; }
}
void split_slot(const int** out, const int& source) {
    [[unsafe]] { *out = &@BORROW_SOURCE@; }
}
void retain(const int& source) { saved_pointer = &@BORROW_SOURCE@; }
void retain_closure(Closure closure) {
    static auto saved = closure;
    (void)saved;
}
auto replace_pointer(Box value) -> Box {
    value.pointer = &stable;
    return value;
}
auto replace_box(Box value) -> Box {
    value = Box{&stable};
    return value;
}
auto maybe_replace_pointer(Box value, bool replace) -> Box {
    if (replace) value.pointer = &stable;
    return value;
}
auto make_nested(const int& source) -> Nested { return {{&@BORROW_SOURCE@}, {&stable}, source}; }
auto make_closure(const int& source) -> Closure { return capture_ref(@BORROW_SOURCE@); }
)cpp"_str;
    const ProjectFile files[]        = {
        { "lib.cppm"_str, "export module escape.consumer;\n"_str },
        { "lito.toml"_str, R"toml([package]
name = "escape-consumer"
version = "0.1.0"
standard = "c++23"
[lib]
name = "escape-consumer"
module = "escape.consumer"
archive = "escape-consumer"
sources = ["lib.cppm", "probe.cpp"]
[dependencies.escape-relay]
path = "relay"
[profile.ci]
inherits = "debug"
safety = true
)toml"_str },
        { "relay/lito.toml"_str, R"toml([package]
name = "escape-relay"
version = "0.1.0"
standard = "c++23"
[lib]
name = "escape-relay"
module = "escape.relay"
archive = "escape-relay"
sources = ["lib.cppm", "impl.cpp"]
[dependencies.escape-provider]
path = "../provider"
pub = true
)toml"_str },
        { "provider/lito.toml"_str, R"toml([package]
name = "escape-provider"
version = "0.1.0"
standard = "c++23"
[lib]
name = "escape-provider"
module = "escape.provider"
archive = "escape-provider"
sources = ["lib.cppm", "impl.cpp"]
)toml"_str },
        { "provider/lib.cppm"_str, R"cpp(export module escape.provider;

export struct Box { const int* pointer {}; };
export struct Nested { Box borrowed; Box independent; int owned; };
export auto capture_ref(const int& source) { return [&source] { return source; }; }
export using Closure = decltype(capture_ref(0));
export auto capture_owned(int source) { return [source] { return source; }; }
export using OwnedClosure = decltype(capture_owned(0));

export void split_ref(Box& out, const int& source);
export void split_ptr(Box* out, const int& source);
export void split_slot(const int** out, const int& source);
export void retain(const int& source);
export void retain_closure(Closure closure);
export auto replace_pointer(Box value) -> Box;
export auto replace_box(Box value) -> Box;
export auto maybe_replace_pointer(Box value, bool replace) -> Box;
export auto make_nested(const int& source) -> Nested;
export auto make_closure(const int& source) -> Closure;
)cpp"_str },
        { "provider/impl.cpp"_str, implementation },
        { "relay/lib.cppm"_str, R"cpp(export module escape.relay;
export import escape.provider;

export void forward_ref(Box& out, const int& source);
export void forward_ptr(Box* out, const int& source);
export void forward_slot(const int** out, const int& source);
export void forward_global(const int& source);
export void forward_global_closure(const int& source);
export auto return_filled_output(const int& source) -> Box;
export auto forward_nested(const int& source) -> Nested;
export auto preserve_nested(Nested value) -> Nested;
export auto forward_closure(const int& source) -> Closure;
export auto preserve_closure(Closure closure) -> Closure;
)cpp"_str },
        { "relay/impl.cpp"_str, R"cpp(module escape.relay;

void forward_ref(Box& out, const int& source) { split_ref(out, source); }
void forward_ptr(Box* out, const int& source) { split_ptr(out, source); }
void forward_slot(const int** out, const int& source) { split_slot(out, source); }
void forward_global(const int& source) { retain(source); }
void forward_global_closure(const int& source) { retain_closure(make_closure(source)); }
auto return_filled_output(const int& source) -> Box {
    Box out{};
    split_ref(out, source);
    return out;
}
auto forward_nested(const int& source) -> Nested {
    auto value = make_nested(source);
    return value;
}
auto preserve_nested(Nested value) -> Nested { return value; }
auto forward_closure(const int& source) -> Closure {
    return preserve_closure(make_closure(source));
}
auto preserve_closure(Closure closure) -> Closure { return closure; }
)cpp"_str },
        { "probe.cpp"_str, R"cpp(import escape.relay;

static const int stable = 11;
static Box global_output;

Nested write_through_reference() {
    int local = 1;
    Nested out{};
    forward_ref(out.borrowed, local);
    return out; // changed: safety: returning a borrow of a local object
}

Box write_through_pointer() {
    int local = 1;
    Box out{};
    forward_ptr(&out, local);
    return out; // changed: safety: returning a borrow of a local object
}

const int* write_through_pointer_slot() {
    int local = 1;
    const int* out = nullptr;
    forward_slot(&out, local);
    return out; // changed: safety: returning a borrow of a local object
}

Box return_output_filled_by_another_module() {
    int local = 1;
    return return_filled_output(local); // changed: safety: returning a borrow of a local object
}

void output_outlives_source(Box& output) {
    int local = 1;
    forward_ref(output, local); // changed: safety: storing a borrow in an output that may outlive its source
}

void store_in_global() {
    int local = 1;
    forward_global(local); // changed: safety: storing a borrow that may not outlive static storage
}

void store_in_global_via_output() {
    int local = 1;
    forward_ref(global_output, local); // changed: safety: storing a borrow that may not outlive static storage
}

void store_closure_in_global() {
    int local = 1;
    forward_global_closure(local); // changed: safety: storing a borrow that may not outlive static storage
}

Nested return_nested() {
    int local = 1;
    return preserve_nested(forward_nested(local)); // changed: safety: returning a borrow of a local object
}

const int* return_nested_field() {
    int local = 1;
    auto holder = forward_nested(local);
    return holder.borrowed.pointer; // changed: safety: returning a borrow of a local object
}

Closure return_closure() {
    int local = 1;
    auto closure = forward_closure(local);
    return preserve_closure(closure); // changed: safety: returning a borrow of a local object
}

Box output_keeps_caller_storage(const int& source) {
    Box out{};
    forward_ref(out, source);
    return out;
}

Closure closure_keeps_caller_storage(const int& source) { return forward_closure(source); }
Box wrapper_keeps_caller_storage(const int& source) { return return_filled_output(source); }
void store_static_in_global() { forward_global(stable); }
void store_static_capture_in_global() { forward_global_closure(stable); }

OwnedClosure return_owned_capture() {
    int local = 7;
    return capture_owned(local);
}

int return_owned_field() {
    int local = 1;
    auto holder = forward_nested(local);
    return holder.owned;
}

const int* return_independent_borrowed_field() {
    int local = 1;
    auto holder = preserve_nested(forward_nested(local));
    return holder.independent.pointer;
}

Box return_after_replacing_pointer() {
    int local = 1;
    return replace_pointer({&local});
}

Box return_after_replacing_box() {
    int local = 1;
    return replace_box({&local});
}

void keep_output_local() {
    int source = 1;
    Box out{};
    forward_ref(out, source);
}
)cpp"_str },
    };
    ASSERT_TRUE(project(files));
    const auto write_implementation = [&](ref<str> borrowed_source) {
        auto source =
            lito_test::replace_text(implementation, "@BORROW_SOURCE@"_str, borrowed_source);
        return write_project("provider/impl.cpp"_str, source.as_str());
    };
    ASSERT_TRUE(write_implementation("stable"_str));
    ASSERT_TRUE(passes());
    ASSERT_TRUE(write_implementation("source"_str));
    ASSERT_TRUE(diagnoses("// changed: "_str));
    ASSERT_TRUE(diagnoses("// changed: "_str, "clean"_str));
    ASSERT_TRUE(write_implementation("stable"_str));
    ASSERT_TRUE(passes());
    ASSERT_TRUE(append_probe(R"cpp(
void directly_store_local_in_out_parameter(Box& output) {
    int local = 1;
    output.pointer = &local; // final: safety: storing a borrow in an output that may outlive its source
}

Box return_after_conditional_pointer_replacement(bool replace) {
    int local = 1;
    return maybe_replace_pointer({&local}, replace); // final: safety: returning a borrow of a local object
}
)cpp"_str));
    ASSERT_TRUE(diagnoses("// final: "_str));
}
