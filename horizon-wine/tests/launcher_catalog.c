#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../source/launcher_catalog.h"

/* A PE header as small as the launcher's reader needs, to say what a program
 * asks of the address space. relocations is the size of the base relocation
 * directory, stripped and dynamic the two header flags that answer the same
 * question in their own way. */
static void write_pe( const char *path, int plus, unsigned long long image_base,
                      unsigned int relocations, int stripped, int dynamic )
{
    unsigned char image[0x400] = {0};
    unsigned char *pe = image + 0x80, *optional = pe + 24;
    unsigned char *directories = optional + (plus ? 112 : 96);
    int base_offset = plus ? 24 : 28, base_bytes = plus ? 8 : 4;
    FILE *file;

    image[0] = 'M'; image[1] = 'Z';
    image[0x3c] = 0x80;
    pe[0] = 'P'; pe[1] = 'E';
    pe[4] = plus ? 0x64 : 0x4c; pe[5] = plus ? 0x86 : 0x01;   /* Machine: x86-64 or i386 */
    pe[4 + 16] = plus ? 240 : 224;                       /* SizeOfOptionalHeader */
    pe[4 + 18] = stripped ? 0x01 : 0x00;                 /* IMAGE_FILE_RELOCS_STRIPPED */
    optional[0] = 0x0b; optional[1] = plus ? 0x02 : 0x01;   /* PE32+ or PE32 */
    for (int i = 0; i < base_bytes; i++) optional[base_offset + i] = (image_base >> (8 * i)) & 0xff;
    optional[70] = dynamic ? 0x40 : 0x00;                /* IMAGE_DLLCHARACTERISTICS_DYNAMIC_BASE */
    optional[plus ? 108 : 92] = 16;                      /* NumberOfRvaAndSizes */
    for (int i = 0; i < 4; i++) directories[5 * 8 + 4 + i] = (relocations >> (8 * i)) & 0xff;

    file = fopen( path, "wb" );
    assert( file );
    assert( fwrite( image, 1, sizeof(image), file ) == sizeof(image) );
    assert( !fclose( file ) );
}

/* The same with a section of code, and the header fields that say whether a
 * short table of relocations is a sign of anything. */
static void write_pe_code( const char *path, int plus, unsigned int relocations, unsigned int raw,
                           unsigned int mapped, unsigned int flags, unsigned int managed )
{
    unsigned char image[0x1000] = {0};
    unsigned char *pe = image + 0x300, *optional = pe + 24, *section, *directories;
    unsigned int size = plus ? 240 : 224, i;
    FILE *file;

    image[0] = 'M'; image[1] = 'Z';
    image[0x3d] = 0x03;                                  /* e_lfanew 0x300: a long DOS stub */
    pe[0] = 'P'; pe[1] = 'E';
    pe[4] = plus ? 0x64 : 0x4c; pe[5] = plus ? 0x86 : 0x01;
    pe[6] = 11;                                          /* NumberOfSections */
    pe[4 + 16] = size;
    optional[0] = 0x0b; optional[1] = plus ? 0x02 : 0x01;
    optional[plus ? 26 : 30] = 0x40;                     /* ImageBase 0x400000 */
    optional[plus ? 108 : 92] = 16;
    directories = optional + (plus ? 112 : 96);
    section = optional + size + 10 * 40;                 /* the last, beyond the file's first KB */
    for (i = 0; i < 4; i++)
    {
        directories[5 * 8 + 4 + i] = (relocations >> (8 * i)) & 0xff;
        directories[14 * 8 + 4 + i] = (managed >> (8 * i)) & 0xff;
        section[8 + i] = (mapped >> (8 * i)) & 0xff;     /* VirtualSize */
        section[16 + i] = (raw >> (8 * i)) & 0xff;       /* SizeOfRawData */
        section[36 + i] = (flags >> (8 * i)) & 0xff;     /* Characteristics */
    }
    file = fopen( path, "wb" );
    assert( file );
    assert( fwrite( image, 1, sizeof(image), file ) == sizeof(image) );
    assert( !fclose( file ) );
}

/* A header cut off anywhere is read no further than it goes (AddressSanitizer
 * watches the copy, which is as long as what is left of it). */
static void check_cut_header( const char *path )
{
    unsigned char image[0x400], *cut;
    int plus;
    size_t size, whole;
    FILE *file;

    for (plus = 0; plus < 2; plus++)
    {
        write_pe_code( path, plus, 0x27c, 0x600000, 0x600000, 0x60000020, 0 );
        assert( (file = fopen( path, "rb" )) );
        whole = fread( image, 1, sizeof(image), file );
        fclose( file );
        for (size = 0; size <= whole; size++)
        {
            assert( (cut = malloc( size ? size : 1 )) );
            memcpy( cut, image, size );
            launcher_header_address_space( cut, size );
            free( cut );
        }
    }
}

