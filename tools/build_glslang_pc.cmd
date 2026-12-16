@echo off
rem forever360: glslang for the PC build's Vulkan renderer (HLSL -> SPIR-V), static, clang-cl, /MD, installed to
rem deps\glslang-install. The Vulkan backend's guest programs need it (deps\ps3recomp\libs\video\rsx_shader_spirv.cpp).
setlocal
set ROOT=%~dp0..
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\Tools\VsDevCmd.bat" -arch=amd64 -host_arch=amd64 >nul || exit /b 1
set PATH=C:\Program Files\LLVM\bin;%PATH%
cmake -S "%ROOT%\deps\glslang" -B "%ROOT%\deps\glslang\build-pc" -G Ninja -DCMAKE_BUILD_TYPE=Release ^
	-DCMAKE_C_COMPILER=clang-cl -DCMAKE_CXX_COMPILER=clang-cl -DBUILD_SHARED_LIBS=OFF ^
	-DENABLE_OPT=ON -DSPIRV_SKIP_TESTS=ON -DSPIRV_SKIP_EXECUTABLES=ON -DGLSLANG_TESTS=OFF -DGLSLANG_ENABLE_INSTALL=ON -DENABLE_GLSLANG_BINARIES=ON ^
	-DCMAKE_INSTALL_PREFIX="%ROOT%\deps\glslang-install" || exit /b 1
cmake --build "%ROOT%\deps\glslang\build-pc" -j 6 || exit /b 1
cmake --install "%ROOT%\deps\glslang\build-pc" || exit /b 1
