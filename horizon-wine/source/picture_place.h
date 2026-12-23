/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later. */
/*
 * Where a picture of another size than the screen's is shown on it, by the
 * "Picture of another mode" setting (runtime.c, wine_nx_picture_mode): one
 * place for all who ask, so that a finger lands on what it sees.
 *
 * - win32u's mapping between a program's coordinates and the screen's
 *   (sysparams.c): the pointer's points and what holds it, the windows the
 *   compositor shows, and the picture of the framebuffer an OpenGL program
 *   draws in under display mode emulation (opengl.c);
 * - the pictures of Vulkan and Direct3D programs, which win32u enlarges
 *   itself (vulkan.c), and the ones frame generation makes of them.
 *
 * Pure arithmetic: tests/check_picture_place.py has every end of it agree.
 */
#ifndef WINE_NX_PICTURE_PLACE_H
#define WINE_NX_PICTURE_PLACE_H

enum picture_mode
{
    PICTURE_WHOLE,      /* all of it, as large as fits, with black bars */
    PICTURE_EDGES,      /* the screen filled in the picture's shape, two of its edges cropped */
    PICTURE_STRETCHED,  /* the screen filled, whatever shape that gives it */
    PICTURE_OWN_SIZE    /* one pixel to one pixel, in the middle */
};

/* The picture's width times num_x over den_x is its width on the screen, and
 * so for its height; its middle is the screen's. */
struct picture_scale
{
    unsigned int num_x, den_x, num_y, den_y;
};

/* The scale of a picture of width x height on a screen of screen_width x
 * screen_height. whole_steps (Vulkan's Integer upscaling) shows all of it,
 * enlarged by the largest whole number that fits; one at its own size stays
 * there. */
static inline struct picture_scale picture_scale( int mode, int whole_steps, unsigned int width, unsigned int height,
                                                  unsigned int screen_width, unsigned int screen_height )
{
    struct picture_scale scale = { 1, 1, 1, 1 };
    int by_width;

    if (!width || !height || mode == PICTURE_OWN_SIZE) return scale;
    if (whole_steps) mode = PICTURE_WHOLE;
    scale.num_x = screen_width;
    scale.den_x = width;
    scale.num_y = screen_height;
    scale.den_y = height;
    if (mode == PICTURE_STRETCHED) return scale;

    /* The same both ways: by the one that is tighter all of the picture is on
     * the screen, by the other all of the screen has a picture. */
    by_width = (unsigned long long)screen_width * height <= (unsigned long long)screen_height * width;
    if (mode == PICTURE_EDGES) by_width = !by_width;
    if (by_width) scale.num_y = scale.num_x, scale.den_y = scale.den_x;
    else scale.num_x = scale.num_y, scale.den_x = scale.den_y;
    if (whole_steps && scale.num_x >= scale.den_x)
    {
        scale.num_x = scale.num_y = scale.num_x / scale.den_x;
        scale.den_x = scale.den_y = 1;
    }
    return scale;
}

/* Whether a picture of width x height shown over place_width x place_height
 * is one for FSR's EASU, which is made for enlarging: one that gets no
 * smaller either way. Where one way is enlarged the other may get a little
 * smaller, as 1024x768 stretched over 1280x720 does: EASU keeps more of the
 * picture there than a bilinear draw, down to about four fifths of its size.
 * What is shown smaller than that is the bilinear draw's. */
static inline int picture_is_for_easu( double width, double height, double place_width, double place_height )
{
    if (place_width >= width && place_height >= height) return 1;
    return (place_width > width || place_height > height) &&
           place_width >= width * 0.8 && place_height >= height * 0.8;
}

#endif
