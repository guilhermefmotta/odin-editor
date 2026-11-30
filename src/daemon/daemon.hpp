// The background service: `custom_editor --daemon` runs the routines (routines/) with no window,
// so they go on while the editor is closed. The editor starts it detached (Process::spawn_detached)
// when a routine is on and [routines] background is true; "Start at Login" also starts it with the
// session (a LaunchAgent / logon task / systemd unit: daemon/autostart). With no routine on for
// a grace period (10 min; CUSTOM_EDITOR_DAEMON_IDLE_GRACE) it stops by itself, unless it starts
// at login.
//
// One per user (<config>/daemon/daemon.lock); it writes daemon.json with its IPC endpoint. While
// it runs it owns the routines: the editor, open or not, never runs one itself. The editor tells
// it what only the editor sees (a watched pipeline that ended, a build that failed, a file saved),
// asks it to run one now, to read the routines again after an edit, to pause; it tells the editor
// when it starts and stops (the editor takes the routines back) and when a routine's state changed.
//
// Its own triggers: the schedules (a missed one today runs once when the computer wakes), merge
// request comments / review requests (polled while such a routine is on), `docker events` (while
// a container routine is on), the newest pipeline of the repositories a pipeline routine follows
// (polled only while no editor runs: the editor watches the pipelines it pushed).
//
// A run is a headless Claude session (claude -p, stream-json) as the routine's teammate, never
// with bypass: a permission prompt is answered by the approval rules; a draft never edits; a
// question is declined (nobody is there); anything else becomes an approval card in the inbox and
// waits (an hour) for the user. The result, a draft or a failure goes to the inbox (through the
// editor when it runs: one writer of inbox.json) with a desktop notification whose click opens
// the editor on it. Limits: the routine's own (an hour's runs, a cooldown, a dedupe key), one run
// per routine and two in all, a daily cap for everything (<config>/daemon/settings.json). The
// computer is kept awake only while a run works. Idle it waits on a condition variable (a
// heartbeat a minute): no CPU.
#pragma once

#include <string>

namespace ed::daemon {

// `--daemon`: runs until stopped (`--daemon-stop`, the editor, a signal)
int run();
// `--daemon-status`: what runs, the routines, the autostart (printed)
int print_status();
// `--daemon-stop`
int stop();
// `--daemon-install` / `--daemon-uninstall`: the autostart
int install();
int uninstall();

} // namespace ed::daemon
