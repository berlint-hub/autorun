/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 *
 * The launcher's editor for a game's text files: the settings a game keeps in
 * an .ini or a .cfg beside it, and that its own menu may not show (the
 * resolution of a game without a setup program that still runs, a value a
 * fix's guide gives). One line a row; an .ini setting shows its key and its
 * value. The file is read whole, changed in memory, and written back only when
 * the user says so on leaving, as it was but for the lines changed
 * (launcher_text.h).
 */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <stdlib.h>
#include <sys/stat.h>

#include "launcher.h"
#include "launcher_text.h"
#include "launcher_text_edit.h"
#include "ai_edit.h"
#include "ai_edit_core.h"

#define TEXT_EDIT_MAX_SIZE  (2u << 20)
#define TEXT_EDIT_MAX_LINES 8000
/* What the keyboard takes (launcher_platform_prompt: swkbd's 500 characters,
 * counted in UTF-16 code units), and the UTF-8 room that many need: three
 * bytes a unit at most, a character past U+FFFF being two units in four. */
#define TEXT_EDIT_PROMPT    500
#define TEXT_EDIT_BUFFER    (TEXT_EDIT_PROMPT * 3 + 1)

int launcher_text_edit_offers( const char *name )
{
    static const char *const extensions[] =
    {
        ".ini", ".cfg", ".conf", ".config", ".txt", ".xml", ".json", ".inf", ".lua", ".properties",
        ".yml", ".yaml", ".toml", ".cvars", ".bat", ".cmd",
    };
    size_t len = strlen( name );

    /* A program's Autorun settings beside it are the menu's to change. */
    if (name[0] == '.' || (len > 12 && !strcasecmp( name + len - 12, ".wine-nx.txt" ))) return 0;
    for (size_t i = 0; i < sizeof(extensions) / sizeof(extensions[0]); i++)
    {
        size_t ext = strlen( extensions[i] );
        if (len > ext && !strcasecmp( name + len - ext, extensions[i] )) return 1;
    }
    return 0;
}

static void trace( const char *format, ... ) __attribute__((format(printf, 1, 2)));
static void trace( const char *format, ... )
{
    char line[700];
    va_list args;

    va_start( args, format );
    vsnprintf( line, sizeof(line), format, args );
    va_end( args );
    wine_nx_runtime_trace( line );
}

static unsigned char *read_file( const char *path, size_t *size, int *too_big )
{
    unsigned char *data = NULL;
    struct stat st;
    FILE *file;

    *too_big = 0;
    if (stat( path, &st ) || !(file = fopen( path, "rb" ))) return NULL;
    if ((unsigned long long)st.st_size > TEXT_EDIT_MAX_SIZE) *too_big = 1;
    else if ((data = malloc( st.st_size + 1 )))
    {
        *size = fread( data, 1, st.st_size, file );
        if (ferror( file )) { free( data ); data = NULL; }
    }
    fclose( file );
    return data;
}

/* Written beside the file first, then put in its place, so that a card pulled
 * out or a full one leaves the old file rather than half of the new. The
 * card's file system renames onto no file that exists: the old one steps aside
 * first and comes back if the new one cannot take its name. */
static int write_file( const char *path, const unsigned char *data, size_t size )
{
    char fresh[600], old[600];
    FILE *file;
    int ok;

    if ((size_t)snprintf( fresh, sizeof(fresh), "%s.autorun-new", path ) >= sizeof(fresh) ||
        (size_t)snprintf( old, sizeof(old), "%s.autorun-old", path ) >= sizeof(old))
        return 0;
    if (!(file = fopen( fresh, "wb" ))) return 0;
    ok = fwrite( data, 1, size, file ) == size;
    ok &= !fflush( file );
    ok &= !fclose( file );
    if (!ok)
    {
        remove( fresh );
        return 0;
    }
    remove( old );
    if (rename( path, old ))
    {
        remove( fresh );
        return 0;
    }
    if (rename( fresh, path ))
    {
        rename( old, path );
        remove( fresh );
        return 0;
    }
    remove( old );
    return 1;
}

/* Before a file the AI changed is saved: the file as it is on the card, beside
 * it as name.bak, so that what a model got wrong can be taken back. */
static int backup_file( const char *path )
{
    unsigned char *data;
    char backup[600];
    size_t size = 0;
    int too_big, ok;
    FILE *file;

    if ((size_t)snprintf( backup, sizeof(backup), "%s.bak", path ) >= sizeof(backup)) return 0;
    if (!(data = read_file( path, &size, &too_big ))) return 0;
    ok = (file = fopen( backup, "wb" )) != NULL;
    if (ok)
    {
        ok = fwrite( data, 1, size, file ) == size;
        ok &= !fclose( file );
    }
    free( data );
    return ok;
}

/* Text for a row: cut to size at the end of a character, with tabs as spaces
 * (the font has no glyph for them). */
static void display( char *out, size_t size, const char *text, size_t len )
{
    size_t n = 0, pos = 0;

    while (pos < len)
    {
        size_t next = pos;

        if (launcher_text_utf8_next( (const unsigned char *)text, len, &next ) < 0) next = pos + 1;
        if (n + (next - pos) >= size) break;
        while (pos < next)
        {
            out[n++] = text[pos] == '\t' ? ' ' : text[pos];
            pos++;
        }
    }
    out[n] = 0;
}

static void make_row( struct ui_row *row, const char *line )
{
    size_t key, key_len, value;

    memset( row, 0, sizeof(*row) );
    if (launcher_text_setting( line, &key, &key_len, &value ))
    {
        display( row->label, sizeof(row->label), line + key, key_len );
        display( row->value, sizeof(row->value), line + value, strlen( line + value ) );
    }
    else display( row->label, sizeof(row->label), line, strlen( line ) );
}

/* The keyboard's answer on one line: a line end typed into it is a space. */
static void one_line( char *text )
{
    for (; *text; text++) if (*text == '\r' || *text == '\n') *text = ' ';
}

static int too_long( struct ui *ui, const char *text )
{
    if (launcher_text_utf16_length( text ) <= TEXT_EDIT_PROMPT) return 0;
    ui_message( ui, "Text file", "This line is longer than the keyboard takes (500 characters), so it cannot be "
                "changed here. Edit it on a computer." );
    return 1;
}

/* A changes the line: the value of a setting, keeping its key and what stands
 * between them, or the whole of any other line. */
static int edit_line( struct ui *ui, struct launcher_text *text, int index, int whole )
{
    const char *line = text->lines[index];
    char edited[TEXT_EDIT_BUFFER], header[100], *joined;
    size_t key, key_len, value;
    int ok;

    if (!whole && launcher_text_setting( line, &key, &key_len, &value ))
    {
        display( header, sizeof(header), line + key, key_len );
        if (too_long( ui, line + value )) return 0;
        if (!launcher_platform_prompt( header, line + value, edited, sizeof(edited) )) return 0;
        one_line( edited );
        if (!strcmp( edited, line + value )) return 0;
        if (!(joined = malloc( value + strlen( edited ) + 1 ))) return 0;
        memcpy( joined, line, value );
        strcpy( joined + value, edited );
        ok = launcher_text_set( text, index, joined );
        free( joined );
        return ok;
    }
    snprintf( header, sizeof(header), "Line %d", index + 1 );
    if (too_long( ui, line )) return 0;
    if (!launcher_platform_prompt( header, line, edited, sizeof(edited) )) return 0;
    one_line( edited );
    if (!strcmp( edited, line )) return 0;
    return launcher_text_set( text, index, edited );
}

/***********************************************************************
 * Change with AI (ai_edit.c)
 */
static struct launcher_text_edit_ai text_edit_ai;
/* The file open now was changed by the AI: saved with a backup. */
static int text_edit_ai_used;
static char text_edit_ai_key[256], text_edit_ai_url[300], text_edit_ai_model[160];

void launcher_text_edit_set_ai( const struct launcher_text_edit_ai *ai )
{
    memset( &text_edit_ai, 0, sizeof(text_edit_ai) );
    if (!ai) return;
    snprintf( text_edit_ai_key, sizeof(text_edit_ai_key), "%s", ai->key ? ai->key : "" );
    snprintf( text_edit_ai_url, sizeof(text_edit_ai_url), "%s", ai->url ? ai->url : "" );
    snprintf( text_edit_ai_model, sizeof(text_edit_ai_model), "%s", ai->model ? ai->model : "" );
    text_edit_ai = *ai;
    text_edit_ai.key = text_edit_ai_key;
    text_edit_ai.url = text_edit_ai_url;
    text_edit_ai.model = text_edit_ai_model;
}

struct ai_job
{
    struct ai_edit_config config;
    const char *name, *file, *request;
    char *answer;
    char message[300];
    enum ai_edit_result result;
    SDL_atomic_t done, cancel;
};

static int ai_job_cancelled( void *data )
{
    return SDL_AtomicGet( &((struct ai_job *)data)->cancel );
}

static int ai_worker( void *data )
{
    struct ai_job *job = data;

    job->result = ai_edit_ask( &job->config, job->name, job->file, job->request, &job->answer, job->message,
                               sizeof(job->message), ai_job_cancelled, job );
    SDL_AtomicSet( &job->done, 1 );
    return 0;
}

/* A line for the summary of changes: cut short, tabs as spaces. */
static void ai_short( char *out, size_t size, const char *line )
{
    char shown[60];

    display( shown, sizeof(shown), line, strlen( line ) );
    snprintf( out, size, "%s%s", shown, strlen( line ) >= sizeof(shown) - 1 ? "..." : "" );
}

/* The file's lines and the answer's, the changes between them shown, and put
 * in on A. Returns 1 when the file in memory changed. */
static int ai_apply( struct ui *ui, struct launcher_text *text, const char *name, char **lines, int count )
{
    static const struct ui_hint hints[] = { { UI_A, "Apply" }, { UI_B, "Cancel" } };
    struct ai_edit *edits;
    char summary[1600], old_shown[80], new_shown[80];
    size_t used = 0;
    int n, i, shown = 0;

    n = ai_edit_diff( (const char *const *)text->lines, text->count, (const char *const *)lines, count, &edits );
    if (n < 0)
    {
        ui_message( ui, "Change with AI", "There is not enough memory to compare the file with the answer." );
        return 0;
    }
    if (!n)
    {
        free( edits );
        ui_message( ui, "Change with AI", "The AI changed nothing in the file. Ask again in other words." );
        return 0;
    }
    used += snprintf( summary + used, sizeof(summary) - used, "%d line(s) of %s change:\n", n, name );
    for (i = 0; i < n && shown < 8 && used < sizeof(summary) - 200; i++, shown++)
    {
        const struct ai_edit *e = &edits[i];

        if (e->kind == AI_EDIT_CHANGE)
        {
            ai_short( old_shown, sizeof(old_shown), text->lines[e->old_line] );
            ai_short( new_shown, sizeof(new_shown), lines[e->new_line] );
            used += snprintf( summary + used, sizeof(summary) - used, "Line %d: %s -> %s\n", e->old_line + 1,
                              old_shown, new_shown );
        }
        else if (e->kind == AI_EDIT_REMOVE)
        {
            ai_short( old_shown, sizeof(old_shown), text->lines[e->old_line] );
            used += snprintf( summary + used, sizeof(summary) - used, "Line %d removed: %s\n", e->old_line + 1,
                              old_shown );
        }
        else
        {
            ai_short( new_shown, sizeof(new_shown), lines[e->new_line] );
            used += snprintf( summary + used, sizeof(summary) - used, "Added: %s\n", new_shown );
        }
    }
    if (n > shown && used < sizeof(summary))
        snprintf( summary + used, sizeof(summary) - used, "...and %d more.\n", n - shown );
    if (ui_ask( ui, "Change with AI", summary, hints, 2 ) != UI_A)
    {
        free( edits );
        return 0;
    }
    for (i = 0; i < n; i++)
    {
        const struct ai_edit *e = &edits[i];

        if (e->kind == AI_EDIT_CHANGE) launcher_text_set( text, e->at, lines[e->new_line] );
        else if (e->kind == AI_EDIT_REMOVE) launcher_text_delete( text, e->at );
        else launcher_text_insert( text, e->at, lines[e->new_line] );
    }
    if (!text->count) launcher_text_insert( text, 0, "" );
    trace( "[LAUNCHER] Text editor: %d change(s) from the AI put in %s", n, name );
    free( edits );
    return 1;
}

static int ai_change( struct ui *ui, struct launcher_text *text, const char *name )
{
    char request[TEXT_EDIT_BUFFER], *file, *p;
    size_t size = 1;
    struct ai_job *job;
    SDL_Thread *thread;
    char **lines;
    int i, count, changed = 0;

    if (!text_edit_ai.key || !text_edit_ai.key[0])
    {
        if (!text_edit_ai.ask_key ||
            !text_edit_ai.ask_key( text_edit_ai.data, text_edit_ai_key, sizeof(text_edit_ai_key) ) ||
            !text_edit_ai_key[0])
        {
            ui_message( ui, "Change with AI", "An API key is needed: get one at openrouter.ai (free models need no "
                        "credit) and set it in Settings, AI API key." );
            return 0;
        }
        text_edit_ai.key = text_edit_ai_key;
    }
    for (i = 0; i < text->count; i++) size += strlen( text->lines[i] ) + 1;
    if (size > AI_EDIT_MAX_FILE || text->count > AI_EDIT_MAX_LINES)
    {
        ui_message( ui, "Change with AI", "This file is too large to send (over 48 KB or 1500 lines)." );
        return 0;
    }
    if (!launcher_platform_prompt( "What should change? (any language)", "", request, sizeof(request) ) ||
        !request[0])
        return 0;
    if (!(file = malloc( size )) || !(job = calloc( 1, sizeof(*job) )))
    {
        free( file );
        return 0;
    }
    for (p = file, i = 0; i < text->count; i++)
    {
        size_t len = strlen( text->lines[i] );
        memcpy( p, text->lines[i], len );
        p += len;
        *p++ = '\n';
    }
    *p = 0;
    job->config = (struct ai_edit_config){ text_edit_ai.url, text_edit_ai.key, text_edit_ai.model };
    job->name = name;
    job->file = file;
    job->request = request;
    SDL_AtomicSet( &job->done, 0 );
    SDL_AtomicSet( &job->cancel, 0 );
    trace( "[LAUNCHER] Text editor: asking the AI to change %s (%u bytes)", name, (unsigned int)size );
    if (!(thread = SDL_CreateThreadWithStackSize( ai_worker, "autorun-ai-edit", 256 * 1024, job )))
    {
        ui_message( ui, "Change with AI", "Could not start the request." );
        free( file );
        free( job );
        return 0;
    }
    ui_progress_begin( ui );
    while (!SDL_AtomicGet( &job->done ))
    {
        if (ui_progress_update_cancellable( ui, "Change with AI", "Waiting for the AI's answer...", 0, 0 ))
            SDL_AtomicSet( &job->cancel, 1 );
        SDL_Delay( 16 );
    }
    SDL_WaitThread( thread, NULL );
    ui_progress_end( ui );
    free( file );
    switch (job->result)
    {
    case AI_EDIT_OK:
        if (!job->answer[0])
            ui_message( ui, "Change with AI", "The AI's answer was empty. Try again, or another model." );
        else if ((lines = ai_answer_lines( job->answer, &count )))
        {
            changed = ai_apply( ui, text, name, lines, count );
            free( lines );
        }
        break;
    case AI_EDIT_NO_KEY:
        ui_message( ui, "Change with AI", "The service did not take the API key. Check it in Settings, AI API key." );
        break;
    case AI_EDIT_NETWORK:
        ui_message( ui, "Change with AI", "No answer from the service. Check the internet connection." );
        break;
    case AI_EDIT_REFUSED:
    {
        char text_shown[400];
        snprintf( text_shown, sizeof(text_shown), "The service said: %s", job->message );
        ui_message( ui, "Change with AI", text_shown );
        break;
    }
    case AI_EDIT_BAD_ANSWER:
        ui_message( ui, "Change with AI", "The answer had no file in it. Try again, or another model." );
        break;
    case AI_EDIT_NO_MEMORY:
        ui_message( ui, "Change with AI", "There is not enough memory for the request." );
        break;
    case AI_EDIT_CANCELLED:
        break;
    }
    free( job->answer );
    free( job );
    return changed;
}

static int line_menu( struct ui *ui, struct launcher_text *text, int *selection, const char *name )
{
    static const char *const items[] = { "Change the whole line", "Add a line below", "Add a line above",
                                         "Remove this line", "Change the file with AI" };
    char added[TEXT_EDIT_BUFFER];
    int index = *selection, choice = ui_menu( ui, "Line", items, 5, 0 ), at;

    switch (choice)
    {
    case 0:
        return edit_line( ui, text, index, 1 );
    case 1:
    case 2:
        if (text->count >= TEXT_EDIT_MAX_LINES)
        {
            ui_message( ui, "Text file", "The editor takes no more than 8000 lines." );
            return 0;
        }
        if (!launcher_platform_prompt( "New line", "", added, sizeof(added) )) return 0;
        one_line( added );
        at = choice == 1 ? index + 1 : index;
        if (!launcher_text_insert( text, at, added )) return 0;
        *selection = at;
        return 1;
    case 3:
        launcher_text_delete( text, index );
        /* A file keeps one line, empty, rather than none to stand on. */
        if (!text->count) launcher_text_insert( text, 0, "" );
        if (*selection >= text->count) *selection = text->count - 1;
        return 1;
    case 4:
        if (!ai_change( ui, text, name )) return 0;
        text_edit_ai_used = 1;
        if (*selection >= text->count) *selection = text->count - 1;
        return 1;
    }
    return 0;
}

void launcher_text_edit( struct ui *ui, const char *path, const char *name )
{
    struct launcher_text text;
    struct ui_list list = {0};
    struct ui_row *rows = NULL;
    enum launcher_text_result result;
    unsigned char *data, *bytes;
    char context[200];
    size_t size = 0;
    int too_big, changed = 0, i;

    if (!(data = read_file( path, &size, &too_big )))
    {
        ui_message( ui, "Text file", too_big ? "This file is too large for the editor (over 2 MB)."
                                             : "The file could not be read." );
        return;
    }
    result = launcher_text_parse( &text, data, size, TEXT_EDIT_MAX_LINES );
    free( data );
    if (result)
    {
        ui_message( ui, "Text file", result == LAUNCHER_TEXT_BINARY ? "This is not a text file."
                    : result == LAUNCHER_TEXT_TOO_LONG ? "This file has too many lines for the editor (over 8000)."
                    : "There is not enough memory to open this file." );
        return;
    }
    trace( "[LAUNCHER] Text editor: %s, %d lines, encoding %d", path, text.count, text.encoding );
    text_edit_ai_used = 0;
    list.choose_label = "Change";
    list.extra_label = "Line";

    for (;;)
    {
        enum ui_action action;
        struct ui_row *grown;

        if (!(grown = realloc( rows, (text.count + 1) * sizeof(*rows) ))) break;
        rows = grown;
        for (i = 0; i < text.count; i++) make_row( rows + i, text.lines[i] );
        snprintf( context, sizeof(context), "%s%s", name, changed ? " (changed)" : "" );
        action = ui_list_run( ui, &list, "Text file", context, rows, text.count, 0 );
        if (action == UI_ACTION_QUIT) break;
        if (action == UI_ACTION_CHOOSE) changed |= edit_line( ui, &text, list.selection, 0 );
        else if (action == UI_ACTION_EXTRA) changed |= line_menu( ui, &text, &list.selection, name );
        else if (action == UI_ACTION_BACK)
        {
            static const struct ui_hint hints[] = { { UI_A, "Save" }, { UI_X, "Don't save" }, { UI_B, "Keep editing" } };
            char message[400];
            int answer;

            if (!changed) break;
            snprintf( message, sizeof(message), "%s was changed. Save it?", name );
            answer = ui_ask( ui, "Save changes", message, hints, 3 );
            if (answer == UI_X) break;
            if (answer != UI_A) continue;
            if (text_edit_ai_used && !backup_file( path ))
                trace( "[LAUNCHER] Text editor: no backup of %s could be written", path );
            if (!(bytes = launcher_text_build( &text, &size )) || !write_file( path, bytes, size ))
            {
                free( bytes );
                trace( "[LAUNCHER] Text editor: %s could not be saved", path );
                ui_message( ui, "Text file", "The file could not be saved. It was left as it was." );
                continue;
            }
            free( bytes );
            trace( "[LAUNCHER] Text editor: saved %s, %u bytes", path, (unsigned int)size );
            ui_toast( ui, "Saved", 1500 );
            break;
        }
    }
    free( rows );
    launcher_text_free( &text );
}
