#!/bin/sh
# mesa-switch (https://github.com/berlint-hub/mesa-switch, a fork of
# https://github.com/danfromtico/mesa-switch): EGL, OpenGL through Gallium
# nvc0 and NVK Vulkan from one Meson build, newer than the switch-dev image's.
#
#   sh horizon-wine/build-mesa-switch.sh
#
# The image named in switch-dev.txt has mesa-switch in portlibs at the commit
# its dev.autorun.mesa-switch label names (d4a00ea, Mesa 26.2.3). This builds
# the commit pinned here in that same image, with the image's own recipe
# (/usr/local/share/switch-dev/mesa-build.sh), so the options and the
# toolchain are the image's, and stages it in vendor/mesa-switch/pkg:
#
#   lib/      the archives the runtime links (CMakeLists.txt,
#             WINE_NX_MESA_SWITCH_DIR points here)
#   include/  the headers the build installed that differ from the image's;
#             the runtime is compiled against them first (../include)
#
# build.sh links every runtime with it. A package already there for this
# commit and image is kept: the first build takes a while.
#
# What the pinned commit has that the image's does not: Mesa 26.2.4, the
# GPFIFO submission capacity accounting, NVK's depth-stencil memory bindings,
# and nouveau_horizon_runtime_shutdown closing the devices' cached buffers,
# without which the homebrew menu could not take the heap back (0xD401) after
# a program that leaked a VkDeviceMemory. And what nxvk-patches/ give nxvk, in
# mesa-switch's own EGL (egl_switch.c): with glthread, which its EGL starts
# for every context, the GL thread presents the frame and the program's
# thread goes on with the next; horizon_egl_next_swap_hook, which win32u
# draws its overlays with (winnx_opengl.c), and horizon_egl_present_from_hook,
# with which that hook presents the frame frame generation made ahead of the
# program's (gl_framegen.h); glBufferData's large data through
# glthread's upload buffer; and queues that signal only a waiting thread. And
# horizon_zink_set_vulkan and horizon_egl_set_presenter: Zink takes its Vulkan
# from win32u, and nvc0's surfaces their buffers' presentation, so Vulkan's
# frame generation shows both drivers' frames (winnx_gl_present.h). And
# nvc0's and NVK's samplers take the program's texture filtering settings
# (forced anisotropy, no trilinear optimization, a negative LOD bias clamped to
# 0) from NOUVEAU_SWITCH_TEX_ANISO, NOUVEAU_SWITCH_TEX_HQ and
# NOUVEAU_SWITCH_TEX_CLAMP_LOD_BIAS (runtime.c). And Zink flushes only what
# was written to a buffer, in ranges clamped to the end of their memory: the
# whole object (to the end of its slab, for one past its start) was before,
# and on the Switch's cached memory each flushed byte is a CPU cache line
# cleaned, half of the driver thread's time in Prey. And NVK's compiler makes
# a program wait once for many textures and not once for each: it keeps the
# order the program was written in where that waits less, with a few more
# registers if need be, asks for every texture before it uses the first, and
# has more than six of them under way, since a barrier counts. Frame
# generation's programs count on it (documentation/technical.md). And a tick
# of the GPU's clock is 1.63 ns to both drivers, as it is, not 1: every time
# measured on the GPU was that much too short. And the queue to the GL thread
# holds 64 batches, a frame's calls, not 8: Doom 3's thread waited for a free
# one, 3% of its time. And NVK waits for what it submitted before it gives up a
# shader local memory area that became too small: Horizon unmaps it at once, and
# a program could lose its device when it first used a larger shader.
#
# One option differs from the image's recipe: Gallium's Zink is built next to
# nvc0 (gallium_drivers below). mesa-switch's EGL then has Zink on NVK in it
# (src/egl/meson.build, HAVE_SWITCH_ZINK), which MESA_SWITCH_GL_DRIVER=zink
# picks, so a game set to mesa-switch (Zink) is drawn by this runtime, with
# frame generation, instead of being sent to the nxvk runtime (runtime.c,
# runtime_mesa_has_zink). The image's mesa-switch has no Zink.
set -eu
root="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
hw="$root/horizon-wine"
repository=https://github.com/berlint-hub/mesa-switch
commit=8cbf5b6a36c023fe216a73fef1ccd0d753970ab1
src="$hw/vendor/mesa-switch/src"
pkg="$hw/vendor/mesa-switch/pkg"
image="${WINE_NX_DEVKIT_IMAGE:-$(cat "$hw/switch-dev.txt")}"
# What the runtime links (CMakeLists.txt), and the rest of what Mesa installs.
libs="EGL GL glapi vulkan mesa_util_c11 blake3 mesa_util mesa_util_simd xmlconfig GLESv1_CM GLESv2"
# The recipe's -Dgallium-drivers=nouveau, with Zink.
gallium_drivers=nouveau,zink
stamp="$commit $image gallium-drivers=$gallium_drivers"

