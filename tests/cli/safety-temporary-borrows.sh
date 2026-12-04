#!/usr/bin/env bash
set -euo pipefail

lito_cli=${1:?usage: safety-temporary-borrows.sh /path/to/lito}
case "$lito_cli" in
  /*) ;;
  *) lito_cli="$PWD/$lito_cli" ;;
esac
workspace=$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)
test_parent=${TMPDIR:-"$workspace/tmp"}
mkdir -p "$test_parent"
test_root=$(mktemp -d "$test_parent/lito-safety-temporaries.XXXXXX")
trap 'rm -rf -- "$test_root"' EXIT

cat >"$test_root/lito.toml" <<'TOML'
[package]
name = "safety-temporary-borrows"
version = "0.1.0"
[lib]
name = "safety-temporary-borrows"
module = "safety.temporaries"
archive = "safety-temporary-borrows"
sources = ["lib.cppm", "probe.cpp"]
[profile.ci]
inherits = "debug"
safety = true
TOML
printf '%s\n' 'export module safety.temporaries;' >"$test_root/lib.cppm"
cat >"$test_root/probe.cpp" <<'CPP'
struct [[safety::borrowed]] View { int value; };

struct Owner {
    int value = 1;
    auto borrow() const [[clang::lifetimebound]] -> View { return {value}; }
};

struct Parent { Owner field; };

struct [[safety::borrowed]] BorrowedWrapper {
    auto borrow() const [[clang::lifetimebound]] -> View;
};

auto external_view() -> BorrowedWrapper;

int immediate_use() {
    return Owner{}.borrow().value;
}

int extended_temporary() {
    const auto& owner = Owner{};
    auto view = owner.borrow();
    return view.value;
}

int extended_subobject() {
    const auto& owner = Parent{}.field;
    auto view = owner.borrow();
    return view.value;
}

int opaque_borrowed_wrapper() {
    auto view = external_view().borrow();
    return view.value;
}
CPP
build() {
  "$lito_cli" -C "$test_root" --no-config build --offline --profile ci \
    --build-dir "$test_root/build" --no-timing -j 2 >"$test_root/build.log" 2>&1
}
if ! build; then
  cat "$test_root/build.log"
  exit 1
fi
cat >>"$test_root/probe.cpp" <<'CPP'

int expired_temporary() {
    auto view = Owner{}.borrow();
    return view.value; // expect: safety: use of a potentially invalidated borrow
}

int expired_subobject() {
    auto view = Parent{}.field.borrow();
    return view.value; // expect: safety: use of a potentially invalidated borrow
}

int extended_view_only() {
    const auto& view = Owner{}.borrow();
    return view.value; // expect: safety: use of a potentially invalidated borrow
}

int expired_extension() {
    View view{};
    {
        const auto& owner = Owner{};
        view = owner.borrow();
    }
    return view.value; // expect: safety: use of a potentially invalidated borrow
}

auto return_extended_borrow() -> View {
    const auto& owner = Owner{};
    return owner.borrow(); // expect: safety: returning a borrow of a local object
}
CPP
if build; then
  cat "$test_root/build.log"
  exit 1
fi
awk -F '// expect: ' 'NF > 1 { print NR, $2 }' "$test_root/probe.cpp" >"$test_root/expected"
sed -nE 's/^.*\/probe\.cpp:([0-9]+):[0-9]+: error: (.*)$/\1 \2/p' "$test_root/build.log" |
  sort -n >"$test_root/actual"
if ! diff -u "$test_root/expected" "$test_root/actual"; then
  cat "$test_root/build.log"
  exit 1
fi
printf '%s\n' 'safety temporary borrow CLI checks passed'
