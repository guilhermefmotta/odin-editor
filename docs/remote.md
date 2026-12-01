# Remote development

Work on files that live on another machine (a server over SSH, a WSL distribution, later a Dev
Container) as if they were local: the editor stays on your computer, a small server runs next to
the files. Same idea as VS Code Remote-SSH.

This document is the design every phase follows, the wire protocol, and the status of each phase.

## Targets

Every window / workspace has one **target**:

| Target | Picked from | Transport |
|---|---|---|
| Local | default | none: the editor's own code paths |
| SSH | `~/.ssh/config` hosts, recent hosts, or typed `user@host[:port]` | `ssh -T` (system OpenSSH) |
| WSL | `wsl.exe -l -q` (Windows only) | `wsl.exe -d <distro> -e sh -c …` |
| Dev Container | later phase | `docker exec -i` |

A remote target's paths are the remote machine's absolute POSIX paths. The editor shows and
stores them as URIs:

```
ssh://alice@example.com:2222/home/alice/acme/src/main.c
ssh://acme-dev/srv/acme                     (an alias of ~/.ssh/config)
wsl://Ubuntu-24.04/home/alice/acme
```

`scheme://authority` is the **target key** (one connection per key); what follows is the remote
path. Inside the editor these URIs travel as `fs::path` values like local paths do (tabs, the
workspace roots, recents, the session file), so code that only *shows* or *compares* paths needs no
change. Code that *touches* files must not hand them to `std::filesystem` or to a local program:
it goes through a **Host** (below). `remote::is_uri()` / `remote::split()` / `remote::join()`
(src/remote/target.hpp) are the only parsers; they also accept the single-slash form
(`ssh:/host/path`) that `lexically_normal()` makes of a URI.

## Processes

```
 editor (your computer)                                  remote machine
 ┌──────────────────────────────┐   one child process   ┌─────────────────────────────────┐
 │ Explorer, Docs, Search, Term │   ssh -T host sh -c … │ ~/.custom-editor-server/<ver>/  │
 │        │                     │ ───── stdin ────────▶ │   custom_editor --remote-server │
 │   Host (RemoteHost)          │ ◀──── stdout ──────── │   fs, watch, search, pty, exec  │
 │   Connection + Channel       │   frames (below)      │                                 │
 └──────────────────────────────┘                       └─────────────────────────────────┘
```

- **One transport process per target**: `ssh -T -o BatchMode=yes -o ServerAliveInterval=15 …
  host "sh -c '<bootstrap>'"`. It uses the user's keys, agent and `~/.ssh/config`; the editor
  stores no password and never prompts for one (BatchMode): a host that needs a password says so
  in the error, with the hint to use a key / `ssh-add`. ControlMaster is optional
  (`[remote] control_master = true`, its socket in `<config>/remote/`; not on Windows).
- **The same executable** runs on the remote as `custom_editor --remote-server`: headless, no
  Raven, no Vulkan, no window system. A slim build of the same sources without the UI
  (`custom_editor_server`, CMake target) is what packaging puts in `dist/remote/` because the
  full Linux editor links libX11, which a headless server may not have. Both accept
  `--remote-server` and speak the same protocol.
- **WSL** runs the Linux binary inside the distribution: `wsl.exe -d <distro> -e sh -c '<bootstrap>'`
  (`-e` passes argv as is; equivalent to `--` without a second shell parse).
- **Test transport.** `CUSTOM_EDITOR_REMOTE_TRANSPORT` replaces `ssh … host` by any command
  prefix the bootstrap script is appended to as the last argument, e.g.
  `CUSTOM_EDITOR_REMOTE_TRANSPORT="env HOME=/tmp/rmt/remote-home sh -c"`: the whole path
  (bootstrap, install, handshake, protocol) runs against a local "remote" with its own HOME.

### Bootstrap and install

The bootstrap script (no single quotes in it, so it survives any remote login shell):

```sh
d="$HOME/.custom-editor-server/<version>"; b="$d/custom_editor"
if [ <force> = 1 ] || [ ! -x "$b" ]; then
  echo "#CUSTOM-EDITOR-NEED-INSTALL $(uname -s) $(uname -m)"
  read n || exit 3
  mkdir -p "$d" && head -c "$n" > "$b.part" && [ size ok ] && chmod 755 "$b.part" && mv -f "$b.part" "$b" || { echo "#CUSTOM-EDITOR-INSTALL-FAILED"; exit 5; }
fi
exec "$b" --remote-server
```

1. The editor reads the transport's stdout. Anything before a marker line is ignored (motd,
   rc-file noise).
2. `#CUSTOM-EDITOR-NEED-INSTALL <uname -s> <uname -m>`: the editor maps it to `<os>-<arch>`
   (`linux-x86_64`, `linux-arm64`, `darwin-arm64`, `darwin-x86_64`), finds a binary for it and
   writes `<size>\n<bytes>` to the same stdin (one connection installs and starts). No binary:
   it writes `0\n` (the script exits) and the status shows the paths it looked in and the hint
   below. Lookup order:
   1. `$CUSTOM_EDITOR_REMOTE_BINARIES/<os>-<arch>/custom_editor`
   2. `<exe dir>/remote/<os>-<arch>/custom_editor` (a package), `<exe dir>/../Resources/remote/…` (macOS .app)
   3. `<exe dir>/../dist/remote/<os>-<arch>/custom_editor` (a build tree)
   4. the editor's own executable when `<os>-<arch>` is the local platform
