#!/usr/bin/env bash
# Regenerates the sample marketplace (tests/fixtures/plugins-index): the sample plugins of src/ packed
# and signed with scripts/plugin_pack.sh, the icons, and the index files the unit tests and the E2E
# runs read (package URLs relative to the index, so file:// works from any checkout).
#
# TEST ONLY: nothing here is a real plugin or a real publisher, and the keys must never be trusted.
# The signing keys are made here in a temporary folder and thrown away at the end: only their public
# halves end up in the index files (never commit a private key). Running it again gives new keys and
# new signatures; the tests read whatever is in the index, so they keep passing.
#
#   index.json     every sample: two versions, permissions, a plugin for API ^2 (not installable),
#                  a tampered package (bad SHA-256), a bad signature, a second acme plugin signed by
#                  another key (the key change warning), a revoked version
#   index-v1.json  only odin.hello-theme 1.0.0           (E2E: install)
#   index-v2.json  odin.hello-theme 1.0.0 and 1.1.0     (E2E: the update)
#   index-v3.json  index-v2 + 1.1.0 revoked              (E2E: the kill switch)
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
pack="$here/../../../scripts/plugin_pack.sh"
keys="$(mktemp -d)"
trap 'rm -rf "$keys"' EXIT
rm -rf "$here/packages" "$here/icons"
mkdir -p "$here/packages" "$here/icons"

# 64x64 rounded-square icons, one color each (PNG written by hand: no image library needed)
python3 - "$here/icons" <<'PY'
import struct, sys, zlib, os
out = sys.argv[1]
def png(path, rgb):
    w = h = 64
    rows = []
    for y in range(h):
        row = bytearray([0])
        for x in range(w):
            # a rounded square (radius 14), a lighter band at the top
            dx = max(14 - x, x - (w - 15), 0); dy = max(14 - y, y - (h - 15), 0)
            inside = dx * dx + dy * dy <= 14 * 14
            k = 1.15 if y < 22 else 1.0
            r, g, b = (min(255, int(c * k)) for c in rgb)
            row += bytes([r, g, b, 255 if inside else 0])
        rows.append(bytes(row))
    raw = zlib.compress(b"".join(rows), 9)
    def chunk(t, d): return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xffffffff)
    data = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)) + chunk(b"IDAT", raw) + chunk(b"IEND", b"")
    open(os.path.join(out, path), "wb").write(data)
for name, rgb in {"hello-theme": (175, 82, 222), "gh-status": (48, 48, 52), "go-snippets": (0, 173, 216),
                  "future-tools": (142, 142, 147), "docker-tools": (36, 150, 237), "compose-lint": (52, 199, 89),
                  "tampered": (255, 149, 0), "bad-signature": (255, 59, 48)}.items():
    png(name + ".png", rgb)
PY

entry() { # folder key [extra pack args]: the version object
	local folder="$1" key="$2"; shift 2
	"$pack" "$here/src/$folder" --key "$keys/$key.pem" --gen-key --out "$here/packages" --version-only \
		--url "packages/$(awk -F'"' '/^id *=/{id=$2} /^version *=/{v=$2} END{print id "-" v ".odinplugin"}' "$here/src/$folder/odin-plugin.toml")" "$@" 2>/dev/null
}

hello1="$(entry hello-theme-1.0.0 odin)"
hello2="$(entry hello-theme-1.1.0 odin)"
gh1="$(entry gh-status-1.0.0 odin)"
gh2="$(entry gh-status-1.1.0 odin)"
snip="$(entry go-snippets-1.0.0 odin)"
future="$(entry future-tools-1.0.0 odin)"
docker="$(entry docker-tools-1.0.0 acme)"
compose="$(entry compose-lint-1.0.0 acme2)"
tampered="$(entry tampered-1.0.0 odin)"
# tampered: the package changed after it was signed (its SHA-256 no longer matches the index)
printf 'tampered' >> "$here/packages/odin.tampered-1.0.0.odinplugin"
# bad signature: signed by one key, the index names another
badsig="$(entry bad-signature-1.0.0 other)"
odin_key="$(printf '%s' "$hello1" | sed -E 's/.*"publisherKey": "([^"]+)".*/\1/')"
badsig="$(printf '%s' "$badsig" | sed -E "s|\"publisherKey\": \"[^\"]+\"|\"publisherKey\": \"$odin_key\"|")"

plugin() { # id name publisher description tags icon versions...
	local id="$1" name="$2" publisher="$3" description="$4" tags="$5" icon="$6"; shift 6
	local versions="" v
	for v in "$@"; do versions+="${versions:+,
        }$v"; done
	cat <<EOF
    {
      "id": "$id", "name": "$name", "publisher": "$publisher",
      "description": "$description",
      "repo": "https://github.com/odin-editor/plugins-samples", "icon": "icons/$icon.png", "tags": [$tags],
      "versions": [
        $versions
      ]
    }
EOF
}

p_hello_all="$(plugin odin.hello-theme "Hello Theme" odin "A calm purple theme in light and dark, on Odin's macOS shapes." '"theme", "purple"' hello-theme "$hello2" "$hello1")"
p_hello_1="$(plugin odin.hello-theme "Hello Theme" odin "A calm purple theme in light and dark, on Odin's macOS shapes." '"theme", "purple"' hello-theme "$hello1")"
p_gh="$(plugin odin.gh-status "GitHub Status" odin "Your pull requests and checks in the status bar." '"github", "status-bar"' gh-status "$gh2" "$gh1")"
p_snip="$(plugin odin.go-snippets "Go Snippets" odin "Snippets for Go: tests, table-driven tests, error checks." '"go", "snippets"' go-snippets "$snip")"
p_future="$(plugin odin.future-tools "Future Tools" odin "Needs plugin API 2 (a newer Odin)." '"api2"' future-tools "$future")"
p_docker="$(plugin acme.docker-tools "Docker Tools" acme "Compose up / down, logs and a Dockerfile language." '"docker", "containers"' docker-tools "$docker")"
p_compose="$(plugin acme.compose-lint "Compose Lint" acme "Checks docker-compose.yml as you type." '"docker", "lint"' compose-lint "$compose")"
p_tampered="$(plugin odin.tampered "Tampered Sample" odin "A package changed after it was signed: Odin refuses it." '"test"' tampered "$tampered")"
p_badsig="$(plugin odin.bad-signature "Bad Signature Sample" odin "Signed by a key that is not its publisher's: Odin refuses it." '"test"' bad-signature "$badsig")"

index() { # file revoked plugins...
	local file="$1" revoked="$2"; shift 2
	local body="" p
	for p in "$@"; do body+="${body:+,
}$p"; done
	cat > "$here/$file" <<EOF
{
  "comment": "TEST FIXTURE, made by make_fixtures.sh: sample plugins, throwaway test-only keys",
  "version": 1,
  "plugins": [
$body
  ],
  "revoked": [$revoked]
}
EOF
}

index index.json '
    { "id": "odin.go-snippets", "versions": ["0.9.0"], "reason": "Sample: an old version with a bug" }
  ' "$p_hello_all" "$p_gh" "$p_snip" "$p_future" "$p_docker" "$p_compose" "$p_tampered" "$p_badsig"
index index-v1.json '' "$p_hello_1"
index index-v2.json '' "$p_hello_all"
index index-v3.json '
    { "id": "odin.hello-theme", "versions": ["1.1.0"], "reason": "Sample revocation: this version was pulled (the kill switch)" }
  ' "$p_hello_all"
echo "fixtures written to $here (keys discarded)"
