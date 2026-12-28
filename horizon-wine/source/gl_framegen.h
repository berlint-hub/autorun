/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later. */
/*
 * OpenGL's own frame generation, for when a program's frames cannot go through
 * the one Vulkan and Direct3D programs have (framegen.c, dlls/win32u/
 * winnx_gl_present.h): between two frames the program made, a frame of the
 * moment halfway, made from the motion between them, for the screen to show a
 * refresh before the second. A program kept at half the screen's rate (30
 * frames a second on a 60 Hz panel) is then shown at its rate. win32u draws
 * it at the swap (winnx_opengl.c, nx_osk_draw_gl), on Mesa's GL thread with
 * the program's own context current, after the post-processing (gl_postfx.h)
 * and under the overlays, and presents it ahead of the program's frame
 * (mesa-switch's horizon_egl_present_from_hook).
 *
 * Each frame, as post-processing left it in the back buffer, is copied into
 * one of two textures; the other holds the frame before. From each a pyramid
 * of its colour is made: a quarter of the frame's size, an eighth, a
 * sixteenth and a thirty-second (the square root of each channel, which
 * tells dark parts apart, Doom 3's being most of it). The motion is looked
 * for on the moment halfway, from the coarsest level to the finest: for a
 * point there, the motion v whose ends match, the earlier frame at the point
 * less v/2 against the later at the point plus v/2, over a patch of 3x3
 * texels (bilateral block matching, which leaves neither holes nor overlaps
 * where the motion meets the moment). The coarsest level tries every motion
 * within four of its texels (128 pixels of a 720-line frame either way), the
 * next every one within two of its own besides (what moves too far for the
 * finer levels and is too small for the coarsest); each tries the coarser
 * level's motion there and around it, the motion found for the frames before
 * (motion keeps on) and none at all, and then one texel either way of the
 * best, with half texels from a parabola through the costs. A motion off the
 * one predicted, or long, costs a little more, so that flat parts follow
 * what is around them.
 *
 * What has stayed as it was for eight frames while the scene moves is drawn
 * over it: a heads-up display, a crosshair. It counts for nothing in the
 * motion, which is the scene's, and stays as it is in the frame made, the
 * scene under it taken from the frame that shows it. A pattern that repeats
 * as it moves matches only now and then, and does not count.
 *
 * The frame halfway then takes, for each pixel, the field's motion there,
 * its colour the mean of the two ends, or, where an end is outside the frame
 * or under something still, the other end. Where the ends differ, the
 * motions of its four nearest texels, a pixel either way of its own, and
 * none are tried too; and where even the best does not match (something
 * hidden in one frame, a flash), the pixel gives way to the plain mean of
 * the two frames there, which is never worse than showing the two at once.
 * Where the frames show different things altogether, a change of scene, the
 * whole frame is their plain mean.
 *
 * Everything the passes set is put back as the program left it, as
 * gl_postfx.h does, the five texture units they use included; no GL error is
 * raised for the program to find. Self-contained like gl_postfx.h, whose
 * entry points, program building and state saving it uses, so that
 * tests/gl_framegen.c runs it over Mesa on the host.
 */
#ifndef WINE_NX_GL_FRAMEGEN_H
#define WINE_NX_GL_FRAMEGEN_H

#include "gl_postfx.h"

#define GLFG_LEVELS        4       /* a quarter of the frame's size, an eighth, a sixteenth, a thirty-second */
#define GLFG_UNITS         5       /* texture units the passes use: 0 to 4 */
#define GLFG_MIN_SIZE      64      /* a frame smaller either way gets none made */
#define GLFG_R8            0x8229
#define GLFG_RGBA16F       0x881A
#define GLFG_RED           0x1903
#define GLFG_FLOAT         0x1406

/* What one context holds for frame generation: its own names, made in it. */
struct gl_framegen
{
    int failed;                     /* the passes could not be built here */
    int width, height;              /* of the frames kept */
    int frames;                     /* frames kept, of this size: 0, 1 or 2 */
    int newest;                     /* which of the two is the newest */
    int field_newest;               /* which finest field is the motion just found */
    int fields;                     /* finest fields found for these frames: 0, 1 or more */
    unsigned int color[2], color_fb[2];                     /* the two frames */
    unsigned int luma[2][GLFG_LEVELS], luma_fb[2][GLFG_LEVELS];
    int level_width[GLFG_LEVELS], level_height[GLFG_LEVELS];
    unsigned int field[GLFG_LEVELS + 1], field_fb[GLFG_LEVELS + 1];  /* each level's motion, the finest twice */
    unsigned int still[2], still_fb[2];                     /* how long each pixel stayed, in turn */
    unsigned int cut, cut_fb;                               /* whether the frames show the same: one texel */
    int still_newest, stills;                               /* the count made last; counts made */
    unsigned int array;
    unsigned int luma4, down, search, stillness, cut_check, interpolate;  /* programs */
    int luma4_texel, luma4_masked;
    int search_size, search_coarse_size, search_params, search_weights, search_taps;
    int still_params;
    int interpolate_field_size, interpolate_thresholds, interpolate_still;
};

