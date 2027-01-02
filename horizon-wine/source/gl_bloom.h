/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later. */
/*
 * Bloom over a program's picture (bloom=light, medium or strong in its
 * settings): lamps, neon signs, fire and explosions shine onto what is round
 * them, as they do in an eye or a camera and as games before 2004 or so do
 * not draw it.
 *
 * All but the last pass is done in small pictures, a quarter of the size each
 * way and less:
 *   bright  what of the picture is bright, a mean of eight by eight pixels, so
 *           that one bright pixel does not flicker as it moves
 *   down    three times to half the size of the one before
 *   up      and back, each blurred onto the next larger one: "dual filtering",
 *           Marius Bjorge's (ARM, Siggraph 2015, "Bandwidth-Efficient
 *           Rendering"), wide and smooth out of few reads
 *   apply   over the picture at its full size, as light is added to a screen:
 *           a + b - a * b, which never passes white. Where nothing shines the
 *           picture is not written at all: black stays black.
 *
 * An eye in daylight sees no glow round a lamp. The more of the picture is
 * bright the less of it there is: without that a road or a sky in the sun
 * would become fog.
 *
 * For OpenGL programs (winnx_opengl.c, wine_nx_gl_ao_draw) this file runs it
 * itself, after ambient occlusion and in the same place. Vulkan and Direct3D
 * (winnx_bloom.h) have the same shaders from tools/make_postfx_shaders.py,
 * which is to be run after a change here. tests/gl_bloom.c runs it over Mesa.
 */
#ifndef WINE_NX_GL_BLOOM_H
#define WINE_NX_GL_BLOOM_H

#include "gl_ao.h"
#include "bloom_look.h"

/* The uniforms, vectors of four as gl_ao.h's:
 *   place   where the target's first pixel is, and 1 / its size
 *   texel   1 / the size of the picture that is read
 *   how     apply: strength, the most, the power of a framebuffer that is
 *           written as light; bright: where it begins and that power */
static const char gl_bloom_bright[] =
    "#version 130\n"
    "uniform sampler2D from;\n"
    "uniform vec4 place;\n"
    "uniform vec4 texel;\n"
    "uniform vec4 how;\n"
    "out vec4 result;\n"
    "void main()\n"
    "{\n"
    "    vec2 at = gl_FragCoord.xy * place.zw;\n"
    "    vec3 all = vec3(0.0);\n"
    "    float most = 0.0;\n"
    /* The brightest of them says whether they shine, and each brings what light
     * it has. Were each asked for itself, the edges of a small lamp would shine
     * or not as it moves by a pixel, and it would flicker. */
    "    for (int i = 0; i < 16; i++)\n"
    "    {\n"
    "        vec3 c = textureLod(from, at + (vec2(i & 3, i >> 2) - 1.5) * texel.xy, 0.0).rgb;\n"
    "        if (how.z > 1.0) c = pow(c, vec3(1.0 / how.z));\n"
    "        float light = max(c.r, max(c.g, c.b)), part = light / how.x;\n"
    "        all += c * min(part * part, 1.0);\n"
    "        most = max(most, light);\n"
    "    }\n"
    "    result = vec4(all * (smoothstep(how.x, 1.0, most) / 16.0), 1.0);\n"
    "}\n";

static const char gl_bloom_down[] =
    "#version 130\n"
    "uniform sampler2D from;\n"
    "uniform vec4 place;\n"
    "uniform vec4 texel;\n"
    "out vec4 result;\n"
    "void main()\n"
    "{\n"
    "    vec2 at = gl_FragCoord.xy * place.zw;\n"
    "    vec3 all = textureLod(from, at, 0.0).rgb * 4.0 + textureLod(from, at - texel.xy, 0.0).rgb + textureLod(from, at + texel.xy, 0.0).rgb\n"
    "             + textureLod(from, at + vec2(texel.x, -texel.y), 0.0).rgb + textureLod(from, at + vec2(-texel.x, texel.y), 0.0).rgb;\n"
    "    result = vec4(all * 0.125, 1.0);\n"
    "}\n";

/* Blended: so much of this, the rest of what is there. */
static const char gl_bloom_up[] =
    "#version 130\n"
    "uniform sampler2D from;\n"
    "uniform vec4 place;\n"
    "uniform vec4 texel;\n"
    "uniform vec4 how;\n"
    "out vec4 result;\n"
    "vec3 read(float x, float y) { return textureLod(from, gl_FragCoord.xy * place.zw + vec2(x, y) * texel.xy, 0.0).rgb; }\n"
    "void main()\n"
    "{\n"
    "    vec3 near = read(-0.5, -0.5) + read(0.5, -0.5) + read(-0.5, 0.5) + read(0.5, 0.5);\n"
    "    vec3 far = read(-1.0, 0.0) + read(1.0, 0.0) + read(0.0, -1.0) + read(0.0, 1.0);\n"
    "    result = vec4((near * 2.0 + far) / 12.0, how.x);\n"
    "}\n";

