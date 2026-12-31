/* journey360 (round 12): the loose sand (j360_native.h). Three grids of 88 x 88 cells, each three times as coarse as the
 * last, follow the player. FluidSim moves them on; FluidBspline smooths their heights for the dunes; DuneAddFluid adds
 * those to the tiles near the player, DuneAddFluidLoose drags the tiles' ripples along with the sand.
 *
 * A grid: x, z, cell, scale; from byte 32 88 x 88 pairs of bytes: a height (16 bits about 32768) or a speed (two signed
 * bytes). Most of the time, most of it lies still: that is looked for first.
 * FluidBspline's own form for DuneAddFluid (g_nj_compat: the original's, four coefficients a cell): one float a cell. */
#include "j360_native.h"

enum { N = 88, NV = 22, G = 64, ROW = 256, HB = 0x4000, GR = N * 4 };
typedef struct { float x, z, cell, scale; } grid_t;
#define CELLS(g) ((const uint8_t*)(g) + 32)

/* what FluidBspline found, by its output's address: which rows have anything in them */
static struct { uint32_t ea; uint8_t row[N], any; } s_fluid[8];
NJ int fl_slot(uint32_t ea, int make)
{
    for (int i = 0; i < 8; i++) if (s_fluid[i].ea == ea) return i;
    if (make) for (int i = 0; i < 8; i++) if (__sync_bool_compare_and_swap(&s_fluid[i].ea, 0u, ea)) return i;
    return -1;
}

/* rows [r0, r1) of a grid's cells that are not all `rest` (each byte pair): row[], and whether any */
static int fl_rows(const uint8_t* cells, int r0, int r1, uint32_t rest, uint8_t* row)
{
    const vu z = vec_splats(rest);
    int any = 0;
    for (int r = r0; r < r1; r++) {   /* 176 bytes a row, 11 vectors; the grid starts on a vector */
        const uint8_t* const p = cells + r * 176;
        nj_ahead(p, 512, 176, cells + r1 * 176);
        vu d = vec_xor((vu)vldx(p, 0), z);
        for (int i = 1; i < 11; i++) d = vec_or(d, vec_xor((vu)vldx(p, 16 * i), z));
        row[r] = (uint8_t)vec_any_ne(d, vec_splat_u32(0));
        any |= row[r];
    }
    return any;
}

