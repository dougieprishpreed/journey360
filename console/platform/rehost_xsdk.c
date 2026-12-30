/* journey360 re-host platform layer (from forever360): the console (xsdk, 32-bit mode). rehost.h has the contracts.
 *
 * Guest memory is identity-mapped. The ranges the runtime uses are reserved first thing (xsdk_title_preheap, before
 * xsdk's heap takes the address space) and committed as the runtime allocates them (rh_commit, through vm_commit):
 * the console has no fault handler, so nothing may touch a page before it is committed. The heap's own reservation
 * is capped (xsdk_heap_reserve_limit) so both fit the title's 767 MB of address space. */
#include "j360_pager.h"
#include "rehost.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "xsdk/jit.h"
#include "xsdk/kernel.h"
#include "xsdk/log.h"
#include "xsdk/thread.h"

/* What the host heap may grow to (tools/xsdk/patches/0002-heap-reserve-limit.patch). */
const uint32_t xsdk_heap_reserve_limit = 48u << 20;
/* hw43: newlib's heap (sbrk) and the blocks malloc maps apart in 64 KB pages (tools/xsdk/patches/0009-heap-large-pages):
 * hw40's bench timed a random load over 8 MB at ~190 ns in them against ~300 in 4 KB pages, a store ~30 against ~130.
 * Past a failed 64 KB-page commit the heap goes on in physical memory in 4 KB pages (the log's "sbrk:" lines). */
const uint32_t xsdk_heap_large_pages = 1;

/* Reserved at boot; `commit` bytes from the start committed at once. vm.h's F360_XSDK map. Everything stays below
 * 0x2FFF0000, where the title's 4 KB-page space ends (probe A); the first hardware run had RSX local memory at
 * 0x25000000 +256 MB and the SPU windows at 0x36000000, both refused (0xC000000D), and froze at the first write. */
#define RSX_LOCAL 0x20000000u                    /* vm.h VM_RSX_LOCAL_BASE */
static const struct { uint32_t addr, size, commit; } k_ranges[] = {
    { 0x00070000u, 0x00F90000u, 0x00F90000u },   /* the EBOOT's code (its constants), data and bss, the PRX modules */
    { 0x04000000u, 0x04000000u, 0 },             /* HLE heap, audio ports, sys_vm (above xsdk's 48 MB heap) */
    { 0x08000000u, 0x00200000u, 0x00200000u },   /* SPU local store windows */
    { 0x0D000000u, 0x01000000u, 0 },             /* SPU segment tables and staged images (lv2_register.c, ppu_sysprx.cpp) */
    { 0x0E000000u, 0x00100000u, 0x00100000u },   /* sys_initialize_tls blocks (lv2_register.c) */
    /* The runtime's fixed scratch: cellGcmInit's context and the net errno cell (ppu_sysprx.cpp gcm_guest_alloc,
     * 0x0F800000 up; hw03's fault), save data's callback structs (0x0F900000, rehost_main.c sets the region; its
     * default 0x024E0000 is inside xsdk's heap) and game data's (cellGame.c, 0x0F920000). */
    { RH_SCRATCH_BASE, 0x00300000u, 0x00300000u },
    { 0x0FB00000u, 0x00500000u, 0x00500000u },   /* the main thread's stack (rehost_main.c) */
    { 0x10000000u, 0x0D800000u, 0 },             /* user memory (sys_memory_allocate) */
    { 0x1D800000u, 0x02000000u, 0 },             /* guest thread stacks */
    { 0x1F800000u, 0x00800000u, 0x00100000u },   /* labels, control register, offset tables (HLE inject) */
    /* RSX local memory, the 249 MB cellGcmSys reports: reserved whole, committed in the spans below. */
    { RSX_LOCAL, 0x0F900000u, 0 },
};
enum { N_RANGES = sizeof k_ranges / sizeof k_ranges[0] };
static NTSTATUS s_status[N_RANGES];

/* RSX local memory the game writes from PPU code must be committed before it does (no fault handler). On PC the
 * title screen had touched 71 MB in these spans (pc/main.cpp [memstat] VRAM lines, 2026-11-18): +0 .. +0x05570000
 * in pieces and +0x0D900000 .. +0x0D940000. The low span is committed with a 22 MB margin for levels. */
static const struct { uint32_t addr, size; } k_rsx_spans[] = {
    { RSX_LOCAL, 0x06C00000u },                  /* +0 .. +108 MB */
    { RSX_LOCAL + 0x0D800000u, 0x00200000u },    /* +0x0D800000 .. +0x0DA00000 */
};
static NTSTATUS s_rsx_status[2];

/* forever360 (hw53): the EBOOT's data and the game's heap (user memory) in 64 KB pages (MEM_LARGE_PAGES): a miss there
 * cost 316 ns in 4 KB pages and 200 in 64 KB ([bench], xsdk-machine-costs), and isaac360 took 2-7% off its CPU so. A
 * page's size is its reservation's, so these ranges are reserved so and every commit in them is of whole 64 KB pages
 * (commit_chunk's demand chunk already is; rh_commit rounds out; rh_decommit_lazy rounds in). A self-test first, on
 * memory of its own; failing it, or a range's large reservation, leaves 4 KB pages as before. RSX local memory stays in
 * 4 KB pages: write tracking protects it a page at a time. */
static void rh_pager_init(void);
static void rh_gpu_pool_init(void);
static int s_large_test = -1;           /* -1 not run, 0 failed, 1 passed */
static uint8_t s_large[N_RANGES];
static int rh_large_wanted(uint32_t addr) { return addr == 0x00070000u || addr == 0x10000000u; }
static int rh_large_at(uint32_t a)
{
    for (unsigned i = 0; i < N_RANGES; i++)
        if (s_large[i] && a - k_ranges[i].addr < k_ranges[i].size) return 1;
    return 0;
}
static void rh_large_selftest(void)
{
    void* b = NULL;
    uint32_t sz = 0x20000u;
    s_large_test = 0;
    if (!NT_SUCCESS(NtAllocateVirtualMemory(&b, &sz, MEM_RESERVE | MEM_LARGE_PAGES, PAGE_READWRITE, 0)) || !b) return;
    void* c = b;
    uint32_t cs = 0x10000u;
    if (NT_SUCCESS(NtAllocateVirtualMemory(&c, &cs, MEM_COMMIT | MEM_LARGE_PAGES, PAGE_READWRITE, 0))) {
        volatile uint32_t* const w = (volatile uint32_t*)b;
        w[0] = 0x6400F360u;
        w[0x3FFF] = 0x12345678u;
        s_large_test = w[0] == 0x6400F360u && w[0x3FFF] == 0x12345678u;
    }
    void* f = b;
    uint32_t fs = 0;
    (void)NtFreeVirtualMemory(&f, &fs, MEM_RELEASE, 0);
}

void xsdk_title_preheap(void);
void xsdk_title_preheap(void)
{
    rh_large_selftest();
    for (unsigned i = 0; i < N_RANGES; i++) {
        void* base = (void*)(uintptr_t)k_ranges[i].addr;
        uint32_t size = k_ranges[i].size;
        s_large[i] = 0;
        if (s_large_test == 1 && rh_large_wanted(k_ranges[i].addr)) {
            s_status[i] = NtAllocateVirtualMemory(&base, &size, MEM_RESERVE | MEM_LARGE_PAGES, PAGE_READWRITE, 0);
            if (NT_SUCCESS(s_status[i])) s_large[i] = 1;
            base = (void*)(uintptr_t)k_ranges[i].addr;
            size = k_ranges[i].size;
        }
        if (!s_large[i]) s_status[i] = NtAllocateVirtualMemory(&base, &size, MEM_RESERVE, PAGE_READWRITE, 0);
        if (NT_SUCCESS(s_status[i]) && k_ranges[i].commit) {
            base = (void*)(uintptr_t)k_ranges[i].addr;
            size = k_ranges[i].commit;
            s_status[i] = NtAllocateVirtualMemory(&base, &size, MEM_COMMIT | (s_large[i] ? MEM_LARGE_PAGES : 0u),
                                                  PAGE_READWRITE, 0);
        }
    }
    /* The RSX spans are committed by rh_memory_init, after the fault handler is up, and only if pages can't come on
     * first touch there. */
}

/* ---- memory on first touch (hw10 sweep, 2026-11-21) ------------------------------------------------------------
 * The title had ~43 MB free before drawing anything: the game's 186 MB heap (sys_memory_allocate) and 110 MB of RSX
 * spans were committed whole, while the test host saw ~87 MB of main memory ever written. Once the fault handler
 * commits a page where code first touches it (demand_commit, below), those can stay reserved. That path never fired
 * on hardware before, so rh_memory_init checks it first on a page of its own and falls back to committing as
 * before. Stacks are never left to it (a fault on the faulting thread's own stack can't be handled), nor buffers the
 * kernel reads or writes (cellFs, sys_fs and save data commit theirs). */
static int s_lazy;
static volatile uint32_t s_lazy_bytes;   /* reserved, left to first touch */
int rh_commit(uint32_t addr, uint32_t size);   /* below */

enum { RH_SELFTEST_PAGE = 0x1D7F0000u };   /* the top 64 KB of the user range, past the 213 MB the game is offered */

void rh_memory_init(void)
{
    volatile uint32_t* probe = (volatile uint32_t*)(uintptr_t)RH_SELFTEST_PAGE;
    const uint32_t before = g_f360_demand_commits;
    probe[0] = 0xF360F360u;                       /* faults; the handler commits the 64 KB and the store runs again */
    probe[0x3FFF] = probe[0] ^ 0x0F0F0F0Fu;
    /* hw11: this compared against 0xFF6FFF6F, a wrong XOR: F360F360 ^ 0F0F0F0F is FC6FFC6F. The handler had committed
     * the page and both stores had landed (1 demand commit), but the test failed, so the game's 186 MB heap and the
     * 110 MB of RSX spans were committed whole and the tutorial ran out of memory (textures and sbrk failed). */
    const uint32_t got0 = probe[0], got1 = probe[0x3FFF];
    const int ok = got0 == 0xF360F360u && got1 == 0xFC6FFC6Fu && g_f360_demand_commits == before + 1;
    {   void* base = (void*)(uintptr_t)RH_SELFTEST_PAGE;
        uint32_t size = 0x10000u;
        (void)NtFreeVirtualMemory(&base, &size, MEM_DECOMMIT, 0); }
    s_lazy = ok;
    for (unsigned i = 0; i < 2; i++) {
        if (s_lazy) { s_rsx_status[i] = 0; s_lazy_bytes += k_rsx_spans[i].size; continue; }
        void* base = (void*)(uintptr_t)k_rsx_spans[i].addr;
        uint32_t size = k_rsx_spans[i].size;
        s_rsx_status[i] = NtAllocateVirtualMemory(&base, &size, MEM_COMMIT, PAGE_READWRITE, 0);
    }
    xsdk_log_write("[rehost] guest memory in 64 KB pages (hw53): self-test %s; the EBOOT's data %s, the game's heap %s",
                   s_large_test == 1 ? "passed" : "FAILED", rh_large_at(0x00070000u) ? "yes" : "no",
                   rh_large_at(0x10000000u) ? "yes" : "no");
    xsdk_log_write("[rehost] memory on first touch: self-test %s (%u demand commit, read %08X %08X) -> %s",
                   ok ? "passed" : "FAILED", (unsigned)(g_f360_demand_commits - before), (unsigned)got0, (unsigned)got1,
                   s_lazy ? "the game's heap and the RSX spans take pages as they're touched"
                          : "everything committed up front, as before");
    rh_pager_init();
    rh_gpu_pool_init();
}

/* ---- journey360 (2026-12-29): the pager's operations (rehost/j360_pager.c) ------------------------------------------
 * A block's bytes have to be copied out, or put back, with no other thread able to touch it meanwhile, and the kernel
 * gives one mapping of a page, open to every thread or to none. So the copy is made with the other five hardware
 * threads held: one waiter on each, at the highest priority a title's thread has, woken by its event and spinning until
 * the copy (~40 us for 64 KB) is done. Whatever ran there is preempted, at whatever it was doing, and goes on after.
 * A waiter lets go by itself after 50 ms: a kernel call made with the others held can't then wait for ever on a lock
 * one of them has. A copy out during which that happened is thrown away; one back in is counted (`late`). */
enum { WORLD_WAIT = 4 * 49875, WORLD_HOLD = 50 * 49875 };   /* timebase ticks: 4 ms for them to come, 50 ms held */
static HANDLE s_world_ev[6];
static volatile uint32_t s_world_here[6], s_world_hold, s_world_broken;
static uint32_t s_world_seq;
static volatile int s_world_lock;
static int s_world_prev, s_world_raise = 1;
/* The others can't be held (rh_pager_init's trial, or no threads or events for it): copies are made all the same, with this
 * thread raised. Another thread would have to touch, in those ~50 us, a block nothing had touched for seconds (or one two
 * threads want back at once) for that to do harm; without packing the title is certain to run out of memory. */
static int s_world_unheld;
/* Every kernel memory call this title makes (the pager's, the C heap's big blocks, graphics memory) is made holding this,
 * and a stop takes it first: so no thread is held inside one of those calls, and the calls made during the stop can't
 * have to wait for it. (botw360's pager, run on the console 2026-12-18, let its threads finish their kernel calls by
 * suspending them instead; two of its stops hung for a second.) Never taken while holding a block's bytes open. */
static volatile int s_mm_lock;
static void mm_enter(void) { unsigned n = 0; while (__atomic_exchange_n(&s_mm_lock, 1, __ATOMIC_ACQUIRE)) if (++n > 100) { (void)xsdk_thread_sleep(1); n = 0; } }
static void mm_leave(void) { __atomic_store_n(&s_mm_lock, 0, __ATOMIC_RELEASE); }
static uint32_t s_world_t0, s_world_n, s_world_max, s_world_miss, s_world_late;
static uint64_t s_world_all;
static uint32_t world_waiter(void* c)
{
    const uint32_t me = (uint32_t)(uintptr_t)c;
    (void)xsdk_thread_set_priority(XSDK_CURRENT_THREAD, 16, NULL);
    for (;;) {
        if (!NT_SUCCESS(NtWaitForSingleObjectEx(s_world_ev[me], USER_MODE, 0, NULL))) { (void)xsdk_thread_sleep(100); continue; }
        const uint32_t q = __atomic_load_n(&s_world_hold, __ATOMIC_ACQUIRE);
        if (!q) continue;
        __asm__ volatile("sync" ::: "memory");
        __atomic_store_n(&s_world_here[me], q, __ATOMIC_RELEASE);
        const uint32_t t0 = rh_tb();
        while (__atomic_load_n(&s_world_hold, __ATOMIC_ACQUIRE) == q)
            if (rh_tb() - t0 > WORLD_HOLD) { s_world_broken = q; break; }
    }
    return 0;
}
static int world_start(void)
{
    for (uint32_t i = 0; i < 6; i++) {
        HANDLE h = 0;
        if (!NT_SUCCESS(NtCreateEvent(&s_world_ev[i], NULL, 1, 0))) return -1;   /* 1: one waiter let through a set */
        if (!NT_SUCCESS(xsdk_thread_create_on(&h, 16u << 10, world_waiter, (void*)(uintptr_t)i, i))) return -1;
        (void)NtClose(h);
    }
    return 0;
}
static int world_stop(void)
{
    unsigned n = 0;
    while (__atomic_exchange_n(&s_world_lock, 1, __ATOMIC_ACQUIRE)) if (++n > 100) { (void)xsdk_thread_sleep(1); n = 0; }
    mm_enter();
    int32_t prev = 0;
    if (s_world_raise) (void)xsdk_thread_set_priority(XSDK_CURRENT_THREAD, 16, &prev);
    s_world_prev = prev;
    const uint32_t me = xsdk_thread_hardware_thread();
    if (!++s_world_seq) s_world_seq = 1;
    const uint32_t q = s_world_seq;
    s_world_t0 = rh_tb();
    if (s_world_unheld) return 0;
    __atomic_store_n(&s_world_hold, q, __ATOMIC_SEQ_CST);
    for (uint32_t i = 0; i < 6; i++) if (i != me) (void)NtSetEvent(s_world_ev[i], NULL);
    for (;;) {
        unsigned here = 0;
        for (uint32_t i = 0; i < 6; i++) here += i != me && __atomic_load_n(&s_world_here[i], __ATOMIC_ACQUIRE) == q;
        if (here == 5) { __asm__ volatile("sync" ::: "memory"); return 0; }
        if (rh_tb() - s_world_t0 > WORLD_WAIT) { s_world_miss++; return -1; }
    }
}
/* 0 when the others were held to the end. Called whatever world_stop said. */
static int world_go(void)
{
    __asm__ volatile("sync" ::: "memory");
    const int broken = s_world_broken == s_world_seq;
    __atomic_store_n(&s_world_hold, 0, __ATOMIC_SEQ_CST);
    const uint32_t t = rh_tb() - s_world_t0;
    s_world_n++;
    s_world_all += t;
    if (t > s_world_max) s_world_max = t;
    const int prev = s_world_prev;
    mm_leave();
    __atomic_store_n(&s_world_lock, 0, __ATOMIC_RELEASE);
    if (s_world_raise) (void)xsdk_thread_set_priority(XSDK_CURRENT_THREAD, prev, NULL);
    return broken ? -1 : 0;
}

