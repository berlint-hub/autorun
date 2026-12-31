#!/bin/sh
# FEX-2612.1 with Carafe's patches, for 32-bit programs (libwow64fex.dll) and
# for 64-bit ones (libarm64ecfex.dll), built against this checkout's side of the
# ABI (horizon-wine/fex), the way the DLL fork builds the stock ones: its Horizon patch (horizon-2612.patch) first, then
# Carafe's series from carafe/dlls/fex, carried from FEX-2609 to FEX-2611.1 and
# FEX-2612.1. A patch of the series that horizon-2612.patch already holds (it
# has 0001 to 0003, 0005, 0013, 0023, 0024, 0028 and 0029, as upstream's has
# most of them) is passed over; any other that does not apply stops the build.
#
#   build-fex.sh <FEX checkout to make> <build directory> [experimental]
#
# The DLLs are Bin/libwow64fex.dll and x64/Bin/libarm64ecfex.dll in the build
# directory, which package.py takes.
#
# With "experimental", the patches of carafe/dlls/fex-experimental go on top,
# in order; every one of them has to apply. That is the build experiments are
# made in, released apart from Carafe's (fex-experimental-<version>).
#
# Needs git, cmake, ninja, python3 and llvm-mingw (WINE_NX_LLVM_MINGW, or on PATH).
set -eu
here="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
autorun="$(CDPATH= cd -- "$here/../.." && pwd)"
src="$1"
build="$2"
flavour="${3:-carafe}"
case "$flavour" in
    carafe|experimental) ;;
    *) echo "build-fex.sh: the third argument is \"experimental\" or nothing." >&2; exit 1;;
esac
horizon_wine="$autorun/horizon-wine"
revision=89de358992ff7d14a789010f320d067866d9697d

if [ -n "${WINE_NX_LLVM_MINGW:-}" ]; then
    export PATH="$WINE_NX_LLVM_MINGW/bin:$PATH"
fi
for tool in git cmake ninja python3 llvm-strip aarch64-w64-mingw32-clang aarch64-w64-mingw32-clang++ \
        arm64ec-w64-mingw32-clang arm64ec-w64-mingw32-clang++; do
    command -v "$tool" >/dev/null || { echo "Missing $tool; set WINE_NX_LLVM_MINGW." >&2; exit 1; }
done

if [ ! -d "$src/.git" ]; then
    mkdir -p "$src"
    git -C "$src" init -q
    git -C "$src" remote add origin https://github.com/FEX-Emu/FEX.git
fi
if [ "$(git -C "$src" rev-parse -q --verify HEAD || true)" != "$revision" ]; then
    git -C "$src" fetch --depth=1 origin "$revision"
    git -C "$src" checkout -q --force --detach FETCH_HEAD
fi
git -C "$src" submodule update --init --depth=1 \
    External/fmt External/xxhash External/range-v3 External/unordered_dense \
    External/rpmalloc Source/Common/cpp-optparse

git -C "$src" checkout -q --force HEAD -- .
git -C "$src" clean -fdq
git -C "$src" apply "$horizon_wine/fex/horizon-2612.patch"
echo "FEX: applied horizon-2612.patch"
applied=0
for patch in "$here"/fex/*.patch; do
    name="$(basename "$patch")"
    if git -C "$src" apply --check "$patch" 2>/dev/null; then
        git -C "$src" apply "$patch"
        applied=$((applied + 1))
        echo "FEX: applied $name"
    elif git -C "$src" apply --reverse --check "$patch" 2>/dev/null; then
        echo "FEX: $name is already in horizon-2612.patch"
    else
        echo "FEX: $name does not apply" >&2
        git -C "$src" apply --check "$patch" || true
        exit 1
    fi
done
echo "FEX: $applied patches of Carafe's applied"
if [ "$flavour" = experimental ]; then
    tried=0
    for patch in "$here"/fex-experimental/*.patch; do
        [ -f "$patch" ] || continue
        if ! git -C "$src" apply "$patch"; then
            echo "FEX: experimental $(basename "$patch") does not apply" >&2
            exit 1
        fi
        tried=$((tried + 1))
        echo "FEX: applied experimental $(basename "$patch")"
    done
    echo "FEX: $tried experimental patches applied"
    # The disk cache of translated code is keyed by this (patch 0003): code
    # one experimental build stored is not run by another.
    experimental_version="$(python3 "$here/package.py" fex-experimental-version)"
    printf '#pragma once\n#define FEX_EXPERIMENTAL_BUILD "%s"\n' "$experimental_version" \
        > "$src/FEXCore/Source/Interface/Core/ExperimentalBuild.h"
    echo "FEX: disk cache keyed for experimental build $experimental_version"
fi

# Carafe's build is compiled for any ARM64 CPU, and stays so. The experimental
# one is compiled for the console's CPU, a Cortex-A57 (as the Proton builds for
# the Switch are, github.com/Azkali/proton-arm64-a57): that makes FEX's own
# code faster, the translator and the helpers translated code calls, not the
# code it emits.
#
# Link-time optimization, FEX's default elsewhere, stays off for both: with it
# the link loses BTCpuSimulateImpl, which only assembly refers to, and
# FlushInstructionCache, which compiler-rt's __clear_cache needs after the
# import libraries were already read.
tune=none
lto=OFF
if [ "$flavour" = experimental ]; then
    tune=cortex-a57
fi

# Newer CMake refuses the old minimum versions some of FEX's externals name.
export CMAKE_POLICY_VERSION_MINIMUM=3.5
build_module()
{
    cmake -S "$src" -B "$1" -G Ninja \
        -DCMAKE_TOOLCHAIN_FILE="$src/Data/CMake/toolchain_mingw.cmake" \
        -DMINGW_TRIPLE="$2" -DCMAKE_BUILD_TYPE=Release \
        -DOVERRIDE_VERSION=FEX-2612.1 -DOVERRIDE_HASH="$revision" \
        -DENABLE_LTO=$lto -DBUILD_TESTING=OFF -DBUILD_FEXCONFIG=OFF \
        -DENABLE_JEMALLOC_GLIBC_ALLOC=OFF -DENABLE_OFFLINE_TELEMETRY=OFF -DTUNE_CPU=$tune \
        -DFEX_HORIZON=ON -DFEX_HORIZON_ABI_DIR="$horizon_wine/fex"
    cmake --build "$1" --target "$3" -j "${WINE_NX_JOBS:-4}"
}
build_module "$build" aarch64-w64-mingw32 wow64fex
build_module "$build/x64" arm64ec-w64-mingw32 arm64ecfex
ls -l "$build/Bin/libwow64fex.dll" "$build/x64/Bin/libarm64ecfex.dll"
echo "FEX: built for CPU \"$tune\", link-time optimization $lto"
