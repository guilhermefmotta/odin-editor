# Odin plugins: design proposal

Status: P1–P6 built and merged into one editor (local, not released). Section G is the contract as built.

Goal: let third parties extend Odin (commands, UI, languages, AI tools, bots, run targets, themes) and
make that a commercial asset: a marketplace with free and paid plugins, gated by the existing
license (`Account::entitled`). Plugins must work on every engine (Claude Code, Codex/ACP,
Antigravity, Kiro, OpenCode), in local and remote (ssh / wsl / devcontainer) workspaces, and never
need the user to install a runtime (same rule as the bundled ripgrep).

## A. What exists today (the seams)

There is no plugin mechanism, but most of the plumbing exists:

| Seam | Where | Use for plugins |
|---|---|---|
| JSON-RPC over IPC, ~55 methods, async replies | `src/core/ipc.*`, `src/app/editor_bridge.cpp` | The plugin host talks to the editor exactly like `--mcp` does |
| Event bus | `src/core/signals.hpp` (`file_saved`, `pipeline_*`, `build_failed`, `container_*`, `mr_comment`) | Forwarded to plugins as notifications |
| Command registry | `src/core/command_registry.*` (`add`, `set_gate`, observer) | Plugin commands get palette, keybindings and XML buttons for free |
| External panels (JSON v1) | `src/panels/panel_model.hpp`, `[[panels]]` | A first "UI from another program" contract |
| File-based assets | `<config>/themes`, `teammates/*.md`, `flows/*.yml`, `routines.toml`, `skills/`, `[ai.engines.*]`, `[[lsp.servers]]`, `[[run]]` | A plugin package can contribute these as data |
| MCP tools for bots | `src/mcp/mcp_server.cpp` (static list + whitelist) | Plugin-provided tools bots can call, on any engine |
| Modals from XML | `Rwidget_create_from_xml`, `ModalPanel` | Plugin modals |
| Licensing | `src/account/license.hpp` (`features[]`), `Account::entitled()`, Firebase `cloud/` | Paid plugins |
| Remote | `src/remote/*` (`Host`, `ipc/call`) | Plugins that touch files / processes must go through `Host` routing |

Hard-coded today (needs refactoring): the module list in `EditorApp::run`; `on_frame` is a fixed
list; lifecycle listeners are per-module vectors (no `file_opened` / `workspace_switched` on the
bus); commands take no arguments and return nothing; status bar / title bar items are fixed widgets
in `ui/workspace.xml`; ui/ and icons are embedded only; syntax languages are C++ registrations (no
grammar files); run target types are an enum; the MCP tool whitelist and the remote allowlist are
fixed arrays; `Config` has no generic key access for plugin settings.

## B. Architecture (recommended)

### B1. Two layers: declarative contributions + an out-of-process runtime

1. **Declarative (no code):** `odin-plugin.toml` lists what the plugin adds as data: themes,
   languages (grammar + keywords), snippets, keybindings, LSP servers, DAP adapters, ACP engines,
   bots (teammates), skills, flows, routines, run targets, MCP servers for bots. Most of these
   already exist as files Odin reads; the plugin package only gives them a home and a lifecycle
   (install / enable / disable / update / uninstall). Many useful plugins need no code at all.
2. **Code (out of process):** a plugin with code runs in **`odin-plugin-host`**, a separate process
   the editor starts on demand, speaking JSON-RPC over the existing IPC (same framing as `--mcp`).
   - **Crash isolation:** a crashing or hanging plugin never takes the editor down. The host is
     restarted, and a plugin that keeps failing is disabled with a notice.
   - **No UI-thread blocking:** every call is async. The editor never waits on a plugin to paint
     a frame.
   - **Remote:** in a remote workspace the host runs on the remote side next to `odin-server`,
     like LSP servers do, so plugins see the remote files and processes.

### B2. The runtime: bundled JavaScript (TypeScript SDK), plus native executables

- **Default:** `odin-plugin-host` embeds **QuickJS-ng** (about 1 MB, MIT, ES2023, no JIT). Plugins
  are written in TypeScript with the official `@odin/plugin-api` types and shipped as one bundled
  `.js`. Users install nothing: the runtime ships inside Odin, like ripgrep.
