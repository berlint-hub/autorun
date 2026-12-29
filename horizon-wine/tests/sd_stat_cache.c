/* Host test for the SD card stat cache (source/sd_stat_cache.h). */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../source/sd_stat_cache.h"

static struct stat file_of_size( long long size )
{
    struct stat st;

    memset( &st, 0, sizeof(st) );
    st.st_mode = S_IFREG;
    st.st_size = (off_t)size;
    return st;
}

/* F.E.A.R. asking for PunkBuster, the way Wine looks it up. */
static void test_missing_files_asked_again(void)
{
    static struct sd_stat_cache cache;
    static const char *const lookup[] =
    {
        "sdmc:/switch/wine/drive_c/users",
        "sdmc:/switch/wine/drive_c/users/Public",
        "sdmc:/switch/wine/drive_c/users/Public/Documents",
        "sdmc:/switch/wine/drive_c/users/Public/Documents/Monolith Productions",
        "sdmc:/switch/wine/drive_c/users/Public/Documents/Monolith Productions/FEAR",
        "sdmc:/switch/wine/drive_c/users/Public/Documents/Monolith Productions/FEAR/pb",
        "sdmc:/switch/wine/drive_c/users/Public/Documents/Monolith Productions/FEAR/pb/pbcl.dll",
        "sdmc:/switch/wine/drive_c/users/Public/Documents/Monolith Productions/FEAR/pb/pbclnew.dll",
    };
    unsigned int round, i, asked = 0;
    struct stat st, dir;
    int error;

    memset( &dir, 0, sizeof(dir) );
    dir.st_mode = S_IFDIR;
    for (round = 0; round < 1000; round++)
    {
        for (i = 0; i < sizeof(lookup) / sizeof(lookup[0]); i++)
        {
            if (sd_stat_lookup( &cache, lookup[i], &st, &error ))
            {
                /* The last two are not there; the rest are directories. */
                assert( i >= 6 ? error == ENOENT : !error && S_ISDIR( st.st_mode ) );
                continue;
            }
            asked++;
            if (i >= 6) sd_stat_store( &cache, lookup[i], NULL, ENOENT );
            else sd_stat_store( &cache, lookup[i], &dir, 0 );
        }
    }
    assert( asked == sizeof(lookup) / sizeof(lookup[0]) );
    printf( "PunkBuster lookups: the card asked %u times instead of %u\n", asked,
            1000 * (unsigned int)(sizeof(lookup) / sizeof(lookup[0])) );
    sd_stat_forget_all( &cache );
}

/* The same path however it is written. */
static void test_path_spellings(void)
{
    static struct sd_stat_cache cache;
    struct stat st = file_of_size( 10 ), got;
    int error;

    sd_stat_store( &cache, "sdmc:/switch/wine/Save.SAV", &st, 0 );
    assert( sd_stat_lookup( &cache, "/switch//wine/save.sav", &got, &error ) && !error && got.st_size == 10 );
    assert( sd_stat_lookup( &cache, "sdmc:/SWITCH/wine/save.sav/", &got, &error ) && got.st_size == 10 );
    assert( !sd_stat_lookup( &cache, "sdmc:/switch/wine/save.sa", &got, &error ) );
    /* A relative path is never kept. */
    sd_stat_store( &cache, "wine/save.sav", &st, 0 );
    assert( !sd_stat_lookup( &cache, "wine/save.sav", &got, &error ) );
    sd_stat_forget_all( &cache );
}

