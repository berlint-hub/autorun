<p align="center">
  <img src="documentation/logo-image.png" alt="Autorun logo" width="220">
</p>

<h1 align="center">Autorun</h1>

<p align="center">
  Play Windows PC games on your Nintendo Switch.<br>
  <sub>Previously called Wine-NX.</sub>
</p>

Autorun is a homebrew app that runs Windows games and programs on the Switch.
It brings [Wine](https://www.winehq.org) - the layer that lets Windows software
run outside Windows - to the Switch's own operating system, and translates PC
code for the Switch's ARM processor. You bring the games: copy your own PC
copies to the SD card and start them from Autorun's library.

- **32-bit and 64-bit games.** [FEX](https://github.com/FEX-Emu/FEX) translates
  both x86 and x64 code; [Box64](https://github.com/ptitSeb/box64) is there as a
  second translator, chosen in a game's options.
- **The Switch's GPU.** OpenGL and Vulkan come from Mesa 26
  ([mesa-switch](https://github.com/danfromtico/mesa-switch)), and Direct3D 8
  to 11 run through [DXVK](https://github.com/doitsujin/dxvk), Direct3D 12
  through [VKD3D-Proton](https://github.com/HansKristian-Work/vkd3d-proton).
- **Frame generation**, Autorun's own and open, for OpenGL, Vulkan and
  Direct3D games: a game at 35 frames a second is shown at 60. Or with
  [LSFG-VK](https://git.lsfg-vk.dev/lsfg-vk-archive.git) for Vulkan and
  Direct3D games, with your own copy of Lossless Scaling.
- **The Windows DLLs games need** are downloaded and kept up to date by the app.
- **Game fixes**: the app recognises games that need extra setup on the Switch
  and offers their fix before the game starts. See
  [which games have one](https://github.com/autorunhq/autorun-game-fixes/blob/main/FIXES.md).
- **USB drives** show up in games as drives D: to H:.
- **A launcher** with artwork, per-game settings, controls and HOME menu
  shortcuts for games.

> **Autorun is experimental.** Some games run well, many start and then stop on
> something that isn't done yet. Every run writes a log that says where. A game
> compatibility list is coming.

![The Autorun launcher](documentation/launcher.jpg)

## Not a piracy or circumvention tool

Autorun runs **your own copies** of PC games. It doesn't include, download or
link to any game, and it doesn't remove or get around copy protection, DRM or
license checks.

Some games do get small changes so they can start at all, and here is why.
Autorun runs Wine inside **a single process** on the Switch: one Windows
program at a time, with everything Wine needs (its server, its registry, its
windows) inside that one homebrew app. Horizon gives a homebrew app no way to
start a second program beside itself. Many PC games start through a second
program: a launcher that checks your hardware, writes a settings file and then
starts the real game, or a store's front end that starts it and waits. On a PC
that hop is invisible. On the Switch the second program can't start next to
the first, and the game just closes. So Autorun, and its
[game fixes](https://github.com/autorunhq/autorun-game-fixes), take the hop out:

- the settings file the launcher would have written is written for it;
- the arguments the launcher would have passed are passed;
- where a game insists on handing itself over to its launcher, the runtime
  skips that one call, in memory, so the game starts directly.

Nothing else in the game is changed, and its own checks run as they always do.

There are two kinds of launcher, and only the first can be handled this way.
One starts the game and goes away: that hop is what's taken out above. The
other has to **keep running beside the game** for as long as it plays: a
store's client such as Steam, the EA app or Ubisoft Connect, which the game
keeps asking whether you own it, and where its overlay and cloud saves come
from. Autorun can't leave a process running like that: there is only the
game's. A game that needs one doesn't start on Autorun as it is, and Autorun
doesn't fake the store's answer. Some players set up their original copy to
start without its client; Autorun doesn't include, link to or support a tool
for that, and doing it is their own decision and responsibility, only ever for
a copy they bought. Games with online sign-in or anti-cheat are out of reach
the same way.

> **No support for pirated, cracked or modified games.** Issues, forum threads
> and logs that come from them are closed without an answer, and links to them
> removed. Autorun and its fixes are made and tested for legitimate,
> unmodified copies.

> **No support for third-party bundles.** Downloads that ship a game already
> packed with Autorun as its environment ("ready to play" packs of a game,
> Autorun and its settings in one archive) aren't made by this project, and we
> don't support or endorse them. They usually carry a game shared without its
> publisher's permission, and often an old or modified Autorun. Get Autorun only
> from its [releases](https://github.com/berlint-hub/autorun/releases), and put
> your own copy of the game on the card yourself.

## What you need

- A Nintendo Switch with custom firmware (Atmosphère) that can run homebrew.
- A microSD card with room for Autorun, its Windows DLLs (about 200 MB to
  download) and your games.
- Your games, as installed PC folders.

## Installing

1. Download `autorun.zip` from the latest
   [release](https://github.com/berlint-hub/autorun/releases/latest) of this
   repository, the one its updater follows.
2. Unzip it to the **root** of your SD card. Everything goes into
   `switch/wine`.
3. Start **Autorun** from the Homebrew Menu. **Quick setup** runs the first
   time:
   - puts Autorun on the HOME menu, so games get the console's full memory;
   - downloads the Windows DLLs from this fork's
     [autorun-horizon-dlls](https://github.com/berlint-hub/autorun-horizon-dlls),
     whose modules match this runtime (**Settings -> System -> Windows DLLs**,
     Source, switches to
     [Autorun's](https://github.com/autorunhq/autorun-horizon-dlls));
   - installs the boot changes some games need: a Mesosphere build that lets a
     game run at low memory addresses, with the stock loader or
     [Horizon-OC](https://github.com/Horizon-OC/Horizon-OC)'s for overclocking.
     They are built from Atmosphère 1.12.3 (firmware up to 23.6.0), and Quick
     setup installs them only while that version is running: update
     Atmosphère first if it says the version does not match.

   **Settings -> System -> Quick setup** runs it again.

Without a network, download that repository (Code, Download ZIP) and unzip its
`switch` folder to the root of the SD card too.

### Updating

**Settings -> System -> Check for update** installs a newer release; your
games, settings and artwork stay. Every push to `main` releases its build as
`autorun-<run>-<commit>` (the build workflow), so the console updates itself
from this repository without the archive going through a computer: both
runtime and its symbol file are replaced, and at the
first start after it the launcher downloads the Windows DLLs that changed in
the DLL repository it follows (**Settings -> System -> Windows DLLs**, Source)
without asking; a game started meanwhile waits for them. A release of the
build the card already runs is not offered.

An update from a release up to `autorun-232` stopped on the symbol file that
runtime keeps open, and Autorun then says **Recovery failed** at every start.
The card still holds the build it had: open `switch/wine/updates/previous.nro`
from the Homebrew Menu, which finishes the recovery, or delete the
`switch/wine/updates` folder on a computer. The update from there to a later
release goes through. **Settings -> System -> Windows DLLs**
downloads only the DLLs that changed, and **Verify files** checks the card's
copies.

## Adding games

1. Copy the game's folder into `switch/wine/drive_c` on the SD card (that
   folder is the game's `C:` drive), or onto a USB drive.
2. In Autorun, press **+** -> **Add game** and choose the game's `.exe`.
   A shortcut (`.lnk`) or a batch file (`.bat`, `.cmd`) kept with the game's
   files can be chosen instead: the program it starts is added, with the
   arguments it gives it. **+ -> Run a program once** takes one the same
   way, and starts its program with those arguments.
3. Press **A** to play.

Adding a game gives it DXVK, which draws Direct3D through the Switch's Vulkan
driver. To keep new games on Wine's own Direct3D, turn off **Settings -> Give a
new game DXVK**.

Before the first program on a card, Autorun sets up the Windows components a
PC's Windows installation would have registered, such as DirectShow and the MP3
decoder that game movies and music play through. It runs by itself, once.

## Using the launcher

| Button | What it does |
|---|---|
| **A** | Play the selected game |
| **Y** | The game's options |
| **L / R** | Switch between Home (recently played) and the Library |
| **−** | Settings (on Home), filter and sort (in the Library) |
| **+** | Add a game, run a program once without adding it (a setup, a patch), or exit Autorun |

The touchscreen works everywhere too.

**A game's options (Y)**:
- mark it as a favorite or hide it, change its title, give it command-line
  arguments, and download its artwork;
- make a HOME menu shortcut that starts it directly;
- pick its audio profile (headphones with crossfeed, the handheld's speakers,
  automatic by the output, or neutral), also from the settings menu while it
  runs, heard at once;
- pick which OpenAL its sound goes through: its own, or in its place the
  OpenAL Soft the Windows DLLs carry, which often takes much less CPU, for 32-bit and 64-bit games, with sounds placed for
  headphones (HRTF) or without;
- give an older 32-bit game back its DirectSound 3D sound and EAX, through
  [DSOAL](https://github.com/kcat/dsoal), with or without HRTF;
- pick how its graphics are drawn (Wine's Direct3D or DXVK), how a picture
  smaller than the screen is enlarged (FSR 1.0, for OpenGL, Vulkan and Direct3D
  games, or whole-pixel steps for pixel art) and what it fills of the screen (a
  4:3 game at 640 x 480 all of it, with **Picture of another mode** on
  Stretched), a wider view for an old OpenGL game that only knows 4:3
  (**Widescreen 16:9**), anti-aliasing over an OpenGL, Vulkan or Direct3D game's picture
  (FXAA, with its quality preset, or CMAA2, with its edge threshold, colour edge
  detection and extra sharpening), soft shadows in corners that old games do not draw
  (**Ambient occlusion**), a glow round lamps, neon signs and fire (**Bloom**, in
  three strengths), haze over what is far away in old OpenGL games (**Distance fog**),
  relief for what textures only paint (**Bump mapping**),
  details that stand out more (**Clarity**), echoes of what moves as on the PlayStation 2
  (**Trails**), FSR's sharpening, for what is near alone if you like, a render resolution forced on a
  game whatever its own menu says (640 x 360 up to 1024 x 576, enlarged again,
  best by FSR 1.0: fewer pixels to draw), for an OpenGL game and, through its
  swapchain, a Direct3D one on DXVK or VKD3D,
  anisotropic filtering forced up to 16x and the drivers' texture filtering
  optimization turned off for the highest quality, **Scanlines** as an old CRT
  monitor had them, **Film grain** and a **Vignette**, each in three strengths,
  **Rounded corners** like an old monitor's, and **Frame generation**. They stand under **Graphics**, in **Display**,
  **Post-processing** and **Frame generation**; the settings menu over a running
  game has the last two as pages of its **Graphics** tab;
- pick the CPU translator (FEX or Box64), and give it its own controls;
- pick its language. Games start in the console's language; one that has no
  files for it may want English, an old Japanese game needs Japanese, and an
  old Czech, Polish or Russian one its own language too, which the list has
  beside the console's (Czech, Slovak, Polish, Hungarian, Ukrainian, Greek,
  Turkish);
- **Run another program** from the game's folder, such as its configuration
  tool or its setup (see below);
- **Edit a text file** of the game's, such as an `.ini` or a `.cfg` (see below).

**Settings (−)**: show hidden games, the controls every game uses by default,
a [SteamGridDB](https://www.steamgriddb.com) API key for artwork, returning to
Autorun when a game ends, updates, the Windows DLLs, and the credits.

### A game's other programs and its text files

Many games keep a configuration tool beside their `.exe`, where the resolution
and other settings their own menu lacks are, and keep those settings in text
files. Two rows under **General** in a game's options open the game's folder:

- **Run another program** lists its programs (and folders, and **Up one
  folder** for one beside it). The one you choose starts at once with its own
  settings and stays out of the library, as **+ -> Run a program once** does;
  the game's own entry is unchanged. A .NET configurator needs Wine Mono (see
  below).
- **Edit a text file** lists its `.ini`, `.cfg`, `.txt`, `.xml`, `.json` and
  other text files. A file opens one line to a row, and a setting of an `.ini`
  shows its name and its value. **A** changes the value, or the whole of any
  other line, with the keyboard; **Y** changes the whole line, adds a line
  above or below, or removes it. **B** leaves, and asks whether to save what
  changed. The file is written back as it was, in its encoding (UTF-8,
  UTF-16, or the Windows code page) and with its line ends, but for the lines
  you changed, and only once it has been written whole beside the old one.
  A line longer than the keyboard's 500 characters cannot be changed here.
  **Y**, **Change the file with AI** has a model change the file for you (see
  below).

### AI help with settings and controls

A chat model can tune a game's settings file for the console and map its keys
to the controller. It needs an API key, in **Settings**, **AI API key**:

- one from [openrouter.ai](https://openrouter.ai), which has free models and
  sells credit for others, Claude among them;
- or one from [platform.claude.com](https://platform.claude.com) (`sk-ant-…`)
  for Claude directly. It is paid by use, apart from a claude.ai subscription.

The key can also be written into `sdmc:/switch/wine/launcher.txt` as
`ai-key=…`, while the launcher is not running. **AI model** is **Automatic**
(the larger free models on OpenRouter, one after another until one answers; on
Claude's own key, Claude Opus), one of two Claude models, or any other by its
name. **AI language** is what it explains its changes in, such as Czech.
`ai-url=` in `launcher.txt` asks another service that speaks OpenAI's chat
completions.

- **Edit a text file**, a file, **Y**, **Change the file with AI**: choose more
  FPS, a balance or a better picture, or write what you want in any language.
- **Controls**, **Map the controls with AI**, from what the model knows of the
  game or from the settings file with its keys, with the hotbar if you like.

Either way you see every change before **A** applies it. The file as it was
stays beside it (`.before-ai`), and the same menus put it, or the controls,
back. What goes to the service is the game's name, what you ask, and the file
(up to 128 KB; lines with a password, a CD key, a token or an e-mail are left
out) or the controls. A free model may keep what it is sent; its answers can be
wrong, so look the changes over.

### Sending a game's logs to Claude

**Send the logs to Claude**, under **Diagnostics** in a game's options, puts the
logs of the game's last run into a private GitHub repository of yours, where
Claude (or anyone you give access) can read them. Nobody is told by itself: say
that they are there. It needs two things, once:

1. A **private** repository on GitHub, empty or not, and its name in
   **Settings**, **System**, **Log repository**, as `owner/name`.
2. A token for it in **Log token**: on GitHub **Settings**, **Developer
   settings**, **Personal access tokens**, **Fine-grained tokens**, **Generate new
   token**. Under **Repository access** choose **Only select repositories** and
   that one repository, and under **Permissions** give **Contents** the access
   **Read and write**. It is long to type, so it can be written into
   `sdmc:/switch/wine/launcher.txt` instead, while the launcher is not running:

   ```
   log-repo=owner/name
   log-token=github_pat_...
   ```

You see the list of files before anything goes, and can add a few words on what
happened. What goes, compressed, is the log of the game's last run, the
profiler's blocks, the trace and the program's own output when they are from the
same run, the game's settings, arguments and controls, and Autorun's
`settings.json` and `keys.txt`. Of a file above 64 MB the first 8 and the last
56 MB go. The keys of `launcher.txt`, and whatever looks like a key of GitHub,
OpenRouter or Anthropic, are starred out, and `launcher.txt` itself never goes.
Autorun asks GitHub first whether the repository is private and sends nothing if
it is not. The token is kept unencrypted on the card, like the other keys: keep
it to that one repository, and delete it on GitHub if the card gets lost.

Each time makes a folder of its own, `logs/<game>/<date>_<time>`, in UTC;
`about.txt` in it is written last, so where it stands everything arrived.

**Settings**, **System**, **Logs on the card** lists the files of
`sdmc:/switch/wine/logs`, newest first, with their sizes: **A** deletes the one
in focus, and **Delete all**, at the end, all of them, each after asking.
`autorun_runtime.log` is not listed: the launcher is writing it.

### Carafe's builds of DXVK and FEX

Two downloads come from this repository's own releases instead of the projects
that make them: DXVK and FEX with [Carafe](https://github.com/carafe-nx/carafe)'s
patches. Both are in a game's options and neither is on by default.

- **Graphics, DXVK version, DXVK Carafe** lists the releases and installs the
  one you pick, as the other DXVK sources do. **DXVK options** then also shows
  what only this build reads (background pipeline compilation, the Direct3D 9
  front end and effect threads, the frame limiter's methods).
- **Emulation, FEX build, Carafe** does the same for FEX, for 32-bit
  and 64-bit games set to FEX. **FEX options** then also shows what only this
  build reads. 64-bit games have it from version `2612-3` on (**Experimental**
  from `2612-8`), and only those versions are listed for them. Choosing **Autorun** again, or pressing the
  reset button on the row, goes back.

They are built by the `carafe dlls` workflow from `carafe/dlls`; a fork that
builds its own has to name itself in `WINE_NX_CARAFE_DLLS_REPO`
(`horizon-wine/source/dxvk_releases.h`).

### Carafe's thread placement

Two more switches under **Emulation** in a game's options come from Carafe, and
both are off until you turn them on:

- **Thread orchestrator** watches how busy each core is. When one core is over
  85% busy it gives the busiest thread a core to itself and spreads the other
  busy threads by their load; the rest of the time Autorun's own balancer
  places threads, as it does with the switch off.
- **Lock wait boost** lets a game thread that waits for one of the runtime's
  locks wait one priority higher.

Both are for games that are short of CPU, and they change nothing in games that
are not. In Doom 3 at 60 frames a second the busiest core was about 28% busy,
78% at most, so the orchestrator would only watch, and the main thread spent
0.06% of its time waiting for the runtime's locks, about 180 waits of about 30
microseconds every ten seconds, which leaves the boost nothing to win. Try them
in a game whose `[CORES]` lines show a core near 100%, or whose `[WAITS]` lines
show a game thread waiting for locks (`lock`) a noticeable share of its time,
and compare. The log says what the orchestrator did in lines that start with
`[ORCHESTRATOR]`.

### Carafe's shared server threads

Every thread of a game has a second thread behind it that answers its requests
to Wine's server, and both count against the number of threads the console
gives an application. **Emulation, Shared server threads** in a game's options
lets the game's threads share a few of those instead, which is Carafe's server
thread pool. It is off until you turn it on, and it works only with
**Synchronization** set to **Horizon**; the row is greyed out otherwise. It is
meant for games that start many threads. It has not been tried on a console in
this fork yet.

The log says which is in use in the line `[SYNC] server threads: ...`. The
`[BUDGET]` line, written about every 30 seconds, has the pool in its `pool=` field:
its threads, how many of them are idle and how many are waiting inside a
request.

### The settings menu in the console's language

The settings menu over a running game follows the console's language. Its
settings, values and pages used to be English only; they now carry Carafe's
texts in Russian, Simplified and Traditional Chinese, Japanese, Korean,
French, Canadian French, German, Italian, Spanish, Latin American Spanish,
Dutch, Portuguese and Brazilian Portuguese, for the settings both menus have:
91 of the 150, with their values. What only Autorun has stays English there
(among it 26 DXVK and 10 FEX options), and English itself reads as before. A
console set to any other language gets English. The launcher is English only.

The menu also has the rows that came with Carafe's parts: **DXVK build** offers
**DXVK Carafe**, **FEX build** chooses between Autorun's and Carafe's, and
**Shared server threads**, **Thread orchestrator** and **Lock wait boost** are
there as in a game's options. An option of DXVK or FEX is listed only while the
build chosen in the menu reads it. None of this has been seen on a console yet.

### Frame generation

**Frame generation** in a game's **Frame generation** options makes frames
between the game's own, from the motion between them, so that a slower game
moves as smoothly as the screen can show it. It is Autorun's own, needs no
other file, and is the same for OpenGL, Vulkan and Direct3D games. It is off
until you turn it on:

- **Adaptive** makes frames while the game is slower than the screen, below
  about 56 frames a second, and until it has kept up for some seconds. A game at
  35 is then shown at 60, each refresh of the screen with a picture of its own
  moment. A game that keeps up with the screen is shown as it is. That moment is
  the one the game drew, not when its frame was done: Adaptive knows when the
  game began each of them and sees in the pictures how far things went, so motion
  is even where the frames are not. It is for games whose world moves in steps of
  its own too, 62 a second in Doom 3, Prey and Quake 4 at any frame rate.
- **2x, locked (30 to 60)** holds the game to 30 frames a second all the time
  and makes one between each two. It is the most even picture, for a game that
  can always do 30.

**Motion blur** (Off, Light, Medium or Strong; off until you turn it on) blurs
what moves along its motion, as a camera does, in the game's own frames and the
made ones alike, and so hides uneven steps. Light is as if each picture were
taken over half of a refresh of the screen, Medium over all of it, Strong over
two. What stays where it is on the screen stays sharp: text, the speedometer,
the car you follow or your weapon. It works with Frame generation on or off, but
not with LSFG-VK. Without it no frames are made, but the GPU still has to look
for the motion, some milliseconds a frame, and the game is held to the screen's
rate. The settings menu changes it at once; a Vulkan or Direct3D game must have
started with one of the two on.

**Use the game's depth buffer** (off until you turn it on) lets both of them know
how far away everything in the picture is, which the game knows as it draws. The
camera's own motion is worked out from it, so walls, edges and what is small and
near are sharper in the made frames as you turn and drive. It gives no more frames
a second and costs the GPU a little. It works in OpenGL (Zink and nvc0), Vulkan and
Direct3D games; one that clears its depth before the frame is shown, draws it with
MSAA or without depth goes on as it does without. The `[FRAMEGEN]` lines in the log
say which buffer it is, or why there is none. Turn it on before the game starts;
then the settings menu switches it at once, to compare.

If the picture flickers or tears with it, the settings menu in the game has the rest,
much as ReShade does. **Depth buffer: show it** puts the depth on the screen (near is
black, far is white, dark blue if there is none), or the picture in green where the
depth is used and in red where it is not, with a line at the bottom that says which
buffer it is. The rows after it choose another buffer, turn it upside down or
reverse it, and set logarithmic or linear values and the far plane. Leave them on
Automatic if the depth looks right.

The picture is up to one of the game's frames later while frames are made, and
the GPU works more: at 1280x720 one to two milliseconds for each of the game's
frames and about half a one for each picture, and at 960x540 half as much for a
frame. A game that keeps the GPU busy already gets a few
frames less of its own done. With the DXVK HUD on, the screen's top right corner
shows the game's own rate and the one shown, `35/60 FPS`. The settings menu
changes it while the game runs: an OpenGL game at once, with either OpenGL
driver, a Vulkan or Direct3D game if it was on when the game started.
`[FRAMEGEN]` lines in the game's log say what it did and what it really took of
the GPU. An OpenGL game whose frames
cannot go this way (those lines say why) gets the simpler one that OpenGL games
had before, which holds it to 30 and shows it at 60.

LSFG-VK doubles the frame rate of Vulkan games (DXVK and VKD3D-Proton count) by
drawing a frame between each two the game draws. It needs Lossless Scaling's
`Lossless.dll`, which Autorun does not include: copy it from your own
installation to `switch/wine/lsfg/Lossless.dll`, then turn on **LSFG-VK (2x)** in
the game's **Frame generation** options. With both on, LSFG-VK makes a Vulkan or
Direct3D game's frames.

### Ambient occlusion

**Ambient occlusion** (Off, Low, Medium, High or Ultra; off until you turn it on) puts soft
shadows in corners, under things and where they meet, which older games do not draw
themselves. It works from the game's depth buffer (GTAO), in OpenGL (Zink and nvc0),
Vulkan and Direct3D games. Medium has finer shadows than Low. High works them out in
three quarters of the picture's width and height instead of half, Ultra in all of it:
sharper at edges and on small things, and steadier as the view moves, for some two and four times what Medium costs the
GPU (2.3 ms a frame in one game); the log says how much it is. Leave it off for a game
that keeps the GPU busy already.

An old OpenGL game gets it before its own status bar and menus, which stay clean.
Over the finished picture of the others it can show through smoke, glass and what lies
over the game's world. A game that clears its depth before the frame is shown, or a
Direct3D one with MSAA, goes on without.

Turn it on before the game starts; then the settings menu switches it at once, to
compare. **Ambient occlusion: show it** in that menu puts the shadows alone on the
screen, or how far away things are (near is black, far is white). If that is not what
a Vulkan or Direct3D game shows, the **Depth buffer** rows below it choose another
buffer, turn it upside down or reverse it, for ambient occlusion as for frame
generation. An old OpenGL game needs none of them: its window has one depth buffer and
the game itself says what is in it, so they change nothing there.

### Bloom

**Bloom** (Off, Light, Medium or Strong; off until you turn it on) lets lamps, neon
signs, fire and explosions shine onto what is round them, which games before 2004 or
so do not draw themselves. Black stays black. The more of the picture is bright the
less of it there is, so that a day does not turn to fog. It suits dark old games best;
leave it off for one with a bloom of its own.

It works in OpenGL, Vulkan and Direct3D games, and the settings menu switches it at
once. An old OpenGL game that was started with it on gets it before its own status bar
and menus, which stay clean; turned on later, and in all other games, white text can
shine a little too.

### Bump mapping

**Bump mapping** (Off, Light, Medium or Strong; off until you turn it on) gives stone
walls, roads, wood and metal the relief that old games only paint on their textures.
What is bright is taken to stand out from what is dark, and light falls on it from the
upper left. Where the game's depth buffer is found, the edges of things and what is far
away are left out. Leave it off for a game with bump maps of its own (Doom 3, Prey).

It works in OpenGL, Vulkan and Direct3D games, and the settings menu switches it at
once. An old OpenGL game that was started with it on gets it before its own status bar
and menus, which stay clean; in all other games texts get a fine shadow too. A Vulkan or
Direct3D game's depth buffer is only followed if it was started with Bump mapping,
Ambient occlusion or Sharpen what is near on.

### Clarity

**Clarity** (Off, Light, Medium or Strong; off until you turn it on) lets stones, faces,
wood and metal stand out from what is round them, while bright and dark places stay as
they are. It gives flat and hazy games some depth, and unlike sharpening it does not make
edges harder. It works in OpenGL, Vulkan and Direct3D games, and the settings menu
switches it at once.

### FSR's sharpness

With Upscaling on FSR 1.0 the settings menu changes **FSR sharpness** at once.
**Sharpen what is near** (off until you turn it on) lets it fade with distance, so that
far trees, fences and textures flicker less. It goes by the game's depth buffer; where
none is found all is sharpened as before. A Vulkan or Direct3D game must have been
started with it, Bump mapping or Ambient occlusion on.

### Games that wait for the GPU

Some old OpenGL games stop in each frame until the graphics card has finished, as
Warcraft III does, and the processor stands still for that long. **Do not wait for the
GPU** in the game's settings (Graphics; also in the settings menu, at once) lets them go
on, so that both work side by side. What you press can reach the screen a little later.
It is off until you turn it on, changes nothing for a game that does not wait, and is to
be turned off again should the picture show errors.

### Distance fog

**Distance fog** (Off, Light, Medium or Strong; off until you turn it on) lays haze over
what is far away in an old OpenGL game, Quake's and its kin, so that large places look
large and coarse textures there show less. Its colour comes from the scene: a dark hall
stays dark. The sky has none, nor do the status bar and menus. It is a look alone, the
game draws no less for it. Leave it off for a game with fog of its own.

The settings menu switches it at once in a game that was started with it, Bump mapping,
Bloom or Ambient occlusion on. In another one it waits for a restart, as Ambient occlusion does:
the menu says so and has a button for it. Vulkan and Direct3D games, and OpenGL games that do not say
through what they are seen, are left as they are.

### FPSLocker

With SaltyNX and FPSLocker's overlay installed, a game Autorun runs as an
application (from its forwarder, or from the homebrew menu opened over a game)
shows its frame rate in FPSLocker, and the limit set there holds the game to
it, from the next start too once FPSLocker saved it. With FPSLocker's display
sync on, the screen's refresh rate follows the limit (40 Hz for 40 FPS, for
example; 30 FPS stays at 60 Hz and shows every frame twice) from the game's
start, and Autorun puts the screen back to 60 Hz when the game ends. These are
the builds of
[SaltyNX](https://github.com/berlint-hub/SaltyNX/tree/arena%2Fe0ad6872-saltynx)
and [FPSLocker](https://github.com/berlint-hub/FPSLocker/tree/arena%2F369175f0-fpslocker)
that NetherSX2_nx uses. Started from the album, Autorun is not an application
and FPSLocker does not follow it. `[FPSLOCKER]` lines in the game's log show
what Autorun found; `"fpslocker": false` in `config/settings.json` turns it off.

### Automatic refresh rate

**Automatic refresh rate** in a game's Display options (and in the settings
menu while it runs) lets the screen's refresh rate follow the game in handheld
mode, in steps of 5 Hz: from 45 Hz on an OLED (40 Hz on the other models) to
60 Hz. A game at 50 frames a second is then shown at 50 Hz, every frame for one
refresh, without the jumps it has at 60 Hz. The rate goes down about a second
after the game slows, and up again a few seconds after it has room for more:
seldom, as the screen is a little darker at a lower rate. A step up the game
does not keep up with is undone and not tried again for a while. A game slower
than the lowest rate gets the lowest, except one at 30 frames a second, which
stays at 60 Hz and shows each frame twice.

It goes through SaltyNX as FPSLocker's display sync does, so it needs Autorun
started as an application (a game's HOME menu shortcut). With a target set in
FPSLocker, FPSLocker's display sync decides the rate instead; docked and with
frame generation on it stands aside, and the screen goes back to 60 Hz.
`[FPSLOCKER] automatic refresh rate` lines in the game's log say each change
and why. It is off until you turn it on.

### .NET programs (Wine Mono)

A program written for .NET, as many games' configurators are, needs Wine Mono,
which Autorun does not include. Download `wine-mono-11.3.0-x86.tar.xz` from
[Wine Mono's releases](https://github.com/wine-mono/wine-mono/releases/tag/wine-mono-11.3.0),
unpack it, and copy the folder `wine-mono-11.3.0` (with `bin`, `etc`, `lib` and
`support` in it) to `switch/wine/share/wine/mono/`, so that
`switch/wine/share/wine/mono/wine-mono-11.3.0/bin/libmono-2.0-x86.dll` exists.
A `[MONO]` line in a program's log says whether Autorun sees it. .NET programs
run slowly: their code is compiled as they run, and that code is x86.

## Playing

Out of the box the controller works as a mouse and keyboard:

| Control | Sends |
|---|---|
| Right stick, or a finger on the screen | Moves the mouse pointer |
| **A** / **B** | Left / right mouse button |
| D-pad | Arrow keys |
| Left stick | W A S D |
| **ZL**, **ZR** | Arrow down, arrow up |
| **+** | Esc |
| **X**, **Y** | Space, F |
| **L**, **R** | Tab, Shift |

Two fingers on the screen scroll the wheel vertically; a USB mouse connected
to the dock moves the cursor and sends left, right, middle, and wheel events
when no finger is on the screen.

**Keyboard / mouse preset** in the same Controls menu sets every button at
once for a kind of game, with the mouse buttons on the triggers:

| Control | First-person shooter | Action RPG | Point-and-click / strategy |
|---|---|---|---|
| Left stick | W A S D | W A S D | Mouse pointer |
| Right stick | Mouse | Mouse | Wheel, arrows left / right |
| **ZR** / **ZL** | Left / right click | Left / right click | Left / right click |
| **A** / **B** | Space / Ctrl | E / Space | Left / right click |
| **X** / **Y** | R / E | R / Tab | Space / I |
| **L** / **R** | Wheel up / down | Ctrl / Shift | Shift / Ctrl |
| Stick clicks | Shift / F | Shift / Q | Middle click / Tab |
| **+** / **-** | Esc / Tab | Esc / Tab | Esc / Tab |
| D-pad | 1 2 3 4 | I, M, F9, F5 | Arrow keys |

**Autorun default** there brings back the table above.

**Input mode** switches between the controller and keyboard and mouse, also
from the settings menu (**L3** and **R3**: both sticks clicked at once) while a game
runs. A game that looks for a controller only as it starts finds none in
keyboard and mouse mode; **Gamepad always connected**, set before it starts,
shows it an idle one, so that the switch works there too.

Every button can be changed: **Settings -> Game defaults -> Controls** for all
games, or a game's options (**Y**) -> **Controls** for that game alone. Each
stick, the d-pad and the touchscreen can move the mouse or send the arrow keys
or W A S D, and a key it sends can **Repeat** while held, as a keyboard's
does (Y in the mapping dialog), for a game that scrolls with the arrow keys.
Games with controller support see an Xbox 360 controller, through
XInput or DirectInput (**Controller face buttons** switches between Xbox
positions and Nintendo A/B/X/Y labels), and **Picture of another mode**
controls how non-native display modes fill the screen (**Whole**, **Edges
cropped**, **Stretched**, or **Own size**), in OpenGL, Vulkan and Direct3D
games alike, with a finger landing on what it sees in each. **Upscaling** says
how the picture is enlarged there. **Touch magnifier**, off unless
turned on, shows the screen around a finger held still, enlarged, with a
crosshair where the release clicks, for controls smaller than a fingertip; it
draws on a Vulkan swapchain (DXVK, VKD3D), so a game drawn through OpenGL has
it with frame generation on, and keeps the plain touch otherwise.

**Shortcuts** in the same Controls menu make two buttons together type keys,
in either input mode: **−** or **+** with another button, eight of them a
game, such as **− + X** for F5 to quick-save and **− + D-pad right** for F9 to
load, or a D-pad direction pressed twice. The game does not see a shortcut's
buttons, and **−** or **+** pressed alone still reaches it, a moment later.
The runtime's own combinations below cannot be shortcuts. In a running game
the settings menu (**L3** and **R3** at once) sets them too: in
its **Controls** tab, **X** opens **Shortcuts and vibration**, where a slot
takes its buttons and then its keys, at once, with the vibration buttons.

**Stick pointer** in the same Controls menu is how a stick moves the mouse
pointer, or the view of a game played with the mouse. **Smooth**, the default,
is fine near the centre, gathers speed softly, stops with the stick, and goes
faster while the stick is held at full tilt. **Direct** always goes at the
speed of the tilt, on the curve **Mouse acceleration** chooses. **Mouse speed**
scales both. All but the acceleration can be changed in a running game too, in
the settings menu's **Controls** tab.

**Hotbar** in the same Controls menu is for a game with more keys than the
controller has buttons, a cross hotbar as console MMOs have. While you hold
**ZL** or **ZR**, the D-pad and **A**, **B**, **X** and **Y** are eight keys
of its own each; holding one and then the other gives another eight, 32 in
all. It is off until turned on, in **ZL and ZR** or **L and R**:

- **Hotbar keys** fills it, on a screen with every place as the hotbar has it:
  **A** gives one a key, a combination (Ctrl + 1), a mouse button or a wheel
  turn, **Y** a name of its own, "Potion" instead of F5, and **X** empties it.
- **Show the hotbar**: its keys, over the bottom of the game, only **While
  held**, **Always** or **Never**. The game goes on under it, and it stays off
  the screen while the on-screen keyboard, a panel or the settings menu is up.
  **Hotbar opacity** lets the game show through it.
- A trigger with nothing set for it stays the game's: with keys only on **ZL**,
  **ZR** still fires. A trigger of the hotbar tapped alone reaches the game too.

In a running game it is on the same page as the shortcuts, under **X** in the
settings menu's **Controls** tab; names are given in the launcher.

**Vibration** in the same Controls menu makes the controller vibrate while a
button is held: up to four buttons (**Vibration 1** to **4**), each with its
own type, a pulse, a low-frequency rumble or a higher-frequency one. Of
several held, the one pressed last plays.

**Click both sticks at once (L3 + R3)** to open the settings menu over a game,
and again to close it. One stick held and the other clicked later does not open
it, as a game may use the two so. **Settings menu opacity** in the Controls menu
(**Menu opacity** in the settings menu's **System** tab) says how much of the
game it covers.

**Hold + and − together for a second** to close a game, with neither **L** nor
**R** held.

**Minus + B** opens the on-screen keyboard over the game (it
also opens by itself when a text field is selected; **Settings -> On-screen
keyboard** turns that off). **On-screen keyboard opacity** in the Controls
menu lets the game show through it, also while the game runs. The keyboard
works like a physical one with F1–F12 on the top row, key repeat, sticky or held Shift, and multi-touch chord input:

| On the keyboard | Does |
|---|---|
| D-pad, left stick | Move between keys |
| **A**, or a finger on a key | Holds the key while pressed |
| **B** | Backspace |
| **Y** / **X** | Space / Shift |
| **L**, **R** | Cursor left, right |
| **+** | Enter |
| **ZL**, **ZR** | Keyboard to the top, back to the bottom |
| **−** | Close it |

**Minus + A** shows the **Controls** panel over the program (what each button
and stick sends under the active profile). **Minus + Y** shows the **Tasks**
panel over the program (running threads, core shares, memory, SD card rate,
and FPS, refreshed every second). While the keyboard or either panel is open,
the game gets no controller input.

## If something goes wrong

Every run leaves its logs in `switch/wine/logs` on the SD card:

- `autorun_runtime.log` - the last run, whatever it was.
- `NAME.log` - the last run of that game, kept per game. A run with verbose
  traces or the profiler on gets its own file, such as `NAME_verbose.log`, so it
  doesn't replace the plain one.
- `stdout.txt`, `stderr.txt` and `stdin.txt` - the program's standard output,
  error and input.

When reporting a problem, include the game's log and say what you saw. **Verbose traces** in the game's options gives more
detail, at some speed cost.

## Limits

- Speed: demanding 3D games are limited by translating the game's code on the
  fly, more than by the graphics chip.
- Memory: games share the Switch's 4 GB with the system; big games can run out.
- One program at a time, one controller. Wine runs as a single process, so a
  game that starts through a launcher needs a fix to skip it, and one that
  needs another program running beside it (a store's client, anti-cheat)
  doesn't run.
- A game may need Windows files the card doesn't have yet; the log names them.

## For developers

```sh
sh build.sh
```

builds Autorun in the [switch-dev](https://github.com/autorunhq/switch-dev)
Docker image and writes the SD card archive to
`horizon-wine/build-autorun/autorun-NNN.zip`. It runs on Linux (x86-64 or
ARM64), as GitHub Actions does, and needs Docker, git, Python 3, make, curl and
bison. `sh build.sh --help` lists the options. How
Autorun works, its tests and its file layout are in
[documentation/technical.md](documentation/technical.md).

## Credits

Autorun is built from these projects; each keeps its own copyright and license.

| Project | License | Used for |
|---|---|---|
| [Wine](https://www.winehq.org) | LGPL-2.1-or-later | The Windows API, loader and graphics layers; this repository is a Wine fork |
| [FEX](https://github.com/FEX-Emu/FEX) | MIT | Running 32-bit and 64-bit x86 code |
| [Box64](https://github.com/ptitSeb/box64) (ptitSeb and contributors) | MIT | Running 32-bit x86 code |
| [DXVK](https://github.com/doitsujin/dxvk) | zlib/libpng | Direct3D 8 to 11 over Vulkan |
| [VKD3D-Proton](https://github.com/HansKristian-Work/vkd3d-proton) | LGPL-2.1-or-later | Direct3D 12 over Vulkan |
| [Mesa](https://mesa3d.org) and [mesa-switch](https://github.com/danfromtico/mesa-switch) | MIT (mostly) | OpenGL and Vulkan on the Switch's GPU |
| [LSFG-VK](https://git.lsfg-vk.dev/lsfg-vk-archive.git) | GPL-3.0-or-later | Frame generation |
| [OpenAL Soft](https://github.com/kcat/openal-soft) | LGPL-2.0-or-later | A game's OpenAL option, with HRTF for headphones |
| [DSOAL](https://github.com/kcat/dsoal) | LGPL-2.1-or-later | A game's DirectSound option: 3D sound and EAX |
| [Carafe](https://github.com/carafe-nx/carafe) | LGPL-2.1-or-later (runtime overlay and Autorun patches); GPL-3.0-or-later (the thread orchestrator, `horizon-wine/source/orchestrator*.c`, and the settings menu's texts in fourteen languages, `horizon-wine/tools/carafe-menu-texts.json`) | The in-game settings menu, the loading and error screens, the registry overlay, video playback through FFmpeg, the thread orchestrator and runtime fixes; see [carafe/integration/PORTING.md](carafe/integration/PORTING.md) |
| [libusbhsfs](https://github.com/ITotalJustice/libusbhsfs) | ISC | USB drives |
| [Atmosphère](https://github.com/Atmosphere-NX/Atmosphere) and [Horizon-OC](https://github.com/Horizon-OC/Horizon-OC) | GPL-2.0 | The boot changes Quick setup installs |
| [libnx](https://github.com/switchbrew/libnx) and [devkitPro](https://devkitpro.org) | ISC, per component | The Switch system library and toolchain |
| [SDL2, SDL2_ttf](https://www.libsdl.org), [FreeType](https://freetype.org), [HarfBuzz](https://harfbuzz.github.io), [libpng](http://www.libpng.org), [zlib](https://zlib.net) | zlib, FTL, MIT, libpng | The launcher |
| [dolphin-nx](https://github.com/NaGaa95/dolphin-nx) (NaGaa95) | GPL-2.0-or-later | The look of the launcher, which is Autorun's own code |

The full list, with authors and the projects used as reference, is in
[documentation/technical.md](documentation/technical.md#credits).
