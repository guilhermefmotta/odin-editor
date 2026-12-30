# Writing Odin plugins

A plugin is a folder with a manifest (`odin-plugin.toml`) and, when it runs code, a Lua file
(`main.lua`). The code runs in `odin-plugin-host`, a program of its own beside the editor: a plugin
that crashes or loops never takes the editor down, and users install no runtime.

Users manage plugins in **Plugins…** (command palette): install from the marketplace, a file, a
folder or a URL, enable, disable, update and uninstall. Everything a plugin adds goes away with it,
without a restart.

- API reference: [`sdk/lua/odin.lua`](../sdk/lua/odin.lua) (LuaLS annotations)
- Starting point: [`sdk/templates/basic`](../sdk/templates/basic)
- Samples: [`word-count`](../sdk/samples/word-count) (status item, timer, modal),
  [`quick-search`](../sdk/samples/quick-search) (input, search, quick pick),
  [`save-watch`](../sdk/samples/save-watch) (an on-save handler, settings),
  [`jira-lite`](../sdk/samples/jira-lite) (a tool for bots, a bot, a skill),
  [`theme-pack`](../sdk/samples/theme-pack) and [`review-crew`](../sdk/samples/review-crew) (no code),
  [`language-dockerfile`](../sdk/samples/language-dockerfile) (a language),
  [`native-hello`](../sdk/samples/native-hello) (a native program)

## The development loop

```sh
cp -r sdk/templates/basic ~/my-plugin      # then change the id in odin-plugin.toml and main.lua
odin-editor --plugin-dev ~/my-plugin       # repeat the option for several plugins
```

The plugin is loaded from source, with the permissions its manifest declares, and loaded again when
one of its files changes. **Plugins: Show Plugin Log** (command palette) shows each plugin's state,
what it logs (`odin.log.*`, `print`) and its errors with the Lua traceback. **Plugins: Restart Plugin
Host** starts the host again with every plugin.

For completion, open the folder in an editor with lua-language-server and point the
`workspace.library` of `.luarc.json` at `sdk/lua`.

## The manifest

```toml
id = "acme.word-tools"            # publisher.name, [a-z0-9-.]
name = "Word Tools"
version = "1.0.0"
description = "Counts words."
publisher = "acme"
license = "MIT"
odin = "^1"                       # the plugin API version
main = "main.lua"
permissions = ["fs:workspace"]
activation = ["onStartup"]

[contributes]
commands = [{ id = "acme.word-tools.count", title = "Words: Count" }]
keybindings = [{ command = "acme.word-tools.count", keys = "Mod+Alt+W" }]

[settings]
"minimum" = { type = "number", default = 3, description = "Shorter words are not counted" }
```

