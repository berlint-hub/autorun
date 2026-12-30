#!/usr/bin/env python3
"""opengl32's batch of a 32-bit program's state-only calls (make_opengl's
%deferred_calls, private.h's defer_call and wgl.c's defer_call_slow, unix_wgl.c's
wow64_flush_calls).

The thunks of calls that only set the current context's state keep them in a
batch of the thread's, which crosses the WoW64 unix boundary in one call
before any other call. This checks the generated thunks, and runs the PE side
and the unix side as the sources have them over a recording host: the host
must see every call in the program's order, with the arrays as they were when
the call was made, however the batch fills, with batching off, with an array
missing, with a call made while the batch runs, and a batch that is not one
is refused without reading past it. The call that is not deferred crosses with
the batch where the host runs it after the batch (FLUSH_CALLS_THEN, asked once),
and after it by itself where the host is from before. A program environment
parameter set to what it holds goes nowhere, until a call that is not known to
leave them alone, or glBegin, glEnd or glCallList. On the unix side a run of
environment parameters for consecutive indices of one target goes to the
driver as one glProgramEnvParameters4fvEXT with the same values, only below
the specifications' smallest limits and in a context that has the call."""
import os
import pathlib
import re
import shutil
import subprocess
import tempfile

root = pathlib.Path(__file__).resolve().parents[2]
gl = root / 'dlls/opengl32'
make_opengl = (gl / 'make_opengl').read_text()
thunks = (gl / 'thunks.c').read_text()
unixlib = (gl / 'unixlib.h').read_text()
private = (gl / 'private.h').read_text()
wgl = (gl / 'wgl.c').read_text()
unix_wgl = (gl / 'unix_wgl.c').read_text()
unix_thunks = (gl / 'unix_thunks.c').read_text()

# --- The generated code ------------------------------------------------------
block = make_opengl[make_opengl.index('my %deferred_calls ='):]
block = block[:block.index(');')]
deferred = dict(re.findall(r'"(gl\w+)" => "([^"]*)"', block))
assert len(deferred) >= 40, len(deferred)
for name, data in deferred.items():
    thunk = re.search(r'\n(?:static )?void WINAPI ' + name + r'\(.*?\n}\n', thunks, re.S)
    assert thunk, f'{name}: no void thunk'
    thunk = thunk.group(0)
    assert 'UNIX_CALL(' not in thunk, name
    if data:
        field, size = data.split(':')
        assert f'UNIX_DEFER_DATA( {name}, &args, {field}, {size} )' in thunk, name
        params = re.search(r'struct ' + name + r'_params\n{(.*?)};', unixlib, re.S).group(1)
        assert re.search(r'const \w+ \*' + field + ';', params), (name, field)
    else:
        assert f'UNIX_DEFER( {name}, &args )' in thunk, name
    # Only the parameters and nothing written back: the call returns nothing,
    # and its thunk reads no result after it.
    assert 'args.ret' not in thunk and 'return args' not in thunk, name
# glArrayElement reads the program's arrays: deferred between glBegin and
# glEnd alone, by a macro of its own, and by no other call.
elements = re.findall(r'"(gl\w+)" => 1', make_opengl[make_opengl.index('my %element_calls ='):].split(');')[0])
assert elements == ['glArrayElement', 'glArrayElementEXT'], elements
assert re.findall(r'UNIX_DEFER_ELEMENT\( (\w+), &args \)', thunks) == elements
assert not set(elements) & set(deferred)
assert thunks.count('UNIX_DEFER') == len(deferred) + len(elements)
# An array of a count of elements: a count the host would refuse, or one whose
# size would wrap around 32 bits, crosses at once rather than copied short.
# An array whose size depends on its pname: four values for the pnames named.
for name, data in deferred.items():
    if data and 'args.' in data.split(':')[1]:
        assert data.split(':')[1].startswith(('DEFER_COUNT( args.', 'DEFER_PNAME( args.pname, ')), name
assert ('#define DEFER_PNAME( pname, four, four_too, each ) \\\n'
        '    (((pname) == (four) || (pname) == (four_too) ? 4u : 1u) * (unsigned int)(each))') in private
assert ('#define DEFER_COUNT( count, each ) \\\n'
        '    ((count) >= 0 && (count) <= 0x10000 ? (unsigned int)(count) * (unsigned int)(each) : ~0u)') in private
assert 'data_size > sizeof(batch->data) ||' in wgl
# Appended, so every other call keeps its number; in both tables.
enum = unixlib[unixlib.index('enum unix_funcs'):]
enum = enum[:enum.index('};')]
assert enum.rstrip().endswith('unix_flush_calls,\n    funcs_count')
assert '    flush_calls,\n};' in unix_thunks and '    wow64_flush_calls,\n};' in unix_thunks
# Every call that is not deferred sends the batch first, and forgets the
# program environment parameters unless it is known to leave them alone.
assert ('#define UNIX_CALL( func, params ) \\\n'
        '    (keeps_program_env( unix_ ## func ) ? (void)0 : forget_program_env(), \\\n'
        '     call_after_batch( unix_ ## func, params ))') in private
