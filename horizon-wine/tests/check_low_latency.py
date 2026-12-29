#!/usr/bin/env python3
"""Low latency, as NVIDIA's Reflex, across the tree: what feeds it on the
console (source/low_latency.c), where the program's thread waits (win32u's
OpenGL swap, Direct3D's present in wined3d and Carafe's DXVK), the [LATENCY]
line, the program's setting in the launcher, the runtime and Carafe's menu,
and the queue of frames wined3d and DXVK keep. The controller itself is
tests/low_latency.c's."""
import hashlib
import json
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
d3d_swapchain = (root / 'dlls/wined3d/swapchain.c').read_text()
d3d_make = (root / 'dlls/wined3d/Makefile.in').read_text()
ntuser = (root / 'include/ntuser.h').read_text()
sysparams = (root / 'dlls/win32u/sysparams.c').read_text()
wow64 = (root / 'dlls/wow64win/user.c').read_text()
dxvk = (root / 'carafe/dlls/dxvk/0023-dxvk-wine-nx-low-latency-at-the-present.patch').read_text()
versions = (root / 'carafe/dlls/versions.txt').read_text()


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
# and at most two refreshes for its turn (low_latency_begin). Frames handed
# over at Direct3D's present and not yet queued count as the GPU's.
pace = body(glue, 'static void ll_pace( int64_t handed, int on, int present, int stride )')
assert pace.index('ll_begin();') < pace.index('if (ll_state != 1)')
begin = body(glue, 'static void ll_begin(void)')
assert begin.index('if (ll_state) return;') < begin.index('ll_state = 2;')
assert (begin.index('ll_state = 2;') < begin.index('mutexUnlock( &ll_lock );') <
        begin.index('state = ll_start();') < begin.index('mutexLock( &ll_lock );'))  # starting is not failing
assert 'if (ll_state != 1)' in pace
assert 'condvarWaitTimeout( &ll_ready_wake, &ll_lock' in pace
assert 'low_latency_begin( &ll, handed, now, ll_in_flight() )' in pace
assert pace.index('mutexUnlock( &ll_lock );\n    if (begin > now) svcSleepThread(') > 0
assert 'll_pending_tail = ll_pending_head;' in pace[:pace.index('ll_begin();')]
assert 'll_pending[ll_pending_head++ % LOW_LATENCY_PENDING] = handed;' in pace
assert 'if (!present) ll.lag = 0;' in pace  # an OpenGL swap's frames have no hand-over
assert 'return (ll_head - ll_tail) + (ll_pending_head - ll_pending_tail);' in body(glue, 'static unsigned int ll_in_flight(')
assert 'low_latency_queued( &ll, ll_pending[ll_pending_tail++ % LOW_LATENCY_PENDING], queued );' in queue
assert 'int64_t gpu_target = done - ll->cpu - ll->lag - (ll->ms + 2 * ll->cpu_jitter);' in header
frame = body(glue, 'void wine_nx_low_latency_frame( int interval, int frames )')
assert "__atomic_load_n( &wine_nx_low_latency, __ATOMIC_RELAXED ) && interval == 1" in frame
# Under Direct3D's present, wined3d's own swap only says its interval.
assert frame.index('ll_swap_interval = interval;') < frame.index('handed - ll_present_last <') < frame.index('ll_pace( handed, on, 0, frames );')
present = body(glue, 'int wine_nx_low_latency_present( unsigned long interval )')
assert "int on = __atomic_load_n( &wine_nx_low_latency, __ATOMIC_RELAXED ), first = 0;" in present
assert present.index('if (ll_state < 0)') < present.index('return 0;') < present.index('ll_pace( handed, on, 1, 1 );')
# wined3d's swap under the present: its interval, as the VSync setting forced
# it, decides; with none (DXVK) the present's own, dxvk.conf's.
assert ('handed - ll_swap_last < (int64_t)(armGetSystemTickFreq() / 4))\n'
        '        on = on && ll_swap_interval == 1;\n    else\n        on = on && interval == 1;') in present
assert present.index('on = on && interval == 1;') < present.index('ll_pace( handed, on, 1, 1 );')
assert present.rstrip().endswith('return 1;')
# While frame generation (framegen.c) shows the frames, a frame's turn is its;
# low latency only counts the frame, even where it cannot run itself.
assert (present.index('if (wine_nx_framegen_active && wine_nx_framegen_active())') <
        present.index('ll_pace( handed, 0, 1, 1 );') < present.index('wine_nx_framegen_turn( 1 );') <
        present.index('if (ll_state < 0)'))
# The screen's refreshes, for it: known, not yet, or not to be had.
refresh = body(glue, 'int wine_nx_low_latency_refresh( double *vsync, double *period )')
assert refresh.index('ll_begin();') < refresh.index('if (ll_state != 2 && !ll_vsync_started) ret = -1;')
assert '*vsync = (double)ll.vsync / ll.ms;' in refresh and '*period = (double)ll.period / ll.ms;' in refresh
assert 'if (gpu_target > now + 2 * turn) gpu_target = now + 2 * turn;' in header
assert 'if (target - now > 2 * turn) target = now + turn;' in header

# win32u: after the swap of a screen frame, at the interval FPSLocker left.
swap = body(gl, 'static BOOL nx_drawable_swap( struct opengl_drawable *base )')
assert 'interval = nx_fps_lock_frame( base );' in swap
assert swap.index('nx_screen_fit( base );') < swap.index('wine_nx_low_latency_frame( interval, ')
assert 'extern void wine_nx_low_latency_frame( int interval, int frames ) __attribute__((weak));' in gl

