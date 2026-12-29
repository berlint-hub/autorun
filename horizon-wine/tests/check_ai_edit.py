#!/usr/bin/env python3
"""The launcher's AI help (source/ai_edit_core.h, ai_controls.h, ai_edit.c,
launcher_ai.c), on a computer: the request's JSON escapes, the text out of an
OpenAI-style answer and Anthropic's, what a model says of a file put in as the
launcher puts it, what it says of the controls, and answers of any bytes; then
that the editor, the settings and the builds use it. The network and the
screens are check-launcher-host.sh's (tests/ai_server.py)."""
from pathlib import Path
import os
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
source = root / 'horizon-wine/source'

program = r'''
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ai_controls.h"

static char text[4096], note[AI_NOTE_MAX];

/* The answer put into file as launcher_ai.c does, and compared; how many
 * changes it was. */
static int check( const char *answer, const char *const *old, int count, const char *wanted )
{
    char *file[64], out[4096] = "";
    struct ai_edit *edits;
    int n, understood;

    strcpy( text, answer );
    n = ai_edit_parse( text, old, count, &edits, note, sizeof(note), &understood );
    assert( n >= 0 );
    for (int i = 0; i < count; i++) file[i] = (char *)old[i];
    for (int i = 0; i < n; i++)
    {
        const struct ai_edit *e = &edits[i];

        if (e->kind == AI_EDIT_CHANGE) { assert( e->at < count ); file[e->at] = (char *)e->text; }
        else if (e->kind == AI_EDIT_REMOVE)
        {
            assert( e->at < count );
            memmove( file + e->at, file + e->at + 1, (size_t)(--count - e->at) * sizeof(*file) );
        }
        else
        {
            assert( e->at <= count );
            memmove( file + e->at + 1, file + e->at, (size_t)(count++ - e->at) * sizeof(*file) );
            file[e->at] = (char *)e->text;
        }
    }
    for (int i = 0; i < count; i++) { strcat( out, file[i] ); strcat( out, "\n" ); }
    if (strcmp( out, wanted )) { fprintf( stderr, "got:\n%swanted:\n%s", out, wanted ); abort(); }
    free( edits );
    return understood ? n : -1;
}

static char *answer( const char *json, enum ai_stop *stop, char **error )
{
    return ai_answer_text( json, strlen( json ), stop, error );
}

static int is_keys( const struct input_binding *b, unsigned int count, unsigned int first, unsigned int second )
{
    return b->count == count && (!count || b->code[0] == first) && (count < 2 || b->code[1] == second);
}

int main( void )
{
    char out[256];
    long used;

    /* The request's JSON. */
    used = ai_json_escape( out, sizeof(out), 0, "a\"b\\c\nd\te\x01" "f" );
    assert( used > 0 && !strcmp( out, "a\\\"b\\\\c\\nd\\te\\u0001f" ) );
    assert( ai_json_escape( out, 8, 0, "0123456789" ) < 0 && strlen( out ) < 8 );
    used = ai_json_escape( out, sizeof(out), 2, "x" );
    assert( used == 3 );

    /* An OpenAI-style answer, its escapes, UTF-8 from \\u and a surrogate
     * pair; a key of the same name inside a text is no key. */
    {
        enum ai_stop stop;
        char *error, *got = answer(
            "{\"id\":\"gen-1\",\"choices\":[{\"index\":0,\"finish_reason\":\"stop\",\"message\":{\"role\":\"assistant\","
            "\"reasoning\":\"the \\\"content\\\": \\\"no\\\" }]\",\"content\":"
            "\"12| Name=\\\"caf\\u00e9\\\" \\ud83d\\ude00\\n-3|\"}}]}", &stop, &error );
        assert( got && !error && stop == AI_STOP_DONE );
        assert( !strcmp( got, "12| Name=\"caf\xc3\xa9\" \xf0\x9f\x98\x80\n-3|" ) );
        free( got );
        /* Cut off, refused, empty, and the service's own words. */
        got = answer( "{\"choices\":[{\"finish_reason\":\"length\",\"message\":{\"content\":\"1| a\"}}]}", &stop, &error );
        assert( got && stop == AI_STOP_LENGTH );
        free( got );
        assert( !answer( "{\"choices\":[{\"finish_reason\":\"stop\",\"message\":{\"content\":null}}]}", &stop, &error ) && !error );
        assert( !answer( "{\"error\":{\"message\":\"No auth credentials found\",\"code\":401}}", &stop, &error ) );
        assert( error && !strcmp( error, "No auth credentials found" ) );
        free( error );
        assert( !answer( "<html>Bad gateway</html>", &stop, &error ) && !error );
        assert( !answer( "", &stop, &error ) && !error );
        assert( !answer( "{\"choices\":[{\"message\":{\"content\":\"never ends", &stop, &error ) && !error );
        /* Anthropic's: blocks, what the model thought left out. */
        got = answer( "{\"model\":\"claude\",\"content\":[{\"type\":\"thinking\",\"thinking\":\"\",\"signature\":\"x\"},"
                      "{\"type\":\"text\",\"text\":\"NOTE: a\\n\"},{\"type\":\"text\",\"text\":\"1| b\"}],"
                      "\"stop_reason\":\"end_turn\"}", &stop, &error );
        assert( got && stop == AI_STOP_DONE && !strcmp( got, "NOTE: a\n1| b" ) );
        free( got );
        assert( !answer( "{\"content\":[],\"stop_reason\":\"refusal\"}", &stop, &error ) && stop == AI_STOP_REFUSED );
        assert( !answer( "{\"type\":\"error\",\"error\":{\"type\":\"authentication_error\",\"message\":\"invalid x-api-key\"}}",
                         &stop, &error ) && error && !strcmp( error, "invalid x-api-key" ) );
        free( error );
    }

    /* The file as it is sent: numbered, nothing private, only binds when asked. */
    {
        const char *old[] = { "Width=1920", "Password=secret", "" };
        const char *binds[] = { "seta r_mode 4", "bind w a", "bind s b", "bind a c", "bind d d", "bind e e", "bind f f",
                                "bind g g", "unbindall" };
        char *sent = ai_number_lines( old, 3, 1 );
        assert( !strcmp( sent, "1| Width=1920\n2| (private, not shown)\n3| \n" ) );
        free( sent );
        sent = ai_number_lines( binds, 9, 1 );
        assert( !strncmp( sent, "2| bind w a\n", 12 ) && strstr( sent, "9| unbindall\n" ) );
        free( sent );
    }

    /* The changes: changed, added at the start, in the middle and at the end,
     * removed, said twice; what was not asked for is left out. */
    {
        const char *old[] = { "[Video]", "Width=1920", "  Height=1080", "VSync=1", "Password=x" };
        const char *same = "[Video]\nWidth=1920\n  Height=1080\nVSync=1\nPassword=x\n";

        assert( check( "NOTE: Ni\xc5\xbe\xc5\xa1\xc3\xad rozli\xc5\xa1" "en\xc3\xad.\n2| Width=1280\n3|   Height=720\n4| VSync=1\n", old, 5,
                       "[Video]\nWidth=1280\n  Height=720\nVSync=1\nPassword=x\n" ) == 2 );
        assert( !strcmp( note, "Ni\xc5\xbe\xc5\xa1\xc3\xad rozli\xc5\xa1" "en\xc3\xad." ) );
        assert( check( "<think>2| no</think>\n```\n+0| ; tuned\r\n-4|\n+4| VSync=0\n+4| AA=0\n2|Width=1\n2| Width=1280\n"
                       "+5| End=1\n```", old, 5,
                       "; tuned\n[Video]\nWidth=1280\n  Height=1080\nVSync=0\nAA=0\nPassword=x\nEnd=1\n" ) == 6 );
        assert( check( "5| Password=y\n-5|\n99| a\n0| b\n-99|\n+6| c", old, 5, same ) == 0 );
        assert( check( "[Video]\nWidth=1280\n", old, 5, same ) == -1 );
        assert( check( "NOTE: nic", old, 5, same ) == 0 );
        assert( check( "-1|\n-2|\n-3|\n-4|", old, 4, "" ) == 4 );
    }

    /* Controls. */
    {
        struct ai_controls c;
        int unknown;

        strcpy( text, "NOTE: Prey.\nMODE = Keyboard\nA = Space\nZR = Left click\nLUP = W\nRUP = Mouse up\n"
                      "Left stick click = left_shift\nX = Left Ctrl + S\nY = numpad +\nB = Numpad + + F5\nPLUS = Esc\n"
                      "MINUS = None\nL = =\nR = Mouse2\nDOWN = Blurp\nHOTBAR = L R\nHOTBAR 1 LEFT = F5 : Quicksave\n"
                      "hotbar 4 a = Wheel up:Next\nHOTBAR 2 UP = Mouse up : No\nHOTBAR 9 UP = 1\nUP = A+B+C+D+E\n" );
        assert( ai_controls_parse( text, &c, note, sizeof(note), &unknown ) == 17 && unknown == 3 );
        assert( c.mode == INPUT_KEYBOARD_MOUSE && c.hotbar == INPUT_HOTBAR_L_R && !strcmp( note, "Prey." ) );
        assert( is_keys( &c.keys[0], 1, 0x20, 0 ) && is_keys( &c.keys[7], 1, INPUT_MOUSE_LEFT, 0 ) );
        assert( is_keys( &c.keys[16], 1, 0x57, 0 ) && is_keys( &c.keys[20], 1, INPUT_MOUSE_UP, 0 ) );
        assert( is_keys( &c.keys[10], 1, 0xa0, 0 ) && is_keys( &c.keys[2], 2, 0xa2, 0x53 ) );
        assert( is_keys( &c.keys[3], 1, 0x6b, 0 ) && is_keys( &c.keys[1], 2, 0x6b, 0x74 ) );
        assert( is_keys( &c.keys[8], 1, 0x1b, 0 ) && (c.keys_set >> 9 & 1) && !c.keys[9].count );
        assert( is_keys( &c.keys[4], 1, 0xbb, 0 ) && is_keys( &c.keys[5], 1, INPUT_MOUSE_RIGHT, 0 ) );
        assert( !(c.keys_set >> 13 & 1) && !(c.keys_set >> 12 & 1) );
        assert( is_keys( &c.slots[0].keys, 1, 0x74, 0 ) && !strcmp( c.slots[0].name, "Quicksave" ) );
        assert( is_keys( &c.slots[30].keys, 1, INPUT_WHEEL_UP, 0 ) && !strcmp( c.slots[30].name, "Next" ) );
        assert( !c.slots[9].keys.count );
        /* Every name a question lists is understood in the answer. */
        for (unsigned int code = 1; code < INPUT_MOUSE_END; code++)
        {
            const char *label = input_key_label( code );
            struct input_binding b;
            if (label) assert( ai_keys_parse( label, strlen( label ), &b ) && is_keys( &b, 1, code, 0 ) );
        }
        strcpy( text, "I cannot help with that." );
        assert( !ai_controls_parse( text, &c, note, sizeof(note), &unknown ) && !unknown && c.hotbar == -1 );
    }
    /* Any bytes at all. */
    {
        static const char pool[] = "NOTE:|+-12 3=HOTBARZLA\n\r\"\\{}[],u0:";
        const char *old[] = { "a", "b", "c" };
        unsigned int seed = 12345;

        for (int round = 0; round < 20000; round++)
        {
            struct ai_controls c;
            struct ai_edit *edits;
            enum ai_stop stop;
            char *error, *got;
            int len = (int)((seed = seed * 1103515245u + 12345u) >> 16) % 80, unknown;

            for (int i = 0; i < len; i++) text[i] = pool[((seed = seed * 1103515245u + 12345u) >> 16) % (sizeof(pool) - 1)];
            text[len] = 0;
            got = ai_answer_text( text, (size_t)len, &stop, &error );
            free( got );
            free( error );
            got = strdup( text );
            ai_controls_parse( got, &c, note, sizeof(note), &unknown );
            free( got );
            assert( ai_edit_parse( text, old, 3, &edits, note, sizeof(note), &unknown ) >= 0 );
            free( edits );
        }
    }
    puts( "ai edit: JSON, answers, changes to a file, controls, and 20000 answers of any bytes" );
    return 0;
}
'''

