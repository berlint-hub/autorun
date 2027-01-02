/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later. */
/*
 * Ambient occlusion over a program's picture (ambient-occlusion=low, medium,
 * high or ultra in its settings): places that little light from around can reach, as
 * corners, folds and what stands on a floor, are darkened, by nothing but the
 * depth buffer the picture was drawn with.
 *
 * It is GTAO, from "Practical Realtime Strategies for Accurate Indirect
 * Occlusion" (Jorge Jimenez, Xian-Chun Wu, Angelo Pesce, Adrian Jarabo, 2016):
 * from a pixel the depth buffer is gone along to both sides of a line, the
 * highest angle at which something stands is found on each, and how much of
 * the hemisphere over the surface is open between them follows exactly. The
 * order of the terms and the way samples are spread and fade with distance are
 * XeGTAO's (Filip Strugar, Intel, MIT).
 *
 * Four passes, all fragment shaders:
 *   near       the depth of every second pixel each way (low, medium), of three
 *              in four (high) or all (ultra) as a nearness, near plane / distance. That is linear over a flat surface on the
 *              screen: what a surface goes on to be is known exactly.
 *   occlusion  one line for a pixel (low) or two (the others), turned another way
 *              for each of four by four pixels.
 *   smooth     the mean of the four by four round it that lie on its surface,
 *              which takes that pattern out; less of it on what is bright.
 *   apply      over the picture, at its full size, multiplied: each pixel by
 *              those of the four round it that are of its own depth.
 *
 * How large things are is not known, only distances in near planes. What is
 * looked at round a place grows with its distance first, a part of the screen,
 * and not beyond some fifteen near planes, which is a metre or two in the games
 * there are; so it fades out far away, before fog or sky would show it.
 *
 * For OpenGL programs (winnx_opengl.c, wine_nx_gl_ao_draw) this file runs it
 * too, into the framebuffer the program draws in; Vulkan's (win32u's
 * winnx_ao.h) has the same shaders from tools/make_postfx_shaders.py, which is
 * to be run after a change here. Self-contained, without GL headers, so that
 * tests/gl_ao.c runs it over Mesa on the host.
 */
#ifndef WINE_NX_GL_AO_H
#define WINE_NX_GL_AO_H

#include "gl_depth.h"
#include "ao_lens.h"

/* The uniforms are vectors of four, which Vulkan gets as push constants:
 *   place   where the picture's first pixel is in the depth buffer, and how
 *           far a pixel goes on there, both in its texels
 *   depths  a lens: scale, base, values, far_plane
 *   view    how far a pixel of the smaller picture goes to the side, as parts of
 *           the distance, and where the first one is
 *   size    of the smaller picture; the most a place is looked round, in its
 *           pixels; the reach
 *   how     where the picture starts in its framebuffer; the power for a
 *           framebuffer that is written as light; what to show
 *   grid    how the smaller picture lies in the whole one: gl_ao_grid */

static const char gl_ao_near[] =
    "#version 130\n"
    "uniform sampler2D depth;\n"
    "uniform vec4 place;\n"
    "uniform vec4 depths;\n"
    "uniform vec4 grid;\n"
    "out vec4 result;\n"
    GL_AO_NEARNESS
    "float at(vec2 pixel)\n"
    "{\n"
    "    ivec2 p = ivec2(floor(place.xy + (pixel + 0.5) * place.zw));\n"
    "    return nearness(texelFetch(depth, clamp(p, ivec2(0), textureSize(depth, 0) - 1), 0).r);\n"
    "}\n"
    "void main()\n"
    "{\n"
    "    vec2 wanted = floor(gl_FragCoord.xy) * grid.x + grid.y, pixel = floor(wanted + 0.5);\n"
    "    float n = at(pixel);\n"
    /* Between two pixels it is what the surface of the nearest goes on to be
     * there, and never a mean of two that lie before each other. */
    "    if (grid.z > 0.5 && n > 0.0)\n"
    "    {\n"
    "        vec2 up = vec2(at(pixel + vec2(1.0, 0.0)), at(pixel + vec2(0.0, 1.0))) - n;\n"
    "        vec2 down = n - vec2(at(pixel - vec2(1.0, 0.0)), at(pixel - vec2(0.0, 1.0)));\n"
    "        n = max(n + dot(mix(down, up, vec2(lessThan(abs(up), abs(down)))), wanted - pixel), 0.0);\n"
    "    }\n"
    "    result = vec4(n);\n"
    "}\n";

/* One of these comes before the next. */
static const char gl_ao_low[] =
    "#version 130\n#define LINES 1\n#define STEPS 4\n";
static const char gl_ao_medium[] =
    "#version 130\n#define LINES 2\n#define STEPS 5\n";