/* Creating, writing or deleting a path takes it out; other failures are not kept. */
static void test_forget(void)
{
    static struct sd_stat_cache cache;
    struct stat st = file_of_size( 4 ), got;
    int error;

    sd_stat_store( &cache, "/a/new.sav", NULL, ENOENT );
    sd_stat_store( &cache, "/a/old.sav", &st, 0 );
    sd_stat_forget( &cache, "sdmc:/A/NEW.sav" );
    assert( !sd_stat_lookup( &cache, "/a/new.sav", &got, &error ) );
    assert( sd_stat_lookup( &cache, "/a/old.sav", &got, &error ) );
    sd_stat_forget_all( &cache );
    assert( !sd_stat_lookup( &cache, "/a/old.sav", &got, &error ) );
    sd_stat_store( &cache, "/a/busy", NULL, EIO );
    assert( !sd_stat_lookup( &cache, "/a/busy", &got, &error ) );
    /* A later answer replaces an earlier one. */
    sd_stat_store( &cache, "/a/grow", &st, 0 );
    st.st_size = 8;
    sd_stat_store( &cache, "/a/grow", &st, 0 );
    assert( sd_stat_lookup( &cache, "/a/grow", &got, &error ) && got.st_size == 8 );
    sd_stat_forget_all( &cache );
}

/* More paths than slots: the ones asked for least recently make room, and
 * whatever is kept is what the card said for that path. */
static void test_many_paths(void)
{
    static struct sd_stat_cache cache;
    unsigned int i, kept = 0;
    char path[64];
    struct stat st, got;
    int error;

    for (i = 0; i < 5000; i++)
    {
        snprintf( path, sizeof(path), "/games/file%u", i );
        st = file_of_size( i );
        sd_stat_store( &cache, path, &st, 0 );
        /* One path asked for all the time stays. */
        assert( sd_stat_lookup( &cache, "/games/file0", &got, &error ) && got.st_size == 0 );
    }
    for (i = 0; i < 5000; i++)
    {
        snprintf( path, sizeof(path), "/games/file%u", i );
        if (!sd_stat_lookup( &cache, path, &got, &error )) continue;
        assert( got.st_size == (off_t)i );
        kept++;
    }
    assert( kept > 0 && kept <= SD_STAT_SLOTS );
    sd_stat_forget_all( &cache );
}

/* Wine's reparse point lookup of a missing file, never a question for the card. */
static void test_impossible_names(void)
{
    static struct sd_stat_cache cache;
    struct stat got;
    int error = 0;

    assert( sd_stat_lookup( &cache, "sdmc:/switch/wine/drive_c/FEAR/pb/pbcl.dll?", &got, &error ) && error == ENOENT );
    assert( sd_stat_lookup( &cache, "/a/b*c", &got, &error ) && error == ENOENT );
    assert( !sd_stat_lookup( &cache, "sdmc:/switch/wine/drive_c/FEAR/pb/pbcl.dll", &got, &error ) );
    sd_stat_forget_all( &cache );
}

/* Doom 3's loose files: under a directory the card said is not there, every
 * path is not there, however it is spelled, until that directory is made. */
