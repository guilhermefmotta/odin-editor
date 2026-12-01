#!/bin/sh
# Builds dist/windows/custom_editor.exe on macOS / Linux with MinGW-w64
# (`brew install mingw-w64`, or the distribution's mingw-w64 package; GCC 13+).
#   scripts/build_windows_mingw.sh [build-dir]    (JOBS=n to set the number of compilers)
set -e
cd "$(dirname "$0")/.."
BUILD="${1:-build-win}"
cmake -S . -B "$BUILD" -DCMAKE_BUILD_TYPE=Release -DCMAKE_TOOLCHAIN_FILE=cmake/toolchains/mingw-w64-x86_64.cmake
# a bounded number of compilers: an unbounded --parallel starts one per file (40+ cc1plus, gigabytes of RAM)
JOBS="${JOBS:-$( (sysctl -n hw.ncpu 2>/dev/null || nproc 2>/dev/null || echo 4) | awk '{ j = int($1 / 2); print (j < 2 ? 2 : j) }')}"
cmake --build "$BUILD" --parallel "$JOBS"
mkdir -p dist/windows
cp "$BUILD/custom_editor.exe" dist/windows/custom_editor.exe
echo "dist/windows/custom_editor.exe"
