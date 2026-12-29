#ifndef AUTORUN_INPUT_PROFILE_H
#define AUTORUN_INPUT_PROFILE_H

#include <stdint.h>
#include "input_events.h"
#include "launcher_settings.h"

#define INPUT_CHORD_MAX 4
#define INPUT_SOURCE_COUNT 24
#define INPUT_PAD_TARGET_COUNT 24

/* The analog-stick cursor's speed, as a percentage of the built-in one: the
 * stick sets how fast the pointer moves, and this scales that. 100 is the
 * default (see pointer_cursor.h); lower is finer, higher crosses the screen
 * sooner. The picker offers INPUT_MOUSE_SPEED_COUNT stops from
 * input_mouse_speed_values. */
#define INPUT_MOUSE_SPEED_DEFAULT 100
#define INPUT_MOUSE_SPEED_MIN 25
#define INPUT_MOUSE_SPEED_MAX 400
#define INPUT_MOUSE_SPEED_COUNT 7
static const int input_mouse_speed_values[INPUT_MOUSE_SPEED_COUNT] = { 25, 50, 75, 100, 150, 200, 400 };

enum input_vibration_type
{
    INPUT_VIBRATION_PULSE, INPUT_VIBRATION_LOW, INPUT_VIBRATION_HIGH, INPUT_VIBRATION_TYPE_COUNT
};
#define INPUT_VIBRATION_BUTTON_NONE (-1)
#define INPUT_VIBRATION_BUTTON_COUNT 16
/* Buttons that vibrate while held, each with its own type. */
#define INPUT_VIBRATION_SLOTS 4
/* The floating keyboard's opacity, percent: 100 covers the game. */
#define INPUT_KEYBOARD_OPACITY_MIN 25
#define INPUT_KEYBOARD_OPACITY_STEP 15
#define INPUT_KEYBOARD_OPACITY_COUNT 6
#define INPUT_MENU_OPACITY_DEFAULT 85

enum input_mode { INPUT_CONTROLLER = 1, INPUT_KEYBOARD_MOUSE };
enum input_mouse_code
{
    INPUT_MOUSE_LEFT = 0x100, INPUT_MOUSE_RIGHT, INPUT_MOUSE_MIDDLE, INPUT_MOUSE_X1, INPUT_MOUSE_X2,
    INPUT_WHEEL_UP, INPUT_WHEEL_DOWN, INPUT_WHEEL_LEFT, INPUT_WHEEL_RIGHT,
    INPUT_MOUSE_UP, INPUT_MOUSE_DOWN, INPUT_MOUSE_MOVE_LEFT, INPUT_MOUSE_MOVE_RIGHT,
    INPUT_MOUSE_END
};

struct input_binding { uint16_t code[INPUT_CHORD_MAX]; unsigned int count; };
struct input_source { const char *name, *label; uint64_t button; };

/* A game's shortcuts: two or three controller buttons together, or a D-pad
 * direction double-tapped, type keys (or click) in either input mode.
 * buttons is the HID mask (input_sources' button); keys a binding of keys and
 * mouse buttons, as a key.* one. A combination the runtime itself answers
 * (- with A, B or Y; + and -; - + L R) cannot be one, nor can one made only
 * of those buttons, which pressing the runtime's menu chord would type. */
#define INPUT_SHORTCUT_MAX 8
#define INPUT_SHORTCUT_CHOICES 18
#define INPUT_SHORTCUT_DOUBLE_CHOICES 4
/* A - or + of a shortcut waits this long for the rest of it before the game
 * sees it, and one tapped alone reaches the game for this long. */
#define INPUT_SHORTCUT_WAIT_NS  250000000ull
#define INPUT_SHORTCUT_PULSE_NS 80000000ull
#define INPUT_SHORTCUT_DOUBLE_TAP_NS 250000000ull
struct input_shortcut { uint64_t buttons; struct input_binding keys; int double_tap; };
extern const uint64_t input_shortcut_choices[INPUT_SHORTCUT_CHOICES];
/* Across polls: chord buttons held back, single taps awaiting a second press,
 * and short output pulses for recognized double taps. */
struct input_shortcut_state
{
    uint64_t last_held, waiting, waiting_since, others, spent, pulse, pulse_until;
    uint64_t double_pending, double_active, double_released, double_replay;
    uint64_t double_since[INPUT_SHORTCUT_MAX], double_output_until[INPUT_SHORTCUT_MAX];
    int fired;
};
/* The hotbar, a cross one: while a trigger is held the D-pad and the face
 * buttons are eight slots, each of which types its keys (or clicks, or turns
 * the wheel). Four sets of them: the left trigger, the right one, the left
 * one held and then the right one, and the right one and then the left. A
 * slot may have a name of its own, shown in place of its keys. A trigger none
 * of whose sets has a slot stays the game's. */