/* The pyramid's first level: the colour of each 4x4 pixels of the frame,
 * from four bilinear taps between their 2x2 quarters, as the square root of
 * each channel, which tells dark parts apart (Doom 3's are most of it); and
 * in alpha whether any of them has stayed still for long (gl_framegen_still:
 * something drawn over the scene, which the motion is not to be taken from),
 * 1 or 0. masked is 1 when the stillness has counts. */
static const char gl_framegen_luma4[] =
    "#version 130\n"
    "uniform sampler2D frame;\n"
    "uniform sampler2D stillness;\n"
    "uniform vec2 texel;\n"
    "uniform float masked;\n"
    "in vec2 uv;\n"
    "out vec4 result;\n"
    "void main()\n"
    "{\n"
    "    vec3 c = 0.25 * (texture(frame, uv + vec2(-1.0, -1.0) * texel).rgb + texture(frame, uv + vec2(1.0, -1.0) * texel).rgb\n"
    "                   + texture(frame, uv + vec2(-1.0, 1.0) * texel).rgb + texture(frame, uv + vec2(1.0, 1.0) * texel).rgb);\n"
    "    float still = 0.0;\n"
    "    if (masked > 0.5)\n"
    "    {\n"
    "        ivec2 at = ivec2(gl_FragCoord.xy) * 4, limit = textureSize(stillness, 0) - 1;\n"
    "        for (int y = 0; y < 4; y++)\n"
    "            for (int x = 0; x < 4; x++)\n"
    "                still = max(still, texelFetch(stillness, min(at + ivec2(x, y), limit), 0).r);\n"
    "    }\n"
    "    result = vec4(sqrt(max(c, vec3(0.0))), step(0.99, still));\n"
    "}\n";

/* Each level after it: a bilinear tap between 2x2 texels of the one before,
 * the share of them still too. */
static const char gl_framegen_down[] =
    "#version 130\n"
    "uniform sampler2D level;\n"
    "in vec2 uv;\n"
    "out vec4 result;\n"
    "void main()\n"
    "{\n"
    "    result = texture(level, uv);\n"
    "}\n";

/* The motion at one level of the pyramid, on the moment halfway: in units of
 * the frame (its width and height are 1), the earlier frame's point to the
 * later's. A level below the coarsest starts from the coarser level's motion
 * (coarse_size its field's size; 0 at the coarsest); params.x is the radius
 * of a search over every motion around none besides (0 for none), which
 * finds what moves too far for the finer levels and is too small for the
 * coarser ones; params.y is 1 when the motion found for the frames before is
 * there to try. Out: the motion, and the mean difference of its patch. */
