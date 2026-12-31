/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 *
 * "Send the logs to Claude": what a game's last run left in logs/ and the
 * game's settings go into a folder of their own in a private repository
 * (log_upload.c). The user sees what goes and where before anything does.
 */
#include <dirent.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>

#include "launcher.h"
#include "launcher_list.h"
#include "launcher_logs.h"
#include "launcher_settings.h"
#include "log_upload.h"

#define LOGS_TITLE "Send the logs to Claude"
/* A run's files are written until it ends; others lie about from earlier. */
#define LOGS_SAME_RUN (15 * 60)
#define LOGS_FILES 16

static void trace( const char *format, ... ) __attribute__((format(printf, 1, 2)));
static void trace( const char *format, ... )
{
    char line[500];
    va_list args;

    va_start( args, format );
    vsnprintf( line, sizeof(line), format, args );
    va_end( args );
    wine_nx_runtime_trace( line );
}

struct logs_file
{
    char path[512], name[160];
    unsigned long long size;
    time_t written;
    int log;
};

struct logs_job
{
    struct log_upload up;
    struct logs_file files[LOGS_FILES];
    int count;
    char folder[220], commit[200], message[300], about[4096];
    enum log_upload_result result;
    SDL_atomic_t at, sent, done, cancel;
};

/* As runtime.c's open_game_log names a program's log. */
static void logs_program_name( const char *program, char *out, size_t size )
{
    const char *base = strrchr( program, '/' );
    size_t i, len;

    base = base ? base + 1 : program;
    for (i = 0; base[i] && i < size - 1; i++)
    {
        const char c = base[i];

        out[i] = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                 c == '.' || c == '-' || c == '_' ? c : '-';
    }
    out[i] = 0;
    if ((len = strlen( out )) > 4 && !strcasecmp( out + len - 4, ".exe" )) out[len - 4] = 0;
}

static struct logs_file *logs_add( struct logs_job *job, const char *path, const char *name, int log )
{
    struct logs_file *file;
    struct stat st;

    if (job->count == LOGS_FILES || stat( path, &st ) || !S_ISREG( st.st_mode ) || !st.st_size) return NULL;
    file = &job->files[job->count++];
    snprintf( file->path, sizeof(file->path), "%s", path );
    snprintf( file->name, sizeof(file->name), "%s", name );
    file->size = st.st_size;
    file->written = st.st_mtime;
    file->log = log;
    return file;
}

/* The log of the game's last run and what was written beside it then, and the
 * settings it ran with. Returns how many of them are logs. */
static int logs_collect( struct logs_job *job, const struct launcher_logs *logs )
{
    static const char *const kinds[] = { "", "_verbose", "_profiler", "_verbose_profiler" };
    static const char *const beside[] = { "jit-blocks.txt", "horizon-trace.log", "stdout.txt", "stderr.txt" };
    static const struct { const char *suffix, *name; } own[] =
    {
        { ".args.txt", "game.args.txt" }, { ".keys.txt", "game.keys.txt" }, { ".box64.txt", "game.box64.txt" },
    };
    static const char *const shared[][2] = { { "config/settings.json", "settings.json" }, { "config/keys.txt", "keys.txt" } };
    char program[128], name[160], path[512];
    int newest = -1, i, count = 0;

    logs_program_name( logs->program, program, sizeof(program) );
    for (i = 0; i < 4; i++)
    {
        snprintf( name, sizeof(name), "%s%s.log", program, kinds[i] );
        snprintf( path, sizeof(path), "%s/logs/%s", logs->root, name );
        if (!logs_add( job, path, name, 1 )) continue;
        /* The runs before it had other settings and say nothing of this one. */
        if (newest < 0) newest = job->count - 1;
        else
        {
            if (job->files[job->count - 1].written >= job->files[newest].written)
                job->files[newest] = job->files[job->count - 1];
            job->count--;
        }
    }
    if (newest < 0) return 0;
    for (count = 1, i = 0; i < 4; i++)
    {
        const struct logs_file *file;

        snprintf( path, sizeof(path), "%s/logs/%s", logs->root, beside[i] );
        if (!(file = logs_add( job, path, beside[i], 1 ))) continue;
        if (file->written && job->files[newest].written &&
            llabs( (long long)file->written - (long long)job->files[newest].written ) > LOGS_SAME_RUN) job->count--;
        else count++;
    }
    if (launcher_program_settings_path( logs->root, logs->program, path, sizeof(path) ))
        logs_add( job, path, "game.wine-nx.txt", 0 );
    for (i = 0; i < 3; i++)
        if (launcher_sibling_path( logs->program, own[i].suffix, path, sizeof(path) ))
            logs_add( job, path, own[i].name, 0 );
    snprintf( path, sizeof(path), "%s", logs->program );
    if (strrchr( path, '/' ))
    {
        snprintf( strrchr( path, '/' ), sizeof(path) - (strrchr( path, '/' ) - path), "/dxvk.conf" );
        logs_add( job, path, "dxvk.conf", 0 );
    }
    for (i = 0; i < 2; i++)
    {
        snprintf( path, sizeof(path), "%s/%s", logs->root, shared[i][0] );
        logs_add( job, path, shared[i][1], 0 );
    }
    return count;
}

