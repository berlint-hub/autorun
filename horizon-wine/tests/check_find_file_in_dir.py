#!/usr/bin/env python3
"""find_file_in_dir (dlls/ntdll/unix/file.c) on Horizon: a name that is not
there costs the card its stat and nothing more, and a hashed short name is
found.

Wine looks for a missing Windows name in every case by reading its directory,
and for the same name with '?' after it (a reparse point) again. It knows no
Horizon file system, so every directory was one that keeps case; and newlib
opens no directory as a file, so that search never got to read one: two
requests for each missing name, 3 to 18% of the main thread's time while Doom 3
and Call of Duty loaded, and nothing found, not even the LONG~ABC names
GetShortPathName gives out.

The function and its helpers are taken from file.c as they are and run over a
card in memory that ignores ASCII case, as FAT and exFAT do. Then mutants of
the code must fail. The harness follows qret/autorun's test of the same name.
"""
from pathlib import Path
import os
import re
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
source = (root / 'dlls/ntdll/unix/file.c').read_text()


def function(name, text=source):
    start = text.index(name)
    brace = text.index('{', start)
    depth, end = 1, brace + 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return text[start:end]


find = function('static NTSTATUS find_file_in_dir(')
legal = function('static BOOLEAN is_legal_8dot3_name(')
hashed = function('static ULONG hash_short_file_name(')
case = function('static BOOLEAN get_dir_case_sensitivity_stat(')
chars = '\n'.join(re.findall(r'^#define INVALID_(?:NT|DOS)_CHARS .*$', source, re.M))
invalid = function('static inline BOOL is_invalid_dos_char(')