3. `#CUSTOM-EDITOR-REMOTE-SERVER <protocol>`: the server started; binary frames follow.

Artifact layout for packaging: `dist/remote/<os>-<arch>/custom_editor` (built by
`scripts/package_remote_server.sh`, which builds the slim `custom_editor_server` target for the
machine it runs on; cross builds go through the platform's CI job).

### Versions

`<version>` is `git describe --tags --always --dirty` at configure time (`EDITOR_VERSION`).
`initialize` returns the server's version and protocol; a mismatch (another build in the same
folder, a corrupt file) makes the client restart the transport with `force=1`, which reinstalls.
A protocol version the client does not speak is an error after one reinstall attempt.

## Wire protocol (version 3)

Version 2 (phase 2) streams `proc/exec`'s output in progress frames, adds `proc/stderr`, the editor
bridge (`ipc/call` / `ipc/reply`) and `exe` / `ipc` in `initialize`. Version 3 (phase 3) adds TCP
streams for port forwarding (`net/connect`, `net/write`, `net/close`) and `net/ports`. An older
server is reinstalled by the handshake.

### Framing

Both directions carry frames on the transport's stdio:

```
u32 BE  frame length L (bytes after this field; L <= 16 MiB)
u32 BE  header length H (H <= L)
H bytes header: a JSON object (UTF-8)
L-H-4 bytes body: raw bytes (file content, terminal output), may be empty
```

Binary data never goes through JSON (no base64). Readers accept frames split across reads at any
byte and several frames per read (unit-tested). Big payloads are chunked: files are read and
written in 1 MiB ranges, process output in ≤ 64 KiB frames, so a big transfer never holds up
small requests (frames of different requests and streams interleave).

### Messages

| Kind | Header | Body |
|---|---|---|
| request | `{"id":7,"method":"fs/read","params":{…}}` | optional (fs/write data, proc/write input) |
| response | `{"id":7,"result":{…}}` or `{"id":7,"error":{"code":"ENOENT","message":"…"}}` | optional (fs/read data) |
| notification | `{"method":"fs/changed","params":{…}}` | optional |
| progress | a notification whose params carry `"request":7` (search and index batches) | — |
| stream data | `{"stream":3}` | the bytes |
| stream end | `{"stream":3,"eof":true}` | — |

Ids are per direction and never reused in a connection. Error codes: `ENOENT`, `EEXIST`,
`ENOTDIR`, `EISDIR`, `EACCES`, `EIO`, `CONFLICT` (write precondition failed), `CANCELLED`,
`DISCONNECTED` (client side: the connection went away), `TIMEOUT` (client side), `BADREQ`,
`UNSUPPORTED`.

**Cancellation:** `$/cancel {"id":7}` (notification). Long requests (search, index, a read of
many ranges) stop at the next check and answer `CANCELLED`. A response may still arrive for a
request cancelled too late; the client drops it.

**Backpressure:** every server→client stream starts with a window of 1 MiB. The server stops
reading the process's output when the window is spent; `stream/ack {"stream":3,"bytes":n}`
(sent by the client after the bytes were consumed — e.g. the terminal drew them) opens it again.
A terminal that is not read never makes the server buffer without bound, and the pipe never
blocks other requests. Client→server writes (`proc/write`) are small and go in order.

### Methods

