#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include "../source/input_profile.h"
#include "../source/input_presets.h"

static int held( const uint64_t *keys, unsigned int code )
{
    return !!(keys[code/64] & (1ull << (code%64)));
}

static void mapping( void )
{
    struct input_profile p;
    struct input_pad raw = {0}, out;
    struct input_output keys;
    struct launcher_kv kv = {0};
    struct input_binding b = {0}, old;
    input_profile_defaults(&p, 1);
    for (unsigned int i = 0; i < INPUT_SOURCE_COUNT; i++)
    {
        assert(input_sources[i].name[0] && input_sources[i].label[0]);
        for (unsigned int j = i + 1; j < INPUT_SOURCE_COUNT; j++)
            assert(strcmp(input_sources[i].name, input_sources[j].name));
        for (unsigned int j = 0; j < p.keys[i].count; j++) assert(input_key_label(p.keys[i].code[j]));
    }
    assert(p.keys[0].code[0] == INPUT_MOUSE_LEFT && p.keys[1].code[0] == INPUT_MOUSE_RIGHT);
    assert(p.keys[2].code[0] == 0x20 && p.keys[3].code[0] == 0x46);
    assert(p.mode == INPUT_CONTROLLER && !p.face_layout && p.deadzone[0] == 5 && p.deadzone[1] == 5);
    assert(p.mouse_speed == INPUT_MOUSE_SPEED_DEFAULT);
    assert(p.vibration_button[0] == INPUT_VIBRATION_BUTTON_NONE && p.vibration_type[0] == INPUT_VIBRATION_PULSE &&
           p.vibration_button[3] == INPUT_VIBRATION_BUTTON_NONE);
    assert(p.keys[16].code[0] == 'W' && p.keys[17].code[0] == 'S' && p.keys[18].code[0] == 'A' && p.keys[19].code[0] == 'D');
    /* The d-pad is the arrow keys, as the README promises; the left stick has
     * W A S D and the right stick moves the pointer. */
    {
        static const unsigned int arrows[4] = { 0x26 /* up */, 0x28 /* down */, 0x25 /* left */, 0x27 /* right */ };
        for (unsigned int i = 0; i < 4; i++)
        {
            assert(p.keys[12 + i].code[0] == arrows[i]);
            assert(p.keys[20 + i].code[0] == INPUT_MOUSE_UP + i);
        }
    }
    p.deadzone[0] = p.deadzone[1] = 0;
    for (unsigned int i = 0; i < 16; i++)
    {
        raw.buttons = input_sources[i].button;
        input_map_pad(&p, &raw, &out);
        assert(out.buttons == raw.buttons);
    }
    raw.buttons = 0;
    raw.axis[0] = -32768; raw.axis[1] = 32767; raw.axis[2] = 12000; raw.axis[3] = -17000;
    input_map_pad(&p, &raw, &out);
    assert(!memcmp(raw.axis, out.axis, sizeof(raw.axis)));
    assert(input_binding_parse(&p.pad[0], "2+6+8+9", 1));
    memset(&raw, 0, sizeof(raw)); raw.buttons = input_sources[0].button;
    input_map_pad(&p, &raw, &out);
    assert(out.buttons == (input_sources[1].button | input_sources[5].button | input_sources[7].button | input_sources[8].button));
    assert(input_binding_parse(&p.keys[0], "0xa2+0x41+0x100+0x105", 0));
    input_map_keys(&p, &raw, &keys);
    assert(held(keys.keys, 0xa2) && held(keys.keys, 0x41) && keys.buttons == 1 && keys.wheels == 1);
    p.keys[1] = p.keys[0];
    raw.buttons = input_sources[1].button;
    input_map_keys(&p, &raw, &keys);
    assert(held(keys.keys, 0xa2) && held(keys.keys, 0x41));
    raw.buttons = 0;
    input_map_keys(&p, &raw, &keys);
    assert(!held(keys.keys, 0xa2) && !keys.buttons && !keys.wheels);
    input_profile_defaults(&p, 1);
    launcher_kv_set(&kv, "UP", "0x57");
    launcher_kv_set(&kv, "LUP", "0");
    launcher_kv_set(&kv, "key.A", "none");
    launcher_kv_set(&kv, "mouse-speed", "200");
    input_profile_apply(&p, &kv);
    assert(p.mouse_speed == 200);
    launcher_kv_set(&kv, "mouse-speed", "9999");   /* out of range: the value in hand stays */
    input_profile_apply(&p, &kv);
    assert(p.mouse_speed == 200);
    assert(!p.pad_always && p.keyboard_opacity == 100 && p.menu_opacity == 85);
    launcher_kv_set(&kv, "gamepad-always", "1");
    launcher_kv_set(&kv, "keyboard-opacity", "40");
    launcher_kv_set(&kv, "menu-opacity", "55");
    input_profile_apply(&p, &kv);
    assert(p.pad_always == 1 && p.keyboard_opacity == 40 && p.menu_opacity == 55);
    launcher_kv_set(&kv, "keyboard-opacity", "5");   /* too faint to use: the one in hand stays */
    input_profile_apply(&p, &kv);
    assert(p.keyboard_opacity == 40);
    launcher_kv_set(&kv, "gamepad-always", NULL);
    launcher_kv_set(&kv, "keyboard-opacity", NULL);
    /* Mouse acceleration: on unless the file says 0. */
    assert(p.mouse_acceleration == 1);
    launcher_kv_set(&kv, "mouse-acceleration", "0");
    input_profile_apply(&p, &kv);
    assert(p.mouse_acceleration == 0);
    launcher_kv_set(&kv, "mouse-acceleration", "2");   /* not a value it has: the one in hand stays */
    input_profile_apply(&p, &kv);
    assert(p.mouse_acceleration == 0);
    launcher_kv_set(&kv, "mouse-acceleration", NULL);
    assert(p.stick_smooth == 1);
    launcher_kv_set(&kv, "stick-smooth", "0");
    input_profile_apply(&p, &kv);
    assert(p.stick_smooth == 0);
    launcher_kv_set(&kv, "stick-smooth", NULL);
    assert(p.keys[12].code[0] == 0x57 && p.keys[16].code[0] == 0x57 && !p.keys[0].count);
    launcher_kv_set(&kv, "vibration-button", "1");
    launcher_kv_set(&kv, "vibration-type", "2");
    input_profile_apply(&p, &kv);
    assert(p.vibration_button[0] == 1 && p.vibration_type[0] == INPUT_VIBRATION_HIGH);
    launcher_kv_set(&kv, "vibration-button", "16"); /* Invalid button leaves previous selection. */
    input_profile_apply(&p, &kv);
    assert(p.vibration_button[0] == 1);
    {
        struct input_vibration_state vibration = {0};
        p.vibration_type[0] = INPUT_VIBRATION_LOW;
        assert(input_vibration_step(&p, &vibration, 0, 1) == -1);
        assert(input_vibration_step(&p, &vibration, input_sources[1].button, 1) == INPUT_VIBRATION_LOW);
        assert(input_vibration_step(&p, &vibration, input_sources[1].button, 1) == INPUT_VIBRATION_LOW);
        assert(input_vibration_step(&p, &vibration, 0, 1) == -1);
        assert(input_vibration_step(&p, &vibration, input_sources[1].button, 1) == INPUT_VIBRATION_LOW);
        assert(input_vibration_step(&p, &vibration, input_sources[1].button, 0) == -1);
        assert(input_vibration_step(&p, &vibration, input_sources[1].button, 1) == -1);
        assert(input_vibration_step(&p, &vibration, 0, 1) == -1);
        assert(input_vibration_step(&p, &vibration, input_sources[1].button, 1) == INPUT_VIBRATION_LOW);
        p.vibration_type[0] = INPUT_VIBRATION_HIGH;
        assert(input_vibration_step(&p, &vibration, input_sources[1].button, 1) == INPUT_VIBRATION_HIGH);
        p.vibration_button[0] = INPUT_VIBRATION_BUTTON_NONE;
        assert(input_vibration_step(&p, &vibration, input_sources[1].button, 1) == -1);
    }
    {
        /* Several buttons, each with its own: of those held, the last pressed
         * plays; let go, one still held takes over. */
        struct input_vibration_state vibration = {0};
        const uint64_t b = input_sources[1].button, a = input_sources[0].button, zr = input_sources[7].button;
        char key[32];

        input_vibration_key(0, 0, key, sizeof(key));
        assert(!strcmp(key, "vibration-button"));
        input_vibration_key(2, 1, key, sizeof(key));
        assert(!strcmp(key, "vibration-type-3"));
        launcher_kv_set(&kv, "vibration-button", "1");
        launcher_kv_set(&kv, "vibration-type", "1");
        launcher_kv_set(&kv, "vibration-button-2", "0");
        launcher_kv_set(&kv, "vibration-type-2", "2");
        launcher_kv_set(&kv, "vibration-button-4", "7");
        launcher_kv_set(&kv, "vibration-type-4", "0");
        launcher_kv_set(&kv, "vibration-type-3", "9");  /* out of range: stays */
        input_profile_apply(&p, &kv);
        assert(p.vibration_button[0] == 1 && p.vibration_type[0] == INPUT_VIBRATION_LOW);
        assert(p.vibration_button[1] == 0 && p.vibration_type[1] == INPUT_VIBRATION_HIGH);
        assert(p.vibration_button[2] == INPUT_VIBRATION_BUTTON_NONE && p.vibration_type[2] == INPUT_VIBRATION_PULSE);
        assert(p.vibration_button[3] == 7 && p.vibration_type[3] == INPUT_VIBRATION_PULSE);
        assert(input_vibration_step(&p, &vibration, b, 1) == INPUT_VIBRATION_LOW);
        assert(input_vibration_step(&p, &vibration, b | a, 1) == INPUT_VIBRATION_HIGH);
        assert(input_vibration_step(&p, &vibration, b | a | zr, 1) == INPUT_VIBRATION_PULSE);
        assert(input_vibration_step(&p, &vibration, b | a, 1) == INPUT_VIBRATION_LOW);   /* the lowest slot held */
        assert(input_vibration_step(&p, &vibration, a, 1) == INPUT_VIBRATION_HIGH);
        assert(input_vibration_step(&p, &vibration, 0, 1) == -1);
        /* Held through an inactive poll: neither is a fresh press after. */
        assert(input_vibration_step(&p, &vibration, a | b, 1) == INPUT_VIBRATION_HIGH);
        assert(input_vibration_step(&p, &vibration, a | b, 0) == -1);
        assert(input_vibration_step(&p, &vibration, a | b, 1) == -1);
        assert(input_vibration_step(&p, &vibration, a, 1) == -1);
        assert(input_vibration_step(&p, &vibration, a | zr, 1) == INPUT_VIBRATION_PULSE);
        /* A slot taken out while its button is held stops it. */
        p.vibration_button[3] = INPUT_VIBRATION_BUTTON_NONE;
        assert(input_vibration_step(&p, &vibration, a | zr, 1) == -1);
        assert(input_vibration_step(&p, &vibration, 0, 1) == -1);
        for (unsigned int i = 1; i < INPUT_VIBRATION_SLOTS; i++)
        {
            input_vibration_key(i, 0, key, sizeof(key));
            launcher_kv_set(&kv, key, NULL);
            input_vibration_key(i, 1, key, sizeof(key));
            launcher_kv_set(&kv, key, NULL);
        }
        input_profile_defaults(&p, 1);
        input_profile_apply(&p, &kv);
    }
    launcher_kv_set(&kv, "key.LUP", "none");
    input_profile_apply(&p, &kv);
    assert(!p.keys[16].count);
    assert(input_binding_parse(&b,"0xff",0));
    old = b;
    const char *invalid[] = {"", "-1", "1+", "1+1", "1+2+3+4+5", "0x10d", "99999999999999999999", "junk"};
    for (unsigned int i=0; i<sizeof(invalid)/sizeof(*invalid); i++)
    {
        assert(!input_binding_parse(&b, invalid[i], 0));
        assert(!memcmp(&b, &old, sizeof(b)));
    }
    assert(!input_binding_parse(&b, "25", 1));
    assert(input_binding_parse(&b, "none", 1) && !b.count);
    int x=1000,y=-1500;
    input_filter_stick(&x,&y,10); assert(!x && !y);
    x=18022;y=0;
    input_filter_stick(&x,&y,10); assert(x>=16380 && x<=16386 && !y);
    x=32767;y=32767;
    input_filter_stick(&x,&y,10); assert(x==y && x>23165 && x<23175);

    input_profile_defaults(&p, 1);
    memset(&raw, 0, sizeof(raw));
    raw.axis[2] = 6000; raw.axis[3] = -16000;
    input_map_keys(&p, &raw, &keys);
    assert(keys.mouse_x == 6000 && keys.mouse_y == -16000 && !keys.wheels);
    assert(!keys.keys[0] && !keys.keys[1] && !keys.keys[2] && !keys.keys[3]);
    /* A stick the program is told to ignore does not move the pointer either,
     * and above the deadzone the pointer keeps its full travel. */
    p.deadzone[1] = 25;
    raw.axis[2] = 1500; raw.axis[3] = -3000;   /* 3354: inside 25%, outside 5% */
    input_map_keys(&p, &raw, &keys);
    assert(!keys.mouse_x && !keys.mouse_y);
    p.deadzone[1] = 5;
    input_map_keys(&p, &raw, &keys);
    assert(keys.mouse_x == 1500 && keys.mouse_y == -3000);
    raw.buttons = input_sources[12].button;
    raw.axis[2] = 6000; raw.axis[3] = -16000;
    input_map_keys(&p, &raw, &keys);
    assert(held(keys.keys, 0x26));   /* d-pad up is the up arrow */
    assert(input_binding_parse(&p.keys[12], "0x10b", 0));
    input_map_keys(&p, &raw, &keys);
    assert(keys.mouse_x == 6000 - 32767 && !held(keys.keys, 0x26));
    raw.axis[1] = 32767;
    input_map_keys(&p, &raw, &keys);
    assert(held(keys.keys, 'W'));

    /* Face-button layout (#50): 0 Xbox positional, 1 Nintendo label match,
     * leaving any explicit pad.A..Y custom override untouched, and resetting
     * non-custom buttons back if a program overrides button-layout. */
    input_profile_defaults(&p, 1);
    memset(&kv, 0, sizeof(kv));
    launcher_kv_set(&kv, "button-layout", "1");
    launcher_kv_set(&kv, "pad.X", "0x5");   /* LB override */
    input_profile_apply(&p, &kv);
    assert(p.face_layout == 1 && p.pad_custom == (1u << 2));
    assert(p.pad[0].code[0] == 2 && p.pad[1].code[0] == 1 && p.pad[2].code[0] == 5 && p.pad[3].code[0] == 3);
    memset(&kv, 0, sizeof(kv));
    launcher_kv_set(&kv, "button-layout", "0");
    input_profile_apply(&p, &kv);
    assert(!p.face_layout && p.pad[0].code[0] == 1 && p.pad[1].code[0] == 2 &&
           p.pad[2].code[0] == 5 && p.pad[3].code[0] == 4);
}