# The call after a batch: in its crossing only past the flag, which an opengl32
# from before never sets (its batches are at most 16 KB), and fields read only
# with it, as such an opengl32 sends three. unixlib.h, whose hash the DLL pack
# matches modules and runtimes by (runtime-interfaces.json), keeps the three:
# the rest is asked for, so either side may be from before it.
assert ('struct flush_calls_params\n{\n    TEB *teb;\n    void *data;\n    unsigned int size;\n};') in unixlib
assert 'FLUSH_CALLS_THEN' not in unixlib and 'then_params' not in unixlib
for text in (private, unix_wgl):
    assert text.count('#define FLUSH_CALLS_THEN 0x80000000u') == 1
assert ('struct flush_calls_then_params\n{\n    struct flush_calls_params batch;\n    unsigned int then;'
        in private)
assert 'unsigned char data[0x4000];' in private
# The two deferred calls that set them ask first whether they would change anything.
for name, check in (('glProgramEnvParameter4fvARB', 'program_env_unchanged( target, index, params )'),
                    ('glProgramEnvParameter4fARB', 'program_env_unchanged4( target, index, x, y, z, w )')):
    thunk = re.search(r'\nstatic void WINAPI ' + name + r'\(.*?\n}\n', thunks, re.S).group(0)
    assert thunk.index(f'    if ({check}) return;\n') < thunk.index('UNIX_DEFER'), name
assert thunks.count('program_env_unchanged') == 2
# The calls kept: none of them sets a program environment parameter.
kept = re.findall(r'case unix_(\w+):', private[private.index('static inline BOOL keeps_program_env('):])
assert kept and not [k for k in kept if 'Program' in k or 'List' in k or k in ('glBegin', 'glEnd')], kept
assert not [k for k in kept if k in deferred], kept
for name in ('glBegin', 'glEnd', 'glCallList'):
    assert name in deferred and f'unix_{name}' in wgl[wgl.index('NTSTATUS defer_call_slow('):], name
assert not re.search(r'\bWINE_UNIX_CALL\(', thunks)
assert re.findall(r'WINE_UNIX_CALL\( (\w+)', wgl) == ['unix_flush_calls', 'unix_flush_calls', 'func', 'func',
                                                        'unix_flush_calls'], re.findall(r'WINE_UNIX_CALL\( (\w+)', wgl)
assert 'if (!call_batch_disabled) probe_call_batch_then();' in wgl
# The parameters and the array go into the batch by copy_small, not memcpy:
# ucrtbase's, through the import table, cost more than the copy for a 32-bit
# program on the Switch, and the compiler is not to make the loop one again.
defer = wgl[wgl.index('NO_BUILTIN_MEMCPY NTSTATUS defer_call_slow('):]
defer = defer[:defer.index('\n}\n')]
assert 'memcpy' not in defer and defer.count('copy_small( ') == 2, defer
assert 'static inline NO_BUILTIN_MEMCPY void copy_small(' in wgl
assert '#define NO_BUILTIN_MEMCPY __attribute__((no_builtin("memcpy")))' in wgl
# The thunk's own half (private.h): only with the sizes known where the thunk
# is built, room in a batch that is not being run, and not for the calls that
# forget the program environment parameters; anything else is defer_call_slow's.
fast = private[private.index('static inline __attribute__((always_inline)) NTSTATUS defer_call( enum unix_funcs func'):]
fast = fast[:fast.index('\n}\n') + 3]
for condition in ('!__builtin_constant_p( size )', '!__builtin_constant_p( data_size )', 'size > 64', 'data_size > 64',
                  'func == unix_glBegin || func == unix_glEnd || func == unix_glCallList', '!batch || batch->flushing',
                  '(field && !data)', 'need > sizeof(batch->data) - batch->used'):
    assert condition in fast, condition
assert fast.count('return defer_call_slow( func, params, size, field, data_size );') == 1
assert 'copy_small' not in fast and fast.count('__builtin_memcpy( ') == 2
# The calls' parameters stay at offsets of 8 from the start of the batch.
assert 'C_ASSERT( offsetof(struct call_batch, data) % 8 == 0 );' in wgl

# --- The PE side and the unix side over a recording host ---------------------
pe = wgl[wgl.index('#ifndef _WIN64\n\n/* The host reads the batch'):]
pe = pe[len('#ifndef _WIN64\n'):pe.index('\n#endif\n')]
# The calls that go to defer_call_slow, counted: those a thunk put into the
# batch in its own code never do.
pe = pe.replace('NO_BUILTIN_MEMCPY NTSTATUS defer_call_slow(', 'NO_BUILTIN_MEMCPY NTSTATUS defer_call_slow_counted(')
pe += r'''
static unsigned int slow_defers;
NTSTATUS defer_call_slow( enum unix_funcs func, void *params, unsigned int size, const void *const *field,
                          unsigned int data_size )
{
    slow_defers++;
    return defer_call_slow_counted( func, params, size, field, data_size );
}
'''
assert '/* WINE_NX_GL_BATCH=0' in pe
copy = wgl[wgl.index('/* A copy of a few bytes'):wgl.index('static CRITICAL_SECTION wgl_cs;')]
header = private[private.index('#define WINE_GL_RESERVED_CALL_BATCH'):private.index('#else\n\nstatic inline void flush_calls(void) {}')]
header = header.replace('#ifndef _WIN64\n', '')
unix = unix_wgl[unix_wgl.index('static const void *batched_call('):]
unix = unix[:unix.index('NTSTATUS wow64_get_pixel_formats(')]

