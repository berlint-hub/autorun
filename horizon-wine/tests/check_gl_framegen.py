#!/usr/bin/env python3
"""Frame generation for an OpenGL program, and the setting it shares with a
Vulkan or Direct3D program's.

It is theirs (source/framegen.c), which both of Mesa's drivers have their
frames shown by (win32u's winnx_gl_present.h): tests/framegen.c and
tests/vulkan_framegen.c run it, and here is how it is reached. For when it
cannot be had there is OpenGL's own (source/gl_framegen.h). Its passes run
over Mesa in tests/gl_framegen.c; this holds how they are reached: the
program's setting to the runtime and Carafe's menu, the runtime to win32u,
win32u making the frame in the swap's hook after the post-processing and
presenting it from there (mesa-switch's horizon_egl_present_from_hook) under
the overlays, ahead of the program's, and the pacing that goes with it.
"""
from pathlib import Path
import re
import sys

root = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else Path(__file__).resolve().parents[2]
wine = root / 'horizon-wine'


def body(text, start):
    """A function's text, from its definition (not a declaration) to its end."""
    at = text.index(start + '\n{') if start.endswith(')') else text.index(start)
    return text[at:text.index('\n}\n', at)]


framegen = (wine / 'source/gl_framegen.h').read_text()
# Self-contained but for the post-processing's entry points and helpers.
assert '#include "gl_postfx.h"' in framegen and '#include <GL' not in framegen
for name in ('gl_framegen_luma4', 'gl_framegen_down', 'gl_framegen_search', 'gl_framegen_still',
             'gl_framegen_cut', 'gl_framegen_interpolate'):
    assert f'static const char {name}[] =' in framegen, name
# Bilateral matching on the moment halfway: the earlier frame at p - v/2, the
# later at p + v/2.
assert 'texture(earlier, p - h), b = texture(later, p + h)' in framegen
assert 'vec2 pa = uv - 0.5 * v, pb = uv + 0.5 * v;' in framegen
# What stays still over the scene is left out of the motion and kept still.
assert 'float w = (1.0 - a.a) * (1.0 - b.a);' in framegen
assert 'if (plain_e < still.x && texture(stillness, uv).r > 0.99)' in framegen
# A change of scene gives the plain mean.
assert 'texelFetch(cut, ivec2(0), 0).r' in framegen
# The order of the passes: the pyramid, the motion, the stillness, the
# verdict, the frame halfway into the back buffer.
generate = body(framegen, 'static int gl_framegen_generate( const struct gl_postfx_funcs *f, struct gl_framegen *fg, int width, int height,')
order = ['gl_framegen_pyramid( f, fg, fg->newest );',
         'gl_framegen_draw( f, fg->stillness, fg->still_fb[!fg->still_newest], width, height );',
         'gl_framegen_motion( f, fg );',
         'gl_framegen_draw( f, fg->cut_check, fg->cut_fb, 1, 1 );',
         'gl_framegen_draw( f, fg->interpolate, 0, width, height );']
assert [generate.index(o) for o in order] == sorted(generate.index(o) for o in order)
# The program's frame copied from the back buffer first, its state saved and
# put back around everything; units 1 to 4 kept too.
assert generate.index('gl_framegen_save( f, &saved );') < generate.index('f->ReadBuffer( GLPFX_BACK );')
assert generate.rstrip().endswith('return made;') and 'gl_framegen_restore_state( f, &saved );\n    return made;' in generate
save = body(framegen, 'static void gl_framegen_save(')
assert 'for (unsigned int i = 1; i < GLFG_UNITS; i++)' in save and 'GLPFX_SAMPLER_BINDING' in save
assert '#define GLFG_UNITS         5' in framegen
# Names the program deleted, or a new size, start the frames over.
targets = body(framegen, 'static void gl_framegen_targets(')
assert 'if (resized || lost) fg->frames = fg->fields = fg->stills = 0;' in targets
# No pass reads a texture it draws into.
motion = body(framegen, 'static void gl_framegen_motion(')
assert 'unsigned int spare = fg->luma[earlier][GLFG_LEVELS - 1];' in motion

