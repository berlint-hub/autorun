/*
 * Settings files of the launcher: lines of key=value, with other lines (comments,
 * keys a later build adds) kept as they are when a value is changed.
 *
 * A program on the SD card keeps its settings next to it: SPEED2.EXE reads
 * SPEED2.wine-nx.txt. A program on USB keeps them under the runtime directory
 * on the SD card.
 * The launcher's own look is in sdmc:/switch/wine/launcher.txt.
 */
#ifndef WINE_NX_LAUNCHER_SETTINGS_H
#define WINE_NX_LAUNCHER_SETTINGS_H

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include "console_language.h"
#include "framegen_depth_keys.h"
#include "dxvk_releases.h"
#include "touch_loupe.h"

#define LAUNCHER_KV_MAX 8192

struct launcher_kv
{
    char text[LAUNCHER_KV_MAX];
    size_t size;
};

/* A missing file reads as empty. Returns 0 when the file is too large to keep
 * whole, and when it is there and could not be read: saved from what this has
 * then, it would lose the rest. */
static inline int launcher_kv_load( struct launcher_kv *kv, const char *path )
{
    FILE *file = fopen( path, "rb" );
    struct stat st;
    int ok = 1;

    kv->size = 0;
    kv->text[0] = 0;
    if (!file) return errno == ENOENT || stat( path, &st );
    kv->size = fread( kv->text, 1, sizeof(kv->text) - 1, file );
    if (ferror( file ) || (kv->size == sizeof(kv->text) - 1 && fgetc( file ) != EOF)) ok = 0;
    fclose( file );
    kv->text[kv->size] = 0;
    return ok;
}

/* Find key's line: *line and *end bound it (without its newline). */
static inline int launcher_kv_find( const struct launcher_kv *kv, const char *key, size_t *line, size_t *end )
{
    size_t len = strlen( key ), pos = 0;

    while (pos < kv->size)
    {
        size_t start = pos, p = pos, stop;

        while (pos < kv->size && kv->text[pos] != '\n') pos++;
        stop = pos;
        if (pos < kv->size) pos++;
        while (p < stop && (kv->text[p] == ' ' || kv->text[p] == '\t')) p++;
        if (stop - p < len || strncasecmp( kv->text + p, key, len )) continue;
        p += len;
        while (p < stop && (kv->text[p] == ' ' || kv->text[p] == '\t')) p++;
        if (p < stop && kv->text[p] == '=')
        {
            *line = start;
            *end = stop;
            return 1;
        }
    }
    return 0;
}

/* The value of key with surrounding spaces and a carriage return removed, or NULL. */
static inline const char *launcher_kv_get( const struct launcher_kv *kv, const char *key, char *out, size_t size )
{
    size_t line, end, p, len;

    if (!size || !launcher_kv_find( kv, key, &line, &end )) return NULL;
    p = (char *)memchr( kv->text + line, '=', end - line ) - kv->text + 1;
    while (p < end && (kv->text[p] == ' ' || kv->text[p] == '\t')) p++;
    while (end > p && (kv->text[end - 1] == ' ' || kv->text[end - 1] == '\t' || kv->text[end - 1] == '\r')) end--;
    len = end - p < size - 1 ? end - p : size - 1;
    memcpy( out, kv->text + p, len );
    out[len] = 0;
    return out;
}

/* An integer value, or fallback when the key is missing or not a number. */
static inline int launcher_kv_get_int( const struct launcher_kv *kv, const char *key, int fallback )
{
    char value[32], *end;
    long n;

    if (!launcher_kv_get( kv, key, value, sizeof(value) ) || !value[0]) return fallback;
    n = strtol( value, &end, 10 );
    return *end ? fallback : (int)n;
}

/* Set key to value in place, add it at the end, or remove its line when value is NULL
 * (all of them, for a key written twice: the next would take effect instead).
 * Returns 0 when the result would not fit. */
static inline int launcher_kv_set( struct launcher_kv *kv, const char *key, const char *value )
{
    char line[1024];
    size_t start, end, len;
    int n;

    if (!value)
    {
        while (launcher_kv_find( kv, key, &start, &end ))
        {
            if (end < kv->size) end++;  /* the newline goes too */
            memmove( kv->text + start, kv->text + end, kv->size - end );
            kv->size -= end - start;
            kv->text[kv->size] = 0;
        }
        return 1;
    }
    n = snprintf( line, sizeof(line), "%s=%s", key, value );
    if (n < 0 || (size_t)n >= sizeof(line) || strpbrk( value, "\r\n" )) return 0;
    len = n;
    if (!launcher_kv_find( kv, key, &start, &end ))
    {
        start = end = kv->size;
        if (kv->size && kv->text[kv->size - 1] != '\n')
        {
            if (kv->size + 1 >= sizeof(kv->text)) return 0;
            kv->text[kv->size++] = '\n';
            start = end = kv->size;
        }
        if (kv->size + len + 1 >= sizeof(kv->text)) return 0;
        line[len++] = '\n';
    }
    if (kv->size - (end - start) + len >= sizeof(kv->text)) return 0;
    memmove( kv->text + start + len, kv->text + end, kv->size - end );
    memcpy( kv->text + start, line, len );
    kv->size = kv->size - (end - start) + len;
    kv->text[kv->size] = 0;
    return 1;
}

/* Whether any line holds more than spaces. */
static inline int launcher_kv_empty( const struct launcher_kv *kv )
{
    size_t i;

    for (i = 0; i < kv->size; i++)
        if (!isspace( (unsigned char)kv->text[i] )) return 0;
    return 1;
}

/* Write the file through a temporary one, so a failed write keeps the old file;
 * a file with nothing left in it is removed. */
static inline int launcher_kv_save( const struct launcher_kv *kv, const char *path )
{
    char temp[768];
    FILE *file;
    int ok;

    if (launcher_kv_empty( kv ))
    {
        if (!remove( path ) || !(file = fopen( path, "rb" ))) return 1;
        fclose( file );
        return 0;
    }
    if ((size_t)snprintf( temp, sizeof(temp), "%s.new", path ) >= sizeof(temp)) return 0;
    if (!(file = fopen( temp, "wb" ))) return 0;
    ok = fwrite( kv->text, 1, kv->size, file ) == kv->size;
    ok = !fclose( file ) && ok;
    /* FAT cannot rename over an existing file. */
    if (ok) remove( path );
    if (!ok || rename( temp, path ))
    {
        remove( temp );
        return 0;
    }
    return 1;
}

/* The settings of one program. -1 means the global setting applies. */
enum launcher_d3d_renderer
{
    LAUNCHER_D3D_WINE,
    LAUNCHER_D3D_DXVK,
    LAUNCHER_D3D_DXVK_VKD3D
};

enum launcher_graphics_driver
{
    LAUNCHER_GRAPHICS_NVC0,
    LAUNCHER_GRAPHICS_ZINK,
    LAUNCHER_GRAPHICS_COUNT
};

/* OpenAL, as a program's sound library: 0 what Windows has, the program's own
 * OpenAL32.dll or Wine's, as it would be on a PC. 1 OpenAL Soft's, which the
 * DLL repository carries, in place of the program's own: a game that asks OpenAL for 3D positions gets them
 * drawn for headphones (HRTF), with elevation, which DirectSound cannot do.
 * SOFT is the OpenAL Soft file alone, without HRTF, for a game that wants OpenAL
 * Soft's other behaviour but its own panning (or a card whose HRTF is not
 * wanted with a crossfeed profile on top). SOFT_HRTF_FULL is HRTF with a
 * filter for every sound: sharper places for several times the CPU. */
enum launcher_openal
{
    LAUNCHER_OPENAL_DEFAULT,
    LAUNCHER_OPENAL_SOFT_HRTF,
    LAUNCHER_OPENAL_SOFT_HRTF_FULL,
    LAUNCHER_OPENAL_SOFT,
    LAUNCHER_OPENAL_COUNT
};

/* DirectSound, for a 32-bit program: 0 Wine's, which mixes in software and
 * offers no 3D buffers of a sound card's and no EAX. 1 DSOAL's from the DLL
 * repository, which offers both and draws them through OpenAL Soft, for
 * headphones (HRTF), in full as OpenAL's or not. The last, without HRTF. */
