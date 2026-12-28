/* Texts of several alphabets (source/carafe_text.c): each run is drawn in the
 * console's font that has its letters, and a font a text being drawn still
 * points at is not closed to make room for the next one.
 *
 * The fonts are stand-ins, one letter of the alphabet for each of the five
 * faces; the address sanitizer sees one used after it is closed.
 * Built by tests/check_controls_menu.py. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <switch.h>

#define plInitialize test_plInitialize
#define plGetSharedFontByType test_plGetSharedFontByType
#define CONTROLS_TEST_SDL_TTF_H
#include <SDL.h>

#define SDL_RWFromConstMem test_RWFromConstMem
#define SDL_CreateRGBSurfaceWithFormat test_CreateRGBSurfaceWithFormat
#define SDL_ConvertSurfaceFormat test_ConvertSurfaceFormat
#define SDL_FreeSurface test_FreeSurface

typedef struct { uint32_t letters; int size; } TTF_Font;
#define TTF_STYLE_BOLD 1

static uint32_t faces[5];
static int opened, closed;

static Result test_plInitialize( PlServiceType type ) { (void)type; return 0; }

static Result test_plGetSharedFontByType( PlFontData *data, PlSharedFontType type )
{
    /* Three-byte letters of the private area: face n has U+E0n0 to U+E0nF. */
    faces[type] = 0xe000 + type * 16;
    data->address = &faces[type];
    data->size = sizeof(faces[type]);
    return 0;
}

static SDL_RWops *test_RWFromConstMem( const void *data, int size )
{
    (void)size;
    return (SDL_RWops *)data;
}

static SDL_Surface *surface( int w, int h )
{
    SDL_Surface *s = calloc( 1, sizeof(*s) );
    assert( s && w > 0 && h > 0 );
    s->w = w;
    s->h = h;
    s->pitch = w * 4;
    s->pixels = calloc( h, s->pitch );
    assert( s->pixels );
    return s;
}

static SDL_Surface *test_CreateRGBSurfaceWithFormat( Uint32 flags, int w, int h, int depth, Uint32 format )
{
    (void)flags; (void)depth; (void)format;
    return surface( w, h );
}

static SDL_Surface *test_ConvertSurfaceFormat( SDL_Surface *s, Uint32 format, Uint32 flags )
{
    (void)format; (void)flags;
    return surface( s->w, s->h );
}

static void test_FreeSurface( SDL_Surface *s )
{
    free( s->pixels );
    free( s );
}

static TTF_Font *TTF_OpenFontRW( SDL_RWops *data, int close, int size )
{
    TTF_Font *font = malloc( sizeof(*font) );
    (void)close;
    assert( font );
    font->letters = *(const uint32_t *)(const void *)data;
    font->size = size;
    opened++;
    return font;
}

static void TTF_CloseFont( TTF_Font *font ) { closed++; free( font ); }
static void TTF_SetFontStyle( TTF_Font *font, int style ) { (void)style; assert( font->size ); }
static int TTF_GlyphIsProvided32( TTF_Font *font, uint32_t point ) { return point / 16 == font->letters / 16; }
static int TTF_FontAscent( TTF_Font *font ) { return font->size; }
static int TTF_FontHeight( TTF_Font *font ) { return font->size + 4; }

static int TTF_SizeUTF8( TTF_Font *font, const char *text, int *w, int *h )
{
    *w = (int)strlen( text ) * font->size;
    *h = font->size;
    return 0;
}

static SDL_Surface *TTF_RenderUTF8_Blended( TTF_Font *font, const char *text, SDL_Color color )
{
    (void)color;
    return surface( (int)strlen( text ) * font->size, font->size + 4 );
}

#include "../source/carafe_text.c"

CarafeLanguage carafeLanguage(void) { return CarafeLanguageEn; }

/* The letter that only this face has. */
static void letter( char *text, int face )
{
    unsigned int point = 0xe000 + face * 16;
    size_t length = strlen( text );

    text[length] = (char)(0xe0 | point >> 12);
    text[length + 1] = (char)(0x80 | (point >> 6 & 63));
    text[length + 2] = (char)(0x80 | (point & 63));
    text[length + 3] = 0;
}

int main(void)
{
    uint32_t standard = 0xe0f0;
    unsigned int seed = 1;

    for (int i = 0; i < 4000; i++)
    {
        TTF_Font *primary;
        SDL_Surface *drawn;
        char text[64] = "";
        int letters, size, bold;

        seed = seed * 1103515245 + 12345;
        size = 10 + (seed >> 16) % 6;
        bold = seed >> 24 & 1;
        letters = 1 + (seed >> 20) % 8;
        for (int j = 0; j < letters; j++)
        {
            seed = seed * 1103515245 + 12345;
            letter( text, (seed >> 16) % 5 );
        }
        primary = TTF_OpenFontRW( (SDL_RWops *)&standard, 1, size );
        assert( carafeTextMeasure( primary, size, bold, text ) == letters * 3 * size );
        drawn = carafeTextRender( primary, size, bold, text );
        assert( drawn && drawn->w == letters * 3 * size && drawn->h == size + 4 );
        test_FreeSurface( drawn );
        TTF_CloseFont( primary );
    }
    carafeTextRelease();
    assert( opened == closed && opened > 4000 + 60 );
    printf( "texts of several alphabets: %d fonts opened, none used after it was closed\n", opened );
    return 0;
}
