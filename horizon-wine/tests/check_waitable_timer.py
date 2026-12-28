#!/usr/bin/env python3
"""Run horizon.c's waitable timers against a clock the test moves by hand.

A timer is signalled when it expires, not when it is set. Need for Speed Most
Wanted paces its streaming thread with SetWaitableTimer and
WaitForSingleObject; signalling on the set returned every wait at once, 70000
times a second on one core, and the game lost its pacing and froze.

One set with a completion routine calls it: the thread that set the timer runs
it in an alertable wait (SleepEx), told when the timer was due. The routine
used to be left out of the server altogether, and such a wait never ended.
Cancelling a timer takes a call back that was not made yet, and leaves the
timer signalled if it was."""
from pathlib import Path
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
source = (root / 'dlls/ntdll/unix/horizon.c').read_text()


def function(name):
    m = re.search('^' + re.escape(name) + r'[^;{]*?\)\s*\n\{', source, re.M | re.S)
    assert m, name
    i = m.end()
    depth = 1
    while depth:
        depth += (source[i] == '{') - (source[i] == '}')
        i += 1
    return source[m.start():i] + '\n'


fixture = r'''
#include <assert.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define HORIZON_STATUS_SUCCESS 0
#define HORIZON_STATUS_NO_MEMORY 0xc0000017u
#define HORIZON_STATUS_INVALID_PARAMETER 0xc000000du
#define HORIZON_SELECT_ALERTABLE 1
#define HORIZON_USER_APC_MAX 512
#define HORIZON_STATUS_INVALID_HANDLE 0xc0000008u
#define HORIZON_CURRENT_THREAD_HANDLE 0xfffffffeu
#define max(a,b) ((a) > (b) ? (a) : (b))

typedef struct { long long QuadPart; } LARGE_INTEGER;
enum { HORIZON_SERVER_OBJECT_TIMER = 1, HORIZON_SERVER_OBJECT_MSG_QUEUE, HORIZON_SERVER_OBJECT_EVENT };

@APC@
struct horizon_server_object
{
    int type;
    unsigned int refs;
    struct { unsigned int tid; int terminated; } thread;
    struct horizon_user_apc *apc_first, *apc_last;
    int manual_reset;
    int signaled;
    long long timer_when;
    unsigned int timer_period;
    struct horizon_server_object *timer_thread;
    unsigned long long timer_routine, timer_arg;
    struct horizon_server_object *timer_next;
};
struct horizon_server_handle_entry
{
    struct horizon_server_handle_entry *next;
    unsigned int handle;
    struct horizon_server_object *object;
};
struct horizon_server_connection { int reply_fd; struct horizon_server_object *thread; };
struct horizon_set_timer_request { unsigned int handle; long long expire; unsigned long long callback, arg; int period; };
struct horizon_set_timer_reply { struct { unsigned int error; } header; int signaled; };
struct horizon_cancel_timer_request { unsigned int handle; };
struct horizon_cancel_timer_reply { struct { unsigned int error; } header; int signaled; };

static long long clock_ns100 = 130000000000000000LL;   /* an ordinary NT time */
static void NtQuerySystemTime( LARGE_INTEGER *now ) { now->QuadPart = clock_ns100; }
static void horizon_sync_notify_object_locked(struct horizon_server_object *o, int satisfy) { (void)o; (void)satisfy; }
static void horizon_sync_notify_legacy_locked( void ) {}

/* The thread that sets the timers, asleep in SleepEx( INFINITE, TRUE ). */
static struct horizon_server_object sleeper = { .refs = 1, .thread = { 8, 0 } };
struct horizon_select_request { unsigned int flags; };
struct horizon_sync_waiter
{
    struct horizon_server_connection *connection;
    const struct horizon_select_request *request;
    struct horizon_sync_waiter *next;
};
static struct horizon_server_connection connection = { 1, &sleeper };
static const struct horizon_select_request alertable = { HORIZON_SELECT_ALERTABLE };
static struct horizon_sync_waiter sleeping = { &connection, &alertable, NULL };
static struct horizon_sync_waiter *horizon_sync_waiters = &sleeping;
static unsigned int woken, freed;
static void horizon_sync_notify_locked( struct horizon_sync_waiter *waiter ) { assert( waiter == &sleeping ); woken++; }
static void horizon_server_free_object( struct horizon_server_object *object ) { assert( !object->refs ); freed++; }

static struct horizon_server_object objects[2];
static struct horizon_server_handle_entry entries[2] = {
    { &entries[1], 1, &objects[0] }, { NULL, 2, &objects[1] } };
static struct horizon_server_handle_entry *horizon_server_handles = entries;
static struct horizon_server_object *horizon_server_timers;

static struct horizon_server_handle_entry *horizon_server_find_handle_locked( unsigned int handle )
{
    struct horizon_server_handle_entry *entry;

    for (entry = horizon_server_handles; entry; entry = entry->next)
        if (entry->handle == handle) return entry;
    return NULL;
}

static unsigned int horizon_server_find_typed_object_locked( unsigned int handle, int type,
                                                             struct horizon_server_object **out )
{
    struct horizon_server_handle_entry *entry = horizon_server_find_handle_locked( handle );

    if (!entry || entry->object->type != type) return HORIZON_STATUS_INVALID_HANDLE;
    *out = entry->object;
    return HORIZON_STATUS_SUCCESS;
}

/* Both replies carry the same error and previous state. */
static struct horizon_set_timer_reply last_reply;
static int horizon_server_write_reply( int fd, const void *data, unsigned int size,
                                       const void *extra, unsigned int extra_size )
{
    (void)fd; (void)extra; (void)extra_size;
    assert( size == sizeof(last_reply) );
    memcpy( &last_reply, data, size );
    return 0;
}

static int pthread_mutex_lock( void *m ) { (void)m; return 0; }
static int pthread_mutex_unlock( void *m ) { (void)m; return 0; }
static int horizon_server_objects_mutex;
'''
fixture += '\n'.join(re.findall(r'^#define HORIZON_APC_(?:USER|CALL_SIZE) .*', source, re.M)) + '\n'
fixture = fixture.replace('@APC@', re.search(r'^struct horizon_user_apc\n\{.*?^\};', source, re.M | re.S).group(0))

