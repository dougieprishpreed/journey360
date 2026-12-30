# journey360

An Xbox 360 port of the PlayStation 3 release of **Journey** (thatgamecompany, 2012; PSN NPUA80275), for homebrew
consoles. It runs the game's own PowerPC code natively on the 360's Xenon CPU (both are big-endian 64-bit PowerPC),
the PS3 firmware calls through a high-level emulation layer (ps3recomp's runtime), the SPU code lifted to C, and the
RSX drawing through ps3recomp's Vulkan renderer on vulkan4xenon. It is built with xSDK.

**Status: work in progress, a console test candidate.** On the test host (a big-endian PowerPC Linux build run
under qemu, far slower than a console) the game boots, gets through its startup load and keeps drawing frames with
all its SPU job chains, the cloth and post-processing included, with no stall in a 50-minute run. It takes START
at the title and starts a New Journey: the intro's music and its fade from white into the glittering dunes. Its drawing, recorded there
and replayed on a PC through the same renderer the console uses, shows the logos, the title and the intro. Whether
it plays on a console is what the candidate build shows. See "Progress" below.

No game data is in this repository. You need your own copy of Journey from the PlayStation Store: its `.pkg` and its
license (`.rap`).

## What you need

- A 360 that runs homebrew XEX files.
- Journey (USA), `UP9000-NPUA80275_00-JOURNEYYYPRIVATE`: the `.pkg` and its `.rap`.
- `default.xex`, which you build yourself (docs/BUILDING.md). It holds code lifted from the game, so it can't be
  shared.
- 360convert, which prepares the game's data from your `.pkg`.

## Preparing the data

1. Put the `.rap` beside the `.pkg` (or 360convert will ask for it).
2. Run `360convert.cmd` and choose the `.pkg` in the dialog, or drop the `.pkg` onto `360convert.cmd`.
3. It makes a `journey360` folder beside itself, holding `EBOOT.elf`, `rehost.bin`, `elfUAGold.prxb`,
   `HotLoadUAGold.prxb` and `disc\PS3_GAME\...`. It takes about 600 MB. The game's large textures (1024 and up,
   menus and story murals aside) are stored one mip level smaller, so the game fits in the 360's 512 MB.
4. Put your own `default.xex` in that folder and copy the folder to the console (for example `E:\Apps\journey360`
   on a USB drive).

360convert is plain Python: the official Python from python.org, the pycryptodome package from PyPI and the
converter's own `.py` files. There is no `.exe` of ours in it. File names longer than the 360's 42 characters (some
of the sound streams) are stored shortened, and the port finds them under those names.

## Progress

- Done: package unpacking and decryption (PKG, RAP, NPDRM SELF/SPRX, EDAT), the re-host loader, the PRX modules, the
  file system (including stream reads and the shortened names), the SPURS policy modules and job overlays (lifted),
  the EDAT license check, the startup load, the nine per-frame SPU job chains (particles, ribbons, fluid, sand,
  cloth, voxels, dunes), the boot and title screen's shaders built into `default.xex` (others compiled on the
  console, glslang + SPIRV-Tools, with a cache beside the XEX).
- Fixed in round 3: SPU jobs' memory-check guard words, the SPURS kernel area some jobs read, the command buffer's
  wrap, the scarf cloth's float precision, RSX reports landing in the command buffer, and the report area the
  post-processing needs.
- Fixed in round 4: the sand particles' float precision (they went NaN and overflowed the sand texture job's
  buffer).
- Round 5: the large textures one mip level smaller (360convert), as Journey keeps every texture loaded and the
  360 holds each one twice (the game's copy and the GPU's).
- Round 6: the renderer checked off the console (a recording of the test host's drawing replayed through the
  console's renderer path on a PC). All 73 shader programs of the boot and title now compile for the 360 (about a
  third were refused before), the glow effects get their depth, and the cloth and sand jobs run without NaN on less
  than half the code the exact SPU float forms took. The two full-screen copies Journey makes every frame for its
  SPU anti-aliasing and its glow now stay on the GPU; read back on the 360 they would have cost about 0.7 s a
  frame. The frame is drawn without the SPU anti-aliasing (MLAA).
