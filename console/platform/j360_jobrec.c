/* journey360 (round 10): SPURS jobs recorded on the test host and run again alone.
 *
 * The eighth console boot drew its title at ~8 s a frame, all of it SPU jobs. To measure and speed them up without the
 * game around them, J360_JOB_REC=<file>:<from flip>:<jobs an image>[:<every nth>] keeps, for that many jobs of each
 * image, every 128-byte line the job read (as it was) and wrote (as it left it). J360_JOB_REPLAY=<file> then runs the
 * recorded jobs one after another on the main thread before the game starts, compares what each writes with the
 * recording, and leaves. J360_JOB_IMG=<id>[,<id>...]: those images only; J360_JOB_N=<n>: each job n times.
 * J360_JOB_REC_FLIPS=<flip>[,<flip>...]: every job of those flips instead, whole frames in the order they ended.
 * tools/jobcost/xenon_cost.c (a qemu plugin) counts the replay's cost; it finds each job by the stores to j360_job_mark.
 * J360_JOB_CENSUS=<from flip>:<flips>: counts, for every job of those flips, whether one with the same inputs at the same
 * addresses ran up to 8 flips earlier, and what of its inputs and outputs changed since the last one of the same shape.
 * The test host only. Recordings are game data: they stay in work/. */
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct { uint32_t ea; uint32_t n_in, n_out; uint8_t in_mask[16], out_mask[16], in[128], out[128]; } jr_line;
typedef struct { uint32_t magic, image, job_ea, desc_size, ea_bin, size_bin, spu, lines, flip, pad[3]; } jr_head;
enum { JR_MAGIC = 0x4A524543, JR_HASH = 8192 };   /* 8192 lines: 1 MB touched, four times the local store */
typedef struct { jr_head h; jr_line* line; uint16_t* hash; int full; } jr_rec;

extern volatile int g_spu_dma_census;
void (*g_j360_job_touch)(int put, uint32_t ea, uint32_t size);
int g_j360_jobrec;                                    /* spurs_job.c calls begin/end while it is set */
volatile unsigned char j360_job_mark[256];            /* [image] at a replayed job's start, [255] at its end */
static __thread jr_rec* t_rec;
static FILE* s_f;
static unsigned s_from, s_per, s_every = 1, s_seen[256], s_kept[256];
static const char* s_flips;                           /* J360_JOB_REC_FLIPS */
static int jr_flip_wanted(unsigned flip)
{
    const char* e = s_flips;
    for (char* t; *e; e = *t ? t + 1 : t) if ((unsigned)strtoul(e, &t, 10) == flip) return 1;
    return 0;
}
/* The native jobs (console/native/) hand each other things in forms of their own and do no DMA to record: they stand back
 * from 4 flips before a recorded one, and run the rest of the way there. */
extern volatile int g_spu_native_hold;
static void jr_hold(unsigned flip)
{
    int near = !s_flips;
    for (unsigned k = 0; k <= 4 && !near; k++) near = jr_flip_wanted(flip + k);
    if (g_spu_native_hold != near) g_spu_native_hold = near;
}
static pthread_mutex_t s_mu = PTHREAD_MUTEX_INITIALIZER;
extern unsigned rsx_draw_engine_frames(void) __attribute__((weak));
extern unsigned long long rh_flips(void) __attribute__((weak));

