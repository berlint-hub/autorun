#!/bin/sh
# Host run of the launcher with SDL's dummy video driver: builds it with ASan,
# stages the programs of a built card as symlinks under "sdmc:", drives the
# screens with tests/launcher_host.c's script and checks what it wrote and
# returned. Screenshots go to $LAUNCHER_SHOTS when it is set.
# Needs Homebrew's sdl2 (sdl2-compat), sdl3, sdl2_ttf and libpng.
set -eu
export SDL_AUDIODRIVER=dummy
export no_proxy=127.0.0.1 NO_PROXY=127.0.0.1
# Homebrew's SDL2 is sdl2-compat, which opens SDL3 by name: somewhere the
# loader looks without being told, which /opt/homebrew/lib is not.
[ -d /opt/homebrew/lib ] && export DYLD_FALLBACK_LIBRARY_PATH="/opt/homebrew/lib${DYLD_FALLBACK_LIBRARY_PATH:+:$DYLD_FALLBACK_LIBRARY_PATH}"
root="$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)"
horizon_wine="$root/horizon-wine"
build="$(mktemp -d "${TMPDIR:-/tmp}/wine-nx-launcher.XXXXXX")"
trap 'rm -rf "$build"' EXIT HUP INT TERM
# Wine's Notepad, the program that stands in for the games under several names,
# is the DLL repository's. Without that checkout (CI's is without submodules) a
# bare 32-bit image made here stands in for it: the same runs, without icons.
notepad="$root/horizon-dlls/switch/wine/drive_c/windows/syswow64/notepad.exe"
if [ ! -f "$notepad" ]; then
    notepad="$build/program.exe"
    python3 - "$notepad" <<'PY'
import sys
pe = bytearray(128)
pe[0:2] = b'MZ'
pe[0x3c] = 64
pe[64:68] = b'PE\0\0'
pe[68:70] = (0x14c).to_bytes(2, 'little')
open(sys.argv[1], 'wb').write(pe)
PY
    echo "no horizon-dlls checkout: a bare 32-bit image stands in for Notepad"
fi
font="${LAUNCHER_FONT:-/System/Library/Fonts/Supplemental/Arial.ttf}"
# Linux has no Arial where macOS keeps it: DejaVu Sans, as CI's keyboard test uses.
[ -n "${LAUNCHER_FONT:-}" ] || [ -f "$font" ] || font=/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf
shots="${LAUNCHER_SHOTS:-$build}"
# OpenSSL's SHA-256 for horizon_dlls.c on Linux; macOS has it in CommonCrypto.
crypto=""; [ "$(uname -s)" = Linux ] && crypto=-lcrypto

# The icons embedded in the launcher must match assets/, and fill as SVG does.
python3 "$horizon_wine/tools/make-launcher-icons.py" --check
clang -std=gnu11 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined \
    "$horizon_wine/tests/input_profile.c" "$horizon_wine/source/input_profile.c" -lm -o "$build/input_profile"
"$build/input_profile"
clang -std=gnu11 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined \
    "$horizon_wine/tests/dxvk_options.c" "$horizon_wine/source/dxvk_options.c" -o "$build/dxvk_options"
"$build/dxvk_options"
# Its profiles are the game fixes repository's, as on a card.
clang -std=gnu11 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined \
    -I "$horizon_wine/source" -I "$horizon_wine/tests" -I/opt/homebrew/include \
    "-DGAME_FIXES_INDEX_PATH=\"$root/game-fixes/switch/wine/game-fixes/index.json\"" \
    "$horizon_wine/tests/game_settings.c" "$horizon_wine/source/game_fixes.c" "$horizon_wine/source/horizon_dlls.c" \
    -L/opt/homebrew/lib -lzstd -lz $crypto -o "$build/game_settings"
"$build/game_settings"
clang -std=gnu11 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer \
    "$horizon_wine/tests/launcher_svg.c" "$horizon_wine/source/launcher_svg.c" -o "$build/launcher_svg"
"$build/launcher_svg"

clang -std=gnu11 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer \
    "$horizon_wine/tests/launcher_catalog.c" "$horizon_wine/source/launcher_catalog.c" -o "$build/launcher_catalog"

# The three NCAs a forwarder is made of, built here and taken apart again: the
# loader's NPDM comes out of whichever build dir has one, since it is what the
# address space is patched into.
npdm=""
for dir in build-switch-wow64-mesa-switch build-switch-amd64; do
    [ -f "$horizon_wine/$dir/hbl-main.npdm" ] && { npdm="$horizon_wine/$dir/hbl-main.npdm"; break; }
done
if [ -n "$npdm" ]; then
    mkdir -p "$build/switch-shim" "$build/ncas"
    cp "$horizon_wine/tests/switch_shim.h" "$build/switch-shim/switch.h"
    clang -std=gnu11 -Wall -Wextra -Werror -Wno-unused-parameter -O1 -g \
        -fsanitize=address,undefined -fno-omit-frame-pointer \
        -I "$horizon_wine/tests" -I "$build/switch-shim" \
        "$horizon_wine/tests/forwarder_build.c" -o "$build/forwarder_build"
    "$build/forwarder_build" "$npdm" "$horizon_wine/assets/autorun.jpg" "$build/ncas"
