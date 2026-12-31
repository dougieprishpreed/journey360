/* journey360 (round 12): the drifting patches of the sand around the player, 2 x 4096 of them on a square that repeats
 * (j360_native.h; 38 draws them). A frame: the square follows the player and the fluid carries them (44), they push each
 * other apart (41), and are listed by the texture's rows (42). When the square has stood still on fluid at rest for a
 * while the patches are left where they are and 41, 42 and 38 have nothing to do. */
#include "j360_native.h"

enum { NG = 4096, SETTLE = 40, C = 60, CW = C + 2, GHOSTS = 1200 };   /* cells 1/30 wide */
typedef struct { uint32_t layer; float *x, *y, *px, *py; uint16_t *list, *from, *count; } grains_t;
NJ grains_t grains(const uint8_t* in)   /* the job's input: addresses of 32 bits on the test host too */
{
    const uint32_t* const w = (const uint32_t*)in;
#define AT(i) (void*)(uintptr_t)w[i]
    return (grains_t){ w[0], AT(1), AT(2), AT(3), AT(4), AT(5), AT(6), AT(7) };
#undef AT
}
typedef struct { float c[2], pc[2], half, dt; uint32_t frame; float h[256]; uint32_t speeds[3], heights[3]; } ground_t;

/* by layer: how long it has been still, and which rest this is (0: not at rest) */
static struct { volatile uint32_t still, frame, rest; } s_grains[2];
static volatile uint32_t s_rests;
uint32_t nj_grains_rest(void) { return s_grains[0].rest && s_grains[1].rest ? s_grains[0].rest + (s_grains[1].rest << 16) : 0; }

typedef struct { float ox, oz, cell, w, mean, pad[3]; } fluid_t;
/* what a level of the fluid does to a patch, a step: x, z, and how deep the sand flows there, for the cells about */
typedef struct { int x0, z0, nx, nz; float ox, oz, per; vf v[60 * 60]; } flow_t;
static int flow_make(flow_t* f, uint32_t speeds, uint32_t heights, const ground_t* g, float step)
{
    const fluid_t *const s = (const fluid_t*)(uintptr_t)speeds, *const h = (const fluid_t*)(uintptr_t)heights;
    if (!s || !h || !(h->cell > 0.0f)) return 0;
    f->per = 1.0f / h->cell; f->ox = h->ox; f->oz = h->oz;
    int x0 = (int)((g->c[0] - g->half - h->ox) * f->per) - 1, z0 = (int)((g->c[1] - g->half - h->oz) * f->per) - 1;
    int x1 = (int)((g->c[0] + g->half - h->ox) * f->per) + 3, z1 = (int)((g->c[1] + g->half - h->oz) * f->per) + 3;
    if (x0 < 1) x0 = 1; if (z0 < 1) z0 = 1; if (x1 > 87) x1 = 87; if (z1 > 87) z1 = 87;
    f->x0 = x0; f->z0 = z0; f->nx = x1 - x0; f->nz = z1 - z0;
    if (f->nx < 2 || f->nz < 2 || f->nx > 60 || f->nz > 60) return 0;
    const nj_f4 q = { { 2.0f * h->w / 65536.0f, -h->w - h->mean, s->w * 10.0f * step, 0.2f } };
    const vf scale = vsplt(q.v, 0), less = vsplt(q.v, 1), speed = vsplt(q.v, 2), most = vsplt(q.v, 3), zero = vzero();
    const vf by = vec_ctf(vec_splat_s32(1), 7);
    const vu sign = vec_sl(vec_splat_u32(-1), vec_splat_u32(-1));
    for (int z = 0; z < f->nz; z++) {
        const uint8_t* const sp = (const uint8_t*)s + 32 + 2 * ((z0 + z) * 88 + x0), *const hp = (const uint8_t*)h + 32 + 2 * ((z0 + z) * 88 + x0);
        vf* const o = f->v + z * 60;
        for (int x = 0; x < f->nx; x += 8) {
            const vh a = (vh)vec_perm(vec_ld(2 * x, sp), vec_ld(2 * x + 15, sp), vec_lvsl(2 * x, sp));
            const vb b = vec_perm(vec_ld(2 * x, hp), vec_ld(2 * x + 15, hp), vec_lvsl(2 * x, hp));
            const vh hi = vec_sra(a, vec_splat_u16(8)), lo = vec_sra(vec_sl(a, vec_splat_u16(8)), vec_splat_u16(8));
            vf vx[2], vz[2], w[2];
            vx[0] = vec_ctf(vec_unpackh(lo), 0); vx[1] = vec_ctf(vec_unpackl(lo), 0); vz[0] = vec_ctf(vec_unpackh(hi), 0); vz[1] = vec_ctf(vec_unpackl(hi), 0);
            w[0] = vec_ctf((vu)vec_mergeh((vh)vec_splat_u16(0), (vh)b), 0); w[1] = vec_ctf((vu)vec_mergel((vh)vec_splat_u16(0), (vh)b), 0);
            K2(w[k] = vec_min(vec_max(vma(w[k], scale, less), zero), most));
            for (int i = 0; i < 2; i++) {   /* sign(s) (s / 128)^4, by how deep */
                const vf p = vmul(vx[i], by), r = vmul(vz[i], by), p2 = vmul(p, p), r2 = vmul(r, r), d = vmul(speed, w[i]);
                const vf p4 = vmul(vmul(p2, p2), d), r4 = vmul(vmul(r2, r2), d);
                const vf ex = vec_or(p4, (vf)vec_and((vu)p, sign)), ez = vec_or(r4, (vf)vec_and((vu)r, sign));
                const vf m0 = vec_mergeh(ex, w[i]), m1 = vec_mergel(ex, w[i]), n0 = vec_mergeh(ez, zero), n1 = vec_mergel(ez, zero);
                vf* const e = o + x + 4 * i;
                if (x + 4 * i < 60) { e[0] = vec_mergeh(m0, n0); e[1] = vec_mergel(m0, n0); e[2] = vec_mergeh(m1, n1); e[3] = vec_mergel(m1, n1); }
            }
        }
    }
    return 1;
}

