/* journey360 re-host core (from forever360): loading the EBOOT and its modules, patching the code copy (rehost.h). */
#include "rehost.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

rh_image g_rh;

/* Each syscall site's trampoline (see rh_patch_sc). */
enum { SC_TRAMP_WORDS = 22, SC_TRAMP_BYTES = SC_TRAMP_WORDS * 4 };

static uint32_t be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static uint64_t be64(const uint8_t* p) { return (uint64_t)be32(p) << 32 | be32(p + 4); }
static uint16_t be16(const uint8_t* p) { return (uint16_t)(p[0] << 8 | p[1]); }
static void put32(uint8_t* p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
/* Guest memory is identity-mapped and big-endian like the host. */
static uint32_t g32(uint32_t a) { return be32((const uint8_t*)(uintptr_t)a); }
static void s32(uint32_t a, uint32_t v) { put32((uint8_t*)(uintptr_t)a, v); }

static uint8_t* read_file(const char* path, size_t* n)
{
    FILE* f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "[rehost] cannot open %s\n", path); return NULL; }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t* b = (uint8_t*)malloc((size_t)sz);
    size_t got = b ? fread(b, 1, (size_t)sz, f) : 0;
    fclose(f);
    if (!b || got != (size_t)sz) { free(b); fprintf(stderr, "[rehost] short read of %s\n", path); return NULL; }
    *n = got;
    return b;
}

/* Code ranges copied into the pool: the EBOOT's, then each module's. */
typedef struct { uint32_t va, size; uint8_t* host; } rh_code_map;
static rh_code_map s_maps[1 + RH_MAX_MODULES];
static unsigned s_nmaps;
rh_module g_rh_mod[RH_MAX_MODULES];
unsigned g_rh_nmod;

uint64_t rh_host_code(uint32_t a)
{
    for (unsigned i = 0; i < s_nmaps; i++)
        if (a - s_maps[i].va < s_maps[i].size) return (uint64_t)(uintptr_t)(s_maps[i].host + (a - s_maps[i].va));
    return a;
}

uint32_t rh_guest_code(uint64_t h)
{
    for (unsigned i = 0; i < s_nmaps; i++) {
        const uint64_t lo = (uint64_t)(uintptr_t)s_maps[i].host;
        if (h >= lo && h < lo + s_maps[i].size) return (uint32_t)(h - lo) + s_maps[i].va;
    }
    return 0;
}

/* `b` from `from` to `to`, both host addresses in the pool (+-32 MB). */
static uint32_t branch(uint64_t from, uint64_t to) { return 0x48000000u | ((uint32_t)(to - from) & 0x03FFFFFCu); }
static uint32_t lis(int r, uint32_t v) { return 0x3C000000u | (uint32_t)r << 21 | (v >> 16); }
static uint32_t ori(int r, uint32_t v) { return 0x60000000u | (uint32_t)r << 21 | (uint32_t)r << 16 | (v & 0xFFFF); }

/* Import stub (8 words, called with bl): keep the TOC save the real stub did, r0 = NID, jump to the HLE thunk. */
/* journey360 (round 8): changes to the game's own code, each checked against the words it replaces.
 *
 * Two PPU workers feed SPU post-processing from the tonemapped scene, which the GPU copies into main memory each frame
 * (pass 063's target, 0x09D00000, to io 0x0D075F00):
 *  - EdgeMlaaPass (0x7A75C): Edge MLAA on 5 SPURS tasks (edgepost-mlaa-task), in place on the copy. 0x481D10 sets up
 *    the frame's work, 0x481EA8 starts it, 0x481E5C waits for it.
 *  - the Edge Post worker (0x7BA48): one stage (the SPU code at 0x5F9380, loaded at LS 0x5C00 after Edge/PostTask)
 *    on 6 SPURS tasks, from the copy to io 0x0D435F00, the texture pass 064 blurs into the frame. It kicks the tasks
 *    (0x7BC50-0x7BC80) and sleeps until all 6 report (0x7BC84-0x7BCE8).
 * With J360_GPU_COPIES (the default) the copy stays on the GPU and pass 064 samples the scene itself, so both workers
 * run their tasks on a stale buffer and their output is never shown: the test host's census (round 8) had them as the
 * largest CPU consumers (the stage runs in the SPU interpreter: no lift is resident at 0x5C00). The kicks go; each
 * worker still waits for the GPU's copy and writes the label the GPU waits on, so the two keep their order.
 * J360_MLAA=1 / J360_EDGE_POST=1 keep the work. */
typedef struct { uint32_t va, old, neu; } rh_word_patch;
static int rh_apply_group(const char* what, const char* keep_env, const rh_word_patch* w, unsigned n)
{
    const char* gc = getenv("J360_GPU_COPIES");
    const char* keep = getenv(keep_env);
    if ((gc && *gc == '0') || (keep && *keep == '1')) {
        fprintf(stderr, "[rehost] %s runs on its SPU tasks (%s)\n", what, (gc && *gc == '0') ? "J360_GPU_COPIES=0" : keep_env);
        return 0;
    }
    for (unsigned i = 0; i < n; i++) {
        uint8_t* h = (uint8_t*)(uintptr_t)rh_host_code(w[i].va);
        if (!h || be32(h) != w[i].old) {
            fprintf(stderr, "[rehost] game patch (%s) at 0x%08X: found 0x%08X, not 0x%08X -- none applied\n", what,
                    w[i].va, h ? be32(h) : 0u, w[i].old);
            return 0;
        }
    }
    for (unsigned i = 0; i < n; i++) put32((uint8_t*)(uintptr_t)rh_host_code(w[i].va), w[i].neu);
    fprintf(stderr, "[rehost] %s: SPU work skipped (%u words; the scene copy stays on the GPU; %s=1 keeps it)\n", what, n,
            keep_env);
    return 1;
}

/* journey360 (2026-12-17): the tasks of skipped work get no thread. The game still creates them (Edge Post's six from
 * the ELF at 0x5ED100, Edge MLAA's five from 0x5F0F00), and each SPURS task became a host thread waiting for a signal
 * no one sends now: on the console 2 MB of committed stack each, 22 MB in all, the last of the memory the second
 * console boot had (free 1 MB at the title). cellSpurs.c CreateTask asks here before it starts a task's thread. */
static uint32_t s_parked_elf[2];
int ps3_task_parked(uint32_t ea_elf)
{
    return ea_elf && (ea_elf == s_parked_elf[0] || ea_elf == s_parked_elf[1]);
}
/* journey360 (fourth console boot): game code that depends on where the PS3 puts things, made to work where the
 * console puts them. Always applied (each checked against the word it replaces).
 *  - The SPU printf handler (thread "spu_printf_handler", 0x2A8D80): it splits the SPU's text at each newline,
 *    p = strchr(line, '\n'), and goes on while p + 1 - buf < len, compared as signed 32-bit numbers. When the text
 *    has no newline left, p is NULL, so p + 1 is 1, and 1 - buf (a buffer on its stack) is positive on a PS3 (stacks
 *    from 0xD0000000), which ends the loop; on the console the stack is at 0x1D8xxxxx, the difference negative, and
 *    the loop ran strchr on address 1 (the fourth boot: a fault, then the title ended badly). Its other test, cmpwi
 *    r21,0 (p + 1 == 0), now tests p itself: the loop ends on NULL, as on a PS3, whatever the stack's address.
 * J360_LAYOUT_PATCHES=0: none. */
static void rh_layout_patches(void)
{
    const char* off = getenv("J360_LAYOUT_PATCHES");   /* 0: none, to see what they fix */
    if (off && *off == '0') { fprintf(stderr, "[rehost] layout patches off (J360_LAYOUT_PATCHES=0)\n"); return; }
    static const rh_word_patch k[] = {
        { 0x002A8E40u, 0x2C150000u, 0x2C140000u },   /* cmpwi r21,0 -> cmpwi r20,0 */
    };
    for (unsigned i = 0; i < sizeof k / sizeof k[0]; i++) {
        uint8_t* h = (uint8_t*)(uintptr_t)rh_host_code(k[i].va);
        if (!h || be32(h) != k[i].old) {
            fprintf(stderr, "[rehost] layout patch at 0x%08X: found 0x%08X, not 0x%08X -- not applied\n", k[i].va,
                    h ? be32(h) : 0u, k[i].old);
            continue;
        }
        put32(h, k[i].neu);
    }
    fprintf(stderr, "[rehost] layout patches: the SPU printf handler's loop ends as on a PS3 (0x2A8E40)\n");
}