else
    echo "forwarder: skipped, no hbl-main.npdm in any build directory"
fi
"$build/launcher_catalog"

clang -std=gnu11 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined \
    $(sdl2-config --cflags) "$horizon_wine/tests/launcher_audio.c" $(sdl2-config --libs) -lm -o "$build/launcher_audio"
"$build/launcher_audio"

clang -std=gnu11 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer \
    $(sdl2-config --cflags) -I/opt/homebrew/include \
    "$horizon_wine/tests/launcher_image.c" "$horizon_wine/source/launcher_image.c" \
    $(sdl2-config --libs) -L/opt/homebrew/lib -lpng -lturbojpeg -o "$build/launcher_image"
"$build/launcher_image" "$horizon_wine/assets/logo.png" "$horizon_wine/assets/autorun.jpg"

python3 "$horizon_wine/tools/make-embed.py" "$build/forwarder-icon.c" \
    wine_nx_icon_any "$horizon_wine/assets/autorun.jpg" \
    wine_nx_joycons "$horizon_wine/assets/controls/joycons.png"
# A program set to the newest of Carafe's FEX builds starts on the newest release.
clang -std=gnu11 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer \
    -I "$horizon_wine/source" $(sdl2-config --cflags) -I/opt/homebrew/include \
    "$horizon_wine/tests/launcher_fex_upgrade.c" "$horizon_wine/source/launcher_graphics.c" "$horizon_wine/source/dxvk_options.c" \
    $(sdl2-config --libs) -o "$build/launcher_fex_upgrade"
"$build/launcher_fex_upgrade"
# Send the logs to Claude asks tests/log_server.py, never GitHub.
mkdir "$build/log-got"
python3 "$horizon_wine/tests/log_server.py" "$build/log-port" "$build/log-got" &
log_server=$!
trap 'kill $log_server 2>/dev/null; rm -rf "$build"' EXIT HUP INT TERM
for i in $(seq 100); do [ -f "$build/log-port" ] && break; sleep 0.1; done
clang -std=gnu11 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer \
    -I "$horizon_wine/source" $(sdl2-config --cflags) -I/opt/homebrew/include -I/opt/homebrew/opt/openssl/include \
    -DLOG_UPLOAD_API="\"http://127.0.0.1:$(cat "$build/log-port")\"" -DLOG_UPLOAD_PROTOCOLS="\"http\"" \
    "$horizon_wine/tests/launcher_host.c" "$horizon_wine/source/launcher.c" "$horizon_wine/source/launcher_catalog.c" "$horizon_wine/source/launcher_ui.c" "$horizon_wine/source/launcher_audio.c" \
    "$horizon_wine/source/game_settings.c" "$horizon_wine/source/launcher_game_settings.c" \
    "$horizon_wine/source/launcher_text_edit.c" \
    "$horizon_wine/source/input_profile.c" "$horizon_wine/source/launcher_input.c" \
    "$horizon_wine/source/launcher_graphics.c" "$horizon_wine/source/launcher_dxvk.c" "$horizon_wine/source/dxvk_options.c" \
    "$horizon_wine/source/fex_build.c" \
    "$horizon_wine/source/launcher_forwarder.c" "$horizon_wine/source/launcher_image.c" \
    "$horizon_wine/source/launcher_setup.c" "$horizon_wine/source/setup_boot.c" \
    "$horizon_wine/source/steamgriddb.c" "$horizon_wine/source/ai_edit.c" "$horizon_wine/source/launcher_ai.c" "$horizon_wine/source/log_upload.c" "$horizon_wine/source/launcher_logs.c" "$horizon_wine/source/launcher_artwork.c" \
    "$horizon_wine/source/launcher_svg.c" \
    "$build/forwarder-icon.c" \
    $(sdl2-config --libs) -L/opt/homebrew/lib -lSDL2_ttf -lpng -lturbojpeg -lcurl -lz -L/opt/homebrew/opt/openssl/lib -lcrypto -lm -o "$build/launcher_host"
# sdl2-compat looks for SDL3 next to the program, not in Homebrew's lib folder.
ln -s /opt/homebrew/lib/libSDL3.0.dylib "$build/libSDL3.dylib"

# Its lists and drawing by themselves: scrolling, long names, rounded pictures.
clang -std=gnu11 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer \
    -I "$horizon_wine/source" $(sdl2-config --cflags) -I/opt/homebrew/include \
    "$horizon_wine/tests/launcher_scroll.c" "$horizon_wine/source/launcher_audio.c" "$horizon_wine/source/launcher_svg.c" \
    $(sdl2-config --libs) -L/opt/homebrew/lib -lSDL2_ttf -lm -o "$build/launcher_scroll"
SDL_VIDEODRIVER=dummy ASAN_OPTIONS="${ASAN_OPTIONS:-detect_leaks=0}" "$build/launcher_scroll" "$font"

