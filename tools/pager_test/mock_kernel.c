/* The Xbox 360 kernel calls rehost_xsdk.c makes, on 32-bit PowerPC Linux (qemu-ppc): virtual memory with NT's rules and a
 * memory budget, faults handed to the title's vectored handler in the console's record/context layout, events, threads on
 * six hardware threads where a priority 16 thread really keeps the others on its hardware thread from running. */
#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <sched.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>
#include "mock.h"

static int s_break;   /* MOCK_BREAK: 1 no page can be closed, 2 graphics blocks over 60 MB refused, 3 no address space for the store, 4 no events, 5 no threads, 6 stops never held, 7 graphics memory refused, 8 a drop fails */
/* ---- log ---- */
static uint32_t now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint32_t)(t.tv_sec * 1000u + t.tv_nsec / 1000000); }
static uint32_t s_t0;
void xsdk_log_write(const char* f, ...) { char b[1200]; int n = snprintf(b, 32, "%7.2f ", (now_ms() - s_t0) / 1000.0); va_list a; va_start(a, f); n += vsnprintf(b + n, sizeof b - 2 - n, f, a); va_end(a); if (n > (int)sizeof b - 2) n = sizeof b - 2; b[n++] = '\n'; (void)!write(2, b, n); }
void xsdk_log_flush(void) {}
static void die(const char* f, ...) { char b[600]; va_list a; va_start(a, f); int n = vsnprintf(b, sizeof b, f, a); va_end(a); (void)!write(2, "MOCK: ", 6); (void)!write(2, b, n); (void)!write(2, "\n", 1); _exit(9); }

/* ---- threads: six hardware threads; a thread at priority 16 that is not waiting owns its own ---- */
enum { MAXT = 256 };
typedef struct { volatile int used, hw, prio, parked, waiter_owner; volatile pid_t tid; } mthread;
static mthread s_t[MAXT];
static __thread mthread* me_t;
static volatile int s_owner[6];   /* tid of the priority 16 thread running there, 0 none */
static mthread* self(void) { if (!me_t) { for (int i = 0; i < MAXT; i++) if (!__atomic_exchange_n(&s_t[i].used, 1, 5)) { me_t = &s_t[i]; me_t->hw = 0; me_t->prio = 0; me_t->tid = syscall(SYS_gettid); break; } } return me_t; }
static void irq_off(sigset_t* o) { sigset_t s; sigemptyset(&s); sigaddset(&s, SIGUSR1); pthread_sigmask(SIG_BLOCK, &s, o); }
static void irq_on(const sigset_t* o) { pthread_sigmask(SIG_SETMASK, o, 0); }
static void park(int sig) { (void)sig; const int e = errno; mthread* t = me_t; if (!t) return;
    while (s_owner[t->hw] && s_owner[t->hw] != t->tid) { t->parked = 1; struct timespec q = { 0, 20000 }; nanosleep(&q, 0); }
    t->parked = 0; errno = e; }
/* this thread takes its hardware thread: every other thread there is stopped before it goes on */
static void own(void) { mthread* t = self(); int z = 0; sigset_t o; irq_off(&o);
    while (!__atomic_compare_exchange_n(&s_owner[t->hw], &z, t->tid, 0, 5, 5)) { if (z == t->tid) break; z = 0; t->parked = 1; struct timespec q = { 0, 20000 }; nanosleep(&q, 0); } t->parked = 0;
    for (int i = 0; i < MAXT; i++) { mthread* u = &s_t[i]; if (!u->used || u == t || u->hw != t->hw || !u->tid) continue;
        if (syscall(SYS_tgkill, getpid(), u->tid, SIGUSR1) != 0) continue;
        for (int k = 0; !u->parked && u->used && u->hw == t->hw; k++) { struct timespec q = { 0, 10000 }; if (k > 200) nanosleep(&q, 0); else sched_yield(); if (k > 200000) die("thread %d never parked", u->tid); } }
    irq_on(&o); }
