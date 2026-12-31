/*
 * journey360: replay a RSX_REPLAY_CAPTURE recording (deps/ps3recomp/libs/video/rsx_replay_capture.h) through the
 * register-file draw engine and ps3recomp's Vulkan backend, offscreen, writing the presented frames.
 *
 * The test host (ppc64 under qemu) has no renderer; console/platform/capture_linux64.c runs the engine there on a
 * backend that draws nothing and records what it is fed. This drives the same engine, decompilers and HLSL -> SPIR-V
 * translation (glslang-xenon with SPIRV-Tools' legalisation, as the console) with that recording on an x86-64 host's
 * Vulkan -- lavapipe in WSL: no GPU, no window -- so Journey's own frames can be looked at.
 *
 *   rsx_replay_vk <capture> <out dir> [every] [from]
 *
 * Frames: <out dir>/frame_<n>.ppm for every <every>th present (default 10) from present <from> on (default 0), and
 * the last one (frame_last.ppm).
 * PS3RECOMP_VK_XENOS=1 runs the backend in its Xenos mode (the console's HLSL rewrite). Read misses (reads of
 * guest bytes the capture did not record: outside RSX_REPLAY_FLIPS) are counted. Built by tools/xsdk/build_replay_vk.sh.
 * Derived from forever360's work/besweep/rsx_replay.c (its transcript backend).
 */
#include "rsx_draw_engine.h"
#include "rsx_replay_capture.h"
#include "rsx_vulkan_backend.h"
#include "rsx_tiling.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

u8* vm_base;
u32 ppu_vm_size;
u32 cellGcmResolveLocated(int local, u32 offset) { (void)local; (void)offset; return 0; }
u32 cellGcmResolveIO(u32 offset) { (void)offset; return 0; }
void cellGcm_replay_display_buffers_to_engine(void) {}
/* What the engine and the backend take from the rest of the runtime (cellGcmSys.c, rsx_commands.c, the platform): none
 * of it matters to a replay. */
#include "ps3emu/f360_tl.h"
f360_tl_state g_f360_tl;
volatile float g_f360_lim[16];
volatile int g_f360_ab_mode;
volatile double g_rsx_tpus;
u32 g_vm_wt_lo, g_vm_wt_hi;
void (*g_spu_put_pre_hook)(uint32_t ea, uint32_t size);
int f360_wt_init(u32* lo, u32* hi) { (void)lo; (void)hi; return -1; }
int f360_wt_protect(u32 ea, u32 bytes, int readonly) { (void)ea; (void)bytes; (void)readonly; return -1; }
int f360_wt_noaccess(void) { return 0; }
int f360_wt_release(u32 ea, u32 bytes) { (void)ea; (void)bytes; return -1; }   /* journey360: never asked here */
int f360_wt_recommit(u32 ea) { (void)ea; return -1; }
void gcm_words_report(unsigned flip) { (void)flip; }
void vm_write32(uint32_t a, uint32_t v) { (void)a; (void)v; }   /* labels: the capture's reads hold what the guest saw */
static rsx_backend* s_legacy_backend;
void rsx_set_backend(rsx_backend* backend) { s_legacy_backend = backend; }
rsx_backend* rsx_get_backend(void) { return s_legacy_backend; }

