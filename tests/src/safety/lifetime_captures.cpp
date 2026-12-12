#include <rstd/test/gtest.hpp>

import rstd;
import lito.test.support.safety;
import lito.test.support.project;

using namespace rstd::literals;
using lito_test::ProjectFile;
using lito_test::SafetyBuild;

TEST_F(SafetyBuild, TracksLifetimeCapturesAcrossModules) {
    const ProjectFile files[] = {
        { "lito.toml"_str, R"toml([package]
name = "lifetime-captures"
version = "0.1.0"
[lib]
name = "lifetime-captures"
module = "lifetime.captures"
archive = "lifetime-captures"
sources = ["lib.cppm", "impl.cpp", "probe.cpp"]
[profile.ci]
inherits = "debug"
safety = true
)toml"_str },
        { "lib.cppm"_str, R"cpp(export module lifetime.captures;

export struct Box {
    const int* pointer {};
    int read() const;
#if __has_cpp_attribute(clang::lifetime_capture_by_this)
    void set(const int& source [[clang::lifetime_capture_by_this]]);
#else
    void set(const int& source [[clang::lifetime_capture_by(this)]]);
#endif
};

export void save(const int& source [[clang::lifetime_capture_by(out)]], Box& out);
export void save_pointer(const int* source [[clang::lifetime_capture_by(out)]], Box* out);
export struct [[safety::borrowed]] View {
    static View from_ref(const int& source [[clang::lifetimebound]]);
};
export void save_view(View source [[clang::lifetime_capture_by(out)]], Box& out);
export void save_both(Box& first, Box& second,
                      const int& source [[clang::lifetime_capture_by(first, second)]]);
#if __has_cpp_attribute(clang::lifetime_capture_by_global)
export void save_global(const int& source [[clang::lifetime_capture_by_global]]);
export void save_unknown(const int& source [[clang::lifetime_capture_by_unknown]]);
#else
export void save_global(const int& source [[clang::lifetime_capture_by(global)]]);
export void save_unknown(const int& source [[clang::lifetime_capture_by(unknown)]]);
#endif
export void forward_save(Box& out, const int& source);
export Box wrap(const int& source);

export struct Source {
    int value;
    void store(Box& out) const [[clang::lifetime_capture_by(out)]];
};

export struct Captured {
    const int* pointer;
#if __has_cpp_attribute(clang::lifetime_capture_by_this)
    Captured(const int& source [[clang::lifetime_capture_by_this]]);
#else
    Captured(const int& source [[clang::lifetime_capture_by(this)]]);
#endif
};

export template<class T>
void save_to(T& out, const int& source [[clang::lifetime_capture_by(out)]]);
)cpp"_str },
        { "impl.cpp"_str, R"cpp(module lifetime.captures;

void forward_save(Box& out, const int& source) { save(source, out); }
Box wrap(const int& source) {
    Box box;
    save(source, box);
    return box;
}
)cpp"_str },
        { "probe.cpp"_str, R"cpp(import lifetime.captures;

static const int stable = 42;
static Box saved;

int use_while_alive() {
    int local = 1;
    Box box;
    save(local, box);
    return box.read();
}

int view_copy_borrows_source() {
    int local = 1;
    Box box;
    {
        auto view = View::from_ref(local);
        save_view(view, box);
    }
    return box.read();
}

Box keep_caller_source(const int& source) {
    Box box;
    forward_save(box, source);
    return box;
}

Box replace_after_capture() {
    int local = 1;
    Box box;
    save(local, box);
    box = Box{&stable};
    return box;
}

void save_static() {
    save(stable, saved);
    save_global(stable);
    save_unknown(stable);
}

void declared_target(const int& x [[clang::lifetime_capture_by(out)]], Box& out);
void declared_target(const int& source, Box& renamed) { renamed.pointer = &source; }

void write_either(bool choose, Box& a, Box& b,
                  const int& source [[clang::lifetime_capture_by(a, b)]]) {
    if (choose) a.pointer = &source;
    else b.pointer = &source;
}
)cpp"_str },
    };
    ASSERT_TRUE(project(files));
    ASSERT_TRUE(passes());
    ASSERT_TRUE(append_probe(R"cpp(
Box return_captured_local() {
    int local = 1;
    Box box;
    save(local, box);
    return box; // expect: safety: returning a borrow of a local object
}

int read_after_source_dies() {
    Box box;
    {
        int local = 1;
        save(local, box);
    }
    return box.read(); // expect: safety: use of a potentially invalidated borrow
}

int read_after_temporary_dies() {
    Box box;
    save(7, box);
    return box.read(); // expect: safety: use of a potentially invalidated borrow
}

int read_after_forwarded_source_dies() {
    Box box;
    {
        int local = 1;
        forward_save(box, local);
    }
    return box.read(); // expect: safety: use of a potentially invalidated borrow
}

int read_after_view_source_dies() {
    Box box;
    {
        int local = 1;
        save_view(View::from_ref(local), box);
    }
    return box.read(); // expect: safety: use of a potentially invalidated borrow
}

Box return_pointer_capture() {
    int local = 1;
    Box box;
    save_pointer(&local, &box);
    return box; // expect: safety: returning a borrow of a local object
}

Box previous_capture_still_possible() {
    int local = 1;
    Box box;
    save(local, box);
    save(stable, box);
    return box; // expect: safety: returning a borrow of a local object
}

void write_output(Box& out) {
    int local = 1;
    forward_save(out, local); // expect: safety: storing a borrow in an output that may outlive its source
}

Box return_forwarded_local() {
    int local = 1;
    return wrap(local); // expect: safety: returning a borrow of a local object
}

void write_global() {
    int local = 1;
    save(local, saved); // expect: safety: storing a borrow that may not outlive static storage
    save_global(local); // expect: safety: storing a borrow that may not outlive static storage
    save_unknown(local); // expect: safety: storing a borrow that may not outlive static storage
}

Box receiver_captures() {
    int local = 1;
    Box box;
    box.set(local);
    return box; // expect: safety: returning a borrow of a local object
}

Captured constructor_captures() {
    int local = 1;
    return Captured(local); // expect: safety: returning a borrow of a local object
}

Box capture_receiver() {
    Source local{1};
    Box box;
    local.store(box);
    return box; // expect: safety: returning a borrow of a local object
}

Box capture_in_first_argument() {
    int local = 1;
    Box box;
    save_to(box, local);
    return box; // expect: safety: returning a borrow of a local object
}

Box capture_in_both(bool choose) {
    int local = 1;
    Box a, b;
    save_both(a, b, local);
    if (choose) return a; // expect: safety: returning a borrow of a local object
    return b; // expect: safety: returning a borrow of a local object
}

void wrong_target(const int& source [[clang::lifetime_capture_by(out)]], Box& out, Box& other) {
    other.pointer = &source; // expect: safety: borrow is stored outside the declared capture targets
}

void wrong_global(const int& source [[clang::lifetime_capture_by(out)]], Box& out) {
    saved.pointer = &source; // expect: safety: borrow is stored outside the declared capture targets
}
)cpp"_str));
    ASSERT_TRUE(diagnoses());
}
