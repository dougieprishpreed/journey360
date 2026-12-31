/* journey360 (round 12): the cloth's jobs (j360_native.h). */
#include "j360_native.h"

/* ---- 3 ClothOcclusionCube: how much of the light from every side reaches a point past the cloths near it, as a small
 * cube map (6 x 8 x 8 texels of colour and openness, 8 bits each). From the point a ray to each of 384 places on a cube
 * is cut against the hulls about; each texel is the mean of what it faces, by the cosine. Here nothing near means one
 * colour everywhere, and the means are taken over the rays in fours. ---- */
enum { OC_NEAR = 5 };
typedef struct { float w[4]; float lo[4], hi[4], w12[4], col[4]; uint32_t tris, counts, w22, verts; uint32_t w24, n, w26[6]; uint32_t next, w33[3]; } hull_t;
static const float k_face[6][3][3] = {   /* a corner, along u, along v; both to the opposite corner in 7 steps */
    { {  1,  1,  1 }, {  0, 0, -1 }, { 0, -1, 0 } }, { { -1,  1, -1 }, { 0, 0, 1 }, { 0, -1, 0 } },
    { { -1,  1, -1 }, {  1, 0,  0 }, { 0,  0, 1 } }, { { -1, -1,  1 }, { 1, 0, 0 }, { 0, 0, -1 } },
    { { -1,  1,  1 }, {  1, 0,  0 }, { 0, -1, 0 } }, { {  1,  1, -1 }, { -1, 0, 0 }, { 0, -1, 0 } },
};
static struct { vf d[3][96], s[3][96], inv[96]; float m[96][4]; } s_oc;   /* the rays; the means' directions; 1 / the sum of cosines */
static volatile int s_oc_ready;
static void oc_setup(void)
{
    float d[3][384], m[3][96], w[384];
    for (int f = 0, i = 0; f < 6; f++) for (int v = 0; v < 8; v++) for (int u = 0; u < 8; u++, i++) for (int a = 0; a < 3; a++)
        d[a][i] = k_face[f][0][a] + 2.0f / 7.0f * ((float)u * k_face[f][1][a] + (float)v * k_face[f][2][a]);
    memset(m, 0, sizeof m);
    for (int i = 0; i < 384; i++) for (int a = 0; a < 3; a++) m[a][(i >> 6) * 16 + ((i >> 4) & 3) * 4 + ((i >> 1) & 3)] += 0.25f * d[a][i];
    for (int i = 0; i < 384; i++) {
        float t = 0.0f;
        for (int k = 0; k < 96; k++) { const float c = d[0][i] * m[0][k] + d[1][i] * m[1][k] + d[2][i] * m[2][k]; if (c > 0.0f) t += c; }
        w[i] = 1.0f / t;
    }
    memcpy(s_oc.d, d, sizeof s_oc.d); memcpy(s_oc.inv, w, sizeof s_oc.inv);
    for (int k = 0; k < 96; k++) { for (int a = 0; a < 3; a++) s_oc.m[k][a] = m[a][k]; s_oc.m[k][3] = 0.0f; }
    __sync_synchronize();
    s_oc_ready = 1;
}
/* the hull's planes: outward normals, unit length */
static int oc_planes(const hull_t* h, float p[][4], int most)
{
    const uint8_t* t = (const uint8_t*)(uintptr_t)h->tris; const uint8_t* const c = (const uint8_t*)(uintptr_t)h->counts;
    const float (*const v)[4] = (const float (*)[4])(uintptr_t)h->verts;
    int n = 0;
    for (uint32_t i = 0; i < h->n && n < most; t += 3 * c[i++], n++) {
        const float *a = v[t[0]], *b = v[t[1]], *d = v[t[2]];
        const float e[3] = { b[0] - a[0], b[1] - a[1], b[2] - a[2] }, f[3] = { d[0] - a[0], d[1] - a[1], d[2] - a[2] };
        const float x = e[1] * f[2] - e[2] * f[1], y = e[2] * f[0] - e[0] * f[2], z = e[0] * f[1] - e[1] * f[0], l = x * x + y * y + z * z;
        const float k = l > 0.0f ? 1.0f / __builtin_sqrtf(l) : 0.0f;
        p[n][0] = x * k; p[n][1] = y * k; p[n][2] = z * k; p[n][3] = -(x * a[0] + y * a[1] + z * a[2]) * k;
    }
    return n;
}
int nj_cloth_occlusion(const uint32_t* job, uint32_t desc)
{
    const float* const eye = (const float*)IN(0);
    uint32_t* const out = (uint32_t*)(uintptr_t)((const uint32_t*)eye)[4];
    const uint32_t* const block = (const uint32_t*)(uintptr_t)((const uint32_t*)USERP(0x3C))[40];
    if (((uintptr_t)out & 15u) || !block) return 0;
    const hull_t* near[16];
    int n = 0;
    for (const hull_t* h = (const hull_t*)(uintptr_t)block[0xE004 / 4]; h; h = (const hull_t*)(uintptr_t)h->next) {
        int hit = h->n > 0 && h->n <= 32;
        for (int a = 0; a < 3; a++) {
            const float lo = h->lo[a] < h->hi[a] ? h->lo[a] : h->hi[a], hi = h->lo[a] < h->hi[a] ? h->hi[a] : h->lo[a];
            hit &= lo <= eye[a] + (float)OC_NEAR && hi >= eye[a] - (float)OC_NEAR;
        }
        if (hit && n < 16) near[n++] = h;
    }
    if (!n) {   /* every ray gets away */
        const vu all = vec_splats(0x646464DBu);
        for (int i = 0; i < 384; i += 4) vec_st(all, 0, out + i);
        return 1;
    }
    if (!s_oc_ready) oc_setup();
    const vf farthest = (vf)vec_splats(0x40955810u), zero = vzero(), one = vone();   /* 4.66699... */
    vf t[96], c[3][96];
    for (int i = 0; i < 96; i++) { t[i] = farthest; c[0][i] = c[1][i] = c[2][i] = one; }
    for (int q = 0; q < n; q++) {
        float pl[32][4] NJ_ALIGN;
        const int np = oc_planes(near[q], pl, 32);
        const vf col = vld(near[q]->col), at = (vf){ eye[0], eye[1], eye[2], 1.0f }, eps = (vf)vec_splats(0x33D6BF94u), third = (vf)vec_splats(0x3EAA7EF9u);
        for (int i = 0; i < 96; i += 4) {   /* 16 rays: where they enter, where they leave; w: |t| too small to matter */
            vf in[4], ex[4]; vu miss[4];
            K4(in[k] = (vf)vec_splats(0xE753C21Bu)); K4(ex[k] = t[i + k]); K4(miss[k] = vec_splat_u32(0));
            for (int p = 0; p < np; p++) {
                const vf pv = vld(pl[p]), px = vsplt(pv, 0), py = vsplt(pv, 1), pz = vsplt(pv, 2);
                vf e = vmul(pv, at);   /* the plane's distance from the point itself, then from each ray's start */
                e = vec_add(e, vec_sld(e, e, 8)); e = vsplt(vec_add(e, vec_sld(e, e, 4)), 0);
                vf dd[4], d0[4], r[4], x[4]; vu enter[4], leave[4];
                K4(dd[k] = vmul(px, s_oc.d[0][i + k])); K4(dd[k] = vma(py, s_oc.d[1][i + k], dd[k])); K4(dd[k] = vma(pz, s_oc.d[2][i + k], dd[k]));
                K4(d0[k] = vma(dd[k], third, e)); K4(x[k] = vec_add(dd[k], eps)); K4(r[k] = vcoarse(vec_re(x[k])));
                K4(x[k] = vnms(x[k], r[k], one)); K4(r[k] = vma(r[k], x[k], r[k])); K4(r[k] = vnms(d0[k], r[k], zero));
                K4(enter[k] = (vu)vec_cmpgt(zero, dd[k])); K4(leave[k] = (vu)vec_cmpgt(dd[k], zero));
                K4(miss[k] = vec_or(miss[k], vec_andc(vec_andc((vu)vec_cmpgt(d0[k], eps), enter[k]), leave[k])));
                K4(in[k] = vsel(in[k], vec_max(in[k], r[k]), enter[k])); K4(ex[k] = vsel(ex[k], vec_min(ex[k], r[k]), leave[k]));
            }
            K4(miss[k] = vec_or(miss[k], (vu)vec_cmpgt(in[k], ex[k]))); K4(miss[k] = vec_or(miss[k], (vu)vec_cmpgt(zero, ex[k])));
            K4(in[k] = vec_max(in[k], zero)); K4(miss[k] = vec_or(miss[k], (vu)vec_cmpge(in[k], t[i + k])));
            K4(t[i + k] = vsel(in[k], t[i + k], miss[k])); K4(c[0][i + k] = vsel(vsplt(col, 0), c[0][i + k], miss[k]));
            K4(c[1][i + k] = vsel(vsplt(col, 1), c[1][i + k], miss[k])); K4(c[2][i + k] = vsel(vsplt(col, 2), c[2][i + k], miss[k]));
        }
    }
    {
        const nj_f4 q = { { 0.6669998f, 1.0f / 4.6669998f, 0.1f } };
        const vf a = vsplt(q.v, 0), b = vsplt(q.v, 1), least = vsplt(q.v, 2);
        for (int i = 0; i < 96; i += 4) {
            K4(t[i + k] = vec_max(vmul(vec_sub(t[i + k], a), b), least));
            for (int m = 0; m < 3; m++) K4(c[m][i + k] = vlerp(c[m][i + k], one, t[i + k]));
        }
    }
    vf rec[96];   /* four rays' mean colour (x, y, z) and openness */
    for (int f = 0; f < 96; f += 16) for (int v = 0; v < 4; v++) {
        const int o = f + 4 * v;   /* rows 2v and 2v + 1: vectors o .. o + 3 */
        const vf quarter = (vf)vec_splats(0x3E800000u);
        vf s[4][2];
        for (int m = 0; m < 4; m++) { const vf* const g = m < 3 ? c[m] : t; s[m][0] = vec_add(g[o], g[o + 2]); s[m][1] = vec_add(g[o + 1], g[o + 3]); }
        for (int h = 0; h < 2; h++) {   /* (a0 a1 a2 a3) of each: pairs a0 + a1, a2 + a3 */
            vf p[4]; vf w[4];
            K4(w[k] = vmul(s[k][h], quarter)); K4(p[k] = vec_add(w[k], vec_sld(w[k], w[k], 4)));   /* the pairs' sums in lanes 0 and 2 */
            const vf l0 = vec_mergeh(p[0], p[2]), l1 = vec_mergeh(p[1], p[3]), h0 = vec_mergel(p[0], p[2]), h1 = vec_mergel(p[1], p[3]);
            rec[o + 2 * h] = vec_mergeh(l0, l1); rec[o + 2 * h + 1] = vec_mergeh(h0, h1);
        }
    }
    static const nj_f4 fit = { { 2.38740646f, 109.85379432f, -16.19450929f, 4.38864452f } };
    const vf f0 = vsplt(fit.v, 0), f1 = vsplt(fit.v, 1), f2 = vsplt(fit.v, 2), f3 = vsplt(fit.v, 3), top = (vf)vec_splats(0x437FF972u);
    int grey = 1;
    for (int q = 0; q < n; q++) grey &= near[q]->col[0] == near[q]->col[1] && near[q]->col[1] == near[q]->col[2];
    for (int i = 0; i < 96; i += 4) {
        vf a[4][4];   /* z, y, x colours and the openness of 16 texels */
        for (int g = 0; g < (grey ? 1 : 2); g++) {   /* two of them at a time: more do not fit the registers */
            vf e[4], f[4];
            K4(e[k] = zero); K4(f[k] = zero);
            for (int r = 0; r < 96; r++) {
                const vf d = vld(s_oc.m[r]), dx = vsplt(d, 0), dy = vsplt(d, 1), dz = vsplt(d, 2), v = rec[r];
                const vf p = g ? vsplt(v, 1) : vsplt(v, 2), q = g ? vsplt(v, 0) : vsplt(v, 3);
                vf w[4];
                K4(w[k] = vmul(dx, s_oc.d[0][i + k])); K4(w[k] = vma(dy, s_oc.d[1][i + k], w[k])); K4(w[k] = vma(dz, s_oc.d[2][i + k], w[k]));
                K4(w[k] = vec_max(w[k], zero)); K4(e[k] = vma(w[k], p, e[k])); K4(f[k] = vma(w[k], q, f[k]));
            }
            if (g) { K4(a[1][k] = e[k]); K4(a[2][k] = f[k]); } else { K4(a[0][k] = e[k]); K4(a[3][k] = f[k]); }
        }
        if (grey) { K4(a[1][k] = a[0][k]); K4(a[2][k] = a[0][k]); }
        for (int m = 0; m < 3; m++) {   /* 256 (x / 8) ^ 0.45, by way of the root */
            vf s[4], e[4];
            K4(s[k] = vmul(a[m][k], s_oc.inv[i + k])); K4(e[k] = vcoarse(vec_rsqrte(s[k]))); K4(s[k] = vmul(s[k], e[k]));
            K4(e[k] = vma(f3, s[k], f2)); K4(e[k] = vma(e[k], s[k], f1)); K4(a[m][k] = vma(e[k], s[k], f0));
        }
        const vf k256 = (vf)vec_splats(0x43800000u);
        K4(a[3][k] = vec_min(vmul(vmul(a[3][k], s_oc.inv[i + k]), k256), top));
        vu n4[4], o4[4];
        for (int m = 0; m < 4; m++) { K4(n4[k] = vec_ctu(a[m][k], 0)); if (!m) K4(o4[k] = n4[k]); else K4(o4[k] = vec_or(vec_sl(o4[k], vec_splat_u32(8)), n4[k])); }
        K4(vec_st(o4[k], 16 * (i + k), out));
    }
    return 1;
}
