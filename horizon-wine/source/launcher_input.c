#include <math.h>
#include "launcher.h"
#include "launcher_input.h"
#include "input_presets.h"
#include "launcher_image.h"
#include "launcher_icons.h"

extern const unsigned char wine_nx_joycons[];
extern const size_t wine_nx_joycons_size;

struct input_art
{
    SDL_Texture *joycons, *pad[24], *mouse[4], *arrow;
};

static void glyph( struct ui *ui, SDL_Texture *texture, SDL_Rect rect, SDL_Color color )
{
    if (!texture) return;
    SDL_SetTextureColorMod( texture, color.r, color.g, color.b );
    SDL_SetTextureAlphaMod( texture, color.a );
    SDL_RenderCopy( ui->renderer, texture, NULL, &rect );
}

static int output_icon( unsigned int code )
{
    static const int face[] = {1, 0, 3, 2};
    return code <= 4 ? face[code - 1] : (int)code - 1;
}

struct keycap { unsigned short code; const char *label; float x, y, w, h; };
static const struct keycap keyboard[] =
{
    {0x1b,"Esc",0,0,1,1}, {0x70,"F1",2,0,1,1}, {0x71,"F2",3,0,1,1}, {0x72,"F3",4,0,1,1},
    {0x73,"F4",5,0,1,1}, {0x74,"F5",6.5,0,1,1}, {0x75,"F6",7.5,0,1,1}, {0x76,"F7",8.5,0,1,1},
    {0x77,"F8",9.5,0,1,1}, {0x78,"F9",11,0,1,1}, {0x79,"F10",12,0,1,1}, {0x7a,"F11",13,0,1,1}, {0x7b,"F12",14,0,1,1},
    {0xc0,"`",0,1.3,1,1}, {0x31,"1",1,1.3,1,1}, {0x32,"2",2,1.3,1,1}, {0x33,"3",3,1.3,1,1},
    {0x34,"4",4,1.3,1,1}, {0x35,"5",5,1.3,1,1}, {0x36,"6",6,1.3,1,1}, {0x37,"7",7,1.3,1,1},
    {0x38,"8",8,1.3,1,1}, {0x39,"9",9,1.3,1,1}, {0x30,"0",10,1.3,1,1}, {0xbd,"-",11,1.3,1,1},
    {0xbb,"=",12,1.3,1,1}, {0x08,"Back",13,1.3,2,1},
    {0x09,"Tab",0,2.3,1.5,1}, {0x51,"Q",1.5,2.3,1,1}, {0x57,"W",2.5,2.3,1,1},
    {0x45,"E",3.5,2.3,1,1}, {0x52,"R",4.5,2.3,1,1}, {0x54,"T",5.5,2.3,1,1},
    {0x59,"Y",6.5,2.3,1,1}, {0x55,"U",7.5,2.3,1,1}, {0x49,"I",8.5,2.3,1,1},
    {0x4f,"O",9.5,2.3,1,1}, {0x50,"P",10.5,2.3,1,1}, {0xdb,"[",11.5,2.3,1,1},
    {0xdd,"]",12.5,2.3,1,1}, {0xdc,"\\",13.5,2.3,1.5,1},
    {0x14,"Caps",0,3.3,1.75,1}, {0x41,"A",1.75,3.3,1,1}, {0x53,"S",2.75,3.3,1,1},
    {0x44,"D",3.75,3.3,1,1}, {0x46,"F",4.75,3.3,1,1}, {0x47,"G",5.75,3.3,1,1},
    {0x48,"H",6.75,3.3,1,1}, {0x4a,"J",7.75,3.3,1,1}, {0x4b,"K",8.75,3.3,1,1},
    {0x4c,"L",9.75,3.3,1,1}, {0xba,";",10.75,3.3,1,1}, {0xde,"'",11.75,3.3,1,1}, {0x0d,"Enter",12.75,3.3,2.25,1},
    {0xa0,"Shift",0,4.3,2.25,1}, {0x5a,"Z",2.25,4.3,1,1}, {0x58,"X",3.25,4.3,1,1},
    {0x43,"C",4.25,4.3,1,1}, {0x56,"V",5.25,4.3,1,1}, {0x42,"B",6.25,4.3,1,1},
    {0x4e,"N",7.25,4.3,1,1}, {0x4d,"M",8.25,4.3,1,1}, {0xbc,",",9.25,4.3,1,1},
    {0xbe,".",10.25,4.3,1,1}, {0xbf,"/",11.25,4.3,1,1}, {0xa1,"Shift",12.25,4.3,2.75,1},
    {0xa2,"Ctrl",0,5.3,1.5,1}, {0x5b,"Win",1.5,5.3,1.25,1}, {0xa4,"Alt",2.75,5.3,1.25,1},
    {0x20,"Space",4,5.3,6,1}, {0xa5,"Alt",10,5.3,1.25,1}, {0x5c,"Win",11.25,5.3,1.25,1},
    {0x5d,"Menu",12.5,5.3,1.25,1}, {0xa3,"Ctrl",13.75,5.3,1.25,1},
    {0x2c,"Prt",15.5,0,1,1}, {0x91,"Scr",16.5,0,1,1}, {0x13,"Pse",17.5,0,1,1},
    {0x2d,"Ins",15.5,1.3,1,1}, {0x24,"Home",16.5,1.3,1,1}, {0x21,"PgUp",17.5,1.3,1,1},
    {0x2e,"Del",15.5,2.3,1,1}, {0x23,"End",16.5,2.3,1,1}, {0x22,"PgDn",17.5,2.3,1,1},
    {0x26,"Up",16.5,4.3,1,1}, {0x25,"Left",15.5,5.3,1,1}, {0x28,"Down",16.5,5.3,1,1}, {0x27,"Right",17.5,5.3,1,1},
    {0x90,"Num",19,1.3,1,1}, {0x6f,"/",20,1.3,1,1}, {0x6a,"*",21,1.3,1,1}, {0x6d,"-",22,1.3,1,1},
    {0x67,"7",19,2.3,1,1}, {0x68,"8",20,2.3,1,1}, {0x69,"9",21,2.3,1,1}, {0x6b,"+",22,2.3,1,2},
    {0x64,"4",19,3.3,1,1}, {0x65,"5",20,3.3,1,1}, {0x66,"6",21,3.3,1,1},
    {0x61,"1",19,4.3,1,1}, {0x62,"2",20,4.3,1,1}, {0x63,"3",21,4.3,1,1},
    {0x60,"0",19,5.3,2,1}, {0x6e,".",21,5.3,1,1},
    {INPUT_NUMPAD_ENTER,"Ent",22,4.3,1,2},
};
#define KEYCAP_COUNT ((int)(sizeof(keyboard) / sizeof(keyboard[0])))
static const unsigned short mouse_codes[] =
    { INPUT_MOUSE_LEFT, INPUT_MOUSE_RIGHT, INPUT_MOUSE_MIDDLE,
      INPUT_MOUSE_UP, INPUT_MOUSE_DOWN, INPUT_MOUSE_MOVE_LEFT, INPUT_MOUSE_MOVE_RIGHT,
      INPUT_WHEEL_UP, INPUT_WHEEL_DOWN, INPUT_WHEEL_LEFT, INPUT_WHEEL_RIGHT };
#define MOUSE_TARGET_COUNT ((int)(sizeof(mouse_codes) / sizeof(mouse_codes[0])))

static int has_code( const struct input_binding *binding, unsigned int code )
{
    for (unsigned int i = 0; i < binding->count; i++) if (binding->code[i] == code) return 1;
    return 0;
}

static int inside( SDL_Rect r, int x, int y )
{
    return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
}

static void cap( struct ui *ui, SDL_Rect r, const char *label, int active, int selected, int small )
{
    ui_rounded( ui, r.x, r.y, r.w, r.h, 6, active ? ui->selection : ui->card );
    if (selected) ui_outline( ui, r.x - 2, r.y - 2, r.w + 4, r.h + 4, 8, 2, ui->focus );
    TTF_Font *font = small ? ui->small : ui->normal;
    int width = ui_text_width( ui, font, label ), height = TTF_FontHeight( font );
    float scale = fminf( 1, fminf( (r.w - 5.0f) / (width ? width : 1), (r.h - 4.0f) / height ) );
    float sx, sy;
    SDL_RenderGetScale( ui->renderer, &sx, &sy );
    SDL_RenderSetScale( ui->renderer, sx * scale, sy * scale );
    ui_text( ui, font, (r.x + (r.w - width * scale) / 2) / scale,
             (r.y + (r.h - height * scale) / 2) / scale, label, active ? ui->background : ui->text );
    SDL_RenderSetScale( ui->renderer, sx, sy );
}

