#include <rstd/test/gtest.hpp>

import rstd;
import lito.test.support.safety;
import lito.test.support.project;

using namespace rstd::prelude;
using namespace rstd::literals;
using lito_test::ProjectFile;
using lito_test::SafetyBuild;

TEST_F(SafetyBuild, ChecksParameterAliasConstraintsAcrossModules) {
    constexpr auto    implementation = R"cpp(module safety.parameter_aliases;

static void change(Pair& target) { target.@MODIFIED_FIELD@.value = 2; }

static int inspect(const Pair& source, Pair& target) {
    auto view = source.right.borrow();
    change(target);
    return view.value;
}

static int wrapper(const Pair& source, Pair& target) { return inspect(source, target); }
int forwarded(const Pair& source, Pair& target) { return wrapper(source, target); }

static auto right_view(const Pair& source) -> View { return source.right.borrow(); }

static auto bound_view(const Pair& source [[clang::lifetimebound]]) -> View {
    return right_view(source);
}

int forwarded_borrow(const Pair& source, Pair& target) {
    auto view = right_view(source);
    auto copy = view;
    change(target);
    return copy.value;
}

int declared_borrow(const Pair& source, Pair& target) {
    auto view = bound_view(source);
    target.@MODIFIED_FIELD@.value = 2;
    return view.value;
}

int used_before_write(const Pair& source, Pair& target) {
    auto view = source.right.borrow();
    int result = view.value;
    change(target);
    return result;
}
)cpp"_str;
    const ProjectFile files[]        = {
        { "lito.toml"_str, R"toml([package]
name = "safety-parameter-aliases"
version = "0.1.0"
[lib]
name = "safety-parameter-aliases"
module = "safety.parameter_aliases"
archive = "safety-parameter-aliases"
sources = ["lib.cppm", "model.cpp", "ordinary.cpp", "probe.cpp"]
[profile.ci]
inherits = "debug"
safety = true
)toml"_str },
        { "lib.cppm"_str, R"cpp(export module safety.parameter_aliases;

export struct [[safety::borrowed]] View { int value; };
export struct Token {
    int value = 1;
    auto borrow() const [[clang::lifetimebound]] -> View { return {value}; }
};
export struct Pair { Token left, right; };
export int forwarded(const Pair&, Pair&);
export int forwarded_borrow(const Pair&, Pair&);
export int declared_borrow(const Pair&, Pair&);
export int used_before_write(const Pair&, Pair&);
export void unavailable(Pair&);
)cpp"_str },
        { "model.cpp"_str, implementation },
        { "ordinary.cpp"_str, R"cpp(import safety.parameter_aliases;

int ordinary(const Token& source, Token& target) {
    auto view = source.borrow();
    target.value = 3;
    return view.value;
}
)cpp"_str },
        { "probe.cpp"_str, R"cpp(import safety.parameter_aliases;

int ordinary(const Token&, Token&);

int switched() {
    Pair pair;
    return forwarded(pair, pair); // changed: safety: arguments overlap where the callee requires disjoint storage
}

int switched_borrow_path() {
    Pair pair;
    return forwarded_borrow(pair, pair); // changed: safety: arguments overlap where the callee requires disjoint storage
}

int switched_annotated_borrow_path() {
    Pair pair;
    return declared_borrow(pair, pair); // changed: safety: arguments overlap where the callee requires disjoint storage
}

int separate() {
    Pair first, second;
    return forwarded(first, second);
}

int dead_borrow() {
    Pair pair;
    return used_before_write(pair, pair);
}

int missing_summary(const Pair& source, Pair& target) {
    auto view = source.right.borrow();
    unavailable(target);
    return view.value;
}

int no_alias_guarantee() {
    Pair pair;
    return missing_summary(pair, pair);
}
)cpp"_str },
    };
    ASSERT_TRUE(project(files));
    const auto write_implementation = [&](ref<str> modified_field) {
        auto source =
            lito_test::replace_text(implementation, "@MODIFIED_FIELD@"_str, modified_field);
        return write_project("model.cpp"_str, source.as_str());
    };
    ASSERT_TRUE(write_implementation("left"_str));
    ASSERT_TRUE(passes());
    ASSERT_TRUE(write_implementation("right"_str));
    ASSERT_TRUE(diagnoses("// changed: "_str));
    ASSERT_TRUE(diagnoses("// changed: "_str, "clean"_str));
    ASSERT_TRUE(write_implementation("left"_str));
    ASSERT_TRUE(passes());
    ASSERT_TRUE(append_probe(R"cpp(
static int local(const Token& source, Token& target) {
    const int& view = source.value;
    target.value = 4;
    return view;
}

int separate_fields() {
    Pair pair;
    return ordinary(pair.left, pair.right) + local(pair.left, pair.right);
}

int native_borrow() {
    Token token;
    return local(token, token); // final: safety: arguments overlap where the callee requires disjoint storage
}

int ordinary_definition() {
    Token token;
    return ordinary(token, token); // final: safety: arguments overlap where the callee requires disjoint storage
}

int array_overlaps(unsigned index) {
    Token items[2];
    [[unsafe]] {
        return ordinary(items[index], items[0]); // final: safety: arguments may overlap where the callee requires disjoint storage
    }
}
)cpp"_str));
    ASSERT_TRUE(diagnoses("// final: "_str));
}