static const char gl_framegen_search[] =
    "#version 130\n"
    "uniform sampler2D earlier;\n"
    "uniform sampler2D later;\n"
    "uniform sampler2D coarse;\n"
    "uniform sampler2D before;\n"
    "uniform vec2 size;\n"
    "uniform vec2 coarse_size;\n"
    "uniform vec2 params;\n"
    "uniform vec2 weights;\n"
    "uniform float taps;\n"
    "in vec2 uv;\n"
    "out vec4 result;\n"
    "vec2 texel, predicted;\n"
    /* The mean difference of the two ends' patches: 3x3 texels, or at the
     * finest level 2x2 bilinear taps over the same 3x3. A tap on something
     * still over the scene counts for nothing, its motion not being the
     * scene's; a patch with nothing else costs nothing, and the prediction
     * has it. */
    "float s, n;\n"
    "void tap(vec2 p, vec2 h)\n"
    "{\n"
    "    vec4 a = texture(earlier, p - h), b = texture(later, p + h);\n"
    "    vec3 d = abs(a.rgb - b.rgb);\n"
    "    float w = (1.0 - a.a) * (1.0 - b.a);\n"
    "    s += w * (d.r + d.g + d.b) * (1.0 / 3.0);\n"
    "    n += w;\n"
    "}\n"
    "float cost(vec2 v)\n"
    "{\n"
    "    vec2 h = 0.5 * v;\n"
    "    s = n = 0.0;\n"
    "    if (taps > 4.5)\n"
    "    {\n"
    "        for (int y = -1; y <= 1; y++)\n"
    "            for (int x = -1; x <= 1; x++) tap(uv + vec2(float(x), float(y)) * texel, h);\n"
    "    }\n"
    "    else\n"
    "    {\n"
    "        for (int y = 0; y < 2; y++)\n"
    "            for (int x = 0; x < 2; x++) tap(uv + (vec2(float(x), float(y)) - 0.5) * texel, h);\n"
    "    }\n"
    "    return n > 0.1 ? s / n : 0.0;\n"
    "}\n"
    "float score(vec2 v, out float c)\n"
    "{\n"
    "    c = cost(v);\n"
    "    return c + weights.x * length((v - predicted) * size) + weights.y * length(v * size);\n"
    "}\n"
    "void main()\n"
    "{\n"
    "    vec2 v, before_v = vec2(0.0), best;\n"
    "    float best_score, best_cost, s, c;\n"
    "    texel = 1.0 / size;\n"
    "    if (params.y > 0.5) before_v = texture(before, uv).rg;\n"
    /* The coarser level's motion there, between its texels, predicts it;
     * at the coarsest level the motion before does, or none. */
    "    predicted = coarse_size.x > 0.5 ? texture(coarse, uv).rg : before_v;\n"
    "    best = predicted;\n"
    "    best_score = score(best, best_cost);\n"
    "    s = score(vec2(0.0), c);\n"
    "    if (s < best_score) { best_score = s; best_cost = c; best = vec2(0.0); }\n"
    "    if (params.y > 0.5)\n"
    "    {\n"
    "        s = score(before_v, c);\n"
    "        if (s < best_score) { best_score = s; best_cost = c; best = before_v; }\n"
    "    }\n"
    /* The coarser level's 3x3 texels around. */
    "    if (coarse_size.x > 0.5)\n"
    "    {\n"
    "        ivec2 at = ivec2(floor(uv * coarse_size)), limit = ivec2(coarse_size) - 1;\n"
    "        for (int y = -1; y <= 1; y++)\n"
    "            for (int x = -1; x <= 1; x++)\n"
    "            {\n"
    "                v = texelFetch(coarse, clamp(at + ivec2(x, y), ivec2(0), limit), 0).rg;\n"
    "                s = score(v, c);\n"
    "                if (s < best_score) { best_score = s; best_cost = c; best = v; }\n"
    "            }\n"
    "    }\n"
    /* Every motion within the radius. */
    "    int r = int(params.x);\n"
    "    for (int y = -r; y <= r; y++)\n"
    "        for (int x = -r; x <= r; x++)\n"
    "        {\n"
    "            v = vec2(float(x), float(y)) * texel;\n"
    "            s = score(v, c);\n"
    "            if (s < best_score) { best_score = s; best_cost = c; best = v; }\n"
    "        }\n"
    /* A texel either way of the best, then half texels from a parabola
     * through the costs either side of it. */
    "    vec2 centre = best;\n"
    "    for (int y = -1; y <= 1; y++)\n"
    "        for (int x = -1; x <= 1; x++)\n"
    "        {\n"
    "            if (x == 0 && y == 0) continue;\n"
    "            v = centre + vec2(float(x), float(y)) * texel;\n"
    "            s = score(v, c);\n"
    "            if (s < best_score) { best_score = s; best_cost = c; best = v; }\n"
    "        }\n"
    "    float left = score(best - vec2(texel.x, 0.0), c), right = score(best + vec2(texel.x, 0.0), c);\n"
    "    float down = score(best - vec2(0.0, texel.y), c), up = score(best + vec2(0.0, texel.y), c);\n"
    "    float cx = left - 2.0 * best_score + right, cy = down - 2.0 * best_score + up;\n"
    "    vec2 shift = vec2(cx > 1e-6 ? clamp(0.5 * (left - right) / cx, -0.5, 0.5) : 0.0,\n"
    "                      cy > 1e-6 ? clamp(0.5 * (down - up) / cy, -0.5, 0.5) : 0.0);\n"
    "    result = vec4(best + shift * texel, best_cost, 1.0);\n"
    "}\n";

/* How long each pixel has stayed as it was: a count of the frames it did,
 * up to GLFG_STILL_FRAMES (1 then), started over where it changed by more
 * than params.x; params.y 0 to start every count over. What stays still for
 * that long over a moving scene is drawn over it, a heads-up display or a
 * crosshair, and stays still in the frame made too; what matches only now
 * and then (a pattern that repeats as it moves) does not count. */
static const char gl_framegen_still[] =
    "#version 130\n"
    "uniform sampler2D earlier;\n"
    "uniform sampler2D later;\n"
    "uniform sampler2D count;\n"
    "uniform vec2 params;\n"
    "in vec2 uv;\n"
    "out vec4 result;\n"
    "void main()\n"
    "{\n"
    "    vec3 d = abs(texture(earlier, uv).rgb - texture(later, uv).rgb);\n"
    "    float c = params.y > 0.5 ? texture(count, uv).r : 0.0;\n"
    "    result = vec4(d.r + d.g + d.b < params.x ? min(c + 0.126, 1.0) : 0.0, 0.0, 0.0, 1.0);\n"
    "}\n";

/* Whether the two frames show the same at all: the mean difference of the
 * motion found at the finest level, over 16x16 of its texels, against
 * thresholds: 0 below thresholds.x, 1 from thresholds.y, where the frames
 * are taken to show different things (a change of scene, a loading screen)
 * and the frame made halfway is their plain mean. Drawn into one texel. */
static const char gl_framegen_cut[] =
    "#version 130\n"
    "uniform sampler2D finest;\n"
    "uniform vec2 thresholds;\n"
    "out vec4 result;\n"
    "void main()\n"
    "{\n"
    "    ivec2 size = textureSize(finest, 0);\n"
    "    float sum = 0.0;\n"
    "    for (int y = 0; y < 16; y++)\n"
    "        for (int x = 0; x < 16; x++) sum += texelFetch(finest, (ivec2(x, y) * 2 + 1) * size / 32, 0).b;\n"
    "    result = vec4(smoothstep(thresholds.x, thresholds.y, sum / 256.0), 0.0, 0.0, 1.0);\n"
    "}\n";

