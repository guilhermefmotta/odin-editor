#!/bin/sh
# Builds dist/windows/custom_editor.exe on macOS / Linux with MinGW-w64
# (`brew install mingw-w64`, or the distribution's mingw-w64 package; GCC 13+).
#   scripts/build_windows_mingw.sh [build-dir]
set -e
cd "$(dirname "$0")/.."
BUILD="${1:-build-win}"
cmake -S . -B "$BUILD" -DCMAKE_BUILD_TYPE=Release -DCMAKE_TOOLCHAIN_FILE=cmake/toolchains/mingw-w64-x86_64.cmake
cmake --build "$BUILD" --parallel
mkdir -p dist/windows
cp "$BUILD/custom_editor.exe" dist/windows/custom_editor.exe
echo "dist/windows/custom_editor.exe"
