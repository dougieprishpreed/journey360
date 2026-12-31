# What a job costs on the Xbox 360, without the Xbox 360

`run.sh` replays SPU jobs recorded from the running game on the PowerPC test host, under a QEMU plugin
(`xenon_cost.c`) that times every instruction by the Xenon's rules: in order, two issues shared by the core's threads,
12-cycle vector floats, 51-cycle load-hit-stores, 24-cycle mispredicted branches, its caches. It prints each image's
cycles by cause and checks that each job wrote the bytes it wrote when it was recorded.

    # record: three jobs of each image from flip 676 of a run (console/platform/j360_jobrec.c)
    tools/xsdk/run_rehost.sh runNN 3000 ... J360_JOB_REC=/opt/journey360-xsdk/jobrec/title.rec:676:3
    # replay and cost: all images, or some
    tools/jobcost/run.sh /opt/journey360-xsdk/jobrec/title.rec <name> all
    tools/jobcost/run.sh /opt/journey360-xsdk/jobrec/title.rec <name> "8 19 38"
    # the loops one image spends its time in
    python tools/jobcost/blocks.py work/jobcost/<name>/img38.cost

Results go to `work/jobcost/<name>/`. Recordings hold game data: they stay out of the repository.

## Reading the numbers

- A model millisecond is one hardware thread with the core to itself. With both threads of a core busy, count about two.
- The model knows no prefetch. `memcpy` (the DMA copies) shows as cache misses that xsdk's `memcpy`, which prefetches,
  does not have: on the console all DMA together was a few milliseconds of worker time per 10 s. Do not optimise copies
  by this model (a dcbt/dcbzl copy measured slower than memcpy on the console, `spu_dma.h`).
- The jobs of images 23, 29, 36 and some of 5 differ from their recording with any build (another job wrote the same
  memory while they were recorded); 5, 27 and 41 differ in the last float bits (approximate divides).

## Is it the job's code? (round 11)

When a job hangs or goes wrong on the console only, replay the recorded jobs without costing them, under what differs
there (`J360_JOB_REPLAY`, console/platform/j360_jobrec.c):

- **Rough estimates.** `J360_XENON_EST=ON tools/xsdk/build_console.sh linux64` cuts QEMU's near-exact fres, frsqrte,
  vrefp and vrsqrtefp to the Xenon's precision (1/256, 1/32, 1/4096). For the test host only.
- **An unclean local store.** `SPU_JOB_FILL_LS=rand` (or `float`, or a hex word) fills the 256 KB before each job. The
  test host's starts as zeros, the console's is what the worker's stack held.
  `SPU_JOB_FILL_AT=<lo>:<hi>` (hex) fills only that range: halve it to find the bytes a job depends on.
- **The lift itself.** `SPU_JOB_INTERP=<image>|all` runs the job's own SPU instructions in the interpreter instead of its
  lifted code. A result that is wrong both ways is not the lift's.
- **Thread priorities.** `J360_HW_SCHED=<first CPU>` for a whole game run: see notes/HANDOFF.md, round 11.

## Checking a native job (round 12)

- `J360_NATIVE=2` with a replay: native code, results in the original's form, so the recording's bytes can be compared. The
  differences are printed as floats too; the last bits differ, positions by up to ~0.02 in ClothRelax (approximate roots).
- `J360_NATIVE_LOOPS=<bits>`: the loops put into lifted jobs (console/native/j360_native_loops.c), one bit each.
- `J360_JOB_REC_FLIPS` records whole flips instead of the first jobs of each image: jobs in the order they ran.
- `flow.py` and `byfunc.py` read a `.cost` file by control flow and by function.
- The model now has the TLB and explicit prefetches (`dcbt`), and warms the caches before it counts. Run with
  `PS3_VERBOSE=0`.

## The renderer's cost (round 12)

`tools/xsdk/build_replay_cost.sh` builds the renderer for ppc64 on a Vulkan that does nothing (tools/vk_null.c), and
`replay.sh` costs a few frames of a capture: the FIFO walk's thread and the backend's worker apart.

    tools/jobcost/replay.sh <capture> <name> <first flip>-<last flip> [VAR=value ...]

The walk's figure includes the replay's own reading of the capture (~12 of 36 model ms at the title) and full texture hashes
that a live run skips. `MEMSTAT=1` builds one that counts memcpy and memset by caller. `J360_REPLAY_SKIPTO=<flip>` draws
nothing before that flip.

For live runs: `J360_NODRAW=1` (test host) runs the game without drawing, `J360_GEO_CHECK=1` checks every read of guest
memory made after the walker passed it, `J360_BE_INPLACE=0`, `J360_BE_KEEP=0`, `J360_TEX_DIRECT=0` and `J360_TEX_CALM=0`
switch this round's shortcuts off.
