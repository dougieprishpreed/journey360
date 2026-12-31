/* journey360 (round 12): FluidSim, the loose sand's motion (j360_native.h; the grids: j360_native_fluid.c). A fluid on
 * 88 x 88 cells that follow the player: a speed and a height each. What moves through the sand pushes it (a list of round
 * bumps); eddies are kept up, the speeds made free of divergence, moved along themselves, and the heights along them.
 *
 * The original solves each of its equations with 30 passes on the whole grid whether anything moves or not. Here a grid
 * at rest that nothing pushes is left at rest, the pressure takes fewer passes of a quicker kind, the heights' slight
 * spreading the few it needs, and the cells are in two sets as on a chess board, so that each pass works on whole
 * vectors. The state is kept as three grids of floats (g_nj_compat: the original's pairs of speeds, converted). */
#include "j360_native.h"

enum { N = 88, NV = 22, GR = N * 4, GRID = N * N, C = 12, CR = C * 16 };   /* a colour's row: 44 cells in 12 vectors */
#define PRESSURE_PASSES 16
static const float k_over = 1.82f;

typedef struct {   /* the job's parameters, from byte 16 of its input */
    float dt, x, z, xb, zb, cell, flow, eddy, visc, drag, sink;
    uint32_t dust, ea_u, ea_d, ea_push, n_push, ea_speed, ea_height, frame;
    float y;
    uint32_t flags;
} sim_t;

static const vb k_even = { 0,1,2,3, 8,9,10,11, 16,17,18,19, 24,25,26,27 }, k_odd = { 4,5,6,7, 12,13,14,15, 20,21,22,23, 28,29,30,31 };
static const vu k_first = { ~0u, 0, 0, 0 }, k_last = { 0, 0, 0, ~0u }, k_sign = { 1u << 31, 1u << 31, 1u << 31, 1u << 31 };
NJ vf vabs(vf v) { return (vf)vec_andc((vu)v, k_sign); }
NJ vf vneg(vf v) { return (vf)vec_xor((vu)v, k_sign); }
NJ float mean2(float a, float b) { return 0.5f * (a + b); }

/* grids that are at rest, by their state's address */
static struct { uint32_t ea; volatile uint32_t heights; volatile int rest; } s_sim[8];
int nj_fluid_rests(uint32_t heights)   /* the grid of heights a level shows is at rest */
{
    for (int i = 0; i < 8; i++) if (s_sim[i].ea && s_sim[i].heights == heights) return s_sim[i].rest;
    return 0;
}
static int sim_slot(uint32_t ea)
{
    for (int i = 0; i < 8; i++) if (s_sim[i].ea == ea) return i;
    for (int i = 0; i < 8; i++) if (__sync_bool_compare_and_swap(&s_sim[i].ea, 0u, ea)) return i;
    return -1;
}

/* 2^v, v in [-126, 0] */
NJ vf vexp2(vf v)
{
    const vf i = vec_floor(v), f = vec_sub(v, i);
    const vf p = vma(vma(vma(vma((vf)vec_splats(0x3C5D162Bu), f, (vf)vec_splats(0x3D554A78u)), f, (vf)vec_splats(0x3E7732F0u)), f, (vf)vec_splats(0x3F3169AAu)), f, vone());
    return (vf)vec_add((vi)p, vec_sl(vec_cts(i, 0), vec_splats(23u)));
}

/* the grid's edge: heights as next to it; speeds along the wall as next to it, into it the reverse */
static void edge(float* restrict g, int negrow, int negcol)
{
    for (int e = 0; e < 2; e++) {
        const float* const a = g + (e ? 86 : 1) * N; float* const b = g + (e ? 87 : 0) * N;
        const vu s = negrow ? k_sign : vec_splat_u32(0);
        for (int i = 0; i < NV; i++) vst((vf)vec_xor((vu)vld(a + 4 * i), s), b + 4 * i);
    }
    if (negcol) for (float* r = g + N; r < g + 87 * N; r += N) { r[0] = -r[1]; r[87] = -r[86]; }
    else        for (float* r = g + N; r < g + 87 * N; r += N) { r[0] = r[1]; r[87] = r[86]; }
    float* const l = g + 87 * N;
    g[0] = mean2(g[1], g[N]); g[87] = mean2(g[86], g[N + 87]); l[0] = mean2(l[1], l[-N]); l[87] = mean2(l[86], l[87 - N]);
}