| Method | Params → Result |
|---|---|
| `initialize` | `{protocol, client_version}` → `{protocol, version, os, arch, home, user, hostname, pid, exe, ipc}` (`exe`: the server's executable, also `--mcp`; `ipc`: its editor bridge endpoint) |
| `fs/stat` | `{path}` → `{exists, type: "file"\|"dir"\|"link"\|"other", size, mtime_ns, mode}` |
| `fs/list` | `{path}` → `{entries: [[name, type, size, mtime_ns], …]}` (folders first, by name) |
| `fs/read` | `{path, offset?, length?}` → `{size, mtime_ns, eof}` + body (≤ 1 MiB a call) |
| `fs/write` | `{path, token, offset, final, expect?: {size, mtime_ns}, mode?}` + body → `{size, mtime_ns}` once `final` |
| `fs/rename` | `{from, to, overwrite?}` → `{}` |
| `fs/remove` | `{path, recursive?}` → `{}` |
| `fs/mkdir` | `{path, parents?}` → `{}` |
| `fs/watch` | `{path, recursive}` → `{watch}`; then `fs/changed {watch, changes: [{path, type: "created"\|"changed"\|"deleted"\|"overflow"}]}` |
| `fs/unwatch` | `{watch}` → `{}` |
| `fs/index` | `{roots: [{path, prefix, root, root_entry, base_depth}], max}` → progress `fs/index.batch {request, entries: [[path, is_dir, depth, root]]}`, then `{count}` |
| `search/text` | `{root, query, match_case, whole_word, regex, include, exclude, max_hits, max_file_size, overrides?}` → progress `search/result {request, files: [{path, hits: [[line, column, length, preview]]}]}`, then `{files, hits, limited}` |
| `proc/exec` | `{argv, cwd, env?}` + stdin body → progress `proc/exec.out {request, fd: 1\|2}` + body (≤ 1 MiB each), then `{code}` (runs to completion) |
| `proc/spawn` | `{argv (empty: login shell), cwd, env?, pty?: {rows, cols}, stderr?}` → `{stream, pid}`; output on the stream, then `proc/exit {stream, code}`; with `stderr: true` (no pty) stderr comes apart as `proc/stderr {stream}` + body |
| `proc/write` | `{stream}` + body (notification) |
| `proc/resize` | `{stream, rows, cols}` (notification) |
| `proc/kill` | `{stream}` (notification): hang up the pty / terminate the process tree |
| `stream/ack` | `{stream, bytes}` (notification) |
| `$/cancel` | `{id}` (notification) |
| `net/connect` | `{host, port}` → `{stream}`: a TCP connection of the server's machine; what the peer sends comes on the stream (same credit window as process output), its end is the stream's eof; `ECONNREFUSED` when nothing listens |
| `net/write` | `{stream}` + body (notification): bytes to the peer |
| `net/close` | `{stream}` (notification): half close (nothing more to send); `proc/kill` closes it |
| `net/ports` | `{}` → `{ports: [{port, address, pid, process}]}`: listening TCP ports (Linux `/proc/net/tcp{,6}` + `/proc/<pid>/fd`, macOS `lsof`, Windows `netstat -ano`); `pid` 0 for another user's |
| `ipc/call` | server → client notification `{call, message}`: an IPC request of a helper on the remote (below) |
| `ipc/reply` | client → server notification `{call, response}`: its answer |
| `shutdown` | `{}` → `{}`, then the server exits |

`fs/write` is atomic: chunks go to `<path>.ced-<token>.tmp` beside the file; the `final` chunk
fsyncs, keeps the old file's permissions and renames over it. `expect` makes it a conditional
write: the server compares the file's current size and mtime first and answers `CONFLICT` when
another program changed it (the editor then asks: overwrite, reload or cancel).

`fs/watch` uses the native watcher on the server (inotify, recursive by adding a watch per folder,
on Linux; FSEvents on macOS; ReadDirectoryChangesW on Windows), coalesces changes for 100 ms and
pushes them. The editor never polls: an idle remote workspace costs no traffic but SSH's
keep-alive.

`fs/watch` of a repository's `.git` (the path ends in `/.git` or is inside it) is not filtered by
the skipped folders: git's own changes (index, HEAD, refs, MERGE_HEAD) are pushed like the others.

`search/text` walks the root on the server (the same skipped folders as the local index: `.git`,
`node_modules`, `build`…), with the same matcher as the local search (src/features/text_search),
skipping binary and too-big files; `overrides` gives the text of open modified documents.

## Processes on a remote (phase 2)

The modules that run tools (git, glab / gh, claude, ACP agents) did not change their calls: they
keep calling `Process::run` / `Process::spawn` and `files::read` / `write` / `names` with the
workspace's paths. `remote::install_routing()` (src/remote/routing, installed by RemoteUi on the
UI thread) sends those whose cwd / path is a `ssh://` / `wsl://` URI to the target's Host:

- `Process::run` → `Host::exec`, waited for (worker threads only); `Process::spawn` → `Host::spawn`
  (stdout on the stream and acknowledged as it is read, stderr apart when asked).
- `files::read / write / names` → `Host::read / write / list` (worker threads only).
- argv elements that are URIs of the same target become its paths; a program named without a
  folder (except git) runs as `sh -lc 'exec "$0" "$@"' prog args…`, so the remote login shell's
  PATH (~/.profile: claude in ~/.local/bin, brew's glab…) finds it; its 127 is "not started", as a
  missing program is locally.
- what `git rev-parse` and `git worktree list --porcelain` print as absolute paths comes back as
  URIs, so `rev-parse --show-toplevel` gives the editor's path of the repository.
- `CUSTOM_EDITOR_IPC` / `CUSTOM_EDITOR_EVENTS` of the editor are dropped from a remote process's
  environment (they are this computer's): the server gives its own bridge.
- The UI thread never waits: a blocking call made on it fails at once (`CUSTOM_EDITOR_REMOTE_TRACE=1`
  prints them).
- `files::generic()` writes a URI one way (`ssh://`), `files::same_path` compares remote paths by
  that spelling, `files::remote_base / remote_canonical` take them apart without the remote module.

## Editor bridge (phase 2)

Claude Code on the remote starts the editor's MCP server there: `<server exe> --mcp` (the slim
server has the mode too), given to each session by `--mcp-config` (or by the remote plugin's
`.mcp.json`, below). That MCP server speaks the local IPC protocol (src/core/ipc) to
`CUSTOM_EDITOR_IPC`, which the remote server sets for everything it starts to its own endpoint
(`<config>/ipc/<pid>.sock` there). The server forwards each request as `ipc/call`; RemoteHost
hands it to the handler EditorBridge registers (`remote::set_ipc_handler`), which maps the paths
of the call (`cwd`, `path`, `place`, `files[].path`, `~/`) to the target's URIs and runs the tool
on the UI thread; the answer goes back as `ipc/reply`. Only the MCP tools are allowed from a
remote (not the local daemon's inbox / routine methods). `CUSTOM_EDITOR_SESSION` (the session's key)
travels in the spawned process's environment, so `ask_user`, `request_approval`, `mark_for_review`…
land on the right chat.

## Connection states

```
Disconnected ─connect→ Connecting ─(need install)→ Installing ─→ Connected
                             │                                     │ transport exits
                             └─fails→ Error                        ▼
                                        ▲ gives up        Reconnecting (1 s, 2 s, 4 s … 30 s; 8 tries)
                                        └──────────────────────────┘ ─ok→ Connected
```

- Requests in flight when the transport dies fail at once with `DISCONNECTED` (a save says so;
  nothing hangs). Watches are registered again after a reconnect; terminals end with
  "[connection lost]".
- The UI thread never waits on the network: every Host call takes a callback that runs on a
  worker thread (callers `post_ui`). Blocking `call()` variants exist for worker threads only.
- The header's target selector shows the state (a dot: green connected, amber connecting /
  reconnecting, red error) and its tooltip the details; the status bar names the target.