static void test_missing_parent(void)
{
    static struct sd_stat_cache cache;
    struct stat got, dir = {0};
    int error = 0;

    dir.st_mode = S_IFDIR | 0777;
    sd_stat_store( &cache, "sdmc:/Roms/Doom 3/base", &dir, 0 );
    sd_stat_store( &cache, "sdmc:/Roms/Doom 3/base/textures", NULL, ENOENT );
    assert( sd_stat_lookup( &cache, "sdmc:/Roms/Doom 3/base/textures/object/bluetex4espec.tga", &got, &error ) &&
            error == ENOENT );
    error = 0;
    assert( sd_stat_lookup( &cache, "/roms//DOOM 3/Base/Textures/a.tga", &got, &error ) && error == ENOENT );
    assert( sd_stat_lookup( &cache, "sdmc:/Roms/Doom 3/base/textures/", &got, &error ) && error == ENOENT );
    /* Beside it, or a name it begins, is another path. */
    assert( !sd_stat_lookup( &cache, "sdmc:/Roms/Doom 3/base/texturesX/a.tga", &got, &error ) );
    assert( !sd_stat_lookup( &cache, "sdmc:/Roms/Doom 3/base/pak000.pk4", &got, &error ) );
    assert( sd_stat_lookup( &cache, "sdmc:/Roms/Doom 3/base", &got, &error ) && !error && S_ISDIR( got.st_mode ) );
    /* A file that is there says nothing of what is under it. */
    sd_stat_store( &cache, "/Roms/Doom 3/base/default.cfg", &dir, 0 );
    assert( !sd_stat_lookup( &cache, "/Roms/Doom 3/base/default.cfg/x", &got, &error ) );
    /* Made (mkdir forgets its path): what is under it is asked again. */
    sd_stat_forget( &cache, "sdmc:/Roms/Doom 3/base/textures" );
    assert( !sd_stat_lookup( &cache, "sdmc:/Roms/Doom 3/base/textures/object/bluetex4espec.tga", &got, &error ) );
    /* A missing root says nothing; a path too long to take apart is asked. */
    sd_stat_store( &cache, "sdmc:/", NULL, ENOENT );
    assert( !sd_stat_lookup( &cache, "sdmc:/switch/x", &got, &error ) );
    {
        char path[700];

        sd_stat_store( &cache, "/deep", NULL, ENOENT );
        memset( path, 'a', sizeof(path) - 1 );
        path[sizeof(path) - 1] = 0;
        memcpy( path, "/deep/", 6 );
        assert( !sd_stat_lookup( &cache, path, &got, &error ) );
        path[100] = 0;
        assert( sd_stat_lookup( &cache, path, &got, &error ) && error == ENOENT );
    }
    sd_stat_forget_all( &cache );
}

/***********************************************************************
 * Directories listed for the names in them that are not there
 */

static int asks_card( struct sd_stat_cache *cache, const char *path )
{
    struct stat got;
    int error = 0;

    if (!sd_stat_lookup( cache, path, &got, &error )) return 1;
    assert( error == ENOENT );
    return 0;
}

/* What sd_cache.c does when the card says path is not there. Returns how many
 * names a listing may read, 0 for none, with its number in *listing. */
static unsigned int missed( struct sd_stat_cache *cache, const char *path, char *parent, unsigned int *listing )
{
    unsigned int most = 0;

    assert( asks_card( cache, path ) );
    sd_stat_store( cache, path, NULL, ENOENT );
    *listing = sd_dir_missed( cache, path, parent, &most );
    assert( !*listing == !most );
    return most;
}

static unsigned int *hashes( const char *const *names, unsigned int count )
{
    unsigned int *ret = malloc( (count + 1) * sizeof(*ret) ), i;

    for (i = 0; i < count; i++) assert( (ret[i] = sd_dir_name_hash( names[i] )) );
    return ret;
}

static const char *const mod_files[] = { "abilities.gon", "Items.gon", "cat.png", "readme", "data" };

/* Has the names above listed in dir. */
static void list( struct sd_stat_cache *cache, const char *dir )
{
    static unsigned int name;  /* one that was not asked for before */
    char path[128], parent[SD_DIR_PATH_MAX];
    unsigned int i, listing = 0, most = 0;

    for (i = 0; i < SD_DIR_AFTER; i++)
    {
        assert( !listing );
        snprintf( path, sizeof(path), "%s/first%u.x", dir, name++ );
        most = missed( cache, path, parent, &listing );
    }
    assert( listing && most == SD_DIR_AFTER * SD_DIR_BATCH && sd_cache_same_path( parent, dir ) );
    sd_dir_listed( cache, parent, listing, hashes( mod_files, 5 ), 5 );
}

/* Mewgenics: a name that is not in the listing is not asked for, one that is
 * there is, and so is one the card may find by a rule of its own. */
