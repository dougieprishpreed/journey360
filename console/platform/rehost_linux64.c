/* forever360 re-host platform layer: ppc64 BE Linux test host (qemu-ppc64). Guest memory is mapped at its own
 * addresses below 4 GB; the code pool is an executable mapping there too. */
#include "rehost.h"
#include "j360_pager.h"
#include "vm.h"

#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000
#endif

int rh_map_fixed(uint32_t addr, uint32_t size)
{
    void* p = mmap((void*)(uintptr_t)addr, size, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0);
    if (p == MAP_FAILED || p != (void*)(uintptr_t)addr) {
        fprintf(stderr, "[rehost] cannot map 0x%08X +0x%X\n", addr, size);
        return -1;
    }
    return 0;
}

/* Below 4 GB (descriptors hold 32-bit code words) and clear of the guest regions and of this executable. */
#define RH_POOL_ADDR 0x3C000000u

void* rh_code_pool(size_t bytes, size_t* got)
{
    bytes = (bytes + 0xFFFFu) & ~(size_t)0xFFFFu;
    void* p = mmap((void*)(uintptr_t)RH_POOL_ADDR, bytes, PROT_READ | PROT_WRITE | PROT_EXEC,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (p == MAP_FAILED) return NULL;
    *got = bytes;
    return p;
}

void rh_code_flush(void* p, size_t bytes) { __builtin___clear_cache((char*)p, (char*)p + bytes); }
/* forever360 (hw42): no write tracking on the test host (it runs no draw engine).
 * journey360 (sixth console boot): J360_WT_TEST=1 tracks as the console does, for a run with the engine
 * (RSX_REPLAY_CAPTURE): RSX local memory's pages made inaccessible (mprotect), a fault on any access taken by
 * rsx_wt_fault_rw, and a texture's pages given back (rsx_draw_engine.c eng_tex_release) zeroed as the console's
 * decommit leaves them, so a run shows what game code touches after a texture's upload and what it reads there. */
static int s_wt_test = -1;
static int wt_test(void)
{
    if (s_wt_test < 0) { const char* e = getenv("J360_WT_TEST"); s_wt_test = e && *e == '1'; }
    return s_wt_test;
}
enum { RSX_LO = VM_RSX_LOCAL_BASE, RSX_HI = VM_RSX_LOCAL_BASE + 0x0DA00000u };   /* tracked, as the console's window */
static struct sigaction s_wt_old;
static int s_wt_ready;
static void wt_segv(int sig, siginfo_t* si, void* uc)
{
    extern int rsx_wt_fault_rw(uint32_t ea, int write);
    const uintptr_t a = (uintptr_t)si->si_addr;
    if (a < 0x100000000ull && j360_pager_managed((uint32_t)a)) {   /* as rehost_xsdk.c rh_fault_handler */
        static volatile uint32_t last, again;
        uint32_t next = 0;
        const int r = j360_pager_fault((uint32_t)a, &next);
        if (r == 1) return;
        if (r == 2 && rsx_wt_fault_rw(next, 1)) return;
        if (r == 3) {
            if (last != (uint32_t)a) { last = (uint32_t)a; again = 0; }
            if (++again < 4096u) return;
        }
    }
    if (a >= RSX_LO && a < RSX_HI && rsx_wt_fault_rw((uint32_t)a, 1)) return;   /* ours: run it again */
    if (a < 0x100000000ull && j360_pager_rescue((uint32_t)a)) return;
    (void)sig; (void)uc;
    sigaction(SIGSEGV, &s_wt_old, NULL);   /* not ours: the default again, and the access faults into it */
}
static int wt_handler(void)
{
    if (s_wt_ready) return 0;
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = wt_segv;
    sa.sa_flags = SA_SIGINFO | SA_NODEFER;
    sigemptyset(&sa.sa_mask);
    if (sigaction(SIGSEGV, &sa, &s_wt_old) != 0) return -1;
    s_wt_ready = 1;
    return 0;
}
int f360_wt_init(uint32_t* lo, uint32_t* hi)
{
    if (!wt_test() || wt_handler() != 0) return -1;
    *lo = RSX_LO;   /* RSX local memory, as the console's window (rehost_xsdk.c f360_wt_init) */
    *hi = RSX_HI;
    fprintf(stderr, "[wt] test host: write tracking by inaccessible pages over 0x%08X-0x%08X (J360_WT_TEST)\n", *lo, *hi);
    return 0;
}

/* ---- journey360 (2026-12-29): the pager's operations (rehost/j360_pager.c) on the test host, for a run with
 * J360_PAGER_BUDGET=<MB>: the guest memory the console has room for. "Free" is what is left of it, so the pager works
 * here as it does there; J360_PAGER_SCALE=<n> stretches its waits to this host's speed. A closed block is read and a
 * dropped one filled through /proc/self/mem, which goes past page protection: no other thread can see it half done. */
static int s_mem_fd = -1;
/* J360_PAGER_FAIL=<percent>: that many of each operation fail, as the console's might (a stop missed, no memory) */
static int s_fail_pc;
static int fails(void)
{
    static volatile uint32_t n = 12345;
    if (!s_fail_pc) return 0;
    const uint32_t v = __atomic_add_fetch(&n, 0x9E3779B9u, __ATOMIC_RELAXED);
    return (int)((v ^ v >> 15) * 2654435761u >> 16) % 100 < s_fail_pc;
}
static unsigned s_budget_mb;
static uint32_t s_low_kb;
int pgr_op_protect(uint32_t ea, uint32_t bytes, int noaccess)
{
    return mprotect((void*)(uintptr_t)ea, bytes, noaccess ? PROT_NONE : PROT_READ | PROT_WRITE);
}
static int pgr_runs(uint32_t ea, uint32_t pages, int noaccess)
{
    int r = 0;
    for (uint32_t p = 0; p < 16; p++) if ((pages >> p) & 1) r |= pgr_op_protect(ea + (p << 12), 0x1000u, noaccess);
    return r;
}
int pgr_op_commit(uint32_t ea) { return pgr_op_free_mb() && !fails() ? pgr_op_protect(ea, 0x10000u, 0) : -1; }
int pgr_op_close(uint32_t ea) { return fails() ? -1 : pgr_op_protect(ea, 0x10000u, 1); }
int pgr_op_open(uint32_t ea, uint32_t closed) { return pgr_runs(ea, ~closed & 0xFFFFu, 0); }
int pgr_op_take(uint32_t ea, void* to) { return !fails() && pread(s_mem_fd, to, 0x10000u, (off_t)ea) == 0x10000 ? 0 : -1; }
int pgr_op_drop(uint32_t ea)
{
    if (fails()) return -1;
    return pgr_op_protect(ea, 0x10000u, 1) || madvise((void*)(uintptr_t)ea, 0x10000u, MADV_DONTNEED) ? -1 : 0;
}
int pgr_op_fill(uint32_t ea, const void* from, uint32_t closed)
{
    if (!pgr_op_free_mb() || fails()) return -1;
    if (from && pwrite(s_mem_fd, from, 0x10000u, (off_t)ea) != 0x10000) return -1;
    return pgr_op_open(ea, closed);
}
static uint8_t* s_store_at;
uint8_t* pgr_op_store(uint32_t bytes)
{
    void* p = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    return s_store_at = p == MAP_FAILED ? NULL : (uint8_t*)p;
}
int pgr_op_store_commit(uint32_t off, int on) { return fails() ? -1 : on ? 0 : madvise(s_store_at + off, 0x10000u, MADV_DONTNEED); }
uint32_t pgr_op_free_mb(void)
{
    const uint32_t kb = j360_pager_resident_kb(), all = s_budget_mb << 10;
    const uint32_t left = kb < all ? all - kb : 0;
    if (left < s_low_kb) s_low_kb = left;
    return left >> 10;
}
uint32_t pgr_op_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint32_t)((uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u);
}
void pgr_op_sleep(unsigned ms) { const struct timespec t = { 0, (long)ms * 1000000L }; nanosleep(&t, NULL); }
void pgr_op_log(const char* line) { fprintf(stderr, "%s\n", line); }
/* pgr_op_thread: platform/j360_sched.c */
unsigned pgr_op_stats(char* to, unsigned bytes)
{
    return (unsigned)snprintf(to, bytes, "; the budget %u MB, %.1f MB left at least", s_budget_mb, s_low_kb / 1024.0);
}
/* vm.h vm_commit: 1 when these are the pager's blocks (committed, and left alone a while: the kernel may write them) */
int rh_host_commit(uint32_t ea, uint32_t bytes)
{
    if (!s_budget_mb || !bytes || !j360_pager_managed(ea) || !j360_pager_managed(ea + bytes - 1u)) return 0;
    if (j360_pager_commit(ea, bytes) != 0) { fprintf(stderr, "[pager] commit 0x%08X +0x%X: no memory\n", ea, bytes); return 0; }
    j360_pager_pin(ea, bytes);
    return 1;
}
void rh_host_pager_init(void)
{
    const char* const e = getenv("J360_PAGER_BUDGET");
    if (!e || atoi(e) <= 0) return;
    s_budget_mb = (unsigned)atoi(e);
    s_low_kb = s_budget_mb << 10;
    s_mem_fd = open("/proc/self/mem", O_RDWR);
    if (s_mem_fd < 0 || wt_handler() != 0) { fprintf(stderr, "[pager] off: no /proc/self/mem or handler\n"); return; }
    static const uint32_t r[3][2] = { { 0x00070000u, 0x01000000u }, { 0x10000000u, 0x1D7F0000u },
                                      { VM_RSX_LOCAL_BASE, VM_RSX_LOCAL_BASE + 0x0F900000u } };
    for (unsigned i = 0; i < 3; i++) {
        j360_pager_range(r[i][0], r[i][1], i == 0);
        if (i && mprotect((void*)(uintptr_t)r[i][0], r[i][1] - r[i][0], PROT_NONE) != 0) { fprintf(stderr, "[pager] mprotect\n"); _exit(1); }
    }
    if (j360_pager_store() != 0) return;
    int ok = 1;
    for (unsigned k = 1; k < 3; k++) {
        volatile uint32_t* const w = (volatile uint32_t*)(uintptr_t)r[k][0];
        for (uint32_t i = 0; i < 0x4000u; i++) w[i] = i * 2654435761u >> (i & 1 ? 24 : 12);
        const int c = j360_pager_check(r[k][0]);
        uint32_t bad = 0;
        for (uint32_t i = 0; i < 0x4000u; i++) bad += w[i] != i * 2654435761u >> (i & 1 ? 24 : 12);
        fprintf(stderr, "[pager] self-test at 0x%08X: %d, %u words wrong\n", r[k][0], c, bad);
        ok &= c == 0 && !bad;
        j360_pager_free(r[k][0], 0x10000u);
    }
    {   const char* const f = getenv("J360_PAGER_FAIL");
        s_fail_pc = f ? atoi(f) : 0; }
    if (ok) (void)j360_pager_start();
}
int f360_wt_protect(uint32_t ea, uint32_t bytes, int readonly)
{
    if (j360_pager_managed(ea)) return j360_pager_protect(ea, bytes, readonly);
    return mprotect((void*)(uintptr_t)ea, bytes, readonly ? PROT_NONE : PROT_READ | PROT_WRITE) == 0 ? 0 : -1;
}
int f360_wt_noaccess(void) { return wt_test(); }
int f360_wt_release(uint32_t ea, uint32_t bytes)
{
    if (!wt_test() || j360_pager_on() || (ea & 0xFFFu) || (bytes & 0xFFFu) || !bytes) return -1;
    void* p = (void*)(uintptr_t)ea;
    if (mprotect(p, bytes, PROT_READ | PROT_WRITE) != 0) return -1;
    memset(p, 0, bytes);   /* the bytes gone, as the console's decommit */
    return mprotect(p, bytes, PROT_NONE) == 0 ? 0 : -1;
}
int f360_wt_recommit(uint32_t ea) { (void)ea; return wt_test() ? 0 : -1; }   /* zero already; the caller opens it */

