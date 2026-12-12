#!/usr/bin/env python3
"""opengl32's thunks against what they replaced: alloc_map_context_object, and
set_context_attribute's remembered context.

The thunks of glBindTexture, glBindBufferARB, glBindProgramARB and the other
calls that take one object name called alloc_context_objects and then
map_context_objects; they now call alloc_map_context_object, which enters the
context's table once when the name has its object. This builds the functions
as dlls/opengl32/wgl.c has them, over stand-ins for the context, the unix side
and Wine's debug macros, and drives the two ways through the same random
binds, generations and deletions of names, in two worlds that start the same,
for each kind of context alloc_context_objects tells apart. Every bind must end
the same: whether the thunk returns early, the name it passes on, the errors
and the objects it creates, and the tables afterwards.

A 32-bit thread keeps the objects its binds found last in its call batch
(private.h, OBJECT_CACHE_SIZE): the binds take the same way with it, and a
bind that finds its name there must give what the table would, whether the
thunk found it in its own code (private.h, alloc_map_context_object) or
wgl.c's alloc_map_context_object_slow did. Every change
to a table, a context or the lists it uses must empty it; another context
current must not find the first one's objects; and its epochs coming round
again must not bring back an entry from the last time.

set_context_attribute( -1 ), which nearly every thunk calls, returns at once
for a context whose state it no longer tracks, which it remembers in the TEB
(in the thunk's own code, private.h; set_context_attribute_slow otherwise),
and so does an attribute it does not track: it must still look the context
up for its first such call, after another context became current, and for an
attribute it tracks, which must still be written."""
import os
import pathlib
import re
import shutil
import subprocess
import tempfile

root = pathlib.Path(__file__).resolve().parents[2]
wgl = (root / 'dlls/opengl32/wgl.c').read_text()
thunks = (root / 'dlls/opengl32/thunks.c').read_text()
generator = (root / 'dlls/opengl32/make_opengl').read_text()
private = (root / 'dlls/opengl32/private.h').read_text()


def between(start, end):
    return wgl[wgl.index(start):wgl.index(end, wgl.index(start))]


# The generated thunks: every single-name check is the combined one, with the
# name passed on as it comes back, and nothing reads the name in between.
singles = re.findall(r'if \(!alloc_map_context_object\( (\w+), &(\w+), (TRUE|FALSE) \)\) return[^;]*;\n', thunks)
assert len(singles) > 200, len(singles)
assert not re.search(r'alloc_context_objects\( \w+, 1, &', thunks)
for match in re.finditer(r'if \(!alloc_map_context_object\( \w+, &(\w+), \w+ \)\) return[^;]*;\n', thunks):
    name = match.group(1)
    rest = thunks[match.end():]
    assign = rest.index(f'    args.{name} = {name};\n')
    assert not re.search(r'\b' + name + r'\b', rest[:assign]), name
assert 'alloc_map_context_object( $map_type, &$pname, $alloc )' in generator

# set_context_attribute's context is forgotten where the current one changes,
# which is in one place only.
make_current = between('BOOL WINAPI wglMakeContextCurrentARB(', 'BOOL WINAPI wglShareLists(')
assert re.findall(r'glCurrentRC = ', wgl) == ['glCurrentRC = '] and 'teb->glCurrentRC = handle;' in make_current
forget = re.search(r'\n(    if \(teb->glReserved1\[WINE_GL_RESERVED_UNTRACKED_RC\] != handle\)\n'
                   r'        teb->glReserved1\[WINE_GL_RESERVED_UNTRACKED_RC\] = NULL;\n)', make_current)
assert forget, 'wglMakeContextCurrentARB must forget set_context_attribute\'s context when another becomes current'
forget = forget.group(1)
assert make_current.index('teb->glCurrentRC = handle;') < make_current.index(forget)
for path in (root / 'dlls').rglob('*.c'):
    if path.parent.name != 'opengl32' and 'glCurrentRC' in path.read_text(errors='replace'):
        assert not re.search(r'glCurrentRC\s*=[^=]', path.read_text(errors='replace')), path

