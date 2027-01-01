/*
 * Host test for what a program's questions about files cost the card
 * (source/sd_cache.c: sd_stat_by_opening, sd_cache_list_dir), over a card in
 * memory (sd_card.h), and that they are answered as the card would.
 */
#define SD_CACHE_TEST_REAL_CLOCK
#include "../source/sd_cache.c"
#include "sd_card.h"

static int ask( const char *path, struct stat *st ) { return devoptab_list[0]->stat_r( _REENT, path, st ); }

/* Whether path is there, by the device. */
static int there( const char *path )
{
    struct stat st;

    if (!ask( path, &st )) return 1;
    assert( _REENT->_errno == ENOENT );
    return 0;
}

/* Whether a handle of path is kept open. */
static int kept( const char *path )
{
    unsigned int i;

    for (i = 0; i < SD_KEPT_HANDLES; i++)
        if (sd_kept[i].path && sd_cache_same_path( sd_kept[i].path, path )) return 1;
    return 0;
}

static void create( const char *path )
{
    open_file( 9, path, O_WRONLY | O_CREAT );
    close_file( 9 );
}

static void put( const char *path, size_t size, unsigned int version )
{
    char *data = malloc( size + 4 );

    fill( (unsigned char *)data, size, version );
    open_file( 9, path, O_WRONLY | O_CREAT | O_TRUNC );
    assert( devoptab_list[0]->write_r( _REENT, &files[9], data, size ) == (ssize_t)size );
    close_file( 9 );
    free( data );
}

/* DiRT, while a race loads: a small file looked up, opened, its size asked
 * for, read whole and closed, one after the other. */
static double small_files( int on )
{
    static const char *const folders[] = { "/dirt/shaderpack", "/dirt/postprocess", "/dirt/cars", "/dirt/tracks" };
    unsigned int i;
    struct stat st;
    char path[64];

    card_add_dir( "/dirt" );
    for (i = 0; i < 4; i++) card_add_dir( folders[i] );
    for (i = 0; i < 1200; i++)
    {
        snprintf( path, sizeof(path), "%s/shader%u.vpo", folders[i / 300], i );
        add_file( path, 20 * KB + i * 37, i );
    }
    start( on );
    for (i = 0; i < 1200; i++)
    {
        size_t size = 20 * KB + i * 37;

        if (i == 1) card_forget_counts();
        snprintf( path, sizeof(path), "sdmc:%s/SHADER%u.vpo", folders[i / 300], i );
        assert( !ask( path, &st ) && st.st_size == (off_t)size );
        open_file( 1, path, O_RDONLY );
        assert( !devoptab_list[0]->fstat_r( _REENT, &files[1], &st ) && st.st_size == (off_t)size );
        assert( read_next( 1, buffer, size ) == (ssize_t)size && is_right( buffer, i, 0, size ) );
        close_file( 1 );
    }
    assert( !card_requests[0][CARD_READ] && !card_refused );  /* nothing to read ahead */
    assert( card_requests[1][CARD_READ] == 1199 );
    return card_all_requests( 1 ) / 1199.0;
}

static void test_small_files(void)
{
    double requests = small_files( 1 );

    printf( "  a small file: %.2f requests\n", requests );
    assert( requests < 5.01 );
    assert( sd_stats_opened == 1199 && sd_stats_opened_used == 1199 );
}

static void test_small_files_off(void)
{
    double requests = small_files( 0 );

    printf( "  a small file, as the program asks: %.2f requests\n", requests );
    assert( requests > 8.98 && !sd_stats_opened );
}

/* Every answer is what libnx's stat says, whatever is at the path and whatever
 * was asked for before it. */
