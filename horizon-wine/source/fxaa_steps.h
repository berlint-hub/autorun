#ifndef WINE_NX_FXAA_STEPS_H
#define WINE_NX_FXAA_STEPS_H

/* FXAA 3.11's quality presets as the steps along an edge, in pixels: 12 is
 * what there always was (1, 1.5, 2, 4, 12), the others few or more. */
static inline int gl_postfx_fxaa_steps( int preset, float steps[12] )
{
    static const float p10[] = { 1.5f, 3.0f, 12.0f };
    static const float p11[] = { 1.0f, 1.5f, 3.0f, 12.0f };
    static const float p12[] = { 1.0f, 1.5f, 2.0f, 4.0f, 12.0f };
    static const float p13[] = { 1.0f, 1.5f, 2.0f, 2.0f, 4.0f, 12.0f };
    static const float p14[] = { 1.0f, 1.5f, 2.0f, 2.0f, 2.0f, 4.0f, 12.0f };
    static const float p15[] = { 1.0f, 1.5f, 2.0f, 2.0f, 2.0f, 2.0f, 4.0f, 12.0f };
    const float *from = p12;
    int count = 5, i;

    if (preset == 10) from = p10, count = 3;
    else if (preset == 11) from = p11, count = 4;
    else if (preset == 13) from = p13, count = 6;
    else if (preset == 14) from = p14, count = 7;
    else if (preset == 15) from = p15, count = 8;
    for (i = 0; i < count; i++) steps[i] = from[i];
    return count;
}

#endif