#define INPUT_HOTBAR_SETS 4
#define INPUT_HOTBAR_BUTTONS 8
#define INPUT_HOTBAR_SLOTS (INPUT_HOTBAR_SETS * INPUT_HOTBAR_BUTTONS)
#define INPUT_HOTBAR_NAME_MAX 32   /* bytes of UTF-8, with the end */
#define INPUT_HOTBAR_OPACITY_DEFAULT 85
/* A trigger let go this soon, with nothing pressed, was meant for the game. */
#define INPUT_HOTBAR_TAP_NS 250000000ull
enum input_hotbar_mode { INPUT_HOTBAR_OFF, INPUT_HOTBAR_ZL_ZR, INPUT_HOTBAR_L_R, INPUT_HOTBAR_MODE_COUNT };
enum input_hotbar_show
{
    INPUT_HOTBAR_SHOW_HELD, INPUT_HOTBAR_SHOW_ALWAYS, INPUT_HOTBAR_SHOW_NEVER, INPUT_HOTBAR_SHOW_COUNT
};
struct input_hotbar_slot { struct input_binding keys; char name[INPUT_HOTBAR_NAME_MAX]; };
/* input_sources indices of a set's slots: the D-pad left, up, right and down,
 * then the face button on the left, at the top, on the right and at the bottom. */
extern const unsigned char input_hotbar_sources[INPUT_HOTBAR_BUTTONS];
struct input_hotbar_state
{
    uint64_t last_held, mine, pulse, pulse_until, since;
    int first, used;                       /* the trigger pressed first, 1 or 2; not a tap */
    unsigned char slot[INPUT_HOTBAR_BUTTONS];   /* the slot (from 1) each button holds down */
};
/* What a poll says of it, for the picture: the triggers that are its own (bit
 * 0 the left, 1 the right), the set held or -1, and the slots down. */
struct input_hotbar_view { unsigned int sides; int set; uint32_t pressed; };
struct input_profile
{
    struct input_binding pad[INPUT_SOURCE_COUNT], keys[INPUT_SOURCE_COUNT];
    int mode, face_layout, deadzone[2], keyboard_auto;
    /* 1: in keyboard and mouse mode a game's XInput still finds a controller,
     * with nothing held, so that one that looks only as it starts can be
     * switched to it while it runs. */
    int pad_always;
    int keyboard_opacity;   /* percent, of the floating keyboard over the game */
    int menu_opacity;       /* percent, of the settings menu's background */
    unsigned int left_inherit, pad_custom;
    unsigned int repeat;   /* bit per source: its keys repeat while held, as on a keyboard */
    int mouse_speed;   /* percent of the built-in cursor speed; 100 is the default */
    /* 1, the default: the stick's speed grows with the square of its tilt and
     * Windows reports its usual pointer acceleration (Enhance pointer
     * precision). 0: the speed follows the tilt in a straight line and Windows
     * reports none, for a game that applies it to the mouse itself. */
    int mouse_acceleration;
    int stick_smooth;   /* 1, the default: the stick moves the pointer smoothly (pointer_cursor.h) in place of the above curves */
    int vibration_button[INPUT_VIBRATION_SLOTS]; /* input_sources index, or INPUT_VIBRATION_BUTTON_NONE */
    int vibration_type[INPUT_VIBRATION_SLOTS];   /* enum input_vibration_type */
    struct input_shortcut shortcuts[INPUT_SHORTCUT_MAX];
    int hotbar, hotbar_show;   /* enum input_hotbar_mode, enum input_hotbar_show */
    int hotbar_opacity;        /* percent, of its picture over the game */
    struct input_hotbar_slot hotbar_slots[INPUT_HOTBAR_SLOTS];
};
/* Vibration latches on a fresh press and stays active until release or an
 * inactive poll; last_buttons prevents a held button returning from a menu
 * from starting a new pattern. latched holds the slots' buttons pressed
 * fresh and still held; recent is the slot pressed last, whose type plays. */
struct input_vibration_state { uint64_t last_buttons, latched; int recent; };
struct input_pad { uint64_t buttons; int axis[4]; };
struct input_output
{
    uint64_t keys[INPUT_KEY_WORDS], repeat[INPUT_KEY_WORDS];
    unsigned int buttons, wheels;
    int mouse_x, mouse_y;
};

extern const struct input_source input_sources[INPUT_SOURCE_COUNT];
extern const char *const input_pad_labels[INPUT_PAD_TARGET_COUNT];
extern const char *const input_mode_labels[2];
extern const char *const input_face_layout_labels[2];
void input_profile_defaults( struct input_profile *profile, int keyboard_auto );
void input_profile_apply( struct input_profile *profile, const struct launcher_kv *kv );
int input_profile_global( const char *root, int keyboard_auto, struct input_profile *profile,
                          struct launcher_kv *editable, char *path, size_t size );
