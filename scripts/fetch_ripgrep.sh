#!/usr/bin/env bash
# Puts ripgrep's `rg` (`rg.exe` on Windows) of the version pinned in scripts/ripgrep.json into a folder:
# the official BurntSushi/ripgrep release archive, downloaded once into a cache (.cache/ripgrep/, gitignored;
# RIPGREP_CACHE to move it) and checked against the SHA-256 pinned there before anything is extracted.
# Search in Files and the bots' `search` tool use the rg found next to the editor (src/features/ripgrep).
#
#   scripts/fetch_ripgrep.sh <platform> <dest-dir>
#
# platform: darwin-arm64, darwin-x86_64, linux-x86_64, linux-arm64, windows-x86_64, or native (this machine's).
# Prints the path of the binary. Needs curl, tar (and unzip or a tar that reads zip for Windows).
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
LOCK="$ROOT/scripts/ripgrep.json"
CACHE="${RIPGREP_CACHE:-$ROOT/.cache/ripgrep}"
[ $# -eq 2 ] || { sed -n '2,10p' "$0" >&2; exit 2; }
PLATFORM="$1"
DEST="$2"

if [ "$PLATFORM" = native ]; then
	case "$(uname -s)" in Linux) os=linux ;; Darwin) os=darwin ;; MINGW* | MSYS* | CYGWIN*) os=windows ;; *) echo "unknown system $(uname -s)" >&2; exit 2 ;; esac
	case "$(uname -m)" in x86_64 | amd64) arch=x86_64 ;; aarch64 | arm64) arch=arm64 ;; *) echo "unknown machine $(uname -m)" >&2; exit 2 ;; esac
	PLATFORM="$os-$arch"
fi

VERSION="$(sed -n 's/^ *"version": *"\([^"]*\)".*/\1/p' "$LOCK")"
LINE="$(grep "\"$PLATFORM\":" "$LOCK" || true)"
ASSET="$(printf '%s' "$LINE" | sed -n 's/.*"asset": *"\([^"]*\)".*/\1/p')"
SHA="$(printf '%s' "$LINE" | sed -n 's/.*"sha256": *"\([0-9a-f]*\)".*/\1/p')"
[ -n "$VERSION" ] && [ -n "$ASSET" ] && [ ${#SHA} -eq 64 ] || { echo "no ripgrep for $PLATFORM in $LOCK" >&2; exit 2; }

sha256_of() {
	if command -v sha256sum >/dev/null 2>&1; then sha256sum "$1" | cut -d' ' -f1
	else shasum -a 256 "$1" | cut -d' ' -f1; fi
}

mkdir -p "$CACHE"
ARCHIVE="$CACHE/$ASSET"
if [ ! -f "$ARCHIVE" ] || [ "$(sha256_of "$ARCHIVE")" != "$SHA" ]; then
	URL="https://github.com/BurntSushi/ripgrep/releases/download/$VERSION/$ASSET"
	echo "downloading $URL" >&2
	curl -fsSL --retry 3 -o "$ARCHIVE.part" "$URL"
	GOT="$(sha256_of "$ARCHIVE.part")"
	if [ "$GOT" != "$SHA" ]; then
		rm -f "$ARCHIVE.part"
		echo "SHA-256 mismatch for $ASSET: expected $SHA, got $GOT" >&2
		exit 1
	fi
	mv -f "$ARCHIVE.part" "$ARCHIVE"
fi

# extracted in a fresh folder of its own, only the binary taken from it
WORK="$(mktemp -d "${TMPDIR:-/tmp}/odin-rg.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT
case "$ASSET" in
	*.zip)
		# unzip, else Windows' own bsdtar (reads zip; Git Bash's GNU tar does not), else Python
		WIN_TAR="${SYSTEMROOT:-${WINDIR:-}}/System32/tar.exe"
		if command -v unzip >/dev/null 2>&1; then unzip -q "$ARCHIVE" -d "$WORK"
		elif [ -n "${SYSTEMROOT:-${WINDIR:-}}" ] && [ -x "$(cygpath -u "$WIN_TAR" 2>/dev/null || echo "$WIN_TAR")" ]; then
			"$(cygpath -u "$WIN_TAR" 2>/dev/null || echo "$WIN_TAR")" -xf "$(cygpath -w "$ARCHIVE" 2>/dev/null || echo "$ARCHIVE")" -C "$(cygpath -w "$WORK" 2>/dev/null || echo "$WORK")"
		elif command -v python3 >/dev/null 2>&1 || command -v python >/dev/null 2>&1; then
			"$(command -v python3 || command -v python)" -c 'import sys, zipfile; zipfile.ZipFile(sys.argv[1]).extractall(sys.argv[2])' "$ARCHIVE" "$WORK"
		elif tar --version 2>/dev/null | grep -qi bsdtar; then tar -xf "$ARCHIVE" -C "$WORK"
		else echo "no tool to extract $ASSET (unzip, bsdtar or python)" >&2; exit 1; fi
		BIN=rg.exe ;;
	*) tar -xzf "$ARCHIVE" -C "$WORK"; BIN=rg ;;
esac
FOUND="$(find "$WORK" -type f -name "$BIN" | head -1)"
[ -n "$FOUND" ] || { echo "no $BIN in $ASSET" >&2; exit 1; }
mkdir -p "$DEST"
cp "$FOUND" "$DEST/$BIN"
chmod 755 "$DEST/$BIN"
echo "$DEST/$BIN"
