/* Host test of a critical section's wait looked at while it lasts
 * (dlls/ntdll/unix/horizon_cs_wait.h; check_cs_wait.py). Wine's own code is
 * cut from the tree into cs_wait_cuts.c: the PE side's critical sections and
 * RtlWaitOnAddress (dlls/ntdll/sync.c) and the unix side's alerts
 * (dlls/ntdll/unix/sync.c), with Horizon's futex as Linux's. The alerts the
 * PE side sends go through alert_hook, which can lose one, and its waits
 * through wait_hook, where a wait of the CPU module's can come in between and
 * take one, as DmC, Prey and DiRT lost them. */
#define _GNU_SOURCE
#include <errno.h>
#include <linux/futex.h>
#include <pthread.h>
#include <sched.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <time.h>
#include <unistd.h>
#include "wine/list.h"

#define CHECK( cond ) do { if (!(cond)) { fprintf( stderr, "line %d: %s\n", __LINE__, #cond ); exit( 1 ); } } while (0)

typedef int LONG;
typedef unsigned int ULONG, DWORD, UINT;
typedef int BOOL;
typedef unsigned char UCHAR;
typedef unsigned short USHORT;
typedef uint64_t ULONG64, ULONGLONG;
typedef int64_t LONGLONG;
typedef size_t SIZE_T;
typedef uintptr_t ULONG_PTR, DWORD_PTR;
typedef void *HANDLE;
typedef int NTSTATUS;
typedef union { struct { ULONG LowPart; LONG HighPart; } u; LONGLONG QuadPart; } LARGE_INTEGER;
typedef struct _LIST_ENTRY { struct _LIST_ENTRY *Flink, *Blink; } LIST_ENTRY;
struct _RTL_CRITICAL_SECTION;
typedef struct _RTL_CRITICAL_SECTION_DEBUG
{
    USHORT Type, CreatorBackTraceIndex;
    struct _RTL_CRITICAL_SECTION *CriticalSection;
    LIST_ENTRY ProcessLocksList;
    DWORD EntryCount, ContentionCount;
    DWORD_PTR Spare[2];
} RTL_CRITICAL_SECTION_DEBUG;
typedef struct _RTL_CRITICAL_SECTION
{
    RTL_CRITICAL_SECTION_DEBUG *DebugInfo;
    LONG LockCount;
    LONG RecursionCount;
    HANDLE OwningThread;
    HANDLE LockSemaphore;
    ULONG_PTR SpinCount;
} RTL_CRITICAL_SECTION;

#define WINAPI
#define DECLSPEC_HOTPATCH
#define TRUE 1
#define FALSE 0
#define STATUS_SUCCESS 0
#define STATUS_WAIT_0 0
#define STATUS_ALERTED 0x101
#define STATUS_TIMEOUT 0x102
#define WAIT_TIMEOUT 0x102
#define STATUS_INVALID_PARAMETER ((NTSTATUS)0xC000000D)
#define STATUS_INVALID_CID ((NTSTATUS)0xC000000B)
#define TIMEOUT_INFINITE ((LONGLONG)0x7fffffffffffffffll)
#define TICKSPERSEC 10000000
#define ARRAY_SIZE( a ) (sizeof(a) / sizeof((a)[0]))
/* Unsigned long: Wine's ERR prints a DWORD with %lx, 32 bits on Windows. */
#define HandleToULong( h ) ((unsigned long)(ULONG_PTR)(h))
#define ULongToHandle( u ) ((HANDLE)(ULONG_PTR)(u))
#define InterlockedCompareExchange( p, x, c ) __sync_val_compare_and_swap( (p), (c), (x) )
#define InterlockedExchange( p, v ) __atomic_exchange_n( (p), (v), __ATOMIC_SEQ_CST )
#define InterlockedIncrement( p ) __atomic_add_fetch( (p), 1, __ATOMIC_SEQ_CST )
#define InterlockedDecrement( p ) __atomic_sub_fetch( (p), 1, __ATOMIC_SEQ_CST )
#define YieldProcessor() sched_yield()
#define TRACE( ... ) do { } while (0)
#define WARN( ... ) do { } while (0)
#define FIXME( ... ) do { } while (0)
#define TRACE_ON( x ) 0
#define ERR( ... ) harness_err( __VA_ARGS__ )
#define debugstr_a( s ) (s)
#define debugstr_timeout( t ) ""
#define RtlDllShutdownInProgress() 0
#define RtlRaiseStatus( s ) abort()
#define GetCurrentThreadId() ((unsigned long)harness_thread.tid)