/* The frame halfway, at the frame's size. A pixel still for long enough
 * (gl_framegen_still) and still now is the mean of the two frames there.
 * Any other takes the field's motion there; where its ends differ by more
 * than thresholds.x, the motions of the field's four nearest texels and
 * none are tried too, the best taken; and where even that differs by more
 * than thresholds.x, the pixel goes towards the plain mean of the two
 * frames there, all of the way at thresholds.y; as every pixel does when
 * the frames show different things (gl_framegen_cut). still.x is how little
 * a still pixel differs. */
static const char gl_framegen_interpolate[] =
    "#version 130\n"
    "uniform sampler2D earlier;\n"
    "uniform sampler2D later;\n"
    "uniform sampler2D field;\n"
    "uniform sampler2D stillness;\n"
    "uniform sampler2D cut;\n"
    "uniform vec2 field_size;\n"
    "uniform vec2 thresholds;\n"
    "uniform vec2 still;\n"
    "in vec2 uv;\n"
    "out vec4 result;\n"
    "bool inside(vec2 p)\n"
    "{\n"
    "    return all(greaterThanEqual(p, vec2(0.0))) && all(lessThanEqual(p, vec2(1.0)));\n"
    "}\n"
    /* The two ends of a motion: their mean and how much they differ. An end
     * outside the frame, or on something still over the scene that hides
     * it, leaves the other, which nothing checks: taken as a match just
     * short of a fair one, so that any motion whose two ends do match is
     * tried and goes first, and the pixel still mostly keeps it when none
     * does. */
    "float ends(vec2 v, out vec3 mean)\n"
    "{\n"
    "    vec2 pa = uv - 0.5 * v, pb = uv + 0.5 * v;\n"
    "    vec3 a = texture(earlier, pa).rgb, b = texture(later, pb).rgb, d = abs(a - b);\n"
    "    bool ia = inside(pa) && texture(stillness, pa).r < 0.99, ib = inside(pb) && texture(stillness, pb).r < 0.99;\n"
    "    mean = 0.5 * (a + b);\n"
    "    if (ia == ib) return d.r + d.g + d.b;\n"
    "    mean = ia ? a : b;\n"
    "    return 1.2 * thresholds.x;\n"
    "}\n"
    "void main()\n"
    "{\n"
    "    vec3 plain, best_mean, mean;\n"
    "    float plain_e = ends(vec2(0.0), plain), best_e, e;\n"
    "    if (plain_e < still.x && texture(stillness, uv).r > 0.99)\n"
    "    {\n"
    "        result = vec4(plain, 1.0);\n"
    "        return;\n"
    "    }\n"
    "    vec2 v = texture(field, uv).rg, step = 1.0 / vec2(textureSize(earlier, 0));\n"
    "    best_e = ends(v, best_mean);\n"
    "    if (best_e > thresholds.x)\n"
    "    {\n"
    "        ivec2 at = ivec2(floor(uv * field_size - 0.5)), limit = ivec2(field_size) - 1;\n"
    "        for (int i = 0; i < 4; i++)\n"
    "        {\n"
    "            e = ends(texelFetch(field, clamp(at + ivec2(i & 1, i >> 1), ivec2(0), limit), 0).rg, mean);\n"
    "            if (e < best_e) { best_e = e; best_mean = mean; }\n"
    "        }\n"
    /* The field's motion a pixel off either way: a quarter of the frame's
     * size tells it to a pixel or so. */
    "        for (int i = 0; i < 4; i++)\n"
    "        {\n"
    "            vec2 o = vec2(float((i & 1) * 2 - 1) * float(i < 2), float((i & 1) * 2 - 1) * float(i >= 2));\n"
    "            e = ends(v + 2.0 * o * step, mean);\n"
    "            if (e < best_e) { best_e = e; best_mean = mean; }\n"
    "        }\n"
    "        if (plain_e < best_e) { best_e = plain_e; best_mean = plain; }\n"
    "    }\n"
    "    float w = max(smoothstep(thresholds.x, thresholds.y, best_e), texelFetch(cut, ivec2(0), 0).r);\n"
    "    result = vec4(mix(best_mean, plain, w), 1.0);\n"
    "}\n";

/* Uniforms of the search, the stillness and the frame halfway
 * (gl_framegen_search, gl_framegen_still, gl_framegen_interpolate), in the
 * units their shaders say. */
#define GLFG_SEARCH_RADIUS     4.0f    /* texels of the coarsest level: 128 pixels of the frame */
#define GLFG_SEARCH_RADIUS_NEAR 2.0f   /* texels of the next: 32 pixels */
#define GLFG_WEIGHT_PREDICTED  0.008f
#define GLFG_WEIGHT_LENGTH     0.001f
#define GLFG_THRESHOLD_LOW     0.10f
#define GLFG_THRESHOLD_HIGH    0.35f
#define GLFG_STILL_DIFFERENCE  0.03f   /* of red, green and blue together: 3/255 each */
#define GLFG_CUT_LOW           0.06f   /* the mean difference at the finest level */
#define GLFG_CUT_HIGH          0.10f
#define GLFG_STILL_FRAMES      8       /* gl_framegen_still's step, 0.126, counts up to it */

/* The size of a level of the pyramid (0 the finest, a quarter of the frame's). */
static inline int gl_framegen_level_size( int size, int level )
{
    int scale = 4 << level, s = (size + scale - 1) / scale;

    return s < 1 ? 1 : s;
}

