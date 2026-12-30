/*
 *    Copyright (c) 2000 Lionel Ulmer
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA 02110-1301, USA
 */
#ifndef __WINE_OPENGL32_PRIVATE_H
#define __WINE_OPENGL32_PRIVATE_H

#include <stdarg.h>
#include <stddef.h>

#include "ntstatus.h"
#include "windef.h"
#include "winbase.h"
#include "winternl.h"
#include "wingdi.h"
#include "wine/opengl_driver.h"
#include "thunks.h"

struct registry_entry
{
    const char *name;      /* name of the extension */
    void *func;
    UINT16 major;
    UINT16 minor;
    enum opengl_extension extensions[4];
};

extern int WINAPI wglDescribePixelFormat( HDC hdc, int ipfd, UINT cjpfd, PIXELFORMATDESCRIPTOR *ppfd );
extern BOOL get_pbuffer_from_handle( HPBUFFERARB handle, HPBUFFERARB *obj );
extern BOOL get_context_from_handle( HGLRC handle, HGLRC *obj );
extern BOOL get_sync_from_handle( GLsync handle, GLsync *obj );
extern void set_gl_error( GLenum error );
extern struct registry_entry *get_function_entry( const char *name );
extern BOOL get_integer( GLenum pname, GLuint index, GLint value, GLint *data );
extern void set_context_attribute_slow( GLenum name, const void *value, size_t size );

/* The current context once set_context_attribute has given up tracking its
 * state (every bit of used set, which no call clears): see there. */
#define WINE_GL_RESERVED_UNTRACKED_RC     6

/* Nearly every thunk ends with an attribute wglCopyContext cannot copy (-1),
 * which on a context that already gave up tracking changes nothing: that is
 * answered in the thunk's own code, without a call, which for a 32-bit
 * program on the Switch is translated x86 code at each of some 25000 calls a
 * frame of Doom 3's. Everything else is wgl.c's set_context_attribute_slow. */
static inline void set_context_attribute( GLenum name, const void *value, size_t size )
{
    TEB *teb = NtCurrentTeb();

    if (name == (GLenum)-1 && teb->glCurrentRC &&
        teb->glReserved1[WINE_GL_RESERVED_UNTRACKED_RC] == teb->glCurrentRC)
        return;
    set_context_attribute_slow( name, value, size );
}

enum object_type
{
    OBJ_TYPE_BUFFER,
    OBJ_TYPE_DISPLAY_LIST,
    OBJ_TYPE_FRAMEBUFFER,
    OBJ_TYPE_MEMORY,
    OBJ_TYPE_PATH,
    OBJ_TYPE_PROGRAM,
    OBJ_TYPE_RENDERBUFFER,
    OBJ_TYPE_SAMPLER,
    OBJ_TYPE_SEMAPHORE,
    OBJ_TYPE_SHADER,
    OBJ_TYPE_SHADER_ATI,
    OBJ_TYPE_SHADER_EXT,
    OBJ_TYPE_TEXTURE,
    OBJ_TYPE_COUNT,
};

static inline GLuint *memdup_objects( UINT n, const GLuint *handles, GLuint *buf, UINT max )
{
    GLuint *tmp = buf;
    if (!handles || (n > max && !(tmp = malloc( n * sizeof(*handles) )))) return NULL;
    memcpy( tmp, handles, n * sizeof(*handles) );
    return tmp;
}

extern void put_context_objects( enum object_type type, UINT n, GLuint *handles );
extern GLuint put_context_object_range( enum object_type type, UINT n, GLuint base );
extern BOOL alloc_context_objects( enum object_type type, UINT n, const GLuint *handles, BOOL extension );
extern GLuint *del_context_objects( enum object_type type, UINT n, GLuint *handles );
extern GLuint *map_context_objects( enum object_type type, UINT n, GLuint *handles );
extern BOOL alloc_map_context_object_slow( enum object_type type, GLuint *handle, BOOL extension );

/* glPrioritizeTextures is a hint about which textures to keep in video memory,
 * which no driver this runs on acts on, and Mesa answers each call by having
 * every texture unit's state worked out again at the next draw
 * (_mesa_PrioritizeTextures: FLUSH_VERTICES with _NEW_TEXTURE_OBJECT). Doom 3
 * with com_purgeAll set makes the call at every texture bind (idImage::Bind),
 * with priority 1, which every texture has from its creation: thousands of
 * calls a frame, each a crossing for a 32-bit program and a check of every
 * texture unit on the GL thread at the next draw. Such a call goes nowhere
 * (make_opengl, %filtered_calls) while the process has given no texture
 * another priority; the first call that gives one (below 1, or not a number,
 * which Mesa takes as 0) goes on, and so does every call after it. */
extern LONG textures_prioritized;