static void transitions( void )
{
    struct input_key_edges edges = {0}, taken;
    uint64_t delivered[INPUT_KEY_WORDS] = {0}, keys[INPUT_KEY_WORDS] = {0};
    struct input_key_event events[INPUT_KEY_EVENT_MAX];
    unsigned int n;
    keys[0xa2/64] |= 1ull << (0xa2%64);
    keys[0x41/64] |= 1ull << (0x41%64);
    input_key_edges_update(&edges,keys);
    input_key_edges_take(&edges,&taken);
    n=input_key_events(&taken,delivered,events);
    assert(n==2 && events[0].code==0xa2 && events[0].down && events[1].code==0x41 && events[1].down);
    input_key_edges_update(&edges,keys);
    input_key_edges_take(&edges,&taken);
    assert(!input_key_events(&taken,delivered,events));
    memset(keys,0,sizeof(keys));
    input_key_edges_update(&edges,keys);
    input_key_edges_take(&edges,&taken);
    n=input_key_events(&taken,delivered,events);
    assert(n==2 && events[0].code==0x41 && !events[0].down && events[1].code==0xa2 && !events[1].down);
    keys[1] = 1ull << 1;
    input_key_edges_update(&edges,keys);
    memset(keys,0,sizeof(keys));
    input_key_edges_update(&edges,keys);
    input_key_edges_take(&edges,&taken);
    n=input_key_events(&taken,delivered,events);
    assert(n==2 && events[0].down && !events[1].down && events[0].code==0x41 && events[1].code==0x41);
    for(unsigned int i=0;i<INPUT_KEY_WORDS;i++) delivered[i]=taken.held[i]=taken.pressed[i]=taken.released[i]=UINT64_MAX;
    assert(input_key_events(&taken,delivered,events)==512);
    memset(taken.held,0,sizeof(taken.held));
    assert(input_key_events(&taken,delivered,events)==INPUT_KEY_EVENT_MAX);
}

