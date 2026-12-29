/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later. */
/*
 * What stat said about paths on the SD card, and that a path is not there.
 * libnx answers a stat with up to five requests to the FS service (the entry
 * type, opening the file, its size, closing it, its times), all on the system
 * core. Wine looks a path up one directory at a time, and F.E.A.R. asks for
 * PunkBuster's pb/pbcl.dll and pb/pbclnew.dll, which are not there, many times
 * a second for as long as it runs: 340 stats a second, half the system core.
 *
 * A path that is not there still cost a request the first time, so a directory
 * a program asks for several such names in is listed once (sd_dir_*).
 *
 * Every change to the card goes through the same device (sd_cache.c), which
 * forgets a path when it is created, written, truncated or deleted, and
 * everything when a path is renamed or a directory removed, as the paths under
 * it change too.
 *
 * Pure logic, so tests/sd_stat_cache.c can drive it on the host.
 */
#ifndef WINE_NX_SD_STAT_CACHE_H
#define WINE_NX_SD_STAT_CACHE_H

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "sd_read_cache.h"  /* sd_cache_same_path */

#define SD_STAT_SLOTS 512
#define SD_STAT_WAYS  4      /* slots a path may take, from its hash on */

/* The names in a directory, for the many a program asks for that are not
 * there: a mod's file beside each of a game's own, a loose file before the one
 * in an archive. Mewgenics asked for 1,602 of them in one pause, each a request
 * of its own, while one brings SD_DIR_BATCH names of a listing. A directory is
 * listed when the names that were not there cost as much as that: SD_DIR_BATCH
 * are read at most for each of them, and one that has more is tried again after
 * twice as many. So a program waits for a listing no longer than it did for its
 * own questions, however large the directory is.
 *
 * Of a name its hash is kept, with ASCII case folded as the card compares them.
 * One whose hash is there asks the card, and so does one the card may find by a
 * rule of its own: with other letters, ending in a dot or a space, or the short
 * name of a longer one (LONGNA~1.TXT). */
#define SD_DIR_SLOTS     16
#define SD_DIR_AFTER     3      /* names not there before their directory is listed */
#define SD_DIR_BATCH     32     /* names libnx reads with one request */
#define SD_DIR_NAMES_MAX 4096   /* and the most that are kept of one: 16 KB */
#define SD_DIR_PATH_MAX  512

struct sd_stat_entry
{
    char *path;              /* NULL for a free slot */
    unsigned int hash;
    int error;               /* 0, or ENOENT for a path that is not there */
    unsigned int used;       /* when it was last asked for */
    struct stat st;
};

struct sd_dir
{
    char *path;              /* NULL for a free slot */
    unsigned int hash;       /* sd_stat_hash of it */
    unsigned int missed;     /* names in it the card said are not there, */
    unsigned int list_at;    /* and how many are worth listing it, or were when that began */
    unsigned int listing;    /* the one under way, 0 for none */
    unsigned int *names;     /* hashes of the names in it, in order; NULL while it is not listed */
    unsigned int count;
    unsigned int used;       /* when it was last of use */
};

struct sd_stat_cache
{
    struct sd_stat_entry slots[SD_STAT_SLOTS];
    unsigned int clock;
    unsigned int hits, misses;
    struct sd_dir dirs[SD_DIR_SLOTS];
    unsigned int listings;   /* begun so far: each has a number of its own */
    unsigned int dir_hits;   /* names a listing said are not there */
};

/* The hash of a path as sd_cache_same_path compares it: without the device,
 * repeated or trailing slashes, and case. */
static inline unsigned int sd_stat_hash( const char *path )
{
    unsigned int hash = 2166136261u;

    if (!strncmp( path, "sdmc:", 5 )) path += 5;
    for (;;)
    {
        char c;

        while (path[0] == '/' && (path[1] == '/' || !path[1])) path++;
        if (!(c = *path++)) return hash;
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
        hash = (hash ^ (unsigned char)c) * 16777619u;
    }
}