/* What the unix side runs as. */
#define USE_FUTEX
#define __SWITCH__ 1
static __thread struct { DWORD tid; } harness_thread;
static struct { ULONG WowTebOffset; } harness_teb;
#define get_thread_data() (&harness_thread)
#define NtCurrentTeb() (&harness_teb)
union tid_alert_entry { LONG futex; };
static union tid_alert_entry tid_alerts[4096];
static union tid_alert_entry *get_tid_alert_entry( HANDLE tid )
{
    return &tid_alerts[(HandleToULong( tid ) >> 2) % 4096];
}
static ULONGLONG monotonic_counter( void )
{
    struct timespec t;
    clock_gettime( CLOCK_MONOTONIC, &t );
    return t.tv_sec * (ULONGLONG)TICKSPERSEC + t.tv_nsec / 100;
}
static NTSTATUS NtQuerySystemTime( LARGE_INTEGER *time )
{
    time->QuadPart = monotonic_counter();
    return 0;
}
static int futex_wait( const LONG *addr, int val, struct timespec *timeout )
{
    return syscall( __NR_futex, addr, FUTEX_WAIT_PRIVATE, val, timeout, 0, 0 );
}
static int futex_wake_one( const LONG *addr )
{
    return syscall( __NR_futex, addr, FUTEX_WAKE_PRIVATE, 1, NULL, 0, 0 );
}
/* As ntdll's, which reads under __TRY: a byte of each page read through the
 * kernel, which says what is not mapped. */
static int virtual_check_buffer_for_read( const void *ptr, SIZE_T size )
{
    uintptr_t at = (uintptr_t)ptr, end = at + size;
    char byte;

    if (!ptr || end < at) return 0;
    for (;;)
    {
        struct iovec local = { &byte, 1 }, remote = { (void *)at, 1 };

        if (process_vm_readv( getpid(), &local, 1, &remote, 1, 0 ) != 1) return 0;
        if (at >= end - 1) return 1;
        at = (at | 0xfff) + 1 < end ? (at | 0xfff) + 1 : end - 1;
    }
}
/* This tree's waits keep Carafe's alert slots, stamped with the interrupt
 * time, beside the section's look. */
static unsigned long long horizon_interrupt_time( void ) { return monotonic_counter(); }
__thread volatile int *wine_nx_stop_word;
static NTSTATUS NtYieldExecution( void ) { sched_yield(); return 0; }

static pthread_mutex_t lines_mutex = PTHREAD_MUTEX_INITIALIZER;
static char lines[64][600];
static int line_count, err_count;
static char last_err[400];

static void harness_err( const char *fmt, ... )
{
    va_list args;

    va_start( args, fmt );
    pthread_mutex_lock( &lines_mutex );
    vsnprintf( last_err, sizeof(last_err), fmt, args );
    err_count++;
    pthread_mutex_unlock( &lines_mutex );
    va_end( args );
    printf( "  ERR %s", last_err );
}

/* The alerts and wakes of the PE side, which can lose one. */
static NTSTATUS NtAlertThreadByThreadId( HANDLE tid );
static void RtlWakeAddressSingle( const void *addr );
static volatile int lose_alerts, lose_wakes, alerts_lost, wakes_lost;
static NTSTATUS alert_hook( HANDLE tid )
{
    int n = lose_alerts;
    if (n > 0 && __sync_bool_compare_and_swap( &lose_alerts, n, n - 1 ))
    {
        __atomic_add_fetch( &alerts_lost, 1, __ATOMIC_SEQ_CST );
        return 0;
    }
    return NtAlertThreadByThreadId( tid );
}
static void wake_hook( const void *addr )
{
    int n = lose_wakes;
    if (n > 0 && __sync_bool_compare_and_swap( &lose_wakes, n, n - 1 ))
    {
        __atomic_add_fetch( &wakes_lost, 1, __ATOMIC_SEQ_CST );
        return;
    }
    RtlWakeAddressSingle( addr );
}
static NTSTATUS NtAlertMultipleThreadByThreadId( HANDLE *tids, ULONG count, void *a, void *b )
{
    ULONG i;
    (void)a; (void)b;
    for (i = 0; i < count; i++) alert_hook( tids[i] );
    return 0;
}
static NTSTATUS NtWaitForAlertByThreadId( const void *address, const LARGE_INTEGER *timeout );
static NTSTATUS RtlWaitOnAddress( const void *addr, const void *cmp, SIZE_T size, const LARGE_INTEGER *timeout );
/* A program's wait goes through the CPU module on its way from ntdll to the
 * system call. It may have to wait for a lock of its own there. */
