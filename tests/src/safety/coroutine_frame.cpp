#include <rstd/test/gtest.hpp>

import rstd;
import lito.test.support.safety;
import lito.test.support.project;

using namespace rstd::prelude;
using namespace rstd::literals;
using lito_test::ProjectFile;
using lito_test::SafetyBuild;

TEST_F(SafetyBuild, TracksCoroutineFrameAndCaptureLifetimes) {
    auto manifest = rstd_manifest(R"toml([package]
name = "safety-coroutine-frame"
version = "0.1.0"
standard = "c++23"
[lib]
name = "safety-coroutine-frame"
module = "safety.coroutines"
archive = "safety-coroutine-frame"
sources = ["lib.cppm", "producer.cpp", "probe.cpp"]

# Uses the selected C++ runtime for the throwing-constructor probe.
[[test]]
name = "safety-coroutine-runtime"
sources = ["runtime.cpp"]
[dependencies.rstd-std]
path = '@RSTD_SOURCE@/src/std'
[profile.ci]
inherits = "debug"
safety = true
exceptions = true
)toml"_str);
    if (manifest.is_none()) GTEST_SKIP() << "rstd sources are unavailable (LITO_TEST_RSTD_SOURCE)";
    constexpr auto    producer = R"cpp(module safety.coroutines;
import rstd;

auto read_external(const int& source) -> rstd::async::coro<int> {
    co_await rstd::async::yield_now();
    co_return source;
}

static auto capture_value(int value) -> rstd::async::coro<int> {
    co_await rstd::async::yield_now();
    co_return value;
}

auto ValueSource::into_task() && -> rstd::async::coro<int> {
    return capture_value(value);
}

auto CapturedReceiver::into_task() && -> rstd::async::coro<int> {
    co_await rstd::async::yield_now();
    co_return value;
}

auto CapturedReceiver::forward() const -> rstd::async::coro<int> {
    return capture_value(value); // forward target
}

static auto pass_task(rstd::async::coro<int> task) -> rstd::async::coro<int> {
    return rstd::move(task);
}

auto CapturedReceiver::forward_twice() const -> rstd::async::CoroFuture<int> {
    auto task = pass_task(forward());
    return rstd::async::into_future(rstd::move(task));
}
)cpp"_str;
    const ProjectFile files[]  = {
        { "lito.toml"_str, manifest->as_str() },
        { "lib.cppm"_str, R"cpp(export module safety.coroutines;
import rstd;

export auto read_external(const int& source) -> rstd::async::coro<int>;

export struct ValueSource {
    int value;
    auto into_task() && -> rstd::async::coro<int>;
};

export struct CapturedReceiver {
    int value;
    auto into_task() && -> rstd::async::coro<int>;
    auto forward() const -> rstd::async::coro<int>;
    auto forward_twice() const -> rstd::async::CoroFuture<int>;
};
)cpp"_str },
        { "producer.cpp"_str, producer },
        { "runtime.cpp"_str, R"cpp(import rstd;

using namespace rstd;

namespace
{

int entered;
int argument_drops;
int local_drops;
int resumed_value;
int failed_drops;
int canceled_entered;

struct FrameArgument {
    bool armed = true;

    FrameArgument() = default;
    FrameArgument(FrameArgument&& other) noexcept : armed(other.armed) { other.armed = false; }
    FrameArgument(const FrameArgument&) = delete;
    ~FrameArgument() { if (armed) ++argument_drops; }
};

struct [[safety::borrowed]] View {
    const int* value;
    auto read() const -> int {
        [[unsafe]] { return *value; }
    }
};

struct Local {
    int value;
    auto borrow() const [[clang::lifetimebound]] -> View { return { &value }; }
    ~Local() { ++local_drops; }
};

auto work(FrameArgument) -> async::coro<int> {
    Local local {41};
    auto view = local.borrow();
    ++entered;
    co_await async::yield_now();
    resumed_value = view.read();
    co_return resumed_value + 1;
}

struct Pending {
    using Output = void;
    auto poll(mut_ref<Pending>, task::Context&) -> task::Poll<void> {
        return task::Poll<void>::Pending();
    }
};

auto wait_for_abort() -> async::coro<void> {
    Local local {0};
    ++canceled_entered;
    co_await Pending {};
}

struct Throws {
    Throws() { throw 7; }
    ~Throws() { ++failed_drops; }
};

auto recover() -> async::coro<int> {
    try {
        Local local {0};
        co_await async::yield_now();
        Throws failure;
    } catch (int value) {
        co_return value;
    }
    co_return -1;
}

} // namespace

int main() {
    {
        auto unstarted = work(FrameArgument {});
    }
    if (entered != 0 || argument_drops != 1 || local_drops != 0) return 1;

    auto context = task::Context::from_waker(task::Waker::noop());
    {
        auto future = work(FrameArgument {}).into_future();
        auto first = future.poll(mut_ref<decltype(future)>::from_ref(future), context);
        if (! first.is_pending() || entered != 1 || resumed_value != 0 || local_drops != 0)
            return 2;
    }
    if (argument_drops != 2 || local_drops != 1 || resumed_value != 0) return 3;

    {
        auto future = work(FrameArgument {}).into_future();
        if (! future.poll(mut_ref<decltype(future)>::from_ref(future), context).is_pending()) return 4;
        auto finished = future.poll(mut_ref<decltype(future)>::from_ref(future), context);
        if (! finished.is_ready() || finished.value() != 42 || resumed_value != 41) return 5;
        if (argument_drops != 3 || local_drops != 2) return 6;
    }

    auto runtime = async::RuntimeBuilder::current_thread().build().unwrap();
    if (runtime.block_on(recover()) != 7 || local_drops != 3 || failed_drops != 0) return 7;

    auto joined = runtime.spawn(wait_for_abort());
    for (int retries = 0; retries < 10 && ! canceled_entered; ++retries)
        runtime.block_on(async::yield_now());
    if (canceled_entered != 1) return 8;
    joined.abort();
    auto result = runtime.block_on(rstd::move(joined));
    if (! result.is_err() || ! result.unwrap_err().is_aborted() || local_drops != 4) return 9;
}
)cpp"_str },
        { "probe.cpp"_str, R"cpp(import rstd;
import safety.coroutines;

struct [[safety::borrowed]] FrameView {
    const int* value;
    auto read() const -> int {
        [[unsafe]] { return *value; }
    }
};

struct FrameCell {
    int value;
    auto view() const [[clang::lifetimebound]] -> FrameView { return { &value }; }
    void set(int next) { value = next; }
};

auto read_view(FrameView view) -> rstd::async::coro<int> {
    co_await rstd::async::yield_now();
    co_return view.read();
}

auto forward_view(const FrameCell& cell) -> rstd::async::coro<int> {
    auto view = cell.view();
    return read_view(view);
}

struct RawTask {
    struct promise_type;
    using Handle = std::coroutine_handle<promise_type>;

    struct promise_type {
        int value = 17;
        auto get_return_object() noexcept -> RawTask { return {Handle::from_promise(*this)}; }
        auto initial_suspend() noexcept { return std::suspend_always{}; }
        auto final_suspend() noexcept { return std::suspend_always{}; }
        auto borrow() const [[clang::lifetimebound]] -> FrameView { return { &value }; }
        void return_void() noexcept {}
        void unhandled_exception() noexcept {}
    };

    Handle handle;
};

auto raw_task() -> RawTask {
    co_await std::suspend_always{};
    co_return;
}

void resume_then_destroy() {
    auto typed = raw_task().handle;
    auto erased = std::coroutine_handle<>::from_address(typed.address());
    while (! erased.done()) typed.resume();
    erased.destroy();
}

int live_promise_pointer() {
    auto handle = raw_task().handle;
    const auto* promise = rstd::addressof(handle.promise());
    int value;
    [[unsafe]] { value = promise->value; }
    handle.destroy();
    return value;
}

void maybe_destroy_and_clear(bool cancel) {
    auto handle = raw_task().handle;
    if (cancel) {
        handle.destroy();
        handle = nullptr;
    }
    if (handle) {
        while (! handle.done()) handle.resume();
        handle.destroy();
    }
}

void discard_before_external_becomes_dead() {
    int source = 4;
    auto task = read_external(source);
}

int run_while_external_is_alive() {
    int source = 4;
    auto task = read_external(source);
    return rstd::async::block_on(rstd::move(task));
}

int temporary_capture_in_full_expression() {
    return rstd::async::block_on(read_external(4));
}

int temporary_closure_in_full_expression() {
    return rstd::async::block_on([value = 4]() -> rstd::async::coro<int> {
        co_await rstd::async::yield_now();
        co_return value;
    }());
}

auto transfer_from_temporary_receiver() -> rstd::async::coro<int> {
    return ValueSource{4}.into_task();
}

auto close_tcp_stream(rstd::net::TcpStream stream) {
    return rstd::move(stream).close();
}

int resume_forwarded_temporary() {
    return rstd::async::block_on(CapturedReceiver{4}.forward_twice());
}

auto escape_forwarded_receiver() -> rstd::async::CoroFuture<int> {
    return CapturedReceiver{4}.forward_twice(); // expect: safety: coroutine can outlive a captured local borrow
}

#if defined(__unix__) || defined(__APPLE__)
auto close_unix_stream(rstd::net::UnixStream stream) {
    return rstd::move(stream).close();
}
#endif

auto change_after_suspension(FrameCell& cell) -> rstd::async::coro<void> {
    co_await rstd::async::yield_now();
    cell.value = 9;
}

namespace unrelated {
template<typename T>
struct mut_ref {
    static auto from_ref(T&) -> rstd::mut_ref<T>;
};
}

void poll_unrelated(rstd::task::Context& context) {
    auto expired = read_external(4).into_future();
    int n = 1;
    auto live = read_external(n).into_future();
    live.poll(unrelated::mut_ref<decltype(expired)>::from_ref(expired), context);
}

int building_frame_does_not_invalidate() {
    FrameCell cell {7};
    auto old = cell.view();
    auto pending = change_after_suspension(cell);
    return old.read();
}
)cpp"_str },
    };
    ASSERT_TRUE(project(files));
    ASSERT_TRUE(passes());
    ASSERT_TRUE(runs_test());
    auto updated = lito_test::replace_text(producer,
                                           "return capture_value(value); // forward target"_str,
                                           "return read_external(value);"_str);
    ASSERT_TRUE(write_project("producer.cpp"_str, updated.as_str()));
    ASSERT_TRUE(diagnoses());
    ASSERT_TRUE(append_probe(R"cpp(
void resume_destroyed() {
    auto typed = raw_task().handle;
    std::coroutine_handle<> erased = typed;
    erased.destroy();
    typed.resume(); // expect: safety: coroutine handle operation requires a live suspended frame
}

void resume_after_final_suspend() {
    auto handle = raw_task().handle;
    while (! handle.done()) handle.resume();
    handle.resume(); // expect: safety: coroutine handle operation requires a live suspended frame
    handle.destroy();
}

void destroy_empty() {
    std::coroutine_handle<> empty{};
    empty.destroy(); // expect: safety: coroutine handle operation requires a live suspended frame
}

void destroy_twice() {
    auto typed = raw_task().handle;
    auto other = typed;
    other.destroy();
    typed.destroy(); // expect: safety: coroutine handle operation requires a live suspended frame
}

int stale_promise() {
    auto typed = raw_task().handle;
    auto& promise = typed.promise();
    auto erased = std::coroutine_handle<>::from_address(typed.address());
    erased.destroy();
    return promise.value; // expect: safety: use of a potentially invalidated borrow
}

int stale_promise_pointer() {
    auto handle = raw_task().handle;
    const auto* promise = rstd::addressof(handle.promise());
    handle.destroy();
    [[unsafe]] { return promise->value; } // expect: safety: use of a potentially invalidated borrow
}

int stale_promise_view() {
    auto typed = raw_task().handle;
    auto& promise = typed.promise();
    auto view = promise.borrow();
    auto erased = std::coroutine_handle<>::from_address(typed.address());
    erased.destroy();
    return view.read(); // expect: safety: use of a potentially invalidated borrow
}

auto return_frame_pointer() -> rstd::async::coro<const int*> {
    int local = 7;
    co_await rstd::async::yield_now();
    co_return &local; // expect: safety: returning a borrow of a coroutine frame
}

auto return_frame_view() -> rstd::async::coro<FrameView> {
    FrameCell cell {7};
    co_await rstd::async::yield_now();
    co_return cell.view(); // expect: safety: returning a borrow of a coroutine frame
}

int executing_frame_can_invalidate() {
    FrameCell cell {7};
    auto old = cell.view();
    auto pending = change_after_suspension(cell);
    rstd::async::block_on(rstd::move(pending));
    return old.read(); // expect: safety: use of a potentially invalidated borrow
}

auto read_ended_object_after_resume() -> rstd::async::coro<int> {
    rstd::mem::MaybeUninit<int> slot;
    auto& old = slot.write(9);
    [[unsafe]] { slot.assume_init_drop(); }
    co_await rstd::async::yield_now();
    co_return old; // expect: safety: access outside the lifetime of an object
}

auto escape_external_capture() -> rstd::async::coro<int> {
    int source = 7;
    return read_external(source); // expect: safety: coroutine can outlive a captured local borrow
}

auto escape_external_capture_through_adapter() -> rstd::async::CoroFuture<int> {
    int source = 7;
    return rstd::async::into_future(read_external(source)); // expect: safety: coroutine can outlive a captured local borrow
}

auto escape_temporary_receiver() -> rstd::async::coro<int> {
    return CapturedReceiver{4}.into_task(); // expect: safety: coroutine can outlive a captured local borrow
}

int resume_forwarded_view_after_invalidation() {
    FrameCell cell{4};
    auto task = forward_view(cell);
    cell.set(5);
    return rstd::async::block_on(rstd::move(task)); // expect: safety: use of a coroutine with an expired capture
}

void spawn_with_external_capture(rstd::async::Runtime& runtime) {
    int source = 9;
    auto task = read_external(source);
    auto detached = runtime.spawn(rstd::move(task)); // expect: safety: coroutine can outlive a captured local borrow
}

int poll_after_external_leaves_scope() {
    int outer = 1;
    auto task = read_external(outer);
    {
        int inner = 4;
        task = read_external(inner);
    }
    return rstd::async::block_on(rstd::move(task)); // expect: safety: use of a coroutine with an expired capture
}

int poll_after_temporary_is_destroyed() {
    auto task = read_external(4);
    return rstd::async::block_on(rstd::move(task)); // expect: safety: use of a coroutine with an expired capture
}

void poll_expired_capture(rstd::task::Context& context) {
    auto future = read_external(4).into_future();
    future.poll(rstd::mut_ref<decltype(future)>::from_ref(future), context); // expect: safety: use of a coroutine with an expired capture
}

void take_frame_twice() {
    int source = 4;
    auto task = read_external(source);
    auto first = task.into_future();
    auto second = task.into_future(); // expect: safety: use of a moved owner
}
)cpp"_str));
    ASSERT_TRUE(diagnoses());
}