enum launcher_directsound
{
    LAUNCHER_DIRECTSOUND_DEFAULT,
    LAUNCHER_DIRECTSOUND_DSOAL_HRTF,
    LAUNCHER_DIRECTSOUND_DSOAL_HRTF_FULL,
    LAUNCHER_DIRECTSOUND_DSOAL,
    LAUNCHER_DIRECTSOUND_COUNT
};
static const char *const launcher_graphics_labels[] =
    { "mesa-switch (nvc0)", "mesa-switch (Zink)" };
static const char *const launcher_graphics_values[] = { NULL, "zink" };

struct launcher_settings
{
    char title[128];  /* empty: the title from the program's resources */
    int hidden;       /* left out of the library */
    int verbose;      /* verbose traces */
    int profile;      /* the sampling profiler */
    int fast_sync;
    int fex;
    /* Which FEX the program runs on: 0 the DLL repository's, 1 the one
     * with Carafe's patches, 2 the experimental one on top of those
     * (carafe/dlls/fex-experimental), of fex_version or the newest installed. */
    int fex_carafe;
    char fex_version[32];
    int four_cores;
    int touch_magnifier;  /* a finger held on the touchscreen shows the screen around it enlarged */
    int touch_magnifier_delay;  /* milliseconds the finger stays still before it does */
    int touch_magnifier_zoom;   /* how many times it is enlarged */
    int lazy_file_views;  /* views of files read from the card on demand */
    /* A 32-bit program gets addresses up to 4 GB, as if its file had been
     * patched large address aware (dlls/ntdll/unix/virtual.c). */
    int large_address_aware;
    /* An OpenGL program is shown only the extensions a driver of the Quake 2
     * years had (dlls/opengl32/unix_wgl.c). */
    int gl_old_extensions;
    /* An OpenGL program's glFinish does not wait for the GPU (the same file). */
    int gl_no_finish;
    /* An OpenGL program that only knows 4:3 fills the screen, its world seen
     * wider and its menus in the middle (gl_widescreen.h). */
    int widescreen;
    /* gl-thread=1, which only nxvk, a runtime that is gone, acted on:
     * mesa-switch's EGL runs every context on Mesa's glthread. Kept so a
     * program's file keeps its line. */
    int gl_thread;
    /* What the program is told of memory, in MB, 0 for what it is told
     * without: the video memory its graphics card has (win32u's GPU in the
     * registry, which WMI's Win32_VideoController gives on, and the WGL
     * renderer wined3d asks; 1 GB without) and the memory Windows says the
     * machine has (GlobalMemoryStatusEx, dlls/ntdll/unix). The console's
     * memory is the CPU's and the GPU's both: nothing is set aside for
     * either, only what is reported changes. Values from the lists below. */
    int video_memory_mb;
    int memory_mb;
    /* Carafe's two ways with threads, off unless asked for: its orchestrator
     * lays the busy threads out over the cores (source/orchestrator.c), and a
     * program thread waits for a runtime lock one priority higher
     * (source/carafe_lock_boost.c). */
    int orchestrator;
    int lock_boost;
    /* Carafe's server thread pool: with Horizon synchronization, the program's
     * threads share a few server threads instead of having one each
     * (dlls/ntdll/unix/horizon.c). Off unless asked for. */
    int server_pool;
    int language;     /* of console_languages; 0 follows the console */
    int framebuffer;  /* 1: windows go to the framebuffer, 0: through the compositor */
    /* A display mode of the program's own: -1 the shared setting, 0 the whole
     * picture with black bars, 1 filling the screen with its edges cropped,
     * 2 stretched to it, 3 at its own size in the middle. */
    int picture_mode;
    /* win32u's emulation of a display mode the program asks for (its OpenGL
     * drawn into a framebuffer object that an internal context blits to the
     * window): 0 the shared setting, 1 on, -1 off. Zero is the shared setting
     * so that settings nobody filled in leave it alone. */
    int mode_emulation;
    /* How mesa-switch draws OpenGL: through nvc0 (the default) or through
     * Zink on NVK (source/runtime.c). */
    enum launcher_graphics_driver graphics_driver;
    enum launcher_d3d_renderer d3d;
    enum dxvk_source dxvk_source;
    char vkd3d_version[32];
    char dxvk_version[32]; /* empty: newest installed release */
    int dxvk_hud;
    int frame_limit;
    int vsync;
    /* Low latency, as NVIDIA's Reflex: an OpenGL program's thread waits after
     * a frame for the next to be shown just in time (source/low_latency.c),
     * and wined3d and DXVK queue one frame ahead, not three. */
    int low_latency;
    /* Automatic refresh rate: in handheld mode the panel's rate follows the
     * program's frame rate in steps of 5 Hz (refresh_auto.h, saltynx.c). */
    int auto_refresh;
    int lsfg_enabled;
    int lsfg_performance;
    int lsfg_flow;
    /* Frame generation (framegen.c), for a Vulkan or Direct3D program
     * (vulkan.c) and an OpenGL one (winnx_gl_present.h), whose key it was
     * first: frames made between its own; 1 for every frame, the program held
     * to half the screen's rate, 2 while it is slower than the screen. */
    int gl_framegen;
    int motion_blur;    /* of its pictures: 0 off, 1 light, 2 medium, 3 strong */
    int framegen_depth; /* it looks at the game's depth buffer */
    int framegen_depth_adjust[FRAMEGEN_DEPTH_KEYS]; /* and what is said of that by hand (framegen_depth_keys.h) */
    /* Ambient occlusion out of the game's depth buffer (gl_ao.h): 0 off, 1 low,
     * 2 medium; and to look at it alone (1), or at how far away things are (2). */
    int ambient_occlusion;
    int ambient_occlusion_view;
    /* Scanlines over the finished picture (scanlines.h): how strong, 0 none,
     * and whether they are far apart. */
    int scanlines;
    int scanlines_coarse;
    /* Film grain under them: 0 none, else as strong as scanlines' labels say. */
    int film_grain;
    /* The screen's edges over all of them: a vignette, strong as those, and how large round corners are. */
    int vignette;
    int rounded_corners;
    int bloom;          /* what is bright shines onto what is round it (gl_bloom.h): 0 off, likewise */
    int distance_fog;   /* over what is far away in an OpenGL program's world (gl_fog.h): 0 off, likewise */
    int bump_mapping;   /* what textures paint has a relief (look.h): 0 off, likewise */
    int clarity;        /* what differs from its surroundings does more (gl_look.h): 0 off, likewise */
    int trails;         /* what moves leaves an echo behind, likewise */
    int upscaling;
    int upscaling_sharpness;
    int sharpness_by_depth;     /* FSR's sharpening fades with distance */
    int anti_aliasing;  /* drawn over an OpenGL program's frame at its swap (gl_postfx.h) */
    /* The stairsteps CMAA2 smooths, its own presets from Intel's CMAA2 2.3
     * (gl_postfx.h): higher catches fainter edges and is slower. 0 when the
     * setting is absent, which is the high preset it has always had. */
    int anti_aliasing_threshold;
    /* CMAA2's colour edge path (1) instead of luma (0), and its extra
     * sharpening; FXAA's quality, 0 the one it has always had. */
    int anti_aliasing_color_edges;
    int anti_aliasing_sharpening;
    int fxaa_quality;
    /* A render resolution forced on an OpenGL program, whatever its own menu
     * says (gl_render_scale.h): launcher_render_resolution_values', 0 its own. */
    int render_resolution;
    /* Texture filtering the drivers give the program's samplers, through
     * NOUVEAU_SWITCH_TEX_ANISO and NOUVEAU_SWITCH_TEX_HQ, which mesa-switch's
     * nvc0 and NVK read (source/runtime.c): the anisotropic
     * filtering of launcher_anisotropy_values, 0 the program's own; and 1
     * for high quality, without the trilinear optimization they give 2x to
     * 10x anisotropy. */
    int anisotropy;
    int texture_hq;
    /* 1 for a negative LOD bias of the program's samplers made 0
     * (NOUVEAU_SWITCH_TEX_CLAMP_LOD_BIAS), as DXVK's clampNegativeLodBias, for
     * OpenGL and Vulkan alike. */
    int texture_clamp_lod_bias;
    /* The voicing of the program's sound (audio_unix.c): 0 the launcher's
     * setting for every program, else launcher_audio_profile_values'. */
    int audio_profile;
    /* Which OpenAL the program's sound goes through (runtime.c): the one
     * Windows would have, or OpenAL Soft's from the DLL repository, which
     * draws 3D sound for headphones. See enum launcher_openal. */
    int openal;
    /* Whose DirectSound the program gets: enum launcher_directsound. */
    int directsound;
    /* Whether the program's own keys apply over the shared ones: -1 they do
     * when it has a file of them, which is what a card written before this
     * setting existed means; 0 Autorun's keys alone, the file kept for when it
     * is turned on again. */
};