- Round 7: past the title. The game's own pad setup now runs (the controller reports its assignment at start, as
  on a PS3), the two game modules' links to the system's C and C++ libraries' data are made (the first button press
  crashed without them), and the motion blur gets a depth and reads its vectors as the PS3 does (every moving shot
  smeared sideways across the whole screen). The intro's shaders are built into `default.xex` too (79 programs).
  **Run 360convert again**: its module files changed.
- Round 8: SPU work for the 360. About ten million SPU instructions a frame still ran in the slow interpreter
  (job code the lift had missed, job code the game places at a different address each time, and the audio
  modules); nearly all of it now runs as compiled code. The SPU anti-aliasing and edge-sharpening work, whose output
  the 360's renderer no longer reads, is skipped, and the SPU job code is 11% smaller. The frame is drawn without
  that anti-aliasing and sharpening for now.
- On the console: the first boot stopped at once (the space for the game's code was too small, fixed). The
  second reached the title and ran out of memory there; the next needed about 50 MB less (no threads for the
  skipped SPU work, smaller draw buffers and thread stacks, a smaller executable). The third froze at the title,
  still short of graphics memory: this candidate frees about 15 MB more in the renderer, refuses graphics memory
  before the console runs out, and keeps the log's last lines in `f360_tail.txt` even when the console has to be
  switched off.
  The fourth stopped on the black loading screen after the logos: a debug print from the game's SPU code made the
  game's own print routine crash, because the console places thread stacks at different addresses than a PS3. That
  routine is fixed, and the third boot's freeze was very likely the same crash.
  The fifth crashed to the dashboard after the logos: the game's code uses a few vector multiply instructions the
  360's processor doesn't have (the PS3's does). Each of them is now replaced with code that does the same sums
  a different way.
  The sixth stopped on a black screen after the logos: the title ran out of memory on its first frame. The game
  keeps all of a level's textures in its own memory and the 360 kept a second copy of each for drawing; now the
  game's copy of a texture is given back once it has been drawn from (it comes back as empty memory if the game
  ever touches it again). The scene's high-range colour target is also stored at half the size, scaled so its
  brightest light still fits, which also lets the 360 draw the blended effects (the title's light rays and clouds)
  that it couldn't draw into the larger format. Smaller buffers and thread stacks save a few MB more.
  If this candidate misbehaves, a `j360_env.txt` file beside `default.xex` can switch parts off without a new build:
  `J360_TEX_RELEASE=0` keeps the game's texture copies, `J360_FP16_TARGETS=16` keeps the full-size colour target.
  The seventh crashed to the dashboard after the logos, again out of memory while the title loaded.
- Round 9: Journey keeps the whole game's shared art in memory, about 60 MB more than the 360 has left for it. Memory the
  game isn't using is now compressed in the background and unpacked the moment the game touches it. The graphics
  memory is set aside in one piece at the start. In `j360_env.txt`, `J360_PAGER=0` switches the compression off.
  The eighth sat on the black screen because it was only drawing about one frame every eight seconds.
- Round 10: speed. Nearly all of that time was the PS3's helper-processor (SPU) work, which the 360 has to do on its
  three main cores. That code is now rebuilt in a form the 360 runs well, about five times cheaper by our measurements,
  and shared between more threads. A picture the game reads back while drawing is now copied by the graphics chip
  instead of the processor. By estimate this still leaves the title at a few frames a second: it should get past the
  black screen, but **it is not at playable speed yet**.
- Next: the console's own timings, then rewriting the heaviest effects (sand, dunes, cloth) for the 360.

## Credits

- Journey © Sony Interactive Entertainment / thatgamecompany. This project is not affiliated with either.
- ps3recomp (the PS3 runtime and recompiler tools), xSDK, vulkan4xenon and glslang-xenon (xenosworks).
