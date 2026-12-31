/* journey360 (round 12): the sand around the player, close up: a texture of grains, 1024 x 1024 for 8 x 8 m, made new
 * every frame from 2 x 4096 drifting patches of noise (j360_native.h). */
#include "j360_native.h"

/* 38 SandTextureBlit: 64 rows of the texture, a job each. The original stamps 32 x 32 patches (noise, and a blotchy 8-bit
 * coverage), each moved by its own fraction of a texel, over a carpet of the same: with 14,000 stamps a frame it was the
 * dearest job of all. What it comes to is noise of a certain contrast and sharpness that moves with the grains, so here
 * the patches are made ready once: a texel is covered or not (as often as the original's coverage says), at whole and
 * half texels, with the contrast the original's blending ends at (mean 128, deviation 32; the bare carpet is bolder). 0 is a hole. */
enum { SV = 8, SW = 24, SH = 26, SROW = 32, SX = 4, SY = 3, CW = 128, BSTR = 192, BH = 64 };
static uint8_t s_patch[SV * 4][SH * SROW] NJ_ALIGN;
static uint8_t s_carpet[4][64 * CW] NJ_ALIGN;
static volatile uint32_t s_ready;

static uint32_t nj_rand(uint32_t* s) { *s ^= *s << 13; *s ^= *s >> 17; *s ^= *s << 5; return *s; }
static void grain_norm(float* v, int n, float contrast)   /* to the texture's mean and contrast */
{
    float m = 0.0f, d = 0.0f;
    for (int i = 0; i < n; i++) m += v[i];
    m /= (float)n;
    for (int i = 0; i < n; i++) d += (v[i] - m) * (v[i] - m);
    d = contrast / __builtin_sqrtf(d / (float)n);
    for (int i = 0; i < n; i++) { v[i] = 128.0f + (v[i] - m) * d; v[i] = v[i] < 1.0f ? 1.0f : v[i] > 255.0f ? 255.0f : v[i]; }
}
static float grain_bell(uint32_t* s) { float v = 0.0f; for (int i = 0; i < 6; i++) v += (float)(nj_rand(s) >> 16); return v; }
static void grain_make(const uint8_t* cover)
{
    /* every worker that comes before they are ready makes them; all make the same */
    static const float k_sharp = 0.2f;   /* of a neighbour in a grain: the original's stamps lie at any fraction */
    for (int i = 0; i < SV; i++) {
        float n[(SH + 2) * (SW + 2)], v[SH * SW];
        uint32_t s = 0x9E3779B9u * (uint32_t)(i + 1), t0 = s ^ 0x5bd1e995u;
        const uint8_t* const c = cover + i * 1024;
        float all = 0.0f, kept = 0.0f;
        for (int y = 0; y < 32; y++) for (int x = 0; x < 32; x++) {
            all += (float)c[y * 32 + x];
            if (y >= SY && y < SY + SH && x >= SX && x < SX + SW) kept += (float)c[y * 32 + x];
        }
        for (int k = 0; k < (SH + 2) * (SW + 2); k++) n[k] = grain_bell(&s);
        for (int ph = 0; ph < 4; ph++) {
            const float fx = ph & 1 ? 0.5f : k_sharp, fy = ph & 2 ? 0.5f : k_sharp;
            uint8_t* const o = s_patch[i * 4 + ph];
            uint32_t t = t0;
            for (int y = 0; y < SH; y++) for (int x = 0; x < SW; x++) {
                const float* const q = n + (y + 1) * (SW + 2) + x + 1;
                v[y * SW + x] = (q[0] * (1 - fx) + q[-1] * fx) * (1 - fy) + (q[-(SW + 2)] * (1 - fx) + q[-(SW + 2) - 1] * fx) * fy;
            }
            grain_norm(v, SH * SW, 29.5f);
            for (int y = 0; y < SH; y++) for (int x = 0; x < SROW; x++) {
                if (x >= SW) { o[y * SROW + x] = 0; continue; }
                const uint8_t* const q = c + (y + SY) * 32 + x + SX;
                const float gx = ph & 1 ? 0.5f : 0.0f, gy = ph & 2 ? 0.5f : 0.0f;
                const float m = ((float)q[0] * (1 - gx) + (float)q[-1] * gx) * (1 - gy) + ((float)q[-32] * (1 - gx) + (float)q[-33] * gx) * gy;
                const float at = (float)(nj_rand(&t) >> 8) * (255.0f / 16777216.0f);
                o[y * SROW + x] = m * all > at * kept ? (uint8_t)v[y * SW + x] : 0;
            }
        }
    }
    static float n[64 * CW], v[64 * CW];
    uint32_t s = 0x2545F491u;
    for (int k = 0; k < 64 * CW; k++) n[k] = grain_bell(&s);
    for (int ph = 0; ph < 4; ph++) {
        const float fx = ph & 1 ? 0.5f : k_sharp, fy = ph & 2 ? 0.5f : k_sharp;
        for (int y = 0; y < 64; y++) for (int x = 0; x < CW; x++) {
            const float *const a = n + y * CW, *const b = n + ((y + 63) & 63) * CW;
            const int w = (x + CW - 1) % CW;
            v[y * CW + x] = (a[x] * (1 - fx) + a[w] * fx) * (1 - fy) + (b[x] * (1 - fx) + b[w] * fx) * fy;
        }
        grain_norm(v, 64 * CW, 50.0f);
        for (int k = 0; k < 64 * CW; k++) s_carpet[ph][k] = (uint8_t)v[k];
    }
}

