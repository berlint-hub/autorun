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
 * the brightest; and the film grain (film_grain_for). */
struct scanlines
{
    float period, dark, light, top;
    float grain, least, turn, linear;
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

/* Blended as 2 * this * the picture (DST_COLOR, SRC_COLOR), so that a line can
 * get brighter too. */
#ifdef SCANLINES_GL
static const char scanlines_gl_fragment[] =
    "#version 130\n"
    "uniform vec4 lines;\n"
    "uniform float height;\n"
    "out vec4 color;\n"
    "void main()\n"
    "{\n"
    "    float turn = 6.28318530718 * mod(height - 1.0 - floor(gl_FragCoord.y), lines.x) / lines.x;\n"
    "    color = vec4(vec3(0.5 * mix(lines.y, lines.z, min((0.5 - 0.5 * cos(turn)) / lines.w, 1.0))), 1.0);\n"
    "}\n";
#endif

#ifdef SCANLINES_VULKAN
/* glslangValidator -V --target-env vulkan1.0, spirv-opt --strip-debug -O:
 *     #version 450
 *     layout(push_constant) uniform lines { float period, dark, light, top; };
 *     layout(location = 0) out vec4 color;
 *     void main()
 *     {
 *         float turn = 6.28318530718 * mod(floor(gl_FragCoord.y), period) / period;
 *         color = vec4(vec3(0.5 * mix(dark, light, min((0.5 - 0.5 * cos(turn)) / top, 1.0))), 1.0);
 *     }
 */
static const uint32_t scanlines_frag_spv[] = {
    0x07230203,0x00010000,0x0008000b,0x0000003b,0x00000000,0x00020011,0x00000001,0x0006000b,
    0x00000001,0x4c534c47,0x6474732e,0x3035342e,0x00000000,0x0003000e,0x00000000,0x00000001,
    0x0007000f,0x00000004,0x00000004,0x6e69616d,0x00000000,0x0000000c,0x00000021,0x00030010,
    0x00000004,0x00000007,0x00040047,0x0000000c,0x0000000b,0x0000000f,0x00030047,0x00000013,
    0x00000002,0x00050048,0x00000013,0x00000000,0x00000023,0x00000000,0x00050048,0x00000013,
    0x00000001,0x00000023,0x00000004,0x00050048,0x00000013,0x00000002,0x00000023,0x00000008,
    0x00050048,0x00000013,0x00000003,0x00000023,0x0000000c,0x00040047,0x00000021,0x0000001e,
    0x00000000,0x00020013,0x00000002,0x00030021,0x00000003,0x00000002,0x00030016,0x00000006,
    0x00000020,0x0004002b,0x00000006,0x00000009,0x40c90fdb,0x00040017,0x0000000a,0x00000006,
    0x00000004,0x00040020,0x0000000b,0x00000001,0x0000000a,0x0004003b,0x0000000b,0x0000000c,
    0x00000001,0x00040015,0x0000000d,0x00000020,0x00000000,0x0004002b,0x0000000d,0x0000000e,
    0x00000001,0x00040020,0x0000000f,0x00000001,0x00000006,0x0006001e,0x00000013,0x00000006,
    0x00000006,0x00000006,0x00000006,0x00040020,0x00000014,0x00000009,0x00000013,0x0004003b,
    0x00000014,0x00000015,0x00000009,0x00040015,0x00000016,0x00000020,0x00000001,0x0004002b,
    0x00000016,0x00000017,0x00000000,0x00040020,0x00000018,0x00000009,0x00000006,0x00040020,
    0x00000020,0x00000003,0x0000000a,0x0004003b,0x00000020,0x00000021,0x00000003,0x0004002b,
    0x00000006,0x00000022,0x3f000000,0x0004002b,0x00000016,0x00000023,0x00000001,0x0004002b,
    0x00000016,0x00000026,0x00000002,0x0004002b,0x00000016,0x0000002d,0x00000003,0x0004002b,
    0x00000006,0x00000031,0x3f800000,0x00050036,0x00000002,0x00000004,0x00000000,0x00000003,
    0x000200f8,0x00000005,0x00050041,0x0000000f,0x00000010,0x0000000c,0x0000000e,0x0004003d,
    0x00000006,0x00000011,0x00000010,0x0006000c,0x00000006,0x00000012,0x00000001,0x00000008,
    0x00000011,0x00050041,0x00000018,0x00000019,0x00000015,0x00000017,0x0004003d,0x00000006,
    0x0000001a,0x00000019,0x0005008d,0x00000006,0x0000001b,0x00000012,0x0000001a,0x00050085,
    0x00000006,0x0000001c,0x00000009,0x0000001b,0x00050088,0x00000006,0x0000001f,0x0000001c,
    0x0000001a,0x00050041,0x00000018,0x00000024,0x00000015,0x00000023,0x0004003d,0x00000006,
    0x00000025,0x00000024,0x00050041,0x00000018,0x00000027,0x00000015,0x00000026,0x0004003d,
    0x00000006,0x00000028,0x00000027,0x0006000c,0x00000006,0x0000002a,0x00000001,0x0000000e,
    0x0000001f,0x00050085,0x00000006,0x0000002b,0x00000022,0x0000002a,0x00050083,0x00000006,
    0x0000002c,0x00000022,0x0000002b,0x00050041,0x00000018,0x0000002e,0x00000015,0x0000002d,
    0x0004003d,0x00000006,0x0000002f,0x0000002e,0x00050088,0x00000006,0x00000030,0x0000002c,
    0x0000002f,0x0007000c,0x00000006,0x00000032,0x00000001,0x00000025,0x00000030,0x00000031,
    0x0008000c,0x00000006,0x00000033,0x00000001,0x0000002e,0x00000025,0x00000028,0x00000032,
    0x00050085,0x00000006,0x00000034,0x00000022,0x00000033,0x00070050,0x0000000a,0x0000003a,
    0x00000034,0x00000034,0x00000034,0x00000031,0x0003003e,0x00000021,0x0000003a,0x000100fd,
    0x00010038
};
#endif

#endif