static void rh_game_patches(void)
{
    rh_layout_patches();
    static const rh_word_patch k_mlaa[] = {
        { 0x0007A858u, 0x484074B9u, 0x60000000u },   /* bl 0x481D10 (set up) -> nop */
        { 0x0007A864u, 0x48407645u, 0x60000000u },   /* bl 0x481EA8 (start)  -> nop */
        { 0x0007A870u, 0x484075EDu, 0x60000000u },   /* bl 0x481E5C (wait)   -> nop */
    };
    static const rh_word_patch k_post[] = {
        { 0x0007BC50u, 0x3F600000u, 0x48000040u },   /* lis r27,0 (the kicks and the wait) -> b 0x7BC90 (the label) */
    };
    if (rh_apply_group("Edge MLAA", "J360_MLAA", k_mlaa, sizeof k_mlaa / sizeof k_mlaa[0])) s_parked_elf[0] = 0x005F0F00u;
    if (rh_apply_group("Edge Post", "J360_EDGE_POST", k_post, sizeof k_post / sizeof k_post[0])) s_parked_elf[1] = 0x005ED100u;
}

static void rh_patch_stub(uint32_t stub, uint32_t nid)
{
    uint8_t* p = (uint8_t*)(uintptr_t)rh_host_code(stub);
    const uint32_t t = (uint32_t)(uintptr_t)rh_hle_thunk;
    const uint32_t w[8] = { 0xF8410028u /* std r2,40(r1) */, lis(0, nid), ori(0, nid), lis(12, t), ori(12, t),
                            0x7D8903A6u /* mtctr r12 */, 0x4E800420u /* bctr */, 0x60000000u /* nop */ };
    for (int i = 0; i < 8; i++) put32(p + i * 4, w[i]);
}

/* `sc` -> `b tramp`. The trampoline keeps every register but r3 as it was: it drops below the red zone, saves r0,
 * LR, r12 and CTR, calls rh_sc_common (which saves the rest and calls lv2), restores them and returns to site + 4.
 * Its frame (the site's sp - 512) holds the guest LR at +120 and the site's guest address at +144, for
 * rh_sc_entry's trail. */
static void rh_patch_sc(uint32_t site, uint8_t* tramp)
{
    uint8_t* s = (uint8_t*)(uintptr_t)rh_host_code(site);
    const uint32_t t = (uint32_t)(uintptr_t)rh_sc_common;
    const uint64_t tr = (uint64_t)(uintptr_t)tramp;
    uint32_t w[SC_TRAMP_WORDS] = {
        0xF821FE01u,   /* stdu r1,-512(r1) */
        0xF8010070u,   /* std r0,112(r1) */
        0x7C0802A6u,   /* mflr r0 */
        0xF8010078u,   /* std r0,120(r1) */
        0xF9810080u,   /* std r12,128(r1) */
        0x7D8902A6u,   /* mfctr r12 */
        0xF9810088u,   /* std r12,136(r1) */
        lis(0, site), ori(0, site),
        0xF8010090u,   /* std r0,144(r1) */
        lis(12, t), ori(12, t),
        0x7D8903A6u,   /* mtctr r12 */
        0x4E800421u,   /* bctrl */
        0xE9810088u,   /* ld r12,136(r1) */
        0x7D8903A6u,   /* mtctr r12 */
        0xE9810080u,   /* ld r12,128(r1) */
        0xE8010078u,   /* ld r0,120(r1) */
        0x7C0803A6u,   /* mtlr r0 */
        0xE8010070u,   /* ld r0,112(r1) */
        0x38210200u,   /* addi r1,r1,512 */
        0 };
    w[SC_TRAMP_WORDS - 1] = branch(tr + (SC_TRAMP_WORDS - 1) * 4, (uint64_t)(uintptr_t)s + 4);
    for (int i = 0; i < SC_TRAMP_WORDS; i++) put32(tramp + i * 4, w[i]);
    put32(s, branch((uint64_t)(uintptr_t)s, tr));
}

/* ---- probes (diagnostics) ---------------------------------------------------------------------------------------
 * F360_PROBE=<guest code address>[,...] (up to 16): each address's instruction moves into a trampoline like a syscall
 * site's, which calls rh_sc_entry with the site; rh_sc_entry sees a probe and calls rh_probe_hit (r3-r11 and the
 * caller) instead of lv2, then the displaced instruction runs and the code goes on. journey360: who fills the game's
 * 73 MB heap (MspaceAllocator::Malloc, 0x3D5204). The instruction must not be a relative branch. */
enum { PROBE_MAX = 16, PROBE_TRAMP_BYTES = (SC_TRAMP_WORDS + 1) * 4 };
static uint32_t s_probe[PROBE_MAX];
static unsigned s_nprobe;
uint32_t s_probe_site(int index) { return index >= 0 && (unsigned)index < s_nprobe ? s_probe[index] : 0; }
int rh_probe_index(uint32_t site)
{
    for (unsigned i = 0; i < s_nprobe; i++) if (s_probe[i] == site) return (int)i;
    return -1;
}
static size_t rh_patch_probes(uint8_t* tramp, size_t room)
{
    const char* e = getenv("F360_PROBE");
    size_t used = 0;
    while (e && *e && s_nprobe < PROBE_MAX && used + PROBE_TRAMP_BYTES <= room) {
        char* end;
        const uint32_t site = (uint32_t)strtoul(e, &end, 16);
        if (end == e) break;
        e = *end == ',' ? end + 1 : end;
        uint8_t* s = (uint8_t*)(uintptr_t)rh_host_code(site);
        if (!s || (uintptr_t)s == site) { fprintf(stderr, "[probe] 0x%08X is not code\n", site); continue; }
        const uint32_t orig = be32(s), op = orig >> 26;
        if (op == 16 || op == 18) { fprintf(stderr, "[probe] 0x%08X holds a branch: not probed\n", site); continue; }
        rh_patch_sc(site, tramp + used);          /* the syscall trampoline, its branch back at the end... */
        uint8_t* t = tramp + used;
        put32(t + (SC_TRAMP_WORDS - 1) * 4, orig); /* ...replaced by the displaced instruction, then the branch */
        put32(t + SC_TRAMP_WORDS * 4, branch((uint64_t)(uintptr_t)(t + SC_TRAMP_WORDS * 4), (uint64_t)(uintptr_t)s + 4));
        s_probe[s_nprobe++] = site;
        fprintf(stderr, "[probe] 0x%08X (instruction 0x%08X) probed\n", site, orig);
        used += PROBE_TRAMP_BYTES;
    }
    return used;
}

/* ---- AltiVec instructions the Xenon lacks ------------------------------------------------------------------------
 * The Xenon's VMX dropped AltiVec's integer multiplies and multiply-sums and the pixel packs: on the console each is
 * an illegal instruction (C000001D), while the test host's qemu runs them as a Cell does. The fifth console boot ended
 * on one after the logos (vmsumshm at HotLoadUAGold 0x00F7E564). The game's own code holds 60: 29 vmulouh and 25
 * vmsumuhm (mostly in pairs, AltiVec's 32-bit multiply), 4 vmsumshm, a vsum4ubs (EBOOT 0x2CDC70) and a vmladduhm
 * (elfUAGold 0x00F0EFE8). Each becomes `b tramp`. The trampoline drops below the red zone as a syscall's does, saves
 * r10-r12, stores the operand vectors in its frame, works each element out with scalar loads, mullw and adds, stores
 * the result there and loads it into vD, restores the registers and returns to site + 4. CR, XER, LR and CTR stay as
 * they were; vsum4ubs saturates but leaves VSCR[SAT] alone (the game has no mfvscr).
 * Frame (sp - 512): r10-r12 at 112-135, vA at 144, vB 160, vC 176, vD 192 (all below the 288-byte red zone).
 * J360_VMX_EMULATE=0 leaves them as they are (the test host runs them natively); J360_VMX_COUNT=1 counts each site's
 * runs for the heartbeat (the test host's frame clock); J360_VMX_SELFTEST=1 (test host) checks every kind's
 * trampoline against the instruction itself on random and edge vectors. */
