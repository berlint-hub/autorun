/* The two passes of FSR 1.0 (tools/fshack_easu.comp and tools/fshack_rcas.comp,
 * compiled in fshack_fsr_spv.h) and what they are told: for vulkan.c, for
 * frame generation (horizon-wine/source/framegen.c), and for their tests. */
#ifndef __WINE_WIN32U_FSHACK_FSR_H
#define __WINE_WIN32U_FSHACK_FSR_H

#include <math.h>
#include <stdint.h>

#include "fshack_fsr_spv.h"

/* Their push constants: tools/fshack_fsr.glsl. */
struct fsr_constants
{
    float centre[2], reach[2];
    float pixel[2], texel[2];
    float scale[2], shift[2], first[2], last[2];
    int32_t from[2];
    float strength;
    float ring, quarter;
};

/* How far RCAS goes for the setting's sharpness, 0 to 1. It counts in stops
 * down from its strongest: 100% is 0 stops, 20% is 1.6. */
static inline float fsr_strength( float sharpness )
{
    return sharpness > 0 ? 0.25f * exp2f( -2.0f * (1.0f - sharpness) ) : 0;
}

/* For a game's image shown at place (left, top, width and height, in whole
 * pixels) on a screen, which it may reach past; sharpness is the setting's, 0
 * to 1. groups gets how many groups of 8x8 pixels EASU is run for: those the
 * picture is in and the pixels right beside it. RCAS is run for the screen. */
static inline void fsr_set_constants( struct fsr_constants *constants, uint32_t groups[2], const uint32_t image[2],
                                      const float place[4], const uint32_t screen[2], float sharpness )
{
    int i;

    for (i = 0; i < 2; i++)
    {
        const double left = place[i], size = place[2 + i], scale = image[i] / size;
        const double from = fmax( floor( (left - 1) / 8 ), 0 ), to = ceil( fmin( left + size + 1, screen[i] ) / 8 );

        constants->centre[i] = left + (size - 1) / 2;
        constants->reach[i] = size / 2;
        constants->pixel[i] = 1.0 / screen[i];
        constants->texel[i] = 1.0 / image[i];
        constants->scale[i] = scale;
        constants->shift[i] = (0.5 - left) * scale + 0.5;
        constants->first[i] = 0.5 * scale + 0.5;
        constants->last[i] = image[i] - 0.5 * scale + 0.5;
        constants->from[i] = from * 8;
        groups[i] = to > from ? to - from : 0;
    }
    constants->strength = fsr_strength( sharpness );
    constants->ring = -2.25f;
    constants->quarter = 0.25f;
}

#endif