static int pgr_commit(uint32_t ea)
{
    void* base = (void*)(uintptr_t)ea;
    uint32_t size = 0x10000u;
    return NT_SUCCESS(NtAllocateVirtualMemory(&base, &size, MEM_COMMIT | (rh_large_at(ea) ? MEM_LARGE_PAGES : 0u),
                                              PAGE_READWRITE, 0)) ? 0 : -1;
}
static int pgr_prot(uint32_t ea, uint32_t bytes, int noaccess)
{
    if (rh_large_at(ea) && bytes != 0x10000u) return -1;
    void* base = (void*)(uintptr_t)ea;
    uint32_t size = bytes, old = 0;
    return NT_SUCCESS(NtProtectVirtualMemory(&base, &size, noaccess ? PAGE_NOACCESS : PAGE_READWRITE, &old, 0)) ? 0 : -1;
}
static int pgr_runs(uint32_t ea, uint32_t pages, int noaccess)   /* each run of set pages */
{
    int r = 0;
    for (uint32_t p = 0; p < 16; ) {
        if (!((pages >> p) & 1)) { p++; continue; }
        uint32_t q = p;
        while (q < 16 && ((pages >> q) & 1)) q++;
        r |= pgr_prot(ea + (p << 12), (q - p) << 12, noaccess);
        p = q;
    }
    return r;
}
int pgr_op_commit(uint32_t ea) { mm_enter(); const int r = pgr_commit(ea); mm_leave(); return r; }
int pgr_op_protect(uint32_t ea, uint32_t bytes, int noaccess) { mm_enter(); const int r = pgr_prot(ea, bytes, noaccess); mm_leave(); return r; }
int pgr_op_close(uint32_t ea) { return pgr_op_protect(ea, 0x10000u, 1); }
int pgr_op_open(uint32_t ea, uint32_t closed) { mm_enter(); const int r = pgr_runs(ea, ~closed & 0xFFFFu, 0); mm_leave(); return r; }
int pgr_op_take(uint32_t ea, void* to)
{
    int r = world_stop();
    if (r == 0 && (r = pgr_prot(ea, 0x10000u, 0)) == 0) {
        memcpy(to, (const void*)(uintptr_t)ea, 0x10000u);
        r = pgr_prot(ea, 0x10000u, 1);
    }
    return world_go() | r;
}
int pgr_op_drop(uint32_t ea)
{
    void* base = (void*)(uintptr_t)ea;
    uint32_t size = 0x10000u;
    mm_enter();
    const int r = NT_SUCCESS(NtFreeVirtualMemory(&base, &size, MEM_DECOMMIT, 0)) ? 0 : -1;
    mm_leave();
    return r;
}
int pgr_op_fill(uint32_t ea, const void* from, uint32_t closed)
{
    if (!from && !closed) return pgr_op_commit(ea);
    int held = world_stop();
    for (unsigned k = 0; held != 0 && k < 100; k++) { (void)world_go(); (void)xsdk_thread_sleep(1); held = world_stop(); }
    const int r = pgr_commit(ea);
    if (r == 0) {
        if (from) memcpy((void*)(uintptr_t)ea, from, 0x10000u);
        if (closed) (void)pgr_runs(ea, closed, 1);
    }
    if ((world_go() != 0 || held != 0) && r == 0) s_world_late++;
    return r;
}
static uint32_t s_pgr_store;
uint8_t* pgr_op_store(uint32_t bytes)
{
    void* base = NULL;
    uint32_t size = bytes;
    const NTSTATUS st = NtAllocateVirtualMemory(&base, &size, MEM_RESERVE | MEM_LARGE_PAGES, PAGE_READWRITE, 0);
    xsdk_log_write("[pager] %u MB of address space for packed blocks: 0x%08X at %p", (unsigned)(bytes >> 20), (unsigned)st, base);
    if (!NT_SUCCESS(st)) return NULL;
    s_pgr_store = (uint32_t)(uintptr_t)base;
    return (uint8_t*)base;
}
int pgr_op_store_commit(uint32_t off, int on)
{
    void* base = (void*)(uintptr_t)(s_pgr_store + off);
    uint32_t size = 0x10000u;
    mm_enter();
    const int r = NT_SUCCESS(on ? NtAllocateVirtualMemory(&base, &size, MEM_COMMIT | MEM_LARGE_PAGES, PAGE_READWRITE, 0)
                                : NtFreeVirtualMemory(&base, &size, MEM_DECOMMIT, 0)) ? 0 : -1;
    mm_leave();
    return r;
}
uint32_t pgr_op_free_mb(void)
{
    MM_QUERY_STATISTICS_RESULT mm = { .size = sizeof mm };
    mm_enter();
    const NTSTATUS st = MmQueryStatistics(&mm);
    mm_leave();
    if (!NT_SUCCESS(st)) return ~0u;
    /* J360_PAGER_LESS_MB: as if that much less were free (Xenia has far more than a console by the title) */
    static int less = -1;
    if (less < 0) { const char* e = getenv("J360_PAGER_LESS_MB"); less = e && *e ? atoi(e) : 0; if (less < 0) less = 0; }
    const uint32_t mb = mm.title.available_pages / 256u;
    return mb > (uint32_t)less ? mb - (uint32_t)less : 0;
}
uint32_t pgr_op_ms(void)
{
    uint32_t hi, lo, again;
    do __asm__ volatile("mftbu %0\n\tmftb %1\n\tmftbu %2" : "=r"(hi), "=r"(lo), "=r"(again)); while (hi != again);
    return (uint32_t)(((uint64_t)hi << 32 | lo) / 49875u);
}
void pgr_op_sleep(unsigned ms) { (void)xsdk_thread_sleep(ms); }
void pgr_op_log(const char* line) { xsdk_log_write("%s", line); }
void pgr_op_thread(void)
{
    (void)xsdk_thread_move(5);
    (void)xsdk_thread_set_priority(XSDK_CURRENT_THREAD, 4, NULL);
}
unsigned pgr_op_stats(char* to, unsigned bytes)
{
    const uint32_t n = s_world_n ? s_world_n : 1;
    return (unsigned)snprintf(to, bytes, "; held %u times, %.0f us each, %.0f at most, %u missed, %u late",
                              (unsigned)s_world_n, (double)(s_world_all / n) / 49.875, (double)s_world_max / 49.875,
                              (unsigned)s_world_miss, (unsigned)s_world_late);
}
/* f360_watch.c's line: the pager, and whether a stop or a kernel memory call is under way (no lock taken, no kernel call) */
void rh_pager_watch(char* to, unsigned bytes);
void rh_pager_watch(char* to, unsigned bytes)
{
    const unsigned n = j360_pager_watch(to, bytes);
    snprintf(to + n, bytes - n, "; stops %u hold %u (here %u %u %u %u %u %u) missed %u late %u, locks %d %d", (unsigned)s_world_seq,
             (unsigned)s_world_hold, (unsigned)s_world_here[0], (unsigned)s_world_here[1], (unsigned)s_world_here[2],
             (unsigned)s_world_here[3], (unsigned)s_world_here[4], (unsigned)s_world_here[5], (unsigned)s_world_miss,
             (unsigned)s_world_late, s_world_lock, s_mm_lock);
}
/* The managed ranges, once memory on first touch passed; and the whole round trip checked on the game heap's first
 * block, then on one of RSX local memory's (4 KB pages): closed and touched, packed and touched, its bytes compared.
 * Failing leaves the packing off. */
static void rh_pager_init(void)
{
    if (!s_lazy) { xsdk_log_write("[pager] off: memory on first touch isn't there"); return; }
    j360_pager_range(0x00070000u, 0x01000000u, 1);
    j360_pager_range(0x10000000u, RH_SELFTEST_PAGE, 0);
    j360_pager_range(RSX_LOCAL, RSX_LOCAL + 0x0F900000u, 0);
    const char* const e = getenv("J360_PAGER");
    if (e && *e == '0') { (void)j360_pager_start(); return; }
    if (world_start() != 0) { s_world_unheld = 1; xsdk_log_write("[pager] the waiting threads or their events failed"); }
    (void)xsdk_thread_sleep(5);
    {   /* a stop raises its thread's priority and puts back what the kernel said it was: that must read back the same */
        int32_t was = 99, back = 99, again = 99;
        (void)xsdk_thread_set_priority(XSDK_CURRENT_THREAD, 16, &was);
        (void)xsdk_thread_set_priority(XSDK_CURRENT_THREAD, was, NULL);
        (void)xsdk_thread_set_priority(XSDK_CURRENT_THREAD, 16, &back);
        (void)xsdk_thread_set_priority(XSDK_CURRENT_THREAD, back, &again);
        s_world_raise = was == back && was >= -16 && was < 16;
        if (!s_world_raise) (void)xsdk_thread_set_priority(XSDK_CURRENT_THREAD, 0, NULL);
        unsigned held = 0;   /* a stop that missed is only made again: half of them right in one round is enough */
        for (unsigned round = 0; round < 6 && held < 90; round++) {
            if (round) (void)xsdk_thread_sleep(50);
            unsigned h = 0;
            for (unsigned k = 0; k < 50; k++) { h += world_stop() == 0; h += world_go() == 0; }
            if (h > held) held = h;
        }
        char s[160];
        (void)pgr_op_stats(s, sizeof s);
        xsdk_log_write("[pager] this thread's priority %d, then %d (raised it read %d): %s; 50 stops: %u of 100 steps right at best%s",
                       (int)was, (int)back, (int)again, s_world_raise ? "raised for a stop" : "NOT raised for a stop", held, s);
        if (held < 75) s_world_unheld = 1;   /* a stop missed still counts one step of its two */
        if (s_world_unheld) xsdk_log_write("[pager] the other hardware threads can't be held: copies made without"); }
    if (j360_pager_store() != 0) return;
    static const uint32_t at[2] = { 0x10000000u, RSX_LOCAL };
    int ok = 1;
    for (unsigned k = 0; k < 2; k++) {
        volatile uint32_t* const w = (volatile uint32_t*)(uintptr_t)at[k];
        for (uint32_t i = 0; i < 0x4000u; i++) w[i] = i * 2654435761u >> (i & 1 ? 24 : 12);
        const int r = j360_pager_check(at[k]);
        uint32_t bad = 0;
        for (uint32_t i = 0; i < 0x4000u; i++) bad += w[i] != i * 2654435761u >> (i & 1 ? 24 : 12);
        char s[160];
        (void)pgr_op_stats(s, sizeof s);
        xsdk_log_write("[pager] self-test, a block at 0x%08X closed, packed and back: %s (%d, %u words wrong)%s",
                       (unsigned)at[k], r == 0 && !bad ? "passed" : "FAILED", r, (unsigned)bad, s);
        ok &= r == 0 && !bad;
        j360_pager_free(at[k], 0x10000u);   /* zero again for the game */
    }
    if (ok) (void)j360_pager_start(); else xsdk_log_write("[pager] off: its self-test failed");
}

/* vm.h vm_commit_lazy: 1 when the range is left to first touch (its pages come zero), else commits it (0, or -1). */
int rh_commit_lazy(uint32_t addr, uint32_t size)
{
    if (s_lazy && size >= 0x100000u && addr >= 0x10000000u && addr + size <= RH_SELFTEST_PAGE) {
        __atomic_fetch_add(&s_lazy_bytes, size, __ATOMIC_RELAXED);
        return 1;
    }
    return rh_commit(addr, size);
}

/* vm.h vm_decommit_lazy: a freed lazy range's pages go back; the next touch brings zero pages again. */
void rh_decommit_lazy(uint32_t addr, uint32_t size)
{
    {   extern void rsx_wt_forget(uint32_t ea, uint32_t bytes);   /* hw42 */
        rsx_wt_forget(addr, size); }
    if (size && j360_pager_managed(addr) && j360_pager_managed(addr + size - 1u)) { j360_pager_free(addr, size); return; }
    if (!s_lazy || addr < 0x10000000u || addr + size > RH_SELFTEST_PAGE) return;
    void* base = (void*)(uintptr_t)addr;
    uint32_t bytes = size;
    if (rh_large_at(addr)) {   /* hw53: whole 64 KB pages inside the range only */
        const uint32_t lo = (addr + 0xFFFFu) & ~0xFFFFu, hi = (addr + size) & ~0xFFFFu;
        if (hi <= lo) return;
        base = (void*)(uintptr_t)lo;
        bytes = hi - lo;
    }
    (void)NtFreeVirtualMemory(&base, &bytes, MEM_DECOMMIT, 0);
}

uint32_t rh_lazy_reserved_mb(void) { return s_lazy ? s_lazy_bytes >> 20 : 0; }

/* xsdk patch 0006 (src/file.c read_at/write_at): every file read's and write's buffer, just before NtReadFile or
 * NtWriteFile takes it. The kernel's own access to a page that is reserved and not committed fails the call instead of
 * faulting into demand_commit, so a buffer in guest memory is touched here first, a byte a page: each first touch
 * commits its page as a read by the game would. The last sweep had cellFs and sys_fs commit their buffers, but with
 * memory on first touch (that sweep) any read into a page the game never wrote went to the kernel uncommitted:
 * cellSail's movie headers (fread into guest memory), save data, fonts, game data, the image decoders, all through
 * newlib's fread. A read only: writing the byte back could undo another thread's store. Committed pages cost a load. */
void xsdk_file_buffer_hook(const void* buffer, size_t length_bytes);
void xsdk_file_buffer_hook(const void* buffer, size_t length_bytes)
{
    const uint32_t lo = 0x00070000u, hi = 0x2FFF0000u;
    const uint32_t heap_lo = 0x01000000u, heap_hi = heap_lo + xsdk_heap_reserve_limit;   /* committed, never lazy */
    const uint64_t start = (uint64_t)(uintptr_t)buffer, end_full = start + length_bytes;
    if (!length_bytes || start >= hi || end_full <= lo) return;
    const uint32_t a = start < lo ? lo : (uint32_t)start;
    const uint32_t end = end_full > hi ? hi : (uint32_t)end_full;
    /* hw43: pages the draw engine's write tracking made read-only, writable first: the kernel's write into one fails the
     * read rather than faulting (as into a reserved page). sys_fs and cellFs commit theirs (vm_commit does this too);
     * the movie headers, save data, fonts and image decoders read through newlib straight into guest memory. */
    j360_pager_pin(a, end - a);   /* journey360: not closed or packed from here on, while the kernel has it */
    {   extern void rsx_wt_unprotect_range(uint32_t ea, uint32_t bytes);
        rsx_wt_unprotect_range(a, end - a); }
    for (uint32_t p = a & ~0xFFFu; p < end; p += 0x1000u) {
        if (p >= heap_lo && p < heap_hi) { p = heap_hi - 0x1000u; continue; }
        static volatile uint8_t seen;
        seen = *(volatile const uint8_t*)(uintptr_t)p;   /* used: Xenia drops a load nothing uses */
    }
}

