/* journey360 (round 12): the SPURS jobs a frame spends its time in, written for the Xenon: straight on main memory, no
 * local store, no DMA, four points at a time. Each takes the job's descriptor, does what the job's own code does (floats
 * to the last bits or two), and returns 1, or 0 before touching anything to leave the job to its lifted code.
 * J360_NATIVE: 0 lifted code only, 1 (default) native, 2 the same but with every result in the original's form, for
 * replays against recorded jobs (tools/jobcost); J360_NATIVE_OFF=<image>[,...]: those jobs lifted (a job that shares a
 * private form with others takes them along, j360_native.c). */
#ifndef J360_NATIVE_H
#define J360_NATIVE_H
#include <altivec.h>
#include <stdint.h>
#include <string.h>
#undef vector
#undef pixel
#undef bool

typedef __vector float vf;
typedef __vector unsigned int vu;
typedef __vector signed int vi;
typedef __vector unsigned char vb;
typedef __vector signed short vh;
#define NJ static inline __attribute__((always_inline))
#define NJ_ALIGN __attribute__((aligned(128)))

typedef int (*nj_fn)(const uint32_t* job, uint32_t desc_size);
extern int g_nj_compat;   /* J360_NATIVE=2 */

/* the descriptor: DMA list entry i's address, and the user data's words by their offset in the descriptor */
#define IN(i)    ((uint8_t*)(uintptr_t)job[13 + 2 * (i)])
#define INSZ(i)  (job[12 + 2 * (i)] & 0x7FFFu)
#define LISTN()  ((job[2] & 0xFFFFu) >> 3)
#define USER(o)  (job[(o) >> 2])
#define USERF(o) (*(const float*)&job[(o) >> 2])
#define USERP(o) ((uint8_t*)(uintptr_t)job[(o) >> 2])

/* One word of a vector in all four. Not vec_splat: GCC takes the word out through memory (load-hit-store). */
#define NJ_SPLAT(name, T) \
    NJ T name(T v, const int k) { T r; __asm__("vspltw %0,%1,%2" : "=v"(r) : "v"(v), "i"(k)); return r; }
NJ_SPLAT(vsplt, vf)
NJ_SPLAT(vspltu, vu)
NJ vf vld(const void* p) { return vec_ld(0, (const float*)p); }
NJ vf vldx(const void* p, long o) { return vec_ld(o, (const float*)p); }
NJ void vst(vf v, void* p) { vec_st(v, 0, (float*)p); }
NJ void vstx(vf v, long o, void* p) { vec_st(v, o, (float*)p); }
NJ vf vzero(void) { return (vf)vec_splat_u32(0); }
NJ vf vone(void) { return vec_ctf(vec_splat_s32(1), 0); }
NJ vf vhalf(void) { return vec_ctf(vec_splat_s32(1), 1); }
NJ vf vmul(vf a, vf b) { return vec_madd(a, b, vzero()); }
NJ vf vma(vf a, vf b, vf c) { return vec_madd(a, b, c); }       /* ab + c */
NJ vf vnms(vf a, vf b, vf c) { return vec_nmsub(a, b, c); }     /* c - ab */
NJ vf vlerp(vf a, vf b, vf t) { return vec_madd(vec_sub(b, a), t, a); }
NJ vf vclamp01(vf v) { return vec_min(vec_max(v, vzero()), vone()); }
NJ vf vsel(vf a, vf b, vu m) { return vec_sel(a, b, m); }
NJ vf vsl4(vf a, vf b) { return vec_sld(a, b, 4); }             /* a1 a2 a3 b0 */
NJ vf vsr4(vf a, vf b) { return vec_sld(a, b, 12); }            /* a3 b0 b1 b2 */
/* The Xenon's estimates are good to 12 bits; the test host's are exact, so they are cut to 12 there. */
#if defined(__linux__)
NJ vf vcoarse(vf e) { return (vf)vec_and((vu)e, vec_splats(0xFFFFF000u)); }
#else
NJ vf vcoarse(vf e) { return e; }
#endif
NJ vf vrsq(vf d) { const vf e = vcoarse(vec_rsqrte(d)); return vma(vmul(e, vhalf()), vnms(vmul(d, e), e, vone()), e); }
NJ vf vrcp(vf d) { const vf e = vcoarse(vec_re(d)); return vma(vnms(d, e, vone()), e, e); }
/* four vectors of a point each to x, y, z, w of four points, and back (the same step) */
#define NJ_TRANSPOSE(a, b, c, d) do { \
        const vf t0_ = vec_mergeh(a, c), t1_ = vec_mergeh(b, d), t2_ = vec_mergel(a, c), t3_ = vec_mergel(b, d); \
        (a) = vec_mergeh(t0_, t1_); (b) = vec_mergel(t0_, t1_); (c) = vec_mergeh(t2_, t3_); (d) = vec_mergel(t2_, t3_); \
    } while (0)
/* the same statement for lanes k = 0..3 (arrays of four vectors: kept in registers), so that each waits for none */
#define K4(...) do { { enum { k = 0 }; __VA_ARGS__; } { enum { k = 1 }; __VA_ARGS__; } { enum { k = 2 }; __VA_ARGS__; } \
                     { enum { k = 3 }; __VA_ARGS__; } } while (0)
#define K2(...) do { { enum { k = 0 }; __VA_ARGS__; } { enum { k = 1 }; __VA_ARGS__; } } while (0)