static void test_answers(void)
{
    static const char *const paths[] =
    {
        "/a/file.txt", "/a/FILE.TXT", "sdmc:/a//file.txt", "/a/noending", "/a/dir.d", "/a/dir.d/", "/a/plain", "/a/gone.txt",
        "/a/gone", "/a/dir.d/x.dds", "/a/plain/gone.x", "/none/x.y", "/none/x.z", "/none/x.w", "/none/a/b.c", "/a/dir.d/x.ddsx",
        "/a/gone.txt?", "/a", "/", "/a/.hidden", "/a/end.", "/a/tilde~1.txt", "/a/\xc3\xa9t\xc3\xa9.txt", "/a/empty.dat",
        "/a/file.txt/x", "/a/file.txt/y.z", "/a/file.txt/z", "/a/file.txt/z/", "/a/file.txt/u/v.w", "/a/noending/a", "/a/noending/b",
        "/a/noending/c", "/a/noending/d.e",
    };
    unsigned int i, j, round, count = sizeof(paths) / sizeof(paths[0]);

    card_add_dir( "/a" );
    card_add_dir( "/a/dir.d" );
    card_add_dir( "/a/plain" );
    add_file( "/a/file.txt", 100, 1 );
    add_file( "/a/noending", 200, 1 );
    add_file( "/a/dir.d/x.dds", 300, 1 );
    add_file( "/a/.hidden", 400, 1 );
    add_file( "/a/\xc3\xa9t\xc3\xa9.txt", 500, 1 );
    add_file( "/a/empty.dat", 0, 1 );
    start( 1 );
    for (round = 0; round < 3; round++)
        for (i = 0; i < count; i++)
            for (j = 0; j < count; j++)
            {
                const char *path = paths[round == 2 ? i : j];
                struct stat st, card;
                int ret, error;

                /* Asked of the card anew now and then. */
                if (round == 1)
                {
                    pthread_mutex_lock( &sd_cache_mutex );
                    sd_stat_forget( &sd_stat_cache, path );
                    pthread_mutex_unlock( &sd_cache_mutex );
                }
                memset( &st, 0, sizeof(st) );
                memset( &card, 0, sizeof(card) );
                _REENT->_errno = 0;
                ret = ask( path, &st );
                error = _REENT->_errno;
                _REENT->_errno = 0;
                assert( ret == card_stat( _REENT, path, &card ) && error == _REENT->_errno );
                assert( ret || !memcmp( &st, &card, sizeof(st) ) );
            }
    assert( sd_stats_opened > 10 && sd_stat_cache.dir_hits > 10 && !card_refused );
}

static char names_dir[64];

static void many_files( const char *dir, unsigned int count )
{
    char path[96];
    unsigned int i;

    snprintf( names_dir, sizeof(names_dir), "%s", dir );
    card_add_dir( dir );
    for (i = 0; i < count; i++)
    {
        snprintf( path, sizeof(path), "%s/item%u.gon", dir, i );
        card_add( path, 10 );
    }
}

static int patch_there( unsigned int i )
{
    char path[96];

    snprintf( path, sizeof(path), "%s/item%u.gon.patch", names_dir, i );
    return there( path );
}

/* Mewgenics: a mod's file beside each of the game's, none of which is there. */
static void test_missing(void)
{
    unsigned int i, before;
    char path[96];

    many_files( "/mew", 500 );
    start( 1 );
    for (i = 0; i < 500; i++) assert( !patch_there( i ) );
    printf( "  500 names that are not there, in a folder of 500: %u requests\n", card_all_requests( 1 ) );
    assert( card_all_requests( 1 ) < 80 );
    /* It was listed: nothing more is asked, but for what is there. */
    before = card_all_requests( 1 );
    for (i = 500; i < 3000; i++) assert( !patch_there( i ) );
    assert( card_all_requests( 1 ) == before );
    for (i = 0; i < 500; i++)
    {
        snprintf( path, sizeof(path), "/MEW/Item%u.GON", i );
        assert( there( path ) );
    }
    assert( sd_stat_cache.dirs[0].names && sd_stat_cache.dirs[0].count == 500 );
}

/* A folder too large to keep costs no more than the questions did. */
static void test_huge(void)
{
    unsigned int i, listed = 0;

    many_files( "/huge", 5000 );
    start( 1 );
    for (i = 0; i < 2000; i++)
    {
        assert( !patch_there( i ) );
        assert( card_all_requests( 1 ) < 3.4 * (i + 1) );
        if (i == 200) listed = sd_dirs_listed;
    }
    assert( sd_dirs_listed == listed && listed == 7 );
    printf( "  2000 names that are not there, in a folder of 5000: %u requests\n", card_all_requests( 1 ) );
    assert( card_all_requests( 1 ) < 2400 );
}

/* What is made, deleted or renamed in a folder that was listed is there or
 * not at once. */
