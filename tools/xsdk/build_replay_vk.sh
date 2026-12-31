#!/usr/bin/env bash
# Builds tools/rsx_replay_vk.c for the x86-64 Linux host (WSL): the draw engine, ps3recomp's Vulkan backend (headless,
# no SDL) and glslang + SPIRV-Tools from tools/xsdk/build_glslang_host.sh. Output: /opt/journey360-xsdk/replay/rsx_replay_vk
#   wsl.exe -d CTR360-XSDK --exec bash /mnt/f/.../journey360/tools/xsdk/build_replay_vk.sh
set -euo pipefail
ROOT=/mnt/f/downloads/temp/python/hermes/journey360
P=$ROOT/deps/ps3recomp
V=$P/libs/video
G=/opt/journey360-xsdk/glslang-host
O=/opt/journey360-xsdk/replay
mkdir -p "$O/obj"
CFLAGS="-O2 -g -std=gnu17 -w -include x86intrin.h -fpermissive -fno-strict-aliasing -fwrapv -DRSX_VK_HEADLESS -DPS3RECOMP_HAVE_SPIRV_TRANSLATION=1 -I $P/include -I $V -I $G/include"
CXXFLAGS="-O2 -g -std=gnu++17 -w -DRSX_VK_HEADLESS -DPS3RECOMP_HAVE_SPIRV_TRANSLATION=1 -I $P/include -I $V -I $G/include"
OBJS=""; rm -f "$O"/obj/*.o "$O/rsx_replay_vk"   # a failed compile must not link the last one
for s in "$ROOT/tools/rsx_replay_vk.c" $V/rsx_draw_engine.c $V/rsx_dispatch.c $V/rsx_vertex_compact.c \
		$V/rsx_texture_layout.c $V/rsx_vp_decompiler.c $V/rsx_fp_decompiler.c $V/rsx_tiling.c \
		$V/rsx_vulkan_backend.c $V/rsx_be_thread.c $V/rsx_hlsl_xenos.c $V/rsx_vertex_fetch.c ${EXTRA_C:-}; do
	o="$O/obj/$(basename "$s" .c).o"
	gcc $CFLAGS -c "$s" -o "$o" &
	OBJS="$OBJS $o"
done
g++ $CXXFLAGS -c $V/rsx_shader_spirv.cpp -o "$O/obj/rsx_shader_spirv.o" &
wait
OBJS="$OBJS $O/obj/rsx_shader_spirv.o"
g++ -o "$O/rsx_replay_vk" $OBJS -Wl,--start-group $G/lib/*.a -Wl,--end-group -ldl -lpthread -lm 2>&1 | \
	{ grep -o "undefined reference to \`[^']*'" || true; } | sort | uniq -c | sort -rn | head -40
ls -la "$O/rsx_replay_vk" 2>/dev/null || true
