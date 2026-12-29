/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 *
 * A model's answer about a game's controls (launcher_ai.c), read into what
 * input_profile.h keeps; no screen and no network, for tests/check_ai_edit.py.
 *
 *     NOTE: a sentence for the user
 *     MODE = Keyboard               or Controller
 *     A = Space                     a source of input_sources by its name
 *     LUP = W
 *     HOTBAR = ZL ZR                or L R, or Off
 *     HOTBAR 1 LEFT = 1 : Pistol    a slot of the hotbar's four sets, and a name
 */
#ifndef WINE_NX_AI_CONTROLS_H
#define WINE_NX_AI_CONTROLS_H

#include "ai_edit_core.h"
#include "input_profile.h"

struct ai_controls
{
    int mode;                      /* enum input mode, or 0 when not said */
    int hotbar;                    /* enum input_hotbar_mode, or -1 */
    unsigned int keys_set;         /* bit per source */
    uint32_t slots_set;
    struct input_binding keys[INPUT_SOURCE_COUNT];
    struct input_hotbar_slot slots[INPUT_HOTBAR_SLOTS];
};

/* Two names, but for case, spaces and underscores. */
static inline int ai_same_name( const char *a, size_t len, const char *b )
{
    const char *end = a + len;

    for (;;)
    {
        while (a < end && (*a == ' ' || *a == '_')) a++;
        while (*b == ' ' || *b == '_') b++;
        if (a == end || !*b) return a == end && !*b;
        if (strncasecmp( a++, b++, 1 )) return 0;
    }
}

/* A key's code by the name the launcher shows (input_key_label), or another
 * that games and people use; 0 for none. */
static inline unsigned int ai_key_code( const char *name, size_t len )
{
    static const struct { const char *name; unsigned short code; } others[] =
    {
        { "Esc", 0x1b }, { "Return", 0x0d }, { "Spacebar", 0x20 }, { "Ctrl", 0x11 }, { "LShift", 0xa0 },
        { "RShift", 0xa1 }, { "LCtrl", 0xa2 }, { "RCtrl", 0xa3 }, { "Left Control", 0xa2 },
        { "Right Control", 0xa3 }, { "LAlt", 0xa4 }, { "RAlt", 0xa5 }, { "Up", 0x26 }, { "Down", 0x28 },
        { "Left", 0x25 }, { "Right", 0x27 }, { "PgUp", 0x21 }, { "PgDn", 0x22 }, { "Ins", 0x2d }, { "Del", 0x2e },
        { "CapsLock", 0x14 }, { "Tilde", 0xc0 }, { "Console", 0xc0 }, { "`", 0xc0 }, { "~", 0xc0 },
        { ";", 0xba }, { "=", 0xbb }, { ",", 0xbc }, { "-", 0xbd }, { ".", 0xbe }, { "/", 0xbf }, { "[", 0xdb },
        { "\\", 0xdc }, { "]", 0xdd }, { "'", 0xde }, { "Mouse 1", INPUT_MOUSE_LEFT },
        { "Mouse 2", INPUT_MOUSE_RIGHT }, { "Mouse 3", INPUT_MOUSE_MIDDLE }, { "Left mouse", INPUT_MOUSE_LEFT },
        { "Left mouse button", INPUT_MOUSE_LEFT }, { "Right mouse", INPUT_MOUSE_RIGHT },
        { "Right mouse button", INPUT_MOUSE_RIGHT }, { "Mouse wheel up", INPUT_WHEEL_UP },
        { "Mouse wheel down", INPUT_WHEEL_DOWN },
    };

    for (unsigned int code = 1; code < INPUT_MOUSE_END; code++)
    {
        const char *label = input_key_label( code );
        if (label && ai_same_name( name, len, label )) return code;
    }
    for (size_t i = 0; i < sizeof(others) / sizeof(others[0]); i++)
        if (ai_same_name( name, len, others[i].name )) return others[i].code;
    return 0;
}