static void test_made(void)
{
    unsigned int i;

    many_files( "/m", 20 );
    start( 1 );
    for (i = 0; i < 5; i++) assert( !patch_there( i ) );
    assert( sd_dirs_listed == 1 && sd_stat_cache.dir_hits == 2 );
    assert( !there( "/m/new.txt" ) );
    create( "sdmc:/M/New.txt" );
    assert( there( "/m/new.txt" ) && !there( "/m/other.txt" ) );
    assert( !devoptab_list[0]->unlink_r( _REENT, "/m/new.txt" ) );
    assert( !there( "/m/new.txt" ) );
    assert( !there( "/m/folder/x.txt" ) );
    assert( !devoptab_list[0]->mkdir_r( _REENT, "/m/folder/", 0777 ) );
    assert( there( "/m/folder" ) && !there( "/m/folder/x.txt" ) );
    put( "/m/folder/x.txt", 50, 1 );
    assert( there( "/m/folder/x.txt" ) );
    assert( sd_dirs_listed == 1 );  /* the listing took them all in */
    assert( !devoptab_list[0]->rename_r( _REENT, "/m/folder", "/m/moved" ) );
    assert( there( "/m/moved/x.txt" ) && !there( "/m/folder/x.txt" ) && !there( "/m/folder" ) );
    for (i = 0; i < 5; i++) assert( !patch_there( i ) );
    assert( sd_dirs_listed == 2 );
    assert( !devoptab_list[0]->rename_r( _REENT, "/m/item3.gon", "/m/item3.gon.patch" ) );
    assert( patch_there( 3 ) && !patch_there( 4 ) && !there( "/m/item3.gon" ) );

    /* A folder that is not there: known after three names in it, until it is
     * made. */
    for (i = 0; i < 6; i++)
    {
        char path[64];

        snprintf( path, sizeof(path), "/m/none/deep/x%u.txt", i );
        card_forget_counts();
        assert( !there( path ) );
        assert( i < 3 || !card_all_requests( 1 ) );
    }
    assert( !devoptab_list[0]->mkdir_r( _REENT, "/m/none", 0777 ) );
    assert( !there( "/m/none/deep/x0.txt" ) );
    assert( !devoptab_list[0]->mkdir_r( _REENT, "/m/none/deep", 0777 ) );
    put( "/m/none/deep/x0.txt", 5, 1 );
    assert( there( "/m/none/deep/x0.txt" ) && !there( "/m/none/deep/x1.txt" ) );

    /* A file the card made but did not open is there. */
    for (i = 0; i < 5; i++) assert( !patch_there( i + 10 ) );
    add_file( "/m/late.txt", 3, 1 );
    card_find( "/m/late.txt" )->writers = card_find( "/m/late.txt" )->opens = 1;
    assert( !there( "/m/late.txt" ) );  /* put there by nobody: from the listing */
    assert( !try_open( 1, "/m/late.txt", O_WRONLY | O_CREAT ) );
    card_find( "/m/late.txt" )->writers = card_find( "/m/late.txt" )->opens = 0;
    assert( there( "/m/late.txt" ) );
    card_refused = 0;

    /* The program lists a folder itself: something else may have put files
     * there meanwhile. */
    for (i = 0; i < 5; i++) assert( !patch_there( i + 20 ) );
    card_add( "/m/copied.txt", 5 );
    assert( !there( "/m/copied.exe" ) && !there( "/m/copied.txt" ) );
    {
        struct card_listing listing;
        DIR_ITER dir = { .dirStruct = &listing };

        assert( devoptab_list[0]->diropen_r( _REENT, &dir, "/m/" ) );
        assert( !devoptab_list[0]->dirclose_r( _REENT, &dir ) );
    }
    assert( there( "/m/copied.txt" ) );
}

static unsigned int meanwhile_at;

static void make_one( enum card_kind kind )
{
    if (kind != CARD_LIST || --meanwhile_at) return;
    card_meanwhile = NULL;
    create( "/w/made.txt" );
}

/* A file made while the card lists the folder, at every request of it. */
static void test_made_meanwhile(void)
{
    unsigned int at, i;

    many_files( "/w", 90 );
    start( 1 );
    for (at = 1; at <= 4; at++)
    {
        meanwhile_at = at;
        card_meanwhile = make_one;
        for (i = 0; i < 5; i++) assert( !patch_there( i + at * 5 ) );
        assert( !card_meanwhile && there( "/w/made.txt" ) );
        assert( !devoptab_list[0]->unlink_r( _REENT, "/w/made.txt" ) );
        assert( !there( "/w/made.txt" ) );
        pthread_mutex_lock( &sd_cache_mutex );
        sd_stat_changed( NULL );
        pthread_mutex_unlock( &sd_cache_mutex );
    }
}

static int other_did, other_what;

static void *other_thread( void *arg )
{
    (void)arg;
    card_program = 1;
    if (other_what == 0) put( "/r/save.sav", 700, 2 );
    else if (other_what == 1) assert( !devoptab_list[0]->unlink_r( _REENT, "/r/save.sav" ) );
    else if (other_what == 2) assert( !devoptab_list[0]->rename_r( _REENT, "/r/save.sav", "/r/save.old" ) );
    else if (other_what == 3) assert( !devoptab_list[0]->rmdir_r( _REENT, "/r/empty" ) );
    else assert( !devoptab_list[0]->rename_r( _REENT, "/r", "/q" ) );
    __atomic_store_n( &other_did, 1, __ATOMIC_RELEASE );
    return NULL;
}

static pthread_t other;

