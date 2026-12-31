# journey360 console build (from forever360): the game's own PowerPC code re-hosted from the user's EBOOT,
# ps3recomp's firmware layer (HLE) compiled for a big-endian host, the game's SPU programs lifted to C.
#   platforms: linux64 (ppc64 BE test host under qemu-ppc64, cmake/ppc64-linux.cmake), xsdk (the console)
# Game-derived inputs (the lifted SPU code, the re-host patch list) come from work/ and are never committed.
cmake_minimum_required(VERSION 3.20)
project(journey360_console C CXX ASM)

set(CMAKE_C_STANDARD 17)
set(CMAKE_CXX_STANDARD 20)
# The runtime was written for x86 hosts: signed char, as there. No counted (bdnz) loops: the xsdk toolchain's GCC
# 15.3 gets the "runs once" guard of some wrong (Cuphead360, Spire360, crab360, isaac360 all hit it).
add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX>:-fsigned-char;-fno-branch-count-reg>")
# The test host compiles for the Cell PPU too, so it runs the console's VMX paths (u128's vector view and the SPU
# helpers' VMX forms, runtime/spu/spu_helpers_vmx.h); its default target has no AltiVec.
if(F360_PLATFORM STREQUAL "linux64")
    add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX>:-mcpu=cell>")
endif()
if(F360_PLATFORM STREQUAL "xsdk")
    # Titles run in 32-bit mode, where a record form sets CR0 from the low word: GCC still uses them for some
    # 64-bit values (`mr. r7,r5; bge` on a long). Cuphead360's launcher compiles to assembly and puts a full-width
    # compare after each one (tools/xsdk/record_forms.py; a change to it needs a clean build).
    set(CMAKE_C_COMPILER_LAUNCHER python3 "${CMAKE_CURRENT_SOURCE_DIR}/../tools/xsdk/record_forms.py")
    set(CMAKE_CXX_COMPILER_LAUNCHER python3 "${CMAKE_CURRENT_SOURCE_DIR}/../tools/xsdk/record_forms.py")
endif()
if(NOT DEFINED F360_PLATFORM)
    message(FATAL_ERROR "Pick a toolchain: -DCMAKE_TOOLCHAIN_FILE=cmake/ppc64-linux.cmake (or the xsdk one)")
endif()
get_filename_component(F360_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)
set(PS3RECOMP_DIR "${F360_ROOT}/deps/ps3recomp" CACHE PATH "ps3recomp checkout (tools/ps3recomp/patches applied)")
set(F360_WORK "${F360_ROOT}/work" CACHE PATH "game-derived inputs")

# ---------------------------------------------------------------------------
# ps3recomp's runtime and firmware libraries, as upstream globs them (its CMakeLists.txt), minus the PC renderers
# and the per-game lifted-code scaffold (runtime/ppu), which the re-host scaffold replaces.
# ---------------------------------------------------------------------------
file(GLOB_RECURSE RT_SOURCES
    "${PS3RECOMP_DIR}/libs/system/*.c" "${PS3RECOMP_DIR}/libs/filesystem/*.c" "${PS3RECOMP_DIR}/libs/input/*.c"
    "${PS3RECOMP_DIR}/libs/audio/*.c" "${PS3RECOMP_DIR}/libs/video/*.c" "${PS3RECOMP_DIR}/libs/network/*.c"
    "${PS3RECOMP_DIR}/libs/spurs/*.c" "${PS3RECOMP_DIR}/libs/sync/*.c" "${PS3RECOMP_DIR}/libs/codec/*.c"
    "${PS3RECOMP_DIR}/libs/font/*.c" "${PS3RECOMP_DIR}/libs/misc/*.c" "${PS3RECOMP_DIR}/libs/hardware/*.c"
    "${PS3RECOMP_DIR}/runtime/diag/*.c" "${PS3RECOMP_DIR}/runtime/*.c" "${PS3RECOMP_DIR}/runtime/*.cpp")