enum { VMX_KINDS = 5, VMX_TRAMP_WORDS = 84, VMX_SITES_MAX = 128 };
static const char* const k_vmx_name[VMX_KINDS + 1] = { "?", "vmulouh", "vmsumuhm", "vmsumshm", "vmladduhm", "vsum4ubs" };
static uint32_t s_vmx_site[VMX_SITES_MAX];
static uint32_t s_vmx_hits[VMX_SITES_MAX];
static unsigned s_vmx_n, s_vmx_kind_n[VMX_KINDS + 1], s_vmx_other;
static int s_vmx_count = -1;

/* 1-5: the five the game uses; -1: another instruction the Xenon lacks; 0: anything else. */
static int vmx_kind(uint32_t w)
{
    if (w >> 26 != 4) return 0;
    const uint32_t vx = w & 0x7FFu, va = w & 0x3Fu;   /* VX-form xo; VA-form xo (32-47, never a VX-form's low bits) */
    if (vx == 72) return 1;                            /* vmulouh */
    if (va == 38) return 2;                            /* vmsumuhm */
    if (va == 40) return 3;                            /* vmsumshm */
    if (va == 34) return 4;                            /* vmladduhm */
    if (vx == 1544) return 5;                          /* vsum4ubs */
    switch (vx) {   /* vmuloub vmulosb vmulosh vmuleub vmuleuh vmulesb vmulesh vpkpx vupkhpx vupklpx vsum4shs vsum2sws
                     * vsum4sbs vsumsws */
    case 8: case 264: case 328: case 520: case 584: case 776: case 840: case 782: case 846: case 974: case 1608:
    case 1672: case 1800: case 1928: return -1;
    default: break;
    }
    if (va == 32 || va == 33 || va == 36 || va == 37 || va == 39 || va == 41) return -1;   /* vmhaddshs ... vmsumshs */
    return 0;
}

static uint32_t vmx_d(uint32_t op, uint32_t rt, uint32_t ra, uint32_t d) { return op << 26 | rt << 21 | ra << 16 | (d & 0xFFFFu); }
static uint32_t vmx_x(uint32_t base, uint32_t rt, uint32_t ra, uint32_t rb) { return base | rt << 21 | ra << 16 | rb << 11; }
enum { VOP_ADDI = 14, VOP_ADDIS = 15, VOP_LWZ = 32, VOP_LBZ = 34, VOP_STW = 36, VOP_LHZ = 40, VOP_LHA = 42, VOP_STH = 44 };
enum { VX_STVX = 0x7C0001CEu, VX_LVX = 0x7C0000CEu, VX_MULLW = 0x7C0001D6u, VX_ADD = 0x7C000214u, VX_OR = 0x7C000378u };

/* The trampoline for instruction w (kind 1-5) at host address site, written at t; its length in words. hits: the
 * site's counter (J360_VMX_COUNT), or NULL. */
static unsigned vmx_tramp(uint32_t w, int kind, uint8_t* t, const uint8_t* site, uint32_t* hits)
{
    const uint32_t vd = (w >> 21) & 31, va = (w >> 16) & 31, vb = (w >> 11) & 31, vc = (w >> 6) & 31;
    unsigned k = 0;
#define E(x) put32(t + 4 * k++, (x))
    E(0xF821FE01u);                                   /* stdu r1,-512(r1) */
    E(0xF9410070u);                                   /* std r10,112(r1) */
    E(0xF9610078u);                                   /* std r11,120(r1) */
    E(0xF9810080u);                                   /* std r12,128(r1) */
    if (hits) {
        const uint32_t h = (uint32_t)(uintptr_t)hits;
        E(vmx_d(VOP_ADDIS, 10, 0, (h + 0x8000u) >> 16));   /* lis r10,hits@ha */
        E(vmx_d(VOP_LWZ, 11, 10, h));
        E(vmx_d(VOP_ADDI, 11, 11, 1));
        E(vmx_d(VOP_STW, 11, 10, h));
    }
    E(vmx_d(VOP_ADDI, 11, 1, 144)); E(vmx_x(VX_STVX, va, 0, 11));
    E(vmx_d(VOP_ADDI, 11, 1, 160)); E(vmx_x(VX_STVX, vb, 0, 11));
    if (kind >= 2 && kind <= 4) { E(vmx_d(VOP_ADDI, 11, 1, 176)); E(vmx_x(VX_STVX, vc, 0, 11)); }
    switch (kind) {
    case 1:   /* vmulouh: word i = A.uh[2i+1] * B.uh[2i+1] */
        for (uint32_t i = 0; i < 4; i++) {
            E(vmx_d(VOP_LHZ, 10, 1, 146 + 4 * i)); E(vmx_d(VOP_LHZ, 11, 1, 162 + 4 * i));
            E(vmx_x(VX_MULLW, 10, 10, 11)); E(vmx_d(VOP_STW, 10, 1, 192 + 4 * i));
        }
        break;
    case 2: case 3: {   /* vmsumuhm, vmsumshm: word i = A.h[2i]*B.h[2i] + A.h[2i+1]*B.h[2i+1] + C.w[i], modulo 2^32 */
        const uint32_t ld = kind == 2 ? VOP_LHZ : VOP_LHA;
        for (uint32_t i = 0; i < 4; i++) {
            E(vmx_d(ld, 10, 1, 144 + 4 * i)); E(vmx_d(ld, 11, 1, 160 + 4 * i)); E(vmx_x(VX_MULLW, 10, 10, 11));
            E(vmx_d(ld, 11, 1, 146 + 4 * i)); E(vmx_d(ld, 12, 1, 162 + 4 * i)); E(vmx_x(VX_MULLW, 11, 11, 12));
            E(vmx_x(VX_ADD, 10, 10, 11)); E(vmx_d(VOP_LWZ, 11, 1, 176 + 4 * i)); E(vmx_x(VX_ADD, 10, 10, 11));
            E(vmx_d(VOP_STW, 10, 1, 192 + 4 * i));
        }
        break; }
    case 4:   /* vmladduhm: halfword i = A.h[i]*B.h[i] + C.h[i], modulo 2^16 */
        for (uint32_t i = 0; i < 8; i++) {
            E(vmx_d(VOP_LHZ, 10, 1, 144 + 2 * i)); E(vmx_d(VOP_LHZ, 11, 1, 160 + 2 * i)); E(vmx_x(VX_MULLW, 10, 10, 11));
            E(vmx_d(VOP_LHZ, 11, 1, 176 + 2 * i)); E(vmx_x(VX_ADD, 10, 10, 11)); E(vmx_d(VOP_STH, 10, 1, 192 + 2 * i));
        }
        break;
    case 5:   /* vsum4ubs: word i = A.ub[4i] + ... + A.ub[4i+3] + B.w[i], in 64 bits, saturated to 0xFFFFFFFF */
        for (uint32_t i = 0; i < 4; i++) {
            E(vmx_d(VOP_LBZ, 10, 1, 144 + 4 * i));
            for (uint32_t j = 1; j < 4; j++) { E(vmx_d(VOP_LBZ, 11, 1, 144 + 4 * i + j)); E(vmx_x(VX_ADD, 10, 10, 11)); }
            E(vmx_d(VOP_LWZ, 11, 1, 160 + 4 * i)); E(vmx_x(VX_ADD, 10, 10, 11));
            E(0x78000022u | 10u << 21 | 11u << 16);   /* srdi r11,r10,32: 1 if the sum passed 32 bits */
            E(0x7C0000D0u | 11u << 21 | 11u << 16);   /* neg r11,r11 */
            E(vmx_x(VX_OR, 10, 10, 11));               /* or r10,r10,r11 */
            E(vmx_d(VOP_STW, 10, 1, 192 + 4 * i));
        }
        break;
    default: break;
    }
    E(vmx_d(VOP_ADDI, 11, 1, 192)); E(vmx_x(VX_LVX, vd, 0, 11));
    E(0xE9410070u);                                   /* ld r10,112(r1) */
    E(0xE9610078u);                                   /* ld r11,120(r1) */
    E(0xE9810080u);                                   /* ld r12,128(r1) */
    E(0x38210200u);                                   /* addi r1,r1,512 */
    {   const uint64_t from = (uint64_t)(uintptr_t)(t + 4 * k);
        E(branch(from, (uint64_t)(uintptr_t)site + 4)); }
#undef E
    return k;
}