# The floating keyboard: what its buttons and taps send, and its picture.
clang -std=gnu11 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer \
    -I "$horizon_wine/source" $(sdl2-config --cflags) -I/opt/homebrew/include \
    "$horizon_wine/tests/osk.c" "$horizon_wine/source/osk.c" \
    $(sdl2-config --libs) -L/opt/homebrew/lib -lSDL2_ttf -lpng -o "$build/osk"
# Its font stays loaded for the life of the process, as on the console; CI runs
# it the same way (.github/workflows/build.yml), and LeakSanitizer is on by
# default on Linux.
ASAN_OPTIONS="${ASAN_OPTIONS:-detect_leaks=0}" "$build/osk" "$font" "$shots"

card="$build/card/sdmc:"
mkdir -p "$card/switch/wine/drive_c/openttd" "$card/games/deep/er/still"
ln -s "$notepad" "$card/switch/wine/drive_c/"
ln -s "$notepad" "$card/switch/wine/drive_c/7zr.exe"
ln -s "$notepad" "$card/switch/wine/drive_c/openttd/openttd.exe"
ln -s "$notepad" "$card/games/deep/er/still/Deep.exe"

# + -> Run a program once: the browser's pick starts at once and stays out of
# the library.
cat > "$build/once-script.txt" <<SCRIPT
wait 10
key plus
wait 3
key down
wait 2
key a
wait 3
key a
wait 3
key a
wait 3
key a
wait 5
SCRIPT
( cd "$build/card" && SDL_VIDEODRIVER=dummy "$build/launcher_host" "$font" "$build/once-script.txt" \
    > "$build/once-out.txt" 2>&1 ) || { cat "$build/once-out.txt"; exit 1; }
grep -q "launcher returned 1 target 'sdmc:/switch/wine/drive_c/openttd/openttd.exe'" "$build/once-out.txt" || {
    cat "$build/once-out.txt"; exit 1; }
if [ -f "$card/switch/wine/launcher-library-v2.ini" ] && grep -q '^\[game ' "$card/switch/wine/launcher-library-v2.ini"; then
    cat "$card/switch/wine/launcher-library-v2.ini"; exit 1
fi
rm -f "$card/switch/wine/launcher-library-v2.ini" "$card/switch/wine/target.txt"
echo "launcher host run: + Run a program once starts it without adding it"

# Run once through a batch file: the program it starts, with its arguments
# kept beside it (NAME.args.txt, as Add Game keeps them), still out of the
# library. On a card of its own, so the runs below see no arguments file.
batcard="$build/card-bat/sdmc:"
mkdir -p "$batcard/switch/wine/drive_c/Game"
ln -s "$notepad" "$batcard/switch/wine/drive_c/Game/game.exe"
printf '@echo off\r\ncd /d "%%~dp0"\r\nstart "" game.exe -windowed -nosound\r\n' > "$batcard/switch/wine/drive_c/Game/play.bat"
cat > "$build/bat-script.txt" <<SCRIPT
wait 10
key plus
wait 3
key down
wait 2
key a
wait 3
key a
wait 3
key a
wait 3
key down
wait 2
key a
wait 5
SCRIPT
( cd "$build/card-bat" && SDL_VIDEODRIVER=dummy "$build/launcher_host" "$font" "$build/bat-script.txt" \
    > "$build/bat-out.txt" 2>&1 ) || { cat "$build/bat-out.txt"; exit 1; }
grep -q "launcher returned 1 target 'sdmc:/switch/wine/drive_c/Game/game.exe'" "$build/bat-out.txt" || {
    cat "$build/bat-out.txt"; exit 1; }
grep -qx -- "-windowed -nosound" "$batcard/switch/wine/drive_c/Game/game.args.txt" || {
    cat "$build/bat-out.txt"; exit 1; }
if [ -f "$batcard/switch/wine/launcher-library-v2.ini" ] && grep -q '^\[game ' "$batcard/switch/wine/launcher-library-v2.ini"; then
    cat "$batcard/switch/wine/launcher-library-v2.ini"; exit 1
fi
echo "launcher host run: + Run a program once through a batch file starts its program with its arguments"

# A console started without the low addresses: a game that has no relocations
# does not start there, and one that has a few of a protection's own (DiRT) does
# after the question alone. Both say what to do.
# The browser opens where it was last, so each run has a card of its own.
low="$build/low"
mkdir -p "$low"
python3 - "$low" <<'PY'
import struct, sys
def program(relocations):
    pe = bytearray(0x1000)
    pe[0:2] = b'MZ'
    pe[0x3c:0x40] = struct.pack('<I', 0x80)
    pe[0x80:0x98] = b'PE\0\0' + struct.pack('<HHIIIHH', 0x14c, 1, 0, 0, 0, 224, 0x102)
    pe[0x98:0x9a] = struct.pack('<H', 0x10b)
    pe[0x98 + 28:0x98 + 32] = struct.pack('<I', 0x400000)
    pe[0x98 + 92:0x98 + 96] = struct.pack('<I', 16)
    pe[0x98 + 96 + 44:0x98 + 96 + 48] = struct.pack('<I', relocations)
    pe[0x178:0x1a0] = b'.text\0\0\0' + struct.pack('<IIIIIIHHI', 0x600000, 0x1000, 0x600000, 0x1000, 0, 0, 0, 0, 0x60000020)
    return pe
