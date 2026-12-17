/* forever360 re-host glue: what ps3recomp's runtime expects from the PPU scaffold (runtime/ppu/ppu_loader.cpp in a
 * lifted build), for natively running guest code with identity-mapped guest memory (rehost.h). */
#include "ppu_recomp.h"   /* ppu_context, PPU_THREAD_LOCAL (work/rehost, tools/rehost_header.py) */
#include "rehost.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- guest memory: identity-mapped, big-endian like the host --------------------------------------------- */
uint8_t* vm_base = NULL;
uint32_t ppu_vm_size = 0xFFFFFFFFu;   /* nonzero: VM_READY (vm.h); nothing is out of range */
uint32_t g_barrier_sync_watch = 0;
int g_resv_store_active = 0;
uint32_t g_ww_lo = 0, g_ww_hi = 0;
int vm_inline_ok = 1;        /* the lifted header's inline accessors may touch guest memory directly */
int vm_inline_st_ok = 1;
uint32_t g_null_sweep_hi = 0;

#define GP(a) ((uint8_t*)(uintptr_t)(uint32_t)(a))
uint8_t  (vm_read8)(uint64_t a)  { return *GP(a); }
uint16_t (vm_read16)(uint64_t a) { uint16_t v; memcpy(&v, GP(a), 2); return v; }
uint32_t (vm_read32)(uint64_t a) { uint32_t v; memcpy(&v, GP(a), 4); return v; }
uint64_t (vm_read64)(uint64_t a) { uint64_t v; memcpy(&v, GP(a), 8); return v; }
void (vm_write8)(uint64_t a, uint8_t v)   { *GP(a) = v; }
void (vm_write16)(uint64_t a, uint16_t v) { memcpy(GP(a), &v, 2); }
void (vm_write32)(uint64_t a, uint32_t v) { memcpy(GP(a), &v, 4); }
void (vm_write64)(uint64_t a, uint64_t v) { memcpy(GP(a), &v, 8); }

/* Native lwarx/stwcx. in the guest code see host stores to the same line on real hardware and under qemu, so the
 * lifted build's software reservations have nothing to do here. */
void ppu_resv_break_store(uint64_t ea) { (void)ea; }
void ppu_resv_register(ppu_context* c) { (void)c; }
void ps3_ww_report_inline(uint32_t addr, uint64_t val, int width) { (void)addr; (void)val; (void)width; }

/* ---- diagnostics the lifted build provides; nothing to report here yet ------------------------------------ */
void ppu_dump_guest_stack(ppu_context* c, const char* tag) { (void)c; fprintf(stderr, "[rehost] guest stack (%s)\n", tag); }
void ppu_guest_caller(char* out, size_t n) { if (n) out[0] = 0; }
void ppu_log_host_chain(const char* tag) { (void)tag; }
uint32_t ppu_prof_resolve_host(void* ra) { return rh_guest_code((uint64_t)(uintptr_t)ra); }
void ppu_guest_callstack(const char* tag) { (void)tag; }
void ppu_dump_bctrl_ring(uint32_t tid, const char* tag) { (void)tid; (void)tag; }
void ppu_guard_page(uint32_t ea) { (void)ea; }
void lbp_breadcrumb_dump(const char* tag) { (void)tag; }
void ydkj_host_bt(const char* tag) { (void)tag; }
void ppu_register_function(uint64_t addr, void (*fn)(ppu_context*)) { (void)addr; (void)fn; }
const func_entry function_table[1] = { { 0, 0, 0 } };
const uint64_t function_table_count = 0;

/* ---- the current guest thread's context -------------------------------------------------------------------- */
PPU_THREAD_LOCAL ppu_context* g_active_ctx;
static PPU_THREAD_LOCAL ppu_context t_host_ctx;   /* host threads that call into the guest without one */

static ppu_context* cur_ctx(void) { return g_active_ctx ? g_active_ctx : &t_host_ctx; }

/* A guest stack below 4 GB for host threads whose own stack is above it (the guest keeps pointers in 32 bits).
 * On the console every stack is below 4 GB and this returns 0 (stay on the current stack). */
static uint64_t guest_stack_for_this_thread(void)
{
    const uint64_t here = (uint64_t)(uintptr_t)__builtin_frame_address(0);
    if (here < 0x100000000ull) return 0;
    static PPU_THREAD_LOCAL uint64_t top;
    if (!top) {
        static volatile uint32_t next = 0;
        const uint32_t slot = __sync_fetch_and_add(&next, 1) % 64u;
        top = 0xDF000000u + (slot + 1) * 0x00040000u - 0x100;   /* VM_CB_STACK region, 256 KB slots (vm.h) */
    }
    return top;
}

/* ---- guest -> host ------------------------------------------------------------------------------------------ */
extern void ps3_hle_call(uint32_t nid, ppu_context* ctx);
extern int lv2_try_syscall(ppu_context* ctx);

/* save (every platform's rh_hle_thunk): r3-r10 at [0..7], f1-f13 at [8..20], the caller's stack pointer at [21]
 * and its LR at [22]. */