static SDL_Texture *load_joycons( struct ui *ui )
{
    struct launcher_icon icon = {0};
    SDL_Texture *texture = NULL;
    SDL_Surface *surface;
    if (!launcher_image_decode( wine_nx_joycons, wine_nx_joycons_size, &icon )) return NULL;
    surface = SDL_CreateRGBSurfaceWithFormatFrom( icon.data, icon.width, icon.height, 32,
                                                 icon.width * 4, SDL_PIXELFORMAT_RGBA32 );
    if (surface)
    {
        texture = SDL_CreateTextureFromSurface( ui->renderer, surface );
        SDL_FreeSurface( surface );
    }
    launcher_icon_free( &icon );
    if (texture) SDL_SetTextureScaleMode( texture, SDL_ScaleModeLinear );
    return texture;
}

static void load_art( struct ui *ui, struct input_art *art, int controller )
{
    static const struct launcher_svg_icon *const pad[] =
    {
        &icon_input_a, &icon_input_b, &icon_input_x, &icon_input_y,
        &icon_input_l, &icon_input_r, &icon_input_zl, &icon_input_zr,
        &icon_input_plus, &icon_input_minus, &icon_input_left_stick_click, &icon_input_right_stick_click,
        &icon_input_joycon_dpad_up, &icon_input_joycon_dpad_down, &icon_input_joycon_dpad_left, &icon_input_joycon_dpad_right,
        &icon_input_left_stick_up, &icon_input_left_stick_down, &icon_input_left_stick_left, &icon_input_left_stick_right,
        &icon_input_right_stick_up, &icon_input_right_stick_down, &icon_input_right_stick_left, &icon_input_right_stick_right
    };
    static const struct launcher_svg_icon *const mouse[] =
        { &icon_input_mouse, &icon_input_mouse_left, &icon_input_mouse_right, &icon_input_mouse_middle };
    memset( art, 0, sizeof(*art) );
    if (controller) art->joycons = load_joycons( ui );
    for (unsigned int i = 0; i < 24; i++)
    {
        int inset = i < 4 ? 96 : i < 10 ? 48 : 0;
        art->pad[i] = ui_svg_texture( ui, pad[i]->d, inset, inset, 512 - inset*2, 512 - inset*2, 96 );
    }
    if (!controller)
    {
        for (unsigned int i = 0; i < 4; i++)
            art->mouse[i] = ui_svg_texture( ui, mouse[i]->d, 0, 0, 160, 240, 320 );
        art->arrow = ui_svg_texture( ui, icon_input_wheel_arrow.d, 0, 0, 24, 24, 48 );
    }
}

static void free_art( struct input_art *art )
{
    if (art->joycons) SDL_DestroyTexture( art->joycons );
    for (unsigned int i = 0; i < 24; i++) if (art->pad[i]) SDL_DestroyTexture( art->pad[i] );
    for (unsigned int i = 0; i < 4; i++) if (art->mouse[i]) SDL_DestroyTexture( art->mouse[i] );
    if (art->arrow) SDL_DestroyTexture( art->arrow );
}

static void joycons( struct ui *ui, const struct input_art *art, int x, int y, float scale,
                     int source, SDL_Rect hits[16] )
{
    static const SDL_Rect parts[] = { {28,204,168,457}, {1084,204,168,457} };
    static const SDL_Rect places[] = { {18,67,103,280}, {242,67,103,280} };
    static const SDL_Rect buttons[] =
    {
        {305,131,22,22}, {284,151,22,22}, {284,110,22,22}, {263,131,22,22},
        {18,13,46,42}, {242,13,46,42}, {75,13,46,42}, {299,13,46,42},
        {260,91,18,18}, {86,92,18,14}, {45,121,44,44}, {273,196,44,44},
        {56,189,22,22}, {56,231,22,22}, {35,209,22,22}, {77,209,22,22}
    };
    int selected = source >= 16 && source < 20 ? 10 : source >= 20 && source < 24 ? 11 : source;
    if (!art->joycons) return;
    for (unsigned int i = 0; i < sizeof(parts)/sizeof(parts[0]); i++)
    {
        SDL_Rect dest = {x + places[i].x*scale, y + places[i].y*scale, places[i].w*scale, places[i].h*scale};
        SDL_RenderCopy( ui->renderer, art->joycons, &parts[i], &dest );
    }
    for (int i = 0; i < 16; i++)
    {
        const SDL_Rect *r = buttons + i;
        hits[i] = (SDL_Rect){x + r->x*scale, y + r->y*scale, r->w*scale, r->h*scale};
        if (i >= 4 && i <= 7)
            glyph( ui, art->pad[i], hits[i], i == selected ? ui->value : ui->dim );
        if (i == selected)
            ui_outline( ui, hits[i].x - 4, hits[i].y - 4, hits[i].w + 8, hits[i].h + 8,
                        i >= 4 && i <= 9 ? 6 : hits[i].w, 2, ui->selection );
    }
    if (source >= 16 && source < 24)
    {
        SDL_Rect r = hits[selected];
        int direction = (source - 16) % 4, cx = r.x + r.w/2, cy = r.y + r.h/2;
        cx += direction == 2 ? -r.w/3 : direction == 3 ? r.w/3 : 0;
        cy += direction == 0 ? -r.h/3 : direction == 1 ? r.h/3 : 0;
        ui_fill_circle( ui, cx, cy, 4, ui->selection );
    }
}

static void key_rects( SDL_Rect *rects, int x, int y, float unit )
{
    for (int i = 0; i < KEYCAP_COUNT; i++)
        rects[i] = (SDL_Rect){ x + keyboard[i].x*unit, y + keyboard[i].y*unit,
                              keyboard[i].w*unit - 3, keyboard[i].h*unit - 3 };
}

static void keyboard_draw( struct ui *ui, SDL_Rect *rects, const struct input_binding *binding, int selected )
{
    for (int i = 0; i < KEYCAP_COUNT; i++)
    {
        unsigned int code = keyboard[i].code;
        int active = has_code( binding, code );
        if (code == 0xa0 || code == 0xa2 || code == 0xa4) active |= has_code( binding, 0x10 + (code - 0xa0)/2 );
        cap( ui, rects[i], keyboard[i].label, active, selected == i, 1 );
    }
}

static void mouse_rects( SDL_Rect *r, int x, int y, int width )
{
    static const SDL_Rect parts[] =
        { {22,17,47,94}, {91,17,47,94}, {69,42,22,38},
          {69,132,22,22}, {69,190,22,22}, {40,161,22,22}, {98,161,22,22},
          {34,244,22,22}, {62,244,22,22}, {90,244,22,22}, {118,244,22,22} };
    float scale = width / 160.0f;
    for (int i = 0; i < MOUSE_TARGET_COUNT; i++)
        r[i] = (SDL_Rect){ x + parts[i].x*scale, y + parts[i].y*scale, parts[i].w*scale, parts[i].h*scale };
    r[MOUSE_TARGET_COUNT] = (SDL_Rect){x - width/4, y, width*3/2, width*3/2};
}

static void mouse_draw( struct ui *ui, const struct input_art *art, SDL_Rect *rects,
                        const struct input_binding *binding, int selected )
{
    static const int angles[] = {0, 180, 270, 90};
    glyph( ui, art->mouse[0], rects[MOUSE_TARGET_COUNT], ui->dim );
    for (int i = 0; i < MOUSE_TARGET_COUNT; i++)
    {
        int active = has_code(binding, mouse_codes[i]);
        SDL_Color color = active ? ui->selection : selected == i ? ui->dim : ui->card;
        if (i < 3) glyph( ui, art->mouse[i + 1], rects[MOUSE_TARGET_COUNT], color );
        else if (art->arrow)
        {
            if (active) ui_rounded( ui, rects[i].x - 2, rects[i].y - 2, rects[i].w + 4, rects[i].h + 4, 5, ui->selection );
            if (selected == i) ui_outline( ui, rects[i].x - 3, rects[i].y - 3, rects[i].w + 6, rects[i].h + 6, 5, 2, ui->dim );
            color = active ? ui->background : ui->dim;
            SDL_SetTextureColorMod( art->arrow, color.r, color.g, color.b );
            SDL_RenderCopyEx( ui->renderer, art->arrow, NULL, rects + i, angles[(i - 3)%4], NULL, SDL_FLIP_NONE );
        }
    }
    ui_text( ui, ui->small, rects[7].x - 66, rects[7].y, "Scroll", ui->dim );
}

