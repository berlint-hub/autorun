#ifndef WINE_NX_LAUNCHER_CATALOG_H
#define WINE_NX_LAUNCHER_CATALOG_H

#include <stddef.h>
#include "launcher_list.h"

#define LAUNCHER_CATALOG_VERSION 3
#define LAUNCHER_CATALOG_FILE "launcher-library-v2.ini"

struct launcher_catalog_entry
{
    unsigned int id;
    unsigned int added_order;
    unsigned int launched_order;
    int favorite;
    char path[512];
    char title[128];
    char square_art[512];
    char portrait_art[512];
    char hero_art[512];
};

struct launcher_catalog
{
    struct launcher_catalog_entry entries[LAUNCHER_MAX_ENTRIES];
    int count;
    unsigned int next_id;
    unsigned int next_order;
};

/* What a program needs of the address space it runs in. Horizon fixes that when
 * it makes the process, from the title that started it, so a forwarder decides
 * it for everything it opens and nothing can change it afterwards. A program
 * with no relocations is linked for one address and no other, which only the
 * low 4 GB of a 32-bit address space has. */
enum launcher_address_space
{
    LAUNCHER_ADDRESS_ANY,   /* runs wherever it is put */
    LAUNCHER_ADDRESS_LOW,   /* requires the verified low-address window */
    /* It has relocations, and next to none for the code it would have to move
     * (DiRT: 636 bytes of them for 6 MB): a copy protection's own, most likely,
     * and the program as fixed as one without any. A packer that moves what it
     * unpacks by itself looks the same, so this one is not certain. */
    LAUNCHER_ADDRESS_LOW_LIKELY,
    LAUNCHER_ADDRESS_UNKNOWN  /* the program could not be read */
};

/* What to do about a program of the low addresses where the boot has none. */
#define LAUNCHER_LOW_ADDRESS_HELP \
    "Restart the console, choose the Autorun entry in Hekate and open Autorun from the HOME menu. " \
    "If there is no such entry, or it does not help, run Quick setup in Settings > System again. " \
    "An update of Atmosphere can remove what it installed."

/* Reads the program's own header and says which it is. */
enum launcher_address_space launcher_program_address_space( const char *path );
/* The same from the start of the file or of its image: size bytes, headers and
 * section table with luck. */
enum launcher_address_space launcher_header_address_space( const void *header, size_t size );

enum launcher_catalog_result
{
    LAUNCHER_CATALOG_OK,
    LAUNCHER_CATALOG_MISSING,
    LAUNCHER_CATALOG_INVALID,
    LAUNCHER_CATALOG_IO_ERROR
};

void launcher_catalog_init( struct launcher_catalog *catalog );
enum launcher_catalog_result launcher_catalog_load( struct launcher_catalog *catalog, const char *path );
/* The same, from what a save left beside path when path itself is of no use:
 * the new file, written in full, after a power cut between the save's two
 * renames; the file from before the last save when path is damaged. *recovered
 * says that it came from there. A library that was deleted stays deleted. */
enum launcher_catalog_result launcher_catalog_open( struct launcher_catalog *catalog, const char *path, int *recovered );
int launcher_catalog_save( const struct launcher_catalog *catalog, const char *path );
int launcher_catalog_find( const struct launcher_catalog *catalog, const char *path );
int launcher_catalog_add( struct launcher_catalog *catalog, const char *path, const char *title );
void launcher_catalog_remove( struct launcher_catalog *catalog, int index );
int launcher_catalog_import_legacy( struct launcher_catalog *catalog, const char *path );

#endif
