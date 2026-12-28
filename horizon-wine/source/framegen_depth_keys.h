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

#define FRAMEGEN_DEPTH_KEYS     6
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