## Host interface (src/remote/host.hpp)

```cpp
class Host {
  stat / list / read / write (atomic, conditional) / rename / remove / mkdir
  watch(path, recursive, on_changes) -> id, unwatch(id)
  index(roots, max, on_batch, on_done) -> Op      (Op::cancel())
  search(query, on_batch, on_done) -> Op
  exec(argv, cwd, env, stdin, on_done)             (run to completion)
  spawn(argv, cwd, env, pty?, stderr_apart?, on_output, on_stderr, on_exit) -> ProcessHandle (write, resize, kill, consumed)
  server_executable()                              (the remote server's exe: its --mcp)
};
```

- `LocalHost` runs the same operations in the editor's process (src/remote/fs_ops,
  tree_watcher, src/features/text_search, Process, Pty): the code the server runs.
- `RemoteHost` turns each call into requests on its `Connection`.
- `remote::host_for(path)` gives the Host of a path: a `ssh://` / `wsl://` URI → that target's
  RemoteHost (null when not connected), anything else → the LocalHost.

The editor modules that work on a remote workspace in phase 1 use it: Workspace (index),
Explorer (new / rename / delete), DocumentManager (open, save, reload, conflicts), Search in
Files, the file watcher, the terminal (`RemotePty` adapts a spawned pty process to
`terminal/pty.hpp`).

## UI

- **Target selector** in the header, left of the breadcrumb: `Local ▾` / `SSH: acme-dev ▾` /
  `WSL: Ubuntu ▾` with the state dot. Its menu: Local, recent hosts, `~/.ssh/config` hosts,
  WSL distributions (Windows), Connect to Host…, Open Remote Folder…, Disconnect.
- **Connect to Host…** (palette and menu): a sheet with a field (`user@host[:port]` or an alias)
  and the known hosts below it, filtered as you type.
- **Open Remote Folder…**: a sheet that browses the remote file system over the protocol
  (`fs/list`), starting at the remote home; Enter goes in, Backspace on an empty filter goes up,
  "Open" opens the folder as the workspace.
- Recent hosts and folders: `<config>/remote-hosts.json`
  (`{"hosts":[{"target":"ssh://alice@example.com","last":1733000000,"folders":["/home/alice/acme"]}]}`).

## Phase plan

1. **Phase 1** — protocol, server, Host, connection management, explorer / editor / search /
   watch / terminal remote; everything else disabled on a remote workspace.
2. **Phase 2** — git (Git Studio, gutter, blame), Claude sessions and glab / gh on the remote.
3. **Phase 3** — LSP, Run targets, debugger, Docker on the remote; port forwarding.
4. **Phase 4** — WSL polish, Dev Containers, packaging the server binaries in CI for every
   platform, a server that outlives its transport (terminals resumed after a reconnect),
   multiple targets in separate windows, polish.

## Phase 1 status

### Done

- **Protocol and server.** `src/remote/protocol` (frames), `channel` (client: ids, progress,
  streams, cancel), `server` (`custom_editor --remote-server`, also the slim
  `custom_editor_server` target, ~0.7 MB, no Raven), `fs_ops`, `tree_watcher` (inotify / FSEvents /
  ReadDirectoryChangesW), the index scan and text search of the editor run on the server.
- **Connection.** `src/remote/connection`: ssh -T (BatchMode, keep-alives, optional ControlMaster
  with `[remote] control_master = true`), `wsl.exe -d <distro> -e sh -c`, or
  `CUSTOM_EDITOR_REMOTE_TRANSPORT`; bootstrap installing the binary over the same stdin
  (`~/.custom-editor-server/<version>/custom_editor`), handshake, forced reinstall on a version
  mismatch (and *Remote: Reinstall the Server* for development builds that keep a version name),
  reconnect with backoff (1 s … 30 s, 8 tries), clear errors (auth, host key, DNS, no binary with
  the paths looked in, timeouts).
