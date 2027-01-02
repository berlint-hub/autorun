/* Copyright 2027 Wine-NX contributors. LGPL-2.1-or-later. */
/*
 * Clarity and trails over a program's finished picture (clarity and trails=
 * light, medium or strong in its settings), in one pass.
 *
 * Clarity is contrast of what is some dozens of pixels across: a stone in a
 * wall, a face before what is behind it. How bright the surroundings of each
 * pixel are is in a picture of a quarter of the size, blurred there and in
 * smaller ones; the pixel goes further away from that, the less so the
 * further it is already, as an edge between light and dark would get a rim.
 * Its colour stays, and so does what is nearly black or white.
 *
 * Trails are what the PlayStation 2's games had for motion blur: the picture
 * that was shown before stays and the new one is drawn over it half through,
 * so that what moves draws echoes of itself after it. They go by the time
 * between frames and not by their number, and each is a step weaker than the
 * one before whatever it began with, so that none of them stays for good.
 *
 * For OpenGL programs (winnx_opengl.c, at the swap) this file runs it itself.
 * Vulkan and Direct3D (winnx_look.h) have the same shaders from
 * tools/make_postfx_shaders.py, which is to be run after a change here; there
 * it sharpens by depth as well, for which OpenGL's RCAS does (gl_postfx.h).
 * tests/gl_look.c runs it over Mesa.
 */
#ifndef WINE_NX_GL_LOOK_H
#define WINE_NX_GL_LOOK_H

#include "gl_bloom.h"
#include "look.h"

/* The uniforms, vectors of four as gl_bloom.h's:
 *   place   where the target's first pixel is, and 1 / its size
 *   texel   1 / the size of the picture that is read
 *   what    clarity's strength; how much is kept of the picture before; how
 *           strong to sharpen; whether the target is written as light
 *   depths, spot    a lens and where the picture is in the depth buffer, as
 *           parts of it: all 0 without one
 *   lit     Vulkan's alone, for bump mapping: the way of a pixel to the light,
 *           and how strong; OpenGL's is done before (gl_bump.h) */

/* How bright four by four pixels are. */
static const char gl_look_light[] =
    "#version 130\n"
    "uniform sampler2D from;\n"
    "uniform vec4 place;\n"
    "uniform vec4 texel;\n"
    "out vec4 result;\n"
    "void main()\n"
    "{\n"
    "    vec2 at = gl_FragCoord.xy * place.zw;\n"
    "    vec3 all = textureLod(from, at - texel.xy, 0.0).rgb + textureLod(from, at + texel.xy, 0.0).rgb\n"
    "             + textureLod(from, at + vec2(texel.x, -texel.y), 0.0).rgb + textureLod(from, at + vec2(-texel.x, texel.y), 0.0).rgb;\n"
    "    result = vec4(dot(all, vec3(0.299, 0.587, 0.114) * 0.25));\n"
    "}\n";

static const char gl_look_vertex[] =
    "#version 130\n"
    "uniform sampler2D depth;\n"
    "uniform vec4 depths;\n"
    "uniform vec4 spot;\n"
    "flat out float seen;\n"
    GL_AO_NEARNESS
    LOOK_KNOWN
    "void main()\n"
    "{\n"
    "    vec2 uv = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);\n"
    "    seen = spot.z != 0.0 ? known() : 0.0;\n"
    "    gl_Position = vec4(uv * 2.0 - 1.0, 0.0, 1.0);\n"
    "}\n";

