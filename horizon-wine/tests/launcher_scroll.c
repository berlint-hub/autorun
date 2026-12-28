/* Host test for the launcher's lists and drawing (source/launcher_ui.c): how a
 * list scrolls, long names, clipping and pictures with rounded corners.
 *   launcher_scroll FONT.ttf */
#include <assert.h>
#include <unistd.h>
#include <SDL.h>

static Uint32 text_ticks;
static Uint32 test_ticks(void) { return text_ticks; }
#define SDL_GetTicks test_ticks

#include "../source/launcher_ui.c"

static void test_text_clip( const char *font_path )
{
    struct ui ui = { .animations = 1 };
    SDL_Surface *surface;
    SDL_Rect clip = {40, 30, 80, 10}, restored;
    const char *text = "MMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMM";
    Uint32 black;
    int x, y, drawn = 0;

    assert( !SDL_Init( SDL_INIT_VIDEO ) && !TTF_Init() );
    surface = SDL_CreateRGBSurfaceWithFormat( 0, 256, 128, 32, SDL_PIXELFORMAT_ARGB8888 );
    assert( surface );
    ui.renderer = SDL_CreateSoftwareRenderer( surface );
    ui.normal = TTF_OpenFont( font_path, 20 );
    assert( ui.renderer && ui.normal );
    SDL_SetRenderDrawColor( ui.renderer, 0, 0, 0, 255 );
    SDL_RenderClear( ui.renderer );
    SDL_RenderSetClipRect( ui.renderer, &clip );
    ui_text_fit( &ui, ui.normal, 10, 20, 160, text, (SDL_Color){255, 255, 255, 255}, 1 );
    SDL_RenderGetClipRect( ui.renderer, &restored );
    assert( SDL_RenderIsClipEnabled( ui.renderer ) && SDL_RectEquals( &clip, &restored ) );
    SDL_RenderPresent( ui.renderer );
    black = SDL_MapRGBA( surface->format, 0, 0, 0, 255 );
    for (y = 0; y < surface->h; y++)
        for (x = 0; x < surface->w; x++)
        {
            Uint32 pixel = *(Uint32 *)((char *)surface->pixels + y * surface->pitch + x * 4);

            if (x < clip.x || x >= clip.x + clip.w || y < clip.y || y >= clip.y + clip.h)
                assert( pixel == black );
            else drawn += pixel != black;
        }
    assert( drawn );
    ui_text_fit( &ui, ui.normal, 10, 70, 160, text, (SDL_Color){255, 255, 255, 255}, 1 );
    SDL_RenderGetClipRect( ui.renderer, &restored );
    assert( SDL_RenderIsClipEnabled( ui.renderer ) && SDL_RectEquals( &clip, &restored ) );
    SDL_RenderSetClipRect( ui.renderer, NULL );
    ui_text_fit( &ui, ui.normal, 10, 20, 160, text, (SDL_Color){255, 255, 255, 255}, 1 );
    assert( !SDL_RenderIsClipEnabled( ui.renderer ) );
    {
        const char *name = "A runtime name wider than its menu";
        size_t size = surface->h * surface->pitch;
        void *first = malloc( size );
        assert( first && ui_text_width( &ui, ui.normal, name ) > 160 );
        for (int selected = 0; selected <= 1; selected++)
            for (int frame = 0; frame < 2; frame++)
            {
                text_ticks = frame ? 1900 : 0;
                ui.scrolling_text = 0;
                SDL_SetRenderDrawColor( ui.renderer, 0, 0, 0, 255 );
                SDL_RenderClear( ui.renderer );
                ui_text_fit( &ui, ui.normal, 10, 20, 160, name, (SDL_Color){255, 255, 255, 255}, selected );
                SDL_RenderPresent( ui.renderer );
                assert( ui.scrolling_text == selected );
                if (!frame) memcpy( first, surface->pixels, size );
                else assert( !!memcmp( first, surface->pixels, size ) == selected );
            }
        free( first );
    }
    ui_quit( &ui );
    SDL_FreeSurface( surface );
}

/* A picture with rounded corners is drawn at every height: one as low as its two
 * corners has no rows between them, and drawing it never came to an end. */