static jr_line* jr_find(jr_rec* r, uint32_t ea)
{
    uint32_t k = ((ea >> 7) * 2654435761u) >> 18 & (JR_HASH * 2 - 1);
    for (;; k = (k + 1) & (JR_HASH * 2 - 1)) {
        if (!r->hash[k]) {
            if (r->h.lines >= JR_HASH - 1) { r->full = 1; return NULL; }
            jr_line* l = &r->line[r->h.lines++];
            memset(l, 0, sizeof *l);
            l->ea = ea;
            r->hash[k] = (uint16_t)r->h.lines;
            return l;
        }
        if (r->line[r->hash[k] - 1].ea == ea) return &r->line[r->hash[k] - 1];
    }
}
static void jr_touch(int put, uint32_t ea, uint32_t size)
{
    jr_rec* const r = t_rec;
    if (!r) return;
    for (uint32_t a = ea; a < ea + size; ) {
        const uint32_t base = a & ~127u, end = base + 128u < ea + size ? base + 128u : ea + size;
        jr_line* const l = jr_find(r, base);
        if (!l) return;
        for (; a < end; a++) {
            const uint32_t o = a & 127u, b = 0x80u >> (o & 7u);
            if (put == 1 || put == 3) { if (!(l->out_mask[o >> 3] & b)) { l->out_mask[o >> 3] |= b; l->n_out++; } }
            if (put != 1 && !(l->in_mask[o >> 3] & b) && !(l->out_mask[o >> 3] & b)) {
                l->in_mask[o >> 3] |= b; l->n_in++;
                l->in[o] = *(const uint8_t*)(uintptr_t)a;
            }
        }
    }
}
/* ---- the census of repeated work (J360_JOB_CENSUS) ---- */
typedef struct { uint64_t shape; unsigned flip; int image; jr_rec* r; } jc_prev;
typedef struct { uint64_t n, same, shape, lines, chg, chg_desc, out, out_chg, out_same, wr, atomic; unsigned noted; } jc_sum;
enum { JC_N = 1 << 15 };
static int s_census;
static unsigned s_cfrom, s_cn, s_clast;
static jc_prev s_prev[JC_N];
static struct { uint64_t k; unsigned flip; } s_seenk[1 << 17];
static jc_sum s_cs[256];
static uint64_t jc_mix(uint64_t h, uint64_t v) { h ^= v; h *= 0x9E3779B97F4A7C15ull; return h ^ (h >> 29); }
static uint64_t jc_line(const jr_line* l, int data)
{
    uint64_t h = jc_mix(0x1234567, l->ea), v[2];
    memcpy(v, l->in_mask, 16); h = jc_mix(jc_mix(h, v[0]), v[1]);
    if (data) for (int i = 0; i < 128; i += 8) { uint64_t w; memcpy(&w, l->in + i, 8); h = jc_mix(h, w); }
    return h;
}
static int jc_desc(const jr_rec* r, uint32_t ea) { return ea + 128u > r->h.job_ea && ea < r->h.job_ea + (r->h.desc_size ? r->h.desc_size : 256u); }
static void jc_print(void)
{
    fprintf(stderr, "[census] flips %u-%u: per image: jobs, the same inputs seen before, the same shape before; of those: lines read, "
            "lines changed (the descriptor's), bytes written, bytes changed, jobs with the same output\n", s_cfrom, s_clast);
    for (int i = 0; i < 256; i++) if (s_cs[i].n) {
        const jc_sum* c = &s_cs[i];
        const double q = c->shape ? (double)c->shape : 1.0;
        fprintf(stderr, "[census] img %d: %llu jobs, %llu same, %llu shape: %.1f lines, %.1f changed (%.1f desc), %.0f bytes out, "
                "%.0f changed, %llu same out\n", i, (unsigned long long)c->n, (unsigned long long)c->same, (unsigned long long)c->shape,
                c->lines / q, c->chg / q, c->chg_desc / q, c->out / q, c->out_chg / q, (unsigned long long)c->out_same);
    }
    fflush(stderr);
}
static void jc_end(jr_rec* r)
{
    const int im = (int)r->h.image;
    uint64_t k = jc_mix(1, (uint64_t)im), sh = k;
    for (uint32_t i = 0; i < r->h.lines; i++) if (r->line[i].n_in) {
        const jr_line* l = &r->line[i];
        if (jc_desc(r, l->ea)) {          /* the descriptor moves along its list: its contents count, not its address */
            jr_line t = *l; t.ea = l->ea - (r->h.job_ea & ~127u); memset(t.in_mask, 0, 16);
            for (uint32_t o = 0; o < 128u; o++) { const uint32_t a = l->ea + o; if (a < r->h.job_ea || a >= r->h.job_ea + r->h.desc_size) t.in[o] = 0; }
            k += jc_line(&t, 1);
        } else { k += jc_line(l, 1); sh += jc_line(l, 0); }
    }
    pthread_mutex_lock(&s_mu);
    jc_sum* const c = &s_cs[im];
    c->n++;
    const uint32_t ks = (uint32_t)(k >> 40) & ((1u << 17) - 1u);
    const int same = s_seenk[ks].k == k && r->h.flip - s_seenk[ks].flip <= 8u;
    s_seenk[ks].k = k; s_seenk[ks].flip = r->h.flip;
    c->same += same;
    uint32_t ps = (uint32_t)(sh >> 40) & (JC_N - 1u);
    while (s_prev[ps].r && (s_prev[ps].shape != sh || s_prev[ps].image != im)) ps = (ps + 1u) & (JC_N - 1u);
    jc_prev* const p = &s_prev[ps];
    if (p->r) {
        uint32_t chg = 0, cd = 0, lines = 0, out = 0, oc = 0;
        for (uint32_t i = 0; i < r->h.lines; i++) {
            const jr_line* const a = &r->line[i];
            const jr_line* b = NULL;
            const int d = jc_desc(r, a->ea);
            const uint32_t want = d ? a->ea - r->h.job_ea + p->r->h.job_ea : a->ea;
            for (uint32_t j = i < p->r->h.lines ? i : 0, n = 0; n < p->r->h.lines; n++, j = j + 1 < p->r->h.lines ? j + 1 : 0)
                if (p->r->line[j].ea == want) { b = &p->r->line[j]; break; }
            if (a->n_in) {
                lines++;
                if (!b || memcmp(a->in, b->in, 128)) {
                    chg++; cd += d;
                    if (c->noted < 24 && !d && b) {
                        uint32_t o = 0; while (a->in[o] == b->in[o]) o++;
                        o &= ~3u;
                        fprintf(stderr, "[census]   img %d job %08X flip %u after %u: read %08X+%02X: %08X was %08X (%g was %g)\n", im, r->h.job_ea,
                                r->h.flip, p->flip, a->ea, o, *(const uint32_t*)(a->in + o), *(const uint32_t*)(b->in + o),
                                (double)*(const float*)(a->in + o), (double)*(const float*)(b->in + o));
                        c->noted++;
                    }
                }
            }
            if (a->n_out) for (uint32_t o = 0; o < 128u; o++) if (a->out_mask[o >> 3] & (0x80u >> (o & 7u))) {
                out++; oc += !b || a->out[o] != b->out[o];
            }
        }
        c->shape++; c->lines += lines; c->chg += chg; c->chg_desc += cd; c->out += out; c->out_chg += oc; c->out_same += !oc;
        free(p->r->line); free(p->r->hash); free(p->r);
    }
    r->line = realloc(r->line, sizeof(jr_line) * (r->h.lines ? r->h.lines : 1u));
    p->shape = sh; p->image = im; p->flip = r->h.flip; p->r = r;
    if (r->h.flip != s_clast) { s_clast = r->h.flip; if ((s_clast - s_cfrom) % 4u == 3u) jc_print(); }
    pthread_mutex_unlock(&s_mu);
}

