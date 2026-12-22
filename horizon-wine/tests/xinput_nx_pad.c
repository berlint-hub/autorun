/* Host test for the Switch pad as an XInput gamepad (dlls/xinput1_3/nx_pad.h). */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../source/xinput_unix.c"

struct input_profile wine_nx_input_profile;
uint64_t wine_nx_input_swallowed;
uint64_t wine_nx_input_shortcut_hidden, wine_nx_input_shortcut_extra;

static int mock_connected;
static u64 mock_buttons, mock_tick;
static HidAnalogStickState mock_sticks[2];
static u32 mock_style_set = HidNpadStyleTag_NpadFullKey;
static HidVibrationValue mock_vibration;
static int mock_vibration_init_count, mock_vibration_send_count;

void padConfigureInput(int count, int style) { assert(count == 1 && style == HidNpadStyleSet_NpadStandard); }
void padInitializeDefault(PadState *pad) { (void)pad; }
void padUpdate(PadState *pad) { (void)pad; }
int padIsConnected(PadState *pad) { (void)pad; return mock_connected; }
int padIsHandheld(PadState *pad) { (void)pad; return 0; }
HidAnalogStickState padGetStickPos(PadState *pad, int index) { (void)pad; return mock_sticks[index]; }
u64 padGetButtons(PadState *pad) { (void)pad; return mock_buttons; }
u64 armGetSystemTick(void) { return mock_tick; }
u64 armGetSystemTickFreq(void) { return 1000000; }
u32 hidGetNpadStyleSet(HidNpadIdType id) { assert(id == HidNpadIdType_No1); return mock_style_set; }
Result hidInitializeVibrationDevices(HidVibrationDeviceHandle *handles, int count, HidNpadIdType id, HidNpadStyleTag style)
{
    assert(id == HidNpadIdType_No1 && style == HidNpadStyleTag_NpadFullKey && count == 2);
    for (int i = 0; i < count; i++) handles[i] = (HidVibrationDeviceHandle){3, 0, i, 0};
    mock_vibration_init_count++;
    return 0;
}
Result hidSendVibrationValues(const HidVibrationDeviceHandle *handles, const HidVibrationValue *values, int count)
{
    assert(handles && (count == 1 || count == 2));
    mock_vibration = values[0];
    if (count == 2) assert(!memcmp(&values[0], &values[1], sizeof(values[0])));
    mock_vibration_send_count++;
    return 0;
}
static int mock_keyboard, mock_panel;
int wine_nx_osk_visible( void ) { return mock_keyboard; }
int wine_nx_osk_map_visible( void ) { return mock_panel; }
/* The [XINPUT] lines nx_xinput_note writes into the log. */
void wine_nx_runtime_trace( const char *msg ) { (void)msg; }

