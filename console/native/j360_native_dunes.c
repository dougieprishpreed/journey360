/* journey360 (round 12): the dune tiles' jobs (j360_native.h). A tile is 64 x 64 points; the levels of detail are blocks
 * of 3 x 3 tiles, each three times the size of the last. In a frame, for every tile: the wind moves sand between points
 * (DuneSim) and the result joins the heights; ripples and tracks are added (GenOffsets, DuneAddFluid); the heights
 * blend into the coarser level's with distance (BlendLodPos); normals follow (GenNorms, BlendBorderNorms where tiles
 * meet, BlendLodNorms); then the vertices (GenVerts).
 *
 * Two forms differ from the original's (g_nj_compat puts them back): a normal's x, y, z lie in groups of four points,
 * xxxx yyyy zzzz, 48 bytes a group in place of 64; and the positions BlendLodPos wrote for GenVerts to read again and
 * complete are made in GenVerts, once. Only these jobs read either. */
#include "j360_native.h"

enum { G = 64, ROW = 256, HB = 0x4000, NROW = 768, NB = 0xC000, VB = 0x10000 };

/* where a side's 64 points lie: min + step * i, the last one exactly at the far side */
NJ void nj_axis(float* x, float mn, float size)
{
    const nj_f4 p = { { mn, size / 63.0f } };
    const vf o = vsplt(p.v, 0), s = vsplt(p.v, 1), four = vec_ctf(vec_splat_s32(4), 0);
    vf i = (vf){ 0.0f, 1.0f, 2.0f, 3.0f };
    for (int k = 0; k < 16; k++, i = vec_add(i, four)) vst(vma(i, s, o), x + 4 * k);
    x[63] = mn + size;
}

/* the original's normals (x, y, z, 0 a point) to groups of four and back, in place */
static void nj_n_pack(uint8_t* n)
{
    for (int i = 0; i < 1024; i++) {
        vf a = vldx(n + i * 64, 0), b = vldx(n + i * 64, 16), c = vldx(n + i * 64, 32), d = vldx(n + i * 64, 48);
        NJ_TRANSPOSE(a, b, c, d);
        vstx(a, 0, n + i * 48); vstx(b, 16, n + i * 48); vstx(c, 32, n + i * 48);
    }
}
static void nj_n_unpack(uint8_t* n)
{
    for (int i = 1023; i >= 0; i--) {
        vf a = vldx(n + i * 48, 0), b = vldx(n + i * 48, 16), c = vldx(n + i * 48, 32), d = vzero();
        NJ_TRANSPOSE(a, b, c, d);
        vstx(a, 0, n + i * 64); vstx(b, 16, n + i * 64); vstx(c, 32, n + i * 64); vstx(d, 48, n + i * 64);
    }
}
NJ void nj_n_put(uint8_t* n, int y, int x, const uint32_t* v, int stride /* words between v's components */)
{
    uint32_t* p;
    if (__builtin_expect(g_nj_compat, 0)) { p = (uint32_t*)(n + y * 1024 + x * 16); p[0] = v[0]; p[1] = v[stride]; p[2] = v[2 * stride]; p[3] = 0; return; }
    p = (uint32_t*)(n + y * NROW + (x >> 2) * 48) + (x & 3);
    p[0] = v[0]; p[4] = v[stride]; p[8] = v[2 * stride];
}

/* 10 AddPosDiffs: the heights the wind moved join the heights */
int nj_add_pos_diffs(const uint32_t* job, uint32_t desc)
{
    const uint8_t *a = IN(1), *b = IN(2);
    uint8_t* const o = USERP(0x4C);
    for (int y = 0; y < HB; y += ROW) {
        nj_ahead(a + y, 512, ROW, a + HB); nj_ahead(b + y, 512, ROW, b + HB);
        for (int x = y; x < y + ROW; x += 64) {
            vf p[4], q[4];
            K4(p[k] = vldx(a, x + 16 * k)); K4(q[k] = vldx(b, x + 16 * k));
            K4(p[k] = vec_add(p[k], q[k])); K4(vstx(p[k], x + 16 * k, o));
        }
    }
    return 1;
}

/* 27 DuneSim: each point hands sand to its right, lower right and lower neighbour where it is higher than them by more
 * than the angle of rest, and takes it where it is lower, as much as the wind map (256 wide, 8 bits) blows there */
