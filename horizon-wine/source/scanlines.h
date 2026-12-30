/*
 * Scanlines over a finished picture: every so many lines of the screen a dark
 * one, as a tube shows between those its beam draws, and the others a little
 * brighter for it. Drawn by win32u into the screen's own image after everything
 * that makes the picture - the program's anti-aliasing, FSR, a gamma ramp and
 * frame generation - and under the overlays: a line stays where it is on the
 * screen, and one that went through frame generation would be looked for in
 * the next frame, or through FSR be smoothed away.
 *
 * vulkan.c draws them for Vulkan and Direct3D, and for an OpenGL program whose
 * frames go through its frame generation; winnx_opengl.c for the others.
 */
#ifndef WINE_NX_SCANLINES_H
#define WINE_NX_SCANLINES_H

#include <string.h>

/* The setting: how strong, and whether the lines are far apart. */
enum { SCANLINES_OFF, SCANLINES_LIGHT, SCANLINES_MEDIUM, SCANLINES_STRONG, SCANLINES_STRENGTHS };
#define SCANLINES_COARSE 0x10

/* strength one of the enum, coarse nonzero for the lines far apart; at once,
 * from any thread. In vulkan.c. */
void wine_nx_scanlines_configure( int strength, int coarse );
extern int wine_nx_scanlines;

/* What the shaders take: the lines from one dark one to the next, what the dark
 * one and the brightest are multiplied by, and how bright the formula makes
 * the brightest; the film grain (film_grain_for); and the screen's edges
 * (screen_edges_for). */
struct scanlines
{
    float period, dark, light, top;
    float grain, least, turn, linear;
    float reach, radius, width, height;
};

/* Film grain, under the lines: noise that is another one in each picture, the
 * same for red, green and blue. It is strongest at half brightness, and black
 * and white stay as they are, bars beside a picture too. least is what there is
 * of it elsewhere: enough to break up the steps of a slow change of colour, of
 * 1/255 each. The shaders have it where a picture is written anyway, and only
 * without frame generation and motion blur is there a pass for it. */
enum { FILM_GRAIN_OFF, FILM_GRAIN_LIGHT, FILM_GRAIN_MEDIUM, FILM_GRAIN_STRONG, FILM_GRAIN_STRENGTHS };
#define FILM_GRAIN_TURNS 1024   /* pictures until it is the same again */

void wine_nx_film_grain_configure( int strength );      /* as the one above */
extern int wine_nx_film_grain;

/* For the turn'th picture, into lines, which scanlines_for has set; 0 for none. */
static inline int film_grain_for( int setting, unsigned int turn, struct scanlines *lines )
{
    /* The most it is off at half brightness; two thirds of it are within 0.4 of that. */
    static const float most[FILM_GRAIN_STRENGTHS] = { 0.0f, 0.02f, 0.05f, 0.10f };

    if (setting <= FILM_GRAIN_OFF || setting >= FILM_GRAIN_STRENGTHS) return 0;
    lines->grain = most[setting];
    lines->least = 1.5f / 255.0f;
    lines->turn = turn % FILM_GRAIN_TURNS;
    return 1;
}

/* The screen's edges, over the lines: corners as round as a tube's, black
 * outside of them, and a vignette, a soft shadow that goes from their black over
 * into the picture and leaves its middle alone. Both only
 * darken, by the place alone, so they come with the lines and cost what those
 * do. They are the screen's, not the picture's: bars beside one count as it. */
enum { VIGNETTE_OFF, VIGNETTE_LIGHT, VIGNETTE_MEDIUM, VIGNETTE_STRONG, VIGNETTE_STRENGTHS };
enum { ROUND_CORNERS_OFF, ROUND_CORNERS_SMALL, ROUND_CORNERS_MEDIUM, ROUND_CORNERS_LARGE, ROUND_CORNERS_SIZES };

void wine_nx_vignette_configure( int strength );        /* as the ones above */
void wine_nx_round_corners_configure( int size );
extern int wine_nx_vignette, wine_nx_round_corners;