HARNESS = r'''
#define _GNU_SOURCE
#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/* The console's side of the code. */
#undef __linux__
#define __SWITCH__ 1
typedef uint16_t WCHAR;
typedef WCHAR *LPWSTR;
typedef const WCHAR *LPCWSTR;
typedef unsigned char BOOLEAN;
typedef int BOOL;
typedef unsigned int NTSTATUS;
typedef unsigned int ULONG;
#define TRUE 1
#define FALSE 0
#define STATUS_SUCCESS 0
#define STATUS_OBJECT_NAME_NOT_FOUND 0xc0000034u
#define MAX_DIR_ENTRY_LEN 255
static const BOOL is_case_sensitive = FALSE;
@CHARS@

static const char *card[32];
static int card_dirs[32];
static unsigned int card_count, stats, file_opens, dir_opens, dir_closes;

static int fold_equal( const char *a, const char *b )
{
    for (;; a++, b++)
    {
        char ca = *a, cb = *b;
        if (ca >= 'A' && ca <= 'Z') ca += 32;
        if (cb >= 'A' && cb <= 'Z') cb += 32;
        if (ca != cb) return 0;
        if (!ca) return 1;
    }
}

/* A path without a slash after the colon is taken from the current directory
 * of the device, which is the program's. */
static int card_find( const char *path )
{
    char whole[512];
    unsigned int i;

    if (!strncmp( path, "sdmc:", 5 ) && path[5] != '/')
    {
        snprintf( whole, sizeof(whole), "sdmc:/switch/%s", path + 5 );
        path = whole;
    }
    for (i = 0; i < card_count; i++) if (fold_equal( card[i], path )) return i;
    return -1;
}

static int test_fstatat( int fd, const char *path, struct stat *st, int flags )
{
    int i;
    (void)flags;
    stats++;
    if (fd != AT_FDCWD || (i = card_find( path )) < 0) { errno = ENOENT; return -1; }
    memset( st, 0, sizeof(*st) );
    st->st_mode = card_dirs[i] ? S_IFDIR : S_IFREG;
    return 0;
}

/* As fsFsOpenFile: no directory is a file. */
static int test_openat( int fd, const char *path, int flags )
{
    (void)fd; (void)path; (void)flags;
    file_opens++;
    errno = ENOENT;
    return -1;
}
static DIR *test_fdopendir( int fd ) { (void)fd; assert( 0 ); return NULL; }
static int test_close( int fd ) { (void)fd; return 0; }

struct test_dir { int index; unsigned int next; struct dirent de; };
static struct test_dir opened;

static DIR *test_opendir( const char *path )
{
    int i = card_find( path );

    dir_opens++;
    assert( strlen( path ) );
    if (i < 0 || !card_dirs[i]) { errno = ENOENT; dir_closes++; return NULL; }
    opened.index = i;
    opened.next = 0;
    return (DIR *)&opened;
}

static struct dirent *test_readdir( DIR *handle )
{
    struct test_dir *dir = (struct test_dir *)handle;
    const char *parent = card[dir->index];
    size_t len = strlen( parent );

    if (parent[len - 1] == '/') len--;
    while (dir->next < card_count)
    {
        const char *path = card[dir->next++];
        if (strncmp( path, parent, len ) || path[len] != '/' || !path[len + 1] || strchr( path + len + 1, '/' )) continue;
        snprintf( dir->de.d_name, sizeof(dir->de.d_name), "%s", path + len + 1 );
        return &dir->de;
    }
    return NULL;
}

static int test_closedir( DIR *handle ) { (void)handle; dir_closes++; return 0; }

static NTSTATUS errno_to_status( int err ) { return err == ENOENT ? STATUS_OBJECT_NAME_NOT_FOUND : 0xc0000001u; }

static WCHAR towlower( WCHAR c ) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

static int wcsnicmp( const WCHAR *a, const WCHAR *b, int n )
{
    for (; n > 0; n--, a++, b++) if (towlower( *a ) != towlower( *b )) return towlower( *a ) - towlower( *b );
    return 0;
}

static const WCHAR *wcschr( const WCHAR *s, WCHAR c )
{
    for (; *s; s++) if (*s == c) return s;
    return NULL;
}

/* UTF-8, as Horizon's ntdll writes names. */
static int ntdll_wcstoumbs( const WCHAR *src, int len, char *dst, int size, BOOL strict )
{
    int i, out = 0;
    (void)strict;
    for (i = 0; i < len; i++)
    {
        if (src[i] < 0x80) { if (out + 1 > size) return -1; dst[out++] = (char)src[i]; }
        else { if (out + 2 > size) return -1; dst[out++] = 0xc0 | (src[i] >> 6); dst[out++] = 0x80 | (src[i] & 0x3f); }
    }
    return out;
}

static int ntdll_umbstowcs( const char *src, int len, WCHAR *dst, int size )
{
    int i, out = 0;
    for (i = 0; i < len && out < size; i++)
    {
        unsigned char c = src[i];
        if (c < 0x80) dst[out++] = c;
        else { dst[out++] = ((c & 0x1f) << 6) | (src[i + 1] & 0x3f); i++; }
    }
    return out;
}

#define fstatat test_fstatat
#define openat test_openat
#define fdopendir test_fdopendir
#define readdir test_readdir
#define close test_close
#define opendir test_opendir
#define closedir test_closedir

@INVALID@

@HASHED@

@LEGAL@

@CASE@

static BOOLEAN get_dir_case_sensitivity( int root_fd, const char *dir )
{
    return get_dir_case_sensitivity_stat( root_fd, dir );
}

@FIND@

static NTSTATUS lookup( int root_fd, const char *dir, const char *name, char *out )
{
    WCHAR wname[64];
    int len = ntdll_umbstowcs( name, strlen( name ), wname, 64 );
    snprintf( out, 1024, "%s", dir );
    return find_file_in_dir( root_fd, out, strlen( dir ), wname, len, FALSE );
}

/* The short name GetShortPathName gives out for a long one. */
static const char *short_name( const char *name )
{
    static char text[16];
    WCHAR wname[64], out[13];
    int len = ntdll_umbstowcs( name, strlen( name ), wname, 64 ), i;

    len = hash_short_file_name( wname, len, out );
    for (i = 0; i < len; i++) text[i] = out[i] >= 'a' && out[i] <= 'z' ? out[i] - 32 : out[i];
    text[len] = 0;
    return text;
}

static void add( const char *path, int is_dir ) { card_dirs[card_count] = is_dir; card[card_count++] = path; }

#define DATA "sdmc:/Roms/Windows/Doom 3/base"

int main(void)
{
    char path[1024], name[16];
    unsigned int i;

    add( "sdmc:/", 1 ); add( "sdmc:/switch", 1 ); add( "sdmc:/switch/", 1 ); add( "sdmc:/switch/other long name.txt", 0 );
    add( "sdmc:/Roms", 1 ); add( "sdmc:/Program Files", 1 ); add( "sdmc:/Roms/Windows", 1 );
    add( "sdmc:/Roms/Windows/Doom 3", 1 ); add( DATA, 1 ); add( DATA "/pak000.pk4", 0 );
    add( DATA "/savegames folder", 1 ); add( DATA "/a long name.cfg", 0 );

    /* A file Doom 3 looks for beside its archives, and the reparse point after it. */
    for (i = 0; i < 100; i++)
    {
        assert( lookup( AT_FDCWD, DATA, "textures.lwo", path ) == STATUS_OBJECT_NAME_NOT_FOUND );
        assert( !strcmp( path, DATA ) );
        assert( lookup( AT_FDCWD, DATA, "textures.lwo?", path ) == STATUS_OBJECT_NAME_NOT_FOUND );
        assert( !strcmp( path, DATA ) );
    }
    printf( "200 names that are not there: %u stats, %u opens of a directory as a file, %u directories read\n",
            stats, file_opens, dir_opens );
    assert( stats == 200 && !file_opens && !dir_opens );

    /* Another case: the stat finds it. */
    assert( lookup( AT_FDCWD, DATA, "PAK000.PK4", path ) == STATUS_SUCCESS && !strcmp( path, DATA "/PAK000.PK4" ) );
    assert( !file_opens && !dir_opens );

    /* Names given out for long ones, a file's and a directory's, in either case. */
    strcpy( name, short_name( "a long name.cfg" ) );
    printf( "a long name.cfg is %s\n", name );
    assert( strlen( name ) == 12 && name[4] == '~' );
    assert( lookup( AT_FDCWD, DATA, name, path ) == STATUS_SUCCESS && !strcmp( path, DATA "/a long name.cfg" ) );
    name[0] += 32;
    assert( lookup( AT_FDCWD, DATA, name, path ) == STATUS_SUCCESS && !strcmp( path, DATA "/a long name.cfg" ) );
    strcpy( name, short_name( "savegames folder" ) );
    assert( lookup( AT_FDCWD, DATA, name, path ) == STATUS_SUCCESS && !strcmp( path, DATA "/savegames folder" ) );
    assert( dir_opens == 3 && dir_closes == 3 && !file_opens );
    /* In the root of the card, whose path ends with the colon. */
    strcpy( name, short_name( "Program Files" ) );
    assert( lookup( AT_FDCWD, "sdmc:", name, path ) == STATUS_SUCCESS && !strcmp( path, "sdmc:/Program Files" ) );
    assert( dir_opens == 4 && dir_closes == 4 );
    strcpy( name, short_name( "other long name.txt" ) );
    assert( lookup( AT_FDCWD, "sdmc:", name, path ) == STATUS_OBJECT_NAME_NOT_FOUND && !strcmp( path, "sdmc:" ) );
    /* One nothing has, one in a directory that is not there, and relative to a descriptor. */
    assert( lookup( AT_FDCWD, DATA, "NONE~ABC", path ) == STATUS_OBJECT_NAME_NOT_FOUND && !strcmp( path, DATA ) );
    assert( lookup( AT_FDCWD, "sdmc:/nothing", "NONE~ABC", path ) == STATUS_OBJECT_NAME_NOT_FOUND );
    assert( !strcmp( path, "sdmc:/nothing" ) );
    i = dir_opens;
    assert( lookup( 7, "base", "NONE~ABC", path ) == STATUS_OBJECT_NAME_NOT_FOUND && dir_opens == i );
    assert( dir_opens == dir_closes && !file_opens );
    return 0;
}
'''


