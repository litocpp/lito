#include <rstd/test/gtest.hpp>
import rstd;
import lito.test.support.safety;
import lito.test.support.project;

using namespace rstd::literals;
using lito_test::ProjectFile;
using lito_test::SafetyBuild;

TEST_F(SafetyBuild, TracksIteratorBorrows) {
    auto manifest = rstd_manifest(R"toml([package]
name = "iterator-borrows"
version = "0.1.0"

[lib]
name = "iterator-borrows"
module = "iterator.borrows"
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
        { "lib.cppm"_str, R"cpp(export module iterator.borrows;
export import rstd.alloc;
)cpp"_str },
        { "probe.cpp"_str, R"cpp(import iterator.borrows;
using namespace rstd::prelude;
using namespace rstd::literals;

auto borrowed(slice<i32> input) {
    return input.iter().enumerate().take(3_usize);
}
auto owned() {
    auto v = alloc::vec::Vec<i32>::make();
    v.push(2_i32);
    return rstd::move(v).into_iter().map([](i32 n) { return n + 1_i32; });
}
auto captured_by_value(slice<i32> input) {
    auto count = 1_i32;
    return input.iter().map([count](auto n) { return *n + count; }).take(2_usize);
}
auto zipped_owned() {
    auto a = alloc::vec::Vec<i32>::make();
    auto b = alloc::vec::Vec<i32>::make();
    return rstd::iter::zip(rstd::move(a), rstd::move(b));
}
auto consumed(slice<i32> input) {
    auto count = 1_i32;
    return input.iter().map([&](auto n) { return *n + count; }).sum();
}
)cpp"_str },
    };
    ASSERT_TRUE(project(files));
    ASSERT_TRUE(passes());
    ASSERT_TRUE(append_probe(R"cpp(
auto escape() {
    auto v = alloc::vec::Vec<i32>::make();
    return v.iter().enumerate().take(3_usize); // expect: safety: returning a borrow of a local object
}
auto capture(slice<i32> input) {
    auto count = 1_i32;
    return input.iter().map([&](auto n) { return *n + count; }).take(2_usize); // expect: safety: returning a borrow of a local object
}
auto direct_capture(slice<i32> input) {
    auto count = 1_i32;
    return input.iter().map([&](auto n) { return *n + count; }); // expect: safety: returning a borrow of a local object
}
auto local_drain() {
    auto v = alloc::vec::Vec<i32>::make();
    return v.drain(); // expect: safety: returning a borrow of a local object
}
auto captured_predicate(alloc::vec::Vec<i32>& v) {
    auto limit = 2_i32;
    return v.extract_if(rstd::iter::RangeFull {}, [&](i32 n) { return n < limit; }); // expect: safety: returning a borrow of a local object
}
auto captured_split(slice<i32> input) {
    auto delimiter = 2_i32;
    return input.split([&](i32 n) { return n == delimiter; }); // expect: safety: returning a borrow of a local object
}
auto zipped(slice<i32> input) {
    auto v = alloc::vec::Vec<i32>::make();
    return rstd::iter::zip(input.iter(), input.iter(), v.iter()); // expect: safety: returning a borrow of a local object
}
auto zipped_with(slice<i32> input) {
    auto scale = 1_i32;
    return rstd::iter::zip_with([&](auto x, auto y) {return (*x + *y) * scale;}, input.iter(), input.iter()); // expect: safety: returning a borrow of a local object
}
auto local_chunks() {
    auto v = alloc::vec::Vec<i32>::make();
    return v.iter().array_chunks<2>(); // expect: safety: returning a borrow of a local object
}
auto invalidated() {
    auto v = alloc::vec::Vec<i32>::with_capacity(1_usize);
    v.push(1_i32);
    auto it = v.iter().enumerate();
    v.reserve(100_usize);
    return rstd::move(it).count(); // expect: safety: use of a potentially invalidated borrow
}
)cpp"_str));
    ASSERT_TRUE(diagnoses());
}
