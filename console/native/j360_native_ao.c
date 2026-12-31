/* journey360 (round 12): the dunes' shading maps (j360_native.h). A level's 3 x 3 tiles lie side by side in one grid of
 * 192 x 192 floats (GenLinBuff; tiles share their edge points, so each starts 63 on). GenAo takes how far each point
 * stands out from its eight neighbours, BlurAo smooths that twice, BlendLodAo blends it into the coarser level's. */
#include "j360_native.h"

enum { W = 192, WROW = W * 4, WV = W / 4 };

/* 20 GenLinBuff: a tile's heights into its place in the level's grid */
int nj_gen_lin_buff(const uint32_t* job, uint32_t desc)
{
    const nj_tile* const t = (const nj_tile*)IN(0);
    const uint32_t n = USER(0x54), id = USER(0x44), w = USER(0x5C);
    const uint8_t* const h = IN(1);
    const nj_tile *me = NULL, *right = NULL;
    uint32_t first = ~0u;
    for (uint32_t i = 0; i < n; i++) {
        if (t[i].idx < first) first = t[i].idx;
        if (t[i].idx == id) me = t + i;
        if (t[i].idx == id + 1u) right = t + i;
    }
    if (!me || !w) return 0;
    const uint32_t row = (id - first) / w, col = (id - first) % w;
    if (row > 2 || col > 2) return 0;
    uint8_t* const o = USERP(0x4C) + (row * 63 * 3 + col) * 256;
    const uint8_t* const g = col == 1 && right ? (const uint8_t*)(uintptr_t)right->h : h;
    const int rows = row == 2 ? 64 : 63, valid = me->w70[0] >> 24;
    const vf none = (vf)vec_splats(0xE0AD78EBu);
    for (int y = 0; y < rows; y++) {
        const uint8_t* const p = h + y * 256;
        uint8_t* const q = o + y * WROW;
        nj_ahead(p, 512, 256, h + 0x4000); nj_ahead(q, 2 * WROW, 256, o + rows * WROW);
        if (valid && col == 1) nj_ahead(g + y * 256, 512, 1, g + 0x4000);
        vf v[17];
        if (!valid) { for (int i = 0; i < 16; i++) vstx(none, 16 * i, q); continue; }
        for (int i = 0; i < 16; i += 4) K4(v[i + k] = vldx(p, 16 * (i + k)));
        if (col == 0) { for (int i = 0; i < 16; i += 4) K4(vstx(v[i + k], 16 * (i + k), q)); continue; }
        const vf e = vldx(g + y * 256, 0);
        if (col == 1) { for (int i = 0; i < 15; i++) vstx(vsl4(v[i], v[i + 1]), 16 * i, q); }
        else for (int i = 0; i < 15; i++) vstx(vec_sld(v[i], v[i + 1], 8), 16 * i, q);
        /* the last: 61, 62, 63 and the next tile's second point (in the last tile that column is not used) */
        vstx(vsl4(v[15], vsplt(e, 1)), 240, q);
    }
    return 1;
}