/* The ranges are claimed before main; this reports them (and fails if one was refused). */
int rh_map_fixed(uint32_t addr, uint32_t size)
{
    for (unsigned i = 0; i < N_RANGES; i++)
        if (k_ranges[i].addr == addr) {
            xsdk_log_write("[rehost] range 0x%08X +0x%08X (0x%X committed): status 0x%08X", addr, k_ranges[i].size,
                           k_ranges[i].commit, (unsigned)s_status[i]);
            return NT_SUCCESS(s_status[i]) ? 0 : -1;
        }
    (void)size;
    return -1;
}

void rh_report_ranges(void)
{
    for (unsigned i = 0; i < N_RANGES; i++) (void)rh_map_fixed(k_ranges[i].addr, k_ranges[i].size);
    for (unsigned i = 0; i < 2; i++)
        xsdk_log_write("[rehost] RSX span 0x%08X +0x%08X committed: status 0x%08X", k_rsx_spans[i].addr,
                       k_rsx_spans[i].size, (unsigned)s_rsx_status[i]);
}

/* journey360 (sixth console boot, 2026-12-18): the guest memory committed in each range (NtQueryVirtualMemory over
 * its regions), in MB, with the time's [mem] lines. The sixth boot ran out at the title with "virtual" at 322 MB, of
 * which newlib's heap held ~21: this says which guest ranges hold the rest (file reads and the runtime commit pages
 * explicitly as well as the demand commits). At most 8192 regions a report. */
void rh_guest_commit_report(void)
{
    static const char* const name[N_RANGES] = { "eboot", "hle", "spu-ls", "spu-seg", "tls", "scratch", "main-stack",
                                                "user", "stacks", "labels", "rsx" };
    char line[400];
    size_t n = 0;
    uint64_t all = 0;
    unsigned queries = 0;
    for (unsigned i = 0; i < N_RANGES && n < sizeof line; i++) {
        const uint32_t lo = k_ranges[i].addr, hi = lo + k_ranges[i].size;
        uint64_t got = 0;
        for (uint32_t a = lo; a < hi && queries < 8192u; queries++) {
            MEMORY_BASIC_INFORMATION mbi;
            mm_enter();
            const NTSTATUS sq = NtQueryVirtualMemory(a, &mbi, 0);
            mm_leave();
            if (!NT_SUCCESS(sq) || !mbi.region_size) break;
            const uint32_t end = mbi.base_address + mbi.region_size;
            if (end <= a) break;
            if (mbi.state == MEM_COMMIT) got += (uint64_t)((end < hi ? end : hi) - a);
            a = end;
        }
        all += got;
        n += (size_t)snprintf(line + n, sizeof line - n, " %s %.1f", i < sizeof name / sizeof name[0] ? name[i] : "?",
                              (double)got / 1048576.0);
    }
    xsdk_log_write("[mem] guest committed MB:%s (all %.1f, %u queries)", line, (double)all / 1048576.0, queries);
}

/* vm_commit (vm.h): commit pages in a reserved range; recommitting is harmless. */
/* hw42: the draw engine's write tracking (rsx_draw_engine.c): pages made read-only and back; its fault comes to
 * rh_fault_handler. */
/* hw47: s_wt_na, write tracking by inaccessible pages (f360_wt_init): "read-only" is PAGE_NOACCESS, and the fault handler
 * takes reads of a tracked page as well as writes */
static volatile int s_wt_na;
int f360_wt_noaccess(void) { return s_wt_na; }
int f360_wt_protect(uint32_t ea, uint32_t bytes, int readonly)
{
    if (s_wt_na && j360_pager_managed(ea)) return j360_pager_protect(ea, bytes, readonly);   /* journey360 */
    void* base = (void*)(uintptr_t)ea;
    uint32_t size = bytes, old = 0;
    const NTSTATUS st = NtProtectVirtualMemory(&base, &size,
                                               readonly ? (s_wt_na ? PAGE_NOACCESS : PAGE_READONLY) : PAGE_READWRITE,
                                               &old, 0);
    return NT_SUCCESS(st) ? 0 : -1;
}
/* journey360 (sixth console boot): a texture's pages given back once uploaded (rsx_draw_engine.c eng_tex_release),
 * and a zero page committed in one's place when it is touched again. RSX local memory is reserved in 4 KB pages
 * (k_ranges); a 64 KB page is never given back. */
static int s_rel_ok;   /* journey360: wt_release_test passed (f360_wt_init, inaccessible-page tracking only) */
int f360_wt_release(uint32_t ea, uint32_t bytes)
{
    if (!s_rel_ok || rh_large_at(ea) || (ea & 0xFFFu) || (bytes & 0xFFFu) || !bytes) return -1;
    void* base = (void*)(uintptr_t)ea;
    uint32_t size = bytes;
    return NT_SUCCESS(NtFreeVirtualMemory(&base, &size, MEM_DECOMMIT, 0)) ? 0 : -1;
}
int f360_wt_recommit(uint32_t ea)
{
    void* base = (void*)(uintptr_t)(ea & ~0xFFFu);
    uint32_t size = 0x1000u;
    return NT_SUCCESS(NtAllocateVirtualMemory(&base, &size, MEM_COMMIT, PAGE_READWRITE, 0)) ? 0 : -1;
}
/* hw43: the whole console path checked once before the draw engine relies on it (hw42 had it run first on the game's
 * own pages): a page of its own made read-only, written by title code, the fault taken by rh_fault_handler (made
 * writable again, the store run again), the value read back. Timed in timebase ticks (49.875 MHz): one protect call,
 * one fault's round trip. Any step failing leaves write tracking off (each texture checked as before hw42).
 * hw44: hw43f's console said the protect call succeeded (8.4 us) and the write after it took 0.6 us with no fault. The
 * test now runs as variants, each on memory of its own, each logged before it runs and with what it found: the
 * protection read back (NtQueryVirtualMemory, MmQueryAddressProtect), a page never touched before the protect (no
 * translation of it cached), a 1 ms sleep between protect and write, the write made by a thread on another core, and a
 * 64 KB page. Write tracking stays on the first variant's answer (the one the engine's use is like). A store that
 * keeps faulting after its page was made writable again is stepped over (rh_fault_handler), so no variant can loop. */
static volatile uint32_t s_wt_test_page, s_wt_test_bytes, s_wt_test_faults, s_wt_test_skips;
static volatile uint32_t s_wt_test_release;   /* journey360: wt_release_test's faults commit the page again */
typedef struct { volatile uint32_t* w; uint32_t value; uint32_t t0, t1; } wt_writer;
static uint32_t wt_writer_entry(void* c)
{
    wt_writer* t = (wt_writer*)c;
    t->t0 = rh_tb();
    t->w[1] = t->value;
    t->t1 = rh_tb();
    return 0;
}
enum { WTV_TOUCHED = 1, WTV_SLEEP = 2, WTV_OTHER_CORE = 4, WTV_LARGE = 8, WTV_NOACCESS = 16 };
static int wt_variant(const char* name, unsigned how)
{
    void* base = NULL;
    const uint32_t bytes = (how & WTV_LARGE) ? 0x10000u : 0x1000u;
    uint32_t size = bytes;
    const NTSTATUS sa = NtAllocateVirtualMemory(&base, &size, MEM_RESERVE | MEM_COMMIT |
                                                ((how & WTV_LARGE) ? MEM_LARGE_PAGES : 0u), PAGE_READWRITE, 0);
    if (!NT_SUCCESS(sa) || !base) {
        xsdk_log_write("[wt] self-test, %s: no memory to test on (0x%08X)", name, (unsigned)sa);
        return 0;
    }
    volatile uint32_t* const w = (volatile uint32_t*)base;
    const uint32_t ea = (uint32_t)(uintptr_t)base;
    if (how & WTV_TOUCHED) { w[0] = 0xF360F360u; w[1] = 0; }
    xsdk_log_write("[wt] self-test, %s: at 0x%08X, %u KB; next its protect and a write", name, (unsigned)ea,
                   (unsigned)(bytes >> 10));
    const uint32_t t0 = rh_tb();
    int prot;
    if (how & WTV_NOACCESS) {   /* hw45: no access at all, not read-only */
        void* pb = base;
        uint32_t ps = bytes, old = 0;
        prot = NT_SUCCESS(NtProtectVirtualMemory(&pb, &ps, PAGE_NOACCESS, &old, 0));
    } else {
        prot = f360_wt_protect(ea, bytes, 1) == 0;
    }
    const uint32_t t1 = rh_tb();
    MEMORY_BASIC_INFORMATION mbi;
    memset(&mbi, 0, sizeof mbi);
    const NTSTATUS sq = NtQueryVirtualMemory(ea, &mbi, 0);
    const uint32_t mm = MmQueryAddressProtect(ea);
    if (how & WTV_SLEEP) (void)xsdk_thread_sleep(1);
    s_wt_test_faults = 0;   /* this variant's own (rh_fault_handler) */
    s_wt_test_skips = 0;
    uint32_t t2 = 0, t3 = 0, on = 0;
    int wrote = 0;
    if (prot) {
        s_wt_test_bytes = bytes;
        s_wt_test_page = ea;
        __asm__ volatile("sync" ::: "memory");
        if (how & WTV_OTHER_CORE) {
            wt_writer t = { w, 0x43434343u, 0, 0 };
            on = (xsdk_thread_hardware_thread() + 2u) % 6u;
            HANDLE h = 0;
            if (NT_SUCCESS(xsdk_thread_create_on(&h, 16u << 10, wt_writer_entry, &t, on)) && h) {
                const int64_t timeout = -10000000;   /* 1 s, in 100 ns units */
                wrote = NtWaitForSingleObjectEx(h, 0, 0, &timeout) == STATUS_WAIT_0;
                (void)NtClose(h);
                t2 = t.t0; t3 = t.t1;
            }
        } else {
            t2 = rh_tb();
            w[1] = 0x43434343u;   /* faults: rh_fault_handler makes it writable, the store runs again */
            t3 = rh_tb();
            wrote = 1;
        }
        __asm__ volatile("sync" ::: "memory");
        /* hw45: back to read-write before anything reads it (an inaccessible page would fault on the read), the
         * fault handler still taking this region's faults, reads included, until then */
        if (!(how & WTV_OTHER_CORE) || wrote) (void)f360_wt_protect(ea, bytes, 0);
        __asm__ volatile("sync" ::: "memory");
        s_wt_test_page = 0;
    }
    const uint32_t faults = s_wt_test_faults, skips = s_wt_test_skips;
    const int ok = prot && wrote && faults == 1 && !skips && w[1] == 0x43434343u &&
                   (!(how & WTV_TOUCHED) || w[0] == 0xF360F360u);
    xsdk_log_write("[wt] self-test, %s: %s; the protect call %s in %.1f us, read back as 0x%X (query status 0x%08X, "
                   "the kernel's own 0x%X); the write%s in %.1f us, %u faults%s", name, ok ? "passed" : "FAILED",
                   prot ? "succeeded" : "failed", (double)(t1 - t0) / 49.875, (unsigned)mbi.protect, (unsigned)sq,
                   (unsigned)mm, (how & WTV_OTHER_CORE) ? " (on the other core)" : "",
                   (double)(t3 - t2) / 49.875, (unsigned)faults,
                   skips ? ", stepped over after faulting again" : "");
    if (how & WTV_OTHER_CORE) xsdk_log_write("[wt] self-test, %s: the writer ran on hardware thread %u (%s)", name,
                                             (unsigned)on, wrote ? "finished" : "not finished in 1 s");
    (void)f360_wt_protect(ea, bytes, 0);   /* writable again, whatever happened */
    size = 0;
    if (wrote || !(how & WTV_OTHER_CORE)) (void)NtFreeVirtualMemory(&base, &size, MEM_RELEASE, 0);
    return ok;
}
/* journey360 (sixth console boot): the draw engine gives back the guest pages of textures it has uploaded (rsx_draw_engine.c
 * eng_tex_release: decommitted, f360_wt_release) and commits a zero page again when anything touches one (the fault
 * rsx_wt_fault takes, f360_wt_recommit). Checked once on a page of its own before it is used: a read and then a write of
 * a decommitted page, each one fault, the page back as zeros. Failing leaves the release off. */
static int wt_release_test(void)
{
    void* base = NULL;
    uint32_t size = 0x1000u;
    if (!NT_SUCCESS(NtAllocateVirtualMemory(&base, &size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE, 0)) || !base) {
        xsdk_log_write("[wt] self-test, texture pages given back: no memory to test on");
        return 0;
    }
    volatile uint32_t* const w = (volatile uint32_t*)base;
    const uint32_t ea = (uint32_t)(uintptr_t)base;
    w[0] = 0xF360F360u;
    w[1] = 0x11111111u;
    xsdk_log_write("[wt] self-test, texture pages given back: at 0x%08X; next its decommit, a read and a write", (unsigned)ea);
    void* db = base;
    uint32_t ds = 0x1000u;
    const uint32_t t0 = rh_tb();
    const int dec = NT_SUCCESS(NtFreeVirtualMemory(&db, &ds, MEM_DECOMMIT, 0));
    const uint32_t t1 = rh_tb();
    uint32_t r = 0xDEADBEEFu, f_read = 0, f_write = 0, t2 = 0, t3 = 0;
    int dec2 = 0;
    s_wt_test_faults = 0;
    s_wt_test_skips = 0;
    if (dec) {
        s_wt_test_release = 1;
        s_wt_test_bytes = 0x1000u;
        s_wt_test_page = ea;
        __asm__ volatile("sync" ::: "memory");
        t2 = rh_tb();
        r = w[0];   /* faults: rh_fault_handler commits a zero page, the load runs again */
        t3 = rh_tb();
        f_read = s_wt_test_faults;
        db = base;
        ds = 0x1000u;
        dec2 = NT_SUCCESS(NtFreeVirtualMemory(&db, &ds, MEM_DECOMMIT, 0));
        __asm__ volatile("sync" ::: "memory");
        if (dec2) w[1] = 0x43434343u;   /* faults the same way */
        __asm__ volatile("sync" ::: "memory");
        f_write = s_wt_test_faults - f_read;
        s_wt_test_page = 0;
        s_wt_test_release = 0;
        __asm__ volatile("sync" ::: "memory");
    }
    const uint32_t skips = s_wt_test_skips;
    const int ok = dec && dec2 && f_read == 1 && f_write == 1 && !skips && r == 0 && w[0] == 0 && w[1] == 0x43434343u;
    xsdk_log_write("[wt] self-test, texture pages given back: %s; the decommit %s in %.1f us; the read %.1f us, %u "
                   "faults, read 0x%08X; the write %u faults%s", ok ? "passed" : "FAILED", dec ? "succeeded" : "failed",
                   (double)(t1 - t0) / 49.875, (double)(t3 - t2) / 49.875, (unsigned)f_read, (unsigned)r,
                   (unsigned)f_write, skips ? ", stepped over after faulting again" : "");
    size = 0;
    (void)NtFreeVirtualMemory(&base, &size, MEM_RELEASE, 0);
    return ok;
}
int f360_wt_init(uint32_t* lo, uint32_t* hi)
{
    const int ok = wt_variant("as the engine protects (a page written first)", WTV_TOUCHED);
    (void)wt_variant("a page never touched before its protect", 0);
    (void)wt_variant("a 1 ms sleep between the protect and the write", WTV_TOUCHED | WTV_SLEEP);
    (void)wt_variant("the write from another core", WTV_TOUCHED | WTV_OTHER_CORE);
    (void)wt_variant("a 64 KB page", WTV_TOUCHED | WTV_LARGE);
    /* hw45: hw44's console read every read-only page back as 0x1002 and took every write without a fault, in each
     * variant above: a page with no access at all is the one left to try (a fault on any access would track writes
     * at the cost of also catching reads) */
    const int na = wt_variant("a page made inaccessible (PAGE_NOACCESS)", WTV_TOUCHED | WTV_NOACCESS);
    /* hw67: the game's heap (the RSX-mapped main memory with its meshes and index runs) is in 64 KB pages: whether one
     * of those can be made inaccessible decides whether write tracking can cover it (the walk's sampled index checks,
     * the vertex copies into the backend's rings) */
    (void)wt_variant("a 64 KB page made inaccessible (hw67)", WTV_TOUCHED | WTV_LARGE | WTV_NOACCESS);
    /* hw47: hw45's console passed the inaccessible page alone (a fault in 36 us), so tracking takes it when read-only
     * fails: RSX local memory only (textures, vertex arrays, programs; the PS3's Cell reads it very slowly, so the game
     * hardly reads it, and no kernel call takes a buffer from it), each read before it is protected (rsx_draw_engine.c) */
    /* journey360: with the pager on, always this one (Xenia's read-only pages do fault; the pager tracks only closed ones) */
    if (na && (!ok || j360_pager_on())) {
        s_wt_na = 1;
        xsdk_log_write("[wt] self-test: read-only pages %s, inaccessible pages passed -> write tracking on, by "
                       "inaccessible pages, over RSX local memory 0x%08X-0x%08X", ok ? "passed" : "FAILED", (unsigned)RSX_LOCAL,
                       (unsigned)(RSX_LOCAL + 0x0DA00000u));
        *lo = RSX_LOCAL;
        *hi = RSX_LOCAL + 0x0DA00000u;   /* k_rsx_spans' end */
        {   const char* e = getenv("J360_TEX_RELEASE");
            /* journey360 (2026-12-29): the pager packs those pages instead, and gives their bytes back when read */
            s_rel_ok = !(e && e[0] == '0') && !j360_pager_on() && wt_release_test(); }
        return 0;
    }
    xsdk_log_write("[wt] self-test %s -> write tracking %s", ok ? "passed" : "FAILED", ok ? "on" : "off");
    if (!ok) return -1;
    *lo = 0x10000000u;   /* the game's heap, the RSX spans */
    *hi = 0x30000000u;
    return 0;
}

