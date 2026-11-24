#include "claude/agent_view.hpp"

#include "app/editor_app.hpp"
#include "app/editor_bridge.hpp"
#include "claude/mention_picker.hpp"
#include "core/files.hpp"
#include "core/process.hpp"
#include "core/profile.hpp"
#include "core/raven.hpp"
#include "core/ui_kit.hpp"
#include "editor/document_manager.hpp"
#include "git/diff_view.hpp"
#include "git/git.hpp"
#include "workspace/workspace.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <future>
#include <mutex>
#include <unordered_map>

namespace ed::claude {

namespace {

enum Button { kSend, kStop, kMention, kModel, kMode, kTerminal, kRefresh, kReviewAll, kDiffAll, kFileDiff, kFileRevert,
	kGroupToggle, kGroupDiff, kGroupReview, kGroupRevert, kGroupLink, kHideTests, kAllPlaces };

// Changes settings shared by every session, kept in the config folder (claude/review.txt):
// "Hide tests" (on by default) and "all" places at once (off: the selected place only)
std::string& review_settings_text() {
	static std::string text = [] {
		std::string t;
		files::read(files::config_dir() / "claude" / "review.txt", t);
		return t;
	}();
	return text;
}
bool& hide_tests() {
	static bool value = review_settings_text().find("hide_tests=0") == std::string::npos;
	return value;
}
bool& show_all_places() {
	static bool value = review_settings_text().find("all_places=1") != std::string::npos;
	return value;
}
void save_review_settings() {
	std::error_code error;
	fs::create_directories(files::config_dir() / "claude", error);
	files::write(files::config_dir() / "claude" / "review.txt",
		std::format("hide_tests={}\nall_places={}\n", hide_tests() ? 1 : 0, show_all_places() ? 1 : 0));
}

std::string xml_escape(std::string_view text) {
	std::string out;
	out.reserve(text.size());
	for (char c : text) {
		switch (c) {
		case '&': out += "&amp;"; break;
		case '<': out += "&lt;"; break;
		case '>': out += "&gt;"; break;
		case '"': out += "&quot;"; break;
		default: out += c;
		}
	}
	return out;
}

struct ModeChoice {
	const char* value;
	const char* label;
};
constexpr ModeChoice kModes[] = {
	{ "manual", "Ask before acting" },
	{ "acceptEdits", "Accept edits" },
	{ "plan", "Plan only" },
	{ "auto", "Auto" },
	{ "dontAsk", "Don't ask (deny what would ask)" },
	{ "bypassPermissions", "Bypass permissions" },
};

std::string mode_label(std::string_view mode) {
	for (const ModeChoice& m : kModes) {
		if (mode == m.value) return m.label;
	}
	return mode.empty() ? std::string("Default permissions") : std::string(mode);
}

const char* state_text(AgentSession::State s) {
	switch (s) {
	case AgentSession::State::Idle: return "idle";
	case AgentSession::State::Starting: return "starting…";
	case AgentSession::State::Working: return "working";
	case AgentSession::State::Waiting: return "needs approval";
	case AgentSession::State::Exited: return "ended";
	}
	return "";
}

// at most `max` bytes, cut on a character boundary, "…" when cut
std::string shorten(std::string s, size_t max) {
	if (s.size() <= max) return s;
	size_t cut = max;
	while (cut > 0 && (static_cast<unsigned char>(s[cut]) & 0xC0) == 0x80) --cut;
	return s.substr(0, cut) + "…";
}

std::string trim(std::string s) {
	while (!s.empty() && (s.back() == '\n' || s.back() == ' ' || s.back() == '\r' || s.back() == '\t')) s.pop_back();
	size_t i = 0;
	while (i < s.size() && (s[i] == '\n' || s[i] == ' ' || s[i] == '\r' || s[i] == '\t')) ++i;
	return s.substr(i);
}

} // namespace

AgentView::AgentView(EditorApp& app, Host host, const SessionRecord& record)
	: app_(app), host_(std::move(host)), key_(record.key) {
	const fs::path cwd = record.cwd.empty() ? fs::path(record.repo) : fs::path(record.cwd);
	session_ = std::make_unique<AgentSession>(key_, cwd);
	session_->set_resume_id(record.claude_id);
	session_->set_extra_env(app_.bridge().claude_env(key_));
	if (!record.model.empty()) session_->set_model(record.model);
	if (!record.mode.empty()) session_->set_permission_mode(record.mode);
	build();

	std::weak_ptr<bool> alive = alive_;
	session_->on_changed = [this] {
		if (chat_) chat_->refresh();
	};
	session_->on_state = [this] {
		update_header();
		sync_record();
	};
	session_->on_turn_finished = [this] {
		sync_record();
		refresh_changes();
		if (host_.attention) host_.attention(key_);
	};
	session_->on_files_touched = [this] {
		// open tabs follow what Claude wrote; badges follow git
		app_.docs().reload_changed();
		app_.git().refresh();
		refresh_changes();
	};
	session_->on_approval = [this] {
		show();
		if (host_.attention) host_.attention(key_);
	};
	update_header();
	// a saved session loads its transcript next (load_transcript): one refresh after it, not two
	post_ui([this, weak = std::weak_ptr<bool>(alive_)] {
		const auto a = weak.lock();
		if (a && *a && !transcript_pending_) refresh_changes();
	});
}

AgentView::~AgentView() {
	*alive_ = false;
	if (root_ != R_INVALID_ID && Ris_initialized() && Rwidget_is_valid(root_)) {
		// dropped while its tab is open (continued in a terminal): the tab goes too
		Rwidget_set_destroy_callback(root_, nullptr, nullptr);
		if (composer_ != R_INVALID_ID && Rwidget_is_valid(composer_)) Rwidget_set_event_callback(composer_, nullptr, nullptr);
		Rwidget_destroy(root_);
	}
	if (menu_ != R_INVALID_ID && Ris_initialized() && Rwidget_is_valid(menu_)) Rwidget_destroy(menu_);
	session_.reset(); // ends the process
}

bool AgentView::valid() const { return root_ != R_INVALID_ID && Rwidget_is_valid(root_); }

std::string AgentView::base() const {
	const SessionRecord* r = host_.record ? host_.record(key_) : nullptr;
	// a session found on disk has no base of ours: what is not committed yet
	return r && !r->base_rev.empty() ? r->base_rev : std::string("HEAD");
}

fs::path AgentView::repo() const {
	const SessionRecord* r = host_.record ? host_.record(key_) : nullptr;
	return r ? fs::path(r->repo) : session_->cwd();
}

void AgentView::build() {
	const std::string xml = files::generic(app_.ui_dir() / "panels" / "claude_agent.xml");
	root_ = Rwidget_create_from_xml_file(xml.c_str());
	if (root_ == R_INVALID_ID) return;
	Rwidget_set_destroy_callback(root_, &AgentView::on_root_destroyed, this);
	title_ = find_widget(root_, "agent.title");
	cwd_label_ = find_widget(root_, "agent.cwd");
	state_ = find_widget(root_, "agent.state");
	state_box_ = find_widget(root_, "agent.state.box");
	model_button_ = find_widget(root_, "agent.model");
	mode_button_ = find_widget(root_, "agent.mode");
	send_button_ = find_widget(root_, "agent.send");
	stop_button_ = find_widget(root_, "agent.stop");
	files_ = find_widget(root_, "agent.files");
	files_count_ = find_widget(root_, "agent.files.count");
	files_stats_ = find_widget(root_, "agent.files.stats");

	chat_ = std::make_unique<ChatView>(Rfont_get_default(), app_.code_font(), app_.config().font_size);
	Rwidget_add_child(find_widget(root_, "agent.chat"), chat_->widget());
	Rslot_set_fill(chat_->widget(), 1.0f);
	chat_->set_conversation(&session_->conversation());
	chat_->set_placeholder(std::format("Ask Claude to change something in {}", session_->cwd().filename().string()));
	chat_->on_answer = [this](size_t block, Block::Answer answer) { session_->answer(block, answer); };
	chat_->on_open_path = [this](const std::string& path) {
		fs::path p(path);
		if (p.is_relative()) p = session_->cwd() / p;
		app_.docs().open(p);
	};
	// file names in Claude's text: clickable (claude/chat_view links)
	update_link_roots();
	chat_->on_open_location = [this](const fs::path& path, int line, int column, int end_line, bool other_pane) {
		DocumentManager& docs = app_.docs();
		if (other_pane) {
			if (!docs.split_visible()) docs.toggle_split();
			docs.focus_pane(1 - docs.active_pane());
		}
		Document* doc = docs.open_at(path, { std::max(0, line - 1), std::max(0, column - 1) });
		// a range ":32-36": its lines selected
		if (doc && end_line > line && line > 0) doc->select({ line - 1, 0 }, { end_line - 1, static_cast<int>(doc->line(end_line - 1).size()) });
	};

	composer_ = Rtext_editor_create(nullptr);
	Rtext_editor_set_line_numbers(composer_, R_FALSE);
	Rtext_editor_set_word_wrap(composer_, R_TRUE);
	Rtext_editor_set_completion(composer_, R_FALSE);
	Rtext_editor_set_auto_pairs(composer_, R_FALSE);
	// the code font when it draws ligatures: what you type shows -> => != as one sign
	if (app_.config().ligatures && app_.code_font() != R_INVALID_ID) Rtext_editor_set_font(composer_, app_.code_font(), app_.config().font_size);
	else Rtext_editor_set_font(composer_, Rfont_get_default(), app_.config().font_size + 1.0f);
	Rtext_editor_set_placeholder(composer_, "Ask Claude… (@path mentions a file; Explorer › Send to Claude adds one)");
	Rwidget_set_event_callback(composer_, &AgentView::on_composer_event, this);
	Rwidget_add_child(find_widget(root_, "agent.composer"), composer_);
	Rslot_set_fill(composer_, 1.0f);
	// "@" + typing: the workspace's files, fuzzily (claude/mention_picker)
	mentions_ = std::make_unique<MentionPicker>(app_, composer_, find_widget(root_, "agent.mentions.box"), find_widget(root_, "agent.mentions"),
		session_->cwd());
	Rtext_editor_set_changed_callback(composer_, [](Rid, void* user_data) { static_cast<AgentView*>(user_data)->mentions_->update(); }, this);

	auto bind = [this](const char* name, int what) {
		const Rid button = find_widget(root_, name);
		if (button == R_INVALID_ID) return;
		bindings_.push_back({ this, what, {} });
		Rbutton_set_clicked_callback(button, &AgentView::on_clicked, &bindings_.back());
	};
	bind("agent.send", kSend);
	bind("agent.stop", kStop);
	bind("agent.mention", kMention);
	bind("agent.model", kModel);
	bind("agent.mode", kMode);
	bind("agent.terminal", kTerminal);
	bind("agent.files.refresh", kRefresh);
	bind("agent.files.review_all", kReviewAll);
	bind("agent.files.diff_all", kDiffAll);
	bind("agent.files.tests", kHideTests);
	tests_button_ = find_widget(root_, "agent.files.tests");
	bind("agent.files.all", kAllPlaces);
	all_button_ = find_widget(root_, "agent.files.all");
}

void AgentView::detach() {
	if (!valid()) return;
	const DocumentManager& docs = app_.docs();
	for (int i = 0; i < DocumentManager::kPanes; ++i) {
		if (Rtab_view_find_tab(docs.pane(i).tabs, root_) >= 0) Rwidget_remove_child(docs.pane(i).tabs, root_);
	}
}

bool AgentView::in_panes() const {
	if (!valid()) return false;
	const DocumentManager& docs = app_.docs();
	for (int i = 0; i < DocumentManager::kPanes; ++i) {
		if (Rtab_view_find_tab(docs.pane(i).tabs, root_) >= 0) return true;
	}
	return false;
}

void AgentView::show() {
	if (!valid()) return;
	const DocumentManager& docs = app_.docs();
	Rid tabs = R_INVALID_ID;
	for (int i = 0; i < DocumentManager::kPanes; ++i) {
		if (Rtab_view_find_tab(docs.pane(i).tabs, root_) >= 0) tabs = docs.pane(i).tabs;
	}
	const std::string title = "✦ " + tab_title();
	if (tabs == R_INVALID_ID) {
		tabs = docs.pane(docs.active_pane()).tabs;
		Rtab_view_add_tab(tabs, title.c_str(), root_);
	} else {
		Rtab_view_set_tab_title(tabs, root_, title.c_str());
	}
	Rtab_view_show_tab(tabs, root_);
}

void AgentView::focus_composer() {
	if (composer_ != R_INVALID_ID && Rwidget_is_valid(composer_)) Rwidget_focus(composer_);
}

void AgentView::start_now() {
	session_->start();
	update_header();
}

void AgentView::set_composer_text(const std::string& text) {
	if (composer_ == R_INVALID_ID) return;
	Rtext_editor_set_text(composer_, text.c_str());
	const int lines = Rtext_editor_get_line_count(composer_);
	const char* last = Rtext_editor_get_line(composer_, lines - 1);
	Rtext_editor_set_cursor(composer_, lines - 1, last ? static_cast<int>(std::string_view(last).size()) : 0);
	focus_composer();
}

void AgentView::insert_mention(const std::string& text) {
	if (composer_ == R_INVALID_ID) return;
	const char* current = Rtext_editor_get_text(composer_);
	const int length = Rtext_editor_get_length(composer_);
	// after what is there, on a word boundary
	std::string insert = text;
	if (current && length > 0 && current[length - 1] != ' ' && current[length - 1] != '\n') insert = " " + insert;
	const int lines = Rtext_editor_get_line_count(composer_);
	const char* last = Rtext_editor_get_line(composer_, lines - 1);
	Rtext_editor_set_cursor(composer_, lines - 1, last ? static_cast<int>(std::string_view(last).size()) : 0);
	Rtext_editor_insert_text(composer_, insert.c_str());
	focus_composer();
}

void AgentView::load_transcript(const fs::path& jsonl) {
	transcript_pending_ = true;
	std::weak_ptr<bool> alive = alive_;
	run_async([this, alive, jsonl] {
		std::string text;
		if (!files::read(jsonl, text)) return;
		// parsed off the UI thread: a long session is megabytes of JSON
		auto conversation = std::make_shared<Conversation>();
		size_t start = 0;
		while (start < text.size()) {
			size_t end = text.find('\n', start);
			if (end == std::string::npos) end = text.size();
			conversation->apply_line(std::string_view(text).substr(start, end - start));
			start = end + 1;
		}
		conversation->take_turn_finished();
		conversation->take_files_touched();
		post_ui([this, alive, conversation] {
			const auto a = alive.lock();
			if (!a || !*a || session_->running() || session_->conversation().size() > 0) return;
			session_->conversation() = std::move(*conversation);
			session_->conversation().add_notice("Saved session · your next message resumes it");
			if (chat_) {
				chat_->set_conversation(&session_->conversation());
				chat_->scroll_to_bottom();
			}
			update_header();
			transcript_pending_ = false;
			refresh_changes();
		});
	});
}

// ---------------------------------------------------------------------------
//  Composer and header
// ---------------------------------------------------------------------------

void AgentView::send() {
	if (composer_ == R_INVALID_ID) return;
	const char* raw = Rtext_editor_get_text(composer_);
	const std::string text = trim(raw ? raw : "");
	if (text.empty()) return;
	if (session_->state() == AgentSession::State::Working || session_->state() == AgentSession::State::Waiting) {
		// Claude Code queues a message sent mid-turn; say so
		app_.status("Claude is busy: the message is queued for after this turn.");
	}
	if (!session_->send(text)) return;
	Rtext_editor_set_text(composer_, "");
	if (chat_) chat_->scroll_to_bottom();
	sync_record();
	show(); // the title may have changed
	focus_composer();
}

int AgentView::on_composer_event(Rid, const REvent* event, void* user_data) {
	auto* self = static_cast<AgentView*>(user_data);
	if (event->type != R_EVENT_KEY_DOWN) return R_FALSE;
	if (self->mentions_ && self->mentions_->handle_key(*event)) return R_TRUE; // the @file list first
	const bool shift = (event->modifiers & R_MOD_SHIFT) != 0;
	if ((event->key == R_KEY_ENTER || event->key == R_KEY_KP_ENTER) && !shift && !Rtext_editor_is_completing(self->composer_)) {
		self->send();
		return R_TRUE;
	}
	if (event->key == R_KEY_ESCAPE && (self->session_->state() == AgentSession::State::Working || self->session_->state() == AgentSession::State::Waiting)) {
		self->session_->interrupt();
		return R_TRUE;
	}
	return R_FALSE;
}

bool AgentView::file_reviewed(size_t group, const ReviewFile& file) const {
	const SessionRecord* r = host_.record(key_);
	return r && group < groups_.size() && r->reviewed.count(review_key(groups_[group], file)) > 0;
}

void AgentView::set_agent_status(std::string text, std::string state) {
	agent_status_ = std::move(text);
	agent_state_ = std::move(state);
	update_header();
}

void AgentView::update_header() {
	if (!valid()) return;
	const SessionRecord* r = host_.record(key_);
	std::string title = r && !r->title.empty() ? r->title : session_->conversation().title();
	if (const std::string folder = folder_title(session_->cwd(), workspace_root_paths()); !folder.empty())
		title = title.empty() ? folder : folder + "  \xE2\x80\x94  " + title; // "integracao — first prompt"
	set_text(title_, title.empty() ? std::string("New session") : shorten(title, 72));
	const fs::path cwd = session_->cwd();
	std::string where = files::generic(cwd);
	if (r) {
		const fs::path root(r->repo);
		where = root.filename().string();
		if (!files::same_path(cwd, root)) {
			const std::string rel = files::relative_to(cwd, root);
			if (!rel.empty() && !rel.starts_with("..") && !rel.starts_with("/")) where += " › " + rel;
		}
	}
	const std::string id = session_->session_id();
	std::string line = id.empty() ? where : std::format("{}  ·  {}", where, id.substr(0, 8));
	if (!agent_status_.empty()) {
		const char* mark = agent_state_ == "error" ? "\xE2\x9C\x95" : agent_state_ == "done" ? "\xE2\x9C\x93" : agent_state_ == "waiting" ? "\xE2\x97\x86" : "\xE2\x97\x8F";
		line += std::format("  ·  {} {}", mark, shorten(agent_status_, 60));
	}
	set_text(cwd_label_, line);
	const auto state = session_->state();
	set_text(state_, state_text(state));
	set_class(state_, "t-emerald", state == AgentSession::State::Working);
	set_class(state_, "t-amber", state == AgentSession::State::Waiting || state == AgentSession::State::Starting);
	set_class(state_, "muted", state == AgentSession::State::Idle || state == AgentSession::State::Exited);
	// model: its display name when the CLI listed it
	std::string model = session_->model();
	for (const ModelChoice& m : session_->models()) {
		if (m.value == model || (!m.resolved.empty() && m.resolved == model && m.value != "default")) {
			model = m.label;
			break;
		}
	}
	if (model.empty()) model = session_->conversation().info().model;
	set_text(model_button_, (model.empty() ? std::string("Default model") : model) + "  ▾");
	set_text(mode_button_, mode_label(session_->permission_mode()) + "  ▾");
	const bool busy = state == AgentSession::State::Working || state == AgentSession::State::Waiting;
	set_visible(stop_button_, busy);
}

void AgentView::sync_record() {
	SessionRecord* r = host_.record(key_);
	if (!r) return;
	const std::string id = session_->session_id();
	if (!id.empty()) r->claude_id = id;
	if (r->title.empty()) r->title = session_->conversation().title();
	r->model = session_->model();
	r->mode = session_->permission_mode();
	switch (session_->state()) {
	case AgentSession::State::Working:
	case AgentSession::State::Starting: r->status = Status::Working; break;
	case AgentSession::State::Waiting: r->status = Status::Waiting; break;
	default: r->status = Status::Stopped; break;
	}
	if (r->transcript.empty() && !id.empty()) r->transcript = files::generic(projects_dir(session_->cwd()) / (id + ".jsonl"));
	r->history = false;
	if (host_.changed) host_.changed(key_);
}

void AgentView::on_root_destroyed(Rid, void* user_data) {
	auto* self = static_cast<AgentView*>(user_data);
	self->root_ = R_INVALID_ID;
	self->composer_ = R_INVALID_ID;
	const std::string key = self->key_;
	auto closed = self->host_.closed;
	// the view is dropped after the destroy has returned
	post_ui([closed, key] {
		if (closed) closed(key);
	});
}

// ---------------------------------------------------------------------------
//  Buttons and menus
// ---------------------------------------------------------------------------

void AgentView::on_clicked(Rid, void* user_data) {
	auto* b = static_cast<Binding*>(user_data);
	AgentView* self = b->self;
	switch (b->what) {
	case kSend: self->send(); break;
	case kStop: self->session_->interrupt(); break;
	case kMention:
		if (Document* doc = self->app_.docs().current(); doc && !doc->untitled()) {
			std::string rel = files::relative_to(doc->path(), self->session_->cwd());
			if (rel.empty() || rel.starts_with("..")) rel = files::generic(doc->path());
			self->insert_mention("@" + rel + " ");
		}
		break;
	case kModel: self->choose_model(); break;
	case kMode: self->choose_mode(); break;
	case kTerminal:
		if (self->host_.open_terminal) self->host_.open_terminal(self->key_);
		break;
	case kRefresh: self->refresh_changes(); break;
	case kReviewAll:
		if (SessionRecord* r = self->host_.record(self->key_)) {
			for (const ChangeGroup& g : self->groups_) {
				for (const ReviewFile& f : g.files) r->reviewed.insert(self->review_key(g, f));
			}
			if (self->host_.changed) self->host_.changed(self->key_);
			self->update_files();
		}
		break;
	case kDiffAll: self->show_all_diffs(); break;
	case kHideTests:
		hide_tests() = !hide_tests();
		save_review_settings();
		post_ui([self] { self->update_files(); });
		break;
	case kAllPlaces:
		show_all_places() = !show_all_places();
		save_review_settings();
		post_ui([self] { self->update_files(); });
		break;
	case kFileDiff: self->show_diff(b->group, b->path); break;
	// the rows are rebuilt by these: the work goes to the next frame with copies
	case kFileRevert: {
		const std::string path = b->path;
		const size_t group = b->group;
		post_ui([self, group, path] { self->revert(group, path); });
		break;
	}
	case kGroupToggle: {
		if (b->group < self->groups_.size()) {
			const std::string root = files::generic(self->groups_[b->group].root);
			if (!self->collapsed_groups_.erase(root)) self->collapsed_groups_.insert(root);
		}
		post_ui([self] { self->update_files(); });
		break;
	}
	case kGroupDiff: self->diff_group(b->group); break;
	case kGroupReview: {
		const size_t group = b->group;
		post_ui([self, group] { self->review_group(group); });
		break;
	}
	case kGroupRevert: {
		const size_t group = b->group;
		post_ui([self, group] { self->revert_group(group); });
		break;
	}
	case kGroupLink: {
		const size_t group = b->group;
		post_ui([self, group] { self->keep_group(group); });
		break;
	}
	default: break;
	}
}

void AgentView::choose_model() {
	menu_values_.clear();
	std::vector<std::string> labels;
	for (const ModelChoice& m : session_->models()) {
		menu_values_.push_back(m.value);
		labels.push_back(m.label);
	}
	if (menu_values_.empty()) {
		for (const char* m : { "default", "opus", "sonnet", "haiku" }) {
			menu_values_.emplace_back(m);
			labels.emplace_back(m);
		}
	}
	menu_is_model_ = true;
	if (menu_ != R_INVALID_ID && Rwidget_is_valid(menu_)) Rwidget_destroy(menu_);
	menu_ = Rwidget_create(R_WIDGET_MENU);
	for (size_t i = 0; i < labels.size(); ++i) {
		const Rid item = Rmenu_add_item(menu_, labels[i].c_str());
		Rmenu_item_set_checkable(item, R_TRUE);
		Rmenu_item_set_checked(item, menu_values_[i] == session_->model() ? R_TRUE : R_FALSE);
		Rmenu_item_set_clicked_callback(item, &AgentView::on_menu_item, this);
		Rwidget_set_user_handle(item, reinterpret_cast<void*>(static_cast<uintptr_t>(i + 1)));
	}
	float x = 0, y = 0, w = 0, h = 0;
	Rwidget_get_rect(model_button_, &x, &y, &w, &h);
	Rmenu_open(menu_, app_.window(), x, y + h);
}

void AgentView::choose_mode() {
	menu_values_.clear();
	menu_is_model_ = false;
	if (menu_ != R_INVALID_ID && Rwidget_is_valid(menu_)) Rwidget_destroy(menu_);
	menu_ = Rwidget_create(R_WIDGET_MENU);
	size_t i = 0;
	for (const ModeChoice& m : kModes) {
		menu_values_.emplace_back(m.value);
		const Rid item = Rmenu_add_item(menu_, m.label);
		Rmenu_item_set_checkable(item, R_TRUE);
		Rmenu_item_set_checked(item, session_->permission_mode() == m.value ? R_TRUE : R_FALSE);
		Rmenu_item_set_clicked_callback(item, &AgentView::on_menu_item, this);
		Rwidget_set_user_handle(item, reinterpret_cast<void*>(static_cast<uintptr_t>(++i)));
	}
	float x = 0, y = 0, w = 0, h = 0;
	Rwidget_get_rect(mode_button_, &x, &y, &w, &h);
	Rmenu_open(menu_, app_.window(), x, y + h);
}

void AgentView::on_menu_item(Rid item, void* user_data) {
	auto* self = static_cast<AgentView*>(user_data);
	const auto index = reinterpret_cast<uintptr_t>(Rwidget_get_user_handle(item));
	if (index == 0 || index > self->menu_values_.size()) return;
	const std::string value = self->menu_values_[index - 1];
	if (self->menu_is_model_) self->session_->set_model(value);
	else self->session_->set_permission_mode(value);
	self->sync_record();
}

// ---------------------------------------------------------------------------
//  Changes
// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------
//  Changes: every repository / worktree the session touched, and files outside git
// ---------------------------------------------------------------------------

struct AgentView::ToplevelCache {
	std::mutex mutex;
	std::unordered_map<std::string, std::string> map; // folder -> toplevel ("" none)
};

namespace {

std::string trimmed(std::string s) {
	while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
	return s;
}

// lines of an untracked file (it is all new)
// the lines of a new file: small text files only (a big or binary one keeps no count)
void count_untracked(const fs::path& root, ReviewFile& f) {
	std::string text;
	std::error_code error;
	if (fs::file_size(root / fs::path(f.path), error) >= 512u * 1024u || error || !files::read(root / fs::path(f.path), text)) return;
	if (text.find('\0') != std::string::npos) return; // binary
	f.added = static_cast<int>(std::count(text.begin(), text.end(), '\n')) + (text.empty() || text.back() == '\n' ? 0 : 1);
	f.removed = 0;
}

// the changes of a repository since `base`, limited to pathspec ("." from cwd). The three
// git commands each walk the tree: they run side by side (a big repository: ~3x faster).
std::vector<ReviewFile> changes_since(const fs::path& cwd, const fs::path& root, const std::string& base, std::string& error) {
	profile::Scope time("changes.git (worker)");
	// statuses and line counts in one walk of the tree; the new files in another, side by side
	auto untracked = std::async(std::launch::async, [&] {
		return Process::run({ "git", "--no-optional-locks", "ls-files", "--others", "--exclude-standard", "--full-name", "-z", "--", "." }, cwd);
	});
	const ProcessResult ns = Process::run({ "git", "--no-optional-locks", "diff", "--raw", "--numstat", "--no-renames", "-z", base, "--", "." }, cwd);
	const ProcessResult un = untracked.get();
	std::vector<ReviewFile> list = parse_raw_numstat(ns.out, un.out);
	// new files that are no file of this repository's own: a nested repository / worktree
	// ("worktrees/x/", its own group), dependencies and build output
	std::erase_if(list, [](const ReviewFile& f) { return f.status == '?' && skip_untracked(f.path); });
	// git lists a nested worktree as "dir/" only when it recognizes it; files under a folder with
	// a .git of its own (a worktree, a submodule, a clone) are never this repository's
	{
		std::vector<ReviewFile> fresh;
		for (auto it = list.begin(); it != list.end();) {
			if (it->status == '?') {
				fresh.push_back(std::move(*it));
				it = list.erase(it);
			} else {
				++it;
			}
		}
		drop_nested_repos(root, fresh);
		for (ReviewFile& f : fresh) list.push_back(std::move(f));
	}
	// counting new files reads them: a burst of thousands (a generated folder) is left uncounted
	size_t counted = 0;
	for (ReviewFile& f : list) {
		if (f.status == '?' && f.added < 0 && counted++ < 2000) count_untracked(root, f);
	}
	error = ns.started && ns.exit_code == 0 ? "" : (ns.err.empty() ? std::string("not a git repository") : trimmed(ns.err));
	return list;
}

} // namespace

std::vector<fs::path> AgentView::workspace_root_paths() const {
	std::vector<fs::path> roots;
	for (const WorkspaceRoot& r : app_.workspace().roots().list()) roots.push_back(r.path);
	return roots;
}

bool AgentView::in_workspace(const fs::path& root) const { return app_.workspace().roots().root_of(root) >= 0; }

std::string AgentView::review_key(const ChangeGroup& group, const ReviewFile& file) const {
	if (group.own) return file.path; // as before: relative to the session's repository
	if (group.root.empty()) return file.path;
	return files::generic(group.root / fs::path(file.path));
}

void AgentView::refresh_changes() {
	if (refreshing_) {
		refresh_again_ = true;
		return;
	}
	refreshing_ = true;
	if (!toplevels_) toplevels_ = std::make_shared<ToplevelCache>();
	const fs::path own_root = repo();
	const fs::path cwd = session_->cwd();
	const std::string own_base = base();
	const SessionRecord* record = host_.record ? host_.record(key_) : nullptr;
	const int64_t started = record ? record->started : 0;
	const int generation = ++files_generation_;
	// what the session touched: files it edited, folders its commands ran in
	const fs::path home = files::home();
	std::vector<TouchedPath> touched;
	auto edits = std::make_shared<std::unordered_map<std::string, int>>(); // absolute '/' path -> times edited
	for (const auto& [path, n] : session_->conversation().edited()) {
		const fs::path p = normalize_tool_path(path, cwd, home);
		(*edits)[files::generic(p)] += n;
		touched.push_back({ p, false });
	}
	for (const std::string& dir : session_->conversation().touched_dirs()) touched.push_back({ normalize_tool_path(dir, cwd, home), true });
	std::weak_ptr<bool> alive = alive_;
	auto cache = toplevels_;
	const std::vector<std::string> candidates = app_.config().review_base_branches;
	const bool recorded_base = record && !record->base_rev.empty() && record->base_rev != "HEAD";
	run_async([this, alive, own_root, cwd, own_base, started, generation, touched, edits, cache, candidates, recorded_base] {
		profile::Scope total_time("changes.refresh (worker)");
		auto groups = std::make_shared<std::vector<ChangeGroup>>();
		// a base that exists: the recorded one, else where HEAD was when the session started,
		// else HEAD, else the empty tree (a repository with no commit yet)
		auto usable_base = [&](const fs::path& root, std::string base) {
			auto exists = [&](const std::string& rev) {
				const ProcessResult r = Process::run({ "git", "rev-parse", "--verify", "-q", rev + "^{commit}" }, root);
				return r.started && r.exit_code == 0;
			};
			// "HEAD" is no recorded base: it moves with every commit (a commit would hide the work)
			if (!base.empty() && base != "HEAD" && exists(base)) return base;
			if (started > 0) {
				std::string before = trimmed(Process::run({ "git", "rev-list", "-1", std::format("--before=@{}", started), "HEAD" }, root).out);
				if (!before.empty()) return before;
			}
			if (exists("HEAD")) return std::string("HEAD");
			return std::string("4b825dc642cb6eb9a060e54bf8d69288fbee4904"); // git's empty tree
		};
		// the session's own repository, limited to its folder (a project of a monorepo). A folder
		// that is no repository (Claude started in ~/dev, above several repos) has none: what it
		// touched is grouped by repository below. (git diff outside a repository compares paths
		// instead: "Could not access 'HEAD'".)
		// a place is a folder with a .git of its own; the home folder (a dotfiles repository) and a
		// drive's root never are, even when git says they are the top of a repository
		const fs::path home_dir = files::home();
		// one rule for every place (claude::place_rule): a .git of its own, the top of a work tree,
		// not home nor a drive, no mere folder of other checkouts
		auto place_of = [&](const fs::path& dir) { return place_of_dir(dir, home_dir); };
		// a folder makes a repository a place only when it is a part of it (tracked at HEAD):
		// a "worktrees" folder that just lies under some repository is not
		auto dir_counts = [&](const fs::path& root, const fs::path& dir) {
			if (files::same_path(root, dir)) return true;
			std::string rel = files::relative_to(dir, root);
			if (rel.empty() || rel.starts_with("..")) return false;
			const ProcessResult r = Process::run({ "git", "rev-parse", "--verify", "-q", "HEAD:" + rel }, root);
			return r.started && r.exit_code == 0;
		};
		fs::path own_top = place_of(cwd);
		if (!own_top.empty() && !dir_counts(own_top, cwd)) own_top.clear(); // the session runs above its repositories
		if (!own_top.empty()) {
			ChangeGroup own;
			own.root = own_top;
			own.own = true;
			// a base recorded when the session started here; else the branch against its base branch
			if (!recorded_base) {
				const ReviewBase rb = choose_review_base(own_top, candidates);
				if (!rb.commit.empty()) {
					own.base = rb.commit;
					own.base_label = rb.label;
				}
			}
			if (own.base.empty()) own.base = usable_base(own_top, own_base);
			own.name = own_top.filename().string();
			own.repo = own.name;
			own.files = changes_since(cwd, own_top, own.base, own.error);
			{
				const std::string heads = Process::run({ "git", "rev-parse", "--abbrev-ref", "HEAD", "HEAD" }, own_top).out;
				const size_t nl = heads.find('\n');
				own.branch = trimmed(heads.substr(0, nl));
				own.head = nl == std::string::npos ? std::string() : trimmed(heads.substr(nl + 1)).substr(0, 7);
			}
			{
				// a worktree (its git folder is not the common one): "api ⎇ CLOUD-48434-integracao"
				const std::string dirs = Process::run({ "git", "rev-parse", "--absolute-git-dir", "--git-common-dir" }, own_top).out;
				const size_t nl = dirs.find('\n');
				const std::string git_dir = trimmed(dirs.substr(0, nl));
				const std::string common = nl == std::string::npos ? std::string() : trimmed(dirs.substr(nl + 1));
				std::error_code error;
				const fs::path common_abs = fs::weakly_canonical(fs::path(common).is_relative() ? own_top / common : fs::path(common), error);
				own.worktree = !git_dir.empty() && !common.empty() && !files::same_path(fs::weakly_canonical(git_dir, error), common_abs);
				if (own.worktree) {
					own.repo = common_abs.parent_path().filename().string();
					own.name = own.repo + " \xE2\x8E\x87 " + own_top.filename().string();
				}
			}
			for (ReviewFile& f : own.files) {
				if (const auto it = edits->find(files::generic(own_top / fs::path(f.path))); it != edits->end()) f.claude_edits = it->second;
			}
			groups->push_back(std::move(own));
		}
		(void)own_root;
		// the rest: other repositories, worktrees, files outside git
		auto resolve = [&](const fs::path& dir) {
			const std::string key = files::generic(dir);
			{
				std::lock_guard lock(cache->mutex);
				if (const auto it = cache->map.find(key); it != cache->map.end()) return fs::path(it->second);
			}
			const fs::path root = place_of(dir);
			std::lock_guard lock(cache->mutex);
			cache->map[key] = files::generic(root);
			return root;
		};
		// the session's own repository shows at once; the others follow (they may be big)
		auto sort_claude_first = [](ChangeGroup& g) {
			std::stable_sort(g.files.begin(), g.files.end(), [](const ReviewFile& a, const ReviewFile& b) { return (a.claude_edits > 0) > (b.claude_edits > 0); });
		};
		const auto touched_groups = group_by_root(touched, resolve, dir_counts);
		const bool more = std::any_of(touched_groups.begin(), touched_groups.end(), [&](const TouchedGroup& t) {
			return t.root.empty() || own_top.empty() || !files::same_path(t.root, own_top);
		});
		if (more && !groups->empty()) {
			auto first = std::make_shared<std::vector<ChangeGroup>>(*groups);
			for (ChangeGroup& g : *first) sort_claude_first(g);
			post_ui([this, alive, generation, first] {
				const auto a = alive.lock();
				if (!a || !*a || generation != files_generation_) return;
				groups_ = std::move(*first);
				update_files();
			});
		}
		// every other repository / worktree side by side: each one is a few git commands
		std::vector<std::future<ChangeGroup>> pending;
		for (const TouchedGroup& t : touched_groups) {
			if (!t.root.empty() && !own_top.empty() && files::same_path(t.root, own_top)) continue; // the group above
			pending.push_back(std::async(std::launch::async, [&, t] {
				ChangeGroup g;
				g.root = t.root;
				if (t.root.empty()) {
					g.name = "Outside git";
					for (const fs::path& p : t.files) {
						ReviewFile f;
						f.path = files::generic(p);
						f.status = 'M';
						if (const auto it = edits->find(f.path); it != edits->end()) f.claude_edits = it->second;
						g.files.push_back(std::move(f));
					}
					return g;
				}
				// where HEAD was when the session started (a branch made during it: its branch point)
				// the branch against the newest merge-base with its base branches (develop, release/*...):
				// what was committed on it shows too, not only what is not committed yet
				const ReviewBase rb = choose_review_base(t.root, candidates);
				g.base = rb.commit.empty() ? usable_base(t.root, std::string()) : rb.commit;
				g.base_label = rb.label;
				{
					const std::string heads = Process::run({ "git", "rev-parse", "--abbrev-ref", "HEAD", "HEAD" }, t.root).out;
					const size_t hl = heads.find('\n');
					g.branch = trimmed(heads.substr(0, hl));
					g.head = hl == std::string::npos ? std::string() : trimmed(heads.substr(hl + 1)).substr(0, 7);
				}
				// a worktree: its git folder is not the repository's common one
				const std::string dirs = Process::run({ "git", "rev-parse", "--absolute-git-dir", "--git-common-dir" }, t.root).out;
				const size_t nl = dirs.find('\n');
				const std::string git_dir = trimmed(dirs.substr(0, nl));
				const std::string common = nl == std::string::npos ? std::string() : trimmed(dirs.substr(nl + 1));
				std::error_code error;
				const fs::path common_abs = fs::weakly_canonical(fs::path(common).is_relative() ? t.root / common : fs::path(common), error);
				g.worktree = !git_dir.empty() && !common.empty() && !files::same_path(fs::weakly_canonical(git_dir, error), common_abs);
				g.repo = g.worktree ? common_abs.parent_path().filename().string() : t.root.filename().string();
				g.name = g.worktree ? g.repo + " \xE2\x8E\x87 " + t.root.filename().string() : g.repo; // "git-crab ⎇ main-logs"
				g.files = changes_since(t.root, t.root, g.base, g.error);
				for (ReviewFile& f : g.files) {
					if (const auto it = edits->find(files::generic(t.root / fs::path(f.path))); it != edits->end()) f.claude_edits = it->second;
				}
				return g;
			}));
		}
		for (auto& f : pending) groups->push_back(f.get());
		for (ChangeGroup& g : *groups) sort_claude_first(g); // Claude's files first, then the rest
		post_ui([this, alive, generation, groups] {
			const auto a = alive.lock();
			if (!a || !*a) return;
			refreshing_ = false;
			if (generation == files_generation_) {
				groups_ = std::move(*groups);
				update_link_roots();
				update_files();
				update_tab_title();
				if (host_.groups_changed) host_.groups_changed(key_); // the sidebar's WORKING ON tree
			}
			if (std::exchange(refresh_again_, false)) refresh_changes();
		});
	});
}

void AgentView::refit() {
	if (!valid() || files_ == R_INVALID_ID || groups_.empty()) return;
	float x = 0, y = 0, w = 0, h = 0;
	Rwidget_get_rect(files_, &x, &y, &w, &h);
	if (w > 0 && std::fabs(w - fitted_width_) > 4.0f) {
		fitted_width_ = w;
		update_files();
	}
}

void AgentView::update_link_roots() {
	if (!chat_) return;
	// where relative paths in Claude's text are looked for: its folder, its repository,
	// every root of the workspace (linked repositories and worktrees included)
	std::vector<fs::path> roots = { session_->cwd(), repo() };
	for (const WorkspaceRoot& r : app_.workspace().roots().list()) roots.push_back(r.path);
	for (const ChangeGroup& g : groups_) {
		if (!g.root.empty()) roots.push_back(g.root);
	}
	chat_->set_link_roots(std::move(roots));
	// the composer's @mentions offer what the session works in outside the workspace
	if (mentions_) {
		std::vector<fs::path> extra;
		for (const ChangeGroup& g : groups_) {
			if (!g.root.empty() && !g.own && !in_workspace(g.root)) extra.push_back(g.root);
		}
		mentions_->set_extra_roots(std::move(extra));
	}
}

void AgentView::keep_group(size_t index) {
	if (index >= groups_.size() || groups_[index].root.empty() || in_workspace(groups_[index].root)) return;
	app_.workspace().add_folder(groups_[index].root);
	update_files();
}

void AgentView::update_files() {
	if (!valid() || files_ == R_INVALID_ID) return;
	Rwidget_clear_children(files_);
	file_bindings_.clear();
	const SessionRecord* r = host_.record(key_);
	int reviewed = 0, added = 0, removed = 0, by_claude = 0;
	size_t total = 0;
	constexpr size_t kMaxRows = 300; // a widget row each: past that, the counts and "Diff all"
	size_t shown = 0;
	// every group has its header: its branch names it (a lone own repository too)
	const bool headers = !groups_.empty();
	auto bind_button = [this](Rid row, const char* name, int what, size_t group, const std::string& path) {
		const Rid button = Rwidget_find(row, name);
		if (button == R_INVALID_ID) return;
		file_bindings_.push_back({ this, what, path, group });
		Rbutton_set_clicked_callback(button, &AgentView::on_clicked, &file_bindings_.back());
	};
	const bool skip_tests = hide_tests();
	set_class(tests_button_, "active", skip_tests);
	size_t tests_hidden = 0;
	auto hidden = [&](const ReviewFile& f) { return skip_tests && is_test_path(f.path); };
	// a panel item selected elsewhere narrows the groups to its folders
	auto under = [](const std::string& path, const std::string& dir) {
		return path.size() >= dir.size() && files::same_path(fs::path(path.substr(0, dir.size())), fs::path(dir)) &&
			(path.size() == dir.size() || path[dir.size()] == '/');
	};
	auto in_scope = [&](const ChangeGroup& g) {
		if (scope_filter_.empty()) return true;
		for (const fs::path& scope : scope_filter_) {
			const std::string sp = files::generic(scope);
			if (!g.root.empty()) {
				const std::string root = files::generic(g.root);
				if (under(sp, root) || under(root, sp)) return true;
			} else {
				for (const ReviewFile& f : g.files) {
					if (under(f.path, sp)) return true;
				}
			}
		}
		return false;
	};
	size_t scoped_out = 0;
	// one place at a time unless "all": the one picked in PLACES, else the session's own, else the first
	const bool all = show_all_places() || !scope_filter_.empty();
	set_class(all_button_, "active", show_all_places());
	const size_t picked = all ? groups_.size() : picked_group();
	size_t other_places = 0;
	for (size_t gi = 0; gi < groups_.size(); ++gi) {
		const ChangeGroup& g = groups_[gi];
		if (g.files.empty() && !g.own && g.root.empty()) continue;
		if (!all && gi != picked) {
			++other_places;
			continue;
		}
		if (!in_scope(g)) {
			++scoped_out;
			continue;
		}
		const bool collapsed = collapsed_groups_.count(files::generic(g.root)) > 0;
		int g_added = 0, g_removed = 0;
		for (const ReviewFile& f : g.files) {
			if (hidden(f)) continue;
			g_added += std::max(0, f.added);
			g_removed += std::max(0, f.removed);
		}
		if (headers) {
			const bool outside = g.root.empty();
			const bool linkable = !outside && !g.own && !in_workspace(g.root);
			const std::string tip = outside ? std::string("Files Claude edited outside any git repository: click one to open it")
				: files::generic(g.root) + (!g.base_label.empty() ? "\nvs " + g.base_label : g.base.empty() ? std::string() : "\nsince " + g.base.substr(0, 10));
			// the branch names the place; under it "<repo> · worktree · vs origin/develop"; counts on the right
			PlaceLabel label = outside ? PlaceLabel{ "Outside git", "files outside any repository", false }
				: place_label(g.branch, g.head, g.repo.empty() ? g.name : g.repo, g.worktree, g.base_label, 30);
			// the second line fitted to the pane: the base is never cut, the repository's name shrinks first
			if (!outside) {
				float fx = 0, fy = 0, fw = 0, fh = 0;
				Rwidget_get_rect(files_, &fx, &fy, &fw, &fh);
				label.detail = fit_place_detail(g.repo.empty() ? g.name : g.repo, g.worktree, g.base_label, fw > 0 ? std::max(60.0f, fw - 40.0f) : 220.0f,
					[](std::string_view text) {
						float w = 0, h = 0;
						Rfont_measure_text(Rfont_get_default(), 10.0f, std::string(text).c_str(), &w, &h);
						return w;
					});
			}
			const auto [g_reviewed, g_total] = reviewed_of(gi);
			const std::string xml = std::format(
				// line 1 the branch (the whole width), line 2 where it is, line 3 counts and actions
				R"(<VBox Spacing="0" Slot.Padding="2,8,2,2">
					<HBox Spacing="4">
						<Button Name="toggle" Style="Flat" Slot.Fill="1" Tooltip="{}"><Label Class="section">{} {}</Label></Button>
						<Border Class="chip-cyan" Padding="5,0" Slot.VAlign="Center" Visibility="{}"><Label Class="t-cyan" FontSize="9">principal</Label></Border>
					</HBox>
					<Label Class="dim" FontSize="10" Slot.Padding="22,0,8,0">{}</Label>
					<HBox Spacing="2" Slot.Padding="22,0,0,0">
						<Label Class="dim" FontSize="10" Slot.VAlign="Center">{}</Label>
						<Label Class="dim" FontSize="10" Slot.VAlign="Center" Slot.Padding="6,0,0,0">{}</Label>
						<Spacer Slot.Fill="1"/>
						<Button Name="link" Style="Flat" Tooltip="Keep in Workspace: a folder of the explorer, search and quick open" Visibility="{}">Keep</Button>
						<Button Name="diff" Style="Flat" Tooltip="Diff of this group" Visibility="{}">Δ</Button>
						<Button Name="review" Style="Flat" Tooltip="Mark this group reviewed">✓</Button>
						<Button Name="revert" Style="Flat" Tooltip="Revert this group to how it was when the session started" Visibility="{}">↺</Button>
					</HBox>
				</VBox>)",
				xml_escape(tip), collapsed ? "▸" : "▾", xml_escape(label.title), !outside && label.main_checkout ? "Visible" : "Collapsed",
				xml_escape(shorten(label.detail, 60)),
				outside ? std::format("{} file{}", g.files.size(), g.files.size() == 1 ? "" : "s") : std::format("+{} −{}", g_added, g_removed),
				std::format("{}/{} reviewed", g_reviewed, g_total),
				linkable ? "Visible" : "Collapsed", outside ? "Collapsed" : "Visible", outside || g.files.empty() ? "Collapsed" : "Visible");
			if (const Rid header = Rwidget_create_from_xml(xml.c_str(), xml.size()); header != R_INVALID_ID) {
				Rwidget_add_child(files_, header);
				bind_button(header, "toggle", kGroupToggle, gi, {});
				bind_button(header, "link", kGroupLink, gi, {});
				bind_button(header, "diff", kGroupDiff, gi, {});
				bind_button(header, "review", kGroupReview, gi, {});
				bind_button(header, "revert", kGroupRevert, gi, {});
			}
			if (!g.error.empty() && !outside) {
				const std::string err = std::format(R"(<Label Class="dim" FontSize="10" Slot.Padding="10,0">{}</Label>)", xml_escape(shorten(g.error, 120)));
				if (const Rid label = Rwidget_create_from_xml(err.c_str(), err.size()); label != R_INVALID_ID) Rwidget_add_child(files_, label);
			}
		}
		for (const ReviewFile& f : g.files) {
			if (hidden(f)) {
				++tests_hidden;
				continue;
			}
			++total;
			const bool done = r && r->reviewed.count(review_key(g, f));
			reviewed += done ? 1 : 0;
			added += std::max(0, f.added);
			removed += std::max(0, f.removed);
			by_claude += f.claude_edits > 0 ? 1 : 0;
			if (collapsed || ++shown > kMaxRows) continue;
			const bool outside = g.root.empty();
			const char letter = outside ? '~' : f.status == '?' ? 'U' : f.status;
			const char* color = outside ? "t-cyan" : f.status == 'A' || f.status == '?' ? "t-emerald" : f.status == 'D' ? "t-red" : "t-amber";
			const std::string name = fs::path(f.path).filename().string();
			const std::string counts = outside ? std::string() : f.added < 0 ? std::string("bin") : std::format("+{}", f.added);
			const std::string tip = outside ? f.path + "\nclick: open (outside git: no diff)" : f.path + "\nclick: diff since the session started";
			const std::string xml = std::format(
				R"(<HBox Spacing="4" Slot.Padding="{},1,4,1">
					<Checkbox Name="reviewed" Checked="{}" Slot.VAlign="Center" Tooltip="Reviewed"/>
					<Label Class="{}" FontSize="11" Slot.VAlign="Center" MinWidth="12">{}</Label>
					<Button Name="open" Style="Flat" Slot.Fill="1" Tooltip="{}"><Label Opacity="{}">{}</Label></Button>
					<Label Class="t-violet" FontSize="10" Slot.VAlign="Center">{}</Label>
					<Label Class="t-emerald" FontSize="10" Slot.VAlign="Center">{}</Label>
					<Label Class="t-red" FontSize="10" Slot.VAlign="Center">{}</Label>
					<Button Name="revert" Style="Flat" Tooltip="Revert this file to how it was when the session started" Visibility="{}">↺</Button>
				</HBox>)",
				headers ? 12 : 4, done ? "true" : "false", color, letter, xml_escape(tip), done ? "0.5" : "1",
				xml_escape(shorten(name, 26)), f.claude_edits ? std::format("✦{}", f.claude_edits) : "", counts,
				f.removed > 0 ? std::format("−{}", f.removed) : "", outside ? "Collapsed" : "Visible");
			const Rid row = Rwidget_create_from_xml(xml.c_str(), xml.size());
			if (row == R_INVALID_ID) continue;
			Rwidget_add_child(files_, row);
			bind_button(row, "open", kFileDiff, gi, f.path);
			bind_button(row, "revert", kFileRevert, gi, f.path);
			Binding* reviewed_binding = &file_bindings_.emplace_back(Binding{ this, -1, review_key(g, f), gi });
			Rcheckbox_set_changed_callback(Rwidget_find(row, "reviewed"), [](Rid, int checked, void* user_data) {
				auto* b = static_cast<Binding*>(user_data);
				AgentView* self = b->self;
				if (SessionRecord* rec = self->host_.record(self->key_)) {
					if (checked) rec->reviewed.insert(b->path);
					else rec->reviewed.erase(b->path);
					if (self->host_.changed) self->host_.changed(self->key_);
				}
				post_ui([self] { self->update_files(); });
			}, reviewed_binding);
		}
	}
	if (shown > kMaxRows) {
		const std::string more = std::format(R"(<Label Class="dim" Slot.Padding="8,4">… and {} more (Diff all shows every one)</Label>)", shown - kMaxRows);
		if (const Rid label = Rwidget_create_from_xml(more.c_str(), more.size()); label != R_INVALID_ID) Rwidget_add_child(files_, label);
	}
	set_text(files_count_, std::to_string(total));
	const std::string own_error = !groups_.empty() && groups_.front().own ? groups_.front().error : std::string();
	if (total == 0 && !own_error.empty()) set_text(files_stats_, "Cannot read the changes: " + shorten(own_error, 200));
	else
		set_text(files_stats_, total == 0 ? std::string("No change since the session started")
			: std::format("+{} −{} · {} by Claude · {}/{} reviewed{}{}", added, removed, by_claude, reviewed, total,
				groups_.size() > 1 ? std::format(" · {} places", groups_.size()) : std::string(),
				tests_hidden ? std::format(" · {} test{} hidden", tests_hidden, tests_hidden == 1 ? "" : "s") : std::string()));
	if (!all && other_places > 0) {
		const char* text = Rlabel_get_text(files_stats_);
		set_text(files_stats_, std::string(text ? text : "") + std::format(" · {} other place{} (All shows them)", other_places, other_places == 1 ? "" : "s"));
	}
	if (!scope_filter_.empty())
		set_text(files_stats_, std::format("Only the selected panel item's folders ({} other place{} hidden) · ", scoped_out, scoped_out == 1 ? "" : "s") +
			std::string(Rlabel_get_text(files_stats_) ? Rlabel_get_text(files_stats_) : ""));
}

