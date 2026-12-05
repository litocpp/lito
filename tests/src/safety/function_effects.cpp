#include <rstd/test/gtest.hpp>

import rstd;
import lito.test.support.safety;
import lito.test.support.project;

using namespace rstd::prelude;
using namespace rstd::literals;
using lito_test::ProjectFile;
using lito_test::SafetyBuild;

TEST_F(SafetyBuild, RechecksCallersWhenFunctionEffectsChange) {
    constexpr auto    implementation = R"cpp(module effect.model;

void update(Pair& value, int) { value.left.value = 1; }
void update(Pair& value, char) { value.@MODIFIED_FIELD@.value = 2; }

static void walk(Pair& value, bool again) {
    if (again) walk(value, false);
    else update(value, 'r');
}
void chain(Pair& value) { walk(value, true); }

static auto field_view(const Pair& value) -> View {
    const auto& token = value.@BORROWED_FIELD@;
    auto view = token.borrow();
    auto copy = view;
    return copy;
}
auto selected_view(const Pair& value) -> View { return field_view(value); }
)cpp"_str;
    const ProjectFile files[]        = {
        { "lib.cppm"_str, "export module effect.consumer;\n"_str },
        { "lito.toml"_str, R"toml([package]
name = "effect-consumer"
version = "0.1.0"
[lib]
name = "effect-consumer"
module = "effect.consumer"
archive = "effect-consumer"
sources = ["lib.cppm", "probe.cpp", "ordinary.cpp"]
[dependencies.effect-model]
path = "model"
[profile.ci]
inherits = "debug"
safety = true
)toml"_str },
        { "model/lito.toml"_str, R"toml([package]
name = "effect-model"
version = "0.1.0"
[lib]
name = "effect-model"
module = "effect.model"
archive = "effect-model"
sources = ["model.cppm", "model.cpp"]
)toml"_str },
        { "model/model.cppm"_str, R"cpp(export module effect.model;

export struct [[safety::borrowed]] View { int value; };
export struct Token {
    int value = 0;
    auto borrow() const [[clang::lifetimebound]] -> View { return View{value}; }
};
export struct Pair { Token left; Token right; Token slots[3]; };
export void update(Pair&, int);
export void update(Pair&, char);
export void chain(Pair&);
export void unavailable(Pair&);
export auto selected_view(const Pair& value [[clang::lifetimebound]]) -> View;
export auto unavailable_view(const Pair& value [[clang::lifetimebound]]) -> View;
export auto declared_view(const View& value [[clang::lifetimebound]]) -> View;
)cpp"_str },
        { "model/model.cpp"_str, implementation },
        { "ordinary.cpp"_str, R"cpp(import effect.model;

void ordinary(Pair& value) { value.right.value = 3; }
auto ordinary_view(const Pair& value) -> View { return value.left.borrow(); }
auto ordinary_reference(Pair& value) -> int& {
    [[unsafe]] { return value.slots[0].value; }
}
auto ordinary_pointer(Pair& value) -> int* {
    [[unsafe]] { return &value.slots[0].value; }
}
)cpp"_str },
        { "probe.cpp"_str, R"cpp(import effect.model;

void ordinary(Pair&);
auto ordinary_view(const Pair&) -> View;
auto ordinary_reference(Pair&) -> int&;
auto ordinary_pointer(Pair&) -> int*;

static void local(Pair& value) {
    if (false) value.left.value = 4;
    value.right.value = 4;
}

template<bool Left>
void template_effect(Pair& value) {
    if constexpr (Left) value.left.value = 5;
    else value.right.value = 6;
}

template<unsigned Index>
auto slot_view(const Pair& pair) -> View {
    [[unsafe]] { return pair.slots[Index].borrow(); }
}

static auto recursive_view(const Pair& pair, bool repeat) -> View {
    if (repeat) return recursive_view(pair, false);
    return ordinary_view(pair);
}

static auto identity_view(View view) -> View { return view; }

static auto nested_view(const Pair& pair) -> View {
    auto first = ordinary_view(pair);
    return identity_view(first);
}

static auto nested_declared_view(const Pair& pair) -> View {
    return declared_view(ordinary_view(pair));
}

static auto pointer_view(const Pair* pair) -> View {
    [[unsafe]] { return pair->left.borrow(); }
}

static void change_other_slot(Pair& pair) {
    [[unsafe]] { pair.slots[2].value = 19; }
}

int disjoint_overload() {
    Pair value;
    auto view = value.right.borrow();
    update(value, 0);
    return view.value;
}

int imported_effect() {
    Pair value;
    auto view = value.left.borrow();
    update(value, 'r');
    return view.value; // changed: safety: use of a potentially invalidated borrow
}

int recursive_effect() {
    Pair value;
    auto view = value.left.borrow();
    chain(value);
    return view.value; // changed: safety: use of a potentially invalidated borrow
}

int local_and_ordinary() {
    Pair value;
    auto view = value.left.borrow();
    ordinary(value);
    local(value);
    template_effect<false>(value);
    return view.value;
}

int projected_returns() {
    Pair value;
    auto direct = slot_view<0>(value);
    change_other_slot(value);
    int a = direct.value;
    auto forwarded = recursive_view(value, true);
    auto nested = nested_view(value);
    auto declared = nested_declared_view(value);
    auto through_pointer = pointer_view(&value);
    ordinary(value);
    return a + forwarded.value + nested.value + declared.value + through_pointer.value;
}

int changed_return_borrow() {
    Pair value;
    auto view = selected_view(value);
    ordinary(value);
    return view.value; // changed: safety: use of a potentially invalidated borrow
}

int native_reference_projection() {
    Pair value;
    auto& item = ordinary_reference(value);
    change_other_slot(value);
    unavailable(value);
    return item;
}

struct Block {
    int coefficients[64];
};

struct Component {
    Block block;
    auto coefficients() & [[clang::lifetimebound]] -> Block& { return block; }
};

static int advance(Block& block) {
    [[unsafe]] { return ++block.coefficients[0]; }
}

int assign_through_native_reference(Component& component, bool clear) {
    auto& block = component.coefficients();
    if (clear) block = Block{};
    return advance(block);
}
)cpp"_str },
    };
    ASSERT_TRUE(project(files));
    const auto write_implementation = [&](ref<str> modified_field, ref<str> borrowed_field) {
        auto modified =
            lito_test::replace_text(implementation, "@MODIFIED_FIELD@"_str, modified_field);
        auto source =
            lito_test::replace_text(modified.as_str(), "@BORROWED_FIELD@"_str, borrowed_field);
        return write_project("model/model.cpp"_str, source.as_str());
    };
    ASSERT_TRUE(write_implementation("right"_str, "left"_str));
    ASSERT_TRUE(passes());
    using PathBuf = rstd::path::PathBuf;
    auto directory =
        build_root("incremental"_str).join(PathBuf::from("safety-effects"_str).as_path());
    auto entries = rstd::fs::read_dir(directory.as_path());
    ASSERT_TRUE(entries.is_ok());
    auto index  = Option<PathBuf> {};
    auto recipe = Option<PathBuf> {};
    for (auto entry = entries->next(); entry.is_some(); entry = entries->next()) {
        ASSERT_TRUE(entry->is_ok());
        auto name = (*entry)->file_name().as_os_str().to_string_lossy();
        if (! name.as_str().ends_with(".json"_str)) continue;
        if (name.as_str().starts_with("index-"_str)) index = Some((*entry)->path());
        if (name.as_str().starts_with("tu-"_str)) recipe = Some((*entry)->path());
    }
    ASSERT_TRUE(index.is_some());
    ASSERT_TRUE(recipe.is_some());
    const auto modified_at = [](ref<rstd::path::Path> path) {
        return rstd::fs::metadata(path).unwrap().modified().unwrap();
    };
    auto index_time  = modified_at(index->as_path());
    auto recipe_time = modified_at(recipe->as_path());
    ASSERT_TRUE(passes());
    EXPECT_EQ(modified_at(index->as_path()), index_time);
    EXPECT_EQ(modified_at(recipe->as_path()), recipe_time);

    const auto make_obsolete = [](ref<str> original, ref<str> prefix) {
        auto version = original.split_once(prefix).unwrap().get<1>().split_once("\""_str);
        return lito_test::replace_text(original,
                                       rstd::format("{}{}\"", prefix, version->get<0>()).as_str(),
                                       rstd::format("{}0\"", prefix).as_str());
    };
    auto original_index  = rstd::fs::read_to_string(index->as_path());
    auto original_recipe = rstd::fs::read_to_string(recipe->as_path());
    ASSERT_TRUE(original_index.is_ok());
    ASSERT_TRUE(original_recipe.is_ok());
    auto obsolete_index =
        make_obsolete(original_index->as_str(), "\"version\":\"lito-safety-effects-v"_str);
    auto obsolete_recipe =
        make_obsolete(original_recipe->as_str(), "\"version\":\"lito-safety-recipes-v"_str);
    ASSERT_NE(original_index->as_str(), obsolete_index.as_str());
    ASSERT_NE(original_recipe->as_str(), obsolete_recipe.as_str());
    ASSERT_TRUE(rstd::fs::write(index->as_path(), obsolete_index.as_str().as_bytes()).is_ok());
    ASSERT_TRUE(rstd::fs::write(recipe->as_path(), obsolete_recipe.as_str().as_bytes()).is_ok());
    ASSERT_TRUE(passes());
    EXPECT_EQ(rstd::fs::read_to_string(index->as_path()).unwrap().as_str(),
              original_index->as_str());
    EXPECT_EQ(rstd::fs::read_to_string(recipe->as_path()).unwrap().as_str(),
              original_recipe->as_str());
    ASSERT_TRUE(rstd::fs::write(index->as_path(), "invalid cache content"_str.as_bytes()).is_ok());
    ASSERT_TRUE(passes());
    EXPECT_EQ(rstd::fs::read_to_string(index->as_path()).unwrap().as_str(),
              original_index->as_str());
    ASSERT_TRUE(write_implementation("left"_str, "right"_str));
    ASSERT_TRUE(diagnoses("// changed: "_str));
    ASSERT_TRUE(diagnoses("// changed: "_str, "clean"_str));
    ASSERT_TRUE(write_implementation("right"_str, "left"_str));
    ASSERT_TRUE(passes());
    ASSERT_TRUE(append_probe(R"cpp(
int invalidated_by_definitions() {
    Pair value;
    auto from_local = value.right.borrow();
    local(value);
    int a = from_local.value; // final: safety: use of a potentially invalidated borrow
    auto from_ordinary = value.right.borrow();
    ordinary(value);
    int b = from_ordinary.value; // final: safety: use of a potentially invalidated borrow
    auto from_module = value.right.borrow();
    update(value, 'r');
    return a + b + from_module.value; // final: safety: use of a potentially invalidated borrow
}

int missing_effect() {
    Pair value;
    auto view = value.left.borrow();
    unavailable(value);
    return view.value; // final: safety: use of a potentially invalidated borrow
}

int indirect_effect(void (*callback)(Pair&)) {
    Pair value;
    auto view = value.left.borrow();
    [[unsafe]] { callback(value); }
    return view.value; // final: safety: use of a potentially invalidated borrow
}

int indirect_receiver(void (Token::*callback)()) {
    Pair value;
    auto view = value.left.borrow();
    [[unsafe]] { (value.left.*callback)(); }
    return view.value; // final: safety: use of a potentially invalidated borrow
}

int projected_return_is_invalidated() {
    Pair value;
    auto view = selected_view(value);
    update(value, 0);
    return view.value; // final: safety: use of a potentially invalidated borrow
}

int nested_return_is_invalidated() {
    Pair value;
    auto view = nested_view(value);
    update(value, 0);
    return view.value; // final: safety: use of a potentially invalidated borrow
}

int native_source_goes_out_of_scope() {
    int* pointer = nullptr;
    {
        Pair value;
        pointer = ordinary_pointer(value);
    }
    [[unsafe]] {
        return *pointer; // final: safety: use of a potentially invalidated borrow
    }
}

int& native_reference_cannot_escape_after_assignment() {
    Pair value;
    auto& item = ordinary_reference(value);
    item = 1;
    return item; // final: safety: returning a borrow of a local object
}

struct [[safety::borrowed]] PointerView {
    const int* pointer;
};

struct Slot {
    int value;
    PointerView borrow() const [[clang::lifetimebound]] { return {&value}; }
};

PointerView view_replaced_through_reference(const Slot& caller) {
    auto view = caller.borrow();
    auto& alias = view;
    Slot local{1};
    alias = local.borrow();
    return alias; // final: safety: returning a borrow of a local object
}

static auto branch_view(const Pair& value, bool left) -> View {
    auto view = value.right.borrow();
    const auto& alias = view;
    if (left) view = value.left.borrow();
    return alias;
}

int branch_return_is_invalidated(bool left) {
    Pair value;
    auto view = branch_view(value, left);
    update(value, 0);
    return view.value; // final: safety: use of a potentially invalidated borrow
}

static auto incomplete_view(const Pair& value, bool left) -> View {
    if (left) return value.left.borrow();
    return unavailable_view(value);
}

int missing_return_summary(bool left) {
    Pair value;
    auto view = incomplete_view(value, left);
    ordinary(value);
    return view.value; // final: safety: use of a potentially invalidated borrow
}
)cpp"_str));
    ASSERT_TRUE(diagnoses("// final: "_str));
}
