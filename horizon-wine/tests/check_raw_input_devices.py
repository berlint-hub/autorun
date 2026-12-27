#!/usr/bin/env python3
"""The mouse and the keyboard in raw input's list of devices (add_system_device
in dlls/win32u/rawinput.c).

Every WM_INPUT names the device it comes from: horizon.c calls the mouse 1 and
the keyboard 2, as Wine's server does. No winebus.sys runs here to make devices
of them, so GetRawInputDeviceList said that the computer has no mouse, and
GetRawInputDeviceInfo knew nothing of the handle in a message a program had
just got -- after a walk through the registry, for each of them. Quake Live and
other shooters pick their mouse from that list. The gamepad is not in it: no
WM_INPUT carries its reports, and SDL would take it from XInput and wait."""
from pathlib import Path
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
source = (root / 'dlls/win32u/rawinput.c').read_text()

def between(start, end):
    first = source.index(start)
    return source[first:source.index(end, first)]

handles = [int(re.search(r'#define %s\s+\(\(HANDLE\)(\d+)\)' % name, source).group(1))
           for name in ('WINE_MOUSE_HANDLE', 'WINE_KEYBOARD_HANDLE')]
for value, name, header in zip(handles, ('HORIZON_WINE_MOUSE_HANDLE', 'HORIZON_WINE_KEYBOARD_HANDLE'),
                               ('horizon_mouse.h', 'horizon_keyboard.h')):
    said = re.search(r'#define %s\s+(\d+)' % name, (root / 'dlls/ntdll/unix' / header).read_text())
    assert int(said.group(1)) == value, name

hid = (root / 'horizon-wine/source/carafe_hid.c').read_text()
assert 'case IOCTL_HID_GET_WINE_RAWINPUT_HANDLE' not in hid

