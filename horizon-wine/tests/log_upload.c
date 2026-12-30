/* source/log_upload.c on a computer: log_upload FOLDER, against tests/log_server.py. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "log_upload.h"

void wine_nx_runtime_trace( const char *message )
{
    assert( !strstr( message, "token-of-the-logs" ) );
    puts( message );
}

static int stop;
static int cancelled( void *data ) { (void)data; return stop; }

static void repos( void )
{
    static const char *const good[][2] =
    {
        { "me/logs", "me/logs" }, { " me/logs \n", "me/logs" }, { "https://github.com/me/logs", "me/logs" },
        { "https://github.com/me/logs.git", "me/logs" }, { "github.com/me/my.logs-1_/", "me/my.logs-1_" },
    };
    static const char *const bad[] = { "", "me", "me/", "/logs", "me/logs/x", "me/lo gs", "me/..", "me/.", "../logs",
                                       "me/logs?x", "http://github.com/me/logs", "me/lo%67s" };
    char out[200], small[7];

    for (size_t i = 0; i < sizeof(good) / sizeof(good[0]); i++)
        assert( log_upload_repo( good[i][0], out, sizeof(out) ) && !strcmp( out, good[i][1] ) );
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) assert( !log_upload_repo( bad[i], out, sizeof(out) ) );
    assert( !log_upload_repo( "me/logs", small, sizeof(small) ) );
}

static void redacted( const char *text, const char *expected )
{
    static const char *const secrets[] = { "", "abc", "a secret one", NULL };
    char *copy = strdup( text );

    log_upload_redact( copy, strlen( copy ), secrets, 4 );
    if (strcmp( copy, expected )) printf( "%s\n%s\n", copy, expected );
    assert( !strcmp( copy, expected ) );
    free( copy );
}

int main( int argc, char **argv )
{
    static const char *const secrets[] = { "sixteen-letters!" };
    struct log_upload up = { "me/logs", "token-of-the-logs", secrets, 1, cancelled, NULL };
    char path[600], message[300], *packed;
    size_t size;

    assert( argc == 2 );
    repos();
    redacted( "abc a secret one, a secret one", "abc ************, ************" );
    redacted( "key=github_pat_11AAAAAAAA0_bbbbbbbb; ghp_short", "key=github_pat_********************; ghp_short" );
    redacted( "sk-or-v1-0123456789abcdef sk-ant-api03-0123456789", "sk-or-******************* sk-ant-****************" );

    for (int i = 0; i < 3; i++)
    {
        static const char *const names[] = { "small.log", "long.log", "solid.log" };

        snprintf( path, sizeof(path), "%s/%s", argv[1], names[i] );
        assert( log_upload_pack( &up, path, &packed, &size ) == LOG_UPLOAD_OK );
        snprintf( path, sizeof(path), "logs/a/%s.gz", names[i] );
        assert( log_upload_put( &up, path, "Logs of a", packed, size, message, sizeof(message) ) == LOG_UPLOAD_OK );
        free( packed );
    }
    snprintf( path, sizeof(path), "%s/none.log", argv[1] );
    assert( log_upload_pack( &up, path, &packed, &size ) == LOG_UPLOAD_NO_FILE && !packed );
    for (int i = 0; i < 4; i++)
    {
        snprintf( path, sizeof(path), "sizes/%d", i );
        assert( log_upload_put( &up, path, "x", "abc", i, message, sizeof(message) ) == LOG_UPLOAD_OK );
    }

    assert( log_upload_check( &up, message, sizeof(message) ) == LOG_UPLOAD_OK );
    up.repo = "me/public"; assert( log_upload_check( &up, message, sizeof(message) ) == LOG_UPLOAD_PUBLIC );
    up.repo = "me/odd"; assert( log_upload_check( &up, message, sizeof(message) ) == LOG_UPLOAD_PUBLIC );
    up.repo = "me/read"; assert( log_upload_check( &up, message, sizeof(message) ) == LOG_UPLOAD_NO_WRITE );
    up.repo = "me/moved"; assert( log_upload_check( &up, message, sizeof(message) ) == LOG_UPLOAD_NOT_FOUND );
    up.repo = "me/none"; assert( log_upload_check( &up, message, sizeof(message) ) == LOG_UPLOAD_NOT_FOUND );
    up.repo = "me/logs";

    assert( log_upload_put( &up, "forbidden/a", "x", "a", 1, message, sizeof(message) ) == LOG_UPLOAD_NO_WRITE );
    assert( log_upload_put( &up, "limit/a", "x", "a", 1, message, sizeof(message) ) == LOG_UPLOAD_LIMIT );
    assert( log_upload_put( &up, "conflict/a", "x", "a", 1, message, sizeof(message) ) == LOG_UPLOAD_OK );
    assert( log_upload_put( &up, "lost/a", "x", "a", 1, message, sizeof(message) ) == LOG_UPLOAD_OK );
    assert( log_upload_put( &up, "sizes/1", "x", "b", 1, message, sizeof(message) ) == LOG_UPLOAD_REFUSED &&
            strstr( message, "sha" ) );
    assert( log_upload_put( &up, "a", "\"", "b", 1, message, sizeof(message) ) == LOG_UPLOAD_REFUSED );
    up.token = "another-token";
    assert( log_upload_check( &up, message, sizeof(message) ) == LOG_UPLOAD_BAD_TOKEN &&
            !strcmp( message, "Bad credentials" ) );
    stop = 1;
    assert( log_upload_put( &up, "b", "x", "b", 1, message, sizeof(message) ) == LOG_UPLOAD_CANCELLED );
    snprintf( path, sizeof(path), "%s/small.log", argv[1] );
    assert( log_upload_pack( &up, path, &packed, &size ) == LOG_UPLOAD_CANCELLED && !packed );
    puts( "log upload: names, keys taken out, long files, GitHub's answers" );
    return 0;
}
