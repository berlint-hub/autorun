# Autorun: how it works

Autorun (previously Wine-NX) is Wine for the Nintendo Switch. A homebrew NRO
runs Windows programs on Horizon through libnx: 32-bit x86 programs through
Wine's WoW64, x86-64 programs through Wine's ARM64EC loader, both with FEX as
the CPU backend (Box64 for a game set to it, and in the x86-only runtime), and
ARM64 programs natively. The Wine server, memory
management, exceptions and the display and input drivers are reimplemented for
Horizon and run inside the same process.

The project was renamed; files and code identifiers still say `wine-nx`
(`wine-nx-runtime.nro`, `WINE_NX_RUNTIME_BUILD`). The runtime's log is
`logs/autorun_runtime.log`.

For players, see the [README](../README.md).

## Status

Verified on hardware:

| Program | State |
|---|---|
| 7-Zip `7zr.exe` | Test, add, extract, rename and the benchmark all complete. |
| Wine Notepad (x86) | Menus, dialogs, fonts and the controller cursor work. |
| OpenTTD 15.3 (x86) | Runs at up to 60 fps with OpenGL, with sound effects. |
| Quake III Arena (Quake3e, x86) | The demo runs at about 37 fps at 1280x720 with OpenGL. |
| WarCraft III (x86) | In game at 24-34 fps with its OpenGL renderer, menus at about 50 fps; the intro movie plays through DirectShow. |
| Need for Speed Underground 2 | In game with sound and the controller (NFSU-XtendedInput). With wined3d, races run at roughly 20-45 fps at default detail with the CPU overclocked. With DXVK, races load and run. |
| Halo: Combat Evolved | Plays at about 30 fps under a 32-bit (no alias) forwarder. |
| Left 4 Dead 2 | Reaches the main menu. |
| Direct3D 9 test | Draws and reads every frame back: about 55 fps through wined3d, 58 fps through DXVK. |
| Vulkan test | Instance, device, memory mapped into a 32-bit program, a surface and a swapchain; 180 frames at about 61 fps. |
| Win64 validation | AMD64 CPU, threads, audio, Vulkan and DXVK Direct3D 11 tests pass. |

In progress: The Sims 2 Legacy Collection starts, talks to its launcher
emulation over LSX and loads towards its title screen, then closes. The
Ultimate Collection has not been tested.

The OpenTTD, Quake III and WarCraft III figures were measured with the Mesa 20.1
runtime; the full package now ships the Mesa 26 one.

## What is in place

- **x86 and x86-64 execution.** Two CPU translators, chosen per program by
  its **CPU translator** option (`cpu=box64` in its settings file picks
  Box64; without it, FEX). FEX is the default in the AMD64 runtime: its CPU
  modules, `libwow64fex.dll` for WoW64 and `libarm64ecfex.dll` for ARM64EC,
  come from the DLL repository, built from a FEX release with Autorun's
  Horizon patch (`horizon-wine/fex`, see Building); a program can run
  Carafe's FEX build instead, which the runtime puts in `system32` before it
  starts (`source/fex_build.c`). Box64 is the other, and the only one in the
  x86-only runtime: `dlls/winebox64` is the WoW64 CPU DLL, while
  `dlls/winebox64ec` connects AMD64 Wine code to ARM64EC. Both use Box64's
  ARM64 dynarec with separate writable and executable code mappings, as Horizon
  requires, including Box64's call/return optimization. System calls and unix
  calls from x86 code are dispatched without leaving the emulator loop; their
  result goes in Eax as wow64cpu puts it. A fault in x86 code (access
  violation, division by zero, INT3, invalid opcode) is raised into the
  program's own exception handlers with the faulting instruction's registers.
- **Wine on Horizon.** An in-process Wine server
  (`dlls/ntdll/unix/horizon*.c|h`) covers files (with Windows sharing modes),
  directories, sync objects, threads and user APCs, the registry
  (`registry/system.reg` and `registry/user.reg` on the card, over the classes
  the DLL repository ships in `horizon-dlls/classes.reg`; hives an earlier build left in
  `switch/wine` itself are moved there on the first start), message
  queues, timers, the clipboard, raw input, object directories and sections,
  including sections with no file whose views share their pages. `Sleep(0)`,
  `SwitchToThread` and Wine's own yields (after a wait that timed out, or a
  message poll that found nothing) yield as on Windows, but once a thread has
  been yielding for 2 ms with under 10 µs between yields, each further one in
  that run sleeps 100 µs (`dlls/ntdll/unix/horizon_yield_backoff.h`). A game's
  long wait loop then leaves its core idle instead of busy; Vampire: The
  Masquerade - Redemption called `Sleep(0)` up to a million times a second and
  kept core 0 at 100%. Waits shorter than 2 ms are never slowed: a first
  version slept after 64 quick yields, and Vampire's 3D scenes, which wait for
  wined3d's command stream about 120 times a frame, fell to 11-23 frames a
  second.
  `yield_sleeps` on the `[PROGRESS]` line counts the yields that slept, and
  `yield-backoff` (below) turns it off.
  A thread has one alert for all the waits it makes by address
  (`RtlWaitOnAddress`: critical sections, condition variables, SRW locks). A
  32-bit program's wait enters itself in ntdll's table and then goes through
  the CPU module, which may first have to wait for a lock of its own, and that
  wait took the alert when the program's waker came just then. The program's
  went on until its time was over: 5 s at every start of Prey, while it opened
  its sound device, and of DiRT Showdown (Wine's "wait timed out ... blocked by
  0000"), or without end. A waker takes the entry out of the table before it
  alerts the thread, so a wait whose entry is out when it begins ends at once
  (`dlls/ntdll/unix/sync.c`, `carafe_futex_woken`; `[CSWAIT] woken` in the log).
- **Sockets.** Overlapped Winsock on I/O completion ports: pending
  `WSARecv`/`WSASend`, `AcceptEx`, `ConnectEx`, cancellation, and the
  completion rules of wineserver's `async_set_result`. Horizon has only IPv4:
  an AF_INET6 socket is IPv4 underneath, reaching `::`, `::ffff:a.b.c.d` and
  `::1`.
- **Graphics.** Windows are drawn as layers of one OpenGL compositor, or
  straight to the framebuffer. The runtime links Mesa 26 from
  [mesa-switch](https://github.com/danfromtico/mesa-switch): OpenGL through
  nvc0 (or Zink on NVK, for a game set to it) and Vulkan through NVK, with
  Wine's winevulkan on top. Direct3D runs
  through wined3d on OpenGL, or through architecture-specific DXVK payloads on
  Vulkan for programs set to use it; frames of another size than the screen's
  (800x600 or 640x480 in full screen) are placed and scaled according to
  `wine_nx_picture_mode` / **Picture of another mode** (`whole`, `edges`,
  `stretched`, `own-size`), whichever way they are drawn, with pointer
  coordinates, `GetCursorPos`, and `NtUserClipCursor` mapped consistently
  between desktop and screen space (`horizon-wine/source/picture_place.h`). A
  game's **DXVK HUD** setting (**FPS counter** for the Wine renderer) also
  shows the frame rate over a game drawn through OpenGL, which DXVK's HUD
  never sees: `dlls/win32u/winnx_opengl.c` counts the screen's swaps and draws
  the label of `winnx_fps.h` in the top-left corner. The earlier runtime on
  Mesa 20.1's nouveau driver, patched for pinned 32-bit buffers
  (`horizon-wine/mesa`), can still be built.
- **FPSLocker and SaltyNX.** SaltyNX injects no homebrew title, so neither its
  NX-FPS plugin nor its own per-game code ever sees an Autorun game. The
  runtime does their part, as NetherSX2_nx does the plugin's
  (`horizon-wine/source/saltynx.c`, `fpslocker.h`). A thread asks SaltySD's
  port for its shared memory (command 7) and makes FPSLocker's block in it
  anew, with the settings FPSLocker saved in
  `SaltySD/plugins/FPSLocker/<title>.dat`, after clearing what an earlier
  program left: SaltyNX clears its memory for each game it starts but not for
  a homebrew title, so one forwarder's target would otherwise be the next
  one's. Then, ten times a second, it writes the frame rate of the last
  second, the time of a frame at that rate (Status Monitor and Horizon OC
  Monitor make the rate they show from it), the API (EGL or Vulkan) and the
  frame count, and reads FPSLocker's
  target for the console's mode (asked of am each time: libnx's copy is only
  updated by `appletMainLoop`) and the panel's rate. It never writes
  FPSLocker's target or display sync bits. With FPSLocker's display sync on
  for the mode (SaltyNX's `SaltySD/flags/displaysync.flag` and
  `displaysyncdocked.flag`, read once a second), it asks SaltyNX for the
  target's refresh rate (command 11) from the game's start and whenever that
  changes, as SaltyNX does for a game it injected; FPSLocker itself asks only
  when its target is changed. The present paths keep the target: with the
  panel at the target or a multiple of it (up to 4x, as 30 on 60 Hz), OpenGL
  sets that swap interval and a FIFO Vulkan swapchain at 1x waits for nothing
  more; otherwise each frame waits for its time (`winnx_opengl.c`
  `nx_fps_lock_frame`, `vulkan.c` `nx_pace_present`). When the program ends,
  a panel display sync moved off 60 Hz is set back to 60. SaltyNX's 60 Hz
  while the game is out of focus is not done: the HOME menu suspends the
  game. It needs Autorun started as an application (a forwarder), since
  FPSLocker follows only those; `[FPSLOCKER]` lines in the log say what it
  found. `fpslocker` (below) turns it off.
- **Automatic refresh rate.** A game's `auto-refresh=1` (off by default) has
  the same bridge choose the panel's rate in handheld mode while FPSLocker has
  no target and frame generation is off, and ask SaltyNX for it as
  display sync does (`source/refresh_auto.h`, `saltynx.c`): steps of 5 Hz from
  45 Hz on an OLED (`setsysGetProductModel`, Aula) or 40 Hz on the others to
  60. A game under the rate for a second gets the highest step at or under its
  frame rate; under the lowest step, one twice or three times it (30 frames a
  second: 60 Hz), else the lowest. A game at the rate goes up when its own time
  for a frame, outside the waits for the screen, fits the higher rate's frame
  with 8% to spare for two seconds: OpenGL's and wined3d's from win32u's swap
  (`wine_nx_gl_frame_work_us`), else low latency's at Direct3D's present
  (`wine_nx_low_latency_work_us`); without either, one step is tried after
  five seconds. A step up undone within 20 seconds makes steps go one at a
  time, and that rate is not tried for five minutes when it was measured
  (unless the game's own time becomes a tenth shorter: a GPU slower than the
  game's thread gives no room its own time sees) or for 30 seconds, doubling to
  five minutes, when it was not. A step down holds for ten seconds, and a load
  under 15 frames a second decides nothing. The OLED is a little darker at a
  lower rate, so all of it is for changing seldom: `tests/refresh_auto.c` runs
  ten minutes of games at steady, dipping, GPU-bound and wavering rates and
  counts the changes, the time frames stayed twice on the screen and the time
  the panel was lower than the game could be shown at. Stopping it (docked,
  FPSLocker's target, frame generation, the setting) puts the panel back at
  60 Hz unless display sync sets it; `[FPSLOCKER] automatic refresh rate` lines
  say each change and why.
- **Audio.** `winenxaudio.drv` plays through audout, for mmdevapi and DirectSound.
  A game's **OpenAL** option (`openal=soft-hrtf` or `openal=soft` in its
  settings file; Automatic, the game's own `OpenAL32.dll` or Wine's, without
  it) puts OpenAL Soft's directory on the DLL search path, after the program's
  own directory and ahead of `system32`: in `DllPath`, where static imports
  are found, and in `PATH` and `WINE_NX_GRAPHICS_PATH`, which ntdll's
  `get_dll_load_path` takes for `LoadLibrary`, the way most games load
  OpenAL. It writes `alsoft.ini` beside the DLL with HRTF on or off and names
  it in the program's `ALSOFT_CONF`, since OpenAL Soft reads only
  `%APPDATA%`'s, the `.exe`'s and that one (`source/runtime.c`,
  `openal_search_path`). Both of
  OpenAL Soft's builds are called `OpenAL32.dll`, so the directory goes by
  the program's machine: `C:\openal-soft` for i386, `C:\openal-soft64` for
  AMD64. The DLL repository carries both; the DLL manager knows
  `drive_c/openal-soft64` from `autorun-403`, and a card on an earlier build
  leaves the 64-bit one out. Without it a 64-bit program keeps its own
  OpenAL, and `[AUDIO] OpenAL Soft for ... is not installed` says so. How the
  two are built is in [openal-soft-64-bit.md](../docs/openal-soft-64-bit.md).
  A 32-bit game's **DirectSound** option (`directsound=dsoal-hrtf` or
  `directsound=dsoal`) puts DSOAL's `dsound.dll` (`C:\dsoal`) on the same path
  (`dsoal_search_path`). Wine's DirectSound offers no hardware 3D buffers and
  no EAX; DSOAL offers both and draws them through `C:\openal-soft`, which it
  opens by path, so a game's own old `OpenAL32.dll` is not in the way. Its
  version data names Microsoft as the company, as Wine's does, and Wine then
  loads its own builtin instead; a `WINEDLLOVERRIDES` entry for that one path
  prevents it (up to `autorun-563` it did not, and the option had no effect).
  With `verbose.txt` off, a `wine_dsound_mixer` thread in the log's `[THREADS]`
  lines means that the game's DirectSound is Wine's. Both
  options share that build's `alsoft.ini`: HRTF is on if either asks for it.
- **Input.** Single-finger and two-finger 40px scroll touchscreen input, docked
  USB mouse (`hidGetMouseStates` with left/right/middle buttons and wheel delta
  deduplication), raw mouse/wheel LL hooks in `horizon.c`/`server/queue.c`,
  DirectInput keyboard hardware-state sync (`dinput/keyboard.c`), the
  controller as a mouse or as a keyboard with per-game mappings, and XInput,
  which sees player 1 as an Xbox 360 controller (with **Controller face
  buttons** / `button-layout` switching positional Xbox and label-matched
  Nintendo face layouts).
- **Controls and Tasks panels.** `- + A` (`controls_panel`) and `- + Y`
  (`tasks_panel`, backed by `wine_nx_tasks_snapshot` in
  `source/thread_profile.c` and refreshed every second) share `source/osk.c`'s
  overlay surface to display active bindings or live thread/core/memory/SD/FPS
  telemetry while suppressing controller input to the game.
- **Hotbar.** `input_hotbar_step` in `source/input_profile.c`, before the
  shortcuts in `wine_nx_pointer_poll`: 32 slots, `hotbar.1` to `hotbar.32` in
  the controls' files as `0xa2+0x31:Name` (`none` empties one the global
  controls have), eight for each of ZL, ZR, ZL then ZR and ZR then ZL
  (`hotbar=1`; 2 is L and R), in the order D-pad left, up, right, down, Y, X,
  A, B. What it takes is kept from the pad XInput reports through the
  shortcuts' `wine_nx_input_shortcut_hidden`. `hotbar-show` is 0 while held,
  1 always, 2 never, `hotbar-opacity` 25 to 100. Its picture is `osk.c`'s too
  (`wine_nx_hotbar_*`), but not an overlay that takes the game's input: win32u's
  presenters blend it beside the cursor, over made frames as well, and the
  compositor has it as a blended layer.
