/* rehost_xsdk.c's boot order and its pager, graphics pool and handler under load, on the mock kernel */
#define _GNU_SOURCE
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "mock.h"
#include "j360_pager.h"
extern void xsdk_title_preheap(void), rh_install_fault_handler(void), rh_memory_init(void), rh_gpu_pool_report(void), rh_decommit_lazy(uint32_t, uint32_t), xsdk_file_buffer_hook(const void*, size_t);
extern int rh_commit(uint32_t, uint32_t), f360_wt_init(uint32_t*, uint32_t*), f360_wt_protect(uint32_t, uint32_t, int), rh_map_fixed(uint32_t, uint32_t);
extern volatile uint32_t* __wrap_xsdk_gpu_alloc(uint32_t); extern void __wrap_xsdk_gpu_free(volatile uint32_t*); extern void* __wrap___xsdk_heap_map(size_t);
extern int32_t xsdk_thread_create_on(uint32_t*, uint32_t, uint32_t (*)(void*), void*, uint32_t); extern int32_t xsdk_thread_sleep(uint32_t); extern int32_t NtFreeVirtualMemory(void**, uint32_t*, uint32_t, uint32_t);
enum { UB = 1600, RB = 1000, T = 10 };
static volatile uint32_t trk, wrong, lost, kbad, gbad, gnone, hnone, stop, done; static uint32_t ops[T]; static volatile uint8_t protd[RB * 16];
/* the tracker's fault, and its unprotect before a kernel write */
int rsx_wt_fault_rw(uint32_t ea, int w) { const uint32_t p = (ea - 0x20000000u) >> 12; if (p >= RB * 16 || !protd[p]) return 0; protd[p] = 0; __atomic_fetch_add(&trk, 1, 5); return f360_wt_protect(ea & ~0xFFFu, 4096, 0) == 0; }
void rsx_wt_unprotect_range(uint32_t a, uint32_t n) { for (uint32_t e = (a & ~0xFFFu); e < a + n; e += 4096) { const uint32_t p = (e - 0x20000000u) >> 12; if (p < RB * 16 && protd[p]) { protd[p] = 0; f360_wt_protect(e, 4096, 0); } } }
void rsx_wt_forget(uint32_t a, uint32_t n) { for (uint32_t e = (a & ~0xFFFu); e < a + n; e += 4096) { const uint32_t p = (e - 0x20000000u) >> 12; if (p < RB * 16) protd[p] = 0; } }
uint32_t rh_guest_code(uint32_t a) { return 0; }
static uint32_t base(uint32_t b) { return b < UB ? 0x10000000u + (b << 16) : 0x20000000u + ((b - UB) << 16); }
static uint32_t rnd(uint32_t* s) { *s ^= *s << 13; *s ^= *s >> 17; *s ^= *s << 5; return *s; }
static uint32_t want(uint32_t b, uint32_t i) { return (b * 31u + i / (b % 5 + 1)) * (b % 7 ? 1 : 2654435761u) + (b % 9 == 0 ? i * 2654435761u : 0); }
static uint32_t mine[T][UB + RB], cold = 4000;
static uint32_t worker(void* v) { const uint32_t t = (uint32_t)v; uint32_t s = 12345u + t * 7919u;
    while (!stop) { const uint32_t hot = rnd(&s) % cold, b = hot ? rnd(&s) % 160 + (rnd(&s) % 4) * 400 : rnd(&s) % (UB + RB); volatile uint32_t* w = (volatile uint32_t*)base(b);
        const uint32_t i = 1024 + rnd(&s) % 14000, got = w[i]; if (b % 11 == 0 ? got != 0 : got != want(b, i)) { if (wrong++ < 8) fprintf(stderr, "wrong: block %u word %u: %08x, not %08x\n", b, i, got, want(b, i)); }
        if (w[t * 8] != mine[t][b]) { if (lost++ < 8) fprintf(stderr, "lost: block %u thread %u: %u, not %u\n", b, t, w[t * 8], mine[t][b]); mine[t][b] = w[t * 8]; }
        if (rnd(&s) % 3 == 0) w[t * 8] = mine[t][b] = mine[t][b] + 1; ops[t]++; if (rnd(&s) % 64 == 0) xsdk_thread_sleep(1); } __atomic_fetch_add(&done, 1, 5); return 0; }
