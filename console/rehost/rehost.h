/* journey360 re-host core (from forever360): runs the game's own PowerPC code from a patched copy.
 *
 * The code segment is copied into an executable pool at guest + delta. In the copy, the import stubs branch to the
 * HLE thunk, each `sc` branches to a trampoline that calls lv2, and in the data window every function descriptor's
 * code word and every switch's table-base TOC slot get + delta, so indirect calls and jump tables land in the pool.
 * Guest memory is identity-mapped (vm_base = 0): guest addresses are host addresses.
 *
 * Journey also loads two PRX modules of its own (elfUAGold, HotLoadUAGold): each image goes into guest memory at the
 * base tools/lift_prx.py relocated it to, and its code segment into the same pool, patched the same way. The EBOOT's
 * imports of their libraries are links: the import slot holds the export's descriptor, and the EBOOT's own stub runs.
 *
 * The patch lists come from tools/rehost_scan.py (rehost.bin and <module>.prxb, game-derived, never committed). */
#ifndef F360_REHOST_H
#define F360_REHOST_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ppu_context ppu_context;

/* Platform layer (rehost_linux64.c / rehost_xsdk.c). */
int rh_map_fixed(uint32_t addr, uint32_t size);              /* reserve + commit guest memory at addr; 0 = ok */
void* rh_code_pool(size_t bytes, size_t* got);                /* executable memory for the code copy */
void rh_code_flush(void* p, size_t bytes);                    /* icache sync after writing code */
/* Platform rewrites of the code copy, with trampolines in [extra, extra + extra_size); returns the bytes used.
 * The test host emulates the Cell's lvlx there (qemu lacks it); the console runs it natively. */
size_t rh_platform_patch(uint8_t* code, uint32_t code_va, uint32_t code_size, intptr_t delta, uint8_t* extra,
                         size_t extra_size);
enum { RH_PLATFORM_EXTRA = 0x100000 };   /* the test host's lvlx/lvrx trampolines: ~5,500 sites (EBOOT + modules) */

/* Thunks (rehost_<platform>.S). */
extern const char rh_hle_thunk[];                             /* target of every patched import stub */
extern const char rh_sc_common[];                             /* the shared half of the syscall trampolines */
/* Host -> guest call: code/toc of the guest function, sp = guest stack top to switch to (0: stay on this stack),
 * args = r3..r10 then r12 (9 words), out[0] = r3 on return, out[1] = f1 (as raw bits). */
void rh_enter(uint64_t code, uint64_t toc, uint64_t sp, const uint64_t* args, uint64_t* out);

/* Loader (rehost.c). */
typedef struct {
    uint32_t code_va, code_size;   /* the EBOOT's code segment */
    uint32_t window_lo;            /* lowest guest address the data window holds (0x00070000: XAM holds the 64 KB pages below) */
    uint32_t text_end;             /* the EBOOT's .text ends here (its import stubs follow) */
    uint8_t* pool;                 /* the code copy */
    size_t pool_size;
    intptr_t delta;                /* pool - code_va */
    uint32_t entry_opd, toc;       /* from the ELF header and the entry descriptor */
    uint32_t tls_va, tls_filesz, tls_memsz;
    unsigned n_stubs, n_sc, n_opd, n_jt;
} rh_image;

int rh_load(const char* elf_path, const char* patch_path, rh_image* img);

/* The PRX modules rh_load placed (from <module>.prxb beside rehost.bin), for sys_prx_load_module and friends
 * (j360_hle.c). Descriptors are guest addresses; their code words already name the pool. */
typedef struct {
    const char* name;
    uint32_t base, size, code_va, code_size, toc, start_opd, stop_opd;
    int loaded, started;
} rh_module;
enum { RH_MAX_MODULES = 4 };
extern rh_module g_rh_mod[RH_MAX_MODULES];
extern unsigned g_rh_nmod;
void j360_hle_register(void);   /* j360_hle.c: the PRX loader's imports, the modules' libc and the missing stubs */
uint32_t rh_import_var(uint32_t nid, const char* module);   /* j360_hle.c: a firmware library object's address */