static void check_address_space(void)
{
    const unsigned int code = 0x60000020, data = 0xc0000040;   /* execute and read; read and write */
    char path[] = "/tmp/wine-nx-program-XXXXXX";
    int fd = mkstemp( path );
    FILE *file;

    assert( fd >= 0 );
    close( fd );

    /* Relocations and a low image base: it goes wherever there is room. */
    write_pe( path, 0, 0x400000, 0x1000, 0, 0 );
    assert( launcher_program_address_space( path ) == LAUNCHER_ADDRESS_ANY );

    /* None, and linked for an address only the low 4 GB has. */
    write_pe( path, 0, 0x400000, 0, 0, 0 );
    assert( launcher_program_address_space( path ) == LAUNCHER_ADDRESS_LOW );
    write_pe( path, 0, 0x400000, 0x1000, 1, 0 );
    assert( launcher_program_address_space( path ) == LAUNCHER_ADDRESS_LOW );

    /* Asking to be moved answers the question by itself. */
    write_pe( path, 0, 0x400000, 0, 0, 1 );
    assert( launcher_program_address_space( path ) == LAUNCHER_ADDRESS_ANY );

    /* A 64-bit program linked above 4 GB, where a 32-bit address space reaches
     * nothing: only PE32+ can say such a base at all. */
    write_pe( path, 1, 0x140000000ull, 0, 0, 0 );
    assert( launcher_program_address_space( path ) == LAUNCHER_ADDRESS_ANY );
    write_pe( path, 1, 0x400000, 0, 0, 0 );
    assert( launcher_program_address_space( path ) == LAUNCHER_ADDRESS_LOW );

    /* DiRT's: 636 bytes of relocations for 6 MB of code, which move nothing of
     * it. A program linked to be moved has a hundred times as many (Prey). */
    write_pe_code( path, 0, 0x27c, 0x600000, 0x600000, code, 0 );
    assert( launcher_program_address_space( path ) == LAUNCHER_ADDRESS_LOW_LIKELY );
    write_pe_code( path, 0, 0x399e8, 0x400000, 0x400000, code, 0 );
    assert( launcher_program_address_space( path ) == LAUNCHER_ADDRESS_ANY );
    /* It says nothing where there is little code, where the bytes are data or
     * never loaded, of a .NET program and of a 64-bit one. */
    write_pe_code( path, 0, 0x20, 0x8000, 0x8000, code, 0 );
    assert( launcher_program_address_space( path ) == LAUNCHER_ADDRESS_ANY );
    write_pe_code( path, 0, 0x27c, 0x600000, 0x600000, data, 0 );
    assert( launcher_program_address_space( path ) == LAUNCHER_ADDRESS_ANY );
    write_pe_code( path, 0, 0x27c, 0x600000, 0x8000, code, 0 );
    assert( launcher_program_address_space( path ) == LAUNCHER_ADDRESS_ANY );
    write_pe_code( path, 0, 0xc, 0x600000, 0x600000, code, 0x48 );
    assert( launcher_program_address_space( path ) == LAUNCHER_ADDRESS_ANY );
    write_pe_code( path, 1, 0x27c, 0x600000, 0x600000, code, 0 );
    assert( launcher_program_address_space( path ) == LAUNCHER_ADDRESS_ANY );

    /* Not a program at all. */
    file = fopen( path, "wb" );
    assert( file );
    assert( fprintf( file, "this is not a program" ) > 0 );
    assert( !fclose( file ) );
    assert( launcher_program_address_space( path ) == LAUNCHER_ADDRESS_UNKNOWN );
    check_cut_header( path );
    unlink( path );
    assert( launcher_program_address_space( path ) == LAUNCHER_ADDRESS_UNKNOWN );
}

static void put( const char *path, const char *suffix, const char *text )
{
    char name[128];
    FILE *file;

    snprintf( name, sizeof(name), "%s%s", path, suffix );
    unlink( name );
    if (!text) return;
    assert( (file = fopen( name, "w" )) && fputs( text, file ) >= 0 && !fclose( file ) );
}