# Everything that changes what a name stands for says so: the table entries
# are written in set_object and del_object only, and a context, its lists
# and their sharing change in the places named.
assert len(re.findall(r'\bids\[\w+ % L3_COUNT\] = ', wgl)) == 2 and len(re.findall(r'\*object = 0;', wgl)) == 2
for function, after in (('static GLuint set_object(', '    ids[client_id % L3_COUNT] = host_id;\n    objects_changed();\n'),
                        ('static GLuint del_object(', ' return -1;\n    objects_changed();\n'),
                        ('static void display_lists_release(', '    objects_changed();\n    for (UINT i = 0; i < OBJ_TYPE_COUNT; i++)\n'
                                                                '        free_object_table('),
                        ('static struct handle_entry *alloc_client_context(', 'display_lists_create())) goto failed;\n'
                                                                              '    objects_changed();\n'),
                        ('static void free_client_context(', '    objects_changed();\n    free_handle( &contexts, ptr );\n'),
                        ('BOOL WINAPI wglShareLists(', '    lists = InterlockedExchangePointer( (void *)&dst_context->lists, lists );\n'
                                                       '    objects_changed();\n')):
    body = re.search(re.escape(function) + r'.*?\n}\n', wgl, re.S).group(0)
    assert after in body, function
assert wgl.count('objects_changed();') == 6
# The thread reads the count before it looks at the table: a change made
# meanwhile empties what it keeps at its next bind.
bind = between('BOOL alloc_map_context_object_slow(', 'static GLuint get_pname_object_type(')
assert bind.index('ReadNoFence( &object_generation )') < bind.index('get_current_context()') < bind.index('entry->host = host_id;')
assert 'batch->object_epoch = 1;' in between('NTSTATUS defer_call_slow(', '\n}\n')

tables = (between('#define L1_COUNT', '#define MAKE_OBJECT_CALL') +
          between('static void init_object_table(', 'struct display_lists\n{'))
copy = between('/* A copy of a few bytes', 'static CRITICAL_SECTION wgl_cs;')
batch = (re.search(r'#define WINE_GL_RESERVED_CALL_BATCH +\d+\n', private).group(0) +
         re.search(r'#define PROGRAM_ENV_KEPT +\d+\n', private).group(0) +
         private[private.index('#define OBJECT_CACHE_SIZE'):private.index('};\n', private.index('struct call_batch\n{')) + 3])
objects = between('static struct object_table *get_object_table(', 'static GLuint get_pname_object_type(')
attributes = between('static const struct context_attribute_desc *find_context_attribute(',
                     '/***********************************************************************\n *      wglCopyContext')
# An untracked context returns at once for an attribute the table does not
# have: GL_FRAMEBUFFER is not in it, nor are the two it stands for, which it
# would set otherwise. The table is sorted before the first lookup, which is
# a binary search by hand, not bsearch.
table = re.findall(r'CONTEXT_ATTRIBUTE_DESC\( (\w+), (\w+), ', between('static struct context_attribute_desc context_attributes[]', '};'))
assert len(table) > 15 and not [n for _, n in table if 'FRAMEBUFFER' in n], table
assert 'qsort( context_attributes, ARRAY_SIZE(context_attributes), sizeof(*context_attributes), compare_context_attributes );' in wgl
assert 'bsearch(' not in attributes and 'memcpy(' not in attributes
reserved = re.search(r'#define WINE_GL_RESERVED_UNTRACKED_RC +\d+\n', private).group(0)
assert not re.search(r'#define WINE_GL_RESERVED_UNTRACKED_RC', wgl)
# The thunks' own halves of the two (private.h): the bind's cache lookup, and
# the attribute -1 on a context that gave up tracking.
fast_bind = private[private.index('static inline BOOL alloc_map_context_object( enum object_type type, GLuint *handle, BOOL extension )\n{\n    TEB'):]
fast_bind = fast_bind[:fast_bind.index('\n}\n') + 3]
assert 'entry = &batch->objects[(*handle + type * 0x9d) % OBJECT_CACHE_SIZE];' in fast_bind
assert 'entry = &batch->objects[(*handle + type * 0x9d) % OBJECT_CACHE_SIZE];' in bind
assert 'batch->object_generation != ReadNoFence( &object_generation )' in fast_bind
fast_attribute = private[private.index('static inline void set_context_attribute( GLenum name, const void *value, size_t size )'):]
fast_attribute = fast_attribute[:fast_attribute.index('\n}\n') + 3]

