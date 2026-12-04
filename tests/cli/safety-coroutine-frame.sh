#!/usr/bin/env bash
set -euo pipefail

lito_cli=${1:?usage: safety-coroutine-frame.sh /path/to/lito [rstd source]}
case "$lito_cli" in
  /*) ;;
  *) lito_cli="$PWD/$lito_cli" ;;
esac
workspace=$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)
rstd_source=$(cd "${2:-"$workspace/rstd"}" && pwd)
test_parent=${TMPDIR:-"$workspace/tmp"}
mkdir -p "$test_parent"
test_root=$(mktemp -d "$test_parent/lito-safety-coroutine-frame.XXXXXX")
trap 'rm -rf -- "$test_root"' EXIT
ln -s "$rstd_source" "$test_root/rstd"

cat >"$test_root/lito.toml" <<'TOML'
[package]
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
path = "rstd/src/std"
[profile.ci]
inherits = "debug"
safety = true
exceptions = true
TOML

cat >"$test_root/lib.cppm" <<'CPP'
export module safety.coroutines;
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
CPP

cat >"$test_root/producer.cpp" <<'CPP'
module safety.coroutines;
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
CPP

cat >"$test_root/runtime.cpp" <<'CPP'
import rstd;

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
CPP

cat >"$test_root/probe.cpp" <<'CPP'
import rstd;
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

int building_frame_does_not_invalidate() {
    FrameCell cell {7};
    auto old = cell.view();
    auto pending = change_after_suspension(cell);
    return old.read();
}
CPP

build() {
  "$lito_cli" -C "$test_root" --no-config build --offline --profile ci \
    --build-dir "$test_root/build" --no-timing -j 8 >"$test_root/build.log" 2>&1
}
if ! build; then
  cat "$test_root/build.log"
  exit 1
fi
if ! "$lito_cli" -C "$test_root" --no-config test --offline --profile ci \
    --build-dir "$test_root/build" --no-timing -j 8 >"$test_root/runtime.log" 2>&1; then
  cat "$test_root/runtime.log"
  exit 1
fi

sed 's/return capture_value(value); \/\/ forward target/return read_external(value);/' \
  "$test_root/producer.cpp" >"$test_root/producer.updated"
mv "$test_root/producer.updated" "$test_root/producer.cpp"
if build || ! rg -q 'error: safety: coroutine can outlive a captured local borrow' "$test_root/build.log"; then
  cat "$test_root/build.log"
  exit 1
fi

cat >>"$test_root/probe.cpp" <<'CPP'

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

void take_frame_twice() {
    int source = 4;
    auto task = read_external(source);
    auto first = task.into_future();
    auto second = task.into_future(); // expect: safety: use of a moved owner
}
CPP

if build; then
  cat "$test_root/build.log"
  exit 1
fi
awk -F '// expect: ' 'NF > 1 { print NR, $2 }' "$test_root/probe.cpp" >"$test_root/expected"
sed -nE 's/^.*\/probe\.cpp:([0-9]+):[0-9]+: error: (.*)$/\1 \2/p' "$test_root/build.log" |
  sort -n | uniq >"$test_root/actual"
if ! diff -u "$test_root/expected" "$test_root/actual"; then
  cat "$test_root/build.log"
  exit 1
fi
printf '%s\n' 'safety coroutine frame CLI checks passed'