int nj_dune_sim(const uint32_t* job, uint32_t desc)
{
    const nj_cfg* const c = (const nj_cfg*)IN(0);
    const nj_tile* const t = (const nj_tile*)IN(1);
    const uint8_t* const h = IN(2);
    const uint8_t* const map = USERP(0x4C);
    uint8_t* const o = (uint8_t*)(uintptr_t)t->h;
    const float size = (float)t->size, inv = 1.0f / USERF(0x50);
    const float* const s_lut = nj_bytes();
    float ax[G] NJ_ALIGN, az[G] NJ_ALIGN, u[G] NJ_ALIGN, v[G] NJ_ALIGN, a0[G] NJ_ALIGN, a1[G] NJ_ALIGN, wx[G] NJ_ALIGN, wz[G] NJ_ALIGN;
    int32_t iu[G] NJ_ALIGN, iv[G] NJ_ALIGN;
    vf row[2][16], fdp[16], fwp[16];
    nj_axis(ax, t->mn[0], size); nj_axis(az, t->mn[2], size);
    const float T = size / c->w70[1] * c->w60[1];
    const nj_f4 pr = { { c->w60[0] * c->w70[0] / 255.0f, T, inv, 1.0f / inv } }, pr2 = { { 253.0f / inv, 509.0f / inv } };
    const vf vk = vsplt(pr.v, 0), vT = vsplt(pr.v, 1), vi_ = vsplt(pr.v, 2), lo = vsplt(pr.v, 3), hx = vsplt(pr2.v, 0), hz = vsplt(pr2.v, 1);
    for (int i = 0; i < 16; i++) {   /* where each column and row of points falls on the map */
        const vf x = vmul(vi_, vec_min(vec_max(vld(ax + 4 * i), lo), hx)), z = vmul(vi_, vec_min(vec_max(vld(az + 4 * i), lo), hz));
        const vi ix = vec_cts(x, 0), iz = vec_cts(z, 0);
        vst(x, u + 4 * i); vst(z, v + 4 * i);
        vec_st(ix, 0, iu + 4 * i); vec_st(iz, 0, iv + 4 * i);
        vst(vec_sub(x, vec_ctf(ix, 0)), wx + 4 * i); vst(vec_sub(z, vec_ctf(iz, 0)), wz + 4 * i);
    }
    int have[2] = { -1, -1 };   /* the map's rows, brought to the tile's columns */
    for (int i = 0; i < 16; i++) fdp[i] = fwp[i] = vzero();
    for (int y = 0; y < G; y++) {
        const int z0 = iv[y];
        for (int q = 0; q < 2; q++) {
            const int z = z0 + q, w = z & 1;
            if (have[w] == z) continue;
            have[w] = z;
            const uint8_t* const m = map + z * 256;
            for (int i = 0; i < G; i++) { const uint32_t* const l = (const uint32_t*)s_lut; ((uint32_t*)a0)[i] = l[m[iu[i]]]; ((uint32_t*)a1)[i] = l[m[iu[i] + 1]]; }
            for (int i = 0; i < 16; i++) row[w][i] = vlerp(vld(a0 + 4 * i), vld(a1 + 4 * i), vld(wx + 4 * i));
        }
        const vf* const r0 = row[z0 & 1]; const vf* const r1 = row[(z0 + 1) & 1];
        const nj_f4 wv = { { wz[y] } };
        const vf w = vsplt(wv.v, 0);
        const uint8_t* const p = h + y * ROW; const uint8_t* const n = h + (y < 63 ? y + 1 : 63) * ROW;
        nj_ahead(n, 512, ROW, h + HB); nj_clear(o + y * ROW, ROW, o + HB);
        vf pr_ = vzero(), pd = vzero();   /* what came from the left: last lanes of the vector before */
        const vf ep = vsplt(vldx(p, 240), 3), en = vsplt(vldx(n, 240), 3);
        for (int i = 0; i < 16; i += 2) {
            vf hh[3], hn[3], a[2], d0[2], d1[2], d2[2], s0[2], s1[2], s2[2], in0[2], in1[2], r[2];
            hh[0] = vldx(p, i * 16); hh[1] = vldx(p, i * 16 + 16); hh[2] = i < 14 ? vldx(p, i * 16 + 32) : ep;
            hn[0] = vldx(n, i * 16); hn[1] = vldx(n, i * 16 + 16); hn[2] = i < 14 ? vldx(n, i * 16 + 32) : en;
            K2(a[k] = vlerp(r0[i + k], r1[i + k], w));
            K2(d0[k] = vec_sub(hh[k], vsl4(hh[k], hh[k + 1])));
            K2(d1[k] = vec_sub(hh[k], vsl4(hn[k], hn[k + 1])));
            K2(d2[k] = vec_sub(hh[k], hn[k]));
            K2(a[k] = vmul(a[k], vk));
#define NJ_SOFT(d) vec_add(vec_max(vec_sub(d, vT), vzero()), vec_min(vec_add(d, vT), vzero()))
            K2(s0[k] = NJ_SOFT(d0[k])); K2(s1[k] = NJ_SOFT(d1[k])); K2(s2[k] = NJ_SOFT(d2[k]));
            K2(s0[k] = vmul(s0[k], a[k])); K2(s1[k] = vmul(s1[k], a[k])); K2(s2[k] = vmul(s2[k], a[k]));
            in0[0] = vsr4(pr_, s0[0]); in0[1] = vsr4(s0[0], s0[1]); pr_ = s0[1];
            in1[0] = vsr4(pd, fdp[i]); in1[1] = vsr4(fdp[i], fdp[i + 1]); pd = fdp[i + 1];
            K2(r[k] = vec_add(vec_add(in0[k], in1[k]), fwp[i + k]));
            K2(r[k] = vec_sub(r[k], vec_add(vec_add(s0[k], s1[k]), s2[k])));
            K2(vstx(r[k], (i + k) * 16, o + y * ROW));
            K2(fdp[i + k] = s1[k]); K2(fwp[i + k] = s2[k]);
        }
    }
    return 1;
}

/* 13 BlendBorderPos: neighbouring tiles share their edge: both take the average */
int nj_border_pos(const uint32_t* job, uint32_t desc)
{
    const nj_tile* const t = (const nj_tile*)IN(0);
    const uint32_t n = USER(0x3C), w = USER(0x44);
    for (uint32_t i = 0; i < n; i++) {
        const nj_tile *r = NULL, *b = NULL;
        for (uint32_t q = 0; q < n; q++) { if (t[q].idx == t[i].idx + 1u) r = t + q; else if (t[q].idx == t[i].idx + w) b = t + q; }
        float* const h = (float*)(uintptr_t)t[i].sim;
        if (r) {
            float* const g = (float*)(uintptr_t)r->sim;
            for (int y = 0; y < G; y += 4) {
                nj_ahead(h + y * G + 63, 2048, 1, h + G * G); nj_ahead(g + y * G, 2048, 1, g + G * G);
                nj_ahead(h + y * G + 127, 2048, 1, h + G * G); nj_ahead(g + y * G + G, 2048, 1, g + G * G);
                float a[4], c[4];
                K4(a[k] = h[(y + k) * G + 63]); K4(c[k] = g[(y + k) * G]);
                K4(a[k] = (a[k] + c[k]) * 0.5f); K4(h[(y + k) * G + 63] = a[k]); K4(g[(y + k) * G] = a[k]);
            }
        }
        if (b) {
            float* const g = (float*)(uintptr_t)b->sim;
            for (int x = 0; x < G; x += 4) {
                const vf m = vmul(vec_add(vld(h + 63 * G + x), vld(g + x)), vhalf());
                vst(m, h + 63 * G + x); vst(m, g + x);
            }
        }
    }
    return 1;
}

