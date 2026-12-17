/* journey360: lifted SPU images whose floats must saturate as the SPU's do, at the cost of the approximate forms.
 *
 * ps3recomp's approximate SPU floats (spu_helpers_vmx.h, SPU_VMX_APPROX_FLOAT) are the host's IEEE floats: an overflow
 * gives inf. The SPU's single precision has no inf or NaN; an overflow gives the largest float of its sign. That
 * matters where a job divides by a value that can be 0 with the SPU's idiom e = frest(d), q = n * e, r = n - q * d,
 * q += r * e: frest(0) is the largest float, n * e overflows to inf, inf * 0 is NaN and the job's state stays NaN for
 * good (the scarf's cloth, the sand particles: notes/HANDOFF.md rounds 3 and 4). Those images were built with the
 * exact forms, 10-25 VMX instructions and a branch an op on the in-order Xenon (the approximate ones: one or two).
 * Here each add, subtract and multiply-add of the approximate forms is clamped to +-FLT_MAX (vmaxfp, vminfp): the
 * idiom then gives the SPU's saturated quotient, and no NaN comes out of finite inputs.
 *
 * build_console.sh / console/CMakeLists.txt force-include this header (J360_SPU_SATURATE_JOBS) before the lifted
 * source's own includes; spu_helpers.h's guard then keeps the names below. A lifted image that calls one of these
 * forms through a function of spu_helpers.h keeps that function's approximate form (none of the float forms do). */
#ifndef J360_SPU_SATURATE_H
#define J360_SPU_SATURATE_H

#include "spu_helpers.h"   /* not the image's own spu_recomp.h (beside the source, out of a forced include's reach):
                            * spu_helpers.h uses none of its macros */

#if defined(SPU_VMX_APPROX_FLOAT) && defined(SPU_HELPERS_VMX_H)
#define J360__VMAXF ((spu_vf)SPU_V32(0x7F7FFFFFu))
#define J360__VMINF ((spu_vf)SPU_V32(0xFF7FFFFFu))
SPU_VI u128 j360_sat(u128 r)
{
    return spu__vr((spu_vu32)vec_min(vec_max((spu_vf)r._v, J360__VMINF), J360__VMAXF));
}
SPU_VI u128 j360_sat_fa(u128 a, u128 b)           { return j360_sat(spu_vmxa_fa(a, b)); }
SPU_VI u128 j360_sat_fs(u128 a, u128 b)           { return j360_sat(spu_vmxa_fs(a, b)); }
SPU_VI u128 j360_sat_fm(u128 a, u128 b)           { return j360_sat(spu_vmxa_fm(a, b)); }
SPU_VI u128 j360_sat_fma(u128 a, u128 b, u128 c)  { return j360_sat(spu_vmxa_fma(a, b, c)); }
SPU_VI u128 j360_sat_fms(u128 a, u128 b, u128 c)  { return j360_sat(spu_vmxa_fms(a, b, c)); }
SPU_VI u128 j360_sat_fnms(u128 a, u128 b, u128 c) { return j360_sat(spu_vmxa_fnms(a, b, c)); }
#undef spu_fa
#undef spu_fs
#undef spu_fm
#undef spu_fma
#undef spu_fms
#undef spu_fnms
#define spu_fa   j360_sat_fa
#define spu_fs   j360_sat_fs
#define spu_fm   j360_sat_fm
#define spu_fma  j360_sat_fma
#define spu_fms  j360_sat_fms
#define spu_fnms j360_sat_fnms
#else
#error "j360_spu_saturate.h: for the approximate VMX float forms only (SPU_VMX_APPROX_FLOAT on an AltiVec host)"
#endif

#endif /* J360_SPU_SATURATE_H */