static void change_it( enum card_kind kind )
{
    if (kind != CARD_SIZE) return;  /* the last request of a stat by opening: the handle is there */
    card_meanwhile = NULL;
    assert( !pthread_create( &other, NULL, other_thread, NULL ) );
    usleep( 20000 );
    /* It waits for the handle, but for another folder. */
    assert( __atomic_load_n( &other_did, __ATOMIC_ACQUIRE ) == (other_what == 3) );
}

/* Another thread writes, deletes or renames a file while a stat has it open:
 * it waits for that, the card refuses it nothing, and no answer is kept. Nor
 * is one when everything known was forgotten meanwhile. */
static void test_changed_meanwhile(void)
{
    struct stat st;

    card_add_dir( "/r" );
    card_add_dir( "/r/empty" );
    add_file( "/r/first.txt", 10, 1 );
    start( 1 );
    for (other_what = 0; other_what < 5; other_what++)
    {
        other_did = 0;
        if (card_find( "/r/save.sav" )) assert( !devoptab_list[0]->unlink_r( _REENT, "/r/save.sav" ) );
        put( "/r/save.sav", 300, 1 );
        wine_nx_sd_cache_flush();
        assert( there( "/r/first.txt" ) );
        pthread_mutex_lock( &sd_cache_mutex );
        sd_stat_forget_all( &sd_stat_cache );
        pthread_mutex_unlock( &sd_cache_mutex );
        assert( there( "/r/first.txt" ) );  /* a file: the next is opened */
        card_meanwhile = change_it;
        assert( !ask( "/r/save.sav", &st ) && st.st_size == 300 );
        assert( !card_meanwhile );
        pthread_join( other, NULL );
        assert( !card_refused );
        assert( !kept( "/r/save.sav" ) );
        if (!other_what) assert( !ask( "/r/save.sav", &st ) && st.st_size == 700 );
        else assert( there( "/r/save.sav" ) == (other_what == 3) );
        if (other_what == 2) assert( !ask( "/r/save.old", &st ) && st.st_size == 300 );
        if (other_what == 4) assert( !ask( "/q/save.sav", &st ) && st.st_size == 300 && !there( "/r" ) );
    }
}

/* The flusher asks about a file that was written, and the program goes for it
 * just then. meanwhile_kind: when, seen from the flusher. */
static enum card_kind meanwhile_kind;

static void *flusher_once( void *arg )
{
    (void)arg;
    card_program = 1;
    wine_nx_sd_cache_flush();
    return NULL;
}

static __thread int is_flusher;
static int go_on;

/* The flusher stops here until the program is on its way. */
static void hold_flusher( enum card_kind kind )
{
    if (!is_flusher || kind != meanwhile_kind) return;
    __atomic_store_n( &other_did, 1, __ATOMIC_RELEASE );
    while (!__atomic_load_n( &go_on, __ATOMIC_ACQUIRE )) usleep( 50 );
    usleep( 5000 );
}

static void *held_flusher( void *arg )
{
    is_flusher = 1;
    return flusher_once( arg );
}

static void test_flusher(void)
{
    static const enum card_kind kinds[] = { CARD_OPEN, CARD_SIZE, CARD_CLOSE };
    struct stat st;
    unsigned int i;

    card_add_dir( "/f" );
    start( 1 );
    for (i = 0; i < 12; i++)
    {
        put( "/f/save.sav", 300 + i, 1 );
        sd_cache_flush_all( _REENT );
        sd_parked_finish( _REENT, NULL );  /* the flusher is to ask about it */
        assert( sd_refill[0] );
        other_did = go_on = 0;
        meanwhile_kind = kinds[i % 3];
        card_meanwhile = hold_flusher;
        assert( !pthread_create( &other, NULL, held_flusher, NULL ) );
        while (!__atomic_load_n( &other_did, __ATOMIC_ACQUIRE )) usleep( 50 );
        __atomic_store_n( &go_on, 1, __ATOMIC_RELEASE );
        if (i < 3)
        {
            put( "/f/save.sav", 50, 2 );
            assert( !ask( "/f/save.sav", &st ) && st.st_size == 50 );
        }
        else if (i < 6) assert( !devoptab_list[0]->unlink_r( _REENT, "/f/save.sav" ) && !there( "/f/save.sav" ) );
        else if (i < 9)
        {
            assert( !devoptab_list[0]->rename_r( _REENT, "/f/save.sav", "/f/save.old" ) );
            assert( !there( "/f/save.sav" ) && there( "/f/save.old" ) );
            assert( !devoptab_list[0]->unlink_r( _REENT, "/f/save.old" ) );
        }
        else assert( !ask( "/f/save.sav", &st ) && st.st_size == 300 + i );
        pthread_join( other, NULL );
        card_meanwhile = NULL;
        assert( !card_refused );
        if (there( "/f/save.sav" )) assert( !devoptab_list[0]->unlink_r( _REENT, "/f/save.sav" ) );
        wine_nx_sd_cache_flush();
        assert( !sd_kept_count );
    }
    /* The flusher leaves nothing open. */
    put( "/f/save.sav", 300, 1 );
    wine_nx_sd_cache_flush();
    assert( !sd_kept_count && !card_find( "/f/save.sav" )->opens );
    card_forget_counts();
    assert( !ask( "/f/save.sav", &st ) && st.st_size == 300 && !card_all_requests( 1 ) );

    /* One that is written again already is not asked about. */
    put( "/f/save.sav", 300, 1 );
    sd_cache_flush_all( _REENT );
    sd_parked_finish( _REENT, NULL );
    open_file( 1, "/f/save.sav", O_RDWR );
    card_forget_counts();
    wine_nx_sd_cache_flush();
    assert( !card_all_requests( 1 ) && !sd_refill[0] );
    close_file( 1 );
}

