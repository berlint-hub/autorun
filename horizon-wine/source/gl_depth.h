/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 *
 * How near what an OpenGL frame shows is, written into the frame itself for
 * Vulkan's frame generation (framegen.c), which gets nvc0's pictures and
 * nothing else of it.
 *
 * Each four by four pixels hold one value of sixteen bits, the lowest bit of
 * each one's blue: a change nobody sees, and one a surface without alpha can
 * take. It is the square root of 1 - depth, as that is where small numbers
 * matter. The first bit is the top left pixel's, the rows from the top on.
 * tools/framegen/nearness.comp reads them back.
 */
#ifndef WINE_NX_GL_DEPTH_H
#define WINE_NX_GL_DEPTH_H

#include "gl_postfx.h"

#define GLDEPTH_DITHER                  0x0BD0
#define GLDEPTH_LOGIC_OP_MODE           0x0BF0
#define GLDEPTH_AND                     0x1501
#define GLDEPTH_OR                      0x1507
#define GLDEPTH_DEPTH_BUFFER_BIT        0x00000100
#define GLDEPTH_DEPTH_ATTACHMENT        0x8D00
#define GLDEPTH_DEPTH_STENCIL_ATTACHMENT 0x821A
#define GLDEPTH_DEPTH_COMPONENT         0x1902
#define GLDEPTH_DEPTH_STENCIL           0x84F9
#define GLDEPTH_FLOAT                   0x1406
#define GLDEPTH_UNSIGNED_INT_24_8       0x84FA
#define GLDEPTH_FLOAT_32_UNSIGNED_INT_24_8_REV 0x8DAD
#define GLDEPTH_TEXTURE_COMPARE_MODE    0x884C

/* A blit takes depth to the same format alone: tried until one is taken. */
static const struct { int internal; unsigned int format, type, attachment; } gl_depth_formats[] =
{
    { 0x88F0 /* DEPTH24_STENCIL8 */, GLDEPTH_DEPTH_STENCIL, GLDEPTH_UNSIGNED_INT_24_8, GLDEPTH_DEPTH_STENCIL_ATTACHMENT },
    { 0x81A6 /* DEPTH_COMPONENT24 */, GLDEPTH_DEPTH_COMPONENT, GLPFX_UNSIGNED_INT, GLDEPTH_DEPTH_ATTACHMENT },
    { 0x8CAC /* DEPTH_COMPONENT32F */, GLDEPTH_DEPTH_COMPONENT, GLDEPTH_FLOAT, GLDEPTH_DEPTH_ATTACHMENT },
    { 0x81A7 /* DEPTH_COMPONENT32 */, GLDEPTH_DEPTH_COMPONENT, GLPFX_UNSIGNED_INT, GLDEPTH_DEPTH_ATTACHMENT },
    { 0x81A5 /* DEPTH_COMPONENT16 */, GLDEPTH_DEPTH_COMPONENT, GLPFX_UNSIGNED_INT, GLDEPTH_DEPTH_ATTACHMENT },
    { 0x8CAD /* DEPTH32F_STENCIL8 */, GLDEPTH_DEPTH_STENCIL, GLDEPTH_FLOAT_32_UNSIGNED_INT_24_8_REV,
      GLDEPTH_DEPTH_STENCIL_ATTACHMENT },
};
#define GLDEPTH_FORMATS ((int)(sizeof(gl_depth_formats) / sizeof(gl_depth_formats[0])))

/* The program's own names for it, in one context. */
struct gl_depth
{
    unsigned int program, array, texture, framebuffer;
    int place_loc, size_loc, clear_loc;
    int width, height, format;
    int found;          /* format is the one */
    int failed;         /* for good, in this context */
    unsigned int own;   /* the program's framebuffer it was copied from last, 0 for the window */
};

/* A framebuffer of the program's own its world is in, not the window's. */
struct gl_depth_own { unsigned int framebuffer; int width, height; };

static const char gl_depth_fragment[] =
    "#version 130\n"
    "uniform sampler2D depth;\n"
    "uniform vec2 size[2];\n"       /* the frame's; and of the picture's place in it */
    "uniform vec2 place;\n"         /* where that is, from the frame's bottom left */
    "uniform float clear;\n"
    "out vec4 color;\n"
    "void main()\n"
    "{\n"
    "    if (clear > 0.5) { color = vec4(254.0 / 255.0); return; }\n"
    "    ivec2 at = ivec2(gl_FragCoord.xy); at.y = int(size[0].y) - 1 - at.y;\n"
    "    vec2 middle = vec2(at / 4 * 4) + 2.0; middle.y = size[0].y - middle.y;\n"
    "    vec2 part = (middle - place) / size[1];\n"
    "    int its = 0;\n"
    "    if (all(greaterThanEqual(part, vec2(0.0))) && all(lessThan(part, vec2(1.0))))\n"
    "        its = int(sqrt(clamp(1.0 - texelFetch(depth, ivec2(part * vec2(textureSize(depth, 0))), 0).r, 0.0, 1.0)) * 65535.0 + 0.5);\n"
    "    color = vec4(float((its >> ((at.y & 3) * 4 + (at.x & 3))) & 1) / 255.0);\n"
    "}\n";