static int logs_cancelled( void *data ) { return SDL_AtomicGet( &((struct logs_job *)data)->cancel ); }

static int logs_worker( void *data )
{
    struct logs_job *job = data;
    char path[420], *packed;
    size_t size;

    job->result = log_upload_check( &job->up, job->message, sizeof(job->message) );
    for (int i = 0; i < job->count && job->result == LOG_UPLOAD_OK; i++)
    {
        enum log_upload_result result;

        SDL_AtomicSet( &job->at, i + 1 );
        result = log_upload_pack( &job->up, job->files[i].path, &packed, &size );
        /* One file that cannot be read does not keep the others back. */
        if (result == LOG_UPLOAD_NO_FILE)
        {
            size_t used = strlen( job->about );
            snprintf( job->about + used, sizeof(job->about) - used, "Could not be read: %s\n", job->files[i].name );
            continue;
        }
        if (result != LOG_UPLOAD_OK) { job->result = result; break; }
        snprintf( path, sizeof(path), "%s/%s.gz", job->folder, job->files[i].name );
        job->result = log_upload_put( &job->up, path, job->commit, packed, size, job->message, sizeof(job->message) );
        free( packed );
        if (job->result == LOG_UPLOAD_OK) SDL_AtomicAdd( &job->sent, 1 );
    }
    /* Last: where it stands, everything has arrived. */
    if (job->result == LOG_UPLOAD_OK)
    {
        const char *all[17] = { job->up.token };
        int count = 1;

        for (int i = 0; i < job->up.secret_count && count < 17; i++) all[count++] = job->up.secrets[i];
        log_upload_redact( job->about, strlen( job->about ), all, count );
        snprintf( path, sizeof(path), "%s/about.txt", job->folder );
        job->result = log_upload_put( &job->up, path, job->commit, job->about, strlen( job->about ), job->message,
                                      sizeof(job->message) );
    }
    SDL_AtomicSet( &job->done, 1 );
    return 0;
}

static void logs_size( unsigned long long bytes, char *out, size_t size )
{
    if (bytes < 1024 * 1024) snprintf( out, size, "%llu KB", (bytes + 1023) / 1024 );
    else snprintf( out, size, "%.1f MB", bytes / 1048576.0 );
}