static void disown(void) { mthread* t = self(); if (s_owner[t->hw] == t->tid) s_owner[t->hw] = 0; }
typedef struct { uint32_t (*e)(void*); void* c; int hw; volatile int done; } mstart;
typedef struct { int kind; pthread_mutex_t m; pthread_cond_t c; int set, manual; mstart* th; pthread_t p; } mobj;   /* 1 event, 2 thread */
static mobj s_o[4096]; static volatile int s_on = 1;
static int obj(int kind) { int h = __atomic_fetch_add(&s_on, 1, 5); if (h >= 4096) die("handles"); s_o[h].kind = kind; pthread_mutex_init(&s_o[h].m, 0); pthread_cond_init(&s_o[h].c, 0); return h; }
static void* trun(void* v) { mobj* o = v; mstart* s = o->th; mthread* t = self(); t->hw = s->hw; if (s_owner[t->hw]) park(0); s->e(s->c); disown();
    sigset_t q; irq_off(&q); pthread_mutex_lock(&o->m); s->done = 1; o->set = 1; pthread_cond_broadcast(&o->c); pthread_mutex_unlock(&o->m); t->tid = 0; me_t = 0; t->used = 0; return 0; }
int32_t __real_xsdk_thread_create_on(uint32_t* th, uint32_t stack, uint32_t (*e)(void*), void* c, uint32_t hw) {
    int h = obj(2); mstart* s = calloc(1, sizeof *s); s->e = e; s->c = c; s->hw = hw; s_o[h].th = s; s_o[h].manual = 1; pthread_attr_t a; pthread_attr_init(&a); pthread_attr_setstacksize(&a, 1 << 20); pthread_attr_setdetachstate(&a, 1);
    if (pthread_create(&s_o[h].p, &a, trun, &s_o[h])) return 0xC0000017; if (th) *th = h; return 0; }
int32_t __real_xsdk_thread_create(uint32_t* th, uint32_t stack, uint32_t (*e)(void*), void* c) { return __real_xsdk_thread_create_on(th, stack, e, c, self()->hw); }
extern int32_t __wrap_xsdk_thread_create_on(uint32_t*, uint32_t, uint32_t (*)(void*), void*, uint32_t);
int32_t xsdk_thread_create_on(uint32_t* th, uint32_t stack, uint32_t (*e)(void*), void* c, uint32_t hw) { extern uint32_t g_mock_low; if (s_break == 5 && stack == 16u << 10) return 0xC0000017; return __real_xsdk_thread_create_on(th, stack, e, c, hw); }
int32_t xsdk_thread_create(uint32_t* th, uint32_t stack, uint32_t (*e)(void*), void* c) { return __real_xsdk_thread_create(th, stack, e, c); }
uint32_t xsdk_thread_hardware_thread(void) { return self()->hw; }
int32_t xsdk_thread_move(uint32_t hw) { self()->hw = hw; if (s_owner[hw]) park(0); return 0; }
int32_t xsdk_thread_place(uint32_t h, uint32_t hw) { return h == 0xFFFFFFFE ? xsdk_thread_move(hw) : 0; }
int32_t xsdk_thread_set_priority(uint32_t h, int32_t p, int32_t* prev) { mthread* t = self(); if (h != 0xFFFFFFFE) return 0; if (prev) *prev = t->prio; const int was = t->prio; t->prio = p; if (p >= 16 && was < 16) own(); else if (p < 16 && was >= 16) { disown(); if (s_owner[t->hw]) park(0); } return 0; }
int32_t xsdk_thread_sleep(uint32_t ms) { mthread* t = self(); const int top = t->prio >= 16; if (top) disown(); struct timespec q = { ms / 1000, (ms % 1000) * 1000000l }; while (nanosleep(&q, &q) != 0 && errno == EINTR) {} if (top) own(); return 0; }
int32_t NtCreateEvent(uint32_t* h, const void* a, uint32_t type, uint32_t init) { if (s_break == 4) return 0xC000009A; int o = obj(1); s_o[o].manual = type == 0; s_o[o].set = init; *h = o; return 0; }
int32_t NtSetEvent(uint32_t h, int32_t* prev) { if (s_break == 6) return 0; mobj* o = &s_o[h]; sigset_t q; irq_off(&q); pthread_mutex_lock(&o->m); if (prev) *prev = o->set; o->set = 1; pthread_cond_broadcast(&o->c); pthread_mutex_unlock(&o->m); irq_on(&q); return 0; }
int32_t NtWaitForSingleObjectEx(uint32_t h, uint32_t mode, uint32_t alert, const int64_t* to) { mobj* o = &s_o[h]; const int top = self()->prio >= 16; if (top) disown(); int r = 0; sigset_t q; irq_off(&q); pthread_mutex_lock(&o->m);
    struct timespec t; clock_gettime(CLOCK_REALTIME, &t); if (to) { int64_t ns = -*to * 100; t.tv_sec += ns / 1000000000; t.tv_nsec += ns % 1000000000; if (t.tv_nsec >= 1000000000) { t.tv_nsec -= 1000000000; t.tv_sec++; } }
    mthread* const mt = self(); while (!o->set && !r) { mt->parked = 1; r = to ? pthread_cond_timedwait(&o->c, &o->m, &t) : pthread_cond_wait(&o->c, &o->m); } mt->parked = 0;
    if (!r && !o->manual) o->set = 0; pthread_mutex_unlock(&o->m); irq_on(&q); if (top) own(); return r ? 0x102 : 0; }