/* Guest TLS (rehost.c, before rh_load): the game's r13 sites look up their thread's TLS pointer by stack. The main
 * thread's comes from sys_initialize_tls (rh_tls_set_main fills the whole table with it); a created thread gets its
 * slot's block (rh_tls_block) and its stack's entries (rh_tls_thread). */
void rh_tls_set_main(uint32_t tp);
uint32_t rh_tls_main(void);
void rh_tls_thread(uint32_t stack_lo, uint32_t stack_hi, uint32_t tp);
uint32_t rh_tls_block(uint64_t thread_id);
uint64_t rh_host_code(uint32_t guest_code);                   /* guest code address -> pool address */
uint32_t rh_guest_code(uint64_t host_code);                   /* the reverse, 0 if not in the pool */
extern rh_image g_rh;

/* Called from the thunks (rehost_glue.c). */
void rh_hle_entry(uint64_t nid, uint64_t* save);
void rh_sc_entry(uint64_t* save);

/* What each guest thread last asked of the firmware (rehost_glue.c), for the console's heartbeat: slot = the guest
 * thread id mod RH_TRAIL_SLOTS. Written by the thread itself, read racily. Addresses are guest code addresses:
 * nid_lr the import's caller, sc_site the `sc` instruction and sc_lr the guest LR there (0 outside the code). A
 * thread polling with a raw sys_timer_usleep shows its loop as sc_site; ppu_context.lr is the last import's. */
enum { RH_TRAIL_SLOTS = 16 };
typedef struct { volatile uint32_t nid, hle_calls, sc, sc_calls, nid_lr, sc_site, sc_lr; } rh_trail;
/* hw40: thread ids 0-11 (the game's long-lived threads, the main thread among them) a slot each, later ones (the sound
 * streams' short-lived threads, ~850 in 240 s) sharing 12-15. Mod 16 had the main thread's accounting mixed with
 * threads 17, 33, ..., and its [time] line missing from the levels. */
static inline unsigned rh_slot(uint32_t tid) { return tid < 12u ? tid : 12u + (tid & 3u); }
extern rh_trail g_rh_trail[RH_TRAIL_SLOTS];

/* Where each guest thread's time goes (hw16): timebase ticks inside imports and syscalls, outermost calls only (an
 * import's guest callbacks count as the import), by import NID and by syscall number (key = number + 1). Wrapping
 * 32-bit counters, written by the thread itself, read racily: the heartbeat prints the differences every 10 s
 * (rehost_main.c), and the rest of the window is the game's own code. */
enum { RH_PROF_NIDS = 128, RH_PROF_SCS = 64 };   /* hw17: the main thread's 8 syscall slots filled while booting; hw68: 40
                                                 * import slots were full by the level, so its flag waits went unnamed */
/* hw21: a syscall's key is its number + 1 in the low 10 bits and its guest caller (word address, code below 16 MB) above,
 * so a wait or a sleep is told apart by the loop that makes it. */
#define RH_SC_KEY(sc, caller)  ((((uint32_t)(caller) & 0x00FFFFFCu) << 8) | (((uint32_t)(sc) + 1u) & 0x3FFu))
#define RH_SC_KEY_SC(key)      (((key) & 0x3FFu) - 1u)
#define RH_SC_KEY_CALLER(key)  (((key) >> 8) & 0x00FFFFFCu)
typedef struct { volatile uint32_t key, ticks, calls; } rh_prof_slot;
typedef struct {
    volatile uint32_t hle_ticks, sc_ticks, depth;
    rh_prof_slot nid[RH_PROF_NIDS];
    rh_prof_slot sc[RH_PROF_SCS];
} rh_prof;
extern rh_prof g_rh_prof[RH_TRAIL_SLOTS];
/* SPURS tasks run on host threads of their own: their work between WAIT_SIGNALs, by taskset (f360_task_ran). */
enum { RH_TASK_SLOTS = 8 };
typedef struct { volatile uint32_t taskset, ms, rounds; } rh_task_ran;
extern rh_task_ran g_rh_task_ran[RH_TASK_SLOTS];
void f360_task_ran(uint32_t taskset, uint32_t ms);
static inline uint32_t rh_tb(void) { uint32_t t; __asm__ volatile("mftb %0" : "=r"(t)); return t; }