static void logs_say( struct ui *ui, const struct logs_job *job )
{
    char text[900];

    switch (job->result)
    {
    case LOG_UPLOAD_OK:
        snprintf( text, sizeof(text), "%d files are in %s. Now tell Claude that the logs are there.\n%s",
                  SDL_AtomicGet( (SDL_atomic_t *)&job->sent ), job->up.repo, job->folder );
        break;
    case LOG_UPLOAD_CANCELLED:
        snprintf( text, sizeof(text), "Stopped. %d files had already gone.", SDL_AtomicGet( (SDL_atomic_t *)&job->sent ) );
        break;
    case LOG_UPLOAD_NETWORK:
        snprintf( text, sizeof(text), "GitHub could not be reached. Check the console's internet connection and its "
                  "date and time.\n%s", job->message );
        break;
    case LOG_UPLOAD_BAD_TOKEN:
        snprintf( text, sizeof(text), "GitHub did not take the token: it is mistyped or has expired. Set it in "
                  "Settings, Log token.\n%s", job->message );
        break;
    case LOG_UPLOAD_NOT_FOUND:
        snprintf( text, sizeof(text), "The token does not reach %s. Check the name in Settings, Log repository, and that "
                  "the token was made for that repository.", job->up.repo );
        break;
    case LOG_UPLOAD_PUBLIC:
        snprintf( text, sizeof(text), "%s is not private: anyone could read the logs. Nothing was sent. Make it private "
                  "on GitHub first.", job->up.repo );
        break;
    case LOG_UPLOAD_NO_WRITE:
        snprintf( text, sizeof(text), "The token may not write to %s. It needs the permission Contents: Read and "
                  "write.\n%s", job->up.repo, job->message );
        break;
    case LOG_UPLOAD_LIMIT:
        snprintf( text, sizeof(text), "GitHub takes no more for now. Try again in an hour.\n%s", job->message );
        break;
    case LOG_UPLOAD_REFUSED:
        snprintf( text, sizeof(text), "GitHub said: %s", job->message );
        break;
    case LOG_UPLOAD_NO_FILE:
        snprintf( text, sizeof(text), "The logs could not be read." );
        break;
    default:
        snprintf( text, sizeof(text), "There is not enough memory for the logs." );
        break;
    }
    ui_message( ui, LOGS_TITLE, text );
}