/* 17 GenAo */
int nj_gen_ao(const uint32_t* job, uint32_t desc)
{
    const uint8_t* const in = IN(0);
    uint8_t* const o = USERP(0x3C);
    const int rows = (int)(INSZ(0) / WROW) - 2;
    float p3 = 1.0f;
    for (uint32_t i = 0; i < USER(0x44); i++) p3 *= 3.0f;
    const nj_f4 p = { { 1.0f / p3, 0.70710677f / p3, 0.32f, 4.0f } };
    const vf a = vsplt(p.v, 0), b = vsplt(p.v, 1), hi = vsplt(p.v, 2), lo = vec_sub(vzero(), hi), four = vsplt(p.v, 3);
    for (int y = 0; y < rows; y++) {
        const uint8_t *u = in + y * WROW, *c = u + WROW, *d = c + WROW;
        uint8_t* const q = o + y * WROW;
        nj_ahead(d, 2 * WROW, WROW, in + (rows + 2) * WROW); nj_clear(q, WROW, o + rows * WROW);
        vstx(vzero(), 0, q);
        vf u0 = vldx(u, 0), u1 = vldx(u, 16), c0 = vldx(c, 0), c1 = vldx(c, 16), d0 = vldx(d, 0), d1 = vldx(d, 16);
        for (int i = 1; i < 46; i += 3) {   /* 45 vectors; the last two of a row are left 0 */
#define K3(...) do { { enum { k = 0 }; __VA_ARGS__; } { enum { k = 1 }; __VA_ARGS__; } { enum { k = 2 }; __VA_ARGS__; } } while (0)
            vf uu[5], cc[5], dd[5], s[3], x[3], f[3];
            uu[0] = u0; uu[1] = u1; cc[0] = c0; cc[1] = c1; dd[0] = d0; dd[1] = d1;
            K3(uu[k + 2] = vldx(u, 16 * (i + k) + 16)); K3(cc[k + 2] = vldx(c, 16 * (i + k) + 16)); K3(dd[k + 2] = vldx(d, 16 * (i + k) + 16));
            u0 = uu[3]; u1 = uu[4]; c0 = cc[3]; c1 = cc[4]; d0 = dd[3]; d1 = dd[4];
            K3(f[k] = vmul(cc[k + 1], four));
            K3(s[k] = vec_add(vec_add(uu[k + 1], dd[k + 1]), vec_add(vsr4(cc[k], cc[k + 1]), vsl4(cc[k + 1], cc[k + 2]))));
            K3(x[k] = vec_add(vec_add(vsr4(uu[k], uu[k + 1]), vsl4(uu[k + 1], uu[k + 2])),
                              vec_add(vsr4(dd[k], dd[k + 1]), vsl4(dd[k + 1], dd[k + 2]))));
            K3(s[k] = vmul(vec_sub(f[k], s[k]), a)); K3(x[k] = vec_sub(f[k], x[k]));
            K3(s[k] = vma(x[k], b, s[k])); K3(s[k] = vec_min(vec_max(s[k], lo), hi));
            K3(vstx(s[k], 16 * (i + k), q));
        }
        vstx(vzero(), 16 * 46, q); vstx(vzero(), 16 * 47, q);
    }
    return 1;
}

/* 16 BlurAo: each point the average of itself and its four neighbours */
int nj_blur_ao(const uint32_t* job, uint32_t desc)
{
    const uint8_t* const in = IN(0);
    uint8_t* const o = USERP(0x3C);
    const int rows = (int)(INSZ(0) / WROW) - 2;
    const vf f = (vf)vec_splats(0x3E4CCCCCu), one = vec_ctf(vec_splat_s32(-1), 0);
    for (int y = 0; y < rows; y++) {
        const uint8_t *u = in + y * WROW, *c = u + WROW, *d = c + WROW;
        uint8_t* const q = o + y * WROW;
        nj_ahead(d, 2 * WROW, WROW, in + (rows + 2) * WROW); nj_clear(q, WROW, o + rows * WROW);
        vstx(one, 0, q);
        vf c0 = vldx(c, 0), c1 = vldx(c, 16);
        for (int i = 1; i < 47; i += 2) {
            vf cc[4], s[2], t[2];
            cc[0] = c0; cc[1] = c1; K2(cc[k + 2] = vldx(c, 16 * (i + k) + 16)); c0 = cc[2]; c1 = cc[3];
            K2(s[k] = vec_add(vldx(u, 16 * (i + k)), vldx(d, 16 * (i + k))));
            K2(t[k] = vec_add(vsr4(cc[k], cc[k + 1]), vsl4(cc[k + 1], cc[k + 2])));
            K2(s[k] = vec_add(s[k], cc[k + 1])); K2(s[k] = vmul(vec_add(s[k], t[k]), f)); K2(vstx(s[k], 16 * (i + k), q));
        }
        vstx(one, 16 * 47, q);
    }
    return 1;
}

