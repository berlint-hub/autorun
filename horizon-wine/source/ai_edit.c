/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 *
 * The launcher's AI help over the network: one question, one answer. OpenAI's
 * chat completions, which OpenRouter speaks and with it most services that
 * host models, or Anthropic's Messages API for a key of theirs (ai-url, ai-key
 * and ai-model in the launcher's settings).
 */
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

/* With an OpenRouter key and no model set: these in turn, each when the one
 * before has no room, is gone or gives no answer. */
static const char *const ai_free_models[] =
{
    "z-ai/glm-5.3:free", "nvidia/nemotron-3-ultra-550b-a55b:free", "google/gemma-4-31b-it:free",
    AI_EDIT_DEFAULT_MODEL,
};
/* Room for the answer and what the model thinks before it. */
#define AI_EDIT_MAX_TOKENS 16000

struct ai_buffer { char *data; size_t size, capacity; };
struct ai_progress { int (*report)( void *data, const char *model ); void *data; const char *model; };

static pthread_once_t ai_curl_once = PTHREAD_ONCE_INIT;
static CURLcode ai_curl_init_result;

static void ai_initialize_curl( void ) { ai_curl_init_result = curl_global_init( CURL_GLOBAL_DEFAULT ); }

static int ai_transfer_progress( void *data, curl_off_t total, curl_off_t now, curl_off_t upload, curl_off_t uploaded )
{
    const struct ai_progress *progress = data;

    (void)total; (void)now; (void)upload; (void)uploaded;
    return progress->report && progress->report( progress->data, progress->model );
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

int ai_edit_is_anthropic( const struct ai_edit_config *config )
{
    if (config->url && config->url[0]) return strstr( config->url, "api.anthropic.com" ) != NULL;
    return config->key && !strncmp( config->key, "sk-ant-", 7 );
}

/* {"model":...,"max_tokens":...,"messages":[{"role":"system",...},{"role":"user",...}]}, and Anthropic's, whose
 * instructions stand beside the messages. */
static char *ai_request_body( int anthropic, const char *model, const char *instructions, const char *question )
{
    size_t size = 1024 + 2 * strlen( model ) + 6 * (strlen( instructions ) + strlen( question ));
    char *body = malloc( size );
    long used;

    if (!body) return NULL;
    used = snprintf( body, size, "{\"model\":\"" );
    if ((used = ai_json_escape( body, size, used, model )) < 0) goto fail;
    used += snprintf( body + used, size - used, "\",\"max_tokens\":%d,", AI_EDIT_MAX_TOKENS );
    if (anthropic && !strcmp( model, AI_EDIT_ANTHROPIC_MODEL ))
        /* A question its safeguards decline by mistake goes to another model. */
        used += snprintf( body + used, size - used, "\"output_config\":{\"effort\":\"medium\"},\"fallbacks\":\"default\"," );
    used += snprintf( body + used, size - used, anthropic ? "\"system\":\"" :
                      "\"messages\":[{\"role\":\"system\",\"content\":\"" );
    if ((used = ai_json_escape( body, size, used, instructions )) < 0) goto fail;
    used += snprintf( body + used, size - used, anthropic ? "\",\"messages\":[{\"role\":\"user\",\"content\":\"" :
                      "\"},{\"role\":\"user\",\"content\":\"" );
    if ((used = ai_json_escape( body, size, used, question )) < 0) goto fail;
    if ((size_t)used + 8 >= size) goto fail;
    strcpy( body + used, "\"}]}" );
    return body;
fail:
    free( body );
    return NULL;
}

static enum ai_edit_result ai_ask_model( const struct ai_edit_config *config, const char *model,
                                         const char *instructions, const char *question, char **answer,
                                         char *message, size_t message_size, struct ai_progress *progress )
{
    const int anthropic = ai_edit_is_anthropic( config );
    const char *url = config->url && config->url[0] ? config->url :
                      anthropic ? AI_EDIT_ANTHROPIC_URL : AI_EDIT_DEFAULT_URL;
    struct ai_buffer response = { 0 };
    struct curl_slist *headers = NULL, *grown;
    char authorization[600], curl_error[CURL_ERROR_SIZE] = "", line[700], *body, *error = NULL;
    const char *list[4] = { "Content-Type: application/json", authorization, NULL, NULL };
    enum ai_stop stop = AI_STOP_DONE;
    double connected = 0;
    long status = 0;
    CURLcode code;
    CURL *curl;

    message[0] = 0;
    if (!(body = ai_request_body( anthropic, model, instructions, question ))) return AI_EDIT_NO_MEMORY;
    if (!(curl = curl_easy_init())) { free( body ); return AI_EDIT_NETWORK; }
    if (anthropic)
    {
        snprintf( authorization, sizeof(authorization), "x-api-key: %s", config->key );
        list[2] = "anthropic-version: 2026-10-21";
        if (!strcmp( model, AI_EDIT_ANTHROPIC_MODEL )) list[3] = "anthropic-beta: server-side-fallback-2026-07-01";
    }
    else
    {
        snprintf( authorization, sizeof(authorization), "Authorization: Bearer %s", config->key );
        /* OpenRouter shows an app's requests under its name; nothing of the user. */
        list[2] = "X-Title: Autorun";
    }
    for (int i = 0; i < 4 && list[i]; i++)
    {
        if (!(grown = curl_slist_append( headers, list[i] )))
        {
            curl_slist_free_all( headers );
            curl_easy_cleanup( curl );
            free( body );
            return AI_EDIT_NO_MEMORY;
        }
        headers = grown;
    }
    progress->model = model;
    curl_easy_setopt( curl, CURLOPT_URL, url );
    curl_easy_setopt( curl, CURLOPT_HTTPHEADER, headers );
    curl_easy_setopt( curl, CURLOPT_POSTFIELDS, body );
    curl_easy_setopt( curl, CURLOPT_WRITEFUNCTION, ai_receive );
    curl_easy_setopt( curl, CURLOPT_WRITEDATA, &response );
    curl_easy_setopt( curl, CURLOPT_CONNECTTIMEOUT, 15L );
    /* A free model takes its time, and one that thinks first more. */
    curl_easy_setopt( curl, CURLOPT_TIMEOUT, 180L );
    curl_easy_setopt( curl, CURLOPT_NOSIGNAL, 1L );
    curl_easy_setopt( curl, CURLOPT_SSL_VERIFYPEER, 1L );
    curl_easy_setopt( curl, CURLOPT_SSL_VERIFYHOST, 2L );
    curl_easy_setopt( curl, CURLOPT_USERAGENT, "Autorun/ai-edit" );
    curl_easy_setopt( curl, CURLOPT_ERRORBUFFER, curl_error );
    curl_easy_setopt( curl, CURLOPT_NOPROGRESS, 0L );
    curl_easy_setopt( curl, CURLOPT_XFERINFOFUNCTION, ai_transfer_progress );
    curl_easy_setopt( curl, CURLOPT_XFERINFODATA, progress );
#if LIBCURL_VERSION_NUM >= 0x075500
    curl_easy_setopt( curl, CURLOPT_PROTOCOLS_STR, "https,http" );
#endif
    code = curl_easy_perform( curl );
    curl_easy_getinfo( curl, CURLINFO_PRETRANSFER_TIME, &connected );
    curl_easy_getinfo( curl, CURLINFO_RESPONSE_CODE, &status );
    curl_slist_free_all( headers );
    curl_easy_cleanup( curl );
    free( body );
    if (code != CURLE_OK)
    {
        free( response.data );
        if (code == CURLE_ABORTED_BY_CALLBACK) return AI_EDIT_CANCELLED;
        snprintf( line, sizeof(line), "[AI] %s: request failed: curl=%d (%s), http=%ld", model, (int)code,
                  curl_error[0] ? curl_error : curl_easy_strerror( code ), status );
        wine_nx_runtime_trace( line );
        snprintf( message, message_size, "%s", curl_error[0] ? curl_error : curl_easy_strerror( code ) );
        /* Reached, but no answer in time. */
        return code == CURLE_OPERATION_TIMEDOUT && connected > 0 ? AI_EDIT_BUSY : AI_EDIT_NETWORK;
    }
    *answer = response.data ? ai_answer_text( response.data, response.size, &stop, &error ) : NULL;
    if (error) snprintf( message, message_size, "%s", error );
    snprintf( line, sizeof(line), "[AI] %s: http=%ld, %u bytes back%s%s%s", model, status,
              (unsigned int)response.size, *answer ? "" : ", no text in it", error ? ": " : "", error ? message : "" );
    wine_nx_runtime_trace( line );
    free( response.data );
    free( error );
    if (*answer && status < 400 && stop == AI_STOP_DONE) return AI_EDIT_OK;
    free( *answer );
    *answer = NULL;
    if (status == 401) return AI_EDIT_NO_KEY;
    if (status == 402) return AI_EDIT_NO_CREDIT;
    if (status == 429 || status == 529) return AI_EDIT_BUSY;
    if (stop == AI_STOP_LENGTH) return AI_EDIT_CUT;
    if (stop == AI_STOP_REFUSED) snprintf( message, message_size, "The model declined to answer." );
    else if (status >= 400 && !message[0]) snprintf( message, message_size, "HTTP error %ld", status );
    return message[0] ? AI_EDIT_REFUSED : AI_EDIT_BAD_ANSWER;
}

enum ai_edit_result ai_edit_ask( const struct ai_edit_config *config, const char *instructions, const char *question,
                                 char **answer, char *message, size_t message_size,
                                 int (*progress)( void *data, const char *model ), void *data )
{
    const int anthropic = ai_edit_is_anthropic( config );
    struct ai_progress report = { progress, data, "" };
    enum ai_edit_result result = AI_EDIT_NO_KEY;
    char model[160];

    *answer = NULL;
    message[0] = 0;
    if (!config->key || !config->key[0]) return AI_EDIT_NO_KEY;
    pthread_once( &ai_curl_once, ai_initialize_curl );
    if (ai_curl_init_result != CURLE_OK) return AI_EDIT_NETWORK;
    snprintf( model, sizeof(model), "%s", config->model ? config->model : "" );
    if (!strcmp( model, AI_EDIT_DEFAULT_MODEL )) model[0] = 0;
    if (anthropic)
    {
        /* OpenRouter's name for one of theirs: anthropic/claude-opus-5.6. */
        char *name = strncmp( model, "anthropic/", 10 ) ? model : model + 10;

        for (char *p = name; *p; p++) if (*p == '.') *p = '-';
        return ai_ask_model( config, strncmp( name, "claude-", 7 ) ? AI_EDIT_ANTHROPIC_MODEL : name, instructions,
                             question, answer, message, message_size, &report );
    }
    if (model[0] || (config->url && config->url[0]))
        return ai_ask_model( config, model[0] ? model : AI_EDIT_DEFAULT_MODEL, instructions, question, answer,
                             message, message_size, &report );
    for (size_t i = 0; i < sizeof(ai_free_models) / sizeof(ai_free_models[0]); i++)
    {
        result = ai_ask_model( config, ai_free_models[i], instructions, question, answer, message, message_size, &report );
        /* Another model does not help these. */
        if (result == AI_EDIT_OK || result == AI_EDIT_NO_KEY || result == AI_EDIT_CANCELLED ||
            result == AI_EDIT_NO_MEMORY || result == AI_EDIT_NETWORK) break;
    }
    return result;
}
