#!/bin/sh
# Host tests for the runtime: the copy of stdout/stderr into its log, Horizon
# file access (rights, descriptor modes, open-file path matching) and the
# analog-stick mouse cursor.
set -eu
root="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
build="$(mktemp -d "${TMPDIR:-/tmp}/wine-nx-console.XXXXXX")"
trap 'rm -rf "$build"' EXIT HUP INT TERM
flags="-std=gnu11 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-omit-frame-pointer"
"${CC:-clang}" $flags "$root/horizon-wine/tests/std_stream_lines.c" -o "$build/std_stream_lines"
"$build/std_stream_lines"
"${CC:-clang}" $flags -I"$root/include" "$root/horizon-wine/tests/horizon_file_access.c" -o "$build/file_access"
"$build/file_access"
"${CC:-clang}" $flags "$root/horizon-wine/tests/pointer_cursor.c" -o "$build/pointer_cursor"
"$build/pointer_cursor"
"${CC:-clang}" $flags "$root/horizon-wine/tests/touch_loupe.c" -o "$build/touch_loupe"
"$build/touch_loupe"
"${CC:-clang}" $flags "$root/horizon-wine/tests/horizon_message_queue.c" -o "$build/message_queue"
"$build/message_queue"
"${CC:-clang}" $flags "$root/horizon-wine/tests/horizon_win_timers.c" -o "$build/win_timers"
"$build/win_timers"
"${CC:-clang}" $flags "$root/horizon-wine/tests/horizon_msg_queue.c" -o "$build/msg_queue"
"$build/msg_queue"
"${CC:-clang}" $flags "$root/horizon-wine/tests/horizon_clipboard.c" -o "$build/clipboard"
"$build/clipboard"
"${CC:-clang}" $flags "$root/horizon-wine/tests/launcher_list.c" -o "$build/launcher_list"
"$build/launcher_list"
python3 "$root/horizon-wine/tests/check_process_strings.py"
python3 "$root/horizon-wine/tests/check_home_flush.py"
python3 "$root/horizon-wine/tests/check_mesa_cache_queue.py"
python3 "$root/horizon-wine/tests/check_cs_wait.py"
"${CC:-clang}" $flags "$root/horizon-wine/tests/launcher_settings.c" -o "$build/launcher_settings"
"$build/launcher_settings"
"${CC:-clang}" $flags "$root/horizon-wine/tests/launcher_pe.c" -o "$build/launcher_pe"
"$build/launcher_pe"
"${CC:-clang}" $flags "$root/horizon-wine/tests/sd_read_cache.c" -o "$build/sd_read_cache"
"${CC:-clang}" $flags "$root/horizon-wine/tests/sd_write_buffer.c" -o "$build/sd_write_buffer"
"${CC:-clang}" $flags "$root/horizon-wine/tests/sd_stat_cache.c" -o "$build/sd_stat_cache"
"$build/sd_stat_cache"
"$build/sd_write_buffer"
"$build/sd_read_cache"
# The device over libnx's sdmc (source/sd_cache.c) with a card in memory.
# mallinfo's fields are int on the host and size_t on the Switch, where
# glibc also calls it deprecated: those two warnings are the host's.
"${CC:-clang}" $flags -Wno-deprecated-declarations -Wno-sign-compare -pthread \
    -I"$root/horizon-wine/tests/sd-cache-shims" "$root/horizon-wine/tests/sd_cache_device.c" -o "$build/sd_cache_device"
"$build/sd_cache_device"
# The same device with its threads, against a card that takes the time it takes
# on the console and refuses what it refuses (tests/sd_card.h).
for name in sd_read_ahead sd_names; do
    "${CC:-clang}" $flags -Wno-deprecated-declarations -Wno-sign-compare -pthread \
        -I"$root/horizon-wine/tests/sd-cache-shims" "$root/horizon-wine/tests/$name.c" -o "$build/$name"
    "$build/$name"
done
python3 "$root/horizon-wine/tests/check_find_file_in_dir.py"
python3 "$root/horizon-wine/tests/check_gpu_cache.py"
python3 "$root/horizon-wine/tests/check_gpu_priority.py"
"${CC:-clang}" $flags "$root/horizon-wine/tests/box64_code_arena.c" -o "$build/box64_code_arena"
"$build/box64_code_arena"
"${CC:-clang}" $flags "$root/horizon-wine/tests/horizon_registry.c" -o "$build/registry"
"$build/registry"
"${CC:-clang}" $flags "$root/horizon-wine/tests/registry_paths.c" -o "$build/registry_paths"
"$build/registry_paths"
"${CC:-clang}" $flags "$root/horizon-wine/tests/horizon_read_redirect.c" -o "$build/read_redirect"
"$build/read_redirect"
"${CC:-clang}" $flags "$root/horizon-wine/tests/horizon_object_dirs.c" -o "$build/object_dirs"
"$build/object_dirs"
"${CC:-clang}" $flags "$root/horizon-wine/tests/horizon_keyboard.c" -o "$build/keyboard"
"$build/keyboard"
"${CC:-clang}" $flags -D__WINESRC__ -DWINE_UNIX_LIB -D_WIN64 -I"$root/include" "$root/horizon-wine/tests/horizon_completion.c" -o "$build/completion"
"$build/completion"
"${CC:-clang}" $flags "$root/horizon-wine/tests/horizon_free_range.c" -o "$build/free_range"
"$build/free_range"
python3 "$root/horizon-wine/tests/check_horizon_va_search.py"
python3 "$root/horizon-wine/tests/check_horizon_guest_reserve.py"
python3 "$root/horizon-wine/tests/check_horizon_reservation_transition.py"
python3 "$root/horizon-wine/tests/check_horizon_reservation_bounds.py"
python3 "$root/horizon-wine/tests/check_horizon_thread_tls.py"
"${CC:-clang}" $flags -pthread -I"$root/horizon-wine/tests/horizon_virtmem" \
    "$root/horizon-wine/tests/horizon_virtmem.c" -o "$build/virtmem"