enum {
    LAUNCHER_FRAME_LIMIT_COUNT = 8,
    LAUNCHER_HUD_COUNT = 4,
    LAUNCHER_UPSCALING_COUNT = 3,
    LAUNCHER_ANTI_ALIASING_COUNT = 3,
    LAUNCHER_AA_THRESHOLD_COUNT = 4,
    LAUNCHER_FXAA_COUNT = 4,
    LAUNCHER_SCANLINES_COUNT = 4,
    LAUNCHER_GL_FRAMEGEN_COUNT = 3,
    LAUNCHER_MOTION_BLUR_COUNT = 4,
    LAUNCHER_AMBIENT_OCCLUSION_COUNT = 5,
    LAUNCHER_RENDER_RESOLUTION_COUNT = 5,
    LAUNCHER_ANISOTROPY_COUNT = 6,
    LAUNCHER_AUDIO_PROFILE_COUNT = 5,
    LAUNCHER_SHARPNESS_COUNT = 6
};
static const int launcher_frame_limits[] = { 0, 30, 40, 45, 60, 75, 90, 120 };
static const char *const launcher_frame_limit_labels[] =
    { "Off", "30", "40", "45", "60", "75", "90", "120" };
static const char *const launcher_hud_labels[] = { "Disabled", "FPS", "Compact", "Full" };
static const char *const launcher_hud_values[] =
    { "0", "fps", "api,fps,frametimes", "version,api,devinfo,fps,memory,frametimes,compiler" };
static const char *const launcher_lsfg_flow_labels[] = { "12.5%", "25%", "50%" };
static const char *const launcher_lsfg_flow_values[] = { "0.125", "0.25", "0.5" };
static const char *const launcher_upscaling_labels[] = { "Off (Bilinear)", "FSR 1.0", "Integer" };
static const char *const launcher_upscaling_values[] = { "off", "fsr", "integer" };
static const int launcher_touch_magnifier_delays[] = { 200, 250, TOUCH_LOUPE_DELAY_DEFAULT_MS, 500, 750, 1000 };
static const char *const launcher_touch_magnifier_delay_labels[] =
    { "0.2 s", "0.25 s", "0.35 s", "0.5 s", "0.75 s", "1 s" };
enum { LAUNCHER_TOUCH_MAGNIFIER_DELAY_COUNT = 6, LAUNCHER_TOUCH_MAGNIFIER_ZOOM_COUNT = 3 };
static const char *const launcher_touch_magnifier_zoom_labels[] = { "2x", "3x", "4x" };  /* from TOUCH_LOUPE_ZOOM_MIN */
static const char *const launcher_sharpness_labels[] = { "0%", "20%", "40%", "60%", "80%", "100%" };
static const char *const launcher_anti_aliasing_labels[] = { "Off", "FXAA", "CMAA2" };
/* CMAA2's edge threshold: Intel's four quality presets, high (0.07) first as
 * what there always was. */
static const char *const launcher_aa_threshold_labels[] = { "High", "Ultra", "Medium", "Low" };
static const char *const launcher_aa_threshold_values[] = { NULL, "ultra", "medium", "low" };
static const float launcher_aa_thresholds[] = { 0.07f, 0.05f, 0.10f, 0.15f };
/* FXAA 3.11's quality presets: what it has always had (12), and three
 * either side, fewest steps to most. */
static const char *const launcher_fxaa_labels[] = { "Default (12)", "Fast (10)", "High (13)", "Highest (15)" };
static const char *const launcher_fxaa_values[] = { NULL, "10", "13", "15" };
static const int launcher_fxaa_presets[] = { 12, 10, 13, 15 };
/* Frame generation: off, locked at half the screen's rate (gl-framegen=1 as it
 * was first written), or adaptive. */
static const char *const launcher_gl_framegen_labels[] = { "Disabled", "2x, locked (30 to 60)", "Adaptive" };
static const char *const launcher_gl_framegen_values[] = { NULL, "1", "adaptive" };
static const char *const launcher_motion_blur_labels[] = { "Off", "Light", "Medium", "Strong" };
static const char *const launcher_motion_blur_values[] = { NULL, "light", "medium", "strong" };
static const char *const launcher_ambient_occlusion_labels[] = { "Off", "Low", "Medium", "High", "Ultra" };
static const char *const launcher_ambient_occlusion_values[] = { NULL, "low", "medium", "high", "ultra" };
static const char *const launcher_ambient_occlusion_views[] = { NULL, "shade", "distance" };
static const char *const launcher_scanlines_labels[] = { "Off", "Light", "Medium", "Strong" };
static const char *const launcher_scanlines_values[] = { NULL, "light", "medium", "strong" };
/* As many as those. */
static const char *const launcher_corners_labels[] = { "Off", "Small", "Medium", "Large" };
static const char *const launcher_corners_values[] = { NULL, "small", "medium", "large" };
static const char *const launcher_scanline_spacing_labels[] = { "Fine", "Coarse" };
static const char *const launcher_anti_aliasing_values[] = { "off", "fxaa", "cmaa2" };
static const char *const launcher_render_resolution_labels[] =
    { "Program's own", "640 x 360", "854 x 480", "960 x 540", "1024 x 576" };
static const char *const launcher_render_resolution_values[] = { NULL, "640x360", "854x480", "960x540", "1024x576" };
static const char *const launcher_anisotropy_labels[] = { "Application", "Off", "2x", "4x", "8x", "16x" };
static const char *const launcher_anisotropy_values[] = { NULL, "off", "2x", "4x", "8x", "16x" };
/* NOUVEAU_SWITCH_TEX_ANISO's value for each: N:1, 1 for none. */
static const int launcher_anisotropy_levels[] = { 0, 1, 2, 4, 8, 16 };
static const char *const launcher_audio_profile_labels[] =
    { "Settings default", "Neutral", "Automatic (by output)", "Headphones (crossfeed)", "Handheld speakers" };
static const char *const launcher_audio_profile_values[] = { "-", "neutral", "auto", "headphones", "speakers" };
/* OpenAL, for a game that asks for it: Windows' own (the game's OpenAL32.dll
 * or Wine's), or OpenAL Soft's from the DLL repository, with or without its
 * headphone rendering. */
static const char *const launcher_openal_labels[] =
    { "Automatic", "OpenAL Soft (HRTF, headphones)",
      "OpenAL Soft (full HRTF, more CPU)", "OpenAL Soft (no HRTF)" };
static const char *const launcher_openal_values[] = { NULL, "soft-hrtf", "soft-hrtf-full", "soft" };
static const char *const launcher_directsound_labels[] =
    { "Automatic", "3D sound and EAX (HRTF, headphones)",
      "3D sound and EAX (full HRTF, more CPU)", "3D sound and EAX (no HRTF)" };
static const char *const launcher_directsound_values[] = { NULL, "dsoal-hrtf", "dsoal-hrtf-full", "dsoal" };
static const float launcher_sharpness_values[] = { 0.0f, 0.2f, 0.4f, 0.6f, 0.8f, 1.0f };

