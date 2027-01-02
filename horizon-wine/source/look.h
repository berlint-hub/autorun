/* Copyright 2027 Wine-NX contributors. LGPL-2.1-or-later. */
/*
 * Clarity, trails, sharpening that fades with distance and bump mapping: how
 * they look, for OpenGL's (gl_look.h, gl_postfx.h, gl_bump.h) and Vulkan's
 * (winnx_look.h) alike.
 */
#ifndef WINE_NX_LOOK_H
#define WINE_NX_LOOK_H

#include <math.h>

/* Of clarity, of trails and of bump mapping. */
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

/* How much brighter a place is whose surface faces the light, as parts of what
 * bumps() says, which is 0.18 at most. */
static inline float look_bump( int mode )
{
    static const float all[LOOK_COUNT] = { 0.0f, 0.9f, 1.7f, 2.6f };

    return mode > LOOK_OFF && mode < LOOK_COUNT ? all[mode] : 0.0f;
}

/* Bump mapping: what is bright in the picture is taken to stand out from what
 * is dark, as the stones of a wall do from the joints between them, and a light
 * from the upper left falls on that. bumps() says how much more or less of it a
 * place gets for its slope, by what lies about one and about three pixels
 * towards the light and away from it; lit is the way of one pixel to it. A
 * slope counts as a part of how bright it is there, so that a dark wall has as
 * much relief as one in the sun. What is steeper than a stone's is the edge of
 * a thing or a letter and gets less, not more.
 *
 * ground() goes by the depth buffer: nothing at the edges between things, whose
 * nearness does not go on evenly as that of a wall or floor does, and ever less
 * of it from 90 near planes on, where a texture is too fine to have a relief,
 * to none at 1024 (a sky of id Tech 2, a box at 575, has next to none). */
#define LOOK_BUMPS \
    "float shade(vec2 at) { return dot(textureLod(picture, at, 0.0).rgb, vec3(0.299, 0.587, 0.114)); }\n" \
    "float bumps(vec2 at, vec2 lit)\n" \
    "{\n" \
    "    float a = shade(at + 1.2 * lit), b = shade(at - 1.2 * lit), c = shade(at + 3.0 * lit), d = shade(at - 3.0 * lit);\n" \
    "    float slope = 0.6 * (b - a + d - c) / (0.25 * (a + b + c + d) + 0.08);\n" \
    "    return slope / (1.0 + 8.0 * slope * slope);\n" \
    "}\n" \
    "float ground(vec2 at, vec2 aside)\n" \
    "{\n" \
    "    float d = textureLod(depth, at, 0.0).r, n = nearness(d);\n" \
    "    if (n <= 0.00001) return 0.0;\n" \
    "    float two = nearness(textureLod(depth, at + aside, 0.0).r) + nearness(textureLod(depth, at - aside, 0.0).r);\n" \
    "    return (1.0 - smoothstep(0.02, 0.08, abs(two - 2.0 * n) / n)) * (1.0 - smoothstep(6.5, 10.0, -log2(n)));\n" \
    "}\n"

/* The way of one pixel to the light: y goes up in an OpenGL picture and down in
 * Vulkan's. */
static inline void look_lit( float width, float height, int up, float lit[2] )
{
    lit[0] = -0.6f / width;
    lit[1] = (up ? 0.8f : -0.8f) / height;
}

#endif
