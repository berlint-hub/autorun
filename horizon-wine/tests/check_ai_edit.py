#!/usr/bin/env python3
"""The text editor's "Change with AI" (source/ai_edit_core.h, ai_edit.c,
launcher_text_edit.c, launcher.c), on a computer: the request's JSON escapes,
the file out of an OpenAI-style answer (OpenRouter's) with its escapes and an
error answer's message, what a model puts around the file, its lines, and the
changes between the file and the answer put in as the editor puts them --
checked against the answer for given cases and for random ones -- then that
the editor, the settings and the builds use it."""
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
#include "ai_edit_core.h"

static void apply( char **file, int *count, char **answer, const struct ai_edit *edits, int n )
{
    for (int i = 0; i < n; i++)
    {
        const struct ai_edit *e = &edits[i];
        if (e->kind == AI_EDIT_CHANGE) { assert( e->at < *count ); file[e->at] = answer[e->new_line]; }
        else if (e->kind == AI_EDIT_REMOVE)
        {
            assert( e->at < *count );
            memmove( file + e->at, file + e->at + 1, (size_t)(*count - e->at - 1) * sizeof(*file) );
            (*count)--;
        }
        else
        {
            assert( e->at <= *count );
            memmove( file + e->at + 1, file + e->at, (size_t)(*count - e->at) * sizeof(*file) );
            file[e->at] = answer[e->new_line];
            (*count)++;
        }
    }
}

