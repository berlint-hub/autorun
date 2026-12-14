#ifndef WINE_NX_GRAPHICS_CONFIG_H
#define WINE_NX_GRAPHICS_CONFIG_H

void wine_nx_graphics_configure(int frame_limit, int vsync);
void wine_nx_upscaling_configure(int mode, float sharpness);
/* An OpenGL program's frame at its swap (winnx_opengl.c, gl_postfx.h): the
 * anti-aliasing, and with the Upscaling setting on FSR 1.0, FSR's sharpening
 * of a picture drawn at the surface's size. For CMAA2 its edge threshold
 * (0 for the high preset, 0.07), its colour edge path and its extra
 * sharpening; for FXAA its quality preset (0 for 12). */
void wine_nx_gl_postfx_configure(int anti_aliasing, int upscaling, float sharpness, float edge_threshold,
                                 int color_edges, int sharpening, int fxaa_preset);
/* Frame generation for an OpenGL program (winnx_opengl.c, gl_framegen.h):
 * read at each frame of the screen, so Carafe's menu changes it at once. */
void wine_nx_gl_framegen_configure(int mode);  /* 0 off, 1 locked, 2 adaptive */
extern int wine_nx_gl_framegen;

#endif