- **Host interface.** `src/remote/host.hpp` with `LocalHost` and `RemoteHost`; `remote::host_for(path)`;
  `RemotePty` (`src/remote/remote_pty`) for terminals.
- **UI.** Target selector in the header with its state dot and menu, *Connect to Host…* (palette
  and menu), *Open Remote Folder…* (browses over `fs/list`), *Disconnect*, *Reconnect*, *Connection
  Details*; state in the status bar and toasts; recents in `<config>/remote-hosts.json`;
  `custom_editor ssh://host/path` opens a remote folder; a remote workspace in the session
  reconnects on restore.
- **Remote workspace.** Explorer (index streamed by the server, cached locally like a local one),
  quick switcher, open / edit / save (atomic, conditional: a file changed on the remote asks
  overwrite / reload / cancel; a tab closed during a failed save leaves a copy in
  `<config>/remote-unsaved/`), new / rename / delete, Search in Files and Replace in Files on the
  server, pushed changes (reload of unmodified tabs, warning for edited ones, tree refresh), the
  integrated terminal on a remote pty with flow control.
- **Graceful degradation.** On a remote workspace the commands of git, merge, Claude / AI / Kiro /
  team / hub / routines / sessions, LSP, debug, run, containers, CI and builds are gated
  (`RemoteUi::blocked`): the palette shows "Available in a later phase (runs locally)", running one
  says so in a toast, the window's buttons for them are disabled with that tooltip. Safety nets:
  `Process::run / spawn / spawn_tree / spawn_detached` and `Pty::spawn` refuse a `ssh://` /
  `wsl://` cwd, `files::read / write` refuse those paths, Git, LSP and Run skip remote roots.
- **Tests.** `tests/unit_remote.cpp` (ctest `unit_remote`): framing (byte-by-byte, 8 MiB body cut
  at random, corrupt input), channel against the server in one process (out-of-order answers,
  cancellation, close), URIs / path mapping / WorkspaceRoots with a remote root, ssh config and
  `wsl -l` parsing, recents, fs ops (conflict, chunks, permissions, links), the tree watcher, the
  same Host scenario on LocalHost and RemoteHost, and the full path over a local `env HOME=… sh -c`
  transport: install, no reinstall the second time, interleaved process streams, backpressure
  (4 MB held at the 1 MiB window until acknowledged), kill, reconnect (watch re-subscribed,
  processes ended), version mismatch → reinstall → error, missing binary, broken / silent transport.
- **UI runs** with `EDITOR_RUN` (`remote:connect:<host>`, `remote:open:<uri>`, `remote:picker:<path>`,
  `remote:sheet:<text>`, `remote:menu`, `remote:drop`, `remote:state`, `pause:<ms>`) and
  `CUSTOM_EDITOR_REMOTE_TRANSPORT="env HOME=/tmp/rmt/remote-home sh -c"`; screenshots in
  `docs/images/remote-*-{light,dark}.png`.

### How to try it without a remote

```sh
mkdir -p /tmp/rmt/home /tmp/rmt/remote-home/acme
env -u CUSTOM_EDITOR_IPC -u CUSTOM_EDITOR_SESSION HOME=/tmp/rmt/home XDG_CONFIG_HOME=/tmp/rmt/home/.config \
  CUSTOM_EDITOR_REMOTE_TRANSPORT="env HOME=/tmp/rmt/remote-home sh -c" \
  build/custom_editor ssh://acme-dev/tmp/rmt/remote-home/acme
```

### Limitations

- Not run against a real SSH server, WSL or a Linux remote yet: the Linux code paths (inotify,
  forkpty linking of the slim server) and Windows ones (wsl.exe, ssh.exe through CreateProcess,
  ReadDirectoryChangesW) compile but were exercised only on macOS (the MinGW build compiles).
- One folder per remote workspace (no multi-root, no `.ced-workspace` with remote folders).
- Remote images / PDFs do not open (text files only); Save As of a remote file goes to a local file.
- `fs/watch` skips the index's skipped folders (`.git`, `node_modules`…): git's own changes are
  phase 2's.
- Terminals end on a reconnect ("[connection lost]"); they are not resumed.
- Packaging builds `dist/remote/<os>-<arch>/custom_editor` for the machine it runs on only; the
  release CI must run `scripts/package_remote_server.sh` per platform.
- The server version is `git describe` at configure time: two development builds with the same
  name do not reinstall by themselves (*Remote: Reinstall the Server*).

### What phase 2 must know

- **Run things on the remote with the Host, never with `Process`**:
  `remote::host_for(path)` → `{host, remote_path}`; `host->exec(argv, cwd, env, stdin, done)` for
  run-to-completion commands (`git status --porcelain=v2 -z`, `git diff`, `glab mr list -F json`,
  `gh pr view --json …`), `host->spawn(spec, callbacks)` for long ones (Claude Code's
  `claude -p --input-format stream-json …` stream: write() is its stdin, on_output its stdout,
  `consumed()` acknowledges what was read). Callbacks run off the UI thread: `post_ui`.
