/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later. */
/*
 * Post-processing of an OpenGL program's frame at its swap: anti-aliasing
 * (FXAA or CMAA2) and AMD FidelityFX FSR 1, its upscaling (EASU) and its
 * sharpening (RCAS), drawn over the back buffer before it is shown, with the
 * program's own context current. win32u calls it where it draws its overlays
 * (winnx_opengl.c, nx_osk_draw_gl): at the swap made on Mesa's GL
 * thread, after the frame's commands.
 *
 * The program's picture is the back buffer's bottom-left corner: all of it,
 * or for EASU one of another size: in the back buffer's corner, where a
 * program in a display mode below the screen's draws on a surface kept at the
 * screen's size, or in a framebuffer of its own. It is copied into a texture
 * of its size, and each pass draws a triangle over its target: FXAA at the
 * picture's size, EASU from it over its place on the surface (the whole of
 * it, or a part with black beside it), RCAS over that place, the last of them
 * into the back buffer and each before it into a texture. CMAA2 instead
 * changes the copy in place with compute shaders (OpenGL 4.3), which is then
 * copied back or read by EASU or RCAS; a context without them gets FXAA.
 * Everything the passes set is put back as the program left it: what is
 * bound, enabled and masked, the viewport and the clip origin, and for CMAA2
 * the storage buffers and image units it uses. No GL error is raised for the
 * program to find, and none of its errors is taken from it.
 *
 * Self-contained, without GL headers, so that tests/gl_postfx.c runs it over
 * Mesa on the host. FXAA follows Timothy Lottes' FXAA 3.11 quality algorithm
 * (preset 12); EASU and RCAS follow tools/fsr1/ffx_fsr1.h (FsrEasuF and
 * FsrRcasF, MIT), as the Vulkan presentation's tools/fshack_*.comp do. CMAA2
 * is a port of Intel's Conservative Morphological Anti-Aliasing 2.3
 * (CMAA2.hlsl, Filip Strugar, Copyright (c) 2018 Intel Corporation, Apache
 * License 2.0, https://github.com/GameTechDev/CMAA2) to GLSL: its high
 * preset, luma edges, without MSAA.
 */
#ifndef WINE_NX_GL_POSTFX_H
#define WINE_NX_GL_POSTFX_H

#include "fxaa_steps.h"
#include "ao_lens.h"
#include "look.h"
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

enum gl_postfx_aa { GL_POSTFX_AA_OFF, GL_POSTFX_AA_FXAA, GL_POSTFX_AA_CMAA2, GL_POSTFX_AA_COUNT };

static inline const char *gl_postfx_aa_name( int aa )
{
    return aa == GL_POSTFX_AA_FXAA ? "FXAA" : aa == GL_POSTFX_AA_CMAA2 ? "CMAA2" : "";
}

/* The GL entry points the passes use; BindSampler, ClipControl and the ones
 * after them, CMAA2's, may be NULL. */
struct gl_postfx_funcs
{
    void (*GetIntegerv)( unsigned int pname, int *data );
    void (*GetBooleanv)( unsigned int pname, unsigned char *data );
    unsigned int (*GetError)( void );
    unsigned char (*IsEnabled)( unsigned int cap );
    void (*Enable)( unsigned int cap );
    void (*Disable)( unsigned int cap );
    void (*Viewport)( int x, int y, int width, int height );
    void (*ColorMask)( unsigned char r, unsigned char g, unsigned char b, unsigned char a );
    void (*ReadBuffer)( unsigned int mode );
    void (*BindTexture)( unsigned int target, unsigned int texture );
    void (*GenTextures)( int n, unsigned int *textures );
    unsigned char (*IsTexture)( unsigned int texture );
    void (*TexImage2D)( unsigned int target, int level, int internalformat, int width, int height, int border,
                        unsigned int format, unsigned int type, const void *pixels );
    void (*TexParameteri)( unsigned int target, unsigned int pname, int param );
    void (*DrawArrays)( unsigned int mode, int first, int count );
    void (*BindBuffer)( unsigned int target, unsigned int buffer );
    void (*ActiveTexture)( unsigned int texture );
    void (*UseProgram)( unsigned int program );
    unsigned int (*CreateShader)( unsigned int type );
    void (*ShaderSource)( unsigned int shader, int count, const char *const *string, const int *length );
    void (*CompileShader)( unsigned int shader );
    void (*GetShaderiv)( unsigned int shader, unsigned int pname, int *params );
    void (*GetShaderInfoLog)( unsigned int shader, int size, int *length, char *log );
    void (*DeleteShader)( unsigned int shader );
    unsigned int (*CreateProgram)( void );
    void (*AttachShader)( unsigned int program, unsigned int shader );
    void (*LinkProgram)( unsigned int program );
    void (*GetProgramiv)( unsigned int program, unsigned int pname, int *params );
    void (*DeleteProgram)( unsigned int program );
    unsigned char (*IsProgram)( unsigned int program );
    int (*GetUniformLocation)( unsigned int program, const char *name );
    void (*Uniform1i)( int location, int value );
    void (*Uniform1f)( int location, float value );
    void (*Uniform1fv)( int location, int count, const float *value );
    void (*Uniform2f)( int location, float x, float y );
    void (*GenVertexArrays)( int n, unsigned int *arrays );
    void (*BindVertexArray)( unsigned int array );
    unsigned char (*IsVertexArray)( unsigned int array );
    void (*GenFramebuffers)( int n, unsigned int *framebuffers );
    void (*BindFramebuffer)( unsigned int target, unsigned int framebuffer );
    void (*FramebufferTexture2D)( unsigned int target, unsigned int attachment, unsigned int textarget,
                                  unsigned int texture, int level );
    unsigned char (*IsFramebuffer)( unsigned int framebuffer );
    void (*BlitFramebuffer)( int sx0, int sy0, int sx1, int sy1, int dx0, int dy0, int dx1, int dy1,
                             unsigned int mask, unsigned int filter );
    void (*BindSampler)( unsigned int unit, unsigned int sampler );
    void (*ClipControl)( unsigned int origin, unsigned int depth );
    void (*LogicOp)( unsigned int op );     /* these three for gl_depth.h */
    void (*DrawBuffer)( unsigned int buffer );
    void (*Uniform2fv)( int location, int count, const float *value );
    void (*Uniform4fv)( int location, int count, const float *value );  /* for sharpening by depth */
    const unsigned char *(*GetString)( unsigned int name );
    void (*DispatchCompute)( unsigned int x, unsigned int y, unsigned int z );
    void (*DispatchComputeIndirect)( intptr_t indirect );
    void (*MemoryBarrier)( unsigned int barriers );
    void (*BindImageTexture)( unsigned int unit, unsigned int texture, int level, unsigned char layered, int layer,
                              unsigned int access, unsigned int format );
    void (*BindBufferBase)( unsigned int target, unsigned int index, unsigned int buffer );
    void (*BindBufferRange)( unsigned int target, unsigned int index, unsigned int buffer, intptr_t offset,
                             intptr_t size );
    void (*GenBuffers)( int n, unsigned int *buffers );
    void (*BufferData)( unsigned int target, intptr_t size, const void *data, unsigned int usage );
    unsigned char (*IsBuffer)( unsigned int buffer );
    void (*DeleteTextures)( int n, const unsigned int *textures );
    void (*TexStorage2D)( unsigned int target, int levels, unsigned int internalformat, int width, int height );
    void (*TextureView)( unsigned int texture, unsigned int target, unsigned int origtexture,
                         unsigned int internalformat, unsigned int minlevel, unsigned int numlevels,
                         unsigned int minlayer, unsigned int numlayers );
    void (*GetIntegeri_v)( unsigned int target, unsigned int index, int *data );
    void (*GetInteger64i_v)( unsigned int target, unsigned int index, int64_t *data );
};

/* CMAA2's working set (gl_postfx_cmaa2_*): its four programs, and the
 * buffers they hand on. */
enum { GLPFX_CMAA2_EDGES, GLPFX_CMAA2_ARGS, GLPFX_CMAA2_CANDIDATES, GLPFX_CMAA2_APPLY, GLPFX_CMAA2_PROGRAMS };
enum { GLPFX_CMAA2_SHAPES, GLPFX_CMAA2_LOCATIONS, GLPFX_CMAA2_ITEMS, GLPFX_CMAA2_CONTROL, GLPFX_CMAA2_BUFFERS };

#include "scanlines.h"

/* What one context holds for the passes: its own names, made in it. */
struct gl_postfx
{
    int failed;                     /* the passes could not be built here */
    int aa;                         /* the anti-aliasing the last frame got: CMAA2 may have given way to FXAA */
    int width, height;              /* of the picture's copy */
    int mid_width, mid_height;      /* of FXAA's result */
    int up_width, up_height;        /* of EASU's, for RCAS */
    unsigned int scene, mid, up;    /* the picture, FXAA's result, and EASU's */
    unsigned int scene_fb, mid_fb, up_fb;
    unsigned int array;
    unsigned int fxaa, easu, rcas;  /* programs */
    int fxaa_rcp, easu_scale, easu_offset, easu_origin, easu_size;  /* their uniforms */
    int rcas_sharpness, rcas_origin, rcas_size;
    /* Sharpening by depth, for the next frame: a texture with its depth, 0
     * without one; what its values are and where in it the picture is. */
    unsigned int far_depth;
    float far_depths[4];
    unsigned int rcas_far;
    int far_failed, far_sharpness, far_origin, far_size, far_depths_loc, far_spot;
    int cmaa2_failed;               /* CMAA2 could not be built here: FXAA instead */
    int cmaa2_width, cmaa2_height;  /* of its picture */
    unsigned int cmaa2_color, cmaa2_srgb, cmaa2_fb;  /* the picture, a view of it read as sRGB, and its framebuffer */
    unsigned int cmaa2_edges, cmaa2_heads;           /* each pixel's edges, and each 2x2 quad's blends */
    unsigned int cmaa2_buffers[GLPFX_CMAA2_BUFFERS];
    unsigned int cmaa2[GLPFX_CMAA2_PROGRAMS];
    /* What was asked for: CMAA2's edge threshold, its colour path instead of
     * luma, Intel's extra sharpening; FXAA's quality preset. 0 is what there
     * was before. */
    float aa_edge_threshold;        /* 0.07 high, 0.05 ultra, 0.10 medium */
    int aa_color_edges, aa_sharpening;
    int fxaa_preset;                /* FXAA 3.11's quality preset, 12 unless asked */
    int cmaa2_threshold_loc, cmaa2_contrast_loc, cmaa2_color_loc;
    int cmaa2_blur_loc, cmaa2_dampen_base_loc, cmaa2_dampen_div_loc, cmaa2_blend_dampen_loc;
    int fxaa_steps_loc, fxaa_step_count_loc;
    /* Film grain (gl_postfx_grain). */
    int grain_failed, grain_numbers, grain_height, grain_scene_width, grain_scene_height;
    unsigned int grain, grain_scene, grain_fb, grain_array;
    /* The program's gamma ramp (gl_postfx_gamma). */
    int gamma_failed;
    int gamma_width, gamma_height;  /* of the picture's copy */
    unsigned int gamma, gamma_array, gamma_scene, gamma_fb;
    unsigned int gamma_ramp;        /* the ramp as a texture of 256x1 */
    unsigned char gamma_shown[256 * 4];  /* what it holds */
};

#define GLPFX_TEXTURE_2D                0x0DE1
#define GLPFX_TEXTURE0                  0x84C0
#define GLPFX_TEXTURE_BINDING_2D        0x8069
#define GLPFX_ACTIVE_TEXTURE            0x84E0
#define GLPFX_SAMPLER_BINDING           0x8919
#define GLPFX_CURRENT_PROGRAM           0x8B8D
#define GLPFX_VERTEX_ARRAY_BINDING      0x85B5
#define GLPFX_READ_FRAMEBUFFER          0x8CA8
#define GLPFX_DRAW_FRAMEBUFFER          0x8CA9
#define GLPFX_READ_FRAMEBUFFER_BINDING  0x8CAA
#define GLPFX_DRAW_FRAMEBUFFER_BINDING  0x8CA6
#define GLPFX_READ_BUFFER               0x0C02
#define GLPFX_BACK                      0x0405
#define GLPFX_COLOR_ATTACHMENT0         0x8CE0
#define GLPFX_PIXEL_UNPACK_BUFFER       0x88EC
#define GLPFX_PIXEL_UNPACK_BUFFER_BINDING 0x88EF
#define GLPFX_VIEWPORT                  0x0BA2
#define GLPFX_COLOR_WRITEMASK           0x0C23
#define GLPFX_BLEND                     0x0BE2
#define GLPFX_DEPTH_TEST                0x0B71
#define GLPFX_STENCIL_TEST              0x0B90
#define GLPFX_CULL_FACE                 0x0B44
#define GLPFX_SCISSOR_TEST              0x0C11
#define GLPFX_RASTERIZER_DISCARD        0x8C89
#define GLPFX_FRAMEBUFFER_SRGB          0x8DB9
#define GLPFX_COLOR_LOGIC_OP            0x0BF2
#define GLPFX_ALPHA_TEST                0x0BC0
#define GLPFX_CLIP_ORIGIN               0x935C
#define GLPFX_CLIP_DEPTH_MODE           0x935D
#define GLPFX_LOWER_LEFT                0x8CA1
#define GLPFX_UPPER_LEFT                0x8CA2
#define GLPFX_RGBA8                     0x8058
#define GLPFX_RGBA                      0x1908
#define GLPFX_UNSIGNED_BYTE             0x1401
#define GLPFX_TEXTURE_MIN_FILTER        0x2801
#define GLPFX_TEXTURE_MAG_FILTER        0x2800
#define GLPFX_TEXTURE_WRAP_S            0x2802
#define GLPFX_TEXTURE_WRAP_T            0x2803
#define GLPFX_LINEAR                    0x2601
#define GLPFX_NEAREST                   0x2600
#define GLPFX_CLAMP_TO_EDGE             0x812F
#define GLPFX_COLOR_BUFFER_BIT          0x00004000
#define GLPFX_TRIANGLES                 0x0004
#define GLPFX_VERTEX_SHADER             0x8B31
#define GLPFX_FRAGMENT_SHADER           0x8B30
#define GLPFX_COMPILE_STATUS            0x8B81
#define GLPFX_LINK_STATUS               0x8B82
#define GLPFX_PASS_UNITS                1
#define GLPFX_VERSION                   0x1F02
#define GLPFX_COMPUTE_SHADER            0x91B9
#define GLPFX_SHADER_STORAGE_BUFFER     0x90D2
#define GLPFX_SHADER_STORAGE_BUFFER_BINDING 0x90D3
#define GLPFX_SHADER_STORAGE_BUFFER_START 0x90D4
#define GLPFX_SHADER_STORAGE_BUFFER_SIZE 0x90D5
#define GLPFX_DISPATCH_INDIRECT_BUFFER  0x90EE
#define GLPFX_DISPATCH_INDIRECT_BUFFER_BINDING 0x90EF
#define GLPFX_IMAGE_BINDING_NAME        0x8F3A
#define GLPFX_IMAGE_BINDING_LEVEL       0x8F3B
#define GLPFX_IMAGE_BINDING_LAYERED     0x8F3C
#define GLPFX_IMAGE_BINDING_LAYER       0x8F3D
#define GLPFX_IMAGE_BINDING_ACCESS      0x8F3E
#define GLPFX_IMAGE_BINDING_FORMAT      0x906E
#define GLPFX_WRITE_ONLY                0x88B9
#define GLPFX_READ_WRITE                0x88BA
#define GLPFX_R8UI                      0x8232
#define GLPFX_R32UI                     0x8236
#define GLPFX_RED_INTEGER               0x8D94
#define GLPFX_UNSIGNED_INT              0x1405
#define GLPFX_SRGB8_ALPHA8              0x8C43
#define GLPFX_TEXTURE_MAX_LEVEL         0x813D
#define GLPFX_DYNAMIC_COPY              0x88EA
#define GLPFX_SHADER_IMAGE_ACCESS_BARRIER_BIT 0x00000020
#define GLPFX_COMMAND_BARRIER_BIT       0x00000040
#define GLPFX_SHADER_STORAGE_BARRIER_BIT 0x00002000
#define GLPFX_ALL_BARRIER_BITS          0xFFFFFFFFu
#define GLPFX_CMAA2_IMAGES              3  /* image units 0 to 2 */