static inline BOOL priorities_unchanged( GLsizei n, const GLfloat *priorities )
{
    GLsizei i;

    /* A negative count is the host's error to report. */
    if (n < 0 || ReadNoFence( &textures_prioritized )) return FALSE;
    /* Mesa sets nothing without priorities. */
    if (!priorities) return TRUE;
    for (i = 0; i < n; i++)
    {
        if (priorities[i] >= 1.0f) continue;
        InterlockedExchange( &textures_prioritized, 1 );
        return FALSE;
    }
    return TRUE;
}

/* A 32-bit program's calls that only set the current context's state, or draw
 * with nothing of the program's memory read but an array copied with them
 * (glClear, a vertex between glBegin and glEnd, a display list), are kept
 * in a batch of its thread's (make_opengl, %deferred_calls) and cross the
 * WoW64 unix boundary together, which for a game such as Doom 3 is some 25000
 * crossings a frame fewer: each is FEX's bridge, the runtime's unix call
 * dispatcher and its kernel state, in translated and native code. Any other
 * call sends the batch first, so that the host runs them in the program's
 * order, and is run after it in the same crossing (UNIX_CALL), and the end of
 * the thread sends it too. A 64-bit program's
 * calls, and every call with WINE_NX_GL_BATCH=0, cross one by one. */
#include "unixlib.h"

/* The thread's batch, in the TEB beside the slots wgl.c uses. */
#define WINE_GL_RESERVED_CALL_BATCH 7

#ifndef _WIN64

/* Doom 3 sets the 16 program environment parameters of its interaction
 * programs for every surface a light falls on, nearly all to the values they
 * already have: the same light, the same model, the same colours. The thread
 * keeps what it last sent for the first PROGRAM_ENV_KEPT of each target (24,
 * the fewest a fragment program may have), and a call that would set one to
 * what it holds goes nowhere. The deferred calls leave them alone, but for
 * glBegin, glEnd and glCallList (wgl.c, defer_call), and so do the calls
 * keeps_program_env names; any other forgets them all (UNIX_CALL), among them
 * a context becoming current and the start and end of a display list. */
#define PROGRAM_ENV_KEPT 24

/* The objects the thread's binds found last (wgl.c, alloc_map_context_object):
 * a bind of one of them takes its host name from here, without the context's
 * handle, its table or the two interlocked exchanges around it, which the
 * Switch's A57 has no single instruction for. The entries are of the context
 * in object_context, and stand while no table, context or list sharing has
 * changed since (object_generation); one whose key has another epoch is
 * empty. */
#define OBJECT_CACHE_SIZE 256

struct object_cache_entry
{
    GLuint client;
    GLuint host;
    unsigned int key;       /* enum object_type | epoch << 8 */
};

struct call_batch
{
    unsigned int used;      /* bytes of data in use */
    unsigned int flushing;  /* the batch is being run: a call made meanwhile crosses at once */
    unsigned int program_env_known[2];  /* bit i: program_env[target][i] is the context's */
    GLfloat program_env[2][PROGRAM_ENV_KEPT][4];  /* GL_VERTEX_PROGRAM_ARB, GL_FRAGMENT_PROGRAM_ARB */
    LONG object_generation;
    HGLRC object_context;
    unsigned int object_epoch;  /* from 1; the entries of the others are empty */
    /* glArrayElement (UNIX_DEFER_ELEMENT): between glBegin and glEnd, as the
     * calls put here say; the batch holds one, whose vertex the host has yet
     * to read; the context the program holds its arrays locked in. */
    unsigned int begun;
    unsigned int elements;
    HGLRC locked_context;
    struct object_cache_entry objects[OBJECT_CACHE_SIZE];
    unsigned char data[0x4000];
};

/* A flush that runs the call made after the batch in its crossing, which the
 * host returns the status of: flush_calls_params, whose size carries
 * FLUSH_CALLS_THEN, and the call after it, which the host reads only with
 * that flag (unix_wgl.c, wow64_flush_calls). unixlib.h, which the runtime
 * and its DLLs are matched by, keeps the three fields every host reads: this
 * is asked for once (wgl.c, probe_call_batch_then), not required of one. */
#define FLUSH_CALLS_THEN 0x80000000u

struct flush_calls_then_params
{
    struct flush_calls_params batch;
    unsigned int then;      /* enum unix_funcs */
    void *then_params;
};

extern void flush_call_batch( struct call_batch *batch );
extern NTSTATUS defer_call_slow( enum unix_funcs func, void *params, unsigned int size,
                                 const void *const *field, unsigned int data_size );
extern NTSTATUS call_after_batch( enum unix_funcs func, void *params );

