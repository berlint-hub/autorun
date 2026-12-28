/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later. */
/*
 * Widescreen for an OpenGL program that only knows 4:3 (widescreen=1 in its
 * settings, runtime.c): it goes on drawing its 4:3 picture, which is stretched
 * over the screen, and what it draws into it is narrowed by as much, so that
 * it has its shape on the screen and there is room for more at the sides.
 *
 * How:
 * - Everything the fixed pipeline draws goes through the projection matrix.
 *   Whatever the program loads there gets 1/k in front of it, k being how much
 *   wider the picture is shown than it was drawn (4/3 for 4:3 on 16:9): the
 *   world is seen 4/3 as wide with the same height, and a menu or a status bar
 *   drawn with glOrtho is in the middle in its own shape. glFrustum, glOrtho
 *   and glMultMatrix need nothing: they multiply onto what was loaded. Asked
 *   for the matrix, the program is told its own.
 * - A viewport smaller than the picture (a character in a menu) moves towards
 *   the middle with what is drawn round it. It keeps its width in pixels, as
 *   the matrix narrows what is in it. A scissor box is narrowed, but an edge
 *   of it on the picture's edge stays there.
 * - A plain rectangle in 2D from edge to edge (a fade, a letterbox bar) goes
 *   on to the screen's edges: a vertex on the edge of glOrtho's range is moved
 *   there, unless the primitive has texture coordinates. A picture keeps its
 *   shape, and the sides, which nothing may draw over, start black each frame.
 *
 * What it cannot do: the program still leaves out what it thinks is out of
 * sight at the sides (Quake II's engine: +set r_nocull 1), and one that hands
 * its matrices to shaders of its own is only stretched.
 *
 * opengl32's unix_wgl.c puts gl_wide_* in the function table of a program set
 * to it, so nobody else's calls pay for it. The includer defines
 *   GL_WIDE_STATE()  the current context's struct gl_wide, or NULL
 *   GL_WIDE_CALL( f )  the driver's own gl##f
 * before it, or GL_WIDE_ARITHMETIC_ONLY for the first part alone.
 */
#ifndef WINE_NX_GL_WIDESCREEN_H
#define WINE_NX_GL_WIDESCREEN_H

#include <string.h>

/* How much wider than drawn a picture of width x height is over shown_width x
 * shown_height; 0 when it is not, or not a picture to widen. */
static inline float gl_wide_factor( int width, int height, int shown_width, int shown_height )
{
    float k;

    if (width < 320 || height < 200 || shown_width <= 0 || shown_height <= 0) return 0.0f;
    k = (float)shown_width * height / ((float)shown_height * width);
    return k > 1.02f && k < 2.5f ? k : 0.0f;
}

static inline int gl_wide_round( double v )
{
    return (int)(v >= 0.0 ? v + 0.5 : v - 0.5);
}

/* A viewport of the program's in a picture of width. */
static inline void gl_wide_viewport( float k, int width, int *x, int *w )
{
    double middle = *x + *w / 2.0;

    if (!(k > 0.0f) || *w <= 0) return;
    *x = gl_wide_round( width / 2.0 + (middle - width / 2.0) / k - *w / 2.0 );
}

/* A scissor box likewise. */
static inline void gl_wide_scissor( float k, int width, int *x, int *w )
{
    long long right = (long long)*x + *w;

    if (!(k > 0.0f) || *w < 0) return;
    if (right < width) right = gl_wide_round( width / 2.0 + (right - width / 2.0) / k );
    if (*x > 0) *x = gl_wide_round( width / 2.0 + (*x - width / 2.0) / k );
    *w = right > *x ? (int)(right - *x) : 0;
}

/* The columns at each side that 2D does not reach. */
static inline int gl_wide_side( float k, int width )
{
    return k > 0.0f ? gl_wide_round( width / 2.0 - width / 2.0 / k ) : 0;
}

/* What it knows of a context. */
struct gl_wide
{
    float k;            /* in the projection matrix now; 0 none */
    int width;          /* of the picture */
    int mode_known;     /* whether projection says what glMatrixMode is */
    int projection;
    int ortho;          /* the projection is a glOrtho from left to right */
    double left, right;
    int plain;          /* in a glBegin of one, without texture coordinates so far */
};

#endif /* WINE_NX_GL_WIDESCREEN_H */

#if !defined(GL_WIDE_ARITHMETIC_ONLY) && !defined(WINE_NX_GL_WIDESCREEN_HOOKS)
#define WINE_NX_GL_WIDESCREEN_HOOKS

