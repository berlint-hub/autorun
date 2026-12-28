#!/usr/bin/env python3
"""win32u's Vulkan (dlls/win32u/vulkan.c) with frame generation
(source/framegen.c) behind it, all of both: built for this machine with the
console's switches and run by tests/vulkan_framegen.c, which makes Mesa's
lavapipe look like the console's driver and is the program as well: a Vulkan
one, and Mesa's OpenGL with either of its drivers, Zink and nvc0 (dlls/win32u/
winnx_gl_present.h).

Usage: check_vulkan_framegen.py [-v] [test...]   what vulkan_framegen.c takes
WINE_NX_HOST_CC picks the compiler and FRAMEGEN_CFLAGS adds to its flags, for
a sanitizer. Needs libvulkan.so.1 and lavapipe; with Khronos' validation layer
there as well, what that says is a failure."""
from pathlib import Path
import glob
import os
import shlex
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[2]
tests = root / 'horizon-wine/tests'
compiler = os.environ.get('WINE_NX_HOST_CC', 'cc')
more = shlex.split(os.environ.get('FRAMEGEN_CFLAGS', ''))

# As horizon-wine/CMakeLists.txt has win32u's Vulkan compiled for the console.
switches = ['__SWITCH__', '__WINESRC__', 'WINE_UNIX_LIB', '_WIN64', '_NTSYSTEM_', '_ACRTIMP=', 'WINBASEAPI=',
            'WINE_NO_TRACE_MSGS', 'WINE_NO_DEBUG_MSGS', 'WINE_NX_MESA_SWITCH', 'WINE_NX_LSFG']
includes = ['horizon-wine/syntax', 'include', 'dlls/ntdll', 'dlls/ntdll/unix', 'dlls/win32u']

with tempfile.TemporaryDirectory(prefix='wine-nx-vk-framegen-') as directory:
    directory = Path(directory)
    # Made by widl in a build of Wine, and nothing here needs what is in them.
    for name in ('shlobj.h', 'objbase.h', 'ole2.h', 'oleauto.h'):
        (directory / name).write_text('')
    common = [compiler, '-std=gnu11', '-O2', '-g', *more]
    builds = [
        subprocess.Popen([*common, '-Wall', '-Wno-unused-function', '-Wno-unused-variable',
                          '-Werror=implicit-function-declaration', '-Werror=int-conversion',
                          *(f'-D{switch}' for switch in switches), '-include', 'stdint.h', '-I', str(directory),
                          *(f'-I{root / include}' for include in includes),
                          '-c', str(tests / 'vulkan_framegen.c'), '-o', str(directory / 'vulkan.o')]),
        subprocess.Popen([*common, '-Wall', '-Wextra', '-Werror', '-c', str(root / 'horizon-wine/source/framegen.c'),
                          '-o', str(directory / 'framegen.o')]),
        subprocess.Popen([*common, '-Wall', '-Wextra', '-Werror', '-c', str(root / 'horizon-wine/source/framegen_depth.c'),
                          '-o', str(directory / 'framegen_depth.o')]),
        subprocess.Popen([*common, '-Wall', '-Wextra', '-Werror', '-I', str(root / 'horizon-wine/source'),
                          '-c', str(tests / 'postfx_reference.c'), '-o', str(directory / 'reference.o')]),
    ]
    if any([build.wait() for build in builds]):
        sys.exit('it does not build')
    # What vulkan.c asks of the rest of win32u and is never called for here
    # stays without an address.
    subprocess.run([*common, str(directory / 'vulkan.o'), str(directory / 'framegen.o'), str(directory / 'framegen_depth.o'),
                    str(directory / 'reference.o'), '-Wl,--unresolved-symbols=ignore-all',
                    '-ldl', '-lm', '-lpthread', '-o', str(directory / 'vulkan_framegen')], check=True)
    env = dict(os.environ)
    if 'VK_ICD_FILENAMES' not in env and 'VK_DRIVER_FILES' not in env:
        if icds := glob.glob('/usr/share/vulkan/icd.d/lvp_icd*.json'):
            env['VK_ICD_FILENAMES'] = icds[0]
    sys.exit(subprocess.run([str(directory / 'vulkan_framegen'), *sys.argv[1:]], env=env, timeout=600).returncode)