fixture = r'''
#define _GNU_SOURCE
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
typedef int NTSTATUS; typedef int BOOL; typedef unsigned int UINT32, PTR32, GLenum, GLuint; typedef float GLfloat;
typedef int LONG; typedef void *HGLRC;
#define C_ASSERT(e) _Static_assert(e, #e)
#define TRUE 1
#define FALSE 0
#define GL_VERTEX_PROGRAM_ARB 0x8620
#define GL_FRAGMENT_PROGRAM_ARB 0x8804
typedef unsigned short WCHAR;
#define STATUS_SUCCESS 0
#define STATUS_INVALID_PARAMETER ((NTSTATUS)0xc000000d)
#define WARN(...) do {} while (0)
#define ERR(...) do {} while (0)
/* The call after a batch has its parameters on the test's stack, above 4 GB:
 * the host is given a stand-in for their address. */
#define THEN_PARAMS_STANDIN 0x10
static void *then_params;
static void *ulong_to_ptr( uintptr_t u ) { return u == THEN_PARAMS_STANDIN ? then_params : (void *)u; }
#define ULongToPtr(u) ulong_to_ptr( u )
typedef int GLsizei; typedef unsigned char BOOLEAN;
enum { GL_EXT_gpu_program_parameters, GL_EXTENSION_COUNT };
struct opengl_funcs { void (*p_glProgramEnvParameters4fvEXT)( GLenum target, GLuint index, GLsizei count, const GLfloat *params ); };
struct opengl_context { BOOLEAN extensions[GL_EXTENSION_COUNT]; };
typedef struct { void *glReserved1[29]; HGLRC glCurrentRC; const struct opengl_funcs *glTable; struct opengl_context *glContext; } TEB;
static TEB teb;
static TEB *NtCurrentTeb(void) { return &teb; }
/* The unix side's 32-bit TEB is the test's own. */
static TEB *test_teb64( PTR32 teb32 ) { (void)teb32; return &teb; }
#define get_teb64 test_teb64
enum unix_funcs { unix_glBindTexture, unix_glProgramEnvParameter4fvARB, unix_glGetError, unix_flush_calls, unix_glCallList,
                  unix_glBegin, unix_glEnd, unix_glArrayElement, unix_glLockArraysEXT, unix_glUnlockArraysEXT,
                  unix_wglMakeContextCurrentARB, unix_wglDeleteContext, KEPT_CALLS funcs_count };
struct flush_calls_params { TEB *teb; void *data; unsigned int size; };
struct glBindTexture_params { TEB *teb; GLenum target; GLuint texture; };
struct glProgramEnvParameter4fvARB_params { TEB *teb; GLenum target; GLuint index; const GLfloat *params; };
struct glGetError_params { TEB *teb; GLenum ret; };
struct glCallList_params { TEB *teb; GLuint list; };
struct glBegin_params { TEB *teb; GLenum mode; };
struct glEnd_params { TEB *teb; };
struct glArrayElement_params { TEB *teb; int i; };
struct glLockArraysEXT_params { TEB *teb; int first; int count; };
/* The batch below 4 GB, as a 32-bit program's heap is. */
static void *low_calloc( size_t count, size_t size )
{
    void *p = mmap( NULL, count * size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0 );
    return p == MAP_FAILED ? NULL : p;
}
#define calloc low_calloc
static NTSTATUS host_call( enum unix_funcs func, void *params );
#define WINE_UNIX_CALL( func, params ) host_call( func, params )
#define UNIX_CALL( func, params ) WINE_UNIX_CALL( unix_ ## func, params )
'''

