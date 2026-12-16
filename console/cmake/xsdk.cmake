# journey360 console: xsdk (32-bit mode Xenon, the console's calling convention). Wraps xsdk's own toolchain file
# (journey360's checkout, with tools/xsdk/patches applied) over the shared toolchain, which stays read only.
set(F360_PLATFORM xsdk)
set(XSDK_TOOLCHAIN "/opt/ctr360-xsdk/toolchain" CACHE PATH "the shared xsdk GCC (read only)")
set(F360_XSDK_DIR "/opt/journey360-xsdk/deps/xsdk" CACHE PATH "forever360's xsdk checkout")
include("${F360_XSDK_DIR}/cmake/xsdk.cmake")