list(FILTER RT_SOURCES EXCLUDE REGEX "/tests/|/runtime/ppu/|/runtime/host/|/spu_dispatch_mt\\.c$")
list(FILTER RT_SOURCES EXCLUDE REGEX "rsx_vulkan_backend|rsx_d3d12_backend|rsx_metal|rsx_shader_msl|rsx_shader_spirv")
# The ATRAC3plus decoder (LGPL-2.1, third_party/at3_standalone), as the PC build has it: the game's music and voices
# are ATRAC3plus streams (cellAtrac). Until the hw10 sweep this was the stub that fails every open, so no stream on
# the console or the qemu host ever decoded (cellAtracCreateDecoderExt -> API_FAIL). Its bit reader is fixed for a
# big-endian host (intreadwrite.h); work/besweep/at3_test.cpp decodes a game track the same on x86-64 and ppc64.
file(GLOB F360_AT3_SOURCES "${PS3RECOMP_DIR}/third_party/at3_standalone/*.cpp")
list(APPEND RT_SOURCES ${F360_AT3_SOURCES})

if(F360_PLATFORM STREQUAL "xsdk")
    list(APPEND RT_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/platform/compat_xsdk.c")
endif()
add_library(f360_rt STATIC ${RT_SOURCES})
# hw43g: F360_HOT_O3=ON: the FIFO walk's own files at -O3 (more inlining and unrolling in the per-word and per-draw
# paths) against -O2's smaller code: a console A/B, staged as a second XEX beside the -O2 one.
option(F360_HOT_O3 "the FIFO walk's files (cellGcmSys, rsx_dispatch, rsx_draw_engine, rsx_be_thread, rsx_vertex_compact) at -O3" OFF)
if(F360_HOT_O3)
    foreach(_hot cellGcmSys.c rsx_dispatch.c rsx_draw_engine.c rsx_be_thread.c rsx_vertex_compact.c)
        set_source_files_properties("${PS3RECOMP_DIR}/libs/video/${_hot}" PROPERTIES COMPILE_OPTIONS "-O3")
    endforeach()
endif()
if(F360_PLATFORM STREQUAL "xsdk")
    # Headers newlib/xsdk lack (sys/syscall.h, dlfcn.h) and a force-included header of small stand-ins.
    target_include_directories(f360_rt PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/compat")
    target_compile_options(f360_rt PUBLIC
        "$<$<COMPILE_LANGUAGE:C,CXX>:SHELL:-include ${CMAKE_CURRENT_SOURCE_DIR}/compat/f360_xsdk.h>")
    target_compile_definitions(f360_rt PUBLIC F360_XSDK=1)
    # journey360 (2026-12-17): no unwind tables for C. The image is committed memory, and its .eh_frame was 2.3 MB of
    # tables for C code that never unwinds (the lifted SPU code most of it); the second console boot ran out of memory
    # at the title. C++ keeps its tables.
    target_compile_options(f360_rt PUBLIC "$<$<COMPILE_LANGUAGE:C>:-fno-asynchronous-unwind-tables;-fno-unwind-tables>")
endif()
target_include_directories(f360_rt PUBLIC
    "${PS3RECOMP_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/rehost"            # the re-host scaffold's ppu_recomp.h
    "${PS3RECOMP_DIR}/runtime/ppu" "${PS3RECOMP_DIR}/runtime/spu" "${PS3RECOMP_DIR}/runtime/memory"
    "${PS3RECOMP_DIR}/runtime/syscalls" "${PS3RECOMP_DIR}/runtime/platform")
foreach(d system filesystem input audio video network spurs sync codec font misc)
    target_include_directories(f360_rt PRIVATE "${PS3RECOMP_DIR}/libs/${d}")
endforeach()
target_compile_definitions(f360_rt PUBLIC _GNU_SOURCE F360_CONSOLE=1 PS3RECOMP_PAD_NONE PS3RECOMP_AUDIO_NONE
    F360_SAVEDATA_FIRMWARE_CBRESULT)
target_compile_options(f360_rt PRIVATE -w -fno-strict-aliasing -fwrapv -O2)
if(F360_PLATFORM STREQUAL "xsdk")
    # The renderer: ps3recomp's Vulkan backend in its Xenos mode on vulkan4xenon (tools/xsdk/fetch_deps.sh). The
    # shaders come converted from the PC build (tools/make_shader_pack.py, then vulkan4xenon's build_shaders.py):
    # the pack answers HLSL -> SPIR-V, the bundle holds each SPIR-V's Xenos container. Both are game-derived (work/).
    set(F360_V4X "/opt/journey360-xsdk/deps/vulkan4xenon" CACHE PATH "vulkan4xenon checkout, built")
    set(F360_SHADERS "${F360_WORK}/shaders/console")
    target_sources(f360_rt PRIVATE "${PS3RECOMP_DIR}/libs/video/rsx_vulkan_backend.c"
        "${CMAKE_CURRENT_SOURCE_DIR}/platform/shader_pack_xsdk.c")
    # journey360: the pack and the bundle only where a PC build made them (forever360's way); Journey has none, so
    # by default every program is compiled on the console (below) and vulkan4xenon runs xost on its SPIR-V.
    if(EXISTS "${F360_SHADERS}/f360_shader_pack.c")
        target_sources(f360_rt PRIVATE "${F360_SHADERS}/f360_shader_pack.c")
        set_property(SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/platform/shader_pack_xsdk.c" APPEND PROPERTY
            COMPILE_DEFINITIONS J360_HAVE_PACK=1)
    endif()
    if(EXISTS "${F360_SHADERS}/f360_bundle.c")
        target_sources(f360_rt PRIVATE "${F360_SHADERS}/f360_bundle.c")
        set_property(SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/platform/shader_pack_xsdk.c" APPEND PROPERTY
            COMPILE_DEFINITIONS J360_HAVE_BUNDLE=1)
    endif()
    # journey360: glslang (HLSL) and SPIRV-Tools' optimiser built for xsdk (tools/xsdk/build_glslang.sh): ps3recomp's
    # rsx_shader_spirv.cpp under other names, which shader_pack_xsdk.c calls for each program the pack lacks.
    set(F360_GLSLANG "/opt/journey360-xsdk/glslang-xsdk" CACHE PATH "glslang + SPIRV-Tools built for xsdk")
    if(EXISTS "${F360_GLSLANG}/lib/libglslang.a")
        set(_j360_spv "${PS3RECOMP_DIR}/libs/video/rsx_shader_spirv.cpp")
        target_sources(f360_rt PRIVATE "${_j360_spv}")
        set_property(SOURCE "${_j360_spv}" APPEND PROPERTY COMPILE_DEFINITIONS PS3RECOMP_HAVE_SPIRV_TRANSLATION=1
            rsx_hlsl_to_spirv=j360_glslang_to_spirv rsx_hlsl_to_spirv_available=j360_glslang_available
            rsx_hlsl_to_spirv_set_xenos=j360_glslang_set_xenos rsx_hlsl_to_spirv_cache_stats=j360_glslang_cache_stats
            rsx_hlsl_to_spirv_cache_reset=j360_glslang_cache_reset)
        set_property(SOURCE "${_j360_spv}" APPEND PROPERTY INCLUDE_DIRECTORIES "${F360_GLSLANG}/include")
        set_property(SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/platform/shader_pack_xsdk.c" APPEND PROPERTY
            COMPILE_DEFINITIONS J360_GLSLANG=1)
        file(GLOB _j360_gl_libs "${F360_GLSLANG}/lib/*.a")
        target_link_libraries(f360_rt PUBLIC -Wl,--start-group ${_j360_gl_libs} -Wl,--end-group)
        message(STATUS "glslang for the console: ${_j360_gl_libs}")
    else()
        message(WARNING "no glslang for xsdk in ${F360_GLSLANG}: programs the shader pack lacks draw nothing")
    endif()
    target_include_directories(f360_rt PUBLIC "${F360_V4X}/include" "${F360_V4X}/third_party/vulkan-headers/include")
    # build_console.sh sets it to a V4X_PROFILE=1 build (build-profile/) when run with V4X_PROFILE=1: vulkan4xenon then
    # logs its submit's stages, the GPU's time and its waits every 10 s.
    set(F360_V4X_LIB "${F360_V4X}/build/libvulkan4xenon.a" CACHE FILEPATH "the vulkan4xenon library linked")
    target_link_libraries(f360_rt PUBLIC "${F360_V4X_LIB}")
endif()
# Guest memory is identity-mapped (vm_base = 0): never let the compiler assume a vm_base + x pointer isn't null.
target_compile_options(f360_rt PUBLIC -fno-delete-null-pointer-checks)

# ps3recomp's scaffold files that aren't about running lifted code: the HLE dispatcher, the file system glue and
# the boot-critical C runtime. They include ppu_recomp.h, which tools/rehost_header.py writes (work/rehost).
set(F360_SCAFFOLD_REUSED
    "${PS3RECOMP_DIR}/runtime/ppu/ppu_hle.cpp"
    "${PS3RECOMP_DIR}/runtime/ppu/ppu_fs.cpp"
    "${PS3RECOMP_DIR}/runtime/ppu/ppu_sysprx.cpp")
set(F360_HLE_NIDS "${CMAKE_BINARY_DIR}/ppu_hle_nids.cpp")
find_package(Python3 COMPONENTS Interpreter REQUIRED)
add_custom_command(OUTPUT "${F360_HLE_NIDS}"
    COMMAND "${Python3_EXECUTABLE}" "${PS3RECOMP_DIR}/tools/gen_hle_nids.py" --out "${F360_HLE_NIDS}" --all
    # The table names every exported HLE function: it is stale the moment a library gains or renames one.
    DEPENDS "${PS3RECOMP_DIR}/tools/gen_hle_nids.py" ${RT_SOURCES} COMMENT "Generating the HLE NID table")

# The game's lifted SPU code (game-derived, from work/): the embedded SPU programs (work/spu_elf, ps3recomp's
# PORT_SPU_INPUTS output) and the SPURS jobs (work/spu_jobs, tools/lift_spu_jobs.py). Each image goes through
# tools/spu_lane_rewrite.py so its halfword and byte lane indexing is right on a big-endian host.
# journey360: J360_SPU_SCALAR (tools/xsdk/spu_scalar.py): the jobs' addresses, conditions, integers and single floats in
# the integer and float units instead of lane 0 of vector registers, whose way to an address is a load-hit-store
option(J360_SPU_SCALAR "the lifted SPU jobs' scalar work as scalar code" ON)
file(GLOB F360_SPU_IMAGES "${F360_WORK}/spu_elf/*/spu_recomp.c" "${F360_WORK}/spu_jobs/lifted/*/spu_recomp.c")
set(F360_SPU_SOURCES "")
foreach(_s IN LISTS F360_SPU_IMAGES)
    get_filename_component(_d "${_s}" DIRECTORY)
    get_filename_component(_n "${_d}" NAME)
    set(_o "${CMAKE_BINARY_DIR}/spu/${_n}/spu_recomp.c")
    if(J360_SPU_SCALAR AND _n MATCHES "^jjob_" AND EXISTS "${F360_WORK}/spu_jobs/images/${_n}.elf")
        add_custom_command(OUTPUT "${_o}"
            COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_BINARY_DIR}/spu/${_n}"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_d}/spu_recomp.h" "${CMAKE_BINARY_DIR}/spu/${_n}/spu_recomp.h"
            COMMAND "${Python3_EXECUTABLE}" -I "${F360_ROOT}/tools/xsdk/spu_scalar.py" "${_s}" "${_o}.scalar"
                --elf "${F360_WORK}/spu_jobs/images/${_n}.elf"
            COMMAND "${Python3_EXECUTABLE}" -I "${F360_ROOT}/tools/spu_lane_rewrite.py" "${_o}.scalar" "${_o}"
            COMMAND "${Python3_EXECUTABLE}" -I "${F360_ROOT}/tools/xsdk/job_loops.py" "${_o}"
            DEPENDS "${_s}" "${F360_ROOT}/tools/spu_lane_rewrite.py" "${F360_ROOT}/tools/xsdk/spu_scalar.py"
                    "${F360_ROOT}/tools/xsdk/job_loops.py")
        list(APPEND J360_SPU_SCALAR_IMAGES "${_n}")
    else()
        add_custom_command(OUTPUT "${_o}"
            COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_BINARY_DIR}/spu/${_n}"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_d}/spu_recomp.h" "${CMAKE_BINARY_DIR}/spu/${_n}/spu_recomp.h"
            COMMAND "${Python3_EXECUTABLE}" -I "${F360_ROOT}/tools/spu_lane_rewrite.py" "${_s}" "${_o}"
            DEPENDS "${_s}" "${F360_ROOT}/tools/spu_lane_rewrite.py")
    endif()
    list(APPEND F360_SPU_SOURCES "${_o}")
