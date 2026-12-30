#!/usr/bin/env bash
# dist/remote/<os>-<arch>/odin-server: the remote development server (docs/remote.md,
# "Packaging"), the slim odin-server target (the editor's sources without the interface:
# no X11, no Vulkan; it runs on a headless host and in a container). The editor finds them next to
# its executable (<exe dir>/remote/<os>-<arch>/, a macOS .app's Resources/remote/, a build tree's
# dist/remote/) and installs the one a host needs over the connection.
#
#   scripts/package_remote_server.sh [targets...] [--out DIR]
#
# targets: native (this machine's platform), linux-x86_64, linux-arm64, all (the three; the
# default). Linux builds from any machine:
#   1. zig (https://ziglang.org): `zig c++ -target <arch>-linux-gnu.2.17` as the compiler (static
#      libstdc++, glibc 2.17+: any distribution of the last decade); else
#   2. docker buildx: the build in a debian container of that platform (QEMU emulates arm64 on x86); else
#   3. a Linux machine of that architecture: `scripts/package_remote_server.sh native` there.
# A target with none of these is skipped with the steps to do it by hand (exit code 0 unless
# nothing was built). JOBS=n bounds the compilers (default 4). SERVER_USE_ZIG=1 builds this
# machine's Linux platform with zig too (glibc 2.17+, as the others; CI does).
# Beside each server goes odin-plugin-host (plugins with code run on the remote next to the server,
# docs/plans/plugins.md B1, P6): built when the tree has that target; REQUIRE_PLUGIN_HOST=1 (release
# packaging) makes a platform without it an error instead of a warning.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OUT="$ROOT/dist/remote"
JOBS="${JOBS:-4}"
TARGETS=()
while [ $# -gt 0 ]; do
	case "$1" in
		--out) OUT="$2"; shift 2 ;;
		all) TARGETS+=(native linux-x86_64 linux-arm64); shift ;;
		native | linux-x86_64 | linux-arm64) TARGETS+=("$1"); shift ;;
		-h | --help) sed -n '2,23p' "$0"; exit 0 ;;
		*) echo "unknown target: $1 (native, linux-x86_64, linux-arm64, all)" >&2; exit 2 ;;
	esac
done
[ ${#TARGETS[@]} -eq 0 ] && TARGETS=(native linux-x86_64 linux-arm64)

case "$(uname -s)" in Linux) HOST_OS=linux ;; Darwin) HOST_OS=darwin ;; *) HOST_OS=unknown ;; esac
case "$(uname -m)" in x86_64 | amd64) HOST_ARCH=x86_64 ;; aarch64 | arm64) HOST_ARCH=arm64 ;; *) HOST_ARCH=unknown ;; esac
NATIVE="$HOST_OS-$HOST_ARCH"

built=0
skipped=()

install_binary() { # <binary> <platform>
	mkdir -p "$OUT/$2"
	cp "$1" "$OUT/$2/odin-server"
	chmod 755 "$OUT/$2/odin-server"
	echo "→ $OUT/$2/odin-server ($(wc -c < "$OUT/$2/odin-server" | tr -d ' ') bytes)"
	built=$((built + 1))
}

# the build tree has the odin-plugin-host target
has_plugin_host() { grep -q "/odin-plugin-host.dir" "$1/CMakeFiles/TargetDirectories.txt" 2>/dev/null; }

install_plugin_host() { # <binary> <platform>
	cp "$1" "$OUT/$2/odin-plugin-host"
	chmod 755 "$OUT/$2/odin-plugin-host"
	echo "→ $OUT/$2/odin-plugin-host ($(wc -c < "$OUT/$2/odin-plugin-host" | tr -d ' ') bytes)"
}

no_plugin_host() { # <platform>
	if [ "${REQUIRE_PLUGIN_HOST:-0}" = 1 ]; then
		echo "error: no odin-plugin-host for $1 (REQUIRE_PLUGIN_HOST=1): plugins with code would not run on such hosts" >&2
		exit 1
	fi
	echo "warning: no odin-plugin-host for $1: plugins with code will not run on such hosts" >&2
}

# builds and installs odin-plugin-host from a configured tree, or says it is missing
plugin_host_from() { # <build dir> <platform> [strip]
	if has_plugin_host "$1"; then
		cmake --build "$1" --target odin-plugin-host --parallel "$JOBS"
		[ "${3:-}" = strip ] && { strip "$1/odin-plugin-host" 2>/dev/null || true; }
		install_plugin_host "$1/odin-plugin-host" "$2"
	else
		no_plugin_host "$2"
	fi
}