static int neighbour( const SDL_Rect *rects, int count, int selected, int button )
{
    float x = rects[selected].x + rects[selected].w/2.0f, y = rects[selected].y + rects[selected].h/2.0f;
    float best = 1e30f;
    int next = selected;
    for (int i = 0; i < count; i++)
    {
        float dx = rects[i].x + rects[i].w/2.0f - x, dy = rects[i].y + rects[i].h/2.0f - y;
        float along = button == UI_LEFT ? -dx : button == UI_RIGHT ? dx : button == UI_UP ? -dy : dy;
        float across = button == UI_LEFT || button == UI_RIGHT ? fabsf(dy) : fabsf(dx);
        if (along < 2) continue;
        float score = along + across*4;
        if (score < best) { best = score; next = i; }
    }
    return next;
}

static int binding_dialog( struct ui *ui, const struct input_art *art, const char *heading, int source, int controller,
                           struct input_binding *binding, int *repeat )
{
    struct input_binding draft = *binding;
    /* No repeat to set (a shortcut's keys): no toggle. */
    int repeat_draft = repeat ? *repeat : 0, repeatable = !controller && repeat;
    struct ui_input input;
    SDL_Rect targets[KEYCAP_COUNT + MOUSE_TARGET_COUNT + 1], hits[16];
    int count = controller ? INPUT_PAD_TARGET_COUNT : KEYCAP_COUNT + MOUSE_TARGET_COUNT, selected = 0, result = 0;
    const SDL_Rect panel = {48,108,1184,512}, apply = {1040,555,156,43}, repeat_cap = {820,555,200,43};
    static const struct ui_hint hints[] = { {UI_A,"Add / remove"}, {UI_X,"Clear"}, {UI_PLUS,"Apply"}, {UI_B,"Cancel"} };
    static const struct ui_hint key_hints[] = { {UI_A,"Add / remove"}, {UI_X,"Clear"}, {UI_Y,"Repeat"}, {UI_PLUS,"Apply"}, {UI_B,"Cancel"} };
    if (controller)
        for (int i = 0; i < count; i++) targets[i] = (SDL_Rect){ 465 + (i%6)*121, 250 + (i/6)*69, 112, 60 };
    else
    {
        for (unsigned int i = 0; i < draft.count; i++)
            if (draft.code[i] >= 0x10 && draft.code[i] <= 0x12)
                draft.code[i] = 0xa0 + (draft.code[i] - 0x10)*2;
        key_rects( targets, 76, 264, 39 );
        mouse_rects( targets + KEYCAP_COUNT, 1032, 271, 151 );
    }
    ui_start_screen( ui );
    while (ui_begin_frame( ui ))
    {
        while (ui_poll( ui, &input ))
        {
            int toggle = input.button == UI_A;
            if (input.button == UI_B) goto done;
            if (input.button == UI_PLUS) { result = 1; goto done; }
            if (input.button == UI_X) { draft.count = 0; ui_sound( ui, LAUNCHER_SOUND_BACK ); }
            if (repeatable && input.button == UI_Y) { repeat_draft = !repeat_draft; ui_sound( ui, LAUNCHER_SOUND_ACCEPT ); }
            if (input.button == UI_LEFT || input.button == UI_RIGHT || input.button == UI_UP || input.button == UI_DOWN)
            {
                int next = neighbour( targets, count, selected, input.button );
                if (next != selected) ui_sound( ui, LAUNCHER_SOUND_MOVE );
                selected = next;
            }
            if (input.touch == UI_TOUCH_TAP)
            {
                if (inside( apply, input.x, input.y )) { result = 1; goto done; }
                if (repeatable && inside( repeat_cap, input.x, input.y ))
                { repeat_draft = !repeat_draft; ui_sound( ui, LAUNCHER_SOUND_ACCEPT ); }
                for (int i = 0; i < count; i++) if (inside( targets[i], input.x, input.y )) { selected = i; toggle = 1; }
            }
            if (toggle)
            {
                unsigned int code = controller ? selected + 1 : selected < KEYCAP_COUNT ? keyboard[selected].code :
                                                     mouse_codes[selected - KEYCAP_COUNT];
                unsigned int i;
                for (i = 0; i < draft.count; i++) if (draft.code[i] == code) break;
                if (i < draft.count)
                {
                    memmove( draft.code + i, draft.code + i + 1, (--draft.count - i)*sizeof(draft.code[0]) );
                    ui_sound( ui, LAUNCHER_SOUND_BACK );
                }
                else if (draft.count < INPUT_CHORD_MAX)
                {
                    draft.code[draft.count++] = code;
                    ui_sound( ui, LAUNCHER_SOUND_ACCEPT );
                }
                else ui_toast( ui, "A combination can contain up to four inputs", 1800 );
            }
        }
        ui_background( ui );
        ui_rounded( ui, panel.x, panel.y, panel.w, panel.h, 24, ui->panel );
        char label[192];
        ui_text( ui, ui->large, 76, 127, heading, ui->value );
        input_binding_label( &draft, controller, label, sizeof(label) );
        ui_rounded( ui, 76, 205, 1108, 41, 10, ui->background );
        ui_text_fit( ui, ui->normal, 90, 210, 1080, label, ui->value, 1 );
        if (controller)
        {
            joycons( ui, art, 118, 266, .75f, source, hits );
            for (int i = 0; i < count; i++)
            {
                SDL_Rect r = targets[i];
                int active = has_code(&draft, i + 1);
                ui_rounded( ui, r.x, r.y, r.w, r.h, 9, active ? ui->selection : ui->card );
                if (i == selected) ui_outline( ui, r.x - 2, r.y - 2, r.w + 4, r.h + 4, 10, 2, ui->dim );
                r.x += (r.w - 48)/2; r.y += (r.h - 48)/2; r.w = r.h = 48;
                glyph( ui, art->pad[output_icon(i + 1)], r, active ? ui->background : ui->text );
            }
        }
        else
        {
            keyboard_draw( ui, targets, &draft, selected );
            mouse_draw( ui, art, targets + KEYCAP_COUNT, &draft, selected - KEYCAP_COUNT );
        }
        if (repeatable) cap( ui, repeat_cap, repeat_draft ? "Repeat: on" : "Repeat: off", repeat_draft, 0, 0 );
        cap( ui, apply, "Apply", 1, 0, 0 );
        if (!repeatable) ui_footer( ui, hints, sizeof(hints)/sizeof(hints[0]) );
        else ui_footer( ui, key_hints, sizeof(key_hints)/sizeof(key_hints[0]) );
        ui_fade( ui ); ui_present( ui ); ui_wait( ui );
    }
done:
    if (result) { *binding = draft; if (repeat) *repeat = repeat_draft; }
    ui_start_screen( ui );
    return result;
}

static int load_profile( const char *root, const char *program, int auto_keyboard,
                         struct input_profile *profile, struct launcher_kv *kv, char *path, size_t size )
{
    return program ? input_profile_program( root, program, auto_keyboard, profile, kv, path, size ) :
                     input_profile_global( root, auto_keyboard, profile, kv, path, size );
}

