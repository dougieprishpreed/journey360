/* journey360 re-host boot (from forever360): maps guest memory, loads and patches the EBOOT, brings up ps3recomp's firmware layer and
 * enters the game's own code on the main thread (what ps3recomp's template main.cpp and ppu_run do in a lifted build).
 *
 *   f360 <EBOOT.elf> <rehost.bin> <game root (holds PS3_GAME)> [seconds]
 */
#include "ppu_recomp.h"
#include "rehost.h"
#include "f360_defaults.h"

#include <pthread.h>
#if defined(F360_XSDK)
#include <malloc.h>   /* mallinfo (hw42) */
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

extern const char* ppu_vfs_root;
extern void ppu_hle_init(void);
extern void ppu_sysprx_register(void);
extern void ppu_fs_register(void);
extern void lv2_init_syscalls(void);
extern void ps3_stdio_init(void);
extern uint64_t ppu_thread_register_main_priority(int32_t);
extern void ppu_thread_set_main_stack(uint32_t, uint32_t);
extern PPU_THREAD_LOCAL ppu_context* g_active_ctx;
extern void rh_install_runtime_hooks(void);
extern void cellGcmTickVBlank(void);
extern void cellGcmTickFlip(void);
extern int cellGcm_take_flip_pending(void);
extern void cellGcm_rsx_process_fifo(void);

/* Guest regions (runtime/memory/vm.h's map), identity-mapped. The data window starts at 0x00070000 (the code segment
 * too: .text holds constants), as on the console, where XAM holds 0x00010000-0x0006FFFF; .text's constants below it
 * are read from the pool's copy (rehost.c rebase_text_consts). */
static const struct { uint32_t addr, size; const char* what; } k_regions[] = {
    { 0x00070000u, 0x1FF90000u, "EBOOT code (its constants) and data, PRX modules, main memory, RSX region" },
    { 0x20000000u, 0x01000000u, "HLE inject (labels)" },
    { 0x30000000u, 0x01000000u, "SPU local stores" },
    { 0x50000000u, 0x20000000u, "HLE heap, audio, sys_vm" },
    { 0xC0000000u, 0x20000000u, "RSX local memory, stacks" },
    { 0xE0000000u, 0x01000000u, "raw SPU windows" },
};

enum { STACK_TOP = 0x0FF00000u, STACK_SIZE = 0x00400000u };   /* 4 MB: host code runs on it too */

static volatile unsigned s_flips;

#if defined(__linux__)
#include <signal.h>
#include <ucontext.h>
/* A fault: where, in guest terms when the PC is in the code pool. */
static void on_fault(int sig, siginfo_t* si, void* uc_)
{
    ucontext_t* uc = (ucontext_t*)uc_;
    const unsigned long nip = uc->uc_mcontext.regs->nip, lr = uc->uc_mcontext.regs->link;
    fprintf(stderr, "[rehost] signal %d at 0x%lX (guest 0x%08X), fault address %p, lr 0x%lX (guest 0x%08X), "
                    "r1 0x%lX r2 0x%lX r3 0x%lX r4 0x%lX r9 0x%lX r11 0x%lX\n",
            sig, nip, rh_guest_code(nip), si->si_addr, lr, rh_guest_code(lr), uc->uc_mcontext.regs->gpr[1],
            uc->uc_mcontext.regs->gpr[2], uc->uc_mcontext.regs->gpr[3], uc->uc_mcontext.regs->gpr[4],
            uc->uc_mcontext.regs->gpr[9], uc->uc_mcontext.regs->gpr[11]);
    {   /* journey360: the guest back chain (each frame's saved LR, in guest terms), when the stack is guest memory */
        unsigned long sp = uc->uc_mcontext.regs->gpr[1];
        fprintf(stderr, "[rehost] back chain:");
        for (int k = 0; k < 16 && sp && sp < 0x100000000ul; k++) {
            const uint32_t next = vm_read32((uint32_t)sp + 4);
            if (!next || next <= sp) break;
            const uint32_t ra = vm_read32(next + 20);
            fprintf(stderr, " 0x%08X", rh_guest_code(ra) ? rh_guest_code(ra) : ra);
            sp = next;
        }
        fprintf(stderr, "\n");
    }
    _exit(128 + sig);
}
static void install_fault_handler(void)
{
    /* F360_NO_FAULT_HANDLER=1: the default action, so qemu writes a core file to read with gdb (a fault on an
     * overflowed stack can't run the handler anyway: hw12q2/q4 died with exit 139 and no line). */
    if (getenv("F360_NO_FAULT_HANDLER")) return;
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_fault;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);
    sigaction(SIGILL, &sa, NULL);
}
#else
static void install_fault_handler(void) {}
#endif

