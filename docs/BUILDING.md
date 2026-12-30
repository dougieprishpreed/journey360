# Building journey360

`default.xex` contains code lifted from the game, so everyone builds their own from their own copy of Journey. The
steps below are the ones the port is developed with. They are **work in progress**: the port isn't playable yet.

## Requirements

- Windows 10/11 with WSL 2 and an Ubuntu distro holding the xSDK toolchain (`powerpc-xsdk-elf-*` GCC 15) and xSDK.
  The scripts call the distro `CTR360-XSDK` and use `/opt/journey360-xsdk` for journey360's own copies; edit the
  paths at the top of `tools/xsdk/*.sh` if yours differ.
- In WSL: `cmake`, `ninja`, `rsync`, `python3`, `git`; for the test host also `qemu-user` (`qemu-ppc64`) and a
  `powerpc64-linux-gnu` GCC.
- Python 3.13 on Windows with `pycryptodome` and `capstone` (`py -3.13 -m pip install pycryptodome capstone`).
- ps3recomp at commit `de4f0903` in `deps/ps3recomp`, with the patches in `tools/ps3recomp/patches` applied in
  order (`git apply`).

## 1. Decrypt the game

Run the converter with `--keep-work`. Its work folder then holds what the build needs:

    py -3.13 tools\convert360\360convert.py <your .pkg> --out work\stage\journey360 --keep-work --no-pause

Copy `360convert_work\elf\*` to `work\elf` (EBOOT.elf, elfUAGold.prx, HotLoadUAGold.prx), `360convert_work\loader`
to `work\loader`, `360convert_work\prx` to `work\prx` and `360convert_work\rehost` to `work\rehost`.

## 2. Lift the SPU code

- The SPURS job bodies, policy modules and overlays:
  `py -3.13 -I tools\lift_spu_jobs.py work\elf\EBOOT.elf work\spu_jobs`
  then `bash tools/xsdk/prepare_jobs.sh`, which readies them for the pass the build runs over them
  (`tools/xsdk/spu_scalar.py`: scalar SPU work as the 360's own integer and float code).
- The embedded SPU programs: ps3recomp's PORT_SPU_INPUTS step (`tools\build_pc.cmd` runs it once and leaves
  `work\spu_elf`).
- The re-host header: `py -3.13 -I tools\rehost_header.py <lift dir> work\rehost`.

## 3. Console dependencies (WSL)

    wsl.exe -d CTR360-XSDK --exec bash /mnt/<path>/journey360/tools/xsdk/fetch_deps.sh
    wsl.exe -d CTR360-XSDK --exec bash /mnt/<path>/journey360/tools/xsdk/build_glslang.sh

`build_console.sh xsdk` applies `tools/xsdk/patches` to xSDK (logging, heap, pthread and the 720p-on-interlaced
output fix) and rebuilds it.

## 4. Shaders ahead of time (optional)

Journey has no PC build to collect its shaders from, so they come from the test host: a run with the renderer
recording what it is given, replayed on the PC through the same Vulkan backend in the console's Xenos mode. The
renderer's programs are then compiled for the console (each checked against vulkan4xenon's compiler) and linked
into `default.xex` as a shader pack and a Xenos bundle; programs the capture didn't see are still compiled on the
console. The pack and bundle are made from the game, so they stay in `work\shaders\console` (never in the repository).

    wsl.exe -d CTR360-XSDK --exec bash /mnt/<path>/journey360/tools/xsdk/build_console.sh linux64
    wsl.exe -d CTR360-XSDK --exec bash /mnt/<path>/journey360/tools/xsdk/run_rehost.sh cap1 3000 RSX_REPLAY_CAPTURE=/mnt/<path>/journey360/work/run/cap1/cap.rpl RSX_REPLAY_FLIPS=0-100000 PS3_VERBOSE=0 PAD_CLOCK=flips PAD_SCRIPT=740:0x0008
    wsl.exe -d CTR360-XSDK --exec bash /mnt/<path>/journey360/tools/xsdk/build_glslang_host.sh
    wsl.exe -d CTR360-XSDK --exec bash /mnt/<path>/journey360/tools/xsdk/build_replay_vk.sh
    wsl.exe -d CTR360-XSDK --exec bash /mnt/<path>/journey360/tools/xsdk/make_console_shaders.sh /mnt/<path>/journey360/work/run/cap1/cap.rpl

The run presses START at the title (frame 740) and records into the intro: the test host draws about one frame in
five seconds, so 3000 seconds reach frame ~1200. `RSX_REPLAY_FLIPS` widens what the capture records of guest memory
(by default frames 0-600 only, which leaves later frames white in the replay). The replay needs Mesa's lavapipe
(`mesa-vulkan-drivers`) and the Vulkan loader (`libvulkan-dev`) in WSL. `build_console.sh
xsdk` links the pack and bundle when `work\shaders\console` has them.

## 5. Build

    wsl.exe -d CTR360-XSDK --exec bash /mnt/<path>/journey360/tools/xsdk/build_console.sh xsdk

It writes `/opt/journey360-xsdk/build-xsdk/default.xex`. Put it in the `journey360` folder 360convert made. The
console keeps its compiled shaders in a `cache` folder there, so the first run of each scene is slower than later ones.

The test host build (`linux64`) runs on PowerPC Linux under qemu:

    wsl.exe -d CTR360-XSDK --exec bash /mnt/<path>/journey360/tools/xsdk/build_console.sh linux64
    wsl.exe -d CTR360-XSDK --exec bash /mnt/<path>/journey360/tools/xsdk/run_rehost.sh <run name> <seconds>

## The 360convert folder

    py -3.13 tools\convert360\build_360convert.py

writes `work\convert360\release\360convert` (and a zip of it): `360convert.cmd`, python.org's Python, pycryptodome
and the converter's scripts.