static int check( const char **old, int old_count, const char **new_lines, int new_count )
{
    char *file[4096];
    struct ai_edit *edits;
    int count = old_count, n = ai_edit_diff( old, old_count, new_lines, new_count, &edits );

    assert( n >= 0 );
    for (int i = 0; i < old_count; i++) file[i] = (char *)old[i];
    apply( file, &count, (char **)new_lines, edits, n );
    assert( count == new_count );
    for (int i = 0; i < count; i++) assert( !strcmp( file[i], new_lines[i] ) );
    /* A line both have is never touched: every change is a line the answer
     * does not keep where it was. */
    free( edits );
    return n;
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

    /* An answer: the file, its escapes, UTF-8 from \\u and a surrogate pair. */
    {
        static const char answer[] =
            "{\"id\":\"gen-1\",\"model\":\"openrouter/free\",\"choices\":[{\"index\":0,\"message\":"
            "{\"role\":\"assistant\",\"content\":\"[Video]\\r\\nWidth=1280\\nName=\\\"caf\\u00e9\\\" \\ud83d\\ude00\"}}]}";
        char *error, *text = ai_answer_text( answer, sizeof(answer) - 1, &error );
        assert( text && !error );
        assert( !strcmp( text, "[Video]\r\nWidth=1280\nName=\"caf\xc3\xa9\" \xf0\x9f\x98\x80" ) );
        free( text );
    }
    /* An error: no file, the service's words. */
    {
        static const char answer[] = "{\"error\":{\"message\":\"No auth credentials found\",\"code\":401}}";
        char *error, *text = ai_answer_text( answer, sizeof(answer) - 1, &error );
        assert( !text && error && !strcmp( error, "No auth credentials found" ) );
        free( error );
    }
    /* A content of null (a refusal) is no file. */
    {
        static const char answer[] = "{\"choices\":[{\"message\":{\"role\":\"assistant\",\"content\":null}}]}";
        char *error, *text = ai_answer_text( answer, sizeof(answer) - 1, &error );
        assert( !text && !error );
    }

    /* What a model puts around the file. */
    {
        char a[] = "<think>the user wants 720p</think>\n```ini\n[Video]\nWidth=1280\n```\n";
        char b[] = "[Video]\nWidth=1280\n";
        char c[] = "```\nx=1\n```";
        ai_answer_clean( a );
        ai_answer_clean( b );
        ai_answer_clean( c );
        assert( !strcmp( a, "[Video]\nWidth=1280" ) );
        assert( !strcmp( b, "[Video]\nWidth=1280" ) );
        assert( !strcmp( c, "x=1" ) );
    }

    /* Its lines, at any line end. */
    {
        char text[] = "a\r\nb\nc\rd";
        int count;
        char **lines = ai_answer_lines( text, &count );
        assert( lines && count == 4 );
        assert( !strcmp( lines[0], "a" ) && !strcmp( lines[1], "b" ) && !strcmp( lines[2], "c" ) &&
                !strcmp( lines[3], "d" ) );
        free( lines );
    }

    /* The changes: a value changed is one change, the rest kept. */
    {
        const char *old[] = { "; video", "[Video]", "Width=1920", "Height=1080", "VSync=1", "[Audio]", "Volume=80" };
        const char *wanted[] = { "; video", "[Video]", "Width=1280", "Height=720", "VSync=0", "[Audio]", "Volume=80" };
        struct ai_edit *edits;
        int n = ai_edit_diff( old, 7, wanted, 7, &edits );
        assert( n == 3 );
        for (int i = 0; i < 3; i++) assert( edits[i].kind == AI_EDIT_CHANGE && edits[i].old_line == i + 2 );
        free( edits );
        assert( check( old, 7, wanted, 7 ) == 3 );
    }
    /* Added, removed, and nothing. */
    {
        const char *old[] = { "a=1", "b=2", "c=3" };
        const char *added[] = { "a=1", "b=2", "shadows=0", "c=3" };
        const char *removed[] = { "a=1", "c=3" };
        const char *empty[] = { "" };
        struct ai_edit *edits;
        assert( check( old, 3, added, 4 ) == 1 );
        assert( check( old, 3, removed, 2 ) == 1 );
        assert( check( old, 3, old, 3 ) == 0 );
        assert( check( old, 3, empty, 1 ) == 3 );
        assert( ai_edit_diff( old, AI_EDIT_MAX_LINES + 1, old, 3, &edits ) < 0 );
    }
    /* Random files and answers from a few lines, put in and compared. */
    {
        static const char *pool[] = { "a=1", "a=2", "b=1", "[x]", "", "; c", "b=2" };
        const char *old[60], *new_lines[60];
        unsigned int seed = 12345;
        for (int round = 0; round < 3000; round++)
        {
            int oc = (int)((seed = seed * 1103515245u + 12345u) >> 16) % 40;
            int nc = (int)((seed = seed * 1103515245u + 12345u) >> 16) % 40;
            for (int i = 0; i < oc; i++) old[i] = pool[((seed = seed * 1103515245u + 12345u) >> 16) % 7];
            for (int i = 0; i < nc; i++) new_lines[i] = pool[((seed = seed * 1103515245u + 12345u) >> 16) % 7];
            check( old, oc, new_lines, nc );
        }
    }
    puts( "ai edit: JSON, answers, cleaning, lines, and 3000 random files changed into their answers" );
    return 0;
}
'''

with tempfile.TemporaryDirectory() as directory:
    path = Path(directory) / 'ai_edit.c'
    path.write_text(program)
    subprocess.run([os.environ.get('WINE_NX_HOST_CC', os.environ.get('CC', 'cc')), '-std=gnu11', '-O1', '-g',
                    '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                    '-I', str(source), str(path), '-o', str(Path(directory) / 'ai_edit')], check=True)
    subprocess.run([str(Path(directory) / 'ai_edit')], check=True)

# The editor, the settings and the builds.
edit = (source / 'launcher_text_edit.c').read_text()
launcher = (source / 'launcher.c').read_text()
cmake = (root / 'horizon-wine/CMakeLists.txt').read_text()
host = (root / 'horizon-wine/tests/check-launcher-host.sh').read_text()
ai = (source / 'ai_edit.c').read_text()
assert '"Remove this line", "Change the file with AI" };' in edit and 'ui_menu( ui, "Line", items, 5, 0 )' in edit
assert 'case 4:\n        if (!ai_change( ui, text, name )) return 0;' in edit
assert 'if (ui_ask( ui, "Change with AI", summary, hints, 2 ) != UI_A)' in edit
assert 'text_edit_ai_config( l );\n            launcher_text_edit( ui, picked, file_name( picked ) );' in launcher
assert '"ai-key"' in launcher and '"ai-model"' in launcher and '"ai-url"' in launcher
assert cmake.count('source/ai_edit.c') == 2 and '"$horizon_wine/source/ai_edit.c"' in host
assert '#define AI_EDIT_DEFAULT_URL   "https://openrouter.ai/api/v1/chat/completions"' in (source / 'ai_edit.h').read_text()
assert 'Authorization: Bearer %s' in ai and 'CURLOPT_POSTFIELDS' in ai
print('ai edit: the editor\'s menu, the settings, the request and the builds')