static int gl_wide_projection( struct gl_wide *wide )
{
    GLint mode = 0;

    if (!wide || !(wide->k > 0.0f)) return 0;
    if (!wide->mode_known)
    {
        GL_WIDE_CALL( GetIntegerv )( GL_MATRIX_MODE, &mode );
        wide->projection = mode == GL_PROJECTION;
        wide->mode_known = 1;
    }
    return wide->projection;
}

/* The matrix of the program's in effect with k instead of what is in it now:
 * for a program that loaded it before, or draws to a framebuffer of its own.
 * Asks the driver, and is only for when k changes. */
static void gl_wide_set( struct gl_wide *wide, float k, int width )
{
    float by = (wide->k > 0.0f ? wide->k : 1.0f) / (k > 0.0f ? k : 1.0f);
    GLfloat m[16];
    GLint mode = GL_MODELVIEW;
    int i;

    wide->width = width;
    if (wide->k == k) return;
    GL_WIDE_CALL( GetIntegerv )( GL_MATRIX_MODE, &mode );
    GL_WIDE_CALL( GetFloatv )( GL_PROJECTION_MATRIX, m );
    for (i = 0; i < 16; i += 4) m[i] *= by;
    GL_WIDE_CALL( MatrixMode )( GL_PROJECTION );
    GL_WIDE_CALL( LoadMatrixf )( m );
    GL_WIDE_CALL( MatrixMode )( mode );
    wide->k = k;
    wide->projection = mode == GL_PROJECTION;
    wide->mode_known = 1;
}

/* The sides of a new frame, black: 2D alone leaves there what the buffer had.
 * The attribute stack, as asking the driver would wait for its thread. */
static void gl_wide_clear_sides( const struct gl_wide *wide, int real_width, int real_height )
{
    const int side = wide->width > 0 ? (gl_wide_side( wide->k, wide->width ) * real_width + wide->width - 1) / wide->width : 0;

    if (side <= 0) return;
    GL_WIDE_CALL( PushAttrib )( GL_COLOR_BUFFER_BIT | GL_SCISSOR_BIT );
    GL_WIDE_CALL( ColorMask )( GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE );
    GL_WIDE_CALL( ClearColor )( 0.0f, 0.0f, 0.0f, 1.0f );
    GL_WIDE_CALL( Enable )( GL_SCISSOR_TEST );
    GL_WIDE_CALL( Scissor )( 0, 0, side, real_height );
    GL_WIDE_CALL( Clear )( GL_COLOR_BUFFER_BIT );
    GL_WIDE_CALL( Scissor )( real_width - side, 0, side, real_height );
    GL_WIDE_CALL( Clear )( GL_COLOR_BUFFER_BIT );
    GL_WIDE_CALL( PopAttrib )();
}

static void gl_wide_MatrixMode( GLenum mode )
{
    struct gl_wide *wide = GL_WIDE_STATE();

    GL_WIDE_CALL( MatrixMode )( mode );
    if (!wide) return;
    wide->projection = mode == GL_PROJECTION;
    wide->mode_known = 1;
}

static void gl_wide_PopAttrib(void)
{
    struct gl_wide *wide = GL_WIDE_STATE();

    GL_WIDE_CALL( PopAttrib )();
    if (wide) wide->mode_known = 0;
}

static void gl_wide_LoadIdentity(void)
{
    struct gl_wide *wide = GL_WIDE_STATE();

    if (gl_wide_projection( wide ))
    {
        const GLfloat m[16] = { 1.0f / wide->k, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  0, 0, 0, 1 };

        wide->ortho = 0;
        GL_WIDE_CALL( LoadMatrixf )( m );
    }
    else GL_WIDE_CALL( LoadIdentity )();
}

#define GL_WIDE_LOAD( name, type, step ) \
static void gl_wide_ ## name( const type *m ) \
{ \
    struct gl_wide *wide = GL_WIDE_STATE(); \
    type own[16]; \
    int i; \
\
    if (gl_wide_projection( wide )) \
    { \
        wide->ortho = 0; \
        memcpy( own, m, sizeof(own) ); \
        for (i = 0; i < 4; i++) own[i * step] /= wide->k; \
        m = own; \
    } \
    GL_WIDE_CALL( name )( m ); \
}
GL_WIDE_LOAD( LoadMatrixf, GLfloat, 4 )
GL_WIDE_LOAD( LoadMatrixd, GLdouble, 4 )
GL_WIDE_LOAD( LoadTransposeMatrixf, GLfloat, 1 )
GL_WIDE_LOAD( LoadTransposeMatrixd, GLdouble, 1 )
#undef GL_WIDE_LOAD

