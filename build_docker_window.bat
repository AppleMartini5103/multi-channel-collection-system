@echo off
setlocal enabledelayedexpansion

REM Builds the Docker images: base (build environment), then the status server on top of it.
REM Docker Desktop has to be running; everything else is done from this command line.
REM
REM   build_docker_window.bat
REM
REM Start and stop afterwards:
REM   docker compose --env-file docker/versions.env up -d
REM   docker compose --env-file docker/versions.env down

set SCRIPT_DIR=%~dp0
cd /d "%SCRIPT_DIR%"

set VERSION=
for /f "usebackq tokens=1,2 delims==" %%A in ("docker\versions.env") do (
    if "%%A"=="VERSION" set "VERSION=%%B"
)
if not defined VERSION (
    echo [ERROR] docker\versions.env must set VERSION.
    exit /b 1
)

echo [1/2] collection-system-base:%VERSION%
docker build -f docker/base.Dockerfile -t collection-system-base:%VERSION% .
if errorlevel 1 (
    echo [ERROR] Base image build failed.
    exit /b 1
)

echo [2/2] collection-system-server:%VERSION%
docker build -f docker/server.Dockerfile --build-arg VERSION=%VERSION% -t collection-system-server:%VERSION% .
if errorlevel 1 (
    echo [ERROR] Server image build failed.
    exit /b 1
)

echo [OK] Images built. Start them with: docker compose --env-file docker/versions.env up -d
exit /b 0
