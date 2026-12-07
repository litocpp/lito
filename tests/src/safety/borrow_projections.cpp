#include <rstd/test/gtest.hpp>

import rstd;
import lito.test.support.safety;
import lito.test.support.project;

using namespace rstd::literals;
using lito_test::ProjectFile;
using lito_test::SafetyBuild;

TEST_F(SafetyBuild, ForwardsBorrowedVariantFieldsAcrossModules) {
    auto manifest = rstd_manifest(R"toml([package]
name = "borrow-projections"
version = "0.1.0"

[lib]
name = "borrow-projections"
module = "borrow.projections"
sources = ["lib.cppm", "probe.cpp"]

[dependencies]
rstd-alloc = { path = "@RSTD_SOURCE@/src/alloc", pub = true }

[profile.ci]
inherits = "debug"
safety = true
)toml"_str);
    ASSERT_TRUE(manifest.is_some());
    const ProjectFile files[] = {
        { "lito.toml"_str, manifest->as_str() },
        { "lib.cppm"_str, R"cpp(export module borrow.projections;
export import rstd.alloc;

using namespace rstd::prelude;

export auto extract(Option<ref<int>> option) -> ref<int> { return option.unwrap(); }

export struct Pair {
    ref<int> left;
    ref<int> right;
};

export auto left(Pair value) -> ref<int> { return value.left; }

export class [[clang::annotate("safety::borrow_carrier")]] Cow {
    bool borrowed_;
    union {
        ref<int> reference_;
        int owned_;
    };

    explicit Cow(ref<int> value): borrowed_(true), reference_(value) {}
    explicit Cow(int value): borrowed_(false), owned_(value) {}

public:
    [[clang::annotate("safety::borrow_transfer", 0, "", "Borrowed.value")]]
    static auto borrowed(ref<int> value) -> Cow { return Cow(value); }

    static auto owned(int value) -> Cow { return Cow(value); }

    [[clang::annotate("safety::borrow_transfer", -1, "Borrowed.value", "")]]
    auto view() const -> ref<int> {
        [[unsafe]] { return borrowed_ ? reference_ : ref<int>(); }
    }

    auto into_owned() const -> int {
        [[unsafe]] { return borrowed_ ? reference_.get() : owned_; }
    }
};

export auto view(Cow value) -> ref<int> { return value.view(); }
)cpp"_str },
        { "probe.cpp"_str, R"cpp(import borrow.projections;

using namespace rstd::prelude;
using alloc::collections::Hive;

int hive_named() {
    Hive<int> hive;
    auto key = hive.emplace(5);
    auto option = hive.get(key);
    auto value = option.unwrap();
    hive.clear(); // expect: safety: access conflicts with a live borrow
    return value.get(); // expect: safety: use of a potentially invalidated borrow
}

int hive_temporary() {
    Hive<int> hive;
    auto key = hive.emplace(5);
    auto value = hive.get(key).unwrap();
    hive.clear(); // expect: safety: access conflicts with a live borrow
    return value.get(); // expect: safety: use of a potentially invalidated borrow
}

int hive_mutable() {
    Hive<int> hive;
    auto key = hive.emplace(5);
    auto value = hive.get_mut(key).unwrap();
    hive.erase(key); // expect: safety: access conflicts with a live borrow
    return value.get(); // expect: safety: use of a potentially invalidated borrow
}

int across_module() {
    Hive<int> hive;
    auto key = hive.emplace(5);
    auto value = extract(hive.get(key));
    hive.clear(); // expect: safety: access conflicts with a live borrow
    return value.get(); // expect: safety: use of a potentially invalidated borrow
}

int result_ok() {
    Hive<int> hive;
    auto key = hive.emplace(5);
    auto wrapped = Ok<ref<int>, ref<int>>(hive.get(key).unwrap());
    auto value = wrapped.unwrap();
    hive.clear(); // expect: safety: access conflicts with a live borrow
    return value.get(); // expect: safety: use of a potentially invalidated borrow
}

int result_err() {
    Hive<int> hive;
    auto key = hive.emplace(5);
    auto wrapped = Err<ref<int>, ref<int>>(hive.get(key).unwrap());
    auto value = wrapped.unwrap_err();
    hive.clear(); // expect: safety: access conflicts with a live borrow
    return value.get(); // expect: safety: use of a potentially invalidated borrow
}

int cow_borrowed() {
    Hive<int> hive;
    auto key = hive.emplace(5);
    auto value = view(Cow::borrowed(hive.get(key).unwrap()));
    hive.clear(); // expect: safety: access conflicts with a live borrow
    return value.get(); // expect: safety: use of a potentially invalidated borrow
}

int aggregate_left() {
    Hive<int> first;
    Hive<int> second;
    auto a = first.emplace(5);
    auto b = second.emplace(8);
    auto value = left({ first.get(a).unwrap(), second.get(b).unwrap() });
    first.clear(); // expect: safety: access conflicts with a live borrow
    return value.get(); // expect: safety: use of a potentially invalidated borrow
}

int aggregate_other_field() {
    Hive<int> first;
    Hive<int> second;
    auto a = first.emplace(5);
    auto b = second.emplace(8);
    auto value = left({ first.get(a).unwrap(), second.get(b).unwrap() });
    second.clear();
    return value.get();
}

int cow_owned() {
    Hive<int> hive;
    auto key = hive.emplace(5);
    auto value = Cow::owned(hive.get(key).unwrap().get());
    hive.clear();
    return value.into_owned();
}

int hive_scoped() {
    Hive<int> hive;
    auto key = hive.emplace(5);
    auto value = hive.get(key).unwrap().get();
    hive.clear();
    return value;
}

int select_after_other_field_invalidated() {
    Hive<int> first;
    Hive<int> second;
    auto a = first.emplace(5);
    auto b = second.emplace(8);
    auto pair = Pair { first.get(a).unwrap(), second.get(b).unwrap() };
    second.clear();
    auto value = left(pair);
    return value.get();
}

int select_result_variant(bool success) {
    Hive<int> first;
    Hive<int> second;
    auto a = first.emplace(5);
    auto b = second.emplace(8);
    auto result = success ? Ok<ref<int>, ref<int>>(first.get(a).unwrap())
                          : Err<ref<int>, ref<int>>(second.get(b).unwrap());
    second.clear();
    auto value = result.unwrap();
    return value.get();
}

int owned_scalar() {
    Hive<int> hive;
    auto key = hive.emplace(5);
    auto option = Option<int>::make_with(hive.get(key).unwrap().get());
    hive.clear();
    return option.unwrap();
}

int extract_after_invalidation() {
    Hive<int> hive;
    auto key = hive.emplace(5);
    auto option = hive.get(key);
    hive.clear(); // expect: safety: access conflicts with a live borrow
    auto value = option.unwrap(); // expect: safety: use of a potentially invalidated borrow
    return value.get(); // expect: safety: use of a potentially invalidated borrow
}
)cpp"_str },
    };
    ASSERT_TRUE(project(files));
    ASSERT_TRUE(diagnoses());
}
