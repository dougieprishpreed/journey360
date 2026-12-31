/* journey360: the test host's draw engine for a capture (RSX_REPLAY_CAPTURE=<file>, libs/video/rsx_replay_capture.h).
 *
 * The ppc64 test host has no renderer: the FIFO walker runs and nothing draws. With RSX_REPLAY_CAPTURE set, this
 * registers a backend that draws nothing (every call answers with a fresh handle; readbacks give zeros, as an
 * unrendered surface would), so the register-file draw engine runs as it does on the console and the capture
 * records what it is fed -- its methods, flips and, inside RSX_REPLAY_FLIPS (default "0-600"), the guest bytes it
 * reads. tools/rsx_replay_vk.c replays that through the Vulkan backend on an x86-64 host (lavapipe in WSL) and writes
 * each presented frame: Journey's own frames, through the same decompilers and engine the console runs. */
#include "rsx_draw_engine.h"

#include <stdlib.h>
#include <string.h>

static u32 s_next = 1;
static u32 nh(void) { return s_next++; }

static int c_init(void* u, u32 w, u32 h) { (void)u; (void)w; (void)h; return 0; }
static void c_shutdown(void* u) { (void)u; }
static void c_submit(void* u, u32 r) { (void)u; (void)r; }
static u32 c_tex_create(void* u, rsx_be_format f, u32 w, u32 h, u32 mips, u32 faces, u32 remap, u32 rf)
{ (void)u; (void)f; (void)w; (void)h; (void)mips; (void)faces; (void)remap; (void)rf; return nh(); }
static void c_tex_upload(void* u, u32 t, u32 face, u32 mip, u32 w, u32 h, const void* src, u32 row, u32 rows)
{ (void)u; (void)t; (void)face; (void)mip; (void)w; (void)h; (void)src; (void)row; (void)rows; }
static void c_release(void* u, u32 t) { (void)u; (void)t; }
static u32 c_ct_create(void* u, rsx_be_format f, u32 w, u32 h, const void* seed, u32 srow)
{ (void)u; (void)f; (void)w; (void)h; (void)seed; (void)srow; return nh(); }
static void c_ct_write(void* u, u32 s, u32 x, u32 y, u32 w, u32 h, const void* rows, u32 rb)
{ (void)u; (void)s; (void)x; (void)y; (void)w; (void)h; (void)rows; (void)rb; }
static u32 c_surface_view(void* u, u32 s, u32 remap, u32 rf) { (void)u; (void)s; (void)remap; (void)rf; return nh(); }
static u32 c_dt_create(void* u, u32 w, u32 h) { (void)u; (void)w; (void)h; return nh(); }
static u32 c_dsnap(void* u, u32 d, u32 w, u32 h) { (void)u; (void)d; (void)w; (void)h; return nh(); }
static u32 c_csnap(void* u, u32 s) { (void)u; (void)s; return nh(); }
/* As the console's backend: a depth target taken as colour on the GPU (a texture read of a zeta, the depth copies
 * J360_GPU_COPIES keeps on the GPU), so a capture takes the console's paths. */
static u32 c_dcolor(void* u, u32 d, u32 w, u32 h, u32 f) { (void)u; (void)d; (void)w; (void)h; (void)f; return nh(); }
static u32 c_pipe_create(void* u, const char* vs, const char* ps, const rsx_be_render_state* rs,
                         const rsx_vertex_layout_plan* lay, u32 stride, rsx_be_format rt, u32 rtn)
{ (void)u; (void)vs; (void)ps; (void)rs; (void)lay; (void)stride; (void)rt; (void)rtn; return nh(); }
static void c_bind_targets(void* u, const u32* s, u32 n, u32 d) { (void)u; (void)s; (void)n; (void)d; }
static void c_bind_pipe(void* u, u32 p) { (void)u; (void)p; }
static void c_consts(void* u, const void* d, u32 n) { (void)u; (void)d; (void)n; }
static void c_textures(void* u, const u32* t, const rsx_be_sampler_desc* s, u32 m) { (void)u; (void)t; (void)s; (void)m; }
static void c_viewport(void* u, float x, float y, float w, float h) { (void)u; (void)x; (void)y; (void)w; (void)h; }
static void c_scissor(void* u, u32 x, u32 y, u32 w, u32 h) { (void)u; (void)x; (void)y; (void)w; (void)h; }
static void c_stencil(void* u, u32 r) { (void)u; (void)r; }
static void c_dbounds(void* u, float a, float b) { (void)u; (void)a; (void)b; }
static void c_draw(void* u, rsx_topology top, const void* v, u32 vc, u32 stride, const u32* idx, u32 ic)
{ (void)u; (void)top; (void)v; (void)vc; (void)stride; (void)idx; (void)ic; }
static void c_clear_color(void* u, u32 s, const float c[4]) { (void)u; (void)s; (void)c; }
static void c_clear_ds(void* u, u32 d, u32 fl, float z, u8 st) { (void)u; (void)d; (void)fl; (void)z; (void)st; }
/* journey360 (sixth console boot): the engine's report every J360_CAPTURE_REPORT flips (default 100; the Vulkan backend
 * makes it every 600), for the test host's write tracking and texture release (J360_WT_TEST) */