int rh_commit(uint32_t addr, uint32_t size)
{
    {   extern void rsx_wt_unprotect_range(uint32_t ea, uint32_t bytes);   /* hw42: the kernel may write it next */
        rsx_wt_unprotect_range(addr, size); }
    if (size && j360_pager_managed(addr) && j360_pager_managed(addr + size - 1u)) {   /* journey360: j360_pager.c's */
        if (j360_pager_commit(addr, size) == 0) return 0;
        static int m = 0;
        if (m++ < 16) xsdk_log_write("[rehost] commit 0x%08X +0x%X: no memory (the pager's)", addr, size);
        return -1;
    }
    const int large = rh_large_at(addr);   /* hw53: whole 64 KB pages there */
    const uint32_t gran = large ? 0xFFFFu : 0xFFFu;
    void* base = (void*)(uintptr_t)(addr & ~gran);
    uint32_t bytes = ((addr + size + gran) & ~gran) - (addr & ~gran);
    const NTSTATUS st = NtAllocateVirtualMemory(&base, &bytes, MEM_COMMIT | (large ? MEM_LARGE_PAGES : 0u),
                                                PAGE_READWRITE, 0);
    if (!NT_SUCCESS(st)) {
        static int n = 0;
        if (n++ < 16) xsdk_log_write("[rehost] commit 0x%08X +0x%X failed: 0x%08X", addr, size, (unsigned)st);
        return -1;
    }
    return 0;
}

/* journey360 (sixth console boot, 2026-12-18): each thread's stack as it is made (xsdk_thread_create and _on,
 * -Wl,--wrap in console/CMakeLists.txt; pthreads come through the first), with the running total and four return
 * addresses (host; the image's symbols name them). A stack is committed whole for the thread's life, and the sixth boot's
 * stacks reached 29 MB as the title loaded; 0 bytes is the .xex's default (1 MB). */
static void rh_thread_stack_log(uint32_t stack_bytes, uint32_t hw)
{
    static volatile uint32_t n, total_kb;
    const uint32_t kb = stack_bytes ? (stack_bytes + 1023u) >> 10 : 1024u;
    const uint32_t all = __atomic_add_fetch(&total_kb, kb, __ATOMIC_RELAXED);
    const uint32_t i = __atomic_fetch_add(&n, 1, __ATOMIC_RELAXED);
    uint32_t lr[4] = { 0 };
    uint32_t frame = (uint32_t)(uintptr_t)__builtin_frame_address(0);
    for (unsigned k = 0; k < 4; k++) {
        const uint32_t next = *(volatile const uint32_t*)(uintptr_t)frame;
        if (next <= frame || next - frame > 0x40000u) break;
        lr[k] = *(volatile const uint32_t*)(uintptr_t)(next + 4);
        frame = next;
    }
    xsdk_log_write("[mem] thread %u: stack %u KB%s (%u KB made in all), hardware thread %d, from %08X %08X %08X %08X",
                   (unsigned)i, (unsigned)kb, stack_bytes ? "" : " (the default)", (unsigned)all, (int)hw,
                   (unsigned)lr[0], (unsigned)lr[1], (unsigned)lr[2], (unsigned)lr[3]);
}
NTSTATUS __real_xsdk_thread_create(HANDLE* thread, uint32_t stack_bytes, XsdkThreadEntry entry, void* context);
NTSTATUS __wrap_xsdk_thread_create(HANDLE* thread, uint32_t stack_bytes, XsdkThreadEntry entry, void* context);
NTSTATUS __wrap_xsdk_thread_create(HANDLE* thread, uint32_t stack_bytes, XsdkThreadEntry entry, void* context)
{
    rh_thread_stack_log(stack_bytes, 0xFFFFFFFFu);
    return __real_xsdk_thread_create(thread, stack_bytes, entry, context);
}
NTSTATUS __real_xsdk_thread_create_on(HANDLE* thread, uint32_t stack_bytes, XsdkThreadEntry entry, void* context,
                                      uint32_t hardware_thread);
NTSTATUS __wrap_xsdk_thread_create_on(HANDLE* thread, uint32_t stack_bytes, XsdkThreadEntry entry, void* context,
                                      uint32_t hardware_thread);
NTSTATUS __wrap_xsdk_thread_create_on(HANDLE* thread, uint32_t stack_bytes, XsdkThreadEntry entry, void* context,
                                      uint32_t hardware_thread)
{
    rh_thread_stack_log(stack_bytes, hardware_thread);
    return __real_xsdk_thread_create_on(thread, stack_bytes, entry, context, hardware_thread);
}

/* journey360 (2026-12-17): newlib's big blocks (its mmap path, xsdk sbrk.c __xsdk_heap_map; -Wl,--wrap in
 * console/CMakeLists.txt), each of 256 KB or more logged with three return addresses (host; look them up in the
 * image's symbols), the first 64 and every one of 4 MB or more. The second console boot ran out of memory at the
 * title with 25 MB of these. */
void* __real___xsdk_heap_map(size_t size_bytes);
void* __wrap___xsdk_heap_map(size_t size_bytes)
{
    mm_enter();
    void* p = __real___xsdk_heap_map(size_bytes);
    mm_leave();
    if (!p && j360_pager_on() && j360_pager_room((uint32_t)(size_bytes >> 20) + 4u, 4000)) {
        mm_enter();
        p = __real___xsdk_heap_map(size_bytes);
        mm_leave();
    }
    static volatile uint32_t n, total_kb;
    if (size_bytes >= (256u << 10)) {
        const uint32_t kb = __atomic_add_fetch(&total_kb, (uint32_t)(size_bytes >> 10), __ATOMIC_RELAXED);
        const uint32_t i = __atomic_fetch_add(&n, 1, __ATOMIC_RELAXED);
        if (i < 64 || size_bytes >= (4u << 20)) {
            /* xsdk's 32-bit frames: the back chain a word at 0, the caller's LR 4 bytes into the frame above
             * (rh_fault_handler's walk); bounded the same way. The first three are newlib's malloc. */
            uint32_t lr[7] = { 0 };
            uint32_t frame = (uint32_t)(uintptr_t)__builtin_frame_address(0);
            for (unsigned k = 0; k < 7; k++) {
                const uint32_t next = *(volatile const uint32_t*)(uintptr_t)frame;
                if (next <= frame || next - frame > 0x40000u) break;
                lr[k] = *(volatile const uint32_t*)(uintptr_t)(next + 4);
                frame = next;
            }
            xsdk_log_write("[mem] big block %u: %u KB at %p (%u KB so far), from %08X %08X %08X %08X %08X %08X %08X",
                           (unsigned)i, (unsigned)(size_bytes >> 10), p, (unsigned)kb, (unsigned)lr[0], (unsigned)lr[1],
                           (unsigned)lr[2], (unsigned)lr[3], (unsigned)lr[4], (unsigned)lr[5], (unsigned)lr[6]);
        }
    }
    return p;
}

/* journey360 (2026-12-17): GPU memory (xsdk_gpu_alloc: MmAllocatePhysicalMemoryEx, physically contiguous 64 KB pages;
 * -Wl,--wrap in console/CMakeLists.txt): vulkan4xenon's images and write-combined buffers, xsdk's present buffers and
 * shader microcode. The third console boot froze the whole console at the title, 37 MB free and falling as the title
 * made its render targets (~19 MB with the HDR one) and textures (~23 MB); Cuphead360's island freeze stopped 26 ms
 * into such an allocation at 30 MB free. Here:
 *  - each block of 256 KB or more is logged with its callers and the KB live (the first 96, then each of 4 MB or
 *    more, and every one that took 20 ms or more);
 *  - the one being made shows in the watch file (f360_watch.c), so a freeze inside one says so;
 *  - a block is refused (NULL, as when the kernel has none: vulkan4xenon answers VK_ERROR_OUT_OF_DEVICE_MEMORY, and
 *    the draw engine releases idle textures and tries once more, or goes without that image) when it would leave
 *    under J360_GPU_FLOOR_MB free (24) if it is 1 MB or more, under half that if smaller (the guest's own pages
 *    still need room); J360_GPU_FLOOR_MB=0 turns the floor off. */
volatile uint32_t g_j360_gpu_making_kb, g_j360_gpu_making_t0, g_j360_gpu_live_kb, g_j360_gpu_refused;
enum { GPU_SLOTS = 8192 };   /* pointer -> KB, for the live figure (open addressing on the 64 KB page number) */
static struct { volatile uint32_t page, kb; } s_gpu_blocks[GPU_SLOTS];
static uint32_t gpu_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint32_t)(t.tv_sec * 1000u + t.tv_nsec / 1000000u); }
static unsigned gpu_floor_mb(void)
{
    static int floor_mb = -1;
    if (floor_mb < 0) { const char* e = getenv("J360_GPU_FLOOR_MB"); floor_mb = e && *e ? atoi(e) : 16; }
    return (unsigned)floor_mb;
}
static __attribute__((noinline)) void gpu_callers(uint32_t lr[6])
{
    uint32_t frame = (uint32_t)(uintptr_t)__builtin_frame_address(0);
    for (unsigned k = 0; k < 6; k++) {
        const uint32_t next = *(volatile const uint32_t*)(uintptr_t)frame;
        if (next <= frame || next - frame > 0x40000u) break;
        lr[k] = *(volatile const uint32_t*)(uintptr_t)(next + 4);
        frame = next;
    }
}
volatile uint32_t* __real_xsdk_gpu_alloc(uint32_t size_bytes);
void __real_xsdk_gpu_free(volatile uint32_t* memory);
/* journey360 (2026-12-29): the GPU's memory had in one piece at boot. A block has to be physically contiguous, and with
 * the guest's 64 KB pages coming and going (rehost/j360_pager.c) the free memory left between them is not. Blocks are
 * whole 64 KB units, the big ones from the bottom and the small ones from the top; one that doesn't fit goes to the
 * kernel as before. J360_GPU_POOL_MB (104; 0: none): the title's images are ~67 MB on
 * the console (replay rm2), its rings, buffers and swapchain ~28 (the seventh boot's log), and each block is rounded up. */