/* How bright the whole picture is, out of the smallest one, once and not for
 * each pixel. An OpenGL program's quick one has the corner from glVertex. */
#define GL_BLOOM_EYE \
    "uniform sampler2D small;\n" \
    "flat out float eye;\n" \
    "float seen()\n" \
    "{\n" \
    "    float all = 0.0;\n" \
    "    for (int i = 0; i < 64; i++)\n" \
    "    {\n" \
    "        vec3 c = textureLod(small, (vec2(i & 7, i >> 3) + 0.5) / 8.0, 0.0).rgb;\n" \
    "        all += max(c.r, max(c.g, c.b));\n" \
    "    }\n" \
    "    return 1.0 / (1.0 + all * (20.0 / 64.0));\n" \
    "}\n"
static const char gl_bloom_vertex[] =
    "#version 130\n"
    GL_BLOOM_EYE
    "void main()\n"
    "{\n"
    "    vec2 uv = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);\n"
    "    eye = seen();\n"
    "    gl_Position = vec4(uv * 2.0 - 1.0, 0.0, 1.0);\n"
    "}\n";
static const char gl_bloom_quick_vertex[] =
    "#version 130\n"
    GL_BLOOM_EYE
    "void main() { eye = seen(); gl_Position = vec4(gl_Vertex.xy, 0.0, 1.0); }\n";

static const char gl_bloom_apply[] =
    "#version 130\n"
    "uniform sampler2D from;\n"
    "uniform sampler2D picture;\n"
    "uniform vec4 place;\n"
    "uniform vec4 how;\n"
    "flat in float eye;\n"
    "out vec4 result;\n"
    "void main()\n"
    "{\n"
    "    vec2 at = (gl_FragCoord.xy - place.xy) * place.zw;\n"
    "    vec3 glow = textureLod(from, at, 0.0).rgb;\n"
    "    float light = max(glow.r, max(glow.g, glow.b));\n"
    "    float adds = how.y * (1.0 - exp(-light * how.x * eye / how.y));\n"
    "    if (adds < 0.002) discard;\n"
    "    glow *= adds / light;\n"
    /* Half a step of the screen's more or less, so that the glow has no rings. */
    "    float noise = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715)))) - 0.5;\n"
    "    glow = max(glow + noise * min(adds * 64.0, 1.0) / 255.0, 0.0);\n"
    /* Where light is added and not what is stored, as much more of it as makes
     * the same there, going by the picture in half its size: beside a lamp by
     * its darker side, which would have a bright rim otherwise. */
    "    if (how.z > 1.0)\n"
    "    {\n"
    "        vec2 one = 0.5 / vec2(textureSize(picture, 0));\n"
    "        vec3 a = min(textureLod(picture, at - one, 0.0).rgb, textureLod(picture, at + one, 0.0).rgb);\n"
    "        vec3 b = min(textureLod(picture, at + vec2(one.x, -one.y), 0.0).rgb, textureLod(picture, at + vec2(-one.x, one.y), 0.0).rgb);\n"
    "        vec3 there = min(min(a, b), 0.98), c = pow(there, vec3(1.0 / how.z));\n"
    "        glow = max(pow(c + glow * (1.0 - c), vec3(how.z)) - there, 0.0) / (1.0 - there);\n"
    "    }\n"
    "    result = vec4(glow, 1.0);\n"
    "}\n";

/* ------------------------------------------------------------------------- */
/* OpenGL's */

#define GLBLOOM_RGB10_A2                0x8059
#define GLBLOOM_2_10_10_10_REV          0x8368
#define GLBLOOM_ONE_MINUS_DST_COLOR     0x0307
#define GLBLOOM_SRC_ALPHA               0x0302
#define GLBLOOM_ONE_MINUS_SRC_ALPHA     0x0303
#define GLBLOOM_NAMES                   8   /* the first of its textures' after GLAO_NAMES */

enum { GLBLOOM_BRIGHT, GLBLOOM_DOWN, GLBLOOM_UP, GLBLOOM_APPLY, GLBLOOM_PASSES };
enum { GLBLOOM_PLACE, GLBLOOM_TEXEL, GLBLOOM_HOW, GLBLOOM_UNIFORMS };

