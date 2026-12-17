#!/usr/bin/env bash
# Builds glslang with its HLSL front end and SPIRV-Tools' optimiser for the console (xsdk), so the console turns the
# renderer's HLSL into SPIR-V itself: a program the shader pack lacks is compiled the first time it's drawn (and
# vulkan4xenon keeps its Xenos container on the disk). glslang-xenon's own xsdk build has neither: without the
# optimiser's HLSL legalisation xost refuses every program ("indexed access into a local", work/hlsltest).
#   wsl.exe -d CTR360-XSDK --exec bash /mnt/f/.../journey360/tools/xsdk/build_glslang.sh
# Installs to /opt/journey360-xsdk/glslang-xsdk (libglslang.a, libSPIRV-Tools-opt.a, ... and headers).
set -euo pipefail
D=/opt/journey360-xsdk/deps
OUT=/opt/journey360-xsdk/glslang-xsdk
ROOT=/mnt/f/downloads/temp/python/hermes/journey360
TC="$ROOT/console/cmake/xsdk.cmake"
LAUNCH="python3;$ROOT/tools/xsdk/record_forms.py"
FLAGS="-fsigned-char -fno-branch-count-reg -O2"
[ -d "$D/SPIRV-Tools" ] || { echo "fetch SPIRV-Tools 2ec8457a and SPIRV-Headers 1a22b167 into $D first"; exit 2; }
cmake -S "$D/SPIRV-Tools" -B /opt/journey360-xsdk/build-spvtools-xsdk -G Ninja -DCMAKE_TOOLCHAIN_FILE="$TC" \
	-DCMAKE_BUILD_TYPE=Release -DCMAKE_C_FLAGS="$FLAGS" -DCMAKE_CXX_FLAGS="$FLAGS" \
	-DCMAKE_C_COMPILER_LAUNCHER="$LAUNCH" -DCMAKE_CXX_COMPILER_LAUNCHER="$LAUNCH" \
	-DSPIRV-Headers_SOURCE_DIR="$D/SPIRV-Headers" -DSPIRV_SKIP_TESTS=ON -DSPIRV_SKIP_EXECUTABLES=ON \
	-DSPIRV_WERROR=OFF -DSPIRV_TOOLS_BUILD_STATIC=ON -DCMAKE_INSTALL_PREFIX="$OUT" >/dev/null
nice -n 10 cmake --build /opt/journey360-xsdk/build-spvtools-xsdk --target SPIRV-Tools-opt -- -j"${JOBS:-6}"
# Not `cmake --install`: it wants every SPIRV-Tools target (the shared library too, which xsdk doesn't link). The two
# static libraries glslang needs, their headers, and a package config naming them as glslang's find_package expects.
B=/opt/journey360-xsdk/build-spvtools-xsdk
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
cmake -S "$D/glslang-xenon" -B /opt/journey360-xsdk/build-glslang-xsdk -G Ninja -DCMAKE_TOOLCHAIN_FILE="$TC" \
	-DCMAKE_BUILD_TYPE=Release -DCMAKE_C_FLAGS="$FLAGS" -DCMAKE_CXX_FLAGS="$FLAGS" \
	-DCMAKE_C_COMPILER_LAUNCHER="$LAUNCH" -DCMAKE_CXX_COMPILER_LAUNCHER="$LAUNCH" \
	-DENABLE_HLSL=ON -DENABLE_OPT=ON -DALLOW_EXTERNAL_SPIRV_TOOLS=ON -DCMAKE_PREFIX_PATH="$OUT" \
	-DSPIRV-Tools-opt_DIR="$OUT/lib/cmake/SPIRV-Tools-opt" -DENABLE_PCH=OFF \
	-DENABLE_GLSLANG_BINARIES=OFF -DGLSLANG_TESTS=OFF -DBUILD_EXTERNAL=OFF -DGLSLANG_ENABLE_INSTALL=ON \
	-DCMAKE_INSTALL_PREFIX="$OUT" >/dev/null
nice -n 10 cmake --build /opt/journey360-xsdk/build-glslang-xsdk -- -j"${JOBS:-6}"
cmake --install /opt/journey360-xsdk/build-glslang-xsdk >/dev/null
ls -la "$OUT/lib"
