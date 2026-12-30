/* journey360: the small integers as floats (tools/xsdk/spu_scalar.py): int to float on the Xenon goes through memory,
 * a load-hit-store of ~40 cycles; a table look-up is a load. */
#define T1(n) (float)(n)
#define T4(n) T1(n), T1((n) + 1), T1((n) + 2), T1((n) + 3)
#define T16(n) T4(n), T4((n) + 4), T4((n) + 8), T4((n) + 12)
#define T64(n) T16(n), T16((n) + 16), T16((n) + 32), T16((n) + 48)
#define T256(n) T64(n), T64((n) + 64), T64((n) + 128), T64((n) + 192)
extern const float g_f360_i2f[2048];
const float g_f360_i2f[2048] __attribute__((aligned(128))) = {
	T256(0), T256(256), T256(512), T256(768), T256(1024), T256(1280), T256(1536), T256(1792)
};
/* the SPU's insertion controls (cbd, chd, cwd, cdd) by position */
#if defined(__ALTIVEC__)
#include <altivec.h>
typedef __vector unsigned int f360_vt;
extern const f360_vt g_f360_ctl1[16];
const f360_vt g_f360_ctl1[16] = {
	{ 0x03111213u, 0x14151617u, 0x18191A1Bu, 0x1C1D1E1Fu },
	{ 0x10031213u, 0x14151617u, 0x18191A1Bu, 0x1C1D1E1Fu },
	{ 0x10110313u, 0x14151617u, 0x18191A1Bu, 0x1C1D1E1Fu },
	{ 0x10111203u, 0x14151617u, 0x18191A1Bu, 0x1C1D1E1Fu },
	{ 0x10111213u, 0x03151617u, 0x18191A1Bu, 0x1C1D1E1Fu },
	{ 0x10111213u, 0x14031617u, 0x18191A1Bu, 0x1C1D1E1Fu },
	{ 0x10111213u, 0x14150317u, 0x18191A1Bu, 0x1C1D1E1Fu },
	{ 0x10111213u, 0x14151603u, 0x18191A1Bu, 0x1C1D1E1Fu },
	{ 0x10111213u, 0x14151617u, 0x03191A1Bu, 0x1C1D1E1Fu },
	{ 0x10111213u, 0x14151617u, 0x18031A1Bu, 0x1C1D1E1Fu },
	{ 0x10111213u, 0x14151617u, 0x1819031Bu, 0x1C1D1E1Fu },
	{ 0x10111213u, 0x14151617u, 0x18191A03u, 0x1C1D1E1Fu },
	{ 0x10111213u, 0x14151617u, 0x18191A1Bu, 0x031D1E1Fu },
	{ 0x10111213u, 0x14151617u, 0x18191A1Bu, 0x1C031E1Fu },
	{ 0x10111213u, 0x14151617u, 0x18191A1Bu, 0x1C1D031Fu },
	{ 0x10111213u, 0x14151617u, 0x18191A1Bu, 0x1C1D1E03u } };
extern const f360_vt g_f360_ctl2[8];
const f360_vt g_f360_ctl2[8] = {
	{ 0x02031213u, 0x14151617u, 0x18191A1Bu, 0x1C1D1E1Fu },
	{ 0x10110203u, 0x14151617u, 0x18191A1Bu, 0x1C1D1E1Fu },
	{ 0x10111213u, 0x02031617u, 0x18191A1Bu, 0x1C1D1E1Fu },
	{ 0x10111213u, 0x14150203u, 0x18191A1Bu, 0x1C1D1E1Fu },
	{ 0x10111213u, 0x14151617u, 0x02031A1Bu, 0x1C1D1E1Fu },
	{ 0x10111213u, 0x14151617u, 0x18190203u, 0x1C1D1E1Fu },
	{ 0x10111213u, 0x14151617u, 0x18191A1Bu, 0x02031E1Fu },
	{ 0x10111213u, 0x14151617u, 0x18191A1Bu, 0x1C1D0203u } };
extern const f360_vt g_f360_ctl4[4];
const f360_vt g_f360_ctl4[4] = {
	{ 0x00010203u, 0x14151617u, 0x18191A1Bu, 0x1C1D1E1Fu },
	{ 0x10111213u, 0x00010203u, 0x18191A1Bu, 0x1C1D1E1Fu },
	{ 0x10111213u, 0x14151617u, 0x00010203u, 0x1C1D1E1Fu },
	{ 0x10111213u, 0x14151617u, 0x18191A1Bu, 0x00010203u } };
extern const f360_vt g_f360_ctl8[2];
const f360_vt g_f360_ctl8[2] = {
	{ 0x00010203u, 0x04050607u, 0x18191A1Bu, 0x1C1D1E1Fu },
	{ 0x10111213u, 0x14151617u, 0x00010203u, 0x04050607u } };
#endif
