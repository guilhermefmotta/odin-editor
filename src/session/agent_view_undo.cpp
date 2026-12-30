// The agent view: a whole turn undone and redone (session/turn_undo), a hunk of its diff rejected.
#include "session/agent_view.hpp"

#include "app/editor_app.hpp"
#include "core/files.hpp"
#include "core/toast.hpp"
#include "editor/document_manager.hpp"
#include "engine/engine.hpp"
#include "git/diff_view.hpp"
#include "git/git.hpp"
#include "session/turn_undo.hpp"
#include "workspace/workspace_changes.hpp"

#include <format>

namespace ed::session {

namespace {

std::string edited_path(const AgentSession& s, const Json& input) {
	std::string p = input["file_path"].as_string();
	if (p.empty()) p = input["notebook_path"].as_string();
	if (p.empty()) p = input["filePath"].as_string();
	if (p.empty()) p = input["path"].as_string();
	if (p.empty()) return {};
#ifdef _WIN32
	p = files::windows_path(p);
#endif
	fs::path path(p);
	if (p.starts_with("~/")) path = files::home() / p.substr(2);
	if (path.is_relative()) path = s.run_cwd() / path;
	return files::generic(path.lexically_normal());
}

FileText read_text(const std::string& path) {
	std::string text;
	if (!files::is_remote(fs::path(path))) {
		std::error_code error;
		if (!fs::is_regular_file(files::os_path(fs::path(path)), error)) return std::nullopt;
	}
	if (!files::read(fs::path(path), text)) return std::nullopt;
	return text;
}

bool write_text(const std::string& path, const FileText& text) {
	const fs::path file(path);
	std::error_code error;
	if (!text) {
		if (files::is_remote(file)) return false; // nothing there removes a file yet
		fs::remove(files::os_path(file), error);
		return !error;
	}
	if (!files::is_remote(file)) fs::create_directories(files::os_path(file.parent_path()), error);
	return files::write(file, *text);
}

// the edits under way: the call's id (with its writer's) -> the file
std::map<std::string, std::string>& pending_edits() {
	static std::map<std::string, std::string> map;
	return map;
}

void edit_started(const AgentSession& s, const std::string& id, const std::string& name, const Json& input) {
	if (name == "Bash" || name == "PowerShell") {
		turn_undo().ran_command(s.key(), s.writer_key());
		return;
	}
	if (!is_edit_tool(name)) return;
	const std::string path = edited_path(s, input);
	if (path.empty() || files::is_remote(fs::path(path))) return; // (a remote file: read there, too slow for every edit)
	const std::string call = s.writer_key() + '\n' + id;
	if (!pending_edits().emplace(call, path).second) return; // said twice (its gate, then its line)
	turn_undo().before_edit(s.key(), s.writer_key(), path, read_text(path));
}

void edit_ended(const AgentSession& s, const std::string& id, const Json& result) {
	const auto it = pending_edits().find(s.writer_key() + '\n' + id);
	if (it == pending_edits().end()) return;
	const std::string path = it->second;
	pending_edits().erase(it);
	if (result.is_object()) {
		if (result["type"].as_string() == "create") turn_undo().correct_before(s.writer_key(), path, std::nullopt);
		else if (result["originalFile"].is_string()) turn_undo().correct_before(s.writer_key(), path, result["originalFile"].as_string());
	}
	turn_undo().after_edit(s.writer_key(), path, read_text(path));
}

void on_event(const AgentSession& s, const engine::Event& e) {
	using Kind = engine::Event::Kind;
	switch (e.kind) {
	case Kind::ToolGate: edit_started(s, e.tool_id, e.name, e.json); return;
	case Kind::ToolStarted: edit_started(s, e.id, e.name, e.json); return;
	case Kind::ToolFinished: edit_ended(s, e.id, Json()); return;
	case Kind::TurnResult:
	case Kind::Exited: turn_undo().end_turn(s.writer_key()); return;
	case Kind::Line: break;
	default: return;
	}
	const std::string& type = e.json["type"].as_string();
	if (type == "result") {
		turn_undo().end_turn(s.writer_key());
		return;
	}
	if (type != "assistant" && type != "user") return;
	const Json& content = e.json["message"]["content"];
	if (!content.is_array()) return;
	for (const Json& item : content.items()) {
		const std::string& kind = item["type"].as_string();
		if (kind == "tool_use") edit_started(s, item["id"].as_string(), item["name"].as_string(), item["input"]);
		else if (kind == "tool_result")
			edit_ended(s, item["tool_use_id"].as_string(), e.json["toolUseResult"].is_object() ? e.json["toolUseResult"] : e.json["tool_use_result"]);
	}
}

std::string names_of(const std::vector<std::string>& paths) {
	if (paths.size() > 3) return std::format("{} files", paths.size());
	std::string out;
	for (const std::string& p : paths) out += (out.empty() ? "" : ", ") + fs::path(p).filename().string();
	return out;
}

} // namespace

TurnUndo& turn_undo() {
	static TurnUndo undo;
	return undo;
}

void watch_turn_undo() { AgentSession::add_event_listener(&on_event); }

void AgentView::undo_turn(bool redo) {
	// (a turn stopped or whose process went: over, whatever the engine said last)
	if (session_->state() != AgentSession::State::Working && session_->state() != AgentSession::State::Waiting) {
		bool busy = false;
		for (const AgentSession* s : all_sessions())
			busy = busy || s->state() == AgentSession::State::Working || s->state() == AgentSession::State::Waiting;
		if (!busy) turn_undo().end_session_turns(key_);
	}
	const TurnUndo::Io io{ read_text, write_text };
	const TurnUndo::Result r = redo ? turn_undo().redo(key_, io) : turn_undo().undo(key_, io);
	if (!r.ok) {
		app_.status("{}", r.error);
		return;
	}
	const std::string names = names_of(r.files);
	std::string list;
	for (const std::string& p : r.files) list += "\n- " + p;
	// every engine of the session hears of it: what it remembers of these files is not on the disk now
	note_lanes("turn-undo", std::format("[Odin] The user {} your changes to these files; they are on the disk now as they were {}. Read them again before editing them:{}",
		redo ? "put back" : "undid", redo ? "after your edits" : "before your edits", list));
	files_changed_here();
	std::string text = std::format("{} the agent's turn: {}", redo ? "Redid" : "Undid", names);
	if (r.commands && !redo) text += ". What its commands wrote stays.";
	std::weak_ptr<bool> alive = alive_;
	app_.toast().show(Toast::Kind::Info, text, redo ? "Undo" : "Redo", [this, alive, redo] {
		const auto a = alive.lock();
		if (a && *a) undo_turn(!redo);
	}, 8.0);
}

void AgentView::tell_screen_reader() {
	if (!chat_) return;
	using State = AgentSession::State;
	const Activity& a = session_->conversation().activity();
	const bool asks = a.phase() == Activity::Phase::Permission || session_->state() == State::Waiting;
	const char* state = asks ? "needs your answer" : a.active() || session_->state() == State::Working ? "is working" : "is idle";
	const bool first = told_state_.empty(), was_working = told_state_ == "is working" || told_state_ == "needs your answer";
	const bool same = told_state_ == state;
	told_state_ = state;
	const SessionRecord* r = host_.record ? host_.record(key_) : nullptr;
	const std::string title = r && !shown_title(*r).empty() ? shown_title(*r) : std::string("New session");
	const std::string text = std::format("Conversation, {}. The agent {}.", title, state);
	if (text != told_name_) Rwidget_set_accessible_name(chat_->widget(), text.c_str());
	told_name_ = text;
	if (same || first || !Raccessibility_is_screen_reader_active()) return;
	const std::string said = std::string("The agent ") + (!asks && !a.active() && was_working ? "finished" : state) + ": " + title;
	Raccessibility_announce(said.c_str(), asks ? R_TRUE : R_FALSE);
}

bool AgentView::can_undo_turn(bool redo) const { return redo ? turn_undo().can_redo(key_) : turn_undo().can_undo(key_); }

void AgentView::files_changed_here() {
	app_.docs().reload_changed();
	app_.git().diffs().refresh_reviews();
	app_.git().refresh();
	refresh_changes();
}

// the diff of what the agent did (`again` shows it anew): Accept, Reject and Ask on every hunk
void AgentView::review_diff(const std::string& diff_key, std::function<void()> again) {
	std::weak_ptr<bool> alive = alive_;
	auto live = [alive] {
		const auto a = alive.lock();
		return a && *a;
	};
	DiffView::Review review;
	review.accepted = [this, live](const fs::path& file) {
		if (live() && host_.review_done) host_.review_done(key_, files::generic(file));
	};
	review.reject = [this, live, again](const fs::path& file, const AiHunk& hunk, bool created, bool deleted, bool old_no_newline, bool new_no_newline) {
		if (!live()) return;
		const std::string path = files::generic(file);
		const FileText now = read_text(path);
		const AiReject r = ai_reject_hunk(hunk, created, deleted, old_no_newline, new_no_newline, now);
		const FileText next = r.absent ? FileText() : FileText(r.text);
		if (!r.ok) {
			app_.status("{} changed since this diff was made: refresh it and try again.", file.filename().string());
			if (again) again();
			return;
		}
		if (!write_text(path, next)) {
			app_.status("Cannot write {}.", file.filename().string());
			return;
		}
		turn_undo().push(key_, path, now, next);
		note_lanes("diff-reject:" + path, std::format("[Odin] The user rejected part of your changes to {}; read it again before editing it.", path));
		files_changed_here(); // (this diff too)
		app_.toast().show(Toast::Kind::Info, std::format("Rejected a change in {}", file.filename().string()), "Undo", [this, live, again] {
			if (!live()) return;
			undo_turn(false);
		}, 8.0);
	};
	review.ask = [this, live](const fs::path& file, int from, int to) {
		if (!live()) return;
		std::string rel = files::relative_to(file, session_->cwd());
		if (rel.empty() || rel.starts_with("..")) rel = files::generic(file);
		show();
		insert_mention(std::format("@{}#L{}{} ", rel, from, to > from ? std::format("-{}", to) : std::string()));
	};
	review.refresh = std::move(again);
	app_.git().diffs().set_review(diff_key, std::move(review));
}

} // namespace ed::session
