# journey360 handoff

Guest addresses are EBOOT (NPUA80275) virtual addresses. Diagnostics: `F360_PROBE=<hex>,...` (console/rehost/rehost.c,
handlers by position in console/rehost/rehost_glue.c `rh_probe_hit`). Test host:
`tools/xsdk/build_console.sh linux64 f360`, then `tools/xsdk/run_rehost.sh <run> <seconds> [ENV=...]`.

## Round 1 (2026-12-16): where it stops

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
