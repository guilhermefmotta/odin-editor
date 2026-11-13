#!/usr/bin/env bash
# Installs what the build needs, compiles Custom Editor and opens it.
#
#   ./init.sh                 build (Release) and open the last session
#   ./init.sh ~/dev/project   build and open a folder (or files)
#   ./init.sh --debug ...     Debug build (reads ui/ from the source tree)
#   ./init.sh --no-run        only build
#   ./init.sh --clean ...     delete the build folder first
#   ./init.sh --no-deps ...   skip the dependency check / install
#
# macOS: Homebrew (cmake, molten-vk). Linux: apt, dnf or pacman (cmake, a
# C++20 compiler, Vulkan headers and loader). Windows: use Git Bash with
# Visual Studio 2022 and the Vulkan SDK installed; this script then only builds.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")" && pwd)"
BUILD_TYPE=Release
RUN=1
CLEAN=0
DEPS=1
ARGS=()
for arg in "$@"; do
	case "$arg" in
		--debug) BUILD_TYPE=Debug ;;
		--no-run) RUN=0 ;;
		--clean) CLEAN=1 ;;
		--no-deps) DEPS=0 ;;
		-h|--help) sed -n '2,13p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
		*) ARGS+=("$arg") ;;
	esac
done
BUILD_DIR="$ROOT/build"
[ "$BUILD_TYPE" = Debug ] && BUILD_DIR="$ROOT/build-debug"

say() { printf '\033[1;36m==>\033[0m %s\n' "$*"; }
die() { printf '\033[1;31merror:\033[0m %s\n' "$*" >&2; exit 1; }
have() { command -v "$1" >/dev/null 2>&1; }

case "$(uname -s)" in
	Darwin) OS=mac ;;
	Linux) OS=linux ;;
	MINGW*|MSYS*|CYGWIN*) OS=windows ;;
	*) die "unsupported system: $(uname -s)" ;;
esac

# ---- dependencies -----------------------------------------------------------
if [ "$DEPS" = 1 ]; then
	case "$OS" in
	mac)
		have brew || die "Homebrew is required: https://brew.sh"
		missing=()
		have cmake || missing+=(cmake)
		brew list molten-vk >/dev/null 2>&1 || missing+=(molten-vk)
		if [ ${#missing[@]} -gt 0 ]; then
			say "installing ${missing[*]}"
			brew install "${missing[@]}"
		fi
		have clang++ || die "install the Xcode command line tools: xcode-select --install"
		;;
	linux)
		if ! have cmake || ! have c++ || ! { [ -f /usr/include/vulkan/vulkan.h ] || pkg-config --exists vulkan 2>/dev/null; }; then
			say "installing build tools and Vulkan"
			if have apt-get; then
				sudo apt-get update
				sudo apt-get install -y cmake g++ pkg-config libvulkan-dev mesa-vulkan-drivers \
					libx11-dev libxrandr-dev libxinerama-dev libxcursor-dev libxi-dev libwayland-dev libxkbcommon-dev
			elif have dnf; then
				sudo dnf install -y cmake gcc-c++ pkgconf vulkan-loader-devel mesa-vulkan-drivers \
					libX11-devel libXrandr-devel libXinerama-devel libXcursor-devel libXi-devel wayland-devel libxkbcommon-devel
			elif have pacman; then
				sudo pacman -S --needed --noconfirm cmake gcc pkgconf vulkan-icd-loader vulkan-headers \
					libx11 libxrandr libxinerama libxcursor libxi wayland libxkbcommon
			else
				die "unknown package manager: install cmake, a C++20 compiler (GCC 13+) and the Vulkan headers"
			fi
		fi
		;;
	windows)
		have cmake || die "install CMake, Visual Studio 2022 (C++ workload) and the Vulkan SDK"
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

# ---- build --------------------------------------------------------------------
[ "$CLEAN" = 1 ] && { say "removing $BUILD_DIR"; rm -rf "$BUILD_DIR"; }

jobs=4
if have nproc; then jobs=$(nproc); elif have sysctl; then jobs=$(sysctl -n hw.ncpu); fi

GEN=()
have ninja && [ ! -f "$BUILD_DIR/CMakeCache.txt" ] && GEN=(-G Ninja)

say "configuring ($BUILD_TYPE)"
cmake -S "$ROOT" -B "$BUILD_DIR" -DCMAKE_BUILD_TYPE="$BUILD_TYPE" "${GEN[@]}" >/dev/null
say "building with $jobs jobs"
cmake --build "$BUILD_DIR" --config "$BUILD_TYPE" -j "$jobs"

BIN="$BUILD_DIR/custom_editor"
[ "$OS" = windows ] && { BIN="$BUILD_DIR/$BUILD_TYPE/custom_editor.exe"; [ -f "$BIN" ] || BIN="$BUILD_DIR/custom_editor.exe"; }
[ -x "$BIN" ] || [ -f "$BIN" ] || die "build finished but $BIN is missing"
say "built $BIN"

# ---- run ----------------------------------------------------------------------
[ "$RUN" = 1 ] || exit 0
if [ "$OS" = mac ]; then
	# MoltenVK from Homebrew is keg-only: the loader must be told where it is
	VK_LIB="$(brew --prefix molten-vk 2>/dev/null)/lib"
	export DYLD_LIBRARY_PATH="$VK_LIB${DYLD_LIBRARY_PATH:+:$DYLD_LIBRARY_PATH}"
fi
say "opening Custom Editor"
exec "$BIN" "${ARGS[@]+"${ARGS[@]}"}"