static uint32_t rd(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static void wr(uint8_t* p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }

/* lvlx vD,rA,rB (Cell VMX: the bytes from EA to the end of its 16-byte block, left-justified, zero-filled) is not
 * in qemu's POWER models. Each one becomes `b tramp`, and the trampoline does it with standard VMX:
 *   vD = vperm(lvx(EA), zero, lvsl(EA))
 * on two temporaries saved below the 288 bytes under r1 that leaf functions use without a frame (the PS3 ABI's
 * register save area), with r11/r12 saved too, and returns to the next instruction. A 416-byte frame put the
 * vectors at r1-288 and r1-272, where a leaf function keeps r14-r17.
 * lvrx (the block's bytes before EA, right-justified) the same way: vD = vperm(zero, lvx(EA), lvsl(EA)).
 * Journey: 2,652 lvlx and 280 lvrx in .text, no stvlx or stvrx. */
enum { LVLX_WORDS = 24 };

size_t rh_platform_patch(uint8_t* code, uint32_t code_va, uint32_t code_size, intptr_t delta, uint8_t* extra,
                         size_t extra_size)
{
    (void)delta;
    size_t used = 0;
    unsigned n = 0;
    for (uint32_t off = 0; off + 4 <= code_size; off += 4) {
        const uint32_t w = rd(code + off);
        const uint32_t xo = (w >> 1) & 1023;
        if (w >> 26 != 31 || (xo != 519 && xo != 775 && xo != 551 && xo != 807)) continue;   /* lvlx[l], lvrx[l] */
        const int right = xo == 551 || xo == 807;
        if (used + LVLX_WORDS * 4 > extra_size) { fprintf(stderr, "[rehost] lvlx trampolines: out of room\n"); break; }
        const uint32_t vd = (w >> 21) & 31, ra = (w >> 16) & 31, rb = (w >> 11) & 31;
        uint32_t t1 = 29, t2 = 30;                       /* temporaries other than vD */
        if (vd == t1 || vd == t2) { t1 = 31; t2 = vd == 29 ? 30 : 29; }
        uint8_t* t = extra + used;
        uint32_t k = 0;
        wr(t + 4 * k++, 0xF821FE41u);                                  /* stdu r1,-448(r1) */
        wr(t + 4 * k++, 0xF9610070u);                                  /* std r11,112(r1) */
        wr(t + 4 * k++, 0xF9810078u);                                  /* std r12,120(r1) */
        if (ra == 0) wr(t + 4 * k++, 0x7C000378u | rb << 21 | 12 << 16 | rb << 11);    /* or r12,rB,rB */
        else wr(t + 4 * k++, 0x7C000214u | 12 << 21 | ra << 16 | rb << 11);           /* add r12,rA,rB */
        const unsigned r1s = (ra == 1) + (rb == 1);       /* the EA used the caller's r1, now 448 lower */
        for (unsigned i = 0; i < r1s; i++) wr(t + 4 * k++, 0x398C01C0u);               /* addi r12,r12,448 */
        wr(t + 4 * k++, 0x39610080u);                                  /* addi r11,r1,128 */
        wr(t + 4 * k++, 0x7C0001CEu | t1 << 21 | 11 << 11);            /* stvx t1,0,r11 */
        wr(t + 4 * k++, 0x39610090u);                                  /* addi r11,r1,144 */
        wr(t + 4 * k++, 0x7C0001CEu | t2 << 21 | 11 << 11);            /* stvx t2,0,r11 */
        wr(t + 4 * k++, 0x7C00000Cu | t2 << 21 | 12 << 11);            /* lvsl t2,0,r12 */
        wr(t + 4 * k++, 0x100004C4u | t1 << 21 | t1 << 16 | t1 << 11); /* vxor t1,t1,t1 */
        wr(t + 4 * k++, 0x7C0000CEu | vd << 21 | 12 << 11);            /* lvx vD,0,r12 */
        if (right)   /* lvrx: the block's bytes before EA, right-justified: (zero || block) from EA % 16 */
            wr(t + 4 * k++, 0x1000002Bu | vd << 21 | t1 << 16 | vd << 11 | t2 << 6);   /* vperm vD,t1,vD,t2 */
        else
            wr(t + 4 * k++, 0x1000002Bu | vd << 21 | vd << 16 | t1 << 11 | t2 << 6);   /* vperm vD,vD,t1,t2 */
        wr(t + 4 * k++, 0x39610080u);                                  /* addi r11,r1,128 */
        wr(t + 4 * k++, 0x7C0000CEu | t1 << 21 | 11 << 11);            /* lvx t1,0,r11 */
        wr(t + 4 * k++, 0x39610090u);                                  /* addi r11,r1,144 */
        wr(t + 4 * k++, 0x7C0000CEu | t2 << 21 | 11 << 11);            /* lvx t2,0,r11 */
        wr(t + 4 * k++, 0xE9810078u);                                  /* ld r12,120(r1) */
        wr(t + 4 * k++, 0xE9610070u);                                  /* ld r11,112(r1) */
        wr(t + 4 * k++, 0x382101C0u);                                  /* addi r1,r1,448 */
        const uint64_t from = (uint64_t)(uintptr_t)(t + 4 * k), back = (uint64_t)(uintptr_t)(code + off + 4);
        wr(t + 4 * k++, 0x48000000u | ((uint32_t)(back - from) & 0x03FFFFFCu));      /* b site+4 */
        const uint64_t site = (uint64_t)(uintptr_t)(code + off);
        wr(code + off, 0x48000000u | ((uint32_t)((uint64_t)(uintptr_t)t - site) & 0x03FFFFFCu));
        used += LVLX_WORDS * 4;
        n++;
    }
    if (n) fprintf(stderr, "[rehost] lvlx/lvrx: %u sites at 0x%08X emulated for this host\n", n, (unsigned)code_va);
    return used;
}
