#!/usr/bin/env python3
"""Post-processing of an OpenGL program's frame at its swap (source/gl_postfx.h).

The passes themselves run over Mesa in tests/gl_postfx.c; this holds how they
are reached: the program's settings to the runtime, the runtime to win32u,
and win32u drawing them at the swap, over the game's picture and under the
overlays.
"""
from pathlib import Path
import os
import re
import shutil
import subprocess
import sys

root = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else Path(__file__).resolve().parents[2]
wine = root / 'horizon-wine'

postfx = (wine / 'source/gl_postfx.h').read_text()
assert 'enum gl_postfx_aa { GL_POSTFX_AA_OFF, GL_POSTFX_AA_FXAA, GL_POSTFX_AA_CMAA2, GL_POSTFX_AA_COUNT };' in postfx
# RCAS counts sharpness as the Vulkan presentation does.
assert 'exp2f( -2.0f * (1.0f - sharpness) )' in postfx
assert 'exp2f( -2.0f * (1.0f - sharpness) )' in (root / 'dlls/win32u/fshack_fsr.h').read_text()
vulkan = (root / 'dlls/win32u/vulkan.c').read_text()
assert 'fsr_set_constants( &scaler->constants.fsr, scaler->groups, image, place, screen, nx_upscaling_sharpness );' in vulkan
# Everything set is put back: each enable it turns off is turned back on.
for cap in ('BLEND', 'DEPTH_TEST', 'STENCIL_TEST', 'CULL_FACE', 'SCISSOR_TEST', 'RASTERIZER_DISCARD',
            'FRAMEBUFFER_SRGB', 'COLOR_LOGIC_OP'):
    assert f'f->Disable( GLPFX_{cap} );' in postfx and f'gl_postfx_set( f, GLPFX_{cap}, s->' in postfx, cap

winnx = (root / 'dlls/win32u/winnx_opengl.c').read_text()
assert '#include "../../horizon-wine/source/gl_postfx.h"' in winnx
configure = winnx[winnx.index('void wine_nx_gl_postfx_configure( int anti_aliasing, int upscaling, float sharpness, float edge_threshold,'):]
configure = configure[:configure.index('\n}\n')]
assert 'nx_postfx_rcas = upscaling == 1 ? gl_postfx_rcas_strength( sharpness ) : 0;' in configure
assert 'nx_postfx_upscale = upscaling == 1;' in configure
assert 'nx_postfx_threshold = edge_threshold > 0 ? edge_threshold : 0.07f;' in configure
assert 'nx_postfx_fxaa_preset = fxaa_preset > 0 ? fxaa_preset : 12;' in configure
draw = winnx[winnx.index('static void nx_osk_draw_gl( const struct nx_osk_target *target )\n{'):]
draw = draw[:draw.index('\n}\n')]
# Under the lock, in the program's context, before any overlay is drawn.
at = draw.index('if (postfx_on) nx_postfx_draw( osk, target );')
assert draw.index('pthread_mutex_lock( &nx_osk_gl_lock );') < at < draw.index('    if (overlay_visible)\n')
assert at < draw.index('nx_fps_gl_draw( osk, height );')

# FSR's upscaling: with it, a mode below the screen's keeps a surface of the
# screen's size, its picture in the corner, and EASU enlarges that at the swap
# with the size the program's thread saw; without it, or in a mode of the
# screen's size, the surface is the picture as before.
fit = winnx[winnx.index('static void nx_screen_fit( struct opengl_drawable *base )\n{'):]
fit = fit[:fit.index('\n}\n')]
assert fit.index('memset( &nx_easu_picture, 0, sizeof(nx_easu_picture) );') < fit.index('if (emulate_modeset) return;')
assert 'if (nx_postfx_upscale && want.cx <= screen.cx && want.cy <= screen.cy &&' in fit
assert fit.index('picture = want;') < fit.index('want = screen;') < fit.index('resize( egl->display, base->surface, want.cx, want.cy )')
assert fit.count('memset( &nx_easu_picture, 0, sizeof(nx_easu_picture) );') == 3  # a new frame, no resize, or a refused one
setup = winnx[winnx.index('static void nx_osk_draw( struct opengl_drawable *base )\n{'):]
setup = setup[:setup.index('\n}\n')]
assert setup.index('target.picture = nx_easu_picture;') < setup.index('horizon_egl_next_swap_hook( nx_osk_draw_hook, slot );')
assert '(nx_postfx_upscale && target->picture.width)' in draw
postfx_draw = winnx[winnx.index('static void nx_postfx_draw('):]
postfx_draw = postfx_draw[:postfx_draw.index('\n}\n')]
assert 'gl_postfx_apply_scaled( &nx_postfx_funcs, &osk->postfx, width, height, picture, nx_postfx_aa, easu,' in postfx_draw
# With display mode emulation on, EASU takes the picture from the framebuffer
# the program drew in, over its place on the screen, instead of win32u's
# bilinear one. A program's gamma ramp goes over the picture last, under the
# overlays: win32u's own draw for it was black on the console and is not
# reached there.
opengl = (root / 'dlls/win32u/opengl.c').read_text()
blit = opengl[opengl.index('static void blit_framebuffer_surface( struct opengl_drawable *drawable )\n{'):]
blit = blit[:blit.index('\n}\n')]
assert blit.index('origin.y = screen_height - screen_rect.bottom;') < \
    blit.index('if (wine_nx_gl_easu_takes( target, screen, drawable->read_fbo, src, origin, dst )) return;') < \
    blit.index('funcs->p_glClear( GL_COLOR_BUFFER_BIT );') < \
    blit.index('if (drawable->srgb) funcs->p_glEnable( GL_FRAMEBUFFER_SRGB );')