size_t AgentView::picked_group() const {
	for (size_t gi = 0; gi < groups_.size(); ++gi) {
		const ChangeGroup& g = groups_[gi];
		if (selected_outside_ ? g.root.empty() : (!selected_place_.empty() && !g.root.empty() && files::same_path(g.root, selected_place_))) return gi;
	}
	for (size_t gi = 0; gi < groups_.size(); ++gi) {
		if (groups_[gi].own) return gi;
	}
	return 0;
}

void AgentView::select_place(const fs::path& root, bool outside) {
	if (files::same_path(root, selected_place_) && outside == selected_outside_) return;
	selected_place_ = root;
	selected_outside_ = outside;
	update_files();
}

std::pair<int, int> AgentView::reviewed_of(size_t group) const {
	if (group >= groups_.size()) return { 0, 0 };
	const SessionRecord* r = host_.record ? host_.record(key_) : nullptr;
	const ChangeGroup& g = groups_[group];
	int reviewed = 0, total = 0;
	for (const ReviewFile& f : g.files) {
		if (hide_tests() && is_test_path(f.path)) continue;
		++total;
		if (r && r->reviewed.count(review_key(g, f))) ++reviewed;
	}
	return { reviewed, total };
}

// the tab's name: the branch of the place it runs in; else the folder (not a workspace root) or the prompt
std::string AgentView::tab_title() const {
	for (const ChangeGroup& g : groups_) {
		if (g.own && !g.root.empty()) return place_label(g.branch, g.head, g.repo, g.worktree, g.base_label, 28).title;
	}
	const SessionRecord* r = host_.record ? host_.record(key_) : nullptr;
	std::string title = folder_title(session_->cwd(), workspace_root_paths());
	if (title.empty()) title = r && !r->title.empty() ? r->title : session_->conversation().title();
	if (title.empty()) title = "Claude";
	if (title.size() > 28) {
		size_t cut = 26;
		while (cut > 0 && (static_cast<unsigned char>(title[cut]) & 0xC0) == 0x80) --cut;
		title = title.substr(0, cut) + "…";
	}
	return title;
}

