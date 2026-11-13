#include "claude/agent_view.hpp"

#include "app/editor_app.hpp"
#include "claude/mention_picker.hpp"
#include "core/files.hpp"
#include "core/process.hpp"
#include "core/raven.hpp"
#include "core/ui_kit.hpp"
#include "editor/document_manager.hpp"
#include "git/diff_view.hpp"
#include "git/git.hpp"
#include "workspace/workspace.hpp"

#include <algorithm>
#include <format>
#include <unordered_map>

namespace ed::claude {

namespace {

enum Button { kSend, kStop, kMention, kModel, kMode, kTerminal, kRefresh, kReviewAll, kDiffAll, kFileDiff, kFileRevert };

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
	refresh_changes();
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
	chat_->set_link_roots({ session_->cwd(), repo(), app_.workspace().folder() });
	chat_->on_open_location = [this](const fs::path& path, int line, int column, bool other_pane) {
		DocumentManager& docs = app_.docs();
		if (other_pane) {
			if (!docs.split_visible()) docs.toggle_split();
			docs.focus_pane(1 - docs.active_pane());
		}
		docs.open_at(path, { std::max(0, line - 1), std::max(0, column - 1) });
	};

	composer_ = Rtext_editor_create(nullptr);
	Rtext_editor_set_line_numbers(composer_, R_FALSE);
	Rtext_editor_set_word_wrap(composer_, R_TRUE);
	Rtext_editor_set_completion(composer_, R_FALSE);
	Rtext_editor_set_auto_pairs(composer_, R_FALSE);
	Rtext_editor_set_font(composer_, Rfont_get_default(), app_.config().font_size + 1.0f);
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
}

void AgentView::detach() {
	if (!valid()) return;
	const DocumentManager& docs = app_.docs();
	for (int i = 0; i < DocumentManager::kPanes; ++i) {
		if (Rtab_view_find_tab(docs.pane(i).tabs, root_) >= 0) Rwidget_remove_child(docs.pane(i).tabs, root_);
	}
}

void AgentView::show() {
	if (!valid()) return;
	const DocumentManager& docs = app_.docs();
	Rid tabs = R_INVALID_ID;
	for (int i = 0; i < DocumentManager::kPanes; ++i) {
		if (Rtab_view_find_tab(docs.pane(i).tabs, root_) >= 0) tabs = docs.pane(i).tabs;
	}
	const SessionRecord* r = host_.record(key_);
	std::string title = r && !r->title.empty() ? r->title : session_->conversation().title();
	if (title.empty()) title = "Claude";
	if (title.size() > 28) {
		size_t cut = 26;
		while (cut > 0 && (static_cast<unsigned char>(title[cut]) & 0xC0) == 0x80) --cut;
		title = title.substr(0, cut) + "…";
	}
	title = "✦ " + title;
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

void AgentView::update_header() {
	if (!valid()) return;
	const SessionRecord* r = host_.record(key_);
	std::string title = r && !r->title.empty() ? r->title : session_->conversation().title();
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
	set_text(cwd_label_, id.empty() ? where : std::format("{}  ·  {}", where, id.substr(0, 8)));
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
			for (const ReviewFile& f : self->files_list_) r->reviewed.insert(f.path);
			if (self->host_.changed) self->host_.changed(self->key_);
			self->update_files();
		}
		break;
	case kDiffAll: self->show_all_diffs(); break;
	case kFileDiff: self->show_diff(b->path); break;
	case kFileRevert: {
		const std::string path = b->path; // the rows are rebuilt
		post_ui([self, path] { self->revert(path); });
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

void AgentView::refresh_changes() {
	if (refreshing_) {
		refresh_again_ = true;
		return;
	}
	refreshing_ = true;
	const fs::path root = repo();
	const fs::path cwd = session_->cwd();
	const std::string from = base();
	const int generation = ++files_generation_;
	// what Claude wrote, by path relative to the repository
	auto edits = std::make_shared<std::unordered_map<std::string, int>>();
	for (const auto& [path, n] : session_->conversation().edited()) {
		fs::path p(path);
		if (p.is_relative()) p = cwd / p;
		(*edits)[files::relative_to(p, root)] += n;
	}
	std::weak_ptr<bool> alive = alive_;
	run_async([this, alive, root, cwd, from, generation, edits] {
		// limited to the session's folder (a project of a monorepo); paths stay relative to the repository
		const ProcessResult ns = Process::run({ "git", "diff", "--name-status", "--no-renames", "-z", from, "--", "." }, cwd);
		const ProcessResult un = Process::run({ "git", "ls-files", "--others", "--exclude-standard", "--full-name", "-z", "--", "." }, cwd);
		const ProcessResult nu = Process::run({ "git", "diff", "--numstat", "--no-renames", "-z", from, "--", "." }, cwd);
		auto list = std::make_shared<std::vector<ReviewFile>>(parse_changes(ns.out, un.out));
		apply_numstat(*list, nu.out);
		for (ReviewFile& f : *list) {
			if (const auto it = edits->find(f.path); it != edits->end()) f.claude_edits = it->second;
			if (f.status == '?' && f.added < 0) {
				std::string text;
				std::error_code error;
				if (fs::file_size(root / fs::path(f.path), error) < 4u * 1024u * 1024u && files::read(root / fs::path(f.path), text)) {
					f.added = static_cast<int>(std::count(text.begin(), text.end(), '\n')) + (text.empty() || text.back() == '\n' ? 0 : 1);
					f.removed = 0;
				}
			}
		}
		// Claude's files first, then the rest
		std::stable_sort(list->begin(), list->end(), [](const ReviewFile& a, const ReviewFile& b) { return (a.claude_edits > 0) > (b.claude_edits > 0); });
		const std::string error = ns.started && ns.exit_code == 0 ? "" : (ns.err.empty() ? std::string("not a git repository") : ns.err);
		post_ui([this, alive, generation, list, error] {
			const auto a = alive.lock();
			if (!a || !*a) return;
			refreshing_ = false;
			if (generation == files_generation_) {
				files_list_ = std::move(*list);
				if (!error.empty()) set_text(files_stats_, "Cannot read the changes: " + error.substr(0, 200));
				update_files();
			}
			if (std::exchange(refresh_again_, false)) refresh_changes();
		});
	});
}

void AgentView::update_files() {
	if (!valid() || files_ == R_INVALID_ID) return;
	Rwidget_clear_children(files_);
	file_bindings_.clear();
	const SessionRecord* r = host_.record(key_);
	int reviewed = 0, added = 0, removed = 0, by_claude = 0;
	constexpr size_t kMaxRows = 300; // a widget row each: past that, the counts and "Diff all"
	size_t shown = 0;
	for (const ReviewFile& f : files_list_) {
		const bool done = r && r->reviewed.count(f.path);
		reviewed += done ? 1 : 0;
		added += std::max(0, f.added);
		removed += std::max(0, f.removed);
		by_claude += f.claude_edits > 0 ? 1 : 0;
		if (++shown > kMaxRows) continue;
		const char letter = f.status == '?' ? 'U' : f.status;
		const char* color = f.status == 'A' || f.status == '?' ? "t-emerald" : f.status == 'D' ? "t-red" : "t-amber";
		const std::string name = fs::path(f.path).filename().string();
		const std::string counts = f.added < 0 ? std::string("bin") : std::format("+{}", f.added);
		const std::string xml = std::format(
			R"(<HBox Spacing="4" Slot.Padding="4,1">
				<Checkbox Name="reviewed" Checked="{}" Slot.VAlign="Center" Tooltip="Reviewed"/>
				<Label Class="{}" FontSize="11" Slot.VAlign="Center" MinWidth="12">{}</Label>
				<Button Name="open" Style="Flat" Slot.Fill="1" Tooltip="{}"><Label Opacity="{}">{}</Label></Button>
				<Label Class="t-violet" FontSize="10" Slot.VAlign="Center">{}</Label>
				<Label Class="t-emerald" FontSize="10" Slot.VAlign="Center">{}</Label>
				<Label Class="t-red" FontSize="10" Slot.VAlign="Center">{}</Label>
				<Button Name="revert" Style="Flat" Tooltip="Revert this file to how it was when the session started">↺</Button>
			</HBox>)",
			done ? "true" : "false", color, letter, xml_escape(f.path + "\nclick: diff since the session started"), done ? "0.5" : "1",
			xml_escape(shorten(name, 26)), f.claude_edits ? std::format("✦{}", f.claude_edits) : "", counts,
			f.removed > 0 ? std::format("−{}", f.removed) : "");
		const Rid row = Rwidget_create_from_xml(xml.c_str(), xml.size());
		if (row == R_INVALID_ID) continue;
		Rwidget_add_child(files_, row);
		file_bindings_.push_back({ this, kFileDiff, f.path });
		Rbutton_set_clicked_callback(Rwidget_find(row, "open"), &AgentView::on_clicked, &file_bindings_.back());
		file_bindings_.push_back({ this, kFileRevert, f.path });
		Rbutton_set_clicked_callback(Rwidget_find(row, "revert"), &AgentView::on_clicked, &file_bindings_.back());
		Binding* reviewed_binding = &file_bindings_.emplace_back(Binding{ this, -1, f.path });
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
	if (shown > kMaxRows) {
		const std::string more = std::format(R"(<Label Class="dim" Slot.Padding="8,4">… and {} more (Diff all shows every one)</Label>)", shown - kMaxRows);
		if (const Rid label = Rwidget_create_from_xml(more.c_str(), more.size()); label != R_INVALID_ID) Rwidget_add_child(files_, label);
	}
	set_text(files_count_, std::to_string(files_list_.size()));
	set_text(files_stats_, files_list_.empty() ? std::string("No change since the session started")
		: std::format("+{} −{} · {} by Claude · {}/{} reviewed · since {}", added, removed, by_claude, reviewed, files_list_.size(),
			base() == kEmptyTree ? std::string("the first commit") : base() == "HEAD" ? std::string("HEAD") : base().substr(0, 8)));
}

void AgentView::show_diff(const std::string& path) {
	const auto it = std::find_if(files_list_.begin(), files_list_.end(), [&](const ReviewFile& f) { return f.path == path; });
	if (it == files_list_.end()) return;
	const bool untracked = it->status == '?';
	const fs::path root = repo();
	const std::string from = base();
	const std::string key = "claude:" + key_ + ":" + path;
	const std::string title = "Δ " + fs::path(path).filename().string() + " ✦";
	std::weak_ptr<bool> alive = alive_;
	run_async([this, alive, root, from, path, untracked, key, title] {
		const ProcessResult diff = untracked ? Process::run({ "git", "diff", "--no-color", "--no-index", "--", "/dev/null", path }, root)
											 : Process::run({ "git", "diff", "--no-color", from, "--", path }, root);
		auto text = std::make_shared<std::string>(diff.out);
		post_ui([this, alive, text, key, title] {
			const auto a = alive.lock();
			if (!a || !*a) return;
			if (text->empty()) {
				app_.status("No difference any more.");
				return;
			}
			app_.git().diffs().show(key, title, *text);
		});
	});
}

void AgentView::show_all_diffs() {
	const fs::path cwd = session_->cwd();
	const fs::path root = repo();
	const std::string from = base();
	std::vector<std::string> untracked;
	for (const ReviewFile& f : files_list_) {
		if (f.status == '?' && untracked.size() < 60) untracked.push_back(f.path);
	}
	const std::string key = "claude:" + key_ + ":*";
	std::weak_ptr<bool> alive = alive_;
	run_async([this, alive, cwd, root, from, untracked, key] {
		auto text = std::make_shared<std::string>(Process::run({ "git", "diff", "--no-color", from, "--", "." }, cwd).out);
		for (const std::string& path : untracked) *text += Process::run({ "git", "diff", "--no-color", "--no-index", "--", "/dev/null", path }, root).out;
		post_ui([this, alive, text, key] {
			const auto a = alive.lock();
			if (!a || !*a) return;
			if (text->empty()) {
				app_.status("No change since the session started.");
				return;
			}
			app_.git().diffs().show(key, "Δ Claude · all changes", *text);
		});
	});
}

void AgentView::revert(const std::string& path) {
	const auto it = std::find_if(files_list_.begin(), files_list_.end(), [&](const ReviewFile& f) { return f.path == path; });
	if (it == files_list_.end()) return;
	const char status = it->status;
	const bool created = status == '?' || status == 'A';
	if (!confirm(app_.window(), "Revert file",
			created ? std::format("Delete {}? It did not exist when the session started.", path)
					: std::format("Revert {} to how it was when the session started? Its changes are lost.", path)))
		return;
	const fs::path root = repo();
	const std::string from = base();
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

} // namespace ed::claude
