#!/usr/bin/env python3
"""The automatic refresh rate across the tree: the bridge to SaltyNX that asks
for the panel's rate (source/saltynx.c), what it learns the game's own time for
a frame from (win32u's OpenGL swap, low latency for Direct3D's present), the
panel's lowest rate by the console's model, when it stands aside (docked,
FPSLocker's target, frame generation) and puts the panel back, and the
program's setting in the launcher, the runtime and Carafe's menu. What it
decides is tests/refresh_auto.c's."""
import re
from pathlib import Path

wine = Path(__file__).resolve().parents[1]
root = wine.parent
source = wine / 'source'
header = (source / 'refresh_auto.h').read_text()
bridge = (source / 'saltynx.c').read_text()
latency = (source / 'low_latency.c').read_text()
settings_h = (source / 'launcher_settings.h').read_text()
launcher = (source / 'launcher.c').read_text()
runtime = (source / 'runtime.c').read_text()
carafe = (source / 'carafe_settings.c').read_text()
menu = (wine / 'tools/make-carafe-menu.py').read_text()
gl = (root / 'dlls/win32u/winnx_opengl.c').read_text()
workflow = (root / '.github/workflows/build.yml').read_text()
console = (wine / 'check-runtime-console.sh').read_text()


def body(text, start):
    """The function that starts with start, to its closing brace."""
    text = text[text.index(start):]
    return text[:text.index('\n}\n')]


# libnx's own functions, as libnx declares them, where its headers are here.
for libnx in sorted(wine.glob('toolchains/boot-payloads/libnx-*/nx/include/switch')):
    sets = (libnx / 'services/set.h').read_text()
    assert 'Result setsysGetProductModel(SetSysProductModel *model);' in sets
    assert re.search(r'SetSysProductModel_Aula\s*=\s*6', sets)

# The decisions: pure, steps of 5 Hz from 45 (OLED) or 40 to 60.
for name in ('refresh_auto_init', 'refresh_auto_step', 'refresh_auto_fit', 'refresh_auto_room',
             'refresh_auto_reset', 'refresh_auto_tick'):
    assert f'static inline' in header and f' {name}(' in header, name
assert '#define REFRESH_AUTO_LOW_OLED      45' in header and '#define REFRESH_AUTO_LOW_LCD       40' in header
assert '#define REFRESH_AUTO_STEP          5' in header and '#define REFRESH_AUTO_HIGH          60' in header
assert '#include <switch.h>' not in header  # runs on a computer

# The bridge: the setting read ten times a second; in handheld mode, without
# FPSLocker's target and without frame generation, the rate it decides
# is what SaltyNX is asked for, the same way display sync's is.
assert '#include "refresh_auto.h"' in bridge
assert '\nint wine_nx_auto_refresh;\n' in bridge
assert 'extern unsigned int wine_nx_gl_frame_work_us __attribute__((weak));' in bridge
assert 'extern int wine_nx_gl_framegen __attribute__((weak));' in bridge
assert 'extern int wine_nx_framegen_active( void ) __attribute__((weak));' in bridge
assert 'extern unsigned int wine_nx_low_latency_work_us( void ) __attribute__((weak));' in bridge
lowest = body(bridge, 'static int panel_lowest( void )')
assert 'setsysInitialize()' in lowest and 'setsysExit();' in lowest
assert 'model != SetSysProductModel_Aula' in lowest and 'int lowest = REFRESH_AUTO_LOW_OLED;' in lowest
main = body(bridge, 'static void *bridge_main(')
assert 'refresh_auto_init( &automatic, panel_lowest() );' in main
assert main.index('refresh_auto_init( &automatic, panel_lowest() );') < main.index('while (!__atomic_load_n( &bridge_stop')
assert 'automatic_wanted = __atomic_load_n( &wine_nx_auto_refresh, __ATOMIC_RELAXED );' in main
assert 'if (automatic_wanted && !docked && !target && !framegen)' in main
# Frame generation on, but not for this Vulkan program's swapchain, is no reason.
assert main.index('framegen = &wine_nx_gl_framegen ?') < \
       main.index('if (vk[slot] != vk[oldest] && !(wine_nx_framegen_active && wine_nx_framegen_active())) framegen = 0;') < \
       main.index('if (wine_nx_framegen_active && wine_nx_framegen_active()) framegen = 1;') < \
       main.index('if (automatic_wanted && !docked && !target && !framegen)')
