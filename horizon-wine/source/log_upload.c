/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 *
 * Files put into a private GitHub repository through GitHub's contents API: a
 * commit each, which also works in a repository that is still empty. The token
 * is one of the user's that reaches that repository alone. A repository anyone
 * can read is refused, and keys are taken out of a file before it leaves.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE    /* memmem */
#endif
#include <ctype.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include <curl/curl.h>
#include <zlib.h>

#include "json_reader.h"
#include "log_upload.h"

extern void wine_nx_runtime_trace( const char *message );

#define LOG_CHUNK (128u * 1024u)
#define LOG_REPLY_MAX (256u * 1024u)

struct log_buffer { char *data; size_t size, capacity; };

static pthread_once_t log_curl_once = PTHREAD_ONCE_INIT;
static CURLcode log_curl_init_result;

static void log_initialize_curl( void ) { log_curl_init_result = curl_global_init( CURL_GLOBAL_DEFAULT ); }

static int log_reserve( struct log_buffer *buffer, size_t more )
{
    size_t capacity = buffer->capacity ? buffer->capacity : 8192;
    char *grown;

    if (more > SIZE_MAX / 4 - buffer->size) return 0;
    if (buffer->size + more <= buffer->capacity) return 1;
    while (capacity < buffer->size + more) capacity *= 2;
    if (!(grown = realloc( buffer->data, capacity ))) return 0;
    buffer->data = grown;
    buffer->capacity = capacity;
    return 1;
}

static int log_is_cancelled( const struct log_upload *up ) { return up->cancelled && up->cancelled( up->data ); }

static int name_char( unsigned char c ) { return isalnum( c ) || c == '.' || c == '_' || c == '-'; }

int log_upload_repo( const char *text, char *out, size_t size )
{
    size_t len, i, slash = 0;
    int slashes = 0;

    while (isspace( (unsigned char)*text )) text++;
    if (!strncasecmp( text, "https://", 8 )) text += 8;
    if (!strncasecmp( text, "www.", 4 )) text += 4;
    if (!strncasecmp( text, "github.com/", 11 )) text += 11;
    for (len = strlen( text ); len && (isspace( (unsigned char)text[len - 1] ) || text[len - 1] == '/'); len--) ;
    if (len > 4 && !strncasecmp( text + len - 4, ".git", 4 )) len -= 4;
    for (i = 0; i < len; i++)
    {
        if (text[i] == '/') { slashes++; slash = i; }
        else if (!name_char( text[i] )) return 0;
    }
    if (slashes != 1 || !slash || slash + 1 == len || len >= size) return 0;
    /* "." and ".." would name another place. */
    if (text[0] == '.' || (text[slash + 1] == '.' && (len == slash + 2 || (len == slash + 3 && text[slash + 2] == '.'))))
        return 0;
    memcpy( out, text, len );
    out[len] = 0;
    return 1;
}

static int key_char( unsigned char c ) { return isalnum( c ) || c == '_' || c == '-'; }

void log_upload_redact( char *text, size_t size, const char *const *secrets, int count )
{
    static const char *const kinds[] = { "github_pat_", "ghp_", "gho_", "sk-or-", "sk-ant-" };
    char *p, *end = text + size, *q;
    size_t len, i;

    for (int s = 0; s < count; s++)
    {
        /* A short one would be found in ordinary words. */
        if (!secrets[s] || (len = strlen( secrets[s] )) < 8) continue;
        for (p = text; (p = memmem( p, end - p, secrets[s], len )); p += len) memset( p, '*', len );
    }
    for (i = 0; i < sizeof(kinds) / sizeof(kinds[0]); i++)
    {
        len = strlen( kinds[i] );
        for (p = text; (p = memmem( p, end - p, kinds[i], len )); p = q)
        {
            for (q = p + len; q < end && key_char( *q ); q++) ;
            if (q - p >= (ptrdiff_t)len + 12) memset( p + len, '*', q - p - len );
        }
    }
}