static int module_lock;     /* 1: held */
static volatile int arrived;
static __thread int on_the_way;
static int plain;           /* Wine's own ntdll: it does not name the wait's entry */
static NTSTATUS wait_hook( const void *ending, const LARGE_INTEGER *timeout )
{
    if (on_the_way)
    {
        static const int held = 1;

        on_the_way = 0;
        __atomic_add_fetch( &arrived, 1, __ATOMIC_SEQ_CST );
        while (__atomic_load_n( &module_lock, __ATOMIC_SEQ_CST ))
            RtlWaitOnAddress( &module_lock, &held, sizeof(held), NULL );
    }
    return NtWaitForAlertByThreadId( plain ? NULL : ending, timeout );
}
static BOOL RtlTryEnterCriticalSection( RTL_CRITICAL_SECTION *crit );
/* A section with a semaphore of its own: none here. */
static NTSTATUS NtWaitForSingleObject( HANDLE h, BOOL a, const LARGE_INTEGER *t ) { (void)h; (void)a; (void)t; abort(); }
static NTSTATUS NtReleaseSemaphore( HANDLE h, ULONG n, ULONG *p ) { (void)h; (void)n; (void)p; abort(); }

#include "cs_wait_cuts.c"

/* After the unix side's weak declaration of it. */
void wine_nx_runtime_trace( const char *msg )
{
    pthread_mutex_lock( &lines_mutex );
    if (line_count < 64) snprintf( lines[line_count], sizeof(lines[0]), "%s", msg );
    line_count++;
    pthread_mutex_unlock( &lines_mutex );
    printf( "  %s\n", msg );
}

/* ---- The header alone, on a 32-bit and a 64-bit guest's memory. ---- */

static uint8_t arena[0x10000];
#define BASE 0x10000ull
static uint64_t hole_lo, hole_hi;

static int fake_readable( uint64_t address, uint64_t size )
{
    if (address < BASE || address + size > BASE + sizeof(arena) || address + size < address) return 0;
    if (hole_hi && address < hole_hi && address + size > hole_lo) return 0;
    return 1;
}
static uint32_t fake_read32( uint64_t address )
{
    uint32_t v;
    CHECK( fake_readable( address, 4 ) );
    memcpy( &v, arena + (address - BASE), 4 );
    return v;
}
static uint64_t fake_read64( uint64_t address )
{
    uint64_t v;
    CHECK( fake_readable( address, 8 ) );
    memcpy( &v, arena + (address - BASE), 8 );
    return v;
}
static const struct horizon_cs_wait_memory fake = { fake_readable, fake_read32, fake_read64 };

static void put( uint64_t address, uint64_t value, unsigned int size )
{
    CHECK( address >= BASE && address + size <= BASE + sizeof(arena) );
    memcpy( arena + (address - BASE), &value, size );
}

/* A section at CRIT, a queue head at HEAD, the wait's time at TIME and its
 * entry at entry, the thread 0xf8 waiting. */
#define CRIT  (BASE + 0x1000)
#define DEBUG (BASE + 0x1100)
#define HEAD  (BASE + 0x2000)
#define TIME  (BASE + 0x8800)
static void layout( unsigned int p, uint64_t entry )
{
    memset( arena, 0, sizeof(arena) );
    hole_lo = hole_hi = 0;
    put( CRIT, p == 4 ? 0xffffffffull : ~0ull, p );    /* Wine's marker: no debug info */
    put( CRIT + p, 0, 4 );                              /* LockCount: one waiter */
    put( CRIT + p + 8, 0x44, p );                       /* OwningThread */
    put( CRIT + 2 * p + 8, 0, p );                      /* LockSemaphore */
    put( HEAD, entry, p );
    put( HEAD + p, entry, p );
    put( entry, HEAD, p );
    put( entry + p, HEAD, p );
    put( entry + 2 * p, CRIT + 2 * p + 8, p );
    put( entry + 3 * p, 0xf8, 4 );
    put( TIME, (uint64_t)-50000000ll, 8 );
}