#if defined(F360_XSDK)
/* The console: ps3recomp's Vulkan backend on vulkan4xenon, in Xenos mode. The clock is pc/main.cpp's: ticks off
 * elapsed time, a pending flip presented before the FIFO is drained further, and the FIFO drained between ticks too,
 * as titles fence every pass on a label the drain writes. The device is used from this thread only. */
#include "xsdk/log.h"
#include "xsdk/thread.h"

extern int  rsx_vulkan_backend_init(uint32_t w, uint32_t h, const char* title);
extern void rsx_vulkan_backend_present(void);
extern void rsx_vulkan_backend_present_again(void);
extern unsigned cellGcm_flip_request_count(void);

/* XAM shows the Guide, and lets Xbox Home end the title, only while the title swaps (rsx_vulkan_backend.c,
 * rsx_vulkan_backend_present_again): with no flip from the game for this long, the last frame is shown again. */
/* hw23: 100 ms, from 50: at the level's ~80-120 ms frames a 50 ms keep-alive drew one between most flips, each a
 * full-screen pass on the GPU and an acquire and present on the renderer. */
enum { KEEPALIVE_MS = 100 };
extern void cellGcmTickFlip(void);
/* F360_FLIP_AT_PRESENT=1 (on by default, f360_defaults.h): a flip completes when the renderer presents it, not at
 * the next 16 ms vblank tick after. The game's end-of-frame waits for its flip (sc 141 from 0x36B720, 15-26% of the
 * main thread in hw22) and paces itself on the vblank count (0x36B6B4), which goes on ticking at 60 Hz. */
static int flip_at_present(void)
{
    static int v = -1;
    if (v < 0) { const char* e = getenv("F360_FLIP_AT_PRESENT"); v = e && *e == '1'; }
    return v;
}
/* The renderer's stack: the HLSL and Xenos rewriters and vulkan4xenon run on it. xsdk commits a thread's stack
 * whole; the heartbeat reports how deep it went (paint_stack). */
enum { RENDER_STACK = 2u << 20 };
/* How long the boot waits for the renderer before entering the game anyway. */
enum { RENDER_WAIT_MS = 20000 };

static uint64_t now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u;
}

/* Where the renderer is, for the heartbeat. Set-up steps (rsx_vulkan_backend.c VK_PHASE) and each first
 * frame-level step are also logged as they start, straight to the log, so a freeze that takes the heartbeat
 * with it still says where the renderer was. */
static const char* volatile s_phase = "not started";
static volatile unsigned s_ready;                  /* 1: set up, 2: set-up failed */
static volatile unsigned s_presents, s_agains, s_drains;

void f360_rsx_phase(const char* what)
{
    s_phase = what;
    xsdk_log_write("[rsx] %s", what);
}

/* For the watch (platform/f360_watch.c). */
void f360_rsx_watch(const char** phase, uint32_t counts[4])
{
    *phase = s_phase;
    counts[0] = s_flips;
    counts[1] = s_presents;
    counts[2] = s_agains;
    counts[3] = s_drains;
}

enum { FIRST_DRAIN, FIRST_FLIP, FIRST_AGAIN, FIRSTS };
static const char* const k_first[FIRSTS] = { "FIFO drain", "present (the game's flip)", "present (keep-alive)" };
static unsigned s_first_done[FIRSTS];
static void step_begin(unsigned i)
{
    s_phase = k_first[i];
    if (s_first_done[i] == 0) { s_first_done[i] = 1; xsdk_log_write("[rsx] first %s", k_first[i]); }
}
static void step_end(unsigned i)
{
    s_phase = "idle";
    if (s_first_done[i] == 1) { s_first_done[i] = 2; xsdk_log_write("[rsx] first %s done", k_first[i]); }
}

/* The renderer's stack, painted at its start so the heartbeat can say how deep it has been. Its ends come from the
 * processor control region (r13; HARDWARE.md, milestone 40's probe: the stack's ends at 0x70 and 0x74). */
enum { STACK_PAINT = 0xF360F360u };
static volatile uint32_t s_paint_lo, s_paint_hi;
static void paint_stack(void)
{
    uint32_t pcr;
    __asm__ volatile("mr %0,13" : "=r"(pcr));
    const uint32_t a = *(volatile const uint32_t*)(uintptr_t)(pcr + 0x70);
    const uint32_t b = *(volatile const uint32_t*)(uintptr_t)(pcr + 0x74);
    const uint32_t lo = a < b ? a : b, hi = a < b ? b : a;
    const uint32_t sp = (uint32_t)(uintptr_t)__builtin_frame_address(0);
    xsdk_log_write("[rsx] renderer stack 0x%08X-0x%08X (%u KB), sp 0x%08X", (unsigned)lo, (unsigned)hi,
                   (unsigned)((hi - lo) >> 10), (unsigned)sp);
    if (!(lo < sp && sp <= hi) || sp - lo < 0x4000u) return;
    const uint32_t from = (lo + 0x1000u) & ~15u, to = (sp - 0x1000u) & ~15u;
    for (uint32_t q = from; q < to; q += 4) *(volatile uint32_t*)(uintptr_t)q = STACK_PAINT;
    s_paint_lo = from;
    s_paint_hi = to;
}
static unsigned stack_used_kb(void)
{
    const uint32_t lo = s_paint_lo, hi = s_paint_hi;
    if (!lo) return 0;
    uint32_t q = lo;
    while (q < hi && *(volatile const uint32_t*)(uintptr_t)q == STACK_PAINT) q += 4;
    return (unsigned)((hi + 0x1000u - q) >> 10);
}