void j360_jobrec_begin(int image, uint32_t job_ea, uint32_t desc, uint32_t ea_bin, uint32_t size_bin, uint32_t spu)
{
    const unsigned flip = rh_flips ? (unsigned)rh_flips() : rsx_draw_engine_frames ? rsx_draw_engine_frames() : 0;
    if (!s_census) jr_hold(flip);
    if (flip < s_from || image < 0 || image > 254) return;
    if (s_census && flip >= s_cfrom + s_cn) return;
    if (s_flips && !jr_flip_wanted(flip)) return;
    pthread_mutex_lock(&s_mu);
    const int take = s_census || s_flips || (s_kept[image] < s_per && s_seen[image]++ % s_every == 0);
    if (take) s_kept[image]++;
    pthread_mutex_unlock(&s_mu);
    if (!take) return;
    jr_rec* const r = calloc(1, sizeof *r);
    r->line = malloc(sizeof(jr_line) * JR_HASH);
    r->hash = calloc(JR_HASH * 2, sizeof *r->hash);
    r->h = (jr_head){ JR_MAGIC, (uint32_t)image, job_ea, desc, ea_bin, size_bin, spu, 0, flip, { 0 } };
    t_rec = r;
    jr_touch(0, job_ea, desc ? desc : 256u);
    jr_touch(0, ea_bin, size_bin);
}
void j360_jobrec_end(void)
{
    jr_rec* const r = t_rec;
    if (!r) return;
    t_rec = NULL;
    for (uint32_t i = 0; i < r->h.lines; i++)
        if (r->line[i].n_out) memcpy(r->line[i].out, (const void*)(uintptr_t)r->line[i].ea, 128);
    if (s_census) { if (!r->full) jc_end(r); else { free(r->line); free(r->hash); free(r); } return; }
    pthread_mutex_lock(&s_mu);
    if (!r->full) {
        fwrite(&r->h, sizeof r->h, 1, s_f);
        fwrite(r->line, sizeof(jr_line), r->h.lines, s_f);
        fflush(s_f);
    }
    if (!s_flips || r->full) fprintf(stderr, "[jobrec] img=%u job 0x%08X at flip %u: %u lines%s\n", r->h.image, r->h.job_ea, r->h.flip, r->h.lines,
            r->full ? ", too many: not kept" : "");
    pthread_mutex_unlock(&s_mu);
    free(r->line); free(r->hash); free(r);
}

