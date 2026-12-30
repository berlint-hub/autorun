/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 *
 * Files of the console put into a private GitHub repository of the user's own
 * (log_upload.c), for whoever helps with a game to read. Nothing here knows the
 * launcher. */
#ifndef WINE_NX_LOG_UPLOAD_H
#define WINE_NX_LOG_UPLOAD_H

#include <stddef.h>

#ifndef LOG_UPLOAD_API
#define LOG_UPLOAD_API "https://api.github.com"
#define LOG_UPLOAD_PROTOCOLS "https"
#endif

/* Of a longer file, its beginning and its end go. */
#ifndef LOG_UPLOAD_HEAD
#define LOG_UPLOAD_HEAD (8u * 1024u * 1024u)
#define LOG_UPLOAD_TAIL (56u * 1024u * 1024u)
#endif

enum log_upload_result
{
    LOG_UPLOAD_OK,
    LOG_UPLOAD_CANCELLED,
    LOG_UPLOAD_NETWORK,       /* message says what curl said */
    LOG_UPLOAD_BAD_TOKEN,
    LOG_UPLOAD_NOT_FOUND,     /* no such repository, or the token does not reach it */
    LOG_UPLOAD_PUBLIC,        /* anyone could read it */
    LOG_UPLOAD_NO_WRITE,      /* the token may read the repository only */
    LOG_UPLOAD_LIMIT,
    LOG_UPLOAD_REFUSED,       /* message says what GitHub said */
    LOG_UPLOAD_NO_FILE,
    LOG_UPLOAD_NO_MEMORY,
};

struct log_upload
{
    const char *repo, *token;            /* owner/name, as log_upload_repo leaves it */
    const char *const *secrets;          /* what no file may carry out, token apart */
    int secret_count;
    int (*cancelled)( void *data );      /* or NULL; asked now and then */
    void *data;
};

/* owner/name out of what the user gave, which may be the page's address.
 * Returns 0 when it is neither. */
int log_upload_repo( const char *text, char *out, size_t size );

/* Stars over the secrets in text and over anything that looks like a key of
 * GitHub, OpenRouter or Anthropic. */
void log_upload_redact( char *text, size_t size, const char *const *secrets, int count );

/* The file at path without the secrets, compressed by gzip. The caller frees
 * *out. */
enum log_upload_result log_upload_pack( const struct log_upload *up, const char *path, char **out, size_t *size );

/* Whether the repository is there, private, and can be written to. */
enum log_upload_result log_upload_check( const struct log_upload *up, char *message, size_t message_size );

/* A new file of the repository. path: letters, digits and "/._-" only. */
enum log_upload_result log_upload_put( const struct log_upload *up, const char *path, const char *commit,
                                       const void *data, size_t size, char *message, size_t message_size );

#endif