static int found( unsigned int p, int wow64, uint32_t tid )
{
    struct horizon_cs_wait_look look;

    memset( &look, 0, sizeof(look) );
    look.time = TIME;
    look.tid = tid;
    look.wow64 = wow64;
    if (!horizon_cs_wait_find( &fake, &look )) return 0;
    CHECK( look.looked && look.found && look.pointer == p && look.crit == CRIT );
    return 1;
}

static int named( unsigned int p, uint32_t tid )
{
    struct horizon_cs_wait_look look;

    memset( &look, 0, sizeof(look) );
    look.tid = tid;
    if (!horizon_cs_wait_named( &fake, &look, TIME - 0x40, p )) return 0;
    CHECK( look.looked && look.found && look.pointer == p && look.entry == TIME - 0x40 && look.crit == CRIT );
    return 1;
}

static void test_header( void )
{
    struct horizon_cs_wait_look look;
    struct horizon_cs_wait_state state;
    char line[600];
    unsigned int p;

    CHECK( horizon_cs_wait_seconds( -50000000ll ) == 5 );
    CHECK( horizon_cs_wait_seconds( -600000000ll ) == 60 );
    CHECK( horizon_cs_wait_seconds( -3000000000ll ) == 300 );
    CHECK( !horizon_cs_wait_seconds( -10000000ll ) && !horizon_cs_wait_seconds( 50000000ll ) );
    memset( &look, 0, sizeof(look) );
    CHECK( horizon_cs_wait_slice( &look, 50000000 ) == 50000000 );
    look.on = 1;
    CHECK( horizon_cs_wait_slice( &look, 50000000 ) == 500000 );
    CHECK( horizon_cs_wait_slice( &look, 300000 ) == 300000 );
    CHECK( horizon_cs_wait_said( 1 ) && horizon_cs_wait_said( 16 ) && !horizon_cs_wait_said( 17 ) &&
           horizon_cs_wait_said( 32 ) && !horizon_cs_wait_said( 33 ) && horizon_cs_wait_said( 64 ) );

    for (p = 4; p <= 8; p += 4)
    {
        int wow64 = p == 4;

        /* Below the time, as RtlWaitOnAddress's own frame; above, inlined. */
        layout( p, TIME - 0x40 );
        CHECK( found( p, wow64, 0xf8 ) );
        layout( p, TIME + 0x48 );
        CHECK( found( p, wow64, 0xf8 ) );
        /* Another thread's entry, out of reach, or the time itself. */
        layout( p, TIME - 0x40 );
        CHECK( !found( p, wow64, 0xfc ) );
        layout( p, TIME - HORIZON_CS_WAIT_SEARCH - 0x40 );
        CHECK( !found( p, wow64, 0xf8 ) );
        /* Not linked both ways, or not for the moment: one that is named is
         * an entry all the same. */
        layout( p, TIME - 0x40 );
        CHECK( named( p, 0xf8 ) && !named( p, 0xfc ) );
        put( HEAD, HEAD, p );
        CHECK( !found( p, wow64, 0xf8 ) && named( p, 0xf8 ) );
        layout( p, TIME - 0x40 );
        put( HEAD + p, HEAD, p );
        CHECK( !found( p, wow64, 0xf8 ) && named( p, 0xf8 ) );
        /* A flag that is no section's: a handle, no waiter counted, a debug
         * info naming another section, an address of none. */
        layout( p, TIME - 0x40 );
        put( CRIT + 2 * p + 8, 2, 4 );
        CHECK( !found( p, wow64, 0xf8 ) && !named( p, 0xf8 ) );
        layout( p, TIME - 0x40 );
        put( CRIT + p, (uint32_t)-1, 4 );
        CHECK( !found( p, wow64, 0xf8 ) && !named( p, 0xf8 ) );
        layout( p, TIME - 0x40 );
        put( CRIT, DEBUG, p );
        put( DEBUG + p, CRIT + 0x40, p );
        CHECK( !found( p, wow64, 0xf8 ) );
        put( DEBUG + p, CRIT, p );
        CHECK( found( p, wow64, 0xf8 ) );
        layout( p, TIME - 0x40 );
        put( TIME - 0x40 + 2 * p, 0, p );
        CHECK( !found( p, wow64, 0xf8 ) && !named( p, 0xf8 ) );
        if (p == 8)
        {
            layout( p, TIME - 0x40 );
            put( CRIT + 2 * p + 8 + 4, 1, 4 );
            CHECK( !found( p, 0, 0xf8 ) );
        }
        /* The stack ends past the time: what can be read is searched. */
        layout( p, TIME - 0x40 );
        hole_lo = (TIME & ~0xfffull) + 0x1000;
        hole_hi = hole_lo + 0x1000;
        CHECK( found( p, wow64, 0xf8 ) );
        /* Two waiters: the other thread's first. */
        layout( p, TIME - 0x40 );
        put( HEAD, TIME - 0x80, p );
        put( TIME - 0x80, TIME - 0x40, p );
        put( TIME - 0x80 + p, HEAD, p );
        put( TIME - 0x80 + 2 * p, CRIT + 2 * p + 8, p );
        put( TIME - 0x80 + 3 * p, 0xfc, 4 );
        put( TIME - 0x40 + p, TIME - 0x80, p );
        CHECK( found( p, wow64, 0xf8 ) );
    }
    /* A 32-bit ntdll's entry only in a WoW64 thread. */
    layout( 4, TIME - 0x40 );
    CHECK( !found( 4, 0, 0xf8 ) );

    /* What is read and said: the flag given, the entry taken out. */
    layout( 4, TIME - 0x40 );
    memset( &look, 0, sizeof(look) );
    look.time = TIME;
    look.tid = 0xf8;
    look.wow64 = 1;
    look.seconds = 5;
    CHECK( horizon_cs_wait_find( &fake, &look ) );
    horizon_cs_wait_read( &fake, &look, &state );
    CHECK( state.flag == 0 && state.lock_count == 0 && state.owner == 0x44 && state.queued && state.linked );
    put( CRIT + 0x10, 1, 4 );
    put( CRIT + 0xc, 0, 4 );
    put( TIME - 0x40 + 8, 0, 4 );
    put( HEAD, HEAD, 4 );
    put( HEAD + 4, HEAD, 4 );
    horizon_cs_wait_read( &fake, &look, &state );
    CHECK( state.flag == 1 && state.owner == 0 && !state.queued && !state.linked );
    horizon_cs_wait_format( line, sizeof(line), HORIZON_CS_WAIT_GIVEN, &look, &state, 3, 50, 0, "note" );
    printf( "  %s\n", line );
    CHECK( strstr( line, "[CSWAIT] #3 tid=00f8 section 00011000: given and no wake came, woken by the look after 50 ms" ) );
    CHECK( strstr( line, "LockSemaphore=1 LockCount=0 RecursionCount=0 OwningThread=0000" ) );
    CHECK( strstr( line, "taken out by a waker, its list not pointing at it; 0 alerts" ) && strstr( line, "; note" ) );
    look.found = 0;
    horizon_cs_wait_format( line, sizeof(line), HORIZON_CS_WAIT_TIMED_OUT, &look, &state, 1, 5000, 2, "n" );
    CHECK( strstr( line, "a section's wait (not found): the 5 s wait timed out after 5000 ms; 2 alerts" ) );
    printf( "header: ok\n" );
}

