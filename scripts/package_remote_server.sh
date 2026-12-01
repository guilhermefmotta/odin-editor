#!/usr/bin/env bash
# dist/remote/<os>-<arch>/custom_editor: the remote development server for the machine this runs on
# (docs/remote.md). It builds the slim custom_editor_server target (the editor's sources without
# the interface: no X11, no Vulkan, runs on a headless server) and puts it where the editor looks
# when it installs a server on a host of that platform. Run it on (or in a container of) each
# platform to package: linux-x86_64, linux-arm64, darwin-arm64, darwin-x86_64.
#
#   scripts/package_remote_server.sh [build-dir] [out-dir]
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="${1:-$ROOT/build-server}"
OUT="${2:-$ROOT/dist/remote}"

case "$(uname -s)" in
	Linux) OS=linux ;;
	Darwin) OS=darwin ;;
	*) echo "unsupported system: $(uname -s)" >&2; exit 2 ;;
esac
case "$(uname -m)" in
	x86_64 | amd64) ARCH=x86_64 ;;
	aarch64 | arm64) ARCH=arm64 ;;
	*) echo "unsupported architecture: $(uname -m)" >&2; exit 2 ;;
esac

cmake -S "$ROOT" -B "$BUILD" -DCMAKE_BUILD_TYPE=Release
cmake --build "$BUILD" --target custom_editor_server --parallel
mkdir -p "$OUT/$OS-$ARCH"
cp "$BUILD/custom_editor_server" "$OUT/$OS-$ARCH/custom_editor"
strip "$OUT/$OS-$ARCH/custom_editor" 2>/dev/null || true
"$OUT/$OS-$ARCH/custom_editor" --version
echo "$OUT/$OS-$ARCH/custom_editor"
