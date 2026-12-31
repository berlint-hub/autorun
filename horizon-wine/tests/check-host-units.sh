#!/usr/bin/env bash
# The small tests of parts that build anywhere: the card's caches, heaps, pipes,
# names, swap, Box64's bridge, the pad (as XInput and as a HID device) and what
# recognises a game. Each is one C program over the runtime's own source. Four are
# built and run at a time.
#
#   check-host-units.sh [build folder]
set -eu

horizon_wine="$(cd "$(dirname "$0")/.." && pwd)"
build="${1:-$(mktemp -d)}"
mkdir -p "$build"
build="$(cd "$build" && pwd)"
export horizon_wine build
export CC="${CC:-cc}"

run_one()
{
    test="${1%% *}"
    [ "$test" = "$1" ] && options="" || options="${1#* }"
    # shellcheck disable=SC2086 # the options are words
    if ! $CC -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Wno-unused-parameter -O1 -g \
            -fsanitize=address,undefined -fno-omit-frame-pointer -I source \
            "tests/$test.c" $options -lpthread -lm -o "$build/$test" > "$build/$test.txt" 2>&1; then
        cat "$build/$test.txt"; echo "$test: does not build"; return 1
    fi
    if ! ( cd "$build" && timeout 120 "./$test" ) > "$build/$test.txt" 2>&1; then
        cat "$build/$test.txt"; echo "$test: failed"; return 1
    fi
    tail -n 1 "$build/$test.txt"
}
export -f run_one

cd "$horizon_wine"
wine="-DWINE_UNIX_LIB -D__WINESRC__ -I ../include -I ../include/wine"
printf '%s\n' \
    backing_heap box64_code_arena box64_options overflow_heap \
    "carafe_hid $wine -include source/carafe_hid_kernel.h -I ../dlls/winebus.sys -I tests/xinput-shims source/carafe_hid.c ../dlls/winebus.sys/hid.c ../dlls/hidparse.sys/main.c" \
    fallout_startup ff7remake gears_startup \
    ground_zeroes_startup gtaiv_startup horizon_file_view horizon_object_dirs horizon_pipe_messages horizon_registry \
    "horizon_virtmem -I tests/horizon_virtmem" launcher_pe registry_paths sd_read_cache sd_stat_cache \
    sd_write_buffer std_stream_lines "swap_file source/swap_file.c source/swap_pager.c source/swap_store.c" \
    swap_index "swap_pager source/swap_pager.c" "winebox64_cpuid -I ../include" \
    "wow64_box64_bridge $wine -I ../dlls/ntdll/unix source/wow64_box64_bridge.c" \
    "wow64_box64_unix $wine source/wow64_box64_unix.c" "ws2_hostname -I tests/xinput-shims $wine" \
    "xinput_nx_pad -I tests/xinput-shims $wine source/input_profile.c" |
    xargs -P 4 -d '\n' -I{} bash -c 'run_one "$1"' _ {}
