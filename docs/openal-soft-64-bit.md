# OpenAL Soft: what the runtime does and how the DLLs are built

Both of OpenAL Soft's builds are in
[`berlint-hub/autorun-horizon-dlls`](https://github.com/berlint-hub/autorun-horizon-dlls):
the 32-bit one since its PR #21 (rebuilt as version 2 in PR #23) and the 64-bit
one since its PR #22. A card downloads them with the other Windows DLLs. The
Autorun side is in PRs #85, #86 and #90 here: the setting, the search path,
`ALSOFT_CONF` and the DLL manager's folders. The DLL manager knows
`drive_c/openal-soft` from `autorun-401` and `drive_c/openal-soft64` from
`autorun-403`.

## What the runtime does

Autorun's launcher gives a program an `OpenAL` setting (General, under
`Audio profile`):

| Choice | What the runtime does |
|---|---|
| `Automatic` | nothing; the program gets its own `OpenAL32.dll`, or Wine's |
| `OpenAL Soft (HRTF, headphones)` | uses OpenAL Soft in place of the program's own `OpenAL32.dll`: its directory goes on the DLL search path (first in `DllPath`, and in `PATH` and `WINE_NX_GRAPHICS_PATH`) and `WINE_NX_OPENAL` names the file; writes `hrtf = true` and `hrtf-mode = ambi1` (about a fifth of the default mode's work with 24 sounds) to its `alsoft.ini` and names that file in `ALSOFT_CONF` |
| `OpenAL Soft (full HRTF, more CPU)` | the same, with `hrtf-mode = full`: a filter for every sound |
| `OpenAL Soft (no HRTF)` | the same, with `hrtf = false` |

The directory has to be on both search paths. `DllPath` is where a program's
static imports are found. `LoadLibrary("OpenAL32.dll")`, which most games use,
searches the path ntdll builds (`get_dll_load_path`) from
`WINE_NX_GRAPHICS_PATH` and `PATH`.

Up to `autorun-483` a program that carries its own `OpenAL32.dll` kept it, as
the program's directory was searched first, so the setting did nothing for most
games. DiRT's own, Creative's with `wrap_oal.dll`, unpacks the game's ADPCM
sounds on the game's own thread again and again, 21 to 34 % of that thread's
time. Now the directory is first in `DllPath`, and ntdll
(`wine_nx_chosen_openal`) takes the file `WINE_NX_OPENAL` names for any
`OpenAL32.dll` a program loads, by name or by path. The second part needs
version 5 of `syswow64\ntdll.dll` or version 6 of `system32\ntdll.dll` from the
DLL repository; with an older one a program that loads OpenAL at run time keeps
its own.

OpenAL Soft reads `%APPDATA%\alsoft.ini`,
the `alsoft.ini` beside the program's `.exe` and the file `ALSOFT_CONF` names,
but never the one beside its own DLL (`alc/alconfig.cpp`, `ReadALConfig`).
Without `ALSOFT_CONF` the HRTF choice would not be read.

The directory depends on the machine the program was built for, because
**both of OpenAL Soft's builds are called `OpenAL32.dll`**, the name a program
imports:

| Machine | Directory | What Windows resolves |
|---|---|---|
| `0x014c` (i386) | `C:\openal-soft` | `openal-soft\OpenAL32.dll` |
| `0x8664` (AMD64) | `C:\openal-soft64` | `openal-soft64\OpenAL32.dll` |
| anything else | — | the program's own OpenAL, logged as such |

The runtime checks that the file exists before it uses the directory. A card
without it, for example one on a build from before the DLL manager knew the
folder, is not broken. The runtime logs

```
[AUDIO] OpenAL Soft for 64-bit programs is not installed (...); the program's OpenAL is its own
```

and the game keeps its own OpenAL, with no HRTF.

## The payloads

| | 32-bit | 64-bit |
|---|---|---|
| File | `drive_c/openal-soft/OpenAL32.dll`, version 3 | `drive_c/openal-soft64/OpenAL32.dll`, version 2 |
| Recipe | `tools/build-openal.py --arch i386`, `EXTRA` key `openal-soft-i386` | `tools/build-openal.py --arch x86_64`, `EXTRA` key `openal-soft-amd64` |
| Validator | `tools/openal_payload.py`: PE32, i386 | the same: PE32+, AMD64 |
| Source | OpenAL Soft 1.25.2, `kcat/openal-soft@b2c48f77` | the same |
| Options | WinMM only, Release, the default HRTF data set built in | the same |
| Change | devices called `Generic Software` or `Generic Hardware`, Creative's names, are the default one: a game may have kept such a name in its settings | the same |

`alsoft.ini` is not shipped with either. The runtime writes it beside the DLL it
belongs to and names it in the program's `ALSOFT_CONF`. Each build keeps its
own file, and a card that never turns the setting on keeps whatever it has
there.

## How they are built

One recipe builds both, from the same source with the same OpenAL Soft
options. On top of those, four things are needed:

- **The toolchain is pinned** to llvm-mingw 20260505 (clang 22.1.5), the one
  the rest of the DLL repository and `build.sh` use, and the script checks
  it. The linker writes no time stamp (`--no-insert-timestamp`), so each DLL
  can be built again byte for byte.
- **`HAVE_WFUNCTION_EFFECTS=OFF`.** OpenAL Soft turns on clang's
  function-effects diagnostics, as errors, on every clang that has them (20
  and later). At this revision its mixers' `nonblocking` functions call the
  `_uz` literal operator, whose narrowing check can throw where `size_t` is
  32 bits, so no such clang builds the i386 DLL as it is. Setting the
  check's result beforehand keeps the diagnostics off. They only check
  annotations: the x86_64 DLL is the same, byte for byte, with them or
  without. `-Wno-error=function-effects` in `CMAKE_CXX_FLAGS` is not enough,
  because OpenAL Soft's own `-Werror=function-effects` comes after it.
- **libc++ and libunwind are linked in** (`ALSOFT_STATIC_LIBGCC`,
  `ALSOFT_STATIC_STDCXX`). Otherwise llvm-mingw links them as `libc++.dll`,
  which no card has, so the DLL would not load. `openal_payload.py` refuses
  any DLL that imports something other than Windows' own modules and the CRT
  api sets (which Wine's apiset schema maps to `ucrtbase.dll`).
- **They are stripped** of debug information, as Wine's modules are.

`tests/test_openal_payload.py` there checks both payloads: machine and
format, exports, imports, the HRTF data set, the manifest entry with its pin
and compressed copy, and the license.

The first 32-bit DLL (version 1, PR #21) could not be built again from its
recipe. Every clang from 20 on stopped on `-Werror=function-effects`, and
clang 19's DLL imported `libc++.dll`. Version 2 is built by the recipe above.
It imports what version 1 did, plus `api-ms-win-crt-filesystem`
(`_lock_file`, `_unlock_file`, which Wine's ucrtbase has).

## Not needed

- No `DllOverrides`. The directory is on the search path, ahead of `system32`
  and behind the program's own directory, so a game carrying its own
  `OpenAL32.dll` beside its executable still wins.
- Not the Creative installer's router. That `OpenAL32.dll` loads `*oal.dll`
  drivers and would add a second layer over OpenAL Soft.
