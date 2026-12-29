/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later. */
/*
 * Distance fog over an OpenGL program's world (distance-fog=light, medium or
 * strong in its settings): the air between the eye and what is far away, which
 * makes large places look large.
 *
 * It is a look alone. The program draws all it drew, and what the depth buffer
 * says of each pixel tells how much of the air lies before it.
 *
 *   air     its colour, in a picture of one pixel: a mean of what can be seen
 *           far away, less of what is near. So the far end of a dark hall goes
 *           into the dark and not into a grey, black stays black, and a place
 *           that is as bright as what is round it stays as it is. It follows
 *           the picture within some tenths of a second and does not flicker.
 *   apply   over the picture at its full size: so much of the air for each
 *           pixel. What is near is not written at all.
 *
 * How far away is the way to a place, not its depth: that changes at the edges
 * as a view turns, and the fog would go with it.
 *
 * The sky has none. It is where no depth was drawn, or a box round the eye, as
 * id Tech 2 draws it, at 2300 of its units, which are 575 near planes. Each pixel of such a box is on a plane that passes the eye that
 * far off, which nothing else in a world is: a floor passes it at the height
 * of a man, however far it goes, and a wall to the side at its distance to the
 * side. A wall right ahead that far off is taken for the sky, and being nearly
 * all that is far away then it has the air's colour already.
 *
 * Only for programs whose lens is known (gl_scene.h), before their 2D: over
 * another's finished picture it would go over the status bar and texts. It
 * takes the depth ambient occlusion has (gl_ao.h) or has it take one, goes
 * after that and before bloom, so that lamps shine through it.
 * tests/gl_fog.c runs it over Mesa.
 */
#ifndef WINE_NX_GL_FOG_H
#define WINE_NX_GL_FOG_H

#include "gl_ao.h"

enum gl_fog_mode { GL_FOG_OFF, GL_FOG_LIGHT, GL_FOG_MEDIUM, GL_FOG_STRONG, GL_FOG_COUNT };

static inline const char *gl_fog_mode_name( int mode )
{
    static const char *const names[GL_FOG_COUNT] = { "off", "light", "medium", "strong" };

    return mode > GL_FOG_OFF && mode < GL_FOG_COUNT ? names[mode] : names[0];
}

/* The most there is of it, and how far it is to two thirds of that, in near
 * planes, of which id's games have ten a metre. */
static inline void gl_fog_strength( int mode, float *most, float *range )
{
    static const float all[GL_FOG_COUNT][2] = { { 0.0f, 1.0f }, { 0.4f, 700.0f }, { 0.6f, 500.0f }, { 0.8f, 300.0f } };

    *most = all[mode][0];
    *range = all[mode][1];
}

/* The uniforms, vectors of four as gl_ao.h's:
 *   depths  a lens: scale, base, values, far_plane
 *   view    how far a pixel of the picture goes to the side, as parts of the
 *           distance, and where the first one is
 *   how     where the picture starts in its framebuffer; the most, and range
 *   more    air: how much of this frame's; apply: whether the depth is fine
 *           enough to tell a box round the eye */

/* None at hand, and evenly from some metres on. */
#define GL_FOG_AMOUNT \
    "float amount(float n, vec2 side)\n" \
    "{\n" \
    "    float away = length(vec3(side, 1.0)) / n;\n" \
    "    return how.z * (1.0 - exp(-away * away / ((away + 80.0) * how.w)));\n" \
    "}\n"

static const char gl_fog_air[] =
    "#version 130\n"
    "uniform sampler2D depth;\n"
    "uniform sampler2D picture;\n"
    "uniform vec4 depths;\n"
    "uniform vec4 view;\n"
    "uniform vec4 how;\n"
    "uniform vec4 more;\n"
    "out vec4 result;\n"
    GL_AO_NEARNESS
    GL_FOG_AMOUNT
    "void main()\n"
    "{\n"
    "    vec2 size = vec2(textureSize(depth, 0));\n"
    "    vec4 all = vec4(0.0);\n"
    "    for (int i = 0; i < 384; i++)\n"
    "    {\n"
    "        vec2 at = (vec2(i % 24, i / 24) + 0.5) / vec2(24.0, 16.0), pixel = floor(at * size);\n"
    "        float n = max(nearness(texelFetch(depth, ivec2(pixel), 0).r), 1e-5);\n"
    "        float part = amount(n, pixel * view.xy + view.zw);\n"
    "        all += vec4(textureLod(picture, at, 0.0).rgb, 1.0) * (part * part + 1e-5);\n"
    "    }\n"
    "    vec3 air = all.rgb / all.w;\n"
    /* Air has less colour than what is seen through it, and catches some light
     * of its own, which is seen in the dark and not by day. */
    "    float light = dot(air, vec3(0.299, 0.587, 0.114));\n"
    "    air = mix(vec3(light), air, 0.7) * mix(1.6, 1.05, sqrt(light));\n"
    /* With little that is far away nothing is learned of it. */
    "    result = vec4(min(air, 1.0), min(more.x * clamp(all.w * 0.5, 0.05, 1.0), 1.0));\n"
    "}\n";