/* 29 FluidBspline: the heights, times the wind map (256 wide, 8 bits) at each cell */
static void fl_coefs(const float* g, uint8_t* out)   /* the original's form */
{
    for (int z = 1; z < 86; z++) for (int x = 0; x < N; x++) {
        const float a = g[(z - 1) * N + x], b = g[z * N + x], c = g[(z + 1) * N + x], d = g[(z + 2) * N + x];
        float* const o = (float*)out + (z * N + x) * 4;
        o[0] = (d - a) / 6.0f + 0.5f * (b - c); o[1] = 0.5f * (a + c) - b; o[2] = 0.5f * (c - a); o[3] = (a + c) / 6.0f + b * (2.0f / 3.0f);
    }
}
int nj_fluid_bspline(const uint32_t* job, uint32_t desc)
{
    const grid_t* const g = (const grid_t*)IN(0);
    const uint8_t* const cells = CELLS(g);
    const uint8_t* const map = USERP(0x44);
    const uint32_t ea = USER(0x3C);
    const float inv = 1.0f / USERF(0x48), c = g->cell;
    float tmp[g_nj_compat ? N * N : 4] NJ_ALIGN;
    uint8_t* const o = g_nj_compat ? (uint8_t*)tmp : USERP(0x3C);
    const int at = fl_slot(ea, 1);
    if (at < 0) return 0;
    uint8_t* const live = s_fluid[at].row;
    s_fluid[at].any = (uint8_t)fl_rows(cells, 0, N, 0x80008000u, live);
    if (!s_fluid[at].any && !g_nj_compat) return 1;
    float ax[N] NJ_ALIGN, az[N] NJ_ALIGN, wx[N] NJ_ALIGN, a0[N] NJ_ALIGN, a1[N] NJ_ALIGN;
    int32_t iu[N] NJ_ALIGN;
    const nj_f4 p = { { g->x * inv, g->z * inv, c * inv, 0.0f } }, q = { { 1.0f, 253.0f, 509.0f, g->scale / 32768.0f / 255.0f } };
    const vf st = vsplt(p.v, 2), lo = vsplt(q.v, 0), hx = vsplt(q.v, 1), hz = vsplt(q.v, 2), k = vsplt(q.v, 3), four = vec_ctf(vec_splat_s32(4), 0);
    vf i4 = (vf){ 0.0f, 1.0f, 2.0f, 3.0f };
    for (int i = 0; i < NV; i++, i4 = vec_add(i4, four)) {
        const vf x = vec_min(vec_max(vma(i4, st, vsplt(p.v, 0)), lo), hx), z = vec_min(vec_max(vma(i4, st, vsplt(p.v, 1)), lo), hz);
        const vi ix = vec_cts(x, 0);
        vec_st(ix, 0, iu + 4 * i); vst(vec_sub(x, vec_ctf(ix, 0)), wx + 4 * i); vst(z, az + 4 * i);
    }
    (void)ax;
    int32_t iz[N] NJ_ALIGN;
    float fz[N] NJ_ALIGN;
    for (int i = 0; i < NV; i++) { const vf z = vld(az + 4 * i); const vi n = vec_cts(z, 0); vec_st(n, 0, iz + 4 * i); vst(vec_sub(z, vec_ctf(n, 0)), fz + 4 * i); }
    const float* const lut = nj_bytes();
    vf row[2][NV];
    int have[2] = { -1, -1 };
    const vu flip = vec_splats(0x80008000u);
    for (int z = 0; z < N; z++) {
        uint8_t* const w = o + z * GR;
        if (!live[z]) { nj_zero(w, GR); continue; }
        for (int n = 0; n < 2; n++) {
            const int m = iz[z] + n, s = m & 1;
            if (have[s] == m) continue;
            have[s] = m;
            const uint8_t* const t = map + m * 256;
            for (int i = 0; i < N; i++) { const uint32_t* const l = (const uint32_t*)lut; ((uint32_t*)a0)[i] = l[t[iu[i]]]; ((uint32_t*)a1)[i] = l[t[iu[i] + 1]]; }
            for (int i = 0; i < NV; i++) row[s][i] = vlerp(vld(a0 + 4 * i), vld(a1 + 4 * i), vld(wx + 4 * i));
        }
        const vf* const r0 = row[iz[z] & 1]; const vf* const r1 = row[(iz[z] + 1) & 1];
        const nj_f4 f = { { fz[z] } };
        const vf fr = vsplt(f.v, 0);
        const uint8_t* const h = cells + z * 176;
        for (int i = 0; i < NV; i += 2) {
            const vh v = (vh)vec_xor((vu)vldx(h, 8 * i), flip);
            vf a[2], b[2];
            a[0] = vec_ctf(vec_unpackh(v), 0); a[1] = vec_ctf(vec_unpackl(v), 0);
            K2(b[k] = vlerp(r0[i + k], r1[i + k], fr)); K2(a[k] = vmul(a[k], b[k]));
            { const vf kk = k; a[0] = vmul(a[0], kk); a[1] = vmul(a[1], kk); }
            K2(vstx(a[k], 16 * (i + k), w));
        }
    }
    if (g_nj_compat) fl_coefs(tmp, USERP(0x3C));
    return 1;
}

