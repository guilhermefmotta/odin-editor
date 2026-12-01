// `custom_editor --remote-server`: the program that runs next to the files of a remote target
// (docs/remote.md). It reads frames on stdin, answers on stdout, and does the work with the
// editor's own pure code: fs_ops, the tree watcher, the index scan, text search, Process and Pty.
// No Raven, no window, no GPU.
#pragma once

#include "remote/protocol.hpp"

#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace ed::remote {

// stdin / stdout; returns the exit code when stdin closes or after "shutdown"
int run_server();
// `--remote-server --persist=N`: a relay of stdin / stdout to the user's persistent server (started
// detached when none runs), whose terminals outlive the transport N minutes (docs/remote.md,
// "Persistent terminals"); the plain server when it cannot start one (and on Windows)
int run_persistent(int keep_minutes);
// `--remote-server --mux=<socket> --persist=N`: the persistent server itself
int run_mux(const std::string& socket_path, int keep_minutes);
// the daemon/* methods (remote/host_routines): set by the programs that have the routines service
using DaemonHandler = std::optional<Json> (*)(const std::string& method, const Json& params, Error& error);
void set_daemon_handler(DaemonHandler handler);

// the command line of a server process: --remote-server [--persist=N] [--mux=<socket>]
int run_server_args(int argc, char** argv);

// The same over any byte streams (the unit tests run it on pipes in one process): `read` fills
// a buffer and returns its count (0: the end), `write` sends bytes (false: the other side is gone).
// `bridge`: listen for the editor bridge's IPC requests (the real server; not the in-process tests)
int serve(const std::function<long(char* buffer, size_t size)>& read, const std::function<bool(std::string_view bytes)>& write, bool bridge = false);

} // namespace ed::remote
