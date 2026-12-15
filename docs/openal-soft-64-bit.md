# OpenAL Soft: what the runtime does and how the DLLs are built

Both of OpenAL Soft's builds are in
[`berlint-hub/autorun-horizon-dlls`](https://github.com/berlint-hub/autorun-horizon-dlls):
the 32-bit one since its PR #21 and the 64-bit one since its PR #22. A card
downloads them with the other Windows DLLs. The Autorun side is in PRs #85, #86
and #90 here: the setting, the search path, `ALSOFT_CONF` and the DLL manager's
folders. The DLL manager knows `drive_c/openal-soft` from `autorun-401` and
`drive_c/openal-soft64` from `autorun-403`.

## What the runtime does

Autorun's launcher gives a program an `OpenAL` setting (General, under
`Audio profile`):

| Choice | What the runtime does |
|---|---|
| `Automatic` | nothing; the program gets its own `OpenAL32.dll`, or Wine's |
| `OpenAL Soft (HRTF, headphones)` | puts OpenAL Soft's directory on the DLL search path ahead of `system32` (`DllPath`, `PATH` and `WINE_NX_GRAPHICS_PATH`), writes `hrtf = true` to its `alsoft.ini` and names that file in `ALSOFT_CONF` |
| `OpenAL Soft (no HRTF)` | the same, with `hrtf = false` |

The directory has to be on both search paths. `DllPath` is where a program's
static imports are found. `LoadLibrary("OpenAL32.dll")`, which most games use,
searches the path ntdll builds (`get_dll_load_path`) from
`WINE_NX_GRAPHICS_PATH` and `PATH`. OpenAL Soft reads `%APPDATA%\alsoft.ini`,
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
| File | `drive_c/openal-soft/OpenAL32.dll` | `drive_c/openal-soft64/OpenAL32.dll` |
| Recipe | `tools/build-openal.py`, `EXTRA` key `openal-soft-i386` | `tools/build-openal64.py`, `EXTRA` key `openal-soft-amd64` |
| Validator | `tools/openal_payload.py` (PE32, i386) | `tools/openal_payload64.py` (PE32+, AMD64, imports) |
| Source | OpenAL Soft 1.25.2, `kcat/openal-soft@b2c48f77` | the same; the revision is taken from `openal_payload.py` |
| Options | WinMM only, Release, the default HRTF data set built in | the same, and see below |

`alsoft.ini` is not shipped with either. The runtime writes it beside the DLL it
belongs to and names it in the program's `ALSOFT_CONF`. Each build keeps its
own file, and a card that never turns the setting on keeps whatever it has
there.

## How the 64-bit one is built

It uses the same source and the same OpenAL Soft options as the 32-bit one,
plus four changes. Each one was needed:

- **The toolchain is pinned** to llvm-mingw 20260505 (clang 22.1.5), the one
  the rest of the DLL repository and `build.sh` use, and the script checks
  it. The linker writes no time stamp (`--no-insert-timestamp`), so the DLL
  can be built again byte for byte.
- **`-Wno-error=function-effects`.** OpenAL Soft turns that diagnostic into
  an error on every clang that has it (20 and later). At this revision its
  mixers' `nonblocking` functions call a literal operator that can throw, so
  no such clang builds the source as it is. The warning stays a warning and
  the generated code is unchanged.
- **libc++ and libunwind are linked in** (`ALSOFT_STATIC_LIBGCC`,
  `ALSOFT_STATIC_STDCXX`). Otherwise llvm-mingw links them as `libc++.dll`,
  which no card has, so the DLL would not load. `openal_payload64` refuses
  any DLL that imports something other than system32's modules and the CRT
  api sets (which Wine's apiset schema maps to `ucrtbase.dll`).
- **It is stripped** of debug information, as Wine's modules are.

`tests/test_openal_payload.py` there checks both payloads: machine and
format, exports, the HRTF data set, the manifest entry with its pin and
compressed copy, and the license.

## The 32-bit one

The shipped 32-bit `OpenAL32.dll` cannot be built again from
`tools/build-openal.py` as committed. Every clang from 20 on fails on
`-Werror=function-effects`. clang 19 builds it, but its DLL imports
`libc++.dll` and `libunwind.dll`, which the shipped DLL does not, so it is a
different file. Rebuilding it with the 64-bit recipe's options would make
both builds reproducible. Its version would then go to 2, and every card
would download it again.

## Not needed

- No `DllOverrides`. The directory is on the search path, ahead of `system32`
  and behind the program's own directory, so a game carrying its own
  `OpenAL32.dll` beside its executable still wins.
- Not the Creative installer's router. That `OpenAL32.dll` loads `*oal.dll`
  drivers and would add a second layer over OpenAL Soft.
