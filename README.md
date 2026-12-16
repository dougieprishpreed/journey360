# journey360

An Xbox 360 port of the PlayStation 3 release of **Journey** (thatgamecompany, 2012; PSN NPUA80275), for homebrew
consoles. It runs the game's own PowerPC code natively on the 360's Xenon CPU (both are big-endian 64-bit PowerPC),
the PS3 firmware calls through a high-level emulation layer (ps3recomp's runtime), the SPU code lifted to C, and the
RSX drawing through ps3recomp's Vulkan renderer on vulkan4xenon. It is built with xSDK.

**Status: work in progress, not playable yet.** The game boots on the test host (a big-endian PowerPC Linux build
run under qemu), loads its data and runs its frame loop, and stops during the startup loading. See "Progress" below.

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
   `HotLoadUAGold.prxb` and `disc\PS3_GAME\...`. It takes about 600 MB.
4. Put your own `default.xex` in that folder and copy the folder to the console (for example `E:\Apps\journey360`
   on a USB drive).

360convert is plain Python: the official Python from python.org, the pycryptodome package from PyPI and the
converter's own `.py` files. There is no `.exe` of ours in it. File names longer than the 360's 42 characters (some
of the sound streams) are stored shortened, and the port finds them under those names.

## Progress

- Done: package unpacking and decryption (PKG, RAP, NPDRM SELF/SPRX, EDAT), the re-host loader, the PRX modules, the
  file system (including stream reads), the SPURS policy modules and job overlays (lifted), the EDAT license check.
- Now: the startup load runs the game's 73 MB heap out of room. Texture data waits on a completion flag that the
  SPU texture job should set, and that job is never queued yet.
- Next: the console renderer's shaders (HLSL compiled on the console via glslang + SPIRV-Tools), the first console
  candidate.

## Credits

- Journey © Sony Interactive Entertainment / thatgamecompany. This project is not affiliated with either.
- ps3recomp (the PS3 runtime and recompiler tools), xSDK, vulkan4xenon and glslang-xenon (xenosworks).