static int log_deflate( z_stream *z, struct log_buffer *out, const void *data, size_t size, int flush )
{
    int ret;

    z->next_in = (Bytef *)data;
    z->avail_in = size;
    do
    {
        if (!log_reserve( out, 64 * 1024 )) return 0;
        z->next_out = (Bytef *)out->data + out->size;
        z->avail_out = out->capacity - out->size;
        ret = deflate( z, flush );
        out->size = (char *)z->next_out - out->data;
        if (ret == Z_STREAM_ERROR) return 0;
    } while (z->avail_in || (flush == Z_FINISH ? ret != Z_STREAM_END : !z->avail_out));
    return 1;
}

/* Up to most bytes of file from where it stands, a chunk at a time and each cut
 * after a space or a line's end, so that no key lies across two of them. broken:
 * the last word goes on beyond most, and is left out for the same reason. */
static enum log_upload_result log_pack_part( const struct log_upload *up, FILE *file, unsigned long long most,
                                             int broken, char *chunk, z_stream *z, struct log_buffer *out )
{
    const char *all[17];
    int count = 0;
    size_t held = 0, got, want, cut;

    all[count++] = up->token;
    for (int i = 0; i < up->secret_count && count < 17; i++) all[count++] = up->secrets[i];
    for (;;)
    {
        if (log_is_cancelled( up )) return LOG_UPLOAD_CANCELLED;
        want = LOG_CHUNK - held;
        if (want > most) want = most;
        got = want ? fread( chunk + held, 1, want, file ) : 0;
        most -= got;
        held += got;
        if (!held) return LOG_UPLOAD_OK;
        cut = held;
        if (got || broken) for (cut = held; cut && (unsigned char)chunk[cut - 1] > ' '; cut--) ;
        if (!cut)
        {
            if (!got) return LOG_UPLOAD_OK;
            if (held < LOG_CHUNK) continue;
            cut = held;
        }
        log_upload_redact( chunk, cut, all, count );
        if (!log_deflate( z, out, chunk, cut, Z_NO_FLUSH )) return LOG_UPLOAD_NO_MEMORY;
        memmove( chunk, chunk + cut, held -= cut );
        if (!got) return LOG_UPLOAD_OK;
    }
}

enum log_upload_result log_upload_pack( const struct log_upload *up, const char *path, char **out, size_t *size )
{
    enum log_upload_result result = LOG_UPLOAD_NO_MEMORY;
    struct log_buffer packed = { 0 };
    z_stream z = { 0 };
    char *chunk, line[120];
    long long length;
    FILE *file;

    *out = NULL;
    *size = 0;
    if (!(file = fopen( path, "rb" ))) return LOG_UPLOAD_NO_FILE;
    if (fseeko( file, 0, SEEK_END ) || (length = ftello( file )) < 0 || fseeko( file, 0, SEEK_SET ))
    {
        fclose( file );
        return LOG_UPLOAD_NO_FILE;
    }
    if (!(chunk = malloc( LOG_CHUNK ))) { fclose( file ); return LOG_UPLOAD_NO_MEMORY; }
    /* 16 more than the window's bits: gzip's frame. */
    if (deflateInit2( &z, 5, Z_DEFLATED, 15 + 16, 8, Z_DEFAULT_STRATEGY ) == Z_OK)
    {
        const long long left_out = length - (long long)LOG_UPLOAD_HEAD - (long long)LOG_UPLOAD_TAIL;

        if (left_out <= 0) result = log_pack_part( up, file, length, 0, chunk, &z, &packed );
        else if ((result = log_pack_part( up, file, LOG_UPLOAD_HEAD, 1, chunk, &z, &packed )) == LOG_UPLOAD_OK)
        {
            int n = snprintf( line, sizeof(line), "\n[Autorun left %lld bytes out here]\n", left_out ), c;

            if (fseeko( file, LOG_UPLOAD_HEAD + left_out, SEEK_SET )) result = LOG_UPLOAD_NO_FILE;
            else if (!log_deflate( &z, &packed, line, n, Z_NO_FLUSH )) result = LOG_UPLOAD_NO_MEMORY;
            else
            {
                /* The end begins amid a line, perhaps amid a key: from the next one. */
                for (n = 0; n < 4096 && (c = getc( file )) != EOF && c != '\n'; n++) ;
                result = log_pack_part( up, file, LOG_UPLOAD_TAIL, 0, chunk, &z, &packed );
            }
        }
        if (result == LOG_UPLOAD_OK && ferror( file )) result = LOG_UPLOAD_NO_FILE;
        if (result == LOG_UPLOAD_OK && !log_deflate( &z, &packed, "", 0, Z_FINISH )) result = LOG_UPLOAD_NO_MEMORY;
        deflateEnd( &z );
    }
    free( chunk );
    fclose( file );
    if (result != LOG_UPLOAD_OK) { free( packed.data ); return result; }
    *out = packed.data;
    *size = packed.size;
    return LOG_UPLOAD_OK;
}