on = main[main.index('if (automatic_wanted && !docked && !target && !framegen)'):]
on = on[:on.index('\n            else\n')]
# The game's own time: OpenGL's (and wined3d's) while it swapped in the last
# second, else low latency's at Direct3D's present.
assert on.index('if (gl[slot] != gl[oldest] && &wine_nx_gl_frame_work_us)') < on.index('wine_nx_low_latency_work_us()')
assert 'refresh_auto_tick( &automatic, (int64_t)(now / (second / 1000)), counted ? rate : 0.0f, panel,' in on
assert 'want = automatic.rate;' in on
# Off: the panel it left goes back to 60 Hz, unless display sync sets it.
off = main[main.index('if (automatic_wanted && !docked && !target && !framegen)'):]
off = off[off.index('\n            else\n'):]
off = off[:off.index('if (docked != last_docked || !want) asked = 0;')]
assert 'want = fpslocker_sync_rate( block, docked, sync );' in off
assert off.index('want = fpslocker_sync_rate(') < off.index('if (!want && automatic_left) want = 60;')
assert 'if (docked || !panel || panel == 60) automatic_left = 0;' in off
# One way to SaltyNX for both, asked again while FPSLocker holds the session.
assert main.count('saltysd_call( SALTYSD_SET_REFRESH_RATE, want,') == 1
assert main.index('want = automatic.rate;') < main.index('if (want && want != asked)\n')
assert '|| automatic_on))\n                panel_moved = 1;' in main
# What it did, in the log.
assert '"[FPSLOCKER] automatic refresh rate: %d Hz, %s", automatic.rate, automatic.why' in main
assert '"[FPSLOCKER] automatic refresh rate: the panel asked for %d Hz: %s"' in main
# The bridge never writes FPSLocker's fields (check_fpslocker.py): nor does this.
assert 'block[FPSLOCKER_TARGET] =' not in bridge and 'block[FPSLOCKER_DISPLAY_SYNC] =' not in bridge

# The game's own time for a frame: OpenGL's outside its swap, which leaves out
# the waits for the screen, FPSLocker's and low latency's.
assert '\nunsigned int wine_nx_gl_frame_work_us;\n' in gl
swap = body(gl, 'static BOOL nx_drawable_swap(')
assert swap.index('nx_frame_work = nx_frame_work ?') < \
       swap.index('__atomic_store_n( &wine_nx_gl_frame_work_us, (unsigned int)(nx_frame_work / 10), __ATOMIC_RELAXED );')
assert swap.index('wine_nx_gl_frame_work_us') < swap.index('nx_fps_lock_frame( base )')
assert swap.index('wine_nx_low_latency_frame( interval,') < swap.index('nx_swap_left = horizon_interrupt_time();')
# Low latency's, from a frame's beginning (after its turn) to its hand-over,
# only while it takes the turns and lately.
work = body(latency, 'unsigned int wine_nx_low_latency_work_us( void )')
assert 'mutexLock( &ll_lock );' in work and 'mutexUnlock( &ll_lock );' in work
assert 'll_active && ll_state == 1 && ll.cpu > 0' in work
assert 'now - ll.began < (int64_t)armGetSystemTickFreq()' in work

# The setting: off unless the file says 1, in the launcher's Graphics rows.
assert 'int auto_refresh;' in settings_h
assert 'settings->auto_refresh = launcher_setting_state( kv, "auto-refresh" ) == 1;' in settings_h
assert 'launcher_kv_set( kv, "auto-refresh", settings->auto_refresh ? "1" : NULL )' in settings_h
assert 'ROW_LOW_LATENCY, ROW_AUTO_REFRESH,' in launcher
assert 'ADD_ROW( ROW_AUTO_REFRESH, SECTION_GRAPHICS, "Automatic refresh rate",' in launcher
assert 'p->settings.auto_refresh = action == UI_ACTION_RESET ? 0 : !p->settings.auto_refresh;' in launcher
# The runtime: off for each program until its settings say otherwise.
assert 'extern int wine_nx_auto_refresh;' in runtime
assert 'wine_nx_auto_refresh = 0;' in runtime and 'wine_nx_auto_refresh = settings.auto_refresh;' in runtime
assert runtime.index('wine_nx_auto_refresh = 0;') < runtime.index('wine_nx_auto_refresh = settings.auto_refresh;')
assert '"[INIT] automatic refresh rate %s (auto-refresh)%s"' in runtime
# Carafe's menu: followed at once.
assert 'extern int wine_nx_auto_refresh __attribute__((weak));' in carafe
live = carafe[carafe.index('} else if (strcasecmp(setting->key, "auto-refresh") == 0) {'):]
live = live[:live.index('note(')]
assert 'int on = strcmp(val, "1") == 0;' in live
assert '__atomic_store_n(&wine_nx_auto_refresh, on, __ATOMIC_RELAXED);' in live
assert 'lines, "auto-refresh", "program", "auto-refresh", "now", 0, "-", "-",' in menu
assert '[("-", "Disabled"), ("1", "Enabled")],' in menu[menu.index('"auto-refresh", "program"'):]

# Run on every commit, and by hand.
assert 'cc $flags -I source tests/refresh_auto.c -o "$RUNNER_TEMP/refresh_auto"' in workflow
assert '"$RUNNER_TEMP/refresh_auto"' in workflow and 'check_refresh_auto' in workflow
assert 'tests/refresh_auto.c' in console and 'tests/check_refresh_auto.py' in console

print('automatic refresh rate: the bridge asks SaltyNX for the rate the game keeps up with, in handheld mode, '
      'without FPSLocker\'s target or frame generation; the game\'s own time from OpenGL and low latency; '
      '45 or 40 Hz by the model; the panel back to 60; the setting in the launcher, the runtime and Carafe\'s menu')
