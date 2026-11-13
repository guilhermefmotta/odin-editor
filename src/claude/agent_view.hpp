// A Claude Code agent tab: one session's conversation (ChatView), a composer,
// and the files the session changed since it started (git diff against the
// session's base revision), each with its diff, a revert and a reviewed mark.
// The tab lives in the active editor pane; closing it ends the process (the
// conversation stays in Claude Code's history and can be resumed).
#pragma once

#include "claude/agent_session.hpp"
#include "claude/chat_view.hpp"
#include "claude/claude_model.hpp"

#include <Raven.h>

#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace ed {

class MentionPicker;

class EditorApp;

namespace claude {

class AgentView {
public:
	// what the view needs from the sessions module, which owns the records
	struct Host {
		std::function<SessionRecord*(const std::string& key)> record;
		std::function<void(const std::string& key)> changed; // the record changed: save, repaint the list
		std::function<void(const std::string& key)> attention; // an approval waits / a turn ended
		std::function<void(const std::string& key)> closed;    // the tab was closed
		std::function<void(const std::string& key)> open_terminal;
	};

	AgentView(EditorApp& app, Host host, const SessionRecord& record);
	~AgentView();
	AgentView(const AgentView&) = delete;
	AgentView& operator=(const AgentView&) = delete;

	const std::string& key() const { return key_; }
	AgentSession& session() { return *session_; }
	bool valid() const;
	// shows the tab (adding it to the active pane when it is not in one)
	void show();
	// takes the tab out of the panes; the session keeps running (another workspace is open)
	void detach();
	void focus_composer();
	// starts Claude now (a new session: its models and permission mode show at once)
	void start_now();
	// a saved session: its transcript rendered from the .jsonl, the next turn resumes it
	void load_transcript(const fs::path& jsonl);
	// "@path " typed into the composer
	void insert_mention(const std::string& text);
	void refresh_changes();
	// one diff tab of everything the session changed
	void show_all_diffs();

private:
	void build();
	void send();
	void update_header();
	void update_files();
	void show_diff(const std::string& path);
	void revert(const std::string& path);
	void choose_model();
	void choose_mode();
	void sync_record();
	std::string base() const;
	fs::path repo() const;

	static void on_clicked(Rid button, void* user_data);
	static int on_composer_event(Rid editor, const REvent* event, void* user_data);
	static void on_root_destroyed(Rid widget, void* user_data);
	static void on_menu_item(Rid item, void* user_data);

	EditorApp& app_;
	Host host_;
	std::string key_;
	std::unique_ptr<AgentSession> session_;
	std::unique_ptr<ChatView> chat_;
	std::unique_ptr<MentionPicker> mentions_;
	Rid root_ = R_INVALID_ID, composer_ = R_INVALID_ID;
	Rid title_ = R_INVALID_ID, cwd_label_ = R_INVALID_ID, state_ = R_INVALID_ID, state_box_ = R_INVALID_ID;
	Rid model_button_ = R_INVALID_ID, mode_button_ = R_INVALID_ID, send_button_ = R_INVALID_ID, stop_button_ = R_INVALID_ID;
	Rid files_ = R_INVALID_ID, files_count_ = R_INVALID_ID, files_stats_ = R_INVALID_ID;
	Rid menu_ = R_INVALID_ID;
	std::vector<std::string> menu_values_;
	bool menu_is_model_ = false;

	struct Binding {
		AgentView* self;
		int what;         // which button
		std::string path; // a file row's path
	};
	std::deque<Binding> bindings_, file_bindings_;
	std::vector<ReviewFile> files_list_;
	int files_generation_ = 0;
	bool refreshing_ = false, refresh_again_ = false;
	std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

} // namespace claude
} // namespace ed