rh_trail g_rh_trail[RH_TRAIL_SLOTS];
rh_prof g_rh_prof[RH_TRAIL_SLOTS];
rh_task_ran g_rh_task_ran[RH_TASK_SLOTS];

/* A SPURS task's work between two WAIT_SIGNALs (spu_workload.c), by taskset; a slot is claimed once. */
void f360_task_ran(uint32_t taskset, uint32_t ms)
{
    for (unsigned i = 0; i < RH_TASK_SLOTS; i++) {
        rh_task_ran* t = &g_rh_task_ran[i];
        uint32_t cur = t->taskset;
        if (!cur) {
            cur = __sync_val_compare_and_swap(&t->taskset, 0u, taskset);   /* the old value: 0 = ours now */
            if (!cur) cur = taskset;
        }
        if (cur != taskset) continue;
        __atomic_fetch_add(&t->ms, ms, __ATOMIC_RELAXED);
        __atomic_fetch_add(&t->rounds, 1u, __ATOMIC_RELAXED);
        return;
    }
}

/* key's slot in a thread's table (claimed on first use; only the owning thread writes keys) */
static void rh_prof_add(rh_prof_slot* s, unsigned n, uint32_t key, uint32_t dt)
{
    for (unsigned i = 0; i < n; i++) {
        if (s[i].key != key) {
            if (s[i].key) continue;
            s[i].key = key;
        }
        s[i].ticks += dt;
        s[i].calls++;
        return;
    }
}

void rh_hle_entry(uint64_t nid, uint64_t* save)
{
    ppu_context* c = cur_ctx();
    {   rh_trail* t = &g_rh_trail[rh_slot(c->thread_id)];
        t->nid = (uint32_t)nid;
        t->nid_lr = rh_guest_code(save[22]);
        t->hle_calls++; }
    const uint64_t caller_sp = save[21];
    for (int i = 0; i < 8; i++) c->gpr[3 + i] = save[i];
    for (int i = 0; i < 13; i++) memcpy(&c->fpr[1 + i], &save[8 + i], 8);
    c->gpr[1] = caller_sp;
    c->gpr[2] = vm_read64(caller_sp + 40);   /* the stub saved the guest TOC there */
    c->lr = save[22];
    rh_prof* p = &g_rh_prof[rh_slot(c->thread_id)];
    const int outer = p->depth++ == 0;
    const uint32_t t0 = rh_tb();
    ps3_hle_call((uint32_t)nid, c);
    p->depth--;
    if (outer) {
        const uint32_t dt = rh_tb() - t0;
        p->hle_ticks += dt;
        rh_prof_add(p->nid, RH_PROF_NIDS, (uint32_t)nid, dt);
    }
    if (c->gpr[13] && !rh_tls_main()) rh_tls_set_main((uint32_t)c->gpr[13]);   /* sys_initialize_tls (rehost.c) */
    save[0] = c->gpr[3];
    save[1] = c->gpr[4];
    memcpy(&save[8], &c->fpr[1], 8);
}

/* lv2: what ppu_loader.cpp's lv2_syscall does without its diagnostics.
 *
 * That includes delivering pending GCM vblank/flip/user handlers at the timer sleeps (cellGcmSys.c ppu_gcm_pump).
 * They are otherwise delivered only at imports, and ppu_hle.cpp's fast path (uncontended lwmutex lock/unlock)
 * returns before its pump. Katamari Forever's vsync wait (0x36B690) sleeps with a raw sys_timer_usleep(300) until
 * its vblank handler (0x36AA38) has counted enough vblanks; on the console (hw05, 2026-11-19) the main thread sat
 * in it for 90 s after the 7th flip, because by then only the sound mixer was making imports, all fast-path. */
extern void ppu_gcm_pump(void);
void lv2_syscall(ppu_context* c)
{
    if (c->gpr[11] == 141 || c->gpr[11] == 142) ppu_gcm_pump();
    if (lv2_try_syscall(c)) return;
    static int logged = 0;
    if (logged++ < 30) fprintf(stderr, "[rehost] lv2 syscall %llu not implemented\n", (unsigned long long)c->gpr[11]);
    c->gpr[3] = 0;
}

/* save (every platform's rh_sc_common): r3-r11 at [0..8], the site's stack pointer at [9]. The site's trampoline
 * frame sits 512 bytes below that, with the guest LR at +120 and the site at +144 (rehost.c rh_patch_sc). */
/* A probe's hit (F360_PROBE, rehost.c). journey360's heap census: F360_PROBE=3D5204,B955C,B9528,33F094 --
 * MspaceAllocator::Malloc(this, size, align)'s entry (#0: the size, per thread), the two allocation wrappers' return
 * points (#1, #2: r3 the block, the wrapper's two callers up the stack) and MspaceAllocator::Free(this, block)'s entry
 * (#3). Every 8192 events, the call sites holding the most live bytes. */