static const char gl_ao_occlusion[] =
    "#extension GL_ARB_texture_gather : require\n"
    "uniform sampler2D near;\n"
    "uniform vec4 view;\n"
    "uniform vec4 size;\n"
    "uniform vec4 grid;\n"
    "out vec4 result;\n"
    "const float PI = 3.14159265;\n"
    /* Lagarde's, right to a hundredth or so, which nobody sees in a shade. */
    "float angle(float c) { float a = abs(c), r = (1.5707963 - 0.156583 * a) * sqrt(max(1.0 - a, 0.0)); return c < 0.0 ? PI - r : r; }\n"
    "vec3 place_at(ivec2 p, float n) { return vec3(vec2(p) * view.xy + view.zw, 1.0) / max(n, 1e-6); }\n"
    "void main()\n"
    "{\n"
    "    ivec2 at = ivec2(gl_FragCoord.xy), last = ivec2(size.xy) - 1;\n"
    /* The four round it, out of two reads. */
    "    vec4 low = textureGather(near, gl_FragCoord.xy / size.xy - 0.5 / size.xy), high = textureGather(near, gl_FragCoord.xy / size.xy + 0.5 / size.xy);\n"
    "    float n = low.y;\n"
    "    float away = 1.0 / max(n, 1e-6);\n"
    /* Pixels it is looked round: a part of the screen while things are near. The
     * player's own hands are drawn before all else, nearer than anything can
     * be, and with depths of their own. */
    "    float radius = size.z / (1.0 + away * 0.0125);\n"
    "    float worth = smoothstep(3.0, 10.0, radius * grid.x) * smoothstep(2.0, 3.0, away) * (1.0 - smoothstep(0.5 * size.w, size.w, away));\n"
    "    if (worth <= 0.0) { result = vec4(1.0); return; }\n"
    /* Nearness goes evenly over a flat surface, so how it goes says which way
     * the surface looks. At an edge the side that changes less is the same one. */
    "    vec2 one = vec2(high.z - n, high.x - n), other = vec2(n - low.x, n - low.z);\n"
    "    vec2 pick = vec2(lessThan(abs(one), abs(other)));\n"
    "    pick = max(pick, vec2(equal(at, ivec2(0)))) * vec2(lessThan(at, last));\n"      /* outside the picture is nothing */
    "    vec2 slope = mix(other, one, pick) / view.xy;\n"
    "    vec3 centre = place_at(at, n);\n"
    "    vec3 normal = -normalize(vec3(slope, n - dot(slope, centre.xy * n)));\n"
    "    vec3 eye = -normalize(centre);\n"
    "    centre *= 0.99999;\n"
    "    float most = radius * view.x * away;\n"        /* the same in the world */
    /* Four by four pixels have all of sixteen directions and four distances. */
    "    float turn = float((((at.x + at.y) & 3) << 2) + (at.x & 3)) / 16.0, ahead = float((at.y - at.x) & 3) / 4.0;\n"
    "    float open = 0.0, whole = 0.0;\n"
    "    for (int l = 0; l < LINES; l++)\n"
    "    {\n"
    "        float phi = (float(l) + turn) * PI / float(LINES);\n"
    "        vec3 along = vec3(cos(phi), sin(phi), 0.0);\n"
    "        vec3 across = along - dot(along, eye) * eye, axis = normalize(cross(across, eye));\n"
    /* The part of the normal in the plane of the line and the eye. */
    "        vec3 lies = normal - axis * dot(normal, axis);\n"
    "        float weight = max(length(lies), 1e-4), side = dot(across, lies) < 0.0 ? -1.0 : 1.0;\n"
    "        float c = clamp(dot(lies, eye) / weight, 0.0, 1.0), s = side * sqrt(1.0 - c * c);\n"
    "        vec2 lowest = vec2(-s, s), highest = lowest;\n"
    "        for (int i = 0; i < STEPS; i++)\n"
    "        {\n"
    "            float part = (float(i) + ahead) / float(STEPS);\n"
    "            vec2 off = along.xy * (part * part * radius + 1.3);\n"
    "            ivec2 p = clamp(ivec2(floor(gl_FragCoord.xy + off)), ivec2(0), last), q = clamp(ivec2(floor(gl_FragCoord.xy - off)), ivec2(0), last);\n"
    "            float np = texelFetch(near, p, 0).r, nq = texelFetch(near, q, 0).r;\n"
    "            vec3 to_p = place_at(p, np) - centre, to_q = place_at(q, nq) - centre;\n"
    "            vec2 far = max(vec2(length(to_p), length(to_q)), 1e-6);\n"
    "            vec2 found = vec2(dot(to_p, eye), dot(to_q, eye)) / far;\n"
    /* What is further off counts less from two fifths of the way on. And only
     * what rises above the surface itself does: a pixel of that is seldom right
     * on the line, and would seem to on a floor seen at a slant. */
    "            vec2 rises = vec2(dot(to_p, normal), dot(to_q, normal)) / far;\n"
    "            highest = max(highest, mix(lowest, found, clamp((most - far) / (0.6 * most), 0.0, 1.0) * clamp(rises * 16.0, 0.0, 1.0)));\n"
    "        }\n"
    /* The part of the arc between the two that is open, weighed with how the
     * surface is turned to it, out of what is with nothing in the way: a flat
     * surface keeps its light whatever its lines and wherever it is seen. */
    "        vec2 h = vec2(angle(highest.x), -angle(highest.y)), sines = vec2(1.0, -1.0) * sqrt(max(1.0 - highest * highest, 0.0));\n"
    "        vec2 twice = 2.0 * highest * highest - 1.0, twice_s = 2.0 * highest * sines;\n"
    "        vec2 arc = (vec2(c) + 2.0 * h * s - (twice * c + twice_s * s)) * 0.25;\n"
    "        weight /= dot(across, across);\n"      /* lines are not even round the eye beside the middle */
    "        whole += weight * (c + s * side * angle(c));\n"
    "        open += weight * (arc.x + arc.y);\n"
    "    }\n"
    "    result = vec4(mix(1.0, clamp(open / whole, 0.0, 1.0), worth));\n"
    "}\n";