static size_t rh_patch_xenon_vmx(uint8_t* code, uint32_t code_va, uint32_t code_size, uint8_t* extra, size_t room)
{
    {   const char* e = getenv("J360_VMX_EMULATE");
        if (e && *e == '0') return 0; }
    if (s_vmx_count < 0) {
        const char* e = getenv("J360_VMX_COUNT");
        s_vmx_count = e && *e == '1';
#if !defined(F360_XSDK)
        /* the counter's lis sign-extends in 64-bit mode */
        if (s_vmx_count && (uint64_t)(uintptr_t)s_vmx_hits + sizeof s_vmx_hits > 0x80000000ull) {
            fprintf(stderr, "[rehost] J360_VMX_COUNT: the counters are above 2 GB, not counted\n");
            s_vmx_count = 0;
        }
#endif
    }
    size_t used = 0;
    for (uint32_t off = 0; off + 4 <= code_size; off += 4) {
        const uint32_t w = be32(code + off);
        const int kind = vmx_kind(w);
        if (!kind) continue;
        if (kind < 0) {
            s_vmx_other++;
            fprintf(stderr, "[rehost] Xenon VMX: 0x%08X holds 0x%08X, an instruction the Xenon lacks that nothing "
                            "emulates\n", (unsigned)(code_va + off), (unsigned)w);
            continue;
        }
        if (used + VMX_TRAMP_WORDS * 4 > room) { fprintf(stderr, "[rehost] Xenon VMX: out of trampoline room\n"); break; }
        uint32_t* hits = NULL;
        if (s_vmx_n < VMX_SITES_MAX) {
            s_vmx_site[s_vmx_n] = code_va + off;
            if (s_vmx_count) hits = &s_vmx_hits[s_vmx_n];
        }
        s_vmx_n++;
        uint8_t* t = extra + used;
        const unsigned words = vmx_tramp(w, kind, t, code + off, hits);
        put32(code + off, branch((uint64_t)(uintptr_t)(code + off), (uint64_t)(uintptr_t)t));
        used += ((size_t)words * 4 + 15u) & ~(size_t)15u;
        s_vmx_kind_n[kind]++;
    }
    return used;
}

/* J360_VMX_COUNT=1: " site xN" for each site that ran, from *at on, into out; 0 once none are left. */
int rh_vmx_hits_text(unsigned* at, char* out, size_t size)
{
    size_t n = 0;
    out[0] = 0;
    if (s_vmx_count <= 0) return 0;
    for (; *at < s_vmx_n && *at < VMX_SITES_MAX; ++*at) {
        const uint32_t h = s_vmx_hits[*at];
        if (!h) continue;
        if (n + 24 > size) break;
        n += (size_t)snprintf(out + n, size - n, " %06X x%u", (unsigned)s_vmx_site[*at], (unsigned)h);
    }
    return n != 0;
}

#if !defined(F360_XSDK)
/* J360_VMX_SELFTEST=1: for each kind and a few register choices (vD apart from and equal to each source, every
 * register-field bit set somewhere; volatile vectors only), `lvx vA; lvx vB; lvx vC; insn; stvx vD; blr` runs as it
 * is (qemu does these as a Cell) and with the instruction through its trampoline, on random and edge vectors. */
static void rh_vmx_selftest(uint8_t* room, size_t size)
{
    if (!getenv("J360_VMX_SELFTEST")) return;
    if (size < 64 + VMX_TRAMP_WORDS * 4) { fprintf(stderr, "[vmx] self-test: no room\n"); return; }
    static const uint32_t base[VMX_KINDS + 1] = { 0, 0x10000048u, 0x10000026u, 0x10000028u, 0x10000022u, 0x10000608u };
    static const uint8_t regs[][4] = { { 4, 1, 2, 3 }, { 1, 1, 2, 3 }, { 2, 1, 2, 3 }, { 3, 1, 2, 3 },
                                       { 19, 18, 17, 16 }, { 16, 19, 18, 17 }, { 8, 4, 2, 1 }, { 0, 12, 10, 9 } };
    static const uint16_t edges[] = { 0x0000, 0xFFFF, 0x8000, 0x7FFF, 0x0001, 0x00FF, 0xFF00, 0x8001 };
    static uint8_t in[3][16] __attribute__((aligned(16)));
    static uint8_t o1[16] __attribute__((aligned(16))), o2[16] __attribute__((aligned(16)));
    uint64_t rng = 0x9E3779B97F4A7C15ull;
    unsigned runs = 0, bad = 0;
    for (int kind = 1; kind <= VMX_KINDS; kind++) {
        const int va_form = kind >= 2 && kind <= 4;
        unsigned kind_bad = 0;
        for (size_t r = 0; r < sizeof regs / sizeof regs[0]; r++) {
            const uint32_t d = regs[r][0], a = regs[r][1], b = regs[r][2], c = regs[r][3];
            const uint32_t insn = base[kind] | d << 21 | a << 16 | b << 11 | (va_form ? c << 6 : 0);
            uint8_t* const nat = room;
            uint8_t* const emu = room + 32;
            uint8_t* const tr = room + 64;
            const uint32_t snip[6] = { vmx_x(VX_LVX, a, 0, 3), vmx_x(VX_LVX, b, 0, 4), vmx_x(VX_LVX, c, 0, 5), insn,
                                       vmx_x(VX_STVX, d, 0, 6), 0x4E800020u /* blr */ };
            for (int i = 0; i < 6; i++) { put32(nat + 4 * i, snip[i]); put32(emu + 4 * i, snip[i]); }
            vmx_tramp(insn, kind, tr, emu + 12, NULL);
            put32(emu + 12, branch((uint64_t)(uintptr_t)(emu + 12), (uint64_t)(uintptr_t)tr));
            rh_code_flush(room, 64 + VMX_TRAMP_WORDS * 4);
            for (int it = 0; it < 2000; it++) {
                for (int v = 0; v < 3; v++)
                    for (int h = 0; h < 8; h++) {
                        rng = rng * 6364136223846793005ull + 1442695040888963407ull;
                        const uint32_t x = (uint32_t)(rng >> 33);
                        const uint16_t hw = (x & 3) == 0 ? edges[(x >> 2) & 7] : (uint16_t)(x >> 8);
                        in[v][2 * h] = (uint8_t)(hw >> 8);
                        in[v][2 * h + 1] = (uint8_t)hw;
                    }
                uint64_t args[9] = { (uintptr_t)in[0], (uintptr_t)in[1], (uintptr_t)in[2], (uintptr_t)o1 }, out[2];
                memset(o1, 0x5A, 16);
                memset(o2, 0xA5, 16);
                /* the trampoline first: one that left vD alone would otherwise inherit the native result */
                args[3] = (uintptr_t)o2;
                rh_enter((uint64_t)(uintptr_t)emu, 0, 0, args, out);
                args[3] = (uintptr_t)o1;
                rh_enter((uint64_t)(uintptr_t)nat, 0, 0, args, out);
                runs++;
                if (!memcmp(o1, o2, 16)) continue;
                if (kind_bad++ < 3) {
                    char s[200];
                    size_t n = 0;
                    for (int i = 0; i < 16; i++) n += (size_t)snprintf(s + n, sizeof s - n, "%02X", o1[i]);
                    n += (size_t)snprintf(s + n, sizeof s - n, " native, ");
                    for (int i = 0; i < 16; i++) n += (size_t)snprintf(s + n, sizeof s - n, "%02X", o2[i]);
                    fprintf(stderr, "[vmx] self-test: %s v%u,v%u,v%u,v%u differs: %s trampoline\n", k_vmx_name[kind],
                            (unsigned)d, (unsigned)a, (unsigned)b, (unsigned)c, s);
                }
            }
        }
        bad += kind_bad;
        fprintf(stderr, "[vmx] self-test: %s: %u of %u runs differ\n", k_vmx_name[kind], kind_bad,
                (unsigned)(2000 * (sizeof regs / sizeof regs[0])));
    }
    fprintf(stderr, "[vmx] self-test: %u runs, %u differ\n", runs, bad);
}
#endif

