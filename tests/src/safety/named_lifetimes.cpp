#include <rstd/test/gtest.hpp>

import rstd;
import lito.test.support.safety;
import lito.test.support.project;

using namespace rstd::literals;
using lito_test::ProjectFile;
using lito_test::SafetyBuild;

TEST_F(SafetyBuild, TracksNamedLifetimesAcrossModules) {
    const ProjectFile files[] = {
        { "lito.toml"_str, R"toml([package]
name = "named-lifetimes"
version = "0.1.0"
[lib]
name = "named-lifetimes"
module = "named.lifetimes"
archive = "named-lifetimes"
sources = ["lib.cppm", "probe.cpp"]
[profile.ci]
inherits = "debug"
safety = true
)toml"_str },
        { "lib.cppm"_str, R"cpp(export module named.lifetimes;

export struct [[safety::borrowed]] View { int read() const; };
export struct Cell {
    View view() const [[clang::lifetimebound]];
    void change();
};

export struct [[safety::lifetimes(a, b)]] Pair {
    [[safety::lifetime(a)]] View left;
    [[safety::lifetime(b)]] View right;
    [[safety::lifetimes(a = x, b = y)]] Pair(View x, View y);
    [[safety::lifetimes(return = a)]] View first() const;
    [[safety::lifetimes(return = b)]] View second() const;
    [[safety::lifetimes(a = b, b = a)]] Pair swapped() const;
    [[safety::lifetimes(return = this)]] const View& field() const;
};

export [[safety::lifetimes(a = x, b = y)]] Pair make_pair(View x, View y);
export View unknown_source(const Pair& pair);
export View bound_source(const Cell& owner [[clang::lifetimebound]], const Pair& pair);

export template<class T> struct [[safety::lifetimes(a, b)]] Duo {
    [[safety::lifetime(a)]] T left;
    [[safety::lifetime(b)]] T right;
    [[safety::lifetimes(a = x, b = y)]] Duo(T x, T y) : left(x), right(y) {}
    [[safety::lifetimes(return = a)]] T first() const { return left; }
};
)cpp"_str },
        { "probe.cpp"_str, R"cpp(import named.lifetimes;

int keep_first() {
    Cell owner;
    View selected;
    {
        Cell other;
        Pair pair(owner.view(), other.view());
        selected = pair.first();
    }
    return selected.read();
}

int copy_and_swap() {
    Cell owner, other;
    auto pair = make_pair(owner.view(), other.view());
    auto copy = pair;
    auto selected = copy.swapped().second();
    other.change();
    return selected.read();
}

int read_left() {
    Cell owner, other;
    Pair pair(owner.view(), other.view());
    auto selected = pair.left;
    other.change();
    return selected.read();
}

int ignore_expired_sibling() {
    Cell owner;
    Duo<View> pair(owner.view(), Cell{}.view());
    return pair.left.read() + pair.first().read();
}

int replace_left() {
    Cell owner, other;
    Pair pair(owner.view(), owner.view());
    pair.left = other.view();
    owner.change();
    return pair.first().read();
}

const int& keep_reference(const int& owner) {
    int other = 0;
    Duo<const int&> pair(owner, other);
    return pair.first();
}

int keep_explicit_bound() {
    Cell owner, other;
    Pair pair(owner.view(), other.view());
    auto selected = bound_source(owner, pair);
    other.change();
    return selected.read();
}
)cpp"_str },
    };
    ASSERT_TRUE(project(files));
    ASSERT_TRUE(passes());
    ASSERT_TRUE(append_probe(R"cpp(
int lose_second() {
    Cell owner;
    View selected;
    {
        Cell other;
        Pair pair(owner.view(), other.view());
        selected = pair.second();
    }
    return selected.read(); // expect: safety: use of a potentially invalidated borrow
}

int swapped_source_changes() {
    Cell owner, other;
    auto pair = make_pair(owner.view(), other.view());
    auto copy = pair;
    auto selected = copy.swapped().second();
    owner.change();
    return selected.read(); // expect: safety: use of a potentially invalidated borrow
}

int field_source_changes() {
    Cell owner, other;
    Pair pair(owner.view(), other.view());
    auto selected = pair.left;
    owner.change();
    return selected.read(); // expect: safety: use of a potentially invalidated borrow
}

const View& escape_field(const Cell& owner) {
    Pair pair(owner.view(), owner.view());
    return pair.field(); // expect: safety: returning a borrow of a local object
}

int expired_temporary() {
    Cell owner;
    Duo<View> pair(Cell{}.view(), owner.view());
    return pair.first().read(); // expect: safety: use of a potentially invalidated borrow
}

int replace_with_shorter_source() {
    Cell owner;
    Pair pair(owner.view(), owner.view());
    {
        Cell other;
        pair.left = other.view();
    }
    return pair.first().read(); // expect: safety: use of a potentially invalidated borrow
}

int preserve_sibling_source() {
    Cell owner, other;
    Pair pair(owner.view(), owner.view());
    pair.left = other.view();
    owner.change();
    return pair.second().read(); // expect: safety: use of a potentially invalidated borrow
}

const int& escape_reference(const int& owner) {
    int other = 0;
    Duo<const int&> pair(other, owner);
    return pair.first(); // expect: safety: returning a borrow of a local object
}

int assume_either_field() {
    Cell owner, other;
    Pair pair(owner.view(), other.view());
    auto selected = unknown_source(pair);
    other.change();
    return selected.read(); // expect: safety: use of a potentially invalidated borrow
}
)cpp"_str));
    ASSERT_TRUE(diagnoses());
}

TEST_F(SafetyBuild, ChecksNamedLifetimeContracts) {
    const ProjectFile files[] = {
        { "lib.cppm"_str, "export module named.contracts;\n"_str },
        { "lito.toml"_str, R"toml([package]
name = "named-contracts"
version = "0.1.0"
[lib]
name = "named-contracts"
module = "named.contracts"
archive = "named-contracts"
sources = ["lib.cppm", "probe.cpp"]
[profile.ci]
inherits = "debug"
safety = true
)toml"_str },
        { "probe.cpp"_str, R"cpp(struct [[safety::borrowed]] View { int read() const; };

struct [[safety::lifetimes(a, b)]] Pair {
    [[safety::lifetime(a)]] View left;
    [[safety::lifetime(b)]] View right;
    [[safety::lifetimes(a = x, b = y)]]
    Pair(View x, View y) : left(x), right(y) {}
    [[safety::lifetimes(return = a)]] View first() const { return left; }
    [[safety::lifetimes(return = this)]] const View& field() const { return left; }
    [[safety::lifetimes(a = b, b = a)]] Pair swapped() const { return Pair(right, left); }
};

[[safety::lifetimes(a = x, b = y)]] Pair make_pair(View x, View y);
Pair make_pair(View first, View second) { return Pair(first, second); }

struct [[safety::lifetimes(a)]] Reference {
    [[safety::lifetime(a)]] const int& item;
    [[safety::lifetimes(a = x)]] Reference(const int& x) : item(x) {}
    [[safety::lifetimes(return = a)]] const int& get() const { return item; }
};

[[safety::lifetimes(return = x)]] const int& pick(const int& x, const int& y) {
    return x;
}

struct [[safety::lifetimes(a)]] Group {
    [[safety::lifetime(a)]] View left;
    [[safety::lifetime(a)]] View right;
    [[safety::lifetimes(return = a)]] View pick(bool first) const {
        return first ? left : right;
    }
};
)cpp"_str },
    };
    ASSERT_TRUE(project(files));
    ASSERT_TRUE(passes());
    ASSERT_TRUE(append_probe(R"cpp(
struct [[safety::lifetimes(a, b)]] Wrong {
    [[safety::lifetime(a)]] View left;
    [[safety::lifetime(b)]] View right;
    [[safety::lifetimes(a = x, b = y)]]
    Wrong(View x, View y)
        : left(y), // expect: safety: borrow source does not match the declared lifetime
          right(x) {} // expect: safety: borrow source does not match the declared lifetime
    [[safety::lifetimes(return = a)]] View first() const {
        return right; // expect: safety: borrow source does not match the declared lifetime
    }
    [[safety::lifetimes(return = a)]] const View& field() const {
        return left; // expect: safety: borrow source does not match the declared lifetime
    }
    [[safety::lifetimes(a = b, b = a)]] Pair swapped() const {
        return Pair(left, right); // expect: safety: borrow source does not match the declared lifetime
    }
};

[[safety::lifetimes(return = x)]] const int& wrong(const int& x, const int& y) {
    return y; // expect: safety: borrow source does not match the declared lifetime
}

[[safety::lifetimes(return = x)]] View reassigned(View x, View y) {
    Pair pair(x, y);
    pair.left = y;
    return pair.first(); // expect: safety: borrow source does not match the declared lifetime
}
)cpp"_str));
    ASSERT_TRUE(diagnoses());
    ASSERT_TRUE(write_project("probe.cpp"_str, R"cpp(struct [[safety::borrowed]] View {};
struct [[safety::lifetimes()]] Empty {}; // expect: safety: lifetimes requires a list of identifiers
struct [[safety::lifetimes(a, a)]] Duplicate {}; // expect: safety: duplicate lifetime parameter
struct [[safety::lifetimes(a)]] Invalid {
    [[safety::lifetime(b)]] View first; // expect: safety: unknown field lifetime
    View second; // expect: safety: borrowing field requires a lifetime
};
struct [[safety::lifetimes(a, b)]] Pair {
    [[safety::lifetime(a)]] View first;
    [[safety::lifetime(b)]] View second;
    [[safety::lifetimes(return = a)]] View ambiguous(View a); // expect: safety: ambiguous lifetime source
};
[[safety::lifetimes(a = x)]] Pair partial(View x); // expect: safety: missing lifetime target
[[safety::lifetimes(a = x, a = y)]] Pair twice(View x, View y); // expect: safety: duplicate lifetime target
[[safety::lifetimes(x)]] View malformed(View x); // expect: safety: lifetimes requires target = source bindings
[[safety::lifetimes(return = this)]] View receiver(); // expect: safety: lifetime source requires a receiver
[[safety::lifetime(a)]] int value; // expect: safety: lifetime applies to fields
[[safety::lifetimes(return = y)]] View missing(View x); // expect: safety: unknown lifetime source
[[safety::lifetimes(return = x)]] View select(View x, View y);
[[safety::lifetimes(return = y)]] View select(View x, View y); // expect: safety: lifetime contract conflicts with the first declaration
)cpp"_str));
    ASSERT_TRUE(diagnoses());
}