open(sys.argv[1] + '/a-fixed.exe', 'wb').write(program(0))
open(sys.argv[1] + '/b-dirt.exe', 'wb').write(program(0x27c))
PY
for run in "fixed 0 a" "dirt-back 1 b" "dirt 1 a"; do
    set -- $run
    mkdir -p "$build/card-low-$1/sdmc:/switch/wine/drive_c/Game"
    ln -s "$low/a-fixed.exe" "$low/b-dirt.exe" "$build/card-low-$1/sdmc:/switch/wine/drive_c/Game/"
    {
        printf 'wait 10\nkey plus\nwait 3\nkey down\nwait 2\nkey a\nwait 3\nkey a\nwait 3\nkey a\nwait 3\n'
        [ "$2" = 0 ] || printf 'key down\nwait 2\n'
        printf 'key a\nwait 12\nshot %s/low-%s.png\nkey %s\nwait 5\n' "$shots" "$1" "$3"
    } > "$build/low-$1.txt"
    ( cd "$build/card-low-$1" && SDL_VIDEODRIVER=dummy "$build/launcher_host" "$font" "$build/low-$1.txt" --stock-layout \
        > "$build/low-$1-out.txt" 2>&1 ) || { cat "$build/low-$1-out.txt"; exit 1; }
done
for run in fixed dirt-back; do
    if grep -q "launcher returned 1" "$build/low-$run-out.txt"; then cat "$build/low-$run-out.txt"; exit 1; fi
done
grep -q "launcher returned 1 target 'sdmc:/switch/wine/drive_c/Game/b-dirt.exe'" "$build/low-dirt-out.txt" || {
    cat "$build/low-dirt-out.txt"; exit 1; }
echo "launcher host run: a game of the low addresses is stopped or asked about where the boot has none"

# A game whose program is gone (deleted, or on a drive that is not connected):
# its menu shows the settings it has, and changing its name keeps the others.
gonecard="$build/card-gone/sdmc:"
mkdir -p "$gonecard/switch/wine/drive_c/Game"
cat > "$gonecard/switch/wine/launcher-library-v2.ini" <<LIBRARY
version=3
next-id=2

[game 1]
path=sdmc:/switch/wine/drive_c/Game/gone.exe
title=The game that is gone
added-order=1
launched-order=1
favorite=0
LIBRARY
printf '# by hand\nverbose=1\nwindows=framebuffer\nd3d=wine\nframe-limit=30\nvsync=0\ncpu=box64\nlow-latency=0\n' \
    > "$gonecard/switch/wine/drive_c/Game/gone.wine-nx.txt"
cp "$gonecard/switch/wine/drive_c/Game/gone.wine-nx.txt" "$build/gone-before.txt"
{
    printf 'wait 20\nkey y\nwait 8\nshot %s/gone-options.png\nkey right\nwait 3\n' "$shots"
    printf 'key down\nwait 2\nkey down\nwait 2\nkey down\nwait 2\nkey down\nwait 3\n'
    printf 'shot %s/gone-title.png\ntype Found again\nkey a\nwait 5\nkey b\nwait 3\nkey b\nwait 5\n' "$shots"
} > "$build/gone-script.txt"
( cd "$build/card-gone" && SDL_VIDEODRIVER=dummy "$build/launcher_host" "$font" "$build/gone-script.txt" \
    > "$build/gone-out.txt" 2>&1 ) || { cat "$build/gone-out.txt"; exit 1; }
echo "title=Found again" >> "$build/gone-before.txt"
cmp "$build/gone-before.txt" "$gonecard/switch/wine/drive_c/Game/gone.wine-nx.txt" || {
    cat "$gonecard/switch/wine/drive_c/Game/gone.wine-nx.txt" "$build/gone-out.txt"; exit 1; }
grep -qx "title=Found again" "$gonecard/switch/wine/launcher-library-v2.ini" || {
    cat "$gonecard/switch/wine/launcher-library-v2.ini"; exit 1; }
echo "launcher host run: a game whose program is gone keeps its settings when one is changed"

# An empty explicit catalog must stay empty even though drive_c contains several
# executables. Add OpenTTD through the browser, verify that adding did not launch
# it, then open its options with Y and start it from there. The browser asks
# which storage to look in before it shows any folder, so the card is chosen
# first, then the folder, then the program, then Add in the review.
cat > "$build/script.txt" <<SCRIPT
wait 10
shot $shots/library-empty.png
key x
wait 5
key a
wait 3
key a
wait 3
key a
wait 3
key a
wait 3
key a
wait 5
shot $shots/library-added.png
key y
wait 5
shot $shots/game-details.png
key right
wait 3
key a
wait 5
SCRIPT