/* forever360 (hw34): the draw engine's backend thread, placed as it starts (rsx_be_thread.c) */
static void place_backend_thread(void) { f360_thread_place(F360_HW_BACKEND); }
#if defined(F360_XSDK)
/* hw62: the A/B's mode 2 puts the backend's worker on hardware thread 4 (core 2), leaving the walk's core (2 and 3)
 * to the walk alone: hw61's walk was ~85% busy and the worker ~40% of it beside it on that core, sharing its issue
 * slots and L1. Moved when the worker would sleep (rsx_be_thread.c g_rsx_be_idle_hook), so never mid-batch. */
static void be_idle_poll(void)
{
    extern volatile int g_f360_ab_mode;
    extern unsigned f360_be_hw_default(void);
    extern int f360_thread_move_quiet(unsigned hw);
    static unsigned cur = 99u;
    (void)g_f360_ab_mode;   /* hw64: the A/B's mode 2 is image 5's loop lifted; the worker stays put */
    const unsigned want = f360_be_hw_default();
    if (want == cur) return;
    if (f360_thread_move_quiet(want)) cur = want;
}
#endif

static void* frame_clock(void* arg)
{
    (void)arg;
    f360_thread_place(F360_HW_RENDER);
    { extern void (*g_rsx_be_thread_start_hook)(void);
      g_rsx_be_thread_start_hook = place_backend_thread; }
#if defined(F360_XSDK)
    { extern void (*g_rsx_be_idle_hook)(void); g_rsx_be_idle_hook = be_idle_poll; }   /* hw62 */
#endif
#if defined(F360_XSDK)
    { extern void* (*g_rsx_be_alloc)(size_t);   /* forever360 (hw36): the backend queue in 64 KB pages */
      extern void* f360_big_alloc(size_t);
      g_rsx_be_alloc = f360_big_alloc; }
#endif
    paint_stack();
    const uint64_t t0 = now_ms();
    const int rsx_ok = rsx_vulkan_backend_init(1280, 720, "forever360") == 0;
    xsdk_log_write("[rsx] Vulkan (vulkan4xenon) backend init %s in %llu ms", rsx_ok ? "OK" : "FAILED",
                   (unsigned long long)(now_ms() - t0));
    /* (rsx_vulkan_backend_init put colour bars into the target the presents show, F360_BOOT_CARD: they stay on the
     * screen until the game's first flip.) */
    s_phase = "idle";
    s_ready = rsx_ok ? 1 : 2;
    uint64_t next = now_ms(), shown = next;
    extern int cellGcm_fifo_more_after_flip(void);
    extern int cellGcm_fifo_put_moved(void);
    /* hw41: F360_IDLE_SLEEP=1: the plain millisecond's sleep as before */
    const int idle_sleep = getenv("F360_IDLE_SLEEP") && *getenv("F360_IDLE_SLEEP") == '1';
    extern volatile unsigned g_rsx_where[2];
    for (;;) {
        /* hw22: 1 ms, from 4. The game's main thread waits at the end of each frame for its last flip
         * (sc 141 from 0x36B720, 10-22% of it in hw21) and on labels the drain writes; the renderer, on a hardware
         * thread of its own, saw new commands up to 4 ms late. */
        /* hw40: not when the last drain stopped at a flip with the next frame's commands already there: the present
         * and the next drain follow at once (each frame waited at least this millisecond). */
        g_rsx_where[0] = 1u;   /* RW_IDLE */
        /* hw41: or until the game moves put (new commands), polled every ~10 us with the PPE's delay hint. On xsdk a 1 ms
         * sleep is ~2 ms (docs/HARDWARE.md, "Sleeps"), and while the walk slept the main thread's render thread polled its
         * label (frame chain: t11 waits for our drain to pass label 128). */
        if (!cellGcm_fifo_more_after_flip()) {
#if defined(F360_XSDK)
            if (!idle_sleep) {
                const uint32_t t0 = rh_tb();
                while (!cellGcm_fifo_put_moved() && rh_tb() - t0 < 49875u) {
                    const uint32_t t1 = rh_tb();
                    /* db16cyc (or 31,31,31): the PPE's delay hint, the core's other thread (the backend's worker) takes
                     * the issue slots; the thread's priority is left as it is. A nop where it means nothing. */
                    while (rh_tb() - t1 < 500u) __asm__ volatile("or 31,31,31");
                }
            } else
#endif
            usleep(1000);
        }
        g_rsx_where[0] = 2u;   /* RW_TICK */
        const uint64_t now = now_ms();
        int fired = 0;
        while ((int64_t)(now - next) >= 0 && fired < 240) {
            cellGcmTickVBlank();
            cellGcmTickFlip();
            if (cellGcm_take_flip_pending()) {
                s_flips++;
                if (rsx_ok) {
                    g_rsx_where[0] = 3u;   /* RW_PRESENT (hw40) */
                    step_begin(FIRST_FLIP); rsx_vulkan_backend_present(); if (flip_at_present()) cellGcmTickFlip(); step_end(FIRST_FLIP);
                    s_presents++;
                    shown = now_ms();
                }
            }
            step_begin(FIRST_DRAIN); cellGcm_rsx_process_fifo(); step_end(FIRST_DRAIN);
            g_rsx_where[0] = 2u;
            s_drains++;
            next += 16;
            fired++;
        }
        if (fired >= 240) next = now;
        if (cellGcm_take_flip_pending()) {
            s_flips++;
            if (rsx_ok) {
                g_rsx_where[0] = 3u;   /* RW_PRESENT (hw40) */
                step_begin(FIRST_FLIP); rsx_vulkan_backend_present(); if (flip_at_present()) cellGcmTickFlip(); step_end(FIRST_FLIP);
                s_presents++;
                shown = now_ms();
            }
        }
        step_begin(FIRST_DRAIN); cellGcm_rsx_process_fifo(); step_end(FIRST_DRAIN);
        s_drains++;
        if (rsx_ok && now_ms() - shown >= KEEPALIVE_MS) {
            g_rsx_where[0] = 3u;   /* RW_PRESENT (hw40) */
            step_begin(FIRST_AGAIN); rsx_vulkan_backend_present_again(); step_end(FIRST_AGAIN);
            s_agains++;
            shown = now_ms();
        }
    }
    return NULL;
}