static int refuse_what;

/* Another thread has the file open for a moment, unknown to the program's
 * thread, which has looked for open handles already. */
static void refuse_once( enum card_kind kind )
{
    static const enum card_kind kinds[] = { CARD_OPEN, CARD_REMOVE, CARD_RENAME, CARD_REMOVE };
    struct card_node *node = card_find( refuse_what == 3 ? "/o/dir" : "/o/save.sav" );

    if (kind != kinds[refuse_what]) return;
    if (node->opens)  /* asked again */
    {
        node->opens = 0;
        card_meanwhile = NULL;
        return;
    }
    node->opens = 1;
    __atomic_add_fetch( &sd_openings, 1, __ATOMIC_RELAXED );
}

/* What the card refuses for a question another thread asked just then works
 * the second time, and what it refuses for anything else is not tried again. */
static void test_refused_once(void)
{
    card_add_dir( "/o" );
    card_add_dir( "/o/dir" );
    start( 1 );
    for (refuse_what = 0; refuse_what < 4; refuse_what++)
    {
        if (!there( "/o/save.sav" )) put( "/o/save.sav", 300, 1 );
        wine_nx_sd_cache_flush();
        usleep( 100 );
        card_refused = 0;
        card_meanwhile = refuse_once;
        if (refuse_what == 0) put( "/o/save.sav", 400, 1 );
        else if (refuse_what == 1) assert( !devoptab_list[0]->unlink_r( _REENT, "/o/save.sav" ) );
        else if (refuse_what == 2) assert( !devoptab_list[0]->rename_r( _REENT, "/o/save.sav", "/o/save.old" ) );
        else assert( !devoptab_list[0]->rmdir_r( _REENT, "/o/dir" ) );
        assert( !card_meanwhile && card_refused == 1 );
    }
    /* The program has it open itself. */
    wine_nx_sd_cache_flush();
    open_file( 1, "/o/save.sav", O_RDONLY );
    card_forget_counts();
    assert( !try_open( 2, "/o/save.sav", O_RDWR ) && card_requests[1][CARD_OPEN] == 1 );
    assert( devoptab_list[0]->unlink_r( _REENT, "/o/save.sav" ) && card_requests[1][CARD_REMOVE] == 1 );
    close_file( 1 );
    /* Now it has not, but the handle is kept. */
    assert( sd_kept_count == 1 && !devoptab_list[0]->unlink_r( _REENT, "/o/save.sav" ) );
}

/* After a stat found a file, the program writes it, deletes it or gives it
 * another name: the handle the stat left is in nobody's way. */
/* The timer comes round while the card takes longer to open a file than a
 * handle is kept: there is nothing to close yet. */
static void expire_meanwhile( enum card_kind kind )
{
    if (kind != CARD_OPEN) return;
    card_meanwhile = NULL;
    pthread_mutex_lock( &sd_cache_mutex );
    assert( sd_kept_count == 1 && sd_kept[0].opening );
    sd_kept[0].closed_at -= 2 * SD_KEPT_NS;
    pthread_mutex_unlock( &sd_cache_mutex );
    sd_kept_expire( _REENT );
    pthread_mutex_lock( &sd_cache_mutex );
    assert( sd_kept_count == 1 && sd_kept[0].opening && sd_kept[0].path );
    pthread_mutex_unlock( &sd_cache_mutex );
}

