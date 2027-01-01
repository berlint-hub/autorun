#!/bin/sh
# The FEX core checks: the lookup caches, the code buffers, self-modifying code,
# the faults of POP, x87 floats stored and reloaded, x87 compares and maths,
# compares of bytes and words, and the CPU features, on FEX-2612.1 with
# horizon-2612.patch (another with WINE_NX_FEX_PATCH, in WINE_NX_FEX_DIR). With
# WINE_NX_FEX_SERIES=carafe Carafe's series (carafe/dlls/fex) goes on top as
# carafe/dlls/build-fex.sh puts it, and with WINE_NX_FEX_SERIES=experimental the
# experimental patches too: the code of the builds a card downloads. Those have
# threads suspended in all kinds of code as well, which has no suspend checks
# until then, and 64-bit functions calling each other in every way.
#
# On an ARM64 Linux host they run natively. Elsewhere they are built with clang
# for aarch64-linux-gnu, against the libraries of g++-aarch64-linux-gnu and with
# lld, and run under qemu-aarch64-static.
set -eu
horizon_wine="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
carafe_dlls="$horizon_wine/../carafe/dlls"
source_dir="${WINE_NX_FEX_DIR:-$horizon_wine/toolchains/fex-2612.1}"
build="${WINE_NX_FEX_CORE_BUILD_DIR:-$horizon_wine/toolchains/build-fex-2612.1-core-check}"
series="${WINE_NX_FEX_SERIES:-}"
case "$series" in
    ""|carafe|experimental) ;;
    *) echo "WINE_NX_FEX_SERIES is carafe, experimental or nothing." >&2; exit 1;;
esac
test "$(uname -s)" = Linux
cross_flags=""
run=""
toolchain=""
if [ "$(uname -m)" = aarch64 ]; then
    host_cc="${WINE_NX_HOST_CC:-/usr/bin/clang}"
    host_cxx="${WINE_NX_HOST_CXX:-/usr/bin/clang++}"
else
    host_cc="${WINE_NX_HOST_CC:-clang}"
    host_cxx="${WINE_NX_HOST_CXX:-clang++}"
    cross_flags="--target=aarch64-linux-gnu -fuse-ld=lld"
    run="qemu-aarch64-static -L /usr/aarch64-linux-gnu"
    command -v qemu-aarch64-static >/dev/null || { echo "Missing qemu-aarch64-static (qemu-user-static)." >&2; exit 1; }
    test -d /usr/aarch64-linux-gnu/lib || { echo "Missing g++-aarch64-linux-gnu's libraries." >&2; exit 1; }
    mkdir -p "$build"
    toolchain="$build/aarch64-linux.cmake"
    cat > "$toolchain" <<EOF
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)
set(CMAKE_C_COMPILER $host_cc)
set(CMAKE_CXX_COMPILER $host_cxx)
set(CMAKE_C_COMPILER_TARGET aarch64-linux-gnu)
set(CMAKE_CXX_COMPILER_TARGET aarch64-linux-gnu)
set(CMAKE_ASM_COMPILER_TARGET aarch64-linux-gnu)
set(CMAKE_FIND_ROOT_PATH /usr/aarch64-linux-gnu)
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
set(CMAKE_EXE_LINKER_FLAGS_INIT "-fuse-ld=lld")
EOF
fi

# The Horizon patch, then the series, each as build-fex.sh applies it; a tree
# that already holds them all is used as it is.
patch="$horizon_wine/fex/${WINE_NX_FEX_PATCH:-horizon-2612.patch}"
patches="$patch"
if [ -n "$series" ]; then
    patches="$patches $(ls "$carafe_dlls"/fex/*.patch)"
    if [ "$series" = experimental ]; then patches="$patches $(ls "$carafe_dlls"/fex-experimental/*.patch)"; fi
fi
applied=1
for p in $patches; do
    git -C "$source_dir" apply --reverse --check "$p" 2>/dev/null || { applied=0; break; }