/* A triangle over the whole viewport, and where in the frame each pixel is:
 * (0,0) its bottom left, as the copy of the back buffer has it. */
static const char gl_postfx_vertex[] =
    "#version 130\n"
    "out vec2 uv;\n"
    "void main()\n"
    "{\n"
    "    vec2 c = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);\n"
    "    uv = c;\n"
    "    gl_Position = vec4(c * 2.0 - 1.0, 0.0, 1.0);\n"
    "}\n";

/* FXAA 3.11, quality: its steps along an edge as a uniform (preset 12,
 * 1, 1.5, 2, 4, 12 pixels, unless set otherwise), luma from the colour, as
 * the back buffer's alpha holds none. */
static const char gl_postfx_fxaa[] =
    "#version 130\n"
    "uniform sampler2D frame;\n"
    "uniform vec2 rcp;\n"
    "uniform float steps[12];\n"
    "uniform int step_count;\n"
    "in vec2 uv;\n"
    "out vec4 color;\n"
    "float luma(vec2 p) { return dot(textureLod(frame, p, 0.0).rgb, vec3(0.299, 0.587, 0.114)); }\n"
    "#define LUMA_AT(x, y) dot(textureLodOffset(frame, uv, 0.0, ivec2(x, y)).rgb, vec3(0.299, 0.587, 0.114))\n"
    "void main()\n"
    "{\n"
    "    vec4 rgbM = textureLod(frame, uv, 0.0);\n"
    "    float lumaM = dot(rgbM.rgb, vec3(0.299, 0.587, 0.114));\n"
    "    float lumaS = LUMA_AT(0, 1), lumaE = LUMA_AT(1, 0);\n"
    "    float lumaN = LUMA_AT(0, -1), lumaW = LUMA_AT(-1, 0);\n"
    "    float rangeMax = max(max(lumaN, lumaW), max(lumaE, max(lumaS, lumaM)));\n"
    "    float rangeMin = min(min(lumaN, lumaW), min(lumaE, min(lumaS, lumaM)));\n"
    "    float range = rangeMax - rangeMin;\n"
    "    if (range < max(0.0833, rangeMax * 0.166)) { color = vec4(rgbM.rgb, 1.0); return; }\n"
    "    float lumaNW = LUMA_AT(-1, -1), lumaSE = LUMA_AT(1, 1);\n"
    "    float lumaNE = LUMA_AT(1, -1), lumaSW = LUMA_AT(-1, 1);\n"
    "    float lumaNS = lumaN + lumaS, lumaWE = lumaW + lumaE;\n"
    "    float subpixRcpRange = 1.0 / range;\n"
    "    float subpixNSWE = lumaNS + lumaWE;\n"
    "    float edgeHorz1 = -2.0 * lumaM + lumaNS, edgeVert1 = -2.0 * lumaM + lumaWE;\n"
    "    float lumaNESE = lumaNE + lumaSE, lumaNWNE = lumaNW + lumaNE;\n"
    "    float edgeHorz2 = -2.0 * lumaE + lumaNESE, edgeVert2 = -2.0 * lumaN + lumaNWNE;\n"
    "    float lumaNWSW = lumaNW + lumaSW, lumaSWSE = lumaSW + lumaSE;\n"
    "    float edgeHorz4 = abs(edgeHorz1) * 2.0 + abs(edgeHorz2);\n"
    "    float edgeVert4 = abs(edgeVert1) * 2.0 + abs(edgeVert2);\n"
    "    float edgeHorz3 = -2.0 * lumaW + lumaNWSW, edgeVert3 = -2.0 * lumaS + lumaSWSE;\n"
    "    float edgeHorz = abs(edgeHorz3) + edgeHorz4, edgeVert = abs(edgeVert3) + edgeVert4;\n"
    "    float subpixNWSWNESE = lumaNWSW + lumaNESE;\n"
    "    bool horzSpan = edgeHorz >= edgeVert;\n"
    "    float lengthSign = horzSpan ? rcp.y : rcp.x;\n"
    "    float subpixA = subpixNSWE * 2.0 + subpixNWSWNESE;\n"
    "    if (!horzSpan) { lumaN = lumaW; lumaS = lumaE; }\n"
    "    float subpixB = subpixA * (1.0 / 12.0) - lumaM;\n"
    "    float gradientN = lumaN - lumaM, gradientS = lumaS - lumaM;\n"
    "    float lumaNN = lumaN + lumaM, lumaSS = lumaS + lumaM;\n"
    "    bool pairN = abs(gradientN) >= abs(gradientS);\n"
    "    float gradient = max(abs(gradientN), abs(gradientS));\n"
    "    if (pairN) lengthSign = -lengthSign;\n"
    "    float subpixC = clamp(abs(subpixB) * subpixRcpRange, 0.0, 1.0);\n"
    "    vec2 posB = uv;\n"
    "    vec2 offNP = horzSpan ? vec2(rcp.x, 0.0) : vec2(0.0, rcp.y);\n"
    "    if (horzSpan) posB.y += lengthSign * 0.5; else posB.x += lengthSign * 0.5;\n"
    "    vec2 posN = posB - offNP * steps[0], posP = posB + offNP * steps[0];\n"
    "    float subpixD = -2.0 * subpixC + 3.0, subpixE = subpixC * subpixC;\n"
    "    if (!pairN) lumaNN = lumaSS;\n"
    "    float gradientScaled = gradient * 0.25;\n"
    "    float lumaMM = lumaM - lumaNN * 0.5;\n"
    "    float subpixF = subpixD * subpixE;\n"
    "    bool lumaMLTZero = lumaMM < 0.0;\n"
    "    float lumaEndN = luma(posN) - lumaNN * 0.5, lumaEndP = luma(posP) - lumaNN * 0.5;\n"
    "    bool doneN = abs(lumaEndN) >= gradientScaled, doneP = abs(lumaEndP) >= gradientScaled;\n"
    "    for (int i = 1; i < step_count && !(doneN && doneP); i++)\n"
    "    {\n"
    "        if (!doneN) posN -= offNP * steps[i];\n"
    "        if (!doneP) posP += offNP * steps[i];\n"
    "        if (!doneN) { lumaEndN = luma(posN) - lumaNN * 0.5; doneN = abs(lumaEndN) >= gradientScaled; }\n"
    "        if (!doneP) { lumaEndP = luma(posP) - lumaNN * 0.5; doneP = abs(lumaEndP) >= gradientScaled; }\n"
    "    }\n"
    "    float dstN = horzSpan ? uv.x - posN.x : uv.y - posN.y;\n"
    "    float dstP = horzSpan ? posP.x - uv.x : posP.y - uv.y;\n"
    "    bool goodSpanN = (lumaEndN < 0.0) != lumaMLTZero, goodSpanP = (lumaEndP < 0.0) != lumaMLTZero;\n"
    "    float spanLengthRcp = 1.0 / (dstP + dstN);\n"
    "    bool directionN = dstN < dstP;\n"
    "    float dst = min(dstN, dstP);\n"
    "    bool goodSpan = directionN ? goodSpanN : goodSpanP;\n"
    "    float subpixG = subpixF * subpixF;\n"
    "    float pixelOffset = dst * -spanLengthRcp + 0.5;\n"
    "    float subpixH = subpixG * 0.75;\n"
    "    float pixelOffsetSubpix = max(goodSpan ? pixelOffset : 0.0, subpixH);\n"
    "    vec2 pos = uv;\n"
    "    if (horzSpan) pos.y += pixelOffsetSubpix * lengthSign; else pos.x += pixelOffsetSubpix * lengthSign;\n"
    "    color = vec4(textureLod(frame, pos, 0.0).rgb, 1.0);\n"
    "}\n";

/* FSR 1's EASU: each pixel of the picture's place on the surface, size from
 * origin, from the 12 texels around where it falls in the picture, a
 * Lanczos-like kernel stretched along the edge the picture's luma has there,
 * the result held within the nearest four; black beside the place. scale is
 * the picture's size over its place's, offset half of it less half a texel
 * (FsrEasuCon's con0). The texels are read one by one, clamped to the
 * picture, where FSR gathers them; the reciprocals FSR approximates are
 * exact. */
static const char gl_postfx_easu[] =
    "#version 130\n"
    "uniform sampler2D frame;\n"
    "uniform vec2 scale, offset, origin, size;\n"
    "out vec4 color;\n"
    "ivec2 last;\n"
    "vec3 at(ivec2 p) { return texelFetch(frame, clamp(p, ivec2(0), last), 0).rgb; }\n"
    "float luma(vec3 c) { return c.b * 0.5 + (c.r * 0.5 + c.g); }\n"
    "void edge(inout vec2 dir, inout float len, float w, float lA, float lB, float lC, float lD, float lE)\n"
    "{\n"
    "    float lenX = 1.0 / max(max(abs(lD - lC), abs(lC - lB)), 1.0 / 32768.0);\n"
    "    float dirX = lD - lB;\n"
    "    dir.x += dirX * w;\n"
    "    lenX = clamp(abs(dirX) * lenX, 0.0, 1.0);\n"
    "    len += lenX * lenX * w;\n"
    "    float lenY = 1.0 / max(max(abs(lE - lC), abs(lC - lA)), 1.0 / 32768.0);\n"
    "    float dirY = lE - lA;\n"
    "    dir.y += dirY * w;\n"
    "    lenY = clamp(abs(dirY) * lenY, 0.0, 1.0);\n"
    "    len += lenY * lenY * w;\n"
    "}\n"
    "void tap(inout vec3 aC, inout float aW, vec2 off, vec2 dir, vec2 len, float lob, float clp, vec3 c)\n"
    "{\n"
    "    vec2 v = vec2(off.x * dir.x + off.y * dir.y, off.y * dir.x - off.x * dir.y) * len;\n"
    "    float d2 = min(dot(v, v), clp);\n"
    "    float wB = 2.0 / 5.0 * d2 - 1.0, wA = lob * d2 - 1.0;\n"
    "    wB *= wB;\n"
    "    wA *= wA;\n"
    "    wB = 25.0 / 16.0 * wB - (25.0 / 16.0 - 1.0);\n"
    "    aC += c * (wB * wA);\n"
    "    aW += wB * wA;\n"
    "}\n"
    "void main()\n"
    "{\n"
    "    vec2 p = floor(gl_FragCoord.xy) - origin;\n"
    "    if (any(lessThan(p, vec2(0.0))) || any(greaterThanEqual(p, size)))\n"
    "    {\n"
    "        color = vec4(0.0, 0.0, 0.0, 1.0);\n"
    "        return;\n"
    "    }\n"
    "    last = textureSize(frame, 0) - 1;\n"
    "    vec2 pp = p * scale + offset, fp = floor(pp);\n"
    "    ivec2 q = ivec2(fp);\n"
    "    pp -= fp;\n"
    "    vec3 b = at(q + ivec2(0, -1)), c = at(q + ivec2(1, -1));\n"
    "    vec3 e = at(q + ivec2(-1, 0)), f = at(q), g = at(q + ivec2(1, 0)), h = at(q + ivec2(2, 0));\n"
    "    vec3 i = at(q + ivec2(-1, 1)), j = at(q + ivec2(0, 1)), k = at(q + ivec2(1, 1)), l = at(q + ivec2(2, 1));\n"
    "    vec3 n = at(q + ivec2(0, 2)), o = at(q + ivec2(1, 2));\n"
    "    float bL = luma(b), cL = luma(c), eL = luma(e), fL = luma(f), gL = luma(g), hL = luma(h);\n"
    "    float iL = luma(i), jL = luma(j), kL = luma(k), lL = luma(l), nL = luma(n), oL = luma(o);\n"
    "    vec2 dir = vec2(0.0);\n"
    "    float len = 0.0;\n"
    "    edge(dir, len, (1.0 - pp.x) * (1.0 - pp.y), bL, eL, fL, gL, jL);\n"
    "    edge(dir, len, pp.x * (1.0 - pp.y), cL, fL, gL, hL, kL);\n"
    "    edge(dir, len, (1.0 - pp.x) * pp.y, fL, iL, jL, kL, nL);\n"
    "    edge(dir, len, pp.x * pp.y, gL, jL, kL, lL, oL);\n"
    "    float dirR = dot(dir, dir);\n"
    "    bool zero = dirR < 1.0 / 32768.0;\n"
    "    dirR = zero ? 1.0 : inversesqrt(dirR);\n"
    "    if (zero) dir.x = 1.0;\n"
    "    dir *= dirR;\n"
    "    len *= 0.5;\n"
    "    len *= len;\n"
    "    float stretch = dot(dir, dir) / max(abs(dir.x), abs(dir.y));\n"
    "    vec2 len2 = vec2(1.0 + (stretch - 1.0) * len, 1.0 - 0.5 * len);\n"
    "    float lob = 0.5 + ((1.0 / 4.0 - 0.04) - 0.5) * len, clp = 1.0 / lob;\n"
    "    vec3 min4 = min(min(f, g), min(j, k)), max4 = max(max(f, g), max(j, k));\n"
    "    vec3 aC = vec3(0.0);\n"
    "    float aW = 0.0;\n"
    "    tap(aC, aW, vec2(0.0, -1.0) - pp, dir, len2, lob, clp, b);\n"
    "    tap(aC, aW, vec2(1.0, -1.0) - pp, dir, len2, lob, clp, c);\n"
    "    tap(aC, aW, vec2(-1.0, 1.0) - pp, dir, len2, lob, clp, i);\n"
    "    tap(aC, aW, vec2(0.0, 1.0) - pp, dir, len2, lob, clp, j);\n"
    "    tap(aC, aW, vec2(0.0, 0.0) - pp, dir, len2, lob, clp, f);\n"
    "    tap(aC, aW, vec2(-1.0, 0.0) - pp, dir, len2, lob, clp, e);\n"
    "    tap(aC, aW, vec2(1.0, 1.0) - pp, dir, len2, lob, clp, k);\n"
    "    tap(aC, aW, vec2(2.0, 1.0) - pp, dir, len2, lob, clp, l);\n"
    "    tap(aC, aW, vec2(2.0, 0.0) - pp, dir, len2, lob, clp, h);\n"
    "    tap(aC, aW, vec2(1.0, 0.0) - pp, dir, len2, lob, clp, g);\n"
    "    tap(aC, aW, vec2(1.0, 2.0) - pp, dir, len2, lob, clp, o);\n"
    "    tap(aC, aW, vec2(0.0, 2.0) - pp, dir, len2, lob, clp, n);\n"
    "    color = vec4(min(max4, max(min4, aC / aW)), 1.0);\n"
    "}\n";

