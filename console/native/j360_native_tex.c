/* journey360 (round 12): the maps around the player made from the dune tiles (j360_native.h). */
#include "j360_native.h"

/* a dune level: 3 x 3 tiles, their heights in one grid (GenLinBuff) */
typedef struct { float mn[4], mx[4]; uint32_t dim[4], ea, pad[3]; } level_t;

/* 18 GenHmTex: a square map of heights, 256 x 256, row0 on: the finest level that has a point gives it; -1024 around the
 * edge. Once as floats, once less a base height as pairs of half floats for the RSX. */
enum { MW = 256, MV = 64, LW = 192, LROW = LW * 4 };
typedef struct { const uint8_t* at; float k, z0; int c0, c1, perm; vf f[MV]; vb p0[MV], p1[MV]; int at4[MV]; int32_t ix[MW] NJ_ALIGN; } hm_level;

NJ vf nj_half2(vf v)   /* a half float, twice */
{
    const vu s = (vu)v, a = vec_and(s, vec_splats(0x7FFFFFFFu));
    const vu shift13 = vec_splat_u32(13), sh16 = vec_splat_u32(-16);
    vu h = vec_sr(vec_sub(a, vec_splats(112u << 23)), shift13);
    h = vec_and(h, (vu)vec_cmpgt((vi)a, (vi)vec_splats((113u << 23) - 1u)));
    h = vec_sel(h, vec_splats(0x7C00u), (vu)vec_cmpgt((vi)a, (vi)vec_splats((143u << 23) - 1u)));
    h = vec_or(h, vec_and(vec_sr(s, sh16), vec_splats(0x8000u)));
    return (vf)vec_or(h, vec_sl(h, sh16));
}
int nj_gen_hm_tex(const uint32_t* job, uint32_t desc)
{
    const float* const in = (const float*)IN(0);
    const uint32_t* const inu = (const uint32_t*)in;
    const level_t* const lv = (const level_t*)IN(1);
    const int row0 = (int)USER(0x44), rows = (int)USER(0x4C), n = (int)USER(0x54);
    if (n < 1 || n > 4 || row0 < 0 || row0 + rows > MW) return 0;
    uint8_t* const o = (uint8_t*)(uintptr_t)inu[19] + row0 * 1024;
    uint8_t* const t = (uint8_t*)(uintptr_t)inu[16] + row0 * 1024;
    const uint8_t *const oe = o + rows * 1024, *const te = t + rows * 1024;
    const float step = in[12], x0 = in[8] + 0.5f * step, z0 = in[10];
    const vf four = vec_ctf(vec_splat_s32(4), 0), base = { in[20], in[20], in[20], in[20] };
    const vf edge = (vf){ -1024.0f, -1024.0f, -1024.0f, -1024.0f };
    static const uint32_t k_first[4] NJ_ALIGN = { ~0u, 0, 0, 0 }, k_last[4] NJ_ALIGN = { 0, 0, 0, ~0u };
    hm_level L[4];
    for (int i = 0; i < n; i++) {
        hm_level* const l = &L[i];
        l->at = NULL;
        if (!(lv[i].mx[0] > lv[i].mn[0]) || !(lv[i].mx[2] > lv[i].mn[2]) || lv[i].dim[0] != LW) continue;
        l->at = (const uint8_t*)(uintptr_t)lv[i].ea;
        l->k = 189.0f / (lv[i].mx[0] - lv[i].mn[0]); l->z0 = lv[i].mn[2];
        const nj_f4 p = { { (x0 - lv[i].mn[0]) * l->k, step * l->k } };
        const vf from = vsplt(p.v, 0), st = vsplt(p.v, 1);
        vf q = (vf){ 0.0f, 1.0f, 2.0f, 3.0f };
        for (int v = 0; v < MV; v++, q = vec_add(q, four)) {
            const vf u = vma(q, st, from);
            const vi iu = vec_cts(u, 0);
            vec_st(iu, 0, l->ix + 4 * v); l->f[v] = vec_sub(u, vec_ctf(iu, 0));
        }
        l->c0 = 0; l->c1 = MW;   /* the points from 1 to 188 of the grid */
        while (l->c0 < MW && l->ix[l->c0] < 1) l->c0++;
        while (l->c1 > l->c0 && l->ix[l->c1 - 1] > LW - 4) l->c1--;
        l->perm = step * l->k * 3.0f < 5.0f;
        for (int x = 0; x < MW; x++) if (x < l->c0 || x >= l->c1) l->ix[x] = l->c0 < MW ? l->ix[l->c0] : 0;
        if (l->perm) for (int v = 0; v < MV; v++) {
            int b = 1 << 20;
            for (int k = 0; k < 4; k++) if (4 * v + k >= l->c0 && 4 * v + k < l->c1 && l->ix[4 * v + k] < b) b = l->ix[4 * v + k];
            b = (b == 1 << 20 ? 0 : b) & ~3;
            uint32_t w[8] NJ_ALIGN;
            for (int k = 0; k < 4; k++) {
                int d = l->ix[4 * v + k] - b;
                if (4 * v + k < l->c0 || 4 * v + k >= l->c1) d = 0;
                w[k] = 0x00010203u + 0x04040404u * (uint32_t)d; w[4 + k] = w[k] + 0x04040404u;
            }
            l->p0[v] = vec_ld(0, (const unsigned char*)w); l->p1[v] = vec_ld(16, (const unsigned char*)w); l->at4[v] = b * 4;
        }
    }
    for (int y = 0; y < rows; y++) {
        const int Y = row0 + y;
        uint8_t* const q = o + y * 1024; uint8_t* const r = t + y * 1024;
        nj_clear(q, 1024, oe); nj_clear(r, 1024, te);
        vf line[MV];
        int c0[4], c1[4], first = -1;
        const float wz = z0 + step * ((float)Y + 0.5f);
        for (int i = 0; i < n; i++) {
            c0[i] = c1[i] = 0;
            if (!L[i].at) continue;
            const float v = (wz - L[i].z0) * L[i].k;
            if (v < 1.0f || !(v < (float)(LW - 3))) continue;
            c0[i] = L[i].c0; c1[i] = L[i].c1;
            if (first < 0) first = i;
        }
        /* coarse to fine, each only where the next does not cover it all */
        int from = n - 1;
        while (from > 0 && c1[from] <= c0[from]) from--;
        if (first < 0 || c0[from] > 0 || c1[from] < MW) for (int v = 0; v < MV; v++) line[v] = vzero();
        for (int i = n - 1; i >= 0; i--) {
            const hm_level* const l = &L[i];
            if (c1[i] <= c0[i]) continue;
            int h0 = MV, h1 = 0;   /* the vectors a finer level fills whole */
            for (int j = 0; j < i; j++) if (c1[j] > c0[j]) { const int a = (c0[j] + 3) >> 2, b = c1[j] >> 2; if (b - a > h1 - h0) { h0 = a; h1 = b; } }
            const float v = (wz - l->z0) * l->k;
            const int iv = (int)v;
            const nj_f4 fv = { { v - (float)iv } };
            const vf f = vsplt(fv.v, 0);
            const uint8_t* const a = l->at + iv * LROW;
            const int g0 = l->ix[c0[i]] & ~3, g1 = l->ix[c1[i] - 1] + 1;
            float row[LW + 8] NJ_ALIGN;
            nj_ahead(a, 2 * LROW, LROW, l->at + LW * LROW);
            for (int x = g0; x <= g1; x += 16) {
                vf s[4], d[4];
                K4(s[k] = vldx(a, 4 * x + 16 * k)); K4(d[k] = vldx(a, 4 * x + 16 * k + LROW));
                K4(s[k] = vlerp(s[k], d[k], f)); K4(if (x + 4 * k <= LW + 4) vst(s[k], row + x + 4 * k));
            }
            for (int x = c0[i] >> 2; x < (c1[i] + 3) >> 2; x++) {
                if (x >= h0 && x < h1) { x = h1 - 1; continue; }
                vf s, d;
                if (l->perm) {
                    const vf m = vldx(row, l->at4[x]), w = vldx(row, l->at4[x] + 16);
                    s = vec_perm(m, w, l->p0[x]); d = vec_perm(m, w, l->p1[x]);
                } else {
                    uint32_t e[8] NJ_ALIGN;
                    for (int k = 0; k < 4; k++) { const uint32_t* const c = (const uint32_t*)row + l->ix[4 * x + k]; const uint32_t c_0 = c[0], c_1 = c[1]; e[k] = c_0; e[4 + k] = c_1; }
                    s = vld(e); d = vld(e + 4);
                }
                s = vlerp(s, d, l->f[x]);
                if (4 * x < c0[i] || 4 * x + 4 > c1[i]) {   /* an end: only its own points */
                    uint32_t m[4] NJ_ALIGN;
                    for (int k = 0; k < 4; k++) m[k] = 4 * x + k >= c0[i] && 4 * x + k < c1[i] ? ~0u : 0u;
                    s = vec_sel(line[x], s, (vu)vld(m));
                }
                line[x] = s;
            }
        }
        if (Y == 0 || Y == MW - 1) for (int v = 0; v < MV; v++) line[v] = edge;
        line[0] = vec_sel(line[0], edge, (vu)vld(k_first)); line[MV - 1] = vec_sel(line[MV - 1], edge, (vu)vld(k_last));
        for (int v = 0; v < MV; v += 4) {
            vf h[4];
            K4(vstx(line[v + k], 16 * (v + k), q)); K4(h[k] = nj_half2(vec_sub(line[v + k], base))); K4(vstx(h[k], 16 * (v + k), r));
        }
    }
    return 1;
}