with tempfile.TemporaryDirectory() as directory:
    path = Path(directory) / 'ai_edit.c'
    path.write_text(program)
    subprocess.run([os.environ.get('WINE_NX_HOST_CC', os.environ.get('CC', 'cc')), '-std=gnu11', '-O1', '-g',
                    '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                    '-D_GNU_SOURCE', '-I', str(source), str(path), str(source / 'input_profile.c'), '-lm', '-o', str(Path(directory) / 'ai_edit')], check=True)
    subprocess.run([str(Path(directory) / 'ai_edit')], check=True)

# The editor, the settings and the builds.
edit = (source / 'launcher_text_edit.c').read_text()
launcher = (source / 'launcher.c').read_text()
cmake = (root / 'horizon-wine/CMakeLists.txt').read_text()
host = (root / 'horizon-wine/tests/check-launcher-host.sh').read_text()
help_ = (source / 'launcher_ai.c').read_text()
ai = (source / 'ai_edit.c').read_text()
assert '"Change the file with AI", "Change the whole line"' in edit and 'if (!launcher_ai_edit( ui, text, name )) return 0;' in edit
assert 'ai_used == TEXT_EDIT_AI_CHANGED && !backup_file( path )' in edit
assert 'ai_config( l, p );\n            launcher_text_edit( ui, picked, file_name( picked ) );' in launcher
assert '"ai-key"' in launcher and '"ai-model"' in launcher and '"ai-url"' in launcher
# Nothing is put in before the user has seen it.
assert help_.count('ai_review( ui, ') == 2
for name in ('ai_edit.c', 'launcher_ai.c'):
    assert cmake.count(f'source/{name}') == 2 and f'"$horizon_wine/source/{name}"' in host
assert '#define AI_EDIT_DEFAULT_URL   "https://openrouter.ai/api/v1/chat/completions"' in (source / 'ai_edit.h').read_text()
assert 'Authorization: Bearer %s' in ai and 'x-api-key: %s' in ai and 'CURLOPT_SSL_VERIFYPEER, 1L' in ai
print('ai edit: the editor\'s menu, the settings, the request and the builds')
