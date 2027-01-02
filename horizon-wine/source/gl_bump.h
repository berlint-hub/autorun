/* Copyright 2027 Wine-NX contributors. LGPL-2.1-or-later. */
/*
 * Bump mapping over an OpenGL program's world (bump-mapping=light, medium or
 * strong in its settings): walls, roads and wood have the relief their textures
 * only paint. What is taken for high and low, and the light that falls on it,
 * are look.h's; Vulkan's and Direct3D's is in winnx_look.h's pass.
 *
 * It is drawn before the program's 2D where that is known (gl_scene.h), as
 * ambient occlusion is and after that, so that texts and status bars have none;
 * before distance fog and bloom, which lie over it. With the program's lens
 * known it goes by the depth too, in the copy ambient occlusion has (gl_ao.h)
 * or has it take.
 *
 * A place without a slope is not written at all. What is, is written anew out of
 * the copy of the picture and not blended, which would round how much there is
 * of it to a 128th. tests/gl_bump.c runs it over Mesa.
 */
#ifndef WINE_NX_GL_BUMP_H
#define WINE_NX_GL_BUMP_H

#include "gl_ao.h"
#include "look.h"

/* The uniforms, vectors of four as gl_ao.h's:
 *   place   where the picture starts in its framebuffer, and 1 / its size
 *   depths  a lens
 *   lit     the way to the light, how strong, and whether there is a depth */
static const char gl_bump_apply[] =
    "#version 130\n"
    "uniform sampler2D picture;\n"
    "uniform sampler2D depth;\n"
    "uniform vec4 place;\n"
    "uniform vec4 depths;\n"
    "uniform vec4 lit;\n"
    "out vec4 result;\n"
    GL_AO_NEARNESS
    LOOK_BUMPS
    "void main()\n"
    "{\n"
    "    vec2 at = (gl_FragCoord.xy - place.xy) * place.zw;\n"
    "    float more = lit.z * bumps(at, lit.xy);\n"
    "    if (abs(more) < 0.002) discard;\n"
    "    if (lit.w > 0.5) more *= ground(at, 3.0 * lit.xy);\n"
    "    result = vec4(min(texelFetch(picture, ivec2(gl_FragCoord.xy - place.xy), 0).rgb * (1.0 + more), 1.0), 1.0);\n"
    "}\n";

#define GLBUMP_NAMES    24      /* its texture's after GLAO_NAMES */

enum { GLBUMP_PLACE, GLBUMP_DEPTHS, GLBUMP_LIT, GLBUMP_UNIFORMS };

/* The program's own names for it, in one context. */
struct gl_bump
{
    unsigned int program;
    int uniforms[GLBUMP_UNIFORMS];
    int made, quick;            /* it is there, and whether for a compatibility context */
    int width, height;          /* of the picture it is for */
    unsigned int picture, picture_fb;
    unsigned int array;
    int flat;                   /* there is no depth to be had */
    int failed;                 /* for good, in this context */
    struct gl_ao_cost cost;
};

static int gl_bump_program( const struct gl_postfx_funcs *f, struct gl_bump *bump, int quick, char *error, size_t size )
{
    static const char *const fragment = gl_bump_apply, *const uniforms[GLBUMP_UNIFORMS] = { "place", "depths", "lit" };
    int i;

    if (bump->made && bump->quick == quick) return 1;
    if (bump->program) f->DeleteProgram( bump->program );
    if (!(bump->program = gl_ao_link( f, quick ? gl_ao_quick_vertex : gl_postfx_vertex, 1, &fragment, error, size ))) return 0;
    f->UseProgram( bump->program );
    for (i = 0; i < GLBUMP_UNIFORMS; i++) bump->uniforms[i] = f->GetUniformLocation( bump->program, uniforms[i] );
    f->Uniform1i( f->GetUniformLocation( bump->program, "picture" ), GLAO_UNIT );
    f->Uniform1i( f->GetUniformLocation( bump->program, "depth" ), GLAO_UNIT + 1 );
    bump->quick = quick;
    return bump->made = 1;
}

/* As gl_ao_draw: over the picture at x, y of width x height in the framebuffer
 * the program draws in, its context current. lens is NULL where nobody knows
 * one; *taken says whether ao has this frame's depth already, and does then. */
static int gl_bump_draw( const struct gl_postfx_funcs *f, const struct gl_ao_funcs *g, struct gl_bump *bump, struct gl_ao *ao,
                         int *taken, int mode, int quick, int x, int y, int width, int height, const struct gl_ao_lens *lens,
                         char *error, size_t error_size )
{
    struct gl_ao_saved saved;
    int done = 0;

    if (error_size) error[0] = 0;
    if (bump->failed || mode <= LOOK_OFF || mode >= LOOK_COUNT || width < 128 || height < 128) return 0;
    gl_ao_begin( f, g, quick, &bump->array, &saved );
    gl_ao_cost_begin( g, &bump->cost );
    if (gl_bump_program( f, bump, quick, error, error_size ))
    {
        float lit[2];

        if (lens && !*taken && !bump->flat && !ao->failed)
        {
            *taken = gl_ao_take( f, ao, quick, saved.draw_fb, x, y, width, height, error, error_size );
            bump->flat = !*taken;
        }
        if (bump->width != width || bump->height != height || (!quick && !f->IsTexture( bump->picture )))
        {
            if (!quick && !f->IsTexture( bump->picture )) bump->picture = 0;
            if (!quick && !f->IsFramebuffer( bump->picture_fb )) bump->picture_fb = 0;
            gl_ao_target( f, &bump->picture, &bump->picture_fb, quick ? GLBUMP_NAMES : 0, GLPFX_RGBA8, GLPFX_RGBA,
                          GLPFX_UNSIGNED_BYTE, GLPFX_COLOR_ATTACHMENT0, GLPFX_LINEAR, width, height );
            bump->width = width;
            bump->height = height;
        }
        f->BindFramebuffer( GLPFX_READ_FRAMEBUFFER, saved.draw_fb );
        f->BindFramebuffer( GLPFX_DRAW_FRAMEBUFFER, bump->picture_fb );
        f->BlitFramebuffer( x, y, x + width, y + height, 0, 0, width, height, GLPFX_COLOR_BUFFER_BIT, GLPFX_NEAREST );
        look_lit( width, height, 1, lit );
        f->UseProgram( bump->program );
        g->Uniform4f( bump->uniforms[GLBUMP_PLACE], x, y, 1.0f / width, 1.0f / height );
        if (lens && *taken) g->Uniform4f( bump->uniforms[GLBUMP_DEPTHS], lens->scale, lens->base, lens->values, lens->far_plane );
        g->Uniform4f( bump->uniforms[GLBUMP_LIT], lit[0], lit[1], look_bump( mode ), lens && *taken );
        gl_ao_bind( f, 0, bump->picture );
        gl_ao_bind( f, 1, lens && *taken ? ao->depth : bump->picture );
        f->BindFramebuffer( GLPFX_DRAW_FRAMEBUFFER, saved.draw_fb );
        f->Viewport( x, y, width, height );
        f->ColorMask( 1, 1, 1, 0 );
        gl_ao_triangle( f, g, quick );
        done = 1;
    }
    else bump->failed = 1;
    gl_ao_cost_end( g, &bump->cost );
    gl_ao_restore( f, g, quick, &saved );
    return done;
}

#endif
