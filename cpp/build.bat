@echo off
setlocal
set "NoDefaultCurrentDirectoryInExePath="
cd /d "%~dp0"

rem VS provides MSVC CRT headers/libs + Windows SDK; LLVM provides clang-cl.
set "VSWHERE="
if exist "%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not defined VSWHERE if exist "%ProgramFiles%\Microsoft Visual Studio\Installer\vswhere.exe" set "VSWHERE=%ProgramFiles%\Microsoft Visual Studio\Installer\vswhere.exe"
if not defined VSWHERE (
    for /f "usebackq tokens=*" %%i in (`where vswhere.exe 2^>nul`) do (
        if not defined VSWHERE set "VSWHERE=%%i"
    )
)
if not defined VSWHERE goto novs
for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSPATH=%%i"
if not defined VSPATH goto novs
call "%VSPATH%\VC\Auxiliary\Build\vcvars64.bat" >nul

set "LLVMBIN=%VSPATH%\VC\Tools\Llvm\x64\bin"
set "COMPILER=cl.exe"
if exist "%LLVMBIN%\clang-cl.exe" (
    set "COMPILER=clang-cl.exe"
    set "PATH=%LLVMBIN%;%PATH%"
)

set "CMAKE=%VSPATH%\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
set "NINJA=%VSPATH%\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja"

"%CMAKE%" -S . -B build -G Ninja -DCMAKE_MAKE_PROGRAM="%NINJA%\ninja.exe" -DCMAKE_CXX_COMPILER=%COMPILER% -DCMAKE_BUILD_TYPE=Release
if errorlevel 1 goto fail
"%CMAKE%" --build build --config Release %*
if errorlevel 1 exit /b 1
if not exist "build\windouyin_player.dll" exit /b 0
set "PS_EXE="
where pwsh.exe >nul 2>nul
if not errorlevel 1 (
    pwsh.exe -NoProfile -NonInteractive -Command "exit 0" >nul 2>nul
    if not errorlevel 1 set "PS_EXE=pwsh.exe"
)
if not defined PS_EXE set "PS_EXE=powershell.exe"
"%PS_EXE%" -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "%~dp0check-exports.ps1"
exit /b %ERRORLEVEL%

:novs
echo [build.bat] Visual Studio C++ tools not found.
exit /b 1

:fail
echo [build.bat] CMake configure failed.
exit /b 1
