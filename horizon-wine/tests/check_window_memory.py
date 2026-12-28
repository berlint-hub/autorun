#!/usr/bin/env python3
"""What windows and window classes leave behind in the Horizon server: nothing.

The handlers that create and destroy them run here with the real shared session
memory, and the test looks at a client's view of it, as win32u does: a closed
window is no window any more and its memory is used again, a class cannot go
while windows have it and is reported gone when it goes, and a thread or a
program that ends takes its own along and leaves the others' alone.
"""
from pathlib import Path
import os
import re
import shlex
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
source = (root / 'dlls/ntdll/unix/horizon.c').read_text()
client = (root / 'dlls/win32u/class.c').read_text()


def block(text, start):
    """From start to the brace that closes what it opens."""
    brace = text.index('{', start)
    depth, end = 1, brace + 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return text[start:end]


def structure(name):
    start = re.search(r'^(struct|union) %s\n\{' % name, source, re.M).start()
    return block(source, start) + ';\n'


def function(name, text=source):
    match = [m for m in re.finditer(r'^static [^\n;]*?\b%s\(' % name, text, re.M)
             if text.index('{', m.start()) < text.index(';', m.start())]
    return block(text, match[0].start()) + '\n\n'


def constants(pattern):
    return '\n'.join(re.findall(r'^#define (?:%s)\b.*$' % pattern, source, re.M)) + '\n'


fixture = r'''
#include <assert.h>
#include <pthread.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef unsigned long ULONG_PTR;
#define max(a, b) ((a) > (b) ? (a) : (b))
#define TRACE(...) do {} while (0)
static void horizon_trace( const char *fmt, ... ) { (void)fmt; }
'''
fixture += constants(r'HORIZON_STATUS_(?:SUCCESS|INVALID_HANDLE|INVALID_PARAMETER|NO_MEMORY|ACCESS_DENIED)|'
                     r'HORIZON_(?:FIRST|LAST|MAX)_USER_HANDLES?|HORIZON_MAX_ATOM_LEN|HORIZON_SESSION_MAPPING_SIZE|'
                     r'HORIZON_DESKTOP_ATOM|HORIZON_NTUSER_\w+')
fixture += ''.join(structure(name) for name in (
    'horizon_ratio', 'horizon_obj_locator', 'horizon_server_request_header', 'horizon_server_reply_header',
    'horizon_create_window_request', 'horizon_create_window_reply', 'horizon_destroy_window_request',
    'horizon_rectangle', 'horizon_create_class_request', 'horizon_create_class_reply',
    'horizon_destroy_class_request', 'horizon_destroy_class_reply', 'horizon_user_entry',
    'horizon_shared_cursor', 'horizon_desktop_shm', 'horizon_input_shm', 'horizon_class_info',
    'horizon_class_shm', 'horizon_window_info', 'horizon_window_shm', 'horizon_queue_shm',
    'horizon_object_shm', 'horizon_shared_object', 'horizon_session_shm', 'horizon_atom_entry',
    'horizon_user_class', 'horizon_window_property', 'horizon_user_window', 'horizon_session_view'))