/* one colour's cells from the other's: me = keep me + k (rhs + the four round it). side 0: the row's cells lie before the
 * other colour's (x = 2i), its first is the edge; 1: after (x = 2i + 1), its last is */
NJ void pass_row(uint8_t* restrict me, const uint8_t* restrict o, const uint8_t* restrict rhs, vf keep, vf k_, const int side)
{
    vf c[C + 1], last = vzero();
    for (int i = 0; i < C; i += 4) K4(c[i + k] = vldx(o, 16 * (i + k)));
    c[C] = vzero();
    for (int i = 0; i < C; i += 4) {
        vf a[4], b[4], s[4];
        K4(s[k] = side ? vsl4(c[i + k], c[i + k + 1]) : vsr4(i + k ? c[i + k - 1] : last, c[i + k]));
        K4(a[k] = vec_add(vldx(o, 16 * (i + k) - CR), vldx(o, 16 * (i + k) + CR))); K4(b[k] = vec_add(c[i + k], s[k]));
        K4(a[k] = vec_add(a[k], vldx(rhs, 16 * (i + k)))); K4(s[k] = vmul(vldx(me, 16 * (i + k)), keep)); K4(a[k] = vec_add(a[k], b[k]));
        K4(a[k] = vma(a[k], k_, s[k]));
        if (!side && !i) a[0] = vsel(a[0], c[0], k_first);
        if (side && i == 8) a[2] = vsel(a[2], c[10], k_last);
        K4(vstx(a[k], 16 * (i + k), me));
    }
}
static void solve(float* q[2], float* rhs[2], int passes, float over, float share)
{
    const nj_f4 p = { { 1.0f - over, over * share } };
    const vf keep = vsplt(p.v, 0), k_ = vsplt(p.v, 1);
    uint8_t* const m[2] = { (uint8_t*)q[0], (uint8_t*)q[1] };
    for (int n = 0; n < passes; n++) {
        for (int c = 0; c < 2; c++) for (int y = 1; y < 87; y++) {
            const uint8_t* const r = (const uint8_t*)rhs[c] + y * CR;
            if ((y + c) & 1) pass_row(m[c] + y * CR, m[c ^ 1] + y * CR, r, keep, k_, 1);
            else             pass_row(m[c] + y * CR, m[c ^ 1] + y * CR, r, keep, k_, 0);
        }
        for (int c = 0; c < 2; c++) for (int i = 0; i < C; i++) {   /* the first and last rows as next to them */
            vstx(vldx(m[c ^ 1], CR + 16 * i), 16 * i, m[c]); vstx(vldx(m[c ^ 1], 86 * CR + 16 * i), 87 * CR + 16 * i, m[c]);
        }
    }
}
NJ void split(vf a, vf b, int y, int i, float* q[2])   /* 8 cells of row y from cell 8i on */
{
    const vf e = vec_perm(a, b, k_even), o = vec_perm(a, b, k_odd);
    vstx(y & 1 ? o : e, y * CR + 16 * i, q[0]); vstx(y & 1 ? e : o, y * CR + 16 * i, q[1]);
}
NJ void join(float* q[2], int y, int i, vf* a, vf* b)
{
    const vf r = vldx(q[0], y * CR + 16 * i), s = vldx(q[1], y * CR + 16 * i), e = y & 1 ? s : r, o = y & 1 ? r : s;
    *a = vec_mergeh(e, o); *b = vec_mergel(e, o);
}

typedef struct { float q0[N * 48] NJ_ALIGN, q1[N * 48] NJ_ALIGN, r0[N * 48] NJ_ALIGN, r1[N * 48] NJ_ALIGN, t0[GRID] NJ_ALIGN, t1[GRID] NJ_ALIGN; } work_t;