assert blit.index('if (!use_default_gamma_ramp()) wine_nx_gl_gamma_over();') < blit.index('wine_nx_gl_easu_takes(')
assert '#ifdef __SWITCH__\n    blit = TRUE;\n#endif\n    if (blit)' in blit
assert at < draw.index('if (target->gamma) nx_gamma_draw( osk, target );') < draw.index('nx_fps_gl_draw( osk, height );')
assert setup.index('nx_gamma_wanted = FALSE;') < setup.index('return;')
# A picture EASU could not enlarge is not left to it again.
fails = winnx[winnx.index('static void nx_easu_fails( BOOL render_scaled, const char *why )\n{'):]
assert '__atomic_exchange_n( &nx_easu_failed, TRUE, __ATOMIC_RELAXED )' in fails[:fails.index('\n}\n')]
assert postfx_draw.count('if (easu) nx_easu_fails( target->render_scaled,') == 2
# The tuning reaches the passes: CMAA2's threshold, colour edges and extra
# sharpening, FXAA's preset.
assert 'osk->postfx.aa_edge_threshold = nx_postfx_threshold;' in postfx_draw
assert 'osk->postfx.aa_color_edges = nx_postfx_color_edges;' in postfx_draw
assert 'osk->postfx.aa_sharpening = nx_postfx_sharpening;' in postfx_draw
assert 'osk->postfx.fxaa_preset = nx_postfx_fxaa_preset;' in postfx_draw
# Intel's CMAA2 presets: the edge thresholds, extra sharpness's contrast and
# blur amounts, and its colour edge path.
assert 'static const float launcher_aa_thresholds[] = { 0.07f, 0.05f, 0.10f, 0.15f };' in \
    (wine / 'source/launcher_settings.h').read_text()
for text in ('greaterThan(e - contrast, vec2(edge_threshold))', 'uniform float edge_contrast;', 'uniform int color_edges;',
             'uniform float shape_blur;', 'uniform float dampen_base;', 'uniform float dampen_div;',
             'fx->aa_sharpening ? 0.15f : 0.10f', 'fx->aa_sharpening ? 0.07f : 0.10f',
             'fx->aa_sharpening ? 1.15f : 1.30f', 'fx->aa_sharpening ? 8.0f : 10.0f',
             'fx->aa_sharpening ? 0.11f : 0.15f', 'uniform float blend_dampen;'):
    assert text in postfx, text
# FXAA 3.11's presets as the steps along an edge.
for p in ('p10[] = { 1.5f, 3.0f, 12.0f }', 'p11[] = { 1.0f, 1.5f, 3.0f, 12.0f }', 'p12[] = { 1.0f, 1.5f, 2.0f, 4.0f, 12.0f }',
          'p13[] = { 1.0f, 1.5f, 2.0f, 2.0f, 4.0f, 12.0f }', 'p14[] = { 1.0f, 1.5f, 2.0f, 2.0f, 2.0f, 4.0f, 12.0f }',
          'p15[] = { 1.0f, 1.5f, 2.0f, 2.0f, 2.0f, 2.0f, 4.0f, 12.0f }', 'uniform float steps[12];'):
    assert p in postfx or p in (wine / 'source/fxaa_steps.h').read_text(), p
# What ran is logged, CMAA2 or the FXAA it gave way to, and why it did, once.
assert 'gl_postfx_aa_name( osk->postfx.aa ),' in postfx_draw
assert 'if (error[0]) nx_log( "[NXGL] %s", error );' in postfx_draw

# CMAA2 (Intel, Apache-2.0): credited where its port is, and in the documentation.
assert 'Copyright (c) 2018 Intel Corporation, Apache\n * License 2.0' in postfx
technical = (root / 'documentation/technical.md').read_text()
assert '[CMAA2](https://github.com/GameTechDev/CMAA2) | Intel Corporation | Apache-2.0 |' in technical
# Its four passes, and the buffers bound as it wants them and put back.
for name in ('gl_postfx_cmaa2_edges', 'gl_postfx_cmaa2_args', 'gl_postfx_cmaa2_candidates', 'gl_postfx_cmaa2_apply'):
    assert f'static const char {name}[] =' in postfx, name
assert 'gl_postfx_compute_save( f, &compute );' in postfx and 'gl_postfx_compute_restore( f, &compute );' in postfx