void AgentView::update_tab_title() {
	if (!valid()) return;
	const DocumentManager& docs = app_.docs();
	for (int i = 0; i < DocumentManager::kPanes; ++i) {
		if (Rtab_view_find_tab(docs.pane(i).tabs, root_) >= 0) Rtab_view_set_tab_title(docs.pane(i).tabs, root_, ("✦ " + tab_title()).c_str());
	}
}

void AgentView::set_scope_filter(std::vector<fs::path> scope) {
	if (scope == scope_filter_) return;
	scope_filter_ = std::move(scope);
	update_files();
}

void AgentView::show_diff(size_t group, const std::string& path) {
	if (group >= groups_.size()) return;
	const ChangeGroup& g = groups_[group];
	const auto it = std::find_if(g.files.begin(), g.files.end(), [&](const ReviewFile& f) { return f.path == path; });
	if (it == g.files.end()) return;
	if (g.root.empty()) {
		app_.docs().open(fs::path(path)); // outside git: the file itself
		return;
	}
	const bool untracked = it->status == '?';
	const fs::path root = g.root;
	const std::string from = g.base;
	const std::string key = "claude:" + key_ + ":" + files::generic(root / fs::path(path));
	const std::string title = "Δ " + fs::path(path).filename().string() + " ✦";
	std::weak_ptr<bool> alive = alive_;
	run_async([this, alive, root, from, path, untracked, key, title] {
		const ProcessResult diff = untracked ? Process::run({ "git", "diff", "--no-color", "--no-index", "--", "/dev/null", path }, root)
											 : Process::run({ "git", "diff", "--no-color", from, "--", path }, root);
		auto text = std::make_shared<std::string>(diff.out);
		post_ui([this, alive, text, key, title, root] {
			const auto a = alive.lock();
			if (!a || !*a) return;
			if (text->empty()) {
				app_.status("No difference any more.");
				return;
			}
			std::weak_ptr<bool> still = alive_;
			app_.git().diffs().show(key, title, *text, root, [this, still, root](const fs::path& file) {
				if (const auto s = still.lock(); s && *s) mark_file_reviewed(root, file);
			});
		});
	});
}

