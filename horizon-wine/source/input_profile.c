#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <sys/stat.h>
#include "input_profile.h"
#include "key_names.h"

const struct input_source input_sources[INPUT_SOURCE_COUNT] =
{
    { "A", "A", 1ull << 0 }, { "B", "B", 1ull << 1 },
    { "X", "X", 1ull << 2 }, { "Y", "Y", 1ull << 3 },
    { "L", "L", 1ull << 6 }, { "R", "R", 1ull << 7 },
    { "ZL", "ZL", 1ull << 8 }, { "ZR", "ZR", 1ull << 9 },
    { "PLUS", "+", 1ull << 10 }, { "MINUS", "-", 1ull << 11 },
    { "STICKL", "Left stick click", 1ull << 4 }, { "STICKR", "Right stick click", 1ull << 5 },
    { "UP", "D-pad up", 1ull << 13 }, { "DOWN", "D-pad down", 1ull << 15 },
    { "LEFT", "D-pad left", 1ull << 12 }, { "RIGHT", "D-pad right", 1ull << 14 },
    { "LUP", "Left stick up", 0 }, { "LDOWN", "Left stick down", 0 },
    { "LLEFT", "Left stick left", 0 }, { "LRIGHT", "Left stick right", 0 },
    { "RUP", "Right stick up", 0 }, { "RDOWN", "Right stick down", 0 },
    { "RLEFT", "Right stick left", 0 }, { "RRIGHT", "Right stick right", 0 },
};

const char *const input_pad_labels[INPUT_PAD_TARGET_COUNT] =
{
    "B / Button 2", "A / Button 1", "Y / Button 4", "X / Button 3",
    "LB / Button 5", "RB / Button 6", "LT / Z axis", "RT / Z axis",
    "Start / Button 8", "Back / Button 7", "LS / Button 9", "RS / Button 10",
    "D-pad up", "D-pad down", "D-pad left", "D-pad right",
    "Left stick up", "Left stick down", "Left stick left", "Left stick right",
    "Right stick up", "Right stick down", "Right stick left", "Right stick right"
};
const char *const input_mode_labels[2] = { "Controller", "Keyboard / mouse" };
const char *const input_face_layout_labels[2] = { "Xbox (B / A / Y / X)", "Nintendo (A / B / X / Y)" };
static const char *const mouse_labels[] =
    { "Left click", "Right click", "Middle click", "Mouse back", "Mouse forward",
      "Wheel up", "Wheel down", "Wheel left", "Wheel right",
      "Mouse up", "Mouse down", "Mouse left", "Mouse right" };

const char *input_key_label( unsigned int code )
{
    if (code >= INPUT_MOUSE_LEFT && code < INPUT_MOUSE_END) return mouse_labels[code - INPUT_MOUSE_LEFT];
    switch (code)
    {
    case 0x5b: return "Left Windows"; case 0x5c: return "Right Windows"; case 0x5d: return "Menu";
    case 0xa0: return "Left Shift"; case 0xa1: return "Right Shift";
    case 0xa2: return "Left Ctrl"; case 0xa3: return "Right Ctrl";
    case 0xa4: return "Left Alt"; case 0xa5: return "Right Alt";
    case 0x90: return "Num lock"; case 0x91: return "Scroll lock";
    case INPUT_NUMPAD_ENTER: return "Numpad Enter";
    }
    int index = wine_nx_key_index( code );
    return index < 0 ? NULL : wine_nx_key_names[index].name;
}

void input_profile_defaults( struct input_profile *p, int keyboard_auto )
{
    static const unsigned short keys[] =
    {
        INPUT_MOUSE_LEFT, INPUT_MOUSE_RIGHT, 0x20, 0x46, 0x09, 0x10, 0x28, 0x26,
        /* The d-pad is the arrow keys, as the README says: it is the only
         * direction pad a menu expects. The left stick keeps W A S D, and a
         * stick direction left unassigned inherits the d-pad's (left_inherit). */
        0x1b, 0x09, 0x11, 0x12, 0x26, 0x28, 0x25, 0x27,
        0x57, 0x53, 0x41, 0x44, INPUT_MOUSE_UP, INPUT_MOUSE_DOWN, INPUT_MOUSE_MOVE_LEFT, INPUT_MOUSE_MOVE_RIGHT,
    };
    memset( p, 0, sizeof(*p) );
    p->mode = INPUT_CONTROLLER;
    p->deadzone[0] = p->deadzone[1] = 5;
    p->mouse_speed = INPUT_MOUSE_SPEED_DEFAULT;
    p->mouse_acceleration = 1;
    p->stick_smooth = 1;
    for (unsigned int i = 0; i < INPUT_VIBRATION_SLOTS; i++)
    {
        p->vibration_button[i] = INPUT_VIBRATION_BUTTON_NONE;
        p->vibration_type[i] = INPUT_VIBRATION_PULSE;
    }
    p->keyboard_auto = !!keyboard_auto;
    p->keyboard_opacity = 100;
    p->menu_opacity = INPUT_MENU_OPACITY_DEFAULT;
    p->hotbar_opacity = INPUT_HOTBAR_OPACITY_DEFAULT;
    for (unsigned int i = 0; i < INPUT_SOURCE_COUNT; i++)
    {
        if (i < INPUT_PAD_TARGET_COUNT) p->pad[i] = (struct input_binding){ { i + 1 }, 1 };
        if (i < sizeof(keys) / sizeof(keys[0])) p->keys[i] = (struct input_binding){ { keys[i] }, 1 };
    }
}

int input_binding_parse( struct input_binding *binding, const char *text, int controller )
{
    struct input_binding parsed = {0};
    char *end;
    const char *p = text;

    if (!p || !*p) return 0;
    if (!strcasecmp( p, "none" ) || !strcmp( p, "0" )) { *binding = parsed; return 1; }
    for (;;)
    {
        unsigned long value;
        while (isspace( (unsigned char)*p )) p++;
        errno = 0;
        value = strtoul( p, &end, 0 );
        if (p == end || errno || !value || parsed.count == INPUT_CHORD_MAX ||
            (controller ? value > INPUT_PAD_TARGET_COUNT :
                          value >= INPUT_MOUSE_END)) return 0;
        for (unsigned int i = 0; i < parsed.count; i++) if (parsed.code[i] == value) return 0;
        parsed.code[parsed.count++] = value;
        p = end;
        while (isspace( (unsigned char)*p )) p++;
        if (!*p) break;
        if (*p++ != '+') return 0;
    }
    *binding = parsed;
    return 1;
}