- **On-screen keyboard.** `source/osk.c` is a 6-row (including F1–F12) keyboard
  drawn over the program that sends virtual keys as held/released physical
  keyboard events with scan codes through the display driver (Minus + B, or
  `NtUserShowSoftwareKeyboard` / a text field taking focus), with multi-touch
  finger tracking, key repeat, Caps lock, and sticky Shift. Horizon's keyboard
  applet only returns a finished string, so fields a game draws itself could not
  be edited. Its picture is copied into the Vulkan swapchain image before
  present (`dlls/win32u/vulkan.c`), blitted into the back buffer before
  `eglSwapBuffers` (`winnx_opengl.c`), or drawn as the compositor's top layer;
  the controller is its while it is up.
- **Memory.** Fixed-base 32-bit games such as NFSU2 need their image's address
  below 4 GiB. In Autorun's 39-bit application that takes the Atmosphere
  low-address patch. Without it, use the game's 32-bit forwarder: in the
  library, the game's Create game forwarder, Address space "32-bit, no alias".
  That forwarder carries its own loader (`hbl/`), which Horizon starts in a
  32-bit address space without the alias region. The heap there is 2 GiB rather
  than 1, and the loader keeps its heap to that region. It starts the NRO with
  `--library-game=ID` (`source/forwarder.c`, `runtime_command_line_game`). Its
  title id hashes the address space in, so it sits beside the game's 39-bit
  forwarder, and the low-window patch never applies to it. The launcher started
  there runs 32-bit games only. In that address space the kernel's heap region
  always covers 0x7ffe0000, and nothing lies above 4 GiB. KUSER_SHARED_DATA
  moves to a free page below 2 GiB, which ntdll exports to the PE side
  (`wine_nx_user_shared_data`). The heap page at 0x7ffe0000 is taken out of the
  runtime's heap and made inaccessible, so a program's own reads of it fault and
  are served from the real page. Thread data takes the top of the space
  (`dlls/ntdll/unix/virtual.c`), and the loader puts the NRO as high as it
  fits. AMD64 programs use the main 39-bit application
  forwarder. The same NRO selects the execution path from the program's PE
  header.
  Wine reserves the program's low address space early, keeps its allocations
  clear of the memory Horizon hands to libnx, and leaves 32-bit programs'
  Vulkan memory in the driver's own mappings.
  Horizon maps no files: a view of one is a copy of its bytes. What a program
  writes to a view goes to the file when the view goes, at FlushViewOfFile, when
  the program ends and when it is closed from the HOME menu
  (`horizon_write_back_views`), page by page where a page's sum says it changed
  and no further than the file reaches (`dlls/ntdll/unix/horizon_file_view.h`).
  Two views of a file do not see each other's changes. A section larger than its
  file makes the file grow with zeros. Mapping a file leaves the program's
  position in it alone, since `pread` reads the card through a copy of libnx's
  per-open data (`wine_nx_sd_read_open_file`).
- **The card.** Small reads come from chunks kept in memory, and writes are held
  back and sent together by a thread of the runtime
  (`horizon-wine/source/sd_cache.c`). So are the close of a file with such
  writes, and the truncation of a file opened to be written anew together with
  the length the program gives it. A write that is held is told as written, so
  nothing is held any more once the card has less than 48 MB left: a write that
  does not fit then fails as it does on Windows (disk full). Bytes the card
  refuses later all the same are told by the program's next write, flush or
  close of the file, and in the log.
  A file a program reads in order is read ahead of it by another thread
  (`source/sd_read_ahead.h`), one request of at most 512 KB at a time and as far
  as what the program read in order so far, up to 4 MB: a level is unpacked
  while the card brings the rest of it. Of a file in a zip archive (pk4, pk3,
  iwd) the header says how much comes. The thread reads through a copy of the
  handle, which is not closed under it, and what it brought of a file that was
  changed meanwhile is thrown away.
  Questions about files cost the card as few requests as they can
  (`source/sd_stat_cache.h`): a file is opened once to answer for it, and that
  handle serves the open that mostly follows, which is five requests instead of
  nine for a small file; a folder three names were not found in is listed, 32
  names a request, and says of the next ones that they are not there. The card
  refuses to write, rename or delete a file anybody has open, so a change waits
  for a question under way, and is asked again when one came between.
  The in-process server asks the card nothing while it holds the lock of its
  objects (`horizon_server_objects_mutex`), which every wait, event and window
  call takes: files have a lock of their own (`horizon_server_use_file`), and
  `check_server_card_lock.py` looks for calls made otherwise.
  The card refuses to open, rename or delete a file that is open, also when
  Windows would not: while another thread closes it, asks for its size by name
  or has it open for its attributes alone. What is refused so is asked for again
  until nobody has the file, for up to 18 ms when nothing tells the end of that
  (`horizon_server_ask_again`). A file that takes the place of another is
  missing for a moment, as the card has no such step; who finds none by the name
  then looks once more (`horizon_server_replaced_since`).
- **Launcher.** An SDL2 launcher with a Home and a Library view, per-game
  options, a controls editor, SteamGridDB artwork, and forwarder installation
  (`horizon-wine/source/launcher*.c`, `forwarder.c`). Add Game begins with an
  SD Card / USB picker; mounted USB volumes can then be browsed directly.
- **Diagnostics.** A thread and core report, a sampling profiler, fatal fault
  reports that name the x86 instruction behind translated code, and a map of
  the address space when a program runs out of it.

## Files on the card

Everything lives in `sdmc:/switch/wine`: the runtime `wine-nx-runtime.nro`,
Wine's files, and `drive_c` with the programs. C: is `drive_c`, Z: is the
card's root, and mounted USB volumes are D: through H:.

The Windows modules -- `drive_c/windows/system32` and `syswow64`, the
bundled DXVK and VKD3D-Proton in `drive_c/dxvk`, `dxvk64` and `vkd3d64`,
OpenAL Soft in `drive_c/openal-soft` and `openal-soft64`, and the PhysX
system software in
`drive_c/physx` -- come from the DLL repository, not from a release. The launcher reads the
repository's manifest when it starts, and Settings > System > Windows DLLs
downloads what is new or changed (`source/launcher_dlls.c`, over
`source/horizon_dlls.c`): each file into a `.part` beside where it goes, checked
against the manifest's size and SHA-256, then put in place. Starting a game on
a card without them offers them first. **Source** in that screen chooses which
repository the card follows: Autorun's, or the fork of it named in
`source/horizon_dlls.h` (`HORIZON_DLLS_FORK_OWNER`), for DLLs built from a
fork's own source. The choice is one word in `horizon-dlls/source.txt`, `fork`
or `autorun`; a card without it follows the fork when the build is the fork's
(`HORIZON_DLLS_DEFAULT_FORK`, on in this repository), as its runtime runs the
fork's modules and Autorun's may need another runtime; changing
it only reads the other manifest, and Update then replaces the files whose size
or SHA-256 differ, either way round. A manifest may name files in either
repository. A card that takes the whole set at once takes the fork's release,
or Autorun's when the fork has none: its files are held to the fork's manifest
as they are unpacked, and those that differ come one at a time. The card keeps the manifest it
installed from in `horizon-dlls/manifest.json`, and `horizon-dlls/classes.reg`,
the COM classes its DLLs serve, which the registry loads before `system.reg`. A
file the runtime cannot run (a feature it does not report,
`tools/runtime_features.py`) is left as it is, and one the repository dropped
is removed unless it was changed since. A copy of the repository's `switch`
folder made by hand is an installation like any other. Verify reads every file
on the card and downloads again any that differs.

Runtime settings are one JSON object in `config/settings.json`. The launcher
writes most of them; the rest are for testing. Earlier builds kept each as a
file of its own in the `wine` folder, and those are moved into the JSON file
the first time a newer build starts.

| Key | Default | Meaning (the file it replaced) |
|---|---|---|
| `verbose-log` | false | Wine's traces in the log (`verbose.txt`) |
| `profiler` | false | Thread, server and sampling reports (`profile.txt`) |
| `windows-through-opengl` | true | Windows drawn by the compositor, not the framebuffer (`framebuffer.txt`, inverted) |
| `mode-emulation` | true | win32u emulates a display mode a program asks for: its OpenGL draws into a framebuffer object that an internal context blits to the window. `false` is upstream Autorun's way, the program's OpenGL drawing to the window's surface itself; `mode-emulation=0` in a program's settings file does it for one program |
| `yield-backoff` | true | Once a thread has been yielding (`Sleep(0)`, `SwitchToThread`) for 2 ms without a break, each further yield sleeps 100 µs instead of keeping its core busy; shorter waits are never slowed. `false` makes every one a plain yield; `yield-backoff=0` in a program's settings file does it for one program |
| `fpslocker` | true | A game's frame rate goes to FPSLocker's overlay through SaltyNX's shared memory, FPSLocker's target limits the game's frames, and with its display sync on the panel's refresh rate follows the target. `false` leaves SaltyNX alone; `fpslocker=0` in a program's settings file does it for one program |
| `picture-mode` | `"whole"` | Display scaling for non-native resolutions (`"whole"`, `"edges"`, `"stretched"`, `"own-size"`), of OpenGL, Vulkan and Direct3D programs |
| `reopen-the-launcher-on-exit` | false | Start the launcher again when a program ends (`reload-launcher.txt`) |
| `core-balancing` | true | Move busy threads between cores (`no-balance.txt`, inverted) |
| `display-devices` | true | Report display devices (`no-display-devices.txt`, inverted) |
| `gl-pinned-buffers-cached` | true | Mesa 20.1 runtime: cached pinned buffers (`gl-uncached.txt`, inverted) |
| `gl-clean-before-submit` | true | Mesa 20.1 runtime (`gl-noclean.txt`, inverted) |
| `run-the-chosen-program` | false | Start `target.txt` directly, without the launcher (`run-entry.txt`) |
| `hand-the-process-back-anyway` | false | Return through the Homebrew loader on exit (`loader-anyway.txt`) |
| `vulkan-probe` | false | Vulkan self-test at startup (`vulkan-probe.txt`) |
| `sd-readahead` | true | Files on the card are read ahead of the program, folders it asks for missing files in are listed once, and a file is opened once to answer a question about it. `false` asks the card as the program asks |
| `gpu-cache-el0` | true | The CPU's cached copy of what the GPU wrote is dropped by the process itself (`source/gpu_cache.c`). `false` leaves that to the kernel, as Mesa has it |
| `framegen-gpu-priority` | true | The GPU takes frame generation's pictures before the program's next frame (`source/gpu_priority.c`). `false` has both take turns, as Mesa does |

The controls every program uses are in `config/keys.txt`. A program's own
files sit next to its executable, named after it:

| File | Content |
|---|---|
| `NAME.wine-nx.txt` | Title, hidden from the library, verbose traces, profiler, `windows` (compositor or framebuffer), `d3d=dxvk`, `cpu=box64`, `openal`, `directsound`, address space, own controls, and the game's other options |
| `NAME.args.txt` | Its command-line arguments |
| `NAME.keys.txt` | Its own controls, over `config/keys.txt` |
| `NAME.box64.txt` | Box64 code generation options, one `BOX64_DYNAREC_*=value` per line |

`d3d=dxvk` selects `C:\dxvk` for x86 programs and `C:\dxvk64` for AMD64
programs. Application-local graphics DLLs have priority. Existing
`d3d9=dxvk` settings remain readable. The launcher's look is kept in
`launcher.txt` and its library in `launcher-library-v2.ini`.

What the in-game settings menu changes is written to these files by the runtime's own
thread a moment later (`horizon-wine/source/carafe_store.h`), at the latest when the
program ends or HOME closes it: the menu is worked by the thread that shows the game's
picture, which stood still for some 50 ms at every change while the card wrote.

## Logs

