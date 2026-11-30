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

## Wire protocol (version 1)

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
| `initialize` | `{protocol, client_version}` → `{protocol, version, os, arch, home, user, hostname, pid}` |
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
| `proc/exec` | `{argv, cwd, env?}` + stdin body → `{code, out, err}` (runs to completion) |
| `proc/spawn` | `{argv (empty: login shell), cwd, env?, pty?: {rows, cols}}` → `{stream, pid}`; output on the stream, then `proc/exit {stream, code}` |
| `proc/write` | `{stream}` + body (notification) |
| `proc/resize` | `{stream, rows, cols}` (notification) |
| `proc/kill` | `{stream}` (notification): hang up the pty / terminate the process tree |
| `stream/ack` | `{stream, bytes}` (notification) |
| `$/cancel` | `{id}` (notification) |
| `shutdown` | `{}` → `{}`, then the server exits |

`fs/write` is atomic: chunks go to `<path>.ced-<token>.tmp` beside the file; the `final` chunk
fsyncs, keeps the old file's permissions and renames over it. `expect` makes it a conditional
write: the server compares the file's current size and mtime first and answers `CONFLICT` when
another program changed it (the editor then asks: overwrite, reload or cancel).

`fs/watch` uses the native watcher on the server (inotify, recursive by adding a watch per folder,
on Linux; FSEvents on macOS; ReadDirectoryChangesW on Windows), coalesces changes for 100 ms and
pushes them. The editor never polls: an idle remote workspace costs no traffic but SSH's
keep-alive.

`search/text` walks the root on the server (the same skipped folders as the local index: `.git`,
`node_modules`, `build`…), with the same matcher as the local search (src/remote/text_search),
skipping binary and too-big files; `overrides` gives the text of open modified documents.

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
  spawn(argv, cwd, env, pty?, on_output, on_exit) -> ProcessHandle (write, resize, kill)
};
```

- `LocalHost` runs the same operations in the editor's process (src/remote/fs_ops,
  tree_watcher, text_search, Process, Pty): the code the server runs.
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
   platform, reconnect resuming terminals.

## Phase 1 status

(see the end of this file; updated when phase 1 lands)
