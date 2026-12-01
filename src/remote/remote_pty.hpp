// A pseudo-terminal on a Host (terminal/pty.hpp's interface over Host::spawn with a pty): the
// integrated terminal runs a remote shell through the server's proc/spawn, unchanged otherwise.
#pragma once

#include "remote/host.hpp"
#include "terminal/pty.hpp"

#include <memory>
#include <string>

namespace ed::remote {

// starts `spec` (pty set) on `host`; the shell answers asynchronously, what is typed before is queued
std::unique_ptr<Pty> spawn_pty(const std::shared_ptr<Host>& host, SpawnSpec spec);
// a terminal the host kept (a persistent server's session), its scrollback replayed first
std::unique_ptr<Pty> attach_pty(const std::shared_ptr<Host>& host, const std::string& session, int rows, int cols);

} // namespace ed::remote
