// A pseudo-terminal on a Host (terminal/pty.hpp's interface over Host::spawn with a pty): the
// integrated terminal runs a remote shell through the server's proc/spawn, unchanged otherwise.
#pragma once

#include "remote/host.hpp"
#include "terminal/pty.hpp"

#include <memory>

namespace ed::remote {

// starts `spec` (pty set) on `host`; the shell answers asynchronously, what is typed before is queued
std::unique_ptr<Pty> spawn_pty(const std::shared_ptr<Host>& host, SpawnSpec spec);

} // namespace ed::remote