/* ---- Wine's critical sections on the host, an alert or a wake lost. ---- */

static RTL_CRITICAL_SECTION section;
static volatile int inside, counter;
static unsigned long long entered_at;

static void section_init( void )
{
    memset( &section, 0, sizeof(section) );
    section.DebugInfo = (void *)(ULONG_PTR)-1;
    section.LockCount = -1;
}

struct runner { DWORD tid; void *(*fn)( void * ); void *arg; };
static void *run( void *arg )
{
    struct runner *r = arg;
    harness_thread.tid = r->tid;
    return r->fn( r->arg );
}
static pthread_t start( struct runner *r, DWORD tid, void *(*fn)( void * ), void *arg )
{
    pthread_t thread;
    r->tid = tid;
    r->fn = fn;
    r->arg = arg;
    CHECK( !pthread_create( &thread, NULL, run, r ) );
    return thread;
}
static unsigned long long now_ms( void ) { return monotonic_counter() / 10000; }

static void *waiter( void *arg )
{
    (void)arg;
    RtlEnterCriticalSection( &section );
    entered_at = now_ms();
    RtlLeaveCriticalSection( &section );
    return NULL;
}

/* The owner (tid 4) holds the section, a waiter (tid 0xf8) waits for it, and
 * the owner leaves after hold_ms, losing what the hooks say. The ms from the
 * leave to the waiter's entry. */