/* 22 GenOffsets: the heights are the dunes' and the tracks', less a rounded ring for each ripple under way */
int nj_gen_offsets(const uint32_t* job, uint32_t desc)
{
    typedef struct { float x, z, w0[4], width, reach, r, w1[3]; } ring_t;
    const nj_tile* const t = (const nj_tile*)IN(0);
    const uint32_t* const list = (const uint32_t*)IN(1);
    const nj_cfg* const c = (const nj_cfg*)IN(2);
    const uint8_t *a = IN(3), *b = IN(4);
    uint8_t* const o = (uint8_t*)(uintptr_t)t->h;
    const ring_t* const ring = (const ring_t*)(list + 4);
    const uint32_t n = list[0];
    const float size = (float)t->size, half = size * 0.5f, rad = size / 1.4142135f, amp = c->w70[2];
    const float cx = t->mn[0] + half, cy = t->mn[1], cz = t->mn[2] + half;
    float ax[G] NJ_ALIGN, az[G] NJ_ALIGN, rp[128][4] NJ_ALIGN, rq[128][4] NJ_ALIGN;
    int nr = 0;
    for (uint32_t i = 0; i < n && i < 128; i++) {
        const ring_t* const e = ring + i;
        const float r = e->r * 10.0f, dx = cx - e->x, dz = cz - e->z, d2 = dx * dx + cy * cy + dz * dz;
        const float in = r - e->width - rad, out = r + e->width + rad, i0 = in > 0.0f ? in : 0.0f;   /* width is halved, then doubled */
        if (i0 * i0 > d2 || !(out * out > d2)) continue;
        const float f = 1.0f - r / e->reach, f1 = f > 0.0f ? f : 0.0f, f2 = f1 < 1.0f ? f1 : 1.0f;
        const float ri = r - e->width > 0.0f ? r - e->width : 0.0f;
        if (!(f2 > 0.0f)) continue;
        rp[nr][0] = e->x; rp[nr][1] = e->z; rp[nr][2] = ri; rp[nr][3] = 1.0f / (r + e->width - ri);
        rq[nr][0] = f2 * 4.0f * amp;
        nr++;
    }
    if (nr) { nj_axis(ax, t->mn[0], size); nj_axis(az, t->mn[2], size); }
    for (int y = 0; y < G; y++) {
        nj_ahead(a + y * ROW, 512, ROW, a + HB); nj_ahead(b + y * ROW, 512, ROW, b + HB);
        if (!nr) {
            for (int x = y * ROW; x < y * ROW + ROW; x += 64) {
                vf p[4], q[4];
                K4(p[k] = vldx(a, x + 16 * k)); K4(q[k] = vldx(b, x + 16 * k));
                K4(p[k] = vec_add(p[k], q[k])); K4(vstx(p[k], x + 16 * k, o));
            }
            continue;
        }
        const vf z = vsplt(vldx(az + (y & ~3), 0), 0), z1 = vsplt(vldx(az + (y & ~3), 0), 1), z2 = vsplt(vldx(az + (y & ~3), 0), 2),
                 z3 = vsplt(vldx(az + (y & ~3), 0), 3), zz = (y & 3) == 0 ? z : (y & 3) == 1 ? z1 : (y & 3) == 2 ? z2 : z3;
        for (int x = 0; x < 16; x += 4) {
            vf s[4], d[4], e[4];
            K4(s[k] = vzero());
            for (int i = 0; i < nr; i++) {
                const vf p = vld(rp[i]), am = vsplt(vld(rq[i]), 0), in = vsplt(p, 2), rc = vsplt(p, 3);
                const vf dz = vec_sub(zz, vsplt(p, 1)), dz2 = vma(dz, dz, (vf){ 1e-20f, 1e-20f, 1e-20f, 1e-20f });
                K4(d[k] = vec_sub(vld(ax + 4 * (x + k)), vsplt(p, 0)));
                K4(d[k] = vma(d[k], d[k], dz2));
                K4(e[k] = vrsq(d[k]));
                K4(d[k] = vnms(d[k], e[k], in));              /* in - distance */
                K4(d[k] = vclamp01(vec_sub(vzero(), vmul(d[k], rc))));
                K4(d[k] = vnms(d[k], d[k], d[k]));            /* t - t^2 */
                K4(s[k] = vma(d[k], am, s[k]));
            }
            K4(d[k] = vldx(a, y * ROW + 16 * (x + k))); K4(e[k] = vldx(b, y * ROW + 16 * (x + k)));
            K4(d[k] = vec_sub(vec_add(d[k], e[k]), s[k])); K4(vstx(d[k], y * ROW + 16 * (x + k), o));
        }
    }
    return 1;
}

/* The coarser level's grid under a tile: for each group of four columns the vector it starts in and the shuffles that
 * pick the point at or before each column and the one after, and the way between. 0: too coarse a step for that. */
typedef struct { vb p0[16], p1[16]; vf f[16]; uint16_t at[16]; } nj_under;
NJ int nj_find_under(nj_under* u, const float* ax, float from, float scale)
{
    float g[G] NJ_ALIGN;
    int32_t ix[G] NJ_ALIGN;
    const nj_f4 p = { { from, scale, 62.0f } };
    const vf o = vsplt(p.v, 0), s = vsplt(p.v, 1), top = vsplt(p.v, 2);
    for (int i = 0; i < 16; i++) {
        const vf x = vmul(vec_sub(vld(ax + 4 * i), o), s), x0 = vec_min(vec_max(x, vzero()), top);
        const vi n = vec_cts(x0, 0);
        vec_st(n, 0, ix + 4 * i);
        u->f[i] = vec_sub(x, vec_ctf(n, 0));
    }
    for (int i = 0; i < 16; i++) {
        const int b = ix[4 * i] & ~3;
        uint32_t w[8] NJ_ALIGN;
        for (int k = 0; k < 4; k++) {
            const int d = ix[4 * i + k] - b;
            if (d < 0 || d > 6) return 0;
            w[k] = 0x00010203u + 0x04040404u * (uint32_t)d; w[4 + k] = w[k] + 0x04040404u;
        }
        u->at[i] = (uint16_t)(b * 4);
        memcpy(&u->p0[i], w, 16); memcpy(&u->p1[i], w + 4, 16);
    }
    return 1;
}
/* how far into the coarser level each point of a row is: 0 to 1 between two distances from the eye (squared). Returns
 * whether any point is in it at all. */