static void test_listing(void)
{
    static struct sd_stat_cache cache;
    static const char *const not_there[] =
    {
        "/Mew/abilities.gon.patch", "sdmc:/mew/items", "/mew//items.gon2", "/mew/ready", "/MEW/data2/x.gon", "/mew/.gon",
        "/mew/cat.pngs/", "/mew/readme.txt",
    };
    static const char *const asked[] =
    {
        "/mew/abilities.gon", "/mew/ITEMS.GON", "sdmc:/mew/readme", "/mew/data", "/mew/data/x.gon", "/mew/data/", "/mew",
        "/mewx/items", "/mew/items.", "/mew/items ", "/mew/ITEMS~1.GON", "/mew/\xc3\xa9.gon", "/mew/a./b", "/other/items.gon.patch",
        "mew/abilities.gon.patch", "/mew/../mew/items.gon", "/mew/..",
    };
    unsigned int i, before;

    list( &cache, "/mew" );
    for (i = 0; i < sizeof(not_there) / sizeof(not_there[0]); i++)
    {
        before = cache.dir_hits;
        assert( !asks_card( &cache, not_there[i] ) && cache.dir_hits == before + 1 );
    }
    before = cache.dir_hits;
    for (i = 0; i < sizeof(asked) / sizeof(asked[0]); i++) assert( asks_card( &cache, asked[i] ) );
    assert( cache.dir_hits == before );
    /* What stat said of a path itself goes before it. */
    {
        struct stat st = file_of_size( 7 ), got;
        int error;

        sd_stat_store( &cache, "/mew/odd.gon", &st, 0 );
        assert( sd_stat_lookup( &cache, "/mew/odd.gon", &got, &error ) && !error && got.st_size == 7 );
    }
    sd_stat_forget_all( &cache );
    assert( asks_card( &cache, "/Mew/abilities.gon.patch" ) );
    sd_stat_forget_all( &cache );
}

/* What is made is there from then on, and what is deleted is asked for. */
static void test_made(void)
{
    static struct sd_stat_cache cache;
    char parent[SD_DIR_PATH_MAX], path[64];
    unsigned int i, listing;

    list( &cache, "/mew" );
    assert( !asks_card( &cache, "/mew/new.gon" ) && !asks_card( &cache, "/mew/other.gon" ) );
    sd_dir_made( &cache, "sdmc:/Mew//New.gon" );
    assert( asks_card( &cache, "/mew/new.gon" ) && !asks_card( &cache, "/mew/other.gon" ) );
    sd_dir_made( &cache, "/mew/new.gon" );  /* again */
    assert( cache.dirs[0].count == 6 );
    sd_dir_made( &cache, "/mew/folder/" );
    assert( asks_card( &cache, "/mew/folder" ) && asks_card( &cache, "/mew/folder/x" ) && cache.dirs[0].count == 7 );
    /* One the listing does not say anything about, in a folder that is not
     * listed, or at the root. */
    sd_dir_made( &cache, "/mew/tail." );
    sd_dir_made( &cache, "/elsewhere/new.gon" );
    sd_dir_made( &cache, "/new.gon" );
    sd_dir_made( &cache, "/" );
    sd_dir_made( &cache, "new.gon" );
    assert( cache.dirs[0].count == 7 && !cache.dirs[1].path );
    for (i = 0; i < 500; i++)
    {
        snprintf( path, sizeof(path), "/mew/save%u.sav", i * 7919 % 500 );
        assert( !asks_card( &cache, path ) );
        sd_dir_made( &cache, path );
        assert( asks_card( &cache, path ) );
    }
    for (i = 1; i < cache.dirs[0].count; i++) assert( cache.dirs[0].names[i - 1] < cache.dirs[0].names[i] );
    assert( cache.dirs[0].count == 507 && asks_card( &cache, "/mew/ITEMS.gon" ) && !asks_card( &cache, "/mew/items2.gon" ) );

    /* The folder itself is made again, or listed by the program. */
    sd_dir_made( &cache, "/mew/" );
    assert( asks_card( &cache, "/mew/other.gon" ) && !cache.dirs[0].path );
    list( &cache, "/mew" );
    sd_dir_forget( &cache, "sdmc:/MEW/" );
    assert( asks_card( &cache, "/mew/other.gon" ) );

    /* Something is made while the card lists the folder: that listing is not
     * kept, the next one is. */
    for (i = 0; i < SD_DIR_AFTER; i++)
    {
        snprintf( path, sizeof(path), "/two/a%u", i );
        missed( &cache, path, parent, &listing );
    }
    assert( listing );
    sd_dir_made( &cache, "/two/made" );
    sd_dir_listed( &cache, "/two", listing, hashes( mod_files, 5 ), 5 );
    assert( asks_card( &cache, "/two/made" ) && asks_card( &cache, "/two/x" ) );
    i = listing;
    assert( missed( &cache, "/two/b", parent, &listing ) == (SD_DIR_AFTER + 1) * SD_DIR_BATCH && listing != i );
    /* An old one that ends late says nothing. */
    sd_dir_listed( &cache, "/two", i, hashes( mod_files, 5 ), 5 );
    assert( asks_card( &cache, "/two/x" ) );
    /* It was not all of them: after twice as many. */
    sd_dir_listed( &cache, "/two", listing, NULL, 0 );
    for (i = 0; i < SD_DIR_AFTER; i++)
    {
        snprintf( path, sizeof(path), "/two/c%u", i );
        assert( !missed( &cache, path, parent, &listing ) );
    }
    assert( missed( &cache, "/two/d", parent, &listing ) == (SD_DIR_AFTER + 1) * 2 * SD_DIR_BATCH );
    sd_dir_listed( &cache, "/two", listing, hashes( mod_files, 5 ), 5 );
    assert( !asks_card( &cache, "/two/x" ) );
    sd_stat_forget_all( &cache );

    /* Everything is forgotten meanwhile, for a rename. */
    for (i = 0; i < SD_DIR_AFTER; i++)
    {
        snprintf( path, sizeof(path), "/two/a%u", i );
        missed( &cache, path, parent, &listing );
    }
    sd_stat_forget_all( &cache );
    sd_dir_listed( &cache, "/two", listing, hashes( mod_files, 5 ), 5 );
    assert( asks_card( &cache, "/two/x" ) && !cache.dirs[0].path );
    sd_stat_forget_all( &cache );
}

