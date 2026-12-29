/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 *
 * The parts of the launcher's AI help (ai_edit.c, launcher_ai.c) that need
 * neither the network nor the screen, so tests/check_ai_edit.py runs them on a
 * computer: the request's JSON, the answer's text out of an OpenAI-style chat
 * completion (OpenRouter's) or Anthropic's Messages API, and the lines the
 * model answers with.
 *
 * A model is sent a file with its lines numbered and answers with only the
 * lines it changes, not the file: small models do not manage to give back a
 * long one, and it takes them minutes.
 *
 *     NOTE: a sentence for the user
 *     12| Width=1280        line 12 becomes this
 *     +12| Shadows=0        a new line after line 12
 *     -14|                  line 14 goes
 */
#ifndef WINE_NX_AI_EDIT_CORE_H
#define WINE_NX_AI_EDIT_CORE_H

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* A file larger than this is not sent. */
#define AI_EDIT_MAX_FILE   (128u * 1024u)
#define AI_NOTE_MAX 600

/* Appends text to a JSON string's inside, escaped. Returns the new length of
 * out, or -1 when it does not fit (out is left terminated). */
static inline long ai_json_escape( char *out, size_t size, size_t used, const char *text )
{
    static const char hex[] = "0123456789abcdef";

    for (; *text; text++)
    {
        unsigned char c = (unsigned char)*text;
        char seq[7];
        size_t n = 0;

        if (c == '"' || c == '\\') { seq[n++] = '\\'; seq[n++] = (char)c; }
        else if (c == '\n') { seq[n++] = '\\'; seq[n++] = 'n'; }
        else if (c == '\r') { seq[n++] = '\\'; seq[n++] = 'r'; }
        else if (c == '\t') { seq[n++] = '\\'; seq[n++] = 't'; }
        else if (c < 0x20)
        {
            seq[n++] = '\\'; seq[n++] = 'u'; seq[n++] = '0'; seq[n++] = '0';
            seq[n++] = hex[c >> 4]; seq[n++] = hex[c & 15];
        }
        else seq[n++] = (char)c;
        if (used + n >= size)
        {
            if (size) out[used < size ? used : size - 1] = 0;
            return -1;
        }
        memcpy( out + used, seq, n );
        used += n;
    }
    if (used < size) out[used] = 0;
    return (long)used;
}

static inline int ai_hex4( const char *p, unsigned int *value )
{
    unsigned int v = 0;

    for (int i = 0; i < 4; i++)
    {
        char c = p[i];
        v <<= 4;
        if (c >= '0' && c <= '9') v |= (unsigned int)(c - '0');
        else if (c >= 'a' && c <= 'f') v |= (unsigned int)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') v |= (unsigned int)(c - 'A' + 10);
        else return 0;
    }
    *value = v;
    return 1;
}

static inline size_t ai_utf8_put( char *out, unsigned int c )
{
    if (c < 0x80) { out[0] = (char)c; return 1; }
    if (c < 0x800) { out[0] = (char)(0xc0 | (c >> 6)); out[1] = (char)(0x80 | (c & 0x3f)); return 2; }
    if (c < 0x10000)
    {
        out[0] = (char)(0xe0 | (c >> 12)); out[1] = (char)(0x80 | ((c >> 6) & 0x3f));
        out[2] = (char)(0x80 | (c & 0x3f));
        return 3;
    }
    out[0] = (char)(0xf0 | (c >> 18)); out[1] = (char)(0x80 | ((c >> 12) & 0x3f));
    out[2] = (char)(0x80 | ((c >> 6) & 0x3f)); out[3] = (char)(0x80 | (c & 0x3f));
    return 4;
}

/* The JSON string that starts at p (its opening quote), unescaped into a new
 * UTF-8 string; NULL when it is not one. *after is where it ends. */
static inline char *ai_json_string( const char *p, const char *end, const char **after )
{
    char *out, *o;

    if (p >= end || *p != '"') return NULL;
    if (!(out = malloc( (size_t)(end - p) + 1 ))) return NULL;
    o = out;
    for (p++; p < end && *p != '"'; p++)
    {
        unsigned int c, low;

        if (*p != '\\') { *o++ = *p; continue; }
        if (++p >= end) break;
        switch (*p)
        {
        case 'n': *o++ = '\n'; break;
        case 'r': *o++ = '\r'; break;
        case 't': *o++ = '\t'; break;
        case 'b': *o++ = '\b'; break;
        case 'f': *o++ = '\f'; break;
        case 'u':
            if (end - p < 5 || !ai_hex4( p + 1, &c )) { free( out ); return NULL; }
            p += 4;
            if (c >= 0xd800 && c < 0xdc00 && end - p >= 7 && p[1] == '\\' && p[2] == 'u' &&
                ai_hex4( p + 3, &low ) && low >= 0xdc00 && low < 0xe000)
            {
                c = 0x10000 + ((c - 0xd800) << 10) + (low - 0xdc00);
                p += 6;
            }
            else if (c >= 0xd800 && c < 0xe000) c = 0xfffd;
            o += ai_utf8_put( o, c );
            break;
        default: *o++ = *p; break;  /* \" \\ \/ */
        }
    }
    if (p >= end) { free( out ); return NULL; }
    *o = 0;
    if (after) *after = p + 1;
    return out;
}


/* A walk over JSON: each takes a value's first character and the text's end. */
static inline const char *ai_js_space( const char *p, const char *end )
{
    while (p && p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) p++;
    return p && p < end ? p : NULL;
}

/* What follows the value at p, or NULL when it does not end. */
static inline const char *ai_js_skip( const char *p, const char *end )
{
    int depth = 0, quoted = 0;

    for (; p < end; p++)
    {
        if (quoted)
        {
            if (*p == '\\') p++;
            else if (*p == '"') { quoted = 0; if (!depth) return p + 1; }
        }
        else if (*p == '"') quoted = 1;
        else if (*p == '{' || *p == '[') depth++;
        else if (*p == '}' || *p == ']')
        {
            if (!depth) return p;            /* a number's or a word's end */
            if (!--depth) return p + 1;
        }
        else if (*p == ',' && !depth) return p;
    }
    return NULL;
}

/* An object's member called name, or an array's item at index (name NULL). */
static inline const char *ai_js_get( const char *p, const char *end, const char *name, int index )
{
    size_t len = name ? strlen( name ) : 0;

    if (!(p = ai_js_space( p, end )) || *p != (name ? '{' : '[')) return NULL;
    p++;
    for (int i = 0; (p = ai_js_space( p, end )); i++)
    {
        int found = !name && i == index;

        if (*p == '}' || *p == ']') return NULL;
        if (name)
        {
            const char *key = p;

            if (*p != '"' || !(p = ai_js_skip( p, end ))) return NULL;
            found = (size_t)(p - key) == len + 2 && !memcmp( key + 1, name, len );
            if (!(p = ai_js_space( p, end )) || *p != ':' || !(p = ai_js_space( p + 1, end ))) return NULL;
        }
        if (found) return p;
        if (!(p = ai_js_skip( p, end )) || !(p = ai_js_space( p, end )) || *p != ',') return NULL;
        p++;
    }
    return NULL;
}

static inline char *ai_js_text( const char *object, const char *end, const char *name )
{
    const char *p = ai_js_get( object, end, name, 0 );

    return p ? ai_json_string( p, end, NULL ) : NULL;
}

/* The text of a list of blocks: those of type "text", one after another. */
static inline char *ai_js_blocks( const char *list, const char *end )
{
    char *out = NULL;
    const char *block;

    for (int i = 0; (block = ai_js_get( list, end, NULL, i )); i++)
    {
        char *type = ai_js_text( block, end, "type" ), *text = NULL, *grown;

        if (type && !strcmp( type, "text" )) text = ai_js_text( block, end, "text" );
        free( type );
        if (!text) continue;
        if ((grown = realloc( out, (out ? strlen( out ) : 0) + strlen( text ) + 1 )))
        {
            if (!out) grown[0] = 0;
            out = grown;
            strcat( out, text );
        }
        free( text );
    }
    return out;
}

enum ai_stop { AI_STOP_DONE, AI_STOP_LENGTH, AI_STOP_REFUSED };

/* The answer's text, and how it ended. NULL for an answer without one; then
 * *error has the service's own message, if it gave one. */
static inline char *ai_answer_text( const char *json, size_t size, enum ai_stop *stop, char **error )
{
    const char *end = json + size, *choice, *message, *content, *failed;
    char *reason, *text = NULL;

    *error = NULL;
    *stop = AI_STOP_DONE;
    if ((choice = ai_js_get( ai_js_get( json, end, "choices", 0 ), end, NULL, 0 )))
    {
        reason = ai_js_text( choice, end, "finish_reason" );
        message = ai_js_get( choice, end, "message", 0 );
        content = ai_js_get( message, end, "content", 0 );
    }
    else
    {
        reason = ai_js_text( json, end, "stop_reason" );
        content = ai_js_get( json, end, "content", 0 );
    }
    if (reason)
    {
        if (!strcmp( reason, "length" ) || !strcmp( reason, "max_tokens" )) *stop = AI_STOP_LENGTH;
        if (!strcmp( reason, "refusal" ) || !strcmp( reason, "content_filter" )) *stop = AI_STOP_REFUSED;
        free( reason );
    }
    if (content) text = *content == '[' ? ai_js_blocks( content, end ) : ai_json_string( content, end, NULL );
    if (text && text[0]) return text;
    free( text );
    if ((failed = ai_js_get( json, end, "error", 0 )) || (failed = ai_js_get( choice, end, "error", 0 )))
        *error = *failed == '"' ? ai_json_string( failed, end, NULL ) : ai_js_text( failed, end, "message" );
    return NULL;
}

/* What a model puts around its answer although asked not to: a reasoning
 * model's <think>...</think>. Markdown's fences are lines of no meaning. */
static inline char *ai_answer_start( char *text )
{
    char *close = strstr( text, "</think>" );

    return close ? close + 8 : text;
}

/* The next line of *text, cut there; NULL after the last. */
static inline char *ai_next_line( char **text )
{
    char *line = *text, *p;

    if (!line || !*line) return NULL;
    for (p = line; *p && *p != '\n' && *p != '\r'; p++) {}
    if (*p == '\r' && p[1] == '\n') *p++ = 0;
    if (*p) *p++ = 0;
    *text = p;
    return line;
}

/* "NOTE: ..." into note, one after another. */
static inline int ai_note( const char *line, char *note, size_t size )
{
    size_t used = strlen( note );

    while (*line == ' ' || *line == '*') line++;
    if (strncasecmp( line, "note:", 5 )) return 0;
    for (line += 5; *line == ' ' || *line == '*'; line++) {}
    if (used + 1 < size) snprintf( note + used, size - used, "%s%s", used ? "\n" : "", line );
    /* Not cut inside a character. */
    if (strlen( note ) == size - 1)
    {
        size_t len = size - 1;
        while (len && ((unsigned char)note[len - 1] & 0xc0) == 0x80) len--;
        if (len) note[len - 1] = 0;
    }
    return 1;
}

static inline int ai_has( const char *line, const char *word )
{
    for (; *line; line++) if (!strncasecmp( line, word, strlen( word ) )) return 1;
    return 0;
}

/* Whether a line may hold what is nobody else's: it is not sent, and an
 * answer does not change it. */
static inline int ai_private_line( const char *line )
{
    static const char *const names[] = { "password", "passwd", "cdkey", "cd_key", "cd-key", "serial", "token",
                                         "apikey", "api_key", "api-key", "email", "e-mail" };

    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) if (ai_has( line, names[i] )) return 1;
    return 0;
}

