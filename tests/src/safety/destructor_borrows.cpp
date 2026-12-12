#include <rstd/test/gtest.hpp>

import rstd;
import lito.test.support.safety;
import lito.test.support.project;

using namespace rstd::literals;
using lito_test::ProjectFile;
using lito_test::SafetyBuild;

TEST_F(SafetyBuild, TracksDestructorBorrows) {
    const ProjectFile files[] = {
        { "lito.toml"_str, R"toml([package]
name = "destructor-borrows"
version = "0.1.0"

[lib]
name = "destructor-borrows"
module = "destructor.borrows"
archive = "destructor-borrows"
sources = ["lib.cppm", "probe.cpp"]

[profile.ci]
inherits = "debug"
safety = true
exceptions = true
)toml"_str },
        { "lib.cppm"_str, "export module destructor.borrows;\n"_str },
        { "probe.cpp"_str, R"cpp(struct [[safety::borrowed]] View {
    int read() const noexcept;
};

struct Source {
    View borrow() const noexcept [[clang::lifetimebound]];
    void invalidate() noexcept;
};

struct Observer {
    View view;
    ~Observer() { (void)view.read(); }
};

struct Empty {
    View view;
    ~Empty() {}
};

struct Selective {
    View observed;
    View ignored;
    ~Selective() { (void)observed.read(); }
};

struct Nested { Observer inner; };
struct Opaque {
    View view;
    ~Opaque();
};

void observe(const int*) noexcept;
struct PointerObserver {
    const int* ptr;
    void finish() const { observe(ptr); }
    ~PointerObserver() { finish(); }
};

struct ClearsView {
    View view;
    ~ClearsView() { view = {}; }
};

struct MayThrow { MayThrow(); };

struct [[safety::owner]] Owner {
    int value;
    Owner(Owner&&);
};

void save(const Source& source [[clang::lifetime_capture_by(target)]], Observer& target) noexcept;
void may_throw();
void cannot_throw() noexcept;

void source_outlives_observer() {
    Source source;
    Observer observer{source.borrow()};
    may_throw();
}

void trivial_view_ends_at_last_read() {
    View view;
    {
        Source source;
        view = source.borrow();
        (void)view.read();
    }
}

void empty_destructor() {
    Empty holder{};
    Source source;
    holder.view = source.borrow();
    may_throw();
}

void overwrite_only_destructor() {
    ClearsView holder{};
    Source local;
    holder.view = local.borrow();
}

void clear_pointer() {
    PointerObserver holder{};
    int local = 1;
    holder.ptr = &local;
    holder.ptr = nullptr;
}

void only_observed_field_matters() {
    Source stable;
    Selective holder{stable.borrow(), {}};
    Source local;
    holder.ignored = local.borrow();
}

void clear_before_exit() {
    Observer observer{};
    Source local;
    observer.view = local.borrow();
    cannot_throw();
    observer.view = View{};
}

void replace_entire_observer() {
    Source stable;
    Observer observer{};
    Source local;
    save(local, observer);
    observer = Observer{stable.borrow()};
}

void caught_before_destruction() {
    Observer observer{};
    Source local;
    observer.view = local.borrow();
    try {
        may_throw();
    } catch (...) {
        observer.view = View{};
        return;
    }
    observer.view = View{};
}
)cpp"_str },
    };
    ASSERT_TRUE(project(files));
    ASSERT_TRUE(passes());
    ASSERT_TRUE(append_probe(R"cpp(
void source_declared_later() {
    Observer observer{}; // expect: safety: destructor may use an invalidated borrow
    Source local;
    observer.view = local.borrow();
}

void captured_from_inner_scope() {
    Observer observer{}; // expect: safety: destructor may use an invalidated borrow
    {
        Source local;
        save(local, observer);
    }
}

void source_invalidated_before_drop() {
    Source source;
    Observer observer{source.borrow()}; // expect: safety: destructor may use an invalidated borrow
    source.invalidate();
}

void initialized_from_temporary() {
    Source source;
    auto observer = Observer{source.borrow()}; // expect: safety: destructor may use an invalidated borrow
    source.invalidate();
}

void lifetime_extended_holder() {
    Source source;
    const Observer& observer = Observer{source.borrow()}; // expect: safety: destructor may use an invalidated borrow
    source.invalidate();
}

void move_while_observed(Owner owner) {
    PointerObserver holder{&owner.value};
    Owner moved(static_cast<Owner&&>(owner)); // expect: safety: cannot move an owner while a borrow is still live
}

void temporary_source() {
    Observer observer{Source{}.borrow()}; // expect: safety: destructor may use an invalidated borrow
}

void reset_different_field() {
    Selective holder{}; // expect: safety: destructor may use an invalidated borrow
    Source local;
    holder.observed = local.borrow();
    holder.ignored = View{};
}

void nested_member_destructor() {
    Source source;
    Nested holder{{source.borrow()}}; // expect: safety: destructor may use an invalidated borrow
    source.invalidate();
}

void opaque_destructor() {
    Source source;
    Opaque holder{source.borrow()}; // expect: safety: destructor may use an invalidated borrow
    source.invalidate();
}

void conditional_reset(bool clear) {
    Observer observer{}; // expect: safety: destructor may use an invalidated borrow
    Source local;
    observer.view = local.borrow();
    if (clear) observer.view = View{};
}

void early_return_skips_reset(bool stop) {
    Observer observer{}; // expect: safety: destructor may use an invalidated borrow
    Source local;
    observer.view = local.borrow();
    if (stop) return;
    observer.view = View{};
}

void unwinding_skips_reset() {
    Observer observer{}; // expect: safety: destructor may use an invalidated borrow
    Source local;
    observer.view = local.borrow();
    may_throw();
    observer.view = View{};
}

void indirect_pointer_read() {
    PointerObserver holder{}; // expect: safety: destructor may use an invalidated borrow
    int local = 1;
    holder.ptr = &local;
}

void throwing_constructor_skips_reset() {
    Observer observer{}; // expect: safety: destructor may use an invalidated borrow
    Source local;
    observer.view = local.borrow();
    MayThrow operation;
    observer.view = View{};
}

void throw_to_outer_handler() {
    try {
        Observer observer{}; // expect: safety: destructor may use an invalidated borrow
        Source local;
        observer.view = local.borrow();
        throw 1;
    } catch (...) {}
}
)cpp"_str));
    ASSERT_TRUE(diagnoses());
}
