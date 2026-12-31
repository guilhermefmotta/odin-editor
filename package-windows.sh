#!/usr/bin/env bash
# Builds the Windows zip on macOS / Linux (cross-compiled with MinGW-w64), with the same
# contents as the release zip CI makes. The work is done by scripts/package_windows_local.sh;
# this script only installs what it needs first, like ./init.sh does for the native build.
#
#   ./package-windows.sh              build dist/odin-editor-windows-x64-<version>.zip (+ a copy in ~/Downloads)
#   ./package-windows.sh --no-copy    do not copy the zip to ~/Downloads
#   ./package-windows.sh --clean      delete the Windows build folder (build-win) first
#   ./package-windows.sh --no-deps    skip the dependency check / install
#   ./package-windows.sh --jobs N     number of compilers (default: half the CPUs)
#
# macOS: Homebrew (cmake, mingw-w64, zig, llvm). Linux: apt, dnf or pacman (cmake, mingw-w64,
# zip, llvm; zig or docker for the Linux remote servers).
set -euo pipefail

ROOT="$(cd "$(dirname "$0")" && pwd)"
CLEAN=0
DEPS=1
while [ $# -gt 0 ]; do
	case "$1" in
		--no-copy) export NO_COPY=1 ;;
		--clean) CLEAN=1 ;;
		--no-deps) DEPS=0 ;;
		--jobs) shift; [ $# -gt 0 ] || { echo "error: --jobs needs a number" >&2; exit 2; }; export JOBS="$1" ;;
		--jobs=*) export JOBS="${1#--jobs=}" ;;
		-h|--help) sed -n '2,13p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
		*) echo "error: unknown option $1 (--help)" >&2; exit 2 ;;
	esac
	shift
done

say() { printf '\033[1;36m==>\033[0m %s\n' "$*"; }
die() { printf '\033[1;31merror:\033[0m %s\n' "$*" >&2; exit 1; }
have() { command -v "$1" >/dev/null 2>&1; }

case "$(uname -s)" in
	Darwin) OS=mac ;;
	Linux) OS=linux ;;
	MINGW*|MSYS*|CYGWIN*) die "on Windows build the zip with scripts/package_windows.ps1" ;;
	*) die "unsupported system: $(uname -s)" ;;
esac

# ---- dependencies -----------------------------------------------------------
if [ "$DEPS" = 1 ]; then
	case "$OS" in
	mac)
		have brew || die "Homebrew is required: https://brew.sh"
		missing=()
		have cmake || missing+=(cmake)
		have x86_64-w64-mingw32-g++ || missing+=(mingw-w64)
		have zig || have docker || missing+=(zig)
		have llvm-strip || [ -x "$(brew --prefix llvm 2>/dev/null)/bin/llvm-strip" ] || missing+=(llvm)
		have zip || missing+=(zip)
		if [ ${#missing[@]} -gt 0 ]; then
			say "installing ${missing[*]}"
			brew install "${missing[@]}"
		fi
		;;
	linux)
		if ! have cmake || ! have x86_64-w64-mingw32-g++ || ! have zip || ! have unzip || ! have llvm-strip; then
			say "installing cmake, mingw-w64, zip and llvm"
			if have apt-get; then
				sudo apt-get update
				sudo apt-get install -y cmake g++-mingw-w64-x86-64-posix zip unzip llvm curl
			elif have dnf; then
				sudo dnf install -y cmake mingw64-gcc-c++ zip unzip llvm curl
			elif have pacman; then
				sudo pacman -S --needed --noconfirm cmake mingw-w64-gcc zip unzip llvm curl
			else
				die "unknown package manager: install cmake, mingw-w64 (GCC 13+), zip, unzip and llvm"
			fi
		fi
		have zig || have docker || die "the Linux remote servers need zig (https://ziglang.org/download) or docker"
		;;
	esac
fi

# ---- sources ------------------------------------------------------------------
if [ ! -f "$ROOT/third_party/raven/CMakeLists.txt" ]; then
	if [ -d "$ROOT/.git" ]; then
		say "fetching the Raven submodule"
		git -C "$ROOT" submodule update --init --recursive
	else
		die "third_party/raven is missing (git clone https://github.com/oscar-soirey/Raven third_party/raven)"
	fi
fi

# ---- package --------------------------------------------------------------------
[ "$CLEAN" = 1 ] && { say "removing $ROOT/build-win"; rm -rf "$ROOT/build-win"; }

# ripgrep for Search in Files: the package fails without it, so fetch it up front
if [ ! -f "$ROOT/dist/windows/rg.exe" ]; then
	say "fetching ripgrep for Windows"
	"$ROOT/scripts/fetch_ripgrep.sh" windows-x86_64 "$ROOT/dist/windows" >/dev/null
fi

say "building the Windows package (this takes a while)"
exec "$ROOT/scripts/package_windows_local.sh"