void launcher_input_remap( struct ui *ui, const char *root, const char *program, const char *title,
                           int keyboard_auto, int controller )
{
    struct input_profile profile;
    struct launcher_kv kv;
    struct ui_input input;
    char path[768];
    int selected = 0, top = 0, count = INPUT_SOURCE_COUNT;
    float scroll = 0;
    Uint32 previous = SDL_GetTicks();
    SDL_Rect joy_hits[16] = {{0}}, key_hits[KEYCAP_COUNT], mouse_hits[MOUSE_TARGET_COUNT + 1];
    struct input_art art;
    static const struct ui_hint hints[] = { {UI_A,"Change"}, {UI_X,"Clear"}, {UI_Y,"Reset"}, {UI_B,"Back"} };
    load_art( ui, &art, controller );
    key_rects( key_hits, 69, 207, 20 );
    mouse_rects( mouse_hits, 359, 355, 137 );
    ui_start_screen( ui );
    for (;;)
    {
        if (!load_profile(root, program, keyboard_auto, &profile, &kv, path, sizeof(path)))
        { ui_message(ui, "Controls", "The control settings could not be read."); break; }
        int edit = 0, reset = 0, clear = 0;
        while (ui_begin_frame( ui ))
        {
            while (ui_poll( ui, &input ))
            {
                int old = selected;
                if (input.button == UI_B || input.button == UI_PLUS) goto done;
                if (input.button == UI_UP) selected--;
                if (input.button == UI_DOWN) selected++;
                if (input.button == UI_L) selected -= 8;
                if (input.button == UI_R) selected += 8;
                if (input.touch == UI_TOUCH_SCROLL_UP) selected += input.steps;
                if (input.touch == UI_TOUCH_SCROLL_DOWN) selected -= input.steps;
                selected = selected < 0 ? 0 : selected >= count ? count - 1 : selected;
                if (old != selected) ui_sound(ui, LAUNCHER_SOUND_MOVE);
                if (input.button == UI_A) edit = 1;
                if (input.button == UI_Y) reset = 1;
                if (input.button == UI_X) clear = 1;
                if (input.touch == UI_TOUCH_TAP)
                {
                    if (input.y < UI_HEADER_HEIGHT) goto done;
                    if (input.x >= 554 && input.x < 1212 && input.y >= 142 && input.y < 582)
                    {
                        int row = (input.y - 142 + (int)scroll)/55;
                        if (row >= 0 && row < count) { selected = row; edit = 1; }
                    }
                    if (controller)
                        for (int i = 0; i < 16; i++) if (inside(joy_hits[i],input.x,input.y))
                            { selected = i; break; }
                }
            }
            if (edit || reset || clear || !ui->running) break;
            if (selected < top) top = selected;
            if (selected >= top + 8) top = selected - 7;
            Uint32 now = SDL_GetTicks();
            float dt = fminf(now - previous, 50) / 1000;
            previous = now;
            scroll += (top*55 - scroll)*fminf(1, dt*18);
            if (fabsf(top*55 - scroll) < .5f) scroll = top*55;
            ui->scrolling_text = scroll != top*55;
            ui_background( ui );
            ui_header_back( ui, controller ? "Controller remapping" : "Keyboard & mouse", title );
            ui_rounded( ui, 52, 133, 481, 467, 22, ui->panel );
            ui_rounded( ui, 552, 133, 664, 467, 22, ui->panel );
            int source = selected;
            const struct input_binding *binding = controller ? profile.pad + source : profile.keys + source;
            if (controller)
            {
                ui_text( ui, ui->small, 76, 150, "NINTENDO SWITCH", ui->dim );
                joycons( ui, &art, 117, 193, .98f, source, joy_hits );
                ui_rounded( ui, 76, 551, 433, 32, 9, ui->card );
                ui_text_centered( ui, ui->small, 292, 555, input_sources[source].label, ui->value );
            }
            else
            {
                ui_text( ui, ui->small, 76, 153, "KEYBOARD", ui->dim );
                keyboard_draw( ui, key_hits, binding, -1 );
                ui_text( ui, ui->small, 79, 379, "MOUSE", ui->dim );
                mouse_draw( ui, &art, mouse_hits, binding, -1 );
            }
            SDL_Rect clip = {562,142,644,440};
            SDL_RenderSetClipRect( ui->renderer, &clip );
            for (int i = 0; i < count; i++)
            {
                int y = 143 + i*55 - lroundf(scroll), id = i;
                if (y + 51 < clip.y || y >= clip.y + clip.h) continue;
                if (i == selected)
                {
                    ui_rounded(ui, 563, y, 641, 51, 12, ui->card);
                    ui_outline(ui, 563, y, 641, 51, 12, 2, ui->dim);
                }
                char label[192];
                input_binding_label( controller ? profile.pad + id : profile.keys + id, controller, label, sizeof(label) );
                if (!controller && profile.keys[id].count && (profile.repeat & (1u << id)))
                    snprintf( label + strlen( label ), sizeof(label) - strlen( label ), " [repeat]" );
                SDL_Rect r = {590, y + 3, 45, 45};
                glyph( ui, art.pad[id], r, ui->text );
                if (controller)
                {
                    const struct input_binding *b = profile.pad + id;
                    SDL_SetRenderDrawColor( ui->renderer, ui->dim.r, ui->dim.g, ui->dim.b, ui->dim.a );
                    SDL_RenderDrawLine( ui->renderer, 754, y + 26, 774, y + 26 );
                    SDL_RenderDrawLine( ui->renderer, 768, y + 20, 774, y + 26 );
                    SDL_RenderDrawLine( ui->renderer, 768, y + 32, 774, y + 26 );
                    for (unsigned int j = 0; j < b->count; j++)
                    {
                        SDL_Rect r = {837 + j*80, y + 3, 45, 45};
                        if (j) ui_text( ui, ui->small, r.x - 25, y + 15, "+", ui->dim );
                        glyph( ui, art.pad[output_icon(b->code[j])], r, ui->value );
                    }
                    if (!b->count) ui_text( ui, ui->small, 846, y + 15, "-", ui->dim );
                }
                else ui_text_fit( ui, ui->small, 815, y + 15, 367, label, ui->value, i == selected );
            }
            SDL_RenderSetClipRect( ui->renderer, NULL );
            int thumb = 440 * 8 / count;
            ui_rounded( ui, 1227, 143, 4, 440, 2, ui->card );
            ui_rounded( ui, 1227, 143 + (440 - thumb) * scroll / ((count - 8) * 55), 4, thumb, 2, ui->dim );
            ui_footer( ui, hints, sizeof(hints)/sizeof(hints[0]) );
            ui_fade(ui); ui_present(ui); ui_wait(ui);
        }
        if (!ui->running) break;
        int id = selected, changed = -1;
        struct input_binding binding = controller ? profile.pad[id] : profile.keys[id];
        int repeat_before = !!(profile.repeat & (1u << id)), repeat = repeat_before;
        if (reset) changed = input_binding_save(&kv, id, controller, NULL) && (controller || input_repeat_save(&kv, id, -1));
        else if (clear) { binding.count = 0; changed = input_binding_save(&kv, id, controller, &binding); }
        else if (edit)
        {
            char heading[128];
            snprintf( heading, sizeof(heading), "Map %s", input_sources[id].label );
            if (binding_dialog(ui, &art, heading, id, controller, &binding, &repeat))
                changed = input_binding_save(&kv, id, controller, &binding) &&
                          (controller || repeat == repeat_before || input_repeat_save(&kv, id, repeat));
        }
        if (changed == 0) ui_message(ui, "Controls", "The settings file is full.");
        else if (changed > 0 && !input_profile_save(&kv, path)) ui_message(ui, "Controls", "The control settings could not be saved.");
        ui_start_screen(ui);
    }
done:
    free_art( &art );
    ui_start_screen(ui);
}