- **Escape hatch:** a plugin may instead declare its own executable (Go, Rust, Python…) speaking
  the same JSON-RPC protocol. These are marked "runs native code" and need an explicit permission.
- **Why not in-process C++ (dlopen):** there is no ABI stability, a plugin crash would crash the
  editor, and it would need separate builds per OS and arch. **Why not WASM first:** it is the best
  sandbox, but its tooling for plugin authors is weaker than TypeScript's. It can be added later as
  a second runtime behind the same API.

### B3. The API surface (`odin.*`, all async)

| Namespace | What |
|---|---|
| `commands` | register (with arguments and a return value), execute, `when` availability |
| `workspace` | folders, file read / write / watch (through `Host`: remote-aware), find files, search (ripgrep) |
| `editor` | active document, selections, edits, decorations, diagnostics, code actions, hovers, completions |
| `ui` | status bar items, title-bar items, sidebar sections (an extended panel JSON v1), modals (XML or a widget tree), quick pick, input box, toasts, inbox items, webview later |
| `events` | `file_saved`, `file_opened`, `workspace_switched`, `session_*`, `activity_*`, `pipeline_*`, `build_failed`, `container_*` |
| `ai` | register MCP tools bots can call on any engine, send a message to a bot / session, read activity, start a delegation, contribute skills / bots |
| `run` | contribute run-target detectors and types (Compose, Go, Maven… become built-in "plugins") |
| `config` | the plugin's settings (`[plugins.<id>]` in `editor.toml`, a schema in the manifest, shown in Settings) |
| `secrets` | per-plugin secret storage (the OS keychain) |

Editor refactors this needs (also good for the code base):
- a dynamic contribution registry for status bar / title bar / sidebar items;
- `file_opened` and `workspace_switched` on the signals bus;
- commands with arguments and results;
- generic config access for plugin settings;
- a data-driven MCP tool registry and remote allowlist;
- languages from files (keyword grammar first; tree-sitter later).

### B4. Security and permissions

- The manifest declares permissions:
  - `fs:workspace` / `fs:any`
  - `process:spawn`
  - `network:<hosts>`
  - `ai:sessions` (reading conversations, sending to bots)
  - `secrets`, `native`
- **Install time:** the user approves the permissions. A new permission asked for in an update
  needs a new approval.
- **Run time:** QuickJS gets only the `odin.*` API, with no ambient file system or network. Every
  call is checked against the granted permissions. Native plugins are trusted code: they need
  extra approval and a clear badge.
- **Marketplace:** packages are signed (Ed25519, the same machinery as the license) and verified
  before install. The kill switch (already in the license) can disable a malicious plugin
  everywhere.
- **Privacy:** user data stays private. Plugins see conversations only with `ai:sessions`, and
  Odin's own telemetry rules apply.

### B5. Packaging, distribution and business

- **Package:** `.odinplugin` (a zip) with the manifest, `main.js` or native binaries per platform,
  assets, README and CHANGELOG. Installed into `<config>/plugins/<id>/<version>/`. Project-recommended
  plugins go in `.odin/plugins.toml`; Odin offers them, never auto-installs.
- **Marketplace:** a Firebase-backed registry (`cloud/`).
  - Browse / search / install in a Plugins modal (the Theme gallery pattern).
  - Versions, ratings, verified publishers.
  - Install from file and from URL for private / company plugins.