static int setting( const struct launcher_kv *kv, const char *key, int base, int low, int high )
{
    char text[32], *end;
    long value;
    if (!launcher_kv_get( kv, key, text, sizeof(text) )) return base;
    errno = 0;
    value = strtol( text, &end, 10 );
    return !errno && end != text && !*end && value >= low && value <= high ? value : base;
}

#define SHORTCUT_PLUS  (1ull << 10)
#define SHORTCUT_MINUS (1ull << 11)
#define SHORTCUT_L     (1ull << 6)
#define SHORTCUT_R     (1ull << 7)
#define SHORTCUT_UP    (1ull << 13)
#define SHORTCUT_DOWN  (1ull << 15)
#define SHORTCUT_LEFT  (1ull << 12)
#define SHORTCUT_RIGHT (1ull << 14)

/* What the controls offer: - or + and another button, none of them the
 * runtime's own. */
const uint64_t input_shortcut_choices[INPUT_SHORTCUT_CHOICES] =
{
    SHORTCUT_MINUS | (1ull << 2), SHORTCUT_MINUS | (1ull << 8), SHORTCUT_MINUS | (1ull << 9),
    SHORTCUT_MINUS | SHORTCUT_UP, SHORTCUT_MINUS | SHORTCUT_DOWN, SHORTCUT_MINUS | SHORTCUT_LEFT,
    SHORTCUT_MINUS | SHORTCUT_RIGHT, SHORTCUT_MINUS | (1ull << 4), SHORTCUT_MINUS | (1ull << 5),
    SHORTCUT_PLUS | (1ull << 0), SHORTCUT_PLUS | (1ull << 1), SHORTCUT_PLUS | (1ull << 2),
    SHORTCUT_PLUS | (1ull << 3), SHORTCUT_PLUS | (1ull << 8), SHORTCUT_PLUS | (1ull << 9),
    SHORTCUT_PLUS | SHORTCUT_UP, SHORTCUT_PLUS | SHORTCUT_LEFT, SHORTCUT_PLUS | SHORTCUT_RIGHT,
};

#define SHORTCUT_MENU (1ull << 4 | 1ull << 5)   /* both sticks clicked */
/* The runtime's own combinations (runtime.c, xinput_unix.c): the keyboard,
 * the controls, the tasks, quitting and its menu. */
static const uint64_t shortcut_reserved[] =
{
    SHORTCUT_MINUS | (1ull << 1), SHORTCUT_MINUS | (1ull << 0), SHORTCUT_MINUS | (1ull << 3),
    SHORTCUT_MINUS | SHORTCUT_PLUS, SHORTCUT_MENU,
};
/* - and + with L and R alone are no shortcut: they were the menu's, and L or R
 * held keeps - and + from quitting. */
#define SHORTCUT_KEPT (SHORTCUT_MINUS | SHORTCUT_PLUS | SHORTCUT_L | SHORTCUT_R)

static unsigned int shortcut_size( uint64_t buttons )
{
    return (unsigned int)__builtin_popcountll( buttons );
}

int input_shortcut_allowed( uint64_t buttons )
{
    uint64_t digital = 0;

    for (unsigned int i = 0; i < INPUT_SOURCE_COUNT; i++) digital |= input_sources[i].button;
    if ((buttons & ~digital) || shortcut_size( buttons ) < 2 || shortcut_size( buttons ) > 3) return 0;
    for (unsigned int i = 0; i < sizeof(shortcut_reserved) / sizeof(shortcut_reserved[0]); i++)
        if ((buttons & shortcut_reserved[i]) == shortcut_reserved[i]) return 0;
    return (buttons & ~SHORTCUT_KEPT) != 0;
}

static int input_shortcut_single_allowed( uint64_t buttons )
{
    const uint64_t directions = SHORTCUT_UP | SHORTCUT_DOWN | SHORTCUT_LEFT | SHORTCUT_RIGHT;
    uint64_t digital = 0;

    for (unsigned int i = 0; i < INPUT_SOURCE_COUNT; i++) digital |= input_sources[i].button;
    return !(buttons & ~digital) && shortcut_size( buttons ) == 1 && (buttons & directions) != 0;
}

/* "MINUS+X:0x74": the buttons by name, then the keys as key.* has them. */
int input_shortcut_parse( struct input_shortcut *shortcut, const char *text )
{
    struct input_shortcut parsed = {0};
    const char *colon, *p, *keys;

    if (!text) return 0;
    if (!strncasecmp( text, "DOUBLE:", 7 ))
    {
        unsigned int i;

        p = text + 7;
        colon = strchr( p, ':' );
        if (!colon) return 0;
        for (i = 0; i < INPUT_SOURCE_COUNT; i++)
            if (input_sources[i].button && strlen( input_sources[i].name ) == (size_t)(colon - p) &&
                !strncasecmp( input_sources[i].name, p, colon - p )) break;
        if (i == INPUT_SOURCE_COUNT) return 0;
        parsed.buttons = input_sources[i].button;
        parsed.double_tap = 1;
        keys = colon + 1;
    }
    else
    {
        colon = strchr( text, ':' );
        if (!colon) return 0;
        p = text;
        while (p < colon)
        {
            const char *end = p;
            unsigned int i;

            while (end < colon && *end != '+') end++;
            for (i = 0; i < INPUT_SOURCE_COUNT; i++)
                if (input_sources[i].button && strlen( input_sources[i].name ) == (size_t)(end - p) &&
                    !strncasecmp( input_sources[i].name, p, end - p )) break;
            if (i == INPUT_SOURCE_COUNT || (parsed.buttons & input_sources[i].button)) return 0;
            parsed.buttons |= input_sources[i].button;
            p = end < colon ? end + 1 : end;
        }
        keys = colon + 1;
    }
    if ((parsed.double_tap ? !input_shortcut_single_allowed( parsed.buttons ) :
         !input_shortcut_allowed( parsed.buttons )) || !input_binding_parse( &parsed.keys, keys, 0 ) ||
        !parsed.keys.count) return 0;
    *shortcut = parsed;
    return 1;
}