fixture = r'''
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef int BOOL; typedef unsigned int UINT; typedef unsigned int GLuint; typedef unsigned int GLenum;
typedef int LONG; typedef unsigned int GLbitfield; typedef void *HGLRC; typedef int SRWLOCK; typedef float GLfloat;
#define TRUE 1
#define FALSE 0
#define TRACE(...) do {} while (0)
#define WARN(...) do {} while (0)
#define ERR(...) do {} while (0)
#define InitializeSRWLock(l) (*(l) = 0)
#define AcquireSRWLockExclusive(l) (assert(!*(l)), *(l) = -1)
#define ReleaseSRWLockExclusive(l) (*(l) = 0)
#define AcquireSRWLockShared(l) (assert(*(l) >= 0), ++*(l))
#define ReleaseSRWLockShared(l) (--*(l))
#define InterlockedExchange(p, v) __atomic_exchange_n(p, v, __ATOMIC_SEQ_CST)
#define InterlockedIncrement(p) __atomic_add_fetch(p, 1, __ATOMIC_SEQ_CST)
#define ReadNoFence(p) __atomic_load_n(p, __ATOMIC_RELAXED)
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define min(a, b) ((a) < (b) ? (a) : (b))
#define GL_INVALID_OPERATION 0x0502
#define GL_ARB_compatibility 0
#define GL_CONTEXT_FLAG_FORWARD_COMPATIBLE_BIT 0x1
#define WGL_CONTEXT_CORE_PROFILE_BIT_ARB 0x1
#define GL_FRAMEBUFFER 0x8d40
#define GL_READ_FRAMEBUFFER 0x8ca8
#define GL_DRAW_FRAMEBUFFER 0x8ca9
#define GL_DEPTH_FUNC 0x0b74
#define GL_SHADE_MODEL 0x0b54
#define GL_DEPTH_BUFFER_BIT 0x100
#define GL_LIGHTING_BIT 0x40
#define GL_BLEND 0x0be2
enum object_type { OBJ_TYPE_BUFFER, OBJ_TYPE_DISPLAY_LIST, OBJ_TYPE_FRAMEBUFFER, OBJ_TYPE_MEMORY, OBJ_TYPE_PATH,
                   OBJ_TYPE_PROGRAM, OBJ_TYPE_RENDERBUFFER, OBJ_TYPE_SAMPLER, OBJ_TYPE_SEMAPHORE, OBJ_TYPE_SHADER,
                   OBJ_TYPE_SHADER_ATI, OBJ_TYPE_SHADER_EXT, OBJ_TYPE_TEXTURE, OBJ_TYPE_COUNT };
static const char *debugstr_object_type( enum object_type type ) { (void)type; return ""; }
typedef struct { HGLRC glCurrentRC; void *glReserved1[29]; } TEB;
static TEB teb_of_thread;
static TEB *NtCurrentTeb(void) { return &teb_of_thread; }
''' + copy + batch