for name in ['static void horizon_server_unlink_timer_locked(',
             'static void horizon_server_drop_timer_routine_locked(',
             'static unsigned int horizon_server_queue_user_apc_locked(',
             'static struct horizon_user_apc *horizon_server_take_user_apc_locked(',
             'static long long horizon_server_routine_timeout_locked(',
             'static void horizon_server_queue_timer_routine_locked(',
             'static void horizon_server_update_timers_locked(',
             'static int horizon_server_handle_polls_locked(',
             'static int horizon_server_handle_set_timer(',
             'static int horizon_server_handle_cancel_timer(']:
    fixture += function(name)

# The timer arms of the two switches, without the object types around them.
fixture += r'''
static int timer_is_signaled( const struct horizon_server_object *object ) { return object->signaled; }
static void timer_consume_signal( struct horizon_server_object *object )
{
    if (!object->manual_reset) object->signaled = 0;
}

static void set_routine( unsigned int handle, long long expire, int period, unsigned long long routine, unsigned long long arg )
{
    struct horizon_set_timer_request request = { handle, expire, routine, arg, period };

    horizon_server_handle_set_timer( &connection, (const unsigned char *)&request );
}

static void set_timer( unsigned int handle, long long expire, int period ) { set_routine( handle, expire, period, 0, 0 ); }

static void cancel_timer( unsigned int handle )
{
    struct horizon_cancel_timer_request request = { handle };

    horizon_server_handle_cancel_timer( &connection, (const unsigned char *)&request );
}

/* The call the sleeping thread is given next: of routine, for a timer due at when. */
static void called( unsigned long long routine, unsigned long long arg, long long when )
{
    struct horizon_user_apc *apc = horizon_server_take_user_apc_locked( &sleeper );
    unsigned long long args[4];
    unsigned int type;

    assert( apc && apc->size == HORIZON_APC_CALL_SIZE && apc->size >= 8 + sizeof(args) );
    memcpy( &type, apc->call, sizeof(type) );
    memcpy( args, apc->call + 8, sizeof(args) );  /* func, args[3] */
    assert( type == HORIZON_APC_USER && args[0] == routine && args[1] == arg );
    assert( args[2] == (unsigned int)when && args[3] == (unsigned int)(when >> 32) );
    free( apc );
}

static void run_after( long long time ) { clock_ns100 += time; horizon_server_update_timers_locked(); }

#define MS 10000LL
#define FOREVER 0x7fffffffffffffffLL

static void test_routines(void)
{
    static const unsigned char other[40] = { HORIZON_APC_USER, 0, 0, 0, 0, 0, 0, 0, 0x77 };
    struct horizon_user_apc *apc;
    long long due;

    /* The sleeping thread is woken for the routine once the timer is due, and
     * would have looked again by then. */
    woken = 0;
    set_routine( 1, -16 * MS, 0, 0x401000, 0x1234567890ULL );
    due = clock_ns100 + 16 * MS;
    assert( sleeper.refs == 2 && horizon_server_routine_timeout_locked( &sleeper, FOREVER ) == 16 * MS );
    assert( horizon_server_routine_timeout_locked( &sleeper, 5 * MS ) == 5 * MS );
    assert( horizon_server_routine_timeout_locked( NULL, FOREVER ) == FOREVER );
    assert( horizon_server_routine_timeout_locked( &objects[1], FOREVER ) == FOREVER );
    run_after( 10 * MS );
    assert( !woken && !sleeper.apc_first && horizon_server_routine_timeout_locked( &sleeper, FOREVER ) == 6 * MS );
    clock_ns100 += 7 * MS;
    assert( horizon_server_routine_timeout_locked( &sleeper, FOREVER ) == 1 );  /* late: at once */
    horizon_server_update_timers_locked();
    assert( woken == 1 && timer_is_signaled( &objects[0] ) );
    called( 0x401000, 0x1234567890ULL, due );
    run_after( 100 * MS );
    assert( woken == 1 && !sleeper.apc_first && !sleeper.apc_last );
    assert( horizon_server_routine_timeout_locked( &sleeper, FOREVER ) == FOREVER );

    /* A period calls it again, one call at a time, and says the last time due. */
    set_routine( 1, -MS, 10, 0x402000, 1 );
    assert( sleeper.refs == 2 );
    due = clock_ns100 + MS;
    run_after( MS );
    run_after( 10 * MS );
    run_after( 10 * MS );
    called( 0x402000, 1, due );
    assert( !sleeper.apc_first );
    run_after( 35 * MS );
    called( 0x402000, 1, due + 50 * MS );
    run_after( 5 * MS );
    assert( sleeper.apc_first );

    /* Cancelled, or set again without one: the call that waits is gone, and
     * other calls are not. */
    assert( !horizon_server_queue_user_apc_locked( &sleeper, other, sizeof(other) ) );
    assert( sleeper.apc_first != sleeper.apc_last );
    cancel_timer( 1 );
    assert( last_reply.signaled == 1 && sleeper.refs == 1 && !objects[0].timer_thread );
    assert( sleeper.apc_first && sleeper.apc_first == sleeper.apc_last && !sleeper.apc_first->owner );
    set_routine( 1, -MS, 0, 0x403000, 2 );
    run_after( MS );
    assert( sleeper.apc_last != sleeper.apc_first && sleeper.apc_last->owner == &objects[0] );
    set_timer( 1, -MS, 0 );
    assert( sleeper.refs == 1 && sleeper.apc_first == sleeper.apc_last );
    apc = horizon_server_take_user_apc_locked( &sleeper );
    assert( apc && apc->size == sizeof(other) && apc->call[8] == 0x77 && !sleeper.apc_last );
    free( apc );
    run_after( MS );
    assert( timer_is_signaled( &objects[0] ) && !sleeper.apc_first );

    /* A thread that ended is not called, and goes with the last timer. */
    set_routine( 1, -MS, 0, 0x404000, 3 );
    sleeper.thread.terminated = 1;
    run_after( MS );
    assert( timer_is_signaled( &objects[0] ) && !sleeper.apc_first && sleeper.refs == 2 );
    sleeper.refs--;   /* its own connection's */
    horizon_server_drop_timer_routine_locked( &objects[0] );  /* the timer is closed */
    assert( freed == 1 && !objects[0].timer_thread );
    sleeper.refs = 1;
    sleeper.thread.terminated = freed = 0;
    cancel_timer( 1 );
    timer_consume_signal( &objects[0] );
    assert( !horizon_server_timers );
}

int main(void)
{
    objects[0].type = HORIZON_SERVER_OBJECT_TIMER;
    objects[1].type = HORIZON_SERVER_OBJECT_MSG_QUEUE;

    /* Setting a timer does not signal it, and a wait on it looks again. */
    set_timer( 1, -16 * MS, 0 );
    assert( !last_reply.header.error && !last_reply.signaled );
    assert( objects[0].timer_when == clock_ns100 + 16 * MS && !timer_is_signaled( &objects[0] ) );
    assert( horizon_server_handle_polls_locked( 1 ) && horizon_server_handle_polls_locked( 2 ) );
    horizon_server_update_timers_locked();
    assert( !timer_is_signaled( &objects[0] ) );

    /* It is signalled once its time has come, and taking it resets it. */
    clock_ns100 += 16 * MS;
    horizon_server_update_timers_locked();
    assert( timer_is_signaled( &objects[0] ) && !objects[0].timer_when );
    assert( !horizon_server_handle_polls_locked( 1 ) );  /* nothing left to wait for */
    timer_consume_signal( &objects[0] );
    assert( !timer_is_signaled( &objects[0] ) );
    clock_ns100 += 100 * MS;
    horizon_server_update_timers_locked();
    assert( !timer_is_signaled( &objects[0] ) );  /* it does not come back on its own */

    /* Setting it again reports the state it was in. */
    set_timer( 1, -MS, 0 );
    clock_ns100 += MS;
    horizon_server_update_timers_locked();
    assert( timer_is_signaled( &objects[0] ) );
    set_timer( 1, -MS, 0 );
    assert( last_reply.signaled == 1 && !timer_is_signaled( &objects[0] ) );

    /* A periodic timer comes back, and periods missed while nothing waited
     * do not each signal in turn. */
    set_timer( 1, -MS, 16 );
    clock_ns100 += MS;
    horizon_server_update_timers_locked();
    assert( timer_is_signaled( &objects[0] ) && objects[0].timer_when == clock_ns100 + 16 * MS );
    timer_consume_signal( &objects[0] );
    clock_ns100 += 100 * MS;
    horizon_server_update_timers_locked();
    assert( timer_is_signaled( &objects[0] ) && objects[0].timer_when > clock_ns100 );
    assert( objects[0].timer_when <= clock_ns100 + 16 * MS );

    /* A manual timer stays signalled, also when it is cancelled, which only
     * stops it. One that has not expired is not signalled by that. */
    objects[0].manual_reset = 1;
    timer_consume_signal( &objects[0] );
    assert( timer_is_signaled( &objects[0] ) );
    cancel_timer( 1 );
    assert( last_reply.signaled == 1 );
    assert( timer_is_signaled( &objects[0] ) && !objects[0].timer_when && !objects[0].timer_period );
    set_timer( 1, -MS, 10 );
    assert( last_reply.signaled == 1 && !timer_is_signaled( &objects[0] ) );
    cancel_timer( 1 );
    assert( !last_reply.signaled && !horizon_server_timers );
    clock_ns100 += 1000 * MS;
    horizon_server_update_timers_locked();
    assert( !timer_is_signaled( &objects[0] ) );

    /* An absolute time is taken as it is, and one in the past is due at once. */
    set_timer( 1, clock_ns100 + 5 * MS, 0 );
    assert( objects[0].timer_when == clock_ns100 + 5 * MS );
    set_timer( 1, clock_ns100 - 5 * MS, 0 );
    assert( objects[0].timer_when == clock_ns100 );
    horizon_server_update_timers_locked();
    assert( timer_is_signaled( &objects[0] ) );

    /* The longest delays never end, instead of wrapping to the past. */
    set_timer( 1, -FOREVER - 1, 0 );
    assert( objects[0].timer_when == FOREVER );
    set_timer( 1, -FOREVER, 0 );
    assert( objects[0].timer_when == FOREVER );
    set_timer( 1, FOREVER, 0 );
    assert( objects[0].timer_when == FOREVER );
    set_timer( 1, clock_ns100 - FOREVER, 0 );
    assert( objects[0].timer_when == FOREVER );
    horizon_server_update_timers_locked();
    assert( !timer_is_signaled( &objects[0] ) );

    /* With no timer running the pass has nothing to walk. */
    cancel_timer( 1 );
    assert( !horizon_server_timers );
    set_timer( 2, -MS, 0 );  /* not a timer: refused, and nothing is armed */
    assert( last_reply.header.error == HORIZON_STATUS_INVALID_HANDLE );
    assert( !horizon_server_timers );

    objects[0].manual_reset = 0;
    test_routines();

    puts( "Waitable timers: set does not signal, expiry does, reset, previous state, periods, "
          "manual reset, cancel, absolute times and completion routines passed" );
    return 0;
}
'''

with tempfile.TemporaryDirectory() as tmp:
    c = Path(tmp) / 'waitable_timer.c'
    c.write_text(fixture)
    exe = Path(tmp) / 'waitable_timer'
    subprocess.run(['cc', '-std=gnu11', '-O1', '-Wall', '-Wextra', '-Werror',
                    '-fsanitize=address,undefined', '-fno-omit-frame-pointer',
                    str(c), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