static const char gl_look_apply[] =
    "#version 130\n"
    "uniform sampler2D from;\n"
    "uniform sampler2D picture;\n"
    "uniform sampler2D before;\n"
    "uniform sampler2D depth;\n"
    "uniform vec4 place;\n"
    "uniform vec4 what;\n"
    "uniform vec4 depths;\n"
    "uniform vec4 spot;\n"
    "uniform vec4 lit;\n"
    "flat in float seen;\n"
    "out vec4 result;\n"
    GL_AO_NEARNESS
    LOOK_SHARP
    LOOK_BUMPS
    "ivec2 last;\n"
    "vec3 read(ivec2 p) { return texelFetch(picture, clamp(p, ivec2(0), last), 0).rgb; }\n"
    "void main()\n"
    "{\n"
    "    vec2 at = (gl_FragCoord.xy - place.xy) * place.zw;\n"
    "    ivec2 p = ivec2(gl_FragCoord.xy - place.xy);\n"
    "    last = textureSize(picture, 0) - 1;\n"
    "    vec3 e = read(p), c = e;\n"
    /* FSR's RCAS, as gl_postfx.h has it. */
    "    if (what.z > 0.0)\n"
    "    {\n"
    "        float strength = what.z;\n"
    "        if (seen > 0.0) strength *= mix(1.0, sharp(nearness(textureLod(depth, spot.xy + at * spot.zw, 0.0).r)), seen);\n"
    "        vec3 b = read(p + ivec2(0, 1)), d = read(p + ivec2(-1, 0)), f = read(p + ivec2(1, 0)), h = read(p + ivec2(0, -1));\n"
    "        vec3 low = min(min(b, d), min(f, h)), high = max(max(b, d), max(f, h));\n"
    "        vec3 room = min(min(low, e) / max(4.0 * high, vec3(1.0 / 65536.0)), (1.0 - max(high, e)) / max(4.0 - 4.0 * low, vec3(1.0 / 65536.0)));\n"
    "        float push = clamp(min(room.r, min(room.g, room.b)), 0.0, 0.1875) * strength;\n"
    "        c = clamp((e - push * (b + d + f + h)) / (1.0 - 4.0 * push), 0.0, 1.0);\n"
    "    }\n"
    "    if (lit.z > 0.0)\n"
    "    {\n"
    "        float more = lit.z * bumps(at, lit.xy);\n"
    "        if (seen > 0.0) more *= mix(1.0, ground(spot.xy + at * spot.zw, 3.0 * lit.xy * spot.zw), seen);\n"
    "        c = min(c * (1.0 + more), 1.0);\n"
    "    }\n"
    "    if (what.x > 0.0)\n"
    "    {\n"
    "        float light = dot(c, vec3(0.299, 0.587, 0.114)), off = light - textureLod(from, at, 0.0).r;\n"
    "        off *= what.x * smoothstep(0.0, 0.15, light) * (1.0 - smoothstep(0.75, 1.0, light)) / (1.0 + 6.0 * abs(off));\n"
    "        c = min(c * (max(light + off, 0.0) / max(light, 0.001)), 1.0);\n"
    "    }\n"
    "    if (what.y > 0.0)\n"
    "    {\n"
    "        vec3 off = texelFetch(before, p, 0).rgb - c;\n"
    "        c += sign(off) * floor(abs(off) * what.y * 255.0) / 255.0;\n"
    "    }\n"
    "    if (what.w > 0.5) c = mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)), step(vec3(0.04045), c));\n"
    "    result = vec4(c, 1.0);\n"
    "}\n";

/* ------------------------------------------------------------------------- */
/* OpenGL's */

enum { GLLOOK_LIGHT, GLLOOK_DOWN, GLLOOK_UP, GLLOOK_APPLY, GLLOOK_PASSES };
enum { GLLOOK_PLACE, GLLOOK_TEXEL, GLLOOK_HOW, GLLOOK_WHAT, GLLOOK_UNIFORMS };

/* The program's own names for it, in one context. */
struct gl_look
{
    unsigned int programs[GLLOOK_PASSES];
    int uniforms[GLLOOK_PASSES][GLLOOK_UNIFORMS];
    int width, height;          /* of the picture they are for */
    unsigned int picture, before, levels[LOOK_LEVELS];  /* textures: it as the program drew it, as it was shown last, */
    unsigned int picture_fb, before_fb, levels_fb[LOOK_LEVELS];
    unsigned int array;
    int shown;                  /* before has one */
    int failed;                 /* for good, in this context */
    struct gl_ao_cost cost;
};

