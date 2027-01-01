# journey360 handoff

Guest addresses are EBOOT (NPUA80275) virtual addresses. Diagnostics: `F360_PROBE=<hex>,...` (console/rehost/rehost.c,
handlers by position in console/rehost/rehost_glue.c `rh_probe_hit`). Test host:
`tools/xsdk/build_console.sh linux64`, then `tools/xsdk/run_rehost.sh <run> <seconds> [ENV=...]`.

## Round 13 (2026-12-31): the tenth boot, and how rounds are tested from now on

**The tenth boot (candidate 71651249) was the first past the black screen.** ~130 s, 894 flips. Logos 17-19 frames a second,
the title 2.5-2.7, its picture garbled and blurry with a line of changing blue pixels across the middle.

### What its log showed

- **Every SPU job ran lifted: round 12's native jobs were never switched on there.** Their registration in
  console/rehost/rehost_main.c stood under `#if !defined(F360_XSDK)`, with the test host's job recorder. So 455-467 ms of jobs
  a frame (five workers together) where the model's ~96 were expected. Round 12's job figures held for the test host only.
- **The backend's worker spent 59% of its time inside submits, ~230 ms a frame.** The title copied its targets so that draws
  could sample what they draw into: four 1280x672 copies a frame, each a full-screen draw that threw target, depth and stencil
  out of eDRAM, and one 640x360 half-float copy that vulkan4xenon makes with the CPU: a wait for the GPU to finish the frame so
  far, then 1.8 MB read from write-combined memory (21-80 MB/s). How much of the 230 ms that is, the next log says.
- **One command buffer was refused at the title's first frame** (VkResult -8), and the draws and textures in it were lost:
  a compressed level larger than the staging ring (1 MB since round 12) went up in bands, and vulkan4xenon refuses a copy into
  part of a compressed level. Which texture it was, the log doesn't say. That alone may not explain the whole picture.

### What changed

- The native jobs are registered on the console. The log says so (`[rehost] native jobs: 26 programs`), and each `[jobprof]` line
  gives how many of an image's jobs ran native.
- **No feedback copies on the Xenos** (`J360_SNAP_ALIAS`, `=0` copies): a draw samples the target's own memory while it draws
  into eDRAM. vulkan4xenon's patch 0006 makes it resolve a target before a pass that samples it.
- A compressed level is never sent in bands; one past the staging ring is written straight into its image.
- For the next log: pictures of what the console draws (`F360_CAPTURE` at flips 690, 900, 1300, 2000, 3000;
  `F360_SURF_DUMP` at 710 and 1320: BMPs beside the XEX), the renderer's report with GPU time a pass every 100 flips
  (`J360_VK_STATS_EVERY`), and the profiling vulkan4xenon linked (`V4X_PROFILE=1`: what each submit spends, every 10 s).

### How rounds are tested from now on (forever360's way)

The user, after this boot: 25 minutes for a test run is excessive when the console then does something else than the build
that seemed to work. One round is one console run. Each round makes the biggest change the last console log supports, and adds the reports the next
decision needs. Off the console only a short check that new code runs. The 25-minute PC runs are over: the PC accepts what
vulkan4xenon refuses, has no eDRAM, and its timings say nothing about the 360. A feature counts as on only when the
console's own log says so. The folder and WSL are cleaned up at the end of each round.

### Checked before staging

Candidate 4d79ff1f, for the eleventh boot.

- **Replay of the title's first frames** with and without feedback copies: the picture is the same (largest difference 1 of 255);
  the copies, 5 a frame, are gone. The PC shares one memory between the two, so the console has to confirm the order.
- **Xenia, the staged code with the stock display code** (run r13b): self-tests passed, 26 native jobs registered, logos right in
  the pictures it wrote itself, nothing refused, on to flip 651 in the title's load, where Xenia has always stopped.
- `xenon_vmx_check`: no vector instruction the Xenon lacks. The native jobs' largest stack frames fit the workers' 640 KB.
- **Not checked, the console decides:** the native jobs on real hardware (no run off it gets to them in the console build), the
  title's picture, the frame rate.
- If it dies in the title, `J360_NATIVE=0` in a j360_env.txt beside the XEX tells whether the native jobs are the cause;
  `J360_SNAP_ALIAS=0` brings the copies back.

### Cleaned up (2026-12-31)

work/ is down to what the builds and the next round need. In WSL, /opt/journey360-xsdk went from 14 to 2.7 GB; gone: the long
capture (cap/n1.rpl, 8.9 GB), the job recordings but title and play, replay results, the Xenia variant, qemu's sources.
Kept: cap/n1a.rpl (the title's first frames), builds, deps, replay programs. Without n1.rpl the shader pack can only be made
again from a new capture (work/shaders holds the pack and its sources). The distro's disk file was compacted afterwards
(`wsl --manage CTR360-XSDK --compact`, distro stopped by itself): 35.8 to 23.5 GB.

### Next, in order

1. The console log and pictures of this build: garbling first, then the GPU's time a pass and the submit's stages.
2. Textures the game rewrites each frame (1024x1024 and down) are written by the CPU after a wait for the GPU to be done with
   the last frame's: two images in turn would end that wait.

## Round 12 (2026-12-31): towards 30 frames a second

**Correction (round 13): on the console the native jobs below were not switched on, so the job figures hold for the test
host only.**

**Where it stands, by the cost model (the console takes ~1.4-1.6x model time): each of the title's four CPU parts now fits
a 33 ms frame. The GPU's part has never been measured there.** None of this has run on a console yet.

| A title frame | Round 11 | Now | On the console, estimated |
|---|---|---|---|
| SPU jobs, all of them | 590 model ms | 64 model ms | ~19 ms on five workers |
| the walker (FIFO, draw engine) | not costed | ~15 model ms live (36 in a replay, which adds its own reading) | ~22 ms |
| the backend's worker | not costed | 8.9 model ms | ~13 ms |
| the game's main thread | - | unchanged | ~25 ms (24-48 ms with waits, boot 9's loading) |
| the GPU | - | - | not known: the next log gives it per pass |

The parts run side by side, so the slowest one sets the pace, if the GPU keeps up.

### What changed

- **Native jobs** (console/native/): 26 of the SPURS jobs a frame spends its time in, written for the Xenon straight on main
  memory. `J360_NATIVE=0` runs the lifted code, `=2` writes results in the original's form for comparing with recordings,
  `J360_NATIVE_OFF=<image>,...` leaves some lifted.
- **Native loops inside lifted jobs** (console/native/j360_native_loops.c, put in by tools/xsdk/job_loops.py by block label):
  the hot loops of ClothRelax (5) and ClothRender (6). `J360_NATIVE_LOOPS` bits 0-3 switch them.
- **The guest's vertices as they are:** 11:11:10 packed normals fetched by the GPU (patches 0012 in tools/xsdk/patches and
  0004 in patches-v4x), so 270 of the title's 320 draws are no longer converted (`J360_NO_CMP32=1`: the old way).
- **A geometry store** (rsx_geo_store.h): streams and indices that stay the same are kept in GPU memory.
- **Main-memory streams and textures are read by the worker, in place** (`J360_BE_INPLACE`), not copied by the walker first.
- **Texture checks** (`J360_TEX_CALM`): a texture that stays still is hashed in full ever less often (2,604 to 439 full hashes per
  100 title flips).

### Labels wait for what the worker still reads

Presents are queued, so the worker can be well behind what the game has been told, and the game reuses memory once a label
says the GPU is past it. The first live run with in-place reads showed it: one stream overwritten before it was read, 11
times. Now `rsx_be_label` queues a label behind the reads it covers and the worker writes it in its turn (Journey releases two
after every draw, ~640 a frame: waiting at each cost ~65 waits a frame). SET_REFERENCE, NOTIFY and present wait instead
(`rsx_be_guest_passed`). `J360_GEO_CHECK=1` hashes every such read twice and reports what changed in between.

### The shader pack was out of date

Since round 10 the glow's half-float targets turn into RGBA8 ones (rgb / 4) at the first blend, and the programs that read
them get a x4. The pack was never made again, so the console would have compiled those itself (glslang and xost), four of them
at the title. **Make the pack again whenever the renderer's rewrites change.** `J360_REPLAY_SKIPTO`/`J360_REPLAY_STOP` and
`PS3RECOMP_SPIRV_CACHE` collect a range's programs; run ranges side by side.

### Not a fault of the console's: the striped robe

Replayed gameplay showed the traveller's robe covered in fine stripes. The robe has four attributes at one address, and
`rsx_vk_stream_host_order`, which turns vertices to a little-endian PC's order, turned those bytes four times: garbage
texture coordinates. Only the PC does this. `J360_PS_OUT=<program>|<HLSL float4>[;...]` in a replay makes a fragment program
show a value (`@<n>:<value>` after its n-th line, `+` keeps its alpha test): how it was found.

### Checked before staging (2026-12-31): candidate 71651249, for the tenth boot

