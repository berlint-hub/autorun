/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 *
 * The parts of the editor's "Change with AI" (ai_edit.c, launcher_text_edit.c)
 * that need neither the network nor the screen, so tests/check_ai_edit.py runs
 * them on a computer: the request's JSON, the answer's text out of an
 * OpenAI-style chat completion (OpenRouter's, and every service that speaks
 * its format), and which lines of the file the answer changes.
 *
 * The model is asked for the whole file back. What it changed is found by the
 * longest run of lines the two have in common, in order (an LCS over lines):
 * a line it kept is kept as the file had it, byte for byte and in its
 * encoding, and only the lines it changed, added or left out are shown and,
 * once the user agrees, put in (launcher_text_set, _insert, _delete).
 */
#ifndef WINE_NX_AI_EDIT_CORE_H
#define WINE_NX_AI_EDIT_CORE_H

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* A file larger than this is not sent: a game's settings are a few kilobytes,
 * and a free model's answer is limited. */
#define AI_EDIT_MAX_FILE   (48u * 1024u)
/* The lines the LCS compares at most, each side; its table is their product. */
#define AI_EDIT_MAX_LINES  1500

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

/* The value of "name": a string, after from, before end; NULL for none. Only
 * what these answers need: the first such key, a string value. */
static inline char *ai_json_field( const char *from, const char *end, const char *name, const char **after )
{
    size_t len = strlen( name );
    const char *p = from;

    while (p && p + len + 2 < end)
    {
        const char *q = memchr( p, '"', (size_t)(end - p) );

        if (!q || q + len + 2 >= end) return NULL;
        if (!memcmp( q + 1, name, len ) && q[len + 1] == '"')
        {
            const char *v = q + len + 2;

            while (v < end && (*v == ' ' || *v == '\t' || *v == '\r' || *v == '\n')) v++;
            if (v < end && *v == ':')
            {
                for (v++; v < end && (*v == ' ' || *v == '\t' || *v == '\r' || *v == '\n'); v++) {}
                if (v < end && *v == '"') return ai_json_string( v, end, after );
                p = v;
                continue;
            }
        }
        p = q + 1;
    }
    return NULL;
}

/* The answer's text: choices[0].message.content. NULL for an answer without
 * one; then *error has the service's own message, if it gave one. */
static inline char *ai_answer_text( const char *json, size_t size, char **error )
{
    const char *end = json + size, *choices, *message;

    if (error) *error = NULL;
    choices = NULL;
    for (const char *p = json; p + 9 <= end; p++)
        if (!memcmp( p, "\"choices\"", 9 )) { choices = p; break; }
    if (choices)
    {
        message = NULL;
        for (const char *p = choices; p + 9 <= end; p++)
            if (!memcmp( p, "\"message\"", 9 )) { message = p; break; }
        if (message)
        {
            char *content = ai_json_field( message, end, "content", NULL );
            if (content) return content;
        }
    }
    if (error)
    {
        for (const char *p = json; p + 7 <= end; p++)
            if (!memcmp( p, "\"error\"", 7 )) { *error = ai_json_field( p, end, "message", NULL ); break; }
    }
    return NULL;
}

/* What a model puts around the file although it was asked not to: a
 * reasoning model's <think>...</think> first, and Markdown's ``` fences. */
static inline void ai_answer_clean( char *text )
{
    char *p, *start = text, *close;
    size_t len;

    if ((p = strstr( text, "<think>" )) && (close = strstr( p, "</think>" )))
        start = close + 8;
    while (*start == '\n' || *start == '\r') start++;
    if (!strncmp( start, "```", 3 ))
    {
        char *nl = strchr( start, '\n' );
        start = nl ? nl + 1 : start + strlen( start );
    }
    len = strlen( start );
    while (len && (start[len - 1] == '\n' || start[len - 1] == '\r' || start[len - 1] == ' ')) len--;
    if (len >= 3 && !strncmp( start + len - 3, "```", 3 ))
    {
        len -= 3;
        while (len && (start[len - 1] == '\n' || start[len - 1] == '\r')) len--;
    }
    memmove( text, start, len );
    text[len] = 0;
}