int input_shortcut_save( struct launcher_kv *kv, unsigned int slot, const struct input_shortcut *shortcut )
{
    char key[32], value[160];
    size_t len = 0;

    if (slot >= INPUT_SHORTCUT_MAX) return 0;
    snprintf( key, sizeof(key), "shortcut.%u", slot + 1 );
    if (!shortcut || !shortcut->buttons) return launcher_kv_set( kv, key, NULL );
    if ((shortcut->double_tap ? !input_shortcut_single_allowed( shortcut->buttons ) :
         !input_shortcut_allowed( shortcut->buttons )) || !shortcut->keys.count ||
        shortcut->keys.count > INPUT_CHORD_MAX) return 0;
    if (shortcut->double_tap) len = snprintf( value, sizeof(value), "DOUBLE:" );
    for (unsigned int i = 0; i < INPUT_SOURCE_COUNT; i++)
        if (input_sources[i].button & shortcut->buttons)
        {
            const char *separator = shortcut->double_tap ? "" : (len ? "+" : "");
            len += snprintf( value + len, sizeof(value) - len, "%s%s", separator, input_sources[i].name );
        }
    len += snprintf( value + len, sizeof(value) - len, ":" );
    for (unsigned int i = 0; i < shortcut->keys.count; i++)
        len += snprintf( value + len, sizeof(value) - len, "%s0x%x", i ? "+" : "", shortcut->keys.code[i] );
    return len < sizeof(value) && launcher_kv_set( kv, key, value );
}

/* "- + X": - and + first, as they are held first. */
void input_shortcut_buttons_label( uint64_t buttons, char *out, size_t size )
{
    static const unsigned int order[] = { 9, 8 };
    size_t len = 0;

    if (!size) return;
    out[0] = 0;
    for (unsigned int k = 0; k < 2; k++)
        if (buttons & input_sources[order[k]].button)
            len += snprintf( out + len, size > len ? size - len : 0, "%s%s", len ? " + " : "",
                             input_sources[order[k]].label );
    for (unsigned int i = 0; i < INPUT_SOURCE_COUNT; i++)
        if (i != 8 && i != 9 && (buttons & input_sources[i].button))
            len += snprintf( out + len, size > len ? size - len : 0, "%s%s", len ? " + " : "", input_sources[i].label );
}

void input_shortcut_label( const struct input_shortcut *shortcut, char *out, size_t size )
{
    char buttons[96], keys[160];

    if (!shortcut->buttons)
    {
        snprintf( out, size, "Not set" );
        return;
    }
    input_shortcut_buttons_label( shortcut->buttons, buttons, sizeof(buttons) );
    input_binding_label( &shortcut->keys, 0, keys, sizeof(keys) );
    snprintf( out, size, shortcut->double_tap ? "%s twice: %s" : "%s: %s", buttons, keys );
}

static void input_shortcut_emit_binding( const struct input_binding *binding, uint64_t keys[INPUT_KEY_WORDS],
                                         unsigned int *mouse )
{
    for (unsigned int k = 0; k < binding->count; k++)
    {
        unsigned int code = binding->code[k];

        if (code && code < 256) keys[code / 64] |= 1ull << (code % 64);
        else if (code >= INPUT_MOUSE_LEFT && code < INPUT_WHEEL_UP) *mouse |= 1u << (code - INPUT_MOUSE_LEFT);
    }
}

void input_vibration_key( unsigned int slot, int type, char *out, size_t size )
{
    if (!slot) snprintf( out, size, "vibration-%s", type ? "type" : "button" );
    else snprintf( out, size, "vibration-%s-%u", type ? "type" : "button", slot + 1 );
}

int input_vibration_step( const struct input_profile *p, struct input_vibration_state *s,
                          uint64_t held, int active )
{
    uint64_t buttons[INPUT_VIBRATION_SLOTS], configured = 0, pressed = held & ~s->last_buttons;

    for (unsigned int i = 0; i < INPUT_VIBRATION_SLOTS; i++)
    {
        buttons[i] = 0;
        if (p->vibration_button[i] >= 0 && p->vibration_button[i] < INPUT_VIBRATION_BUTTON_COUNT &&
            p->vibration_type[i] >= 0 && p->vibration_type[i] < INPUT_VIBRATION_TYPE_COUNT)
            buttons[i] = input_sources[p->vibration_button[i]].button;
        configured |= buttons[i];
    }
    s->last_buttons = held;
    /* What is let go, or no longer a slot's, stops; nothing plays while inactive,
     * and a button held through it is no fresh press after. */
    s->latched &= held & configured;
    if (!active)
    {
        s->latched = 0;
        return -1;
    }
    for (unsigned int i = 0; i < INPUT_VIBRATION_SLOTS; i++)
        if (buttons[i] & pressed)
        {
            s->latched |= buttons[i];
            s->recent = (int)i;
        }
    if (!s->latched) return -1;
    /* The last pressed was let go: another still held takes over. */
    if (s->recent < 0 || s->recent >= INPUT_VIBRATION_SLOTS || !(buttons[s->recent] & s->latched))
        for (unsigned int i = 0; i < INPUT_VIBRATION_SLOTS; i++)
            if (buttons[i] & s->latched)
            {
                s->recent = (int)i;
                break;
            }
    return p->vibration_type[s->recent];
}