# Direct3D's present asks for the wait on the program's thread through
# win32u's NtUserCallOneParam with a code of Wine-NX's own, which wow64win
# passes on as any other; win32u answers with the code when the runtime took
# it, and wined3d and DXVK stop asking when it did not.
# The code is kept out of ntuser.h, whose hash the DLL pack pairs win32u.dll
# with a runtime by (runtime-interfaces.json): in it, the runtime asked for a
# win32u.dll the pack does not have and refused the card's DLLs. win32u.dll
# passes any code on, so it changes nothing there.
assert 'WineNx' not in ntuser and '0x4e584c4c' not in ntuser
nx_ntuser = (root / 'include/wine/nx_ntuser.h').read_text()
assert '#define NtUserCallOneParam_WineNxLowLatencyPresent 0x4e584c4c\n' in nx_ntuser
assert '\twine/nx_ntuser.h \\\n' in (root / 'include/Makefile.in').read_text()
for text in (sysparams, d3d_swapchain):
    assert '#include "wine/nx_ntuser.h"' in text
interfaces = json.loads((wine / 'runtime-interfaces.json').read_text())
assert 'include/wine/nx_ntuser.h' not in sum((v for k, v in interfaces.items() if not k.startswith('_')), [])
# win32u.dll's interface as the DLL pack's win32u.dll was built against it: a
# change here needs a pack built anew (horizon-dlls/tools/build-dlls.py).
digest = hashlib.sha256()
for path in interfaces['win32u.dll']:
    digest.update((root / path).read_bytes().replace(b'\r\n', b'\n'))
assert digest.hexdigest()[:12] == '3feb44be32f5', digest.hexdigest()[:12]
assert 'extern int wine_nx_low_latency_present( unsigned long interval ) __attribute__((weak));' in sysparams
call = body(sysparams, 'ULONG_PTR WINAPI NtUserCallOneParam( ULONG_PTR arg, ULONG code )')
assert ('case NtUserCallOneParam_WineNxLowLatencyPresent:\n        return wine_nx_low_latency_present && '
        'wine_nx_low_latency_present( arg ) ? code : 0;') in call
assert 'return NtUserCallOneParam( arg, code );' in body(wow64, 'NTSTATUS WINAPI wow64_NtUserCallOneParam( UINT *args )')
asked = body(d3d_swapchain, 'static void swapchain_low_latency_present(unsigned int swap_interval)')
assert 'if (NtUserCallOneParam(swap_interval, NtUserCallOneParam_WineNxLowLatencyPresent)\n            != NtUserCallOneParam_WineNxLowLatencyPresent)\n        unavailable = TRUE;' in asked
d3d_present = body(d3d_swapchain, 'HRESULT CDECL wined3d_swapchain_present(')
assert d3d_present.index('wined3d_cs_emit_present(') < d3d_present.rindex('wined3d_mutex_unlock();') < d3d_present.index('swapchain_low_latency_present(swap_interval);')
assert '#include "ntuser.h"' in d3d_swapchain
assert re.search(r'^IMPORTS\s*=.*\bwin32u\b', d3d_make, re.M)
# Carafe's DXVK: the same code, after SyncFrameLatency in D3D9's and DXGI's
# present, unless DXVK's own latency control waits; with D3D9's front end the
# front end the program feeds waits and its workers' presents do not.
assert 'constexpr uint32_t LowLatencyPresentCall = 0x4e584c4cu;' in dxvk
assert '+    if (s_call(syncInterval, LowLatencyPresentCall) != LowLatencyPresentCall)\n+      s_off.store(true' in dxvk
assert '::GetProcAddress(ntdll, "wine_nx_user_shared_data")' in dxvk
def hunk(patch, path):
    part = patch[patch.index('diff -ruN a/' + path + ' '):]
    end = part.find('\ndiff -ruN ', 1)
    return part if end < 0 else part[:end]
d9 = hunk(dxvk, 'src/d3d9/d3d9_swapchain.cpp')
assert d9.index(' SyncFrameLatency();') < d9.index('+    if (!m_latencyTracker && status == VK_SUCCESS && !m_parent->OnFrontEndWorker())\n+      nx::lowLatencyPresent(SyncInterval);')
assert '+    nx::lowLatencyInterval().store(m_latencyTracker ? -1 : int32_t(SyncInterval)' in d9
front = hunk(dxvk, 'src/d3d9/d3d9_front_end.cpp')
wait = front.index('+    if (HRESULT(m_lastPresent.load()) == D3D_OK && !m_device->OnFrontEndWorker()) {')
assert front.index('\n     if (++m_statFrames >= ReportFrames)\n       Report();', wait) > wait  # Present's end
assert '+        nx::lowLatencyPresent(uint32_t(interval));' in front
assert '+    bool OnFrontEndWorker() const {' in hunk(dxvk, 'src/d3d9/d3d9_device.h')
d11 = hunk(dxvk, 'src/d3d11/d3d11_swapchain.cpp')
assert d11.index(' SyncFrameLatency();') < d11.index('+    if (hr == S_OK && !m_latency)\n+      nx::lowLatencyPresent(SyncInterval);')
assert re.search(r'^dxvk=3\.1\.1-(\d+)$', versions, re.M) and int(re.search(r'^dxvk=3\.1\.1-(\d+)$', versions, re.M)[1]) >= 2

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
live = body(settings, 'static bool followLive(')
assert 'followLive(' in body(settings, 'static void applyLive(')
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
      'thread after its OpenGL swap and at Direct3D\'s present (wined3d, Carafe\'s DXVK), [LATENCY] after '
      '[FRAMES], the setting in the launcher, the runtime and Carafe\'s menu, one frame queued for wined3d and DXVK')
