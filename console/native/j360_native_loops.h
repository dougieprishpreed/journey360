/* journey360 (round 12): loops of lifted jobs written for the Xenon (j360_native_loops.c), called from the lifted code
 * (tools/xsdk/job_loops.py) */
#ifndef J360_NATIVE_LOOPS_H
#define J360_NATIVE_LOOPS_H
#include "j360_native.h"
int j360_loops_on(uint32_t which);   /* 0 the cloths' touches, 1 their edges, 2 their vertices */
typedef struct { vf pos, rsum; uint32_t mark, hits, marks, pad; } j360_touch;   /* the sums so far; whether to note them */
void j360_cloth_touch(j360_touch* t, const uint8_t* pts, const uint8_t* nrm, const uint8_t* rad, uint32_t n,
                      const uint8_t* centre, vf* nsum, uint8_t* list, uint32_t id);
uint32_t j360_cloth_edges(uint32_t i, uint32_t row, const uint8_t* edges, uint8_t* pos, const uint8_t* nrm, float stiffness, vf* total);
typedef struct {
    const uint8_t *set, *pos, *uv, *nrm, *dark, *ball;   /* the cloth's settings; the vertices'; what darkens, what lights */
    const float *light, *still;
    uint8_t *state, *out;
    uint32_t n, darks, balls, ramp, b40, b51;
    float dark_k, base;
} j360_verts;
int j360_cloth_verts(const j360_verts* v);
void j360_cloth_sums(const uint8_t* set, const uint8_t* pos, const uint8_t* uv, uint8_t* state, uint8_t* sums, float base, uint32_t n);
void j360_cloth_base(uint8_t* idx, uint32_t base, uint32_t n);
#endif