static const char gl_ao_smooth[] =
    "#version 130\n"
    "#extension GL_ARB_texture_gather : require\n"
    "uniform sampler2D near;\n"
    "uniform sampler2D open;\n"
    "uniform sampler2D picture;\n"
    "uniform vec4 size;\n"
    "uniform vec4 how;\n"
    "out vec4 result;\n"
    "void main()\n"
    "{\n"
    "    vec2 one = 1.0 / size.xy, at = gl_FragCoord.xy * one;\n"
    /* From one before it to two after it each way, in four reads of four. */
    "    vec2 a = at + vec2(-0.5, -0.5) * one, b = at + vec2(1.5, -0.5) * one, c = at + vec2(-0.5, 1.5) * one, d = at + vec2(1.5, 1.5) * one;\n"
    "    vec4 na = textureGather(near, a), nb = textureGather(near, b), nc = textureGather(near, c), nd = textureGather(near, d);\n"
    "    vec4 oa = textureGather(open, a), ob = textureGather(open, b), oc = textureGather(open, c), od = textureGather(open, d);\n"
    "    float n = na.y;\n"
    "    if (n <= 0.0) { result = vec4(1.0); return; }\n"
    /* Where its surface would be at each of them. */
    "    vec2 up = vec2(nb.x - n, nc.z - n), down = vec2(n - na.x, n - na.z);\n"
    "    vec2 g = mix(down, up, vec2(lessThan(abs(up), abs(down))));\n"
    "    const vec4 x = vec4(-1.0, 0.0, 0.0, -1.0), y = vec4(0.0, 0.0, -1.0, -1.0);\n"
    "    float tight = 40.0 / n;\n"
    "    vec4 wa = max(1.0 - abs(na - n - g.x * x - g.y * y) * tight, 0.0);\n"
    "    vec4 wb = max(1.0 - abs(nb - n - g.x * (x + 2.0) - g.y * y) * tight, 0.0);\n"
    "    vec4 wc = max(1.0 - abs(nc - n - g.x * x - g.y * (y + 2.0)) * tight, 0.0);\n"
    "    vec4 wd = max(1.0 - abs(nd - n - g.x * (x + 2.0) - g.y * (y + 2.0)) * tight, 0.0);\n"
    "    float all = dot(wa + wb + wc + wd, vec4(1.0));\n"
    "    float shade = (dot(wa, oa) + dot(wb, ob) + dot(wc, oc) + dot(wd, od)) / max(all, 1e-3);\n"
    /* The picture has its light already. What shines, a lamp, a text or a fog,
     * is not lit from around. */
    "    float light = dot(texture(picture, at).rgb, vec3(0.299, 0.587, 0.114));\n"
    "    if (how.z > 1.0) light = pow(light, 1.0 / how.z);\n"
    "    shade = max(shade, 0.05); shade = shade * sqrt(shade);\n"
    "    result = vec4(mix(shade, 1.0, 0.85 * smoothstep(0.45, 0.95, light)));\n"
    "}\n";

static const char gl_ao_apply[] =
    "#version 130\n"
    "#extension GL_ARB_texture_gather : require\n"
    "uniform sampler2D near;\n"
    "uniform sampler2D open;\n"
    "uniform sampler2D depth;\n"
    "uniform vec4 place;\n"
    "uniform vec4 depths;\n"
    "uniform vec4 size;\n"
    "uniform vec4 how;\n"
    "uniform vec4 grid;\n"
    "out vec4 result;\n"
    GL_AO_NEARNESS
    "void main()\n"
    "{\n"
    "    vec2 pixel = floor(gl_FragCoord.xy - how.xy);\n"
    "    ivec2 at = ivec2(floor(place.xy + (pixel + 0.5) * place.zw));\n"
    "    float n = nearness(texelFetch(depth, clamp(at, ivec2(0), textureSize(depth, 0) - 1), 0).r);\n"
    "    if (how.w > 1.5) { result = vec4(vec3(clamp(-log2(max(n, 1e-6)) / 10.0, 0.0, 1.0)), 1.0); return; }\n"
    "    if (n <= 0.0) { result = vec4(1.0); return; }\n"
    "    vec2 small_at = (pixel - grid.y) / grid.x, base = floor(small_at), part = small_at - base;\n"
    "    vec4 ns = textureGather(near, (base + 1.0) / size.xy), os = textureGather(open, (base + 1.0) / size.xy);\n"
    "    vec4 w = vec4((1.0 - part.x) * part.y, part.x * part.y, part.x * (1.0 - part.y), (1.0 - part.x) * (1.0 - part.y)) + 0.05;\n"
    "    w *= max(1.0 - abs(ns - n) * (25.0 / n), 0.001);\n"
    "    float shade = dot(w, os) / dot(w, vec4(1.0));\n"
    "    result = vec4(vec3(pow(shade, how.z)), 1.0);\n"
    "}\n";

/* ------------------------------------------------------------------------- */
/* OpenGL's */

#define GLAO_CLIP_PLANE0                0x3000
#define GLAO_POLYGON_OFFSET_FILL        0x8037
#define GLAO_POLYGON_STIPPLE            0x0B42
#define GLAO_SAMPLE_ALPHA_TO_COVERAGE   0x809E
#define GLAO_FRONT_AND_BACK             0x0408
#define GLAO_FILL                       0x1B02
#define GLAO_POLYGON_MODE               0x0B40
#define GLAO_BLEND_SRC_RGB              0x80C9
#define GLAO_BLEND_DST_RGB              0x80C8
#define GLAO_BLEND_SRC_ALPHA            0x80CB
#define GLAO_BLEND_DST_ALPHA            0x80CA
#define GLAO_BLEND_EQUATION_RGB         0x8009
#define GLAO_BLEND_EQUATION_ALPHA       0x883D
#define GLAO_FUNC_ADD                   0x8006
#define GLAO_ZERO                       0
#define GLAO_ONE                        1
#define GLAO_SRC_COLOR                  0x0300
#define GLAO_R8                         0x8229
#define GLAO_R32F                       0x822E
#define GLAO_RED                        0x1903
#define GLAO_SAMPLES                    0x80A9
#define GLAO_TIMESTAMP                  0x8E28
#define GLAO_QUERY_RESULT               0x8866
#define GLAO_QUERY_RESULT_AVAILABLE     0x8867
/* GL_POLYGON_BIT, GL_DEPTH_BUFFER_BIT, GL_STENCIL_BUFFER_BIT, GL_VIEWPORT_BIT,
 * GL_TRANSFORM_BIT, GL_ENABLE_BIT, GL_COLOR_BUFFER_BIT, GL_SCISSOR_BIT, GL_MULTISAMPLE_BIT */
