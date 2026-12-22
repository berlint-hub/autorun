/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 * The Switch controller behind Wine's XInput DLLs: player 1's pad, handheld
 * or docked. */
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <switch.h>
#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "windef.h"
#include "winternl.h"
#include "xinput.h"
#include "wine/unixlib.h"
#include "../../dlls/xinput1_3/nx_pad.h"
#include "input_profile.h"

extern struct input_profile wine_nx_input_profile;
extern void wine_nx_input_profile_get( struct input_profile *out ) __attribute__((weak));
extern uint64_t wine_nx_input_swallowed;
extern uint64_t wine_nx_input_shortcut_hidden, wine_nx_input_shortcut_extra;

static void nx_xinput_profile( struct input_profile *out )
{
    if (wine_nx_input_profile_get) wine_nx_input_profile_get( out );
    else *out = wine_nx_input_profile;
}

_Static_assert( NX_PAD_A == HidNpadButton_A && NX_PAD_B == HidNpadButton_B && NX_PAD_X == HidNpadButton_X &&
                NX_PAD_Y == HidNpadButton_Y && NX_PAD_STICKL == HidNpadButton_StickL &&
                NX_PAD_STICKR == HidNpadButton_StickR && NX_PAD_L == HidNpadButton_L &&
                NX_PAD_R == HidNpadButton_R && NX_PAD_ZL == HidNpadButton_ZL && NX_PAD_ZR == HidNpadButton_ZR &&
                NX_PAD_PLUS == HidNpadButton_Plus && NX_PAD_MINUS == HidNpadButton_Minus &&
                NX_PAD_LEFT == HidNpadButton_Left && NX_PAD_UP == HidNpadButton_Up &&
                NX_PAD_RIGHT == HidNpadButton_Right && NX_PAD_DOWN == HidNpadButton_Down,
                "nx_pad.h button bits match libnx" );

static pthread_mutex_t pad_mutex = PTHREAD_MUTEX_INITIALIZER;
/* The floating keyboard and the controls/tasks panels (osk.c). */
int wine_nx_osk_visible( void );
int wine_nx_osk_map_visible( void );

static PadState pad;
static int pad_ready;
static XINPUT_GAMEPAD last_gamepad;
static DWORD packet;
static struct input_vibration_state vibration_input_state;
static HidVibrationDeviceHandle vibration_handles[2];
static int vibration_handle_count, vibration_initialized, vibration_last_valid;
static HidNpadIdType vibration_id;
static HidNpadStyleTag vibration_style;
static HidVibrationValue vibration_last_value;
static WORD game_vibration_low, game_vibration_high;
static int vibration_pattern_active, vibration_pattern_type;
static u64 vibration_pattern_start;

static u64 nx_ns_to_ticks( u64 ns )
{
    return armGetSystemTickFreq() * ns / 1000000000ull;
}

static int nx_vibration_select_style( HidNpadIdType id, HidNpadStyleTag *style, int *count )
{
    u32 styles = hidGetNpadStyleSet( id );

    if (styles & HidNpadStyleTag_NpadFullKey)
    { *style = HidNpadStyleTag_NpadFullKey; *count = 2; }
    else if (styles & HidNpadStyleTag_NpadHandheld)
    { *style = HidNpadStyleTag_NpadHandheld; *count = 2; }
    else if (styles & HidNpadStyleTag_NpadJoyDual)
    { *style = HidNpadStyleTag_NpadJoyDual; *count = 2; }
    else if (styles & HidNpadStyleTag_NpadJoyLeft)
    { *style = HidNpadStyleTag_NpadJoyLeft; *count = 1; }
    else if (styles & HidNpadStyleTag_NpadJoyRight)
    { *style = HidNpadStyleTag_NpadJoyRight; *count = 1; }
    else if (styles & HidNpadStyleTag_NpadSystemExt)
    { *style = HidNpadStyleTag_NpadSystemExt; *count = 2; }
    else if (styles & HidNpadStyleTag_NpadSystem)
    { *style = HidNpadStyleTag_NpadSystem; *count = 2; }
    else return 0;
    return 1;
}