cd "$build/card"
SDL_VIDEODRIVER=dummy "$build/launcher_host" "$font" "$build/script.txt" > "$build/out.txt" 2>&1 || { cat "$build/out.txt"; exit 1; }
grep -q "launcher returned 1 target 'sdmc:/switch/wine/drive_c/openttd/openttd.exe'" "$build/out.txt" || { cat "$build/out.txt"; exit 1; }
grep -q '^version=3$' "sdmc:/switch/wine/launcher-library-v2.ini"
grep -q '^path=sdmc:/switch/wine/drive_c/openttd/openttd.exe$' "sdmc:/switch/wine/launcher-library-v2.ini"
test "$(grep -c '^\[game ' "sdmc:/switch/wine/launcher-library-v2.ini")" -eq 1
grep -qx "sdmc:/switch/wine/drive_c/openttd/openttd.exe" "sdmc:/switch/wine/target.txt"
grep "^\[LAUNCHER\]" "$build/out.txt"

# Restart from the saved catalog. Home must show the game that was played and A
# must start it without importing the other staged EXEs.
cat > "$build/restart-script.txt" <<SCRIPT
wait 5
key a
wait 3
key a
SCRIPT
SDL_VIDEODRIVER=dummy "$build/launcher_host" "$font" "$build/restart-script.txt" > "$build/restart-out.txt" 2>&1 || {
    cat "$build/restart-out.txt"; exit 1;
}
grep -q "1 catalog games (1 registered, 1 shown)" "$build/restart-out.txt" || { cat "$build/restart-out.txt"; exit 1; }
grep -q "launcher returned 1 target 'sdmc:/switch/wine/drive_c/openttd/openttd.exe'" "$build/restart-out.txt" || {
    cat "$build/restart-out.txt"; exit 1;
}
echo "launcher host run: empty home, explicit add, persistence, details and start passed"


# Eight played covers exercise Home's row: animated hit testing, swipe selection,
# both ends, the header, Y Options, and the square library.
cat > "$build/carousel-script.txt" <<SCRIPT
wait 35
key left
wait 20
shot $shots/carousel-first.png
key right
key right
wait 30
shot $shots/carousel-third.png
tap 400 250
wait 30
shot $shots/carousel-tap.png
swipe 750 250 450 250
wait 30
shot $shots/carousel-swipe.png
key right
key right
key right
key right
wait 30
shot $shots/carousel-last.png
key up
wait 10
shot $shots/carousel-header.png
key right
key right
key right
key a
wait 10
shot $shots/settings.png
key b
wait 10
key left
key left
key left
key down
key r
wait 15
shot $shots/carousel-library.png
key l
wait 20
key y
wait 10
shot $shots/carousel-options.png
key a
wait 5
key a
SCRIPT
SDL_VIDEODRIVER=dummy "$build/launcher_host" "$font" "$build/carousel-script.txt" --carousel-fixture > "$build/carousel-out.txt" 2>&1 || {
    cat "$build/carousel-out.txt"; exit 1;
}
grep -q "launcher returned 1 target 'sdmc:/switch/wine/drive_c/Vanguard/Game.exe'" "$build/carousel-out.txt" || {
    cat "$build/carousel-out.txt"; exit 1;
}
echo "launcher host run: Home history row, taps, swipes, boundaries, header focus and Y Options passed"

# The AI help, asking tests/ai_server.py: what comes back over the network, then
# a game's file changed and its controls mapped, and the controls put back.
python3 "$horizon_wine/tests/ai_server.py" "$build/ai-port" "$build/ai-log.txt" &
ai_server=$!
trap 'kill $ai_server $log_server 2>/dev/null; rm -rf "$build"' EXIT HUP INT TERM
for i in $(seq 100); do [ -f "$build/ai-port" ] && break; sleep 0.1; done
ai_url="http://127.0.0.1:$(cat "$build/ai-port")"
clang -std=gnu11 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer \
    -DAI_EDIT_DEFAULT_URL="\"$ai_url/openai\"" -DAI_EDIT_ANTHROPIC_URL="\"$ai_url/anthropic\"" \
    -I "$horizon_wine/source" "$horizon_wine/tests/ai_ask.c" "$horizon_wine/source/ai_edit.c" \
    -lcurl -lpthread -o "$build/ai_ask"