static const struct
{
    const char *key, *label, *help;
} options[INPUT_ROW_COUNT] =
{
    { "input-mode", "Input mode", "Use controller input or keyboard and mouse mappings." },
    { "button-layout", "Controller face buttons", "Match Xbox positions (B/A/Y/X) or Nintendo labels (A/B/X/Y)." },
    { NULL, "Controller remapping", "Change controller buttons and stick directions." },
    { NULL, "Keyboard / mouse mapping", "Assign keys and mouse actions to controller inputs." },
    { NULL, "Keyboard / mouse preset",
      "A ready mapping for a game made for keyboard and mouse: first-person shooter, action RPG, or "
      "point-and-click and strategy. Mouse buttons on ZR and ZL, W A S D on the left stick." },
    { "gamepad-always", "Gamepad always connected",
      "In keyboard and mouse mode the game still sees a controller, with nothing pressed. For a game that looks "
      "for one only as it starts: Input mode can then be changed in the settings menu while it runs. A game that "
      "hides its mouse pointer or shows controller buttons because of it wants this off." },
    { "keyboard-auto", "On-screen keyboard", "Automatic: open when a text field gains focus." },
    { "keyboard-opacity", "On-screen keyboard opacity",
      "Below 100% the game shows through the keyboard; its letters and the selected key stay clear." },
    { "menu-opacity", "Settings menu opacity",
      "How much of the game the settings menu over it covers (L3 + R3: both sticks clicked at once). The lower, the "
      "better a changed effect is seen behind it." },
    { "left-deadzone", "Left stick deadzone", "Ignore small movements near the stick centre." },
    { "right-deadzone", "Right stick deadzone", "Ignore small movements near the stick centre." },
    { "mouse-speed", "Mouse speed", "How fast the analog stick moves the mouse pointer." },
    { "stick-smooth", "Stick pointer",
      "Smooth: a slight tilt moves the pointer finely, it gathers speed softly, stops with the stick, and goes faster "
      "while the stick is held at full tilt. Direct: always the speed of the tilt." },
    { "mouse-acceleration", "Mouse acceleration",
      "On: with a Direct stick pointer the stick moves the pointer slowly near the centre and quickly at full tilt, and Windows tells games "
      "its pointer acceleration is on (Enhance pointer precision), which some apply to the mouse themselves. "
      "Off: a Direct pointer's speed follows the stick's tilt in a straight line, and Windows says there is none. "
      "Windows' setting takes effect when a game starts." },
    { NULL, "Shortcuts",
      "Two buttons together type keys, or double-press a D-pad direction within 250 ms. The first direction is "
      "delayed briefly and passed through if there is no second press." },
    { "hotbar", "Hotbar",
      "While you hold one of the two buttons, the D-pad and A, B, X and Y are eight more keys each, shown over the "
      "bottom of the game. Holding one and then the other gives another eight, 32 in all. A button with no keys "
      "set for it stays the game's." },
    { NULL, "Hotbar keys", "The key, combination or mouse button of each hotbar place, and a name to show for it." },
    { "hotbar-show", "Show the hotbar", "While held: only while you hold one of its two buttons." },
    { "hotbar-opacity", "Hotbar opacity", "Below 100% the game shows through the hotbar; its text stays clear." },
#define VIBRATION_HELP "The controller vibrates while this button is held: a pulse, a low-frequency rumble or a " \
    "higher-frequency one. Up to four buttons, each with its own; of several held, the last pressed plays."
    { NULL, "Vibration 1", VIBRATION_HELP },
    { NULL, "Vibration 2", VIBRATION_HELP },
    { NULL, "Vibration 3", VIBRATION_HELP },
    { NULL, "Vibration 4", VIBRATION_HELP },
#undef VIBRATION_HELP
};

static int vibration_row( int row )
{
    return row >= INPUT_ROW_VIBRATION && row <= INPUT_ROW_VIBRATION_LAST;
}

static const char *const vibration_type_labels[INPUT_VIBRATION_TYPE_COUNT] = { "Pulse", "Low", "High" };

/* A vibration slot as "B: Low", or "None". */
static void vibration_label( const struct input_profile *p, unsigned int slot, char *out, size_t size )
{
    int button = p->vibration_button[slot], type = p->vibration_type[slot];

    if (button < 0 || button >= INPUT_VIBRATION_BUTTON_COUNT) snprintf( out, size, "None" );
    else snprintf( out, size, "%s: %s", input_sources[button].label,
                   vibration_type_labels[type >= 0 && type < INPUT_VIBRATION_TYPE_COUNT ? type : 0] );
}

static int option_count( int row )
{
    if (row == INPUT_ROW_PAD || row == INPUT_ROW_KEYS || row == INPUT_ROW_PRESET || row == INPUT_ROW_SHORTCUTS ||
        row == INPUT_ROW_HOTBAR_SLOTS) return 0;
    if (vibration_row( row )) return 0;
    if (row == INPUT_ROW_MODE || row == INPUT_ROW_BUTTON_LAYOUT || row == INPUT_ROW_KEYBOARD ||
        row == INPUT_ROW_MOUSE_ACCEL || row == INPUT_ROW_STICK_SMOOTH || row == INPUT_ROW_PAD_ALWAYS) return 2;
    if (row == INPUT_ROW_HOTBAR) return INPUT_HOTBAR_MODE_COUNT;
    if (row == INPUT_ROW_HOTBAR_SHOW) return INPUT_HOTBAR_SHOW_COUNT;
    if (row == INPUT_ROW_KEYBOARD_OPACITY || row == INPUT_ROW_MENU_OPACITY || row == INPUT_ROW_HOTBAR_OPACITY) return INPUT_KEYBOARD_OPACITY_COUNT;
    if (row == INPUT_ROW_MOUSE_SPEED) return INPUT_MOUSE_SPEED_COUNT;
    return 6;
}

static int option_value( int row, const struct input_profile *p )
{
    switch (row)
    {
    case INPUT_ROW_MODE: return p->mode;
    case INPUT_ROW_BUTTON_LAYOUT: return p->face_layout;
    case INPUT_ROW_PAD_ALWAYS: return p->pad_always;
    case INPUT_ROW_KEYBOARD: return p->keyboard_auto;
    case INPUT_ROW_KEYBOARD_OPACITY: return p->keyboard_opacity;
    case INPUT_ROW_MENU_OPACITY: return p->menu_opacity;
    case INPUT_ROW_LEFT_ZONE: return p->deadzone[0];
    case INPUT_ROW_RIGHT_ZONE: return p->deadzone[1];
    case INPUT_ROW_MOUSE_SPEED: return p->mouse_speed;
    case INPUT_ROW_STICK_SMOOTH: return p->stick_smooth;
    case INPUT_ROW_MOUSE_ACCEL: return p->mouse_acceleration;
    case INPUT_ROW_HOTBAR: return p->hotbar;
    case INPUT_ROW_HOTBAR_SHOW: return p->hotbar_show;
    case INPUT_ROW_HOTBAR_OPACITY: return p->hotbar_opacity;
    case INPUT_ROW_HOTBAR_SLOTS:
    {
        int set = 0;
        for (unsigned int i = 0; i < INPUT_HOTBAR_SLOTS; i++) set += p->hotbar_slots[i].keys.count != 0;
        return set;
    }
    case INPUT_ROW_SHORTCUTS:
    {
        int set = 0;
        for (unsigned int i = 0; i < INPUT_SHORTCUT_MAX; i++) set += p->shortcuts[i].buttons != 0;
        return set;
    }
    default: return 0;
    }
}

/* The value a choice stands for: deadzones step by five, the mouse speed
 * picks from its own table, anything else is the index itself. */
static int option_choice_value( int row, int item )
{
    if (row == INPUT_ROW_MODE) return item + INPUT_CONTROLLER;
    if (row == INPUT_ROW_MOUSE_SPEED) return input_mouse_speed_values[item];
    if (row == INPUT_ROW_KEYBOARD_OPACITY || row == INPUT_ROW_MENU_OPACITY || row == INPUT_ROW_HOTBAR_OPACITY)
        return INPUT_KEYBOARD_OPACITY_MIN + item * INPUT_KEYBOARD_OPACITY_STEP;
    if (row == INPUT_ROW_LEFT_ZONE || row == INPUT_ROW_RIGHT_ZONE) return item * 5;
    return item;
}

static const char *const hotbar_mode_labels[INPUT_HOTBAR_MODE_COUNT] = { "Off", "ZL and ZR", "L and R" };
static const char *const hotbar_show_labels[INPUT_HOTBAR_SHOW_COUNT] = { "While held", "Always", "Never" };

