#include "claude/resume_picker.hpp"
#include "claude/session_index.hpp"
#include "engine/engine.hpp"

#include "app/editor_app.hpp"
#include "core/files.hpp"
#include "workspace/workspace.hpp"
#include "core/modal_panel.hpp"
#include "core/raven.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <format>

namespace ed::claude {

namespace {

int64_t now_seconds() {
	return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

// a query that is a piece of the id (case and dashes ignored, 4 characters at least)
bool id_matches(const std::string& query, const std::string& id) {
	auto compact = [](const std::string& text) {
		std::string out;
		for (char c : text) {
			if (c == '-' || c == ' ') continue;
			out += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
		}
		return out;
	};
	const std::string q = compact(query), i = compact(id);
	return q.size() >= 4 && !i.empty() && i.find(q) != std::string::npos;
}

std::string folder_name(const std::string& cwd) {
	std::string name = fs::path(cwd).filename().string();
	return name.empty() ? cwd : name;
}

// the home folder as "~" in what is shown
std::string pretty_path(const std::string& path) {
	const std::string home = files::generic(files::home());
	if (!home.empty() && path.size() >= home.size() && path.compare(0, home.size(), home) == 0) return "~" + path.substr(home.size());
	return path;
}

} // namespace

ResumePicker::ResumePicker(EditorApp& app, Host host) : app_(app), host_(std::move(host)) {}

ResumePicker::~ResumePicker() { *alive_ = false; }

bool ResumePicker::build() {
	if (panel_) return true;
	const Rid find = app_.widget("findwidget");
	const Rid overlay = find != R_INVALID_ID ? Rwidget_get_parent(find) : R_INVALID_ID;
	if (overlay == R_INVALID_ID) return false;
	panel_ = std::make_unique<ModalPanel>(overlay, files::generic(app_.ui_dir()), "Workspace: a Claude Session", "sparkle", "claude.resume");
	const std::string xml = files::generic(app_.ui_dir() / "panels" / "claude_resume.xml");
	const Rid page = Rwidget_create_from_xml_file(xml.c_str());
	if (page == R_INVALID_ID) return false;
	Rwidget_add_child(panel_->content(), page);
	Rslot_set_fill(page, 1.0f);
	filter_ = find_widget(page, "resume.filter");
	list_ = find_widget(page, "resume.list");
	path_ = find_widget(page, "resume.path");
	count_ = find_widget(page, "resume.count");
	Rwidget_set_event_callback(filter_, &ResumePicker::on_filter_event, this);
	Rtext_input_set_changed_callback(filter_, &ResumePicker::on_filter_changed, this);
	Rlist_view_set_activated_callback(list_, &ResumePicker::on_activated, this);
	Rlist_view_set_selection_changed_callback(list_, &ResumePicker::on_selection, this);
	new_ = find_widget(page, "resume.new");
	folder_ = find_widget(page, "resume.folder");
	project_ = find_widget(page, "resume.project");
	clone_ = find_widget(page, "resume.clone");
	for (Rid b : { new_, folder_, project_, clone_ }) {
		if (b != R_INVALID_ID) Rbutton_set_clicked_callback(b, &ResumePicker::on_button, this);
	}
	panel_->on_open = [this] {
		Rwidget_focus(filter_);
		Rtext_input_select_all(filter_);
	};
	return true;
}

void ResumePicker::on_button(Rid button, void* user_data) {
	auto* self = static_cast<ResumePicker*>(user_data);
	std::function<void()> action = button == self->new_ ? self->host_.new_session
		: button == self->folder_ ? self->host_.open_folder : button == self->clone_ ? self->host_.clone : self->host_.back_to_project;
	self->panel_->close();
	// after the modal is gone (the next one may open in its place)
	if (action) post_ui([action] { action(); });
}

std::vector<fs::path> ResumePicker::recent_folders() const {
	std::vector<fs::path> out;
	for (const PastSession& s : sessions_) {
		if (s.cwd.empty()) continue;
		if (std::none_of(out.begin(), out.end(), [&](const fs::path& p) { return same_folder(files::generic(p), s.cwd); })) out.emplace_back(s.cwd);
	}
	return out;
}

void ResumePicker::open() {
	if (!build()) {
		app_.status("Claude: cannot show the session picker.");
		return;
	}
	// "Back to Project" only when there is one
	{
		const Workspace& ws = app_.workspace();
		set_visible(project_, !ws.last_project().empty() && !files::same_path(ws.last_project(), ws.key()));
	}
	panel_->open();
	fill();  // what the last scan found, at once
	scan();  // then what changed since
}

// Claude Code's history: <claude home>/projects/<folder>/<session id>.jsonl, read on a worker
void ResumePicker::scan() {
	if (scanning_) return;
	scanning_ = true;
	if (sessions_.empty()) set_text(count_, "Reading sessions...");
	const fs::path projects = engine::Registry::get().engine("claude").history().root(); // Claude Code's transcripts
	run_async([this, alive = alive_, projects] {
		auto found = std::make_shared<std::vector<PastSession>>();
		std::map<std::string, std::string> decoded; // project folder name -> its path, once per folder
		auto is_dir = [](const std::string& p) {
			std::error_code error;
			return fs::is_directory(fs::path(p), error);
		};
		std::error_code error;
		for (const auto& project : fs::directory_iterator(projects, error)) {
			if (!project.is_directory(error)) continue;
			const std::string folder = project.path().filename().string();
			// unchanged transcripts from the sidecar index, the others read at their head and tail
			for (const TranscriptMeta& m : TranscriptIndex::shared().scan(project.path())) {
				PastSession s;
				s.id = m.id;
				s.transcript = m.path;
				s.size = m.size;
				s.updated = m.mtime;
				s.prompt = m.title;
				s.title = !m.custom_title.empty() ? clean_title(m.custom_title) : !m.ai_title.empty() ? clean_title(m.ai_title) : derive_title(m.title);
				s.cwd = m.cwd;
				if (s.cwd.empty()) {
					auto it = decoded.find(folder);
					if (it == decoded.end()) it = decoded.emplace(folder, decode_project_folder(folder, is_dir)).first;
					s.cwd = it->second;
				}
				s.cwd = files::generic(fs::path(s.cwd));
				if (s.prompt.empty() && s.title.empty() && s.size < 512) continue; // an empty transcript (a session that never started)
				found->push_back(std::move(s));
			}
		}
		std::sort(found->begin(), found->end(), [](const PastSession& a, const PastSession& b) { return a.updated > b.updated; });
		post_ui([this, alive, found] {
			if (!*alive) return;
			scanning_ = false;
			sessions_ = std::move(*found);
			// the editor's sessions on remote hosts (their history is on those hosts): listed with
			// their host, resumed by connecting there (docs/remote.md)
			for (const SessionRecord& r : host_.records()) {
				const std::string where = r.cwd.empty() ? r.repo : r.cwd;
				if (r.claude_id.empty() || !files::is_remote(fs::path(where))) continue;
				PastSession s;
				s.id = r.claude_id;
				s.title = r.title;
				s.cwd = files::generic(fs::path(where));
				s.transcript = r.transcript;
				s.updated = r.updated;
				sessions_.push_back(std::move(s));
			}
			std::stable_sort(sessions_.begin(), sessions_.end(), [](const PastSession& a, const PastSession& b) { return a.updated > b.updated; });
			fill();
		});
	});
}

void ResumePicker::fill() {
	if (list_ == R_INVALID_ID) return;
	// the editor's own titles: a name the user gave wins over Claude Code's; the others fill gaps
	std::map<std::string, std::pair<std::string, bool>> titles; // claude id -> title, named by the user
	for (const SessionRecord& r : host_.records()) {
		if (!r.claude_id.empty() && !r.title.empty()) titles[r.claude_id] = { r.title, !r.custom_title.empty() };
	}
	for (PastSession& s : sessions_) {
		if (const auto it = titles.find(s.id); it != titles.end() && (s.title.empty() || it->second.second)) s.title = it->second.first;
	}
	const char* raw = Rtext_input_get_text(filter_);
	const std::string query = raw ? raw : "";
	struct Hit {
		size_t index;
		int score;
	};
	std::vector<Hit> hits;
	hits.reserve(sessions_.size());
	for (size_t i = 0; i < sessions_.size(); ++i) {
		const PastSession& s = sessions_[i];
		if (query.empty()) {
			hits.push_back({ i, 0 });
			continue;
		}
		// the session id (from the hooks, the terminal, `claude --resume <id>`): a piece of it is enough
		if (id_matches(query, s.id)) {
			hits.push_back({ i, 1000000 });
			continue;
		}
		const int title = std::max(fuzzy_rank(query, s.title), fuzzy_rank(query, s.prompt));
		const int path = fuzzy_rank(query, s.cwd);
		const int score = std::max(title >= 0 ? title + 20 : -1, path);
		if (score >= 0) hits.push_back({ i, score });
	}
	// newest first; with a query, the best matches first and then the newest
	if (!query.empty()) {
		std::stable_sort(hits.begin(), hits.end(), [](const Hit& a, const Hit& b) { return a.score > b.score; });
	}
	shown_.clear();
	texts_.clear();
	const int64_t now = now_seconds();
	for (const Hit& h : hits) {
		const PastSession& s = sessions_[h.index];
		// its name; where it ran is the next column
		std::string title = s.title.empty() ? std::string("(no prompt)") : s.title;
		if (title.size() > 90) {
			size_t cut = 88;
			while (cut > 0 && (static_cast<unsigned char>(title[cut]) & 0xC0) == 0x80) --cut;
			title = title.substr(0, cut) + "…";
		}
		std::string status;
		switch (host_.live_status(s.id)) {
		case Status::Working: status = "  ● working"; break;
		case Status::Waiting: status = "  ◆ waiting"; break;
		default: break;
		}
		// a session on a remote: its host ("⇄ SSH: acme-dev")
		std::string host;
		if (const std::string base = files::remote_base(s.cwd); !base.empty()) host = "   \xE2\x87\x84 " + base.substr(base.find("://") + 3);
		texts_.push_back(std::format("{}   ·   {}{}   ·   {}   ·   {}{}", title, folder_name(s.cwd), host, relative_time(now, s.updated),
			s.id.substr(0, 8), status));
		shown_.push_back(h.index);
	}
	Rlist_view_set_virtual_items(list_, static_cast<int>(texts_.size()), &ResumePicker::on_item_text, this);
	if (!texts_.empty()) {
		Rlist_view_set_selected(list_, 0);
		Rlist_view_scroll_to_item(list_, 0);
	}
	set_text(count_, scanning_ && sessions_.empty() ? std::string("Reading sessions...")
		: query.empty() ? std::format("{} sessions", sessions_.size())
		: std::format("{} of {} sessions", shown_.size(), sessions_.size()));
	show_selected_path();
}

void ResumePicker::show_selected_path() {
	const int index = Rlist_view_get_selected(list_);
	if (index < 0 || index >= static_cast<int>(shown_.size())) {
		set_text(path_, shown_.empty() && !sessions_.empty() ? "No session matches." : "");
		return;
	}
	const PastSession& s = sessions_[shown_[static_cast<size_t>(index)]];
	std::error_code error;
	const bool exists = fs::is_directory(fs::path(s.cwd), error);
	set_text(path_, pretty_path(s.cwd) + "   ·   " + s.id + (exists ? "" : "   (folder not found)"));
}

void ResumePicker::move(int delta) {
	if (shown_.empty()) return;
	const int index = std::clamp(std::max(0, Rlist_view_get_selected(list_)) + delta, 0, static_cast<int>(shown_.size()) - 1);
	Rlist_view_set_selected(list_, index);
	Rlist_view_scroll_to_item(list_, index);
	show_selected_path();
}

void ResumePicker::accept(bool terminal) {
	const int index = Rlist_view_get_selected(list_);
	if (index < 0 || index >= static_cast<int>(shown_.size())) return;
	const PastSession session = sessions_[shown_[static_cast<size_t>(index)]];
	panel_->close();
	host_.resume(session, terminal);
}

const char* ResumePicker::on_item_text(Rid, int index, void* user_data) {
	auto* self = static_cast<ResumePicker*>(user_data);
	return index >= 0 && index < static_cast<int>(self->texts_.size()) ? self->texts_[static_cast<size_t>(index)].c_str() : "";
}

int ResumePicker::on_filter_event(Rid, const REvent* event, void* user_data) {
	auto* self = static_cast<ResumePicker*>(user_data);
	if (event->type != R_EVENT_KEY_DOWN) return R_FALSE;
#ifdef __APPLE__
	const bool mod = (event->modifiers & R_MOD_SUPER) != 0;
#else
	const bool mod = (event->modifiers & R_MOD_CTRL) != 0;
#endif
	switch (event->key) {
	case R_KEY_UP: self->move(-1); return R_TRUE;
	case R_KEY_DOWN: self->move(+1); return R_TRUE;
	case R_KEY_PAGE_UP: self->move(-10); return R_TRUE;
	case R_KEY_PAGE_DOWN: self->move(+10); return R_TRUE;
	case R_KEY_ENTER:
	case R_KEY_KP_ENTER: self->accept(mod); return R_TRUE;
	case R_KEY_ESCAPE: self->panel_->close(); return R_TRUE;
	default: return R_FALSE;
	}
}

void ResumePicker::on_filter_changed(Rid, const char*, void* user_data) { static_cast<ResumePicker*>(user_data)->fill(); }

void ResumePicker::on_activated(Rid, int, void* user_data) { static_cast<ResumePicker*>(user_data)->accept(false); }

void ResumePicker::on_selection(Rid, int, void* user_data) { static_cast<ResumePicker*>(user_data)->show_selected_path(); }

} // namespace ed::claude