"$build/ai_ask" > "$build/ai-ask-out.txt" || { cat "$build/ai-ask-out.txt"; exit 1; }
tail -1 "$build/ai-ask-out.txt"
for run in map back; do
    aicard="$build/card-ai-$run/sdmc:/switch/wine"
    mkdir -p "$aicard/drive_c/Game"
    printf 'version=3\nnext-id=2\n\n[game 1]\npath=sdmc:/switch/wine/drive_c/Game/a.exe\ntitle=A game\nadded-order=1\nlaunched-order=1\nfavorite=0\n' \
        > "$aicard/launcher-library-v2.ini"
    printf '[Video]\r\nWidth=1920\r\nHeight=1080\r\nMotionBlur=1\r\nShadows=3\r\nPassword=hush\r\n' > "$aicard/drive_c/Game/a.ini"
    printf 'frame-limit=30\nkey.B=0x42\n' > "$aicard/drive_c/Game/a.wine-nx.txt"
    cp "$aicard/drive_c/Game/a.ini" "$build/ai-before.ini"
    cp "$aicard/drive_c/Game/a.wine-nx.txt" "$build/ai-before.txt"
    printf 'ai-key=k\nai-language=Czech\nai-url=%s/openai\n' "$ai_url" > "$aicard/launcher.txt"
    {
        echo "wait 20"
        # Options, Edit a text file, a.ini; Y, the AI, More FPS, its note, apply; leave, save.
        for key in y right down down a a y a a; do printf 'key %s\nwait 5\n' $key; done
        printf 'wait 40\nkey a\nwait 5\nshot %s/ai-file.png\nkey a\nwait 5\nkey b\nwait 5\nkey a\nwait 10\n' "$shots"
        # Controls, Map the controls with AI, from what it knows, everything.
        for key in left down down down down right a a a; do printf 'key %s\nwait 5\n' $key; done
        printf 'wait 40\nkey a\nwait 5\nshot %s/ai-controls.png\nkey a\nwait 10\n' "$shots"
        [ $run = map ] || printf 'key a\nwait 5\nkey down\nwait 5\nkey down\nwait 5\nkey a\nwait 10\n'
    } > "$build/ai-script-$run.txt"
    ( cd "$build/card-ai-$run" && SDL_VIDEODRIVER=dummy "$build/launcher_host" "$font" "$build/ai-script-$run.txt" \
        > "$build/ai-out.txt" 2>&1 ) || { cat "$build/ai-out.txt"; exit 1; }
    printf '[Video]\r\nWidth=1280\r\nHeight=720\r\nShadows=3\r\nDetail=0\r\nPassword=hush\r\n' | cmp - "$aicard/drive_c/Game/a.ini" || {
        cat "$build/ai-out.txt" "$aicard/drive_c/Game/a.ini"; exit 1; }
    cmp "$build/ai-before.ini" "$aicard/drive_c/Game/a.ini.before-ai"
done
grep -qx 'frame-limit=30' "$build/card-ai-map/sdmc:/switch/wine/drive_c/Game/a.wine-nx.txt"
mapped="$(grep '^key\|^hotbar\|^input' "$build/card-ai-map/sdmc:/switch/wine/drive_c/Game/a.wine-nx.txt" | sort | tr '\n' ' ')"
[ "$mapped" = "hotbar.1=0x74:Quicksave hotbar=2 input-mode=2 key.A=0x20 key.B=0x42 key.LUP=0x57 key.PLUS=0x1b key.RUP=0x109 key.ZR=0x100 " ] || {
    cat "$build/ai-out.txt"; echo "controls: $mapped"; exit 1; }
sort "$build/ai-before.txt" > "$build/ai-sorted.txt"
sort "$build/card-ai-back/sdmc:/switch/wine/drive_c/Game/a.wine-nx.txt" | cmp - "$build/ai-sorted.txt" || {
    cat "$build/ai-out.txt" "$build/card-ai-back/sdmc:/switch/wine/drive_c/Game/a.wine-nx.txt"; exit 1; }
if grep -q hush "$build/ai-log.txt"; then echo "a password went to the service"; exit 1; fi
grep -q 'Language of the NOTE: Czech' "$build/ai-log.txt"
kill $ai_server
trap 'kill $log_server 2>/dev/null; rm -rf "$build"' EXIT HUP INT TERM
echo "launcher host run: the AI changes a game's file, keeps the one before, maps its controls and puts them back"