void input_shortcuts_step( const struct input_profile *p, struct input_shortcut_state *s, uint64_t held,
                           uint64_t now, uint64_t keys[INPUT_KEY_WORDS], unsigned int *mouse,
                           uint64_t *hidden, uint64_t *extra )
{
    uint64_t modifiers = 0, pressed = held & ~s->last_held, released = s->last_held & ~held;
    uint64_t active = 0, double_hidden = 0;
    /* While the runtime's menu chord is held, none of its buttons is a shortcut's. */
    uint64_t match = (held & SHORTCUT_MENU) == SHORTCUT_MENU ? held & ~SHORTCUT_MENU : held;

    for (unsigned int i = 0; i < INPUT_SHORTCUT_MAX; i++)
        modifiers |= p->shortcuts[i].buttons & (SHORTCUT_MINUS | SHORTCUT_PLUS);
    /* Larger combinations first: - + X + Y is not - + X as well. */
    for (unsigned int size = 3; size >= 2; size--)
        for (unsigned int i = 0; i < INPUT_SHORTCUT_MAX; i++)
        {
            const struct input_shortcut *shortcut = &p->shortcuts[i];

            if (!shortcut->buttons || shortcut_size( shortcut->buttons ) != size ||
                (match & shortcut->buttons) != shortcut->buttons || (active & shortcut->buttons)) continue;
            active |= shortcut->buttons;
            input_shortcut_emit_binding( &shortcut->keys, keys, mouse );
        }
    /* A double tap withholds the first press for a short window. If there is
     * no second press, replay the original direction; on a match, pulse the
     * assigned key/mouse action and keep the second direction hidden until up. */
    for (unsigned int i = 0; i < INPUT_SHORTCUT_MAX; i++)
    {
        const struct input_shortcut *shortcut = &p->shortcuts[i];
        uint64_t slot = 1ull << i, button = shortcut->buttons;

        if (!shortcut->double_tap || !button)
        {
            s->double_pending &= ~slot;
            s->double_active &= ~slot;
            s->double_released &= ~slot;
            s->double_replay &= ~slot;
            s->double_output_until[i] = 0;
            continue;
        }
        if (match != held)
        {
            s->double_pending &= ~slot;
            s->double_active &= ~slot;
            s->double_released &= ~slot;
            s->double_replay &= ~slot;
            s->double_output_until[i] = 0;
            continue;
        }
        /* A chord with the direction (- + D-pad up) took it: no press of it
         * waits for a second one, and no tap of it is given to the game
         * after, whichever of the two was pressed first. */
        if ((active | s->spent) & button)
        {
            s->double_pending &= ~slot;
            s->double_released &= ~slot;
            s->double_replay &= ~slot;
            if (now < s->double_output_until[i]) input_shortcut_emit_binding( &shortcut->keys, keys, mouse );
            continue;
        }
        if ((s->double_pending & slot) && now - s->double_since[i] >= INPUT_SHORTCUT_DOUBLE_TAP_NS)
        {
            s->double_pending &= ~slot;
            if (s->double_released & slot)
            {
                if (held & button) s->double_replay |= slot;
                else s->pulse |= button, s->pulse_until = now + INPUT_SHORTCUT_PULSE_NS;
            }
            s->double_released &= ~slot;
        }
        if (pressed & button)
        {
            if (s->double_pending & slot)
            {
                s->double_pending &= ~slot;
                s->double_released &= ~slot;
                s->double_active |= slot;
                s->double_output_until[i] = now + INPUT_SHORTCUT_PULSE_NS;
            }
            else s->double_pending |= slot, s->double_since[i] = now, s->double_released &= ~slot;
        }
        if (released & button)
        {
            if (s->double_pending & slot) s->double_released |= slot;
            s->double_active &= ~slot;
            if (s->double_replay & slot)
            {
                s->double_replay &= ~slot;
                s->pulse |= button;
                s->pulse_until = now + INPUT_SHORTCUT_PULSE_NS;
            }
        }
        if ((held & button) && ((s->double_pending | s->double_active) & slot)) double_hidden |= button;
        if (now < s->double_output_until[i]) input_shortcut_emit_binding( &shortcut->keys, keys, mouse );
    }
    /* A - or + that a shortcut starts with waits for the rest of it; what
     * else is pressed meanwhile, with it or after, makes it no tap. */
    if (pressed & modifiers & ~s->waiting)
    {
        if (!s->waiting) s->waiting_since = now, s->others = 0, s->fired = 0;
        s->waiting |= pressed & modifiers;
    }
    if (s->waiting) s->others |= pressed & ~s->waiting;
    if (active) s->fired = 1;
    /* Tapped alone: the game gets it, briefly. */
    if ((released & s->waiting) && !s->others && !s->fired)
    {
        s->pulse |= released & s->waiting;
        s->pulse_until = now + INPUT_SHORTCUT_PULSE_NS;
    }
    s->waiting &= held;
    if (s->waiting && !active && now - s->waiting_since >= INPUT_SHORTCUT_WAIT_NS) s->waiting = 0;
    if (!s->waiting) s->waiting_since = 0, s->others = 0, s->fired = 0;
    s->spent = (s->spent | active) & held;
    if (s->pulse && now >= s->pulse_until) s->pulse = 0;
    *hidden = s->waiting | s->spent | double_hidden;
    *extra = s->pulse & ~held;
    s->last_held = held;
}

const unsigned char input_hotbar_sources[INPUT_HOTBAR_BUTTONS] = { 14, 12, 15, 13, 3, 2, 0, 1 };

void input_hotbar_name( char out[INPUT_HOTBAR_NAME_MAX], const char *text )
{
    size_t len = 0;

    while (*text && len < INPUT_HOTBAR_NAME_MAX - 1)
    {
        unsigned char c = (unsigned char)*text++;

        if (c < 0x20 || c == 0x7f || (!len && c == ' ')) continue;
        out[len++] = (char)c;
    }
    /* Cut inside a character: all of that one goes. */
    if (((unsigned char)*text & 0xc0) == 0x80)
    {
        while (len && ((unsigned char)out[len - 1] & 0xc0) == 0x80) len--;
        if (len) len--;
    }
    while (len && out[len - 1] == ' ') len--;
    out[len] = 0;
}

int input_hotbar_parse( struct input_hotbar_slot *slot, const char *text )
{
    struct input_hotbar_slot parsed = {0};
    const char *colon = strchr( text, ':' );
    char keys[80];
    size_t len = colon ? (size_t)(colon - text) : strlen( text );

    if (len >= sizeof(keys)) return 0;
    memcpy( keys, text, len );
    keys[len] = 0;
    if (!input_binding_parse( &parsed.keys, keys, 0 )) return 0;
    for (unsigned int i = 0; i < parsed.keys.count; i++)   /* the pointer is the sticks' */
        if (parsed.keys.code[i] >= INPUT_MOUSE_UP && parsed.keys.code[i] < INPUT_MOUSE_END) return 0;
    if (colon && parsed.keys.count) input_hotbar_name( parsed.name, colon + 1 );
    *slot = parsed;
    return 1;
}

