#!/usr/bin/env bash
# odin-editor-linux-<arch>.tar.gz: the program (ui/ is compiled in), its .desktop file and icons
# (hicolor 16..512 px, assets/linux). At run time the Vulkan loader of the system is used
# (libvulkan.so.1: libvulkan1 / vulkan-loader) with the GPU's driver (mesa-vulkan-drivers...).
# To install for one user: copy odin-editor to ~/.local/bin, odin-editor.desktop to
# ~/.local/share/applications and icons/hicolor to ~/.local/share/icons/hicolor.
# The remote servers in $REMOTE_DIR (default dist/remote: scripts/package_remote_server.sh) go to
# remote/<os>-<arch>/odin-server beside the program, where the editor looks for them.
#
#   scripts/package_linux.sh [build-dir] [out-dir]
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="${1:-$ROOT/build}"
OUT="${2:-$ROOT/dist}"
NAME="odin-editor-linux-$(uname -m)"
STAGE="$OUT/$NAME"
[ -x "$BUILD/odin-editor" ] || { echo "no odin-editor in $BUILD" >&2; exit 2; }

rm -rf "$STAGE"
mkdir -p "$STAGE/icons"
cp "$BUILD/odin-editor" "$STAGE/"
strip "$STAGE/odin-editor" 2>/dev/null || true
cp "$ROOT/assets/linux/odin-editor.desktop" "$STAGE/"
cp -R "$ROOT/assets/linux/hicolor" "$STAGE/icons/"
cp "$ROOT/assets/icon.png" "$STAGE/odin-editor.png"
REMOTE_DIR="${REMOTE_DIR:-$ROOT/dist/remote}"
[ -d "$REMOTE_DIR" ] && cp -R "$REMOTE_DIR" "$STAGE/remote"
tar -C "$OUT" -czf "$OUT/$NAME.tar.gz" "$NAME"
echo "$OUT/$NAME.tar.gz"
