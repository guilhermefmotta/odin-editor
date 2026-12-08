#!/usr/bin/env bash
# Uploads the debug information of an Odin build to Sentry, so its crash reports show function names
# and lines (docs/crash-reporting.md). Uses sentry-cli and ITS login (~/.sentryclirc or
# SENTRY_AUTH_TOKEN, as sentry-cli reads them): this script handles no token.
#
#   scripts/upload_symbols.sh [--org ORG] [--project PROJECT] [--version V] [--dry-run] [files...]
# --version: the build's version ("Odin version ..." of its configure step) when the binary cannot
# be run here (a Windows .exe)
#
# files: what to upload; by default what a build left behind:
#   macOS    build/odin-editor (+ odin-server): a .dSYM is made with dsymutil next to it
#   Windows  dist/windows/odin-editor.exe and dist/windows/odin-editor.exe.debug
#            (JOBS=4 ODIN_SYMBOLS=1 scripts/build_windows_mingw.sh makes the .debug)
#   Linux    build/odin-editor (+ build/odin-editor.debug when split)
# The organization and project: --org / --project, else SENTRY_ORG / SENTRY_PROJECT, else the
# gitignored .sentry.local at the repository's root (lines "SENTRY_ORG=..." and "SENTRY_PROJECT=...").
# Without sentry-cli, an organization or a project it does nothing (and says so).
# The release is odin-editor@<version>, the version the binary reports (git describe at configure time).
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"

ORG="${SENTRY_ORG:-}"
PROJECT="${SENTRY_PROJECT:-}"
DRY=0
VERSION_GIVEN=""
FILES=()
while [ $# -gt 0 ]; do
	case "$1" in
	--org) ORG="$2"; shift 2 ;;
	--project) PROJECT="$2"; shift 2 ;;
	--dry-run) DRY=1; shift ;;
	--version) VERSION_GIVEN="$2"; shift 2 ;;
	-h|--help) sed -n '2,19p' "$0"; exit 0 ;;
	*) FILES+=("$1"); shift ;;
	esac
done

# .sentry.local: read as data (KEY=value), never sourced
if [ -f "$ROOT/.sentry.local" ]; then
	while IFS='=' read -r key value; do
		value="${value%\"}"; value="${value#\"}"
		case "$key" in
		SENTRY_ORG) [ -n "$ORG" ] || ORG="$value" ;;
		SENTRY_PROJECT) [ -n "$PROJECT" ] || PROJECT="$value" ;;
		esac
	done < "$ROOT/.sentry.local"
fi

if ! command -v sentry-cli >/dev/null 2>&1; then
	echo "upload_symbols: sentry-cli is not installed (https://docs.sentry.io/cli/): nothing uploaded"
	exit 0
fi
if [ -z "$ORG" ] || [ -z "$PROJECT" ]; then
	echo "upload_symbols: no organization / project (--org/--project, SENTRY_ORG/SENTRY_PROJECT or .sentry.local): nothing uploaded"
	exit 0
fi

if [ ${#FILES[@]} -eq 0 ]; then
	for f in "$ROOT/build/odin-editor" "$ROOT/build/odin-server" "$ROOT/build/odin-editor.debug" \
		"$ROOT/dist/windows/odin-editor.exe" "$ROOT/dist/windows/odin-editor.exe.debug"; do
		[ -f "$f" ] && FILES+=("$f")
	done
fi
if [ ${#FILES[@]} -eq 0 ]; then
	echo "upload_symbols: no build found (build/odin-editor, dist/windows/odin-editor.exe): nothing uploaded"
	exit 0
fi

# the version: what the binary itself reports
VERSION="$VERSION_GIVEN"
[ -n "$VERSION" ] || for f in "${FILES[@]}"; do
	case "$f" in *.debug|*.exe) continue ;; esac
	if [ -x "$f" ]; then
		VERSION="$("$f" --version 2>/dev/null | awk '{ print $2; exit }')" || true
		[ -n "$VERSION" ] && break
	fi
done
[ -n "$VERSION" ] || VERSION="$(git -C "$ROOT" describe --tags --always --dirty 2>/dev/null || echo dev)"
RELEASE="odin-editor@$VERSION"

# macOS: the DWARF of a Mach-O binary into a .dSYM (a no-op without -g: ODIN_SEPARATE_DEBUG_INFO=ON)
UPLOAD=()
for f in "${FILES[@]}"; do
	UPLOAD+=("$f")
	if [ "$(uname)" = "Darwin" ] && file "$f" | grep -q "Mach-O"; then
		if dsymutil "$f" -o "$f.dSYM" 2>/dev/null; then UPLOAD+=("$f.dSYM"); fi
	fi
done

run() {
	echo "+ $*"
	[ "$DRY" -eq 1 ] || "$@"
}
run sentry-cli releases --org "$ORG" --project "$PROJECT" new "$RELEASE"
run sentry-cli debug-files upload --org "$ORG" --project "$PROJECT" --include-sources "${UPLOAD[@]}"
run sentry-cli releases --org "$ORG" --project "$PROJECT" finalize "$RELEASE"
[ "$DRY" -eq 1 ] && echo "upload_symbols: $RELEASE (dry run: nothing uploaded)" || echo "upload_symbols: $RELEASE uploaded"