"$build/virtmem"
python3 "$root/horizon-wine/tests/check_commit_chunks.py"
python3 "$root/horizon-wine/tests/check_commit_failure.py"
python3 "$root/horizon-wine/tests/check_waitable_timer.py"
"${CC:-clang}" $flags -D__WINESRC__ -DWINE_UNIX_LIB -D_WIN64 \
    -I"$root/horizon-wine/tests/xinput-shims" -I"$root/include" \
    "$root/horizon-wine/tests/xinput_nx_pad.c" "$root/horizon-wine/source/input_profile.c" -lm -o "$build/xinput_pad"
"$build/xinput_pad"
"${CC:-clang}" $flags "$root/horizon-wine/tests/thread_profile.c" -o "$build/thread_profile"
"$build/thread_profile"
# Low latency, as NVIDIA's Reflex (source/low_latency.h), against a screen in memory.
"${CC:-clang}" $flags -I"$root/horizon-wine/source" "$root/horizon-wine/tests/low_latency.c" -o "$build/low_latency"
"$build/low_latency"
python3 "$root/horizon-wine/tests/check_low_latency.py"
# The automatic refresh rate (source/refresh_auto.h), against a game and a panel in memory.
"${CC:-clang}" $flags -I"$root/horizon-wine/source" "$root/horizon-wine/tests/refresh_auto.c" -o "$build/refresh_auto"
"$build/refresh_auto"
python3 "$root/horizon-wine/tests/check_refresh_auto.py"
python3 "$root/horizon-wine/tests/check_core_affinity.py"
# The profiler's sampler leaves the threads it pauses their turns (source/sampled_turns.h).
python3 "$root/horizon-wine/tests/check_sampled_turns.py"
# It finds the block of code of FEX's a thread is in, and remembers where.
python3 "$root/horizon-wine/tests/check_profiler_blocks.py"
"${CC:-clang}" $flags "$root/horizon-wine/tests/box64_options.c" -o "$build/box64_options"
"$build/box64_options"
"${CC:-clang}" $flags "$root/horizon-wine/tests/fex_options.c" -o "$build/fex_options"
"$build/fex_options"
python3 "$root/horizon-wine/tests/check_open_file_copy.py"
python3 "$root/horizon-wine/tests/check_open_for_attributes.py"
python3 "$root/horizon-wine/tests/check_held_ranges.py"
python3 "$root/horizon-wine/tests/check_raw_input_devices.py"
python3 "$root/horizon-wine/tests/check_process_handles.py"
"${CC:-clang}" $flags "$root/horizon-wine/tests/horizon_pool.c" -o "$build/horizon_pool"
python3 "$root/horizon-wine/tests/check_horizon_backings.py"
"$build/horizon_pool"
python3 "$root/horizon-wine/tests/check_horizon_backings.py"
"${CC:-clang}" $flags -pthread "$root/horizon-wine/tests/horizon_memfile.c" -o "$build/horizon_memfile"
"$build/horizon_memfile"
python3 "$root/horizon-wine/tests/check_horizon_sections.py"
python3 "$root/horizon-wine/tests/check_horizon_image_info.py"
python3 "$root/horizon-wine/tests/check_memory_status.py"
# These three read the game fixes repository, the DLL repository and the
# vendored Box64, which a checkout without its submodules (CI) or without
# bootstrap-box64-core.sh lacks; they are passed over there, and say so.
if [ -f "$root/game-fixes/profiles/falloutnv.json" ]; then
    python3 "$root/horizon-wine/tests/check_user_profile.py"
else
    echo "check_user_profile: skipped, no game-fixes checkout"
fi
python3 "$root/horizon-wine/tests/check_lazy_file_views.py"
python3 "$root/horizon-wine/tests/check_gl_old_extensions.py"
python3 "$root/horizon-wine/tests/check_gl_no_finish.py"
python3 "$root/horizon-wine/tests/check_gl_render_scale.py"
python3 "$root/horizon-wine/tests/check_screen_fit.py"
python3 "$root/horizon-wine/tests/check_movie_screen.py"
python3 "$root/horizon-wine/tests/check_gamma_ramp.py"
python3 "$root/horizon-wine/tests/check_console_language.py"
python3 "$root/horizon-wine/tests/check_horizon_sock_bind.py"
python3 "$root/horizon-wine/tests/check_afd_layouts.py"
python3 "$root/horizon-wine/tests/check_wow64_buffer_flush.py"
if [ -f "$root/horizon-dlls/tools/dxvk_payload.py" ]; then
    python3 "$root/horizon-wine/tests/check_dxvk_payload.py"
else
    echo "check_dxvk_payload: skipped, no horizon-dlls checkout"
fi
python3 "$root/horizon-wine/tests/check_vulkan_wow64_mapping.py"
python3 "$root/horizon-wine/tests/check_vulkan_loupe.py"
python3 "$root/horizon-wine/tests/check_d3dkmt_resources.py"
if [ -f "$root/horizon-wine/vendor/box64/LICENSE" ]; then
    python3 "$root/horizon-wine/tests/check_package_amd64.py"
else
    echo "check_package_amd64: skipped, no vendor/box64 (tools/bootstrap-box64-core.sh)"
fi
if [ -f "$root/horizon-wine/vendor/dxvk/src/dxvk/dxvk_device_info.cpp" ]; then
    python3 "$root/horizon-wine/tests/check_dxvk_requirements.py"
fi