- `host->read / write / stat / list / watch` for files (`write` takes the last `FileStat` read to
  detect conflicts). A git module can watch `<root>/.git` with its own `watch()` (the workspace
  watch skips it).
- Enable a module on remote workspaces by taking its prefix out of `kGatedPrefixes` in
  `src/remote/remote_ui.cpp` once its code paths use the Host; keep `is_remote_cwd()` guards.
- Claude sessions on a remote: the `claude` CLI must exist on the remote (`host->exec({"sh","-lc",
  "command -v claude"})`); its MCP server (`custom_editor --mcp`, the full editor binary; the slim server does
  not have it yet) needs the editor bridge forwarded over the connection (a new protocol stream).
- Paths in the UI stay `ssh://host/abs/path`; `remote::split / join / canonical` convert, and
  `WorkspaceRoots` keeps remote roots in that spelling.

## Phase 2 status

### Done

- **Protocol 2.** `proc/exec` output streamed in 1 MiB progress frames (a 3 MiB `git show` is
  tested), `proc/stderr` (stdout stays the protocol of stream-json / ACP), the editor bridge
  (`ipc/call` / `ipc/reply`), `exe` / `ipc` in `initialize`, `.git` watched unfiltered.
- **Routing** (src/remote/routing): `Process::run / spawn` and `files::read / write / names` with a
  remote path run on the target (above). Every module that runs tools works on a remote folder
  without its own remote code path.
- **Git.** Status / badges / branch, Git Studio (changes, stage / unstage / discard, commit with
  amend / sign-off, push / pull / fetch, branches, stashes, tags, history graph), diffs, the
  change gutter, blame, merge / rebase / cherry-pick state (its files read through the Host), the
  3-way resolver (its save written by the server), worktrees; the git folder is watched by the
  server (`fs/watch` of `.git`: no polling).
- **Claude Code on the remote.** `claude -p --input-format stream-json …` runs there through the
  login shell, cwd the remote folder, stderr apart; the editor's MCP tools come back over the
  connection (mark_for_review, open_file, ask_user, request_approval, pipeline_status…), with the
  session's key; AI CHANGES read the transcripts of the remote's `~/.claude/projects` (files and
  baselines read there, diffs made locally); GIT CHANGES / PLACES of the changes drawer run git
  there; the team file goes inline (`--agents <json>`); permissions, approval rules, inbox, stall
  detection work as they do locally (the same events). Images pasted or dropped travel inline in
  the stream (base64, as locally); other local files dropped on a remote session are uploaded to
  `/tmp/custom-editor-uploads/<session>/` there and mentioned by that path.
- **ACP engines** (Kiro…) spawn on the remote the same way; their MCP server is the remote server's
  `--mcp`; `fs/read_text_file` from the client is off there (the agent reads its files itself).
- **The plugin on the remote.** `claude plugin marketplace add / install / update` run by the
  remote's own claude into the remote's `~/.claude` (the local one is never touched), from
  `<remote home>/.custom-editor-server/claude-plugin` written through the server: hooks (logging to
  `.custom-editor-server/claude-events.jsonl` there), teammates, skills, `.mcp.json` with the
  server's `--mcp` (sessions then get no `--mcp-config`). Offered once per host on its first
  connection (only where `claude` runs), updated quietly once per plugin version / team change, as
  locally; *Claude: Install Integration on the Remote Host* in the palette. State per host:
  `<config>/remote/claude-integration/<host>.json`.
- **glab / gh.** Pipelines & MRs, a job's log, CI watches, the New MR sheet (its body file written
  on the remote, `git push` there) use the remote's git / glab / gh and its auth; self-hosted
  hosts are read from the remote's glab / gh configs. The AI draft of an MR stays a local
  `claude -p` (no tools, no files).