/* 14 BlendLodAo: 16 rows of a level's map towards the coarser level's with distance */
int nj_blend_lod_ao(const uint32_t* job, uint32_t desc)
{
    const nj_cfg* const c = (const nj_cfg*)IN(0);
    const nj_tile* const t = (const nj_tile*)IN(2); const nj_tile* const pt = (const nj_tile*)IN(3);
    const uint8_t* const in = IN(1);
    uint8_t* const o = USERP(0x54); const uint8_t* const up = USERP(0x5C);
    const int rows = (int)USER(0x64), start = (int)USER(0x6C);
    const float size = (float)t->size, step = size / 63.0f, scale = 21.0f / size;
    const float s2 = size / c->w70[1] * 0.79999995f * (size / c->w70[1]), d1 = s2 * c->w60[2], d2 = s2 * c->w60[3];
    const nj_f4 p = { { t->mn[0], step, pt->mn[0], scale } }, e = { { c->eye[0], 1.0f / (d2 - d1) } };
    const vf x0 = vsplt(p.v, 0), st = vsplt(p.v, 1), px0 = vsplt(p.v, 2), sc = vsplt(p.v, 3), ex = vsplt(e.v, 0), rd = vsplt(e.v, 1);
    const vf four = vec_ctf(vec_splat_s32(4), 0);
    vf dx2[WV], f[WV], run[2][WV];
    vb p0[WV], p1[WV];
    int32_t ix[W] NJ_ALIGN;
    uint16_t at[WV];
    int have[2] = { -1, -1 };
    vf i4 = (vf){ 0.0f, 1.0f, 2.0f, 3.0f };
    for (int i = 0; i < WV; i++, i4 = vec_add(i4, four)) {
        const vf x = vma(i4, st, x0), d = vec_sub(x, ex), px = vmul(vec_sub(x, px0), sc);
        const vi n = vec_cts(vec_max(px, vzero()), 0);
        dx2[i] = vmul(d, d); f[i] = vec_sub(px, vec_ctf(n, 0));
        vec_st(n, 0, ix + 4 * i);
    }
    for (int i = 0; i < WV; i++) {
        const int b = ix[4 * i] & ~3;
        uint32_t w[8] NJ_ALIGN;
        for (int k = 0; k < 4; k++) {
            const int d = ix[4 * i + k] - b;
            if (d < 0 || d > 6) return 0;
            w[k] = 0x00010203u + 0x04040404u * (uint32_t)d; w[4 + k] = w[k] + 0x04040404u;
        }
        at[i] = (uint16_t)(b * 4);
        memcpy(&p0[i], w, 16); memcpy(&p1[i], w + 4, 16);
    }
    for (int y = 0; y < rows; y++) {
        const float z = t->mn[2] + step * (float)(start + y), ez = z - c->eye[2], pz = (z - pt->mn[2]) * scale;
        const int iz = pz > 0.0f ? (int)pz : 0;
        const nj_f4 q = { { ez * ez - d1, pz - (float)iz } };
        const vf dz = vsplt(q.v, 0), fz = vsplt(q.v, 1);
        const uint8_t* const g = in + y * WROW;
        uint8_t* const r = o + y * WROW;
        vf w[WV], any = vzero();
        for (int i = 0; i < WV; i += 4) {
            vf v[4];
            K4(v[k] = vmul(vec_add(dx2[i + k], dz), rd)); K4(v[k] = vclamp01(v[k])); K4(w[i + k] = v[k]);
            any = vec_max(any, vec_max(vec_max(v[0], v[1]), vec_max(v[2], v[3])));
        }
        if (!vec_any_gt(any, vzero())) { if (g != r) memcpy(r, g, WROW); continue; }
        for (int s = 0; s < 2; s++) {
            const int zz = iz + s, m = zz & 1;
            if (have[m] == zz) continue;
            have[m] = zz;
            const uint8_t* const a = up + zz * WROW;
            nj_ahead(a, WROW, WROW, up + W * WROW);
            for (int i = 0; i < WV; i += 4) {
                vf a0[4], a1[4];
                K4(const vf s0 = vldx(a, at[i + k]), s1 = vldx(a, at[i + k] + 16); a0[k] = vec_perm(s0, s1, p0[i + k]); a1[k] = vec_perm(s0, s1, p1[i + k]));
                K4(a1[k] = vec_sub(a1[k], a0[k])); K4(run[m][i + k] = vma(a1[k], f[i + k], a0[k]));
            }
        }
        const vf* const ra = run[iz & 1]; const vf* const rb = run[(iz + 1) & 1];
        nj_ahead(g, WROW, WROW, in + rows * WROW);
        for (int i = 0; i < WV; i += 4) {
            vf v[4], h[4];
            K4(v[k] = vec_sub(rb[i + k], ra[i + k])); K4(v[k] = vma(v[k], fz, ra[i + k])); K4(h[k] = vldx(g, 16 * (i + k)));
            K4(v[k] = vec_sub(v[k], h[k])); K4(v[k] = vma(v[k], w[i + k], h[k])); K4(vstx(v[k], 16 * (i + k), r));
        }
    }
    return 1;
}

