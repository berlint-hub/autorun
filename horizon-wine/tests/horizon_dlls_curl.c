/* The DLL downloads' connections (source/horizon_dlls_curl.c) with the engine
 * that uses them (source/horizon_dlls.c), and a libcurl made here: what a
 * handle was last told is what a transfer goes by, as in the real one.
 *
 * - A card brought up from the fork, which has no release: the fork's is
 *   asked for on the first connection, and then the other repository's, whose
 *   size is asked on the same connection. The first transfer is over by then,
 *   and what it was told on the stack must not be told again.
 * - A server that sends the whole file when a part is asked for gave a file
 *   that is not valid, not a card that cannot be written to.
 * - A file that is not the manifest's is told apart from both.
 * - The connections are used from a thread each: what they share must be what
 *   libcurl lets threads share. */
#include "horizon_dlls.h"
#include "horizon_dlls_curl.h"

#include <curl/curl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define CHECK( cond ) do { if (!(cond)) { fprintf( stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond ); exit( 1 ); } } while (0)

/***********************************************************************
 * libcurl, as far as the connections use it
 */

struct handle
{
    char url[512], range[64];
    int nobody, noprogress;
    curl_write_callback write;
    void *write_data;
    curl_xferinfo_callback progress;
    void *progress_data;
    long status;
    curl_off_t length;
};

/* What the internet has. */
static struct served { char url[512]; const char *data; size_t size; int no_ranges; } internet[8];
static unsigned int served_count, shared_connections;

static void serve( const char *url, const char *data, size_t size, int no_ranges )
{
    struct served *s = &internet[served_count++];

    CHECK( served_count <= sizeof(internet) / sizeof(internet[0]) );
    snprintf( s->url, sizeof(s->url), "%s", url );
    s->data = data;
    s->size = size;
    s->no_ranges = no_ranges;
}

CURLcode curl_global_init( long flags ) { (void)flags; return CURLE_OK; }
CURL *curl_easy_init( void ) { return (CURL *)calloc( 1, sizeof(struct handle) ); }
void curl_easy_cleanup( CURL *curl ) { free( curl ); }
const char *curl_easy_strerror( CURLcode code ) { return code ? "failed" : "no error"; }
CURLSH *curl_share_init( void ) { return (CURLSH *)calloc( 1, 1 ); }
CURLSHcode curl_share_cleanup( CURLSH *share ) { free( share ); return CURLSHE_OK; }

CURLSHcode curl_share_setopt( CURLSH *share, CURLSHoption option, ... )
{
    va_list args;

    (void)share;
    va_start( args, option );
    if (option == CURLSHOPT_SHARE && va_arg( args, int ) == CURL_LOCK_DATA_CONNECT) shared_connections++;
    va_end( args );
    return CURLSHE_OK;
}

CURLcode curl_easy_setopt( CURL *curl, CURLoption option, ... )
{
    struct handle *h = (struct handle *)curl;
    const char *text;
    va_list args;

    va_start( args, option );
    switch (option)
    {
    case CURLOPT_URL: snprintf( h->url, sizeof(h->url), "%s", va_arg( args, const char * ) ); break;
    case CURLOPT_RANGE:
        text = va_arg( args, const char * );
        snprintf( h->range, sizeof(h->range), "%s", text ? text : "" );
        break;
    case CURLOPT_NOBODY: h->nobody = va_arg( args, long ) != 0; break;
    case CURLOPT_NOPROGRESS: h->noprogress = va_arg( args, long ) != 0; break;
    case CURLOPT_WRITEFUNCTION: h->write = va_arg( args, curl_write_callback ); break;
    case CURLOPT_WRITEDATA: h->write_data = va_arg( args, void * ); break;
    case CURLOPT_XFERINFOFUNCTION: h->progress = va_arg( args, curl_xferinfo_callback ); break;
    case CURLOPT_XFERINFODATA: h->progress_data = va_arg( args, void * ); break;
    default: break;
    }
    va_end( args );
    return CURLE_OK;
}

CURLcode curl_easy_getinfo( CURL *curl, CURLINFO info, ... )
{
    struct handle *h = (struct handle *)curl;
    va_list args;

    va_start( args, info );
    switch (info)
    {
    case CURLINFO_RESPONSE_CODE: *va_arg( args, long * ) = h->status; break;
    case CURLINFO_CONTENT_LENGTH_DOWNLOAD_T: *va_arg( args, curl_off_t * ) = h->length; break;
    case CURLINFO_EFFECTIVE_URL: *va_arg( args, const char ** ) = h->url; break;
    default: *va_arg( args, double * ) = 0; break;
    }
    va_end( args );
    return CURLE_OK;
}