/* FSR 1's RCAS: the four neighbours' range limits how far the centre may be
 * pushed from them, so it sharpens without ringing. sharpness is FSR's con.x,
 * 2 to the minus the stops below the strongest. The picture is size of the
 * frame from origin, and reads clamp to it: next to the black beside it RCAS
 * would leave its edges as they are. */
#define GLPFX_RCAS(more, strength) \
    "#version 130\n" \
    "uniform sampler2D frame;\n" \
    "uniform float sharpness;\n" \
    "uniform vec2 origin, size;\n" \
    "out vec4 color;\n" \
    more \
    "ivec2 first, last;\n" \
    "vec3 at(ivec2 p) { return texelFetch(frame, clamp(p, first, last), 0).rgb; }\n" \
    "void main()\n" \
    "{\n" \
    "    ivec2 p = ivec2(gl_FragCoord.xy);\n" \
    "    first = ivec2(origin);\n" \
    "    last = first + ivec2(size) - 1;\n" \
    "    if (any(lessThan(p, first)) || any(greaterThan(p, last)))\n" \
    "    {\n" \
    "        color = vec4(0.0, 0.0, 0.0, 1.0);\n" \
    "        return;\n" \
    "    }\n" \
    "    vec3 b = at(p + ivec2(0, 1)), d = at(p + ivec2(-1, 0)), e = at(p);\n" \
    "    vec3 f = at(p + ivec2(1, 0)), h = at(p + ivec2(0, -1));\n" \
    "    vec3 mn4 = min(min(b, d), min(f, h)), mx4 = max(max(b, d), max(f, h));\n" \
    "    vec3 hitMin = min(mn4, e) / max(4.0 * mx4, vec3(1.0 / 65536.0));\n" \
    "    vec3 hitMax = (1.0 - max(mx4, e)) / min(4.0 * mn4 - 4.0, vec3(-1.0 / 65536.0));\n" \
    "    vec3 lobe3 = max(-hitMin, hitMax);\n" \
    "    float lobe = max(-(0.25 - 1.0 / 16.0), min(max(lobe3.r, max(lobe3.g, lobe3.b)), 0.0)) * " strength ";\n" \
    "    color = vec4((lobe * (b + d + f + h) + e) / (4.0 * lobe + 1.0), 1.0);\n" \
    "}\n"
static const char gl_postfx_rcas[] = GLPFX_RCAS( "", "sharpness" );

/* The same where the frame's depth is known: less of it the further away a
 * place is (look.h). spot is where in the depth buffer the picture is, as
 * parts of it, and depths how its values are to be read (ao_lens.h). */
#define GLPFX_FAR \
    "uniform sampler2D depth;\n" \
    "uniform vec4 depths;\n" \
    "uniform vec4 spot;\n"
static const char gl_postfx_rcas_far[] = GLPFX_RCAS(
    GLPFX_FAR
    "flat in float seen;\n"
    GL_AO_NEARNESS
    LOOK_SHARP
    "float here() { return sharp(nearness(textureLod(depth, spot.xy + (gl_FragCoord.xy - origin) / size * spot.zw, 0.0).r)); }\n",
    "(sharpness * mix(1.0, here(), seen))" );
static const char gl_postfx_far_vertex[] =
    "#version 130\n"
    GLPFX_FAR
    "flat out float seen;\n"
    GL_AO_NEARNESS
    LOOK_KNOWN
    "void main()\n"
    "{\n"
    "    vec2 uv = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);\n"
    "    seen = known();\n"
    "    gl_Position = vec4(uv * 2.0 - 1.0, 0.0, 1.0);\n"
    "}\n";

/* CMAA2, after CMAA2.hlsl: four compute passes over the picture's copy, in
 * texel coordinates (CMAA2's "above" is y - 1, the row below on the screen;
 * the algorithm does not mind). frame is the copy read through an sRGB view,
 * so the colours are linear, as CMAA2 blends them; target is the copy itself,
 * written back sRGB-encoded where CMAA2 changed it. Reads clamp to the
 * picture where Direct3D's give black, so its border gets no edge. Each
 * buffer's capacity is checked before it is written, where Direct3D drops
 * what falls outside. The control buffer holds the next dispatch's size in
 * [0..2] for DispatchComputeIndirect, the count to process in [3], and the
 * counters of shape candidates, blend locations and blend items in [4], [8]
 * and [12], which the last pass of the arguments puts back to 0. */
static const char gl_postfx_cmaa2_common[] =
    "#version 430\n"
    "layout(std430, binding = 0) buffer cmaa2_shapes { uint shapes[]; };\n"
    "layout(std430, binding = 1) buffer cmaa2_locations { uint locations[]; };\n"
    "layout(std430, binding = 2) buffer cmaa2_items { uvec2 items[]; };\n"
    "layout(std430, binding = 3) buffer cmaa2_control { uint control[]; };\n"
    "layout(binding = 0, r8ui) uniform uimage2D edges;\n"
    "layout(binding = 1, r32ui) uniform uimage2D heads;\n"
    "layout(binding = 2, rgba8) uniform writeonly image2D target;\n"
    "layout(binding = 0) uniform sampler2D frame;\n"
    "vec3 color_at(ivec2 p) { return texelFetch(frame, clamp(p, ivec2(0), textureSize(frame, 0) - 1), 0).rgb; }\n"
    /* Two pixels' four edges in each texel: 1 right, 2 below, 4 left, 8
     * above. Outside the picture, none. */
    "uint edge_at(ivec2 p) { return (imageLoad(edges, ivec2(p.x >> 1, p.y)).x >> uint((p.x & 1) * 4)) & 15u; }\n"
    "vec4 edges_of(uint e) { return vec4((uvec4(e) >> uvec4(0u, 1u, 2u, 3u)) & 1u); }\n";

/* EdgesColor2x2CS: a 2x2 block of pixels for each invocation, 14x14 blocks a
 * work group with a block of border around them. Each pixel's luma
 * difference to the one to its right and below, less a share of its
 * neighbours' (local contrast adaptation), above the edge threshold (0.07
 * unless asked otherwise) is an edge; a pixel with two edges at a corner is
 * a shape candidate. With colour_edges set, the difference is per channel
 * as Intel's EdgeDetectColorCalcDiff has it, not luma alone. Every block's edges are
 * written, none included; a block with any difference has its quad's list of
 * blends emptied. */
static const char gl_postfx_cmaa2_edges[] =
    "layout(local_size_x = 16, local_size_y = 16) in;\n"
    "uniform float edge_threshold;\n"
    "uniform float edge_contrast;\n"
    "uniform int color_edges;\n"
    "shared vec4 fractions_h[256], fractions_v[256];\n"
    "vec2 nb[16];\n"
    "#define NB(x, y) nb[(x) * 4 + (y)]\n"
    "float luma(ivec2 p) { return dot(sqrt(color_at(p)), vec3(0.299, 0.587, 0.114)); }\n"
    "/* The per-channel difference, weighted as luma: CMAA2's colour path\n"
    " * (EdgeDetectColorCalcDiff) on colours ProcessColorForEdgeDetect raised. */\n"
    "vec3 color_diff(ivec2 p) { return sqrt(color_at(p)); }\n"
    "float contrast_v(int x, int y)\n"
    "{\n"
    "    return max(max(NB(x + 1, y).y, NB(x + 1, y + 1).y), max(NB(x + 2, y).y, NB(x + 2, y + 1).y)) * edge_contrast;\n"
    "}\n"
    "float contrast_h(int x, int y)\n"
    "{\n"
    "    return max(max(NB(x, y + 1).x, NB(x + 1, y + 1).x), max(NB(x, y + 2).x, NB(x + 1, y + 2).x)) * edge_contrast;\n"
    "}\n"
    "void quad(int at, out vec2 e00, out vec2 e10, out vec2 e01, out vec2 e11)\n"
    "{\n"
    "    vec4 h = fractions_h[at], v = fractions_v[at];\n"
    "    e00 = vec2(v.x, h.x); e10 = vec2(v.y, h.y); e01 = vec2(v.z, h.z); e11 = vec2(v.w, h.w);\n"
    "}\n"
    "vec2 over(vec2 e, vec2 contrast) { return vec2(greaterThan(e - contrast, vec2(edge_threshold))); }\n"
    "void main()\n"
    "{\n"
    "    ivec2 t = ivec2(gl_LocalInvocationID.xy);\n"
    "    ivec2 p = (ivec2(gl_WorkGroupID.xy) * 14 + t - 1) * 2;\n"
    "    int c = t.x + t.y * 16;\n"
    "    bool inner = t.x != 0 && t.x != 15 && t.y != 0 && t.y != 15;\n"
    "    vec2 qe0, qe1, qe2, qe3;\n"
    "    if (color_edges != 0)\n"
    "    {\n"
    "        vec3 k[8];\n"
    "        for (int i = 0; i < 8; i++) k[i] = color_diff(p + ivec2(i % 3, i / 3));\n"
    "        const vec3 w = vec3(0.299, 0.587, 0.114);\n"
    "        qe0 = vec2(dot(abs(k[0] - k[1]), w), dot(abs(k[0] - k[3]), w));\n"
    "        qe1 = vec2(dot(abs(k[1] - k[2]), w), dot(abs(k[1] - k[4]), w));\n"
    "        qe2 = vec2(dot(abs(k[3] - k[4]), w), dot(abs(k[3] - k[6]), w));\n"
    "        qe3 = vec2(dot(abs(k[4] - k[5]), w), dot(abs(k[4] - k[7]), w));\n"
    "    }\n"
    "    else\n"
    "    {\n"
    "        float l[8];\n"
    "        for (int i = 0; i < 8; i++) l[i] = luma(p + ivec2(i % 3, i / 3));\n"
    "        qe0 = abs(vec2(l[0] - l[1], l[0] - l[3])); qe1 = abs(vec2(l[1] - l[2], l[1] - l[4]));\n"
    "        qe2 = abs(vec2(l[3] - l[4], l[3] - l[6])); qe3 = abs(vec2(l[4] - l[5], l[4] - l[7]));\n"
    "    }\n"
    "    fractions_v[c] = vec4(qe0.x, qe1.x, qe2.x, qe3.x);\n"
    "    fractions_h[c] = vec4(qe0.y, qe1.y, qe2.y, qe3.y);\n"
    "    memoryBarrierShared();\n"
    "    barrier();\n"
    "    if (!inner) return;\n"
    "    uint written[4] = uint[4](0u, 0u, 0u, 0u);\n"
    "    vec2 top = fractions_h[c - 16].zw, left = fractions_v[c - 1].yw;\n"
    "    if (any(notEqual(vec4(qe0, qe1) + vec4(qe2, qe3) + vec4(top, left), vec4(0.0))))\n"
    "    {\n"
    "        vec2 d0, d1, d2;\n"
    "        imageStore(heads, p >> 1, uvec4(0xFFFFFFFFu));\n"
    "        quad(c - 17, d0, d1, d2, NB(0, 0));\n"
    "        quad(c - 16, d0, d1, NB(1, 0), NB(2, 0));\n"
    "        quad(c - 15, d0, d1, NB(3, 0), d2);\n"
    "        quad(c - 1, d0, NB(0, 1), d1, NB(0, 2));\n"
    "        quad(c + 1, NB(3, 1), d0, NB(3, 2), d1);\n"
    "        quad(c + 15, d0, NB(0, 3), d1, d2);\n"
    "        quad(c + 16, NB(1, 3), NB(2, 3), d0, d1);\n"
    "        NB(1, 1) = qe0; NB(2, 1) = qe1; NB(1, 2) = qe2; NB(2, 2) = qe3;\n"
    "        top = over(top, vec2(contrast_h(0, -1), contrast_h(1, -1)));\n"
    "        left = over(left, vec2(contrast_v(-1, 0), contrast_v(-1, 1)));\n"
    "        vec2 ce0 = over(qe0, vec2(contrast_v(0, 0), contrast_h(0, 0)));\n"
    "        vec2 ce1 = over(qe1, vec2(contrast_v(1, 0), contrast_h(1, 0)));\n"
    "        vec2 ce2 = over(qe2, vec2(contrast_v(0, 1), contrast_h(0, 1)));\n"
    "        vec2 ce3 = over(qe3, vec2(contrast_v(1, 1), contrast_h(1, 1)));\n"
    /* right, below, left, above */
    "        vec4 ce[4] = vec4[4](vec4(ce0, left.x, top.x), vec4(ce1, ce0.x, top.y),\n"
    "                             vec4(ce2, left.y, ce0.y), vec4(ce3, ce2.x, ce1.y));\n"
    "        for (int i = 0; i < 4; i++)\n"
    "        {\n"
    "            vec4 e = ce[i];\n"
    "            if (e.x * e.y + e.y * e.z + e.z * e.w + e.w * e.x != 0.0)\n"
    "            {\n"
    "                ivec2 q = p + ivec2(i & 1, i >> 1);\n"
    "                uint at = atomicAdd(control[4], 1u);\n"
    "                if (at < uint(shapes.length())) shapes[at] = (uint(q.x) << 18) | uint(q.y);\n"
    "            }\n"
    "            written[i] = uint(dot(e, vec4(1.0, 2.0, 4.0, 8.0)));\n"
    "        }\n"
    "    }\n"
    "    imageStore(edges, ivec2(p.x >> 1, p.y), uvec4((written[1] << 4) | written[0]));\n"
    "    imageStore(edges, ivec2(p.x >> 1, p.y + 1), uvec4((written[3] << 4) | written[2]));\n"
    "}\n";

