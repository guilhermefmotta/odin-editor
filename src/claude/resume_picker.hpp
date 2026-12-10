// "Claude: Resume Session from Any Project...": every Claude Code session on
// this machine (Claude Code's history in <claude home>/projects plus the
// editor's own records), in a modal over the editor: newest first, filtered
// fuzzily by prompt and project as you type. Enter resumes the session as an
// agent tab in its own folder (wherever it is, not only this workspace),
// Mod+Enter in a terminal (the TUI).
//
// The history is read on a worker: only each transcript's size and date, and
// its head and tail for the title, the folder and the last time; what did not
// change since the last scan comes from the sidecar index (claude/session_index),
// so thousands of sessions stay fast, across restarts too.
#pragma once

#include "claude/claude_model.hpp"

#include <Raven.h>

#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace ed {

class EditorApp;
class ModalPanel;

namespace claude {

struct PastSession {
	std::string id;         // Claude Code's session id (the transcript's name)
	std::string title;      // its name: Claude Code's custom / AI title, else one from its first prompt
	std::string prompt;     // the first prompt
	std::string cwd;        // where it ran ('/' separators)
	std::string transcript; // the .jsonl
	int64_t updated = 0;    // the transcript's last write, seconds since the epoch
	uintmax_t size = 0;
};

class ResumePicker {
public:
	struct Host {
		// the editor's own records (titles of sessions started here, live ones)
		std::function<std::vector<SessionRecord>()> records;
		// the status of a session live in this editor (Stopped when it is not)
		std::function<Status(const std::string& claude_id)> live_status;
		// resume it: as an agent tab, or in a terminal
		std::function<void(const PastSession& session, bool terminal)> resume;
		// the buttons above the list (the start screen): a new session, a project, the last project
		std::function<void()> new_session, open_folder, back_to_project;
		// "Clone Repository…": a workspace from a git URL (app/clone_sheet)
		std::function<void()> clone;
	};
	ResumePicker(EditorApp& app, Host host);
	~ResumePicker();
	ResumePicker(const ResumePicker&) = delete;
	ResumePicker& operator=(const ResumePicker&) = delete;

	void open();
	// reads the history in the background (no modal), for recent_folders()
	void prefetch() { scan(); }
	// where the sessions read so far ran, newest first, each once
	std::vector<fs::path> recent_folders() const;

private:
	bool build();
	void scan();
	void fill();
	void move(int delta);
	void accept(bool terminal);
	static void on_button(Rid button, void* user_data);
	void show_selected_path();
	static const char* on_item_text(Rid list, int index, void* user_data);
	static int on_filter_event(Rid input, const REvent* event, void* user_data);
	static void on_filter_changed(Rid input, const char* text, void* user_data);
	static void on_activated(Rid list, int index, void* user_data);
	static void on_selection(Rid list, int index, void* user_data);

	EditorApp& app_;
	Host host_;
	std::unique_ptr<ModalPanel> panel_;
	Rid filter_ = R_INVALID_ID, list_ = R_INVALID_ID, path_ = R_INVALID_ID, count_ = R_INVALID_ID;
	Rid new_ = R_INVALID_ID, folder_ = R_INVALID_ID, project_ = R_INVALID_ID, clone_ = R_INVALID_ID;
	std::vector<PastSession> sessions_; // newest first
	std::vector<size_t> shown_;         // indexes into sessions_, in display order
	std::vector<std::string> texts_;    // the rows' text (the list reads them by index)
	bool scanning_ = false;
	std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

} // namespace claude
} // namespace ed