/* Lines as they are sent: "12| text", all of them, or only those that bind a
 * key when enough do. NULL for no memory; the caller frees it. */
static inline char *ai_number_lines( const char *const *lines, int count, int binds_only )
{
    size_t size = 64, used = 0;
    int binds = 0;
    char *out;

    for (int i = 0; i < count; i++)
    {
        size += strlen( lines[i] ) + 48;
        binds += ai_has( lines[i], "bind" );
    }
    if (!(out = malloc( size ))) return NULL;
    out[0] = 0;
    for (int i = 0; i < count; i++)
    {
        if (binds_only && binds >= 8 && !ai_has( lines[i], "bind" )) continue;
        used += snprintf( out + used, size - used, "%d| %s\n", i + 1,
                          ai_private_line( lines[i] ) ? "(private, not shown)" : lines[i] );
    }
    return out;
}

enum ai_edit_kind { AI_EDIT_CHANGE, AI_EDIT_ADD, AI_EDIT_REMOVE };

/* One change to the file, in the order they are put in: at is the line's index
 * in the file as the changes before this one left it. */
struct ai_edit
{
    enum ai_edit_kind kind;
    int at;
    int old_line;       /* the file's line before any change; for ADD the one it comes after, or -1 */
    const char *text;   /* the new line, in the answer; NULL for REMOVE */
};