#define GLAO_SAVED_BITS (0x8 | 0x100 | 0x400 | 0x800 | 0x1000 | 0x2000 | 0x4000 | 0x80000 | 0x20000000)
#define GLAO_UNIT                       24  /* of texture, and the two after it: old programs have none so high */

struct gl_ao_funcs
{
    void (*Uniform4f)( int location, float x, float y, float z, float w );
    void (*BlendFuncSeparate)( unsigned int src, unsigned int dst, unsigned int src_alpha, unsigned int dst_alpha );
    void (*BlendEquationSeparate)( unsigned int rgb, unsigned int alpha );
    void (*PolygonMode)( unsigned int face, unsigned int mode );
    /* A compatibility context's alone. */
    void (*PushAttrib)( unsigned int bits );
    void (*PopAttrib)( void );
    void (*Begin)( unsigned int mode );
    void (*End)( void );
    void (*Vertex2f)( float x, float y );
    /* May be missing: what it costs is not told then. */
    void (*GenQueries)( int n, unsigned int *queries );
    void (*QueryCounter)( unsigned int query, unsigned int target );
    void (*GetQueryObjectui64v)( unsigned int query, unsigned int name, uint64_t *value );
};

static int gl_ao_load( struct gl_ao_funcs *f, void *(*get)( const char *name ) )
{
#define GLAO_GET(name) (*(void **)&f->name = get( "gl" #name ))
    memset( f, 0, sizeof(*f) );
    GLAO_GET(Uniform4f); GLAO_GET(BlendFuncSeparate); GLAO_GET(BlendEquationSeparate); GLAO_GET(PolygonMode);
    GLAO_GET(PushAttrib); GLAO_GET(PopAttrib); GLAO_GET(Begin); GLAO_GET(End); GLAO_GET(Vertex2f);
    GLAO_GET(GenQueries); GLAO_GET(QueryCounter); GLAO_GET(GetQueryObjectui64v);
#undef GLAO_GET
    return f->Uniform4f && f->BlendFuncSeparate && f->BlendEquationSeparate && f->PolygonMode;
}

enum { GLAO_NEAR, GLAO_OCCLUSION, GLAO_SMOOTH, GLAO_APPLY, GLAO_PASSES };
enum { GLAO_PLACE, GLAO_DEPTHS, GLAO_VIEW, GLAO_SIZE, GLAO_HOW, GLAO_GRID, GLAO_UNIFORMS };

/* The program's own names for it, in one context. */
#define GL_AO_TOLD 8    /* frames whose cost is asked for */

/* What it costs the GPU, a frame in a hundred or so for some seconds. */
struct gl_ao_cost
{
    unsigned int queries[2];
    unsigned int frames, asked, told;
    int timed;                  /* this frame's is asked for */
    double cost;
};

struct gl_ao
{
    unsigned int programs[GLAO_PASSES];
    int uniforms[GLAO_PASSES][GLAO_UNIFORMS];
    int made;                   /* the mode the programs are for */
    int quick;                  /* and whether for a compatibility context */
    int width, height;          /* of the picture they are for, */
    unsigned int from;          /* and the framebuffer it is in */
    int quarters, sized;        /* of its size that it is worked out in (0 for half), and that the textures have */
    unsigned int depth, near, open, smooth, picture, whole;     /* textures, */
    unsigned int depth_fb, near_fb, open_fb, smooth_fb, picture_fb, whole_fb;
    int samples;                /* of the framebuffer's: only at its own size can it be copied then */
    int format, found;          /* the depth's: gl_depth_formats */
    unsigned int array;
    int failed;                 /* for good, in this context */
    struct gl_ao_cost cost;
};

static const char gl_ao_quick_vertex[] = "#version 130\nvoid main() { gl_Position = vec4(gl_Vertex.xy, 0.0, 1.0); }\n";

static unsigned int gl_ao_link( const struct gl_postfx_funcs *f, const char *vertex, int count, const char *const *fragment,
                                char *error, size_t size )
{
    unsigned int vs, fs, program = 0;
    int linked = 0;

    if (!(vs = gl_postfx_shader( f, GLPFX_VERTEX_SHADER, 1, &vertex, error, size ))) return 0;
    if ((fs = gl_postfx_shader( f, GLPFX_FRAGMENT_SHADER, count, fragment, error, size )) && (program = f->CreateProgram()))
    {
        f->AttachShader( program, vs );
        f->AttachShader( program, fs );
        f->LinkProgram( program );
        f->GetProgramiv( program, GLPFX_LINK_STATUS, &linked );
        if (!linked)
        {
            snprintf( error, size, "a program did not link" );
            f->DeleteProgram( program );
            program = 0;
        }
    }
    f->DeleteShader( vs );
    if (fs) f->DeleteShader( fs );
    return program;
}

