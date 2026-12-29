/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 * The window compositor's presenter (source/compositor.c) ends when the program
 * closes, wherever it stands then: with the screen, without it while an OpenGL
 * program has it, and waiting for a screen it could not take back, which
 * nothing gives it any more. One that does not end keeps its stack, and the
 * console goes to the HOME menu instead of the launcher. No OpenGL behind it:
 * what is drawn is compositor_test.c's.
 *   cc -std=gnu11 -Wall -Wextra -Werror -O1 -g -I source tests/compositor_quit.c \
 *      source/compositor.c source/compositor_gl.c -lpthread -o /tmp/compositor_quit */
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "compositor.h"
#include "compositor_gl.h"
#include "osk.h"

/* Calls that do nothing, but for those whose answers are looked at. */
#define USE_GL_FUNC( ret, name, args ) static ret none_##name args { return (ret)0; }
COMPOSITOR_GL_FUNCS
#undef USE_GL_FUNC

static void gl_status( GLuint object, GLenum name, GLint *value ) { (void)object; (void)name; *value = 1; }
static GLuint gl_shader( GLenum type ) { (void)type; return 1; }
static GLuint gl_program( void ) { return 1; }
static void gl_names( GLsizei count, GLuint *names ) { while (count--) names[count] = 1; }
static const GLubyte *gl_string( GLenum name ) { (void)name; return (const GLubyte *)"none"; }

static struct compositor_gl_funcs funcs =
{
#define USE_GL_FUNC( ret, name, args ) .name = none_##name,
    COMPOSITOR_GL_FUNCS
#undef USE_GL_FUNC
};

void wine_nx_thread_register( char kind, unsigned int tid, void *teb ) { (void)kind; (void)tid; (void)teb; }
void wine_nx_thread_unregister( void ) {}
int wine_nx_osk_frame( int width, int height, struct wine_nx_osk_frame *frame )
{ (void)width; (void)height; (void)frame; return 0; }
unsigned int wine_nx_osk_copy( int width, int height, void *pixels, int stride, int rgba )
{ (void)width; (void)height; (void)pixels; (void)stride; (void)rgba; return 0; }

int wine_nx_hotbar_frame( int width, int height, struct wine_nx_osk_frame *frame )
{ (void)width; (void)height; (void)frame; return 0; }
unsigned int wine_nx_hotbar_copy( int width, int height, void *pixels, int stride, int rgba )
{ (void)width; (void)height; (void)pixels; (void)stride; (void)rgba; return 0; }

/* The screen: whether it can be had, how often it was asked for, who has it. */
static int refused, asked, attached, quits, refusals_said, not_ended_said;

static const struct compositor_gl_funcs *test_init( char *error, int size )
{
    (void)error; (void)size;
    funcs.GetShaderiv = funcs.GetProgramiv = gl_status;
    funcs.CreateShader = gl_shader;
    funcs.CreateProgram = gl_program;
    funcs.GenTextures = funcs.GenBuffers = funcs.GenVertexArrays = gl_names;
    funcs.GetString = gl_string;
    return &funcs;
}

static int test_attach( int width, int height, char *error, int size )
{
    (void)width; (void)height;
    __atomic_add_fetch( &asked, 1, __ATOMIC_SEQ_CST );
    if (__atomic_load_n( &refused, __ATOMIC_SEQ_CST ))
    {
        snprintf( error, size, "somebody has it" );
        return -1;
    }
    __atomic_store_n( &attached, 1, __ATOMIC_SEQ_CST );
    return 0;
}

static void test_detach( void ) { __atomic_store_n( &attached, 0, __ATOMIC_SEQ_CST ); }
static void test_quit( void ) { __atomic_add_fetch( &quits, 1, __ATOMIC_SEQ_CST ); }
static void test_swap( void ) { assert( __atomic_load_n( &attached, __ATOMIC_SEQ_CST ) ); }

static void test_log( const char *message )
{
    if (strstr( message, "cannot take the screen back yet: somebody has it" ))
        __atomic_add_fetch( &refusals_said, 1, __ATOMIC_SEQ_CST );
    if (strstr( message, "did not end" )) __atomic_add_fetch( &not_ended_said, 1, __ATOMIC_SEQ_CST );
}

static const struct compositor_backend backend =
{
    .init = test_init, .attach = test_attach, .detach = test_detach,
    .quit = test_quit, .swap = test_swap, .log = test_log,
};

static double seconds( void )
{
    struct timespec now;

    clock_gettime( CLOCK_MONOTONIC, &now );
    return (double)now.tv_sec + (double)now.tv_nsec / 1e9;
}

static void reach( const int *count, int least )
{
    double limit = seconds() + 10;

    while (__atomic_load_n( count, __ATOMIC_SEQ_CST ) < least)
    {
        assert( seconds() < limit );
        usleep( 1000 );
    }
}

static void drawn_after( unsigned int frames )
{
    double limit = seconds() + 10;

    while (wine_nx_compositor_frames() <= frames)
    {
        assert( seconds() < limit );
        usleep( 1000 );
    }
}

enum closed { WITH_THE_SCREEN, SCREEN_GIVEN_AWAY, SCREEN_REFUSED, SCREEN_BACK_AT_LAST, CLOSED_KINDS };

static void scenario( enum closed closed )
{
    static uint32_t pixels[16];
    struct wine_nx_layer *layer;
    double start;

    assert( !wine_nx_compositor_start( &backend, 1280, 720 ) && wine_nx_compositor_running() );
    layer = wine_nx_layer_create( 4, 4 );
    wine_nx_layer_update( layer, pixels, 4, 0, 0, 4, 4 );
    wine_nx_layer_place( layer, 0, 0, 4, 4 );
    drawn_after( 0 );
    if (closed != WITH_THE_SCREEN)
    {
        wine_nx_compositor_suspend();
        assert( !attached );
    }
    if (closed == SCREEN_REFUSED || closed == SCREEN_BACK_AT_LAST)
    {
        __atomic_store_n( &refused, 1, __ATOMIC_SEQ_CST );
        wine_nx_compositor_resume();
        reach( &asked, 2 );
        /* Asked again with the next change, and said once. */
        usleep( 20000 );
        wine_nx_compositor_redraw();
        reach( &asked, 3 );
        usleep( 20000 );
        assert( refusals_said == 1 && !attached );
    }
    if (closed == SCREEN_BACK_AT_LAST)
    {
        unsigned int frames = wine_nx_compositor_frames();

        __atomic_store_n( &refused, 0, __ATOMIC_SEQ_CST );
        wine_nx_compositor_redraw();
        drawn_after( frames );
        assert( attached );
    }
    start = seconds();
    wine_nx_compositor_stop();
    assert( !not_ended_said && quits == 1 && !attached );
    assert( seconds() - start < 2 );
    assert( !wine_nx_compositor_running() );
    /* A program that asks for the screen after that is not kept waiting. */
    wine_nx_compositor_suspend();
    wine_nx_compositor_stop();
}

int main( void )
{
    int closed, status;
    pid_t child;

    /* The compositor starts once in a program: each in one of its own. */
    for (closed = 0; closed < CLOSED_KINDS; closed++)
    {
        if (!(child = fork()))
        {
            alarm( 30 );
            scenario( closed );
            _exit( 0 );
        }
        assert( child > 0 && waitpid( child, &status, 0 ) == child );
        if (status)
        {
            fprintf( stderr, "compositor_quit: scenario %d failed\n", closed );
            return 1;
        }
    }
    puts( "The compositor's presenter ends with the program: with the screen, without it, refused it, and given it back" );
    return 0;
}