objects_fixture = fixture + tables + r'''
struct opengl_client_context { int major_version, minor_version, profile_mask, context_flags; unsigned char *extensions; };
struct display_lists { LONG modified, shared, busy; struct object_table tables[OBJ_TYPE_COUNT]; };
struct context { struct opengl_client_context base; struct display_lists *lists; };
struct world { struct context context; struct display_lists lists; unsigned char extensions[1];
               GLuint next_host; int errors, created; };
static struct world worlds[2], *current;
static long lookups;     /* of the current context: what a bind found in the thread's cache skips */
static struct context *get_current_context(void) { lookups++; return current ? &current->context : NULL; }
static void set_gl_error( GLenum error ) { assert( error == GL_INVALID_OPERATION ); current->errors++; }
static GLuint create_object( enum object_type type ) { (void)type; current->created++; return 0x40000000 + ++current->next_host; }
''' + objects + fast_bind + r'''
static unsigned long long seed = 0x9e3779b97f4a7c15ull;
static unsigned int rnd( unsigned int n ) { seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17; return (unsigned int)(seed % n); }

static struct call_batch thread_batch;

static void setup( int kind )
{
    /* As the program makes them: new contexts, the second current. */
    teb_of_thread.glReserved1[WINE_GL_RESERVED_CALL_BATCH] = &thread_batch;
    teb_of_thread.glCurrentRC = (HGLRC)(uintptr_t)(0x10 + kind);
    for (int w = 0; w < 2; w++)
    {
        struct world *world = worlds + w;
        memset( world, 0, sizeof(*world) );
        for (UINT i = 0; i < OBJ_TYPE_COUNT; i++)
        {
            /* as display_lists_create sets them up */
            init_object_table( world->lists.tables + i, i );
            world->lists.tables[i].shared = &world->lists.shared;
            world->lists.tables[i].busy = &world->lists.busy;
        }
        world->context.lists = &world->lists;
        world->context.base.extensions = world->extensions;
        /* compatibility 2.1, core 3.2, forward-compatible 3.0, 3.1 without ARB_compatibility */
        static const int versions[4][3] = { { 2, 1, 0 }, { 3, 2, 1 }, { 3, 0, 0 }, { 3, 1, 0 } };
        world->context.base.major_version = versions[kind][0];
        world->context.base.minor_version = versions[kind][1];
        world->context.base.profile_mask = versions[kind][2];
        world->context.base.context_flags = kind == 2;
        objects_changed();       /* as alloc_client_context does */
    }
}

/* One bind each way: the same outcome. A hit is a bind that did not look up
 * the context. */
static long hits;
static int bind_both( int kind, int step, enum object_type type, GLuint name, BOOL extension )
{
    GLuint old_name = name, old_args = 0xdeadbeef, new_name = name, new_args = 0xdeadbeef;
    BOOL old_went_on, new_went_on;
    long before;

    /* as the thunk was */
    current = worlds;
    old_went_on = alloc_context_objects( type, 1, &old_name, extension );
    if (old_went_on) old_args = *map_context_objects( type, 1, &old_name );

    /* as it is */
    current = worlds + 1;
    before = lookups;
    new_went_on = alloc_map_context_object( type, &new_name, extension );
    if (new_went_on) new_args = new_name;
    if (lookups == before) { assert( name && new_went_on ); hits++; }

    if (old_went_on != new_went_on || old_args != new_args ||
        worlds[0].errors != worlds[1].errors || worlds[0].created != worlds[1].created)
    {
        fprintf( stderr, "context %d step %d type %d name %#x extension %d: went on %d/%d, passed %#x/%#x, "
                 "errors %d/%d, created %d/%d\n", kind, step, type, name, extension, old_went_on, new_went_on,
                 old_args, new_args, worlds[0].errors, worlds[1].errors, worlds[0].created, worlds[1].created );
        exit( 1 );
    }
    return new_went_on;
}

/* A bind in world w only, with the context current as hrc. */
static GLuint bind_in( int w, HGLRC hrc, enum object_type type, GLuint name, long *looked_up )
{
    long before = lookups;
    current = worlds + w;
    teb_of_thread.glCurrentRC = hrc;
    assert( alloc_map_context_object( type, &name, TRUE ) );
    *looked_up = lookups - before;
    return name;
}

/* Two contexts current in turn in the thread, each with its own lists. */
static void two_contexts(void)
{
    HGLRC a = (HGLRC)0x101, b = (HGLRC)0x102;
    GLuint got, host;
    long looked;

    setup( 0 );
    /* Framebuffers have client names of their own: name 1 is a different
     * object in each. */
    current = worlds; teb_of_thread.glCurrentRC = a;
    host = 0x500; put_context_objects( OBJ_TYPE_FRAMEBUFFER, 1, &host ); assert( host == 1 );
    current = worlds + 1; teb_of_thread.glCurrentRC = b;
    host = 0x600; put_context_objects( OBJ_TYPE_FRAMEBUFFER, 1, &host ); assert( host == 1 );

    got = bind_in( 0, a, OBJ_TYPE_FRAMEBUFFER, 1, &looked ); assert( got == 0x500 && looked );
    got = bind_in( 0, a, OBJ_TYPE_FRAMEBUFFER, 1, &looked ); assert( got == 0x500 && !looked );
    got = bind_in( 1, b, OBJ_TYPE_FRAMEBUFFER, 1, &looked ); assert( got == 0x600 && looked );
    got = bind_in( 1, b, OBJ_TYPE_FRAMEBUFFER, 1, &looked ); assert( got == 0x600 && !looked );
    got = bind_in( 0, a, OBJ_TYPE_FRAMEBUFFER, 1, &looked ); assert( got == 0x500 && looked );
    /* Another type of the same name is not the framebuffer: a renderbuffer
     * that name 1 makes, which empties what was kept. */
    got = bind_in( 0, a, OBJ_TYPE_RENDERBUFFER, 1, &looked ); assert( got != 0x500 && looked );
    got = bind_in( 0, a, OBJ_TYPE_FRAMEBUFFER, 1, &looked ); assert( got == 0x500 && looked );
    got = bind_in( 0, a, OBJ_TYPE_RENDERBUFFER, 1, &looked ); assert( got != 0x500 && looked );
    got = bind_in( 0, a, OBJ_TYPE_RENDERBUFFER, 1, &looked ); assert( got != 0x500 && !looked );

    /* Deleted and its name given to another object: the new one. */
    got = bind_in( 0, a, OBJ_TYPE_FRAMEBUFFER, 1, &looked ); assert( got == 0x500 && !looked );
    got = 1; del_context_objects( OBJ_TYPE_FRAMEBUFFER, 1, &got );
    host = 0x501; put_context_objects( OBJ_TYPE_FRAMEBUFFER, 1, &host ); assert( host == 1 );
    got = bind_in( 0, a, OBJ_TYPE_FRAMEBUFFER, 1, &looked ); assert( got == 0x501 && looked );

    /* The epochs come round again: what was kept the last time epoch 1 was
     * is not found. */
    thread_batch.object_epoch = 0;
    objects_changed();
    got = bind_in( 0, a, OBJ_TYPE_FRAMEBUFFER, 1, &looked ); assert( got == 0x501 && looked );
    assert( thread_batch.object_epoch == 1 );
    got = 1; del_context_objects( OBJ_TYPE_FRAMEBUFFER, 1, &got );
    host = 0x502; put_context_objects( OBJ_TYPE_FRAMEBUFFER, 1, &host ); assert( host == 1 );
    thread_batch.object_epoch = (1u << 24) - 1;
    got = bind_in( 0, a, OBJ_TYPE_FRAMEBUFFER, 1, &looked ); assert( got == 0x502 && looked );
    assert( thread_batch.object_epoch == 1 );
    got = bind_in( 0, a, OBJ_TYPE_FRAMEBUFFER, 1, &looked ); assert( got == 0x502 && !looked );

    /* Name 0 and no batch: as before, through the context. */
    got = bind_in( 0, a, OBJ_TYPE_TEXTURE, 0, &looked ); assert( got == 0 && looked );
    teb_of_thread.glReserved1[WINE_GL_RESERVED_CALL_BATCH] = NULL;
    got = bind_in( 0, a, OBJ_TYPE_FRAMEBUFFER, 1, &looked ); assert( got == 0x502 && looked );
    got = bind_in( 0, a, OBJ_TYPE_FRAMEBUFFER, 1, &looked ); assert( got == 0x502 && looked );
    teb_of_thread.glReserved1[WINE_GL_RESERVED_CALL_BATCH] = &thread_batch;
    /* No context current: nothing kept is used. */
    current = NULL; teb_of_thread.glCurrentRC = NULL;
    got = 1; assert( alloc_map_context_object( OBJ_TYPE_FRAMEBUFFER, &got, TRUE ) && got == 1 );

    for (int w = 0; w < 2; w++)
        for (UINT type = 0; type < OBJ_TYPE_COUNT; type++)
        {
            free_object_ids( worlds[w].lists.tables + type, worlds[w].lists.tables[type].host_ids, NULL );
            free_object_ids( worlds[w].lists.tables + type, worlds[w].lists.tables[type].client_ids, NULL );
        }
}

int main( void )
{
    static GLuint names[OBJ_TYPE_COUNT][64];
    long binds = 0, early = 0, made = 0;

    for (int kind = 0; kind < 4; kind++)
    {
        int count[OBJ_TYPE_COUNT] = {0};

        setup( kind );
        for (int step = 0; step < 60000; step++)
        {
            enum object_type type = rnd( OBJ_TYPE_COUNT );
            UINT op = rnd( 10 );
            GLuint name;

            if (op == 0 && type != OBJ_TYPE_MEMORY && type != OBJ_TYPE_SHADER)
            {
                /* glGen*: a host name, the same in both worlds */
                GLuint host = 0x1000 + step, got[2];
                for (int w = 0; w < 2; w++)
                {
                    current = worlds + w;
                    got[w] = host;
                    put_context_objects( type, 1, &got[w] );
                }
                assert( got[0] == got[1] );
                if (got[0] && count[type] < 64) names[type][count[type]++] = got[0];
                continue;
            }
            if (op == 1 && count[type])
            {
                GLuint del[2];
                name = names[type][rnd( count[type] )];
                for (int w = 0; w < 2; w++) { current = worlds + w; del[w] = name; del_context_objects( type, 1, &del[w] ); }
                assert( del[0] == del[1] );
                continue;
            }

            if (op == 2 && rnd( 8 ) == 0)
            {
                /* The thread's current context under another handle for a
                 * while (two_contexts has two of them), then this one again:
                 * each time, what the thread kept is of the other. */
                teb_of_thread.glCurrentRC = (HGLRC)(uintptr_t)(teb_of_thread.glCurrentRC == (HGLRC)(uintptr_t)(0x10 + kind)
                                                                ? 0x20 + kind : 0x10 + kind);
                continue;
            }

            switch (rnd( 4 ))
            {
            case 0: name = 0; break;
            case 1: name = count[type] ? names[type][rnd( count[type] )] : 1; break;
            case 2: name = 1 + rnd( 40 ); break;
            default: name = rnd( 1u << 18 ); break;   /* across several id blocks */
            }
            BOOL went_on = bind_both( kind, step, type, name, rnd( 2 ) );
            binds++;
            early += !went_on;
            if (worlds[1].created > made) made = worlds[1].created;
        }
        /* A frame's binds: the names the program has, again and again, with
         * nothing changed in between but what a bind of a deleted name makes. */
        long frame_hits = hits;
        for (int step = 0; step < 20000; step++)
        {
            enum object_type type = rnd( OBJ_TYPE_COUNT );
            if (!count[type]) continue;
            bind_both( kind, step, type, names[type][rnd( min( count[type], 8 ) )], TRUE );
            binds++;
        }
        assert( hits - frame_hits > 10000 );
        for (UINT type = 0; type < OBJ_TYPE_COUNT; type++)
        {
            struct object_table *a = worlds[0].lists.tables + type, *b = worlds[1].lists.tables + type;
            assert( a->implicit == b->implicit && a->min_free == b->min_free && !a->lock && !b->lock );
            for (GLuint id = 0; id < (1u << 18); id++)
                assert( get_object( a, id, TRUE ) == get_object( b, id, TRUE ) );
        }
        assert( !worlds[0].lists.busy && !worlds[1].lists.busy );
        for (int w = 0; w < 2; w++)
            for (UINT type = 0; type < OBJ_TYPE_COUNT; type++)
            {
                free_object_ids( worlds[w].lists.tables + type, worlds[w].lists.tables[type].host_ids, NULL );
                free_object_ids( worlds[w].lists.tables + type, worlds[w].lists.tables[type].client_ids, NULL );
            }
    }
    two_contexts();
    printf( "%ld binds the same both ways in 4 kinds of context (%ld refused, objects created on the way, "
            "%ld found in the thread's cache), two contexts in turn", binds, early, hits );
    return 0;
}
'''