/* The programs, made once in the context, and made again where the program
 * deleted a name it never made (each is checked before use). */
static int gl_framegen_prepare( const struct gl_postfx_funcs *f, struct gl_framegen *fg, char *error, size_t size )
{
    if (!fg->luma4 || !f->IsProgram( fg->luma4 ))
    {
        if (!(fg->luma4 = gl_postfx_program( f, gl_framegen_luma4, error, size ))) return 0;
        fg->luma4_texel = f->GetUniformLocation( fg->luma4, "texel" );
        fg->luma4_masked = f->GetUniformLocation( fg->luma4, "masked" );
        f->UseProgram( fg->luma4 );
        f->Uniform1i( f->GetUniformLocation( fg->luma4, "frame" ), 0 );
        f->Uniform1i( f->GetUniformLocation( fg->luma4, "stillness" ), 1 );
    }
    if (!fg->down || !f->IsProgram( fg->down ))
    {
        if (!(fg->down = gl_postfx_program( f, gl_framegen_down, error, size ))) return 0;
        f->UseProgram( fg->down );
        f->Uniform1i( f->GetUniformLocation( fg->down, "level" ), 0 );
    }
    if (!fg->search || !f->IsProgram( fg->search ))
    {
        if (!(fg->search = gl_postfx_program( f, gl_framegen_search, error, size ))) return 0;
        fg->search_size = f->GetUniformLocation( fg->search, "size" );
        fg->search_coarse_size = f->GetUniformLocation( fg->search, "coarse_size" );
        fg->search_params = f->GetUniformLocation( fg->search, "params" );
        fg->search_weights = f->GetUniformLocation( fg->search, "weights" );
        fg->search_taps = f->GetUniformLocation( fg->search, "taps" );
        f->UseProgram( fg->search );
        f->Uniform1i( f->GetUniformLocation( fg->search, "earlier" ), 0 );
        f->Uniform1i( f->GetUniformLocation( fg->search, "later" ), 1 );
        f->Uniform1i( f->GetUniformLocation( fg->search, "coarse" ), 2 );
        f->Uniform1i( f->GetUniformLocation( fg->search, "before" ), 3 );
        f->Uniform2f( fg->search_weights, GLFG_WEIGHT_PREDICTED, GLFG_WEIGHT_LENGTH );
    }
    if (!fg->stillness || !f->IsProgram( fg->stillness ))
    {
        if (!(fg->stillness = gl_postfx_program( f, gl_framegen_still, error, size ))) return 0;
        fg->still_params = f->GetUniformLocation( fg->stillness, "params" );
        f->UseProgram( fg->stillness );
        f->Uniform1i( f->GetUniformLocation( fg->stillness, "earlier" ), 0 );
        f->Uniform1i( f->GetUniformLocation( fg->stillness, "later" ), 1 );
        f->Uniform1i( f->GetUniformLocation( fg->stillness, "count" ), 2 );
    }
    if (!fg->cut_check || !f->IsProgram( fg->cut_check ))
    {
        if (!(fg->cut_check = gl_postfx_program( f, gl_framegen_cut, error, size ))) return 0;
        f->UseProgram( fg->cut_check );
        f->Uniform1i( f->GetUniformLocation( fg->cut_check, "finest" ), 0 );
        f->Uniform2f( f->GetUniformLocation( fg->cut_check, "thresholds" ), GLFG_CUT_LOW, GLFG_CUT_HIGH );
    }
    if (!fg->interpolate || !f->IsProgram( fg->interpolate ))
    {
        if (!(fg->interpolate = gl_postfx_program( f, gl_framegen_interpolate, error, size ))) return 0;
        fg->interpolate_field_size = f->GetUniformLocation( fg->interpolate, "field_size" );
        fg->interpolate_thresholds = f->GetUniformLocation( fg->interpolate, "thresholds" );
        fg->interpolate_still = f->GetUniformLocation( fg->interpolate, "still" );
        f->UseProgram( fg->interpolate );
        f->Uniform1i( f->GetUniformLocation( fg->interpolate, "earlier" ), 0 );
        f->Uniform1i( f->GetUniformLocation( fg->interpolate, "later" ), 1 );
        f->Uniform1i( f->GetUniformLocation( fg->interpolate, "field" ), 2 );
        f->Uniform1i( f->GetUniformLocation( fg->interpolate, "stillness" ), 3 );
        f->Uniform1i( f->GetUniformLocation( fg->interpolate, "cut" ), 4 );
        f->Uniform2f( fg->interpolate_thresholds, GLFG_THRESHOLD_LOW, GLFG_THRESHOLD_HIGH );
        f->Uniform2f( fg->interpolate_still, GLFG_STILL_DIFFERENCE, 0.0f );
    }
    if (!fg->array || !f->IsVertexArray( fg->array ))
    {
        f->GenVertexArrays( 1, &fg->array );
        f->BindVertexArray( fg->array );  /* a name is an array once bound */
    }
    return 1;
}

/* A texture of width x height in format (RGBA8 or RGBA16F, filtered
 * linearly, or R8, a count read as it is), and a framebuffer drawing into
 * it; made again when the program deleted either, or for a new size. 1 when
 * the texture is new, what it held lost. */
