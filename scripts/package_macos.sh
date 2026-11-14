#!/usr/bin/env bash
# Builds "Custom Editor.app" and a zip of it.
#   Contents/MacOS/custom_editor        the program
#   Contents/Frameworks/libMoltenVK.dylib   when MoltenVK is found (Raven loads
#                                       @executable_path/../Frameworks/libMoltenVK.dylib first)
# Without MoltenVK in the bundle, users install it: brew install molten-vk
#
#   scripts/package_macos.sh [build-dir] [out-dir]
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="${1:-$ROOT/build}"
OUT="${2:-$ROOT/dist}"
APP="$OUT/Custom Editor.app"
BIN="$BUILD/custom_editor"
[ -x "$BIN" ] || BIN="$BUILD/Release/custom_editor"
[ -x "$BIN" ] || { echo "no custom_editor in $BUILD" >&2; exit 2; }

rm -rf "$APP"
mkdir -p "$APP/Contents/MacOS" "$APP/Contents/Resources" "$APP/Contents/Frameworks"
cp "$BIN" "$APP/Contents/MacOS/custom_editor"

for candidate in "${MOLTENVK_DYLIB:-}" /opt/homebrew/opt/molten-vk/lib/libMoltenVK.dylib /usr/local/opt/molten-vk/lib/libMoltenVK.dylib \
	"${VULKAN_SDK:-/nonexistent}/lib/libMoltenVK.dylib"; do
	if [ -n "$candidate" ] && [ -f "$candidate" ]; then
		cp "$candidate" "$APP/Contents/Frameworks/libMoltenVK.dylib"
		echo "bundled MoltenVK from $candidate"
		break
	fi
done

VERSION="$(git -C "$ROOT" describe --tags --always 2>/dev/null || echo 0.1.0)"
cp "$ROOT/assets/icon.icns" "$APP/Contents/Resources/icon.icns"
cat > "$APP/Contents/Info.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
	<key>CFBundleName</key><string>Custom Editor</string>
	<key>CFBundleDisplayName</key><string>Custom Editor</string>
	<key>CFBundleIdentifier</key><string>dev.custom-editor.app</string>
	<key>CFBundleExecutable</key><string>custom_editor</string>
	<key>CFBundlePackageType</key><string>APPL</string>
	<key>CFBundleShortVersionString</key><string>$VERSION</string>
	<key>CFBundleVersion</key><string>$VERSION</string>
	<key>LSMinimumSystemVersion</key><string>11.0</string>
	<key>NSHighResolutionCapable</key><true/>
	<key>CFBundleIconFile</key><string>icon</string>
</dict>
</plist>
PLIST

# ad-hoc signature so Gatekeeper lets a local build run
codesign --force --deep --sign - "$APP" >/dev/null 2>&1 || true
(cd "$OUT" && ditto -c -k --keepParent "Custom Editor.app" "custom_editor-macos.zip")
echo "$APP"
echo "$OUT/custom_editor-macos.zip"