build_native() {
	local dir="$ROOT/build-server/$NATIVE"
	cmake -S "$ROOT" -B "$dir" -DCMAKE_BUILD_TYPE=Release -DEDITOR_SERVER_ONLY=ON >/dev/null
	cmake --build "$dir" --target odin-server --parallel "$JOBS"
	strip "$dir/odin-server" 2>/dev/null || true
	"$dir/odin-server" --version
	install_binary "$dir/odin-server" "$NATIVE"
	plugin_host_from "$dir" "$NATIVE" strip
}

build_zig() { # <arch: x86_64 | aarch64> <platform>
	local dir="$ROOT/build-server/$2" tc="$ROOT/build-server/$2/zig-toolchain.cmake"
	mkdir -p "$dir"
	# CMake takes a compiler without arguments: one wrapper per tool
	for tool in cc c++ ar ranlib; do
		case "$tool" in cc | c++) target="-target $1-linux-gnu.2.17" ;; *) target="" ;; esac
		printf '#!/bin/sh\nexec zig %s %s "$@"\n' "$tool" "$target" > "$dir/zig-$tool"
		chmod +x "$dir/zig-$tool"
	done
	cat > "$tc" <<TC
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR $1)
set(CMAKE_C_COMPILER "$dir/zig-cc")
set(CMAKE_CXX_COMPILER "$dir/zig-c++")
set(CMAKE_AR "$dir/zig-ar")
set(CMAKE_RANLIB "$dir/zig-ranlib")
TC
	# no Sentry in the cross-built servers: sentry-native's Linux transport needs libcurl for the
	# target, which a zig cross build does not have (the DSN of CI's secret would turn it on)
	env -u ODIN_SENTRY_DSN cmake -S "$ROOT" -B "$dir" -DCMAKE_BUILD_TYPE=Release -DEDITOR_SERVER_ONLY=ON -DCMAKE_TOOLCHAIN_FILE="$tc" >/dev/null
	cmake --build "$dir" --target odin-server --parallel "$JOBS"
	install_binary "$dir/odin-server" "$2"
	plugin_host_from "$dir" "$2"
}

build_docker() { # <docker platform: linux/amd64 | linux/arm64> <platform>
	local dir="$ROOT/build-server/$2"
	mkdir -p "$dir"
	docker buildx build --platform "$1" --file - --output "type=local,dest=$dir/out" "$ROOT" <<'DOCKERFILE'
FROM debian:bullseye AS build
RUN apt-get update && apt-get install -y --no-install-recommends g++ cmake make git ca-certificates && rm -rf /var/lib/apt/lists/*
COPY . /src
RUN cmake -S /src -B /b -DCMAKE_BUILD_TYPE=Release -DEDITOR_SERVER_ONLY=ON \
 && cmake --build /b --target odin-server --parallel 4 && strip /b/odin-server \
 && mkdir /out && cp /b/odin-server /out/ \
 && if grep -q /odin-plugin-host.dir /b/CMakeFiles/TargetDirectories.txt; then \
      cmake --build /b --target odin-plugin-host --parallel 4 && strip /b/odin-plugin-host && cp /b/odin-plugin-host /out/; fi
FROM scratch
COPY --from=build /out/ /
DOCKERFILE
	install_binary "$dir/out/odin-server" "$2"
	if [ -f "$dir/out/odin-plugin-host" ]; then install_plugin_host "$dir/out/odin-plugin-host" "$2"; else no_plugin_host "$2"; fi
}

manual_steps() { # <platform>
	cat >&2 <<MSG
skipped $1: no zig, no docker buildx here, and this is $NATIVE. To make it:
  - install zig (brew install zig / https://ziglang.org/download) and run this script again, or
  - on a $1 machine (or a container of that platform):
      git clone <this repository> && cd custom-editor && scripts/package_remote_server.sh native
    then copy dist/remote/$1/odin-server into this tree's dist/remote/$1/.
MSG
	skipped+=("$1")
}

for t in "${TARGETS[@]}"; do
	[ "$t" = native ] && t="$NATIVE"
	if [ "$t" = "$NATIVE" ] && ! { [ "${SERVER_USE_ZIG:-0}" = 1 ] && [ "$HOST_OS" = linux ]; }; then build_native; continue; fi
	arch="${t#linux-}"
	zig_arch=$([ "$arch" = arm64 ] && echo aarch64 || echo x86_64)
	docker_platform=$([ "$arch" = arm64 ] && echo linux/arm64 || echo linux/amd64)
	if command -v zig >/dev/null 2>&1; then build_zig "$zig_arch" "$t"
	elif command -v docker >/dev/null 2>&1 && docker buildx version >/dev/null 2>&1; then build_docker "$docker_platform" "$t"
	else manual_steps "$t"
	fi
done

echo "built $built server binar$([ $built = 1 ] && echo y || echo ies) in $OUT${skipped[*]:+; skipped: ${skipped[*]}}"
[ $built -gt 0 ]
