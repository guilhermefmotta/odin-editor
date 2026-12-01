// The routines' background service on a host (docs/remote.md, "Routines on the host"): the server's
// daemon/* methods, so the editor can start the host's own `custom_editor --daemon` (the slim server
// has it) and drive it over the connection; the routines then go on with the laptop off. What it
// produces reaches the editor through the server's bridge while one is connected (the server writes
// the host's <config>/ipc/current.json), else it waits in the host's inbox.json until the editor
// connects again and takes it (daemon/inbox.take). The host never shows desktop notifications
// (CUSTOM_EDITOR_NO_NOTIFY): the editor does, for what comes back. The service's own rules hold
// there as here: never bypass permissions, a prompt it cannot decide is an approval card, the
// routines' limits and the daily cap.
//
//   daemon/status {}                -> {running, state?}
//   daemon/start {}                 -> {running, state?}   (started detached, outlives the connection)
//   daemon/stop {}                  -> {}
//   daemon/call {method, params}    -> the service's answer (state, signal, run_now, reload, pause,
//                                      resume, answer only)
//   daemon/projects {roots}         -> {}                  (the folders whose routines it runs)
//   daemon/inbox.take {}            -> {items: [...]}      (what it kept while no editor was connected)
#pragma once

namespace ed::remote {

// registers the daemon/* methods with the server of this process (the slim server and the editor's
// --remote-server); the in-process test servers have none (UNSUPPORTED)
void install_host_routines();

} // namespace ed::remote