fixture += r'''
enum { HORIZON_SERVER_OBJECT_DESKTOP = 1 };
struct horizon_server_connection { unsigned int pid, tid; int reply_fd; };
struct horizon_server_object { unsigned int desktop_top_window, desktop_msg_window; };
static pthread_mutex_t horizon_server_objects_mutex = PTHREAD_MUTEX_INITIALIZER;
static unsigned int horizon_server_root_pid = 1;
static struct horizon_server_connection *horizon_server_current;
static unsigned char *horizon_session_data;
static unsigned long long horizon_session_used = sizeof(struct horizon_session_shm);
static unsigned long long horizon_session_next_id;
static unsigned int horizon_user_handle_count;
static unsigned int horizon_next_atom = 0xc000;
static struct horizon_atom_entry *horizon_atoms;
static struct horizon_user_class *horizon_classes;
static struct horizon_user_window *horizon_windows;
static struct horizon_session_view *horizon_session_views;
static int horizon_posted_messages, horizon_timers, horizon_clipboard;
static struct horizon_input_shm input_state;
static struct horizon_server_object desktop_object;
static unsigned int refreshed, replies, attached;
static unsigned char reply_data[256];

/* The one view there is, which is all a client can see. */
static unsigned char *view_data;

static unsigned int horizon_server_ensure_session_locked( void )
{
    if (horizon_session_data) return HORIZON_STATUS_SUCCESS;
    assert( (horizon_session_data = calloc( 1, HORIZON_SESSION_MAPPING_SIZE )) );
    assert( (view_data = calloc( 1, HORIZON_SESSION_MAPPING_SIZE )) );
    assert( (horizon_session_views = calloc( 1, sizeof(*horizon_session_views) )) );
    horizon_session_views->base = (unsigned long)view_data;
    horizon_session_views->size = HORIZON_SESSION_MAPPING_SIZE;
    return HORIZON_STATUS_SUCCESS;
}
static unsigned int horizon_desktop_locked( struct horizon_server_connection *connection ) { (void)connection; return 4; }
static struct horizon_server_object *horizon_server_find_handle_object_locked( unsigned int handle, int type )
{ return handle == 4 && type == HORIZON_SERVER_OBJECT_DESKTOP ? &desktop_object : NULL; }
static void horizon_server_attach_parent_thread_locked( const struct horizon_user_window *window, int attach )
{ (void)window; if (attach) attached++; else { assert( attached ); attached--; } }
static void horizon_message_queue_drop( int *queue, unsigned int tid, unsigned int handle )
{ (void)queue; (void)tid; assert( handle ); }
static void horizon_win_timers_drop( int *timers, unsigned int tid, unsigned int handle )
{ (void)timers; (void)tid; assert( handle ); }
static int horizon_clip_window_destroyed( int *clipboard, unsigned int handle )
{ (void)clipboard; (void)handle; return 0; }
static void horizon_server_clipboard_notify_locked( void ) {}
static struct horizon_input_shm *horizon_server_input_shared_locked( unsigned int tid ) { (void)tid; return &input_state; }
static void horizon_server_set_caret_window_locked( struct horizon_input_shm *shm, unsigned int handle, int w, int h )
{ (void)w; (void)h; shm->caret = handle; }
static unsigned int horizon_server_flush_input_locked( struct horizon_input_shm *shm ) { (void)shm; return 0; }
static void horizon_server_refresh_queues_locked( void ) { refreshed++; }
static int horizon_server_write_reply( int fd, const void *reply, size_t size, const void *data, size_t data_size )
{
    (void)fd; (void)data;
    assert( size <= sizeof(reply_data) && !data_size );
    /* Nobody waits for the object lock while a reply is written. */
    assert( !pthread_mutex_trylock( &horizon_server_objects_mutex ) );
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    memcpy( reply_data, reply, size );
    replies++;
    return 0;
}
static int horizon_server_write_status( int fd, unsigned int status )
{
    struct horizon_server_reply_header header = { .error = status };
    return horizon_server_write_reply( fd, &header, sizeof(header), NULL, 0 );
}
'''
allocator = source[source.index('static unsigned long long horizon_server_shared_object_size('):]
allocator = allocator[:allocator.index('static struct horizon_shared_object *horizon_server_shared_object_locked(')]
fixture += function('horizon_server_flush_session_range_locked')
fixture += allocator
names = ['horizon_server_shared_object_locked', 'horizon_server_alloc_user_handle_locked',
         'horizon_server_free_user_handle_locked', 'horizon_server_handle_free_user_handle',
         'horizon_ascii_tolower', 'horizon_utf16_name_equals', 'horizon_utf16_name_equals_ascii',
         'horizon_utf16_from_ascii', 'horizon_server_find_atom_name_locked',
         'horizon_server_add_atom_locked', 'horizon_server_find_atom_locked', 'horizon_server_find_window_locked',
         'horizon_server_find_class_locked', 'horizon_server_remove_class_locked', 'horizon_server_is_desktop_class',
         'horizon_server_is_message_class', 'horizon_server_class_name_from_request_locked',
         'horizon_server_handle_create_class', 'horizon_server_handle_destroy_class',
         'horizon_server_class_private_size', 'horizon_server_class_wndproc', 'horizon_server_create_window_locked',
         'horizon_server_handle_create_window', 'horizon_server_remove_window_locked',
         'horizon_server_remove_thread_windows_locked', 'horizon_server_remove_process_windows_locked',
         'horizon_server_handle_destroy_window']
