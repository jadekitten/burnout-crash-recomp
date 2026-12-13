@echo off
rem Sets up the Visual Studio x64 build environment (cl, link, cmake, ninja) with clang-cl
rem on PATH. Called by build.bat and build_tools.bat; finds Visual Studio with vswhere, and
rem clang-cl in LLVM's default folder or Visual Studio's own Clang tools.
if defined BURNOUT_ENV_DONE exit /b 0
set "VSDIR="
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" goto novs
for /f "usebackq delims=" %%i in (`call "%%VSWHERE%%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%i"
if not defined VSDIR goto novs
if not exist "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" goto novs
call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
if exist "%ProgramFiles%\LLVM\bin\clang-cl.exe" goto llvm
if exist "%VSDIR%\VC\Tools\Llvm\x64\bin\clang-cl.exe" goto vsclang
echo clang-cl not found: install LLVM, or add "C++ Clang tools for Windows" in the Visual Studio Installer.
exit /b 1
:llvm
set "PATH=%ProgramFiles%\LLVM\bin;%PATH%"
goto done
:vsclang
set "PATH=%VSDIR%\VC\Tools\Llvm\x64\bin;%PATH%"
:done
set BURNOUT_ENV_DONE=1
exit /b 0
:novs
echo Visual Studio with the C++ tools was not found (install "Desktop development with C++").
exit /b 1