static void c_present(void* u, u32 s)
{
    (void)u; (void)s;
    static unsigned n, every;
    if (!every) { const char* e = getenv("J360_CAPTURE_REPORT"); every = e && atoi(e) > 0 ? (unsigned)atoi(e) : 100u; }
    if (++n % every == 0) { extern void rsx_draw_engine_time_report(unsigned flip); rsx_draw_engine_time_report(n); }
}
static void c_readback(void* u, u32 s, u32 x, u32 y, u32 w, u32 h, void* out, u32 pitch)
{ (void)u; (void)s; (void)x; (void)y; for (u32 r = 0; r < h; r++) memset((u8*)out + (size_t)r * pitch, 0, (size_t)w * 4u); }
static int c_dreadback(void* u, u32 d, u32 x, u32 y, u32 w, u32 h, float* out, u32 pitch)
{ (void)u; (void)d; (void)x; (void)y; for (u32 r = 0; r < h; r++) memset((u8*)out + (size_t)r * pitch, 0, (size_t)w * 4u); return 0; }

/* The Vulkan backend's members (rsx_vulkan_backend.c s_vk_engine_backend) less its Xenos-only native paths, which
 * the replay's backend (PC mode) does not take either: the engine reads guest memory the same way in both. */
/* journey360 (round 12): the console's draw path as far as the renderer's memory: native vertices, the geometry store
 * (rsx_geo_store.h) in memory of its own, textures from guest memory. J360_NODRAW=1 starts the engine so without a
 * capture: a full run then tries the store against the game's own writes (J360_GEO_CHECK=1 compares every use). */
static volatile u32 s_sum;
static u8* c_geo_block(void* u, u32* bytes)
{
    static u8* m;
    (void)u;
    if (!m) m = (u8*)calloc(1, 8u << 20);
    *bytes = m ? 8u << 20 : 0u;
    return m;
}
static int c_native_ok(void* u, u32 p, rsx_topology t, const rsx_be_vlayout* l) { (void)u; (void)p; (void)t; (void)l; return 1; }
static int c_draw_native(void* u, rsx_topology t, const rsx_be_vlayout* l, const rsx_be_vstream* st, u32 vc, const u32* idx, u32 ic)
{
    (void)u; (void)t; (void)vc; (void)idx; (void)ic;
    u32 s = 0;
    for (u32 k = 0; k < l->nstreams; k++) if (st[k].data && st[k].bytes) s += st[k].data[0] + st[k].data[st[k].bytes - 1u];
    s_sum += s;
    return 1;
}
static u32 c_vs_block(void* u, u32 p, const void* src, u32 sb, void* dst, u32 cap)
{ (void)u; (void)p; const u32 n = sb < cap ? sb : cap; memcpy(dst, src, n); return n; }
static void c_bind_vs_block(void* u, const void* b, u32 n) { (void)u; (void)b; (void)n; }
static void c_tex_guest(void* u, u32 t, u32 f, u32 m, u32 w, u32 h, const u8* src, const void* tl)
{ (void)u; (void)t; (void)f; (void)m; (void)tl; if (w && h) s_sum += src[0]; }
static void c_csnap_into(void* u, u32 s, u32 d) { (void)u; (void)s; (void)d; }

static const rsx_draw_backend s_capture_be = {
    .init = c_init, .shutdown = c_shutdown, .submit_and_wait = c_submit,
    .texture_create = c_tex_create, .texture_upload = c_tex_upload, .texture_release = c_release,
    .color_target_create = c_ct_create, .color_target_release = c_release, .surface_view = c_surface_view,
    .depth_target_create = c_dt_create, .depth_target_release = c_release, .depth_snapshot = c_dsnap,
    .color_snapshot = c_csnap, .depth_as_color = c_dcolor, .pipeline_create = c_pipe_create, .pipeline_release = c_release,
    .bind_targets = c_bind_targets, .bind_pipeline = c_bind_pipe, .bind_vs_constants = c_consts,
    .bind_ps_constants = c_consts, .bind_textures = c_textures, .bind_vertex_textures = c_textures,
    .set_viewport = c_viewport, .set_scissor = c_scissor, .set_stencil_ref = c_stencil, .set_depth_bounds = c_dbounds,
    .draw = c_draw, .index16 = 1, .clear_color = c_clear_color, .clear_depth_stencil = c_clear_ds,
    .present = c_present, .readback = c_readback, .depth_readback = c_dreadback, .color_target_write = c_ct_write,
    .texture_upload_ordered = 1,
    .draw_native = c_draw_native, .native_ok = c_native_ok, .vs_block = c_vs_block, .bind_vs_block = c_bind_vs_block,
    .geo_block = c_geo_block, .texture_upload_guest = c_tex_guest, .color_snapshot_into = c_csnap_into,
};

/* 1 when RSX_REPLAY_CAPTURE is set and the engine started (rehost_main.c's frame clock then presents each flip). */
int j360_capture_start(void)
{
    const char* path = getenv("RSX_REPLAY_CAPTURE");
    const char* const nodraw = getenv("J360_NODRAW");
    const int all = nodraw && *nodraw == '1';
    if (!all && (!path || !*path)) return 0;
    static rsx_draw_backend be;
    be = s_capture_be;
    if (!all) {   /* a capture reads every draw's bytes, as the replay will want them */
        be.draw_native = NULL; be.native_ok = NULL; be.vs_block = NULL; be.bind_vs_block = NULL;
        be.geo_block = NULL; be.texture_upload_guest = NULL; be.color_snapshot_into = NULL;
    }
    rsx_draw_engine_set_backend(all ? rsx_be_thread_wrap(&be) : &be);
    rsx_draw_engine_set_default(1);
    return rsx_draw_engine_enabled() && rsx_draw_engine_init(1280, 720) == 0;
}