/* a patch over the strip at p (on a vector), sh bytes on; its columns that fall into a third vector only if there are any */
NJ void grain_stamp(uint8_t* p, const uint8_t* q, int rows, const int sh)
{
    const vb r = vec_lvsr(sh, (const uint8_t*)0), z = (vb)vzero();
    if (sh > 32 - SW) {
        for (; rows > 0; rows -= 2, p += 2 * BSTR, q += 2 * SROW) {
            const vb a = vec_ld(0, q), b = vec_ld(16, q), c = vec_ld(32, q), d = vec_ld(48, q);
            const vb a0 = vec_perm(z, a, r), a1 = vec_perm(a, b, r), a2 = vec_perm(b, z, r), c0 = vec_perm(z, c, r), c1 = vec_perm(c, d, r), c2 = vec_perm(d, z, r);
            const vb p0 = vec_ld(0, p), p1 = vec_ld(16, p), p2 = vec_ld(32, p), s0 = vec_ld(BSTR, p), s1 = vec_ld(BSTR + 16, p), s2 = vec_ld(BSTR + 32, p);
            vec_st(vec_sel(a0, p0, (vb)vec_cmpeq(a0, z)), 0, p); vec_st(vec_sel(a1, p1, (vb)vec_cmpeq(a1, z)), 16, p); vec_st(vec_sel(a2, p2, (vb)vec_cmpeq(a2, z)), 32, p);
            vec_st(vec_sel(c0, s0, (vb)vec_cmpeq(c0, z)), BSTR, p); vec_st(vec_sel(c1, s1, (vb)vec_cmpeq(c1, z)), BSTR + 16, p); vec_st(vec_sel(c2, s2, (vb)vec_cmpeq(c2, z)), BSTR + 32, p);
        }
    } else {
        for (; rows > 0; rows -= 2, p += 2 * BSTR, q += 2 * SROW) {
            const vb a = vec_ld(0, q), b = vec_ld(16, q), c = vec_ld(32, q), d = vec_ld(48, q);
            const vb a0 = vec_perm(z, a, r), a1 = vec_perm(a, b, r), c0 = vec_perm(z, c, r), c1 = vec_perm(c, d, r);
            const vb p0 = vec_ld(0, p), p1 = vec_ld(16, p), s0 = vec_ld(BSTR, p), s1 = vec_ld(BSTR + 16, p);
            vec_st(vec_sel(a0, p0, (vb)vec_cmpeq(a0, z)), 0, p); vec_st(vec_sel(a1, p1, (vb)vec_cmpeq(a1, z)), 16, p);
            vec_st(vec_sel(c0, s0, (vb)vec_cmpeq(c0, z)), BSTR, p); vec_st(vec_sel(c1, s1, (vb)vec_cmpeq(c1, z)), BSTR + 16, p);
        }
    }
}
int nj_sand_blit(const uint32_t* job, uint32_t desc)
{
    const uint32_t* const in = (const uint32_t*)IN(0);
    const float* const inf = (const float*)in;
    const int tile = (int)in[0];
    uint8_t* const out = (uint8_t*)(uintptr_t)(in[7] + ((uint32_t)tile << 16));
    if (tile < 0 || tile > 15 || ((uintptr_t)out & 127) || !(inf[3] > 0.0f)) return 0;
    /* the patches at rest: a tile of either buffer that was drawn since stays as it is */
    static struct { uint32_t out, rest, sample[4]; float at[2]; } s_drawn[64];
    const uint32_t rest = nj_grains_rest(), key = (uint32_t)(uintptr_t)out >> 16;
    int d = -1;
    for (int i = 0; i < 64 && d < 0; i++) { const int e = (key + i) & 63; if (s_drawn[e].out == key || __sync_bool_compare_and_swap(&s_drawn[e].out, 0u, key)) d = e; }
    const uint32_t* const o32 = (const uint32_t*)out;
    if (d >= 0 && rest && s_drawn[d].rest == rest && s_drawn[d].at[0] == inf[1] && s_drawn[d].at[1] == inf[2] && s_drawn[d].sample[0] == o32[0]
        && s_drawn[d].sample[1] == o32[5000] && s_drawn[d].sample[2] == o32[11111] && s_drawn[d].sample[3] == o32[16383]) return 1;
    if (!s_ready) { grain_make((const uint8_t*)(uintptr_t)in[6]); __sync_synchronize(); s_ready = 1; }

    /* the grains of this tile, both layers: their corners in half texels, x, y */
    enum { MAXN = 2048 };
    float at[2 * MAXN + 8] NJ_ALIGN;
    int32_t xy[2 * MAXN + 8] NJ_ALIGN;
    uint16_t id[MAXN + 8];
    int n = 0;
    for (int l = 1; l < 3; l++) {
        const uint32_t* const p = (const uint32_t*)IN(l);
        const uint32_t *const px = (const uint32_t*)(uintptr_t)p[1], *const py = (const uint32_t*)(uintptr_t)p[2];
        const uint32_t from = ((const uint16_t*)(uintptr_t)p[6])[tile], count = ((const uint16_t*)(uintptr_t)p[7])[tile];
        const uint16_t* q = (const uint16_t*)(uintptr_t)p[5] + from;
        for (const uint16_t* const e = q + count; q < e && n < MAXN; q++) {
            const uint32_t i = *q;
            if (i == 0xFFFFu) break;
            if (!(n & 15)) { NJ_DCBT(px + i + 192); NJ_DCBT(py + i + 192); }
            const uint32_t x = px[i & 4095], y = py[i & 4095];
            ((uint32_t*)at)[2 * n] = x; ((uint32_t*)at)[2 * n + 1] = y; id[n++] = (uint16_t)i;
        }
    }
    {
        /* (p + 1) x 512 - 16 in texels, + the patch's own margin, in halves, rounded */
        const vf by = { 1024.0f, 1024.0f, 1024.0f, 1024.0f };
        const vf o = { 1024.0f - 32.0f + 2 * SX + 0.5f, 1024.0f - 32.0f + 2 * SY + 0.5f, 1024.0f - 32.0f + 2 * SX + 0.5f, 1024.0f - 32.0f + 2 * SY + 0.5f };
        for (int i = 0; i < 2 * n; i += 16) K4(vec_st(vec_cts(vec_floor(vma(vldx(at, 4 * i + 16 * k), by, o)), 0), 4 * i + 16 * k, xy));
    }
    /* by strips of 128 texels, in their order; one that lies over an edge goes to both */
    uint16_t bin[8][512];
    int bn[8] = { 0 };
    for (int i = 0; i < n; i++) {
        const int x = (xy[2 * i] >> 1) & 1023, y = ((((xy[2 * i + 1] >> 1) - tile * 64) + 512) & 1023) - 512;
        if (y <= -SH || y >= BH) continue;
        const int a = x >> 7, b = ((x + SW - 1) >> 7) & 7;
        if (bn[a] < 512) bin[a][bn[a]++] = (uint16_t)i;
        if (b != a && bn[b] < 512) bin[b][bn[b]++] = (uint16_t)i;
    }
    /* the carpet lies still on the ground: it moves against the player, who is the texture's middle */
    const float per = 1024.0f / inf[3];   /* half texels a metre (the texture is 2 x inf[3] wide) */
    float cx = inf[2] * per, cy = inf[1] * per;
    cx -= 2048.0f * __builtin_floorf(cx * (1.0f / 2048.0f)); cy -= 2048.0f * __builtin_floorf(cy * (1.0f / 2048.0f));
    const int ix = (int)cx, iy = (int)cy;
    const uint8_t* const carpet = s_carpet[(ix & 1) | (iy & 1) << 1];

    uint8_t strip[(BH + 2) * BSTR] NJ_ALIGN;
    for (int b = 0; b < 8; b++) {
        {
            const int x0 = ((ix >> 1) + b * 128) & (CW - 1);
            const vb off = vec_lvsl(x0 & 15, (const uint8_t*)0);
            for (int y = 0; y < BH; y++) {
                const uint8_t* const c = carpet + (((iy >> 1) + tile * 64 + y) & 63) * CW;
                uint8_t* const d = strip + y * BSTR + 32;
                vb v[9];
                v[0] = vec_ld(x0 & 0x70, c);
                for (int k = 0; k < 8; k++) { v[k + 1] = vec_ld((x0 + 16 * k + 16) & 0x70, c); vec_st(vec_perm(v[k], v[k + 1], off), 16 * k, d); }
            }
        }
        const uint16_t* const l = bin[b];
        for (int i = 0; i < bn[b]; i++) {
            const int g = l[i];
            if (i + 1 < bn[b]) {   /* the next one's patch */
                const int h = l[i + 1];
                const uint8_t* const q = s_patch[(id[h] & (SV - 1)) * 4 + ((xy[2 * h] & 1) | (xy[2 * h + 1] & 1) << 1)];
                for (int k = 0; k < SH * SROW; k += 128) NJ_DCBT(q + k);
            }
            const int x = ((((xy[2 * g] >> 1) - b * 128) + 512) & 1023) - 512, y = ((((xy[2 * g + 1] >> 1) - tile * 64) + 512) & 1023) - 512;
            const uint8_t* q = s_patch[(id[g] & (SV - 1)) * 4 + ((xy[2 * g] & 1) | (xy[2 * g + 1] & 1) << 1)];
            int r0 = y < 0 ? -y : 0;
            const int r1 = y + SH > BH ? BH - y : SH;
            grain_stamp(strip + (y + r0) * BSTR + ((x + 32) & ~15), q + r0 * SROW, r1 - r0, (x + 32) & 15);
        }
        for (int y = 0; y < BH; y++) {
            uint8_t* const o = out + y * 1024 + b * 128;
            const uint8_t* const s = strip + y * BSTR + 32;
            NJ_DCBZ(o);
            K4(const vb v0 = vec_ld(32 * k, s); const vb v1 = vec_ld(32 * k + 16, s); vec_st(v0, 32 * k, o); vec_st(v1, 32 * k + 16, o));
        }
    }
    if (d >= 0) {
        s_drawn[d].at[0] = inf[1]; s_drawn[d].at[1] = inf[2];
        s_drawn[d].sample[0] = o32[0]; s_drawn[d].sample[1] = o32[5000]; s_drawn[d].sample[2] = o32[11111]; s_drawn[d].sample[3] = o32[16383];
        s_drawn[d].rest = rest;
    }
    return 1;
}