- **run190** (PC, test host, the console's memory budget, workers and thread priorities, `J360_NODRAW=1`): title, START and on
  to flip 2100, where I stopped it. 417,920 stored streams compared, 0 stale; every in-place read checked, 0 changed. It had
  the round's CPU code, and ran before the robe fix and the new shader pack. It drew nothing.
- **Pictures:** 8 title and intro frames identical to those from before the renderer's changes, also with the console's ring
  sizes (`F360_VK_RINGS=2.5,0.5,0.25,1`). Seven later frames up to flip 2400 looked at: right, the robe too.
- **The shader pack** holds every program flips 0-2449 of the capture ask for, 116 with the older ones; the 10 new ones compile
  with xost. Areas past the opening are not in any capture: the console compiles those itself, a hitch each.
- **Native jobs** against the recordings: rounding differences only (ClothRelax's positions within ~0.02).
- `xenon_vmx_check`: no vector instruction the Xenon lacks.
- **Xenia, the staged code with the stock display code** (run r12d, 75 s): all self-tests passed, 116 programs in the pack, the
  logos at 19.3 frames a second, no fault. It gets no further than the logos and the title's load, so it says nothing about
  the title or its speed.
- **Not checked, the console decides:** the real frame rate, and all of the GPU's time.

### Left undone at the end of the round

- **The clean-up.** work/ still has this round's pictures, logs and run folders, WSL's /opt/journey360-xsdk has the captures
  (cap/n1.rpl, 8.9 GB: needed to make the shader pack again), jobrec/, replay/ and runbin-run18*/190.
- `[hle] unresolved NID 0xFF0A21B7`, 40 times in run190: not looked into.

### Next, in order

1. **The next console log.** Frame rate at the title, the GPU's time per pass, `[jobs]` and the walker's times against the
   table above.
2. If the GPU is the limit: the title's passes (render size `F360_RENDER_ROWS`, the glow chain, the shadow maps).
3. More job time: images 36 (5.1 model ms), 39 (4.7), 34 (3.7), 48 (3.1), 31 (2.9) are the largest after ClothRelax.
4. The main thread, once its real cost at the title is known.

## Round 11 (2026-12-30): boot 9's black screen, one job that never ran again

**Boot 9** (C3F8A38C) sat on black after the logos for five minutes. It was a hang, not slowness. Its watch log: at 41 s
the fifth job worker finally started, took LoadCell job 0x193EB500 and never finished it ("for 2996 ms" at 44 s, and on);
every chain, and so the main thread, waited on that job.

**Cause: thread priorities.** On the Xbox 360 a thread gets no time at all while a higher-priority one on the same hardware
thread can run. Worker 5 (hardware thread 2, priority -2) shared it with the renderer's `frame_clock` (priority 0), which
polled a whole millisecond at a time and never slept: hardware thread 2 was 61-63% busy with it in boots 7, 8 and 9. The
worker only started because the renderer once blocked on a pipeline. Boot 8's 10-16 s sand job on hardware thread 5 was
the same kind of thing. Linux never starves a thread this way, so no PC run could show it.

The fix:
- **The renderer sleeps when idle** (rehost_main.c): 100 us of polling, then a sleep to the next kernel tick (~1 ms).
  `F360_IDLE_SPIN=1` is the old loop.
- **console/platform/j360_sched.c** (both hosts): the one table of which role runs on which hardware thread, and the
  workers' priorities: -2 only while a job runs, 0 otherwise. Walkers are at 0 too (were -1).
- **A guard thread** (hardware thread 4, priority +4, every 2 ms) raises a worker to 0 when its job has lasted more than
  8 ms, or its waking more than 100 ms. It takes no lock and logs nothing: a starved worker may hold either lock. Its
  figures (`[jobguard]`) are printed by the watch.
- **Each worker sleeps on its own semaphore** (cellSpurs.c); the shared condition variable is gone. The pool is made once:
  walkers arriving together could make it three times (15 workers, ids used twice; seen on the PC).
- **f360_watch.txt has a `workers` line:** each worker's state, for how long, its jobs and how often it was raised.

**The console's scheduling, on the PC:** `J360_HW_SCHED=6` puts the game's threads on CPUs 6-11 under SCHED_RR with the
console's priorities. `J360_SCHED_SPIN=1` is the old renderer loop, `J360_JOB_GUARD=0` no guard. All with J360_HW_SCHED=6:

| Run | Build | Result |
|---|---|---|
| run171old | old loop, no guard | **boot 9's hang**: stops at flip 502, the worker on hardware thread 2 in a LoadCell job |
| run172spin | old loop, first guard | stops at flip 490: the guard itself waited on a lock (glibc's pthread_setschedparam) |
| run173spin | old loop, the guard without locks | goes on past it (535 flips when stopped) |
| run174 | the fix, 246 MB, rough estimates | title, START, the intro; **crashed at flip 1350** (next) |
| run178 | both fixes, 246 MB | title, START, the intro, **past flip 1350** to 1655 at 1,680 s, where I stopped it; no assertion, no refused DMA |

### A second fault, found by run174: the walker read the next lap's commands

At flip 1350 (2,060 s) dune jobs (images 20, 12, 13) found floats where their parameter blocks should hold addresses;
image 13 stopped on its assertion and the program crashed. Round 10's build has this too.

Journey's chains loop: GUARD, jobs and SYNCs, one last job, then SYNC, FLUSH, RESET_PC to the GUARD. The last job tells the
PPU the lap is done, and the PPU may then write the next lap's commands into the same place. Since round 10 a worker runs
that job while the walker sleeps. When the walker woke late it read on from the old position in a list that was already the
next lap's, and ran its jobs without waiting at the GUARD, before their parameters were ready. The old serial walker ran the
last job itself and read on at once.

Now the walker looks for that way back **before** it queues the last job (cellSpurs.c, `jc_lap_end`) and goes straight to the
GUARD. The test host's switches: `J360_LAP_AHEAD=0` is the old way, `J360_WALK_LATE=<ms>` brings the walker back that much
late, `J360_JOB_STALE=1` prints `[stale]` lines: a lap's end written over while its walker slept, a queued job whose
descriptor or inputs changed before it ran, a chain a whole lap behind its guard.

| Run | Walker | Result |
|---|---|---|
| run176late | old way, 1.5 s late | the lap's end at 0x19402510 written over with jobs 0x193E7680... during the title load |
| run177late | looks ahead, 1.5 s late | the same overwrite, passed; no stale job inputs; 578 flips when stopped at ~230 s |
| run178 | looks ahead, 0.2 s late | 37 overwrites met and passed |

**Test runs must use the console's settings.** SPURS_JOB_WORKERS=5, SPURS_JC_PARALLEL=1 and PS3_AUDIO_OUT_CHANNELS=2 were
defaults for the console build only (f360_defaults.h), so round 10's PC runs, run167 included, ran with no worker at all, on
the old serial path. They are every build's defaults now.

Ruled out as the cause, by replaying all 671 jobs of a title load (jobrec/load.rec; tools/jobcost/README.md has the
switches): the Xenon's rough estimates (no hang; differences of the last bit), and a local store that starts as junk (no
hang, no halt).

**SampleEnvColor (image 26) uses what an earlier job left in its store.** It keeps line buffers from one row to the next
(four rows of 0x400 bytes right after its height field) and reads them for the first row before writing them. The original
SPU code does the same when interpreted (`SPU_JOB_INTERP=26`), so this is not the lift. With zeros or junk there its 64x32
colours change visibly; after another image 26 job they look right (sand). With five workers, which job came before
varies. If the console's sand or ambient colour jumps from tile to tile, start there: keep the last image 26 job's line
buffers and hand them to the next.

Not looked into: image 48's job 0x15989900 writes 39,396 other bytes with a random store, none with 41414141.

Boot 9's job times against the model (ms a job, console/model): image 1 1.93/1.35, 8 4.29/2.68: the console takes ~1.4-1.6x
the model. That makes round 10's title frame **about 4-5 frames a second; full speed is still far off**, and round 10's
"Next, in order" is still the list for it.

### Checked before staging (2026-12-31): candidate efb421ab, for the tenth boot

- **run178** (above): PC, the console's memory budget, workers and thread priorities. 11.8 MB of the budget left at the
  least, 0 bad pager blocks. It ran before the self-test and `J360_LOG_MS` below were added; both are off by default and
  nothing else changed after it. Its log has a chain waiting 3-4 s once, in the title load: job 0x1595AF80 (binary
  0x005D6380), one heavy sand job that takes that long under qemu in every run, and ends.
- **The job pool on the console build's own threads:** `J360_POOL_TEST=<laps>` (j360_env.txt) runs lists of stand-in jobs
  on two chains before the game starts. In Xenia: 4,000 laps, 110,700 of 110,700 jobs ran, no lap let go early, the guard
  raising late workers (run p3). On the PC: 41,246 of 41,246, with the renderer's old busy loop too (run180, run181).
- **tools/pager_test/run.sh:** all four runs ok. **tools/spu_vmx_test/run.sh:** 900,000 checks, 0 failed. The scan finds
  no vector instruction the Xenon lacks.
- **Xenia dies before the title's first job** (0xC0000005 at flips 609-643, during the title load), so it never runs the
  game's own jobs. Not from this round: round 10's code, rebuilt and run the same way (run c1), dies at flip 639 too, and
  round 10's build went past that point on the console (boot 9). The cause is not known. `J360_LOG_MS=1` writes the log
  out every millisecond, for the last lines before a crash.
- **Not checked, the console decides:** the fix under the console's real scheduler, and speed.

## Round 10 (2026-12-30): the SPU jobs' cost, and a copy the CPU made

Boot 8 (cf9fbb7) sat on black after the logos because it drew about one frame every 8 s: the main thread waited for SPU
jobs (~15 s of job time a frame), and one worker shared hardware thread 5 with an always-busy sound engine thread
(what keeps it busy is not identified). The pager worked on hardware.

A title frame's jobs by the model (tools/jobcost, one hardware thread with its core to itself):

| | model ms a frame |
|---|---|
| boot 8's code | 3051 |
| fast VMX forms of the missing SPU operations, spu_peephole.py | 1052 |
| the scalar pass, spu_scalar.py | 620 |
| splats that stay in the vector registers | **590** |

Calibration from boot 8: normal console threads took ~2x the model's ms. 590 x 2 over five workers is ~240 ms a frame:
**about 4 frames a second from the jobs alone, not playable yet**. Full speed needs ~80 model ms. Nothing here has run on
the console.

- **The scalar pass** (tools/xsdk/spu_scalar.py; J360_SPU_SCALAR, ON). SPU code does its scalar maths in lane 0 of vector
  registers. Lifted literally, every address, compare and single float crosses between the Xenon's register files
  through memory (a load-hit-store, ~51 cycles). The pass puts each promoted function in SSA form, works out which lanes
  are needed and as what, and writes addresses, conditions and integers as GPR code, single floats as FPR code, whole
  vectors as VMX. Constants come from the image's ELF where the job never writes them (work/spu_jobs/images); a quad that
  is all zero there is taken for a variable (image 46 went wrong by 2% before that rule).
  - `J360_SPU_KCHECK=ON tools/xsdk/build_console.sh linux64`: `[spu] KCHECK` lines when an assumed constant differs at run
    time. Not for the console.
  - Its input is prepared by tools/xsdk/prepare_jobs.sh (every register promoted, then the peephole). promote_jobs.sh's
    size rule no longer applies to the jjob_* images.
- **Splats** (spu_helpers_vmx.h, spu__splat8/16/32). GCC folds `vec_splat(v, n)`, and a constant `__builtin_shuffle` too,
  into "extract the element, splat the scalar". Without direct moves that is stvx, lbz, stb, lvebx: two load-hit-stores.
  They are inline `vspltb/h/w` now. **Applies to every xSDK port with VMX code.**
- **The renderer's 0.6 s a frame** ("draw: texture binds" in boot 8's log). Not the binds: Journey samples the target it
  draws into, the backend copies it each time (vk_eng_color_snapshot), and vulkan4xenon did whole-level
  vkCmdCopyImage on the CPU, reading write-combined memory at 20-40 MB/s (3.7 MB a copy). patches-v4x/0003 draws them on
  the GPU where the format allows (RGBA8, which the narrowed targets are), as it already did parts of a level. The log
  says `image copies of a level's texels drawn by the GPU` once. The PC replay does not run vulkan4xenon: **only compiled**.
- **New job pool** (cellSpurs.c, SPURS_JC_PARALLEL=1): 5 workers, none on hardware thread 5.
- **A half-float glow target** becomes RGBA8 when it is blended into (rsx_vulkan_backend.c, vk_hdr_narrow_now): the console
  refused those draws. Replay rm5 against rm4, frames 680-1080: largest difference 12.
- **tools/jobcost** (its README): records jobs from the running game, replays them alone, checks their output and costs
  them. How this round was measured.

Tried and left out:
- spu_sched.py (statements ordered against load-hit-stores): 2-21% slower. Removed.
- A faster DMA copy (dcbt + dcbzl): forever360 measured one slower than memcpy on the console (spu_dma.h), and boot 8's
  own counters give all DMA a few ms of worker time per 10 s. The model shows it far too dear: it knows no prefetch.
- Skipping jobs whose inputs did not change (J360_JOB_CENSUS): only ~22% of the title's cost.

Where the 590 ms are (model ms a frame): 38 SandTextureBlit 74, 8 DuneAddFluidLoose 50, 19 DuneGenIdxs 45, 26 SampleEnvColor
37, 1 BlendLodNorms 36, 18 GenHmTex 36, 23 GenTex 34, 24 GenVerts 22, 30 FluidSim 20, 5 ClothRelax 20, 21 GenNorms 18, 16
BlurAo 18, 27 DuneSim 17, 41 Relax 16; the other 27 together 147.

**Next, in order:** (1) read this build's console log: `[jobprof]` ms per image against the model, the frame rate, the
V4X line above. (2) Hand-written VMX for the biggest images: 38 SandTextureBlit's blend loop (sub-pixel avgb filter, 4
bits an axis: fewer would do), 8 DuneAddFluidLoose's bilinear resample of an 88-wide int16 field onto the 64x64 grid, 19
DuneGenIdxs, 18 DuneGenHmTex, 26, 1, 23. Most of what is left in them is values that must cross register files, which only
a whole-loop rewrite avoids. (3) Fewer or smaller cosmetic jobs (sand texture, fluid, dune blur) at the console's frame
rate; the PS3 spends ~100 ms of SPU time a frame, more than three Xenon cores have. (4) The instruction cache: 20-33% of
the small jobs' cost is cold code, a job at a time.

