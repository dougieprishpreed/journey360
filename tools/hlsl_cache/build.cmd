@echo off
rem forever360: builds tools\hlsl_cache\build\hlsl_cache.exe (see CMakeLists.txt), as tools\build_pc.cmd builds the PC.
setlocal
set HERE=%~dp0
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\Tools\VsDevCmd.bat" -arch=amd64 -host_arch=amd64 >nul || exit /b 1
set PATH=C:\Program Files\LLVM\bin;%PATH%
cmake -S "%HERE%." -B "%HERE%build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=clang-cl || exit /b 1
cmake --build "%HERE%build" -j 6 || exit /b 1
