/* What both FSR passes are told: struct fsr_constants (dlls/win32u/fshack_fsr.h). */
layout(push_constant) uniform pushConstants {
    vec2 centre;        /* the middle of the picture on the screen, in pixels */
    vec2 reach;         /* and half its size */
    vec2 pixel;         /* a pixel of the screen, as a share of it */
    vec2 texel;         /* a texel of the game's image, as a share of it */
    vec2 scale;         /* texels to a pixel */
    vec2 shift;         /* where the screen's first pixel falls among the texels, and one more */
    vec2 first;         /* where the picture's first pixel falls there, */
    vec2 last;          /* and its last */
    ivec2 from;         /* the pixel EASU begins at */
    float strength;     /* a quarter of RCAS's, linear: 0 leaves EASU's result as it is */
    /* -2.25 and 0.25. The console's GPU takes a number from here in the
     * instruction that needs it; one in the code is an instruction more. */
    float ring, quarter;
#ifdef SCANLINES
    layout(offset = 96) vec4 lines;
    layout(offset = 112) vec4 grain;
    layout(offset = 128) vec4 edge;
#endif
} c;