int32_t NtClose(uint32_t h) { return 0; }

/* ---- virtual memory: 4 KB page states over the title's 767 MB ---- */
enum { NP = 0x80000000u >> 12 };   /* 4 KB-page space to 0x2FFF0000; 64 KB-page space 0x40000000-0x7F000000 (the console's) */
static uint8_t st[NP];      /* 0 free, 1 reserved, 2 committed */
static uint8_t pr[NP];      /* 1 noaccess, 2 readonly, 4 readwrite */
static uint8_t big[NP];
static uint32_t res[NP];    /* its reservation's base + 1 */
static uint32_t rsz[NP];
static pthread_mutex_t vm = PTHREAD_MUTEX_INITIALIZER;
static uint32_t s_pages, s_budget, s_phys; static int s_fail; static uint32_t s_seed = 77;
uint32_t g_mock_low = ~0u, g_mock_bad_protect, g_mock_fails;
static void lk(sigset_t* q) { irq_off(q); pthread_mutex_lock(&vm); }
static void ulk(const sigset_t* q) { pthread_mutex_unlock(&vm); irq_on(q); }
static int fails(void) { if (!s_fail) return 0; s_seed = s_seed * 1664525u + 1013904223u; if ((s_seed >> 8) % 100 >= (uint32_t)s_fail) return 0; g_mock_fails++; return 1; }
static int hp(uint32_t p) { return p == 1 ? PROT_NONE : PROT_READ | PROT_WRITE; }   /* read-only pages take writes on the console (boots 1-7) */
void mock_init(void) { s_t0 = now_ms(); const char* e = getenv("MOCK_MB"); s_budget = (e ? atoi(e) : 254) * 256u; e = getenv("MOCK_BREAK"); s_break = e ? atoi(e) : 0; s_fail = 0; self();
    struct sigaction a = { 0 }; a.sa_handler = park; a.sa_flags = SA_RESTART; sigaction(SIGUSR1, &a, 0); if (mmap((void*)0x70000, 0x2FF80000, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0) == MAP_FAILED) die("window: %s", strerror(errno)); if (mmap((void*)0x43000000, 0x20000000, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0) == MAP_FAILED) die("window 2: %s", strerror(errno)); }