/* The changes in an answer, which is cut up and pointed into. Returns their
 * number in *edits (the caller frees them), or -1 for no memory. *understood is
 * whether the answer was of the form asked for at all. */
static inline int ai_edit_parse( char *answer, const char *const *lines, int count, struct ai_edit **edits,
                                 char *note, size_t note_size, int *understood )
{
    struct ai_edit *found = NULL, *out;
    int n = 0, room = 0, used = 0, at = 0;
    char *line, *rest = ai_answer_start( answer );

    *edits = NULL;
    *understood = 0;
    note[0] = 0;
    while ((line = ai_next_line( &rest )))
    {
        enum ai_edit_kind kind = AI_EDIT_CHANGE;
        struct ai_edit *grown;
        char *p = line, *after;
        long number;

        if (ai_note( line, note, note_size )) { *understood = 1; continue; }
        while (*p == ' ') p++;
        if (*p == '+' || *p == '-') kind = *p++ == '+' ? AI_EDIT_ADD : AI_EDIT_REMOVE;
        if (*p < '0' || *p > '9') continue;
        number = strtol( p, &after, 10 );
        while (*after == ' ') after++;
        if (kind == AI_EDIT_REMOVE ? *after && *after != '|' : *after != '|') continue;
        if (*after) after++;
        if (*after == ' ') after++;
        if (number > count || number < (kind == AI_EDIT_ADD ? 0 : 1)) continue;
        *understood = 1;
        if (kind != AI_EDIT_ADD && ai_private_line( lines[number - 1] )) continue;
        if (kind == AI_EDIT_CHANGE && !strcmp( lines[number - 1], after )) continue;
        if (n == room)
        {
            if (!(grown = realloc( found, (size_t)(room = room ? room * 2 : 64) * sizeof(*found) )))
            {
                free( found );
                return -1;
            }
            found = grown;
        }
        found[n++] = (struct ai_edit){ kind, 0, (int)number - 1, kind == AI_EDIT_REMOVE ? NULL : after };
    }
    if (!n) return 0;
    if (!(out = malloc( (size_t)n * sizeof(*out) ))) { free( found ); return -1; }
    /* In the file's order: a line's own change, the last one said, then what
     * comes after it. */
    for (int i = -1; i < count; i++)
    {
        int own = -1;

        for (int j = 0; j < n; j++) if (found[j].old_line == i && found[j].kind != AI_EDIT_ADD) own = j;
        if (own >= 0)
        {
            out[used] = found[own];
            out[used++].at = at;
        }
        if (i >= 0 && (own < 0 || found[own].kind == AI_EDIT_CHANGE)) at++;
        for (int j = 0; j < n; j++)
            if (found[j].old_line == i && found[j].kind == AI_EDIT_ADD)
            {
                out[used] = found[j];
                out[used++].at = at++;
            }
    }
    free( found );
    *edits = out;
    return used;
}

#endif
