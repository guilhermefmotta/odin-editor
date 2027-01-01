# Third-party notices

Odin is released under the [MIT License](LICENSE). It builds on, bundles or
redistributes the components below, each under its own license. When you redistribute a binary
of the editor (the single executable, the macOS `.app`, the Linux tarball), keep this file and
the license files it points to next to it.

## Compiled into the executable

| Component | Where | License | Notes |
|---|---|---|---|
| [Raven](https://github.com/oscar-soirey/Raven) (Oscar Soirey) | `third_party/raven` (git submodule) | Apache License 2.0, see `third_party/raven/LICENSE` and `third_party/raven/NOTICE` | The GUI toolkit (Vulkan). The editor applies its own changes to it at configure time from `patches/raven/*.patch`; those patches are modifications of Raven and are under Apache 2.0 as well. A binary must carry Raven's `NOTICE`. |
| Raven's own third-party code | `third_party/raven/third_party/` | see `third_party/raven/THIRD_PARTY.md` | stb_truetype and stb_image (public domain or MIT), nanosvg (zlib), Roboto (Apache 2.0), Roboto Mono (OFL 1.1), Wayland protocol XML (MIT). |
| [libvterm](https://www.leonerd.org.uk/code/libvterm/) (Paul Evans) | `third_party/libvterm` | MIT, see `third_party/libvterm/LICENSE` | The embedded terminal. |
| [libgit2](https://libgit2.org) 1.9.7 (the libgit2 contributors) | downloaded at configure time by `cmake/libgit2.cmake` (release tarball, SHA-256 pinned), linked statically | GPLv2 **with the linking exception** (linking it into a program under any license is allowed; changes to libgit2 itself stay GPLv2), see `COPYING` in its source (`<build>/_deps/libgit2-src/COPYING`) | The repositories' status (`src/git/status_engine`), unmodified. Built without SSH, HTTPS, NTLM or GSSAPI. Its bundled code compiled in with it, each under the license `COPYING` lists: zlib (zlib), PCRE2 (BSD), llhttp (MIT), xdiff (LGPL 2.1+), SHA-1 collision detection (MIT). A binary must carry libgit2's `COPYING`. |
| [sentry-native](https://github.com/getsentry/sentry-native) 0.17.7 (Functional Software, Inc. dba Sentry) | downloaded at configure time by `cmake/sentry.cmake` (release archive, SHA-256 pinned), linked statically — **only in builds given a Sentry DSN** (`ODIN_SENTRY_DSN`, docs/crash-reporting.md); open-source builds do not contain it | MIT, see `LICENSE` in its source (`<build>/_deps/sentry-src/LICENSE`) | Optional, opt-in crash reports. With the default `inproc` backend nothing else of it is compiled in; the `crashpad` backend adds Crashpad (Apache 2.0, with mini_chromium BSD-3-Clause, zlib) and ships `crashpad_handler`, the `breakpad` backend adds Breakpad (BSD-3-Clause); a binary built so must carry those licenses (`<build>/_deps/sentry-src/external/`). |
| [Monocypher](https://monocypher.org) 4.0.2 (Loup Vaillant, Michael Savage, Fabio Scotoni) | `third_party/monocypher` (`monocypher.c`, `monocypher-ed25519.c` and their headers, unmodified) | BSD-2-Clause or CC0-1.0 (your choice), see `third_party/monocypher/LICENCE.md` | Ed25519 signature checks of the Odin Cloud license (docs/cloud.md). |
| [fzf](https://github.com/junegunn/fzf) 0.76 (Junegunn Choi) | `src/core/fuzzy.cpp` (a C++ port, not the Go code) | MIT, Copyright (c) 2013-2026 Junegunn Choi; the license text is in the header of `src/core/fuzzy.cpp` | The fuzzy matching and ranking of every picker: a port of fzf's `src/algo/algo.go` (FuzzyMatchV1/V2, the exact / prefix / suffix / equal matches, the bonus scheme), `src/algo/normalize.go` (the table of Latin letters with diacritics), the term parsing of `src/pattern.go` and the tiebreaks of `src/result.go`. |
| [graphify](https://github.com/Graphify-Labs/graphify) (Safi Shamsi and the Graphify contributors) | `src/graph/` (a C++ port of its code pipeline, not the Python code) | Apache License 2.0 (earlier contributions MIT), see `bundled_skills/graphify/LICENSE` and `bundled_skills/graphify/NOTICE` | Odin's code graph (docs/graph.md): graphify's detect / extract / build / cluster (its Louvain port) / analyze / report / graph.json / query pipeline re-implemented in C++, same files and formats. Its skill is bundled as-is in `bundled_skills/graphify/` (with a section added on Odin's native path). A binary must carry graphify's `NOTICE`. |
| [tree-sitter](https://github.com/tree-sitter/tree-sitter) 0.25.10 (Max Brunsfeld and the tree-sitter contributors) | downloaded at configure time by `cmake/tree_sitter.cmake` (release tarball, SHA-256 pinned), linked statically | MIT, see `LICENSE` in its source (`<build>/_deps/tree_sitter_core-src/LICENSE`) | The parser of the code graph (src/graph), unmodified. |
| tree-sitter grammars: [python](https://github.com/tree-sitter/tree-sitter-python) 0.25.0, [javascript](https://github.com/tree-sitter/tree-sitter-javascript) 0.25.0, [typescript / tsx](https://github.com/tree-sitter/tree-sitter-typescript) 0.23.2, [go](https://github.com/tree-sitter/tree-sitter-go) 0.25.0, [rust](https://github.com/tree-sitter/tree-sitter-rust) 0.24.2, [c](https://github.com/tree-sitter/tree-sitter-c) 0.24.2, [cpp](https://github.com/tree-sitter/tree-sitter-cpp) 0.23.4, [java](https://github.com/tree-sitter/tree-sitter-java) 0.23.5, [c-sharp](https://github.com/tree-sitter/tree-sitter-c-sharp) 0.25.2, [ruby](https://github.com/tree-sitter/tree-sitter-ruby) 0.23.1, [php](https://github.com/tree-sitter/tree-sitter-php) 0.26.0, [bash](https://github.com/tree-sitter/tree-sitter-bash) 0.25.1 (the tree-sitter contributors), [kotlin](https://github.com/fwcd/tree-sitter-kotlin) 0.3.8 (fwcd) | downloaded at configure time by `cmake/tree_sitter.cmake` (release tarballs, SHA-256 pinned), their generated `parser.c` / `scanner.c` compiled in | MIT each, see `LICENSE` in each source (`<build>/_deps/ts_<name>-src/LICENSE`) | The languages the code graph reads. |
| [Lua](https://www.lua.org) 5.4.7 (Lua.org, PUC-Rio) | `third_party/lua` (the official release's `src/`, `doc/` and `README`, unmodified; tarball SHA-256 in `third_party/lua/VERSION.txt`) | MIT, see `third_party/lua/LICENSE` | Compiled into `odin-plugin-host` (the plugins' runtime, `src/plugin_host`), not into `odin-editor`; only its core and safe libraries. |
| [stb_image_write](https://github.com/nothings/stb) 1.16 (Sean Barrett) | `third_party/stb/stb_image_write.h` | Public domain or MIT (the header's own text) | Screenshots / PNG output. |

## Bundled programs (shipped beside the executable)

| Component | Where | License | Notes |
|---|---|---|---|
| [ripgrep](https://github.com/BurntSushi/ripgrep) 16.0.0 (Andrew Gallant) | `rg` / `rg.exe` beside `odin-editor` (in the macOS `.app`: `Contents/MacOS/rg`), the official release binary, unmodified: version and SHA-256 pinned in `scripts/ripgrep.json`, fetched by `scripts/fetch_ripgrep.sh` at packaging time (never committed) | MIT or the Unlicense (your choice), see `third_party/ripgrep/COPYING`, `LICENSE-MIT` and `UNLICENSE` (copied into the packages' `licenses/ripgrep/`) | Search in Files and the bots' `search` tool (`src/features/ripgrep`), run as a separate program. The release binaries are built with the Rust crates ripgrep depends on (MIT / Apache 2.0 / Unlicense) and PCRE2 (BSD-3-Clause with the PCRE2 exception). |

## Fonts and graphics (in `ui/`, compiled into the executable)

| Asset | File | License | Notes |
|---|---|---|---|
| [Fira Code](https://github.com/tonsky/FiraCode) | `ui/fonts/FiraCode-Regular.ttf` | SIL Open Font License 1.1, see `ui/fonts/FiraCode-OFL.txt` | The code font. |
| [Inter](https://github.com/rsms/inter) | `ui/fonts/Inter-Regular.ttf` | SIL Open Font License 1.1, see `ui/fonts/Inter-OFL.txt` | The interface font. |
| [Twemoji Mozilla](https://github.com/mozilla/twemoji-colr) v0.7.0 | `ui/fonts/Twemoji.Mozilla.ttf` | Graphics: Twemoji, Copyright Twitter, Inc and other contributors, [CC-BY 4.0](https://creativecommons.org/licenses/by/4.0/). Font build: Mozilla Foundation, Apache License 2.0. See `ui/fonts/Twemoji-LICENSE.txt` | Color emoji (COLR), unmodified. CC-BY 4.0 requires this attribution to travel with the font. |
| Icons and mascots | `ui/icons/*.svg`, `ui/icons/mascots/*.svg`, `assets/icon.*` | MIT (this project) | Made for this project. |
| Theme palettes | `ui/themes/*.xml` | MIT (this project) | Dracula, Gruvbox Dark and Handmade Hero reuse the color values of those schemes (Dracula and Gruvbox are MIT; Handmade Hero follows the 4coder theme of that name); no code or files of theirs are included. |
| VS Code themes (converted) | `ui/themes/*.xml` named in `scripts/vscode_themes.json`: One Dark Pro, Tokyo Night, Catppuccin, Nord, Night Owl, Ayu, GitHub, Rosé Pine, Solarized, Monokai, Kanagawa, Everforest, Material Palenight, SynthWave '84 | Each under its own license (all MIT), reproduced in full in `third_party/themes/LICENSES.md` | Colors taken from those VS Code color themes by `scripts/gen_themes.py --fetch-bundled` (the converter is `src/core/vscode_theme`); each theme file names its author, license and source in its first comment. Themes users install from Open VSX in the editor stay on their computer with their own license (`<config>/themes/*.json`). |

## Needed to build or run, not part of the repository

| Component | License | How it is used |
|---|---|---|
| Vulkan-Headers (Khronos) | Apache 2.0 or MIT | From the Vulkan SDK or downloaded by Raven's CMake at configure time; no Vulkan library is linked (the loader is opened at run time). |
| [MoltenVK](https://github.com/KhronosGroup/MoltenVK) (macOS) | Apache License 2.0 | `scripts/package_macos.sh` copies `libMoltenVK.dylib` into the `.app` when found; a redistributed `.app` must include MoltenVK's license. |
| Claude Code, `kiro-cli`, other ACP agents, `glab`, `gh`, `git`, `docker`, language servers | their own licenses | Run as external programs found on `PATH`; nothing of them is bundled. |
| Google Chrome, Microsoft Edge, Chromium or Brave (the embedded browser) | their own licenses | Found where it is installed and run headless through the Chrome DevTools Protocol (`src/browser`); nothing of it is bundled or downloaded. The WebSocket client (RFC 6455) and its SHA-1 are this project's own code (MIT). |

## Design references (not compiled in)

`layout/` holds HTML / PNG mockups of the "Obsidian Glass" design that the first interface was
modeled on. They load Tailwind CSS and Google Fonts from their CDNs and are not part of the build.
