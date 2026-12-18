/*
 * ps3recomp game project -- entry point template.
 *
 * This is the runner. It boots a lifted title through the toolkit's PPU
 * scaffold: allocate the flat guest VM, load the PPU ELF named on the command
 * line, register the lifted function table and the HLE NID handlers, start a
 * frame clock, and dispatch the entry OPD.
 *
 * The scaffold does the work; nothing below reimplements it. ppu_load_elf,
 * ppu_recomp_register, ppu_hle_init, ppu_sysprx_register, ppu_fs_register,
 * lv2_init_syscalls and ppu_run all come from the toolkit, compiled into this
 * project from PS3RECOMP_DIR (see CMakeLists.txt). What is left here is the
 * part a port owns: which backend to present through, how the frame clock is
 * paced, and whatever diagnostics the title turns out to need.
 *
 * runtime/ppu/tests/boot_main.cpp in the toolkit is the same boot in its
 * fully-instrumented form -- crash filter, hang watchdog, guest-PC sampling
 * profiler. Read it when a boot goes wrong; copy from it what the title
 * needs. It is deliberately not what a fresh project starts with.
 *
 * The one part that IS duplicated from it is the frame clock below, because a
 * port is expected to change its pacing and a shared one would be the wrong
 * shape for that. It was copied faithfully, comments and all. If a pacing bug
 * is fixed in one of the two, look at the other.
 *
 * This builds on Windows, macOS and Linux. CI builds and runs it against the
 * boot smoke title on the last two, and compile-checks it against clang-cl on
 * the first (tools/check_ppu_scaffold.py).
 */

/* The lifter's generated header, which declares ppu_context and the function
 * table. It comes first: everything below is written against that struct. */
#include "ppu_recomp.h"

/* The Win32 names -- Sleep, GetTickCount64, CreateThread, InterlockedIncrement,
 * VirtualAlloc, the scalar typedefs -- from one place. On Windows this is a
 * passthrough to <windows.h>; off Windows the toolkit's shim supplies the same
 * names over pthreads and mmap, so the call sites below are written once. */
#include "win32_compat.h"

#include "../console/rehost/f360_defaults.h"   /* forever360: SPURS_QUEUE_PUSH etc. on in every build */
#include <signal.h>   /* forever360: SIGABRT reporter */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef _WIN32
#include <sys/mman.h>   /* mmap: the guest arena, see alloc_guest_vm */
#endif

#if defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>   /* the main thread's run loop, see run_guest */
#include <pthread.h>
#endif

#ifdef _WIN32
/* timeBeginPeriod: <windows.h> arrives with WIN32_LEAN_AND_MEAN set, which
 * excludes the multimedia timer API, so it is asked for by name -- and after
 * windows.h, since timeapi.h uses UINT. No shim exists off Windows because
 * there is nothing to shim: the 15.6 ms default timer granularity this works
 * around is a Windows problem. */
#include <timeapi.h>
#endif

/* ---------------------------------------------------------------------------
 * What the scaffold gives this file
 * -----------------------------------------------------------------------*/
extern "C" {
uint32_t ppu_load_elf(const char* path);      /* ELF -> guest RAM, returns entry OPD */
void     ppu_recomp_register(void);           /* generated: lifted table -> address map */
void     ppu_hle_init(void);                  /* firmware import NID -> HLE handler */
void     ppu_sysprx_register(void);           /* boot-critical CRT (sys_initialize_tls, ...) */
void     ppu_fs_register(void);               /* cellFs over the real game directory */
void     lv2_init_syscalls(void);             /* the lv2 syscall table */
int      ppu_run(uint32_t entry_opd, uint32_t stack_top);

/* This project's own: load whatever real system PRX modules the title needs
 * into guest RAM and register their exports. stubs.cpp has the empty version
 * a game with no lifted PRX wants. */
void     ps3_load_prx_modules(void);

extern const char* ppu_vfs_root;              /* host dir the PS3 mount points map into */
void     ps3_host_quit(const char* why);      /* cellSysutil.c: REQUEST_EXITGAME, then exit 0 */

/* sys_ppu_thread.c: the main thread's stack, as sys_ppu_thread_get_stack_information
 * reports it. Left at 0 it names VM_STACK_BASE, the first created thread's stack. */
extern uint32_t g_ppu_main_stack_addr;
extern uint32_t g_ppu_main_stack_size;

/* The status the guest handed to sys_process_exit. A title that exits that way
 * never returns through ppu_run, so this is only read on the path where the
 * entry function unwound instead. */
extern int     g_sys_process_exit_called;
extern int32_t g_sys_process_exit_code;

/* Host-provided symbols the runtime and the HLE libraries link against. */
uint8_t* vm_base = nullptr;
extern uint32_t ppu_vm_size;                  /* ppu_loader.cpp: the OOB guard */

/* Guest-callback dispatch. g_ps3_guest_caller is the hook the HLE runtime
 * calls back into recompiled code through -- cellSysutil events and the GCM
 * vblank/flip handlers. ppu_guest_call does the OPD -> dispatch. */
typedef void (*ps3_guest_caller_fn)(uint32_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                    uint64_t, uint64_t, uint64_t, uint64_t);
extern ps3_guest_caller_fn g_ps3_guest_caller;
uint64_t ppu_guest_call(uint32_t, uint64_t, uint64_t, uint64_t, uint64_t,
                        uint64_t, uint64_t, uint64_t, uint64_t);

/* The GCM half of the frame clock. */
void     cellGcmTickVBlank(void);
void     cellGcmTickFlip(void);
int      cellGcm_take_flip_pending(void);
void     cellGcm_rsx_process_fifo(void);      /* drain get -> put */
unsigned cellGcm_flip_request_count(void);
}

