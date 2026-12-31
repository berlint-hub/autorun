/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later. */
/*
 * Where an OpenGL program's 3D ends in a frame, and what it was seen through,
 * for ambient occlusion (gl_ao.h): it goes over the world before the program
 * draws its status bar, texts and menus over that.
 *
 * A program of the fixed pipeline's says so itself. It draws its world with a
 * perspective in the projection matrix and what lies flat on the screen
 * without one, one after the other: when the first gives way to the second,
 * the world is finished. So it is when a view follows that is much smaller, as
 * of a face or a weapon in the status bar. The matrix also says exactly how
 * wide the view is and what the depth buffer's values mean, and glDepthRange
 * which part of them: the one its world was drawn with. A program that gives
 * the world one part and what lies over it others, as Warcraft III, may say the
 * next one's before its matrix, with the viewport.
 *
 * That may be a framebuffer of the program's own, which it copies into the
 * window at the end, as RealRTCW's does for its gamma. It is told apart from a
 * shadow's or a mirror's by being as wide as the window.
 *
 * Followed are the calls that change that matrix, a few of a frame's. Nothing
 * is asked of the driver, which Mesa's GL thread would have to be waited for.
 *
 * opengl32's unix_wgl.c puts gl_scene_* in the function table of a program
 * that has ambient occlusion on. The includer defines
 *   GL_SCENE_STATE()    the current context's struct gl_scene, or NULL
 *   GL_SCENE_CALL( f )  the function that was there, gl##f
 *   GL_SCENE_OVER()     what is to be done when a scene is finished
 * before it, or GL_SCENE_STATE_ONLY for the first part alone.
 */
#ifndef WINE_NX_GL_SCENE_H
#define WINE_NX_GL_SCENE_H

#include <math.h>
#include <string.h>

#define GL_SCENE_STACK  4       /* of projection matrices put aside; programs have one or two */

struct gl_scene
{
    float now[16];              /* the projection matrix, in columns */
    float stack[GL_SCENE_STACK][16];
    int depth;                  /* matrices put aside */
    int lost;                   /* now is not known */
    int mode_known, projection; /* whether projection says what glMatrixMode is */
    int listing;                /* a display list is being made */
    float given[2];             /* glDepthRange */
    float range[2];             /* and what it was for the perspective in effect */
    int more, before;           /* perspectives that came once the frame's world was dealt with, and the last frame's */
    int on;                     /* a perspective is in effect: */
    float seen[16];             /* this one, */
    int view[4];                /* and the program's viewport with it */
    int waits;                  /* another one was loaded, */
    float next[16];             /* this, whose viewport is still to come, */
    int ready;                  /* or is there */
    int moved;                  /* there was a glViewport since the matrix last changed */
    int port[4];
    int done;                   /* this frame's world is finished and was dealt with */
    int ever;                   /* the program has ever drawn with a perspective of the fixed pipeline's */
    int set;                    /* the perspective is this frame's own, not left from the one before */
    int cleared;                /* the window's depth was cleared in this frame, */
    int aside;                  /* or that of a framebuffer of the program's own, */
    unsigned int own;           /* this one, if a picture as wide as the window's goes there */
    unsigned int target;        /* the framebuffer drawn into, 0 for the window; */
    unsigned int in;            /* the one that was when the perspective took effect, */
    unsigned int done_in;       /* and when the world was dealt with */
};

static inline void gl_scene_init( struct gl_scene *scene )
{
    memset( scene, 0, sizeof(*scene) );
    for (int i = 0; i < 16; i += 5) scene->now[i] = 1.0f;
    scene->given[1] = scene->range[1] = 1.0f;
}

static inline int gl_scene_perspective( const float m[16] )
{
    return fabsf( m[11] ) > 1e-6f && fabsf( m[15] ) < 1e-6f;
}

/* What is loaded is multiplied from the right, as OpenGL does. */
static inline void gl_scene_multiply( float a[16], const float b[16] )
{
    float out[16];

    for (int c = 0; c < 4; c++)
        for (int r = 0; r < 4; r++)
            out[4 * c + r] = a[r] * b[4 * c] + a[4 + r] * b[4 * c + 1] + a[8 + r] * b[4 * c + 2] + a[12 + r] * b[4 * c + 3];
    memcpy( a, out, sizeof(out) );
}

