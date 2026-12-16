#!/usr/bin/env bash
# Builds journey360's console tree (console/) in WSL (CTR360-XSDK distro) for one platform.
#   wsl.exe -d CTR360-XSDK --exec bash /mnt/f/.../journey360/tools/xsdk/build_console.sh [linux64|xsdk] [target]
# The sources are synced to Linux's own file system first (/opt/journey360-xsdk/src), where builds are fast.
set -euo pipefail
PLATFORM=${1:-linux64}
TARGET=${2:-all}
ROOT=/mnt/f/downloads/temp/python/hermes/journey360
SRC=/opt/journey360-xsdk/src
BUILD=/opt/journey360-xsdk/build-$PLATFORM
mkdir -p "$SRC/deps"
rsync -a --delete --exclude .git "$ROOT/console/" "$SRC/console/"
rsync -a --delete --exclude .git --exclude scratch --exclude tests "$ROOT/deps/ps3recomp/" "$SRC/deps/ps3recomp/"
mkdir -p "$SRC/work"
mkdir -p "$SRC/tools"
rsync -a --delete "$ROOT/tools/" "$SRC/tools/"
for d in spu_jobs spu_elf rehost shaders/console; do mkdir -p "$SRC/work/$d"; [ -d "$ROOT/work/$d" ] && rsync -a --delete "$ROOT/work/$d/" "$SRC/work/$d/"; done
case "$PLATFORM" in
	linux64) TC="$SRC/console/cmake/ppc64-linux.cmake" ;;
	xsdk) TC="$SRC/console/cmake/xsdk.cmake" ;;
	*) echo "unknown platform $PLATFORM"; exit 2 ;;
esac
# journey360's xsdk patches (tools/xsdk/patches), each applied once to our own checkout, then libxsdk.a rebuilt.
if [ "$PLATFORM" = xsdk ]; then
	XSDK=/opt/journey360-xsdk/deps/xsdk
	# Each applied patch is recorded (name and SHA-1) in the checkout: a patch whose neighbour changed its context no
	# longer reverse-applies alone (0004 once 0005 was in), so that check can't say what's in.
	STAMP="$XSDK/.journey360-patches"
	touch "$STAMP"
	for patch in "$ROOT"/tools/xsdk/patches/*.patch; do
		id="$(basename "$patch") $(sha1sum < "$patch" | cut -c1-40)"
		grep -qxF "$id" "$STAMP" && continue
		if git -C "$XSDK" apply --reverse --check "$patch" 2>/dev/null; then echo "$id" >> "$STAMP"; continue; fi
		git -C "$XSDK" apply "$patch" || { echo "xsdk patch $(basename "$patch") does not apply"; exit 1; }
		echo "$id" >> "$STAMP"
		echo "applied $(basename "$patch")"
	done
	make -C "$XSDK" -s build/libxsdk.a TOOLCHAIN=/opt/ctr360-xsdk/toolchain/bin/powerpc-xsdk-elf-
fi
# V4X_PROFILE=1 links a profiling vulkan4xenon (its own build-profile/ folder; the plain build stays as it is), which
# logs the submit's stages, the GPU's time and its waits every 10 s (vulkan4xenon src/profile.c).
V4X_LIB=/opt/journey360-xsdk/deps/vulkan4xenon/build/libvulkan4xenon.a
# journey360's vulkan4xenon patches (tools/xsdk/patches-v4x), applied once each like xsdk's (hw32: the pass trace re-armed
# at each new screen, rsx_vulkan_backend.c vk_screen_trace). A patch applied touches the profile build's objects, which
# make sees by their times.
if [ "$PLATFORM" = xsdk ] && [ -d "$ROOT/tools/xsdk/patches-v4x" ]; then
	V4X=/opt/journey360-xsdk/deps/vulkan4xenon
	STAMP="$V4X/.journey360-patches"
	touch "$STAMP"
	for patch in "$ROOT"/tools/xsdk/patches-v4x/*.patch; do
		id="$(basename "$patch") $(sha1sum < "$patch" | cut -c1-40)"
		grep -qxF "$id" "$STAMP" && continue
		if git -C "$V4X" apply --reverse --check "$patch" 2>/dev/null; then echo "$id" >> "$STAMP"; continue; fi
		git -C "$V4X" apply "$patch" || { echo "vulkan4xenon patch $(basename "$patch") does not apply"; exit 1; }
		echo "$id" >> "$STAMP"
		echo "applied vulkan4xenon $(basename "$patch")"
	done
fi
if [ "$PLATFORM" = xsdk ] && [ "${V4X_PROFILE:-0}" = 1 ]; then
	make -C /opt/journey360-xsdk/deps/vulkan4xenon -s -j"$(nproc)" BUILD=build-profile V4X_PROFILE=1 \
		XSDK=/opt/journey360-xsdk/deps/xsdk TOOLCHAIN=/opt/ctr360-xsdk/toolchain/bin/powerpc-xsdk-elf- \
		build-profile/libvulkan4xenon.a || { echo "vulkan4xenon profile build failed"; exit 1; }
	V4X_LIB=/opt/journey360-xsdk/deps/vulkan4xenon/build-profile/libvulkan4xenon.a
	echo "linking the profiling vulkan4xenon"
fi
cmake -S "$SRC/console" -B "$BUILD" -G Ninja -DCMAKE_TOOLCHAIN_FILE="$TC" -DCMAKE_BUILD_TYPE=RelWithDebInfo \
	-DF360_V4X_LIB="$V4X_LIB" -DF360_SPU_PREF_CHECK="${F360_SPU_PREF_CHECK:-OFF}" -DF360_HOT_O3="${F360_HOT_O3:-OFF}" >/dev/null || { echo "configure failed"; exit 1; }
cmake --build "$BUILD" --target "$TARGET" -- -k 0 -j"${JOBS:-6}" 2>&1 | tee "$BUILD/build.log" | grep -E "error|FAILED|warning: implicit" | head -80 || true
tail -1 "$BUILD/build.log"
# The Xenon's VMX lacks AltiVec's integer multiplies and sums (vmule*/vmulo*/vmsum*/vsum*, vmhaddshs, vmladduhm) and
# the pixel packs: hw15 died on the first vsumsws (illegal instruction) in a lifted SPU job. xsdk's
# tools/xenia_scan.py lists them; a console binary holding any of them is refused here.
if [ "$PLATFORM" = xsdk ] && [ -f "$BUILD/f360" ]; then
	BAD='\s(vmhaddshs|vmhraddshs|vmladduhm|vmsummbm|vmsumshm|vmsumshs|vmsumubm|vmsumuhm|vmsumuhs|vmulesb|vmulesh|vmuleub|vmuleuh|vmulosb|vmulosh|vmuloub|vmulouh|vsumsws|vsum2sws|vsum4sbs|vsum4shs|vsum4ubs|vpkpx|vupkhpx|vupklpx)\s'
	n=$(/opt/ctr360-xsdk/toolchain/bin/powerpc-xsdk-elf-objdump -d --no-show-raw-insn "$BUILD/f360" | grep -cE "$BAD" || true)
	if [ "$n" != 0 ]; then
		echo "xenon_vmx_check: $n instructions the Xenon doesn't have -- f360.xex removed"
		rm -f "$BUILD/f360.xex"
		exit 1
	fi
	echo "xenon_vmx_check: no AltiVec instruction the Xenon lacks"
fi
