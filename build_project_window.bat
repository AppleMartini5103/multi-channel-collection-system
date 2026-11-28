@echo off
setlocal enabledelayedexpansion

REM Build and test on Windows x64. A plain command prompt is enough:
REM the script finds Visual Studio 2022 and the CMake and Ninja that ship with it.
REM
REM   build_project_window.bat            configure, build, run the tests
REM   build_project_window.bat rebuild    wipe build\ first

set SCRIPT_DIR=%~dp0
cd /d "%SCRIPT_DIR%"

echo [1/4] Locating Visual Studio...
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
set PATH=%VS_ROOT%\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin;%VS_ROOT%\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja;%PATH%

if /i "%1"=="rebuild" (
    echo [2/4] Cleaning build directory...
    if exist build rmdir /s /q build
) else (
    echo [2/4] Keeping build directory. Use "rebuild" after editing a header if results look stale.
)

echo [3/4] Configuring and building...
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
if errorlevel 1 (
    echo [ERROR] Configure failed.
    exit /b 1
)
cmake --build build
if errorlevel 1 (
    echo [ERROR] Build failed.
    exit /b 1
)

echo [4/4] Running tests...
ctest --test-dir build --output-on-failure --timeout 300
if errorlevel 1 (
    echo [ERROR] Tests failed.
    exit /b 1
)

echo [OK] Build and tests passed.
exit /b 0
