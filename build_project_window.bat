@echo off
setlocal enabledelayedexpansion

REM Build and test on Windows x64. A plain command prompt is enough:
REM the script finds Visual Studio 2022 and the CMake and Ninja that ship with it.
REM
REM   build_project_window.bat            configure, build, run the tests
REM   build_project_window.bat rebuild    wipe build\ first

set SCRIPT_DIR=%~dp0
cd /d "%SCRIPT_DIR%"

REM The compiler writes its "including file" notes in the code page of the console, and Ninja
REM finds the headers a source depends on by the wording CMake recorded when it configured.
REM A build under another code page than the configure does not see the notes, records no
REM header and then misses every header edit. So the whole script runs under one code page,
REM and the code page of the caller is put back at the end.
set BUILD_CODE_PAGE=65001
set ORIGINAL_CODE_PAGE=
for /f "tokens=2 delims=:" %%C in ('chcp') do set "ORIGINAL_CODE_PAGE=%%C"
if defined ORIGINAL_CODE_PAGE set "ORIGINAL_CODE_PAGE=%ORIGINAL_CODE_PAGE: =%"
if defined ORIGINAL_CODE_PAGE set "ORIGINAL_CODE_PAGE=%ORIGINAL_CODE_PAGE:.=%"
chcp %BUILD_CODE_PAGE% >nul

call :main %*
set RESULT=%errorlevel%
if defined ORIGINAL_CODE_PAGE chcp %ORIGINAL_CODE_PAGE% >nul
exit /b %RESULT%

:main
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

REM A build directory without the mark was configured by an older script, maybe under another
REM code page: its record of the headers cannot be trusted, so it is made again once.
set "CODE_PAGE_MARK=build\.configured_under_code_page_%BUILD_CODE_PAGE%"
set CLEAN_REASON=
if /i "%1"=="rebuild" set "CLEAN_REASON=rebuild was asked for"
if not defined CLEAN_REASON if exist build if not exist "%CODE_PAGE_MARK%" set "CLEAN_REASON=build\ was not configured by this script under code page %BUILD_CODE_PAGE%"
if defined CLEAN_REASON (
    echo [2/4] Cleaning build directory: !CLEAN_REASON!...
    if exist build rmdir /s /q build
) else (
    echo [2/4] Keeping build directory.
)

echo [3/4] Configuring and building...
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
if errorlevel 1 (
    echo [ERROR] Configure failed.
    exit /b 1
)
type nul > "%CODE_PAGE_MARK%"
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
