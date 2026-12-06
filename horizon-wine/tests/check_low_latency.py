#!/usr/bin/env python3
"""Low latency, as NVIDIA's Reflex, across the tree: what feeds it on the
console (source/low_latency.c), where the program's thread waits (win32u's
OpenGL swap), the [LATENCY] line, the program's setting in the launcher, the
runtime and Carafe's menu, and the queue of frames wined3d and DXVK keep. The
controller itself is tests/low_latency.c's."""
import re
from pathlib import Path

wine = Path(__file__).resolve().parents[1]
root = wine.parent
glue = (wine / 'source/low_latency.c').read_text()
header = (wine / 'source/low_latency.h').read_text()
cmake = (wine / 'CMakeLists.txt').read_text()
runtime = (wine / 'source/runtime.c').read_text()
diag = (wine / 'source/carafe_diag.c').read_text()
settings = (wine / 'source/carafe_settings.c').read_text()
launcher = (wine / 'source/launcher.c').read_text()
menu = (wine / 'tools/make-carafe-menu.py').read_text()
gl = (root / 'dlls/win32u/winnx_opengl.c').read_text()
d3d_main = (root / 'dlls/wined3d/wined3d_main.c').read_text()
d3d_device = (root / 'dlls/wined3d/device.c').read_text()
d3d_private = (root / 'dlls/wined3d/wined3d_private.h').read_text()


def body(text, start):
    """The function that starts with start, to its closing brace."""
    text = text[text.index(start):]
    return text[:text.index('\n}\n')]


# libnx's own functions, wrapped where Mesa and libnx call them, with their
# signatures as libnx declares them.
for libnx in sorted(wine.glob('toolchains/boot-payloads/libnx-*/nx/include/switch')):
    window = (libnx / 'display/native_window.h').read_text()
    vi = (libnx / 'services/vi.h').read_text()
    assert 'Result nwindowQueueBuffer(NWindow* nw, s32 slot, const NvMultiFence* fence);' in window
    assert 'static inline bool nwindowIsConsumerRunningBehind(NWindow* nw)' in window
    assert 'Result viOpenDisplay(const char *display_name, ViDisplay *display);' in vi
    assert 'return viOpenDisplay("Default", display);' in vi
    assert 'Result viGetDisplayVsyncEvent(ViDisplay *display, Event *event_out);' in vi
assert 'Result __wrap_viOpenDisplay( const char *name, ViDisplay *display )' in glue
assert 'Result __wrap_nwindowQueueBuffer( NWindow *nw, s32 slot, const NvMultiFence *fence )' in glue
assert '-Wl,--wrap=viOpenDisplay -Wl,--wrap=nwindowQueueBuffer' in cmake
assert re.search(r'source/frame_pacing\.c\n    source/low_latency\.c\n', cmake)
assert 'source/frame_pacing.c source/low_latency.c' in cmake  # gnu11, as libnx's headers need

# Each queued frame is counted; with low latency on it goes to the thread that
# waits for its fence, which says when it was ready.
queue = body(glue, 'Result __wrap_nwindowQueueBuffer(')
assert queue.index('__real_nwindowQueueBuffer( nw, slot, fence )') < queue.index('nwindowIsConsumerRunningBehind( nw )')
assert 'if (R_FAILED( rc )) return rc;' in queue
assert 'if (ll_head - ll_tail >= LOW_LATENCY_RING) ll_tail++;' in queue
fences = body(glue, 'static void ll_fence_main(')
assert 'nvMultiFenceWait( &frame.fence, 100000 )' in fences and 'tries < 10' in fences
assert 'if (ll_tail == index)' in fences  # a frame dropped meanwhile is not counted twice
assert 'low_latency_ready( &ll, frame.queued, (int64_t)armGetSystemTick(), frame.behind )' in fences
vsync = body(glue, 'static void ll_vsync_main(')
assert 'eventWait( &ll_vsync_event, 100000000ull )' in vsync and 'svcSleepThread( 100000000ll )' in vsync
start = body(glue, 'static int ll_start(void)')
assert 'viGetDisplayVsyncEvent( &ll_display, &ll_vsync_event )' in start
assert 'threadCreate( thread, entry, NULL, NULL, 0x4000, 0x24, 2 )' in glue