/* the speeds without their divergence: less the slope of q, which is 43 times the original's pressure */
static void project(float* restrict ux, float* restrict uz, work_t* w)
{
    float* q[2] = { w->q0, w->q1 }; float* r[2] = { w->r0, w->r1 };
    nj_zero((uint8_t*)w->q0, sizeof w->q0 + sizeof w->q1);
    const vf mq = (vf)vec_splats(0xBE800000u);
    for (int y = 1; y < 87; y++) {
        const uint8_t* const a = (const uint8_t*)(ux + y * N); const uint8_t* const b = (const uint8_t*)(uz + y * N);
        vf p = vzero(), c = vldx(a, 0);
        for (int i = 0; i < NV; i += 2) {
            const vf n = vldx(a, 16 * i + 16), m = i + 2 < NV ? vldx(a, 16 * i + 32) : vzero();
            vf d[2] = { vec_sub(vsl4(c, n), vsr4(p, c)), vec_sub(vsl4(n, m), vsr4(c, n)) }, e[2];
            K2(e[k] = vec_sub(vldx(b, 16 * (i + k) + GR), vldx(b, 16 * (i + k) - GR))); K2(d[k] = vmul(vec_add(d[k], e[k]), mq));
            split(d[0], d[1], y, i >> 1, r);
            p = n; c = m;
        }
        vstx(vzero(), y * CR + 176, r[0]); vstx(vzero(), y * CR + 176, r[1]);
    }
    solve(q, r, PRESSURE_PASSES, k_over, 0.25f);
    float* const g = w->t0;
    for (int y = 0; y < N; y++) for (int i = 0; i < NV; i += 2) { vf a, b; join(q, y, i >> 1, &a, &b); vst(a, g + y * N + 4 * i); vst(b, g + y * N + 4 * i + 4); }
    for (int y = 1; y < 87; y++) {
        const uint8_t* const s = (const uint8_t*)(g + y * N); uint8_t* const a = (uint8_t*)(ux + y * N); uint8_t* const b = (uint8_t*)(uz + y * N);
        vf p = vzero(), c = vldx(s, 0);
        for (int i = 0; i < NV; i += 2) {
            const vf n = vldx(s, 16 * i + 16), m = i + 2 < NV ? vldx(s, 16 * i + 32) : vzero();
            vf d[2] = { vec_sub(vsl4(c, n), vsr4(p, c)), vec_sub(vsl4(n, m), vsr4(c, n)) }, e[2];
            K2(e[k] = vec_sub(vldx(s, 16 * (i + k) + GR), vldx(s, 16 * (i + k) - GR)));
            K2(vstx(vec_sub(vldx(a, 16 * (i + k)), d[k]), 16 * (i + k), a)); K2(vstx(vec_sub(vldx(b, 16 * (i + k)), e[k]), 16 * (i + k), b));
            p = n; c = m;
        }
    }
    edge(ux, 0, 1); edge(uz, 1, 0);
}

/* where each cell of a row came from: the offset of the four cells about it, and how far between them */
NJ void trace(const float* ux, const float* uz, int y, vf step, int32_t* restrict ofs, vf* restrict fx, vf* restrict fz)
{
    const nj_f4 p = { { 0.5f, 86.5f, (float)y, 4.0f } };
    const vf lo = vsplt(p.v, 0), hi = vsplt(p.v, 1), z = vsplt(p.v, 2), four = vsplt(p.v, 3);
    const vu two = vec_splat_u32(2), three = vec_splat_u32(3), s4 = vec_splat_u32(4), six = vec_splat_u32(6);
    vf x4 = (vf){ 0.0f, 1.0f, 2.0f, 3.0f };
    for (int i = 0; i < NV; i += 2) {
        vf x[2], v[2]; vi a[2], b[2];
        x[0] = x4; x[1] = vec_add(x4, four); x4 = vec_add(x[1], four);
        K2(x[k] = vnms(vld(ux + y * N + 4 * (i + k)), step, x[k])); K2(v[k] = vnms(vld(uz + y * N + 4 * (i + k)), step, z));
        K2(x[k] = vec_max(x[k], lo)); K2(v[k] = vec_max(v[k], lo)); K2(x[k] = vec_min(x[k], hi)); K2(v[k] = vec_min(v[k], hi));
        K2(a[k] = vec_cts(x[k], 0)); K2(b[k] = vec_cts(v[k], 0));
        K2(fx[i + k] = vec_sub(x[k], vec_ctf(a[k], 0))); K2(fz[i + k] = vec_sub(v[k], vec_ctf(b[k], 0)));
        K2(a[k] = vec_add(a[k], vec_add(vec_add(vec_sl(b[k], six), vec_sl(b[k], s4)), vec_sl(b[k], three))));   /* + 88 b */
        K2(vec_st(vec_sl(a[k], two), 0, ofs + 4 * (i + k)));
    }
}
NJ void fetch(const float* g, const int32_t* restrict ofs, float s[4][N])
{
    for (int i = 0; i < N; i++) {
        const uint32_t* const p = (const uint32_t*)((const uint8_t*)g + ofs[i]);
        const uint32_t a = p[0], b = p[1], c = p[N], d = p[N + 1];
        ((uint32_t*)s[0])[i] = a; ((uint32_t*)s[1])[i] = b; ((uint32_t*)s[2])[i] = c; ((uint32_t*)s[3])[i] = d;
    }
}
NJ void blend(float s[4][N], const vf* fx, const vf* fz, vf less, float* restrict out)
{
    for (int i = 0; i < NV; i += 2) {
        vf a[2], b[2];
        K2(a[k] = vlerp(vld(s[0] + 4 * (i + k)), vld(s[1] + 4 * (i + k)), fx[i + k])); K2(b[k] = vlerp(vld(s[2] + 4 * (i + k)), vld(s[3] + 4 * (i + k)), fx[i + k]));
        K2(vst(vec_sub(vlerp(a[k], b[k], fz[i + k]), less), out + 4 * (i + k)));
    }
}