/* What was loaded last is what is drawn with, in the viewport there is now. */
static inline void gl_scene_take( struct gl_scene *scene )
{
    if (!scene->waits) return;
    memcpy( scene->seen, scene->next, sizeof(scene->seen) );
    memcpy( scene->view, scene->port, sizeof(scene->view) );
    memcpy( scene->range, scene->given, sizeof(scene->range) );
    scene->waits = scene->ready = 0;
    if (scene->done) scene->more++;
    scene->on = scene->ever = scene->set = 1;
    scene->in = scene->target;
}

/* Whether what is seen in view, in a framebuffer of the program's own, is as
 * much as a window of width x height shows. */
static inline int gl_scene_fills( const int view[4], int width, int height )
{
    return !view[0] && view[2] == width && view[1] >= 0 && view[1] + view[3] <= height && 2 * view[3] >= height;
}

/* The depth is cleared, in a window of width x height or a framebuffer of the
 * program's own. If one of those was dealt with it was not the last. */
static inline void gl_scene_clear( struct gl_scene *scene, const int view[4], int width, int height )
{
    if (!scene->target)
    {
        if (scene->done_in) scene->done = 0;
        scene->cleared = 1;
    }
    else
    {
        scene->aside = 1;
        if (!scene->own && gl_scene_fills( view, width, height )) scene->own = scene->target;
    }
}

/* Whether the world that is over can be dealt with where the program draws now:
 * not in a shadow's picture, nor in the window when it is not there. */
static inline int gl_scene_here( const struct gl_scene *scene, int width, int height )
{
    if (!scene->target) return !scene->in || scene->cleared;
    return scene->target == scene->in && scene->target == scene->own && gl_scene_fills( scene->view, width, height );
}

/* Whether the world, drawn as far as it is, is finished by that. */
static inline int gl_scene_smaller( const struct gl_scene *scene )
{
    return scene->waits && scene->on && !scene->done && (scene->set || scene->cleared) &&
           2.0f * scene->port[2] * scene->port[3] < (float)scene->view[2] * scene->view[3];
}

/* The matrix is another, which things are to be drawn with: 1 when that ends
 * the frame's 3D. Once that was seen to gl_scene_settle follows. */
static inline int gl_scene_changed( struct gl_scene *scene )
{
    const int moved = scene->moved;

    if (scene->lost) return 0;
    scene->moved = 0;
    if (gl_scene_perspective( scene->now ))
    {
        memcpy( scene->next, scene->now, sizeof(scene->next) );
        scene->waits = 1;
        /* A program sets the viewport just before the matrix or just after it. */
        scene->ready = moved;
        return moved && gl_scene_smaller( scene );
    }
    if (!gl_scene_smaller( scene )) gl_scene_take( scene );
    scene->waits = scene->ready = 0;
    if (!scene->on) return 0;
    scene->on = 0;
    return !scene->done && (scene->set || scene->cleared);
}

/* Likewise for the viewport, before it is the driver's. */
static inline int gl_scene_viewport( struct gl_scene *scene, int x, int y, int width, int height )
{
    const int port[4] = { x, y, width, height };

    memcpy( scene->port, port, sizeof(port) );
    scene->ready = scene->waits;
    scene->moved = !scene->waits;
    return gl_scene_smaller( scene );
}

static inline void gl_scene_settle( struct gl_scene *scene )
{
    if (scene->ready) gl_scene_take( scene );
}

/* glDepthRange. After a viewport of its own it is for a matrix that is still
 * to come, not for what was drawn so far; else for more of the same world, as
 * for the player's hands and back. */
static inline void gl_scene_depths( struct gl_scene *scene, double z_near, double z_far )
{
    scene->given[0] = z_near < 0.0 ? 0.0 : z_near > 1.0 ? 1.0 : z_near;
    scene->given[1] = z_far < 0.0 ? 0.0 : z_far > 1.0 ? 1.0 : z_far;
    if (!scene->moved && !scene->waits) memcpy( scene->range, scene->given, sizeof(scene->range) );
}

/* The program goes from a framebuffer of its own to the window, of width x
 * height: 1 if its world was drawn there to the end. */