/* ComputeDispatchArgsCS: run as 2x1x1 for the candidates' pass and as 1x2x1
 * for the last; it also clears the counters for the next frame. */
static const char gl_postfx_cmaa2_args[] =
    "layout(local_size_x = 1) in;\n"
    "void main()\n"
    "{\n"
    "    if (gl_WorkGroupID.x == 1u)\n"
    "    {\n"
    "        uint n = min(control[4], uint(shapes.length()));\n"
    "        control[0] = (n + 127u) / 128u; control[1] = 1u; control[2] = 1u; control[3] = n;\n"
    "    }\n"
    "    else if (gl_WorkGroupID.y == 1u)\n"
    "    {\n"
    "        uint n = min(control[8], uint(locations.length()));\n"
    "        control[0] = 1u; control[1] = (n + 31u) / 32u; control[2] = 1u; control[3] = n;\n"
    "        control[4] = 0u; control[8] = 0u; control[12] = 0u;\n"
    "    }\n"
    "}\n";

/* ProcessCandidatesCS: for each candidate, its simple shape's blend (an L or
 * a corner, from its neighbours) and, where it sits on a Z-shaped step, the
 * blend along the step's line, each pixel's blend stored in its quad's list.
 * The lines' blends are gathered in the work group and spread over its
 * invocations; a group with more than 768 does the rest itself. A colour is
 * kept as R11G11B10 with 4-bit exponents (Pack_R11G11B10_E4_FLOAT). */
static const char gl_postfx_cmaa2_candidates[] =
    "layout(local_size_x = 128) in;\n"
    "uniform float shape_blur;\n"
    "uniform float dampen_base;\n"
    "uniform float dampen_div;\n"
    "uniform float blend_dampen;\n"
    "shared uint blend_count;\n"
    "shared uvec2 blend_items[768];\n"
    "uint half_of(float v) { return packHalf2x16(vec2(v, 0.0)) & 0xFFFFu; }\n"
    "void store(ivec2 p, vec3 color, bool z_shape)\n"
    "{\n"
    "    uint index = atomicAdd(control[12], 1u);\n"
    "    if (index >= uint(items.length())) return;\n"
    "    ivec2 quad = p >> 1;\n"
    "    uint header = (uint((p.y & 1) * 2 + (p.x & 1)) << 30) | (z_shape ? 1u << 26 : 0u);\n"
    "    uint next = imageAtomicExchange(heads, quad, index | header);\n"
    "    color = clamp(color, 0.0, 1.0);\n"
    "    items[index] = uvec2(next, (((half_of(color.r) + 4u) >> 3) & 0x000007FFu) |\n"
    "                               (((half_of(color.g) + 4u) << 8) & 0x003FF800u) |\n"
    "                               (((half_of(color.b) + 8u) << 18) & 0xFFC00000u));\n"
    "    if (next == 0xFFFFFFFFu)\n"
    "    {\n"
    "        uint at = atomicAdd(control[8], 1u);\n"
    "        if (at < uint(locations.length())) locations[at] = (uint(quad.x) << 16) | uint(quad.y);\n"
    "    }\n"
    "}\n"
    /* ComputeSimpleShapeBlendValues, its shape known valid: left, above,
     * right, below. */
    "vec4 simple_shape(vec4 e, vec4 l, vec4 r, vec4 t, vec4 b)\n"
    "{\n"
    "    float from_right = e.x, from_below = e.y, from_left = e.z, from_above = e.w, blur = shape_blur;\n"
    "    float around = dot(l.zyw + r.xyw + t.xzw + b.xyz, vec3(1.0));\n"
    "    if (dot(e, vec4(1.0)) == 2.0)\n"
    "    {\n"
    "        blur *= 0.75;\n"
    "        from_right += 0.9 * (e.y * t.x * (1.0 - l.y) + e.w * b.x * (1.0 - l.w));\n"
    "        from_below += 0.9 * (e.z * r.y * (1.0 - t.z) + e.x * l.y * (1.0 - t.x));\n"
    "        from_left += 0.9 * (e.w * b.z * (1.0 - r.w) + e.y * t.z * (1.0 - r.y));\n"
    "        from_above += 0.9 * (e.x * l.w * (1.0 - b.x) + e.z * r.w * (1.0 - b.z));\n"
    "    }\n"
    "    blur *= clamp(dampen_base - around / dampen_div, 0.0, 1.0);\n"
    "    return vec4(from_left, from_above, from_right, from_below) * blur;\n"
    "}\n"
    /* DetectZsHorizontal */
    "void z_scores(vec4 e, vec4 m1, vec4 p1, vec4 p2, out float inverted, out float normal)\n"
    "{\n"
    "    inverted = e.x * e.y * p1.w;\n"
    "    inverted *= 2.0 + (m1.y + p2.w) - (e.w + p1.y) - 0.7 * (p2.y + m1.w + e.z + p1.x);\n"
    "    normal = e.x * e.w * p1.y;\n"
    "    normal *= 2.0 + (m1.w + p2.y) - (e.y + p1.w) - 0.7 * (p2.w + m1.y + e.z + p1.x);\n"
    "}\n"
    /* FindZLineLengths: the step's edge followed both ways, up to 86 pixels. */
    "void line_lengths(ivec2 p, bool horizontal, bool inverted, out float left, out float right)\n"
    "{\n"
    "    ivec2 step_right = horizontal ? ivec2(1, 0) : ivec2(0, -1);\n"
    "    uint mask_left = horizontal ? 8u : 4u, mask_right = horizontal ? 2u : 1u;\n"
    "    if (inverted) { uint swap = mask_left; mask_left = mask_right; mask_right = swap; }\n"
    "    bool go_left = true, go_right = true;\n"
    "    left = 1.0; right = 1.0;\n"
    "    for (int i = 0; i < 128; i++)\n"
    "    {\n"
    "        uint edge_left = edge_at(p - step_right * int(left));\n"
    "        uint edge_right = edge_at(p + step_right * (int(right) + 1));\n"
    "        go_left = go_left && (edge_left & mask_left) == mask_left;\n"
    "        go_right = go_right && (edge_right & mask_right) == mask_right;\n"
    "        left += go_left ? 1.0 : 0.0;\n"
    "        right += go_right ? 1.0 : 0.0;\n"
    "        float longest = go_left || go_right ? max(left, right) : 86.0;\n"
    "        if (longest >= min(86.0, 1.25 * min(left, right) - 0.25)) break;\n"
    "    }\n"
    "}\n"
    "float fmod2(float x) { return x - 2.0 * trunc(x * 0.5); }\n"
    /* CollectBlendZs, and BlendZs where the group's list is full: what is
     * reserved there and not filled is marked to be passed over. */
    "void blend_zs(ivec2 p, bool horizontal, bool inverted, float quality, float left, float right)\n"
    "{\n"
    "    float left_odd = 0.22 * fmod2(left), right_odd = 0.22 * fmod2(right);\n"
    "    float dampen = clamp((left + right - quality) * blend_dampen, 0.0, 1.0);\n"
    "    int from = int(-floor((left + 1.0) / 2.0)) + 1, to = int(floor((right + 1.0) / 2.0));\n"
    "    float lerp_step = 1.0 / (float(to - from + 1) - left_odd - right_odd);\n"
    "    float lerp_from = (0.5 - left_odd - float(from)) * lerp_step;\n"
    "    uint count = uint(to - from + 1), index = atomicAdd(blend_count, count);\n"
    "    bool gather = index + count <= 768u;\n"
    "    uint header = (uint(p.x) << 18) | uint(p.y), shape = (horizontal ? 1u << 31 : 0u) | (inverted ? 1u << 30 : 0u);\n"
    "    ivec2 step_right = horizontal ? ivec2(1, 0) : ivec2(0, -1);\n"
    "    ivec2 blend_dir = (horizontal ? ivec2(0, -1) : ivec2(-1, 0)) * (inverted ? -1 : 1);\n"
    "    for (int i = from; i <= to; i++, index++)\n"
    "    {\n"
    "        float second = i > 0 ? 1.0 : 0.0, offset = 1.0 - second * 2.0;\n"
    "        float k = ((lerp_step * float(i) + lerp_from) * offset + second) * dampen;\n"
    "        if (gather)\n"
    "        {\n"
    "            blend_items[index] = uvec2(header, shape | (uint(i + 256) << 20) | (uint(offset + 256.0) << 10) |\n"
    "                                               uint(clamp(k, 0.0, 1.0) * 1023.0 + 0.5));\n"
    "            continue;\n"
    "        }\n"
    "        if (index < 768u) blend_items[index] = uvec2(0xFFFFFFFFu);\n"
    "        ivec2 q = p + step_right * i;\n"
    "        store(q, mix(color_at(q), color_at(q + blend_dir * int(offset)), k), true);\n"
    "    }\n"
    "}\n"
    "void candidate(uint id)\n"
    "{\n"
    "    ivec2 p = ivec2(int(id >> 18), int(id & 0x3FFFu));\n"
    "    vec4 e = edges_of(edge_at(p));\n"
    "    vec4 el = edges_of(edge_at(p + ivec2(-1, 0))), er = edges_of(edge_at(p + ivec2(1, 0)));\n"
    "    vec4 eb = edges_of(edge_at(p + ivec2(0, 1))), et = edges_of(edge_at(p + ivec2(0, -1)));\n"
    "    vec4 b = simple_shape(e, el, er, et, eb);\n"
    "    vec3 color = color_at(p) * (1.0 - dot(b, vec4(1.0)));\n"
    "    if (b.x > 0.0) color += b.x * color_at(p + ivec2(-1, 0));\n"
    "    if (b.y > 0.0) color += b.y * color_at(p + ivec2(0, -1));\n"
    "    if (b.z > 0.0) color += b.z * color_at(p + ivec2(1, 0));\n"
    "    if (b.w > 0.0) color += b.w * color_at(p + ivec2(0, 1));\n"
    "    store(p, color, false);\n"
    "    float inverted_score, normal_score;\n"
    "    z_scores(e, el, er, edges_of(edge_at(p + ivec2(2, 0))), inverted_score, normal_score);\n"
    "    float score = max(inverted_score, normal_score);\n"
    "    bool horizontal = true, inverted = score > 0.0 && inverted_score > normal_score;\n"
    /* The same turned a quarter: left below, above left, right above,
     * below right. */
    "    z_scores(e.wxyz, eb.wxyz, et.wxyz, edges_of(edge_at(p + ivec2(0, -2))).wxyz, inverted_score, normal_score);\n"
    "    if (max(inverted_score, normal_score) > score)\n"
    "    {\n"
    "        score = max(inverted_score, normal_score);\n"
    "        horizontal = false;\n"
    "        inverted = inverted_score > normal_score;\n"
    "    }\n"
    "    if (score <= 0.0) return;\n"
    "    float quality = floor(clamp(4.0 - score, 0.0, 3.0)), left, right;\n"
    "    line_lengths(p, horizontal, inverted, left, right);\n"
    "    left -= quality;\n"
    "    right -= quality;\n"
    "    if (left + right >= 5.0) blend_zs(p, horizontal, inverted, quality, left, right);\n"
    "}\n"
    "void main()\n"
    "{\n"
    "    if (gl_LocalInvocationID.x == 0u) blend_count = 0u;\n"
    "    memoryBarrierShared();\n"
    "    barrier();\n"
    "    if (gl_GlobalInvocationID.x < control[3]) candidate(shapes[gl_GlobalInvocationID.x]);\n"
    "    memoryBarrierShared();\n"
    "    barrier();\n"
    "    uint total = min(768u, blend_count);\n"
    "    for (uint at = gl_LocalInvocationID.x; at < total; at += 128u)\n"
    "    {\n"
    "        uvec2 item = blend_items[at];\n"
    "        if (item.x == 0xFFFFFFFFu) continue;\n"
    "        bool horizontal = (item.y & (1u << 31)) != 0u, inverted = (item.y & (1u << 30)) != 0u;\n"
    "        int along = int((item.y >> 20) & 0x3FFu) - 256, offset = int((item.y >> 10) & 0x3FFu) - 256;\n"
    "        ivec2 blend_dir = (horizontal ? ivec2(0, -1) : ivec2(-1, 0)) * (inverted ? -1 : 1);\n"
    "        ivec2 q = ivec2(int(item.x >> 18), int(item.x & 0x3FFFu)) + (horizontal ? ivec2(1, 0) : ivec2(0, -1)) * along;\n"
    "        store(q, mix(color_at(q), color_at(q + blend_dir * offset), float(item.y & 0x3FFu) / 1023.0), true);\n"
    "    }\n"
    "}\n";

/* DeferredColorApply2x2CS: four invocations to a quad with blends, each
 * averaging its pixel's from the quad's list, a line's weighed 1.8 to a
 * simple shape's 0.8, written sRGB-encoded. */
static const char gl_postfx_cmaa2_apply[] =
    "layout(local_size_x = 4, local_size_y = 32) in;\n"
    "vec3 to_srgb(vec3 c) { return mix(c * 12.92, 1.055 * pow(c, vec3(1.0 / 2.4)) - 0.055, step(vec3(0.0031308), c)); }\n"
    "void main()\n"
    "{\n"
    "    uint corner = gl_LocalInvocationID.x;\n"
    "    if (gl_GlobalInvocationID.y >= control[3]) return;\n"
    "    uint id = locations[gl_GlobalInvocationID.y];\n"
    "    ivec2 quad = ivec2(int(id >> 16), int(id & 0xFFFFu));\n"
    "    uint head = imageLoad(heads, quad).x;\n"
    "    vec4 sum = vec4(0.0);\n"
    "    for (int i = 0; i < 32 && head != 0xFFFFFFFFu; i++)\n"
    "    {\n"
    "        uint index = head & 0x3FFFFFFu;\n"
    "        if (index >= uint(items.length())) break;\n"
    "        uvec2 item = items[index];\n"
    "        if ((head >> 30) == corner)\n"
    "        {\n"
    "            float w = (head & (1u << 26)) != 0u ? 1.8 : 0.8;\n"
    "            vec3 c = vec3(unpackHalf2x16((item.y << 3) & 0x3FF8u).x, unpackHalf2x16((item.y >> 8) & 0x3FF8u).x,\n"
    "                          unpackHalf2x16((item.y >> 18) & 0x3FF0u).x);\n"
    "            sum += vec4(c * w, w);\n"
    "        }\n"
    "        head = item.x;\n"
    "    }\n"
    "    if (sum.a == 0.0) return;\n"
    "    imageStore(target, quad * 2 + ivec2(int(corner & 1u), int(corner >> 1)),\n"
    "               vec4(to_srgb(clamp(sum.rgb / sum.a, 0.0, 1.0)), 1.0));\n"
    "}\n";

