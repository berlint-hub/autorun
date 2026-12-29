/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later. */
/* How bloom looks, for OpenGL's (gl_bloom.h) and Vulkan's (winnx_bloom.h) alike. */
#ifndef WINE_NX_BLOOM_LOOK_H
#define WINE_NX_BLOOM_LOOK_H

enum gl_bloom_mode { GL_BLOOM_OFF, GL_BLOOM_LIGHT, GL_BLOOM_MEDIUM, GL_BLOOM_STRONG, GL_BLOOM_COUNT };

#define GL_BLOOM_LEVELS 4       /* small pictures: a quarter of the size, an eighth and so on */
#define GL_BLOOM_FROM   0.45f   /* as bright as this, of 1, nothing shines yet */
#define GL_BLOOM_WIDE   0.72f   /* how much of each level is what the smaller ones have */

static inline const char *gl_bloom_mode_name( int mode )
{
    static const char *const names[GL_BLOOM_COUNT] = { "off", "light", "medium", "strong" };

    return mode > GL_BLOOM_OFF && mode < GL_BLOOM_COUNT ? names[mode] : names[0];
}

/* How strong it is, and the most it adds. */
static inline void gl_bloom_strength( int mode, float *strength, float *most )
{
    static const float all[GL_BLOOM_COUNT][2] = { { 0.0f, 0.0f }, { 2.5f, 0.3f }, { 5.0f, 0.45f }, { 9.0f, 0.6f } };

    *strength = all[mode][0];
    *most = all[mode][1];
}

static inline int gl_bloom_size( int size, int level )
{
    return size >> (level + 2) > 1 ? size >> (level + 2) : 1;
}

#endif