static int gl_depth_prepare( const struct gl_postfx_funcs *f, struct gl_depth *d, int width, int height, char *error,
                             size_t size )
{
    int fresh = 0;

    if (!d->program || !f->IsProgram( d->program ))
    {
        if (!(d->program = gl_postfx_program( f, gl_depth_fragment, error, size ))) return 0;
        f->UseProgram( d->program );
        f->Uniform1i( f->GetUniformLocation( d->program, "depth" ), 0 );
        d->place_loc = f->GetUniformLocation( d->program, "place" );
        d->size_loc = f->GetUniformLocation( d->program, "size" );
        d->clear_loc = f->GetUniformLocation( d->program, "clear" );
    }
    if (!d->array || !f->IsVertexArray( d->array )) f->GenVertexArrays( 1, &d->array );
    f->BindVertexArray( d->array );
    if (!d->texture || !f->IsTexture( d->texture )) f->GenTextures( 1, &d->texture ), fresh = 1;
    if (!d->framebuffer || !f->IsFramebuffer( d->framebuffer )) f->GenFramebuffers( 1, &d->framebuffer ), fresh = 1;
    f->BindTexture( GLPFX_TEXTURE_2D, d->texture );
    f->BindFramebuffer( GLPFX_DRAW_FRAMEBUFFER, d->framebuffer );
    if (fresh || d->width != width || d->height != height)
    {
        d->width = width;
        d->height = height;
        gl_postfx_filter( f, GLPFX_NEAREST );
        f->TexParameteri( GLPFX_TEXTURE_2D, GLDEPTH_TEXTURE_COMPARE_MODE, 0 );
        f->TexImage2D( GLPFX_TEXTURE_2D, 0, gl_depth_formats[d->format].internal, width, height, 0,
                       gl_depth_formats[d->format].format, gl_depth_formats[d->format].type, NULL );
        f->FramebufferTexture2D( GLPFX_DRAW_FRAMEBUFFER, gl_depth_formats[d->format].attachment, GLPFX_TEXTURE_2D,
                                 d->texture, 0 );
        /* It has no colour to draw. */
        if (fresh) f->DrawBuffer( 0 );
    }
    return 1;
}

/* The depth of from_width x from_height in a framebuffer, one the program's
 * world is in aside of the window's or not, into d's texture of width x height:
 * 0 if it cannot be had. What is bound then is the caller's to put back. */
static int gl_depth_copy( const struct gl_postfx_funcs *f, struct gl_depth *d, unsigned int from, int aside, int from_width,
                          int from_height, int width, int height, char *error, size_t error_size )
{
    int done = 0;

    if (d->own != (aside ? from : 0))
    {
        /* Its depth may be of another format, which is looked for again. */
        if (d->framebuffer && f->IsFramebuffer( d->framebuffer ))
        {
            f->BindFramebuffer( GLPFX_DRAW_FRAMEBUFFER, d->framebuffer );
            f->FramebufferTexture2D( GLPFX_DRAW_FRAMEBUFFER, gl_depth_formats[d->format].attachment, GLPFX_TEXTURE_2D, 0, 0 );
        }
        d->own = aside ? from : 0;
        d->format = d->found = d->width = 0;
    }
    f->BindFramebuffer( GLPFX_READ_FRAMEBUFFER, from );
    while (!done && !d->failed)
    {
        if (!d->found) for (int i = 0; i < 8 && f->GetError(); i++) {}
        if (!gl_depth_prepare( f, d, width, height, error, error_size ))
        {
            d->failed = 1;
            break;
        }
        f->BlitFramebuffer( 0, 0, from_width, from_height, 0, 0, d->width, d->height, GLDEPTH_DEPTH_BUFFER_BIT, GLPFX_NEAREST );
        if (d->found || !f->GetError()) done = d->found = 1;
        else if (++d->format < GLDEPTH_FORMATS)
        {
            /* The last one's attachment may be another. */
            f->FramebufferTexture2D( GLPFX_DRAW_FRAMEBUFFER, gl_depth_formats[d->format - 1].attachment, GLPFX_TEXTURE_2D, 0, 0 );
            d->width = 0;
        }
        else
        {
            d->failed = 1;
            if (error_size) snprintf( error, error_size, "the window's depth cannot be copied" );
        }
    }
    return done;
}

/* Into the finished frame of width x height in the back buffer, the program's
 * context current. shown is the picture in it where that was made larger from
 * another place (gl_postfx_picture), NULL or empty for all of the frame; own
 * is where that picture's depth is instead, NULL or 0 for where it is itself. 1
 * when it is there; 0 when it cannot be had, which error says the first time. */