static int nx_vibration_ensure_devices( HidNpadIdType id )
{
    HidNpadStyleTag style;
    int count;

    if (!nx_vibration_select_style( id, &style, &count )) return 0;
    if (vibration_initialized && vibration_id == id && vibration_style == style) return 1;
    if (R_FAILED( hidInitializeVibrationDevices( vibration_handles, count, id, style ) ))
    {
        /* Some third-party pads expose only one vibration device. */
        if (count != 2 || R_FAILED( hidInitializeVibrationDevices( vibration_handles, 1, id, style ) ))
            return 0;
        count = 1;
    }
    vibration_id = id;
    vibration_style = style;
    vibration_handle_count = count;
    vibration_initialized = 1;
    vibration_last_valid = 0;
    return 1;
}

static HidVibrationValue nx_vibration_base_value( void )
{
    return (HidVibrationValue){
        .amp_low = game_vibration_low / 65535.0f,
        .freq_low = 160.0f,
        .amp_high = game_vibration_high / 65535.0f,
        .freq_high = 320.0f,
    };
}

static HidVibrationValue nx_vibration_pattern_value( int type, int on )
{
    HidVibrationValue value = {0};

    if (!on) return value;
    if (type == INPUT_VIBRATION_LOW) value.amp_low = 0.55f, value.freq_low = 160.0f;
    else if (type == INPUT_VIBRATION_HIGH) value.amp_high = 0.55f, value.freq_high = 320.0f;
    else value.amp_low = 0.18f, value.freq_low = 140.0f, value.amp_high = 0.48f, value.freq_high = 300.0f;
    return value;
}

static void nx_vibration_send( HidVibrationValue value )
{
    HidVibrationValue values[2] = { value, value };

    if (!vibration_initialized || (vibration_last_valid && !memcmp( &value, &vibration_last_value, sizeof(value) ))) return;
    if (R_FAILED( hidSendVibrationValues( vibration_handles, values, vibration_handle_count ) ))
    {
        vibration_initialized = 0;
        vibration_last_valid = 0;
        return;
    }
    vibration_last_value = value;
    vibration_last_valid = 1;
}

static void nx_vibration_update( u64 now )
{
    HidVibrationValue value;

    if (!vibration_initialized) return;
    if (vibration_pattern_active)
    {
        int on = 1;
        if (vibration_pattern_type == INPUT_VIBRATION_PULSE)
        {
            u64 elapsed = now - vibration_pattern_start;
            on = elapsed % nx_ns_to_ticks( 70000000ull ) < nx_ns_to_ticks( 35000000ull );
        }
        value = nx_vibration_pattern_value( vibration_pattern_type, on );
        if (!on) value = nx_vibration_base_value();
    }
    else value = nx_vibration_base_value();
    nx_vibration_send( value );
}

static void nx_vibration_start_pattern( int type, u64 now )
{
    vibration_pattern_type = type;
    vibration_pattern_start = now;
    vibration_pattern_active = 1;
    nx_vibration_update( now );
}

static void nx_vibration_stop_all( void )
{
    vibration_pattern_active = 0;
    vibration_input_state.latched = 0;
    game_vibration_low = game_vibration_high = 0;
    nx_vibration_update( armGetSystemTick() );
}

static void nx_vibration_button_step_locked( const struct input_profile *profile, u64 held, int active,
                                             HidNpadIdType id )
{
    int type = input_vibration_step( profile, &vibration_input_state, held, active );
    u64 now = armGetSystemTick();

    if (type >= 0 && nx_vibration_ensure_devices( id ))
    {
        if (!vibration_pattern_active || vibration_pattern_type != type) nx_vibration_start_pattern( type, now );
        else nx_vibration_update( now );
    }
    else
    {
        vibration_pattern_active = 0;
        nx_vibration_update( now );
    }
    if (!active) nx_vibration_stop_all();
}

/* The main runtime polls its own PadState for keyboard/mouse input as well as
 * XInput games. Share one edge detector and haptic sender between both paths. */