winnx = (root / 'dlls/win32u/winnx_opengl.c').read_text()
assert '#include "../../horizon-wine/source/gl_framegen.h"' in winnx
assert 'struct gl_framegen framegen;' in winnx and 'int framegen;  /* NX_FRAME_KEPT' in winnx
configure = body(winnx, 'void wine_nx_gl_framegen_configure( int mode )')
assert 'mode == NX_FRAMEGEN_LOCKED || mode == NX_FRAMEGEN_ADAPTIVE ?' in configure
# Only where the swap's hook can present: mesa-switch's EGL.
assert 'extern int horizon_egl_present_from_hook( void ) __attribute__((weak));' in winnx
wanted = body(winnx, 'static int nx_framegen_wanted( void )')
assert 'if (!horizon_egl_next_swap_hook || !horizon_egl_present_from_hook)' in wanted
# Adaptive: frames made by the program's own time outside the swap, with
# hysteresis, so frames made at two refreshes each do not keep themselves on.
assert 'nx_frame_work * 10 > refresh * 11 : nx_frame_work * 4 > refresh * 5' in wanted
swap_body = body(winnx, 'static BOOL nx_drawable_swap( struct opengl_drawable *base )')
assert swap_body.index('unsigned long long work = start - nx_swap_left;') < swap_body.index('nx_osk_draw( base );')
assert swap_body.rstrip().endswith('nx_swap_left = horizon_interrupt_time();\n    return ret;') or 'nx_swap_left = horizon_interrupt_time();\n    return ret;' in swap_body
# The program's thread: the hook every frame while it is on, and the pacing
# told this frame gets one.
setup = body(winnx, 'static void nx_osk_draw( struct opengl_drawable *base )')
assert setup.index('nx_framegen_frame = NX_FRAME_PLAIN;') < setup.index('return;')
assert 'target.framegen = framegen;' in setup
assert setup.index('horizon_egl_next_swap_hook( nx_osk_draw_hook, slot );') < setup.index('if (framegen) nx_framegen_frame = framegen;')
# The hook: after the post-processing, the frame made; the overlays over it;
# presented; the program's frame back and the overlays over it again.
draw = body(winnx, 'static void nx_osk_draw_gl( const struct nx_osk_target *target )')
at = draw.index('if (framegen) made = nx_framegen_draw( osk, width, height, framegen == NX_FRAME_MADE );')
assert draw.index('if (postfx_on) nx_postfx_draw( osk, target );') < at
assert 'else if (osk->framegen.frames) gl_framegen_reset( &osk->framegen );' in draw
loop = draw[draw.index('    for (;;)\n'):]
assert loop.index('nx_fps_gl_draw( osk, height );') < loop.index('if (!made) break;') < \
    loop.index('if (!horizon_egl_present_from_hook())') < loop.index('            break;\n        }') < \
    loop.index('gl_framegen_restore( &nx_postfx_funcs, &osk->framegen );')
assert draw.index('pthread_mutex_lock( &nx_osk_gl_lock );') < at < draw.rindex('pthread_mutex_unlock( &nx_osk_gl_lock );')
made = body(winnx, 'static BOOL nx_framegen_draw( struct nx_osk_gl *osk, EGLint width, EGLint height, BOOL make )')
assert 'gl_framegen_generate( &nx_postfx_funcs, &osk->framegen, width, height, make, error, sizeof(error) )' in made
# Pacing: a swap interval of 1 and two refreshes a frame; low latency takes
# the two as one, its turns two refreshes apart: the hook says which frame
# queued is the made one (cleared again when its present failed), the swap
# that its frame went as two.
lock = body(winnx, 'static int nx_fps_lock_frame( struct opengl_drawable *base )')
assert 'return interval < 0 ? 1 : interval;' in lock
assert ('if (wine_nx_low_latency_made) wine_nx_low_latency_made( 1 );\n        if (!horizon_egl_present_from_hook())\n'
        '        {\n            if (wine_nx_low_latency_made) wine_nx_low_latency_made( 0 );') in winnx
assert 'extern void wine_nx_low_latency_made( int made ) __attribute__((weak));' in winnx
swap = body(winnx, 'static BOOL nx_drawable_swap( struct opengl_drawable *base )')
assert swap.index('nx_osk_draw( base );') < swap.index('interval = nx_fps_lock_frame( base );')
low_latency = (wine / 'source/low_latency.c').read_text()
frame = body(low_latency, 'void wine_nx_low_latency_frame( int interval, int frames )')
assert '&& interval == 1;' in frame and 'll_pace( handed, on, 0, frames );' in frame
assert 'wine_nx_low_latency_frame( interval, nx_framegen_frame == NX_FRAME_MADE ? 2 : 1 );' in swap
# The queue: the made frame is the one for the turns, the program's after it
# only counted; the stride restarts the turns when it changes.
queue = body(low_latency, 'Result __wrap_nwindowQueueBuffer(')
assert 'int behind, made = __atomic_exchange_n( &ll_made_next, 0, __ATOMIC_RELAXED );' in queue
assert queue.index('if (ll_active && ll_follow && !made)') < queue.index('ll_follow = 0;') < \
    queue.index('ll_follow = made && ll.stride == 2;') < queue.index('if (ll_head - ll_tail >= LOW_LATENCY_RING) ll_tail++;')