/* ---- the game's r13: guest TLS ---------------------------------------------------------------------------------
 * On the PS3, r13 is the PPU thread's TLS pointer (its block + 0x7000), and the game's C library reaches its
 * per-thread state through it: 26 `addis rX,r13,0` in .text, then rX-relative accesses (_Mbtowc's shift state at
 * 0x44F200, errno, ...). Re-hosted code runs with the host's r13: glibc's thread pointer on the test host, the
 * processor control region on the console. So those accesses read and wrote host memory: on the test host
 * sprintf("%d") came out as "%d" (the shader loader's "shvar_%d_VS.vpo", 2026-11-18) and the process later died
 * silently in host TLS the game had overwritten (hw05a). Each such addis now branches to a trampoline that looks up
 * the guest thread's TLS pointer by its stack pointer:
 *     rlwinm rX,r1,18,14,29    (r1 >> 16) * 4
 *     addis  rX,rX,T@ha
 *     lwz    rX,T@l(rX)        T[r1 >> 16]: the TLS pointer of the thread whose stack holds that 64 KB
 *     addis  rX,rX,imm         (only if the original immediate wasn't 0)
 *     b      site + 4
 * Like the addis, it changes rX alone: no CR, LR, CTR or stack. The table starts all the main thread's (stacks the
 * runtime didn't make, such as a host thread's callback stack, use it); each sys_ppu_thread_create'd thread gets a
 * block of its own and its stack's entries (rehost_glue.c rh_thread_entry). */
enum { R13_TRAMP_WORDS = 5, R13_TRAMP_BYTES = R13_TRAMP_WORDS * 4 };
static uint32_t s_tp_table[0x10000];   /* one entry per 64 KB of the 4 GB space */
static uint32_t s_main_tp;
static unsigned s_r13_sites, s_r13_other;

static int is_r13_addis(uint32_t w) { return (w & 0xFC1F0000u) == 0x3C0D0000u; }
/* Any other D-form instruction based on r13 (addi, loads and stores), counted and logged, not rewritten: objdump
 * finds none in this EBOOT. (X-form fields are shift counts and SPR numbers as often as registers.) */
static int names_r13(uint32_t w)
{
    const uint32_t op = w >> 26, ra = (w >> 16) & 31;
    return (op == 14 || (op >= 32 && op <= 55) || op == 58 || op == 62) && ra == 13;
}

static void rh_patch_r13(uint32_t site, uint32_t w, uint8_t* tramp)
{
    const uint32_t x = (w >> 21) & 31, imm = w & 0xFFFFu;
    if (x == 0) { fprintf(stderr, "[rehost] r13 site 0x%08X targets r0: not rewritten\n", site); return; }
    const uint32_t t = (uint32_t)(uintptr_t)s_tp_table;
    const uint32_t ha = ((t + 0x8000u) >> 16) & 0xFFFFu, lo = t & 0xFFFFu;
    uint8_t* s = (uint8_t*)(uintptr_t)rh_host_code(site);
    const uint64_t tr = (uint64_t)(uintptr_t)tramp;
    unsigned k = 0;
    put32(tramp + 4 * k++, 0x54000000u | 1u << 21 | x << 16 | 18u << 11 | 14u << 6 | 29u << 1);   /* rlwinm */
    put32(tramp + 4 * k++, 0x3C000000u | x << 21 | x << 16 | ha);                                /* addis */
    put32(tramp + 4 * k++, 0x80000000u | x << 21 | x << 16 | lo);                                /* lwz */
    if (imm) put32(tramp + 4 * k++, 0x3C000000u | x << 21 | x << 16 | imm);                      /* addis */
    put32(tramp + 4 * k, branch(tr + 4 * k, (uint64_t)(uintptr_t)s + 4));
    put32(s, branch((uint64_t)(uintptr_t)s, tr));
    s_r13_sites++;
}

void rh_tls_set_main(uint32_t tp)
{
    if (s_main_tp || !tp) return;
    for (size_t i = 0; i < sizeof s_tp_table / sizeof s_tp_table[0]; i++) s_tp_table[i] = tp;
    s_main_tp = tp;
    fprintf(stderr, "[rehost] guest TLS: main thread r13 0x%08X, %u r13 sites rewritten (%u other r13 uses)\n", tp,
            s_r13_sites, s_r13_other);
}

uint32_t rh_tls_main(void) { return s_main_tp; }

/* A stack [lo, hi): every 64 KB block it covers whole, and the one holding its top. A block shared with the stack
 * below (stacks go upward, back to back) stays that one's: it holds that thread's top, where it always runs, and
 * only this one's deepest frames. */
void rh_tls_thread(uint32_t lo, uint32_t hi, uint32_t tp)
{
    if (!tp || hi <= lo) return;
    uint32_t b0 = (lo + 0xFFFFu) >> 16;
    const uint32_t b1 = (hi - 1u) >> 16;
    if (b0 > b1) b0 = b1;
    for (uint32_t b = b0; b <= b1; b++) s_tp_table[b] = tp;
}

/* A starting thread's TLS block, fresh from the image as sys_initialize_tls makes the main thread's at 0x0E000000
 * (ppu_sysprx.cpp). One block per thread slot (thread id), from 0x0E080000 inside the console's committed MB there:
 * the game starts a thread per streamed sound (225 in 200 s), and a slot is reused only after its thread has gone. */
uint32_t rh_tls_block(uint64_t thread_id)
{
    if (!g_rh.tls_memsz || g_rh.tls_va < g_rh.window_lo) return s_main_tp;
    const uint32_t step = (g_rh.tls_memsz + 0xFFFu) & ~0xFFFu;
    const uint32_t base = 0x0E080000u + (uint32_t)thread_id * step;
    if (thread_id > 0xFFFFu || base + step > 0x0E100000u) {
        static int warned;
        if (!warned++) fprintf(stderr, "[rehost] guest TLS: no block for thread %llu; it shares the main thread's\n",
                               (unsigned long long)thread_id);
        return s_main_tp;
    }
    memcpy((void*)(uintptr_t)base, (const void*)(uintptr_t)g_rh.tls_va, g_rh.tls_filesz);
    if (g_rh.tls_memsz > g_rh.tls_filesz)
        memset((void*)(uintptr_t)(base + g_rh.tls_filesz), 0, g_rh.tls_memsz - g_rh.tls_filesz);
    return base + 0x7000u;
}

/* A module's patch list and image (tools/rehost_scan.py, J360PX02; J360PX01 lacks the variable imports). */
typedef struct {
    uint8_t* file;
    uint32_t base, size, code_va, code_size, toc, start_opd, stop_opd;
    uint32_t n_stub, n_sc, n_opd, n_jt, n_var;
    const uint8_t *stubs, *sc, *opd, *jt, *vars, *image;
    uint32_t n13;
} rh_prxb;

static int read_prxb(const char* path, rh_prxb* m)
{
    size_t n = 0;
    memset(m, 0, sizeof *m);
    m->file = read_file(path, &n);
    if (!m->file) return -1;
    const uint8_t* q = m->file;
    const int v2 = n >= 40 && !memcmp(q, "J360PX02", 8);
    if (n < 40 || (!v2 && memcmp(q, "J360PX01", 8))) { fprintf(stderr, "[rehost] %s is not a .prxb\n", path); return -1; }
    if (!v2)
        fprintf(stderr, "[rehost] %s is from an older 360convert: no variable imports (std::cout, the ctype tables), "
                        "the game faults where it uses them; run 360convert again\n", path);
    q += 8;
    m->base = be32(q); m->size = be32(q + 4); m->code_va = be32(q + 8); m->code_size = be32(q + 12);
    m->toc = be32(q + 16); m->start_opd = be32(q + 20); m->stop_opd = be32(q + 24); q += 28;
    m->n_stub = be32(q); q += 4; m->stubs = q; q += (size_t)m->n_stub * 8;
    m->n_sc = be32(q); q += 4; m->sc = q; q += (size_t)m->n_sc * 4;
    m->n_opd = be32(q); q += 4; m->opd = q; q += (size_t)m->n_opd * 4;
    m->n_jt = be32(q); q += 4; m->jt = q; q += (size_t)m->n_jt * 4;
    if (v2) {
        m->n_var = be32(q); q += 4; m->vars = q;
        for (uint32_t i = 0; i < m->n_var && (size_t)(q - m->file) + 8 <= n; i++) q += 8 + (size_t)be32(q + 4) * 12;
    }
    m->image = q;
    if ((size_t)(q - m->file) + m->size != n || m->code_va < m->base || m->code_va + m->code_size > m->base + m->size) {
        fprintf(stderr, "[rehost] %s: sizes don't add up\n", path);
        return -1;
    }
    return 0;
}