int nj_sand_update(const uint32_t* job, uint32_t desc)
{
    const grains_t in = grains(IN(0)), *const p = &in;
    const ground_t* const g = (const ground_t*)USERP(0x3C);
    if (LISTN() != 1 || !g || p->layer > 1 || !(g->half > 0.0f) || !(g->dt > 0.0f)) return 0;
    const float mx = (g->pc[0] - g->c[0]) / g->half, my = (g->pc[1] - g->c[1]) / g->half;
    const int l = (int)p->layer;
    int flows[2];
    for (int i = 0; i < 2; i++) flows[i] = !nj_fluid_rests(g->heights[i]);
    const int still = mx == 0.0f && my == 0.0f && !flows[0] && !flows[1] && g->frame - s_grains[l].frame <= 4u;
    s_grains[l].frame = g->frame;
    if (!still) { s_grains[l].still = 0; s_grains[l].rest = 0; }
    else if (s_grains[l].still < SETTLE) s_grains[l].still++;
    else {
        if (!s_grains[l].rest) s_grains[l].rest = (__sync_add_and_fetch(&s_rests, 1u) & 0x7FFFu) + 1u;
        return 1;
    }

    static const float k_step[2][2] = { { 8.0f, 2.0f }, { 24.0f, 6.0f } };
    flow_t flow[2] NJ_ALIGN;
    for (int i = 0; i < 2; i++) if (flows[i]) flows[i] = flow_make(&flow[i], g->speeds[i], g->heights[i], g, g->dt * k_step[l][i]);
    const int flowing = flows[0] | flows[1];
    vf grad[256];   /* the ground's slope, x, z */
    if (flowing) {
        const float k = 16.0f / g->half * g->dt * -0.85f;
        float s[256][4] NJ_ALIGN;
        for (int i = 0; i < 256; i++) {
            const int a = i >> 4, b = i & 15, a0 = a ? a - 1 : 0, a1 = a < 15 ? a + 1 : 15, b0 = b ? b - 1 : 0, b1 = b < 15 ? b + 1 : 15;
            s[i][0] = (g->h[a1 * 16 + b] - g->h[a0 * 16 + b]) * (a1 - a0 == 2 ? 0.5f * k : k);
            s[i][1] = (g->h[a * 16 + b1] - g->h[a * 16 + b0]) * (b1 - b0 == 2 ? 0.5f * k : k); s[i][2] = s[i][3] = 0.0f;
        }
        for (int i = 0; i < 256; i += 4) K4(grad[i + k] = vld(s[i + k]));
    }
    const float least = l ? 0.015f : 10.0f;
    const nj_f4 q = { { mx, my, 0.625f, 1.0f / g->dt } }, q2 = { { 1.0f / least, 8.0f, 15.0f, g->half } }, q3 = { { g->c[0] + 0.005f, g->c[1] + 0.005f, 0.0f, 0.0f } };
    const vf sx = vsplt(q.v, 0), sy = vsplt(q.v, 1), on = vsplt(q.v, 2), rate = vsplt(q.v, 3), per = vsplt(q2.v, 0), eight = vsplt(q2.v, 1), last = vsplt(q2.v, 2), half = vsplt(q2.v, 3);
    const vf cx = vsplt(q3.v, 0), cz = vsplt(q3.v, 1), one = vone(), h = vhalf(), two = vec_add(one, one), zero = vzero();
    enum { N = 64, V = N / 4 };
    for (int i = 0; i < NG; i += N) {
        vf x[V], y[V], ox[V], oy[V], nx[V], ny[V];
        for (int j = 0; j < N; j += 32) { NJ_DCBT(p->x + i + 256 + j); NJ_DCBT(p->y + i + 256 + j); NJ_DCBT(p->px + i + 256 + j); NJ_DCBT(p->py + i + 256 + j); }
        for (int j = 0; j < V; j += 4) {
            K4(x[j + k] = vec_add(vldx(p->x + i, 16 * (j + k)), sx)); K4(y[j + k] = vec_add(vldx(p->y + i, 16 * (j + k)), sy));
            K4(ox[j + k] = vec_add(vldx(p->px + i, 16 * (j + k)), sx)); K4(oy[j + k] = vec_add(vldx(p->py + i, 16 * (j + k)), sy));
            K4(nx[j + k] = x[j + k]); K4(ny[j + k] = y[j + k]);
        }
        if (flowing) {
            vf deep[V], wx[V], wz[V];
            for (int j = 0; j < V; j += 4) { K4(deep[j + k] = zero); K4(wx[j + k] = vma(x[j + k], half, cx)); K4(wz[j + k] = vma(y[j + k], half, cz)); }
            for (int f = 0; f < 2; f++) {
                if (!flows[f]) continue;
                const flow_t* const e = &flow[f];
                const nj_f4 r = { { e->per, -e->ox * e->per - (float)e->x0, -e->oz * e->per - (float)e->z0, 0.0f } }, r2 = { { (float)e->nx - 2.0f, (float)e->nz - 2.0f, 60.0f, 0.0f } };
                const vf a = vsplt(r.v, 0), bx = vsplt(r.v, 1), bz = vsplt(r.v, 2), mostx = vsplt(r2.v, 0), mostz = vsplt(r2.v, 1), row = vsplt(r2.v, 2);
                vf fx[V], fz[V], in[V];
                int32_t at[N] NJ_ALIGN;
                for (int j = 0; j < V; j += 4) {
                    vf u[4], v[4], iu[4], iv[4];
                    K4(u[k] = vma(wx[j + k], a, bx)); K4(v[k] = vma(wz[j + k], a, bz));
                    K4(iu[k] = vec_min(vec_max(vec_floor(u[k]), zero), mostx)); K4(iv[k] = vec_min(vec_max(vec_floor(v[k]), zero), mostz));
                    K4(fx[j + k] = vec_sub(u[k], iu[k])); K4(fz[j + k] = vec_sub(v[k], iv[k]));
                    K4(in[j + k] = (vf)vec_and(vec_and((vu)vec_cmpge(fx[j + k], zero), (vu)vec_cmpge(one, fx[j + k])), vec_and((vu)vec_cmpge(fz[j + k], zero), (vu)vec_cmpge(one, fz[j + k]))));
                    K4(vec_st(vec_cts(vma(iv[k], row, iu[k]), 4), 16 * (j + k), at));   /* x 16: bytes */
                }
                for (int j = 0; j < V; j++) {
                    vf r0[4], r1[4];
                    const vf tx = fx[j], tz = fz[j];
#define TAKE(k) { const uint8_t* const c = (const uint8_t*)e->v + at[4 * j + k]; const vf t = vsplt(tx, k); \
                    r0[k] = vld(c); r1[k] = vldx(c, 960); r0[k] = vma(vec_sub(vldx(c, 16), r0[k]), t, r0[k]); r1[k] = vma(vec_sub(vldx(c, 976), r1[k]), t, r1[k]); }
                    TAKE(0) TAKE(1) TAKE(2) TAKE(3)
#undef TAKE
                    K4(r0[k] = vma(vec_sub(r1[k], r0[k]), vsplt(tz, k), r0[k]));
                    NJ_TRANSPOSE(r0[0], r0[1], r0[2], r0[3]);   /* x, z, depth */
                    const vu m = (vu)in[j];
                    x[j] = vec_add(x[j], (vf)vec_and((vu)r0[0], m)); y[j] = vec_add(y[j], (vf)vec_and((vu)r0[1], m));
                    deep[j] = vec_max(deep[j], (vf)vec_and((vu)r0[2], m));
                }
            }
            /* downhill, where it flows and the patch moves */
            int32_t at[N] NJ_ALIGN;
            for (int j = 0; j < V; j += 4) {
                vf u[4], v[4];
                K4(u[k] = vec_min(vec_max(vmul(vec_add(x[j + k], one), eight), zero), last)); K4(v[k] = vec_min(vec_max(vmul(vec_add(y[j + k], one), eight), zero), last));
                K4(u[k] = vec_floor(u[k])); K4(v[k] = vec_floor(v[k]));
                K4(vec_st(vec_cts(vma(u[k], vec_add(one, last), v[k]), 4), 16 * (j + k), at));
            }
            for (int j = 0; j < V; j++) {
                const vf dx = vmul(vec_sub(x[j], ox[j]), rate), dy = vmul(vec_sub(y[j], oy[j]), rate), d2 = vma(dx, dx, vma(dy, dy, (vf)vec_splats(0x1E3CE508u)));
                const vf s = vclamp01(vec_sub(vmul(vmul(d2, vcoarse(vec_rsqrte(d2))), per), one)), by = vmul(s, deep[j]);
                vf a = vld((const uint8_t*)grad + at[4 * j]), b = vld((const uint8_t*)grad + at[4 * j + 1]), c = vld((const uint8_t*)grad + at[4 * j + 2]), d = vld((const uint8_t*)grad + at[4 * j + 3]);
                NJ_TRANSPOSE(a, b, c, d);
                x[j] = vma(by, a, x[j]); y[j] = vma(by, b, y[j]);
            }
        }
        for (int j = 0; j < V; j += 4) {   /* on as before, and back onto the square */
            vf a[4], b[4], u[4], v[4];
            K4(a[k] = vma(vec_sub(x[j + k], ox[j + k]), on, x[j + k])); K4(b[k] = vma(vec_sub(y[j + k], oy[j + k]), on, y[j + k]));
            K4(u[k] = vec_floor(vma(a[k], h, h))); K4(v[k] = vec_floor(vma(b[k], h, h)));
            K4(vstx(vnms(u[k], two, a[k]), 16 * (j + k), p->x + i)); K4(vstx(vnms(v[k], two, b[k]), 16 * (j + k), p->y + i));
            K4(vstx(vnms(u[k], two, nx[j + k]), 16 * (j + k), p->px + i)); K4(vstx(vnms(v[k], two, ny[j + k]), 16 * (j + k), p->py + i));
        }
    }
    return 1;
}