int main(void)
{
    XINPUT_GAMEPAD gamepad;
    input_profile_defaults( &wine_nx_input_profile, 1 );

    /* Nothing held, sticks centred. */
    memset( &gamepad, 0xcc, sizeof(gamepad) );
    nx_xinput_map( 0, 0, 0, 0, 0, &gamepad );
    assert( !gamepad.wButtons && !gamepad.bLeftTrigger && !gamepad.bRightTrigger );
    assert( !gamepad.sThumbLX && !gamepad.sThumbLY && !gamepad.sThumbRX && !gamepad.sThumbRY );

    /* Face buttons by position: the Switch's bottom B is Xbox A, and so on. */
    nx_xinput_map( NX_PAD_B, 0, 0, 0, 0, &gamepad );
    assert( gamepad.wButtons == XINPUT_GAMEPAD_A );
    nx_xinput_map( NX_PAD_A, 0, 0, 0, 0, &gamepad );
    assert( gamepad.wButtons == XINPUT_GAMEPAD_B );
    nx_xinput_map( NX_PAD_Y, 0, 0, 0, 0, &gamepad );
    assert( gamepad.wButtons == XINPUT_GAMEPAD_X );
    nx_xinput_map( NX_PAD_X, 0, 0, 0, 0, &gamepad );
    assert( gamepad.wButtons == XINPUT_GAMEPAD_Y );

    /* The rest, together. */
    nx_xinput_map( NX_PAD_UP | NX_PAD_DOWN | NX_PAD_LEFT | NX_PAD_RIGHT | NX_PAD_PLUS | NX_PAD_MINUS |
                   NX_PAD_STICKL | NX_PAD_STICKR | NX_PAD_L | NX_PAD_R, 0, 0, 0, 0, &gamepad );
    assert( gamepad.wButtons == (XINPUT_GAMEPAD_DPAD_UP | XINPUT_GAMEPAD_DPAD_DOWN | XINPUT_GAMEPAD_DPAD_LEFT |
                                 XINPUT_GAMEPAD_DPAD_RIGHT | XINPUT_GAMEPAD_START | XINPUT_GAMEPAD_BACK |
                                 XINPUT_GAMEPAD_LEFT_THUMB | XINPUT_GAMEPAD_RIGHT_THUMB |
                                 XINPUT_GAMEPAD_LEFT_SHOULDER | XINPUT_GAMEPAD_RIGHT_SHOULDER) );
    assert( !gamepad.bLeftTrigger && !gamepad.bRightTrigger );

    /* ZL and ZR are the triggers, fully pressed; a racing game accelerates with RT. */
    nx_xinput_map( NX_PAD_ZL | NX_PAD_ZR, 0, 0, 0, 0, &gamepad );
    assert( !gamepad.wButtons && gamepad.bLeftTrigger == 255 && gamepad.bRightTrigger == 255 );

    /* Sticks pass through, up positive as in XInput, clamped to a SHORT. */
    nx_xinput_map( 0, -32767, 32767, 12000, -40000, &gamepad );
    assert( gamepad.sThumbLX == -32767 && gamepad.sThumbLY == 32767 );
    assert( gamepad.sThumbRX == 12000 && gamepad.sThumbRY == -32768 );
    nx_xinput_map( 0, 40000, 0, 0, 0, &gamepad );
    assert( gamepad.sThumbLX == 32767 );

    /* Unix call parameters have no pointers: 32-bit and 64-bit layouts agree. */
    assert( sizeof(struct nx_xinput_state_params) == 24 && sizeof(struct nx_xinput_vibration_params) == 12 );

    {
        struct nx_xinput_state_params state = {0};
        struct nx_xinput_vibration_params vibration = {0};

        assert((UINT_PTR)&state > 0xffffffffu);
        assert(wine_nx_xinput_unix_count == nx_xinput_funcs_count);
        assert(wine_nx_xinput_wow64_unix_count == nx_xinput_funcs_count);
        mock_connected = 1;
        mock_buttons = NX_PAD_B | NX_PAD_ZR;
        mock_sticks[0] = (HidAnalogStickState){123, -456};
        mock_sticks[1] = (HidAnalogStickState){789, -1234};
        mock_tick = 0x100000001ull;
        wine_nx_xinput_unix_funcs[nx_xinput_get_state](&state);
        assert(state.connected && state.state.Gamepad.wButtons == XINPUT_GAMEPAD_A);
        assert(state.state.Gamepad.bRightTrigger == 255 && !state.state.Gamepad.sThumbLX);
        /* The floating keyboard has the controller while it is up: still
         * there, nothing held. */
        mock_keyboard = 1;
        wine_nx_xinput_unix_funcs[nx_xinput_get_state](&state);
        assert(state.connected && !state.state.Gamepad.wButtons && !state.state.Gamepad.bRightTrigger &&
               !state.state.Gamepad.sThumbLX);
        /* And the controls/tasks panels likewise. */
        mock_keyboard = 0;
        mock_panel = 1;
        wine_nx_xinput_unix_funcs[nx_xinput_get_state](&state);
        assert(state.connected && !state.state.Gamepad.wButtons && !state.state.Gamepad.bRightTrigger &&
               !state.state.Gamepad.sThumbLX);
        mock_panel = 0;
        wine_nx_xinput_unix_funcs[nx_xinput_set_state](&vibration);
        assert(vibration.connected);
        wine_nx_input_profile.pad[1] = (struct input_binding){{1, 3}, 2};
        wine_nx_xinput_unix_funcs[nx_xinput_get_state](&state);
        assert(state.state.Gamepad.wButtons == (XINPUT_GAMEPAD_B | XINPUT_GAMEPAD_Y));
        wine_nx_input_swallowed = NX_PAD_B;
        wine_nx_xinput_unix_funcs[nx_xinput_get_state](&state);
        assert(!state.state.Gamepad.wButtons && state.state.Gamepad.bRightTrigger == 255);
        wine_nx_input_swallowed = 0;
        /* A shortcut's buttons are not the program's; a - tapped alone
         * reaches it a moment after it was let go. */
        wine_nx_input_shortcut_hidden = NX_PAD_B;
        wine_nx_xinput_unix_funcs[nx_xinput_get_state](&state);
        assert(!state.state.Gamepad.wButtons && state.state.Gamepad.bRightTrigger == 255);
        wine_nx_input_shortcut_hidden = 0;
        mock_buttons = NX_PAD_ZR;  /* B held too would be - + B, the keyboard's */
        wine_nx_input_shortcut_extra = NX_PAD_MINUS;
        wine_nx_xinput_unix_funcs[nx_xinput_get_state](&state);
        assert(state.state.Gamepad.wButtons == XINPUT_GAMEPAD_BACK);
        wine_nx_input_swallowed = NX_PAD_MINUS;  /* not while a panel has the controller */
        wine_nx_xinput_unix_funcs[nx_xinput_get_state](&state);
        assert(!state.state.Gamepad.wButtons);
        wine_nx_input_swallowed = 0;
        wine_nx_input_shortcut_extra = 0;
        mock_buttons = NX_PAD_B | NX_PAD_ZR;
        wine_nx_input_profile.mode = INPUT_KEYBOARD_MOUSE;
        wine_nx_xinput_unix_funcs[nx_xinput_get_state](&state);
        assert(!state.connected && !wine_nx_xinput_presented());
        /* Always connected: a pad with nothing held, whose buttons come with
         * the mode, for a game that looks for one only as it starts. */
        wine_nx_input_profile.pad_always = 1;
        assert(wine_nx_xinput_presented());
        state.state.dwPacketNumber = 0;
        wine_nx_xinput_unix_funcs[nx_xinput_get_state](&state);
        assert(state.connected && !state.state.Gamepad.wButtons && !state.state.Gamepad.bRightTrigger);
        {
            unsigned int idle = state.state.dwPacketNumber;

            wine_nx_xinput_unix_funcs[nx_xinput_get_state](&state);
            assert(state.connected && state.state.dwPacketNumber == idle);
            wine_nx_input_profile.mode = INPUT_CONTROLLER;
            wine_nx_xinput_unix_funcs[nx_xinput_get_state](&state);
            assert(state.connected && state.state.Gamepad.wButtons && state.state.dwPacketNumber != idle);
        }
        wine_nx_input_profile.pad_always = 0;
        wine_nx_input_profile.mode = INPUT_CONTROLLER;
        wine_nx_xinput_unix_funcs[nx_xinput_get_state](&state);
        assert(state.connected && state.state.Gamepad.wButtons);
        /* Overlay combinations (- + B keyboard, - + Y tasks, - + A controls)
         * are not the program's to see. */
        mock_buttons = NX_PAD_MINUS | NX_PAD_B;
        wine_nx_xinput_unix_funcs[nx_xinput_get_state](&state);
        assert(!state.state.Gamepad.wButtons);
        mock_buttons = NX_PAD_MINUS | NX_PAD_Y;
        wine_nx_xinput_unix_funcs[nx_xinput_get_state](&state);
        assert(!state.state.Gamepad.wButtons);
        mock_buttons = NX_PAD_MINUS | NX_PAD_A;
        wine_nx_xinput_unix_funcs[nx_xinput_get_state](&state);
        assert(!state.state.Gamepad.wButtons);
        /* Nintendo button layout: Switch A sends Xbox A, B sends B, X sends X, Y sends Y. */
        {
            struct launcher_kv kv = {0};
            input_profile_defaults( &wine_nx_input_profile, 1 );
            launcher_kv_set( &kv, "button-layout", "1" );
            input_profile_apply( &wine_nx_input_profile, &kv );
            mock_buttons = NX_PAD_A;
            wine_nx_xinput_unix_funcs[nx_xinput_get_state](&state);
            assert(state.state.Gamepad.wButtons == XINPUT_GAMEPAD_A);
            mock_buttons = NX_PAD_B;
            wine_nx_xinput_unix_funcs[nx_xinput_get_state](&state);
            assert(state.state.Gamepad.wButtons == XINPUT_GAMEPAD_B);
            mock_buttons = NX_PAD_X;
            wine_nx_xinput_unix_funcs[nx_xinput_get_state](&state);
            assert(state.state.Gamepad.wButtons == XINPUT_GAMEPAD_X);
            mock_buttons = NX_PAD_Y;
            wine_nx_xinput_unix_funcs[nx_xinput_get_state](&state);
            assert(state.state.Gamepad.wButtons == XINPUT_GAMEPAD_Y);
        }
        state.index = 1;
        state.connected = 1;
        wine_nx_xinput_unix_funcs[nx_xinput_get_state](&state);
        assert(!state.connected);

        input_profile_defaults( &wine_nx_input_profile, 1 );
        wine_nx_input_profile.vibration_button[0] = 1; /* The physical B button. */
        wine_nx_input_profile.vibration_type[0] = INPUT_VIBRATION_LOW;
        mock_style_set = HidNpadStyleTag_NpadFullKey;
        mock_buttons = 0;
        state.index = 0;
        int init_before = mock_vibration_init_count;
        wine_nx_xinput_unix_funcs[nx_xinput_get_state](&state);
        assert(state.connected && mock_vibration_init_count == init_before);
        mock_buttons = NX_PAD_B;
        wine_nx_xinput_unix_funcs[nx_xinput_get_state](&state);
        assert(state.connected && mock_vibration_init_count == init_before + 1);
        assert(mock_vibration.amp_low == 0.55f && mock_vibration.freq_low == 160.0f && !mock_vibration.amp_high);
        int send_count = mock_vibration_send_count;
        wine_nx_xinput_unix_funcs[nx_xinput_get_state](&state); /* Held LOW stays active without resending. */
        assert(mock_vibration_send_count == send_count);
        mock_tick += 190000;
        wine_nx_xinput_unix_funcs[nx_xinput_get_state](&state);
        assert(mock_vibration.amp_low == 0.55f && !mock_vibration.amp_high); /* Longer than the old timeout. */
        mock_buttons = 0;
        wine_nx_xinput_unix_funcs[nx_xinput_get_state](&state);
        assert(!mock_vibration.amp_low && !mock_vibration.amp_high); /* Release stops the configured pattern. */

        wine_nx_input_profile.vibration_type[0] = INPUT_VIBRATION_HIGH;
        mock_buttons = NX_PAD_B;
        wine_nx_xinput_unix_funcs[nx_xinput_get_state](&state);
        assert(!mock_vibration.amp_low && mock_vibration.amp_high == 0.55f);
        mock_tick += 250000;
        wine_nx_xinput_unix_funcs[nx_xinput_get_state](&state);
        assert(!mock_vibration.amp_low && mock_vibration.amp_high == 0.55f); /* HIGH also holds past timeout. */
        mock_buttons = 0;
        wine_nx_xinput_unix_funcs[nx_xinput_get_state](&state);
        assert(!mock_vibration.amp_low && !mock_vibration.amp_high);

        wine_nx_input_profile.vibration_type[0] = INPUT_VIBRATION_PULSE;
        mock_buttons = NX_PAD_B;
        wine_nx_xinput_unix_funcs[nx_xinput_get_state](&state);
        assert(mock_vibration.amp_low == 0.18f && mock_vibration.amp_high == 0.48f);
        mock_tick += 35000;
        wine_nx_xinput_unix_funcs[nx_xinput_get_state](&state);
        assert(!mock_vibration.amp_low && !mock_vibration.amp_high);
        mock_tick += 35000;
        wine_nx_xinput_unix_funcs[nx_xinput_get_state](&state);
        assert(mock_vibration.amp_low == 0.18f && mock_vibration.amp_high == 0.48f);
        mock_tick += 140000;
        wine_nx_xinput_unix_funcs[nx_xinput_get_state](&state);
        assert(mock_vibration.amp_low == 0.18f && mock_vibration.amp_high == 0.48f); /* PULSE repeats while held. */
        mock_tick += 35000;
        wine_nx_xinput_unix_funcs[nx_xinput_get_state](&state);
        assert(!mock_vibration.amp_low && !mock_vibration.amp_high);
        mock_tick += 35000;
        wine_nx_xinput_unix_funcs[nx_xinput_get_state](&state);
        assert(mock_vibration.amp_low == 0.18f && mock_vibration.amp_high == 0.48f);
        mock_buttons = 0;
        wine_nx_xinput_unix_funcs[nx_xinput_get_state](&state);
        assert(!mock_vibration.amp_low && !mock_vibration.amp_high);

        mock_buttons = 0;
        wine_nx_xinput_unix_funcs[nx_xinput_get_state](&state);
        mock_buttons = NX_PAD_B;
        wine_nx_xinput_unix_funcs[nx_xinput_get_state](&state);
        assert(mock_vibration.amp_high == 0.48f);
        mock_panel = 1;
        wine_nx_xinput_unix_funcs[nx_xinput_get_state](&state);
        assert(!mock_vibration.amp_low && !mock_vibration.amp_high);
        mock_panel = 0;
        wine_nx_xinput_unix_funcs[nx_xinput_get_state](&state);
        assert(!mock_vibration.amp_low && !mock_vibration.amp_high); /* Still-held B is not a new press. */
        mock_buttons = 0;
        wine_nx_xinput_unix_funcs[nx_xinput_get_state](&state);

        wine_nx_input_profile.mode = INPUT_KEYBOARD_MOUSE;
        wine_nx_xinput_vibration_step( 0, 1, HidNpadIdType_No1 );
        wine_nx_xinput_vibration_step( NX_PAD_B, 1, HidNpadIdType_No1 );
        assert(mock_vibration.amp_high == 0.48f);
        wine_nx_xinput_vibration_step( NX_PAD_B, 0, HidNpadIdType_No1 );
        assert(!mock_vibration.amp_low && !mock_vibration.amp_high);
        wine_nx_xinput_vibration_step( NX_PAD_B, 1, HidNpadIdType_No1 );
        assert(!mock_vibration.amp_low && !mock_vibration.amp_high); /* Held through inactive input: no restart. */

        struct nx_xinput_vibration_params rumble = { .index = 0 };
        wine_nx_input_profile.mode = INPUT_CONTROLLER;
        rumble.vibration.wLeftMotorSpeed = 32768;
        rumble.vibration.wRightMotorSpeed = 16384;
        wine_nx_xinput_unix_funcs[nx_xinput_set_state](&rumble);
        assert(rumble.connected && mock_vibration.amp_low > 0.49f && mock_vibration.amp_low < 0.51f &&
               mock_vibration.amp_high > 0.24f && mock_vibration.amp_high < 0.26f);
        mock_buttons = 0;
        wine_nx_xinput_unix_funcs[nx_xinput_get_state](&state);
        mock_buttons = NX_PAD_B;
        wine_nx_xinput_unix_funcs[nx_xinput_get_state](&state);
        assert(mock_vibration.amp_low == 0.18f && mock_vibration.amp_high == 0.48f);
        mock_tick += 35000;
        wine_nx_xinput_unix_funcs[nx_xinput_get_state](&state);
        assert(mock_vibration.amp_low > 0.49f && mock_vibration.amp_low < 0.51f &&
               mock_vibration.amp_high > 0.24f && mock_vibration.amp_high < 0.26f); /* PULSE off uses game rumble. */
        mock_buttons = 0;
        wine_nx_xinput_unix_funcs[nx_xinput_get_state](&state);
        assert(mock_vibration.amp_low > 0.49f && mock_vibration.amp_low < 0.51f &&
               mock_vibration.amp_high > 0.24f && mock_vibration.amp_high < 0.26f); /* Release restores game rumble. */
        memset(&rumble.vibration, 0, sizeof(rumble.vibration));
        wine_nx_xinput_unix_funcs[nx_xinput_set_state](&rumble);
        assert(rumble.connected && !mock_vibration.amp_low && !mock_vibration.amp_high);
    }

    puts( "XInput Switch pad: mapping, layouts, overlays, held vibration presets, and game rumble passed" );
    return 0;
}