static uint32_t tracker(void* v) { uint32_t s = 99; while (!stop) { const uint32_t r = rnd(&s) % RB, p = rnd(&s) % 14, a = 0x20000000u + (r << 16) + (p << 12); protd[(r << 4) + p] = 1; if (f360_wt_protect(a, 4096, 1) != 0) protd[(r << 4) + p] = 0; if (rnd(&s) % 16 == 0) xsdk_thread_sleep(1); } __atomic_fetch_add(&done, 1, 5); return 0; }
/* the kernel writing files' bytes into guest memory: the hook, then the pages must stay open while it does (blocks of its own) */
static uint32_t reader(void* v) { uint32_t s = 4242; while (!stop) { const uint32_t a = 0x18000000u + (rnd(&s) % 300 << 16) + (rnd(&s) % 8 << 12), n = 4096 * (1 + rnd(&s) % 40); xsdk_file_buffer_hook((void*)a, n);
        for (int k = 0; k < 20; k++) { for (uint32_t e = a; e < a + n; e += 4096) if (!mock_page_ok(e)) { if (kbad++ < 8) fprintf(stderr, "the kernel's buffer page %08x closed under it\n", e); } struct timespec q = { 0, 200000 }; nanosleep(&q, 0); }
        if (rnd(&s) % 4 == 0) rh_decommit_lazy(0x18000000u + (rnd(&s) % 300 << 16), 0x40000); if (rnd(&s) % 4 == 0 && rh_commit(0x18000000u + (rnd(&s) % 300 << 16), 0x20000) != 0) fprintf(stderr, "commit failed\n"); } __atomic_fetch_add(&done, 1, 5); return 0; }
/* graphics blocks and the C heap's big ones coming and going */
static uint32_t graphics(void* v) { uint32_t s = 777; volatile uint32_t* p[48] = { 0 }; uint32_t n[48]; while (!stop) { const uint32_t k = rnd(&s) % 48; if (p[k]) { if (p[k][0] != k + 1 || p[k][n[k] / 4 - 1] != k + 1) { if (gbad++ < 8) fprintf(stderr, "graphics block %u changed\n", k); } __wrap_xsdk_gpu_free(p[k]); p[k] = 0; }
        else { n[k] = rnd(&s) % 6 ? 65536 * (1 + rnd(&s) % 12) : 65536 * (16 + rnd(&s) % 48); p[k] = __wrap_xsdk_gpu_alloc(n[k]); if (!p[k]) gnone++; else { for (uint32_t i = 0; i < n[k] / 4; i += 997) if (p[k][i]) { if (gbad++ < 8) fprintf(stderr, "a graphics block not zero\n"); break; } p[k][0] = p[k][n[k] / 4 - 1] = k + 1; } }
        if (rnd(&s) % 8 == 0) { uint32_t z = 0; void* h = __wrap___xsdk_heap_map((1 + rnd(&s) % 3) << 20); if (!h) hnone++; else { memset(h, 1, 1 << 20); xsdk_thread_sleep(3); NtFreeVirtualMemory(&h, &z, 0x8000, 0); } }
        xsdk_thread_sleep(2); } __atomic_fetch_add(&done, 1, 5); return 0; }
int main(int c, char** v) { const int secs = c > 1 ? atoi(v[1]) : 20; { const char* e = getenv("MOCK_COLD"); if (e) cold = atoi(e); } mock_init(); xsdk_title_preheap(); rh_install_fault_handler(); rh_memory_init(); (void)rh_map_fixed(0x10000000u, 0); (void)rh_map_fixed(0x20000000u, 0); uint32_t lo = 0, hi = 0; const int wt = f360_wt_init(&lo, &hi);
    fprintf(stderr, "pager %d, tracking %d (%08x-%08x), %u MB in use\n", j360_pager_on(), wt, lo, hi, mock_pages() / 256); if (!j360_pager_on()) return 2;
    mock_fail_on();
    for (uint32_t b = 0; b < UB + RB; b++) { if (b % 11 == 0) continue; volatile uint32_t* w = (volatile uint32_t*)base(b); for (uint32_t i = 1024; i < 16384; i++) w[i] = want(b, i); }
    fprintf(stderr, "filled %u MB\n", (UB + RB) / 16);
    uint32_t h; for (uint32_t i = 0; i < T; i++) xsdk_thread_create_on(&h, 0, worker, (void*)i, i % 6); xsdk_thread_create_on(&h, 0, tracker, 0, 2); xsdk_thread_create_on(&h, 0, reader, 0, 3); xsdk_thread_create_on(&h, 0, graphics, 0, 2);
    uint32_t last = 0; for (int i = 0; i < secs; i++) { xsdk_thread_sleep(1000); uint32_t n = 0; for (int t = 0; t < T; t++) n += ops[t]; if (n == last) fprintf(stderr, "second %d: nothing done\n", i); last = n; } stop = 1; for (int i = 0; i < 400 && done < T + 3; i++) xsdk_thread_sleep(100);
    rh_gpu_pool_report(); fprintf(stderr, "ops %u, wrong %u, lost %u, kernel buffers closed %u, graphics blocks bad %u, refused %u, heap refused %u, tracker faults %u, calls failed on purpose %u, bad protects %u, least free %u MB, threads ended %u of %u -> %s\n", last, wrong, lost, kbad, gbad, gnone, hnone, trk, g_mock_fails, g_mock_bad_protect, g_mock_low / 256, done, T + 3, wrong || lost || kbad || gbad || done != T + 3 ? "FAILED" : "ok"); return wrong || lost || kbad || gbad || done != T + 3; }
