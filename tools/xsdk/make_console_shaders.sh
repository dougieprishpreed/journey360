#!/usr/bin/env bash
# journey360: the console's shader pack and Xenos bundle (work/shaders/console, game-derived: never committed), from a
# capture of the test host (RSX_REPLAY_CAPTURE, notes/HANDOFF.md round 6) replayed through the Vulkan backend in its
# Xenos mode on the PC (tools/rsx_replay_vk.c, lavapipe). Journey has no PC build to run, so the replay stands in for
# forever360's PC runs. Every program is checked against xost (vulkan4xenon's compiler, optimiser on, as on the
# console) before the bundle is made. build_console.sh xsdk links both when they are there.
#   wsl.exe -d CTR360-XSDK --exec bash /mnt/f/.../journey360/tools/xsdk/make_console_shaders.sh <capture> [name]
set -euo pipefail
ROOT=/mnt/f/downloads/temp/python/hermes/journey360
CAP=$1
NAME=${2:-shaders}
REPLAY=/opt/journey360-xsdk/replay
CACHE=$REPLAY/spv_$NAME
OUT=$ROOT/work/shaders/console
V4X=/opt/journey360-xsdk/deps/vulkan4xenon
XOST=/opt/journey360-xsdk/deps/xsdk/xenos-toolchain
[ -x "$REPLAY/rsx_replay_vk" ] || bash "$ROOT/tools/xsdk/build_replay_vk.sh"
rm -rf "$CACHE" "$REPLAY/$NAME" && mkdir -p "$CACHE" "$REPLAY/$NAME"
cd "$REPLAY/$NAME"
# journey360 (sixth console boot): the console narrows half-float targets (rsx_vulkan_backend.c vk_fp16_narrow), so its
# programs are rewritten for them (rgb / S out, x S in: vk_hdr_rewrite); the replay does the same only when asked.
PS3RECOMP_VK_XENOS=1 PS3RECOMP_SPIRV_CACHE="$CACHE" J360_FP16_TARGETS=${J360_FP16_TARGETS:-8} \
	"$REPLAY/rsx_replay_vk" "$CAP" "$REPLAY/$NAME" 100000 100000 \
	> "$REPLAY/$NAME/replay.log" 2>&1 || true
tail -1 "$REPLAY/$NAME/replay.log"
grep -a "not rewritten" "$REPLAY/$NAME/replay.log" | sort | uniq -c || true
mkdir -p "$ROOT/work/shaders/spv_$NAME"
rsync -a --delete "$CACHE/" "$ROOT/work/shaders/spv_$NAME/"
python3 -I "$ROOT/tools/xsdk/check_shaders.py" "$CACHE" "$ROOT/work/shaders/check_$NAME" --optimize --v4x "$V4X" \
	--xost "$XOST" | tail -4
python3 -I "$ROOT/tools/make_shader_pack.py" "$OUT" "$ROOT/work/shaders/spv_$NAME"
cd "$V4X"
python3 tools/build_shaders.py --optimize --xost "$XOST" --prefix f360_ --output "$OUT/f360_bundle" "$OUT"/spv/*.spv \
	2>&1 | tail -3
grep -c "F360_.*_SPIRV_BYTES" "$OUT/f360_bundle.h"
