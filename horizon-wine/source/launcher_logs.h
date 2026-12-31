/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 * The logs of a game's last run sent to a private GitHub repository of the
 * user's (launcher_logs.c), where Claude or another helper reads them. */
#ifndef WINE_NX_LAUNCHER_LOGS_H
#define WINE_NX_LAUNCHER_LOGS_H

#include "launcher_ui.h"

struct launcher_logs
{
    const char *root;                /* the runtime's folder */
    const char *program, *title;     /* its .exe, and the name the library shows */
    const char *repo, *token;        /* "log-repo" and "log-token" of launcher.txt */
    const char *const *secrets;      /* the launcher's other keys */
    int secret_count;
};

/* Lists what would go, sends it once the user agrees, and says how it went. */
void launcher_logs_send( struct ui *ui, const struct launcher_logs *logs );

/* The files of the logs folder, to look through and delete. */
void launcher_logs_browse( struct ui *ui, const char *root );

#endif
