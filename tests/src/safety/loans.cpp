#include <rstd/test/gtest.hpp>

import rstd;
import lito.test.support.safety;
import lito.test.support.project;

using namespace rstd::prelude;
using namespace rstd::literals;
using lito_test::ProjectFile;
using lito_test::SafetyBuild;

TEST_F(SafetyBuild, ChecksSharedAndExclusiveLoans) {
    const ProjectFile files[] = {
        { "lito.toml"_str, R"toml([package]
name = "safety-loans"
version = "0.1.0"

[lib]
name = "safety-loans"
module = "safety.loans"
archive = "safety-loans"
sources = ["lib.cppm", "probe.cpp"]

[profile.ci]
inherits = "debug"
safety = true
)toml"_str },
        { "lib.cppm"_str, R"cpp(export module safety.loans;

export struct Shared {
    int get() const;
};

export struct Mutable {
    int get() const;
    void set(int);
    [[safety::borrow(shared)]] Shared shared() const [[clang::lifetimebound]];
    [[safety::borrow(exclusive), safety::not_invalidating]]
    Mutable reborrow() [[clang::lifetimebound]];
};

export struct Direct {
    int* value;
    unsigned size;
    int get() const;
};

export struct Cell {
    int value = 0;
    [[safety::borrow(shared)]] Shared read() const [[clang::lifetimebound]];
    [[safety::borrow(exclusive), safety::not_invalidating]]
    Mutable write() [[clang::lifetimebound]];

    [[safety::borrow(exclusive), safety::not_invalidating]]
    Direct direct() [[clang::lifetimebound]] {
        [[unsafe]] { return Direct{&value, 1}; }
    }
};

export struct Pair { Cell left; Cell right; };
)cpp"_str },
        { "probe.cpp"_str, R"cpp(import safety.loans;

Cell* foreign_cell();

int shared_with_unknown_address() {
    [[unsafe]] { return foreign_cell()->read().get(); }
}

int disjoint_and_last_use() {
    Pair value;
    auto exclusive = value.left.write();
    value.right.value = 1;
    exclusive.set(2);
    return value.left.value;
}

int shared_copies() {
    Cell value;
    auto first = value.read();
    auto second = first;
    auto third = value.read();
    int sum = first.get() + second.get() + third.get();
    value.value = sum;
    return sum;
}

int resume_parent() {
    Cell value;
    auto parent = value.write();
    auto child = parent.shared();
    auto copy = child;
    int read = copy.get();
    parent.set(read);
    return parent.get();
}

int resume_after_exclusive_child() {
    Cell value;
    auto parent = value.write();
    auto child = parent.reborrow();
    child.set(2);
    return parent.get();
}

int by_move() {
    Cell value;
    auto first = value.write();
    auto second = static_cast<Mutable&&>(first);
    return second.get();
}

[[safety::borrow(shared)]]
Shared forward_shared(const Cell& value [[clang::lifetimebound]]) {
    return value.read();
}

int aggregate_source() {
    Cell value;
    auto borrowed = value.direct();
    return borrowed.get();
}
)cpp"_str },
    };
    ASSERT_TRUE(project(files));
    ASSERT_TRUE(passes());
    ASSERT_TRUE(write_project("probe.cpp"_str, R"cpp(import safety.loans;

void take(Mutable);
void observe(const Shared&);

int write_with_shared() {
    Cell value;
    auto first = value.read();
    auto copy = first;
    value.value = 1; // expect: safety: access conflicts with a live borrow
    return copy.get();
}

int read_with_exclusive() {
    Cell value;
    auto first = value.write();
    int read = value.value; // expect: safety: access conflicts with a live borrow
    return read + first.get();
}

int suspended_parent() {
    Cell value;
    auto parent = value.write();
    auto child = parent.shared();
    auto copy = child;
    parent.set(1); // expect: safety: access conflicts with a live borrow
    return copy.get();
}

int exclusive_child_blocks_parent_read() {
    Cell value;
    auto parent = value.write();
    auto child = parent.reborrow();
    int read = parent.get(); // expect: safety: access conflicts with a live borrow
    return child.get() + read;
}

int exclusive_copy() {
    Cell value;
    auto first = value.write();
    auto second = first; // expect: safety: cannot copy an exclusive borrow
    return second.get();
}

void by_value_copy() {
    Cell value;
    auto exclusive = value.write();
    take(exclusive); // expect: safety: cannot copy an exclusive borrow
}

int moved_source() {
    Cell value;
    auto old = value.write();
    auto next = static_cast<Mutable&&>(old);
    auto n = next.get();
    return n + old.get(); // expect: safety: use of a moved borrow
}

int conditionally_active(bool enabled) {
    Cell value;
    Mutable child;
    if (enabled) child = value.write();
    int read = value.value; // expect: safety: access conflicts with a live borrow
    if (enabled) return child.get();
    return read;
}

void possibly_escaped() {
    Cell value;
    auto borrowed = value.read();
    observe(borrowed);
    value.value = 1; // expect: safety: access conflicts with a live borrow
}

int loan_replaced_through_reference(Cell& caller) {
    auto view = caller.read();
    auto& alias = view;
    {
        Cell local;
        alias = local.read();
    }
    return alias.get(); // expect: safety: use of a potentially invalidated borrow
}

[[safety::borrow(shared)]]
Shared wrong_source(const Cell& value [[clang::lifetimebound]], const Cell& other) {
    return other.read(); // expect: safety: borrowed result does not satisfy its permission contract
}
)cpp"_str));
    ASSERT_TRUE(diagnoses());
}
