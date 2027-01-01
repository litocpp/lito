#include <rstd/test/gtest.hpp>
import rstd;
import lito.test.support.safety;
import lito.test.support.project;

using namespace rstd::literals;
using lito_test::ProjectFile;
using lito_test::SafetyBuild;

TEST_F(SafetyBuild, ChecksDisjointBorrowRanges) {
    auto manifest = rstd_manifest(R"toml([package]
name = "borrow-ranges"
version = "0.1.0"

[lib]
name = "borrow-ranges"
module = "borrow.ranges"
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
        { "lib.cppm"_str, R"cpp(export module borrow.ranges;
export import rstd.alloc;

export struct [[safety::borrowed]] Span {
    [[clang::annotate("safety::borrow_range"), clang::annotate("safety::borrow_transfer", -1, "", "")]]
    Span sub(unsigned start, unsigned count) const;
    [[safety::borrow_range]] Span wide(unsigned long long, unsigned long long) const;
    unsigned offset;
};

export [[clang::annotate("safety::disjoint", 0, 1)]]
void process(Span, Span);
export [[safety::borrow_range]] Span window(Span, unsigned start, unsigned count);
export void change_view(Span&);

export using Bytes = rstd::mut_ref<rstd::u8[]>;
export [[clang::annotate("safety::disjoint", 0, 1)]]
void process(Bytes, Bytes);
)cpp"_str },
        { "probe.cpp"_str, R"cpp(import borrow.ranges;
using namespace rstd::prelude;
using namespace rstd::literals;

void adjacent(Span s, unsigned n) {
    auto first = s.sub(2, 10);
    auto next = s.sub(12, 1);
    process(first, next);
    process(window(s, 0, 2), first);
    process(s.sub(n, 2), s.sub(0, n));
    process(s.sub(0, 0), s);
    process(first.sub(1, 2), s.sub(5, 1));
    if (n <= 4) process(s.sub(0, n), s.sub(4, 8));
}

void guarded(Span s, unsigned end, unsigned start) {
    if (end > start) return;
    process(s.sub(0, end), s.sub(start, 8));
}

void slices(Bytes s, usize mid) {
    process(s.subslice(0_usize, 2_usize), s.subslice(2_usize, 1_usize));
    process(s.subslice(usize(), mid), s.subslice(mid, 1_usize));
    auto [left, right] = s.split_at_mut(mid);
    process(left, right);
    auto parts = rstd::slice_::split_at_mut(s, mid);
    process(parts.get<1>(), parts.get<0>());
    process(left.subslice(usize(0), usize(1)), right);
    process(s.subslice(usize(0), usize(3)), s.subslice(usize(3), usize(4)));
}
)cpp"_str },
    };
    ASSERT_TRUE(project(files));
    ASSERT_TRUE(passes());
    ASSERT_TRUE(append_probe(R"cpp(
void overlap(Span s, unsigned n) {
    process(s.sub(0, 4), s.sub(3, 2)); // expect: safety: borrowed ranges are not proven disjoint
    process(s.sub(0, n), s.sub(8, 2)); // expect: safety: borrowed ranges are not proven disjoint
    process(s, s.sub(1, 2)); // expect: safety: borrowed ranges are not proven disjoint
    auto a = s.sub(3, 10);
    process(a.sub(2, 4), s.sub(7, 3)); // expect: safety: borrowed ranges are not proven disjoint
}

void overflow(Span s) {
    process(s.wide(~0ull, 2), s.wide(~0ull, 1)); // expect: safety: borrowed ranges are not proven disjoint
}

void stale(Span s, unsigned end, unsigned start) {
    if (end > start) return;
    ++end;
    process(s.sub(0, end), s.sub(start, 1)); // expect: safety: borrowed ranges are not proven disjoint
    auto first = s.sub(0, 2);
    change_view(first);
    process(first, s.sub(2, 1)); // expect: safety: borrowed ranges are not proven disjoint
    auto other = s.sub(0, 2);
    other.offset = 2;
    process(other, s.sub(2, 1)); // expect: safety: borrowed ranges are not proven disjoint
}

void loop(Span s, unsigned count) {
    auto current = s.sub(0, 1);
    for (unsigned i = 0; i < count; ++i) {
        process(current, s.sub(1, 1)); // expect: safety: borrowed ranges are not proven disjoint
        current = s.sub(1, 1);
    }
}

void merged(Span s, bool change) {
    auto a = s.sub(0, 4);
    if (change) a = s.sub(4, 4);
    process(a, s.sub(4, 1)); // expect: safety: borrowed ranges are not proven disjoint
}

void changed_bound(Bytes s, usize mid) {
    auto prefix = s.subslice(0_usize, mid);
    mid = 0_usize;
    process(prefix, s.subslice(mid, 1_usize)); // expect: safety: borrowed ranges are not proven disjoint
}

void duplicate_half(Bytes s, usize mid) {
    auto [left, right] = s.split_at_mut(mid);
    process(left, left); // expect: safety: borrowed ranges are not proven disjoint
    auto other = s.split_at_mut(usize(2));
    process(left, other.get<1>()); // expect: safety: borrowed ranges are not proven disjoint
}

void aliases(Span s) {
    auto v = s.sub(0, 1);
    auto& alias = v;
    alias = s.sub(1, 1);
    process(v, s.sub(1, 1)); // expect: safety: borrowed ranges are not proven disjoint
    auto other = s.sub(0, 1);
    const auto& saved = other;
    other = s.sub(1, 1);
    process(saved, s.sub(1, 1)); // expect: safety: borrowed ranges are not proven disjoint
}

void changed_part(Bytes s, usize mid) {
    auto parts = s.split_at_mut(mid);
    parts.get<0>() = parts.get<1>();
    process(parts.get<0>(), parts.get<1>()); // expect: safety: borrowed ranges are not proven disjoint
}

void after_growth() {
    auto values = alloc::vec::Vec<u8>::with_capacity(usize(1));
    values.push(u8(1));
    auto [left, right] = values.as_mut_slice().split_at_mut(usize(1));
    values.reserve(usize(1000));
    process(left, right); // expect: safety: use of a potentially invalidated borrow
}
)cpp"_str));
    ASSERT_TRUE(diagnoses());
    ASSERT_TRUE(write_project("probe.cpp"_str, R"cpp(import borrow.ranges;

[[clang::annotate("safety::disjoint", 0, 0)]] void repeated(Span, Span); // expect: safety: duplicate parameter index for 'safety::disjoint'
[[safety::borrow_range]] Span wrong(int, unsigned, unsigned); // expect: safety: expected a source view for 'safety::borrow_range'
)cpp"_str));
    ASSERT_TRUE(diagnoses());
}