static PPU_THREAD_LOCAL uint32_t t_probe_size;
extern uint32_t s_probe_site(int index);
#ifndef PROBE_MAX
#define PROBE_MAX 16
#endif
static PPU_THREAD_LOCAL uint32_t t_item_handler;   /* #4, 0x2AB2BC: the resource loader's handler lookup returned */
static PPU_THREAD_LOCAL char t_item_type[40];
static uint32_t probe_ra(uint32_t sp, int up)
{
    for (int k = 0; k < up; k++) { const uint32_t n = vm_read32(sp + 4); if (n <= sp || n - sp > 0x100000u) return 0; sp = n; }
    const uint32_t ra = vm_read32(sp + 20);
    return rh_guest_code(ra) ? rh_guest_code(ra) : ra;
}
unsigned long long g_probe_hits[16];   /* per probe position, for the host's once-a-second report (J360_RING) */
static void rh_probe_hit(int index, ppu_context* c, uint32_t caller)
{
    __atomic_fetch_add(&g_probe_hits[index & 15], 1, __ATOMIC_RELAXED);
    enum { NLIVE = 1u << 20, NSITE = 512 };
    static struct { uint32_t ptr, size; uint16_t site; } *live;
    static struct { uint32_t ra1, ra2; uint64_t bytes, peak; uint32_t blocks; } site[NSITE];
    static unsigned nsite;
    static unsigned long long events, live_total;
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    /* Handlers are chosen by the probed site, so any list of sites can be given. */
    static const uint32_t k_role_site[8] = { 0x3D5204u, 0xB955Cu, 0xB9528u, 0x33F094u, 0x2AB2BCu, 0x2C7404u, 0x2C7E50u, 0x2D9688u };
    const int slot = index;
    index = 8;
    for (int k = 0; k < 8; k++) if (s_probe_site(slot) == k_role_site[k]) { index = k; break; }
    if (index >= 8) {   /* plain hit counters: r3-r6 for the first few, a count every 256 */
        static unsigned long long nh[PROBE_MAX];
        const unsigned long long n = ++nh[slot];
        index = slot;
        if (s_probe_site(index) == 0x002D8F94u && n <= 6) {   /* journey360: the texture object's IsA slot */
            const uint32_t o = (uint32_t)c->gpr[4], vt = vm_read32(o), opd = vm_read32(vt + 4);
            fprintf(stderr, "[probe] tex obj 0x%08X vt 0x%08X slot1 opd 0x%08X code 0x%08X; type 0xEA2A80: %08X %08X %08X %08X\n",
                    o, vt, opd, vm_read32(opd), vm_read32(0xEA2A80), vm_read32(0xEA2A84), vm_read32(0xEA2A88),
                    vm_read32(0xEA2A8C));
        }
        if (s_probe_site(index) == 0x002D573Cu && vm_read32((uint32_t)c->gpr[3] + 0x1Cu) != 0) {
            /* journey360: a wait on a fence object's in-flight flag (+0x1C); +0x18 the fence value */
            static uint32_t seen[32]; static int ns;
            const uint32_t o = (uint32_t)c->gpr[3];
            int k = 0;
            while (k < ns && seen[k] != o) k++;
            if (k == ns && ns < 32) {
                seen[ns++] = o;
                fprintf(stderr, "[probe] fence wait #%d: obj 0x%08X: %08X %08X %08X %08X %08X %08X fence %08X busy %08X "
                        "caller 0x%08X thread 0x%llX hit %llu\n", ns, o, vm_read32(o), vm_read32(o + 4), vm_read32(o + 8),
                        vm_read32(o + 12), vm_read32(o + 16), vm_read32(o + 20), vm_read32(o + 24), vm_read32(o + 28),
                        caller, (unsigned long long)c->thread_id, n);
            }
        }
        if (s_probe_site(index) == 0x0002C1C8u) {   /* journey360: the frame's wait on a job chain's counter */
            static uint32_t seen[32]; static int ns;
            const uint32_t o = (uint32_t)c->gpr[3];
            int k = 0;
            while (k < ns && seen[k] != o) k++;
            if (k == ns && ns < 32) {
                seen[ns++] = o;
                fprintf(stderr, "[probe] chain wait #%d: obj 0x%08X (counter 0x%08X = %u, guard 0x%08X) caller 0x%08X "
                        "hit %llu\n", ns, o, o + 0x46FE00u, vm_read32(o + 0x46FE00u), o + 0x46FB80u, caller, n);
            }
        }
        if (n <= 6 || (n & 255) == 0)
            fprintf(stderr, "[probe] #%d 0x%08X hit %llu: r3=0x%08X r4=0x%08X r5=0x%08X r6=0x%08X lr 0x%08X thread 0x%llX\n",
                    index, s_probe_site(index), n, (uint32_t)c->gpr[3], (uint32_t)c->gpr[4], (uint32_t)c->gpr[5],
                    (uint32_t)c->gpr[6], caller, (unsigned long long)c->thread_id);
        return;
    }
    if (index == 7) {   /* 0x2D9688: a texture job descriptor written at r8 into the ring at 0xE92400 */
        static unsigned long long n7;
        const uint32_t e = (uint32_t)c->gpr[8];
        if (n7++ < 12 || (n7 & 63) == 0) {
            fprintf(stderr, "[tex] job #%llu at 0x%08X: %08X %08X %08X %08X %08X %08X %08X %08X ring w=0x%08X r=0x%08X [%08X..%08X)\n",
                    n7, e, vm_read32(e), vm_read32(e + 4), vm_read32(e + 8), vm_read32(e + 12), vm_read32(e + 16),
                    vm_read32(e + 20), vm_read32(e + 24), vm_read32(e + 28), vm_read32(0xE92410), vm_read32(0xE92490),
                    vm_read32(0xE92408), vm_read32(0xE9240C));
            const uint32_t list = vm_read32(e + 0x14), cnt = vm_read32(e + 0xC);
            for (uint32_t k = 0; k < cnt && k < 3 && list; k++)
                fprintf(stderr, "[tex]   entry %u: %08X %08X %08X %08X %08X %08X\n", k, vm_read32(list + k * 24),
                        vm_read32(list + k * 24 + 4), vm_read32(list + k * 24 + 8), vm_read32(list + k * 24 + 12),
                        vm_read32(list + k * 24 + 16), vm_read32(list + k * 24 + 20));
        }
        return;
    }
    if (index == 6) {   /* 0x2C7E50, the per-frame walk: a non-null slot (r3), node+i (r4), its flag 0x28 (r5) */
        static unsigned long long cnt[4], n6;
        static int scanned;
        const uint32_t ni = (uint32_t)c->gpr[4];
        const int f28 = (int)(c->gpr[5] & 0xFF) != 0, f2e = vm_read8(ni + 0x2e) != 0;
        pthread_mutex_lock(&lock);
#ifndef F360_XSDK
        /* Once: who holds a pointer to this slot's release flag (node+0x2E+i), or to the node or the slot's buffer?
         * Readable mappings below 4 GB, from /proc/self/maps (test host only). */
        if (f28 && !f2e && scanned++ == 8 && getenv("J360_TEX_SCAN")) {
            const uint32_t want[3] = { ni + 0x2e, ni, (uint32_t)c->gpr[3] };
            static const char* what[3] = { "flag", "node+i", "buffer" };
            FILE* m = fopen("/proc/self/maps", "r");
            char line[512];
            unsigned hits = 0;
            fprintf(stderr, "[tex] scan for 0x%08X (flag) 0x%08X (node+i) 0x%08X (buffer)\n", want[0], want[1], want[2]);
            while (m && fgets(line, sizeof line, m)) {
                unsigned long lo, hi; char perm[8];
                if (sscanf(line, "%lx-%lx %7s", &lo, &hi, perm) != 3 || perm[0] != 'r' || hi > 0x100000000ul) continue;
                for (unsigned long a = lo; a + 4 <= hi && hits < 40; a += 4) {
                    const uint32_t v = *(const uint32_t*)(uintptr_t)a;
                    for (int k = 0; k < 3; k++) if (v == want[k] && v) {
                        const uint32_t g = (uint32_t)a;
                        fprintf(stderr, "[tex]   %s at 0x%08X: %08X %08X %08X %08X | %08X %08X %08X %08X\n", what[k], g,
                                vm_read32(g - 16), vm_read32(g - 12), vm_read32(g - 8), vm_read32(g - 4), vm_read32(g),
                                vm_read32(g + 4), vm_read32(g + 8), vm_read32(g + 12));
                        hits++;
                    }
                }
            }
            if (m) fclose(m);
            /* the records around the first heap hit, 0x20 apart: back to the array's start (a record whose +0x10 isn't a
             * heap pointer), then pointers to that start */
            {
                uint32_t r0 = 0;
                m = fopen("/proc/self/maps", "r");
                while (m && fgets(line, sizeof line, m) && !r0) {
                    unsigned long lo, hi; char perm[8];
                    if (sscanf(line, "%lx-%lx %7s", &lo, &hi, perm) != 3 || perm[0] != 'r' || lo >= 0x40000000ul || hi <= 0x10000000ul) continue;
                    if (lo < 0x10000000ul) lo = 0x10000000ul;
                    if (hi > 0x40000000ul) hi = 0x40000000ul;
                    for (unsigned long a = lo; a + 4 <= hi; a += 4)
                        if (*(const uint32_t*)(uintptr_t)a == want[0]) { r0 = (uint32_t)a - 0x10; break; }
                }
                if (m) fclose(m);
                if (r0) {
                    for (int k = -6; k <= 3; k++) {
                        const uint32_t g = r0 + k * 0x20;
                        fprintf(stderr, "[tex]   rec%+d 0x%08X: %08X %08X %08X %08X %08X %08X %08X %08X\n", k, g, vm_read32(g),
                                vm_read32(g + 4), vm_read32(g + 8), vm_read32(g + 12), vm_read32(g + 16), vm_read32(g + 20),
                                vm_read32(g + 24), vm_read32(g + 28));
                    }
                    {   /* one pass: anything pointing at a record boundary within 64 records of it */
                        const uint32_t lo_t = r0 - 64 * 0x20, hi_t = r0 + 64 * 0x20;
                        FILE* m2 = fopen("/proc/self/maps", "r");
                        unsigned found = 0;
                        while (m2 && fgets(line, sizeof line, m2) && found < 30) {
                            unsigned long lo, hi; char perm[8];
                            if (sscanf(line, "%lx-%lx %7s", &lo, &hi, perm) != 3 || perm[0] != 'r' || lo >= 0x100000000ul) continue;
                            if (hi > 0x100000000ul) hi = 0x100000000ul;
                            for (unsigned long a = lo; a + 4 <= hi && found < 30; a += 4) {
                                const uint32_t v = *(const uint32_t*)(uintptr_t)a;
                                if (v >= lo_t && v <= hi_t && ((v - r0) & 0x1F) == 0 && (a < 0x0FE00000ul || a >= 0x10000000ul) &&
                                    (a < lo_t || a > hi_t + 0x20)) {
                                    const uint32_t g = (uint32_t)a;
                                    fprintf(stderr, "[tex]   ->rec%+d (0x%08X) at 0x%08X: %08X %08X %08X %08X | %08X %08X %08X %08X\n",
                                            (int)((int32_t)(v - r0) / 0x20), v, g, vm_read32(g - 16), vm_read32(g - 12),
                                            vm_read32(g - 8), vm_read32(g - 4), vm_read32(g), vm_read32(g + 4), vm_read32(g + 8),
                                            vm_read32(g + 12));
                                    found++;
                                }
                            }
                        }
                        if (m2) fclose(m2);
                    }
                }
            }
            /* second level: pointers into the 0x40 bytes before each heap hit (the records holding them) */
            uint32_t rec[16]; unsigned nrec = 0;
            m = fopen("/proc/self/maps", "r");
            while (m && fgets(line, sizeof line, m)) {
                unsigned long lo, hi; char perm[8];
                if (sscanf(line, "%lx-%lx %7s", &lo, &hi, perm) != 3 || perm[0] != 'r' || hi > 0x100000000ul) continue;
                for (unsigned long a = lo; a + 4 <= hi; a += 4) {
                    const uint32_t v = *(const uint32_t*)(uintptr_t)a;
                    if (v == want[0] && (a < 0x0FE00000ul || a >= 0x10000000ul) && a < 0x40000000ul && nrec < 16)
                        rec[nrec++] = (uint32_t)a;
                }
            }
            if (m) { rewind(m); }
            hits = 0;
            while (m && fgets(line, sizeof line, m)) {
                unsigned long lo, hi; char perm[8];
                if (sscanf(line, "%lx-%lx %7s", &lo, &hi, perm) != 3 || perm[0] != 'r' || hi > 0x100000000ul) continue;
                for (unsigned long a = lo; a + 4 <= hi && hits < 40; a += 4) {
                    const uint32_t v = *(const uint32_t*)(uintptr_t)a;
                    for (unsigned k = 0; k < nrec; k++) if (v <= rec[k] && rec[k] - v < 0x40 && v > 0x10000) {
                        const uint32_t g = (uint32_t)a;
                        fprintf(stderr, "[tex]   ->rec 0x%08X (+0x%X) at 0x%08X: %08X %08X %08X %08X | %08X %08X %08X %08X\n",
                                v, rec[k] - v, g, vm_read32(g - 16), vm_read32(g - 12), vm_read32(g - 8), vm_read32(g - 4),
                                vm_read32(g), vm_read32(g + 4), vm_read32(g + 8), vm_read32(g + 12));
                        hits++;
                        break;
                    }
                }
            }
            if (m) fclose(m);
        }
#endif
        cnt[f28 * 2 + f2e]++;
        if ((n6 & 1023) == 0) {
            const uint32_t rd = vm_read32(0xE92490);
            fprintf(stderr, "[tex] ring 0xE92400: lock %u size %u [%08X..%08X) write %08X read %08X\n", vm_read32(0xE92400),
                    vm_read32(0xE92404), vm_read32(0xE92408), vm_read32(0xE9240C), vm_read32(0xE92410), rd);
            for (uint32_t e = rd - 0x40; e <= rd + 0x40; e += 0x20)
                fprintf(stderr, "[tex]   %s%08X: %08X %08X %08X %08X %08X %08X %08X %08X\n", e == rd ? ">" : " ", e,
                        vm_read32(e), vm_read32(e + 4), vm_read32(e + 8), vm_read32(e + 12), vm_read32(e + 16),
                        vm_read32(e + 20), vm_read32(e + 24), vm_read32(e + 28));
            fprintf(stderr, "[tex]   ring words 0x14..0x90:");
            for (uint32_t o = 0x14; o <= 0x9C; o += 4) fprintf(stderr, " %08X", vm_read32(0xE92400 + o));
            fprintf(stderr, "\n");
        }
        if ((++n6 & 4095) == 0)
            fprintf(stderr, "[tex] walk: slots seen %llu: loaded+released %llu, loaded only %llu, released only %llu, neither %llu\n",
                    n6, cnt[3], cnt[2], cnt[1], cnt[0]);
        pthread_mutex_unlock(&lock);
        return;
    }
    if (index == 5) {   /* 0x2C7404: the texture streamer's per-buffer completion (sets a slot's 'loaded' flag) */
        static unsigned long long n5;
        const uint32_t sp = (uint32_t)c->gpr[1];
        if (n5++ < 16 || (n5 & 255) == 0)
            fprintf(stderr, "[tex] done #%llu this=0x%08X r4=0x%08X r5=0x%08X r6=0x%08X from 0x%08X <- 0x%08X <- 0x%08X tid=%u\n",
                    n5, (uint32_t)c->gpr[3], (uint32_t)c->gpr[4], (uint32_t)c->gpr[5], (uint32_t)c->gpr[6], caller,
                    probe_ra(sp, 0), probe_ra(sp, 1), (unsigned)c->thread_id);
        return;
    }
    if (index == 4) {
        t_item_handler = (uint32_t)c->gpr[3];
        const uint32_t nm = vm_read32((uint32_t)c->gpr[1] + 0x74);
        int i = 0;
        for (; nm && i < 39; i++) { const uint8_t ch = vm_read8(nm + i); if (!ch) break; t_item_type[i] = (char)ch; }
        t_item_type[i] = 0;
        return;
    }
    if (index == 0) {
        t_probe_size = (uint32_t)c->gpr[4];
        const uint32_t self = (uint32_t)c->gpr[3];
        if (self != 0x009D81E0u) {   /* another MspaceAllocator than the global one the wrappers use */
            static struct { uint32_t self, caller, ra2, calls; uint64_t bytes; } os[128];
            static unsigned nos; static unsigned long long oc;
            const uint32_t ra2 = probe_ra((uint32_t)c->gpr[1], 1);
            pthread_mutex_lock(&lock);
            unsigned k = 0;
            while (k < nos && !(os[k].self == self && os[k].caller == caller && os[k].ra2 == ra2)) k++;
            if (k == nos && nos < 128) { os[k].self = self; os[k].caller = caller; os[k].ra2 = ra2; nos++; }
            if (k < 128) { os[k].calls++; os[k].bytes += t_probe_size; }
            if (t_probe_size >= 0x100000u)
                fprintf(stderr, "[heap2] this=0x%08X 0x%X bytes from 0x%08X <- 0x%08X tid=%u\n", self, t_probe_size,
                        caller, ra2, (unsigned)c->thread_id);
            if ((++oc & 1023) == 0) {
                fprintf(stderr, "[heap2] %llu calls on other allocators; by bytes asked:", oc);
                for (unsigned i = 0; i < nos; i++) if (os[i].bytes >= 0x80000u)
                    fprintf(stderr, " this=%08X %08X<-%08X %u calls %llu KB;", os[i].self, os[i].caller, os[i].ra2,
                            os[i].calls, (unsigned long long)(os[i].bytes >> 10));
                fprintf(stderr, "\n");
            }
            pthread_mutex_unlock(&lock);
        }
        return;
    }
    pthread_mutex_lock(&lock);
    if (!live) live = calloc(NLIVE, sizeof *live);
    if (index == 1 || index == 2) {
        const uint32_t ptr = (uint32_t)c->gpr[3], sp = (uint32_t)c->gpr[1];
        const uint32_t ra1 = probe_ra(sp, 1), ra2 = probe_ra(sp, 2);
        unsigned k = 0;
        while (k < nsite && !(site[k].ra1 == ra1 && site[k].ra2 == ra2)) k++;
        if (k == nsite && nsite < NSITE) { site[k].ra1 = ra1; site[k].ra2 = ra2; nsite++; }
        if (ptr && k < NSITE) {
            unsigned h = (ptr >> 4) * 2654435761u & (NLIVE - 1);
            while (live[h].ptr && live[h].ptr != ptr) h = (h + 1) & (NLIVE - 1);
            live[h].ptr = ptr; live[h].size = t_probe_size; live[h].site = (uint16_t)k;
            site[k].bytes += t_probe_size; site[k].blocks++;
            if (site[k].bytes > site[k].peak) site[k].peak = site[k].bytes;
            live_total += t_probe_size;
        }
        if (ra1 == 0x002AB30Cu && t_probe_size >= 0x10000u) {   /* journey360: the resource loader's item buffer */
            static unsigned shown;
            if (shown++ < 30)
                fprintf(stderr, "[heap] item 0x%X bytes at 0x%08X type '%s' handler 0x%08X\n", t_probe_size, ptr,
                        t_item_type, t_item_handler);
        }
        if (!ptr) fprintf(stderr, "[heap] FAILED 0x%X bytes for 0x%08X <- 0x%08X (live %llu KB)\n", t_probe_size, ra1, ra2,
                          live_total >> 10);
    } else if (index == 3) {
        const uint32_t ptr = (uint32_t)c->gpr[4];
        unsigned h = (ptr >> 4) * 2654435761u & (NLIVE - 1), n = 0;
        while (live[h].ptr && live[h].ptr != ptr && n++ < NLIVE) h = (h + 1) & (NLIVE - 1);
        if (live[h].ptr == ptr && ptr) {
            if (site[live[h].site].ra1 == 0x002AB30Cu && live[h].size >= 0x10000u) {
                static unsigned shown;
                const uint32_t sp = (uint32_t)c->gpr[1];
                if (shown++ < 12)
                    fprintf(stderr, "[heap] item 0x%X at 0x%08X freed from 0x%08X <- 0x%08X <- 0x%08X <- 0x%08X tid=%u\n",
                            live[h].size, ptr, caller, probe_ra(sp, 0), probe_ra(sp, 1), probe_ra(sp, 2),
                            (unsigned)c->thread_id);
            }
            site[live[h].site].bytes -= live[h].size; site[live[h].site].blocks--;
            live_total -= live[h].size;
            /* backward-shift delete keeps the probe chains whole */
            unsigned i = h;
            for (;;) {
                live[i].ptr = 0;
                unsigned j = i;
                for (;;) {
                    j = (j + 1) & (NLIVE - 1);
                    if (!live[j].ptr) goto done;
                    const unsigned home = (live[j].ptr >> 4) * 2654435761u & (NLIVE - 1);
                    if (((j - home) & (NLIVE - 1)) >= ((j - i) & (NLIVE - 1))) break;
                }
                live[i] = live[j];
                i = j;
            }
        done:;
        }
    }
    if ((++events & 8191) == 0) {
        fprintf(stderr, "[heap] %llu events, live %llu KB; most live:", events, live_total >> 10);
        static uint8_t shown[NSITE];
        memset(shown, 0, sizeof shown);
        for (int r = 0; r < 10; r++) {
            unsigned best = NSITE; uint64_t bb = 0;
            for (unsigned i = 0; i < nsite; i++) if (!shown[i] && site[i].bytes > bb) { bb = site[i].bytes; best = i; }
            if (best == NSITE) break;
            shown[best] = 1;
            fprintf(stderr, " %08X<-%08X %u blocks %llu KB;", site[best].ra1, site[best].ra2, site[best].blocks,
                    (unsigned long long)(site[best].bytes >> 10));
        }
        fprintf(stderr, "\n");
    }
    pthread_mutex_unlock(&lock);
}

