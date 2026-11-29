@echo off
setlocal enabledelayedexpansion

REM Builds x264, FFmpeg and OpenCV for Windows x64 with MSVC. Run once before build_project_window.bat.
REM
REM Needs: Visual Studio 2022 Build Tools (C++ workload) and MSYS2 with make, nasm and diffutils:
REM   pacman -S --needed make nasm diffutils pkgconf
REM
REM MSYS2 is looked for in C:\msys64. Set MSYS2_ROOT to use another location.

set SCRIPT_DIR=%~dp0
cd /d "%SCRIPT_DIR%"

if not defined MSYS2_ROOT set "MSYS2_ROOT=C:\msys64"
if not exist "%MSYS2_ROOT%\usr\bin\bash.exe" (
    echo [ERROR] MSYS2 not found in %MSYS2_ROOT%. Install it or set MSYS2_ROOT.
    exit /b 1
)

set "VSWHERE_DIR=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer"
if not exist "%VSWHERE_DIR%\vswhere.exe" (
    echo [ERROR] vswhere.exe not found. Install Visual Studio 2022 Build Tools with the C++ workload.
    exit /b 1
)
REM vswhere is called through PATH: a quoted path with parentheses does not survive "for /f"
set "PATH=%VSWHERE_DIR%;%PATH%"
set VS_ROOT=
for /f "usebackq delims=" %%I in (`vswhere -latest -products * -property installationPath`) do set "VS_ROOT=%%I"
if not defined VS_ROOT (
    echo [ERROR] No Visual Studio installation found.
    exit /b 1
)
call "%VS_ROOT%\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 (
    echo [ERROR] vcvars64.bat failed.
    exit /b 1
)

REM CMake and Ninja that ship with Visual Studio, for the OpenCV build
set PATH=%VS_ROOT%\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin;%VS_ROOT%\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja;%PATH%

REM inherit: the MSYS2 shell keeps the MSVC environment set above
set MSYSTEM=MSYS
set MSYS2_PATH_TYPE=inherit
set CHERE_INVOKING=1
"%MSYS2_ROOT%\usr\bin\bash.exe" -lc "./3rdparty/build_3rdparty.sh"
if errorlevel 1 (
    echo [ERROR] Third-party build failed. See the logs in the work directory, C:\cs3p by default.
    exit /b 1
)

echo [OK] Third-party libraries built.
exit /b 0