static int gl_framegen_target( const struct gl_postfx_funcs *f, unsigned int *texture, unsigned int *framebuffer,
                               int format, int width, int height, int resized )
{
    unsigned int pixel_format = format == GLFG_R8 ? GLFG_RED : GLPFX_RGBA;
    unsigned int type = format == GLPFX_RGBA8 || format == GLFG_R8 ? GLPFX_UNSIGNED_BYTE : GLFG_FLOAT;
    int fresh = 0;

    if (!*texture || !f->IsTexture( *texture )) f->GenTextures( 1, texture ), resized = fresh = 1;
    f->BindTexture( GLPFX_TEXTURE_2D, *texture );
    if (resized)
    {
        f->TexImage2D( GLPFX_TEXTURE_2D, 0, format, width, height, 0, pixel_format, type, NULL );
        gl_postfx_filter( f, format == GLFG_R8 ? GLPFX_NEAREST : GLPFX_LINEAR );
        f->TexParameteri( GLPFX_TEXTURE_2D, GLPFX_TEXTURE_MAX_LEVEL, 0 );
    }
    if (!*framebuffer || !f->IsFramebuffer( *framebuffer )) f->GenFramebuffers( 1, framebuffer ), resized = 1;
    f->BindFramebuffer( GLPFX_DRAW_FRAMEBUFFER, *framebuffer );
    if (resized)
        f->FramebufferTexture2D( GLPFX_DRAW_FRAMEBUFFER, GLPFX_COLOR_ATTACHMENT0, GLPFX_TEXTURE_2D, *texture, 0 );
    return fresh;
}

/* What the passes take from the program besides what gl_postfx_save keeps:
 * the 2D textures and samplers of units 1 to 3. */
struct gl_framegen_saved
{
    struct gl_postfx_saved base;
    int texture[GLFG_UNITS], sampler[GLFG_UNITS];
};

static void gl_framegen_save( const struct gl_postfx_funcs *f, struct gl_framegen_saved *s )
{
    gl_postfx_save( f, &s->base );  /* leaves unit 0 active */
    for (unsigned int i = 1; i < GLFG_UNITS; i++)
    {
        f->ActiveTexture( GLPFX_TEXTURE0 + i );
        f->GetIntegerv( GLPFX_TEXTURE_BINDING_2D, &s->texture[i] );
        s->sampler[i] = 0;
        if (f->BindSampler) f->GetIntegerv( GLPFX_SAMPLER_BINDING, &s->sampler[i] );
    }
    f->ActiveTexture( GLPFX_TEXTURE0 );
}

static void gl_framegen_restore_state( const struct gl_postfx_funcs *f, const struct gl_framegen_saved *s )
{
    for (unsigned int i = 1; i < GLFG_UNITS; i++)
    {
        f->ActiveTexture( GLPFX_TEXTURE0 + i );
        if (f->BindSampler) f->BindSampler( i, s->sampler[i] );
        f->BindTexture( GLPFX_TEXTURE_2D, s->texture[i] );
    }
    f->ActiveTexture( GLPFX_TEXTURE0 );
    gl_postfx_restore( f, &s->base );  /* unit 0 and the active unit last */
}

/* The state every pass draws with: none of the program's tests, blending or
 * masks, its own vertex array, no sampler objects, the clip origin at the
 * bottom left. */
static void gl_framegen_begin( const struct gl_postfx_funcs *f, const struct gl_framegen *fg,
                               const struct gl_framegen_saved *saved )
{
    f->BindBuffer( GLPFX_PIXEL_UNPACK_BUFFER, 0 );
    if (f->BindSampler)
        for (unsigned int i = 0; i < GLFG_UNITS; i++) f->BindSampler( i, 0 );
    f->ActiveTexture( GLPFX_TEXTURE0 );
    f->BindVertexArray( fg->array );
    if (saved->base.clip_origin == GLPFX_UPPER_LEFT) f->ClipControl( GLPFX_LOWER_LEFT, saved->base.clip_depth );
    f->Disable( GLPFX_BLEND );
    f->Disable( GLPFX_DEPTH_TEST );
    f->Disable( GLPFX_STENCIL_TEST );
    f->Disable( GLPFX_CULL_FACE );
    f->Disable( GLPFX_SCISSOR_TEST );
    f->Disable( GLPFX_RASTERIZER_DISCARD );
    f->Disable( GLPFX_FRAMEBUFFER_SRGB );
    f->Disable( GLPFX_COLOR_LOGIC_OP );
    if (saved->base.alpha) f->Disable( GLPFX_ALPHA_TEST );
    f->ColorMask( 1, 1, 1, 1 );
}

/* Binds texture to unit (left active: unit 0 at the end of each pass). */
static void gl_framegen_bind( const struct gl_postfx_funcs *f, unsigned int unit, unsigned int texture )
{
    f->ActiveTexture( GLPFX_TEXTURE0 + unit );
    f->BindTexture( GLPFX_TEXTURE_2D, texture );
}

/* A pass of program over the whole of a target of width x height. */
static void gl_framegen_draw( const struct gl_postfx_funcs *f, unsigned int program, unsigned int framebuffer,
                              int width, int height )
{
    f->ActiveTexture( GLPFX_TEXTURE0 );
    f->BindFramebuffer( GLPFX_DRAW_FRAMEBUFFER, framebuffer );
    f->UseProgram( program );
    f->Viewport( 0, 0, width, height );
    f->DrawArrays( GLPFX_TRIANGLES, 0, 3 );
}