def build(name, find_text, case_text):
    code = (HARNESS.replace('@CHARS@', chars).replace('@INVALID@', invalid).replace('@HASHED@', hashed)
            .replace('@LEGAL@', legal).replace('@CASE@', case_text).replace('@FIND@', find_text))
    (work / f'{name}.c').write_text(code)
    cc = os.environ.get('CC') or shutil.which('clang') or 'cc'
    built = subprocess.run([cc, '-std=gnu11', '-O1', '-g', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
                            '-Wno-unused-parameter', '-Wno-sign-compare', '-Wno-unused-variable',
                            '-Wno-builtin-macro-redefined', '-fno-builtin', '-fsanitize=address,undefined',
                            str(work / f'{name}.c'), '-o', str(work / name)], capture_output=True, text=True)
    assert built.returncode == 0, built.stderr
    return work / name


def run(binary):
    return subprocess.run([str(binary)], capture_output=True, text=True, timeout=60)


def swap(text, old, new):
    assert text.count(old) == 1, old
    return text.replace(old, new)


work = Path(tempfile.mkdtemp(prefix='find-file-in-dir-'))
try:
    result = run(build('find_file', find, case))
    print(result.stdout, end='')
    assert result.returncode == 0, result.stdout + result.stderr

    keeps = swap(case, '    return FALSE;\n#else\n    return TRUE;', '    return TRUE;\n#else\n    return TRUE;')
    mutants = {
        'every directory keeps case': (find, keeps),
        'a directory opened as a file': (swap(find, '#ifdef __SWITCH__\n    /* newlib opens',
                                              '#ifdef __NEVER__\n    /* newlib opens').replace(
                                                  '#ifndef __SWITCH__\n    int fd;', '#ifndef __NEVER__\n    int fd;'), case),
        'the root taken from the current directory': (swap(find, "if (pos > 1 && unix_name[pos - 2] == ':')", 'if (0)'), case),
        'a descriptor taken for the whole path': (swap(find, 'if (root_fd != AT_FDCWD) goto not_found;', ''), case),
        'short names not looked for': (swap(find, 'if (!is_name_8_dot_3 && !get_dir_case', 'if (!get_dir_case'), case),
    }
    for name, (find_text, case_text) in mutants.items():
        assert run(build('mutant', find_text, case_text)).returncode, f'mutant survived: {name}'
        print(f'mutant fails as it should: {name}')
finally:
    shutil.rmtree(work, ignore_errors=True)
print('check_find_file_in_dir: ok')
