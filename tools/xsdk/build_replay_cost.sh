#!/usr/bin/env bash
# Builds tools/rsx_replay_vk.c for ppc64 with tools/vk_null.c in Vulkan's place: the renderer's own code, to cost with
# the Xenon model (tools/jobcost). Output: /opt/journey360-xsdk/replay/rsx_replay_cost. Run: tools/jobcost/replay.sh.
set -euo pipefail
ROOT=/mnt/f/downloads/temp/python/hermes/journey360
P=$ROOT/deps/ps3recomp; V=$P/libs/video; O=/opt/journey360-xsdk/replay; G=/opt/journey360-xsdk/glslang-host
mkdir -p "$O/objc"
CC=powerpc64-linux-gnu-gcc
CFLAGS="${OPT:--O2} -g -std=gnu17 -w -fno-strict-aliasing -fwrapv -maltivec -mcpu=cell -mno-vsx -D_GNU_SOURCE -DJ360_REPLAY_COST=1 -DRSX_VK_HEADLESS -DPS3RECOMP_HAVE_SPIRV_TRANSLATION=1 -Ddlopen=null_dlopen -Ddlsym=null_dlsym -Ddlerror=null_dlerror -I $P/include -I $V -I $ROOT/deps/Vulkan-Headers/include"
OBJS=""; OUT=rsx_replay_cost; WRAP=""
if [ "${MEMSTAT:-0}" = 1 ]; then CFLAGS="$CFLAGS -DJ360_MEMSTAT=1"; OUT=rsx_replay_mem; WRAP="-Wl,--wrap=memcpy,--wrap=memset"; mkdir -p "$O/objm"; fi
for s in "$ROOT/tools/rsx_replay_vk.c" "$ROOT/tools/vk_null.c" $V/rsx_draw_engine.c $V/rsx_dispatch.c $V/rsx_vertex_compact.c \
		$V/rsx_texture_layout.c $V/rsx_vp_decompiler.c $V/rsx_fp_decompiler.c $V/rsx_tiling.c \
		$V/rsx_vulkan_backend.c $V/rsx_be_thread.c $V/rsx_hlsl_xenos.c $V/rsx_vertex_fetch.c; do
	o="$O/obj$([ -n "$WRAP" ] && echo m || echo c)/$(basename "$s" .c).o"
	$CC $CFLAGS -c "$s" -o "$o" &
	OBJS="$OBJS $o"
done
wait
$CC -static -o "$O/$OUT" $WRAP $OBJS -lpthread -lm 2>&1 | { grep -o "undefined reference to \`[^']*'\|error.*" || true; } | sort | uniq -c | sort -rn | head -40
ls -la "$O/$OUT"
