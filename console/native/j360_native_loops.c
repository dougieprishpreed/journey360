/* journey360 (round 12): the inner loops of jobs whose rest stays lifted. tools/xsdk/job_loops.py puts the calls into the
 * lifted code where each loop begins; they work on the job's local store. J360_NATIVE_LOOPS=<bits>: which of them (0 the lifted loops alone). */
#include "j360_native_loops.h"
#include <stdlib.h>

int j360_loops_on(uint32_t which)
{
    static int on = -1;
    if (on < 0) {
        const char* e = getenv("J360_NATIVE_LOOPS");
        const char* n = getenv("J360_NATIVE");
        on = n && *n == '0' ? 0 : e && *e ? atoi(e) : 255;
    }
    return (on >> which) & 1;
}

/* ---- 5 ClothRelax: a cloth's points against one sphere: those within its radius and twice their own are summed, and
 * noted for the push that follows. Eight at a time; most touch nothing. ---- */
NJ vf lu(const uint8_t* p, long o, vb al) { return (vf)vec_perm((vb)vldx(p, o), (vb)vldx(p, o + 15), al); }
void j360_cloth_touch(j360_touch* t, const uint8_t* pts, const uint8_t* nrm, const uint8_t* rad, uint32_t n,
                      const uint8_t* centre, vf* nsum, uint8_t* list, uint32_t id)
{
    const vf c = vld(centre), cx = vsplt(c, 0), cy = vsplt(c, 1), cz = vsplt(c, 2), cr = vsplt(c, 3);
    const vb al = vec_lvsl(0, rad);
    vf pos = t->pos, rs = t->rsum, ns = *nsum;
    uint32_t hits = 0, marks = 0;
    for (uint32_t i = 0; i < n; i += 8, pts += 128, nrm += 128, rad += 32) {
        vf p0[4], p1[4], d0, d1, r0 = lu(rad, 0, al), r1 = lu(rad, 16, al);
        K4(p0[k] = vldx(pts, 16 * k); p1[k] = vldx(pts, 64 + 16 * k));
        vf a0 = p0[0], a1 = p0[1], a2 = p0[2], a3 = p0[3], b0 = p1[0], b1 = p1[1], b2 = p1[2], b3 = p1[3];
        NJ_TRANSPOSE(a0, a1, a2, a3);
        NJ_TRANSPOSE(b0, b1, b2, b3);
        a0 = vec_sub(cx, a0); b0 = vec_sub(cx, b0); a1 = vec_sub(cy, a1); b1 = vec_sub(cy, b1);
        a2 = vec_sub(cz, a2); b2 = vec_sub(cz, b2);
        const vf q0 = vec_add(cr, vec_add(r0, r0)), q1 = vec_add(cr, vec_add(r1, r1));
        d0 = vmul(a0, a0); d1 = vmul(b0, b0);
        d0 = vma(a1, a1, d0); d1 = vma(b1, b1, d1);
        d0 = vma(a2, a2, d0); d1 = vma(b2, b2, d1);
        const vf s0 = vmul(q0, q0), s1 = vmul(q1, q1);
        const vu m0 = (vu)vec_cmpgt(d0, s0), m1 = (vu)vec_cmpgt(d1, s1);
        if (vec_all_lt((vi)vec_and(m0, m1), vec_splat_s32(0))) continue;
#define TOUCH(m, p, r, k, at) \
        if ((at) < n && vec_all_eq(vspltu(m, k), vec_splat_u32(0))) { \
            pos = vec_add(pos, p[k]); rs = vec_add(rs, vsplt(r, k)); ns = vec_add(ns, vldx(nrm, 16 * ((at) - i))); hits++; \
            if (t->mark) { ((uint16_t*)list)[0] = (uint16_t)(at); ((uint16_t*)list)[1] = (uint16_t)id; list += 4; marks++; } \
        }
        TOUCH(m0, p0, r0, 0, i) TOUCH(m0, p0, r0, 1, i + 1) TOUCH(m0, p0, r0, 2, i + 2) TOUCH(m0, p0, r0, 3, i + 3)
        TOUCH(m1, p1, r1, 0, i + 4) TOUCH(m1, p1, r1, 1, i + 5) TOUCH(m1, p1, r1, 2, i + 6) TOUCH(m1, p1, r1, 3, i + 7)
#undef TOUCH
    }
    t->pos = pos; t->rsum = rs; t->hits = hits; t->marks = marks;
    if (hits) *nsum = ns;
}

