/* journey360 (round 12): which jobs have a native form (j360_native.h), by the address of the job's program. */
#include "j360_native.h"
#include <stdio.h>
#include <stdlib.h>

int g_nj_compat;
float g_nj_bytes[256] NJ_ALIGN;

/* group: jobs that hand each other something in a form of their own (0: none do); one off, all off */
static const struct { uint32_t ea; uint8_t image, group; nj_fn fn; } k_jobs[] = {
    { 0x57FF00u, 1, 1, nj_blend_lod_norms }, { 0x59BE80u, 10, 0, nj_add_pos_diffs },
    { 0x59E180u, 12, 1, nj_border_norms },   { 0x59F700u, 13, 0, nj_border_pos },
    { 0x5A0900u, 14, 0, nj_blend_lod_ao },   { 0x5A1D00u, 15, 1, nj_blend_lod_pos },
    { 0x5A3480u, 16, 0, nj_blur_ao },        { 0x5A4480u, 17, 0, nj_gen_ao },
    { 0x5A9D80u, 20, 0, nj_gen_lin_buff },   { 0x5AB280u, 21, 1, nj_gen_norms },
    { 0x5AC300u, 22, 0, nj_gen_offsets },    { 0x5AF180u, 24, 1, nj_gen_verts },
    { 0x5B6000u, 27, 0, nj_dune_sim },       { 0x5B8F80u, 29, 2, nj_fluid_bspline },
    { 0x597200u, 7, 2, nj_dune_add_fluid },  { 0x598A80u, 8, 0, nj_dune_add_loose },
    { 0x5A7480u, 19, 1, nj_gen_idxs },       { 0x5AD580u, 23, 0, nj_gen_tex },
    { 0x5A5680u, 18, 0, nj_gen_hm_tex },
    { 0x5B2200u, 26, 0, nj_sample_env_color },
    { 0x5D3100u, 38, 0, nj_sand_blit },
    { 0x5BA900u, 30, 0, nj_fluid_sim },
    { 0x587C00u, 3, 0, nj_cloth_occlusion },
    { 0x5DCA00u, 41, 0, nj_sand_relax },
    { 0x5DFF80u, 42, 0, nj_sand_sort },
    { 0x5E2E00u, 44, 0, nj_sand_update },
};
enum { NJ_N = sizeof k_jobs / sizeof k_jobs[0] };

int j360_native_count(void)
{
    int n = 0;
    extern nj_fn j360_native_find(uint32_t ea_bin);
    for (int i = 0; i < NJ_N; i++) n += j360_native_find(k_jobs[i].ea) != NULL;
    return n;
}

nj_fn j360_native_find(uint32_t ea_bin)
{
    static int s_mode = -1;
    static uint8_t s_off[NJ_N];
    if (s_mode < 0) {
        const char* e = getenv("J360_NATIVE");
        const int m = e && *e ? atoi(e) : 1;
        g_nj_compat = m == 2;
        const char* o = getenv("J360_NATIVE_OFF");
        while (o && *o) {
            char* t;
            const long im = strtol(o, &t, 0);
            if (t == o) break;
            for (int i = 0; i < NJ_N; i++) if (k_jobs[i].image == im)
                for (int q = 0; q < NJ_N; q++) if (q == i || (k_jobs[i].group && k_jobs[q].group == k_jobs[i].group && !g_nj_compat)) s_off[q] = 1;
            o = *t ? t + 1 : t;
        }
        s_mode = m;
    }
    if (!s_mode) return NULL;
    for (int i = 0; i < NJ_N; i++) if (k_jobs[i].ea == ea_bin) return s_off[i] ? NULL : k_jobs[i].fn;
    return NULL;
}