static const char gl_fog_apply[] =
    "#version 130\n"
    "uniform sampler2D depth;\n"
    "uniform sampler2D air;\n"
    "uniform vec4 depths;\n"
    "uniform vec4 view;\n"
    "uniform vec4 how;\n"
    "uniform vec4 more;\n"
    "out vec4 result;\n"
    GL_AO_NEARNESS
    GL_FOG_AMOUNT
    "ivec2 at;\n"
    "float beside(int x, int y) { return nearness(texelFetch(depth, clamp(at + ivec2(x, y), ivec2(0), textureSize(depth, 0) - 1), 0).r); }\n"
    "void main()\n"
    "{\n"
    "    at = ivec2(floor(gl_FragCoord.xy - how.xy));\n"
    "    float n = beside(0, 0);\n"
    "    if (n <= 0.0 || texelFetch(depth, at, 0).r >= 1.0) discard;\n"      /* nothing was drawn there */
    "    vec2 side = vec2(at) * view.xy + view.zw;\n"
    "    float part = amount(n, side);\n"
    "    if (part < 0.004) discard;\n"
    /* How far off the plane it is on passes the eye. At an edge the side that
     * changes less is the same one. */
    "    if (n < 0.0027)\n"
    "    {\n"
    "        vec2 one = vec2(beside(3, 0) - n, beside(0, 3) - n), other = vec2(n - beside(-3, 0), n - beside(0, -3));\n"
    "        vec2 pick = max(vec2(lessThan(abs(one), abs(other))), vec2(lessThan(at, ivec2(3))));\n"
    "        pick *= vec2(lessThan(at, textureSize(depth, 0) - 3));\n"      /* outside the picture is nothing */
    "        vec2 slope = mix(other, one, pick) / (3.0 * view.xy);\n"
    "        float passes = more.x > 0.5 ? 1.0 / length(vec3(slope, n - dot(slope, side))) : 1.0 / n;\n"
    "        part *= 1.0 - smoothstep(430.0, 520.0, passes);\n"
    "        if (part < 0.004) discard;\n"
    "    }\n"
    "    vec3 c = texelFetch(air, ivec2(0), 0).rgb;\n"
    /* Half a step of the screen's more or less, so that it has no rings, and
     * none of that in the dark. */
    "    float noise = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715)))) - 0.5;\n"
    "    result = vec4(c + noise * min(vec3(1.0 / (255.0 * part)), 2.0 * c), part);\n"
    "}\n";

#define GLFOG_RGBA16F               0x881A
#define GLFOG_SRC_ALPHA             0x0302
#define GLFOG_ONE_MINUS_SRC_ALPHA   0x0303
#define GLFOG_NAMES                 16      /* its texture's after GLAO_NAMES */

enum { GLFOG_AIR, GLFOG_APPLY, GLFOG_PASSES };
enum { GLFOG_DEPTHS, GLFOG_VIEW, GLFOG_HOW, GLFOG_MORE, GLFOG_UNIFORMS };

/* The program's own names for it, in one context. */
struct gl_fog
{
    unsigned int programs[GLFOG_PASSES];
    int uniforms[GLFOG_PASSES][GLFOG_UNIFORMS];
    int made, quick;            /* they are there, and whether for a compatibility context */
    unsigned int air, air_fb;   /* a texture of one pixel */
    int seen;                   /* it has a colour */
    unsigned int array;
    int failed;                 /* for good, in this context */
    struct gl_ao_cost cost;
};