enum { GP_UNITS = 4096 };
static volatile uint32_t* s_gp;
static uint32_t s_gp_n, s_gp_used, s_gp_peak, s_gp_over;
static uint16_t s_gp_len[GP_UNITS];      /* a block's units, at its first */
static uint8_t s_gp_in[GP_UNITS];
static volatile int s_gp_lock;
static void gp_lock(void) { unsigned n = 0; while (__atomic_exchange_n(&s_gp_lock, 1, __ATOMIC_ACQUIRE)) if (++n > 100) { (void)xsdk_thread_sleep(1); n = 0; } }
static void rh_gpu_pool_init(void)
{
    const char* const e = getenv("J360_GPU_POOL_MB");
    for (uint32_t mb = e && *e ? (uint32_t)atoi(e) : 104u; mb >= 32u && !s_gp; mb -= 8u) {
        if (mb * 16u > GP_UNITS) mb = GP_UNITS / 16u;
        s_gp = __real_xsdk_gpu_alloc(mb << 20);
        s_gp_n = s_gp ? mb * 16u : 0;
    }
    xsdk_log_write("[mem] graphics memory: %u MB in one piece at %p", (unsigned)(s_gp_n / 16u), (void*)s_gp);
}
static volatile uint32_t* gp_alloc(uint32_t size_bytes)
{
    const uint32_t n = (size_bytes + 0xFFFFu) >> 16;
    if (!s_gp || !n || n > s_gp_n) return NULL;
    const int up = n >= 8u;
    uint32_t run = 0, got = ~0u;
    gp_lock();
    for (uint32_t k = 0; k < s_gp_n; k++) {
        const uint32_t u = up ? k : s_gp_n - 1u - k;
        if (s_gp_in[u]) { run = 0; continue; }
        if (++run == n) { got = up ? u + 1u - n : u; break; }
    }
    if (got != ~0u) {
        memset(s_gp_in + got, 1, n);
        s_gp_len[got] = (uint16_t)n;
        s_gp_used += n;
        if (s_gp_used > s_gp_peak) s_gp_peak = s_gp_used;
    } else s_gp_over++;
    __atomic_store_n(&s_gp_lock, 0, __ATOMIC_RELEASE);
    if (got == ~0u) return NULL;
    volatile uint64_t* w = (volatile uint64_t*)(uintptr_t)((uint32_t)(uintptr_t)s_gp + (got << 16));
    for (uint32_t i = 0; i < n * 8192u; i++) w[i] = 0;   /* write-combined: no dcbz (memset's) */
    return (volatile uint32_t*)w;
}
static int gp_free(volatile uint32_t* p)
{
    const uint32_t off = (uint32_t)(uintptr_t)p - (uint32_t)(uintptr_t)s_gp;
    if (!s_gp || off >= s_gp_n << 16) return 0;
    const uint32_t u = off >> 16;
    gp_lock();
    const uint32_t n = s_gp_len[u];
    if (n) { memset(s_gp_in + u, 0, n); s_gp_len[u] = 0; s_gp_used -= n; }
    __atomic_store_n(&s_gp_lock, 0, __ATOMIC_RELEASE);
    if (!n) xsdk_log_write("[mem] graphics memory: %p freed, no block of its own", (void*)p);
    return 1;
}
unsigned rh_gpu_pool_free_mb(void) { return (s_gp_n - s_gp_used) / 16u; }
void rh_gpu_pool_report(void)
{
    uint32_t best = 0, run = 0;
    for (uint32_t u = 0; u < s_gp_n; u++) { run = s_gp_in[u] ? 0 : run + 1u; if (run > best) best = run; }
    xsdk_log_write("[mem] graphics memory: %.1f of %u MB used (%.1f at most), the largest gap %.1f MB, %u blocks sent on to "
                   "the kernel", s_gp_used / 16.0, (unsigned)(s_gp_n / 16u), s_gp_peak / 16.0, best / 16.0, (unsigned)s_gp_over);
}
volatile uint32_t* __wrap_xsdk_gpu_alloc(uint32_t size_bytes)
{
    const uint32_t kb = ((size_bytes + 0xFFFFu) & ~0xFFFFu) >> 10;
    {   volatile uint32_t* const q = gp_alloc(size_bytes);
        if (q) { __atomic_add_fetch(&g_j360_gpu_live_kb, kb, __ATOMIC_RELAXED); return q; } }
    unsigned free_mb = ~0u;
    if (gpu_floor_mb()) {
        const unsigned floor_mb = size_bytes >= (1u << 20) ? gpu_floor_mb() : gpu_floor_mb() / 2u;
        MM_QUERY_STATISTICS_RESULT mm = { .size = sizeof mm };
        if (NT_SUCCESS(MmQueryStatistics(&mm))) free_mb = mm.title.available_pages / 256u;
        if (free_mb != ~0u && free_mb < floor_mb + (kb >> 10) + 1u && j360_pager_on()) {   /* journey360: room made first */
            (void)j360_pager_room(floor_mb + (kb >> 10) + 1u, 4000);
            if (NT_SUCCESS(MmQueryStatistics(&mm))) free_mb = mm.title.available_pages / 256u;
        }
        if (free_mb != ~0u && free_mb < floor_mb + (kb >> 10) + 1u) {
            const uint32_t r = __atomic_add_fetch(&g_j360_gpu_refused, 1, __ATOMIC_RELAXED);
            if (r <= 32 || (r & 255u) == 0) {
                uint32_t lr[6] = { 0 };
                gpu_callers(lr);
                xsdk_log_write("[mem] gpu block of %u KB refused at %u MB free (floor %u MB, J360_GPU_FLOOR_MB; %u refused), "
                               "from %08X %08X %08X %08X %08X %08X", (unsigned)kb, free_mb, floor_mb, (unsigned)r,
                               (unsigned)lr[0], (unsigned)lr[1], (unsigned)lr[2], (unsigned)lr[3], (unsigned)lr[4],
                               (unsigned)lr[5]);
            }
            return NULL;
        }
    }
    const uint32_t t0 = gpu_ms();
    g_j360_gpu_making_t0 = t0;
    __atomic_store_n(&g_j360_gpu_making_kb, kb, __ATOMIC_RELEASE);
    mm_enter();
    volatile uint32_t* p = __real_xsdk_gpu_alloc(size_bytes);
    mm_leave();
    for (uint32_t k = 1; !p && k <= 4 && j360_pager_on(); k++) {   /* enough free, but not in one piece: more of it */
        (void)j360_pager_room(free_mb == ~0u ? 40u + 8u * k : free_mb + 8u * k, 2000);
        mm_enter();
        p = __real_xsdk_gpu_alloc(size_bytes);
        mm_leave();
    }
    __atomic_store_n(&g_j360_gpu_making_kb, 0, __ATOMIC_RELEASE);
    const uint32_t ms = gpu_ms() - t0;
    if (!p) {
        xsdk_log_write("[mem] gpu block of %u KB: none (%u ms; %u KB live)", (unsigned)kb, (unsigned)ms,
                       (unsigned)g_j360_gpu_live_kb);
        return p;
    }
    const uint32_t live = __atomic_add_fetch(&g_j360_gpu_live_kb, kb, __ATOMIC_RELAXED);
    {   const uint32_t page = (uint32_t)(uintptr_t)p >> 16;
        for (uint32_t i = 0, h = page * 2654435761u >> 19; i < GPU_SLOTS; i++, h = (h + 1u) & (GPU_SLOTS - 1u))
            if (__atomic_compare_exchange_n(&s_gpu_blocks[h].page, &(uint32_t){ 0xFFFFFFFFu }, page, 0, __ATOMIC_ACQ_REL,
                                            __ATOMIC_RELAXED) ||   /* a freed slot, or an empty one */
                __atomic_compare_exchange_n(&s_gpu_blocks[h].page, &(uint32_t){ 0 }, page, 0, __ATOMIC_ACQ_REL,
                                            __ATOMIC_RELAXED)) { s_gpu_blocks[h].kb = kb; break; } }
    static volatile uint32_t n;
    if (kb >= 256u || ms >= 20u) {
        const uint32_t i = __atomic_fetch_add(&n, 1, __ATOMIC_RELAXED);
        if (i < 96 || kb >= 4096u || ms >= 20u) {
            uint32_t lr[6] = { 0 };
            gpu_callers(lr);
            xsdk_log_write("[mem] gpu block %u: %u KB at %p in %u ms (%u KB live), from %08X %08X %08X %08X %08X %08X",
                           (unsigned)i, (unsigned)kb, (void*)p, (unsigned)ms, (unsigned)live, (unsigned)lr[0],
                           (unsigned)lr[1], (unsigned)lr[2], (unsigned)lr[3], (unsigned)lr[4], (unsigned)lr[5]);
        }
    }
    return p;
}
void __wrap_xsdk_gpu_free(volatile uint32_t* memory)
{
    if (memory && s_gp) {
        const uint32_t off = (uint32_t)(uintptr_t)memory - (uint32_t)(uintptr_t)s_gp;
        const uint32_t kb = off < s_gp_n << 16 ? s_gp_len[off >> 16] * 64u : 0;
        if (gp_free(memory)) { __atomic_sub_fetch(&g_j360_gpu_live_kb, kb, __ATOMIC_RELAXED); return; }
    }
    if (memory) {
        const uint32_t page = (uint32_t)(uintptr_t)memory >> 16;
        for (uint32_t i = 0, h = page * 2654435761u >> 19; i < GPU_SLOTS; i++, h = (h + 1u) & (GPU_SLOTS - 1u)) {
            const uint32_t at = s_gpu_blocks[h].page;
            if (at == page) {
                __atomic_sub_fetch(&g_j360_gpu_live_kb, s_gpu_blocks[h].kb, __ATOMIC_RELAXED);
                s_gpu_blocks[h].kb = 0;
                __atomic_store_n(&s_gpu_blocks[h].page, 0xFFFFFFFFu, __ATOMIC_RELEASE);   /* a tombstone */
                break;
            }
            if (!at) break;
        }
    }
    mm_enter();
    __real_xsdk_gpu_free(memory);
    mm_leave();
}

void* rh_code_pool(size_t bytes, size_t* got)
{
    void* pool;
    size_t n;
    xsdk_jit_pool(&pool, &n);
    if (n < bytes) { xsdk_log_write("[rehost] .jit pool 0x%zX bytes, need 0x%zX", n, bytes); return NULL; }
    *got = n;
    return pool;
}

void rh_code_flush(void* p, size_t bytes)
{
    xsdk_code_flush(p, bytes);
    __asm__ volatile("sync; isync" ::: "memory");
}

