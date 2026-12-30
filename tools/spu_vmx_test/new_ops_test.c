/* journey360: the VMX forms added in round 10 (ps3recomp runtime/spu/spu_helpers_vmx.h) against the scalar SPU
 * helpers, on a big-endian AltiVec host (run.sh: qemu). Integer forms must match bit for bit; the conversions may
 * round where the SPU truncates (integers past 2^24) and take a NaN pattern as 0. */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "spu_helpers.h"
#if !PS3_U128_VMX
#error "build for a big-endian AltiVec host (-mcpu=cell)"
#endif
static uint64_t s_rng = 0x9E3779B97F4A7C15ull;
static uint32_t r32(void) { s_rng ^= s_rng << 13; s_rng ^= s_rng >> 7; s_rng ^= s_rng << 17; return (uint32_t)(s_rng >> 16); }
static u128 rnd(void)
{
    u128 r;
    const uint32_t k = r32() % 5;
    for (int i = 0; i < 4; i++) r._u32[i] = k == 0 ? r32() & 0x7F : k == 1 ? r32() >> (r32() & 31) : k == 2 ? (r32() & 1 ? ~0u : 0u) : r32();
    return r;
}
static int s_fail; static unsigned s_n, s_ulp;
static void chk(const char* op, int imm, u128 a, u128 b, u128 w, u128 g)
{
    s_n++;
    if (!memcmp(&w, &g, 16)) return;
    if (s_fail++ < 20) printf("FAIL %s %d a %08X %08X %08X %08X b %08X %08X want %08X %08X %08X %08X got %08X %08X %08X %08X\n", op, imm,
        a._u32[0], a._u32[1], a._u32[2], a._u32[3], b._u32[0], b._u32[1], w._u32[0], w._u32[1], w._u32[2], w._u32[3],
        g._u32[0], g._u32[1], g._u32[2], g._u32[3]);
}
static void chkf(const char* op, int imm, u128 a, u128 w, u128 g, int to_float)
{
    s_n++;
    for (int i = 0; i < 4; i++) {
        const uint32_t x = w._u32[i], y = g._u32[i], v = a._u32[i];
        if (x == y) continue;
        if (to_float && y == x + 1u) { s_ulp++; continue; }                      /* rounded up, not truncated */
        if (!to_float && (v & 0x7F800000u) == 0x7F800000u && (v & 0x7FFFFFu)) continue;   /* a NaN pattern */
        if (s_fail++ < 20) printf("FAIL %s %d lane %08X want %08X got %08X\n", op, imm, v, x, y);
    }
}
int main(void)
{
    const u128 Z = spu_zero();
    for (int k = 0; k < 60000; k++) {
        const u128 a = rnd(), b = rnd();
        chk("avgb", 0, a, b, spu_avgb(a, b), spu_vmx_avgb(a, b));
        chk("absdb", 0, a, b, spu_absdb(a, b), spu_vmx_absdb(a, b));
        chk("gbb", 0, a, Z, spu_gbb(a), spu_vmx_gbb(a));
        chk("gbh", 0, a, Z, spu_gbh(a), spu_vmx_gbh(a));
        chk("fsmb", 0, a, Z, spu_fsmb(a), spu_vmx_fsmb(a));
        chk("fsmh", 0, a, Z, spu_fsmh(a), spu_vmx_fsmh(a));
        chk("lsb", 0, a, Z, spu_fsmb(spu_gbb(a)), spu_lsb_mask(a));
        chk("clz", 0, a, Z, spu_clz(a), spu_vmx_clz(a));
        chk("rotqbi", 0, a, b, spu_rotqbi(a, b), spu_vmx_rotqbi(a, b));
        chk("rotqbii", k & 7, a, Z, spu_rotqbii(a, k & 7), spu_vmx_rotqbii(a, k & 7));
        const int c = 155 - (int)(r32() % 40) + (int)(r32() % 8), d = 173 - (int)(r32() % 40) + (int)(r32() % 8);
        chkf("csflt", c, a, spu_csflt_ref(a, c), spu_vmxa_csflt(a, c), 1);
        chkf("cuflt", c, a, spu_cuflt_ref(a, c), spu_vmxa_cuflt(a, c), 1);
        u128 f; for (int i = 0; i < 4; i++) f._u32[i] = (r32() & 0x807FFFFFu) | ((90 + r32() % 80) << 23);
        chkf("cflts", d, f, spu_cflts_ref(f, d), spu_vmxa_cflts(f, d), 0);
        chkf("cfltu", d, f, spu_cfltu_ref(f, d), spu_vmxa_cfltu(f, d), 0);
        chkf("cflts", d, a, spu_cflts_ref(a, d), spu_vmxa_cflts(a, d), 0);
    }
    printf("%u checks, %d failed, %u conversions rounded up\n", s_n, s_fail, s_ulp);
    return s_fail != 0;
}