/* 7 DuneAddFluid: a tile's height from the three grids, each a cubic spline over its cells; none far from the player */
int nj_dune_add_fluid(const uint32_t* job, uint32_t desc)
{
    if (g_nj_compat) return 0;
    const nj_tile* const t = (const nj_tile*)IN(0);
    const uint8_t* const recs = IN(1);
    uint8_t* const o = (uint8_t*)(uintptr_t)t->h;
    nj_zero(o, HB);
    if (!((t->w70[0] >> 16) & 255u) || USER(0x44) > 2u) return 1;
    const float size = (float)t->size;
    for (int g = 0; g < 3; g++) {
        const float* const r = (const float*)(recs + 0x40 * g);
        const uint32_t* const ru = (const uint32_t*)r;
        if (!(r[4] > r[0]) || !(r[6] > r[2])) continue;   /* the original's test for a grid not placed yet */
        const uint8_t* const src = (const uint8_t*)(uintptr_t)ru[12];
        const int at = fl_slot(ru[12], 0);
        const uint8_t* const live = at >= 0 ? s_fluid[at].row : NULL;
        if (live && !s_fluid[at].any) continue;
        const float kk = 87.0f / (r[4] - r[0]);
        const nj_f4 p = { { (t->mn[0] - r[0]) * kk, (t->mn[2] - r[2]) * kk, size / 63.0f * kk, 84.0f } }, q = { { 1.0f / 6.0f, 2.0f / 3.0f, 0.5f, 1.0f } };
        const vf st = vsplt(p.v, 2), top = vsplt(p.v, 3), sixth = vsplt(q.v, 0), twoth = vsplt(q.v, 1), half = vsplt(q.v, 2), one = vsplt(q.v, 3), four = vec_ctf(vec_splat_s32(4), 0);
        int32_t ix[G] NJ_ALIGN, iz[G] NJ_ALIGN;
        vf wx[4][16];
        float wz[4][G] NJ_ALIGN;
        vf i4 = (vf){ 0.0f, 1.0f, 2.0f, 3.0f };
        for (int i = 0; i < 16; i++, i4 = vec_add(i4, four)) {
            for (int a = 0; a < 2; a++) {
                const vf x = vec_min(vec_max(vma(i4, st, a ? vsplt(p.v, 1) : vsplt(p.v, 0)), one), top);
                const vi n = vec_cts(x, 0);
                const vf f = vec_sub(x, vec_ctf(n, 0)), f2 = vmul(f, f), f3 = vmul(f2, f), e = vec_sub(one, f), e3 = vmul(vmul(e, e), e);
                const vf w0 = vmul(e3, sixth), w3 = vmul(f3, sixth), w1 = vma(f3, half, vec_sub(twoth, f2)), w2 = vec_sub(vec_sub(vec_sub(one, w0), w1), w3);
                if (a) { vec_st(n, 0, iz + 4 * i); vst(w0, wz[0] + 4 * i); vst(w1, wz[1] + 4 * i); vst(w2, wz[2] + 4 * i); vst(w3, wz[3] + 4 * i); }
                else { vec_st(n, 0, ix + 4 * i); wx[0][i] = w0; wx[1][i] = w1; wx[2][i] = w2; wx[3][i] = w3; }
            }
        }
        const int c0 = (ix[0] - 1) & ~3, c1 = ix[63] + 2;
        for (int y = 0; y < G; y++) {
            const int z = iz[y] - 1;
            if (live && !(live[z] | live[z + 1] | live[z + 2] | live[z + 3])) continue;
            float line[N + 8] NJ_ALIGN, s[4][G] NJ_ALIGN;
            const nj_f4 w = { { wz[0][y], wz[1][y], wz[2][y], wz[3][y] } };
            const vf z0 = vsplt(w.v, 0), z1 = vsplt(w.v, 1), z2 = vsplt(w.v, 2), z3 = vsplt(w.v, 3);
            const uint8_t* const b = src + z * GR;
            for (int x = c0; x <= c1; x += 8) {
                vf a[2];
                K2(a[k] = vmul(vldx(b, 4 * x + 16 * k), z0)); K2(a[k] = vma(vldx(b, 4 * x + 16 * k + GR), z1, a[k]));
                K2(a[k] = vma(vldx(b, 4 * x + 16 * k + 2 * GR), z2, a[k])); K2(a[k] = vma(vldx(b, 4 * x + 16 * k + 3 * GR), z3, a[k]));
                K2(vstx(a[k], 4 * x + 16 * k, (uint8_t*)line));
            }
            for (int i = 0; i < G; i++) {
                const uint32_t* const l = (const uint32_t*)line + ix[i];
                const uint32_t p0 = l[-1], p1 = l[0], p2 = l[1], p3 = l[2];
                ((uint32_t*)s[0])[i] = p0; ((uint32_t*)s[1])[i] = p1; ((uint32_t*)s[2])[i] = p2; ((uint32_t*)s[3])[i] = p3;
            }
            for (int i = 0; i < 16; i += 4) {
                vf a[4];
                K4(a[k] = vldx(o, y * ROW + 16 * (i + k))); K4(a[k] = vma(vld(s[0] + 4 * (i + k)), wx[0][i + k], a[k]));
                K4(a[k] = vma(vld(s[1] + 4 * (i + k)), wx[1][i + k], a[k])); K4(a[k] = vma(vld(s[2] + 4 * (i + k)), wx[2][i + k], a[k]));
                K4(a[k] = vma(vld(s[3] + 4 * (i + k)), wx[3][i + k], a[k])); K4(vstx(a[k], y * ROW + 16 * (i + k), o));
            }
        }
    }
    return 1;
}