// a file reviewed from a diff's context menu (Mark File Reviewed)
void AgentView::mark_file_reviewed(const fs::path& root, const fs::path& file) {
	SessionRecord* r = host_.record ? host_.record(key_) : nullptr;
	if (!r) return;
	for (const ChangeGroup& g : groups_) {
		if (g.root.empty() || !files::same_path(g.root, root)) continue;
		const std::string relative = files::relative_to(file, g.root);
		for (const ReviewFile& f : g.files) {
			if (f.path == relative) r->reviewed.insert(review_key(g, f));
		}
	}
	if (host_.changed) host_.changed(key_);
	update_files();
	app_.status("Reviewed {}", file.filename().string());
}

void AgentView::diff_group(size_t index) {
	if (index >= groups_.size() || groups_[index].root.empty()) return;
	const ChangeGroup& g = groups_[index];
	std::vector<std::string> untracked;
	for (const ReviewFile& f : g.files) {
		if (f.status == '?' && untracked.size() < 60) untracked.push_back(f.path);
	}
	const fs::path where = g.own ? session_->cwd() : g.root;
	const fs::path root = g.root;
	const std::string from = g.base;
	const std::string key = "claude:" + key_ + ":*" + files::generic(root);
	const std::string title = "Δ Claude · " + shorten(g.name, 30);
	std::weak_ptr<bool> alive = alive_;
	run_async([this, alive, where, root, from, untracked, key, title] {
		auto text = std::make_shared<std::string>(Process::run({ "git", "diff", "--no-color", from, "--", "." }, where).out);
		for (const std::string& path : untracked) *text += Process::run({ "git", "diff", "--no-color", "--no-index", "--", "/dev/null", path }, root).out;
		post_ui([this, alive, text, key, title, root] {
			const auto a = alive.lock();
			if (!a || !*a) return;
			if (text->empty()) {
				app_.status("No change since the session started.");
				return;
			}
			std::weak_ptr<bool> still = alive_;
			app_.git().diffs().show(key, title, *text, root, [this, still, root](const fs::path& file) {
				if (const auto s = still.lock(); s && *s) mark_file_reviewed(root, file);
			});
		});
	});
}