TEST_F(SafetyBuild, TracksValueAndReferenceTraitDispatch) {
    auto manifest = rstd_manifest(R"toml([package]
name = "safety-trait-dispatch"
version = "0.1.0"
[lib]
name = "safety-trait-dispatch"
module = "safety.trait_dispatch"
archive = "safety-trait-dispatch"
sources = ["lib.cppm", "probe.cpp"]
[dependencies.rstd-std]
path = '@RSTD_SOURCE@/src/std'
[profile.ci]
inherits = "debug"
safety = true
)toml"_str);
    if (manifest.is_none()) GTEST_SKIP() << "rstd sources are unavailable (LITO_TEST_RSTD_SOURCE)";
    const ProjectFile files[] = {
        { "lito.toml"_str, manifest->as_str() },
        { "lib.cppm"_str, "export module safety.trait_dispatch;\n"_str },
        { "probe.cpp"_str, R"cpp(#include <rstd/macro.hpp>
import rstd;
using namespace rstd::prelude;
using rstd::sync::Arc;

struct Input {
    String content;
};

template<class Argument>
struct Dispatch {
    RSTD_TRAIT_METHODS(call);

    template<class Self, class Delegate = void>
    struct Api {
        using Trait = Dispatch;
        auto call(Argument input) const -> rstd::async::coro<int> {
            return rstd::trait_call<Method::call>(this, rstd::forward<Argument>(input));
        }
    };
};

template<class Argument>
struct Handler {
    auto call(Argument input) const -> rstd::async::coro<int> {
        co_return input.content.is_empty() ? 0 : 1;
    }
};

auto accept_owned_input() -> rstd::async::coro<int> {
    auto owner = Arc<dyn<Dispatch<Input>>>::make(Handler<Input>{});
    co_return co_await owner->call(Input{});
}
)cpp"_str },
    };
    ASSERT_TRUE(project(files));
    ASSERT_TRUE(passes());
    ASSERT_TRUE(append_probe(R"cpp(
auto initialize_borrowed() -> Arc<dyn<Dispatch<const Input&>>> {
    return Arc<dyn<Dispatch<const Input&>>>::make(Handler<const Input&>{});
}

auto escape_input(const Arc<dyn<Dispatch<const Input&>>>& owner) -> rstd::async::coro<int> {
    Input input{};
    return owner->call(input); // expect: safety: coroutine can outlive a captured local borrow
}
)cpp"_str));
    ASSERT_TRUE(diagnoses());
}

TEST_F(SafetyBuild, RejectsRetainedBorrowsAndArcAliasing) {
    auto manifest = rstd_manifest(R"toml([package]
name = "safety-task-submission"
version = "0.1.0"
[lib]
name = "safety-task-submission"
module = "safety.task_submission"
archive = "safety-task-submission"
sources = ["lib.cppm", "probe.cpp"]
[dependencies.rstd-std]
path = '@RSTD_SOURCE@/src/std'
[profile.ci]
inherits = "debug"
safety = true
)toml"_str);
    if (manifest.is_none()) GTEST_SKIP() << "rstd sources are unavailable (LITO_TEST_RSTD_SOURCE)";
    const ProjectFile files[] = {
        { "lito.toml"_str, manifest->as_str() },
        { "lib.cppm"_str, "export module safety.task_submission;\n"_str },
        { "probe.cpp"_str, R"cpp(import rstd;

void submit_owned(rstd::async::Runtime& runtime) {
    int input = 1;
    (void)runtime.spawn_blocking([input] { return input; });
    (void)runtime.spawn_with([input]() -> rstd::async::coro<int> { co_return input; });
    (void)rstd::thread::spawn([input] { return input; });
    (void)rstd::async::ExecutorJob::make([input] { return input; });
}
)cpp"_str },
    };
    ASSERT_TRUE(project(files));
    ASSERT_TRUE(passes());
    ASSERT_TRUE(append_probe(R"cpp(
void submit_local_borrows(rstd::async::Runtime& runtime) {
    int input = 1;
    auto function = [&input] { return input; };
    (void)runtime.spawn_blocking(function); // expect: safety: retained argument can outlive a captured borrow
    (void)runtime.spawn_with([&input]() -> rstd::async::coro<int> { co_return input; }); // expect: safety: retained argument can outlive a captured borrow
    (void)rstd::thread::spawn([&input] { return input; }); // expect: safety: retained argument can outlive a captured borrow
    (void)rstd::async::ExecutorJob::make([] {}, [&input] { input = 0; }); // expect: safety: retained argument can outlive a captured borrow
}

void clone_while_exclusively_borrowed() {
    auto owner = rstd::sync::Arc<int>::make(1);
    auto loan = owner.get_mut();
    auto alias = owner.clone(); // expect: safety: access conflicts with a live borrow
    *loan.unwrap() = 2;
}
)cpp"_str));
    ASSERT_TRUE(diagnoses());
}
