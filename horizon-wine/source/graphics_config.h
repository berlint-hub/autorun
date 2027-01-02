#ifndef WINE_NX_GRAPHICS_CONFIG_H
#define WINE_NX_GRAPHICS_CONFIG_H

void wine_nx_graphics_configure(int frame_limit, int vsync);
void wine_nx_upscaling_configure(int mode, float sharpness);
/* The sharpness alone, while the program runs: Vulkan's and OpenGL's. */
void wine_nx_sharpness_configure(float sharpness);
void wine_nx_gl_sharpness_configure(float sharpness);
/* An OpenGL program's frame at its swap (winnx_opengl.c, gl_postfx.h): the
 * anti-aliasing, and with the Upscaling setting on FSR 1.0, FSR's sharpening
 * of a picture drawn at the surface's size. For CMAA2 its edge threshold
 * (0 for the high preset, 0.07), its colour edge path and its extra
 * sharpening; for FXAA its quality preset (0 for 12). */
void wine_nx_gl_postfx_configure(int anti_aliasing, int upscaling, float sharpness, float edge_threshold,
                                 int color_edges, int sharpening, int fxaa_preset);
/* The same anti-aliasing for Vulkan programs, DXVK's and VKD3D's too, over
 * their picture as it is presented (win32u's winnx_aa.h). */
void wine_nx_vk_aa_configure(int anti_aliasing, float edge_threshold, int color_edges, int sharpening, int fxaa_preset);
/* Scanlines over the finished picture (scanlines.h), after frame generation:
 * strength 0 off to 3 strong, coarse the lines far apart. */
void wine_nx_scanlines_configure(int strength, int coarse);
/* Film grain under them: 0 off to 3 strong. */
void wine_nx_film_grain_configure(int strength);
/* The screen's edges, over both: a vignette, 0 off to 3 strong, and round corners, 0 off to 3 large. */
void wine_nx_vignette_configure(int strength);
void wine_nx_round_corners_configure(int size);
/* Frame generation: 0 off, 1 locked, 2 adaptive. wine_nx_framegen_configure is
 * framegen.c's, which every program's frames go through: it is read at each of
 * them, so Carafe's menu changes it at once for an OpenGL program
 * (winnx_gl_present.h), and for a Vulkan or Direct3D one (vulkan.c) once its
 * device was made while the setting was on. The first two are OpenGL's own
 * (winnx_opengl.c, gl_framegen.h), for when a program's frames cannot go there;
 * both get the same setting. */
void wine_nx_gl_framegen_configure(int mode);
extern int wine_nx_gl_framegen;
void wine_nx_framegen_configure(int mode);
/* Motion blur of its pictures: 0 off, 1 light, 2 medium, 3 strong. Read at each. */
void wine_nx_framegen_blur_configure(int strength);
extern int wine_nx_framegen_blur;
/* framegen_depth.c: frame generation looks at the program's depth buffer. */
void wine_nx_framegen_depth_configure(int on);
extern int wine_nx_framegen_depth;
/* And what is said of that by hand (framegen_depth_keys.h). */
void wine_nx_framegen_depth_adjust(int what, int value);
/* Whether a program's frames go through it now, and how many a second it
 * showed lately, those it made among them. */
int wine_nx_framegen_active(void);
unsigned int wine_nx_framegen_shown(void);

#endif
