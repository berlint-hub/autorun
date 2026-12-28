/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 *
 * What a program's settings say of its depth buffer by hand
 * (wine_nx_framegen_depth_adjust, framegen_depth.h): the keys, in the order of
 * its enum, what may stand there, and what each of those is to it. The first is
 * no line at all: found out, or the usual.
 */
#ifndef WINE_NX_FRAMEGEN_DEPTH_KEYS_H
#define WINE_NX_FRAMEGEN_DEPTH_KEYS_H

#include <stddef.h>
#include <strings.h>

/* What can be said of the buffer by hand, for a game where what framegen_depth.c
 * finds out is wrong, as ReShade has it said; 0 has it found out, or is the usual.
 * Followed from the next frame on. */
enum
{
    WINE_NX_DEPTH_BUFFER,       /* which one, from 1, in the order the game made them */
    WINE_NX_DEPTH_FLIP,         /* 1 it is as the picture, 2 upside down */
    WINE_NX_DEPTH_REVERSED,     /* 1 what is far away is 1 in it, 2 it is 0 */
    WINE_NX_DEPTH_VALUES,       /* 0 as a projection makes them, 1 logarithms, 2 in proportion to the distance */
    WINE_NX_DEPTH_FAR,          /* the far plane, in near ones; 0 is 1000 */
    WINE_NX_DEPTH_VIEW,         /* shown instead of the picture: 1 how far away things are, 2 what is made of it */
    WINE_NX_DEPTH_ADJUSTS
};

#define FRAMEGEN_DEPTH_KEYS     WINE_NX_DEPTH_ADJUSTS
#define FRAMEGEN_DEPTH_CHOICES  9

static const struct framegen_depth_key
{
    const char *key;
    struct { const char *text; int value; } choices[FRAMEGEN_DEPTH_CHOICES];
} framegen_depth_keys[FRAMEGEN_DEPTH_KEYS] =
{
    { "framegen-depth-buffer",   { { "-", 0 }, { "1", 1 }, { "2", 2 }, { "3", 3 }, { "4", 4 }, { "5", 5 }, { "6", 6 }, { "7", 7 }, { "8", 8 } } },
    { "framegen-depth-flip",     { { "-", 0 }, { "0", 1 }, { "1", 2 } } },
    { "framegen-depth-reversed", { { "-", 0 }, { "0", 1 }, { "1", 2 } } },
    { "framegen-depth-values",   { { "-", 0 }, { "logarithmic", 1 }, { "linear", 2 } } },
    { "framegen-depth-far",      { { "-", 0 }, { "100", 100 }, { "300", 300 }, { "3000", 3000 }, { "10000", 10000 } } },
    { "framegen-depth-view",     { { "-", 0 }, { "depth", 1 }, { "use", 2 } } },
};

/* Which of the choices text is; 0 for none of them. */
static inline int framegen_depth_choice( int which, const char *text )
{
    int i;

    for (i = 1; i < FRAMEGEN_DEPTH_CHOICES && framegen_depth_keys[which].choices[i].text; i++)
        if (!strcasecmp( text, framegen_depth_keys[which].choices[i].text )) return i;
    return 0;
}

#endif