void launcher_logs_send( struct ui *ui, const struct launcher_logs *logs )
{
    char text[1200], repo[200], program[128], stamp[40], size[32], note[1501] = "";
    struct logs_job *job;
    SDL_Thread *thread;
    unsigned long long bytes = 0;
    time_t now = time( NULL );
    struct tm utc;
    size_t used;
    int found;

    if (!logs->repo[0] || !logs->token[0])
    {
        ui_message( ui, LOGS_TITLE, "This needs a private repository of yours on GitHub and a token for it. Set both in "
                    "Settings, System: Log repository and Log token." );
        return;
    }
    if (!log_upload_repo( logs->repo, repo, sizeof(repo) ))
    {
        ui_message( ui, LOGS_TITLE, "The repository in Settings, Log repository, is not of the form owner/name." );
        return;
    }
    if (!(job = calloc( 1, sizeof(*job) ))) return;
    if (!(found = logs_collect( job, logs )))
    {
        ui_message( ui, LOGS_TITLE, "There is no log of this game yet. Play it first, and send its log after that." );
        free( job );
        return;
    }
    used = snprintf( text, sizeof(text), "To %s, only if it is private:\n", repo );
    for (int i = 0; i < job->count; i++)
    {
        bytes += job->files[i].size;
        if (!job->files[i].log) continue;
        logs_size( job->files[i].size, size, sizeof(size) );
        used += snprintf( text + used, sizeof(text) - used, "%s (%s)\n", job->files[i].name, size );
        if (used >= sizeof(text)) used = sizeof(text) - 1;
    }
    snprintf( text + used, sizeof(text) - used, "%sLogs name the game, its files and folders. Keys and tokens are "
              "taken out.", job->count > found ? "and the game's settings.\n" : "" );
    if (!ui_confirm( ui, LOGS_TITLE, text, "Send" )) { free( job ); return; }
    /* The keyboard closed without a word is an answer too. */
    if (!launcher_platform_prompt( "What happened? (may stay empty)", "", note, sizeof(note) )) note[0] = 0;

    logs_program_name( logs->program, program, sizeof(program) );
    if (!program[0] || program[0] == '.') snprintf( program, sizeof(program), "game" );
    gmtime_r( &now, &utc );
    strftime( stamp, sizeof(stamp), "%Y-%m-%d_%H-%M-%S", &utc );
    snprintf( job->folder, sizeof(job->folder), "logs/%s/%s", program, stamp );
    snprintf( job->commit, sizeof(job->commit), "Logs of %s, %s", program, stamp );
    used = snprintf( job->about, sizeof(job->about), "Game: %.200s\nProgram: %.500s\nSent: %s UTC\nNote: %.1500s\n",
                     logs->title, logs->program, stamp, note );
    for (int i = 0; i < job->count && used < sizeof(job->about); i++)
    {
        char written[40] = "?";

        if (job->files[i].written && gmtime_r( &job->files[i].written, &utc ))
            strftime( written, sizeof(written), "%Y-%m-%d %H:%M:%S", &utc );
        used += snprintf( job->about + used, sizeof(job->about) - used, "File: %s, %llu bytes, written %s UTC\n",
                          job->files[i].name, job->files[i].size, written );
    }
    job->up = (struct log_upload){ repo, logs->token, logs->secrets, logs->secret_count, logs_cancelled, job };
    trace( "[LOGS] sending %d files, %llu bytes, as %s", job->count, bytes, job->folder );
    if (!(thread = SDL_CreateThreadWithStackSize( logs_worker, "autorun-logs", 256 * 1024, job )))
    {
        ui_message( ui, LOGS_TITLE, "Could not start sending." );
        free( job );
        return;
    }
    ui_progress_begin( ui );
    while (!SDL_AtomicGet( &job->done ))
    {
        const int at = SDL_AtomicGet( &job->at );

        if (!at) snprintf( text, sizeof(text), "Looking at the repository..." );
        else snprintf( text, sizeof(text), "%d of %d: %s", at, job->count, job->files[at - 1].name );
        if (ui_progress_update_cancellable( ui, LOGS_TITLE, text, at ? at - 1 : 0, job->count ))
            SDL_AtomicSet( &job->cancel, 1 );
        SDL_Delay( 16 );
    }
    SDL_WaitThread( thread, NULL );
    ui_progress_end( ui );
    trace( "[LOGS] result %d, %d files sent", job->result, SDL_AtomicGet( &job->sent ) );
    logs_say( ui, job );
    free( job );
}

/***********************************************************************
 * The folder itself
 */

#define LOGS_FOLDER_TITLE "Logs on the card"
#define LOGS_FOLDER_MAX 200

struct logs_entry { char name[256]; unsigned long long size; time_t written; };

static int logs_newer( const void *a, const void *b )
{
    const struct logs_entry *x = a, *y = b;

    if (x->written != y->written) return x->written < y->written ? 1 : -1;
    return strcasecmp( x->name, y->name );
}

/* The files of logs/, newest first, but the one this very launcher is writing. */
static int logs_read_folder( const char *folder, struct logs_entry *entries )
{
    char path[800];
    struct dirent *entry;
    struct stat st;
    int count = 0;
    DIR *dir;

    if (!(dir = opendir( folder ))) return 0;
    while (count < LOGS_FOLDER_MAX && (entry = readdir( dir )))
    {
        if (entry->d_name[0] == '.' || !strcasecmp( entry->d_name, "autorun_runtime.log" )) continue;
        if (snprintf( path, sizeof(path), "%s/%s", folder, entry->d_name ) >= (int)sizeof(path) ||
            strlen( entry->d_name ) >= sizeof(entries->name) || stat( path, &st ) || !S_ISREG( st.st_mode )) continue;
        strcpy( entries[count].name, entry->d_name );
        entries[count].size = st.st_size;
        entries[count++].written = st.st_mtime;
    }
    closedir( dir );
    qsort( entries, count, sizeof(*entries), logs_newer );
    return count;
}