Job names (image = the Nth of the sorted jjob_* folders): 1 BlendLodNorms, 2 ClothCompact, 3 ClothOcclusionCube,
4 ClothPrep, 5 ClothRelax, 6 ClothRender, 7 DuneAddFluid, 8 DuneAddFluidLoose, 9 AddPattern, 10 AddPosDiffs, 11-13
BlendBorder Ao/Norms/Pos, 14 BlendLodAo, 15 BlendLodPos, 16 BlurAo, 17 GenAo, 18 GenHmTex, 19 GenIdxs, 20 GenLinBuff,
21 GenNorms, 22 GenOffsets, 23 GenTex, 24 GenVerts, 25 LoadCell, 26 SampleEnvColor, 27 DuneSim, 28 StampCell, 29
FluidBspline, 30 FluidSim, 31-37 particles and ribbons, 38 SandTextureBlit, 39 CubeMap, 40 Mip, 41 Relax, 42 Sort, 43
SrcGen, 44 Update, 48 VoxelUpdate.

### Checked before staging (2026-12-30): candidate C3F8A38C, for the ninth boot

- **Recorded jobs, replayed alone** (tools/jobcost, title.rec and play.rec): 209 jobs. 181 write the same bytes. 23, 29, 36
  and most of 5's differences are there with the code from before the pass too: these jobs write out local store left by
  the job before, which a replay alone doesn't have. The rest is float rounding: 27 (5e-13), 41 (1e-7), 9 (7e-9), part of 5.
- **`J360_SPU_KCHECK` build:** no assumed constant differed, in both recordings and in the whole of run167.
- **The SPU helpers** (tools/spu_vmx_test/run.sh): 900,000 checks, 0 failed.
- **Test host at 246 MB** (run167, the KCHECK build): title load, START at flip 740, the intro to flip 1190, where I stopped it (30 minutes). No fault, assertion, stuck chain
  or KCHECK line; 4,215 blocks packed, 1,751 back, 0 waits, 0 bad, 26.8 MB free at the least.
- **Its frames** (recorded, replayed in Xenos mode, looked at): replay rm6, 680 to 1120, side by side with rm5's to 1080. Same title, white
  fade, dunes, focus and shadows. rm5 has thin dark lines and pale dots across the dunes that rm6 lacks (cause not looked
  into). rm5's 1120 and 1160 are a colour gradient only because its capture stopped recording memory at flip 1100;
  rm6's 1120 is the two banners in front of the sun. Replays need `PS3RECOMP_VK_XENOS=1 J360_FP16_TARGETS=8
  J360_SWAP_IMAGES=2`: without them the depth of field blurs everything, which is not the console's picture.
- **tools/pager_test/run.sh:** all four runs clean.
- **The console XEX** was built from an empty folder; the scan finds no instruction the Xenon lacks. In the patched Xenia it
  boots, passes the pager's and write tracker's self-tests, starts the five workers and reaches flip 659, the title's first
  jobs. Xenia then dies with a host exception in the same guest function as run x11 did (same call path); the eighth boot's
  build did that there too and went on on the console.
- **Not checked, the console decides:** speed; the renderer's copy on the GPU (vulkan4xenon patch 0003: neither the PC
  replay nor Xenia runs it); the job pool's behaviour on the real threads.

WSL is shared (16 GB): run everything through a memory cap (work/lim.sh, a 6 GB cgroup), one game run at a time.

Corrections to the notes below: run155 had not passed run153's flip 1184 when that was written (it later reached 5,301);
run x11's Xenia crash (0xC0000005) has no known cause; frame 680 of the memory-limited replay was still fading in.

### What is kept, and how to get the rest back (cleaned up 2026-12-31)

- **In the project folder:** game/ (.pkg, .rap); deps/ (ps3recomp with its patches applied, glslang, headers); in work/
  (never in the repository): elf, loader, prx, ovl, rehost (the decrypted executables and what 360convert makes of them),
  spu_jobs and spu_elf (the lifted SPU code, job images), shaders (the console's shader pack), console/boot7 and boot8
  (logs), pager and wsl_*.sh (measuring and debugging scripts), lim.sh, jobcost/*.txt (cost tables), the logs of run167,
  174, 176late, 177late and 178, xenia (the patched executable, its scripts, local-xenia.patch with the source's commit).
  For a Xenia run: work/xenia/variant.sh, `nm -n -S` of its f360.elf to nm.txt, funcs.py, the disc folder at
  work/xenia/game/disc, then run_sync.ps1 with `-Extra "--max_stackpoints=4194304"`.
- **In WSL** (/opt/journey360-xsdk, outside the project folder): the builds, the patched deps, the job recordings
  (jobrec: title and play; load.rec was deleted, J360_JOB_REC makes it again) and qemu-plugin. build-linux64 has the
  release settings; build-xsdk holds the ELF of the tenth boot's build, for reading its crash addresses.
- **Deleted from the folder, and how to make it again:**
  - The unpacked game (work/root_fit), which every test-host run needs as J360_GAME_ROOT: copy the USB's
    E:\Apps\journey360\disc to work\root_fit and add an empty folder `game`; or run
    `py -3.13 tools\convert360\360convert.py <.pkg> --out work\stage\journey360 --no-pause` and use its `disc`.
  - Xenia's source and build (11.5 GB): clone the commit named in work/xenia/local-xenia.patch, apply it, build.
  - Old replay pictures, logs, one-off edit scripts, earlier copies of the lifted jobs.

## Round 9 (2026-12-29): guest memory packed while nothing uses it

Resumed 2026-12-29: the PS3 re-host continues (the PC version stays an idea). Boot logs: work/console/boot7.

- **Seventh boot** (D5681224): crashed to the dashboard after the logos. Out of memory again, during the title's load.
  - Guest commits at 0x15BA0000 failed with 0xC0000017, then a write there faulted: `[fault] code C0000005 at
    84D9EC88 (guest 000EEC88) ... write to 1665ADE0`.
  - Free memory fell 67 -> 9 -> 0 MB as guest commits rose from 271 to 306 MB (user heap 107 -> 132, rsx 129 -> 138).
  - GPU images were refused from flip 662 with only 32.7 MB in use.
  - The release self-test passed on the console (decommit 4.8 us, read fault 16 us, zero page, write fault). Write
    tracking ran by inaccessible pages.
  - No texture was given back before the crash: no `given back` line at all. The likely cause is eng_wt_release (and
    eng_wt_track) skipping pages the kernel wrote in the last 64 frames: the title's textures had just been read from
    disc, and memory ran out during that load.
- **Why it doesn't fit.** By the title the game holds all 101 Wads (145 MB unpacked) and commits ~305 MB of guest memory;
  the graphics side needs ~100 MB more. A title has 480 MB; after the image (53), stacks (23), graphics (104 pool + ~12),
  other heap (~21) and unmanaged guest memory (~20), about **246 MB** is left for the guest. A census of the test host
  there (tools/mem_census.py) found ~55% of the guest's blocks pack away.
- **The pager** (console/rehost/j360_pager.c, its header says how it works; j360_pack.h the codec): guest memory in 64 KB
  blocks. A block nothing touched for a while is closed (no access), and if still untouched packed into a store and
  given back; a touch faults and unpacks it. It works harder as free memory falls (levels 1-4 under 56/36/22 MB, or while
  a thread waits). Covers the EBOOT's data, the game's heap and RSX local memory. The page release of round 8
  (J360_TEX_RELEASE) is off while it runs.
- **On the console** (rehost_xsdk.c): a mapping is open to every thread or to none, so a block's bytes are copied with the
  other five hardware threads held by priority-16 waiters (4 ms for them to come, 50 ms at most held). Every kernel
  memory call goes through one lock (mm_enter), taken before a stop. If they can't be held, copies are made without.
- **Graphics memory in one piece at boot** (rh_gpu_pool_init, 104 MB, less if refused): contiguous memory runs out once
  64 KB pages come and go. Blocks that don't fit go to the kernel.
- **Boot self-tests:** 50 stops, the store's address space, then a block of the heap and one of RSX memory closed, packed
  and back. Failing leaves the packing off (`[pager] off: ...`), which is boot 7's build again.
- **Off the console:** `J360_PAGER_BUDGET=<MB>` gives the test host that much for managed memory and the store,
  `J360_PAGER_SCALE=10` slows the pager's clock for qemu, `J360_PAGER_FAIL=<%>` refuses calls.
- **tools/pager_test** runs the real console sources on a stand-in for the kernel under qemu-ppc, with a budget, refused
  calls, broken features and six hardware threads. It found: a deadlock with no memory left to pack into (4 MB are now
  kept for the pager), a file read's buffer closed under the kernel (pins), one missed stop turning the pager off, and
  pages left closed when a call was refused.
- **Console log lines:** `[pager]` every 5 s while it works (free MB, level, blocks by state, waits, BAD must be 0, stops
  held/missed/late), `[mem] graphics memory: used of pool`, and a pager line in each f360_watch.txt record.
- **Switches** (j360_env.txt beside default.xex): `J360_PAGER=0`, `J360_GPU_POOL_MB=<MB>`, `J360_GPU_FLOOR_MB=<MB>`.

### Checked before staging (2026-12-30): candidate 9B4D9FFC, for the eighth boot

- **Test host at 246 MB** (run153): title load, START at flip 740, the intro to flip 1184. 3,851 blocks packed, 1,524 back,
  0 waits, 0 BAD, 18.5 MB free at the least. run155 (stick held forward from flip 900) went on past it.
- **Its frames** (run153 recorded, replayed in Xenos mode, 680 to 1080): the same picture as the run without a memory limit.
- **tools/pager_test/run.sh**: four runs (roomy, tight, 2% of calls refused, threads that can't be held) with no wrong or lost
  data. A boot step forced to fail (`one <MB> <refused %> <seconds> <MOCK_BREAK 1-8>`) either has a fallback (2, 4-7) or switches the packing off and boots on (1, 3, 8).
- **The console XEX in Xenia** (a local, patched build of oktanon/xenia-canary-xsdk 8855e35 on a hidden desktop; scripts in
  work/xenia, not in the repo): boots, passes the pager's self-tests, loads all 103 level files boot 7 opened, and reaches flip
  657. ~4,300 blocks packed and ~600 back on the game's own faults, 0 BAD. It then stops on limits of Xenia itself.
  - Needed there: xsdk's display.c without the interlaced-output patch, `--max_stackpoints=2097152`, `--writable_code_pages`,
    botw360's guest-fault patch, and a fix to its `stwcx.` with a constant value.
  - `J360_PAGER_LESS_MB=<MB>` makes the pager act as if that much less were free (Xenia doesn't show commits).
  - Its free-memory figure never falls, so it says nothing about the budget. The title's first frames never ran there.
- **Found on the way:** the runtime looked up the console's own network name each time the game asked for its address (1,055
  times in boot 7's log, on the main thread). The console now answers without a lookup.
- **Not checked, the console decides:** speed; whether 104 MB of graphics memory comes in one piece (it takes less if
  not); the pager's timing on the real CPU.

### The boots so far, and what answers each

| Boot | What happened | Cause | Now |
|---|---|---|---|
| 1 | crash at start | 8 MB code pool, 8.5 MB needed | 9 MB pool |
| 2 | black at the title | out of memory | cuts, then the pager |
| 3 | hard freeze at the title | the SPU print fault, most likely | patched routine |
| 4 | black after the logos | SPU print handler followed a NULL list for ever | patched routine |
| 5 | crash after the logos | vector multiplies the Xenon lacks, in guest code | scalar replacements |
| 6 | black after the logos | out of memory on the title's first frame | the pager |
| 7 | crash after the logos | out of memory in the title's load | the pager, graphics memory set aside at boot |
| 8 | black after the logos, guide slow | about one frame every 8 s: SPU jobs, one worker starved | round 10 |
| 9 | black after the logos | a job worker starved by the renderer (round 11) | the renderer sleeps, a guard raises late workers |
| 10 | not run yet: candidate efb421ab | | |

Logs to ask for after a test: default.log, f360_tail.txt, f360_watch.txt.

## Round 8 (2026-12-17): SPU work for the console

The test host can't time the 360, so this round went after the costs it can count: SPU code that still ran in the
interpreter, SPU work whose results nothing reads, and lifted code size.

- **Interpreted SPU code.** `SPU_INTERP_STATS=<s>` (deps/ps3recomp runtime/spu/spu_interp.c: steps by image and LS
  page, per-image totals, entry points; on by default every 60 s, f360_defaults.h) showed ~6.5 M interpreted SPU
  instructions a qemu-second at the title, ~10 M a frame: about 250 ms a frame on Xenon. Five causes:
  1. tools/lift_spu_jobs.py took workload 0's job bodies (header 0x80, size, h2, -1) only with h2 0x90; 18 more
     (h2 0x3C0, 0x1E8, 0x710, 0x1390, 0x16A8; up to 27 KB, such as 0x69D990) were never lifted. Any h2 now.
  2. The policy module (jpm_00672F80) stacks bodies at varying LS addresses (0x673F10 at 0x2540 or 0x2570 behind
     0x685410; 0x676710 and 0x676210 from 0x40B0). All 85 are lifted position-independent at canon 0x1400
     (build_spu_workloads.py `--reloc IMAGE`, new: passes spu_lifter --reloc) and registered with
     spu_overlay_register_region_reloc. Placed lifts missed there (interpreted) or ran a wrong function where an
     offset matched one: test host run 123 branched to 0 and hung at flip 623.
  3. The module enters a body at its header's third word minus 0x80 (+0x10 for h2 0x90, +0x690 for 0x673F10), not
     at +0: each lift starts there, +0 kept as a root; 0x673F10's second entry +0x3F0 is listed (EXTRA_FUNCS).
  4. The WWS job manager (jpm_006CD100) streams five Boomrang audio module ELFs into LS 0x4000. They were lifted but
     never made resident: console/rehost/j360_hle.c registers them by their code's first 16 bytes
     (spu_overlay_register_sig) and spu_channels.c's spu_wws_module_resident switches the resident overlay when the
     module at 0x4000 changes (`J360_WWS_LIFTED=0`: off). The manager's interrupt handler 0xA2C (ps3recomp's own
     --extra-funcs example) and its resume points 0xA68 and 0x32D0 are extra entries.
  5. The Edge Post stage (below) is lifted too (jstg_005F9380, placed at 0x5C00).
  After: ~0.05 M steps a qemu-second in run 125, under ~500 in run 129. Left: a few entries in one audio module
  (image 314136942, from 0x17168; ~25 K steps a second), which the embedded-program lift (work/spu_elf) would need
  as extra entries. `SPU_OVL_LOG=1` logs where each registered code image lands and every lookup that misses in a
  relocatable or overlay image; `SPU_DUMP_OVL=<dir>,<lsa>` dumps code GET'd to an LS address.
- **SPU work nothing reads** (console/rehost/rehost.c `rh_game_patches`, only with J360_GPU_COPIES): with the scene
  copy kept on the GPU, pass 064 samples the scene surface, so Edge MLAA (worker 0x7A75C, 5 SPURS tasks) and the
  Edge Post stage (worker 0x7BA48, 6 tasks, ~2 s a round on the test host, interpreted until this round) worked on
  stale main memory for outputs no pass read. MLAA's set-up, start and wait calls are nops; the post worker branches
  past its six kicks and its wait and still writes its label. `J360_MLAA=1` and `J360_EDGE_POST=1` run them. What
  the post stage does was found with a test card (test host only: `J360_SYNTH_COPY=1` fills the kept copy's main
  memory with patches, gradients, lines and a disc; `J360_POST_DUMP=<frame>,<dir>` writes the card, the copy after
  MLAA and the stage's output): an edge sharpener, each edge's bright side brighter and its dark side darker (250 ->
  255, 16 -> 0), +-1 in smooth areas. The frame lacks MLAA's smoothing and that sharpening; a GPU pass doing both
  is open.
- **Register promotion** (forever360 hw58's tools/promote_regs.py) through the new tools/xsdk/promote_jobs.sh: each
  function compiled both ways with the console compiler and kept promoted only where its code is smaller. The 49 job
  images: 5.94 -> 5.28 MB (-11%; SandTextureBlit image 38 -13%, image 30 -15%, image 8 -16%). Under the SPU ABI the
  policy module hung (run 126: its stacked bodies issued zero-size DMAs); with --no-abi the job managers, the Edge
  tasks and the audio modules saved under 1%, so they stay as lifted. Run promote_jobs.sh in WSL after
  lift_spu_jobs.py (which now drops the stale .prepromote copies of what it lifts again).
- Test host: from the title (flip 640) to START (740) round 7's run 114 took 680 s; run 127 380 s with MLAA and the
  post stage still running. Run 127's replay (Xenos mode) matches round 7: the title (720), the intro's glittering
  sand (960), the low sweep over the dune with its glints and soft shadows (1040).
  Run 129 (this round's lifts, the candidate's settings: MLAA and the post stage skipped): 1046 flips in 1480 s, no
  fault, no interpreter report in 24 minutes (each comes after 65,536 interpreted steps). Second entries in two more
  bodies (image 111, body 0x685410, at canon 0x1CF0; image 113 at 0x23F0) still miss, rarely: EXTRA_FUNCS next time.
- **First console boot** (that build): back to the dashboard during start-up. default.log ended with `[rehost] .jit
  pool 0x800000 bytes, need 0x882000` and `no code pool of 8855552 bytes`: console/rehost/rehost_xsdk.S's pool, where
  the game's PPU code is copied, was forever360's 8 MB; Journey's EBOOT, its two PRX modules and the trampolines take
  8.5 MB. Now 12 MB (the image ends at 0x86020000). The test host maps its pool to fit, so it never met this; it
  now prints `[rehost] code pool: ... needed, the console's .jit pool holds ...` at start, and `[mem] heap` every
  10 s against the console's 48 MB newlib heap (run 131: ~4.5 MB to the title, without the renderer). That boot's
  log also had the CPU benchmarks and every guest range committed or reserved: the steps before the pool work.
