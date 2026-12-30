#!/usr/bin/env bash
# Builds "Odin.app" and a zip of it.
#   Contents/MacOS/odin-editor          the program
#   Contents/MacOS/odin-plugin-host     the plugin host (plugins with code, docs/plans/plugins.md G3), from the
#                                       build dir; required when the build defines it or REQUIRE_PLUGIN_HOST=1
#   Contents/MacOS/rg                   ripgrep (Search in Files): $RG_BIN, else the pinned release fetched by
#                                       scripts/fetch_ripgrep.sh (REQUIRE_RG=1: no package without it); its
#                                       licenses in Contents/Resources/licenses/ripgrep/
#   Contents/Frameworks/libMoltenVK.dylib   when MoltenVK is found (Raven loads
#                                       @executable_path/../Frameworks/libMoltenVK.dylib first)
#   Contents/Resources/remote/<os>-<arch>/odin-server   the remote servers in $REMOTE_DIR (default
#                                       dist/remote: scripts/package_remote_server.sh) and this build's own,
#                                       each with its odin-plugin-host beside it when there is one
# Without MoltenVK in the bundle, users install it: brew install molten-vk
# DMG=1 also makes odin-editor-macos.dmg (unsigned: Gatekeeper asks once, right click > Open)
#
#   scripts/package_macos.sh [build-dir] [out-dir]
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="${1:-$ROOT/build}"
OUT="${2:-$ROOT/dist}"
APP="$OUT/Odin.app"
BIN="$BUILD/odin-editor"
[ -x "$BIN" ] || BIN="$BUILD/Release/odin-editor"
[ -x "$BIN" ] || { echo "no odin-editor in $BUILD" >&2; exit 2; }

rm -rf "$APP"
mkdir -p "$APP/Contents/MacOS" "$APP/Contents/Resources" "$APP/Contents/Frameworks"
cp "$BIN" "$APP/Contents/MacOS/odin-editor"
# a build with Sentry's crashpad backend (docs/crash-reporting.md): its handler beside the program
[ -x "$(dirname "$BIN")/crashpad_handler" ] && cp "$(dirname "$BIN")/crashpad_handler" "$APP/Contents/MacOS/crashpad_handler"

# the plugin host beside the program (target odin-plugin-host): a build that defines it must
# have built it; REQUIRE_PLUGIN_HOST=1 (releases) fails without one
PLUGIN_HOST="$(dirname "$BIN")/odin-plugin-host"
if [ -x "$PLUGIN_HOST" ]; then
	cp "$PLUGIN_HOST" "$APP/Contents/MacOS/odin-plugin-host"
	echo "bundled odin-plugin-host"
elif grep -q "/odin-plugin-host.dir" "$BUILD/CMakeFiles/TargetDirectories.txt" 2>/dev/null || [ "${REQUIRE_PLUGIN_HOST:-0}" = 1 ]; then
	echo "no odin-plugin-host in $(dirname "$BIN") (cmake --build $BUILD --target odin-plugin-host)" >&2
	exit 1
else
	echo "warning: no odin-plugin-host bundled: plugins with code will not run" >&2
fi

# ripgrep for this build's architecture
EDITOR_ARCH="$(lipo -archs "$BIN" 2>/dev/null | tr ' ' '\n' | head -1)"
[ "$EDITOR_ARCH" = x86_64 ] || EDITOR_ARCH=arm64
if [ -n "${RG_BIN:-}" ] && [ -x "$RG_BIN" ]; then
	cp "$RG_BIN" "$APP/Contents/MacOS/rg"
elif ! "$ROOT/scripts/fetch_ripgrep.sh" "darwin-$EDITOR_ARCH" "$APP/Contents/MacOS" >/dev/null; then
	[ "${REQUIRE_RG:-0}" = 1 ] && { echo "no ripgrep for darwin-$EDITOR_ARCH" >&2; exit 1; }
	echo "warning: no ripgrep bundled (Search in Files uses rg on PATH or its built-in engine)" >&2