typedef struct { vf dx2[16]; float ez, d1, rd; } nj_lod;
NJ void nj_lod_begin(nj_lod* l, const nj_cfg* c, const float* ax, float size)
{
    const float s = size / c->w70[1], d1 = s * s * c->w60[2], d2 = s * s * c->w60[3];
    const nj_f4 p = { { c->eye[0] } };
    const vf ex = vsplt(p.v, 0);
    for (int i = 0; i < 16; i++) { const vf d = vec_sub(vld(ax + 4 * i), ex); l->dx2[i] = vmul(d, d); }
    l->ez = c->eye[2]; l->d1 = d1; l->rd = 1.0f / (d2 - d1);
}
NJ int nj_lod_row(const nj_lod* l, float z, vf* t)
{
    const nj_f4 p = { { (z - l->ez) * (z - l->ez) - l->d1, l->rd } };
    const vf o = vsplt(p.v, 0), r = vsplt(p.v, 1);
    vf any = vzero();
    for (int i = 0; i < 16; i += 4) {
        vf d[4];
        K4(d[k] = vec_add(l->dx2[i + k], o)); K4(d[k] = vmul(d[k], r)); K4(d[k] = vclamp01(d[k])); K4(t[i + k] = d[k]);
        any = vec_max(any, vec_max(vec_max(d[0], d[1]), vec_max(d[2], d[3])));
    }
    return vec_any_gt(any, vzero());
}

static void nj_verts(const nj_tile* t, const uint8_t* h, const uint8_t* n, uint8_t* o, int skirt);
/* whether a tile had a coarser one above it, BlendLodPos to GenVerts, by the tile's record */
static uint8_t s_above[256];
NJ uint8_t* nj_above(const nj_tile* t) { return &s_above[((uintptr_t)t >> 7) & 255u]; }

/* 15 BlendLodPos: heights towards the coarser level's (each of its squares two triangles) with distance. The coarsest
 * level's tiles have none above them and stay as they are. */
int nj_blend_lod_pos(const uint32_t* job, uint32_t desc)
{
    const nj_cfg* const c = (const nj_cfg*)IN(0);
    const nj_tile* const t = (const nj_tile*)IN(1);
    if (LISTN() >= 5) {
        const uint8_t* const up = IN(3);
        const nj_tile* const pt = (const nj_tile*)IN(4);
        uint8_t* const o = (uint8_t*)(uintptr_t)t->h;
        const float size = (float)t->size, scale = 63.0f / (float)pt->size;
        float ax[G] NJ_ALIGN, az[G] NJ_ALIGN;
        nj_under u; nj_lod l;
        vf w[16];
        nj_axis(ax, t->mn[0], size); nj_axis(az, t->mn[2], size);
        if (!nj_find_under(&u, ax, pt->mn[0], scale)) return 0;
        nj_lod_begin(&l, c, ax, size);
        for (int y = 0; y < G; y++) {
            if (!nj_lod_row(&l, az[y], w)) continue;
            const float pz = (az[y] - pt->mn[2]) * scale;
            const int iz = pz < 0.0f ? 0 : pz > 62.0f ? 62 : (int)pz;
            const nj_f4 fz_ = { { pz - (float)iz } };
            const vf fz = vsplt(fz_.v, 0), gz = vec_sub(vone(), fz);
            const uint8_t* const a = up + iz * ROW; const uint8_t* const b = a + ROW;
            uint8_t* const q = o + y * ROW;
            for (int i = 0; i < 16; i += 2) {
                vf a0[2], a1[2], b0[2], b1[2], l0[2], l1[2], v[2];
                K2(const vf s0 = vldx(a, u.at[i + k]), s1 = vldx(a, u.at[i + k] + 16); a0[k] = vec_perm(s0, s1, u.p0[i + k]); a1[k] = vec_perm(s0, s1, u.p1[i + k]));
                K2(const vf s0 = vldx(b, u.at[i + k]), s1 = vldx(b, u.at[i + k] + 16); b0[k] = vec_perm(s0, s1, u.p0[i + k]); b1[k] = vec_perm(s0, s1, u.p1[i + k]));
                /* the triangle with the square's upper right corner, or its lower left */
                K2(l0[k] = vlerp(a0[k], a1[k], u.f[i + k])); K2(l1[k] = vlerp(b0[k], b1[k], u.f[i + k]));
                K2(l0[k] = vma(fz, vec_sub(b1[k], a1[k]), l0[k])); K2(l1[k] = vma(gz, vec_sub(a0[k], b0[k]), l1[k]));
                K2(l0[k] = vsel(l1[k], l0[k], (vu)vec_cmpgt(u.f[i + k], fz)));
                K2(v[k] = vldx(q, 16 * (i + k))); K2(v[k] = vlerp(v[k], l0[k], w[i + k])); K2(vstx(v[k], 16 * (i + k), q));
            }
        }
    }
    *nj_above(t) = LISTN() >= 5;
    if (__builtin_expect(g_nj_compat, 0)) nj_verts(t, (const uint8_t*)(uintptr_t)t->h, NULL, (uint8_t*)(uintptr_t)t->verts, LISTN() >= 5);
    return 1;
}