/* What a power cut or a damaged card leaves. */
static void check_recovery( const char *path )
{
    static const char one[] = "version=3\nnext-id=9\n[game 4]\npath=sdmc:/one.exe\n",
                      two[] = "version=3\nnext-id=9\n[game 4]\npath=sdmc:/two.exe\n",
                      broken[] = "version=3\nnext-id=9\n[ga";
    struct launcher_catalog catalog;
    int recovered;

    put( path, "", one ); put( path, ".tmp", two ); put( path, ".bak", two );
    assert( launcher_catalog_open( &catalog, path, &recovered ) == LAUNCHER_CATALOG_OK && !recovered );
    assert( catalog.count == 1 && !strcmp( catalog.entries[0].path, "sdmc:/one.exe" ) );
    /* Between the two renames: the new file is whole. */
    put( path, "", NULL );
    assert( launcher_catalog_open( &catalog, path, &recovered ) == LAUNCHER_CATALOG_OK && recovered );
    assert( catalog.count == 1 && !strcmp( catalog.entries[0].path, "sdmc:/two.exe" ) );
    /* Deleted, or cut off in the first save of all: there is none. */
    put( path, ".tmp", broken );
    assert( launcher_catalog_open( &catalog, path, &recovered ) == LAUNCHER_CATALOG_MISSING && !recovered );
    put( path, ".tmp", NULL );
    assert( launcher_catalog_open( &catalog, path, &recovered ) == LAUNCHER_CATALOG_MISSING && !recovered );
    /* Damaged. */
    put( path, "", broken );
    assert( launcher_catalog_open( &catalog, path, &recovered ) == LAUNCHER_CATALOG_OK && recovered );
    assert( catalog.count == 1 && !strcmp( catalog.entries[0].path, "sdmc:/two.exe" ) );
    put( path, ".bak", broken );
    assert( launcher_catalog_open( &catalog, path, &recovered ) == LAUNCHER_CATALOG_INVALID && !recovered );
    /* An id after which there is no next one. */
    put( path, "", "version=3\n[game 4294967295]\npath=sdmc:/one.exe\n" );
    assert( launcher_catalog_load( &catalog, path ) == LAUNCHER_CATALOG_INVALID );
    put( path, "", NULL ); put( path, ".bak", NULL );
}

int main(void)
{
    struct launcher_catalog written, read;
    char path[] = "/tmp/wine-nx-catalog-XXXXXX";
    char legacy[] = "/tmp/wine-nx-legacy-XXXXXX";
    FILE *file;
    int fd = mkstemp( path ), index;
    assert( fd >= 0 );
    close( fd );
    unlink( path );

    launcher_catalog_init( &written );
    index = launcher_catalog_add( &written, "sdmc:/Games/A=B/[One]/game.exe", "A %= Game" );
    assert( index == 0 );
    written.entries[index].favorite = 1;
    written.entries[index].launched_order = 8;
    snprintf( written.entries[index].square_art, sizeof(written.entries[index].square_art), "/art/square.png" );
    snprintf( written.entries[index].portrait_art, sizeof(written.entries[index].portrait_art), "/art/portrait.png" );
    snprintf( written.entries[index].hero_art, sizeof(written.entries[index].hero_art), "/art/hero.png" );
    assert( launcher_catalog_add( &written, "SDMC:/games/a=b/[one]/GAME.EXE", "duplicate" ) == 0 );
    assert( launcher_catalog_save( &written, path ) );
    assert( launcher_catalog_load( &read, path ) == LAUNCHER_CATALOG_OK );
    assert( read.count == 1 );
    assert( !strcmp( read.entries[0].path, "sdmc:/Games/A=B/[One]/game.exe" ) );
    assert( !strcmp( read.entries[0].title, "A %= Game" ) );
    assert( read.entries[0].favorite == 1 && read.entries[0].launched_order == 8 );
    assert( !strcmp( read.entries[0].square_art, "/art/square.png" ) );
    assert( !strcmp( read.entries[0].portrait_art, "/art/portrait.png" ) );
    assert( !strcmp( read.entries[0].hero_art, "/art/hero.png" ) );

    launcher_catalog_remove( &read, 0 );
    assert( read.count == 0 );
    assert( launcher_catalog_save( &read, path ) );
    assert( launcher_catalog_load( &written, path ) == LAUNCHER_CATALOG_OK && written.count == 0 );
    assert( written.next_id == 2 );
    assert( launcher_catalog_add( &written, "ums0:/Another/Game.exe", "Another" ) == 0 );
    assert( written.entries[0].id == 2 );

    fd = mkstemp( legacy );
    assert( fd >= 0 );
    close( fd );
    file = fopen( legacy, "w" );
    assert( file );
    assert( fprintf( file, "sdmc:/games/one.exe\nsdmc:/games/ONE.exe\nsdmc:/games/missing.exe\n" ) > 0 );
    assert( !fclose( file ) );
    launcher_catalog_init( &written );
    assert( launcher_catalog_import_legacy( &written, legacy ) );
    assert( written.count == 2 );
    assert( !strcmp( written.entries[1].path, "sdmc:/games/missing.exe" ) );
    /* A title with a line end does not make the library unreadable. */
    snprintf( written.entries[1].title, sizeof(written.entries[1].title), "Two\nlines" );
    assert( launcher_catalog_save( &written, path ) );
    assert( launcher_catalog_load( &read, path ) == LAUNCHER_CATALOG_OK && read.count == 2 );
    assert( !strcmp( read.entries[1].title, "Two lines" ) );
    unlink( legacy );
    check_recovery( path );
    check_address_space();
    puts( "launcher catalog: entries, art, ordering, legacy import, recovery and address space passed" );
    return 0;
}