fixture += structure('horizon_free_user_handle_request')
fixture += ''.join(function(name) for name in names)

# win32u's own list of classes, which all programs in the runtime share.
fixture += r'''
typedef int BOOL; typedef unsigned int UINT; typedef unsigned int DWORD; typedef unsigned long UINT_PTR;
typedef void *HINSTANCE; typedef void *HICON;
typedef struct { unsigned short Length; const char *Buffer; } UNICODE_STRING;
typedef struct horizon_shared_object shared_object_t;
struct dce;
#define __SWITCH__
#include "wine/list.h"
static struct list class_list = LIST_INIT( class_list );
static const char *debugstr_us( const UNICODE_STRING *str ) { return str->Buffer; }
static DWORD client_pid;
static DWORD GetCurrentProcessId( void ) { return client_pid; }
static int user_locks, dead_read;
static void user_lock( void ) { user_locks++; }
static void user_unlock( void ) { user_locks--; }
'''
start = client.index('typedef struct tagCLASS\n')
fixture += client[start:client.index('} CLASS;', start)] + '} CLASS;\n'
fixture += r'''
struct client_class { CLASS class; const char *name; UINT_PTR instance; BOOL local, dead; };
static struct client_class *client_class( CLASS *class )
{
    struct client_class *ret = (struct client_class *)class;
    if (ret->dead) dead_read++;
    return ret;
}
static UINT_PTR get_class_instance( CLASS *class ) { return client_class( class )->instance; }
static BOOL class_name_matches( CLASS *class, UNICODE_STRING *name ) { return !strcmp( client_class( class )->name, name->Buffer ); }
static BOOL is_local_class( CLASS *class ) { return client_class( class )->local; }
''' + function('find_class', client).replace('TRACE( "%s %lx -> %p\\n", debugstr_us(name), instance, class );',
                                            '(void)debugstr_us;')