assert 'low_latency_stride( &ll, stride );' in body(low_latency, 'static void ll_pace( int64_t handed, int on, int present, int stride )')
header = (wine / 'source/low_latency.h').read_text()
assert 'turn = (ll->stride > 1 ? ll->stride : 1) * period;' in header
assert 'if (refreshes > stride) ll->repeats += (int)(refreshes - stride) * 256;' in header

# Vulkan's frame generation goes before it: none of OpenGL's own while the
# frames are its, or are going to be with one of the next; then the program's
# frame is drawn without the overlays, which it draws over every picture.
assert 'const int state = wine_nx_gl_present_state ? wine_nx_gl_present_state() : 0;' in wanted
assert 'int mode = state ? NX_FRAMEGEN_OFF : __atomic_load_n( &wine_nx_gl_framegen, __ATOMIC_RELAXED );' in wanted
assert 'return state == 2 ? NX_FRAME_PACED : NX_FRAME_PLAIN;' in wanted
assert re.search(r'if \(framegen == NX_FRAME_PACED\)\s*\{\s*nx_framegen_frame = framegen;\s*framegen = NX_FRAME_PLAIN;\s*\}', setup)
assert 'BOOL paced = wine_nx_gl_present_state && wine_nx_gl_present_state() == 2;' in draw
assert 'BOOL overlay_visible = !paced && (' in draw and 'BOOL cursor_on = !paced && !overlay_visible && ' in draw
assert 'int framegen = paced ? NX_FRAME_PLAIN : target->framegen;' in draw
# Its thread holds the program's, by low latency's hook or its own.
assert re.search(r'wine_nx_framegen_turn\( 0 \)', frame)
# The two drivers of Mesa's are told before anyone opens its display: the
# compositor, which is the first, and win32u. Whose the screen is follows the
# surface on it (check_gl_surfaces.py runs that).
assert winnx.count('wine_nx_gl_present_init();') == 1
assert 'if (wine_nx_gl_present_init) wine_nx_gl_present_init();' in body(winnx, 'static void nx_init_egl_platform( struct egl_platform *platform )')
compositor = (wine / 'source/compositor_egl.c').read_text()
assert compositor.index('wine_nx_gl_present_init();') < compositor.index('eglGetDisplay(')
vulkan = (root / 'dlls/win32u/vulkan.c').read_text()
assert vulkan.count('#include "winnx_gl_present.h"') == 1
present = (root / 'dlls/win32u/winnx_gl_present.h').read_text()
init = body(present, 'void wine_nx_gl_present_init(void)')
assert 'if (horizon_zink_set_vulkan) horizon_zink_set_vulkan( nx_zink_get_instance_proc, nx_zink_get_device_proc );' in init
assert 'horizon_egl_set_presenter( &nx_nvc0_presenter )' in init
# And its thread ends before the compositor closes Mesa's display, and with it
# the device Zink has them all on.
ending = (wine / 'source/runtime.c').read_text()
assert ending.count('wine_nx_framegen_stop();') == 1 and ending.count('wine_nx_compositor_stop();') == 1
assert ending.index('wine_nx_framegen_stop();') < ending.index('wine_nx_compositor_stop();')

# mesa-switch's EGL at a commit with the present from the hook, and where Zink
# and nvc0 can be told to have their frames shown.
mesa = (wine / 'build-mesa-switch.sh').read_text()
for name in ('horizon_egl_present_from_hook', 'horizon_egl_set_presenter', 'horizon_zink_set_vulkan'):
    assert name in mesa, name
assert re.search(r'^commit=[0-9a-f]{40}$', mesa, re.M)
for before in ('808a46240f5685f9179bd3d002533fab44111a7f', '1c156cbcca6e37ee88c5bf66389b02b25a0ba2d5'):
    assert not re.search(rf'^commit={before}$', mesa, re.M), before

# The setting: the program's file, the runtime, Carafe's menu at once.
settings = (wine / 'source/launcher_settings.h').read_text()
assert '!strcasecmp( value, "adaptive" ) ? 2 : launcher_setting_state( kv, "gl-framegen" ) == 1;' in settings
assert 'launcher_kv_set( kv, "gl-framegen", launcher_gl_framegen_values[settings->gl_framegen] )' in settings
config = (wine / 'source/graphics_config.h').read_text()
assert 'void wine_nx_gl_framegen_configure(int mode);' in config
assert 'void wine_nx_framegen_configure(int mode);' in config
runtime = (wine / 'source/runtime.c').read_text()
assert runtime.index('wine_nx_gl_postfx_configure( 0, 0, 0.4f, 0, 0, 0, 0 );\n        wine_nx_gl_framegen_configure( 0 );\n'
                     '        wine_nx_framegen_configure( 0 );') < \
    runtime.index('wine_nx_gl_framegen_configure( settings.gl_framegen );\n'
                  '            wine_nx_framegen_configure( settings.gl_framegen );')
