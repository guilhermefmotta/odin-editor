// `custom_editor --remote-server`: the program that runs next to the files of a remote target
// (docs/remote.md). It reads frames on stdin, answers on stdout, and does the work with the
// editor's own pure code: fs_ops, the tree watcher, the index scan, text search, Process and Pty.
// No Raven, no window, no GPU.
#pragma once

#include <functional>
#include <string_view>

namespace ed::remote {

// stdin / stdout; returns the exit code when stdin closes or after "shutdown"
int run_server();

// The same over any byte streams (the unit tests run it on pipes in one process): `read` fills
// a buffer and returns its count (0: the end), `write` sends bytes (false: the other side is gone).
// `bridge`: listen for the editor bridge's IPC requests (the real server; not the in-process tests)
int serve(const std::function<long(char* buffer, size_t size)>& read, const std::function<bool(std::string_view bytes)>& write, bool bridge = false);

} // namespace ed::remote