/* The program's own names for it, in one context. */
struct gl_bloom
{
    unsigned int programs[GLBLOOM_PASSES];
    int uniforms[GLBLOOM_PASSES][GLBLOOM_UNIFORMS];
    int made, quick;            /* they are there, and whether for a compatibility context */
    int width, height;          /* of the picture they are for, */
    unsigned int from;          /* and the framebuffer it is in */
    unsigned int picture, whole, levels[GL_BLOOM_LEVELS];   /* textures, */
    unsigned int picture_fb, whole_fb, levels_fb[GL_BLOOM_LEVELS];
    int samples;
    unsigned int array;
    int failed;                 /* for good, in this context */
    struct gl_ao_cost cost;
};

static int gl_bloom_programs( const struct gl_postfx_funcs *f, struct gl_bloom *bloom, int quick, char *error, size_t size )
{
    static const char *const fragments[GLBLOOM_PASSES] = { gl_bloom_bright, gl_bloom_down, gl_bloom_up, gl_bloom_apply };
    static const char *const uniforms[GLBLOOM_UNIFORMS] = { "place", "texel", "how" };
    static const char *const textures[3] = { "from", "picture", "small" };
    int i, k;

    if (bloom->made && bloom->quick == quick) return 1;
    for (i = 0; i < GLBLOOM_PASSES; i++)
    {
        const char *vertex = i != GLBLOOM_APPLY ? (quick ? gl_ao_quick_vertex : gl_postfx_vertex)
                                                : quick ? gl_bloom_quick_vertex : gl_bloom_vertex;

        if (bloom->programs[i]) f->DeleteProgram( bloom->programs[i] );
        if (!(bloom->programs[i] = gl_ao_link( f, vertex, 1, &fragments[i], error, size ))) return 0;
        f->UseProgram( bloom->programs[i] );
        for (k = 0; k < GLBLOOM_UNIFORMS; k++) bloom->uniforms[i][k] = f->GetUniformLocation( bloom->programs[i], uniforms[k] );
        for (k = 0; k < 3; k++)
        {
            const int location = f->GetUniformLocation( bloom->programs[i], textures[k] );

            if (location >= 0) f->Uniform1i( location, GLAO_UNIT + k );
        }
    }
    bloom->quick = quick;
    return bloom->made = 1;
}

/* The textures for a picture of width x height, and it in half its size. */
static void gl_bloom_take( const struct gl_postfx_funcs *f, struct gl_bloom *bloom, unsigned int framebuffer, int x, int y,
                           int width, int height )
{
    const int across = width / 2, down = height / 2, named = bloom->quick ? GLBLOOM_NAMES : 0;
    int i;

    if (bloom->from != framebuffer || bloom->width != width || bloom->height != height)
    {
        for (i = 0; i < GL_BLOOM_LEVELS; i++)
            gl_ao_target( f, &bloom->levels[i], &bloom->levels_fb[i], named ? named + i : 0, GLBLOOM_RGB10_A2, GLPFX_RGBA,
                          GLBLOOM_2_10_10_10_REV, GLPFX_COLOR_ATTACHMENT0, GLPFX_LINEAR, gl_bloom_size( width, i ),
                          gl_bloom_size( height, i ));
        gl_ao_target( f, &bloom->picture, &bloom->picture_fb, named ? named + i : 0, GLPFX_RGBA8, GLPFX_RGBA, GLPFX_UNSIGNED_BYTE,
                      GLPFX_COLOR_ATTACHMENT0, GLPFX_LINEAR, across, down );
        f->BindFramebuffer( GLPFX_DRAW_FRAMEBUFFER, framebuffer );
        bloom->samples = 0;
        f->GetIntegerv( GLAO_SAMPLES, &bloom->samples );
        if (bloom->samples > 0)
            gl_ao_target( f, &bloom->whole, &bloom->whole_fb, named ? named + i + 1 : 0, GLPFX_RGBA8, GLPFX_RGBA,
                          GLPFX_UNSIGNED_BYTE, GLPFX_COLOR_ATTACHMENT0, GLPFX_NEAREST, width, height );
        bloom->from = framebuffer;
        bloom->width = width;
        bloom->height = height;
    }
    gl_ao_smaller( f, framebuffer, bloom->samples > 0 ? bloom->whole_fb : 0, bloom->picture_fb, 2, x, y, width, height );
}