/* A deferred call put into the thread's batch in the thunk's own code, where
 * it can be: the batch has room and is not being run, the call is not one
 * that forgets the program environment parameters (glBegin, glEnd,
 * glCallList), and the sizes of its parameters and of the array it reads are
 * known where the thunk is built, so the compiler writes them into the batch
 * with a few stores instead of a call to defer_call_slow, its checks and its
 * copy loop: translated x86 code for a 32-bit program on the Switch, at each
 * of some 25000 calls a frame of Doom 3's. Anything else, an array of a
 * count the program passes among it, is defer_call_slow's (wgl.c), as it
 * was. The entry is the one defer_call_slow writes. Always inlined: the sizes
 * are constants only in the thunk, and a copy of its own would see neither. */
static inline __attribute__((always_inline)) NTSTATUS defer_call( enum unix_funcs func, void *params, unsigned int size,
                                                                  const void *const *field, unsigned int data_size )
{
    struct call_batch *batch = NtCurrentTeb()->glReserved1[WINE_GL_RESERVED_CALL_BATCH];
    const void *data = field ? *field : NULL;
    unsigned int params_size = (size + 7) & ~7, need = 8 + params_size + ((data_size + 7) & ~7);
    unsigned char *entry;

    if (!__builtin_constant_p( size ) || !__builtin_constant_p( data_size ) || size > 64 || data_size > 64 ||
        func == unix_glBegin || func == unix_glEnd || func == unix_glCallList ||
        !batch || batch->flushing || (field && !data) || need > sizeof(batch->data) - batch->used)
        return defer_call_slow( func, params, size, field, data_size );
    entry = batch->data + batch->used;
    ((unsigned int *)entry)[0] = func;
    ((unsigned int *)entry)[1] = need;
    __builtin_memcpy( entry + 8, params, size );
    if (field)
    {
        __builtin_memcpy( entry + 8 + params_size, data, data_size );
        *(const void **)(entry + 8 + ((const unsigned char *)field - (const unsigned char *)params)) =
            entry + 8 + params_size;
    }
    batch->used += need;
    return STATUS_SUCCESS;
}

static inline void flush_calls(void)
{
    struct call_batch *batch = NtCurrentTeb()->glReserved1[WINE_GL_RESERVED_CALL_BATCH];
    if (batch && batch->used) flush_call_batch( batch );
}

/* Calls that leave the program environment parameters as they are, of those
 * not deferred that Doom 3 makes between them: draws, buffer and texture
 * uploads, queries. */
static inline BOOL keeps_program_env( enum unix_funcs func )
{
    switch (func)
    {
    case unix_glDrawElements: case unix_glDrawRangeElements: case unix_glDrawRangeElementsEXT:
    case unix_glDrawArrays: case unix_glDrawArraysEXT:
    case unix_glBufferData: case unix_glBufferDataARB: case unix_glBufferSubData: case unix_glBufferSubDataARB:
    case unix_glMapBuffer: case unix_glMapBufferARB: case unix_glUnmapBuffer: case unix_glUnmapBufferARB:
    case unix_glLockArraysEXT: case unix_glUnlockArraysEXT:
    case unix_glTexImage2D: case unix_glTexSubImage2D: case unix_glCompressedTexImage2DARB:
    case unix_glCopyTexSubImage2D: case unix_glFlush:
    case unix_glGetError: case unix_glGetIntegerv: case unix_glGetFloatv: case unix_glGetBooleanv:
        return TRUE;
    default:
        return FALSE;
    }
}

static inline void forget_program_env(void)
{
    struct call_batch *batch = NtCurrentTeb()->glReserved1[WINE_GL_RESERVED_CALL_BATCH];
    if (batch) batch->program_env_known[0] = batch->program_env_known[1] = 0;
}

/* TRUE when the parameter already holds these values: the call is dropped.
 * Otherwise the values are kept as what the call will set. */
static inline BOOL program_env_unchanged( GLenum target, GLuint index, const GLfloat *params )
{
    struct call_batch *batch = NtCurrentTeb()->glReserved1[WINE_GL_RESERVED_CALL_BATCH];
    unsigned int which;

    if (!batch || !params || index >= PROGRAM_ENV_KEPT) return FALSE;
    if (target == GL_VERTEX_PROGRAM_ARB) which = 0;
    else if (target == GL_FRAGMENT_PROGRAM_ARB) which = 1;
    else return FALSE;
    if ((batch->program_env_known[which] >> index) & 1 &&
        !memcmp( batch->program_env[which][index], params, sizeof(batch->program_env[which][index]) ))
        return TRUE;
    memcpy( batch->program_env[which][index], params, sizeof(batch->program_env[which][index]) );
    batch->program_env_known[which] |= 1u << index;
    return FALSE;
}

static inline BOOL program_env_unchanged4( GLenum target, GLuint index, GLfloat x, GLfloat y, GLfloat z, GLfloat w )
{
    const GLfloat params[4] = { x, y, z, w };
    return program_env_unchanged( target, index, params );
}

