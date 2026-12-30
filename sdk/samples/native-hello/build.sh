#!/bin/sh
# Builds bin/<platform>/native-hello for this machine (cc), and the Linux ones with zig when it is
# installed (zig cc -target x86_64-linux-musl: static, any distribution).
#   sdk/samples/native-hello/build.sh
set -eu
cd "$(dirname "$0")"
case "$(uname -s)" in Darwin) os=macos ;; Linux) os=linux ;; *) os=unknown ;; esac
case "$(uname -m)" in x86_64 | amd64) arch=x86_64 ;; arm64 | aarch64) arch=arm64 ;; *) arch=unknown ;; esac
mkdir -p "bin/$os-$arch"
${CC:-cc} -O2 -o "bin/$os-$arch/native-hello" src/main.c
echo "bin/$os-$arch/native-hello"
if command -v zig >/dev/null 2>&1; then
	for a in x86_64 aarch64; do
		p=linux-$([ $a = aarch64 ] && echo arm64 || echo x86_64)
		[ "$p" = "$os-$arch" ] && continue
		mkdir -p "bin/$p"
		zig cc -O2 -target $a-linux-musl -o "bin/$p/native-hello" src/main.c
		echo "bin/$p/native-hello"
	done
fi
