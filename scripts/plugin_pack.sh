#!/usr/bin/env bash
# Packs an Odin plugin folder for the marketplace (docs/plugins.md "Publishing", docs/plans/plugins.md G2):
#   1. zips the folder into <id>-<version>.odinplugin (odin-plugin.toml at the zip's root),
#   2. computes its SHA-256,
#   3. signs that hash (its 64 lowercase hex characters) with your Ed25519 key,
#   4. prints the index.json entry to paste into the index repo (a PR).
#
# usage: scripts/plugin_pack.sh <plugin-folder> --key <ed25519.pem> [--gen-key] [--url <download url>]
#                               [--out <dir>] [--version-only] [--tags a,b] [--icon <url>] [--repo <url>]
#   --key       your private Ed25519 key (PEM). Keep it out of every repository: it is who you are.
#   --gen-key   creates the key first when the file does not exist (chmod 600)
#   --url       where the package will be downloaded from (a GitHub release asset); a relative URL is
#               resolved against the index's own URL. Default: the package's file name
#   --out       where the package goes (default: the current folder)
#   --version-only  print only the version object (to add a version to a listed plugin)
#
# Needs: zip, OpenSSL 3+ (Ed25519 signing; macOS: brew install openssl@3), base64.
set -euo pipefail

die() { echo "plugin_pack: $*" >&2; exit 1; }

folder="" key="" gen_key=0 url="" out="." version_only=0 tags="" icon="" repo=""
while [[ $# -gt 0 ]]; do
	case "$1" in
		--key) key="$2"; shift 2 ;;
		--gen-key) gen_key=1; shift ;;
		--url) url="$2"; shift 2 ;;
		--out) out="$2"; shift 2 ;;
		--version-only) version_only=1; shift ;;
		--tags) tags="$2"; shift 2 ;;
		--icon) icon="$2"; shift 2 ;;
		--repo) repo="$2"; shift 2 ;;
		-h|--help) sed -n '2,18p' "$0"; exit 0 ;;
		-*) die "unknown option $1" ;;
		*) [[ -z "$folder" ]] || die "one folder at a time"; folder="$1"; shift ;;
	esac
done
[[ -n "$folder" ]] || die "usage: plugin_pack.sh <plugin-folder> --key <ed25519.pem> [--gen-key]"
[[ -f "$folder/odin-plugin.toml" ]] || die "$folder has no odin-plugin.toml"
[[ -n "$key" ]] || die "--key <ed25519.pem> is needed (add --gen-key to create one)"

# what would leave the folder by accident: links (zip follows them) and the signing key itself
links="$(find "$folder" -type l -not -path '*/.git/*')"
[[ -z "$links" ]] || die "the folder has symbolic links, which a package cannot hold: $links"
folder_abs="$(cd "$folder" && pwd -P)"
if key_dir="$(cd "$(dirname "$key")" 2>/dev/null && pwd -P)"; then
	case "$key_dir/" in "$folder_abs"/*) die "keep the key outside the plugin folder: it would be published with it" ;; esac
fi

# OpenSSL 3+ (LibreSSL, macOS' /usr/bin/openssl, cannot sign raw Ed25519)
openssl_bin=""
for candidate in "${OPENSSL:-}" openssl /opt/homebrew/opt/openssl@3/bin/openssl /usr/local/opt/openssl@3/bin/openssl; do
	[[ -n "$candidate" ]] || continue
	if command -v "$candidate" >/dev/null 2>&1 && "$candidate" version 2>/dev/null | grep -Eq '^OpenSSL ([3-9]|[1-9][0-9])'; then
		openssl_bin="$candidate"; break
	fi
done
[[ -n "$openssl_bin" ]] || die "OpenSSL 3 or newer is needed for Ed25519 (set OPENSSL=/path/to/openssl)"
command -v zip >/dev/null || die "zip is needed"

if [[ ! -f "$key" ]]; then
	[[ $gen_key == 1 ]] || die "$key does not exist (add --gen-key to create it)"
	mkdir -p "$(dirname "$key")"
	(umask 077 && "$openssl_bin" genpkey -algorithm ed25519 -out "$key")
	echo "plugin_pack: created the Ed25519 key $key — keep it secret, never commit it" >&2
fi

# a top-level string of the manifest (before its first [table])
manifest_value() {
	awk -v key="$1" '
		/^\[/ { exit }
		{
			line = $0
			sub(/^[ \t]+/, "", line)
			if (index(line, key) != 1) next
			rest = substr(line, length(key) + 1)
			sub(/^[ \t]*=[ \t]*/, "", rest)
			if (substr(rest, 1, 1) != "\"") next
			rest = substr(rest, 2)
			end = index(rest, "\"")
			print substr(rest, 1, end - 1)
			exit
		}' "$folder/odin-plugin.toml"
}
id="$(manifest_value id)"
version="$(manifest_value version)"
name="$(manifest_value name)"
description="$(manifest_value description)"
publisher="$(manifest_value publisher)"
odin="$(manifest_value odin)"
[[ -n "$id" && -n "$version" ]] || die "odin-plugin.toml needs id and version"
[[ "$id" =~ ^[a-z0-9][a-z0-9.-]*$ ]] || die "id \"$id\" must be publisher.name in [a-z0-9-.]"
[[ "$version" =~ ^[0-9]+\.[0-9]+\.[0-9]+(-[0-9A-Za-z.-]+)?$ ]] || die "version \"$version\" is not semver"
[[ "$id" == *.* ]] || die "id \"$id\" must be publisher.name"
[[ -n "$publisher" ]] || publisher="${id%%.*}"
# Odin pins the key of the id's first part and refuses a package that names another publisher
[[ "$publisher" == "${id%%.*}" ]] || die "publisher \"$publisher\" must be the first part of the id (\"${id%%.*}\")"
[[ -n "$odin" ]] || odin="^1"