/* the state moved by whole cells as the player moves: the cells that come in are as the nearest that was there */
static void scroll(float* g, float* t, int sx, int sz)
{
    memcpy(t, g, GRID * 4);
    for (int y = 1; y < 87; y++) {
        const int m = y + sz < 1 ? 1 : y + sz > 87 ? 87 : y + sz;
        const uint32_t* const a = (const uint32_t*)t + m * N; uint32_t* const o = (uint32_t*)g + y * N;
        for (int x = 1; x < 87; x++) o[x] = a[x + sx < 1 ? 1 : x + sx > 87 ? 87 : x + sx];
    }
}
NJ float flr(float v) { const nj_f4 a = { { v } }; union { vf v; float f[4]; } b; b.v = vec_floor(a.v); return b.f[0]; }

/* a bump's weight in each cell from lo to hi along one side, 0 round them */
static void bell(float at, float rr, int lo, int hi, float* out)
{
    const nj_f4 p = { { at, -5.770780f / rr, (float)lo - 0.5f, (float)hi + 0.5f } }, q = { { -120.0f, 4.0f } };
    vf x = (vf){ 0.0f, 1.0f, 2.0f, 3.0f };
    for (int i = 0; i < NV; i++, x = vec_add(x, vsplt(q.v, 1))) {
        const vf d = vec_sub(x, vsplt(p.v, 0)), e = vexp2(vec_max(vmul(vmul(d, d), vsplt(p.v, 1)), vsplt(q.v, 0)));
        vst((vf)vec_and((vu)e, vec_and((vu)vec_cmpgt(x, vsplt(p.v, 2)), (vu)vec_cmpgt(vsplt(p.v, 3), x))), out + 4 * i);
    }
}
typedef struct { float x, z, r, vx, vz, h; int x0, x1, z0, z1; } push_t;
static int push_read(const sim_t* s, int n, float ox, float oz, push_t* o)
{
    const int16_t* const e = (const int16_t*)(uintptr_t)s->ea_push + 8 * n;
    const float inv = 1.0f / s->cell, k = s->dt * 30.0f * (16.0f / 32768.0f);
    o->x = (((const float*)e)[0] - ox) * inv; o->z = (((const float*)e)[1] - oz) * inv;
    o->r = (float)(uint16_t)e[4] * inv * (1.0f / 512.0f);
    if (o->r > 127.998f) o->r = 127.998f;
    o->vx = (float)e[5] * k; o->vz = (float)e[6] * k; o->h = (float)e[7] * k;
    const float a = o->x - o->r, b = o->z - o->r, c = o->x + o->r + 0.5f, d = o->z + o->r + 0.5f;
    if (!(o->r > 0.0f) || !(c >= 2.0f) || !(d >= 2.0f) || !(a < 86.0f) || !(b < 86.0f)) return 0;
    o->x0 = a < 2.0f ? 2 : (int)a; o->z0 = b < 2.0f ? 2 : (int)b; o->x1 = c > 85.0f ? 85 : (int)c; o->z1 = d > 85.0f ? 85 : (int)d;
    return 1;
}
static void push_add(const push_t* p, const float* wx, const float* wz, float v, float* restrict g)
{
    for (int y = p->z0; y <= p->z1; y++) {
        const nj_f4 a = { { wz[y] * v } };
        const vf f = vsplt(a.v, 0);
        for (int x = p->x0 & ~3; x <= p->x1; x += 4) vst(vma(vld(wx + x), f, vld(g + y * N + x)), g + y * N + x);
    }
}