Everything the runtime writes is in `switch/wine/logs`. Each run writes
`autorun_runtime.log`, and a copy named after the program: `NAME.log`, with
`_verbose` and `_profiler` added to the name when those were on, so a
diagnostic run keeps its own file. The program's standard handles are
`stdin.txt`, `stdout.txt` and `stderr.txt` there, and verbose runs add
`horizon-trace.log`. A log's first lines include `[BUILD]`, the runtime
version, and `[DRIVER]`, the Mesa it is linked with as that archive names itself
(`cmake/mesa-driver.cmake`): `Autorun's own: OK`, or `WRONG DRIVER` when it is not
the commit `build-mesa-switch.sh` pins. Both are worth
checking before reading anything else. `[PROGRESS]` lines report every 10
seconds: frames, OpenGL and system call rates, memory and translation counters.
`heap_overflow`, when it is there, counts the small allocations that came out of
the holes of the runtime's heap for large blocks, because the one for small
blocks had no room left to grow: memory is short, and before this they failed.
Its reading figures tell a slow load apart from a busy one: `reads`/`read_mb`
are what the program asked for, `sd_reads`/`sd_mb` what the card was asked for
after the read cache, and `cache_mb` what that cache holds. `sd_reads` and
`sd_ms` are what the program waited for; the thread that reads ahead of it has
a line of its own, `[SDAHEAD]` (what it brought, how much of that the program
came to, and how long it waited for a request under way), and `sd_mb` counts
both. `[SDNAMES]` says how many files were opened to answer for them, how many
of those were read next, and how many names a folder's list answered. When a
program lists a folder itself, its folders and the files past the first 128 are
told from that listing, sizes included, without opening each: a name takes the
card the longer the more names are in its folder, 11 ms each in Morrowind's
`Textures` of 4,856 files, and OpenMW lists all of them at every start. Such a
file's times say January 2, 1980, unless they are known already; files of a
listing by mask (`*.sav`), in a user's folder or in one named after saves always
have their own, for a program that looks for the newest. The cache
(`source/sd_read_cache.h`) keeps up to eight pieces of each open file, and takes
between 32 and 192 MB depending on the heap a game leaves free; a write to a
file throws away what is held for it. A miss reads a whole 128 KB chunk; the
cache can also read ahead from 16 KB (`fill_min`), which on The Sims 2 halved
the bytes from the card but not the time. FEX's code cache
(`RWCacheDB_*.foz`, with `FEX_DISKCACHE`) is read a few kilobytes at a time
all over while FEX adds what it translates at its end: it keeps every chunk
it reads (`keep_whole`, up to 256 MB of it, as long as the pool has room) and
a write goes into the chunks it lands in instead of throwing them all away.
Before, each block found in the cache cost a 128 KB read from the card, 0.4 to
7 ms, more than translating it again. The blocks FEX adds at the end grow the
last chunk, and new ones after it, from the end the file had when it was
opened, so a read finds them in RAM while FEX's writes are still held and
sends nothing to the card first: sending them cost a card write of about 12 ms
for each block found, 528 in the first 19 seconds of Doom 3. A chunk read from
the card for it before the held bytes sends nothing out either, as the card
has all of it; that was still 100 card writes in Doom 3's first 15 seconds.
`code_mb` is the translated code the run
holds now over the code memory Horizon gave it, and `code_all_mb` every byte
ever translated: Horizon grants ten code memory objects in all, so translated
code that is never reused is what ends a long run in the interpreter
(`source/box64_code_arena.h`). On a 36- or 39-bit address space the code goes
above 4 GB, out of the program's way; on a 32-bit one it shares the runtime's
window and runs out near 150 MB. There `BOX64_DYNAREC_PURGE=1` in a game's
`NAME.box64.txt` lets blocks it has not entered for `BOX64_DYNAREC_PURGE_AGE`
translations give their room back, at a small cost on every block entry;
`purged=` counts the passes, blocks, megabytes and milliseconds. Freed code
waits two seconds before it is reused.
With the profiler on, `[THREADS]`, `[SERVER]` and `[PROF]` show where each busy
thread spends its time. Sites in the runtime's own code (the `native`, `svc`
and `callers` lines) are named by function from the NRO's `.nro.sym` beside it, a
long C++ name cut to 36 characters with its offset kept, and stay bare offsets
(`+0x3e38a0`) without it. The sampler pauses the busiest threads every 2 ms to
see where they are, and Horizon puts a paused thread behind the others of its
core. So that a sampled thread keeps its part of a core it shares, the sampler
gives out turns by priority (58 instead of 59, `source/sampled_turns.h`), and a
thread's `[PROF]` line ends with how often it was `ready without a core`: it
could have run and had to wait for another thread.
For a thread in a system call `waits from` names the two calls above the wait,
and `waits for` which of the program's own calls it is in, glReadPixels, say.
DLLs that fail to load are logged (`[NXLDR]`, and
Wine's `err:` lines) even without verbose traces, and so are files a program
could not open (`[FS]`, with how it asked), the first overlapped socket
operations (`[ASYNC]`), user APCs (`[APC]`) and x86 faults (`[BOX64]`).
`[SYNC] server threads:` says whether each of the program's threads has a
server thread of its own or they share a few (the program's `server-pool=1`
setting, Carafe's server thread pool, which needs `sync=horizon`), and
`[BUDGET]`, at the first server request after each 30 s, counts the threads
in use against the limit, with the pool as `pool=threads/idle/waiting`; it
does not need the profiler.
An OpenGL game's picture can be post-processed at its swap, before the
overlays are drawn over it (`horizon-wine/source/gl_postfx.h`, called from
`dlls/win32u/winnx_opengl.c`): the game's Anti-aliasing setting runs FXAA
(FXAA 3.11's quality algorithm, preset 12 unless its FXAA quality row asks
for another of Intel's presets 10, 12, 13, 15) or CMAA2 (with its edge
threshold from Intel's four quality presets: High 0.07 as before, Ultra 0.05,
Medium 0.10, Low 0.15; its colour edge path instead of luma; and its extra
sharpening, Intel's `CMAA2_EXTRA_SHARPNESS`), and its Upscaling
setting on FSR 1.0 runs FSR's RCAS at the FSR Sharpness, counted as the
Vulkan presentation counts it. With FSR 1.0, FSR's EASU also enlarges the
picture of a game in another display mode than the screen's, before RCAS:

- With display mode emulation on, the game draws into a framebuffer object of
  win32u's, which win32u's own context otherwise draws bilinearly over the
  part of the screen **Picture of another mode** gives it
  (`blit_framebuffer_surface`). EASU takes the picture straight from that
  framebuffer when the surface is swapped (`wine_nx_gl_easu_takes`), over the
  same part and with black beside it, so that the mode may also be higher than
  the screen: 1024x768 stretched over 1280x720 is enlarged one way and a
  little smaller the other. Down to four fifths of its size there EASU still
  keeps more of a picture than the bilinear draw does; what is shown smaller
  than that, and what is not enlarged at all, stays the bilinear draw's
  (`picture_is_for_easu`).
- With it off, the game keeps a surface of the screen's size instead of one of
  its mode's (`nx_screen_fit`): it draws into the surface's bottom-left corner
  at its own size, and EASU enlarges that over the whole surface, where the
  console's scaler would have stretched it bilinearly. A mode wider or higher
  than the screen is the console's scaler's.

The mapping of a finger's points is the same with FSR and without. Where EASU
cannot be had, `[NXGL] FSR upscaling off` says why, once, and the picture is
enlarged as before.

The game's picture is copied into a texture of its size, and each pass draws
a triangle over its target in the context that swaps: FXAA at the picture's
size, EASU and RCAS over the picture's place; everything the passes bind,
enable or mask is put back, and no GL error is raised or taken. CMAA2 is a
GLSL port of Intel's Conservative Morphological Anti-Aliasing 2.3: four
compute passes change the picture's copy in place, finding
luma edges with local contrast adaptation, blending the simple shapes and
the Z-shaped steps along their lines in linear colour (the copy is read
through an sRGB view of it), and writing back only the pixels it blended,
so text and texture detail stay sharp; the copy then goes back into the
back buffer, or to EASU and RCAS. It needs OpenGL 4.3 (compute shaders,
image load and store, storage buffers, texture views), which nvc0 and Zink
have; a context without it gets FXAA instead, and `[NXGL] CMAA2 off for this
context, FXAA instead` says why. The storage buffers, image units and
indirect buffer it binds are put back as the game had them. This runs on
Mesa's GL thread, in the swap's hook. `[NXGL] post-processing
over the frame at its swap` says which passes run, from what size to what.
`tests/gl_postfx.c` runs the passes over Mesa's llvmpipe on the host.

The Scanlines setting (`scanlines`: `light`, `medium` or `strong`, and
`scanline-spacing=coarse`; both also in Carafe's menu while the game runs)
multiplies every second or third line of the screen, or as many more as the
screen has more lines than 720, by 0.78, 0.58 or 0.38, and the others by a
little more than one (`horizon-wine/source/scanlines.h`). It is a triangle
blended over the finished picture, for OpenGL in the swap's hook
(`winnx_opengl.c`) and for Vulkan and Direct3D in the screen's own image
(`vulkan.c`, `nx_scan_present`). With frame generation there is no such pass:
whichever of its shaders writes the screen's image multiplies the lines in it
(`tools/scanlines.glsl`), so the picture is not read and written once more, and
the game's work cannot come between the two.

The Film grain setting (`film-grain`: `light`, `medium` or `strong`, also in
Carafe's menu while the game runs) adds noise to the finished picture, another
one each time a new picture is shown and the same for red, green and blue: at most 0.02,
0.05 or 0.10 at half brightness, less towards black and white, which stay as
they are, and never under 1.5/255 between them, which breaks up the steps of a
slow change of colour. How much a pixel gets depends on it, so no blending can do
it: the shaders that write the screen's image for frame generation, motion blur
or a scaler with either have it beside the scanlines (`tools/scanlines.glsl`),
and without those the picture is copied and drawn again with both, by
`nx_scan_present` (`tools/film_grain.frag`) and `gl_postfx_grain`.

The Vignette setting (`vignette`: `light`, `medium` or `strong`) is a soft shadow
that goes 22, 32 or 44 % of the screen's height into the picture. It multiplies
by 1 - t⁴: t is 1 at the arc of a rounded corner, so that the corner's black goes
over into the picture, 0.71 to 0.8 at the middle of a side, and 0 from where the
shadow ends on inwards. Rounded corners (`rounded-corners`:
`small`, `medium` or `large`) makes black what lies outside of an arc of 3, 5.5
or 9 % of the screen's height, smoothed over a pixel. Both are followed at once
from Carafe's menu. They depend on the place alone, so they go where the
scanlines do, over them: in the same blended triangle (`tools/scanlines.frag`,
`scanlines_gl_fragment`), in film grain's pass, or in the shader that writes the
screen's image, without a pass or a copy of their own. The magnifier, the menu,
the cursor and the frame rate are drawn after them and are not darkened.

The Ambient occlusion setting (`ambient-occlusion=low`, `medium`, `high` or `ultra`, also in
Carafe's menu) darkens places that little light from around can reach, out of
nothing but the game's depth buffer. It is GTAO (Jimenez and others, "Practical
Realtime Strategies for Accurate Indirect Occlusion", 2016), at half the
picture's size in each direction (Low, Medium), three quarters (High) or all of it
(Ultra): along one line through a pixel (Low) or two (the others) the highest angle at which something stands is looked for on both
sides, a mean over four by four pixels that lie on the same surface takes the
pattern out, and the picture is multiplied by it at its full size
(`horizon-wine/source/gl_ao.h`). At three quarters a pixel lies between two of the
picture's: its depth is what the surface of the nearest goes on to be there, so that
flat things stay flat. Only what rises above the surface itself counts,
so a road or a floor seen at a slant keeps its light. It fades out with distance,
as fog would show it there, is less on what is bright, and leaves out what is
nearer than two or three near planes, the player's own hands.

An OpenGL game's goes over the world before its status bar and menus are drawn
(`horizon-wine/source/gl_scene.h`). opengl32 follows the projection matrix: where a
perspective gives way to none, or to a much smaller view, the world is finished,
and the same matrix says how wide the view is and what the depth's values mean.
Which part of the depth buffer the world has (`glDepthRange`) is kept as it was
while that was drawn: Warcraft III gives each layer of its picture a part of its
own and sets the next one's before the matrix.
Only a game with the setting on gets the function table that does so
(`shaded_funcs` in `dlls/opengl32/unix_wgl.c`). One that draws its world to the end
gets it as the frame is shown, and so does one that has its matrices in shaders of
its own, through a guessed lens and with what it drew over the world.
A game of the first kind may draw its world into a framebuffer of its own and copy
that into the window (RealRTCW with `r_fbo`, which is its default): one as wide as the
window is the world's, what goes over the world goes there, at the same moment or, if
nothing flat follows, as the game goes on to the window. One of another size is a
shadow's or a mirror's and is left alone. Frame generation takes the depth from there
too with nvc0 (`struct gl_depth_own` in `gl_depth.h`).
Between a game's calls everything touched is put back; `[NXGL] ambient occlusion`
says where it goes, through what lens, and what it costs the GPU.

Vulkan and Direct3D do not say where the 2D begins, so theirs goes over the
finished picture as it is presented (`dlls/win32u/winnx_ao.h`), with the depth
buffer frame generation would take (below; its keys said by hand hold for both),
which is chosen once a frame for the two. The shaders are the same,
in `postfx_spv.h`. The device and the swapchain get what it needs only if it was on
as they were made, so switching it on in a game that began without waits for its
next start. `[NXVK] ambient occlusion` names the depth buffer each time it is
another, and the cost. `ambient-occlusion-view=shade` shows the shadows alone and
`distance` how far away things are (near is black, far is white); the picture as it
is means there is no depth buffer to go by.
`tests/gl_ao.c` draws a room and holds where there are shadows and where none may
be, and that every state of the program's is as it was; `tests/vulkan_framegen.c`
(`occlusion`) holds Vulkan's to OpenGL's picture.

The Bloom setting (`bloom=light`, `medium` or `strong`, also in Carafe's menu)
adds a glow to the picture (`horizon-wine/source/gl_bloom.h`). What is brighter
than 0.45 of 1 is taken out of the picture at a quarter of its size, made smaller
three times and larger again, blurred each time ("dual filtering", Marius Bjorge,
Siggraph 2015), and added at full size as light is to a screen, `a + b - a * b`,
which never passes white. Each pixel of the quarter goes by the brightest of the
eight by eight it is made from, so that a small lamp does not flicker as it moves.
Where nothing shines the picture is not written at all, and the smallest picture
says how bright all of it is: that makes the glow weaker by up to several times in
daylight.

An OpenGL game's goes where its ambient occlusion does and after it, before its
2D (`[NXGL] bloom` says where and what it costs); one that began without either, whose
matrices are not followed, has it at the end of its frame when it is turned on.
Vulkan's and Direct3D's goes over the finished picture (`dlls/win32u/winnx_bloom.h`,
`[NXVK] bloom`); every swapchain has what it needs, which the magnifier asks for
anyway, and its textures are made when it is first on. `tests/gl_bloom.c` holds that
black and what is not bright stay as they are, the glow's colour and shape, and
what a day gains; `tests/vulkan_framegen.c` (`bloom`) holds Vulkan's to OpenGL's.

The Distance fog setting (`distance-fog=light`, `medium` or `strong`, also in Carafe's
menu) lays air before what is far away (`horizon-wine/source/gl_fog.h`): so much of it
for each pixel as the way to it through the air makes, `1 - exp(-way / range)`, up to a
most. The way and not the depth, which would change as a view turns. Its colour is a mean
of what is far away, kept in a picture of one pixel that follows the frames slowly. The
sky has none: it is where no depth was drawn, or on a plane that passes the eye 575 near
planes off, as the box id Tech 2 draws round it.

It is for OpenGL games alone whose projection matrix is followed (above), after ambient
occlusion, whose copy of the depth it takes, and before bloom and the game's 2D.
`[NXGL] distance fog` says where it goes and what it costs. `tests/gl_fog.c` holds that
what is near, the sky and black stay as they are and that there is more of it further off.

The Bump mapping setting (`bump-mapping=light`, `medium` or `strong`, also in Carafe's
menu) takes how bright the picture is for how high the surface is, and lights that from the
upper left (`LOOK_BUMPS` in `horizon-wine/source/look.h`): the difference of what lies one
and three pixels towards the light and away from it, as a part of how bright it is there, so
that the dark has as much relief as the sun. It grows with the slope up to 0.35 and less and
less is left of it after that, at most 46 percent more or less light: letters and the edges of
things are not embossed. By the depth buffer there is none at an edge, where nearness does not
go on evenly as on a wall or floor, and ever less from 90 near planes on.

An OpenGL game's goes where its ambient occlusion does and after it, before its distance fog,
its bloom and its 2D (`horizon-wine/source/gl_bump.h`; `[NXGL] bump mapping` says where, whether
by depth, and what it costs), at the end of the frame without the depth when it is turned on in
a game that began with none of them. Vulkan's and Direct3D's is in the pass of clarity
(`dlls/win32u/winnx_look.h`), and a device's depth buffers are followed if the game was started
with it. `tests/gl_bump.c` holds which side is lit, that even places stay as they are and what
depth leaves out; `tests/vulkan_framegen.c` (`bump`) holds Vulkan's to OpenGL's.

The Clarity and Trails settings (`clarity=` and `trails=light`, `medium` or `strong`, also
in Carafe's menu) share one pass over the game's picture and one copy of it
(`horizon-wine/source/gl_look.h`; `dlls/win32u/winnx_look.h` for Vulkan and Direct3D).
Clarity is contrast in the small: how bright the surroundings of a pixel are is known from
a picture of brightness alone, a quarter of its size and smaller, and the pixel is taken
further from that, less so the further it is from it already, which would draw rims.
Trails keep a part of the picture shown before in the one shown now, as games of the
PlayStation 2 drew a frame over the last one half through. How much is by the time between
two frames (`look_trail_keeps`), so that a trail is as long at 30 frames a second as at 60;
each step takes at least one of 255 away, so that nothing stays for good, and after a pause
of a quarter of a second there is none. `tests/gl_look.c` holds both,
`tests/vulkan_framegen.c` (`look`, `trails`) Vulkan's to OpenGL's.

FSR's sharpness is followed while the game runs: a uniform for OpenGL, for Vulkan the
presentation's command buffers are recorded anew, and frame generation reads the value for
each picture (`scale_live`; `sharpness` in the same test). With Sharpen what is near
(`sharpness-by-depth=1`) it is as strong as set up to 128 near planes from the eye and nothing from
4096 on. OpenGL's RCAS reads a copy of the window's depth for that. Vulkan's and Direct3D's
is done over the game's own picture, in the pass above, from the first frame on in which a depth buffer was
found, and the scaler's is off from then on. A depth buffer that says all is far away was cleared
before the frame was shown: everything is sharpened alike then.

What is done to a picture comes in this order: the game's own frame, its ambient
occlusion, its bump mapping (with clarity for Vulkan and Direct3D), its distance fog, its
bloom, its anti-aliasing, clarity and trails (before the anti-aliasing for OpenGL), FSR's upscaling and sharpening, a gamma ramp (OpenGL),
frame generation, film grain, scanlines, the vignette and the rounded corners, then the magnifier, the
keyboard or menu, the cursor and OpenGL's frame rate. For Vulkan and Direct3D
frame generation comes before the upscaling, which costs its search less; the
frame rate it shows is over the scanlines. LSFG-VK works on the upscaled
picture, and what goes over a picture is drawn over each one it shows
(`nx_lsfg_overlay`), not into what it makes them from.
`tests/vulkan_framegen.c` (`scanlines`) holds the lines to the picture without
them for each of these ways, `grain` and `edges` the grain, the vignette and
the corners to the same numbers worked out on the processor, and `tests/gl_postfx.c` OpenGL's.

The same Anti-aliasing settings hold for a Vulkan game and a Direct3D one on
DXVK or VKD3D. `dlls/win32u/winnx_aa.h` does it as a frame is presented, in the
image the game drew in, whether that is the screen's, a scaled swapchain's or
frame generation's: the picture is copied out, FXAA draws it back smoothed or
CMAA2 changes it in place and it is copied back. The shaders are
`gl_postfx.h`'s own, which `tools/make_postfx_shaders.py` compiles to
`horizon-wine/source/postfx_spv.h`; run it after changing them (`--check`
tells). CMAA2 needs `shaderStorageImageExtendedFormats`, which the device is
made with then, and gives way to FXAA. Swapchains of 8-bit RGB formats have it,
others (HDR, 10 bits) are left alone. The log says what it costs the GPU every
600 frames (`[NXVK] anti-aliasing`). `tests/vulkan_framegen.c` (`smooth`)
compares each way with what OpenGL's makes of the same picture.

A game's Frame generation setting (`gl-framegen`, also in Carafe's menu while
it runs) makes frames between the game's own and shows them apart from the
game's present, so any rate below the screen's can be filled in
(`horizon-wine/source/framegen.c`). It is the same for Vulkan, for Direct3D over
DXVK and VKD3D-Proton, and for OpenGL; only where win32u takes the game's frames
differs, below.

The device gets one queue more than was asked for, which NVK makes a second
channel of the GPU's: work on it does not wait behind the game's next frame. That
channel has the high priority (`horizon-wine/source/gpu_priority.c`). The GPU
gives its channels their turns, and with the same priority for both, as Mesa asks
for, a picture of 1 to 2.6 ms of work was done after 2.5 to 7 in the middle and 7 to
13 at worst, by the logs, with the game's next frame between its parts; and a
picture has to be begun as long before its refresh as the slowest takes. Which of
the channels is whose is told by the threads that hand work over to them.
`framegen-gpu-priority=false` leaves them all alike. The game's swapchain has images of frame generation's instead of the screen's, seven
where the game asks for three. What it presents is worked on by its own queue:
the marks of what keeps its place on the screen (a speedometer, a map), and on
five levels of its brightness, coarse to fine, the motion of patches of eight
texels both ways, from the earlier frame to the later and back: each begins with
what is known (a level up, the pair before, the neighbours, the other
direction), is bettered by gradient steps, and has how the motion grows across
the patch and how it speeds up (what comes nearer goes further in the later
half). Where that begins, at the coarsest level, all of the picture is tried at
once first: `whole.comp` compares its two frames there, 40x23 texels, for each of
231 ways it could have gone, up to 320 pixels to the side and 160 up or down. A
player who turns at once goes further in a frame than a patch gets from the motion
before or from none, by a step or two of its own, and the first pairs of a turn
were made of anything or taken for another scene. A judge counts the patches that
fit nothing and the neighbours that disagree: with many of both the pair is a
change of scene, and nothing is made between its frames. A picture is made in two
passes: which of the motions goes through a place at that moment, and which of the
two frames shows it, is chosen at a quarter of the width and height (`choose.comp`
looks where the motions found here come from, and what they are there; both from
half way between the two frames' where they say much the same, as with a long way
each alone would look past the place, and what only one frame shows at the
picture's edges was taken from the other), and each pixel then reads both frames
once, a little nearer to the texel next to it than it is: halfway between two a
picture loses its finest detail, and made ones would look softer than the
game's own. Where two motions meet and what they bring together does not fit, a
pixel tries the four round it instead of their mean, which leads to neither
place: a weapon's or a character's edge would run otherwise.

Text, digits and gauges need more than their mark. The scene that passes behind
them comes from the frame in which they do not cover it, by a mask a little
wider than the marks (the second level of the search has it anyway), and the
search leaves out their edges. What changes there changes at once, halfway: a
mix of two digits is neither, and where a line of text goes the earlier frame's
place is kept as it is until then, words and all. A line that has just changed
has no mark yet: near other overlay, what changes much at a place whose
brightness has swung from one end to the other lately is a letter, and it is
shown so too, as is what fits nothing in the other frame either way. The shaders
are in `tools/framegen`, compiled into `framegen_spv.h` by
`tools/make_framegen_shaders.py`.

Motion blur (`motion-blur=light`, `medium` or `strong`, also in Carafe's menu while the
game runs) is three passes more for each picture, after it is made and before it is
scaled. `streak.comp` says how far each four by four pixels go while the picture
is looked at, half a refresh of the screen, a whole one or two, whatever the game's
rate, so that a made picture and one of the game's own are blurred alike: for a
made one from the motion it was made with, for one of the game's own from the
better of the motions to its two neighbours, and to the one before alone while
there is no next. What is marked as overlay has none, a mark or two alone do not
count, and where no motion fits, that of what is round there is taken: a sharp
spot would stand out. With frame generation off the game's frames go through
`framegen.c` all the same (`wine_nx_framegen_wanted`): searched, blurred and shown as
they come, at most as many as the screen shows, none made. The automatic refresh rate rests then too. A twenty-fifth of the picture's width is the most, twice that when it is strong.
`reach.comp` finds the places on whose whole way everything goes as far as they
do, which are most of a picture: there `blur.comp` need not ask that of each
pixel, which is half of its reads. It is the mean of up to seventeen reads along that way, in light rather
than in the values stored, and only of what goes as far itself, so that the
overlay, a weapon and a car the camera follows keep their edges and leave nothing
in what goes by behind them. Where nothing moves the picture is copied as it is.
With motion blur on, the search goes on where the game reaches the screen's rate,
else the picture's looks would change at each switch. Off, none of them runs. The
report's line about the GPU says what it takes.

With `framegen-depth=1` the search knows how near things are.
`horizon-wine/source/framegen_depth.c` stands between a Vulkan program (Direct3D's
layers, and Zink) and the driver at the calls that make depth buffers, begin passes
with them, clear them and submit; the draws are not touched. A buffer is made to be
read as well, and the one of the picture's size or shape that most of the frame's
passes drew with is the picture's. When things move but the camera's motion does not
come out of it for 90 frames another has its turn. What OpenGL draws anywhere but in its window is
upside down, which Zink's viewports tell. nvc0's frames are pictures and nothing
else, so the swap writes it into them (`horizon-wine/source/gl_depth.h`): sixteen
bits for each four by four pixels, the lowest bit of each one's blue, which nobody
sees and no other pass is to change after. `nearness.comp` reads either.

A depth buffer's value goes with 1/z, so a camera that turns and moves takes every
place `p` with nearness `n` to `(A p + e n) / (c p + 1 + e3 n)`. `camera.comp` finds
those eleven numbers from the finest level's patches by least squares, in four rounds
that leave out more of what does not fit. What keeps its
place counts for a twentieth of what moves: a car the camera follows, the dials, the
sky and all that is far away do so in every race, and would have the camera stand
still. Each round only corrects the numbers it has (Gauss-Newton's method), which
single precision can do where all of a picture is as near, as before a wall, and
what that leaves open goes to a camera that neither turns nor goes ahead. The motion
is taken when half of what was looked at goes that way.

Such rounds end where they begin to: from the frame before's motion on, as the
first version had it, they came to rest at one that a quarter of the patches agreed
with though there was one for sixty in a hundred, at every other frame of a race, and
with a third of the patches going elsewhere they found nothing. So each of 128
threads first works out the motion that three patches of its own make, of a camera whose lens
is as wide as is usual, and counts how many of 128 patches go so too. Two of the
threads take the frame before's motion and none at all instead. The best of them is
where the rounds begin, and that is right at the first frame there is.

A wall that fills the picture leaves one more thing open. How near it is is then a
sum of `x`, `y` and 1 itself, and the numbers of a camera that goes far slower take
each place to the same other one; but how many times as far away it is by then comes
out of them too, and with that how motion speeds up and all of the way back. It wandered
off by half within some frames, and what is made from the later frame went wrong. Now
each patch also has the nearness at the other end of its way, and what that says
counts for a little (`DISTANCE`), enough where nothing else says anything. The
equations are solved with how near things are last, by elimination: the shading
language's `inverse()` makes more noise of what such a wall leaves than that little is.

All of it is one group of
128 threads: each reads eight patches, once, keeps them in registers and adds up what
they say in each round, and the first of them solves for the numbers. Of every other
row of patches, that takes as many as there is room for, 900 of a picture of 1280x720,
which finds the camera as often and as well as 1800 did; read from the textures again
in each round, by a group that had the GPU to itself and next to nothing for it to do,
they took half a millisecond by the sum below and more by the logs, and this takes a
twentieth of it. `dense.comp` then has it for
each place where it fits the two frames as well as the motion the search found, or
nearly so where the two say much the same, but not for what is very near, the
player's hands, and not for the overlay. Where the other frame does not show a place,
past its edge or behind the player's hands, which the nearness there gives away, the
patches can only have taken it for something else, and the camera's motion is believed
if anything moves at all. (To believe it more wherever the patches fit badly makes the
edges of things sharper still, and people who run across the picture worse.) On frames
recorded with their depth the made
ones are 1.3 dB nearer to the true ones in shooters and 0.1 dB in races, where
without the car's and the sky's lesser weight they were 0.9 dB further away. Motion
blur has it from the same motions. A buffer that is cleared before the frame is shown, or multisampled,
is not to be had, and the search is what it is without; the report says so.

What is found out can be said by hand instead, with the keys of
`horizon-wine/source/framegen_depth_keys.h`, as ReShade has it: which buffer
(`framegen-depth-buffer`, in the order the game made those it draws with),
`framegen-depth-flip` and `framegen-depth-reversed` (0 or 1), what the values are
(`framegen-depth-values=logarithmic` or `linear`) and `framegen-depth-far`, the far
plane in near ones, 1000 without. The motion of the camera does not depend on the far
plane but for those two, as any part of the nearness that is the same everywhere is
one of the eleven numbers. `framegen-depth-view=depth` shows the distance instead of
the picture, and `use` the picture in green where the camera's motion was taken and in
red where the search's was (`view.comp`), with a line of text about the buffer
(`framegen_text.h`). The runtime reads them at the start, the in-game menu's rows are
followed at the next frame.

The shaders are written for the console's GPU. There a texture's value comes
about a thousand clocks after it is asked for, so every pass asks for whatever
it can before it uses any of it: where there are many motions to try, ten reads
are on their way at any time, and the next goes out as each of them is used
(`patch.comp`). mesa-switch's compiler does its part: it keeps an order that
waits less, with more registers where that pays, and it lets all reads that are
under way share the six barriers a group has to wait by. A patch is looked at
in seven spots, of three values each that come with one read.

Beyond that the time does not go by the number of reads. Two versions of the
search that the console has measured agree with this sum within a few hundredths:
the lines of the texture cache (8x4 texels) that four threads next to each other
touch with a read, a quarter of a clock each; what comes from the slower memory;
and an eighth of a clock for an instruction of a group of 32. So four such
threads belong close together. In the first pass of a level they do neighbouring
patches, which are expected to go the same way. When a patch then tries what its
neighbours have found, up to four different motions, the four threads share the
patch and take one of them each (`chess.comp`). That is for the patches that need
it: one that fits well and goes along with its neighbours gains nothing by
another look, and that is half of a picture. `slope.comp`, which has all of a
patch's neighbours anyway, puts the others on a list, those of either colour of a
chessboard by themselves; each round then does one colour and goes by what the
round before has found for the other, in place. A round is
started for as many patches as there could be, and a group for which none is left
ends at once: an indirect dispatch would stop the GPU's front end at a semaphore,
where it may go over to another channel's work. No pass is longer than a small
part of a millisecond, since the GPU goes over to a picture that is due only
between two of them.

A pass that needs what the one before it wrote waits until the GPU is done with
that, and has its caches emptied: 9 to 15 microseconds each time, whatever it does. So
what does not need the other's runs at once: how near things are and the marks, the
judge and the camera. And a sum over the whole picture is made by each group for
itself first, as the GPU adds to one place about once a clock (`judge.comp`).

On the console the first version took 13 to 18 ms for a frame of 1280x720, that
of build 512 3.9 and that of build 515 4.4, or 2.3 and 2.6 at 960x540, and a
picture takes 0.7 before it is scaled. By the sum above a frame takes about 2.6
now; the log says what each part really takes, down to the passes ("its parts in
microseconds"), and how many of the patches were
done again. (Logs of builds up to 515 have 1.63 times less: the GPU's clock ticks
614.4 million times a second, and Mesa took it for one of a thousand million.)

A thread of the runtime's wakes a few milliseconds ahead of each refresh, as
low latency times them, with as much lead as the last pictures needed. It
chooses the moment of the game's world that refresh is to show
(`framegen_pace.h`: the frames' times evened by a phase-locked loop, and a clock
that runs with real time, as far behind as the last frames were late), makes
the frame for it out of the two round it, or takes one of them, scales it into
the screen's image with the same shaders as without frame generation, has the
keyboard, the menu, the cursor and the magnifier drawn over it and presents it.
`adaptive` does so once the game has taken more than 1.07 refreshes a frame for
0.4 seconds (56 frames a second at 60 Hz) and until it has kept to the screen's
rate for eight, or more when that was too early before: each change is a hitch,
so a game between 45 and 60 must not go from one to the other. It shows the
game's own frames as they come otherwise; `1` holds the game, at DXVK's present,
at OpenGL's swap or its own, to every second refresh. The picture is half to one
of the game's frames later than without. With the DXVK HUD on, a label in the
top right corner says the game's rate and the one shown.

When a frame is handed over says little of how far the game's world went in it.
The processor and the driver's threads take an uneven time first: frames come 10
and 46 ms apart, one after the other, of a world that went on evenly, and when
they are taken for what they seem, everything goes at nearly twice its speed and
too slowly in turns, though 60 pictures a second are shown. Two things say more.
Games ask for the time when their thread goes on after a present, and the runtime
is what lets it go on, so that is written down for every frame. And the judge
counts how many times as far as in the pair before each patch went; a pass takes
the middle of that. `framegen_world.h` puts the two together. Each of the times a
frame may be from is a clock: its hand-over, evened, its own beginning, the one
after it or one of the two before, as an engine that draws on one thread what
another worked out shows an earlier one. The clock that agrees with how far
things went is taken, and what is uneven in it is evened by that. The world of
some games goes in steps of its own on top: id Tech 4's (Doom 3, Prey, Quake 4)
in tics of 16 ms, others' in 60ths or 50ths of a second. At 47 frames a second one
frame shows it 16 ms on and the next one 32. So the tics that agree best are
looked for as well (the least costly way through them), and taken once they fit
much better than any clock. The frames get their world's moments, and the search
their distance for how things speed up.

Two things keep that delay from growing. What a load leaves behind does not
count: its gaps would become the delay, the frames kept for that long would fill
the images the game draws in, and the game would go on at a few frames a second
because of them, for minutes. So the clock begins anew after a gap, jumps when
it is much too far behind, and goes on to the next frame when the game waits for
an image while nothing else does. And a picture that is late for its refresh is
shown at the next, as all that follow it are, each a refresh later: the screen
has one of its three images more under way then, and gives each back only at the
refresh the next picture is for. The fence of the image acquired says so. That
is even, and the GPU has two refreshes for a picture then, so nothing comes late
any more; what goes into it is chosen only once the image is there, or it would
be older for nothing by the 12 ms it waits. A game whose pictures need the
longest lead there is (DiRT) stays that way. For others one refresh goes without
a picture, which puts the next ones back in time; the moment shown goes on by
one refresh there and not by two. Where that does not last for five seconds,
pictures are begun a millisecond earlier and it is tried again after twice the
time, down to twice a minute. How early a picture
is begun is from how long the ones before took, with all that goes over them,
as scanlines, the menu and the keyboard: the screen waits for those too.

The other half of the delay is when the game begins its frames, which with the Low
latency setting is as late as they are still in time
(`horizon-wine/source/framegen_turn.h`, asked at DXVK's present and OpenGL's swap,
`wine_nx_framegen_turn`). A game that is let go on as soon as it has handed a frame
over is ahead of the GPU by as many frames as it has images for: Prey at the GPU's
limit had five of them wait for it, for as long as a scene lasted, and was shown 90 to
110 ms behind. So the next frame begins when the GPU will be out of work once the game
has drawn it, by the times the last ones took, but for the slowest twentieth and 2 ms;
where the GPU did run dry for it, the next ones begin that much earlier, which goes
again little by little. Not for Direct3D, whose DXVK holds its frames itself. Where frames
are made between the game's own, which come at refreshes then, its turns move by up to a
millisecond a frame to where all but the slowest are ready a millisecond before the
pictures' thread looks for them, and do not wait for the next refresh there. And where
every frame is shown as it comes, one that was late has those after it wait one
refresh more; the turns move on by what even the one that waited least in the last
eight seconds did wait. A game that has no time to spare keeps its turns. In a
simulation of what the logs have, Prey at the GPU's limit goes from 95 to 127 ms to 53
to 75 at the same rate, and a game held to 30 from 78 to 84 ms to 72 to 79. The log
says it in "[FRAMEGEN] turns".

- **Vulkan and Direct3D** (`dlls/win32u/vulkan.c`): win32u's own swapchains and
  devices. The queue is only there when the setting was on as the device was
  made, so a game that started with it off has it from its next start.
- **OpenGL through Zink** (`dlls/win32u/winnx_gl_present.h`): Zink has a
  swapchain like any other Vulkan program, but makes it past win32u.
  mesa-switch's `horizon_zink_set_vulkan` gives it its Vulkan functions from
  here, and those of devices and swapchains are win32u's. Its device always
  gets the queue, so the setting can be switched while the game runs: a present
  answers then that the swapchain does not fit any more, and Zink makes
  another. The compositor's desktop shares the device; its swapchains go to the
  screen as they are.
- **OpenGL through nvc0** (the same file): the game draws in the window's three
  buffers, which are no swapchain. mesa-switch's EGL asks after each frame
  whether somebody else wants to show the next (`horizon_egl_set_presenter`);
  when frame generation does, the surface goes over to seven buffers, depth and
  stencil kept, and goes back the same way. They are images of an NVK device's as
  well: the two drivers lay them out alike in the same memory, which is compared
  (`nvk_switch_get_scanout_layout`) before the first is read, and nvc0's fences
  become the semaphores the work on a frame waits for. The device is made for the
  first game that needs it.

An OpenGL frame's anti-aliasing, sharpening and enlarging are still done in the
swap's hook, before frame generation gets it; the overlays go over every picture
shown instead of into the game's.

What it cannot do goes without it: a device with no queue that both draws and
computes, a swapchain of another kind of format or smaller than 320x200, a game
that waits for its presents (present wait) or presents two swapchains at once.
An error from Vulkan ends it for the swapchain, which the game is told is out of
date and makes again, and after three of them for the device. LSFG-VK, when it is
on, goes before it for Vulkan and Direct3D. `[FRAMEGEN]` lines say all this, and
every ten seconds how many frames came and were shown, how many of them were
made, held or late, by how much and with what coming of it, how far apart the
game's frames came and how far its world went on from each picture shown to the
next (the least and the most but for a twentieth of them, and the middle; as
many ms as a refresh takes is even), how well each of the clocks and the tics
agree with how far things went and how many frames got their moment from which,
how far behind the picture is, what the GPU takes for a frame and a picture and
for the parts of both, and how far a made frame is from the two round it. The
last 48 frames follow one by one, as many ms after the one before as each was
handed over, begun and shown, with what told that (`h` its hand-over, `n` the
beginning of the next, `b` its own, `p` and `q` those before it, `l` a limit of 30
a second the game has itself, `t` tics) and how many times as far things went, as
log2.
`tests/framegen_pace.c` holds the pacing and the frames' moments, the latter for
games that keep their time in sixteen ways, `tests/framegen_turn.c` the turns, with a
game, a GPU and a screen that take their time, `tests/check_gpu_priority.py` which
channel gets the priority, `tests/framegen.c` the module over
Mesa's lavapipe with the depth buffers and, by itself (`camera`), the search for the
camera's motion before walls, in a room of which up to nearly half goes elsewhere, and in a row of frames, `tests/gl_depth.c` what a frame of nvc0's
says of its own, and `tests/vulkan_framegen.c` the whole of win32u's `vulkan.c`
with it, with Khronos' validation, between a program that calls it as DXVK, Zink
or nvc0's EGL does and a driver made to look like the console's.

An OpenGL game whose frames cannot go that way gets OpenGL's own, older frame
generation, which makes a frame between each two of the game's and shows it a
refresh ahead of the later one (`horizon-wine/source/gl_framegen.h`, called from
the same swap hook, after the post-processing and under the overlays). Each frame is copied into one of two textures, a pyramid of its
colour made from a quarter of its size to a thirty-second, and the motion
looked for on the moment halfway, coarse to fine: bilateral block matching,
the earlier frame at p - v/2 against the later at p + v/2, full searches at
the two coarsest levels, the coarser level's motion, the motion found for the
frames before and none tried at each, with half texels from a parabola. What
has stayed still for eight frames while the scene moves (a heads-up display,
a crosshair) is left out of the motion and kept still; each pixel of the
frame made takes the field's motion, the nearest texels', a pixel either way
or none, whichever ends match, and the plain mean of the two frames where
none does; a change of scene gives the plain mean throughout. The hook draws
the overlays over the frame made, presents it with mesa-switch's
`horizon_egl_present_from_hook` (a present from inside the swap), blits the game's frame back into
the new back buffer and draws the overlays again. There, `1` (2x, locked)
makes a frame for every game frame: the swap interval is then
1 whatever VSync says, each game frame takes two refreshes (a game runs at
most at half the screen's rate; FPSLocker's 30 is kept without waiting, a
lower target by waiting), and the frame rate label reads `30/60 FPS`. Low
latency takes the two frames as one: the hook says which frame queued is the
made one (`wine_nx_low_latency_made`), only that one is fed to the turns, the
game's own following it at the next refresh, and the turns are two refreshes
apart (`low_latency_stride`), so the game begins each frame just in time for
the made frame to be ready before its refresh instead of a queue ahead. `adaptive` keeps the pyramid and the stillness counts of every
frame but makes frames only while the game's own time per frame (the time
outside its swaps, a running mean) is above 1.25 refreshes, and stops below
1.1: a game that keeps up is shown as it comes, at interval 1, low latency on
and FPSLocker's target kept, and one that falls behind is held to half the
screen's rate with a frame made between each two. A rate between the two
cannot be filled in, since the frame is made and shown inside the game's swap. `tests/gl_framegen.c` runs the passes over llvmpipe against the
scene cut halfway, for turns, a still display and crosshair, moving things
and a change of scene.

A game's Render resolution setting forces it to draw fewer pixels whatever its
own menu says, and they are enlarged over the screen again, by FSR 1.0 with
the Upscaling setting on it (`horizon-wine/source/gl_render_scale.h`). Two
ways reach it:

- An OpenGL game (`dlls/opengl32/unix_wgl.c`, `dlls/win32u/winnx_opengl.c`):
  win32u gives the window's drawable the smaller size it is drawn at
  (`opengl_drawable.render_size`), opengl32 scales the game's viewport and
  scissor box into the framebuffer's corner, and EASU enlarges that corner at
  the swap: with display mode emulation off always, with it on when Upscaling
  is on FSR 1.0, and win32u's bilinear draw otherwise. Copies the game makes
  out of the framebuffer are scaled with it.
  A copy of the **whole** picture, as a fullscreen effect's pass into a texture
  it then draws over the screen, is taken from the whole smaller picture
  instead (`gl_render_scale_grab_full`): the texture holds all of it at the
  smaller size, so the effect shows the picture and not a corner of it. Doom 3
  and Resurrection of Evil copy the frame that way for their full-screen
  effects (the artifact's heart), and before this a copy of the whole picture
  left it in the texture's corner, which their quad drew as a smaller picture
  surrounded by what the texture held before. Copies of a **part** of the
  picture (heat haze, glass, distortion) keep one texel a pixel, where they
  look the copy up by the fragment's window position.
- A Direct3D game on DXVK or VKD3D (`dlls/win32u/vulkan.c`,
  `nx_forced_render_extent`): the swapchain the game makes is the smaller one,
  and its images are the screen's, scaled into them by the fullscreen hack's
  compute blit, EASU with the Upscaling setting on FSR 1.0. That path already
  existed for a game whose own mode is below the screen's; the render
  resolution makes a game asking for the screen's own size take it too.
  `[NXVK] render resolution WxH` in the log says what was forced.

The fullscreen hack shows a Vulkan or Direct3D game's picture where **Picture
of another mode** has it (`nx_place_picture` in `dlls/win32u/vulkan.c`), and
frame generation scales the frames it makes to the same place. `[NXVK] a
picture of 640x480 is shown over 1280x720 of the 1280x720 screen, from 0,0:
stretched, FSR 1.0` says so. The Upscaling setting on Integer shows the whole
picture enlarged by the largest whole number that fits, whatever that setting
says but `own-size`. There, and with display mode emulation off, where an
OpenGL picture would be stretched, the picture is not where win32u's mapping
between a program's coordinates and the screen's would have it, so the
swapchain tells the mapping (`nx_vulkan_shows` in `dlls/win32u/sysparams.c`):
a finger, the pointer's clipping and the server's idea of the monitor follow
it, and go back when the swapchain is gone. `tests/check_picture_place.py`
runs both ends for every usual mode, and `tests/fshack_fsr.c` and
`tests/gl_postfx.c` hold the two sets of FSR's shaders to its arithmetic on
the CPU (`tests/fsr_reference.h`), wherever the picture goes.

The two passes for Vulkan and Direct3D (`tools/fshack_easu.comp`,
`tools/fshack_rcas.comp`; `dlls/win32u/fshack_fsr.h` has what they are told)
are FSR's arithmetic written anew for the console's GPU. Compiled from AMD's
headers they were 529 and 183 instructions a pixel, which was what bounded
them: DiRT Showdown's 960x540 enlarged to 1280x720 took 2.0 ms of the GPU for
every picture shown, an eighth of its time at 60 a second. The same results
take 344 and 113: differences between neighbours and squares of distances are
worked out once and gone on from, and RCAS reads EASU's picture as a texture.
Beside a picture with bars EASU writes its edge once more, so RCAS need not
hold back at it.

`tests/check_gl_render_scale.py` runs the arithmetic on a computer and holds
the wiring of both ways.

A game's texture filtering is the drivers' to change, so it reaches OpenGL
(nvc0 or Zink), Wine's Direct3D, DXVK, VKD3D and Vulkan alike. Its
Anisotropic filtering setting sets `NOUVEAU_SWITCH_TEX_ANISO` (1 for Off, 2
to 16), its Texture filtering optimizations turned off set
`NOUVEAU_SWITCH_TEX_HQ=1`, and its Clamp negative LOD bias sets
`NOUVEAU_SWITCH_TEX_CLAMP_LOD_BIAS=1` before the game starts
(`source/runtime.c`).
mesa-switch's nvc0 and NVK (`nv50_state.c`, `nvk_sampler.c`) read them for each sampler they make: the
anisotropy replaces the game's for every sampler that filters a mipmapped
texture linearly without depth comparison (2D drawing, fonts and
post-processing, without mipmaps or nearest-filtered, keep the game's), and
high quality leaves out the trilinear optimization the drivers otherwise give
the hardware from 2x to 10x anisotropy, which blends between mipmaps over a
shorter distance. The clamp makes a negative LOD bias of every sampler 0, as
DXVK's `clampNegativeLodBias` does for Direct3D, so OpenGL games get it too:
textures a game sharpens that way no longer shimmer (a bias a shader gives its
own lookup stays). `[NXGL] texture filtering from the program's settings` says
what the game got.

`[FRAMES]`, with every thread report and without the profiler, is the
stutter: the median frame, the 99th percentile, the frames that took over
twice the median (and 8 ms more) or over 100 ms, and for the three slowest
what took the time within them: FEX translating code on the thread that
presented and on all, the card reading, NAK compiling shaders (NVK) and the present itself (`source/frame_pacing.c`). With
Mesa's GL thread it also says how long the program's thread spent handing
it calls or waiting for it, and how long the GL thread and Zink's driver
thread behind it (`gl`, `gdrv`) ran within the frame, and how many faults
were handed to the program. With the profiler on it adds where the thread
that presented was sampled within the frame, by module of the game, function
of the runtime or system call (with the two calls a wait is made from), the
three it was in most, how many of the samples found it `without a core`, ready
to run behind another thread, and the same for the other thread that worked in
most of the frame's samples, the one it may have waited for. Each slow frame
has a line of its own, `[FRAMES] slow frame`. With the profiler, the server calls of 4 ms or more the
presenting thread made in the frame follow on a line of their own, the three
longest: the request, whether the thread served it itself or the server's
thread did (and why a wait went there), for a select the objects it waited
for and the timeout it was made with (`horizon_server_describe_select`), and
the x86 code it came from. A gap of
a second or more between frames is a loading screen or a menu and is counted
apart. A slow frame mostly in `FEX translating` is code run for the first
time, which FEX's disk cache (`FEX_DISKCACHE`) keeps for the next start.

## Building

Requirements:

- Linux, x86-64 or ARM64: `build.sh` stops on any other system, as
  llvm-mingw has no download for it there. GitHub Actions builds the same
  way.
- Docker with the [switch-dev](https://github.com/autorunhq/switch-dev) image
  named in `horizon-wine/switch-dev.txt`, for the Switch build and the Box64
  tests. It is devkitA64 with a newer libnx, mesa-switch (Mesa 26: OpenGL and
  NVK Vulkan), LSFG-VK's Horizon port and libusbhsfs with UASP in portlibs,
  each from a pinned revision.
- git, Python 3, make, curl and bison.
- LLVM-MinGW 20260505 for the machine's Linux
  (`llvm-mingw-20260505-ucrt-ubuntu-22.04-x86_64` or `-aarch64`, in
  `horizon-wine/toolchains`), for Wine's PE modules; `build.sh` downloads it
  when it is missing.

Autorun builds the runtime; the Windows modules it runs are the DLL
repository's, [autorun-horizon-dlls](https://github.com/autorunhq/autorun-horizon-dlls),
a submodule at `horizon-dlls/`. That is all of system32 (ARM64X) and syswow64
(i386), FEX's CPU modules, the bundled DXVK and VKD3D-Proton and `classes.reg`,
one set for the x86 and AMD64 runtimes, laid out as on the card and grouped by
the part of Windows each file belongs to. No Autorun package carries any of it.

FEX's CPU modules are a FEX release with Autorun's Horizon patch, from
`horizon-wine/fex` with the ABI headers the runtime shares with them
(`unixlib.h`, ABI version 3). `horizon-2612.patch` is its port to FEX-2612.1,
which the fork of the DLL repository builds, and so do Carafe's build and the
experimental one (`carafe/dlls`), whose series was carried to FEX-2612.1 with
it (FEX-2609's patch and the port to FEX-2611.1 of before are in the history).
It holds Carafe's FEX `0001` to `0003`, `0005`, `0013`, `0023`, `0024`, `0028`
and `0029` too, as upstream's has most of them, so the DLL repository's modules
have them, the ARM64EC one for 64-bit programs among them. A few things in it
differ from a plain port. Its WoW64 frontend keeps FEX-2609's way of suspending
a thread (the interrupt fault page each block writes,
`NeedsPendingInterruptFaultCheck`, and `IN_JIT`, `PAUSED` and
`WOW_CPU_AREA_DIRTY` in a control word): FEX moved WoW64 to the CPU area's
doorbell in 2610, which this Wine completes for ARM64EC only, and with it FEX
writes the whole x86 context to the CPU area before every system call and unix
call and reads it back after: each GL call of a 32-bit OpenGL game is a unix
call. Here the CPU area is written when something needs it, a suspension, an
exception or `BTCpuGetContext`, and read back only when it was changed. A
guest exception writes it there without taking the JIT lock again, as
FEX-2609's frontend did: a suspension that came at that moment waited for the
thread to leave the JIT while the thread waited for the suspension to end. What
FEX added to the frontend since is kept: the debug registers and breakpoints,
the synchronous exception handler (FEX-2612 no longer faults on a guest's
`int3`, `ud2` or `hlt`: it calls the frontend), the forced assert, and the
reserve-only allocations it no longer tracks; AVX stays off for 32-bit
programs, as Wine's 32-bit contexts carry no AVX state here. Nor does FEX
suspend every other thread when the program ends, in either module: the
runtime lets each thread end itself, which a suspended one could not. Its
translated code checks the doorbell only in the ARM64EC module: nothing points
WoW64's at a CPU area, so it stays zero, and the load and branch it took at
every block and loop were about 2% of Doom 3's translated time. The
experimental FEX (`carafe/dlls/fex-experimental`) has neither kind of check in
its code until a thread is suspended: in a 64-bit program ntdll's
`NtSuspendThread` tells it beforehand (`HorizonNotifySuspendThread`,
`dlls/ntdll/signal_arm64ec.c`), and with an ntdll that doesn't the checks
stay. FEX's own unix
calls numbered 7 and on (`GetPID` and `CheckSupportsTPIDRRO_CPU`) are answered
in the module, since those numbers are the runtime's (`WINE_NX_FEX_QUERY` and
on). And FEX's RDRAND fallback for Windows seeds itself, when the module is
loaded, from `__builtin_readcyclecounter()`, which reads CNTVCT_EL0: Horizon
does not let a program read the virtual counter, so the module trapped with an
illegal instruction before any program code ran (FEX-2611.1 did on a console).
On Horizon it reads CNTPCT_EL0, as the patch's other counter reads do.
`fex_payload.py` in the DLL fork and `carafe/dlls/package.py` reject a module
with any access to the virtual counter or timer. Should a CPU module still take
an illegal instruction in its own code (`dlls/ntdll/unix/horizon.c`,
`horizon_cpu_module_cannot_run`), the program ends with `0xc000001d` and the
error screen names the module and the offset; handed to the program, that
fault had left Wine's dispatcher going round at 100% with nothing on the
screen.

`check-fex-core.sh` runs FEX's own checks of the patch (the lookup caches, the
code buffers, self-modifying code, the faults of POP, x87 floats stored and
reloaded, x87 compares and the maths on floats, SSE maths on single floats, the CPU
features) on
FEX-2612.1, with `WINE_NX_FEX_SERIES=carafe` or `experimental` on the build a
card downloads. On an ARM64 Linux host they run natively; elsewhere they are
built with clang for `aarch64-linux-gnu` (the libraries of
`g++-aarch64-linux-gnu`, lld) and run under `qemu-aarch64-static`.

`sh build.sh` at the repository root does all of it, fetching what is missing
(`--help` lists its options). The steps it runs, from the repository root:

```sh
docker run --rm -v "$PWD:/work" -w /work -e DEVKITPRO=/opt/devkitpro-release "$(cat horizon-wine/switch-dev.txt)" \
    sh horizon-wine/build-boot-bundle.sh         # Atmosphere 1.12.3 and HOC boot payloads, once
sh horizon-wine/build-mesa-switch.sh              # mesa-switch newer than the image's, once per pinned commit
WINE_NX_LLVM_MINGW="$PWD/horizon-wine/toolchains/llvm-mingw-20260505-ucrt-ubuntu-22.04-x86_64" \
WINE_NX_FEX=1 WINE_NX_DXVK=1 WINE_NX_VKD3D=1 \
WINE_NX_MESA_SWITCH_DIR=/work/horizon-wine/vendor/mesa-switch/pkg/lib \
    sh horizon-wine/build-amd64-components.sh    # the AMD64 NRO, and the build-wine-amd64-pe tree
horizon-dlls/tools/build-dlls.py                  # the DLL repository: what changed since its manifest
python3 horizon-wine/tools/package-autorun.py    # the card: autorun-NNN.zip, with the AMD64 runtime
```

The runtime links LSFG-VK and libusbhsfs from the image's portlibs, and
mesa-switch from `horizon-wine/vendor/mesa-switch/pkg`: `build-mesa-switch.sh`
builds the commit it pins (berlint-hub/mesa-switch, Mesa 26.3.3 and the Horizon
fixes after the image's d4a00ea) in the image, with the image's own recipe
(`/usr/local/share/switch-dev/mesa-build.sh`), and stages the archives and the
headers that changed. It differs from that recipe in two options. Gallium's Zink
is built next to nvc0, so mesa-switch's EGL has Zink on NVK, and a game set to
mesa-switch (Zink) under Graphics driver is drawn through it; a build that
links the image's mesa-switch, which has none, draws such a game with nvc0. And
the driver is told what to call itself in its shader cache on the card (`.mesa`),
from the parts of the commit that make a shader: a runtime with another compiler
builds each game's shaders again at its first start, and one that changed
something else keeps them. `WINE_NX_MESA_SWITCH_DIR` names
the folder of archives, as a path in the build container;
`build.sh --image-mesa` links the image's portlibs instead; without it a
mesa-switch that cannot be built ends the build. A build
records the image's revisions (`switch-dev.json` in the build folder) in the
package's `build-manifest.json`, with the commit of the mesa-switch it linked. A
change to LSFG-VK's port or libusbhsfs's UASP patches is made in switch-dev and
comes with a new image; a newer mesa-switch is a new commit in
`build-mesa-switch.sh`.

`package-autorun.py` is what a card wants, with the DLL repository's `switch`
folder beside it: the runtime, Wine's NLS files and fonts, Autorun's setup
programs (the components setup, WarCraft III, The Sims 2, Guitar Hero III) and
the default settings, checked against that tree by `verify-package.py`. It
holds no test programs.

The AMD64 runtime runs 32-bit programs too, so it is the only one a card
needs. `build-x86.sh` builds the x86-only runtime (Box64, no FEX) against the
same Wine tree and Mesa, and `package-autorun.py --x86` ships it instead.

`build-dlls.py` builds in `horizon-wine/build-wine-amd64-pe` and rebuilds
only what changed since the commit its manifest names: a Wine module whose
sources, headers, import libraries or build tools changed (as Wine's make
knows them), and a file built from other sources whose recipe changed. After
changing `dlls/winebox64`, `horizon-wine/source/wow64_box64_bridge.c` (which
`winebox64` compiles in), `dlls/wow64` or anything else a module is built from,
commit it and run `build-dlls.py`; `--all` rebuilds everything, for a new
toolchain. Commit and push the DLL repository, then commit the new
`horizon-dlls` here.

The runtime's version is `WINE_NX_RUNTIME_BUILD` in
`horizon-wine/source/runtime.c`, and the archive is written to
`horizon-wine/build-autorun`.

## Tests

```sh
sh horizon-wine/check-runtime-console.sh      # host unit tests of runtime and server pieces, under ASan and UBSan
sh horizon-wine/check-box64-execution.sh      # Box64 interpreter and dynarec in an ARM64 container, plus their Switch build
sh horizon-wine/check-wow64-box64-bridge.sh   # the x86 system-call gate
sh horizon-wine/check-wow64-box64-unix.sh     # the native side of the CPU DLL
sh horizon-wine/check-amd64.sh                # AMD64, ARM64EC and both Box64 CPU modes
sh horizon-wine/check-audio.sh                # the audio driver
sh horizon-wine/tests/check-launcher-host.sh  # the launcher, headless, with scripted input (Homebrew's sdl2, sdl3, sdl2_ttf, libpng; or Linux's SDL2, SDL2_ttf, libpng, turbojpeg, curl and OpenSSL)
sh horizon-wine/tests/check-horizon-dlls.sh   # the DLL manager against the horizon-dlls checkout: install, resume, verify, update
sh horizon-wine/tests/check-game-fixes.sh     # game fixes against the game-fixes checkout: match, download, apply, record, update
bash horizon-wine/tests/check-host-units.sh   # the small C tests that build anywhere: the card's caches, heaps, pipes, registry, swap, Box64's bridge, the pad
for t in horizon-wine/tests/check_*.py; do python3 "$t"; done  # server pieces run against real host sockets and files
python3 horizon-wine/tests/check_server_pool.py   # Carafe's server thread pool with real threads, under the address and thread sanitizers
python3 horizon-wine/tests/check_horizon_suspend.py  # the server's suspend, resume, thread context and terminate handlers, and where the stall report may take locks
python3 horizon-wine/tests/check_server_card_lock.py # no request asks the card for anything while it holds the lock every wait and window call needs
python3 horizon-wine/tests/check_file_open_races.py # threads that open, read, look at, replace and delete the same files: nobody is refused one, or told that it is missing, when Windows would not say so
python3 horizon-wine/tests/check_window_memory.py    # windows, classes and their shared memory: what a closed one held is used again, and by nobody before that
python3 horizon-wine/tests/check_file_sections.py    # mapped files: what a program wrote to its view reaches the file, and nothing else does
python3 horizon-wine/tests/check_core_affinity.py    # which cores the runtime gives graphics and shader threads, and the core the orchestrator keeps
sh horizon-wine/tools/bootstrap-wma.sh && python3 horizon-wine/tests/media_host.py --widl && python3 horizon-wine/tests/check_media_parser.py   # the media parser plays files FFmpeg wrote, against FFmpeg built with the runtime's configure lines (builds FFmpeg twice on its first run)
python3 horizon-wine/tests/check_media_decoder.py   # the AAC and H.264 decoder of Media Foundation: AAC that FFmpeg wrote, sample for sample and at its times; damaged packets; a stream that changes (uses the builds of the line above)
python3 horizon-wine/tests/check_wma_decoder.py   # the WMA decoder behind wmadmod (xWMA, Windows Media): as FFmpeg decodes it, and with a damaged block (the same builds)
python3 horizon-wine/tests/check_carafe_dlls.py --live   # the Carafe DXVK and FEX releases, downloaded and installed as a card does (curl, zstd, zlib)
python3 horizon-wine/tests/check_menu_languages.py   # the settings menu's catalog, shown by the menu's own reader under each of the fifteen console languages and held against Carafe's texts
python3 horizon-wine/tests/check_menu_builds.py   # which rows the settings menu shows for each DXVK and FEX build, against the launcher's own rules
(cd horizon-wine && cc -std=gnu11 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -I tests/carafe-shims -I source tests/carafe_reports.c -o /tmp/carafe_reports && /tmp/carafe_reports)   # Carafe's reports: waits by kind, the lock wait's priority, FEX's counters
(cd horizon-wine && cc -std=c11 -O2 -Wall -Wextra -Werror -I source tests/orchestrator.c source/orchestrator_policy.c -o /tmp/orchestrator && /tmp/orchestrator)   # Carafe's orchestrator: what it decides, on made-up loads
(cd horizon-wine && cc -std=gnu11 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -I tests/orchestrator-shims -I source tests/orchestrator_switch.c source/orchestrator.c source/orchestrator_policy.c -o /tmp/orchestrator_switch && /tmp/orchestrator_switch)   # the orchestrator behind its switch: off it leaves everything to the balancer
```

CI (`.github/workflows/build.yml`) runs `check-runtime-console.sh`,
`check-host-units.sh`, `check-swap.sh`, `check-horizon-threads.sh`,
`check-low-window.sh`, both `check-wow64-box64-*.sh` and every `check_*.py` that
needs neither an ARM64 host, the submodules, `vendor/` nor FFmpeg (the job
runtime (host checks)), and `check-launcher-host.sh` with only the game fixes
submodule, where a bare 32-bit image made by the script stands in for the DLL
repository's Notepad (launcher (host test)); the same runtime job runs
`check-horizon-dlls.sh` against a shallow checkout of the DLL repository
submodule; the media job runs its own and `check-audio.sh`, with COM headers its
widl makes, and the Carafe job its own. The game fix script needs both
submodules and is run by hand, on macOS or Linux.

Box64 is pinned in `horizon-wine/vendor/box64` (fetched by
`tools/bootstrap-box64-core.sh`) and never edited:
`horizon-wine/cmake/Box64Core.cmake` builds patched copies of the files it
changes, and fails if the pinned text moves.

## Layout

| Path | Content |
|---|---|
| `dlls/ntdll/unix/horizon*` | Horizon server, memory, sections, sockets, exception handling |
| `dlls/win32u/winnx_drv.c`, `winnx_vulkan.c` | Display, input and Vulkan surface driver |
| `dlls/winebox64`, `dlls/winebox64ec` | Box64's x86 WoW64 and AMD64 ARM64EC CPU DLLs |
| `horizon-wine/fex` | FEX's Horizon patches and the headers its CPU modules share with the runtime; the modules themselves are the DLL repository's |
| `horizon-wine/source` | Runtime: startup, launcher, compositor, Box64 engine, profiler, audio and XInput backends, forwarder installer |
| `horizon-wine/tests` | Host, PE32 and PE32+ tests |
| `horizon-wine/tools` | Packagers and game setups |

## Limits

- Speed. Heavy Direct3D games are limited by translated x86 code on the game's
  main thread and by Wine's Direct3D layer, rather than by the GPU.
- Wine's first-run setup (wineboot) does not run. The DLL repository writes the COM
  classes its DLLs serve to `horizon-dlls/classes.reg`, and the runtime runs
  `C:\windows\autorun-setup.exe` (`tools/autorun_setup.c`) before the first
  program on a card: the MP3 decoder under Drivers32 and DllRegisterServer for
  the DirectShow and DMO DLLs, which lay out their own filter data. The
  splitter that plays a file through the runtime's FFmpeg parser is
  winegstreamer's: the setup registers it since its version 2, and the runtime
  loads its entry itself at every start, for a card whose setup has not run
  (`dlls/ntdll/unix/horizon_directshow_reg.h`). Its merit puts it before
  quartz's splitters for one kind of file each, which leave the video to
  decoder filters, of which there are few here; it does not open a file whose
  picture FFmpeg cannot decode, which is then quartz's own AVI splitter's, for
  the codec the game brings (upstream `929ceff`). The program waits in
  `run-next.txt` and starts when the runtime starts again; the mark is
  `registry/components-2.done`, so a reset registry runs it again, and so does a
  build that adds a step and raises the number.
- A 32-bit address space leaves a program about 2 GiB of addresses and caps the
  whole process at 2 GiB of memory.
- With display mode emulation off, the screen's OpenGL surface takes the size
  of the program's display mode and the console's scaler stretches it over
  the screen (`nx_screen_fit`, through mesa-switch's
  `EGL_MESA_horizon_surface_resize`); pointer coordinates are mapped as
  `stretched` whatever **Picture of another mode** says, except `own-size`,
  which leaves the picture at its own size. A Vulkan or Direct3D program's
  picture goes by that setting all the same. The log says
  `[NXGL] the screen's surface is WxH`. Whether a window covers the mode is
  asked of the mode: its size on the monitor keeps its shape, 960x720 for any
  4:3 mode, which left those in the corner (Anachronox, Kingpin).
- The screen takes the size of a program's largest window
  (`wine_nx_fit_screen_to_game`), unless the one in front is all of the
  screen as it is: Warcraft III shows its movies in 800x600 over a window of
  1280x720. `EmulateModelist` = `Y` under `X11 Driver` offers a program the
  screen's own mode only, so that game shows them across 1280x720. Wine
  dropped the value in 11.18; `sysparams.c` reads it for the Switch
  (`tests/check_movie_screen.py`).
- A program's gamma ramp goes over its OpenGL picture, with display mode
  emulation and without (Anachronox was dark without). win32u takes the ramps Windows does, no value more than half
  of the range from the plain one's (`check_gamma_ramps`): Wine also took a
  ramp of bytes where words belong, which shows black. The ramp is a last
  pass over the frame at its swap, under the overlays (`gl_postfx_gamma`).
  Wine's own draw for it, which reads the ramp from a uniform buffer as it
  shows the picture, was black on the console with nvc0 and with Zink and took
  28 ms of GPU time a frame (Anachronox), though a PC draws it as it should;
  why was not found. `[GAMMA]` in the log says what a program asked for,
  whether it was used, and twice in a run how bright the picture is before and
  after the ramp.
- A game of the Quake 2 years can crash as it starts drawing: it copies the
  OpenGL extension list into a buffer sized for the drivers of its day, and
  Mesa's list overruns it (Kingpin: a write past the top of its stack, then
  jumps to 0x745f6c69, the letters "il_t"). **Old OpenGL extension list** in
  the game's settings (`gl-old-extensions=1`) shows the program the short list
  such a driver had; `[NXGL] old extension list` in the log says how many.
- Warcraft III calls `glFinish` in each frame, and in a slow scene its thread
  stood there for 7 to 28% of its time until the GPU was done. **Do not wait for
  the GPU** in the game's settings (`gl-no-finish=1`, also in Carafe's menu, read
  at each call) makes of it a `glFlush` (`wrap_glFinish`), which the GL thread
  takes without a wait. Only for the context whose frames are shown: a loading
  thread's `glFinish` is how what it made is there for the first. The frames under
  way stay limited by the swap and by low latency.
- Ambient occlusion and distance fog need the game's world followed from its
  start, and a Vulkan or Direct3D game's frame generation, motion blur and sharpening
  by depth a device made for them. Turned on in Carafe's menu where that is missing
  (`carafeSettingNeedsStart`), the change waits with those that need a restart:
  the menu counts it, and offers the restart.
- OpenMW starts a second copy of itself as a crash monitor and waits 2.5 s for
  it. That copy needs about as long on the console, so the game began or ended
  with "Fatal error: Waiting for monitor failed" in `stdout.txt` by chance. Every
  program's environment has `OPENMW_DISABLE_CRASH_CATCHER=1` (`runtime.c`), which
  OpenMW knows. It needs a game's data: `data=` and `content=` in its `openmw.cfg`.
- A native thread's stack is heap memory mapped a second time, and Horizon
  refuses a block still lent to the GPU: Mesa's thread was not made and
  Anachronox stood still with Zink. `thread_stack.c` keeps such a block aside
  and tries another; `[THREAD] a stack of` in the log says what it was.
- **Widescreen 16:9 (OpenGL)** in a game's settings (`widescreen=1`) is for a
  game that only knows 4:3 (Anachronox, `gl_widescreen.h`). It goes on drawing
  its 4:3 picture, which is stretched over the screen, and whatever it loads
  into the projection matrix is narrowed by as much: the world has its shape and
  4/3 as much of it is seen across, `glOrtho`'s menus are in the middle. Small
  viewports and scissor boxes move with them, a plain rectangle from edge to edge
  (a fade) goes on to the screen's edges, and the sides are blackened after each
  swap. opengl32's `unix_wgl.c` does it with a function table of its own, which
  only such a program gets; win32u tells it how much wider the picture is shown
  (`wine_nx_gl_set_wide`, `[NXGL] widescreen` in the log). What the game itself
  leaves out at the sides stays out (Quake II's engine: `+set r_nocull 1` for the
  world, models can still pop up there), a finger's points are the stretched
  picture's, and a game that gives its matrices to shaders is only stretched.
- mesa-switch's EGL starts glthread for every context by itself (its
  `MESA_GLTHREAD`, unset, is on), with nvc0 and with Zink: an OpenGL game held
  back by its one busy thread (Doom 3: 98% of a core at 30 FPS) hands its
  calls to the GL thread. The commit `build-mesa-switch.sh` pins has, in its
  own EGL
  (`src/egl/drivers/switch/egl_switch.c`): the GL thread presents the frame
  once it has run the frame's last batch, the game's thread waits only for
  the present before, and what failed in a present is said at the next swap;
  `horizon_egl_next_swap_hook` draws win32u's overlays there; glBufferData
  and glBufferSubData at offset 0 with more than a batch of data go through
  the upload buffer; and Mesa's queues signal a condition only when a thread
  waits on it. The queue to the GL thread holds 64 batches of 8 KB, about a
  frame's calls, where Mesa's holds 8: Doom 3 makes its calls in one go at the
  end of a frame, faster than they can be run, and waited for a free batch 3%
  of its time (4 ms in some slow frames) while the GL thread was idle for two
  thirds of it. The free batch with the lowest number is filled next, so a
  short queue stays in the cache. glArrayElement goes through the queue too,
  with the vertex's data from arrays in the program's memory; in Mesa it waits
  for the GL thread at every vertex, which was 70% of the main thread of
  Anachronox, whose Quake 2 engine draws models that way. A swap after a glFlush,
  which leaves glthread's batch empty, is the GL thread's as well: an empty
  batch carries the present. `MESA_SWITCH_GLTHREAD_SWAP=false` has the
  program's thread present, as before. Two calls Quake 2's engine makes every
  frame no longer wait for the GL thread either, which took up to a quarter of
  Anachronox's slowest frames: the modelview matrix is read from a copy the
  program's thread keeps, and glGetError answers with what is known by then
  once a program that asks for it was told of no error for 60 frames, however
  often a frame it asks (an error since is what a later call returns).
  `MESA_GLTHREAD_ASYNC_GET=false` has both wait, as before.
  What the GL thread does at the end of a frame (overlays, effects, the depth
  buffer's copy, the present) goes through the dispatch table the context has
  then, also when the frame's last batch began between glBegin and glEnd: in
  build 608 it was refused there, and Anachronox flickered once a second.
- Every OpenGL call of a 32-bit program crosses from its x86 opengl32 into
  the unix side: FEX's bridge, the runtime's unix call dispatcher and its
  kernel state, some 17% of Doom 3's main thread at its 25000 calls a frame.
  The calls that only set the current context's state (binds, enables, array
  pointers, program parameters, blending, depth and stencil, viewports,
  texture and sampler parameters, uniforms, matrices), and those that draw
  with nothing read but what they are given (glClear, immediate mode's
  vertices between glBegin and glEnd, display lists: `%deferred_calls` in
  `dlls/opengl32/make_opengl`) are kept in a batch of the thread's and cross
  together, with any other call (`UNIX_CALL`, `call_after_batch`: the host
  runs that call after the batch in the same crossing, so a draw after its
  state crosses once), at the end of the thread, or when the batch is full,
  so the host runs every call in the program's order. A runtime from before
  the call after the batch is asked once (a flush of nothing, answered with
  `FLUSH_CALLS_THEN`) and is sent the batch and the call apart, and an
  opengl32 from before sends the batch alone; `dlls/opengl32/unixlib.h`, by
  whose hash the DLL pack pairs opengl32 with a runtime, stays as it was. A
  game the batches would not
  suit is given them off with `gl-batch=0` in its settings (`[INIT] OpenGL
  call batches off`). With them, a program environment parameter set to the
  values it already holds goes nowhere (`private.h`,
  `program_env_unchanged`): Doom 3 sets the 16 of its interaction programs
  for every surface a light falls on, nearly all to what they were for the
  surface before. The thread keeps what it sent for the first 24 of each
  target, and forgets them at any call not known to leave them alone
  (`keeps_program_env`: draws, buffer and texture uploads, queries), a
  context becoming current, display lists, glBegin and glEnd among them.
  A thread's binds keep the objects they found last beside its batch
  (`private.h`, `OBJECT_CACHE_SIZE`): a bind of one of them takes its host
  name from there, without the context's handle, its table and the two
  interlocked exchanges around it, which the Switch's A57 has no single
  instruction for. Any change to a table, a context or the sharing of lists
  empties it (`objects_changed`), as does another context becoming current.
  An attribute wglCopyContext does not track returns at once for a context
  that already gave up tracking (glEnable and glDisable of nearly every
  capability), the attributes are found by a search of opengl32's own, not
  ucrtbase's bsearch, and a call's parameters and arrays go into the batch
  by a copy of opengl32's own, not ucrtbase's memcpy: each import is an
  indirect jump and a general routine in translated code, which cost more
  than the work. This is opengl32 v10 in the DLL pack.
  glArrayElement, one call for every vertex of a Quake 2 model, is in the
  batch between glBegin and glEnd (`UNIX_DEFER_ELEMENT`, opengl32 v13). The
  host reads the program's arrays when it runs the call, so glEnd sends a
  batch that holds one before the program can change them again, except while
  it holds them locked with glLockArraysEXT; what a change between glBegin and
  glEnd does is not defined. It was some 40% of the unix calls of
  Anachronox's main thread, each a crossing of its own.
- Direct3D through wined3d leaves out what changes nothing, for every game.
  Setting a state of the device's primary stateblock to what it already
  holds returns at once (`dlls/wined3d/stateblock.c`, "Ignoring redundant
  call"): shaders, shader constants, the vertex declaration, the index
  buffer, the scissor rectangle and clip planes, as render states,
  transforms, textures, the viewport and the material already did. Nothing
  is then marked changed, so the next draw sends no command for it to
  wined3d's command thread: no constants uploaded again, no fixed-function
  shader looked up again after `SetVertexShader(NULL)`, no shader,
  declaration or buffer referenced and released. Direct3D 8, 9 and DirectDraw
  all set their state this way. Direct3D 9 also returns before the wined3d
  lock for those, as for render, sampler and texture stage states,
  transforms, materials and stream sources (`dlls/d3d9/device.c`), on a
  device created without `D3DCREATE_MULTITHREADED` and outside stateblock
  recording: a texture only while its stage's automatic mipmaps agree with
  it, an index buffer only while its system memory flag does, vertex shader
  constants only within the device's count. A recorded stateblock still
  records every call. A command from the command thread itself is told
  apart by the thread's ID read from the TEB, not by a call into kernel32
  for each one (`dlls/wined3d/cs.c`). The command queue's interlocked
  operations stay as they are: with FEX's TSO emulation off, Autorun's
  default, they are what orders the queue between the two threads. This is
  wined3d and d3d9 v4 in the DLL pack.
- A 32-bit program whose image is not large address aware is given addresses
  below 2 GiB only. **Large address aware** in the game's settings
  (`large-address-aware=1`) gives it those up to 4 GiB without patching the
  file; `[VA] 32-bit program: addresses up to ...` in the log says which it
  got. It adds addresses, not memory.
- The console's memory is the CPU's and the GPU's both: there is no video
  memory of its own to set aside. What a game is *told* can be set in its
  settings: **Video memory** (`video-memory=128` to `3072`, in MB) is what
  win32u's GPU in the registry (WMI's `Win32_VideoController.AdapterRAM`,
  which Doom 3 picks its texture detail by) and the WGL renderer wined3d asks
  report, 1 GB without it; **System memory** (`memory=512` to `3072`) is what
  `GlobalMemoryStatusEx` and the system information calls report as the
  machine's memory, never more of it free than really is. `[INIT] video
  memory reported to the program` and `[INIT] memory reported to the
  program` say when they are set. A DXVK game is told by DXVK options
  (`dxgi.maxDeviceMemory`, `d3d9.maxAvailableMemory`).
- AMD64 programs require the 39-bit application forwarder and remain
  experimental.
- One program at a time; one controller.
- Missing DLLs: the DLL repository carries all of Wine's `system32` and
  `syswow64`, but a game may still ask for a module Wine does not have, or one
  a newer card's DLLs bring and this one has not downloaded yet. The log names
  it (`[NXLDR]`, and Wine's `err:` lines); **Settings > System > Windows DLLs**
  brings the card up to date.

## Credits

Autorun is built from these projects; each keeps its own copyright and license.

| Project | Authors | License | Used for |
|---|---|---|---|
| [Wine](https://www.winehq.org) | The Wine project authors | LGPL-2.1-or-later | The Windows API, loader, WoW64, and the Direct3D, OpenGL and Vulkan layers; this repository is a Wine fork |
| [FEX](https://github.com/FEX-Emu/FEX) | The FEX-Emu authors | MIT | x86 and x86-64 execution, the default CPU translator: its WoW64 and ARM64EC CPU modules, with Autorun's Horizon patch (`horizon-wine/fex`) |
| [Box64](https://github.com/ptitSeb/box64) | ptitSeb and contributors | MIT | x86 and x86-64 execution through its interpreter and ARM64 dynarec, the second CPU translator and the x86-only runtime's (`horizon-wine/vendor/box64`) |
| [DXVK](https://github.com/doitsujin/dxvk) | Philip Rebohle, Joshua Ashton, Robin Kertels, Jeffrey Ellison and contributors | zlib/libpng | Direct3D over Vulkan, for programs set to `d3d=dxvk` |
| [VKD3D-Proton](https://github.com/HansKristian-Work/vkd3d-proton) | Hans-Kristian Arntzen and contributors | LGPL-2.1-or-later | Direct3D 12 over Vulkan |
| [OpenAL Soft](https://github.com/kcat/openal-soft) | Chris Robinson and contributors | LGPL-2.0-or-later | A game's **OpenAL** option, with HRTF for headphones, from the DLL repository's build |
| [DSOAL](https://github.com/kcat/dsoal) | Chris Robinson and contributors | LGPL-2.1-or-later | A 32-bit game's **DirectSound** option, from the DLL repository's build |
| [LSFG-VK](https://git.lsfg-vk.dev/lsfg-vk-archive.git) | PancakeTAS and contributors | GPL-3.0-or-later | Frame generation for Vulkan games, with the player's own Lossless Scaling |
| [libusbhsfs](https://github.com/ITotalJustice/libusbhsfs) | DarkMatterCore and contributors | ISC | USB drives as D: to H: |
| [Atmosphère](https://github.com/Atmosphere-NX/Atmosphere) and [Horizon-OC](https://github.com/Horizon-OC/Horizon-OC) | SciresM and contributors; the Horizon-OC authors | GPL-2.0 | The boot changes Quick setup installs (`horizon-wine/build-boot-bundle.sh`) |
| [Mesa](https://mesa3d.org) | The Mesa authors | MIT (mostly) | OpenGL through nvc0 and Vulkan through NVK |
| [mesa-switch](https://github.com/danfromtico/mesa-switch) | danfromtico, NaGaa95 and contributors | Mesa's licenses | The Switch port of Mesa 26 (nvc0 and NVK) that the runtime links |
| Switch ports of Mesa 20.1 and libdrm_nouveau | fincs, Subv, Jules Blok | MIT | The earlier OpenGL path, from devkitPro's packages |
| [libnx](https://github.com/switchbrew/libnx) | switchbrew, libnx authors | ISC | The Horizon system library the runtime is written against |
| [devkitPro](https://devkitpro.org) | devkitPro | Per component | devkitA64 and the Switch builds of the libraries in this table |
| [SDL2 and SDL2_ttf](https://www.libsdl.org) | Sam Lantinga and contributors | zlib | The launcher's drawing, input and text |
| [FreeType](https://freetype.org) | The FreeType Project | FTL or GPL-2.0 | Font rendering in the launcher |
| [HarfBuzz](https://harfbuzz.github.io) | HarfBuzz authors | MIT | Text shaping in the launcher |
| [libpng](http://www.libpng.org), [zlib](https://zlib.net), [bzip2](https://sourceware.org/bzip2/) | Their authors | libpng, zlib, BSD-style | Program icons and compressed data |
| [llvm-mingw](https://github.com/mstorsjo/llvm-mingw) | Martin Storsjö; LLVM and mingw-w64 authors | Apache-2.0 with LLVM exception, mingw-w64's licenses | Building Wine's and DXVK's Windows DLLs |
| [CMAA2](https://github.com/GameTechDev/CMAA2) | Intel Corporation | Apache-2.0 | The Anti-aliasing setting's CMAA2 over a game's picture, ported from `CMAA2.hlsl` to GLSL (`horizon-wine/source/gl_postfx.h`, for Vulkan compiled to `horizon-wine/source/postfx_spv.h`, license in `horizon-wine/licenses/CMAA2-Apache-2.0.txt`) |
| [XeGTAO](https://github.com/GameTechDev/XeGTAO) | Filip Strugar, Intel Corporation | MIT | The Ambient occlusion setting's order of steps and how its samples are spread and fade with distance (`horizon-wine/source/gl_ao.h`, written anew after it and the GTAO paper) |
| [FidelityFX Super Resolution 1](https://github.com/GPUOpen-Effects/FidelityFX-FSR) | Advanced Micro Devices | MIT | The Upscaling setting's FSR 1.0 (EASU and RCAS, `tools/fsr1`, whose arithmetic `tools/fshack_*.comp` have), which isrmicha brought to the launcher; EASU and RCAS also enlarge and sharpen an OpenGL game's picture (`horizon-wine/source/gl_postfx.h`) |
| [dolphin-nx](https://github.com/NaGaa95/dolphin-nx) | NaGaa95 | GPL-2.0-or-later | The launcher's look (icon grid, program menu, settings and themes) follows its launcher; Autorun's launcher is its own code |
| [Carafe](https://github.com/carafe-nx/carafe) | The Carafe authors | LGPL-2.1-or-later for its runtime overlay and Autorun patches; GPL-3.0-or-later for the thread orchestrator (`horizon-wine/source/orchestrator.c`, `orchestrator_policy.c`, `orchestrator_policy.h`, its tests `tests/orchestrator.c` and `tools/orchestrator_replay.c`) and for the settings menu's texts in fourteen languages (`horizon-wine/tools/carafe-menu-texts.json`, which the menu's catalog is built with) | The in-game settings menu, the loading and error screens and the registry overlay (`horizon-wine/source/carafe_*.c`), the thread orchestrator behind the **Thread orchestrator** setting, DirectShow and Windows Media playback through FFmpeg (`source/media_unix.c`) and runtime fixes; what was taken and what is still to come is in [carafe/integration/PORTING.md](../carafe/integration/PORTING.md) |

References that shaped the port without being part of the build:

- [Atmosphère](https://github.com/Atmosphere-NX/Atmosphere): its kernel source is
  how Autorun learns what Horizon's memory calls allow.
- [tico-dolphin](https://github.com/ticohq/tico-dolphin): JIT and exception
  handling on Horizon.
- [WineBox64 NX](https://github.com/Ibnuard/winebox64_nx) by Ibnuard: a proof
  of concept that runs x86-64 Wine itself under Box64 on Horizon. Its Box64 and
  libnx integration was reference material for the execution core; Autorun
  instead runs Wine natively on ARM64, with Box64 as the WoW64 CPU.
- [sphaira](https://github.com/NaGaa95/sphaira) by ITotalJustice and NaGaa95:
  its forwarder code is what the launcher's forwarder installer is ported from.

## More

- [Build-by-build notes](../horizon-wine/README.md)
