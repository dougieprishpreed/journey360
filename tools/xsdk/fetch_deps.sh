#!/usr/bin/env bash
# journey360's own console dependencies in /opt/journey360-xsdk/deps (the CTR360-XSDK distro is shared; other
# projects' copies stay theirs). xsdk is already there (tools/xsdk/patches applied). This adds the renderer's:
#   vulkan4xenon   Vulkan 1.0 on Xenos (xenosworks, main)
#   glslang-xenon  glslang for xsdk (xenosworks, branch xenon): HLSL -> SPIR-V for the RSX programs on the console
#   wsl.exe -d CTR360-XSDK --exec bash /mnt/f/.../journey360/tools/xsdk/fetch_deps.sh
set -euo pipefail
DEPS=/opt/journey360-xsdk/deps
XSDK=$DEPS/xsdk
TC=/opt/ctr360-xsdk/toolchain/bin/powerpc-xsdk-elf-
fetch() {   # name url branch
	if [ -d "$DEPS/$1/.git" ]; then
		git -C "$DEPS/$1" fetch --depth 1 origin "$3" && git -C "$DEPS/$1" checkout -q FETCH_HEAD
	else
		git clone --depth 1 --branch "$3" "$2" "$DEPS/$1"
	fi
	echo "$1 $(git -C "$DEPS/$1" log -1 --format='%h %ci')"
}
fetch vulkan4xenon https://github.com/xenosworks/vulkan4xenon.git main
fetch glslang-xenon https://github.com/xenosworks/glslang-xenon.git xenon
make -C "$DEPS/vulkan4xenon" -j"$(nproc)" XSDK="$XSDK" TOOLCHAIN="$TC" build/libvulkan4xenon.a 2>&1 | tail -3
ls -la "$DEPS/vulkan4xenon/build/libvulkan4xenon.a"
