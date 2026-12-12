#include <rstd/test/gtest.hpp>

import rstd;
import lito.test.support.safety;
import lito.test.support.project;

using namespace rstd::literals;
using lito_test::ProjectFile;
using lito_test::SafetyBuild;

TEST_F(SafetyBuild, TracksLockGuardLifetimes) {
    auto manifest = rstd_manifest(R"toml([package]
name = "lock-guards"
version = "0.1.0"

[lib]
name = "lock-guards"
module = "safety.guards"
sources = ["lib.cppm", "impl.cpp", "probe.cpp"]

[dependencies]
rstd-std = { path = "@RSTD_SOURCE@/src/std", pub = true }

[profile.ci]
inherits = "debug"
safety = true
)toml"_str);
    ASSERT_TRUE(manifest.is_some());
    const ProjectFile files[] = {
        { "lito.toml"_str, manifest->as_str() },
        { "lib.cppm"_str, R"cpp(export module safety.guards;
export import rstd;

export void wait_for_change(rstd::sync::Condvar& changed, rstd::sync::MutexGuard<int>& guard);
)cpp"_str },
        { "impl.cpp"_str, R"cpp(module safety.guards;

void wait_for_change(rstd::sync::Condvar& changed, rstd::sync::MutexGuard<int>& guard) {
    changed.wait(guard);
}
)cpp"_str },
        { "probe.cpp"_str, R"cpp(import safety.guards;

using rstd::ref;
using rstd::sync::Condvar;
using rstd::sync::Mutex;
using rstd::sync::MutexGuard;
using rstd::sync::RwLock;
using rstd::time::Duration;

MutexGuard<int> lock_caller_mutex(Mutex<int>& mutex) {
    return mutex.lock().unwrap();
}

int copy_before_wait(Mutex<int>& mutex, Condvar& changed) {
    auto guard = mutex.lock().unwrap();
    int value = *guard;
    changed.wait(guard);
    return value;
}

struct Snapshot { int count; };
Snapshot copy_snapshot(Mutex<Snapshot>& mutex) {
    return *mutex.lock().unwrap();
}

int borrow_again(Mutex<int>& mutex, Condvar& changed) {
    auto guard = mutex.lock_mut().unwrap();
    auto view = guard.deref();
    int before = view.get();
    wait_for_change(changed, guard);
    view = guard.deref();
    return before + view.get();
}

int wait_with_independent_guard(Mutex<int>& first, Mutex<int>& second, Condvar& changed) {
    auto guard = first.lock().unwrap();
    auto other = second.lock().unwrap();
    auto view = other.deref();
    changed.wait(guard);
    return view.get() + *guard;
}

int notify_preserves_borrow(Mutex<int>& mutex, Condvar& changed) {
    auto guard = mutex.lock().unwrap();
    auto view = guard.deref_mut();
    changed.notify_one();
    return view.get();
}

int move_after_last_use(Mutex<int>& mutex) {
    auto guard = mutex.try_lock().unwrap();
    auto view = guard.deref();
    int before = view.get();
    auto next = rstd::move(guard);
    return before + next.deref().get();
}

int read_then_write(RwLock<int>& lock) {
    int before;
    {
        auto reader = lock.read().unwrap();
        before = reader.deref().get();
    }
    auto writer = lock.write().unwrap();
    writer.deref_mut().get_mut() = before + 1;
    return writer.deref().get();
}
)cpp"_str },
    };
    ASSERT_TRUE(project(files));
    ASSERT_TRUE(passes());
    ASSERT_TRUE(append_probe(R"cpp(
MutexGuard<int> guard_of_local_mutex() {
    Mutex<int> mutex(1);
    return mutex.lock().unwrap(); // expect: safety: returning a borrow of a local object
}

rstd::sync::RwLockReadGuard<int> guard_of_local_rwlock() {
    RwLock<int> lock(1);
    return lock.try_read().unwrap(); // expect: safety: returning a borrow of a local object
}

ref<int> return_guard_data(Mutex<int>& mutex) {
    auto guard = mutex.lock().unwrap();
    return guard.deref(); // expect: safety: returning a borrow of a local object
}

int after_guard_destruction(Mutex<int>& mutex) {
    ref<int> view;
    {
        auto guard = mutex.lock().unwrap();
        view = guard.deref();
    }
    return view.get(); // expect: safety: use of a potentially invalidated borrow
}

int after_read_unlock(RwLock<int>& lock) {
    ref<int> view;
    {
        auto reader = lock.read().unwrap();
        view = reader.deref();
    }
    return view.get(); // expect: safety: use of a potentially invalidated borrow
}

int after_write_unlock(RwLock<int>& lock) {
    rstd::mut_ref<int> view;
    {
        auto writer = lock.try_write().unwrap();
        view = writer.deref_mut();
    }
    return view.get(); // expect: safety: use of a potentially invalidated borrow
}

int after_wait(Mutex<int>& mutex, Condvar& changed) {
    auto guard = mutex.lock().unwrap();
    auto view = guard.deref();
    changed.wait(guard);
    return view.get(); // expect: safety: use of a potentially invalidated borrow
}

int reference_after_wait(Mutex<int>& mutex, Condvar& changed) {
    auto guard = mutex.lock().unwrap();
    const int& value = *guard;
    changed.wait(guard);
    return value; // expect: safety: use of a potentially invalidated borrow
}

int after_wait_while(Mutex<int>& mutex, Condvar& changed) {
    auto guard = mutex.lock().unwrap();
    auto view = guard.deref_mut();
    changed.wait_while(guard, [](int value) { return value == 0; });
    return view.get(); // expect: safety: use of a potentially invalidated borrow
}

int unwrapped_reference_after_wait(Mutex<int>& mutex, Condvar& changed) {
    auto guard = mutex.lock().unwrap();
    const int& value = guard.deref().get();
    changed.wait(guard);
    return value; // expect: safety: use of a potentially invalidated borrow
}

int member_after_wait(Mutex<Snapshot>& mutex, Condvar& changed) {
    auto guard = mutex.lock().unwrap();
    const int& count = guard->count;
    changed.wait(guard);
    return count; // expect: safety: use of a potentially invalidated borrow
}

int projected_after_wait(Mutex<Snapshot>& mutex, Condvar& changed) {
    auto guard = mutex.lock().unwrap();
    const int& count = (*guard).count;
    changed.wait(guard);
    return count; // expect: safety: use of a potentially invalidated borrow
}

int mutable_reference_after_wait(Mutex<int>& mutex, Condvar& changed) {
    auto guard = mutex.lock().unwrap();
    int& value = guard.deref_mut().get_mut();
    changed.wait(guard);
    return value; // expect: safety: use of a potentially invalidated borrow
}

int temporary_guard(Mutex<int>& mutex) {
    auto view = mutex.lock().unwrap().deref();
    return view.get(); // expect: safety: use of a potentially invalidated borrow
}

int guard_outlives_lock(Mutex<int>& first) {
    auto guard = first.lock().unwrap(); // expect: safety: destructor may use an invalidated borrow
    Mutex<int> second(2);
    guard = second.lock().unwrap();
    return 0;
}

int after_timeout(Mutex<int>& mutex, Condvar& changed) {
    auto guard = mutex.lock().unwrap();
    auto view = guard.deref();
    auto result = changed.wait_timeout(guard, Duration::from_millis(rstd::u64(1)));
    if (result.timed_out()) return view.get(); // expect: safety: use of a potentially invalidated borrow
    return *guard;
}

int after_timed_wait_while(Mutex<int>& mutex, Condvar& changed) {
    auto guard = mutex.lock().unwrap();
    auto view = guard.deref();
    changed.wait_timeout_while(guard, Duration::from_millis(rstd::u64(1)),
                               [](int value) { return value == 0; });
    return view.get(); // expect: safety: use of a potentially invalidated borrow
}

int after_forwarded_wait(Mutex<int>& mutex, Condvar& changed) {
    auto guard = mutex.lock().unwrap();
    auto view = guard.deref();
    wait_for_change(changed, guard);
    return view.get(); // expect: safety: use of a potentially invalidated borrow
}

int move_with_live_borrow(Mutex<int>& mutex) {
    auto guard = mutex.lock().unwrap();
    auto view = guard.deref();
    auto next = rstd::move(guard); // expect: safety: cannot move an owner while a borrow is still live
    return view.get();
}

int after_replacement(Mutex<int>& first, Mutex<int>& second) {
    auto guard = first.lock().unwrap();
    auto view = guard.deref();
    guard = second.lock().unwrap();
    return view.get(); // expect: safety: use of a potentially invalidated borrow
}
)cpp"_str));
    ASSERT_TRUE(diagnoses());
}