static size_t log_receive( void *data, size_t size, size_t count, void *opaque )
{
    struct log_buffer *buffer = opaque;
    size_t bytes = size * count;

    if (bytes > LOG_REPLY_MAX - buffer->size || !log_reserve( buffer, bytes )) return 0;
    memcpy( buffer->data + buffer->size, data, bytes );
    buffer->size += bytes;
    return bytes;
}

static int log_transfer_progress( void *data, curl_off_t total, curl_off_t now, curl_off_t upload, curl_off_t uploaded )
{
    (void)total; (void)now; (void)upload; (void)uploaded;
    return log_is_cancelled( data );
}

/* One request; body NULL to read. *status is GitHub's, 0 when none came. */
static enum log_upload_result log_request( const struct log_upload *up, const char *url, const char *body, size_t size,
                                           struct log_buffer *reply, long *status, char *message, size_t message_size )
{
    char authorization[600], curl_error[CURL_ERROR_SIZE] = "", line[400];
    const char *list[] = { authorization, "Accept: application/vnd.github+json", "X-GitHub-Api-Version: 2022-11-28",
                           "Content-Type: application/json", "Expect:" };
    struct curl_slist *headers = NULL, *grown;
    CURLcode code;
    CURL *curl;

    *status = 0;
    reply->size = 0;
    pthread_once( &log_curl_once, log_initialize_curl );
    if (log_curl_init_result != CURLE_OK || !(curl = curl_easy_init())) return LOG_UPLOAD_NETWORK;
    snprintf( authorization, sizeof(authorization), "Authorization: Bearer %s", up->token );
    for (size_t i = 0; i < sizeof(list) / sizeof(list[0]); i++)
    {
        if (!(grown = curl_slist_append( headers, list[i] )))
        {
            curl_slist_free_all( headers );
            curl_easy_cleanup( curl );
            return LOG_UPLOAD_NO_MEMORY;
        }
        headers = grown;
    }
    curl_easy_setopt( curl, CURLOPT_URL, url );
    curl_easy_setopt( curl, CURLOPT_HTTPHEADER, headers );
    if (body)
    {
        curl_easy_setopt( curl, CURLOPT_CUSTOMREQUEST, "PUT" );
        curl_easy_setopt( curl, CURLOPT_POSTFIELDSIZE_LARGE, (curl_off_t)size );
        curl_easy_setopt( curl, CURLOPT_POSTFIELDS, body );
    }
    curl_easy_setopt( curl, CURLOPT_WRITEFUNCTION, log_receive );
    curl_easy_setopt( curl, CURLOPT_WRITEDATA, reply );
    curl_easy_setopt( curl, CURLOPT_CONNECTTIMEOUT, 15L );
    curl_easy_setopt( curl, CURLOPT_LOW_SPEED_LIMIT, 100L );
    curl_easy_setopt( curl, CURLOPT_LOW_SPEED_TIME, 60L );
    curl_easy_setopt( curl, CURLOPT_NOSIGNAL, 1L );
    curl_easy_setopt( curl, CURLOPT_SSL_VERIFYPEER, 1L );
    curl_easy_setopt( curl, CURLOPT_SSL_VERIFYHOST, 2L );
    curl_easy_setopt( curl, CURLOPT_USERAGENT, "Autorun/logs" );
    curl_easy_setopt( curl, CURLOPT_ERRORBUFFER, curl_error );
    curl_easy_setopt( curl, CURLOPT_NOPROGRESS, 0L );
    curl_easy_setopt( curl, CURLOPT_XFERINFOFUNCTION, log_transfer_progress );
    curl_easy_setopt( curl, CURLOPT_XFERINFODATA, up );
#if LIBCURL_VERSION_NUM >= 0x075500
    curl_easy_setopt( curl, CURLOPT_PROTOCOLS_STR, LOG_UPLOAD_PROTOCOLS );
#endif
    code = curl_easy_perform( curl );
    curl_easy_getinfo( curl, CURLINFO_RESPONSE_CODE, status );
    curl_slist_free_all( headers );
    curl_easy_cleanup( curl );
    if (code == CURLE_OK) return LOG_UPLOAD_OK;
    if (code == CURLE_ABORTED_BY_CALLBACK) return LOG_UPLOAD_CANCELLED;
    *status = 0;
    snprintf( message, message_size, "%s", curl_error[0] ? curl_error : curl_easy_strerror( code ) );
    snprintf( line, sizeof(line), "[LOGS] request failed: curl=%d (%s)", (int)code, message );
    wine_nx_runtime_trace( line );
    return LOG_UPLOAD_NETWORK;
}

