#!/usr/bin/env bash
# custom_editor-linux-x64.tar.gz: the program (ui/ is compiled in) and a .desktop file.
# At run time the Vulkan loader of the system is used (libvulkan.so.1:
# libvulkan1 / vulkan-loader) with the GPU's driver (mesa-vulkan-drivers...).
#
#   scripts/package_linux.sh [build-dir] [out-dir]
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="${1:-$ROOT/build}"
OUT="${2:-$ROOT/dist}"
NAME="custom_editor-linux-$(uname -m)"
STAGE="$OUT/$NAME"
[ -x "$BUILD/custom_editor" ] || { echo "no custom_editor in $BUILD" >&2; exit 2; }

rm -rf "$STAGE"
mkdir -p "$STAGE"
cp "$BUILD/custom_editor" "$STAGE/"
strip "$STAGE/custom_editor" 2>/dev/null || true
cp "$ROOT/assets/icon.png" "$STAGE/custom-editor.png"
cat > "$STAGE/custom-editor.desktop" <<DESKTOP
[Desktop Entry]
Type=Application
Name=Custom Editor
Comment=Code editor
Exec=custom_editor %F
Icon=custom-editor
Terminal=false
Categories=Development;TextEditor;
DESKTOP
tar -C "$OUT" -czf "$OUT/$NAME.tar.gz" "$NAME"
echo "$OUT/$NAME.tar.gz"