/* For a screen of that size, into lines, which scanlines_for has set; 0 for none. */
static inline int screen_edges_for( int vignette, int corners, int width, int height, struct scanlines *lines )
{
    /* How far from the edges it goes, of the screen's height; most of it is in the nearest half. */
    static const float reaches[VIGNETTE_STRENGTHS] = { 0.0f, 0.22f, 0.32f, 0.44f };
    /* Of the screen's height: 22, 40 and 65 pixels of 720. */
    static const float radii[ROUND_CORNERS_SIZES] = { 0.0f, 0.03f, 0.055f, 0.09f };

    if (vignette < 0 || vignette >= VIGNETTE_STRENGTHS) vignette = VIGNETTE_OFF;
    if (corners < 0 || corners >= ROUND_CORNERS_SIZES) corners = ROUND_CORNERS_OFF;
    if ((!vignette && !corners) || width <= 0 || height <= 0) return 0;
    lines->reach = (int)(reaches[vignette] * height + 0.5f);
    lines->radius = (int)(radii[corners] * height + 0.5f);
    lines->width = width;
    lines->height = height;
    return 1;
}

/* For a picture of height lines, linear for one blended as light (sRGB); 0 for
 * none, all of lines 0 then. The period is of whole lines, or the pattern would beat: 360 dark lines
 * or 240 on a screen of 720, and as near to that as goes on another. */
static inline int scanlines_for( int setting, int height, int linear, struct scanlines *lines )
{
    static const float darks[SCANLINES_STRENGTHS] = { 1.0f, 0.78f, 0.58f, 0.38f };
    static const float lights[SCANLINES_STRENGTHS] = { 1.0f, 1.05f, 1.10f, 1.16f };
    /* (1 - cos) / 2 of the line farthest from a dark one, for 2 to 9 lines. */
    static const float tops[] = { 1.0f, 0.75f, 1.0f, 0.904508f, 1.0f, 0.950484f, 1.0f, 0.969846f };
    const int strength = setting & 0xf, count = setting & SCANLINES_COARSE ? 240 : 360;
    int period = height / count;

    memset( lines, 0, sizeof(*lines) );
    if (strength <= SCANLINES_OFF || strength >= SCANLINES_STRENGTHS || height <= 0) return 0;
    if (period < (setting & SCANLINES_COARSE ? 3 : 2)) period = setting & SCANLINES_COARSE ? 3 : 2;
    if (period > 9) period = 9;
    lines->period = period;
    lines->dark = darks[strength];
    lines->light = lights[strength];
    lines->top = tops[period - 2];
    if (linear)
    {
        /* near enough to 2.2 */
        lines->dark *= lines->dark;
        lines->light *= lines->light;
    }
    return 1;
}

/* tools/scanlines.glsl's screen_edge, for OpenGL's shaders. */
#define SCREEN_EDGE_GLSL \
    "float screen_edge(vec4 edge, vec2 at)\n" \
    "{\n" \
    "    vec2 most = 0.5 * edge.zw, from = abs(at - most);\n" \
    "    float by = 1.0;\n" \
    "    if (edge.x > 0.0)\n" \
    "    {\n" \
    "        float t = min(length(max(from - most + edge.x, 0.0)) / (1.41421 * edge.x - 0.41421 * edge.y), 1.0);\n" \
    "        t *= t; by -= t * t;\n" \
    "    }\n" \
    "    if (edge.y > 0.0) by *= clamp(0.5 + edge.y - length(max(from - most + edge.y, 0.0)), 0.0, 1.0);\n" \
    "    return by;\n" \
    "}\n"

/* Blended as 2 * this * the picture (DST_COLOR, SRC_COLOR), so that a line can
 * get brighter too. */
#ifdef SCANLINES_GL
static const char scanlines_gl_fragment[] =
    "#version 130\n"
    "uniform vec4 lines, edge;\n"
    "uniform float height;\n"
    "out vec4 color;\n"
    SCREEN_EDGE_GLSL
    "void main()\n"
    "{\n"
    "    float by = screen_edge(edge, gl_FragCoord.xy);\n"
    "    if (lines.x >= 1.0)\n"
    "    {\n"
    "        float turn = 6.28318530718 * mod(height - 1.0 - floor(gl_FragCoord.y), lines.x) / lines.x;\n"
    "        by *= mix(lines.y, lines.z, min((0.5 - 0.5 * cos(turn)) / lines.w, 1.0));\n"
    "    }\n"
    "    color = vec4(vec3(0.5 * by), 1.0);\n"
    "}\n";
#endif

#endif