/* keeps eddies up that the grid's coarseness would wear off, and slows everything */
static void eddies(float* restrict ux, float* restrict uz, float* restrict t, float eps, float keep)
{
    const nj_f4 p = { { eps, keep, 0.5f, 1e-12f } };
    const vf ev = vsplt(p.v, 0), kv = vsplt(p.v, 1), half = vsplt(p.v, 2), tiny = vsplt(p.v, 3);
    static const vu in0 = { 0, 0, ~0u, ~0u }, in1 = { ~0u, ~0u, 0, 0 };
    for (int i = 0; i < NV; i++) { vst(vzero(), t + 4 * i); vst(vzero(), t + 87 * N + 4 * i); }
    for (int y = 1; y < 87; y++) {   /* the spin */
        const uint8_t* const a = (const uint8_t*)(ux + y * N); const uint8_t* const b = (const uint8_t*)(uz + y * N); uint8_t* const o = (uint8_t*)(t + y * N);
        vf q = vzero(), c = vldx(b, 0);
        for (int i = 0; i < NV; i += 2) {
            const vf n = vldx(b, 16 * i + 16), m = i + 2 < NV ? vldx(b, 16 * i + 32) : vzero();
            vf d[2] = { vec_sub(vsl4(c, n), vsr4(q, c)), vec_sub(vsl4(n, m), vsr4(c, n)) }, e[2];
            K2(e[k] = vec_sub(vldx(a, 16 * (i + k) + GR), vldx(a, 16 * (i + k) - GR))); K2(e[k] = vmul(vec_sub(e[k], d[k]), half));
            if (!i) e[0] = (vf)vec_andc((vu)e[0], k_first);
            if (i == NV - 2) e[1] = (vf)vec_andc((vu)e[1], k_last);
            K2(vstx(e[k], 16 * (i + k), o));
            q = n; c = m;
        }
    }
    for (int y = 0; y < N; y++) {
        const uint8_t* const s = (const uint8_t*)(t + y * N); uint8_t* const a = (uint8_t*)(ux + y * N); uint8_t* const b = (uint8_t*)(uz + y * N);
        if (y < 2 || y > 85) { for (int i = 0; i < NV; i++) { vstx(vmul(vldx(a, 16 * i), kv), 16 * i, a); vstx(vmul(vldx(b, 16 * i), kv), 16 * i, b); } continue; }
        vf q = vzero(), c = vldx(s, 0);
        for (int i = 0; i < NV; i += 2) {
            const vf n = vldx(s, 16 * i + 16), m = i + 2 < NV ? vldx(s, 16 * i + 32) : vzero();
            const vf qa = vabs(q), ca = vabs(c), na = vabs(n), ma = vabs(m);
            vf w[2] = { c, n }, d[2] = { vec_sub(vsl4(ca, na), vsr4(qa, ca)), vec_sub(vsl4(na, ma), vsr4(ca, na)) }, e[2], l[2];
            K2(e[k] = vec_sub(vabs(vldx(s, 16 * (i + k) + GR)), vabs(vldx(s, 16 * (i + k) - GR))));
            K2(l[k] = vma(d[k], d[k], tiny)); K2(l[k] = vma(e[k], e[k], l[k])); K2(l[k] = vcoarse(vec_rsqrte(l[k]))); K2(w[k] = vmul(w[k], ev));
            K2(w[k] = vmul(w[k], l[k]));
            if (!i) w[0] = (vf)vec_and((vu)w[0], in0);
            if (i == NV - 2) w[1] = (vf)vec_and((vu)w[1], in1);
            K2(e[k] = vnms(e[k], w[k], vldx(a, 16 * (i + k)))); K2(d[k] = vma(d[k], w[k], vldx(b, 16 * (i + k))));
            K2(vstx(vmul(e[k], kv), 16 * (i + k), a)); K2(vstx(vmul(d[k], kv), 16 * (i + k), b));
            q = n; c = m;
        }
    }
}

/* what the others read: speeds in two bytes (the fourth root, 7 bits and a sign), heights in 16 bits about a half; both
 * die away from 22 cells off the player to 43 */