static void repeats( void )
{
    uint64_t keys[INPUT_KEY_WORDS] = {0}, repeat[INPUT_KEY_WORDS] = {0}, due[INPUT_KEY_WORDS * 64] = {0};
    struct input_key_event events[INPUT_KEY_EVENT_MAX];
    keys[0] = 1ull << 0x25;
    keys[1] = 1ull << (0x41 - 64);
    repeat[0] = 1ull << 0x25;
    assert(!input_key_repeats(keys,repeat,1000,due,events,0));
    assert(!input_key_repeats(keys,repeat,1000+INPUT_KEY_REPEAT_DELAY_NS-1,due,events,0));
    assert(input_key_repeats(keys,repeat,1000+INPUT_KEY_REPEAT_DELAY_NS,due,events,0)==1);
    assert(events[0].code==0x25 && events[0].down);
    assert(!input_key_repeats(keys,repeat,1000+INPUT_KEY_REPEAT_DELAY_NS+1,due,events,0));
    assert(input_key_repeats(keys,repeat,1000+INPUT_KEY_REPEAT_DELAY_NS+INPUT_KEY_REPEAT_INTERVAL_NS,due,events,0)==1);
    keys[0] = 0;
    assert(!input_key_repeats(keys,repeat,1000000000000ull,due,events,0) && !due[0x25]);
    keys[0] = 1ull << 0x25;
    repeat[0] = 0;
    assert(!input_key_repeats(keys,repeat,2000000000000ull,due,events,0));
    assert(!input_key_repeats(keys,repeat,3000000000000ull,due,events,0));
}

