#include <rstd/test/gtest.hpp>

import rstd;
import lito.test.support.safety;
import lito.test.support.project;

using namespace rstd::prelude;
using namespace rstd::literals;
using lito_test::ProjectFile;
using lito_test::SafetyBuild;

TEST_F(SafetyBuild, ChecksTemporaryBorrowLifetimes) {
    const ProjectFile files[] = {
        { "lib.cppm"_str, "export module safety.temporaries;\n"_str },
        { "lito.toml"_str, R"toml([package]
name = "safety-temporary-borrows"
version = "0.1.0"
[lib]
name = "safety-temporary-borrows"
module = "safety.temporaries"
archive = "safety-temporary-borrows"
sources = ["lib.cppm", "probe.cpp"]
[profile.ci]
inherits = "debug"
safety = true
)toml"_str },
        { "probe.cpp"_str, R"cpp(struct [[safety::borrowed]] View { int value; };

struct Owner {
    Owner() : value(1) {}
    int value;
    void write(int next) { value = next; }
    auto borrow() const [[clang::lifetimebound]] -> View { return {value}; }
};

struct Parent { Owner field; };

struct [[safety::borrowed]] BorrowedWrapper {
    auto borrow() const [[clang::lifetimebound]] -> View;
};

auto external_view() -> BorrowedWrapper;

int immediate_use() {
    return Owner{}.borrow().value;
}

int extended_temporary() {
    const auto& owner = Owner{};
    auto view = owner.borrow();
    return view.value;
}

int extended_subobject() {
    const auto& owner = Parent{}.field;
    auto view = owner.borrow();
    return view.value;
}

int write_extended_temporary() {
    auto&& owner = Owner{};
    owner.write(2);
    auto view = owner.borrow();
    return view.value;
}

int opaque_borrowed_wrapper() {
    auto view = external_view().borrow();
    return view.value;
}
)cpp"_str },
    };
    ASSERT_TRUE(project(files));
    ASSERT_TRUE(passes());
    ASSERT_TRUE(append_probe(R"cpp(
int expired_temporary() {
    auto view = Owner{}.borrow();
    return view.value; // expect: safety: use of a potentially invalidated borrow
}

int expired_subobject() {
    auto view = Parent{}.field.borrow();
    return view.value; // expect: safety: use of a potentially invalidated borrow
}

int extended_view_only() {
    const auto& view = Owner{}.borrow();
    return view.value; // expect: safety: use of a potentially invalidated borrow
}

int expired_extension() {
    View view{};
    {
        const auto& owner = Owner{};
        view = owner.borrow();
    }
    return view.value; // expect: safety: use of a potentially invalidated borrow
}

auto return_extended_borrow() -> View {
    const auto& owner = Owner{};
    return owner.borrow(); // expect: safety: returning a borrow of a local object
}
)cpp"_str));
    ASSERT_TRUE(diagnoses());
}