/* The answer's lines, split at its line ends (\r\n, \n or \r), pointing into
 * text, which is cut there. *count of them; NULL for no memory. */
static inline char **ai_answer_lines( char *text, int *count )
{
    int n = 1, i = 0;
    char **lines, *p;

    for (p = text; *p; p++) if (*p == '\n' || (*p == '\r' && p[1] != '\n')) n++;
    if (!(lines = malloc( (size_t)n * sizeof(*lines) ))) return NULL;
    lines[i++] = text;
    for (p = text; *p; p++)
    {
        if (*p == '\r' && p[1] == '\n') { *p = 0; continue; }
        if (*p == '\n' || *p == '\r') { *p = 0; lines[i++] = p + 1; }
    }
    *count = i;
    return lines;
}

enum ai_edit_kind { AI_EDIT_CHANGE, AI_EDIT_ADD, AI_EDIT_REMOVE };

/* One change to the file, in the order they are put in: at is the line's index
 * in the file as the changes before this one left it. */
struct ai_edit
{
    enum ai_edit_kind kind;
    int at;           /* where, in the file as it is when this one is made */
    int old_line;     /* the file's line before any change (CHANGE, REMOVE), or -1 */
    int new_line;     /* the answer's line (CHANGE, ADD), or -1 */
};

/* The changes that make old into new: an LCS of the lines, and in each run
 * between two common lines the old lines changed into the new ones, one for
 * one, the rest removed or added. Returns the number of changes in *edits
 * (allocated, the caller frees), or -1 for files too long or no memory. */
static inline int ai_edit_diff( const char *const *old, int old_count, const char *const *new_lines, int new_count,
                                struct ai_edit **edits )
{
    uint16_t *table;
    struct ai_edit *out;
    int i, j, n = 0, at = 0;

    *edits = NULL;
    if (old_count > AI_EDIT_MAX_LINES || new_count > AI_EDIT_MAX_LINES) return -1;
    if (!(table = calloc( (size_t)(old_count + 1) * (size_t)(new_count + 1), sizeof(*table) ))) return -1;
#define AI_T( a, b ) table[(size_t)(a) * (size_t)(new_count + 1) + (size_t)(b)]
    for (i = old_count - 1; i >= 0; i--)
        for (j = new_count - 1; j >= 0; j--)
            AI_T( i, j ) = !strcmp( old[i], new_lines[j] ) ? AI_T( i + 1, j + 1 ) + 1
                         : AI_T( i + 1, j ) > AI_T( i, j + 1 ) ? AI_T( i + 1, j ) : AI_T( i, j + 1 );
    if (!(out = malloc( (size_t)(old_count + new_count + 1) * sizeof(*out) ))) { free( table ); return -1; }
    i = j = 0;
    while (i < old_count || j < new_count)
    {
        int i0 = i, j0 = j, k;

        if (i < old_count && j < new_count && !strcmp( old[i], new_lines[j] ))
        {
            i++; j++; at++;
            continue;
        }
        /* The run up to the next common line. */
        while (i < old_count || j < new_count)
        {
            if (i < old_count && j < new_count && !strcmp( old[i], new_lines[j] ) &&
                AI_T( i, j ) == AI_T( i + 1, j + 1 ) + 1)
                break;
            if (j >= new_count || (i < old_count && AI_T( i + 1, j ) >= AI_T( i, j + 1 ))) i++;
            else j++;
        }
        for (k = 0; i0 + k < i && j0 + k < j; k++)
            out[n++] = (struct ai_edit){ AI_EDIT_CHANGE, at++, i0 + k, j0 + k };
        for (int r = i0 + k; r < i; r++)
            out[n++] = (struct ai_edit){ AI_EDIT_REMOVE, at, r, -1 };
        for (int a = j0 + k; a < j; a++)
            out[n++] = (struct ai_edit){ AI_EDIT_ADD, at++, -1, a };
    }
#undef AI_T
    free( table );
    *edits = out;
    return n;
}

#endif