- Staged: E:\Apps\journey360\default.xex, SHA-256 7C323AD5..., 33,910,784 bytes; the .prxb files and rehost.bin
  are unchanged from round 7 (no need to run 360convert again).
- Also: `J360_DMA_CENSUS=<s>` (test host: DMA bytes by job image and direction), test-host threads named by role
  (thread_name.h, prctl), and the console's code is 33.8 MB (from 30.6): past the 32 MB a relative branch reaches,
  so the linker stubs the few calls between the first and last ~180 KB.
- **Second console boot** (the 12 MB pool): a pink flash, the logos, then black at the title (flip 649) with the
  guide slow. Out of memory: default.log's free memory went 329 MB (1 s) -> 287 (2 s, the renderer's rings) -> 222
  (4 s) -> 100 (30 s) -> 1 MB (39 s), then `malloc: NtAllocateVirtualMemory(260 KB) failed: 0xC0000017`, failed sbrk
  calls and a game store through a failed allocation (guest 0x319848). Journey loads all its data at boot: on the
  test host, with commits counted as the console makes them (vm.h's lazy branch, the 64 KB chunks the fault handler
  commits), the guest holds 234 MB at flip 546 and 283-285 MB from the title (flips 627-649) through START and the
  intro to flip 1104 (runs 134 and 135; 9-16 MB of it all-zero chunks, too little to reclaim). Cut for the console:
  - the 11 Edge MLAA and Edge Post SPURS tasks the game creates though their work is skipped: each was a thread with
    2 MB of committed stack, 22 MB, made at 37 s. rehost.c's `ps3_task_parked` names their ELFs (0x5F0F00, 0x5ED100)
    when their skip applies; cellSpurs.c CreateTask then makes no thread (`... is parked (its work is skipped): no
    thread`). With them parked the test host still passes the title (run 135, to flip 670); run 129, their work
    skipped and their threads idle, went on through START and the intro.
  - the draw batch rings: `F360_VK_RINGS=4,1,1,2` (f360_defaults.h), 8 MB a slot, 24 MB for three (33 before). A
    fuller ring ends a batch early, nothing worse.
  - the image, 11 MB (it ends at 0x85520000 now, from 0x86020000): the .jit pool 9 MB (the need is 0x882000); no
    unwind tables for C (CMakeLists.txt; .eh_frame 2.3 -> 0.9 MB); the draw engine's and the backend's pipeline tables
    1024 slots on the console (s_epipe 3.75 -> 0.47 MB; Journey's intro makes 32 pipelines, a full table logs
    `pipeline table full`); the SPU reservation bitmap covers 0x00000000-0x30000000 (4 -> 0.75 MB, spu_coherency.c,
    spu_coh_bitmap.h).
  - stacks: the SPU job threads, the JOBLIST workers and the chain walkers 1 MB each on the console (2 before); the
    test host measures them 334-366 KB deep (run 135: nine threads; spu_workload.c's slots, now 24).
  About 50 MB in all, against the 1 MB the second boot had left at the title and the ~10 MB more the guest takes
  from there to its plateau.
  New console lines every 10 s: `[mem] title MB: free, image, stacks, virtual, physical, heap, pool, page tables, file
  cache` (MmQueryStatistics), and `[mem] big block i: KB at p (KB so far), from LR...` for each newlib block of
  256 KB+ (the first 64, then each 4 MB+; console/platform/rehost_xsdk.c wraps __xsdk_heap_map). The second boot's
  heap held 8.6 MB plus 24.7 MB in 20 big blocks the test host doesn't have (it has no renderer): vulkan4xenon's
  cached device memory is memalign'd, so its buffers come from there. Test host: `[resident]` every 10 s (MB in
  4 KB pages / in 64 KB chunks, all-zero chunks; RH_RESIDENCY=0 off) and `[mem] heap` (mallinfo2).
- Staged: E:\Apps\journey360\default.xex, SHA-256 2CB17776..., 32,481,280 bytes; the .prxb files and rehost.bin
  are unchanged (no need to run 360convert again). If memory runs short again, the `[mem]` lines say whose it is.
  Still to try then: the backend's 6 MB draw queue (rsx_be_thread.c Q_BYTES), textures one more mip level smaller
  (pssg_fit at 512 would save 8 MB more; a second level off the 1024+ ones ~21 MB, at a visible cost).
- **Third console boot** (2CB17776): the logos, then a hard freeze at the title (held the power button after a
  minute or two). default.log: free memory 335 MB (1 s) -> 231 (10 s) -> 122 (30 s) -> 40 (40 s: image 53, stacks
  25, virtual 293, physical 66) -> 37 (41 s, the title's first frames); the file ends there, its last ~4 s lost at
  the power-off. f360_watch.txt, rewritten in place, survived: records to #212 at 45.4 s (flip 659), every hardware
  thread's pulse advancing, the mixer running, GPU fences landing, then nothing: the whole console stopped. The
  guest was at its plateau by then (test host: 283 MB from flip ~650; run 136's F360_MEMMAP: RSX local 132 MB with
  data, 0xC0000000 +8..+136 MB); what the title adds is GPU memory: its 16 render surfaces (~19 MB: two 1280x720
  RGBA8, a 1280x720 FP16 of 7 MB, the bloom chain; replay rp29) and its textures (~23 MB of images, rp8).
  Cuphead360's island freeze stopped 26 ms into a contiguous GPU allocation at 30 MB free: most likely the same here,
  not proven (nothing logged GPU allocations). Changes:
  - about 15 MB back, nothing visible: `F360_BOOT_CARD` off (f360_defaults.h; forever360's colour-bar check, whose
    upload and read-back left two 4 MB staging buffers for the run; its magenta bar was the pink flash at boot); the
    backend's frame read-back buffer made only where frames are read back (3.6 MB; the console reads none,
    `no_readback`); unbatched texture uploads staged in bands of 1 MB (vk_eng_upload_region, `J360_UPLOAD_BAND_KB`
    for tests); the backend thread's draw queue 3 MB on the console (rsx_be_thread.c Q_BYTES, 6 before).
  - GPU memory watched (console/platform/rehost_xsdk.c wraps xsdk_gpu_alloc and xsdk_gpu_free, CMakeLists.txt):
    `[mem] gpu block i: KB at p in ms (KB live), from LR...` for each block of 256 KB or more (the first 96, then
    each of 4 MB+ or 20 ms+); f360_watch.txt's new line `gpu memory: making N KB (for ms), KB live, refused` (a freeze
    inside an allocation shows as making); and a floor: a block that would leave under `J360_GPU_FLOOR_MB` (24) free,
    under half that for blocks below 1 MB, is refused (`[mem] gpu block of N KB refused at M MB free`), so vulkan4xenon
    answers out of device memory, and the draw engine releases idle textures and tries again or draws without.
  - the log's last 16 KB in f360_tail.txt, rewritten in place at each watch record with new lines (xsdk patch 0011,
    `xsdk_log_ring_tail`): a power-off keeps it (f360_tail.prev.txt: the run before).
  - checked: replay rp30 (cap129, `VK_DRAW_BATCH=0 J360_UPLOAD_BAND_KB=16`: every upload in 16 KB bands) draws
    its ten frames (720 to 1040, every 40, and the last) pixel for pixel as rp29 did (uploads whole).