/* ---- 5 ClothRelax: a pass over the cloth's edges, four at a time (the game lays them out so that four a quarter of the
 * list apart share no point; where they do, the lifted code takes them singly). Each edge's ends are pulled to its rest
 * length, less along their normals the nearer it is to it, its middle left where it was. ---- */
typedef struct { uint16_t a, b; float len; } edge_t;
NJ int distinct(vh v)
{
    const vh o = vec_or(vec_or((vh)vec_cmpeq(v, vec_sld(v, v, 2)), (vh)vec_cmpeq(v, vec_sld(v, v, 4))),
                        vec_or((vh)vec_cmpeq(v, vec_sld(v, v, 6)), (vh)vec_cmpeq(v, vec_sld(v, v, 8))));
    return vec_all_eq(o, vec_splat_s16(0));
}
/* a four of edges, row edges apart; len their rest lengths */
NJ vf relax(const edge_t* e, uint32_t row, uint8_t* pos, const uint8_t* nrm, vf len, vf stiff, vf ten, vf sum)
{
    uint8_t *pa[4], *pb[4];
    vf ax, ay, az, aw, bx, by, bz, bw, nx, ny, nz, nw, mx, my, mz, mw;
    const uintptr_t to = (uintptr_t)nrm - (uintptr_t)pos;
    K4(const edge_t* q = e + k * row; pa[k] = pos + 16u * q->a; pb[k] = pos + 16u * q->b);
    ax = vld(pa[0]); ay = vld(pa[1]); az = vld(pa[2]); aw = vld(pa[3]);
    bx = vld(pb[0]); by = vld(pb[1]); bz = vld(pb[2]); bw = vld(pb[3]);
    nx = vldx(pa[0], to); ny = vldx(pa[1], to); nz = vldx(pa[2], to); nw = vldx(pa[3], to);
    mx = vldx(pb[0], to); my = vldx(pb[1], to); mz = vldx(pb[2], to); mw = vldx(pb[3], to);
    NJ_TRANSPOSE(ax, ay, az, aw); NJ_TRANSPOSE(bx, by, bz, bw);
    NJ_TRANSPOSE(nx, ny, nz, nw); NJ_TRANSPOSE(mx, my, mz, mw);
    const vf half = vhalf(), one = vone(), zero = vzero();
    const vf tiny = (vf)vec_sl(vec_splat_u32(1), vec_splat_u32(-4));   /* 2^28 as bits: 2.5e-29 */
    vf dx, dy, dz, d2, rs, il, er, ae, c, h, da, db, sx, sy, sz;
    dx = vec_sub(bx, ax); dy = vec_sub(by, ay); dz = vec_sub(bz, az);
    sx = vec_add(ax, bx); sy = vec_add(ay, by); sz = vec_add(az, bz);
    d2 = vmul(dy, dy); d2 = vma(dx, dx, d2); d2 = vma(dz, dz, d2);
    d2 = vec_max(d2, tiny); il = vec_max(len, tiny);
    rs = vcoarse(vec_rsqrte(d2)); h = vcoarse(vec_re(il));
    da = vmul(d2, rs); db = vmul(rs, half); il = vma(vnms(il, h, one), h, h);
    da = vnms(da, rs, one); rs = vma(db, da, rs);      /* 1 / the length now */
    er = vnms(d2, rs, len);                                        /* what it lacks */
    ae = vec_andc(er, (vf)vec_sl(vec_splat_u32(-1), vec_splat_u32(-1)));
    sum = vec_add(sum, ae);
    il = vmul(il, ten); c = vnms(il, ae, one); c = vmul(stiff, vec_max(c, zero));
    h = vmul(vmul(er, half), rs);
    dx = vmul(dx, h); dy = vmul(dy, h); dz = vmul(dz, h);   /* b's share; a's is its negative */
    db = vmul(dy, my); da = vmul(dy, ny);
    db = vma(dx, mx, db); da = vma(dx, nx, da);
    db = vma(dz, mz, db); da = vma(dz, nz, da);
    db = vmul(c, db); da = vmul(c, da);
    bx = vec_add(bx, vnms(mx, db, dx)); by = vec_add(by, vnms(my, db, dy));
    bz = vec_add(bz, vnms(mz, db, dz));
    ax = vec_sub(ax, vnms(nx, da, dx)); ay = vec_sub(ay, vnms(ny, da, dy));
    az = vec_sub(az, vnms(nz, da, dz));
    sx = vmul(vec_sub(sx, vec_add(ax, bx)), half); sy = vmul(vec_sub(sy, vec_add(ay, by)), half);
    sz = vmul(vec_sub(sz, vec_add(az, bz)), half);
    ax = vec_add(ax, sx); ay = vec_add(ay, sy); az = vec_add(az, sz);
    bx = vec_add(bx, sx); by = vec_add(by, sy); bz = vec_add(bz, sz);
#define PUT(p, x, y, z) do { \
     const vf t0 = vec_mergeh(x, z), t1 = vec_mergel(x, z), u0 = vec_mergeh(y, zero), u1 = vec_mergel(y, zero); \
     vst(vec_mergeh(t0, y), p[0]); vst(vec_mergel(t0, u0), p[1]); vst(vec_mergeh(t1, u1), p[2]); vst(vec_mergel(t1, u1), p[3]); \
    } while (0)
    PUT(pa, ax, ay, az); PUT(pb, bx, by, bz);
