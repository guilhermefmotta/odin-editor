# Custom Editor

A keyboard-first code editor in C++20 on [Raven](https://github.com/oscar-soirey/Raven),
a C GUI library that draws with Vulkan. It is a port of the Odin + raylib editor in
`~/dev/custom_editor` (and the features of its `epic-1` branches), redrawn to the
**Obsidian Glass** design in [`layout/`](layout/).

- Workspace with a permanent file tree, editor tabs in up to two panes, a file outline, a status bar
- Quick open (`Mod+P`), command palette (`Mod+Shift+P`), find / replace (`Mod+F`), search in files (`Mod+Shift+F`)
- Vim and Emacs keymaps, Git Studio, LSP, debugger, embedded terminal and Claude Code sessions
- Event-driven: nothing is drawn while nothing changes; heavy work runs on worker threads

`Mod` is **Cmd** on macOS and **Ctrl** on Windows and Linux.

## Build

Requirements: CMake 3.21+, a C++20 compiler with `<format>` (MSVC 2022, Clang 17+ / Apple
Clang 15+, GCC 13+), Git. Raven is a submodule; it downloads the Vulkan headers when
the Vulkan SDK is not installed. Nothing of Vulkan is linked: the driver's loader is
opened at run time.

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
makes `Custom Editor.app` with MoltenVK inside (`Contents/Frameworks`), so the app runs
without Homebrew.

### Linux

```sh
sudo apt install build-essential g++-13 cmake git libx11-dev ninja-build   # Debian / Ubuntu 24.04
sudo dnf install gcc-c++ cmake git libX11-devel ninja-build                # Fedora
CXX=g++-13 cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
./build/custom_editor
```

At run time: the Vulkan loader (`libvulkan1` / `vulkan-loader`) and your GPU's Vulkan
driver (`mesa-vulkan-drivers`, NVIDIA...). X11 and Wayland both work; Wayland is loaded
at run time. `scripts/package_linux.sh build dist` makes a `.tar.gz` with a `.desktop` file.

### Windows

Visual Studio 2022 with *Desktop development with C++* (it includes CMake), then in the
*Developer PowerShell*:

```powershell
cmake -S . -B build -A x64
cmake --build build --config Release --parallel
.\build\Release\custom_editor.exe
```

The Vulkan loader ships with the GPU driver. `scripts\package_windows.ps1 -Build build`
makes a zip.

### Debug builds

`-DCMAKE_BUILD_TYPE=Debug` reads `ui/` from the source tree: saving `ui/workspace.xml` or
a theme while the editor runs reloads the window.

## Run

```
custom_editor [folder] [files...]
```

A folder becomes the workspace; files open as tabs. Without arguments the last session
comes back (workspace, open files, cursors, keymap). Folders and files can also be
dropped on the window.

## Keys

The command palette (`Mod+Shift+P`) lists every command with its keys. The defaults
follow the Odin editor:

| Keys | Command |
|---|---|
| `Mod+P` / `Mod+K` | Quick open / quick switcher (prefix `:` line, `@` symbol, `>` command) |
| `Mod+Shift+P` | Command palette |
| `Mod+N`, `Mod+S`, `Mod+Shift+S`, `Mod+Alt+S` | New, save, save as, save all |
| `Mod+Alt+P`, `Mod+Shift+K` | Open file, open workspace folder |
| `Mod+F4`, `Mod+Q` | Close tab, quit |
| `Mod+F`, `Mod+H`, `F3`, `Shift+F3` | Find, replace, next, previous |
| `Mod+Shift+F` | Search in files |
| `Mod+G` | Go to line |
| `F12`, `Mod+[`, `Mod+]` | Go to definition, back, forward |
| `Mod+Shift+O` | Symbols in file |
| `Mod+D` | Delete line |
| `Shift+Alt+Up` / `Down` | Move lines |
| `Ctrl+Space` | Completion |
| `Mod+W`, `Mod+Shift+W`, `Mod+O` | Split, close split, next pane |
| `Mod+PgUp` / `PgDn`, `Ctrl+Tab` | Previous / next tab, recent file |
| `Mod+;`, `Mod+Shift+G`, `Mod+Shift+D`, `Mod+Shift+C` | Explorer, Git Studio, debugger, Claude sessions |
| `Mod+Alt+B`, `Mod+Alt+O`, `Mod+J` | Toggle sidebar, outline panel, bottom panel |
| `Mod+Enter`, `Mod+Alt+L` | Git commit, blame |
| `Mod+=`, `Mod+-`, `Mod+0` | Zoom |
| `Alt+Z`, `Mod+Shift+L`, `Mod+Shift+V` | Word wrap, line numbers, Markdown preview |
| `Mod+,` | Settings (`editor.toml`) |
| `F5` | Refresh the explorer |

Vim (`NORMAL` / `INSERT` / `VISUAL` modes, motions, operators, text objects, registers,
`:` commands) and Emacs (`C-x` prefixes, kill ring, marks) keymaps are chosen in the
toolbar or with `keymap_mode` in `editor.toml`.

## Configuration

`editor.toml` uses the format of the Odin editor, so one file serves both. Layers:
built-in defaults, then the user's file, then `<workspace>/editor.toml`.

| Platform | User file |
|---|---|
| macOS, Linux | `~/.config/custom_editor/editor.toml` (`$XDG_CONFIG_HOME` when set) |
| Windows | `%APPDATA%\custom_editor\editor.toml` |

```toml
theme = "ObsidianGlass"

[editor]
tab_size = 4
use_spaces = false
line_numbers = true
word_wrap = false
keymap_mode = "default"   # default, vim, emacs

[font]
size = 14
ligatures = true   # -> != === as one sign (OpenType calt/liga, shaped in Raven: patch 0012)
# path = "/path/to/font.ttf"   # default: the bundled Fira Code

[performance]
max_file_size_kb = 16384

[[lsp.servers]]
id = "clangd"
command = "clangd"
args = ["--background-index"]
languages = ["c", "cpp"]
```

`Mod+,` opens the file (it is created with these defaults the first time). The session
and recent files live in the same folder.

## External panels

A program writes a JSON file; the editor shows it as a collapsible section of the
explorer sidebar and runs a command when you click one of its actions. The editor
never interprets ids or labels.

```toml
[[panels]]
id = "esteira"
title = "Esteira"
source = "C:/Users/me/dev/docs/metricas/esteira-estado.json"
action = ["node", "C:/Users/me/.claude/scripts/esteira-acao.js"]   # + <action.id> <item.id>
shortcut = "Mod+Shift+E"   # optional: toggles the section
```

The file (format version 1; only `version`, `items[].id`, `items[].label`, `items[].state`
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

- `state`: attention, error, running, idle, done (shown in that order). The section header
  counts `attention`; the status bar sums them across panels (click: the next one).
- The file is watched (kqueue / inotify / ReadDirectoryChangesW on its folder, so a writer's
  temporary + rename is seen), read on a worker 200 ms after the last change, and the section
  is redrawn only when the text changed. A missing file shows "No state".
- An action runs `action` + `<action.id> <item.id>` as separate arguments (no shell), in
  `scope_paths[0]`, off the UI thread, its button disabled meanwhile:
  exit 0: a toast with the last line of stdout; exit 3: the Claude agent tab working in
  `scope_paths[0]` (a live one, else a new session) gets stdout in its prompt, not sent;
  any other exit: an error toast with stderr and "View output".
- Selecting an item narrows the Changes of the agent tabs to the groups of its `scope_paths`.
- Commands: `panels.toggle.<id>`, `panels.refresh`, `panels.next_attention`.

### Claude Code integration

The "Claude" panel shows Claude Code sessions that ended (done) or wait for you
(attention), from a Claude Code plugin the editor ships. "Claude: Install Integration"
(offered once at a first start when `claude` is on PATH) writes a local marketplace in
`<config>/claude-plugin/` and runs `claude plugin marketplace add <that folder>` and
`claude plugin install custom-editor-events@custom-editor`; "Claude: Uninstall Integration"
runs `claude plugin uninstall` and `claude plugin marketplace remove` (when the editor added
it). The editor never edits `~/.claude/settings.json` itself. The plugin's hooks (Stop,
SubagentStop, Notification; a POSIX sh script, a PowerShell script on Windows, both exit 0)
append one JSON line per call to `<config>/claude-events.jsonl`. `[claude] integration_panel =
false` hides the panel.

## Architecture

```
src/
  main.cpp                 EditorApp().run()
  app/                     EditorApp (owns Raven, the window, the modules), Layout (panels,
                           responsive widths), StatusBar, Session, Module (base class)
  core/                    Raven helpers (post_ui, run_async, RAII Timer), CommandRegistry,
                           Config (editor.toml), Process (pipes; POSIX / Win32), files, ui_kit
  editor/                  Document (wraps a Raven TextEditor), DocumentManager (tabs, panes),
                           Keymap + KeymapLayer (Vim, Emacs), languages
  workspace/               Workspace (folder, async file index, recents), Explorer (tree)
  features/                Outline, FindWidget, GlobalSearch, Palette
  git/ lsp/ debug/         Git Studio, language servers, debugger
  terminal/ claude/        embedded terminal, Claude Code sessions
ui/
  workspace.xml            the window (Raven XML), regions named for the modules
  themes/obsidian_glass.xml
  icons/*.svg, fonts/
```

- **Object-oriented modules.** Every feature is a `Module` subclass created and owned by
  `EditorApp`; modules reach each other through it (`app_.docs()`, `app_.git()`...).
  `init()` registers commands; `shutdown()` stops threads and child processes.
- **One command path.** Every operation is a command: an id (also the name of a Raven
  action, so XML buttons and menu items fire it), a title for the palette and default keys.
- **Event-driven loop.** `Rwait_frame(-1)` sleeps until input, a timer or a posted task;
  nothing polls per frame. The only per-frame work is reading the cursor position.
- **Worker threads.** The file index, search in files, git, language servers and the
  terminal run off the UI thread and hand results back with `post_ui` (Raven's
  `Rtask_post`). Typing-driven work (outline, LSP sync) is debounced with `Timer`.
- **Layout.** Every panel sits in a splitter and can be resized; on narrow windows the
  outline folds first (below 1180 px), then the sidebar (below 760 px).

## Tests

```sh
cmake -S . -B build -DEDITOR_BUILD_TESTS=ON && cmake --build build
ctest --test-dir build -LE gpu     # unit tests (no window): keys, editor.toml, files, processes
ctest --test-dir build -L gpu      # paste stress test (needs a Vulkan driver)
scripts/stress_editor.sh build/custom_editor 10000 100000 1000000
```

`perf_paste` pastes 10k, 100k and 1M characters of C (clipboard + `Mod+V`, and
`Rtext_editor_insert_text`), then renders frames, scrolls to the end and types 200
characters one by one, with vsync off. It fails when the paste or the CPU work of any
frame takes more than 33 ms for 10k or 100k characters. Results on an Apple Silicon Mac
(MoltenVK; the wall clock includes the wait for the display, which MoltenVK keeps):

| Characters | Paste | Worst frame CPU after paste | Typing, median frame |
|---|---|---|---|
| 10k | 1.6 ms | 5.2 ms | 3.9 ms |
| 100k | 17.5 ms (incl. first frame) | 1.3 ms | 2.8 ms |
| 1M | 7.5 ms | 0.9 ms | 2.6 ms |

## CI

`.github/workflows/build.yml` builds Windows (MSVC x64), macOS (arm64 `.app` with
MoltenVK) and Linux (GCC 13), runs the unit tests and uploads the packages; a `v*` tag
publishes them as a release.

## Layout reference

`layout/` holds the screens the interface follows (HTML + screenshots) and the design
system ([`layout/obsidian_glass/DESIGN.md`](layout/obsidian_glass/DESIGN.md)): the
workspace with the file tree, quick open, find / replace, search in files, command
palette, debugger, Git conflict resolver.

## Bundled fonts

- Fira Code (`ui/fonts/FiraCode-Regular.ttf`), SIL Open Font License: the code font.
- Twemoji Mozilla v0.7.0 (`ui/fonts/Twemoji.Mozilla.ttf`): color emoji (COLR) on every
  platform, so emoji in Claude's answers and in code show in color (macOS's Apple Color
  Emoji is made of bitmaps Raven does not draw). Emoji graphics by Twitter, Inc and other
  contributors, [CC-BY 4.0](https://creativecommons.org/licenses/by/4.0/); font build by
  Mozilla, Apache 2.0. See `ui/fonts/Twemoji-LICENSE.txt`.