test = r'''
#undef calloc
static const unixlib_entry_t *dummy;
/* What the host ran, in order. */
static char seen[40000];
static int crossings, nested;
static void note( const char *text ) { strcat( seen, text ); strcat( seen, " " ); }

static NTSTATUS bind_texture( void *args )
{
    const struct glBindTexture_params *p = args;
    char text[32];
    snprintf( text, sizeof(text), "bind%u", p->texture );
    note( text );
    /* A call the host makes the program make while the batch runs (as a debug
     * message callback could): it crosses at once, it is not lost. */
    if (p->texture == 100999)
    {
        struct glBindTexture_params again = { &teb, 1, 101000 };
        nested++;
        assert( !UNIX_DEFER( glBindTexture, &again ) );
    }
    return STATUS_SUCCESS;
}
static NTSTATUS env_parameter( void *args )
{
    const struct glProgramEnvParameter4fvARB_params *p = args;
    char text[64];
    if (!p->params) snprintf( text, sizeof(text), "env%u=null", p->index );
    else snprintf( text, sizeof(text), "env%u=%g,%g,%g,%g", p->index, p->params[0], p->params[1], p->params[2], p->params[3] );
    note( text );
    return STATUS_SUCCESS;
}
/* Writes its result to the program's parameters, and returns a status of its
 * own, which the program is given back whichever way the call crossed. */
static NTSTATUS get_error( void *args )
{
    struct glGetError_params *p = args;
    note( "error" );
    p->ret = 0x502;
    return 0x1234;
}
static NTSTATUS never( void *args ) { (void)args; abort(); }
static NTSTATUS call_list( void *args ) { (void)args; note( "list" ); return STATUS_SUCCESS; }
static NTSTATUS begin( void *args ) { (void)args; note( "begin" ); return STATUS_SUCCESS; }
static NTSTATUS end( void *args ) { (void)args; note( "end" ); return STATUS_SUCCESS; }
/* The program's array, read when the host runs the call. */
static int vertices[8];
static NTSTATUS array_element( void *args )
{
    char text[32];
    snprintf( text, sizeof(text), "v%d", vertices[((struct glArrayElement_params *)args)->i] );
    note( text );
    return STATUS_SUCCESS;
}
static NTSTATUS lock( void *args ) { (void)args; note( "lock" ); return STATUS_SUCCESS; }
static NTSTATUS unlock( void *args ) { (void)args; note( "unlock" ); return STATUS_SUCCESS; }
static NTSTATUS current( void *args ) { (void)args; note( "current" ); return STATUS_SUCCESS; }
const unixlib_entry_t __wine_unix_call_wow64_funcs[funcs_count] = { bind_texture, env_parameter, get_error, never, call_list,
                                                                    begin, end, array_element, lock, unlock, current };
/* A host from before FLUSH_CALLS_THEN: it runs the batch of the first three
 * fields alone, and a flush of nothing does nothing. */
static int old_host;

static NTSTATUS host_call( enum unix_funcs func, void *params )
{
    crossings++;
    if (func == unix_flush_calls)
    {
        /* The 32-bit parameters the unix side reads: the call after the
         * batch only with the flag, as without it the program sends three. */
        struct flush_calls_params *p = params;
        struct flush_calls_then_params *then = params;
        struct { PTR32 teb; PTR32 data; UINT32 size; UINT32 then; PTR32 then_params; } wow64 =
            { 0, (PTR32)(uintptr_t)p->data, p->size, 0xdeadbeef, 0xdeadbeef };
        NTSTATUS status;
        assert( (uintptr_t)p->data < 0x100000000ull );
        if (old_host)
        {
            assert( !(p->size & FLUSH_CALLS_THEN) );
            if (!p->data && !p->size) return STATUS_SUCCESS;
        }
        if (p->size & FLUSH_CALLS_THEN)
        {
            wow64.then = then->then;
            wow64.then_params = then->then_params ? THEN_PARAMS_STANDIN : 0;
            then_params = then->then_params;
        }
        status = wow64_flush_calls( &wow64 );
        p->size = wow64.size;
        return status;
    }
    return __wine_unix_call_wow64_funcs[func]( params );
}

static void bind( GLuint texture )
{
    struct glBindTexture_params args = { &teb, 1, texture };
    assert( !UNIX_DEFER( glBindTexture, &args ) );
}
static void env( GLuint index, GLfloat *v )
{
    struct glProgramEnvParameter4fvARB_params args = { &teb, 2, index, v };
    assert( !UNIX_DEFER_DATA( glProgramEnvParameter4fvARB, &args, params, 4 * sizeof(GLfloat) ) );
}
static void error_call(void)
{
    struct glGetError_params args = { &teb, 0 };
    assert( UNIX_CALL( glGetError, &args ) == 0x1234 && args.ret == 0x502 );
}
static void begin_call(void)
{
    struct glBegin_params args = { &teb, 4 };
    assert( !UNIX_DEFER( glBegin, &args ) );
}
static void end_call(void) { struct glEnd_params args = { &teb }; assert( !UNIX_DEFER( glEnd, &args ) ); }
static void element( int i ) { struct glArrayElement_params args = { &teb, i }; assert( !UNIX_DEFER_ELEMENT( glArrayElement, &args ) ); }
static void lock_call( int first, int count )
{
    struct glLockArraysEXT_params args = { &teb, first, count };
    assert( !UNIX_CALL( glLockArraysEXT, &args ) );
}
static void unlock_call(void) { struct glEnd_params args = { &teb }; assert( !UNIX_CALL( glUnlockArraysEXT, &args ) ); }
static void current_call(void) { struct glEnd_params args = { &teb }; assert( !UNIX_CALL( wglMakeContextCurrentARB, &args ) ); }
/* As the thunk of glProgramEnvParameter4fvARB is. */
static void env_thunk( GLenum target, GLuint index, const GLfloat *v )
{
    struct glProgramEnvParameter4fvARB_params args = { &teb, target, index, v };
    if (program_env_unchanged( target, index, v )) return;
    assert( !UNIX_DEFER_DATA( glProgramEnvParameter4fvARB, &args, params, 4 * sizeof(GLfloat) ) );
}
static void list_call(void)
{
    struct glCallList_params args = { &teb, 1 };
    UNIX_CALL( glCallList, &args );
}
static void reset(void) { seen[0] = 0; crossings = 0; }

/* The unix side's runs of environment parameters, over batches in a 32-bit
 * program's layout, as the PE side writes them there. */
static char runs[8192];
static void record_env_parameters( GLenum target, GLuint index, GLsizei count, const GLfloat *params )
{
    char text[64];
    GLsizei i;
    snprintf( text, sizeof(text), "envs%x:%u+%d", target, index, count );
    strcat( runs, text );
    for (i = 0; i < count * 4; i++) { snprintf( text, sizeof(text), ",%g", params[i] ); strcat( runs, text ); }
    strcat( runs, " " );
}
static const struct opengl_funcs env_funcs = { record_env_parameters }, no_env_funcs = { NULL };
static struct opengl_context env_context = { { 1 } };
struct env32 { unsigned int header[2]; PTR32 teb; GLenum target; GLuint index; PTR32 params; GLfloat v[4]; };
C_ASSERT( sizeof(struct env32) == 40 );
static unsigned int put_env32( unsigned char *batch, unsigned int at, PTR32 teb32, GLenum target, GLuint index )
{
    struct env32 *e = (struct env32 *)(batch + at);
    unsigned int i;
    e->header[0] = unix_glProgramEnvParameter4fvARB;
    e->header[1] = sizeof(*e);
    e->teb = teb32;
    e->target = target;
    e->index = index;
    e->params = (PTR32)(uintptr_t)e->v;
    for (i = 0; i < 4; i++) e->v[i] = (GLfloat)(target == GL_VERTEX_PROGRAM_ARB ? 100 : 200) + index + i / 10.0f;
    return at + sizeof(*e);
}
static void want_run( char *want, GLenum target, GLuint index, unsigned int count )
{
    char text[64];
    unsigned int i, j;
    snprintf( text, sizeof(text), "envs%x:%u+%u", target, index, count );
    strcat( want, text );
    for (i = 0; i < count; i++)
        for (j = 0; j < 4; j++)
        {
            snprintf( text, sizeof(text), ",%g", (GLfloat)(target == GL_VERTEX_PROGRAM_ARB ? 100 : 200) + index + i + j / 10.0f );
            strcat( want, text );
        }
    strcat( want, " " );
}
/* flush_env_parameter_run at the first entry of a batch: the offset it leaves. */
static unsigned int run_at_start( unsigned char *batch, unsigned int size )
{
    unsigned int offset = 0, func;
    const void *call = batched_call( batch, size, &offset, &func );
    assert( call && func == unix_glProgramEnvParameter4fvARB );
    return flush_env_parameter_run( batch, size, &offset, call ) ? offset : 0;
}

int main( void )
{
    GLfloat v[4] = { 1, 2, 3, 4 };
    static char expected[40000];
    unsigned int i;
    int full;
    (void)dummy;

    /* The host is asked once whether it runs the call after a batch: one
     * from before is not, and says nothing. */
    old_host = 1;
    probe_call_batch_then();
    assert( !call_batch_then && crossings == 1 );
    /* Deferred, then a call that is not: all of them run once, in order, and
     * the array is what it was when the call was made; with a host from
     * before, the batch crosses and then the call. */
    reset();
    bind( 1 ); env( 7, v ); v[0] = 9; bind( 2 );
    assert( crossings == 0 && !seen[0] );
    error_call();
    assert( !strcmp( seen, "bind1 env7=1,2,3,4 bind2 error " ) && crossings == 2 );
    old_host = 0;
    reset();
    probe_call_batch_then();
    assert( call_batch_then && crossings == 1 );
    /* With a host that runs it, the call goes with the batch, in one crossing,
     * and its result and status come back; with nothing batched it goes alone. */
    reset();
    v[0] = 1;
    bind( 1 ); env( 7, v ); v[0] = 9; bind( 2 );
    error_call();
    assert( !strcmp( seen, "bind1 env7=1,2,3,4 bind2 error " ) && crossings == 1 );
    error_call();
    assert( !strcmp( seen, "bind1 env7=1,2,3,4 bind2 error error " ) && crossings == 2 );

    /* More than a batch holds: it goes when full, and nothing is lost or
     * reordered; the binds go into the batch in the thunk's own code, but for
     * the one each time the batch is full. */
    reset();
    {
        unsigned int slow = slow_defers;
        for (i = 0; i < 3000; i++) bind( i );
        assert( slow_defers - slow == (unsigned int)crossings );
    }
    flush_calls();
    expected[0] = 0;
    for (i = 0; i < 3000; i++) { char t[16]; snprintf( t, sizeof(t), "bind%u ", i ); strcat( expected, t ); }
    assert( !strcmp( seen, expected ) && crossings > 3 && crossings < 3000 / 100 );
    full = crossings;

    /* No array where one is read: it crosses at once, after what is batched,
     * in the crossing that sends it. */
    reset();
    bind( 5 );
    {
        struct glProgramEnvParameter4fvARB_params args = { &teb, 2, 3, NULL };
        UNIX_DEFER_DATA( glProgramEnvParameter4fvARB, &args, params, 4 * sizeof(GLfloat) );
    }
    assert( !strcmp( seen, "bind5 env3=null " ) && crossings == 1 );

    /* A call made while the batch runs crosses at once and the batch ends empty. */
    reset();
    nested = 0;
    bind( 100998 ); bind( 100999 ); bind( 101001 );
    flush_calls();
    assert( nested == 1 && !strcmp( seen, "bind100998 bind100999 bind101000 bind101001 " ) );
    assert( !((struct call_batch *)teb.glReserved1[WINE_GL_RESERVED_CALL_BATCH])->used );

    /* A program environment parameter set to what it holds goes nowhere, in
     * either target; another value, another target or a parameter past the
     * kept ones goes, and a call that may change them (a display list here)
     * forgets them. Draws, glGetError and the deferred calls do not. */
    reset();
    {
        static const GLfloat a[4] = { 1, 2, 3, 4 }, b[4] = { 1, 2, 3, 5 };
        env_thunk( GL_VERTEX_PROGRAM_ARB, 3, a );
        env_thunk( GL_VERTEX_PROGRAM_ARB, 3, a );
        bind( 9 );
        env_thunk( GL_VERTEX_PROGRAM_ARB, 3, a );
        error_call();
        env_thunk( GL_VERTEX_PROGRAM_ARB, 3, a );
        env_thunk( GL_VERTEX_PROGRAM_ARB, 3, b );
        env_thunk( GL_FRAGMENT_PROGRAM_ARB, 3, b );
        env_thunk( GL_FRAGMENT_PROGRAM_ARB, 3, b );
        env_thunk( GL_VERTEX_PROGRAM_ARB, PROGRAM_ENV_KEPT, a );
        env_thunk( GL_VERTEX_PROGRAM_ARB, PROGRAM_ENV_KEPT, a );
        env_thunk( 2, 3, a );
        env_thunk( 2, 3, a );
        assert( program_env_unchanged4( GL_VERTEX_PROGRAM_ARB, 3, 1, 2, 3, 5 ) );
        assert( !program_env_unchanged4( GL_VERTEX_PROGRAM_ARB, 3, 1, 2, 3, 6 ) );
        assert( program_env_unchanged4( GL_VERTEX_PROGRAM_ARB, 3, 1, 2, 3, 6 ) );
        list_call();
        env_thunk( GL_VERTEX_PROGRAM_ARB, 3, a );
        env_thunk( GL_FRAGMENT_PROGRAM_ARB, 3, b );
        /* glBegin is deferred, and forgets them as well. */
        env_thunk( GL_VERTEX_PROGRAM_ARB, 3, a );
        begin_call();
        env_thunk( GL_VERTEX_PROGRAM_ARB, 3, a );
        flush_calls();
    }
    assert( !strcmp( seen, "env3=1,2,3,4 bind9 error env3=1,2,3,5 env3=1,2,3,5 env24=1,2,3,4 env24=1,2,3,4 "
                           "env3=1,2,3,4 env3=1,2,3,4 list env3=1,2,3,4 env3=1,2,3,5 begin env3=1,2,3,4 " ) );

    /* glArrayElement: between glBegin and glEnd in the batch, which glEnd
     * sends, so the vertices are what the arrays hold there whatever the
     * program writes to them after it; outside, at once. */
    for (i = 0; i < 8; i++) vertices[i] = 10 + i;
    end_call();
    flush_calls();
    reset();
    bind( 1 ); element( 0 );
    assert( crossings == 1 && !strcmp( seen, "bind1 v10 " ) );
    reset();
    begin_call(); element( 1 ); bind( 2 ); element( 2 ); element( 3 );
    assert( crossings == 0 );
    end_call();
    assert( crossings == 1 && !strcmp( seen, "begin v11 bind2 v12 v13 end " ) );
    vertices[1] = 99;
    element( 1 );
    assert( crossings == 2 && !strcmp( seen, "begin v11 bind2 v12 v13 end v99 " ) );
    /* Without one, glEnd sends nothing; nor for one an error sent before. */
    reset();
    begin_call(); bind( 3 ); end_call();
    assert( crossings == 0 );
    begin_call(); element( 4 ); error_call(); end_call();
    assert( crossings == 1 && !strcmp( seen, "begin bind3 end begin v14 error " ) );
    /* A strip longer than a batch: none lost, sent at its end. */
    flush_calls();
    reset();
    begin_call();
    for (i = 0; i < 2000; i++) element( i % 8 );
    end_call();
    assert( crossings > 2 && crossings < 10 && !((struct call_batch *)teb.glReserved1[WINE_GL_RESERVED_CALL_BATCH])->used );
    {
        const char *p = seen;
        unsigned int n = 0;
        while ((p = strstr( p, " v" ))) { assert( atoi( p + 2 ) == vertices[n % 8] ); n++; p++; }
        assert( n == 2000 && !strcmp( seen + strlen( seen ) - 5, " end " ) );
    }
    /* Arrays locked in the current context stay as they are until they are
     * unlocked: strips cross together. Not for a range that is none, nor in
     * another context, nor after one became current. */
    teb.glCurrentRC = (HGLRC)0x10000;
    reset();
    lock_call( 0, 8 );
    for (i = 0; i < 3; i++) { begin_call(); element( i ); end_call(); }
    assert( crossings == 1 );
    unlock_call();
    vertices[0] = 55;
    assert( crossings == 2 && !strcmp( seen, "lock begin v10 end begin v99 end begin v12 end unlock " ) );
    begin_call(); element( 0 ); end_call();
    assert( crossings == 3 );
    reset();
    lock_call( 0, 0 ); begin_call(); element( 0 ); end_call();
    assert( crossings == 2 );
    lock_call( 0, 8 ); teb.glCurrentRC = (HGLRC)0x20000; begin_call(); element( 0 ); end_call();
    assert( crossings == 4 );
    lock_call( 0, 8 ); current_call(); begin_call(); element( 0 ); end_call();
    assert( crossings == 7 );
    teb.glCurrentRC = NULL;

    /* Batching off (WINE_NX_GL_BATCH=0): each call crosses by itself. */
    munmap( teb.glReserved1[WINE_GL_RESERVED_CALL_BATCH], sizeof(struct call_batch) );
    teb.glReserved1[WINE_GL_RESERVED_CALL_BATCH] = NULL;
    call_batch_disabled = 1;
    reset();
    bind( 1 ); bind( 2 );
    begin_call(); element( 0 ); end_call();
    assert( crossings == 5 && !strcmp( seen, "bind1 bind2 begin v55 end " ) && !teb.glReserved1[WINE_GL_RESERVED_CALL_BATCH] );

    /* A batch that is not one is refused, and nothing past it is read. */
    {
        static const unsigned int sizes[][3] = { { 0, 4, 16 }, { 0, 12, 16 }, { 0, 24, 16 }, { 3, 16, 16 }, { funcs_count, 16, 16 },
                                                 { funcs_count + 5, 16, 16 }, { 0, 16, 12 } };
        unsigned int k;
        for (k = 0; k < sizeof(sizes) / sizeof(sizes[0]); k++)
        {
            unsigned int *bad = low_calloc( 1, 4096 );
            struct { PTR32 teb; PTR32 data; UINT32 size; } wow64 = { 0, (PTR32)(uintptr_t)bad, sizes[k][2] };
            bad[0] = sizes[k][0]; bad[1] = sizes[k][1];
            reset();
            assert( wow64_flush_calls( &wow64 ) == STATUS_INVALID_PARAMETER && !seen[0] );
        }
    }
    /* A batch that is not one, with a call after it: the call is run as it
     * would have been by itself, and a call that is not one is refused. */
    {
        unsigned int *bad = low_calloc( 1, 4096 );
        struct glGetError_params error = { &teb, 0 };
        struct { PTR32 teb; PTR32 data; UINT32 size; UINT32 then; PTR32 then_params; } wow64 =
            { 0, (PTR32)(uintptr_t)bad, 16 | FLUSH_CALLS_THEN, unix_glGetError, THEN_PARAMS_STANDIN };
        bad[0] = funcs_count; bad[1] = 16;
        then_params = &error;
        reset();
        assert( wow64_flush_calls( &wow64 ) == 0x1234 && !strcmp( seen, "error " ) && error.ret == 0x502 );
        wow64.then = unix_flush_calls;
        assert( wow64_flush_calls( &wow64 ) == STATUS_INVALID_PARAMETER );
        wow64.then = funcs_count;
        assert( wow64_flush_calls( &wow64 ) == STATUS_INVALID_PARAMETER );
        /* And the probe is answered, which a flush of an empty batch is not. */
        {
            struct { PTR32 teb; PTR32 data; UINT32 size; UINT32 then; PTR32 then_params; } probe = { 0 };
            assert( !wow64_flush_calls( &probe ) && probe.size == FLUSH_CALLS_THEN );
            probe.data = (PTR32)(uintptr_t)bad;
            probe.size = 0;
            assert( !wow64_flush_calls( &probe ) && !probe.size );
        }
    }
    /* Doom 3's interaction: its vertex program's 4 to 15, 0 and 1 and its
     * fragment program's 0 and 1 go as three calls with the same values, and
     * nothing goes one at a time; 30 in a row as 24 and 6. */
    {
        unsigned char *batch = low_calloc( 1, 4096 );
        struct { PTR32 teb; PTR32 data; UINT32 size; } wow64 = { 0, (PTR32)(uintptr_t)batch, 0 };
        static char want[8192];
        unsigned int at = 0;

        teb.glTable = &env_funcs;
        teb.glContext = &env_context;
        for (i = 4; i <= 15; i++) at = put_env32( batch, at, 0x1000, GL_VERTEX_PROGRAM_ARB, i );
        at = put_env32( batch, at, 0x1000, GL_VERTEX_PROGRAM_ARB, 0 );
        at = put_env32( batch, at, 0x1000, GL_VERTEX_PROGRAM_ARB, 1 );
        at = put_env32( batch, at, 0x1000, GL_FRAGMENT_PROGRAM_ARB, 0 );
        at = put_env32( batch, at, 0x1000, GL_FRAGMENT_PROGRAM_ARB, 1 );
        wow64.size = at;
        reset();
        runs[0] = want[0] = 0;
        assert( !wow64_flush_calls( &wow64 ) && !seen[0] );
        want_run( want, GL_VERTEX_PROGRAM_ARB, 4, 12 );
        want_run( want, GL_VERTEX_PROGRAM_ARB, 0, 2 );
        want_run( want, GL_FRAGMENT_PROGRAM_ARB, 0, 2 );
        assert( !strcmp( runs, want ) );

        at = 0;
        for (i = 0; i < 30; i++) at = put_env32( batch, at, 0x1000, GL_VERTEX_PROGRAM_ARB, i );
        wow64.size = at;
        runs[0] = want[0] = 0;
        assert( !wow64_flush_calls( &wow64 ) && !seen[0] );
        want_run( want, GL_VERTEX_PROGRAM_ARB, 0, 24 );
        want_run( want, GL_VERTEX_PROGRAM_ARB, 24, 6 );
        assert( !strcmp( runs, want ) );

        /* A run stops at a gap, another target or another thread's TEB, and
         * below 24 parameters of a fragment program and 96 of a vertex one:
         * what is left is not a run, and nothing is sent for it. */
        runs[0] = 0;
        at = put_env32( batch, put_env32( batch, put_env32( batch, 0, 0x1000, GL_VERTEX_PROGRAM_ARB, 4 ),
                                          0x1000, GL_VERTEX_PROGRAM_ARB, 5 ), 0x1000, GL_VERTEX_PROGRAM_ARB, 7 );
        assert( run_at_start( batch, at ) == 2 * sizeof(struct env32) );
        assert( !run_at_start( batch + 2 * sizeof(struct env32), sizeof(struct env32) ) );
        at = put_env32( batch, put_env32( batch, 0, 0x1000, GL_VERTEX_PROGRAM_ARB, 4 ), 0x1000, GL_FRAGMENT_PROGRAM_ARB, 5 );
        assert( !run_at_start( batch, at ) );
        at = put_env32( batch, put_env32( batch, 0, 0x1000, GL_VERTEX_PROGRAM_ARB, 4 ), 0x2000, GL_VERTEX_PROGRAM_ARB, 5 );
        assert( !run_at_start( batch, at ) );
        at = put_env32( batch, put_env32( batch, put_env32( batch, 0, 0x1000, GL_FRAGMENT_PROGRAM_ARB, 22 ),
                                          0x1000, GL_FRAGMENT_PROGRAM_ARB, 23 ), 0x1000, GL_FRAGMENT_PROGRAM_ARB, 24 );
        assert( run_at_start( batch, at ) == 2 * sizeof(struct env32) );
        assert( !run_at_start( batch + 2 * sizeof(struct env32), sizeof(struct env32) ) );
        at = put_env32( batch, put_env32( batch, put_env32( batch, 0, 0x1000, GL_VERTEX_PROGRAM_ARB, 94 ),
                                          0x1000, GL_VERTEX_PROGRAM_ARB, 95 ), 0x1000, GL_VERTEX_PROGRAM_ARB, 96 );
        assert( run_at_start( batch, at ) == 2 * sizeof(struct env32) );
        assert( !run_at_start( batch + 2 * sizeof(struct env32), sizeof(struct env32) ) );
        at = put_env32( batch, put_env32( batch, 0, 0x1000, 2, 4 ), 0x1000, 2, 5 );
        assert( !run_at_start( batch, at ) );
        /* Without the call, or in a context without the extension, none is a run. */
        at = put_env32( batch, put_env32( batch, 0, 0x1000, GL_VERTEX_PROGRAM_ARB, 4 ), 0x1000, GL_VERTEX_PROGRAM_ARB, 5 );
        assert( run_at_start( batch, at ) == at );
        teb.glTable = &no_env_funcs;
        assert( !run_at_start( batch, at ) );
        teb.glTable = &env_funcs;
        env_context.extensions[GL_EXT_gpu_program_parameters] = 0;
        assert( !run_at_start( batch, at ) );
        env_context.extensions[GL_EXT_gpu_program_parameters] = 1;
        teb.glContext = NULL;
        assert( !run_at_start( batch, at ) );
        teb.glContext = &env_context;
        runs[0] = want[0] = 0;
        assert( run_at_start( batch, at ) == at );
        want_run( want, GL_VERTEX_PROGRAM_ARB, 4, 2 );
        assert( !strcmp( runs, want ) );
    }
    /* copy_small: every size a call's parameters and arrays come in, from
     * and to any alignment, as memcpy would, and nothing past it. */
    {
        static unsigned char from[600], to[600], want[600];
        unsigned int size, a, b;
        for (i = 0; i < sizeof(from); i++) from[i] = (unsigned char)(i * 7 + 3);
        for (size = 0; size <= 520; size++)
            for (a = 0; a < 8; a++)
                for (b = 0; b < 8; b++)
                {
                    memset( to, 0xa5, sizeof(to) );
                    memset( want, 0xa5, sizeof(want) );
                    memcpy( want + b, from + a, size );
                    copy_small( to + b, from + a, size );
                    assert( !memcmp( to, want, sizeof(to) ) );
                }
    }
    printf( "3000 binds in %d crossings", full );
    return 0;
}
'''