static inline int launcher_dxvk_config( const struct launcher_settings *settings, char *out, size_t size )
{
    int length;

    if (settings->frame_limit < 0 || settings->frame_limit >= LAUNCHER_FRAME_LIMIT_COUNT ||
        settings->dxvk_hud < 0 || settings->dxvk_hud >= LAUNCHER_HUD_COUNT) return 0;
    length = snprintf( out, size, "dxgi.syncInterval = %d\nd3d9.presentInterval = %d\n",
                       !!settings->vsync, !!settings->vsync );
    if (length < 0 || (size_t)length >= size) return 0;
    /* Low latency: one frame queued ahead of the GPU, not the three D3D lets
     * a game have. A maxFrameLatency among the game's DXVK options comes later
     * and wins. */
    if (settings->low_latency)
    {
        int extra = snprintf( out + length, size - length, "dxgi.maxFrameLatency = 1\nd3d9.maxFrameLatency = 1\n" );
        if (extra < 0 || (size_t)extra >= size - length) return 0;
        length += extra;
    }
    if (settings->dxvk_hud)
    {
        int extra = snprintf( out + length, size - length, "dxvk.enableDescriptorBuffer = False\n" );
        if (extra < 0 || (size_t)extra >= size - length) return 0;
        length += extra;
    }
    if (settings->frame_limit)
    {
        int extra = snprintf( out + length, size - length,
                              "dxgi.maxFrameRate = %d\nd3d9.maxFrameRate = %d\ndxvk.maxFrameRate = %d\n",
                              launcher_frame_limits[settings->frame_limit],
                              launcher_frame_limits[settings->frame_limit],
                              launcher_frame_limits[settings->frame_limit] );
        if (extra < 0 || (size_t)extra >= size - length) return 0;
        length += extra;
    }
    /* The Video memory setting told only Windows, OpenGL and Wine's Direct3D:
     * DXVK reports its own, from the Vulkan heap. The same figure for it, which
     * a dxgi.maxDeviceMemory or d3d9.maxAvailableMemory among the game's DXVK
     * options, coming later, still overrides. */
    if (settings->video_memory_mb > 0)
    {
        int extra = snprintf( out + length, size - length, "dxgi.maxDeviceMemory = %d\nd3d9.maxAvailableMemory = %d\n",
                              settings->video_memory_mb, settings->video_memory_mb );
        if (extra < 0 || (size_t)extra >= size - length) return 0;
        length += extra;
    }
    return 1;
}

/* The dxvk.conf beside the program goes after the launcher's lines. Without
 * DXVK_CONFIG_FILE that is the one file DXVK reads, games are set up with one,
 * and a later line wins over an earlier one and over DXVK's own profile for the
 * game. Naming only the launcher's file dropped The Sims 2's: DXVK's profile
 * then reported 2 GB of video memory on a 1.5 GB heap, which the game filled
 * in five seconds. Returns 0 when both do not fit. */
static inline int launcher_dxvk_config_add( char *out, size_t size, const char *game, size_t game_size )
{
    size_t length = strlen( out );

    if (!game_size) return 1;
    if (length + game_size + 2 > size) return 0;
    memcpy( out + length, game, game_size );
    length += game_size;
    if (out[length - 1] != '\n') out[length++] = '\n';
    out[length] = 0;
    return 1;
}

static inline const char *launcher_dxvk_directory( unsigned short machine, enum dxvk_source source )
{
    static const char *const directories[DXVK_SOURCE_COUNT][2] =
    {
        { "dxvk", "dxvk64" },
        { "dxvk-sarek", "dxvk-sarek64" },
        { "dxvk-gplasync", "dxvk-gplasync64" },
        { "dxvk-carafe", "dxvk-carafe64" }
    };

    if (source < 0 || source >= DXVK_SOURCE_COUNT) return NULL;
    if (machine == 0x014c) return directories[source][0];
    if (machine == 0x8664) return directories[source][1];
    return NULL;
}

static inline int launcher_dxvk_version_valid( const char *version )
{
    const unsigned char *p = (const unsigned char *)version;

    if (!p || !isalnum( *p )) return 0;
    for (; *p; p++)
        if (!isalnum( *p ) && *p != '.' && *p != '-' && *p != '_') return 0;
    return p - (const unsigned char *)version < 32 && isalnum( p[-1] );
}

static inline int launcher_dxvk_version_selectable( const char *version )
{
    char *end;
    unsigned long major;

    if (!launcher_dxvk_version_valid( version )) return 0;
    major = strtoul( version, &end, 10 );
    return end != version && major >= 1;
}

static inline int launcher_dxvk_vkd3d_compatible( enum dxvk_source source, const char *version )
{
    char *end, *minor_start;
    unsigned long major, minor;

    if ((source != DXVK_SOURCE_OFFICIAL && source != DXVK_SOURCE_GPLASYNC && source != DXVK_SOURCE_CARAFE) ||
        !launcher_dxvk_version_valid( version )) return 0;
    major = strtoul( version, &end, 10 );
    if (end == version || *end != '.') return 0;
    minor_start = end + 1;
    minor = strtoul( minor_start, &end, 10 );
    if (end == minor_start) return 0;
    return major > 2 || (major == 2 && minor >= 1);
}

static inline int launcher_dxvk_version_directory( unsigned short machine, enum dxvk_source source, const char *version,
                                                   char *out, size_t size )
{
    const char *base = launcher_dxvk_directory( machine, source );
    int length;

    if (!base || !out || !size || (version && version[0] && !launcher_dxvk_version_valid( version ))) return 0;
    if (version && version[0]) length = snprintf( out, size, "%s\\versions\\%s", base, version );
    else length = snprintf( out, size, "%s", base );
    return length >= 0 && (size_t)length < size;
}

static inline int launcher_vkd3d_version_directory( unsigned short machine, const char *version,
                                                   char *out, size_t size )
{
    const char *base = machine == 0x014c ? "vkd3d" : machine == 0x8664 ? "vkd3d64" : NULL;
    int length;

    if (!base || !out || !size || (version && version[0] && !launcher_dxvk_version_valid( version ))) return 0;
    if (version && version[0]) length = snprintf( out, size, "%s\\versions\\%s", base, version );
    else length = snprintf( out, size, "%s", base );
    return length >= 0 && (size_t)length < size;
}

static inline int launcher_settings_path( const char *exe_path, char *out, size_t size )
{
    size_t len = strlen( exe_path ), suffix_size = sizeof(".wine-nx.txt");

    if (len < 4 || strcasecmp( exe_path + len - 4, ".exe" ) || len - 4 + suffix_size > size) return 0;
    memcpy( out, exe_path, len - 4 );
    memcpy( out + len - 4, ".wine-nx.txt", suffix_size );
    return 1;
}

static inline int launcher_settings_on_usb( const char *exe_path )
{
    return exe_path && !strncasecmp( exe_path, "ums", 3 ) && isdigit( (unsigned char)exe_path[3] ) &&
           exe_path[4] == ':';
}

static inline int launcher_program_settings_path( const char *runtime_dir, const char *exe_path,
                                                  char *out, size_t size )
{
    unsigned long long hash = 1469598103934665603ULL;
    const unsigned char *p;
    int length;

    if (!launcher_settings_on_usb( exe_path )) return launcher_settings_path( exe_path, out, size );
    if (!runtime_dir || !runtime_dir[0]) return 0;
    for (p = (const unsigned char *)exe_path; *p; p++)
    {
        unsigned char c = *p == '\\' ? '/' : (unsigned char)tolower( *p );

        hash ^= c;
        hash *= 1099511628211ULL;
    }
    length = snprintf( out, size, "%s%sprogram-settings/%016llx.wine-nx.txt", runtime_dir,
                       runtime_dir[strlen( runtime_dir ) - 1] == '/' ? "" : "/", hash );
    return length >= 0 && (size_t)length < size;
}

static const int launcher_video_memory_values[] = { 0, 128, 256, 512, 1024, 2048, 3072 };
static const int launcher_memory_values[] = { 0, 512, 1024, 1536, 2048, 3072 };
#define LAUNCHER_VIDEO_MEMORY_COUNT (sizeof(launcher_video_memory_values) / sizeof(launcher_video_memory_values[0]))
#define LAUNCHER_MEMORY_COUNT (sizeof(launcher_memory_values) / sizeof(launcher_memory_values[0]))

/* The index of mb in values, or -1 when it is none of them. */
static inline int launcher_memory_index( const int *values, unsigned int count, int mb )
{
    unsigned int i;

    for (i = 0; i < count; i++) if (values[i] == mb) return (int)i;
    return -1;
}

/* A memory size in MB from key, one of values, or 0. */
static inline int launcher_memory_setting( const struct launcher_kv *kv, const char *key,
                                           const int *values, unsigned int count )
{
    char value[16], *end;
    long mb;

    if (!launcher_kv_get( kv, key, value, sizeof(value) )) return 0;
    mb = strtol( value, &end, 10 );
    if (end == value || *end || mb <= 0 || mb > 65536) return 0;
    return launcher_memory_index( values, count, (int)mb ) >= 0 ? (int)mb : 0;
}

static inline int launcher_setting_state( const struct launcher_kv *kv, const char *key )
{
    char value[16];

    if (!launcher_kv_get( kv, key, value, sizeof(value) )) return -1;
    if (!strcmp( value, "1" ) || !strcasecmp( value, "on" )) return 1;
    if (!strcmp( value, "0" ) || !strcasecmp( value, "off" )) return 0;
    return -1;
}