- **Sessions.** A host badge in AI SESSIONS, the session header and the session switcher (which
  lists the editor's remote sessions with their host); opening one whose host is not connected
  connects (reconnects) and opens its folder first.
- **Gates.** Only `lsp.`, `debug.`, `run.`, `containers.`, `builds.`, `routines.`, `session.`, `hub.`
  and multi-root stay "Available in a later phase" on a remote workspace.
- **Tests.** `unit_remote_tools` (ctest): the routing's argv / output mapping, git init / commit /
  status / rev-parse / a 3 MiB output over the local transport, the server's push watch of `.git`,
  a missing program, the UI thread refused, glab on the remote's PATH, a Claude Code session in
  stream-json (fake `claude`, tests/fakes/fake_claude.py) whose MCP call `mark_for_review` reaches
  the editor's handler with the session's key, AI CHANGES from its remote transcript (paths as
  URIs, baseline), `claude plugin` on the remote. Screenshots: `docs/images/remote-git-*.png`,
  `remote-claude-*.png`, `remote-pipelines-*.png`.

### How to try it without a remote

As in phase 1, plus fakes on the "remote" login shell's PATH (never the real Claude / GitLab):

```sh
mkdir -p /tmp/rmt2/remote-home /tmp/rmt2/remote-bin
cp tests/fakes/fake_claude.py /tmp/rmt2/remote-bin/claude; cp tests/fakes/fake_glab.py /tmp/rmt2/remote-bin/glab
chmod +x /tmp/rmt2/remote-bin/*; echo 'export PATH=/tmp/rmt2/remote-bin:$PATH' > /tmp/rmt2/remote-home/.profile
# a repository in /tmp/rmt2/remote-home/acme (origin git@gitlab.example.com:acme/acme.git) and
# remote-home/.config/glab-cli/config.yml naming gitlab.example.com, then:
env -u CUSTOM_EDITOR_IPC -u CUSTOM_EDITOR_SESSION HOME=/tmp/rmt2/home XDG_CONFIG_HOME=/tmp/rmt2/home/.config \
  CUSTOM_EDITOR_REMOTE_TRANSPORT="env HOME=/tmp/rmt2/remote-home sh -c" \
  build/custom_editor ssh://acme-dev/private/tmp/rmt2/remote-home/acme
```

(`/private/tmp` on macOS: the fake reports its folder as the system resolves it, as Claude Code does.)

### Limitations

- Exercised only against the local transport on macOS (no real SSH host, no Linux remote, no WSL);
  the MinGW build compiles.
- The remote plugin's hooks log on the remote: the editor's "Claude" panel shows the sessions it
  runs (it writes their events itself) but not a Claude started by hand in a remote terminal.
- A remote session's teammate notes are this computer's files (the team JSON goes inline, the
  notes it names are not uploaded); Kiro's per-teammate agents are not published on the remote.
- Git calls that the UI made synchronously on local paths were moved off the UI thread where
  needed; any left (none seen with `CUSTOM_EDITOR_REMOTE_TRACE=1` in Git Studio, the changes
  drawer, a session, Pipelines) fail instead of blocking.
- One remote target per window: resuming a session of another host switches the window to it.
- The session switcher lists the editor's own remote sessions, not every transcript of the remote's
  `~/.claude/projects` (a scan of each host's history is a later step).
- `rev-parse` / `worktree list` are the only git outputs mapped to URIs; other absolute paths git
  prints stay host paths (shown, not opened).

### Notes for phase 3

- **LSP**: language servers need `Process::spawn` with stderr apart (already in the routing) and
  their `file://` URIs mapped both ways (host path ↔ `ssh://` URI) in lsp_client; the server's
  `proc/spawn` with `stderr: true` uses `Process::spawn` (no process group: add `spawn_tree` with
  stderr for servers that start children).
- **Run / Builds / debugger**: run targets read `.custom_editor/launch.toml` and `editor.toml` on
  the UI thread today (refused on a remote): read them on a worker / through the Host; ports and
  URLs they print need forwarding.
- **Docker**: `docker` through the routing works like glab (login shell PATH); the containers
  center's socket access and `docker exec` terminals go through `Host::spawn` with a pty.
- **Port forwarding**: a `net/connect {host, port}` stream on the server (both directions, with the
  same credit window as process output) plus a local listener per forwarded port; the editor
  bridge's `ipc/call` shows the pattern for requests that start on the remote.
- `kGatedPrefixes` in src/remote/remote_ui.cpp lists what is still gated.

## Phase 3 status

### Done

- **Merge of main** (keyboard shortcuts, auto-resume, the libgit2 status engine, the session index,
  virtualized chat, Ctrl+click peek, Mod+W), made remote-aware: the status engine never opens a
  `ssh://` / `wsl://` path (discovery skips remote roots, libgit2 refuses them; the focused
  repository's status is `git status` run there through the routing); the session index lists a
  host's `~/.claude/projects` through its Host and reads each transcript's head / tail with one
  ranged `fs/read` (`Host::read_range`, `files::remote_entries / remote_read_range`), in an index
  file of that host's own; auto-resume after a usage limit connects to the host again first when
  the connection went away while it waited.
- **LSP on the remote** (src/lsp): the server of a remote file is spawned on its host (routing,
  stderr apart, the login shell's PATH); which of the known servers the host has is asked once per
  connection (one `command -v` exec); a missing one says how to install it there. URIs are mapped
  at the client's wire as text, both ways: the editor's `file://ssh://host/p` ↔ the host's
  `file:///p` (also `file:/p` of Java servers and escaped slashes), `rootPath` is the host path. So
  diagnostics, completion, hover, definition / references peek, Ctrl+click, rename, formatting,
  code actions and workspace edits work unchanged; unopened remote files are never read from the
  UI thread (diagnostic columns as given, workspace edits written on a worker). Servers start again
  after a reconnect.
- **Run / Builds / Containers / Debug.** Run finds a remote folder's targets there (Compose with the
  remote's docker, Go, Maven / Gradle, `[[run]]` of the project's editor.toml) and runs them there
  (programs' trees end on Stop / with the editor; compose up / ps / logs / events on the host); log
  paths open the host's files. Containers follows the workspace's target (the remote's docker CLI,
  `docker events` there, "Shell" a pty on the host). Builds reads a remote session's background
  output / subagent transcripts with ranged reads. The debugger reads launch configs there, runs the
  adapter on the host (stdio; lldb-dap of the login shell by default) or attaches to a port of the
  host over the connection (`dlv dap --listen=127.0.0.1:2345`, `debugpy --listen`: `port = N`), DAP
  paths mapped both ways.
- **Port forwarding** (src/remote/net, port_forward, ports_ui): `PortForwarder` listens on
  127.0.0.1:<local> (the remote's number when it is free here) and carries each accepted connection
  on a `net/connect` stream (a writer thread per connection, acknowledged once written: a slow
  local client never stalls the transport). The **Ports** sheet (*Remote: Ports*, the target
  menu): forwarded and found ports, Forward / Stop / Remove, Open in Browser, Copy Local URL, a port
  typed by hand (`8080`, `8080:18080`), Auto-forward. Ports are found by `net/ports` only while the
  remote workspace runs something (Run targets, remote terminals), 1.5 s backing off to 30 s, and
  from a Run target's output ("listening on :8080", `http://localhost:5173`, "Serving HTTP on … port
  8000"); new ones are auto-forwarded with a toast. Forwards and the switch are kept per host in
  `<config>/remote/ports/<host>.json` and forwarded again on the next connection. What listened
  before the work started is counted, not listed.
- **Server hygiene.** SIGTERM / SIGHUP (the transport hung up) end the protocol loop instead of the
  process, so the server stops every process tree, pty and TCP stream it started (they used to
  survive it).
- **Gates.** Only `routines.`, `session.`, `hub.` and multi-root stay gated on a remote workspace.
- **Tests.** `unit_remote_dev` (ctest): `/proc/net/tcp{,6}`, `lsof`, `netstat` parsing, ports in
  program output, LSP and DAP mapping, a fake language server (tests/fakes/fake_lsp.py) on the
  remote's PATH spoken to through the routing (diagnostic, definition, rename on editor URIs; the
  server saw only host URIs), `python3 -m http.server` on the remote found by `net/ports` and fetched
  through a forwarded port (four connections at once, a 3 MiB body over the credit window), the
  forwarding's lifecycle (connections closed and counted, the port freed on remove, a refused
  remote port, a taken local port), `LocalHost::connect_tcp`. `unit_core`: URI mapping;
  `unit_remote_tools`: the session index of a remote's transcripts. Screenshots (fake gopls and
  docker on the "remote"): `docs/images/remote-lsp-*.png` (references peek, diagnostics),
  `remote-run-*.png`, `remote-ports-*.png`, `remote-containers-*.png`.

### How to try it without a remote

As in phase 2, with `tests/fakes/fake_lsp.py` as `gopls` and `tests/fakes/fake_docker.py` as
`docker` in the remote's bin folder, and a `[[run]]` in the project's editor.toml:

```toml
[[run]]
name = "web"
command = "python3 -u -m http.server 8765 --bind 127.0.0.1"
cwd = "site"
```

*Run → web*, then *Remote: Ports*: the port is forwarded (`curl http://127.0.0.1:<local>/`). With
the local transport the "remote" is this machine, so the local port differs from 8765 (it is taken
here by the server itself).

### Limitations

- Exercised only against the local transport on macOS (no real SSH host, no Linux remote; the Linux
  `/proc` scan is unit-tested on fixtures); the MinGW build compiles.
- **Terminals do not survive a reconnect.** The server is the child of the ssh session: when the
  transport dies, so does the server (and now, cleanly, what it started). Keeping ptys alive needs
  a server that outlives its transport (a per-user daemon on the host with a local socket that
  each new transport attaches to, ptys kept N minutes with their scrollback). That is phase 4.
- LSP: the editor's `[[lsp.servers]]` commands are looked for on the remote as written; per-host
  server settings and the typescript-language-server "global TypeScript" lookup are local only.
- Debugger: no `runInTerminal`; a TCP attach always targets 127.0.0.1 of the host.
- Ports: TCP only; `net/ports` sees the user's own processes (and, on macOS, only what `lsof`
  shows without root); a forwarded port is bound to 127.0.0.1 here (not shared on the LAN).

### Notes for phase 4

- **Dev Containers**: a target `docker exec -i <container> sh -c '<bootstrap>'` (or `docker` on a
  remote host, chained); `devcontainer.json` read for the image / features / forwardPorts (feed
  `forwardPorts` to RemotePorts::forward on connect); the slim server binary for linux-<arch>
  installed through the same stdin.
- **A server that outlives its transport** (terminal resume, routines / the daemon on the host):
  `--remote-server --daemon` listening on `~/.custom-editor-server/<ver>/sock`, the bootstrap
  connecting to it (`socat`-free: the server binary itself as the stdio↔socket relay), stream ids
  and credit windows kept across attaches, `proc/attach {stream, since}` replaying a scrollback
  ring. Routines and the background service could then run there.
- **Multiple targets in separate windows**: `remote::host_for` already keys by target; RemoteUi is
  per window but the routing / registry are process-wide; a window per target needs the gate and
  `install_routing` per window and the session file to record each window's target.
- **Polish**: recent hosts at the top of the palette, a latency indicator (time `initialize` /
  a periodic `$/ping` while connected; amber above 300 ms), a warning when the installed server's
  version is older than the editor's (instead of a silent reinstall), the Ports count in the
  status bar, `wsl.exe` paths tested on Windows.