# Options, Diagnostics, Send the logs to Claude: the last run's log and what is
# from the same time go, with the game's settings; nothing to a repository
# that others can read, and nothing without a yes.
for run in send public no; do
    logcard="$build/card-logs-$run/sdmc:/switch/wine"
    mkdir -p "$logcard/drive_c/Game" "$logcard/logs" "$logcard/config"
    printf 'version=3\nnext-id=2\n\n[game 1]\npath=sdmc:/switch/wine/drive_c/Game/My game.exe\ntitle=My game\nadded-order=1\nlaunched-order=1\nfavorite=0\n' \
        > "$logcard/launcher-library-v2.ini"
    printf 'frame-limit=30\n' > "$logcard/drive_c/Game/My game.wine-nx.txt"
    printf '%s\n' '-level 1' > "$logcard/drive_c/Game/My game.args.txt"
    echo '{"x": 1}' > "$logcard/config/settings.json"
    echo 'an older run' > "$logcard/logs/My-game.log"
    echo 'of the older run' > "$logcard/logs/jit-blocks.txt"
    touch -t 202601011000 "$logcard/logs/My-game.log" "$logcard/logs/jit-blocks.txt"
    echo 'the last run, with the key steam-grid-key in it' > "$logcard/logs/My-game_profiler.log"
    touch -t 202601021000 "$logcard/logs/My-game_profiler.log"
    echo 'of the last run' > "$logcard/logs/horizon-trace.log"
    touch -t 202601021001 "$logcard/logs/horizon-trace.log"
    echo 'of another game' > "$logcard/logs/Other.log"
    repo=me/logs; [ $run != public ] || repo=me/public
    printf 'steamgriddb-key=steam-grid-key\nlog-repo=%s\nlog-token=token-of-the-logs\n' $repo > "$logcard/launcher.txt"
    rm -f "$build/log-got/requests.txt"
    {
        echo "wait 20"
        # Options; the sections: General, ..., Diagnostics; its third row.
        printf 'key y\nwait 5\n'
        for i in 1 2 3 4 5; do printf 'key down\nwait 2\n'; done
        printf 'key right\nwait 5\nkey down\nwait 2\nkey down\nwait 5\nshot %s/logs-row.png\nkey a\nwait 5\nshot %s/logs-ask.png\n' "$shots" "$shots"
        if [ $run = no ]; then echo "key b"; else printf 'type It stops, after steam-grid-key\nkey a\n'; fi
        printf 'wait 60\nshot %s/logs-%s.png\nkey a\nwait 5\n' "$shots" $run
    } > "$build/logs-script.txt"
    ( cd "$build/card-logs-$run" && SDL_VIDEODRIVER=dummy "$build/launcher_host" "$font" "$build/logs-script.txt" \
        > "$build/logs-out.txt" 2>&1 ) || { cat "$build/logs-out.txt"; exit 1; }
    case $run in
    send)
        sent="$(cd "$build/log-got/logs/My-game/"* && ls | tr '\n' ' ')" || { cat "$build/logs-out.txt"; exit 1; }
        [ "$sent" = "My-game_profiler.log.gz about.txt game.args.txt.gz game.wine-nx.txt.gz horizon-trace.log.gz settings.json.gz " ] || {
            cat "$build/logs-out.txt"; echo "sent: $sent"; exit 1; }
        gzip -dc "$build/log-got/logs/My-game/"*/My-game_profiler.log.gz | grep -qx 'the last run, with the key \*\{14\} in it'
        grep -qx 'Note: It stops, after \*\{14\}' "$build/log-got/logs/My-game/"*/about.txt
        ;;
    public) grep -c . "$build/log-got/requests.txt" | grep -qx 1; ! grep -q PUT "$build/log-got/requests.txt" || exit 1 ;;
    no) [ ! -f "$build/log-got/requests.txt" ] || exit 1 ;;
    esac
done
kill $log_server
trap 'rm -rf "$build"' EXIT HUP INT TERM

# Settings, System, Logs on the card: the newest file goes after a yes, the
# next stays after a no; then all, but the launcher's own and what is not a file.
for run in one all; do
    logcard="$build/card-files-$run/sdmc:/switch/wine"
    mkdir -p "$logcard/logs/folder"
    for name in old.log new.log middle.log autorun_runtime.log; do echo "$name" > "$logcard/logs/$name"; done
    touch -t 202601011000 "$logcard/logs/old.log"; touch -t 202601021000 "$logcard/logs/middle.log"
    {
        printf 'wait 25\nkey up\nwait 5\nkey right\nkey right\nkey right\nkey right\nkey a\nwait 15\n'
        for key in down down down down right down down down; do printf 'key %s\nwait 3\n' $key; done
        printf 'shot %s/log-files-row.png\nkey a\nwait 10\nshot %s/log-files.png\n' "$shots" "$shots"
        if [ $run = one ]; then
            printf 'key a\nwait 5\nshot %s/log-files-ask.png\nkey a\nwait 5\nkey a\nwait 5\nkey b\nwait 5\nkey b\nwait 5\n' "$shots"
        else
            printf 'key down\nkey down\nkey down\nwait 5\nkey a\nwait 5\nkey a\nwait 10\nkey a\nwait 5\n'
        fi
    } > "$build/files-script.txt"
    ( cd "$build/card-files-$run" && SDL_VIDEODRIVER=dummy "$build/launcher_host" "$font" "$build/files-script.txt" \
        > "$build/files-out.txt" 2>&1 ) || { cat "$build/files-out.txt"; exit 1; }
    left="$(cd "$logcard/logs" && ls | tr '\n' ' ')"
    expected="autorun_runtime.log folder "; [ $run = all ] || expected="autorun_runtime.log folder middle.log old.log "
    [ "$left" = "$expected" ] || { cat "$build/files-out.txt"; echo "left: $left"; exit 1; }
done
echo "launcher host run: a log is deleted from Settings after a yes, and all of them, but the launcher's own"
echo "launcher host run: a game's last logs go to the private repository, without the keys, and nowhere else"