# The program's thread: nothing unless the setting is on and the frame's swap
# interval is 1; at most LOW_LATENCY_GPU_WAIT refreshes waiting for the GPU,
# and at most two refreshes for its turn (low_latency_begin).
frame = body(glue, 'void wine_nx_low_latency_frame( int interval )')
assert "__atomic_load_n( &wine_nx_low_latency, __ATOMIC_RELAXED ) && interval == 1" in frame
assert frame.index('ll_state = -1;') < frame.index('state = ll_start();')
assert 'condvarWaitTimeout( &ll_ready_wake, &ll_lock' in frame
assert 'low_latency_begin( &ll, handed, now, ll_head - ll_tail )' in frame
assert frame.index('mutexUnlock( &ll_lock );\n    if (begin > now) svcSleepThread(') > 0
assert 'if (gpu_target > now + 2 * period) gpu_target = now + 2 * period;' in header
assert 'if (target - now > 2 * period) target = now + period;' in header

# win32u: after the swap of a screen frame, at the interval FPSLocker left.
swap = body(gl, 'static BOOL nx_drawable_swap( struct opengl_drawable *base )')
assert 'interval = nx_fps_lock_frame( base );' in swap
assert swap.index('nx_screen_fit( base );') < swap.index('wine_nx_low_latency_frame( interval );')
assert 'extern void wine_nx_low_latency_frame( int interval ) __attribute__((weak));' in gl

# The [LATENCY] line follows [FRAMES] every report.
report = body(diag, 'static void reportFramePacing(void)')
assert report.index('wine_nx_frame_report(') < report.index('wine_nx_low_latency_report(lines, sizeof(lines))')
assert 'int wine_nx_low_latency_report(char* line, size_t size) __attribute__((weak));' in diag

# The setting: on unless the program's file says 0, in the launcher, the
# runtime and live from Carafe's menu.
assert 'wine_nx_low_latency = 1;' in runtime and 'wine_nx_low_latency = settings.low_latency;' in runtime
assert '[INIT] low latency %s (low-latency)' in runtime
assert 'ADD_ROW( ROW_LOW_LATENCY, SECTION_GRAPHICS, "Low latency",' in launcher
assert 'p->settings.low_latency = action == UI_ACTION_RESET ? 1 : !p->settings.low_latency;' in launcher
assert '"low-latency", "program", "low-latency", "now"' in menu
live = body(settings, 'static void applyLive(')
assert 'strcasecmp(setting->key, "low-latency") == 0' in live
assert '__atomic_store_n(&wine_nx_low_latency, on, __ATOMIC_RELAXED);' in live
assert 'strcasecmp(key, "low-latency") == 0)' in settings  # "1" is the row that writes nothing

# wined3d: one present ahead of its command stream thread when the runtime
# asks, through WINE_D3D_CONFIG, and never more than asked whatever the
# program sets.
assert '#define LOW_LATENCY_D3D_CONFIG ",max_frame_latency=1"' in runtime
assert 'chars += sizeof(LOW_LATENCY_D3D_CONFIG) - 1;' in runtime
environment = runtime[runtime.index('for (const char *entry = runtime_environment; *entry;'):]
environment = environment[:environment.index('params->EnvironmentSize')]
assert 'if (!strncmp( entry, "WINE_D3D_CONFIG=", 16 ) && wine_nx_low_latency)' in environment
assert 'value = LOW_LATENCY_D3D_CONFIG;' in environment
assert 'unsigned int max_frame_latency;' in d3d_private[d3d_private.index('struct wined3d_settings\n'):]
assert 'get_config_key_dword(hkey, appkey, env, "max_frame_latency", &wined3d_settings.max_frame_latency);' in d3d_main
set_latency = body(d3d_device, 'void CDECL wined3d_device_set_max_frame_latency(')
assert 'latency > wined3d_settings.max_frame_latency' in set_latency
assert set_latency.index('latency = 3;') < set_latency.index('wined3d_settings.max_frame_latency')
assert 'device->max_frame_latency > wined3d_settings.max_frame_latency' in d3d_device

# The suffix goes on the one WINE_D3D_CONFIG entry, which has no frame
# latency of its own.
block = runtime[runtime.index('static const char runtime_environment[] ='):]
block = block[:block.index(';\n')]
d3d = re.findall(r'"WINE_D3D_CONFIG=([^"\\]*)\\0"', block)
assert len(d3d) == 1 and 'max_frame_latency' not in d3d[0], d3d

print('low latency: libnx\'s display and queue wrapped, fences and refreshes on their own threads, the program\'s '
      'thread after its OpenGL swap, [LATENCY] after [FRAMES], the setting in the launcher, the runtime and '
      'Carafe\'s menu, one frame queued for wined3d and DXVK')
