# Custom Editor

A fast, keyboard-first code editor built around **Claude Code sessions and a team of
agents**. You talk to **Maestro**, an orchestrator that knows every agent, skill and MCP
server your Claude Code already has, and it hands each step to the agent made for it,
while the editor shows who is doing what, what changed, what was built and what needs you.

It is written in C++20 on [Raven](https://github.com/oscar-soirey/Raven), a C GUI library
that draws with Vulkan, in the **Obsidian Glass** design ([`layout/`](layout/)). It runs on
macOS, Windows and Linux as a single executable.

- **Event-driven:** nothing is drawn while nothing changes; idle CPU is zero. Heavy work
  (indexing, git, language servers, Claude's streams) runs on worker threads.
- **Fast on big repositories:** a 170k-file repository indexes progressively and opens from
  a cached index; switching places filters the index instead of re-reading the disk.

`Mod` is **Cmd** on macOS and **Ctrl** on Windows and Linux.

## Contents

- [What it does](#what-it-does)
- [Teammates and Maestro](#teammates-and-maestro) · [Routines in the background](#routines-in-the-background)
- [Claude Code integration](#claude-code-integration) · [Kiro and other ACP agents](#kiro-and-other-acp-agents)
- [Build](#build) · [Run](#run) · [Keys](#keys) · [Configuration](#configuration)
- [External panels](#external-panels) · [Architecture](#architecture) · [Tests](#tests) · [CI](#ci)
- [Bundled fonts](#bundled-fonts)

## What it does

**Sessions first.** A workspace is a Claude Code session: "New Workspace" starts one (with
Maestro) or resumes one from any project (`Mod+Shift+R`). The sidebar shows the session's
TEAM, its PLACES (the repositories and worktrees it works in; picking one scopes the file
tree, the changes and search to it), the AI SESSIONS and the file tree.

**A chat that reads like a messenger.** Each teammate speaks with its mascot, name and its own
color. While one works, its live bubble says what it is doing ("🛠 running go test · 12s",
"📖 reading PlanService.java"), shows Maestro's plan as a checklist, and lists the
background tasks it waits on. When the turn ends, the steps fold into a footer under the
answer ("🛠 9 steps · 💭 thought 6s · 48 s · $0.41 ▸"). Questions and permission requests
are answered with buttons inside the chat. Images can be dropped or pasted into the
message box and are previewed.

**What changed, two ways.**
- **AI CHANGES:** everything Claude's tools edited in the session, from its transcript:
  commits, pushes, branch switches and rebases do not hide it. Each file shows who changed
  it; Claude's review requests are flagged on top with their notes.
- **GIT CHANGES:** what git sees in the session's places against the base it started from
  (or the branch's merge-base with `develop`, `main`, `release/*`…), with "Hide tests",
  review checkboxes and diffs.

**Builds, Run and logs.**
- **Builds** (`Mod+Shift+B`): every build and test Claude runs (`go test`, `mvn`, `gradle`,
  `javac`, `make`, `npm`, `cargo`…) with its state, output and clickable errors.
- **Run** (`Mod+Alt+R`, `Mod+F5`): Docker Compose services, Go `main` packages and Spring Boot
  apps found in the project, with live logs per service, stop / restart / rebuild, and stack
  traces that open the file at the line (container paths mapped through the compose volumes).
- **Containers** (`Mod+Alt+D`, the 🐳 status item): every Docker container of the machine,
  grouped by compose project with problems first (unhealthy, restarting, failed), a filter and
  a "Problems" toggle; the selected one's log followed live with clickable stack frames (mapped
  to the host through its mounts), CPU / memory while it shows, its ports as links, and stop /
  start / restart / remove / a shell tab / inspect. What a session starts (`docker compose up`,
  `docker run`, `docker start`) shows as started by its teammate, with one toast once it settles.
  Docker builds show in Builds with their step ("step 7/15 · cached 4"), the failing step, its
  error and the Dockerfile line. Claude reads them with `docker_containers` and `run_logs
  "container:<name>"`.
- **Pipelines & MRs** (`Mod+Alt+I`, the pipeline status item): GitLab (`glab`) and GitHub (`gh`)
  through the CLIs you are already logged in with, self-hosted GitLab included. The branch's
  pipelines, the selected one as a tree: stages, jobs, and the downstream / child pipelines of
  a monorepo nested under their trigger jobs (what failed or runs open, your folds kept). A
  job's log, live while it runs, with its `file:line` errors opened in the worktree. ▶ Run
  pipeline (ref, variables; GitHub: workflow and inputs), run again, retry failed / a job, play a
  manual job, cancel. What a session's agent starts (`git push`, `glab ci run`, `gh workflow run`)
  and what you run is watched, then a toast and a desktop notification with the teammate's
  face ("✕ pipeline #123 failed in unit · 12m"). Merge requests (the repository's, mine, to
  review) with draft / approvals / unresolved threads / conflicts / pipeline / behind badges;
  threads opened at the file:line, reply, mark ready, create a draft MR, resolve conflicts
  locally in the 3-way resolver. "To agent" drafts an MR's threads, a thread, a failing job or
  the conflicts into the Claude composer for the teammate you pick. Claude reads it with the
  read-only `pipeline_status`, `job_log`, `mr_list`, `mr_detail` and `mr_threads`.

**Git.** Git Studio (`Mod+Shift+G`), and merge / rebase / cherry-pick conflicts resolved in
an IntelliJ-style 3-way merge (yours · result · theirs, with per-change apply / ignore and
"resolve simple conflicts"). A conflict in progress shows in the status bar, Git Studio and
the session's changes. `scripts/make_conflict_demo.sh` (`.ps1` on Windows) builds a demo
repository to try it.

**A real editor underneath.** Tabs in up to two panes, quick open (`Mod+P`), command palette
(`Mod+Shift+P`), find / replace, search in files, outline, LSP (`gopls`, `clangd`,
`rust-analyzer`… found on PATH or configured), debugger (DAP), embedded terminal, Vim and Emacs
keymaps, Fira Code with ligatures, color emoji, image files opened as pictures, and a Settings
window (`Mod+,`).

## Teammates and Maestro

A **teammate** is a Claude Code agent with a face: the same Markdown file Claude Code uses
(`name`, `description`, `tools`, `model`, instructions), plus a mascot, a color and a tone
the editor keeps.

**Your agents are the team.** The editor reads, without changing them:

| Source | Where |
|---|---|
| Yours | `~/.claude/agents/*.md` (or `$CLAUDE_CONFIG_DIR/agents`) |
| The project's | `<repository>/.claude/agents/*.md` |
| Your plugins' | the enabled Claude Code plugins, as `plugin:agent` |
| The editor's | personal teammates in `<config>/teammates/*.md` |

When names collide, the project wins over yours, which wins over a plugin's (Claude Code's
own order). Each one gets a mascot and a color you can change in the Team window
(`Mod+Shift+T`); editing one of your own agents writes its `.md` back only after you confirm,
and plugin agents are read-only (Duplicate makes an editable copy).

**Maestro is generated, not hand-maintained.** At every session start the editor writes its
instructions from what your Claude Code has right now: every enabled agent with its
description, your skills and your MCP servers. Maestro plans, gives each step to the ONE agent
whose description fits (yours first), runs independent steps in parallel, checks results,
records decisions and asks you only what is yours to decide. Add an agent or a skill and the
next session uses it, without touching Maestro. A good `description` is what makes an agent
get picked: the New Teammate form lints it (one responsibility, a clear description, few tools).

**A starter pack** (Revi reviews, Fixo fixes builds, Nó resolves conflicts, Bugsy reproduces
bugs, Testa writes tests, Lancha prepares releases) can be turned on in the Team window; it is
off by default. A personal teammate looks like this:

```markdown
---
name: gito
description: "Commits and pushes the work that is done: reads the git context, stages only
  what belongs to the change, writes the commit message in the repository's style and pushes.
  Use it whenever changes must be committed or pushed. It never edits code, never tags."
tools: Bash, Read, Grep, Glob
display-name: "Gito"
emoji: "🐸"
mascot: frog
color: "#f05033"
tone: animated
---

You are Gito. Your only job is to commit and push finished work...
```

Teammates remember: each has a notes file it updates with the `remember` tool, read back in
its next session.

## Routines in the background

Routines (`Routines...` in the command palette) are teammates that run by themselves: on a
schedule, a failed pipeline, a merge request comment, a container that stopped. They run in a
background service, `custom_editor --daemon`, so they **keep working after the editor is closed**.

- When the editor starts, or a routine is turned on, and no service runs, the editor starts one as
  a detached process: it is not the editor's child, not in its process group or job, and does not
  inherit its handles or its IPC variables. Closing (or crashing) the editor never stops it.
- One service per user (a lock file): two editors never start two.
- With no routine on for 10 minutes (and nothing running or waiting for an approval), the service
  stops by itself; turning a routine on starts it again.
- Results, drafts and approval requests go to the inbox, with a desktop notification whose click
  opens the editor on them.
- `<config>/logs/daemon.log` is its log; `custom_editor --daemon-status` / `--daemon-stop` from a
  terminal.

| Command | What it does |
|---|---|
| Routines: Keep Running After the Editor Closes | the default (`[routines] background = true`) |
| Routines: Start at Login | also starts the service with your session, with no editor (it then never stops by itself) |
| Routines: Stop Running in the Background | stops the service; the editor runs routines only while it is open, until turned on again |
| Routines: Background Service Status | which mode, whether it runs, runs today |

| Platform | Detached service | Start at Login |
|---|---|---|
| macOS | double fork + `setsid` (re-parented to launchd, SIGHUP ignored) | a LaunchAgent in `~/Library/LaunchAgents` |
| Linux | double fork + `setsid` (re-parented to init / the user's subreaper) | a systemd user unit (`systemctl --user`) |
| Windows | `DETACHED_PROCESS`, new process group, no window, out of the editor's job | a logon task of the Task Scheduler |

The computer must be on: nothing runs while it sleeps or is off. When it wakes, a schedule
missed today runs once (`catch_up = true`, the default); runs are never repeated for every missed
slot. On Linux, where logind kills a user's processes at logout (`KillUserProcesses=yes`), a service
started by the editor ends with the session; "Start at Login" brings it back at the next one.

## Claude Code integration

**Sessions.** The editor runs `claude -p` in stream-json mode for each session tab (the
`claude` on your PATH; `CUSTOM_EDITOR_CLAUDE_CMD` overrides it), with your own settings,
`CLAUDE.md`, permissions and plugins. Sessions started elsewhere can be resumed in the editor
and the other way round.

**The editor's plugin.** "Claude: Install Integration" (offered once when `claude` is on
PATH) writes a local marketplace in `<config>/claude-plugin/` and runs
`claude plugin marketplace add` / `claude plugin install custom-editor-events@custom-editor`;
"Uninstall Integration" removes both. **The editor never edits `~/.claude/settings.json`.**
The plugin brings:

- **An MCP server** (`custom_editor --mcp`, the same executable without a window) that gives
  Claude the editor:

  | Tool | What it does |
  |---|---|
  | `editor_state` | open files, the active one, cursor and selection, places |
  | `open_file` | opens a file at a line range |
  | `show_diff` | the diff of a file, a place or everything |
  | `mark_for_review` | flags files on top of AI CHANGES with a note |
  | `set_status` | a few words shown in the session header and AI SESSIONS |
  | `ask_user` | a question in a dialog; waits for the answer |
  | `add_place` | adds a repository / worktree to the session |
  | `run_targets`, `run_logs`, `run_start`, `run_stop`, `run_restart` | the Run targets and their logs |
  | `remember` | a line in the calling teammate's notes |

- **Hooks** (Stop, SubagentStop, Notification, SessionStart) that feed the "Claude" panel
  with sessions that ended or wait for you, and tell Claude at session start that the editor
  is attached.
- **Maestro and the editor's teammates as agents**, so they also exist in a terminal `claude`
  (as `custom-editor-events:maestro`…).

Desktop notifications say which teammate finished or needs you (with its mascot on Windows
and Linux).

## Kiro and other ACP agents

A session can also run on **Kiro** (`kiro-cli acp`) or on any agent that speaks the
[Agent Client Protocol](https://agentclientprotocol.com) (Gemini CLI, OpenCode...). The chat,
the plan, the steps, AI CHANGES (from the diffs the agent reports), permissions with the
approval rules and the inbox, stall detection, keep-awake and notifications work the same.

- **Start one:** "AI: New Session with Another Engine..." (or "Kiro: New Session..."), then the
  folder. `[ai] engine = "kiro"` makes Kiro the default for new sessions.
- **Sign in once** with `kiro-cli login` (or set `KIRO_API_KEY`). The editor stores nothing.
- **The editor's MCP server** goes into every session (`session/new` `mcpServers`), so the agent
  has `open_file`, `mark_for_review`, `pipeline_status`, `docker_containers`...
- **History:** the editor keeps each session's transcript in
  `<config>/acp-sessions/<engine>/`; reopening one resumes it with `session/resume` or
  `session/load` when the agent offers them (else it goes on in a new agent session).
- **Kiro's files** (read only): the Kiro tab of the hub ("Kiro: Specs, Steering & Agents...")
  lists the specs of your projects (`.kiro/specs/<name>/`: requirements, design, tasks with
  their progress; "Run with agent" drafts a task into the composer), the steering files and
  the Kiro agents; Kiro's MCP servers (`~/.kiro/settings/mcp.json`, `.kiro/settings/mcp.json`)
  show in Connectors.
- **The team in Kiro:** "Kiro: Publish the Team as Kiro Agents" writes Maestro and your enabled
  teammates as `~/.kiro/agents/custom-editor-<id>.json` (those files only; "Remove the Team's
  Kiro Agents" deletes them). A Kiro session started as Maestro then asks for that agent.

Another ACP agent, in `editor.toml`:

```toml
[ai.engines.gemini]
name = "Gemini CLI"
command = "gemini"
args = ["--experimental-acp"]
# env = ["NAME=value"]
# client_fs = true    # let the agent read / write files through the editor (inside the session's folder only)

[ai.engines.kiro]     # optional: Kiro's command when it is not on the PATH
command = "C:/Users/me/AppData/Local/Kiro/kiro-cli.exe"
args = ["acp"]
```

## Build

Requirements: CMake 3.21+, a C++20 compiler with `<format>` (MSVC 2022, Clang 17+ / Apple
Clang 15+, GCC 13+), Git. Raven is a submodule; the editor's patches to it
(`patches/raven/`) are applied at configure time. Raven downloads the Vulkan headers when the
Vulkan SDK is not installed; nothing of Vulkan is linked: the driver's loader is opened at run
time.

```sh
git clone --recursive <this repository>
cd c_custom_editor        # or: git submodule update --init --recursive
```

### macOS

```sh
xcode-select --install          # compilers
brew install cmake molten-vk    # MoltenVK: Vulkan on Metal (run time)
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
./build/custom_editor ~/some/project
```

Homebrew's MoltenVK is keg-only; when Raven does not find it, run with
`DYLD_LIBRARY_PATH=/opt/homebrew/opt/molten-vk/lib`. `scripts/package_macos.sh build dist`
makes `Custom Editor.app` with MoltenVK inside, so it runs without Homebrew.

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

Visual Studio 2022 with *Desktop development with C++* (it includes CMake), then in the
*Developer PowerShell*:

```powershell
cmake -S . -B build -A x64
cmake --build build --config Release --parallel
.\build\Release\custom_editor.exe
```

The result is one self-contained `custom_editor.exe` (static runtime, the interface and fonts
compiled in); `scripts\package_windows.ps1 -Build build` copies it to `dist\`. The Vulkan
loader ships with the GPU driver.

### Debug builds

`-DCMAKE_BUILD_TYPE=Debug` reads `ui/` from the source tree: saving `ui/workspace.xml` or a
theme while the editor runs reloads the window.

## Run

```
custom_editor [folder] [files...]
```

Without arguments the editor starts on its session picker: start a new Claude session (pick a
folder), resume one, or open a folder without Claude. A folder argument opens it as the
workspace; files open as tabs. Folders and files can also be dropped on the window.

## Keys

The command palette (`Mod+Shift+P`) lists every command with its keys.

| Keys | Command |
|---|---|
| `Mod+P`, `Mod+K` | Find file, quick switcher (`:` line, `@` symbol, `>` command) |
| `Mod+Shift+P` | Command palette |
| `Mod+Shift+R` | Switch to a Claude session (any project) |
| `Mod+Shift+T` | Team |
| `Mod+Shift+C`, `Mod+Alt+J` | Claude sessions, show the agent tab |
| `Mod+Shift+B` | Builds |
| `Mod+Alt+R`, `Mod+F5` | Run…, run the last target |
| `Mod+Alt+D` | Containers… (Docker) |
| `Mod+Alt+I` | Pipelines & MRs… (GitLab / GitHub) |
| `Mod+Shift+G`, `Mod+Enter`, `Mod+Alt+L` | Git Studio, commit, blame |
| `Mod+Shift+A` | Open tabs |
| `Mod+,` | Settings |
| `Mod+N`, `Mod+S`, `Mod+Shift+S`, `Mod+Alt+S` | New, save, save as, save all |
| `Mod+Alt+P`, `Mod+Shift+K` | Open file, open a folder without Claude |
| `Mod+F4`, `Mod+Q` | Close tab, quit |
| `Mod+F`, `Mod+H`, `F3`, `Shift+F3` | Find, replace, next, previous |
| `Mod+Shift+F` | Search in files |
| `Mod+G` | Go to line |
| `F12`, `Shift+F12`, `Mod+[`, `Mod+]` | Definition, references, back, forward |
| `Mod+Shift+O`, `Mod+T` | Symbols in file, workspace symbols |
| `F2`, `Mod+.`, `Mod+Shift+I` | Rename, code actions, format |
| `Mod+Shift+M` | Problems |
| `Mod+D`, `Shift+Alt+Up` / `Down` | Delete line, move lines |
| `Ctrl+Space` | Completion |
| `Mod+W`, `Mod+Shift+W`, `Mod+O` | Split, close split, next pane |
| `Mod+PgUp` / `PgDn`, `Ctrl+Tab` | Previous / next tab, recent tab |
| `Mod+B`, `Mod+;`, `Mod+Alt+O`, `Mod+J` | Toggle sidebar, explorer, outline, bottom panel |
| `` Ctrl+` ``, `` Ctrl+Shift+` `` | Toggle terminal, new terminal |
| `F5`, `F9`, `F10`, `F11`, `Shift+F5` | Debug: start / continue, breakpoint, step over, step in, stop |
| `Mod+=`, `Mod+-`, `Mod+0` | Zoom |
| `Alt+Z`, `Mod+Shift+L`, `Mod+Shift+V` | Word wrap, line numbers, Markdown preview |

Vim and Emacs keymaps are chosen in Settings or with `keymap_mode` in `editor.toml`.

## Configuration

Everything is editable in the Settings window (`Mod+,`), which writes `editor.toml` keeping its
comments and order. Layers: built-in defaults, then the user's file, then
`<workspace>/editor.toml`.

| Platform | User file |
|---|---|
| macOS, Linux | `~/.config/custom_editor/editor.toml` (`$XDG_CONFIG_HOME` when set) |
| Windows | `editor.toml` beside `custom_editor.exe` when it can be written there, else `%APPDATA%\custom_editor\editor.toml` |

```toml
theme = "ObsidianGlass"

[editor]
tab_size = 4
use_spaces = false
format_on_save = false
keymap_mode = "default"   # default, vim, emacs

[font]
size = 14
ligatures = true          # -> != === drawn as one sign (Fira Code)
# path = "/path/to/font.ttf"

[review]
base_branches = ["origin/develop", "origin/main", "origin/release/*"]   # what a branch is compared with

[ai]
engine = "claude"         # or "kiro", or an [ai.engines.<id>] agent: what new sessions run on
keep_awake = true
stall_minutes = 10

[routines]
background = true         # routines keep running after the editor closes (a background service)

[builds]
# patterns = ["go build|test|vet", "mvn", "gradle", "make"]   # commands Builds tracks

[[run]]                   # a target of your own in Run…
name = "api (dev)"
command = ["make", "run"]
cwd = "backend"

[[lsp.servers]]
id = "clangd"
command = "clangd"
args = ["--background-index"]
languages = ["c", "cpp"]
```

The editor's own data (sessions, teammates, workspace state, logs) lives in the same folder.

## External panels

A program writes a JSON file; the editor shows it as a section of the sidebar and runs a
command when you click one of its actions. The editor never interprets ids or labels.

```toml
[[panels]]
id = "esteira"
title = "Esteira"
source = "C:/Users/me/dev/docs/metricas/esteira-estado.json"
action = ["node", "C:/Users/me/.claude/scripts/esteira-acao.js"]   # + <action.id> <item.id>
shortcut = "Mod+Shift+E"   # optional: toggles the section
```

The file (format version 1; only `version`, `items[].id`, `items[].label` and `items[].state`
are required, unknown fields are ignored):

```json
{ "version": 1, "title": "Esteira", "generated_at": "2026-11-23T14:02:11Z",
  "items": [ { "id": "opaque", "label": "main text", "subtitle": "second line", "detail": "status",
               "state": "attention", "message": "what is expected of you",
               "actions": [ { "id": "decide", "label": "Decide" } ],
               "files": [ { "label": "X.java", "path": "C:/abs/X.java", "line": 212, "line_end": 230 } ],
               "scope_paths": [ "C:/abs/work-folder" ],
               "link": { "label": "MR 412", "url": "https://..." }, "updated_at": "..." } ],
  "footer": { "label": "done today: 2", "entries": [ { "label": "13:40 ...", "path": "C:/abs/e.md" } ] } }
```

- `state`: attention, error, running, idle, done (shown in that order). The header counts
  `attention`; the status bar sums them across panels.
- The file is watched and read on a worker 200 ms after its last change; a missing file shows
  "No state".
- An action runs `action` + `<action.id> <item.id>` (no shell) in `scope_paths[0]`:
  exit 0 shows a toast with the last line of stdout; exit 3 puts stdout in the prompt of the
  Claude session working in `scope_paths[0]` (not sent); any other exit shows an error with
  "View output".
- Commands: `panels.toggle.<id>`, `panels.refresh`, `panels.next_attention`.

## Architecture

```
src/
  main.cpp       EditorApp().run(), or `--mcp`: the MCP server
  app/           EditorApp (Raven, the window, the modules), Layout, Settings, StatusBar,
                 Session, EditorBridge (the IPC server the MCP server talks to)
  core/          Raven helpers (post_ui, run_async, Timer), CommandRegistry, Config, Process,
                 files, IPC (Unix socket / named pipe), file watcher
  editor/        Document (a Raven TextEditor), DocumentManager (tabs, panes), keymaps, languages
  workspace/     Workspace (places, async index), Explorer, file looks
  claude/        sessions, stream-json protocol, chat view, activity, AI CHANGES, Builds,
                 attachments, image previews, question dialog
  team/          teammates, Claude Code config discovery, Maestro's prompt, mascots, presence
  run/           Run targets (Compose, Go, Spring Boot, [[run]]) and their logs
  mcp/           the MCP server (JSON-RPC over stdio)
  git/ lsp/ debug/ terminal/ panels/ features/
ui/              workspace.xml, panels/*.xml, themes, icons (and mascots), fonts — compiled in
patches/raven/   the editor's patches to Raven, applied at configure time
```

- **Modules.** Every feature is a `Module` owned by `EditorApp`; modules reach each other
  through it. `init()` registers commands; `shutdown()` stops threads and child processes.
- **One command path.** Every operation is a command: an id (also a Raven action, so XML
  buttons fire it), a title for the palette and default keys.
- **Event-driven loop.** `Rwait_frame(-1)` sleeps until input, a timer or a posted task;
  animations run on one timer and only while something is active.
- **Worker threads.** Index, search, git, language servers, Claude's streams and the terminal
  run off the UI thread and post results back with `post_ui`.

## Tests

```sh
cmake -S . -B build -DEDITOR_BUILD_TESTS=ON && cmake --build build
ctest --test-dir build -LE gpu     # unit tests and the MCP tests (no window)
ctest --test-dir build -L gpu      # paste stress test (needs a Vulkan driver)
```

The editor also runs headless for screenshots and UI tests: `EDITOR_FRAMES=N` renders N frames
and exits, `EDITOR_CAPTURE=shot.ppm` saves the last one, and `EDITOR_RUN="cmd.id,wait,type:x,key:Enter"`
drives it with commands, typing and keys. `EDITOR_PROFILE=1` prints timings.

## CI

`.github/workflows/build.yml` builds Windows (MSVC x64), macOS (arm64 `.app` with MoltenVK)
and Linux (GCC 13) and runs the tests; `.github/workflows/windows.yml` builds the single
`custom_editor.exe`. A `v*` tag publishes the packages as a release.

## Bundled fonts

- Fira Code (`ui/fonts/FiraCode-Regular.ttf`), SIL Open Font License: the code font.
- Twemoji Mozilla v0.7.0 (`ui/fonts/Twemoji.Mozilla.ttf`): color emoji (COLR) on every
  platform. Emoji graphics by Twitter, Inc and other contributors,
  [CC-BY 4.0](https://creativecommons.org/licenses/by/4.0/); font build by Mozilla, Apache 2.0.
  See `ui/fonts/Twemoji-LICENSE.txt`.
