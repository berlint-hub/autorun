/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 * The launcher's AI help (launcher_ai.c): a game's settings files, from the
 * text editor, and its controls. */
#ifndef WINE_NX_LAUNCHER_AI_H
#define WINE_NX_LAUNCHER_AI_H

#include "launcher_text.h"
#include "launcher_ui.h"

/* The service, the key and the model from the launcher's settings, the game
 * asked about, and how to ask for a key that is not set yet and keep it (key
 * gets it; 0 when the user gave none). Copied; set before what follows. */
struct launcher_ai
{
    const char *url, *key, *model, *game;
    const char *language;    /* what the notes are written in; "" for English */
    int (*ask_key)( void *data, char *key, size_t size );
    void *data;
};
void launcher_ai_set( const struct launcher_ai *ai );

/* Asks what to change in text, the file called name, shows the changes and
 * puts them in when the user agrees. Returns 1 when text changed. */
int launcher_ai_edit( struct ui *ui, struct launcher_text *text, const char *name );

/* The same for program's controls. binds: a settings file of the game that has
 * its own keys, or NULL. */
void launcher_ai_controls( struct ui *ui, const char *root, const char *program, int keyboard_auto,
                           const struct launcher_text *binds );
/* The controls as they were before the AI last changed them. */
int launcher_ai_controls_kept( const char *root, const char *program, int keyboard_auto );
void launcher_ai_controls_restore( struct ui *ui, const char *root, const char *program, int keyboard_auto );

#endif