/* ---------------------------------------------------------------------------
 * RSX present backend
 * -----------------------------------------------------------------------*/
/* D3D12 on Windows, Metal on Apple, and the null backend's headless software
 * path anywhere else -- the same selection runtime/host/host_posix.c and the
 * toolkit's boot harness make. All three expose the same three entry points,
 * so the frame clock below is backend-agnostic. */
#if defined(_WIN32) && defined(F360_RSX_VULKAN)
/* forever360: D3D12, or with F360_RSX=vulkan the Vulkan backend: the console renderer's PC reference (headless;
 * PS3RECOMP_VK_DUMP=<file.ppm> and PS3RECOMP_VK_DUMP_EVERY=<n> save frames). */
extern "C" int  rsx_d3d12_backend_init(uint32_t w, uint32_t h, const char* title);
extern "C" void rsx_d3d12_backend_present(void);
extern "C" int  rsx_d3d12_backend_pump_messages(void);
extern "C" int  rsx_vulkan_backend_init(uint32_t w, uint32_t h, const char* title);
extern "C" void rsx_vulkan_backend_present(void);
extern "C" int  rsx_vulkan_backend_pump_messages(void);
static bool f360_vulkan(void)
{
    static int on = -1;
    if (on < 0) { const char* e = getenv("F360_RSX"); on = e && !strcmp(e, "vulkan"); }
    return on != 0;
}
static int  rsx_backend_init(uint32_t w, uint32_t h, const char* t)
{ return f360_vulkan() ? rsx_vulkan_backend_init(w, h, t) : rsx_d3d12_backend_init(w, h, t); }
static void rsx_backend_present(void) { if (f360_vulkan()) rsx_vulkan_backend_present(); else rsx_d3d12_backend_present(); }
static int  rsx_backend_pump(void)
{ return f360_vulkan() ? rsx_vulkan_backend_pump_messages() : rsx_d3d12_backend_pump_messages(); }
#  define RSX_BACKEND_NAME    (f360_vulkan() ? "Vulkan" : "D3D12")
#elif defined(_WIN32)
extern "C" int  rsx_d3d12_backend_init(uint32_t w, uint32_t h, const char* title);
extern "C" void rsx_d3d12_backend_present(void);
extern "C" int  rsx_d3d12_backend_pump_messages(void);
#  define rsx_backend_init    rsx_d3d12_backend_init
#  define rsx_backend_present rsx_d3d12_backend_present
#  define rsx_backend_pump    rsx_d3d12_backend_pump_messages
#  define RSX_BACKEND_NAME    "D3D12"
#elif defined(__APPLE__)
extern "C" int  rsx_metal_backend_init(uint32_t w, uint32_t h, const char* title);
extern "C" void rsx_metal_backend_present(void);
extern "C" int  rsx_metal_backend_pump_messages(void);
#  define rsx_backend_init    rsx_metal_backend_init
#  define rsx_backend_present rsx_metal_backend_present
#  define rsx_backend_pump    rsx_metal_backend_pump_messages
#  define RSX_BACKEND_NAME    "Metal"
#elif defined(PS3RECOMP_RSX_VULKAN)
extern "C" int  rsx_vulkan_backend_init(uint32_t w, uint32_t h, const char* title);
extern "C" void rsx_vulkan_backend_present(void);
extern "C" int  rsx_vulkan_backend_pump_messages(void);
#  define rsx_backend_init    rsx_vulkan_backend_init
#  define rsx_backend_present rsx_vulkan_backend_present
#  define rsx_backend_pump    rsx_vulkan_backend_pump_messages
#  define RSX_BACKEND_NAME    "Vulkan"
#else
extern "C" int  rsx_null_backend_init(uint32_t w, uint32_t h, const char* title);
extern "C" void rsx_null_backend_present(void);
extern "C" int  rsx_null_backend_pump_messages(void);
#  define rsx_backend_init    rsx_null_backend_init
#  define rsx_backend_present rsx_null_backend_present
#  define rsx_backend_pump    rsx_null_backend_pump_messages
#  define RSX_BACKEND_NAME    "null (headless software)"
#endif

/* ---------------------------------------------------------------------------
 * Configuration
 * -----------------------------------------------------------------------*/
/* The flat VM must span every region the PS3 memory map uses, not just the
 * game image: sys_ppu_thread_create puts thread stacks at 0xD0000000, so a
 * smaller arena makes every spawned thread's stack access out of bounds. */
#define VM_SIZE       0x100010000ull   /* the full 32-bit guest space + a 64K guard */
#define STACK_TOP     0x0FF00000u      /* main-thread stack, below the 0x10000000 segment */
#define STACK_SIZE    0x00100000u      /* what the main thread is told it has */
#define WINDOW_WIDTH  1280
#define WINDOW_HEIGHT 720