static int jr_wanted(int image)
{
    const char* e = getenv("J360_JOB_IMG");
    if (!e || !*e) return 1;
    for (char* t; *e; e = *t ? t + 1 : t) if ((int)strtol(e, &t, 0) == image) return 1;
    return 0;
}
static uint32_t rd32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
/* J360_JOB_PATCH=1: the loose sand's grids (0x3D00 bytes: a list entry's, or a pair in the user data) and their smoothed
 * form get a made-up swell before the job runs: the recordings have them at rest (the fluid itself: a flow and pushes). J360_JOB_SAVE=<file>: what each job
 * wrote, kept; J360_JOB_REF=<file>: compared with that instead of the recording (the lifted code's, then the native).
 * J360_JOB_DUMP=<file>:<image>:<offset>:<bytes>: after each job of that image, the memory at the address in its
 * descriptor's word at that offset (with J360_JOB_DUMP_AT=<offset>: at the address in that memory's word there). */
static float jr_wave(int x, int z) { return sinf(0.13f * (float)x + 0.3f) * cosf(0.21f * (float)z + 0.05f * (float)x); }
static void jr_swell(uint8_t* g)
{
    const float scale = ((const float*)g)[3];
    for (int z = 0; z < 88; z++) for (int x = 0; x < 88; x++) {
        uint8_t* const c = g + 32 + (z * 88 + x) * 2;
        if (scale == 2.0f) { const int v = 32768 + (int)(9000.0f * jr_wave(x, z)); c[0] = (uint8_t)(v >> 8); c[1] = (uint8_t)v; }
        else { c[0] = (uint8_t)(int8_t)(120.0f * jr_wave(z, x)); c[1] = (uint8_t)(int8_t)(-110.0f * jr_wave(x + 9, z)); }
    }
}
static void jr_patch(const jr_head* h)
{
    uint32_t* const w = (uint32_t*)(uintptr_t)h->job_ea;
    for (uint32_t i = 12; i + 1 < h->desc_size / 4u; i++) if (w[i] == 0x3D00u) jr_swell((uint8_t*)(uintptr_t)w[i + 1]);
    if (h->image == 44u) {   /* the player a step on, over moving sand */
        uint32_t* const c = (uint32_t*)(uintptr_t)w[15];
        ((float*)c)[2] -= 0.11f; ((float*)c)[3] += 0.06f;
        for (int i = 0; i < 2; i++) { jr_swell((uint8_t*)(uintptr_t)c[263 + i]); jr_swell((uint8_t*)(uintptr_t)c[266 + i]); }
    }
    if (h->image == 30u) {   /* a flow under way, the player two cells on, three pushes */
        uint32_t* const q = (uint32_t*)(uintptr_t)(w[13] + 16u);
        float *const f = (float*)q, *const u = (float*)(uintptr_t)q[12], *const d = (float*)(uintptr_t)q[13];
        const int still = getenv("J360_JOB_PATCH")[0] == '2';   /* 2: the pushes alone */
        for (int z = 1; z < 87; z++) for (int x = 1; x < 87; x++) {
            const int at = z * 88 + x;
            u[2 * at] = still ? 0.0f : 0.011f * jr_wave(x, z); u[2 * at + 1] = still ? 0.0f : 0.009f * jr_wave(z + 5, x); d[at] = still ? 0.0f : 0.05f + 0.05f * jr_wave(2 * x, z);
        }
        if (!still) { f[3] -= 2.2f * f[5]; f[4] += 1.1f * f[5]; }
        if (q[14]) for (uint32_t i = 0; i < 3; i++) {
            uint32_t* const e = (uint32_t*)(uintptr_t)(q[14] + 16u * i);
            ((float*)e)[0] = f[1] + 0.4f * (float)i - 0.3f; ((float*)e)[1] = f[2] + 0.25f * (float)i;
            e[2] = (uint32_t)(0.35f * 512.0f) << 16 | (uint32_t)(uint16_t)(int16_t)(2500 - 1800 * (int)i); e[3] = (uint32_t)(uint16_t)(int16_t)(900 * (int)i - 1200) << 16 | 700u;
            q[15] = i + 1u;
        }
    }
    if (h->image == 7u) {
        extern int g_nj_compat;
        const char* const m = getenv("J360_NATIVE");
        const int plain = m && atoi(m) == 1;
        for (int r = 0; r < 3; r++) {
            float* const o = (float*)(uintptr_t)((const uint32_t*)(uintptr_t)w[15])[16 * r + 12];
            for (int z = 0; z < 88; z++) for (int x = 0; x < 88; x++) {
                const float a = jr_wave(x + r, z - 1), b = jr_wave(x + r, z), c = jr_wave(x + r, z + 1), d = jr_wave(x + r, z + 2);
                float* const q = o + (z * 88 + x) * 4;
                if (plain) { o[z * 88 + x] = b; continue; }
                q[0] = (d - a) / 6.0f + 0.5f * (b - c); q[1] = 0.5f * (a + c) - b; q[2] = 0.5f * (c - a); q[3] = (a + c) / 6.0f + b * (2.0f / 3.0f);
            }
        }
    }
}