static inline int gl_scene_leaves( const struct gl_scene *scene, int width, int height )
{
    return scene->on && !scene->waits && scene->set && !scene->done && gl_scene_here( scene, width, height );
}

/* The frame is about to be shown: 1 if its world goes on to its end, as for a
 * program that draws its texts with a perspective too. */
static inline int gl_scene_last( struct gl_scene *scene )
{
    gl_scene_take( scene );
    return scene->on && !scene->done && (scene->set || scene->cleared);
}

/* And the next one begins, with the matrix that is there. */
static inline void gl_scene_frame( struct gl_scene *scene )
{
    scene->done = scene->done_in = scene->set = scene->cleared = scene->aside = scene->own = 0;
    scene->on = !scene->lost && gl_scene_perspective( scene->now );
    scene->before = scene->more;
    scene->more = 0;
}

#endif /* WINE_NX_GL_SCENE_H */

#if !defined(GL_SCENE_STATE_ONLY) && !defined(WINE_NX_GL_SCENE_HOOKS)
#define WINE_NX_GL_SCENE_HOOKS

static struct gl_scene *gl_scene_projection(void)
{
    struct gl_scene *scene = GL_SCENE_STATE();
    GLint mode = 0;

    if (!scene || scene->listing) return NULL;
    if (!scene->mode_known)
    {
        GL_SCENE_CALL( GetIntegerv )( GL_MATRIX_MODE, &mode );
        scene->projection = mode == GL_PROJECTION;
        scene->mode_known = 1;
    }
    return scene->projection ? scene : NULL;
}

/* Before the program's call: what it draws from here on is flat. */
static void gl_scene_by( const float *load, const float *multiply )
{
    struct gl_scene *scene = gl_scene_projection();

    if (!scene) return;
    if (load)
    {
        memcpy( scene->now, load, sizeof(scene->now) );
        scene->lost = 0;
    }
    if (multiply) gl_scene_multiply( scene->now, multiply );
    if (gl_scene_changed( scene )) GL_SCENE_OVER();
    gl_scene_settle( scene );
}

static void gl_scene_MatrixMode( GLenum mode )
{
    struct gl_scene *scene = GL_SCENE_STATE();

    /* A matrix nothing is multiplied onto draws flat too. */
    if (scene && !scene->listing && scene->mode_known && scene->projection && mode != GL_PROJECTION &&
        (scene->on || scene->waits) && !scene->lost && !gl_scene_perspective( scene->now ) && gl_scene_changed( scene ))
        GL_SCENE_OVER();
    GL_SCENE_CALL( MatrixMode )( mode );
    if (!scene || scene->listing) return;
    scene->projection = mode == GL_PROJECTION;
    scene->mode_known = 1;
}

static void gl_scene_PopAttrib(void)
{
    struct gl_scene *scene = GL_SCENE_STATE();

    GL_SCENE_CALL( PopAttrib )();
    if (scene && !scene->listing) scene->mode_known = 0;
}

static void gl_scene_LoadIdentity(void)
{
    static const float identity[16] = { 1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  0, 0, 0, 1 };
    struct gl_scene *scene = gl_scene_projection();

    /* What it is for is said by the next call. */
    if (scene)
    {
        memcpy( scene->now, identity, sizeof(identity) );
        scene->lost = 0;
    }
    GL_SCENE_CALL( LoadIdentity )();
}

#define GL_SCENE_MATRIX( name, type, across, load ) \
static void gl_scene_ ## name( const type *m ) \
{ \
    float own[16]; \
\
    if (gl_scene_projection()) \
    { \
        for (int i = 0; i < 16; i++) own[i] = m[across ? i / 4 + i % 4 * 4 : i]; \
        gl_scene_by( load ? own : NULL, load ? NULL : own ); \
    } \
    GL_SCENE_CALL( name )( m ); \
}
GL_SCENE_MATRIX( LoadMatrixf, GLfloat, 0, 1 )
GL_SCENE_MATRIX( LoadMatrixd, GLdouble, 0, 1 )
GL_SCENE_MATRIX( LoadTransposeMatrixf, GLfloat, 1, 1 )
GL_SCENE_MATRIX( LoadTransposeMatrixd, GLdouble, 1, 1 )
GL_SCENE_MATRIX( MultMatrixf, GLfloat, 0, 0 )
GL_SCENE_MATRIX( MultMatrixd, GLdouble, 0, 0 )
GL_SCENE_MATRIX( MultTransposeMatrixf, GLfloat, 1, 0 )
GL_SCENE_MATRIX( MultTransposeMatrixd, GLdouble, 1, 0 )
#undef GL_SCENE_MATRIX