runtime = (wine / 'source/runtime.c').read_text()
assert 'wine_nx_gl_postfx_configure( 0, 0, 0.4f, 0, 0, 0, 0 );' in runtime
# A frame shown between glBegin and glEnd (Prey, as a level comes up) is left
# alone before any name is looked at: they would all seem deleted.
overlays = winnx[winnx.index('static void nx_osk_draw_gl( const struct nx_osk_target *target )\n{'):]
assert overlays.index('if (!gl_postfx_takes_calls(') < overlays.index('nx_osk_gl[i].context == context')
assert re.search(r'wine_nx_gl_postfx_configure\( settings\.anti_aliasing, settings\.upscaling,\s*'
                 r'launcher_sharpness_values\[settings\.upscaling_sharpness\],\s*'
                 r'launcher_aa_thresholds\[settings\.anti_aliasing_threshold\],\s*'
                 r'settings\.anti_aliasing_color_edges, settings\.anti_aliasing_sharpening,\s*'
                 r'launcher_fxaa_presets\[settings\.fxaa_quality\] \);', runtime)
assert 'void wine_nx_gl_postfx_configure(int anti_aliasing, int upscaling, float sharpness, float edge_threshold,' in \
    (wine / 'source/graphics_config.h').read_text()

# The order: the post-processing, the gamma ramp, frame generation, and over
# each finished picture the scanlines, under the menu, the cursor and the rate.
order = [overlays.index(step) for step in (
    'nx_postfx_draw( osk, target );', 'nx_gamma_draw( osk, target );', 'made = nx_framegen_draw( osk,', '    for (;;)\n',
    'nx_grain_draw( osk, grain, &lines, width, height )',
    'nx_scan_gl_draw( osk, &lines, width, height );', 'nx_menu_gl_draw( osk, &frame, height );',
    'nx_cursor_gl_draw( osk, cursor_x', 'nx_fps_gl_draw( osk, height );')]
assert order == sorted(order), order
# The hotbar, under the cursor, never with the menu or the keyboard; not where
# Vulkan's frame generation draws it over what it shows.
bar = overlays.index('nx_overlay_gl_texture( osk, &frame, width, height, TRUE );')
assert overlays.index('nx_overlay_gl_texture( osk, &frame, width, height, FALSE );') < bar < order[-2]
assert 'BOOL bar_on = !paced && !overlay_visible && wine_nx_hotbar_frame( width, height, &frame );' in overlays
# Frame generation of Vulkan's draws them itself, over what it shows.
assert 'BOOL scan_on = !paced && scanlines_for(' in overlays
assert 'int grain = paced ? 0 : ' in overlays
assert 'BOOL edges_on = !paced && screen_edges_for(' in overlays and 'else if (scan_on || edges_on)' in overlays
# Vulkan's and Direct3D's: the same settings, before the scaling and frame
# generation, never for the frames Zink presents.
assert re.search(r'wine_nx_vk_aa_configure\( settings\.anti_aliasing, launcher_aa_thresholds\[settings\.anti_aliasing_threshold\],\s*'
                 r'settings\.anti_aliasing_color_edges, settings\.anti_aliasing_sharpening,\s*'
                 r'launcher_fxaa_presets\[settings\.fxaa_quality\] \);', runtime)
vulkan = (root / 'dlls/win32u/vulkan.c').read_text()
present = vulkan[vulkan.index('static VkResult win32u_vkQueuePresentKHR('):]
order = [present.index(step) for step in ('nx_aa_present( queue,', 'nx_submit_scaled( queue,', 'wine_nx_framegen_present(',
                                          'nx_overlays_present( queue,', 'wine_nx_lsfg_present(')]
assert order == sorted(order), order
assert 'nx_aa_' not in (root / 'dlls/win32u/winnx_gl_present.h').read_text()
if shutil.which('glslangValidator') and os.environ.get('WINE_NX_CHECK_SPV'):
    subprocess.run([sys.executable, '-B', str(root / 'tools/make_postfx_shaders.py'), '--check'], check=True)
launcher = (wine / 'source/launcher.c').read_text()
assert 'ADD_ROW( ROW_ANTI_ALIASING, SECTION_POST_PROCESSING, "Anti-aliasing",' in launcher
assert 'case ROW_ANTI_ALIASING:' in launcher
for row in ('ROW_AA_THRESHOLD', 'ROW_AA_SHARPENING', 'ROW_AA_EDGES', 'ROW_FXAA_QUALITY'):
    assert f'ADD_ROW( {row}, SECTION_POST_PROCESSING,' in launcher and f'case {row}:' in launcher, row
settings = (wine / 'source/launcher_settings.h').read_text()
assert 'static const char *const launcher_anti_aliasing_values[] = { "off", "fxaa", "cmaa2" };' in settings
print('OpenGL post-processing: settings, the runtime, the swap under the overlays, CMAA2 or the FXAA it gives way '
      'to, FSR upscaling of a smaller mode and the state put back')