/* 21 GenNorms: across each point, from its four neighbours. The tile's edges are BlendBorderNorms's; 0 till then. */
int nj_gen_norms(const uint32_t* job, uint32_t desc)
{
    const nj_tile* const t = (const nj_tile*)IN(0);
    const uint8_t* const h = IN(1);
    uint8_t* const n = (uint8_t*)(uintptr_t)t->n;
    const float s = 2.0f * (float)t->size / 63.0f;
    const nj_f4 p = { { s, s * s } };
    const vf ny = vsplt(p.v, 0), ny2 = vsplt(p.v, 1);
    nj_ahead(h, 0, 768, h + HB);
    nj_clear(n, NROW, n + NB); memset(n, 0, NROW);
    for (int y = 1; y < 63; y++) {
        const uint8_t* const c = h + y * ROW;
        uint8_t* const o = n + y * NROW;
        nj_ahead(c, 768, ROW, h + HB); nj_clear(o, NROW, n + NB);
        vf last = vzero(), cur = vldx(c, 0);
        for (int i = 0; i < 16; i += 4) {
            vf v[6], nx[4], nz[4], d[4], e[4];
            v[0] = last; v[1] = cur;
            K4(v[k + 2] = vldx(c, 16 * (i + k) + 16)); last = v[4]; cur = v[5];
            K4(nx[k] = vsr4(v[k], v[k + 1])); K4(d[k] = vsl4(v[k + 1], v[k + 2])); K4(nx[k] = vec_sub(nx[k], d[k]));
            K4(nz[k] = vldx(c, 16 * (i + k) - ROW)); K4(e[k] = vldx(c, 16 * (i + k) + ROW)); K4(nz[k] = vec_sub(nz[k], e[k]));
            K4(d[k] = vma(nx[k], nx[k], ny2)); K4(d[k] = vma(nz[k], nz[k], d[k])); K4(e[k] = vrsq(d[k]));
            K4(nx[k] = vmul(nx[k], e[k])); K4(nz[k] = vmul(nz[k], e[k])); K4(e[k] = vmul(ny, e[k]));
            K4(vstx(nx[k], 48 * (i + k), o)); K4(vstx(e[k], 48 * (i + k) + 16, o)); K4(vstx(nz[k], 48 * (i + k) + 32, o));
        }
        uint32_t* const q = (uint32_t*)o; uint32_t* const z = q + 15 * 12 + 3;
        q[0] = q[4] = q[8] = 0; z[0] = z[4] = z[8] = 0;
    }
    memset(n + 63 * NROW, 0, NROW);
    if (__builtin_expect(g_nj_compat, 0)) nj_n_unpack(n);
    return 1;
}

/* a run of normals from the slopes across (x) and along (z) */
NJ void nj_norm_run(float* x, float* y, float* z, float ny)
{
    const nj_f4 p = { { ny, ny * ny } };
    const vf vy = vsplt(p.v, 0), y2 = vsplt(p.v, 1);
    for (int i = 0; i < 16; i += 4) {
        vf a[4], b[4], d[4], e[4];
        K4(a[k] = vld(x + 4 * (i + k))); K4(b[k] = vld(z + 4 * (i + k)));
        K4(d[k] = vma(a[k], a[k], y2)); K4(d[k] = vma(b[k], b[k], d[k])); K4(e[k] = vrsq(d[k]));
        K4(a[k] = vmul(a[k], e[k])); K4(b[k] = vmul(b[k], e[k])); K4(e[k] = vmul(vy, e[k]));
        K4(vst(a[k], x + 4 * (i + k))); K4(vst(e[k], y + 4 * (i + k))); K4(vst(b[k], z + 4 * (i + k)));
    }
}
/* 12 BlendBorderNorms: the normals along the edges tiles share, from the heights on both sides */
int nj_border_norms(const uint32_t* job, uint32_t desc)
{
    const nj_tile* const t = (const nj_tile*)IN(0);
    const uint32_t n = USER(0x3C), w = USER(0x44);
    float v[3][G] NJ_ALIGN;
    for (uint32_t i = 0; i < n; i++) {
        const nj_tile *r = NULL, *b = NULL, *d = NULL;
        for (uint32_t q = 0; q < n; q++) {
            if (t[q].idx == t[i].idx + 1u) r = t + q;
            else if (t[q].idx == t[i].idx + w) b = t + q;
            else if (t[q].idx == t[i].idx + w + 1u) d = t + q;
        }
        const float* const h = (const float*)(uintptr_t)t[i].h;
        uint8_t* const nn = (uint8_t*)(uintptr_t)t[i].n;
        const float ny = 2.0f * (float)t[i].size / 63.0f;
        if (r) {
            const float* const g = (const float*)(uintptr_t)r->h;
            uint8_t* const rn = (uint8_t*)(uintptr_t)r->n;
            memset(v, 0, sizeof v);
            for (int y = 1; y < 63; y++) {
                nj_ahead(h + y * G + 63, 1024, 1, h + G * G); nj_ahead(g + y * G + 1, 1024, 1, g + G * G);
                v[0][y] = h[y * G + 62] - g[y * G + 1]; v[2][y] = h[y * G - 1] - h[y * G + G + 63];
            }
            nj_norm_run(v[0], v[1], v[2], ny);
            for (int y = 1; y < 63; y++) { nj_n_put(nn, y, 63, (const uint32_t*)&v[0][y], G); nj_n_put(rn, y, 0, (const uint32_t*)&v[0][y], G); }
        }
        if (b) {
            const float* const g = (const float*)(uintptr_t)b->h;
            uint8_t* const bn = (uint8_t*)(uintptr_t)b->n;
            memset(v, 0, sizeof v);
            for (int x = 1; x < 63; x++) { v[0][x] = h[63 * G + x - 1] - h[63 * G + x + 1]; v[2][x] = h[62 * G + x] - g[G + x]; }
            nj_norm_run(v[0], v[1], v[2], ny);
            for (int x = 1; x < 63; x++) { nj_n_put(nn, 63, x, (const uint32_t*)&v[0][x], G); nj_n_put(bn, 0, x, (const uint32_t*)&v[0][x], G); }
        }
        if (d && r && b) {
            const float* const g = (const float*)(uintptr_t)r->h; const float* const e = (const float*)(uintptr_t)b->h;
            memset(v, 0, sizeof v);
            v[0][0] = h[63 * G + 62] - g[63 * G + 1]; v[2][0] = h[62 * G + 63] - e[G + 63];
            nj_norm_run(v[0], v[1], v[2], ny);
            const uint32_t* const q = (const uint32_t*)&v[0][0];
            nj_n_put(nn, 63, 63, q, G); nj_n_put((uint8_t*)(uintptr_t)r->n, 63, 0, q, G);
            nj_n_put((uint8_t*)(uintptr_t)b->n, 0, 63, q, G); nj_n_put((uint8_t*)(uintptr_t)d->n, 0, 0, q, G);
        }
    }
    return 1;
}