static void gl_bloom_pass( const struct gl_postfx_funcs *f, const struct gl_ao_funcs *g, const struct gl_bloom *bloom, int which,
                           const float place[4], const float texel[2], const float how[4] )
{
    const int *uniform = bloom->uniforms[which];

    f->UseProgram( bloom->programs[which] );
    if (uniform[GLBLOOM_PLACE] >= 0) g->Uniform4f( uniform[GLBLOOM_PLACE], place[0], place[1], place[2], place[3] );
    if (uniform[GLBLOOM_TEXEL] >= 0) g->Uniform4f( uniform[GLBLOOM_TEXEL], texel[0], texel[1], 0.0f, 0.0f );
    if (uniform[GLBLOOM_HOW] >= 0) g->Uniform4f( uniform[GLBLOOM_HOW], how[0], how[1], how[2], how[3] );
    gl_ao_triangle( f, g, bloom->quick );
}

/* As gl_ao_draw: over the picture at x, y of width x height in the framebuffer
 * the program draws in, its context current. */
static int gl_bloom_draw( const struct gl_postfx_funcs *f, const struct gl_ao_funcs *g, struct gl_bloom *bloom, int mode, int quick,
                          int x, int y, int width, int height, char *error, size_t error_size )
{
    struct gl_ao_saved saved;
    int i, done = 0;

    if (error_size) error[0] = 0;
    if (bloom->failed || mode <= GL_BLOOM_OFF || mode >= GL_BLOOM_COUNT || width < 128 || height < 128) return 0;
    gl_ao_begin( f, g, quick, &bloom->array, &saved );
    gl_ao_cost_begin( g, &bloom->cost );
    if (gl_bloom_programs( f, bloom, quick, error, error_size ))
    {
        const float half[2] = { 2.0f / width, 2.0f / height };
        const float over[4] = { x, y, 1.0f / width, 1.0f / height };
        float how[4] = { GL_BLOOM_FROM, 0.0f, 1.0f, 0.0f }, place[GL_BLOOM_LEVELS][4];

        gl_bloom_take( f, bloom, saved.draw_fb, x, y, width, height );
        f->ColorMask( 1, 1, 1, 0 );
        for (i = 0; i < GL_BLOOM_LEVELS; i++)
        {
            const int across = gl_bloom_size( width, i ), down = gl_bloom_size( height, i );

            place[i][0] = place[i][1] = 0.0f;
            place[i][2] = 1.0f / across;
            place[i][3] = 1.0f / down;
            gl_ao_bind( f, 0, i ? bloom->levels[i - 1] : bloom->picture );
            f->BindFramebuffer( GLPFX_DRAW_FRAMEBUFFER, bloom->levels_fb[i] );
            f->Viewport( 0, 0, across, down );
            gl_bloom_pass( f, g, bloom, i ? GLBLOOM_DOWN : GLBLOOM_BRIGHT, place[i], i ? place[i - 1] + 2 : half, how );
        }
        f->Enable( GLPFX_BLEND );
        g->BlendEquationSeparate( GLAO_FUNC_ADD, GLAO_FUNC_ADD );
        g->BlendFuncSeparate( GLBLOOM_SRC_ALPHA, GLBLOOM_ONE_MINUS_SRC_ALPHA, GLAO_ZERO, GLAO_ONE );
        how[0] = GL_BLOOM_WIDE;
        for (i = GL_BLOOM_LEVELS - 2; i >= 0; i--)
        {
            gl_ao_bind( f, 0, bloom->levels[i + 1] );
            f->BindFramebuffer( GLPFX_DRAW_FRAMEBUFFER, bloom->levels_fb[i] );
            f->Viewport( 0, 0, gl_bloom_size( width, i ), gl_bloom_size( height, i ));
            gl_bloom_pass( f, g, bloom, GLBLOOM_UP, place[i], place[i + 1] + 2, how );
        }
        g->BlendFuncSeparate( GLBLOOM_ONE_MINUS_DST_COLOR, GLAO_ONE, GLAO_ZERO, GLAO_ONE );
        gl_bloom_strength( mode, &how[0], &how[1] );
        gl_ao_bind( f, 0, bloom->levels[0] );
        gl_ao_bind( f, 1, bloom->picture );
        gl_ao_bind( f, 2, bloom->levels[GL_BLOOM_LEVELS - 1] );
        f->BindFramebuffer( GLPFX_DRAW_FRAMEBUFFER, saved.draw_fb );
        f->Viewport( x, y, width, height );
        gl_bloom_pass( f, g, bloom, GLBLOOM_APPLY, over, half, how );
        done = 1;
    }
    else bloom->failed = 1;
    gl_ao_cost_end( g, &bloom->cost );
    gl_ao_restore( f, g, quick, &saved );
    return done;
}

#endif
