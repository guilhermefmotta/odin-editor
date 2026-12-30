#!/usr/bin/env bash
# The plugin marketplace end to end in the real editor, against the sample index of
# tests/fixtures/plugins-index over file:// (no network, a temporary home, no engine is started):
# browse, install, update, revoked; permissions; the refusals (bad hash, bad signature, changed key).
#   usage: tests/plugin_market_e2e.sh <path to odin-editor> [folder for screenshots]
set -euo pipefail
editor="$1"
shots="${2:-}"
here="$(cd "$(dirname "$0")" && pwd)"
fixtures="$here/fixtures/plugins-index"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
unset CLAUDE_CONFIG_DIR ODIN_PLUGINS_INDEX
export HOME="$work/home" XDG_CONFIG_HOME="$work/home/.config" APPDATA="$work/home/.config" ODIN_NO_CRASH_UPLOAD=1
export ODIN_CLAUDE_CMD="$here/fakes/fake_claude.py"
mkdir -p "$XDG_CONFIG_HOME/odin" "$work/bin" "$work/ws"
cp -R "$fixtures/workspace/." "$work/ws/"
for name in claude codex codex-acp gemini kiro-cli opencode; do
	printf '#!/bin/sh\nexit 1\n' > "$work/bin/$name"
	chmod +x "$work/bin/$name"
done
export PATH="$work/bin:$PATH"
config="$XDG_CONFIG_HOME/odin"
plugins="$config/plugins"

failed=0
run() { # name commands: the editor driven by them, its stderr in $work/<name>.log
	EDITOR_FRAMES="${FRAMES:-500}" EDITOR_RUN="$2" "$editor" "$work/ws" > /dev/null 2> "$work/$1.log" || { echo "FAIL $1: the editor exited with $?"; failed=1; }
	log="$work/$1.log"
}
has() { grep -qF -- "$1" "$log" || { echo "FAIL $(basename "$log" .log): expected: $1"; grep -a "market:\|\[plugins\]" "$log" | tail -25; failed=1; }; }
hasnt() { if grep -qF -- "$1" "$log"; then echo "FAIL $(basename "$log" .log): unexpected: $1"; failed=1; fi; }
check() { if ! "$@"; then echo "FAIL $(basename "$log" .log): $*"; failed=1; fi; }
use_index() { printf '[plugins]\nindex = "file://%s/%s"\n' "$fixtures" "$1" > "$config/editor.toml"; }
P="pause:900"

# install: nothing is on disk until the user approves
use_index index-v1.json
run install "market:open,$P,market:select:odin.hello-theme,$P,market:install:odin.hello-theme,$P,market:dump,market:approve,$P,market:dump"
has "consent=1"
has "[plugins] installed odin.hello-theme 1.0.0"
has "installed odin.hello-theme 1.0.0 enabled=1 source=index"
check test -f "$plugins/odin.hello-theme/themes/hello_dark.xml"
check test -f "$plugins/keys.json"

# the index has 1.1.0: offered, then Update All
use_index index-v2.json
run update "market:open,$P,market:dump,market:updateall,$P,market:dump"
has "update odin.hello-theme 1.0.0 -> 1.1.0"
has "update all: done=1 ask=0 failed=0"
has "installed odin.hello-theme 1.1.0 enabled=1 source=index"
check grep -q 'version = "1.1.0"' "$plugins/odin.hello-theme/odin-plugin.toml"

# 1.1.0 revoked: disabled at startup, without opening anything; it cannot be switched back on
use_index index-v3.json
run revoked "$P,market:enable:odin.hello-theme,market:open,$P,market:select:odin.hello-theme,$P,market:dump${shots:+,shot:$shots/revoked.ppm}"
has "[plugins] kill switch: Disabled by the index"
has "installed odin.hello-theme 1.1.0 enabled=0"
has "[Revoked]"
has 'status="1 plugin' # opened after the startup fetch: not left at "Loading"
has 'notice="Disabled by the index'

# the revocation lifted: enabled again
use_index index-v2.json
run lifted "$P,market:open,$P,market:dump"
has "installed odin.hello-theme 1.1.0 enabled=1"

# the refusals: a bad hash and a bad signature never install, not even by asking again
use_index index.json
run refused "market:open,$P,market:install:odin.tampered,$P,market:install:odin.tampered,$P,market:approve,market:trust,$P,market:approve,market:install:odin.bad-signature,$P,market:install:odin.bad-signature,$P,market:approve,market:trust,$P,market:approve,$P,market:dump"
has "SHA-256 differs"
has "signature does not verify"
hasnt "[plugins] installed"
check test ! -e "$plugins/odin.tampered"
check test ! -e "$plugins/odin.bad-signature"

# a changed publisher key: refused with a warning, installed only after Trust + Allow. Its details are
# loaded before the publisher's first plugin pins the key: the earlier "first use" must not count
run key "market:open,$P,market:select:acme.compose-lint,$P,market:install:acme.docker-tools,$P,market:install:acme.docker-tools,$P,market:approve,$P,market:install:acme.compose-lint,$P,market:approve,market:cancel,market:install:acme.compose-lint,$P,market:dump${shots:+,shot:$shots/key.ppm}"
has "[plugins] installed acme.docker-tools 1.0.0"
has "signs with a new key"
has "keywarn=1"
hasnt "[plugins] installed acme.compose-lint"
check test ! -e "$plugins/acme.compose-lint"
run trust "market:open,$P,market:install:acme.compose-lint,$P,market:trust,$P,market:approve,$P,market:dump"
has "[plugins] installed acme.compose-lint 1.0.0"

# recommended first, a plugin for a newer API not installable, search, uninstall
run browse "market:open,$P,market:dump,market:search:docker,$P,market:dump,market:uninstall:acme.docker-tools,$P,market:dump"
has "recommended=odin.go-snippets,odin.gh-status"
has "row # Recommended for this workspace"
has "row odin.future-tools [Needs a newer Odin]"
has "[plugins] uninstalled acme.docker-tools ok=1"
check test ! -e "$plugins/acme.docker-tools"

# the index gone: the cached copy, marked offline
printf '[plugins]\nindex = "file://%s/gone.json"\n' "$work" > "$config/editor.toml"
cp "$fixtures/index-v2.json" "$work/gone.json"
run cached "market:open,$P,market:dump"
rm "$work/gone.json"
run offline "market:open,$P,market:dump"
has "offline=1"
has "row odin.hello-theme"

if [[ -n "$shots" ]]; then
	use_index index.json
	run shots "market:open,$P,market:install:odin.gh-status,$P,market:install:odin.gh-status,$P,theme:${LIGHT_THEME:-CupertinoLight},wait,shot:$shots/light.ppm,theme:${DARK_THEME:-MidnightCupertino},wait,shot:$shots/dark.ppm"
fi
[[ $failed == 0 ]] && echo "plugin market E2E: all passed"
exit $failed
