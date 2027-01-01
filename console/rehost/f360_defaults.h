/* journey360 (from forever360): runtime switches the game needs in every build.
 *
 * ps3recomp keeps some behaviours behind environment variables that are off upstream. Katamari Forever needs these
 * on, and every build has to run the same code: the PC reference (pc/main.cpp), the qemu test host and the console
 * (console/rehost/rehost_main.c). Until hw05 (2026-11-19) only tools/run_pc.ps1 set them, so the console and qemu
 * never delivered a sound-engine command: bnusCoreUpdateThread pushed its first STAT into a no-op push and waited
 * for "END " forever.
 *
 * Applied at the very start of main, before any getenv-once reads them. A variable already set wins (=0 turns off
 * SPURS_NO_CHAIN_EVENTS; SPURS_QUEUE_PUSH is on whenever set), and F360_ENV_DEFAULTS=0 applies none of them. */
#ifndef F360_DEFAULTS_H
#define F360_DEFAULTS_H

#include <stdlib.h>

static const char* const k_f360_env_defaults[][2] = {
    /* cellSpurs.c cellSpursQueuePushBody: the PPU-side push. The game drives its sound engine (bnusCoreSpu, a SPURS
     * task) through a command queue and a reply queue (docs/NOTES.md, 2026-11-18). */
    { "SPURS_QUEUE_PUSH", "1" },
    /* cellSpurs.c jc_signal_done: no synthetic "job N done" events into queues attached with
     * cellSpursAttachLv2EventQueue. Katamari attaches its sound decoder's queue there and took each one as a
     * decoder request. */
    { "SPURS_NO_CHAIN_EVENTS", "1" },
    /* cellSpurs.c jc_walk_here: Run walks the job chain before it returns, as fast as the PS3's SPUs take new work.
     * The loader copies each item out of its package with chain jobs and reads the copy right after the run (hw06:
     * the prince's items, a zeroed buffer, a fault at 0x94578 on the console). */
    { "SPURS_JC_SYNC", "1" },
    /* cellSpurs.c jc_async_kick (hw60): the walk on a thread of its own, Run returning at once, except for a chain that
     * holds a job SPURS_JC_SYNC_BINS names (default the loader's item copies, 0x563200), walked as SPURS_JC_SYNC says. */
    /* journey360: on. Journey's three chains (ParticleRender, ParticleUpdate, Ribbons) are service loops that start
     * with a GUARD the main thread notifies each frame: walked inside Run, the main thread sat 20 s at each guard
     * (run45-47, the game stopped ~45 s in). A chain with a GUARD always goes to the walker (jc_holds_sync_job). */
    { "SPURS_JC_ASYNC", "1" },
    /* cellSpurs.c jc_sync_bin: none (Katamari's loader copy binary, 0x563200, is not Journey's). */
    { "SPURS_JC_SYNC_BINS", "0" },
    /* cellGcmSys.c gcm_park_grace_ms: a self-JUMP park in the command buffer waits for its patch as the RSX does
     * (24 days). Journey's SPU jobs fill the holes its PPU leaves as parks; after the default 50 ms the drain jumped
     * to `put` over them, labels passed fences whose SPU work had not run, and the PPU reused job descriptors the SPU
     * still read: malformed DMAs (PM image 117: 16 KB GETs from 0x15A02EA8, PUTs to EA 0), the heap filling up and
     * the upload tree corrupted (run28-49). run50: none of those. */
    { "GCM_PARK_GRACE_MS", "2000000000" },
    /* rsx_vulkan_backend.c vk_rs_rows (hw61): 1280x720 colour and depth targets drawn at 1280x672, so the scene's
     * two-colour passes fit eDRAM whole (3 x 672 of its 2,048 tiles) instead of being drawn in bands; =0: 720 rows. */
    { "F360_RENDER_ROWS", "672" },
    /* cellSpurs.c jc_async_eligible: the job binaries that run beside the walk (with SPURS_JOB_WORKERS), as the PS3's
     * SPUs take a chain's jobs while the PPU goes on; a SYNC in the chain waits for them. hw22: images 5 and 4 (these
     * binaries) were ~42% of the main thread, and the game reads their work through its event flags. Not the loader's
     * item copies (image 10), which it reads straight after the run. 0 or empty: every job on the walking thread. */
    { "SPURS_JOB_ASYNC", "" },   /* journey360: Katamari's binaries removed; none yet */
    /* spu_channels.c mfc_for: each SPU thread's MFC engine found through its own last hit, not the registry's
     * reader-writer lock, on every MFC channel access (several a DMA). hw24: with the sound engine (~54,000 DMAs a
     * second) and three job workers on three cores, the lock's words moved between cores on each access, and on xsdk
     * a pthread rwlock is a mutex plus a condition broadcast on every unlock: every job ran ~4x slower beside the
     * others than alone (image 5 8-11 ms a job on the workers, 2.4 on the walker in hw22; image 2 3.5 ms on the
     * walker, 0.44 in hw20). The cache's own rules keep it exact (a generation bumped before any slot goes). */
    { "SPU_MFC_LOOKUP_CACHE", "1" },
    /* sys_ppu_thread.c: a thread created at a higher priority than its creator runs until it blocks first, as lv2
     * schedules it. Each sound stream's thread (CnuSound2Thread, prio 900) makes its decoder thread (prio 0), which
     * sets the stream's ATRAC data, and then asks that handle for its channel count with no wait of its own. Side by
     * side, the question came first and got CELL_ATRAC_ERROR_UNSET_DATA: on a big-endian host (sign-extended) the
     * game dropped the stream and started it again, hundreds of times a minute on the console and qemu (hw08's
     * "tiny distorted sound effects with pauses"); the PC's zero-extended return hid it (hw10 sweep). */
    { "PS3_PRIO_START", "1" },
#ifdef F360_XSDK
    /* journey360: shader_pack_xsdk.c's glslang keeps each program's SPIR-V here (rehost_main.c makes the folder), so
     * a later run skips its compile; vulkan4xenon keeps the Xenos containers in cache\xsc-<version>. */
    { "PS3RECOMP_SPIRV_CACHE", "cache/spirv" },
    /* rsx_vulkan_backend.c vk_cap_*: the console's black screen (hw06). From each of these flips, three presents
     * write the flipped surface, the target the present samples and the present's own picture beside the XEX as
     * f360_cap_<flip>_<stage>.bmp, with a "capture:" line in the log. A diagnostic: F360_CAPTURE=0 turns it off. */
    /* hw12 reached the level around flip 1450: the later points catch it (black ground, no prince).
     * hw29: four points (each writes ~2 MB to the USB, ~0.5 s): the title, the load and two in the tutorial. */
    /* hw33: off. hw32 stalled ~2 s at flips 800 and 1500 writing them from the renderer's thread, the screens they
     * watched draw right now, and the user's eyes are the check. F360_CAPTURE=<flips> puts them back. */
    /* journey360 (round 13): on, until the title and the level are seen right. The tenth boot's picture was garbled and
     * the PC's was not: these show what the console draws (the title starts at flip ~664). ~2 s a point. */
    { "F360_CAPTURE", "690,900,1300,2000,3000" },
    /* rsx_vulkan_backend.c vk_surf_dump: every RGBA8 target of 320 or more across, once in the title, once later. */
    { "F360_SURF_DUMP", "710,1320" },
    /* rsx_vulkan_backend.c: the renderer's own report (submissions, passes, GPU time a pass) every 100 flips, not 600:
     * the tenth boot never reached a second one in the title. */
    { "J360_VK_STATS_EVERY", "100" },
    /* rsx_draw_engine.c st_present (hw32): each new screen (a pass layout steady for 40 frames, not seen before), up to
     * 16: vulkan4xenon's pass trace armed, the pass lines for three flips, a capture, then one frame's passes at half
     * size (f360_passes.txt, f360_scrNN_pass*.ppm/pgm, ~1-4 MB a screen). hw31: the Village Square black, RoboKing's
     * Cosmos black with streaks, both right on the PC. */
    /* hw33: off. hw32 drew the Village Square and the Cosmos right (the 2D split), and each screen traced held the
     * renderer for seconds (the user's "long loading hitches"); the level's armed its pass lines at its first frame. */
    { "F360_SCREEN_TRACE", "0" },
    /* rsx_vulkan_backend.c rsx_vulkan_backend_boot_card: at the renderer's set-up, eight colour bars put into the
     * target and read back after the upload and after the drawn present ("boot card:" lines), then DXT3 textures of
     * the game's sizes through its texture path, read back and sampled ("DXT check" lines, hw12's noise). The target
     * is black again before any present: hw11-12 showed the bars until the game's first flip. journey360 (third
     * console boot): off. Journey's logos show, so the present is proven, and the card's upload and read-back left
     * two 4 MB staging buffers in the heap for the whole run (the title froze with 37 MB free); its magenta bar was
     * the pink flash at boot. */
    { "F360_BOOT_CARD", "0" },
    /* rsx_texture_layout.c rsx_texture_hash_log (F360_TEX_LOG=2): each texture's guest bytes and their decode, hashed
     * once ("[texhash]" lines), to compare with the PC's and the big-endian test host's, which match (hw12q1). Off
     * from hw29: every changed upload paid a byte-serial 64-bit hash of its bytes and of a second decode, and a log
     * write; the tutorial re-uploads a 1024x1024 texture every ~17 flips (0x00B40400, B8), hw28's ~120 ms each. */
    /* cellGcmSys.c / rsx_draw_engine.c (hw29): the walk's time outside the draws by command, every 600 flips. */
    { "F360_WALK_PROF", "1" },
#endif
    /* journey360 (round 11): the job pool and the audio output in every build. They were the console's alone, so round
     * 10's test runs took the old path, 0 workers and one job at a time, and the pool first ran on the console. */
    /* cellSpurs.c jc_run_list: a JOBLIST's jobs on n worker threads (hardware threads 3-5) and the walker's. hw12's
     * level spent 8.2 s of every 10 s in SPU jobs on the main thread. Off for now: the big-endian test host crashed
     * (exit 139 in job image 4) in 2 of 3 runs with 2 workers, against none of 2 serial runs with the same logging;
     * the same crash shows serially with verbose logs off (hw12q6-q7), so it's a timing-sensitive fault to find first.
     * hw21: on, 3. The test host has run 240 s clean with 2 workers (hw15q1, hw18q1) and 3 (hw21q3w, hw21q3k) since,
     * verbose logging off; hw20's level spent 52-66% of the main thread in the jobs, ~85 ms a frame.
     * hw22: 2, on hardware threads 3 and 1 (rehost_xsdk.c f360_thread_place): hw21's third shared the sound engine's.
     * hw24: 3, on 3, 4 and 1 at priority -2 (below the audio output on 4 and the game's threads on 1). The tutorial's
     * time-driven jobs (images 5 and 4, ~40% of a hardware thread at any frame rate: the PC at 10 flips a second ran as
     * many a second as at 31) go beside the walk, and each frame's lists (images 1, 2, 7, 8) split four ways.
     * hw56b: 4, the fourth on 5 (the SPU threads'), below them: hw55's walker waited for jobs 41% of the time, and
     * the reverb's impulse cut to 250 ms (F360_REVERB_MS) leaves the sound engine much of 5. 3 puts it back. */
    /* journey360 (round 10): 5, on 0, 4, 1, 3 and 2 (rehost_xsdk.c k_job_hw): 5 holds the sound engine's SPU threads, and
     * a job on the worker there sat for up to 16 s on the eighth console boot. */
    { "SPURS_JOB_WORKERS", "5" },
    /* cellSpurs.c jcg_t: the guarded chains' jobs side by side on the workers, as the SPUs take them. */
    { "SPURS_JC_PARALLEL", "1" },
    /* cellAvconfExt.c: the audio output a stereo TV's (LPCM 2 ch, as a PS3 on one reports it). hw21's game opened
     * an 8-channel port for the 7.1 it was offered, which the console folds to stereo anyway, and its SPU sound
     * engine processed all eight channels: a whole hardware thread, falling behind (the distorted sound). */
    { "PS3_AUDIO_OUT_CHANNELS", "2" },
#if defined(F360_XSDK)
    /* rehost_main.c frame_clock: a flip completes when the renderer presents it, not at the next 16 ms vblank tick;
     * hw22's main thread waited 15-26% of its time at the end of each frame for its flip. */
    { "F360_FLIP_AT_PRESENT", "1" },
    /* spu_workload.c: every 10 s, each SPURS job image's count and time ("[jobprof] image=N n= total= avg="). hw08's
     * level ran at about a frame a second with the main thread in its chain walks (~180 jobs a second). */
    { "SPU_JOBPROF", "10" },
    /* journey360 (round 8): spu_interp.c, every 60 s, the SPU instructions run interpreted, by image and LS page. On the
     * test host ~10 M a frame ran there (job bodies the lift missed, relocatable bodies, the audio modules), ~250 ms a
     * frame on the console; now ~0.05 M a second. It costs only interpreted steps, so it stays on to catch any left. */
    { "SPU_INTERP_STATS", "60" },
    /* rsx_vulkan_backend.c vk_eb_*: up to 512 draws a submission, one render pass kept while draws go to the same
     * targets. hw11 drew each draw as its own pass, submission and wait (~4 ms each): the tutorial ran at 0.3 frames
     * a second and the movies at about 15. */
    { "VK_DRAW_BATCH", "1" },
    /* journey360 (2026-12-17): the batch rings, vertices,indices,uniforms,staging in MB a slot (three slots): 4,1,1,2
     * (24 MB) from forever360's 6,1,1,3 (33 MB). The second console boot ran out of memory at the title (free 1 MB);
     * a fuller ring ends a batch early, nothing worse (rsx_vulkan_backend.c). Sixth console boot (2026-12-18): uniforms
     * 0.25 MB (the PC replay's title and intro: a batch's most 72 KB). Round 12: vertices 2.5 MB (they go up packed as the
     * game has them), indices 0.5, staging 1 (texture levels are written straight into place): 12.75 MB in all. */
    { "F360_VK_RINGS", "2.5,0.5,0.25,1" },
#endif
    /* journey360 (round 6): rsx_draw_engine.c rsx_draw_engine_gpu_copy. From the title on Journey copies its scene and
     * its depth into main memory every frame (Edge MLAA's input, the glow passes' depth); each copy read back to
     * guest memory costs the console ~0.35 s a frame (write-combined reads). Kept on the GPU, and the frame drawn
     * without MLAA's edge smoothing. Every build (the replay too, tools/rsx_replay_vk.c). =0: through guest memory. */
    { "J360_GPU_COPIES", "1" },
};

static inline void f360_apply_env_defaults(void)
{
    const char* off = getenv("F360_ENV_DEFAULTS");   /* =0: none of them, for a bisect */
    if (off && *off == '0') return;
    for (size_t i = 0; i < sizeof k_f360_env_defaults / sizeof k_f360_env_defaults[0]; i++) {
        if (getenv(k_f360_env_defaults[i][0])) continue;
#ifdef _WIN32
        _putenv_s(k_f360_env_defaults[i][0], k_f360_env_defaults[i][1]);
#else
        setenv(k_f360_env_defaults[i][0], k_f360_env_defaults[i][1], 0);
#endif
    }
}

#endif