#undef PUT
    return sum;
}
/* fours from i on, of `row`: how far it came (row: all done) */
uint32_t j360_cloth_edges(uint32_t i, uint32_t row, const uint8_t* edges, uint8_t* pos, const uint8_t* nrm, float stiffness, vf* total)
{
    const nj_f4 pr NJ_ALIGN = { { stiffness, 10.0f, 0.0f, 0.0f } };
    const vf stiff = vsplt(pr.v, 0), ten = vsplt(pr.v, 1);
    const edge_t* const e = (const edge_t*)edges;
    vf sum = *total;
    while (i < row) {
        /* the edges i and i + 1 of the four rows: their points, their lengths */
        const uint8_t* const q = (const uint8_t*)(e + i);
        const vb ax = vec_lvsl(0, q), a1 = vec_lvsl(0, q + 8 * row);
        vf w0 = lu(q, 0, ax), l0 = lu(q + 8 * row, 0, a1), w1 = lu(q + 16 * row, 0, ax), l1 = lu(q + 24 * row, 0, a1);
        NJ_TRANSPOSE(w0, l0, w1, l1);
        if (!distinct((vh)w0)) break;
        sum = relax(e + i, row, pos, nrm, l0, stiff, ten, sum);
        i++;
        if (i == row || !distinct((vh)w1)) continue;
        sum = relax(e + i, row, pos, nrm, l1, stiff, ten, sum);
        i++;
    }
    *total = sum;
    return i;
}

/* ---- 6 ClothRender: a cloth's vertices, 52 bytes each, four at a time: 13 vectors written whole, where the lifted code
 * puts in each of an entry's words and bytes by itself. Besides its place, normal and texture place, a vertex has two
 * shades: how near it is to things that darken it or how high up it is, and its glow, which each frame moves with the
 * spheres near it and the cloth's own settings; the glow lasts from frame to frame in the 12 bytes of its state. Most of
 * the other bytes are the cloth's settings, the same in every vertex. ---- */
NJ float fclamp01(float x) { return x < 0.0f ? 0.0f : x > 1.0f ? 1.0f : x; }
NJ uint32_t ftou(float x) { return x > 0.0f ? (uint32_t)(int64_t)x : 0u; }
/* words of two vectors, 0..7 */
#define PW(a, b, c, d) ((vb)(vu){ (a) * 0x04040404u + 0x00010203u, (b) * 0x04040404u + 0x00010203u, \
                                  (c) * 0x04040404u + 0x00010203u, (d) * 0x04040404u + 0x00010203u })