static void test_rounded_heights(void)
{
    struct ui ui = { .animations = 1 };
    SDL_Surface *surface = SDL_CreateRGBSurfaceWithFormat( 0, 64, 96, 32, SDL_PIXELFORMAT_ARGB8888 );
    static Uint32 white[112 * 160];
    SDL_Texture *texture;
    int height, radius, y;

    assert( !SDL_Init( SDL_INIT_VIDEO ) );
    assert( surface && (ui.renderer = SDL_CreateSoftwareRenderer( surface )) );
    /* Larger than what is drawn: SDL's software renderer leaves out a row that
     * less than one of the picture's falls on. */
    memset( white, 0xff, sizeof(white) );
    assert( (texture = SDL_CreateTexture( ui.renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, 112, 160 )) );
    assert( !SDL_UpdateTexture( texture, NULL, white, 112 * 4 ) );
    alarm( 30 );
    for (radius = 1; radius <= 26; radius += 5)
        for (height = 1; height <= 80; height++)
        {
            SDL_SetRenderDrawColor( ui.renderer, 0, 0, 0, 255 );
            SDL_RenderClear( ui.renderer );
            ui_rounded_texture( &ui, texture, NULL, (SDL_Rect){ 4, 8, 56, height }, radius,
                                (SDL_Color){ 255, 255, 255, 255 } );
            SDL_RenderPresent( ui.renderer );
            /* The middle column is whole: every row once, none past the ends. */
            for (y = 0; y < surface->h; y++)
            {
                Uint32 pixel = *(Uint32 *)((char *)surface->pixels + y * surface->pitch + 32 * 4) & 0xffffff;

                assert( pixel == (y >= 8 && y < 8 + height ? 0xffffff : 0) );
            }
        }
    alarm( 0 );
    SDL_DestroyTexture( texture );
    SDL_DestroyRenderer( ui.renderer );
    SDL_FreeSurface( surface );
    SDL_Quit();
}