/* Every ten seconds, where each guest thread's time went (hw16: the level ran at ~4.5 flips a second with SPU jobs
 * down to 30% of it, and nothing said where the rest was): the share of the window spent inside imports and
 * syscalls, the four imports and two syscalls that took most, and what is left, the game's own code. Then each SPURS
 * task's work between waits (it runs on a host thread of its own). Percentages of the window, so no clock rate. */
#if defined(F360_XSDK)
static void spu_prof_line(const char* l) { xsdk_log_write("%s", l); }   /* hw36 */
#endif

static void time_report(void)
{
    static uint32_t tb_prev, hle_prev[RH_TRAIL_SLOTS], sc_prev[RH_TRAIL_SLOTS];
    static uint32_t nid_prev[RH_TRAIL_SLOTS][RH_PROF_NIDS], nidc_prev[RH_TRAIL_SLOTS][RH_PROF_NIDS];
    static uint32_t sc_t_prev[RH_TRAIL_SLOTS][RH_PROF_SCS], scc_prev[RH_TRAIL_SLOTS][RH_PROF_SCS];
    static uint32_t task_ms_prev[RH_TASK_SLOTS], task_n_prev[RH_TASK_SLOTS];
    const uint32_t tb = rh_tb(), win = tb - tb_prev;
    const int first = tb_prev == 0;
    tb_prev = tb;
    for (unsigned i = 0; i < RH_TRAIL_SLOTS; i++) {
        rh_prof* p = &g_rh_prof[i];
        const uint32_t dh = p->hle_ticks - hle_prev[i], ds = p->sc_ticks - sc_prev[i];
        hle_prev[i] += dh; sc_prev[i] += ds;
        uint32_t dn[RH_PROF_NIDS], dnc[RH_PROF_NIDS], dsc[RH_PROF_SCS], dscc[RH_PROF_SCS];
        for (unsigned k = 0; k < RH_PROF_NIDS; k++) {
            dn[k] = p->nid[k].ticks - nid_prev[i][k]; nid_prev[i][k] += dn[k];
            dnc[k] = p->nid[k].calls - nidc_prev[i][k]; nidc_prev[i][k] += dnc[k];
        }
        for (unsigned k = 0; k < RH_PROF_SCS; k++) {
            dsc[k] = p->sc[k].ticks - sc_t_prev[i][k]; sc_t_prev[i][k] += dsc[k];
            dscc[k] = p->sc[k].calls - scc_prev[i][k]; scc_prev[i][k] += dscc[k];
        }
        if (first || !win || (!dh && !ds)) continue;
        if (i == 1u) {   /* hw69: t1's shares for cellGcmSys.c's [limits] line */
            extern volatile float g_f360_lim[16];
            uint32_t fw = 0;
            for (unsigned k = 0; k < RH_PROF_NIDS; k++) if (p->nid[k].key == 0x373523D4u) fw += dn[k];
            g_f360_lim[0] = (float)(1.0 - ((double)dh + ds) / win);
            g_f360_lim[1] = (float)((double)fw / win);
            g_f360_lim[2] = (float)((double)ds / win);
        }
        char line[480];
        size_t n = (size_t)snprintf(line, sizeof line, "[time] t%u: imports %.1f%% (", i, 100.0 * dh / win);
        for (unsigned r = 0; r < 4; r++) {                        /* the four imports that took most */
            unsigned best = RH_PROF_NIDS;
            for (unsigned k = 0; k < RH_PROF_NIDS; k++)
                if (dn[k] && (best == RH_PROF_NIDS || dn[k] > dn[best])) best = k;
            if (best == RH_PROF_NIDS) break;
            n += (size_t)snprintf(line + n, sizeof line - n, "%s%08X %.1f%% x%u", r ? ", " : "",
                                  (unsigned)p->nid[best].key, 100.0 * dn[best] / win, (unsigned)dnc[best]);
            dn[best] = 0;
            if (n >= sizeof line) break;
        }
        if (n < sizeof line) n += (size_t)snprintf(line + n, sizeof line - n, "), syscalls %.1f%% (", 100.0 * ds / win);
        for (unsigned r = 0; r < 3 && n < sizeof line; r++) {
            unsigned best = RH_PROF_SCS;
            for (unsigned k = 0; k < RH_PROF_SCS; k++)
                if (dsc[k] && (best == RH_PROF_SCS || dsc[k] > dsc[best])) best = k;
            if (best == RH_PROF_SCS) break;
            n += (size_t)snprintf(line + n, sizeof line - n, "%ssc %u from %06X %.1f%% x%u", r ? ", " : "",
                                  (unsigned)RH_SC_KEY_SC(p->sc[best].key), (unsigned)RH_SC_KEY_CALLER(p->sc[best].key),
                                  100.0 * dsc[best] / win, (unsigned)dscc[best]);
            dsc[best] = 0;
        }
        if (n < sizeof line)
            snprintf(line + n, sizeof line - n, "), game code %.1f%%", 100.0 - 100.0 * ((double)dh + ds) / win);
        xsdk_log_write("%s", line);
    }
    char tl[400];
    size_t n = 0;
    for (unsigned i = 0; i < RH_TASK_SLOTS && n < sizeof tl; i++) {
        const rh_task_ran* t = &g_rh_task_ran[i];
        if (!t->taskset) continue;
        const uint32_t dm = t->ms - task_ms_prev[i], dr = t->rounds - task_n_prev[i];
        task_ms_prev[i] += dm; task_n_prev[i] += dr;
        if (!first && t->taskset == 0x10071900u) { extern volatile float g_f360_lim[16]; g_f360_lim[3] = (float)dm / 10.0f; }   /* hw69 */
        if (!first && dr)
            n += (size_t)snprintf(tl + n, sizeof tl - n, " taskset %08X: %u ms of work in %u rounds;",
                                  (unsigned)t->taskset, (unsigned)dm, (unsigned)dr);
    }
    if (n) xsdk_log_write("[time] SPURS tasks over the last 10 s:%s", tl);
#if defined(F360_XSDK)
    { extern void f360_spu_prof_report(void (*out)(const char*));   /* hw36: the tasks' sampled call sites */
      f360_spu_prof_report(spu_prof_line); }
    /* hw42: newlib's heap (xsdk's sbrk, 4 KB pages): in use, held from the system, and the most held so far: what a heap
     * in 64 KB pages, committed ahead (a large-page commit that fails later can't be taken back), would have to hold */
    {   static size_t held_max;
        const struct mallinfo mi = mallinfo();
        if (mi.arena > held_max) held_max = mi.arena;
        xsdk_log_write("[mem] heap: %u KB in use, %u KB held from the system (most so far %u KB), %u big blocks %u KB",
                       (unsigned)(mi.uordblks >> 10), (unsigned)(mi.arena >> 10), (unsigned)(held_max >> 10),
                       (unsigned)mi.hblks, (unsigned)(mi.hblkhd >> 10)); }
#endif
}