int input_hotbar_save( struct launcher_kv *kv, unsigned int slot, const struct input_hotbar_slot *value )
{
    char key[32], text[128] = "none", name[INPUT_HOTBAR_NAME_MAX];
    size_t len = 0;

    if (slot >= INPUT_HOTBAR_SLOTS || (value && value->keys.count > INPUT_CHORD_MAX)) return 0;
    snprintf( key, sizeof(key), "hotbar.%u", slot + 1 );
    if (!value) return launcher_kv_set( kv, key, NULL );
    for (unsigned int i = 0; i < value->keys.count; i++)
        len += snprintf( text + len, sizeof(text) - len, "%s0x%x", i ? "+" : "", value->keys.code[i] );
    if (value->keys.count)
    {
        struct input_hotbar_slot check;

        input_hotbar_name( name, value->name );
        if (name[0]) snprintf( text + len, sizeof(text) - len, ":%s", name );
        if (!input_hotbar_parse( &check, text )) return 0;
    }
    return launcher_kv_set( kv, key, text );
}

static const char *hotbar_key_label( unsigned int code )
{
    static const char *const mouse[] = { "Click", "R click", "M click", "Mouse 4", "Mouse 5",
                                         "Wheel up", "Wheel down", "Wheel left", "Wheel right" };

    switch (code)
    {
    case 0x10: case 0xa0: case 0xa1: return "Shift";
    case 0x11: case 0xa2: case 0xa3: return "Ctrl";
    case 0x12: case 0xa4: case 0xa5: return "Alt";
    case 0x5b: case 0x5c: return "Win";
    }
    if (code >= INPUT_MOUSE_LEFT && code < INPUT_MOUSE_UP) return mouse[code - INPUT_MOUSE_LEFT];
    return input_key_label( code );
}

void input_hotbar_label( const struct input_hotbar_slot *slot, char *out, size_t size )
{
    size_t len = 0;

    if (!size) return;
    out[0] = 0;
    if (slot->keys.count && slot->name[0])
    {
        snprintf( out, size, "%s", slot->name );
        return;
    }
    for (unsigned int i = 0; i < slot->keys.count && len < size; i++)
    {
        const char *label = hotbar_key_label( slot->keys.code[i] );
        char number[16];

        snprintf( number, sizeof(number), "0x%02x", slot->keys.code[i] );
        len += snprintf( out + len, size - len, "%s%s", i ? "+" : "", label ? label : number );
    }
}

static const unsigned char hotbar_trigger_sources[2][2] = { { 6, 7 }, { 4, 5 } };   /* ZL ZR, L R */

void input_hotbar_set_label( int mode, unsigned int set, const char *between, char *out, size_t size )
{
    const unsigned char *t = hotbar_trigger_sources[mode == INPUT_HOTBAR_L_R];
    const char *left = input_sources[t[0]].label, *right = input_sources[t[1]].label;

    if (set < 2) snprintf( out, size, "%s", set ? right : left );
    else snprintf( out, size, "%s%s%s", set == 2 ? left : right, between, set == 2 ? right : left );
}

static int hotbar_set_used( const struct input_profile *p, unsigned int set )
{
    for (unsigned int i = 0; i < INPUT_HOTBAR_BUTTONS; i++)
        if (p->hotbar_slots[set * INPUT_HOTBAR_BUTTONS + i].keys.count) return 1;
    return 0;
}

void input_hotbar_triggers( const struct input_profile *p, uint64_t triggers[2] )
{
    int both;

    triggers[0] = triggers[1] = 0;
    if (p->hotbar <= INPUT_HOTBAR_OFF || p->hotbar >= INPUT_HOTBAR_MODE_COUNT) return;
    both = hotbar_set_used( p, 2 ) || hotbar_set_used( p, 3 );
    for (unsigned int t = 0; t < 2; t++)
        if (both || hotbar_set_used( p, t ))
            triggers[t] = input_sources[hotbar_trigger_sources[p->hotbar == INPUT_HOTBAR_L_R][t]].button;
}

void input_hotbar_step( const struct input_profile *p, struct input_hotbar_state *s, uint64_t held,
                        uint64_t now, uint64_t keys[INPUT_KEY_WORDS], unsigned int *mouse, unsigned int *wheels,
                        uint64_t *hidden, uint64_t *taken, uint64_t *extra, struct input_hotbar_view *view )
{
    const uint64_t others = held & (SHORTCUT_MINUS | SHORTCUT_PLUS);
    uint64_t triggers[2], pressed = held & ~s->last_held, down = 0, slots = 0;
    int set = -1;

    *view = (struct input_hotbar_view){ 0, -1, 0 };
    *hidden = *taken = *extra = 0;
    input_hotbar_triggers( p, triggers );
    if (!(triggers[0] | triggers[1]))
    {
        memset( s, 0, sizeof(*s) );
        s->last_held = held;
        return;
    }
    view->sides = (triggers[0] ? 1 : 0) | (triggers[1] ? 2 : 0);
    if (others) s->used = 1;
    for (int t = 0; t < 2; t++)
    {
        if (!triggers[t] || !(pressed & triggers[t]) || others) continue;
        s->mine |= triggers[t];
        s->used = s->first != 0;
        if (!s->first) s->first = t + 1, s->since = now;
    }
    /* Tapped alone: the game gets it, briefly, as the shortcuts' - and +. */
    if ((s->mine & ~held) && !s->used && now - s->since < INPUT_HOTBAR_TAP_NS)
    {
        s->pulse |= s->mine & ~held;
        s->pulse_until = now + INPUT_SHORTCUT_PULSE_NS;
    }
    s->mine &= held & (triggers[0] | triggers[1]);
    if (s->first && !(s->mine & triggers[s->first - 1]))
        s->first = triggers[2 - s->first] & s->mine ? 3 - s->first : 0;
    if (s->first && !others)
    {
        set = s->first - 1;
        /* Both held, and nothing on that pair: the one pressed last. */
        if (s->mine == (triggers[0] | triggers[1]) && triggers[0] && triggers[1])
            set = hotbar_set_used( p, 1 + s->first ) ? 1 + s->first : 2 - s->first;
    }
    for (unsigned int i = 0; i < INPUT_HOTBAR_BUTTONS; i++)
    {
        const uint64_t button = input_sources[input_hotbar_sources[i]].button;

        slots |= button;
        if (!(held & button) || (pressed & button)) s->slot[i] = 0;
        if ((pressed & button) && set >= 0)
        {
            s->slot[i] = set * INPUT_HOTBAR_BUTTONS + i + 1;
            s->used = 1;
        }
        if (!s->slot[i]) continue;
        /* Down until its own button is let go, whatever the trigger does. */
        const struct input_binding *binding = &p->hotbar_slots[s->slot[i] - 1].keys;
        down |= button;
        view->pressed |= 1u << (s->slot[i] - 1);
        input_shortcut_emit_binding( binding, keys, mouse );
        for (unsigned int k = 0; k < binding->count; k++)
            if (binding->code[k] >= INPUT_WHEEL_UP && binding->code[k] < INPUT_MOUSE_UP)
                *wheels |= 1u << (binding->code[k] - INPUT_WHEEL_UP);
    }
    if (s->pulse && now >= s->pulse_until) s->pulse = 0;
    view->set = set;
    *taken = down | (others ? 0 : s->mine);
    /* The game's own look at the controller may come before the next poll:
     * what would be the hotbar's then is kept from it already, and what the
     * game holds stays its own until let go. */
    *hidden = down | s->mine;
    if (!others) *hidden |= (triggers[0] | triggers[1]) & ~held;
    if (set >= 0) *hidden |= slots & ~held;
    *extra = s->pulse & ~held;
    s->last_held = held;
}

