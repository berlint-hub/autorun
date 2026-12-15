# OpenAL Soft's 64-bit payload

What `berlint-hub/autorun-horizon-dlls` needs to add, and why the 32-bit one
alone is not enough. It is written to be handed to whoever works on that
repository; the Autorun side is already done (PRs #85 and #86, release
`autorun-394`; the DLL manager knows `drive_c/openal-soft` from
`autorun-401` and `drive_c/openal-soft64` from the build after it).

## Why

Autorun's launcher gives a program an `OpenAL` setting (General, under
`Audio profile`):

| Choice | What the runtime does |
|---|---|
| `Automatic` | nothing; the program gets its own `OpenAL32.dll`, or Wine's |
| `OpenAL Soft (HRTF, headphones)` | puts OpenAL Soft's directory on the DLL search path ahead of `system32` (`DllPath`, `PATH` and `WINE_NX_GRAPHICS_PATH`), writes `hrtf = true` to its `alsoft.ini` and names that file in `ALSOFT_CONF` |
| `OpenAL Soft (no HRTF)` | the same, with `hrtf = false` |

The search path is both: `DllPath` is where a program's static imports are
found, while `LoadLibrary("OpenAL32.dll")`, which most games use, searches the
path ntdll makes (`get_dll_load_path`) from `WINE_NX_GRAPHICS_PATH` and `PATH`.
And OpenAL Soft reads `%APPDATA%\alsoft.ini`, the one beside the program's
`.exe` and the one `ALSOFT_CONF` names, never the one beside its own DLL
(`alc/alconfig.cpp`, `ReadALConfig`): without `ALSOFT_CONF` the HRTF choice
would not be read.

The directory is chosen by the machine the program was built for, because
**both of OpenAL Soft's builds are called `OpenAL32.dll`** — that is the name a
program imports:

| Machine | Directory | What Windows resolves |
|---|---|---|
| `0x014c` (i386) | `C:\openal-soft` | `openal-soft\OpenAL32.dll` |
| `0x8664` (AMD64) | `C:\openal-soft64` | `openal-soft64\OpenAL32.dll` |
| anything else | — | the program's own OpenAL, logged as such |

The runtime checks for the file before using the directory, so a card without
the 64-bit payload is not broken — it logs

```
[AUDIO] OpenAL Soft for 64-bit programs is not installed; the program's OpenAL is its own
```

and 64-bit games keep their own OpenAL, with no HRTF. Nothing else regresses.

## What exists today

`tools/build-openal.py` builds 1.25.2 from source for i386 only, and
`EXTRA` in `tools/build-dlls.py` carries it:

```python
dict(key='openal-soft-i386', build=build_openal_soft, category='audio', origin='openal-soft',
     license='LGPL-2.0-or-later', sources=['.'],
     identity=f'OpenAL Soft {OPENAL_VERSION} i386 WinMM',
     repo_inputs=['tools/build-openal.py', 'tools/openal_payload.py', 'LICENSES/VKD3D-Proton-LGPL-2.1.txt'],
     source_repo='kcat/openal-soft', source_commit=OPENAL_REVISION, source_version=OPENAL_VERSION,
     asset_repo='berlint-hub/autorun-horizon-dlls'),
```

and it lands at the right place already:

```python
def build_openal_soft(scratch):
    ...
    return [dict(file=payload / OPENAL_DLL, name=OPENAL_DLL, path='drive_c/openal-soft', arch='i386'), ...]
```

## What to add

A mirror of both files, for x86_64, landing at `drive_c/openal-soft64`.

**Build it from source.** Do not drop a binary from
`openal-soft-1.25.2-bin.zip` into the payload: every other file in this
repository is built here, and `NOTICE.md` says where each one comes from.

### 1. `tools/build-openal64.py`

Copy `tools/build-openal.py` and change:

| In `build-openal.py` | For 64-bit |
|---|---|
| `i686-w64-mingw32-{clang,clang++,windres,ar,ranlib}` | `x86_64-w64-mingw32-…` |
| `-DCMAKE_SYSTEM_PROCESSOR=x86` | `-DCMAKE_SYSTEM_PROCESSOR=x86_64` |
| `--build` default `build/openal-soft-i386` | `build/openal-soft-amd64` |
| `from openal_payload import …` | `from openal_payload64 import …` |

