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
