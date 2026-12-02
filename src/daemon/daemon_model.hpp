// The background service's logic without processes or sockets (tests use it as it is):
// how a permission prompt of a routine is answered when nobody is at the editor, the daily cap,
// when a polled pipeline is news, the notification command with a click that opens the editor.
#pragma once

#include "ci/ci_model.hpp"
#include "claude/approval_rules.hpp"
#include "core/json.hpp"

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace ed::daemon {

namespace fs = std::filesystem;

// <config>/daemon/: the service's files
fs::path dir();
fs::path info_file();     // daemon.json: {pid, endpoint, started, exe} while it runs
fs::path settings_file(); // settings.json: {daily_cap, paused}
fs::path lock_file();     // daemon.lock: one service per user
fs::path projects_file(); // projects.json: the editor's project roots (their .claude/editor-routines.toml)
fs::path repos_file();    // repos.json: repositories whose pipelines a routine follows
fs::path log_file();      // <config>/logs/daemon.log

struct Settings {
	int daily_cap = 30;   // routine runs in 24 hours, all routines together (0: no cap)
	bool paused = false;  // nothing starts (the triggers are still read)
};
Settings load_settings();
bool save_settings(const Settings& s);

// ---- a permission prompt when nobody is at the editor ----
struct HeadlessAsk {
	std::string tool;
	Json input;
	fs::path cwd;
	std::string teammate;
	bool draft = false; // the routine only proposes: no edits
};
enum class Verdict : uint8_t { Allow, Deny, Ask };
// a draft never edits; a question has nobody to answer it; the approval rules decide what they
// match (a dangerous command is never allowed by one); the rest waits in the inbox (Ask).
// `why`: the message for a Deny.
Verdict decide(const std::vector<claude::ApprovalRule>& rules, const HeadlessAsk& ask, std::string& why);

// ---- the daily cap: runs started in the last 24 hours ----
class DailyCap {
public:
	explicit DailyCap(int cap = 30) : cap_(cap) {}
	void set_cap(int cap) { cap_ = cap; }
	int cap() const { return cap_; }
	bool allows(int64_t now) const;
	void add(int64_t now);
	size_t used(int64_t now) const;
	Json to_json() const;
	void load(const Json& j);

private:
	int cap_;
	std::vector<int64_t> runs_;
};

// ---- a polled pipeline: is it news? ----
struct Seen {
	long long id = 0;
	ci::Status status = ci::Status::Unknown;
};
// the kind of signal to emit ("pipeline_failed", "pipeline_passed") or "": the first look is no
// news (baseline); a pipeline already seen ended is no news; one seen running (or a new one)
// that ended is.
std::string pipeline_news(const std::optional<Seen>& before, const ci::Node& now);
// the variables a routine's prompt can use, as the editor's Pipelines & MRs gives them
std::map<std::string, std::string> pipeline_vars(const ci::Node& pipeline, const std::string& dir, const std::string& repo_name, const std::string& branch);

// ---- docker events ----
// one line of `docker events --format '{{json .}}'` -> a signal ("container_unhealthy",
// "container_exited" with an error code) and its variables; "" when it is neither
std::string container_signal(const Json& event, std::map<std::string, std::string>& vars);

// ---- notifications ----
// the command that shows a desktop notification whose click runs `open_argv` (the editor on the
// item): macOS terminal-notifier when it is installed (else osascript: no click), Windows a
// toast that opens the odin:// link, Linux notify-send with an "Open" action (it waits:
// run it on a thread and start open_argv when it prints "open").
struct Notification {
	std::vector<std::string> argv;
	bool waits_for_action = false; // Linux: the output says which action was clicked
};
Notification notification(const std::string& title, const std::string& body, const fs::path& image, const std::vector<std::string>& open_argv,
	const std::string& url, bool terminal_notifier);

// "odin://inbox/<id>" (or the old "customeditor://inbox/<id>") -> "<id>" ("" when it is not one)
std::string inbox_id_of_url(std::string_view url);

} // namespace ed::daemon