void rh_sc_entry(uint64_t* save)
{
    ppu_context* c = cur_ctx();
    for (int i = 0; i < 9; i++) c->gpr[3 + i] = save[i];
    uint32_t caller;
    {   rh_trail* t = &g_rh_trail[rh_slot(c->thread_id)];
        const uint8_t* tf = (const uint8_t*)(uintptr_t)(save[9] - 512);
        uint64_t site, lr;
        memcpy(&site, tf + 144, 8);
        memcpy(&lr, tf + 120, 8);
        t->sc = (uint32_t)c->gpr[11];
        t->sc_site = (uint32_t)site;
        t->sc_lr = caller = rh_guest_code(lr);
        t->sc_calls++; }
    c->gpr[1] = save[9];
    {   extern int rh_probe_index(uint32_t site);
        const int pi = rh_probe_index(g_rh_trail[rh_slot(c->thread_id)].sc_site);
        if (pi >= 0) {
            rh_probe_hit(pi, c, caller);
            for (int i = 0; i < 8; i++) save[i] = c->gpr[3 + i];
            return;
        } }
    rh_prof* p = &g_rh_prof[rh_slot(c->thread_id)];
    const int outer = p->depth++ == 0;
    const uint32_t sc = (uint32_t)c->gpr[11];
    const uint32_t t0 = rh_tb();
    lv2_syscall(c);
    p->depth--;
    if (outer) {
        const uint32_t dt = rh_tb() - t0;
        p->sc_ticks += dt;
        /* hw21: keyed on the caller too (RH_SC_KEY), so the report says which loop of the game's waits or sleeps */
        rh_prof_add(p->sc, RH_PROF_SCS, RH_SC_KEY(sc, caller), dt);
    }
    /* r3-r10 back, not r3 alone (hw10 sweep): lv2 returns some results in r4-r7, sys_event_queue_receive the whole
     * event (source, data1-3; sys_event.c), and the game reads them straight after the sc. Only r3 came back, so the
     * sound engine's decoder server (0x412D78) dispatched on stale registers: once real ATRAC decoders existed, a
     * zero "handle" matched an empty slot and it called a null callback (qemu, exit 139). The PC's lifted code
     * shares one context and never lost them. Syscalls that leave r4-r10 alone hand back what they were given. */
    for (int i = 0; i < 8; i++) save[i] = c->gpr[3 + i];
}