static unsigned int gl_ao_program( const struct gl_postfx_funcs *f, int which, int mode, int quick, char *error, size_t size )
{
    const char *fragment[2] = { which == GLAO_NEAR ? gl_ao_near : which == GLAO_SMOOTH ? gl_ao_smooth : gl_ao_apply, NULL };

    if (which == GLAO_OCCLUSION)
    {
        fragment[0] = mode == GL_AO_LOW ? gl_ao_low : gl_ao_medium;
        fragment[1] = gl_ao_occlusion;
    }
    return gl_ao_link( f, quick ? gl_ao_quick_vertex : gl_postfx_vertex, fragment[1] ? 2 : 1, fragment, error, size );
}

static int gl_ao_programs( const struct gl_postfx_funcs *f, struct gl_ao *ao, int mode, int quick, char *error, size_t size )
{
    static const char *const uniforms[GLAO_UNIFORMS] = { "place", "depths", "view", "size", "how", "grid" };
    static const char *const textures[4] = { "near", "open", "picture", "depth" };
    int i, k;

    for (i = 0; i < GLAO_PASSES; i++)
    {
        const int kept = ao->programs[i] && ao->quick == quick && (i != GLAO_OCCLUSION || ao->made == mode);

        if (kept) continue;
        if (ao->programs[i]) f->DeleteProgram( ao->programs[i] );
        if (!(ao->programs[i] = gl_ao_program( f, i, mode, quick, error, size ))) return 0;
        f->UseProgram( ao->programs[i] );
        for (k = 0; k < GLAO_UNIFORMS; k++) ao->uniforms[i][k] = f->GetUniformLocation( ao->programs[i], uniforms[k] );
        for (k = 0; k < 4; k++)
        {
            const int location = f->GetUniformLocation( ao->programs[i], textures[k] );

            if (location >= 0) f->Uniform1i( location, GLAO_UNIT + (k == 3 && i == GLAO_NEAR ? 0 : k > 2 ? 2 : k) );
        }
    }
    if (ao->made != mode)       /* whose cost is another */
    {
        ao->cost.frames = ao->cost.asked = ao->cost.told = 0;
        ao->cost.cost = 0.0;
    }
    ao->made = mode;
    ao->quick = quick;
    return 1;
}

static void gl_ao_bind( const struct gl_postfx_funcs *f, int unit, unsigned int texture )
{
    f->ActiveTexture( GLPFX_TEXTURE0 + GLAO_UNIT + unit );
    f->BindTexture( GLPFX_TEXTURE_2D, texture );
}

/* Old programs number their textures themselves and never ask for free names:
 * where a name needs no asking for (named), ours are far from theirs. A
 * multiple of 2^22 is cheap for Mesa's table of names. */
#define GLAO_NAMES 0x6E400000u

static void gl_ao_target( const struct gl_postfx_funcs *f, unsigned int *texture, unsigned int *framebuffer, int named, int internal,
                          unsigned int format, unsigned int type, unsigned int attachment, int filter, int width, int height )
{
    if (!*texture && named) *texture = GLAO_NAMES + named;
    else if (!*texture) f->GenTextures( 1, texture );
    if (!*framebuffer) f->GenFramebuffers( 1, framebuffer );
    gl_ao_bind( f, 0, *texture );
    f->TexImage2D( GLPFX_TEXTURE_2D, 0, internal, width, height, 0, format, type, NULL );
    gl_postfx_filter( f, filter );
    f->BindFramebuffer( GLPFX_DRAW_FRAMEBUFFER, *framebuffer );
    f->FramebufferTexture2D( GLPFX_DRAW_FRAMEBUFFER, attachment, GLPFX_TEXTURE_2D, *texture, 0 );
}

/* The picture at x, y in a framebuffer in so many quarters of its size. One of several samples
 * a pixel can only be copied at its own size: into whole first. */
static void gl_ao_smaller( const struct gl_postfx_funcs *f, unsigned int framebuffer, unsigned int whole, unsigned int smaller,
                           int quarters, int x, int y, int width, int height )
{
    const int across = width * quarters / 4, down = height * quarters / 4;

    f->BindFramebuffer( GLPFX_READ_FRAMEBUFFER, framebuffer );
    if (whole)
    {
        f->BindFramebuffer( GLPFX_DRAW_FRAMEBUFFER, whole );
        f->BlitFramebuffer( x, y, x + width, y + height, 0, 0, width, height, GLPFX_COLOR_BUFFER_BIT, GLPFX_NEAREST );
        f->BindFramebuffer( GLPFX_READ_FRAMEBUFFER, whole );
        x = y = 0;
    }
    f->BindFramebuffer( GLPFX_DRAW_FRAMEBUFFER, smaller );
    f->BlitFramebuffer( x, y, x + across * 4 / quarters, y + down * 4 / quarters, 0, 0, across, down, GLPFX_COLOR_BUFFER_BIT,
                        quarters == 4 ? GLPFX_NEAREST : GLPFX_LINEAR );
}

/* The textures for a picture of width x height, and its depth in the first of
 * them, for distance fog too (gl_fog.h): a blit takes depth to the same format alone, tried until one is taken. */