static int logs_delete( const char *folder, const char *name )
{
    char path[800];
    int ok;

    if (snprintf( path, sizeof(path), "%s/%s", folder, name ) >= (int)sizeof(path)) return 0;
    ok = !remove( path );
    trace( "[LOGS] %s %s", ok ? "deleted" : "could not delete", name );
    return ok;
}

/* How long ago, which needs no time zone. */
static void logs_age( time_t written, char *out, size_t size )
{
    const long long s = (long long)time( NULL ) - (long long)written;

    if (!written || s < -60) out[0] = 0;
    else if (s < 60) snprintf( out, size, ", just now" );
    else if (s < 3600) snprintf( out, size, ", %d min ago", (int)(s / 60) );
    else if (s < 86400) snprintf( out, size, ", %d h ago", (int)(s / 3600) );
    else snprintf( out, size, ", %d day%s ago", (int)(s / 86400), s / 86400 == 1 ? "" : "s" );
}

void launcher_logs_browse( struct ui *ui, const char *root )
{
    char folder[520], text[700], size[32], age[40];
    struct logs_entry *entries = malloc( LOGS_FOLDER_MAX * sizeof(*entries) );
    struct ui_row *rows = malloc( (LOGS_FOLDER_MAX + 1) * sizeof(*rows) );
    struct ui_list list = {0};

    snprintf( folder, sizeof(folder), "%s/logs", root );
    list.choose_label = "Delete";
    while (entries && rows)
    {
        const int count = logs_read_folder( folder, entries );
        unsigned long long bytes = 0;
        enum ui_action action;
        int failed = 0;

        if (!count)
        {
            ui_message( ui, LOGS_FOLDER_TITLE, "There are no logs." );
            break;
        }
        memset( rows, 0, (count + 1) * sizeof(*rows) );
        for (int i = 0; i < count; i++)
        {
            snprintf( rows[i].label, sizeof(rows[i].label), "%.95s", entries[i].name );
            logs_size( entries[i].size, size, sizeof(size) );
            logs_age( entries[i].written, age, sizeof(age) );
            snprintf( rows[i].value, sizeof(rows[i].value), "%s%s", size, age );
            bytes += entries[i].size;
        }
        logs_size( bytes, size, sizeof(size) );
        snprintf( rows[count].label, sizeof(rows[count].label), "Delete all" );
        snprintf( rows[count].value, sizeof(rows[count].value), "%s", size );
        rows[count].destructive = 1;
        snprintf( text, sizeof(text), "%d file%s, %s", count, count == 1 ? "" : "s", size );
        if (list.selection > count) list.selection = count;
        action = ui_list_run( ui, &list, LOGS_FOLDER_TITLE, text, rows, count + 1, 0 );
        if (action == UI_ACTION_BACK || action == UI_ACTION_QUIT) break;
        if (action != UI_ACTION_CHOOSE) continue;
        if (list.selection == count)
        {
            snprintf( text, sizeof(text), "All %d files, %s, are deleted from the card for good.", count, size );
            if (!ui_confirm( ui, "Delete all logs?", text, "Delete all" )) continue;
            for (int i = 0; i < count; i++) failed += !logs_delete( folder, entries[i].name );
        }
        else
        {
            const struct logs_entry *entry = &entries[list.selection];

            snprintf( text, sizeof(text), "%s, %s, is deleted from the card for good.", entry->name,
                      rows[list.selection].value );
            if (!ui_confirm( ui, "Delete this log?", text, "Delete" )) continue;
            failed = !logs_delete( folder, entry->name );
        }
        if (!failed) ui_toast( ui, "Deleted", 1500 );
        else
        {
            snprintf( text, sizeof(text), "%d file%s could not be deleted. One that is still being written is free "
                      "after Autorun starts again.", failed, failed == 1 ? "" : "s" );
            ui_message( ui, LOGS_FOLDER_TITLE, text );
        }
    }
    free( entries );
    free( rows );
}