static unsigned long long one_wait( int slices, int alerts, int wakes, unsigned int hold_ms )
{
    struct runner r;
    pthread_t thread;
    unsigned long long left;

    section_init();
    horizon_cs_wait_slices = slices;
    line_count = err_count = 0;
    entered_at = 0;
    harness_thread.tid = 4;
    RtlEnterCriticalSection( &section );
    thread = start( &r, 0xf8, waiter, NULL );
    usleep( hold_ms * 1000 );
    CHECK( section.LockCount == 1 );
    lose_alerts = alerts;
    lose_wakes = wakes;
    left = now_ms();
    RtlLeaveCriticalSection( &section );
    pthread_join( thread, NULL );
    CHECK( !lose_alerts && !lose_wakes );
    CHECK( section.LockCount == -1 && !section.OwningThread );
    return entered_at - left;
}

static void *worker( void *arg )
{
    int i, n = (int)(ULONG_PTR)arg;

    for (i = 0; i < n; i++)
    {
        RtlEnterCriticalSection( &section );
        CHECK( !inside );
        inside = 1;
        counter++;
        if (!(i % 7)) usleep( 200 );
        inside = 0;
        RtlLeaveCriticalSection( &section );
    }
    return NULL;
}

/* The same with the CPU module's lock on every third way, and an address
 * waited for with no time limit. */
static int turn;
static void *module_worker( void *arg )
{
    int i, now, n = (int)(ULONG_PTR)arg, tid = harness_thread.tid;

    for (i = 0; i < n; i++)
    {
        on_the_way = !(i % 3);
        RtlEnterCriticalSection( &section );
        on_the_way = 0;
        CHECK( !inside );
        inside = 1;
        counter++;
        if (!(i % 7)) usleep( 200 );
        inside = 0;
        RtlLeaveCriticalSection( &section );
        /* Two threads take turns. */
        if (tid >= 0x108) continue;
        while ((now = __atomic_load_n( &turn, __ATOMIC_SEQ_CST )) % 2 != (tid - 0x100) / 4)
        {
            on_the_way = !(i % 5);
            RtlWaitOnAddress( &turn, &now, sizeof(now), NULL );
            on_the_way = 0;
        }
        __atomic_store_n( &turn, now + 1, __ATOMIC_SEQ_CST );
        RtlWakeAddressSingle( &turn );
    }
    return NULL;
}

static void *address_waiter( void *address )
{
    static const int zero;

    on_the_way = 1;
    while (!__atomic_load_n( (int *)address, __ATOMIC_SEQ_CST )) RtlWaitOnAddress( address, &zero, sizeof(zero), NULL );
    entered_at = now_ms();
    return NULL;
}

static void *section_waiter( void *arg )
{
    on_the_way = 1;
    return waiter( arg );
}

static void module_unlock( void )
{
    __atomic_store_n( &module_lock, 0, __ATOMIC_SEQ_CST );
    RtlWakeAddressAll( &module_lock );
}

/* The waker comes while the waiter is held up by the CPU module's lock, on
 * its way to the wait. The ms from the lock's release to the waiter's going
 * on. */
static unsigned long long one_way( int slices, void *(*fn)( void * ), int *address )
{
    struct runner r;
    pthread_t thread;
    unsigned long long left;

    section_init();
    horizon_cs_wait_slices = slices;
    line_count = err_count = arrived = 0;
    entered_at = 0;
    module_lock = 1;
    harness_thread.tid = 4;
    if (!address) RtlEnterCriticalSection( &section );
    thread = start( &r, 0xf8, fn, address );
    while (!arrived) usleep( 1000 );
    usleep( 20000 );
    if (address)
    {
        __atomic_store_n( address, 1, __ATOMIC_SEQ_CST );
        RtlWakeAddressSingle( address );
    }
    else RtlLeaveCriticalSection( &section );
    usleep( 50000 );    /* the module's wait takes the alert, and goes on waiting */
    CHECK( !entered_at );
    left = now_ms();
    module_unlock();
    pthread_join( thread, NULL );
    return entered_at - left;
}