/* ---------------------------------------------------------------------------
 * Frame clock
 * -----------------------------------------------------------------------*/
/* On real hardware the RSX raises a vblank interrupt about 60 times a second
 * and that is what drives the game's frame loop. With no RSX it is synthesized
 * here: a host thread calls cellGcmTickVBlank/TickFlip, which invoke the
 * handlers the guest registered, and drains the GCM FIFO. Without this the
 * title initialises, registers its handlers and then waits forever.
 *
 * The ticks are driven off real elapsed time rather than off how long present()
 * took. A hidden or occluded window makes present block hard, and pacing the
 * ticks behind it paces the whole game behind it. */
static volatile LONG g_frames_presented = 0;

/* Frames handed to the backend at a guest FLIP boundary -- one per frame the
 * guest actually finished. The presents made before the guest's first flip, so
 * a fresh window is not left blank through a long boot, carry no guest frame
 * and are deliberately not counted. */
extern "C" unsigned ppu_boot_frames_presented(void)
{
    return (unsigned)g_frames_presented;
}

static void present_guest_frame(void)
{
    rsx_backend_present();
    /* This thread increments and guest threads read, so interlocked rather
     * than a volatile ++, which on arm64 is neither atomic nor a fence. */
    InterlockedIncrement(&g_frames_presented);
}

static DWORD WINAPI frame_clock(LPVOID)
{
    const char* title = getenv("PS3_TITLE");
    if (!title || !*title) title = "ps3recomp";

    int rsx_ok = (rsx_backend_init(WINDOW_WIDTH, WINDOW_HEIGHT, title) == 0);
    fprintf(stderr, "[rsx] %s backend init %s\n", RSX_BACKEND_NAME,
            rsx_ok ? "OK -- window open" : "FAILED");

    unsigned  last_flip = 0;
    ULONGLONG next_tick = GetTickCount64();

    for (;;) {
        Sleep(4);
        ULONGLONG now = GetTickCount64();

        int fired = 0;
        while ((long long)(now - next_tick) >= 0 && fired < 240) {
            cellGcmTickVBlank();
            cellGcmTickFlip();
            /* Present a pending flip BEFORE draining any further. The flip
             * fires at a get==put frame boundary on the guest thread, so the
             * batch held right now is exactly the completed frame; presenting
             * after the drain races the guest's next-frame writes and shows a
             * mixed one. */
            if (rsx_ok && cellGcm_take_flip_pending()) {
                present_guest_frame();
                last_flip = cellGcm_flip_request_count();
            }
            /* Drain the FIFO every tick. This is what writes the RSX sync-fence
             * labels the game's per-frame logic blocks on, so it has to keep
             * advancing at 60 Hz even while present() throttles. */
            if (rsx_ok) cellGcm_rsx_process_fifo();
            next_tick += 16;             /* ~60 Hz */
            fired++;
        }
        if (fired >= 240) next_tick = now;   /* fell too far behind -- resync */

        /* Drain at the outer cadence too, not only on the 16 ms tick: titles
         * fence every render pass on a label the drain writes, and one wave of
         * those at 16 ms apiece paces the guest into single-figure frame rates.
         * The real RSX writes them in microseconds. */
        if (rsx_ok) {
            if (cellGcm_take_flip_pending()) {
                present_guest_frame();
                last_flip = cellGcm_flip_request_count();
            }
            cellGcm_rsx_process_fifo();

            if (rsx_backend_pump() != 0) {
                rsx_ok = 0;              /* window closed */
                /* ...so quit, as the console's Quit Game does, instead of
                 * leaving the game running with no window. */
                ps3_host_quit("window closed");
                continue;
            }
            /* Present on a guest flip. A present on a fixed clock can catch the
             * drain mid-frame and flash a partial one. Before the first flip
             * present freely, so the window is not blank during boot. */
            unsigned fc = cellGcm_flip_request_count();
            if (fc != last_flip) {
                present_guest_frame();
                last_flip = fc;
            } else if (fc == 0) {
                rsx_backend_present();
            }
        }
    }
    return 0;
}

/* ---------------------------------------------------------------------------
 * VFS root
 * -----------------------------------------------------------------------*/
/* Derive the directory holding PS3_GAME from the EBOOT path
 * <root>/PS3_GAME/USRDIR/EBOOT.elf -> <root>. $PS3_VFS_ROOT overrides. */
static char s_vfs_root[1024];

static void derive_vfs_root(const char* eboot)
{
    const char* env = getenv("PS3_VFS_ROOT");
    if (env && *env) { ppu_vfs_root = env; return; }

    strncpy(s_vfs_root, eboot, sizeof s_vfs_root - 1);
    for (char* p = s_vfs_root; *p; p++) if (*p == '\\') *p = '/';
    /* strip EBOOT.elf, USRDIR and PS3_GAME */
    for (int i = 0; i < 3; i++) { char* s = strrchr(s_vfs_root, '/'); if (s) *s = 0; }
    if (!s_vfs_root[0]) strcpy(s_vfs_root, ".");
    ppu_vfs_root = s_vfs_root;
}

/* ---------------------------------------------------------------------------
 * forever360: .text data-access trap (F360_TRAP_TEXT=1)
 * -----------------------------------------------------------------------*/
