#!/usr/bin/env bash
# glslang (HLSL front end) and SPIRV-Tools' optimiser for the x86-64 Linux host, from the same sources as the console's
# (tools/xsdk/build_glslang.sh): the replay tool's Vulkan backend (tools/rsx_replay_vk.c) turns the renderer's HLSL
# into SPIR-V as the console does, legalisation included.
#   wsl.exe -d CTR360-XSDK --exec bash /mnt/f/.../journey360/tools/xsdk/build_glslang_host.sh
# Installs to /opt/journey360-xsdk/glslang-host.
set -euo pipefail
D=/opt/journey360-xsdk/deps
OUT=/opt/journey360-xsdk/glslang-host
B=/opt/journey360-xsdk/build-spvtools-host
cmake -S "$D/SPIRV-Tools" -B "$B" -G Ninja -DCMAKE_BUILD_TYPE=Release \
	-DSPIRV-Headers_SOURCE_DIR="$D/SPIRV-Headers" -DSPIRV_SKIP_TESTS=ON -DSPIRV_SKIP_EXECUTABLES=ON \
	-DSPIRV_WERROR=OFF -DSPIRV_TOOLS_BUILD_STATIC=ON -DCMAKE_INSTALL_PREFIX="$OUT" >/dev/null
nice -n 10 cmake --build "$B" --target SPIRV-Tools-opt -- -j"${JOBS:-6}" >/dev/null
mkdir -p "$OUT/lib/cmake/SPIRV-Tools-opt" "$OUT/include"
cp "$B/source/libSPIRV-Tools.a" "$B/source/opt/libSPIRV-Tools-opt.a" "$OUT/lib/"
cp -r "$D/SPIRV-Tools/include/spirv-tools" "$OUT/include/"
cat > "$OUT/lib/cmake/SPIRV-Tools-opt/SPIRV-Tools-optConfig.cmake" <<CFG
if(NOT TARGET SPIRV-Tools-opt)
  add_library(SPIRV-Tools-static STATIC IMPORTED)
  set_target_properties(SPIRV-Tools-static PROPERTIES IMPORTED_LOCATION "$OUT/lib/libSPIRV-Tools.a"
    INTERFACE_INCLUDE_DIRECTORIES "$OUT/include")
  add_library(SPIRV-Tools-opt STATIC IMPORTED)
  set_target_properties(SPIRV-Tools-opt PROPERTIES IMPORTED_LOCATION "$OUT/lib/libSPIRV-Tools-opt.a"
    INTERFACE_INCLUDE_DIRECTORIES "$OUT/include" INTERFACE_LINK_LIBRARIES SPIRV-Tools-static)
endif()
CFG
cmake -S "$D/glslang-xenon" -B /opt/journey360-xsdk/build-glslang-host -G Ninja -DCMAKE_BUILD_TYPE=Release \
	-DENABLE_HLSL=ON -DENABLE_OPT=ON -DALLOW_EXTERNAL_SPIRV_TOOLS=ON -DCMAKE_PREFIX_PATH="$OUT" \
	-DSPIRV-Tools-opt_DIR="$OUT/lib/cmake/SPIRV-Tools-opt" -DENABLE_PCH=OFF \
	-DENABLE_GLSLANG_BINARIES=OFF -DGLSLANG_TESTS=OFF -DBUILD_EXTERNAL=OFF -DGLSLANG_ENABLE_INSTALL=ON \
	-DCMAKE_INSTALL_PREFIX="$OUT" >/dev/null
nice -n 10 cmake --build /opt/journey360-xsdk/build-glslang-host -- -j"${JOBS:-6}" >/dev/null
cmake --install /opt/journey360-xsdk/build-glslang-host >/dev/null
ls -la "$OUT/lib"
