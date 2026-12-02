# Custom Editor

**A native code editor built around Claude Code sessions and a team of agents.**

You talk to **Maestro**, an orchestrator that knows every agent, skill and MCP server your
Claude Code already has (and follows your own `CLAUDE.md` workflow when you have one). It hands
each step to the agent made for it, while the editor shows who is doing what, what changed, what
was built, which pipeline failed and what is waiting for you.

It is a single native executable written in C++20 on [Raven](https://github.com/oscar-soirey/Raven)
(a Vulkan GUI toolkit), for macOS, Windows and Linux. Nothing is drawn while nothing changes:
idle CPU is zero, and a 170k-file repository opens from a cached index.

> Status: early and moving fast. It is used daily on macOS and Windows; Linux builds and runs,
> with less mileage. See the [roadmap](ROADMAP.md).

![The chat with Maestro, AI CHANGES and GIT CHANGES (light)](docs/images/chat-light.png)

<table>
<tr>
<td><img src="docs/images/chat-dark.png" alt="The same session in the dark theme"></td>
<td><img src="docs/images/changes-drawer.png" alt="The changes drawer over the chat"></td>
</tr>
<tr>
<td><img src="docs/images/git-studio-light.png" alt="Git Studio, light"></td>
<td><img src="docs/images/git-studio-dark.png" alt="Git Studio, dark"></td>
</tr>
</table>

<!-- TODO screenshots (from neutral fixtures only):
     docs/images/pipelines-mrs.png    Pipelines & MRs with a nested pipeline and an MR thread
     docs/images/waiting-for-you.png  "Waiting for you" with a permission prompt, a review and a failed pipeline
     docs/images/conflict-resolver.png the 3-way merge window -->

## Contents

- [Features](#features)
- [How it works](#how-it-works)
- [Install and build](#install-and-build)
- [Configuration](#configuration)
- [Engines](#engines)
- [Remote development](#remote-development)
- [Privacy and security](#privacy-and-security)
- [Contributing](#contributing) · [Roadmap](ROADMAP.md) · [License](#license)

More: [features in depth](docs/features.md) · [reference: keys, configuration, panels,
architecture, tests](docs/reference.md) · [AI engines](docs/engines.md) · [remote development](docs/remote.md).

## Features

`Mod` is **Cmd** on macOS and **Ctrl** on Windows and Linux.

### Sessions and the team

- **Sessions first.** A workspace is a Claude Code session: start one with Maestro or resume any
  session of any project (`Mod+Shift+R`). Sessions started in a terminal resume in the editor and
  the other way round.
- **A chat that reads like a messenger.** Each teammate speaks with its mascot, name and color;
  its live bubble says what it does ("running go test · 12s"), Maestro's plan shows as a
  checklist, and a finished turn folds its steps into a footer (steps, thinking time, cost).
  Questions and permission prompts are answered with buttons in the chat.
- **Your agents are the team.** `~/.claude/agents`, the project's `.claude/agents`, your plugins'
  agents and the editor's own teammates, read without being changed. Maestro's instructions are
  regenerated at every session start from what your Claude Code has right now.
- **Maestro adapts to your workflow.** When your `CLAUDE.md` already defines an orchestration,
  the editor follows it instead of imposing its own (`[team] orchestrator`).
- **Teammates remember** (a notes file per teammate, written with the `remember` tool), and a
  starter pack (reviewer, build fixer, conflict resolver, test writer...) can be turned on.

### What changed, and what waits for you

- **Changes drawer:** AI CHANGES (everything the agent's tools edited, from the transcript, even
  across commits and rebases, with who changed it and review requests on top) and GIT CHANGES
  (what git sees against the branch's base), with review checkboxes and diffs.
- **Waiting for you** (`Mod+Alt+W`): every permission prompt, review request, stalled session,
  conflict, failed pipeline, routine draft and approval in one inbox, with desktop notifications.
- **Agents Board** (`Mod+Alt+B`, ▦ in the toolbar): every agent at work across workspaces and
  engines (subagents, background commands, routine runs, remote sessions) and a reviewable history
  of every task done, with its files, commits, builds, MRs, tokens and outcome; CSV / Markdown export.
- **Approval rules:** "Always allow..." opens a rule editor; the editor answers matching prompts
  for you. Dangerous commands are never allowed by a rule.

### Git, CI and the rest of the loop

- **Git Studio** (`Mod+Shift+G`): changes as a tree, history graph, stashes, tags, branches,
  commit and push.
- **Conflicts** resolved in an IntelliJ-style 3-way merge (yours · result · theirs, apply /
  ignore per change, "resolve simple conflicts").
- **Pipelines & MRs** (`Mod+Alt+I`): GitLab (`glab`, self-hosted included) and GitHub (`gh`)
  through the CLIs you are already logged in with. Pipelines as a tree with downstream / child
  pipelines nested under their trigger jobs, live job logs with clickable `file:line`, run /
  retry / cancel / play manual jobs, merge requests with badges and threads. "To agent" drafts
  a failing job or an MR's threads into the composer.
- **Containers** (`Mod+Alt+D`): Docker containers grouped by compose project, problems first,
  live logs with stack frames mapped to the host, stats, actions.
- **Run** (`Mod+Alt+R`): Docker Compose services, Go `main` packages, Spring Boot apps and your
  own targets, with live logs. **Builds** (`Mod+Shift+B`): every build and test the agent runs,
  with clickable errors.

### Routines in the background

Teammates that run by themselves: on a schedule, a failed pipeline, an MR comment, an unhealthy
container. They run in a detached background service (`custom_editor --daemon`) that keeps going
after the editor closes, can start at login, and stops itself when idle. Results, drafts and
approval requests go to the inbox.

### A real editor underneath

Tabs in two panes, quick open, command palette, find / replace, search in files, outline, LSP
(`gopls`, `clangd`, `rust-analyzer`...), debugger (DAP), embedded terminal, Vim and Emacs keymaps,
Fira Code with ligatures, color emoji, image preview, Markdown preview, Zen mode.

### Hub and looks

Connectors (MCP servers), skills, memory, team packs and templates in one hub. macOS-style themes
(Cupertino Light, Midnight Cupertino) that follow the system appearance, plus Obsidian Glass,
Dracula, Gruvbox Dark and Handmade Hero.

## How it works

```
                 +--------------------------- Custom Editor ---------------------------+
   you  <----->  |  chat · changes drawer · inbox · Git Studio · Pipelines & MRs · ... |
                 +---------+----------------------------------------------+------------+
                           | stdin/stdout (stream-json)                   | IPC (socket / named pipe)
                           v                                              |
                 claude -p  (headless Claude Code,          custom_editor --mcp  (MCP server)
                 your settings, CLAUDE.md, plugins) ------> editor_state, open_file, mark_for_review,
                                                            pipeline_status, job_log, run_logs, ...
```

- **Claude Code headless.** Each session is `claude -p` in stream-json mode, the `claude` on your
  PATH (`CUSTOM_EDITOR_CLAUDE_CMD` overrides it), with your own settings, `CLAUDE.md`,
  permissions, agents and plugins. The editor reads transcripts from `~/.claude/projects`.
- **An MCP server for the agents.** The same executable, started as `custom_editor --mcp`, gives
  the agent the editor: `editor_state`, `open_file`, `show_diff`, `mark_for_review`, `set_status`,
  `ask_user`, `add_place`, `run_*`, `docker_containers`, `pipeline_status`, `job_log`, `mr_list`,
  `mr_detail`, `mr_threads`, `remember`, `request_approval`, `save_clip`.
- **A Claude Code plugin.** "Claude: Install Integration" writes a local marketplace in the
  editor's config folder and installs the `custom-editor-events` plugin with `claude plugin ...`:
  the MCP server, hooks (Stop, SubagentStop, Notification, SessionStart) and Maestro and the
  teammates as agents, so they also exist in a terminal `claude`. "Uninstall Integration" removes
  it.
- **Engines.** The UI talks to engine interfaces, not to a CLI: Claude Code is one engine; Codex,
  Gemini CLI, OpenCode, Kiro and any Agent Client Protocol agent are others, picked in Settings › AI,
  per session in the new-session sheet, or continued from a session's header ([Engines](#engines)).

## Install and build

There are no prebuilt packages yet ([#17](https://github.com/guilhermefmotta/custom-editor/issues/17),
[#18](https://github.com/guilhermefmotta/custom-editor/issues/18),
[#19](https://github.com/guilhermefmotta/custom-editor/issues/19)); build from source.

Requirements: CMake 3.21+, a C++20 compiler with `<format>` (MSVC 2022, Clang 17+ / Apple
Clang 15+, GCC 13+), Git. Raven is a submodule; the editor's patches to it (`patches/raven/`)
are applied at configure time. The Vulkan SDK is optional: without it Raven downloads the Vulkan
headers, and nothing of Vulkan is linked (the driver's loader is opened at run time).

At run time you want [Claude Code](https://docs.claude.com/en/docs/claude-code) (`claude`) on the
PATH, and optionally `git`, `glab` / `gh`, `docker` and language servers.

```sh
git clone --recursive https://github.com/guilhermefmotta/custom-editor.git
cd custom-editor          # or: git submodule update --init --recursive
```

### macOS

```sh
xcode-select --install          # compilers
brew install cmake molten-vk    # MoltenVK: Vulkan on Metal (run time)
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
./build/custom_editor ~/some/project
```

Homebrew's MoltenVK is keg-only; if it is not found, run with
`DYLD_LIBRARY_PATH=/opt/homebrew/opt/molten-vk/lib`. `scripts/package_macos.sh build dist` makes
`Custom Editor.app` with MoltenVK inside.

### Linux

```sh
sudo apt install build-essential g++-13 cmake git libx11-dev ninja-build   # Debian / Ubuntu 24.04
sudo dnf install gcc-c++ cmake git libX11-devel ninja-build                # Fedora
CXX=g++-13 cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
./build/custom_editor
```

At run time: the Vulkan loader (`libvulkan1` / `vulkan-loader`) and your GPU's Vulkan driver.
X11 and Wayland both work. `scripts/package_linux.sh build dist` makes a `.tar.gz` with a
`.desktop` file.

### Windows

Visual Studio 2022 with *Desktop development with C++*, then in the *Developer PowerShell*:

```powershell
cmake -S . -B build -A x64
cmake --build build --config Release --parallel
.\build\Release\custom_editor.exe
```

The result is one self-contained `custom_editor.exe` (static runtime, interface and fonts
compiled in). The Vulkan loader ships with the GPU driver.

**Cross-compiling from macOS or Linux** with MinGW-w64 (GCC 13+, `brew install mingw-w64` or
your distribution's package):

```sh
scripts/build_windows_mingw.sh          # -> dist/windows/custom_editor.exe
```

### Run

```
custom_editor [folder] [files...]
```

Without arguments the editor starts on its session picker. `custom_editor --daemon-status` /
`--daemon-stop` manage the routines service. Debug builds (`-DCMAKE_BUILD_TYPE=Debug`) read
`ui/` from the source tree and reload the window when a layout or theme file is saved.

## Configuration

Everything is editable in Settings (`Mod+,`), which writes `editor.toml` keeping its comments and
order. Layers: built-in defaults, the user file, then `<workspace>/editor.toml`.

| Platform | User file |
|---|---|
| macOS, Linux | `~/.config/custom_editor/editor.toml` (`$XDG_CONFIG_HOME` when set) |
| Windows | `editor.toml` beside `custom_editor.exe` when writable, else `%APPDATA%\custom_editor\editor.toml` |

The most used keys:

| Key | Default | What it does |
|---|---|---|
| `theme`, `theme_light`, `theme_dark` | `"System"`, Cupertino Light / Midnight Cupertino | follow the system appearance, or pin one theme |
| `[editor] keymap_mode` | `"default"` | `default`, `vim`, `emacs` |
| `[font] size`, `ligatures`, `path` | 14, true | the code font |
| `[review] base_branches` | `origin/master`, `origin/main`, `origin/develop`, `origin/release/*`, `origin/HEAD` | what GIT CHANGES compares a branch with |
| `[team] orchestrator` | `"auto"` | `auto`, `claude-md` (your `CLAUDE.md` workflow), `maestro` |
| `[ai] engine` | `"claude"` | the engine of new sessions: `claude`, `codex`, `gemini`, `opencode`, `kiro` or an `[ai.engines.<id>]` (Settings › AI) |
| `[ai] keep_awake`, `stall_minutes` | true, 10 | keep the computer awake while a session works; stall detection |
| `[ai] auto_resume`, `resume_message` | true, "" | resume a session by itself when its usage limit resets; what it is told |
| `[routines] background` | true | routines run in the background service |
| `[builds] patterns` | built-in list | the commands Builds tracks |
| `[remote] ssh`, `ssh_args`, `server_dir` | "", [], "" | the ssh program and extra options; where the server goes on a host (`~/.custom-editor-server`) |
| `[remote] keep_terminals_minutes`, `auto_forward`, `control_master`, `devcontainer_cli` | 30, true, false, true | terminals kept across a drop; ports forwarded; one ssh connection per host; `devcontainer up` when installed |
| `[[run]]`, `[[lsp.servers]]`, `[[panels]]` | none | your own Run targets, language servers, external panels |

The full example, every key and the external panels format are in
[docs/reference.md](docs/reference.md#configuration).

## Engines

Sessions run on **Claude Code** by default, or on **Codex**, **Gemini CLI**, **OpenCode**, **Kiro**
or any [ACP](https://agentclientprotocol.com) agent you add. To switch:

- **For new sessions:** Settings › AI › *Default engine* (or *Make Default* on an engine's card).
  The card says whether the engine is installed, where, its version, and whether it needs a login,
  with the command to copy.
- **For one session:** the **+** of AI SESSIONS (or "AI: New Session...") opens a sheet with the
  engines as a segmented control (Tab cycles through them) and the folder list.
- **For a running session:** the engine pill in its header (`Codex ▾`) → *Continue in Gemini CLI…*
  starts a new session in the same folder, with a short handoff of the conversation drafted in its
  composer. Nothing is sent until you press Send.

<table>
<tr>
<td><img src="docs/images/engines-settings-light.png" alt="Settings › AI: the default engine and one card per engine"></td>
<td><img src="docs/images/engines-new-session-dark.png" alt="New session: the engine segmented control"></td>
</tr>
<tr>
<td colspan="2"><img src="docs/images/engines-header-light.png" alt="A Codex session: the engine pill next to the model and the permission mode"></td>
</tr>
</table>

| Engine | How it runs | Status |
|---|---|---|
| Claude Code | `claude -p` stream-json; plugin, hooks, MCP server | the main engine |
| Codex | the ACP adapter [`codex-acp`](https://github.com/agentclientprotocol/codex-acp) (on the PATH, else `npx -y @agentclientprotocol/codex-acp`) | built in; tested with a scripted adapter, not yet with the real one |
| Gemini CLI | `gemini --acp` | built in; flag checked on gemini 0.58, no real session tested |
| OpenCode | `opencode acp` | built in; not tested against the real CLI |
| Kiro | `kiro-cli acp`, plus the Kiro tab (specs, steering, agents) | built in; needs verification ([#4](https://github.com/guilhermefmotta/custom-editor/issues/4)) |
| Any ACP agent | `[ai.engines.<id>]` with `command`, `args`, `env`, `model`, `client_fs` | generic |

```toml
[ai]
engine = "codex"            # new sessions start on Codex

[ai.engines.codex]
model = "…"                 # a model the adapter lists (else its default)
env = ["CODEX_API_KEY=…"]   # or log in once with `codex login`

[ai.engines.qwen]           # an agent of your own
name = "Qwen Code"
command = "qwen"
args = ["--acp"]
```

The chat, the plan, AI CHANGES (from the diffs the agent reports), permissions with approval
rules and the inbox, stall detection and notifications work the same on every engine. The
editor's MCP server is passed to every ACP session, and the editor's permission modes map onto
the agent's own (Codex: read-only / auto / full access; Gemini: default / auto_edit / yolo / plan).
A teammate can have an engine of its own (`engine:` in its file, or the teammate form). How
engines plug in, and how to add one: [docs/engines.md](docs/engines.md).

## Remote development

Work on files of another machine as if they were local: the editor stays here, a small server
(`custom_editor --remote-server`) runs next to the files. Targets: **SSH** hosts (your keys and
`~/.ssh/config`; no password is ever stored), **WSL** distributions on Windows, and **Dev
Containers** (`.devcontainer/devcontainer.json`: image, Dockerfile or Docker Compose) on this
computer's docker or an SSH host's. The explorer, editor, search, terminals, git, Claude sessions,
language servers, Run targets, the debugger, Docker and port forwarding all work there.

- **Connect**: the target pill in the header (`Local ▾`), *Connect to Host…*, *Open Remote
  Folder…*, `custom_editor ssh://host/path`, *Dev Containers: Reopen in Container*.
- **One target per window**: *New Window* / *New Window with Target…*; *Open Recent…* lists the
  folders of every target with its badge (SSH / WSL / Container / Local).
- **Terminals survive a dropped connection** (30 min by default): the host keeps them, the editor
  attaches them again with what they printed meanwhile.
- **Routines on the host** (*Remote: Run Routines on This Host*): they go on with your computer
  off; their results come back to the inbox when you connect.
- The latency in the pill's tooltip, a reconnect banner, *Update Server* when the host's server is
  another build, *Settings › Remote*.

The server binaries for Linux hosts come from `scripts/package_remote_server.sh` (linux-x86_64 and
linux-arm64 with zig or docker buildx; `dist/remote/<os>-<arch>/custom_editor`, found next to the
editor). Design, protocol and status: [docs/remote.md](docs/remote.md).

## Privacy and security

- **No telemetry.** The editor has no analytics and no network calls of its own, except a
  download you ask for (a pack from a URL in the hub). It runs the CLIs you installed (`claude`,
  `kiro-cli`, `glab`, `gh`, `git`, `docker`) with your own logins; it stores no tokens.
- **Your Claude Code setup is yours.** The editor **never writes `~/.claude/settings.json`**.
  The integration is a regular plugin installed and removed with `claude plugin ...`. Your agents'
  `.md` files are only written back after you confirm an edit in the Team window; plugin agents
  are read-only.
- **Permissions are never bypassed by the editor's automation.** Routines run with permission
  mode `default`, never `bypassPermissions`; a prompt is answered only by an approval rule you
  wrote, or waits in the inbox (an hour) for you. A routine draft never edits; dangerous commands
  are never allowed by a rule. A new session record never starts in bypass mode.
- **Read-only CI access for agents.** `pipeline_status`, `job_log`, `mr_list`, `mr_detail` and
  `mr_threads` only read. Running pipelines, replying or merging are actions you take in the UI.
- **ACP agents stay in their folder.** With `client_fs = true`, writes through the editor are
  refused outside the session's folder.
- **Local data only.** Sessions, teammates, inbox, logs and the routines service's files live in
  the editor's config folder (see [Configuration](#configuration)).

Found a security issue? Please open a private
[security advisory](https://github.com/guilhermefmotta/custom-editor/security/advisories/new)
instead of a public issue.

## Contributing

Contributions are welcome: issues labeled
[`good first issue`](https://github.com/guilhermefmotta/custom-editor/labels/good%20first%20issue)
are a good start, and the [roadmap](ROADMAP.md) lists what is planned.

- Build with tests: `cmake -S . -B build-tests -DEDITOR_BUILD_TESTS=ON && cmake --build build-tests`,
  then `ctest --test-dir build-tests -LE gpu` (the `gpu` label needs a Vulkan driver).
- The editor runs headless for UI tests and screenshots: `EDITOR_FRAMES`, `EDITOR_CAPTURE`,
  `EDITOR_RUN` ([docs/reference.md](docs/reference.md#tests)).
- Code layout and the module pattern: [docs/reference.md](docs/reference.md#architecture).
- Changes to Raven go in `patches/raven/` as numbered patches.
- Commits follow [Conventional Commits](https://www.conventionalcommits.org/)
  (`feat(ci): ...`, `fix(claude): ...`).
- Test fixtures use neutral names (`acme`, `jane.doe`, `ISSUE-123`), never real people,
  companies or paths.

## License

[MIT](LICENSE) © 2026 guilhermefmotta.

Third-party code and assets (Raven under Apache 2.0, libvterm, stb, Fira Code and Inter under the
SIL OFL 1.1, Twemoji under CC-BY 4.0...) keep their own licenses: see
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

Custom Editor is an independent project, not affiliated with Anthropic, Amazon (Kiro), GitLab or
GitHub.