/* 41 Relax: two rounds of pushing apart those nearer than NEAR. The original lists the pairs and moves each pair in its
 * turn; here every patch looks at those about it, in rows of cells, and all move together. */
int nj_sand_relax(const uint32_t* job, uint32_t desc)
{
    const grains_t in = grains(IN(0)), *const p = &in;
    if (LISTN() != 1 || p->layer > 1) return 0;
    const ground_t* const g = (const ground_t*)USERP(0x3C);
    if (s_grains[p->layer].rest || (!g_nj_compat && ((g->frame ^ p->layer) & 1u))) return 1;   /* the two layers in turns */
    enum { CELLS = CW * CW, SLOTS = NG + GHOSTS + 16 };
    uint16_t first[CELLS + 4], next[CELLS];
    int32_t cell[NG] NJ_ALIGN;
    float sx[SLOTS] NJ_ALIGN, sy[SLOTS] NJ_ALIGN, tx[SLOTS] NJ_ALIGN, ty[SLOTS] NJ_ALIGN;
    uint16_t slot[NG];
    const nj_f4 q = { { 30.0f, 59.0f, 62.0f, 63.0f } };
    const vf thirty = vsplt(q.v, 0), last = vsplt(q.v, 1), row = vsplt(q.v, 2), plus = vsplt(q.v, 3), zero = vzero(), one = vone();
    for (int i = 0; i < NG; i += 16) {
        vf a[4], b[4];
        NJ_DCBT(p->x + i + 128); NJ_DCBT(p->y + i + 128);
        K4(a[k] = vma(vldx(p->x + i, 16 * k), thirty, thirty)); K4(b[k] = vma(vldx(p->y + i, 16 * k), thirty, thirty));
        K4(a[k] = vec_min(vec_max(vec_floor(a[k]), zero), last)); K4(b[k] = vec_min(vec_max(vec_floor(b[k]), zero), last));
        K4(a[k] = vma(b[k], row, a[k])); K4(vec_st(vec_cts(vec_add(a[k], plus), 0), 4 * i + 16 * k, cell));
    }
    memset(next, 0, sizeof next);
    for (int i = 0; i < NG; i++) next[cell[i]]++;
    /* the square repeats: a border of cells, each a copy of one inside */
    uint16_t from[4 * CW], to[4 * CW];
    int nb = 0;
    for (int r = 0; r < CW; r++) for (int c = 0; c < CW; c++) {
        if (r > 0 && r < CW - 1 && c == 1) c = CW - 1;
        if (r > 0 && r < CW - 1 && c > 1 && c < CW - 1) continue;
        const int a = r == 0 ? C : r == CW - 1 ? 1 : r, b = c == 0 ? C : c == CW - 1 ? 1 : c;
        to[nb] = (uint16_t)(r * CW + c); from[nb++] = (uint16_t)(a * CW + b);
    }
    for (int i = 0; i < nb; i++) next[to[i]] = next[from[i]];
    uint32_t n = 0;
    for (int i = 0; i < CELLS; i++) { const uint32_t c = next[i]; first[i] = next[i] = (uint16_t)n; n += c; }
    first[CELLS] = (uint16_t)n;
    if (n > NG + GHOSTS) return 0;
    for (int i = 0; i < NG; i++) {
        const int s = next[cell[i]]++;
        slot[i] = (uint16_t)s; ((uint32_t*)sx)[s] = ((const uint32_t*)p->x)[i]; ((uint32_t*)sy)[s] = ((const uint32_t*)p->y)[i];
    }
    for (uint32_t i = n; i < n + 12; i++) sx[i] = sy[i] = 1e3f;
    const nj_f4 r = { { 0.3f * (p->layer ? 0.75f : 1.0f), 0.033203125f, 1e-9f, 0.0f } };
    const vf strength = vsplt(r.v, 0), near = vsplt(r.v, 1), tiny = vsplt(r.v, 2);
    float *ax = sx, *ay = sy, *bx = tx, *by = ty;
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < nb; i++) {
            const int d = to[i], s = first[from[i]], c = d % CW, y = d / CW, m = first[d + 1] - first[d];
            const float ox = c == 0 ? -2.0f : c == CW - 1 ? 2.0f : 0.0f, oy = y == 0 ? -2.0f : y == CW - 1 ? 2.0f : 0.0f;
            for (int j = 0; j < m; j++) { ax[first[d] + j] = ax[s + j] + ox; ay[first[d] + j] = ay[s + j] + oy; }
        }
        for (uint32_t i = n; i < ((n + 15) & ~3u); i++) ((uint32_t*)ax)[i] = ((uint32_t*)ay)[i] = 0x447A0000u;
        for (int y = 1; y <= C; y++) {
            /* a row of cells' patches, two at a time: none of the additions waits for the one before */
            struct { int s, r0, r1, r2, m; } w[512];
            int nw = 0;
            for (int c = 1; c <= C; c++) {
                const int at = y * CW + c, e = first[at + 1];
                int s = first[at];
                if (s == e) continue;
                const int r0 = first[at - CW - 1] & ~3, r1 = first[at - 1] & ~3, r2 = first[at + CW - 1] & ~3;
                const int m0 = first[at - CW + 2] - r0, m1 = first[at + 2] - r1, m2 = first[at + CW + 2] - r2, m01 = m0 > m1 ? m0 : m1, m = m01 > m2 ? m01 : m2;
                for (; s < e && nw < 510; s++, nw++) { w[nw].s = s; w[nw].r0 = 4 * r0; w[nw].r1 = 4 * r1; w[nw].r2 = 4 * r2; w[nw].m = 4 * m; }
            }
            if (nw & 1) { w[nw] = w[nw - 1]; nw++; }
            for (int i = 0; i < nw; i += 2) {
                vf x[2], z[2], px[2], py[2];
                K2(x[k] = vld(ax + w[i + k].s); z[k] = vld(ay + w[i + k].s); const vb pick = vec_lvsl(0, ax + w[i + k].s);
                   x[k] = vsplt(vec_perm(x[k], x[k], pick), 0); z[k] = vsplt(vec_perm(z[k], z[k], pick), 0); px[k] = zero; py[k] = zero);
                const int m = w[i].m > w[i + 1].m ? w[i].m : w[i + 1].m;
                for (int j = 0; j < m; j += 16) {
                    vf dx0[2], dx1[2], dx2[2], dy0[2], dy1[2], dy2[2], d0[2], d1[2], d2[2];
                    K2(dx0[k] = vec_sub(x[k], vldx(ax, w[i + k].r0 + j)); dx1[k] = vec_sub(x[k], vldx(ax, w[i + k].r1 + j)); dx2[k] = vec_sub(x[k], vldx(ax, w[i + k].r2 + j)));
                    K2(dy0[k] = vec_sub(z[k], vldx(ay, w[i + k].r0 + j)); dy1[k] = vec_sub(z[k], vldx(ay, w[i + k].r1 + j)); dy2[k] = vec_sub(z[k], vldx(ay, w[i + k].r2 + j)));
                    K2(d0[k] = vma(dx0[k], dx0[k], tiny); d1[k] = vma(dx1[k], dx1[k], tiny); d2[k] = vma(dx2[k], dx2[k], tiny));
                    K2(d0[k] = vma(dy0[k], dy0[k], d0[k]); d1[k] = vma(dy1[k], dy1[k], d1[k]); d2[k] = vma(dy2[k], dy2[k], d2[k]));
                    K2(d0[k] = vcoarse(vec_rsqrte(d0[k])); d1[k] = vcoarse(vec_rsqrte(d1[k])); d2[k] = vcoarse(vec_rsqrte(d2[k])));
                    K2(d0[k] = vnms(d0[k], near, one); d1[k] = vnms(d1[k], near, one); d2[k] = vnms(d2[k], near, one));   /* 1 - NEAR / d: below 0 for the near ones */
                    K2(d0[k] = vec_min(d0[k], zero); d1[k] = vec_min(d1[k], zero); d2[k] = vec_min(d2[k], zero));
                    K2(px[k] = vnms(dx0[k], d0[k], px[k]); py[k] = vnms(dy0[k], d0[k], py[k]); dx1[k] = vmul(dx1[k], d1[k]); dy1[k] = vmul(dy1[k], d1[k]));
                    K2(dx1[k] = vma(dx2[k], d2[k], dx1[k]); dy1[k] = vma(dy2[k], d2[k], dy1[k]));
                    K2(px[k] = vec_sub(px[k], dx1[k]); py[k] = vec_sub(py[k], dy1[k]));
                }
                K2(px[k] = vec_add(px[k], vec_sld(px[k], px[k], 8)); py[k] = vec_add(py[k], vec_sld(py[k], py[k], 8)));
                K2(px[k] = vec_add(px[k], vec_sld(px[k], px[k], 4)); py[k] = vec_add(py[k], vec_sld(py[k], py[k], 4)));
                K2(px[k] = vma(vsplt(px[k], 0), strength, x[k]); py[k] = vma(vsplt(py[k], 0), strength, z[k]));
                K2(vec_ste(px[k], 0, bx + w[i + k].s); vec_ste(py[k], 0, by + w[i + k].s));
            }
        }
        float* t = ax; ax = bx; bx = t; t = ay; ay = by; by = t;
    }
    const vf h = vhalf(), two = vec_add(one, one);
    /* back in their order; those that left the square come in on its other side, with where they were before */
    for (int i = 0; i < NG; i += 16) {
        for (int j = 0; j < 16; j++) { const int s = slot[i + j]; ((uint32_t*)p->x)[i + j] = ((const uint32_t*)ax)[s]; ((uint32_t*)p->y)[i + j] = ((const uint32_t*)ay)[s]; }
    }
    for (int i = 0; i < NG; i += 16) {
        vf a[4], b[4], u[4], v[4];
        K4(a[k] = vldx(p->x + i, 16 * k)); K4(b[k] = vldx(p->y + i, 16 * k));
        K4(u[k] = vmul(vec_floor(vma(a[k], h, h)), two)); K4(v[k] = vmul(vec_floor(vma(b[k], h, h)), two));
        K4(a[k] = vec_sub(a[k], u[k])); K4(b[k] = vec_sub(b[k], v[k]));
        vu any = vec_splat_u32(0);
        K4(any = vec_or(any, vec_or((vu)u[k], (vu)v[k])));
        if (vec_all_eq(vec_sl(any, vec_splat_u32(1)), vec_splat_u32(0))) continue;
        K4(vstx(a[k], 16 * k, p->x + i)); K4(vstx(b[k], 16 * k, p->y + i));
        K4(vstx(vec_sub(vldx(p->px + i, 16 * k), u[k]), 16 * k, p->px + i)); K4(vstx(vec_sub(vldx(p->py + i, 16 * k), v[k]), 16 * k, p->py + i));
    }
    return 1;
}