void wine_nx_xinput_vibration_step( u64 held, int active, HidNpadIdType id )
{
    struct input_profile profile;

    nx_xinput_profile( &profile );
    pthread_mutex_lock( &pad_mutex );
    nx_vibration_button_step_locked( &profile, held, active, id );
    pthread_mutex_unlock( &pad_mutex );
}

void wine_nx_xinput_vibration_stop( void )
{
    pthread_mutex_lock( &pad_mutex );
    nx_vibration_stop_all();
    pthread_mutex_unlock( &pad_mutex );
}

static void nx_xinput_note( const struct nx_xinput_state_params *params )
{
    extern void wine_nx_runtime_trace( const char *msg );
    static int read_noted, press_noted;
    char message[96];

    if (!__atomic_load_n( &read_noted, __ATOMIC_RELAXED ) &&
        !__atomic_exchange_n( &read_noted, 1, __ATOMIC_RELAXED ))
    {
        snprintf( message, sizeof(message), "[XINPUT] the game reads player 1: %s",
                  params->connected ? "the pad is there" : "no pad" );
        wine_nx_runtime_trace( message );
    }
    if (params->connected && params->state.Gamepad.wButtons && !__atomic_load_n( &press_noted, __ATOMIC_RELAXED ) &&
        !__atomic_exchange_n( &press_noted, 1, __ATOMIC_RELAXED ))
    {
        snprintf( message, sizeof(message), "[XINPUT] the first press reaches the game: buttons %#x",
                  params->state.Gamepad.wButtons );
        wine_nx_runtime_trace( message );
    }
}

static void nx_xinput_read( struct nx_xinput_state_params *params )
{
    struct input_profile profile;
    XINPUT_GAMEPAD gamepad;

    params->connected = 0;
    memset( &params->state, 0, sizeof(params->state) );
    nx_xinput_profile( &profile );
    if (params->index) return;
    pthread_mutex_lock( &pad_mutex );
    if (profile.mode == INPUT_KEYBOARD_MOUSE)
    {
        game_vibration_low = game_vibration_high = 0;
        nx_vibration_update( armGetSystemTick() );
        if (profile.pad_always)
        {
            /* A pad with nothing held: what it was holding is let go. */
            if (memcmp( &params->state.Gamepad, &last_gamepad, sizeof(last_gamepad) ))
            {
                last_gamepad = params->state.Gamepad;
                packet++;
            }
            params->connected = 1;
            params->state.dwPacketNumber = packet;
        }
        pthread_mutex_unlock( &pad_mutex );
        return;
    }
    if (!pad_ready)
    {
        padConfigureInput( 1, HidNpadStyleSet_NpadStandard );
        padInitializeDefault( &pad );
        pad_ready = 1;
    }
    padUpdate( &pad );
    if (padIsConnected( &pad ))
    {
        HidAnalogStickState left = padGetStickPos( &pad, 0 ), right = padGetStickPos( &pad, 1 );

        struct input_pad raw = { padGetButtons( &pad ), { left.x, left.y, right.x, right.y } }, mapped;
        const u64 keyboard = HidNpadButton_Minus | HidNpadButton_B;
        const u64 controls = HidNpadButton_Minus | HidNpadButton_A;
        const u64 tasks = HidNpadButton_Minus | HidNpadButton_Y;
        const u64 menu = HidNpadButton_Minus | HidNpadButton_Plus | HidNpadButton_L | HidNpadButton_R;
        int overlay, allowed;
        HidNpadIdType id;

        overlay = wine_nx_osk_visible() || wine_nx_osk_map_visible();
        allowed = !overlay && (raw.buttons & menu) != menu && (raw.buttons & keyboard) != keyboard &&
                  (raw.buttons & controls) != controls && (raw.buttons & tasks) != tasks;
        id = padIsHandheld( &pad ) ? HidNpadIdType_Handheld : HidNpadIdType_No1;
        nx_vibration_button_step_locked( &profile, raw.buttons, allowed, id );

        {
            uint64_t swallowed = __atomic_load_n( &wine_nx_input_swallowed, __ATOMIC_RELAXED );

            /* A shortcut's buttons are the shortcut's, and a - tapped alone
             * arrives a moment late (runtime.c, input_shortcuts_step). */
            raw.buttons = (raw.buttons & ~swallowed & ~__atomic_load_n( &wine_nx_input_shortcut_hidden, __ATOMIC_RELAXED )) |
                          (__atomic_load_n( &wine_nx_input_shortcut_extra, __ATOMIC_RELAXED ) & ~swallowed);
        }
        if ((raw.buttons & menu) == menu) raw.buttons &= ~menu;
        if ((raw.buttons & keyboard) == keyboard) raw.buttons &= ~keyboard;
        if ((raw.buttons & controls) == controls) raw.buttons &= ~controls;
        if ((raw.buttons & tasks) == tasks) raw.buttons &= ~tasks;
        input_map_pad( &profile, &raw, &mapped );
        nx_xinput_map( mapped.buttons, mapped.axis[0], mapped.axis[1], mapped.axis[2], mapped.axis[3], &gamepad );
        /* The floating keyboard, and the panels, have the controller while
         * any of them is up (osk.c): reading a panel does not play. */
        if (overlay)
        {
            memset( &gamepad, 0, sizeof(gamepad) );
        }
        if (memcmp( &gamepad, &last_gamepad, sizeof(gamepad) ))
        {
            last_gamepad = gamepad;
            packet++;
        }
        params->connected = 1;
        params->state.dwPacketNumber = packet;
        params->state.Gamepad = gamepad;
    }
    else
    {
        vibration_input_state.last_buttons = 0;
        nx_vibration_stop_all();
    }
    pthread_mutex_unlock( &pad_mutex );
}

