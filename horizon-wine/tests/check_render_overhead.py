#!/usr/bin/env python3
"""Exercise production D3D9 fast paths and GL flush addressing with host stubs.

The real functions run under ASan/UBSan; stubs only replace driver/API calls.
"""
from pathlib import Path
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]

def function(source, name):
    start = source.index(name + '(') if name + '(' in source else source.index(name + ' (')
    start = source.rfind('\n', 0, start) + 1
    brace = source.index('{', start)
    depth, end = 1, brace + 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end] + '\n'

def run(name, source):
    with tempfile.TemporaryDirectory(prefix='wine-nx-render-') as tmp:
        src, exe = Path(tmp) / 'test.c', Path(tmp) / 'test'
        src.write_text(source)
        subprocess.run(['cc', '-std=c11', '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-g', str(src), '-o', str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
    print('PASS:', name)

common = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#define ARRAY_SIZE(a) (sizeof(a)/sizeof((a)[0]))
#define TRACE(...) ((void)0)
#define WARN(...) ((void)0)
#define ERR(...) ((void)0)
#define WINAPI
#define DECLSPEC_HOTPATCH
#define TRUE 1
#define FALSE 0
'''
s = (root / 'dlls/d3d9/device.c').read_text()
tss = s[s.index('static const enum wined3d_texture_stage_state tss_lookup[]'):]
tss = tss[:tss.index('};') + 2]
enums = list(dict.fromkeys(re.findall(r'WINED3D_TSS_\w+', tss)))
prefix = common + 'enum wined3d_texture_stage_state { ' + ','.join(enums) + ' };\n' + r'''
typedef unsigned DWORD, D3DRENDERSTATETYPE, D3DSAMPLERSTATETYPE, D3DTEXTURESTAGESTATETYPE;
typedef int HRESULT;
#define D3D_OK 0
#define D3DRS_POINTSIZE 154
#define D3D9_RESZ_CODE 0x7fa05000u
#define D3DVERTEXTEXTURESAMPLER0 257
#define D3DVERTEXTEXTURESAMPLER3 260
#define WINED3D_VERTEX_SAMPLER_OFFSET 16
struct state { unsigned rs[256], sampler_states[20][14], texture_states[8][64]; };
struct d3d9_device { int multithreaded, recording; struct state *stateblock_state, *update_state; };
typedef struct d3d9_device IDirect3DDevice9Ex;
#define impl_from_IDirect3DDevice9Ex(d) (d)
#define wined3d_render_state_from_d3d(s) (s)
#define wined3d_sampler_state_from_d3d(s) (s)
static int locks, held, sets, resolves;
static void wined3d_mutex_lock(void) { assert(!held); held=1; locks++; }
static void wined3d_mutex_unlock(void) { assert(held); held=0; }
static void resolve_depth_buffer(struct d3d9_device *d) { assert(held); resolves++; }
static void wined3d_stateblock_set_render_state(struct state *s, unsigned k, unsigned v)
{ assert(held); sets++; if(k<256) s->rs[k]=v; }
static void wined3d_stateblock_set_sampler_state(struct state *s,unsigned i,unsigned k,unsigned v)
{ assert(held); sets++; if(i<20 && k<14) s->sampler_states[i][k]=v; }
static void wined3d_stateblock_set_texture_stage_state(struct state *s,unsigned i,unsigned k,unsigned v)
{ assert(held); sets++; if(i<8 && k<64) s->texture_states[i][k]=v; }
'''
code = '\n'.join(function(s, name) for name in ('d3d9_device_SetRenderState', 'd3d9_device_SetTextureStageState', 'd3d9_device_SetSamplerState'))
test = r'''
int main(void) {
    struct state primary={0}, recorded={0};
    struct d3d9_device d={0,0,&primary,&primary};
    for (int i=0;i<1000;i++) {
        d3d9_device_SetRenderState(&d,7,0);
        d3d9_device_SetTextureStageState(&d,0,1,0);
        d3d9_device_SetSamplerState(&d,0,1,0);
    }
    assert(locks==0 && sets==0);
    d3d9_device_SetRenderState(&d,7,1);
    d3d9_device_SetTextureStageState(&d,2,32,9);
    d3d9_device_SetSamplerState(&d,257,1,3);
    assert(locks==3 && primary.rs[7]==1 && primary.texture_states[2][WINED3D_TSS_CONSTANT]==9);
    assert(primary.sampler_states[16][1]==3);
    d3d9_device_SetTextureStageState(&d,2,32,9);
    d3d9_device_SetSamplerState(&d,257,1,3);
    assert(locks==3);
    d.recording=1; d.update_state=&recorded;
    d3d9_device_SetRenderState(&d,7,1);
    d3d9_device_SetTextureStageState(&d,2,32,9);
    d3d9_device_SetSamplerState(&d,257,1,3);
    assert(locks==6 && recorded.rs[7]==1 && recorded.sampler_states[16][1]==3);
    assert(recorded.texture_states[2][WINED3D_TSS_CONSTANT]==9);
    d.recording=0; d.update_state=&primary; d.multithreaded=1;
    d3d9_device_SetRenderState(&d,7,1);
    d3d9_device_SetTextureStageState(&d,2,32,9);
    d3d9_device_SetSamplerState(&d,257,1,3);
    assert(locks==9);
    d.multithreaded=0;
    d3d9_device_SetRenderState(&d,D3DRS_POINTSIZE,D3D9_RESZ_CODE);
    d3d9_device_SetRenderState(&d,D3DRS_POINTSIZE,D3D9_RESZ_CODE);
    assert(resolves==2 && locks==11);
    d3d9_device_SetRenderState(&d,~0u,0);
    d3d9_device_SetSamplerState(&d,~0u,1,0);
    d3d9_device_SetSamplerState(&d,0,~0u,0);
    d3d9_device_SetTextureStageState(&d,~0u,1,0);
    d3d9_device_SetTextureStageState(&d,0,~0u,0);
    assert(!held);
}
'''
run('D3D9 redundant states, changes, recording, multithreaded devices, RESZ, invalid indices', prefix+tss+code+test)

s = (root/'dlls/wined3d/context_gl.c').read_text()
prefix = common + r'''
#define ARB_MAP_BUFFER_RANGE 0
#define APPLE_FLUSH_BUFFER_RANGE 1
#define GL_EXTCALL(x) x
#define checkGLcall(x) ((void)0)
struct wined3d_gl_info { int supported[2]; };
struct wined3d_context_gl { struct wined3d_gl_info *gl_info; };
struct wined3d_bo { int coherent; size_t buffer_offset; };
struct wined3d_bo_gl { struct wined3d_bo b; unsigned binding, id; };
struct wined3d_const_bo_address { struct wined3d_bo *buffer_object; const void *addr; };
struct wined3d_range { size_t offset,size; };
#define wined3d_bo_gl(b) ((struct wined3d_bo_gl *)(b))
static size_t offset_seen, size_seen; static unsigned calls;
static void wined3d_context_gl_bind_bo(struct wined3d_context_gl *c,unsigned b,unsigned id) {}
static void glFlushMappedBufferRange(unsigned b,size_t offset,size_t size)
{ calls++; offset_seen=offset; size_seen=size; }
#define glFlushMappedBufferRangeAPPLE glFlushMappedBufferRange
'''
code = function(s,'flush_bo_ranges') + function(s,'wined3d_context_gl_flush_bo_address')
test = r'''
int main(void) {
    struct wined3d_gl_info info={{1,0}};
    struct wined3d_context_gl ctx={&info};
    struct wined3d_bo_gl bo={{0,4096},1,2};
    struct wined3d_const_bo_address a={&bo.b,(void *)123};
    wined3d_context_gl_flush_bo_address(&ctx,&a,37);
    assert(calls==1 && offset_seen==4219 && size_seen==37);
    struct wined3d_range r={19,43};
    flush_bo_ranges(&ctx,&a,1,&r);
    assert(calls==2 && offset_seen==4238 && size_seen==43);
    bo.b.coherent=1;
    wined3d_context_gl_flush_bo_address(&ctx,&a,37);
    a.buffer_object=NULL;
    wined3d_context_gl_flush_bo_address(&ctx,&a,37);
    assert(calls==2);
}
'''
run('GL flush offsets include the suballocation and mapping offset exactly once',prefix+code+test)

s = (root/'dlls/opengl32/unix_wgl.c').read_text()
prefix = common + r'''
#define __SWITCH__ 1
#define GL_MAP_FLUSH_EXPLICIT_BIT 16
#define GL_INVALID_OPERATION 1
#define GL_INVALID_VALUE 2
#define VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE 3
typedef int TEB, VkResult;
typedef struct { int sType; void *memory; size_t offset,size; } VkMappedMemoryRange;
struct vk_device { void *vk_device; int (*p_vkFlushMappedMemoryRanges)(void *,unsigned,void *); };
struct buffer {
    void *vk_memory, *map_ptr, *host_ptr;
    struct vk_device *vk_device;
    int pinned, explicit_flush, copy_on_flush;
    size_t map_length;
    unsigned map_access;
};
static unsigned wine_nx_gl_explicit_flushes;
static unsigned long long wine_nx_gl_copy_bytes;
static int error;
static void *clean_ptr; static size_t clean_size;
static void set_gl_error(TEB *teb, int e) { error=e; }
static void wine_nx_nouveau_cpu_clean_range(void *p,size_t n) { clean_ptr=p; clean_size=n; }
'''
test = r'''
int main(void) {
    char bytes[256];
    struct buffer b={.pinned=1,.explicit_flush=1,.map_ptr=bytes+64,.map_length=128,
                     .map_access=GL_MAP_FLUSH_EXPLICIT_BIT};
    flush_buffer(NULL,&b,17,33);
    assert(clean_ptr==bytes+81 && clean_size==33 && !error && wine_nx_gl_explicit_flushes==1);
    flush_buffer(NULL,&b,128,0); assert(!error && wine_nx_gl_explicit_flushes==1);
    flush_buffer(NULL,&b,129,0); assert(error==GL_INVALID_VALUE);
    error=0; flush_buffer(NULL,&b,120,9); assert(error==GL_INVALID_VALUE);
    error=0; flush_buffer(NULL,&b,(size_t)-1,4); assert(error==GL_INVALID_VALUE);
    assert(wine_nx_gl_explicit_flushes==1);
    b.map_access=0; error=0;
    flush_buffer(NULL,&b,0,4); assert(error==GL_INVALID_OPERATION);
    b.map_access=GL_MAP_FLUSH_EXPLICIT_BIT; b.map_ptr=NULL; error=0;
    flush_buffer(NULL,&b,0,4); assert(error==GL_INVALID_OPERATION);
    b.map_ptr=bytes; b.explicit_flush=0; error=0;
    flush_buffer(NULL,&b,0,4); assert(!error && wine_nx_gl_explicit_flushes==1);
    /* A mapping that is a copy: the flushed range, and only it, goes to the host's memory. */
    char host[64]={0}, copy[64];
    struct buffer c={.copy_on_flush=1,.map_ptr=copy,.host_ptr=host,.map_length=sizeof(copy)};
    memset(copy,0x5a,sizeof(copy)); error=0;
    flush_buffer(NULL,&c,8,16);
    assert(!error && wine_nx_gl_copy_bytes==16 && !host[7] && host[8]==0x5a && host[23]==0x5a && !host[24]);
    flush_buffer(NULL,&c,60,5); assert(error==GL_INVALID_VALUE && wine_nx_gl_copy_bytes==16 && !host[60]);
    error=0; flush_buffer(NULL,&c,(size_t)-1,4); assert(error==GL_INVALID_VALUE);
    c.map_ptr=NULL; error=0; flush_buffer(NULL,&c,0,4); assert(error==GL_INVALID_VALUE);
}
'''
run('Pinned flush mapping offsets, bounds, overflow, unmapped and conservative fallback',prefix+function(s,'flush_buffer')+test)

def definition(source, name):
    """The function's definition, not a call or a prototype of it."""
    for match in re.finditer(r'^[A-Za-z][^\n;]*\b' + name + r'\(', source, re.M):
        brace, semicolon = source.find('{', match.end()), source.find(';', match.end())
        if brace != -1 and (semicolon == -1 or brace < semicolon):
            return function(source[match.start():], name)
    raise ValueError(name)

# wined3d: a redundant set on the primary stateblock changes nothing, so the
# next draw sends no command for it: no shader, declaration or index buffer
# rebound, no constants uploaded. A recorded stateblock still records it.
s = (root/'dlls/wined3d/stateblock.c').read_text()
h = (root/'include/wine/wined3d.h').read_text()
prefix = common + r'''
#include <stdio.h>
typedef int BOOL, HRESULT;
typedef unsigned int UINT;
typedef struct { long left, top, right, bottom; } RECT;
enum wined3d_format_id { WINED3DFMT_UNKNOWN };
#define CDECL
#define S_OK 0
#define WINED3D_OK 0
#define WINED3DERR_INVALIDCALL (-1)
#define CHAR_BIT 8
#define WINED3D_MAX_CONSTS_I 16
#define WINED3D_MAX_CONSTS_B 16
#define WINED3D_RS_COLORVERTEX 141
enum wined3d_stateblock_type { WINED3D_SBT_RECORDED = 4, WINED3D_SBT_PRIMARY = 5 };
struct wined3d_vec4 { float x, y, z, w; };
struct wined3d_ivec4 { int x, y, z, w; };
struct wined3d_shader { int ref; };
struct wined3d_buffer { int ref; };
struct wined3d_vertex_declaration { int ref; BOOL diffuse, specular, normal, point_size, position_transformed; };
struct wined3d_stateblock_state
{
    struct wined3d_shader *vs, *ps;
    struct wined3d_vec4 vs_consts_f[256], ps_consts_f[224], clip_planes[8];
    struct wined3d_ivec4 vs_consts_i[16], ps_consts_i[16];
    BOOL vs_consts_b[16], ps_consts_b[16];
    struct wined3d_vertex_declaration *vertex_declaration;
    unsigned int rs[256];
    struct wined3d_buffer *index_buffer;
    enum wined3d_format_id index_format;
    RECT scissor_rect;
};
struct wined3d_saved_states
{
    uint32_t vs_consts_f[8], ps_consts_f[7], clipplane;
    uint32_t vertexShaderConstantsI, vertexShaderConstantsB, pixelShaderConstantsI, pixelShaderConstantsB;
    unsigned int vertexShader : 1, pixelShader : 1, ffp_vs_settings : 1, ffp_ps_settings : 1, fog_constants : 1;
    unsigned int vertexDecl : 1, texture_matrices : 1, position_transformed : 1, transforms : 1;
    unsigned int scissorRect : 1, indices : 1;
};
struct wined3d_d3d_info { struct { unsigned int vs_uniform_count, ps_uniform_count, max_clip_distances; } limits; BOOL full_ffp_varyings; };
struct wined3d_adapter { struct wined3d_d3d_info d3d_info; };
struct wined3d_device { struct wined3d_adapter *adapter; };
struct wined3d_stateblock
{
    enum wined3d_stateblock_type type;
    struct wined3d_device *device;
    struct wined3d_stateblock_state stateblock_state;
    struct wined3d_saved_states changed;
};
static void wined3d_shader_incref(struct wined3d_shader *s) { s->ref++; }
static void wined3d_shader_decref(struct wined3d_shader *s) { assert(s->ref > 0); s->ref--; }
static void wined3d_buffer_incref(struct wined3d_buffer *b) { b->ref++; }
static void wined3d_buffer_decref(struct wined3d_buffer *b) { assert(b->ref > 0); b->ref--; }
static void wined3d_vertex_declaration_incref(struct wined3d_vertex_declaration *d) { d->ref++; }
static void wined3d_vertex_declaration_decref(struct wined3d_vertex_declaration *d) { assert(d->ref > 0); d->ref--; }
static const char *debug_d3dformat(int f) { return ""; }
static const char *wine_dbgstr_rect(const RECT *r) { return ""; }
'''
code = definition(h, 'wined3d_bound_range') + definition(s, 'wined3d_bitmap_set_bits') + ''.join(
    definition(s, 'wined3d_stateblock_set_' + name) for name in (
        'vertex_shader', 'pixel_shader', 'vs_consts_f', 'vs_consts_i', 'vs_consts_b', 'ps_consts_f', 'ps_consts_i',
        'ps_consts_b', 'vertex_declaration', 'scissor_rect', 'index_buffer', 'clip_plane'))
test = r'''
static const struct wined3d_saved_states none;
#define UNCHANGED(sb) (!memcmp(&(sb)->changed, &none, sizeof(none)))
#define CLEAR(sb) memset(&(sb)->changed, 0, sizeof((sb)->changed))

static void run(struct wined3d_stateblock *sb, int primary)
{
    static struct wined3d_shader vs1, vs2, ps1;
    static struct wined3d_vertex_declaration d1 = {.diffuse = 1}, d2;
    static struct wined3d_buffer ib1;
    struct wined3d_vec4 f[3] = {{1, 2, 3, 4}, {5, 6, 7, 8}, {-0.0f, 0, 0, 0}};
    struct wined3d_ivec4 i[2] = {{1, 2, 3, 4}, {5, 6, 7, 8}};
    BOOL b[3] = {1, 0, 2};
    RECT r = {1, 2, 3, 4}, r2 = {1, 2, 3, 5};
    int ref;

    CLEAR(sb);
    wined3d_stateblock_set_vertex_shader(sb, &vs1);
    assert(sb->changed.vertexShader && sb->stateblock_state.vs == &vs1);
    CLEAR(sb); ref = vs1.ref;
    wined3d_stateblock_set_vertex_shader(sb, &vs1);
    assert(UNCHANGED(sb) == primary && vs1.ref == ref);
    wined3d_stateblock_set_vertex_shader(sb, &vs2);
    assert(sb->changed.vertexShader && vs1.ref == ref - 1 && sb->stateblock_state.vs == &vs2);
    CLEAR(sb);
    wined3d_stateblock_set_vertex_shader(sb, NULL);
    assert(sb->changed.vertexShader && sb->changed.fog_constants);
    CLEAR(sb);
    wined3d_stateblock_set_vertex_shader(sb, NULL);         /* the fixed function pipeline again */
    assert(UNCHANGED(sb) == primary);

    CLEAR(sb);
    wined3d_stateblock_set_pixel_shader(sb, &ps1);
    CLEAR(sb); ref = ps1.ref;
    wined3d_stateblock_set_pixel_shader(sb, &ps1);
    assert(UNCHANGED(sb) == primary && ps1.ref == ref);
    wined3d_stateblock_set_pixel_shader(sb, NULL);
    assert(sb->changed.pixelShader && ps1.ref == ref - 1);

    /* Constants: compared by their bits, so -0.0 is a change from 0.0. */
    CLEAR(sb);
    assert(wined3d_stateblock_set_vs_consts_f(sb, 3, 3, f) == WINED3D_OK && sb->changed.vs_consts_f[0] == 0x38);
    CLEAR(sb);
    assert(wined3d_stateblock_set_vs_consts_f(sb, 3, 3, f) == WINED3D_OK && UNCHANGED(sb) == primary);
    assert(wined3d_stateblock_set_vs_consts_f(sb, 5, 1, &f[2]) == WINED3D_OK && UNCHANGED(sb) == primary);
    f[2].x = 0.0f;
    CLEAR(sb);
    assert(wined3d_stateblock_set_vs_consts_f(sb, 5, 1, &f[2]) == WINED3D_OK && sb->changed.vs_consts_f[0] == 0x20);
    assert(sb->stateblock_state.vs_consts_f[5].x == 0.0f && !signbit(sb->stateblock_state.vs_consts_f[5].x));
    CLEAR(sb);
    assert(wined3d_stateblock_set_vs_consts_f(sb, 255, 2, f) == WINED3DERR_INVALIDCALL);
    assert(wined3d_stateblock_set_vs_consts_f(sb, 0, 1, NULL) == WINED3DERR_INVALIDCALL);
    assert(wined3d_stateblock_set_vs_consts_f(sb, 257, 0, f) == WINED3DERR_INVALIDCALL && UNCHANGED(sb));
    assert(wined3d_stateblock_set_ps_consts_f(sb, 223, 1, f) == WINED3D_OK && sb->changed.ps_consts_f[6] == 0x80000000u);
    CLEAR(sb);
    assert(wined3d_stateblock_set_ps_consts_f(sb, 223, 1, f) == WINED3D_OK && UNCHANGED(sb) == primary);
    assert(wined3d_stateblock_set_ps_consts_f(sb, 223, 2, f) == WINED3DERR_INVALIDCALL);

    CLEAR(sb);
    wined3d_stateblock_set_vs_consts_i(sb, 15, 2, i);           /* clamped to the last one */
    assert(sb->changed.vertexShaderConstantsI == 0x8000);
    CLEAR(sb);
    wined3d_stateblock_set_vs_consts_i(sb, 15, 2, i);
    assert(UNCHANGED(sb) == primary);
    wined3d_stateblock_set_vs_consts_i(sb, 15, 1, &i[1]);
    assert(sb->changed.vertexShaderConstantsI == 0x8000);
    assert(wined3d_stateblock_set_vs_consts_i(sb, 16, 1, i) == WINED3DERR_INVALIDCALL);
    CLEAR(sb);
    wined3d_stateblock_set_ps_consts_i(sb, 0, 2, i);
    CLEAR(sb);
    wined3d_stateblock_set_ps_consts_i(sb, 0, 2, i);
    assert(UNCHANGED(sb) == primary);
    CLEAR(sb);
    wined3d_stateblock_set_vs_consts_b(sb, 1, 3, b);
    assert(sb->changed.vertexShaderConstantsB == 0xe);
    CLEAR(sb);
    wined3d_stateblock_set_vs_consts_b(sb, 1, 3, b);
    assert(UNCHANGED(sb) == primary);
    b[2] = 1;                                                   /* another TRUE: a change, as before */
    wined3d_stateblock_set_vs_consts_b(sb, 1, 3, b);
    assert(sb->changed.vertexShaderConstantsB == 0xe);
    CLEAR(sb);
    wined3d_stateblock_set_ps_consts_b(sb, 14, 3, b);
    assert(sb->changed.pixelShaderConstantsB == 0xc000);
    CLEAR(sb);
    wined3d_stateblock_set_ps_consts_b(sb, 14, 3, b);
    assert(UNCHANGED(sb) == primary);

    CLEAR(sb);
    wined3d_stateblock_set_vertex_declaration(sb, &d1);
    CLEAR(sb); ref = d1.ref;
    wined3d_stateblock_set_vertex_declaration(sb, &d1);
    assert(UNCHANGED(sb) == primary && d1.ref == ref);
    if (!primary) assert(sb->changed.vertexDecl && !sb->changed.texture_matrices);
    wined3d_stateblock_set_vertex_declaration(sb, &d2);
    assert(sb->changed.vertexDecl && sb->changed.texture_matrices && d1.ref == ref - 1);

    CLEAR(sb);
    wined3d_stateblock_set_scissor_rect(sb, &r);
    CLEAR(sb);
    wined3d_stateblock_set_scissor_rect(sb, &r);
    assert(UNCHANGED(sb) == primary);
    wined3d_stateblock_set_scissor_rect(sb, &r2);
    assert(sb->changed.scissorRect && sb->stateblock_state.scissor_rect.bottom == 5);

    CLEAR(sb);
    wined3d_stateblock_set_index_buffer(sb, &ib1, 101);
    CLEAR(sb); ref = ib1.ref;
    wined3d_stateblock_set_index_buffer(sb, &ib1, 101);
    assert(UNCHANGED(sb) == primary && ib1.ref == ref);
    wined3d_stateblock_set_index_buffer(sb, &ib1, 102);         /* another format is a change */
    assert(sb->changed.indices && sb->stateblock_state.index_format == 102 && ib1.ref == ref);
    wined3d_stateblock_set_index_buffer(sb, NULL, 0);
    CLEAR(sb);
    wined3d_stateblock_set_index_buffer(sb, NULL, 0);
    assert(UNCHANGED(sb) == primary && ib1.ref == ref - 1);

    CLEAR(sb);
    assert(wined3d_stateblock_set_clip_plane(sb, 2, f) == S_OK && sb->changed.clipplane == 4);
    CLEAR(sb);
    assert(wined3d_stateblock_set_clip_plane(sb, 2, f) == S_OK && UNCHANGED(sb) == primary);
    assert(wined3d_stateblock_set_clip_plane(sb, 2, &f[1]) == S_OK && sb->changed.clipplane == 4);
    assert(wined3d_stateblock_set_clip_plane(sb, 8, f) == WINED3DERR_INVALIDCALL);
}

int main(void)
{
    static struct wined3d_adapter adapter = {.d3d_info = {.limits = {256, 224, 8}, .full_ffp_varyings = 1}};
    static struct wined3d_device device = {&adapter};
    static struct wined3d_stateblock primary = {WINED3D_SBT_PRIMARY, &device};
    static struct wined3d_stateblock recorded = {WINED3D_SBT_RECORDED, &device};

    run(&primary, 1);
    run(&recorded, 0);
    return 0;
}
'''
run('wined3d primary stateblock: redundant shaders, constants, declaration, scissor, index buffer, clip planes',
    prefix + '#include <math.h>\n' + code + test)

# d3d9: the same value again returns before the wined3d lock, where nothing
# would change; recording, multithreaded devices, a stage's automatic mipmaps,
# a system memory index buffer and constants beyond the device's take it.
s = (root/'dlls/d3d9/device.c').read_text()
prefix = common + r'''
typedef unsigned int DWORD, UINT;
typedef int BOOL, HRESULT;
typedef struct { long left, top, right, bottom; } RECT;
#define D3D_OK 0
#define D3DERR_INVALIDCALL (-1)
#define D3DVERTEXTEXTURESAMPLER0 257
#define D3DVERTEXTEXTURESAMPLER3 260
#define WINED3D_VERTEX_SAMPLER_OFFSET 16
#define D3D9_MAX_TEXTURE_UNITS 20
#define D3D9_MAX_VERTEX_SHADER_CONSTANTF 256
#define D3DUSAGE_AUTOGENMIPMAP 0x400
#define WINED3DFMT_UNKNOWN 0
typedef struct { DWORD X, Y, Width, Height; float MinZ, MaxZ; } D3DVIEWPORT9;
struct wined3d_viewport { float x, y, width, height, min_z, max_z; };
struct wined3d_vec4 { float x, y, z, w; };
struct wined3d_shader { int id; };
struct wined3d_texture { int id; };
struct wined3d_buffer { int id; };
struct wined3d_vertex_declaration { int id; };
struct state
{
    struct wined3d_viewport viewport;
    RECT scissor_rect;
    struct wined3d_texture *textures[20];
    struct wined3d_shader *vs, *ps;
    struct wined3d_vertex_declaration *vertex_declaration;
    struct wined3d_buffer *index_buffer;
    int index_format;
    struct wined3d_vec4 vs_consts_f[256];
};
struct d3d9_device
{
    int multithreaded;
    struct state *recording, *stateblock_state, *update_state;
    DWORD auto_mipmaps;
    DWORD sysmem_vb : 16;
    DWORD sysmem_ib : 1;
    unsigned int vs_uniform_count;
};
struct d3d9_texture { struct wined3d_texture *wined3d_texture, *draw_texture; DWORD usage; };
struct d3d9_vertexshader { struct wined3d_shader *wined3d_shader; };
struct d3d9_pixelshader { struct wined3d_shader *wined3d_shader; };
struct d3d9_vertex_declaration { struct wined3d_vertex_declaration *wined3d_declaration; };
struct d3d9_indexbuffer { struct wined3d_buffer *wined3d_buffer; int format; bool sysmem; };
typedef struct d3d9_device IDirect3DDevice9Ex;
typedef struct d3d9_texture IDirect3DBaseTexture9;
typedef struct d3d9_vertexshader IDirect3DVertexShader9;
typedef struct d3d9_pixelshader IDirect3DPixelShader9;
typedef struct d3d9_vertex_declaration IDirect3DVertexDeclaration9;
typedef struct d3d9_indexbuffer IDirect3DIndexBuffer9;
#define impl_from_IDirect3DDevice9Ex(d) (d)
#define unsafe_impl_from_IDirect3DBaseTexture9(t) (t)
#define unsafe_impl_from_IDirect3DVertexShader9(s) (s)
#define unsafe_impl_from_IDirect3DPixelShader9(s) (s)
#define unsafe_impl_from_IDirect3DVertexDeclaration9(d) (d)
#define unsafe_impl_from_IDirect3DIndexBuffer9(b) (b)
static struct wined3d_texture *d3d9_texture_get_draw_texture(struct d3d9_texture *t)
{ return t->draw_texture ? t->draw_texture : t->wined3d_texture; }
static int locks, held;
static void wined3d_mutex_lock(void) { assert(!held); held = 1; locks++; }
static void wined3d_mutex_unlock(void) { assert(held); held = 0; }
static void wined3d_stateblock_set_viewport(struct state *s, const struct wined3d_viewport *v) { assert(held); s->viewport = *v; }
static void wined3d_stateblock_set_scissor_rect(struct state *s, const RECT *r) { assert(held); s->scissor_rect = *r; }
static void wined3d_stateblock_set_texture(struct state *s, unsigned int i, struct wined3d_texture *t)
{ assert(held); if (i < 20) s->textures[i] = t; }
static void wined3d_stateblock_set_vertex_shader(struct state *s, struct wined3d_shader *v) { assert(held); s->vs = v; }
static void wined3d_stateblock_set_pixel_shader(struct state *s, struct wined3d_shader *p) { assert(held); s->ps = p; }
static void wined3d_stateblock_set_vertex_declaration(struct state *s, struct wined3d_vertex_declaration *d)
{ assert(held); s->vertex_declaration = d; }
static void wined3d_stateblock_set_index_buffer(struct state *s, struct wined3d_buffer *b, int f)
{ assert(held); s->index_buffer = b; s->index_format = f; }
static HRESULT wined3d_stateblock_set_vs_consts_f(struct state *s, unsigned int start, unsigned int count,
        const struct wined3d_vec4 *c)
{ assert(held); if (!c || (unsigned long long)start + count > 255) return D3DERR_INVALIDCALL;
  memcpy(&s->vs_consts_f[start], c, count * sizeof(*c)); return D3D_OK; }
'''
names = ('SetViewport', 'SetScissorRect', 'SetTexture', 'SetVertexShader', 'SetPixelShader',
         'SetVertexDeclaration', 'SetIndices', 'SetVertexShaderConstantF')
code = definition(h, 'wined3d_bound_range') + ''.join(definition(s, 'd3d9_device_' + name) for name in names)
test = r'''
int main(void)
{
    static struct state primary, recorded;
    struct d3d9_device d = {0, NULL, &primary, &primary, .vs_uniform_count = 255};
    D3DVIEWPORT9 vp = {1, 2, 640, 480, 0.0f, 1.0f};
    RECT r = {0, 0, 640, 480};
    struct wined3d_texture wt, draw;
    struct d3d9_texture plain = {&wt}, managed = {&wt, &draw}, mipmapped = {&wt, NULL, D3DUSAGE_AUTOGENMIPMAP};
    struct wined3d_shader wvs, wps;
    struct d3d9_vertexshader vs = {&wvs};
    struct d3d9_pixelshader ps = {&wps};
    struct wined3d_vertex_declaration wdecl;
    struct d3d9_vertex_declaration decl = {&wdecl};
    struct wined3d_buffer wib;
    struct d3d9_indexbuffer ib = {&wib, 101, false}, sysmem_ib = {&wib, 101, true};
    float c[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    int expect;

    /* Each call once to set the value (locked), then again (not). */
    d3d9_device_SetViewport(&d, &vp);
    d3d9_device_SetScissorRect(&d, &r);
    d3d9_device_SetTexture(&d, 3, &plain);
    d3d9_device_SetTexture(&d, D3DVERTEXTEXTURESAMPLER0 + 1, &managed);
    d3d9_device_SetVertexShader(&d, &vs);
    d3d9_device_SetPixelShader(&d, &ps);
    d3d9_device_SetVertexDeclaration(&d, &decl);
    d3d9_device_SetIndices(&d, &ib);
    assert(d3d9_device_SetVertexShaderConstantF(&d, 10, c, 2) == D3D_OK);
    assert(locks == 9 && primary.textures[17] == &draw && primary.vs_consts_f[11].w == 8);
    for (int i = 0; i < 1000; i++)
    {
        d3d9_device_SetViewport(&d, &vp);
        d3d9_device_SetScissorRect(&d, &r);
        d3d9_device_SetTexture(&d, 3, &plain);
        d3d9_device_SetTexture(&d, D3DVERTEXTEXTURESAMPLER0 + 1, &managed);
        d3d9_device_SetTexture(&d, 5, NULL);
        d3d9_device_SetVertexShader(&d, &vs);
        d3d9_device_SetPixelShader(&d, &ps);
        d3d9_device_SetVertexDeclaration(&d, &decl);
        d3d9_device_SetIndices(&d, &ib);
        assert(d3d9_device_SetVertexShaderConstantF(&d, 10, c, 2) == D3D_OK);
        assert(d3d9_device_SetVertexShaderConstantF(&d, 11, c + 4, 1) == D3D_OK);
    }
    assert(locks == 9);

    /* Changes: the vertex sampler's texture is its draw texture, not the plain one. */
    expect = locks;
    vp.MaxZ = 0.5f; d3d9_device_SetViewport(&d, &vp); expect++;
    r.right = 320; d3d9_device_SetScissorRect(&d, &r); expect++;
    d3d9_device_SetTexture(&d, D3DVERTEXTEXTURESAMPLER0 + 1, &plain); expect++;
    d3d9_device_SetVertexShader(&d, NULL); expect++;
    d3d9_device_SetPixelShader(&d, NULL); expect++;
    d3d9_device_SetVertexDeclaration(&d, NULL); expect++;
    d3d9_device_SetIndices(&d, NULL); expect++;
    c[4] = -0.0f; d3d9_device_SetVertexShaderConstantF(&d, 10, c, 2); expect++;
    assert(locks == expect && primary.viewport.max_z == 0.5f && primary.scissor_rect.right == 320);
    assert(primary.textures[17] == &wt && !primary.vs && !primary.ps && !primary.vertex_declaration && !primary.index_buffer);
    d3d9_device_SetVertexShader(&d, NULL);
    d3d9_device_SetPixelShader(&d, NULL);
    d3d9_device_SetVertexDeclaration(&d, NULL);
    d3d9_device_SetIndices(&d, NULL);
    assert(locks == expect);

    /* The same texture, but a stage whose automatic mipmaps disagree with it. */
    d3d9_device_SetTexture(&d, 4, &mipmapped); expect++;
    d.auto_mipmaps = 0;
    d3d9_device_SetTexture(&d, 4, &mipmapped); expect++;
    d.auto_mipmaps = 1u << 4;
    d3d9_device_SetTexture(&d, 4, &mipmapped);
    d3d9_device_SetTexture(&d, 4, &plain); expect++;     /* same wined3d texture, without them */
    assert(locks == expect);

    /* The same buffer, but its system memory flag disagrees, or another format. */
    d3d9_device_SetIndices(&d, &ib); expect++;
    d.sysmem_ib = 1;
    d3d9_device_SetIndices(&d, &ib); expect++;
    assert(!d.sysmem_ib);
    d3d9_device_SetIndices(&d, &sysmem_ib); expect++;
    assert(d.sysmem_ib);
    d3d9_device_SetIndices(&d, &sysmem_ib);
    assert(locks == expect);
    d.sysmem_ib = 0;
    d3d9_device_SetIndices(&d, &sysmem_ib); expect++;
    ib.format = 102; d3d9_device_SetIndices(&d, &ib); expect++;
    assert(locks == expect && primary.index_format == 102);

    /* Constants beyond the device's go to wined3d, which refuses them. */
    assert(d3d9_device_SetVertexShaderConstantF(&d, 254, c, 2) == D3DERR_INVALIDCALL); expect++;
    assert(d3d9_device_SetVertexShaderConstantF(&d, 256, c, 1) == D3DERR_INVALIDCALL);
    assert(d3d9_device_SetVertexShaderConstantF(&d, 10, NULL, 0) == D3DERR_INVALIDCALL); expect++;
    assert(locks == expect);

    /* Recording and multithreaded devices always take the lock. */
    d.recording = d.update_state = &recorded;
    d3d9_device_SetViewport(&d, &vp);
    d3d9_device_SetScissorRect(&d, &r);
    d3d9_device_SetTexture(&d, 3, &plain);
    d3d9_device_SetVertexShader(&d, NULL);
    d3d9_device_SetPixelShader(&d, NULL);
    d3d9_device_SetVertexDeclaration(&d, NULL);
    d3d9_device_SetIndices(&d, &ib);
    d3d9_device_SetVertexShaderConstantF(&d, 10, c, 2);
    expect += 8;
    assert(locks == expect && recorded.viewport.max_z == 0.5f && recorded.index_buffer == &wib);
    d.recording = NULL; d.update_state = &primary; d.multithreaded = 1;
    d3d9_device_SetViewport(&d, &vp);
    d3d9_device_SetScissorRect(&d, &r);
    d3d9_device_SetTexture(&d, 3, &plain);
    d3d9_device_SetVertexShader(&d, NULL);
    d3d9_device_SetPixelShader(&d, NULL);
    d3d9_device_SetVertexDeclaration(&d, NULL);
    d3d9_device_SetIndices(&d, &ib);
    d3d9_device_SetVertexShaderConstantF(&d, 10, c, 2);
    expect += 8;
    assert(locks == expect && !held);
    return 0;
}
'''
run('D3D9 redundant viewport, scissor, textures, shaders, declaration, indices and constants skip the lock',
    prefix + code.replace('WINAPI ', '') + test)