/* "Left Ctrl + S", or "None". */
static inline int ai_keys_parse( const char *text, size_t len, struct input_binding *binding )
{
    struct input_binding parsed = {0};
    const char *end = text + len;

    while (end > text && end[-1] == ' ') end--;
    while (text < end && *text == ' ') text++;
    if (ai_same_name( text, (size_t)(end - text), "None" ) || ai_same_name( text, (size_t)(end - text), "Unassigned" ))
    {
        *binding = parsed;
        return 1;
    }
    while (text < end)
    {
        const char *plus = text;
        unsigned int code;

        /* A plus between two names; "Numpad +" ends in one of its own. */
        for (;; plus++)
        {
            while (plus < end && *plus != '+') plus++;
            if (plus == end || (code = ai_key_code( text, (size_t)(plus - text) ))) break;
        }
        if (plus == end && !(code = ai_key_code( text, (size_t)(end - text) ))) return 0;
        if (parsed.count == INPUT_CHORD_MAX) return 0;
        parsed.code[parsed.count++] = (unsigned short)code;
        if (plus == end) break;
        text = plus + 1;
        if (text == end) return 0;
    }
    if (!parsed.count) return 0;
    *binding = parsed;
    return 1;
}

/* Reads an answer, which is cut up. Returns how many of its lines said
 * something, *unknown how many looked as if but did not. */
static inline int ai_controls_parse( char *answer, struct ai_controls *c, char *note, size_t note_size, int *unknown )
{
    char *line, *rest = ai_answer_start( answer );
    int understood = 0;

    memset( c, 0, sizeof(*c) );
    c->hotbar = -1;
    note[0] = 0;
    *unknown = 0;
    while ((line = ai_next_line( &rest )))
    {
        char *equals, *value;
        size_t name_len, value_len;
        unsigned int i, set;
        char place[16];

        if (ai_note( line, note, note_size ) || !(equals = strchr( line, '=' ))) continue;
        while (*line == ' ') line++;
        if (line >= equals) continue;
        name_len = (size_t)(equals - line);
        while (name_len && line[name_len - 1] == ' ') name_len--;
        for (value = equals + 1; *value == ' '; value++) {}
        value_len = strlen( value );
        while (value_len && value[value_len - 1] == ' ') value_len--;
        if (ai_same_name( line, name_len, "MODE" ))
        {
            if (!strncasecmp( value, "controller", 10 )) c->mode = INPUT_CONTROLLER;
            else if (!strncasecmp( value, "keyboard", 8 )) c->mode = INPUT_KEYBOARD_MOUSE;
            else { ++*unknown; continue; }
            understood++;
            continue;
        }
        if (ai_same_name( line, name_len, "HOTBAR" ))
        {
            if (ai_same_name( value, value_len, "ZL ZR" )) c->hotbar = INPUT_HOTBAR_ZL_ZR;
            else if (ai_same_name( value, value_len, "L R" )) c->hotbar = INPUT_HOTBAR_L_R;
            else if (ai_same_name( value, value_len, "Off" )) c->hotbar = INPUT_HOTBAR_OFF;
            else { ++*unknown; continue; }
            understood++;
            continue;
        }
        if (name_len < sizeof(place) * 2 && sscanf( line, "%*[Hh]%*[Oo]%*[Tt]%*[Bb]%*[Aa]%*[Rr] %u %15[A-Za-z]", &set, place ) == 2)
        {
            struct input_hotbar_slot slot = {0};
            char *colon = memchr( value, ':', value_len );
            size_t keys_len = colon ? (size_t)(colon - value) : value_len;

            for (i = 0; i < INPUT_HOTBAR_BUTTONS; i++)
                if (!strcasecmp( place, input_sources[input_hotbar_sources[i]].name )) break;
            if (set < 1 || set > INPUT_HOTBAR_SETS || i == INPUT_HOTBAR_BUTTONS ||
                !ai_keys_parse( value, keys_len, &slot.keys )) { ++*unknown; continue; }
            for (unsigned int k = 0; k < slot.keys.count; k++)   /* the pointer is the sticks' */
                if (slot.keys.code[k] >= INPUT_MOUSE_UP && slot.keys.code[k] < INPUT_MOUSE_END) slot.keys.count = 0;
            if (colon && slot.keys.count)
            {
                value[value_len] = 0;
                input_hotbar_name( slot.name, colon + 1 );
            }
            i += (set - 1) * INPUT_HOTBAR_BUTTONS;
            c->slots[i] = slot;
            c->slots_set |= 1u << i;
            understood++;
            continue;
        }
        for (i = 0; i < INPUT_SOURCE_COUNT; i++)
            if (ai_same_name( line, name_len, input_sources[i].name ) ||
                ai_same_name( line, name_len, input_sources[i].label )) break;
        if (i == INPUT_SOURCE_COUNT || !ai_keys_parse( value, value_len, &c->keys[i] )) { ++*unknown; continue; }
        c->keys_set |= 1u << i;
        understood++;
    }
    return understood;
}

#endif
