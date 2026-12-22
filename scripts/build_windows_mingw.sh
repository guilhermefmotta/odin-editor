#!/bin/sh
# Builds dist/windows/odin-editor.exe (and dist/windows/rg.exe: ripgrep's pinned release, scripts/fetch_ripgrep.sh)
# on macOS / Linux with MinGW-w64
# (`brew install mingw-w64`, or the distribution's mingw-w64 package; GCC 13+).
#   scripts/build_windows_mingw.sh [build-dir]    (JOBS=n to set the number of compilers)
# ODIN_SYMBOLS=1: compiled with -g, the DWARF split into dist/windows/odin-editor.exe.debug (for
# scripts/upload_symbols.sh and addr2line; docs/crash-reporting.md), the .exe stripped and linked to it
set -e
cd "$(dirname "$0")/.."
BUILD="${1:-build-win}"
SYMBOLS=OFF
[ "${ODIN_SYMBOLS:-0}" = "1" ] && SYMBOLS=ON
cmake -S . -B "$BUILD" -DCMAKE_BUILD_TYPE=Release -DCMAKE_TOOLCHAIN_FILE=cmake/toolchains/mingw-w64-x86_64.cmake -DODIN_SEPARATE_DEBUG_INFO=$SYMBOLS
# a bounded number of compilers: an unbounded --parallel starts one per file (40+ cc1plus, gigabytes of RAM)
JOBS="${JOBS:-$( (sysctl -n hw.ncpu 2>/dev/null || nproc 2>/dev/null || echo 4) | awk '{ j = int($1 / 2); print (j < 2 ? 2 : j) }')}"
cmake --build "$BUILD" --parallel "$JOBS"
mkdir -p dist/windows
cp "$BUILD/odin-editor.exe" dist/windows/odin-editor.exe
scripts/fetch_ripgrep.sh windows-x86_64 dist/windows >/dev/null || echo "warning: no rg.exe (Search in Files uses its built-in engine)" >&2
rm -f dist/windows/odin-editor.exe.debug
if [ "$SYMBOLS" = "ON" ]; then
	x86_64-w64-mingw32-objcopy --only-keep-debug dist/windows/odin-editor.exe dist/windows/odin-editor.exe.debug
	x86_64-w64-mingw32-strip --strip-debug --strip-unneeded dist/windows/odin-editor.exe
	(cd dist/windows && x86_64-w64-mingw32-objcopy --add-gnu-debuglink=odin-editor.exe.debug odin-editor.exe)
	echo "dist/windows/odin-editor.exe.debug"
fi
echo "dist/windows/odin-editor.exe"