/* Only whole paths: a relative one means something else in another directory. */
static inline int sd_stat_cacheable( const char *path )
{
    return path[0] == '/' || !strncmp( path, "sdmc:/", 6 );
}

/* A name the card's file system cannot hold, so the path is not there. Wine
 * looks for a reparse point as the name with '?' after it (file.c) every time
 * a file is missing, and the card answers that with an error of its own that
 * says nothing about whether the path exists, so it would be asked every time. */
static inline int sd_stat_impossible( const char *path )
{
    if (!strncmp( path, "sdmc:", 5 )) path += 5;
    return strpbrk( path, "?*<>|\"\\:" ) != NULL;
}

static inline struct sd_stat_entry *sd_stat_find( struct sd_stat_cache *cache, const char *path, unsigned int hash )
{
    unsigned int i;

    for (i = 0; i < SD_STAT_WAYS; i++)
    {
        struct sd_stat_entry *entry = &cache->slots[(hash + i) % SD_STAT_SLOTS];

        if (entry->path && entry->hash == hash && sd_cache_same_path( entry->path, path )) return entry;
    }
    return NULL;
}

/* The hash of the name that starts at name, up to the next slash, or 0 for one
 * the card may find by a rule of its own. */
static inline unsigned int sd_dir_name_hash( const char *name )
{
    unsigned int hash = 2166136261u;
    char c, last = 0;

    for (; (c = *name) && c != '/'; last = c, name++)
    {
        if ((unsigned char)c >= 0x80 || c == '~') return 0;
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
        hash = (hash ^ (unsigned char)c) * 16777619u;
    }
    if (last == '.' || last == ' ') return 0;
    return hash ? hash : 1;
}

static inline struct sd_dir *sd_dir_find( struct sd_stat_cache *cache, const char *path, unsigned int hash )
{
    unsigned int i;

    for (i = 0; i < SD_DIR_SLOTS; i++)
        if (cache->dirs[i].path && cache->dirs[i].hash == hash && sd_cache_same_path( cache->dirs[i].path, path ))
            return &cache->dirs[i];
    return NULL;
}

/* Where the hash is in a listing, or belongs. */
static inline unsigned int sd_dir_place( const struct sd_dir *dir, unsigned int hash )
{
    unsigned int low = 0, high = dir->count;

    while (low < high)
    {
        unsigned int mid = low + (high - low) / 2;

        if (dir->names[mid] < hash) low = mid + 1;
        else high = mid;
    }
    return low;
}

/* Whether path is not there because a directory above it is not, as the card
 * said, or was listed without the name that follows. Doom 3 looks for a loose
 * file beside its archives before it reads one out of them, thousands under
 * base/textures, which it does not have; Wine asks for each whole path before
 * it looks for the missing directory, and every one went to the card. A name
 * comes to be only through this device, which forgets the path it makes (or
 * everything, for a rename) and adds it to its directory's (sd_dir_made). */
static inline int sd_stat_missing( struct sd_stat_cache *cache, const char *path )
{
    char parent[SD_DIR_PATH_MAX];
    size_t len = strlen( path ), i = 0;

    if (len >= sizeof(parent)) return 0;
    if (!strncmp( path, "sdmc:", 5 )) i = 5;
    while (path[i] == '/') i++;  /* the root is there */
    for (; i < len; i++)
    {
        struct sd_stat_entry *entry;
        unsigned int hash, name, at;
        struct sd_dir *dir;

        /* Each directory a slash ends that a name follows. */
        if (path[i] != '/' || path[i + 1] == '/' || !path[i + 1]) continue;
        memcpy( parent, path, i );
        parent[i] = 0;
        hash = sd_stat_hash( parent );
        if ((entry = sd_stat_find( cache, parent, hash )) && entry->error == ENOENT)
        {
            entry->used = ++cache->clock;
            return 1;
        }
        if (!(dir = sd_dir_find( cache, parent, hash )) || !dir->names || !(name = sd_dir_name_hash( path + i + 1 )))
            continue;
        if ((at = sd_dir_place( dir, name )) < dir->count && dir->names[at] == name) continue;
        dir->used = ++cache->clock;
        cache->dir_hits++;
        return 1;
    }
    return 0;
}