static int gl_look_programs( const struct gl_postfx_funcs *f, struct gl_look *look, char *error, size_t size )
{
    static const char *const fragments[GLLOOK_PASSES] = { gl_look_light, gl_bloom_down, gl_bloom_up, gl_look_apply };
    static const char *const uniforms[GLLOOK_UNIFORMS] = { "place", "texel", "how", "what" };
    static const char *const textures[3] = { "from", "picture", "before" };
    int i, k;

    for (i = 0; i < GLLOOK_PASSES; i++)
    {
        /* A program of the game's may delete names it never made. */
        if (look->programs[i] && f->IsProgram( look->programs[i] )) continue;
        if (!(look->programs[i] = gl_ao_link( f, i == GLLOOK_APPLY ? gl_look_vertex : gl_postfx_vertex, 1, &fragments[i],
                                              error, size )))
            return 0;
        f->UseProgram( look->programs[i] );
        for (k = 0; k < GLLOOK_UNIFORMS; k++) look->uniforms[i][k] = f->GetUniformLocation( look->programs[i], uniforms[k] );
        for (k = 0; k < 3; k++)
        {
            const int location = f->GetUniformLocation( look->programs[i], textures[k] );

            if (location >= 0) f->Uniform1i( location, GLAO_UNIT + k );
        }
    }
    return 1;
}

static void gl_look_textures( const struct gl_postfx_funcs *f, struct gl_look *look, int width, int height )
{
    int i, there = look->width == width && look->height == height && f->IsTexture( look->picture ) &&
                   f->IsTexture( look->before ) && f->IsFramebuffer( look->picture_fb ) && f->IsFramebuffer( look->before_fb );

    for (i = 0; there && i < LOOK_LEVELS; i++) there = f->IsTexture( look->levels[i] ) && f->IsFramebuffer( look->levels_fb[i] );
    if (there) return;
    if (!f->IsTexture( look->picture )) look->picture = 0;
    if (!f->IsTexture( look->before )) look->before = 0;
    if (!f->IsFramebuffer( look->picture_fb )) look->picture_fb = 0;
    if (!f->IsFramebuffer( look->before_fb )) look->before_fb = 0;
    gl_ao_target( f, &look->picture, &look->picture_fb, 0, GLPFX_RGBA8, GLPFX_RGBA, GLPFX_UNSIGNED_BYTE, GLPFX_COLOR_ATTACHMENT0,
                  GLPFX_LINEAR, width, height );
    gl_ao_target( f, &look->before, &look->before_fb, 0, GLPFX_RGBA8, GLPFX_RGBA, GLPFX_UNSIGNED_BYTE, GLPFX_COLOR_ATTACHMENT0,
                  GLPFX_NEAREST, width, height );
    for (i = 0; i < LOOK_LEVELS; i++)
    {
        if (!f->IsTexture( look->levels[i] )) look->levels[i] = 0;
        if (!f->IsFramebuffer( look->levels_fb[i] )) look->levels_fb[i] = 0;
        gl_ao_target( f, &look->levels[i], &look->levels_fb[i], 0, GLAO_R8, GLAO_RED, GLPFX_UNSIGNED_BYTE, GLPFX_COLOR_ATTACHMENT0,
                      GLPFX_LINEAR, gl_bloom_size( width, i ), gl_bloom_size( height, i ) );
    }
    look->width = width;
    look->height = height;
    look->shown = 0;
}

static void gl_look_pass( const struct gl_postfx_funcs *f, const struct gl_ao_funcs *g, const struct gl_look *look, int which,
                          const float place[4], const float texel[2], const float what[4] )
{
    const int *uniform = look->uniforms[which];

    f->UseProgram( look->programs[which] );
    if (uniform[GLLOOK_PLACE] >= 0) g->Uniform4f( uniform[GLLOOK_PLACE], place[0], place[1], place[2], place[3] );
    if (uniform[GLLOOK_TEXEL] >= 0) g->Uniform4f( uniform[GLLOOK_TEXEL], texel[0], texel[1], 0.0f, 0.0f );
    if (uniform[GLLOOK_HOW] >= 0) g->Uniform4f( uniform[GLLOOK_HOW], 1.0f, 0.0f, 0.0f, 0.0f );
    if (uniform[GLLOOK_WHAT] >= 0) g->Uniform4f( uniform[GLLOOK_WHAT], what[0], what[1], what[2], what[3] );
    f->DrawArrays( GLPFX_TRIANGLES, 0, 3 );
}

/* Over the bottom left width x height of framebuffer, 0 for the back buffer,
 * the program's context current. keeps is look_trail_keeps', trails whether
 * there are to be any: the picture is kept for the next one then. 1 when it
 * is there; 0 when it cannot be had, which error says. */