if [ -f "$pkg/lib/libvulkan.a" ] && [ "$(cat "$pkg/commit" 2>/dev/null)" = "$stamp" ]; then
    echo "mesa-switch $commit: package already built in $pkg"
    exit 0
fi
command -v docker >/dev/null || { echo "Missing docker." >&2; exit 1; }

if [ ! -d "$src/.git" ]; then
    mkdir -p "$src"
    git init -q "$src"
    git -C "$src" remote add origin "$repository"
fi
if [ "$(git -C "$src" rev-parse HEAD 2>/dev/null)" != "$commit" ]; then
    git -C "$src" fetch -q --depth 1 origin "$commit"
fi
# From the commit's own files each time. The Rust crates Meson downloaded
# (subprojects/) are kept: they are named by version and checked by hash.
git -C "$src" checkout -q --force "$commit"

rm -rf "$pkg.new"
mkdir -p "$pkg.new"
# The recipe installs into the container's portlibs; what it installed is
# taken from there: the archives by name, and the headers whose bytes are new.
docker run --rm -v "$src:/mesa" -v "$pkg.new:/out" -w /mesa "$image" bash -ec '
    portlibs=/opt/devkitpro/portlibs/switch
    # What the container writes is given back to the caller, also on failure.
    trap "chown -R \"$1\" /out /mesa" EXIT
    (cd $portlibs/include && find . -type f -exec md5sum {} + | sort) > /tmp/include-before
    # The image recipe with its Gallium drivers replaced; a recipe that no
    # longer names them in that one line stops the build here.
    recipe=/usr/local/share/switch-dev/mesa-build.sh
    [ "$(grep -c -- "-Dgallium-drivers=nouveau \\\\\$" $recipe)" = 1 ] ||
        { echo "mesa-build.sh: no single -Dgallium-drivers=nouveau line to add Zink to" >&2; exit 1; }
    sed "s/-Dgallium-drivers=nouveau \\\\\$/-Dgallium-drivers=$3 \\\\/" $recipe > /tmp/mesa-build.sh
    grep -q -- "-Dgallium-drivers=$3 \\\\\$" /tmp/mesa-build.sh
    bash /tmp/mesa-build.sh
    # Zink is in the EGL archive, as the runtime finds it (zink_create_screen).
    case ",$3," in *,zink,*)
        aarch64-none-elf-nm -g --defined-only $portlibs/lib/libEGL.a 2>/dev/null |
            grep -q " T zink_create_screen\$" ||
            { echo "libEGL.a has no zink_create_screen" >&2; exit 1; } ;;
    esac
    (cd $portlibs/include && find . -type f -exec md5sum {} + | sort) > /tmp/include-after
    mkdir -p /out/lib /out/include
    for lib in $2; do
        if [ -f $portlibs/lib/lib$lib.a ]; then cp -p $portlibs/lib/lib$lib.a /out/lib/; fi
    done
    comm -13 /tmp/include-before /tmp/include-after | sed "s/^[0-9a-f]*  //" > /tmp/include-changed
    tar -C $portlibs/include -cf - -T /tmp/include-changed | tar -C /out/include -xf -
    cp -p $portlibs/share/licenses/mesa-switch/license.rst /out/
    ' sh "$(id -u):$(id -g)" "$libs" "$gallium_drivers"
for lib in EGL GL glapi vulkan mesa_util_c11 blake3 mesa_util mesa_util_simd xmlconfig; do
    [ -f "$pkg.new/lib/lib$lib.a" ] || { echo "mesa-switch did not install lib$lib.a" >&2; exit 1; }
done
echo "$stamp" > "$pkg.new/commit"
rm -rf "$pkg"
mv "$pkg.new" "$pkg"
echo "mesa-switch $commit:"
ls -l "$pkg/lib"
(cd "$pkg/include" && find . -type f | sort | head -n 40)