fi
if [ -x "$APP/Contents/MacOS/rg" ]; then
	chmod 755 "$APP/Contents/MacOS/rg"
	mkdir -p "$APP/Contents/Resources/licenses/ripgrep"
	cp "$ROOT"/third_party/ripgrep/* "$APP/Contents/Resources/licenses/ripgrep/"
	echo "bundled $("$APP/Contents/MacOS/rg" --version | head -1)"
fi

for candidate in "${MOLTENVK_DYLIB:-}" /opt/homebrew/opt/molten-vk/lib/libMoltenVK.dylib /usr/local/opt/molten-vk/lib/libMoltenVK.dylib \
	"${VULKAN_SDK:-/nonexistent}/lib/libMoltenVK.dylib"; do
	if [ -n "$candidate" ] && [ -f "$candidate" ]; then
		cp "$candidate" "$APP/Contents/Frameworks/libMoltenVK.dylib"
		echo "bundled MoltenVK from $candidate"
		break
	fi
done

REMOTE_DIR="${REMOTE_DIR:-$ROOT/dist/remote}"
[ -d "$REMOTE_DIR" ] && cp -R "$REMOTE_DIR" "$APP/Contents/Resources/remote"
if [ -x "$(dirname "$BIN")/odin-server" ]; then
	MAC_ARCH="$(lipo -archs "$(dirname "$BIN")/odin-server" 2>/dev/null | tr ' ' '\n' | head -1)"
	[ "$MAC_ARCH" = x86_64 ] || MAC_ARCH=arm64
	mkdir -p "$APP/Contents/Resources/remote/darwin-$MAC_ARCH"
	cp "$(dirname "$BIN")/odin-server" "$APP/Contents/Resources/remote/darwin-$MAC_ARCH/odin-server"
	[ -x "$PLUGIN_HOST" ] && cp "$PLUGIN_HOST" "$APP/Contents/Resources/remote/darwin-$MAC_ARCH/odin-plugin-host"
fi
if [ "${REQUIRE_PLUGIN_HOST:-0}" = 1 ] && [ -d "$APP/Contents/Resources/remote" ]; then
	for server in "$APP"/Contents/Resources/remote/*/odin-server; do
		[ -x "$(dirname "$server")/odin-plugin-host" ] || { echo "no odin-plugin-host beside $server (scripts/package_remote_server.sh)" >&2; exit 1; }
	done
fi

VERSION="$(git -C "$ROOT" describe --tags --always 2>/dev/null || echo 0.1.0)"
cp "$ROOT/assets/icon.icns" "$APP/Contents/Resources/icon.icns"
cat > "$APP/Contents/Info.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
	<key>CFBundleName</key><string>Odin</string>
	<key>CFBundleDisplayName</key><string>Odin</string>
	<key>CFBundleIdentifier</key><string>dev.odin-editor.app</string>
	<key>CFBundleExecutable</key><string>odin-editor</string>
	<key>CFBundlePackageType</key><string>APPL</string>
	<key>CFBundleShortVersionString</key><string>$VERSION</string>
	<key>CFBundleVersion</key><string>$VERSION</string>
	<key>LSMinimumSystemVersion</key><string>11.0</string>
	<key>NSHighResolutionCapable</key><true/>
	<key>CFBundleIconFile</key><string>icon</string>
	<!-- odin://auth (the sign-in's way back, docs/cloud.md) and odin://inbox/<id> (notifications) -->
	<key>CFBundleURLTypes</key>
	<array>
		<dict>
			<key>CFBundleURLName</key><string>dev.odin-editor.app</string>
			<key>CFBundleURLSchemes</key><array><string>odin</string></array>
		</dict>
	</array>
</dict>
</plist>
PLIST

# ad-hoc signature so Gatekeeper lets a local build run; the helpers beside the program (rg, crashpad_handler,
# odin-plugin-host)
# signed first, inside out (a Developer ID signature would sign them the same way, with --options runtime)
for helper in "$APP/Contents/MacOS/rg" "$APP/Contents/MacOS/crashpad_handler" "$APP/Contents/MacOS/odin-plugin-host"; do
	[ -f "$helper" ] && { codesign --force --sign - "$helper" >/dev/null 2>&1 || true; }
done
codesign --force --deep --sign - "$APP" >/dev/null 2>&1 || true
(cd "$OUT" && ditto -c -k --keepParent "Odin.app" "odin-editor-macos.zip")
echo "$APP"
echo "$OUT/odin-editor-macos.zip"
if [ "${DMG:-0}" = 1 ]; then
	DMG_STAGE="$OUT/dmg"
	rm -rf "$DMG_STAGE" "$OUT/odin-editor-macos.dmg"
	mkdir -p "$DMG_STAGE"
	cp -R "$APP" "$DMG_STAGE/"
	ln -s /Applications "$DMG_STAGE/Applications"
	hdiutil create -volname Odin -srcfolder "$DMG_STAGE" -ov -format UDZO "$OUT/odin-editor-macos.dmg" >/dev/null
	rm -rf "$DMG_STAGE"
	echo "$OUT/odin-editor-macos.dmg"
fi