/* How often and how far a folder is listed: never for more names than the
 * questions about it cost, and no more once it has more than are kept. */
static void test_large(void)
{
    static struct sd_stat_cache cache;
    unsigned int i, listing, most, read = 0, times = 0, last = 0;
    char parent[SD_DIR_PATH_MAX], path[64];

    for (i = 1; i <= 5000; i++)
    {
        snprintf( path, sizeof(path), "/huge/name%u", i );
        if (!(most = missed( &cache, path, parent, &listing ))) continue;
        assert( most <= i * SD_DIR_BATCH && most <= SD_DIR_NAMES_MAX && most > last );
        /* Questions other threads ask while it is listed start no other, and
         * do not count as if they had been worth it. */
        if (times == 1)
        {
            unsigned int other, j;

            for (j = 0; j < 300; j++)
            {
                snprintf( path, sizeof(path), "/huge/other%u", j );
                assert( !missed( &cache, path, parent, &other ) );
            }
            most += 300 * SD_DIR_BATCH;
        }
        read += most;
        last = most;
        times++;
        sd_dir_listed( &cache, "/huge", listing, NULL, 0 );
        if (times == 2) break;
    }
    assert( i == SD_DIR_AFTER * 2 && cache.dirs[0].list_at == SD_DIR_AFTER * 4 );
    sd_stat_forget_all( &cache );

    for (last = read = times = 0, i = 1; i <= 5000; i++)
    {
        snprintf( path, sizeof(path), "/huge/name%u", i );
        if (!(most = missed( &cache, path, parent, &listing ))) continue;
        assert( most <= i * SD_DIR_BATCH && most <= SD_DIR_NAMES_MAX && most > last );
        read += most;
        last = most;
        times++;
        sd_dir_listed( &cache, "/huge", listing, NULL, 0 );
        assert( read <= i * 2 * SD_DIR_BATCH );
    }
    assert( last == SD_DIR_NAMES_MAX && times == 7 );
    /* One that keeps growing is let go of. */
    sd_stat_forget_all( &cache );
    list( &cache, "/grows" );
    for (i = 0; i < SD_DIR_NAMES_MAX; i++)
    {
        snprintf( path, sizeof(path), "/grows/name%u", i );
        sd_dir_made( &cache, path );
        assert( asks_card( &cache, path ) );
    }
    assert( !cache.dirs[0].names && asks_card( &cache, "/grows/none" ) );
    sd_stat_forget_all( &cache );
}