static int gl_depth_write( const struct gl_postfx_funcs *f, struct gl_depth *d, int width, int height,
                           const struct gl_postfx_picture *shown, const struct gl_depth_own *own, char *error, size_t error_size )
{
    const int aside = own && own->framebuffer;
    const int other = shown && shown->width > 0 && shown->height > 0;
    const int from_width = aside ? own->width : other ? shown->width : width;
    const int from_height = aside ? own->height : other ? shown->height : height;
    const int placed = other && shown->place_width > 0 && shown->place_height > 0;
    const unsigned int from = aside ? own->framebuffer : other ? shown->framebuffer : 0;
    const float sizes[4] = { (float)width, (float)height, (float)(placed ? shown->place_width : width),
                             (float)(placed ? shown->place_height : height) };
    struct gl_postfx_saved saved;
    unsigned char dither;
    int mode, done = 0;

    if (error_size) error[0] = 0;
    if (d->failed || !f->LogicOp || !f->Uniform2fv || !f->DrawBuffer || width < 64 || height < 64) return 0;
    gl_postfx_save( f, &saved );
    f->GetIntegerv( GLDEPTH_LOGIC_OP_MODE, &mode );
    dither = f->IsEnabled( GLDEPTH_DITHER );
    if (saved.clip_origin == GLPFX_UPPER_LEFT) f->ClipControl( GLPFX_LOWER_LEFT, saved.clip_depth );
    if (f->BindSampler) f->BindSampler( 0, 0 );
    f->BindBuffer( GLPFX_PIXEL_UNPACK_BUFFER, 0 );
    f->Disable( GLPFX_SCISSOR_TEST );
    done = gl_depth_copy( f, d, from, aside, from_width, from_height, (width + 3) / 4, (height + 3) / 4, error, error_size );
    if (done)
    {
        f->BindFramebuffer( GLPFX_DRAW_FRAMEBUFFER, 0 );
        f->Viewport( 0, 0, width, height );
        f->ColorMask( 0, 0, 1, 0 );
        f->Disable( GLPFX_BLEND );
        f->Disable( GLPFX_DEPTH_TEST );
        f->Disable( GLPFX_STENCIL_TEST );
        f->Disable( GLPFX_CULL_FACE );
        f->Disable( GLPFX_RASTERIZER_DISCARD );
        f->Disable( GLPFX_FRAMEBUFFER_SRGB );
        f->Disable( GLDEPTH_DITHER );
        if (saved.alpha) f->Disable( GLPFX_ALPHA_TEST );
        f->Enable( GLPFX_COLOR_LOGIC_OP );
        f->UseProgram( d->program );
        f->Uniform2fv( d->size_loc, 2, sizes );
        f->Uniform2f( d->place_loc, placed ? (float)shown->x : 0.0f, placed ? (float)shown->y : 0.0f );
        f->Uniform1f( d->clear_loc, 1.0f );
        f->LogicOp( GLDEPTH_AND );
        f->DrawArrays( GLPFX_TRIANGLES, 0, 3 );
        f->Uniform1f( d->clear_loc, 0.0f );
        f->LogicOp( GLDEPTH_OR );
        f->DrawArrays( GLPFX_TRIANGLES, 0, 3 );
    }
    f->LogicOp( mode );
    gl_postfx_set( f, GLDEPTH_DITHER, dither );
    gl_postfx_restore( f, &saved );
    return done;
}

/* The depth of the picture that is about to be shown, in half its size, in d's
 * texture: for sharpening by it (gl_postfx.h). shown and own are as for
 * gl_depth_write. */
static int gl_depth_take( const struct gl_postfx_funcs *f, struct gl_depth *d, int width, int height,
                          const struct gl_postfx_picture *shown, const struct gl_depth_own *own, char *error, size_t error_size )
{
    const int aside = own && own->framebuffer, other = shown && shown->width > 0 && shown->height > 0;
    const int from_width = aside ? own->width : other ? shown->width : width;
    const int from_height = aside ? own->height : other ? shown->height : height;
    struct gl_postfx_saved saved;
    int done;

    if (error_size) error[0] = 0;
    if (d->failed || !f->DrawBuffer || from_width < 64 || from_height < 64) return 0;
    gl_postfx_save( f, &saved );
    if (f->BindSampler) f->BindSampler( 0, 0 );
    f->BindBuffer( GLPFX_PIXEL_UNPACK_BUFFER, 0 );
    f->Disable( GLPFX_SCISSOR_TEST );
    done = gl_depth_copy( f, d, aside ? own->framebuffer : other ? shown->framebuffer : 0, aside, from_width, from_height,
                          from_width / 2, from_height / 2, error, error_size );
    gl_postfx_restore( f, &saved );
    return done;
}

#endif