void AgentView::show_all_diffs() {
	// one diff per repository: the session's own first
	for (size_t i = 0; i < groups_.size(); ++i) {
		if (!groups_[i].root.empty() && !groups_[i].files.empty()) diff_group(i);
	}
	if (groups_.empty() || std::all_of(groups_.begin(), groups_.end(), [](const ChangeGroup& g) { return g.files.empty(); }))
		app_.status("No change since the session started.");
}

void AgentView::review_group(size_t index) {
	if (index >= groups_.size()) return;
	if (SessionRecord* r = host_.record(key_)) {
		for (const ReviewFile& f : groups_[index].files) r->reviewed.insert(review_key(groups_[index], f));
		if (host_.changed) host_.changed(key_);
		update_files();
	}
}

void AgentView::revert(size_t group, const std::string& path) {
	if (group >= groups_.size() || groups_[group].root.empty()) return;
	const ChangeGroup& g = groups_[group];
	const auto it = std::find_if(g.files.begin(), g.files.end(), [&](const ReviewFile& f) { return f.path == path; });
	if (it == g.files.end()) return;
	const char status = it->status;
	const bool created = status == '?' || status == 'A';
	const std::string where = g.own ? std::string() : std::format(" (in {})", g.name);
	if (!confirm(app_.window(), "Revert file",
			created ? std::format("Delete {}{}? It did not exist when the session started.", path, where)
					: std::format("Revert {}{} to how it was when the session started? Its changes are lost.", path, where)))
		return;
	const fs::path root = g.root;
	const std::string from = g.base;
	std::weak_ptr<bool> alive = alive_;
	run_async([this, alive, root, from, path, created] {
		std::string error;
		if (created) {
			std::error_code ec;
			fs::remove(root / fs::path(path), ec);
			if (ec) error = ec.message();
		} else {
			const ProcessResult r = Process::run({ "git", "checkout", from, "--", path }, root);
			if (r.exit_code != 0) error = r.err.empty() ? "git checkout failed" : r.err;
		}
		post_ui([this, alive, path, error] {
			const auto a = alive.lock();
			if (!a || !*a) return;
			if (!error.empty()) app_.status("Cannot revert {}: {}", path, error);
			else app_.status("Reverted {}", path);
			app_.docs().reload_changed();
			app_.git().refresh();
			refresh_changes();
		});
	});
}