/* The console build's guest window starts at 0x004B0000: the kernel holds 0x00010000-0x0006FFFF, and the game's
 * code runs from a copy in the title's .jit pool (docs/NOTES.md, probe A). That is safe only if the game never
 * reads or writes its own code as data. With the trap on, the guest's .text pages are made no-access once the ELF
 * is loaded, and the first access to each page is logged with the host address that made it (an offset into
 * this executable, for the PDB), then the page is opened again. The lifted code runs from host code, so every
 * hit is a data access: the game's own if the address is in lifted code, the runtime's otherwise. */
#ifdef _WIN32
static const uint32_t TEXT_TRAP_LO = 0x00010000u;
static const uint32_t TEXT_TRAP_HI = 0x004B2000u; /* .text ends at 0x004B2938; that page also holds the stubs */
static volatile LONG s_text_trap_hits;

static LONG WINAPI text_trap_veh(EXCEPTION_POINTERS* ep)
{
    if (ep->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || !vm_base)
        return EXCEPTION_CONTINUE_SEARCH;
    const ULONG_PTR kind  = ep->ExceptionRecord->ExceptionInformation[0];
    const ULONG_PTR fault = ep->ExceptionRecord->ExceptionInformation[1];
    const uintptr_t base  = (uintptr_t)vm_base;
    if (fault < base + TEXT_TRAP_LO || fault >= base + TEXT_TRAP_HI)
        return EXCEPTION_CONTINUE_SEARCH;
    const uintptr_t rip = (uintptr_t)ep->ExceptionRecord->ExceptionAddress;
    const uintptr_t exe = (uintptr_t)GetModuleHandleA(NULL);
    fprintf(stderr, "[f360] .text %s at guest 0x%08X from host 0x%p (exe+0x%llX), hit %ld\n",
            kind == 1 ? "write" : kind == 8 ? "execute" : "read", (unsigned)(fault - base), (void*)rip,
            (unsigned long long)(rip - exe), InterlockedIncrement(&s_text_trap_hits));
    DWORD old;
    VirtualProtect((void*)(fault & ~(uintptr_t)0xFFF), 0x1000, PAGE_READWRITE, &old);
    return EXCEPTION_CONTINUE_EXECUTION;
}

/* After ppu_load_elf. Registered first in the chain: vm_commit_veh would otherwise "commit" the page again with
 * read-write access and the hit would go unseen. */
static void arm_text_trap(void)
{
    const char* e = getenv("F360_TRAP_TEXT");
    if (!e || *e == '0' || !*e)
        return;
    AddVectoredExceptionHandler(1, text_trap_veh);
    DWORD old;
    const BOOL ok = VirtualProtect(vm_base + TEXT_TRAP_LO, TEXT_TRAP_HI - TEXT_TRAP_LO, PAGE_NOACCESS, &old);
    fprintf(stderr, "[f360] .text trap 0x%08X-0x%08X %s\n", TEXT_TRAP_LO, TEXT_TRAP_HI,
            ok ? "armed" : "FAILED (pages not committed?)");
}
#else
static void arm_text_trap(void) {}
#endif

/* forever360 (hw42): the draw engine's write tracking (rsx_draw_engine.c, "guest write tracking"): guest pages made
 * read-only and back, and their write faults handed to it. Registered first in the chain when the engine first tracks
 * a texture, so before vm_commit_veh, which would make such a page writable again behind its back. */
extern "C" int rsx_wt_fault(uint32_t ea);
extern "C" int rsx_wt_fault_rw(uint32_t ea, int write);
extern "C" void rsx_wt_unprotect_range(uint32_t ea, uint32_t bytes);
/* forever360 (hw47): F360_WT_NOACCESS=1 tracks as the console does (its read-only pages never fault): inaccessible
 * pages over RSX local memory, reads faulting as well as writes */
static int wt_noaccess(void)
{
    static int v = -1;
    if (v < 0) { const char* e = getenv("F360_WT_NOACCESS"); v = e && *e == '1'; }
    return v;
}
extern "C" int f360_wt_noaccess(void) { return wt_noaccess(); }
#ifdef _WIN32
static LONG WINAPI wt_veh(EXCEPTION_POINTERS* ep)
{
    if (ep->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || !vm_base ||
        ep->ExceptionRecord->NumberParameters < 2 ||
        (ep->ExceptionRecord->ExceptionInformation[0] != 1 &&
         !(wt_noaccess() && ep->ExceptionRecord->ExceptionInformation[0] == 0)))
        return EXCEPTION_CONTINUE_SEARCH;
    const uintptr_t fault = ep->ExceptionRecord->ExceptionInformation[1], base = (uintptr_t)vm_base;
    if (fault < base || fault - base >= 0x100000000ull) return EXCEPTION_CONTINUE_SEARCH;
    return rsx_wt_fault_rw((uint32_t)(fault - base), ep->ExceptionRecord->ExceptionInformation[0] == 1)
               ? EXCEPTION_CONTINUE_EXECUTION : EXCEPTION_CONTINUE_SEARCH;
}
extern "C" int f360_wt_init(uint32_t* lo, uint32_t* hi)
{
    *lo = 0x00010000u;   /* the whole guest space */
    *hi = 0xFFFF0000u;
    if (wt_noaccess()) { *lo = 0xC0000000u; *hi = 0xCDA00000u; }   /* hw47: RSX local memory, as the console's window */
    return AddVectoredExceptionHandler(1, wt_veh) ? 0 : -1;
}
extern "C" int f360_wt_protect(uint32_t ea, uint32_t bytes, int readonly)
{
    DWORD old;
    return VirtualProtect(vm_base + ea, bytes, readonly ? (wt_noaccess() ? PAGE_NOACCESS : PAGE_READONLY) : PAGE_READWRITE,
                          &old) ? 0 : -1;
}
/* journey360: texture pages given back (rsx_draw_engine.c eng_tex_release), with F360_WT_NOACCESS=1 */
extern "C" int f360_wt_release(uint32_t ea, uint32_t bytes)
{
    return VirtualFree(vm_base + ea, bytes, MEM_DECOMMIT) ? 0 : -1;
}
extern "C" int f360_wt_recommit(uint32_t ea)
{
    return VirtualAlloc(vm_base + (ea & ~0xFFFu), 4096, MEM_COMMIT, PAGE_READWRITE) ? 0 : -1;
}
#else
extern "C" int f360_wt_init(uint32_t*, uint32_t*) { return -1; }
extern "C" int f360_wt_protect(uint32_t, uint32_t, int) { return -1; }
extern "C" int f360_wt_release(uint32_t, uint32_t) { return -1; }
extern "C" int f360_wt_recommit(uint32_t) { return -1; }
#endif