int wine_nx_xinput_presented( void )
{
    struct input_profile profile;

    nx_xinput_profile( &profile );
    return profile.mode != INPUT_KEYBOARD_MOUSE || profile.pad_always;
}

int wine_nx_xinput_player( XINPUT_GAMEPAD *gamepad )
{
    struct nx_xinput_state_params params = { .index = 0 };

    nx_xinput_read( &params );
    *gamepad = params.state.Gamepad;
    return params.connected;
}

static NTSTATUS nx_xinput_get_state_unix( void *args )
{
    struct nx_xinput_state_params *params = args;

    nx_xinput_read( params );
    nx_xinput_note( params );
    return STATUS_SUCCESS;
}

static NTSTATUS nx_xinput_set_state_unix( void *args )
{
    struct nx_xinput_vibration_params *params = args;
    struct nx_xinput_state_params state = { .index = params->index };

    nx_xinput_get_state_unix( &state );
    params->connected = state.connected;
    if (params->connected)
    {
        pthread_mutex_lock( &pad_mutex );
        if (params->index == 0)
        {
            HidNpadIdType id = padIsHandheld( &pad ) ? HidNpadIdType_Handheld : HidNpadIdType_No1;
            game_vibration_low = params->vibration.wLeftMotorSpeed;
            game_vibration_high = params->vibration.wRightMotorSpeed;
            if (game_vibration_low || game_vibration_high || vibration_pattern_active)
                nx_vibration_ensure_devices( id );
            nx_vibration_update( armGetSystemTick() );
        }
        pthread_mutex_unlock( &pad_mutex );
    }
    return STATUS_SUCCESS;
}

const unixlib_entry_t wine_nx_xinput_wow64_unix_funcs[] =
{
    nx_xinput_get_state_unix,
    nx_xinput_set_state_unix,
};
C_ASSERT( ARRAY_SIZE(wine_nx_xinput_wow64_unix_funcs) == nx_xinput_funcs_count );
const unsigned int wine_nx_xinput_wow64_unix_count = ARRAY_SIZE(wine_nx_xinput_wow64_unix_funcs);

const unixlib_entry_t wine_nx_xinput_unix_funcs[] =
{
    nx_xinput_get_state_unix,
    nx_xinput_set_state_unix,
};
C_ASSERT( ARRAY_SIZE(wine_nx_xinput_unix_funcs) == nx_xinput_funcs_count );
const unsigned int wine_nx_xinput_unix_count = ARRAY_SIZE(wine_nx_xinput_unix_funcs);