void input_profile_apply( struct input_profile *p, const struct launcher_kv *kv )
{
    char name[64], value[128];

    for (unsigned int i = 0; i < INPUT_SOURCE_COUNT; i++)
    {
        if (launcher_kv_get( kv, input_sources[i].name, value, sizeof(value) ))
        {
            struct input_binding parsed;
            if (!input_binding_parse( &parsed, value, 0 )) continue;
            if (i >= 16 && i < 20)
            {
                if (!parsed.count) p->left_inherit |= 1u << (i - 16);
                else p->left_inherit &= ~(1u << (i - 16));
            }
            if ((i == 0 || i == 1) && !parsed.count)
                parsed = (struct input_binding){ { INPUT_MOUSE_LEFT + i }, 1 };
            p->keys[i] = parsed;
        }
    }
    for (unsigned int i = 0; i < INPUT_SOURCE_COUNT; i++)
    {
        snprintf( name, sizeof(name), "pad.%s", input_sources[i].name );
        if (launcher_kv_get( kv, name, value, sizeof(value) ) &&
            input_binding_parse( &p->pad[i], value, 1 ) && i < 4)
            p->pad_custom |= 1u << i;
        snprintf( name, sizeof(name), "key.%s", input_sources[i].name );
        if (launcher_kv_get( kv, name, value, sizeof(value) ) && input_binding_parse( &p->keys[i], value, 0 ) &&
            i >= 16 && i < 20) p->left_inherit &= ~(1u << (i - 16));
        snprintf( name, sizeof(name), "repeat.%s", input_sources[i].name );
        if (setting( kv, name, !!(p->repeat & (1u << i)), 0, 1 )) p->repeat |= 1u << i;
        else p->repeat &= ~(1u << i);
    }
    for (unsigned int i = 0; i < 4; i++) if (p->left_inherit & (1u << i)) p->keys[16 + i] = p->keys[12 + i];
    p->mode = setting( kv, "input-mode", p->mode, INPUT_CONTROLLER, INPUT_KEYBOARD_MOUSE );
    if (launcher_kv_get( kv, "button-layout", value, sizeof(value) ))
    {
        if (!strcasecmp( value, "switch" ) || !strcasecmp( value, "nintendo" ) || !strcasecmp( value, "bayx" ))
            p->face_layout = 1;
        else if (!strcasecmp( value, "xbox" ) || !strcasecmp( value, "abxy" ))
            p->face_layout = 0;
        else
            p->face_layout = setting( kv, "button-layout", p->face_layout, 0, 1 );
    }
    for (unsigned int i = 0; i < 4; i++)
    {
        if (p->pad_custom & (1u << i)) continue;
        p->pad[i] = (struct input_binding){ { p->face_layout ? (uint16_t)((i ^ 1) + 1) : (uint16_t)(i + 1) }, 1 };
    }
    p->deadzone[0] = setting( kv, "left-deadzone", p->deadzone[0], 0, 25 );
    p->deadzone[1] = setting( kv, "right-deadzone", p->deadzone[1], 0, 25 );
    p->keyboard_auto = setting( kv, "keyboard-auto", p->keyboard_auto, 0, 1 );
    p->pad_always = setting( kv, "gamepad-always", p->pad_always, 0, 1 );
    p->keyboard_opacity = setting( kv, "keyboard-opacity", p->keyboard_opacity, INPUT_KEYBOARD_OPACITY_MIN, 100 );
    p->menu_opacity = setting( kv, "menu-opacity", p->menu_opacity, INPUT_KEYBOARD_OPACITY_MIN, 100 );
    p->mouse_acceleration = setting( kv, "mouse-acceleration", p->mouse_acceleration, 0, 1 );
    p->stick_smooth = setting( kv, "stick-smooth", p->stick_smooth, 0, 1 );
    p->mouse_speed = setting( kv, "mouse-speed", p->mouse_speed,
                              INPUT_MOUSE_SPEED_MIN, INPUT_MOUSE_SPEED_MAX );
    for (unsigned int i = 0; i < INPUT_VIBRATION_SLOTS; i++)
    {
        char key[32];

        input_vibration_key( i, 0, key, sizeof(key) );
        p->vibration_button[i] = setting( kv, key, p->vibration_button[i],
                                          INPUT_VIBRATION_BUTTON_NONE, INPUT_VIBRATION_BUTTON_COUNT - 1 );
        input_vibration_key( i, 1, key, sizeof(key) );
        p->vibration_type[i] = setting( kv, key, p->vibration_type[i], 0, INPUT_VIBRATION_TYPE_COUNT - 1 );
    }
    /* A slot the file has replaces the one before it; "none" empties it. */
    for (unsigned int i = 0; i < INPUT_SHORTCUT_MAX; i++)
    {
        snprintf( name, sizeof(name), "shortcut.%u", i + 1 );
        if (!launcher_kv_get( kv, name, value, sizeof(value) )) continue;
        if (!strcasecmp( value, "none" )) memset( &p->shortcuts[i], 0, sizeof(p->shortcuts[i]) );
        else input_shortcut_parse( &p->shortcuts[i], value );
    }
    p->hotbar = setting( kv, "hotbar", p->hotbar, 0, INPUT_HOTBAR_MODE_COUNT - 1 );
    p->hotbar_show = setting( kv, "hotbar-show", p->hotbar_show, 0, INPUT_HOTBAR_SHOW_COUNT - 1 );
    p->hotbar_opacity = setting( kv, "hotbar-opacity", p->hotbar_opacity, INPUT_KEYBOARD_OPACITY_MIN, 100 );
    for (unsigned int i = 0; i < INPUT_HOTBAR_SLOTS; i++)
    {
        snprintf( name, sizeof(name), "hotbar.%u", i + 1 );
        if (launcher_kv_get( kv, name, value, sizeof(value) )) input_hotbar_parse( &p->hotbar_slots[i], value );
    }
}