# Settings -> Controls -> Hotbar: turned on, its first place given F2 and a
# name, another given a key too and emptied again.
mkdir -p "$build/card-hotbar/sdmc:/switch/wine"
{
cat <<SCRIPT
wait 25
key up
wait 5
key right
key right
key right
key right
key a
wait 15
key down
key down
key right
wait 3
SCRIPT
for i in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15; do echo "key down"; done
cat <<SCRIPT
wait 5
key a
wait 5
key down
key a
wait 5
key down
key a
wait 5
key a
wait 5
key right
key right
key a
key plus
wait 5
type Potion
key y
wait 5
key right
key a
wait 5
key right
key right
key a
key plus
wait 5
shot $shots/hotbar.png
key x
wait 5
SCRIPT
} > "$build/hotbar-script.txt"
( cd "$build/card-hotbar" && SDL_VIDEODRIVER=dummy "$build/launcher_host" "$font" "$build/hotbar-script.txt" --carousel-fixture \
    > "$build/hotbar-out.txt" 2>&1 ) || { cat "$build/hotbar-out.txt"; exit 1; }
hotbar="$(grep '^hotbar' "$build/card-hotbar/sdmc:/switch/wine/config/keys.txt" | tr '\n' ' ')"
[ "$hotbar" = "hotbar=1 hotbar.1=0x71:Potion " ] || {
    cat "$build/hotbar-out.txt"; echo "hotbar: $hotbar"; exit 1; }
echo "launcher host run: the hotbar turned on, a place given a key and a name, another emptied"

# A library larger than one page: the grid has to page, and the buttons
# have to be acted on while the icon worker posts an event per cover decoded.
# tests/launcher_shot.py stages the games and reads back which cover each card
# ended up showing, so a cover that went missing or came from another game
# fails here rather than looking right in a screenshot nobody opens.
big="$build/big/sdmc:"
mkdir -p "$big/switch/wine"
python3 "$horizon_wine/tests/launcher_shot.py" stage "$big" "$notepad" 120

cat > "$build/scroll-script.txt" <<SCRIPT
wait 60
shot $shots/scroll-top.png
key down
wait 8
key down
wait 8
key down
wait 8
key down
wait 45
shot $shots/scroll-down.png
key up
wait 8
key up
wait 8
key up
wait 8
key up
wait 45
shot $shots/scroll-back.png
key right
key right
key right
key right
key right
wait 35
shot $shots/page-upper.png
key left
wait 20
shot $shots/page-upper-back.png
key down
key right
wait 35
shot $shots/page-lower.png
key left
wait 20
shot $shots/page-lower-back.png
trigger zr 32767
trigger zr 25000
wait 35
shot $shots/page-trigger-held.png
trigger zr 0
trigger zr 32767
trigger zr 0
wait 35
shot $shots/page-trigger-next.png
key zl
trigger zl 32767
trigger zl 0
wait 35
shot $shots/page-trigger-back.png
SCRIPT
( cd "$build/big" && SDL_VIDEODRIVER=dummy "$build/launcher_host" "$font" "$build/scroll-script.txt" \
    > "$build/scroll-out.txt" 2>&1 ) || { cat "$build/scroll-out.txt"; exit 1; }
grep -q "120 catalog games (120 registered, 120 shown)" "$build/scroll-out.txt" || { cat "$build/scroll-out.txt"; exit 1; }
# Four presses down select game 20, the first slot of the third page.
python3 "$horizon_wine/tests/launcher_shot.py" check "$shots/scroll-top.png" 0 0
python3 "$horizon_wine/tests/launcher_shot.py" check "$shots/scroll-down.png" 20 0
python3 "$horizon_wine/tests/launcher_shot.py" check "$shots/scroll-back.png" 0 0
python3 "$horizon_wine/tests/launcher_shot.py" check "$shots/page-upper.png" 10 0
python3 "$horizon_wine/tests/launcher_shot.py" check "$shots/page-upper-back.png" 0 4
python3 "$horizon_wine/tests/launcher_shot.py" check "$shots/page-lower.png" 10 5
python3 "$horizon_wine/tests/launcher_shot.py" check "$shots/page-lower-back.png" 0 9
python3 "$horizon_wine/tests/launcher_shot.py" check "$shots/page-trigger-held.png" 10 9
python3 "$horizon_wine/tests/launcher_shot.py" check "$shots/page-trigger-next.png" 20 9
python3 "$horizon_wine/tests/launcher_shot.py" check "$shots/page-trigger-back.png" 0 9
echo "launcher host run: library row edges and triggers turn pages and keep every cover"

# The same library from cold, with the presses coming while the worker is still
# decoding covers and posting an event for each one. A frame that spent itself
# on one of those events would leave the buttons queued behind them, and the
# grid would still be on the first row long after the presses.
cat > "$build/busy-script.txt" <<SCRIPT
wait 18
key down
wait 2
key down
wait 2
key down
wait 2
key down
wait 25
shot $shots/busy-scrolled.png
SCRIPT
( cd "$build/big" && SDL_VIDEODRIVER=dummy "$build/launcher_host" "$font" "$build/busy-script.txt" \
    > "$build/busy-out.txt" 2>&1 ) || { cat "$build/busy-out.txt"; exit 1; }
python3 "$horizon_wine/tests/launcher_shot.py" check "$shots/busy-scrolled.png" 20 0 3
echo "launcher host run: buttons are read while the covers are still being decoded"
