#!/usr/bin/env bash
# Opens large generated C files in the real editor, renders frames headlessly
# (EDITOR_FRAMES) and prints the time to first frames and the cost of the last one.
# The paste path itself (clipboard + Mod+V) is measured by tests/perf_paste.
#
#   scripts/stress_editor.sh [path/to/custom_editor] [sizes...]
#   e.g. scripts/stress_editor.sh build/custom_editor 10000 100000 1000000
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
EDITOR_BIN="${1:-$ROOT/build/custom_editor}"
shift || true
SIZES=("$@")
[ ${#SIZES[@]} -eq 0 ] && SIZES=(10000 100000 1000000)

if [ ! -x "$EDITOR_BIN" ]; then
	echo "no editor binary at $EDITOR_BIN (build it first: cmake --build build)" >&2
	exit 2
fi
# macOS: MoltenVK from Homebrew is keg-only
if [ "$(uname)" = "Darwin" ] && [ -d /opt/homebrew/opt/molten-vk/lib ]; then
	export DYLD_LIBRARY_PATH="/opt/homebrew/opt/molten-vk/lib${DYLD_LIBRARY_PATH:+:$DYLD_LIBRARY_PATH}"
fi

WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT

make_code() { # size file
	local chunk='/* Renderer: batches draw calls by material. */
typedef struct Batch { uint32_t material_id; uint32_t count; float transforms[64][16]; } Batch;

static int batch_push(Batch* batch, const float* transform, const char* label) {
	if (batch->count >= 64) {
		fprintf(stderr, "batch %u full while adding \"%s\"\n", batch->material_id, label);
		return -1; // the caller flushes and retries
	}
	memcpy(batch->transforms[batch->count++], transform, sizeof(float) * 16);
	return (int)batch->count;
}
'
	: > "$2"
	while [ "$(wc -c < "$2")" -lt "$1" ]; do printf '%s\n' "$chunk$chunk$chunk$chunk$chunk$chunk$chunk$chunk" >> "$2"; done
	head -c "$1" "$2" > "$2.cut" && mv "$2.cut" "$2"
}

for size in "${SIZES[@]}"; do
	file="$WORK/stress_$size.c"
	make_code "$size" "$file"
	start=$(python3 -c 'import time; print(time.time())')
	out=$(EDITOR_FRAMES=60 "$EDITOR_BIN" "$file" 2>&1 | grep "last frame" || true)
	end=$(python3 -c 'import time; print(time.time())')
	total=$(python3 -c "print(f'{($end-$start)*1000:.0f}')")
	printf '%8s chars: start + open + 60 frames = %6s ms | %s\n' "$size" "$total" "${out:-no stats (did it start?)}"
done
