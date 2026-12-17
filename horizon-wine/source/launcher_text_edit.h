#ifndef WINE_NX_LAUNCHER_TEXT_EDIT_H
#define WINE_NX_LAUNCHER_TEXT_EDIT_H

#include "launcher_ui.h"

/* Whether a file's name is one the editor offers: settings and other text a
 * game keeps beside it (.ini, .cfg, .txt, ...). */
int launcher_text_edit_offers( const char *name );

/* The editor, on the file at path (an sdmc:/ or ums path), shown as name:
 * A changes a line, or the value of an .ini setting, through the keyboard; Y
 * adds and removes lines. Leaving asks whether to save what changed. */
void launcher_text_edit( struct ui *ui, const char *path, const char *name );

/* "Change with AI" in the editor's line menu (ai_edit.c): the service, the key
 * and the model, from the launcher's settings, and how to ask for a key that
 * is not set yet and keep it (key gets it; 0 when the user gave none). Set
 * before the editor is opened; a NULL key without ask_key leaves it out. */
struct launcher_text_edit_ai
{
    const char *url, *key, *model;
    int (*ask_key)( void *data, char *key, size_t size );
    void *data;
};
void launcher_text_edit_set_ai( const struct launcher_text_edit_ai *ai );

#endif