static void test_left_open(void)
{
    struct stat st;

    card_add_dir( "/l" );
    add_file( "/l/a.txt", 10, 1 );
    add_file( "/l/b.txt", 20, 1 );
    add_file( "/l/c.txt", 30, 1 );
    add_file( "/l/d.txt", 40, 1 );
    start( 1 );
    assert( there( "/l/a.txt" ) && there( "/l/b.txt" ) && there( "/l/c.txt" ) && there( "/l/d.txt" ) );
    assert( sd_stats_opened == 3 && sd_kept_count == 3 );
    put( "/l/b.txt", 21, 2 );
    assert( !ask( "/l/b.txt", &st ) && st.st_size == 21 );
    assert( !devoptab_list[0]->unlink_r( _REENT, "/l/c.txt" ) && !there( "/l/c.txt" ) );
    assert( !devoptab_list[0]->rename_r( _REENT, "/l/d.txt", "/l/e.txt" ) && there( "/l/e.txt" ) && !there( "/l/d.txt" ) );
    assert( !card_refused );
    /* Two seconds later the timer has closed them all. */
    usleep( 2100000 );
    wine_nx_sd_cache_flush();
    assert( !sd_kept_count && !card_find( "/l/a.txt" )->opens && !card_find( "/l/e.txt" )->opens );

    pthread_mutex_lock( &sd_cache_mutex );
    sd_stat_forget_all( &sd_stat_cache );
    pthread_mutex_unlock( &sd_cache_mutex );
    assert( there( "/l/a.txt" ) && sd_stats_opened == 3 && !sd_kept_count );  /* the last name was not there */
    card_meanwhile = expire_meanwhile;
    assert( there( "/l/b.txt" ) && !card_meanwhile && sd_stats_opened == 4 && sd_kept_count == 1 );
    sd_kept_close( _REENT, NULL );

    /* A file the program has open for writing the card opens for nobody. */
    open_file( 1, "/l/a.txt", O_RDWR );
    pthread_mutex_lock( &sd_cache_mutex );
    sd_stat_forget_all( &sd_stat_cache );
    pthread_mutex_unlock( &sd_cache_mutex );
    assert( there( "/l/b.txt" ) && there( "/l/e.txt" ) && sd_stats_opened == 6 );
    card_forget_counts();
    assert( ask( "/l/a.txt", &st ) == -1 && card_requests[1][CARD_OPEN] == 1 );
    close_file( 1 );
    assert( there( "/l/a.txt" ) );
}

/* A folder is renamed or deleted by another thread while the card lists it:
 * the card would refuse, so it waits for the end of that. */
static void *folder_thread( void *arg )
{
    card_program = 1;
    if (!arg) assert( !devoptab_list[0]->rename_r( _REENT, "/d/first", "/d/second" ) );
    else
    {
        pthread_mutex_lock( &card_lock );
        card_find( "/d/second/x.txt" )->path[0] = 0;  /* empty now */
        pthread_mutex_unlock( &card_lock );
        assert( !devoptab_list[0]->rmdir_r( _REENT, "/d/second" ) );
    }
    __atomic_store_n( &other_did, 1, __ATOMIC_RELEASE );
    return NULL;
}

static void change_folder( enum card_kind kind )
{
    if (kind != CARD_LIST) return;
    card_meanwhile = NULL;
    assert( !pthread_create( &other, NULL, folder_thread, (void *)(size_t)other_what ) );
    usleep( 20000 );
    assert( !__atomic_load_n( &other_did, __ATOMIC_ACQUIRE ) );
}

static void test_folder_changed_meanwhile(void)
{
    char path[64];
    unsigned int i;

    card_add_dir( "/d" );
    card_add_dir( "/d/first" );
    add_file( "/d/first/x.txt", 5, 1 );
    start( 1 );
    for (other_what = 0; other_what < 2; other_what++)
    {
        other_did = 0;
        card_meanwhile = change_folder;
        for (i = 0; i < 3; i++)
        {
            snprintf( path, sizeof(path), "/d/%s/none%u", other_what ? "second" : "first", i );
            assert( !there( path ) );
        }
        assert( !card_meanwhile );
        pthread_join( other, NULL );
        assert( !card_refused && !there( "/d/first" ) && !there( "/d/first/x.txt" ) );
        assert( there( "/d/second/x.txt" ) == !other_what && there( "/d/second" ) == !other_what );
    }
}

/***********************************************************************
 * Everything at once
 */
#define NAMES 96
#define ASKERS 3
#define CHANGERS 2
static struct { pthread_rwlock_t lock; int is; size_t size; unsigned int version; char path[64]; } names[NAMES];
static int names_done;
static unsigned int names_rounds = 6000;

static unsigned int next_random( unsigned int *state )
{
    *state = *state * 1103515245u + 12345u;
    return *state >> 8;
}