void mock_fail_on(void) { const char* e = getenv("MOCK_FAIL"); s_fail = e ? atoi(e) : 0; }
int32_t NtAllocateVirtualMemory(void** b, uint32_t* sz, uint32_t type, uint32_t prot, uint32_t dbg) {
    uint32_t a = (uint32_t)*b, n = *sz; const int large = !!(type & 0x20000000); const uint32_t g = large ? 0xFFFF : 0xFFF; if (!n) return 0xC000000D; if (s_break == 3 && n >= 100u << 20 && !a) return 0xC0000017; sigset_t q; lk(&q); int32_t r = 0;
    if (type & 0x2000) { uint32_t lo = a & ~0xFFFFu, hi;
        if (!a) { n = (n + g) & ~g; for (lo = large ? 0x43000000u : 0x01000000u;; lo += 0x10000) { if (lo + n > (large ? 0x63000000u : 0x2FFF0000u)) { r = 0xC0000017; goto out; } uint32_t k = 0; while (k < n >> 12 && !st[(lo >> 12) + k]) k++; if (k == n >> 12) break; } hi = lo + n; }
        else hi = (a + n + g) & ~g; if (hi > 0x7F000000u || lo < 0x10000 || (lo < 0x40000000u && hi > 0x2FFF0000u)) { r = 0xC000000D; goto out; }
        for (uint32_t p = lo >> 12; p < hi >> 12; p++) if (st[p]) { r = 0xC0000018; goto out; }
        for (uint32_t p = lo >> 12; p < hi >> 12; p++) st[p] = 1, big[p] = large, res[p] = lo + 1, rsz[p] = hi - lo; if (!a) a = lo; }
    if (type & 0x1000) { uint32_t lo = a & ~g, hi = (a + n + g) & ~g, need = 0; if (hi > 0x7F000000u) { r = 0xC000000D; goto out; }
        for (uint32_t p = lo >> 12; p < hi >> 12; p++) { if (!st[p]) { r = 0xC0000018; goto out; } if (big[p] != large) { r = 0xC0000045; goto out; } need += st[p] == 1; }
        if (need && (s_pages + s_phys + need > s_budget || fails())) { r = 0xC0000017; goto out; }
        for (uint32_t p = lo >> 12; p < hi >> 12; ) { uint32_t e = p; while (e < hi >> 12 && st[e] == st[p]) e++;
            if (st[p] == 1 && madvise((void*)(p << 12), (e - p) << 12, MADV_DONTNEED)) die("madvise %x", p << 12); p = e; }
        for (uint32_t p = lo >> 12; p < hi >> 12; p++) st[p] = 2, pr[p] = prot & 7; if (mprotect((void*)lo, hi - lo, hp(prot & 7))) die("mprotect"); s_pages += need;
        if (s_budget - s_pages - s_phys < g_mock_low) g_mock_low = s_budget - s_pages - s_phys; a = lo; n = hi - lo; }
    *b = (void*)a; *sz = n;
out: ulk(&q); return r; }
int32_t NtFreeVirtualMemory(void** b, uint32_t* sz, uint32_t type, uint32_t dbg) { uint32_t a = (uint32_t)*b, n = *sz; sigset_t q; lk(&q); int32_t r = 0; uint32_t p0 = a >> 12;
    if (p0 >= NP || !st[p0]) { r = 0xC000001A; goto out; }
    if (s_break == 8 && type == 0x4000) { r = 0xC0000001; goto out; }
    if (type & 0x8000) { a = res[p0] - 1; n = rsz[p0]; } const uint32_t g = big[p0] ? 0xFFFF : 0xFFF; { const uint32_t lo = a & ~g, hi = (a + n + g) & ~g;
        for (uint32_t p = lo >> 12; p < hi >> 12; p++) if (!st[p]) { r = 0xC000001A; goto out; }
        if (mprotect((void*)lo, hi - lo, PROT_NONE) || madvise((void*)lo, hi - lo, MADV_DONTNEED)) die("free");
        for (uint32_t p = lo >> 12; p < hi >> 12; p++) { s_pages -= st[p] == 2; st[p] = type & 0x8000 ? 0 : 1; pr[p] = 0; } }
out: ulk(&q); return r; }
int32_t NtProtectVirtualMemory(void** b, uint32_t* sz, uint32_t prot, uint32_t* old, uint32_t dbg) { uint32_t a = (uint32_t)*b, n = *sz; sigset_t q; lk(&q); int32_t r = 0; const uint32_t g = big[a >> 12] ? 0xFFFF : 0xFFF, lo = a & ~g, hi = (a + n + g) & ~g;
    if ((a & g) || (n & g)) { r = 0xC0000045; g_mock_bad_protect++; goto out; }
    for (uint32_t p = lo >> 12; p < hi >> 12; p++) if (st[p] != 2) { r = 0xC000002D; g_mock_bad_protect++; goto out; }
    if (fails() || (s_break == 1 && (prot & 7) == 1)) { r = 0xC0000001; goto out; }
    if (old) *old = pr[lo >> 12]; if (mprotect((void*)lo, hi - lo, hp(prot & 7))) die("mprotect2"); for (uint32_t p = lo >> 12; p < hi >> 12; p++) pr[p] = prot & 7;
out: ulk(&q); return r; }
int32_t NtQueryVirtualMemory(uint32_t a, uint32_t* m, uint32_t z) { memset(m, 0, 28); m[0] = a & ~0xFFFu; if (a >> 12 >= NP) return 0xC000000D; m[4] = st[a >> 12] == 2 ? 0x1000 : st[a >> 12] ? 0x2000 : 0x10000; m[5] = pr[a >> 12]; m[3] = 0x1000; return 0; }
uint32_t MmQueryAddressProtect(uint32_t a) { return a >> 12 < NP ? pr[a >> 12] : 0; }
int32_t MmQueryStatistics(uint32_t* m) { /* available_pages is the title section's first word */ m[1] = 131072; m[3] = s_budget - s_pages - s_phys; return 0; }
int mock_page_ok(uint32_t a) { return st[a >> 12] == 2 && pr[a >> 12] == 4; }
/* physical memory: outside the window */
volatile uint32_t* __real_xsdk_gpu_alloc(uint32_t n) { n = (n + 0xFFFF) & ~0xFFFFu; if (s_break == 7 || (s_break == 2 && n > 60u << 20)) return 0; sigset_t q; lk(&q); void* p = 0; if (s_pages + s_phys + (n >> 12) <= s_budget) { p = mmap(0, n + 0x20000, 3, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0); if (p == MAP_FAILED) p = 0; else { uint32_t u = ((uint32_t)p + 0x1FFFF) & ~0xFFFFu; ((uint32_t*)u)[-1] = n; p = (void*)u; s_phys += n >> 12; } } ulk(&q); return p; }
void __real_xsdk_gpu_free(volatile uint32_t* p) { if (!p) return; sigset_t q; lk(&q); s_phys -= p[-1] >> 12; munmap((void*)p, p[-1]); ulk(&q); }
void* __real___xsdk_heap_map(size_t n) { void* b = 0; uint32_t s = n; return NtAllocateVirtualMemory(&b, &s, 0x20003000, 4, 0) == 0 ? b : 0; }
uint32_t mock_pages(void) { return s_pages; }