void AgentView::revert_group(size_t index) {
	if (index >= groups_.size() || groups_[index].root.empty() || groups_[index].files.empty()) return;
	const ChangeGroup& g = groups_[index];
	if (!confirm(app_.window(), "Revert changes",
			std::format("Revert the {} file{} the session changed in {}{}? New files are deleted; nothing outside {} is touched.", g.files.size(),
				g.files.size() == 1 ? "" : "s", g.name, g.worktree ? " (a worktree)" : "", files::generic(g.root))))
		return;
	const fs::path root = g.root;
	const std::string from = g.base;
	std::vector<std::string> tracked, created;
	for (const ReviewFile& f : g.files) (f.status == '?' || f.status == 'A' ? created : tracked).push_back(f.path);
	std::weak_ptr<bool> alive = alive_;
	run_async([this, alive, root, from, tracked, created] {
		std::string error;
		if (!tracked.empty()) {
			std::vector<std::string> args = { "git", "checkout", from, "--" };
			args.insert(args.end(), tracked.begin(), tracked.end());
			const ProcessResult r = Process::run(args, root);
			if (r.exit_code != 0) error = r.err.empty() ? "git checkout failed" : r.err;
		}
		for (const std::string& path : created) {
			std::error_code ec;
			fs::remove(root / fs::path(path), ec);
		}
		post_ui([this, alive, error, root] {
			const auto a = alive.lock();
			if (!a || !*a) return;
			if (!error.empty()) app_.status("Cannot revert: {}", error);
			else app_.status("Reverted the session's changes in {}", files::generic(root));
			app_.docs().reload_changed();
			app_.git().refresh();
			refresh_changes();
		});
	});
}

} // namespace ed::claude