/* ---- host -> guest ------------------------------------------------------------------------------------------ */
/* Guest code addresses the runtime still holds in guest terms go to the pool; descriptor code words are patched. */
static uint64_t to_host(uint64_t code) { return code < 0x100000000ull ? rh_host_code((uint32_t)code) : code; }

/* ps3_guest_call(opd, args): a callback into the guest (cellSysutil events, GCM handlers, savedata, ...). It runs
 * in a context of its own, so the HLE call it may be nested in keeps its registers. */
uint64_t ppu_guest_call(uint32_t opd, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5,
                        uint64_t a6, uint64_t a7)
{
    if (!opd) return 0;
    const uint32_t code = vm_read32(opd), toc = vm_read32(opd + 4);
    ppu_context nested;
    ppu_context* outer = g_active_ctx;
    memset(&nested, 0, sizeof nested);
    nested.thread_id = outer ? outer->thread_id : 0;
    nested.gpr[13] = outer ? outer->gpr[13] : rh_tls_main();   /* the guest's own lookups go by stack (rehost.c) */
    g_active_ctx = &nested;
    const uint64_t args[9] = { a0, a1, a2, a3, a4, a5, a6, a7, 0 };
    uint64_t out[2] = { 0, 0 };
    rh_enter(to_host(code), toc, guest_stack_for_this_thread(), args, out);
    g_active_ctx = outer;
    return out[0];
}