static uint32_t rd(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static void wr(uint8_t* p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }

/* 32-bit mode: a record form sets CR0 from the low 32 bits of its result; the PS3 runs in 64-bit mode and sets it
 * from all 64 (registers still hold 64 bits on the Xenon). Journey's .text has 76 integer record forms (60 addic., 11
 * rlwimi., 3 subf., add., andi.; work/besweep/record_forms.py), the modules more of the same: every one runs in a
 * trampoline as it was, then `cmpdi cr0,rX,0` sets CR0 from the whole result register (SO from XER, as the record
 * form does). Left alone: stwcx./stdcx. (CR0 is the reservation's), and mulhw./mulhwu./divw./divwu., whose CR0 the
 * 64-bit architecture leaves undefined. A data word that looks like one is rewritten only in the pool's copy, which
 * nothing reads as data.
 *
 * Cell's cache line is 128 bytes and the Xenon's 32 bytes for dcbz: the game's dcbz (3 in .text, clearing 128-byte
 * lines) becomes dcbzl, which clears 128 on the Xenon. */
static int record_form_target(uint32_t w)
{
    const uint32_t op = w >> 26;
    switch (op) {
    case 13: return (int)((w >> 21) & 31);                                   /* addic. -> rD */
    case 20: case 21: case 23: case 28: case 29: case 30:                    /* rlwimi. rlwinm. rlwnm. andi. andis. rld*. */
        if (op == 28 || op == 29 || (w & 1)) return (int)((w >> 16) & 31);   /* -> rA */
        return -1;
    case 31: {
        if (!(w & 1)) return -1;
        const uint32_t xo10 = (w >> 1) & 1023, xo9 = (w >> 1) & 511;
        if (xo10 == 150 || xo10 == 214) return -1;                           /* stwcx. stdcx. */
        switch (xo9) {   /* XO-form arithmetic (OE any) -> rD */
        case 11: case 75: case 459: case 491: return -1;                     /* mulhwu. mulhw. divwu. divw. */
        case 8: case 9: case 10: case 40: case 73: case 104: case 136: case 138: case 200: case 202: case 232:
        case 233: case 234: case 235: case 266: case 457: case 489:
            return (int)((w >> 21) & 31);
        default: break;
        }
        switch (xo10) {  /* X-form logical, shifts, counts, extends -> rA */
        case 24: case 26: case 27: case 28: case 58: case 60: case 124: case 284: case 316: case 412: case 444:
        case 476: case 536: case 539: case 792: case 794: case 824: case 922: case 954: case 986:
            return (int)((w >> 16) & 31);
        default: break;
        }
        if (((w >> 2) & 511) == 413) return (int)((w >> 16) & 31);           /* sradi. (XS-form) */
        return -1;
    }
    default: return -1;
    }
}

size_t rh_platform_patch(uint8_t* code, uint32_t code_va, uint32_t code_size, intptr_t delta, uint8_t* extra,
                         size_t extra_size)
{
    (void)code_va; (void)delta;
    size_t used = 0;
    unsigned n = 0, nz = 0;
    for (uint32_t off = 0; off + 4 <= code_size; off += 4) {
        const uint32_t w = rd(code + off);
        if ((w & 0xFFE007FFu) == 0x7C0007ECu) { wr(code + off, w | 0x00200000u); nz++; continue; }   /* dcbz -> dcbzl */
        const int rx = record_form_target(w);
        if (rx < 0) continue;
        if (used + 16 > extra_size) break;
        uint8_t* t = extra + used;
        wr(t + 0, w);
        wr(t + 4, 0x2C200000u | (uint32_t)rx << 16);                                      /* cmpdi cr0,rX,0 */
        const uint64_t from = (uint64_t)(uintptr_t)(t + 8), back = (uint64_t)(uintptr_t)(code + off + 4);
        wr(t + 8, 0x48000000u | ((uint32_t)(back - from) & 0x03FFFFFCu));
        wr(code + off, 0x48000000u | ((uint32_t)((uint64_t)(uintptr_t)t - (uint64_t)(uintptr_t)(code + off)) &
                                      0x03FFFFFCu));
        used += 16;
        n++;
    }
    xsdk_log_write("[rehost] 32-bit mode: 0x%08X +0x%X: %u record forms rechecked on the whole register, %u dcbz made "
                   "dcbzl", (unsigned)code_va, (unsigned)code_size, n, nz);
    /* 32-bit mode also takes XER[CA] from bit 32. Of the game's 662 carry producers only one has its carry read
     * (work/besweep/carry_sites.py over the whole .text): `addic rT,rS,-1; subfe rD,rT,rS`, the 64-bit `rS != 0`, in
     * the script interpreter's `!=` (0x457C78, rS = a ^ b): on the console it compared the low words alone. The subfe
     * becomes a branch to `cntlzd rD,rS; srdi rD,rD,6; xori rD,rD,1`, the same answer from all 64 bits with no carry
     * (rT keeps rS - 1 from the addic, as before; nothing after reads CA). */
    unsigned nc = 0;
    for (uint32_t off = 0; off + 8 <= code_size; off += 4) {
        const uint32_t a = rd(code + off), s = rd(code + off + 4);
        if ((a >> 26) != 12 || (a & 0xFFFFu) != 0xFFFFu) continue;                        /* addic rT,rS,-1 */
        const uint32_t rt = (a >> 21) & 31, rs = (a >> 16) & 31;
        if ((s >> 26) != 31 || (s & 0x7FFu) != (136u << 1)) continue;                     /* subfe (no OE, no Rc) */
        const uint32_t sd = (s >> 21) & 31, sa = (s >> 16) & 31, sb = (s >> 11) & 31;
        if (sa != rt || sb != rs || rt == rs) continue;
        if (used + 16 > extra_size) break;
        uint8_t* t = extra + used;
        wr(t + 0, 0x7C000074u | rs << 21 | sd << 16);                                      /* cntlzd rD,rS */
        wr(t + 4, 0x78000000u | sd << 21 | sd << 16 | 26u << 11 | 12u << 5 | 1u << 1);      /* rldicl rD,rD,58,6 */
        wr(t + 8, 0x68000001u | sd << 21 | sd << 16);                                      /* xori rD,rD,1 */
        const uint64_t from = (uint64_t)(uintptr_t)(t + 12), back = (uint64_t)(uintptr_t)(code + off + 8);
        wr(t + 12, 0x48000000u | ((uint32_t)(back - from) & 0x03FFFFFCu));
        wr(code + off + 4, 0x48000000u | ((uint32_t)((uint64_t)(uintptr_t)t - (uint64_t)(uintptr_t)(code + off + 4)) &
                                          0x03FFFFFCu));
        used += 16;
        nc++;
    }
    xsdk_log_write("[rehost] 32-bit mode: %u carry tests made 64-bit", nc);
    /* RSX local memory is at RSX_LOCAL on the console (vm.h); the PS3 and the PC have it at 0xC0000000, and the game
     * tests addresses against that itself:
     * - its texture and vertex-array binders pick the location with `cmplw addr,0xBFFFFFFF; bgt` (local, else main),
     *   beside each cellGcmAddressToOffset call (0x370B74, 0x4A6E78 and seven more; work/besweep/a2o*.sh). On the
     *   console every local address fell below it, so the RSX got main memory at the local offset and the renderer
     *   read whatever IO-mapped main memory sat there (hw13: 65 of 68 file textures wrong, 53 of them all zero, the
     *   ground black, the Prince missing). The constant becomes RSX_LOCAL - 1: everything the guest has below it is
     *   main memory, stacks and the HLE window.
     * - the file loader (0x1A91E0) asks `dst + 0x40000000 <= 0x0FFFFFFF` (a destination in local memory) to inflate
     *   into a buffer and copy it over; the console took the direct path. The addend becomes -RSX_LOCAL. */
    unsigned nl = 0, na = 0;
    for (uint32_t off = 0; off + 4 <= code_size; off += 4) {
        const uint32_t w = rd(code + off);
        if ((w & 0xFC1FFFFFu) == 0x3C00BFFFu) {                                           /* lis rA,0xBFFF */
            const uint32_t ra = (w >> 21) & 31, ori = 0x6000FFFFu | ra << 21 | ra << 16;   /* ori rA,rA,0xFFFF */
            for (uint32_t k = 1; k <= 16 && off + 4 * k + 4 <= code_size; k++)
                if (rd(code + off + 4 * k) == ori) {
                    wr(code + off, (w & 0xFFFF0000u) | ((RSX_LOCAL - 1u) >> 16));
                    nl++;
                    break;
                }
        } else if ((w & 0xFC00FFFFu) == 0x3C004000u && ((w >> 16) & 31) && off >= 4 && off + 16 <= code_size) {
            /* addis rD,rS,0x4000 beside lis rX,0x0FFF / ori rX,rX,0xFFFF / cmplw crN,rD,rX */
            const uint32_t rdd = (w >> 21) & 31;
            int lis = 0, ori = 0, cmp = 0;
            for (uint32_t k = 0; k < 6; k++) {
                const uint32_t v = rd(code + off - 4 + 4 * k), rx = (v >> 21) & 31;
                if ((v & 0xFC1FFFFFu) == 0x3C000FFFu) lis = 1;
                if ((v & 0xFC00FFFFu) == 0x6000FFFFu && ((v >> 16) & 31) == rx) ori = 1;
                if ((v & 0xFC6007FEu) == 0x7C000040u && ((v >> 16) & 31) == rdd) cmp = 1;    /* cmplw crN,rD,rB */
            }
            if (lis && ori && cmp) {
                wr(code + off, (w & 0xFFFF0000u) | ((0x10000u - (RSX_LOCAL >> 16)) & 0xFFFFu));
                na++;
            }
        }
    }
    xsdk_log_write("[rehost] RSX local memory at 0x%08X: %u location tests and %u loader range tests moved from "
                   "0xC0000000", RSX_LOCAL, nl, na);
    return used;
}

/* ---- hardware threads ---------------------------------------------------------------------------------------- */
/* 3 cores, 2 hardware threads each. The game's main thread keeps 0; its other PPU threads share 1, as on the PS3's
 * second PPU thread; the renderer (FIFO drain and Vulkan) has 2 to itself; SPU work takes 3 to 5 in turn; the
 * xsdk audio callback is on 4 already (GUIDE.md, Audio); the log flusher and the heartbeat sit on 5. Until this,
 * every thread ran on the main thread's hardware thread 0: the first two hardware runs. */
/* hw22: SPU work no longer takes 3 to 5 in turn. The sound engine's task keeps its SPU thread busy ~97% of the time
 * (real work: ~54,000 DMAs a second, 77% of a PC core), and hw21's job workers, placed in turn among the SPU threads,
 * shared its hardware thread: a job there waited out the other thread's time slice (images 2 and 8 at 10-12 ms a job,
 * from 0.4-0.6), and the main thread waited for the list's last job. So every SPU thread goes to 5, beside the log
 * flusher and the heartbeat, and the job list workers (F360_HW_JOB) to 3 and 1 in turn, which share their cores
 * with the renderer and the main thread but no hardware thread with anything busy; 4 is the audio output's. */
/* hw24: 3, 4, 1. hw22's second worker on 1 took the game's threads' turns there (images 2 and 8 at 2.0-2.2 ms a job,
 * from 0.4-0.6 in hw17-hw20); 4 holds only the audio output's mixer and feeder, which wake briefly and outrank a
 * worker (priority -2, below). A third worker takes 1, where it yields to the game's threads. */
/* hw35: 0, 4, 1. The renderer's walk (2) was the frame's bottleneck in hw34 (busy ~89% of the time in the first level)
 * and shared its core with the backend's thread (3, ~16% busy) and the worker there (~24%). That worker goes to 0, the
 * main thread's: below it in priority, so it takes the hardware thread while the main thread waits, and the main thread
 * waits mostly on these job lists and on the renderer. */
/* hw56b: a fourth on 5, the SPU threads', at -2 below them (SPURS_JOB_WORKERS=4, f360_defaults.h): it takes the
 * hardware thread while the sound engine sleeps, which hw56's 250 ms reverb impulse leaves it doing more. */
/* journey360 (round 10): 0, 4, 1, 3, 2, none on 5. Its SPU threads never let a -2 thread run for seconds on end: on the
 * eighth console boot a sand job sat there 10 to 16 s a frame while its 15 siblings took 0.2 s each. 3 holds the
 * chains' walkers, which only queue work now; 2 the renderer, asleep 90% of the time there. */
static const uint32_t k_job_hw[5] = { 0, 4, 1, 3, 2 };
/* hw68: the job chain's walker's hardware thread: F360_JC_HW=<n>, else 3; the A/B's mode 2 (ab2) 1, as hw60-hw67 */
unsigned f360_chain_hw(int ab2)
{
    if (ab2) return 1u;
    static int v = -1;
    if (v < 0) { const char* e = getenv("F360_JC_HW"); v = (e && *e >= '0' && *e <= '5') ? *e - '0' : 3; }
    return (unsigned)v;
}
void f360_thread_move_hw(unsigned hw) { (void)xsdk_thread_move(hw); }   /* hw68: the walker's A/B turns */
unsigned f360_thread_place_hw(unsigned role);
void f360_thread_place(unsigned role) { (void)f360_thread_place_hw(role); }
/* hw59: the hardware thread chosen, for the job workers' A/B (cellSpurs.c jc_pool_worker) */
unsigned f360_thread_place_hw(unsigned role)
{
    static volatile uint32_t job_next, logged;
    uint32_t hw;
    switch (role) {
    case F360_HW_GUEST:   hw = 1; break;
    case F360_HW_RENDER:  hw = 2; break;
    case F360_HW_SPU:     hw = 5; break;
    case F360_HW_AUDIO:   hw = 4; break;
    case F360_HW_JOB:     hw = k_job_hw[__atomic_fetch_add(&job_next, 1, __ATOMIC_RELAXED) % 5]; break;
    /* hw34: the backend's thread (rsx_be_thread.c) beside the renderer's on its core, at the default priority: above
     * the job worker there (-2). F360_BE_HW=<n> puts it elsewhere. */
    case F360_HW_BACKEND: { const char* e = getenv("F360_BE_HW");
                            hw = (e && *e >= '0' && *e <= '5') ? (uint32_t)(*e - '0') : 4u; break; }   /* hw64: 4 (hw62-63's A/B) */
    case F360_HW_SAMPLER: hw = 0; break;   /* hw36: wakes each ms for a few loads; beside the main thread */
    /* hw39: the movie decoder on 0, the main thread's (which mostly waits while a movie plays). hw38 put it on 3, whose
     * core's other thread, the renderer's walk, spent ~24 ms on each new picture's texture: decode 26.8 ms, conversion
     * 13.4, ~13 pictures a second shown. */
    case F360_HW_MOVIE:   hw = 0; break;
    /* hw60: the job chain's walker on 1, below the game's threads there (t10, t11: the render thread's per-frame finish
     * must not wait out a 20 ms turn) and above the job worker (-2). F360_JC_HW=<n> puts it elsewhere. */
    /* hw68: on 3, the walk's core's other half (idle since hw64 moved the backend's worker to 4). On 1 the walker sat
     * below the main thread: a frame's jobs started only once the main thread stopped to wait for them (hw67: game
     * code ~45% of the main thread, its flag waits ~40-50%, one after the other). */
    case F360_HW_CHAIN:   hw = f360_chain_hw(0); break;
    default:              hw = 5; break;
    }
    const NTSTATUS st = xsdk_thread_move(hw);
    /* hw23: the job workers below the default priority. Two threads at one priority on a hardware thread take turns
     * of 20 ms (xsdk docs/GUIDE.md, Threads), and worker 2 shares 1 with the game's own threads: its render thread
     * (t11), which does the per-frame "finish" the main thread waits for (hw22: 14-26% of the main thread), woke
     * into a busy worker's turn. A worker yields to them now; on 3 it shares with nothing. */
    if (role == F360_HW_JOB) (void)xsdk_thread_set_priority(XSDK_CURRENT_THREAD, -2, NULL);
    if (role == F360_HW_CHAIN) (void)xsdk_thread_set_priority(XSDK_CURRENT_THREAD, -1, NULL);   /* hw60 */
    f360_watch_register("role", role);
    /* the stack's alignment too: GCC keeps vector spills at r1 + 16n (the SPU helpers' VMX forms spill a lot) */
    if (!NT_SUCCESS(st) || role == F360_HW_JOB || __atomic_fetch_add(&logged, 1, __ATOMIC_RELAXED) < 24)
        xsdk_log_write("[rehost] thread (role %u) to hardware thread %u: status 0x%08X, stack %% 16 = %u", role, hw,
                       (unsigned)st, (unsigned)((uintptr_t)__builtin_frame_address(0) & 15u));
    return hw;
}

/* hw62: the backend's worker's hardware thread outside the A/B's mode 2 (F360_BE_HW, else 3), and a move made from the
 * worker itself without the placement's log line (rehost_main.c be_idle_poll) */
unsigned f360_be_hw_default(void)
{
    const char* e = getenv("F360_BE_HW");
    return (e && *e >= '0' && *e <= '5') ? (unsigned)(*e - '0') : 4u;   /* hw64: 4, as the A/B found (+1.4 to +2) */
}
int f360_thread_move_quiet(unsigned hw)
{
    static volatile uint32_t moves;
    const NTSTATUS st = xsdk_thread_move(hw);
    if (__atomic_fetch_add(&moves, 1, __ATOMIC_RELAXED) < 6u)
        xsdk_log_write("[rehost] the backend's worker to hardware thread %u (the A/B's turn): status 0x%08X", hw, (unsigned)st);
    return NT_SUCCESS(st);
}

/* ---- large buffers in 64 KB pages (hw36) -------------------------------------------------------------------------- */
/* Cached physical memory in 64 KB pages, 128-byte aligned (64 KB), for the renderer's big rings: hw35's [bench] timed a
 * dependent miss over 8 MB at 316 ns in the heap's 4 KB pages and 200 ns in these, a 4 MB copy 1,058 against 1,617
 * MB/s. Never freed (the rings live as long as the title). NULL if the kernel has none to give. */
void* f360_big_alloc(size_t bytes)
{
    void* p = MmAllocatePhysicalMemoryEx(0, (uint32_t)bytes, PAGE_READWRITE | MEM_LARGE_PAGES, 0, UINT32_MAX, 64u << 10);
    xsdk_log_write("[rehost] %u KB in 64 KB pages at %p", (unsigned)(bytes >> 10), p);
    return p;
}

/* ---- SPU contexts in 64 KB pages (hw42) ---------------------------------------------------------------------------
 * spu_context.h's hooks: each context (256 KB of local store and the registers) in cached physical memory in 64 KB
 * pages, kept for reuse when given back (contexts come and go with SPU threads and policy slots, a few in all). The
 * sound engine reads its store at random all the time; in the heap's 4 KB pages the store alone is 64 pages, the
 * whole of the Xenon's D-ERAT. NULL (the heap) past F360_SPU_CTX_POOL blocks or when the kernel has none. */
enum { F360_SPU_CTX_POOL = 16 };
static struct { void* p; int used; } s_ctx_pool[F360_SPU_CTX_POOL];
static uint32_t s_ctx_bytes;
static volatile uint32_t s_ctx_lock;
static void ctx_lock(void) { while (__atomic_exchange_n(&s_ctx_lock, 1u, __ATOMIC_ACQUIRE)) { } }
static void ctx_unlock(void) { __atomic_store_n(&s_ctx_lock, 0u, __ATOMIC_RELEASE); }
void* f360_spu_ctx_alloc(size_t bytes)
{
    static int off = -1;
    if (off < 0) { const char* e = getenv("F360_SPU_CTX_HEAP"); off = e && *e == '1'; }
    if (off) return NULL;
    const uint32_t rounded = ((uint32_t)bytes + 0xFFFFu) & ~0xFFFFu;
    void* got = NULL;
    ctx_lock();
    if (!s_ctx_bytes) s_ctx_bytes = rounded;
    if (rounded == s_ctx_bytes) {
        for (int i = 0; i < F360_SPU_CTX_POOL && !got; i++)
            if (s_ctx_pool[i].p && !s_ctx_pool[i].used) { s_ctx_pool[i].used = 1; got = s_ctx_pool[i].p; }
        for (int i = 0; i < F360_SPU_CTX_POOL && !got; i++)
            if (!s_ctx_pool[i].p) {
                void* p = MmAllocatePhysicalMemoryEx(0, rounded, PAGE_READWRITE | MEM_LARGE_PAGES, 0, UINT32_MAX,
                                                     64u << 10);
                if (!p) break;
                s_ctx_pool[i].p = p;
                s_ctx_pool[i].used = 1;
                got = p;
            }
    }
    ctx_unlock();
    static volatile uint32_t told;
    if (__atomic_fetch_add(&told, 1u, __ATOMIC_RELAXED) < 8u)
        xsdk_log_write("[rehost] an SPU context (%u KB) %s %p", (unsigned)(rounded >> 10),
                       got ? "in 64 KB pages at" : "from the heap: no 64 KB pages,", got);
    return got;
}
int f360_spu_ctx_free(void* p)
{
    int mine = 0;
    ctx_lock();
    for (int i = 0; i < F360_SPU_CTX_POOL; i++)
        if (s_ctx_pool[i].p == p) { s_ctx_pool[i].used = 0; mine = 1; break; }
    ctx_unlock();
    return mine;
}

/* ---- the machine's costs, timed once at the start (hw35) -------------------------------------------------------- */
/* What a timebase read, a fence, a call, a load-hit-store and a memory or page miss cost on this console, so the
 * renderer's profile can be read against them: hw34's walk spent ~0.5-1.4 us a command header and ~79 us a draw, ~30
 * times the PC's, and which of these makes that up was only guessed. Each loop runs on the main thread before the
 * game starts (~0.1 s); the timebase counts 49.875 MHz (20 ns), so each test runs long enough to read it. */
static inline uint32_t mb_tb(void) { uint32_t t; __asm__ volatile("mftb %0" : "=r"(t)); return t; }
static __attribute__((noinline)) uint32_t mb_callee(uint32_t x) { __asm__ volatile("" : "+r"(x)); return x + 1u; }
static double mb_ns(uint32_t ticks, uint32_t n) { return (double)ticks * (1000.0 / 49.875) / (double)n; }
/* A dependent chase through `slots` cache lines of `p` (one line of each 128 bytes, in a shuffled cycle). */
static double mb_chase(uint8_t* p, uint32_t bytes, uint32_t steps)
{
    const uint32_t slots = bytes / 128u;
    uint32_t* idx = (uint32_t*)malloc(slots * sizeof(uint32_t));
    if (!idx) return -1.0;
    for (uint32_t i = 0; i < slots; i++) idx[i] = i;
    uint32_t r = 0x9E3779B9u;
    for (uint32_t i = slots - 1u; i > 0; i--) {   /* Fisher-Yates with an xorshift */
        r ^= r << 13; r ^= r >> 17; r ^= r << 5;
        const uint32_t j = r % (i + 1u), t = idx[i];
        idx[i] = idx[j]; idx[j] = t;
    }
    for (uint32_t i = 0; i < slots; i++)
        *(uint8_t**)(p + (size_t)idx[i] * 128u) = p + (size_t)idx[(i + 1u) % slots] * 128u;
    free(idx);
    uint8_t* q = p;
    for (uint32_t i = 0; i < slots; i++) q = *(uint8_t**)q;   /* warm */
    const uint32_t t0 = mb_tb();
    for (uint32_t i = 0; i < steps; i++) q = *(uint8_t**)q;
    const uint32_t t1 = mb_tb();
    __asm__ volatile("" : : "r"(q));
    return mb_ns(t1 - t0, steps);
}
/* forever360 (hw40): accesses to lines picked at random in `bytes` of `p` (a power of two), ns each. mode 0: each load's
 * value used at once (the renderer's code reads a field and goes on with it); 1: the same with a dcbt 16 accesses
 * ahead; 2: eight loads issued before any is used (how many misses a thread keeps going at once); 3: a store each. */
#define MB_NEXT(r) ((r) = (r) * 1664525u + 1013904223u)
static double mb_scatter(uint8_t* p, uint32_t bytes, uint32_t n, int mode)
{
    const uint32_t mask = bytes / 128u - 1u;
    uint32_t r = 0x2545F491u, ra = r, acc = 0, t0, t1;
    for (int k = 0; k < 16; k++) MB_NEXT(ra);
#define MB_AT(x) (p + (((x) >> 8) & mask) * 128u)
    if (mode == 0) {
        t0 = mb_tb();
        for (uint32_t i = 0; i < n; i++) { MB_NEXT(r); acc = acc * 3u + *(volatile uint32_t*)MB_AT(r); }
        t1 = mb_tb();
    } else if (mode == 1) {
        t0 = mb_tb();
        for (uint32_t i = 0; i < n; i++) {
            MB_NEXT(r); MB_NEXT(ra);
            __asm__ volatile("dcbt 0,%0" :: "r"(MB_AT(ra)));
            acc = acc * 3u + *(volatile uint32_t*)MB_AT(r);
        }
        t1 = mb_tb();
    } else if (mode == 2) {
        t0 = mb_tb();
        for (uint32_t i = 0; i < n; i += 8u) {
            uint32_t v[8];
            for (int k = 0; k < 8; k++) { MB_NEXT(r); v[k] = *(volatile uint32_t*)MB_AT(r); }
            acc = acc * 3u + v[0] + v[1] + v[2] + v[3] + v[4] + v[5] + v[6] + v[7];
        }
        t1 = mb_tb();
    } else {
        t0 = mb_tb();
        for (uint32_t i = 0; i < n; i++) { MB_NEXT(r); *(volatile uint32_t*)MB_AT(r) = i; }
        t1 = mb_tb();
    }
#undef MB_AT
    __asm__ volatile("" : : "r"(acc));
    return mb_ns(t1 - t0, n);
}

/* forever360 (hw40): two threads handing a word back and forth, each on the hardware thread asked for: the round trip
 * in ns, so what passing work between the walk and other threads costs (the same core vs. another core). -1 if one of
 * them never answered within a second. */
typedef struct { uint32_t hw, lead, rounds; double ns; volatile uint32_t* line; } mb_pp_arg;
static int mb_pp_late(uint32_t* guard, uint32_t since)
{
    return !(++*guard & 1023u) && mb_tb() - since > 49875000u;
}
static void* mb_pp_thread(void* arg)
{
    mb_pp_arg* a = (mb_pp_arg*)arg;
    (void)xsdk_thread_move(a->hw);
    volatile uint32_t* x = a->line;
    __atomic_fetch_add(&x[32], 1u, __ATOMIC_SEQ_CST);   /* the ready count, a line (128 bytes) from the word passed */
    uint32_t guard = 0, since = mb_tb();
    while (x[32] < 2u) if (mb_pp_late(&guard, since)) { x[0] = 0xFFFFFFFFu; return NULL; }
    if (a->lead) {
        const uint32_t t0 = mb_tb();
        for (uint32_t i = 0; i < a->rounds; i++) {
            x[0] = 2u * i + 1u;
            guard = 0; since = mb_tb();
            while (x[0] != 2u * i + 2u) if (x[0] == 0xFFFFFFFFu || mb_pp_late(&guard, since)) { x[0] = 0xFFFFFFFFu; return NULL; }
        }
        a->ns = mb_ns(mb_tb() - t0, a->rounds);
        x[0] = 0xFFFFFFFFu;
    } else {
        uint32_t seen = 0;
        for (;;) {
            uint32_t v;
            guard = 0; since = mb_tb();
            while ((v = x[0]) == seen) if (mb_pp_late(&guard, since)) return NULL;
            if (v == 0xFFFFFFFFu) return NULL;
            x[0] = v + 1u;
            seen = v + 1u;
        }
    }
    return NULL;
}
static double mb_pingpong(uint32_t hw_lead, uint32_t hw_other)
{
    static volatile uint32_t line[64] __attribute__((aligned(128)));
    for (int i = 0; i < 64; i++) line[i] = 0;
    mb_pp_arg a = { hw_lead, 1u, 20000u, -1.0, line }, b = { hw_other, 0u, 0u, -1.0, line };
    pthread_t ta, tb;
    if (pthread_create(&tb, NULL, mb_pp_thread, &b)) return -2.0;
    if (pthread_create(&ta, NULL, mb_pp_thread, &a)) { line[0] = 0xFFFFFFFFu; pthread_join(tb, NULL); return -2.0; }
    pthread_join(ta, NULL);
    pthread_join(tb, NULL);
    return a.ns;
}

/* forever360 (hw41): random loads and stores over 8 MB of a thread's own stack (the job workers keep their SPU contexts,
 * a 256 KB local store each, there): which page size the kernel gives stacks. */
static double s_mb_stack[2];
static void* mb_stack_thread(void* arg)
{
    (void)arg;
    uint8_t buf[(8u << 20) + 128u];
    uint8_t* p = (uint8_t*)(((uintptr_t)buf + 127u) & ~(uintptr_t)127u);
    memset(p, 1, 8u << 20);
    s_mb_stack[0] = mb_scatter(p, 8u << 20, 1u << 16, 0);
    s_mb_stack[1] = mb_scatter(p, 8u << 20, 1u << 16, 3);
    __asm__ volatile("" : : "r"(p) : "memory");
    return NULL;
}

void f360_microbench(void)
{
    enum { N = 1u << 16 };
    uint32_t acc = 0, t0, t1;
    t0 = mb_tb(); for (uint32_t i = 0; i < N; i++) acc += mb_tb(); t1 = mb_tb();
    const double ns_tb = mb_ns(t1 - t0, N);
    t0 = mb_tb();
    for (uint32_t i = 0; i < N; i++) { uint32_t h, l; __asm__ volatile("mftbu %0\n\tmftb %1" : "=r"(h), "=r"(l)); acc += h ^ l; }
    t1 = mb_tb();
    const double ns_tb2 = mb_ns(t1 - t0, N);
    t0 = mb_tb(); for (uint32_t i = 0; i < N; i++) __asm__ volatile("sync" ::: "memory"); t1 = mb_tb();
    const double ns_sync = mb_ns(t1 - t0, N);
    t0 = mb_tb(); for (uint32_t i = 0; i < N; i++) __asm__ volatile("lwsync" ::: "memory"); t1 = mb_tb();
    const double ns_lwsync = mb_ns(t1 - t0, N);
    t0 = mb_tb(); for (uint32_t i = 0; i < N; i++) acc = mb_callee(acc); t1 = mb_tb();
    const double ns_call = mb_ns(t1 - t0, N);
    static volatile uint32_t lhs;
    t0 = mb_tb(); for (uint32_t i = 0; i < N; i++) lhs = lhs + 1u; t1 = mb_tb();
    const double ns_lhs = mb_ns(t1 - t0, N);
    t0 = mb_tb(); for (uint32_t i = 0; i < N; i++) acc = acc * 2654435761u + i; t1 = mb_tb();
    const double ns_mul = mb_ns(t1 - t0, N);
    xsdk_log_write("[bench] ns each: mftb %.1f, mftbu+mftb %.1f, sync %.1f, lwsync %.1f, a call %.1f, a store then its "
                   "load (volatile) %.1f, a dependent multiply-add %.1f (%u)", ns_tb, ns_tb2, ns_sync, ns_lwsync, ns_call,
                   ns_lhs, ns_mul, (unsigned)(acc & 1u));
    /* dependent loads: within L1 (16 KB), within L2 (512 KB), past L2 and the TLB's reach in 4 KB pages (8 MB of the
     * heap), and the same 8 MB in 64 KB pages (physical memory) */
    uint8_t* heap = (uint8_t*)malloc(8u << 20);
    double l1 = -1, l2 = -1, m4 = -1, m64 = -1, cp4 = -1, cp64 = -1;
    /* hw40: [0..3] by mb_scatter's mode over 8 MB in 4 KB pages, [4..7] in 64 KB pages; stores in 16 and 512 KB */
    double sc[8] = { -1, -1, -1, -1, -1, -1, -1, -1 }, st16 = -1, st512 = -1, set4 = -1, zero4 = -1;
    if (heap) {
        l1 = mb_chase(heap, 16u << 10, N);
        l2 = mb_chase(heap, 512u << 10, N);
        m4 = mb_chase(heap, 8u << 20, N);
        t0 = mb_tb(); memcpy(heap, heap + (4u << 20), 4u << 20); t1 = mb_tb();
        cp4 = (double)(4u << 20) / (mb_ns(t1 - t0, 1u) / 1e9) / 1048576.0;
        for (int m = 0; m < 4; m++) sc[m] = mb_scatter(heap, 8u << 20, N, m);
        st16 = mb_scatter(heap, 16u << 10, N, 3);
        st512 = mb_scatter(heap, 512u << 10, N, 3);
        t0 = mb_tb(); memset(heap + (4u << 20), (int)(acc & 0x7Fu), 4u << 20); t1 = mb_tb();
        set4 = (double)(4u << 20) / (mb_ns(t1 - t0, 1u) / 1e9) / 1048576.0;
#if defined(__PPC__) || defined(__powerpc__)
        /* each line made zero in the cache, then written: no read of the line from memory first. hw40b: from the first
         * whole 128-byte line of the block: dcbzl zeroes the line an address falls in, and hw40 started at malloc's
         * pointer, whose line holds the block's header (its free() faulted on the console). */
        uint8_t* const z0 = (uint8_t*)(((uintptr_t)heap + 127u) & ~(uintptr_t)127u);
        t0 = mb_tb();
        for (uint8_t* q = z0; q + 128 <= z0 + (4u << 20) - 128; q += 128) {
            __asm__ volatile("dcbzl 0,%0" :: "r"(q) : "memory");
            for (int k = 0; k < 32; k++) ((uint32_t*)q)[k] = (uint32_t)k;
        }
        t1 = mb_tb();
        zero4 = (double)(4u << 20) / (mb_ns(t1 - t0, 1u) / 1e9) / 1048576.0;
#endif
    }
    uint8_t* phys = (uint8_t*)MmAllocatePhysicalMemoryEx(0, 8u << 20, PAGE_READWRITE | MEM_LARGE_PAGES, 0, UINT32_MAX,
                                                         64u << 10);
    if (phys) {
        m64 = mb_chase(phys, 8u << 20, N);
        t0 = mb_tb(); memcpy(phys, phys + (4u << 20), 4u << 20); t1 = mb_tb();
        cp64 = (double)(4u << 20) / (mb_ns(t1 - t0, 1u) / 1e9) / 1048576.0;
        for (int m = 0; m < 4; m++) sc[4 + m] = mb_scatter(phys, 8u << 20, N, m);
        MmFreePhysicalMemory(0, phys);
    }
    free(heap);
    xsdk_log_write("[bench] a dependent load, ns: 16 KB %.1f, 512 KB %.1f, 8 MB in 4 KB pages %.1f, 8 MB in 64 KB pages "
                   "%.1f; memcpy of 4 MB, MB/s: 4 KB pages %.0f, 64 KB pages %.0f", l1, l2, m4, m64, cp4, cp64);
    xsdk_log_write("[bench] random lines in 8 MB, ns each (4 KB pages / 64 KB pages): a load used at once %.1f / %.1f, "
                   "the same with dcbt 16 ahead %.1f / %.1f, eight loads then their use %.1f / %.1f, a store %.1f / %.1f; "
                   "a store to random lines in 16 KB %.1f, in 512 KB %.1f; 4 MB written, MB/s: memset %.0f, "
                   "dcbzl then stores %.0f", sc[0], sc[4], sc[1], sc[5], sc[2], sc[6], sc[3], sc[7], st16, st512, set4,
                   zero4);
    /* hw40: a word handed back and forth (the round trip): hardware threads 2 and 3 share a core, 2 and 4 do not */
    const double pp_core = mb_pingpong(2u, 3u), pp_cross = mb_pingpong(2u, 4u), pp_cross0 = mb_pingpong(2u, 0u);
    xsdk_log_write("[bench] a word handed to another thread and back, ns: hardware threads 2-3 (one core) %.1f, 2-4 %.1f, "
                   "2-0 %.1f", pp_core, pp_cross, pp_cross0);
    /* hw41: a thread's stack (9 MB asked for), and 8 MB of virtual memory asked for in 64 KB pages (MEM_LARGE_PAGES):
     * whether the kernel gives either, and what random accesses cost there, against the heap's and physical memory's
     * lines above (4 KB pages: a load ~300 ns, a store ~130; 64 KB pages ~190 and ~30). */
    {
        s_mb_stack[0] = s_mb_stack[1] = -1.0;
        pthread_attr_t at;
        pthread_t th;
        pthread_attr_init(&at);
        pthread_attr_setstacksize(&at, 9u << 20);
        const int rc = pthread_create(&th, &at, mb_stack_thread, NULL);
        pthread_attr_destroy(&at);
        if (!rc) pthread_join(th, NULL);
        void* base = NULL;
        uint32_t size = 8u << 20;
        const NTSTATUS st = NtAllocateVirtualMemory(&base, &size, MEM_RESERVE | MEM_COMMIT | MEM_LARGE_PAGES,
                                                    PAGE_READWRITE, 0);
        double lp[2] = { -1.0, -1.0 };
        if (NT_SUCCESS(st) && base) {
            lp[0] = mb_scatter((uint8_t*)base, 8u << 20, 1u << 16, 0);
            lp[1] = mb_scatter((uint8_t*)base, 8u << 20, 1u << 16, 3);
            uint32_t z = 0;
            (void)NtFreeVirtualMemory(&base, &z, MEM_RELEASE, 0);
        }
        xsdk_log_write("[bench] random lines in 8 MB, ns (a load used at once / a store): a thread's stack (create %d) "
                       "%.1f / %.1f; virtual memory asked for in 64 KB pages (status 0x%08X, at %p) %.1f / %.1f", rc,
                       s_mb_stack[0], s_mb_stack[1], (unsigned)st, base, lp[0], lp[1]);
    }
}

/* ---- CPU faults ---------------------------------------------------------------------------------------------- */
/* xsdk has no fault handler; docs/HARDWARE.md, "How the kernel hands a title its faults, milestone 40's probe":
 * RtlSetVectoredExceptionHandler (xboxkrnl 0x36D), given the handler as both arguments, has the kernel call it on
 * the faulting thread with r3 pointing to { record, context }. The record is Windows' EXCEPTION_RECORD (code, flags,
 * nested record, address, parameter count, parameters); the context holds IAR at 0x08, LR at 0x0C, CTR at 0x10 and
 * r0-r31 as doublewords from 0x18. XamLoaderTerminateTitle from the handler went back to the dashboard in about 2 s.
 * A stack overflow can't be caught: the kernel puts the record on the overflowed stack. */
enum { RH_ORDINAL_SET_HANDLER = 0x36D, RH_CONTINUE_SEARCH = 0 };
typedef uint32_t (*rh_set_handler_fn)(uint32_t first, uint32_t handler);
static volatile uint32_t s_in_fault;

static uint32_t rd32(uint32_t a) { return *(volatile const uint32_t*)(uintptr_t)a; }
static uint32_t gpr_low(uint32_t ctx, unsigned r) { return rd32(ctx + 0x18 + 8 * r + 4); }
/* An address in a mapped range we can read without faulting again: the guest's and the stacks'. */
static int readable(uint32_t a) { return a >= 0x00070000u && a < 0x7FFF0000u && !(a & 3); }

/* Guest memory the runtime touches at a fixed address nobody reserved, or reserved and never committed, is committed
 * where it faults, 64 KB at a time, and the instruction runs again (the probe resumed 13 faults in a run by returning
 * -1). hw03 stopped on the first of these, cellGcmInit's context at 0x0F800000 (ppu_sysprx.cpp gcm_guest_alloc);
 * k_ranges now reserves the ones known, and each one found here is logged so it can join them. Never in xsdk's own
 * heap (0x01000000 + its cap), which is committed and would never fault anyway, nor outside the guest's window. */
enum { RH_CONTINUE_EXECUTION = -1, RH_DEMAND_CHUNK = 0x10000 };
static volatile uint32_t s_demand_commits;

/* The page's state from NtQueryVirtualMemory (our reservations answer it): 1 committed, 0 not, -1 unknown. */
static int page_committed(uint32_t a)
{
    MEMORY_BASIC_INFORMATION mbi;
    memset(&mbi, 0, sizeof mbi);
    if (!NT_SUCCESS(NtQueryVirtualMemory(a & ~0xFFFu, &mbi, 0))) return -1;
    return mbi.state == MEM_COMMIT;
}

static int commit_chunk(uint32_t a);
static volatile uint32_t s_straddles;

/* 1: committed where `a` faulted. 2: the page was committed already; a fault at a committed address is an access that
 * reaches past the page's end into the next page, uncommitted (an unaligned load or store across it reports its first
 * byte), so the chunk after is committed too, or another thread's commit got there first and the access simply runs
 * again. 0: not ours.
 * hw27 (2026-11-26): hw24, hw25 and hw26 each stopped in play with the demand commits climbing ~80,000 a second from
 * that moment (hw26: 2,406 at 109 s, 52,343 at 110 s, 2.4 million by 152 s) and free memory flat: one access faulting
 * forever, every commit "succeeding" on a page that was already there. */
static int demand_commit(uint32_t a)
{
    const uint32_t heap_end = 0x01000000u + xsdk_heap_reserve_limit;
    if (a < 0x00070000u || a >= 0x2FFF0000u || (a >= 0x01000000u && a < heap_end)) return 0;
    if (j360_pager_managed(a)) return 0;   /* journey360: j360_pager_fault had it, and there was no memory */
    if (page_committed(a) == 1) {
        const uint32_t next = (a | 0xFFFu) + 1u;
        if ((a & 0xFFFu) >= 0xF80u && next < 0x2FFF0000u && !(next >= 0x01000000u && next < heap_end) &&
            page_committed(next) == 0 && commit_chunk(next)) {
            __atomic_fetch_add(&s_straddles, 1, __ATOMIC_RELAXED);
            return 3;
        }
        return 2;
    }
    return commit_chunk(a);
}

static int commit_chunk(uint32_t a)
{
    {   /* hw42: a commit over pages the draw engine's write tracking protected would make them writable behind its back */
        extern void rsx_wt_unprotect_range(uint32_t ea, uint32_t bytes);
        rsx_wt_unprotect_range(a & ~(uint32_t)(RH_DEMAND_CHUNK - 1), RH_DEMAND_CHUNK); }
    void* base = (void*)(uintptr_t)(a & ~(uint32_t)(RH_DEMAND_CHUNK - 1));
    uint32_t size = RH_DEMAND_CHUNK;
    if (rh_large_at(a))   /* hw53: a 64 KB page; no 4 KB fallback in a large reservation */
        return NT_SUCCESS(NtAllocateVirtualMemory(&base, &size, MEM_COMMIT | MEM_LARGE_PAGES, PAGE_READWRITE, 0));
    NTSTATUS st = NtAllocateVirtualMemory(&base, &size, MEM_COMMIT, PAGE_READWRITE, 0);
    if (!NT_SUCCESS(st)) {
        base = (void*)(uintptr_t)(a & ~(uint32_t)(RH_DEMAND_CHUNK - 1));
        size = RH_DEMAND_CHUNK;
        st = NtAllocateVirtualMemory(&base, &size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE, 0);
    }
    if (!NT_SUCCESS(st)) {   /* part of the chunk belongs to another reservation: the page alone */
        base = (void*)(uintptr_t)(a & ~0xFFFu);
        size = 0x1000u;
        st = NtAllocateVirtualMemory(&base, &size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE, 0);
    }
    return NT_SUCCESS(st);
}

volatile uint32_t g_f360_exc_passed, g_f360_exc_code, g_f360_exc_iar, g_f360_demand_commits;

/* The exceptions that are a fault of the title's: what the probe raised (an access, a misaligned store into
 * write-combined memory, an illegal instruction), the rest of their kind, and a stack overflow. */
static int is_fault_code(uint32_t code)
{
    switch (code) {
    case 0xC0000005u: case 0xC000001Du: case 0xC0000096u: case 0x80000002u: case 0x80000001u:
    case 0xC0000094u: case 0xC0000095u: case 0xC00000FDu: case 0xC0000025u: case 0xC0000026u:
        return 1;
    default:
        return code >= 0xC000008Cu && code <= 0xC0000093u;   /* floating point */
    }
}

/* Anything but the kernel's and XAM's code, 0x80000000-0x81FFFFFF, which raise exceptions of their own that their own
 * handlers expect to take. The title's code is the XEX image from 0x82000000 (xsdk, vulkan4xenon, the runtime, the
 * re-hosted game's pool); an address below the kernel is the title's too: a call through a null or stray pointer
 * (a Vulkan command vulkan4xenon lacks is a null, azahar360 vk13) faults at its target. */
static int in_title_code(uint32_t iar) { return iar < 0x80000000u || iar >= 0x82000000u; }

/* hw27: the same instruction faulting on the same address this many times in a row, every commit succeeding, is a loop
 * (hw24-hw26's stops): it is reported in full and the title ends, as for any other fault, instead of spinning. Two
 * threads racing for one chunk repeat once or twice. */
enum { RH_FAULT_LOOP = 4096 };
static volatile uint32_t s_loop_iar, s_loop_addr, s_loop_n, s_loop_said;

static void page_report(const char* what, uint32_t a)
{
    MEMORY_BASIC_INFORMATION mbi;
    memset(&mbi, 0, sizeof mbi);
    const NTSTATUS st = NtQueryVirtualMemory(a & ~0xFFFu, &mbi, 0);
    xsdk_log_write("[fault] %s page %08X: query 0x%08X, base %08X allocation %08X (protect %X) size %X state %X "
                   "protect %X type %X; MmQueryAddressProtect %X", what, (unsigned)(a & ~0xFFFu), (unsigned)st,
                   (unsigned)mbi.base_address, (unsigned)mbi.allocation_base, (unsigned)mbi.allocation_protect,
                   (unsigned)mbi.region_size, (unsigned)mbi.state, (unsigned)mbi.protect, (unsigned)mbi.type,
                   (unsigned)MmQueryAddressProtect(a & ~0xFFFu));
}

/* A demand commit's outcome for an access violation at iar on p1 (the kernel's or the title's): 1 resumed, 0 a loop
 * that has been reported (the caller ends the title). */
static int demand_resume(uint32_t ctx, uint32_t iar, uint32_t lr, uint32_t p0, uint32_t p1, int kernel, int got)
{
    __atomic_fetch_add(&g_f360_demand_commits, 1, __ATOMIC_RELAXED);
    if (got == 3 && s_straddles <= 16)
        xsdk_log_write("[fault] an access across a page's end: a %s %08X at %08X (guest %08X), lr %08X (guest %08X); "
                       "committed the next page's 64 KB", p0 ? "write to" : "read of", (unsigned)p1, (unsigned)iar,
                       (unsigned)rh_guest_code(iar), (unsigned)lr, (unsigned)rh_guest_code(lr));
    if (iar != s_loop_iar || p1 != s_loop_addr) {
        s_loop_iar = iar;
        s_loop_addr = p1;
        s_loop_n = 0;
        return 1;
    }
    if (++s_loop_n < RH_FAULT_LOOP) return 1;
    s_loop_n = RH_FAULT_LOOP;   /* this access stays a loop: not resumed again */
    if (__atomic_exchange_n(&s_loop_said, 1, __ATOMIC_ACQUIRE)) return 0;
    uint32_t insn = 0;
    if ((iar >= 0x82000000u && iar < 0x90000000u) || readable(iar)) insn = rd32(iar);   /* not the kernel's own */
    xsdk_log_write("[fault] a loop: a %s %08X at %08X (guest %08X, %s, instruction %08X) faulted %u times running, "
                   "each commit succeeding; lr %08X (guest %08X), hardware thread %u, r1 %08X", p0 ? "write to" : "read of",
                   (unsigned)p1, (unsigned)iar, (unsigned)rh_guest_code(iar), kernel ? "the kernel's" : "the title's",
                   (unsigned)insn, (unsigned)RH_FAULT_LOOP, (unsigned)lr, (unsigned)rh_guest_code(lr),
                   (unsigned)xsdk_thread_hardware_thread(), (unsigned)gpr_low(ctx, 1));
    xsdk_log_write("[fault] r3 %08X r4 %08X r5 %08X r6 %08X r7 %08X r8 %08X r9 %08X r10 %08X r11 %08X r12 %08X",
                   (unsigned)gpr_low(ctx, 3), (unsigned)gpr_low(ctx, 4), (unsigned)gpr_low(ctx, 5),
                   (unsigned)gpr_low(ctx, 6), (unsigned)gpr_low(ctx, 7), (unsigned)gpr_low(ctx, 8),
                   (unsigned)gpr_low(ctx, 9), (unsigned)gpr_low(ctx, 10), (unsigned)gpr_low(ctx, 11),
                   (unsigned)gpr_low(ctx, 12));
    page_report("its", p1);
    page_report("the next", (p1 | 0xFFFu) + 1u);
    return 0;
}

static int32_t rh_fault_handler(uint32_t first, uint32_t second, uint32_t third, uint32_t fourth)
{
    (void)second; (void)third; (void)fourth;
    const uint32_t rec = rd32(first), ctx = rd32(first + 4);
    const uint32_t code = rd32(rec), at = rd32(rec + 12), nparams = rd32(rec + 16);
    const uint32_t p0 = nparams > 0 ? rd32(rec + 20) : 0, p1 = nparams > 1 ? rd32(rec + 24) : 0;
    /* hw42: a write to a page the draw engine's write tracking protected (rsx_draw_engine.c rsx_wt_fault): writable
     * again and the instruction run again, on any thread, the kernel's writes to a guest buffer too */
    if (code == 0xC0000005u && nparams > 1 && (p0 || s_wt_na || j360_pager_managed(p1) ||
                                               (s_wt_test_page && p1 - s_wt_test_page < s_wt_test_bytes))) {
        extern int rsx_wt_fault_rw(uint32_t ea, int write);   /* hw47: reads too, for inaccessible pages */
        /* hw43: f360_wt_init's self-test (hw45: a read too, for an inaccessible page) */
        if (s_wt_test_page && p1 - s_wt_test_page < s_wt_test_bytes) {
            if (s_wt_test_release) {   /* journey360: wt_release_test */
                if (++s_wt_test_faults <= 3u && f360_wt_recommit(p1) == 0) return RH_CONTINUE_EXECUTION;
                s_wt_test_skips++;
                *(volatile uint32_t*)(uintptr_t)(ctx + 0x08) = rd32(ctx + 0x08) + 4u;
                return RH_CONTINUE_EXECUTION;
            }
            /* hw44: the variant's whole region made writable and the store run again; a store faulting a fourth time
             * in one variant, or one whose page can't be made writable, is stepped over (never the title's end) */
            if (++s_wt_test_faults <= 3u && f360_wt_protect(s_wt_test_page, s_wt_test_bytes, 0) == 0)
                return RH_CONTINUE_EXECUTION;
            s_wt_test_skips++;
            *(volatile uint32_t*)(uintptr_t)(ctx + 0x08) = rd32(ctx + 0x08) + 4u;
            return RH_CONTINUE_EXECUTION;
        }
        if (j360_pager_managed(p1)) {   /* journey360: the block opened, committed or unpacked first (j360_pager.c) */
            uint32_t next = 0;
            const int r = j360_pager_fault(p1, &next);
            if (r == 1) return RH_CONTINUE_EXECUTION;
            if (r == 2 && rsx_wt_fault_rw(next, p0 != 0)) return RH_CONTINUE_EXECUTION;
            if (r == 3 && demand_resume(ctx, rd32(ctx + 0x08), rd32(ctx + 0x0C), p0, p1,
                                        !in_title_code(rd32(ctx + 0x08)), 2)) return RH_CONTINUE_EXECUTION;
        }
        if ((p0 || s_wt_na) && rsx_wt_fault_rw(p1, p0 != 0)) return RH_CONTINUE_EXECUTION;
        if (j360_pager_rescue(p1)) return RH_CONTINUE_EXECUTION;
    }
    const uint32_t iar = rd32(ctx + 0x08), lr = rd32(ctx + 0x0C), r1 = gpr_low(ctx, 1);
    /* hw09 (2026-11-20): the handler is the whole title's, and it ended the title for any exception at all, on any
     * thread, logging first. An exception the kernel or XAM raises for itself (a probe of a buffer, a thread's name, a
     * debug print) is theirs to take: logging there can re-enter the log's own write, and ending the title from inside
     * a kernel call can stop the console. Those are counted for the watch and passed on, untouched. */
    if (!is_fault_code(code) || !in_title_code(iar)) {
        int got = 0;
        if (code == 0xC0000005u && nparams > 1 && (got = demand_commit(p1)) != 0) {   /* the kernel writing a guest buffer */
            if (demand_resume(ctx, iar, lr, p0, p1, 1, got)) return RH_CONTINUE_EXECUTION;
            /* a loop in the kernel's own access: passed on to the kernel's handler, which fails the call */
            return RH_CONTINUE_SEARCH;
        }
        __atomic_fetch_add(&g_f360_exc_passed, 1, __ATOMIC_RELAXED);
        g_f360_exc_code = code;
        g_f360_exc_iar = iar;
        return RH_CONTINUE_SEARCH;
    }
    int got = 0;
    if (code == 0xC0000005u && nparams > 1 && !s_in_fault && (got = demand_commit(p1)) != 0) {
        if (got == 1 && __atomic_fetch_add(&s_demand_commits, 1, __ATOMIC_RELAXED) < 48)
            xsdk_log_write("[fault] committed 0x%08X +64 KB on demand: a %s %08X at %08X (guest %08X), lr %08X "
                           "(guest %08X)", (unsigned)(p1 & ~(uint32_t)(RH_DEMAND_CHUNK - 1)), p0 ? "write to" : "read of",
                           (unsigned)p1, (unsigned)iar, (unsigned)rh_guest_code(iar), (unsigned)lr,
                           (unsigned)rh_guest_code(lr));
        if (demand_resume(ctx, iar, lr, p0, p1, 0, got)) return RH_CONTINUE_EXECUTION;
        /* the loop is reported: on to the report below, which ends the title */
    }
    if (__atomic_exchange_n(&s_in_fault, 1, __ATOMIC_ACQUIRE)) return RH_CONTINUE_SEARCH;   /* one report */
    xsdk_log_write("[fault] code %08X at %08X (guest %08X) on hardware thread %u; %s %08X", (unsigned)code,
                   (unsigned)iar, (unsigned)rh_guest_code(iar), (unsigned)xsdk_thread_hardware_thread(),
                   code == 0xC0000005u ? (p0 ? "write to" : "read of") : "parameter", (unsigned)(nparams > 1 ? p1 : p0));
    (void)at;
    xsdk_log_write("[fault] lr %08X (guest %08X) r1 %08X r2 %08X r3 %08X r4 %08X r5 %08X r9 %08X r11 %08X r12 %08X",
                   (unsigned)lr, (unsigned)rh_guest_code(lr), (unsigned)r1, (unsigned)gpr_low(ctx, 2),
                   (unsigned)gpr_low(ctx, 3), (unsigned)gpr_low(ctx, 4), (unsigned)gpr_low(ctx, 5),
                   (unsigned)gpr_low(ctx, 9), (unsigned)gpr_low(ctx, 11), (unsigned)gpr_low(ctx, 12));
    /* The back chain: guest frames keep it as a doubleword at 0 and the caller's LR at 16 (the PS3's 64-bit ABI);
     * xsdk's own frames keep their return address 4 bytes in. Both are printed; whichever is code says. */
    uint32_t frame = r1;
    for (unsigned i = 0; i < 12 && readable(frame); i++) {
        /* xsdk's 32-bit frames keep the back chain as a word at 0 (stwu); the guest's as a doubleword, whose high
         * word is 0 here, so its low word at 4 is the link. hw04's walk read 4 alone and printed nothing. */
        uint32_t next = rd32(frame);
        if (!next) next = rd32(frame + 4);
        /* Stacks are committed whole; a link more than 256 KB on is no frame of this stack, and reading it could
         * fault again here, before the title is ended. */
        if (!readable(next) || next <= frame || next - frame > 0x40000u) break;
        const uint32_t lr64 = rd32(next + 20), lr32 = rd32(next + 4);
        xsdk_log_write("[fault] frame %u %08X: +16 %08X (guest %08X), +4 %08X (guest %08X)", i, (unsigned)next,
                       (unsigned)lr64, (unsigned)rh_guest_code(lr64), (unsigned)lr32, (unsigned)rh_guest_code(lr32));
        frame = next;
    }
    xsdk_log_write("[fault] ending the title (XamLoaderTerminateTitle)");
    xsdk_log_flush();   /* hw33: the report out of the log's ring (xsdk patch 0008) before the title ends */
    XamLoaderTerminateTitle();
    return RH_CONTINUE_SEARCH;
}

void rh_install_fault_handler(void)
{
    HANDLE kernel = 0;
    void* set = NULL;
    const uint32_t err = XexGetModuleHandle("xboxkrnl.exe", &kernel);
    if (err != 0 || XexGetProcedureAddress(kernel, RH_ORDINAL_SET_HANDLER, &set) < 0 || !set) {
        xsdk_log_write("[fault] no RtlSetVectoredExceptionHandler (0x%08X): faults stay silent", (unsigned)err);
        return;
    }
    const uint32_t h = (uint32_t)(uintptr_t)rh_fault_handler;
    const uint32_t r = ((rh_set_handler_fn)set)(h, h);
    xsdk_log_write("[fault] handler set: RtlSetVectoredExceptionHandler returned %08X", (unsigned)r);
}