int input_profile_program( const char *root, const char *program, int keyboard_auto,
                           struct input_profile *profile, struct launcher_kv *editable, char *path, size_t size );
int input_profile_save( const struct launcher_kv *kv, const char *path );
int input_binding_parse( struct input_binding *binding, const char *text, int controller );
int input_binding_save( struct launcher_kv *kv, int source, int controller, const struct input_binding *binding );
int input_repeat_save( struct launcher_kv *kv, int source, int repeat );
void input_binding_label( const struct input_binding *binding, int controller, char *out, size_t size );
const char *input_key_label( unsigned int code );
void input_filter_stick( int *x, int *y, int deadzone );
void input_map_pad( const struct input_profile *profile, const struct input_pad *raw, struct input_pad *mapped );
void input_map_keys( const struct input_profile *profile, const struct input_pad *raw, struct input_output *output );
void input_key_edges_update( struct input_key_edges *edges, const uint64_t held[INPUT_KEY_WORDS] );
void input_key_edges_take( struct input_key_edges *edges, struct input_key_edges *out );
int input_key_modifier( unsigned int code );
int input_shortcut_allowed( uint64_t buttons );
int input_shortcut_parse( struct input_shortcut *shortcut, const char *text );
int input_shortcut_save( struct launcher_kv *kv, unsigned int slot, const struct input_shortcut *shortcut );
void input_shortcut_buttons_label( uint64_t buttons, char *out, size_t size );
void input_shortcut_label( const struct input_shortcut *shortcut, char *out, size_t size );
/* The type to play now (enum input_vibration_type), or -1 for none: that of
 * the slot pressed last of those held since a fresh press, while active. */
int input_vibration_step( const struct input_profile *profile, struct input_vibration_state *state,
                          uint64_t held, int active );
/* A slot's key in a controls file, its button's or (type) its type's:
 * "vibration-button" and "vibration-type" for the first, as they always
 * were, "vibration-button-2" and so on for the others. */
void input_vibration_key( unsigned int slot, int type, char *out, size_t size );
/* One poll of the controller: the keys and mouse buttons the shortcuts held
 * type (added to keys and *mouse), the buttons the game must not see now
 * (*hidden: a - or + waiting for the rest of a shortcut, and the buttons of
 * one that fired until each is let go) and those it must see though let go
 * (*extra: a - or + tapped alone, briefly). now in ns. */
void input_shortcuts_step( const struct input_profile *profile, struct input_shortcut_state *state, uint64_t held,
                           uint64_t now, uint64_t keys[INPUT_KEY_WORDS], unsigned int *mouse,
                           uint64_t *hidden, uint64_t *extra );
/* "0xa2+0x31:Pharmacy": the keys as key.* has them, then the name if any. */
int input_hotbar_parse( struct input_hotbar_slot *slot, const char *text );
/* Slot 0 to INPUT_HOTBAR_SLOTS - 1: hotbar.1 on. NULL drops it, so that the
 * controls of every game show; one with no keys is "none", which empties it. */
int input_hotbar_save( struct launcher_kv *kv, unsigned int slot, const struct input_hotbar_slot *value );
/* text without control characters and spaces around it, cut to fit whole characters. */
void input_hotbar_name( char out[INPUT_HOTBAR_NAME_MAX], const char *text );
/* What the slot shows: its name, or its keys shortly ("Ctrl+1"); "" when empty. */
void input_hotbar_label( const struct input_hotbar_slot *slot, char *out, size_t size );
/* The buttons that hold a set, as "ZL" or "ZL > ZR" with between " > ". */
void input_hotbar_set_label( int mode, unsigned int set, const char *between, char *out, size_t size );
/* The triggers that are the hotbar's, left and right; 0 for the game's. */
void input_hotbar_triggers( const struct input_profile *profile, uint64_t triggers[2] );
/* One poll, before input_shortcuts_step: the keys, mouse buttons and wheel
 * turns (bits as input_output's) of the slots down, the buttons the game must
 * not see, those the shortcuts must not (*taken), and a trigger tapped alone,
 * which the game gets briefly (*extra). - and + are the runtime's and the
 * shortcuts': with one of them held no slot goes down. */
void input_hotbar_step( const struct input_profile *profile, struct input_hotbar_state *state, uint64_t held,
                        uint64_t now, uint64_t keys[INPUT_KEY_WORDS], unsigned int *mouse, unsigned int *wheels,
                        uint64_t *hidden, uint64_t *taken, uint64_t *extra, struct input_hotbar_view *view );
unsigned int input_key_repeats( const uint64_t held[INPUT_KEY_WORDS], const uint64_t repeat[INPUT_KEY_WORDS],
                                uint64_t now_ns, uint64_t due[INPUT_KEY_WORDS * 64],
                                struct input_key_event events[INPUT_KEY_EVENT_MAX], unsigned int count );

#endif