static int gl_postfx_load( struct gl_postfx_funcs *f, void *(*get)( const char *name ) )
{
#define GLPFX_GET(name) (*(void **)&f->name = get( "gl" #name ))
    memset( f, 0, sizeof(*f) );
    GLPFX_GET(GetIntegerv); GLPFX_GET(GetBooleanv); GLPFX_GET(GetError); GLPFX_GET(IsEnabled);
    GLPFX_GET(Enable); GLPFX_GET(Disable); GLPFX_GET(Viewport); GLPFX_GET(ColorMask); GLPFX_GET(ReadBuffer);
    GLPFX_GET(BindTexture); GLPFX_GET(GenTextures); GLPFX_GET(IsTexture); GLPFX_GET(TexImage2D);
    GLPFX_GET(TexParameteri); GLPFX_GET(DrawArrays); GLPFX_GET(BindBuffer); GLPFX_GET(ActiveTexture);
    GLPFX_GET(UseProgram); GLPFX_GET(CreateShader); GLPFX_GET(ShaderSource); GLPFX_GET(CompileShader);
    GLPFX_GET(GetShaderiv); GLPFX_GET(GetShaderInfoLog); GLPFX_GET(DeleteShader); GLPFX_GET(CreateProgram);
    GLPFX_GET(AttachShader); GLPFX_GET(LinkProgram); GLPFX_GET(GetProgramiv); GLPFX_GET(DeleteProgram);
    GLPFX_GET(IsProgram); GLPFX_GET(GetUniformLocation); GLPFX_GET(Uniform1i); GLPFX_GET(Uniform1f);
    GLPFX_GET(Uniform1fv); GLPFX_GET(Uniform2f); GLPFX_GET(GenVertexArrays); GLPFX_GET(BindVertexArray); GLPFX_GET(IsVertexArray);
    GLPFX_GET(GenFramebuffers); GLPFX_GET(BindFramebuffer); GLPFX_GET(FramebufferTexture2D);
    GLPFX_GET(IsFramebuffer); GLPFX_GET(BlitFramebuffer); GLPFX_GET(BindSampler); GLPFX_GET(ClipControl);
    GLPFX_GET(LogicOp); GLPFX_GET(DrawBuffer); GLPFX_GET(Uniform2fv); GLPFX_GET(Uniform4fv);
    GLPFX_GET(GetString); GLPFX_GET(DispatchCompute); GLPFX_GET(DispatchComputeIndirect); GLPFX_GET(MemoryBarrier);
    GLPFX_GET(BindImageTexture); GLPFX_GET(BindBufferBase); GLPFX_GET(BindBufferRange); GLPFX_GET(GenBuffers);
    GLPFX_GET(BufferData); GLPFX_GET(IsBuffer); GLPFX_GET(DeleteTextures); GLPFX_GET(TexStorage2D);
    GLPFX_GET(TextureView); GLPFX_GET(GetIntegeri_v); GLPFX_GET(GetInteger64i_v);
#undef GLPFX_GET
    /* Every one before BindSampler is needed. */
    for (void **entry = (void **)f; entry < (void **)&f->BindSampler; entry++)
        if (!*entry) return 0;
    return 1;
}

/* The strength of FSR's RCAS for a sharpness of 0 to 1, as the Vulkan
 * presentation counts it (vulkan.c): 1 is RCAS at its strongest, 0.2 is 1.6
 * stops below; 0 is no sharpening at all. */
static inline float gl_postfx_rcas_strength( float sharpness )
{
    return sharpness > 0 ? exp2f( -2.0f * (1.0f - sharpness) ) : 0;
}

static unsigned int gl_postfx_shader( const struct gl_postfx_funcs *f, unsigned int type, int count,
                                      const char *const *sources, char *error, size_t error_size )
{
    unsigned int shader = f->CreateShader( type );
    int compiled = 0, length = 0;

    if (!shader)
    {
        snprintf( error, error_size, "no shader could be made" );
        return 0;
    }
    f->ShaderSource( shader, count, sources, NULL );
    f->CompileShader( shader );
    f->GetShaderiv( shader, GLPFX_COMPILE_STATUS, &compiled );
    if (compiled) return shader;
    if (error_size)
    {
        int at = snprintf( error, error_size, "a shader did not compile: " );

        if (at > 0 && (size_t)at < error_size)
            f->GetShaderInfoLog( shader, (int)(error_size - (size_t)at), &length, error + at );
    }
    f->DeleteShader( shader );
    return 0;
}

/* A program of a vertex and a fragment shader (fragment set), or of a compute
 * shader (compute set): CMAA2's common part and one of its passes. */
static unsigned int gl_postfx_link( const struct gl_postfx_funcs *f, const char *vertex, const char *fragment,
                                    const char *compute, char *error, size_t error_size )
{
    const char *const vertex_source[1] = { vertex }, *const fragment_source[1] = { fragment };
    const char *const compute_source[2] = { gl_postfx_cmaa2_common, compute };
    unsigned int vs = compute ? 0 : gl_postfx_shader( f, GLPFX_VERTEX_SHADER, 1, vertex_source, error, error_size );
    unsigned int fs = compute ? gl_postfx_shader( f, GLPFX_COMPUTE_SHADER, 2, compute_source, error, error_size )
                    : vs ? gl_postfx_shader( f, GLPFX_FRAGMENT_SHADER, 1, fragment_source, error, error_size ) : 0;
    unsigned int program = fs ? f->CreateProgram() : 0;
    int linked = 0;

    if (program)
    {
        if (vs) f->AttachShader( program, vs );
        f->AttachShader( program, fs );
        f->LinkProgram( program );
        f->GetProgramiv( program, GLPFX_LINK_STATUS, &linked );
        if (!linked)
        {
            snprintf( error, error_size, "a program did not link" );
            f->DeleteProgram( program );
            program = 0;
        }
    }
    if (vs) f->DeleteShader( vs );
    if (fs) f->DeleteShader( fs );
    return program;
}

static unsigned int gl_postfx_program( const struct gl_postfx_funcs *f, const char *fragment, char *error,
                                       size_t error_size )
{
    return gl_postfx_link( f, gl_postfx_vertex, fragment, NULL, error, error_size );
}

/* Whether the context takes calls now. Between glBegin and glEnd Mesa, as
 * OpenGL has it, does nothing for most of them: a query leaves its answer as
 * it was, glIsProgram says 0 for a program that is there and glCreateShader
 * gives 0. A frame shown in that state (Prey does it once as a level comes up)
 * looked as if the program had deleted ours, and as if none could be made
 * again: post-processing was off for the rest of the run. No implementation
 * has a largest texture below 64, so a -1 left in place says so. */
#define GLPFX_MAX_TEXTURE_SIZE 0x0D33
static inline int gl_postfx_takes_calls( void (*get_integerv)( unsigned int name, int *value ) )
{
    int size = -1;

    get_integerv( GLPFX_MAX_TEXTURE_SIZE, &size );
    return size > 0;
}

/* The programs, made once in the context; the program may delete names it
 * never made, so each is checked before use and made again. */
static int gl_postfx_prepare( const struct gl_postfx_funcs *f, struct gl_postfx *fx, char *error, size_t size )
{
    if (fx->fxaa && f->IsProgram( fx->fxaa ) && fx->easu && f->IsProgram( fx->easu ) &&
        fx->rcas && f->IsProgram( fx->rcas ) && fx->array && f->IsVertexArray( fx->array ))
        return 1;
    if (!(fx->fxaa = gl_postfx_program( f, gl_postfx_fxaa, error, size )) ||
        !(fx->easu = gl_postfx_program( f, gl_postfx_easu, error, size )) ||
        !(fx->rcas = gl_postfx_program( f, gl_postfx_rcas, error, size )))
        return 0;
    fx->fxaa_rcp = f->GetUniformLocation( fx->fxaa, "rcp" );
    fx->fxaa_steps_loc = f->GetUniformLocation( fx->fxaa, "steps[0]" );
    fx->fxaa_step_count_loc = f->GetUniformLocation( fx->fxaa, "step_count" );
    fx->easu_scale = f->GetUniformLocation( fx->easu, "scale" );
    fx->easu_offset = f->GetUniformLocation( fx->easu, "offset" );
    fx->easu_origin = f->GetUniformLocation( fx->easu, "origin" );
    fx->easu_size = f->GetUniformLocation( fx->easu, "size" );
    fx->rcas_sharpness = f->GetUniformLocation( fx->rcas, "sharpness" );
    fx->rcas_origin = f->GetUniformLocation( fx->rcas, "origin" );
    fx->rcas_size = f->GetUniformLocation( fx->rcas, "size" );
    f->UseProgram( fx->fxaa );
    f->Uniform1i( f->GetUniformLocation( fx->fxaa, "frame" ), 0 );
    f->UseProgram( fx->easu );
    f->Uniform1i( f->GetUniformLocation( fx->easu, "frame" ), 0 );
    f->UseProgram( fx->rcas );
    f->Uniform1i( f->GetUniformLocation( fx->rcas, "frame" ), 0 );
    f->GenVertexArrays( 1, &fx->array );
    f->BindVertexArray( fx->array );  /* a name is an array once bound */
    return 1;
}

/* RCAS that goes by depth: without it all is sharpened alike. */
static int gl_postfx_far_prepare( const struct gl_postfx_funcs *f, struct gl_postfx *fx )
{
    char error[200];

    if (fx->far_failed || !f->Uniform4fv) return 0;
    if (fx->rcas_far && f->IsProgram( fx->rcas_far )) return 1;
    if (!(fx->rcas_far = gl_postfx_link( f, gl_postfx_far_vertex, gl_postfx_rcas_far, NULL, error, sizeof(error) )))
    {
        fx->far_failed = 1;
        return 0;
    }
    fx->far_sharpness = f->GetUniformLocation( fx->rcas_far, "sharpness" );
    fx->far_origin = f->GetUniformLocation( fx->rcas_far, "origin" );
    fx->far_size = f->GetUniformLocation( fx->rcas_far, "size" );
    fx->far_depths_loc = f->GetUniformLocation( fx->rcas_far, "depths" );
    fx->far_spot = f->GetUniformLocation( fx->rcas_far, "spot" );
    f->UseProgram( fx->rcas_far );
    f->Uniform1i( f->GetUniformLocation( fx->rcas_far, "frame" ), 0 );
    f->Uniform1i( f->GetUniformLocation( fx->rcas_far, "depth" ), 1 );
    return 1;
}

/* A texture of width x height and a framebuffer drawing into it. */
static void gl_postfx_target( const struct gl_postfx_funcs *f, unsigned int *texture, unsigned int *framebuffer,
                              int width, int height, int resized )
{
    if (!*texture || !f->IsTexture( *texture )) f->GenTextures( 1, texture ), resized = 1;
    f->BindTexture( GLPFX_TEXTURE_2D, *texture );
    if (resized)
    {
        f->TexImage2D( GLPFX_TEXTURE_2D, 0, GLPFX_RGBA8, width, height, 0, GLPFX_RGBA, GLPFX_UNSIGNED_BYTE, NULL );
        f->TexParameteri( GLPFX_TEXTURE_2D, GLPFX_TEXTURE_MIN_FILTER, GLPFX_LINEAR );
        f->TexParameteri( GLPFX_TEXTURE_2D, GLPFX_TEXTURE_MAG_FILTER, GLPFX_LINEAR );
        f->TexParameteri( GLPFX_TEXTURE_2D, GLPFX_TEXTURE_WRAP_S, GLPFX_CLAMP_TO_EDGE );
        f->TexParameteri( GLPFX_TEXTURE_2D, GLPFX_TEXTURE_WRAP_T, GLPFX_CLAMP_TO_EDGE );
    }
    if (!*framebuffer || !f->IsFramebuffer( *framebuffer )) f->GenFramebuffers( 1, framebuffer ), resized = 1;
    f->BindFramebuffer( GLPFX_DRAW_FRAMEBUFFER, *framebuffer );
    if (resized)
        f->FramebufferTexture2D( GLPFX_DRAW_FRAMEBUFFER, GLPFX_COLOR_ATTACHMENT0, GLPFX_TEXTURE_2D, *texture, 0 );
}

/* CMAA2 needs OpenGL 4.3: compute shaders, image load and store, storage
 * buffers and texture views. Its version is read from the string, as a
 * query of GL_MAJOR_VERSION would raise an error in a context below 3.0;
 * OpenGL ES's is not one ("OpenGL ES 3.2 ..."). */
static int gl_postfx_cmaa2_supported( const struct gl_postfx_funcs *f )
{
    const char *version;
    int major = 0, minor = 0;

    for (void *const *entry = (void *const *)&f->GetString; entry < (void *const *)(f + 1); entry++)
        if (!*entry) return 0;
    version = (const char *)f->GetString( GLPFX_VERSION );
    if (!version || sscanf( version, "%d.%d", &major, &minor ) != 2) return 0;
    return major > 4 || (major == 4 && minor >= 3);
}

/* CMAA2's programs, made once in the context like the others: 1 when they
 * are there; 0 when the context cannot have them, error then saying why. */