/* ---------------------------------------------------------------------------
 * forever360: r2 check on every lifted function entry (F360_ENTRY_CHECK builds)
 * -----------------------------------------------------------------------*/
/* Katamari Forever's EBOOT has two TOCs (0x005CAD48 for 10,213 functions, 0x005DAC64 for 6,134; linker stubs
 * switch between them). Each entry whose r2 is neither is logged with the thread's last 16 entries, the first
 * F360_ENTRY_LOG (default 8) times. Runtime-injected guest code (0x20000000 up) is skipped. */
#ifdef F360_ENTRY_CHECK
static thread_local const char* s_entry_ring[16];
static thread_local uint32_t s_entry_r2[16];
static thread_local unsigned s_entry_pos;
static volatile LONG s_entry_logged;

extern "C" void f360_entry_check(ppu_context* ctx, const char* fn)
{
    const uint32_t r2 = (uint32_t)ctx->gpr[2];
    const unsigned slot = s_entry_pos++ & 15;
    s_entry_ring[slot] = fn;
    s_entry_r2[slot] = r2;
    if (r2 == 0x005CAD48u || r2 == 0x005DAC64u)
        return;
    static long limit = -1;
    if (limit < 0) { const char* e = getenv("F360_ENTRY_LOG"); limit = e ? atol(e) : 8; }
    if (InterlockedIncrement(&s_entry_logged) > limit)
        return;
    fprintf(stderr, "[entry] %s with r2=0x%08X lr=0x%08X r1=0x%08X tid=%u; before it:\n", fn, r2,
            (uint32_t)ctx->lr, (uint32_t)ctx->gpr[1], (unsigned)ctx->thread_id);
    for (unsigned i = 1; i < 16; i++) {
        const unsigned k = (slot - i) & 15;
        if (s_entry_ring[k])
            fprintf(stderr, "[entry]   -%u %s r2=0x%08X\n", i, s_entry_ring[k], s_entry_r2[k]);
    }
}
#endif

/* ---------------------------------------------------------------------------
 * forever360: crash and abort reporters (from ps3recomp runtime/ppu/tests/boot_main.cpp)
 * -----------------------------------------------------------------------*/
/* Faults and aborts print the host RIP and stack as offsets into the exe (RVAs). pc/build/forever360_pc.map names
 * the function at each one; lifted functions are func_<guest address>. */
#ifdef _WIN32
extern "C" uint32_t    g_last_hle_nid;    /* ppu_hle.cpp breadcrumb */
extern "C" const char* g_last_hle_name;
extern "C" PPU_THREAD_LOCAL ppu_context* g_active_ctx;

static void print_host_stack(const char* tag, HMODULE self)
{
    void* frames[32];
    const USHORT n = RtlCaptureStackBackTrace(0, 32, frames, NULL);
    for (USHORT i = 0; i < n; i++) {
        HMODULE m = NULL;
        GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCSTR)frames[i], &m);
        if (m == self)
            fprintf(stderr, "[%s]   #%-2u rva=0x%llX\n", tag, i, (unsigned long long)((char*)frames[i] - (char*)m));
    }
}

static LONG WINAPI f360_crash_filter(EXCEPTION_POINTERS* ep)
{
    EXCEPTION_RECORD* er = ep->ExceptionRecord;
    fprintf(stderr, "\n[CRASH] code=0x%08lX rip=%p\n", (unsigned long)er->ExceptionCode, er->ExceptionAddress);
    fprintf(stderr, "[CRASH] last HLE NID 0x%08X (%s)\n", g_last_hle_nid, g_last_hle_name ? g_last_hle_name : "");
    if (er->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && er->NumberParameters >= 2)
        fprintf(stderr, "[CRASH] %s fault address 0x%llX\n", er->ExceptionInformation[0] ? "write" : "read",
                (unsigned long long)er->ExceptionInformation[1]);
    if (g_active_ctx)
        fprintf(stderr, "[CRASH] guest ctr=0x%08X lr=0x%08X r3=0x%08X\n", (uint32_t)g_active_ctx->ctr,
                (uint32_t)g_active_ctx->lr, (uint32_t)g_active_ctx->gpr[3]);
    HMODULE mod = NULL;
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       (LPCSTR)er->ExceptionAddress, &mod);
    fprintf(stderr, "[CRASH] module=%p rva=0x%llX\n", (void*)mod,
            (unsigned long long)((char*)er->ExceptionAddress - (char*)mod));
    print_host_stack("CRASH", mod);
    fflush(stderr);
    return EXCEPTION_EXECUTE_HANDLER;
}