endforeach()
foreach(_r "${F360_WORK}/spu_elf/spu_workloads.c" "${F360_WORK}/spu_jobs/spu_jobs.c")
    if(EXISTS "${_r}")
        list(APPEND F360_SPU_SOURCES "${_r}")
    endif()
endforeach()
list(LENGTH F360_SPU_IMAGES _nspu)
list(LENGTH J360_SPU_SCALAR_IMAGES _nscalar)
message(STATUS "lifted SPU images: ${_nspu}, through spu_scalar.py: ${_nscalar}")
if(J360_SPU_SCALAR)
    file(GLOB _jjobs "${F360_WORK}/spu_jobs/lifted/jjob_*")
    list(LENGTH _jjobs _njjobs)
    if(_nscalar LESS _njjobs)   # prepared for the scalar pass (tools/xsdk/prepare_jobs.sh), they are slow without it
        message(WARNING "spu_scalar.py takes ${_nscalar} of ${_njjobs} job images: work/spu_jobs/images lacks the others")
    endif()
endif()
set_source_files_properties(${F360_SPU_SOURCES} PROPERTIES COMPILE_OPTIONS "-O2;-w;-fno-strict-aliasing;-fwrapv")
# hw25: the lifted SPU code's floats as the host's IEEE floats (spu_helpers_vmx.h SPU_VMX_APPROX_FLOAT), as RPCS3 runs
# SPU code by default: one or two VMX instructions an op instead of the exact SPU forms' 10-25 and a branch. The jobs
# each frame waits for (images 2, 7, 8) and the sound engine are full of them. work/vmx/spu_vmxa_test.c: within 1 ulp
# of the exact forms, 2 for a reciprocal square root step. -DF360_SPU_EXACT_FLOAT=ON builds the exact forms.
option(F360_SPU_EXACT_FLOAT "lifted SPU code with the SPU's exact float rounding" OFF)
# hw43b: the lifted SPU code's doubles as the host's (spu_helpers_vmx.h SPU_VMX_APPROX_DOUBLE): the sound engine's
# double routines without five FPU compares and branches a lane. work/vmx/spu_dpa_test.c. ON: the exact forms.
option(F360_SPU_EXACT_DOUBLE "lifted SPU code with the SPU's exact double NaN and denormal handling" OFF)
# hw41: F360_SPU_PREF_CHECK=ON (the ppc64 test host): every preferred-word shadow of the lifted code (tools/spu_lifter.py)
# checked against its register where it is used ([spu-pref] MISMATCH lines). build_console.sh passes the environment's.
option(F360_SPU_PREF_CHECK "check the lifted SPU code's preferred-word shadows (a test)" OFF)
set(_f360_spu_defs "")
if(NOT F360_SPU_EXACT_FLOAT)
    list(APPEND _f360_spu_defs "SPU_VMX_APPROX_FLOAT=1")
