/* journey360 re-host boot (from forever360): maps guest memory, loads and patches the EBOOT, brings up ps3recomp's firmware layer and
 * enters the game's own code on the main thread (what ps3recomp's template main.cpp and ppu_run do in a lifted build).
 *
 *   f360 <EBOOT.elf> <rehost.bin> <game root (holds PS3_GAME)> [seconds]
 */
#include "ppu_recomp.h"
#include "rehost.h"
#include "f360_defaults.h"

#include <pthread.h>
#if defined(F360_XSDK) || defined(__linux__)
#include <malloc.h>   /* mallinfo (hw42) */
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>   /* journey360: mkdir (the console's shader caches) */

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
unsigned long long rh_flips(void) { return s_flips; }   /* journey360: platform/j360_jobrec.c */

#if defined(__linux__)
#include <signal.h>
#include <ucontext.h>
#include <sys/syscall.h>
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
    {   /* every GPR, and the 0x40 bytes at each one that points into guest memory */
        const unsigned long* g = (const unsigned long*)uc->uc_mcontext.regs->gpr;
        fprintf(stderr, "[rehost] gprs:");
        for (int k = 0; k < 32; k++) fprintf(stderr, "%s r%d=%lX", k % 8 ? "" : "\n ", k, g[k]);
        fprintf(stderr, "\n");
        for (int k = 3; k < 32; k++) {
            const unsigned long v = g[k];
            if (v < 0x10000ul || v >= 0x30000000ul || (v & 3)) continue;
            fprintf(stderr, "[rehost]  r%d -> %08X %08X %08X %08X %08X %08X %08X %08X %08X %08X %08X %08X %08X %08X\n", k,
                    vm_read32(v), vm_read32(v + 4), vm_read32(v + 8), vm_read32(v + 12), vm_read32(v + 16),
                    vm_read32(v + 20), vm_read32(v + 24), vm_read32(v + 28), vm_read32(v + 32), vm_read32(v + 36),
                    vm_read32(v + 40), vm_read32(v + 44), vm_read32(v + 48), vm_read32(v + 52));
        }
    }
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
/* J360_SAMPLE_MAIN=1: once a second the watchdog signals the game's main thread (SIGUSR2) and this prints where its
 * guest code is (PC, LR, back chain): a main thread spinning in guest code, with no import or syscall to show in the
 * trail. The test host only. */