/* 23 GenTex: a tile's 64 x 64 part of the grid as a texture, smoothed (the cubic spline at its own points: 1 4 1 each
 * way); outside the grid it is 0. The shade is a texel's first byte; the others are not used. */
NJ void nj_tex_rows(const uint8_t* at, uint8_t* o, int row, const int col)
{
    enum { TB = 0x4000 };
    const nj_f4 p = { { 255.0f / (0.64f * 36.0f), 127.5f, 255.0f, 4.0f } };
    const vf k36 = vsplt(p.v, 0), mid = vsplt(p.v, 1), top = vsplt(p.v, 2), four = vsplt(p.v, 3);
    const vu up24 = vec_splat_u32(-8);
    const uint8_t* const end = at + 191 * WROW;
    for (int y = 0; y < 64; y++) {
        const int r = 63 * row + y;
        const uint8_t* const c = at + r * WROW + (64 * col - 4) * 4;   /* from column -4, 60 or 124 */
        const uint8_t* const u = c - WROW; const uint8_t* const d = c + WROW;
        uint8_t* const q = o + y * 256;
        nj_ahead(d, WROW, 288, end); nj_clear(q, 256, o + TB);
        vf t[20];
        for (int i = 0; i < 20; i += 4) {
            vf a[4], b[4], e[4];
            K4(a[k] = r ? vldx(u, 16 * (i + k)) : vzero()); K4(b[k] = vldx(c, 16 * (i + k))); K4(e[k] = vldx(d, 16 * (i + k)));
            K4(a[k] = vec_add(a[k], e[k])); K4(t[i + k] = vma(b[k], four, a[k]));
        }
        if (!col) t[0] = vzero();
        for (int i = 0; i < 16; i += 4) {
            vf a[4], b[4], e[4]; vu x[4];
            if (col == 0) { K4(a[k] = vec_sld(t[i + k], t[i + k + 1], 12)); K4(b[k] = t[i + k + 1]); K4(e[k] = vec_sld(t[i + k + 1], t[i + k + 2], 4)); }
            else if (col == 1) { K4(a[k] = vec_sld(t[i + k], t[i + k + 1], 8)); K4(b[k] = vec_sld(t[i + k], t[i + k + 1], 12)); K4(e[k] = t[i + k + 1]); }
            else { K4(a[k] = vec_sld(t[i + k], t[i + k + 1], 4)); K4(b[k] = vec_sld(t[i + k], t[i + k + 1], 8)); K4(e[k] = vec_sld(t[i + k], t[i + k + 1], 12)); }
            K4(a[k] = vec_add(a[k], e[k])); K4(a[k] = vma(b[k], four, a[k]));
            K4(a[k] = vma(a[k], k36, mid)); K4(a[k] = vec_min(vec_max(a[k], vzero()), top));
            K4(x[k] = (vu)vec_cts(a[k], 0)); K4(x[k] = vec_sl(x[k], up24)); K4(vstx((vf)x[k], 16 * (i + k), q));
        }
    }
}
int nj_gen_tex(const uint32_t* job, uint32_t desc)
{
    const uint32_t first = USER(0x3C), id = USER(0x54), w = USER(0x5C);
    if (!w || id < first) return 0;
    const uint32_t row = (id - first) / w, col = (id - first) % w;
    if (row > 2 || col > 2) return 0;
    const uint8_t* const at = USERP(0x4C);
    uint8_t* const o = USERP(0x44);
    if (col == 0) nj_tex_rows(at, o, (int)row, 0); else if (col == 1) nj_tex_rows(at, o, (int)row, 1); else nj_tex_rows(at, o, (int)row, 2);
    return 1;
}
