#include <rstd/test/gtest.hpp>

import rstd;
import lito.test.support.safety;
import lito.test.support.project;

using namespace rstd::prelude;
using namespace rstd::literals;
using lito_test::ProjectFile;
using lito_test::SafetyBuild;

TEST_F(SafetyBuild, RechecksObjectLifetimeEffectsAcrossModules) {
    constexpr auto implementation = R"cpp(module;
#include <new>
module lifetime.effects;
import rstd.basic;

void place(void* storage, int value) { [[unsafe]] { new (storage) Payload(value); } }
void begin(Payload* object, int value) { [[unsafe]] { rstd::construct_at(object, value); } }
void replace(Payload* old, Payload* fresh) {
    [[unsafe]] {
        rstd::destroy_at(old);
        rstd::construct_at(fresh, 3);
    }
}
void retire(Payload* object) { [[unsafe]] { rstd::destroy_at(object); } }
void retire_both(Payload* first, Payload* second) {
    [[unsafe]] {
        rstd::destroy_at(first);
        rstd::destroy_at(second);
    }
}
void retire_if(Payload* object, bool condition) {
    if (condition) {
        [[unsafe]] { rstd::destroy_at(object); }
    }
}
void retire_left(Pair& objects) { [[unsafe]] { rstd::destroy_at(&objects.values[0]); } }
void retire_or_throw(int* value, bool fail) {
    if (fail) throw 1;
    using Int = int;
    [[unsafe]] { value->~Int(); }
}
)cpp"_str;
    auto           manifest       = rstd_manifest(R"toml([package]
name = "safety-lifetime-effects"
version = "0.1.0"
standard = "c++23"
[lib]
name = "safety-lifetime-effects"
module = "lifetime.effects"
archive = "lifetime-effects"
sources = ["model.cppm", "model.cpp", "ordinary.cpp", "probe.cpp"]
[dependencies.rstd-basic]
path = '@RSTD_SOURCE@/src/basic'
[profile.ci]
inherits = "debug"
safety = true
exceptions = true
)toml"_str);
    if (manifest.is_none()) GTEST_SKIP() << "rstd sources are unavailable (LITO_TEST_RSTD_SOURCE)";
    const ProjectFile files[] = {
        { "lito.toml"_str, manifest->as_str() },
        { "model.cppm"_str, R"cpp(export module lifetime.effects;

export struct Payload {
    int value;
    explicit Payload(int n): value(n) { if (n < 0) throw n; }
};

export struct Pair { Payload values[2] { Payload(0), Payload(0) }; };
export void place(void*, int);
export void begin(Payload*, int);
export void replace(Payload*, Payload*);
export void retire(Payload*);
export void retire_both(Payload*, Payload*);
export void retire_if(Payload*, bool);
export void retire_left(Pair&);
export void retire_or_throw(int*, bool);
export void update(Payload*);
)cpp"_str },
        { "model.cpp"_str, implementation },
        { "ordinary.cpp"_str, R"cpp(import lifetime.effects;
void retire_indirect(Payload* object) { retire(object); }
)cpp"_str },
        { "probe.cpp"_str, R"cpp(import lifetime.effects;

void retire_indirect(Payload*);

static void start_local(Payload* object) { begin(object, 1); }

int replacement() {
    alignas(Payload) unsigned char storage[sizeof(Payload)];
    [[unsafe]] {
        auto* object = reinterpret_cast<Payload*>(storage);
        start_local(object);
        replace(object, object);
        return object->value;
    }
}

int placement() {
    alignas(Payload) unsigned char storage[sizeof(Payload)];
    [[unsafe]] {
        place(storage, 3);
        return reinterpret_cast<Payload*>(storage)->value;
    }
}

int independent() {
    Pair pair;
    retire_left(pair);
    [[unsafe]] { return pair.values[1].value; }
}

int early_throw_preserves_object(bool fail) {
    int value = 1;
    try { retire_or_throw(&value, fail); }
    catch (...) { return value; }
    return 0;
}

int changes_with_provider() {
    Payload value(2);
    update(&value);
    return value.value; // incremental: safety: access outside the lifetime of an object
}
)cpp"_str },
    };
    ASSERT_TRUE(project(files));
    const auto write_update = [&](ref<str> body) {
        auto source = String::make(implementation);
        source.push_str(body);
        return write_project("model.cpp"_str, source.as_str());
    };
    ASSERT_TRUE(write_update("void update(Payload* object) { begin(object, 4); }\n"_str));
    ASSERT_TRUE(passes());
    ASSERT_TRUE(write_update("void update(Payload* object) { retire(object); }\n"_str));
    ASSERT_TRUE(diagnoses("// incremental: "_str));
    ASSERT_TRUE(diagnoses("// incremental: "_str, "clean"_str));
    ASSERT_TRUE(write_update("void update(Payload* object) { begin(object, 4); }\n"_str));
    ASSERT_TRUE(append_probe(R"cpp(
int use_after_retire() {
    Payload value(1);
    retire_indirect(&value);
    return value.value; // expected: safety: access outside the lifetime of an object
}

int perhaps_retired(bool condition) {
    Payload value(1);
    retire_if(&value, condition);
    return value.value; // expected: safety: access outside the lifetime of an object
}

int use_after_retiring_field() {
    Pair pair;
    retire_left(pair);
    [[unsafe]] { return pair.values[0].value; } // expected: safety: access outside the lifetime of an object
}

void two_destructions() {
    Payload value(1);
    retire_both(&value, &value); // expected: safety: access outside the lifetime of an object
}

int init_failed() {
    Payload value(1);
    try {
        begin(&value, -1);
    } catch (...) {
        return value.value; // expected: safety: access outside the lifetime of an object
    }
    return 0;
}

int placement_failed() {
    Payload value(1);
    try {
        place(&value, -1);
    } catch (...) {
        return value.value; // expected: safety: access outside the lifetime of an object
    }
    return 0;
}
)cpp"_str));
    ASSERT_TRUE(diagnoses("// expected: "_str));
}