static inline void launcher_settings_read( const struct launcher_kv *kv, struct launcher_settings *settings )
{
    char value[64];

    if (!launcher_kv_get( kv, "title", settings->title, sizeof(settings->title) )) settings->title[0] = 0;
    settings->hidden = launcher_setting_state( kv, "hidden" ) == 1;
    settings->verbose = launcher_setting_state( kv, "verbose" );
    settings->profile = launcher_setting_state( kv, "profile" );
    settings->fast_sync = launcher_kv_get( kv, "sync", value, sizeof(value) ) && !strcasecmp( value, "horizon" );
    settings->fex = !launcher_kv_get( kv, "cpu", value, sizeof(value) ) || strcasecmp( value, "box64" );
    settings->fex_carafe = !launcher_kv_get( kv, "fex-build", value, sizeof(value) ) ? 0 :
                           !strcasecmp( value, "carafe" ) ? 1 : !strcasecmp( value, "experimental" ) ? 2 : 0;
    settings->fex_version[0] = 0;
    if (settings->fex_carafe && launcher_kv_get( kv, "fex-version", value, sizeof(value) ) &&
        launcher_dxvk_version_valid( value ))
        memcpy( settings->fex_version, value, strlen( value ) + 1 );
    settings->four_cores = launcher_setting_state( kv, "four-cores" ) != 0;
    settings->touch_magnifier = launcher_setting_state( kv, "touch-magnifier" ) == 1;
    settings->touch_magnifier_delay = launcher_kv_get_int( kv, "touch-magnifier-delay", TOUCH_LOUPE_DELAY_DEFAULT_MS );
    if (settings->touch_magnifier_delay < TOUCH_LOUPE_DELAY_MIN_MS ||
        settings->touch_magnifier_delay > TOUCH_LOUPE_DELAY_MAX_MS)
        settings->touch_magnifier_delay = TOUCH_LOUPE_DELAY_DEFAULT_MS;
    settings->touch_magnifier_zoom = launcher_kv_get_int( kv, "touch-magnifier-zoom", TOUCH_LOUPE_ZOOM_DEFAULT );
    if (settings->touch_magnifier_zoom < TOUCH_LOUPE_ZOOM_MIN || settings->touch_magnifier_zoom > TOUCH_LOUPE_ZOOM_MAX)
        settings->touch_magnifier_zoom = TOUCH_LOUPE_ZOOM_DEFAULT;
    settings->lazy_file_views = launcher_setting_state( kv, "lazy-file-views" ) == 1;
    settings->large_address_aware = launcher_setting_state( kv, "large-address-aware" ) == 1;
    settings->gl_old_extensions = launcher_setting_state( kv, "gl-old-extensions" ) == 1;
    settings->gl_no_finish = launcher_setting_state( kv, "gl-no-finish" ) == 1;
    settings->widescreen = launcher_setting_state( kv, "widescreen" ) == 1;
    settings->gl_thread = launcher_setting_state( kv, "gl-thread" ) == 1;
    settings->video_memory_mb = launcher_memory_setting( kv, "video-memory", launcher_video_memory_values,
                                                         LAUNCHER_VIDEO_MEMORY_COUNT );
    settings->memory_mb = launcher_memory_setting( kv, "memory", launcher_memory_values, LAUNCHER_MEMORY_COUNT );
    settings->orchestrator = launcher_setting_state( kv, "orchestrator" ) == 1;
    settings->lock_boost = launcher_setting_state( kv, "lock-boost" ) == 1;
    settings->server_pool = launcher_setting_state( kv, "server-pool" ) == 1;
    settings->language = launcher_kv_get( kv, "language", value, sizeof(value) ) ? console_language_find( value ) : 0;
    settings->framebuffer = -1;
    if (launcher_kv_get( kv, "windows", value, sizeof(value) ))
    {
        if (!strcasecmp( value, "framebuffer" )) settings->framebuffer = 1;
        else if (!strcasecmp( value, "compositor" )) settings->framebuffer = 0;
    }
    settings->picture_mode = -1;
    if (launcher_kv_get( kv, "picture", value, sizeof(value) ))
    {
        if (!strcasecmp( value, "whole" )) settings->picture_mode = 0;
        else if (!strcasecmp( value, "edges" )) settings->picture_mode = 1;
        else if (!strcasecmp( value, "stretched" )) settings->picture_mode = 2;
        else if (!strcasecmp( value, "own-size" )) settings->picture_mode = 3;
    }
    {
        int emulation = launcher_setting_state( kv, "mode-emulation" );

        settings->mode_emulation = emulation < 0 ? 0 : emulation ? 1 : -1;
    }
    settings->graphics_driver = LAUNCHER_GRAPHICS_NVC0;
    if (launcher_kv_get( kv, "graphics-driver", value, sizeof(value) ) ||
        launcher_kv_get( kv, "gl-driver", value, sizeof(value) ))  /* the key it had first */
    {
        /* nxvk, a second runtime that is gone, was Zink on NVK: Zink now. */
        if (!strcasecmp( value, "zink" ) || !strcasecmp( value, "nxvk" ))
            settings->graphics_driver = LAUNCHER_GRAPHICS_ZINK;
    }
    if (!launcher_kv_get( kv, "d3d", value, sizeof(value) ) &&
        !launcher_kv_get( kv, "d3d9", value, sizeof(value) )) value[0] = 0;
    settings->d3d = !strcasecmp( value, "wine" ) ? LAUNCHER_D3D_WINE :
                    !strcasecmp( value, "dxvk" ) || !strcasecmp( value, "dxvk+vkd3d" ) ?
                    LAUNCHER_D3D_DXVK_VKD3D : LAUNCHER_D3D_DXVK;
    settings->dxvk_source = DXVK_SOURCE_OFFICIAL;
    if (launcher_kv_get( kv, "dxvk-source", value, sizeof(value) ))
    {
        if (!strcasecmp( value, "sarek" )) settings->dxvk_source = DXVK_SOURCE_SAREK;
        else if (!strcasecmp( value, "gplasync" )) settings->dxvk_source = DXVK_SOURCE_GPLASYNC;
        else if (!strcasecmp( value, "carafe" )) settings->dxvk_source = DXVK_SOURCE_CARAFE;
    }
    settings->vkd3d_version[0] = 0;
    if (launcher_kv_get( kv, "vkd3d-version", value, sizeof(value) ) && launcher_dxvk_version_valid( value ))
        memcpy( settings->vkd3d_version, value, strlen( value ) + 1 );
    settings->dxvk_version[0] = 0;
    if (launcher_kv_get( kv, "dxvk-version", value, sizeof(value) ) && launcher_dxvk_version_valid( value ))
        memcpy( settings->dxvk_version, value, strlen( value ) + 1 );
    if (settings->d3d == LAUNCHER_D3D_DXVK_VKD3D &&
        (settings->dxvk_source == DXVK_SOURCE_SAREK ||
         (settings->dxvk_version[0] && !launcher_dxvk_vkd3d_compatible( settings->dxvk_source,
                                                                          settings->dxvk_version ))))
    {
        settings->dxvk_source = DXVK_SOURCE_OFFICIAL;
        settings->dxvk_version[0] = 0;
    }
    settings->dxvk_hud = 0;
    if (launcher_kv_get( kv, "dxvk-hud", value, sizeof(value) ))
        for (int i = 1; i < LAUNCHER_HUD_COUNT; i++)
            if (!strcasecmp( value, launcher_hud_values[i] )) settings->dxvk_hud = i;
    settings->frame_limit = 0;
    if (launcher_kv_get( kv, "frame-limit", value, sizeof(value) ))
        for (int i = 1; i < LAUNCHER_FRAME_LIMIT_COUNT; i++)
            if (!strcasecmp( value, launcher_frame_limit_labels[i] )) settings->frame_limit = i;
    settings->vsync = launcher_setting_state( kv, "vsync" ) != 0;
    settings->low_latency = launcher_setting_state( kv, "low-latency" ) != 0;
    settings->auto_refresh = launcher_setting_state( kv, "auto-refresh" ) == 1;
    settings->lsfg_enabled = launcher_setting_state( kv, "lsfg" ) == 1;
    settings->lsfg_performance = launcher_setting_state( kv, "lsfg-performance" ) != 0;
    settings->gl_framegen = 0;
    if (launcher_kv_get( kv, "gl-framegen", value, sizeof(value) ))
        settings->gl_framegen = !strcasecmp( value, "adaptive" ) ? 2 : launcher_setting_state( kv, "gl-framegen" ) == 1;
    settings->framegen_depth = launcher_kv_get( kv, "framegen-depth", value, sizeof(value) ) && !strcmp( value, "1" );
    for (int i = 0; i < FRAMEGEN_DEPTH_KEYS; i++)
        settings->framegen_depth_adjust[i] = launcher_kv_get( kv, framegen_depth_keys[i].key, value, sizeof(value) ) ?
                                             framegen_depth_choice( i, value ) : 0;
    settings->motion_blur = 0;
    if (launcher_kv_get( kv, "motion-blur", value, sizeof(value) ))
        for (int i = 1; i < LAUNCHER_MOTION_BLUR_COUNT; i++)
            if (!strcasecmp( value, launcher_motion_blur_values[i] )) settings->motion_blur = i;
    settings->ambient_occlusion = settings->ambient_occlusion_view = 0;
    if (launcher_kv_get( kv, "ambient-occlusion", value, sizeof(value) ))
        for (int i = 1; i < LAUNCHER_AMBIENT_OCCLUSION_COUNT; i++)
            if (!strcasecmp( value, launcher_ambient_occlusion_values[i] )) settings->ambient_occlusion = i;
    if (launcher_kv_get( kv, "ambient-occlusion-view", value, sizeof(value) ))
        for (int i = 1; i < 3; i++)
            if (!strcasecmp( value, launcher_ambient_occlusion_views[i] )) settings->ambient_occlusion_view = i;
    settings->scanlines = 0;
    if (launcher_kv_get( kv, "scanlines", value, sizeof(value) ))
        for (int i = 1; i < LAUNCHER_SCANLINES_COUNT; i++)
            if (!strcasecmp( value, launcher_scanlines_values[i] )) settings->scanlines = i;
    settings->film_grain = 0;
    if (launcher_kv_get( kv, "film-grain", value, sizeof(value) ))
        for (int i = 1; i < LAUNCHER_SCANLINES_COUNT; i++)
            if (!strcasecmp( value, launcher_scanlines_values[i] )) settings->film_grain = i;
    settings->vignette = settings->rounded_corners = 0;
    if (launcher_kv_get( kv, "vignette", value, sizeof(value) ))
        for (int i = 1; i < LAUNCHER_SCANLINES_COUNT; i++)
            if (!strcasecmp( value, launcher_scanlines_values[i] )) settings->vignette = i;
    if (launcher_kv_get( kv, "rounded-corners", value, sizeof(value) ))
        for (int i = 1; i < LAUNCHER_SCANLINES_COUNT; i++)
            if (!strcasecmp( value, launcher_corners_values[i] )) settings->rounded_corners = i;
    settings->bloom = 0;
    if (launcher_kv_get( kv, "bloom", value, sizeof(value) ))
        for (int i = 1; i < LAUNCHER_SCANLINES_COUNT; i++)
            if (!strcasecmp( value, launcher_scanlines_values[i] )) settings->bloom = i;
    settings->distance_fog = 0;
    if (launcher_kv_get( kv, "distance-fog", value, sizeof(value) ))
        for (int i = 1; i < LAUNCHER_SCANLINES_COUNT; i++)
            if (!strcasecmp( value, launcher_scanlines_values[i] )) settings->distance_fog = i;
    settings->scanlines_coarse = launcher_kv_get( kv, "scanline-spacing", value, sizeof(value) ) &&
                                 !strcasecmp( value, "coarse" );
    settings->lsfg_flow = 1;
    if (launcher_kv_get( kv, "lsfg-flow", value, sizeof(value) ))
        for (int i = 0; i < 3; i++)
            if (!strcasecmp( value, launcher_lsfg_flow_values[i] )) settings->lsfg_flow = i;
    settings->upscaling = 0;
    if (launcher_kv_get( kv, "upscaling", value, sizeof(value) ) ||
        launcher_kv_get( kv, "upscale", value, sizeof(value) ))
    {
        for (int i = 0; i < LAUNCHER_UPSCALING_COUNT; i++)
            if (!strcasecmp( value, launcher_upscaling_values[i] )) settings->upscaling = i;
        if (!strcasecmp( value, "1" )) settings->upscaling = 1;
        else if (!strcasecmp( value, "2" )) settings->upscaling = 2;
    }
    settings->clarity = settings->trails = settings->bump_mapping = 0;
    if (launcher_kv_get( kv, "bump-mapping", value, sizeof(value) ))
        for (int i = 1; i < LAUNCHER_SCANLINES_COUNT; i++)
            if (!strcasecmp( value, launcher_scanlines_values[i] )) settings->bump_mapping = i;
    if (launcher_kv_get( kv, "clarity", value, sizeof(value) ))
        for (int i = 1; i < LAUNCHER_SCANLINES_COUNT; i++)
            if (!strcasecmp( value, launcher_scanlines_values[i] )) settings->clarity = i;
    if (launcher_kv_get( kv, "trails", value, sizeof(value) ))
        for (int i = 1; i < LAUNCHER_SCANLINES_COUNT; i++)
            if (!strcasecmp( value, launcher_scanlines_values[i] )) settings->trails = i;
    settings->sharpness_by_depth = launcher_kv_get( kv, "sharpness-by-depth", value, sizeof(value) ) && !strcmp( value, "1" );
    settings->upscaling_sharpness = 2;
    if (launcher_kv_get( kv, "upscaling-sharpness", value, sizeof(value) ) ||
        launcher_kv_get( kv, "sharpness", value, sizeof(value) ))
    {
        for (int i = 0; i < LAUNCHER_SHARPNESS_COUNT; i++)
            if (!strcasecmp( value, launcher_sharpness_labels[i] )) settings->upscaling_sharpness = i;
    }
    settings->anti_aliasing = 0;
    if (launcher_kv_get( kv, "anti-aliasing", value, sizeof(value) ))
        for (int i = 0; i < LAUNCHER_ANTI_ALIASING_COUNT; i++)
            if (!strcasecmp( value, launcher_anti_aliasing_values[i] )) settings->anti_aliasing = i;
    settings->anti_aliasing_threshold = 0;
    if (launcher_kv_get( kv, "anti-aliasing-threshold", value, sizeof(value) ))
        for (int i = 1; i < LAUNCHER_AA_THRESHOLD_COUNT; i++)
            if (!strcasecmp( value, launcher_aa_threshold_values[i] )) settings->anti_aliasing_threshold = i;
    settings->anti_aliasing_color_edges = 0;
    if (launcher_kv_get( kv, "anti-aliasing-edges", value, sizeof(value) ))
        settings->anti_aliasing_color_edges = !strcasecmp( value, "color" );
    settings->anti_aliasing_sharpening = 0;
    if (launcher_kv_get( kv, "anti-aliasing-sharpening", value, sizeof(value) ))
        settings->anti_aliasing_sharpening = !strcasecmp( value, "1" );
    settings->fxaa_quality = 0;
    if (launcher_kv_get( kv, "fxaa", value, sizeof(value) ))
        for (int i = 1; i < LAUNCHER_FXAA_COUNT; i++)
            if (!strcasecmp( value, launcher_fxaa_values[i] )) settings->fxaa_quality = i;
    settings->render_resolution = 0;
    if (launcher_kv_get( kv, "render-resolution", value, sizeof(value) ))
        for (int i = 1; i < LAUNCHER_RENDER_RESOLUTION_COUNT; i++)
            if (!strcasecmp( value, launcher_render_resolution_values[i] )) settings->render_resolution = i;
    settings->anisotropy = 0;
    if (launcher_kv_get( kv, "anisotropic-filtering", value, sizeof(value) ))
        for (int i = 1; i < LAUNCHER_ANISOTROPY_COUNT; i++)
            if (!strcasecmp( value, launcher_anisotropy_values[i] )) settings->anisotropy = i;
    settings->texture_hq = launcher_setting_state( kv, "texture-optimizations" ) == 0;
    settings->texture_clamp_lod_bias = launcher_setting_state( kv, "clamp-negative-lod-bias" ) == 1;
    settings->audio_profile = 0;
    if (launcher_kv_get( kv, "audio-profile", value, sizeof(value) ))
        for (int i = 1; i < LAUNCHER_AUDIO_PROFILE_COUNT; i++)
            if (!strcasecmp( value, launcher_audio_profile_values[i] )) settings->audio_profile = i;
    settings->openal = 0;
    if (launcher_kv_get( kv, "openal", value, sizeof(value) ))
        for (int i = 1; i < LAUNCHER_OPENAL_COUNT; i++)
            if (!strcasecmp( value, launcher_openal_values[i] )) settings->openal = i;
    settings->directsound = 0;
    if (launcher_kv_get( kv, "directsound", value, sizeof(value) ))
        for (int i = 1; i < LAUNCHER_DIRECTSOUND_COUNT; i++)
            if (!strcasecmp( value, launcher_directsound_values[i] )) settings->directsound = i;
}