endif()
if(NOT F360_SPU_EXACT_DOUBLE)
    list(APPEND _f360_spu_defs "SPU_VMX_APPROX_DOUBLE=1")
endif()
if(F360_SPU_PREF_CHECK)
    list(APPEND _f360_spu_defs "SPU_PREF_CHECK")
endif()
# journey360: the quadwords of a job's image that spu_scalar.py takes for constants, compared where they are used
# ([spu] KCHECK lines; a test)
option(J360_XENON_EST "test host: estimate instructions as coarse as the Xenon's" OFF)
if(J360_XENON_EST)
    list(APPEND _f360_spu_defs "J360_XENON_EST")
endif()
option(J360_SPU_KCHECK "check the constants of the scalar SPU jobs" OFF)
if(J360_SPU_KCHECK)
    list(APPEND _f360_spu_defs "J360_SPU_KCHECK")
endif()
if(_f360_spu_defs)
    set_source_files_properties(${F360_SPU_SOURCES} PROPERTIES COMPILE_DEFINITIONS "${_f360_spu_defs}")
endif()
# journey360: J360_SPU_EXACT_JOBS=<image dir>;... (such as jjob_00594280): those lifted images with the SPU's exact
# float forms, the rest as above -- to test whether a job's results depend on the approximate floats.
set(J360_SPU_EXACT_JOBS "" CACHE STRING "lifted SPU images built with the exact float forms")
if(J360_SPU_EXACT_JOBS)
    set(_j360_exact_defs ${_f360_spu_defs})
    list(REMOVE_ITEM _j360_exact_defs "SPU_VMX_APPROX_FLOAT=1")
    foreach(_src ${F360_SPU_SOURCES})
        foreach(_job ${J360_SPU_EXACT_JOBS})
            if(_src MATCHES "/${_job}/")
                set_source_files_properties(${_src} PROPERTIES COMPILE_DEFINITIONS "${_j360_exact_defs}")
                message(STATUS "exact SPU floats: ${_src}")
            endif()
        endforeach()
    endforeach()