attributes_fixture = fixture + reserved + r'''
struct context { GLbitfield used; GLenum depth_func; GLenum shade_model; };
struct context_attribute_desc { GLenum name; GLbitfield bit; UINT offset; UINT size; };
static const struct context_attribute_desc context_attributes[] =
{
    { GL_SHADE_MODEL, GL_LIGHTING_BIT, offsetof(struct context, shade_model), sizeof(GLenum) },
    { GL_DEPTH_FUNC, GL_DEPTH_BUFFER_BIT, offsetof(struct context, depth_func), sizeof(GLenum) },
};
static int compare_context_attributes( const void *v1, const void *v2 )
{
    const struct context_attribute_desc *a1 = v1, *a2 = v2;
    return (int)a1->name - (int)a2->name;
}
static struct context contexts[3];
static int lookups;
static struct context *get_current_context(void)
{
    HGLRC current = NtCurrentTeb()->glCurrentRC;
    lookups++;
    return current ? &contexts[(uintptr_t)current - 1] : NULL;
}
static void make_current( HGLRC handle )
{
    TEB *teb = NtCurrentTeb();
    teb->glCurrentRC = handle;
''' + forget + r'''}
void set_context_attribute_slow( GLenum name, const void *value, size_t size );
''' + fast_attribute + attributes + r'''
int main( void )
{
    static const GLenum const_less = 0x201, flat = 0x1d00;
    int i;

    set_context_attribute( -1, NULL, 0 );                    /* no context: nothing */
    make_current( (HGLRC)1 );
    set_context_attribute( GL_DEPTH_FUNC, &const_less, sizeof(const_less) );
    assert( contexts[0].used == GL_DEPTH_BUFFER_BIT && contexts[0].depth_func == const_less );
    set_context_attribute( -1, NULL, 0 );                    /* gives up tracking: looks it up */
    assert( contexts[0].used == (GLbitfield)-1 && lookups == 3 );
    for (i = 0; i < 1000; i++) set_context_attribute( -1, NULL, 0 );
    assert( lookups == 3 );                                  /* and never again */
    set_context_attribute( GL_SHADE_MODEL, &flat, sizeof(flat) );
    assert( contexts[0].shade_model == flat && lookups == 4 ); /* a tracked one is still written */

    make_current( (HGLRC)2 );                                /* another context: its own first call */
    set_context_attribute( -1, NULL, 0 );
    assert( contexts[1].used == (GLbitfield)-1 && lookups == 5 );
    set_context_attribute( -1, NULL, 0 );
    assert( lookups == 5 );

    make_current( (HGLRC)3 );                                /* a third, still tracked */
    set_context_attribute( GL_DEPTH_FUNC, &const_less, sizeof(const_less) );
    assert( contexts[2].used == GL_DEPTH_BUFFER_BIT && lookups == 6 );
    make_current( (HGLRC)1 );                                /* back: looked up once more */
    set_context_attribute( -1, NULL, 0 );
    set_context_attribute( -1, NULL, 0 );
    assert( lookups == 7 && contexts[2].used == GL_DEPTH_BUFFER_BIT );
    /* An attribute it does not track, untracked: nothing, and no lookup;
     * one it does track is still written. */
    set_context_attribute( GL_BLEND, &flat, sizeof(flat) );
    set_context_attribute( GL_FRAMEBUFFER, &flat, sizeof(flat) );
    assert( lookups == 7 );
    set_context_attribute( GL_DEPTH_FUNC, &flat, sizeof(flat) );
    assert( lookups == 8 && contexts[0].depth_func == flat );
    /* Tracked: an attribute it does not track gives up, once. */
    make_current( (HGLRC)3 );
    set_context_attribute( GL_BLEND, &flat, sizeof(flat) );
    assert( lookups == 9 && contexts[2].used == (GLbitfield)-1 );
    set_context_attribute( GL_BLEND, &flat, sizeof(flat) );
    set_context_attribute( -1, NULL, 0 );
    assert( lookups == 9 );
    make_current( NULL );
    set_context_attribute( -1, NULL, 0 );
    assert( lookups == 10 );
    for (i = 0; i < 2; i++) assert( find_context_attribute( context_attributes[i].name ) == &context_attributes[i] );
    assert( !find_context_attribute( 0 ) && !find_context_attribute( 0x0b60 ) && !find_context_attribute( -1 ) );
    printf( "the first unsupported attribute of a context looks it up, the next do not, a switch or a tracked one does" );
    return 0;
}
'''