/* A call that is not deferred is run after the batch, in the crossing that
 * sends it where the host can (wgl.c, call_after_batch): a draw after the
 * state it draws with crosses once, not twice. */
#undef UNIX_CALL
#define UNIX_CALL( func, params ) \
    (keeps_program_env( unix_ ## func ) ? (void)0 : forget_program_env(), \
     call_after_batch( unix_ ## func, params ))
#define UNIX_DEFER( func, params ) defer_call( unix_ ## func, params, sizeof(*(params)), NULL, 0 )
/* glArrayElement, a call for every vertex of Quake 2's models, reads the
 * program's arrays when the host runs it. Between glBegin and glEnd it may
 * all the same wait in the batch: what a change to the arrays there does to
 * it is not defined. So glEnd sends a batch that holds one (wgl.c,
 * defer_call_slow), before the program may change them again, unless it has
 * promised not to, with glLockArraysEXT. Anywhere else it crosses at once. */
static inline BOOL defers_elements(void)
{
    struct call_batch *batch = NtCurrentTeb()->glReserved1[WINE_GL_RESERVED_CALL_BATCH];
    return batch && batch->begun && !batch->flushing;
}

static inline void element_deferred(void)
{
    struct call_batch *batch = NtCurrentTeb()->glReserved1[WINE_GL_RESERVED_CALL_BATCH];
    batch->elements = TRUE;
}

/* The mark comes after the call: putting it in may have sent the batch. */
#define UNIX_DEFER_ELEMENT( func, params ) \
    (defers_elements() ? (void)defer_call( unix_ ## func, params, sizeof(*(params)), NULL, 0 ), element_deferred(), \
                         STATUS_SUCCESS : UNIX_CALL( func, params ))
/* With an array the call reads, which goes into the batch: field is the
 * parameter pointing at it, size its size in bytes. */
/* The size of count elements of each bytes, or one no batch takes for a
 * count the host would refuse or that would not fit: such a call crosses at
 * once, where the host reports its error, rather than with a size that
 * wrapped around 32 bits and an array copied short. */
#define DEFER_COUNT( count, each ) \
    ((count) >= 0 && (count) <= 0x10000 ? (unsigned int)(count) * (unsigned int)(each) : ~0u)
/* The size of the values a call whose array depends on its pname reads: four
 * for the pnames named (a colour, a plane, a swizzle), one for any other. */
#define DEFER_PNAME( pname, four, four_too, each ) \
    (((pname) == (four) || (pname) == (four_too) ? 4u : 1u) * (unsigned int)(each))
#define UNIX_DEFER_DATA( func, params, field, size ) \
    defer_call( unix_ ## func, params, sizeof(*(params)), (const void *const *)&(params)->field, size )

#else

static inline void flush_calls(void) {}
static inline BOOL program_env_unchanged( GLenum target, GLuint index, const GLfloat *params ) { return FALSE; }
static inline BOOL program_env_unchanged4( GLenum target, GLuint index, GLfloat x, GLfloat y, GLfloat z, GLfloat w ) { return FALSE; }
#define UNIX_DEFER( func, params ) UNIX_CALL( func, params )
#define UNIX_DEFER_ELEMENT( func, params ) UNIX_CALL( func, params )
#define UNIX_DEFER_DATA( func, params, field, size ) UNIX_CALL( func, params )

#endif

#ifndef _WIN64

/* Counts the changes to what a context's name stands for (wgl.c). */
extern LONG object_generation;

/* A bind of an object the thread's last binds found (struct call_batch,
 * objects) takes its host name in the thunk's own code, without a call: the
 * cache stands for the current context and no change since. Anything else,
 * the cache's upkeep among it, is wgl.c's alloc_map_context_object_slow,
 * which looks the same entry up first. */
static inline BOOL alloc_map_context_object( enum object_type type, GLuint *handle, BOOL extension )
{
    TEB *teb = NtCurrentTeb();
    struct call_batch *batch = teb->glReserved1[WINE_GL_RESERVED_CALL_BATCH];
    struct object_cache_entry *entry;

    if (!batch || !*handle || !teb->glCurrentRC || batch->object_context != teb->glCurrentRC ||
        batch->object_generation != ReadNoFence( &object_generation ))
        return alloc_map_context_object_slow( type, handle, extension );
    entry = &batch->objects[(*handle + type * 0x9d) % OBJECT_CACHE_SIZE];
    if (entry->key != (type | batch->object_epoch << 8) || entry->client != *handle)
        return alloc_map_context_object_slow( type, handle, extension );
    *handle = entry->host;
    return TRUE;
}

#else

static inline BOOL alloc_map_context_object( enum object_type type, GLuint *handle, BOOL extension )
{
    return alloc_map_context_object_slow( type, handle, extension );
}

#endif

#endif /* __WINE_OPENGL32_PRIVATE_H */