CURLcode curl_easy_perform( CURL *curl )
{
    struct handle *h = (struct handle *)curl;
    static const char missing[] = "Not Found";
    const struct served *s = NULL;
    const char *data = missing;
    size_t size = sizeof(missing) - 1, done = 0;
    unsigned int i;

    for (i = 0; i < served_count; i++) if (!strcmp( internet[i].url, h->url )) s = &internet[i];
    h->status = s ? 200 : 404;
    if (s) { data = s->data; size = s->size; }
    if (s && h->range[0] && !s->no_ranges)
    {
        unsigned long long first, last;

        CHECK( sscanf( h->range, "%llu-%llu", &first, &last ) == 2 && first <= last && last < size );
        data += first;
        size = (size_t)(last - first + 1);
        h->status = 206;
    }
    h->length = (curl_off_t)size;
    /* Told how it goes as soon as it starts connecting, a HEAD too. */
    if (!h->noprogress && h->progress && h->progress( h->progress_data, 0, 0, 0, 0 )) return CURLE_ABORTED_BY_CALLBACK;
    while (!h->nobody && done < size)
    {
        size_t take = size - done < 1000 ? size - done : 1000;

        if (h->write( (char *)data + done, 1, take, h->write_data ) != take) return CURLE_WRITE_ERROR;
        done += take;
        if (!h->noprogress && h->progress &&
            h->progress( h->progress_data, (curl_off_t)size, (curl_off_t)done, 0, 0 )) return CURLE_ABORTED_BY_CALLBACK;
    }
    return CURLE_OK;
}

/***********************************************************************
 * The tests
 */

#define CONNECTIONS 4

/* 32-bit, and longer than a part: the parts are whole MiB. */
static char release[3 * 1024 * 1024 + 517];

int main( int argc, char **argv )
{
    static const char dll[] = "MZ, a module as the manifest has it", bad[] = "MZ, a module of the same length, no";
    struct horizon_dlls_transport transports[CONNECTIONS] = {{0}};
    struct horizon_dll_manifest remote;
    struct horizon_dlls_plan plan;
    unsigned long long size = 0;
    unsigned char *data = NULL;
    char manifest[1024], hash[65], url[256];
    unsigned int i;
    int length;

    CHECK( argc == 2 );    /* an empty folder that stands for the card */
    for (i = 0; i < sizeof(release); i++) release[i] = (char)(i * 31 + (i >> 8));

    CHECK( horizon_dlls_curl_open( transports, CONNECTIONS ) == CONNECTIONS );
    CHECK( !shared_connections );

    /* The fork has no release; the other repository has one. */
    serve( HORIZON_DLLS_BUNDLE_URL, release, sizeof(release), 0 );
    CHECK( horizon_dlls_download( transports, CONNECTIONS, HORIZON_DLLS_FORK_BUNDLE_URL, &data, &size, NULL, NULL,
                                  NULL ) == HORIZON_DLLS_NOT_FOUND );
    CHECK( !data );
    CHECK( horizon_dlls_download( transports, CONNECTIONS, HORIZON_DLLS_BUNDLE_URL, &data, &size, NULL, NULL,
                                  NULL ) == HORIZON_DLLS_OK );
    CHECK( size == sizeof(release) && !memcmp( data, release, sizeof(release) ) );
    free( data );

    /* The same release from a server that knows no ranges. */
    internet[0].no_ranges = 1;
    CHECK( horizon_dlls_download( transports, CONNECTIONS, HORIZON_DLLS_BUNDLE_URL, &data, &size, NULL, NULL,
                                  NULL ) == HORIZON_DLLS_INVALID );
    CHECK( !data );

    /* One file, which the server has other bytes of, then longer ones, then
     * the manifest's. */
    snprintf( url, sizeof(url), HORIZON_DLLS_FORK_RAW "main/switch/wine/drive_c/windows/syswow64/test.dll" );
    horizon_dlls_sha256( dll, sizeof(dll) - 1, hash );
    length = snprintf( manifest, sizeof(manifest),
                       "{\"schema\":2,\"flavor\":\"arm64x\",\"files\":[{\"name\":\"test.dll\",\"path\":\"drive_c/windows/syswow64\","
                       "\"arch\":\"i386\",\"size\":%u,\"sha256\":\"%s\",\"url\":\"%s\"}]}",
                       (unsigned int)(sizeof(dll) - 1), hash, url );
    CHECK( length > 0 && (size_t)length < sizeof(manifest) );
    CHECK( horizon_dlls_parse( manifest, strlen( manifest ), NULL, 0, &remote ) == HORIZON_DLLS_OK );
    CHECK( horizon_dlls_plan( argv[1], &remote, NULL, 0, NULL, NULL, &plan ) == HORIZON_DLLS_OK && plan.pending == 1 );
    CHECK( sizeof(bad) == sizeof(dll) );
    serve( url, bad, sizeof(bad) - 1, 0 );
    CHECK( horizon_dlls_apply( argv[1], &remote, NULL, transports, CONNECTIONS, NULL, NULL ) == HORIZON_DLLS_HASH );
    internet[1].data = release;
    internet[1].size = 5000;
    CHECK( horizon_dlls_apply( argv[1], &remote, NULL, transports, CONNECTIONS, NULL, NULL ) == HORIZON_DLLS_INVALID );
    internet[1].data = dll;
    internet[1].size = sizeof(dll) - 1;
    CHECK( horizon_dlls_apply( argv[1], &remote, NULL, transports, CONNECTIONS, NULL, NULL ) == HORIZON_DLLS_OK );
    horizon_dlls_free( &remote );
    horizon_dlls_curl_close( transports, CONNECTIONS );
    puts( "horizon-dlls connections: the release of one repository after another without, a server without ranges, "
          "a file that is not the manifest's, nothing shared between threads that may not be" );
    return 0;
}
