// What the plugins show (docs/plans/plugins.md G3 ui.*), the editor side: the Plugin Log modal (each
// plugin's state, log lines and errors), the transient dialogs a plugin awaits (ui.quickpick, ui.input,
// ui.modal: modals, Esc cancels and answers nil). Their status bar, title bar and sidebar items are in the
// contribution registry (core/contrib), put there by host_client.
#pragma once

#include "core/json.hpp"

#include <Raven.h>

#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace ed {
class EditorApp;
class ModalPanel;
class RichList;
} // namespace ed

namespace ed::plugins {

struct LogLine {
	std::string plugin; // "" the host itself
	std::string level;  // debug, info, warn, error
	std::string text;
	int64_t time = 0;   // Unix seconds
};

struct LogPlugin {
	std::string id, name, version;
	std::string state;  // loading, loaded, failed, stopped
	std::string detail; // the failure, the commands
	bool dev = false;
};

struct LogModel {
	std::vector<LogPlugin> plugins;
	std::deque<LogLine> lines; // the newest last, at most kMaxLines
	static constexpr size_t kMaxLines = 2000;
	std::string host_state;    // "running (pid 123)", "stopped: crashed 3 times in 5 minutes"...
};

class HostUi {
public:
	using Answer = std::function<void(Json value)>; // null: cancelled

	explicit HostUi(EditorApp& app);
	~HostUi();
	HostUi(const HostUi&) = delete;
	HostUi& operator=(const HostUi&) = delete;

	// ---- the dialogs a plugin awaits (one at a time; false: one is open already) ----
	// params: { items = { "a" | { label, detail, description, value } }, title, placeholder }
	bool quickpick(const std::string& plugin, const std::string& who, const Json& params, Answer done);
	// params: { prompt, value, placeholder, title, password }
	bool input(const std::string& plugin, const std::string& who, const Json& params, Answer done);
	// params: { title, body, buttons = { "OK", ... } }: the button clicked
	bool modal(const std::string& plugin, const std::string& who, const Json& params, Answer done);
	void close_modal(const std::string& plugin);
	// a plugin went away: its dialogs close (answered nil)
	void forget(const std::string& plugin);
	// which dialog is open ("quickpick", "input", "modal", "")
	std::string open_dialog() const;
	// tests: the open dialog answered as a click would ("pick:<n>", "input:<text>", "modal:<button>", "cancel")
	void test(const std::string& what);

	// ---- the Plugin Log ----
	void set_log(const LogModel* model) { log_ = model; }
	void open_log();
	void close_log();
	bool log_open() const;
	void refresh_log(); // the model changed (cheap when it is not shown)
	std::function<void(const std::string& action)> on_log_action; // "reload", "restart", "clear"

private:
	struct Dialog;
	bool build_log();
	void fill_log();
	Dialog* begin(const std::string& kind, const std::string& plugin, const std::string& title, Answer done);
	void answer(Json value);
	void fill_picks();

	EditorApp& app_;
	Rid overlay() const;

	// dialogs
	std::unique_ptr<Dialog> dialog_;

	// the log
	const LogModel* log_ = nullptr;
	std::unique_ptr<ModalPanel> log_modal_;
	std::unique_ptr<RichList> log_list_;
	Rid log_root_ = R_INVALID_ID, log_filter_ = R_INVALID_ID, log_count_ = R_INVALID_ID, log_host_ = R_INVALID_ID;
	Rid log_errors_ = R_INVALID_ID, log_all_ = R_INVALID_ID;
	bool errors_only_ = false;
	std::map<Rid, std::string> log_actions_; // the log's buttons -> what they do
	std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

} // namespace ed::plugins