/* 1 BlendLodNorms: normals towards the coarser level's with distance. Those of rows out of its reach are as GenNorms
 * and BlendBorderNorms left them, of unit length already. */
int nj_blend_lod_norms(const uint32_t* job, uint32_t desc)
{
    const nj_cfg* const c = (const nj_cfg*)IN(0);
    const nj_tile* const t = (const nj_tile*)IN(1);
    const nj_tile* const pt = (const nj_tile*)(uintptr_t)USER(0x54);
    uint8_t* const n = USERP(0x44); uint8_t* const up = USERP(0x5C);
    if (!pt) return 1;
    const float size = (float)t->size, scale = 63.0f / (float)pt->size;
    float ax[G] NJ_ALIGN, az[G] NJ_ALIGN;
    nj_under u; nj_lod l;
    vf w[16], run[2][16][3];   /* two of the coarser level's rows, at the tile's columns, of unit length */
    int have[2] = { -1, -1 };
    nj_axis(ax, t->mn[0], size); nj_axis(az, t->mn[2], size);
    if (!nj_find_under(&u, ax, pt->mn[0], scale)) return 0;
    /* on the coarser tile's far edge the original stops at the point before it (the edge itself may have no normal) */
    if ((ax[63] - pt->mn[0]) * scale > 62.9999f) ((float*)&u.f[15])[3] = 0.0f;
    if (__builtin_expect(g_nj_compat, 0)) { nj_n_pack(n); nj_n_pack(up); }
    nj_lod_begin(&l, c, ax, size);
    const vf tiny = (vf){ 1e-30f, 1e-30f, 1e-30f, 1e-30f };
#define NJ_UNIT4(x, y, z, d, e) do { \
        K4(d[k] = vma(x[k], x[k], tiny)); K4(d[k] = vma(y[k], y[k], d[k])); K4(d[k] = vma(z[k], z[k], d[k])); K4(e[k] = vrsq(d[k])); \
        K4(x[k] = vmul(x[k], e[k])); K4(y[k] = vmul(y[k], e[k])); K4(z[k] = vmul(z[k], e[k])); } while (0)
    for (int y = 0; y < G; y++) {
        if (!nj_lod_row(&l, az[y], w)) continue;
        const float pz = (az[y] - pt->mn[2]) * scale;
        const int iz = pz < 0.0f ? 0 : pz > 62.0f ? 62 : (int)pz;
        for (int q = 0; q < 2; q++) {
            const int z = iz + q, s = z & 1;
            if (have[s] == z) continue;
            have[s] = z;
            const uint8_t* const a = up + z * NROW;
            nj_ahead(a, NROW, NROW, up + NB);
            for (int i = 0; i < 16; i += 4) {
                vf v[3][4], d[4], e[4];
                for (int m = 0; m < 3; m++)   /* at[] is a byte offset in a row of floats; a group of normals is 48 */
                    K4(const uint8_t* const g = a + u.at[i + k] * 3 + 16 * m; const vf s0 = vldx(g, 0), s1 = vldx(g, 48);
                       v[m][k] = vlerp(vec_perm(s0, s1, u.p0[i + k]), vec_perm(s0, s1, u.p1[i + k]), u.f[i + k]));
                NJ_UNIT4(v[0], v[1], v[2], d, e);
                K4(run[s][i + k][0] = v[0][k]); K4(run[s][i + k][1] = v[1][k]); K4(run[s][i + k][2] = v[2][k]);
            }
        }
        const nj_f4 fz_ = { { pz > 62.9999f ? 0.0f : pz - (float)iz } };
        const vf fz = vsplt(fz_.v, 0);
        uint8_t* const o = n + y * NROW;
        nj_ahead(o, NROW, NROW, n + NB);
        for (int i = 0; i < 16; i += 4) {
            vf v[3][4], q[3][4], d[4], e[4];
            for (int m = 0; m < 3; m++) K4(v[m][k] = vlerp(run[iz & 1][i + k][m], run[(iz + 1) & 1][i + k][m], fz));
            NJ_UNIT4(v[0], v[1], v[2], d, e);
            for (int m = 0; m < 3; m++) { K4(q[m][k] = vldx(o, 48 * (i + k) + 16 * m)); K4(q[m][k] = vlerp(q[m][k], v[m][k], w[i + k])); }
            NJ_UNIT4(q[0], q[1], q[2], d, e);
            for (int m = 0; m < 3; m++) K4(vstx(q[m][k], 48 * (i + k) + 16 * m, o));
        }
    }
    if (__builtin_expect(g_nj_compat, 0)) { nj_n_unpack(n); nj_n_unpack(up); }
    return 1;
}

/* A tile's 63 x 63 squares in 9 x 9 blocks of 7 x 7: each block's lowest and highest point (GenVerts to GenIdxs). */
enum { NB9 = 9, BQ = 7 };
typedef struct { float lo[9][12], hi[9][12]; } nj_box;
static nj_box s_box[64] NJ_ALIGN;
NJ nj_box* nj_boxes(const nj_tile* t) { return &s_box[((uintptr_t)t >> 7) & 63u]; }
NJ void nj_box_row(const uint8_t* c, vf* lo, vf* hi)
{
    static const uint8_t from[9] = { 0, 1, 3, 5, 7, 8, 10, 12, 14 };   /* a block's eight columns lie in these three (or two) vectors */
    for (int b = 0; b < 9; b++) {
        const vf p = vldx(c, 16 * from[b]), q = vldx(c, 16 * from[b] + 16), r = b == 0 || b == 4 || b == 8 ? q : vldx(c, 16 * from[b] + 32);
        lo[b] = vec_min(lo[b], vec_min(p, vec_min(q, r))); hi[b] = vec_max(hi[b], vec_max(p, vec_max(q, r)));
    }
}
NJ void nj_box_end(vf* v, float* o, const int most)
{
    v[9] = v[10] = v[11] = v[8];
    for (int b = 0; b < 12; b += 4) {
        vf p = v[b], q = v[b + 1], r = v[b + 2], w = v[b + 3];
        NJ_TRANSPOSE(p, q, r, w);
        vst(most ? vec_max(vec_max(p, q), vec_max(r, w)) : vec_min(vec_min(p, q), vec_min(r, w)), o + b);
    }
}

