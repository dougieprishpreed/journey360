/* journey360: the guest pager's codec (j360_pager.c): LZ77 with byte tokens in LZ4's shape, 16-bit big-endian offsets,
 * for one 64 KB block at a time. Integer code only: j360_unpack runs inside the console's fault handler. */
#ifndef J360_PACK_H
#define J360_PACK_H
#include <stdint.h>
#include <string.h>

enum { J360_BLOCK = 0x10000, J360_HASH_BITS = 12 };

static inline uint32_t j360_rd32(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return v; }
static inline void j360_cp8(uint8_t* d, const uint8_t* s) { uint32_t a, b; memcpy(&a, s, 4); memcpy(&b, s + 4, 4); memcpy(d, &a, 4); memcpy(d + 4, &b, 4); }

/* src: J360_BLOCK bytes. Returns the packed size, 0 when it would pass `cap`. `hash`: 1 << J360_HASH_BITS entries. */
static uint32_t j360_pack(const uint8_t* src, uint8_t* dst, uint32_t cap, uint16_t* hash)
{
    const uint32_t n = J360_BLOCK, last = n - 12u;   /* no match starts or reaches past here: the tail is literals */
    memset(hash, 0, sizeof(uint16_t) << J360_HASH_BITS);
    uint32_t i = 1, lit = 0, o = 0, miss = 0;
    while (i < last) {
        const uint32_t v = j360_rd32(src + i);
        const uint32_t h = (v * 2654435761u) >> (32 - J360_HASH_BITS);
        const uint32_t m = hash[h];
        hash[h] = (uint16_t)i;
        if (m >= i || j360_rd32(src + m) != v) { i += 1u + (miss++ >> 5); continue; }
        miss = 0;
        uint32_t s = i, r = m;
        while (s > lit && r > 0 && src[s - 1] == src[r - 1]) { s--; r--; }
        uint32_t e = i + 4, q = m + 4;
        while (e + 4 <= last && j360_rd32(src + e) == j360_rd32(src + q)) { e += 4; q += 4; }
        while (e < last && src[e] == src[q]) { e++; q++; }
        const uint32_t nl = s - lit, ml = e - s - 4u, off = s - r;
        if (o + nl + nl / 255u + ml / 255u + 8u > cap) return 0;
        uint8_t* const t = dst + o++;
        *t = (uint8_t)((nl < 15 ? nl : 15) << 4 | (ml < 15 ? ml : 15));
        if (nl >= 15) { uint32_t x = nl - 15; while (x >= 255) { dst[o++] = 255; x -= 255; } dst[o++] = (uint8_t)x; }
        memcpy(dst + o, src + lit, nl); o += nl;
        dst[o++] = (uint8_t)(off >> 8); dst[o++] = (uint8_t)off;
        if (ml >= 15) { uint32_t x = ml - 15; while (x >= 255) { dst[o++] = 255; x -= 255; } dst[o++] = (uint8_t)x; }
        if (e - 2 < last) hash[(j360_rd32(src + e - 2) * 2654435761u) >> (32 - J360_HASH_BITS)] = (uint16_t)(e - 2);
        i = lit = e;
    }
    const uint32_t nl = n - lit;
    if (o + nl + nl / 255u + 2u > cap) return 0;
    dst[o++] = (uint8_t)((nl < 15 ? nl : 15) << 4);
    if (nl >= 15) { uint32_t x = nl - 15; while (x >= 255) { dst[o++] = 255; x -= 255; } dst[o++] = (uint8_t)x; }
    memcpy(dst + o, src + lit, nl); o += nl;
    return o;
}

/* 1 when exactly J360_BLOCK bytes came out of the n at src. */
static int j360_unpack(const uint8_t* src, uint32_t n, uint8_t* dst)
{
    const uint8_t* ip = src; const uint8_t* const iend = src + n;
    uint8_t* op = dst; uint8_t* const oend = dst + J360_BLOCK;
    while (ip < iend) {
        const uint32_t t = *ip++;
        uint32_t nl = t >> 4;
        if (nl == 15) { uint32_t x; do { if (ip >= iend) return 0; x = *ip++; nl += x; } while (x == 255); }
        if (nl > (uint32_t)(iend - ip) || nl > (uint32_t)(oend - op)) return 0;
        if (nl <= 16 && iend - ip >= 16 && oend - op >= 16) { j360_cp8(op, ip); j360_cp8(op + 8, ip + 8); }
        else memcpy(op, ip, nl);
        op += nl; ip += nl;
        if (op == oend) return 1;
        if (iend - ip < 2) return 0;
        const uint32_t off = (uint32_t)ip[0] << 8 | ip[1]; ip += 2;
        uint32_t ml = t & 15;
        if (ml == 15) { uint32_t x; do { if (ip >= iend) return 0; x = *ip++; ml += x; } while (x == 255); }
        ml += 4;
        if (!off || off > (uint32_t)(op - dst) || ml > (uint32_t)(oend - op)) return 0;
        const uint8_t* m = op - off;
        uint8_t* const e = op + ml;
        if (off >= 8 && oend - e >= 8) { do { j360_cp8(op, m); op += 8; m += 8; } while (op < e); }
        else if (off == 4 && !(ml & 3)) { const uint32_t v = j360_rd32(m); do { memcpy(op, &v, 4); op += 4; } while (op < e); }
        else if (off == 1) memset(op, *m, ml);
        else do *op++ = *m++; while (op < e);
        op = e;
    }
    return 0;
}
#endif
