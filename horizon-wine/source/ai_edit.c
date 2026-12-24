/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 *
 * The text editor's "Change with AI" over the network: one chat completion,
 * OpenAI's format, which OpenRouter speaks and with it most services that host
 * models (ai-url, ai-key and ai-model in the launcher's settings). The model is
 * told to give back the whole file and nothing else; the editor shows what it
 * changed and puts it in only when the user agrees (launcher_text_edit.c).
 */
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <curl/curl.h>

#include "ai_edit.h"
#include "ai_edit_core.h"

extern void wine_nx_runtime_trace( const char *message );

#define AI_EDIT_BODY_MAX (2u * 1024u * 1024u)

static const char ai_edit_instructions[] =
    "You edit configuration files of PC games. Apply the user's request to the file and reply with the "
    "complete edited file only: no explanation, no Markdown, no code fences, nothing before or after it. "
    "Keep every line the request does not concern exactly as it is, with its comments, order, spacing and "
    "case. Use the setting names and value formats the file already uses. If the request cannot be done in "
    "this file, reply with the file unchanged. The user may write in any language.";

struct ai_buffer { char *data; size_t size, capacity; };
struct ai_progress { int (*cancelled)( void *data ); void *data; };

static pthread_once_t ai_curl_once = PTHREAD_ONCE_INIT;
static CURLcode ai_curl_init_result;

static void ai_initialize_curl( void ) { ai_curl_init_result = curl_global_init( CURL_GLOBAL_DEFAULT ); }

static int ai_transfer_progress( void *data, curl_off_t total, curl_off_t now, curl_off_t upload, curl_off_t uploaded )
{
    const struct ai_progress *progress = data;

    (void)total; (void)now; (void)upload; (void)uploaded;
    return progress->cancelled && progress->cancelled( progress->data );
}

static size_t ai_receive( void *data, size_t size, size_t count, void *opaque )
{
    struct ai_buffer *buffer = opaque;
    size_t bytes;
    char *grown;

    if (count && size > SIZE_MAX / count) return 0;
    bytes = size * count;
    if (bytes > AI_EDIT_BODY_MAX - buffer->size) return 0;
    if (buffer->size + bytes + 1 > buffer->capacity)
    {
        size_t capacity = buffer->capacity ? buffer->capacity : 8192;
        while (capacity < buffer->size + bytes + 1) capacity *= 2;
        if (!(grown = realloc( buffer->data, capacity ))) return 0;
        buffer->data = grown;
        buffer->capacity = capacity;
    }
    memcpy( buffer->data + buffer->size, data, bytes );
    buffer->size += bytes;
    buffer->data[buffer->size] = 0;
    return bytes;
}

/* {"model":...,"temperature":0,"messages":[{"role":"system",...},{"role":"user",...}]} */
static char *ai_request_body( const char *model, const char *file_name, const char *file_text, const char *request )
{
    size_t size = 1024 + 2 * (strlen( model ) + strlen( file_name ) + strlen( request ) + sizeof(ai_edit_instructions)) +
                  6 * strlen( file_text );
    char *body = malloc( size );
    long used;

    if (!body) return NULL;
    used = snprintf( body, size, "{\"model\":\"" );
    if ((used = ai_json_escape( body, size, used, model )) < 0) goto fail;
    used += snprintf( body + used, size - used, "\",\"temperature\":0,\"messages\":[{\"role\":\"system\",\"content\":\"" );
    if ((used = ai_json_escape( body, size, used, ai_edit_instructions )) < 0) goto fail;
    used += snprintf( body + used, size - used, "\"},{\"role\":\"user\",\"content\":\"" );
    if ((used = ai_json_escape( body, size, used, "Request: " )) < 0 ||
        (used = ai_json_escape( body, size, used, request )) < 0 ||
        (used = ai_json_escape( body, size, used, "\n\nFile name: " )) < 0 ||
        (used = ai_json_escape( body, size, used, file_name )) < 0 ||
        (used = ai_json_escape( body, size, used, "\n\nFile:\n" )) < 0 ||
        (used = ai_json_escape( body, size, used, file_text )) < 0)
        goto fail;
    if ((size_t)used + 8 >= size) goto fail;
    strcpy( body + used, "\"}]}" );
    return body;
fail:
    free( body );
    return NULL;
}

enum ai_edit_result ai_edit_ask( const struct ai_edit_config *config, const char *file_name, const char *file_text,
                                 const char *request, char **answer, char *message, size_t message_size,
                                 int (*cancelled)( void *data ), void *data )
{
    struct ai_progress progress = { cancelled, data };
    struct ai_buffer response = { 0 };
    struct curl_slist *headers = NULL;
    char authorization[600], curl_error[CURL_ERROR_SIZE] = "", line[400], *body, *error = NULL;
    const char *url = config->url && config->url[0] ? config->url : AI_EDIT_DEFAULT_URL;
    const char *model = config->model && config->model[0] ? config->model : AI_EDIT_DEFAULT_MODEL;
    long status = 0;
    CURLcode code;
    CURL *curl;

    *answer = NULL;
    if (message_size) message[0] = 0;
    if (!config->key || !config->key[0]) return AI_EDIT_NO_KEY;
    pthread_once( &ai_curl_once, ai_initialize_curl );
    if (ai_curl_init_result != CURLE_OK) return AI_EDIT_NETWORK;
    if (!(body = ai_request_body( model, file_name, file_text, request ))) return AI_EDIT_NO_MEMORY;
    if (!(curl = curl_easy_init())) { free( body ); return AI_EDIT_NETWORK; }
    snprintf( authorization, sizeof(authorization), "Authorization: Bearer %s", config->key );
    headers = curl_slist_append( headers, authorization );
    headers = curl_slist_append( headers, "Content-Type: application/json" );
    /* OpenRouter shows an app's requests under its name; nothing of the user. */
    headers = curl_slist_append( headers, "X-Title: Autorun" );
    if (!headers) { curl_easy_cleanup( curl ); free( body ); return AI_EDIT_NO_MEMORY; }
    curl_easy_setopt( curl, CURLOPT_URL, url );
    curl_easy_setopt( curl, CURLOPT_HTTPHEADER, headers );
    curl_easy_setopt( curl, CURLOPT_POSTFIELDS, body );
    curl_easy_setopt( curl, CURLOPT_WRITEFUNCTION, ai_receive );
    curl_easy_setopt( curl, CURLOPT_WRITEDATA, &response );
    curl_easy_setopt( curl, CURLOPT_CONNECTTIMEOUT, 15L );
    /* A free model takes its time with a whole file to write back. */
    curl_easy_setopt( curl, CURLOPT_TIMEOUT, 180L );
    curl_easy_setopt( curl, CURLOPT_NOSIGNAL, 1L );
    curl_easy_setopt( curl, CURLOPT_SSL_VERIFYPEER, 1L );
    curl_easy_setopt( curl, CURLOPT_SSL_VERIFYHOST, 2L );
    curl_easy_setopt( curl, CURLOPT_USERAGENT, "Autorun/ai-edit" );
    curl_easy_setopt( curl, CURLOPT_ERRORBUFFER, curl_error );
    curl_easy_setopt( curl, CURLOPT_NOPROGRESS, 0L );
    curl_easy_setopt( curl, CURLOPT_XFERINFOFUNCTION, ai_transfer_progress );
    curl_easy_setopt( curl, CURLOPT_XFERINFODATA, &progress );
#if LIBCURL_VERSION_NUM >= 0x075500
    curl_easy_setopt( curl, CURLOPT_PROTOCOLS_STR, "https,http" );
#endif
    code = curl_easy_perform( curl );
    curl_easy_getinfo( curl, CURLINFO_RESPONSE_CODE, &status );
    curl_slist_free_all( headers );
    curl_easy_cleanup( curl );
    free( body );
    if (code != CURLE_OK)
    {
        free( response.data );
        if (code == CURLE_ABORTED_BY_CALLBACK) return AI_EDIT_CANCELLED;
        snprintf( line, sizeof(line), "[AI] request failed: curl=%d (%s), http=%ld, errno=%d", (int)code,
                  curl_error[0] ? curl_error : curl_easy_strerror( code ), status, errno );
        wine_nx_runtime_trace( line );
        return AI_EDIT_NETWORK;
    }
    *answer = response.data ? ai_answer_text( response.data, response.size, &error ) : NULL;
    snprintf( line, sizeof(line), "[AI] %s with %s: http=%ld, %u bytes back%s", url, model, status,
              (unsigned int)response.size, *answer ? "" : ", no file in it" );
    wine_nx_runtime_trace( line );
    free( response.data );
    if (error && message_size) snprintf( message, message_size, "%s", error );
    free( error );
    if (status == 401 || status == 403)
    {
        free( *answer );
        *answer = NULL;
        return AI_EDIT_NO_KEY;
    }
    if (!*answer) return message_size && message[0] ? AI_EDIT_REFUSED : AI_EDIT_BAD_ANSWER;
    ai_answer_clean( *answer );
    return AI_EDIT_OK;
}