endif()
# journey360: J360_SPU_SATURATE_JOBS=<image dir>;...: those lifted images with the approximate float forms clamped to
# +-FLT_MAX as the SPU saturates (rehost/j360_spu_saturate.h, force-included): x/0 then gives the largest float, not
# inf and then NaN, at about the approximate forms' cost.
set(J360_SPU_SATURATE_JOBS "" CACHE STRING "lifted SPU images built with saturating approximate floats")
if(J360_SPU_SATURATE_JOBS AND NOT F360_SPU_EXACT_FLOAT)
    foreach(_src ${F360_SPU_SOURCES})
        foreach(_job ${J360_SPU_SATURATE_JOBS})
            if(_src MATCHES "/${_job}/")
                set_property(SOURCE ${_src} APPEND PROPERTY COMPILE_OPTIONS
                             "-include" "${CMAKE_CURRENT_SOURCE_DIR}/rehost/j360_spu_saturate.h")
                set_property(SOURCE ${_src} APPEND PROPERTY OBJECT_DEPENDS
                             "${CMAKE_CURRENT_SOURCE_DIR}/rehost/j360_spu_saturate.h")
                message(STATUS "saturating SPU floats: ${_src}")
            endif()
        endforeach()
    endforeach()
endif()

# The re-hosted game: the core, the platform layer and its thunks, the reused scaffold files and the NID table.
if(F360_PLATFORM STREQUAL "linux64")
    # journey360: platform/capture_linux64.c, the draw engine for a capture (RSX_REPLAY_CAPTURE)
    set(F360_PLATFORM_SOURCES platform/rehost_linux64.c platform/capture_linux64.c platform/j360_jobrec.c
        rehost/rehost_linux64.S)
    set_source_files_properties(platform/capture_linux64.c PROPERTIES
        INCLUDE_DIRECTORIES "${PS3RECOMP_DIR}/libs/video;${PS3RECOMP_DIR}/include")