static int gl_look_draw( const struct gl_postfx_funcs *f, const struct gl_ao_funcs *g, struct gl_look *look, int clarity, int trails,
                         float keeps, unsigned int framebuffer, int width, int height, char *error, size_t error_size )
{
    struct gl_ao_saved saved;
    int i, done = 0, read_buffer = 0;

    if (error_size) error[0] = 0;
    if (look->failed || (clarity <= LOOK_OFF && !trails) || width < 128 || height < 128) return 0;
    gl_ao_begin( f, g, 0, &look->array, &saved );
    gl_ao_cost_begin( g, &look->cost );
    if (gl_look_programs( f, look, error, error_size ))
    {
        const float whole[4] = { 0.0f, 0.0f, 1.0f / width, 1.0f / height };
        float what[4] = { look_clarity( clarity ), 0.0f, 0.0f, 0.0f }, place[LOOK_LEVELS][4];

        gl_look_textures( f, look, width, height );
        if (trails && look->shown) what[1] = keeps;
        /* As it is in the back buffer or its framebuffer, whose read buffer is the program's to set. */
        f->BindFramebuffer( GLPFX_READ_FRAMEBUFFER, framebuffer );
        if (framebuffer) f->GetIntegerv( GLPFX_READ_BUFFER, &read_buffer );
        f->ReadBuffer( framebuffer ? GLPFX_COLOR_ATTACHMENT0 : GLPFX_BACK );
        f->BindFramebuffer( GLPFX_DRAW_FRAMEBUFFER, look->picture_fb );
        f->BlitFramebuffer( 0, 0, width, height, 0, 0, width, height, GLPFX_COLOR_BUFFER_BIT, GLPFX_NEAREST );
        for (i = 0; clarity > LOOK_OFF && i < LOOK_LEVELS; i++)
        {
            place[i][0] = place[i][1] = 0.0f;
            place[i][2] = 1.0f / gl_bloom_size( width, i );
            place[i][3] = 1.0f / gl_bloom_size( height, i );
            gl_ao_bind( f, 0, i ? look->levels[i - 1] : look->picture );
            f->BindFramebuffer( GLPFX_DRAW_FRAMEBUFFER, look->levels_fb[i] );
            f->Viewport( 0, 0, gl_bloom_size( width, i ), gl_bloom_size( height, i ) );
            gl_look_pass( f, g, look, i ? GLLOOK_DOWN : GLLOOK_LIGHT, place[i], i ? place[i - 1] + 2 : whole + 2, what );
        }
        for (i = LOOK_LEVELS - 2; clarity > LOOK_OFF && i >= 0; i--)
        {
            gl_ao_bind( f, 0, look->levels[i + 1] );
            f->BindFramebuffer( GLPFX_DRAW_FRAMEBUFFER, look->levels_fb[i] );
            f->Viewport( 0, 0, gl_bloom_size( width, i ), gl_bloom_size( height, i ) );
            gl_look_pass( f, g, look, GLLOOK_UP, place[i], place[i + 1] + 2, what );
        }
        gl_ao_bind( f, 0, look->levels[0] );
        gl_ao_bind( f, 1, look->picture );
        gl_ao_bind( f, 2, look->before );
        f->BindFramebuffer( GLPFX_DRAW_FRAMEBUFFER, framebuffer );
        f->Viewport( 0, 0, width, height );
        f->ColorMask( 1, 1, 1, 0 );
        gl_look_pass( f, g, look, GLLOOK_APPLY, whole, whole + 2, what );
        look->shown = trails;
        if (trails)
        {
            f->BindFramebuffer( GLPFX_DRAW_FRAMEBUFFER, look->before_fb );
            f->ColorMask( 1, 1, 1, 1 );
            f->BlitFramebuffer( 0, 0, width, height, 0, 0, width, height, GLPFX_COLOR_BUFFER_BIT, GLPFX_NEAREST );
        }
        if (framebuffer) f->ReadBuffer( read_buffer );
        done = 1;
    }
    else look->failed = 1;
    gl_ao_cost_end( g, &look->cost );
    gl_ao_restore( f, g, 0, &saved );
    return done;
}

#endif