/* Store settings, leaving out what matches the global settings. */
static inline int launcher_settings_write( struct launcher_kv *kv, const struct launcher_settings *settings )
{
    static const char *states[] = { NULL, "0", "1" };
    char video_memory[16], memory[16], delay[16], zoom[16];

    if (launcher_memory_index( launcher_video_memory_values, LAUNCHER_VIDEO_MEMORY_COUNT,
                               settings->video_memory_mb ) < 0 ||
        launcher_memory_index( launcher_memory_values, LAUNCHER_MEMORY_COUNT, settings->memory_mb ) < 0) return 0;
    for (int i = 0; i < FRAMEGEN_DEPTH_KEYS; i++)
    {
        const int choice = settings->framegen_depth_adjust[i];

        if (choice < 0 || choice >= FRAMEGEN_DEPTH_CHOICES || !framegen_depth_keys[i].choices[choice].text ||
            !launcher_kv_set( kv, framegen_depth_keys[i].key, choice ? framegen_depth_keys[i].choices[choice].text : NULL )) return 0;
    }
    snprintf( video_memory, sizeof(video_memory), "%d", settings->video_memory_mb );
    snprintf( memory, sizeof(memory), "%d", settings->memory_mb );

    if (settings->graphics_driver < 0 || settings->graphics_driver >= LAUNCHER_GRAPHICS_COUNT ||
        settings->d3d < LAUNCHER_D3D_WINE || settings->d3d > LAUNCHER_D3D_DXVK_VKD3D ||
        settings->dxvk_hud < 0 || settings->dxvk_hud >= LAUNCHER_HUD_COUNT ||
        settings->dxvk_source < 0 || settings->dxvk_source >= DXVK_SOURCE_COUNT ||
        settings->frame_limit < 0 || settings->frame_limit >= LAUNCHER_FRAME_LIMIT_COUNT ||
        settings->lsfg_flow < 0 || settings->lsfg_flow >= 3 ||
        settings->language < 0 || settings->language >= CONSOLE_LANGUAGE_COUNT ||
        settings->touch_magnifier_delay < TOUCH_LOUPE_DELAY_MIN_MS ||
        settings->touch_magnifier_delay > TOUCH_LOUPE_DELAY_MAX_MS ||
        settings->touch_magnifier_zoom < TOUCH_LOUPE_ZOOM_MIN || settings->touch_magnifier_zoom > TOUCH_LOUPE_ZOOM_MAX ||
        settings->upscaling < 0 || settings->upscaling >= LAUNCHER_UPSCALING_COUNT ||
        settings->bump_mapping < 0 || settings->bump_mapping >= LAUNCHER_SCANLINES_COUNT ||
        settings->clarity < 0 || settings->clarity >= LAUNCHER_SCANLINES_COUNT ||
        settings->trails < 0 || settings->trails >= LAUNCHER_SCANLINES_COUNT ||
        settings->sharpness_by_depth < 0 || settings->sharpness_by_depth > 1 ||
        settings->upscaling_sharpness < 0 || settings->upscaling_sharpness >= LAUNCHER_SHARPNESS_COUNT ||
        settings->anti_aliasing < 0 || settings->anti_aliasing >= LAUNCHER_ANTI_ALIASING_COUNT ||
        settings->anti_aliasing_threshold < 0 || settings->anti_aliasing_threshold >= LAUNCHER_AA_THRESHOLD_COUNT ||
        settings->anti_aliasing_color_edges < 0 || settings->anti_aliasing_color_edges > 1 ||
        settings->anti_aliasing_sharpening < 0 || settings->anti_aliasing_sharpening > 1 ||
        settings->fxaa_quality < 0 || settings->fxaa_quality >= LAUNCHER_FXAA_COUNT ||
        settings->gl_framegen < 0 || settings->gl_framegen >= LAUNCHER_GL_FRAMEGEN_COUNT ||
        settings->framegen_depth < 0 || settings->framegen_depth > 1 || settings->motion_blur < 0 || settings->motion_blur >= LAUNCHER_MOTION_BLUR_COUNT ||
        settings->ambient_occlusion < 0 || settings->ambient_occlusion >= LAUNCHER_AMBIENT_OCCLUSION_COUNT ||
        settings->ambient_occlusion_view < 0 || settings->ambient_occlusion_view > 2 ||
        settings->scanlines < 0 || settings->scanlines >= LAUNCHER_SCANLINES_COUNT ||
        settings->scanlines_coarse < 0 || settings->scanlines_coarse > 1 ||
        settings->film_grain < 0 || settings->film_grain >= LAUNCHER_SCANLINES_COUNT ||
        settings->vignette < 0 || settings->vignette >= LAUNCHER_SCANLINES_COUNT ||
        settings->rounded_corners < 0 || settings->rounded_corners >= LAUNCHER_SCANLINES_COUNT ||
        settings->bloom < 0 || settings->bloom >= LAUNCHER_SCANLINES_COUNT ||
        settings->distance_fog < 0 || settings->distance_fog >= LAUNCHER_SCANLINES_COUNT ||
        settings->render_resolution < 0 || settings->render_resolution >= LAUNCHER_RENDER_RESOLUTION_COUNT ||
        settings->anisotropy < 0 || settings->anisotropy >= LAUNCHER_ANISOTROPY_COUNT ||
        settings->audio_profile < 0 || settings->audio_profile >= LAUNCHER_AUDIO_PROFILE_COUNT ||
        settings->openal < 0 || settings->openal >= LAUNCHER_OPENAL_COUNT ||
        settings->directsound < 0 || settings->directsound >= LAUNCHER_DIRECTSOUND_COUNT ||
        settings->picture_mode < -1 || settings->picture_mode > 3 ||
        settings->mode_emulation < -1 || settings->mode_emulation > 1) return 0;
    snprintf( delay, sizeof(delay), "%d", settings->touch_magnifier_delay );
    snprintf( zoom, sizeof(zoom), "%d", settings->touch_magnifier_zoom );
    return launcher_kv_set( kv, "title", settings->title[0] ? settings->title : NULL ) &&
           launcher_kv_set( kv, "hidden", settings->hidden ? "1" : NULL ) &&
           launcher_kv_set( kv, "verbose", states[settings->verbose + 1] ) &&
           launcher_kv_set( kv, "profile", states[settings->profile + 1] ) &&
           launcher_kv_set( kv, "sync", settings->fast_sync ? "horizon" : NULL ) &&
           launcher_kv_set( kv, "cpu", settings->fex ? NULL : "box64" ) &&
           launcher_kv_set( kv, "fex-build", settings->fex_carafe == 2 ? "experimental" :
                                             settings->fex_carafe ? "carafe" : NULL ) &&
           launcher_kv_set( kv, "fex-version", settings->fex_carafe && settings->fex_version[0] ?
                            settings->fex_version : NULL ) &&
           launcher_kv_set( kv, "four-cores", settings->four_cores ? NULL : "0" ) &&
           launcher_kv_set( kv, "touch-magnifier", settings->touch_magnifier ? "1" : NULL ) &&
           launcher_kv_set( kv, "touch-magnifier-delay",
                            settings->touch_magnifier_delay == TOUCH_LOUPE_DELAY_DEFAULT_MS ? NULL : delay ) &&
           launcher_kv_set( kv, "touch-magnifier-zoom",
                            settings->touch_magnifier_zoom == TOUCH_LOUPE_ZOOM_DEFAULT ? NULL : zoom ) &&
           launcher_kv_set( kv, "lazy-file-views", settings->lazy_file_views ? "1" : NULL ) &&
           launcher_kv_set( kv, "large-address-aware", settings->large_address_aware ? "1" : NULL ) &&
           launcher_kv_set( kv, "gl-old-extensions", settings->gl_old_extensions ? "1" : NULL ) &&
           launcher_kv_set( kv, "gl-no-finish", settings->gl_no_finish ? "1" : NULL ) &&
           launcher_kv_set( kv, "widescreen", settings->widescreen ? "1" : NULL ) &&
           launcher_kv_set( kv, "gl-thread", settings->gl_thread ? "1" : NULL ) &&
           launcher_kv_set( kv, "video-memory", settings->video_memory_mb ? video_memory : NULL ) &&
           launcher_kv_set( kv, "memory", settings->memory_mb ? memory : NULL ) &&
           launcher_kv_set( kv, "orchestrator", settings->orchestrator ? "1" : NULL ) &&
           launcher_kv_set( kv, "lock-boost", settings->lock_boost ? "1" : NULL ) &&
           launcher_kv_set( kv, "server-pool", settings->server_pool ? "1" : NULL ) &&
           launcher_kv_set( kv, "language", console_languages[settings->language].locale ) &&
           launcher_kv_set( kv, "windows", settings->framebuffer < 0 ? NULL :
                                           settings->framebuffer ? "framebuffer" : "compositor" ) &&
           launcher_kv_set( kv, "picture", settings->picture_mode < 0 ? NULL :
                                      settings->picture_mode == 1 ? "edges" :
                                      settings->picture_mode == 2 ? "stretched" :
                                      settings->picture_mode == 3 ? "own-size" : "whole" ) &&
           launcher_kv_set( kv, "mode-emulation", !settings->mode_emulation ? NULL :
                                                  settings->mode_emulation > 0 ? "1" : "0" ) &&
           launcher_kv_set( kv, "gl-driver", NULL ) &&
           launcher_kv_set( kv, "graphics-driver", launcher_graphics_values[settings->graphics_driver] ) &&
           launcher_kv_set( kv, "d3d9", NULL ) &&
           launcher_kv_set( kv, "d3d", settings->d3d == LAUNCHER_D3D_WINE ? "wine" :
                            settings->d3d == LAUNCHER_D3D_DXVK_VKD3D ? "dxvk+vkd3d" : NULL ) &&
           launcher_kv_set( kv, "dxvk-source", settings->dxvk_source == DXVK_SOURCE_SAREK ? "sarek" :
                            settings->dxvk_source == DXVK_SOURCE_GPLASYNC ? "gplasync" :
                            settings->dxvk_source == DXVK_SOURCE_CARAFE ? "carafe" : NULL ) &&
           launcher_kv_set( kv, "vkd3d-version", settings->vkd3d_version[0] ? settings->vkd3d_version : NULL ) &&
           launcher_kv_set( kv, "dxvk-version", settings->dxvk_version[0] ? settings->dxvk_version : NULL ) &&
           launcher_kv_set( kv, "dxvk-hud", settings->dxvk_hud ? launcher_hud_values[settings->dxvk_hud] : NULL ) &&
           launcher_kv_set( kv, "frame-limit", settings->frame_limit ?
                            launcher_frame_limit_labels[settings->frame_limit] : NULL ) &&
           launcher_kv_set( kv, "vsync", settings->vsync ? NULL : "0" ) &&
           launcher_kv_set( kv, "low-latency", settings->low_latency ? NULL : "0" ) &&
           launcher_kv_set( kv, "auto-refresh", settings->auto_refresh ? "1" : NULL ) &&
           launcher_kv_set( kv, "lsfg", settings->lsfg_enabled ? "1" : NULL ) &&
           launcher_kv_set( kv, "lsfg-performance", settings->lsfg_performance ? NULL : "0" ) &&
           launcher_kv_set( kv, "lsfg-flow", settings->lsfg_flow == 1 ? NULL :
                            launcher_lsfg_flow_values[settings->lsfg_flow] ) &&
           launcher_kv_set( kv, "gl-framegen", launcher_gl_framegen_values[settings->gl_framegen] ) &&
           launcher_kv_set( kv, "motion-blur", launcher_motion_blur_values[settings->motion_blur] ) &&
           launcher_kv_set( kv, "framegen-depth", settings->framegen_depth ? "1" : NULL ) &&
           launcher_kv_set( kv, "ambient-occlusion", launcher_ambient_occlusion_values[settings->ambient_occlusion] ) &&
           launcher_kv_set( kv, "ambient-occlusion-view", launcher_ambient_occlusion_views[settings->ambient_occlusion_view] ) &&
           launcher_kv_set( kv, "scanlines", launcher_scanlines_values[settings->scanlines] ) &&
           launcher_kv_set( kv, "film-grain", launcher_scanlines_values[settings->film_grain] ) &&
           launcher_kv_set( kv, "vignette", launcher_scanlines_values[settings->vignette] ) &&
           launcher_kv_set( kv, "rounded-corners", launcher_corners_values[settings->rounded_corners] ) &&
           launcher_kv_set( kv, "bloom", launcher_scanlines_values[settings->bloom] ) &&
           launcher_kv_set( kv, "distance-fog", launcher_scanlines_values[settings->distance_fog] ) &&
           launcher_kv_set( kv, "scanline-spacing", settings->scanlines_coarse ? "coarse" : NULL ) &&
           launcher_kv_set( kv, "upscaling", settings->upscaling ?
                            launcher_upscaling_values[settings->upscaling] : NULL ) &&
           launcher_kv_set( kv, "upscaling-sharpness", settings->upscaling == 1 && settings->upscaling_sharpness != 2 ?
                            launcher_sharpness_labels[settings->upscaling_sharpness] : NULL ) &&
           launcher_kv_set( kv, "sharpness-by-depth", settings->upscaling == 1 && settings->sharpness_by_depth ? "1" : NULL ) &&
           launcher_kv_set( kv, "bump-mapping", launcher_scanlines_values[settings->bump_mapping] ) &&
           launcher_kv_set( kv, "clarity", launcher_scanlines_values[settings->clarity] ) &&
           launcher_kv_set( kv, "trails", launcher_scanlines_values[settings->trails] ) &&
           launcher_kv_set( kv, "anti-aliasing", settings->anti_aliasing ?
                            launcher_anti_aliasing_values[settings->anti_aliasing] : NULL ) &&
           launcher_kv_set( kv, "anti-aliasing-threshold", settings->anti_aliasing_threshold ?
                            launcher_aa_threshold_values[settings->anti_aliasing_threshold] : NULL ) &&
           launcher_kv_set( kv, "anti-aliasing-edges", settings->anti_aliasing_color_edges ? "color" : NULL ) &&
           launcher_kv_set( kv, "anti-aliasing-sharpening", settings->anti_aliasing_sharpening ? "1" : NULL ) &&
           launcher_kv_set( kv, "fxaa", settings->fxaa_quality ?
                            launcher_fxaa_values[settings->fxaa_quality] : NULL ) &&
           launcher_kv_set( kv, "render-resolution", launcher_render_resolution_values[settings->render_resolution] ) &&
           launcher_kv_set( kv, "anisotropic-filtering", launcher_anisotropy_values[settings->anisotropy] ) &&
           launcher_kv_set( kv, "texture-optimizations", settings->texture_hq ? "0" : NULL ) &&
           launcher_kv_set( kv, "clamp-negative-lod-bias", settings->texture_clamp_lod_bias ? "1" : NULL ) &&
           launcher_kv_set( kv, "audio-profile", settings->audio_profile ?
                            launcher_audio_profile_values[settings->audio_profile] : NULL ) &&
           launcher_kv_set( kv, "openal", settings->openal ?
                            launcher_openal_values[settings->openal] : NULL ) &&
           launcher_kv_set( kv, "directsound", settings->directsound ?
                            launcher_directsound_values[settings->directsound] : NULL );
}

/* A game's Reset to defaults: every value its menus set goes back to its
 * default, with the in-game menu's large-pages and the runtime's
 * yield-backoff and fpslocker; its title, whether it is hidden and whatever
 * else the file holds (the game fix it was asked about, its controls) stay.
 * The FEX and DXVK options, which have tables of their own, are the caller's
 * to clear.
 * Returns 0 when the result would not fit. */
static inline int launcher_settings_reset( struct launcher_kv *kv )
{
    struct launcher_kv empty = {{0}, 0};
    struct launcher_settings settings, defaults;

    launcher_settings_read( kv, &settings );
    launcher_settings_read( &empty, &defaults );
    memcpy( defaults.title, settings.title, sizeof(defaults.title) );
    defaults.hidden = settings.hidden;
    return launcher_settings_write( kv, &defaults ) &&
           launcher_kv_set( kv, "large-pages", NULL ) &&
           launcher_kv_set( kv, "yield-backoff", NULL ) &&
           launcher_kv_set( kv, "fpslocker", NULL );
}

#endif