/* The members of GitHub's answer that matter here; a -1 stays when one is not
 * there. */
static void log_reply( const struct log_buffer *reply, int *private_, int *push, char *message, size_t message_size )
{
    struct parser p = { (const unsigned char *)reply->data, (const unsigned char *)reply->data, 0 };
    char name[100], said[300];

    if (!reply->size) return;
    p.end += reply->size;
    if (!consume( &p, '{' ) || consume( &p, '}' )) return;
    do
    {
        /* A longer name ends the reading; GitHub has none. */
        if (!json_string( &p, name, sizeof(name) ) || !consume( &p, ':' )) return;
        if (!strcmp( name, "private" )) { if (!json_bool( &p, private_ )) return; }
        else if (!strcmp( name, "message" ))
        {
            struct parser at = p;

            if (json_string( &p, said, sizeof(said) )) snprintf( message, message_size, "%s", said );
            else { p = at; if (!skip_value( &p )) return; }
        }
        else if (!strcmp( name, "permissions" ))
        {
            int value;

            if (!consume( &p, '{' )) return;
            if (consume( &p, '}' )) continue;
            do
            {
                if (!json_string( &p, name, sizeof(name) ) || !consume( &p, ':' ) || !json_bool( &p, &value )) return;
                if (!strcmp( name, "push" )) *push = value;
            } while (consume( &p, ',' ));
            if (!consume( &p, '}' )) return;
        }
        else if (!skip_value( &p )) return;
    } while (consume( &p, ',' ));
}

static enum log_upload_result log_refusal( long status, char *message, size_t message_size )
{
    if (status == 401) return LOG_UPLOAD_BAD_TOKEN;
    if (status == 404) return LOG_UPLOAD_NOT_FOUND;
    if (status == 429 || (status == 403 && strstr( message, "rate limit" ))) return LOG_UPLOAD_LIMIT;
    if (status == 403) return LOG_UPLOAD_NO_WRITE;
    if (!message[0]) snprintf( message, message_size, "HTTP error %ld", status );
    return LOG_UPLOAD_REFUSED;
}

static void log_trace_status( const char *what, long status, const char *message )
{
    char line[500];

    snprintf( line, sizeof(line), "[LOGS] %s: http=%ld%s%s", what, status, message[0] ? ": " : "", message );
    wine_nx_runtime_trace( line );
}

enum log_upload_result log_upload_check( const struct log_upload *up, char *message, size_t message_size )
{
    struct log_buffer reply = { 0 };
    enum log_upload_result result;
    int private_ = -1, push = -1;
    char url[400];
    long status;