/* ---- faults ---- */
static int32_t (*s_handler)(uint32_t, uint32_t, uint32_t, uint32_t);
static uint32_t set_handler(uint32_t first, uint32_t h) { s_handler = (void*)h; return 0x80001234u; }
uint32_t XexGetModuleHandle(const char* n, uint32_t* m) { *m = 1; return 0; }
int32_t XexGetProcedureAddress(uint32_t m, uint32_t ord, void** a) { *a = ord == 0x36D ? (void*)set_handler : 0; return *a ? 0 : -1; }
void XamLoaderTerminateTitle(void) { die("the title ended itself"); }
static int is_store(uint32_t i) { const uint32_t op = i >> 26; if ((op >= 36 && op <= 39) || op == 44 || op == 45 || op == 47 || (op >= 52 && op <= 55) || op == 62) return 1; if (op != 31) return 0; const uint32_t x = (i >> 1) & 1023; return x == 151 || x == 183 || x == 215 || x == 247 || x == 407 || x == 439 || x == 150 || x == 231 || x == 487 || x == 1014 || x == 662 || x == 918 || x == 149 || x == 181 || x == 214 || x == 983 || x == 725 || x == 663 || x == 727; }
static void segv(int sig, siginfo_t* si, void* v) { ucontext_t* u = v; mcontext_t* mc = u->uc_mcontext.uc_regs; const uint32_t nip = mc->gregs[32], ea = (uint32_t)si->si_addr; const int e = errno;
    sigset_t q; pthread_sigmask(SIG_SETMASK, &u->uc_sigmask, &q);   /* the thread can be preempted in the handler, as there */
    uint32_t rec[24] = { 0 }, ctx[0x200 / 4] = { 0 }, two[2] = { (uint32_t)rec, (uint32_t)ctx };
    rec[0] = sig == SIGILL ? 0xC000001Du : 0xC0000005u; rec[3] = nip; rec[4] = 2; rec[5] = is_store(*(uint32_t*)nip); rec[6] = ea;
    ctx[2] = nip; ctx[3] = mc->gregs[36]; ctx[4] = mc->gregs[35]; for (int i = 0; i < 32; i++) ctx[6 + 2 * i + 1] = mc->gregs[i];
    if (!s_handler) die("a fault before the handler: %08x at %08x", ea, nip);
    const int32_t r = s_handler((uint32_t)two, 0, 0, 0);
    if (r != -1) die("a fault not taken: %s %08x at %08x (page state %d, protect %d)", rec[5] ? "write" : "read", ea, nip, ea >> 12 < NP ? st[ea >> 12] : -1, ea >> 12 < NP ? pr[ea >> 12] : -1);
    mc->gregs[32] = ctx[2]; errno = e; }
__attribute__((constructor)) static void sig_init(void) { struct sigaction a = { 0 }; a.sa_sigaction = segv; a.sa_flags = SA_SIGINFO | SA_NODEFER; sigaction(SIGSEGV, &a, 0); sigaction(SIGBUS, &a, 0); sigaction(SIGILL, &a, 0); }
