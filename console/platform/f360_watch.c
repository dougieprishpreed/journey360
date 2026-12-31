/* forever360: the console's watch (hw09, 2026-11-20).
 *
 * Two hardware runs (hw07, hw09) froze about 8 s in, as the sound engine started, and hw08 about 150 s in; each time
 * the log just stopped and the Guide wouldn't open. The log can't say whether the whole console stopped or the title
 * stopped logging, nor where each thread was. The watch answers from outside the log:
 *  - a pulse thread on each hardware thread at the default priority, and one at +4, each counting about every 10 ms.
 *    A default pulse that stops while the +4 one goes on is a thread starved by a raised one on that hardware thread;
 *    both stopping is a hardware thread that stopped.
 *  - a watcher on hardware thread 5 at +4 that every 200 ms writes a 1 KB record into a ring of 16 in f360_watch.txt
 *    beside the XEX, and flushes the file: the time, the pulses, the log's line count and its lock's owner, the
 *    renderer's and the mixer's counts, the kernel's audio counts, threads being made, each guest thread's last call,
 *    and the exceptions the fault handler passed on. After the ring, the threads the watch can name (the log lock's
 *    owner is a kernel thread object).
 *  - a flusher on hardware thread 5 that puts the log onto the drive every 100 ms for the first 3 minutes and every
 *    second after, never waiting for the log's lock. hw33: it also writes the log's ring (xsdk patch 0008), so no
 *    thread that logs waits on the drive.
 * If the watch file runs on after the log stops, the title stopped and the console didn't; if both stop together, the
 * console stopped, and the last record says what was going on. F360_WATCH=0 turns it off. */
#include "rehost.h"

#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "xsdk/audio.h"
#include "xsdk/gpu.h"   /* hw50: xsdk_gpu_stats */
#include "xsdk/kernel.h"
#include "xsdk/log.h"
#include "xsdk/thread.h"

volatile uint32_t g_f360_watch[F360_W_COUNT];
const char* volatile g_f360_creating_name;

extern void f360_rsx_watch(const char** phase, uint32_t counts[4]);
/* hw50: the renderer's threads, the backend queue, a held HUD run (rsx_draw_engine.c); the job runners and the sound
 * engine (spu_workload.c); whether the job lists' walker takes their jobs (cellSpurs.c) */
extern void rsx_watch_extra(char* b, unsigned cap) __attribute__((weak));
extern void f360_spu_watch_extra(char* b, unsigned cap) __attribute__((weak));
extern int cellSpurs_walker_takes(void) __attribute__((weak));
/* hw51: the GPU's progress, taken by the thread that owns the GPU's command stream (the renderer's backend worker, at
 * each present: rsx_vulkan_backend.c vk_eng_present). xsdk_gpu_stats closes and reopens the CALLING thread's command
 * window: hw50 called it here, on the watcher's thread, and took the worker's window from under it mid-draw (both hw50
 * level runs: assertion "!window_open()" in open_window; the second hung in the exit's GPU close on the noise screen). */
static XsdkGpuStats s_gpu_snap;
static volatile unsigned s_gpu_snap_n;
void f360_watch_gpu_tick(void)
{
    xsdk_gpu_stats(&s_gpu_snap);
    s_gpu_snap_n++;
}

enum {
    PULSES = 2 * XSDK_HARDWARE_THREADS,   /* 0-5 at the default priority, 6-11 raised */
    RAISED = 15,                          /* read back as +4 (GUIDE.md, Threads): above the audio feeder's +1 */
    RECORD = 2048, RING = 16,   /* hw50: 2 KB (hw49's 1 KB records cut the thread list short) */
    TAIL_BYTES = 16384,         /* journey360: f360_tail.txt */
    NAMES = 96, NAMES_AT = RECORD * RING, NAMES_BYTES = 4096,
    TICK_MS = 200,
};

static volatile uint32_t s_pulse[PULSES];
static volatile uint32_t s_flushes, s_flush_busy;
static uint64_t s_t0;

typedef struct { volatile uint32_t kthread, n; const char* volatile tag; } watch_name;
static watch_name s_names[NAMES];
static volatile uint32_t s_names_used, s_names_changed;

static uint64_t now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u;
}

/* The calling thread's kernel thread object: the processor control region's word at 0x100 (xsdk thread.c). */
static uint32_t current_kthread(void)
{
    uint32_t pcr;
    __asm__ volatile("mr %0,13" : "=r"(pcr));
    return *(volatile const uint32_t*)(uintptr_t)(pcr + 0x100u);
}