static void f360_abort_handler(int)
{
    fprintf(stderr, "\n[ABORT] SIGABRT; last HLE NID 0x%08X (%s)\n", g_last_hle_nid,
            g_last_hle_name ? g_last_hle_name : "");
    print_host_stack("ABORT", GetModuleHandleA(NULL));
    fflush(stderr);
    _exit(3);
}

/* F360_STACKS_AT=<s>[,<s>...]: at each of those seconds after start, the host stack of every other thread (RVAs,
 * for tools/symbolize.py). A hang where a guest thread stops calling the firmware shows up nowhere else. Each
 * thread is suspended only while its stack is unwound into fixed arrays: nothing allocates while one is stopped,
 * since it may hold the heap lock. */
#include <tlhelp32.h>
extern "C" void f360_hle_ring_dump(void);   /* ppu_hle.cpp, F360_HLE_RING */
static DWORD WINAPI stacks_thread(LPVOID)
{
    const char* e = getenv("F360_STACKS_AT");
    const DWORD self = GetCurrentThreadId();
    const ULONGLONG t0 = GetTickCount64();
    const uintptr_t exe = (uintptr_t)GetModuleHandleA(NULL);
    enum { MAX_THREADS = 256, MAX_FRAMES = 40 };
    static DWORD tids[MAX_THREADS];
    static uintptr_t frames[MAX_THREADS][MAX_FRAMES];
    static int nframes[MAX_THREADS];
    static wchar_t names[MAX_THREADS][32];
    for (const char* p = e; p && *p;) {
        const double at = strtod(p, (char**)&p);
        while (*p == ',' || *p == ' ') p++;
        while (GetTickCount64() - t0 < (ULONGLONG)(at * 1000)) Sleep(100);
        int n = 0;
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        THREADENTRY32 te = { sizeof te };
        for (BOOL ok = Thread32First(snap, &te); ok && n < MAX_THREADS; ok = Thread32Next(snap, &te))
            if (te.th32OwnerProcessID == GetCurrentProcessId() && te.th32ThreadID != self) tids[n++] = te.th32ThreadID;
        CloseHandle(snap);
        for (int i = 0; i < n; i++) {
            nframes[i] = 0;
            names[i][0] = 0;
            HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_LIMITED_INFORMATION, FALSE,
                                  tids[i]);
            if (!h) continue;
            PWSTR desc = NULL;
            if (SUCCEEDED(GetThreadDescription(h, &desc)) && desc) {
                wcsncpy(names[i], desc, 31);
                names[i][31] = 0;
                LocalFree(desc);
            }
            if (SuspendThread(h) != (DWORD)-1) {
                CONTEXT c;
                c.ContextFlags = CONTEXT_FULL;
                if (GetThreadContext(h, &c)) {
                    for (int f = 0; f < MAX_FRAMES && c.Rip; f++) {
                        frames[i][nframes[i]++] = (uintptr_t)c.Rip;
                        DWORD64 image = 0;
                        PRUNTIME_FUNCTION fn = RtlLookupFunctionEntry(c.Rip, &image, NULL);
                        if (fn) {
                            PVOID handler_data; DWORD64 frame;
                            RtlVirtualUnwind(UNW_FLAG_NHANDLER, image, c.Rip, fn, &c, &handler_data, &frame, NULL);
                        } else {
                            c.Rip = *(DWORD64*)c.Rsp;
                            c.Rsp += 8;
                        }
                    }
                }
                ResumeThread(h);
            }
            CloseHandle(h);
        }
        fprintf(stderr, "[stacks] at %.0f s, %d threads\n", at, n);
        /* Guest memory the title has touched, per region: the arena commits a 64 KB page on first access
         * (vm_commit_veh), so committed = touched. The console's budget (condition C5) comes from these. */
        { static const struct { uint32_t lo, hi; const char* what; } regions[] = {
              { 0x00010000u, 0x10000000u, "ELF, TLS, main stack" }, { 0x10000000u, 0x20000000u, "user memory" },
              { 0x20000000u, 0x30000000u, "HLE inject" }, { 0x50000000u, 0x60000000u, "HLE heap, audio" },
              { 0xC0000000u, 0xD0000000u, "RSX local memory" }, { 0xD0000000u, 0xE0000000u, "stacks" } };
          for (const auto& r : regions) {
              uint64_t committed = 0, high = 0;
              for (uint64_t a = r.lo; a < r.hi;) {
                  MEMORY_BASIC_INFORMATION mi;
                  if (!VirtualQuery(vm_base + a, &mi, sizeof mi)) break;
                  uint64_t end = (uint64_t)((uint8_t*)mi.BaseAddress + mi.RegionSize - vm_base);
                  if (end > r.hi) end = r.hi;
                  if (mi.State == MEM_COMMIT) { committed += end - a; high = end; }
                  a = end;
              }
              fprintf(stderr, "[memstat] %-22s 0x%08X: %llu MB committed, high-water 0x%08llX\n", r.what, r.lo,
                      (unsigned long long)(committed >> 20), (unsigned long long)high);
              if (r.lo == 0xC0000000u)   /* where in VRAM: the committed spans, merged */
                  for (uint64_t a = r.lo; a < r.hi;) {
                      MEMORY_BASIC_INFORMATION mi;
                      if (!VirtualQuery(vm_base + a, &mi, sizeof mi)) break;
                      uint64_t end = (uint64_t)((uint8_t*)mi.BaseAddress + mi.RegionSize - vm_base);
                      if (mi.State == MEM_COMMIT && end - a >= 0x10000)
                          fprintf(stderr, "[memstat]   VRAM +0x%08llX .. +0x%08llX (%llu KB)\n",
                                  (unsigned long long)(a - r.lo), (unsigned long long)(end - r.lo),
                                  (unsigned long long)((end - a) >> 10));
                      a = end;
                  }
          } }
        f360_hle_ring_dump();
        for (int i = 0; i < n; i++) {
            fprintf(stderr, "[stacks] thread %lu '%ls' bt:", (unsigned long)tids[i], names[i]);
            for (int f = 0; f < nframes[i]; f++)
                if (frames[i][f] >= exe && frames[i][f] < exe + 0x10000000u)
                    fprintf(stderr, " %llX", (unsigned long long)(frames[i][f] - exe));
            fprintf(stderr, "\n");
        }
        fflush(stderr);
    }
    return 0;
}