static void repeat_flag( void )
{
    struct input_profile p;
    struct input_pad raw = {0};
    struct input_output out;
    struct launcher_kv kv = {0};
    input_profile_defaults(&p,1);
    raw.axis[0] = -32767;
    input_map_keys(&p,&raw,&out);
    assert(held(out.keys,'A') && !held(out.repeat,'A'));
    assert(input_repeat_save(&kv,18,1));
    input_profile_apply(&p,&kv);
    assert(p.repeat == 1u << 18);
    input_map_keys(&p,&raw,&out);
    assert(held(out.keys,'A') && held(out.repeat,'A'));
    assert(input_repeat_save(&kv,18,0));
    input_profile_apply(&p,&kv);
    assert(!p.repeat);
    assert(input_repeat_save(&kv,18,-1));
    assert(!strstr(kv.text,"repeat.LLEFT"));
    assert(!input_repeat_save(&kv,INPUT_SOURCE_COUNT,1));
    launcher_kv_set(&kv,"key.LLEFT","0x11");
    launcher_kv_set(&kv,"repeat.LLEFT","1");
    input_profile_apply(&p,&kv);
    input_map_keys(&p,&raw,&out);
    assert(held(out.keys,0x11) && !held(out.repeat,0x11));
}

static void persistence( void )
{
    char root[]="/tmp/autorun-input-XXXXXX", path[768], game[768], saved[768], text[64];
    struct input_profile p;
    struct launcher_kv kv={0};
    assert(mkdtemp(root));
    assert(input_profile_global(root,1,&p,&kv,path,sizeof(path)));
    assert(p.keyboard_auto && p.mode==INPUT_CONTROLLER);
    launcher_kv_set(&kv,"input-mode","2");
    launcher_kv_set(&kv,"left-deadzone","15");
    launcher_kv_set(&kv,"vibration-button","8");
    launcher_kv_set(&kv,"vibration-type","1");
    assert(input_profile_save(&kv,path));
    strcpy(saved,path);
    snprintf(game,sizeof(game),"%s/Game.exe",root);
    assert(input_profile_program(root,game,1,&p,&kv,path,sizeof(path)));
    assert(p.mode==2 && p.deadzone[0]==15 && p.vibration_button[0]==8 && p.vibration_type[0]==INPUT_VIBRATION_LOW);
    launcher_kv_set(&kv,"vibration-type","2");
    launcher_kv_set(&kv,"d3d","dxvk");
    launcher_kv_set(&kv,"left-deadzone","25");
    launcher_kv_set(&kv,"keyboard-auto","0");
    assert(input_binding_parse(&p.keys[0],"0xa2+0x41",0));
    assert(input_binding_save(&kv,0,0,&p.keys[0]));
    assert(input_profile_save(&kv,path));
    assert(input_profile_program(root,game,1,&p,&kv,path,sizeof(path)));
    assert(p.deadzone[0]==25 && !p.keyboard_auto && p.keys[0].count==2 &&
           p.vibration_button[0]==8 && p.vibration_type[0]==INPUT_VIBRATION_HIGH);
    assert(launcher_kv_get(&kv,"d3d",text,sizeof(text)) && !strcmp(text,"dxvk"));
    assert(launcher_kv_set(&kv,"left-deadzone",NULL));
    assert(launcher_kv_set(&kv,"keyboard-auto",NULL));
    assert(input_binding_save(&kv,0,0,NULL));
    assert(input_profile_save(&kv,path));
    assert(input_profile_program(root,game,1,&p,&kv,path,sizeof(path)));
    assert(p.deadzone[0]==15 && p.keyboard_auto && p.keys[0].code[0]==INPUT_MOUSE_LEFT);
    assert(!unlink(path));
    assert(!unlink(saved));
    snprintf(path,sizeof(path),"%s/config",root);
    assert(!rmdir(path));
    snprintf(path,sizeof(path),"%s/program-settings",root);
    rmdir(path);
    assert(!rmdir(root));
}

/* The controls menu's presets: every binding written, keyboard and mouse on,
 * the mouse buttons on the triggers, and Autorun's own mapping back again. */
static void presets(void)
{
    struct input_profile defaults, p;

    input_profile_defaults(&defaults, 1);
    for (int preset = 0; preset < INPUT_PRESET_COUNT; preset++)
    {
        struct launcher_kv kv = {{0}, 0};

        /* Over a profile that had its own, in both spellings. */
        assert(launcher_kv_set(&kv, "key.ZR", "0x26") && launcher_kv_set(&kv, "A", "0x20"));
        assert(launcher_kv_set(&kv, "left-deadzone", "15"));
        assert(input_preset_write(&kv, preset));
        input_profile_defaults(&p, 1);
        input_profile_apply(&p, &kv);
        assert(p.deadzone[0] == 15);
        if (!preset)
        {
            assert(p.mode == INPUT_CONTROLLER && !memcmp(p.keys, defaults.keys, sizeof(p.keys)));
            continue;
        }
        assert(p.mode == INPUT_KEYBOARD_MOUSE && !p.left_inherit);
        assert(input_presets[preset].name && input_presets[preset].help);
        for (int i = 0; i < INPUT_SOURCE_COUNT; i++)
        {
            struct input_binding parsed;
            char text[16];

            assert(p.keys[i].count == 1 && p.keys[i].code[0] == input_presets[preset].keys[i]);
            snprintf(text, sizeof(text), "0x%x", input_presets[preset].keys[i]);
            assert(input_binding_parse(&parsed, text, 0) && parsed.code[0] == input_presets[preset].keys[i]);
        }
        assert(p.keys[7].code[0] == INPUT_MOUSE_LEFT && p.keys[6].code[0] == INPUT_MOUSE_RIGHT);  /* ZR, ZL */
    }
    /* Shooter and RPG: W A S D and mouse look. */
    for (int preset = 1; preset <= 2; preset++)
    {
        assert(input_presets[preset].keys[16] == 'W' && input_presets[preset].keys[19] == 'D');
        assert(input_presets[preset].keys[20] == INPUT_MOUSE_UP && input_presets[preset].keys[23] == INPUT_MOUSE_MOVE_RIGHT);
    }
    assert(!input_preset_write(&(struct launcher_kv){{0}, 0}, INPUT_PRESET_COUNT));
}