The whole format, with what a plugin can add without code (themes, snippets, bots, skills...), is in
[the plan, G1](plans/plugins.md#g1-package-and-manifest). A plugin loaded with `--plugin-dev` is loaded at
once: `activation` applies to installed plugins. A setting's `type` is `string`, `number`, `integer`,
`boolean` or `array` (of strings); `enum` lists the choices of a string.

## Calls wait, handlers do not block

```lua
odin.commands.register("acme.word-tools.count", function(args)
	local text = odin.workspace.read(args.path or "README.md") -- waits for the editor
	local _, n = text:gsub("%S+", "")
	odin.ui.toast(n .. " words")
	return { words = n }                                       -- the command's result
end)
```

Every handler (the main chunk, a command, an event, a timer) runs in a coroutine of its own. A call
that needs the editor's answer pauses that handler only; other handlers go on meanwhile. Call the API
from the handler itself, not from a coroutine you create.

A refused or failed call raises an error. **An error that leaves a handler stops the plugin**, so use
`pcall` for the ones you expect:

```lua
local ok, text = pcall(odin.workspace.read, path)
if not ok then odin.log.warn("not read:", text) return end
```

## Permissions

Declare what the plugin needs; the user approves it at install time. The editor checks every request.

| Permission | Allows |
|---|---|
| (none) | commands, events, status items, dialogs, toasts, the Inbox, its settings, the log, reading its own folder |
| `fs:workspace` | reading and writing files in the workspace's folders, find, search (both leave symbolic links out), the text of open documents |
| `fs:any` | the same anywhere |
| `process:spawn` | running programs |
| `network:<host>` | HTTP requests to that host (`network:*.example.com`: its subdomains; `network:*`: any) |
| `secrets` | its own entries in the system's keychain |
| `commands` | running commands of the editor and of other plugins |
| `ai:sessions` | giving bots tools, sending to bots, delegating, reading their activity, the `session_*` events |
| `native` | running its own native program, which is **not** sandboxed |

Links are followed before a path is checked, so one that leads out of the workspace is outside it.
HTTP redirects are not followed: the answer has the 3xx status.

## Events

`odin.events.on(kind, fn)` hears `file_saved`, `file_opened`, `workspace_switched`, `build_failed`,
`pipeline_failed`, `pipeline_passed`, `container_unhealthy`, `container_exited` and `config_changed`
(this plugin's settings only: `key` and `value`). With `ai:sessions` it also hears `session_started`,
`session_ended` and `activity_changed` (the counts of working, waiting and failed bots; what they are
doing comes from `odin.ai.activity`).

## Bots

A plugin may add bots (`bots`) and skills (`skills`), which are Odin's own: every engine gets them.
With `ai:sessions` its code may also give every bot a tool:

```lua
odin.ai.tools.register({
	name = "lookup",
	description = "An issue by its key.",
	input_schema = { type = "object", properties = { key = { type = "string" } } },
	read_only = true,
	handler = function(args) return { text = "..." } end,
})
```

Bots call it as `<plugin>_<tool>`, with every character outside `A-Za-z0-9_-` turned into `_`:
`acme_jira-lite_lookup` for the tool `lookup` of `acme.jira-lite`. The name has at most 64 characters,
and a name that is taken already is refused. A bot that lists its `tools:` names it
`mcp__odin__acme_jira-lite_lookup`. A tool has two minutes to answer.

`odin.ai.send` writes to a bot or a session, `odin.ai.delegate` gives a bot a task, and
`odin.ai.activity` says what the bots are doing.

A plugin always runs its own commands. With `commands`, `odin.commands.execute` also runs the editor's
and other plugins', except those only a user may run: managing plugins, answering a bot's or the
assistant's question, and commands that lose work.

An update that asks for more permissions asks the user again. Odin's **Bypass permissions** switch is
about the tools of bots: it never approves a plugin's permissions.

## The sandbox

Lua 5.4 with `string`, `table`, `math`, `utf8`, `coroutine` and the base functions. Not there: `io`,
`os`, `package`, `debug`, `dofile`, `loadfile`, `string.dump`, bytecode, `__gc` metamethods. Instead:

- `require("lib.util")` loads `lib/util.lua` (or `lib/util/init.lua`) of the plugin's folder, nothing else
- `odin.time()` and `odin.date(format)` for the clock, `odin.sleep(ms)`, `odin.timer.after` and `odin.timer.every`

| Limit | Value |
|---|---|
| Computing without waiting for the editor or a timer | 2 s |
| The plugin's memory | 64 MB |
| One call's data, about | 16 MB |
| One `.lua` file | 8 MB |
| Calls that do not wait (status items, toasts, log lines) | 1000 at once, then 200 a second |
| Commands, event handlers, timers | 1000 each |

Time, memory and call limits stop the plugin (log lines over the limit are dropped instead); the other
plugins go on. **Restart** in Plugins starts a stopped one again. If the host itself crashes, Odin starts it
again, up to 3 times in 5 minutes; at the next crash plugins stay off until **Plugins: Restart Plugin
Host**.

## Languages

```toml
[contributes]
languages = [{ id = "dockerfile", extensions = [".dockerfile"], filenames = ["Dockerfile"], grammar = "languages/dockerfile.toml" }]
```

`grammar` is a TOML file with the language's `name`, `keywords`, `types`, `constants`, comments and
strings ([the format](plans/plugins.md#g3b-language-files-p6-owns)). `configuration` may name a VS Code
`language-configuration.json`, for the comments and brackets the grammar leaves out. TextMate and
tree-sitter grammars are not read yet.

## Native programs

A plugin that cannot be written in Lua may ship a program for each platform instead of `main`:

```toml
native = { "macos-arm64" = "bin/macos-arm64/tool", "linux-x86_64" = "bin/linux-x86_64/tool", "windows-x86_64" = "bin/windows-x86_64/tool.exe" }
permissions = ["native", "fs:workspace"]
```

- The program speaks [the host protocol](plans/plugins.md#g3-host-protocol-p3-owns-p2--p4--p6-implement-or-call-methods-in-it)
  on its stdin and stdout: JSON-RPC 2.0, one message per line. What it asks of Odin is checked against
  the same permissions as a Lua plugin's calls.
- What it does by itself is not limited: it can do anything the user can. So **Odin always asks before it
  runs native code**.
- It has 10 s to answer `plugin.load` and 30 s to answer a command (the time it waits for Odin does not
  count). A program that crashes or hangs is started again up to 3 times in 5 minutes, then stays off
  until **Restart** in Plugins.

## Remote workspaces

In an SSH, WSL or Dev Container workspace a plugin's code runs on the remote, beside `odin-server`:
Odin installs the plugin host and copies the plugin's folder there. `odin.workspace.*` and
`odin.process.spawn` work on the remote's files and programs, and absolute paths are the remote's own. A
native plugin needs a program for the remote's platform.

## Not available yet

These are in the API and answer with an error for now: `odin.workspace.watch` (use the `file_saved`
event), `odin.editor.decorate`, `odin.editor.diagnostics` and `odin.process.kill`. The activation
`workspaceContains` looks at folders of this computer only, and sessions that run on a remote do not get
the plugins' tools for bots, MCP servers and run targets.

## Publishing

Odin finds plugins in a public index: one `index.json` in a GitHub repository. The address is a
setting, so a team can point Odin at an index of its own:

```toml
[plugins]
index = "https://raw.githubusercontent.com/odin-editor/plugins-index/main/index.json"
```

It is read from your own `editor.toml` only, never from a project's.

The default above is a placeholder until the public repository exists. `file://` addresses work too
(try your entry locally before you send it).

### 1. Pack and sign

```sh
scripts/plugin_pack.sh my-plugin --key ~/keys/acme.pem --gen-key \
  --url https://github.com/acme/my-plugin/releases/download/v1.0.0/acme.my-plugin-1.0.0.odinplugin \
  --repo https://github.com/acme/my-plugin --tags docker,lint
```

A package is a zip of the plugin's folder with `odin-plugin.toml` at its root. The script writes
`acme.my-plugin-1.0.0.odinplugin`, signs it, checks the signature, and prints the index entry. It needs `zip` and OpenSSL 3 or
newer. `--gen-key` creates the Ed25519 key when the file does not exist.

- **The key is your identity.** Keep it outside the plugin folder and every repository, and back it
  up. The script refuses a key inside the plugin folder.
- **`publisher` is the first part of the id**: `acme` for `acme.my-plugin`.
- **No symbolic links**: a package holds only files and folders.

### 2. Release and list

1. Upload the `.odinplugin` to the address you gave in `--url` (a GitHub release asset).
2. Open a pull request on the index repository that adds the printed entry to `plugins`. For a new
   version of a listed plugin, run the script with `--version-only` and add its output to the
   plugin's `versions`.

Never replace the file of a published version: its SHA-256 would no longer match, and Odin would
refuse it. Publish a new version instead.

### The index

```json
{
  "version": 1,
  "plugins": [{
    "id": "acme.my-plugin", "name": "My Plugin", "description": "...", "publisher": "acme",
    "repo": "https://github.com/acme/my-plugin", "icon": "https://.../icon.png", "tags": ["docker"],
    "versions": [{
      "version": "1.0.0", "odin": "^1", "url": "https://.../acme.my-plugin-1.0.0.odinplugin",
      "sha256": "...", "signature": "...", "publisherKey": "..."
    }]
  }],
  "revoked": [{ "id": "acme.my-plugin", "versions": ["1.0.1"], "reason": "Deletes files" }]
}
```

- `odin` is the plugin API range the version needs. Odin offers the newest version it can run;
  prereleases are not offered.
- `signature` is the Ed25519 signature, in base64, of the package's SHA-256 written as 64 lowercase
  hex characters. `publisherKey` is the 32-byte public key in base64.
- Addresses may be relative to the index. An index from the web can only name web addresses.
- `icon` is a PNG of at most 1 MB.

### What Odin checks

Before a package is unpacked, its SHA-256 must match the index and its signature must verify. Then
its manifest must have the id, version and publisher the index lists, and every path in it must stay
inside the plugin's folder.

The first install of a publisher **pins its key** in `<config>/plugins/keys.json`. A later package
signed with another key is refused until the user chooses **Trust the New Key**. If you must change
your key, announce it where your users can check it.

### Revoking a version

An entry in `revoked` stops Odin from offering a version and disables it where it is installed, with
a notice that shows the reason. Leave `versions` out to revoke all of them; a range (`"<1.0.3"`) works
too. Odin checks when it starts with plugins installed, and whenever the index is fetched. The plugin
comes back when it is updated to a version that is not revoked, or when the entry is removed.

### Recommending plugins in a project

`.odin/plugins.toml` in the project's folder lists plugins that Odin shows first in Browse. They are
never installed automatically.

```toml
recommended = ["acme.my-plugin"]
```
