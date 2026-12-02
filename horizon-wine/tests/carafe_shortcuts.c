/* The settings menu's controller shortcuts (source/carafe_settings.c, built
 * in here as tests/menu_languages.c builds it): the buttons the menu offers,
 * their labels, and a slot set, emptied or refused, as the game's keys file
 * and the running game then have it. tests/check_carafe_shortcuts.py builds
 * the catalog and runs it in a directory of its own.
 *
 *   carafe_shortcuts CATALOG DIRECTORY */
#include "../source/carafe_settings.c"

#include <assert.h>

static const char *catalog_path;
static char game_dir[512];

void *carafeOverlayReadRomfsFile( const char *path, size_t limit, size_t *size )
{
    FILE *file;
    long length;
    char *data;

    assert( !strcmp( path, MENU_FILE ) );
    file = fopen( catalog_path, "rb" );
    assert( file != NULL );
    assert( fseek( file, 0, SEEK_END ) == 0 && (length = ftell( file )) > 0 && (size_t)length <= limit );
    assert( fseek( file, 0, SEEK_SET ) == 0 );
    data = malloc( (size_t)length );
    assert( data != NULL && fread( data, 1, (size_t)length, file ) == (size_t)length );
    fclose( file );
    *size = (size_t)length;
    return data;
}

bool carafeOverlayReadRomfsText( const char *path, char *out, size_t size )
{
    (void)path;
    if (size) out[0] = 0;
    return false;
}

bool carafeOverlayProgramTarget( char *out, size_t size )
{
    snprintf( out, size, "%s/game.exe", game_dir );
    return true;
}

bool carafeOverlayProgramDir( char *out, size_t size )
{
    snprintf( out, size, "%s", game_dir );
    return true;
}

void carafeOverlayLog( const char *line ) { fprintf( stderr, "%s\n", line ); }
void carafeOverlayCommit( const char *reason ) { (void)reason; }
void carafeRegistryReset( void ) {}
void carafeRegistryTrialClear( void ) {}
int wine_nx_swkbd_auto_enabled = 1;
struct input_profile wine_nx_input_profile;
u64 controls_test_tick;

#define B_X     (1ull << 2)
#define B_B     (1ull << 1)
#define B_MINUS (1ull << 11)
#define B_UP    (1ull << 13)

/* The game's keys file as written. */
static char *keys_file( void )
{
    char path[600];

    snprintf( path, sizeof(path), "%s/game.keys.txt", game_dir );
    return readWhole( path, 1 << 16 );
}

static CarafeShortcut shortcut( uint64_t buttons, bool double_tap, uint16_t key )
{
    return (CarafeShortcut){ buttons, double_tap, { { key }, 1 } };
}

int main( int argc, char **argv )
{
    CarafeShortcut choices[32], set;
    CarafeCatalog *catalog;
    char label[64], *text;
    int count, minus_x = -1;

    assert( argc == 3 );
    catalog_path = argv[1];
    snprintf( game_dir, sizeof(game_dir), "%s", argv[2] );
    assert( (catalog = carafeCatalogLoad()) != NULL );

    /* What the menu offers: each pair the launcher does, then the D-pad's
     * directions pressed twice, labelled by glyphs alone. */
    count = carafeShortcutChoices( choices, 32 );
    assert( count == INPUT_SHORTCUT_CHOICES + INPUT_SHORTCUT_DOUBLE_CHOICES );
    for (int i = 0; i < count; i++)
    {
        if (i < INPUT_SHORTCUT_CHOICES) assert( !choices[i].double_tap && input_shortcut_allowed( choices[i].buttons ) );
        else assert( choices[i].double_tap );
        if (choices[i].buttons == (B_MINUS | B_X) && !choices[i].double_tap) minus_x = i;
    }
    assert( minus_x >= 0 );
    carafeShortcutButtonsLabel( &choices[minus_x], label, sizeof(label) );
    assert( !strcmp( label, "− · X" ) );
    carafeShortcutButtonsLabel( &choices[INPUT_SHORTCUT_CHOICES], label, sizeof(label) );
    assert( !strcmp( label, "↑ ↑" ) );
    assert( count == carafeShortcutChoices( choices, count ) && carafeShortcutChoices( choices, 3 ) == 3 );

    /* - + X types F5: in the file, in the menu, and in the running game. */
    set = shortcut( B_MINUS | B_X, false, 0x74 );
    assert( carafeShortcutSet( catalog, 0, &set ) );
    assert( (text = keys_file()) != NULL && strstr( text, "shortcut.1" ) && strstr( text, "X+MINUS:0x74" ) );
    free( text );
    assert( catalog->shortcuts[0].buttons == (B_MINUS | B_X) && !catalog->shortcuts[0].double_tap &&
            catalog->shortcuts[0].keys.count == 1 && catalog->shortcuts[0].keys.code[0] == 0x74 );
    assert( wine_nx_input_profile.shortcuts[0].buttons == (B_MINUS | B_X) &&
            wine_nx_input_profile.shortcuts[0].keys.code[0] == 0x74 );

    /* D-pad up pressed twice types 1. */
    set = shortcut( B_UP, true, 0x31 );
    assert( carafeShortcutSet( catalog, 1, &set ) );
    assert( (text = keys_file()) != NULL && strstr( text, "DOUBLE:UP:0x31" ) );
    free( text );
    assert( catalog->shortcuts[1].buttons == B_UP && catalog->shortcuts[1].double_tap );
    assert( wine_nx_input_profile.shortcuts[1].double_tap && wine_nx_input_profile.shortcuts[1].buttons == B_UP );

    /* Buttons the runtime answers itself (- + B opens the keyboard), a slot
     * past the last, no catalog: refused, and the slot keeps what it had. */
    set = shortcut( B_MINUS | B_B, false, 0x41 );
    assert( !carafeShortcutSet( catalog, 2, &set ) && !catalog->shortcuts[2].buttons );
    assert( !carafeShortcutSet( catalog, CARAFE_SHORTCUTS, NULL ) && !carafeShortcutSet( NULL, 0, NULL ) );

    /* Emptied: "none", which also empties a slot the controls of every game set. */
    assert( carafeShortcutSet( catalog, 0, NULL ) );
    assert( (text = keys_file()) != NULL && !strstr( text, "X+MINUS" ) && strstr( text, "none" ) );
    free( text );
    assert( !catalog->shortcuts[0].buttons && !wine_nx_input_profile.shortcuts[0].buttons );
    /* No keys is emptied too. */
    set = shortcut( B_MINUS | B_X, false, 0x74 );
    set.keys.count = 0;
    assert( carafeShortcutSet( catalog, 1, &set ) && !catalog->shortcuts[1].buttons );

    carafeCatalogFree( catalog );
    puts( "Carafe menu shortcuts: choices, labels, set, emptied and refused, in the file and the running game passed" );
    return 0;
}