static pthread_t s_main_thread;
static void on_sample(int sig, siginfo_t* si, void* uc_)
{
    (void)sig; (void)si;
    ucontext_t* uc = (ucontext_t*)uc_;
    const unsigned long nip = uc->uc_mcontext.regs->nip, lr = uc->uc_mcontext.regs->link;
    char line[512];
    /* the main thread (J360_SAMPLE_MAIN), or a job chain walk's (J360_SAMPLE_WALKS): host nip/lr as well, for code
     * outside the guest image (lifted SPU jobs; work/wsl_sym.sh names them) */
    int n = pthread_equal(pthread_self(), s_main_thread)
        ? snprintf(line, sizeof line, "[sample] main")
        : snprintf(line, sizeof line, "[sample] tid %ld", (long)syscall(SYS_gettid));
    n += snprintf(line + n, sizeof line - n, " host nip %lX lr %lX", nip, lr);
    n += snprintf(line + n, sizeof line - n, " at 0x%08X lr 0x%08X r3 %08lX r4 %08lX r31 %08lX chain:", rh_guest_code(nip),
                     rh_guest_code(lr), uc->uc_mcontext.regs->gpr[3] & 0xFFFFFFFFul,
                     uc->uc_mcontext.regs->gpr[4] & 0xFFFFFFFFul, uc->uc_mcontext.regs->gpr[31] & 0xFFFFFFFFul);
    unsigned long sp = uc->uc_mcontext.regs->gpr[1];
    for (int k = 0; k < 12 && sp && sp < 0x100000000ul && n < (int)sizeof line - 12; k++) {
        const uint32_t next = vm_read32((uint32_t)sp + 4);
        if (!next || next <= sp) break;
        const uint32_t ra = vm_read32(next + 20);
        n += snprintf(line + n, sizeof line - n, " %06X", rh_guest_code(ra) ? rh_guest_code(ra) : ra);
        sp = next;
    }
    line[n++] = '\n';
    (void)!write(2, line, (size_t)n);
}
static void install_fault_handler(void)
{
    if (getenv("J360_SAMPLE_MAIN") || getenv("J360_SAMPLE_WALKS")) {
        struct sigaction ss;
        memset(&ss, 0, sizeof ss);
        ss.sa_sigaction = on_sample;
        ss.sa_flags = SA_SIGINFO | SA_RESTART;
        sigaction(SIGUSR2, &ss, NULL);
    }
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
#if defined(__linux__)
static void sample_main(void)
{
    static int on = -1, walks = -1;
    if (on < 0) on = getenv("J360_SAMPLE_MAIN") ? 1 : 0;
    if (on && s_main_thread) pthread_kill(s_main_thread, SIGUSR2);
    /* J360_SAMPLE_WALKS=1: each second, every job chain walk 5 s or more on one command (cellSpurs_stuck_walks) */
    if (walks < 0) walks = getenv("J360_SAMPLE_WALKS") ? 1 : 0;
    if (walks) {
        extern int cellSpurs_stuck_walks(unsigned long* tids, int max, unsigned long long ms);
        unsigned long tids[16];
        const int n = cellSpurs_stuck_walks(tids, 16, 5000);
        for (int i = 0; i < n; i++) syscall(SYS_tgkill, (long)getpid(), (long)tids[i], SIGUSR2);
    }
}
#else
static void sample_main(void) {}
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
enum { RENDER_STACK = 512u << 10 };   /* journey360 (sixth console boot): 2 MB before; the heartbeat says 46 KB used */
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
    /* journey360 (round 11): with nothing to do it polls F360_IDLE_POLL_US (default 100) for new commands, then sleeps to
     * the kernel's next tick (~1 ms). Until then it polled a whole millisecond over and over at the default priority and
     * never slept, so nothing of a lower priority ever ran on its hardware thread: the job worker there took a job on the
     * ninth console boot and stood in it for good, and the game with it. F360_IDLE_SPIN=1: as before, for a test. */
    const int idle_spin = getenv("F360_IDLE_SPIN") && *getenv("F360_IDLE_SPIN") == '1';
    const char* const poll_us = getenv("F360_IDLE_POLL_US");
    const uint32_t idle_poll = idle_spin ? 49875u : (poll_us && *poll_us ? (uint32_t)atoi(poll_us) : 100u) * 50u;
    extern volatile unsigned g_rsx_where[2];
    for (;;) {
        /* hw22: 1 ms, from 4. The game's main thread waits at the end of each frame for its last flip
         * (sc 141 from 0x36B720, 10-22% of it in hw21) and on labels the drain writes; the renderer, on a hardware
         * thread of its own, saw new commands up to 4 ms late. */
        /* hw40: not when the last drain stopped at a flip with the next frame's commands already there: the present
         * and the next drain follow at once (each frame waited at least this millisecond). */
        g_rsx_where[0] = 1u;   /* RW_IDLE */
        /* hw41: or until the game moves put (new commands), polled every ~10 us with the PPE's delay hint (above: a short
         * poll, then a sleep). On xsdk a 1 ms
         * sleep is ~2 ms (docs/HARDWARE.md, "Sleeps"), and while the walk slept the main thread's render thread polled its
         * label (frame chain: t11 waits for our drain to pass label 128). */
        if (!cellGcm_fifo_more_after_flip()) {
            int moved = 0;
            {
                const uint32_t t0 = rh_tb();
                while (!(moved = cellGcm_fifo_put_moved()) && rh_tb() - t0 < idle_poll) {
                    const uint32_t t1 = rh_tb();
                    /* db16cyc (or 31,31,31): the PPE's delay hint, the core's other thread (the backend's worker) takes
                     * the issue slots; the thread's priority is left as it is. A nop where it means nothing. */
                    while (rh_tb() - t1 < 500u) __asm__ volatile("or 31,31,31");
                }
            }
            if (!moved && !idle_spin) usleep(200);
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
    /* journey360 (2026-12-17): the title's pages by kind (MmQueryStatistics, 4 KB pages, in MB). The second console boot
     * ran out at the title with free 1 MB; this says whose: the image, thread stacks (committed whole), virtual memory
     * (guest pages, newlib's heap and its big blocks), physical memory (vulkan4xenon's images and buffers), the file
     * cache. */
    {   MM_QUERY_STATISTICS_RESULT mm = { .size = sizeof mm };
        if (NT_SUCCESS(MmQueryStatistics(&mm))) {
            const MM_QUERY_STATISTICS_SECTION* t = &mm.title;
            xsdk_log_write("[mem] title MB: free %u, image %u, stacks %u, virtual %u, physical %u, heap %u, pool %u, "
                           "page tables %u, file cache %u (all %u of %u)", t->available_pages / 256u, t->image_pages / 256u,
                           t->stack_pages / 256u, t->virtual_pages / 256u, t->physical_pages / 256u, t->heap_pages / 256u,
                           t->pool_pages / 256u, t->page_table_pages / 256u, t->cache_pages / 256u,
                           (t->available_pages + t->image_pages + t->stack_pages + t->virtual_pages + t->physical_pages +
                            t->heap_pages + t->pool_pages + t->page_table_pages + t->cache_pages) / 256u,
                           mm.total_physical_pages / 256u);
        } }
    {   extern void rh_guest_commit_report(void);   /* journey360 (sixth boot): committed guest memory by range */
        rh_guest_commit_report(); }
    {   extern void rh_gpu_pool_report(void);
        rh_gpu_pool_report(); }
#endif
}

/* forever360 (hw31): the title's free memory in MB, for the draw engine (g_rsx_free_mb_fn): short of it, idle
 * textures give their images back sooner. hw30's first RoboKing level ran it to 3 MB and a guest page could not be
 * committed. */
static unsigned rh_title_free_mb(void)
{
    extern uint32_t pgr_op_free_mb(void);           /* journey360: platform/rehost_xsdk.c, */
    extern unsigned rh_gpu_pool_free_mb(void);      /* and what is left of the graphics memory taken at boot */
    const uint32_t free_mb = pgr_op_free_mb();
    return free_mb == ~0u ? ~0u : free_mb + rh_gpu_pool_free_mb();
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
        {   /* J360_VMX_COUNT=1: the emulated AltiVec sites that ran (rehost.c) */
            extern int rh_vmx_hits_text(unsigned* at, char* out, size_t size);
            unsigned at = 0;
            while (rh_vmx_hits_text(&at, trail, sizeof trail)) xsdk_log_write("[vmx] %u s:%s", s, trail); }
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
    /* journey360: RSX_REPLAY_CAPTURE=<file>: the draw engine runs (on a backend that draws nothing) and each flip is
     * presented as on the console, so the capture holds what the console's renderer would be given
     * (platform/capture_linux64.c, tools/rsx_replay_vk.c). */
    extern int j360_capture_start(void);
    extern void rsx_draw_engine_present(void);
    const int capture = j360_capture_start();
    if (capture) fprintf(stderr, "[rehost] draw engine on for RSX_REPLAY_CAPTURE\n");
    f360_thread_place(F360_HW_RENDER);
    /* J360_SCHED_SPIN=1: awake all the time, as the console's renderer was until round 11 (with J360_HW_SCHED) */
    const int spin = getenv("J360_SCHED_SPIN") && *getenv("J360_SCHED_SPIN") == '1';
    for (unsigned tick = 1;; tick++) {
        if (tick % 625 == 0) {   /* ~10 s: J360_VMX_COUNT=1's emulated AltiVec sites that ran (rehost.c) */
            extern int rh_vmx_hits_text(unsigned* at, char* out, size_t size);
            char line[448];
            unsigned at = 0;
            while (rh_vmx_hits_text(&at, line, sizeof line))
                fprintf(stderr, "[vmx] flip %u:%s\n", (unsigned)s_flips, line);
        }
        cellGcmTickVBlank();
        cellGcmTickFlip();
        if (cellGcm_take_flip_pending()) {
            s_flips++;
            if (capture) rsx_draw_engine_present();
        }
        cellGcm_rsx_process_fifo();
        if (spin) { extern unsigned long long ps3_ms_now(void); const unsigned long long t0 = ps3_ms_now(); while (ps3_ms_now() - t0 < 16) { } }
        else usleep(16000);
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
    /* journey360: F360_MEMMAP=1: main memory and RSX local by 8 MB: the 64 KB pages with data, and of those the ones
     * holding one 32-bit value throughout (a fill: a clear, a debug paint) with the commonest such values, for the
     * console's memory budget. */
    if (!getenv("F360_MEMMAP")) return;
    static const uint32_t areas[] = { 0x00070000u, 0x1FF90000u, 0xC0000000u, 0x10000000u };
    for (int r = 0; r < 2; r++) {
        const uint32_t base = areas[2 * r], size = areas[2 * r + 1];
        struct { uint32_t v, n; } fills[8] = { { 0, 0 } };
        unsigned tot_used = 0, tot_fill = 0;
        for (uint32_t b0 = 0; b0 < size; b0 += 0x800000u) {
            unsigned used = 0, fill = 0;
            for (uint32_t off = b0; off < b0 + 0x800000u && off < size; off += 0x10000) {
                const uint32_t* p = (const uint32_t*)(uintptr_t)(base + off);
                if (!page_readable(p)) continue;
                const uint32_t v0 = p[0];
                int nz = 0, uni = 1;
                for (unsigned w = 0; w < 0x10000 / 4; w++) { if (p[w]) nz = 1; if (p[w] != v0) uni = 0; if (nz && !uni) break; }
                if (!nz) continue;
                used++;
                if (uni) {
                    fill++;
                    int k = 0;
                    for (; k < 8 && fills[k].n && fills[k].v != v0; k++) {}
                    if (k < 8) { fills[k].v = v0; fills[k].n++; }
                }
            }
            tot_used += used; tot_fill += fill;
            if (used) fprintf(stderr, "[memmap] 0x%08X +%3u MB: %4u KB with data, %4u KB of them one value\n", base, b0 >> 20,
                              used * 64, fill * 64);
        }
        fprintf(stderr, "[memmap] 0x%08X: %u MB with data, %u MB one value:", base, tot_used / 16, tot_fill / 16);
        for (int k = 0; k < 8 && fills[k].n; k++) fprintf(stderr, " %08X x%u", fills[k].v, fills[k].n);
        fprintf(stderr, "\n");
    }
}

#if defined(__linux__)
#include <sys/mman.h>
#include "vm.h"
/* journey360 (2026-12-17): the guest memory the game has touched, by region, as the console would commit it. The second
 * console boot ran out of memory at the title (free 1 MB at 40 s, a 260 KB malloc refused, the game faulting on it):
 * the console commits a guest page where it is first touched (64 KB at a time in its large-page ranges) and a file
 * read's whole destination, so these pages are what the game costs there. RH_RESIDENCY=0: off. */
static void rh_residency_report(unsigned secs)
{
    static int on = -1;
    if (on < 0) { const char* e = getenv("RH_RESIDENCY"); on = !(e && e[0] == '0'); }
    if (!on) return;
    extern uint8_t* vm_base;
    static const struct { const char* name; uint32_t lo, hi; } k[] = {
        { "eboot+prx", 0x00070000u, 0x01000000u }, { "hle", 0x04000000u, 0x08000000u },
        { "spu", VM_SPU_BASE, VM_SPU_BASE + 0x00200000u }, { "segments", 0x0D000000u, 0x0E000000u },
        { "user", 0x10000000u, 0x1D800000u }, { "stacks", VM_STACK_BASE, VM_STACK_BASE + 0x02000000u },
        { "rsx-local", VM_RSX_LOCAL_BASE, VM_RSX_LOCAL_BASE + 0x0F900000u },   /* the console's 249 MB */
    };
    unsigned char vec[16];
    char line[768]; size_t n = 0; unsigned tot4 = 0, tot64 = 0, z_tot = 0;
    for (unsigned r = 0; r < sizeof k / sizeof k[0]; r++) {
        unsigned p4 = 0, c64 = 0, z64 = 0;
        for (uint32_t c = k[r].lo; c < k[r].hi; c += 0x10000u) {   /* a 64 KB chunk at a time: parts may be unmapped */
            if (mincore(vm_base + c, 0x10000u, vec) != 0) continue;
            {   extern int j360_pager_managed(uint32_t ea);   /* its report says; reading a block would open it */
                if (j360_pager_managed(c)) continue; }
            unsigned any = 0;
            for (unsigned i = 0; i < 16; i++) { p4 += vec[i] & 1u; any |= vec[i] & 1u; }
            c64 += any;
            if (any) {   /* resident and all zero: a chunk the console could give back and take again on first touch */
                const uint64_t* w = (const uint64_t*)(vm_base + c);
                uint64_t o = 0;
                for (unsigned i = 0; i < 0x10000u / 8u && !o; i++) o |= w[i];
                z64 += !o;
            }
        }
        z_tot += z64;
        tot4 += p4 >> 8; tot64 += c64 >> 4;
        n += (size_t)snprintf(line + n, sizeof line - n, " %s %u/%u (%u zero)", k[r].name, p4 >> 8, c64 >> 4, z64 >> 4);
        if (n >= sizeof line) n = sizeof line - 1;
    }
    fprintf(stderr, "[resident] %u s, MB in 4 KB pages / in 64 KB chunks:%s; all %u/%u (%u zero)\n", secs, line, tot4, tot64,
            z_tot >> 4);
}
#endif

static void* watchdog(void* arg)
{
    const unsigned secs = (unsigned)(uintptr_t)arg;
    for (unsigned s = 0; s < secs; s++) {
        sleep(1);
        if ((s + 1) % 10 == 0) {
            fprintf(stderr, "[rehost] %u s, %u flips\n", s + 1, s_flips);
#if defined(__linux__)
            rh_residency_report(s + 1);
#endif
#if defined(__GLIBC__)
            /* journey360 (round 8): the test host's heap, against the console's 48 MB (xsdk_heap_reserve_limit). The first
             * console boot stopped at a pool sized for forever360's game; this host's 64-bit pointers make its figure a little
             * high. */
            {   static size_t held_max;
                const struct mallinfo2 mi = mallinfo2();
                if (mi.arena + mi.hblkhd > held_max) held_max = mi.arena + mi.hblkhd;
                fprintf(stderr, "[mem] heap: %zu KB in use, %zu KB held (most so far %zu KB), %zu big blocks %zu KB\n",
                        (mi.uordblks + mi.hblkhd) >> 10, (mi.arena + mi.hblkhd) >> 10, held_max >> 10, mi.hblks, mi.hblkhd >> 10); }
#endif
            /* each guest thread's last import (and caller) and last syscall (its site and the LR there), as the
             * console's heartbeat writes them */
            for (unsigned i = 0; i < RH_TRAIL_SLOTS; i++) {
                const rh_trail* t = &g_rh_trail[i];
                if (!t->hle_calls && !t->sc_calls) continue;
                fprintf(stderr, "[trail] %u s: t%u nid %08X<-%06X x%u sc %u@%06X<-%06X x%u\n", s + 1, i, (unsigned)t->nid,
                        (unsigned)t->nid_lr, (unsigned)t->hle_calls, (unsigned)t->sc, (unsigned)t->sc_site,
                        (unsigned)t->sc_lr, (unsigned)t->sc_calls);
            }
            { extern void cellSpurs_watch(void); cellSpurs_watch(); }
            /* J360_PEEK=addr[:words][,addr[:words]...] (hex guest addresses): those words each 10 s, for a value
             * the game waits on (journey360: the SandTex counter the main thread polls) */
            { const char* pk = getenv("J360_PEEK");
              while (pk && *pk) {
                  char* end; const unsigned long a = strtoul(pk, &end, 16); unsigned n = 4;
                  if (*end == ':') n = (unsigned)strtoul(end + 1, &end, 10);
                  if (n > 32) n = 32;
                  fprintf(stderr, "[peek] %u s: 0x%08lX:", s + 1, a);
                  for (unsigned k = 0; k < n; k++)
                      fprintf(stderr, " %08X", (unsigned)((const volatile uint32_t*)(uintptr_t)(a & ~3ul))[k]);
                  fputc('\n', stderr);
                  pk = *end == ',' ? end + 1 : NULL;
              } }
        }
        sample_main();
        {   /* J360_RING=1: workload 0's job ring (0xE92400: +0x10 write, +0x90 read), each second */
            static int on = -1;
            if (on < 0) on = getenv("J360_RING") ? 1 : 0;
            if (on) {
                const uint32_t* r = (const uint32_t*)(uintptr_t)0xE92400u;
                const uint32_t w = r[4], rd = r[0x90 / 4];
                const uint32_t* e = (const uint32_t*)(uintptr_t)rd;
                extern unsigned long long g_probe_hits[16];
                extern _Atomic unsigned long long g_spu_count_ea_gets, g_spu_count_flag_puts;
                fprintf(stderr, "[ring] %u s: write %08X read %08X (%d queued) at read: %08X %08X %08X %08X | job gets %llu, "
                                "flag puts %llu, probes %llu %llu %llu %llu %llu %llu %llu %llu\n",
                        s + 1, w, rd, rd && w ? (int)((w - rd) & 0x7FFF) / 32 : -1, rd ? e[0] : 0, rd ? e[1] : 0,
                        rd ? e[2] : 0, rd ? e[3] : 0, (unsigned long long)g_spu_count_ea_gets,
                        (unsigned long long)g_spu_count_flag_puts, g_probe_hits[0], g_probe_hits[1], g_probe_hits[2],
                        g_probe_hits[3], g_probe_hits[4], g_probe_hits[5], g_probe_hits[6], g_probe_hits[7]);
            }
        }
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

#if defined(F360_XSDK)
/* journey360 (sixth console boot): j360_env.txt beside default.xex, one NAME=value a line (# starts a comment), set
 * before the built-in defaults (f360_defaults.h), which a variable already set overrides: switches for a console run
 * without a rebuild (J360_TEX_RELEASE=0, J360_FP16_TARGETS=16, ...). Logged once the log is up. */
static char s_env_file_log[512];
static void j360_env_file(void)
{
    FILE* f = fopen("j360_env.txt", "r");
    if (!f) return;
    char line[256];
    size_t used = 0;
    while (fgets(line, sizeof line, f)) {
        char* p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '#' || *p == '\r' || *p == '\n' || !*p) continue;
        char* eq = strchr(p, '=');
        if (!eq || eq == p) continue;
        *eq = 0;
        char* v = eq + 1;
        size_t n = strlen(v);
        while (n && (v[n - 1] == '\r' || v[n - 1] == '\n' || v[n - 1] == ' ' || v[n - 1] == '\t')) v[--n] = 0;
        char* k = p + strlen(p);
        while (k > p && (k[-1] == ' ' || k[-1] == '\t')) *--k = 0;
        setenv(p, v, 1);
        if (used < sizeof s_env_file_log - 2u) {
            const int w = snprintf(s_env_file_log + used, sizeof s_env_file_log - used, "%s%s=%s", used ? " " : "", p, v);
            if (w > 0) used += (size_t)w < sizeof s_env_file_log - used ? (size_t)w : sizeof s_env_file_log - used - 1u;
        }
    }
    fclose(f);
    if (!used) snprintf(s_env_file_log, sizeof s_env_file_log, "(nothing set)");
}
#endif

int main(int argc, char** argv)
{
#if defined(F360_XSDK)
    j360_env_file();
#else
    { extern void j360_sched_start(void); j360_sched_start(); }   /* before any other thread: J360_HW_SCHED */
#endif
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
    if (s_env_file_log[0]) xsdk_log_write("[rehost] j360_env.txt: %s", s_env_file_log);
    {   extern void rh_memory_init(void);   /* platform/rehost_xsdk.c: memory on first touch, if its self-test passes */
        rh_memory_init(); }
    f360_watch_start();
    {   extern void f360_microbench(void);   /* platform/rehost_xsdk.c (hw35): the machine's costs, once */
        f360_microbench(); }
    rh_report_ranges();
    {   /* journey360: the shaders are compiled on the console the first time each is drawn (no PC build makes a pack
         * for Journey): glslang's SPIR-V in cache\spirv (PS3RECOMP_SPIRV_CACHE, f360_defaults.h) and vulkan4xenon's
         * Xenos containers in cache\xsc-<version>, both kept for the next run. */
        extern void v4x_set_shader_cache(const char* directory);
        (void)mkdir("cache", 0777);
        (void)mkdir("cache/spirv", 0777);
        v4x_set_shader_cache("cache");
    }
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
    {   extern void rh_host_pager_init(void);   /* journey360: J360_PAGER_BUDGET=<MB>, the pager as on the console */
        rh_host_pager_init(); }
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
    {   /* journey360: the raw sys_fs layer (the game's libc fopen: Data/Scripts/Credits.txt) under the same root; it
         * resolved against the working directory and the credits load got NULL and faulted (run48, ~45 s in). */
        extern char g_sys_fs_root[512];
        snprintf(g_sys_fs_root, sizeof g_sys_fs_root, "%s", game_root);
    }
    ppu_hle_init();
    ppu_sysprx_register();
    j360_hle_register();
    ppu_fs_register();
    lv2_init_syscalls();
    rh_install_runtime_hooks();

    {   /* round 12: the jobs written for the Xenon (native/j360_native.c); the job programs' addresses, all in .rodata.
         * Round 13: on the console too; the tenth boot ran every job lifted, as this stood under the #if below. */
        extern uint32_t g_spu_job_ro_begin, g_spu_job_ro_end;
        extern int (*(*g_spu_native_find)(uint32_t))(const uint32_t*, uint32_t);
        extern int (*j360_native_find(uint32_t))(const uint32_t*, uint32_t);
        g_spu_job_ro_begin = 0x57FF00u; g_spu_job_ro_end = 0x5F0000u; g_spu_native_find = j360_native_find;
        extern int j360_native_count(void);
        fprintf(stderr, "[rehost] native jobs: %d programs have one written for the Xenon (J360_NATIVE=0: none)\n", j360_native_count()); }
#if !defined(F360_XSDK)
    {   extern int j360_jobrec_init(void);   /* platform/j360_jobrec.c: J360_JOB_REC, J360_JOB_REPLAY */
        if (j360_jobrec_init()) { fflush(NULL); _exit(0); } }
#endif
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
    { extern void cellSpurs_pool_test(void); cellSpurs_pool_test(); }   /* J360_POOL_TEST=<laps>: the job pool alone */

    /* The main thread: what ppu_run sets up (runtime/ppu/ppu_loader.cpp). */
#if defined(__linux__)
    s_main_thread = pthread_self();
#endif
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
