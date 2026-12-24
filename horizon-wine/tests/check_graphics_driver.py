#!/usr/bin/env python3
"""A program's Graphics driver setting (launcher_settings.h): read from its
settings file, written back, the key it had first moved over, nxvk (a runtime
that is gone, Zink on NVK) read as Zink, and anything else read as the
default; and the runtime giving Zink to a program set to it."""
from pathlib import Path
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
source = root / 'horizon-wine/source'
test = r'''
#include <assert.h>
#include <stdio.h>
#include "launcher_settings.h"
static void roundtrip(const char *text, int want, const char *key_after) {
    struct launcher_kv kv = {{0}, 0}; struct launcher_settings s;
    snprintf(kv.text, sizeof(kv.text), "%s", text); kv.size = strlen(kv.text);
    launcher_settings_read(&kv, &s);
    assert((int)s.graphics_driver == want);
    assert(launcher_settings_write(&kv, &s));
    if (key_after) assert(strstr(kv.text, key_after)); else assert(!strstr(kv.text, "graphics-driver"));
    assert(!strstr(kv.text, "gl-driver"));
}
int main(void) {
    struct launcher_kv kv = {{0}, 0}; struct launcher_settings s;
    roundtrip("", LAUNCHER_GRAPHICS_NVC0, NULL);
    roundtrip("graphics-driver=zink\n", LAUNCHER_GRAPHICS_ZINK, "graphics-driver=zink");
    roundtrip("graphics-driver=nxvk\n", LAUNCHER_GRAPHICS_ZINK, "graphics-driver=zink");
    roundtrip("gl-driver=zink\n", LAUNCHER_GRAPHICS_ZINK, "graphics-driver=zink");
    roundtrip("graphics-driver=bogus\n", LAUNCHER_GRAPHICS_NVC0, NULL);
    launcher_settings_read(&kv, &s);
    s.graphics_driver = LAUNCHER_GRAPHICS_COUNT;
    assert(!launcher_settings_write(&kv, &s));
    return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='autorun-graphics-driver-') as tmp:
    c, exe = Path(tmp) / 'test.c', Path(tmp) / 'test'
    c.write_text(test)
    subprocess.run(['cc', '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                    '-I', str(source), str(c), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)

runtime = (source / 'runtime.c').read_text()
# One runtime: nothing hands a program over to another.
assert 'runtime_switch_graphics_runtime' not in runtime and 'WINE_NX_NXVK' not in runtime
# The console menu's catalog is not on the stack (some 560 KB of it).
console = (source / 'launcher_console.c').read_text()
assert 'static struct launcher_catalog catalog;' in console
# A runtime started again runs in the loader's one process: whatever one leaves
# running goes on into the next. USB's watcher thread is ended on every way out.
leave = runtime[runtime.index('static int leave_cleanly( void )'):]
leave = leave[:leave.index('\n}\n')]
assert 'wine_nx_usb_stop()' in leave and leave.index('wine_nx_usb_stop()') < leave.index('socketExit();')
# NVK's compressed images each take an allocation and compression tags of
# their own, and Zink ran out of them: off for Zink on mesa-switch, before a
# Vulkan instance reads NVK_DEBUG, unless asked for.
compression = runtime[runtime.index('static void runtime_nvk_compression( const char *what )'):]
compression = compression[:compression.index('\n}\n')]
assert 'config_bool( "nvk-compression", 0,' in compression and 'no_compression' in compression
zink = runtime[runtime.index('if (settings.graphics_driver == LAUNCHER_GRAPHICS_ZINK && runtime_mesa_has_zink())'):]
zink = zink[:zink.index('unsetenv( "MESA_SWITCH_GL_DRIVER" );')]
assert 'runtime_nvk_compression(' in zink and 'setenv( "MESA_SWITCH_GL_DRIVER", "zink", 1 );' in zink
# The switch-dev image's mesa-switch has no Zink, and its EGL then refuses the
# display: a game set to Zink then runs on nvc0.
has = runtime[runtime.index('static int runtime_mesa_has_zink( void )'):]
has = has[:has.index('\n}\n')]
assert "extern void zink_create_screen( void ) __attribute__((weak));" in has
assert '.mesa_zink = runtime_mesa_has_zink(),' in runtime
# 32-bit programs' persistent buffer maps: NVK claims placed maps and fd export
# that it cannot do on Horizon, so Wine's Vulkan path is off on the Switch and
# buffer storage is pinned memory's (mesa-switch) or hidden (Zink), not left to
# fail (WineD3D's "Failed to map chunk memory").
wgl = (root / 'dlls/opengl32/unix_wgl.c').read_text()
vk = wgl[wgl.index('static BOOL initialize_vk_device( TEB *teb, const struct opengl_context *ctx )'):]
vk = vk[:vk.index('if (!ctx->extensions[GL_EXT_memory_object_fd] )')]
assert re.search(r'#ifdef __SWITCH__\n(    /\*.*\n|     \*.*\n)*    return FALSE;\n#endif', vk)
# The page pinned memory is tried with is never given back: Zink lets go of it
# after ntdll would have given its address out again (Anachronox's Z_Malloc).
probe = wgl[wgl.index('static BOOL pinned_memory_works( const struct opengl_funcs *funcs )'):]
probe = probe[:probe.index('\n}\n')]
assert 'NtAllocateVirtualMemory(' in probe and 'NtFreeVirtualMemory' not in probe
# The loading screen's first frame is drawn with the program's context, and
# none is made or destroyed for it: every context of the screen shares the
# screen's one nvc0 pushbuffer on mesa-switch. (Vampire's freeze on "corrupt or
# oversized bufctx list" was display mode emulation's, not this frame's.)
winnx = (root / 'dlls/win32u/winnx_opengl.c').read_text()
first = winnx[winnx.index('static void nx_screen_first_frame('):]
first = first[:first.index('\n}\n')]
assert 'eglCreateContext' not in first and 'eglDestroyContext' not in first
assert 'EGLContext context = funcs->p_eglGetCurrentContext();' in first
assert 'eglDestroyContext' not in winnx
# The settings menu and the cursor are drawn in the program's context at its
# swap; wined3d leaves glClipControl(GL_UPPER_LEFT) there, and with display
# mode emulation off the menu came out upside down. The quad is drawn from the
# bottom up and the program's origin put back.
quad = winnx[winnx.index('static BOOL nx_quad_gl_draw('):]
quad = quad[:quad.index('\n}\n')]
assert re.search(r'if \(\(clip_origin = nx_quad_gl_clip_origin\(\)\) == GL_UPPER_LEFT\)\s*\{\s*'
                 r'funcs->p_glGetIntegerv\( GL_CLIP_DEPTH_MODE, &clip_depth \);\s*'
                 r'p_glClipControl\( GL_LOWER_LEFT, clip_depth \);', quad)
assert quad.index('p_glClipControl( GL_LOWER_LEFT') < quad.index('p_glDrawArrays( GL_TRIANGLES, 0, 3 );') < \
    quad.index('if (clip_origin == GL_UPPER_LEFT) p_glClipControl( GL_UPPER_LEFT, clip_depth );')
origin = winnx[winnx.index('static GLint nx_quad_gl_clip_origin( void )'):]
origin = origin[:origin.index('\n}\n')]
assert 'if (!p_glClipControl) return 0;' in origin and 'if (!origin) funcs->p_glGetError();' in origin
launcher = (source / 'launcher.c').read_text()
assert 'wine-nx-runtime-nxvk' not in launcher and 'LAUNCHER_GRAPHICS_NXVK' not in launcher
print('graphics driver: setting read and written, old key and nxvk moved over to Zink, Zink given to the program')