mkdir -p "$out"
out="$(cd "$out" && pwd)"
package="$out/$id-$version.odinplugin"
rm -f "$package"
(cd "$folder" && zip -q -X -r "$package" . -x '.git/*' -x '*.DS_Store' -x '*.pem' -x '*.key')

if command -v sha256sum >/dev/null; then sha="$(sha256sum "$package" | cut -d' ' -f1)"
elif command -v shasum >/dev/null; then sha="$(shasum -a 256 "$package" | cut -d' ' -f1)"
else sha="$("$openssl_bin" dgst -sha256 -r "$package" | cut -d' ' -f1)"; fi
sha="$(printf '%s' "$sha" | tr 'A-F' 'a-f')"

tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT
printf '%s' "$sha" > "$tmp/message"
"$openssl_bin" pkeyutl -sign -inkey "$key" -rawin -in "$tmp/message" -out "$tmp/signature"
signature="$(base64 < "$tmp/signature" | tr -d '\n')"
"$openssl_bin" pkey -in "$key" -pubout -outform DER -out "$tmp/public.der"
public_key="$(tail -c 32 "$tmp/public.der" | base64 | tr -d '\n')"
# checks it as Odin will
"$openssl_bin" pkeyutl -verify -pubin -inkey "$tmp/public.der" -keyform DER -rawin -in "$tmp/message" -sigfile "$tmp/signature" >/dev/null \
	|| die "the signature does not verify"

[[ -n "$url" ]] || url="$(basename "$package")"

json_string() { # a JSON string literal
	local s="$1"
	s="${s//\\/\\\\}"; s="${s//\"/\\\"}"; s="${s//$'\t'/\\t}"; s="${s//$'\n'/\\n}"
	printf '"%s"' "$s"
}
version_json="{ \"version\": $(json_string "$version"), \"odin\": $(json_string "$odin"), \"url\": $(json_string "$url"), \"sha256\": \"$sha\", \"signature\": \"$signature\", \"publisherKey\": \"$public_key\" }"

echo "plugin_pack: $package" >&2
echo "plugin_pack: sha256 $sha" >&2
if [[ $version_only == 1 ]]; then
	echo "$version_json"
	exit 0
fi
tags_json="[]"
if [[ -n "$tags" ]]; then
	tags_json="["
	IFS=',' read -ra parts <<< "$tags"
	for i in "${!parts[@]}"; do
		[[ $i -gt 0 ]] && tags_json+=", "
		tags_json+="$(json_string "${parts[$i]}")"
	done
	tags_json+="]"
fi
cat <<EOF
{
  "id": $(json_string "$id"),
  "name": $(json_string "${name:-$id}"),
  "description": $(json_string "$description"),
  "publisher": $(json_string "$publisher"),
  "repo": $(json_string "$repo"),
  "icon": $(json_string "$icon"),
  "tags": $tags_json,
  "versions": [
    $version_json
  ]
}
EOF