/* The vertices: position, and the normal in 11, 11 and 10 bits. The outer points of a tile with a coarser one above it
 * move out a hundredth of a square (skirt), so that no gap opens where two levels meet. */
static void nj_verts(const nj_tile* t, const uint8_t* h, const uint8_t* n, uint8_t* o, int skirt)
{
    const float size = (float)t->size, S = skirt ? 1.01f : 1.0f;
    float ax[G] NJ_ALIGN, az[G] NJ_ALIGN;
    nj_axis(ax, t->mn[0], size); nj_axis(az, t->mn[2], size);
    if (skirt) ax[0] = ax[1] + (ax[0] - ax[1]) * S, ax[63] = ax[62] + (ax[63] - ax[62]) * S;
    const vf top = (vf){ 0.99902344f, 0.99902344f, 0.99902344f, 0.99902344f }, out = (vf){ 1.01f, 1.01f, 1.01f, 1.01f };
    const vu m1 = vec_splats(0x7FFu), m2 = vec_splats(0xFFC00000u);
    const vf low = vec_ctf(vec_splat_s32(-1), 0);
    nj_box* const box = nj_boxes(t);
    vf bl[12], bh[12];
    for (int b = 0; b < 9; b++) { bl[b] = (vf)vec_splats(0x7F000000u); bh[b] = (vf)vec_splats(0xFF000000u); }
    for (int y = 0, in = 0, br = 0; y < G; y++) {
        const uint8_t* const c = h + y * ROW;
        if (n) {
            nj_box_row(c, bl, bh);
            if (in++ == BQ) {   /* the row two blocks share */
                nj_box_end(bl, box->lo[br], 0); nj_box_end(bh, box->hi[br], 1); br++; in = 1;
                for (int b = 0; b < 9; b++) { bl[b] = (vf)vec_splats(0x7F000000u); bh[b] = (vf)vec_splats(0xFF000000u); }
                nj_box_row(c, bl, bh);
            }
        }
        const int edge = !skirt ? 0 : y == 0 ? ROW : y == 63 ? -ROW : 0;
        float zz = az[y];
        if (edge) { const float z1 = az[y ? 62 : 1]; zz = z1 + (zz - z1) * S; }
        const nj_f4 z_ = { { zz } };
        const vf z = vsplt(z_.v, 0);
        uint8_t* const q = o + y * 1024;
        nj_ahead(c, 512, ROW, h + HB); if (n) nj_ahead(n + y * NROW, NROW, NROW, n + NB);
        nj_clear(q, 1024, o + VB);
        for (int i = 0; i < 16; i += 2) {
            vf x[2], v[2], a[2], b[2], d[2], e[2]; vu p[2];
            K2(x[k] = vld(ax + 4 * (i + k))); K2(v[k] = vldx(c, 16 * (i + k)));
            if (edge) K2(const vf v1 = vldx(c, 16 * (i + k) + edge); v[k] = vma(vec_sub(v[k], v1), out, v1));
            if (n) {
                const uint8_t* const g = n + y * NROW + 48 * i;
                K2(a[k] = vldx(g, 48 * k)); K2(b[k] = vldx(g, 48 * k + 16)); K2(d[k] = vldx(g, 48 * k + 32));
                K2(a[k] = vec_max(vec_min(a[k], top), low)); K2(b[k] = vec_max(vec_min(b[k], top), low));
                vu r[2], s[2];
                K2(p[k] = (vu)vec_cts(a[k], 10)); K2(r[k] = (vu)vec_cts(b[k], 21)); K2(s[k] = (vu)vec_cts(d[k], 31));
                K2(p[k] = vec_sel(r[k], p[k], m1)); K2(p[k] = vec_sel(p[k], s[k], m2));
            } else K2(p[k] = (vu)vzero());
            K2(a[k] = vec_mergeh(x[k], z)); K2(d[k] = vec_mergel(x[k], z));
            K2(b[k] = vec_mergeh(v[k], (vf)p[k])); K2(e[k] = vec_mergel(v[k], (vf)p[k]));
            K2(vstx(vec_mergeh(a[k], b[k]), 64 * (i + k), q)); K2(vstx(vec_mergel(a[k], b[k]), 64 * (i + k) + 16, q));
            K2(vstx(vec_mergeh(d[k], e[k]), 64 * (i + k) + 32, q)); K2(vstx(vec_mergel(d[k], e[k]), 64 * (i + k) + 48, q));
        }
        if (!skirt) continue;
        const float* const f = (const float*)c; float* const g = (float*)q;
        g[1] = f[1] + (f[0] - f[1]) * S; g[63 * 4 + 1] = f[62] + (f[63] - f[62]) * S;
        if (edge) g[2] = g[63 * 4 + 2] = az[y];
    }
}
/* 24 GenVerts */
int nj_gen_verts(const uint32_t* job, uint32_t desc)
{
    const nj_tile* const t = (const nj_tile*)IN(0);
    uint8_t* const n = (uint8_t*)(uintptr_t)t->n;
    if (__builtin_expect(g_nj_compat, 0)) nj_n_pack(n);
    uint8_t* const o = USERP(0x5C);
    nj_verts(t, IN(3), n, o, __builtin_expect(g_nj_compat, 0) ? ((const float*)o)[0] != t->mn[0] : *nj_above(t));
    if (__builtin_expect(g_nj_compat, 0)) nj_n_unpack(n);
    return 1;
}