/* The console's hardware threads (rehost_xsdk.c, f360_thread_place). Every thread starts on its creator's, so
 * without placing them all of them share the main thread's (xsdk docs/GUIDE.md, Threads). */
enum { F360_HW_GUEST = 1, F360_HW_RENDER = 2, F360_HW_SPU = 3, F360_HW_SERVICE = 4, F360_HW_AUDIO = 5,
       F360_HW_JOB = 6 /* hw22: the SPURS job list workers (cellSpurs.c jc_pool_worker) */,
       F360_HW_BACKEND = 7 /* hw34: the draw engine's backend (rsx_be_thread.c) */,
       F360_HW_SAMPLER = 8 /* hw36: the SPU task sampler (spu_workload.c), ~1 us a ms */,
       F360_HW_MOVIE = 9 /* hw38: cellSail's decoder thread (libs/codec/cellSail.c); hw39: hardware thread 0 */,
       F360_HW_CHAIN = 10 /* hw60: the SPURS job chain's walker (cellSpurs.c jc_walker) */ };
void f360_thread_place(unsigned role);
/* A CPU fault logs where it happened and ends the title (rehost_xsdk.c); xsdk has no handler of its own. */
void rh_install_fault_handler(void);
/* What the fault handler saw and let go (rehost_xsdk.c), for the watch: exceptions that weren't faults of the title's
 * (a code it doesn't handle, or raised in the kernel's own code), the last one's code and address, and demand commits. */
extern volatile uint32_t g_f360_exc_passed, g_f360_exc_code, g_f360_exc_iar, g_f360_demand_commits;

/* The console's watch (platform/f360_watch.c, hw09): markers the runtime sets, read every 200 ms by a watcher that
 * writes f360_watch.txt beside the XEX without going through the log. The ps3recomp sites (cellAudio.c,
 * sys_ppu_thread.c, win32_compat.c) use the numbers, as they don't include this header. */
enum {
    F360_W_MIX_LOOPS = 0,     /* cellAudio's mixer: blocks mixed */
    F360_W_MIX_STAGE = 1,     /* 1 mixing, 2 waiting for the kernel's audio slot, 3 notifying the game, 0 between */
    F360_W_CREATING = 2,      /* host threads inside pthread_create now */
    F360_W_CREATED = 3,       /* host threads created */
    F360_W_STARTED = 4,       /* guest threads' host threads started */
    F360_W_ENDED = 5,         /* guest threads ended */
    F360_W_COUNT = 16
};
extern volatile uint32_t g_f360_watch[F360_W_COUNT];
extern const char* volatile g_f360_creating_name;   /* the thread pthread_create is making, or the last one made */
/* Names the calling thread's kernel thread object for the watch (the log lock's owner is one): a tag and a number. */
void f360_watch_register(const char* tag, uint32_t n);
void f360_watch_start(void);
/* The console's block for the runtime's fixed scratch (rehost_xsdk.c k_ranges), 3 MB under the main stack:
 * 0x0F800000 cellGcmInit's context (ppu_sysprx.cpp), 0x0F900000 save data's callback structs, 0x0F920000 game
 * data's (cellGame.c). */
#define RH_SCRATCH_BASE   0x0F800000u
#define RH_SAVEDATA_SCRATCH 0x0F900000u

#ifdef __cplusplus
}
#endif
#endif