- Staged: E:\Apps\journey360\default.xex, SHA-256 9A66F3C6..., 32,489,472 bytes; the .prxb files and rehost.bin
  are unchanged (no need to run 360convert again). After the next boot: default.log, f360_tail.txt and
  f360_watch.txt. Still to try if the title is short of memory again: textures one more mip level smaller (~21 MB of
  guest memory and their images, visible), the SPU job threads' stacks (1 MB each, measured 366 KB deep), the vertex
  rings (8 MB a slot, three slots), glslang and SPIRV-Tools out of the image (6 MB of code; the console still
  compiles shaders its pack lacks).
- **Fourth console boot** (9A66F3C6): black after the last logo, the guide still answering; quitting from the guide
  froze the console. The loading screen is black: the game flipped black frames (3 draws each) to flip 661 at 40 s
  as it loaded the title (free memory 133 MB at 29 s -> 42 MB at 42 s), then at 42 s an SPU program printed (an
  event on queue 1, source 0xFFFFFFFF53505501, LS 0x1F0B0) and the game's own `spu_printf_handler` thread faulted:
  `[fault] code C0000005 at 84F53FB8 (guest 00333FB8) ... read of 00000001`, strchr called from guest 0x2A8E08. The
  handler splits the text at newlines and loops while `p + 1 - buf < len` as signed 32-bit numbers; with no newline
  left p is NULL, and 1 - buf ends the loop only where stacks lie above 0x80000000 (the PS3's and the test host's
  0xD0000000; the console's are at 0x1D800000). The fault handler's XamLoaderTerminateTitle then left the title
  half-ended (black, the guide working; quitting froze it). The third boot's hard freeze was almost certainly the
  same: the watch stopped at 45.4 s (flip 659), the same point, and its log lost the `[fault]` lines with its tail.
  GPU memory was fine this time: 23 blocks of 256 KB+ (`[mem] gpu block`), each made in 2 ms or less, 46 MB live,
  none refused.
  - rehost.c `rh_layout_patches` (always applied, `J360_LAYOUT_PATCHES=0` for none): 0x2A8E40 `cmpwi r21,0` ->
    `cmpwi r20,0`, so the loop ends on NULL as on a PS3, whatever the stack's address.
  - the test host now puts guest stacks where the console does (vm.h: VM_STACK_BASE 0x1D800000, 32 MB, 4 MB of it
    for callbacks; sys_memory.c: user memory ends there), so code like this fails on the test host first. Run 137
    (`J360_LAYOUT_PATCHES=0`) stopped right after `SPU Thread(0x0)` as the console did; run 138 (patched) went on
    past it (69 prints, no fault) through the title to flip 691 at 300 s. Still different on the console: RSX local memory at 0x20000000
    (0xC0000000 on the PS3 and the test host), reached through cellGcm's localAddress.
  - open: why XamLoaderTerminateTitle from the fault handler didn't reach the dashboard here (HARDWARE.md's probe did
    in 2 s with the GPU and display open; xsdk's own _exit closes present, display and GPU first).
- Staged: E:\Apps\journey360\default.xex, SHA-256 39BE473B..., 32,489,472 bytes; the .prxb files and rehost.bin
  are unchanged (no need to run 360convert again). After the next boot: default.log, f360_tail.txt and
  f360_watch.txt. The title loads behind a black screen for about 20 s after the logos (flips go on).
- **Fifth console boot** (39BE473B): crashed to the dashboard after the logos. The SPU print went through this time
  (`SPU Thread(0x0)`, then `[SPU] write_spu_mb: thread 0x0 not found`), and right after it, at ~42 s, the main
  thread hit `[fault] code C000001D at 85381564 (guest 00F7E564) ... parameter 12A559E8`: an illegal instruction, the
  parameter being its word, `vmsumshm v21,v5,v11,v7` in HotLoadUAGold (0x00F50000 + 0x2E564). The Xenon's VMX lacks
  AltiVec's integer multiplies and sums; build_console.sh's xenon_vmx_check scans only f360, and qemu runs them as a
  Cell does, so the game's own 60 went unnoticed: 29 vmulouh, 25 vmsumuhm (mostly in pairs, AltiVec's 32-bit
  multiply), 4 vmsumshm, a vsum4ubs (EBOOT 0x2CDC70) and a vmladduhm (elfUAGold 0x00F0EFE8). No other Xenon gap in
  the game's code (no mfvscr/mtvscr, no unusual SPRs; `attn` words are data). This time the fault handler's
  XamLoaderTerminateTitle reached the dashboard.
  - rehost.c `rh_patch_xenon_vmx` (both hosts; `J360_VMX_EMULATE=0` for none): each site becomes `b tramp`; the
    trampoline drops to sp - 512 (below the red zone), saves r10-r12, stores the operand vectors, works the elements
    out with lhz/lha/lbz, mullw and adds (vsum4ubs saturates in 64 bits; VSCR[SAT] untouched), stores the result,
    lvx's it into vD, restores and returns. CR/XER/LR/CTR untouched. Log: `[rehost] Xenon VMX: 60 ... emulated`.
  - `J360_VMX_SELFTEST=1` (test host): every kind on 8 register choices (vD apart from and equal to each source),
    2000 random/edge vectors each, trampoline first then the native instruction: 80,000 runs, 0 differ (run 140).
  - `J360_VMX_COUNT=1`: `[vmx]` lines of per-site runs (heartbeat on the console, every ~10 s on the test host).
    Run 141 (title, 420 s, flip 762, no fault, 130 SPU prints): ~290 vsum4ubs and ~54 per HotLoadUAGold site a
    flip, the six EBOOT 0x1879xx sites 257 in all: ~0.1 ms a frame at most on the console. Not worth more.
- Staged: E:\Apps\journey360\default.xex, SHA-256 BADF4002..., 32,493,568 bytes; the .prxb files and rehost.bin
  are unchanged (no need to run 360convert again). After the next boot: default.log, f360_tail.txt and
  f360_watch.txt.