else()
    set(F360_PLATFORM_SOURCES platform/rehost_xsdk.c platform/f360_watch.c rehost/rehost_xsdk.S)
endif()
# journey360 (round 12): the jobs written for the Xenon (native/j360_native.h)
file(GLOB J360_NATIVE_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/native/*.c")
set_source_files_properties(${J360_NATIVE_SOURCES} PROPERTIES COMPILE_OPTIONS
    "-O3;-fno-strict-aliasing;-fno-math-errno;-fno-trapping-math;-Wall;-Wno-unused-parameter;-Wno-unknown-pragmas")
add_executable(f360 platform/j360_spu_tables.c platform/j360_sched.c ${J360_NATIVE_SOURCES} rehost/rehost_main.c rehost/rehost.c rehost/rehost_glue.c rehost/j360_hle.c rehost/j360_pager.c ${F360_PLATFORM_SOURCES}
    ${F360_SCAFFOLD_REUSED} "${F360_HLE_NIDS}" ${F360_SPU_SOURCES})
target_include_directories(f360 PRIVATE "${F360_WORK}/rehost" rehost)
if(F360_PLATFORM STREQUAL "linux64")
    target_link_libraries(f360 PRIVATE f360_rt pthread m)
else()
    target_link_libraries(f360 PRIVATE f360_rt)
    # journey360 (2026-12-17): newlib's big blocks through platform/rehost_xsdk.c's logger (the second console boot ran
    # out of memory at the title with 25 MB of them, whose owners its log didn't say)
    target_link_options(f360 PRIVATE -Wl,--wrap=__xsdk_heap_map -Wl,--wrap=xsdk_gpu_alloc -Wl,--wrap=xsdk_gpu_free
        -Wl,--wrap=xsdk_thread_create -Wl,--wrap=xsdk_thread_create_on)
    set_source_files_properties(rehost/rehost_xsdk.S PROPERTIES COMPILE_OPTIONS "-Wa,-mregnames")
    xsdk_add_xex(f360)
    # journey360: the console build's file is default.xex, the name it has beside the data. xsdk_add_xex names it after
    # the target (f360, the name of the forever360 tree this one comes from); renaming the target would move every
    # object and rebuild the lifted SPU code, so the XEX is renamed once written.
    add_custom_command(TARGET f360 POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E rename "$<TARGET_FILE_DIR:f360>/f360.xex" "$<TARGET_FILE_DIR:f360>/default.xex"
        VERBATIM)
endif()
target_compile_options(f360 PRIVATE -w -O2)
if(F360_PLATFORM STREQUAL "linux64")
    # Static, and linked below 2 GB: the thunks reach every symbol with lis/addi, and descriptors hold 32-bit code
    # words. 0x40000000 is clear of the guest regions (rehost_main.c).
    target_link_options(f360 PRIVATE -static -Wl,-Ttext-segment=0x40000000)
endif()

# Unresolved-symbol census of the runtime without the re-hosted image (linux64 only; xsdk links f360 itself).
if(F360_PLATFORM STREQUAL "linux64")
    add_executable(f360_link_probe rehost/link_probe.c ${F360_SCAFFOLD_REUSED} "${F360_HLE_NIDS}")
    target_include_directories(f360_link_probe PRIVATE "${F360_WORK}/rehost")
    target_link_libraries(f360_link_probe PRIVATE f360_rt pthread m)
    target_compile_options(f360_link_probe PRIVATE -w)
    target_link_options(f360_link_probe PRIVATE -Wl,--unresolved-symbols=report-all -Wl,--warn-unresolved-symbols)
endif()
