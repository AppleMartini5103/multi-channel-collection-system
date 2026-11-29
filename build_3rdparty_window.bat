@echo off
setlocal enabledelayedexpansion

REM Builds x264, FFmpeg, OpenCV and OpenSSL for Windows x64 with MSVC. Run once before build_project_window.bat.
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

REM ---- OpenSSL: TLS for the HTTP and the MQTT connections ----------------------
REM Its build is native to Windows (Perl and nmake), so it runs here and not in the MSYS2 shell.
REM Needs a Windows Perl:  winget install StrawberryPerl.StrawberryPerl
set OPENSSL_NAME=openssl-3.5.9
if not defined THIRD_PARTY_WORK_DIR set "THIRD_PARTY_WORK_DIR=C:\cs3p"
set "OPENSSL_PREFIX=%THIRD_PARTY_WORK_DIR%\openssl-prefix"
set "INSTALL_DIR=%SCRIPT_DIR%3rdparty\_install\windows-x64"

set PERL_EXE=
if exist "C:\Strawberry\perl\bin\perl.exe" set "PERL_EXE=C:\Strawberry\perl\bin\perl.exe"
if not defined PERL_EXE for /f "usebackq delims=" %%I in (`where perl 2^>nul`) do if not defined PERL_EXE set "PERL_EXE=%%I"
if not defined PERL_EXE (
    echo [ERROR] No Perl found. OpenSSL needs a Windows Perl: winget install StrawberryPerl.StrawberryPerl
    exit /b 1
)
"%PERL_EXE%" -e "exit($^O eq 'MSWin32' ? 0 : 1)"
if errorlevel 1 (
    echo [ERROR] %PERL_EXE% is not a Windows Perl. Install one: winget install StrawberryPerl.StrawberryPerl
    exit /b 1
)

echo [OpenSSL] %OPENSSL_NAME% (about five minutes)
REM tar of Windows: the one of MSYS2 takes "F:" for a remote host
"%SystemRoot%\System32\tar.exe" -xf "%SCRIPT_DIR%3rdparty\openssl\%OPENSSL_NAME%.tar.gz" -C "%THIRD_PARTY_WORK_DIR%\src"
if errorlevel 1 (
    echo [ERROR] OpenSSL archive could not be unpacked.
    exit /b 1
)
REM MSYS2 goes last on the PATH, for nasm only: its link.exe must not shadow the one of MSVC
set "PATH=%PATH%;%MSYS2_ROOT%\usr\bin"
pushd "%THIRD_PARTY_WORK_DIR%\src\%OPENSSL_NAME%"
"%PERL_EXE%" Configure VC-WIN64A no-shared no-tests no-apps no-docs no-legacy "--prefix=%OPENSSL_PREFIX%" "--openssldir=%OPENSSL_PREFIX%\ssl" > "%THIRD_PARTY_WORK_DIR%\openssl-configure.log" 2>&1
if errorlevel 1 goto openssl_failed
REM the static configuration compiles with /MT; the project uses the DLL runtime, like CMake's default
"%PERL_EXE%" -pi.bak -e "s/\/MT\b/\/MD/g" makefile
if errorlevel 1 goto openssl_failed
nmake /nologo build_sw > "%THIRD_PARTY_WORK_DIR%\openssl-build.log" 2>&1
if errorlevel 1 goto openssl_failed
nmake /nologo install_sw > "%THIRD_PARTY_WORK_DIR%\openssl-install.log" 2>&1
if errorlevel 1 goto openssl_failed
popd
xcopy /e /i /q /y "%OPENSSL_PREFIX%\include\openssl" "%INSTALL_DIR%\include\openssl" >nul
if errorlevel 1 goto openssl_copy_failed
copy /y "%OPENSSL_PREFIX%\lib\libssl.lib" "%INSTALL_DIR%\lib\" >nul
if errorlevel 1 goto openssl_copy_failed
copy /y "%OPENSSL_PREFIX%\lib\libcrypto.lib" "%INSTALL_DIR%\lib\" >nul
if errorlevel 1 goto openssl_copy_failed

echo [OK] Third-party libraries built.
exit /b 0

:openssl_failed
popd
echo [ERROR] OpenSSL build failed. See openssl-*.log in %THIRD_PARTY_WORK_DIR%.
exit /b 1

:openssl_copy_failed
echo [ERROR] OpenSSL was built but could not be copied to %INSTALL_DIR%.
exit /b 1
