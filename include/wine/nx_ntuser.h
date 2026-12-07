/*
 * Wine-NX's own NtUserCallOneParam codes
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA 02110-1301, USA
 */

#ifndef __WINE_WINE_NX_NTUSER_H
#define __WINE_WINE_NX_NTUSER_H

/* Kept out of ntuser.h: the DLL pack pairs win32u.dll with a runtime by the
 * hash of ntuser.h among others (horizon-wine/runtime-interfaces.json), and a
 * code of Wine-NX's own changes nothing in win32u.dll, which passes any code
 * on. A runtime that does not know one answers 0, so either side may be from
 * before it. */

/* Direct3D's present on the program's thread (wined3d, Carafe's DXVK) waits
 * there for the next frame's turn, low latency's (the runtime's
 * low_latency.c); arg is the swap interval. Returns the code when the runtime
 * took it, 0 when it never will. A fixed value: DXVK, built apart from Wine,
 * passes the same. */
#define NtUserCallOneParam_WineNxLowLatencyPresent 0x4e584c4c

#endif /* __WINE_WINE_NX_NTUSER_H */
