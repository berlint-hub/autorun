/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 * The text editor's "Change with AI": a game's settings file and what the user
 * asked for, sent to a chat model, and the file it gives back (ai_edit.c). */
#ifndef WINE_NX_AI_EDIT_H
#define WINE_NX_AI_EDIT_H

#include <stddef.h>

/* OpenRouter's chat completions, which every OpenAI-style service also takes
 * at its own address (ai-url), and its router over the free models: a game's
 * settings need no large model. */
#define AI_EDIT_DEFAULT_URL   "https://openrouter.ai/api/v1/chat/completions"
#define AI_EDIT_DEFAULT_MODEL "openrouter/free"

struct ai_edit_config
{
    const char *url, *key, *model;
};

enum ai_edit_result
{
    AI_EDIT_OK,
    AI_EDIT_NO_KEY,       /* none set, or the service refused it (401, 403) */
    AI_EDIT_NETWORK,      /* no connection, or none in time */
    AI_EDIT_REFUSED,      /* the service answered with an error (message says it) */
    AI_EDIT_BAD_ANSWER,   /* an answer without a file in it */
    AI_EDIT_CANCELLED,
    AI_EDIT_NO_MEMORY,
};

/* Asks for file_text (UTF-8) changed as request says; *answer is the whole file
 * back (the caller frees it). message gets the service's own words when it
 * refused. Blocking: run off the screen's thread. */
enum ai_edit_result ai_edit_ask( const struct ai_edit_config *config, const char *file_name, const char *file_text,
                                 const char *request, char **answer, char *message, size_t message_size,
                                 int (*cancelled)( void *data ), void *data );

#endif