static int gl_postfx_cmaa2_prepare( const struct gl_postfx_funcs *f, struct gl_postfx *fx, char *error,
                                    size_t error_size )
{
    static const char *const passes[GLPFX_CMAA2_PROGRAMS] =
        { gl_postfx_cmaa2_edges, gl_postfx_cmaa2_args, gl_postfx_cmaa2_candidates, gl_postfx_cmaa2_apply };
    char why[400] = "";
    int i, ready = 1;

    for (i = 0; i < GLPFX_CMAA2_PROGRAMS; i++) ready = ready && fx->cmaa2[i] && f->IsProgram( fx->cmaa2[i] );
    if (!ready && !gl_postfx_cmaa2_supported( f ))
        snprintf( why, sizeof(why), "it needs OpenGL 4.3's compute shaders, which this context does not have" );
    else
        for (i = 0; i < GLPFX_CMAA2_PROGRAMS && !why[0]; i++)
            if (!fx->cmaa2[i] || !f->IsProgram( fx->cmaa2[i] ))
                fx->cmaa2[i] = gl_postfx_link( f, gl_postfx_vertex, NULL, passes[i], why, sizeof(why) );
    if (why[0])
    {
        snprintf( error, error_size, "CMAA2 off for this context, FXAA instead: %s", why );
        return 0;
    }
    fx->cmaa2_threshold_loc = f->GetUniformLocation( fx->cmaa2[GLPFX_CMAA2_EDGES], "edge_threshold" );
    fx->cmaa2_contrast_loc = f->GetUniformLocation( fx->cmaa2[GLPFX_CMAA2_EDGES], "edge_contrast" );
    fx->cmaa2_color_loc = f->GetUniformLocation( fx->cmaa2[GLPFX_CMAA2_EDGES], "color_edges" );
    fx->cmaa2_blur_loc = f->GetUniformLocation( fx->cmaa2[GLPFX_CMAA2_CANDIDATES], "shape_blur" );
    fx->cmaa2_dampen_base_loc = f->GetUniformLocation( fx->cmaa2[GLPFX_CMAA2_CANDIDATES], "dampen_base" );
    fx->cmaa2_dampen_div_loc = f->GetUniformLocation( fx->cmaa2[GLPFX_CMAA2_CANDIDATES], "dampen_div" );
    fx->cmaa2_blend_dampen_loc = f->GetUniformLocation( fx->cmaa2[GLPFX_CMAA2_CANDIDATES], "blend_dampen" );
    return 1;
}

static void gl_postfx_filter( const struct gl_postfx_funcs *f, int filter )
{
    f->TexParameteri( GLPFX_TEXTURE_2D, GLPFX_TEXTURE_MIN_FILTER, filter );
    f->TexParameteri( GLPFX_TEXTURE_2D, GLPFX_TEXTURE_MAG_FILTER, filter );
    f->TexParameteri( GLPFX_TEXTURE_2D, GLPFX_TEXTURE_WRAP_S, GLPFX_CLAMP_TO_EDGE );
    f->TexParameteri( GLPFX_TEXTURE_2D, GLPFX_TEXTURE_WRAP_T, GLPFX_CLAMP_TO_EDGE );
}

/* An integer texture of width x height for an image unit. */
static void gl_postfx_cmaa2_image( const struct gl_postfx_funcs *f, unsigned int *texture, int format,
                                   unsigned int type, int width, int height, int resized )
{
    if (!*texture || !f->IsTexture( *texture )) f->GenTextures( 1, texture ), resized = 1;
    if (!resized) return;
    f->BindTexture( GLPFX_TEXTURE_2D, *texture );
    f->TexImage2D( GLPFX_TEXTURE_2D, 0, format, width, height, 0, GLPFX_RED_INTEGER, type, NULL );
    gl_postfx_filter( f, GLPFX_NEAREST );
    f->TexParameteri( GLPFX_TEXTURE_2D, GLPFX_TEXTURE_MAX_LEVEL, 0 );
}

/* What CMAA2 works in for a picture of width x height, as CMAA2's own sizes
 * them (vaCMAA2DX11.cpp): the picture, RGBA8 of a fixed size for the view
 * that reads it as sRGB, made again for another size; two pixels' edges a
 * texel; a list head for each 2x2 quad; and the buffers, the shape
 * candidates for a quarter of the pixels, the blend locations for a sixth
 * and the blend items for half, as many as an indirect dispatch can count. */
static void gl_postfx_cmaa2_targets( const struct gl_postfx_funcs *f, struct gl_postfx *fx, int width, int height )
{
    static const unsigned int zeros[16];
    unsigned int pixels = (unsigned int)width * (unsigned int)height, capacity[GLPFX_CMAA2_BUFFERS];
    int resized = fx->cmaa2_width != width || fx->cmaa2_height != height, attach = 0;

    capacity[GLPFX_CMAA2_SHAPES] = pixels / 4 + 16;
    if (capacity[GLPFX_CMAA2_SHAPES] > 65535u * 128) capacity[GLPFX_CMAA2_SHAPES] = 65535u * 128;
    capacity[GLPFX_CMAA2_LOCATIONS] = (pixels + 3) / 6 + 16;
    if (capacity[GLPFX_CMAA2_LOCATIONS] > 65535u * 32) capacity[GLPFX_CMAA2_LOCATIONS] = 65535u * 32;
    capacity[GLPFX_CMAA2_ITEMS] = (pixels / 2 + 16) * 2;  /* two words each, an index of 26 bits */
    if (capacity[GLPFX_CMAA2_ITEMS] > 2u << 26) capacity[GLPFX_CMAA2_ITEMS] = 2u << 26;
    capacity[GLPFX_CMAA2_CONTROL] = 16;
    fx->cmaa2_width = width;
    fx->cmaa2_height = height;

    /* A picture the program deleted is made again; the view left of it, if
     * the program has not made the name its own since, stays. */
    if (!fx->cmaa2_color || !f->IsTexture( fx->cmaa2_color ) || !fx->cmaa2_srgb || !f->IsTexture( fx->cmaa2_srgb ))
        fx->cmaa2_color = fx->cmaa2_srgb = 0;
    else if (resized)
    {
        unsigned int old[2] = { fx->cmaa2_color, fx->cmaa2_srgb };

        f->DeleteTextures( 2, old );
        fx->cmaa2_color = fx->cmaa2_srgb = 0;
    }
    if (!fx->cmaa2_color)
    {
        f->GenTextures( 1, &fx->cmaa2_color );
        f->BindTexture( GLPFX_TEXTURE_2D, fx->cmaa2_color );
        f->TexStorage2D( GLPFX_TEXTURE_2D, 1, GLPFX_RGBA8, width, height );
        gl_postfx_filter( f, GLPFX_LINEAR );
        f->GenTextures( 1, &fx->cmaa2_srgb );
        f->TextureView( fx->cmaa2_srgb, GLPFX_TEXTURE_2D, fx->cmaa2_color, GLPFX_SRGB8_ALPHA8, 0, 1, 0, 1 );
        f->BindTexture( GLPFX_TEXTURE_2D, fx->cmaa2_srgb );
        gl_postfx_filter( f, GLPFX_NEAREST );
        attach = 1;
    }
    if (!fx->cmaa2_fb || !f->IsFramebuffer( fx->cmaa2_fb )) f->GenFramebuffers( 1, &fx->cmaa2_fb ), attach = 1;
    f->BindFramebuffer( GLPFX_DRAW_FRAMEBUFFER, fx->cmaa2_fb );
    if (attach)
        f->FramebufferTexture2D( GLPFX_DRAW_FRAMEBUFFER, GLPFX_COLOR_ATTACHMENT0, GLPFX_TEXTURE_2D, fx->cmaa2_color, 0 );
    gl_postfx_cmaa2_image( f, &fx->cmaa2_edges, GLPFX_R8UI, GLPFX_UNSIGNED_BYTE, (width + 1) / 2, height, resized );
    gl_postfx_cmaa2_image( f, &fx->cmaa2_heads, GLPFX_R32UI, GLPFX_UNSIGNED_INT, (width + 1) / 2, (height + 1) / 2,
                           resized );
    for (int i = 0; i < GLPFX_CMAA2_BUFFERS; i++)
    {
        int fresh = !fx->cmaa2_buffers[i] || !f->IsBuffer( fx->cmaa2_buffers[i] );

        if (fresh) f->GenBuffers( 1, &fx->cmaa2_buffers[i] );
        else if (!resized || i == GLPFX_CMAA2_CONTROL) continue;
        f->BindBuffer( GLPFX_SHADER_STORAGE_BUFFER, fx->cmaa2_buffers[i] );
        f->BufferData( GLPFX_SHADER_STORAGE_BUFFER, (intptr_t)capacity[i] * 4,
                       i == GLPFX_CMAA2_CONTROL ? zeros : NULL, GLPFX_DYNAMIC_COPY );
    }
}

/* The bindings CMAA2 takes from the program: the storage buffers and image
 * units it binds, with the ranges and levels the program had there. */
struct gl_postfx_compute_saved
{
    int storage, indirect, buffer[GLPFX_CMAA2_BUFFERS], image[GLPFX_CMAA2_IMAGES][6];
    int64_t start[GLPFX_CMAA2_BUFFERS], size[GLPFX_CMAA2_BUFFERS];
};

static const unsigned int gl_postfx_image_state[6] = { GLPFX_IMAGE_BINDING_NAME, GLPFX_IMAGE_BINDING_LEVEL,
                                                       GLPFX_IMAGE_BINDING_LAYERED, GLPFX_IMAGE_BINDING_LAYER,
                                                       GLPFX_IMAGE_BINDING_ACCESS, GLPFX_IMAGE_BINDING_FORMAT };

static void gl_postfx_compute_save( const struct gl_postfx_funcs *f, struct gl_postfx_compute_saved *s )
{
    f->GetIntegerv( GLPFX_SHADER_STORAGE_BUFFER_BINDING, &s->storage );
    f->GetIntegerv( GLPFX_DISPATCH_INDIRECT_BUFFER_BINDING, &s->indirect );
    for (unsigned int i = 0; i < GLPFX_CMAA2_BUFFERS; i++)
    {
        f->GetIntegeri_v( GLPFX_SHADER_STORAGE_BUFFER_BINDING, i, &s->buffer[i] );
        f->GetInteger64i_v( GLPFX_SHADER_STORAGE_BUFFER_START, i, &s->start[i] );
        f->GetInteger64i_v( GLPFX_SHADER_STORAGE_BUFFER_SIZE, i, &s->size[i] );
    }
    for (unsigned int i = 0; i < GLPFX_CMAA2_IMAGES; i++)
        for (int j = 0; j < 6; j++) f->GetIntegeri_v( gl_postfx_image_state[j], i, &s->image[i][j] );
}

static void gl_postfx_compute_restore( const struct gl_postfx_funcs *f, const struct gl_postfx_compute_saved *s )
{
    for (unsigned int i = 0; i < GLPFX_CMAA2_IMAGES; i++)
        f->BindImageTexture( i, s->image[i][0], s->image[i][1], s->image[i][2] != 0, s->image[i][3], s->image[i][4],
                             s->image[i][5] );
    for (unsigned int i = 0; i < GLPFX_CMAA2_BUFFERS; i++)
    {
        if (s->buffer[i] && s->size[i] > 0)
            f->BindBufferRange( GLPFX_SHADER_STORAGE_BUFFER, i, s->buffer[i], (intptr_t)s->start[i],
                                (intptr_t)s->size[i] );
        else f->BindBufferBase( GLPFX_SHADER_STORAGE_BUFFER, i, s->buffer[i] );
    }
    f->BindBuffer( GLPFX_SHADER_STORAGE_BUFFER, s->storage );
    f->BindBuffer( GLPFX_DISPATCH_INDIRECT_BUFFER, s->indirect );
}

/* CMAA2 over its picture of width x height, in place, as vaCMAA2DX11.cpp
 * dispatches it: the edges, the arguments, the candidates, the arguments
 * again and the blends; texture unit 0 active. */
static void gl_postfx_cmaa2_run( const struct gl_postfx_funcs *f, struct gl_postfx *fx, int width, int height )
{
    for (unsigned int i = 0; i < GLPFX_CMAA2_BUFFERS; i++)
        f->BindBufferBase( GLPFX_SHADER_STORAGE_BUFFER, i, fx->cmaa2_buffers[i] );
    f->BindBuffer( GLPFX_DISPATCH_INDIRECT_BUFFER, fx->cmaa2_buffers[GLPFX_CMAA2_CONTROL] );
    f->BindImageTexture( 0, fx->cmaa2_edges, 0, 0, 0, GLPFX_READ_WRITE, GLPFX_R8UI );
    f->BindImageTexture( 1, fx->cmaa2_heads, 0, 0, 0, GLPFX_READ_WRITE, GLPFX_R32UI );
    f->BindImageTexture( 2, fx->cmaa2_color, 0, 0, 0, GLPFX_WRITE_ONLY, GLPFX_RGBA8 );
    f->BindTexture( GLPFX_TEXTURE_2D, fx->cmaa2_srgb );

    f->UseProgram( fx->cmaa2[GLPFX_CMAA2_EDGES] );
    f->Uniform1f( fx->cmaa2_threshold_loc, fx->aa_edge_threshold ? fx->aa_edge_threshold : 0.07f );
    /* Intel's LocalContrastAdaptationAmount, 0.15 with extra sharpness, 0.10 otherwise. */
    f->Uniform1f( fx->cmaa2_contrast_loc, fx->aa_sharpening ? 0.15f : 0.10f );
    f->Uniform1i( fx->cmaa2_color_loc, fx->aa_color_edges );
    f->DispatchCompute( (unsigned int)((width + 1) / 2 + 13) / 14, (unsigned int)((height + 1) / 2 + 13) / 14, 1 );
    f->MemoryBarrier( GLPFX_SHADER_STORAGE_BARRIER_BIT | GLPFX_SHADER_IMAGE_ACCESS_BARRIER_BIT );
    f->UseProgram( fx->cmaa2[GLPFX_CMAA2_ARGS] );
    f->DispatchCompute( 2, 1, 1 );
    f->MemoryBarrier( GLPFX_SHADER_STORAGE_BARRIER_BIT | GLPFX_COMMAND_BARRIER_BIT );
    f->UseProgram( fx->cmaa2[GLPFX_CMAA2_CANDIDATES] );
    /* Intel's SimpleShapeBlurinessAmount and the dampening of the blur
     * around many edges: CMAA2_EXTRA_SHARPNESS's 0.07 and 1.15 - n / 8,
     * otherwise 0.10 and 1.30 - n / 10. */
    f->Uniform1f( fx->cmaa2_blur_loc, fx->aa_sharpening ? 0.07f : 0.10f );
    f->Uniform1f( fx->cmaa2_dampen_base_loc, fx->aa_sharpening ? 1.15f : 1.30f );
    f->Uniform1f( fx->cmaa2_dampen_div_loc, fx->aa_sharpening ? 8.0f : 10.0f );
    /* Its blendZ dampening (c_dampeningEffect): 0.11 with extra sharpness,
     * 0.15 otherwise. */
    f->Uniform1f( fx->cmaa2_blend_dampen_loc, fx->aa_sharpening ? 0.11f : 0.15f );
    f->DispatchComputeIndirect( 0 );
    f->MemoryBarrier( GLPFX_SHADER_STORAGE_BARRIER_BIT | GLPFX_SHADER_IMAGE_ACCESS_BARRIER_BIT );
    f->UseProgram( fx->cmaa2[GLPFX_CMAA2_ARGS] );
    f->DispatchCompute( 1, 2, 1 );
    f->MemoryBarrier( GLPFX_SHADER_STORAGE_BARRIER_BIT | GLPFX_COMMAND_BARRIER_BIT );
    f->UseProgram( fx->cmaa2[GLPFX_CMAA2_APPLY] );
    f->DispatchComputeIndirect( 0 );
    /* For the copy back, EASU's or RCAS's reads, and the next frame's. */
    f->MemoryBarrier( GLPFX_ALL_BARRIER_BITS );
}