tests = r'''
/* What win32u's is_window and find_shared_session_object see. */
static struct horizon_user_entry *client_entry( unsigned int handle )
{
    struct horizon_user_entry *entry = ((struct horizon_session_shm *)view_data)->user_entries +
                                       (((handle & 0xffff) - HORIZON_FIRST_USER_HANDLE) >> 1);
    return entry->type == HORIZON_NTUSER_OBJ_WINDOW && entry->generation == handle >> 16 ? entry : NULL;
}

static struct horizon_shared_object *client_object( unsigned long long id, unsigned long long offset )
{
    struct horizon_shared_object *object = (struct horizon_shared_object *)(view_data + offset);
    assert( !(object->seq & 1) );
    return object->id == id ? object : NULL;
}

static struct horizon_server_connection connection( unsigned int pid, unsigned int tid )
{
    struct horizon_server_connection ret = { pid, tid, 0 };
    return ret;
}

struct class_reply { unsigned int error, atom; struct horizon_obj_locator locator; };

static struct class_reply create_class( unsigned int pid, const char *name, unsigned long long instance,
                                        unsigned int style, unsigned int fnid, unsigned int cls_extra,
                                        unsigned int win_extra, unsigned long long client_ptr )
{
    struct { struct horizon_class_info info; unsigned short name[64]; } data;
    struct horizon_server_connection from = connection( pid, pid * 4 );
    struct horizon_create_class_request request = { .fnid = fnid, .client_ptr = client_ptr };
    const struct horizon_create_class_reply *reply = (const void *)reply_data;
    struct class_reply ret;
    unsigned int len = strlen( name );

    memset( &data, 0, sizeof(data) );
    data.info.style = style;
    data.info.instance = instance;
    data.info.cls_extra = cls_extra;
    data.info.win_extra = win_extra;
    data.info.wndproc = client_ptr + 1;
    data.info.background = 0x1000 + (client_ptr & 0xfff);
    data.info.menu_name = client_ptr + 2;
    for (unsigned int i = 0; i < len; i++) data.name[i] = name[i];
    assert( !horizon_server_handle_create_class( &from, (const unsigned char *)&request, (const unsigned char *)&data,
                                                 sizeof(data.info) + 2 * len ) );
    ret.error = reply->header.error;
    ret.atom = reply->atom;
    ret.locator = reply->locator;
    return ret;
}

static unsigned int destroy_class( unsigned int pid, const char *name, unsigned long long instance,
                                   struct horizon_destroy_class_reply *reply )
{
    struct horizon_server_connection from = connection( pid, pid * 4 );
    struct horizon_destroy_class_request request = { .instance = instance };
    unsigned short wide[64];
    unsigned int len = strlen( name );

    for (unsigned int i = 0; i < len; i++) wide[i] = name[i];
    memset( reply_data, 0xee, sizeof(reply_data) );
    assert( !horizon_server_handle_destroy_class( &from, (const unsigned char *)&request, (const unsigned char *)wide,
                                                  2 * len ) );
    memcpy( reply, reply_data, sizeof(*reply) );
    return reply->header.error;
}

static unsigned int last_error;

static unsigned int create_window( unsigned int pid, unsigned int tid, unsigned int atom, unsigned long long instance,
                                   unsigned int parent )
{
    struct horizon_server_connection from = connection( pid, tid );
    struct horizon_create_window_request request = { .atom = atom, .class_instance = instance, .parent = parent };
    const struct horizon_create_window_reply *reply = (const void *)reply_data;

    horizon_server_current = &from;
    assert( !horizon_server_handle_create_window( &from, (const unsigned char *)&request, NULL, 0 ) );
    horizon_server_current = NULL;
    last_error = reply->header.error;
    assert( !last_error == !!reply->handle );
    return reply->handle;
}

static unsigned int destroy_window( unsigned int pid, unsigned int tid, unsigned int handle )
{
    struct horizon_server_connection from = connection( pid, tid );
    struct horizon_destroy_window_request request = { .handle = handle };

    assert( !horizon_server_handle_destroy_window( &from, (const unsigned char *)&request ) );
    return ((const struct horizon_server_reply_header *)reply_data)->error;
}

static unsigned int count_windows( void )
{
    unsigned int count = 0;
    for (struct horizon_user_window *window = horizon_windows; window; window = window->next) count++;
    return count;
}

/* Every object in use, by what the windows and classes say, apart from each other. */
static void check_layout( void )
{
    static unsigned char used[HORIZON_SESSION_MAPPING_SIZE];
    struct horizon_user_window *window;
    struct horizon_user_class *class;

    memset( used, 0, sizeof(used) );
    memset( used, 1, sizeof(struct horizon_session_shm) );
#define TAKE( locator, bytes ) do { \
        unsigned long long size = horizon_server_shared_object_size( bytes ); \
        assert( client_object( (locator).id, (locator).offset ) ); \
        assert( (locator).offset + size <= horizon_session_used ); \
        for (unsigned long long i = 0; i < size; i++) assert( !used[(locator).offset + i]++ ); \
    } while (0)
    for (window = horizon_windows; window; window = window->next)
    {
        struct horizon_user_entry *entry = client_entry( window->handle );
        assert( entry && entry->id == window->locator.id && entry->offset == window->locator.offset );
        assert( entry->pid == window->pid && entry->tid == window->tid );
        TAKE( window->locator, sizeof(struct horizon_window_shm) +
              client_object( window->locator.id, window->locator.offset )->shm.window.extra_size );
    }
    for (class = horizon_classes; class; class = class->next)
        TAKE( class->locator, offsetof( struct horizon_class_shm, extra ) + class->cls_extra );
#undef TAKE
}

static unsigned int random_state = 1;
static unsigned int rnd( unsigned int range )
{
    random_state = random_state * 1103515245 + 12345;
    return (random_state >> 8) % range;
}

int main( void )
{
    struct horizon_destroy_class_reply gone;
    struct class_reply desktop, message, edit, class, other;
    unsigned int window, child, handle, first, second, base, count = 0, live[64] = {0};
    unsigned long long used;

    /* The first program makes the builtin classes, then the server the desktop. */
    desktop = create_class( 1, "#32769", 0x70000000, 0, 0x8003, 0, 0, 0x100 );
    message = create_class( 1, "Message", 0x70000000, 0, 0x8001, 0, 0, 0x110 );
    edit = create_class( 1, "Edit", 0x70000000, 0, 0x800b, 0, 6, 0x120 );
    assert( !desktop.error && !message.error && !edit.error );
    {
        struct horizon_user_window *top;
        unsigned int atom = HORIZON_DESKTOP_ATOM;
        for (struct horizon_user_class *c = horizon_classes; c; c = c->next)
            if (c->atom == desktop.atom) c->atom = c->base_atom = atom;
        assert( !horizon_server_create_window_locked( 0, 0, atom, 0, 0, 0, 0, 0, 0, 0, &top ) );
        assert( desktop_object.desktop_top_window == top->handle && top->class && !top->class->pid );
    }
    base = count_windows();

    /* Far more windows than there is room for, one after the other. */
    class = create_class( 1, "Game", 0x400000, 0, 0, 0, 4, 0x200 );
    assert( !class.error );
    first = create_window( 1, 4, class.atom, 0x400000, 0 );
    assert( first && client_entry( first ) );
    assert( !destroy_window( 1, 4, first ) && !client_entry( first ) );
    used = horizon_session_used;
    for (unsigned int i = 0, last = first; i < 100000; i++, last = window)
    {
        struct horizon_obj_locator locator;

        window = create_window( 1, 4, class.atom, 0x400000, 0 );
        assert( window && window != last && client_entry( window ) && !client_entry( last ) );
        locator = horizon_windows->locator;
        assert( client_object( locator.id, locator.offset ) );
        /* What the last one kept here is not this one's. */
        for (unsigned int b = 0; b < 4; b++)
            assert( !client_object( locator.id, locator.offset )->shm.window.extra[b] );
        memset( horizon_server_shared_object_locked( locator )->shm.window.extra, 0xa5, 4 );
        assert( !destroy_window( 1, 4, window ) );
        assert( !client_entry( window ) && !client_object( locator.id, locator.offset ) );
        assert( destroy_window( 1, 4, window ) == HORIZON_STATUS_INVALID_HANDLE );
    }
    assert( horizon_session_used == used && count_windows() == base );

    /* Many sizes, in any order, many alive at once: no two share memory. */
    {
        static const unsigned int extras[] = { 0, 4, 8, 40, 700, 1000, 4096 };
        struct class_reply classes[7];
        char name[16];

        for (unsigned int i = 0; i < 7; i++)
        {
            sprintf( name, "Extra%u", i );
            classes[i] = create_class( 1, name, 0x400000, 0, 0, extras[6 - i], extras[i], 0x300 + i * 16 );
            assert( !classes[i].error );
        }
        for (unsigned int i = 0; i < 20000; i++)
        {
            unsigned int slot = rnd( 64 );

            if (live[slot])
            {
                assert( !destroy_window( 1, 4 + slot % 3, live[slot] ) && !client_entry( live[slot] ) );
                live[slot] = 0;
                count--;
            }
            else
            {
                live[slot] = create_window( 1, 4 + slot % 3, classes[rnd( 7 )].atom, 0x400000, 0 );
                assert( live[slot] );
                count++;
            }
            if (!(i % 500)) check_layout();
        }
        assert( count_windows() == base + count );
        for (unsigned int slot = 0; slot < 64; slot++)
            if (live[slot]) assert( !destroy_window( 1, 4 + slot % 3, live[slot] ) );
        for (unsigned int i = 0; i < 7; i++)
        {
            sprintf( name, "Extra%u", i );
            assert( !destroy_class( 1, name, 0x400000, &gone ) );
        }
        check_layout();
    }

    /* A full mapping refuses one window and goes on when another has closed. */
    {
        unsigned int full = 0, handles[2000], entries;

        while ((window = create_window( 1, 4, class.atom, 0x400000, 0 )))
        {
            assert( full < 2000 );
            handles[full++] = window;
        }
        assert( last_error == HORIZON_STATUS_NO_MEMORY && full > 1000 );
        entries = horizon_user_handle_count;
        assert( !create_window( 1, 4, class.atom, 0x400000, 0 ) );
        assert( create_class( 1, "Late", 0x400000, 0, 0, 0, 0, 0x210 ).error == HORIZON_STATUS_NO_MEMORY );
        assert( horizon_user_handle_count == entries && count_windows() == base + full );
        assert( !destroy_window( 1, 4, handles[full / 2] ) );
        assert( (handles[full / 2] = create_window( 1, 4, class.atom, 0x400000, 0 )) );
        check_layout();
        assert( !destroy_window( 1, 4, 0 ) && count_windows() == base );
        for (unsigned int i = 0; i < full; i++) assert( !client_entry( handles[i] ) );
    }

    /* A class: not while a window has it, then once, with all the client keeps of it. */
    window = create_window( 1, 4, class.atom, 0x400000, 0 );
    second = create_window( 1, 8, class.atom, 0x400000, window );
    assert( window && second );
    assert( destroy_class( 1, "Game", 0x400000, &gone ) == 0xc0010584u && !gone.client_ptr );
    assert( !destroy_window( 1, 4, window ) );
    assert( destroy_class( 1, "Game", 0x400000, &gone ) == 0xc0010584u );
    assert( !destroy_window( 1, 8, second ) );
    assert( destroy_class( 1, "Game", 0x500000, &gone ) == 0xc0010583u );
    assert( destroy_class( 1, "Nothing", 0x400000, &gone ) == 0xc0010583u );
    assert( client_object( class.locator.id, class.locator.offset ) );
    assert( !destroy_class( 1, "Game", 0x400000, &gone ) );
    assert( gone.client_ptr == 0x200 && gone.background == 0x1200 && gone.menu_name == 0x202 );
    assert( !client_object( class.locator.id, class.locator.offset ) );
    assert( destroy_class( 1, "Game", 0x400000, &gone ) == 0xc0010583u && !gone.client_ptr );
    assert( !create_window( 1, 4, class.atom, 0x400000, 0 ) );
    used = horizon_session_used;
    for (unsigned int i = 0; i < 5000; i++)
    {
        class = create_class( 1, "Game", 0x400000, 0, 0, 0, 4, 0x220 );
        assert( !class.error && create_class( 1, "Game", 0x400000, 0, 0, 0, 4, 0x230 ).error == 0xc0010582u );
        assert( !destroy_class( 1, "Game", 0x400000, &gone ) && gone.client_ptr == 0x220 );
    }
    assert( horizon_session_used == used );

    /* A program's own class goes before a global one of its name, whichever came first. */
    class = create_class( 1, "Both", 0x400000, 0, 0, 0, 0, 0x240 );
    other = create_class( 1, "Both", 0x10000000, 0x4000, 0, 0, 0, 0x250 );
    assert( !class.error && !other.error );
    assert( create_window( 1, 4, class.atom, 0x400000, 0 ) );
    assert( horizon_windows->class->client_ptr == 0x240 );
    assert( create_window( 1, 4, class.atom, 0x600000, 0 ) );
    assert( horizon_windows->class->client_ptr == 0x250 );
    /* The low 16 bits of an instance do not count: LoadLibraryEx sets some. */
    assert( create_window( 1, 4, class.atom, 0x400002, 0 ) );
    assert( horizon_windows->class->client_ptr == 0x240 );
    assert( !destroy_window( 1, 4, 0 ) );

    /* Two programs with the same names at the same address, beside each other
     * and one after the other. */
    first = create_window( 1, 4, class.atom, 0x400000, 0 );
    for (unsigned int pid = 0x104; pid < 0x120; pid += 4)
    {
        class = create_class( pid, "Setup", 0x10000000, 0, 0, 0, 8, 0x1000 + pid );
        other = create_class( pid, "SysListView32", 0x20000000, 0x4000, 0, 0, 0, 0x2000 + pid );
        assert( !class.error && !other.error );
        assert( !create_class( pid + 0x100, "Setup", 0x10000000, 0, 0, 0, 0, 0x3000 + pid ).error );
        assert( !create_window( 1, 4, class.atom, 0x10000000, 0 ) );
        window = create_window( pid, pid + 1, class.atom, 0x10000000, 0 );
        assert( window && horizon_windows->class->client_ptr == 0x1000 + pid );
        child = create_window( pid, pid + 2, edit.atom, 0, window );
        assert( child && horizon_windows->class->client_ptr == 0x120 );
        handle = create_window( pid + 0x100, pid + 0x101, class.atom, 0x10000000, 0 );
        assert( handle && horizon_windows->class->client_ptr == 0x3000 + pid );
        /* The builtin classes are everyone's. */
        assert( destroy_class( pid, "Edit", 0, &gone ) == 0xc0010583u );
        /* It makes a menu, one of its threads is terminated, then it ends. */
        assert( !horizon_server_alloc_user_handle_locked( 2, (struct horizon_obj_locator){0}, pid, pid + 1, &second ) );
        horizon_server_remove_thread_windows_locked( pid + 2 );
        assert( !client_entry( child ) && client_entry( window ) && client_entry( handle ) );
        horizon_server_remove_process_windows_locked( pid );
        assert( !client_entry( window ) && client_entry( handle ) && client_entry( first ) );
        assert( horizon_server_free_user_handle_locked( second, 2 ) == HORIZON_STATUS_INVALID_HANDLE );
        assert( !client_object( class.locator.id, class.locator.offset ) &&
                !client_object( other.locator.id, other.locator.offset ) );
        check_layout();
        horizon_server_remove_process_windows_locked( pid + 0x100 );
        assert( count_windows() == base + 1 && client_entry( first ) );
    }
    assert( create_window( 0x200, 0x201, edit.atom, 0, 0 ) );
    horizon_server_remove_process_windows_locked( 0x200 );
    assert( !destroy_window( 1, 4, first ) && count_windows() == base && !attached );
    check_layout();

    /* The client's list: the same rule, and an ended program's class is not even looked into. */
    {
        struct client_class builtin = { .name = "Edit", .instance = 0x70000000 },
                            root = { .name = "Setup", .instance = 0x10000000, .local = 1 },
                            ended = { .name = "Setup", .instance = 0x10000000, .local = 1, .dead = 1 },
                            running = { .name = "Setup", .instance = 0x10000000, .local = 1 };
        UNICODE_STRING setup = { 10, "Setup" }, control = { 8, "Edit" };

        root.class.pid = 1;
        ended.class.pid = 0x104;
        running.class.pid = 0x108;
        list_add_head( &class_list, &builtin.class.entry );
        list_add_head( &class_list, &root.class.entry );
        list_add_head( &class_list, &running.class.entry );
        list_add_head( &class_list, &ended.class.entry );
        client_pid = 1;
        assert( find_class( (void *)0x10000000, &setup ) == &root.class && user_locks == 1 );
        client_pid = 0x108;
        assert( find_class( (void *)0x10000000, &setup ) == &running.class && user_locks == 2 );
        assert( find_class( NULL, &control ) == &builtin.class && user_locks == 3 );
        client_pid = 0x10c;
        assert( !find_class( (void *)0x10000000, &setup ) && user_locks == 3 );
        assert( find_class( NULL, &control ) == &builtin.class && !dead_read );
    }
    puts( "Windows and classes: 100000 windows in the room of a few, no memory shared, a closed window is none, "
          "a class goes when its last window has gone and is told of, and programs end with theirs only" );
    return 0;
}
'''

with tempfile.TemporaryDirectory(prefix='horizon-window-memory-') as directory:
    path = Path(directory)
    (path / 'windows.c').write_text(fixture + tests)
    compiler = shlex.split(os.environ.get('CC', 'cc'))
    subprocess.run(compiler + ['-std=gnu11', '-O1', '-g', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
                               '-fsanitize=address,undefined', '-fno-omit-frame-pointer', '-pthread',
                               '-I', str(root / 'include'), str(path / 'windows.c'), '-o', str(path / 'windows')],
                   check=True)
    subprocess.run([str(path / 'windows')], check=True, env={**os.environ, 'ASAN_OPTIONS': 'detect_leaks=0'})