static void test_module( void )
{
    struct runner r[4];
    pthread_t threads[4];
    unsigned long long ms, began;
    int i, address = 0;

    for (i = 0; i < 2; i++)
    {
        ms = one_way( i, section_waiter, NULL );
        printf( "alert taken on the way, a section, slices %s: %llu ms\n", i ? "on" : "off", ms );
        CHECK( ms < 1000 && !err_count && section.LockCount == -1 );
        /* Said for the first, the second, the fourth. */
        CHECK( line_count == 1 && strstr( lines[0], "tid=00f8: a wait of 5000 ms had its waker before it began" ) );
    }
    ms = one_way( 1, address_waiter, &address );
    printf( "alert taken on the way, an address: %llu ms\n", ms );
    CHECK( ms < 1000 && !err_count && !line_count );
    address = 0;
    ms = one_way( 1, address_waiter, &address );
    CHECK( ms < 1000 && line_count == 1 && strstr( lines[0], "woken #4 tid=00f8: a wait with no time limit" ) );

    /* A section's flag given and no alert, while the entry's neighbours
     * change: the entry is the one that was named. */
    {
        RTL_CRITICAL_SECTION given = { (void *)(ULONG_PTR)-1, 0, 0, 0, (HANDLE)(ULONG_PTR)1, 0 };
        struct list elsewhere = { &elsewhere, &elsewhere };
        struct futex_entry entry = { { &elsewhere, &elsewhere }, &given.LockSemaphore, 0x300 };
        struct futex_exit ending = { FUTEX_EXIT_MAGIC, sizeof(void *), (ULONG_PTR)&entry, 0 };
        LARGE_INTEGER time = { .QuadPart = -50000000 };

        harness_thread.tid = 0x300;
        horizon_cs_wait_slices = 1;
        line_count = 0;
        began = now_ms();
        CHECK( NtWaitForAlertByThreadId( &ending, &time ) == STATUS_ALERTED );
        ms = now_ms() - began;
        CHECK( ms >= 40 && ms < 2000 && line_count == 1 && strstr( lines[0], "given and no wake came" ) );
    }

    /* Four threads, the module's lock taken and given back all the time. */
    section_init();
    horizon_cs_wait_slices = 0;
    line_count = err_count = counter = turn = 0;
    began = now_ms();
    for (i = 0; i < 4; i++) threads[i] = start( &r[i], 0x100 + 4 * i, module_worker, (void *)(ULONG_PTR)1500 );
    while (counter < 6000 && now_ms() - began < 60000)
    {
        __atomic_store_n( &module_lock, 1, __ATOMIC_SEQ_CST );
        usleep( 300 );
        module_unlock();
        usleep( 100 );
    }
    for (i = 0; i < 4; i++) pthread_join( threads[i], NULL );
    ms = now_ms() - began;
    printf( "four threads and the module's lock: %d in %llu ms, %d lines, %d ERR\n", counter, ms, line_count, err_count );
    CHECK( counter == 6000 && turn == 3000 && section.LockCount == -1 && !err_count && ms < 4900 );
    printf( "module: ok\n" );
}

static void *late_alert( void *tid )
{
    usleep( 200000 );
    NtAlertThreadByThreadId( tid );
    return NULL;
}

