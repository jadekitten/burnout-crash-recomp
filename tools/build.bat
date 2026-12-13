@echo off
rem Configures (once) and builds Burnout CRASH! into build\game.
rem Usage: tools\build.bat [ninja targets...]   (default: BurnoutCrash)
setlocal
call "%~dp0env.bat" || exit /b 1
cd /d "%~dp0.."
if not exist build\game\build.ninja (
    cmake -S . -B build\game -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang-cl -DCMAKE_CXX_COMPILER=clang-cl || exit /b 1
)
set TARGETS=%*
if "%TARGETS%"=="" set TARGETS=BurnoutCrash
rem Parallel compile jobs: BURNOUT_JOBS if set, else half the logical cores, so the
rem machine stays usable. Compilers run at below-normal priority.
if "%BURNOUT_JOBS%"=="" set /a BURNOUT_JOBS=%NUMBER_OF_PROCESSORS% / 2
if %BURNOUT_JOBS% LSS 1 set BURNOUT_JOBS=1
start "" /b /belownormal /wait ninja -C build\game -k 0 -j %BURNOUT_JOBS% %TARGETS%
