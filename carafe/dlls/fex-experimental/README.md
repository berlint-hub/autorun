# The experimental FEX

Patches tried out on top of Carafe's FEX for 32-bit programs. The build is
FEX-2612.1, `horizon-wine/fex/horizon-2612.patch`, the series in `../fex`, and
then every `*.patch` in this folder in name order (`../build-fex.sh ...
experimental`). With no patch here it is Carafe's build under another name.

It is released apart from Carafe's, as `fex-experimental-<version>`, and a game
runs on it only when its settings say so: **Game settings, Emulation, FEX
build, Experimental** (`fex-build=experimental`). Carafe's build and the games
set to it are not touched by anything here.

## What each version tries

| Version | On top of Carafe's build (`fex=2609-1` up to `2609-6`, then `fex=2611-1` up to `fex=2611-8`, then `fex=2612-1` and `fex=2612-2`) |
| --- | --- |
| `2609-1` | Nothing: Carafe's build under another name. Its release was removed once `2609-4` came, to keep the list short. |
| `2609-2` | FEX's own code compiled for the console's CPU (`-mcpu=cortex-a57`). No patch: the translated code is the same, the translator and its helpers are tuned for the A57. (Link-time optimization was tried with it and does not link, see `../build-fex.sh`.) |
| `2609-3` | `2609-2` and `0001`: FEX-2611's `preserve_all` for the helpers translated code calls (upstream `c76fccf25`, `ef006bdb1`). x87 maths at full precision (FEX options, x87 reduced precision off) is called without saving every register around each call. Nothing changes for a game on reduced precision. |
| `2609-4` | `2609-3` and `0002`: the C runtime's `_ftol` (Visual C++ 6) and `_ftol2` (Visual C++ 2002/2003), which every `(int)` cast of a float calls, are one conversion instead of some thirty instructions, with x87 reduced precision on. Doom 3 spent about a fifth of its translated time there while loading a map; in play it was under 1%. |
| `2609-5` | `2609-4` and `0003`: a disk cache of translated code of its own for each experimental build. With FEX options, disk cache on, `2609-4` ran the code `2609-3` had stored, so its change was never translated; its release was removed. |
| `2609-6` | `2609-5` and `0004`: a 32-bit `DIV`/`IDIV` whose `EDX` is only the extension of `EAX` (nearly all of them) divides 32 bits instead of joining the two into 64, a shorter sequence and a shorter divide on the A57. From `berlint-hub/FEX` (`arena/799d045b-fex`). `2609-2`'s release was removed to keep three. |
| `2611-1` | `2609-6` carried to FEX-2611.1, on top of Carafe's `fex=2611-1`. `0001` is gone: FEX-2611 has `preserve_all` itself. `0002`, `0003` and `0004` are the same changes fitted to FEX-2611.1. It did not start on a console: the module trapped while loading (CNTVCT_EL0, see `horizon-2611.patch`). |
| `2611-2` | `2611-1` on the fixed `horizon-2611.patch`, on top of Carafe's `fex=2611-2`: the module loads on Horizon. |
| `2611-3` | `2611-2` on top of Carafe's `fex=2611-3`, whose `horizon-2611.patch` no longer has every block and loop of a 32-bit program load the ARM64EC suspend doorbell, which WOW64 never rings (about 2% of Doom 3's translated time). |
| `2611-4` | `2611-3` on top of Carafe's `fex=2611-4`, whose `horizon-2611.patch` reads and writes the calling thread's own context without the server. WOW64 does both on every callback into x86 code, each window procedure a message reaches among them, and each pair cost about twenty server requests: Doom 3 sent some three thousand a second while it played. |
| `2611-5` | `2611-4` on top of Carafe's `fex=2611-5`, whose `horizon-2611.patch` commits a thread's L1 lookup cache in one call each time it grows, where it used to be decommitted and then faulted back in 64 KB at a time by translated code's lookups: up to 64 access violations through the whole exception dispatch, which made Doom 3's frames 2 ms late. The translated code is the same, so the disk cache only starts over because its key has the version. |
| `2611-6` | `2611-5` on top of Carafe's `fex=2611-6`, with Carafe's FEX `0028` (a memory call that faults on a page of code does not wait for itself) and `0029` (a page of code written to over and over gets full checks instead of a fault and a recompilation each time). |
| `2611-7` | `2611-6` on top of Carafe's `fex=2611-7`: a thread's state in the process's virtual memory, where `SuspendThread` can protect its interrupt page (`0023`), and the shared engine's memory through the runtime (`0024` to `0026`, `0030`). |
| `2611-8` | `2611-7` on top of Carafe's `fex=2611-8`, with `0031`: the L2 lookup cache keeps an entry for each four bytes of a guest page instead of each byte (16 KB a page instead of 64 KB, so four times the code fits its backing and a lookup touches fewer cache lines of the shared memory), commits each page of it in one call instead of by faults through the exception dispatch, and empties itself in place when it is full instead of being decommitted and faulted in again; the dynamic L1 grows with its entries moved instead of dropped. With the L2 on (FEX options, L2 cache), the faults of `2611-7`'s logs, hundreds a second at a new level, are gone. |
| `2612-1` | `2611-8` carried to FEX-2612.1, on top of Carafe's `fex=2612-1` (upstream group U5): FEX's month of changes from 2611.1 (the CPU count a game sees, with CPUID's HTT bit: Dragon Age: Origins saw one core; the zero-extension of system call results; `int 0x81`; fixes to BSF and BSR with a REPNE prefix, MMX `PUNPCKL` from memory, a single step after SYSCALL or CPUID, SHUFPS with one source as PSHUFD, SHA1 peepholes), with this fork's WoW64 frontend kept: the x86 context is written to the CPU area only when something needs it, not around every system call and unix call as FEX-2612 does. `0002`, `0003` and `0004` are the same changes on FEX-2612.1. The disk cache starts over: FEX-2612 bumped its version. |
| `2612-2` | `2612-1` and `0005`: a float stored by the x87 code and loaded straight back (`FSTP DWORD [ESP+12]` then `FLD DWORD [ESP+12]`, how code built for the x87 rounds to single precision) comes from the register it was stored from, with x87 reduced precision. In Prey's busiest translated blocks the samples piled up on such loads, waiting for the store to be forwarded on the Cortex-A57. Only within a block, with nothing between that writes memory or a register, loads anything else or leaves the block (`horizon-wine/tests/fex_x87_store_forward.cpp`). The disk cache starts over. |
| `2612-3` | `2612-2` with `0005` going further: a float's bits read back with `MOV` straight after `FSTP` come out of the register, and so does the control word `FNSTCW` stores and `MOVZX` reads straight back (the C runtime's float-to-integer conversions), a 16-bit or 32-bit store of a value loaded at that size. With `2612-2` Prey went from 47 to 49 FPS in its heaviest scene; these were the next such loads among its busiest blocks. The disk cache starts over. |
| `2612-4` | `2612-3` and `0006`, `0007`. `0006`: an x87 compare, `FNSTSW AX`, `TEST AH` and the jump on it (how code built for the x87 branches on two floats) is one compare and one branch instead of some thirty instructions, and the pass that drops flags nobody reads also drops `AX` and the x87 condition bits when the program overwrites them unread. `0007`: one addition, subtraction, multiplication, division or square root of two floats, and a compare of two, is done in single precision, where the result is the same bit for bit; chains of operations stay in doubles. In a log of Doom 3 with the Phobos mod such compares were an estimated 9% of the time of its busiest blocks; translated again, those blocks run 4% fewer instructions in play. Every result is what it was (`horizon-wine/tests/fex_x87_compare.cpp`, and some 350,000 random pieces of x87 code against a real x86 CPU). The disk cache starts over. |
| `2612-5` | `2612-4` and `0008`: translated code checks for a suspend only once a thread of the game has been suspended. On Horizon nothing but itself stops a thread in translated code, so every block's entry, every return and every loop wrote to a page the suspender can protect. A game that suspends none of its threads while it plays now runs without all of those, and the first `SuspendThread` puts them into the code there is. In a log of Doom 3 with the Phobos mod, translated again, the game's thread runs 6% fewer instructions. **FEX_LAZYSUSPENDCHECKS** in a game's FEX options turns it off, and the code is that of `2612-4` then. Tested by `horizon-wine/tests/fex_lazy_suspend.cpp`. The disk cache starts over. |
| `2612-6` | `2612-5` and `0009` to `0012`. `0009`: the status word, `AX` and the flags an x87 compare leaves behind are made on the ways out of the jump that read them, and nowhere else. `0010`: a compare of bytes or words is one instruction when a program reads only equal, above or below, or a signed condition of it, as it nearly always does. `0011`: `FISTP` looks at the rounding once instead of converting in all four. `0012`: a jump on zero, on one bit or on the sign is the test itself, also with other instructions between the two. In the log of Doom 3 with the Phobos mod, translated again, the game's thread runs 5.8% fewer instructions than with `2612-5`. Every result is what it was (`horizon-wine/tests/fex_x87_compare.cpp`, `fex_narrow_compare.cpp` and `fex_lazy_suspend.cpp`, and some 600,000 random pieces of code against a real x86 CPU). The disk cache starts over. |
| `2612-7` | `2612-6` on top of Carafe's `fex=2612-2`, with `0032`: a section of code is executable to the end of its last page, as it is mapped. Programs patched later (cracks, fixes, translations) keep code of their own behind the section's `VirtualSize` there, and FEX raised an access violation when they jumped to it. |

A game with **FEX options, disk cache** on keeps translated code on the card.
The cache does not know which FEX filled it, so from `2609-5` on the version is
part of its key (`0003`): a new version starts with an empty cache, and the
first run of a game on it translates everything again.

To try something:

1. Add a patch against the tree the Carafe series leaves, named like those
   (`0001-fex-what-it-does.patch`).
2. Raise `fex-experimental` in `../versions.txt` (`2612-7`, `2612-8`, ...): a
   card sees a new release only under a new version.
3. Push. The `carafe dlls` workflow builds and releases it, and the launcher
   lists it under Experimental.

A patch that proved itself moves to `../fex` with a new `fex` version; one that
did not is deleted. An option a patch adds for the launcher's FEX options goes
in `horizon-wine/source/fex_options.h`, after the Carafe ones.