static void install_crash_reporters(void)
{
    if (getenv("F360_STACKS_AT")) CreateThread(NULL, 0, stacks_thread, NULL, 0, NULL);
    SetUnhandledExceptionFilter(f360_crash_filter);
    signal(SIGABRT, f360_abort_handler);
    /* No Windows error dialog: a test run must end, not wait for a click. */
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
}
#else
static void install_crash_reporters(void) {}
#endif

/* ---------------------------------------------------------------------------
 * Guest VM
 * -----------------------------------------------------------------------*/
#ifdef _WIN32
/* Demand-paging for the flat VM: reserve the whole 4 GB guest space, which
 * costs no commit, and commit each 64 KB page on first access. Every 32-bit
 * guest offset is then valid, so a garbage guest pointer reads zero instead of
 * killing the process. Faults outside the arena fall through untouched. */
static LONG WINAPI vm_commit_veh(EXCEPTION_POINTERS* ep)
{
    if (ep->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION) {
        ULONG_PTR fault = ep->ExceptionRecord->ExceptionInformation[1];
        uintptr_t base  = (uintptr_t)vm_base;
        if (vm_base && fault >= base && fault < base + VM_SIZE) {
            void* page = (void*)(fault & ~(uintptr_t)0xFFFF);
            /* forever360 (hw42): tracked pages in the chunk made writable through the tracker first */
            rsx_wt_unprotect_range((uint32_t)((uintptr_t)page - base), 0x10000u);
            if (VirtualAlloc(page, 0x10000, MEM_COMMIT, PAGE_READWRITE))
                return EXCEPTION_CONTINUE_EXECUTION;
        }
    }
    return EXCEPTION_CONTINUE_SEARCH;
}
#endif