/* Reading ahead, and an output line about to be written whole cleared instead of fetched (128 bytes on both). The test
 * host marks each for the cost model (tools/jobcost/xenon_cost.c) with a load or store of r0. */
#if defined(__linux__)
#define NJ_DCBT(p) __asm__ volatile("lbz 0,0(%0)" :: "b"(p) : "r0")
#define NJ_DCBZ(p) __asm__ volatile("stb 0,0(%0); dcbz 0,%0" :: "b"(p) : "memory")
#else
#define NJ_DCBT(p) __asm__ volatile("dcbt 0,%0" :: "r"(p))
#define NJ_DCBZ(p) __asm__ volatile("dcbzl 0,%0" :: "r"(p) : "memory")
#endif
/* [p, p + n) is written next, up to end: its lines, those that lie wholly before end and start at or after p */
NJ void nj_clear(uint8_t* p, uint32_t n, const uint8_t* end)
{
    for (uint8_t* q = (uint8_t*)(((uintptr_t)p + 127u) & ~(uintptr_t)127u); q < p + n && q + 128 <= end; q += 128) NJ_DCBZ(q);
}
/* n bytes of 0, on a vector and a multiple of one */
NJ void nj_zero(uint8_t* p, uint32_t n)
{
    uint8_t* const e = p + n;
    while (p < e && ((uintptr_t)p & 127u)) { vec_st(vec_splat_u32(0), 0, (unsigned int*)p); p += 16; }
    for (; p + 128 <= e; p += 128) NJ_DCBZ(p);
    for (; p < e; p += 16) vec_st(vec_splat_u32(0), 0, (unsigned int*)p);
}
/* the lines of [p + ahead, p + ahead + n), as far as end */
NJ void nj_ahead(const void* p0, uint32_t ahead, uint32_t n, const void* end)
{
    const uint8_t* const p = (const uint8_t*)p0 + ahead;
    for (uint32_t i = 0; i < n; i += 128) if (p + i < (const uint8_t*)end) NJ_DCBT(p + i);
}

/* float parameters into vectors: put them all in an aligned array first, then take each with vsplt (one wait, not n) */
typedef union { float f[4]; vf v; } nj_f4;

/* 0..255 as floats: a byte to a float without a trip through memory */
extern float g_nj_bytes[256];
NJ const float* nj_bytes(void)
{
    if (g_nj_bytes[255] != 255.0f) for (int i = 0; i < 256; i++) g_nj_bytes[i] = (float)i;
    return g_nj_bytes;
}

/* The dune tiles' record (0x80 bytes; the game's own table) */
typedef struct {
    uint32_t size, ofs, h, sim;      /* the side's length (whole metres); three grids of 64 x 64 floats */
    uint32_t n, w14[3];              /* normals */
    float    w20[4];
    float    mn[4], mx[4];
    uint32_t w50[2], idx, verts;     /* its number in the level's grid; 64 x 64 vertices */
    uint32_t w60[4], w70[4];
} nj_tile;
/* the frame's settings and eye (0x80 bytes) */
typedef struct {
    float w00[16];
    float eye[4], w50[4], w60[4], w70[4];
} nj_cfg;

int nj_blend_lod_norms(const uint32_t*, uint32_t);   /* image 1 */
int nj_cloth_occlusion(const uint32_t*, uint32_t);   /* 3 */
int nj_dune_add_fluid(const uint32_t*, uint32_t);    /* 7 */
int nj_dune_add_loose(const uint32_t*, uint32_t);    /* 8 */
int nj_add_pos_diffs(const uint32_t*, uint32_t);     /* 10 */
int nj_border_norms(const uint32_t*, uint32_t);      /* 12 */
int nj_border_pos(const uint32_t*, uint32_t);        /* 13 */
int nj_blend_lod_ao(const uint32_t*, uint32_t);      /* 14 */
int nj_blend_lod_pos(const uint32_t*, uint32_t);     /* 15 */
int nj_blur_ao(const uint32_t*, uint32_t);           /* 16 */
int nj_gen_ao(const uint32_t*, uint32_t);            /* 17 */
int nj_gen_hm_tex(const uint32_t*, uint32_t);        /* 18 */
int nj_gen_idxs(const uint32_t*, uint32_t);          /* 19 */
int nj_gen_lin_buff(const uint32_t*, uint32_t);      /* 20 */
int nj_gen_norms(const uint32_t*, uint32_t);         /* 21 */
int nj_gen_offsets(const uint32_t*, uint32_t);       /* 22 */
int nj_gen_tex(const uint32_t*, uint32_t);           /* 23 */
int nj_gen_verts(const uint32_t*, uint32_t);         /* 24 */
int nj_sample_env_color(const uint32_t*, uint32_t);  /* 26 */
int nj_dune_sim(const uint32_t*, uint32_t);          /* 27 */
int nj_sand_relax(const uint32_t*, uint32_t);        /* 41 */
int nj_sand_sort(const uint32_t*, uint32_t);         /* 42 */
int nj_sand_update(const uint32_t*, uint32_t);       /* 44 */
int nj_fluid_rests(uint32_t heights);
uint32_t nj_grains_rest(void);                       /* which rest it is, 0 while they move */
int nj_sand_blit(const uint32_t*, uint32_t);         /* 38 */
int nj_fluid_bspline(const uint32_t*, uint32_t);     /* 29 */
int nj_fluid_sim(const uint32_t*, uint32_t);         /* 30 */
#endif