static void option_label( int row, int value, char *out, size_t size )
{
    if (row == INPUT_ROW_MODE) snprintf(out, size, "%s", input_mode_labels[value - INPUT_CONTROLLER]);
    else if (row == INPUT_ROW_BUTTON_LAYOUT) snprintf(out, size, "%s", input_face_layout_labels[value ? 1 : 0]);
    else if (row == INPUT_ROW_KEYBOARD) snprintf(out, size, "%s", value ? "Automatic" : "Manual");
    else if (row == INPUT_ROW_MOUSE_ACCEL || row == INPUT_ROW_PAD_ALWAYS) snprintf(out, size, "%s", value ? "On" : "Off");
    else if (row == INPUT_ROW_STICK_SMOOTH) snprintf(out, size, "%s", value ? "Smooth" : "Direct");
    else if (row == INPUT_ROW_PAD || row == INPUT_ROW_KEYS) snprintf(out, size, "Configure");
    else if (row == INPUT_ROW_PRESET) snprintf(out, size, "Choose");
    else if (row == INPUT_ROW_HOTBAR) snprintf(out, size, "%s", hotbar_mode_labels[value]);
    else if (row == INPUT_ROW_HOTBAR_SHOW) snprintf(out, size, "%s", hotbar_show_labels[value]);
    else if (row == INPUT_ROW_SHORTCUTS || row == INPUT_ROW_HOTBAR_SLOTS) snprintf(out, size, value ? "%d set" : "None", value);
    else snprintf(out, size, "%d%%", value);
}

/* The game's shortcuts (input_profile.h): a slot, then its buttons, then the
 * keys it types. A game's own file empties a slot the global controls have
 * with "none", so that the global one does not come back. */
static void edit_shortcuts( struct ui *ui, struct ui_list *list, const char *root, const char *program,
                            int keyboard_auto )
{
    for (;;)
    {
        static const unsigned int double_sources[INPUT_SHORTCUT_DOUBLE_CHOICES] = { 12, 13, 14, 15 };
        struct ui_row slots[INPUT_SHORTCUT_MAX], combos[INPUT_SHORTCUT_CHOICES + INPUT_SHORTCUT_DOUBLE_CHOICES + 1];
        struct input_profile p, global;
        struct input_shortcut shortcut;
        struct launcher_kv kv, global_kv;
        struct input_art art;
        char path[768], global_path[768], label[192], heading[128];
        int slot, combo, current = 0, changed;

        if (!load_profile(root, program, keyboard_auto, &p, &kv, path, sizeof(path)))
        { ui_message(ui, "Controls", "The control settings could not be read."); return; }
        memset(slots, 0, sizeof(slots));
        for (unsigned int i = 0; i < INPUT_SHORTCUT_MAX; i++)
        {
            input_shortcut_label(&p.shortcuts[i], label, sizeof(label));
            snprintf(slots[i].label, sizeof(slots[i].label), "%u. %.88s", i + 1, label);
        }
        if ((slot = ui_settings_dropdown(ui, list, slots, INPUT_SHORTCUT_MAX, 0)) < 0) return;
        memset(combos, 0, sizeof(combos));
        snprintf(combos[0].label, sizeof(combos[0].label), "None");
        for (unsigned int i = 0; i < INPUT_SHORTCUT_CHOICES; i++)
        {
            input_shortcut_buttons_label(input_shortcut_choices[i], combos[i + 1].label, sizeof(combos[i + 1].label));
            if (!p.shortcuts[slot].double_tap && input_shortcut_choices[i] == p.shortcuts[slot].buttons)
                current = i + 1;
        }
        for (unsigned int i = 0; i < INPUT_SHORTCUT_DOUBLE_CHOICES; i++)
        {
            unsigned int choice = INPUT_SHORTCUT_CHOICES + 1 + i;
            snprintf(combos[choice].label, sizeof(combos[choice].label), "Double press %s",
                     input_sources[double_sources[i]].label);
            if (p.shortcuts[slot].double_tap &&
                p.shortcuts[slot].buttons == input_sources[double_sources[i]].button) current = choice;
        }
        if ((combo = ui_settings_dropdown(ui, list, combos,
                                          INPUT_SHORTCUT_CHOICES + INPUT_SHORTCUT_DOUBLE_CHOICES + 1, current)) < 0)
            continue;
        if (!combo)
        {
            char key[32];
            snprintf(key, sizeof(key), "shortcut.%d", slot + 1);
            changed = program && input_profile_global(root, keyboard_auto, &global, &global_kv, global_path,
                                                      sizeof(global_path)) && global.shortcuts[slot].buttons ?
                      launcher_kv_set(&kv, key, "none") : input_shortcut_save(&kv, slot, NULL);
        }
        else
        {
            int taken = 0;
            if (combo <= INPUT_SHORTCUT_CHOICES)
            {
                shortcut.buttons = input_shortcut_choices[combo - 1];
                shortcut.double_tap = 0;
            }
            else
            {
                unsigned int source = double_sources[combo - INPUT_SHORTCUT_CHOICES - 1];
                shortcut.buttons = input_sources[source].button;
                shortcut.double_tap = 1;
            }
            for (unsigned int i = 0; i < INPUT_SHORTCUT_MAX; i++)
                taken |= (int)i != slot && p.shortcuts[i].buttons == shortcut.buttons &&
                         p.shortcuts[i].double_tap == shortcut.double_tap;
            input_shortcut_buttons_label(shortcut.buttons, label, sizeof(label));
            if (taken)
            {
                char text[256];
                snprintf(text, sizeof(text), "Another shortcut already uses %s%s.",
                         shortcut.double_tap ? "Double press " : "", label);
                ui_message(ui, "Shortcuts", text);
                continue;
            }
            shortcut.keys = p.shortcuts[slot].keys;
            snprintf(heading, sizeof(heading), "Keys for %s%s", shortcut.double_tap ? "Double press " : "", label);
            load_art(ui, &art, 0);
            changed = binding_dialog(ui, &art, heading, 0, 0, &shortcut.keys, NULL);
            free_art(&art);
            if (!changed) continue;
            if (!shortcut.keys.count) { ui_message(ui, "Shortcuts", "Choose at least one key."); continue; }
            changed = input_shortcut_save(&kv, slot, &shortcut);
        }
        if (!changed) ui_message(ui, "Controls", "The settings file is full.");
        else if (!input_profile_save(&kv, path)) ui_message(ui, "Controls", "The control settings could not be saved.");
    }
}

/* The keys a slot types; the pointer does not move from a button. */
static int hotbar_keys( struct ui *ui, const char *heading, struct input_binding *keys )
{
    struct input_art art;
    int applied;

    load_art( ui, &art, 0 );
    applied = binding_dialog( ui, &art, heading, 0, 0, keys, NULL );
    free_art( &art );
    if (!applied || !keys->count) return applied;
    for (unsigned int i = 0; i < keys->count; i++)
        if (keys->code[i] >= INPUT_MOUSE_UP && keys->code[i] <= INPUT_MOUSE_MOVE_RIGHT)
        {
            ui_message( ui, "Hotbar", "Choose keys, mouse buttons or the wheel. The hotbar cannot move the pointer." );
            return 0;
        }
    return 1;
}

/* Where a slot is on the hotbar's screen: four panels, one for each way to hold
 * the triggers, with the D-pad's cross and the face buttons' in each, as the
 * hotbar has them over a game. */
#define HOTBAR_PANEL_W 580
#define HOTBAR_PANEL_H 224
static SDL_Rect hotbar_panel( unsigned int set )
{
    return (SDL_Rect){ 52 + (int)(set % 2)*(HOTBAR_PANEL_W + 16), 112 + (int)(set / 2)*(HOTBAR_PANEL_H + 14),
                       HOTBAR_PANEL_W, HOTBAR_PANEL_H };
}

static SDL_Rect hotbar_cell( unsigned int slot )
{
    static const unsigned char column[] = {0, 1, 2, 1}, row[] = {1, 0, 1, 2};   /* left, up, right, down */
    unsigned int button = slot % INPUT_HOTBAR_BUTTONS, at = button % 4;
    SDL_Rect panel = hotbar_panel( slot / INPUT_HOTBAR_BUTTONS );

    return (SDL_Rect){ panel.x + 14 + (int)(button / 4)*282 + column[at]*90, panel.y + 42 + row[at]*58, 86, 54 };
}

/* The hotbar's slots (input_profile.h) as they are over a game: A for one's
 * keys, Y for its name, X empties it. A game's own file empties a slot the
 * global controls have with "none"; emptied once more it has theirs again. */
