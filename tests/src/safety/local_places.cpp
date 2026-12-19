#include <rstd/test/gtest.hpp>

import rstd;
import lito.test.support.safety;
import lito.test.support.project;

using namespace rstd::prelude;
using namespace rstd::literals;
using lito_test::ProjectFile;
using lito_test::SafetyBuild;

TEST_F(SafetyBuild, TracksMovesAndBorrowsBySubobject) {
    const ProjectFile files[] = {
        { "lib.cppm"_str, "export module safety.consumer;\n"_str },
        { "lito.toml"_str, R"toml([package]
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
)toml"_str },
        { "model/lito.toml"_str, R"toml([package]
name = "safety-model"
version = "0.1.0"
[lib]
name = "safety-model"
module = "safety.model"
archive = "safety-model"
sources = ["model.cppm", "model.cpp"]
)toml"_str },
        { "model/model.cppm"_str, R"cpp(export module safety.model;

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
)cpp"_str },
        { "model/model.cpp"_str, R"cpp(module safety.model;

void consume(Token& source) {
    Token destination(static_cast<Token&&>(source));
}
)cpp"_str },
        { "probe.cpp"_str, R"cpp(import safety.model;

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
    consume(alias[0]);
    int untouched = values[1].read();
    values[0] = Token{};
    return untouched + values[0].read();
}

int loop_restore(int count) {
    Pair value;
    while (count-- > 0) {
        consume(value.left);
        value.left = Token{};
    }
    return value.left.read();
}
)cpp"_str },
    };
    ASSERT_TRUE(project(files));
    ASSERT_TRUE(passes());
    ASSERT_TRUE(write_project("probe.cpp"_str, R"cpp(import safety.model;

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

int moved_element() {
    Token values[2];
    consume(values[0]);
    return values[0].read(); // expect: safety: use of a moved owner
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
)cpp"_str));
    ASSERT_TRUE(diagnoses());
}

TEST_F(SafetyBuild, ProvesFixedArrayBounds) {
    const ProjectFile files[] = {
        { "lib.cppm"_str, "export module safety.bounds;\n"_str },
        { "lito.toml"_str, R"toml([package]
name = "safety-bounds"
version = "0.1.0"
[lib]
name = "safety-bounds"
module = "safety.bounds"
archive = "safety-bounds"
sources = ["lib.cppm", "probe.cpp"]
[profile.ci]
inherits = "debug"
safety = true
)toml"_str },
        { "probe.cpp"_str, R"cpp(template<unsigned N>
int lookup(const int (&items)[N], unsigned position) {
    return items[position % N];
}
int read(unsigned i) {
    constexpr unsigned capacity = 4;
    int items[capacity]{};
    items[i & (capacity - 1)] = 12;
    return items[0] + items[capacity - 1] + items[3u & i] + lookup(items, i);
}
)cpp"_str },
    };
    ASSERT_TRUE(project(files));
    ASSERT_TRUE(passes());
    ASSERT_TRUE(write_project("probe.cpp"_str, R"cpp(constexpr unsigned runtime_index() {
    return __builtin_is_constant_evaluated() ? 0u : 5u;
}
[[unsafe]] unsigned opaque();
int read(int* p, unsigned i, int j) {
    int items[4]{};
    int a = p[0]; // expect: safety: built-in subscript requires an unsafe block
    int b = items[i]; // expect: safety: built-in subscript requires an unsafe block
    int c = items[-1]; // expect: safety: built-in subscript requires an unsafe block
    int d = items[4]; // expect: safety: built-in subscript requires an unsafe block
    int e = items[j % 4]; // expect: safety: built-in subscript requires an unsafe block
    int f = items[i % 5u]; // expect: safety: built-in subscript requires an unsafe block
    int g = items[i & 4u]; // expect: safety: built-in subscript requires an unsafe block
    int h = items[i % (i + 1)]; // expect: safety: built-in subscript requires an unsafe block
    int k = items[runtime_index()]; // expect: safety: built-in subscript requires an unsafe block
    int l = items[static_cast<signed char>(i % 256u)]; // expect: safety: built-in subscript requires an unsafe block
    int m = items[opaque() % 4u]; // expect: safety: unsafe function call requires an unsafe block
    int n = items[0xffffffffffffffffULL]; // expect: safety: built-in subscript requires an unsafe block
    int o = p[i % 4u]; // expect: safety: built-in subscript requires an unsafe block
    int q = items[i % 0u]; // expect: safety: built-in subscript requires an unsafe block
    return a + b + c + d + e + f + g + h + k + l + m + n + o + q;
}
)cpp"_str));
    ASSERT_TRUE(diagnoses());
}