static void test_waits( int names )
{
    struct runner r[4];
    pthread_t threads[4];
    unsigned long long ms, began;
    LARGE_INTEGER time;
    int i;

    printf( names ? "an ntdll that names the wait's entry:\n" : "one that does not:\n" );
    plain = !names;
    alerts_lost = wakes_lost = 0;

    /* The unix side counts every alert to a thread. */
    {
        unsigned int before = *horizon_cs_wait_alert_count( ULongToHandle( 0x200 ) );
        for (i = 0; i < 3; i++) NtAlertThreadByThreadId( ULongToHandle( 0x200 ) );
        CHECK( *horizon_cs_wait_alert_count( ULongToHandle( 0x200 ) ) == before + 3 );
        get_tid_alert_entry( ULongToHandle( 0x200 ) )->futex = 0;
    }

    /* Nothing lost: the waiter goes on at the leave, nothing said. */
    ms = one_wait( 1, 0, 0, 300 );
    printf( "kept: %llu ms\n", ms );
    CHECK( ms < 40 && !line_count && !err_count );

    /* The alert lost, its entry taken out: the look takes the flag. */
    ms = one_wait( 1, 1, 0, 100 );
    printf( "alert lost, looked at: %llu ms\n", ms );
    CHECK( alerts_lost == 1 && ms < 300 && line_count == 1 && !err_count );
    CHECK( strstr( lines[0], "given and no wake came, woken by the look" ) &&
           strstr( lines[0], "LockSemaphore=1" ) && strstr( lines[0], "OwningThread=0000" ) &&
           strstr( lines[0], "taken out by a waker" ) && strstr( lines[0], "0 alerts to the thread" ) &&
           strstr( lines[0], "tid=00f8 section " ) && strstr( lines[0], "cs-wait-slices=0 turns it off" ) );

    /* The wake lost, its entry still queued: the same, and the queue whole
     * after it (the next waits below go through it). */
    ms = one_wait( 1, 0, 1, 100 );
    printf( "wake lost, looked at: %llu ms\n", ms );
    CHECK( wakes_lost == 1 && ms < 300 && line_count == 1 && !err_count );
    CHECK( strstr( lines[0], "still queued (no waker took it out), its list intact" ) );

    /* The look off: Wine's 5 s and its ERR, and the line before it. */
    if (names)
    {
        ms = one_wait( 0, 1, 0, 100 );
        printf( "alert lost, not looked at: %llu ms\n", ms );
        CHECK( alerts_lost == 2 && ms > 4800 && ms < 6000 && err_count == 1 && line_count == 1 );
        CHECK( strstr( last_err, "wait timed out in thread 00f8, blocked by 0000" ) );
        CHECK( strstr( lines[0], "the wait timed out after 50" ) && strstr( lines[0], "LockSemaphore=1" ) &&
               strstr( lines[0], "taken out by a waker" ) && strstr( lines[0], "not looked at (cs-wait-slices=0)" ) );
    }

    /* Four threads, every 20th alert lost: all through, one at a time. */
    section_init();
    horizon_cs_wait_slices = 1;
    line_count = err_count = 0;
    counter = 0;
    alerts_lost = 0;
    began = now_ms();
    for (i = 0; i < 4; i++) threads[i] = start( &r[i], 0x100 + 4 * i, worker, (void *)(ULONG_PTR)3000 );
    while (counter < 12000 && now_ms() - began < 60000)
    {
        if (!lose_alerts) lose_alerts = 1;
        usleep( 50000 );
    }
    lose_alerts = 0;
    for (i = 0; i < 4; i++) pthread_join( threads[i], NULL );
    printf( "four threads: %d in %llu ms, %d alerts lost, %d lines, %d ERR\n", counter, now_ms() - began,
            alerts_lost, line_count, err_count );
    /* Without the entry's name, a waker that takes it out before the wait
     * begins leaves nothing to find, and another waiter that comes or goes
     * hides it for a moment: that wait lasts its 5 s, said first. */
    CHECK( counter == 12000 && section.LockCount == -1 && err_count <= (names ? 0 : line_count) );
    CHECK( !alerts_lost || line_count >= 1 );

    /* A wait of another time is not looked at, nor one with no section. */
    harness_thread.tid = 0x300;
    get_tid_alert_entry( ULongToHandle( 0x300 ) )->futex = 0;
    time.QuadPart = -3000000;
    began = now_ms();
    CHECK( NtWaitForAlertByThreadId( NULL, &time ) == STATUS_TIMEOUT );
    ms = now_ms() - began;
    CHECK( ms >= 290 && ms < 400 );
    line_count = 0;
    time.QuadPart = -50000000;
    {
        struct runner a;
        pthread_t alerter = start( &a, 0x304, late_alert, ULongToHandle( 0x300 ) );

        began = now_ms();
        CHECK( NtWaitForAlertByThreadId( NULL, &time ) == STATUS_ALERTED );
        ms = now_ms() - began;
        pthread_join( alerter, NULL );
        CHECK( ms >= 150 && ms < 400 && !line_count );
    }
    plain = 0;
    printf( "waits: ok\n" );
}

int main( void )
{
    setvbuf( stdout, NULL, _IONBF, 0 );
    test_header();
    test_module();
    test_waits( 1 );
    test_waits( 0 );
    printf( "all ok\n" );
    return 0;
}