static int jr_replay(const char* path)
{
    extern int spu_workload_dispatch_job(const uint8_t*, uint32_t, uint32_t, uint32_t);
    extern void spurs_job_set_spu_num(uint32_t);
    FILE* const f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "[jobrep] no %s\n", path); return 1; }
    const char* en = getenv("J360_JOB_N");
    const int reps = en ? atoi(en) : 1, dump = getenv("J360_JOB_DIFF") ? atoi(getenv("J360_JOB_DIFF")) : 0;
    jr_line* const line = malloc(sizeof(jr_line) * JR_HASH);
    jr_head h;
    unsigned jobs = 0, exact = 0;
    const int patch = getenv("J360_JOB_PATCH") != NULL;
    char dpath[256] = "";
    unsigned dimg = 0, doff = 0, dn = 0;
    FILE* const dumpf = getenv("J360_JOB_DUMP") && sscanf(getenv("J360_JOB_DUMP"), "%255[^:]:%u:%i:%i", dpath, &dimg, (int*)&doff, (int*)&dn) == 4 ? fopen(dpath, "wb") : NULL;
    FILE* const save = getenv("J360_JOB_SAVE") ? fopen(getenv("J360_JOB_SAVE"), "wb") : NULL;
    FILE* const ref = getenv("J360_JOB_REF") ? fopen(getenv("J360_JOB_REF"), "rb") : NULL;
    while (fread(&h, sizeof h, 1, f) == 1 && h.magic == JR_MAGIC && h.lines <= JR_HASH) {
        if (fread(line, sizeof(jr_line), h.lines, f) != h.lines) break;
        if (!jr_wanted((int)h.image)) continue;
        struct timespec a, b;
        double best = 1e9;
        static uint8_t warm[256];   /* an image's first job runs once unmarked: start-up work (settings read, first log lines) */
        for (int k = warm[h.image & 255u] ? 0 : -1; k < reps; k++) {
            warm[h.image & 255u] = 1;
            for (uint32_t i = 0; i < h.lines; i++) {
                uint8_t* const m = (uint8_t*)(uintptr_t)line[i].ea;
                for (uint32_t o = 0; o < 128u; o++) {
                    const uint32_t bit = 0x80u >> (o & 7u);
                    if (line[i].in_mask[o >> 3] & bit) m[o] = line[i].in[o];
                    else if (line[i].out_mask[o >> 3] & bit) m[o] = 0;
                }
            }
            if (patch) jr_patch(&h);
            spurs_job_set_spu_num(h.spu);
            clock_gettime(CLOCK_MONOTONIC, &a);
            if (k >= 0) j360_job_mark[h.image & 255u] = 1;
            spu_workload_dispatch_job((const uint8_t*)(uintptr_t)h.ea_bin, h.size_bin, h.job_ea, h.desc_size);
            j360_job_mark[255] = 1;
            clock_gettime(CLOCK_MONOTONIC, &b);
            const double ms = (double)(b.tv_sec - a.tv_sec) * 1e3 + (double)(b.tv_nsec - a.tv_nsec) * 1e-6;
            if (ms < best) best = ms;
        }
        if (dumpf && h.image == dimg) {
            uint32_t at = rd32((const uint8_t*)(uintptr_t)(h.job_ea + doff));
            if (getenv("J360_JOB_DUMP_AT")) at = rd32((const uint8_t*)(uintptr_t)(at + (uint32_t)strtoul(getenv("J360_JOB_DUMP_AT"), NULL, 0)));
            fwrite((const void*)(uintptr_t)at, dn, 1, dumpf);
        }
        uint32_t wrote = 0, diff = 0, words = 0;
        double worst = 0;
        for (uint32_t i = 0; i < h.lines; i++) {
            if (save) fwrite((const void*)(uintptr_t)line[i].ea, 128, 1, save);
            if (ref && fread(line[i].out, 128, 1, ref) != 1) { fprintf(stderr, "[jobrep] the reference ends early\n"); return 1; }
        }
        for (uint32_t i = 0; i < h.lines; i++) {
            const uint8_t* const m = (const uint8_t*)(uintptr_t)line[i].ea;
            for (uint32_t o = 0; o < 128u; o += 4u) {
                if (((line[i].out_mask[o >> 3] >> (4u - (o & 4u))) & 15u) != 15u) {
                    for (uint32_t q = o; q < o + 4u; q++)
                        if (line[i].out_mask[q >> 3] & (0x80u >> (q & 7u))) { wrote++; diff += m[q] != line[i].out[q]; }
                    continue;
                }
                wrote += 4;
                const uint32_t x = rd32(m + o), y = rd32(line[i].out + o);
                if (x == y) continue;
                diff += 4; words++;
                float p, q; memcpy(&p, &x, 4); memcpy(&q, &y, 4);
                const double d = fabs((double)p - (double)q);
                const int fl = fabsf(q) > 1e-30f && fabsf(q) < 1e30f && isfinite(p);
                if (fl && d > worst) worst = d;
                if ((int)words <= dump) fprintf(stderr, "[jobrep]   0x%08X: %08X (%g), recorded %08X (%g)\n", line[i].ea + o, x, p, y, q);
            }
        }
        jobs++; exact += !diff;
        fprintf(stderr, "[jobrep] img=%u job 0x%08X flip %u spu %u: %.3f ms, wrote %u bytes, %u differ (%u words, largest "
                "float difference %g)\n", h.image, h.job_ea, h.flip, h.spu, best, wrote, diff, words, worst);
    }
    fclose(f);
    if (save) fclose(save);
    if (dumpf) fclose(dumpf);
    fprintf(stderr, "[jobrep] %u jobs, %u the same to the byte\n", jobs, exact);
    return 0;
}