static void show(const sim_t* s, const float* ux, const float* uz, const float* d, float ox, float oz, int rest)
{
    uint8_t* const v = (uint8_t*)(uintptr_t)s->ea_speed; uint8_t* const h = (uint8_t*)(uintptr_t)s->ea_height;
    if (rest) {
        const vu mid = vec_splats(0x80008000u);
        nj_zero(v, 0x3D00);
        for (int i = 32; i < 32 + 88 * 176; i += 64) for (int q = 0; q < 64; q += 16) vec_st(mid, i + q, (unsigned*)h);
        ((float*)v)[0] = ((float*)h)[0] = ox; ((float*)v)[1] = ((float*)h)[1] = oz; ((float*)v)[2] = ((float*)h)[2] = s->cell;
        ((float*)v)[3] = 0.1f; ((float*)h)[3] = 2.0f; ((float*)h)[4] = 0.0f;
        return;
    }
    const float inv = 1.0f / s->cell;
    const nj_f4 p = { { (ox - s->x) * inv, 22.0f, 1.0f / 21.0f, 4.0f } }, q = { { 128.0f, 0.25f, 0.5f, 0.0f } };
    const vf far = vsplt(p.v, 1), k21 = vsplt(p.v, 2), four = vsplt(p.v, 3), k128 = vsplt(q.v, 0), quarter = vsplt(q.v, 1), half = vsplt(q.v, 2);
    /* half (1 + cos pi t) = 1 - s, s = sin^2 (pi t / 2): with e = t - 1/2, half - half sin(pi e) */
    const vf s1 = (vf)vec_splats(0x3FC90FB9u), s3 = (vf)vec_splats(0xC0255A16u), s5 = (vf)vec_splats(0x3FA2BE3Eu), s7 = (vf)vec_splats(0xBE8E9F65u);
    const vi lim = vec_splats(127), low = vec_splats(-128);
    vf sv = vzero(), sh = vzero();
    for (int y = 0; y < N; y++) {
        const nj_f4 zz = { { (oz - s->z) * inv + (float)y } };
        const vf z = vsplt(zz.v, 0), z2 = vmul(z, z);
        vf x4 = vec_add((vf){ 0.0f, 1.0f, 2.0f, 3.0f }, vsplt(p.v, 0));
        const uint8_t* const a = (const uint8_t*)(ux + y * N); const uint8_t* const b = (const uint8_t*)(uz + y * N); const uint8_t* const g = (const uint8_t*)(d + y * N);
        for (int i = 0; i < NV; i += 2) {
            vf x[2], w[2], e[2], f[2], vx[2], vz[2], sp[2]; vi ix[2], iz[2], ih[2];
            x[0] = x4; x[1] = vec_add(x4, four); x4 = vec_add(x[1], four);
            K2(w[k] = vma(x[k], x[k], z2)); K2(e[k] = vcoarse(vec_rsqrte(vec_max(w[k], quarter)))); K2(w[k] = vmul(w[k], e[k]));
            K2(w[k] = vclamp01(vmul(vec_sub(w[k], far), k21))); K2(e[k] = vec_sub(w[k], half)); K2(f[k] = vmul(e[k], e[k]));
            K2(w[k] = vma(s7, f[k], s5)); K2(w[k] = vma(w[k], f[k], s3)); K2(w[k] = vma(w[k], f[k], s1)); K2(w[k] = vnms(w[k], e[k], half));
            K2(vx[k] = vldx(a, 16 * (i + k))); K2(vz[k] = vldx(b, 16 * (i + k))); K2(f[k] = vldx(g, 16 * (i + k)));
            K2(sp[k] = vmul(vx[k], vx[k])); K2(sh = vec_add(sh, f[k])); K2(sp[k] = vma(vz[k], vz[k], sp[k]));
            K2(f[k] = vmul(f[k], w[k])); K2(vx[k] = vmul(vx[k], w[k])); K2(vz[k] = vmul(vz[k], w[k]));
            K2(e[k] = vcoarse(vec_rsqrte(vec_max(sp[k], (vf)vec_splats(0x1E3CE508u))))); K2(sv = vma(sp[k], e[k], sv));
            K2(f[k] = vma(f[k], quarter, half)); K2(ih[k] = (vi)vec_ctu(vec_max(f[k], vzero()), 16));
            K2(x[k] = vec_rsqrte(vabs(vx[k]))); K2(w[k] = vec_rsqrte(vabs(vz[k]))); K2(x[k] = vec_rsqrte(x[k])); K2(w[k] = vec_rsqrte(w[k]));
            K2(x[k] = vmul(vsel(x[k], vx[k], k_sign), k128)); K2(w[k] = vmul(vsel(w[k], vz[k], k_sign), k128));
            K2(ix[k] = vec_cts(x[k], 0)); K2(iz[k] = vec_cts(w[k], 0));
            K2(ix[k] = vec_max(vec_min(ix[k], lim), low)); K2(iz[k] = vec_max(vec_min(iz[k], lim), low));
            K2(ix[k] = vec_or(ix[k], vec_sl(iz[k], vec_splat_u32(8))));
            vec_st((vb)vec_pack((vu)ix[0], (vu)ix[1]), 32 + y * 176 + 8 * i, v); vec_st((vb)vec_packs((vu)ih[0], (vu)ih[1]), 32 + y * 176 + 8 * i, h);
        }
    }
    const vf m = (vf)vec_splats(0x390767ABu);   /* 1 / 7744: the means */
    union { vf v; float f[4]; } a, b;
    a.v = vmul(sv, m); b.v = vmul(sh, m);
    ((float*)v)[0] = ((float*)h)[0] = ox; ((float*)v)[1] = ((float*)h)[1] = oz; ((float*)v)[2] = ((float*)h)[2] = s->cell;
    ((float*)v)[3] = 0.1f; ((float*)h)[3] = 2.0f;
    ((float*)v)[4] = a.f[0] + a.f[1] + a.f[2] + a.f[3]; ((float*)h)[4] = b.f[0] + b.f[1] + b.f[2] + b.f[3];
}