static void rh_guest_caller(uint32_t opd, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4,
                            uint64_t a5, uint64_t a6, uint64_t a7)
{
    (void)ppu_guest_call(opd, a0, a1, a2, a3, a4, a5, a6, a7);
}

/* The runtime calls a guest function by code address with its registers in ctx (r2, r3-r10), result in r3. */
void ps3_indirect_call(ppu_context* c)
{
    uint64_t out[2] = { 0, 0 };
    uint64_t args[9];
    for (int i = 0; i < 8; i++) args[i] = c->gpr[3 + i];
    args[8] = c->gpr[12];
    rh_enter(to_host(c->ctr), c->gpr[2], guest_stack_for_this_thread(), args, out);
    c->gpr[3] = out[0];
}

/* sys_ppu_thread_create's threads start here (g_ppu_thread_entry_trampoline): ctx->cia is the entry descriptor,
 * ctx->gpr[1] the guest stack the runtime allocated, r3-r10 the arguments. */
static void rh_thread_entry(ppu_context* c)
{
#if defined(F360_XSDK)
    /* Already on F360_HW_GUEST: sys_ppu_thread.c's ppu_host_thread_proc moves it before its setjmp (hw10). */
    f360_watch_register("guest", (uint32_t)c->thread_id);
#endif
    const uint32_t opd = (uint32_t)c->cia;
    const uint32_t code = vm_read32(opd), toc = vm_read32(opd + 4);
    c->gpr[2] = toc;
    g_active_ctx = c;
    /* Its own TLS (rehost.c, the game's r13 sites), as ppu_loader.cpp's entry gives a lifted thread, and its stack's
     * entries in the lookup: lv2's answer for this thread (written just below its sp, which is unused yet). */
    if (!c->gpr[13]) c->gpr[13] = rh_tls_block(c->thread_id);
    {   extern int64_t sys_ppu_thread_get_stack_information(ppu_context* ctx);
        const uint64_t r3 = c->gpr[3];
        const uint32_t info = ((uint32_t)c->gpr[1] - 256u) & ~15u;
        c->gpr[3] = info;
        (void)sys_ppu_thread_get_stack_information(c);
        c->gpr[3] = r3;
        const uint32_t lo = vm_read32(info), size = vm_read32(info + 4);
        rh_tls_thread(lo, lo + size, (uint32_t)c->gpr[13]);
        /* The first few, then each stack higher than any before: a run whose threads come and go should stop
         * reaching new ones (sys_ppu_thread_create reuses finished threads' stacks). */
        static unsigned logged;
        static uint32_t highest;
        const int fresh = lo + size > highest;
        if (fresh) highest = lo + size;
        if (logged < 16 || (fresh && logged < 64)) {
            logged++;
            fprintf(stderr, "[rehost] thread %llu: TLS r13 0x%08X, stack 0x%08X+0x%X%s\n",
                    (unsigned long long)c->thread_id, (unsigned)c->gpr[13], (unsigned)lo, (unsigned)size,
                    fresh ? " (new)" : "");
        } }
    uint64_t args[9];
    for (int i = 0; i < 8; i++) args[i] = c->gpr[3 + i];
    args[8] = c->gpr[12];
    uint64_t out[2] = { 0, 0 };
    rh_enter(to_host(code), toc, c->gpr[1], args, out);
    c->gpr[3] = out[0];
}

typedef void (*ppu_thread_entry_fn)(ppu_context* ctx);
extern ppu_thread_entry_fn g_ppu_thread_entry_trampoline;
typedef void (*ps3_guest_caller_fn)(uint32_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                    uint64_t);
extern ps3_guest_caller_fn g_ps3_guest_caller;

void rh_install_runtime_hooks(void)
{
    g_ppu_thread_entry_trampoline = rh_thread_entry;
    g_ps3_guest_caller = rh_guest_caller;
}