/* Whether the context of this GL_VERSION has fixed function's alpha test,
 * which in a compatibility context every fragment goes through, a shader's as
 * well. Games of Quake 2's engine (Kingpin, Anachronox) have it on when they
 * show a frame, for alpha above 0.666: what is drawn over the frame fainter
 * than that was left out of it, and with a comparison the other way round all
 * of a pass would be. A core context has none, and asking it would leave the
 * program an error it did not make; Mesa's string says which this is. */
static inline int gl_postfx_has_alpha_test( const unsigned char *version )
{
    return version && !strstr( (const char *)version, "(Core Profile)" );
}

struct gl_postfx_saved
{
    int read_fb, draw_fb, read_buffer, program, array, active, texture, sampler, unpack, viewport[4];
    int clip_origin, clip_depth;
    unsigned char mask[4];
    unsigned char blend, depth, stencil, cull, scissor, discard, srgb, logic, alpha;
};

static void gl_postfx_save( const struct gl_postfx_funcs *f, struct gl_postfx_saved *s )
{
    f->GetIntegerv( GLPFX_READ_FRAMEBUFFER_BINDING, &s->read_fb );
    f->GetIntegerv( GLPFX_DRAW_FRAMEBUFFER_BINDING, &s->draw_fb );
    f->GetIntegerv( GLPFX_CURRENT_PROGRAM, &s->program );
    f->GetIntegerv( GLPFX_VERTEX_ARRAY_BINDING, &s->array );
    f->GetIntegerv( GLPFX_ACTIVE_TEXTURE, &s->active );
    f->GetIntegerv( GLPFX_PIXEL_UNPACK_BUFFER_BINDING, &s->unpack );
    f->GetIntegerv( GLPFX_VIEWPORT, s->viewport );
    f->GetBooleanv( GLPFX_COLOR_WRITEMASK, s->mask );
    s->blend = f->IsEnabled( GLPFX_BLEND );
    s->depth = f->IsEnabled( GLPFX_DEPTH_TEST );
    s->stencil = f->IsEnabled( GLPFX_STENCIL_TEST );
    s->cull = f->IsEnabled( GLPFX_CULL_FACE );
    s->scissor = f->IsEnabled( GLPFX_SCISSOR_TEST );
    s->discard = f->IsEnabled( GLPFX_RASTERIZER_DISCARD );
    s->srgb = f->IsEnabled( GLPFX_FRAMEBUFFER_SRGB );
    s->logic = f->IsEnabled( GLPFX_COLOR_LOGIC_OP );
    s->alpha = f->GetString && gl_postfx_has_alpha_test( f->GetString( GLPFX_VERSION ) ) &&
               f->IsEnabled( GLPFX_ALPHA_TEST );
    f->ActiveTexture( GLPFX_TEXTURE0 );
    f->GetIntegerv( GLPFX_TEXTURE_BINDING_2D, &s->texture );
    s->sampler = 0;
    if (f->BindSampler) f->GetIntegerv( GLPFX_SAMPLER_BINDING, &s->sampler );
    /* The window's read buffer: the copy reads the back buffer, whatever the
     * program last read from. */
    f->BindFramebuffer( GLPFX_READ_FRAMEBUFFER, 0 );
    f->GetIntegerv( GLPFX_READ_BUFFER, &s->read_buffer );
    s->clip_origin = 0;
    if (f->ClipControl)
    {
        f->GetIntegerv( GLPFX_CLIP_ORIGIN, &s->clip_origin );
        if (!s->clip_origin) f->GetError();  /* a context without clip control: the query's error is ours */
        if (s->clip_origin == GLPFX_UPPER_LEFT) f->GetIntegerv( GLPFX_CLIP_DEPTH_MODE, &s->clip_depth );
    }
}

static void gl_postfx_set( const struct gl_postfx_funcs *f, unsigned int cap, unsigned char on )
{
    if (on) f->Enable( cap );
    else f->Disable( cap );
}

static void gl_postfx_restore( const struct gl_postfx_funcs *f, const struct gl_postfx_saved *s )
{
    if (s->clip_origin == GLPFX_UPPER_LEFT) f->ClipControl( GLPFX_UPPER_LEFT, s->clip_depth );
    f->BindFramebuffer( GLPFX_READ_FRAMEBUFFER, 0 );
    f->ReadBuffer( s->read_buffer );
    f->BindFramebuffer( GLPFX_READ_FRAMEBUFFER, s->read_fb );
    f->BindFramebuffer( GLPFX_DRAW_FRAMEBUFFER, s->draw_fb );
    if (f->BindSampler) f->BindSampler( 0, s->sampler );
    f->BindTexture( GLPFX_TEXTURE_2D, s->texture );
    f->ActiveTexture( s->active );
    f->BindBuffer( GLPFX_PIXEL_UNPACK_BUFFER, s->unpack );
    f->BindVertexArray( s->array );
    f->UseProgram( s->program );
    f->Viewport( s->viewport[0], s->viewport[1], s->viewport[2], s->viewport[3] );
    f->ColorMask( s->mask[0], s->mask[1], s->mask[2], s->mask[3] );
    gl_postfx_set( f, GLPFX_BLEND, s->blend );
    gl_postfx_set( f, GLPFX_DEPTH_TEST, s->depth );
    gl_postfx_set( f, GLPFX_STENCIL_TEST, s->stencil );
    gl_postfx_set( f, GLPFX_CULL_FACE, s->cull );
    gl_postfx_set( f, GLPFX_SCISSOR_TEST, s->scissor );
    gl_postfx_set( f, GLPFX_RASTERIZER_DISCARD, s->discard );
    gl_postfx_set( f, GLPFX_FRAMEBUFFER_SRGB, s->srgb );
    gl_postfx_set( f, GLPFX_COLOR_LOGIC_OP, s->logic );
    if (s->alpha) f->Enable( GLPFX_ALPHA_TEST );
}

/* Draws a pass from texture into framebuffer (0: the window). */
static void gl_postfx_pass( const struct gl_postfx_funcs *f, unsigned int program, unsigned int texture,
                            unsigned int framebuffer )
{
    f->BindFramebuffer( GLPFX_DRAW_FRAMEBUFFER, framebuffer );
    f->UseProgram( program );
    f->BindTexture( GLPFX_TEXTURE_2D, texture );
    f->DrawArrays( GLPFX_TRIANGLES, 0, 3 );
}

/* Draws a pass over a target of width x height. */
static void gl_postfx_pass_sized( const struct gl_postfx_funcs *f, unsigned int program, unsigned int texture,
                                  unsigned int framebuffer, int width, int height )
{
    f->Viewport( 0, 0, width, height );
    gl_postfx_pass( f, program, texture, framebuffer );
}

/* A picture of another size than the surface's, which EASU shows: the
 * bottom-left width x height of framebuffer (0 the surface's back buffer,
 * which has to hold all of it; another one is read from its first colour
 * attachment), over place_width x place_height of the surface from x, y, in
 * the surface's pixels from its bottom left. The place may reach past the
 * surface, which then shows its part of it; 0 x 0 is the whole surface. */
struct gl_postfx_picture
{
    unsigned int framebuffer;
    int width, height;
    int x, y, place_width, place_height;
};

/* The passes over the back buffer of a surface of width x height, the
 * program's context current: aa one of enum gl_postfx_aa, upscale nonzero for
 * EASU to enlarge shown (NULL or empty: the back buffer holds the frame at
 * the surface's size, as it does without EASU) with black beside its place,
 * rcas_strength FSR's (gl_postfx_rcas_strength), 0 for none. 1 when the
 * frame was processed, fx->aa its anti-aliasing, error then saying the first
 * time why CMAA2 gave way to FXAA; 0 when there was nothing to do or the
 * passes could not be built in this context, which error then says the first
 * time. */
static int gl_postfx_apply_scaled( const struct gl_postfx_funcs *f, struct gl_postfx *fx, int width, int height,
                                   const struct gl_postfx_picture *shown, int aa, int upscale, float rcas_strength,
                                   char *error, size_t error_size )
{
    int picture_width = width, picture_height = height;            /* of the picture */
    int x = 0, y = 0, place_width = width, place_height = height;  /* and its place */
    unsigned int framebuffer = 0;
    struct gl_postfx_saved saved;
    struct gl_postfx_compute_saved compute;
    int fxaa = aa == GL_POSTFX_AA_FXAA, cmaa2 = aa == GL_POSTFX_AA_CMAA2, rcas = rcas_strength > 0, easu;
    int read_buffer = 0;
    unsigned int picture;

    if (error_size) error[0] = 0;
    easu = upscale && shown && shown->width > 0 && shown->height > 0 &&
           (shown->framebuffer || (shown->width <= width && shown->height <= height));
    if (easu)
    {
        if (shown->place_width > 0 && shown->place_height > 0)
        {
            x = shown->x;
            y = shown->y;
            place_width = shown->place_width;
            place_height = shown->place_height;
        }
        /* EASU enlarges: a picture in the back buffer that is as large as its
         * place both ways is left as it is. */
        if (shown->framebuffer || shown->width < place_width || shown->height < place_height)
        {
            framebuffer = shown->framebuffer;
            picture_width = shown->width;
            picture_height = shown->height;
        }
        else
        {
            easu = x = y = 0;
            place_width = width;
            place_height = height;
        }
    }
    if ((!fxaa && !cmaa2 && !rcas && !easu) || fx->failed || width <= 0 || height <= 0) return 0;
    if (!gl_postfx_takes_calls( f->GetIntegerv )) return 0;  /* this frame only */
    gl_postfx_save( f, &saved );
    if (!gl_postfx_prepare( f, fx, error, error_size ))
    {
        fx->failed = 1;
        gl_postfx_restore( f, &saved );
        return 0;
    }
    /* CMAA2 where the context has what it needs, FXAA where it has not.
     * CMAA2's coordinates take 14 bits. */
    if (cmaa2 && !fx->cmaa2_failed && !gl_postfx_cmaa2_prepare( f, fx, error, error_size )) fx->cmaa2_failed = 1;
    if (cmaa2 && (fx->cmaa2_failed || picture_width >= 16384 || picture_height >= 16384)) cmaa2 = 0, fxaa = 1;
    fx->aa = cmaa2 ? GL_POSTFX_AA_CMAA2 : fxaa ? GL_POSTFX_AA_FXAA : GL_POSTFX_AA_OFF;

    f->BindBuffer( GLPFX_PIXEL_UNPACK_BUFFER, 0 );
    f->ActiveTexture( GLPFX_TEXTURE0 );
    if (f->BindSampler) f->BindSampler( 0, 0 );
    if (cmaa2)
    {
        gl_postfx_compute_save( f, &compute );
        gl_postfx_cmaa2_targets( f, fx, picture_width, picture_height );
    }
    else
    {
        int resized = fx->width != picture_width || fx->height != picture_height;

        fx->width = picture_width;
        fx->height = picture_height;
        gl_postfx_target( f, &fx->scene, &fx->scene_fb, picture_width, picture_height, resized );
    }
    if (fxaa && (rcas || easu))
    {
        gl_postfx_target( f, &fx->mid, &fx->mid_fb, picture_width, picture_height,
                          fx->mid_width != picture_width || fx->mid_height != picture_height );
        fx->mid_width = picture_width;
        fx->mid_height = picture_height;
    }
    if (easu && rcas)
    {
        gl_postfx_target( f, &fx->up, &fx->up_fb, width, height, fx->up_width != width || fx->up_height != height );
        fx->up_width = width;
        fx->up_height = height;
    }
    f->BindVertexArray( fx->array );
    if (saved.clip_origin == GLPFX_UPPER_LEFT) f->ClipControl( GLPFX_LOWER_LEFT, saved.clip_depth );
    f->Disable( GLPFX_BLEND );
    f->Disable( GLPFX_DEPTH_TEST );
    f->Disable( GLPFX_STENCIL_TEST );
    f->Disable( GLPFX_CULL_FACE );
    f->Disable( GLPFX_SCISSOR_TEST );
    f->Disable( GLPFX_RASTERIZER_DISCARD );
    f->Disable( GLPFX_FRAMEBUFFER_SRGB );
    f->Disable( GLPFX_COLOR_LOGIC_OP );
    if (saved.alpha) f->Disable( GLPFX_ALPHA_TEST );
    f->ColorMask( 1, 1, 1, 1 );

    /* The picture, as it is in the back buffer or its framebuffer, whose read
     * buffer is the program's to set. */
    f->BindFramebuffer( GLPFX_READ_FRAMEBUFFER, framebuffer );
    if (framebuffer) f->GetIntegerv( GLPFX_READ_BUFFER, &read_buffer );
    f->ReadBuffer( framebuffer ? GLPFX_COLOR_ATTACHMENT0 : GLPFX_BACK );
    f->BindFramebuffer( GLPFX_DRAW_FRAMEBUFFER, cmaa2 ? fx->cmaa2_fb : fx->scene_fb );
    f->BlitFramebuffer( 0, 0, picture_width, picture_height, 0, 0, picture_width, picture_height,
                        GLPFX_COLOR_BUFFER_BIT, GLPFX_NEAREST );
    if (framebuffer) f->ReadBuffer( read_buffer );
    picture = cmaa2 ? fx->cmaa2_color : fx->scene;

    if (cmaa2)
    {
        gl_postfx_cmaa2_run( f, fx, picture_width, picture_height );
        gl_postfx_compute_restore( f, &compute );
        /* Changed in place: copied back unless a pass follows. */
        if (!rcas && !easu)
        {
            f->BindFramebuffer( GLPFX_READ_FRAMEBUFFER, fx->cmaa2_fb );
            f->BindFramebuffer( GLPFX_DRAW_FRAMEBUFFER, 0 );
            f->BlitFramebuffer( 0, 0, picture_width, picture_height, 0, 0, picture_width, picture_height,
                                GLPFX_COLOR_BUFFER_BIT, GLPFX_NEAREST );
        }
    }
    if (fxaa)
    {
        f->UseProgram( fx->fxaa );
        f->Uniform2f( fx->fxaa_rcp, 1.0f / picture_width, 1.0f / picture_height );
        if (fx->fxaa_steps_loc >= 0)
        {
            float steps[12] = {0};
            int count = gl_postfx_fxaa_steps( fx->fxaa_preset, steps );

            f->Uniform1fv( fx->fxaa_steps_loc, count, steps );
            if (fx->fxaa_step_count_loc >= 0) f->Uniform1i( fx->fxaa_step_count_loc, count );
        }
        gl_postfx_pass_sized( f, fx->fxaa, picture, rcas || easu ? fx->mid_fb : 0, picture_width, picture_height );
        picture = fx->mid;
    }
    if (easu)
    {
        float scale_x = (float)picture_width / place_width, scale_y = (float)picture_height / place_height;

        f->UseProgram( fx->easu );
        f->Uniform2f( fx->easu_scale, scale_x, scale_y );
        f->Uniform2f( fx->easu_offset, 0.5f * scale_x - 0.5f, 0.5f * scale_y - 0.5f );
        f->Uniform2f( fx->easu_origin, x, y );
        f->Uniform2f( fx->easu_size, place_width, place_height );
        gl_postfx_pass_sized( f, fx->easu, picture, rcas ? fx->up_fb : 0, width, height );
        picture = fx->up;
    }
    if (rcas)
    {
        /* The part of the place that is on the surface. */
        int left = x > 0 ? x : 0, bottom = y > 0 ? y : 0;
        int right = x + place_width < width ? x + place_width : width;
        int top = y + place_height < height ? y + place_height : height;
        const int by_depth = fx->far_depth && gl_postfx_far_prepare( f, fx );
        int texture1 = 0, sampler1 = 0;

        f->UseProgram( by_depth ? fx->rcas_far : fx->rcas );
        f->Uniform1f( by_depth ? fx->far_sharpness : fx->rcas_sharpness, rcas_strength );
        f->Uniform2f( by_depth ? fx->far_origin : fx->rcas_origin, left, bottom );
        f->Uniform2f( by_depth ? fx->far_size : fx->rcas_size, right - left, top - bottom );
        if (by_depth)
        {
            const float spot[4] = { (float)(left - x) / place_width, (float)(bottom - y) / place_height,
                                    (float)(right - left) / place_width, (float)(top - bottom) / place_height };

            f->Uniform4fv( fx->far_depths_loc, 1, fx->far_depths );
            f->Uniform4fv( fx->far_spot, 1, spot );
            f->ActiveTexture( GLPFX_TEXTURE0 + 1 );
            f->GetIntegerv( GLPFX_TEXTURE_BINDING_2D, &texture1 );
            if (f->BindSampler)
            {
                f->GetIntegerv( GLPFX_SAMPLER_BINDING, &sampler1 );
                f->BindSampler( 1, 0 );
            }
            f->BindTexture( GLPFX_TEXTURE_2D, fx->far_depth );
            f->ActiveTexture( GLPFX_TEXTURE0 );
        }
        gl_postfx_pass_sized( f, by_depth ? fx->rcas_far : fx->rcas, picture, 0, width, height );
        if (by_depth)
        {
            f->ActiveTexture( GLPFX_TEXTURE0 + 1 );
            f->BindTexture( GLPFX_TEXTURE_2D, texture1 );
            if (f->BindSampler) f->BindSampler( 1, sampler1 );
            f->ActiveTexture( GLPFX_TEXTURE0 );
        }
    }
    fx->far_depth = 0;
    gl_postfx_restore( f, &saved );
    return 1;
}