/* where a tile's points fall in a grid */
typedef struct { const uint8_t* cells; float scale; uint8_t row[N]; int32_t ix[G] NJ_ALIGN, iz[G] NJ_ALIGN; float fz[G] NJ_ALIGN; vf fx[16]; vu in[16]; int c0, c1; } fl_at;
static int fl_place(fl_at* a, const grid_t* g, const nj_tile* t, uint32_t rest)
{
    const float w = 88.0f * g->cell;
    if (t->mn[0] > g->x + w || g->x > t->mx[0] || t->mn[2] > g->z + w || g->z > t->mx[2]) return 0;
    const float inv = 88.0f / (g->x + w - g->x), step = (t->mx[0] - t->mn[0]) / 63.0f;
    const nj_f4 p = { { t->mn[0], t->mn[2], step, inv } }, q = { { g->x, g->z } };
    const vf four = vec_ctf(vec_splat_s32(4), 0), st = vsplt(p.v, 2), k = vsplt(p.v, 3);
    const vi first = vec_splat_s32(1), last = vec_splats(84);
    vf i4 = (vf){ 0.0f, 1.0f, 2.0f, 3.0f };
    for (int i = 0; i < 16; i++, i4 = vec_add(i4, four)) {
        const vf x = vmul(vec_sub(vma(i4, st, vsplt(p.v, 0)), vsplt(q.v, 0)), k), z = vmul(vec_sub(vma(i4, st, vsplt(p.v, 1)), vsplt(q.v, 1)), k);
        const vi nx = vec_cts(x, 0), nz = vec_cts(z, 0);
        a->in[i] = vec_andc((vu)vec_cmpgt(nx, vec_splat_s32(0)), (vu)vec_cmpgt(nx, last));
        vec_st(vec_max(vec_min(nx, last), first), 0, a->ix + 4 * i); vec_st(nz, 0, a->iz + 4 * i);
        a->fx[i] = vec_sub(x, vec_ctf(nx, 0)); vst(vec_sub(z, vec_ctf(nz, 0)), a->fz + 4 * i);
    }
    int z0 = N, z1 = 0;
    for (int y = 0; y < G; y++) if (a->iz[y] >= 1 && a->iz[y] <= 84) { if (a->iz[y] < z0) z0 = a->iz[y]; if (a->iz[y] + 2 > z1) z1 = a->iz[y] + 2; }
    if (z1 <= z0) return 0;
    a->cells = CELLS(g); a->scale = g->scale; a->c0 = a->ix[0] & ~7; a->c1 = a->ix[63] + 1;
    return fl_rows(a->cells, z0, z1, rest, a->row);
}
NJ int fl_live(const fl_at* a, int y) { const int z = a->iz[y]; return z >= 1 && z <= 84 && (a->row[z] | a->row[z + 1]); }