static int gl_ao_take( const struct gl_postfx_funcs *f, struct gl_ao *ao, int named, unsigned int framebuffer, int x, int y,
                       int width, int height, char *error, size_t size )
{
    const int quarters = ao->quarters ? ao->quarters : 2, other = ao->from != framebuffer;
    const int across = width * quarters / 4, down = height * quarters / 4;
    const int fresh = other || ao->width != width || ao->height != height || ao->sized != quarters;

    if (other)
    {
        /* Its depth may be of another format, which is looked for again. */
        if (ao->depth_fb)
        {
            f->BindFramebuffer( GLPFX_DRAW_FRAMEBUFFER, ao->depth_fb );
            f->FramebufferTexture2D( GLPFX_DRAW_FRAMEBUFFER, gl_depth_formats[ao->format].attachment, GLPFX_TEXTURE_2D, 0, 0 );
        }
        ao->format = ao->found = 0;
        ao->from = framebuffer;
    }
    if (fresh)
    {
        gl_ao_target( f, &ao->near, &ao->near_fb, named ? 1 : 0, GLAO_R32F, GLAO_RED, GLDEPTH_FLOAT, GLPFX_COLOR_ATTACHMENT0,
                      GLPFX_NEAREST, across, down );
        gl_ao_target( f, &ao->open, &ao->open_fb, named ? 2 : 0, GLAO_R8, GLAO_RED, GLPFX_UNSIGNED_BYTE, GLPFX_COLOR_ATTACHMENT0,
                      GLPFX_NEAREST, across, down );
        gl_ao_target( f, &ao->smooth, &ao->smooth_fb, named ? 3 : 0, GLAO_R8, GLAO_RED, GLPFX_UNSIGNED_BYTE, GLPFX_COLOR_ATTACHMENT0,
                      GLPFX_NEAREST, across, down );
        gl_ao_target( f, &ao->picture, &ao->picture_fb, named ? 4 : 0, GLPFX_RGBA8, GLPFX_RGBA, GLPFX_UNSIGNED_BYTE,
                      GLPFX_COLOR_ATTACHMENT0, GLPFX_LINEAR, across, down );
        f->BindFramebuffer( GLPFX_DRAW_FRAMEBUFFER, framebuffer );
        ao->samples = 0;
        f->GetIntegerv( GLAO_SAMPLES, &ao->samples );
        if (ao->samples > 0)
            gl_ao_target( f, &ao->whole, &ao->whole_fb, named ? 5 : 0, GLPFX_RGBA8, GLPFX_RGBA, GLPFX_UNSIGNED_BYTE,
                          GLPFX_COLOR_ATTACHMENT0, GLPFX_NEAREST, width, height );
        ao->width = width;
        ao->height = height;
        ao->sized = quarters;
    }
    gl_ao_smaller( f, framebuffer, ao->samples > 0 ? ao->whole_fb : 0, ao->picture_fb, quarters, x, y, width, height );
    f->BindFramebuffer( GLPFX_READ_FRAMEBUFFER, framebuffer );
    if (ao->found && !fresh) f->BindFramebuffer( GLPFX_DRAW_FRAMEBUFFER, ao->depth_fb );
    for (;;)
    {
        if (!ao->found || fresh)
        {
            const unsigned int attachment = gl_depth_formats[ao->format].attachment;

            gl_ao_target( f, &ao->depth, &ao->depth_fb, named ? 6 : 0, gl_depth_formats[ao->format].internal, gl_depth_formats[ao->format].format,
                          gl_depth_formats[ao->format].type, attachment, GLPFX_NEAREST, width, height );
            f->TexParameteri( GLPFX_TEXTURE_2D, GLDEPTH_TEXTURE_COMPARE_MODE, 0 );
            f->DrawBuffer( 0 );     /* it has no colour to draw */
        }
        if (!ao->found) for (int i = 0; i < 8 && f->GetError(); i++) {}
        f->BlitFramebuffer( x, y, x + width, y + height, 0, 0, width, height, GLDEPTH_DEPTH_BUFFER_BIT, GLPFX_NEAREST );
        if (ao->found || !f->GetError()) return ao->found = 1;
        /* The last one's attachment may be another. */
        f->FramebufferTexture2D( GLPFX_DRAW_FRAMEBUFFER, gl_depth_formats[ao->format].attachment, GLPFX_TEXTURE_2D, 0, 0 );
        if (++ao->format < GLDEPTH_FORMATS) continue;
        snprintf( error, size, "the depth the game draws with cannot be copied" );
        return 0;
    }
}

/* What a compatibility context's PushAttrib does not save, and all of it for
 * another. */
struct gl_ao_saved
{
    int read_fb, draw_fb, program, active, unpack;
    /* These alone where there is no PushAttrib: */
    struct gl_postfx_saved all;
    int texture[3], sampler[3], polygon[2], blend[6];
    unsigned char offset;
};