assert '[INIT] frame generation %s (gl-framegen)%s' in runtime
launcher = (wine / 'source/launcher.c').read_text()
assert '#if defined(WINE_NX_LSFG) || defined(WINE_NX_MESA_SWITCH)\n#define LAUNCHER_FRAME_GENERATION' in launcher
assert 'ADD_ROW( ROW_GL_FRAMEGEN, SECTION_FRAME_GENERATION, "Frame generation",' in launcher
assert 'selected = ui_settings_dropdown( ui, &list, items, LAUNCHER_GL_FRAMEGEN_COUNT,' in launcher
carafe = (wine / 'source/carafe_settings.c').read_text()
assert 'extern void wine_nx_gl_framegen_configure(int mode) __attribute__((weak));' in carafe
assert 'extern void wine_nx_framegen_configure(int mode) __attribute__((weak));' in carafe
live = carafe[carafe.index('} else if (strcasecmp(setting->key, "gl-framegen") == 0) {'):]
live = live[:live.index('    }\n}\n')]
assert 'wine_nx_gl_framegen_configure(mode);' in live and 'wine_nx_framegen_configure(mode);' in live
menu = (wine / 'tools/make-carafe-menu.py').read_text()
assert 'lines, "gl-framegen", "program", "gl-framegen", "now", 0, "-", "-",\n        "Frame generation",' in menu

# The same three numbers on both sides, and a [FRAMEGEN] line in the reports.
module = (wine / 'source/framegen.h').read_text()
assert 'enum { WINE_NX_FRAMEGEN_OFF, WINE_NX_FRAMEGEN_LOCKED, WINE_NX_FRAMEGEN_ADAPTIVE };' in module
assert re.search(r'NX_FRAMEGEN_OFF[^;]*NX_FRAMEGEN_LOCKED[^;]*NX_FRAMEGEN_ADAPTIVE', winnx)
diag = (wine / 'source/carafe_diag.c').read_text()
report = body(diag, 'static void reportFramePacing(void) {')
assert report.index('wine_nx_low_latency_report(lines') < report.index('wine_nx_framegen_report(lines, sizeof(lines)) > 0')
# LSFG-VK goes before it, and its file missing or the GPU without what it
# needs is not LSFG-VK being on.
lsfg = (wine / 'source/lsfg.cpp').read_text()
assert 'extern "C" int wine_nx_lsfg_wanted(void)\n{\n    return enabled;\n}' in lsfg
device = vulkan[vulkan.index('static VkResult win32u_vkCreateDevice('):vulkan.index('static void win32u_vkDestroyDevice(')]
assert device.index('wine_nx_lsfg_device_features(') < device.index('nx_framegen_add_queue(')

# How near things are, for it: nvc0's frames say so themselves, after all else
# that is drawn in them and only when they are its; Zink's buffers are watched.
near = body(winnx, 'static void nx_depth_draw( struct nx_osk_gl *osk, const struct nx_osk_target *target )')
assert near.index('gl_depth_write(') < near.index('wine_nx_framegen_depth_written();')
assert 'BOOL depth_on = paced && nx_depth_wanted() && nx_swap_interval_kept();' in draw
# A world in a framebuffer of the program's own has its depth there, not in the window.
assert setup.index('if (context && !context->scene.cleared && context->scene.aside)') < setup.index('target.own.framebuffer = context->scene.own;') \
    < setup.index('horizon_egl_next_swap_hook( nx_osk_draw_hook, slot );')
assert '&target->own, error' in near and near.index('if (target->no_depth) return;') < near.index('gl_depth_write(')
assert setup.count('nx_depth_part( &target );') == 2 and 'if (depth_on && zink) nx_depth_part( &target );' in setup
assert draw.index('if (target->gamma) nx_gamma_draw( osk, target );') < draw.index('if (depth_on) nx_depth_draw( osk, target );') < at
assert 'wine_nx_framegen_depth_proc( device, wine_nx_vkGetDeviceProcAddr, name, func, TRUE )' in present
assert 'wine_nx_framegen_depth_configure( settings.framegen_depth );' in runtime
assert 'wine_nx_framegen_depth_adjust( i, framegen_depth_keys[i].choices[choice].value );' in runtime
assert 'tests/gl_depth.c -lEGL -lm -o "$RUNNER_TEMP/gl_depth"' in (root / '.github/workflows/build.yml').read_text()

ci = (root / '.github/workflows/build.yml').read_text()
assert 'tests/gl_framegen.c -lEGL -lm -o "$RUNNER_TEMP/gl_framegen"' in ci
print('OpenGL frame generation: Vulkan\'s told of both drivers and before OpenGL\'s own; its passes and their state, the '
      'swap hook making and presenting the frame under the overlays, pacing and low latency, the mesa-switch commit, '
      'and the setting for both: the launcher, the runtime and Carafe\'s menu')