static void gl_scene_Ortho( GLdouble left, GLdouble right, GLdouble bottom, GLdouble top, GLdouble z_near, GLdouble z_far )
{
    if (gl_scene_projection() && left != right && bottom != top && z_near != z_far)
    {
        const float m[16] = { 2.0 / (right - left), 0, 0, 0,  0, 2.0 / (top - bottom), 0, 0,  0, 0, -2.0 / (z_far - z_near), 0,
                              -(right + left) / (right - left), -(top + bottom) / (top - bottom),
                              -(z_far + z_near) / (z_far - z_near), 1 };
        gl_scene_by( NULL, m );
    }
    GL_SCENE_CALL( Ortho )( left, right, bottom, top, z_near, z_far );
}

static void gl_scene_Frustum( GLdouble left, GLdouble right, GLdouble bottom, GLdouble top, GLdouble z_near, GLdouble z_far )
{
    if (gl_scene_projection() && left != right && bottom != top && z_near != z_far && z_near > 0.0 && z_far > 0.0)
    {
        const float m[16] = { 2.0 * z_near / (right - left), 0, 0, 0,  0, 2.0 * z_near / (top - bottom), 0, 0,
                              (right + left) / (right - left), (top + bottom) / (top - bottom),
                              -(z_far + z_near) / (z_far - z_near), -1,  0, 0, -2.0 * z_far * z_near / (z_far - z_near), 0 };
        gl_scene_by( NULL, m );
    }
    GL_SCENE_CALL( Frustum )( left, right, bottom, top, z_near, z_far );
}

static void gl_scene_PushMatrix(void)
{
    struct gl_scene *scene = gl_scene_projection();

    if (scene)
    {
        if (scene->depth < GL_SCENE_STACK && !scene->lost) memcpy( scene->stack[scene->depth], scene->now, sizeof(scene->now) );
        scene->depth++;
    }
    GL_SCENE_CALL( PushMatrix )();
}

static void gl_scene_PopMatrix(void)
{
    struct gl_scene *scene = gl_scene_projection();

    if (scene && scene->depth > 0)
    {
        if (--scene->depth < GL_SCENE_STACK) gl_scene_by( scene->stack[scene->depth], NULL );
        else scene->lost = 1;
    }
    GL_SCENE_CALL( PopMatrix )();
}

static void gl_scene_DepthRange( GLdouble z_near, GLdouble z_far )
{
    struct gl_scene *scene = GL_SCENE_STATE();

    if (scene && !scene->listing) gl_scene_depths( scene, z_near, z_far );
    GL_SCENE_CALL( DepthRange )( z_near, z_far );
}

static void gl_scene_NewList( GLuint list, GLenum mode )
{
    struct gl_scene *scene = GL_SCENE_STATE();

    if (scene) scene->listing = 1;
    GL_SCENE_CALL( NewList )( list, mode );
}

static void gl_scene_EndList(void)
{
    struct gl_scene *scene = GL_SCENE_STATE();

    GL_SCENE_CALL( EndList )();
    if (scene) scene->listing = 0;
}

/* The ones that take a function's place in a program's table. */
#define GL_SCENE_HOOKS( X ) \
    X( MatrixMode ) X( PopAttrib ) X( LoadIdentity ) X( LoadMatrixf ) X( LoadMatrixd ) \
    X( LoadTransposeMatrixf ) X( LoadTransposeMatrixd ) X( MultMatrixf ) X( MultMatrixd ) \
    X( MultTransposeMatrixf ) X( MultTransposeMatrixd ) X( Ortho ) X( Frustum ) \
    X( PushMatrix ) X( PopMatrix ) X( DepthRange ) X( NewList ) X( EndList )

#endif