/* forever360 (hw31): the title's free memory in MB, for the draw engine (g_rsx_free_mb_fn): short of it, idle
 * textures give their images back sooner. hw30's first RoboKing level ran it to 3 MB and a guest page could not be
 * committed. */
static unsigned rh_title_free_mb(void)
{
    MM_QUERY_STATISTICS_RESULT mm = { .size = sizeof mm };
    return NT_SUCCESS(MmQueryStatistics(&mm)) ? mm.title.available_pages / 256u : ~0u;
}

/* Once a second for two minutes, then every ten: where the renderer is, what it has done, and what each guest
 * thread last asked of the firmware (rehost_glue.c g_rh_trail; slot = guest thread id). It runs on hardware
 * thread 5, apart from the game and the renderer, and writes straight to the log, taking no stdio lock. */
static void* heartbeat(void* arg)
{
    (void)arg;
    f360_thread_place(F360_HW_SERVICE);
    for (unsigned s = 1;; s++) {
        (void)xsdk_thread_sleep(1000);
        { extern void cellSpurs_watch(void); cellSpurs_watch(); }   /* hw26: a stuck job chain walk names itself */
        if (s > 120 && s % 10) continue;
        /* The title's free memory (MmQueryStatistics, 4 KB pages): a console that runs out can freeze whole. */
        MM_QUERY_STATISTICS_RESULT mm = { .size = sizeof mm };
        const unsigned free_mb = NT_SUCCESS(MmQueryStatistics(&mm)) ? mm.title.available_pages / 256u : 0u;
        extern uint32_t rh_lazy_reserved_mb(void);
        /* The game's draws that reached the Vulkan backend and those it recorded for vulkan4xenon, and why the last
         * one that wasn't stopped: hw08 and hw10 drew nothing at all, each for its own reason. */
        extern uint32_t rsx_vulkan_backend_draw_stats(uint32_t* drawn, const char** last_skip);
        uint32_t drawn = 0;
        const char* skip = "";
        const uint32_t draws_in = rsx_vulkan_backend_draw_stats(&drawn, &skip);
        /* hw11: every draw was its own render pass, submission and wait (~4 ms each). With batching, the passes the
         * draws began and the submissions show how many draws each shares. */
        extern uint32_t rsx_vulkan_backend_gpu_stats(uint32_t* passes);
        uint32_t passes = 0;
        const uint32_t submits = rsx_vulkan_backend_gpu_stats(&passes);
        xsdk_log_write("[beat] %u s: rsx %s, flips %u presents %u again %u drains %u, draws %u (%u drawn, last skip: %s; "
                       "%u passes, %u submits), renderer stack %u KB, free %u MB "
                       "(%u MB reserved to first touch, %u demand commits), exceptions passed on %u (last %08X at %08X)",
                       s, s_phase, s_flips, s_presents, s_agains, s_drains, (unsigned)draws_in, (unsigned)drawn,
                       skip ? skip : "?", (unsigned)passes, (unsigned)submits, stack_used_kb(), free_mb,
                       (unsigned)rh_lazy_reserved_mb(), (unsigned)g_f360_demand_commits,
                       (unsigned)g_f360_exc_passed, (unsigned)g_f360_exc_code, (unsigned)g_f360_exc_iar);
        /* Per guest thread: the last import (and its caller) and the last syscall (its site, and the guest LR
         * there), with counts. xsdk_log_write takes 512 bytes a line, so five threads a line. */
        char trail[448];
        size_t n = 0;
        unsigned on_line = 0;
        for (unsigned i = 0; i < RH_TRAIL_SLOTS; i++) {
            const rh_trail* t = &g_rh_trail[i];
            if (!t->hle_calls && !t->sc_calls) continue;
            n += (size_t)snprintf(trail + n, sizeof trail - n, " | t%u nid %08X<-%06X x%u sc %u@%06X<-%06X x%u", i,
                                  (unsigned)t->nid, (unsigned)t->nid_lr, (unsigned)t->hle_calls, (unsigned)t->sc,
                                  (unsigned)t->sc_site, (unsigned)t->sc_lr, (unsigned)t->sc_calls);
            if (n >= sizeof trail) n = sizeof trail - 1;
            if (++on_line == 5) { xsdk_log_write("[beat] %u s:%s", s, trail); n = 0; on_line = 0; trail[0] = 0; }
        }
        if (on_line) xsdk_log_write("[beat] %u s:%s", s, trail);
        if (s % 10 == 0) time_report();
        /* Out of the file system's cache onto the USB (xsdk patch 0004): hw07 froze and the log ended at the 8 s beat,
         * which may only be where the cache was last written, not where the console stopped. */
        xsdk_log_flush();
    }
    return NULL;
}
#else
static void* frame_clock(void* arg)
{
    (void)arg;
    for (;;) {
        cellGcmTickVBlank();
        cellGcmTickFlip();
        if (cellGcm_take_flip_pending()) s_flips++;
        cellGcm_rsx_process_fifo();
        usleep(16000);
    }
    return NULL;
}
#endif