/* rehost_main.c, once the game's image is loaded and the runtime hooks are in. 1: replayed, leave. */
int j360_jobrec_init(void)
{
    const char* e = getenv("J360_JOB_REPLAY");
    if (e && *e) { jr_replay(e); return 1; }
    e = getenv("J360_JOB_CENSUS");
    const char* const rec = getenv("J360_JOB_REC");
    if ((e && *e) || (rec && *rec)) g_spu_native_hold = 1;   /* what a job reads and writes is seen in its DMA: lifted code only */
    if (e && *e) {
        s_census = 1; s_from = s_cfrom = s_clast = (unsigned)atoi(e);
        s_cn = strchr(e, ':') ? (unsigned)atoi(strchr(e, ':') + 1) : 12u;
        g_j360_job_touch = jr_touch; g_spu_dma_census = -2; g_j360_jobrec = 1;
        fprintf(stderr, "[census] %u flips from %u\n", s_cn, s_cfrom);
        return 0;
    }
    e = rec;
    if (!e || !*e) return 0;
    char path[512];
    snprintf(path, sizeof path, "%s", e);
    char* c = strchr(path, ':');
    if (c) { *c = 0; s_from = (unsigned)atoi(++c); c = strchr(c, ':'); }
    s_per = c ? (unsigned)atoi(c + 1) : 3u;
    if (c && (c = strchr(c + 1, ':'))) s_every = (unsigned)atoi(c + 1);
    if (!s_every) s_every = 1;
    s_flips = getenv("J360_JOB_REC_FLIPS");
    if (s_flips && !*s_flips) s_flips = NULL;
    s_f = fopen(path, "wb");
    if (!s_f) { fprintf(stderr, "[jobrec] can't write %s\n", path); return 0; }
    g_j360_job_touch = jr_touch;
    g_spu_dma_census = -2;                            /* the transfer hooks on, spu_channels.c */
    g_j360_jobrec = 1;
    fprintf(stderr, "[jobrec] %s: %u jobs an image from flip %u, one in %u\n", path, s_per, s_from, s_every);
    return 0;
}