    message[0] = 0;
    snprintf( url, sizeof(url), LOG_UPLOAD_API "/repos/%s", up->repo );
    result = log_request( up, url, NULL, 0, &reply, &status, message, message_size );
    if (result == LOG_UPLOAD_OK)
    {
        log_reply( &reply, &private_, &push, message, message_size );
        log_trace_status( "the repository", status, message );
        /* A repository that was renamed answers 301 and is not followed: the token would go along. */
        if (status >= 300 && status < 400) result = LOG_UPLOAD_NOT_FOUND;
        else if (status != 200) result = log_refusal( status, message, message_size );
        else if (private_ != 1) result = LOG_UPLOAD_PUBLIC;
        else if (!push) result = LOG_UPLOAD_NO_WRITE;
    }
    free( reply.data );
    return result;
}

/* {"message":"...","content":"..."}; commit has nothing JSON escapes. */
static char *log_body( const char *commit, const unsigned char *data, size_t size, size_t *length )
{
    static const char digits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t room, i;
    char *body, *p;

    if (size > SIZE_MAX / 2) return NULL;
    room = strlen( commit ) + (size + 2) / 3 * 4 + 64;
    if (!(body = malloc( room ))) return NULL;
    p = body + sprintf( body, "{\"message\":\"%s\",\"content\":\"", commit );
    for (i = 0; i + 2 < size; i += 3)
    {
        const unsigned int v = data[i] << 16 | data[i + 1] << 8 | data[i + 2];

        *p++ = digits[v >> 18];
        *p++ = digits[v >> 12 & 63];
        *p++ = digits[v >> 6 & 63];
        *p++ = digits[v & 63];
    }
    if (i < size)
    {
        const unsigned int v = data[i] << 16 | (i + 1 < size ? data[i + 1] << 8 : 0);

        *p++ = digits[v >> 18];
        *p++ = digits[v >> 12 & 63];
        *p++ = i + 1 < size ? digits[v >> 6 & 63] : '=';
        *p++ = '=';
    }
    strcpy( p, "\"}" );
    *length = p + 2 - body;
    return body;
}

enum log_upload_result log_upload_put( const struct log_upload *up, const char *path, const char *commit,
                                       const void *data, size_t size, char *message, size_t message_size )
{
    struct log_buffer reply = { 0 };
    enum log_upload_result result = LOG_UPLOAD_NETWORK;
    char url[900], *body;
    size_t length;
    long status = 0;
    int unused = -1, unsure = 0;

    message[0] = 0;
    for (const char *p = commit; *p; p++)
        if ((unsigned char)*p < ' ' || *p == '"' || *p == '\\') return LOG_UPLOAD_REFUSED;
    if (snprintf( url, sizeof(url), LOG_UPLOAD_API "/repos/%s/contents/%s", up->repo, path ) >= (int)sizeof(url))
        return LOG_UPLOAD_REFUSED;
    if (!(body = log_body( commit, data, size, &length ))) return LOG_UPLOAD_NO_MEMORY;
    for (int attempt = 0; attempt < 3; attempt++)
    {
        for (int i = 0; attempt && i < 20 && !log_is_cancelled( up ); i++) usleep( 100000 );
        if (log_is_cancelled( up )) { result = LOG_UPLOAD_CANCELLED; break; }
        message[0] = 0;
        result = log_request( up, url, body, length, &reply, &status, message, message_size );
        if (result == LOG_UPLOAD_NETWORK) { unsure = 1; continue; }
        if (result != LOG_UPLOAD_OK) break;
        if (status == 200 || status == 201) break;
        log_reply( &reply, &unused, &unused, message, message_size );
        /* There already: an attempt whose answer got lost had arrived. */
        if (status == 422 && unsure) { message[0] = 0; break; }
        log_trace_status( path, status, message );
        result = log_refusal( status, message, message_size );
        if (status < 500 && status != 409) break;
        unsure |= status >= 500;
    }
    free( reply.data );
    free( body );
    return result;
}