NJ vf permw(vf a, vf b, vb c) { return (vf)vec_perm(a, b, c); }
typedef struct { vf in, st, x, y, z, r; } ball_t;   /* what is near: how it falls off with the distance (a, b); its strength, place, reach */
int j360_cloth_verts(const j360_verts* v)
{
    enum { MOST = 64 };
    const uint8_t* const p = v->set;
    const uint32_t n = v->n, np = *(const uint32_t*)(const void*)(p + 676) ? 0u : v->darks, ns = p[724] ? v->balls : 0u;
    if (np > MOST || ns > MOST || (((uintptr_t)v->out | (uintptr_t)v->pos | (uintptr_t)v->uv | (uintptr_t)v->state | (uintptr_t)v->nrm) & 15u)) return 0;
#define F(o) (*(const float*)(const void*)(p + (o)))
    const vf zero = vzero(), one = vone(), tiny = (vf)vec_sl(vec_splat_u32(1), vec_splat_u32(-4));
    /* the settings as numbers, all in one go */
    enum { TOP, IH, SIDE, FLOOR, LEAST, S628, R300, S7, RLO, RIH, RBASE, AMT, S720, C1, C2, C3, S16, RAMPK, RAMPB, R60, TOF, NF };
    float q[24] NJ_ALIGN;
    const float hi = v->light[0] > F(680) ? v->light[0] : F(680), si = v->light[1] > F(684) ? v->light[1] : F(684);
    const float a0 = hi - 0.75f, dh = (hi + 0.75f) - a0, lo = F(660), dr = F(664) - lo;
    const int flat = dh >= -1e-5f && dh <= 1e-5f, b632 = p[632], b626 = p[626], b732 = p[732], calm = v->still[0] < 0.5f;
    q[TOP] = a0; q[IH] = flat ? 0.0f : 1.0f / dh; q[SIDE] = si; q[FLOOR] = F(688); q[LEAST] = flat ? 1.0f : 0.0f;
    q[S628] = F(628); q[R300] = 1.0f / 300.0f; q[S7] = 0.0f; q[RLO] = lo; q[RIH] = dr != 0.0f ? 1.0f / dr : 0.0f; q[RBASE] = v->base;
    q[AMT] = b632 ? fclamp01(F(640)) : 1.0f; q[S720] = F(720);
    q[RAMPK] = 2.05f; q[RAMPB] = 20.0f; q[R60] = 1.0f / 60.0f; q[TOF] = 65535.0f;
    /* the last step of the glow: towards 1 (or down to 0) by a part of what is left: g + (C1 - g) C2, no less than C3 */
    int last = 0;
    q[C1] = q[C2] = q[C3] = q[S16] = 0.0f;
    if (!b632) { if (!(v->still[0] < 0.5f)) { last = 1; q[C1] = 1.0f; q[C2] = 1.0f / 24.0f; } }
    else if (F(636) >= 1.0f) { last = 1; q[C1] = 1.0f - F(648); q[C2] = F(636) * (1.0f / 600.0f) * F(644); q[C3] = q[C1]; }
    else { last = 1; q[C1] = 1.0f; q[C2] = (1.0f - F(636)) * (1.0f / 60.0f) * F(640); }
    const int fade = p[724] && !b732 && calm && F(688) < 0.1f;
    const uint32_t b42 = p[668] ? 0u : ftou(F(660) * 255.0f), b43 = p[668] ? 255u : ftou(F(664) * 255.0f);
    float m1 = F(652) * 0.025f, m2 = F(656) * 0.025f;
    if (m1 > 1.0f) m1 = 1.0f;
    if (m2 > 1.0f) m2 = 1.0f;
    uint32_t w[8] NJ_ALIGN;
    memcpy(&w[0], p + 672, 4); memcpy(&w[1], p + 628, 4);
    w[2] = (v->b40 & 255u) << 24 | (ftou(F(692) * 255.0f) & 255u) << 16 | (b42 & 255u) << 8 | (b43 & 255u);
    w[3] = (ftou(m1 * 255.0f) & 255u) << 24 | (ftou(m2 * 255.0f) & 255u) << 16 | (uint32_t)(p[625] | (b632 ? 2u : 0u)) << 8;
    w[4] = (ftou(fclamp01(F(696)) * 255.0f) & 255u) << 24 | (ftou(fclamp01(F(700) * 0.5f) * 255.0f) & 255u) << 16 |
           (ftou(fclamp01(F(704) * 0.5f) * 255.0f) & 255u) << 8 | (v->b51 & 255u);
    w[5] = 0u; w[6] = 0u; w[7] = 0xFFFFFFFFu;
    /* what is near */
    ball_t dk[MOST], bl[MOST];
    float t[2][MOST][4] NJ_ALIGN;
    for (uint32_t k = 0; k < np; k++) {   /* full within a quarter of its reach */
        const float r = ((const float*)(const void*)(v->dark + 32 * k))[4], d = r - 0.25f * r;
        const int no = d >= -1e-5f && d <= 1e-5f;
        t[0][k][0] = no ? 0.0f : 1.0f / d; t[0][k][1] = no ? 1.0f : -0.25f * r * t[0][k][0];
        t[0][k][2] = ((const float*)(const void*)(v->dark + 32 * k))[5] * v->dark_k; t[0][k][3] = r;
    }
    for (uint32_t k = 0; k < ns; k++) {
        const float r = 1.6f * ((const float*)(const void*)(v->ball + 16 * k))[3];
        const int no = r >= -1e-5f && r <= 1e-5f;
        t[1][k][0] = no ? 0.0f : 1.0f / r; t[1][k][1] = no ? 1.0f : 0.0f; t[1][k][2] = 0.0f; t[1][k][3] = r;
    }
    for (uint32_t k = 0; k < np; k++) {
        const vf c = vld(v->dark + 32 * k), m = vld(t[0][k]);
        dk[k].x = vsplt(c, 0); dk[k].y = vsplt(c, 1); dk[k].z = vsplt(c, 2); dk[k].in = m; dk[k].st = vsplt(m, 2); dk[k].r = vsplt(m, 3);
    }
    for (uint32_t k = 0; k < ns; k++) {
        const vf c = vld(v->ball + 16 * k), m = vld(t[1][k]);
        bl[k].x = vsplt(c, 0); bl[k].y = vsplt(c, 1); bl[k].z = vsplt(c, 2); bl[k].in = m; bl[k].st = zero; bl[k].r = vsplt(m, 3);
    }
    const vf q0 = vldx(q, 0), q1 = vldx(q, 16), q2 = vldx(q, 32), q3 = vldx(q, 48), q4 = vldx(q, 64), q5 = vldx(q, 80);
    const vf top = vsplt(q0, 0), ih = vsplt(q0, 1), side = vsplt(q0, 2), r300 = vsplt(q1, 2), flr = vsplt(q0, 3), least = vsplt(q1, 0);
    const vf rlo = vsplt(q2, 0), rih = vsplt(q2, 1), rbase = vsplt(q2, 2), amt = vsplt(q2, 3), s720 = vsplt(q3, 0);
    const vf c1 = vsplt(q3, 1), c2 = vsplt(q3, 2), c3 = vsplt(q3, 3), rk = vsplt(q4, 1), rb = vsplt(q4, 2), r60 = vsplt(q4, 3), tof = vsplt(q5, 0);
    const vf w0 = vldx(w, 0), w1 = vldx(w, 16), dd = vsplt(w1, 0);
    const vu lastw = (vu)vec_sld(zero, vsplt(w1, 3), 4);   /* the fourth word */
    /* four states of 3 words out of 3 vectors */
    const vb pcur = PW(0, 3, 6, 0), pcur2 = PW(0, 1, 2, 5);
    const vb pw1 = PW(1, 4, 7, 0), pw12 = PW(0, 1, 2, 6), pw2 = PW(2, 5, 0, 0), pw22 = PW(0, 1, 4, 7), pv = PW(1, 3, 5, 7);
    const vb uvsc0 = PW(0, 1, 4, 5), uvsc1 = PW(2, 3, 6, 7);
    uint32_t ramp = v->ramp;
    const vu low = vec_sr(vec_splat_u32(-1), vec_splat_u32(-16));
    uint8_t* out = v->out;
    uint8_t* st = v->state;
    for (uint32_t i = 0; i < n; i += 4, out += 208, st += 48) {
        const uint8_t* const pp = v->pos + 16 * i;
        const vf p0 = vldx(pp, 0), p1 = vldx(pp, 16), p2 = vldx(pp, 32), p3 = vldx(pp, 48);
        vf x = p0, y = p1, z = p2, pw = p3;
        NJ_TRANSPOSE(x, y, z, pw);
        const vf s0 = vldx(st, 0), s1 = vldx(st, 16), s2 = vldx(st, 32);
        const vf uv0 = vldx(v->uv + 8 * i, 0), uv1 = vldx(v->uv + 8 * i, 16);
        vf g = permw(permw(s0, s1, pcur), s2, pcur2);
        vu e1 = (vu)permw(permw(s0, s1, pw1), s2, pw12);
        const vu e2 = (vu)permw(permw(s0, s1, pw2), s2, pw22);
        /* the shade */
        vf sum = zero;
        for (uint32_t k = 0; k < np; k++) {
            const vf dx = vec_sub(x, dk[k].x), dy = vec_sub(y, dk[k].y), dz = vec_sub(z, dk[k].z);
            const vf d2 = vec_max(vma(dz, dz, vma(dy, dy, vmul(dx, dx))), tiny), len = vmul(d2, vrsq(d2));
            const vf far = vclamp01(vma(len, vsplt(dk[k].in, 0), vsplt(dk[k].in, 1)));
            sum = vec_add(sum, vec_andc(vmul(vec_sub(one, far), dk[k].st), (vf)vec_cmpgt(len, dk[k].r)));
        }
        const vf ht = vec_max(vclamp01(vmul(vec_sub(y, top), ih)), least);
        const vf shade = vec_max(vnms(side, ht, side), vec_max(flr, sum));
        /* the glow */
        if (p[724]) {
            const vf at = vmul(vec_sub(permw(uv0, uv1, pv), rlo), rih), full = vec_add(rbase, at);
            for (uint32_t k = 0; k < ns; k++) {
                const vf dx = vec_sub(x, bl[k].x), dy = vec_sub(y, bl[k].y), dz = vec_sub(z, bl[k].z);
                const vf d2 = vec_max(vma(dz, dz, vma(dy, dy, vmul(dx, dx))), tiny), len = vmul(d2, vrsq(d2));
                const vu out_ = (vu)vec_cmpgt(len, bl[k].r);
                if (vec_all_lt((vi)out_, vec_splat_s32(0))) continue;
                const vf far = vclamp01(vma(len, vsplt(bl[k].in, 0), vsplt(bl[k].in, 1)));
                const vf to = vclamp01(vec_max(g, vmul(full, vec_sub(one, far))));
                g = vsel(vma(amt, vec_sub(to, g), g), g, out_);
            }
            if (b732) {
                if (ramp) {
                    const vf r8 = b626 ? vsplt(q1, 1) : vec_max(g, s720);
                    const vf r = vclamp01(vmul(vec_sub(vec_sub(vmul(r8, rk), at), rbase), rb));
                    const vf up = vclamp01(vma(vec_sub(one, g), r60, g));
                    vu m = (vu)vec_cmpgt(one, r);
#define RAMP(k) if (i + (k) < n && ramp && !vec_all_eq(vspltu(m, k), vec_splat_u32(0))) ramp--; else m = vec_andc(m, k_lane[k]);
                    static const vu k_lane[4] = { { ~0u, 0, 0, 0 }, { 0, ~0u, 0, 0 }, { 0, 0, ~0u, 0 }, { 0, 0, 0, ~0u } };
                    RAMP(0) RAMP(1) RAMP(2) RAMP(3)
#undef RAMP
                    g = vsel(g, up, m);
                }
            } else if (fade) g = vclamp01(vnms(g, r300, g));   /* 1/300 */
            if (last) g = vec_min(vec_max(vma(vec_sub(c1, g), c2, g), c3), one);
        }
        const vf shown = vec_max(g, s720);
        const vu left = b632 ? vec_and(vec_ctu(vmul(vclamp01(vec_sub(one, shown)), tof), 0), low) : vec_splat_u32(0);
        e1 = vec_or(vec_and(e1, low), vec_sl(left, vec_splat_u32(-16)));
        /* the fourth byte of word 11: the greater of the state's two numbers, the second halved */
        const vu b47 = vec_sr(vec_max(vec_and(e1, low), vec_sr(e2, vec_add(vec_splat_u32(8), vec_add(vec_splat_u32(8), vec_splat_u32(1))))), vec_splat_u32(8));
        const vf nv = vld(v->nrm + 4 * i);
        const vf t0 = vec_mergeh(shade, shown), t1 = vec_mergel(shade, shown);
        const vf A0 = vsel(p0, vsplt(nv, 0), lastw), A1 = vsel(p1, vsplt(nv, 1), lastw), A2 = vsel(p2, vsplt(nv, 2), lastw), A3 = vsel(p3, nv, lastw);
        const vf B0 = permw(uv0, t0, uvsc0), B1 = permw(uv0, t0, uvsc1), B2 = permw(uv1, t1, uvsc0), B3 = permw(uv1, t1, uvsc1);
        const vu bw = vec_or(b47, (vu)vsplt(w0, 3));
        const vf C0 = vsel(w0, vsplt((vf)bw, 0), lastw), C1 = vsel(w0, vsplt((vf)bw, 1), lastw), C2 = vsel(w0, vsplt((vf)bw, 2), lastw), C3 = vsel(w0, (vf)bw, lastw);
        const vf n0 = permw((vf)e1, g, PW(4, 0, 0, 5)), h0 = permw(n0, (vf)e2, PW(0, 1, 4, 3));
        const vf n1 = permw((vf)e1, (vf)e2, PW(1, 5, 0, 2)), h1 = permw(n1, g, PW(0, 1, 6, 3));
        const vf n2 = permw((vf)e2, g, PW(2, 7, 0, 3)), h2 = permw(n2, (vf)e1, PW(0, 1, 7, 3));
        vf tail[13];
        uint8_t* o = out;
        const int part = n - i < 4;
        if (part) o = (uint8_t*)tail;
        vstx(A0, 0, o); vstx(B0, 16, o); vstx(C0, 32, o); vstx(vec_sld(dd, A1, 12), 48, o);
        vstx(vec_sld(A1, B1, 12), 64, o); vstx(vec_sld(B1, C1, 12), 80, o); vstx(vec_sld(C1, vec_sld(dd, A2, 12), 12), 96, o);
        vstx(vec_sld(A2, B2, 8), 112, o); vstx(vec_sld(B2, C2, 8), 128, o); vstx(vec_sld(C2, vec_sld(dd, A3, 12), 8), 144, o);
        vstx(vec_sld(A3, B3, 4), 160, o); vstx(vec_sld(B3, C3, 4), 176, o); vstx(vec_sld(C3, dd, 4), 192, o);
        if (!part) { vstx(h0, 0, st); vstx(h1, 16, st); vstx(h2, 32, st); }
        else {
            vf keep[3];
            memcpy(out, tail, 52u * (n - i));
            keep[0] = h0; keep[1] = h1; keep[2] = h2;
            memcpy(st, keep, 12u * (n - i));
        }
    }
#undef F
    return 1;
}