/* A page the scan below can read: a one-byte write from it into a pipe fails with EFAULT where a load would fault.
 * The scan of 0xC0000000 used to end every timed qemu run with exit 139 after its time limit, in the watchdog thread,
 * with the main thread's frame looking like a crash (hw14q1/q2). */
static int page_readable(const void* p)
{
#if defined(__linux__)
    static int fds[2] = { -1, -1 };
    if (fds[0] < 0 && pipe(fds) != 0) return 1;
    char c;
    if (write(fds[1], p, 1) != 1) return 0;
    if (read(fds[0], &c, 1) != 1) return 0;
#else
    (void)p;
#endif
    return 1;
}

/* Memory the guest used, for the console's budget (condition C5): per region, the 64 KB pages that aren't all zero
 * and the highest one. Untouched pages of the test host's lazily backed regions read as zero. */
static void report_memory_use(void)
{
    for (size_t i = 0; i < sizeof k_regions / sizeof k_regions[0]; i++) {
        unsigned used = 0;
        uint32_t high = 0;
        for (uint32_t off = 0; off < k_regions[i].size; off += 0x10000) {
            const uint64_t* p = (const uint64_t*)(uintptr_t)(k_regions[i].addr + off);
            if (!page_readable(p)) continue;
            int nz = 0;
            for (unsigned w = 0; w < 0x10000 / 8; w += 8) if (p[w] | p[w + 1] | p[w + 2] | p[w + 3]) { nz = 1; break; }
            if (!nz) for (unsigned w = 0; w < 0x10000 / 8; w++) if (p[w]) { nz = 1; break; }
            if (nz) { used++; high = off + 0x10000; }
        }
        fprintf(stderr, "[rehost] memory %-36s 0x%08X: %u MB touched, high-water +0x%08X (%u MB)\n",
                k_regions[i].what, k_regions[i].addr, used / 16, high, high >> 20);
    }
}