/* 1 with what stat said, in *st or *error; 0 when the card has to be asked. */
static inline int sd_stat_lookup( struct sd_stat_cache *cache, const char *path, struct stat *st, int *error )
{
    struct sd_stat_entry *entry;

    if (sd_stat_impossible( path ))
    {
        cache->hits++;
        *error = ENOENT;
        return 1;
    }
    if (!sd_stat_cacheable( path ) || !(entry = sd_stat_find( cache, path, sd_stat_hash( path ) )))
    {
        if (sd_stat_cacheable( path ) && sd_stat_missing( cache, path ))
        {
            cache->hits++;
            *error = ENOENT;
            return 1;
        }
        cache->misses++;
        return 0;
    }
    entry->used = ++cache->clock;
    cache->hits++;
    *error = entry->error;
    if (!entry->error) *st = entry->st;
    return 1;
}

/* Keeps what the card said: a stat that worked, or a path that is not there.
 * Any other failure is asked again. */
static inline void sd_stat_store( struct sd_stat_cache *cache, const char *path, const struct stat *st, int error )
{
    struct sd_stat_entry *entry, *oldest = NULL;
    unsigned int hash, i;
    char *copy;

    if (!sd_stat_cacheable( path ) || (error && error != ENOENT)) return;
    hash = sd_stat_hash( path );
    if (!(entry = sd_stat_find( cache, path, hash )))
    {
        for (i = 0; i < SD_STAT_WAYS; i++)
        {
            struct sd_stat_entry *slot = &cache->slots[(hash + i) % SD_STAT_SLOTS];

            if (!slot->path) { oldest = slot; break; }
            if (!oldest || slot->used < oldest->used) oldest = slot;
        }
        if (!(copy = strdup( path ))) return;
        entry = oldest;
        free( entry->path );
        entry->path = copy;
        entry->hash = hash;
    }
    entry->error = error;
    if (!error) entry->st = *st;
    else memset( &entry->st, 0, sizeof(entry->st) );
    entry->used = ++cache->clock;
}

static inline void sd_stat_forget( struct sd_stat_cache *cache, const char *path )
{
    struct sd_stat_entry *entry;

    if (!path || !sd_stat_cacheable( path )) return;
    if (!(entry = sd_stat_find( cache, path, sd_stat_hash( path ) ))) return;
    free( entry->path );
    entry->path = NULL;
}

static inline void sd_dir_free( struct sd_dir *dir )
{
    free( dir->path );
    free( dir->names );
    memset( dir, 0, sizeof(*dir) );
}

static inline void sd_stat_forget_all( struct sd_stat_cache *cache )
{
    unsigned int i;

    for (i = 0; i < SD_STAT_SLOTS; i++)
    {
        free( cache->slots[i].path );
        cache->slots[i].path = NULL;
    }
    for (i = 0; i < SD_DIR_SLOTS; i++) sd_dir_free( &cache->dirs[i] );
}

/* The directory of path into parent, SD_DIR_PATH_MAX bytes. 0 for one that is
 * not listed: of a relative path, the root, or one that can be written in
 * other ways too. */
static inline int sd_dir_of( const char *path, char *parent )
{
    size_t root = strncmp( path, "sdmc:", 5 ) ? 0 : 5, len = strlen( path );

    if (!sd_stat_cacheable( path ) || strstr( path, "/./" ) || strstr( path, "/../" )) return 0;
    while (len > root && path[len - 1] == '/') len--;
    while (len > root && path[len - 1] != '/') len--;
    while (len > root && path[len - 1] == '/') len--;
    if (len == root || len >= SD_DIR_PATH_MAX) return 0;
    memcpy( parent, path, len );
    parent[len] = 0;
    return 1;
}

/* The card said path is not there. Returns the number of a listing to make of
 * its directory, which is then in parent, and how many names it is worth, or 0
 * for none now. sd_dir_listed is to be told how it went. */