void f360_watch_register(const char* tag, uint32_t n)
{
    const uint32_t me = current_kthread();
    uint32_t used = __atomic_load_n(&s_names_used, __ATOMIC_ACQUIRE);
    uint32_t slot = used;
    for (uint32_t i = 0; i < used && i < NAMES; i++)
        if (s_names[i].kthread == me) { slot = i; break; }   /* a thread object the kernel reused, or a new name */
    if (slot == used) {
        slot = __atomic_fetch_add(&s_names_used, 1, __ATOMIC_ACQ_REL);
        if (slot >= NAMES) return;
    }
    s_names[slot].tag = tag;
    s_names[slot].n = n;
    __atomic_store_n(&s_names[slot].kthread, me, __ATOMIC_RELEASE);
    __atomic_fetch_add(&s_names_changed, 1, __ATOMIC_RELAXED);
}

static const char* name_of(uint32_t kthread, uint32_t* n)
{
    const uint32_t used = s_names_used < NAMES ? s_names_used : NAMES;
    for (uint32_t i = 0; i < used; i++)
        if (s_names[i].kthread == kthread) { *n = s_names[i].n; return s_names[i].tag; }
    *n = 0;
    return "?";
}

static uint32_t pulse(void* context)
{
    const uint32_t i = (uint32_t)(uintptr_t)context;
    if (i >= XSDK_HARDWARE_THREADS) (void)xsdk_thread_set_priority(XSDK_CURRENT_THREAD, RAISED, NULL);
    f360_watch_register("pulse", i);
    for (;;) {
        __atomic_fetch_add(&s_pulse[i], 1, __ATOMIC_RELAXED);
        (void)xsdk_thread_sleep(10);
    }
    return 0;
}

static uint32_t flusher(void* context)
{
    (void)context;
    (void)xsdk_thread_set_priority(XSDK_CURRENT_THREAD, RAISED, NULL);
    f360_watch_register("flusher", 0);
    uint32_t lines = 0;
    const char* const e = getenv("J360_LOG_MS");   /* journey360: how often, to see the last lines before a crash */
    const uint32_t every = e ? (uint32_t)atoi(e) : 0u;
    for (;;) {
        (void)xsdk_thread_sleep(every ? every : now_ms() - s_t0 < 180000u ? 100 : 1000);
        const uint32_t now = xsdk_log_lines();
        if (now == lines) continue;
        if (xsdk_log_try_flush()) { lines = now; s_flushes++; }
        else s_flush_busy++;
    }
    return 0;
}

static size_t put(char* b, size_t n, size_t cap, const char* fmt, ...) __attribute__((format(printf, 4, 5)));
static size_t put(char* b, size_t n, size_t cap, const char* fmt, ...)
{
    if (n >= cap) return n;
    va_list ap;
    va_start(ap, fmt);
    const int k = vsnprintf(b + n, cap - n, fmt, ap);
    va_end(ap);
    if (k < 0) return n;
    return n + (size_t)k < cap ? n + (size_t)k : cap - 1;
}

static void write_names(int fd)
{
    static char b[NAMES_BYTES];
    size_t n = put(b, 0, sizeof b, "threads the watch can name (kernel thread object: tag number)\n");
    const uint32_t used = s_names_used < NAMES ? s_names_used : NAMES;
    for (uint32_t i = 0; i < used; i++)
        n = put(b, n, sizeof b, "%08X %s %u\n", (unsigned)s_names[i].kthread,
                s_names[i].tag ? s_names[i].tag : "?", (unsigned)s_names[i].n);
    memset(b + n, ' ', sizeof b - n);
    b[sizeof b - 1] = '\n';
    (void)pwrite(fd, b, sizeof b, NAMES_AT);
}