static void gl_ao_save( const struct gl_postfx_funcs *f, const struct gl_ao_funcs *g, int quick, struct gl_ao_saved *s )
{
    static const unsigned int blend[6] = { GLAO_BLEND_SRC_RGB, GLAO_BLEND_DST_RGB, GLAO_BLEND_SRC_ALPHA, GLAO_BLEND_DST_ALPHA,
                                           GLAO_BLEND_EQUATION_RGB, GLAO_BLEND_EQUATION_ALPHA };
    int i;

    if (quick)
    {
        /* Those Mesa's GL thread knows: asking for another would wait for it. */
        f->GetIntegerv( GLPFX_READ_FRAMEBUFFER_BINDING, &s->read_fb );
        f->GetIntegerv( GLPFX_DRAW_FRAMEBUFFER_BINDING, &s->draw_fb );
        f->GetIntegerv( GLPFX_CURRENT_PROGRAM, &s->program );
        f->GetIntegerv( GLPFX_ACTIVE_TEXTURE, &s->active );
        f->GetIntegerv( GLPFX_PIXEL_UNPACK_BUFFER_BINDING, &s->unpack );
        g->PushAttrib( GLAO_SAVED_BITS );
        for (i = 0; i < 6; i++) f->Disable( GLAO_CLIP_PLANE0 + i );
        f->Disable( GLAO_POLYGON_STIPPLE );
        f->Disable( GLAO_SAMPLE_ALPHA_TO_COVERAGE );
    }
    else
    {
        gl_postfx_save( f, &s->all );
        s->draw_fb = s->all.draw_fb;
        for (i = 0; i < 6; i++) f->GetIntegerv( blend[i], &s->blend[i] );
        f->GetIntegerv( GLAO_POLYGON_MODE, s->polygon );
        s->offset = f->IsEnabled( GLAO_POLYGON_OFFSET_FILL );
        for (i = 0; i < 3; i++)
        {
            f->ActiveTexture( GLPFX_TEXTURE0 + GLAO_UNIT + i );
            f->GetIntegerv( GLPFX_TEXTURE_BINDING_2D, &s->texture[i] );
            s->sampler[i] = 0;
            if (!f->BindSampler) continue;
            f->GetIntegerv( GLPFX_SAMPLER_BINDING, &s->sampler[i] );
            f->BindSampler( GLAO_UNIT + i, 0 );
        }
        if (s->all.clip_origin == GLPFX_UPPER_LEFT) f->ClipControl( GLPFX_LOWER_LEFT, s->all.clip_depth );
    }
}

static void gl_ao_restore( const struct gl_postfx_funcs *f, const struct gl_ao_funcs *g, int quick, const struct gl_ao_saved *s )
{
    int i;

    if (quick)
    {
        for (i = 0; i < 3; i++) gl_ao_bind( f, i, 0 );
        f->ActiveTexture( s->active );
        f->BindFramebuffer( GLPFX_READ_FRAMEBUFFER, s->read_fb );
        f->BindFramebuffer( GLPFX_DRAW_FRAMEBUFFER, s->draw_fb );
        f->BindBuffer( GLPFX_PIXEL_UNPACK_BUFFER, s->unpack );
        f->UseProgram( s->program );
        g->PopAttrib();
        return;
    }
    for (i = 0; i < 3; i++)
    {
        gl_ao_bind( f, i, s->texture[i] );
        if (f->BindSampler) f->BindSampler( GLAO_UNIT + i, s->sampler[i] );
    }
    g->BlendFuncSeparate( s->blend[0], s->blend[1], s->blend[2], s->blend[3] );
    g->BlendEquationSeparate( s->blend[4], s->blend[5] );
    g->PolygonMode( GLAO_FRONT_AND_BACK, s->polygon[0] );
    gl_postfx_set( f, GLAO_POLYGON_OFFSET_FILL, s->offset );
    f->ActiveTexture( GLPFX_TEXTURE0 );
    gl_postfx_restore( f, &s->all );
}

static void gl_ao_triangle( const struct gl_postfx_funcs *f, const struct gl_ao_funcs *g, int quick )
{
    if (!quick)
    {
        f->DrawArrays( GLPFX_TRIANGLES, 0, 3 );
        return;
    }
    /* Arrays of the program's may be enabled, whose memory is gone by now. */
    g->Begin( GLPFX_TRIANGLES );
    g->Vertex2f( -1.0f, -1.0f );
    g->Vertex2f( 3.0f, -1.0f );
    g->Vertex2f( -1.0f, 3.0f );
    g->End();
}

static void gl_ao_pass( const struct gl_postfx_funcs *f, const struct gl_ao_funcs *g, const struct gl_ao *ao, int which )
{
    f->UseProgram( ao->programs[which] );
    gl_ao_triangle( f, g, ao->quick );
}

/* What the program has is put aside, and nothing of it is in the way. */
static void gl_ao_begin( const struct gl_postfx_funcs *f, const struct gl_ao_funcs *g, int quick, unsigned int *array,
                         struct gl_ao_saved *saved )
{
    gl_ao_save( f, g, quick, saved );
    f->BindBuffer( GLPFX_PIXEL_UNPACK_BUFFER, 0 );
    f->Disable( GLPFX_SCISSOR_TEST );
    f->Disable( GLPFX_BLEND );
    f->Disable( GLPFX_DEPTH_TEST );
    f->Disable( GLPFX_STENCIL_TEST );
    f->Disable( GLPFX_CULL_FACE );
    f->Disable( GLPFX_FRAMEBUFFER_SRGB );
    f->Disable( GLPFX_COLOR_LOGIC_OP );
    f->Disable( GLAO_POLYGON_OFFSET_FILL );
    if (quick || saved->all.alpha) f->Disable( GLPFX_ALPHA_TEST );
    if (!quick && saved->all.discard) f->Disable( GLPFX_RASTERIZER_DISCARD );
    g->PolygonMode( GLAO_FRONT_AND_BACK, GLAO_FILL );
    f->ColorMask( 1, 1, 1, 1 );
    if (!quick)
    {
        if (!*array || !f->IsVertexArray( *array )) f->GenVertexArrays( 1, array );
        f->BindVertexArray( *array );
    }
}