static inline unsigned int sd_dir_missed( struct sd_stat_cache *cache, const char *path, char *parent,
                                          unsigned int *most )
{
    struct sd_dir *dir;
    unsigned int i, hash;
    char *copy;

    if (!sd_dir_of( path, parent )) return 0;
    hash = sd_stat_hash( parent );
    if (!(dir = sd_dir_find( cache, parent, hash )))
    {
        for (i = 0; i < SD_DIR_SLOTS; i++)
        {
            struct sd_dir *slot = &cache->dirs[i];

            if (!slot->path) { dir = slot; break; }
            if (!dir || slot->used < dir->used) dir = slot;
        }
        if (!(copy = strdup( parent ))) return 0;
        sd_dir_free( dir );
        dir->path = copy;
        dir->hash = hash;
        dir->list_at = SD_DIR_AFTER;
    }
    dir->used = ++cache->clock;
    if (dir->names || ++dir->missed < dir->list_at || dir->listing) return 0;
    dir->list_at = dir->missed;
    *most = dir->missed < SD_DIR_NAMES_MAX / SD_DIR_BATCH ? dir->missed * SD_DIR_BATCH : SD_DIR_NAMES_MAX;
    if (!(dir->listing = ++cache->listings)) dir->listing = ++cache->listings;
    return dir->listing;
}

static inline int sd_dir_order( const void *a, const void *b )
{
    unsigned int x = *(const unsigned int *)a, y = *(const unsigned int *)b;

    return x < y ? -1 : x > y;
}

/* A listing ended with the hashes of count names, none for a directory that is
 * not there or is a file; or without them (NULL), as there were more than it
 * was worth, or the card failed. names are from malloc, and the cache's from
 * here on. Nothing is kept when something was made in the directory meanwhile,
 * or it was forgotten. */
static inline void sd_dir_listed( struct sd_stat_cache *cache, const char *parent, unsigned int listing,
                                  unsigned int *names, unsigned int count )
{
    struct sd_dir *dir = sd_dir_find( cache, parent, sd_stat_hash( parent ) );

    if (!dir || dir->listing != listing)
    {
        free( names );
        return;
    }
    dir->listing = 0;
    if (names)
    {
        qsort( names, count, sizeof(*names), sd_dir_order );
        dir->names = names;
        dir->count = count;
    }
    /* After twice as many, or never when as many names as are ever kept were
     * not all of them. */
    else dir->list_at = dir->list_at < SD_DIR_NAMES_MAX / SD_DIR_BATCH ? dir->list_at * 2 : ~0u;
}

/* What is known of the names in path is no longer: the program lists it
 * itself, as the launcher does, and something else may have put files there
 * since, as over the network. */
static inline void sd_dir_forget( struct sd_stat_cache *cache, const char *path )
{
    struct sd_dir *dir = sd_dir_find( cache, path, sd_stat_hash( path ) );

    if (dir) sd_dir_free( dir );
}

/* Something was made at path, a directory perhaps. */
static inline void sd_dir_made( struct sd_stat_cache *cache, const char *path )
{
    const char *name = path + strlen( path );
    char parent[SD_DIR_PATH_MAX];
    unsigned int hash, at, *grown;
    struct sd_dir *dir;

    sd_dir_forget( cache, path );
    if (!sd_dir_of( path, parent ) || !(dir = sd_dir_find( cache, parent, sd_stat_hash( parent ) ))) return;
    dir->listing = 0;  /* one under way may have passed the place */
    if (!dir->names) return;
    while (name[-1] == '/') name--;
    while (name[-1] != '/') name--;
    if (!(hash = sd_dir_name_hash( name ))) return;  /* the card is asked for it anyway */
    if ((at = sd_dir_place( dir, hash )) < dir->count && dir->names[at] == hash) return;
    if (dir->count >= SD_DIR_NAMES_MAX || !(grown = realloc( dir->names, (dir->count + 1) * sizeof(*grown) )))
    {
        sd_dir_free( dir );
        return;
    }
    dir->names = grown;
    memmove( grown + at + 1, grown + at, (dir->count++ - at) * sizeof(*grown) );
    grown[at] = hash;
}

#endif