static bool alloc_guest_vm(void)
{
#ifdef _WIN32
    AddVectoredExceptionHandler(1, vm_commit_veh);
    vm_base = (uint8_t*)VirtualAlloc(NULL, VM_SIZE, MEM_RESERVE, PAGE_READWRITE);
    ppu_vm_size = 0;              /* the whole space is backed; no OOB guard needed */
#else
    /* No vectored exception handlers off Windows, so the arena is mapped up
     * front and lazily backed by the OS: only pages the title touches cost
     * anything. It spans the whole 32-bit space plus the guard, as on Windows.
     * It used to stop below 0xE0000000, but the raw SPU windows (local store
     * and problem-state registers, runtime/spu/spu_raw.c) live from there up.
     * Every load and store a title made into one was reported as an
     * out-of-bounds access and dropped, so a raw SPU was never loaded or
     * started, and sys_raw_spu_create, which clears the registers through
     * vm_base directly, wrote past the end of the mapping. With the whole
     * space backed, ppu_vm_size 0 also gives the loader's bounds check the
     * one-compare fast path Windows already has.
     *
     * mmap, not calloc: vm_commit() hands vm_base + addr to mprotect, which
     * takes page-aligned addresses only. glibc serves an allocation this big
     * from its own mmap chunk and returns a pointer 16 bytes past the page
     * start, so every commit failed with EINVAL and sys_memory_allocate
     * answered ENOMEM to every call. mmap's base is page-aligned and zeroed. */
    void* p = mmap(NULL, VM_SIZE, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    vm_base = (p == MAP_FAILED) ? nullptr : (uint8_t*)p;
    ppu_vm_size = 0;              /* the whole space is backed; no OOB guard needed */
#endif
    return vm_base != nullptr;
}

/* ---------------------------------------------------------------------------
 * Main
 * -----------------------------------------------------------------------*/
static void harness_guest_caller(uint32_t opd, uint64_t a0, uint64_t a1,
                                 uint64_t a2, uint64_t a3, uint64_t a4,
                                 uint64_t a5, uint64_t a6, uint64_t a7)
{
    ppu_guest_call(opd, a0, a1, a2, a3, a4, a5, a6, a7);
}

/* ---------------------------------------------------------------------------
 * Running the guest
 * -----------------------------------------------------------------------*/
#if defined(__APPLE__)
/* AppKit only runs on the process's main thread. The Metal backend creates
 * its window and pumps its events with dispatch_sync onto the main queue
 * when it is called from any other thread, as it is from the frame clock.
 * With the guest on the main thread nothing ever serviced that queue: the
 * frame clock blocked in its first rsx_backend_init, no vblank or flip was
 * ever delivered and the FIFO never drained. A title that waits for a flip
 * hangs there. So the guest runs on a thread of its own, with the same
 * 256 MB host stack every guest thread gets (sys_ppu_thread.c), and the
 * main thread turns the run loop until ppu_run returns. Headless runs never
 * touch the main queue, which is why CI does not see the difference. */
struct guest_run { uint32_t entry, stack_top; int rc; volatile int done; };

static void* guest_thread(void* arg)
{
    guest_run* g = (guest_run*)arg;
    g->rc = ppu_run(g->entry, g->stack_top);
    __atomic_store_n(&g->done, 1, __ATOMIC_RELEASE);
    CFRunLoopStop(CFRunLoopGetMain());
    return nullptr;
}

static int run_guest(uint32_t entry, uint32_t stack_top)
{
    static guest_run g;
    g.entry = entry; g.stack_top = stack_top; g.rc = 0; g.done = 0;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 256u * 1024u * 1024u);
    pthread_t th;
    int err = pthread_create(&th, &attr, guest_thread, &g);
    pthread_attr_destroy(&attr);
    if (err != 0) {
        fprintf(stderr, "[boot] could not start the guest thread (%d)\n", err);
        return -1;
    }
    /* Short slices: CFRunLoopStop only ends a run that is already going. */
    while (!__atomic_load_n(&g.done, __ATOMIC_ACQUIRE))
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.05, false);
    pthread_join(th, nullptr);
    return g.rc;
}
#else
static int run_guest(uint32_t entry, uint32_t stack_top) { return ppu_run(entry, stack_top); }
#endif

int main(int argc, char** argv)
{
    f360_apply_env_defaults();   /* forever360: the switches every build runs with (console/rehost/f360_defaults.h) */
    if (argc < 2) {
        printf("usage: %s <PPU ELF>\n", argv[0]);
        return 2;
    }

#ifdef _WIN32
#pragma comment(lib, "winmm.lib")
    /* 1 ms timer resolution. The default granularity is about 15.6 ms, which
     * inflates every shorter wait the title makes and throttles the whole
     * thing. POSIX timers are already fine-grained. */
    timeBeginPeriod(1);
    setvbuf(stdout, NULL, _IONBF, 0);   /* unbuffered: do not lose prints on a kill */
#endif

    printf("=== ps3recomp game runner ===\n");
    install_crash_reporters();   /* forever360 */

    if (!alloc_guest_vm()) {
        fprintf(stderr, "ERROR: could not allocate the guest address space\n");
        return 1;
    }

    uint32_t entry = ppu_load_elf(argv[1]);
    if (!entry) {
        fprintf(stderr, "ERROR: could not load %s\n", argv[1]);
        return 1;
    }

    derive_vfs_root(argv[1]);
    printf("[boot] VFS root: %s\n", ppu_vfs_root);

    ppu_recomp_register();   /* lifted function table -> address map */
    ps3_load_prx_modules();  /* this game's lifted system PRX, if it has any */
    ppu_hle_init();          /* firmware import NID -> HLE handlers */
    ppu_sysprx_register();   /* boot-critical CRT */
    ppu_fs_register();       /* cellFs over the game directory */
    lv2_init_syscalls();     /* the lv2 syscall table */

    /* Install the guest-callback hook, then start the frame clock. It no-ops
     * until the title registers its vblank and flip handlers during init. */
    g_ps3_guest_caller = harness_guest_caller;
    CreateThread(NULL, 4u * 1024 * 1024, frame_clock, NULL, 0, NULL);

    printf("\n[boot] dispatching entry OPD 0x%08X (stack top 0x%08X)\n\n",
           entry, STACK_TOP);

    /* A title that reads its own stack bounds (to find data its parent left
     * below the top, say) gets the stack it really runs on. */
    g_ppu_main_stack_addr = STACK_TOP - STACK_SIZE;
    g_ppu_main_stack_size = STACK_SIZE;

    arm_text_trap();   /* forever360 */

    int rc = run_guest(entry, STACK_TOP);
    printf("\n[boot] ppu_run returned %d (entry function unwound)\n", rc);

    /* A title that called sys_process_exit never reaches this line: that path
     * ends in the host exit(). Getting here means the entry function returned
     * instead, so hand back the status the guest published if it published
     * one. Returning a hardcoded 0 would report success for a run that never
     * got anywhere. */
    return g_sys_process_exit_called ? (int)g_sys_process_exit_code : 0;
}