/* 42 Sort: the patches of each 64 rows of the texture, each list closed with FFFF and filled up to a multiple of 64 */
int nj_sand_sort(const uint32_t* job, uint32_t desc)
{
    const grains_t in = grains(IN(0)), *const p = &in;
    if (LISTN() != 1 || p->layer > 1) return 0;
    if (s_grains[p->layer].rest) return 1;
    int32_t at[2 * NG] NJ_ALIGN;   /* the tile of a patch's first row and of its last, in turns */
    const nj_f4 q = { { 512.0f, 1520.0f, 33.0f, 1.0f / 64.0f } };   /* (y + 1) 512 - 16 + 1024 */
    const vf by = vsplt(q.v, 0), plus = vsplt(q.v, 1), size = vsplt(q.v, 2), tile = vsplt(q.v, 3);
    const vi all = vec_splat_s32(15);
    for (int i = 0; i < NG; i += 16) {
        vf a[4], b[4]; vi c[4], d[4];
        NJ_DCBT(p->y + i + 128);
        K4(a[k] = vec_floor(vma(vldx(p->y + i, 16 * k), by, plus))); K4(b[k] = vmul(vec_add(a[k], size), tile)); K4(a[k] = vmul(a[k], tile));
        K4(c[k] = vec_and(vec_cts(a[k], 0), all)); K4(d[k] = vec_and(vec_cts(b[k], 0), all));
        K4(vec_st(vec_mergeh(c[k], d[k]), 8 * i + 32 * k, at); vec_st(vec_mergel(c[k], d[k]), 8 * i + 32 * k + 16, at));
    }
    uint16_t row[16][1024]; uint32_t n[16] = { 0 };
    for (int i = 0; i < NG; i++) {
        const int a = at[2 * i], b = at[2 * i + 1];
        uint32_t k = n[a];
        if (k < 1023) { row[a][k] = (uint16_t)i; n[a] = k + 1; }
        if (b == a) continue;
        k = n[b];
        if (k < 1023) { row[b][k] = (uint16_t)i; n[b] = k + 1; }
    }
    uint32_t to = 0;
    for (int t = 0; t < 16; t++) {
        uint32_t k = n[t];
        do row[t][k++] = 0xFFFF; while (k & 63);
        if (to + k > 0x3000) k = 0;
        memcpy(p->list + to, row[t], 2 * k);
        p->from[t] = (uint16_t)to; p->count[t] = (uint16_t)k; to += k;
    }
    return 1;
}
