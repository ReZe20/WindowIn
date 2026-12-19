@echo off
setlocal
cd /d "%~dp0"

rem VS provides MSVC CRT headers/libs + Windows SDK; LLVM provides clang-cl.
set "VSWHERE=C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSPATH=%%i"
if not defined VSPATH goto novs
call "%VSPATH%\VC\Auxiliary\Build\vcvars64.bat" >nul

set "LLVMBIN=%VSPATH%\VC\Tools\Llvm\x64\bin"
if not exist "%LLVMBIN%\clang-cl.exe" goto nollvm
set "PATH=%LLVMBIN%;%PATH%"

set "CMAKE=%VSPATH%\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
set "NINJA=%VSPATH%\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja"

cmake -S . -B build -G Ninja -DCMAKE_MAKE_PROGRAM="%NINJA%\ninja.exe" -DCMAKE_CXX_COMPILER=clang-cl.exe -DCMAKE_BUILD_TYPE=Release
if errorlevel 1 goto fail
if "%~1"=="" (
  cmake --build build --config Release
) else (
  cmake --build build --config Release --target %1
)
exit /b %ERRORLEVEL%

:nollvm
echo [build.bat] LLVM/clang-cl not found at %LLVMBIN% - install LLVM first.
exit /b 1

:novs
echo [build.bat] Visual Studio C++ tools not found.
exit /b 1

:fail
echo [build.bat] CMake configure failed.
exit /b 1