- **Sixth console boot** (BADF4002): stuck on a black screen after the logos; the Guide still opened, and the console
  froze on the way back to the dashboard. The VMX trampolines held (no fault). Out of memory at the title's first
  frame: `[mem] title MB` free 0 (image 53, stacks 29, virtual 322 = the guest's ~301 and newlib's ~21, physical 73),
  32 graphics blocks refused (58.9 MB asked: textures, the half-float targets' copies 6.6 MB each, depth 3.4 MB), and 12
  `not supported: blending into float colour attachments` (Xenos can't blend into 16_16_16_16_FLOAT, so vulkan4xenon
  refuses every pipeline that would). A texture whose image could not be made was never tried again.
  The PC replay (cap129, Xenos mode, batched) put the title's graphics images at ~84 MB with PC-sized depth.
  Journey keeps every texture twice: the level's 65 MB of texture data in RSX local memory (of 197 MB of level data,
  from pssg_sizes over the 137 files open at the title) and each uploaded image.
  - **Texture pages given back** (rsx_draw_engine.c `eng_tex_release`, platform `f360_wt_release`/`f360_wt_recommit`;
    `J360_TEX_RELEASE=0` off): once a texture of 64 KB or more in RSX local memory is uploaded and its pages are
    protected (write tracking by inaccessible pages, the console's mode since hw47), the pages wholly inside it are
    decommitted and marked gone. Still "protected" to the tracker, so the texture stays clean and is never read again
    while nothing writes there. Any access to a gone page faults as a protected one does: a zero page is committed in
    its place and the access counts as a write, so a level loading new data there is seen as before. A texture that
    still holds the only copy of its bytes (released, its pages clean) is never aged out or evicted
    (`eng_tex_pinned`); once written or decommitted it goes as any other. A new texture over gone bytes takes the same
    texture's image when its key matches, else reads them again (zero where not rewritten), logged. Report line:
    `[rsx engine] flips N: textures given back ... (MB of guest pages); pages touched again ..., textures read again,
    keys sharing one`, with the first 16 such events logged as they happen (and the first 4 textures given back).
    A second thread faulting on a page whose first fault is still committing it waits for that (rsx_wt_fault).
    The console checks it once at boot, on a page of its own (rehost_xsdk.c `wt_release_test`: a decommitted page
    read, then written, one fault each, back as zeros): `[wt] self-test, texture pages given back: passed|FAILED`;
    failing leaves the release off.
    Test host: `J360_WT_TEST=1` (rehost_linux64.c: mprotect tracking over 0x20000000-0x2DA00000, released pages zeroed
    as the console's decommit leaves them; vm.h vm_commit unprotects first as on the PC) with `RSX_REPLAY_CAPTURE`
    (the engine on the capture backend, which now reports every `J360_CAPTURE_REPORT` flips, default 100).
    Run 143 (that, to flip 611) had tracking up and nothing given back before the title's textures loaded, and was
    stopped there: the release has not run on any host yet, so the console's `textures given back` and `touched
    again` lines are its first test. `J360_TEX_RELEASE=0` in j360_env.txt turns it off.
  - **Half-float targets at 32 bits** (rsx_vulkan_backend.c; `J360_FP16_TARGETS=16` keeps half floats on the console,
    `=8` narrows on the PC replay). The 1280x720 target and its copies (`J360_FP16_NARROW_MINW`, default 1280) are
    RGBA8 holding rgb / S (`J360_FP16_SCALE`, default 4): a draw into one writes its colour scaled down when its blend
    keeps that exact (`vk_hdr_scale_out`: the multiplying forms DST_COLOR / ZERO,SRC_COLOR take it as it is), a draw
    sampling one or its copy goes through a twin pipeline whose program multiplies those units' samples by S
    (`vk_hdr_pipe`, up to six twins a pipeline, keyed by the units and by the target being narrowed or not), clears
    are scaled down and readbacks up (to the halves the engine expects). `J360_HDR_LOG=1` lists those pipelines;
    `J360_SIM_XENOS_FLOAT_BLEND=1` refuses blends into half floats on the PC replay as vulkan4xenon does.
    PC replay against fp16 (cap129, Xenos mode, batched, blends into half floats refused as on the console), mean
    difference at flips 720 (title) / 920 / 1000 (intro): fp16 as the console had it 3.5 / 4.1 / 8.3 (the title's
    rays, clouds and sun missing); 1280-only at S=4 1.5 / 5.7 / 10.8 (the title whole; the intro's glitter a little
    whiter, clipped past 4); a plain clamp (S=1) left a green cast and pale sand; every half-float target narrowed
    left stepped blocks in the far dunes (the 640x360 to 20x11 chain holds more than colour), and there S=2 and
    S=8 did no better than 4 (1280-only at 8 and 16 not compared: those runs were stopped). Trap found on the way: a pipeline must keep its source for a twin whatever it draws into (the
    tone map into the RGBA8 display buffer samples the narrowed target), or the frame comes out up to 4x darker.
    The console shader pack (make_console_shaders.sh) now replays with `J360_FP16_TARGETS=8`, so its programs are
    the narrowed ones.
  - **Smaller:** the feedback copy of a target released before its next one is taken, so the pool reuses its image
    (one copy a surface, not two); 2 swapchain images on the console (`J360_SWAP_IMAGES`); the uniform ring 0.25 MB a
    slot (`F360_VK_RINGS` takes fractions now; the title's batches use at most 72 KB, while vertices 4091 of 4096 KB
    and staging 2037 of 2048 KB stay); stacks: SPU job threads, SPURS job workers and walkers 640 KB (1.9 times the
    deepest measured, 336-366 KB), the renderer 512 KB (46 KB used); a texture whose image could not be made is tried
    again 8 frames on.
  - **Console lines added:** `[mem] thread N: stack X KB ... from lr ...` for every thread made (the creators' return
    addresses), `[mem] guest committed MB: eboot ... rsx ...` with the title line, `[mem] gpu images` by kind every
    `J360_GPU_MEM_EVERY` flips (600) and at the first refused block, `J360_GPU_MEM_LIST=1` each image of 1 MB or more.
  - **j360_env.txt** beside default.xex (rehost_main.c `j360_env_file`): `NAME=value` lines set before the built-in
    defaults, logged as `[rehost] j360_env.txt: ...`. Switches for a console run without a rebuild.
- Staged: E:\Apps\journey360\default.xex, SHA-256 D5681224..., 32,935,936 bytes (image to 0x855C0000, .jit 9 MB); the
  .prxb files and rehost.bin are unchanged (no need to run 360convert again). After the next boot: default.log,
  f360_tail.txt and f360_watch.txt; look for `[wt] self-test, texture pages given back`, `[mem] thread`, `[mem] guest
  committed MB`, `[mem] gpu images`, `[rsx engine] ... textures given back` and any `not supported` line.
- For the console: frame rate in the intro and walking, `[jobprof]` every 10 s and `[spu-interp]` every 60 s (it
  should stay near zero). Test-host shares of job time at the title: image 38 SandTextureBlit ~24%, image 5 cloth
  ~11%, image 8 ~9%, image 30 ~7%: the candidates for native rewrites once the console's own times are in.

## Round 7 (2026-12-17): past the title

The title animated but ignored START. Three faults lay between it and the intro; each would have stopped the
console the same way.

- **No pad assignment** (deps/ps3recomp libs/input/cellPad.c, patch 0011). Journey's pad layer (EBOOT 0x2c3dc8,
  per frame from 0x2c4f78) sets a pad up (type 0, cellPadSetPortSetting) only when cellPadGetInfo2 reports the port
  CONNECTED | ASSIGN_CHANGES. ps3recomp took what was connected at cellPadInit as the baseline and never flagged it,
  so the pad's type stayed -1 and every GetData was dropped (gdb, work/gdb_pad.cmd: 141 reads with data, type -1,
  no mapped flags). Now a port connected at init reads CONNECTED | ASSIGN_CHANGES once, as libpad assigns a title its
  pads (`PAD_INIT_UNFLAGGED=1`: the old rule). libs/input/tests/test_pad_hotplug.c updated; the five pad tests pass
  (they need a `ps3_ms_now` stub to link, which predates this round).
- **The modules' variable imports were never linked.** With input, START faulted at once: elfUAGold printed "Cancel
  SFX" through std::cout, whose address was `lis r3,0; addic r3,r3,0x24`, the linker's placeholder (import index 9
  times 4). lift_prx.py applies a module's own relocations only; the firmware loader also points each variable import
  at the library's object. elfUAGold imports 10 (123 references), HotLoadUAGold 9 (125): sys_libc's _Ctype, _Tolotab,
  _Touptab, __ctype_ptr and sys_libstdcxx's std::cout, std::cerr, std::_Fpz, std::_BADOFF, std::locale::id::_Id_cnt,
  std::ctype<char>::id (names from their NIDs). tools/rehost_scan.py writes the references into the .prxb (now
  J360PX02: 360convert must be run again; an older .prxb loads with a warning), console/rehost/rehost.c patches them
  into the image before its guest and pool copies (types 1, 4, 5, 6, 57), and console/rehost/j360_hle.c holds the
  objects: Dinkumware's C-locale class and case tables, cout and cerr as streams with badbit set and no buffer (an
  insert fails before it reaches a buffer or the locale: the modules' debug prints, which the PS3 sends to its TTY,
  go nowhere), _BADOFF -1, the rest zero. ios_base::clear now stores the state. An unknown variable is logged and
  reads zeros.
- **The intro smeared edge to edge**, two faults in one pass. After START the game streams
  Graveyard-Intro-AmbientQuad.xvag and music 0m1.xvag and fades from white into the glittering dunes; every row of
  those frames came out one colour (the title hid both faults: its camera barely moves). Pass dumps of the replay
  (`RSX_ENGINE_PASS_DUMP_FRAME=<n>`, new: from a frame instead of a wall-clock delay) traced it to the motion-blur
  pass (pipe 67): it blurs the half-size scene along vectors it reads through `.xw` from 0x09570000, 640x360
  Y16_X16_FLOAT, which SPU image 117 (Edge Post) writes (`F360_WATCH_EA=C9570000:E1000`) from the half-size depth
  Journey copies into main memory 0x0CF94F00.
  1. Since round 6 that copy stays on the GPU (J360_GPU_COPIES), so main memory kept zeros: depth 0, the near plane,
     made every vector of a moving camera +-inf (0x7C00/0xFC00 halves). Now the engine fills that main memory with
     far-plane words (0xFFFFFF00) when the copy is first kept, and again if anything wrote over it
     (`J360_DEPTH_COPY_FAR=0`: off). The vectors are finite (around 1e-6 in the intro's first second). A camera's
     turn blurs as on the PS3; the part of a move's blur that depends on depth is left out (a real readback would
     cost ~44 ms a frame on the console at round 6's rates).
  2. rsx_texture_layout.c's crossbar presented Y16_X16 and HILO8 as R,G,R,G but not Y16_X16_FLOAT, which RPCS3
     groups with them: `.w` read the host texture's empty alpha, 1.0, so every pixel blurred a whole screen
     sideways whatever the vectors held. Y16_X16_FLOAT now takes the same crossbar (both renderer paths; vulkan4xenon
     applies view swizzles in the fetch constant). Replay of run 114, frames 840-880: the fade from white into sunlit,
     glittering sand below a dune ridge.
- Shaders: the intro adds 6 programs; all 79 compile for the console (check_shaders.py, optimiser on) and the pack
  and bundle now hold the 79 (work/shaders/console from a capture to flip 1224).
- Test host runs: run 111 (pad and variable fixes): START at flip 770 opened MenuSpotlight.xvag, then the intro's
  streams; 1224 flips in 3150 s with no fault. run 114 (with the far-plane fill, START at flip 740):
  3000 s, 1073 flips, no fault or assertion. Its replay with the crossbar fix: the title (flip 735) is the dune with
  its grave markers, the sun, the sky's streaks and "START  New Journey" (before the fix the title's motion-blur
  pass had smeared it into soft horizontal bands, taken in round 6 for its blurred backdrop); the intro fades into
  sparkling sand (960) and sweeps low over the dune surface with glints and soft shadows (1040). The staged build
  (E:\Apps\journey360: default.xex SHA-256 2E215FF4..., the J360PX02 .prxb files) has all of this round.
- Still for the console: frame rate and free memory (beat logs), the intro's end and walking (the test host draws a
  frame in ~5 s: the intro alone is thousands of frames), and how the stick and the camera feel.

## Round 6 (2026-12-17): the console renderer checked off the console

Journey has no PC build, so nothing had run its RSX stream through ps3recomp's renderer before the console would.
This round records it on the test host and replays it on the PC through the Vulkan backend in its Xenos mode (the
console's path: rsx_hlsl_xenos's rewrites, vulkan4xenon's shader compiler xost), on Mesa's lavapipe.

- Capture: `RSX_REPLAY_CAPTURE=<file>` on the linux64 host runs the draw engine on a backend that draws nothing
  (console/platform/capture_linux64.c) and presents each flip (rehost_main.c frame_clock). Run 102: 768 flips, boot
  to the title (6.9 M methods). Readbacks there return zeros (no GPU), so a capture holds no rendered pixel the
  game reads back.
- Replay: tools/rsx_replay_vk.c (headless, built by tools/xsdk/build_replay_vk.sh with glslang + SPIRV-Tools for the
  x86-64 host from tools/xsdk/build_glslang_host.sh). `J360_REPLAY_SURFACES=<off>:<pitch>:<w>:<h>,...` also writes
  those render targets at each kept present, `J360_REPLAY_STOP=<n>`, `J360_REPLAY_READLOG=1|2`,
  `J360_REPLAY_REDCLEAR=<n>` (a readback check). Frames of run 102 in Xenos mode: the Santa Monica and thatgamecompany
  logos, the title HUD ("START  New Journey") and the HDR desert scene with its sand sparkle and light shafts.
- Fixed in ps3recomp (patch 0011):
  - rsx_be_thread.c: the backend thread's vertex program buffer was 8192 bytes; the whole non-gathered block is
    8224, so the position scale/offset at its end were cut off and every draw of the PC (non-Xenos) path collapsed.
    The console's Xenos path gathers its constants and was not affected.
  - rsx_hlsl_xenos.c, three rewrites xost needs (all 73 programs compile now with the optimiser on, as on the
    console; tools/xsdk/check_shaders.py --optimize; 4 pixel programs past 64 registers need that optimiser):
    1. Relative constant reads `vp_c[(B + a0.c) & 511]`: the gather keeps the window [lowest B, highest B + 64)
       contiguous in vp_k and reads `vp_k[a0.c + slot]` (4 vertex programs: skinning).
    2. The vertex decompiler's `_pc` state machine (an int select xost refuses): rebuilt as structured flow, a block
       looping on itself as do/while, a skip over such a block as while, other forward skips as if (2 programs).
    3. gl_FragCoord.zw (`_rsx_inv_w`): the vertex program passes w in TEXCOORD10 and the pixel program reads
       1 / w from it (22 programs). glslang numbers interpolators by declaration order and Xenos links by semantic,
       so the pixel input declares placeholder TEXCOORD8/9 before it (without them the PS's TEXCOORD10 met the VS's
       TEXCOORD8: shafts, sun and sparkle gone). Every render target at frame 760 matches the unrewritten PC path.
  - rsx_draw_engine.c: a transfer reading a zeta through guest memory (with `J360_GPU_COPIES=0`; below for the
    default). The engine looked up colour surfaces only, so such a copy kept guest memory's zeros. Now the depth is
    converted on the GPU (depth_as_color, as a texture read of the zeta is, since the console's depth reads back only
    as D32) and stored as the guest's Z24S8 words; logged with `RSX_ENGINE_COHERENCE_LOG`. The replay's words match
    a D32 readback of the same rows.
  - rsx_vulkan_backend.c: depth_as_color's encode clamps to 0xFFFFFF (at depth 1.0 the float sum rounded to 2^24 and
    the far plane came out 0xFF0000). RSX_VK_HEADLESS builds without SDL.
  - `J360_TEX_REPORT=<frames>`: the texture cache's size (images and MB) every that many frames.
- Console shaders: tools/xsdk/make_console_shaders.sh replays a capture, checks every program against xost and
  writes work/shaders/console (f360_shader_pack.c: 73 programs' SPIR-V; f360_bundle.c: their Xenos containers),
  which build_console.sh links. The console then compiles nothing for what the capture saw (boot, logos, title).
- Cloth and sand floats: the seven images that needed the exact SPU float forms (rounds 3 and 4) now build with the
  approximate forms clamped to +-FLT_MAX (console/rehost/j360_spu_saturate.h, force-included,
  `J360_SPU_SATURATE_JOBS`), as the SPU saturates: x/0 gives the largest float instead of inf and then NaN.
  Image 0x58D280: 89k instructions (exact: 191k, plain approximate: 86k). work/vmx/j360_sat_test.c under qemu: the
  divide idiom finite everywhere, within 2 ulp of the exact forms, +-FLT_MAX where the SPU gives its extended-range
  maximum (0x7FFFFFFF, a NaN on the host). Run 103 (360 s, fitted data, `F360_NAN_PUTS=1`): 692 flips, the cloth
  and sand images dispatched about twice as often as in run 101, no "Invalid sound volume nan", no SandTex
  assertion, NaN PUTs only from image 117 (post-processing of RSX surfaces, which nothing renders on the test host).
  The XEX is 1.1 MB smaller (30.4 MB).
- **Readbacks kept off the console's CPU** (`J360_GPU_COPIES`, on in f360_defaults.h). From the title on Journey
  copies, with NV3089 every frame, its tonemapped scene (0x09DA0000) into main memory 0x0D075F00 for Edge MLAA (an
  SPU job, PM image 117, writing 0x0D435F00, which the last pass samples) and its depth (zeta 0x08B00000) at half
  size into 0x0CF94F00, which the pass building the quarter-size depth samples (capture: both from present 620,
  once a frame; 0x0D075F00 is never sampled by the GPU). Through guest memory each is a readback, and on the
  console vulkan4xenon reads a target out of write-combined memory with 32-bit loads (xsdk `get_words`; xsdk
  docs/HARDWARE.md: 21 MB/s, 80 with vec_ld), whole rows for each of a copy's two transfers: ~7 MB, by those rates
  ~0.35 s a frame for each copy. Now cellGcmSys.c's NV3089 asks the engine first (`rsx_draw_engine_gpu_copy`): a copy of a
  drawn colour surface or Z24S8 depth into main memory is recorded and neither read back nor copied. A texture
  bound at the destination is the depth converted on the GPU (depth_as_color, full size; the texture's normalised
  coordinates take it at half) or the surface, and a texture with the surface's size and the copy's pitch elsewhere
  in main memory (Edge MLAA's output) is the surface: the frame without MLAA's edge smoothing. Records last 4
  frames; hw62's kept decodes skip such textures. The capture still records the pair (GREAD + GWROTE), which the
  replay pairs again. Replay, frame 760: the title scene behind "New Journey" (it was black: the capture's MLAA
  input is zeros), the glow target 0x098D8000 drawn from the kept depth. The SPU job still runs, on stale input.
- Memory at the title (replay, `J360_TEX_REPORT=60`): 118 textures with images, 23 MB. Estimate: forever360's console
  had 363 MB free after the renderer started with an 8.5 MB XEX, so ~341 MB with ours; less round 5's 270 MB of
  guest data and these 23 MB leaves ~48 MB, above the draw engine's low-memory rule (44 MB). The beat logs will say.
- Run 104 (240 s, fitted data, this round's code): 663 flips (run 101: 645), no NaN, no assertion, no fault.
  The candidate console build (this state) is staged in E:\Apps\journey360 (default.xex, SHA-256 CBE133D4...).
- Still for the console: frame rate (the test host doesn't show it: ~0.2 frames a second at the title under qemu),
  free memory from the beat logs, how the title looks on V4X, and gameplay past "New Journey".

## Round 5 (2026-12-17): textures fitted to the 360's memory

Journey loads every wad at boot (all 101 files in Data/Wads; run 100's file log) and keeps their textures in RSX
local memory. `F360_MEMMAP=1` (rehost_main.c, at the time limit: main memory and RSX local memory by 8 MB, the
64 KB pages with data) at the title, run 100: 146 MB of main memory and 196 MB of RSX local memory with data, about
342 MB of guest data. forever360's console (hw67) had 363 MB free after the renderer started, with an 8.5 MB XEX
(ours: 29.7 MB), and its texture images (vulkan4xenon's copy of each texture, beside the game's) took what was left
down to 21-30 MB free. Journey's data as shipped would not fit.

- 360convert has a new step 2, `tools/convert360/pssg_fit.py`: every DXT1/3/5 texture whose larger side is at least
  1024 loses its top mip level (width, height, mip count, the data block's size and every enclosing node's size
  follow; the gzip header is kept). Menu, title, HUD, font and subtitle art, the nametags, symbols and logos, and the
  Paintings wads (the story murals, AncestorPainting) keep their full size. 93 textures in 27 files: 57 MB less in
  the wads, 4 MB in the particle atlas and 2 MB in each level's DuneColorShadow. Each changed file passes a
  structure check (the same node count, the sizes consistent).
- Run 101 (240 s on the fitted data, `J360_GAME_ROOT=` in run_rehost.sh picks another game root): loads as before,
  645 flips (run 100: 642), and RSX local memory with data 196 -> 133 MB, main memory 146 -> 137 MB (270 MB of
  guest data in all).
- The staged E:\Apps\journey360 has the fitted files (the packaged 360convert run on the .pkg; only those 27 files
  differ from round 4's stage); default.xex is round 4's.
- Still to see on the console: the free memory the beat logs. The draw engine's low-memory rule (forever360 hw44/45)
  releases idle textures below 44 MB free. If Journey still runs short, the next steps are textures with a larger
  side of 512 (about 9 MB more) and the game's 74 MB heap block at 0x11000000 (fully written at the title).

## Round 4 (2026-12-17): the SandTex job's assertion

Round 3's open item: job binary 0x5D3100 (image 38, the "SandTex" chain `0x1595B180`) stopped on `heqi` at 0x1D54.
It was not that job's fault (runs 92-97):

- At the stop its pointer table on the stack (`SP+0x2A4A0`: LS pointers to its three input records, built by its
  main at 0x1F74 from the job's DMA list) held 0x7FC00000. `SPURS_JOB_ASSERT_LS=38` (the store at the job's start
  and at the stop) showed what wrote it: passes 1 and 2 GET a halfword index list into an 8 KB buffer (0x33D00,
  4096 entries) right below that table, sized 2 * a count read from a 32-byte table in main memory. The count was
  0x1040 (4160): 8320 bytes, 128 over, onto the table. The two 16 KB float arrays the same pass GETs (from the
  record's `+4`/`+8` EAs, 0x1592C000/0x15930000: particle positions) were NaN in all 4096 entries.
- `F360_WATCH_EA=1592C000:4000`: those arrays are written by images 44 (binary 0x5E2E00) and 41 (0x5DCA00, in the
  SandTex chain), both PUTting NaN. Image 44 starts with the SPU divide idiom on a parameter word (`+0x10`) that can
  be 0: `frest`, `fi`, `q = n * e`, `r = n - q * d` (fnms), `q += r * e`. A real SPU saturates (x/0 is its largest
  value; it never makes Inf or NaN). The approximate float forms (SPU_VMX_APPROX_FLOAT: host IEEE floats) give
  q = Inf and r = Inf * 0 = NaN, which the job adds to every particle; NaN then fails every range check, so the
  particles never respawn, all land in the last cell, and the SandTex job's list for that cell overflows.
- build_console.sh now builds images 41 and 44 with the exact float forms too (`J360_SAND_JOBS`, part of the default
  `J360_SPU_EXACT_JOBS`). Run 95 (150 s): finite positions every cycle, no assertion (run 93: 16 by 110 s).
  Run 97 (600 s): 730 flips (run 90: 671), no job assertion, no halted SPU, no bad FIFO word, no cloth NaN. The
  candidate console build (this state) is staged in E:\Apps\journey360.
  Run 98 (900 s, `PAD_CLOCK=flips`, START/CROSS presses at flips 640-770, `PAD_STICK` forward from 780): 799 flips,
  nothing new. Past the load the host draws about 0.2 frames a second and stays on the title (music 1mD1, desert
  ambience); gameplay is for the console test.

Diagnostics added: `SPURS_JOB_ASSERT_DUMP=<n>` (registers, ioBuffer and, with `SPURS_JOB_ASSERT_SPREL=<off>:<len>`,
the store at SP + off, for the first n jobs that stop on their assertion), `SPURS_JOB_ASSERT_LS=<image>` (that image's
store at its start and at the stop, `ls_assert_<n>_{start,end}.bin` in the run folder), `F360_NAN_PUTS=1` (each image's
PUTs carrying the host's default NaN 0x7FC00000/0xFFC00000). On the test host only the post-processing PM (image 117)
still shows some; it passes on data from RSX surfaces, which nothing renders there.

## Round 3 (2026-12-17): past ~630 frames

Round 2's stop at ~630 flips was several separate holds, fixed in turn (runs 55-90):

1. **Cloth job 0x594280 looped 3.7 billion times.** The frame waits in `0x2C1C8` (counter `obj+0x46FE00`) on the
   Cloth system `0x1083F700` (chain `0x10CAF300`); its JOBLIST job `0x10C95D00` (image 6) read a loop count at
   cacheBuffer[0]+0x140, just past that 0x140-byte cache buffer, and found `0xDEADBEEF`. Journey's job descriptors
   carry jobType 0x02 (CELL_SPURS_JOB_TYPE_MEMORY_CHECK); the job's crt then paints a guard word after every buffer
   (`0x2930`) and checks it later. spurs_job.c clears that bit in the job's copy of its descriptor
   (`SPURS_JOB_MEMCHECK=1` keeps it), and fills cache buffers by whole 128-byte lines from main memory
   (`SPURS_JOB_CACHE_LINES=0`: exact size), so the word after the buffer is main memory's (0: the loop is skipped).
2. **Cloth job 0x587C00 hit a STOP.** All 49 Journey jobs use the "JOBCRT Ver13" crt, for which ps3recomp overlaid
   the SPURS kernel's view on LS 0x170/0x1C0/0x210 (for Twisted Metal's crt, which reads them with lqa). 0x587C00
   keeps a PC-relative jump table at 0x1FC-0x213; the cleared 0x210 sent case 5 to the `stop 0x98C` at 0x1FC. Now a
   16-byte block is overlaid only if the binary itself addresses it with lqa/stqa (scanned once per binary,
   `SPURS_JOB_KAREA=all` for the old way, `SPURS_JOB_KAREA_LOG=1` lists them): in Journey only 0x581C80 (0x170,
   0x1C0; it also reads 0x1E0, not overlaid).
3. **The FIFO lost commands at the ring wrap.** Main waited at `0x2D5848` (in `0x2D573C`, a fence object: `+0x18`
   fence value whose low 2 bits pick a counter in the table at `0xEAE674`, `+0x1C` in-flight flag) for a label that
   never moved. Journey ends command blocks in self-JUMP parks that SPU jobs patch after the frame's guard notify.
   At the ring wrap `cellGcm_fifo_recycle` waited for the walker to take the jump back, gave up after 2 s without
   progress, and the title wrote over the tail the walker had not read: later "FIFO CALL/JUMP to unmapped IO"
   near the ring start, a resync, and the fence was gone. Fixes in cellGcmSys.c: a walker held at a park, an
   acquire or a report hold (`s_walker_held`) counts as waiting, not stalled; at the wrap a walker parked in the
   tail lets the title go on (libgcm's callback only keeps the RSX out of the region it writes next), and
   `GCM_FIFO_SEGMENT`'s page change waits on a held walker too.

4. **The scarf's cloth went NaN.** `SOUND ERROR: Invalid sound volume nan for Cape-End_L` (Cape-Middle_L,
   Cape-Middle-Remote_L) every frame once the Cloth chain ran (runs 68-76). With the Cloth chain's five images
   (binaries 0x581C80, 0x587C00, 0x58A300, 0x58D280, 0x594280) built with the SPU's exact float forms there are none
   (runs 77-80): the approximate forms (IEEE, no SPU saturation) make Inf/NaN there. build_console.sh builds them
   exact by default (`J360_SPU_EXACT_JOBS`, CMake: a list of image directories; set it empty for none).
5. **RSX reports were written into the command ring.** The words the walker kept tripping on near the ring start
   (records `{0x442, 0x1DE01D2E, 0xFFFF, 0}` at a 0x30 stride from io 0x2000; unchanged when re-read 200 ms later,
   no SPU PUT there) were ZCULL reports: Journey sets the report DMA to CELL_GCM_CONTEXT_DMA_REPORT_LOCATION_MAIN
   (0xBAD68000) and reports at offsets 0x2010, 0x2040, ... GET_REPORT took those as plain IO offsets, i.e. the
   command ring at io 0. The MAIN report area is IO 0x0E000000 + offset (libgcm, RPCS3), the 1 MB block Journey maps
   there (ea 0x18700000). cellGcmSys.c now adds that base for 0xBAD68000 (0xFEED0001 stays a plain IO offset).
6. **Post-processing was off.** "Spurs instance must be in rsx report memory for post processing." (3 every 10 s):
   at start (0x2E4A80) Journey checks its SPURS instance against `cellGcmGetReportDataAddressLocation(0, MAIN)`
   (index < 1M) so an RSX report can raise the instance's workload flag (spurs+0x60: a 16-byte report leaves 0 in
   the flag word, the SPURS HLE's poll then runs the receiver workload). The getter ignored the location and gave
   the local table's address. `cellGcmGetReportDataAddressLocation` / `cellGcmGetReportDataLocation` /
   `cellGcmGetTimeStampLocation` with CELL_GCM_LOCATION_MAIN now read IO 0x0E000000 + index * 16.
7. **The post-processing tasks were halted as runaway DMA.** With post-processing on, frames sometimes stopped
   (runs 81, 82, 88): the worker thread at `0x7A75C` waits in `0x481E5C` for `struct+0x2C` (struct `0x101DCA98`),
   which the last of the five tasks of taskset `0x101DCB00` (image 415108859, barrier `0x101DE400`) sets with a
   PUTLLC; the tasks had been stopped by "256 identical transfers to ea=0x00000000 -- halting the SPU". Their code
   issues an MFC barrier (cmd 0xC0, EA/LSA/size 0) after each chunk (`0x3FD0`); the repeat watchdog in spu_dma.h
   counted those as one transfer repeated (their data DMA goes the lean way and never broke the run), slept 1 ms
   per barrier past 256 and halted the task 30 s later. MFC barrier/eieio/sync are no longer counted.

Result (run 90, 600 s): 671 flips and still drawing (slowly: qemu runs the lifted SPU code too), no halted task,
no bad FIFO word, no NaN, no SPURS warning. The candidate console build (this state) is staged in E:\Apps\journey360.
Open: job binary 0x5D3100 (image 38, chain 0x1595B180) stops on its assertion (`heqi` at 0x1D54, r3 = 0x7FC00014)
from about a minute in, as in every run since round 2; the chain goes on (`[spurs-job] ... a job's assertion
(hw68)`). Exact SPU floats for it change nothing (run 91: 4 by 70 s, as run 90). Resolved in round 4 (above).

Other things seen in these runs:
- Job 0x581C80 prints through spu_printf (event port 1, reply by mailbox); `sys_spu_thread_write_spu_mb` finds no
  thread 0 and the text is not shown.

Diagnostics added: `J360_SAMPLE_WALKS=1` (SIGUSR2-samples each chain walk stuck 5 s or more, `[sample] tid`),
`F360_PROBE=2D573C` (fence waits: object, fence, flag, caller), `GCM_RECDBG=1` now also prints the walker's hold
kind and word at `get` during a recycle wait, `F360_WATCH_EA=<ea>:<len>` watches SPU PUTs into a range (the ring's
park patches are PM image 117 writing a NOP word over a self-JUMP), and a bad FIFO branch dumps the run-up and
re-reads the same words 200 ms later (`[FIFOLATER]`), `GCM_REPORT_LOG=1` lists each distinct GET_REPORT (type,
offset, DMA) once, and the PUT watch covers lean PUTs too (`F360_ATOM_WATCH` for PUTLLC). `GCM_FIFO_SEGMENT=0x8000` (libgcm's 32 KB pages) also
works; the default ring is used.

## Round 2 (2026-12-16): past the startup load

Run results are on the test host (`work/run/runNN/rehost.log`). It now reaches ~610-630 flips, then stops (below).

Fixed this round, in the order the runs hit them:
- **Guarded job chains blocked the main thread 20 s each.** Journey has 9 service-loop chains (ParticleRender,
  ParticleUpdate, Ribbons, FluidSim, SandTex, Cloth, VoxelUpdate, DuneBarn2, ModuleWorkload), each started once with
  a GUARD (op 7, ext 0x0F) that the PPU notifies every frame (cellSpursJobGuardNotify). `SPURS_JC_SYNC` walked them
  on the PPU and timed out at each guard. Now `SPURS_JC_ASYNC=1` (f360_defaults.h): each chain walks on its own
  thread, a guard waits on a condition variable until notified or the chain is shut down (cellSpurs.c `jg_wait`),
  and `jc_holds_sync_job` stops at a GUARD.
- **Credits.txt fopen failed** (fault at `0x321B34`): sys_fs resolved paths against `.`; `g_sys_fs_root` is now the
  game root (rehost_main.c).
- **Round 1's heap exhaustion and the texture release flags were a consequence** of GCM's jump-park resync: the PPU
  leaves self-JUMP holes in the command buffer that SPU jobs patch later; skipping them after 50 ms reused
  descriptors (malformed 16 KB DMAs from PM image 117, PUTs to EA 0) and corrupted the loader's tree.
  `GCM_PARK_GRACE_MS` is effectively infinite now; the RSX waits as the real one does. `PS3_FS_READ_KBPS` is not
  needed any more.
- **A missed `lis`/`addi` rebase** (fault at `0x59D88`, `lvx` from `0x59430`): `vmaddfp v3,...` counted as a use of
  r3. rebase_text_consts counts only GPR fields now (585 pairs moved, was 556).
- **Chain jobs dropped as unknown**: Journey builds some job descriptors at run time with other `sizeBinary` values
  than the ones the lift fingerprinted (0x5EFD00 as 0x11D0 bytes, 0x5B0480 as 0x1D40, 0x5E9980 as 0x3750, 0x5E2E00
  as 0x29C0, 0x5CA480 as 0x26C0). spu_workload.c `spu_workload_alias_ea` dispatches a missed fingerprint by the
  binary's address; lift_spu_jobs.py emits one alias per job.
- **FATX names at run time**: sys_fs_translate_path ends in `ps3_fatx_short_names` (ppu_fs.cpp), so the shortened
  sound stream names are found through every path.

Console build: glslang + SPIRV-Tools-opt for xsdk (`tools/xsdk/build_glslang.sh`: SPIRV-Tools' two static libs
installed by hand with a package config, PCH off because record_forms.py can't wrap it). Journey has no PC build to
make a shader pack, so `shader_pack_xsdk.c` compiles each program on the console (`j360_glslang_to_spirv`, ps3recomp's
rsx_shader_spirv.cpp under other names), caching SPIR-V in `cache/spirv` and vulkan4xenon's Xenos containers in
`cache/xsc-<version>` beside the XEX. The pack and bundle are used only if `work/shaders/console` has them.

Diagnostics added: `J360_SAMPLE_MAIN=1` (main thread's guest PC/LR/back chain each second; symbolize host addresses
with work/wsl_sym.sh), `J360_PEEK=addr[:words],...` (guest words each 10 s), `J360_WATCH_GUARDS=1` (the chain watch
also lists walks parked at a guard, with the next 4 commands).

### Where it stopped

At ~630 flips: resolved in round 3 (above).

## Round 1 (2026-12-16): where it stopped (resolved in round 2: GCM park skip)

The startup load fills the game's 73 MB MspaceAllocator container (0x4900000 at `*0x9D81E0`) and Malloc fails
(`ERROR in MspaceAllocator::Malloc(): Not enough space`). Crashes after that are consequences: null buffers, SPU
jobs GETting from EA 0.

Heap census (`F360_PROBE=3D5204,B955C,B9528,33F094,2AB2BC`): 75 of ~97 MB live are resource loader item buffers
(`0x2AB30C` <- `0x2ACD94`) of type **"Raw"** (handler `0xEA2AD0`): texture texel data (mip-chain sizes such as
0x155570).

Who frees them: the per-frame walk `0x2C7C98` (called from `0x2E5514`) over a std::map of pending uploads. A node
has six slots `+0x10+4i` (buffers) and two flag bytes per slot: `+0x28+i` "loaded" and `+0x2E+i` "released". A slot
is freed only when both are set.
- `+0x28+i` is set by the virtual callback `0x2C7404` (OPD 0x70EA08): it runs, hundreds of times.
- `+0x2E+i` is never set (walk probe at `0x2C7E50`: 4093 loaded-only, 0 released). The PPU spin-waits for it at
  `0x2C78DC` (`sys_timer_usleep(1)` loop), so another processor writes it. No PPU store to it exists in the EBOOT.

The writer should be an SPU job. `0x2D8F94` builds 0x18-byte entries `{.., .., 0, 0, .., flag = node+0x2E+i}`
(`0x2D9498`) and pushes a job (body `0x68D910`, size 0x1A70 = lifted overlay **image 116** `jovl_0068D910`) on the
ring at `0xE92400` (+0x10 write, +0x90 read; lock at +0), then kicks workload 0 (the custom PM `0x672F80`). In our
runs that push (`0x2D9688`) **never runs**. `0x2D8F94` is entered ~260 times, and always leaves for `0x2D9720`
because `obj->IsA(0xEA2A80)` (vtable slot 1 -> `0x4CFB6C` -> `0x25D144(0xEA2A30, type)`) returns 0. `0xEA2A80` is
a subclass of the texture class `0xEA2A30`, so that answer may be correct, and the `0x2D9720` path must hand the
flag to the SPU some other way. Memory scans found upload entries holding the flag pointer in the heap:
`{dst 0xC0ED5900 (RSX local), 2, 0x80, 1, flag, 0x20, 0, src}` and a list `{src, 0, 0x15A00418 (command buffer
position), 7 | src, dst 0xC0E2AF00, 0x80, 0x80}`.

Next:
1. Follow the `0x2D9720` path (calls `0x2ab4a4`, `0x2d8f04`, `0x305558`, `0x2fe790`, `0x2ff6cc`) to where those
   entries are queued, and to which SPU workload or job consumes them (workload 0 PM `0x672F80`, or WWS workload 1
   `0x6CD100`, whose entries still partly run interpreted). Check that the consumer runs and its byte PUT lands.
2. If an RSX-side completion is involved (the 0x15A00418 position), check GCM's `get`/reference and labels on the
   headless host.

## Also this round

- Console: `lis`+`addic` address pairs are rebased now (413 in the EBOOT; only `addi` was before).
- 360convert (tools/convert360) works end to end on the real package (output byte-identical to the dev
  extraction). FATX: 51 sound stream names > 42 characters are stored as 33 characters + `_` + FNV-1a-32; ps3recomp's
  `ppu_fs.cpp` `fatx_short_names` maps them.
- ps3recomp patch 0011-journey360 (stream reads, SPU workload registry 1024, TTY back chain, FATX names). xsdk patch
  0010 (interlaced output, from clover360).
- Not done yet: the console XEX (glslang + SPIRV-Tools for xsdk: `tools/xsdk/build_glslang.sh`, untested), shaders,
  a console candidate.