done
if [ "$applied" = 0 ]; then
    if [ -n "$(git -C "$source_dir" status --porcelain)" ]; then
        echo "FEX has unexpected changes; no files were reset." >&2
        exit 1
    fi
    git -C "$source_dir" apply --check "$patch"
    git -C "$source_dir" apply "$patch"
    if [ -n "$series" ]; then
        for p in "$carafe_dlls"/fex/*.patch; do
            if git -C "$source_dir" apply --check "$p" 2>/dev/null; then
                git -C "$source_dir" apply "$p"
            elif ! git -C "$source_dir" apply --reverse --check "$p" 2>/dev/null; then
                echo "$(basename "$p") does not apply" >&2
                exit 1
            fi
        done
        if [ "$series" = experimental ]; then
            for p in "$carafe_dlls"/fex-experimental/*.patch; do git -C "$source_dir" apply "$p"; done
            printf '#pragma once\n#define FEX_EXPERIMENTAL_BUILD "check"\n' \
                > "$source_dir/FEXCore/Source/Interface/Core/ExperimentalBuild.h"
        fi
    fi
fi

if [ -n "$toolchain" ]; then
    set -- -DCMAKE_TOOLCHAIN_FILE="$toolchain"
else
    set -- -DCMAKE_C_COMPILER="$host_cc" -DCMAKE_CXX_COMPILER="$host_cxx"
fi
CMAKE_POLICY_VERSION_MINIMUM=3.5 cmake -S "$source_dir" -B "$build" -G Ninja "$@" \
    -DCMAKE_BUILD_TYPE=Release \
    -DBUILD_TESTING=OFF -DBUILD_FEXCONFIG=OFF -DENABLE_JEMALLOC_GLIBC_ALLOC=OFF \
    -DENABLE_LTO=OFF -DENABLE_OFFLINE_TELEMETRY=OFF -DBUILD_STEAM_SUPPORT=ON \
    -DCMAKE_CXX_SCAN_FOR_MODULES=OFF \
    -DCMAKE_CXX_FLAGS="-DFEX_HORIZON_CACHE_TEST -I$horizon_wine/fex"
# Every archive the tests link: FEX-2611 no longer builds FEXCore_Base and the
# externals as part of FEXCore.
cmake --build "$build" --target FEXCore FEXCore_Base JemallocDummy fmt xxhash cephes_128bit softfloat_3e \
    -j "${WINE_NX_JOBS:-4}"
# The options a game runs with are Carafe's (the fast x87 stack among them).
series_flags=""
if [ -n "$series" ]; then series_flags="-DFEX_TEST_CARAFE"; fi
if [ "$series" = experimental ]; then series_flags="$series_flags -DFEX_TEST_EXPERIMENTAL"; fi
tests="fex_pop_fault fex_lookup_cache fex_code_buffer fex_writable_code fex_segmented_cache fex_x87_store_forward fex_x87_compare fex_narrow_compare fex_scalar_floats fex_float_to_int_call fex_calls64"
if [ "$series" = experimental ]; then tests="$tests fex_lazy_suspend"; fi
for test in $tests; do
    # shellcheck disable=SC2086 # cross_flags are several words
    "$host_cxx" $cross_flags $series_flags -std=c++20 -O2 -g -Wall -Wextra -Werror \
        -DARCHITECTURE_arm64=1 -DFEX_DISABLE_TELEMETRY=1 -DFEX_HORIZON_CACHE_TEST \
        -I"$horizon_wine/fex" -isystem "$source_dir/FEXCore/include" -isystem "$source_dir/FEXHeaderUtils" \
        -isystem "$source_dir/FEXCore/Source" -isystem "$source_dir/Source" \
        -isystem "$source_dir/External/fmt/include" -isystem "$source_dir/External/unordered_dense/include" \
        -isystem "$source_dir/External/xxhash" \
        -isystem "$build/generated" -isystem "$build/include" -isystem "$build/FEXCore/Source" \
        "$horizon_wine/tests/$test.cpp" -Wl,--start-group \
        "$build/FEXCore/Source/libFEXCore.a" "$build/FEXCore/Source/libFEXCore_Base.a" \
        "$build/FEXCore/Source/libJemallocDummy.a" "$build/External/fmt/libfmt.a" \
        "$build/External/xxhash/cmake_unofficial/libxxhash.a" "$build/External/cephes/libcephes_128bit.a" \
        "$build/External/SoftFloat-3e/libsoftfloat_3e.a" -Wl,--end-group -pthread -o "$build/$test"
done
# shellcheck disable=SC2086 # run is a command and its arguments
$run "$build/fex_code_buffer"
for mode in 32 64; do
    $run "$build/fex_segmented_cache" "$mode"
    $run "$build/fex_writable_code" "$mode"
    $run "$build/fex_writable_code" "$mode" permission
    $run "$build/fex_pop_fault" "$mode"
    $run "$build/fex_lookup_cache" "$mode" fixed stock
    $run "$build/fex_lookup_cache" "$mode" dynamic stock
    $run "$build/fex_lookup_cache" "$mode" fixed wide
    $run "$build/fex_lookup_cache" "$mode" dynamic wide
done
# x87 floats and the control word stored and loaded straight back: right on
# every build, and on the experimental one (fex-experimental 0005) two of the
# five float reloads of the stack and two of its four integer loads come from
# the register, as the IR after the passes shows.
$run "$build/fex_x87_store_forward"
ir=$($run "$build/fex_x87_store_forward" dump 2>/dev/null)
floats=$(printf '%s\n' "$ir" | grep -c 'LoadMem FPR, R4, ' || true)
integers=$(printf '%s\n' "$ir" | grep -c 'LoadMem GPR, R4, ' || true)
expected="5 4"
if [ "$series" = experimental ]; then expected="3 2"; fi
if [ "$floats $integers" != "$expected" ]; then
    echo "x87 store forwarding: $floats float and $integers integer loads of the stack, $expected expected" >&2
    exit 1
fi
echo "x87 store forwarding: $floats of 5 float and $integers of 4 integer loads of the stack left"
# x87 compares, the branches on them and maths on floats: right on every build.
# On the experimental one (fex-experimental 0006, 0007 and 0009) each of the
# dump's four branches is on the compare itself, only the last leaves something
# behind, the condition bits on its two ways out, and of its fifteen conversions
# one is left.
$run "$build/fex_x87_compare"
if [ -n "$series" ]; then $run "$build/fex_x87_compare" slow; fi
if [ "$series" = experimental ]; then
    ir=$($run "$build/fex_x87_compare" dump 2>/dev/null)
    branches=$(printf '%s\n' "$ir" | grep -c 'CondJump %Invalid, %Invalid, ' || true)
    results=$(printf '%s\n' "$ir" | grep -c 'X87CompareResult #0x1, ' || true)
    others=$(printf '%s\n' "$ir" | grep -c -e 'StoreContext GPR, .*, #0x41c' -e 'X87CompareResult #0x[^1]' || true)
    conversions=$(printf '%s\n' "$ir" | grep -c 'Float_FToF' || true)
    if [ "$branches $results $others $conversions" != "4 2 0 1" ]; then
        echo "x87 compares: $branches branches on the compare, condition bits on $results ways out, $others other results and $conversions conversions, 4 2 0 1 expected" >&2
        exit 1
    fi
    echo "x87 compares: 4 of 4 branches on the compare itself, the condition bits on 2 of 8 ways out and 1 of 15 conversions left"
fi
# Compares and tests of bytes, words and whole registers: right on every build.
# On the experimental one (fex-experimental 0010 and 0012) none of the dump's six
# of bytes and words goes to the top of a register, and seven of its eleven are
# the branch's own test.
$run "$build/fex_narrow_compare"
if [ "$series" = experimental ]; then
    ir=$($run "$build/fex_narrow_compare" dump 2>/dev/null)
    narrow=$(printf '%s\n' "$ir" | grep -cE ' i(8|16)\) (SubNZCV|TestNZ|TestZ) ' || true)
    own=$(printf '%s\n' "$ir" | grep -c 'CondJump [rR][0-9]' || true)
    if [ "$narrow $own" != "0 7" ]; then
        echo "compares: $narrow of bytes or words and $own that are the branch's own test, 0 7 expected" >&2
        exit 1
    fi
    echo "compares: 0 of 6 of bytes and words left, 7 of 11 are the branch's own test"
fi
# SSE maths on single floats, 32-bit and 64-bit: right on every build. Of the
# dump's six operations only the last has to keep the rest of its register, and
# on the experimental build (fex-experimental 0013) only that one does.
for mode in 32 64; do
    $run "$build/fex_scalar_floats" "$mode"
    ir=$($run "$build/fex_scalar_floats" "$mode" dump 2>/dev/null)
    inserts=$(printf '%s\n' "$ir" | grep -c 'ScalarInsert' || true)
    expected=6
    if [ "$series" = experimental ]; then expected=1; fi
    if [ "$inserts" != "$expected" ]; then
        echo "scalar floats, $mode-bit: $inserts operations keep the rest of their register, $expected expected" >&2
        exit 1
    fi
    echo "scalar floats, $mode-bit: $inserts of 6 operations keep the rest of their register"
done
# A float turned into an integer by a function behind a pointer, 64-bit: right on
# every build. The dump has two such calls, and on the experimental build
# (fex-experimental 0014) both are the conversion itself; elsewhere the only one
# is in the function they call.
$run "$build/fex_float_to_int_call"
ir=$($run "$build/fex_float_to_int_call" dump 2>/dev/null)
conversions=$(printf '%s\n' "$ir" | grep -c 'Float_ToGPR_ZS' || true)
expected=1
if [ "$series" = experimental ]; then expected=2; fi
if [ "$conversions" != "$expected" ]; then
    echo "float to integer calls: $conversions conversions, $expected expected" >&2
    exit 1
fi
echo "float to integer calls: $conversions conversions for 2 calls"
# Random 64-bit programs of functions that call each other directly, through
# pointers and by tail jumps, and flags handed over on purpose: right on every
# build. The dump is a function of four sums and a return: the experimental build
# (fex-experimental 0017) computes no flags for them.
$run "$build/fex_calls64"
$run "$build/fex_calls64" 2 100
ir=$($run "$build/fex_calls64" dump 2>&1)
sums=$(printf '%s\n' "$ir" | grep -cE ' (Add|Sub|Xor) ' || true)
flags=$(printf '%s\n' "$ir" | grep -cE '(WithFlags|StoreAF|StorePF|StoreNZCV|LoadNZCV) ' || true)
if [ "$series" = experimental ] && [ "$sums $flags" != "4 0" ]; then
    echo "64-bit calls: $sums sums and $flags operations on flags nobody reads, 4 0 expected" >&2
    exit 1
fi
echo "64-bit calls: $flags operations on flags nobody reads in a function of 4 sums"
# Threads suspended in every kind of loop, call and jump (fex-experimental 0008,
# 0009 and 0012 for the loops' ends, and 0015 for 64-bit programs), several times
# each, and for the first time in one process after another.
if [ "$series" = experimental ]; then
    $run "$build/fex_lazy_suspend"
    $run "$build/fex_lazy_suspend" 2 1 120
fi
WINE_NX_FEX_DIR="$source_dir" WINE_NX_FEX_CORE_BUILD_DIR="$build" WINE_NX_HOST_CXX="$host_cxx" \
    WINE_NX_HOST_FLAGS="$cross_flags" WINE_NX_RUN="$run" python3 "$horizon_wine/tests/check_fex_cpu_features.py"