fixture = r'''
#include <assert.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "windef.h"
#include "winbase.h"
#include "winuser.h"
#include "wine/list.h"

#undef FIELD_OFFSET
#define FIELD_OFFSET(type, field) ((LONG)offsetof(type, field))
#define TRACE(...) do { } while (0)
#define FIXME(...) do { } while (0)

struct hid_value_caps { int x; };
struct hid_collection_node { int x; };
struct hid_preparsed_data { USHORT caps_size, number_link_collection_nodes; struct hid_value_caps value_caps[1]; };

static DWORD last_error;
#define RtlSetLastWin32Error( error ) (last_error = (error))
static unsigned int now = 10000, walks, closed;
static unsigned int NtGetTickCount( void ) { return now; }
static void NtClose( HANDLE handle ) { assert( handle ); closed++; }

static size_t test_wcslen( const WCHAR *text ) { size_t n = 0; while (text[n]) n++; return n; }
static WCHAR *test_wcscpy( WCHAR *to, const WCHAR *from ) { memcpy( to, from, (test_wcslen( from ) + 1) * sizeof(*to) ); return to; }
#define wcslen test_wcslen
#define wcscpy test_wcscpy

@DEFINES@
@STATE@

static const WCHAR guid_devinterface_hidW[] = {'h',0}, guid_devinterface_keyboardW[] = {'k',0},
                   guid_devinterface_mouseW[] = {'m',0};
static int gamepad;

/* The registry's part: a gamepad some driver would have registered. */
static void enumerate_devices( DWORD type, const WCHAR *class )
{
    struct device *device;

    walks++;
    if (type != RIM_TYPEHID || !gamepad) return;
    assert( class == guid_devinterface_hidW );
    device = calloc( 1, sizeof(*device) );
    device->file = (HANDLE)0x44;
    device->handle = (HANDLE)5;
    device->info.dwType = RIM_TYPEHID;
    list_add_tail( &devices, &device->entry );
}

@LIST@

static void name_of( HANDLE handle, const char *expected )
{
    WCHAR name[MAX_PATH];
    UINT size = 0, i;

    assert( !NtUserGetRawInputDeviceInfo( handle, RIDI_DEVICENAME, NULL, &size ) );
    assert( size == strlen( expected ) + 1 );
    assert( NtUserGetRawInputDeviceInfo( handle, RIDI_DEVICENAME, name, &size ) == size );
    for (i = 0; i < size; i++) assert( name[i] == (unsigned char)expected[i] );
    size = 3;
    assert( NtUserGetRawInputDeviceInfo( handle, RIDI_DEVICENAME, name, &size ) == ~0u );
    assert( last_error == ERROR_INSUFFICIENT_BUFFER );
}

int main( void )
{
    RAWINPUTDEVICELIST list[4];
    RID_DEVICE_INFO info;
    UINT count = 0, size, before;

    /* What a program asks first: how many, then which. */
    assert( !NtUserGetRawInputDeviceList( NULL, &count, sizeof(*list) ) && count == 2 );
    assert( NtUserGetRawInputDeviceList( list, &count, sizeof(*list) ) == 2 );
    assert( list[0].hDevice == (HANDLE)1 && list[0].dwType == RIM_TYPEMOUSE );
    assert( list[1].hDevice == (HANDLE)2 && list[1].dwType == RIM_TYPEKEYBOARD );
    count = 1;
    assert( NtUserGetRawInputDeviceList( list, &count, sizeof(*list) ) == ~0u && count == 2 );

    /* And what sent it a message: no walk through the registry for that. */
    before = walks;
    size = sizeof(info);
    memset( &info, 0xcc, sizeof(info) );
    assert( NtUserGetRawInputDeviceInfo( (HANDLE)1, RIDI_DEVICEINFO, &info, &size ) == sizeof(info) );
    assert( info.cbSize == sizeof(info) && info.dwType == RIM_TYPEMOUSE );
    assert( info.mouse.dwNumberOfButtons == 5 && !info.mouse.fHasHorizontalWheel );
    assert( NtUserGetRawInputDeviceInfo( (HANDLE)2, RIDI_DEVICEINFO, &info, &size ) == sizeof(info) );
    assert( info.dwType == RIM_TYPEKEYBOARD && info.keyboard.dwNumberOfKeysTotal == 101 );
    name_of( (HANDLE)1, "\\\\?\\HID#VID_845E&PID_0001#0&0000&0&0#{378de44c-56ef-11d1-bc8c-00a0c91405dd}" );
    name_of( (HANDLE)2, "\\\\?\\HID#VID_845E&PID_0002#0&0000&0&0#{884b96c3-56ef-11d1-bc8c-00a0c91405dd}" );
    size = 0;
    assert( !NtUserGetRawInputDeviceInfo( (HANDLE)1, RIDI_PREPARSEDDATA, NULL, &size ) && !size );
    assert( walks == before );
    assert( NtUserGetRawInputDeviceInfo( (HANDLE)9, RIDI_DEVICEINFO, &info, &size ) == ~0u );
    assert( last_error == ERROR_INVALID_HANDLE && walks == before + 3 );

    /* The list made again: one of each still, and only what was opened is closed. */
    gamepad = 1;
    now += 5000;
    count = 4;
    assert( NtUserGetRawInputDeviceList( list, &count, sizeof(*list) ) == 3 && !closed );
    assert( list[2].hDevice == (HANDLE)5 && list[2].dwType == RIM_TYPEHID );
    gamepad = 0;
    now += 5000;
    assert( NtUserGetRawInputDeviceList( list, &count, sizeof(*list) ) == 2 && closed == 1 );
    puts( "raw input: a mouse and a keyboard, known by the handles their messages carry" );
    return 0;
}
'''

parts = {
    '@DEFINES@': between('#define WINE_MOUSE_HANDLE', '#ifdef _WIN64'),
    '@STATE@': between('struct device\n{', 'static RAWINPUTDEVICE *registered_devices')
               + between('static struct list devices', 'static struct device *add_device('),
    '@LIST@': between('#ifdef __SWITCH__\n/* The mouse', '/**********************************************************************\n *         NtUserGetRawInputBuffer '),
}
for name, text in parts.items():
    fixture = fixture.replace(name, text)
with tempfile.TemporaryDirectory() as tmp:
    test = Path(tmp) / 'raw_input_devices.c'
    test.write_text(fixture)
    binary = Path(tmp) / 'raw_input_devices'
    subprocess.run(['cc', '-std=gnu11', '-Wall', '-Wno-unused-function', '-Wno-unknown-pragmas', '-Werror', '-O1', '-g',
                    '-fshort-wchar', '-fsanitize=address,undefined', '-D__SWITCH__', '-D__WINESRC__', '-D_NTSYSTEM_', '-DWINE_NO_LONG_TYPES',
                    '-I', str(root / 'include'), '-o', str(binary), str(test), '-lpthread'], check=True)
    print(subprocess.run([str(binary)], check=True, capture_output=True, text=True).stdout.strip())