static void *asker( void *arg )
{
    unsigned int id = (unsigned int)(size_t)arg, state = id * 77 + 5, round;
    char *buf = malloc( 200 * KB );
    int fd = 10 + (int)id;

    card_program = 1;
    for (round = 0; round < names_rounds; round++)
    {
        unsigned int which = next_random( &state ) % NAMES;
        struct stat st;

        pthread_rwlock_rdlock( &names[which].lock );
        if (!names[which].is) assert( !there( names[which].path ) );
        else
        {
            assert( !ask( names[which].path, &st ) );
            assert( names[which].is == 2 ? S_ISDIR( st.st_mode ) : st.st_size == (off_t)names[which].size );
            if (names[which].is == 1 && next_random( &state ) % 2)
            {
                open_file( fd, names[which].path, O_RDONLY );
                assert( !devoptab_list[0]->fstat_r( _REENT, &files[fd], &st ) && st.st_size == (off_t)names[which].size );
                assert( read_next( fd, buf, 200 * KB ) == (ssize_t)names[which].size );
                assert( is_right( buf, names[which].version, 0, names[which].size ) );
                close_file( fd );
            }
        }
        pthread_rwlock_unlock( &names[which].lock );
        if (round % 64 == 0) usleep( next_random( &state ) % 200 );
    }
    free( buf );
    return NULL;
}

static void *changer( void *arg )
{
    unsigned int id = (unsigned int)(size_t)arg, state = id * 991 + 17, version = id << 20;
    char *buf = malloc( 200 * KB );
    int fd = 20 + (int)id;

    card_program = 1;
    while (!__atomic_load_n( &names_done, __ATOMIC_ACQUIRE ))
    {
        unsigned int which = next_random( &state ) % NAMES, to = next_random( &state ) % NAMES;

        if (next_random( &state ) % 4 == 0 && which < to)  /* the lower one first */
        {
            pthread_rwlock_wrlock( &names[which].lock );
            pthread_rwlock_wrlock( &names[to].lock );
            if (names[which].is && !names[to].is)
            {
                assert( !devoptab_list[0]->rename_r( _REENT, names[which].path, names[to].path ) );
                names[to].is = names[which].is;
                names[to].size = names[which].size;
                names[to].version = names[which].version;
                names[which].is = 0;
            }
            pthread_rwlock_unlock( &names[to].lock );
        }
        else
        {
            pthread_rwlock_wrlock( &names[which].lock );
            if (names[which].is == 2)
            {
                assert( !devoptab_list[0]->rmdir_r( _REENT, names[which].path ) );
                names[which].is = 0;
            }
            else if (names[which].is && next_random( &state ) % 2)
            {
                assert( !devoptab_list[0]->unlink_r( _REENT, names[which].path ) );
                names[which].is = 0;
            }
            else if (!names[which].is && next_random( &state ) % 4 == 0)
            {
                assert( !devoptab_list[0]->mkdir_r( _REENT, names[which].path, 0777 ) );
                names[which].is = 2;
            }
            else
            {
                names[which].is = 1;
                names[which].version = ++version;
                names[which].size = 1 + next_random( &state ) % (next_random( &state ) % 4 ? 3000 : 150 * KB);
                fill( (unsigned char *)buf, names[which].size, version );
                open_file( fd, names[which].path, O_RDWR | O_CREAT | (next_random( &state ) % 2 ? O_TRUNC : 0) );
                assert( !devoptab_list[0]->ftruncate_r( _REENT, &files[fd], 0 ) );
                assert( devoptab_list[0]->write_r( _REENT, &files[fd], buf, names[which].size ) == (ssize_t)names[which].size );
                close_file( fd );
            }
        }
        pthread_rwlock_unlock( &names[which].lock );
        usleep( next_random( &state ) % 400 );
    }
    free( buf );
    return NULL;
}

static void *flusher( void *arg )
{
    (void)arg;
    card_program = 1;
    while (!__atomic_load_n( &names_done, __ATOMIC_ACQUIRE ))
    {
        wine_nx_sd_cache_flush();
        wine_nx_sd_cache_report_files();
        usleep( 3000 );
    }
    return NULL;
}

