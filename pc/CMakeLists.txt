cmake_minimum_required(VERSION 3.20)
# forever360's PC reference build (docs/PLAN.md, M2): Katamari Forever's lifted EBOOT on ps3recomp's runtime.
# Started from ps3recomp's templates/project (MIT); the lifted code comes from the user's own EBOOT and is never
# committed. Changes from the template are marked "forever360".
project(forever360_pc
    VERSION 0.1.0
    LANGUAGES C CXX
    DESCRIPTION "Katamari Forever PC reference build (ps3recomp)"
)

# ---------------------------------------------------------------------------
# Standards
# ---------------------------------------------------------------------------
set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Prefer Ninja if available
if(NOT CMAKE_GENERATOR MATCHES "Ninja" AND NOT DEFINED ENV{CMAKE_GENERATOR})
    message(STATUS "Tip: use -G Ninja for faster builds")
endif()

# ---------------------------------------------------------------------------
# The two directories this project is built from
# ---------------------------------------------------------------------------
# PS3RECOMP_DIR is the toolkit checkout: include/, runtime/, libs/, tools/.
# RECOMP_DIR is where the lifter's output for THIS game lives. They are
# separate on purpose -- a port keeps its generated code in its own tree and
# points at whatever toolkit checkout it is building against:
#
#   cmake -B build -G Ninja \
#         -DPS3RECOMP_DIR=/path/to/ps3recomp \
#         -DRECOMP_DIR=/path/to/my_game/recompiled
#
if(NOT DEFINED PS3RECOMP_DIR)
    # forever360: the checkout in deps/ (with tools/ps3recomp/patches applied).
    get_filename_component(PS3RECOMP_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../deps/ps3recomp" ABSOLUTE)
endif()
get_filename_component(PS3RECOMP_DIR "${PS3RECOMP_DIR}" ABSOLUTE)

# forever360: tools/lift_ppu.ps1 writes the lift to work/lift.
set(RECOMP_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../work/lift" CACHE PATH
    "Directory holding the lifter's output: ppu_recomp.h and the lifted sources")
get_filename_component(RECOMP_DIR "${RECOMP_DIR}" ABSOLUTE)

message(STATUS "ps3recomp SDK:   ${PS3RECOMP_DIR}")
message(STATUS "Lifted output:   ${RECOMP_DIR}")

if(NOT EXISTS "${RECOMP_DIR}/ppu_recomp.h")
    message(FATAL_ERROR
        "No ppu_recomp.h in ${RECOMP_DIR}.\n"
        "That header and the lifted sources beside it are what "
        "tools/ppu_lifter.py writes. Run the lifter, drop its output there, "
        "or point -DRECOMP_DIR= at wherever it already is.")
endif()

# The lifted translation units. A game's lift is hundreds of generated files,
# so they are globbed rather than listed; re-run CMake after a fresh lift.
file(GLOB RECOMP_SOURCES CONFIGURE_DEPENDS
    "${RECOMP_DIR}/*.c"
    "${RECOMP_DIR}/*.cpp"
)
if(NOT RECOMP_SOURCES)
    message(FATAL_ERROR
        "${RECOMP_DIR} has a ppu_recomp.h but no .c or .cpp beside it. The "
        "lifted functions and the function table live in those; without them "
        "there is nothing to run.")
endif()
list(LENGTH RECOMP_SOURCES RECOMP_SOURCE_COUNT)
message(STATUS "Lifted sources:  ${RECOMP_SOURCE_COUNT} file(s)")

# ---------------------------------------------------------------------------
# ps3recomp runtime library
# ---------------------------------------------------------------------------
# Built from source as a subdirectory rather than imported as a prebuilt
# archive. A static library carries none of its own link requirements, so an
# imported one arrives without SDL2, pthreads, the Metal frameworks or the
# Winsock/XInput imports -- the link then fails on every platform for a
# different reason. add_subdirectory hands all of that over with the target.
# forever360: the Vulkan backend beside D3D12 (F360_RSX=vulkan at run time), the PC reference for the console's
# renderer: Vulkan headers and glslang from deps (tools\build_glslang_pc.cmd).
option(F360_RSX_VULKAN "Build ps3recomp's Vulkan backend beside D3D12" ON)
if(F360_RSX_VULKAN)
    set(PS3RECOMP_RSX_VULKAN ON CACHE BOOL "" FORCE)
    set(PS3RECOMP_VULKAN_INCLUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../deps/Vulkan-Headers/include" CACHE PATH "" FORCE)
    list(APPEND CMAKE_PREFIX_PATH "${CMAKE_CURRENT_SOURCE_DIR}/../deps/glslang-install")
endif()
add_subdirectory("${PS3RECOMP_DIR}" "${CMAKE_BINARY_DIR}/ps3recomp_sdk"
                 EXCLUDE_FROM_ALL)
if(F360_RSX_VULKAN)
    set_property(SOURCE main.cpp APPEND PROPERTY COMPILE_DEFINITIONS F360_RSX_VULKAN)
endif()

# ---------------------------------------------------------------------------
# The HLE NID table
# ---------------------------------------------------------------------------
# Maps each firmware import NID onto the handler in the runtime that answers
# it. A port may keep a hand-curated one beside its lift; otherwise generate
# the canonical every-module table, which is what the toolkit's own boot
# harness uses.
if(EXISTS "${RECOMP_DIR}/ppu_hle_nids.cpp")
    set(HLE_NID_TABLE "${RECOMP_DIR}/ppu_hle_nids.cpp")
    message(STATUS "HLE NID table:   ${HLE_NID_TABLE}")
else()
    find_package(Python3 COMPONENTS Interpreter REQUIRED)
    set(HLE_NID_TABLE "${CMAKE_CURRENT_BINARY_DIR}/ppu_hle_nids.cpp")
    # The generator discovers handlers from library definitions. Rebuild when
    # an existing module changes, and reconfigure when a new module is added.
    file(GLOB_RECURSE HLE_NID_SOURCES CONFIGURE_DEPENDS
        "${PS3RECOMP_DIR}/libs/*.c")
    # A removed input cannot make the output older than a remaining dependency.
    # Track the list itself so deletions also remove stale handler references.
    set(HLE_NID_SOURCE_LIST "${CMAKE_CURRENT_BINARY_DIR}/hle_nid_sources.txt")
    file(GENERATE OUTPUT "${HLE_NID_SOURCE_LIST}" CONTENT "${HLE_NID_SOURCES}\n")
    add_custom_command(
        OUTPUT "${HLE_NID_TABLE}"
        COMMAND "${Python3_EXECUTABLE}"
                "${PS3RECOMP_DIR}/tools/gen_hle_nids.py"
                --out "${HLE_NID_TABLE}" --all
        DEPENDS "${PS3RECOMP_DIR}/tools/gen_hle_nids.py"
                "${PS3RECOMP_DIR}/tools/nid_database.py"
                ${HLE_NID_SOURCES} "${HLE_NID_SOURCE_LIST}"
        COMMENT "Generating the HLE NID -> handler table")
    message(STATUS "HLE NID table:   generated (every module)")
endif()

# ---------------------------------------------------------------------------
# The game executable
# ---------------------------------------------------------------------------
# The PPU boot scaffold is compiled here rather than taken from the runtime
# library: every one of these files #includes the lifter's per-game
# ppu_recomp.h, so they can only be built against a particular lift.
set(PS3RECOMP_SCAFFOLD
    "${PS3RECOMP_DIR}/runtime/ppu/ppu_loader.cpp"
    "${PS3RECOMP_DIR}/runtime/ppu/ppu_hle.cpp"
    "${PS3RECOMP_DIR}/runtime/ppu/ppu_fs.cpp"
    "${PS3RECOMP_DIR}/runtime/ppu/ppu_sysprx.cpp"
)

# ---------------------------------------------------------------------------
# Lifted SPU images (optional)
# ---------------------------------------------------------------------------
# A title that runs SPU work gets its images lifted into <SPU_DIR>/<image>/ by
# tools/spu_lifter.py, with a registration TU generated by
# tools/build_spu_workloads.py. cellSpurs dispatches them by content
# fingerprint, so the generated table is keyed to the images THIS build ships:
# a table generated from another release registers signatures that can never
# match, which is worse than shipping none. Both the table and the job-module
# registry self-register from constructors and are therefore optional -- a tree
# that has not lifted its SPU images yet configures and links without them.
set(SPU_DIR "${CMAKE_CURRENT_SOURCE_DIR}/spu" CACHE PATH
    "Directory holding the lifted SPU images (<SPU_DIR>/<image>/spu_recomp.c)")
option(PORT_ENABLE_SPU "Compile and register the title's lifted SPU images" ON)

set(PORT_SPU_INPUTS "" CACHE STRING
    "Input files to scan for all embedded SPU ELF programs (semicolon-separated decrypted ELF/PRX/data paths)")
set(SPU_SOURCES "")
if(PORT_ENABLE_SPU AND PORT_SPU_INPUTS)
    include("${PS3RECOMP_DIR}/cmake/PS3RecompSPU.cmake")
    # forever360 (hw21): the sound engine task's allocator (LS 0x14E20) and its DSP modules, a table of tag and entry
    # at LS 0x1AC60 (COMP DLAY DPL2 LHPF MIX MONO MUX PTCH VOLP REVB), all called through pointers the function finder
    # can't follow: unlifted, every call ran in the SPU interpreter (`[spu-smc] microstep ... handing to the
    # interpreter`), and the sound engine's thread worked 9.6 s of every 10 s.
    # hw21: and merged chunks (one C function per run of chunks, gotos between them, not a trampoline at every branch;
    # tools/lift_spu_jobs.py lifts the jobs the same way).
    set(PS3RECOMP_SPU_MERGE_CHUNKS ON)
    set(PS3RECOMP_SPU_EXTRA_FUNCS
        "spu_8b9c69a04641ce1b99867f5c51a48ce5800415a63482433f5f70f9fd7a748cef=0x14E20,0x7D70,0x8800,0x8B88,0x8D98,0x8E98,0x8EF8,0x8F78,0x8FF0,0x91F8,0x93C8")
    ps3recomp_generate_spu("${CMAKE_CURRENT_BINARY_DIR}/generated_spu" ${PORT_SPU_INPUTS})
    list(APPEND SPU_SOURCES ${SPU_GENERATED_SOURCES}
         "${PS3RECOMP_DIR}/runtime/spu/spu_dispatch_mt.c")
elseif(PORT_ENABLE_SPU)
    file(GLOB SPU_LIFTED CONFIGURE_DEPENDS "${SPU_DIR}/*/spu_recomp.c")
    if(SPU_LIFTED)
        list(LENGTH SPU_LIFTED SPU_IMAGE_COUNT)
        message(STATUS "Lifted SPU:      ${SPU_IMAGE_COUNT} image(s)")
        # The musttail indirect-branch fast path. Excluded from the runtime
        # library on purpose (see the SDK root CMakeLists): it must be built
        # here, by clang, or the tail call degrades to a plain call and a guest
        # loop that branches indirectly walks the thread stack off its guard
        # page a few thousand iterations in.
        list(APPEND SPU_SOURCES ${SPU_LIFTED}
             "${PS3RECOMP_DIR}/runtime/spu/spu_dispatch_mt.c")
        # Generated beside the lift; each is present only once its generator
        # has been run, so each is included only if it is actually here.
        foreach(gen IN ITEMS spu_workloads.c jobmods_register.c taskset_policy_bytes.c)
            if(EXISTS "${SPU_DIR}/${gen}")
                list(APPEND SPU_SOURCES "${SPU_DIR}/${gen}")
            else()
                message(STATUS "  (no ${gen} -- not registered)")
            endif()
        endforeach()
    else()
        message(STATUS "Lifted SPU:      none found in ${SPU_DIR}")
    endif()
endif()

# forever360: the game's SPURS job binaries, which PORT_SPU_INPUTS doesn't find (raw images, not ELFs):
# tools/lift_spu_jobs.py lifts them into work/spu_jobs and registers them by their raw-binary fingerprint.
set(F360_SPU_JOBS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../work/spu_jobs" CACHE PATH
    "tools/lift_spu_jobs.py output: lifted/<job>/spu_recomp.c and spu_jobs.c")
file(GLOB F360_JOB_SOURCES CONFIGURE_DEPENDS "${F360_SPU_JOBS_DIR}/lifted/*/spu_recomp.c")
if(PORT_ENABLE_SPU AND F360_JOB_SOURCES AND EXISTS "${F360_SPU_JOBS_DIR}/spu_jobs.c")
    list(LENGTH F360_JOB_SOURCES _njobs)
    message(STATUS "SPURS jobs:      ${_njobs} lifted (${F360_SPU_JOBS_DIR})")
    list(APPEND SPU_SOURCES ${F360_JOB_SOURCES} "${F360_SPU_JOBS_DIR}/spu_jobs.c")
    # hw56b: native versions of the jobs' hottest lifted functions (tools/native_jobs.py renames those it replaces)
    list(APPEND SPU_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/../console/native/f360_native_jobs.c")
    if(NOT "${PS3RECOMP_DIR}/runtime/spu/spu_dispatch_mt.c" IN_LIST SPU_SOURCES)
        list(APPEND SPU_SOURCES "${PS3RECOMP_DIR}/runtime/spu/spu_dispatch_mt.c")
    endif()
else()
    message(STATUS "SPURS jobs:      none (run tools/lift_spu_jobs.py)")
endif()

add_executable(${PROJECT_NAME}
    main.cpp
    stubs.cpp
    ${PS3RECOMP_SCAFFOLD}
    ${HLE_NID_TABLE}
    ${SPU_SOURCES}
)

# forever360: the lifted TUs go in an object library of their own so they can have a job pool. Each is ~35 MB of
# C++ and clang-cl needs several GB for one, so at most three compile at a time whatever -j the build runs with.
set_property(GLOBAL APPEND PROPERTY JOB_POOLS lifted=3)
# F360_ENTRY_CHECK (debug, own build directory): every lifted function calls f360_entry_check on entry
# (tools/instrument_lift.py makes the copies; pc/main.cpp checks r2 against the game's two TOCs).
option(F360_ENTRY_CHECK "Check r2 on every lifted function entry (slow; debugging only)" OFF)
if(F360_ENTRY_CHECK)
    find_package(Python3 COMPONENTS Interpreter REQUIRED)
    set(_instrumented "")
    file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/gen/entry_check")
    foreach(_s IN LISTS RECOMP_SOURCES)
        get_filename_component(_n "${_s}" NAME)
        set(_o "${CMAKE_BINARY_DIR}/gen/entry_check/${_n}")
        add_custom_command(OUTPUT "${_o}"
            COMMAND "${Python3_EXECUTABLE}" -I "${CMAKE_CURRENT_SOURCE_DIR}/../tools/instrument_lift.py" "${_s}" "${_o}"
            DEPENDS "${_s}" "${CMAKE_CURRENT_SOURCE_DIR}/../tools/instrument_lift.py"
            COMMENT "Instrumenting ${_n}")
        list(APPEND _instrumented "${_o}")
    endforeach()
    set(RECOMP_SOURCES ${_instrumented})
    add_compile_definitions(F360_ENTRY_CHECK)
endif()
add_library(forever360_lifted OBJECT ${RECOMP_SOURCES})
set_target_properties(forever360_lifted PROPERTIES JOB_POOL_COMPILE lifted)
target_link_libraries(${PROJECT_NAME} PRIVATE forever360_lifted)

# The lifted SPU sources use bare #include "spu_context.h". Scope that include
# directory (and their flags) to those TUs alone: adding it to the whole target
# changes the compile command of every lifted PPU TU, and those are large enough
# that the needless rebuild is measured in tens of minutes.
#   SPU_USE_DISPATCH_MT -- route SPU_IB_DISPATCH through the musttail path.
#   -O2                 -- the target-wide -O1 exists for the huge PPU TUs; the
#                          SPU sources are small and decode-hot, so they get
#                          full optimization. The last -O on the line wins.
#   F360_PC_APPROX_FLOAT (hw25) -- the console's approximate SPU floats (spu_helpers.h SPU_PC_APPROX_FLOAT), to watch
#                          the game with them; only the SPU sources rebuild. tools\build_pc.cmd approx turns it on,
#                          the plain build off.
option(F360_PC_APPROX_FLOAT "lifted SPU code with the console's approximate floats (a test)" OFF)
#   F360_PC_PREF_CHECK (hw41) -- each preferred-word shadow (tools/spu_lifter.py) checked against its register where
#                          the lifted code uses it ([spu-pref] MISMATCH lines); tools\build_pc.cmd prefcheck.
option(F360_PC_PREF_CHECK "check the lifted SPU code's preferred-word shadows (a test)" OFF)
if(SPU_SOURCES)
    set(_spu_defs SPU_USE_DISPATCH_MT)
    if(F360_PC_APPROX_FLOAT)
        list(APPEND _spu_defs SPU_PC_APPROX_FLOAT)
    endif()
    if(F360_PC_PREF_CHECK)
        list(APPEND _spu_defs SPU_PREF_CHECK)
    endif()
    set_source_files_properties(${SPU_SOURCES} PROPERTIES
        INCLUDE_DIRECTORIES "${PS3RECOMP_DIR}/runtime/spu"
        COMPILE_DEFINITIONS "${_spu_defs}")
    if(NOT MSVC OR CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        set_source_files_properties(${SPU_SOURCES} PROPERTIES COMPILE_OPTIONS "-O2")
    endif()
endif()

# app.rc carries the icon, the version block and the manifest, and needs a
# resource compiler. Listing it as a source on a host that has none is not a
# link error, it is a "no rule to make" for a file nothing can consume.
if(WIN32 AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/app.rc")
    target_sources(${PROJECT_NAME} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/app.rc")
endif()

set(PORT_INCLUDE_DIRS
    "${RECOMP_DIR}"                            # the generated ppu_recomp.h
    "${PS3RECOMP_DIR}/include"
    "${PS3RECOMP_DIR}/runtime/ppu"
    "${PS3RECOMP_DIR}/runtime/spu"
    "${PS3RECOMP_DIR}/runtime/memory"
    "${PS3RECOMP_DIR}/runtime/syscalls"
    "${PS3RECOMP_DIR}/runtime/platform"        # win32_compat.h and friends
    "${PS3RECOMP_DIR}/libs/video"
    "${CMAKE_CURRENT_SOURCE_DIR}"
)
target_include_directories(${PROJECT_NAME} PRIVATE ${PORT_INCLUDE_DIRS})
target_include_directories(forever360_lifted PRIVATE ${PORT_INCLUDE_DIRS})

target_link_libraries(${PROJECT_NAME} PRIVATE
    ps3recomp_runtime
)
# The lifted code sees the runtime's usage requirements (its definitions and includes) as the executable does.
target_link_libraries(forever360_lifted PRIVATE ps3recomp_runtime)
# forever360's runtime behaviour switches (tools/ps3recomp/patches): firmware's CBRESULT for a savedata callback that
# reports an error (0004-savedata-cbresult.patch).
target_compile_definitions(ps3recomp_runtime PRIVATE F360_SAVEDATA_FIRMWARE_CBRESULT)

# The runtime is C++, and on Apple also Objective-C. Letting CMake infer the
# link language from the generated C would leave the C++ standard library out.
set_target_properties(${PROJECT_NAME} PROPERTIES LINKER_LANGUAGE CXX)

# Windows system import libraries. dbghelp symbolizes crash-handler addresses
# against the PDB, user32 and gdi32 are what the backend's window and its GDI
# present are made of, and winmm is timeBeginPeriod. None of the four names
# anything a POSIX linker can find; the D3D12 backend's own imports come in
# through the #pragma comment(lib) in libs/video/rsx_d3d12_backend.c.
if(WIN32)
    target_link_libraries(${PROJECT_NAME} PRIVATE
        dbghelp
        user32
        gdi32
        winmm
    )
    # forever360: a map file names the function at each crash RVA (lifted ones are func_<guest address>), without
    # the multi-GB PDB full debug info for the lift would make.
    if(MSVC)
        target_link_options(${PROJECT_NAME} PRIVATE "/MAP:${CMAKE_BINARY_DIR}/${PROJECT_NAME}.map")
    endif()
endif()

# ---------------------------------------------------------------------------
# Compiler-specific flags
# ---------------------------------------------------------------------------
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(${PROJECT_NAME} PRIVATE
        -Wall -Wextra -Wno-unused-parameter
        -fno-strict-aliasing
        # The lift spells PPC arithmetic as signed C arithmetic, which must wrap;
        # without this, clang exploits overflow UB (e.g. folds "x*x < 0" to false).
        -fwrapv
        # The target-wide -O1 the SPU note above relies on, for a build whose
        # configuration sets no optimisation level (no CMAKE_BUILD_TYPE, or one
        # CMake has no defaults for). Without it every lifted PPU TU compiled at
        # -O0: each static inline helper (ppc_rlw64, vmx_w, vm_read32_inl) is a
        # real call that spills to the stack, and those calls were most of the
        # PPU thread's profile. -O1 keeps the huge TUs' build time sane. Debug
        # and the optimised configurations keep their own levels.
        $<$<NOT:$<CONFIG:Debug,Release,RelWithDebInfo,MinSizeRel>>:-O1>
    )
elseif(MSVC)
    target_compile_options(${PROJECT_NAME} PRIVATE
        /W3 /wd4100 /wd4244 /wd4267
        /Zc:__cplusplus         # report correct __cplusplus value
        # ppu_recomp.h defines PPU_FENCE, the lowering of the guest's
        # sync/lwsync/eieio/isync, and in C that is <stdatomic.h>. The lifter
        # writes C++ by default, but --single-file writes ppu_recomp.c, and a
        # port that took it would not compile without this. The runtime's own
        # build already carries the same flag for the same reason.
        /experimental:c11atomics
    )
    target_compile_definitions(${PROJECT_NAME} PRIVATE
        _CRT_SECURE_NO_WARNINGS
    )
endif()

# The lifted translation units are machine-generated and can run to hundreds of
# thousands of lines each, so they get their own flags:
#
#   - warnings off. They are about generated code and nobody will act on them,
#     and at this volume they bury the diagnostics that matter.
#   - no floating-point contraction. arm64 fuses a multiply and an add by
#     default; a PPC fmadd is spelt as one where the lifter means one.
#   - /bigobj on MSVC. A single lifted file routinely passes the 65,536-section
#     limit of the default object format.
if(MSVC)
    # forever360: with clang-cl, the flags ratchet-tod-recomp uses for its lift: wrapping signed arithmetic, no
    # contraction, no errno from math, no TLS guards on the lift's thread-locals, and x86-64-v3 (AVX2/FMA; the
    # reference PC is a Ryzen 5 5500).
    set(_recomp_opts "/w;/bigobj")
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        list(APPEND _recomp_opts "/Zc:tlsGuards-" "/clang:-fwrapv" "/clang:-fno-strict-aliasing"
             "-march=x86-64-v3" "/clang:-ffp-contract=off" "/clang:-fno-math-errno")
    endif()
    set_source_files_properties(${RECOMP_SOURCES} PROPERTIES COMPILE_OPTIONS "${_recomp_opts}")
else()
    set_source_files_properties(${RECOMP_SOURCES} PROPERTIES
        COMPILE_OPTIONS "-w;-ffp-contract=off")
endif()

# ---------------------------------------------------------------------------
# Install
# ---------------------------------------------------------------------------
install(TARGETS ${PROJECT_NAME} RUNTIME DESTINATION bin)

# ---------------------------------------------------------------------------
# The window launcher (macOS)
# ---------------------------------------------------------------------------
# A title that replaces its executable (sys_game_process_exitspawn, done by a
# port as an exec) loses its window with the old process image. The launcher
# holds the window for the whole session instead: it runs the port with
# PS3RECOMP_HOST_SURFACES set, the Metal backend renders into IOSurfaces it
# shares (libs/video/rsx_host_surface.h), and the image an exec brings up
# attaches to the same window again. One Objective-C file and no runtime
# library, so it builds in seconds:
#
#   ./MyGameRecomp_window [--title T] [--size WxH] -- ./MyGameRecomp <args>
if(APPLE)
    enable_language(OBJC)
    add_executable(${PROJECT_NAME}_window "${PS3RECOMP_DIR}/tools/host_window/host_window.m")
    target_include_directories(${PROJECT_NAME}_window PRIVATE "${PS3RECOMP_DIR}/libs/video")
    target_compile_definitions(${PROJECT_NAME}_window PRIVATE HOST_WINDOW_TITLE="${PROJECT_NAME}")
    target_compile_options(${PROJECT_NAME}_window PRIVATE -fobjc-arc -Wall -Wextra -Wno-unused-parameter)
    target_link_libraries(${PROJECT_NAME}_window PRIVATE
        "-framework AppKit" "-framework Metal" "-framework QuartzCore" "-framework IOSurface")
    install(TARGETS ${PROJECT_NAME}_window RUNTIME DESTINATION bin)
endif()
