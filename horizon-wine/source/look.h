/* Copyright 2027 Wine-NX contributors. LGPL-2.1-or-later. */
/*
 * Clarity, trails and sharpening that fades with distance: how they look, for
 * OpenGL's (gl_look.h, gl_postfx.h) and Vulkan's (winnx_look.h) alike.
 */
#ifndef WINE_NX_LOOK_H
#define WINE_NX_LOOK_H

#include <math.h>

/* Of clarity and of trails. */
enum look_mode { LOOK_OFF, LOOK_LIGHT, LOOK_MEDIUM, LOOK_STRONG, LOOK_COUNT };

#define LOOK_LEVELS 4       /* small pictures: a quarter of the size, an eighth and so on (gl_bloom_size) */

static inline const char *look_mode_name( int mode )
{
    static const char *const names[LOOK_COUNT] = { "off", "light", "medium", "strong" };

    return mode > LOOK_OFF && mode < LOOK_COUNT ? names[mode] : names[0];
}

/* How much further what differs from its surroundings is taken from them. */
static inline float look_clarity( int mode )
{
    static const float all[LOOK_COUNT] = { 0.0f, 0.4f, 0.8f, 1.3f };

    return mode > LOOK_OFF && mode < LOOK_COUNT ? all[mode] : 0.0f;
}

/* When the frame before was, as far as trails go by it. */
struct look_trail
{
    unsigned long long last;    /* in 100 ns, 0 for none */
    float time;                 /* between two frames, smoothed, in ms */
};

/* How much of the picture before is kept in the one shown at now, 0 for none of
 * it: as long a trail at 30 frames a second as at 60. What was shown a quarter
 * of a second ago or more has nothing to do with this one: a loading screen,
 * or a menu of the console's. */
static inline float look_trail_keeps( struct look_trail *trail, unsigned long long now, int mode )
{
    /* Until a third is left of it, in ms. */
    static const float lasts[LOOK_COUNT] = { 0.0f, 22.0f, 45.0f, 90.0f };
    const float passed = trail->last && now > trail->last ? (now - trail->last) / 10000.0f : 0.0f;
    const int follows = passed > 0.0f && passed < 250.0f;

    if (mode <= LOOK_OFF || mode >= LOOK_COUNT)
    {
        trail->last = 0;
        return 0.0f;
    }
    trail->last = now;
    if (!follows)
    {
        trail->time = 0.0f;
        return 0.0f;
    }
    trail->time = trail->time > 0.0f ? trail->time + 0.2f * (passed - trail->time) : passed;
    return expf( -trail->time / lasts[mode] );
}

/* How much of the sharpening is for a place so near (ao_lens.h): all of it up
 * to 128 near planes and none from 4096 on, where there is more flicker to
 * sharpen than there are details. A near plane is some centimetres in a game
 * about people and half a metre in one about cars.
 *
 * A buffer that was cleared before the frame was shown says all is far away:
 * of 64 places hardly one is near then, and all is sharpened alike. */
#define LOOK_SHARP \
    "float sharp(float n) { return 1.0 - smoothstep(7.0, 12.0, -log2(max(n, 0.00001))); }\n"

/* For gl_ao_lens_guess: one whose far plane nobody knows is taken to go on for
 * ever, by which what is close to it is as good as at the end. */
static inline float look_far( int values, float far_plane )
{
    return values || far_plane > 1.0f ? far_plane : 100000.0f;
}

#define LOOK_KNOWN \
    "float known()\n" \
    "{\n" \
    "    float near = 0.0;\n" \
    "    for (int i = 0; i < 64; i++)\n" \
    "    {\n" \
    "        vec2 at = spot.xy + (vec2(i & 7, i >> 3) + 0.5) / 8.0 * spot.zw;\n" \
    "        near += step(0.0003, nearness(textureLod(depth, at, 0.0).r));\n" \
    "    }\n" \
    "    return clamp(near * 0.25, 0.0, 1.0);\n" \
    "}\n"

#endif
