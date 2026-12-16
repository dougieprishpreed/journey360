# forever360: tools/hlsl_cache (main.cpp): shader_misses.txt programs -> a PS3RECOMP_SPIRV_CACHE folder, through
# ps3recomp's rsx_shader_spirv.cpp and the PC build's glslang (deps/glslang-install). Built by tools/hlsl_cache/build.cmd.
cmake_minimum_required(VERSION 3.20)
project(hlsl_cache CXX)
set(CMAKE_CXX_STANDARD 17)
set(F360 "${CMAKE_CURRENT_SOURCE_DIR}/../..")
list(APPEND CMAKE_PREFIX_PATH "${F360}/deps/glslang-install")
find_package(glslang CONFIG REQUIRED)
add_executable(hlsl_cache main.cpp "${F360}/deps/ps3recomp/libs/video/rsx_shader_spirv.cpp")
target_include_directories(hlsl_cache PRIVATE "${F360}/deps/ps3recomp/libs/video" "${F360}/deps/ps3recomp/include"
                           "${F360}/deps/ps3recomp")
target_compile_definitions(hlsl_cache PRIVATE PS3RECOMP_HAVE_SPIRV_TRANSLATION=1 _CRT_SECURE_NO_WARNINGS)
target_link_libraries(hlsl_cache PRIVATE glslang::glslang glslang::SPIRV)
if(TARGET glslang::glslang-default-resource-limits)
    target_link_libraries(hlsl_cache PRIVATE glslang::glslang-default-resource-limits)
endif()