static void edit_hotbar( struct ui *ui, const char *root, const char *program, const char *title, int keyboard_auto )
{
    static const struct ui_hint hints[] = { {UI_A,"Keys"}, {UI_Y,"Name"}, {UI_X,"Clear"}, {UI_B,"Back"} };
    struct input_profile p, global;
    struct launcher_kv kv, global_kv;
    struct input_art art;
    struct ui_input input;
    SDL_Rect cells[INPUT_HOTBAR_SLOTS];
    char path[768], global_path[768], held[32], label[192], text[256];
    int selected = 0;

    for (unsigned int i = 0; i < INPUT_HOTBAR_SLOTS; i++) cells[i] = hotbar_cell( i );
    load_art( ui, &art, 1 );
    ui_start_screen( ui );
    for (;;)
    {
        int edit = 0, name = 0, clear = 0, changed;
        struct input_hotbar_slot slot;

        if (!load_profile( root, program, keyboard_auto, &p, &kv, path, sizeof(path) ) ||
            (program && !input_profile_global( root, keyboard_auto, &global, &global_kv, global_path, sizeof(global_path) )))
        { ui_message( ui, "Controls", "The control settings could not be read." ); break; }
        while (ui_begin_frame( ui ))
        {
            while (ui_poll( ui, &input ))
            {
                if (input.button == UI_B || input.button == UI_PLUS) goto done;
                if (input.button == UI_LEFT || input.button == UI_RIGHT || input.button == UI_UP || input.button == UI_DOWN)
                {
                    int next = neighbour( cells, INPUT_HOTBAR_SLOTS, selected, input.button );
                    if (next != selected) ui_sound( ui, LAUNCHER_SOUND_MOVE );
                    selected = next;
                }
                if (input.button == UI_A) edit = 1;
                if (input.button == UI_Y) name = 1;
                if (input.button == UI_X) clear = 1;
                if (input.touch == UI_TOUCH_TAP)
                {
                    if (input.y < UI_HEADER_HEIGHT) goto done;
                    for (int i = 0; i < INPUT_HOTBAR_SLOTS; i++)
                        if (inside( cells[i], input.x, input.y )) { selected = i; edit = 1; }
                }
            }
            if (edit || name || clear || !ui->running) break;
            ui_background( ui );
            ui_header_back( ui, "Hotbar keys", title );
            for (unsigned int i = 0; i < INPUT_HOTBAR_SETS; i++)
            {
                SDL_Rect panel = hotbar_panel( i );

                ui_rounded( ui, panel.x, panel.y, panel.w, panel.h, 18, ui->panel );
                input_hotbar_set_label( p.hotbar, i, ", then ", held, sizeof(held) );
                snprintf( text, sizeof(text), "Hold %s", held );
                ui_text_centered( ui, ui->small, panel.x + panel.w/2, panel.y + 12, text,
                                  selected / INPUT_HOTBAR_BUTTONS == (int)i ? ui->value : ui->dim );
            }
            for (int i = 0; i < INPUT_HOTBAR_SLOTS; i++)
            {
                SDL_Rect r = cells[i], icon = { r.x + r.w/2 - 12, r.y + 3, 24, 24 };

                input_hotbar_label( &p.hotbar_slots[i], label, sizeof(label) );
                ui_rounded( ui, r.x, r.y, r.w, r.h, 9, label[0] ? ui->selection : ui->card );
                if (i == selected) ui_outline( ui, r.x - 3, r.y - 3, r.w + 6, r.h + 6, 12, 3, ui->value );
                glyph( ui, art.pad[input_hotbar_sources[i % INPUT_HOTBAR_BUTTONS]], icon,
                       label[0] ? ui->background : ui->dim );
                if (label[0])
                {
                    int width = ui_text_width( ui, ui->small, label );

                    if (width <= r.w - 8) ui_text( ui, ui->small, r.x + (r.w - width)/2, r.y + 28, label, ui->background );
                    else ui_text_fit( ui, ui->small, r.x + 4, r.y + 28, r.w - 8, label, ui->background, i == selected );
                }
            }
            /* What is chosen, whole. */
            input_hotbar_set_label( p.hotbar, selected / INPUT_HOTBAR_BUTTONS, ", then ", held, sizeof(held) );
            input_binding_label( &p.hotbar_slots[selected].keys, 0, label, sizeof(label) );
            snprintf( text, sizeof(text), "Hold %s, press %s:  %s%s%s", held,
                      input_sources[input_hotbar_sources[selected % INPUT_HOTBAR_BUTTONS]].label,
                      p.hotbar_slots[selected].name, p.hotbar_slots[selected].name[0] ? " - " : "", label );
            ui_text_fit( ui, ui->normal, 60, 590, 1140, text, ui->value, 1 );
            ui_footer( ui, hints, sizeof(hints)/sizeof(hints[0]) );
            ui_fade( ui ); ui_present( ui ); ui_wait( ui );
        }
        if (!ui->running) break;
        slot = p.hotbar_slots[selected];
        if (edit)
        {
            input_hotbar_set_label( p.hotbar, selected / INPUT_HOTBAR_BUTTONS, ", then ", held, sizeof(held) );
            snprintf( text, sizeof(text), "Hold %s: %s", held,
                      input_sources[input_hotbar_sources[selected % INPUT_HOTBAR_BUTTONS]].label );
            changed = hotbar_keys( ui, text, &slot.keys );
            ui_start_screen( ui );
            if (!changed) continue;
            clear = !slot.keys.count;
        }
        else if (name)
        {
            char given[INPUT_HOTBAR_NAME_MAX] = "";

            if (!slot.keys.count) { ui_toast( ui, "Give it keys first", 1800 ); continue; }
            if (!launcher_platform_prompt( "Name (blank: show the keys)", slot.name, given, sizeof(given) )) continue;
            input_hotbar_name( slot.name, given );
        }
        if (clear)
        {
            char key[32], own[128];

            snprintf( key, sizeof(key), "hotbar.%d", selected + 1 );
            memset( &slot, 0, sizeof(slot) );
            changed = program && global.hotbar_slots[selected].keys.count &&
                      (p.hotbar_slots[selected].keys.count || !launcher_kv_get( &kv, key, own, sizeof(own) ));
            changed = input_hotbar_save( &kv, selected, changed ? &slot : NULL );
        }
        else changed = input_hotbar_save( &kv, selected, &slot );
        if (!changed) ui_message( ui, "Controls", "The settings file is full." );
        else if (!input_profile_save( &kv, path )) ui_message( ui, "Controls", "The control settings could not be saved." );
        else if (!p.hotbar && slot.keys.count && edit) ui_toast( ui, "Saved. Turn the hotbar on to use it.", 2500 );
    }
done:
    free_art( &art );
    ui_start_screen( ui );
}

/* A preset (input_presets.h) for every key.* binding of the profile shown. */
static void choose_preset( struct ui *ui, struct ui_list *list, const char *root, const char *program,
                           int keyboard_auto )
{
    struct ui_row choices[INPUT_PRESET_COUNT];
    struct input_profile p;
    struct launcher_kv kv;
    char path[768];
    int selected;

    memset(choices, 0, sizeof(choices));
    for (int i = 0; i < INPUT_PRESET_COUNT; i++)
    {
        snprintf(choices[i].label, sizeof(choices[i].label), "%s", input_presets[i].name);
        choices[i].help = input_presets[i].help;
    }
    selected = ui_settings_dropdown(ui, list, choices, INPUT_PRESET_COUNT, 0);
    if (selected < 0) return;
    if (!ui_confirm(ui, input_presets[selected].name,
                    program ? "Replace this game's keyboard and mouse mapping?"
                            : "Replace the keyboard and mouse mapping of every game that has none of its own?",
                    "Apply")) return;
    if (!load_profile(root, program, keyboard_auto, &p, &kv, path, sizeof(path)))
    { ui_message(ui, "Controls", "The control settings could not be read."); return; }
    if (!input_preset_write(&kv, selected))
    { ui_message(ui, "Controls", "The settings file is full."); return; }
    if (!input_profile_save(&kv, path)) ui_message(ui, "Controls", "The control settings could not be saved.");
}

/* A vibration slot: its button, then its type. A game's own file keeps the
 * slot it sets, "None" (-1) too, over the global controls'; Global drops it. */