/* 19 GenIdxs: which squares of a tile to draw: not those under the finer level's 3 x 3 tiles, not those out of view. The
 * original tests each triangle (view, and facing away) for the RSX's sake; here whole blocks of 7 x 7 squares are
 * tested, against the view alone: the Xenos turns the others away faster than the processor would. */
int nj_gen_idxs(const uint32_t* job, uint32_t desc)
{
    const nj_cfg* const c = (const nj_cfg*)IN(0);
    const nj_tile* const t = (const nj_tile*)IN(1);
    if (!((t->w70[0] >> 16) & 255u)) return 1;
    const uint32_t base = USER(0x54), level = USER(0x5C);
    uint8_t* const out = USERP(0x64);
    const float size = (float)t->size, step = size / 63.0f * BQ, more = size * 0.02f;
    uint8_t under[9][9];
    memset(under, 0, sizeof under);
    if (level) {
        const int f = (int)(t->size / 3u);
        if (f <= 0) return 0;
        const float k = USERF(0x68) / (float)f;
        const int w = (int)(255.0f * k) + 1, h = (int)(511.0f * k) + 1;   /* the finer level's grid, in tiles */
        const int ex = (int)(c->eye[0] / (float)f), ez = (int)(c->eye[2] / (float)f);
        for (int i = 0; i < 9; i++) {
            const int x = (int)((t->size * (uint32_t)(i % 3)) / 3u + (uint32_t)t->mn[0]) / f, z = (int)((t->size * (uint32_t)(i / 3)) / 3u + (uint32_t)t->mn[2]) / f;
            if (x < ex - 1 || x > ex + 1 || z < ez - 1 || z > ez + 1 || x < 0 || z < 0 || x >= w || z >= h) continue;
            for (int q = 0; q < 9; q++) under[(i / 3) * 3 + q / 3][(i % 3) * 3 + q % 3] = 1;
        }
    }
    /* the view's six planes, pointing in: w + x, w - x, w + y, w - y, w + z, w - z */
    vf nx[6], ny[6], nz[6], nd[6], ax[6], ay[6], az[6];
    {
        vf m0 = vld(c->w00), m1 = vld(c->w00 + 4), m2 = vld(c->w00 + 8), m3 = vld(c->w00 + 12);
        NJ_TRANSPOSE(m0, m1, m2, m3);
        const vf p[6] = { vec_add(m3, m0), vec_sub(m3, m0), vec_add(m3, m1), vec_sub(m3, m1), vec_add(m3, m2), vec_sub(m3, m2) };
        for (int i = 0; i < 6; i++) {
            nx[i] = vsplt(p[i], 0); ny[i] = vsplt(p[i], 1); nz[i] = vsplt(p[i], 2); nd[i] = vsplt(p[i], 3);
            ax[i] = vec_abs(nx[i]); ay[i] = vec_abs(ny[i]); az[i] = vec_abs(nz[i]);
        }
    }
    const nj_box* const box = nj_boxes(t);
    const nj_f4 bx = { { t->mn[0] + step * 0.5f, step, step * 0.5f + more, more } };
    const vf cx0 = vsplt(bx.v, 0), st = vsplt(bx.v, 1), ex = vsplt(bx.v, 2), mo = vsplt(bx.v, 3), half = vhalf();
    uint32_t seen[9][12] NJ_ALIGN;
    for (int r = 0; r < 9; r++) {
        const nj_f4 zc = { { t->mn[2] + step * ((float)r + 0.5f) } };
        const vf cz = vsplt(zc.v, 0);
        vf ix = (vf){ 0.0f, 1.0f, 2.0f, 3.0f };
        for (int b = 0; b < 12; b += 4, ix = vec_add(ix, vec_ctf(vec_splat_s32(4), 0))) {
            const vf lo = vld(box->lo[r] + b), hi = vld(box->hi[r] + b);
            const vf cx = vma(ix, st, cx0), cy = vmul(vec_add(lo, hi), half), ey = vma(vec_sub(hi, lo), half, mo);
            vu in = vec_splats(0xFFFFFFFFu);
            for (int i = 0; i < 6; i++) {
                vf d = vma(nx[i], cx, nd[i]), e = vmul(ax[i], ex);
                d = vma(ny[i], cy, d); e = vma(ay[i], ey, e);
                d = vma(nz[i], cz, d); e = vma(az[i], ex, e);
                in = vec_and(in, (vu)vec_cmpge(vec_add(d, e), vzero()));
            }
            vec_st(in, 0, seen[r] + b);
        }
    }
    uint32_t* o = (uint32_t*)out;
    const uint8_t* const end = out + 0xC000;
    for (int r = 0; r < 9; r++) {
        for (int b = 0; b < 9; ) {
            if (!seen[r][b] || under[r][b]) { b++; continue; }
            int e = b;
            while (e < 9 && seen[r][e] && !under[r][e]) e++;
            const int n = (e - b) * BQ;
            for (int y = r * BQ; y < r * BQ + BQ; y++) {
                const uint32_t v = base + (uint32_t)(y * G + b * BQ);   /* v, v+65, v+1; v, v+64, v+65 */
                uint32_t p = v << 16 | (v + 65u), q = (v + 1u) << 16 | v, s = (v + 64u) << 16 | (v + 65u);
                nj_clear((uint8_t*)o, (uint32_t)n * 12u, end);
                for (int i = 0; i < n; i++, o += 3) { o[0] = p; o[1] = q; o[2] = s; p += 0x10001u; q += 0x10001u; s += 0x10001u; }
            }
            b = e;
        }
    }
    uint32_t n = (uint32_t)((uint8_t*)o - out) / 2u;
    if (!n) return 1;
    while (n % 24u) { *o++ = 0; n += 2; }
    __sync_fetch_and_add((uint32_t*)USERP(0x4C), n);
    return 1;
}