/* A folder that is not there, or a path in a file: nothing is in it, and that
 * says nothing of the path itself. */
static void test_nothing_in_it(void)
{
    static struct sd_stat_cache cache;
    char parent[SD_DIR_PATH_MAX];
    unsigned int listing;

    missed( &cache, "/a/config.txt/x", parent, &listing );
    missed( &cache, "/a/config.txt/y", parent, &listing );
    assert( missed( &cache, "/a/config.txt/z", parent, &listing ) );
    sd_dir_listed( &cache, parent, listing, malloc( 4 ), 0 );
    assert( !asks_card( &cache, "/a/config.txt/w" ) && !asks_card( &cache, "/a/config.txt/w/v" ) );
    assert( asks_card( &cache, "/a/config.txt" ) && asks_card( &cache, "/a/config.txt/" ) );
    sd_dir_made( &cache, "/a/config.txt" );
    assert( asks_card( &cache, "/a/config.txt/w" ) );
    sd_stat_forget_all( &cache );
}

/* More folders than there is room for: the ones of use least recently go. */
static void test_many_folders(void)
{
    static struct sd_stat_cache cache;
    unsigned int i;
    char dir[64];

    list( &cache, "/often" );
    for (i = 0; i < 100; i++)
    {
        snprintf( dir, sizeof(dir), "/folder%u", i );
        list( &cache, dir );
        assert( !asks_card( &cache, "/often/none" ) );
    }
    assert( asks_card( &cache, "/folder0/none" ) && !asks_card( &cache, "/folder99/none" ) );
    assert( !asks_card( &cache, "/folder85/none" ) && asks_card( &cache, "/folder84/none" ) );
    sd_stat_forget_all( &cache );
}

/* Which directory a path is in. */
static void test_directory_of(void)
{
    static const struct { const char *path, *dir; } paths[] =
    {
        { "/a/b/c.txt", "/a/b" }, { "sdmc:/a//b//c.txt//", "sdmc:/a//b" }, { "/a/b/", "/a" }, { "/a", NULL }, { "/", NULL },
        { "sdmc:/a", NULL }, { "a/b/c", NULL }, { "/a/./b", NULL }, { "/a/../b/c", NULL }, { "/a/b./c", "/a/b." },
    };
    char dir[SD_DIR_PATH_MAX], *deep;
    unsigned int i;

    for (i = 0; i < sizeof(paths) / sizeof(paths[0]); i++)
    {
        assert( sd_dir_of( paths[i].path, dir ) == !!paths[i].dir );
        assert( !paths[i].dir || !strcmp( dir, paths[i].dir ) );
    }
    deep = malloc( 2000 );
    memset( deep, 'a', 1999 );
    deep[0] = '/';
    deep[1999] = 0;
    deep[SD_DIR_PATH_MAX - 1] = '/';
    assert( sd_dir_of( deep, dir ) && strlen( dir ) == SD_DIR_PATH_MAX - 1 );
    deep[SD_DIR_PATH_MAX - 1] = 'a';
    deep[SD_DIR_PATH_MAX] = '/';
    assert( !sd_dir_of( deep, dir ) );
    free( deep );
}

int main(void)
{
    test_directory_of();
    test_listing();
    test_made();
    test_large();
    test_nothing_in_it();
    test_many_folders();
    test_impossible_names();
    test_missing_parent();
    test_missing_files_asked_again();
    test_path_spellings();
    test_forget();
    test_many_paths();
    printf( "sd_stat_cache: all tests passed\n" );
    return 0;
}