# The search over tables of the real one's size and around it, sorted as
# DllMain sorts it: every name is found where it is, and no other.
search_fixture = fixture + r'''
struct context_attribute_desc { GLenum name; GLbitfield bit; UINT offset; UINT size; };
static const struct context_attribute_desc *context_attributes;
#undef ARRAY_SIZE
static UINT attribute_count;
#define ARRAY_SIZE(a) attribute_count
''' + attributes[:attributes.index('\n}\n') + 3] + r'''
static int compare( const void *v1, const void *v2 )
{
    const struct context_attribute_desc *a1 = v1, *a2 = v2;
    return (int)a1->name - (int)a2->name;
}
int main( void )
{
    static struct context_attribute_desc table[64];
    unsigned long long seed = 0x2545f4914f6cdd1dull;
    int searches = 0;
    for (UINT count = 0; count < 64; count++)
        for (int round = 0; round < 50; round++)
        {
            for (UINT i = 0; i < count; i++)
            {
                seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17;
                table[i].name = 0x0b00 + 2 * (UINT)(seed % 0x8000);   /* even: the odd ones are never there */
                for (UINT j = 0; j < i; j++) if (table[j].name == table[i].name) { i--; break; }
            }
            qsort( table, count, sizeof(*table), compare );
            context_attributes = table;
            attribute_count = count;
            for (UINT i = 0; i < count; i++)
            {
                assert( find_context_attribute( table[i].name ) == &table[i] );
                assert( !find_context_attribute( table[i].name + 1 ) && !find_context_attribute( table[i].name - 1 ) );
                searches += 3;
            }
            assert( !find_context_attribute( 0 ) && !find_context_attribute( -1 ) );
        }
    printf( "%d searches of sorted tables of up to 63 attributes", searches );
    return 0;
}
'''

cc = os.environ.get('WINE_NX_HOST_CC') or shutil.which('clang') or 'cc'
out = []
with tempfile.TemporaryDirectory(prefix='wine-nx-gl-binds-') as directory:
    path = pathlib.Path(directory)
    for name, source in (('objects', objects_fixture), ('attributes', attributes_fixture), ('search', search_fixture)):
        (path / f'{name}.c').write_text(source)
        subprocess.run([cc, '-std=gnu11', '-g', '-O1', '-Wall', '-Werror', '-Wno-unused-function',
                        '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                        str(path / f'{name}.c'), '-o', str(path / name)], check=True)
        run = subprocess.run([str(path / name)], timeout=600, capture_output=True, text=True)
        if run.returncode:
            raise SystemExit(f'{name}: {run.stderr.strip()[-2000:]}')
        out.append(run.stdout)
print('opengl32 thunks: ' + '; '.join(out))