static void gl_ao_cost_begin( const struct gl_ao_funcs *g, struct gl_ao_cost *cost )
{
    cost->timed = g->QueryCounter && g->GenQueries && g->GetQueryObjectui64v && cost->told < GL_AO_TOLD && !(cost->frames++ % 128);
    if (!cost->timed) return;
    if (!cost->queries[0]) g->GenQueries( 2, cost->queries );
    if (cost->asked)
    {
        uint64_t from = 0, to = 0;

        g->GetQueryObjectui64v( cost->queries[0], GLAO_QUERY_RESULT, &from );
        g->GetQueryObjectui64v( cost->queries[1], GLAO_QUERY_RESULT, &to );
        cost->cost += to > from ? (to - from) / 1e6 : 0.0;
        cost->told++;
    }
    cost->asked = 1;
    g->QueryCounter( cost->queries[0], GLAO_TIMESTAMP );
}

static void gl_ao_cost_end( const struct gl_ao_funcs *g, struct gl_ao_cost *cost )
{
    if (cost->timed) g->QueryCounter( cost->queries[1], GLAO_TIMESTAMP );
}

/* Over the picture at x, y of width x height in the framebuffer the program
 * draws in, its context current. quick for a compatibility context: nothing is
 * asked of the driver then that it had to finish other work for, but as things
 * are made. 1 when it is there; 0 when it cannot be had, which error says. */
static int gl_ao_draw( const struct gl_postfx_funcs *f, const struct gl_ao_funcs *g, struct gl_ao *ao, int mode, int show,
                       int quick, int x, int y, int width, int height, const struct gl_ao_lens *given, char *error,
                       size_t error_size )
{
    const int quarters = gl_ao_quarters( mode ), across = width * quarters / 4, down = height * quarters / 4;
    const struct gl_ao_lens lens = *given;
    struct gl_ao_saved saved;
    float at[2], grid[4];
    int i, done = 0;

    if (error_size) error[0] = 0;
    if (ao->failed || mode <= GL_AO_OFF || mode >= GL_AO_COUNT || width < 128 || height < 128) return 0;
    gl_ao_begin( f, g, quick, &ao->array, &saved );
    gl_ao_cost_begin( g, &ao->cost );
    ao->quarters = quarters;
    gl_ao_grid( quarters, grid );
    if (gl_ao_programs( f, ao, mode, quick, error, error_size ) &&
        gl_ao_take( f, ao, quick, saved.draw_fb, x, y, width, height, error, error_size ))
    {
        const float reach = lens.range * gl_ao_steps( gl_depth_formats[ao->format].internal == 0x81A5 /* DEPTH_COMPONENT16 */ ? 16 : 24, quarters );

        /* Where what the first texel of the smaller picture is of is seen. */
        at[0] = (lens.middle[0] - 1.0f + (2.0f * grid[1] + 1.0f) / width) * lens.slope[0];
        at[1] = (lens.middle[1] - 1.0f + (2.0f * grid[1] + 1.0f) / height) * lens.slope[1];
        for (i = 0; i < GLAO_PASSES; i++)
        {
            const int *uniform = ao->uniforms[i];

            f->UseProgram( ao->programs[i] );
            if (uniform[GLAO_PLACE] >= 0) g->Uniform4f( uniform[GLAO_PLACE], 0.0f, 0.0f, 1.0f, 1.0f );
            if (uniform[GLAO_DEPTHS] >= 0) g->Uniform4f( uniform[GLAO_DEPTHS], lens.scale, lens.base, lens.values, lens.far_plane );
            if (uniform[GLAO_VIEW] >= 0)
                g->Uniform4f( uniform[GLAO_VIEW], 2.0f * grid[0] * lens.slope[0] / width, 2.0f * grid[0] * lens.slope[1] / height,
                              at[0], at[1] );
            if (uniform[GLAO_SIZE] >= 0) g->Uniform4f( uniform[GLAO_SIZE], across, down, 0.18f * down, reach );
            if (uniform[GLAO_HOW] >= 0) g->Uniform4f( uniform[GLAO_HOW], x, y, 1.0f, show );
            if (uniform[GLAO_GRID] >= 0) g->Uniform4f( uniform[GLAO_GRID], grid[0], grid[1], grid[2], grid[3] );
        }
        f->Viewport( 0, 0, across, down );
        gl_ao_bind( f, 0, ao->depth );
        f->BindFramebuffer( GLPFX_DRAW_FRAMEBUFFER, ao->near_fb );
        gl_ao_pass( f, g, ao, GLAO_NEAR );
        gl_ao_bind( f, 0, ao->near );
        f->BindFramebuffer( GLPFX_DRAW_FRAMEBUFFER, ao->open_fb );
        gl_ao_pass( f, g, ao, GLAO_OCCLUSION );
        gl_ao_bind( f, 1, ao->open );
        gl_ao_bind( f, 2, ao->picture );
        f->BindFramebuffer( GLPFX_DRAW_FRAMEBUFFER, ao->smooth_fb );
        gl_ao_pass( f, g, ao, GLAO_SMOOTH );
        gl_ao_bind( f, 1, ao->smooth );
        gl_ao_bind( f, 2, ao->depth );
        f->BindFramebuffer( GLPFX_DRAW_FRAMEBUFFER, saved.draw_fb );
        f->Viewport( x, y, width, height );
        f->ColorMask( 1, 1, 1, 0 );
        if (show == GL_AO_PICTURE)
        {
            f->Enable( GLPFX_BLEND );
            g->BlendEquationSeparate( GLAO_FUNC_ADD, GLAO_FUNC_ADD );
            g->BlendFuncSeparate( GLAO_ZERO, GLAO_SRC_COLOR, GLAO_ZERO, GLAO_ONE );
        }
        gl_ao_pass( f, g, ao, GLAO_APPLY );
        done = 1;
    }
    else ao->failed = 1;
    gl_ao_cost_end( g, &ao->cost );
    gl_ao_restore( f, g, quick, &saved );
    return done;
}

#endif