#define MS 1000000ull
#define B_A (1ull << 0)
#define B_B (1ull << 1)
#define B_X (1ull << 2)
#define B_L (1ull << 6)
#define B_R (1ull << 7)
#define B_PLUS (1ull << 10)
#define B_MINUS (1ull << 11)
#define B_UP (1ull << 13)

struct step_result { uint64_t keys[INPUT_KEY_WORDS], hidden, extra; unsigned int mouse; };

static struct step_result step( const struct input_profile *p, struct input_shortcut_state *s, uint64_t held,
                                uint64_t now_ms )
{
    struct step_result r = {0};
    input_shortcuts_step(p, s, held, now_ms * MS, r.keys, &r.mouse, &r.hidden, &r.extra);
    return r;
}

static void shortcuts(void)
{
    struct input_profile p;
    struct input_shortcut sc;
    struct input_shortcut_state st = {0};
    struct launcher_kv kv = {0};
    struct step_result r;
    char label[160], value[160];

    /* What may be one: - or + with another button; the runtime's own and the
     * buttons of its menu chord alone may not. */
    for (unsigned int i = 0; i < INPUT_SHORTCUT_CHOICES; i++) assert(input_shortcut_allowed(input_shortcut_choices[i]));
    assert(!input_shortcut_allowed(B_MINUS | B_B) && !input_shortcut_allowed(B_MINUS | B_A));
    assert(!input_shortcut_allowed(B_MINUS | (1ull << 3)) && !input_shortcut_allowed(B_MINUS | B_PLUS));
    assert(!input_shortcut_allowed(B_MINUS | B_L) && !input_shortcut_allowed(B_L | B_R) &&
           !input_shortcut_allowed(B_MINUS | B_B | B_X));
    assert(!input_shortcut_allowed(B_X) && !input_shortcut_allowed(B_X | B_A | B_B | B_L));
    assert(input_shortcut_allowed(B_L | B_R | B_X));
    assert(!input_shortcut_allowed(1ull << 4 | 1ull << 5) && !input_shortcut_allowed(1ull << 4 | 1ull << 5 | B_X));
    assert(input_shortcut_parse(&sc, "MINUS+X:0x74") && sc.buttons == (B_MINUS | B_X) &&
           sc.keys.count == 1 && sc.keys.code[0] == 0x74);
    assert(input_shortcut_parse(&sc, "plus+zr:0xa2+0x53") && sc.keys.count == 2);
    assert(input_shortcut_parse(&sc, "DOUBLE:UP:0x31") && sc.double_tap && sc.buttons == B_UP &&
           sc.keys.count == 1 && sc.keys.code[0] == 0x31);
    assert(!input_shortcut_parse(&sc, "MINUS+B:0x74") && !input_shortcut_parse(&sc, "MINUS+X:") &&
           !input_shortcut_parse(&sc, "MINUS+X") && !input_shortcut_parse(&sc, "MINUS+Q:0x74") &&
           !input_shortcut_parse(&sc, "MINUS+MINUS:0x74") && !input_shortcut_parse(&sc, "X:0x74") &&
           !input_shortcut_parse(&sc, "LUP+MINUS:0x74") && !input_shortcut_parse(&sc, "DOUBLE:LUP:0x31") &&
           !input_shortcut_parse(&sc, "DOUBLE:UP+DOWN:0x31"));

    /* Into the file and back, by slot; "none" empties one a wider file set. */
    input_profile_defaults(&p, 1);
    assert(input_shortcut_parse(&sc, "MINUS+X:0x74"));
    assert(input_shortcut_save(&kv, 0, &sc));
    assert(input_shortcut_parse(&sc, "PLUS+RIGHT:0x78"));
    assert(input_shortcut_save(&kv, 7, &sc));
    assert(input_shortcut_parse(&sc, "DOUBLE:UP:0x31"));
    assert(input_shortcut_save(&kv, 6, &sc));
    assert(launcher_kv_get(&kv, "shortcut.1", value, sizeof(value)) && !strcmp(value, "X+MINUS:0x74"));
    assert(launcher_kv_get(&kv, "shortcut.7", value, sizeof(value)) && !strcmp(value, "DOUBLE:UP:0x31"));
    input_profile_apply(&p, &kv);
    assert(p.shortcuts[0].buttons == (B_MINUS | B_X) && p.shortcuts[7].buttons == (B_PLUS | (1ull << 14)));
    assert(p.shortcuts[6].double_tap && p.shortcuts[6].buttons == B_UP && p.shortcuts[6].keys.code[0] == 0x31);
    input_shortcut_label(&p.shortcuts[0], label, sizeof(label));
    assert(!strcmp(label, "- + X: F5"));
    input_shortcut_label(&p.shortcuts[1], label, sizeof(label));
    assert(!strcmp(label, "Not set"));
    input_shortcut_label(&p.shortcuts[6], label, sizeof(label));
    assert(!strcmp(label, "D-pad up twice: 1"));
    assert(launcher_kv_set(&kv, "shortcut.8", "none"));
    input_profile_apply(&p, &kv);
    assert(!p.shortcuts[7].buttons);
    assert(input_shortcut_save(&kv, 0, NULL) && !launcher_kv_get(&kv, "shortcut.1", value, sizeof(value)));
    assert(!input_shortcut_save(&kv, INPUT_SHORTCUT_MAX, &sc));

    /* - then X: the game sees neither, F5 is held while both are. */
    input_profile_defaults(&p, 1);
    assert(input_shortcut_parse(&p.shortcuts[0], "MINUS+X:0x74"));
    r = step(&p, &st, B_MINUS, 0);
    assert(r.hidden == B_MINUS && !held(r.keys, 0x74) && !r.extra);
    r = step(&p, &st, B_MINUS | B_X, 50);
    assert(held(r.keys, 0x74) && r.hidden == (B_MINUS | B_X));
    r = step(&p, &st, B_MINUS | B_X, 400);  /* held past the wait: still the shortcut */
    assert(held(r.keys, 0x74) && r.hidden == (B_MINUS | B_X));
    r = step(&p, &st, B_MINUS, 450);        /* X let go: F5 up, - still not the game's */
    assert(!held(r.keys, 0x74) && r.hidden == B_MINUS);
    r = step(&p, &st, 0, 500);
    assert(!r.hidden && !r.extra);
    /* X held again without -: the game's. */
    r = step(&p, &st, B_X, 600);
    assert(!r.hidden && !held(r.keys, 0x74));
    r = step(&p, &st, 0, 650);

    /* - tapped alone: the game gets it after, briefly. */
    r = step(&p, &st, B_MINUS, 1000);
    assert(r.hidden == B_MINUS);
    r = step(&p, &st, 0, 1100);
    assert(!r.hidden && r.extra == B_MINUS);
    r = step(&p, &st, 0, 1150);
    assert(r.extra == B_MINUS);
    r = step(&p, &st, 0, 1200);
    assert(!r.extra);

    /* - held alone past the wait: the game's from then on. */
    r = step(&p, &st, B_MINUS, 2000);
    assert(r.hidden == B_MINUS);
    r = step(&p, &st, B_MINUS, 2300);
    assert(!r.hidden);
    r = step(&p, &st, 0, 2350);
    assert(!r.extra);

    /* - with a button of no shortcut (the runtime's - + A, say): no tap after. */
    r = step(&p, &st, B_MINUS, 3000);
    r = step(&p, &st, B_MINUS | B_A, 3050);
    assert(r.hidden == B_MINUS && !held(r.keys, 0x74));
    r = step(&p, &st, 0, 3100);
    assert(!r.extra && !r.hidden);

    /* The runtime's menu chord, both sticks, types nothing and leaves a shortcut alone. */
    r = step(&p, &st, B_MINUS | 1ull << 4 | 1ull << 5 | B_X, 4000);
    assert(held(r.keys, 0x74));
    r = step(&p, &st, 0, 4030);
    r = step(&p, &st, 1ull << 4 | 1ull << 5, 4060);
    assert(!held(r.keys, 0x74));
    r = step(&p, &st, 0, 4400);
    assert(!r.extra);

    /* A mouse button, and the larger of two shortcuts held. */
    assert(input_shortcut_parse(&p.shortcuts[1], "L+R+X:0x101"));
    r = step(&p, &st, B_L | B_R | B_X, 5000);
    assert(r.mouse == 2 && !held(r.keys, 0x74) && r.hidden == (B_L | B_R | B_X));
    r = step(&p, &st, 0, 5050);

    /* A game without a shortcut of -: - is never held back. */
    input_profile_defaults(&p, 1);
    memset(&st, 0, sizeof(st));
    r = step(&p, &st, B_MINUS, 6000);
    assert(!r.hidden);

    /* A D-pad up double tap types 1, and neither direction press leaks through. */
    input_profile_defaults(&p, 1);
    memset(&st, 0, sizeof(st));
    assert(input_shortcut_parse(&p.shortcuts[0], "DOUBLE:UP:0x31"));
    r = step(&p, &st, B_UP, 7000);
    assert(r.hidden == B_UP && !held(r.keys, 0x31));
    r = step(&p, &st, 0, 7050);
    assert(!r.hidden && !r.extra && !held(r.keys, 0x31));
    r = step(&p, &st, B_UP, 7150);
    assert(r.hidden == B_UP && held(r.keys, 0x31));
    r = step(&p, &st, 0, 7170);
    assert(!r.hidden && held(r.keys, 0x31));
    r = step(&p, &st, 0, 7230);
    assert(!held(r.keys, 0x31));

    /* A single quick tap is replayed after the double-tap window; a held
     * direction is released to the game as soon as that window expires. */
    memset(&st, 0, sizeof(st));
    r = step(&p, &st, B_UP, 8000);
    assert(r.hidden == B_UP);
    r = step(&p, &st, 0, 8050);
    assert(!r.extra);
    r = step(&p, &st, 0, 8250);
    assert(r.extra == B_UP && !held(r.keys, 0x31));
    r = step(&p, &st, 0, 8330);
    assert(!r.extra);
    memset(&st, 0, sizeof(st));
    r = step(&p, &st, B_UP, 9000);
    assert(r.hidden == B_UP);
    r = step(&p, &st, B_UP, 9250);
    assert(!r.hidden);

    /* A second press after the deadline is not a shortcut and the first tap
     * is replayed once the later physical press is released. */
    memset(&st, 0, sizeof(st));
    r = step(&p, &st, B_UP, 10000);
    r = step(&p, &st, 0, 10010);
    r = step(&p, &st, B_UP, 10260);
    assert(r.hidden == B_UP && !r.extra && !held(r.keys, 0x31));
    r = step(&p, &st, 0, 10270);
    assert(r.extra == B_UP && !held(r.keys, 0x31));

    /* A chord with the direction (- + D-pad up) takes it: the double tap of
     * D-pad up neither types nor gives the game a tap of it afterwards,
     * whichever of the two was pressed first. */
    input_profile_defaults(&p, 1);
    memset(&st, 0, sizeof(st));
    assert(input_shortcut_parse(&p.shortcuts[0], "MINUS+UP:0x74"));
    assert(input_shortcut_parse(&p.shortcuts[1], "DOUBLE:UP:0x31"));
    r = step(&p, &st, B_MINUS, 11000);
    r = step(&p, &st, B_MINUS | B_UP, 11050);
    assert(held(r.keys, 0x74) && !held(r.keys, 0x31) && r.hidden == (B_MINUS | B_UP));
    r = step(&p, &st, 0, 11100);
    assert(!r.extra && !held(r.keys, 0x31));
    r = step(&p, &st, 0, 11400);
    assert(!r.extra && !held(r.keys, 0x31));
    r = step(&p, &st, B_UP, 12000);
    assert(r.hidden == B_UP);
    r = step(&p, &st, B_UP | B_MINUS, 12050);
    assert(held(r.keys, 0x74) && !held(r.keys, 0x31));
    r = step(&p, &st, 0, 12100);
    assert(!r.extra);
    r = step(&p, &st, 0, 12400);
    assert(!r.extra && !held(r.keys, 0x31));
    /* The double tap still works after it. */
    r = step(&p, &st, B_UP, 13000);
    r = step(&p, &st, 0, 13050);
    r = step(&p, &st, B_UP, 13100);
    assert(held(r.keys, 0x31) && r.hidden == B_UP);
    r = step(&p, &st, 0, 13150);
}