/* What the program loaded is what it is told. */
#define GL_WIDE_GET( name, type ) \
static void gl_wide_ ## name( GLenum pname, type *data ) \
{ \
    struct gl_wide *wide = GL_WIDE_STATE(); \
    int i, step = pname == GL_PROJECTION_MATRIX ? 4 : pname == GL_TRANSPOSE_PROJECTION_MATRIX ? 1 : 0; \
\
    GL_WIDE_CALL( name )( pname, data ); \
    if (step && wide && wide->k > 0.0f) for (i = 0; i < 4; i++) data[i * step] *= wide->k; \
}
GL_WIDE_GET( GetFloatv, GLfloat )
GL_WIDE_GET( GetDoublev, GLdouble )
#undef GL_WIDE_GET

static void gl_wide_Ortho( GLdouble left, GLdouble right, GLdouble bottom, GLdouble top, GLdouble z_near, GLdouble z_far )
{
    struct gl_wide *wide = GL_WIDE_STATE();

    GL_WIDE_CALL( Ortho )( left, right, bottom, top, z_near, z_far );
    if (!gl_wide_projection( wide )) return;
    wide->ortho = left < right;
    wide->left = left;
    wide->right = right;
}

static void gl_wide_Frustum( GLdouble left, GLdouble right, GLdouble bottom, GLdouble top, GLdouble z_near, GLdouble z_far )
{
    struct gl_wide *wide = GL_WIDE_STATE();

    GL_WIDE_CALL( Frustum )( left, right, bottom, top, z_near, z_far );
    if (gl_wide_projection( wide )) wide->ortho = 0;
}

static void gl_wide_PopMatrix(void)
{
    struct gl_wide *wide = GL_WIDE_STATE();

    GL_WIDE_CALL( PopMatrix )();
    if (gl_wide_projection( wide )) wide->ortho = 0;
}

static void gl_wide_Begin( GLenum mode )
{
    struct gl_wide *wide = GL_WIDE_STATE();

    if (wide) wide->plain = wide->ortho && wide->k > 0.0f && mode >= GL_TRIANGLES;
    GL_WIDE_CALL( Begin )( mode );
}

static void gl_wide_End(void)
{
    struct gl_wide *wide = GL_WIDE_STATE();

    if (wide) wide->plain = 0;
    GL_WIDE_CALL( End )();
}

static inline double gl_wide_x( double x )
{
    const struct gl_wide *wide = GL_WIDE_STATE();
    double more;

    if (!wide || !wide->plain) return x;
    more = (wide->right - wide->left) * (wide->k - 1.0) / 2.0;
    if (x <= wide->left) return x - more;
    if (x >= wide->right) return x + more;
    return x;
}

static void gl_wide_Vertex2f( GLfloat x, GLfloat y ) { GL_WIDE_CALL( Vertex2f )( gl_wide_x( x ), y ); }
static void gl_wide_Vertex2d( GLdouble x, GLdouble y ) { GL_WIDE_CALL( Vertex2d )( gl_wide_x( x ), y ); }
static void gl_wide_Vertex2i( GLint x, GLint y ) { GL_WIDE_CALL( Vertex2f )( gl_wide_x( x ), y ); }
static void gl_wide_Vertex2fv( const GLfloat *v ) { GL_WIDE_CALL( Vertex2f )( gl_wide_x( v[0] ), v[1] ); }

static inline void gl_wide_textured(void)
{
    struct gl_wide *wide = GL_WIDE_STATE();
    if (wide) wide->plain = 0;
}

static void gl_wide_TexCoord2f( GLfloat s, GLfloat t ) { gl_wide_textured(); GL_WIDE_CALL( TexCoord2f )( s, t ); }
static void gl_wide_TexCoord2d( GLdouble s, GLdouble t ) { gl_wide_textured(); GL_WIDE_CALL( TexCoord2d )( s, t ); }
static void gl_wide_TexCoord2i( GLint s, GLint t ) { gl_wide_textured(); GL_WIDE_CALL( TexCoord2i )( s, t ); }
static void gl_wide_TexCoord2fv( const GLfloat *v ) { gl_wide_textured(); GL_WIDE_CALL( TexCoord2fv )( v ); }

/* The ones that take a driver's place in a program's table. */
#define GL_WIDE_HOOKS( X ) \
    X( MatrixMode ) X( PopAttrib ) X( LoadIdentity ) X( LoadMatrixf ) X( LoadMatrixd ) \
    X( LoadTransposeMatrixf ) X( LoadTransposeMatrixd ) X( GetFloatv ) X( GetDoublev ) \
    X( Ortho ) X( Frustum ) X( PopMatrix ) X( Begin ) X( End ) \
    X( Vertex2f ) X( Vertex2d ) X( Vertex2i ) X( Vertex2fv ) \
    X( TexCoord2f ) X( TexCoord2d ) X( TexCoord2i ) X( TexCoord2fv )

#endif
