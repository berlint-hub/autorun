#ifndef WINE_NX_WINETEST_LOG_UPLOAD_H
#define WINE_NX_WINETEST_LOG_UPLOAD_H

#include <curl/curl.h>
#include <minizip/zip.h>
#include <unistd.h>

#define WINETEST_LOG_MAX (64u * 1024 * 1024)

static int winetest_read_config( const char *root, const char *name, char *out, size_t size )
{
    char path[768];
    FILE *file;
    size_t len;
    if ((size_t)snprintf( path, sizeof(path), "%s/config/%s", root, name ) >= sizeof(path) ||
        !(file = fopen( path, "rb" ))) return 0;
    len = fread( out, 1, size - 1, file );
    int ok = !ferror( file ) && feof( file );
    fclose( file );
    while (len && (out[len - 1] == '\n' || out[len - 1] == '\r')) len--;
    out[len] = 0;
    if (!ok || !len) return 0;
    for (size_t i = 0; i < len; i++)
        if ((unsigned char)out[i] <= 32 || (unsigned char)out[i] >= 127) return 0;
    return 1;
}

/* The runtime writes regular files directly into logs/. Never follow links,
 * include config files, or silently truncate a log. */
static int winetest_pack_logs( zipFile zip, const char *folder )
{
    DIR *dir = opendir( folder );
    struct dirent *entry;
    size_t total = 0;
    unsigned int count = 0;
    int ok = 0;
    if (!dir) return 0;
    while ((entry = readdir( dir )))
    {
        char path[1024], name[512];
        unsigned char data[16384];
        struct stat st;
        FILE *file;
        size_t len;
        if (!strcmp( entry->d_name, "." ) || !strcmp( entry->d_name, ".." )) continue;
        if (strpbrk( entry->d_name, "/\\:" ) ||
            (size_t)snprintf( path, sizeof(path), "%s/%s", folder, entry->d_name ) >= sizeof(path) ||
            lstat( path, &st )) goto done;
        if (!S_ISREG( st.st_mode ) || count >= 4096 ||
            (size_t)snprintf( name, sizeof(name), "logs/%s", entry->d_name ) >= sizeof(name) ||
            !(file = fopen( path, "rb" ))) goto done;
        if (zipOpenNewFileInZip( zip, name, NULL, NULL, 0, NULL, 0, NULL, Z_DEFLATED, Z_DEFAULT_COMPRESSION ) != ZIP_OK)
        { fclose( file ); goto done; }
        int valid = 1;
        while ((len = fread( data, 1, sizeof(data), file )))
        {
            if (len > WINETEST_LOG_MAX - total || zipWriteInFileInZip( zip, data, len ) != ZIP_OK)
            { valid = 0; break; }
            total += len;
        }
        if (ferror( file )) valid = 0;
        fclose( file );
        if (zipCloseFileInZip( zip ) != ZIP_OK || !valid) goto done;
        count++;
    }
    ok = count != 0;
done:
    closedir( dir );
    return ok;
}

static size_t winetest_discard_reply( char *data, size_t size, size_t count, void *opaque )
{
    (void)data;
    (void)opaque;
    return size * count;
}

static const char *winetest_upload_logs( const char *root )
{
    char url[512], key[256], auth[300], folder[768], path[768];
    const char *result = "Could not create the complete log ZIP (64 MiB limit). No logs were sent.";
    struct curl_slist *headers = NULL, *next;
    struct stat st;
    CURL *curl = NULL;
    FILE *file = NULL;
    zipFile zip;
    long response = 0;
    int fd, ok;

    if (!winetest_read_config( root, "log-upload-url.txt", url, sizeof(url) ) ||
        strncmp( url, "https://", 8 ) ||
        !winetest_read_config( root, "log-upload-key.txt", key, sizeof(key) ))
        return "Log upload is not configured. See the Winetest setup guide.";
    if ((size_t)snprintf( folder, sizeof(folder), "%s/logs", root ) >= sizeof(folder) ||
        (size_t)snprintf( path, sizeof(path), "%s/log-upload-XXXXXX", root ) >= sizeof(path) ||
        (fd = mkstemp( path )) < 0) return result;
    close( fd );
    if (!(zip = zipOpen( path, APPEND_STATUS_CREATE ))) goto done;
    ok = winetest_pack_logs( zip, folder );
    if (zipClose( zip, NULL ) != ZIP_OK || !ok || stat( path, &st ) || st.st_size <= 0 ||
        st.st_size > WINETEST_LOG_MAX || !(file = fopen( path, "rb" ))) goto done;
    result = "Upload failed. Your log files are still on the SD card.";
    if (curl_global_init( CURL_GLOBAL_DEFAULT ) != CURLE_OK || !(curl = curl_easy_init() )) goto done;
    snprintf( auth, sizeof(auth), "Authorization: Bearer %s", key );
    if (!(headers = curl_slist_append( NULL, auth )) ||
        !(next = curl_slist_append( headers, "Content-Type: application/zip" ))) goto done;
    headers = next;
    if (curl_easy_setopt( curl, CURLOPT_URL, url ) ||
        curl_easy_setopt( curl, CURLOPT_HTTPHEADER, headers ) ||
        curl_easy_setopt( curl, CURLOPT_UPLOAD, 1L ) ||
        curl_easy_setopt( curl, CURLOPT_READDATA, file ) ||
        curl_easy_setopt( curl, CURLOPT_INFILESIZE_LARGE, (curl_off_t)st.st_size ) ||
        curl_easy_setopt( curl, CURLOPT_WRITEFUNCTION, winetest_discard_reply ) ||
        curl_easy_setopt( curl, CURLOPT_FOLLOWLOCATION, 0L ) ||
        curl_easy_setopt( curl, CURLOPT_SSL_VERIFYPEER, 1L ) ||
        curl_easy_setopt( curl, CURLOPT_SSL_VERIFYHOST, 2L ) ||
        curl_easy_setopt( curl, CURLOPT_CONNECTTIMEOUT, 12L ) ||
        curl_easy_setopt( curl, CURLOPT_TIMEOUT, 180L ) ||
        curl_easy_setopt( curl, CURLOPT_NOSIGNAL, 1L )) goto done;
    if (curl_easy_perform( curl ) == CURLE_OK &&
        curl_easy_getinfo( curl, CURLINFO_RESPONSE_CODE, &response ) == CURLE_OK && response == 201)
        result = "Logs uploaded to the GitHub Winetest inbox.";
done:
    if (curl) curl_easy_cleanup( curl );
    curl_slist_free_all( headers );
    if (file) fclose( file );
    unlink( path );
    return result;
}
#endif
