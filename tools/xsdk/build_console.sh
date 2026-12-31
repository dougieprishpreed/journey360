#!/usr/bin/env bash
# Builds journey360's console tree (console/) in WSL (CTR360-XSDK distro) for one platform.
#   wsl.exe -d CTR360-XSDK --exec bash /mnt/f/.../journey360/tools/xsdk/build_console.sh [linux64|xsdk] [target]
# xsdk writes /opt/journey360-xsdk/build-xsdk/default.xex; linux64 the test host binary build-linux64/f360.
# The sources are synced to Linux's own file system first (/opt/journey360-xsdk/src), where builds are fast.
set -euo pipefail
PLATFORM=${1:-linux64}
TARGET=${2:-f360}   # the console build writes default.xex (console/CMakeLists.txt)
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
# The plain vulkan4xenon library, brought up to date with its sources (the patches above change them; make rebuilds
# only what changed). journey360's first console link found the checkout's library older than its patches.
if [ "$PLATFORM" = xsdk ]; then
	make -C /opt/journey360-xsdk/deps/vulkan4xenon -s -j"$(nproc)" BUILD=build \
		XSDK=/opt/journey360-xsdk/deps/xsdk TOOLCHAIN=/opt/ctr360-xsdk/toolchain/bin/powerpc-xsdk-elf- \
		build/libvulkan4xenon.a || { echo "vulkan4xenon build failed"; exit 1; }
fi
if [ "$PLATFORM" = xsdk ] && [ "${V4X_PROFILE:-0}" = 1 ]; then
	make -C /opt/journey360-xsdk/deps/vulkan4xenon -s -j"$(nproc)" BUILD=build-profile V4X_PROFILE=1 \
		XSDK=/opt/journey360-xsdk/deps/xsdk TOOLCHAIN=/opt/ctr360-xsdk/toolchain/bin/powerpc-xsdk-elf- \
		build-profile/libvulkan4xenon.a || { echo "vulkan4xenon profile build failed"; exit 1; }
	V4X_LIB=/opt/journey360-xsdk/deps/vulkan4xenon/build-profile/libvulkan4xenon.a
	echo "linking the profiling vulkan4xenon"
fi
# The Cloth chain's SPU images (binaries 0x581C80, 0x587C00, 0x58A300, 0x58D280, 0x594280) with floats that saturate
# as the SPU's do: with the plain approximate ones the scarf's cloth state went NaN ("Invalid sound volume nan for
# Cape-End_L" every frame, test host runs 68-76; none with the exact forms, run 77). Round 6: the approximate forms
# clamped to +-FLT_MAX (console/rehost/j360_spu_saturate.h) instead of the exact ones, 89k instructions for image
# 0x58D280 against the exact forms' 191k (plain approximate: 86k). J360_SPU_SATURATE_JOBS overrides the list;
# J360_SPU_EXACT_JOBS lists images for the exact forms (default none).
J360_CLOTH_JOBS="jjob_00581C80;jjob_00587C00;jjob_0058A300;jjob_0058D280;jjob_00594280"
# The sand particle jobs (binaries 0x5E2E00, image 44, and 0x5DCA00, image 41) the same way: each starts with the SPU's
# divide idiom on a parameter that can be 0 (frest, fm, fnms, fma). The SPU saturates x/0 to its largest value; the
# approximate forms give inf, then inf*0 = NaN in the correction step, added to all 4096 particles, which stay NaN for
# good. The SandTex job (0x5D3100) then bins them all into one cell, DMAs 4160 list entries into its 4096-entry buffer
# over its own pointer table and stops on its assertion (test host runs 76-93; none with these exact, run 95).
J360_SAND_JOBS="jjob_005E2E00;jjob_005DCA00"
J360_SATURATE_DEFAULT="$J360_CLOTH_JOBS;$J360_SAND_JOBS"
cmake -S "$SRC/console" -B "$BUILD" -G Ninja -DCMAKE_TOOLCHAIN_FILE="$TC" -DCMAKE_BUILD_TYPE=RelWithDebInfo \
	-DF360_V4X_LIB="$V4X_LIB" -DF360_SPU_PREF_CHECK="${F360_SPU_PREF_CHECK:-OFF}" -DF360_HOT_O3="${F360_HOT_O3:-OFF}" -DJ360_SPU_KCHECK="${J360_SPU_KCHECK:-OFF}" -DJ360_XENON_EST="${J360_XENON_EST:-OFF}" \
	-DJ360_SPU_EXACT_JOBS="${J360_SPU_EXACT_JOBS-}" -DJ360_SPU_SATURATE_JOBS="${J360_SPU_SATURATE_JOBS-$J360_SATURATE_DEFAULT}" \
	>/dev/null || { echo "configure failed"; exit 1; }
cmake --build "$BUILD" --target "$TARGET" -- -k 0 -j"${JOBS:-6}" 2>&1 | tee "$BUILD/build.log" | grep -E "error|FAILED|warning: implicit" | head -80 || true
tail -1 "$BUILD/build.log"
# The Xenon's VMX lacks AltiVec's integer multiplies and sums (vmule*/vmulo*/vmsum*/vsum*, vmhaddshs, vmladduhm) and
# the pixel packs: hw15 died on the first vsumsws (illegal instruction) in a lifted SPU job. xsdk's
# tools/xenia_scan.py lists them; a console binary holding any of them is refused here.
if [ "$PLATFORM" = xsdk ] && [ -f "$BUILD/f360" ]; then
	BAD='\s(vmhaddshs|vmhraddshs|vmladduhm|vmsummbm|vmsumshm|vmsumshs|vmsumubm|vmsumuhm|vmsumuhs|vmulesb|vmulesh|vmuleub|vmuleuh|vmulosb|vmulosh|vmuloub|vmulouh|vsumsws|vsum2sws|vsum4sbs|vsum4shs|vsum4ubs|vpkpx|vupkhpx|vupklpx)\s'
	n=$(/opt/ctr360-xsdk/toolchain/bin/powerpc-xsdk-elf-objdump -d --no-show-raw-insn "$BUILD/f360" | grep -cE "$BAD" || true)
	if [ "$n" != 0 ]; then
		echo "xenon_vmx_check: $n instructions the Xenon doesn't have -- default.xex removed"
		rm -f "$BUILD/default.xex"
		exit 1
	fi
	echo "xenon_vmx_check: no AltiVec instruction the Xenon lacks"
fi