static uint32_t watcher(void* context)
{
    (void)context;
    (void)xsdk_thread_set_priority(XSDK_CURRENT_THREAD, RAISED, NULL);
    f360_watch_register("watcher", 0);
    (void)rename("f360_watch.txt", "f360_watch.prev.txt");   /* the last run's, as f360.prev.log (xsdk patch 0007) */
    const int fd = open("f360_watch.txt", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) { xsdk_log_write("[watch] can't open f360_watch.txt; no watch"); return 0; }
    static char b[RECORD];
    memset(b, ' ', sizeof b);
    b[sizeof b - 1] = '\n';
    for (unsigned i = 0; i < RING; i++) (void)pwrite(fd, b, sizeof b, (off_t)i * RECORD);
    write_names(fd);
    (void)fsync(fd);
    /* journey360 (2026-12-17): the log's last 16 KB (xsdk patch 0011, xsdk_log_ring_tail) rewritten in place in
     * f360_tail.txt whenever lines came, a file of fixed size like this one. The third console boot froze the whole
     * console at the title; the log file, still growing, lost its last 4 s at the power-off, this file didn't. */
    (void)rename("f360_tail.txt", "f360_tail.prev.txt");
    const int tail_fd = open("f360_tail.txt", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    static char tail[TAIL_BYTES];
    if (tail_fd >= 0) {
        memset(tail, ' ', sizeof tail);
        tail[sizeof tail - 1] = '\n';
        (void)pwrite(tail_fd, tail, sizeof tail, 0);
        (void)fsync(tail_fd);
    }
    xsdk_log_write("[watch] f360_watch.txt: a record every %u ms in a ring of %u, the log flushed every 100 ms; "
                   "the log's last %u KB in f360_tail.txt%s", (unsigned)TICK_MS, (unsigned)RING,
                   (unsigned)(TAIL_BYTES >> 10), tail_fd >= 0 ? "" : " (can't open it)");
    uint32_t names_seen = 0, last_lines = 0;
    for (uint32_t seq = 1;; seq++) {
        (void)xsdk_thread_sleep(TICK_MS);
        const uint32_t t = (uint32_t)(now_ms() - s_t0);
        const uint32_t lines = xsdk_log_lines(), owner = xsdk_log_lock_owner();
        uint32_t owner_n = 0;
        const char* owner_tag = owner ? name_of(owner, &owner_n) : "-";
        const char* phase = "?";
        uint32_t rsx[4] = { 0, 0, 0, 0 };
        f360_rsx_watch(&phase, rsx);
        XsdkAudioStats audio;
        memset(&audio, 0, sizeof audio);
        xsdk_audio_stats(&audio);
        size_t n = 0;
        n = put(b, n, sizeof b, "#%u t %u ms | log %u lines (+%u), lock %08X %s %u, flushed %u busy %u | pulses",
                (unsigned)seq, (unsigned)t, (unsigned)lines, (unsigned)(lines - last_lines), (unsigned)owner,
                owner_tag, (unsigned)owner_n, (unsigned)s_flushes, (unsigned)s_flush_busy);
        for (unsigned i = 0; i < PULSES; i++)
            n = put(b, n, sizeof b, "%s%u", i == XSDK_HARDWARE_THREADS ? " / +4:" : " ", (unsigned)s_pulse[i]);
        n = put(b, n, sizeof b, "\n  rsx %s flips %u presents %u again %u drains %u | mixer %u blocks, stage %u | "
                "audio played %u silent %u fewest %u | threads making %u (%s) made %u started %u ended %u\n",
                phase, (unsigned)rsx[0], (unsigned)rsx[1], (unsigned)rsx[2], (unsigned)rsx[3],
                (unsigned)g_f360_watch[F360_W_MIX_LOOPS], (unsigned)g_f360_watch[F360_W_MIX_STAGE],
                (unsigned)audio.played, (unsigned)audio.silent, (unsigned)audio.fewest_queued,
                (unsigned)g_f360_watch[F360_W_CREATING], g_f360_creating_name ? g_f360_creating_name : "-",
                (unsigned)g_f360_watch[F360_W_CREATED], (unsigned)g_f360_watch[F360_W_STARTED],
                (unsigned)g_f360_watch[F360_W_ENDED]);
        n = put(b, n, sizeof b, "  exceptions passed on %u (last %08X at %08X), demand commits %u\n",
                (unsigned)g_f360_exc_passed, (unsigned)g_f360_exc_code, (unsigned)g_f360_exc_iar,
                (unsigned)g_f360_demand_commits);
        {   /* journey360 (2026-12-17): GPU memory (rehost_xsdk.c __wrap_xsdk_gpu_alloc): a block being made and for how
             * long (a whole-console stop inside one shows here), the KB live, the blocks the floor refused */
            extern volatile uint32_t g_j360_gpu_making_kb, g_j360_gpu_making_t0, g_j360_gpu_live_kb, g_j360_gpu_refused;
            const uint32_t mk = g_j360_gpu_making_kb, t0 = g_j360_gpu_making_t0;
            n = put(b, n, sizeof b, "  gpu memory: making %u KB (for %u ms), %u KB live, %u refused\n", (unsigned)mk,
                    mk ? (unsigned)((uint32_t)now_ms() - t0) : 0u, (unsigned)g_j360_gpu_live_kb,
                    (unsigned)g_j360_gpu_refused); }
        {   /* journey360 (2026-12-29): the guest memory pager (rehost/j360_pager.c) and its stops */
            extern void rh_pager_watch(char* to, unsigned bytes);
            static char pg[420];
            rh_pager_watch(pg, sizeof pg);
            n = put(b, n, sizeof b, "  %s\n", pg); }
        {   /* hw50: the GPU's progress (a swap's fence standing while swaps go on: the GPU stopped), the renderer, the
             * jobs. hw49's load stopped the whole console within 200 ms of a record that showed nothing amiss. */
            XsdkGpuStats gs;   /* hw51: the snapshot of present s_gpu_snap_n (f360_watch_gpu_tick) */
            const unsigned gs_n = s_gpu_snap_n;
            memcpy(&gs, &s_gpu_snap, sizeof gs);
            n = put(b, n, sizeof b, "  gpu at present %u: swaps %u fence %u landed %u kicks %u dwords %llu ring waits %u (%llu us)\n",
                    gs_n, (unsigned)gs.swaps, (unsigned)gs.swap_fence, (unsigned)gs.swap_fence_landed, (unsigned)gs.kicks,
                    (unsigned long long)gs.dwords, (unsigned)gs.waits, (unsigned long long)gs.waited_us);
            static char x[512];
            if (rsx_watch_extra) { x[0] = 0; rsx_watch_extra(x, sizeof x); n = put(b, n, sizeof b, "  %s\n", x); }
            {   extern unsigned j360_sched_text(char* to, unsigned bytes);   /* journey360: the job workers */
                (void)j360_sched_text(x, sizeof x);
                n = put(b, n, sizeof b, "  workers %s\n", x); }
            if (f360_spu_watch_extra) {
                x[0] = 0;
                f360_spu_watch_extra(x, sizeof x);
                n = put(b, n, sizeof b, "  %s list walker %s\n", x,
                        cellSpurs_walker_takes ? (cellSpurs_walker_takes() ? "takes jobs" : "leaves them") : "?");
            }
        }
        n = put(b, n, sizeof b, " ");
        for (unsigned i = 0; i < RH_TRAIL_SLOTS; i++) {
            const rh_trail* tr = &g_rh_trail[i];
            if (!tr->hle_calls && !tr->sc_calls) continue;
            n = put(b, n, sizeof b, " t%u %08X<-%06X x%u sc %u@%06X x%u;", i, (unsigned)tr->nid, (unsigned)tr->nid_lr,
                    (unsigned)tr->hle_calls, (unsigned)tr->sc, (unsigned)tr->sc_site, (unsigned)tr->sc_calls);
        }
        if (n < sizeof b) memset(b + n, ' ', sizeof b - n);
        b[sizeof b - 1] = '\n';
        (void)pwrite(fd, b, sizeof b, (off_t)((seq - 1) % RING) * RECORD);
        const uint32_t changed = s_names_changed;
        if (changed != names_seen) { names_seen = changed; write_names(fd); }
        (void)fsync(fd);
        if (tail_fd >= 0 && lines != last_lines) {
            size_t k = (size_t)snprintf(tail, sizeof tail, "#%u t %u ms, the log's last bytes (oldest first):\n",
                                        (unsigned)seq, (unsigned)t);
            k += xsdk_log_ring_tail(tail + k, sizeof tail - 1 - k);
            if (k < sizeof tail) memset(tail + k, ' ', sizeof tail - k);
            tail[sizeof tail - 1] = '\n';
            (void)pwrite(tail_fd, tail, sizeof tail, 0);
            (void)fsync(tail_fd);
        }
        last_lines = lines;
    }
    return 0;
}

void f360_watch_start(void)
{
    const char* off = getenv("F360_WATCH");
    if (off && *off == '0') return;
    s_t0 = now_ms();
    f360_watch_register("main", 0);
    /* hw33: the log through a 2 MB ring that the flusher below writes (xsdk patch 0008). hw32's renderer held the log's
     * lock in every record for the last 3 s, each "pass:" line ~80 synchronous USB writes through unbuffered stderr
     * (~400 ms a line): the level's first frame never finished, and the flusher never got the lock to flush. */
    const bool ring = xsdk_log_ring_start(2u << 20);
    HANDLE h;
    for (uint32_t i = 0; i < PULSES; i++)
        if (NT_SUCCESS(xsdk_thread_create_on(&h, 16u << 10, pulse, (void*)(uintptr_t)i, i % XSDK_HARDWARE_THREADS)))
            (void)NtClose(h);
    if (NT_SUCCESS(xsdk_thread_create_on(&h, 64u << 10, flusher, NULL, 5))) (void)NtClose(h);
    if (NT_SUCCESS(xsdk_thread_create_on(&h, 64u << 10, watcher, NULL, 5))) (void)NtClose(h);
    xsdk_log_write("[watch] the log through a 2 MB ring the flusher writes: %s", ring ? "on" : "no memory, off");
}
