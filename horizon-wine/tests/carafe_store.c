/* The settings' files written behind the game (source/carafe_store.h): what is
 * read meanwhile, what reaches the card and when, one that fails, and a menu
 * and the writing thread at once. */
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int writes, refuse;
static void (*while_writing)(void);

static int test_rename( const char *from, const char *to )
{
    writes++;
    if (refuse) { errno = EIO; return -1; }
    if (while_writing) while_writing();
    return rename( from, to );
}
static void ensureParentDir( const char *path ) { (void)path; }
#define rename test_rename
#include "../source/carafe_store.h"
#undef rename

static bool holds( const char *path, const char *text )
{
    char *got = storeRead( path, 4096 );
    bool same = got && text ? !strcmp( got, text ) : !got && !text;

    free( got );
    return same && storeExists( path ) == (text != NULL);
}
static bool card( const char *path, const char *text )
{
    char *got = storeCardRead( path, 4096 );
    bool same = got && text ? !strcmp( got, text ) : !got && !text;

    free( got );
    return same;
}

/* The card has neither the old file nor the new one while it is written. */
static void look( void )
{
    assert( card( "a", NULL ) );
    assert( holds( "a", "two" ) );
    while_writing = NULL;
    assert( storeWrite( "a", "three" ) );
}

static bool stop;
static void *writer( void *arg )
{
    (void)arg;
    while (!__atomic_load_n( &stop, __ATOMIC_ACQUIRE )) { storeFlush( false ); usleep( 50 ); }
    return NULL;
}

int main( int argc, char **argv )
{
    char text[32];
    pthread_t thread;

    assert( argc == 2 && !chdir( argv[1] ) );

    /* Nobody writes later: to the card at once. */
    assert( storeWrite( "a", "one" ) && card( "a", "one" ) && writes == 1 && !storeKeeps() );
    assert( storeWrite( "a", NULL ) && card( "a", NULL ) && holds( "a", NULL ) );
    assert( storeWrite( "a", "one" ) );

    /* Somebody does: the menu's thread never waits for the card, and reads
     * what it wrote. */
    storeBehind( true );
    writes = 0;
    assert( storeWrite( "a", "x" ) && storeWrite( "b", "first" ) && storeWrite( "b", NULL ) );
    assert( writes == 0 && card( "a", "one" ) && holds( "a", "x" ) && holds( "b", NULL ) && storeKeeps() );
    storeFlush( false );
    storeFlush( false );
    assert( writes == 0 && storeWrite( "a", "two" ) );   /* still being changed */
    storeFlush( false );
    storeFlush( false );
    assert( writes == 0 );
    /* Changed again while it is written: the newer text goes too. */
    while_writing = look;
    storeFlush( false );
    assert( writes == 1 && card( "a", "two" ) && holds( "a", "three" ) && card( "b", NULL ) );
    assert( !storeFlush( true ) && writes == 2 && card( "a", "three" ) && !storeKeeps() && holds( "a", "three" ) );

    /* One that never stands still is written all the same. */
    writes = 0;
    for (int i = 0; i < 2 * STORE_LATEST; i++)
    {
        snprintf( text, sizeof(text), "%d", i );
        assert( storeWrite( "a", text ) && holds( "a", text ) );
        storeFlush( false );
    }
    assert( writes == 2 );
    assert( !storeFlush( true ) && card( "a", text ) );

    /* A card that refuses is asked again, then given up and said. */
    refuse = 1;
    assert( storeWrite( "a", "no" ) );
    assert( !storeFlush( true ) && !storeFlush( true ) && holds( "a", "no" ) );
    assert( storeFlush( true ) == 1 && !storeKeeps() );
    refuse = 0;

    /* More files than there is room for go to the card themselves. */
    for (int i = 0; i < STORE_FILES + 2; i++)
    {
        snprintf( text, sizeof(text), "f%d", i );
        assert( storeWrite( text, text ) && holds( text, text ) && card( text, i < STORE_FILES ? NULL : text ) );
    }
    /* The last step is made: all of it is on the card, and the next at once. */
    storeBehind( false );
    assert( storeWrite( "f0", "new" ) && card( "f0", "new" ) && card( "f7", "f7" ) && !storeKeeps() );
    assert( storeWrite( "f0", "newer" ) && card( "f0", "newer" ) );

    /* The menu and the writing thread together: what is read is always whole
     * and the last that was written. */
    storeBehind( true );
    assert( !pthread_create( &thread, NULL, writer, NULL ) );
    for (int i = 0; i < 20000; i++)
    {
        snprintf( text, sizeof(text), "%d", i );
        assert( storeWrite( "a", i % 11 ? text : NULL ) && holds( "a", i % 11 ? text : NULL ) );
        if (!(i % 16)) usleep( 100 );
    }
    __atomic_store_n( &stop, true, __ATOMIC_RELEASE );
    pthread_join( thread, NULL );
    storeBehind( false );
    assert( !storeFlush( true ) && card( "a", text ) && !storeKeeps() );
    puts( "Settings' files: kept for the card, read as written, written when left alone, by two threads at once" );
    return 0;
}