int input_profile_global( const char *root, int keyboard_auto, struct input_profile *profile,
                          struct launcher_kv *editable, char *path, size_t size )
{
    /* off the stack: a launcher_kv is 8 KB, and the settings menu reads the profile on a thread with little of it */
    struct launcher_kv *legacy = malloc( sizeof(*legacy) );
    int ok;

    if (!legacy) return 0;
    input_profile_defaults( profile, keyboard_auto );
    ok = (size_t)snprintf( path, size, "%s/keys.txt", root ) < size && launcher_kv_load( legacy, path );
    if (ok) input_profile_apply( profile, legacy );
    free( legacy );
    if (!ok) return 0;
    if ((size_t)snprintf( path, size, "%s/config/keys.txt", root ) >= size || !launcher_kv_load( editable, path )) return 0;
    input_profile_apply( profile, editable );
    return 1;
}

int input_profile_program( const char *root, const char *program, int keyboard_auto,
                           struct input_profile *profile, struct launcher_kv *editable, char *path, size_t size )
{
    struct launcher_kv *global = malloc( sizeof(*global) );
    size_t len = strlen( program );
    int ok;

    if (!global) return 0;
    ok = input_profile_global( root, keyboard_auto, profile, global, path, size );
    free( global );
    if (!ok) return 0;
    if (len > 4 && !strcasecmp( program + len - 4, ".exe" ))
    {
        if ((size_t)snprintf( path, size, "%.*s.keys.txt", (int)len - 4, program ) >= size ||
            !launcher_kv_load( editable, path )) return 0;
        input_profile_apply( profile, editable );
    }
    if (!launcher_program_settings_path( root, program, path, size ) || !launcher_kv_load( editable, path )) return 0;
    input_profile_apply( profile, editable );
    return 1;
}

int input_profile_save( const struct launcher_kv *kv, const char *path )
{
    char parent[768], *slash;
    if (strlen( path ) >= sizeof(parent)) return 0;
    strcpy( parent, path );
    if ((slash = strrchr( parent, '/' )))
    {
        *slash = 0;
        if (mkdir( parent, 0777 ) && errno != EEXIST) return 0;
    }
    return launcher_kv_save( kv, path );
}

int input_binding_save( struct launcher_kv *kv, int source, int controller, const struct input_binding *binding )
{
    char key[64], value[80] = "none";
    size_t len = 0;
    if (source < 0 || source >= INPUT_SOURCE_COUNT || (binding && binding->count > INPUT_CHORD_MAX)) return 0;
    snprintf( key, sizeof(key), "%s.%s", controller ? "pad" : "key", input_sources[source].name );
    if (binding)
        for (unsigned int i = 0; i < binding->count; i++)
            len += snprintf( value + len, sizeof(value) - len, "%s0x%x", i ? "+" : "", binding->code[i] );
    return launcher_kv_set( kv, key, binding ? value : NULL );
}

int input_repeat_save( struct launcher_kv *kv, int source, int repeat )
{
    char key[64];
    if (source < 0 || source >= INPUT_SOURCE_COUNT) return 0;
    snprintf( key, sizeof(key), "repeat.%s", input_sources[source].name );
    return launcher_kv_set( kv, key, repeat < 0 ? NULL : repeat ? "1" : "0" );
}

void input_binding_label( const struct input_binding *binding, int controller, char *out, size_t size )
{
    size_t len = 0;
    if (!size) return;
    snprintf( out, size, "Unassigned" );
    for (unsigned int i = 0; i < binding->count && len < size; i++)
    {
        char number[16];
        unsigned int code = binding->code[i];
        const char *label = controller && code && code <= INPUT_PAD_TARGET_COUNT ? input_pad_labels[code - 1] : input_key_label( code );
        snprintf( number, sizeof(number), "0x%02x", code );
        len += snprintf( out + len, size - len, "%s%s", i ? " + " : "", label ? label : number );
    }
}

void input_filter_stick( int *x, int *y, int deadzone )
{
    if (!deadzone) return;
    double length = hypot( *x, *y ), limit = 32767.0 * deadzone / 100;
    if (length <= limit) { *x = *y = 0; return; }
    double scale = (fmin( length, 32767 ) - limit) * 32767 / ((32767 - limit) * length);
    *x = lround( *x * scale );
    *y = lround( *y * scale );
}

static int source_value( const struct input_pad *raw, unsigned int source )
{
    if (input_sources[source].button) return raw->buttons & input_sources[source].button ? 32767 : 0;
    unsigned int direction = (source - 16) % 4;
    int x = raw->axis[((source - 16) / 4) * 2];
    int y = raw->axis[((source - 16) / 4) * 2 + 1];
    int value = direction == 0 ? y : direction == 1 ? -y : direction == 2 ? -x : x;
    return value > 32768 ? 32768 : value > 0 ? value : 0;
}