static int gl_fog_programs( const struct gl_postfx_funcs *f, struct gl_fog *fog, int quick, char *error, size_t size )
{
    static const char *const fragments[GLFOG_PASSES] = { gl_fog_air, gl_fog_apply };
    static const char *const uniforms[GLFOG_UNIFORMS] = { "depths", "view", "how", "more" };
    static const char *const textures[3] = { "depth", "picture", "air" };
    int i, k;

    if (fog->made && fog->quick == quick) return 1;
    for (i = 0; i < GLFOG_PASSES; i++)
    {
        if (fog->programs[i]) f->DeleteProgram( fog->programs[i] );
        if (!(fog->programs[i] = gl_ao_link( f, quick ? gl_ao_quick_vertex : gl_postfx_vertex, 1, &fragments[i], error, size )))
            return 0;
        f->UseProgram( fog->programs[i] );
        for (k = 0; k < GLFOG_UNIFORMS; k++) fog->uniforms[i][k] = f->GetUniformLocation( fog->programs[i], uniforms[k] );
        for (k = 0; k < 3; k++)
        {
            const int location = f->GetUniformLocation( fog->programs[i], textures[k] );

            if (location >= 0) f->Uniform1i( location, GLAO_UNIT + (k ? 1 : 0) );
        }
    }
    if (!fog->air)
        gl_ao_target( f, &fog->air, &fog->air_fb, quick ? GLFOG_NAMES : 0, GLFOG_RGBA16F, GLPFX_RGBA, GLDEPTH_FLOAT,
                      GLPFX_COLOR_ATTACHMENT0, GLPFX_NEAREST, 1, 1 );
    fog->quick = quick;
    return fog->made = 1;
}

/* As gl_ao_draw: over the picture at x, y of width x height in the framebuffer
 * the program draws in, its context current. taken: ao has this frame's depth
 * already, else it takes it now. */
static int gl_fog_draw( const struct gl_postfx_funcs *f, const struct gl_ao_funcs *g, struct gl_fog *fog, struct gl_ao *ao, int taken,
                        int mode, int quick, int x, int y, int width, int height, const struct gl_ao_lens *lens, char *error,
                        size_t error_size )
{
    struct gl_ao_saved saved;
    int i, done = 0;

    if (error_size) error[0] = 0;
    if (fog->failed || ao->failed || mode <= GL_FOG_OFF || mode >= GL_FOG_COUNT || width < 128 || height < 128) return 0;
    gl_ao_begin( f, g, quick, &fog->array, &saved );
    gl_ao_cost_begin( g, &fog->cost );
    if (gl_fog_programs( f, fog, quick, error, error_size ) &&
        (taken || gl_ao_take( f, ao, quick, saved.draw_fb, x, y, width, height, error, error_size )))
    {
        const int coarse = gl_depth_formats[ao->format].internal == 0x81A5 /* DEPTH_COMPONENT16 */;
        float most, range;

        gl_fog_strength( mode, &most, &range );
        for (i = 0; i < GLFOG_PASSES; i++)
        {
            const int *uniform = fog->uniforms[i];

            f->UseProgram( fog->programs[i] );
            g->Uniform4f( uniform[GLFOG_DEPTHS], lens->scale, lens->base, lens->values, lens->far_plane );
            g->Uniform4f( uniform[GLFOG_VIEW], 2.0f * lens->slope[0] / width, 2.0f * lens->slope[1] / height,
                          (lens->middle[0] - 1.0f + 1.0f / width) * lens->slope[0], (lens->middle[1] - 1.0f + 1.0f / height) * lens->slope[1] );
            g->Uniform4f( uniform[GLFOG_HOW], x, y, most, range );
            g->Uniform4f( uniform[GLFOG_MORE], i == GLFOG_APPLY ? !coarse : fog->seen ? 0.1f : 20.0f, 0.0f, 0.0f, 0.0f );
        }
        f->Enable( GLPFX_BLEND );
        g->BlendEquationSeparate( GLAO_FUNC_ADD, GLAO_FUNC_ADD );
        g->BlendFuncSeparate( GLFOG_SRC_ALPHA, GLFOG_ONE_MINUS_SRC_ALPHA, GLAO_ZERO, GLAO_ONE );
        f->ColorMask( 1, 1, 1, 0 );
        gl_ao_bind( f, 0, ao->depth );
        gl_ao_bind( f, 1, ao->picture );
        f->BindFramebuffer( GLPFX_DRAW_FRAMEBUFFER, fog->air_fb );
        f->Viewport( 0, 0, 1, 1 );
        f->UseProgram( fog->programs[GLFOG_AIR] );
        gl_ao_triangle( f, g, quick );
        fog->seen = 1;
        gl_ao_bind( f, 1, fog->air );
        f->BindFramebuffer( GLPFX_DRAW_FRAMEBUFFER, saved.draw_fb );
        f->Viewport( x, y, width, height );
        f->UseProgram( fog->programs[GLFOG_APPLY] );
        gl_ao_triangle( f, g, quick );
        done = 1;
    }
    else fog->failed = 1;
    gl_ao_cost_end( g, &fog->cost );
    gl_ao_restore( f, g, quick, &saved );
    return done;
}

#endif