- **Commercial model (owner's call):**
  - Free plugins.
  - Paid plugins: `features[]` entitlements on the license token, checked by `entitled()`.
  - Company-private registries as a premium feature. This fits the open-core model: the editor
    and the plugin API stay MIT, the marketplace's paid / private parts are premium.
- **Dev experience:** `odin-editor --plugin-dev <folder>` loads a plugin from source with hot
  reload and a Plugin Log panel. The repo ships the SDK, templates, docs and sample plugins.

### B6. VS Code compatibility (scope decision)

Running VS Code extensions as-is means re-implementing a huge API on Node, and is out of scope.
Odin imports the parts that are data:
- themes (already done);
- snippets;
- TextMate / tree-sitter grammars, later;
- language-configuration (comments, brackets);
- "this extension is just an LSP server" packages, mapped to `[[lsp.servers]]`.

## C. Milestones

| # | Milestone | Contents | Effort |
|---|---|---|---|
| P1 | Plugin packages, declarative only | Manifest, install / enable / disable / uninstall, `<config>/plugins/`, contributions: themes, snippets, keybindings, LSP / DAP, ACP engines, bots, skills, flows, routines, run targets, MCP servers; Plugins modal (installed list, from file / URL) | 5–7 d |
| P2 | Editor refactors | Contribution registry (status / title / sidebar items), events on the bus, commands with args / results, generic plugin config + Settings page, data-driven MCP tools and remote allowlist | 5–7 d |
| P3 | Plugin host + TypeScript SDK | `odin-plugin-host` (QuickJS-ng) bundled on all platforms, JSON-RPC protocol, `odin.*` v1 API, permissions, crash / hang isolation, `--plugin-dev` hot reload, Plugin Log, SDK + types + templates + 3 sample plugins | 10–14 d |
| P4 | AI plugins | Plugin MCP tools for bots on every engine, bot / skill contributions, send-to-bot, activity read, delegation start (permission `ai:sessions`) | 4–6 d |
| P5 | Marketplace | Firebase registry, signed packages, publisher accounts, browse / search / install / update in the modal, ratings, kill switch, paid entitlements, private company registries | 8–12 d |
| P6 | Remote + native + languages | Host on the remote side, native-executable plugins, languages from grammar files (keywords first, then tree-sitter) | 6–9 d |

Total about 38–55 developer-days. P1 is useful alone: it turns today's scattered config files into
installable, shareable packages.

## D. Test plan

- **Unit:** manifest parsing / validation, permission checks, version resolution, package
  signature verification, contribution registry.
- **E2E (EDITOR_RUN hooks):** install a sample plugin from file, its command in the palette, its
  status item, its event handler on `file_saved`, its MCP tool called by a fake-engine bot, a
  crashing plugin isolated and disabled, a remote workspace with the host on the server.
- **Fakes only:** never real engine CLIs, temp HOME, `ODIN_NO_CRASH_UPLOAD=1`.

## E. Risks

- **API stability:** version the API (`engines.odin = "^1"` in the manifest) and keep v1
  additive.
- **Performance:** async-only, with per-plugin time budgets and a "slow plugin" notice.
- **Marketplace moderation:** signed publishers, review for paid listings, and the kill switch.

## F. Owner's decisions (2026-12-29)

1. **Runtime: Lua.** `odin-plugin-host` embeds **Lua 5.4** (MIT, ~300 KB, builds with MSVC, MinGW,
   clang and gcc on every platform we ship), vendored in `third_party/lua` (pinned 5.4.7). Plugins
   are `.lua`; the SDK is LuaLS annotations (`---@class`, `---@param`) so authors get completion in
   any editor with lua-language-server. This replaces the QuickJS / TypeScript recommendation in B2
   and B3: same out-of-process architecture, same `odin.*` API, Lua instead of JS. Native
   executables speaking the same JSON-RPC stay as the opt-in escape hatch (P6).
2. **Business: everything free for now.** No paid plugins, no entitlements, no private registries
   yet. Keep the design open to add them later (the license `features[]` hook stays unused).
3. **Build: all of P1–P6 in parallel** (agents), integrated on the local branch `plugins`.
4. **Marketplace: a public GitHub index first** (no Firebase, no billing changes). Section G2
   defines it.
5. VS Code: the data parts only (B6, as recommended). UI name: **Plugins**.

## G. Shared contract (every milestone builds against this; don't change it without updating here)

### G1. Package and manifest

- **Package:** `<id>-<version>.odinplugin`, a zip of the plugin folder. Installed to
  `<config>/plugins/<id>/` (one version installed at a time; an update replaces the folder
  atomically: unpack to `<id>.new`, then rename). State: `<config>/plugins/state.json`
  `{ "<id>": { "enabled": true, "version": "1.2.0", "granted": ["fs:workspace", ...], "source": "index|file|folder|url" } }`.
  What the index revoked: `<config>/plugins/revoked.json`. A `--plugin-dev` plugin has no state.
- **Project recommendations:** `<root>/.odin/plugins.toml` (`recommended = ["id", ...]`), offered,
  never auto-installed.
- **Manifest** `odin-plugin.toml` at the package root:

```toml
id = "acme.docker-tools"          # publisher.name, [a-z0-9-.]
name = "Docker Tools"
version = "1.2.0"                 # semver
description = "..."
publisher = "acme"
license = "MIT"
odin = "^1"                       # plugin API version range
main = "main.lua"                 # optional: Lua code (runs in odin-plugin-host)
native = { "windows-x86_64" = "bin/tool.exe", "macos-arm64" = "bin/tool", "linux-x86_64" = "bin/tool" } # optional: a program instead of main
permissions = ["fs:workspace", "process:spawn", "network:api.github.com", "ai:sessions", "commands", "secrets"] # also fs:any, native
activation = ["onStartup", "onCommand:acme.docker-tools.up", "onLanguage:dockerfile", "onEvent:file_saved", "workspaceContains:docker-compose.yml"]

[contributes]
themes = ["themes/*.xml", "themes/*.json"]      # Odin theme XML or VS Code theme JSON
snippets = [{ language = "go", path = "snippets/go.json" }]   # VS Code snippet format
keybindings = [{ command = "acme.docker-tools.up", keys = "Mod+Alt+U" }]
languages = [{ id = "dockerfile", extensions = [".dockerfile"], filenames = ["Dockerfile"], grammar = "languages/dockerfile.toml", configuration = "languages/configuration.json" }] # G3b
lsp = [{ id = "docker-ls", command = "docker-langserver", args = ["--stdio"], languages = ["dockerfile"] }]
dap = [{ type = "delve", command = "dlv", args = ["dap"] }]
engines = [{ id = "myagent", name = "My Agent", command = "myagent", args = ["acp"] }]   # ACP engines
bots = ["bots/*.md"]              # teammate markdown, same format as <config>/teammates
skills = ["skills/*"]             # skill folders (SKILL.md)
flows = ["flows/*.yml"]
routines = "routines.toml"
run = [{ name = "Compose up", command = "docker compose up", cwd = "${workspace}" }]
mcp = [{ name = "acme", command = "acme-mcp", args = [] }]   # MCP servers offered to every engine
commands = [{ id = "acme.docker-tools.up", title = "Docker: Up", when = "workspaceContains:docker-compose.yml" }]  # declared, implemented in main.lua

[settings]                        # shown in Settings › Plugins › <name>, stored as [plugins.<id>] in editor.toml
"compose.file" = { type = "string", default = "docker-compose.yml", description = "..." }
```

- **C++ module (P1 owns):** `src/plugins/` with `manifest.{hpp,cpp}` (parse + validate),
  `plugin_store.{hpp,cpp}` (install / enable / disable / uninstall / state.json),
  `plugin_consent.{hpp,cpp}` (the one sheet that asks before an install, an update or native code),
  `plugin_manager.{hpp,cpp}` (the editor module `app.plugins()`: list, contributions applied and
  removed live, activation events, starts the host through P3's interface). Declarative
  contributions are applied by registering them with the existing loaders (theme library, LSP
  manager, engine catalog, team, skills, flows, routines, run center, keybindings), each tagged
  with the plugin id so disable / uninstall removes them without a restart.

### G2. GitHub index (P5 owns)

- A public repo (placeholder `odin-editor/plugins-index`; the URL is a setting
  `[plugins] index = "https://raw.githubusercontent.com/.../main/index.json"`).
- `index.json`:
  `{ "version": 1, "plugins": [ { "id", "name", "description", "publisher", "repo", "icon", "tags": [],
  "versions": [ { "version", "odin": "^1", "url": "<.odinplugin release asset>", "sha256",
  "signature": "<ed25519 base64 over sha256>", "publisherKey": "<ed25519 pub base64>" } ] } ],
  "revoked": [ { "id", "versions": ["1.0.1"], "reason" } ] }`
- **Install:** verify the sha256 and the publisher signature (keys are pinned on the first install,
  trust on first use, and a key change warns), then the permissions prompt: always at a first
  install, and at an update that asks for more. A `revoked` entry disables an installed version with
  a notice (the kill switch); nothing enables or installs that version again.
- **The setting** counts in the user's own `editor.toml` only, never in a repository's.
- **Bypass permissions** is about the engines' tool prompts. It grants a plugin nothing.
- **Publishing:** a PR to the index repo, plus a `scripts/plugin_pack.sh` that packs, hashes and
  signs.

### G3. Host protocol (P3 owns; P2 / P4 / P6 implement or call methods in it)

- **Process:** `odin-plugin-host` is a separate executable target, built and bundled on every
  platform next to `odin-editor` (and `odin-server` for remote, P6).
- **Transport:** started by the editor with stdio pipes; line-delimited JSON-RPC 2.0, the same
  framing as `src/core/ipc.*`. One host process runs all Lua plugins, one `lua_State` per plugin; a
  plugin that errors or exceeds its time budget is unloaded, not the host. A host crash restarts it
  up to 3 times in 5 minutes; at the next crash plugins are off, with a notice. The same policy holds
  for each native program.
- **Host to editor (requests):** `commands.register|execute`,
  `workspace.folders|read|write|watch|find|search`,
  `editor.active|selections|edit|decorate|diagnostics`,
  `ui.status.set|clear`, `ui.title.set|clear`, `ui.sidebar.set|clear` (panel JSON v1, extended),
  `ui.modal.open|close`, `ui.quickpick`, `ui.input`, `ui.toast`, `ui.inbox.add`,
  `config.get|set`, `secrets.get|set|delete`, `process.spawn|kill`, `http.request` (permission
  `network:<host>`),
  `ai.tools.register|unregister`, `ai.send`, `ai.activity`, `ai.delegate` (P4),
  `log.write`.
- **Editor to host:**
  - **Requests:** `plugin.load { id, dir, main, granted, settings }`, `plugin.unload { id }`,
    `command.invoke { id, command, args }` (returns a result),
    `ai.tool.call { id, tool, args }` (P4, returns content).
  - **Notifications:** `event { id?, kind, data }` (`file_saved`, `file_opened`,
    `workspace_switched`, `session_started|ended`, `activity_changed`, `pipeline_*`,
    `build_failed`, `container_*`, `config_changed`).
- **Permissions** are enforced editor-side on every host request (the host also checks, but the
  editor is the authority). `HostClient::route` is the one place, for Lua and native plugins.
  - `commands.execute` runs the plugin's own commands; any other needs `commands`. Commands for the
    user only (`plugins.*`, `assistant.*`, `ai.allow*`, `ai.deny*`, the dangerous ones) are refused.
  - The bus's `activity_changed` never reaches a plugin: those granted `ai:sessions` get the counts
    from `plugin_ai`. `session_*` needs `ai:sessions`. `config_changed` is for the plugin's own settings.
- **Tool names** at the engines are `<plugin>_<tool>`: `[A-Za-z0-9_-]` only (others become `_`), 64
  characters at most, a taken name refused.
- **Lua API:** `odin.commands.register(id, fn(args) -> result)`, `odin.events.on(kind, fn)`,
  `odin.ui.status.set{ id, text, tooltip, command }`, … mirroring the methods above. It's async
  through coroutines: `local text = odin.workspace.read(path)` yields until the reply. The SDK is
  `sdk/lua/odin.lua` (LuaLS annotations only), plus `sdk/templates/` and `sdk/samples/`.

- **Native programs (P6):** speak the same protocol on their stdin / stdout, one program per plugin
  (`plugin.load`'s `main` is empty). Requests may leave out `plugin`: the editor knows whose pipe it
  is. The program is resolved from `native` for the platform it runs on (`macos-arm64` also takes
  `macos-universal` or `macos-x86_64`; `windows-arm64` takes `windows-x86_64`). `plugins/native_hub`
  starts it. The `native` permission is always asked for, whatever else would skip the question.
- **Remote workspaces (P6):** the host (or the native program) runs beside `odin-server`, in
  `~/.odin-server/<version>/`, and the plugin's folder is copied to `plugins/<id>/<version>/` there.
  Its stdio goes over the connection. Absolute paths in `workspace.*` are the remote's own paths,
  and links are followed there before a path is judged (`plugins/remote_workspace`). When the
  workspace moves to another machine, or its connection comes back, the plugins are loaded again.

### G3b. Language files (P6 owns)

- A `[contributes] languages` entry takes `grammar` (the TOML below) and, optionally,
  `configuration`: a VS Code `language-configuration.json`, read for comments, brackets and quotes
  the grammar leaves out.
- **Grammar TOML:** `name` (needed), `id`, `extensions`, `filenames`, `keywords`, `types`,
  `constants` (a list, or one string of words), `ignore_case`, `nested_comments`, `char_literals`,
  `directive`, `annotation`, `brackets = [["{", "}"]]`, `[comments] line, block = ["/*", "*/"]`,
  `[strings] quotes, multiline`. Example: `sdk/samples/language-dockerfile`.
- **Later:** tree-sitter and TextMate grammars. Raven colors by word lists today.

### G4. Editor-side registries (P2 owns)

- **Contribution registry:** `src/core/contrib.{hpp,cpp}` with status-bar items, title-bar items
  and sidebar sections that any module (and the plugin manager) can add and remove at run time,
  keyed by owner id. The fixed `status.*` widgets keep working.
- **Commands with arguments and results:** `CommandRegistry::add_ex(id, title, keys, fn(const Json& args) -> Json)`;
  `add` stays as it is. `execute(id, args, &error) -> Json` runs one; `remove(id)` takes one away
  (a plugin disabled). `add_async` is for a command that answers later (a plugin's), and
  `execute_async(id, args, done, timeout)` runs any kind and never blocks.
- **Signals:** `file_opened`, `workspace_switched`, `session_started|ended`, `activity_changed`
  and `config_changed` are added to `core/signals`.
- **Generic config:** `Config::plugin_settings(id) -> Json` from `[plugins.<id>]`, and
  `set_plugin_setting(id, key, value)`, which writes through `toml_edit`. There is a Settings ›
  Plugins page from manifest `[settings]` schemas.
- **Data-driven MCP tools:** an `mcp::ToolRegistry` that replaces the static whitelist, so P4 adds
  plugin tools at run time (the `--mcp` server asks the editor over IPC for the dynamic tool list).
  The remote allowlist becomes data too.

### G5. Ownership (to keep parallel merges easy)

| Milestone | Owns |
|---|---|
| P1 | `src/plugins/manifest*`, `plugin_store*`, `plugin_manager*`, `plugin_consent*`, `ui/panels/plugins.xml`, `tests/unit_plugins.cpp` |
| P2 | `src/core/contrib*`, `command_registry*` (additive), `core/signals*`, `config*` (additive), `src/mcp/tool_registry*`, `ui/panels/settings_plugins.xml` |
| P3 | `src/plugin_host/*`, `third_party/lua/`, the `odin-plugin-host` target, `src/plugins/host_client.{hpp,cpp}` (the editor side of the protocol), `sdk/` |
| P4 | `src/plugins/plugin_ai.{hpp,cpp}`, its MCP and bridge handlers |
| P5 | `src/plugins/plugin_index.{hpp,cpp}`, `plugin_verify.{hpp,cpp}`, `scripts/plugin_pack.sh`, the marketplace tab of the Plugins modal |
| P6 | `src/plugins/native_plugin*`, `native_hub*`, `remote_workspace*`, remote host wiring in `src/remote/*`, `src/editor/language_files.{hpp,cpp}` (grammar TOML), packaging scripts (bundle `odin-plugin-host` in every package) |
