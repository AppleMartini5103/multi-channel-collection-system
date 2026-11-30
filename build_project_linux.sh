#!/usr/bin/env bash
# Build and test on Linux x64 (Ubuntu 24.04). Needs gcc, cmake, ninja and libssl-dev, and the
# third-party libraries built before by 3rdparty/build_3rdparty.sh.
#
#   ./build_project_linux.sh            configure, build, run the tests
#   ./build_project_linux.sh rebuild    wipe build/ first
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$SCRIPT_DIR"

echo "[1/4] Checking tools..."
for tool in cmake ninja g++; do
    if ! command -v "$tool" >/dev/null 2>&1; then
        echo "[ERROR] $tool was not found on PATH" >&2
        exit 1
    fi
done

if [ "${1:-}" = "rebuild" ]; then
    echo "[2/4] Cleaning build directory..."
    rm -rf build
else
    echo "[2/4] Keeping build directory. Use \"rebuild\" after editing a header if results look stale."
fi

echo "[3/4] Configuring and building..."
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build

echo "[4/4] Running tests..."
ctest --test-dir build --output-on-failure --timeout 300

echo "[OK] Build and tests passed."