static void* watchdog(void* arg)
{
    const unsigned secs = (unsigned)(uintptr_t)arg;
    for (unsigned s = 0; s < secs; s++) {
        sleep(1);
        if ((s + 1) % 10 == 0) fprintf(stderr, "[rehost] %u s, %u flips\n", s + 1, s_flips);
    }
    fprintf(stderr, "[rehost] time limit (%u s): %u flips -- exiting\n", secs, s_flips);
#if !defined(F360_XSDK)
    extern void spu_async_report_stacks(void);
    spu_async_report_stacks();   /* first, as report_memory_use's scan once ended the process (exit 139) */
    fflush(stderr);
#endif
    report_memory_use();
    fflush(stderr);
    _exit(0);
    return NULL;
}

int main(int argc, char** argv)
{
    f360_apply_env_defaults();
#if defined(F360_XSDK)
    /* The console: everything beside the XEX (game:\), the disc's files in disc\ (PS3_GAME\USRDIR\...). The guest
     * ranges were reserved by xsdk_title_preheap (platform/rehost_xsdk.c). No time limit. */
    extern void rh_report_ranges(void);
    const char* elf_path = "EBOOT.elf";
    const char* patch_path = "rehost.bin";
    const char* game_root = "disc";
    const unsigned time_limit = 0;
    (void)argc; (void)argv;
    ps3_stdio_init();
    rh_install_fault_handler();
    {   extern void rh_memory_init(void);   /* platform/rehost_xsdk.c: memory on first touch, if its self-test passes */
        rh_memory_init(); }
    f360_watch_start();
    {   extern void f360_microbench(void);   /* platform/rehost_xsdk.c (hw35): the machine's costs, once */
        f360_microbench(); }
    rh_report_ranges();
    {   /* Save data's scratch defaults to 0x024E0000, inside xsdk's own heap on the console. */
        extern int32_t cellSaveData_set_scratch_region(uint32_t base, uint32_t size);
        const int32_t sr = cellSaveData_set_scratch_region(RH_SAVEDATA_SCRATCH, 0x20000u);
        xsdk_log_write("[rehost] save data scratch at 0x%08X: %d", RH_SAVEDATA_SCRATCH, (int)sr);
    }
#else
    if (argc < 4) { fprintf(stderr, "usage: %s <EBOOT.elf> <rehost.bin> <game root> [seconds]\n", argv[0]); return 2; }
    const char* elf_path = argv[1];
    const char* patch_path = argv[2];
    const char* game_root = argv[3];
    const unsigned time_limit = argc > 4 ? (unsigned)atoi(argv[4]) : 60;
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    ps3_stdio_init();
    install_fault_handler();

    for (size_t i = 0; i < sizeof k_regions / sizeof k_regions[0]; i++)
        if (rh_map_fixed(k_regions[i].addr, k_regions[i].size)) return 1;
    {   /* F360_TEX_LOG=2: no renderer here, so a backend that only hashes the textures the game binds, to compare its
         * guest bytes with the PC's (hw12: the console's DXT textures came out as noise). */
        const char* e = getenv("F360_TEX_LOG");
        if (e && e[0] == '2') {
            extern void rsx_texlog_backend_install(void);
            rsx_texlog_backend_install();
            fprintf(stderr, "[rehost] F360_TEX_LOG=2: texture binds hashed\n");
        }
    }
#endif

    for (size_t i = 0; i < sizeof k_f360_env_defaults / sizeof k_f360_env_defaults[0]; i++) {
        const char* v = getenv(k_f360_env_defaults[i][0]);
        fprintf(stderr, "[rehost] %s=%s\n", k_f360_env_defaults[i][0], v ? v : "(unset)");
    }

    rh_image img;
    memset(&img, 0, sizeof img);
    img.window_lo = 0x00070000u;
    if (rh_load(elf_path, patch_path, &img)) return 1;

    ppu_vfs_root = game_root;
    ppu_hle_init();
    ppu_sysprx_register();
    j360_hle_register();
    ppu_fs_register();
    lv2_init_syscalls();
    rh_install_runtime_hooks();

    pthread_t th;
#if defined(F360_XSDK)
    { extern unsigned (*g_rsx_free_mb_fn)(void); g_rsx_free_mb_fn = rh_title_free_mb; }   /* hw31: rsx_draw_engine.c */
    pthread_create(&th, NULL, heartbeat, NULL);
    {   /* the renderer runs on this thread: a stack of its own size */
        pthread_attr_t at;
        pthread_attr_init(&at);
        pthread_attr_setstacksize(&at, RENDER_STACK);
        pthread_create(&th, &at, frame_clock, NULL);
        pthread_attr_destroy(&at);
    }
    /* The renderer is set up before the game runs: the game's first GPU wait needs the FIFO drained, and a set-up
     * that stops then stops alone, in the log, with the game not yet started. */
    {
        const uint64_t t0 = now_ms();
        while (!s_ready && now_ms() - t0 < RENDER_WAIT_MS) usleep(10000);
        if (s_ready == 1)
            xsdk_log_write("[rehost] renderer ready after %llu ms; entering the game",
                           (unsigned long long)(now_ms() - t0));
        else
            xsdk_log_write("[rehost] renderer %s after %llu ms (at '%s'); entering the game anyway",
                           s_ready ? "failed" : "not ready", (unsigned long long)(now_ms() - t0), s_phase);
    }
#else
    {   /* the renderer runs on this thread: a stack of its own size */
        pthread_attr_t at;
        pthread_attr_init(&at);
        pthread_attr_setstacksize(&at, 1u << 20);
        pthread_create(&th, &at, frame_clock, NULL);
        pthread_attr_destroy(&at);
    }
#endif
    if (time_limit) pthread_create(&th, NULL, watchdog, (void*)(uintptr_t)time_limit);

    /* The main thread: what ppu_run sets up (runtime/ppu/ppu_loader.cpp). */
    static ppu_context ctx;
    memset(&ctx, 0, sizeof ctx);
    ctx.thread_id = ppu_thread_register_main_priority(1001);
    ppu_thread_set_main_stack(STACK_TOP - STACK_SIZE, STACK_SIZE);
    g_active_ctx = &ctx;

    /* argv/envp below the stack top, an 0x80-byte entry frame under them. */
    const char* boot = "/dev_bdvd/PS3_GAME/USRDIR/EBOOT.BIN";
    const uint32_t top = STACK_TOP & ~0x1Fu;
    const uint32_t str = top - 0x40;
    const uint32_t argv_base = str - 0x20;
    const uint32_t sp = (argv_base - 0x80) & ~0x1Fu;
    memset((void*)(uintptr_t)sp, 0, top - sp);
    memcpy((void*)(uintptr_t)str, boot, strlen(boot) + 1);
    vm_write32(argv_base + 4, str);   /* argv[0] (8-byte slots, pointer in the low word); argv[1], envp[0] = 0 */

    const uint64_t args[9] = { 1, argv_base, argv_base + 16, 0, 1, img.tls_va, img.tls_filesz, img.tls_memsz,
                               0x100000 };
    const uint32_t code = vm_read32(img.entry_opd);
    fprintf(stderr, "[rehost] entering 0x%08X (guest 0x%08X) toc 0x%08X sp 0x%08X\n", code,
            rh_guest_code(code), img.toc, sp);
    uint64_t out[2] = { 0, 0 };
    rh_enter(code, img.toc, sp, args, out);
    fprintf(stderr, "[rehost] the entry function returned 0x%llX\n", (unsigned long long)out[0]);
    return 0;
}