/* the speeds as the original keeps them, both ways */
static void pairs(float* u, float* t, int in)
{
    memcpy(t, u, GRID * 8);
    for (int i = 0; i < GRID; i++) { if (in) { u[i] = t[2 * i]; u[GRID + i] = t[2 * i + 1]; } else { u[2 * i] = t[i]; u[2 * i + 1] = t[GRID + i]; } }
}

/* 30 FluidSim */
int nj_fluid_sim(const uint32_t* job, uint32_t desc)
{
    const sim_t* const s = (const sim_t*)(IN(0) + 16);
    const float inv = 1.0f / s->cell;
    if (s->dt * s->visc >= 1e-6f || !s->ea_u || !s->ea_d) return 0;
    const int at = sim_slot(s->ea_u);
    if (at < 0) return 0;
    s_sim[at].heights = s->ea_height;
    float* const ux = (float*)(uintptr_t)s->ea_u; float* const uz = ux + GRID; float* const d = (float*)(uintptr_t)s->ea_d;
    const float ox = (flr(s->x * inv) - 44.0f) * s->cell, oz = (flr(s->z * inv) - 44.0f) * s->cell;
    if (!s->n_push && !g_nj_compat) {
        if (!s_sim[at].rest) {   /* not known: a grid just set up */
            vu any = vec_splat_u32(0);
            for (int i = 0; i < GRID * 3; i += 8) any = vec_or(any, vec_or((vu)vld(ux + i), (vu)vld(ux + i + 4)));
            s_sim[at].rest = d == ux + 2 * GRID && !vec_any_gt(vec_sl(any, vec_splat_u32(1)), vec_splat_u32(0));
        }
        if (s_sim[at].rest) { show(s, ux, uz, d, ox, oz, 1); return 1; }
    }
    work_t w;
    if (g_nj_compat) pairs(ux, w.t0, 1);
    s_sim[at].rest = 0;
    const int sx = (int)(s->x * inv) - (int)(s->xb * inv), sz = (int)(s->z * inv) - (int)(s->zb * inv);
    if (sx | sz) { scroll(ux, w.t0, sx, sz); scroll(uz, w.t0, sx, sz); scroll(d, w.t0, sx, sz); edge(ux, 0, 1); edge(uz, 1, 0); edge(d, 0, 0); }

    for (uint32_t n = 0; n < s->n_push; n++) {   /* none of the steps between reads the heights: both at once */
        push_t p;
        float wx[N] NJ_ALIGN, wz[N] NJ_ALIGN;
        if (!push_read(s, (int)n, ox, oz, &p)) continue;
        bell(p.x, p.r * p.r, p.x0, p.x1, wx); bell(p.z, p.r * p.r, p.z0, p.z1, wz);
        if (p.vx != 0.0f) push_add(&p, wx, wz, p.vx, ux);
        if (p.vz != 0.0f) push_add(&p, wx, wz, p.vz, uz);
        if (p.h != 0.0f)  push_add(&p, wx, wz, p.h, d);
    }
    const float drag = s->dt * s->drag, sink = s->dt * s->sink, eddy = s->dt * s->eddy;
    eddies(ux, uz, w.t0, eddy >= 1e-6f ? eddy : 0.0f, drag >= 1e-6f ? 1.0f - drag : 1.0f);
    project(ux, uz, &w);

    const nj_f4 st = { { s->dt * s->flow * 86.0f } };
    const vf step = vsplt(st.v, 0);
    int32_t ofs[N] NJ_ALIGN;
    float c[4][N] NJ_ALIGN;
    vf fx[NV], fz[NV], top = vzero();
    for (int y = 1; y < 87; y++) {   /* the speeds along themselves */
        trace(ux, uz, y, step, ofs, fx, fz);
        fetch(ux, ofs, c); blend(c, fx, fz, vzero(), w.t0 + y * N);
        fetch(uz, ofs, c); blend(c, fx, fz, vzero(), w.t1 + y * N);
    }
    memcpy(ux + N, w.t0 + N, 86 * GR); memcpy(uz + N, w.t1 + N, 86 * GR);
    edge(ux, 0, 1); edge(uz, 1, 0);
    project(ux, uz, &w);

    /* the heights spread a little (1e-5 of the grid's side squared a step), sink, and are kept down to 0 */
    const float a = 1e-5f * 86.0f * 86.0f;
    float* q[2] = { w.q0, w.q1 }; float* r[2] = { w.r0, w.r1 };
    const nj_f4 o = { { 1.0f / a, sink >= 1e-6f ? 1.0f - sink : 1.0f } };
    const vf oa = vsplt(o.v, 0), left = vsplt(o.v, 1);
    for (int y = 0; y < N; y++) {
        for (int i = 0; i < NV; i += 2) {
            const vf e = vld(d + y * N + 4 * i), f = vld(d + y * N + 4 * i + 4);
            split(e, f, y, i >> 1, q); split(vmul(e, oa), vmul(f, oa), y, i >> 1, r);
        }
        for (int m = 0; m < 2; m++) { vstx(vzero(), y * CR + 176, q[m]); vstx(vzero(), y * CR + 176, r[m]); }
    }
    solve(q, r, 4, 1.0f, a / (1.0f + 4.0f * a));
    vf least = (vf)vec_splats(0x5368D4A5u);
    for (int y = 0; y < N; y++) for (int i = 0; i < NV; i += 2) {
        vf e, f; join(q, y, i >> 1, &e, &f);
        e = vmul(e, left); f = vmul(f, left); least = vec_min(least, vec_min(e, f));
        vst(e, w.t0 + y * N + 4 * i); vst(f, w.t0 + y * N + 4 * i + 4);
    }
    least = vec_min(least, vec_sld(least, least, 8)); least = vec_max(vec_min(least, vec_sld(least, least, 4)), vzero());
    for (int y = 1; y < 87; y++) { trace(ux, uz, y, step, ofs, fx, fz); fetch(w.t0, ofs, c); blend(c, fx, fz, least, d + y * N); }
    edge(d, 0, 0);

    for (int i = 0; i < GRID; i += 8) top = vec_max(top, vec_max(vec_max(vabs(vld(ux + i)), vabs(vld(ux + i + 4))), vec_max(vabs(vld(uz + i)), vabs(vld(uz + i + 4)))));
    vf high = vzero();
    for (int i = 0; i < GRID; i += 8) high = vec_max(high, vec_max(vabs(vld(d + i)), vabs(vld(d + i + 4))));
    show(s, ux, uz, d, ox, oz, 0);
    if (g_nj_compat) { pairs(ux, w.t0, 0); return 1; }
    /* nothing left to see: a cell's hundredth a frame, half a step of a height */
    if (!s->n_push && !vec_any_gt(vmul(top, step), (vf)vec_splats(0x3B800000u)) && !vec_any_gt(high, (vf)vec_splats(0x38000000u))) {
        nj_zero((uint8_t*)ux, GRID * 8); nj_zero((uint8_t*)d, GRID * 4);
        s_sim[at].rest = 1;
    }
    return 1;
}
