#!/usr/bin/env bash
# odin-editor-linux-<arch>.tar.gz: the program (ui/ is compiled in), its .desktop file and icons
# (hicolor 16..512 px, assets/linux). At run time the Vulkan loader of the system is used
# (libvulkan.so.1: libvulkan1 / vulkan-loader) with the GPU's driver (mesa-vulkan-drivers...).
# To install for one user: copy odin-editor to ~/.local/bin, odin-editor.desktop to
# ~/.local/share/applications and icons/hicolor to ~/.local/share/icons/hicolor.
# The remote servers in $REMOTE_DIR (default dist/remote: scripts/package_remote_server.sh) go to
# remote/<os>-<arch>/odin-server beside the program, where the editor looks for them.
# ripgrep (Search in Files) goes beside the program too: $RG_BIN, else the pinned release fetched by
# scripts/fetch_ripgrep.sh (REQUIRE_RG=1: no package without it); its licenses in licenses/ripgrep/.
# odin-plugin-host (plugins with code, docs/plans/plugins.md G3) goes beside the program from the build
# dir: required when the build defines that target, or with REQUIRE_PLUGIN_HOST=1 (releases); the remote
# servers' folders must carry theirs too then.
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
if [ -x "$BUILD/odin-plugin-host" ]; then
	cp "$BUILD/odin-plugin-host" "$STAGE/"
	strip "$STAGE/odin-plugin-host" 2>/dev/null || true
elif grep -q "/odin-plugin-host.dir" "$BUILD/CMakeFiles/TargetDirectories.txt" 2>/dev/null || [ "${REQUIRE_PLUGIN_HOST:-0}" = 1 ]; then
	echo "no odin-plugin-host in $BUILD (cmake --build $BUILD --target odin-plugin-host)" >&2
	exit 1
else
	echo "warning: no odin-plugin-host bundled: plugins with code will not run" >&2
fi
cp "$ROOT/assets/linux/odin-editor.desktop" "$STAGE/"
cp -R "$ROOT/assets/linux/hicolor" "$STAGE/icons/"
cp "$ROOT/assets/icon.png" "$STAGE/odin-editor.png"
case "$(uname -m)" in x86_64 | amd64) RG_PLATFORM=linux-x86_64 ;; aarch64 | arm64) RG_PLATFORM=linux-arm64 ;; *) RG_PLATFORM="" ;; esac
if [ -n "${RG_BIN:-}" ] && [ -x "$RG_BIN" ]; then
	cp "$RG_BIN" "$STAGE/rg"
elif [ -z "$RG_PLATFORM" ] || ! "$ROOT/scripts/fetch_ripgrep.sh" "$RG_PLATFORM" "$STAGE" >/dev/null; then
	[ "${REQUIRE_RG:-0}" = 1 ] && { echo "no ripgrep for $(uname -m)" >&2; exit 1; }
	echo "warning: no ripgrep bundled (Search in Files uses rg on PATH or its built-in engine)" >&2
fi
if [ -x "$STAGE/rg" ]; then
	mkdir -p "$STAGE/licenses/ripgrep"
	cp "$ROOT"/third_party/ripgrep/* "$STAGE/licenses/ripgrep/"
fi
REMOTE_DIR="${REMOTE_DIR:-$ROOT/dist/remote}"
[ -d "$REMOTE_DIR" ] && cp -R "$REMOTE_DIR" "$STAGE/remote"
if [ "${REQUIRE_PLUGIN_HOST:-0}" = 1 ] && [ -d "$STAGE/remote" ]; then
	for server in "$STAGE"/remote/*/odin-server; do
		[ -x "$(dirname "$server")/odin-plugin-host" ] || { echo "no odin-plugin-host beside $server (scripts/package_remote_server.sh)" >&2; exit 1; }
	done
fi
tar -C "$OUT" -czf "$OUT/$NAME.tar.gz" "$NAME"
echo "$OUT/$NAME.tar.gz"
