/* source/ai_edit.c against tests/ai_server.py: built with the services'
 * addresses set to that server's (check-launcher-host.sh). */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ai_edit.h"

static char last[200];
static int stop_it;

void wine_nx_runtime_trace( const char *line )
{
    puts( line );
    assert( !strstr( line, "secret" ) );
}

static int progress( void *data, const char *model )
{
    (void)data;
    snprintf( last, sizeof(last), "%s", model );
    return stop_it;
}

static enum ai_edit_result ask( const char *key, const char *model, const char *wanted_model, char *message, size_t size )
{
    struct ai_edit_config config = { "", key, model };
    char *answer;
    enum ai_edit_result result = ai_edit_ask( &config, "instructions \"1\"\n", "question", &answer, message, size,
                                              progress, NULL );

    assert( (result == AI_EDIT_OK) == (answer != NULL) );
    if (answer) assert( strstr( answer, "2| Width=1280\n" ) );
    free( answer );
    if (wanted_model && strcmp( last, wanted_model )) { fprintf( stderr, "asked %s\n", last ); abort(); }
    return result;
}

int main( void )
{
    char message[200];

    assert( ask( "", "", NULL, message, sizeof(message) ) == AI_EDIT_NO_KEY );
    /* The free models in turn: no room, an empty answer, an answer. */
    assert( ask( "secret-chain", "", "google/gemma-4-31b-it:free", message, sizeof(message) ) == AI_EDIT_OK );
    assert( ask( "secret", "openrouter/free", "z-ai/glm-5.3:free", message, sizeof(message) ) == AI_EDIT_OK );
    assert( ask( "secret-bad", "", "z-ai/glm-5.3:free", message, sizeof(message) ) == AI_EDIT_NO_KEY );
    assert( !strcmp( message, "No auth credentials found" ) );
    /* One chosen is asked alone. */
    assert( ask( "secret-poor", "anthropic/claude-opus-5.6", "anthropic/claude-opus-5.6", message, sizeof(message) ) ==
            AI_EDIT_NO_CREDIT );
    assert( ask( "secret-cut", "some/model", "some/model", message, sizeof(message) ) == AI_EDIT_CUT );
    /* Anthropic's own key: their names for the models. */
    assert( ask( "sk-ant-secret", "", "claude-opus-5-6", message, sizeof(message) ) == AI_EDIT_OK );
    assert( ask( "sk-ant-secret", "anthropic/claude-haiku-5.5", "claude-haiku-5-5", message, sizeof(message) ) == AI_EDIT_OK );
    assert( ask( "sk-ant-secret", "google/gemma-4-31b-it:free", "claude-opus-5-6", message, sizeof(message) ) == AI_EDIT_OK );
    assert( ask( "sk-ant-secret-bad", "", "claude-opus-5-6", message, sizeof(message) ) == AI_EDIT_NO_KEY );
    stop_it = 1;
    assert( ask( "secret", "", NULL, message, sizeof(message) ) == AI_EDIT_CANCELLED );
    puts( "ai ask: the free models in turn, a chosen one, Anthropic's, and what goes wrong" );
    return 0;
}