Keep every other flag **identical**, in particular

```
-DALSOFT_BACKEND_WINMM=ON -DALSOFT_BACKEND_WASAPI=OFF -DALSOFT_BACKEND_DSOUND=OFF
```

The runtime has WinMM and not WASAPI or DirectSound; a build with a different
backend would behave differently from the 32-bit one for no reason. Keep
`CMAKE_BUILD_TYPE=Release`, `ALSOFT_UTILS/EXAMPLES/TESTS=OFF`, and the same
pinned `REVISION`, so both builds are the same source.

### 2. `tools/openal_payload64.py`

Copy `tools/openal_payload.py` and change the two constants the validator pins:

```python
MACHINE_AMD64 = 0x8664
PE32_PLUS_MAGIC = 0x020B
```

- `_pe_layout` must accept `PE32_PLUS_MAGIC` where it now demands `PE32_MAGIC`
  (`0x010B`). A 64-bit image is PE32+; the check as written rejects it.
- `validate_image` must expect `MACHINE_AMD64`.

The optional header is **not** the same layout between PE32 and PE32+, so do not
only swap the magic and keep reading at PE32 offsets. The export directory is at
`optional + 112` for PE32+ (it is `optional + 96` for PE32), and
`DataDirectory` is eight bytes later throughout. `exported_names` reads
`export_rva, export_size` and then `number_of_names` at `directory + 24` and
`names_rva` at `directory + 32` — those are inside the directory itself and do
not move, so only the offset **to** the directory changes.

Keep `REQUIRED_EXPORTS` as it is: the same symbol names are exported by both.

### 3. `EXTRA` in `tools/build-dlls.py`

```python
dict(key='openal-soft-amd64', build=build_openal_soft64, category='audio', origin='openal-soft',
     license='LGPL-2.0-or-later', sources=['.'],
     identity=f'OpenAL Soft {OPENAL_VERSION} amd64 WinMM',
     repo_inputs=['tools/build-openal64.py', 'tools/openal_payload64.py', 'LICENSES/VKD3D-Proton-LGPL-2.1.txt'],
     source_repo='kcat/openal-soft', source_commit=OPENAL_REVISION, source_version=OPENAL_VERSION,
     asset_repo='berlint-hub/autorun-horizon-dlls'),
```

with

```python
def build_openal_soft64(scratch):
    run(sys.executable, tools / 'build-openal64.py')
    payload = repo / 'build/openal-soft-amd64/payload'
    return [dict(file=payload / OPENAL_DLL, name=OPENAL_DLL, path='drive_c/openal-soft64', arch='x86_64'),
            dict(license=(repo / 'LICENSES/VKD3D-Proton-LGPL-2.1.txt', 'OpenAL-LGPL-2.1'))]
```

## Worth checking once it builds

- `drive_c/openal-soft64/OpenAL32.dll` is **PE32+**, machine `0x8664`,
  `IMAGE_FILE_DLL` set, exporting the six names in `REQUIRED_EXPORTS`.
- It is smaller than a debug build and loads under FEX: a 64-bit game on a
  Switch is x86-64 translated, so nothing here is native ARM.
- `alsoft.ini` is **not** shipped. The runtime writes it beside the DLL it
  belongs to and names it in the program's `ALSOFT_CONF`, so each build keeps
  its own and a card that never turns the setting on keeps whatever it has
  there.
- HRTF needs the default HRTF data set compiled in; do not pass
  `-DALSOFT_HRTF_DEFS=OFF`.

## Not needed

- No `DllOverrides`. The directory is on the search path, ahead of
  `system32` and behind the program's own directory, so a game carrying its
  own `OpenAL32.dll` beside its executable still wins.
- No further change to Autorun. The path is already `C:\openal-soft64`, and
  the DLL manager knows the folder (`horizon_dlls_folders`); the file is all
  that is missing. A card on a build from before that leaves the file out, as
  a folder of a later Autorun, and its Windows DLLs screen says how many files
  need a newer Autorun instead of "Up to date".
- Not the Creative installer's router. That `OpenAL32.dll` loads `*oal.dll`
  drivers and would add a second layer over OpenAL Soft.