/* ---- 6 ClothRender, the pass before: what the cloth's points weigh, and the middles of three sorts of them: those the
 * band that runs along the cloth is on, those away from its lit end, those close to it. The counts and the sums' divides
 * included. ---- */
void j360_cloth_sums(const uint8_t* p, const uint8_t* pos, const uint8_t* uv, uint8_t* state, uint8_t* sums, float base, uint32_t n)
{
#define F(o) (*(const float*)(const void*)(p + (o)))
    const float lo = F(660), dr = F(664) - lo;
    float q[8] NJ_ALIGN;
    q[0] = p[626] ? F(628) : 0.0f; q[1] = lo; q[2] = dr != 0.0f ? 1.0f / dr : 0.0f; q[3] = base;
    q[4] = 1.0f - F(672); q[5] = 20.0f; q[6] = F(720); q[7] = 2.05f;
#undef F
    static const float k_lim[4] NJ_ALIGN = { 0.05f, 0.2f, 0.0f, 0.0f };
    static const vu k_n[4] = { { 0, 0, 0, 0 }, { ~0u, 0, 0, 0 }, { ~0u, ~0u, 0, 0 }, { ~0u, ~0u, ~0u, 0 } };
    const vf q0 = vldx(q, 0), q1 = vldx(q, 16), lim = vld(k_lim), zero = vzero(), one = vone(), half = vhalf();
    const vf fix = vsplt(q0, 0), rlo = vsplt(q0, 1), rih = vsplt(q0, 2), rbase = vsplt(q0, 3), end = vsplt(q1, 0), k20 = vsplt(q1, 1), s720 = vsplt(q1, 2), rk = vsplt(q1, 3);
    const vf near = vsplt(lim, 0), mid = vsplt(lim, 1);
    const vb pcur = PW(0, 3, 6, 0), pcur2 = PW(0, 1, 2, 5), pv = PW(1, 3, 5, 7);
    const int set0 = p[725], set1 = p[726], fixed = p[626];
    vf sw = zero, sx[3] = { zero, zero, zero }, sy[3] = { zero, zero, zero }, sz[3] = { zero, zero, zero }, su[3] = { zero, zero, zero };
    vu cnt[3] = { (vu)zero, (vu)zero, (vu)zero };
    for (uint32_t i = 0; i < n; i += 4) {
        vf x = vldx(pos, 16 * i), y = vldx(pos, 16 * i + 16), z = vldx(pos, 16 * i + 32), u = vldx(pos, 16 * i + 48);
        const uint8_t* const st = state + 12 * i;
        vf g = permw(permw(vldx(st, 0), vldx(st, 16), pcur), vldx(st, 32), pcur2);
        const vf v = permw(vldx(uv, 8 * i), vldx(uv, 8 * i + 16), pv);
        NJ_TRANSPOSE(x, y, z, u);
        if (set0) g = zero;
        if (set1) g = one;
        const vf at = vmul(vec_sub(v, rlo), rih), r = fixed ? fix : vec_max(g, s720);
        vf w = vclamp01(vmul(vec_sub(vec_sub(vmul(r, rk), at), rbase), k20));
        const vf d = vec_sub(v, end), far = vec_max(d, vec_sub(zero, d));
        vu live = (vu)vec_splat_s32(-1);
        if (n - i < 4) live = k_n[n - i];
        w = (vf)vec_and((vu)w, live);
        sw = vec_add(sw, w);
        vu m[3];
        m[0] = (vu)vec_cmpgt(vnms(vec_max(vec_sub(w, half), vec_sub(half, w)), vec_add(one, one), one), zero);
        m[1] = vec_nor((vu)vec_cmpgt(far, near), (vu)zero);
        m[2] = vec_nor((vu)vec_cmpgt(far, mid), (vu)zero);
        for (int k = 0; k < 3; k++) {
            const vu a = vec_and(m[k], live);
            sx[k] = vec_add(sx[k], (vf)vec_and((vu)x, a)); sy[k] = vec_add(sy[k], (vf)vec_and((vu)y, a));
            sz[k] = vec_add(sz[k], (vf)vec_and((vu)z, a)); su[k] = vec_add(su[k], (vf)vec_and((vu)u, a));
            cnt[k] = vec_sub(cnt[k], a);
        }
    }
    if (set0 || set1) for (uint32_t i = 0; i < n; i++) *(float*)(void*)(state + 12 * i) = set1 ? 1.0f : 0.0f;
    float t[4] NJ_ALIGN;
    uint32_t c[3][4] NJ_ALIGN;
    vst(sw, t);
    for (int k = 0; k < 3; k++) {
        vf a = sx[k], b = sy[k], e = sz[k], f = su[k];
        NJ_TRANSPOSE(a, b, e, f);
        vst(vec_add(vld(sums + 0x40 + 16 * k), vec_add(vec_add(a, b), vec_add(e, f))), sums + 0x40 + 16 * k);
        vec_st(cnt[k], 0, c[k]);
    }
    float* const weigh = (float*)(void*)(sums + 120);
    *weigh = (*weigh + t[0] + t[1] + t[2] + t[3]) / (float)(int32_t)n;
    for (int k = 0; k < 3; k++) {
        const uint32_t m = c[k][0] + c[k][1] + c[k][2] + c[k][3];
        float* const o = (float*)(void*)(sums + 0x40 + 16 * k);
        if (m) { const float r = 1.0f / (float)(int32_t)m; for (int j = 0; j < 4; j++) o[j] *= r; }
    }
}
/* the first n of the cloth's indices, base added */
void j360_cloth_base(uint8_t* idx, uint32_t base, uint32_t n)
{
    const uint16_t b[8] NJ_ALIGN = { (uint16_t)base };
    const vh add = vec_splat((vh)vec_ld(0, (const unsigned char*)b), 0);
    uint32_t i = 0;
    for (; i + 8 <= n; i += 8, idx += 16) vec_st(vec_add(vec_ld(0, (const short*)(const void*)idx), add), 0, (short*)(void*)idx);
    for (uint16_t* h = (uint16_t*)(void*)idx; i < n; i++, h++) *h = (uint16_t)(*h + base);
}