/* A program's gamma ramp: 256 values of 0 to 1 each for red, green and blue,
 * four floats apart (win32u's get_float_gamma_ramp). */
static const char gl_postfx_gamma_source[] =
    "#version 130\n"
    "uniform sampler2D frame;\n"
    "uniform sampler2D ramp;\n"
    "in vec2 uv;\n"
    "out vec4 color;\n"
    "void main()\n"
    "{\n"
    "    ivec3 i = ivec3(texture(frame, uv).rgb * 255.0 + 0.5);\n"
    "    color = vec4(texelFetch(ramp, ivec2(i.r, 0), 0).r, texelFetch(ramp, ivec2(i.g, 0), 0).g,\n"
    "                 texelFetch(ramp, ivec2(i.b, 0), 0).b, 1.0);\n"
    "}\n";

/* The ramp over the back buffer of a surface of width x height, the context
 * that swaps it current: 1 when it was drawn or changes nothing, 0 when it
 * could not be, which error then says the first time. */
static inline int gl_postfx_gamma( const struct gl_postfx_funcs *f, struct gl_postfx *fx, int width, int height,
                                   const float ramp[256 * 4], char *error, size_t error_size )
{
    unsigned char bytes[256 * 4];
    struct gl_postfx_saved saved;
    int i, plain = 1, texture1 = 0, sampler1 = 0, made = 0;

    if (error_size) error[0] = 0;
    for (i = 0; i < 256 * 4; i++)
    {
        float value = i % 4 == 3 ? 1.0f : ramp[i];

        bytes[i] = value <= 0 ? 0 : value >= 1 ? 255 : (unsigned char)(value * 255.0f + 0.5f);
        if (i % 4 != 3 && bytes[i] != i / 4) plain = 0;
    }
    if (plain) return 1;
    if (fx->gamma_failed || width <= 0 || height <= 0 || !gl_postfx_takes_calls( f->GetIntegerv )) return 0;
    gl_postfx_save( f, &saved );
    f->ActiveTexture( GLPFX_TEXTURE0 + 1 );
    f->GetIntegerv( GLPFX_TEXTURE_BINDING_2D, &texture1 );
    if (f->BindSampler) f->GetIntegerv( GLPFX_SAMPLER_BINDING, &sampler1 );
    if (!fx->gamma || !f->IsProgram( fx->gamma ))
    {
        if (!(fx->gamma = gl_postfx_program( f, gl_postfx_gamma_source, error, error_size )))
        {
            fx->gamma_failed = 1;
            f->ActiveTexture( GLPFX_TEXTURE0 );
            gl_postfx_restore( f, &saved );
            return 0;
        }
        f->UseProgram( fx->gamma );
        f->Uniform1i( f->GetUniformLocation( fx->gamma, "frame" ), 0 );
        f->Uniform1i( f->GetUniformLocation( fx->gamma, "ramp" ), 1 );
    }
    if (!fx->gamma_array || !f->IsVertexArray( fx->gamma_array )) f->GenVertexArrays( 1, &fx->gamma_array );
    f->BindVertexArray( fx->gamma_array );
    f->BindBuffer( GLPFX_PIXEL_UNPACK_BUFFER, 0 );
    if (f->BindSampler) f->BindSampler( 1, 0 );
    if (!fx->gamma_ramp || !f->IsTexture( fx->gamma_ramp )) f->GenTextures( 1, &fx->gamma_ramp ), made = 1;
    f->BindTexture( GLPFX_TEXTURE_2D, fx->gamma_ramp );
    if (made || memcmp( fx->gamma_shown, bytes, sizeof(bytes) ))
    {
        f->TexImage2D( GLPFX_TEXTURE_2D, 0, GLPFX_RGBA8, 256, 1, 0, GLPFX_RGBA, GLPFX_UNSIGNED_BYTE, bytes );
        f->TexParameteri( GLPFX_TEXTURE_2D, GLPFX_TEXTURE_MIN_FILTER, GLPFX_NEAREST );
        f->TexParameteri( GLPFX_TEXTURE_2D, GLPFX_TEXTURE_MAG_FILTER, GLPFX_NEAREST );
        memcpy( fx->gamma_shown, bytes, sizeof(bytes) );
    }
    f->ActiveTexture( GLPFX_TEXTURE0 );
    if (f->BindSampler) f->BindSampler( 0, 0 );
    gl_postfx_target( f, &fx->gamma_scene, &fx->gamma_fb, width, height,
                      fx->gamma_width != width || fx->gamma_height != height );
    fx->gamma_width = width;
    fx->gamma_height = height;
    if (saved.clip_origin == GLPFX_UPPER_LEFT) f->ClipControl( GLPFX_LOWER_LEFT, saved.clip_depth );
    f->Disable( GLPFX_BLEND );
    f->Disable( GLPFX_DEPTH_TEST );
    f->Disable( GLPFX_STENCIL_TEST );
    f->Disable( GLPFX_CULL_FACE );
    f->Disable( GLPFX_SCISSOR_TEST );
    f->Disable( GLPFX_RASTERIZER_DISCARD );
    f->Disable( GLPFX_FRAMEBUFFER_SRGB );
    f->Disable( GLPFX_COLOR_LOGIC_OP );
    if (saved.alpha) f->Disable( GLPFX_ALPHA_TEST );
    f->ColorMask( 1, 1, 1, 1 );
    f->BindFramebuffer( GLPFX_READ_FRAMEBUFFER, 0 );
    f->ReadBuffer( GLPFX_BACK );
    f->BlitFramebuffer( 0, 0, width, height, 0, 0, width, height, GLPFX_COLOR_BUFFER_BIT, GLPFX_NEAREST );
    gl_postfx_pass_sized( f, fx->gamma, fx->gamma_scene, 0, width, height );
    f->ActiveTexture( GLPFX_TEXTURE0 + 1 );
    f->BindTexture( GLPFX_TEXTURE_2D, texture1 );
    if (f->BindSampler) f->BindSampler( 1, sampler1 );
    f->ActiveTexture( GLPFX_TEXTURE0 );  /* what gl_postfx_restore puts back is the first unit's */
    gl_postfx_restore( f, &saved );
    return 1;
}

/* Film grain, scanlines and the screen's edges over the back buffer of a surface of width x height:
 * tools/scanlines.glsl's finish, for the numbers of a struct scanlines
 * (scanlines.h), the window's lines counted from its top. 1 when it was drawn;
 * 0 when it could not be, which error then says the first time. */
static const char gl_postfx_grain_source[] =
    "#version 130\n"
    "uniform sampler2D frame;\n"
    "uniform float number[12];\n"  /* struct scanlines */
    "uniform float height;\n"
    "out vec4 color;\n"
    SCREEN_EDGE_GLSL
    "void main()\n"
    "{\n"
    "    ivec2 p = ivec2(gl_FragCoord.xy), at = ivec2(p.x, int(height) - 1 - p.y);\n"
    "    vec4 c = texelFetch(frame, p, 0);\n"
    "    uint n = (uint(at.x) + (uint(at.y) << 12u) + (uint(number[6]) << 22u)) * 747796405u + 2891336453u;\n"
    "    n = ((n >> ((n >> 28u) + 4u)) ^ n) * 277803737u; n ^= n >> 22u;\n"
    "    float l = dot(c.rgb, vec3(0.299, 0.587, 0.114)), off = (float(n >> 16u) - float(n & 0xffffu)) / 65535.0;\n"
    "    c.rgb = clamp(c.rgb + off * (number[4] * 4.0 * l * (1.0 - l) + number[5] * clamp(32.0 * min(l, 1.0 - l), 0.0, 1.0)), 0.0, 1.0);\n"
    "    if (number[0] >= 1.0)\n"
    "        c.rgb *= mix(number[1], number[2], min((0.5 - 0.5 * cos(6.28318530718 * mod(float(at.y), number[0]) / number[0])) / number[3], 1.0));\n"
    "    c.rgb *= screen_edge(vec4(number[8], number[9], number[10], number[11]), gl_FragCoord.xy);\n"
    "    color = c;\n"
    "}\n";

static inline int gl_postfx_grain( const struct gl_postfx_funcs *f, struct gl_postfx *fx, int width, int height,
                                   const struct scanlines *lines, char *error, size_t error_size )
{
    const float numbers[12] = { lines->period, lines->dark, lines->light, lines->top, lines->grain, lines->least,
                                lines->turn, 0.0f, lines->reach, lines->radius, lines->width, lines->height };
    struct gl_postfx_saved saved;

    if (error_size) error[0] = 0;
    if (fx->grain_failed || width <= 0 || height <= 0 || !gl_postfx_takes_calls( f->GetIntegerv )) return 0;
    gl_postfx_save( f, &saved );
    if (!fx->grain || !f->IsProgram( fx->grain ))
    {
        if (!(fx->grain = gl_postfx_program( f, gl_postfx_grain_source, error, error_size )))
        {
            fx->grain_failed = 1;
            gl_postfx_restore( f, &saved );
            return 0;
        }
        f->UseProgram( fx->grain );
        f->Uniform1i( f->GetUniformLocation( fx->grain, "frame" ), 0 );
        fx->grain_numbers = f->GetUniformLocation( fx->grain, "number" );
        fx->grain_height = f->GetUniformLocation( fx->grain, "height" );
    }
    if (!fx->grain_array || !f->IsVertexArray( fx->grain_array )) f->GenVertexArrays( 1, &fx->grain_array );
    f->BindVertexArray( fx->grain_array );
    f->BindBuffer( GLPFX_PIXEL_UNPACK_BUFFER, 0 );
    if (f->BindSampler) f->BindSampler( 0, 0 );
    gl_postfx_target( f, &fx->grain_scene, &fx->grain_fb, width, height,
                      fx->grain_scene_width != width || fx->grain_scene_height != height );
    fx->grain_scene_width = width;
    fx->grain_scene_height = height;
    if (saved.clip_origin == GLPFX_UPPER_LEFT) f->ClipControl( GLPFX_LOWER_LEFT, saved.clip_depth );
    f->Disable( GLPFX_BLEND );
    f->Disable( GLPFX_DEPTH_TEST );
    f->Disable( GLPFX_STENCIL_TEST );
    f->Disable( GLPFX_CULL_FACE );
    f->Disable( GLPFX_SCISSOR_TEST );
    f->Disable( GLPFX_RASTERIZER_DISCARD );
    f->Disable( GLPFX_FRAMEBUFFER_SRGB );
    f->Disable( GLPFX_COLOR_LOGIC_OP );
    if (saved.alpha) f->Disable( GLPFX_ALPHA_TEST );
    f->ColorMask( 1, 1, 1, 1 );
    f->BindFramebuffer( GLPFX_READ_FRAMEBUFFER, 0 );
    f->ReadBuffer( GLPFX_BACK );
    f->BlitFramebuffer( 0, 0, width, height, 0, 0, width, height, GLPFX_COLOR_BUFFER_BIT, GLPFX_NEAREST );
    f->UseProgram( fx->grain );
    f->Uniform1fv( fx->grain_numbers, 12, numbers );
    f->Uniform1f( fx->grain_height, height );
    gl_postfx_pass_sized( f, fx->grain, fx->grain_scene, 0, width, height );
    gl_postfx_restore( f, &saved );
    return 1;
}

/* The passes over the whole back buffer of a surface of width x height. */
static inline int gl_postfx_apply( const struct gl_postfx_funcs *f, struct gl_postfx *fx, int width, int height,
                                   int aa, float rcas_strength, char *error, size_t error_size )
{
    return gl_postfx_apply_scaled( f, fx, width, height, NULL, aa, 0, rcas_strength, error, error_size );
}

#endif