void input_map_pad( const struct input_profile *profile, const struct input_pad *raw, struct input_pad *mapped )
{
    int values[INPUT_PAD_TARGET_COUNT] = {0};
    struct input_pad filtered = *raw;
    input_filter_stick( &filtered.axis[0], &filtered.axis[1], profile->deadzone[0] );
    input_filter_stick( &filtered.axis[2], &filtered.axis[3], profile->deadzone[1] );
    memset( mapped, 0, sizeof(*mapped) );
    for (unsigned int i = 0; i < INPUT_SOURCE_COUNT; i++)
    {
        int strength = source_value( &filtered, i );
        const struct input_binding *binding = profile->pad + i;
        for (unsigned int j = 0; strength && j < binding->count; j++)
        {
            unsigned int target = binding->code[j] - 1;
            if (target < INPUT_PAD_TARGET_COUNT && strength > values[target]) values[target] = strength;
        }
    }
    for (unsigned int i = 0; i < 16; i++) if (values[i] > 12000) mapped->buttons |= input_sources[i].button;
    for (unsigned int i = 0; i < 2; i++)
    {
        mapped->axis[i * 2] = values[19 + i * 4] - values[18 + i * 4];
        mapped->axis[i * 2 + 1] = values[16 + i * 4] - values[17 + i * 4];
        if (mapped->axis[i * 2] > 32767) mapped->axis[i * 2] = 32767;
        if (mapped->axis[i * 2 + 1] > 32767) mapped->axis[i * 2 + 1] = 32767;
    }
}

void input_map_keys( const struct input_profile *profile, const struct input_pad *raw, struct input_output *output )
{
    struct input_pad filtered = *raw;
    int motion[4] = {0};
    input_filter_stick( &filtered.axis[0], &filtered.axis[1], profile->deadzone[0] );
    input_filter_stick( &filtered.axis[2], &filtered.axis[3], profile->deadzone[1] );
    memset( output, 0, sizeof(*output) );
    for (unsigned int i = 0; i < INPUT_SOURCE_COUNT; i++)
    {
        int strength = source_value( &filtered, i );
        const struct input_binding *binding = profile->keys + i;
        for (unsigned int j = 0; j < binding->count; j++)
        {
            unsigned int code = binding->code[j];
            if (code >= INPUT_MOUSE_UP && code < INPUT_MOUSE_END)
            {
                /* The pointer has a curve of its own (pointer_cursor.h). The
                 * profile's deadzone is a gate in front of it: a stick the
                 * program is told to ignore does not creep the pointer either,
                 * and above the gate the pointer keeps its full travel. */
                int value = strength ? source_value( raw, i ) : 0;
                if (value > motion[code - INPUT_MOUSE_UP]) motion[code - INPUT_MOUSE_UP] = value;
                continue;
            }
            if (strength <= 12000) continue;
            if (code && code < 256)
            {
                output->keys[code / 64] |= 1ull << (code % 64);
                if ((profile->repeat & (1u << i)) && !input_key_modifier( code ))
                    output->repeat[code / 64] |= 1ull << (code % 64);
            }
            else if (code >= INPUT_MOUSE_LEFT && code < INPUT_WHEEL_UP) output->buttons |= 1u << (code - INPUT_MOUSE_LEFT);
            else if (code >= INPUT_WHEEL_UP && code < INPUT_MOUSE_UP) output->wheels |= 1u << (code - INPUT_WHEEL_UP);
        }
    }
    output->mouse_x = motion[3] - motion[2];
    output->mouse_y = motion[0] - motion[1];
    output->mouse_x = output->mouse_x < -32768 ? -32768 : output->mouse_x > 32767 ? 32767 : output->mouse_x;
    output->mouse_y = output->mouse_y < -32768 ? -32768 : output->mouse_y > 32767 ? 32767 : output->mouse_y;
}

void input_key_edges_update( struct input_key_edges *edges, const uint64_t held[INPUT_KEY_WORDS] )
{
    for (unsigned int i = 0; i < INPUT_KEY_WORDS; i++)
    {
        edges->pressed[i] |= held[i] & ~edges->held[i];
        edges->released[i] |= edges->held[i] & ~held[i];
        edges->held[i] = held[i];
    }
}

void input_key_edges_take( struct input_key_edges *edges, struct input_key_edges *out )
{
    *out = *edges;
    memset( edges->pressed, 0, sizeof(edges->pressed) );
    memset( edges->released, 0, sizeof(edges->released) );
}

int input_key_modifier( unsigned int code )
{
    return (code >= 0x10 && code <= 0x12) || (code >= 0xa0 && code <= 0xa5) || code == 0x5b || code == 0x5c;
}

/* Windows repeats a held key; nothing does it here, so a game that scrolls on
 * WM_KEYDOWN moved once per stick push. Only keys of a source with its repeat
 * flag repeat: a repeated hotkey such as F1 or P would toggle again. */
unsigned int input_key_repeats( const uint64_t held[INPUT_KEY_WORDS], const uint64_t repeat[INPUT_KEY_WORDS],
                                uint64_t now_ns, uint64_t due[INPUT_KEY_WORDS * 64],
                                struct input_key_event events[INPUT_KEY_EVENT_MAX], unsigned int count )
{
    for (unsigned int code = 1; code < INPUT_KEY_WORDS * 64; code++)
    {
        if (!(held[code / 64] & repeat[code / 64] & (1ull << (code % 64)))) due[code] = 0;
        else if (!due[code]) due[code] = now_ns + INPUT_KEY_REPEAT_DELAY_NS;
        else if (now_ns >= due[code] && count < INPUT_KEY_EVENT_MAX)
        {
            due[code] = now_ns + INPUT_KEY_REPEAT_INTERVAL_NS;
            events[count++] = (struct input_key_event){ code, 1 };
        }
    }
    return count;
}

unsigned int input_key_events( const struct input_key_edges *edges, uint64_t delivered[INPUT_KEY_WORDS],
                               struct input_key_event events[INPUT_KEY_EVENT_MAX] )
{
    unsigned int count = 0;
    for (unsigned int phase = 0; phase < 6; phase++)
        for (unsigned int word = 0; word < INPUT_KEY_WORDS; word++)
        {
            uint64_t release = delivered[word] & (~edges->held[word] | edges->released[word]);
            uint64_t press = (edges->held[word] | edges->pressed[word]) & (~delivered[word] | release);
            uint64_t pending = phase < 2 ? release : phase < 4 ? press : press & ~edges->held[word];
            while (pending)
            {
                unsigned int bit = __builtin_ctzll( pending ), code = word * 64 + bit;
                int modifier = input_key_modifier( code );
                pending &= pending - 1;
                if (modifier != (phase == 1 || phase == 2 || phase == 5)) continue;
                events[count++] = (struct input_key_event){ code, phase == 2 || phase == 3 };
            }
        }
    memcpy( delivered, edges->held, sizeof(edges->held) );
    return count;
}