int main( int argc, char **argv )
{
    struct ui ui = { .animations = 1 };
    struct ui_list list = {0}, other;
    float before;

    assert( scroll_list( &ui, &list, 20, 5, 100, 1000 ) );
    list.selection = 3;
    assert( scroll_list( &ui, &list, 20, 5, 100, 1100 ) && !list.top );
    list.selection = 4;
    assert( !scroll_list( &ui, &list, 20, 5, 100, 1200 ) );
    assert( list.top == 1 && list.scroll == 0 );
    other = list;
    scroll_list( &ui, &list, 20, 5, 100, 1216 );
    scroll_list( &ui, &list, 20, 5, 100, 1232 );
    scroll_list( &ui, &other, 20, 5, 100, 1232 );
    assert( fabsf( list.scroll - other.scroll ) < 0.01f );
    assert( list.scroll > 0 && list.scroll < 100 && ui.busy_until >= 1264 );
    assert( (450 - LIST_TOP + (int)lroundf( list.scroll )) / 100 == 3 );
    assert( scroll_list( &ui, &list, 20, 5, 100, 1200 + FADE_MS ) && list.scroll == 100 );

    list.selection = 5;
    assert( !scroll_list( &ui, &list, 20, 5, 100, 100000 ) && list.scroll == 100 );
    scroll_list( &ui, &list, 20, 5, 100, 100064 );
    before = list.scroll;
    list.selection = 7;
    assert( !scroll_list( &ui, &list, 20, 5, 100, 100064 ) );
    assert( list.scroll == before && list.top == 4 );
    scroll_list( &ui, &list, 20, 5, 100, 100128 );
    assert( list.scroll > before && list.scroll < 400 );
    list.selection = 0;
    before = list.scroll;
    assert( !scroll_list( &ui, &list, 20, 5, 100, 100128 ) && list.scroll == before );
    assert( scroll_list( &ui, &list, 20, 5, 100, 100128 + FADE_MS ) && list.scroll == 0 );

    list.selection = 8;
    scroll_list( &ui, &list, 9, 5, 100, 101000 );
    assert( scroll_list( &ui, &list, 9, 5, 100, 101000 + FADE_MS ) );
    assert( list.top == 4 && list.scroll == 400 );
    list.selection = 3;
    assert( scroll_list( &ui, &list, 4, 5, 100, 102000 ) );
    assert( !list.top && list.scroll == 0 );

    ui.animations = 0;
    list.selection = 10;
    assert( scroll_list( &ui, &list, 20, 8, 58, 102000 ) );
    assert( list.top == 4 && list.scroll == 4 * 58 );
    ui.animations = 1;
    list = (struct ui_list){0};
    scroll_list( &ui, &list, 20, 5, 100, 0xffffff00u );
    list.selection = 4;
    assert( !scroll_list( &ui, &list, 20, 5, 100, 0xfffffff0u ) );
    assert( scroll_list( &ui, &list, 20, 5, 100, 0x90 ) && list.scroll == 100 );

    list = (struct ui_list){ .selection = 3, .top = 1 };
    assert( scroll_list( &ui, &list, 8, 5, 100, 2000 ) );
    assert( list.top == 1 && list.scroll == 100 );

    list = (struct ui_list){ .selection = 4, .top = 2 };
    assert( scroll_list( &ui, &list, 7, 5, 100, 2100 ) );
    assert( list.top == 2 && list.scroll == 200 );
    assert( LIST_TOP + (list.selection + 1) * SET_ROW_H - list.scroll - 6 + 3 * 48 + 16 <= 720 - 58 );
    assert( scroll_list( &ui, &list, 5, 5, 100, 2200 ) && list.scroll == 0 );

    list = (struct ui_list){ .selection = 7, .top = 4 };
    assert( scroll_list( &ui, &list, 20, 5, 100, 3000 ) );
    list.selection = 5;
    assert( scroll_list( &ui, &list, 20, 5, 100, 3100 ) && list.top == 4 );
    list.selection = 4;
    assert( !scroll_list( &ui, &list, 20, 5, 100, 3200 ) );
    assert( list.top == 3 && list.scroll == 400 );
    scroll_list( &ui, &list, 20, 5, 100, 3232 );
    assert( list.scroll > 300 && list.scroll < 400 );
    assert( scroll_list( &ui, &list, 20, 5, 100, 3200 + FADE_MS ) && list.scroll == 300 );
    list.selection = 1;
    scroll_list( &ui, &list, 20, 5, 100, 3400 );
    assert( scroll_list( &ui, &list, 20, 5, 100, 3400 + FADE_MS ) && !list.top );
    list.selection = 0;
    assert( scroll_list( &ui, &list, 20, 5, 100, 3600 ) && list.scroll == 0 );

    list = (struct ui_list){ .selection = 4, .top = 4 };
    assert( scroll_list( &ui, &list, 20, 2, 48, 4000 ) && list.top == 4 );
    assert( scroll_list( &ui, &list, 20, 2, 48, 4016 ) && list.top == 4 );
    list.selection = 5;
    assert( scroll_list( &ui, &list, 20, 2, 48, 4032 ) && list.top == 4 );
    ui.height = 720;
    for (int count = 1; count <= 5; count++)
    {
        list = (struct ui_list){ .selection = 7, .scroll = 300, .scroll_target = 300, .started_scroll = 1 };
        int target = dropdown_scroll( &ui, &list, count );
        assert( target >= 300 );
        assert( LIST_TOP + (list.selection + 1) * SET_ROW_H - target - 6 + count * 48 + 16 == ui.height - 58 );
        assert( !scroll_to( &ui, &list, target, 5000 ) );
        assert( scroll_to( &ui, &list, target, 5000 + FADE_MS ) && list.scroll == target );
    }
    list = (struct ui_list){ .selection = 1, .scroll_target = 0 };
    assert( !dropdown_scroll( &ui, &list, 3 ) );
    assert( argc == 2 );
    test_text_clip( argv[1] );
    test_rounded_heights();
    puts( "launcher scrolling: timing, bounds, lookahead, retargeting, hit positions, clipping, selected runtime names "
          "and rounded pictures of every height passed" );
    return 0;
}