/* A module's variable imports: each reference to a library object (std::cout, _Ctype, ...) gets its address, as
 * the firmware's loader does (type 1 a word, 4 the low half, 6 the high half adjusted, 5 the high half, 57 a
 * DS-form low half). The image is patched before its copies (guest memory, the pool) are made. */
static unsigned patch_vars(rh_prxb* m, const char* name)
{
    uint8_t* img = (uint8_t*)(uintptr_t)m->image;
    const uint8_t* q = m->vars;
    unsigned done = 0;
    for (uint32_t i = 0; i < m->n_var; i++) {
        const uint32_t nid = be32(q), nref = be32(q + 4);
        q += 8;
        const uint32_t obj = rh_import_var(nid, name);
        for (uint32_t k = 0; k < nref; k++, q += 12) {
            const uint32_t type = be32(q), a = be32(q + 4), v = obj + be32(q + 8), o = a - m->base;
            if (o > m->size - 4) { fprintf(stderr, "[rehost] %s: variable reference 0x%08X outside\n", name, a); continue; }
            uint8_t* p = img + o;
            uint16_t h;
            switch (type) {
            case 1: p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; done++; continue;
            case 4: h = (uint16_t)v; break;
            case 5: h = (uint16_t)(v >> 16); break;
            case 6: h = (uint16_t)((v + 0x8000u) >> 16); break;
            case 57: h = (uint16_t)((v & 0xFFFCu) | (((uint32_t)p[0] << 8 | p[1]) & 3u)); break;
            default: fprintf(stderr, "[rehost] %s: variable reference type %u at 0x%08X\n", name, type, a); continue;
            }
            p[0] = (uint8_t)(h >> 8); p[1] = (uint8_t)h;
            done++;
        }
    }
    return done;
}

static uint32_t count_r13(const uint8_t* code, uint32_t va, uint32_t end)
{
    uint32_t n = 0;
    for (uint32_t a = va; a < end; a += 4) {
        const uint32_t w = be32(code + (a - va));
        if (is_r13_addis(w)) n++;
        else if (names_r13(w)) s_r13_other++;
    }
    return n;
}

static uint8_t* patch_r13_range(const uint8_t* code, uint32_t va, uint32_t end, uint8_t* tramp)
{
    for (uint32_t a = va; a < end; a += 4) {
        const uint32_t w = be32(code + (a - va));
        if (is_r13_addis(w)) { rh_patch_r13(a, w, tramp); tramp += R13_TRAMP_BYTES; }
    }
    return tramp;
}

/* Descriptors and jump-table slots of one image: code words inside [va, va + size) move to the pool. */
static unsigned patch_words(const uint8_t* list, uint32_t n, uint32_t va, uint32_t size, uint32_t lo)
{
    unsigned done = 0;
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t a = be32(list + i * 4);
        if (a < lo) continue;
        const uint32_t c = g32(a);
        if (c - va < size) { s32(a, (uint32_t)rh_host_code(c)); done++; }
    }
    return done;
}

/* Constants in .text. Journey's compiler keeps float and vector constants between the functions of .text and reads
 * them with `lis rX,hi; addi rY,rX,lo; lfs/lvx/lvlx ...(rY)` (integer constants are `lis; ori`). The code segment is
 * in the data window from window_lo up, so those reads find their bytes; below window_lo (0x00070000: the console's
 * XAM holds 0x00010000-0x0006FFFF) they can't. There each such `lis` in the pool's copy names the pool instead
 * (+ delta, a multiple of 64 KB), whose bytes are the same. A pair is one whose register's first use after the lis,
 * within 20 instructions and before a branch, is that addi (work/besweep/text_consts.py: 586 of the 1,738 such
 * addresses fall below 0x70000). */
static unsigned rebase_text_consts(uint8_t* pool, uint32_t code_va, uint32_t text_end, uint32_t lo_end, intptr_t delta)
{
    if (lo_end <= code_va || (delta & 0xFFFF)) return 0;
    unsigned n = 0;
    for (uint32_t a = code_va; a < text_end; a += 4) {
        const uint32_t w = be32(pool + (a - code_va));
        if ((w & 0xFC1F0000u) != 0x3C000000u) continue;                  /* lis rX,imm (addis rX,0,imm) */
        const uint32_t rx = (w >> 21) & 31, imm = w & 0xFFFFu;
        if (!rx || imm == 0 || imm > (lo_end >> 16)) continue;
        for (uint32_t b = a + 4; b < text_end && b < a + 84; b += 4) {
            const uint32_t v = be32(pool + (b - code_va)), op = v >> 26;
            if (op == 16 || op == 18 || op == 19) break;                     /* a branch */
            const uint32_t f1 = (v >> 21) & 31, f2 = (v >> 16) & 31, f3 = (v >> 11) & 31;
            /* Only GPR fields count as a use. run50 faulted at 0x59D88: `lis r3,6` then `vmaddfp v3,...` (op 4, all
             * vector registers) was taken for r3's first use, so `addi r3,r3,-0x6BE0` (lvx's 0x59420) was left
             * below the window. Vector ALU ops (4) and FP arithmetic (59, 63) name no GPR; FP loads and stores (48-55)
             * and the vector/FP indexed loads and stores (31) name an FPR or VR first. */
            if (op == 4 || op == 59 || op == 63) continue;
            int f1_gpr = !(op >= 48 && op <= 55);
            if (op == 31) {
                switch ((v >> 1) & 0x3FF) {
                case 6: case 7: case 38: case 39: case 71: case 103: case 135: case 167: case 199: case 231:
                case 359: case 487: case 519: case 551: case 647: case 679: case 775: case 807: case 903: case 935:
                case 535: case 567: case 599: case 631: case 663: case 695: case 727: case 759: case 983:
                    f1_gpr = 0; break;
                default: break;
                }
            }
            const int x_form = op == 31;
            if (!(f1_gpr && f1 == rx) && f2 != rx && !(x_form && f3 == rx)) continue;
            /* addi rY,rX,lo -- or addic[.] (12, 13): Journey's SNC builds as many addresses with addic (the error
             * text MspaceAllocator::Malloc prints: lis r4,0x55; addic r4,r4,-0xA28). Its carry is the same either
             * way: only the high halfword moves. */
            if ((op == 14 || op == 12 || op == 13) && f2 == rx) {
                const uint32_t t = (imm << 16) + (uint32_t)(int32_t)(int16_t)(v & 0xFFFFu);
                if (t >= code_va && t < lo_end) {
                    put32(pool + (a - code_va), (w & 0xFFFF0000u) | ((imm + (uint32_t)(delta >> 16)) & 0xFFFFu));
                    n++;
                }
            }
            break;
        }
    }
    return n;
}

static const char* const k_modules[] = { "elfUAGold", "HotLoadUAGold" };

