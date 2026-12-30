#!/bin/sh
# The Windows test package built on macOS / Linux, with the same contents as the release zip CI makes
# (scripts/package_windows.ps1). Every run gives the same layout, or fails saying what is missing:
#
#   odin-editor.exe                      the program (MinGW-w64: scripts/build_windows_mingw.sh)
#   odin-server.exe                      the Windows remote server (same build)
#   odin-plugin-host.exe                 the plugins' runtime (docs/plugins.md; same build)
#   rg.exe + licenses/ripgrep/           ripgrep for Search in Files (scripts/fetch_ripgrep.sh, pinned)
#   remote/linux-x86_64/odin-server      the remote servers for Linux hosts, each with its
#   remote/linux-arm64/odin-server       odin-plugin-host beside it (scripts/package_remote_server.sh: needs zig, `brew install zig`;
#                                        stripped with llvm-strip, `brew install llvm`)
#
# Output: dist/odin-editor-windows-x64-<version>.zip (the version is `git describe`), and a copy in
# ~/Downloads unless NO_COPY=1.
#   scripts/package_windows_local.sh          (JOBS=n bounds the compilers)
set -eu
cd "$(dirname "$0")/.."

VERSION="$(git describe --tags --always)"
STAGE="dist/odin-editor-windows-x64"
ZIP="dist/odin-editor-windows-x64-$VERSION.zip"

# 1. the program and the Windows odin-server (one MinGW build tree: build-win)
scripts/build_windows_mingw.sh build-win >/dev/null
[ -f build-win/odin-server.exe ] || { echo "error: build-win/odin-server.exe was not built" >&2; exit 1; }
[ -f build-win/odin-plugin-host.exe ] || { echo "error: build-win/odin-plugin-host.exe was not built (target odin-plugin-host)" >&2; exit 1; }
[ -f dist/windows/rg.exe ] || { echo "error: no dist/windows/rg.exe (scripts/fetch_ripgrep.sh windows-x86_64 dist/windows)" >&2; exit 1; }

# 2. the Linux remote servers (rebuilt every time: they must match this version)
if ! command -v zig >/dev/null 2>&1 && ! command -v docker >/dev/null 2>&1; then
	echo "error: the Linux remote servers need zig (brew install zig) or docker; the package is not made without them" >&2
	exit 1
fi
rm -rf dist/remote
REQUIRE_PLUGIN_HOST=1 SERVER_USE_ZIG=1 scripts/package_remote_server.sh linux-x86_64 linux-arm64 --out dist/remote >/dev/null
for arch in linux-x86_64 linux-arm64; do
	for program in odin-server odin-plugin-host; do
		[ -f "dist/remote/$arch/$program" ] || { echo "error: no dist/remote/$arch/$program" >&2; exit 1; }
	done
done
# stripped, as CI does (llvm-strip reads both architectures: `brew install llvm`)
STRIP="$(command -v llvm-strip || ls /opt/homebrew/opt/llvm/bin/llvm-strip /usr/local/opt/llvm/bin/llvm-strip /usr/bin/llvm-strip* 2>/dev/null | head -1 || true)"
[ -n "$STRIP" ] || { echo "error: no llvm-strip (brew install llvm) for the Linux remote servers" >&2; exit 1; }
"$STRIP" dist/remote/*/odin-server dist/remote/*/odin-plugin-host

# 3. the package: the same layout as package_windows.ps1
rm -rf "$STAGE" "$ZIP"
mkdir -p "$STAGE/licenses/ripgrep"
cp dist/windows/odin-editor.exe build-win/odin-server.exe build-win/odin-plugin-host.exe dist/windows/rg.exe "$STAGE/"
cp third_party/ripgrep/* "$STAGE/licenses/ripgrep/"
cp -R dist/remote "$STAGE/remote"
(cd "$STAGE" && zip -q -r -9 "../$(basename "$ZIP")" .)

echo "$ZIP"
unzip -Z1 "$ZIP" | grep -v '/$' | sed 's/^/  /'
if [ "${NO_COPY:-0}" != "1" ] && [ -d "$HOME/Downloads" ]; then
	cp "$ZIP" "$HOME/Downloads/"
	echo "$HOME/Downloads/$(basename "$ZIP")"
fi
