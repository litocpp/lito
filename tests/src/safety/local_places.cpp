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
