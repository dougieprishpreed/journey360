@echo off
rem forever360 PC reference build (docs/PLAN.md, M2): pc\ -> pc\build\forever360_pc.exe
rem   tools\build_pc.cmd          configure (first time) and build
rem   tools\build_pc.cmd build    build only
rem Needs: VS 2022 Build Tools (x64), LLVM clang-cl in C:\Program Files\LLVM, CMake, the lift in work\lift
rem (tools\lift_ppu.ps1), the SPURS jobs in work\spu_jobs (python -I tools\lift_spu_jobs.py work\elf\EBOOT.elf),
rem and deps\ps3recomp with tools\ps3recomp\patches applied (done here).
setlocal
set ROOT=%~dp0..
set JOBS=%FOREVER360_JOBS%
if "%JOBS%"=="" set JOBS=6

rem Each patch: already applied -> skip; applies cleanly -> apply; neither -> the checkout holds newer edits of
rem those files (regenerate the patch with git diff --output), so warn and build what is there.
for %%P in ("%ROOT%\tools\ps3recomp\patches\*.patch") do (
	git -C "%ROOT%\deps\ps3recomp" apply --reverse --check "%%~fP" 2>nul || (
		git -C "%ROOT%\deps\ps3recomp" apply --check "%%~fP" 2>nul && (
			git -C "%ROOT%\deps\ps3recomp" apply "%%~fP" && echo applied %%~nxP
		) || echo WARNING: %%~nxP neither applies nor is applied: deps\ps3recomp has newer edits of its files
	)
)

call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\Tools\VsDevCmd.bat" -arch=amd64 -host_arch=amd64 >nul || exit /b 1
set PATH=C:\Program Files\LLVM\bin;%PATH%

rem tools\build_pc.cmd trace [build]: the F360_ENTRY_CHECK variant in pc\build-trace
set BDIR=%ROOT%\pc\build
set EXTRA=
if /i "%1"=="trace" (
	set BDIR=%ROOT%\pc\build-trace
	set EXTRA=-DF360_ENTRY_CHECK=ON
	shift
)
rem tools\build_pc.cmd prof [build]: Release code with debug info in pc\build-prof, for tools\thread_sample.py (hw22)
if /i "%1"=="prof" (
	set BDIR=%ROOT%\pc\build-prof
	set "EXTRA=-DCMAKE_C_FLAGS_RELEASE="/O2 /Ob2 /DNDEBUG /Zi" -DCMAKE_CXX_FLAGS_RELEASE="/O2 /Ob2 /DNDEBUG /Zi" -DCMAKE_EXE_LINKER_FLAGS=/DEBUG"
	shift
)
rem tools\build_pc.cmd approx: pc\build with the lifted SPU code's approximate floats, the console's (SPU_PC_APPROX_FLOAT,
rem hw25), to watch the game with them where it draws; only the SPU sources rebuild. The plain build turns it off.
if /i "%1"=="approx" (
	set EXTRA=-DF360_PC_APPROX_FLOAT=ON
	shift
)
rem tools\build_pc.cmd prefcheck: pc\build with every preferred-word shadow of the lifted SPU code checked where it is
rem used (hw41, [spu-pref] MISMATCH lines on stderr); only the SPU sources rebuild. The plain build turns it off.
if /i "%1"=="prefcheck" (
	set EXTRA=-DF360_PC_PREF_CHECK=ON -DF360_PC_APPROX_FLOAT=OFF
	shift
)
if /i "%BDIR%"=="%ROOT%\pc\build" if not defined EXTRA set EXTRA=-DF360_PC_APPROX_FLOAT=OFF -DF360_PC_PREF_CHECK=OFF
if /i not "%1"=="build" (
	rem PORT_SPU_INPUTS: the game's embedded SPU programs, lifted at configure time (ps3recomp PS3RecompSPU.cmake)
	cmake -S "%ROOT%\pc" -B "%BDIR%" -G Ninja -DCMAKE_BUILD_TYPE=Release ^
		-DCMAKE_C_COMPILER=clang-cl -DCMAKE_CXX_COMPILER=clang-cl ^
		-DPORT_SPU_INPUTS="%ROOT%\work\elf\EBOOT.elf" %EXTRA% || exit /b 1
)
cmake --build "%BDIR%" -j %JOBS%