static void test_together(void)
{
    pthread_t askers[ASKERS], changers[CHANGERS], timer;
    unsigned int i;

    for (i = 0; i < 4; i++)
    {
        char dir[16];

        snprintf( dir, sizeof(dir), "/t%u", i );
        card_add_dir( dir );
    }
    for (i = 0; i < NAMES; i++)
    {
        pthread_rwlock_init( &names[i].lock, NULL );
        snprintf( names[i].path, sizeof(names[i].path), "/t%u/name%u%s", i % 4, i, i % 5 ? ".txt" : "" );
        if (i % 3 == 0) add_file( names[i].path, names[i].size = 100 * i, names[i].version = i );
        names[i].is = i % 3 == 0;
    }
    start( 1 );
    for (i = 0; i < ASKERS; i++) assert( !pthread_create( &askers[i], NULL, asker, (void *)(size_t)i ) );
    for (i = 0; i < CHANGERS; i++) assert( !pthread_create( &changers[i], NULL, changer, (void *)(size_t)i ) );
    assert( !pthread_create( &timer, NULL, flusher, NULL ) );
    for (i = 0; i < ASKERS; i++) pthread_join( askers[i], NULL );
    __atomic_store_n( &names_done, 1, __ATOMIC_RELEASE );
    for (i = 0; i < CHANGERS; i++) pthread_join( changers[i], NULL );
    pthread_join( timer, NULL );
    wine_nx_sd_ahead_stop();
    /* What the program asked for worked every time. The card may have refused
     * it once, for a question the flusher had just then. */
    printf( "  %u files opened to answer for them, %u of them read next, %u folders listed, %u names answered by those, "
            "%u refused by the card and asked again\n",
            sd_stats_opened, sd_stats_opened_used, sd_dirs_listed, sd_stat_cache.dir_hits, card_refused );
    assert( sd_stats_opened > 100 && sd_stats_opened_used > 50 && sd_dirs_listed && sd_stat_cache.dir_hits );
}

/* A folder's list tells its files' sizes, and nobody asks the card for them
 * one by one (wine_nx_sd_listed_stat). */
static void test_listed(void)
{
    long long state[32] = {0};
    DIR_ITER iter = { 0, state };
    struct stat st, asked;
    unsigned int i, dir, folders = 0, files_seen = 0, before;
    unsigned long long size;
    char path[300], name[NAME_MAX + 1];

    card_add_dir( "/big" );
    card_add_dir( "/big/folder" );
    for (i = 0; i < 300; i++)
    {
        snprintf( path, sizeof(path), "/big/file%03u.dds", i );
        add_file( path, 1000 + i, i );
    }
    start( 1 );
    assert( !wine_nx_sd_listed( &dir, &size ) );
    /* One whose stat is known, and one being written. */
    assert( !ask( "sdmc:/big/file007.dds", &asked ) );
    open_file( 8, "sdmc:/big/file008.dds", O_WRONLY );

    assert( devoptab_list[0]->diropen_r( _REENT, &iter, "sdmc:/big" ) );
    before = card_all_requests( 1 ) + card_all_requests( 0 );
    while (!devoptab_list[0]->dirnext_r( _REENT, &iter, name, &st ))
    {
        assert( wine_nx_sd_listed( &dir, &size ) && !wine_nx_sd_listed( &dir, &size ) );
        snprintf( path, sizeof(path), "sdmc:/big/%s", name );
        if (!strcasecmp( name, "file008.dds" ))
        {
            assert( !wine_nx_sd_listed_stat( path, dir, size, &st ) );
            files_seen++;
            continue;
        }
        assert( wine_nx_sd_listed_stat( path, dir, size, &st ) );
        if (dir)
        {
            assert( S_ISDIR( st.st_mode ) && !st.st_size && !st.st_mtime );
            folders++;
            continue;
        }
        assert( S_ISREG( st.st_mode ) && (st.st_mode & S_IWUSR) && sscanf( name, "%*[Ffile]%u", &i ) == 1 );
        assert( st.st_size == (off_t)(1000 + i) );
        if (i == 7) assert( st.st_mtime == asked.st_mtime );
        else assert( st.st_mtime == 315619200 );
        files_seen++;
    }
    assert( !wine_nx_sd_listed( &dir, &size ) );
    i = card_all_requests( 1 ) + card_all_requests( 0 ) - before;
    devoptab_list[0]->dirclose_r( _REENT, &iter );
    close_file( 8 );
    assert( folders == 1 && files_seen == 300 && i <= 303 );
    /* The card still says it all when asked. */
    assert( !ask( "sdmc:/big/file010.dds", &st ) && st.st_size == 1010 );
    printf( "  %u names told from their folder's list, %u requests\n", sd_stats_listed, i );
}

int main( int argc, char **argv )
{
    static const struct card_test tests[] =
    {
        { "small-files", test_small_files }, { "small-files-off", test_small_files_off }, { "answers", test_answers },
        { "missing", test_missing }, { "huge", test_huge }, { "made", test_made }, { "made-meanwhile", test_made_meanwhile },
        { "changed-meanwhile", test_changed_meanwhile }, { "flusher", test_flusher }, { "refused-once", test_refused_once },
        { "left-open", test_left_open }, { "folder-changed-meanwhile", test_folder_changed_meanwhile },
        { "listed", test_listed }, { "together", test_together },
    };

    if (argc > 2) names_rounds = atoi( argv[2] );
    return card_run( tests, sizeof(tests) / sizeof(tests[0]), argc > 1 ? argv[1] : NULL );
}
