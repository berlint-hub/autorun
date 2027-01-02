/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later. */
/*
 * What ambient occlusion (gl_ao.h) has to know of how a picture was seen: how
 * a depth buffer's values say how near things are, and how wide the view is.
 * For OpenGL's and Vulkan's alike.
 */
#ifndef WINE_NX_AO_LENS_H
#define WINE_NX_AO_LENS_H

#include <math.h>
#include <string.h>

enum gl_ao_mode { GL_AO_OFF, GL_AO_LOW, GL_AO_MEDIUM, GL_AO_COUNT };
enum gl_ao_show { GL_AO_PICTURE, GL_AO_ALONE, GL_AO_DISTANCE };     /* what is drawn: the picture darkened, or to look at it */

static inline const char *gl_ao_mode_name( int mode )
{
    return mode == GL_AO_LOW ? "low" : mode == GL_AO_MEDIUM ? "medium" : "off";
}

/* How what a depth buffer holds becomes a nearness d * scale + base, 1 at the
 * near plane and 0 infinitely far away; and how far to the side of its middle
 * a picture shows, as parts of the distance. */
struct gl_ao_lens
{
    float scale, base;
    float values, far_plane;    /* 1 logarithms, 2 distances, which go from the near plane to far_plane of them */
    float slope[2];             /* from the middle to the edge, */
    float middle[2];            /* and where that is, as parts of it: 0 but for a view that is not symmetric */
    float range;                /* how much of the buffer's values a lens has */
};

/* That of an OpenGL projection matrix, in columns, for a depth range; 0 for
 * one that is no perspective. */
static inline int gl_ao_lens_of( const float m[16], float range_near, float range_far, struct gl_ao_lens *lens )
{
    const float w = -m[11], range = range_far - range_near;
    float scale;

    if (!(w > 1e-6f) || fabsf( m[15] ) > 1e-6f || !(fabsf( m[0] ) > 1e-6f) || !(fabsf( m[5] ) > 1e-6f)) return 0;
    if (!(fabsf( m[10] / w - 1.0f ) > 1e-6f) || !(fabsf( range ) > 1e-3f)) return 0;
    scale = 2.0f / (m[10] / w - 1.0f);          /* what the matrix makes -1 is the near plane */
    lens->scale = scale / range;
    lens->base = 1.0f - lens->scale * range_near;
    lens->values = lens->far_plane = 0.0f;
    lens->slope[0] = fabsf( w / m[0] );
    lens->slope[1] = fabsf( w / m[5] );
    lens->middle[0] = m[8] / w;
    lens->middle[1] = m[9] / w;
    if (m[0] < 0.0f) lens->middle[0] = -lens->middle[0];
    if (m[5] < 0.0f) lens->middle[1] = -lens->middle[1];
    lens->range = fabsf( range );
    return 1;
}

/* One that nothing is known of but which end is far away and what was said by
 * hand (framegen_depth.h): as wide as most games show it. */
static inline void gl_ao_lens_guess( int turned, int values, float far_plane, float width, float height,
                                     struct gl_ao_lens *lens )
{
    const float farthest = 1.0f / (far_plane > 1.0f ? far_plane : 1000.0f);

    memset( lens, 0, sizeof(*lens) );
    lens->scale = turned ? 1.0f - farthest : farthest - 1.0f;
    lens->base = turned ? farthest : 1.0f;
    lens->values = values;
    lens->far_plane = far_plane > 1.0f ? far_plane : 1000.0f;
    lens->slope[1] = 0.5f;
    lens->slope[0] = height > 0.0f ? 0.5f * width / height : 0.5f;
    lens->range = 1.0f;
}

/* Beyond so many near planes, seen through a lens that has all of the buffer's
 * values, their steps are too coarse. */
static inline float gl_ao_steps( int bits )
{
    return bits <= 16 ? 25.0f : 5000.0f;
}

/* A buffer's value as a nearness, 0 for what is infinitely far away:
 * depths is a lens, its scale, base, values and far_plane. */
#define GL_AO_NEARNESS \
    "float nearness(float d)\n" \
    "{\n" \
    "    if (depths.z < 0.5) return max(d * depths.x + depths.y, 0.0);\n" \
    "    if (depths.x > 0.0) d = 1.0 - d;\n" \
    "    if (d >= 1.0) return 0.0;\n" \
    "    return depths.z > 1.5 ? 1.0 / (1.0 + d * depths.w) : exp2(-d * log2(depths.w + 1.0));\n" \
    "}\n"

#endif
