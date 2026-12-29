/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 * One question to a chat model and its answer (ai_edit.c), for the launcher's
 * AI help with a game's settings files and controls (launcher_ai.c). */
#ifndef WINE_NX_AI_EDIT_H
#define WINE_NX_AI_EDIT_H

#include <stddef.h>

/* OpenRouter's chat completions, which every OpenAI-style service also takes
 * at its own address (ai-url), or with a key of Anthropic's own (sk-ant-...)
 * its Messages API. */
#ifndef AI_EDIT_DEFAULT_URL   /* tests/ai_ask.c asks a server of its own */
#define AI_EDIT_DEFAULT_URL   "https://openrouter.ai/api/v1/chat/completions"
#define AI_EDIT_ANTHROPIC_URL "https://api.anthropic.com/v1/messages"
#endif
#define AI_EDIT_ANTHROPIC_MODEL "claude-opus-5-6"
/* OpenRouter's router over the free models, some of them tiny: the last of
 * those tried when no model is set (ai_free_models). */
#define AI_EDIT_DEFAULT_MODEL "openrouter/free"

struct ai_edit_config
{
    const char *url, *key, *model;
};

enum ai_edit_result
{
    AI_EDIT_OK,
    AI_EDIT_NO_KEY,       /* none set, or the service refused it (401) */
    AI_EDIT_NO_CREDIT,    /* 402 */
    AI_EDIT_BUSY,         /* 429, 529: too many questions, or the model overloaded */
    AI_EDIT_NETWORK,      /* no connection, or none in time */
    AI_EDIT_REFUSED,      /* the service answered with an error (message says it) */
    AI_EDIT_BAD_ANSWER,   /* an answer without text in it */
    AI_EDIT_CUT,          /* an answer that stopped before its end */
    AI_EDIT_CANCELLED,
    AI_EDIT_NO_MEMORY,
};

int ai_edit_is_anthropic( const struct ai_edit_config *config );

/* Asks instructions and question; *answer is the text back (the caller frees
 * it). message gets the service's own words when it refused. progress is told
 * the model asked, again and again, and stops it by returning non-zero.
 * Blocking: run off the screen's thread. */
enum ai_edit_result ai_edit_ask( const struct ai_edit_config *config, const char *instructions, const char *question,
                                 char **answer, char *message, size_t message_size,
                                 int (*progress)( void *data, const char *model ), void *data );

#endif