static const u8* s_file;
static size_t s_size, s_pos;
static u32 rd(void)
{
    if (s_pos + 4 > s_size) { s_pos = s_size + 1; return 0; }
    const u8* p = s_file + s_pos;
    s_pos += 4;
    return ((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | p[3];
}

typedef struct { const u8* p; u32 size; } content;
static content* s_content;
static u32 s_ncontent;

/* What each (location, offset) read last gave, applied before the method that read it runs. */
enum { MAPN = 1u << 22 };
typedef struct { u64 key; const u8* p; u32 size; } slot_t;
static slot_t* s_map;
static unsigned long long s_misses, s_hits, s_miss_on, s_hit_on;
static int s_mem_on;
static void map_put(u32 loc, u32 off, const u8* p, u32 size)
{
    const u64 key = ((u64)(loc + 1u) << 32) | off;
    u32 i = (u32)((key * 0x9E3779B97F4A7C15ull) >> 40) & (MAPN - 1u);
    while (s_map[i].key && s_map[i].key != key) i = (i + 1u) & (MAPN - 1u);
    s_map[i].key = key; s_map[i].p = p; s_map[i].size = size;
}
static const u8* reader(void* user, u32 loc, u32 off, u32 size)
{
    (void)user;
    const u64 key = ((u64)(loc + 1u) << 32) | off;
    u32 i = (u32)((key * 0x9E3779B97F4A7C15ull) >> 40) & (MAPN - 1u);
    while (s_map[i].key && s_map[i].key != key) i = (i + 1u) & (MAPN - 1u);
    static int rlog = -1; static unsigned rlogs;   /* J360_REPLAY_READLOG=1: the first 200 reads of 4 KB or more */
    if (rlog < 0) { const char* e = getenv("J360_REPLAY_READLOG"); rlog = e ? atoi(e) : 0; }
    if (rlog == 2 && size < 4096 && rlogs < 400 && s_map[i].key && s_map[i].p && s_map[i].size >= size) {
        rlogs++;   /* J360_REPLAY_READLOG=2: the first 400 small reads, as big-endian words */
        fprintf(stderr, "[read] loc %u off 0x%08X size %u:", loc, off, size);
        for (u32 k = 0; k + 4 <= size && k < 64; k += 4) {
            const u8* q = s_map[i].p + k;
            const u32 w = (u32)q[0] << 24 | (u32)q[1] << 16 | (u32)q[2] << 8 | q[3];
            float f; memcpy(&f, &w, 4);
            fprintf(stderr, " %08X(%g)", w, f);
        }
        fprintf(stderr, "\n");
    }
    if (rlog == 1 && size >= 4096 && rlogs < 200) {
        rlogs++;
        const int hit = s_map[i].key && s_map[i].p && s_map[i].size >= size;
        unsigned long long sum = 0;
        if (hit) for (u32 k = 0; k < size; k++) sum += s_map[i].p[k];
        fprintf(stderr, "[read] loc %u off 0x%08X size %u: %s (have %u), byte sum %llu\n", loc, off, size,
                hit ? "hit" : "MISS", s_map[i].key ? s_map[i].size : 0u, sum);
    }
    if (!s_map[i].key || !s_map[i].p || s_map[i].size < size) { s_misses++; if (s_mem_on) s_miss_on++; return NULL; }
    s_hits++;
    if (s_mem_on) s_hit_on++;
    return s_map[i].p;
}

static int is_read(u32 tag) { return tag == RPL_READ || tag == RPL_CONTENT; }
static int other_thread(u32 tag) { return tag == RPL_TILE || tag == RPL_DISPLAY || tag == RPL_NOTEFLIP; }

static void do_other(u32 tag, const u32* a)
{
    if (tag == RPL_TILE) rsx_tiling_set(a[0], a[1], a[2], a[3], a[4], a[5]);
    else if (tag == RPL_DISPLAY) rsx_draw_engine_set_display_buffer(a[0], a[1], a[2], a[3], a[4], a[5]);
    else if (tag == RPL_NOTEFLIP) rsx_draw_engine_note_flip(a[0]);
}
static int nargs(u32 tag)
{
    switch (tag) {
    case RPL_INIT: case RPL_METHOD: return 2;
    case RPL_DISPLAY: case RPL_TILE: return 6;
    case RPL_PRESENTB: case RPL_NOTEFLIP: return 1;
    case RPL_GREAD: case RPL_GWROTE: return 5;
    case RPL_READ: return 4;
    default: return 0;
    }
}

static u32 next(u32* a)
{
    if (s_pos >= s_size) return 0;
    const u32 tag = rd();
    if (tag == RPL_CONTENT) {
        const u32 id = rd(), size = rd();
        if (id >= s_ncontent) {
            u32 n = s_ncontent ? s_ncontent : 1024;
            while (n <= id) n *= 2;
            s_content = (content*)realloc(s_content, n * sizeof *s_content);
            memset(s_content + s_ncontent, 0, (n - s_ncontent) * sizeof *s_content);
            s_ncontent = n;
        }
        s_content[id].p = s_file + s_pos;
        s_content[id].size = size;
        s_pos += (size + 3u) & ~3u;
        return tag;
    }
    for (int i = 0; i < nargs(tag); i++) a[i] = rd();
    return tag;
}

static void apply_read(const u32* a)
{
    const u32 id = a[3];
    if (id == 0xFFFFFFFFu || id >= s_ncontent || !s_content[id].p) { map_put(a[0], a[1], NULL, 0); return; }
    map_put(a[0], a[1], s_content[id].p, s_content[id].size);
}

/* J360_REPLAY_SKIPTO=<present>: up to there the draws and clears are left out (the registers, programs and transfers
 * are not), so a replay reaches a late frame in seconds; targets then fill over the frames after it. */
static u32 s_skipto, s_skip_keep;   /* J360_REPLAY_KEEPSMALL=<width>: draws into targets narrower than that are kept (what is drawn once) */
static u32 s_skip_clip = 0xFFFFu;
static int skipped(u32 m)
{
    m &= 0x1FFCu;
    if (s_skip_clip < s_skip_keep) return 0;
    return m == 0x1808u || m == 0x1810u || m == 0x1814u || m == 0x1818u || m == 0x1824u || m == 0x1D94u;
}
#ifdef J360_REPLAY_COST
/* J360_REPLAY_COST=<first>-<last>: the presents xenon_cost.c costs (image 1), on this thread */
volatile unsigned char j360_job_mark[256];
static u32 s_cost_a, s_cost_b;
#endif
static char s_out[512];
static unsigned s_every = 10, s_from, s_presents;

/* The backend writes each present to PS3RECOMP_VK_DUMP (one path, overwritten): kept as frame_<n>.ppm when wanted. */
static void after_present(void)
{
    char dump[600], keep[600];
    snprintf(dump, sizeof dump, "%s/present.ppm", s_out);
    s_presents++;
#ifdef J360_REPLAY_COST
    if (s_presents > s_cost_a && s_presents <= s_cost_b + 1u) j360_job_mark[255] = 1;
#ifdef J360_MEMSTAT
    { extern int j360_memstat_on; extern void j360_memstat_print(int frames);
      j360_memstat_on = s_presents >= s_cost_a && s_presents <= s_cost_b;
      if (s_presents == s_cost_b + 1u) j360_memstat_print((int)(s_cost_b - s_cost_a + 1u)); }
#endif
    if (s_presents >= s_cost_a && s_presents <= s_cost_b) j360_job_mark[1] = 1;
#endif
    { static long stop = -2;   /* J360_REPLAY_STOP=<present>: end there */
      if (stop == -2) { const char* e = getenv("J360_REPLAY_STOP"); stop = e ? atol(e) : 0; }
      if (stop > 0 && s_presents > (u32)stop) { fprintf(stderr, "[replay] stopped at present %u\n", s_presents - 1); exit(0); } }
    if (s_presents >= s_from && s_presents % s_every == 0) {
        snprintf(keep, sizeof keep, "%s/frame_%05u.ppm", s_out, s_presents);
        FILE* in = fopen(dump, "rb");
        FILE* out = in ? fopen(keep, "wb") : NULL;
        if (in && out) {
            char buf[1 << 16];
            size_t n;
            while ((n = fread(buf, 1, sizeof buf, in)) > 0) fwrite(buf, 1, n, out);
        }
        if (in) fclose(in);
        if (out) fclose(out);
        /* J360_REPLAY_SURFACES=<offset>:<pitch>:<w>:<h>,...: those render targets (local memory) too, each shown
         * through display buffer 7 (one the game never sets): frame_<n>_<offset>.ppm. */
        const char* sl = getenv("J360_REPLAY_SURFACES");
        while (sl && *sl) {
            unsigned off = 0, pitch = 0, w = 0, h = 0;
            if (sscanf(sl, "%x:%u:%u:%u", &off, &pitch, &w, &h) == 4) {
                rsx_draw_engine_set_display_buffer(7, 0, off, pitch, w, h);
                rsx_draw_engine_present_buffer(7);
                rsx_vulkan_backend_present_finish();
                snprintf(keep, sizeof keep, "%s/frame_%05u_%08X.ppm", s_out, s_presents, off);
                rename(dump, keep);
            }
            sl = strchr(sl, ',');
            if (sl) sl++;
        }
        u32 drawn = 0;
        const char* skip = "";
        const u32 calls = rsx_vulkan_backend_draw_stats(&drawn, &skip);
        fprintf(stderr, "[replay] present %u: %u draws reached the backend, %u drawn (last skip: %s); reads %llu "
                "served, %llu missed\n", s_presents, calls, drawn, skip ? skip : "-", s_hits, s_misses);
    }
}

int main(int argc, char** argv)
{
    if (argc < 3) { fprintf(stderr, "usage: %s <capture> <out dir> [every]\n", argv[0]); return 2; }
    const int fd = open(argv[1], O_RDONLY);
    struct stat st;
    if (fd < 0 || fstat(fd, &st) != 0) { perror(argv[1]); return 1; }
    s_size = (size_t)st.st_size;
    /* writable, privately: the engine writes into guest memory it read (depth through guest memory, eng_zdepth_to_guest) */
    s_file = (const u8*)mmap(NULL, s_size, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 0);
    if (s_file == MAP_FAILED) { perror("mmap"); return 1; }
    if (s_size < 12 || memcmp(s_file, "F360RPLY", 8)) { fprintf(stderr, "not a capture\n"); return 1; }
    s_pos = 8;
    (void)rd();
    snprintf(s_out, sizeof s_out, "%s", argv[2]);
    mkdir(s_out, 0755);
    if (argc > 3 && atoi(argv[3]) > 0) s_every = (unsigned)atoi(argv[3]);
    if (argc > 4) s_from = (unsigned)atoi(argv[4]);
    {   char every[16];   /* the backend writes only the presents kept (and the last, below) */
        snprintf(every, sizeof every, "%u", getenv("J360_REPLAY_SURFACES") ? 1u : s_every);   /* the extra presents too */
        setenv("PS3RECOMP_VK_DUMP_EVERY", every, 0); }
    {   char dump[600];
        snprintf(dump, sizeof dump, "%s/present.ppm", s_out);
        setenv("PS3RECOMP_VK_DUMP", dump, 1); }
    setenv("PS3RECOMP_VK_GUEST_PROGRAMS", "1", 0);
    { const char* e = getenv("J360_REPLAY_SKIPTO"); s_skipto = e ? (u32)atoi(e) : 0u; }
    { const char* e = getenv("J360_REPLAY_KEEPSMALL"); s_skip_keep = e ? (u32)atoi(e) : 0u; }
#ifdef J360_REPLAY_COST
    { const char* e = getenv("J360_REPLAY_COST"); if (e) sscanf(e, "%u-%u", &s_cost_a, &s_cost_b); }
#endif
    setenv("J360_GPU_COPIES", "1", 0);   /* as console/rehost/f360_defaults.h sets it */
    s_map = (slot_t*)calloc(MAPN, sizeof *s_map);
    rsx_draw_engine_set_guest_memory(reader, NULL);
    { extern void rsx_draw_engine_static_guest(int on); const char* e = getenv("J360_GEO"); if (!e || *e != '0') rsx_draw_engine_static_guest(1); }

    u32 a[8];
    unsigned long long methods = 0;
    int ready = 0;
    u32 tag = next(a);
    while (tag) {
        if (is_read(tag)) { if (tag == RPL_READ) apply_read(a); tag = next(a); continue; }
        /* tiles and display buffers apply at once, the engine up or not (they come before INIT is run) */
        if (other_thread(tag)) { do_other(tag, a); tag = next(a); continue; }
        if (tag == RPL_MEMON || tag == RPL_MEMOFF) { s_mem_on = tag == RPL_MEMON; tag = next(a); continue; }
        u32 cur = tag, ca[8];
        memcpy(ca, a, sizeof ca);
        tag = next(a);
        while (tag && (is_read(tag) || other_thread(tag))) {
            if (tag == RPL_READ) apply_read(a);
            else if (other_thread(tag)) do_other(tag, a);
            tag = next(a);
        }
        switch (cur) {
        case RPL_INIT:
            if (rsx_vulkan_backend_init(ca[0], ca[1], "journey360 replay") != 0) {
                fprintf(stderr, "Vulkan backend init failed\n");
                return 1;
            }
            ready = 1;
            break;
        case RPL_METHOD: if ((ca[0] & 0x1FFCu) == 0x200u) s_skip_clip = ca[1] >> 16; if (ready && !(s_presents < s_skipto && skipped(ca[0]))) { rsx_draw_engine_method(ca[0], ca[1]); methods++; } break;
        case RPL_FLUSH: if (ready) rsx_draw_engine_flush(); break;
        case RPL_PRESENT: if (ready) {
            { static long rc = -2;   /* J360_REPLAY_REDCLEAR=<present>: the bound target cleared red before it (a test) */
              if (rc == -2) { const char* e = getenv("J360_REPLAY_REDCLEAR"); rc = e ? atol(e) : 0; }
              if (rc > 0 && s_presents + 1u == (u32)rc) {
                  rsx_draw_engine_method(0x1D90, 0xFFFF0000u); rsx_draw_engine_method(0x1D94, 0xF0u);
                  fprintf(stderr, "[replay] red clear before present %u\n", s_presents + 1u); } } rsx_vulkan_backend_present(); rsx_vulkan_backend_present_finish(); after_present(); } break;
        case RPL_PRESENTB:
            if (ready) { rsx_draw_engine_present_buffer(ca[0]); rsx_vulkan_backend_present_finish(); after_present(); }
            break;
        case RPL_GREAD:
            /* J360_GPU_COPIES (on, as on the console): a read paired with a write into main memory is a transfer the
             * engine may keep on the GPU (rsx_draw_engine_gpu_copy); then neither runs. */
            if (ready && tag == RPL_GWROTE && a[0] == RSX_LOCATION_MAIN &&
                rsx_draw_engine_gpu_copy(ca[0], ca[1], ca[2], ca[3], ca[4], a[0], a[1], a[2], a[3], a[4])) {
                tag = next(a);
                break;
            }
            if (ready) rsx_draw_engine_guest_read(ca[0], ca[1], ca[2], ca[3], ca[4]);
            break;
        case RPL_GWROTE: if (ready) rsx_draw_engine_guest_wrote(ca[0], ca[1], ca[2], ca[3], ca[4]); break;
        default: fprintf(stderr, "unknown record %08X at %zu\n", cur, s_pos); return 1;
        }
    }
    if (s_pos > s_size) fprintf(stderr, "capture ends mid-record\n");
    {   char dump[600], last[600];
        snprintf(dump, sizeof dump, "%s/present.ppm", s_out);
        snprintf(last, sizeof last, "%s/frame_last.ppm", s_out);
        rename(dump, last); }
    fprintf(stderr, "[replay] %llu methods, %u presents, reads %llu served, %llu missed (with guest bytes on: %llu served, "
            "%llu missed), %u contents\n", methods, s_presents, s_hits, s_misses, s_hit_on, s_miss_on, s_ncontent);
    rsx_vulkan_backend_shutdown();
    return 0;
}