extra = [k for k in kept if k not in ('glBindTexture', 'glProgramEnvParameter4fvARB', 'glGetError', 'glCallList', 'glBegin', 'glEnd',
                                     'glLockArraysEXT', 'glUnlockArraysEXT')]
fixture = fixture.replace('KEPT_CALLS', ''.join(f'unix_{k}, ' for k in extra))
source = (fixture + 'typedef NTSTATUS (*unixlib_entry_t)( void *args );\n'
          'extern const unixlib_entry_t __wine_unix_call_wow64_funcs[funcs_count];\n' +
          header + copy +
          pe + unix + test)
cc = os.environ.get('WINE_NX_HOST_CC') or shutil.which('clang') or 'cc'
with tempfile.TemporaryDirectory(prefix='wine-nx-gl-batch-') as directory:
    path = pathlib.Path(directory)
    (path / 'test.c').write_text(source)
    subprocess.run([cc, '-std=gnu11', '-g', '-O2', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
                    '-Wno-unused-parameter', '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                    str(path / 'test.c'), '-o', str(path / 'test')], check=True)
    run = subprocess.run([str(path / 'test')], capture_output=True, text=True, timeout=300)
    if run.returncode:
        raise SystemExit(run.stderr.strip()[-3000:])
print(f'opengl32 call batches: {len(deferred)} deferred thunks; {run.stdout.strip()}; the host runs them in order, with their arrays as made, '
      'across full batches, a missing array, a call made while a batch runs and batching off, refuses broken batches, '
      'drops a program environment parameter set to what it holds, and sends runs of them as one call')