int rh_load(const char* elf_path, const char* patch_path, rh_image* img)
{
    size_t n = 0, pn = 0;
    uint8_t* e = read_file(elf_path, &n);
    uint8_t* pb = read_file(patch_path, &pn);
    if (!e || !pb) return -1;
    if (n < 64 || memcmp(e, "\177ELF", 4) || e[4] != 2 || e[5] != 2) { fprintf(stderr, "[rehost] not an ELF64 BE\n"); return -1; }
    if (pn < 16 || memcmp(pb, "J360RH01", 8)) { fprintf(stderr, "[rehost] %s is not a rehost.bin\n", patch_path); return -1; }

    img->entry_opd = (uint32_t)be64(e + 0x18);
    img->code_va = be32(pb + 8);
    img->code_size = be32(pb + 12);

    /* Segments into the data window, from window_lo up; the code segment's bytes also into the pool. */
    const uint64_t phoff = be64(e + 0x20);
    const unsigned phnum = be16(e + 0x38);
    const uint8_t* code_bytes = NULL;
    for (unsigned i = 0; i < phnum; i++) {
        const uint8_t* ph = e + phoff + i * 56u;
        const uint32_t type = be32(ph);
        const uint64_t off = be64(ph + 8), va = be64(ph + 16), fs = be64(ph + 32), ms = be64(ph + 40);
        if (type == 7) { img->tls_va = (uint32_t)va; img->tls_filesz = (uint32_t)fs; img->tls_memsz = (uint32_t)ms; }
        if (type != 1 || !ms) continue;
        if (va == img->code_va) code_bytes = e + off;
        const uint64_t skip = va < img->window_lo ? img->window_lo - va : 0;
        if (skip < fs) memcpy((void*)(uintptr_t)(va + skip), e + off + skip, (size_t)(fs - skip));
        if (ms > fs && va + fs >= img->window_lo) memset((void*)(uintptr_t)(va + fs), 0, (size_t)(ms - fs));
        fprintf(stderr, "[rehost] segment 0x%08X: 0x%X bytes (0x%X from the file), first 0x%X left out\n",
                (unsigned)va, (unsigned)ms, (unsigned)fs, (unsigned)skip);
    }
    if (!code_bytes) { fprintf(stderr, "[rehost] no code segment at 0x%08X\n", img->code_va); return -1; }

    const uint8_t* q = pb + 16;
    const uint32_t ns = be32(q); q += 4;
    const uint8_t* stubs = q; q += ns * 8;
    const uint32_t nsc = be32(q); q += 4;
    const uint8_t* scs = q; q += nsc * 4;
    const uint32_t nopd = be32(q); q += 4;
    const uint8_t* opds = q; q += nopd * 4;
    const uint32_t njt = be32(q); q += 4;
    const uint8_t* jts = q; q += njt * 4;
    const uint32_t nlink = be32(q); q += 4;
    const uint8_t* links = q; q += nlink * 8;
    const uint32_t text_end = be32(q);
    img->text_end = text_end;
    if ((size_t)(q + 8 - pb) != pn || text_end <= img->code_va || text_end > img->code_va + img->code_size) {
        fprintf(stderr, "[rehost] %s: sizes don't add up\n", patch_path);
        return -1;
    }

    /* The modules: images into guest memory now (they sit in the data window), patch lists kept for below. */
    rh_prxb mods[RH_MAX_MODULES];
    unsigned nmod = 0;
    {   char dir[512];
        const char* slash = strrchr(patch_path, '/');
        const char* bslash = strrchr(patch_path, '\\');
        if (bslash && (!slash || bslash > slash)) slash = bslash;
        const size_t dl = slash ? (size_t)(slash - patch_path + 1) : 0;
        if (dl >= sizeof dir - 32) { fprintf(stderr, "[rehost] path too long\n"); return -1; }
        memcpy(dir, patch_path, dl);
        for (unsigned i = 0; i < sizeof k_modules / sizeof k_modules[0]; i++) {
            snprintf(dir + dl, sizeof dir - dl, "%s.prxb", k_modules[i]);
            rh_prxb* m = &mods[nmod];
            if (read_prxb(dir, m)) return -1;
            if (m->base < img->window_lo) { fprintf(stderr, "[rehost] %s below the window\n", dir); return -1; }
            const unsigned nv = patch_vars(m, k_modules[i]);
            memcpy((void*)(uintptr_t)m->base, m->image, m->size);
            rh_module* r = &g_rh_mod[nmod];
            r->name = k_modules[i]; r->base = m->base; r->size = m->size; r->code_va = m->code_va;
            r->code_size = m->code_size; r->toc = m->toc; r->start_opd = m->start_opd; r->stop_opd = m->stop_opd;
            fprintf(stderr, "[rehost] module %s: 0x%08X +0x%X, code 0x%08X +0x%X, toc 0x%08X, %u imports, %u sc, "
                            "%u descriptors, %u variables (%u references)\n", r->name, m->base, m->size, m->code_va,
                    m->code_size, m->toc, m->n_stub, m->n_sc, m->n_opd, m->n_var, nv);
            nmod++;
        } }
    g_rh_nmod = nmod;

    /* r13 sites: the EBOOT's .text and each module's code. */
    uint32_t n13 = count_r13(code_bytes, img->code_va, text_end), nsc_all = nsc;
    for (unsigned i = 0; i < nmod; i++) {
        mods[i].n13 = count_r13(mods[i].image + (mods[i].code_va - mods[i].base), mods[i].code_va,
                                mods[i].code_va + mods[i].code_size);
        n13 += mods[i].n13;
        nsc_all += mods[i].n_sc;
    }
#if !defined(F360_XSDK)
    /* 64-bit mode sign-extends the trampolines' addis: the table must sit below 2 GB (the console runs in 32-bit
     * mode, where the address wraps). */
    if ((uint64_t)(uintptr_t)s_tp_table + sizeof s_tp_table > 0x80000000ull) {
        fprintf(stderr, "[rehost] the guest TLS table is above 2 GB (%p)\n", (void*)s_tp_table);
        return -1;
    }
#endif

    /* The pool: each code range at the same offsets (relative branches stay valid), then the trampolines. */
    const size_t code_round = (img->code_size + 0xFFFu) & ~(size_t)0xFFFu;
    size_t mods_bytes = 0;
    for (unsigned i = 0; i < nmod; i++) mods_bytes += (mods[i].code_size + 0xFFFu) & ~(size_t)0xFFFu;
    const size_t sc_bytes = ((size_t)nsc_all * SC_TRAMP_BYTES + 0xFFFu) & ~(size_t)0xFFFu;
    const size_t r13_bytes = ((size_t)n13 * R13_TRAMP_BYTES + 0xFFFu) & ~(size_t)0xFFFu;
    const size_t want = code_round + mods_bytes + sc_bytes + r13_bytes + RH_PLATFORM_EXTRA;
#if !defined(F360_XSDK)
    {   /* journey360 (round 8): this host maps its pool to fit; the console's is a fixed .jit section (rehost_xsdk.S
         * .skip 0x900000). The first console boot stopped there: forever360's 8 MB, 0x882000 needed. */
        enum { CONSOLE_JIT_POOL = 0x900000 };
        fprintf(stderr, "[rehost] code pool: 0x%zX bytes needed, the console's .jit pool holds 0x%X%s\n", want + 0x10000u,
                (unsigned)CONSOLE_JIT_POOL, want + 0x10000u > CONSOLE_JIT_POOL ? ": TOO SMALL, enlarge it in rehost_xsdk.S" : "");
    }
#endif
    {   /* the pool's start 64 KB-aligned, so delta is too (rebase_text_consts moves a lis's immediate) */
        size_t got = 0;
        uint8_t* p = (uint8_t*)rh_code_pool(want + 0x10000u, &got);
        if (!p || got < want + 0x10000u) { fprintf(stderr, "[rehost] no code pool of %zu bytes\n", want); return -1; }
        const size_t pad = (0x10000u - ((uintptr_t)p & 0xFFFFu)) & 0xFFFFu;
        img->pool = p + pad;
        img->pool_size = got - pad;
    }
    memcpy(img->pool, code_bytes, img->code_size);
    img->delta = (intptr_t)(uintptr_t)img->pool - (intptr_t)img->code_va;
    s_maps[0].va = img->code_va; s_maps[0].size = img->code_size; s_maps[0].host = img->pool;
    s_nmaps = 1;
    {   uint8_t* at = img->pool + code_round;
        for (unsigned i = 0; i < nmod; i++) {
            memcpy(at, mods[i].image + (mods[i].code_va - mods[i].base), mods[i].code_size);
            s_maps[s_nmaps].va = mods[i].code_va; s_maps[s_nmaps].size = mods[i].code_size; s_maps[s_nmaps].host = at;
            s_nmaps++;
            at += (mods[i].code_size + 0xFFFu) & ~(size_t)0xFFFu;
        } }
    g_rh = *img;

    {   const unsigned nt = rebase_text_consts(img->pool, img->code_va, text_end, img->window_lo, img->delta);
        fprintf(stderr, "[rehost] .text constants below 0x%08X: %u lis/addi pairs moved to the pool's copy\n",
                img->window_lo, nt); }
    uint8_t* const sc_base = img->pool + code_round + mods_bytes;
    uint8_t* const r13_base = sc_base + sc_bytes;
    uint8_t* const extra = r13_base + r13_bytes;

    /* Import stubs and syscalls. A module's imports are stubs of the same shape as the EBOOT's. */
    for (uint32_t i = 0; i < ns; i++) rh_patch_stub(be32(stubs + i * 8), be32(stubs + i * 8 + 4));
    unsigned sc_i = 0;
    for (uint32_t i = 0; i < nsc; i++) rh_patch_sc(be32(scs + i * 4), sc_base + (size_t)sc_i++ * SC_TRAMP_BYTES);
    for (unsigned k = 0; k < nmod; k++) {
        for (uint32_t i = 0; i < mods[k].n_stub; i++)
            rh_patch_stub(be32(mods[k].stubs + i * 8), be32(mods[k].stubs + i * 8 + 4));
        for (uint32_t i = 0; i < mods[k].n_sc; i++)
            rh_patch_sc(be32(mods[k].sc + i * 4), sc_base + (size_t)sc_i++ * SC_TRAMP_BYTES);
    }
    {   uint8_t* tramp = patch_r13_range(code_bytes, img->code_va, text_end, r13_base);
        for (unsigned k = 0; k < nmod; k++)
            tramp = patch_r13_range(mods[k].image + (mods[k].code_va - mods[k].base), mods[k].code_va,
                                    mods[k].code_va + mods[k].code_size, tramp); }

    /* Descriptors and jump tables: code words to the pool. */
    unsigned opd_done = patch_words(opds, nopd, img->code_va, img->code_size, img->window_lo);
    unsigned jt_done = patch_words(jts, njt, img->code_va, img->code_size, 0);
    for (unsigned k = 0; k < nmod; k++) {
        const unsigned o = patch_words(mods[k].opd, mods[k].n_opd, mods[k].code_va, mods[k].code_size, 0);
        const unsigned j = patch_words(mods[k].jt, mods[k].n_jt, mods[k].code_va, mods[k].code_size, 0);
        fprintf(stderr, "[rehost] module %s: %u/%u descriptors, %u/%u jump tables, %u r13 sites\n", g_rh_mod[k].name,
                o, mods[k].n_opd, j, mods[k].n_jt, mods[k].n13);
    }
    /* The EBOOT's imports from the modules: each slot gets the export's descriptor (already in guest memory). */
    for (uint32_t i = 0; i < nlink; i++) s32(be32(links + i * 8), be32(links + i * 8 + 4));

    /* Platform rewrites: the EBOOT's .text (the rest of its segment is data the game reads at its own address, never
     * from the pool) and each module's code. */
    size_t plat = rh_platform_patch(img->pool, img->code_va, text_end - img->code_va, img->delta, extra,
                                    RH_PLATFORM_EXTRA);
    for (unsigned k = 0; k < nmod; k++) {
        uint8_t* h = (uint8_t*)(uintptr_t)rh_host_code(mods[k].code_va);
        plat += rh_platform_patch(h, mods[k].code_va, mods[k].code_size, (intptr_t)(uintptr_t)h - (intptr_t)mods[k].code_va,
                                  extra + plat, RH_PLATFORM_EXTRA - plat);
    }
    if (plat) fprintf(stderr, "[rehost] platform rewrites: 0x%zX bytes of trampolines\n", plat);
    {   /* AltiVec instructions the Xenon lacks, in the EBOOT's .text and each module's code */
        size_t v = rh_patch_xenon_vmx(img->pool, img->code_va, text_end - img->code_va, extra + plat,
                                      RH_PLATFORM_EXTRA - plat);
        for (unsigned k = 0; k < nmod; k++)
            v += rh_patch_xenon_vmx((uint8_t*)(uintptr_t)rh_host_code(mods[k].code_va), mods[k].code_va,
                                    mods[k].code_size, extra + plat + v, RH_PLATFORM_EXTRA - plat - v);
        fprintf(stderr, "[rehost] Xenon VMX: %u instructions the Xenon lacks emulated (%u vmulouh, %u vmsumuhm, "
                        "%u vmsumshm, %u vmladduhm, %u vsum4ubs) in 0x%zX bytes of trampolines, %u with no emulation%s\n",
                s_vmx_n, s_vmx_kind_n[1], s_vmx_kind_n[2], s_vmx_kind_n[3], s_vmx_kind_n[4], s_vmx_kind_n[5], v,
                s_vmx_other, s_vmx_count > 0 ? "; counted (J360_VMX_COUNT)" : "");
        plat += v; }
    plat += rh_patch_probes(extra + plat, RH_PLATFORM_EXTRA - plat);
    rh_game_patches();
    /* hw28 (forever360): the GCM command-buffer-full callback. cellGcmSetupContext gives the game's context a callback
     * descriptor naming a sentinel address that the PC's lifted dispatcher routes to hle_gcm_callback; here the game
     * calls it natively, and on the console that page is data. A stub after the platform rewrites does what an import
     * stub does -- r0 = the callback's NID (ppu_sysprx.cpp), on to rh_hle_thunk -- without the TOC store: the game's
     * indirect call saved its TOC itself and then loaded the descriptor's. */
    {   const size_t at = (plat + 15u) & ~(size_t)15u;
        if (at + 32u <= RH_PLATFORM_EXTRA) {
            extern uint32_t ppu_gcm_fifo_callback_nid(void);
            extern uint32_t g_gcm_fifo_callback_entry;   /* cellGcmSys.c */
            uint8_t* p = extra + at;
            const uint32_t nid = ppu_gcm_fifo_callback_nid(), t = (uint32_t)(uintptr_t)rh_hle_thunk;
            const uint32_t w[8] = { lis(0, nid), ori(0, nid), lis(12, t), ori(12, t), 0x7D8903A6u /* mtctr r12 */,
                                    0x4E800420u /* bctr */, 0x60000000u, 0x60000000u };
            for (int i = 0; i < 8; i++) put32(p + i * 4, w[i]);
            g_gcm_fifo_callback_entry = (uint32_t)(uintptr_t)p;
            fprintf(stderr, "[rehost] the GCM buffer-full callback: a stub at %p (NID 0x%08X)\n", (void*)p,
                    (unsigned)nid);
        } else {
            fprintf(stderr, "[rehost] no room for the GCM buffer-full callback's stub\n");
        }
    }
    rh_code_flush(img->pool, img->pool_size);
#if !defined(F360_XSDK)
    {   const size_t st = ((plat + 15u) & ~(size_t)15u) + 64u;   /* past the GCM callback's stub */
        if (st < RH_PLATFORM_EXTRA) rh_vmx_selftest(extra + st, RH_PLATFORM_EXTRA - st); }
#endif

    /* The entry descriptor (now patched) and the TOC it names. */
    img->toc = g32(img->entry_opd + 4);
    img->n_stubs = ns; img->n_sc = nsc; img->n_opd = opd_done; img->n_jt = jt_done;
    g_rh = *img;
    fprintf(stderr, "[rehost] pool %p (0x%zX bytes, delta 0x%llX): %u stubs, %u links, %u sc, %u/%u descriptors, "
                    "%u/%u jump tables; entry 0x%08X -> 0x%08X toc 0x%08X\n",
            (void*)img->pool, img->pool_size, (unsigned long long)img->delta, ns, nlink, nsc, opd_done, nopd, jt_done,
            njt, img->entry_opd, g32(img->entry_opd), img->toc);
    for (unsigned k = 0; k < nmod; k++) free(mods[k].file);
    free(e);
    free(pb);
    return 0;
}