/* 8 DuneAddFluidLoose: each point's height is taken from where the sand that is now there came from */
int nj_dune_add_loose(const uint32_t* job, uint32_t desc)
{
    uint8_t* const h = IN(0);
    const nj_tile* const t = (const nj_tile*)IN(1);
    fl_at H[3], D[3];
    int nh = 0, nd = 0;
    for (int g = 0; g < 3; g++) if (fl_place(&H[nh], (const grid_t*)IN(2 + g), t, 0x80008000u)) nh++;
    if (!nh) return 1;
    for (int g = 0; g < 3; g++) if (fl_place(&D[nd], (const grid_t*)USERP(0x5C + 8 * g), t, 0u)) nd++;
    if (!nd) return 1;
    uint8_t old[HB + 512] NJ_ALIGN;
    memcpy(old, h, HB); memset(old + HB, 0, 512);
    const nj_f4 c = { { USERF(0x7C) * USERF(0x78) * -86.0f, 63.0f } };
    const vf move = vsplt(c.v, 0), top = vsplt(c.v, 1), four = vec_ctf(vec_splat_s32(4), 0);
    const vu flip = vec_splats(0x80008000u), sign = vec_splats(0x80000000u);
    const vb la = (vb)(vu){ 0x00010203u, 0x08090A0Bu, 0x00010203u, 0x08090A0Bu }, lb = (vb)(vu){ 0x04050607u, 0x0C0D0E0Fu, 0x04050607u, 0x0C0D0E0Fu };
    for (int y = 0; y < G; y++) {
        int any = 0;
        vf s[16], dx[16], dz[16];
        float line[2][N + 8] NJ_ALIGN, e[4][G] NJ_ALIGN;
        for (int g = 0; g < nh; g++) {
            const fl_at* const a = &H[g];
            if (!fl_live(a, y)) continue;
            if (!any) for (int i = 0; i < 16; i++) s[i] = vzero();
            any = 1;
            const nj_f4 q = { { a->fz[y], a->scale / 32768.0f } };
            const vf f = vsplt(q.v, 0), k = vsplt(q.v, 1);
            const uint8_t* const p = a->cells + a->iz[y] * 176;
            for (int x = a->c0; x <= a->c1; x += 8) {
                const vh u = (vh)vec_xor((vu)vldx(p, 2 * x), flip), v = (vh)vec_xor((vu)vldx(p, 2 * x + 176), flip);
                const vf u0 = vec_ctf(vec_unpackh(u), 0), u1 = vec_ctf(vec_unpackl(u), 0), v0 = vec_ctf(vec_unpackh(v), 0), v1 = vec_ctf(vec_unpackl(v), 0);
                vst(vmul(vlerp(u0, v0, f), k), line[0] + x); vst(vmul(vlerp(u1, v1, f), k), line[0] + x + 4);
            }
            for (int i = 0; i < G; i++) { const uint32_t* const l = (const uint32_t*)line[0] + a->ix[i]; const uint32_t m = l[0], n = l[1]; ((uint32_t*)e[0])[i] = m; ((uint32_t*)e[1])[i] = n; }
            for (int i = 0; i < 16; i++) s[i] = vec_add(s[i], (vf)vec_and((vu)vlerp(vld(e[0] + 4 * i), vld(e[1] + 4 * i), a->fx[i]), a->in[i]));
        }
        if (!any) continue;
        any = 0;
        for (int g = 0; g < nd; g++) {
            const fl_at* const a = &D[g];
            if (!fl_live(a, y)) continue;
            if (!any) for (int i = 0; i < 16; i++) dx[i] = dz[i] = vzero();
            any = 1;
            const nj_f4 q = { { a->fz[y], a->scale * 10.0f } };
            const vf f = vsplt(q.v, 0), k = vsplt(q.v, 1);
            const uint8_t* const p = a->cells + a->iz[y] * 176;
            for (int x = a->c0; x <= a->c1; x += 8) {
                vf m[2][4];   /* z, x of eight cells, in this row and the next */
                for (int r = 0; r < 2; r++) {
                    const __vector signed char b = (__vector signed char)vldx(p, 2 * x + 176 * r);
                    const vh b0 = vec_unpackh(b), b1 = vec_unpackl(b);
                    m[r][0] = vec_ctf(vec_unpackh(b0), 7); m[r][1] = vec_ctf(vec_unpackl(b0), 7); m[r][2] = vec_ctf(vec_unpackh(b1), 7); m[r][3] = vec_ctf(vec_unpackl(b1), 7);
                    vf w[4];
                    for (int n = 0; n < 4; n++) w[n] = vmul(m[r][n], m[r][n]);
                    for (int n = 0; n < 4; n++) w[n] = vmul(w[n], w[n]);
                    for (int n = 0; n < 4; n++) m[r][n] = vec_sel(w[n], m[r][n], sign);
                }
                for (int n = 0; n < 4; n++) m[0][n] = vmul(vlerp(m[0][n], m[1][n], f), k);
                const vf z0 = vec_mergeh(m[0][0], m[0][1]), z1 = vec_mergel(m[0][0], m[0][1]), z2 = vec_mergeh(m[0][2], m[0][3]), z3 = vec_mergel(m[0][2], m[0][3]);
                vst(vec_mergeh(z0, z1), line[0] + x); vst(vec_mergel(z0, z1), line[1] + x); vst(vec_mergeh(z2, z3), line[0] + x + 4); vst(vec_mergel(z2, z3), line[1] + x + 4);
            }
            for (int i = 0; i < G; i++) {
                const uint32_t* const l = (const uint32_t*)line[0] + a->ix[i]; const uint32_t* const v = (const uint32_t*)line[1] + a->ix[i];
                const uint32_t m0 = l[0], m1 = l[1], n0 = v[0], n1 = v[1];
                ((uint32_t*)e[0])[i] = m0; ((uint32_t*)e[1])[i] = m1; ((uint32_t*)e[2])[i] = n0; ((uint32_t*)e[3])[i] = n1;
            }
            for (int i = 0; i < 16; i++) {   /* the original gives a group's points each other's fractions; so do we */
                const vf fa = vec_perm(a->fx[i], a->fx[i], la), fb = vec_perm(a->fx[i], a->fx[i], lb);
                const vu ia = vec_perm(a->in[i], a->in[i], la), ib = vec_perm(a->in[i], a->in[i], lb);
                dz[i] = vec_add(dz[i], (vf)vec_and((vu)vlerp(vld(e[0] + 4 * i), vld(e[1] + 4 * i), fb), ib));
                dx[i] = vec_add(dx[i], (vf)vec_and((vu)vlerp(vld(e[2] + 4 * i), vld(e[3] + 4 * i), fa), ia));
            }
        }
        if (!any) continue;
        const nj_f4 yy = { { (float)y } };
        const vf fy = vsplt(yy.v, 0);
        vf i4 = (vf){ 0.0f, 1.0f, 2.0f, 3.0f }, wx[16], wz[16];
        int32_t at[G] NJ_ALIGN;
        for (int i = 0; i < 16; i++, i4 = vec_add(i4, four)) {
            const vf m = vmul(s[i], move);
            const vf x = vec_min(vec_max(vma(m, dx[i], i4), vzero()), top), z = vec_min(vec_max(vma(m, dz[i], fy), vzero()), top);
            const vi nx = vec_cts(x, 0), nz = vec_cts(z, 0);
            wx[i] = vec_sub(x, vec_ctf(nx, 0)); wz[i] = vec_sub(z, vec_ctf(nz, 0));
            vec_st(vec_add(nx, vec_sl(nz, vec_splat_u32(6))), 0, at + 4 * i);
        }
        for (int i = 0; i < G; i++) {
            const uint32_t* const l = (const uint32_t*)old + at[i];
            const uint32_t m0 = l[0], m1 = l[1], n0 = l[64], n1 = l[65];
            ((uint32_t*)e[0])[i] = m0; ((uint32_t*)e[1])[i] = m1; ((uint32_t*)e[2])[i] = n0; ((uint32_t*)e[3])[i] = n1;
        }
        for (int i = 0; i < 16; i++) {
            const vf a = vlerp(vld(e[0] + 4 * i), vld(e[1] + 4 * i), wx[i]), b = vlerp(vld(e[2] + 4 * i), vld(e[3] + 4 * i), wx[i]);
            vstx(vlerp(a, b, wz[i]), y * ROW + 16 * i, h);
        }
    }
    return 1;
}