/* The pyramid of the frame in history slot i, what stayed still for long by
 * the count made last left out of the motion. */
static void gl_framegen_pyramid( const struct gl_postfx_funcs *f, struct gl_framegen *fg, int i )
{
    gl_framegen_bind( f, 0, fg->color[i] );
    gl_framegen_bind( f, 1, fg->stills ? fg->still[fg->still_newest] : fg->color[!i] );
    f->UseProgram( fg->luma4 );
    f->Uniform2f( fg->luma4_texel, 1.0f / fg->width, 1.0f / fg->height );
    f->Uniform1f( fg->luma4_masked, fg->stills ? 1.0f : 0.0f );
    gl_framegen_draw( f, fg->luma4, fg->luma_fb[i][0], fg->level_width[0], fg->level_height[0] );
    for (int level = 1; level < GLFG_LEVELS; level++)
    {
        gl_framegen_bind( f, 0, fg->luma[i][level - 1] );
        gl_framegen_draw( f, fg->down, fg->luma_fb[i][level], fg->level_width[level], fg->level_height[level] );
    }
}

/* The finest field holding the motion found last: field[0] or
 * field[GLFG_LEVELS], in turn. */
static inline unsigned int gl_framegen_newest_field( const struct gl_framegen *fg )
{
    return fg->field[fg->field_newest ? GLFG_LEVELS : 0];
}

/* The motion between the frames in the two slots, from the coarsest level to
 * the finest; the finest goes into the field after the one found last, and
 * that one, the motion of the frames before, is tried too. A unit with
 * nothing for it holds a texture no pass draws into, never the pass's own. */
static void gl_framegen_motion( const struct gl_postfx_funcs *f, struct gl_framegen *fg )
{
    int earlier = !fg->newest, later = fg->newest, before = fg->fields > 0;
    int finest = fg->field_newest ? 0 : GLFG_LEVELS;
    unsigned int spare = fg->luma[earlier][GLFG_LEVELS - 1];

    f->UseProgram( fg->search );
    gl_framegen_bind( f, 3, before ? gl_framegen_newest_field( fg ) : spare );
    for (int level = GLFG_LEVELS - 1; level >= 0; level--)
    {
        int out = level ? level : finest;

        gl_framegen_bind( f, 0, fg->luma[earlier][level] );
        gl_framegen_bind( f, 1, fg->luma[later][level] );
        gl_framegen_bind( f, 2, level < GLFG_LEVELS - 1 ? fg->field[level + 1] : spare );
        f->Uniform2f( fg->search_size, (float)fg->level_width[level], (float)fg->level_height[level] );
        if (level < GLFG_LEVELS - 1)
            f->Uniform2f( fg->search_coarse_size, (float)fg->level_width[level + 1],
                          (float)fg->level_height[level + 1] );
        else
            f->Uniform2f( fg->search_coarse_size, 0.0f, 0.0f );
        f->Uniform2f( fg->search_params, level == GLFG_LEVELS - 1 ? GLFG_SEARCH_RADIUS :
                      level == GLFG_LEVELS - 2 ? GLFG_SEARCH_RADIUS_NEAR : 0.0f, before ? 1.0f : 0.0f );
        f->Uniform1f( fg->search_taps, level ? 9.0f : 4.0f );
        gl_framegen_draw( f, fg->search, fg->field_fb[out], fg->level_width[level], fg->level_height[level] );
    }
    fg->field_newest = !fg->field_newest;
    fg->fields++;
}

/* Everything for frames of width x height: the two frames, their pyramids,
 * the fields, the stillness and the verdict, made where missing, and again
 * for a new size. A new size, or anything made again because the program
 * deleted it, starts the frames over. */
static void gl_framegen_targets( const struct gl_postfx_funcs *f, struct gl_framegen *fg, int width, int height )
{
    int resized = fg->width != width || fg->height != height, lost = 0;

    if (resized)
    {
        fg->width = width;
        fg->height = height;
        for (int level = 0; level < GLFG_LEVELS; level++)
        {
            fg->level_width[level] = gl_framegen_level_size( width, level );
            fg->level_height[level] = gl_framegen_level_size( height, level );
        }
    }
    for (int i = 0; i < 2; i++)
    {
        lost |= gl_framegen_target( f, &fg->color[i], &fg->color_fb[i], GLPFX_RGBA8, width, height, resized );
        lost |= gl_framegen_target( f, &fg->still[i], &fg->still_fb[i], GLFG_R8, width, height, resized );
        for (int level = 0; level < GLFG_LEVELS; level++)
            lost |= gl_framegen_target( f, &fg->luma[i][level], &fg->luma_fb[i][level], GLFG_RGBA16F,
                                        fg->level_width[level], fg->level_height[level], resized );
    }
    gl_framegen_target( f, &fg->cut, &fg->cut_fb, GLFG_RGBA16F, 1, 1, resized );
    for (int level = 0; level <= GLFG_LEVELS; level++)
    {
        int at = level == GLFG_LEVELS ? 0 : level;

        lost |= gl_framegen_target( f, &fg->field[level], &fg->field_fb[level], GLFG_RGBA16F,
                                    fg->level_width[at], fg->level_height[at], resized );
    }
    if (resized || lost) fg->frames = fg->fields = fg->stills = 0;
}