static void edit_vibration( struct ui *ui, struct ui_list *list, const char *root, const char *program,
                            int keyboard_auto, unsigned int slot )
{
    struct ui_row buttons[INPUT_VIBRATION_BUTTON_COUNT + 2] = {0}, types[INPUT_VIBRATION_TYPE_COUNT] = {0};
    struct input_profile p;
    struct launcher_kv kv;
    char path[768], button_key[32], type_key[32], value[32];
    int offset = program ? 1 : 0, count = INPUT_VIBRATION_BUTTON_COUNT + 1 + offset, selected, type;

    if (!load_profile( root, program, keyboard_auto, &p, &kv, path, sizeof(path) ))
    {
        ui_message( ui, "Controls", "The control settings could not be read." );
        return;
    }
    input_vibration_key( slot, 0, button_key, sizeof(button_key) );
    input_vibration_key( slot, 1, type_key, sizeof(type_key) );
    if (program)
    {
        struct input_profile global;
        struct launcher_kv global_kv;
        char global_path[768], label[64];

        if (!input_profile_global( root, keyboard_auto, &global, &global_kv, global_path, sizeof(global_path) ))
        {
            ui_message( ui, "Controls", "The global controls could not be read." );
            return;
        }
        vibration_label( &global, slot, label, sizeof(label) );
        snprintf( buttons[0].label, sizeof(buttons[0].label), "Global (%s)", label );
    }
    snprintf( buttons[offset].label, sizeof(buttons[offset].label), "None" );
    for (int i = 0; i < INPUT_VIBRATION_BUTTON_COUNT; i++)
        snprintf( buttons[offset + 1 + i].label, sizeof(buttons[offset + 1 + i].label), "%s", input_sources[i].label );
    selected = program && !launcher_kv_get( &kv, button_key, value, sizeof(value) ) ? 0 :
               offset + 1 + p.vibration_button[slot];
    if ((selected = ui_settings_dropdown( ui, list, buttons, count, selected )) < 0) return;
    if (program && !selected)
    {
        launcher_kv_set( &kv, button_key, NULL );
        launcher_kv_set( &kv, type_key, NULL );
    }
    else if (selected == offset)
    {
        if (!launcher_kv_set( &kv, button_key, "-1" ))
        {
            ui_message( ui, "Controls", "The settings file is full." );
            return;
        }
    }
    else
    {
        for (int i = 0; i < INPUT_VIBRATION_TYPE_COUNT; i++)
            snprintf( types[i].label, sizeof(types[i].label), "%s", vibration_type_labels[i] );
        type = p.vibration_type[slot] >= 0 && p.vibration_type[slot] < INPUT_VIBRATION_TYPE_COUNT ?
               p.vibration_type[slot] : 0;
        if ((type = ui_settings_dropdown( ui, list, types, INPUT_VIBRATION_TYPE_COUNT, type )) < 0) return;
        snprintf( value, sizeof(value), "%d", selected - offset - 1 );
        if (!launcher_kv_set( &kv, button_key, value ))
        {
            ui_message( ui, "Controls", "The settings file is full." );
            return;
        }
        snprintf( value, sizeof(value), "%d", type );
        if (!launcher_kv_set( &kv, type_key, value ))
        {
            ui_message( ui, "Controls", "The settings file is full." );
            return;
        }
    }
    if (!input_profile_save( &kv, path )) ui_message( ui, "Controls", "The control settings could not be saved." );
}

int launcher_input_rows( struct ui_row *rows, const char *root, const char *program, int keyboard_auto )
{
    struct input_profile p;
    struct launcher_kv kv;
    char path[768];
    int ok = load_profile(root, program, keyboard_auto, &p, &kv, path, sizeof(path));
    if (!ok) input_profile_defaults(&p, keyboard_auto);
    memset(rows, 0, INPUT_ROW_COUNT*sizeof(*rows));
    for (int i = 0; i < INPUT_ROW_COUNT; i++)
    {
        snprintf(rows[i].label, sizeof(rows[i].label), "%s", options[i].label);
        rows[i].help = options[i].help;
        rows[i].kind = options[i].key ? UI_ROW_DROPDOWN : UI_ROW_ACTION;
        rows[i].disabled = !ok;
        rows[i].choices = option_count(i) + (program && options[i].key ? 1 : 0);
        if (vibration_row( i ))
            vibration_label( &p, (unsigned int)(i - INPUT_ROW_VIBRATION), rows[i].value, sizeof(rows[i].value) );
        else option_label(i, option_value(i, &p), rows[i].value, sizeof(rows[i].value));
    }
    return ok;
}

void launcher_input_edit( struct ui *ui, struct ui_list *list, int row, enum ui_action action,
                          const char *root, const char *program, const char *title, int keyboard_auto )
{
    struct input_profile p;
    struct launcher_kv kv;
    struct ui_row choices[16] = {0};
    int values[16], count, offset = program ? 1 : 0, selected = 0;
    char path[768], value[64];
    if (row < 0 || row >= INPUT_ROW_COUNT) return;
    if (row == INPUT_ROW_PRESET)
    {
        if (action == UI_ACTION_CHOOSE) choose_preset(ui, list, root, program, keyboard_auto);
        return;
    }
    if (row == INPUT_ROW_SHORTCUTS)
    {
        if (action == UI_ACTION_CHOOSE) edit_shortcuts(ui, list, root, program, keyboard_auto);
        return;
    }
    if (row == INPUT_ROW_HOTBAR_SLOTS)
    {
        if (action == UI_ACTION_CHOOSE) edit_hotbar( ui, root, program, title, keyboard_auto );
        return;
    }
    if (vibration_row( row ))
    {
        unsigned int slot = (unsigned int)(row - INPUT_ROW_VIBRATION);

        if (action == UI_ACTION_CHOOSE) edit_vibration( ui, list, root, program, keyboard_auto, slot );
        else if (action == UI_ACTION_RESET)
        {
            struct input_profile p;
            struct launcher_kv kv;
            char path[768], key[32];

            if (!load_profile( root, program, keyboard_auto, &p, &kv, path, sizeof(path) )) return;
            input_vibration_key( slot, 0, key, sizeof(key) );
            launcher_kv_set( &kv, key, NULL );
            input_vibration_key( slot, 1, key, sizeof(key) );
            launcher_kv_set( &kv, key, NULL );
            if (!input_profile_save( &kv, path )) ui_message( ui, "Controls", "The control settings could not be saved." );
        }
        return;
    }
    if (!options[row].key)
    {
        if (action == UI_ACTION_CHOOSE) launcher_input_remap(ui, root, program, title, keyboard_auto, row == INPUT_ROW_PAD);
        return;
    }
    if (action != UI_ACTION_CHOOSE && action != UI_ACTION_RESET) return;
    if (!load_profile(root, program, keyboard_auto, &p, &kv, path, sizeof(path)))
    { ui_message(ui, "Controls", "The control settings could not be read."); return; }
    if (action == UI_ACTION_RESET) launcher_kv_set(&kv, options[row].key, NULL);
    else
    {
        int current = option_value(row, &p);
        int custom = launcher_kv_get(&kv, options[row].key, value, sizeof(value)) != NULL;
        count = option_count(row) + offset;
        if (program)
        {
            struct input_profile global;
            struct launcher_kv global_kv;
            char global_path[768];
            if (!input_profile_global(root, keyboard_auto, &global, &global_kv, global_path, sizeof(global_path)))
            { ui_message(ui, "Controls", "The global controls could not be read."); return; }
            option_label(row, option_value(row, &global), value, sizeof(value));
            snprintf(choices[0].label, sizeof(choices[0].label), "Global (%s)", value);
        }
        for (int i = offset; i < count; i++)
        {
            int item = i - offset;
            values[i] = option_choice_value( row, item );
            option_label( row, values[i], choices[i].label, sizeof(choices[i].label) );
            if ((!program || custom) && values[i] <= current) selected = i;
        }
        selected = ui_settings_dropdown(ui, list, choices, count, selected);
        if (selected < 0) return;
        if (program && !selected) launcher_kv_set(&kv, options[row].key, NULL);
        else
        {
            snprintf(value, sizeof(value), "%d", values[selected]);
            if (!launcher_kv_set(&kv, options[row].key, value))
            { ui_message(ui, "Controls", "The settings file is full."); return; }
        }
    }
    if (!input_profile_save(&kv, path)) ui_message(ui, "Controls", "The control settings could not be saved.");
}
