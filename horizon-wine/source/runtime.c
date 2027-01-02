#include <switch.h>

#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <malloc.h>
#include <string.h>
#include <strings.h>
#include <sys/iosupport.h>
#include <sys/stat.h>
#include <unistd.h>

#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "windef.h"
#include "winbase.h"
#include "winnt.h"
#include "winternl.h"
#include "wine/server.h"
#include "unix_private.h"
#include "horizon_private.h"
#include "horizon_runtime_paths.h"
#include "launcher.h"
#include "low_window.h"
#include "autorun_install.h"
#include "forwarder.h"
#include "forwarder_launch.h"
#include "launcher_catalog.h"
#include "launcher_list.h"
#include "launcher_settings.h"
#include "gl_render_scale.h"
#include "gears_startup.h"
#include "fallout_startup.h"
#include "game_settings.h"
#include "ground_zeroes_startup.h"
#include "gtaiv_startup.h"
#include "games/left4dead.h"
#include "games/ff7remake.h"
#include "fex_options.h"
#include "fex_build.h"
#include "dxvk_options.h"
#include "input_profile.h"
#include "config_json.h"
#include "pointer_cursor.h"
#include "compositor.h"
#include "osk.h"
#include "touch_loupe.h"
#include "std_stream_lines.h"
#include "thread_profile.h"
#include "home_flush.h"
#include "saltynx.h"
#include "dxvk_releases.h"
#include "horizon_dlls.h"
#include "horizon_dll_features.h"
#include "game_fixes.h"
#include "runtime_symbols.h"
#ifdef WINE_NX_SWAP_POC
#include "swap_file.h"
#include "horizon_swap.h"
static struct swap_file game_swap;
static int game_swap_open;
#endif
#ifdef WINE_NX_FEX
#include "fex_jit.h"
int wine_nx_fex_active;
extern int wine_nx_fex_exception_attach(void);
extern void wine_nx_fex_exception_detach(void);
#endif
#ifdef WINE_NX_MESA_SWITCH
#include "graphics_config.h"
#endif
#ifdef WINE_NX_LSFG
#include "lsfg_config.h"
#endif

/* The sampler finds an x86 context through these without Wine's headers. */
C_ASSERT( FIELD_OFFSET( TEB, TlsSlots[WOW64_TLS_CPURESERVED] ) == NX_PROF_TEB_CPU_AREA );
C_ASSERT( sizeof(WOW64_CPURESERVED) == NX_PROF_CPU_CONTEXT && TYPE_ALIGNMENT( I386_CONTEXT ) <= NX_PROF_CPU_CONTEXT );
C_ASSERT( FIELD_OFFSET( I386_CONTEXT, Ebp ) == NX_PROF_I386_EBP );
C_ASSERT( FIELD_OFFSET( I386_CONTEXT, Esp ) == NX_PROF_I386_ESP );
C_ASSERT( FIELD_OFFSET( WOW64_CPURESERVED, Machine ) == NX_PROF_CPU_MACHINE );
C_ASSERT( IMAGE_FILE_MACHINE_I386 == NX_PROF_MACHINE_I386 );
C_ASSERT( FIELD_OFFSET( TEB, TlsSlots[WOW64_TLS_MAX_NUMBER - 3] ) == NX_PROF_TEB_FEX_THREAD );
C_ASSERT( FIELD_OFFSET( TEB, TlsSlots[WOW64_TLS_MAX_NUMBER - 2] ) == NX_PROF_TEB_FEX_CONTROL );

u32 __nx_applet_type = AppletType_Application;
size_t __nx_heap_size = 256 * 1024 * 1024;
unsigned char __attribute__((aligned(16))) __nx_exception_stack[0x10000];
uint64_t __nx_exception_stack_size = sizeof(__nx_exception_stack);
/* Run __libnx_exception_handler even when hbloader/Atmosphere has attached
 * as the debugger (which is always the case for NRO launches). Without this,
 * libnx's exception.s short-circuits to abort before calling our handler. */
u32 __nx_exception_ignoredebug = 1;

#define WINE_ROOT "sdmc:/switch/wine"
#define WINE_DRIVE_C WINE_ROOT "/drive_c"
#define WINE_SYSTEM_DIR WINE_NX_RUNTIME_SYSTEM32
/* The profile shell32 resolves: it ignores %USERPROFILE% and builds every
 * CSIDL_Type_User folder as ProfilesDirectory + GetUserNameW(), which this
 * Wine answers "steamuser" (dlls/advapi32/advapi.c). A profile under any
 * other name leaves SHGetFolderPath failing the folder-exists check, and a
 * game that does not test the result builds its path from an empty string. */
#define WINE_USER_DIR WINE_DRIVE_C "/users/steamuser"
#define RUNTIME_DIR WINE_ROOT
/* Every log the runtime writes, and the program's standard handles. */
#define RUNTIME_LOGS RUNTIME_DIR "/logs"
/* Everything a person sets, in one place. */
#define CONFIG_DIR  RUNTIME_DIR "/config"
#define CONFIG_FILE CONFIG_DIR "/settings.json"
#define DEFAULT_TARGET WINE_DRIVE_C "/curl/curl.exe"
#ifdef WINE_NX_SWAP_POC
#define WINE_NX_RUNTIME_BUILD "nx-amd64-fex-2640"
#elif defined(WINE_NX_FEX)
#define WINE_NX_RUNTIME_BUILD "nx-amd64-fex-2640"
#elif defined(WINE_NX_AMD64)
#define WINE_NX_RUNTIME_BUILD "nx-amd64-box64-3"
#elif defined(WINE_NX_BOX64_DYNAREC)
#define WINE_NX_RUNTIME_BUILD "nx-wow64-dynarec-258"
#else
#define WINE_NX_RUNTIME_BUILD "nx-wow64-console-11"
#endif
/* The commit the build says it was made from (CMakeLists.txt, from build.sh). */
#ifndef WINE_NX_BUILD_ID
#define WINE_NX_BUILD_ID ""
#endif
#define MAX_RUNTIME_MODULES 64
#define MAX_IMPORT_DEPTH 16

extern void wine_nx_runtime_platform_init(void);
extern void wine_nx_runtime_network_init(void);
extern void wine_nx_runtime_network_fast( int fast );
extern void wine_nx_runtime_environment_init(void);
extern const char *wine_nx_mesa_driver( void ); /* carafe_mesa.c */
extern NTSTATUS wine_nx_loader_bootstrap( const UNICODE_STRING *main_nt_name );
extern NTSTATUS wine_nx_loader_fixup_main_imports(void);
extern NTSTATUS wine_nx_loader_attach_main(void);
extern const char *wine_nx_loader_last_import_dll(void);
extern NTSTATUS wine_nx_loader_last_import_status(void);
extern const char *wine_nx_loader_last_open_path(void);
extern NTSTATUS wine_nx_loader_last_open_status(void);
extern const char *wine_nx_loader_last_export_diag(void);
extern int wine_nx_sd_cache_install(void);
extern int wine_nx_lazy_file_views;  /* dlls/ntdll/unix/horizon.c */
extern int wine_nx_large_address_aware;  /* dlls/ntdll/unix/virtual.c */
extern void wine_nx_sd_cache_flush(void);
extern int wine_nx_sd_ahead_start(void);
extern void wine_nx_sd_ahead_stop(void);
extern int wine_nx_gpu_cache_el0;  /* source/gpu_cache.c */
extern int wine_nx_framegen_gpu_priority;  /* source/gpu_priority.c */
#ifdef WINE_NX_USB_STORAGE
extern int wine_nx_usb_list( struct wine_nx_launcher_usb_volume *volumes, int max );
#endif

/* The runtime's own log, which each start writes afresh. */
#define RUNTIME_LOG RUNTIME_LOGS "/autorun_runtime.log"

static FILE *log_file;
/* A second copy, kept from the moment a program starts. The next run of the
 * launcher opens autorun_runtime.log afresh and what the program did is gone
 * with it, so a program's own log is a file of its own, which only the next
 * run of that same program writes over. */
static FILE *game_log_file;

#ifndef CARAFE_LOG_BUDGET_BYTES
#define CARAFE_LOG_BUDGET_BYTES (512ull * 1024 * 1024)
#endif
#define CARAFE_LOG_SINK_BYTES (CARAFE_LOG_BUDGET_BYTES / 2)
#define CARAFE_LOG_URGENT_TAIL (256ull * 1024)
#define CARAFE_LOG_FINAL_TAIL (64ull * 1024)

static unsigned long long log_file_bytes;
static unsigned long long game_log_bytes;
static int log_file_budget_noted;
static int game_log_budget_noted;
static unsigned int log_file_final_seen;
static unsigned int game_log_final_seen;

struct runtime_module
{
    char path[512];
    char dir[512];
    char name[128];
    void *base;
    SIZE_T size;
    IMAGE_NT_HEADERS64 *nt;
    int is_main;
    int resolving_imports;
    int imports_scanned;
};

struct import_stats
{
    unsigned int dlls;
    unsigned int loaded_dlls;
    unsigned int missing_dlls;
    unsigned int imports;
    unsigned int bound;
    unsigned int unresolved;
    unsigned int forwarded;
};

static struct runtime_module modules[MAX_RUNTIME_MODULES];
static unsigned int module_count;

static pthread_t log_main_thread;
static int log_main_thread_set;

/* The text console and the Wine framebuffer both own the default nwindow, so
 * once a GUI app brings up the display driver we hand the screen over to the
 * framebuffer and stop driving the console (logs still go to the file). */
static int wine_nx_console_active = 1;
/* The console is left standing but is not written to. The start-up has a few
 * dozen lines to say and they all went to the screen, so every run began with a
 * terminal filling up -- in front of the launcher, or in front of the game when
 * no launcher was shown. They go to the log alone now. The console speaks for
 * the one line that says which game is starting, and again if the game cannot
 * be started, since then the screen is all there is to say so on. */
static int wine_nx_console_quiet = 1;
static Framebuffer wine_nx_fb;
static int wine_nx_fb_ready;
static pthread_mutex_t wine_nx_fb_mutex = PTHREAD_MUTEX_INITIALIZER;
static void *wine_nx_fb_pending_bits;
static int wine_nx_fb_pending_stride;
static int wine_nx_fb_pending_dirty;
static int wine_nx_fb_lock_depth;
static u64 wine_nx_fb_last_present;
static unsigned int wine_nx_fb_frames; /* frames queued to the display, for [PROGRESS] */

static pthread_mutex_t log_mutex = PTHREAD_MUTEX_INITIALIZER;
static char log_file_buffer[64 * 1024];
/* The program's copy of the log: the stream's own buffer was the C library's
 * 1 KB, a write to the card under the log's lock every dozen lines of a
 * verbose run. The log flusher sends both every 200 ms. */
static char game_log_file_buffer[64 * 1024];
static int log_flusher_running;
/* ntdll's verbose trace file (horizon.c), buffered as the log is. */
extern void horizon_trace_flush( void ) __attribute__((weak));

/* Lines that must reach the SD card even if the process dies right after. */
static int log_line_is_urgent( const char *line )
{
    return !strncmp( line, "[EXC]", 5 ) || !strncmp( line, "[EXIT]", 6 ) ||
           !strncmp( line, "[FAIL]", 6 ) || !strncmp( line, "[PE32 TEST]", 11 ) ||
           !strncmp( line, "[LIFECYCLE] final", 17 ) || !strncmp( line, "[LIFECYCLE] verdict", 19 );
}

static int log_line_is_final( const char *line )
{
    if (!strncmp( line, "[EXIT]", 6 )) return 2;
    if (!strncmp( line, "[LIFECYCLE] final", 17 )) return 3;
    if (!strncmp( line, "[LIFECYCLE] verdict", 19 )) return 4;
    return 0;
}

static int log_write_budgeted( FILE *file, unsigned long long *used, int *noted,
                               unsigned int *final_seen, int priority, const char *data, size_t len )
{
    unsigned long long limit = CARAFE_LOG_SINK_BYTES;
    size_t wrote;

    if (!file || !len) return 0;
    if (priority >= 2)
    {
        unsigned int bit = 1u << (priority - 2);
        const unsigned long long room = CARAFE_LOG_SINK_BYTES > CARAFE_LOG_FINAL_TAIL + CARAFE_LOG_URGENT_TAIL ?
                                        CARAFE_LOG_SINK_BYTES - CARAFE_LOG_FINAL_TAIL - CARAFE_LOG_URGENT_TAIL : 0;

        /* Every [EXIT] step is written while the log is within its budget: once
         * each kind was written, the later steps of the way out (which one it
         * took, a step that did not finish) never reached the log. Only in the
         * final tail is each kind written once. */
        if (priority == 2 && *used <= room && len <= room - *used)
        {
            /* The tail keeps its one [EXIT] line for when the budget is spent. */
            wrote = fwrite( data, 1, len, file );
            *used += wrote;
            return wrote == len;
        }
        if ((*final_seen & bit) || len > 1024 || *used > limit || len > limit - *used) return 0;
        wrote = fwrite( data, 1, len, file );
        *used += wrote;
        if (wrote == len) *final_seen |= bit;
        return wrote == len;
    }
    if (priority < 2) limit = limit > CARAFE_LOG_FINAL_TAIL ? limit - CARAFE_LOG_FINAL_TAIL : 0;
    if (!priority) limit = limit > CARAFE_LOG_URGENT_TAIL ? limit - CARAFE_LOG_URGENT_TAIL : 0;
    if (*used > limit || len > limit - *used)
    {
        if (!priority && noted && !*noted)
        {
            char note[128];
            int note_len;

            *noted = 1;
            note_len = snprintf( note, sizeof(note),
                                 "[LOG] the log reached its %llu MiB budget; only terminal lines follow\n",
                                 (unsigned long long)(CARAFE_LOG_SINK_BYTES / (1024 * 1024)) );
            if (note_len > 0 && CARAFE_LOG_SINK_BYTES > CARAFE_LOG_FINAL_TAIL &&
                *used < CARAFE_LOG_SINK_BYTES - CARAFE_LOG_FINAL_TAIL &&
                (unsigned long long)note_len <= CARAFE_LOG_SINK_BYTES - CARAFE_LOG_FINAL_TAIL - *used)
            {
                wrote = fwrite( note, 1, note_len, file );
                *used += wrote;
                fflush( file );
            }
        }
        return 0;
    }
    wrote = fwrite( data, 1, len, file );
    *used += wrote;
    return wrote == len;
}

static void runtime_tick_std_streams(void);
static void runtime_report_interpreter(void);

/* Set at startup unless gl-noclean.txt or gl-clean.txt chose: the cache clean
 * of pinned GPU buffers before each submission goes off and on. */
static int clean_alternates;
extern int wine_nx_nouveau_skip_clean __attribute__((weak));

/* A test of the clean libdrm_nouveau does before every GPU submission, ~12% of
 * Direct3D's drawing thread in NFSU2: from a minute in, 30 seconds off, 30
 * seconds on. [PROGRESS] cleans= stops growing while it is off, so one race
 * shows its cost, and whether anything flickers shows whether the GPU needs it. */
static void runtime_alternate_clean(void)
{
    static u64 start;
    static int last = -1;
    u64 now = armGetSystemTick(), seconds;
    int skip;

    if (!clean_alternates) return;
    if (!start) start = now;
    seconds = armTicksToNs( now - start ) / 1000000000ull;
    skip = seconds >= 60 && (seconds / 30) % 2 == 0;
    if (skip == last) return;
    last = skip;
    wine_nx_nouveau_skip_clean = skip;
    if (log_file)
    {
        char line[96];
        int len;

        pthread_mutex_lock( &log_mutex );
        len = snprintf( line, sizeof(line), "[CLEAN] %s at %llus\n",
                        skip ? "off" : "on", (unsigned long long)seconds );
        if (len > 0) log_write_budgeted( log_file, &log_file_bytes, &log_file_budget_noted, &log_file_final_seen, 0, line, len );
        pthread_mutex_unlock( &log_mutex );
    }
}

/* Watches for the program stopping without stopping. It runs on a thread of its
 * own, and touches nothing but the kernel: the flusher below shares its lot with
 * whatever the program is stuck in -- the card, a lock of Wine's -- and a watch
 * kept there would be stuck in the same place and say nothing, which is what a
 * hang looked like until now. */
static void log_line( const char *fmt, ... ) __attribute__((format(printf,1,2)));

#ifdef WINE_NX_SWAP_POC
static void runtime_report_swap_io(void)
{
    const struct swap_file *file = &game_swap;
    if (!__atomic_load_n( &game_swap_open, __ATOMIC_ACQUIRE )) return;
    log_line( "[SWAP-IO] used_mb=%llu scan_k=%llu scan_ms=%llu no_run=%llu "
              "writes=%llu write_mb=%llu write_ms=%llu max_write_ms=%llu "
              "reads=%llu read_mb=%llu read_ms=%llu max_read_ms=%llu errors=%llu/%llu fs=0x%x",
              (unsigned long long)(__atomic_load_n( &file->used_units, __ATOMIC_RELAXED ) * SWAP_FILE_UNIT) >> 20,
              (unsigned long long)__atomic_load_n( &file->scan_units, __ATOMIC_RELAXED ) >> 10,
              (unsigned long long)(armTicksToNs( __atomic_load_n( &file->scan_ticks, __ATOMIC_RELAXED ) ) / 1000000),
              (unsigned long long)__atomic_load_n( &file->no_run, __ATOMIC_RELAXED ),
              (unsigned long long)__atomic_load_n( &file->writes, __ATOMIC_RELAXED ),
              (unsigned long long)__atomic_load_n( &file->write_bytes, __ATOMIC_RELAXED ) >> 20,
              (unsigned long long)(armTicksToNs( __atomic_load_n( &file->write_ticks, __ATOMIC_RELAXED ) ) / 1000000),
              (unsigned long long)(armTicksToNs( __atomic_load_n( &file->max_write_ticks, __ATOMIC_RELAXED ) ) / 1000000),
              (unsigned long long)__atomic_load_n( &file->reads, __ATOMIC_RELAXED ),
              (unsigned long long)__atomic_load_n( &file->read_bytes, __ATOMIC_RELAXED ) >> 20,
              (unsigned long long)(armTicksToNs( __atomic_load_n( &file->read_ticks, __ATOMIC_RELAXED ) ) / 1000000),
              (unsigned long long)(armTicksToNs( __atomic_load_n( &file->max_read_ticks, __ATOMIC_RELAXED ) ) / 1000000),
              (unsigned long long)__atomic_load_n( &file->write_errors, __ATOMIC_RELAXED ),
              (unsigned long long)__atomic_load_n( &file->read_errors, __ATOMIC_RELAXED ),
              (unsigned int)__atomic_load_n( &file->store.fs_error, __ATOMIC_RELAXED ) );
}
#endif

static volatile int stall_watch_quit;
static int stall_watch_running;
/* Set once the program is about to start: the launcher draws no frame the
 * watch counts, and while someone picks a game there is no thread to look at. */
static int stall_watch_armed;
static Thread stall_watch_thread;

/* Flushing each line to the SD card serialized every thread behind the file
 * lock. Buffer instead and flush often enough that a hang loses under 200 ms.
 * The same thread emits idle partial output lines and reports interpreter speed. */
static int log_flusher_quit, log_flusher_ended;
static pthread_t log_flusher_thread;
static int runtime_profile;
static volatile int wine_nx_overlay_poll_armed;

extern void carafeLoadingTick( void ) __attribute__((weak));
extern void carafeSettingsTick( void ) __attribute__((weak));
extern void carafeSettingsEnd( void ) __attribute__((weak));
extern _Bool carafeMenuVisible( void ) __attribute__((weak));
extern void carafeErrorMissingDll( const char *name ) __attribute__((weak));
extern _Bool carafeErrorRelaunch( const char *own_nro, unsigned int exit_code ) __attribute__((weak));
extern _Bool carafeErrorRestart( unsigned int exit_code ) __attribute__((weak));
static void wine_nx_runtime_overlay_poll( void );

static void *log_flusher( void *arg )
{
    unsigned int ticks = 0;
    u64 last_200ms = armGetSystemTick();

    (void)arg;
    while (!__atomic_load_n( &log_flusher_quit, __ATOMIC_RELAXED ))
    {
        u64 now;
        s64 sleep_ns = 100000000LL;

        if (__atomic_load_n( &wine_nx_overlay_poll_armed, __ATOMIC_ACQUIRE ) && wine_nx_osk_visible())
            sleep_ns = 33000000LL;
        svcSleepThread( sleep_ns );
        wine_nx_runtime_overlay_poll();
        if (carafeLoadingTick) carafeLoadingTick();
        if (carafeSettingsTick) carafeSettingsTick();
        now = armGetSystemTick();
        if (armTicksToNs( now - last_200ms ) < 200000000ULL) continue;
        last_200ms = now;
        runtime_tick_std_streams();
        if (++ticks % 25 == 0)
        {
#ifdef WINE_NX_SWAP_POC
            if (__atomic_load_n( &game_swap_open, __ATOMIC_ACQUIRE ))
            {
                horizon_swap_report();
                runtime_report_swap_io();
            }
            if (runtime_profile) horizon_swap_native_profile();
#endif
            runtime_report_interpreter();
        }
        if (ticks % 5 == 0)
        {
            extern int horizon_registry_flush(void);
            horizon_registry_flush();
        }
        if (ticks % 10 == 0) wine_nx_thread_balance();
        runtime_alternate_clean();
        pthread_mutex_lock( &log_mutex );
        fflush( log_file );
        if (game_log_file) fflush( game_log_file );
        pthread_mutex_unlock( &log_mutex );
        if (&horizon_trace_flush) horizon_trace_flush();
        /* Writes held back from the card, the log's own among them: they
         * reach it as soon as they did when every write went straight out. */
        wine_nx_sd_cache_flush();
    }
    __atomic_store_n( &log_flusher_ended, 1, __ATOMIC_RELEASE );
    return NULL;
}

/* A running thread keeps its stack, which libnx maps out of the heap, lent to
 * the mapping: the loader then cannot reset the heap and gives up with
 * InvalidMemoryState. Every thread this runtime owns has to end before it does. */
/* Its stack is heap lent to it, like every thread's, so it has to end and be
 * waited for before the loader can take the process back. */
static void stop_stall_watch( void )
{
    if (!stall_watch_running) return;
    stall_watch_running = 0;
    __atomic_store_n( (int *)&stall_watch_quit, 1, __ATOMIC_RELAXED );
    if (R_SUCCEEDED( waitSingle( waiterForThread( &stall_watch_thread ), 3000000000ULL ) ))
        threadClose( &stall_watch_thread );
    else log_line( "[EXIT] the stall watch did not end; its stack stays lent out" );
}

static void stop_log_flusher( void )
{
    int i;

    stop_stall_watch();
    if (!log_flusher_running) return;
    __atomic_store_n( &log_flusher_quit, 1, __ATOMIC_RELAXED );
    /* Bounded: a tick that does not come back (the registry's or the card's
     * writes, the menu's) would otherwise hold the way out for ever, with the
     * screen as it was. Its stack then stays lent, and the log says so. */
    for (i = 0; i < 60 && !__atomic_load_n( &log_flusher_ended, __ATOMIC_ACQUIRE ); i++)
        svcSleepThread( 50000000LL );
    log_flusher_running = 0;
    if (!__atomic_load_n( &log_flusher_ended, __ATOMIC_ACQUIRE ))
    {
        log_line( "[EXIT] the log's flusher did not end in 3 s; its stack stays lent out" );
        return;
    }
    pthread_join( log_flusher_thread, NULL );
    /* What the settings menu changed and that thread had not written yet. */
    if (carafeSettingsEnd) carafeSettingsEnd();
}

/* Logging must not be able to stop the program. The flusher holds this lock
 * while it writes to the card, and a write that does not come back would
 * otherwise take every thread that logs a line down with it -- which looks
 * exactly like the game hanging. A line that cannot be written is dropped and
 * counted instead. */
static unsigned int log_lines_dropped;

static int log_lock_bounded( void )
{
    int i;

    /* Another thread's line takes microseconds to write: yield for it
     * first, and sleep a millisecond at a time only while the flusher is
     * busy with the card. */
    for (i = 0; i < 16; i++)
    {
        if (!pthread_mutex_trylock( &log_mutex )) return 1;
        svcSleepThread( 0 );
    }
    for (i = 0; i < 50; i++)
    {
        if (!pthread_mutex_trylock( &log_mutex )) return 1;
        svcSleepThread( 1000000LL );
    }
    __atomic_add_fetch( &log_lines_dropped, 1, __ATOMIC_RELAXED );
    return 0;
}

static void log_line( const char *fmt, ... )
{
    /* The software console aborts the process (framebufferBegin →
     * diagAbortWithResult) when driven from any thread but the one that
     * called consoleInit, including exception handlers running on Wine
     * secondary threads.  Off the main thread, log to the file only. */
    int on_main = wine_nx_console_active && !wine_nx_console_quiet &&
                  (!log_main_thread_set || pthread_equal( pthread_self(), log_main_thread ));
    char line[1024];
    va_list args;
    int len;

    va_start( args, fmt );
    len = vsnprintf( line, sizeof(line) - 1, fmt, args );
    va_end( args );
    if (len < 0) return;
    if (len > (int)sizeof(line) - 2) len = sizeof(line) - 2;
    line[len++] = '\n';
    line[len] = 0;

    /* Syscall traces stay in the file: each console update presents a frame. */
    if (on_main && strncmp( line, "[SYSCALL]", 9 )) fputs( line, stdout );

    if (log_file && log_lock_bounded())
    {
        /* One write per line, so concurrent threads never interleave. */
        int urgent = log_line_is_urgent( line );
        int final = log_line_is_final( line );
        int priority = final ? final : urgent;
        unsigned int dropped = __atomic_exchange_n( &log_lines_dropped, 0, __ATOMIC_RELAXED );

        if (dropped)
        {
            char note[96];
            int note_len;

            note_len = snprintf( note, sizeof(note), "[LOG] %u lines dropped while the card was busy\n",
                                 dropped );
            if (note_len > 0)
                log_write_budgeted( log_file, &log_file_bytes, &log_file_budget_noted, &log_file_final_seen, 1, note, note_len );
        }
        log_write_budgeted( log_file, &log_file_bytes, &log_file_budget_noted, &log_file_final_seen, priority, line, len );
        if (!log_flusher_running || urgent) fflush( log_file );
        if (game_log_file)
        {
            log_write_budgeted( game_log_file, &game_log_bytes, &game_log_budget_noted,
                                &game_log_final_seen, priority, line, len );
            if (!log_flusher_running || urgent) fflush( game_log_file );
        }
        pthread_mutex_unlock( &log_mutex );
    }
    if (on_main && strncmp( line, "[SYSCALL]", 9 )) consoleUpdate( NULL );
}

/* A program's own log, kept from the moment it is about to start: everything
 * the runtime has said so far, and everything it says from here. The launcher's
 * next run opens autorun_runtime.log afresh, and without this the run that
 * mattered is gone before it can be read off the card. */
extern int wine_nx_runtime_verbose;

static int log_is_runtime_path( const char *path )
{
    const char *base = strrchr( path, '/' );

    return !strcasecmp( base ? base + 1 : path, "autorun_runtime.log" );
}

static void open_game_log( const char *target )
{
    char path[512], name[128];
    const char *base = strrchr( target, '/' );
    FILE *sofar;
    size_t i, len;

    if (!log_file) return;
    base = base ? base + 1 : target;
    if (!base[0]) return;
    for (i = 0; base[i] && i < sizeof(name) - 1; i++)
    {
        char c = base[i];

        /* A name a card can hold, and one word: "Halo - Combat Evolved" is a
         * folder, but HALO.EXE is what the file is called. */
        name[i] = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                  c == '.' || c == '-' || c == '_' ? c : '-';
    }
    name[i] = 0;
    if ((len = strlen( name )) > 4 && !strcasecmp( name + len - 4, ".exe" )) name[len - 4] = 0;
    /* Beside the runtime's own log, named after the program, the Mesa and the
     * diagnostics the run had on, so a run verbose or profiled does not
     * replace the plain one it is being compared with: Sims2EP9.log,
     * Sims2EP9_verbose_profiler.log. */
    snprintf( path, sizeof(path), "%s/%s%s%s.log", RUNTIME_LOGS, name,
              wine_nx_runtime_verbose ? "_verbose" : "", runtime_profile ? "_profiler" : "" );

    if (log_is_runtime_path( path )) return;

    pthread_mutex_lock( &log_mutex );
    fflush( log_file );
    game_log_bytes = 0;
    game_log_budget_noted = 0;
    game_log_final_seen = 0;
    if ((game_log_file = fopen( path, "w" )))
    {
        setvbuf( game_log_file, game_log_file_buffer, _IOFBF, sizeof(game_log_file_buffer) );
        /* What was said before this point, so the file stands on its own. */
        if ((sofar = fopen( RUNTIME_LOG, "r" )))
        {
            char chunk[4096];
            size_t got;

            while ((got = fread( chunk, 1, sizeof(chunk), sofar )) > 0)
                if (!log_write_budgeted( game_log_file, &game_log_bytes, &game_log_budget_noted,
                                         &game_log_final_seen, 1, chunk, got )) break;
            fclose( sofar );
        }
        fflush( game_log_file );
    }
    pthread_mutex_unlock( &log_mutex );
    log_line( "[LOG] this run is kept in %s", path );
}

static int stall_report_asked;

void wine_nx_stall_report_soon( void )
{
    __atomic_store_n( &stall_report_asked, 1, __ATOMIC_RELEASE );
}

static void stall_watch( void *arg )
{
    extern unsigned int wine_nx_gl_swaps __attribute__((weak));
    extern unsigned int wine_nx_vk_presents __attribute__((weak));
    unsigned int quiet = 0, last_frames = ~0u, reported = 0;

    (void)arg;
    while (!__atomic_load_n( (int *)&stall_watch_quit, __ATOMIC_RELAXED ))
    {
        unsigned int frames;
        int i;

        /* Five seconds, in slices, so quitting does not wait for them. */
        for (i = 0; i < 50 && !__atomic_load_n( (int *)&stall_watch_quit, __ATOMIC_RELAXED ); i++)
        {
            svcSleepThread( 100000000LL );
            if (!__atomic_exchange_n( &stall_report_asked, 0, __ATOMIC_ACQ_REL )) continue;
            log_line( "[STALL] a thread has waited 5 s for a place; where the threads are standing" );
            wine_nx_threads_report_stalled();
        }
        frames = __atomic_load_n( &wine_nx_fb_frames, __ATOMIC_RELAXED ) +
                 (&wine_nx_gl_swaps ? __atomic_load_n( &wine_nx_gl_swaps, __ATOMIC_RELAXED ) : 0) +
                 wine_nx_compositor_frames_fast() +
                 (&wine_nx_vk_presents ? __atomic_load_n( &wine_nx_vk_presents, __ATOMIC_RELAXED ) : 0);
        if (frames != last_frames || !__atomic_load_n( &stall_watch_armed, __ATOMIC_ACQUIRE ))
        {
            quiet = 0;
            reported = 0;
        }
        else quiet++;
        last_frames = frames;
        /* Ten seconds without a frame. A game loading a level does that too, so
         * this says its piece three times and then leaves the log alone. */
        if (quiet >= 2 && reported < 3)
        {
            log_line( "[STALL] no frame drawn for %u s; where the threads are standing", quiet * 5 );
            wine_nx_threads_report_stalled();
            reported++;
        }
    }
}


void wine_nx_runtime_trace( const char *msg )
{
    log_line( "%s", msg );
}

void wine_nx_runtime_log_flush( void )
{
    pthread_mutex_lock( &log_mutex );
    if (log_file) fflush( log_file );
    if (game_log_file) fflush( game_log_file );
    pthread_mutex_unlock( &log_mutex );
    if (&horizon_trace_flush) horizon_trace_flush();
    wine_nx_sd_cache_flush();
}

/* The runtime's native stderr, which nothing reads on the Switch: Mesa's
 * nouveau prints its errors there (NOUVEAU_ERR is an fprintf to stderr), and
 * so do others. Every thread has a stream of its own, but they all write
 * through the device stderr is, which this takes over once the console has
 * set it (consoleExit leaves it): into the log as [NATIVE-STDERR] lines, the
 * first 512 and from then on every time their number doubles. */
static Mutex native_stderr_mutex;
static char native_stderr_line[512];
static size_t native_stderr_len;
static unsigned int native_stderr_lines;

static ssize_t native_stderr_write( struct _reent *r, void *fd, const char *ptr, size_t len )
{
    size_t done = 0;

    (void)r;
    (void)fd;
    while (done < len)
    {
        char line[sizeof(native_stderr_line)];
        unsigned int n = 0;

        line[0] = 0;
        mutexLock( &native_stderr_mutex );
        for (; done < len; done++)
        {
            char c = ptr[done];

            if (c == '\n' || native_stderr_len >= sizeof(native_stderr_line) - 1)
            {
                memcpy( line, native_stderr_line, native_stderr_len );
                line[native_stderr_len] = 0;
                native_stderr_len = 0;
                n = ++native_stderr_lines;
                if (c == '\n') done++;
                break;
            }
            if (c != '\r') native_stderr_line[native_stderr_len++] = c;
        }
        mutexUnlock( &native_stderr_mutex );
        /* Outside the lock: the log takes its own. */
        if (line[0] && (n <= 512 || !(n & (n - 1)))) log_line( "[NATIVE-STDERR] %s", line );
    }
    return len;
}

static const devoptab_t native_stderr_device = { .name = "stderr", .write_r = native_stderr_write };

static void runtime_native_stderr_hook( void )
{
    devoptab_list[STD_ERR] = &native_stderr_device;
}

void wine_nx_runtime_open_error_log( void )
{
    pthread_mutex_lock( &log_mutex );
    if (!log_file)
    {
        mkdir( "sdmc:/switch", 0777 );
        mkdir( RUNTIME_DIR, 0777 );
        mkdir( RUNTIME_LOGS, 0777 );
        if ((log_file = fopen( RUNTIME_LOG, "a" )))
            setvbuf( log_file, log_file_buffer, _IOFBF, sizeof(log_file_buffer) );
    }
    pthread_mutex_unlock( &log_mutex );
}

/* Per-operation traces (system calls, server requests, fonts, window painting)
 * are formatted and written to the SD card as they happen, which slows the
 * whole program down. Their call sites check this first; it is set from
 * sdmc:/switch/wine/verbose.txt containing 1. */
int wine_nx_runtime_verbose;
static enum launcher_d3d_renderer runtime_d3d;
static enum dxvk_source runtime_dxvk_source;
static int runtime_fex;
/* The program asked for the FEX build with Carafe's patches, of this version
 * or the newest on the card; and whether it is the one in system32. */
static int runtime_fex_carafe;
static char runtime_fex_version[32];
static int runtime_fex_carafe_active;
static int runtime_four_cores;
/* Carafe's reports and its orchestrator run on the log's thread, which starts
 * before the launcher: they ask here, and hear "not yet" (-1) until the
 * settings of the program that is about to start have been read. */
static int runtime_program_settings_read, runtime_orchestrator;
extern int carafe_lock_boost_enabled __attribute__((weak));  /* carafe_lock_boost.c */

int wine_nx_program_profiling( void )
{
    if (!__atomic_load_n( &runtime_program_settings_read, __ATOMIC_ACQUIRE )) return -1;
    return runtime_profile != 0;
}

int wine_nx_program_orchestrating( void )
{
    if (!__atomic_load_n( &runtime_program_settings_read, __ATOMIC_ACQUIRE )) return -1;
    return runtime_orchestrator != 0;
}
static int runtime_language;  /* of console_languages */
static int runtime_dxvk_hud;
static char runtime_vkd3d_version[32];
static char runtime_dxvk_version[32];
/* OpenAL Soft from the DLL repository, for the program's sound: 0 the library
 * Windows would have, 1 with its headphone rendering (HRTF), 2 without. */
static int runtime_openal;
/* Where it is kept relative to C:, as DXVK's d3d9.dll is in drive_c/dxvk, and
 * the name the program looks for. Both of OpenAL Soft's builds are called
 * OpenAL32.dll - that is the name a program imports - so which one a program
 * gets is the directory's: 32-bit and 64-bit can't share one. */
#define RUNTIME_OPENAL_DIR32 "openal-soft"
#define RUNTIME_OPENAL_DIR64 "openal-soft64"
#define RUNTIME_OPENAL_DLL "OpenAL32.dll"
/* DSOAL's dsound.dll, for a 32-bit program set to it (enum
 * launcher_directsound). It opens C:\openal-soft\OpenAL32.dll itself, by
 * path, whatever OpenAL the program has. */
static int runtime_directsound;
#define RUNTIME_DSOAL_DIR "dsoal"
#define RUNTIME_DSOAL_DLL "dsound.dll"

/* libdrm_nouveau's switch for CPU-cacheable pinned GPU memory, cleared by
 * sdmc:/switch/wine/gl-uncached.txt containing 1. */
extern int wine_nx_nouveau_pin_cached __attribute__((weak));
/* Set by sdmc:/switch/wine/gl-noclean.txt containing 1: submissions skip the CPU
 * cache clean of pinned GPU buffers, to see whether the GPU needs it. */
extern int wine_nx_nouveau_skip_clean __attribute__((weak));

/* Whether the display driver registers its GPU, source and monitor with
 * win32u's device manager, which programs enumerate and wined3d insists on.
 * sdmc:/switch/wine/no-display-devices.txt containing 1 goes back to the
 * forced virtual screen, in case that walk of the registry misbehaves. */
int wine_nx_display_devices = 1;

/* How a program that asked for a display mode of its own fills the console's
 * screen. Read by win32u's mapping (source_virt_to_raw_ratios in
 * dlls/win32u/sysparams.c), which is at once what the screen shows of an
 * OpenGL program and where a finger's points land, and by nx_place_picture in
 * dlls/win32u/vulkan.c for a Vulkan or Direct3D one's picture
 * (picture_place.h): 0 the whole picture with black bars round it, 1 the
 * picture filling the screen with its edges cropped, 2 stretched to it, 3 at
 * its own size in the middle. The launcher's "Picture of another mode" setting
 * owns it; picture-mode: "whole", "edges", "stretched" or "own-size" in
 * config/settings.json says the same. */
int wine_nx_picture_mode = 0;

/* Whether a display mode a program asks for is emulated by win32u: its OpenGL
 * then draws into a framebuffer object of the mode's size, which an internal
 * context of win32u's, sharing the program's objects, blits to the window at
 * every swap (dlls/win32u/opengl.c, framebuffer_surface). Upstream Autorun has
 * this off on the Switch; this fork has it on, for the picture modes. On
 * mesa-switch's nvc0 the two contexts share textures and one pushbuffer, and
 * Vampire: The Masquerade - Redemption, which asks for 640x480, latches
 * "corrupt or oversized bufctx list" here and not upstream. mode-emulation in
 * config/settings.json, or mode-emulation=0 in a program's settings file,
 * turns it off: the program's OpenGL then draws to the window's surface itself,
 * as upstream's does. Read by sysparams_init. */
int wine_nx_emulate_modeset = 1;

/* gl-old-extensions=1 in a program's settings: glGetString( GL_EXTENSIONS )
 * gives it the short list an old driver had (dlls/opengl32/unix_wgl.c), for a
 * game whose buffer the full list overruns. */
int wine_nx_gl_old_extensions;

/* gl-no-finish=1 in a program's settings: an OpenGL program that waits for the
 * GPU with glFinish goes on at once (dlls/opengl32/unix_wgl.c). Read at every
 * call, so Carafe's menu changes it while the program runs. */
int wine_nx_gl_no_finish;

/* widescreen=1 in a program's settings: an OpenGL program that only knows 4:3
 * is stretched over the screen and sees as much more at the sides
 * (gl_widescreen.h; opengl32's unix_wgl.c, win32u's opengl.c and
 * winnx_opengl.c). Its picture is always the stretched one. */
int wine_nx_gl_widescreen;

/* ambient-occlusion=low, medium, high or ultra in a program's settings, 1 to 4: shadows in
 * corners out of its depth buffer (gl_ao.h; opengl32's unix_wgl.c, win32u's
 * winnx_opengl.c and winnx_ao.h), and what of them is shown. Read at every
 * frame, while what they need is made only for a program that began with them. */
int wine_nx_ambient_occlusion, wine_nx_ambient_occlusion_view, wine_nx_ambient_occlusion_began;

/* bloom=light, medium or strong in a program's settings, 1 to 3: what is
 * bright shines onto what is round it (gl_bloom.h; opengl32's unix_wgl.c,
 * win32u's winnx_opengl.c and winnx_bloom.h). Read at every frame. */
int wine_nx_bloom;

/* distance-fog=light, medium or strong in a program's settings, 1 to 3: air
 * before what is far away in an OpenGL program's world (gl_fog.h; opengl32's
 * unix_wgl.c, win32u's winnx_opengl.c). Read at every frame, while the world
 * is followed only in a program that began with it, bump mapping, ambient
 * occlusion or bloom. */
int wine_nx_distance_fog, wine_nx_distance_fog_began;

/* bump-mapping=light, medium or strong in a program's settings, 1 to 3: what
 * textures paint has a relief (look.h, gl_bump.h; opengl32's unix_wgl.c, win32u's
 * winnx_opengl.c and winnx_look.h). Read at every frame; one that began with it
 * has it before its own 2D and by its depth buffer. */
int wine_nx_bump_mapping;

/* clarity= and trails=light, medium or strong in a program's settings, 1 to 3
 * (gl_look.h; win32u's winnx_opengl.c and winnx_look.h): what differs from its
 * surroundings does more, and what moves leaves an echo behind. And
 * sharpness-by-depth=1: FSR's sharpening is for what is near. Read at every
 * frame, while a Vulkan program's depth is followed only if that began with it,
 * ambient occlusion or bump mapping. */
int wine_nx_clarity, wine_nx_trails;
int wine_nx_sharpness_by_depth, wine_nx_sharpness_by_depth_began;

/* render-resolution in a program's settings: the size an OpenGL program draws
 * its window's picture at, whatever its own menu says, enlarged when shown
 * (gl_render_scale.h; win32u's opengl.c and winnx_opengl.c, opengl32's
 * unix_wgl.c). 0 for its own. */
int wine_nx_render_width, wine_nx_render_height;

/* gl-batch=0 in a program's settings: a 32-bit program's OpenGL calls that
 * only set state cross into the unix side one by one, as they did before
 * opengl32 kept them in batches (dlls/opengl32/private.h), for a game the
 * batches would not suit. On unless set off. */
static int runtime_gl_batch_off;
/* cs-wait-slices=0 in the game's settings: a critical section's wait sleeps
 * its 5 s whole again, as before, when its flag was given and no wake came
 * (dlls/ntdll/unix/horizon_cs_wait.h, horizon_cs_wait_slices; DmC's 5 s
 * pauses, from qret/autorun c51fec67). On by default. */
static int runtime_cs_wait_slices = 1;
extern int horizon_cs_wait_slices;
/* home-flush in settings.json: closing a program from the HOME menu writes out
 * what is held for the card first (home_flush.c, from qret/autorun da922403). */
static int runtime_home_flush = 1;

/* What a program is told of memory, in MB, 0 for what it is told without
 * (video-memory and memory in its settings, launcher_settings.h): Wine's unix
 * side reads WINE_NX_VIDEO_MEMORY_MB (win32u's GPU and WGL renderer) and
 * WINE_NX_MEMORY_MB (ntdll's memory status). */
static int runtime_video_memory_mb, runtime_memory_mb;

/* Whether a thread's long quick run of yields (Sleep(0), SwitchToThread, a
 * wait that timed out, a message poll that found nothing) sleeps a little each
 * instead of keeping its core busy (dlls/ntdll/unix/horizon_yield_backoff.h,
 * read by NtYieldExecution). yield-backoff in config/settings.json, or
 * yield-backoff=0 in a program's settings file, turns it off. */
int wine_nx_yield_backoff = 1;

/* Whether the frame rate is drawn over the program's OpenGL frames
 * (dlls/win32u/winnx_opengl.c, winnx_fps.h): its DXVK HUD setting is on, and
 * DXVK's own HUD never sees a game drawn through OpenGL, Wine's Direct3D
 * among them. For the Wine renderer the launcher calls it FPS counter. */
int wine_nx_fps_counter;

/* Whether a program's frame rate goes to FPSLocker and FPSLocker's target and
 * display sync come back (saltynx.c, fpslocker.h). fpslocker in
 * config/settings.json, or fpslocker=0 in a program's settings file, turns it
 * off. */
int wine_nx_fpslocker = 1;
/* Low latency (low_latency.c), the program's setting. */
extern int wine_nx_low_latency;
/* Automatic refresh rate (saltynx.c, refresh_auto.h), the program's setting. */
extern int wine_nx_auto_refresh;
/* The program's VSync setting, over the game's own: 1, a frame of OpenGL and
 * wined3d waits for the display's refresh whatever interval the game asked
 * for (one asking for every second refresh keeps it); 0, frames go out at
 * once (dlls/win32u/winnx_opengl.c). DXVK and Vulkan have it from dxvk.conf
 * and wine_nx_graphics_configure. */
int wine_nx_vsync = 1;

/* The DXVK payload a program runs with has a ddraw.dll of its own (DXVK-Sarek's
 * D3D7 over D3D9): that one passes DirectDraw on to Wine's, whose wined3d then
 * makes an OpenGL surface for the window before DXVK asks for its Vulkan
 * surface. The screen has one NWindow, the OpenGL surface took it and
 * "[NXVK] screen busy; Vulkan surface refused" ended Vampire: The Masquerade -
 * Redemption at CreateDevice. With this set, and once the program has started
 * Vulkan, OpenGL surfaces are made offscreen (winnx_opengl.c). */
int wine_nx_dxvk_wraps_ddraw;

static const char *picture_mode_text( int mode )
{
    switch (mode)
    {
    case 1: return "fills the screen, edges cropped";
    case 2: return "stretched to the screen";
    case 3: return "its own size, in the middle";
    default: return "whole, with black bars";
    }
}

/* Whether the win32u Switch driver opens the on-screen keyboard by itself
 * when an edit-like control gets keyboard focus (dlls/win32u/winnx_drv.c).
 * keyboard-on-text-focus: false in config/settings.json turns that off (an
 * older card's no-swkbd-auto.txt is moved into it), leaving
 * programs to open it themselves through NtUserShowSoftwareKeyboard. */
int wine_nx_swkbd_auto_enabled = 1;
struct input_profile wine_nx_input_profile;
static pthread_mutex_t wine_nx_input_profile_mutex = PTHREAD_MUTEX_INITIALIZER;
uint64_t wine_nx_input_swallowed;
/* The game's shortcuts (input_profile.h): the buttons the game must not see
 * now, and those it must see though let go (a - tapped alone), for the pad
 * xinput_unix.c reports as well. */
uint64_t wine_nx_input_shortcut_hidden, wine_nx_input_shortcut_extra;
extern void wine_nx_xinput_vibration_stop( void ) __attribute__((weak));

void wine_nx_input_profile_get( struct input_profile *out )
{
    pthread_mutex_lock( &wine_nx_input_profile_mutex );
    *out = wine_nx_input_profile;
    pthread_mutex_unlock( &wine_nx_input_profile_mutex );
}

/* Said where the profile is set (the program's settings as it starts, the
 * settings menu later), and again when what it says changes. Said from the
 * input thread's first poll, it showed zeros whenever that poll came before the
 * program's settings were read, as if the stick could not move the cursor. */
extern void carafeMenuSetOpacity( int percent ) __attribute__((weak));   /* carafe_menu.c */

void wine_nx_input_profile_set( const struct input_profile *in )
{
    static int told, told_mode, told_speed, told_smooth, told_deadzone[2];
    int tell;

    pthread_mutex_lock( &wine_nx_input_profile_mutex );
    wine_nx_input_profile = *in;
    tell = !told || in->mode != told_mode || in->mouse_speed != told_speed || in->stick_smooth != told_smooth ||
           in->deadzone[0] != told_deadzone[0] || in->deadzone[1] != told_deadzone[1];
    told = 1;
    told_mode = in->mode;
    told_speed = in->mouse_speed;
    told_smooth = in->stick_smooth;
    told_deadzone[0] = in->deadzone[0];
    told_deadzone[1] = in->deadzone[1];
    pthread_mutex_unlock( &wine_nx_input_profile_mutex );
    /* A held trigger belongs to the old game. Stop output at the transition,
     * but preserve the pad edge state so that hold cannot retrigger it. */
    if (wine_nx_xinput_vibration_stop) wine_nx_xinput_vibration_stop();
    wine_nx_osk_set_opacity( in->keyboard_opacity );
    if (carafeMenuSetOpacity) carafeMenuSetOpacity( in->menu_opacity );
    if (in->hotbar)
    {
        struct wine_nx_hotbar bar = { .opacity = in->hotbar_opacity };
        unsigned int i;

        for (i = 0; i < INPUT_HOTBAR_SETS; i++)
            input_hotbar_set_label( in->hotbar, i, " > ", bar.title[i], sizeof(bar.title[i]) );
        for (i = 0; i < INPUT_HOTBAR_SLOTS; i++)
            input_hotbar_label( &in->hotbar_slots[i], bar.label[i], sizeof(bar.label[i]) );
        wine_nx_hotbar_set( &bar );
    }
    if (tell)
        log_line( "[POINTER] input mode %d, mouse speed %d, stick %s, deadzone %d/%d",
                  in->mode, in->mouse_speed, in->stick_smooth ? "smooth" : "direct", in->deadzone[0], in->deadzone[1] );
}

/***********************************************************************
 * Framebuffer platform hooks used by the win32u Switch display driver
 * (dlls/win32u/winnx_drv.c).  The driver renders into ordinary DIB memory;
 * these present the dirty pixels to the libnx framebuffer.
 */
#define WINE_NX_FB_W 1280
#define WINE_NX_FB_H 720

/* The drawn cursor, guarded by wine_nx_fb_mutex. */
static struct pointer_cursor wine_nx_cursor =
    { .x = WINE_NX_FB_W / 2, .y = WINE_NX_FB_H / 2, .width = WINE_NX_FB_W, .height = WINE_NX_FB_H };
static int wine_nx_cursor_moved;
static int wine_nx_cursor_visible = 1;  /* 0 while the program hides the mouse cursor */
static int wine_nx_gl_window;  /* an OpenGL window surface owns the screen's NWindow */
static int wine_nx_screen_reserved;
static int wine_nx_vk_surfaces;
static int wine_nx_vk_swapchains;
int wine_nx_window_picture_shown;
HANDLE wine_nx_window_picture_event;
int wine_nx_window_picture_pending;
static unsigned int wine_nx_picture_thread;
/* Controller and touchscreen state, guarded by wine_nx_pointer_mutex. */
static pthread_mutex_t wine_nx_pointer_mutex = PTHREAD_MUTEX_INITIALIZER;
static struct pointer_cursor wine_nx_pointer =
    { .x = WINE_NX_FB_W / 2, .y = WINE_NX_FB_H / 2, .width = WINE_NX_FB_W, .height = WINE_NX_FB_H };
static PadState wine_nx_pad;
static u64 wine_nx_pointer_tick;
static int wine_nx_pointer_ready;
/* What the polls saw since the last wine_nx_input_take(). */
static struct pointer_buttons wine_nx_pointer_buttons;
static int wine_nx_pointer_moved;
/* A touch points at a place, and the place is what Wine is given. */
static int wine_nx_pointer_placed;
/* The finger's magnifier (touch_loupe.h): whether it may come up (a program's
 * setting), and, while it is up, where the finger is. */
static int wine_nx_loupe_allowed_state;  /* off until a program's setting turns it on */
static int wine_nx_loupe_drawable_count;
static int wine_nx_loupe_delay_ms = TOUCH_LOUPE_DELAY_DEFAULT_MS;
static int wine_nx_loupe_zoom = TOUCH_LOUPE_ZOOM_DEFAULT;
static int wine_nx_loupe_shown, wine_nx_loupe_x, wine_nx_loupe_y;
/* A finger sending keys: where it went down, and how far it has gone since.
 * Half a centimetre of a 1280-pixel screen, so that a tap is not a direction. */
/* The position Wine last had, from a take or the program's SetCursorPos. */
static int wine_nx_pointer_sent_x = WINE_NX_FB_W / 2, wine_nx_pointer_sent_y = WINE_NX_FB_H / 2;

/* Take the screen from the text console and bring up a linear framebuffer. */
int wine_nx_fb_init(void)
{
    Result rc;
    if (wine_nx_fb_ready) return 0;
    if (wine_nx_gl_window) return -1;  /* an OpenGL surface has the screen */
    log_line( "[NXFB] fb_init: taking screen from console" );
    if (wine_nx_console_active)
    {
        consoleExit( NULL );
        wine_nx_console_active = 0;
    }
    rc = framebufferCreate( &wine_nx_fb, nwindowGetDefault(),
                            WINE_NX_FB_W, WINE_NX_FB_H, PIXEL_FORMAT_RGBA_8888, 3 );
    if (R_FAILED( rc ))
    {
        log_line( "[NXFB] framebufferCreate FAILED rc=0x%x", rc );
        return -1;
    }
    framebufferMakeLinear( &wine_nx_fb );
    wine_nx_fb_ready = 1;
    log_line( "[NXFB] framebuffer ready %dx%d", WINE_NX_FB_W, WINE_NX_FB_H );
    return 0;
}

/* Acquire the back buffer for writing; returns linear RGBA8888 pixels. */
void *wine_nx_fb_lock( int *width, int *height, int *stride_px )
{
    u32 stride = 0;
    void *bits = NULL;

    pthread_mutex_lock( &wine_nx_fb_mutex );
    if (!wine_nx_fb_ready && wine_nx_fb_init())
    {
        pthread_mutex_unlock( &wine_nx_fb_mutex );
        return NULL;
    }
    if (!wine_nx_fb_pending_bits)
    {
        wine_nx_fb_pending_bits = framebufferBegin( &wine_nx_fb, &stride );
        wine_nx_fb_pending_stride = (int)(stride / 4);
    }
    bits = wine_nx_fb_pending_bits;
    if (!bits)
    {
        pthread_mutex_unlock( &wine_nx_fb_mutex );
        return NULL;
    }
    wine_nx_fb_lock_depth++;
    if (width)     *width     = WINE_NX_FB_W;
    if (height)    *height    = WINE_NX_FB_H;
    if (stride_px) *stride_px = wine_nx_fb_pending_stride;
    return bits;
}

void wine_nx_fb_unlock(void)
{
    wine_nx_fb_pending_dirty = 1;
    if (wine_nx_fb_lock_depth > 0) wine_nx_fb_lock_depth--;
    pthread_mutex_unlock( &wine_nx_fb_mutex );
}

/* The OpenGL compositor (compositor.c) presents the screen, unless
 * sdmc:/switch/wine/framebuffer.txt containing 1 keeps the framebuffer. */
static int wine_nx_compositor_mode = 1;
extern const struct compositor_backend wine_nx_compositor_egl_backend;

/* Stop driving the text console, which shares the NWindow; for the compositor. */
void wine_nx_screen_leave_console(void)
{
    pthread_mutex_lock( &wine_nx_fb_mutex );
    if (wine_nx_console_active)
    {
        consoleExit( NULL );
        wine_nx_console_active = 0;
    }
    pthread_mutex_unlock( &wine_nx_fb_mutex );
}

/* Whether the compositor presents the screen, starting it on the first call.
 * The display driver asks before giving a window surface a layer, and an
 * OpenGL surface asks before it takes the screen, so the compositor never
 * starts, and never draws, while a program's OpenGL has the screen. */
int wine_nx_compositor_enabled(void)
{
    static int cursor_synced;
    int x, y, visible;

    if (!wine_nx_compositor_mode) return 0;
    /* The console shares the NWindow. Leave it from this Wine thread, as the
     * framebuffer does, not from the presenter. */
    if (!wine_nx_compositor_running()) wine_nx_screen_leave_console();
    if (wine_nx_compositor_start( &wine_nx_compositor_egl_backend, WINE_NX_FB_W, WINE_NX_FB_H )) return 0;
    if (!__atomic_exchange_n( &cursor_synced, 1, __ATOMIC_ACQ_REL ))
    {
        pthread_mutex_lock( &wine_nx_fb_mutex );
        x = (int)wine_nx_cursor.x;
        y = (int)wine_nx_cursor.y;
        visible = wine_nx_cursor_visible;
        pthread_mutex_unlock( &wine_nx_fb_mutex );
        wine_nx_compositor_cursor( x, y, visible );
    }
    return 1;
}

/* An OpenGL window surface takes the screen. libnx's framebuffer and EGL cannot
 * both queue buffers to the default NWindow, so the framebuffer is closed, or
 * the compositor gives the screen up, while the surface exists; GDI keeps
 * drawing into window surfaces, shown again once the surface is gone. Returns
 * NULL while another surface has the screen or the framebuffer is being drawn. */
void *wine_nx_gl_acquire_window(void)
{
    int compositor = wine_nx_compositor_enabled();
    NWindow *window = NULL;

    pthread_mutex_lock( &wine_nx_fb_mutex );
    if (!wine_nx_gl_window && !wine_nx_fb_lock_depth)
    {
        if (compositor)
            ;  /* suspended below, without this lock, as it waits for the presenter */
        else if (wine_nx_fb_ready)
        {
            framebufferClose( &wine_nx_fb );
            wine_nx_fb_ready = 0;
            wine_nx_fb_pending_bits = NULL;
            wine_nx_fb_pending_stride = 0;
            wine_nx_fb_pending_dirty = 0;
        }
        else if (wine_nx_console_active)
        {
            consoleExit( NULL );
            wine_nx_console_active = 0;
        }
        window = nwindowGetDefault();
        wine_nx_gl_window = 1;
    }
    pthread_mutex_unlock( &wine_nx_fb_mutex );
    if (window && compositor) wine_nx_compositor_suspend();
    if (window) nwindowSetDimensions( window, WINE_NX_FB_W, WINE_NX_FB_H );
    if (window) appletNotifyRunning( NULL );
    log_line( "[NXGL] %s", window ? "screen handed to an OpenGL surface" : "screen busy; OpenGL surface refused" );
    return window;
}

void *wine_nx_vk_reserve_window(void)
{
    NWindow *window = NULL;
    int surfaces = 0;

    if (!wine_nx_compositor_enabled()) return wine_nx_gl_acquire_window();
    pthread_mutex_lock( &wine_nx_fb_mutex );
    if (!wine_nx_gl_window && !wine_nx_fb_lock_depth)
    {
        window = nwindowGetDefault();
        wine_nx_gl_window = 1;
        wine_nx_screen_reserved = 1;
        surfaces = wine_nx_vk_surfaces = 1;
    }
    else if (wine_nx_vk_surfaces && !wine_nx_fb_lock_depth)
    {
        window = nwindowGetDefault();
        surfaces = ++wine_nx_vk_surfaces;
    }
    pthread_mutex_unlock( &wine_nx_fb_mutex );
    if (surfaces > 1)
        log_line( "[NXVK] screen shared with the Vulkan surface before it; %d surfaces hold it", surfaces );
    else
        log_line( "[NXVK] %s", window ? "screen reserved for a Vulkan surface; the compositor keeps it until a swapchain"
                                      : "screen busy; Vulkan surface refused" );
    return window;
}

void wine_nx_vk_take_window(void)
{
    int take;

    pthread_mutex_lock( &wine_nx_fb_mutex );
    take = wine_nx_screen_reserved;
    wine_nx_screen_reserved = 0;
    pthread_mutex_unlock( &wine_nx_fb_mutex );
    if (!take) return;
    wine_nx_compositor_suspend();
    nwindowSetDimensions( nwindowGetDefault(), WINE_NX_FB_W, WINE_NX_FB_H );
    appletNotifyRunning( NULL );
    log_line( "[NXVK] screen handed to the Vulkan swapchain" );
}

void wine_nx_vk_swapchain_made(void)
{
    __atomic_add_fetch( &wine_nx_vk_swapchains, 1, __ATOMIC_ACQ_REL );
}

void wine_nx_vk_swapchain_gone(void)
{
    __atomic_sub_fetch( &wine_nx_vk_swapchains, 1, __ATOMIC_ACQ_REL );
}

int wine_nx_screen_wants_pictures(void)
{
    extern int wine_nx_watch_window_pictures(void) __attribute__((weak));

    if (wine_nx_watch_window_pictures && !__atomic_load_n( &wine_nx_window_picture_shown, __ATOMIC_ACQUIRE ) &&
        wine_nx_watch_window_pictures())
        return 1;
    return __atomic_load_n( &wine_nx_vk_surfaces, __ATOMIC_ACQUIRE ) &&
           !__atomic_load_n( &wine_nx_screen_reserved, __ATOMIC_ACQUIRE );
}

void wine_nx_screen_input_waits(unsigned int thread)
{
    if (thread && __atomic_load_n( &wine_nx_picture_thread, __ATOMIC_ACQUIRE ) == thread)
        __atomic_store_n( &wine_nx_window_picture_shown, 1, __ATOMIC_RELEASE );
}

void wine_nx_window_picture_presented(void)
{
    if (__atomic_exchange_n( &wine_nx_window_picture_pending, 0, __ATOMIC_ACQ_REL ) &&
        !__atomic_exchange_n( &wine_nx_window_picture_shown, 1, __ATOMIC_ACQ_REL ))
        log_line( "[NXSCREEN] foreground primary surface submitted" );
}

void wine_nx_screen_picture_drawn(unsigned int thread, int redrawn)
{
    extern void wine_nx_vk_displace_screen(void) __attribute__((weak));
    int give, shown;

    pthread_mutex_lock( &wine_nx_fb_mutex );
    give = wine_nx_vk_surfaces && wine_nx_gl_window && !wine_nx_screen_reserved;
    pthread_mutex_unlock( &wine_nx_fb_mutex );
    if (give && wine_nx_vk_displace_screen) wine_nx_vk_displace_screen();

    pthread_mutex_lock( &wine_nx_fb_mutex );
    give = wine_nx_vk_surfaces && wine_nx_gl_window && !wine_nx_screen_reserved &&
           !__atomic_load_n( &wine_nx_vk_swapchains, __ATOMIC_ACQUIRE );
    if (give) wine_nx_screen_reserved = 1;
    shown = !wine_nx_gl_window || wine_nx_screen_reserved;
    pthread_mutex_unlock( &wine_nx_fb_mutex );
    if (give)
    {
        wine_nx_compositor_resume();
        log_line( "[NXVK] a window was drawn with GDI and no swapchain shows the screen; the compositor shows the "
                  "windows until the next swapchain" );
    }
    if (!shown) return;
    if (redrawn) __atomic_store_n( &wine_nx_window_picture_shown, 1, __ATOMIC_RELEASE );
    else __atomic_store_n( &wine_nx_picture_thread, thread, __ATOMIC_RELEASE );
}

/* The OpenGL surface is destroyed; the framebuffer or the compositor may take
 * the screen back. */
void wine_nx_gl_release_window(void)
{
    int compositor = wine_nx_compositor_running();
    int surfaces;

    pthread_mutex_lock( &wine_nx_fb_mutex );
    surfaces = wine_nx_vk_surfaces > 1 ? --wine_nx_vk_surfaces : 0;
    if (!surfaces)
    {
        wine_nx_vk_surfaces = 0;
        wine_nx_gl_window = 0;
        wine_nx_screen_reserved = 0;
    }
    pthread_mutex_unlock( &wine_nx_fb_mutex );
    if (surfaces)
    {
        log_line( "[NXVK] a Vulkan surface let go of the screen; %d still hold it", surfaces );
        return;
    }
    /* The surface may have had a program's display mode for its size
     * (winnx_opengl.c, nx_screen_fit); it is gone, and its buffers with it. */
    nwindowSetDimensions( nwindowGetDefault(), WINE_NX_FB_W, WINE_NX_FB_H );
    log_line( "[NXGL] screen returned to the %s", compositor ? "compositor" : "framebuffer" );
    if (compositor) wine_nx_compositor_resume();
}

/* Each present converts the whole screen, so frames that only move the
 * cursor are held to the display rate. */
#define WINE_NX_CURSOR_FRAME_NS 16666667ull

void wine_nx_fb_present(void)
{
    u64 now = armGetSystemTick();

    pthread_mutex_lock( &wine_nx_fb_mutex );
    if (wine_nx_fb_ready && !wine_nx_fb_lock_depth &&
        ((wine_nx_fb_pending_bits && wine_nx_fb_pending_dirty) ||
         (wine_nx_cursor_moved && armTicksToNs( now - wine_nx_fb_last_present ) >= WINE_NX_CURSOR_FRAME_NS)))
    {
        if (!wine_nx_fb_pending_bits)
        {
            u32 stride = 0;

            wine_nx_fb_pending_bits = framebufferBegin( &wine_nx_fb, &stride );
            wine_nx_fb_pending_stride = (int)(stride / 4);
        }
        if (wine_nx_fb_pending_bits)
        {
            if (wine_nx_cursor_visible)
                pointer_cursor_paint( &wine_nx_cursor, wine_nx_fb_pending_bits, wine_nx_fb_pending_stride, 1 );
            framebufferEnd( &wine_nx_fb );
            if (wine_nx_cursor_visible)
                pointer_cursor_paint( &wine_nx_cursor, wine_nx_fb_pending_bits, wine_nx_fb_pending_stride, 0 );
            wine_nx_fb_pending_bits = NULL;
            wine_nx_fb_pending_stride = 0;
            wine_nx_fb_pending_dirty = 0;
            wine_nx_cursor_moved = 0;
            wine_nx_fb_last_present = now;
            __atomic_add_fetch( &wine_nx_fb_frames, 1, __ATOMIC_RELAXED );
        }
    }
    pthread_mutex_unlock( &wine_nx_fb_mutex );
}

static void wine_nx_cursor_move( int x, int y )
{
    pthread_mutex_lock( &wine_nx_fb_mutex );
    if (x != (int)wine_nx_cursor.x || y != (int)wine_nx_cursor.y)
    {
        pointer_cursor_place( &wine_nx_cursor, x, y );
        if (wine_nx_cursor_visible) wine_nx_cursor_moved = 1;
    }
    x = (int)wine_nx_cursor.x;
    y = (int)wine_nx_cursor.y;
    int visible = wine_nx_cursor_visible;
    pthread_mutex_unlock( &wine_nx_fb_mutex );
    wine_nx_compositor_cursor( x, y, visible );
}

/* The program showed or hid the mouse cursor. Programs that draw their own,
 * like OpenTTD, hide it; the arrow must not be drawn over theirs. */
void wine_nx_cursor_show( int visible )
{
    pthread_mutex_lock( &wine_nx_fb_mutex );
    if (wine_nx_cursor_visible != !!visible)
    {
        wine_nx_cursor_visible = !!visible;
        wine_nx_cursor_moved = 1;  /* present the change */
    }
    int x = (int)wine_nx_cursor.x, y = (int)wine_nx_cursor.y;
    pthread_mutex_unlock( &wine_nx_fb_mutex );
    wine_nx_compositor_cursor( x, y, visible );
}

int wine_nx_cursor_state( int *x, int *y, int *visible )
{
    pthread_mutex_lock( &wine_nx_fb_mutex );
    if (x) *x = (int)wine_nx_cursor.x;
    if (y) *y = (int)wine_nx_cursor.y;
    if (visible) *visible = wine_nx_cursor_visible;
    pthread_mutex_unlock( &wine_nx_fb_mutex );
    return 1;
}

void wine_nx_cursor_bitmap( uint32_t *rgba )
{
    if (rgba) pointer_cursor_rgba( rgba );
}

/* The floating keyboard (osk.c) draws its labels with the console's own font,
 * which stays mapped for as long as the service is open; so do Carafe's
 * loading and error screens and its menu (carafe_draw.c, carafe_loading.c).
 *
 * It is closed when this program ends. The programs of a card run one after
 * another in the loader's one process (the launcher, a game on either
 * runtime, the error screen), and a service a program leaves open stays open
 * in it: every one that showed the loading screen left a pl:u session and the
 * 17 MB the fonts are mapped in behind. The service has few sessions to give,
 * overlays hold some, and once they ran out the next launcher stopped at
 * "bringing the screen up: the shared font" until Autorun was closed from
 * HOME -- after a game had failed on the nxvk runtime and the error screen
 * had been shown. */
static pthread_mutex_t osk_font_mutex = PTHREAD_MUTEX_INITIALIZER;
static int osk_font_service;

static void osk_font_release( void )
{
    if (pthread_mutex_trylock( &osk_font_mutex )) return;
    if (osk_font_service) plExit();
    osk_font_service = 0;
    pthread_mutex_unlock( &osk_font_mutex );
}

int wine_nx_osk_font( const void **data, size_t *size )
{
    PlFontData font;

    pthread_mutex_lock( &osk_font_mutex );
    if (!osk_font_service && R_SUCCEEDED( plInitialize( PlServiceType_User ) ))
    {
        static int registered;

        osk_font_service = 1;
        if (!registered++) atexit( osk_font_release );
    }
    pthread_mutex_unlock( &osk_font_mutex );
    if (!osk_font_service) return 0;
    if (R_FAILED( plGetSharedFontByType( &font, PlSharedFontType_Standard ) ) || !font.address) return 0;
    *data = font.address;
    *size = font.size;
    return 1;
}

/* The controller's buttons as the floating keyboard reads them. */
static unsigned int osk_buttons( u64 held )
{
    static const struct { u64 button; unsigned int osk; } map[] =
    {
        { HidNpadButton_Up, OSK_UP }, { HidNpadButton_Down, OSK_DOWN },
        { HidNpadButton_Left, OSK_LEFT }, { HidNpadButton_Right, OSK_RIGHT },
        { HidNpadButton_A, OSK_A }, { HidNpadButton_B, OSK_B }, { HidNpadButton_X, OSK_X },
        { HidNpadButton_Y, OSK_Y }, { HidNpadButton_L, OSK_L }, { HidNpadButton_R, OSK_R },
        { HidNpadButton_ZL, OSK_ZL }, { HidNpadButton_ZR, OSK_ZR }, { HidNpadButton_Plus, OSK_PLUS },
        { HidNpadButton_Minus, OSK_MINUS }, { HidNpadButton_StickL, OSK_STICKL },
        { HidNpadButton_StickR, OSK_STICKR },
    };
    unsigned int bits = 0, i;

    for (i = 0; i < sizeof(map) / sizeof(map[0]); i++)
        if (held & map[i].button) bits |= map[i].osk;
    return bits;
}

/* What the controller held at the last poll, so a keyboard opened by a
 * program (NtUserShowSoftwareKeyboard, or a text field taking focus) does not
 * take the A that clicked the field for a key. */
static unsigned int osk_last_held;

/* The controls panel (osk.c): what the controller sends, over the program,
 * which - and A together put up and take down. Its rows are what the profile
 * in effect says -- the program's controller in the controller mode, the keys
 * and mouse actions in the keyboard mode -- so a game whose mapping was
 * remapped says what it now sends. */
static int controls_open;
static u64 controls_before;

/* The tasks panel: what the program is running, over it. Another view of the
 * keyboard's surface, like the controls panel, and worked the same way -- the
 * program gets no controller while it is up. Its rows come from the same walk
 * of the thread registry as the [THREADS] line (thread_profile.c), with the
 * memory and the frames beside them, and they are built again every second it
 * is up: a task manager that showed what was there when it opened would be a
 * picture of the past. */
#define TASKS_ROWS 24

static int tasks_open;
static u64 tasks_built, tasks_before;
static char tasks_title[96];
static struct wine_nx_osk_map_row tasks_rows[TASKS_ROWS];
static char tasks_names[TASKS_ROWS][40], tasks_values[TASKS_ROWS][44];
static struct wine_nx_osk_map_row controls_rows[INPUT_SOURCE_COUNT];
static char controls_names[INPUT_SOURCE_COUNT][28], controls_values[INPUT_SOURCE_COUNT][48];

static void controls_panel_build( const char **title, int *count )
{
    struct input_profile profile;
    int controller, n = 0;
    unsigned int i;

    wine_nx_input_profile_get( &profile );
    controller = profile.mode == INPUT_CONTROLLER;
    for (i = 0; i < INPUT_SOURCE_COUNT && n < INPUT_SOURCE_COUNT; i++)
    {
        const struct input_binding *binding = controller ? &profile.pad[i] : &profile.keys[i];

        if (!binding->count) continue;   /* what the profile leaves alone sends nothing */
        snprintf( controls_names[n], sizeof(controls_names[0]), "%s", input_sources[i].label );
        input_binding_label( binding, controller, controls_values[n], sizeof(controls_values[0]) );
        controls_rows[n].name = controls_names[n];
        controls_rows[n].value = controls_values[n];
        n++;
    }
    *title = controller ? "Controls: the controller, as the program sees it"
                        : "Controls: the keyboard and mouse it gets";
    *count = n;
}

static void tasks_panel( int show );

static void controls_panel( int show )
{
    const char *title;
    int count = 0;

    if (show)
    {
        /* One panel at a time: they are two views of one surface. */
        if (tasks_open) tasks_panel( 0 );
        controls_panel_build( &title, &count );
    }
    wine_nx_osk_map_show( show, show ? title : NULL, controls_rows, count );
    controls_open = show;
    log_line( "[CONTROLS] panel %s, %d rows", show ? "shown" : "hidden", count );
}

/* Wine Mono, which a .NET program (a game's configurator, often) needs, where
 * mscoree looks for it: C:\windows\mono\mono-2.0, then the data directory's
 * mono/wine-mono-<version> (WINE_MONO_VERSION, dlls/mscoree/mscoree_private.h).
 * Only the 32-bit build is asked for: 32-bit programs are most of them. */
#define RUNTIME_WINE_MONO_VERSION "11.3.0"

static void log_wine_mono( void )
{
    static const char *const places[] =
    {
        RUNTIME_DIR "/drive_c/windows/mono/mono-2.0",
        RUNTIME_DIR "/share/wine/mono/wine-mono-" RUNTIME_WINE_MONO_VERSION,
    };
    char path[256];
    unsigned int i;

    for (i = 0; i < ARRAY_SIZE(places); i++)
    {
        snprintf( path, sizeof(path), "%s/bin/libmono-2.0-x86.dll", places[i] );
        if (access( path, F_OK )) continue;
        log_line( "[MONO] Wine Mono found at %s: .NET programs can start", places[i] );
        return;
    }
    log_line( "[MONO] no Wine Mono on the card (%s/bin or %s/bin): a .NET program will not start",
              places[1], places[0] );
}

/* Frames shown, however the program draws: the framebuffer's, OpenGL's swaps,
 * the compositor's and Vulkan's presents. The Tasks panel's rate, and the one
 * FPSLocker is given (saltynx.c). */
unsigned int wine_nx_frames_shown( void )
{
    extern unsigned int wine_nx_gl_swaps __attribute__((weak));
    extern unsigned int wine_nx_vk_presents __attribute__((weak));

    return __atomic_load_n( &wine_nx_fb_frames, __ATOMIC_RELAXED ) +
           (&wine_nx_gl_swaps ? __atomic_load_n( &wine_nx_gl_swaps, __ATOMIC_RELAXED ) : 0) +
           wine_nx_compositor_frames_fast() +
           (&wine_nx_vk_presents ? __atomic_load_n( &wine_nx_vk_presents, __ATOMIC_RELAXED ) : 0);
}

static void tasks_panel_build( const char **title, int *count )
{
    static struct wine_nx_task tasks[TASKS_ROWS];
    static u64 last_build;
    static unsigned int last_frames, last_mb;
    extern unsigned long long wine_nx_sd_bytes __attribute__((weak));
    extern unsigned int wine_nx_sd_cache_mb( void );
    extern char *fake_heap_start, *fake_heap_end;
    u64 now = armGetSystemTick();
    struct mallinfo heap = mallinfo();
    unsigned long long heap_size = (unsigned long long)(fake_heap_end - fake_heap_start);
    unsigned long long heap_free = heap.fordblks + (heap_size > heap.arena ? heap_size - heap.arena : 0);
    unsigned int frames = wine_nx_frames_shown();
    unsigned int card = &wine_nx_sd_bytes ? (unsigned int)( __atomic_load_n( &wine_nx_sd_bytes, __ATOMIC_RELAXED ) >> 20 ) : 0;
    unsigned int fps = 0, read = 0, total = 0, n, i;
    char shown[16] = "";

    if (last_build && now != last_build)
    {
        unsigned long long ns = armTicksToNs( now - last_build );

        fps = (unsigned int)((unsigned long long)(frames - last_frames) * 1000000000ull / ns);
        read = (unsigned int)((unsigned long long)(card - last_mb) * 1000000000ull / ns);
    }
    last_build = now;
    last_frames = frames;
    last_mb = card;

#ifdef WINE_NX_MESA_SWITCH
    /* With frame generation the screen's as well, "35/60 fps". */
    if (wine_nx_framegen_active()) snprintf( shown, sizeof(shown), "/%u", wine_nx_framegen_shown() );
#endif
    n = wine_nx_tasks_snapshot( tasks, TASKS_ROWS, &total );
    snprintf( tasks_title, sizeof(tasks_title), "Tasks: %u threads, %u.%u cores, %u%s fps",
              n, total / 1000, total % 1000 / 10, fps, shown );
    for (i = 0; i < n; i++)
    {
        snprintf( tasks_names[i], sizeof(tasks_names[0]), "%u %s", tasks[i].tid,
                  tasks[i].name[0] ? tasks[i].name : (tasks[i].kind == 's' ? "server" : "thread") );
        snprintf( tasks_values[i], sizeof(tasks_values[0]), "%u.%u%% on core %d",
                  tasks[i].permille / 10, tasks[i].permille % 10, tasks[i].core );
        tasks_rows[i].name = tasks_names[i];
        tasks_rows[i].value = tasks_values[i];
    }
    /* The three that are not threads, where they fit. */
    {
        static const char *const extra[] = { "Memory", "Card", "Heap" };
        char values[3][44];

        snprintf( values[0], sizeof(values[0]), "%llu MB used, %llu MB free",
                  (unsigned long long)heap.uordblks >> 20, heap_free >> 20 );
        snprintf( values[1], sizeof(values[1]), "%u MB/s, cache %u MB", read, wine_nx_sd_cache_mb() );
        snprintf( values[2], sizeof(values[2]), "%llu MB arena", (unsigned long long)heap.arena >> 20 );
        for (i = 0; i < 3 && n + i < TASKS_ROWS; i++)
        {
            snprintf( tasks_names[n + i], sizeof(tasks_names[0]), "%s", extra[i] );
            snprintf( tasks_values[n + i], sizeof(tasks_values[0]), "%s", values[i] );
            tasks_rows[n + i].name = tasks_names[n + i];
            tasks_rows[n + i].value = tasks_values[n + i];
        }
        n += i;
    }
    *title = tasks_title;
    *count = n;
}

static void tasks_panel( int show )
{
    const char *title = NULL;
    int count = 0;

    if (show)
    {
        if (controls_open) controls_panel( 0 );
        tasks_panel_build( &title, &count );
        tasks_built = armGetSystemTick();
    }
    wine_nx_osk_tasks_show( show, title, tasks_rows, count );
    tasks_open = show;
    if (show) log_line( "[TASKS] panel shown, %d rows", count );
    else log_line( "[TASKS] panel hidden" );
}

uint64_t wine_nx_osk_clock( void )
{
    return armTicksToNs( armGetSystemTick() );
}

void wine_nx_keyboard_open( void )
{
    if (!wine_nx_osk_visible()) log_line( "[OSK] opened by the program" );
    if (controls_open) controls_panel( 0 );
    if (tasks_open) tasks_panel( 0 );
    wine_nx_osk_show( 1, __atomic_load_n( &osk_last_held, __ATOMIC_RELAXED ) );
}

/* The buttons the display driver reads from the pointer: 0x1 left, 0x2 right,
 * 0x4 middle, as dlls/win32u/winnx_drv.c has them. */
#define WINE_NX_POINTER_LEFT   0x1
#define WINE_NX_POINTER_RIGHT  0x2
#define WINE_NX_POINTER_MIDDLE 0x4

static struct input_key_edges runtime_key_edges;
static uint64_t runtime_keys_delivered[INPUT_KEY_WORDS];
static uint64_t runtime_key_repeat[INPUT_KEY_WORDS], runtime_key_repeat_due[INPUT_KEY_WORDS * 64];
static int runtime_wheel[2];

void wine_nx_leave_process( const char *why );
void wine_nx_request_quit( const char *why );
extern int wine_nx_watch_window_pictures( void ) __attribute__((weak));
extern void carafeHidPoll( void ) __attribute__((weak));
extern void wine_nx_menu_poll( u64 held ) __attribute__((weak));
extern void carafeSettingsTick( void ) __attribute__((weak));
extern void carafeSettingsEnd( void ) __attribute__((weak));
extern void wine_nx_xinput_vibration_step( u64 held, int active, HidNpadIdType id ) __attribute__((weak));


/* A swapchain that the magnifier can be drawn on exists (+1) or is gone (-1),
 * told by dlls/win32u/vulkan.c. Without one the touch stays as it was: a
 * magnifier that cannot be seen would only take the press away. */
void wine_nx_loupe_drawable_add( int delta )
{
    __atomic_add_fetch( &wine_nx_loupe_drawable_count, delta, __ATOMIC_RELAXED );
}

/* Whether the magnifier is up, and the finger's place on the screen, for
 * dlls/win32u/vulkan.c to draw it. */
int wine_nx_loupe_state( int *x, int *y, int *width, int *height, int *zoom )
{
    int shown;

    pthread_mutex_lock( &wine_nx_pointer_mutex );
    shown = wine_nx_loupe_shown;
    *x = wine_nx_loupe_x;
    *y = wine_nx_loupe_y;
    pthread_mutex_unlock( &wine_nx_pointer_mutex );
    *width = WINE_NX_FB_W;
    *height = WINE_NX_FB_H;
    *zoom = wine_nx_loupe_zoom;
    return shown;
}

int wine_nx_pointer_poll( int *x, int *y, unsigned int *buttons )
{
    HidTouchScreenState touch = {0};
    struct input_pad raw = {0};
    struct input_output output = {0};
    struct input_profile profile;
    uint64_t shortcut_keys[INPUT_KEY_WORDS] = {0};
    unsigned int shortcut_mouse = 0, hotbar_wheels = 0;
    u64 now, held, all_held, elapsed;
    int moved = 0, keyboard = 0, on_keyboard = 0, leave = 0, emulate;
    int controls_were_open = 0, tasks_were_open = 0, finger_down = 0;
    static int osk_combo;
    static int touch_press;          /* a finger is pressing, across frames */
    int touching = 0, touch_left = 1, touch_x = 0, touch_y = 0;
    static struct touch_loupe loupe_touch;
    static int loupe_ignore;
    static u64 swallowed, quit_since, wheel_next;
    static unsigned int last_wheels;

    pthread_mutex_lock( &wine_nx_pointer_mutex );
    if (!wine_nx_pointer_ready)
    {
        hidInitializeTouchScreen();
        /* A mouse in the dock points too; it says so when it is plugged in. */
        hidInitializeMouse();
        padConfigureInput( 1, HidNpadStyleSet_NpadStandard );
        padInitializeDefault( &wine_nx_pad );
        __atomic_store_n( &wine_nx_pointer_tick, armGetSystemTick(), __ATOMIC_RELAXED );
        __atomic_store_n( &wine_nx_pointer_ready, 1, __ATOMIC_RELEASE );
    }
    padUpdate( &wine_nx_pad );
    now = armGetSystemTick();
    elapsed = armTicksToNs( now - wine_nx_pointer_tick );
    __atomic_store_n( &wine_nx_pointer_tick, now, __ATOMIC_RELAXED );
    all_held = padIsConnected( &wine_nx_pad ) ? padGetButtons( &wine_nx_pad ) : 0;
    held = all_held;
    if (padIsConnected( &wine_nx_pad ))
    {
        HidAnalogStickState left = padGetStickPos( &wine_nx_pad, 0 ), right = padGetStickPos( &wine_nx_pad, 1 );
        raw = (struct input_pad){ held, { left.x, left.y, right.x, right.y } };
    }
    if (wine_nx_menu_poll) wine_nx_menu_poll( all_held );
    {
        /* - and A together: the controls panel up, and the same again down. */
        const u64 with_a = HidNpadButton_Minus | HidNpadButton_A;
        u64 controls = (held & with_a) == with_a ? with_a : 0;
        static u64 controls_since;
        static int controls_fired;

        controls_were_open = controls_open;
        if (!controls)
        {
            controls_since = 0;
            controls_fired = 0;
        }
        else
        {
            if (!controls_since)
            {
                controls_since = now;
                log_line( "[CONTROLS] - and A down, pad %llx", (unsigned long long)held );
            }
            if (!controls_fired && !wine_nx_osk_visible() &&
                ((controls_before & controls) != controls ||
                 armTicksToNs( now - controls_since ) >= 200000000ull))
            {
                controls_fired = 1;
                controls_panel( !controls_open );
            }
        }
        if (controls_open && wine_nx_osk_visible()) controls_panel( 0 );
        controls_were_open |= controls_open;
        controls_before = held;
    }
    {
        /* - and Y together: the tasks panel up, and the same again down, on
         * the same terms as the controls panel. While it is up its rows are
         * built again every second, so it shows the program as it is. */
        const u64 with_y = HidNpadButton_Minus | HidNpadButton_Y;
        u64 tasks = (held & with_y) == with_y ? with_y : 0;
        static u64 tasks_since;
        static int tasks_fired;

        tasks_were_open = tasks_open;
        if (!tasks)
        {
            tasks_since = 0;
            tasks_fired = 0;
        }
        else
        {
            if (!tasks_since)
            {
                tasks_since = now;
                log_line( "[TASKS] - and Y down" );
            }
            if (!tasks_fired && !wine_nx_osk_visible() &&
                ((tasks_before & tasks) != tasks ||
                 armTicksToNs( now - tasks_since ) >= 200000000ull))
            {
                tasks_fired = 1;
                tasks_panel( !tasks_open );
            }
        }
        if (tasks_open && wine_nx_osk_visible()) tasks_panel( 0 );
        tasks_were_open |= tasks_open;
        tasks_before = held;
        if (tasks_open && armTicksToNs( now - tasks_built ) >= 1000000000ull)
        {
            const char *title;
            int count;

            tasks_panel_build( &title, &count );
            wine_nx_osk_tasks_show( 1, title, tasks_rows, count );
            tasks_built = now;
        }
    }
    {
        /* The keyboard opens and closes from a combination, from the program,
         * and from its own Close key: the log says which happened, and when. */
        static int osk_was_visible;
        int up = wine_nx_osk_visible();

        if (up != osk_was_visible)
        {
            osk_was_visible = up;
            log_line( "[OSK] %s", up ? "up" : "down" );
        }
    }
    /* One look at the screen for the whole poll: the keyboard, the fingers that
     * scroll and the finger that presses all read the same sample, and the mouse
     * in the dock can see whether a finger is on the glass. */
    finger_down = hidGetTouchScreenStates( &touch, 1 ) && touch.count > 0;
    {
        const u64 osk = HidNpadButton_Minus | HidNpadButton_B;
        unsigned int bits = osk_buttons( held );
        if ((held & osk) == osk && !osk_combo && !wine_nx_osk_visible())
        {
            if (controls_open) controls_panel( 0 );
            if (tasks_open) tasks_panel( 0 );
            wine_nx_osk_show( 1, bits );
        }
        osk_combo = (held & osk) == osk;
        __atomic_store_n( &osk_last_held, bits, __ATOMIC_RELAXED );
        if (wine_nx_osk_visible())
        {
            /* Every finger, not only the first: the keyboard holds a key per
             * finger, so Shift can be held while another types. */
            struct wine_nx_osk_point fingers[WINE_NX_OSK_FINGERS];
            int count = 0, i, touching = finger_down;

            for (i = 0; touching && i < (int)touch.count && count < WINE_NX_OSK_FINGERS; i++)
            {
                fingers[count].x = (int)touch.touches[i].x;
                fingers[count].y = (int)touch.touches[i].y;
                count++;
            }
            on_keyboard = wine_nx_osk_input( bits, raw.axis[0], raw.axis[1], fingers, count, armTicksToNs( now ) );
            keyboard = 1;
            swallowed = held;
        }
        else swallowed &= held;
        /* And the panel has the controller while it is up, so reading it does
         * not click or type under it -- nor does taking it down. */
        if ((controls_were_open || tasks_were_open) && !wine_nx_osk_visible()) swallowed = held;
        __atomic_store_n( &wine_nx_input_swallowed, swallowed, __ATOMIC_RELAXED );
        raw.buttons = held & ~swallowed;
        static unsigned int drawn_generation;
        unsigned int generation = wine_nx_osk_generation();
        if (generation != drawn_generation)
        {
            drawn_generation = generation;
            wine_nx_compositor_redraw();
        }
    }
    /* The profile in force decides whether the stick may move the cursor at
     * all, and a finger is the one pointer that should always work. Its
     * [POINTER] line is said where it is set (wine_nx_input_profile_set). */
    wine_nx_input_profile_get( &profile );
    emulate = !keyboard && !controls_open && !tasks_open && profile.mode == INPUT_KEYBOARD_MOUSE;
    if (wine_nx_xinput_vibration_step)
    {
        const u64 menu = HidNpadButton_StickL | HidNpadButton_StickR;
        int vibration_active = padIsConnected( &wine_nx_pad ) && !keyboard && !controls_open && !tasks_open &&
                               !wine_nx_osk_visible() && (all_held & menu) != menu;
        HidNpadIdType id = padIsHandheld( &wine_nx_pad ) ? HidNpadIdType_Handheld : HidNpadIdType_No1;
        wine_nx_xinput_vibration_step( all_held, vibration_active, id );
    }
    /* The game's hotbar and its shortcuts, in either mode: the keys they
     * type, and their buttons kept from its pad and its other keys. Not while
     * the keyboard or a panel has the controller. The hotbar comes first: the
     * buttons it takes are no shortcut's. */
    {
        static struct input_shortcut_state shortcut_state;
        static struct input_hotbar_state hotbar_state;
        static unsigned int drawn_bar;
        struct input_hotbar_view view = { .set = -1 };
        uint64_t hidden = 0, extra = 0, taken = 0, bar_hidden = 0, bar_extra = 0;
        unsigned int generation;

        if (!keyboard && !controls_open && !tasks_open && !wine_nx_osk_visible())
        {
            input_hotbar_step( &profile, &hotbar_state, held, armTicksToNs( now ), shortcut_keys, &shortcut_mouse,
                               &hotbar_wheels, &bar_hidden, &taken, &bar_extra, &view );
            input_shortcuts_step( &profile, &shortcut_state, held & ~taken, armTicksToNs( now ), shortcut_keys,
                                  &shortcut_mouse, &hidden, &extra );
            hidden |= bar_hidden;
            extra |= bar_extra;
        }
        else
        {
            memset( &shortcut_state, 0, sizeof(shortcut_state) );
            memset( &hotbar_state, 0, sizeof(hotbar_state) );
        }
        __atomic_store_n( &wine_nx_input_shortcut_hidden, hidden, __ATOMIC_RELAXED );
        __atomic_store_n( &wine_nx_input_shortcut_extra, extra, __ATOMIC_RELAXED );
        raw.buttons = (raw.buttons & ~hidden) | (extra & ~swallowed);
        wine_nx_hotbar_show( view.sides && (profile.hotbar_show == INPUT_HOTBAR_SHOW_ALWAYS ||
                             (profile.hotbar_show == INPUT_HOTBAR_SHOW_HELD && (view.set >= 0 || view.pressed))),
                             view.sides, view.set, view.pressed );
        if ((generation = wine_nx_hotbar_generation()) != drawn_bar)
        {
            drawn_bar = generation;
            wine_nx_compositor_redraw();
        }
    }

    /* A mouse plugged into the dock reports relative deltas and wheel turns so
     * mouse-look games (SetCursorPos / ClipCursor) keep turning freely; a
     * finger on the glass wins over it. */
    {
        static int mouse_was_connected;
        static u64 last_mouse_sample;
        HidMouseState states[17];
        size_t count = hidGetMouseStates( states, ARRAY_SIZE(states) );

        if (count && (states[0].attributes & HidMouseAttribute_IsConnected))
        {
            if (!mouse_was_connected)
            {
                log_line( "[NXINPUT] physical mouse connected" );
                last_mouse_sample = states[0].sampling_number;
                if (!on_keyboard && !controls_open && !tasks_open && !finger_down)
                {
                    int old_x = wine_nx_pointer.x, old_y = wine_nx_pointer.y;
                    int placed_now;

                    pointer_cursor_place( &wine_nx_pointer, states[0].x, states[0].y );
                    placed_now = (int)wine_nx_pointer.x != old_x || (int)wine_nx_pointer.y != old_y;
                    moved |= placed_now;
                    wine_nx_pointer_placed |= placed_now;
                }
            }
            else
            {
                int dx = 0, dy = 0, wheel_x = 0, wheel_y = 0;

                for (size_t i = count; i > 0; i--)
                {
                    const HidMouseState *s = &states[i - 1];
                    if (!(s->attributes & HidMouseAttribute_IsConnected) ||
                        s->sampling_number <= last_mouse_sample)
                        continue;
                    dx += (int)s->delta_x;
                    dy += (int)s->delta_y;
                    wheel_y += (int)s->wheel_delta_y;
                    wheel_x += (int)s->wheel_delta_x;
                }
                last_mouse_sample = states[0].sampling_number;
                if (!on_keyboard && !controls_open && !tasks_open)
                {
                    if (!finger_down && (dx || dy))
                        moved |= pointer_cursor_move_delta( &wine_nx_pointer, dx, dy ) || dx || dy;
                    if (wheel_y)
                        runtime_wheel[0] = max( -7680, min( 7680, runtime_wheel[0] + wheel_y * 120 ) );
                    if (wheel_x)
                        runtime_wheel[1] = max( -7680, min( 7680, runtime_wheel[1] + wheel_x * 120 ) );
                }
            }
            mouse_was_connected = 1;
            if (!on_keyboard && !controls_open && !tasks_open && !finger_down)
            {
                if (states[0].buttons & HidMouseButton_Left) output.buttons |= WINE_NX_POINTER_LEFT;
                if (states[0].buttons & HidMouseButton_Right) output.buttons |= WINE_NX_POINTER_RIGHT;
                if (states[0].buttons & HidMouseButton_Middle) output.buttons |= WINE_NX_POINTER_MIDDLE;
            }
        }
        else mouse_was_connected = 0;
    }

    /* Two fingers scroll the picture under them instead of pressing: a notch of
     * the wheel every 40 pixels they travel. */
    {
        static int scrolling, scroll_y, scroll_left;
        int two = 0, y = 0;

        if (!on_keyboard && !controls_open && !tasks_open && touch.count >= 2)
        {
            two = 1;
            y = ((int)touch.touches[0].y + (int)touch.touches[1].y) / 2;
        }
        if (two && !touch_press)
        {
            if (!scrolling)
            {
                log_line( "[TOUCH] two fingers scroll" );
                scrolling = 1;
                scroll_left = 0;
            }
            else scroll_left += y - scroll_y;
            scroll_y = y;
            while (scroll_left >= 40)
            {
                runtime_wheel[0] = max( -7680, min( 7680, runtime_wheel[0] + 120 ) );
                scroll_left -= 40;
            }
            while (scroll_left <= -40)
            {
                runtime_wheel[0] = max( -7680, min( 7680, runtime_wheel[0] - 120 ) );
                scroll_left += 40;
            }
        }
        else scrolling = 0;
    }

    /* One finger points, with the left button down unless the magnifier is
     * still waiting for a decision (touch_loupe.h, upstream 3917368): a
     * program whose settings turn it on, and only while a swapchain it can
     * be drawn on exists. It follows one finger; two fingers that land
     * together still scroll. */
    if (!on_keyboard && !controls_open && !tasks_open && wine_nx_loupe_allowed_state &&
        __atomic_load_n( &wine_nx_loupe_drawable_count, __ATOMIC_RELAXED ) > 0 &&
        (loupe_touch.phase != TOUCH_LOUPE_IDLE || touch.count <= 1))
    {
        struct touch_loupe_output pressed = {0};
        unsigned int ids[16];
        int xs[16], ys[16], i, finger_x = 0, finger_y = 0, down;
        int count = touch.count > 16 ? 16 : (int)touch.count;

        for (i = 0; i < count; i++)
        {
            ids[i] = touch.touches[i].finger_id;
            xs[i] = touch.touches[i].x;
            ys[i] = touch.touches[i].y;
        }
        down = touch_loupe_track( &loupe_touch, ids, xs, ys, count, &finger_x, &finger_y );
        touching = touch_loupe_step( &loupe_touch, down, finger_x, finger_y, armTicksToNs( now ),
                                     (uint64_t)wine_nx_loupe_delay_ms * 1000000ull, &pressed );
        touch_x = pressed.x;
        touch_y = pressed.y;
        touch_left = pressed.left;
        wine_nx_loupe_shown = touching && pressed.loupe;
        wine_nx_loupe_x = pressed.x;
        wine_nx_loupe_y = pressed.y;
    }
    else
    {
        int down = !on_keyboard && !controls_open && !tasks_open &&
                   touch.count > 0 && (touch.count == 1 || touch_press);

        touching = touch_loupe_plain( &loupe_ignore, loupe_touch.phase != TOUCH_LOUPE_IDLE, down );
        loupe_touch.phase = TOUCH_LOUPE_IDLE;
        wine_nx_loupe_shown = 0;
        if (touching)
        {
            touch_x = touch.touches[0].x;
            touch_y = touch.touches[0].y;
        }
    }
    if (touching)
    {
        int old_x = wine_nx_pointer.x, old_y = wine_nx_pointer.y;

        finger_down = 1;
        pointer_cursor_place( &wine_nx_pointer, touch_x, touch_y );
        moved = (int)wine_nx_pointer.x != old_x || (int)wine_nx_pointer.y != old_y;
        wine_nx_pointer_placed |= moved || !touch_press;
        if (touch_left) output.buttons |= WINE_NX_POINTER_LEFT;
        {
            static u64 finger_told;

            if (!finger_told || armTicksToNs( now - finger_told ) >= 1000000000ull)
            {
                finger_told = now;
                log_line( "[TOUCH] finger %d,%d, pointer %d,%d", (int)touch.touches[0].x,
                          (int)touch.touches[0].y, (int)wine_nx_pointer.x, (int)wine_nx_pointer.y );
            }
        }
    }
    else if (finger_down && (on_keyboard || controls_open || tasks_open))
    {
        static u64 gated_told;

        if (!gated_told || armTicksToNs( now - gated_told ) >= 1000000000ull)
        {
            gated_told = now;
            log_line( "[TOUCH] finger %d,%d taken by the %s", (int)touch.touches[0].x, (int)touch.touches[0].y,
                      on_keyboard ? "keyboard" : controls_open ? "controls panel" : "task list" );
        }
    }
    touch_press = touching;
    if (emulate)
    {
        struct input_output mapped;
        input_map_keys( &profile, &raw, &mapped );
        memcpy( output.keys, mapped.keys, sizeof(output.keys) );
        memcpy( output.repeat, mapped.repeat, sizeof(output.repeat) );
        output.buttons |= mapped.buttons;
        output.wheels = mapped.wheels;
        output.mouse_x = mapped.mouse_x;
        output.mouse_y = mapped.mouse_y;
        /* The profile's mouse-speed scales the built-in cursor speed, and its
         * stick-smooth, else its mouse-acceleration, chooses the curve. */
        wine_nx_pointer.speed = POINTER_CURSOR_SPEED * profile.mouse_speed / 100.0;
        wine_nx_pointer.smooth = profile.stick_smooth;
        wine_nx_pointer.linear = !profile.mouse_acceleration;
        moved |= pointer_cursor_step( &wine_nx_pointer, output.mouse_x, output.mouse_y, elapsed );
    }
    for (unsigned int i = 0; i < INPUT_KEY_WORDS; i++) output.keys[i] |= shortcut_keys[i];
    output.buttons |= shortcut_mouse;
    output.wheels |= hotbar_wheels;
    input_key_edges_update( &runtime_key_edges, output.keys );
    memcpy( runtime_key_repeat, output.repeat, sizeof(runtime_key_repeat) );
    if (output.wheels && (output.wheels != last_wheels || now >= wheel_next))
    {
        int vertical = ((output.wheels & 1) != 0) - ((output.wheels & 2) != 0);
        int horizontal = ((output.wheels & 8) != 0) - ((output.wheels & 4) != 0);
        runtime_wheel[0] = max( -7680, min( 7680, runtime_wheel[0] + vertical * 120 ) );
        runtime_wheel[1] = max( -7680, min( 7680, runtime_wheel[1] + horizontal * 120 ) );
        wheel_next = now + armNsToTicks( 100000000 );
    }
    last_wheels = output.wheels;
    *x = wine_nx_pointer.x;
    *y = wine_nx_pointer.y;
    *buttons = output.buttons;
    pointer_buttons_update( &wine_nx_pointer_buttons, output.buttons );
    wine_nx_pointer_moved |= moved;
    {
        const u64 chord = HidNpadButton_Plus | HidNpadButton_Minus;
        static int quit_blocked;

        /* L or R held latches the quit off until + and - are both released
         * (Carafe's 0198): the four together were the settings menu, both
         * sticks now, and an old habit must not end the game. */
        if (all_held & (HidNpadButton_L | HidNpadButton_R)) quit_blocked = 1;
        else if (!(all_held & chord)) quit_blocked = 0;
        if (quit_blocked || (all_held & chord) != chord) quit_since = 0;
        else if (!quit_since) quit_since = now;
        else if (armTicksToNs( now - quit_since ) >= 1000000000ull) leave = 1;
    }
    pthread_mutex_unlock( &wine_nx_pointer_mutex );
    if (carafeSettingsTick) carafeSettingsTick();
    if (carafeHidPoll) carafeHidPoll();
    if (leave) wine_nx_request_quit( "+ and - held" );
    wine_nx_cursor_move( *x, *y );
    return moved;
}

static void wine_nx_runtime_overlay_poll( void )
{
    int x, y;
    unsigned int buttons;
    u64 min_age_ns;

    if (!__atomic_load_n( &wine_nx_overlay_poll_armed, __ATOMIC_ACQUIRE )) return;
    min_age_ns = wine_nx_osk_visible() ? 33000000ULL : 150000000ULL;
    if (__atomic_load_n( &wine_nx_pointer_ready, __ATOMIC_ACQUIRE ))
    {
        u64 last_tick = __atomic_load_n( &wine_nx_pointer_tick, __ATOMIC_RELAXED );
        if (armTicksToNs( armGetSystemTick() - last_tick ) < min_age_ns) return;
    }
    wine_nx_pointer_poll( &x, &y, &buttons );
}

void wine_nx_input_take( struct input_snapshot *out )
{
    struct input_key_edges edges;
    struct pointer_buttons buttons;

    pthread_mutex_lock( &wine_nx_pointer_mutex );
    out->x = wine_nx_pointer_sent_x = (int)wine_nx_pointer.x;
    out->y = wine_nx_pointer_sent_y = (int)wine_nx_pointer.y;
    buttons = pointer_buttons_take( &wine_nx_pointer_buttons );
    out->buttons = buttons.held;
    out->pressed = buttons.pressed;
    out->released = buttons.released;
    out->moved = wine_nx_pointer_moved;
    out->placed = wine_nx_pointer_placed;
    wine_nx_pointer_moved = wine_nx_pointer_placed = 0;
    pointer_cursor_take_motion( &wine_nx_pointer, &out->dx, &out->dy );
    input_key_edges_take( &runtime_key_edges, &edges );
    out->key_count = input_key_events( &edges, runtime_keys_delivered, out->keys );
    out->key_count = input_key_repeats( edges.held, runtime_key_repeat, armTicksToNs( armGetSystemTick() ),
                                        runtime_key_repeat_due, out->keys, out->key_count );
    out->wheel = runtime_wheel[0];
    out->hwheel = runtime_wheel[1];
    runtime_wheel[0] = runtime_wheel[1] = 0;
    pthread_mutex_unlock( &wine_nx_pointer_mutex );
}

/* Follow a position set by the application (SetCursorPos), keeping the stick
 * motion Wine has not been handed yet (pointer_cursor_warp). */
void wine_nx_pointer_set_pos( int x, int y )
{
    pthread_mutex_lock( &wine_nx_pointer_mutex );
    wine_nx_pointer_moved = pointer_cursor_warp( &wine_nx_pointer, wine_nx_pointer_sent_x,
                                                 wine_nx_pointer_sent_y, x, y );
    wine_nx_pointer_sent_x = x;
    wine_nx_pointer_sent_y = y;
    x = (int)wine_nx_pointer.x;
    y = (int)wine_nx_pointer.y;
    pthread_mutex_unlock( &wine_nx_pointer_mutex );
    wine_nx_cursor_move( x, y );
}

/* The cursor is where the server put it rather than where the stick pushed:
 * clipped to the screen, or held still for a program that took the mouse for
 * itself. The arrow goes there, and nothing is lost by it -- the movement has
 * been sent already, and what is left of it waits in the pointer's own count,
 * not in where the arrow happens to be. */
void wine_nx_pointer_follow( int x, int y )
{
    pthread_mutex_lock( &wine_nx_pointer_mutex );
    pointer_cursor_place( &wine_nx_pointer, x, y );
    wine_nx_pointer_sent_x = x;
    wine_nx_pointer_sent_y = y;
    x = (int)wine_nx_pointer.x;
    y = (int)wine_nx_pointer.y;
    pthread_mutex_unlock( &wine_nx_pointer_mutex );
    wine_nx_cursor_move( x, y );
}

static int call_pe_entry_point( void *entry )
{
    extern void wine_nx_set_active_pe_teb( TEB *teb );
    uintptr_t ret;
    uintptr_t teb = (uintptr_t)NtCurrentTeb();

    wine_nx_set_active_pe_teb( (TEB *)teb );
    __asm__ volatile(
        "mov x16, %[entry]\n\t"
        "mov x17, %[teb]\n\t"
        "mov x20, x18\n\t"
        "mov x18, x17\n\t"
        "blr x16\n\t"
        "mov x18, x20\n\t"
        "mov %[ret], x0\n\t"
        : [ret] "=r"(ret)
        : [entry] "r"(entry), [teb] "r"(teb)
        : "x0", "x1", "x2", "x3", "x4", "x5", "x6", "x7", "x8", "x9",
          "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "x20",
          "x30", "memory", "cc" );

    return (int)ret;
}

static void park_forever(void)
{
    extern volatile int wine_nx_quit_requested;
    void wine_nx_quit_point( void );

    log_line( "[EXIT] parked after runtime handoff; close from HOME" );
    appletNotifyRunning( NULL );
    for (;;)
    {
        if (wine_nx_quit_requested) wine_nx_quit_point();
        svcSleepThread( 50000000LL );
    }
}

static void trim_line( char *line )
{
    size_t len = strlen( line );

    while (len && (line[len - 1] == '\n' || line[len - 1] == '\r' ||
                   line[len - 1] == ' ' || line[len - 1] == '\t'))
        line[--len] = 0;
}

/* The program's standard output and error are files (see
 * runtime_open_std_file). NtWriteFile hands every write to them to
 * wine_nx_runtime_std_write, which copies it into this log line by line. */
struct std_stream
{
    const char *path;
    const char *tag;
    struct std_stream_lines lines;
};

static struct std_stream std_streams[] =
{
    { .path = RUNTIME_LOGS "/stdout.txt", .tag = "STDOUT" },
    { .path = RUNTIME_LOGS "/stderr.txt", .tag = "STDERR" },
};
static pthread_mutex_t std_stream_mutex = PTHREAD_MUTEX_INITIALIZER;

#define STD_STREAM_LOG_LINES 2000
#define STD_STREAM_IDLE_TICKS 5  /* flusher ticks (1 s) before a partial line is shown */

static void std_stream_log( void *ctx, const char *line )
{
    struct std_stream *stream = ctx;

    if (stream->lines.lines < STD_STREAM_LOG_LINES) log_line( "[%s] %s", stream->tag, line );
    else if (stream->lines.lines == STD_STREAM_LOG_LINES)
        log_line( "[%s] (further output only in %s)", stream->tag, stream->path );
}

/* stream: 1 standard output, 2 standard error (horizon_mark_std_stream). */
void wine_nx_runtime_std_write( int stream, const char *data, size_t size )
{
    struct std_stream *target;

    if (stream < 1 || stream > 2) return;
    target = &std_streams[stream - 1];
    pthread_mutex_lock( &std_stream_mutex );
    std_stream_lines_feed( &target->lines, data, size, std_stream_log, target );
    pthread_mutex_unlock( &std_stream_mutex );
}

static void runtime_tick_std_streams(void)
{
    unsigned int i;

    pthread_mutex_lock( &std_stream_mutex );
    for (i = 0; i < sizeof(std_streams) / sizeof(std_streams[0]); i++)
        std_stream_lines_tick( &std_streams[i].lines, STD_STREAM_IDLE_TICKS, std_stream_log, &std_streams[i] );
    pthread_mutex_unlock( &std_stream_mutex );
}

/* Called from NtTerminateProcess before the final lifecycle report. */
void wine_nx_runtime_dump_std_streams(void)
{
    unsigned int i;

    pthread_mutex_lock( &std_stream_mutex );
    for (i = 0; i < sizeof(std_streams) / sizeof(std_streams[0]); i++)
    {
        struct std_stream *stream = &std_streams[i];
        struct stat st;
        int rc;

        std_stream_lines_emit( &stream->lines, std_stream_log, stream );
        /* Plain stat() of a file still open for writing fails (EIO in console-3);
         * record the file system's result code and the fallback Wine now uses. */
        errno = 0;
        rc = stat( stream->path, &st );
        log_line( "[STDIO] %s bytes=%llu lines=%u; stat while open: rc=%d errno=%d fs=0x%x; open-file stat=%d",
                  stream->tag, stream->lines.bytes, stream->lines.lines, rc, errno,
                  rc ? (unsigned int)fsdevGetLastResult() : 0, horizon_stat_file( stream->path, &st ) );
    }
    pthread_mutex_unlock( &std_stream_mutex );
}

/* Present only in runtimes linked with the Box64 interpreter. */
extern ULONGLONG wine_nx_box64_executed_total __attribute__((weak));
extern ULONGLONG wine_nx_box64_runs_total __attribute__((weak));

/* Guest instruction throughput since the previous report. */
static void runtime_report_interpreter(void)
{
    static ULONGLONG last_executed, last_runs;
    static u64 last_tick;
    ULONGLONG executed, runs;
    u64 now = armGetSystemTick();
    double seconds;

    /* Report progress every 10 seconds, or a heartbeat every 30 when idle; a
     * verbose run too, which used to say nothing of it. */
    {
        extern unsigned int wine_nx_file_reads __attribute__((weak));
        extern unsigned long long wine_nx_file_read_100ns __attribute__((weak));
        extern unsigned int wine_nx_syscalls __attribute__((weak));
        extern unsigned int wine_nx_audio_underruns __attribute__((weak));
        extern void wine_nx_audio_describe( char *buffer, size_t size ) __attribute__((weak));
        extern unsigned int wine_nx_sd_reads, wine_nx_sd_hits;
        extern unsigned long long wine_nx_sd_read_ns, wine_nx_sd_bytes;
        extern unsigned int wine_nx_sd_writes, wine_nx_sd_writes_held, wine_nx_sd_writes_behind;
        extern unsigned long long wine_nx_sd_write_ns;
        extern unsigned int wine_nx_sd_stats, wine_nx_sd_stat_hits, wine_nx_sd_flush_jump, wine_nx_sd_flush_path,
                            wine_nx_sd_flush_end, wine_nx_sd_flush_close, wine_nx_sd_flush_timer;
        extern unsigned int wine_nx_sd_kept_opens, wine_nx_sd_fstat_hits;
        extern unsigned int wine_nx_sd_closes_parked, wine_nx_sd_parked_taken, wine_nx_sd_stat_refills;
        extern unsigned int wine_nx_sd_truncs_later, wine_nx_sd_lengths_later;
        extern unsigned long long wine_nx_file_read_bytes __attribute__((weak));
        extern unsigned int wine_nx_sd_cache_mb( void );
        extern unsigned int wine_nx_usb_reads __attribute__((weak));
        extern unsigned int wine_nx_usb_sectors __attribute__((weak));
        extern unsigned int wine_nx_usb_cache_hits __attribute__((weak));
        extern unsigned int wine_nx_usb_failures __attribute__((weak));
        extern unsigned long long wine_nx_usb_read_ns __attribute__((weak));
        extern unsigned int wine_nx_gl_swaps __attribute__((weak)), wine_nx_gl_calls __attribute__((weak));
        extern unsigned int wine_nx_vk_presents __attribute__((weak));
        extern unsigned int wine_nx_gl_persistent_failures __attribute__((weak));
        extern unsigned long long wine_nx_gl_swap_time __attribute__((weak)), wine_nx_gl_call_time __attribute__((weak));
        extern unsigned long long wine_nx_gl_copy_bytes __attribute__((weak));
        extern void wine_nx_gl_profile( char *buffer, size_t size ) __attribute__((weak));
        extern unsigned long long wine_nx_nouveau_fence_wait_ns __attribute__((weak));
        extern unsigned int wine_nx_nouveau_tex_direct __attribute__((weak)), wine_nx_nouveau_tex_staging __attribute__((weak));
        extern unsigned int wine_nx_nouveau_buf_readback __attribute__((weak)), wine_nx_nouveau_fence_waits __attribute__((weak));
        extern unsigned int wine_nx_nouveau_pinned_buffers __attribute__((weak));
        extern unsigned int wine_nx_nouveau_wrap_result __attribute__((weak));
        extern unsigned int wine_nx_nouveau_bo_new __attribute__((weak)), wine_nx_nouveau_bo_reused __attribute__((weak));
        extern unsigned int wine_nx_nouveau_bo_evicted __attribute__((weak));
        extern unsigned long long wine_nx_nouveau_bo_new_ns __attribute__((weak));
        extern unsigned int wine_nx_nouveau_cache_cleans __attribute__((weak));
        extern unsigned long long wine_nx_nouveau_cache_clean_ns __attribute__((weak));
        extern unsigned long long wine_nx_nouveau_cache_clean_bytes __attribute__((weak));
        extern unsigned int wine_nx_gl_explicit_flushes __attribute__((weak));
        extern int wine_nx_gl_pinned_memory __attribute__((weak));
        extern unsigned int wine_nx_syscall_counts[] __attribute__((weak));
        extern unsigned int wine_nx_yield_sleeps __attribute__((weak));  /* NtYieldExecution */
        static unsigned int calls, last_reads = ~0u, last_frames = ~0u;
        static unsigned int last_usb_reads = ~0u, last_usb_hits = ~0u;
        static u64 start;
        unsigned int reads = &wine_nx_file_reads ? __atomic_load_n( &wine_nx_file_reads, __ATOMIC_RELAXED ) : 0;
        unsigned int usb_reads = &wine_nx_usb_reads ?
                                 __atomic_load_n( &wine_nx_usb_reads, __ATOMIC_RELAXED ) : 0;
        unsigned int usb_hits = &wine_nx_usb_cache_hits ?
                                __atomic_load_n( &wine_nx_usb_cache_hits, __ATOMIC_RELAXED ) : 0;
        unsigned int gl_frames = &wine_nx_gl_swaps ? __atomic_load_n( &wine_nx_gl_swaps, __ATOMIC_RELAXED ) : 0;
        unsigned int frames = __atomic_load_n( &wine_nx_fb_frames, __ATOMIC_RELAXED ) + gl_frames +
                              wine_nx_compositor_frames() +
                              (&wine_nx_vk_presents ? __atomic_load_n( &wine_nx_vk_presents, __ATOMIC_RELAXED ) : 0);
        unsigned long long read_ms = &wine_nx_file_read_100ns
                                     ? __atomic_load_n( &wine_nx_file_read_100ns, __ATOMIC_RELAXED ) / 10000 : 0;
        unsigned int syscalls = &wine_nx_syscalls ? __atomic_load_n( &wine_nx_syscalls, __ATOMIC_RELAXED ) : 0;
        char native[384] = "", gl[512] = "", audio[96] = "", systop[64] = "", usb[128] = "", yields[32] = "";

        if (!start) start = now;
        if (++calls % 2) return;
        if (reads == last_reads && frames == last_frames && usb_reads == last_usb_reads &&
            usb_hits == last_usb_hits && calls % 6) return;
        last_reads = reads;
        last_frames = frames;
        last_usb_reads = usb_reads;
        last_usb_hits = usb_hits;
        /* The three system calls made most since the last line, as id:calls: a
         * program's busy loop shows here without verbose traces. */
        if (wine_nx_syscall_counts)
        {
            static unsigned int last_counts[0x2000];
            unsigned int best_id[3] = {0}, best_n[3] = {0}, id, k, j;
            int len;

            for (id = 0; id < 0x2000; id++)
            {
                unsigned int count = __atomic_load_n( &wine_nx_syscall_counts[id], __ATOMIC_RELAXED );
                unsigned int n = count - last_counts[id];

                last_counts[id] = count;
                for (k = 0; k < 3; k++)
                {
                    if (n <= best_n[k]) continue;
                    for (j = 2; j > k; j--)
                    {
                        best_n[j] = best_n[j - 1];
                        best_id[j] = best_id[j - 1];
                    }
                    best_n[k] = n;
                    best_id[k] = id;
                    break;
                }
            }
            len = snprintf( systop, sizeof(systop), " sys_top=" );
            for (k = 0; k < 3 && best_n[k] && len > 0 && len < (int)sizeof(systop); k++)
                len += snprintf( systop + len, sizeof(systop) - len, "%s%x:%u", k ? "," : "", best_id[k], best_n[k] );
            if (!best_n[0]) systop[0] = 0;
        }
        /* Yields that slept instead (horizon_yield_backoff.h): a program waiting in
         * a loop of Sleep(0) or SwitchToThread, since the start. */
        if (&wine_nx_yield_sleeps && wine_nx_yield_sleeps)
            snprintf( yields, sizeof(yields), " yield_sleeps=%u",
                      __atomic_load_n( &wine_nx_yield_sleeps, __ATOMIC_RELAXED ) );
#ifdef WINE_NX_BOX64_DYNAREC
        {
            extern unsigned long long wine_nx_box64_native_entries;
            extern unsigned int wine_nx_box64_block_tests;
            extern unsigned int wine_nx_box64_invalidations, wine_nx_box64_marked_lookups;
            extern unsigned int wine_nx_box64_callret_clean, wine_nx_box64_callret_dirty;
            extern unsigned int wine_nx_box64_translator_locks, wine_nx_box64_inline_unix_calls;
            extern uint64_t wine_nx_box64_dynarec_bytes, wine_nx_box64_arena_bytes;
            extern uint64_t wine_nx_box64_code_translated;
            extern unsigned int wine_nx_box64_purges, wine_nx_box64_purged_blocks;
            extern unsigned long long wine_nx_box64_purged_bytes, wine_nx_box64_purge_ns;
            /* code_mb is the translated code held now over the code memory the
             * kernel gave, and code_all_mb every byte ever translated: apart
             * they say how much of an arena is blocks the run still uses and
             * how much passed through it. */
            snprintf( native, sizeof(native), " native_entries=%llu block_tests=%u invalidations=%u marked_lookups=%u"
                      " callret_clean=%u callret_dirty=%u translator_locks=%u inline_unix=%u code_mb=%llu/%llu"
                      " code_all_mb=%llu purged=%u/%u/%lluMB/%llums",
                      __atomic_load_n( &wine_nx_box64_native_entries, __ATOMIC_RELAXED ),
                      __atomic_load_n( &wine_nx_box64_block_tests, __ATOMIC_RELAXED ),
                      __atomic_load_n( &wine_nx_box64_invalidations, __ATOMIC_RELAXED ),
                      __atomic_load_n( &wine_nx_box64_marked_lookups, __ATOMIC_RELAXED ),
                      __atomic_load_n( &wine_nx_box64_callret_clean, __ATOMIC_RELAXED ),
                      __atomic_load_n( &wine_nx_box64_callret_dirty, __ATOMIC_RELAXED ),
                      __atomic_load_n( &wine_nx_box64_translator_locks, __ATOMIC_RELAXED ),
                      __atomic_load_n( &wine_nx_box64_inline_unix_calls, __ATOMIC_RELAXED ),
                      (unsigned long long)(__atomic_load_n( &wine_nx_box64_dynarec_bytes, __ATOMIC_RELAXED ) >> 20),
                      (unsigned long long)(wine_nx_box64_arena_bytes >> 20),
                      (unsigned long long)(__atomic_load_n( &wine_nx_box64_code_translated, __ATOMIC_RELAXED ) >> 20),
                      /* purges, the blocks they gave back, those blocks' size and the time spent */
                      __atomic_load_n( &wine_nx_box64_purges, __ATOMIC_RELAXED ),
                      __atomic_load_n( &wine_nx_box64_purged_blocks, __ATOMIC_RELAXED ),
                      __atomic_load_n( &wine_nx_box64_purged_bytes, __ATOMIC_RELAXED ) >> 20,
                      __atomic_load_n( &wine_nx_box64_purge_ns, __ATOMIC_RELAXED ) / 1000000 );
        }
#endif
        /* OpenGL: frames swapped and the time in eglSwapBuffers, calls into opengl32's unix
         * side and their time, megabytes copied to 32-bit buffer mappings, persistent
         * mappings refused, whether pinned memory works (1), was refused (-1) or is not
         * needed because a 32-bit address space keeps every mapping below 4 GB (2),
         * and the slowest opengl32 functions of the last 10 seconds. */
        if (gl_frames || (&wine_nx_gl_calls && wine_nx_gl_calls))
        {
            int len = snprintf( gl, sizeof(gl), " gl_frames=%u swap_ms=%llu gl_calls=%u gl_ms=%llu copy_mb=%llu persistent_fail=%u pinned=%d",
                                gl_frames, __atomic_load_n( &wine_nx_gl_swap_time, __ATOMIC_RELAXED ) / 10000,
                                __atomic_load_n( &wine_nx_gl_calls, __ATOMIC_RELAXED ),
                                __atomic_load_n( &wine_nx_gl_call_time, __ATOMIC_RELAXED ) / 10000,
                                (&wine_nx_gl_copy_bytes ? __atomic_load_n( &wine_nx_gl_copy_bytes, __ATOMIC_RELAXED ) : 0) >> 20,
                                &wine_nx_gl_persistent_failures ? wine_nx_gl_persistent_failures : 0,
                                &wine_nx_gl_pinned_memory ? wine_nx_gl_pinned_memory : 0 );
            /* Mesa's nouveau: texture transfers mapped in place or through staging
             * buffers, buffer reads through a GPU copy, waits for the GPU with their
             * time, pinned buffers created and nvservices' last refusal to pin. */
            if (&wine_nx_nouveau_tex_direct && len > 0 && len < (int)sizeof(gl))
                len += snprintf( gl + len, sizeof(gl) - len,
                                 " tex_direct=%u tex_staging=%u buf_readback=%u fence_waits=%u fence_ms=%llu pinned_bufs=%u pin_rc=%#x",
                                 wine_nx_nouveau_tex_direct, wine_nx_nouveau_tex_staging,
                                 wine_nx_nouveau_buf_readback, wine_nx_nouveau_fence_waits,
                                 wine_nx_nouveau_fence_wait_ns / 1000000,
                                 &wine_nx_nouveau_pinned_buffers ? wine_nx_nouveau_pinned_buffers : 0,
                                 &wine_nx_nouveau_wrap_result ? wine_nx_nouveau_wrap_result : 0 );
            /* Buffer objects created for the GPU, taken from the reuse cache instead,
             * destroyed to make room in it, and the time creating them (each costs a
             * heap block and nvservices calls). */
            if (&wine_nx_nouveau_bo_new && len > 0 && len < (int)sizeof(gl))
                len += snprintf( gl + len, sizeof(gl) - len,
                                 " bo_new=%u bo_reuse=%u bo_evict=%u bo_ms=%llu pin_cached=%d cleans=%u clean_ms=%llu clean_mb=%llu range_flushes=%u",
                                 wine_nx_nouveau_bo_new, wine_nx_nouveau_bo_reused,
                                 &wine_nx_nouveau_bo_evicted ? wine_nx_nouveau_bo_evicted : 0,
                                 wine_nx_nouveau_bo_new_ns / 1000000,
                                 &wine_nx_nouveau_pin_cached ? wine_nx_nouveau_pin_cached : 0,
                                 &wine_nx_nouveau_cache_cleans ? wine_nx_nouveau_cache_cleans : 0,
                                 &wine_nx_nouveau_cache_clean_ns ? wine_nx_nouveau_cache_clean_ns / 1000000 : 0,
                                 &wine_nx_nouveau_cache_clean_bytes ? wine_nx_nouveau_cache_clean_bytes / (1024 * 1024) : 0,
                                 &wine_nx_gl_explicit_flushes ? wine_nx_gl_explicit_flushes : 0 );
            if (&wine_nx_gl_profile && len > 0 && len < (int)sizeof(gl)) wine_nx_gl_profile( gl + len, sizeof(gl) - len );
        }
        /* Gaps in playback: audout ran out of queued frames. */
        if (&wine_nx_audio_underruns && wine_nx_audio_underruns)
            snprintf( audio, sizeof(audio), " audio_under=%u",
                      __atomic_load_n( &wine_nx_audio_underruns, __ATOMIC_RELAXED ) );
        /* The audio profile's effect, when it went over the sound since the
         * line before (audio_fx=), and the output the automatic one found. */
        if (wine_nx_audio_describe)
        {
            size_t used = strlen( audio );
            wine_nx_audio_describe( audio + used, sizeof(audio) - used );
        }
        if (usb_reads || usb_hits)
            snprintf( usb, sizeof(usb), " usb_reads=%u usb_sectors=%u usb_ms=%llu usb_hits=%u usb_fail=%u",
                      usb_reads,
                      &wine_nx_usb_sectors ? __atomic_load_n( &wine_nx_usb_sectors, __ATOMIC_RELAXED ) : 0,
                      &wine_nx_usb_read_ns ?
                          __atomic_load_n( &wine_nx_usb_read_ns, __ATOMIC_RELAXED ) / 1000000 : 0,
                      usb_hits,
                      &wine_nx_usb_failures ?
                          __atomic_load_n( &wine_nx_usb_failures, __ATOMIC_RELAXED ) : 0 );
        /* The libnx heap backs everything: Wine's guest memory, the GPU's
         * buffers and translated code. Under a 32-bit address space it is only
         * the heap region (1 GiB, or 2 GiB without the alias region). Free is
         * what malloc holds unused plus what it has not taken from the heap. */
        /* Mesa's shader cache: given to keep and not written yet
         * (mesa_cache_queue.c), only while there is either. */
        extern int wine_nx_mesa_cache_progress( char *buffer, size_t size ) __attribute__((weak));
        extern unsigned int wine_nx_native_heap_overflowed(void) __attribute__((weak));
        char vk[128] = "";

        /* Small allocations served from the holes between large ones, once the
         * heap for the small had no room to grow. */
        if (&wine_nx_native_heap_overflowed && wine_nx_native_heap_overflowed())
            snprintf( vk, sizeof(vk), " heap_overflow=%u", wine_nx_native_heap_overflowed() );
        if (&wine_nx_mesa_cache_progress) wine_nx_mesa_cache_progress( vk + strlen( vk ), sizeof(vk) - strlen( vk ) );
        struct mallinfo heap = mallinfo();
        extern char *fake_heap_start, *fake_heap_end;
        unsigned long long heap_size = (unsigned long long)(fake_heap_end - fake_heap_start);
        unsigned long long heap_free = heap.fordblks + (heap_size > heap.arena ? heap_size - heap.arena : 0);

        /* read_mb is what the program asked for and sd_mb what the card gave:
         * apart they say whether a run is reading a lot or reading the same
         * bytes again, which the request counts alone cannot. cache_mb is what
         * the cache holds, which follows the heap the game leaves free. */
        log_line( "[PROGRESS] %llus reads=%u read_ms=%llu read_mb=%llu sd_reads=%u sd_ms=%llu sd_mb=%llu "
                  "sd_writes=%u sd_write_ms=%llu writes_held=%u writes_behind=%u sd_stats=%u stat_hits=%u stat_refills=%u kept_opens=%u fstat_hits=%u "
                  "flushes=%u/%u/%u/%u/%u closes_later=%u/%u truncs_later=%u/%u "
                  "cache_hits=%u cache_mb=%u syscalls=%u "
                  "frames=%u heap_used_mb=%llu heap_free_mb=%llu%s%s%s%s%s%s%s",
                  (unsigned long long)(armTicksToNs( now - start ) / 1000000000ull), reads, read_ms,
                  &wine_nx_file_read_bytes
                      ? __atomic_load_n( &wine_nx_file_read_bytes, __ATOMIC_RELAXED ) >> 20 : 0,
                  __atomic_load_n( &wine_nx_sd_reads, __ATOMIC_RELAXED ),
                  __atomic_load_n( &wine_nx_sd_read_ns, __ATOMIC_RELAXED ) / 1000000,
                  __atomic_load_n( &wine_nx_sd_bytes, __ATOMIC_RELAXED ) >> 20,
                  __atomic_load_n( &wine_nx_sd_writes, __ATOMIC_RELAXED ),
                  __atomic_load_n( &wine_nx_sd_write_ns, __ATOMIC_RELAXED ) / 1000000,
                  __atomic_load_n( &wine_nx_sd_writes_held, __ATOMIC_RELAXED ),
                  __atomic_load_n( &wine_nx_sd_writes_behind, __ATOMIC_RELAXED ),
                  __atomic_load_n( &wine_nx_sd_stats, __ATOMIC_RELAXED ),
                  __atomic_load_n( &wine_nx_sd_stat_hits, __ATOMIC_RELAXED ),
                  __atomic_load_n( &wine_nx_sd_stat_refills, __ATOMIC_RELAXED ),
                  __atomic_load_n( &wine_nx_sd_kept_opens, __ATOMIC_RELAXED ),
                  __atomic_load_n( &wine_nx_sd_fstat_hits, __ATOMIC_RELAXED ),
                  wine_nx_sd_flush_jump, wine_nx_sd_flush_path, wine_nx_sd_flush_end,
                  wine_nx_sd_flush_close, wine_nx_sd_flush_timer,
                  __atomic_load_n( &wine_nx_sd_closes_parked, __ATOMIC_RELAXED ),
                  __atomic_load_n( &wine_nx_sd_parked_taken, __ATOMIC_RELAXED ),
                  __atomic_load_n( &wine_nx_sd_truncs_later, __ATOMIC_RELAXED ),
                  __atomic_load_n( &wine_nx_sd_lengths_later, __ATOMIC_RELAXED ),
                  __atomic_load_n( &wine_nx_sd_hits, __ATOMIC_RELAXED ), wine_nx_sd_cache_mb(), syscalls, frames,
                  (unsigned long long)heap.uordblks >> 20, heap_free >> 20, systop, yields, native, gl, audio, usb, vk );
        {
            extern void wine_nx_thread_report( void );
            extern void horizon_memory_pool_stats( char *buffer, size_t size );
            extern void wine_nx_sd_cache_report_files( void ) __attribute__((weak));
            char pool_stats[256];
            horizon_memory_pool_stats( pool_stats, sizeof(pool_stats) );
            log_line( "%s", pool_stats );
            if (&wine_nx_sd_cache_report_files) wine_nx_sd_cache_report_files();
            wine_nx_thread_report();
        }
    }
    if (!wine_nx_runtime_verbose) return;

#ifdef WINE_NX_BOX64_DYNAREC
    {
        extern unsigned long long wine_nx_box64_native_entries;
        extern uint64_t wine_nx_box64_dynarec_bytes;
        static unsigned long long last_entries = ~0ull;
        unsigned long long entries = __atomic_load_n( &wine_nx_box64_native_entries, __ATOMIC_RELAXED );

        /* Nothing to report in the launcher or once the program has parked. */
        if (entries != last_entries)
            log_line( "[DYNAREC] native_entries=%llu emitted_bytes=%llu", entries,
                      (unsigned long long)__atomic_load_n( &wine_nx_box64_dynarec_bytes, __ATOMIC_RELAXED ) );
        last_entries = entries;
    }
#endif
    if (!&wine_nx_box64_executed_total || !&wine_nx_box64_runs_total) return;
    executed = __atomic_load_n( &wine_nx_box64_executed_total, __ATOMIC_RELAXED );
    runs = __atomic_load_n( &wine_nx_box64_runs_total, __ATOMIC_RELAXED );
    if (last_tick && executed != last_executed)
    {
        seconds = armTicksToNs( now - last_tick ) / 1e9;
        log_line( "[BOX64] instructions=%llu (%.2fM/s) runs=%llu (%.0f/s)",
                  executed, (executed - last_executed) / seconds / 1e6,
                  runs, (runs - last_runs) / seconds );
    }
    last_executed = executed;
    last_runs = runs;
    last_tick = now;
}

/* A file of one line, replacing what was there. */
static int write_line( const char *path, const char *text )
{
    FILE *file = fopen( path, "w" );
    int ok;

    if (!file) return 0;
    ok = fprintf( file, "%s\n", text ) > 0;
    return !fclose( file ) && ok;
}

static int read_first_line( const char *path, char *line, size_t size )
{
    FILE *file = fopen( path, "r" );

    if (!file) return 0;
    if (!fgets( line, size, file ))
    {
        fclose( file );
        return 0;
    }
    fclose( file );
    trim_line( line );
    return line[0] != 0;
}

/* run-next.txt is a queue, a program to a line, started one after another by
 * the runtime starting itself again: the components setup goes before a game
 * fix's setup, which goes before its game. */
#define RUN_NEXT WINE_NX_RUNTIME_ROOT "/run-next.txt"

static int run_next_push( const char *target )
{
    char rest[2048];
    size_t got = 0;
    FILE *file = fopen( RUN_NEXT, "r" );
    int ok;

    if (file)
    {
        got = fread( rest, 1, sizeof(rest) - 1, file );
        fclose( file );
    }
    rest[got] = 0;
    if (!(file = fopen( RUN_NEXT, "w" ))) return 0;
    ok = fprintf( file, "%s\n%s", target, rest ) > 0;
    return !fclose( file ) && ok;
}

/* The first program in the queue, which leaves it. */
static int run_next_pop( char *target, size_t size )
{
    char text[2048], *rest;
    size_t got;
    FILE *file = fopen( RUN_NEXT, "r" );

    if (!file) return 0;
    got = fread( text, 1, sizeof(text) - 1, file );
    fclose( file );
    text[got] = 0;
    rest = text + strcspn( text, "\n" );
    if (*rest) *rest++ = 0;
    while (*rest == '\n' || *rest == '\r') rest++;
    if (!*rest || !(file = fopen( RUN_NEXT, "w" ))) remove( RUN_NEXT );
    else
    {
        fputs( rest, file );
        fclose( file );
    }
    snprintf( target, size, "%s", text );
    trim_line( target );
    return target[0] != 0;
}



static int read_bool_file( const char *path )
{
    char line[32];

    if (!read_first_line( path, line, sizeof(line) )) return 0;
    return !strcmp( line, "1" ) || !strcasecmp( line, "true" ) ||
           !strcasecmp( line, "yes" ) || !strcasecmp( line, "run" );
}

static struct wine_nx_config runtime_config;
static int runtime_config_moved;  /* a setting was found in the file it used to be */
/* Read at the start, wanted on the way out, when the card may be busy. */
static int runtime_loader_anyway, runtime_reopen_launcher, runtime_dxvk_on_add;
static int runtime_headphone_crossfeed;
static int runtime_handheld_speaker_clarity;
static int runtime_audio_auto_profile;

/* The audio profile the program's audio driver gets (audio_unix.c), for [AUDIO]. */
static const char *audio_profile_text( void )
{
    return runtime_audio_auto_profile ? "automatic output" :
           runtime_handheld_speaker_clarity ? "handheld speakers" :
           runtime_headphone_crossfeed ? "headphones (crossfeed)" : "neutral";
}

/* A program's own audio profile (launcher_audio_profile_values' index; 0 is
 * the launcher's for every program) as audio_unix.c counts them: 0 neutral,
 * 1 automatic by the output, 2 headphones with crossfeed, 3 the handheld's
 * speakers. */
extern void wine_nx_audio_profile_set( int profile ) __attribute__((weak));
static const char *const audio_driver_texts[] =
    { "neutral", "automatic output", "headphones (crossfeed)", "handheld speakers" };

static int audio_profile_driver( int profile )
{
    switch (profile)
    {
    case 1: return 0;
    case 2: return 1;
    case 3: return 2;
    case 4: return 3;
    }
    return runtime_audio_auto_profile ? 1 : runtime_handheld_speaker_clarity ? 3 : runtime_headphone_crossfeed ? 2 : 0;
}

/* What the audio driver reads when the program first opens its sound. */
static void audio_profile_environment( int driver )
{
    setenv( "WINE_NX_HEADPHONE_CROSSFEED", driver == 2 ? "1" : "0", 1 );
    setenv( "WINE_NX_HANDHELD_SPEAKER_CLARITY", driver == 3 ? "1" : "0", 1 );
    setenv( "WINE_NX_AUDIO_AUTO_PROFILE", driver == 1 ? "1" : "0", 1 );
}

/* OpenAL Soft's directory for the machine a program was built for, relative to
 * C:, or NULL for one there is no build of it for: an ARM64 or ARM64EC program
 * has none. Same choice as launcher_dxvk_directory's. */
static const char *openal_soft_directory( USHORT machine )
{
    if (machine == 0x014c) return RUNTIME_OPENAL_DIR32;  /* i386 */
    if (machine == 0x8664) return RUNTIME_OPENAL_DIR64;  /* AMD64 */
    return NULL;
}

/* OpenAL Soft, the one the DLL repository carries beside DXVK. A program that
 * does not use OpenAL never asks for it, so leaving it on the search path costs
 * nothing but a failed look. */
static int openal_soft_installed( USHORT machine, char *dll, size_t size )
{
    const char *dir = openal_soft_directory( machine );

    if (!dir) return 0;
    snprintf( dll, size, WINE_DRIVE_C "/%s/" RUNTIME_OPENAL_DLL, dir );
    return access( dll, F_OK ) == 0;
}

/* OpenAL Soft's own settings, next to the DLL it belongs to, so that a card
 * without this setting keeps whatever it has there. OpenAL Soft does not look
 * there by itself: on Windows it reads %APPDATA%\alsoft.ini, the one beside
 * the program's .exe and the file ALSOFT_CONF names (alc/alconfig.cpp,
 * ReadALConfig), so the program is given ALSOFT_CONF for this one
 * (openal_search_path). Written only when they differ, since reading a file
 * costs more than a card probe would like at every start. Returns 0 when it
 * could not be written.
 *
 * hrtf is openal_soft_hrtf's. 1 mixes through first-order ambisonics rather
 * than with a filter for every sound (2, OpenAL Soft's own default): the filters then run on four
 * channels however many sounds play. In DiRT the mixer with full took 43% of
 * a core, the one DXVK's worker ran on, and the game waited for that. Measured
 * with 24 sounds, ambi1 is about a fifth of full's work; a sound's place is
 * a little less sharp. */
static int openal_soft_configure( int hrtf, const char *dll )
{
    static const char with_hrtf[] =
        "[general]\n"
        "hrtf = true\n"
        "hrtf-mode = ambi1\n"
        "\n"
        "[hrtf]\n"
        "enabled = true\n";
    static const char with_full_hrtf[] =
        "[general]\n"
        "hrtf = true\n"
        "hrtf-mode = full\n"
        "\n"
        "[hrtf]\n"
        "enabled = true\n";
    static const char without_hrtf[] =
        "[general]\n"
        "hrtf = false\n"
        "\n"
        "[hrtf]\n"
        "enabled = false\n";
    const char *wanted = hrtf == 2 ? with_full_hrtf : hrtf ? with_hrtf : without_hrtf;
    size_t wanted_size = strlen( wanted );
    char path[512], current[256];
    FILE *file;
    size_t read;

    snprintf( path, sizeof(path), "%s", dll );
    {
        char *slash = strrchr( path, '/' );

        if (!slash) return 0;
        snprintf( slash + 1, sizeof(path) - (slash + 1 - path), "alsoft.ini" );
    }
    if ((file = fopen( path, "rb" )))
    {
        read = fread( current, 1, sizeof(current), file );
        fclose( file );
        if (read == wanted_size && !memcmp( current, wanted, wanted_size )) return 1;
    }
    if (!(file = fopen( path, "wb" ))) return 0;
    read = fwrite( wanted, 1, wanted_size, file );
    fclose( file );
    return read == wanted_size;
}

/* Whether OpenAL Soft draws for headphones: 0 no, 1 yes, 2 in full. A program can be set to it for its
 * OpenAL, its DirectSound or both, with one alsoft.ini: asked for by either,
 * it is on, and in full if either asks for that. */
static int openal_soft_hrtf( USHORT machine )
{
    int directsound = machine == 0x014c ? runtime_directsound : LAUNCHER_DIRECTSOUND_DEFAULT;

    if (runtime_openal == LAUNCHER_OPENAL_SOFT_HRTF_FULL ||
        directsound == LAUNCHER_DIRECTSOUND_DSOAL_HRTF_FULL) return 2;
    return runtime_openal == LAUNCHER_OPENAL_SOFT_HRTF || directsound == LAUNCHER_DIRECTSOUND_DSOAL_HRTF;
}

/* The program's OpenAL, from its settings (enum launcher_openal): 0 whatever
 * the program would load on its own. Otherwise OpenAL Soft's directory goes on
 * the search path, ahead of the program's own too: a game mostly carries
 * Creative's OpenAL32.dll and wrap_oal.dll beside its executable, and with
 * those found first the setting did nothing. Creative's unpack ADPCM sounds
 * again and again on the game's own thread (a third of it, in DiRT). The
 * directory holds that one DLL and its settings, so nothing else of the
 * program's is passed over. out is the directory as the search path takes it,
 * conf the settings file as ALSOFT_CONF names it; the caller clears both when
 * it returns 0. */
static int openal_search_path( USHORT machine, char *out, size_t size, char *conf, size_t conf_size )
{
    const char *dir = openal_soft_directory( machine );
    char dll[512];

    if (runtime_openal == LAUNCHER_OPENAL_DEFAULT) return 0;
    if (!dir)
    {
        log_line( "[AUDIO] this program's machine (%04x) has no OpenAL Soft; the program's OpenAL is its own",
                  machine );
        return 0;
    }
    if (!openal_soft_installed( machine, dll, sizeof(dll) ))
    {
        log_line( "[AUDIO] OpenAL Soft for %s is not installed (Settings > System > Windows DLLs brings it "
                  "where the DLL repository has it); the program's OpenAL is its own",
                  machine == 0x014c ? "32-bit programs" : "64-bit programs" );
        return 0;
    }
    if (!openal_soft_configure( openal_soft_hrtf( machine ), dll ))
    {
        log_line( "[AUDIO] could not write OpenAL Soft's alsoft.ini" );
        return 0;
    }
    if ((size_t)snprintf( conf, conf_size, "C:\\%s\\alsoft.ini", dir ) >= conf_size) return 0;
    if ((size_t)snprintf( out, size, "C:\\%s;", dir ) >= size) return 0;
    log_line( "[AUDIO] OpenAL Soft from C:\\%s, in place of the program's own, %s", dir,
              openal_soft_hrtf( machine ) == 2 ? "sound placed for headphones (full HRTF)" :
              openal_soft_hrtf( machine ) ? "sound placed for headphones (HRTF)"
                                          : "no HRTF, the program's own panning" );
    return 1;
}

/* DSOAL's directory for a program set to it, as openal_search_path gives
 * OpenAL Soft's: it needs that one too, and its settings file. */
static int dsoal_search_path( USHORT machine, char *out, size_t size, char *conf, size_t conf_size )
{
    char dll[512];

    if (runtime_directsound == LAUNCHER_DIRECTSOUND_DEFAULT) return 0;
    if (machine != 0x014c)
    {
        log_line( "[AUDIO] DSOAL is for 32-bit programs; this one's DirectSound is Wine's" );
        return 0;
    }
    if (access( WINE_DRIVE_C "/" RUNTIME_DSOAL_DIR "/" RUNTIME_DSOAL_DLL, F_OK ) ||
        !openal_soft_installed( machine, dll, sizeof(dll) ))
    {
        log_line( "[AUDIO] DSOAL or its OpenAL Soft is not installed (Settings > System > Windows DLLs brings "
                  "them); the program's DirectSound is Wine's" );
        return 0;
    }
    if (!openal_soft_configure( openal_soft_hrtf( machine ), dll ))
    {
        log_line( "[AUDIO] could not write OpenAL Soft's alsoft.ini; the program's DirectSound is Wine's" );
        return 0;
    }
    if ((size_t)snprintf( conf, conf_size, "C:\\" RUNTIME_OPENAL_DIR32 "\\alsoft.ini" ) >= conf_size) return 0;
    if ((size_t)snprintf( out, size, "C:\\" RUNTIME_DSOAL_DIR ";" ) >= size) return 0;
    /* Its version data is Wine's dsound's, whose company is Microsoft, and
     * ntdll puts the builtin in place of such a file (version_heuristics in
     * loadorder.c). This path alone is the program's own DLL first. */
    setenv( "WINEDLLOVERRIDES", "C:\\" RUNTIME_DSOAL_DIR "\\dsound=n,b", 1 );
    log_line( "[AUDIO] DirectSound from C:\\" RUNTIME_DSOAL_DIR " (DSOAL): 3D sound and EAX, %s",
              openal_soft_hrtf( machine ) == 2 ? "placed for headphones (full HRTF)" :
              openal_soft_hrtf( machine ) ? "placed for headphones (HRTF)" : "no HRTF" );
    return 1;
}

/* The settings menu over the game changed its audio profile (carafe_settings.c):
 * value as the program's file has it, "-" for the launcher's. It is heard at
 * once, and a stream the program opens later gets it too. */
void wine_nx_audio_profile_choose( const char *value )
{
    int profile = 0, driver;

    for (int i = 1; i < LAUNCHER_AUDIO_PROFILE_COUNT; i++)
        if (value && !strcasecmp( value, launcher_audio_profile_values[i] )) profile = i;
    driver = audio_profile_driver( profile );
    audio_profile_environment( driver );
    if (wine_nx_audio_profile_set) wine_nx_audio_profile_set( driver );
    log_line( "[AUDIO] profile %s, chosen in the settings menu%s", audio_driver_texts[driver],
              profile ? "" : " (the launcher's)" );
}

/* A setting, with the file it used to be for a card written by an earlier
 * build. The file is read only when the settings file has nothing to say, and
 * what it said is written into the settings file and the file itself taken
 * away: a card is moved over once and is tidy afterwards. A name here says
 * what it turns on, where half the files said what they turned off, so `flip`
 * marks the ones whose answer is the other way round. */
static int config_bool( const char *key, int fallback, const char *was, int flip )
{
    char path[512];

    if (wine_nx_config_find( &runtime_config, key ) >= 0)
        return wine_nx_config_bool( &runtime_config, key, fallback );
    snprintf( path, sizeof(path), "%s/%s", RUNTIME_DIR, was );
    if (!access( path, F_OK ))
    {
        int value = read_bool_file( path );

        if (flip) value = !value;
        wine_nx_config_set_bool( &runtime_config, key, value );
        runtime_config_moved = 1;
        remove( path );
        log_line( "[CONFIG] %s moved into settings.json as %s: %s", was, key, value ? "true" : "false" );
        return value;
    }
    wine_nx_config_set_bool( &runtime_config, key, fallback );
    return fallback;
}

#ifdef WINE_NX_MESA_SWITCH
/* Whether this runtime's Mesa has Zink. mesa-switch's has it only when its SDK
 * was built with it (egl_switch.c, HAVE_SWITCH_ZINK): build-mesa-switch.sh's
 * is, the switch-dev image's (build.sh --image-mesa) is not, and its EGL then
 * refuses a display set to Zink: a game set to it drew nothing at all. Its EGL
 * refers to zink_create_screen when it has Zink, which brings it into the
 * link; a weak reference alone does not. */
static int runtime_mesa_has_zink( void )
{
    extern void zink_create_screen( void ) __attribute__((weak));

    return &zink_create_screen != NULL;
}

/* NVK compresses the images a program draws into, each in an allocation of its
 * own, padded to the GPU's big page and holding compression tags, of which the
 * GPU has only so many. Zink makes an image of that kind for every texture: in
 * Doom 3 on Zink about 2000 were held when allocations began to fail, 35,000
 * "zink: couldn't allocate memory" in Mesa's log and textures drawn from
 * garbage. Without compression NVK no longer asks for an allocation of their
 * own, and Zink puts small textures together as it does its buffers. For Zink on
 * mesa-switch's NVK; nvk-compression in
 * settings.json turns it back on. */
static void runtime_nvk_compression( const char *what )
{
    const char *debug = getenv( "NVK_DEBUG" );
    char value[256];

    if (config_bool( "nvk-compression", 0, "nvk-compression.txt", 0 ))
    {
        log_line( "[INIT] NVK image compression on for %s (nvk-compression in settings.json)", what );
        return;
    }
    if (debug && strstr( debug, "no_compression" )) return;
    snprintf( value, sizeof(value), "%s%sno_compression", debug && debug[0] ? debug : "",
              debug && debug[0] ? "," : "" );
    setenv( "NVK_DEBUG", value, 1 );
    log_line( "[INIT] NVK image compression off for %s: NVK_DEBUG=%s", what, value );
}
#endif


static unsigned int close_handle_object( HANDLE handle )
{
    unsigned int status;

    SERVER_START_REQ( close_handle )
    {
        req->handle = wine_server_obj_handle( handle );
        status = wine_server_call( req );
    }
    SERVER_END_REQ;

    return status;
}

static unsigned int runtime_init_process_done( BOOL *suspend )
{
    unsigned int status;
    struct teb_data *teb_data = get_teb_data( get_thread_data() );

    teb_data->syscall_table = KeServiceDescriptorTable;
    teb_data->syscall_trace = FALSE;
    horizon_pin_current_thread( 0 );

    SERVER_START_REQ( init_process_done )
    {
        req->teb = wine_server_client_ptr( NtCurrentTeb() );
        req->peb = wine_server_client_ptr( NtCurrentTeb()->Peb );
        status = wine_server_call( req );
        if (suspend) *suspend = !status && reply->suspend;
    }
    SERVER_END_REQ;

    return status;
}

static unsigned int runtime_open_exe( const char *path, HANDLE *handle )
{
    OBJECT_ATTRIBUTES attr;

    memset( &attr, 0, sizeof(attr) );
    attr.Length = sizeof(attr);
    return open_unix_file( handle, path, FILE_READ_DATA | SYNCHRONIZE, &attr,
                           FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0 );
}

static int file_exists( const char *path )
{
    struct stat st;

    return !stat( path, &st ) && S_ISREG( st.st_mode );
}

static const char *path_basename( const char *path )
{
    const char *slash = strrchr( path, '/' );
    const char *backslash = strrchr( path, '\\' );

    if (!slash || backslash > slash) slash = backslash;
    return slash ? slash + 1 : path;
}

static void path_dirname( const char *path, char *dir, size_t size )
{
    const char *base = path_basename( path );
    size_t len = base > path ? (size_t)(base - path - 1) : 0;

    if (!len)
    {
        snprintf( dir, size, "%s", WINE_DRIVE_C );
        return;
    }
    if (len >= size) len = size - 1;
    memcpy( dir, path, len );
    dir[len] = 0;
}

static int join_path( char *out, size_t size, const char *dir, const char *name )
{
    int ret = snprintf( out, size, "%s/%s", dir, name );

    return ret > 0 && (size_t)ret < size;
}

static void slash_to_backslash( char *path )
{
    for (; *path; path++) if (*path == '/') *path = '\\';
}

static int target_to_dos_path( const char *target, char *dos_path, size_t size )
{
    int ret;

    if (strlen( target ) > 2 && target[1] == ':')
    {
        ret = snprintf( dos_path, size, "%s", target );
        if (ret <= 0 || (size_t)ret >= size) return 0;
        slash_to_backslash( dos_path );
        return 1;
    }

    /* A file on the card or a USB drive, as file.c maps them. */
    if (!strncmp( target, "sdmc:", 5 ) || !strncmp( target, "ums", 3 ))
        return launcher_dos_path( target, dos_path, size );
    ret = snprintf( dos_path, size, "C:\\%s", path_basename( target ) );

    if (ret <= 0 || (size_t)ret >= size) return 0;
    slash_to_backslash( dos_path );
    return 1;
}

static void dos_dirname( const char *path, char *dir, size_t size )
{
    const char *slash = strrchr( path, '\\' );
    size_t len;

    if (!slash)
    {
        snprintf( dir, size, "C:\\" );
        return;
    }
    len = slash - path;
    if (len < 3) len = 3;
    if (len >= size) len = size - 1;
    memcpy( dir, path, len );
    dir[len] = 0;
}

static void put_process_string( WCHAR **cursor, UNICODE_STRING *string, const char *value )
{
    DWORD bytes, len = value ? strlen( value ) : 0;

    string->Buffer = *cursor;
    /* The allocation reserves one WCHAR per UTF-8 byte, plus the terminator. */
    RtlUTF8ToUnicodeN( *cursor, len * sizeof(WCHAR), &bytes, value ? value : "", len );
    string->Length = bytes;
    string->MaximumLength = bytes + sizeof(WCHAR);
    *cursor += bytes / sizeof(WCHAR);
    *(*cursor)++ = 0;
}

/* Minimal environment (sorted, NUL-separated; the literal's own terminator
 * ends the block). Console programs and Wine's DLLs look these up. The user
 * profile is where programs keep saves and settings, and where DXVK keeps
 * its shader cache (LOCALAPPDATA); its directories are made at start-up. */
#define LOW_LATENCY_D3D_CONFIG ",max_frame_latency=1"
static const char runtime_environment[] =
    "ALLUSERSPROFILE=C:\\ProgramData\0"
    /* OpenAL Soft's alsoft.ini, for a program set to it; left out otherwise. */
    "ALSOFT_CONF=\0"
    "APPDATA=C:\\users\\steamuser\\AppData\\Roaming\0"
    "DXVK_ASYNC=1\0"
    "DXVK_CONFIG_FILE=C:\\users\\steamuser\\AppData\\Local\\Autorun\\dxvk.conf\0"
    "DXVK_HUD=0\0"
    "HOMEDRIVE=C:\0"
    "HOMEPATH=\\users\\steamuser\0"
    "LOCALAPPDATA=C:\\users\\steamuser\\AppData\\Local\0"
    /* OpenMW starts itself a second time to watch over the first, and gives up
     * ("Waiting for monitor failed") when that one is not there after 2.5 s,
     * which is about what it takes here. */
    "OPENMW_DISABLE_CRASH_CATCHER=1\0"
    "PATH=C:\\windows\\system32;C:\\windows\0"
    "ProgramData=C:\\ProgramData\0"
    "PUBLIC=C:\\users\\Public\0"
    "SystemDrive=C:\0"
    "SystemRoot=C:\\windows\0"
    "TEMP=C:\\windows\\temp\0"
    "TMP=C:\\windows\\temp\0"
    "USERNAME=steamuser\0"
    "WINEUSERNAME=steamuser\0"
    "USERPROFILE=C:\\users\\steamuser\0"
    "VKD3D_SHADER_CACHE_PATH=C:\\users\\steamuser\\AppData\\Local\\Autorun\0"
    "windir=C:\\windows\0"
    /* Wine's data directory, the card's share/wine (WINE_NX_RUNTIME_DOS_ROOT):
     * mscoree looks for Wine Mono in its mono/wine-mono-<version>. */
    "WINEDATADIR=\\??\\Z:\\switch\\wine\\share\\wine\0"
    "WINE_D3D_CONFIG=cs_spin_count=512,explicit_buffer_flush=1\0"
    "WINE_NX_GRAPHICS_PATH=\0"
    /* The chosen OpenAL32.dll, for ntdll's loader; left out otherwise. */
    "WINE_NX_OPENAL=\0"
    "WINE_NX_WINDOW_PICTURE_EVENT=\0";

static size_t runtime_fex_environment( const char *target, char *buffer, size_t size )
{
    struct launcher_kv kv = {{0}, 0};
    char path[768], configured[64];
    size_t used = 0;
    const char *tso = "0", *multiblock = "1", *maxinst = "1000";
    int i;

    if (!runtime_fex) return 0;
    {
        void *start, *limit;
        static const char wide_host[] = "WINE_NX_FEX_WIDE_HOST=1";

        horizon_get_address_space_limits( &start, &limit );
        if ((uintptr_t)limit > 0x100000000ULL)
        {
            if (sizeof(wide_host) > size) return 0;
            memcpy( buffer, wide_host, sizeof(wide_host) );
            used = sizeof(wide_host);
        }
    }
    if (target[1] != ':' &&
        launcher_program_settings_path( RUNTIME_DIR, target, path, sizeof(path) ) &&
        !launcher_kv_load( &kv, path ))
    {
        log_line( "[FEX] program settings are too large; using defaults" );
        kv.size = 0;
        kv.text[0] = 0;
    }
    for (i = 0; i < NX_FEX_OPTION_COUNT; i++)
    {
        const struct nx_fex_option *option = nx_fex_options + i;
        const char *value = nx_fex_option_default( option );
        int length;

        if (nx_fex_option_carafe( option ) && !runtime_fex_carafe_active) continue;
        if (launcher_kv_get( &kv, option->name, configured, sizeof(configured) ) &&
            nx_fex_option_choice( option, configured ) >= 0) value = configured;
        if (option->id == NX_FEX_GDB_SYMBOLS && runtime_profile) value = "1";
        length = snprintf( buffer + used, size - used, "%s=%s", option->name, value );
        if (length < 0 || (size_t)length + 1 > size - used) return 0;
        used += length + 1;
        if (option->id == NX_FEX_TSO) tso = option->values[nx_fex_option_choice( option, value )];
        else if (option->id == NX_FEX_MULTIBLOCK) multiblock = option->values[nx_fex_option_choice( option, value )];
        else if (option->id == NX_FEX_MAXINST) maxinst = option->values[nx_fex_option_choice( option, value )];
    }
    if (runtime_profile)
    {
        static const char stats[] = "CARAFE_D3D9_STATS=1", counters[] = "FEX_PROFILESTATS=1";

        if (sizeof(stats) > size - used) return 0;
        memcpy( buffer + used, stats, sizeof(stats) );
        used += sizeof(stats);
        if (sizeof(counters) > size - used) return 0;
        memcpy( buffer + used, counters, sizeof(counters) );
        used += sizeof(counters);
    }
    log_line( "[FEX] TSO=%s multiblock=%s maxinst=%s", tso, multiblock, maxinst );
    return used;
}

/* Horizon has no console device: the standard handles are files next to the
 * runtime, copied into this log when the process exits. */
static HANDLE runtime_open_std_file( const char *path, ACCESS_MASK access, ULONG disposition )
{
    OBJECT_ATTRIBUTES attr;
    HANDLE handle = 0;

    memset( &attr, 0, sizeof(attr) );
    attr.Length = sizeof(attr);
    attr.Attributes = OBJ_INHERIT;
    if (open_unix_file( &handle, path, access | SYNCHRONIZE, &attr, FILE_ATTRIBUTE_NORMAL,
                        FILE_SHARE_READ | FILE_SHARE_WRITE, disposition,
                        FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0 ))
        return 0;
    return handle;
}

static int runtime_gears_startup;

/* Windows' pointer acceleration, as the program is told it: SPI_GETMOUSE and
 * the registry's Control Panel\Mouse (dlls/win32u/sysparams.c reads them when
 * the program first asks). Wine's defaults say it is on (MouseSpeed 1,
 * thresholds 6 and 10), and games that apply it to the mouse themselves (the
 * Half-Life and Quake engines among them) did so whatever the controls said.
 * Written at each start, on or off, so that turning it back on takes. */
extern int wine_nx_registry_lock( void ) __attribute__((weak));
extern void wine_nx_registry_unlock( void ) __attribute__((weak));
extern unsigned int wine_nx_registry_set( int hive, const unsigned short *path, unsigned int path_len,
                                          const unsigned short *name, unsigned int name_len,
                                          unsigned int type, const void *data, unsigned int size )
    __attribute__((weak));

static unsigned int runtime_wide_bytes( const unsigned short *text )
{
    unsigned int len = 0;

    while (text[len]) len++;
    return len * sizeof(*text);
}

static void runtime_mouse_acceleration( int on )
{
    static const unsigned short path[] = u"Control Panel\\Mouse";
    static const unsigned short *const names[3] = { u"MouseSpeed", u"MouseThreshold1", u"MouseThreshold2" };
    const unsigned short *values[3] = { on ? u"1" : u"0", on ? u"6" : u"0", on ? u"10" : u"0" };
    unsigned int status = 0, i;

    if (!&wine_nx_registry_lock || !&wine_nx_registry_set || wine_nx_registry_lock()) return;
    for (i = 0; i < 3 && !status; i++)
        status = wine_nx_registry_set( 1 /* HKEY_CURRENT_USER */, path, runtime_wide_bytes( path ),
                                       names[i], runtime_wide_bytes( names[i] ),
                                       1 /* REG_SZ */, values[i], runtime_wide_bytes( values[i] ) + sizeof(values[i][0]) );
    wine_nx_registry_unlock();
    log_line( "[POINTER] mouse acceleration %s: the stick %s, Windows reports %s%s", on ? "on" : "off",
              on ? "speeds up with its tilt" : "moves the pointer in proportion to its tilt",
              on ? "its usual pointer acceleration" : "none", status ? " (the registry refused it)" : "" );
}

/* What Wine starts for a program that crashed: winedbg, which AeDebug names and
 * kernelbase takes without it. On the console that is a process of its own and
 * some 9 MB more to read and map between the crash and the end of the program,
 * whose crash kernelbase has already put into the log. An empty command makes
 * kernelbase's CreateProcess fail at once and the program end as it would
 * without a debugger. A debugger somebody set themselves stays. */
extern int wine_nx_registry_get( int hive, const unsigned short *path, unsigned int path_len,
                                 const unsigned short *name, unsigned int name_len,
                                 unsigned int *type, const unsigned char **data, unsigned int *size )
    __attribute__((weak));

static void runtime_no_crash_debugger( void )
{
    static const unsigned short path[] = u"Software\\Microsoft\\Windows NT\\CurrentVersion\\AeDebug";
    static const unsigned short debugger[] = u"Debugger", automatic[] = u"Auto", winedbg[] = u"winedbg";
    const unsigned int path_len = sizeof(path) - 2;
    const unsigned char *data;
    unsigned int type, size, status;

    if (!&wine_nx_registry_lock || !&wine_nx_registry_set || !&wine_nx_registry_get || wine_nx_registry_lock()) return;
    if (!wine_nx_registry_get( 0 /* HKEY_LOCAL_MACHINE */, path, path_len, debugger, sizeof(debugger) - 2,
                               &type, &data, &size ) &&
        (size < sizeof(winedbg) - 2 || memcmp( data, winedbg, sizeof(winedbg) - 2 )))
    {
        wine_nx_registry_unlock();
        return;
    }
    /* Auto first: with 0 kernelbase asks in a message box. */
    if (!(status = wine_nx_registry_set( 0, path, path_len, automatic, sizeof(automatic) - 2, 1 /* REG_SZ */, u"1", 4 )))
        status = wine_nx_registry_set( 0, path, path_len, debugger, sizeof(debugger) - 2, 1 /* REG_SZ */, u"", 2 );
    wine_nx_registry_unlock();
    if (status) log_line( "[EXIT] winedbg could not be turned off for crashes: status 0x%x", status );
}

static NTSTATUS runtime_patch_image( void *module, size_t rva, const void *data, SIZE_T size )
{
    void *address = (char *)module + rva, *protect_base = address;
    SIZE_T protect_size = size;
    ULONG old_protect, unused;
    NTSTATUS status;

    status = NtProtectVirtualMemory( NtCurrentProcess(), &protect_base, &protect_size,
                                     PAGE_READWRITE, &old_protect );
    if (status) return status;
    memcpy( address, data, size );
    status = NtProtectVirtualMemory( NtCurrentProcess(), &protect_base, &protect_size, old_protect, &unused );
    if (status) return status;
    return NtFlushInstructionCache( NtCurrentProcess(), address, size );
}

static NTSTATUS runtime_apply_startup_compat( const char *target, void *module, SIZE_T size )
{
    const IMAGE_NT_HEADERS32 *nt = (const void *)((const char *)module + ((IMAGE_DOS_HEADER *)module)->e_lfanew);
    const IMAGE_SECTION_HEADER *section = IMAGE_FIRST_SECTION( nt );
    size_t call_rva = 0;
    const unsigned char *replacement = gears_startup_replacement;
    SIZE_T replacement_size = sizeof(gears_startup_replacement);
    NTSTATUS status;
    int gears = gears_startup_target( target, nt->FileHeader.Machine );
    int ground_zeroes = ground_zeroes_startup_target( target, nt->FileHeader.Machine );
    const char *fallout_launcher = fallout_startup_launcher( target, nt->FileHeader.Machine );

    if (ff7remake_target( target, nt->FileHeader.Machine ))
    {
        const unsigned char jump = 0xeb;
        for (unsigned int i = 0; i < nt->FileHeader.NumberOfSections; i++)
        {
            if (!(section[i].Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
            if (!ff7remake_config_scan( module, size, section[i].VirtualAddress,
                                       section[i].Misc.VirtualSize, &call_rva )) return STATUS_SUCCESS;
        }
        if (!call_rva)
        {
            log_line( "[COMPAT] FF7 Remake: configuration gate not recognized; graphics overrides need FFVIIHook" );
            return STATUS_SUCCESS;
        }
        status = runtime_patch_image( module, call_rva, &jump, sizeof(jump) );
        if (status) return status;
        log_line( "[COMPAT] FF7 Remake: loose INI configuration enabled" );
        return STATUS_SUCCESS;
    }
    if (fallout_launcher)
    {
        for (unsigned int i = 0; i < nt->FileHeader.NumberOfSections; i++)
        {
            if (!(section[i].Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
            if (!fallout_startup_scan( module, size, nt->OptionalHeader.ImageBase, fallout_launcher,
                                      section[i].VirtualAddress, section[i].Misc.VirtualSize, &call_rva ))
                return STATUS_SUCCESS;
        }
        if (!call_rva) return STATUS_SUCCESS;
        status = runtime_patch_image( module, call_rva, fallout_startup_replacement,
                                      sizeof(fallout_startup_replacement) );
        if (status) return status;
        log_line( "[COMPAT] %s: direct startup enabled", path_basename( target ) );
        return STATUS_SUCCESS;
    }
    if (gtaiv_startup_target( target, nt->FileHeader.Machine ))
    {
        if (gtaiv_startup_scan( module, size, nt->OptionalHeader.ImageBase,
                               nt->OptionalHeader.AddressOfEntryPoint, &call_rva ))
        {
            status = runtime_patch_image( module, call_rva, gtaiv_startup_replacement,
                                          sizeof(gtaiv_startup_replacement) );
            if (status) return status;
            log_line( "[COMPAT] GTA IV: startup intro skipped" );
        }
        call_rva = 0;
        for (unsigned int i = 0; i < nt->FileHeader.NumberOfSections; i++)
        {
            if (!(section[i].Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
            if (!gtaiv_nvapi_scan( module, size, section[i].VirtualAddress,
                                  section[i].Misc.VirtualSize, &call_rva )) return STATUS_SUCCESS;
        }
        if (!call_rva) return STATUS_SUCCESS;
        status = runtime_patch_image( module, call_rva, gtaiv_nvapi_replacement,
                                      sizeof(gtaiv_nvapi_replacement) );
        if (status) return status;
        log_line( "[COMPAT] GTA IV: NVAPI enumeration error handling enabled" );
        return STATUS_SUCCESS;
    }
    if (!gears && !ground_zeroes) return STATUS_SUCCESS;
    /* The guest loader applies image relocations later. */
    for (unsigned int i = 0; i < nt->FileHeader.NumberOfSections; i++)
    {
        if (!(section[i].Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
        if (gears && !gears_startup_scan( module, size, nt->OptionalHeader.ImageBase,
                                         section[i].VirtualAddress, section[i].Misc.VirtualSize, &call_rva ))
            return STATUS_SUCCESS;
        if (ground_zeroes && !ground_zeroes_startup_scan( module, size, section[i].VirtualAddress,
                                                         section[i].Misc.VirtualSize, &call_rva ))
            return STATUS_SUCCESS;
    }
    if (!call_rva) return STATUS_SUCCESS;

    if (ground_zeroes)
    {
        replacement = ground_zeroes_startup_replacement;
        replacement_size = sizeof(ground_zeroes_startup_replacement);
    }
    status = runtime_patch_image( module, call_rva, replacement, replacement_size );
    if (status) return status;
    runtime_gears_startup = gears;
    log_line( "[COMPAT] %s: direct startup enabled", gears ? "Gears of War" : "Ground Zeroes" );
    return STATUS_SUCCESS;
}

static NTSTATUS runtime_prepare_left4dead( const char *target, const char *dos_path, int *enabled );

static RTL_USER_PROCESS_PARAMETERS *runtime_create_process_params( const char *target,
                                                                   UNICODE_STRING *main_nt_name,
                                                                   char *dos_path, size_t dos_path_size )
{
    RTL_USER_PROCESS_PARAMETERS *params;
    int api = game_settings_d3d_api( WINE_ROOT, target, main_image_info.Machine );
    char nt_path[640], dll_path[1024], current_dir[512];
    char cmdline[1024], args_buf[896], args_path[512];
    char fex_environment[NX_FEX_OPTION_COUNT * 80];
    char picture_event[64] = "";
    size_t chars, size, i, fex_environment_size;
    WCHAR *cursor;
    const char *cmdline_str, *dxvk_hud = launcher_hud_values[runtime_dxvk_hud];
    /* graphics_path: VKD3D's and DXVK's directories, then OpenAL Soft's. */
    char dxvk_dir[96], vkd3d_dir[96], vkd3d_path[104] = "", graphics_path[240] = "";
    char openal_path[32] = "", dsoal_path[32] = "", alsoft_conf[48] = "";
    struct dxvk_version dxvk = {0}, vkd3d = {0};
    int left4dead = 0;
    NTSTATUS status;

    if (api < 0) return NULL;
    if (api) runtime_d3d = api == 11 ? LAUNCHER_D3D_DXVK : LAUNCHER_D3D_DXVK_VKD3D;
    if (runtime_d3d != LAUNCHER_D3D_WINE)
    {
        dxvk_resolve_version( runtime_dxvk_source, RUNTIME_DIR, main_image_info.Machine, runtime_dxvk_version, &dxvk );
        if (runtime_d3d == LAUNCHER_D3D_DXVK_VKD3D)
            vkd3d_resolve_version( RUNTIME_DIR, main_image_info.Machine, runtime_vkd3d_version, &vkd3d );
    }

    if (!target_to_dos_path( target, dos_path, dos_path_size )) return NULL;
    if ((status = runtime_prepare_left4dead( target, dos_path, &left4dead )))
    {
        log_line( "[FAIL] Left 4 Dead startup setup status=%08x", status );
        return NULL;
    }
    fex_environment_size = runtime_fex_environment( target, fex_environment, sizeof(fex_environment) );
    dos_dirname( dos_path, current_dir, sizeof(current_dir) );
    snprintf( nt_path, sizeof(nt_path), "\\??\\%s", dos_path );
    if (vkd3d.installed &&
        launcher_vkd3d_version_directory( main_image_info.Machine, vkd3d.bundled ? "" : vkd3d.version,
                                          vkd3d_dir, sizeof(vkd3d_dir) ))
    {
        snprintf( vkd3d_path, sizeof(vkd3d_path), "C:\\%s;", vkd3d_dir );
        log_line( "[VKD3D] payload C:\\%s; application-local DLLs take priority", vkd3d_dir );
    }
    /* Keep native DXVK DLLs separate for each guest architecture. */
    if (dxvk.installed &&
        launcher_dxvk_version_directory( main_image_info.Machine, runtime_dxvk_source,
                                         dxvk.bundled ? "" : dxvk.version,
                                         dxvk_dir, sizeof(dxvk_dir) ))
    {
        snprintf( graphics_path, sizeof(graphics_path), "%sC:\\%s;", vkd3d_path, dxvk_dir );
        {
            char wrapper[256];
            size_t at;

            snprintf( wrapper, sizeof(wrapper), RUNTIME_DIR "/drive_c/%s/ddraw.dll", dxvk_dir );
            for (at = 0; wrapper[at]; at++) if (wrapper[at] == '\\') wrapper[at] = '/';
            wine_nx_dxvk_wraps_ddraw = !access( wrapper, F_OK );
            if (wine_nx_dxvk_wraps_ddraw)
                log_line( "[DXVK] the payload has its own ddraw.dll: Wine's DirectDraw draws offscreen and leaves "
                          "the screen to Vulkan" );
        }
        if (dxvk.version[0])
            log_line( "[DXVK] %s payload C:\\%s (version %s); application-local DLLs take priority",
                      main_image_info.Machine == IMAGE_FILE_MACHINE_AMD64 ? "AMD64" : "x86", dxvk_dir, dxvk.version );
        else
            log_line( "[DXVK] %s bundled payload C:\\%s; application-local DLLs take priority",
                      main_image_info.Machine == IMAGE_FILE_MACHINE_AMD64 ? "AMD64" : "x86", dxvk_dir );
    }
    else if (runtime_d3d != LAUNCHER_D3D_WINE)
        log_line( "[DXVK] selected payload is not installed; using Wine Direct3D" );
    /* OpenAL Soft goes in graphics_path, behind DXVK and VKD3D if any, and
     * not only in DllPath: DllPath is where a program's static imports are
     * found, but LoadLibrary searches the path ntdll makes
     * (get_dll_load_path), which takes WINE_NX_GRAPHICS_PATH and PATH. Most
     * games load OpenAL32.dll by name at run time, and with OpenAL Soft in
     * DllPath alone they found no OpenAL at all. For it to win over the
     * program's own it is also first in DllPath, and WINE_NX_OPENAL names it
     * to ntdll (wine_nx_chosen_openal), for LoadLibrary: an ntdll from before
     * that leaves LoadLibrary the program's own. */
    if (!openal_search_path( main_image_info.Machine, openal_path, sizeof(openal_path),
                             alsoft_conf, sizeof(alsoft_conf) ))
        openal_path[0] = alsoft_conf[0] = 0;
    else if (strlen( graphics_path ) + strlen( openal_path ) < sizeof(graphics_path))
        strcat( graphics_path, openal_path );
    else
    {
        log_line( "[AUDIO] no room for OpenAL Soft's directory on the search path; the program's OpenAL is its own" );
        openal_path[0] = alsoft_conf[0] = 0;
    }
    /* DSOAL goes the same way, with the same alsoft.ini. */
    if (dsoal_search_path( main_image_info.Machine, dsoal_path, sizeof(dsoal_path),
                           alsoft_conf, sizeof(alsoft_conf) ))
    {
        if (strlen( graphics_path ) + strlen( dsoal_path ) < sizeof(graphics_path))
            strcat( graphics_path, dsoal_path );
        else
            log_line( "[AUDIO] no room for DSOAL's directory on the search path; the program's DirectSound is Wine's" );
    }
    snprintf( dll_path, sizeof(dll_path), "%s%s;%sC:\\windows\\system32;C:\\windows;C:\\",
              openal_path, current_dir, graphics_path );
    /* The current directory ends in a backslash, as RtlSetCurrentDirectory_U
     * stores it; relative paths are appended to it directly. */
    if ((chars = strlen( current_dir )) && current_dir[chars - 1] != '\\' && chars + 1 < sizeof(current_dir))
        memcpy( current_dir + chars, "\\", 2 );

    /* Read args.txt next to the target NRO (sdmc:/switch/wine/args.txt).
     * Format expected: "<argv[0]> <args...>" — a full Win32 command line.
     * If present, use it verbatim as CommandLine so curl etc. see args via
     * GetCommandLineA/W. Otherwise use the quoted executable path. */
    {
        char input_path[768];
        struct launcher_kv kv;
        struct input_profile profile = {0};
        int swkbd_auto = __atomic_load_n( &wine_nx_swkbd_auto_enabled, __ATOMIC_RELAXED );
        int loaded = target[1] == ':' ?
            input_profile_global( RUNTIME_DIR, swkbd_auto, &profile,
                                  &kv, input_path, sizeof(input_path) ) :
            input_profile_program( RUNTIME_DIR, target, swkbd_auto,
                                   &profile, &kv, input_path, sizeof(input_path) );
        wine_nx_input_profile_set( &profile );
        runtime_mouse_acceleration( profile.mouse_acceleration );
        runtime_no_crash_debugger();
        if (!loaded) log_line( "[INPUT] could not read controller settings" );
        __atomic_store_n( &wine_nx_swkbd_auto_enabled, profile.keyboard_auto, __ATOMIC_RELEASE );
    }
    /* Its own Box64 options, read when its first x86 code runs: SPEED2.box64.txt. */
    {
        extern char wine_nx_box64_options_path[] __attribute__((weak));

        if (&wine_nx_box64_options_path && target[1] != ':')
            launcher_sibling_path( target, ".box64.txt", wine_nx_box64_options_path, 512 );
    }

    if (!launcher_command_line( dos_path, runtime_gears_startup ? GEARS_STARTUP_ARGS : "",
                                cmdline, sizeof(cmdline) )) return NULL;
    cmdline_str = cmdline;
    if (target[1] != ':' && launcher_args_path( target, args_path, sizeof(args_path) ) &&
        read_first_line( args_path, args_buf, sizeof(args_buf) ) &&
        launcher_command_line( dos_path, args_buf, cmdline, sizeof(cmdline) ))
    {
        cmdline_str = cmdline;
        log_line( "[ARGS] from %s; CommandLine='%s'", args_path, cmdline_str );
    }
    else if (!read_first_line( RUNTIME_DIR "/args.txt", args_buf, sizeof(args_buf) ) || !args_buf[0])
        log_line( "[ARGS] no args.txt; CommandLine='%s'", cmdline_str );
    else if (!launcher_args_match( args_buf, dos_path ))
        log_line( "[ARGS] args.txt is for another program; CommandLine='%s'", cmdline_str );
    else
    {
        snprintf( cmdline, sizeof(cmdline), "%s", args_buf );
        cmdline_str = cmdline;
        log_line( "[ARGS] CommandLine='%s'", cmdline_str );
    }

    if (!game_settings_append_arguments( WINE_ROOT, target, main_image_info.Machine, cmdline, sizeof(cmdline) )) return NULL;
    if (left4dead && !left4dead_append_arguments( cmdline, sizeof(cmdline) )) return NULL;
    if (api) log_line( "[ARGS] final CommandLine='%s'", cmdline );

    if (!wine_nx_window_picture_event)
    {
        NTSTATUS ev_status = NtCreateEvent( &wine_nx_window_picture_event, EVENT_MODIFY_STATE, NULL,
                                            NotificationEvent, FALSE );
        if (ev_status) log_line( "[NXSCREEN] publication event unavailable: %08x", (unsigned int)ev_status );
    }
    if (wine_nx_window_picture_event)
        snprintf( picture_event, sizeof(picture_event), "%lx:%lx", (unsigned long)GetCurrentProcessId(),
                  (unsigned long)(uintptr_t)wine_nx_window_picture_event );

    chars = strlen( current_dir ) + 1;
    chars += strlen( dll_path ) + 1;
    chars += strlen( dos_path ) + 1;
    chars += strlen( cmdline_str ) + 1;
    chars += strlen( dos_path ) + 1;
    chars += strlen( nt_path ) + 1;
    chars += sizeof(runtime_environment) + 2 * strlen( graphics_path ) + strlen( dxvk_hud ) - 1;
    chars += strlen( alsoft_conf );
    chars += strlen( openal_path ) + sizeof("\\" RUNTIME_OPENAL_DLL);
    chars += sizeof(LOW_LATENCY_D3D_CONFIG) - 1;
    chars += fex_environment_size;
    chars += strlen( picture_event );
    if (left4dead) chars += sizeof(LEFT4DEAD_ENVIRONMENT) - 1;
    size = sizeof(*params) + chars * sizeof(WCHAR);

    if (!(params = calloc( 1, size ))) return NULL;
    params->AllocationSize = size;
    params->Size = size;
    params->Flags = PROCESS_PARAMS_FLAG_NORMALIZED;
    /* The Switch runtime presents one foreground desktop application.  Use
     * the standard Win32 startup hint so applications maximize their own
     * top-level window while dialogs and child windows keep normal sizing. */
    params->dwFlags = STARTF_USESHOWWINDOW;
    params->wShowWindow = SW_SHOWMAXIMIZED;
    params->ProcessGroupId = GetCurrentProcessId();

    cursor = (WCHAR *)(params + 1);
    put_process_string( &cursor, &params->CurrentDirectory.DosPath, current_dir );
    put_process_string( &cursor, &params->DllPath, dll_path );
    put_process_string( &cursor, &params->ImagePathName, dos_path );
    put_process_string( &cursor, &params->CommandLine, cmdline_str );
    put_process_string( &cursor, &params->WindowTitle, dos_path );
    put_process_string( &cursor, main_nt_name, nt_path );
    params->Environment = cursor;
    for (const char *entry = runtime_environment; *entry; entry += strlen( entry ) + 1)
    {
        const char *value = entry;

        if (runtime_d3d == LAUNCHER_D3D_WINE && !strncmp( entry, "DXVK_", 5 )) continue;
        if (!strncmp( entry, "ALSOFT_CONF=", 12 ))
        {
            if (!alsoft_conf[0]) continue;
            for (i = 0; i < 12; i++) *cursor++ = (unsigned char)*value++;
            value = alsoft_conf;
        }
        if (!strncmp( entry, "DXVK_ASYNC=", 11 ) &&
            (runtime_dxvk_source != DXVK_SOURCE_GPLASYNC || !dxvk.installed)) continue;
        if (!strncmp( entry, "DXVK_HUD=", 9 ))
        {
            for (i = 0; i < 9; i++) *cursor++ = (unsigned char)*value++;
            value = dxvk_hud;
        }
        if (!strncmp( entry, "PATH=", 5 ))
        {
            for (i = 0; i < 5; i++) *cursor++ = (unsigned char)*value++;
            for (i = 0; graphics_path[i]; i++) *cursor++ = (unsigned char)graphics_path[i];
        }
        if (!strncmp( entry, "WINE_NX_GRAPHICS_PATH=", 22 ))
        {
            for (i = 0; i < 22; i++) *cursor++ = (unsigned char)*value++;
            value = graphics_path;
        }
        if (!strncmp( entry, "WINE_NX_OPENAL=", 15 ))
        {
            if (!openal_path[0]) continue;
            for (i = 0; i < 15; i++) *cursor++ = (unsigned char)*value++;
            for (i = 0; openal_path[i] && openal_path[i] != ';'; i++) *cursor++ = (unsigned char)openal_path[i];
            value = "\\" RUNTIME_OPENAL_DLL;
        }
        if (!strncmp( entry, "WINE_NX_WINDOW_PICTURE_EVENT=", 29 ))
        {
            for (i = 0; i < 29; i++) *cursor++ = (unsigned char)*value++;
            value = picture_event;
        }
        if (!strncmp( entry, "WINE_D3D_CONFIG=", 16 ) && wine_nx_low_latency)
        {
            /* Low latency: wined3d lets the program one present ahead of its
             * command stream thread, not three (wined3d_main.c). */
            while (*value) *cursor++ = (unsigned char)*value++;
            value = LOW_LATENCY_D3D_CONFIG;
        }
        do *cursor++ = (unsigned char)*value; while (*value++);
    }
    for (i = 0; i < fex_environment_size; i++) *cursor++ = (unsigned char)fex_environment[i];
    if (left4dead)
        for (i = 0; i < sizeof(LEFT4DEAD_ENVIRONMENT) - 1; i++)
            *cursor++ = (unsigned char)LEFT4DEAD_ENVIRONMENT[i];
    *cursor++ = 0;
    params->EnvironmentSize = (cursor - (WCHAR *)params->Environment) * sizeof(WCHAR);

    params->hStdInput = runtime_open_std_file( RUNTIME_LOGS "/stdin.txt", GENERIC_READ, FILE_OPEN_IF );
    params->hStdOutput = runtime_open_std_file( RUNTIME_LOGS "/stdout.txt", GENERIC_WRITE, FILE_OVERWRITE_IF );
    params->hStdError = runtime_open_std_file( RUNTIME_LOGS "/stderr.txt", GENERIC_WRITE, FILE_OVERWRITE_IF );
    log_line( "[STDIO] stdin=%p stdout=%p stderr=%p (" RUNTIME_LOGS "/std*.txt)",
              params->hStdInput, params->hStdOutput, params->hStdError );
    horizon_mark_std_stream( params->hStdOutput, 1 );
    horizon_mark_std_stream( params->hStdError, 2 );
    return params;
}

static void runtime_init_peb_for_image( PEB *target_peb, void *module,
                                        RTL_USER_PROCESS_PARAMETERS *params,
                                        const SECTION_IMAGE_INFORMATION *info )
{
    target_peb->ImageBaseAddress           = module;
    target_peb->ProcessParameters          = params;
    target_peb->NumberOfProcessors         = cpu_count;
    target_peb->OSMajorVersion             = 10;
    target_peb->OSMinorVersion             = 0;
    target_peb->OSBuildNumber              = 19045;
    target_peb->OSPlatformId               = VER_PLATFORM_WIN32_NT;
    target_peb->ImageSubSystem             = info->SubSystemType;
    target_peb->ImageSubSystemMajorVersion = info->MajorSubsystemVersion;
    target_peb->ImageSubSystemMinorVersion = info->MinorSubsystemVersion;
}

static void runtime_init_peb_process( TEB *teb, void *module,
                                      RTL_USER_PROCESS_PARAMETERS *params )
{
    runtime_init_peb_for_image( teb->Peb, module, params, &main_image_info );
}

static int dll_name_matches( const char *loaded, const char *wanted )
{
    return !strcasecmp( loaded, wanted );
}

static struct runtime_module *find_module_by_name( const char *name )
{
    unsigned int i;

    for (i = 0; i < module_count; i++)
        if (dll_name_matches( modules[i].name, name )) return &modules[i];
    return NULL;
}

static void *rva_ptr( const struct runtime_module *module, DWORD rva, SIZE_T bytes )
{
    if (!rva || rva >= module->size) return NULL;
    if (bytes > module->size - rva) return NULL;
    return (char *)module->base + rva;
}

static IMAGE_NT_HEADERS64 *runtime_nt_headers( void *module )
{
    IMAGE_DOS_HEADER *dos = module;

    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return NULL;
    return (IMAGE_NT_HEADERS64 *)((char *)module + dos->e_lfanew);
}

static unsigned int map_pe_image_with_limit( const char *path, ULONG_PTR zero_bits,
                                             void **module, SIZE_T *view_size, BOOL *relocated_out )
{
    HANDLE file = 0, section = 0;
    unsigned int status;

    *module = NULL;
    *view_size = 0;
    if (relocated_out) *relocated_out = FALSE;

    status = runtime_open_exe( path, &file );
    if (status) return status;

    status = NtCreateSection( &section, SECTION_MAP_READ | SECTION_MAP_EXECUTE | SECTION_QUERY,
                              NULL, NULL, PAGE_EXECUTE_READ, SEC_IMAGE, file );
    if (!status)
    {
        status = NtMapViewOfSection( section, NtCurrentProcess(), module, zero_bits, 0, NULL,
                                     view_size, ViewShare, 0, PAGE_EXECUTE_READ );
        if (status == STATUS_IMAGE_NOT_AT_BASE)
        {
            if (relocated_out) *relocated_out = TRUE;
            status = STATUS_SUCCESS;
        }
        else if (status == STATUS_IMAGE_MACHINE_TYPE_MISMATCH)
        {
            if (relocated_out && *module)
            {
                IMAGE_NT_HEADERS64 *nt = runtime_nt_headers( *module );
                if (nt && nt->Signature == IMAGE_NT_SIGNATURE)
                {
                    ULONGLONG preferred = (nt->OptionalHeader.Magic == IMAGE_NT_OPTIONAL_HDR32_MAGIC)
                        ? ((IMAGE_NT_HEADERS32 *)nt)->OptionalHeader.ImageBase
                        : nt->OptionalHeader.ImageBase;
                    if ((ULONG_PTR)(*module) != (ULONG_PTR)preferred) *relocated_out = TRUE;
                }
            }
            status = STATUS_SUCCESS;
        }
        close_handle_object( section );
    }
    close_handle_object( file );
    return status;
}

static unsigned int map_pe_image( const char *path, void **module, SIZE_T *view_size )
{
    return map_pe_image_with_limit( path, 0, module, view_size, NULL );
}

static struct runtime_module *register_module( const char *path, void *base, SIZE_T size, int is_main )
{
    struct runtime_module *module;
    IMAGE_NT_HEADERS64 *nt;

    if (module_count >= MAX_RUNTIME_MODULES)
    {
        log_line( "[FAIL] module table full" );
        return NULL;
    }

    nt = runtime_nt_headers( base );
    if (!nt || nt->Signature != IMAGE_NT_SIGNATURE ||
        nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC)
    {
        log_line( "[FAIL] %s mapped image does not look like PE32+", path );
        return NULL;
    }

    module = &modules[module_count++];
    memset( module, 0, sizeof(*module) );
    snprintf( module->path, sizeof(module->path), "%s", path );
    snprintf( module->name, sizeof(module->name), "%s", path_basename( path ) );
    path_dirname( path, module->dir, sizeof(module->dir) );
    module->base = base;
    module->size = size;
    module->nt = nt;
    module->is_main = is_main;

    log_line( "[LOAD] %s base=%p size=0x%lx entry=0x%x",
              module->name, module->base, (unsigned long)module->size,
              module->nt->OptionalHeader.AddressOfEntryPoint );
    return module;
}

static int find_dll_path( const struct runtime_module *parent, const char *dll, char *path, size_t size )
{
    if (parent && join_path( path, size, parent->dir, dll ) && file_exists( path )) return 1;
    if (join_path( path, size, WINE_SYSTEM_DIR, dll ) && file_exists( path )) return 1;
    if (join_path( path, size, WINE_DRIVE_C, dll ) && file_exists( path )) return 1;
    if (join_path( path, size, RUNTIME_DIR, dll ) && file_exists( path )) return 1;
    return 0;
}

static struct runtime_module *load_dll_module( const struct runtime_module *parent, const char *dll,
                                               struct import_stats *stats )
{
    char path[512];
    void *base;
    SIZE_T size;
    unsigned int status;
    struct runtime_module *module;

    if ((module = find_module_by_name( dll ))) return module;
    if (!find_dll_path( parent, dll, path, sizeof(path) ))
    {
        log_line( "[MISS] DLL %s not found in local runtime paths", dll );
        stats->missing_dlls++;
        return NULL;
    }

    status = map_pe_image( path, &base, &size );
    if (status)
    {
        log_line( "[FAIL] load DLL %s status=%08x", path, status );
        stats->missing_dlls++;
        return NULL;
    }

    module = register_module( path, base, size, 0 );
    if (module) stats->loaded_dlls++;
    return module;
}

static void *resolve_forwarder( const struct runtime_module *parent, const char *forwarder,
                                struct import_stats *stats, int depth );

static void *resolve_export( const struct runtime_module *module, const char *name, WORD ordinal,
                             const struct runtime_module *parent, struct import_stats *stats, int depth )
{
    const IMAGE_DATA_DIRECTORY *dir = &module->nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    IMAGE_EXPORT_DIRECTORY *exports;
    DWORD *functions, *names;
    WORD *ordinals;
    DWORD function_rva = 0;
    DWORD index;
    unsigned int i;

    if (!dir->VirtualAddress || !dir->Size) return NULL;
    exports = rva_ptr( module, dir->VirtualAddress, sizeof(*exports) );
    if (!exports) return NULL;

    functions = rva_ptr( module, exports->AddressOfFunctions, exports->NumberOfFunctions * sizeof(*functions) );
    names = rva_ptr( module, exports->AddressOfNames, exports->NumberOfNames * sizeof(*names) );
    ordinals = rva_ptr( module, exports->AddressOfNameOrdinals, exports->NumberOfNames * sizeof(*ordinals) );
    if (!functions || (!names && exports->NumberOfNames) || (!ordinals && exports->NumberOfNames)) return NULL;

    if (name)
    {
        for (i = 0; i < exports->NumberOfNames; i++)
        {
            const char *export_name = rva_ptr( module, names[i], 1 );

            if (!export_name || strcmp( export_name, name )) continue;
            index = ordinals[i];
            if (index >= exports->NumberOfFunctions) return NULL;
            function_rva = functions[index];
            break;
        }
        if (!function_rva) return NULL;
    }
    else
    {
        if (ordinal < exports->Base) return NULL;
        index = ordinal - exports->Base;
        if (index >= exports->NumberOfFunctions) return NULL;
        function_rva = functions[index];
    }

    if (function_rva >= dir->VirtualAddress && function_rva < dir->VirtualAddress + dir->Size)
    {
        const char *forwarder = rva_ptr( module, function_rva, 1 );

        if (!forwarder) return NULL;
        stats->forwarded++;
        return resolve_forwarder( parent, forwarder, stats, depth + 1 );
    }

    return rva_ptr( module, function_rva, 1 );
}

static void *resolve_forwarder( const struct runtime_module *parent, const char *forwarder,
                                struct import_stats *stats, int depth )
{
    char dll[128], name[128];
    const char *dot = strrchr( forwarder, '.' );
    struct runtime_module *module;

    if (!dot || dot == forwarder || depth > MAX_IMPORT_DEPTH) return NULL;
    if ((size_t)(dot - forwarder) >= sizeof(dll)) return NULL;
    memcpy( dll, forwarder, dot - forwarder );
    dll[dot - forwarder] = 0;
    if (!strchr( dll, '.' )) strncat( dll, ".dll", sizeof(dll) - strlen(dll) - 1 );
    snprintf( name, sizeof(name), "%s", dot + 1 );

    module = load_dll_module( parent, dll, stats );
    if (!module) return NULL;
    if (name[0] == '#') return resolve_export( module, NULL, (WORD)strtoul( name + 1, NULL, 10 ),
                                               parent, stats, depth + 1 );
    return resolve_export( module, name, 0, parent, stats, depth + 1 );
}

static int write_iat_entry( ULONGLONG *slot, void *value )
{
    void *protect_base = (void *)((uintptr_t)slot & ~(uintptr_t)0xfff);
    SIZE_T protect_size = ((uintptr_t)slot - (uintptr_t)protect_base) + sizeof(*slot);
    ULONG old_protect = 0;
    unsigned int status;

    status = NtProtectVirtualMemory( NtCurrentProcess(), &protect_base, &protect_size,
                                     PAGE_READWRITE, &old_protect );
    if (status)
    {
        log_line( "[FAIL] NtProtectVirtualMemory(IAT) status=%08x", status );
        return 0;
    }

    *slot = (ULONGLONG)(uintptr_t)value;

    status = NtProtectVirtualMemory( NtCurrentProcess(), &protect_base, &protect_size,
                                     old_protect, &old_protect );
    if (status) log_line( "[WARN] restore IAT protection status=%08x", status );
    return 1;
}

static void __attribute__((unused)) resolve_module_imports( struct runtime_module *module,
                                                            struct import_stats *stats, int depth )
{
    const IMAGE_DATA_DIRECTORY *dir = &module->nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    IMAGE_IMPORT_DESCRIPTOR *desc;
    unsigned int desc_count = 0;

    if (module->imports_scanned || module->resolving_imports) return;
    if (depth > MAX_IMPORT_DEPTH)
    {
        log_line( "[MISS] import recursion limit at %s", module->name );
        stats->unresolved++;
        return;
    }

    module->resolving_imports = 1;
    if (!dir->VirtualAddress || !dir->Size)
    {
        module->imports_scanned = 1;
        module->resolving_imports = 0;
        return;
    }

    desc = rva_ptr( module, dir->VirtualAddress, sizeof(*desc) );
    if (!desc)
    {
        log_line( "[FAIL] invalid import directory in %s", module->name );
        stats->unresolved++;
        module->resolving_imports = 0;
        return;
    }

    for (; desc->Name || desc->FirstThunk || desc->OriginalFirstThunk; desc++, desc_count++)
    {
        const char *dll_name;
        IMAGE_THUNK_DATA64 *lookup, *iat;
        DWORD lookup_rva;
        struct runtime_module *dll_module;
        unsigned int thunk_count = 0;

        if (desc_count > 512)
        {
            log_line( "[FAIL] too many import descriptors in %s", module->name );
            stats->unresolved++;
            break;
        }

        dll_name = rva_ptr( module, desc->Name, 1 );
        if (!dll_name)
        {
            log_line( "[FAIL] invalid import DLL name in %s", module->name );
            stats->unresolved++;
            continue;
        }

        stats->dlls++;
        log_line( "[IMPORT] %s -> %s", module->name, dll_name );
        dll_module = load_dll_module( module, dll_name, stats );
        if (!dll_module)
        {
            stats->unresolved++;
            continue;
        }

        resolve_module_imports( dll_module, stats, depth + 1 );

        lookup_rva = desc->OriginalFirstThunk ? desc->OriginalFirstThunk : desc->FirstThunk;
        lookup = rva_ptr( module, lookup_rva, sizeof(*lookup) );
        iat = rva_ptr( module, desc->FirstThunk, sizeof(*iat) );
        if (!lookup || !iat)
        {
            log_line( "[FAIL] invalid thunk table for %s in %s", dll_name, module->name );
            stats->unresolved++;
            continue;
        }

        for (; lookup->u1.AddressOfData; lookup++, iat++, thunk_count++)
        {
            const char *import_name = NULL;
            WORD ordinal = 0;
            void *target;

            if (thunk_count > 8192)
            {
                log_line( "[FAIL] too many thunks for %s in %s", dll_name, module->name );
                stats->unresolved++;
                break;
            }

            stats->imports++;
            if (IMAGE_SNAP_BY_ORDINAL64( lookup->u1.Ordinal ))
            {
                ordinal = IMAGE_ORDINAL64( lookup->u1.Ordinal );
                target = resolve_export( dll_module, NULL, ordinal, module, stats, depth + 1 );
            }
            else
            {
                IMAGE_IMPORT_BY_NAME *by_name = rva_ptr( module, (DWORD)lookup->u1.AddressOfData,
                                                          sizeof(*by_name) );

                if (!by_name)
                {
                    log_line( "[MISS] invalid import name rva=0x%llx in %s",
                              (unsigned long long)lookup->u1.AddressOfData, module->name );
                    stats->unresolved++;
                    continue;
                }
                import_name = by_name->Name;
                target = resolve_export( dll_module, import_name, 0, module, stats, depth + 1 );
            }

            if (!target)
            {
                if (import_name) log_line( "[MISS] %s!%s", dll_name, import_name );
                else log_line( "[MISS] %s ordinal %u", dll_name, ordinal );
                stats->unresolved++;
                continue;
            }

            if (write_iat_entry( &iat->u1.Function, target ))
            {
                stats->bound++;
                if (import_name) log_line( "[BIND] %s!%s -> %p", dll_name, import_name, target );
                else log_line( "[BIND] %s ordinal %u -> %p", dll_name, ordinal, target );
            }
            else stats->unresolved++;
        }
    }

    module->imports_scanned = 1;
    module->resolving_imports = 0;
}

/* Establish the process machine before server initialization and SEC_IMAGE. */
static NTSTATUS runtime_target_machine( const char *path, USHORT *machine )
{
    IMAGE_DOS_HEADER dos;
    struct { DWORD signature; IMAGE_FILE_HEADER file; WORD magic; } nt;
    FILE *file = fopen( path, "rb" );
    NTSTATUS status = STATUS_INVALID_IMAGE_FORMAT;
    if (!file) return STATUS_OBJECT_NAME_NOT_FOUND;
    if (fread( &dos, sizeof(dos), 1, file ) == 1 && dos.e_magic == IMAGE_DOS_SIGNATURE &&
        dos.e_lfanew >= sizeof(dos) && !fseek( file, dos.e_lfanew, SEEK_SET ) &&
        fread( &nt, sizeof(nt), 1, file ) == 1 && nt.signature == IMAGE_NT_SIGNATURE)
    {
        if ((nt.file.Machine == IMAGE_FILE_MACHINE_ARM64 && nt.magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC)
#ifdef WINE_NX_BOX64_INTERPRETER
            || (nt.file.Machine == IMAGE_FILE_MACHINE_I386 && nt.magic == IMAGE_NT_OPTIONAL_HDR32_MAGIC)
#endif
#ifdef WINE_NX_AMD64
            || (nt.file.Machine == IMAGE_FILE_MACHINE_AMD64 && nt.magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC)
#endif
           ) { *machine = nt.file.Machine; status = STATUS_SUCCESS; }
    }
    fclose( file );
    return status;
}

static int launcher_machine( const char *path, unsigned short *machine )
{
    return runtime_target_machine( path, machine ) != STATUS_SUCCESS;
}

#ifdef WINE_NX_BOX64_INTERPRETER
extern NTSTATUS wine_nx_init_wow64_peb( RTL_USER_PROCESS_PARAMETERS *, void * );
extern NTSTATUS wine_nx_prepare_wow64_ntdll( HMODULE, HMODULE );
extern NTSTATUS wine_nx_loader_prepare_wow64( HMODULE *, void **, void **, BOOL );

static void *runtime_wow64_initialize;
static void *runtime_wow64_process_initialize;
extern void (*wine_nx_wow64_thread_start)( PRTL_THREAD_START_ROUTINE, void *, BOOL, TEB * );

static NTSTATUS runtime_init_x86_context( TEB *teb, void *entry, void *arg )
{
    I386_CONTEXT *ctx = get_cpu_area( get_thread_data(), IMAGE_FILE_MACHINE_I386 );
    XMM_SAVE_AREA32 fx = {0};
    if (!ctx || !get_wow_teb(teb) || !pLdrSystemDllInitBlock ||
        !pLdrSystemDllInitBlock->pRtlUserThreadStart || (ULONG_PTR)entry > 0xffffffff ||
        (ULONG_PTR)arg > 0xffffffff) return STATUS_INVALID_PARAMETER;
    memset( ctx, 0, sizeof(*ctx) );
    ctx->ContextFlags = CONTEXT_I386_ALL;
    ctx->Eax = PtrToUlong(entry); ctx->Ebx = PtrToUlong(arg);
    ctx->Esp = get_wow_teb(teb)->Tib.StackBase - 16;
    ctx->Eip = pLdrSystemDllInitBlock->pRtlUserThreadStart;
    ctx->SegCs = 0x23; ctx->SegDs = ctx->SegEs = ctx->SegGs = ctx->SegSs = 0x2b;
    ctx->SegFs = 0x53; ctx->EFlags = 0x202;
    ctx->FloatSave.ControlWord = 0x27f; ctx->FloatSave.TagWord = 0xffff;
    fx.ControlWord = 0x27f; fx.MxCsr = 0x1f80;
    memcpy( ctx->ExtendedRegisters, &fx, sizeof(fx) );
    return STATUS_SUCCESS;
}

static void runtime_start_x86_thread( PRTL_THREAD_START_ROUTINE entry, void *arg, BOOL suspend, TEB *teb )
{
    NTSTATUS status;
    if (suspend || !runtime_wow64_initialize) status = STATUS_NOT_SUPPORTED;
    else status = runtime_init_x86_context( teb, (void *)entry, arg );
    log_line( "[WOW64 THREAD] entry=%p TEB32=%p status=%08x", entry, get_wow_teb(teb), status );
    if (!status) call_pe_entry_point( runtime_wow64_initialize );
}

extern void wine_nx_load_apiset_dll(void);

static NTSTATUS runtime_start_wow64( void *module, void *entry,
                                     RTL_USER_PROCESS_PARAMETERS *params,
                                     const UNICODE_STRING *main_nt_name, BOOL autorun )
{
    HMODULE native, guest = NULL;
    void *initialize = NULL;
    SIZE_T size;
    NTSTATUS status;
    I386_CONTEXT *ctx;
    TEB *teb = NtCurrentTeb();
    status = wine_nx_init_wow64_peb( params, module );
    log_line( "[WOW64] PEB32 status=%08x", status );
    if (status) return status;
    /* Both PEBs point at the one schema, so it goes after the 32-bit PEB. */
    wine_nx_load_apiset_dll();
    log_line( "[WOW64] api set schema=%p", teb->Peb->ApiSetMap );
    status = wine_nx_loader_bootstrap( main_nt_name );
    log_line( "[WOW64] native loader bootstrap status=%08x", status );
    if (status) return status;
    status = wine_nx_loader_prepare_wow64( &native, &initialize, NULL, runtime_fex );
    log_line( "[WOW64] native DLLs status=%08x", status );
    if (status) return status;
    status = map_pe_image( WINE_NX_RUNTIME_SYSWOW64 "/ntdll.dll", (void **)&guest, &size );
    if (status) return status;
    /* ntdll cannot relocate itself (cf. load_wow64_ntdll); the main image is
     * relocated by the x86 loader because it is the PEB's ImageBaseAddress. */
    if ((status = virtual_relocate_module( guest ))) return status;
    if ((ULONG_PTR)guest > 0xffffffff || size > 0x100000000ULL - (ULONG_PTR)guest)
        return STATUS_INVALID_ADDRESS;
    status = wine_nx_prepare_wow64_ntdll( native, guest );
    log_line( "[WOW64] guest ntdll=%p init block status=%08x", guest, status );
    if (status) return status;
    status = init_thread_stack( teb, 0x7fffffff, main_image_info.MaximumStackSize,
                                 main_image_info.CommittedStackSize );
    if (status) return status;
    status = runtime_init_x86_context( teb, entry, wow_peb );
    if (status) return status;
    ctx = get_cpu_area( get_thread_data(), IMAGE_FILE_MACHINE_I386 );
    runtime_wow64_initialize = initialize;
    wine_nx_wow64_thread_start = runtime_start_x86_thread;
    log_line( "[WOW64] loader ready: TEB32=%p stack=%08x entry=%08x", get_wow_teb(teb), ctx->Esp, ctx->Eax );
    if (autorun)
    {
        s32 priority = -1;
        Result rc;

        /* Horizon round-robins only priority 59 on cores 0-2 (every 10 ms);
         * libnx creates every worker at 59. Left at hbloader's higher priority,
         * a main thread spinning on a lock (e.g. an RtlWaitOnAddress bucket)
         * never lets a worker holding it on the same core run. */
        svcGetThreadPriority( &priority, CUR_THREAD_HANDLE );
        rc = svcSetThreadPriority( CUR_THREAD_HANDLE, 0x3b );
        log_line( "[WOW64] main thread priority %d -> 59 rc=%x", (int)priority, rc );

        /* Wow64LdrpInitialize currently ignores its native context argument.
         * It changes the saved x86 PC to LdrInitializeThunk and never returns. */
        log_line( "[WOW64] entering Wine's x86 LdrInitializeThunk via ARM64 wow64.dll" );
        wine_nx_thread_register( 'w', HandleToULong( teb->ClientId.UniqueThread ), teb );
        call_pe_entry_point( initialize );
        return STATUS_UNSUCCESSFUL;
    }
    return STATUS_SUCCESS;
}
#endif

static NTSTATUS runtime_create_registry_path( const char *path, HANDLE *key )
{
    WCHAR key_name[256];
    UNICODE_STRING name = {0};
    OBJECT_ATTRIBUTES attr;
    HANDLE next;
    NTSTATUS status;
    size_t i, length = strlen( path );

    *key = NULL;
    if (!length || path[0] != '\\') return STATUS_OBJECT_PATH_SYNTAX_BAD;
    if (length >= ARRAY_SIZE(key_name)) return STATUS_NAME_TOO_LONG;
    for (i = 0; i <= length; i++) key_name[i] = (unsigned char)path[i];
    name.Buffer = key_name;
    name.MaximumLength = sizeof(key_name);

    for (i = 1; i <= length; i++)
    {
        WCHAR end = key_name[i];

        if (end && end != '\\') continue;
        key_name[i] = 0;
        name.Length = i * sizeof(WCHAR);
        InitializeObjectAttributes( &attr, &name, OBJ_CASE_INSENSITIVE, NULL, NULL );
        /* Persistent, like the key on Windows: a volatile parent created here
         * would refuse every non-volatile key later made below Software\Microsoft. */
        status = NtCreateKey( &next, KEY_CREATE_SUB_KEY | KEY_SET_VALUE, &attr, 0, NULL,
                              REG_OPTION_NON_VOLATILE, NULL );
        key_name[i] = end;
        if (status) return status;
        if (!end)
        {
            *key = next;
            return STATUS_SUCCESS;
        }
        NtClose( next );
    }
    return STATUS_OBJECT_PATH_SYNTAX_BAD;
}

static NTSTATUS runtime_prepare_left4dead( const char *target, const char *dos_path, int *enabled )
{
    static const char registry_path[] = "Software\\Valve\\Steam\\ActiveProcess";
    const char *names[] = { "ActiveUser", "pid", "SteamClientDll", "SteamClientDll64", "Universe" };
    const ULONG dwords[] = { 0x771f810d, GetCurrentProcessId() };
    struct launcher_kv config;
    char directory[512], path[768], exe[256], appid[32], client[512], client64[512], dos_directory[512];
    WCHAR wide_path[768], wide_name[32];
    UNICODE_STRING name;
    HANDLE key;
    NTSTATUS status;

    *enabled = 0;
    if (!left4dead_target( target, main_image_info.Machine )) return STATUS_SUCCESS;
    path_dirname( target, directory, sizeof(directory) );
    if (!join_path( path, sizeof(path), directory, "ColdClientLoader.ini" ) ||
        !launcher_kv_load( &config, path ) ||
        !launcher_kv_get( &config, "Exe", exe, sizeof(exe) ) || strcasecmp( exe, "left4dead.exe" ) ||
        !launcher_kv_get( &config, "AppId", appid, sizeof(appid) ) || strcmp( appid, "500" ) ||
        !launcher_kv_get( &config, "SteamClientDll", client, sizeof(client) ) ||
        !launcher_kv_get( &config, "SteamClient64Dll", client64, sizeof(client64) )) return STATUS_SUCCESS;
    for (unsigned int i = 0; i < 2; i++)
    {
        const char *file = i ? client64 : client;
        if (!file[0] || strpbrk( file, ":/\\" ) ||
            !join_path( path, sizeof(path), directory, file ) || !file_exists( path )) return STATUS_SUCCESS;
    }
    if ((status = horizon_registry_make_session_key( registry_path ))) return status;
    status = runtime_create_registry_path(
        "\\Registry\\User\\S-1-5-21-0-0-0-1000\\Software\\Valve\\Steam\\ActiveProcess", &key );
    if (status) return status;
    dos_dirname( dos_path, dos_directory, sizeof(dos_directory) );
    for (unsigned int i = 0; i < ARRAY_SIZE(names); i++)
    {
        size_t length = strlen( names[i] );
        for (size_t j = 0; j <= length; j++) wide_name[j] = (unsigned char)names[i][j];
        name.Buffer = wide_name;
        name.Length = length * sizeof(WCHAR);
        name.MaximumLength = sizeof(wide_name);
        if (i < 2) status = NtSetValueKey( key, &name, 0, REG_DWORD, &dwords[i], sizeof(dwords[i]) );
        else
        {
            int count = i == 4 ? snprintf( path, sizeof(path), "Public" ) :
                                snprintf( path, sizeof(path), "%s\\%s", dos_directory, i == 2 ? client : client64 );
            if (count < 0 || (size_t)count >= sizeof(path)) { status = STATUS_NAME_TOO_LONG; break; }
            for (int j = 0; j <= count; j++) wide_path[j] = (unsigned char)path[j];
            status = NtSetValueKey( key, &name, 0, REG_SZ, wide_path, (count + 1) * sizeof(WCHAR) );
        }
        if (status) break;
    }
    NtClose( key );
    if (!status)
    {
        *enabled = 1;
        log_line( "[COMPAT] Left 4 Dead: direct startup enabled" );
    }
    return status;
}

static NTSTATUS runtime_prepare_prince_of_persia( const char *target )
{
    static const struct { const char *name; ULONG value; } settings[] = {
        { "ScreenResolutionWidth", WINE_NX_FB_W },
        { "ScreenResolutionHeight", WINE_NX_FB_H }
    };
    const char *name = path_basename( target );
    WCHAR buffer[32];
    UNICODE_STRING value = { .MaximumLength = sizeof(buffer), .Buffer = buffer };
    HANDLE key;
    NTSTATUS status;

    if (strcasecmp( name, "PrinceOfPersia_Launcher.exe" ) &&
        strcasecmp( name, "Prince of Persia.exe" )) return STATUS_SUCCESS;
    status = runtime_create_registry_path(
        "\\Registry\\User\\S-1-5-21-0-0-0-1000\\Software\\Ubisoft\\Prince of Persia\\1.0\\Engine", &key );
    if (status) return status;
    for (unsigned int i = 0; i < ARRAY_SIZE(settings); i++)
    {
        size_t length = strlen( settings[i].name );
        for (size_t j = 0; j <= length; j++) buffer[j] = settings[i].name[j];
        value.Length = length * sizeof(WCHAR);
        status = NtSetValueKey( key, &value, 0, REG_DWORD, &settings[i].value, sizeof(settings[i].value) );
        if (status) break;
    }
    NtClose( key );
    if (!status) log_line( "[COMPAT] Prince of Persia: resolution %ux%u", settings[0].value, settings[1].value );
    return status;
}

#ifdef WINE_NX_AMD64
static NTSTATUS runtime_prepare_arm64ec(void)
{
    static const char key_path[] = "\\Registry\\Machine\\Software\\Microsoft\\Wow64\\amd64";
    WCHAR cpu_name[32];
    const char *cpu_module = runtime_fex ? "libarm64ecfex.dll" : "winebox64ec.dll";
    unsigned int i;
    UNICODE_STRING value = {0};
    HMODULE ntdll = NULL;
    HANDLE key;
    SIZE_T size;
    NTSTATUS status;
    TEB *teb = NtCurrentTeb();
    extern NTSTATUS wine_nx_prepare_arm64ec_ntdll( HMODULE );

    status = runtime_create_registry_path( key_path, &key );
    log_line( "[AMD64] CPU registry status=%08x", status );
    if (status) return status;
    for (i = 0; cpu_module[i]; i++) cpu_name[i] = cpu_module[i];
    cpu_name[i] = 0;
    status = NtSetValueKey( key, &value, 0, REG_SZ, cpu_name, (i + 1) * sizeof(WCHAR) );
    NtClose( key );
    if (status) return status;

    wine_nx_load_apiset_dll();
    status = map_pe_image( WINE_SYSTEM_DIR "/ntdll.dll", (void **)&ntdll, &size );
    if (!status) status = virtual_relocate_module( ntdll );
    if (!status) status = wine_nx_prepare_arm64ec_ntdll( ntdll );
    log_line( "[AMD64] ARM64EC ntdll=%p status=%08x", ntdll, status );
    if (status) return status;
    status = init_thread_stack( teb, 0, main_image_info.MaximumStackSize, main_image_info.CommittedStackSize );
    if (status) return status;
    log_line( "[AMD64] loader ready: TEB=%p stack=%p CPU area=%p", teb, teb->Tib.StackBase,
              teb->ChpeV2CpuAreaInfo );
    return STATUS_SUCCESS;
}
#endif

static int runtime_describe_image_info( void *module, SIZE_T size, void **entry,
                                        SECTION_IMAGE_INFORMATION *info )
{
    IMAGE_NT_HEADERS64 *nt = runtime_nt_headers( module );
    IMAGE_NT_HEADERS32 *nt32 = (IMAGE_NT_HEADERS32 *)nt;
    BOOL guest32;

    (void)size;
    if (!nt || nt->Signature != IMAGE_NT_SIGNATURE ||
        (nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC &&
         nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR32_MAGIC))
        return 0;

    guest32 = nt->OptionalHeader.Magic == IMAGE_NT_OPTIONAL_HDR32_MAGIC;
#define IMAGE_FIELD(name) (guest32 ? nt32->OptionalHeader.name : nt->OptionalHeader.name)
    *entry = (char *)module + IMAGE_FIELD(AddressOfEntryPoint);

    memset( info, 0, sizeof(*info) );
    info->TransferAddress = *entry;
    info->MaximumStackSize = IMAGE_FIELD(SizeOfStackReserve);
    info->CommittedStackSize = IMAGE_FIELD(SizeOfStackCommit);
    info->SubSystemType = IMAGE_FIELD(Subsystem);
    info->MajorSubsystemVersion = IMAGE_FIELD(MajorSubsystemVersion);
    info->MinorSubsystemVersion = IMAGE_FIELD(MinorSubsystemVersion);
    info->MajorOperatingSystemVersion = IMAGE_FIELD(MajorOperatingSystemVersion);
    info->MinorOperatingSystemVersion = IMAGE_FIELD(MinorOperatingSystemVersion);
    info->ImageCharacteristics = nt->FileHeader.Characteristics;
    info->DllCharacteristics = IMAGE_FIELD(DllCharacteristics);
    info->Machine = nt->FileHeader.Machine;
    info->ImageContainsCode = TRUE;
    info->ImageFlags = 0;
    if (IMAGE_FIELD(DllCharacteristics) & IMAGE_DLLCHARACTERISTICS_DYNAMIC_BASE)
        info->ImageDynamicallyRelocated = 1;
    info->LoaderFlags = IMAGE_FIELD(LoaderFlags);
    info->ImageFileSize = IMAGE_FIELD(SizeOfImage);
    info->CheckSum = IMAGE_FIELD(CheckSum);
#undef IMAGE_FIELD
    return 1;
}

static int runtime_describe_image( void *module, SIZE_T size, void **entry )
{
    IMAGE_NT_HEADERS64 *nt;
    IMAGE_NT_HEADERS32 *nt32;
    IMAGE_DATA_DIRECTORY *imports;
    BOOL guest32;

    if (!runtime_describe_image_info( module, size, entry, &main_image_info ))
    {
        log_line( "[FAIL] mapped image has no recognized PE optional header" );
        return 0;
    }

    nt = runtime_nt_headers( module );
    nt32 = (IMAGE_NT_HEADERS32 *)nt;
    guest32 = nt->OptionalHeader.Magic == IMAGE_NT_OPTIONAL_HDR32_MAGIC;
#define IMAGE_FIELD(name) (guest32 ? nt32->OptionalHeader.name : nt->OptionalHeader.name)
    imports = guest32 ? &nt32->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT] :
                        &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];

    /* The dynarec sizes its first code arena from this: the heap has a large
     * block to give now, and will not have one later (wow64_box64_dynarec.c). */
    {
        extern size_t wine_nx_box64_image_size __attribute__((weak));

        if (&wine_nx_box64_image_size) wine_nx_box64_image_size = size;
    }
    log_line( "[IMAGE] base=%p size=0x%lx preferred=0x%llx entry_rva=0x%x machine=0x%x",
              module, (unsigned long)size,
              (unsigned long long)IMAGE_FIELD(ImageBase),
              IMAGE_FIELD(AddressOfEntryPoint), nt->FileHeader.Machine );
    {
        const IMAGE_DATA_DIRECTORY *relocs = guest32 ?
            &nt32->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC] :
            &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC];
        enum launcher_address_space needs = launcher_header_address_space( module, min( size, 0x1000 ) );

        log_line( "[IMAGE] subsystem=%u dll_char=0x%x imports=0x%x/0x%x sections=%u relocs=0x%x/0x%x (%s)",
                  IMAGE_FIELD(Subsystem), IMAGE_FIELD(DllCharacteristics),
                  imports->VirtualAddress, imports->Size, nt->FileHeader.NumberOfSections,
                  relocs->VirtualAddress, relocs->Size,
                  needs == LAUNCHER_ADDRESS_LOW ? "fixed-address image" :
                  needs == LAUNCHER_ADDRESS_LOW_LIKELY ? "too few for its code: a fixed-address image" : "relocatable" );
        /* Such a program only works at the address it was linked for. */
        if ((ULONG_PTR)module != (ULONG_PTR)IMAGE_FIELD(ImageBase) &&
            (needs == LAUNCHER_ADDRESS_LOW || needs == LAUNCHER_ADDRESS_LOW_LIKELY))
            log_line( "[IMAGE] this program cannot be moved: linked for 0x%llx, mapped at %p; expect it to crash",
                      (unsigned long long)IMAGE_FIELD(ImageBase), module );
    }
    return 1;
#undef IMAGE_FIELD
}

struct wine_nx_guest_va_peb
{
    unsigned int ctx_id;
    DWORD        child_pid;
    USHORT       machine;
    USHORT       image_characteristics;
    void        *main_module;
    SIZE_T       main_module_size;
    void        *entry_point;
    void        *teb_block;
    size_t       teb_block_size;
    void        *initial_teb;
    PEB         *peb;
    WOW_PEB     *wow_peb;
    ULONG_PTR    user_space_wow_limit;
    void        *user_space_limit;
    void        *working_set_limit;
    void        *ntdll_module;
    void        *child_ldr_init;
    void        *child_rtl_user_thread_start;
    void        *child_exception_dispatcher;
};

struct runtime_guest_child_launch
{
    TEB         *teb;
    unsigned int ctx_id;
    DWORD        child_pid;
    USHORT       machine;
    void        *ntdll_module;
    void        *child_ldr_init;
    void        *child_rtl_user_thread_start;
    void        *child_exception_dispatcher;
};

extern unsigned int wine_nx_virtual_set_guest_ctx( unsigned int ctx_id );
extern DWORD wine_nx_set_current_guest_child_pid( DWORD child_pid );
extern NTSTATUS wine_nx_virtual_alloc_guest_peb_block( struct wine_nx_guest_va_peb *ctx );
extern NTSTATUS wine_nx_virtual_register_guest_context( const struct wine_nx_guest_va_peb *ctx );
extern unsigned int wine_nx_virtual_get_teb_guest_ctx( const TEB *teb, DWORD *child_pid_out,
                                                       USHORT *machine_out, void **ldr_init_out,
                                                       void **rtl_start_out, void **ntdll_out,
                                                       void **exception_dispatcher_out );
extern unsigned int wine_nx_virtual_release_guest_context( unsigned int ctx_id );
extern NTSTATUS wine_nx_prepare_arm64ec_child_ntdll( HMODULE module, void *ec_code_bitmap,
                                                     void **ldr_init_out, void **rtl_user_thread_start_out,
                                                     void **exception_dispatcher_out );
extern NTSTATUS wine_nx_prepare_wow64_native_ntdll_local( HMODULE native, HMODULE guest );
extern NTSTATUS wine_nx_prepare_wow64_child_ntdll( HMODULE native_ntdll, HMODULE guest, ULONG *ldr_init_out,
                                                   ULONG *rtl_user_thread_start_out );
extern void DECLSPEC_NORETURN wine_nx_start_arm64ec_child_thread( PRTL_THREAD_START_ROUTINE entry, void *arg,
                                                                  BOOL suspend, TEB *teb,
                                                                  void *ldr_init, void *rtl_user_thread_start,
                                                                  void *exception_dispatcher );
extern BOOL (*wine_nx_child_thread_start)( PRTL_THREAD_START_ROUTINE, void *, BOOL, TEB * );
extern NTSTATUS wine_nx_thread_spawn_guest_child( HANDLE process_handle, DWORD child_pid,
                                                  const void *guest_ctx, unsigned int ctx_id,
                                                  void *entry_point, void *arg,
                                                  ACCESS_MASK thread_access, OBJECT_ATTRIBUTES *thread_attr,
                                                  ULONG thread_flags, SIZE_T stack_reserve, SIZE_T stack_commit,
                                                  ULONG_PTR stack_limit, HANDLE *thread_handle_out,
                                                  ULONG *thread_id_out );
extern unsigned int horizon_guest_process_create( unsigned int parent_pid, unsigned int guest_ctx_id,
                                                  unsigned short machine, unsigned long long peb_addr,
                                                  unsigned int access, unsigned int *handle_out,
                                                  unsigned int *pid_out );
extern unsigned int horizon_guest_process_inherit_handles( unsigned int parent_pid, unsigned int child_pid,
                                                           unsigned int process_flags,
                                                           const unsigned int *handles, unsigned int handle_count,
                                                           const unsigned int *std_handles, unsigned int std_count );
extern void horizon_guest_process_arm( unsigned int child_pid );
extern void horizon_guest_process_destroy_failed( unsigned int child_pid, unsigned int exit_code );
extern int horizon_guest_process_is_exiting( unsigned int child_pid, unsigned int *exit_code_out );
extern int horizon_guest_process_begin_exit( unsigned int child_pid, unsigned int exclude_tid,
                                             unsigned int exit_code );

static unsigned int runtime_guest_ctx_seq;
static pthread_mutex_t runtime_guest_launch_mutex = PTHREAD_MUTEX_INITIALIZER;
static struct runtime_guest_child_launch runtime_guest_launches[64];
#ifdef WINE_NX_BOX64_INTERPRETER
static pthread_mutex_t runtime_wow64_init_mutex = PTHREAD_MUTEX_INITIALIZER;
static HMODULE runtime_wow64_native_ntdll;
static PEB *runtime_wow64_ldr_peb;
#endif

static void runtime_dup_unicode_string_64( const UNICODE_STRING *src, WCHAR **dst, UNICODE_STRING *out )
{
    SIZE_T max_bytes = src->MaximumLength ? src->MaximumLength : (src->Length ? src->Length + sizeof(WCHAR) : 0);

    out->Length = src->Length;
    out->MaximumLength = max_bytes;
    if (src->Buffer && max_bytes)
    {
        out->Buffer = *dst;
        if (src->Length) memcpy( *dst, src->Buffer, src->Length );
        if (max_bytes > src->Length) memset( (char *)(*dst) + src->Length, 0, max_bytes - src->Length );
        *dst = (WCHAR *)((char *)(*dst) + ((max_bytes + 1) & ~(SIZE_T)1));
    }
    else
    {
        out->Buffer = NULL;
    }
}

static void runtime_dup_unicode_string_32( const UNICODE_STRING *src, WCHAR **dst, UNICODE_STRING32 *out )
{
    SIZE_T max_bytes = src->MaximumLength ? src->MaximumLength : (src->Length ? src->Length + sizeof(WCHAR) : 0);

    out->Length = src->Length;
    out->MaximumLength = max_bytes;
    if (src->Buffer && max_bytes)
    {
        out->Buffer = PtrToUlong( *dst );
        if (src->Length) memcpy( *dst, src->Buffer, src->Length );
        if (max_bytes > src->Length) memset( (char *)(*dst) + src->Length, 0, max_bytes - src->Length );
        *dst = (WCHAR *)((char *)(*dst) + ((max_bytes + 1) & ~(SIZE_T)1));
    }
    else
    {
        out->Buffer = 0;
    }
}

static SIZE_T runtime_unicode_copy_bytes( const UNICODE_STRING *s )
{
    SIZE_T max_bytes = s->MaximumLength ? s->MaximumLength : (s->Length ? s->Length + sizeof(WCHAR) : 0);
    return (s->Buffer && max_bytes) ? ((max_bytes + 1) & ~(SIZE_T)1) : 0;
}

static RTL_USER_PROCESS_PARAMETERS *runtime_clone_process_params( const RTL_USER_PROCESS_PARAMETERS *src )
{
    RTL_USER_PROCESS_PARAMETERS *dst = NULL;
    WCHAR *cursor;
    SIZE_T size;
    NTSTATUS status;

    if (!src) return NULL;
    size = sizeof(*dst)
        + runtime_unicode_copy_bytes( &src->CurrentDirectory.DosPath )
        + runtime_unicode_copy_bytes( &src->DllPath )
        + runtime_unicode_copy_bytes( &src->ImagePathName )
        + runtime_unicode_copy_bytes( &src->CommandLine )
        + runtime_unicode_copy_bytes( &src->WindowTitle )
        + runtime_unicode_copy_bytes( &src->Desktop )
        + runtime_unicode_copy_bytes( &src->ShellInfo )
        + runtime_unicode_copy_bytes( &src->RuntimeInfo )
        + (src->Environment ? src->EnvironmentSize : 0);

    status = NtAllocateVirtualMemory( NtCurrentProcess(), (void **)&dst, 0, &size,
                                      MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE );
    if (status || !dst) return NULL;
    memset( dst, 0, size );
    dst->AllocationSize           = size;
    dst->Size                     = size;
    dst->Flags                    = src->Flags | PROCESS_PARAMS_FLAG_NORMALIZED;
    dst->DebugFlags               = src->DebugFlags;
    dst->ConsoleHandle            = src->ConsoleHandle;
    dst->ConsoleFlags             = src->ConsoleFlags;
    dst->hStdInput                = src->hStdInput;
    dst->hStdOutput               = src->hStdOutput;
    dst->hStdError                = src->hStdError;
    dst->CurrentDirectory.Handle  = src->CurrentDirectory.Handle;
    dst->dwX                      = src->dwX;
    dst->dwY                      = src->dwY;
    dst->dwXSize                  = src->dwXSize;
    dst->dwYSize                  = src->dwYSize;
    dst->dwXCountChars            = src->dwXCountChars;
    dst->dwYCountChars            = src->dwYCountChars;
    dst->dwFillAttribute          = src->dwFillAttribute;
    dst->dwFlags                  = src->dwFlags;
    dst->wShowWindow              = src->wShowWindow;
    dst->ProcessGroupId           = src->ProcessGroupId;

    cursor = (WCHAR *)(dst + 1);
    runtime_dup_unicode_string_64( &src->CurrentDirectory.DosPath, &cursor, &dst->CurrentDirectory.DosPath );
    runtime_dup_unicode_string_64( &src->DllPath, &cursor, &dst->DllPath );
    runtime_dup_unicode_string_64( &src->ImagePathName, &cursor, &dst->ImagePathName );
    runtime_dup_unicode_string_64( &src->CommandLine, &cursor, &dst->CommandLine );
    runtime_dup_unicode_string_64( &src->WindowTitle, &cursor, &dst->WindowTitle );
    runtime_dup_unicode_string_64( &src->Desktop, &cursor, &dst->Desktop );
    runtime_dup_unicode_string_64( &src->ShellInfo, &cursor, &dst->ShellInfo );
    runtime_dup_unicode_string_64( &src->RuntimeInfo, &cursor, &dst->RuntimeInfo );
    if (src->Environment && src->EnvironmentSize)
    {
        dst->Environment = cursor;
        dst->EnvironmentSize = src->EnvironmentSize;
        memcpy( cursor, src->Environment, src->EnvironmentSize );
    }
    return dst;
}

static RTL_USER_PROCESS_PARAMETERS32 *runtime_build_wow64_child_params( const RTL_USER_PROCESS_PARAMETERS *src )
{
    RTL_USER_PROCESS_PARAMETERS32 *dst = NULL;
    WCHAR *cursor;
    SIZE_T size;
    NTSTATUS status;

    if (!src) return NULL;
    size = sizeof(*dst)
        + runtime_unicode_copy_bytes( &src->CurrentDirectory.DosPath )
        + runtime_unicode_copy_bytes( &src->DllPath )
        + runtime_unicode_copy_bytes( &src->ImagePathName )
        + runtime_unicode_copy_bytes( &src->CommandLine )
        + runtime_unicode_copy_bytes( &src->WindowTitle )
        + runtime_unicode_copy_bytes( &src->Desktop )
        + runtime_unicode_copy_bytes( &src->ShellInfo )
        + runtime_unicode_copy_bytes( &src->RuntimeInfo )
        + (src->Environment ? src->EnvironmentSize : 0);

    status = NtAllocateVirtualMemory( NtCurrentProcess(), (void **)&dst, 0x7fffffff, &size,
                                      MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE );
    if (status || !dst) return NULL;
    memset( dst, 0, size );
    dst->AllocationSize           = (ULONG)size;
    dst->Size                     = (ULONG)size;
    dst->Flags                    = src->Flags | PROCESS_PARAMS_FLAG_NORMALIZED;
    dst->DebugFlags               = src->DebugFlags;
    dst->ConsoleHandle            = HandleToULong( src->ConsoleHandle );
    dst->ConsoleFlags             = src->ConsoleFlags;
    dst->hStdInput                = HandleToULong( src->hStdInput );
    dst->hStdOutput               = HandleToULong( src->hStdOutput );
    dst->hStdError                = HandleToULong( src->hStdError );
    dst->CurrentDirectory.Handle  = HandleToULong( src->CurrentDirectory.Handle );
    dst->dwX                      = src->dwX;
    dst->dwY                      = src->dwY;
    dst->dwXSize                  = src->dwXSize;
    dst->dwYSize                  = src->dwYSize;
    dst->dwXCountChars            = src->dwXCountChars;
    dst->dwYCountChars            = src->dwYCountChars;
    dst->dwFillAttribute          = src->dwFillAttribute;
    dst->dwFlags                  = src->dwFlags;
    dst->wShowWindow              = src->wShowWindow;
    dst->ProcessGroupId           = src->ProcessGroupId;

    cursor = (WCHAR *)(dst + 1);
    runtime_dup_unicode_string_32( &src->CurrentDirectory.DosPath, &cursor, &dst->CurrentDirectory.DosPath );
    runtime_dup_unicode_string_32( &src->DllPath, &cursor, &dst->DllPath );
    runtime_dup_unicode_string_32( &src->ImagePathName, &cursor, &dst->ImagePathName );
    runtime_dup_unicode_string_32( &src->CommandLine, &cursor, &dst->CommandLine );
    runtime_dup_unicode_string_32( &src->WindowTitle, &cursor, &dst->WindowTitle );
    runtime_dup_unicode_string_32( &src->Desktop, &cursor, &dst->Desktop );
    runtime_dup_unicode_string_32( &src->ShellInfo, &cursor, &dst->ShellInfo );
    runtime_dup_unicode_string_32( &src->RuntimeInfo, &cursor, &dst->RuntimeInfo );
    if (src->Environment && src->EnvironmentSize)
    {
        dst->Environment = PtrToUlong( cursor );
        dst->EnvironmentSize = (ULONG)src->EnvironmentSize;
        memcpy( cursor, src->Environment, src->EnvironmentSize );
    }
    return dst;
}

static int runtime_register_guest_launch( const struct runtime_guest_child_launch *entry )
{
    unsigned int i;
    int stored = 0;

    pthread_mutex_lock( &runtime_guest_launch_mutex );
    for (i = 0; i < ARRAY_SIZE(runtime_guest_launches); i++)
    {
        if (!runtime_guest_launches[i].teb)
        {
            runtime_guest_launches[i] = *entry;
            stored = 1;
            break;
        }
    }
    pthread_mutex_unlock( &runtime_guest_launch_mutex );
    return stored;
}

static int runtime_take_guest_launch( TEB *teb, struct runtime_guest_child_launch *out )
{
    unsigned int i;
    int found = 0;

    pthread_mutex_lock( &runtime_guest_launch_mutex );
    for (i = 0; i < ARRAY_SIZE(runtime_guest_launches); i++)
    {
        if (runtime_guest_launches[i].teb == teb)
        {
            *out = runtime_guest_launches[i];
            memset( &runtime_guest_launches[i], 0, sizeof(runtime_guest_launches[i]) );
            found = 1;
            break;
        }
    }
    pthread_mutex_unlock( &runtime_guest_launch_mutex );
    return found;
}

static void runtime_remove_guest_launch( TEB *teb )
{
    struct runtime_guest_child_launch unused;
    runtime_take_guest_launch( teb, &unused );
}

static int runtime_image_has_base_relocs( void *module )
{
    IMAGE_NT_HEADERS64 *nt = runtime_nt_headers( module );
    IMAGE_NT_HEADERS32 *nt32 = (IMAGE_NT_HEADERS32 *)nt;
    const IMAGE_DATA_DIRECTORY *relocs;
    DWORD dir_count;

    if (!nt || nt->Signature != IMAGE_NT_SIGNATURE) return 0;
    if (nt->FileHeader.Characteristics & IMAGE_FILE_RELOCS_STRIPPED) return 0;
    if (nt->OptionalHeader.Magic == IMAGE_NT_OPTIONAL_HDR32_MAGIC)
    {
        dir_count = nt32->OptionalHeader.NumberOfRvaAndSizes;
        relocs = &nt32->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC];
    }
    else if (nt->OptionalHeader.Magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC)
    {
        dir_count = nt->OptionalHeader.NumberOfRvaAndSizes;
        relocs = &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC];
    }
    else
    {
        return 0;
    }
    return dir_count > IMAGE_DIRECTORY_ENTRY_BASERELOC && relocs->VirtualAddress != 0 && relocs->Size != 0;
}

#ifdef WINE_NX_BOX64_INTERPRETER
static void runtime_copy_wow64_loader_peb( PEB *dst, const PEB *src )
{
    if (!dst || !src || dst == src) return;
    dst->LdrData            = src->LdrData;
    dst->FastPebLock        = src->FastPebLock;
    dst->TlsBitmap          = src->TlsBitmap;
    dst->TlsExpansionBitmap = src->TlsExpansionBitmap;
    dst->LoaderLock         = src->LoaderLock;
    dst->ProcessHeap        = src->ProcessHeap;
    if (src->KernelCallbackTable)
        dst->KernelCallbackTable = src->KernelCallbackTable;
}

static NTSTATUS runtime_ensure_wow64_initialized( struct wine_nx_guest_va_peb *ctx,
                                                  const UNICODE_STRING *image_name )
{
    extern void *wine_nx_current_teb( void );
    extern void wine_nx_set_active_pe_teb( TEB *teb );
    NTSTATUS status = STATUS_SUCCESS;
    unsigned int prev_ctx;
    struct thread_data *data;
    TEB *saved_teb;
    TEB *saved_active_pe_teb;
    HMODULE native = NULL, shared_guest = NULL;
    void *initialize = NULL, *initialize_process = NULL;
    SIZE_T guest_size = 0;
    static void *wow64_bootstrap_block;
    static RTL_USER_PROCESS_PARAMETERS wow64_bootstrap_params;
    static WCHAR wow64_bootstrap_dll_path[1024];
    RTL_USER_PROCESS_PARAMETERS *src_params;
    const SIZE_T teb_offset = (sizeof(TEB) + 0xfff) & ~(SIZE_T)0xfff;
    const SIZE_T teb32_size = (sizeof(WOW_TEB) + 0xfff) & ~(SIZE_T)0xfff;
    const SIZE_T teb_block_size = teb_offset + teb32_size + page_size;
    SIZE_T block_size = 2 * teb_block_size;
    TEB *bootstrap_teb;
    WOW_TEB *bootstrap_teb32;
    PEB *bootstrap_peb;
    WOW_PEB *bootstrap_wow_peb;

    if (!ctx || !ctx->peb || !ctx->initial_teb || !image_name) return STATUS_INVALID_PARAMETER;

    pthread_mutex_lock( &runtime_wow64_init_mutex );
    if (runtime_wow64_initialize)
    {
        if (runtime_wow64_ldr_peb)
            runtime_copy_wow64_loader_peb( ctx->peb, runtime_wow64_ldr_peb );
        else if (NtCurrentTeb() && NtCurrentTeb()->Peb && NtCurrentTeb()->WowTebOffset)
            runtime_copy_wow64_loader_peb( ctx->peb, NtCurrentTeb()->Peb );
        pthread_mutex_unlock( &runtime_wow64_init_mutex );
        return STATUS_SUCCESS;
    }

    data = get_thread_data();
    saved_teb = data->teb;
    saved_active_pe_teb = (TEB *)wine_nx_current_teb();
    prev_ctx = wine_nx_virtual_set_guest_ctx( 0 );
    if (!wow64_bootstrap_block)
    {
        SIZE_T alloc_size = block_size;
        status = NtAllocateVirtualMemory( NtCurrentProcess(), &wow64_bootstrap_block, 0x7fffffff,
                                          &alloc_size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE );
        if (status || !wow64_bootstrap_block)
        {
            wine_nx_virtual_set_guest_ctx( prev_ctx );
            log_line( "[WOW64] on-demand bootstrap block alloc failed status=%08x", (unsigned)status );
            pthread_mutex_unlock( &runtime_wow64_init_mutex );
            return status ? status : STATUS_NO_MEMORY;
        }
    }

    memset( wow64_bootstrap_block, 0, block_size );
    memset( &wow64_bootstrap_params, 0, sizeof(wow64_bootstrap_params) );
    bootstrap_teb = (TEB *)wow64_bootstrap_block;
    bootstrap_teb32 = (WOW_TEB *)((char *)bootstrap_teb + teb_offset);
    bootstrap_peb = (PEB *)((char *)bootstrap_teb + teb_block_size);
    bootstrap_wow_peb = (WOW_PEB *)((char *)bootstrap_peb + page_size);
    *bootstrap_peb = *ctx->peb;
    bootstrap_peb->EcCodeBitMap = NULL;
    if (ctx->wow_peb) *bootstrap_wow_peb = *ctx->wow_peb;
    src_params = ctx->peb->ProcessParameters;
    if (src_params)
        wow64_bootstrap_params = *src_params;
    {
        static const char fallback_dll_path[] = "C:\\windows\\system32;C:\\windows;C:\\";
        const WCHAR *src_dll_path = NULL;
        SIZE_T copy_bytes = 0;

        if (src_params && src_params->DllPath.Buffer && src_params->DllPath.Length)
        {
            src_dll_path = src_params->DllPath.Buffer;
            copy_bytes = src_params->DllPath.Length;
        }
        else if (saved_teb && saved_teb->Peb && saved_teb->Peb->ProcessParameters &&
                 saved_teb->Peb->ProcessParameters->DllPath.Buffer &&
                 saved_teb->Peb->ProcessParameters->DllPath.Length)
        {
            src_dll_path = saved_teb->Peb->ProcessParameters->DllPath.Buffer;
            copy_bytes = saved_teb->Peb->ProcessParameters->DllPath.Length;
        }
        if (src_dll_path && copy_bytes)
        {
            if (copy_bytes >= sizeof(wow64_bootstrap_dll_path))
                copy_bytes = sizeof(wow64_bootstrap_dll_path) - sizeof(WCHAR);
            memcpy( wow64_bootstrap_dll_path, src_dll_path, copy_bytes );
        }
        else
        {
            SIZE_T i;
            copy_bytes = (sizeof(fallback_dll_path) - 1) * sizeof(WCHAR);
            for (i = 0; i < sizeof(fallback_dll_path) - 1; i++)
                wow64_bootstrap_dll_path[i] = (unsigned char)fallback_dll_path[i];
        }
        wow64_bootstrap_dll_path[copy_bytes / sizeof(WCHAR)] = 0;
        wow64_bootstrap_params.DllPath.Buffer = wow64_bootstrap_dll_path;
        wow64_bootstrap_params.DllPath.Length = (USHORT)copy_bytes;
        wow64_bootstrap_params.DllPath.MaximumLength = (USHORT)(copy_bytes + sizeof(WCHAR));
        bootstrap_peb->ProcessParameters = &wow64_bootstrap_params;
    }

    bootstrap_teb32->Peb = PtrToUlong( bootstrap_wow_peb );
    bootstrap_teb32->Tib.Self = PtrToUlong( bootstrap_teb32 );
    bootstrap_teb32->Tib.ExceptionList = ~0u;
    bootstrap_teb32->Tib.FiberData = 0x1e00;
    bootstrap_teb32->ClientId.UniqueProcess = saved_teb ? HandleToULong( saved_teb->ClientId.UniqueProcess ) : 0;
    bootstrap_teb32->ClientId.UniqueThread = saved_teb ? HandleToULong( saved_teb->ClientId.UniqueThread ) : 0;
    bootstrap_teb32->ActivationContextStackPointer = PtrToUlong( &bootstrap_teb32->ActivationContextStack );
    bootstrap_teb32->ActivationContextStack.FrameListCache.Flink =
        bootstrap_teb32->ActivationContextStack.FrameListCache.Blink =
            PtrToUlong( &bootstrap_teb32->ActivationContextStack.FrameListCache );
    bootstrap_teb32->StaticUnicodeString.Buffer = PtrToUlong( bootstrap_teb32->StaticUnicodeBuffer );
    bootstrap_teb32->StaticUnicodeString.MaximumLength = sizeof(bootstrap_teb32->StaticUnicodeBuffer);
    bootstrap_teb32->RealClientId = bootstrap_teb32->ClientId;
    bootstrap_teb32->GdiBatchCount = PtrToUlong( bootstrap_teb );
    bootstrap_teb32->WowTebOffset = -(LONG)teb_offset;

    bootstrap_teb->Peb = bootstrap_peb;
    bootstrap_teb->Tib.Self = &bootstrap_teb->Tib;
    bootstrap_teb->Tib.ExceptionList = (void *)bootstrap_teb32;
    bootstrap_teb->Tib.FiberData = (void *)0x1e00;
    if (saved_teb)
    {
        bootstrap_teb->Tib.StackBase = saved_teb->Tib.StackBase;
        bootstrap_teb->Tib.StackLimit = saved_teb->Tib.StackLimit;
        bootstrap_teb->ChpeV2CpuAreaInfo = saved_teb->ChpeV2CpuAreaInfo;
    }
    bootstrap_teb->WowTebOffset = (LONG)teb_offset;
    bootstrap_teb->ClientId = saved_teb ? saved_teb->ClientId : make_client_id( 0, 0 );
    bootstrap_teb->RealClientId = bootstrap_teb->ClientId;
    bootstrap_teb->ActivationContextStackPointer = &bootstrap_teb->ActivationContextStack;
    bootstrap_teb->ActivationContextStack.FrameListCache.Flink =
        bootstrap_teb->ActivationContextStack.FrameListCache.Blink =
            &bootstrap_teb->ActivationContextStack.FrameListCache;
    bootstrap_teb->StaticUnicodeString.Buffer = bootstrap_teb->StaticUnicodeBuffer;
    bootstrap_teb->StaticUnicodeString.MaximumLength = sizeof(bootstrap_teb->StaticUnicodeBuffer);

    data->teb = bootstrap_teb;
    wine_nx_set_active_pe_teb( bootstrap_teb );
    status = wine_nx_loader_bootstrap( image_name );
    if (!status)
        status = wine_nx_loader_prepare_wow64( &native, &initialize, &initialize_process, runtime_fex );
    data->teb = saved_teb;
    wine_nx_set_active_pe_teb( saved_active_pe_teb );
    bootstrap_teb->ChpeV2CpuAreaInfo = NULL;

    if (!status)
    {
        status = map_pe_image_with_limit( WINE_NX_RUNTIME_SYSWOW64 "/ntdll.dll", 0x7fffffff,
                                          (void **)&shared_guest, &guest_size, NULL );
        if (!status) status = virtual_relocate_module( shared_guest );
        if (!status && ((ULONG_PTR)shared_guest > 0xffffffff ||
                        guest_size > 0x100000000ULL - (ULONG_PTR)shared_guest))
            status = STATUS_INVALID_ADDRESS;
        if (!status)
            status = wine_nx_prepare_wow64_native_ntdll_local( native, shared_guest );
    }
    wine_nx_virtual_set_guest_ctx( prev_ctx );

    if (!status)
    {
        runtime_wow64_ldr_peb = bootstrap_peb;
        runtime_copy_wow64_loader_peb( ctx->peb, runtime_wow64_ldr_peb );
        runtime_wow64_native_ntdll = native;
        runtime_wow64_process_initialize = initialize_process;
        runtime_wow64_initialize = initialize;
        wine_nx_wow64_thread_start = runtime_start_x86_thread;
        log_line( "[WOW64] on-demand child init ready native=%p guest=%p init=%p",
                  native, shared_guest, initialize );
    }
    else
    {
        log_line( "[WOW64] on-demand child init failed status=%08x", (unsigned)status );
    }
    pthread_mutex_unlock( &runtime_wow64_init_mutex );
    return status;
}
#endif

static BOOL runtime_guest_child_thread_start( PRTL_THREAD_START_ROUTINE entry, void *arg,
                                              BOOL suspend, TEB *teb )
{
    struct runtime_guest_child_launch launch;
    unsigned int exit_code = STATUS_UNSUCCESSFUL;

    if (!runtime_take_guest_launch( teb, &launch ))
    {
        memset( &launch, 0, sizeof(launch) );
        launch.ctx_id = wine_nx_virtual_get_teb_guest_ctx( teb, &launch.child_pid, &launch.machine,
                                                           &launch.child_ldr_init,
                                                           &launch.child_rtl_user_thread_start,
                                                           &launch.ntdll_module,
                                                           &launch.child_exception_dispatcher );
        if (!launch.ctx_id) return FALSE;
        launch.teb = teb;
    }

    wine_nx_virtual_set_guest_ctx( launch.ctx_id );
    wine_nx_set_current_guest_child_pid( launch.child_pid );
    wine_nx_thread_register( 'w', HandleToULong( teb->ClientId.UniqueThread ), teb );

    if (horizon_guest_process_is_exiting( launch.child_pid, &exit_code ))
    {
        NtTerminateThread( GetCurrentThread(), (LONG)exit_code );
        return TRUE;
    }

#ifdef WINE_NX_AMD64
    if (launch.machine == IMAGE_FILE_MACHINE_AMD64)
    {
        wine_nx_start_arm64ec_child_thread( entry, arg, suspend, teb,
                                            launch.child_ldr_init, launch.child_rtl_user_thread_start,
                                            launch.child_exception_dispatcher );
    }
#endif
#ifdef WINE_NX_BOX64_INTERPRETER
    if (launch.machine == IMAGE_FILE_MACHINE_I386 && runtime_wow64_initialize)
    {
        I386_CONTEXT *ctx = get_cpu_area( get_thread_data(), IMAGE_FILE_MACHINE_I386 );
        WOW_TEB *wow_teb = get_wow_teb( teb );
        XMM_SAVE_AREA32 fx = {0};

        if (ctx && wow_teb && (ULONG_PTR)entry <= 0xffffffff && (ULONG_PTR)arg <= 0xffffffff)
        {
            memset( ctx, 0, sizeof(*ctx) );
            ctx->ContextFlags = CONTEXT_I386_ALL;
            ctx->Eax = PtrToUlong( entry );
            ctx->Ebx = PtrToUlong( arg );
            ctx->Esp = wow_teb->Tib.StackBase - 16;
            ctx->Eip = PtrToUlong( launch.child_rtl_user_thread_start );
            ctx->SegCs = 0x23;
            ctx->SegDs = ctx->SegEs = ctx->SegGs = ctx->SegSs = 0x2b;
            ctx->SegFs = 0x53;
            ctx->EFlags = 0x202;
            ctx->FloatSave.ControlWord = 0x27f;
            ctx->FloatSave.TagWord = 0xffff;
            fx.ControlWord = 0x27f;
            fx.MxCsr = 0x1f80;
            memcpy( ctx->ExtendedRegisters, &fx, sizeof(fx) );
            teb->TlsSlots[WOW64_TLS_MAX_NUMBER - 2] = launch.ntdll_module;
            teb->TlsSlots[WOW64_TLS_MAX_NUMBER - 1] = launch.child_ldr_init;
            if (runtime_wow64_process_initialize)
            {
                unsigned int prev_ctx = wine_nx_virtual_set_guest_ctx( 0 );
                exit_code = call_pe_entry_point( runtime_wow64_process_initialize );
                wine_nx_virtual_set_guest_ctx( prev_ctx );
            }
            if (!runtime_wow64_process_initialize || !exit_code) call_pe_entry_point( runtime_wow64_initialize );
        }
    }
#endif

    horizon_guest_process_begin_exit( launch.child_pid,
                                      HandleToULong( teb->ClientId.UniqueThread ),
                                      exit_code ? exit_code : STATUS_UNSUCCESSFUL );
    NtTerminateThread( GetCurrentThread(), exit_code ? exit_code : STATUS_UNSUCCESSFUL );
    return TRUE;
}

NTSTATUS wine_nx_runtime_prepare_guest_child_context( const char *unix_path,
                                                      USHORT machine,
                                                      RTL_USER_PROCESS_PARAMETERS *params,
                                                      struct wine_nx_guest_va_peb *out_ctx,
                                                      SECTION_IMAGE_INFORMATION *out_info )
{
    unsigned int ctx_id;
    unsigned int prev_ctx;
    void *module = NULL;
    void *entry = NULL;
    void *child_ntdll = NULL;
    SIZE_T view_size = 0, ntdll_size = 0;
    ULONG_PTR zero_bits;
    BOOL relocated = FALSE;
    SECTION_IMAGE_INFORMATION child_info;
    RTL_USER_PROCESS_PARAMETERS *cloned_params;
    NTSTATUS status;

    if (!unix_path || !unix_path[0] || !out_ctx || !params) return STATUS_INVALID_PARAMETER;
    if (machine != IMAGE_FILE_MACHINE_I386 && machine != IMAGE_FILE_MACHINE_AMD64)
        return STATUS_INVALID_IMAGE_FORMAT;
#ifndef WINE_NX_BOX64_INTERPRETER
    if (machine == IMAGE_FILE_MACHINE_I386)
        return STATUS_NOT_SUPPORTED;
#endif

    ctx_id = __atomic_add_fetch( &runtime_guest_ctx_seq, 1, __ATOMIC_RELAXED );
    if (!ctx_id) ctx_id = __atomic_add_fetch( &runtime_guest_ctx_seq, 1, __ATOMIC_RELAXED );

    zero_bits = (machine == IMAGE_FILE_MACHINE_I386) ? 0x7fffffff : 0;
    prev_ctx = wine_nx_virtual_set_guest_ctx( ctx_id );
    status = map_pe_image_with_limit( unix_path, zero_bits, &module, &view_size, &relocated );
    wine_nx_virtual_set_guest_ctx( prev_ctx );
    if (status)
    {
        wine_nx_virtual_release_guest_context( ctx_id );
        return status;
    }

    if (!runtime_describe_image_info( module, view_size, &entry, &child_info ) ||
        child_info.Machine != machine)
    {
        wine_nx_virtual_release_guest_context( ctx_id );
        return STATUS_INVALID_IMAGE_FORMAT;
    }

    if (relocated && !runtime_image_has_base_relocs( module ))
    {
        log_line( "[CHILD] rejecting fixed-base mapping conflict path=%s mapped=%p", unix_path, module );
        wine_nx_virtual_release_guest_context( ctx_id );
        return STATUS_CONFLICTING_ADDRESSES;
    }

    if (machine == IMAGE_FILE_MACHINE_I386 &&
        ((ULONG_PTR)module > 0xffffffff || view_size > 0x100000000ULL - (ULONG_PTR)module))
    {
        wine_nx_virtual_release_guest_context( ctx_id );
        return STATUS_INVALID_ADDRESS;
    }

    memset( out_ctx, 0, sizeof(*out_ctx) );
    out_ctx->ctx_id                = ctx_id;
    out_ctx->machine               = machine;
    out_ctx->image_characteristics = child_info.ImageCharacteristics;
    out_ctx->main_module           = module;
    out_ctx->main_module_size      = view_size;
    out_ctx->entry_point           = entry;

    status = wine_nx_virtual_alloc_guest_peb_block( out_ctx );
    if (status)
    {
        wine_nx_virtual_release_guest_context( ctx_id );
        memset( out_ctx, 0, sizeof(*out_ctx) );
        return status;
    }

    prev_ctx = wine_nx_virtual_set_guest_ctx( ctx_id );
    cloned_params = runtime_clone_process_params( params );
    if (!cloned_params)
    {
        wine_nx_virtual_set_guest_ctx( prev_ctx );
        wine_nx_virtual_release_guest_context( ctx_id );
        memset( out_ctx, 0, sizeof(*out_ctx) );
        return STATUS_NO_MEMORY;
    }

    runtime_init_peb_for_image( out_ctx->peb, module, cloned_params, &child_info );
    if (out_ctx->wow_peb)
    {
        RTL_USER_PROCESS_PARAMETERS32 *wow_params = runtime_build_wow64_child_params( cloned_params );
        if (!wow_params)
        {
            wine_nx_virtual_set_guest_ctx( prev_ctx );
            wine_nx_virtual_release_guest_context( ctx_id );
            memset( out_ctx, 0, sizeof(*out_ctx) );
            return STATUS_NO_MEMORY;
        }
        out_ctx->wow_peb->ImageBaseAddress           = PtrToUlong( module );
        out_ctx->wow_peb->ProcessParameters          = PtrToUlong( wow_params );
        out_ctx->wow_peb->NumberOfProcessors         = cpu_count;
        out_ctx->wow_peb->OSMajorVersion             = 10;
        out_ctx->wow_peb->OSMinorVersion             = 0;
        out_ctx->wow_peb->OSBuildNumber              = 19045;
        out_ctx->wow_peb->OSPlatformId               = VER_PLATFORM_WIN32_NT;
        out_ctx->wow_peb->ImageSubSystem             = child_info.SubSystemType;
        out_ctx->wow_peb->ImageSubSystemMajorVersion = child_info.MajorSubsystemVersion;
        out_ctx->wow_peb->ImageSubSystemMinorVersion = child_info.MinorSubsystemVersion;
    }

    if (machine == IMAGE_FILE_MACHINE_AMD64)
    {
        status = map_pe_image_with_limit( WINE_SYSTEM_DIR "/ntdll.dll", 0, &child_ntdll, &ntdll_size, NULL );
        if (!status) status = virtual_relocate_module( child_ntdll );
        if (!status)
            status = wine_nx_prepare_arm64ec_child_ntdll( (HMODULE)child_ntdll, out_ctx->peb->EcCodeBitMap,
                                                          &out_ctx->child_ldr_init,
                                                          &out_ctx->child_rtl_user_thread_start,
                                                          &out_ctx->child_exception_dispatcher );
    }
    else
    {
#ifdef WINE_NX_BOX64_INTERPRETER
        ULONG ldr32 = 0, start32 = 0;

        wine_nx_virtual_set_guest_ctx( prev_ctx );
        status = runtime_ensure_wow64_initialized( out_ctx, &cloned_params->ImagePathName );
        prev_ctx = wine_nx_virtual_set_guest_ctx( ctx_id );
        if (!status)
            status = map_pe_image_with_limit( WINE_NX_RUNTIME_SYSWOW64 "/ntdll.dll", 0x7fffffff,
                                              &child_ntdll, &ntdll_size, NULL );
        if (!status) status = virtual_relocate_module( child_ntdll );
        if (!status && ((ULONG_PTR)child_ntdll > 0xffffffff ||
                        ntdll_size > 0x100000000ULL - (ULONG_PTR)child_ntdll))
            status = STATUS_INVALID_ADDRESS;
        if (!status)
            status = wine_nx_prepare_wow64_child_ntdll( runtime_wow64_native_ntdll, (HMODULE)child_ntdll,
                                                        &ldr32, &start32 );
        if (!status)
        {
            out_ctx->child_ldr_init = ULongToPtr( ldr32 );
            out_ctx->child_rtl_user_thread_start = ULongToPtr( start32 );
        }
#else
        status = STATUS_NOT_SUPPORTED;
#endif
    }
    wine_nx_virtual_set_guest_ctx( prev_ctx );

    if (status)
    {
        wine_nx_virtual_release_guest_context( ctx_id );
        memset( out_ctx, 0, sizeof(*out_ctx) );
        return status;
    }

    out_ctx->ntdll_module = child_ntdll;
    if (out_info) *out_info = child_info;
    return STATUS_SUCCESS;
}

NTSTATUS wine_nx_runtime_spawn_guest_child( const char *unix_path,
                                            USHORT machine,
                                            RTL_USER_PROCESS_PARAMETERS *params,
                                            ACCESS_MASK process_access,
                                            ACCESS_MASK thread_access,
                                            OBJECT_ATTRIBUTES *thread_attr,
                                            ULONG process_flags,
                                            ULONG thread_flags,
                                            const unsigned int *inherit_handles,
                                            unsigned int inherit_handle_count,
                                            HANDLE *process_handle_out,
                                            HANDLE *thread_handle_out,
                                            ULONG *process_id_out,
                                            ULONG *thread_id_out )
{
    struct wine_nx_guest_va_peb child_ctx;
    struct runtime_guest_child_launch launch;
    SECTION_IMAGE_INFORMATION child_info;
    unsigned int proc_handle_val = 0, child_pid = 0, parent_pid = 0;
    unsigned int std_handles[5];
    HANDLE proc_handle = 0, thread_handle = 0;
    ULONG thread_id = 0;
    NTSTATUS status;

    if (!process_handle_out || !thread_handle_out || !process_id_out || !thread_id_out)
        return STATUS_INVALID_PARAMETER;

    status = wine_nx_runtime_prepare_guest_child_context( unix_path, machine, params, &child_ctx, &child_info );
    if (status) return status;

    parent_pid = HandleToULong( NtCurrentTeb()->ClientId.UniqueProcess );
    status = horizon_guest_process_create(
        parent_pid, child_ctx.ctx_id, machine, (unsigned long long)(ULONG_PTR)child_ctx.peb,
        process_access, &proc_handle_val, &child_pid );
    if (status)
    {
        wine_nx_virtual_release_guest_context( child_ctx.ctx_id );
        return status;
    }

    proc_handle = wine_server_ptr_handle( proc_handle_val );
    child_ctx.child_pid = child_pid;

    std_handles[0] = wine_server_obj_handle( params->hStdInput );
    std_handles[1] = wine_server_obj_handle( params->hStdOutput );
    std_handles[2] = wine_server_obj_handle( params->hStdError );
    std_handles[3] = wine_server_obj_handle( params->ConsoleHandle );
    std_handles[4] = wine_server_obj_handle( params->CurrentDirectory.Handle );
    status = horizon_guest_process_inherit_handles(
        parent_pid, child_pid, process_flags, inherit_handles, inherit_handle_count,
        std_handles, ARRAY_SIZE(std_handles) );
    if (status)
    {
        wine_nx_virtual_release_guest_context( child_ctx.ctx_id );
        horizon_guest_process_destroy_failed( child_pid, status );
        NtClose( proc_handle );
        return status;
    }

    status = wine_nx_virtual_register_guest_context( &child_ctx );
    if (status)
    {
        wine_nx_virtual_release_guest_context( child_ctx.ctx_id );
        horizon_guest_process_destroy_failed( child_pid, status );
        NtClose( proc_handle );
        return status;
    }

    memset( &launch, 0, sizeof(launch) );
    launch.teb = (TEB *)child_ctx.initial_teb;
    launch.ctx_id = child_ctx.ctx_id;
    launch.child_pid = child_pid;
    launch.machine = machine;
    launch.ntdll_module = child_ctx.ntdll_module;
    launch.child_ldr_init = child_ctx.child_ldr_init;
    launch.child_rtl_user_thread_start = child_ctx.child_rtl_user_thread_start;
    launch.child_exception_dispatcher = child_ctx.child_exception_dispatcher;

    wine_nx_child_thread_start = runtime_guest_child_thread_start;
    if (!runtime_register_guest_launch( &launch ))
    {
        wine_nx_virtual_release_guest_context( child_ctx.ctx_id );
        horizon_guest_process_destroy_failed( child_pid, STATUS_NO_MEMORY );
        NtClose( proc_handle );
        return STATUS_NO_MEMORY;
    }

    status = wine_nx_thread_spawn_guest_child(
        proc_handle, child_pid, &child_ctx, child_ctx.ctx_id,
        child_ctx.entry_point,
        (machine == IMAGE_FILE_MACHINE_I386) ? (void *)child_ctx.wow_peb : (void *)child_ctx.peb,
        thread_access, thread_attr, thread_flags,
        child_info.MaximumStackSize, child_info.CommittedStackSize,
        (machine == IMAGE_FILE_MACHINE_I386) ? child_ctx.user_space_wow_limit : 0,
        &thread_handle, &thread_id );
    if (status)
    {
        runtime_remove_guest_launch( (TEB *)child_ctx.initial_teb );
        wine_nx_virtual_release_guest_context( child_ctx.ctx_id );
        horizon_guest_process_destroy_failed( child_pid, status );
        NtClose( proc_handle );
        return status;
    }

    horizon_guest_process_arm( child_pid );
    *process_handle_out = proc_handle;
    *thread_handle_out = thread_handle;
    *process_id_out = child_pid;
    *thread_id_out = thread_id;
    log_line( "[CHILD] spawned pid=%u tid=%u machine=0x%x base=%p entry=%p peb=%p",
              child_pid, (unsigned)thread_id, machine, child_ctx.main_module,
              child_ctx.entry_point, child_ctx.peb );
    return STATUS_SUCCESS;
}

/***********************************************************************
 * Leaving the process
 *
 * The homebrew loader takes the process back when main returns, unmaps this
 * program and resets the heap. Pages the graphics driver lent to nvservices are
 * pages the kernel will not let it reset: it gives up with InvalidMemoryState
 * (0xd401) and writes a crash report naming hbl. Ending the process instead is
 * no better, because the loader runs inside the album applet and killing that
 * leaves the system to notice on its own.
 *
 * So the lent pages go back first, by closing the driver session, and the
 * program then leaves the ordinary way.
 */
static void log_step( const char *step )
{
    log_line( "[EXIT] %s", step );
    pthread_mutex_lock( &log_mutex );
    if (log_file) fflush( log_file );
    pthread_mutex_unlock( &log_mutex );
}

/* What the loader had already lent out when this program started: it maps its
 * own NRO out of the heap, so those pages read as borrowed and are its business.
 * Anything lent that is not one of these was lent by this program, and is what
 * the loader will refuse to reset. */
#define LOADER_LENT_MAX 32
static struct { u64 addr, size; } loader_lent[LOADER_LENT_MAX];
static int loader_lent_count;

static int lent_by_loader( u64 addr, u64 size )
{
    int i;

    for (i = 0; i < loader_lent_count; i++)
        if (loader_lent[i].addr == addr && loader_lent[i].size == size) return 1;
    return 0;
}

/* Regions the loader cannot cope with: pages lent to another process, and heap
 * pages carrying an attribute of any kind. The loader reads the next program
 * into the whole heap in one file read, and the kernel maps that buffer into the
 * filesystem process for the length of the call, which it refuses over a page
 * that is not plain memory. Logs them when report is set, saying which were
 * already there when this program started, and returns how many there are; ours
 * come back through mine when it is given. */
static int memory_left_behind_ex( int report, int *mine )
{
    static const char *types[] = { "unmapped", "io", "normal", "code", "code-rw", "heap", "shared", "weird",
                                   "module", "module-rw", "ipc0", "stack", "thread-local", "transfer-iso",
                                   "transfer", "process", "reserved", "ipc1", "ipc3", "kernel-stack", "code-ro",
                                   "code-w" };
    u64 address = 0;
    int lines = 0, regions = 0, ours = 0;

    for (;;)
    {
        MemoryInfo info = {0};
        u32 page_info = 0;

        if (R_FAILED( svcQueryMemory( &info, &page_info, address ) )) break;
        /* The loader's own module pages carry MemAttr_IsPermissionLocked and are
         * its business; the heap is the part it has to be able to use. */
        if ((info.attr & (MemAttr_IsBorrowed | MemAttr_IsIpcMapped | MemAttr_IsDeviceMapped)) ||
            (info.type == MemType_Heap && info.attr))
        {
            const char *type = info.type < sizeof(types) / sizeof(types[0]) ? types[info.type] : "?";
            int loaders = lent_by_loader( info.addr, info.size );

            /* Every one of ours is named: whatever is left is what the next run
             * has to give back, and there is no telling beforehand how many. */
            if (report && (!loaders || lines < 8) && lines < 96)
            {
                /* source/lent_origins.c: what lent it, and from where. */
                extern int wine_nx_lent_origin( uint64_t addr, uint64_t size, char *out, size_t length )
                    __attribute__((weak));
                char origin[512] = "";

                if (!loaders && &wine_nx_lent_origin &&
                    !wine_nx_lent_origin( info.addr, info.size, origin + 2, sizeof(origin) - 2 ))
                    snprintf( origin, sizeof(origin), "; not lent by a call this runtime saw" );
                else if (origin[2]) memcpy( origin, "; ", 2 );
                log_line( "[EXIT] still held: %010llx-%010llx %lluKB %s perm=%x attr=%x%s%s%s%s%s",
                          (unsigned long long)info.addr, (unsigned long long)(info.addr + info.size),
                          (unsigned long long)(info.size / 1024), type,
                          (unsigned)info.perm, (unsigned)info.attr,
                          info.attr & MemAttr_IsDeviceMapped ? " device" : "",
                          info.attr & MemAttr_IsBorrowed ? " borrowed" : "",
                          info.attr & MemAttr_IsUncached ? " uncached" : "",
                          loaders ? " (the loader's)" : "", origin );
                lines++;
            }
            if (!loaders) ours++;
            regions++;
        }
        if (!info.size || info.addr + info.size <= address) break;
        address = info.addr + info.size;
    }
    if (mine) *mine = ours;
    return regions;
}

static int memory_left_behind( int report )
{
    return memory_left_behind_ex( report, NULL );
}

/* Remembers what the loader had lent when this program started, so the end can
 * tell the loader's own pages from the ones this program failed to give back. */
static void note_loader_lent_memory( void )
{
    u64 address = 0;

    loader_lent_count = 0;
    for (;;)
    {
        MemoryInfo info = {0};
        u32 page_info = 0;

        if (R_FAILED( svcQueryMemory( &info, &page_info, address ) )) break;
        if ((info.attr & (MemAttr_IsBorrowed | MemAttr_IsIpcMapped | MemAttr_IsDeviceMapped)) &&
            loader_lent_count < LOADER_LENT_MAX)
        {
            loader_lent[loader_lent_count].addr = info.addr;
            loader_lent[loader_lent_count].size = info.size;
            loader_lent_count++;
        }
        if (!info.size || info.addr + info.size <= address) break;
        address = info.addr + info.size;
    }
}

/* Of what the loader had lent out, what is inside this program's heap: not the
 * loader's own NRO, which lies below the heap, but pages a program before this
 * one left lent, the stack of a thread it left running (the nxvk runtime's USB
 * drives' watcher, 144 KB). They are taken out of the heap before anything is
 * given out (native_heap.c), and named once the log is open. */
#define LEFT_LENT_MAX 8
static struct { u64 addr, size; int kept; } left_lent[LEFT_LENT_MAX];
static int left_lent_count;

static void keep_out_left_lent_memory( void )
{
    extern char *fake_heap_start, *fake_heap_end;
    extern int wine_nx_native_heap_keep_out( uintptr_t address, size_t size );  /* native_heap.c */
    int i;

    for (i = 0; i < loader_lent_count && left_lent_count < LEFT_LENT_MAX; i++)
    {
        u64 addr = loader_lent[i].addr, size = loader_lent[i].size;

        if (addr + size <= (uintptr_t)fake_heap_start || addr >= (uintptr_t)fake_heap_end) continue;
        left_lent[left_lent_count].addr = addr;
        left_lent[left_lent_count].size = size;
        left_lent[left_lent_count].kept = wine_nx_native_heap_keep_out( addr, size );
        left_lent_count++;
    }
}

static void log_left_lent_memory( void )
{
    int i;

    for (i = 0; i < left_lent_count; i++)
        log_line( "[MAP] start-up: %010llx-%010llx, %llu KB of this heap, left lent by the program before "
                  "(a thread it left running?): %s", (unsigned long long)left_lent[i].addr,
                  (unsigned long long)(left_lent[i].addr + left_lent[i].size),
                  (unsigned long long)(left_lent[i].size / 1024),
                  left_lent[i].kept > 0 ? "kept out of the heap" :
                  left_lent[i].kept < 0 ? "the heap had already given it out, and may fault there" :
                  "not where the heap gives out blocks" );
    if (left_lent_count)
        log_line( "[MAP] start-up: what the program before left may still be running; if anything fails, "
                  "close Autorun from the HOME menu and start it again" );
}

/* The whole address space, to compare what this program leaves behind with what
 * it was given: the loader undoes its own mappings when the program returns,
 * and refuses when a region is not in the state it expects. */
static void log_memory_map( const char *when )
{
    static const char *types[] = { "unmapped", "io", "normal", "code", "code-rw", "heap", "shared", "weird",
                                   "module", "module-rw", "ipc0", "stack", "thread-local", "transfer-iso",
                                   "transfer", "process", "reserved", "ipc1", "ipc3", "kernel-stack", "code-ro",
                                   "code-w" };
    u64 address = 0, heap_base = 0, heap_size = 0;
    int lines = 0;

    svcGetInfo( &heap_base, InfoType_HeapRegionAddress, CUR_PROCESS_HANDLE, 0 );
    svcGetInfo( &heap_size, InfoType_HeapRegionSize, CUR_PROCESS_HANDLE, 0 );
    log_line( "[MAP] %s: heap region %010llx+%lluKB", when, (unsigned long long)heap_base,
              (unsigned long long)(heap_size / 1024) );
    for (;;)
    {
        MemoryInfo info = {0};
        u32 page_info = 0;

        if (R_FAILED( svcQueryMemory( &info, &page_info, address ) )) break;
        if (info.type != MemType_Unmapped && lines < 40)
        {
            const char *type = info.type < sizeof(types) / sizeof(types[0]) ? types[info.type] : "?";

            log_line( "[MAP] %s: %010llx-%010llx %s perm=%x attr=%x", when, (unsigned long long)info.addr,
                      (unsigned long long)(info.addr + info.size), type, (unsigned)info.perm, (unsigned)info.attr );
            lines++;
        }
        if (!info.size || info.addr + info.size <= address) break;
        address = info.addr + info.size;
    }
}

/* Says how much is lent away at a point in the start-up, so the step that lends
 * it can be told apart from the ones that do not. */
static void log_lent_memory( const char *after )
{
    u64 address = 0, total = 0;
    int regions = 0;

    for (;;)
    {
        MemoryInfo info = {0};
        u32 page_info = 0;

        if (R_FAILED( svcQueryMemory( &info, &page_info, address ) )) break;
        if (info.attr & (MemAttr_IsBorrowed | MemAttr_IsIpcMapped | MemAttr_IsDeviceMapped))
        {
            regions++;
            total += info.size;
        }
        if (!info.size || info.addr + info.size <= address) break;
        address = info.addr + info.size;
    }
    log_line( "[MEM] after %s: %d regions lent away, %llu KB", after, regions, (unsigned long long)(total / 1024) );
}

/* A line the card has before the next step runs: the flusher thread is gone by
 * the time these are written, so a step that never returns would otherwise take
 * its own account of itself with it. */
static void log_flushed( const char *fmt, ... )
{
    char line[320];
    va_list args;

    va_start( args, fmt );
    vsnprintf( line, sizeof(line), fmt, args );
    va_end( args );
    log_line( "%s", line );
    pthread_mutex_lock( &log_mutex );
    if (log_file) fflush( log_file );
    pthread_mutex_unlock( &log_mutex );
}

static int device_regions( void );

/* Mesa says which driver session it is closing; on the card before the next one
 * starts, so a log that stops names the one that did not come back. The count
 * is what the stage before it left, which is how much each one gave back. */
static void log_graphics_step( const char *what )
{
    char line[96];

    snprintf( line, sizeof(line), "closing the %s session, %d pages still with the GPU",
              what, device_regions() );
    log_step( line );
}

/* Heap pages the GPU still has: Mesa registers its buffers with nvservices, and
 * the game that owned them is gone without giving them back. */
static int device_regions( void )
{
    u64 address = 0;
    int regions = 0;

    for (;;)
    {
        MemoryInfo info = {0};
        u32 page_info = 0;

        if (R_FAILED( svcQueryMemory( &info, &page_info, address ) )) break;
        if (info.attr & MemAttr_IsDeviceMapped) regions++;
        if (!info.size || info.addr + info.size <= address) break;
        address = info.addr + info.size;
    }
    return regions;
}

/* The screen's own buffers: libnx registers the text console's and Wine's
 * framebuffer with the graphics driver, so each is heap the GPU holds and each
 * counts as one open of the driver session. Nothing may draw afterwards. */
static void release_screen_buffers( void )
{
    pthread_mutex_lock( &wine_nx_fb_mutex );
    if (wine_nx_fb_ready)
    {
        framebufferClose( &wine_nx_fb );
        wine_nx_fb_ready = 0;
        wine_nx_fb_pending_bits = NULL;
        wine_nx_fb_pending_stride = 0;
        wine_nx_fb_pending_dirty = 0;
        log_line( "[EXIT] framebuffer closed" );
    }
    if (wine_nx_console_active)
    {
        consoleExit( NULL );
        wine_nx_console_active = 0;
    }
    /* A program's OpenGL or Vulkan surface that was never destroyed left its
     * images with the display, which holds them -- and through them the driver's
     * buffers -- until the window they were configured on lets them go. */
    nwindowReleaseBuffers( nwindowGetDefault() );
    pthread_mutex_unlock( &wine_nx_fb_mutex );
}

/* A step of the closing that waits on something outside this program, run on a
 * thread of its own so that it cannot take the way out with it: libnx waits
 * inside the driver close for nvservices to unmap the transfer memory, and that
 * wait has no end -- build 161 stopped there and the console never came back.
 * A step that does not finish now costs its few seconds and a line in the log,
 * and the thread it was left on shows in what is still lent out. */
struct closing_step
{
    void (*run)( void );
    volatile int done;
};

static void *closing_step_thread( void *arg )
{
    struct closing_step *step = arg;

    step->run();
    __atomic_store_n( &step->done, 1, __ATOMIC_RELEASE );
    return NULL;
}

/* Returns whether the step ran to the end within seconds. */
static int run_closing_step( void (*run)( void ), int seconds, const char *what )
{
    struct closing_step *step = calloc( 1, sizeof(*step) );  /* left behind if it hangs */
    pthread_t thread;
    int i;

    if (!step) return 0;
    step->run = run;
    log_flushed( "[EXIT] %s", what );
    if (pthread_create( &thread, NULL, closing_step_thread, step ))
    {
        log_flushed( "[EXIT] no thread to %s on", what );
        free( step );
        return 0;
    }
    for (i = 0; i < seconds * 20 && !__atomic_load_n( &step->done, __ATOMIC_ACQUIRE ); i++)
        svcSleepThread( 50000000LL );
    if (!__atomic_load_n( &step->done, __ATOMIC_ACQUIRE ))
    {
        log_flushed( "[EXIT] %s did not finish in %d s", what, seconds );
        return 0;
    }
    pthread_join( thread, NULL );
    free( step );
    return 1;
}

static void close_sockets( void )
{
    socketExit();
}

/* Closing the last nvdrv session is what makes nvservices give a process's
 * buffers back, and it is also what returns the driver's own 8 MB transfer
 * memory, which comes out of this heap. libnx counts the opens -- the text
 * console, Wine's framebuffer and Mesa each took one -- and ignores a close once
 * the count is at zero, so this closes it more often than it was opened. */
static void close_graphics_driver( void )
{
    int i;

    for (i = 0; i < 16; i++) nvExit();
}

/* mesa-switch (u_queue.c): Mesa's worker threads, which take 8 MB stacks of
 * heap on this platform (u_thread.c), and are ended and joined the way its own
 * atexit handler ends them. */
static void stop_mesa_workers( void )
{
    extern void util_queue_kill_all_threads( void ) __attribute__((weak));

    if (&util_queue_kill_all_threads) util_queue_kill_all_threads();
}

/* Gives the graphics driver's pages back: the buffers of the screen, then the
 * driver taken apart object by object, then the session itself. */
static void release_lent_memory( void )
{
    /* mesa-switch (nouveau_horizon_runtime.c): closes the driver sessions
     * whatever still holds them, which is the only way left once the program
     * that owned the buffers has gone without freeing them. */
    extern void nouveau_horizon_runtime_shutdown( void (*step)( const char *what ) ) __attribute__((weak));
    int before = device_regions(), i;

    /* The screen first: the text console and Wine's framebuffer are buffers of
     * libnx's own, registered with the driver, and each holds one open. */
    release_screen_buffers();
    log_flushed( "[QUIT] the screen gave its buffers back: %d pages with the GPU, was %d",
                 device_regions(), before );
    if (&nouveau_horizon_runtime_shutdown) nouveau_horizon_runtime_shutdown( log_graphics_step );
    log_flushed( "[QUIT] the driver was taken apart: %d pages with the GPU, was %d",
                 device_regions(), before );
    run_closing_step( close_graphics_driver, 5, "closing the driver session" );
    /* nvservices unmaps on its own, a moment after the session closes. */
    for (i = 0; i < 40 && device_regions(); i++) svcSleepThread( 50000000LL );
    log_flushed( "[QUIT] graphics driver closed: %d pages held by the GPU, was %d",
                 device_regions(), before );
}

/* The graphics driver's buffers are marked uncached while it has them, by
 * libnx's nvMapCreate, and the mark is taken off again by nvMapClose. The
 * program that owned them never got that far, and closing the driver's session
 * gives the pages back without touching the mark. It has to go: the loader reads
 * the next program into the whole heap in one file read, and the kernel refuses
 * to lend the filesystem process a buffer with a marked page anywhere in it --
 * InvalidCurrentMemory, which the loader then stops the console with. Returns
 * how many it could not clear. */
static int clear_heap_attributes( void )
{
    u64 address = 0, bytes = 0;
    int cleared = 0, refused = 0;

    for (;;)
    {
        MemoryInfo info = {0};
        u32 page_info = 0;

        if (R_FAILED( svcQueryMemory( &info, &page_info, address ) )) break;
        if (info.type == MemType_Heap && (info.attr & MemAttr_IsUncached))
        {
            if (R_SUCCEEDED( svcSetMemoryAttribute( (void *)(uintptr_t)info.addr, info.size,
                                                    MemAttr_IsUncached, 0 ) ))
            {
                bytes += info.size;
                cleared++;
            }
            else refused++;
        }
        if (!info.size || info.addr + info.size <= address) break;
        address = info.addr + info.size;
    }
    if (cleared || refused)
        log_flushed( "[QUIT] %d uncached heap regions made plain again, %lluKB, %d refused",
                     cleared, (unsigned long long)(bytes / 1024), refused );
    return refused;
}

/* Gives the pages back and says what is left; nonzero when the loader will
 * still refuse to clean up. */
static int leave_cleanly( void )
{
    int left, after;

    /* Its threads hold heap pages, and the next program must not find the
     * exit held. */
    wine_nx_home_flush_stop( "leaving" );
    left = memory_left_behind( 0 );

    wine_nx_saltynx_stop();
    wine_nx_runtime_log_flush();
#ifdef WINE_NX_USB_STORAGE
    /* The USB drives' watcher is a thread, and a thread outlives the program
     * that leaves it running (usb_storage.c). The nxvk runtime handed over to
     * the card's own this way with it still running: the card's runtime found
     * USB taken, and its first large block, laid over the thread's stack,
     * faulted as the launcher came up. */
    {
        extern int wine_nx_usb_stop(void);

        if (wine_nx_usb_stop())
        {
            after = memory_left_behind( 0 );
            log_line( "[EXIT] USB drives' watcher ended: %d regions lent, was %d", after, left );
            left = after;
        }
    }
#endif
    /* Services opened for the whole run hold heap pages of their own: the
     * sockets take a transfer memory at start-up and nothing ever gave it back.
     * Close them and say what each one returns, so the one that matters shows. */
    socketExit();
    after = memory_left_behind( 0 );
    log_line( "[EXIT] sockets closed: %d regions lent, was %d", after, left );
    left = after;
    stop_log_flusher();
    wine_nx_sd_ahead_stop();
    after = memory_left_behind( 0 );
    log_line( "[EXIT] flusher thread ended, and the one that reads ahead: %d regions lent, was %d", after, left );
    left = after;
    log_memory_map( "exit" );
    log_step( "leaving through the loader" );
    return left;
}

/***********************************************************************
 * Returning to the launcher
 *
 * Horizon cannot end one thread from another, so each ends itself at its next
 * system call, and the main thread jumps back to where it started the program.
 * With every thread gone and every service closed, the loader can take the
 * process back and start this program again, which opens the launcher.
 */
volatile int wine_nx_quit_requested;
/* libnx's weak default is 0: when this program ends, leave through the loader.
 * 1 closes the application itself, the way the HOME menu closes it. Set at the
 * end of return_to_launcher, so only the way out chooses it. */
u32 __nx_applet_exit_mode = 0;
static jmp_buf quit_jump;
static int quit_jump_ready;
static char own_nro[512];

static int launcher_schedule_restart(void)
{
    return envHasNextLoad() && R_SUCCEEDED( envSetNextLoad( RUNTIME_DIR "/wine-nx-runtime.nro",
                                                           RUNTIME_DIR "/wine-nx-runtime.nro" ) );
}

/* Called wherever a thread can leave off what it is doing. Never returns while
 * a quit is under way: the thread it is called on ends, or, for the one that
 * started the program, unwinds to main. */
static volatile int quit_go;        /* the parked threads may end */
static volatile int quit_parked;    /* how many of them are waiting to hear */
/* libnx has no pthread_detach, so a thread's stack is given back only when it is
 * joined. Each one that ends leaves itself here to be joined. */
#define QUIT_JOIN_MAX 256
static pthread_t quit_joinable[QUIT_JOIN_MAX];
static volatile int quit_joinable_count;

/* A thread that has stopped where it can be ended waits here. It ends only once
 * every one of the program's threads has arrived: a thread ended while another
 * is still running takes a lock or a buffer with it, and the program is left
 * unable to go on. If they do not all arrive, they all carry on instead. */
void wine_nx_quit_point( void )
{
    unsigned int left = 0;
    int i;

    if (!wine_nx_quit_requested) return;
    if (!quit_jump_ready || !log_main_thread_set || !pthread_equal( pthread_self(), log_main_thread ))
    {
        int waited;

        wine_nx_thread_parked( 1 );
        __atomic_add_fetch( &quit_parked, 1, __ATOMIC_SEQ_CST );
        /* Bounded: if the thread that started the program never gets to decide,
         * this one goes back to what it was doing rather than wait for ever. */
        for (waited = 0; wine_nx_quit_requested && !quit_go && waited < 1600; waited++)
            svcSleepThread( 5000000LL );
        if (quit_go)
        {
            int slot = __atomic_fetch_add( &quit_joinable_count, 1, __ATOMIC_SEQ_CST );

            if (slot < QUIT_JOIN_MAX) quit_joinable[slot] = pthread_self();
            if (wine_nx_thread_unregister) wine_nx_thread_unregister();
            pthread_exit( NULL );
        }
        __atomic_sub_fetch( &quit_parked, 1, __ATOMIC_SEQ_CST );
        wine_nx_thread_parked( 0 );
        return;
    }
    /* The thread that started the program waits here, inside the system call it
     * was making, for the others to park. */
    for (i = 0; i < 500; i++)
    {
        left = wine_nx_threads_program();
        if ((int)left <= __atomic_load_n( &quit_parked, __ATOMIC_SEQ_CST )) break;
        wine_nx_threads_wake();
        svcSleepThread( 10000000LL );
    }
    log_line( "[QUIT] %d of the program's %u threads parked after %d ms",
              __atomic_load_n( &quit_parked, __ATOMIC_SEQ_CST ), left, i * 10 );
    if ((int)left > __atomic_load_n( &quit_parked, __ATOMIC_SEQ_CST ))
    {
        /* Not all of them: nothing has ended, so the program carries on. */
        wine_nx_threads_report_unparked();
        __atomic_store_n( (int *)&wine_nx_quit_requested, 0, __ATOMIC_SEQ_CST );
        log_line( "[QUIT] not all of them stopped; the program keeps running" );
        return;
    }
    __atomic_store_n( (int *)&quit_go, 1, __ATOMIC_SEQ_CST );
    for (i = 0; i < 200 && wine_nx_threads_program(); i++) svcSleepThread( 10000000LL );
    log_line( "[QUIT] %u of the program's threads left after letting them end", wine_nx_threads_program() );
    quit_jump_ready = 0;
    longjmp( quit_jump, 1 );
}

/* + and - held together. The threads take it from here. */
void wine_nx_request_quit( const char *why )
{
    if (__atomic_exchange_n( (int *)&wine_nx_quit_requested, 1, __ATOMIC_SEQ_CST )) return;
    log_line( "[QUIT] %s; ending %u threads to return to the launcher", why, wine_nx_threads_other() );
    wine_nx_threads_wake();
}

/* Wine calls this where it used to park after the program it ran terminated.
 * It cannot return to main from there, so the kernel ends the process. */
void wine_nx_leave_process( const char *why )
{
    log_line( "[EXIT] %s; returning to the launcher", why );
    if (wine_nx_xinput_vibration_stop) wine_nx_xinput_vibration_stop();
    /* The same road as the chord: the threads stop, this one parks with them if
     * it is not the one that started the program, and that one takes over. */
    wine_nx_request_quit( why );
    wine_nx_quit_point();
    /* Only here when the threads would not all stop, or there is no way back to
     * main: close as before, which the loader survives but does not like. */
    log_line( "[EXIT] the launcher cannot be reached from here; closing" );
    leave_cleanly();
    svcExitProcess();
    __builtin_unreachable();
}

/* Every thread the program left has to end before the loader takes over. Waits
 * for them, closes what the runtime opened, and asks the loader for this
 * program again, with no arguments, which is what opens the launcher. */
/***********************************************************************
 * Thread-local pages
 *
 * The kernel keeps each thread's local storage in a page it maps itself, eight
 * threads to a page, and places a new page at random in the code region when a
 * new thread finds no free slot. The program's memory is reserved in this
 * process's bookkeeping only, so to the kernel it is free, and on a 32-bit
 * address space the random search often lands in it: The Sims 2 had a page put
 * in the middle of 4 MB it had reserved, could not commit the 4 MB, and wrote
 * through them anyway. An empty page is given back and a new thread takes a
 * slot in an existing page first, so once the program's image is mapped
 * placeholder threads fill every slot the process can have, one per page stays
 * behind to keep its page, and those pages are taken out of the program's
 * reservations. Threads made later take slots in pages already out of its way.
 */
#define TLS_PLACEHOLDERS_MAX 96   /* Horizon's thread limit for an application */

static Thread tls_threads[TLS_PLACEHOLDERS_MAX];
int wine_nx_tls_filling;
static unsigned long long tls_page[TLS_PLACEHOLDERS_MAX];
static unsigned char tls_keep[TLS_PLACEHOLDERS_MAX];
static unsigned int tls_count;
static s32 tls_trimmed;
static s32 tls_wake[TLS_PLACEHOLDERS_MAX];
static unsigned char tls_given[TLS_PLACEHOLDERS_MAX];
static unsigned char tls_closed[TLS_PLACEHOLDERS_MAX];
static Mutex tls_give_mutex;

#define TLS_GIVE_WAIT_NS 50000000LL

static void tls_wait_word( s32 *word )
{
    while (!__atomic_load_n( word, __ATOMIC_ACQUIRE ))
        svcWaitForAddress( word, ArbitrationType_WaitIfEqual, 0, -1 );
}

static void tls_wake_word( s32 *word )
{
    __atomic_store_n( word, 1, __ATOMIC_RELEASE );
    svcSignalToAddress( word, SignalType_Signal, 0, -1 );
}

static void tls_placeholder( void *arg )
{
    unsigned int index = (unsigned int)(uintptr_t)arg;

    __atomic_store_n( &tls_page[index], (unsigned long long)(uintptr_t)armGetTls() & ~0xfffull,
                      __ATOMIC_RELEASE );
    tls_wait_word( &tls_trimmed );
    if (!__atomic_load_n( &tls_keep[index], __ATOMIC_ACQUIRE )) return;
    tls_wait_word( &tls_wake[index] );
}

static int tls_close_if_ended( unsigned int index, s64 timeout )
{
    if (R_FAILED( waitSingleHandle( tls_threads[index].handle, timeout ) )) return 0;
    threadClose( &tls_threads[index] );
    tls_closed[index] = 1;
    return 1;
}

unsigned int wine_nx_tls_give_place( void )
{
    unsigned int i, j, left = 0, freed = 0;

    mutexLock( &tls_give_mutex );
    for (i = 0; i < tls_count && !freed; i++)
        if (tls_keep[i] && tls_given[i] && !tls_closed[i]) freed = tls_close_if_ended( i, 0 );
    for (i = 0; i < tls_count && !freed; i++)
    {
        if (!tls_keep[i] || tls_given[i]) continue;
        __atomic_store_n( &tls_given[i], 1, __ATOMIC_RELEASE );
        tls_wake_word( &tls_wake[i] );
        freed = tls_close_if_ended( i, TLS_GIVE_WAIT_NS );
        if (!freed) log_line( "[TLS] page holder %u has not ended yet; its place comes later", i );
        break;
    }
    if (freed)
    {
        for (j = 0; j < tls_count; j++)
            if (tls_keep[j] && !tls_closed[j]) left++;
        log_line( "[TLS] a page holder gave its place to a new thread; %u holders left", left );
    }
    mutexUnlock( &tls_give_mutex );
    return freed;
}

static void hold_thread_local_pages( void )
{
    extern unsigned int horizon_drop_thread_local_pages( unsigned int *found );
    unsigned int i, j, kept = 0, found = 0, dropped;
    Result rc = 0;

    /* The creation the loop ends at is refused on purpose: the [TLS] line
     * below says so, and __wrap_svcCreateThread does not log it as a failure. */
    __atomic_store_n( &wine_nx_tls_filling, 1, __ATOMIC_RELEASE );
    for (i = 0; i < TLS_PLACEHOLDERS_MAX; i++)
    {
        /* 0x3b, the lowest priority an application may give a thread on cores
         * 0 to 2 -- 0x3f is core 3's, and build 238 was refused all 96. All
         * they do is wait. Their stacks are libnx's, mapped where it keeps
         * stacks, clear of the program's memory. */
        if (R_FAILED( rc = threadCreate( &tls_threads[i], tls_placeholder, (void *)(uintptr_t)i, NULL, 0x2000, 0x3b, -2 ) ))
            break;
        if (R_FAILED( threadStart( &tls_threads[i] ) ))
        {
            threadClose( &tls_threads[i] );
            break;
        }
        while (!__atomic_load_n( &tls_page[i], __ATOMIC_ACQUIRE )) svcSleepThread( 100000 );
    }
    __atomic_store_n( &wine_nx_tls_filling, 0, __ATOMIC_RELEASE );
    tls_count = i;
    for (i = 0; i < tls_count; i++)
    {
        for (j = 0; j < i; j++)
            if (tls_keep[j] && tls_page[j] == tls_page[i]) break;
        if (j == i)
        {
            tls_keep[i] = 1;
            kept++;
        }
    }
    tls_wake_word( &tls_trimmed );
    for (i = 0; i < tls_count; i++)
    {
        if (tls_keep[i]) continue;
        threadWaitForExit( &tls_threads[i] );
        threadClose( &tls_threads[i] );
    }
    dropped = horizon_drop_thread_local_pages( &found );
    log_line( "[TLS] %u placeholder threads (the next refused: rc=%#x), %u kept to hold a thread-local page "
              "each; of %u such pages below 4 GB, %u were inside the program's reserved memory and were taken "
              "out of it", tls_count, rc, kept, found, dropped );
}

/* Before the loader takes the process back: the placeholders' stacks are on
 * the heap it resets. */
static void release_thread_local_pages( void )
{
    unsigned int i;

    if (!tls_count) return;
    for (i = 0; i < tls_count; i++)
        if (tls_keep[i]) tls_wake_word( &tls_wake[i] );
    mutexLock( &tls_give_mutex );
    for (i = 0; i < tls_count; i++)
    {
        if (!tls_keep[i] || tls_closed[i]) continue;
        tls_closed[i] = 1;
        threadWaitForExit( &tls_threads[i] );
        threadClose( &tls_threads[i] );
    }
    tls_count = 0;
    mutexUnlock( &tls_give_mutex );
}

/* Autorun's components setup (tools/autorun_setup.c): what wineboot registers
 * on a computer -- DirectShow, DirectX Media Objects, the MP3 decoder -- run
 * once before the first program on a card, and again when a build raises the
 * version. The mark is kept with the registry it wrote to, so a card whose
 * registry was reset runs it again. */
#define COMPONENTS_VERSION 2
#define COMPONENTS_SETUP   WINE_NX_RUNTIME_WINDOWS "/autorun-setup.exe"
#define COMPONENTS_DONE    WINE_NX_RUNTIME_ROOT "/registry/components-2.done"
static int runtime_components_run;
/* The program this runtime started, for game_fixes_finish when it ends. */
static char runtime_program[512];
static int runtime_forwarded_launch;

/* The exit code the program gave NtTerminateProcess (dlls/ntdll/unix/process.c);
 * ~0 while it has not ended by itself. */
unsigned int wine_nx_program_exit_code = ~0u;

/* The components setup takes the program's place when it has not run on this
 * card; the program goes to run-next.txt, which the runtime started again
 * afterwards picks up. Only when this runtime can start itself again, so the
 * program is not left waiting for the next time Autorun is opened. */
static void run_components_first( char *target, size_t size )
{
    const char *name = strrchr( target, '/' );

    if (!access( COMPONENTS_DONE, F_OK ) || access( COMPONENTS_SETUP, F_OK )) return;
    if (!strcasecmp( target, COMPONENTS_SETUP )) return;
    if (!envHasNextLoad() || !own_nro[0])
    {
        log_line( "[SETUP] Windows components not set up yet; this loader cannot start Autorun again, so "
                  "%s goes first", name ? name + 1 : target );
        return;
    }
    if (!run_next_push( target ))
    {
        log_line( "[SETUP] could not write run-next.txt; the components setup waits for the next program" );
        return;
    }
    log_line( "[SETUP] first program on this card: setting up Windows components before %s",
              name ? name + 1 : target );
    snprintf( target, size, "%s", COMPONENTS_SETUP );
    runtime_components_run = 1;
}

/***********************************************************************
 * Closing from the HOME menu (home_flush.c)
 */
static void home_flush_log( const char *line )
{
    log_line( "%s", line );
}

/* Bounded, as everything on that way: a thread stopped with the log's lock
 * holds it for good. */
static void home_flush_log_flush( void )
{
    if (!log_lock_bounded()) return;
    if (log_file) fflush( log_file );
    if (game_log_file) fflush( game_log_file );
    pthread_mutex_unlock( &log_mutex );
}

/* Once nothing starts the process again before the program: an application's
 * only, the album's HOME button being another matter. */
static void runtime_home_flush_start( void )
{
    static const struct home_flush_hooks hooks = { home_flush_log, home_flush_log_flush };

    if (!runtime_home_flush || appletGetAppletType() != AppletType_Application) return;
    if (wine_nx_home_flush_start( &hooks, HOME_FLUSH_BUDGET_MS ))
        log_line( "[HOME] watching for a close from the HOME menu: what is held goes to the card first (home-flush)" );
}

/* mesa_cache_queue.c: what Mesa's shader cache still has to write. */
extern int wine_nx_mesa_cache_write_out __attribute__((weak));
extern unsigned int wine_nx_mesa_cache_puts __attribute__((weak));
extern unsigned int wine_nx_mesa_cache_failed __attribute__((weak));
extern int wine_nx_mesa_cache_stalled __attribute__((weak));
extern unsigned int wine_nx_mesa_cache_drain( unsigned int limit_ms, unsigned int *waited_ms ) __attribute__((weak));
#define RUNTIME_MESA_CACHE_DRAIN_MS 15000

/* The shaders Mesa's cache queue still holds, written to the card before its
 * workers are ended and the queue with them: they are the next run's
 * (mesa_cache_queue.c, from qret/autorun ed312528). The program's threads are
 * gone, so the disk$ workers have the cores; a few seconds at most. */
static void write_out_mesa_cache( void )
{
    unsigned int waited, left, given;

    if (!&wine_nx_mesa_cache_drain) return;
    given = __atomic_load_n( &wine_nx_mesa_cache_puts, __ATOMIC_RELAXED );
    left = wine_nx_mesa_cache_drain( RUNTIME_MESA_CACHE_DRAIN_MS, &waited );
    if (!wine_nx_mesa_cache_write_out)
    {
        if (left)
            log_flushed( "[MESA] shader cache: %u of the %u shader(s) given to it still queued, left to Mesa's "
                         "workers being ended (shader-cache-written-at-exit off, as before)", left, given );
        return;
    }
    if (!waited)
        log_flushed( "[MESA] shader cache: all %u shader(s) given to it written before the exit (%u of them there "
                     "already or refused)", given, __atomic_load_n( &wine_nx_mesa_cache_failed, __ATOMIC_RELAXED ) );
    else if (!left)
        log_flushed( "[MESA] shader cache: the last of the %u shader(s) given to it written in %u ms before Mesa's "
                     "workers end (shader-cache-written-at-exit)", given, waited );
    else
        log_flushed( "[MESA] shader cache: %u of the %u shader(s) given to it still queued after %u ms%s; Mesa's "
                     "workers end without them (shader-cache-written-at-exit)", left, given, waited,
                     &wine_nx_mesa_cache_stalled && wine_nx_mesa_cache_stalled ?
                     ", none written in the last 3 s -- Mesa's workers are not writing" : "" );
}

static int return_to_launcher( void )
{
    int i, still_lent = 0;
    unsigned int refused_mappings = 0;

    /* A close from HOME from here on leaves Mesa's queue to this way out. */
    wine_nx_home_flush_quitting();

    __atomic_store_n( &wine_nx_overlay_poll_armed, 0, __ATOMIC_RELEASE );
    /* The log's flusher and the stall watch end first. Every 100 ms the flusher
     * also ran the overlay's poll, Carafe's loading screen (which redraws
     * through the compositor and puts the cursor back) and its menu, the
     * thread balance, and the registry's and the card's writes: all of it went
     * on while this took the compositor, Mesa, the fonts and the program's
     * memory away, and every log of a quit stopped somewhere in here. From now
     * on each line is written and flushed as it is logged, so the log shows
     * how far the way out got. What the flusher would still have written is
     * written here. */
    stop_log_flusher();
    {
        extern int horizon_registry_flush( void );
        /* What the program wrote to views of files it left mapped (dlls/ntdll/
         * unix/horizon.c), here while the drives and its memory are still there. */
        extern int horizon_write_back_views( unsigned int wait_ms ) __attribute__((weak));
        int views = &horizon_write_back_views ? horizon_write_back_views( 1000 ) : 0;

        if (views) log_line( "[QUIT] views of files the program could write, left mapped: %d", views );
        horizon_registry_flush();
    }
    wine_nx_sd_cache_flush();
    wine_nx_sd_ahead_stop();
    log_line( "[QUIT] the log's flusher, the stall watch and the thread that reads ahead ended; the registry and the "
              "card's writes flushed" );
    /* Only reached with the program's threads already gone. Both of these wait
     * for the thread they end: a thread of the runtime's own has no quit point
     * to stop at, and while it runs it holds the heap pages of its stack. */
    {
        /* dlls/win32u/winnx_drv.c: polls the sticks and presents the screen. */
        extern void wine_nx_input_thread_stop( void ) __attribute__((weak));

        if (&wine_nx_input_thread_stop) wine_nx_input_thread_stop();
    }
    /* FPSLocker's bridge, a thread of the runtime's too; it puts the panel
     * back to 60 Hz if display sync moved it (saltynx.c). */
    wine_nx_saltynx_stop();
    {
        /* Frame generation's threads (framegen.c), which show the frames of a
         * swapchain the program left behind; before low latency's, which they
         * have the screen's refreshes from, and before the compositor, which
         * shares Mesa's display with an OpenGL program and takes it down. */
        extern void wine_nx_framegen_stop( void ) __attribute__((weak));

        if (&wine_nx_framegen_stop) wine_nx_framegen_stop();
    }
    wine_nx_compositor_stop();
    wine_nx_profile_stop();
    {
        /* low_latency.c's two threads and carafe_diag.c's GPU sampler and
         * benchmarks: never closed, their stacks stayed lent to the kernel,
         * two of 44 KB and up to two of 156 KB in Prince of Persia's quits, and
         * the console went to the HOME menu instead of the launcher. */
        extern void wine_nx_low_latency_stop( void ) __attribute__((weak));
        extern void carafeDiagStop( void ) __attribute__((weak));

        if (&wine_nx_low_latency_stop) wine_nx_low_latency_stop();
        if (&carafeDiagStop) carafeDiagStop();
        log_line( "[QUIT] the low-latency and the diagnostics' threads ended: %d regions lent",
                  memory_left_behind( 0 ) );
    }
#ifdef WINE_NX_USB_STORAGE
    {
        extern int wine_nx_usb_stop(void);
        wine_nx_usb_stop();
    }
#endif
    release_thread_local_pages();
    /* Mesa's worker threads outlive the program that made work for them;
     * their shader cache's queue is written out first. */
    write_out_mesa_cache();
    run_closing_step( stop_mesa_workers, 5, "ending the graphics library's worker threads" );
    for (i = 0; i < 200 && wine_nx_threads_other(); i++) svcSleepThread( 10000000LL );
    /* A thread that has unregistered is not finished: it still runs its own
     * teardown, which touches memory that is about to be taken away. Its stack
     * is given back as it really ends, so wait for the lent regions to settle
     * before touching anything. */
    {
        int previous = -1, now, still = 0;

        for (i = 0; i < 60 && still < 3; i++)
        {
            svcSleepThread( 50000000LL );
            now = memory_left_behind( 0 );
            still = now == previous ? still + 1 : 0;
            previous = now;
        }
        log_line( "[QUIT] threads finished after %d ms, %d regions lent", i * 50, previous );
    }
    {
        /* Joining an ended thread is what gives its stack back to the heap. */
        int i, count = __atomic_load_n( &quit_joinable_count, __ATOMIC_SEQ_CST );
        int joined = 0;

        if (count > QUIT_JOIN_MAX) count = QUIT_JOIN_MAX;
        for (i = 0; i < count; i++)
            if (!pthread_join( quit_joinable[i], NULL )) joined++;
        log_line( "[QUIT] %d of %d ended threads joined, %d regions lent", joined, count,
                  memory_left_behind( 0 ) );
    }
    {
        /* dlls/win32u/font.c: the console's fonts are shared memory this process
         * keeps while it draws. The loader starts this program again in the same
         * process, so one left mapped is left for good. */
        extern void wine_nx_release_shared_fonts( void ) __attribute__((weak));

        if (&wine_nx_release_shared_fonts) wine_nx_release_shared_fonts();
    }
    {
        /* Translated code lives in kernel code memory over heap pages, which are
         * lent to it while the arena lives. Nothing runs guest code any more. */
        extern unsigned int wine_nx_box64_release_arenas( unsigned long long *bytes )
            __attribute__((weak));
        unsigned long long bytes = 0;

        if (&wine_nx_box64_release_arenas)
        {
            unsigned int closed = wine_nx_box64_release_arenas( &bytes );

            log_line( "[QUIT] %u code arenas given back, %lluMB, %d regions lent",
                      closed, bytes >> 20, memory_left_behind( 0 ) );
        }
    }
    {
        /* The thread that ends is joined by the next one to end, in Wine and in
         * the server both, so the last of each is still holding its stack. */
        extern unsigned int horizon_release_thread_stacks( void ) __attribute__((weak));

        if (&horizon_release_thread_stacks)
        {
            unsigned int joined = horizon_release_thread_stacks();

            log_line( "[QUIT] %u stacks of ended threads given back, %d regions lent",
                      joined, memory_left_behind( 0 ) );
        }
    }
#ifdef WINE_NX_FEX
    if (wine_nx_fex_active)
    {
        size_t retained = wine_nx_fex_jit_release();
        wine_nx_fex_exception_detach();
        log_line( "[FEX] code memory retained at exit: %zu bytes", retained );
    }
#endif
    {
        /* Mesa's messages from the program's run (source/graphics_selftest.c). */
        extern void wine_nx_mesa_log_copy( const char *why ) __attribute__((weak));

        if (&wine_nx_mesa_log_copy) wine_nx_mesa_log_copy( NULL );
    }
    /* Bounded, as a session a thread still waits in may not close. */
    /* After everything above has been written: a close from HOME until here
     * still writes out first. Its threads end before the pages are counted. */
    wine_nx_home_flush_stop( "the program ended" );
    run_closing_step( close_sockets, 3, "closing the sockets" );
    stop_log_flusher();
#ifdef WINE_NX_SWAP_POC
    if (game_swap_open)
    {
        horizon_swap_report();
        runtime_report_swap_io();
        if (runtime_profile) horizon_swap_native_profile();
        horizon_swap_configure( NULL );
    }
#endif
    {
        /* Wine's code mappings outlive its threads; the loader must not find them. */
        extern void horizon_release_code_mappings( unsigned int *released, unsigned int *failed )
            __attribute__((weak));
        unsigned int released = 0, failed = 0;

        if (&horizon_release_code_mappings)
        {
            horizon_release_code_mappings( &released, &failed );
            log_line( "[QUIT] %u code mappings given back, %u refused", released, failed );
            refused_mappings = failed;
        }
    }
    {
        /* dlls/ntdll/unix/horizon.c: in a 32-bit address space the heap page
         * at 0x7ffe0000 was made inaccessible for the program, which read its
         * shared user data there. The next program the loader starts in this
         * process gets the heap whole again. */
        extern void horizon_restore_user_shared_data_address( void ) __attribute__((weak));

        if (&horizon_restore_user_shared_data_address) horizon_restore_user_shared_data_address();
    }
    /* Name whatever is left: at this point there should be nothing but the
     * pages the loader itself lent out before this program started. */
    release_lent_memory();
    if (refused_mappings)
    {
        /* Pages of the program's that the GPU still had as well (a 32-bit
         * game's textures in its own address space): the kernel gives those
         * back only now that the driver's session is closed. */
        extern void horizon_release_code_mappings( unsigned int *released, unsigned int *failed )
            __attribute__((weak));
        unsigned int released = 0, failed = 0;

        horizon_release_code_mappings( &released, &failed );
        log_line( "[QUIT] %u more code mappings given back once the GPU was done with them, %u refused",
                  released, failed );
    }
    clear_heap_attributes();
#ifdef WINE_NX_SWAP_POC
    if (game_swap_open)
    {
        swap_file_close( &game_swap );
        __atomic_store_n( &game_swap_open, 0, __ATOMIC_RELEASE );
    }
#endif
    {
        int mine = 0, left = memory_left_behind_ex( 1, &mine );

        log_line( "[QUIT] %u threads and %d lent regions left, %d of them ours",
                  wine_nx_threads_other(), left, mine );
        /* The loader takes the process back by unmapping this program and
         * resetting the heap, and the kernel refuses both over a page that is
         * still lent: it gives up with InvalidCurrentMemory (0xd401) and the
         * console dies with a crash report. So a page of ours left over is
         * reason enough not to go that way, and the log says which. With
         * switch/wine/loader-anyway.txt the loader is handed the process as it
         * is, to find out what it will still take. */
        if (mine && !runtime_loader_anyway)
        {
            log_step( "pages are still lent out; the loader must not take the process back" );
            log_memory_map( "exit" );
            still_lent = 1;
        }
    }
    if (runtime_components_run)
    {
        char done[64];

        /* Marked whatever it answered, so a step that cannot work does not
         * run before every program; the log and the mark say how it went. */
        snprintf( done, sizeof(done), "version %d, exit code 0x%x", COMPONENTS_VERSION, wine_nx_program_exit_code );
        write_line( COMPONENTS_DONE, done );
        log_line( wine_nx_program_exit_code ? "[SETUP] Windows components set up, but a step failed (%s)"
                                            : "[SETUP] Windows components set up (%s)", done );
    }
    /* A game fix's setup: the game's settings say how it went, and the game
     * is next in run-next.txt. */
    {
        char line[512];

        if (runtime_program[0] &&
            game_fixes_finish( RUNTIME_DIR, runtime_program, wine_nx_program_exit_code, line, sizeof(line) ))
            log_line( "%s", line );
    }
    {
        extern _Bool carafeRestartRequested( void ) __attribute__((weak));

        if (!runtime_components_run && carafeRestartRequested && carafeRestartRequested())
        {
            if (!still_lent && envHasNextLoad() && own_nro[0] && runtime_program[0])
            {
                if (run_next_push( runtime_program ))
                {
                    if (R_SUCCEEDED( envSetNextLoad( own_nro, own_nro ) ))
                    {
                        log_step( "starting the game again with the new settings" );
                        return 0;
                    }
                    {
                        char discarded[512];
                        run_next_pop( discarded, sizeof(discarded) );
                    }
                }
            }
            if (carafeErrorRestart && carafeErrorRestart( wine_nx_program_exit_code ))
            {
                __nx_applet_exit_mode = 1;
                log_step( "closing this program; the application starts again with the new settings" );
                return 0;
            }
            if (runtime_program[0]) run_next_push( runtime_program );
        }
    }
    if (!still_lent && !runtime_components_run && own_nro[0] && carafeErrorRelaunch &&
        carafeErrorRelaunch( own_nro, wine_nx_program_exit_code ))
        return 0;
    /* The registry and the card's held writes, once more, before the loader
     * or the menu takes over: nothing writes after this. */
    {
        extern int horizon_registry_flush( void );

        horizon_registry_flush();
    }
    wine_nx_sd_cache_flush();
    log_line( "[QUIT] the way out: %s%s%s%s", still_lent ? "pages still lent, " : "",
              envHasNextLoad() ? "the loader can start this program again" : "no loader to start it again",
              own_nro[0] ? "" : ", no path of its own", runtime_reopen_launcher ? ", the launcher wanted" : "" );
    /* A program waiting in run-next.txt (after the components setup) is started
     * by the runtime started again, whether or not the launcher would be. */
    if (!still_lent && (runtime_reopen_launcher || !access( WINE_NX_RUNTIME_ROOT "/run-next.txt", F_OK )) &&
        envHasNextLoad() && own_nro[0] && R_SUCCEEDED( envSetNextLoad( own_nro, own_nro ) ))
    {
        log_step( "starting this program again for the launcher" );
        return 0;
    }
    __nx_applet_exit_mode = 1;
    if (!runtime_components_run && carafeErrorRestart && carafeErrorRestart( wine_nx_program_exit_code ))
        log_step( "closing this program; the application starts again with the error screen" );
    else
        log_step( "closing this program; the console goes back to the menu" );
    return 0;
}

/* The host address-space width is fixed when Horizon creates the process. */
static int runtime_address_space_bits( void )
{
    u64 base = 0, size = 0, limit;

    if (R_FAILED( svcGetInfo( &base, InfoType_AslrRegionAddress, CUR_PROCESS_HANDLE, 0 ) ) ||
        R_FAILED( svcGetInfo( &size, InfoType_AslrRegionSize, CUR_PROCESS_HANDLE, 0 ) ))
        return 0;
    limit = base + size;
    if (limit <= 0x100000000ull) return 32;
    if (limit <= 0x1000000000ull) return 36;
    return 39;
}

/* Which system memory the console booted from. Atmosphere answers through a
 * configuration item of its own; without it there is no way to tell, and the
 * caller says so rather than guessing. */
static int runtime_on_emummc( void )
{
    const SplConfigItem ExosphereEmummcType = (SplConfigItem)65007;
    u64 type = 0;
    int result = -1;

    if (R_SUCCEEDED( splInitialize() ))
    {
        if (R_SUCCEEDED( splGetConfig( ExosphereEmummcType, &type ) )) result = type != 0;
        splExit();
    }
    return result;
}

/* What the forwarder installer has to say, as it says it. */
static void log_line_plain( const char *line )
{
    log_line( "%s", line );
}

static unsigned int launcher_install_forwarder( const char **step )
{
    struct wine_nx_forwarder request =
    {
        .nro_path = RUNTIME_DIR "/wine-nx-runtime.nro",
        .args = NULL,
        .name = "Autorun",
        .author = "ticoverse.com",
        .icon = wine_nx_icon_any,
        .icon_size = wine_nx_icon_any_size,
    };
    unsigned int rc;

    wine_nx_forwarder_report = log_line_plain;
    rc = wine_nx_forwarder_install( &request, step );
    log_line( "[LAUNCHER] forwarder %016llx: rc=0x%x%s%s",
              wine_nx_forwarder_title_id( request.nro_path, NULL ), rc,
              rc && step && *step ? " at " : "", rc && step && *step ? *step : "" );
    return rc;
}

static unsigned int launcher_install_game_forwarder( const struct wine_nx_forwarder *request, const char **step )
{
    bool installed = false;
    unsigned int rc;
    *step = "reading " AUTORUN_NRO;
    if (access( AUTORUN_NRO, R_OK )) return MAKERESULT( Module_Libnx, LibnxError_NotFound );
    /* A game's 39-bit forwarder starts Autorun's application, which has to be
     * there; a 32-bit one carries a loader of its own and starts the NRO. */
    if (request->address_space == WINE_NX_FORWARDER_39_BIT)
    {
        *step = "checking the Autorun forwarder";
        if (R_FAILED( rc = nsInitialize() )) return rc;
        rc = nsIsAnyApplicationEntityInstalled( AUTORUN_TITLE_ID, &installed );
        nsExit();
        if (R_FAILED( rc )) return rc;
        if (!installed && (rc = launcher_install_forwarder( step ))) return rc;
    }
    wine_nx_forwarder_report = log_line_plain;
    rc = wine_nx_forwarder_install( request, step );
    log_line( "[LAUNCHER] game %u's %s forwarder %016llx: rc=0x%x%s%s", request->game_id,
              request->address_space == WINE_NX_FORWARDER_39_BIT ? "39-bit" : "32-bit (no alias)",
              wine_nx_forwarder_game_title_id( request->game_id, request->address_space ), rc,
              rc && step && *step ? " at " : "", rc && step && *step ? *step : "" );
    return rc;
}

/* The library's game with this id: its path in target and 1, or -1 when the
 * library has none (or its path does not fit). */
static int runtime_library_game( unsigned int id, char *target, size_t size )
{
    struct launcher_catalog *catalog;
    int found = 0, i;

    if (!id || !(catalog = malloc( sizeof(*catalog) ))) return -1;
    if (launcher_catalog_load( catalog, RUNTIME_DIR "/" LAUNCHER_CATALOG_FILE ) == LAUNCHER_CATALOG_OK)
        for (i = 0; i < catalog->count; i++)
            if (catalog->entries[i].id == id)
            {
                if (strlen( catalog->entries[i].path ) < size)
                {
                    strcpy( target, catalog->entries[i].path );
                    found = 1;
                }
                break;
            }
    free( catalog );
    return found ? 1 : -1;
}

/* A game handed over by its 39-bit forwarder, which starts Autorun's
 * application with the game's id as its launch parameter: 0 when there is
 * none, otherwise as runtime_library_game. */
static int runtime_forwarded_game( char *target, size_t size )
{
    struct autorun_game_launch launch = {0};
    AppletStorage storage;
    s64 bytes = 0;
    Result rc;

    if (R_FAILED( appletPopLaunchParameter( &storage, AppletLaunchParameterKind_UserChannel ) )) return 0;
    rc = appletStorageGetSize( &storage, &bytes );
    if (R_SUCCEEDED( rc ) && bytes == sizeof(launch)) rc = appletStorageRead( &storage, 0, &launch, sizeof(launch) );
    appletStorageClose( &storage );
    if (R_FAILED( rc ) || !autorun_game_launch_valid( &launch, bytes )) return -1;
    return runtime_library_game( launch.game_id, target, size );
}

/* A game named on the command line by its 32-bit forwarder, whose loader
 * starts this NRO with --library-game=ID (forwarder.c): 0 when the command
 * line names none, otherwise as runtime_library_game. */
static int runtime_command_line_game( int argc, char **argv, char *target, size_t size )
{
    const size_t prefix = sizeof(WINE_NX_FORWARDER_GAME_ARG) - 1;
    unsigned long id;
    char *end;

    if (argc < 2 || !argv[1] || strncmp( argv[1], WINE_NX_FORWARDER_GAME_ARG, prefix )) return 0;
    errno = 0;
    id = strtoul( argv[1] + prefix, &end, 10 );
    if (errno || end == argv[1] + prefix || *end || !id || id > 0xffffffffUL) return -1;
    log_line( "[FORWARDER] library game %lu from the command line, in a %d-bit address space",
              id, runtime_address_space_bits() );
    return runtime_library_game( id, target, size );
}

static unsigned long long runtime_title_id( void )
{
    u64 id = 0;

    if (R_FAILED( svcGetInfo( &id, InfoType_ProgramId, CUR_PROCESS_HANDLE, 0 ) )) return 0;
    return id;
}

static const char *windows_locale = "en-US";

/* The Windows locale Wine starts with (init_locale, dlls/ntdll/unix/env.c). */
const char *wine_nx_windows_locale(void)
{
    return windows_locale;
}

static void runtime_choose_locale( int language )
{
    u64 code = 0;

    if (!language && R_SUCCEEDED(setInitialize()))
    {
        if (R_FAILED(setGetSystemLanguage( &code ))) code = 0;
        setExit();
    }
    {
        char name[sizeof(code) + 1] = {0};

        memcpy( name, &code, sizeof(code) );
        windows_locale = console_language_locale( language, name );
        log_line( "[NLS] Windows locale %s, %s%s", windows_locale, language ? "from the program's settings"
                                                                          : "for the console's language ", name );
    }
}

static void runtime_boost_thread_limit(void)
{
    if (appletGetAppletType() != AppletType_Application || R_FAILED(pmshellInitialize())) return;
    pmshellBoostApplicationThreadResourceLimit();
    pmshellExit();
}

int main( int argc, char **argv )
{
    char target[512] = DEFAULT_TARGET;
    TEB *teb;
    void *module = NULL;
    void *entry = NULL;
    SIZE_T view_size = 0;
    struct runtime_module *registered_main;
    RTL_USER_PROCESS_PARAMETERS *params;
    UNICODE_STRING main_nt_name;
    char dos_path[512];
    unsigned int status;
    unsigned int ldr_status = STATUS_INVALID_IMAGE_FORMAT;
    unsigned int attach_status = STATUS_INVALID_IMAGE_FORMAT;
    int autorun, resumed_program = 0, forwarded_game;
    const char *launch_error = NULL;
    int low_window_available;
    USHORT target_machine;
    int sd_cache = wine_nx_sd_cache_install();  /* before any file on the card is opened */

#ifdef WINE_NX_SWAP_POC
    if (wine_nx_fex_exception_attach()) return 1;
#endif

    log_main_thread = pthread_self();
    log_main_thread_set = 1;
    if (argc > 0 && argv[0] && strstr( argv[0], ".nro" )) snprintf( own_nro, sizeof(own_nro), "%s", argv[0] );
    else snprintf( own_nro, sizeof(own_nro), "%s", WINE_NX_RUNTIME_NRO );
    /* Before the console, whose framebuffer is lent to the graphics driver:
     * what is lent now is the loader's, and everything after it is ours. */
    note_loader_lent_memory();
    /* And before the console's buffers come out of the heap's top, where a
     * thread's stack left by the program before was. */
    keep_out_left_lent_memory();
    consoleInit( NULL );
    /* One empty frame, so the screen is this program's and blank from the start
     * rather than whatever was on it before. */
    consoleUpdate( NULL );
    mkdir( "sdmc:/switch", 0777 );
    mkdir( RUNTIME_DIR, 0777 );
    mkdir( WINE_DRIVE_C, 0777 );
    mkdir( WINE_NX_RUNTIME_WINDOWS, 0777 );
    mkdir( WINE_NX_RUNTIME_WINDOWS "/temp", 0777 );
    mkdir( WINE_SYSTEM_DIR, 0777 );
    mkdir( WINE_DRIVE_C "/Program Files", 0777 );
    mkdir( WINE_DRIVE_C "/Program Files (x86)", 0777 );
    mkdir( WINE_DRIVE_C "/ProgramData", 0777 );
    mkdir( WINE_DRIVE_C "/users", 0777 );
    mkdir( WINE_DRIVE_C "/users/Public", 0777 );
    mkdir( WINE_DRIVE_C "/users/Public/Documents", 0777 );
    mkdir( WINE_DRIVE_C "/users/Public/Documents/Steam", 0777 );
    mkdir( WINE_USER_DIR, 0777 );
    mkdir( WINE_USER_DIR "/AppData", 0777 );
    mkdir( WINE_USER_DIR "/AppData/Local", 0777 );
    mkdir( WINE_USER_DIR "/AppData/LocalLow", 0777 );
    mkdir( WINE_USER_DIR "/AppData/Local/Autorun", 0777 );
    mkdir( WINE_USER_DIR "/AppData/Roaming", 0777 );
    /* SHGetFolderPath refuses a folder that is not there unless the caller
     * asked for it to be created, and a game that ignores that failure reads
     * its settings from the drive root instead. These are the per-user folders
     * shell32 marks KFDF_PRECREATE and a Wine prefix comes with. */
    mkdir( WINE_USER_DIR "/Desktop", 0777 );
    mkdir( WINE_USER_DIR "/Documents", 0777 );
    mkdir( WINE_USER_DIR "/Downloads", 0777 );
    mkdir( WINE_USER_DIR "/Music", 0777 );
    mkdir( WINE_USER_DIR "/Pictures", 0777 );
    mkdir( WINE_USER_DIR "/Saved Games", 0777 );
    mkdir( WINE_USER_DIR "/Videos", 0777 );
    mkdir( RUNTIME_LOGS, 0777 );
    log_file = fopen( RUNTIME_LOG, "w" );
    runtime_native_stderr_hook();  /* after consoleInit, which sets stderr's device */
    if (log_file)
    {
        log_file_bytes = 0;
        game_log_bytes = 0;
        log_file_budget_noted = 0;
        game_log_budget_noted = 0;
        log_file_final_seen = 0;
        game_log_final_seen = 0;
        setvbuf( log_file, log_file_buffer, _IOFBF, sizeof(log_file_buffer) );
        log_flusher_running = !pthread_create( &log_flusher_thread, NULL, log_flusher, NULL );
        /* Above the program's threads (59) and below the audio feeder (56), so
         * it is read even when they are all busy waiting. */
        if (R_SUCCEEDED( threadCreate( &stall_watch_thread, stall_watch, NULL, NULL, 0x8000, 0x38, -2 ) ))
        {
            if (R_SUCCEEDED( threadStart( &stall_watch_thread ) )) stall_watch_running = 1;
            else threadClose( &stall_watch_thread );
        }
    }
    /* First, before anything else: which build this is and which file it was
     * started from. Without it a log from an older NRO on the card reads just
     * like one from the new one. */
    log_line( "[BUILD] %s%s%s from %s (address space %d bits)", WINE_NX_RUNTIME_BUILD,
              WINE_NX_BUILD_ID[0] ? " made from " : "", WINE_NX_BUILD_ID, own_nro,
              runtime_address_space_bits() );
    log_line( "[GRAPHICS] this runtime is linked with mesa-switch" );
#ifdef WINE_NX_MESA_SWITCH
    log_line( "[DRIVER] %s", wine_nx_mesa_driver() );
#endif
    /* An update that stopped half way is undone before the symbol file below
     * is opened: the update may have to put that file back, and Horizon
     * deletes or replaces no file that is open. */
    {
        int recovered = autorun_install_recover( RUNTIME_DIR, strstr( own_nro, "/updates/previous.nro" ) != NULL );
        if (recovered < 0)
        {
            wine_nx_console_quiet = 0;
            appletNotifyRunning( NULL );
            PadState pad;
            log_line( "[UPDATE] Recovery failed. Open switch/wine/updates/previous.nro from the Homebrew Menu to restore the previous runtime. Press + to close." );
            padConfigureInput( 1, HidNpadStyleSet_NpadStandard );
            padInitializeDefault( &pad );
            while (appletMainLoop())
            {
                padUpdate( &pad );
                if (padGetButtonsDown( &pad ) & HidNpadButton_Plus) break;
                consoleUpdate( NULL );
                svcSleepThread( 16000000 );
            }
            consoleExit( NULL );
            leave_cleanly();
            return 0;
        }
        if (recovered == 2)
        {
            log_line( "[UPDATE] Restored the previous runtime; restarting" );
            if (!launcher_schedule_restart()) log_line( "[UPDATE] Restart Autorun from the HOME menu" );
            consoleExit( NULL );
            leave_cleanly();
            return 0;
        }
    }
    {
        /* The runtime's function names for faults and stall reports, from the
         * file the packager writes beside the NRO (tools/runtime_symbols.py),
         * named after it: wine-nx-runtime.nro.sym. It stays open while the
         * runtime runs. Until 22524fc it was wine-nx-runtime.sym, which a
         * runtime that kept it open could not replace in an update (the
         * update failed, and so did undoing it): an update from such a
         * runtime brings the file under the new name, and the old one, which
         * nothing reads any more, goes. */
        char symbols[520];
        MemoryInfo info;
        u32 page_info;
        size_t length = strlen( own_nro );
        int named = 0;

        unlink( RUNTIME_DIR "/wine-nx-runtime.sym" );
        unlink( RUNTIME_DIR "/wine-nx-runtime-nxvk.sym" );
        if (length > 4 && !strcasecmp( own_nro + length - 4, ".nro" ) && length + 4 < sizeof(symbols))
        {
            snprintf( symbols, sizeof(symbols), "%s.sym", own_nro );
            if (R_SUCCEEDED( svcQueryMemory( &info, &page_info, (u64)(uintptr_t)&return_to_launcher ) ))
                named = wine_nx_runtime_symbols_open( symbols, (uintptr_t)info.addr );
            if (named)
                log_line( "[SYMBOLS] %d functions named from %s, code at %#lx", named, symbols,
                          (unsigned long)info.addr );
            else
                log_line( "[SYMBOLS] none: %s is not on the card; faults give offsets in the runtime", symbols );
        }
    }
    log_line( "[LOWVA] forwarder title %016llx", runtime_title_id() );
    low_window_available = wine_nx_low_window_probe( log_line_plain );
    /* The launcher can access SteamGridDB before a game is selected. */
    log_memory_map( "start-up" );
    log_line( "[MAP] start-up: %d regions the loader already had lent", loader_lent_count );
    log_left_lent_memory();
    wine_nx_runtime_network_init();
    log_lent_memory( "the network" );

#ifdef WINE_NX_USB_STORAGE
    {
        extern void wine_nx_usb_start(void);

        wine_nx_usb_start();
    }
#endif
    mkdir( CONFIG_DIR, 0777 );
    wine_nx_config_load( &runtime_config, CONFIG_FILE );
    if (runtime_config.unread)
        log_line( "[CONFIG] %s is there but could not be read; this run has the defaults and leaves it as it is",
                  CONFIG_FILE );
    runtime_headphone_crossfeed = config_bool( "headphone-crossfeed", 0, "headphone-crossfeed.txt", 0 );
    runtime_handheld_speaker_clarity = config_bool( "handheld-speaker-clarity", 0, "handheld-speaker-clarity.txt", 0 );
    runtime_audio_auto_profile = config_bool( "audio-auto-profile", 0, "audio-auto-profile.txt", 0 );
    if (runtime_audio_auto_profile || runtime_handheld_speaker_clarity) runtime_headphone_crossfeed = 0;
    if (runtime_audio_auto_profile) runtime_handheld_speaker_clarity = 0;
    setenv( "WINE_NX_HEADPHONE_CROSSFEED", runtime_headphone_crossfeed ? "1" : "0", 1 );
    setenv( "WINE_NX_HANDHELD_SPEAKER_CLARITY", runtime_handheld_speaker_clarity ? "1" : "0", 1 );
    setenv( "WINE_NX_AUDIO_AUTO_PROFILE", runtime_audio_auto_profile ? "1" : "0", 1 );
    log_line( "[AUDIO] profile %s", audio_profile_text() );
    autorun = config_bool( "run-the-chosen-program", 0, "run-entry.txt", 0 );
    wine_nx_runtime_verbose = config_bool( "verbose-log", 0, "verbose.txt", 0 );
    /* Pinned GPU buffers are CPU-cacheable unless asked for the old mapping,
     * which is there to compare the two. */
    if (&wine_nx_nouveau_pin_cached && !config_bool( "gl-pinned-buffers-cached", 1, "gl-uncached.txt", 1 ))
        wine_nx_nouveau_pin_cached = 0;
    if (&wine_nx_nouveau_skip_clean && !config_bool( "gl-clean-before-submit", 1, "gl-noclean.txt", 1 ))
        wine_nx_nouveau_skip_clean = 1;
    else if (&wine_nx_nouveau_skip_clean && config_bool( "gl-clean-test", 0, "gl-clean-test.txt", 0 ))
        clean_alternates = 1;
    if (&wine_nx_nouveau_pin_cached && &wine_nx_nouveau_skip_clean)
        log_line( "[INIT] pinned GPU buffers %s, cache clean before submissions %s",
                  wine_nx_nouveau_pin_cached ? "cacheable" : "uncached",
                  wine_nx_nouveau_skip_clean ? "off" : clean_alternates ? "alternating from 60 s, 30 s off/30 s on" : "on" );
    if (!config_bool( "core-balancing", 1, "no-balance.txt", 1 )) wine_nx_balance_enabled = 0;
    log_line( "[INIT] core balancing %s", wine_nx_balance_enabled ? "on" : "off" );
    runtime_profile = config_bool( "profiler", 0, "profile.txt", 0 );
    if (!config_bool( "display-devices", 1, "no-display-devices.txt", 1 )) wine_nx_display_devices = 0;
    log_line( "[INIT] display devices %s", wine_nx_display_devices ? "registered" : "off" );
    {
        char picture[16] = "";

        if (wine_nx_config_string_value( &runtime_config, "picture-mode", picture, sizeof(picture) ))
        {
            if (!strcmp( picture, "edges" )) wine_nx_picture_mode = 1;
            else if (!strcmp( picture, "stretched" )) wine_nx_picture_mode = 2;
            else if (!strcmp( picture, "own-size" )) wine_nx_picture_mode = 3;
        }
        log_line( "[INIT] a picture of another mode: %s", picture_mode_text( wine_nx_picture_mode ) );
    }
    wine_nx_emulate_modeset = config_bool( "mode-emulation", 1, "mode-emulation.txt", 0 );
    wine_nx_yield_backoff = config_bool( "yield-backoff", 1, "yield-backoff.txt", 0 );
    wine_nx_fpslocker = config_bool( "fpslocker", 1, "fpslocker.txt", 0 );
    if (!config_bool( "windows-through-opengl", 1, "framebuffer.txt", 1 )) wine_nx_compositor_mode = 0;
    log_line( "[INIT] windows shown by %s",
              wine_nx_compositor_mode ? "the OpenGL compositor" : "the framebuffer" );
    /* Both are wanted on the way out, when the card is a poor thing to ask. */
    runtime_loader_anyway = config_bool( "hand-the-process-back-anyway", 0, "loader-anyway.txt", 0 );
    runtime_reopen_launcher = config_bool( "reopen-the-launcher-on-exit", 1, "reload-launcher.txt", 0 );
    runtime_dxvk_on_add = wine_nx_config_bool( &runtime_config, "dxvk-for-new-games", 1 );
    runtime_home_flush = wine_nx_config_bool( &runtime_config, "home-flush", 1 );
    log_line( "[INIT] a game closed from the HOME menu %s (home-flush)",
              runtime_home_flush ? "first writes out what is held for the card, 3 s at most"
                                 : "is ended where it stands, as before" );
    /* A file read in order is read ahead of the program by a thread (sd_cache.c). */
    {
        int ahead = wine_nx_config_bool( &runtime_config, "sd-readahead", 1 );

        log_line( "[INIT] files on the card that a program reads in order: %s (sd-readahead)",
                  !ahead ? "read as it asks for them, as before" :
                  wine_nx_sd_ahead_start() ? "read ahead of it" : "read as it asks for them, no thread to read ahead" );
    }
    wine_nx_gpu_cache_el0 = wine_nx_config_bool( &runtime_config, "gpu-cache-el0", 1 );
    log_line( "[INIT] the CPU's cached copy of what the GPU writes is dropped by %s (gpu-cache-el0)",
              wine_nx_gpu_cache_el0 ? "the process itself" : "the kernel, as before" );
#ifdef WINE_NX_MESA_SWITCH
    wine_nx_framegen_gpu_priority = wine_nx_config_bool( &runtime_config, "framegen-gpu-priority", 1 );
    log_line( "[INIT] the GPU takes frame generation's pictures %s (framegen-gpu-priority)",
              wine_nx_framegen_gpu_priority ? "before the program's work" : "in turn with the program's work, as before" );
#endif
    if (&wine_nx_mesa_cache_write_out)
    {
        wine_nx_mesa_cache_write_out = wine_nx_config_bool( &runtime_config, "shader-cache-written-at-exit", 1 );
        log_line( "[INIT] Mesa's shader cache queue %s (shader-cache-written-at-exit)",
                  wine_nx_mesa_cache_write_out ? "written to the card before Mesa's workers end at the exit"
                                               : "left to Mesa's workers being ended at the exit, as before" );
    }
    wine_nx_swkbd_auto_enabled = config_bool( "keyboard-on-text-focus", 1, "no-swkbd-auto.txt", 1 );
    log_line( "[INIT] on-screen keyboard opens on text focus: %s", wine_nx_swkbd_auto_enabled ? "yes" : "no" );
    if (runtime_config_moved && wine_nx_config_save( &runtime_config, CONFIG_FILE ))
        log_line( "[CONFIG] settings written to %s", CONFIG_FILE );
#ifdef WINE_NX_MESA_SWITCH
    /* This runtime links mesa-switch (switch-dev image); vulkan-probe.txt
     * reports what its NVK offers, for Vulkan and DXVK (vulkan_probe.c). */
    {
        int vulkan_probe = config_bool( "vulkan-probe", 0, "vulkan-probe.txt", 0 );
        int graphics_test = config_bool( "graphics-selftest", 0, "graphics-selftest.txt", 0 );

        log_line( "[INIT] Mesa from mesa-switch: OpenGL through nvc0, Vulkan through NVK; Vulkan probe %s",
                  vulkan_probe ? "on" : "off" );
        if (vulkan_probe)
        {
            extern void wine_nx_vulkan_probe( void );

            wine_nx_vulkan_probe();
            log_lent_memory( "the Vulkan probe" );
        }
        if (graphics_test)
        {
            extern int wine_nx_graphics_selftest( void );

            wine_nx_graphics_selftest();
            log_lent_memory( "the graphics test" );
        }
    }
#endif
#ifdef WINE_NX_USB_STORAGE
    {
        extern void wine_nx_usb_wait(void);

        wine_nx_usb_wait();
    }
#endif
    /* Settings profiles from the game fixes repository, for games with none
     * built in: the launcher's settings screen and the start of a game both
     * find them through game_settings_find. */
    game_fixes_install_profiles( RUNTIME_DIR );
    forwarded_game = runtime_forwarded_game( target, sizeof(target) );
    if (!forwarded_game) forwarded_game = runtime_command_line_game( argc, argv, target, sizeof(target) );
    if (forwarded_game < 0) launch_error = "This shortcut no longer matches a game in the library. Create it again from the game's Library settings.";
    else if (forwarded_game > 0 && access( target, R_OK ))
    {
        launch_error = "The shortcut's game is unavailable. Connect its USB drive or use Locate executable in the game's Library settings.";
        forwarded_game = -1;
    }
    if (forwarded_game > 0)
    {
        char queued[512];
        FILE *rn = fopen( RUN_NEXT, "r" );
        if (rn)
        {
            size_t got = fread( queued, 1, sizeof(queued) - 1, rn );
            fclose( rn );
            queued[got] = 0;
            queued[strcspn( queued, "\r\n" )] = 0;
            if (!strcmp( queued, target )) run_next_pop( queued, sizeof(queued) );
        }
    }
    if (!forwarded_game && run_next_pop( target, sizeof(target) ))
    {
        autorun = resumed_program = 1;
        log_line( "[SETUP] resuming %s", target );
    }
    /* A program started without the launcher -- from its forwarder, resumed
     * after the components setup, or named on the command line -- needs the
     * card's Windows DLLs as much as one chosen there. Without them, or with
     * DLLs from an earlier release that do not match this runtime, Wine could
     * only stop in the loader, and on the screen that is a black one. The
     * launcher offers them instead. */
    if (forwarded_game > 0 || resumed_program || (!forwarded_game && argc > 1 && argv[1] && argv[1][0]))
    {
        char why[160];

        if (!horizon_dlls_ready( RUNTIME_DIR, horizon_dll_runtime_features,
                                 sizeof(horizon_dll_runtime_features) / sizeof(horizon_dll_runtime_features[0]),
                                 why, sizeof(why) ))
        {
            log_line( "[DLLS] %s The launcher offers them.", why );
            launch_error = "Games need Autorun's Windows DLLs. Download them in Settings > System > Windows DLLs.";
            forwarded_game = -1;
            resumed_program = autorun = 0;
        }
    }
    /* A game started from its forwarder never meets the launcher, which is
     * what asks about its fix: one it may not start without, not applied, has
     * it open the launcher instead. */
    if (forwarded_game > 0)
    {
        static char fix_error[256];
        struct game_fixes_index fixes;
        struct game_fix_state state;
        const struct game_fix *fix;

        if (game_fixes_load( RUNTIME_DIR, &fixes ) == HORIZON_DLLS_OK &&
            (fix = game_fixes_match( &fixes, target )))
        {
            enum game_fix_need need;

            game_fixes_state( RUNTIME_DIR, target, &state );
            need = game_fixes_need( fix, &state );
            if (fix->required && need != GAME_FIX_APPLIED && need != GAME_FIX_SKIPPED)
            {
                log_line( "[FIXES] %s %u is not applied to %s; the launcher offers it", fix->id, fix->version, target );
                snprintf( fix_error, sizeof(fix_error), "%s has a game fix it may not start without. Start it "
                          "from the library once to apply it.", fix->title );
                launch_error = fix_error;
                forwarded_game = -1;
            }
        }
        game_fixes_free( &fixes );
    }
    /* Nor is it told there that this boot has no low addresses, without which a
     * game linked for them falls over at its first look at its own data. */
    if (forwarded_game > 0 && !low_window_available && runtime_address_space_bits() == 39)
    {
        enum launcher_address_space needs = launcher_program_address_space( target );

        if (needs == LAUNCHER_ADDRESS_LOW || needs == LAUNCHER_ADDRESS_LOW_LIKELY)
        {
            log_line( "[TARGET] %s runs only at the low addresses it was linked for, and this boot has none", target );
            launch_error = "This game runs only at the low addresses it was built for, and the console was started "
                           "without them. " LAUNCHER_LOW_ADDRESS_HELP;
            forwarded_game = -1;
        }
    }
    /* And a 64-bit game has no room in the address space a 32-bit shortcut's
     * loader makes. Such a shortcut is only made for a 32-bit game, whose
     * Locate executable may have found a 64-bit one since. */
    if (forwarded_game > 0 && runtime_address_space_bits() == 32 &&
        !runtime_target_machine( target, &target_machine ) && target_machine == IMAGE_FILE_MACHINE_AMD64)
    {
        log_line( "[TARGET] %s is a 64-bit program, and its shortcut's address space is 32-bit", target );
        launch_error = "This is a 64-bit game, and its shortcut starts it where only 32-bit games fit. Create the "
                       "shortcut again from the game's Library settings.";
        forwarded_game = -1;
    }
    if (forwarded_game > 0 || resumed_program || (!forwarded_game && argc > 1 && argv[1] && argv[1][0]))
    {
        const char *name;

        autorun = 1;
        runtime_forwarded_launch = forwarded_game > 0;
        if (!resumed_program && !forwarded_game) snprintf( target, sizeof(target), "%s", argv[1] );
        name = strrchr( target, '/' );
        log_line( "[TARGET] starting %s", name ? name + 1 : target );
    }
    else
    {
        struct wine_nx_launcher_options options =
        {
            .runtime_dir = RUNTIME_DIR,
            .emummc = runtime_on_emummc(),
            .build = WINE_NX_RUNTIME_BUILD,
            .machine_of = launcher_machine,
#ifdef WINE_NX_USB_STORAGE
            .list_usb = wine_nx_usb_list,
#endif
            .address_space_bits = runtime_address_space_bits(),
            .low_window = low_window_available,
            .four_cores_available = wine_nx_four_cores_available(),
            .own_forwarder = runtime_title_id() == wine_nx_forwarder_title_id( RUNTIME_DIR "/wine-nx-runtime.nro", NULL ),
            .reopen_launcher = runtime_reopen_launcher,
            .dxvk_on_add = runtime_dxvk_on_add,
            .install_forwarder = launcher_install_forwarder,
            .install_game_forwarder = launcher_install_game_forwarder,
            .launch_error = launch_error,
            .schedule_restart = envHasNextLoad() ? launcher_schedule_restart : NULL,
#ifdef WINE_NX_MESA_SWITCH
            .vulkan = 1,
            .mesa_zink = runtime_mesa_has_zink(),
#endif
            .verbose = wine_nx_runtime_verbose,
            .profile = runtime_profile,
            .framebuffer = !wine_nx_compositor_mode,
            .swkbd_auto = wine_nx_swkbd_auto_enabled,
            .picture_mode = wine_nx_picture_mode,
            .mode_emulation = wine_nx_emulate_modeset,
            .headphone_crossfeed = runtime_headphone_crossfeed,
            .handheld_speaker_clarity = runtime_handheld_speaker_clarity,
            .audio_auto_profile = runtime_audio_auto_profile,
        };
        int chosen;

        /* Without a program on the command line, let the user choose one;
         * target.txt only preselects the last choice. The launcher draws with
         * SDL, so the console gives up the screen until it returns. */
        read_first_line( RUNTIME_DIR "/target.txt", target, sizeof(target) );
        pthread_mutex_lock( &log_mutex );
        if (log_file) fflush( log_file );
        pthread_mutex_unlock( &log_mutex );
        log_line( "[LAUNCHER] bringing the screen up: closing the console" );
        consoleExit( NULL );
        wine_nx_console_active = 0;
        log_lent_memory( "the settings" );
        log_line( "[LAUNCHER] bringing the screen up: the launcher" );
        wine_nx_runtime_network_fast( 1 );
        appletNotifyRunning( NULL );
        chosen = wine_nx_launcher_run( &options, target, sizeof(target) );
        wine_nx_runtime_network_fast( 0 );
        log_lent_memory( "the launcher" );
        /* The console stays off from here: after SDL's EGL surface let the
         * screen go, libnx's console was set up but could not dequeue a buffer,
         * and its first line aborted in framebufferBegin (build 106). The log
         * goes to the file until the compositor or the framebuffer, which set
         * up every buffer as EGL does, takes the screen. */
        pthread_mutex_lock( &log_mutex );
        if (log_file) fflush( log_file );
        pthread_mutex_unlock( &log_mutex );
        wine_nx_runtime_verbose = options.verbose;
        runtime_profile = options.profile;
        wine_nx_compositor_mode = !options.framebuffer;
        /* The launcher changes settings; keeping them is the runtime's, which
         * owns the file and knows every other setting in it. */
        wine_nx_config_set_bool( &runtime_config, "verbose-log", options.verbose );
        wine_nx_config_set_bool( &runtime_config, "profiler", options.profile );
        wine_nx_config_set_bool( &runtime_config, "windows-through-opengl", !options.framebuffer );
        wine_nx_emulate_modeset = !!options.mode_emulation;
        wine_nx_config_set_bool( &runtime_config, "mode-emulation", wine_nx_emulate_modeset );
        wine_nx_config_set_bool( &runtime_config, "reopen-the-launcher-on-exit", options.reopen_launcher );
        runtime_reopen_launcher = options.reopen_launcher;
        wine_nx_config_set_bool( &runtime_config, "dxvk-for-new-games", options.dxvk_on_add );
        runtime_dxvk_on_add = options.dxvk_on_add;
        wine_nx_config_set_bool( &runtime_config, "keyboard-on-text-focus", options.swkbd_auto );
        wine_nx_swkbd_auto_enabled = options.swkbd_auto;
        runtime_audio_auto_profile = !!options.audio_auto_profile;
        runtime_handheld_speaker_clarity = runtime_audio_auto_profile ? 0 : !!options.handheld_speaker_clarity;
        runtime_headphone_crossfeed = runtime_audio_auto_profile || runtime_handheld_speaker_clarity ?
                                      0 : !!options.headphone_crossfeed;
        wine_nx_config_set_bool( &runtime_config, "handheld-speaker-clarity", runtime_handheld_speaker_clarity );
        wine_nx_config_set_bool( &runtime_config, "headphone-crossfeed", runtime_headphone_crossfeed );
        wine_nx_config_set_bool( &runtime_config, "audio-auto-profile", runtime_audio_auto_profile );
        setenv( "WINE_NX_HEADPHONE_CROSSFEED", runtime_headphone_crossfeed ? "1" : "0", 1 );
        setenv( "WINE_NX_HANDHELD_SPEAKER_CLARITY", runtime_handheld_speaker_clarity ? "1" : "0", 1 );
        setenv( "WINE_NX_AUDIO_AUTO_PROFILE", runtime_audio_auto_profile ? "1" : "0", 1 );
        /* The line at the start said what the file had; the program gets this. */
        log_line( "[AUDIO] profile %s", audio_profile_text() );
        wine_nx_picture_mode = options.picture_mode < 0 || options.picture_mode > 3 ? 0 : options.picture_mode;
        log_line( "[INIT] the picture of another mode: %s", picture_mode_text( wine_nx_picture_mode ) );
        wine_nx_config_set( &runtime_config, "picture-mode",
                            wine_nx_picture_mode == 1 ? "\"edges\"" :
                            wine_nx_picture_mode == 2 ? "\"stretched\"" :
                            wine_nx_picture_mode == 3 ? "\"own-size\"" : "\"whole\"" );
        wine_nx_config_save( &runtime_config, CONFIG_FILE );
        if (!chosen)
        {
            log_line( "[LAUNCHER] closed without starting a program" );
            if (options.reboot_requested)
            {
                Result rc = bpcInitialize();
                if (R_SUCCEEDED( rc ))
                {
                    /* The settings saved above are still in the card's cache, which
                     * the flusher sends within 200 ms: the console is gone sooner. */
                    fflush( NULL );
                    wine_nx_sd_cache_flush();
                    rc = bpcRebootSystem();
                    bpcExit();
                }
                log_line( "[SETUP] Console restart returned 0x%x; restart from the HOME menu if needed", rc );
            }
            consoleExit( NULL );
            leave_cleanly();
            return 0;
        }
        autorun = 1;
    }

    run_components_first( target, sizeof(target) );
    snprintf( runtime_program, sizeof(runtime_program), "%s", target );
    if (!runtime_components_run)
    {
        extern void carafeAutorunSetProgram( const char *target, const char *own_nro,
                                             _Bool forwarded, _Bool reopen_launcher ) __attribute__((weak));

        if (carafeAutorunSetProgram)
            carafeAutorunSetProgram( target, own_nro, runtime_forwarded_launch != 0,
                                     runtime_reopen_launcher != 0 );
    }

    /* From here a thread may be asked to end; this one comes back here. */
    if (setjmp( quit_jump )) return return_to_launcher();
    quit_jump_ready = 1;

    /* The program's own settings, written by the launcher next to it, over the global files. */
    {
        struct launcher_settings settings;
        struct launcher_kv kv;
        char settings_path[520];

        runtime_d3d = LAUNCHER_D3D_DXVK;
        runtime_dxvk_source = DXVK_SOURCE_OFFICIAL;
        runtime_dxvk_hud = 0;
        wine_nx_fps_counter = 0;
        runtime_fex_carafe = runtime_fex_carafe_active = 0;
        runtime_openal = LAUNCHER_OPENAL_DEFAULT;
        runtime_directsound = LAUNCHER_DIRECTSOUND_DEFAULT;
        runtime_fex_version[0] = 0;
#ifdef WINE_NX_FEX
        runtime_fex = 1;
#else
        runtime_fex = 0;
#endif
        runtime_four_cores = 1;
        runtime_orchestrator = 0;
        if (&carafe_lock_boost_enabled) __atomic_store_n( &carafe_lock_boost_enabled, 0, __ATOMIC_RELAXED );
        wine_nx_loupe_allowed_state = 0;
        wine_nx_loupe_delay_ms = TOUCH_LOUPE_DELAY_DEFAULT_MS;
        wine_nx_loupe_zoom = TOUCH_LOUPE_ZOOM_DEFAULT;
        horizon_fast_sync_enabled = 0;
        horizon_server_pool_wanted = 0;
#ifdef WINE_NX_MESA_SWITCH
        wine_nx_graphics_configure( 0, 1 );
        wine_nx_upscaling_configure( 0, 0.4f );
        wine_nx_gl_postfx_configure( 0, 0, 0.4f, 0, 0, 0, 0 );
        wine_nx_gl_framegen_configure( 0 );
        wine_nx_framegen_configure( 0 );
        wine_nx_framegen_blur_configure( 0 );
        wine_nx_framegen_depth_configure( 0 );
        for (int i = 0; i < FRAMEGEN_DEPTH_KEYS; i++) wine_nx_framegen_depth_adjust( i, 0 );
        wine_nx_scanlines_configure( 0, 0 );
        wine_nx_film_grain_configure( 0 );
        wine_nx_vignette_configure( 0 );
        wine_nx_round_corners_configure( 0 );
        wine_nx_vk_aa_configure( 0, 0, 0, 0, 0 );
        unsetenv( "NOUVEAU_SWITCH_TEX_ANISO" );
        unsetenv( "NOUVEAU_SWITCH_TEX_HQ" );
        unsetenv( "NOUVEAU_SWITCH_TEX_CLAMP_LOD_BIAS" );
#endif
#ifdef WINE_NX_LSFG
        wine_nx_lsfg_configure( 0, 1, 1 );
#endif
        runtime_vkd3d_version[0] = 0;
        runtime_dxvk_version[0] = 0;
        wine_nx_lazy_file_views = 0;
        wine_nx_large_address_aware = 0;
        wine_nx_gl_old_extensions = 0;
        wine_nx_gl_no_finish = 0;
        wine_nx_gl_widescreen = 0;
        wine_nx_ambient_occlusion = wine_nx_ambient_occlusion_view = wine_nx_ambient_occlusion_began = 0;
        wine_nx_bloom = 0;
        wine_nx_bump_mapping = 0;
        wine_nx_clarity = wine_nx_trails = 0;
        wine_nx_sharpness_by_depth = wine_nx_sharpness_by_depth_began = 0;
        wine_nx_distance_fog = wine_nx_distance_fog_began = 0;
        wine_nx_render_width = wine_nx_render_height = 0;
        runtime_gl_batch_off = 0;
        runtime_cs_wait_slices = 1;
        wine_nx_auto_refresh = 0;
        wine_nx_low_latency = 1;
        wine_nx_vsync = 1;
        runtime_video_memory_mb = runtime_memory_mb = 0;
        runtime_language = 0;
        if (target[1] != ':' &&
            launcher_program_settings_path( RUNTIME_DIR, target, settings_path, sizeof(settings_path) ))
        {
            if (!launcher_kv_load( &kv, settings_path ))
            {
                log_line( "[INIT] %s is too large or could not be read; the program has the defaults", settings_path );
                kv.size = 0;
                kv.text[0] = 0;
            }
            launcher_settings_read( &kv, &settings );
            horizon_fast_sync_enabled = settings.fast_sync;
            horizon_server_pool_wanted = settings.server_pool;
            wine_nx_lazy_file_views = settings.lazy_file_views;
            wine_nx_large_address_aware = settings.large_address_aware;
            wine_nx_gl_old_extensions = settings.gl_old_extensions;
            wine_nx_gl_no_finish = settings.gl_no_finish;
            wine_nx_gl_widescreen = settings.widescreen;
            if (gl_render_resolution_parse( launcher_render_resolution_values[settings.render_resolution],
                                            &wine_nx_render_width, &wine_nx_render_height ) < 0)
                wine_nx_render_width = wine_nx_render_height = 0;
            wine_nx_vsync = settings.vsync;
            runtime_gl_batch_off = launcher_setting_state( &kv, "gl-batch" ) == 0;
            if (launcher_setting_state( &kv, "cs-wait-slices" ) == 0) runtime_cs_wait_slices = 0;
            runtime_video_memory_mb = settings.video_memory_mb;
            runtime_memory_mb = settings.memory_mb;
            if (settings.mode_emulation) wine_nx_emulate_modeset = settings.mode_emulation > 0;
            {
                int fpslocker = launcher_setting_state( &kv, "fpslocker" );
                int backoff = launcher_setting_state( &kv, "yield-backoff" );

                if (backoff >= 0) wine_nx_yield_backoff = backoff;
                if (fpslocker >= 0) wine_nx_fpslocker = fpslocker;
            }
            runtime_language = settings.language;
#ifdef WINE_NX_FEX
            runtime_fex = settings.fex;
            runtime_fex_carafe = settings.fex_carafe;
            memcpy( runtime_fex_version, settings.fex_version, sizeof(runtime_fex_version) );
#endif
            runtime_four_cores = settings.four_cores;
            runtime_orchestrator = settings.orchestrator;
            if (&carafe_lock_boost_enabled)
                __atomic_store_n( &carafe_lock_boost_enabled, settings.lock_boost, __ATOMIC_RELAXED );
            wine_nx_loupe_allowed_state = settings.touch_magnifier;
            wine_nx_loupe_delay_ms = settings.touch_magnifier_delay;
            wine_nx_loupe_zoom = settings.touch_magnifier_zoom;
            if (settings.verbose >= 0) wine_nx_runtime_verbose = settings.verbose;
            if (settings.profile >= 0) runtime_profile = settings.profile;
            if (settings.framebuffer >= 0) wine_nx_compositor_mode = !settings.framebuffer;
            if (settings.picture_mode >= 0)
            {
                wine_nx_picture_mode = settings.picture_mode;
                log_line( "[INIT] the program's own picture: %s", picture_mode_text( wine_nx_picture_mode ) );
            }
            if (wine_nx_gl_widescreen)
            {
                wine_nx_picture_mode = 2;
                log_line( "[INIT] widescreen (widescreen): a 4:3 picture is stretched over the screen, and an OpenGL "
                          "program's world is seen wider in it, its menus in the middle" );
            }
#ifdef WINE_NX_MESA_SWITCH
            /* mesa-switch's EGL takes Zink on NVK instead of nvc0 from this
             * variable when the screen's display is set up, so the compositor
             * and the program's own OpenGL both take it. A Mesa built without
             * Zink refuses the display and nothing is drawn at all, so without
             * it the program has nvc0. */
            if (settings.graphics_driver == LAUNCHER_GRAPHICS_ZINK && runtime_mesa_has_zink())
            {
                setenv( "MESA_SWITCH_GL_DRIVER", "zink", 1 );
                log_line( "[NXGL] OpenGL through Zink on NVK, from the program's settings" );
                runtime_nvk_compression( "OpenGL through Zink" );
            }
            else
            {
                if (settings.graphics_driver == LAUNCHER_GRAPHICS_ZINK)
                    log_line( "[NXGL] the program is set to Zink, which this runtime's mesa-switch was built "
                              "without; OpenGL through nvc0" );
                unsetenv( "MESA_SWITCH_GL_DRIVER" );
            }
            runtime_d3d = settings.d3d;
            runtime_dxvk_source = settings.dxvk_source;
            runtime_dxvk_hud = settings.dxvk_hud;
            wine_nx_fps_counter = settings.dxvk_hud != 0;
            wine_nx_graphics_configure( launcher_frame_limits[settings.frame_limit], settings.vsync );
            wine_nx_low_latency = settings.low_latency;
            wine_nx_auto_refresh = settings.auto_refresh;
            wine_nx_upscaling_configure( settings.upscaling, launcher_sharpness_values[settings.upscaling_sharpness] );
            wine_nx_gl_postfx_configure( settings.anti_aliasing, settings.upscaling,
                                         launcher_sharpness_values[settings.upscaling_sharpness],
                                         launcher_aa_thresholds[settings.anti_aliasing_threshold],
                                         settings.anti_aliasing_color_edges, settings.anti_aliasing_sharpening,
                                         launcher_fxaa_presets[settings.fxaa_quality] );
            wine_nx_gl_framegen_configure( settings.gl_framegen );
            wine_nx_framegen_configure( settings.gl_framegen );
            wine_nx_framegen_blur_configure( settings.motion_blur );
            wine_nx_framegen_depth_configure( settings.framegen_depth );
            for (int i = 0; i < FRAMEGEN_DEPTH_KEYS; i++)
            {
                const int choice = settings.framegen_depth_adjust[i];

                wine_nx_framegen_depth_adjust( i, framegen_depth_keys[i].choices[choice].value );
                if (choice && (settings.framegen_depth || settings.ambient_occlusion))
                    log_line( "[INIT] the game's depth buffer, by hand: %s=%s", framegen_depth_keys[i].key,
                              framegen_depth_keys[i].choices[choice].text );
            }
            wine_nx_ambient_occlusion = wine_nx_ambient_occlusion_began = settings.ambient_occlusion;
            wine_nx_ambient_occlusion_view = settings.ambient_occlusion_view;
            wine_nx_bloom = settings.bloom;
            wine_nx_bump_mapping = settings.bump_mapping;
            wine_nx_clarity = settings.clarity;
            wine_nx_trails = settings.trails;
            wine_nx_sharpness_by_depth = settings.upscaling == 1 && settings.sharpness_by_depth;
            wine_nx_sharpness_by_depth_began = wine_nx_sharpness_by_depth || settings.ambient_occlusion || settings.bump_mapping;
            wine_nx_distance_fog = settings.distance_fog;
            wine_nx_distance_fog_began = settings.distance_fog || settings.bloom || settings.bump_mapping || settings.ambient_occlusion;
            wine_nx_scanlines_configure( settings.scanlines, settings.scanlines_coarse );
            wine_nx_film_grain_configure( settings.film_grain );
            wine_nx_vignette_configure( settings.vignette );
            wine_nx_round_corners_configure( settings.rounded_corners );
            wine_nx_vk_aa_configure( settings.anti_aliasing, launcher_aa_thresholds[settings.anti_aliasing_threshold],
                                     settings.anti_aliasing_color_edges, settings.anti_aliasing_sharpening,
                                     launcher_fxaa_presets[settings.fxaa_quality] );
            /* The program's texture filtering: nvc0 and NVK read these for
             * each sampler they make (nv50_state.c, nvk_sampler.c), so the program's OpenGL, Direct3D
             * and Vulkan all have them. */
            if (settings.anisotropy)
            {
                char level[8];

                snprintf( level, sizeof(level), "%d", launcher_anisotropy_levels[settings.anisotropy] );
                setenv( "NOUVEAU_SWITCH_TEX_ANISO", level, 1 );
            }
            if (settings.texture_hq) setenv( "NOUVEAU_SWITCH_TEX_HQ", "1", 1 );
            if (settings.texture_clamp_lod_bias) setenv( "NOUVEAU_SWITCH_TEX_CLAMP_LOD_BIAS", "1", 1 );
            if (settings.anisotropy || settings.texture_hq || settings.texture_clamp_lod_bias)
                log_line( "[NXGL] texture filtering from the program's settings: anisotropic %s, "
                          "trilinear optimization %s, negative LOD bias %s",
                          launcher_anisotropy_labels[settings.anisotropy],
                          settings.texture_hq ? "off" : "on",
                          settings.texture_clamp_lod_bias ? "clamped to 0" : "kept" );
            /* The program's own audio profile over the launcher's. */
            if (settings.audio_profile)
            {
                int driver = audio_profile_driver( settings.audio_profile );

                audio_profile_environment( driver );
                log_line( "[AUDIO] profile %s, from the program's settings", audio_driver_texts[driver] );
            }
            /* The program's OpenAL: OpenAL Soft's from the DLL repository, or
             * the library Windows would have. */
            runtime_openal = settings.openal;
            runtime_directsound = settings.directsound;
#ifdef WINE_NX_LSFG
            wine_nx_lsfg_configure( settings.lsfg_enabled, settings.lsfg_performance, settings.lsfg_flow );
#endif
            memcpy( runtime_vkd3d_version, settings.vkd3d_version, sizeof(runtime_vkd3d_version) );
            memcpy( runtime_dxvk_version, settings.dxvk_version, sizeof(runtime_dxvk_version) );
            if (runtime_d3d != LAUNCHER_D3D_WINE)
            {
                struct launcher_kv graphics;
                struct dxvk_version selected;
                USHORT machine;

                if (!launcher_dxvk_config( &settings, graphics.text, sizeof(graphics.text) ))
                    return return_to_launcher();
                if (!runtime_target_machine( target, &machine ))
                {
                    dxvk_resolve_version( runtime_dxvk_source, RUNTIME_DIR, machine, runtime_dxvk_version, &selected );
                    if (selected.installed && !dxvk_options_apply( &kv, runtime_dxvk_source, selected.version,
                                                                  graphics.text, sizeof(graphics.text) ))
                    {
                        log_line( "[DXVK] graphics settings exceed the configuration limit" );
                        return return_to_launcher();
                    }
                }
                {
                    struct launcher_kv game;
                    char game_conf[520], *slash;

                    snprintf( game_conf, sizeof(game_conf), "%s", target );
                    if ((slash = strrchr( game_conf, '/' )) &&
                        (size_t)(slash + 1 - game_conf) + sizeof("dxvk.conf") <= sizeof(game_conf))
                    {
                        strcpy( slash + 1, "dxvk.conf" );
                        if (!launcher_kv_load( &game, game_conf ))
                            log_line( "[DXVK] %s left out: too large, or it could not be read", game_conf );
                        else if (game.size)
                            log_line( launcher_dxvk_config_add( graphics.text, sizeof(graphics.text),
                                                                game.text, game.size )
                                      ? "[DXVK] %s read after the launcher's settings"
                                      : "[DXVK] %s left out: too large", game_conf );
                    }
                }
                graphics.size = strlen( graphics.text );
                if (!launcher_kv_save( &graphics, WINE_USER_DIR "/AppData/Local/Autorun/dxvk.conf" ))
                {
                    log_line( "[DXVK] could not write graphics settings" );
                    return return_to_launcher();
                }
                log_line( "[DXVK] HUD %s, frame limit %s, VSync %s",
                          launcher_hud_labels[settings.dxvk_hud], launcher_frame_limit_labels[settings.frame_limit],
                          settings.vsync ? "on" : "off" );
            }
#endif
            log_line( "[SETTINGS] %s: verbose %s, profiler %s, windows %s, Direct3D %s", settings_path,
                      settings.verbose < 0 ? "global" : settings.verbose ? "on" : "off",
                      settings.profile < 0 ? "global" : settings.profile ? "on" : "off",
                      settings.framebuffer < 0 ? "global" : settings.framebuffer ? "framebuffer" : "compositor",
#ifdef WINE_NX_MESA_SWITCH
                      settings.d3d == LAUNCHER_D3D_WINE ? "Wine" :
                      settings.d3d == LAUNCHER_D3D_DXVK ? "DXVK" : "DXVK + VKD3D" );
#else
                      settings.d3d != LAUNCHER_D3D_WINE ? "Wine (DXVK needs the Vulkan runtime)" : "Wine" );
#endif
        }
    }

    /* Views of files read on demand (horizon.c, horizon_lazy_file_view_wanted):
     * lazy-file-views=1 in the program's settings, or lazy-file-views.txt in
     * its folder, which a game's own setup can leave there. */
    if (!wine_nx_lazy_file_views)
    {
        char marker[520];
        const char *slash = strrchr( target, '/' );
        int length = slash ? snprintf( marker, sizeof(marker), "%.*slazy-file-views.txt",
                                       (int)(slash + 1 - target), target ) : -1;

        if (length > 0 && (size_t)length < sizeof(marker) && !access( marker, F_OK ))
            wine_nx_lazy_file_views = 1;
    }

    open_game_log( target );
    log_line( "wine-nx-runtime: generic Wine ntdll PE loader path" );
    log_line( "[BUILD] %s%s%s", WINE_NX_RUNTIME_BUILD, WINE_NX_BUILD_ID[0] ? " made from " : "", WINE_NX_BUILD_ID );
#ifdef WINE_NX_MESA_SWITCH
    log_line( "[DRIVER] %s", wine_nx_mesa_driver() );
#endif
    runtime_boost_thread_limit();
    runtime_choose_locale( runtime_language );
    log_line( "[SYNC] %s", horizon_fast_sync_enabled ? "Horizon queued waits" : "Standard" );
    /* Only now, for the game: the launcher's waits are left as they were. */
    horizon_cs_wait_slices = runtime_cs_wait_slices;
    log_line( "[INIT] a critical section's wait (cs-wait-slices): %s",
              runtime_cs_wait_slices
                  ? "on: looked at every 50 ms, and a section given without a wake is taken within 50 ms, not after "
                    "5 s; a [CSWAIT] line says it, cs-wait-slices=0 in the game's settings turns it off"
                  : "off: a section given without a wake is taken after 5 s, as before; a [CSWAIT] line still says "
                    "it (cs-wait-slices=0)" );
    log_line( "[SYNC] server threads: %s",
              !horizon_server_pool_wanted ? "one for each of the program's threads"
              : horizon_fast_sync_enabled ? "shared (server-pool)"
              : "one for each of the program's threads; sharing them needs Horizon synchronization" );
    wine_nx_thread_configure_cores( runtime_four_cores );
    log_line( "[SDCACHE] %s", sd_cache ? "sdmc reads cached: 128 KB chunks, 8 per file, 32 to 192 MB in all"
                                      : "no sdmc device; reads are not cached" );
    if (wine_nx_lazy_file_views)
        log_line( "[INIT] views of files read on demand (lazy-file-views): only the parts a program touches come from the card" );
    if (wine_nx_gl_old_extensions)
        log_line( "[INIT] old OpenGL extension list (gl-old-extensions): a program is shown the extensions an old driver had" );
    if (wine_nx_gl_no_finish)
        log_line( "[INIT] no waiting for the GPU (gl-no-finish): an OpenGL program's glFinish hands its work over and goes on" );
    if (wine_nx_render_width)
        log_line( "[INIT] render resolution %dx%d (render-resolution): an OpenGL program's picture is drawn at most "
                  "this large, whatever its own menu says, and enlarged when shown",
                  wine_nx_render_width, wine_nx_render_height );
    /* Read by the 32-bit opengl32 when it loads (dlls/opengl32/wgl.c). */
    if (runtime_gl_batch_off)
    {
        setenv( "WINE_NX_GL_BATCH", "0", 1 );
        log_line( "[INIT] OpenGL call batches off (gl-batch=0): a 32-bit program's calls cross one by one" );
    }
    else unsetenv( "WINE_NX_GL_BATCH" );
    {
        char mb[16];

        if (runtime_video_memory_mb)
        {
            snprintf( mb, sizeof(mb), "%d", runtime_video_memory_mb );
            setenv( "WINE_NX_VIDEO_MEMORY_MB", mb, 1 );
            log_line( "[INIT] video memory reported to the program: %d MB (video-memory)", runtime_video_memory_mb );
        }
        else unsetenv( "WINE_NX_VIDEO_MEMORY_MB" );
        if (runtime_memory_mb)
        {
            snprintf( mb, sizeof(mb), "%d", runtime_memory_mb );
            setenv( "WINE_NX_MEMORY_MB", mb, 1 );
            log_line( "[INIT] memory reported to the program: %d MB (memory)", runtime_memory_mb );
        }
        else unsetenv( "WINE_NX_MEMORY_MB" );
    }
    if (wine_nx_large_address_aware)
        log_line( "[INIT] large address aware (large-address-aware): a 32-bit program gets addresses up to 4 GB" );
    log_line( "[INIT] verbose traces %s (verbose.txt)", wine_nx_runtime_verbose ? "on" : "off" );
    log_line( "[INIT] profiler %s (profile.txt)", runtime_profile ? "on" : "off" );
    log_line( "[INIT] thread orchestrator %s, lock wait boost %s", runtime_orchestrator ? "on" : "off",
              &carafe_lock_boost_enabled && carafe_lock_boost_enabled ? "on" : "off" );
    __atomic_store_n( &runtime_program_settings_read, 1, __ATOMIC_RELEASE );
    log_line( "[INIT] windows shown by %s", wine_nx_compositor_mode ? "the OpenGL compositor" : "the framebuffer" );
    log_line( "[INIT] display mode emulation %s (mode-emulation)%s", wine_nx_emulate_modeset ? "on" : "off",
              wine_nx_emulate_modeset ? "" : ": a program's OpenGL draws to the window's surface itself" );
    if (wine_nx_fps_counter)
        log_line( "[INIT] frame rate counter on (DXVK HUD %s): drawn over a game's OpenGL frames, DXVK's "
                  "HUD over its Vulkan ones", launcher_hud_labels[runtime_dxvk_hud] );
    log_wine_mono();
    log_line( "[INIT] FPSLocker %s (fpslocker)%s", wine_nx_fpslocker ? "on" : "off",
              wine_nx_fpslocker ? ": the frame rate goes to it, its target and display sync come back" : "" );
#ifdef WINE_NX_MESA_SWITCH
    /* Said once more here: the lines of when it was chosen come before the
     * program's own log begins, and a log sent from the card had no word of
     * which driver drew or whether NVK compressed its images. */
    {
        const char *driver = getenv( "MESA_SWITCH_GL_DRIVER" ), *debug = getenv( "NVK_DEBUG" );
        int zink = driver && !strcmp( driver, "zink" );

        log_line( "[INIT] OpenGL through %s%s", zink ? "Zink on NVK" : "nvc0",
                  !zink ? "" : debug && strstr( debug, "no_compression" ) ?
                  "; NVK image compression off (nvk-compression in " CONFIG_FILE " turns it on)" :
                  "; NVK image compression on (nvk-compression in " CONFIG_FILE ")" );
    }
#endif
    log_line( "[INIT] VSync %s (vsync): %s", wine_nx_vsync ? "on" : "off",
              wine_nx_vsync ? "OpenGL and wined3d frames wait for the display's refresh, whatever the game asks"
                            : "OpenGL and wined3d frames go out at once, whatever the game asks" );
    log_line( "[INIT] low latency %s (low-latency)%s", wine_nx_low_latency ? "on" : "off",
              wine_nx_low_latency ? ": an OpenGL frame begins as late as it can still be shown at the next "
              "refresh, one frame queued ahead of the GPU for wined3d and DXVK" : "" );
    log_line( "[INIT] automatic refresh rate %s (auto-refresh)%s", wine_nx_auto_refresh ? "on" : "off",
              !wine_nx_auto_refresh ? "" : wine_nx_fpslocker ? ": in handheld mode the panel's rate follows the "
              "game's frames, 45 or 40 to 60 Hz in steps of 5, through SaltyNX, while FPSLocker has no target"
              : ", but it goes through FPSLocker's bridge, which fpslocker=0 turns off" );
#ifdef WINE_NX_MESA_SWITCH
    if (!wine_nx_gl_framegen && wine_nx_framegen_blur)
        log_line( "[INIT] motion blur %s (motion-blur) without frame generation: over the game's own frames, none made between "
                  "them%s", launcher_motion_blur_values[wine_nx_framegen_blur],
                  wine_nx_framegen_depth ? "; with the game's depth buffer (framegen-depth)" : "" );
    log_line( "[INIT] frame generation %s (gl-framegen)%s%s%s",
              wine_nx_gl_framegen == 2 ? "adaptive" : wine_nx_gl_framegen ? "locked" : "off",
              wine_nx_gl_framegen == 2 ? ": frames made between a game's, OpenGL, Vulkan or Direct3D, while it is "
              "slower than the screen, its own as they come otherwise" : wine_nx_gl_framegen ? ": a frame made "
              "between each two of a game's, OpenGL, Vulkan or Direct3D, which is held to half the screen's rate" : "",
              !wine_nx_gl_framegen || !wine_nx_framegen_blur ? "" : wine_nx_framegen_blur == 3 ?
              "; motion blur strong (motion-blur)" : wine_nx_framegen_blur == 2 ? "; motion blur medium (motion-blur)" : "; motion blur light (motion-blur)",
              wine_nx_gl_framegen && wine_nx_framegen_depth ? "; with the game's depth buffer (framegen-depth)" : "" );
    if (wine_nx_ambient_occlusion)
        log_line( "[INIT] ambient occlusion %s (ambient-occlusion): shadows in corners from the game's depth buffer%s",
                  launcher_ambient_occlusion_values[wine_nx_ambient_occlusion], !wine_nx_ambient_occlusion_view ? "" :
                  wine_nx_ambient_occlusion_view == 1 ? "; they alone are shown (ambient-occlusion-view)" :
                  "; how far away things are is shown (ambient-occlusion-view)" );
    if (wine_nx_bloom)
        log_line( "[INIT] bloom %s (bloom): what is bright shines onto what is round it", launcher_scanlines_values[wine_nx_bloom] );
    if (wine_nx_bump_mapping)
        log_line( "[INIT] bump mapping %s (bump-mapping): what textures paint has a relief", launcher_scanlines_values[wine_nx_bump_mapping] );
    if (wine_nx_clarity)
        log_line( "[INIT] clarity %s (clarity): what differs from its surroundings does more",
                  launcher_scanlines_values[wine_nx_clarity] );
    if (wine_nx_trails)
        log_line( "[INIT] trails %s (trails): what moves leaves an echo of itself behind",
                  launcher_scanlines_values[wine_nx_trails] );
    if (wine_nx_sharpness_by_depth)
        log_line( "[INIT] FSR's sharpening fades with distance (sharpness-by-depth), where the game's depth buffer is found" );
    if (wine_nx_distance_fog)
        log_line( "[INIT] distance fog %s (distance-fog): over what is far away, in an OpenGL game whose own matrices say what that is",
                  launcher_scanlines_values[wine_nx_distance_fog] );
#endif
    log_line( "[INIT] yield backoff %s (yield-backoff)%s", wine_nx_yield_backoff ? "on" : "off",
              wine_nx_yield_backoff ? ": after 2 ms of quick Sleep(0) or SwitchToThread, each sleeps 100 us" : "" );
    log_line( "[TARGET] %s", target );
    __atomic_store_n( &stall_watch_armed, 1, __ATOMIC_RELEASE );
    if (wine_nx_fpslocker && !runtime_components_run) wine_nx_saltynx_start();

    status = runtime_target_machine( target, &target_machine );
    if (status || (status = horizon_set_process_machine( target_machine )))
    {
        log_line( "[FAIL] target machine status=%08x", status );
        if (autorun)
        {
            wine_nx_program_exit_code = status ? (unsigned int)status : 0xC000007Bu;
            return return_to_launcher();
        }
        park_forever();
    }
    main_image_info.Machine = target_machine;
    if (runtime_fex)
    {
#ifdef WINE_NX_FEX
        const char *cpu_module = target_machine == IMAGE_FILE_MACHINE_AMD64 ?
                                 WINE_SYSTEM_DIR "/libarm64ecfex.dll" :
                                 WINE_SYSTEM_DIR "/libwow64fex.dll";

        /* wow64.dll, or ntdll in a 64-bit program, loads its CPU module by name
         * from system32, so the build this program is set to has to be the file
         * there before it starts. The module of the other kind of program goes
         * back to the stock one: that is what one started from here will load. */
        {
            const int x64 = target_machine == IMAGE_FILE_MACHINE_AMD64;
            const enum fex_module module = x64 ? FEX_MODULE_ARM64EC : FEX_MODULE_WOW64;
            const char *name = x64 ? "/libarm64ecfex.dll" : "/libwow64fex.dll";
            struct dxvk_version fex = {0};
            char carafe[896] = "";
            int changed = 0;

            if (runtime_fex_carafe && (x64 || target_machine == IMAGE_FILE_MACHINE_I386))
            {
                dxvk_resolve_version( DXVK_FEX_BACKEND( runtime_fex_carafe ), RUNTIME_DIR, target_machine,
                                      runtime_fex_version, &fex );
                if (!fex.installed ||
                    !dxvk_release_path( DXVK_FEX_BACKEND( runtime_fex_carafe ), RUNTIME_DIR, target_machine, fex.version,
                                        carafe, sizeof(carafe) - sizeof("/libarm64ecfex.dll") ))
                {
                    log_line( "[FEX] %s build %s is not installed; using the stock FEX",
                              DXVK_FEX_BUILD_NAME( runtime_fex_carafe ),
                              runtime_fex_version[0] ? runtime_fex_version : "(newest)" );
                    carafe[0] = 0;
                }
                else strcat( carafe, name );
            }
            wine_nx_fex_build_select( RUNTIME_DIR, x64 ? FEX_MODULE_WOW64 : FEX_MODULE_ARM64EC, NULL, NULL );
            switch (wine_nx_fex_build_select( RUNTIME_DIR, module, carafe[0] ? carafe : NULL, &changed ))
            {
            case FEX_BUILD_CARAFE:
                runtime_fex_carafe_active = 1;
                log_line( "[FEX] %s build %s%s", DXVK_FEX_BUILD_NAME( runtime_fex_carafe ), fex.version,
                          changed ? " put in system32" : "" );
                break;
            case FEX_BUILD_STOCK:
                if (changed) log_line( "[FEX] stock build put back in system32" );
                break;
            case FEX_BUILD_NO_CARAFE:
                log_line( "[FEX] %s build %s cannot be read; system32's FEX is used as it is",
                          DXVK_FEX_BUILD_NAME( runtime_fex_carafe ), fex.version );
                break;
            case FEX_BUILD_NO_STOCK:
                /* The options that are Carafe's stay off: which Carafe build
                 * this is was not this program's choice. */
                log_line( "[FEX] no copy of the stock FEX is kept; a Carafe build stays in system32. "
                          "Settings > System > Windows DLLs brings the stock one back" );
                break;
            case FEX_BUILD_IO:
                log_line( "[FEX] the FEX build in system32 could not be changed; it is used as it is" );
                break;
            }
        }
        if ((target_machine != IMAGE_FILE_MACHINE_AMD64 && target_machine != IMAGE_FILE_MACHINE_I386) ||
            access( cpu_module, R_OK ))
        {
            log_line( "[FAIL] FEX CPU module missing or unsupported target: %04x (%s)", target_machine, cpu_module );
            if (autorun)
            {
                wine_nx_program_exit_code = 0xC0000135u;
                if (carafeErrorMissingDll)
                    carafeErrorMissingDll( target_machine == IMAGE_FILE_MACHINE_AMD64
                                           ? "libarm64ecfex.dll" : "libwow64fex.dll" );
            }
            return return_to_launcher();
        }
        if (wine_nx_fex_exception_attach())
        {
            log_line( "[FAIL] FEX exception setup failed" );
            return return_to_launcher();
        }
        wine_nx_fex_active = 1;
#else
        log_line( "[FAIL] this runtime was built without FEX" );
        return return_to_launcher();
#endif
    }
    log_line( "[CPU] %s", target_machine == IMAGE_FILE_MACHINE_ARM64 ? "Native ARM64" :
                         !runtime_fex ? "Box64" : runtime_fex_carafe_active && runtime_fex_carafe == 2 ? "FEX (Experimental)" :
                         runtime_fex_carafe_active ? "FEX (Carafe)" :
                         "FEX, the DLL repository's (FEX-2612.1 from the fork)" );
#ifdef WINE_NX_AMD64
    if (target_machine == IMAGE_FILE_MACHINE_AMD64)
    {
        void *start, *end;

        horizon_get_address_space_limits( &start, &end );
        if ((ULONG_PTR)end < 0x8000000000ULL)
        {
            log_line( "[FAIL] AMD64 requires the 39-bit forwarder; current address space %p-%p", start, end );
            return return_to_launcher();
        }
    }
#endif
#ifdef WINE_NX_SWAP_POC
    {
        struct launcher_kv kv;
        if (launcher_kv_load( &kv, RUNTIME_DIR "/launcher.txt" ) &&
            launcher_kv_get_int( &kv, "swap-mb", 0 ))
        {
            unsigned int size = launcher_kv_get_int( &kv, "swap-mb", 0 );
            u64 bits = 0;
            svcGetInfo( &bits, InfoType_AslrRegionSize, CUR_PROCESS_HANDLE, 0 );
            if (bits < (UINT64_C(1) << 36) || swap_file_open( &game_swap, RUNTIME_DIR "/swap-poc", size ))
            {
                log_line( "[SWAP-GAME] startup failed: check SD swap files and the 39-bit forwarder (errno=%d fs=0x%x)",
                          errno, game_swap.store.fs_error );
                return return_to_launcher();
            }
            struct horizon_swap_storage storage = { &game_swap, swap_file_save, swap_file_load,
                                                    swap_file_discard, game_swap.store.size };
            horizon_swap_configure( &storage );
            __atomic_store_n( &game_swap_open, 1, __ATOMIC_RELEASE );
            log_line( "[SWAP-GAME] enabled capacity=%uMiB reserve=128MiB path=" RUNTIME_DIR "/swap-poc", size );
        }
    }
#endif
    wine_nx_runtime_platform_init();
    log_line( "[INIT] Wine paths/unix bridge ready" );
    virtual_init();
    log_line( "[INIT] virtual memory ready" );
    /* After the last restart for the layout above. */
    runtime_home_flush_start();
    server_init_process( virtual_alloc_first_thread_data() );
    log_line( "[INIT] server process initialized" );

    wine_nx_runtime_environment_init();
    log_line( "[INIT] Wine NLS/environment ready" );
    status = map_pe_image( target, &module, &view_size );
    if (status || !runtime_describe_image( module, view_size, &entry ))
    {
        log_line( "[FAIL] map target status=%08x", status );
        if (autorun)
        {
            wine_nx_program_exit_code = status ? (unsigned int)status : 0xC0000135u;
            return return_to_launcher();
        }
        park_forever();
    }
    main_module = module;
    virtual_alloc_first_teb();
    teb = NtCurrentTeb();
    if (!teb || NtCurrentTeb() != teb || !teb->Peb)
    {
        log_line( "[FAIL] virtual_alloc_first_teb" );
        park_forever();
    }
    if ((status = runtime_apply_startup_compat( target, module, view_size )))
    {
        log_line( "[FAIL] startup compatibility status=%08x", status );
        park_forever();
    }
    if ((status = runtime_prepare_prince_of_persia( target )))
        log_line( "[WARN] Prince of Persia resolution setup status=%08x", status );
    if (!game_settings_prepare( WINE_ROOT, target, target_machine ))
        log_line( "[WARN] Could not prepare game settings for %s", target );
    /* Upstream's start_main_thread does this; without it the PEB (and the
     * WoW64 PEB copied from it) reports zero processors to GetSystemInfo. */
    init_cpu_info();
    teb->Peb->NumberOfProcessors = cpu_count;
    /* Upstream's dbg_init also copies the debug channels to the page after
     * the WoW64 PEB, where the Windows-side ntdlls look them up. Left zeroed,
     * every channel is off there, so loader errors such as a missing DLL never
     * reach the log. dbg_init itself is not called because it moves the
     * unix-side debug buffers into TEBs, which the runtime's threads lack. */
    {
        struct __wine_debug_channel *options = (void *)((char *)teb->Peb + 2 * page_size);
        static const char channels[][15] = { "iphlpapi", "secur32", "winsock" };
        unsigned int i = 0;

        for (; wine_nx_runtime_verbose && i < ARRAY_SIZE(channels); i++)
        {
            memcpy( options[i].name, channels[i], sizeof(channels[i]) );
            options[i].flags = (1 << __WINE_DBCL_ERR) | (1 << __WINE_DBCL_WARN) |
                               (1 << __WINE_DBCL_FIXME) | (1 << __WINE_DBCL_TRACE);
        }
        options[i].name[0] = 0;
        /* Wine reports a good deal at warning level and returns quietly after
         * it, which is where wined3d refuses to start, so verbose runs want it. */
        options[i].flags = (1 << __WINE_DBCL_ERR) |
                           (wine_nx_runtime_verbose ? (1 << __WINE_DBCL_FIXME) | (1 << __WINE_DBCL_WARN) : 0);
    }
    {
        unsigned long long total, used;

        horizon_get_memory_info( &total, &used );
        log_line( "[INIT] processors=%u memory=%llu MB used=%llu MB", (unsigned int)teb->Peb->NumberOfProcessors,
                  total >> 20, used >> 20 );
    }
    wine_nx_start_user_shared_data_clock();
    log_line( "[INIT] shared data clock initialized" );

#ifdef WINE_NX_AMD64
    if (target_machine != IMAGE_FILE_MACHINE_AMD64)
#endif
    {
        status = runtime_init_process_done( NULL );
        if (status)
        {
            log_line( "[FAIL] init_process_done status=%08x", status );
            if (autorun)
            {
                wine_nx_program_exit_code = (unsigned int)status;
                return return_to_launcher();
            }
            park_forever();
        }
    }

    /* Profiling creates a native sampler thread and instruments server calls.
     * Keep both out of the first PE section mapping and process initialization:
     * those paths must finish before optional profiling can perturb startup. */
    horizon_server_profile_enabled = runtime_profile;
    if (runtime_profile)
    {
        extern void wine_nx_profile_start( void );
        wine_nx_profile_start();
    }

    /* With the image mapped, so no thread-local page can be put where it has
     * to go, and before the program runs or makes a thread of its own. */
    if (!low_window_available) hold_thread_local_pages();
    else log_line( "[TLS] kernel TLS stays above 4 GiB; placeholder threads not needed" );
    {
        extern void carafeErrorResetStartTick( void ) __attribute__((weak));
        extern void carafeLoadingStart( void ) __attribute__((weak));

        if (!runtime_components_run && carafeErrorResetStartTick) carafeErrorResetStartTick();
        if (wine_nx_compositor_mode && !runtime_components_run && carafeLoadingStart) carafeLoadingStart();
    }
    __atomic_store_n( &wine_nx_overlay_poll_armed, 1, __ATOMIC_RELEASE );
    if (!wine_nx_compositor_enabled() || !wine_nx_watch_window_pictures) appletNotifyRunning( NULL );
    {
        params = runtime_create_process_params( target, &main_nt_name, dos_path, sizeof(dos_path) );
        if (!params)
        {
            log_line( "[FAIL] process parameter allocation" );
            if (autorun)
            {
                wine_nx_program_exit_code = 0xC0000017u;
                return return_to_launcher();
            }
            park_forever();
        }
        runtime_init_peb_process( teb, module, params );
        set_load_order_app_name( params->ImagePathName.Buffer );
        log_line( "[PEB] image=%s nt=\\??\\%s", dos_path, dos_path );

#ifdef WINE_NX_AMD64
        if (target_machine == IMAGE_FILE_MACHINE_AMD64)
        {
            BOOL suspend = FALSE;
            extern void wine_nx_start_arm64ec_thread( PRTL_THREAD_START_ROUTINE, void *, BOOL, TEB * );

            status = runtime_prepare_arm64ec();
            if (!status) status = runtime_init_process_done( &suspend );
            log_line( "[AMD64] startup status=%08x", status );
            if (!status && autorun)
            {
                svcSetThreadPriority( CUR_THREAD_HANDLE, 0x3b );
                wine_nx_thread_register( 'w', HandleToULong( teb->ClientId.UniqueThread ), teb );
                wine_nx_start_arm64ec_thread( (PRTL_THREAD_START_ROUTINE)entry, teb->Peb, suspend, teb );
                park_forever();
            }
            if (autorun)
            {
                wine_nx_program_exit_code = status ? (unsigned int)status : 0xC0000142u;
                if (carafeErrorMissingDll && wine_nx_loader_last_import_dll()[0])
                    carafeErrorMissingDll( wine_nx_loader_last_import_dll() );
                return return_to_launcher();
            }
            park_forever();
        }
#endif
#ifdef WINE_NX_BOX64_INTERPRETER
        if (target_machine == IMAGE_FILE_MACHINE_I386)
        {
            status = runtime_start_wow64( module, entry, params, &main_nt_name, autorun );
            log_line( "[WOW64] startup status=%08x", status );
            if (status && autorun)
            {
                wine_nx_program_exit_code = (unsigned int)status;
                if (carafeErrorMissingDll && wine_nx_loader_last_import_dll()[0])
                    carafeErrorMissingDll( wine_nx_loader_last_import_dll() );
                return return_to_launcher();
            }
            park_forever();
        }
#endif
        registered_main = register_module( target, module, view_size, 1 );
        if (registered_main)
        {
            status = wine_nx_loader_bootstrap( &main_nt_name );
            log_line( "[LDR] bootstrap status=%08x", status );
            if (!status)
            {
                ldr_status = wine_nx_loader_fixup_main_imports();
                log_line( "[LDR] fixup_imports status=%08x", ldr_status );
                if (ldr_status && wine_nx_loader_last_import_dll()[0])
                    log_line( "[LDR] last failed import=%s status=%08x",
                              wine_nx_loader_last_import_dll(),
                              wine_nx_loader_last_import_status() );
                if (ldr_status && wine_nx_loader_last_open_path()[0])
                    log_line( "[LDR] last dll open=%s status=%08x",
                              wine_nx_loader_last_open_path(),
                              wine_nx_loader_last_open_status() );
                if (ldr_status && wine_nx_loader_last_export_diag()[0])
                    log_line( "[LDR] export diag=%s", wine_nx_loader_last_export_diag() );
                if (!ldr_status)
                {
                    attach_status = wine_nx_loader_attach_main();
                    log_line( "[LDR] process_attach status=%08x", attach_status );
                }
            }
        }
        log_line( "[READY] PE image is mapped by Wine ntdll; entry=%p", entry );
        if (autorun && !ldr_status && !attach_status)
        {
            log_line( "[RUN] run-entry.txt enabled; jumping to PE entry after Wine loader attach" );
            log_line( "[RUN] entry returned %d", call_pe_entry_point( entry ) );
        }
        else if (autorun)
        {
            /* Nothing will draw now, so the screen goes back to being the only
             * place this can be read without a computer. */
            wine_nx_console_quiet = 0;
            log_line( "[BLOCK] run-entry.txt enabled, but loader status import=%08x attach=%08x",
                      ldr_status, attach_status );
            wine_nx_program_exit_code = ldr_status ? (unsigned int)ldr_status :
                                        attach_status ? (unsigned int)attach_status : 0xC0000135u;
            if (carafeErrorMissingDll && wine_nx_loader_last_import_dll()[0])
                carafeErrorMissingDll( wine_nx_loader_last_import_dll() );
            return return_to_launcher();
        }
    }

    park_forever();
    return 0;
}