/* The frame in the back buffer of a surface of width x height, which the
 * program just made and post-processing left, the program's context
 * current: kept as the newer of the two frames, and with one before it, the
 * frame halfway between them drawn into the back buffer in its place
 * (make; 0 only keeps the frame, for the next to be made from). 1 when
 * the back buffer now holds a made frame, for the caller to present ahead of
 * the program's, which gl_framegen_restore then puts back; 0 when it still
 * holds the program's own: the first frame of a size, a frame too small, or
 * passes that could not be built in this context, which error then says the
 * first time. */
static int gl_framegen_generate( const struct gl_postfx_funcs *f, struct gl_framegen *fg, int width, int height,
                                 int make, char *error, size_t error_size )
{
    struct gl_framegen_saved saved;
    int made = 0;

    if (error_size) error[0] = 0;
    if (fg->failed || width < GLFG_MIN_SIZE || height < GLFG_MIN_SIZE) return 0;
    gl_framegen_save( f, &saved );
    if (!gl_framegen_prepare( f, fg, error, error_size ))
    {
        fg->failed = 1;
        gl_framegen_restore_state( f, &saved );
        return 0;
    }
    gl_framegen_begin( f, fg, &saved );
    gl_framegen_targets( f, fg, width, height );

    /* The program's frame, as it is in the back buffer, into the slot of the
     * older one. */
    fg->newest = fg->frames ? !fg->newest : 0;
    f->BindFramebuffer( GLPFX_READ_FRAMEBUFFER, 0 );
    f->ReadBuffer( GLPFX_BACK );
    f->BindFramebuffer( GLPFX_DRAW_FRAMEBUFFER, fg->color_fb[fg->newest] );
    f->BlitFramebuffer( 0, 0, width, height, 0, 0, width, height, GLPFX_COLOR_BUFFER_BIT, GLPFX_NEAREST );
    if (fg->frames < 2) fg->frames++;
    gl_framegen_pyramid( f, fg, fg->newest );

    if (fg->frames == 2)
    {
        /* How long each pixel has stayed, from the count before: kept up
         * whether or not a frame is made this time. */
        gl_framegen_bind( f, 0, fg->color[!fg->newest] );
        gl_framegen_bind( f, 1, fg->color[fg->newest] );
        gl_framegen_bind( f, 2, fg->stills ? fg->still[fg->still_newest] : fg->luma[0][0] );
        f->UseProgram( fg->stillness );
        f->Uniform2f( fg->still_params, GLFG_STILL_DIFFERENCE, fg->stills ? 1.0f : 0.0f );
        gl_framegen_draw( f, fg->stillness, fg->still_fb[!fg->still_newest], width, height );
        fg->still_newest = !fg->still_newest;
        fg->stills++;
    }
    if (fg->frames == 2 && make)
    {
        gl_framegen_motion( f, fg );

        /* Whether the frames show the same at all. */
        gl_framegen_bind( f, 0, gl_framegen_newest_field( fg ) );
        gl_framegen_draw( f, fg->cut_check, fg->cut_fb, 1, 1 );

        gl_framegen_bind( f, 0, fg->color[!fg->newest] );
        gl_framegen_bind( f, 1, fg->color[fg->newest] );
        gl_framegen_bind( f, 2, gl_framegen_newest_field( fg ) );
        gl_framegen_bind( f, 3, fg->still[fg->still_newest] );
        gl_framegen_bind( f, 4, fg->cut );
        f->UseProgram( fg->interpolate );
        f->Uniform2f( fg->interpolate_field_size, (float)fg->level_width[0], (float)fg->level_height[0] );
        gl_framegen_draw( f, fg->interpolate, 0, width, height );
        made = 1;
    }
    gl_framegen_restore_state( f, &saved );
    return made;
}

/* After the made frame went to the screen, the program's frame, kept by
 * gl_framegen_generate, into the back buffer the present left. */
static void gl_framegen_restore( const struct gl_postfx_funcs *f, struct gl_framegen *fg )
{
    struct gl_framegen_saved saved;

    if (!fg->frames || !fg->color_fb[fg->newest]) return;
    gl_framegen_save( f, &saved );
    gl_framegen_begin( f, fg, &saved );
    f->BindFramebuffer( GLPFX_READ_FRAMEBUFFER, fg->color_fb[fg->newest] );
    f->BindFramebuffer( GLPFX_DRAW_FRAMEBUFFER, 0 );
    f->BlitFramebuffer( 0, 0, fg->width, fg->height, 0, 0, fg->width, fg->height, GLPFX_COLOR_BUFFER_BIT,
                        GLPFX_NEAREST );
    gl_framegen_restore_state( f, &saved );
}

/* The frames kept are not to be made from: the next starts over (frame
 * generation turned off and on again, a frame that did not go). */
static inline void gl_framegen_reset( struct gl_framegen *fg )
{
    fg->frames = fg->fields = fg->stills = 0;
}

#endif