/* 26 SampleEnvColor: the light from the ground around the player, 256 x 256, eight rows a job: the level's colour map (a
 * texel for 2 x 2 m), lit by the sun and eight soft lights from all sides, square root of the light, 8 bits a colour; the
 * fourth byte is how edge-on the eye sees it. The sum of the colours goes to the job's own four floats. */
enum { MB = MV + 2 };
/* sRGB to light, a byte / 256 (the original raises to 2.4 through log and exp): within 0.1 of a step of the result */
#define ENV_POLY -0.13759587f, 0.56566203f, 0.53753423f, 0.03277269f, 0.00085395719f
typedef struct { vf x[MB], y[MB], z[MB]; } env_row;
NJ vf nj_rsqe(vf d) { return vcoarse(vec_rsqrte(d)); }   /* 12 bits do for a colour */

/* the unit normals of the triangles (c, c + 1, the one below c + 1) of a row of heights */
static void env_tri(env_row* o, const uint8_t* h)
{
    const uint8_t* const g = h + 1024;
    const vb off = vec_lvsl(0, h);
    const vf one = vone();
    vf a = vldx(h, 0), b = vldx(g, 0), h0 = vec_perm(a, vldx(h, 16), off);
    a = vldx(h, 16); b = vldx(g, 16);
    vf g0 = vec_perm(vldx(g, 0), b, off);
    for (int v = 0; v < MV; v += 4) {
        vf h1[4], g1[4], p[5], q[5], tx[4], tz[4], n[4];
        K4(p[k] = vldx(h, 16 * (v + k) + 32)); K4(q[k] = vldx(g, 16 * (v + k) + 32));
        h1[0] = vec_perm(a, p[0], off); g1[0] = vec_perm(b, q[0], off);
        h1[1] = vec_perm(p[0], p[1], off); g1[1] = vec_perm(q[0], q[1], off);
        h1[2] = vec_perm(p[1], p[2], off); g1[2] = vec_perm(q[1], q[2], off);
        h1[3] = vec_perm(p[2], p[3], off); g1[3] = vec_perm(q[2], q[3], off);
        a = p[3]; b = q[3];
        const vf s0 = vsl4(h0, h1[0]), s1 = vsl4(h1[0], h1[1]), s2 = vsl4(h1[1], h1[2]), s3 = vsl4(h1[2], h1[3]);
        tx[0] = vec_sub(h0, s0); tx[1] = vec_sub(h1[0], s1); tx[2] = vec_sub(h1[1], s2); tx[3] = vec_sub(h1[2], s3);
        tz[0] = vec_sub(s0, vsl4(g0, g1[0])); tz[1] = vec_sub(s1, vsl4(g1[0], g1[1]));
        tz[2] = vec_sub(s2, vsl4(g1[1], g1[2])); tz[3] = vec_sub(s3, vsl4(g1[2], g1[3]));
        h0 = h1[3]; g0 = g1[3];
        K4(n[k] = vma(tx[k], tx[k], one)); K4(n[k] = vma(tz[k], tz[k], n[k])); K4(n[k] = nj_rsqe(n[k]));
        K4(tx[k] = vmul(tx[k], n[k])); K4(tz[k] = vmul(tz[k], n[k]));
        K4(o->x[1 + v + k] = tx[k]); K4(o->y[1 + v + k] = n[k]); K4(o->z[1 + v + k] = tz[k]);
    }
}
/* a row of the colour map from texel ix on, as light, each texel twice; the fourth value is how much sun there is */
static void env_ground(vf* restrict r, vf* restrict g, vf* restrict b, vf* restrict s, const uint8_t* map, int ix, int iz)
{
    uint32_t tmp[136] NJ_ALIGN;
    const uint8_t* p = map + ((iz < 0 ? 0 : iz) * 256 + ix) * 4;
    if (ix < 0) {
        for (int i = 0; i < 136; i++) tmp[i] = ((const uint32_t*)p)[ix + i < 0 ? -ix : i];
        p = (const uint8_t*)tmp;
    }
    static const float k_c[8] NJ_ALIGN = { ENV_POLY, -0.25f, 10.0f };
    const vf c0 = vld(k_c), c1 = vld(k_c + 4);
    const vf p4 = vsplt(c0, 0), p3 = vsplt(c0, 1), p2 = vsplt(c0, 2), p1 = vsplt(c0, 3), p0 = vsplt(c1, 0), mq = vsplt(c1, 1), ten = vsplt(c1, 2);
    const vb off = vec_lvsl(0, p), z = (vb)vzero();
    static const uint8_t k_byte[4][16] NJ_ALIGN = {
        { 16, 16, 16, 0, 16, 16, 16, 4, 16, 16, 16, 8, 16, 16, 16, 12 }, { 16, 16, 16, 1, 16, 16, 16, 5, 16, 16, 16, 9, 16, 16, 16, 13 },
        { 16, 16, 16, 2, 16, 16, 16, 6, 16, 16, 16, 10, 16, 16, 16, 14 }, { 16, 16, 16, 3, 16, 16, 16, 7, 16, 16, 16, 11, 16, 16, 16, 15 } };
    const vb b0 = vec_ld(0, k_byte[0]), b1 = vec_ld(0, k_byte[1]), b2 = vec_ld(0, k_byte[2]), b3 = vec_ld(0, k_byte[3]);
    vb w = vec_ld(0, p);
    for (int i = 0; i < 33; i++) {
        const vb e = vec_ld(16 * i + 16, p), t = vec_perm(w, e, off);
        const vf x0 = vec_ctf((vu)vec_perm(t, z, b0), 8), x1 = vec_ctf((vu)vec_perm(t, z, b1), 8), x2 = vec_ctf((vu)vec_perm(t, z, b2), 8);
        vf y3 = vec_ctf((vu)vec_perm(t, z, b3), 8);
        w = e;
        vf y0 = vma(x0, p4, p3), y1 = vma(x1, p4, p3), y2 = vma(x2, p4, p3);
        y3 = vclamp01(vmul(vec_add(y3, mq), ten));
        y0 = vma(y0, x0, p2); y1 = vma(y1, x1, p2); y2 = vma(y2, x2, p2);
        y0 = vma(y0, x0, p1); y1 = vma(y1, x1, p1); y2 = vma(y2, x2, p1);
        y0 = vma(y0, x0, p0); y1 = vma(y1, x1, p0); y2 = vma(y2, x2, p0);
        r[2 * i] = vec_mergeh(y0, y0); r[2 * i + 1] = vec_mergel(y0, y0); g[2 * i] = vec_mergeh(y1, y1); g[2 * i + 1] = vec_mergel(y1, y1);
        b[2 * i] = vec_mergeh(y2, y2); b[2 * i + 1] = vec_mergel(y2, y2); s[2 * i] = vec_mergeh(y3, y3); s[2 * i + 1] = vec_mergel(y3, y3);
    }
}
int nj_sample_env_color(const uint32_t* job, uint32_t desc)
{
    const float* const lt = (const float*)IN(0);
    const float* const in = (const float*)IN(1);
    const uint32_t* const inu = (const uint32_t*)in;
    const int row0 = (int)USER(0x44), rows = (int)USER(0x4C);
    if (rows < 1 || row0 < 0 || row0 + rows > MW || in[12] != 1.0f || in[14] != 1.0f || USERF(0x60) != 2.0f) return 0;
    if (lt[4] != 0.0f || lt[5] != 1.0f || lt[6] != 0.0f || lt[8] != 0.0f || lt[9] != -1.0f || lt[10] != 0.0f) return 0;
    for (int i = 3; i < 9; i++) if (lt[4 * i + 1] != 0.0f) return 0;
    const uint8_t* const map = USERP(0x54);
    const uint8_t* const hm = (const uint8_t*)(uintptr_t)inu[19];
    uint8_t* const o = (uint8_t*)(uintptr_t)inu[18] + row0 * 1024;
    uint8_t* const t = (uint8_t*)(uintptr_t)inu[17] + row0 * 1024;
    const uint8_t *const oe = o + rows * 1024, *const te = t + rows * 1024;
    if ((((uintptr_t)o | (uintptr_t)t | (uintptr_t)USERP(0x5C)) & 15) != 0) return 0;

    /* the lights: 0.875 x direction (x, z), weight x colour */
    float kf[64] NJ_ALIGN;
    for (int i = 0; i < 8; i++) {
        const float *const d = lt + 4 * (i + 1), *const c = lt + 4 * (i + 10), w = lt[73 + i];
        float* const q = kf + 8 * i;
        q[0] = d[0] * 0.875f; q[1] = d[2] * 0.875f; q[2] = d[1] * 0.875f; q[3] = 0.125f; q[4] = c[0] * w; q[5] = c[1] * w; q[6] = c[2] * w; q[7] = 0.0f;
    }
    const nj_f4 k0 = { { lt[0] * 4.0f, lt[1] * 0.3f * 4.0f, lt[2] * 4.0f, lt[72] } };
    const nj_f4 k1 = { { 0.09f, 4.0f, 1.12f, 0.333f } };
    const nj_f4 k2 = { { 0.25f * in[4], 0.25f * in[5], 0.25f * in[6], 0.25f } };
    const nj_f4 k3 = { { 0.999f, 1e-12f, 0.0f, 0.0f } };
    const nj_f4 ke = { { in[0] - (in[8] + 0.5f), in[1], 0.0f, 0.0f } };
    vf A[8][2];
    for (int i = 0; i < 8; i++) { A[i][0] = vld(kf + 8 * i); A[i][1] = vld(kf + 8 * i + 4); }

    const float px = in[8] + 2.0f;
    const float fx = px * 0.5f;
    int ix = (int)fx; if ((float)ix > fx) ix--;
    const int odd = px - 2.0f * (float)ix >= 1.0f;
    env_row T[2] NJ_ALIGN;
    vf nx[MV], ny[MV], nz[MV], lr[MV], lg[MV], lb[MV], gr[MB + 2], gg[MB + 2], gb[MB + 2], gs[MB + 2];
    int have = -1, have_iz = -1 << 20, cur = 0;
    vf sum[4] = { vzero(), vzero(), vzero(), vzero() };
    const vb sh = odd ? vec_lvsl(4, (const uint8_t*)0) : vec_lvsl(0, (const uint8_t*)0);
    const vb first = (vb)(vu){ 0x08090A0Bu, 0x08090A0Bu, 0x08090A0Bu, 0x0C0D0E0Fu }, last = (vb)(vu){ 0x00010203u, 0x04050607u, 0x04050607u, 0x04050607u };

    for (int y = 0; y < rows; y++) {
        const int Y = row0 + y, j = Y < 2 ? 2 : Y > MW - 3 ? MW - 3 : Y;
        uint8_t* const q = o + y * 1024; uint8_t* const r = t + y * 1024;
        nj_clear(q, 1024, oe); nj_clear(r, 1024, te);
        if (have != j) {
            if (have != j - 1) env_tri(&T[cur], hm + (j - 1) * 1024);
            nj_ahead(hm + j * 1024, 2048, 1024, hm + MW * 1024);
            cur ^= 1; env_tri(&T[cur], hm + j * 1024);
            const env_row *const a = &T[cur], *const b = &T[cur ^ 1];
            have = j;
            for (int v = 0; v < MV; v += 4) {   /* a point's normal: of the three triangles around it that the original takes */
                vf X[4], Y_[4], Z[4], n[4];
                K4(X[k] = vsr4(vec_add(a->x[v + k], b->x[v + k]), vec_add(a->x[v + k + 1], b->x[v + k + 1])));
                K4(Y_[k] = vsr4(vec_add(a->y[v + k], b->y[v + k]), vec_add(a->y[v + k + 1], b->y[v + k + 1])));
                K4(Z[k] = vsr4(vec_add(a->z[v + k], b->z[v + k]), vec_add(a->z[v + k + 1], b->z[v + k + 1])));
                K4(X[k] = vec_add(X[k], a->x[v + k + 1])); K4(Y_[k] = vec_add(Y_[k], a->y[v + k + 1])); K4(Z[k] = vec_add(Z[k], a->z[v + k + 1]));
                K4(n[k] = vmul(X[k], X[k])); K4(n[k] = vma(Y_[k], Y_[k], n[k])); K4(n[k] = vma(Z[k], Z[k], n[k])); K4(n[k] = nj_rsqe(n[k]));
                K4(nx[v + k] = vmul(X[k], n[k])); K4(ny[v + k] = vmul(Y_[k], n[k])); K4(nz[v + k] = vmul(Z[k], n[k]));
            }
            nx[0] = vec_perm(nx[0], nx[0], first); ny[0] = vec_perm(ny[0], ny[0], first); nz[0] = vec_perm(nz[0], nz[0], first);
            nx[MV - 1] = vec_perm(nx[MV - 1], nx[MV - 1], last); ny[MV - 1] = vec_perm(ny[MV - 1], ny[MV - 1], last); nz[MV - 1] = vec_perm(nz[MV - 1], nz[MV - 1], last);
            /* the soft lights: 7/8 of the angle's cosine + 1/8, none below 0 */
            for (int v = 0; v < MV; v += 4) {
                const vf z = vzero();
                vf R[4], G[4], B[4], w[4], X[4], Z[4];
                {
                    const vf c = A[0][1], d = A[1][1], m = vsplt(A[0][0], 2), p = vsplt(A[0][0], 3);
                    vf n[4], u[4];
                    K4(n[k] = ny[v + k]); K4(w[k] = vma(n[k], m, p)); K4(u[k] = vnms(n[k], m, p)); K4(w[k] = vec_max(w[k], z)); K4(u[k] = vec_max(u[k], z));
                    K4(R[k] = vmul(w[k], vsplt(c, 0))); K4(G[k] = vmul(w[k], vsplt(c, 1))); K4(B[k] = vmul(w[k], vsplt(c, 2)));
                    K4(R[k] = vma(u[k], vsplt(d, 0), R[k])); K4(G[k] = vma(u[k], vsplt(d, 1), G[k])); K4(B[k] = vma(u[k], vsplt(d, 2), B[k]));
                }
                K4(X[k] = nx[v + k]); K4(Z[k] = nz[v + k]);
                for (int i = 2; i < 8; i++) {
                    const vf d = A[i][0], c = A[i][1];
                    const vf dx = vsplt(d, 0), dz = vsplt(d, 1), p = vsplt(d, 3), cr = vsplt(c, 0), cg = vsplt(c, 1), cb = vsplt(c, 2);
                    K4(w[k] = vma(X[k], dx, p)); K4(w[k] = vma(Z[k], dz, w[k])); K4(w[k] = vec_max(w[k], z));
                    K4(R[k] = vma(w[k], cr, R[k])); K4(G[k] = vma(w[k], cg, G[k])); K4(B[k] = vma(w[k], cb, B[k]));
                }
                K4(lr[v + k] = R[k]); K4(lg[v + k] = G[k]); K4(lb[v + k] = B[k]);
            }
        }
        const float wz = in[10] + 2.0f + (float)Y, fz = wz * 0.5f;
        int iz = (int)fz; if ((float)iz > fz) iz--;
        if (iz != have_iz) { env_ground(gr, gg, gb, gs, map, ix, iz); have_iz = iz; }

        const nj_f4 ez = { { in[2] - (in[10] + 0.5f + (float)Y) } };
        const vf vez = vsplt(ez.v, 0), zz = vmul(vez, vez), ey = vsplt(ke.v, 1);
        const vf one = vone(), z = vzero(), two = vec_ctf(vec_splat_s32(2), 0), four = vec_ctf(vec_splat_s32(4), 0);
        vf ex = vec_sub(vsplt(ke.v, 0), (vf){ 0.0f, 1.0f, 2.0f, 3.0f });
        const uint8_t* const h = hm + Y * 1024;
        const vb ho = vec_lvsl(0, h);
        vf hw = vldx(h, 0);
        for (int v = 0; v < MV; v += 2) {
            vf H[2], E[2], L[2], D[2], F[2], S[2], R[2], G[2], B[2];
            const vf p0 = vldx(h, 16 * v + 16), p1 = vldx(h, 16 * v + 32);
            H[0] = vec_perm(hw, p0, ho); H[1] = vec_perm(p0, p1, ho); hw = p1;
            E[0] = ex; E[1] = vec_sub(ex, four); ex = vec_sub(E[1], four);
            K2(H[k] = vec_sub(ey, H[k]));
            K2(L[k] = vma(E[k], E[k], zz)); K2(L[k] = vma(H[k], H[k], L[k])); K2(L[k] = nj_rsqe(L[k]));
            K2(D[k] = vmul(E[k], nx[v + k])); K2(D[k] = vma(H[k], ny[v + k], D[k])); K2(D[k] = vma(vez, nz[v + k], D[k])); K2(D[k] = vmul(D[k], L[k]));
            K2(D[k] = vec_nmsub(vec_abs(D[k]), vsplt(k1.v, 1), vsplt(k1.v, 2))); K2(D[k] = vec_min(vec_max(D[k], z), one));   /* edge-on */
            K2(F[k] = vmul(ny[v + k], ny[v + k])); K2(L[k] = vmul(nx[v + k], nx[v + k])); K2(F[k] = vma(F[k], vsplt(k1.v, 0), L[k]));
            K2(F[k] = vma(nz[v + k], nz[v + k], F[k])); K2(F[k] = nj_rsqe(F[k]));
            K2(S[k] = vmul(nx[v + k], vsplt(k0.v, 0))); K2(S[k] = vma(ny[v + k], vsplt(k0.v, 1), S[k])); K2(S[k] = vma(nz[v + k], vsplt(k0.v, 2), S[k]));
            K2(S[k] = vmul(S[k], F[k])); K2(S[k] = vec_min(vec_max(S[k], z), one)); K2(S[k] = vmul(S[k], vsplt(k0.v, 3)));   /* the sun */
            K2(S[k] = vmul(S[k], vec_perm(gs[v + k], gs[v + k + 1], sh)));
            K2(F[k] = vma(D[k], vsplt(k1.v, 3), one));
            K2(R[k] = vmul(vec_perm(gr[v + k], gr[v + k + 1], sh), F[k])); K2(G[k] = vmul(vec_perm(gg[v + k], gg[v + k + 1], sh), F[k])); K2(B[k] = vmul(vec_perm(gb[v + k], gb[v + k + 1], sh), F[k]));
            K2(E[k] = vmul(lr[v + k], vsplt(k2.v, 3))); K2(H[k] = vmul(lg[v + k], vsplt(k2.v, 3))); K2(L[k] = vmul(lb[v + k], vsplt(k2.v, 3)));
            K2(E[k] = vma(S[k], vsplt(k2.v, 0), E[k])); K2(H[k] = vma(S[k], vsplt(k2.v, 1), H[k])); K2(L[k] = vma(S[k], vsplt(k2.v, 2), L[k]));
            K2(R[k] = vmul(R[k], E[k])); K2(G[k] = vmul(G[k], H[k])); K2(B[k] = vmul(B[k], L[k]));
            sum[0] = vec_add(sum[0], vec_add(R[0], R[1])); sum[1] = vec_add(sum[1], vec_add(G[0], G[1])); sum[2] = vec_add(sum[2], vec_add(B[0], B[1])); sum[3] = vec_add(sum[3], two);
            const vf top = vsplt(k3.v, 0), low = vsplt(k3.v, 1);
            K2(R[k] = vec_max(vec_min(R[k], top), low)); K2(G[k] = vec_max(vec_min(G[k], top), low)); K2(B[k] = vec_max(vec_min(B[k], top), low));
            K2(E[k] = nj_rsqe(R[k])); K2(H[k] = nj_rsqe(G[k])); K2(L[k] = nj_rsqe(B[k]));
            K2(R[k] = vmul(R[k], E[k])); K2(G[k] = vmul(G[k], H[k])); K2(B[k] = vmul(B[k], L[k]));   /* 1.0 is 256: the byte is 0 then, as it is in the original */
            const vb pa = (vb)(vu){ 0x03130313u, 0x07170717u, 0x0B1B0B1Bu, 0x0F1F0F1Fu }, pb = (vb)(vu){ 0x00011011u, 0x04051415u, 0x08091819u, 0x0C0D1C1Du };
            K2(const vb rg = vec_perm((vb)vec_ctu(R[k], 8), (vb)vec_ctu(G[k], 8), pa); const vb ba = vec_perm((vb)vec_ctu(B[k], 8), (vb)vec_ctu(D[k], 8), pa);
               const vf w = (vf)vec_perm(rg, ba, pb); vstx(w, 16 * (v + k), q); vstx(w, 16 * (v + k), r));
        }
    }
    const vf c4 = vec_ctf(vec_splat_s32(4), 0);   /* the colours above carry the 1/4 of the result */
    vf s0 = vmul(sum[0], c4), s1 = vmul(sum[1], c4), s2 = vmul(sum[2], c4), s3 = sum[3];
    NJ_TRANSPOSE(s0, s1, s2, s3);
    vst(vec_add(vec_add(s0, s1), vec_add(s2, s3)), USERP(0x5C));
    return 1;
}
