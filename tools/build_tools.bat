@echo off
rem Builds the recompiler tools (patched XenonRecomp and SwitchScan) into build\recomp.
setlocal
call "%~dp0env.bat" || exit /b 1
cd /d "%~dp0.."
if not exist build\recomp\build.ninja (
    cmake -S tools -B build\recomp -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang-cl -DCMAKE_CXX_COMPILER=clang-cl || exit /b 1
)
if "%BURNOUT_JOBS%"=="" set /a BURNOUT_JOBS=%NUMBER_OF_PROCESSORS% / 2
if %BURNOUT_JOBS% LSS 1 set BURNOUT_JOBS=1
start "" /b /belownormal /wait cmake --build build\recomp --target XenonRecomp SwitchScan -j %BURNOUT_JOBS%
if not exist build\recomp\SwitchScan.exe exit /b 1
if not exist build\recomp\XenonRecomp\XenonRecomp\XenonRecomp.exe exit /b 1