struct bar_result { uint64_t keys[INPUT_KEY_WORDS], hidden, taken, extra; unsigned int mouse, wheels; struct input_hotbar_view view; };
static struct bar_result bar( const struct input_profile *p, struct input_hotbar_state *s, uint64_t held, uint64_t now_ms )
{
    struct bar_result r = {0};
    input_hotbar_step(p, s, held, now_ms * MS, r.keys, &r.mouse, &r.wheels, &r.hidden, &r.taken, &r.extra, &r.view);
    return r;
}
static int idle( const struct bar_result *r )
{
    return !(r->keys[0] | r->keys[1] | r->keys[2] | r->keys[3] | r->mouse | r->wheels);
}
static void hotbar(void)
{
    const uint64_t zl = 1ull << 8, zr = 1ull << 9, a = 1ull << 0, x = 1ull << 2;
    struct input_profile p;
    struct input_hotbar_state st = {0};
    struct input_hotbar_slot slot;
    struct launcher_kv kv = {0};
    struct bar_result r;
    char text[128], name[INPUT_HOTBAR_NAME_MAX];
    uint64_t triggers[2];

    /* In a file: keys, then a name, which may hold anything but a line's end. */
    assert(input_hotbar_parse(&slot, "0xa2+0x31:L\xc3\xa9k\xc3\xa1rna: 2") && slot.keys.count == 2 &&
           slot.keys.code[1] == 0x31 && !strcmp(slot.name, "L\xc3\xa9k\xc3\xa1rna: 2"));
    input_hotbar_label(&slot, text, sizeof(text));
    assert(!strcmp(text, "L\xc3\xa9k\xc3\xa1rna: 2"));
    slot.name[0] = 0;
    input_hotbar_label(&slot, text, sizeof(text));
    assert(!strcmp(text, "Ctrl+1"));
    assert(input_hotbar_parse(&slot, "none:x") && !slot.keys.count && !slot.name[0]);
    input_hotbar_label(&slot, text, sizeof(text));
    assert(!text[0]);
    assert(input_hotbar_parse(&slot, "0x31") && !slot.name[0]);
    assert(!input_hotbar_parse(&slot, "0x31+:a") && !input_hotbar_parse(&slot, ":a") && !input_hotbar_parse(&slot, "0x109"));
    assert(slot.keys.count == 1);
    input_hotbar_name(name, "  Quick\tsave\n ");
    assert(!strcmp(name, "Quicksave"));
    /* Thirty bytes and a letter of two: it does not fit and goes whole. */
    input_hotbar_name(name, "123456789012345678901234567890\xc3\xa9");
    assert(!strcmp(name, "123456789012345678901234567890"));
    input_hotbar_name(name, "12345678901234567890123456789\xc3\xa9z");
    assert(!strcmp(name, "12345678901234567890123456789\xc3\xa9"));

    /* Off, as it is until turned on: nothing is its own. */
    input_profile_defaults(&p, 1);
    assert(p.hotbar == INPUT_HOTBAR_OFF && p.hotbar_show == INPUT_HOTBAR_SHOW_HELD);
    launcher_kv_set(&kv, "hotbar.1", "0x31");
    input_profile_apply(&p, &kv);
    r = bar(&p, &st, zl | (1ull << 12), 1000);
    assert(!r.hidden && !r.taken && idle(&r) && !r.view.sides && r.view.set == -1);
    memset(&st, 0, sizeof(st));

    /* D-pad left types 1 with ZL held. ZR has nothing and stays the game's. */
    launcher_kv_set(&kv, "hotbar", "1");
    launcher_kv_set(&kv, "hotbar-show", "1");
    launcher_kv_set(&kv, "hotbar-opacity", "40");
    input_profile_apply(&p, &kv);
    assert(p.hotbar_show == INPUT_HOTBAR_SHOW_ALWAYS && p.hotbar_opacity == 40);
    input_hotbar_triggers(&p, triggers);
    assert(triggers[0] == zl && !triggers[1]);
    r = bar(&p, &st, 0, 1000);
    assert(r.hidden == zl && r.view.sides == 1 && r.view.set == -1);
    r = bar(&p, &st, zr | a, 1010);
    assert(!(r.hidden & (zr | a)) && !r.taken && r.view.set == -1);
    r = bar(&p, &st, zr | a | zl, 1020);
    assert(r.view.set == 0 && r.taken == zl && !(r.hidden & (zr | a)) && (r.hidden & x));   /* A held before is the game's */
    r = bar(&p, &st, zl | B_UP, 1030);                       /* an empty slot: nobody's */
    assert(idle(&r) && r.view.pressed == 1u << 1 && (r.hidden & B_UP) && (r.taken & B_UP));
    r = bar(&p, &st, zl | (1ull << 12), 1040);
    assert(held(r.keys, 0x31) && r.view.pressed == 1);
    r = bar(&p, &st, 1ull << 12, 1050);                      /* the trigger let go first: down until its own button is */
    assert(held(r.keys, 0x31) && r.view.set == -1 && (r.hidden & (1ull << 12)) && !r.extra);
    r = bar(&p, &st, 0, 1060);
    assert(idle(&r) && !r.extra && !r.view.pressed);
    r = bar(&p, &st, 1ull << 12, 1070);
    assert(idle(&r) && !(r.hidden & (1ull << 12)) && !r.taken);
    r = bar(&p, &st, 0, 1080);

    /* ZL tapped alone is the game's; held longer, or with - , it is not. */
    r = bar(&p, &st, zl, 2000);
    r = bar(&p, &st, 0, 2100);
    assert(r.extra == zl);
    r = bar(&p, &st, 0, 2170);
    assert(r.extra == zl);
    r = bar(&p, &st, 0, 2180);
    assert(!r.extra);
    r = bar(&p, &st, zl, 3000);
    r = bar(&p, &st, 0, 3250);
    assert(!r.extra);
    r = bar(&p, &st, zl, 4000);
    r = bar(&p, &st, zl | B_MINUS, 4010);                    /* a shortcut may have both */
    assert(r.view.set == -1 && !r.taken && (r.hidden & zl));
    r = bar(&p, &st, zl | B_MINUS | (1ull << 12), 4020);
    assert(idle(&r) && !r.taken);
    r = bar(&p, &st, 0, 4030);
    assert(!r.extra);
    r = bar(&p, &st, B_MINUS, 5000);
    r = bar(&p, &st, B_MINUS | zl, 5010);
    assert(!(r.hidden & zl) && !r.taken);
    r = bar(&p, &st, zl, 5020);
    assert(r.view.set == -1 && !(r.hidden & zl));
    r = bar(&p, &st, 0, 5030);
    assert(!r.extra);

    /* Four sets: which trigger came first tells the last two apart. */
    launcher_kv_set(&kv, "hotbar.15", "0x101+0xa0");         /* ZR and A */
    launcher_kv_set(&kv, "hotbar.23", "0x106:Next");         /* ZL, then ZR, and A */
    input_profile_apply(&p, &kv);
    memset(&st, 0, sizeof(st));
    r = bar(&p, &st, 0, 5900);
    assert(r.view.sides == 3 && r.hidden == (zl | zr));
    r = bar(&p, &st, zr | a, 6000);
    assert(r.view.set == 1 && r.view.pressed == 1u << 14 && r.mouse == 2 && held(r.keys, 0xa0));
    r = bar(&p, &st, 0, 6010);
    r = bar(&p, &st, zl, 6100);
    r = bar(&p, &st, zl | zr, 6110);
    assert(r.view.set == 2);
    r = bar(&p, &st, zl | zr | a, 6120);
    assert(r.wheels == 2 && r.view.pressed == 1u << 22);
    r = bar(&p, &st, zr, 6130);                              /* the first let go: the other's own set */
    assert(r.view.set == 1 && !r.extra);
    r = bar(&p, &st, zl | zr, 6140);                         /* nothing on ZR, then ZL: ZL's own */
    assert(r.view.set == 0);
    r = bar(&p, &st, 0, 6150);
    assert(!r.extra && r.view.set == -1);
    launcher_kv_set(&kv, "hotbar.25", "0x32");
    input_profile_apply(&p, &kv);
    r = bar(&p, &st, zr, 6200);
    r = bar(&p, &st, zr | zl, 6210);
    assert(r.view.set == 3);
    r = bar(&p, &st, zr | zl | (1ull << 12), 6220);
    assert(held(r.keys, 0x32) && !held(r.keys, 0x31));

    /* L and R instead, and the names of the sets. */
    p.hotbar = INPUT_HOTBAR_L_R;
    input_hotbar_triggers(&p, triggers);
    assert(triggers[0] == B_L && triggers[1] == (1ull << 7));
    input_hotbar_set_label(INPUT_HOTBAR_ZL_ZR, 3, " > ", text, sizeof(text));
    assert(!strcmp(text, "ZR > ZL"));
    input_hotbar_set_label(INPUT_HOTBAR_L_R, 0, " > ", text, sizeof(text));
    assert(!strcmp(text, "L"));

    /* A slot saved, one emptied over the controls of every game, one dropped. */
    memset(&kv, 0, sizeof(kv));
    assert(input_hotbar_parse(&slot, "0x74:Quicksave") && input_hotbar_save(&kv, 0, &slot));
    assert(launcher_kv_get(&kv, "hotbar.1", text, sizeof(text)) && !strcmp(text, "0x74:Quicksave"));
    slot.keys.count = 0;
    assert(input_hotbar_save(&kv, 14, &slot) && launcher_kv_get(&kv, "hotbar.15", text, sizeof(text)) && !strcmp(text, "none"));
    input_profile_apply(&p, &kv);
    assert(p.hotbar_slots[0].keys.code[0] == 0x74 && !strcmp(p.hotbar_slots[0].name, "Quicksave") && !p.hotbar_slots[14].keys.count);
    assert(input_hotbar_save(&kv, 14, NULL) && !launcher_kv_get(&kv, "hotbar.15", text, sizeof(text)));
    slot = (struct input_hotbar_slot){ { { 0x109 }, 1 }, "" };
    assert(!input_hotbar_save(&kv, 0, &slot) && !input_hotbar_save(&kv, INPUT_HOTBAR_SLOTS, NULL));
    /* All thirty-two with four keys and a long name each fit a settings file. */
    memset(&kv, 0, sizeof(kv));
    slot = (struct input_hotbar_slot){ { { 0xa2, 0xa0, 0xa4, 0x31 }, 4 }, "1234567890123456789012345678901" };
    for (unsigned int i = 0; i < INPUT_HOTBAR_SLOTS; i++) assert(input_hotbar_save(&kv, i, &slot));
    assert(kv.size < sizeof(kv.text) / 3);
}

int main(void)
{
    hotbar(); mapping(); transitions(); repeats(); repeat_flag(); persistence(); presets(); shortcuts();
    puts("Input profiles: mapping, transitions, key repeats, inheritance, double-press shortcuts, hotbar, and vibration settings passed");
    return 0;
}
