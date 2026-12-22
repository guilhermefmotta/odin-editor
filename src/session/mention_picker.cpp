#include "session/mention_picker.hpp"

#include "app/editor_app.hpp"
#include "core/files.hpp"
#include "core/raven.hpp"
#include "editor/document_manager.hpp"
#include "features/palette.hpp"
#include "session/attachments.hpp"
#include "workspace/file_kind_ui.hpp"
#include "workspace/file_look.hpp"
#include "workspace/workspace.hpp"

#include <algorithm>

namespace ed {

namespace {

constexpr size_t kMaxShown = 60;
constexpr size_t kMaxRecent = 8;
// above this many entries the scoring runs on a worker (a keystroke stays instant)
constexpr size_t kSyncLimit = 20000;

struct Candidate {
	std::string path; // relative to the session's folder
	int score = 0;
};

// fuzzy over the whole path, with a bonus when the name alone matches (as the palette)
int score_of(const std::string& query, const std::string& path) {
	if (query.empty()) return 0;
	int score = Palette::fuzzy_score(query, path);
	std::string_view base(path);
	if (!base.empty() && base.back() == '/') base.remove_suffix(1);
	if (const size_t slash = base.rfind('/'); slash != std::string_view::npos) base = base.substr(slash + 1);
	if (const int b = Palette::fuzzy_score(query, base); b >= 0) score = std::max(score, b + 60);
	return score;
}

std::vector<std::string> rank(const std::string& query, std::vector<std::string> paths, std::vector<std::string> first) {
	std::vector<Candidate> hits;
	hits.reserve(std::min<size_t>(paths.size(), 4096));
	for (auto& path : paths) {
		const int s = score_of(query, path);
		if (s >= 0) hits.push_back({ std::move(path), s });
	}
	// open files first when nothing is typed yet, then by score, then shorter paths
	auto boost = [&](const std::string& p) { return std::find(first.begin(), first.end(), p) != first.end() ? 1000 : 0; };
	const size_t keep = std::min(hits.size(), kMaxShown);
	std::partial_sort(hits.begin(), hits.begin() + static_cast<std::ptrdiff_t>(keep), hits.end(), [&](const Candidate& a, const Candidate& b) {
		const int sa = a.score + boost(a.path), sb = b.score + boost(b.path);
		if (sa != sb) return sa > sb;
		if (a.path.size() != b.path.size()) return a.path.size() < b.path.size();
		return a.path < b.path;
	});
	std::vector<std::string> out;
	out.reserve(keep);
	for (size_t i = 0; i < keep; ++i) out.push_back(std::move(hits[i].path));
	return out;
}

} // namespace

MentionPicker::MentionPicker(EditorApp& app, Rid composer, Rid box, Rid list, fs::path cwd)
	: app_(app), composer_(composer), box_(box), list_(list), cwd_(std::move(cwd)) {
	if (list_ != R_INVALID_ID) Rtree_view_set_activated_callback(list_, &MentionPicker::on_activated, this);
	set_visible(box_, false);
}

bool MentionPicker::token_at_caret(Token& token) const {
	int line = 0, column = 0;
	Rtext_editor_get_cursor(composer_, &line, &column);
	const char* text = Rtext_editor_get_line(composer_, line);
	if (!text) return false;
	const std::string_view l(text);
	column = std::clamp(column, 0, static_cast<int>(l.size()));
	// back from the caret to an '@' that starts a word; no space in between
	int at = column - 1;
	while (at >= 0 && l[static_cast<size_t>(at)] != '@' && l[static_cast<size_t>(at)] != ' ' && l[static_cast<size_t>(at)] != '\t') --at;
	if (at < 0 || l[static_cast<size_t>(at)] != '@') return false;
	if (at > 0 && l[static_cast<size_t>(at - 1)] != ' ' && l[static_cast<size_t>(at - 1)] != '\t' && l[static_cast<size_t>(at - 1)] != '(') return false; // an e-mail
	token.line = line;
	token.from = at;
	token.to = column;
	token.query = std::string(l.substr(static_cast<size_t>(at + 1), static_cast<size_t>(column - at - 1)));
	return true;
}

void MentionPicker::update() {
	Token token;
	if (!token_at_caret(token)) {
		hide();
		return;
	}
	token_ = token;
	fill(token.query);
}

void MentionPicker::fill(const std::string& query) {
	const Workspace& ws = app_.workspace();
	const fs::path root = ws.folder();
	// shown workspace paths -> paths relative to the session's folder: the entries
	// below it ("api/" with several roots, "apps/web/" for a project of a monorepo); the workspace's
	// other folders as absolute paths (a file there is attached: the session may not reach it)
	std::string prefix;
	const int cwd_root = cwd_.empty() || root.empty() ? -1 : ws.roots().root_of(cwd_);
	// the session runs outside the workspace's folders (Claude in ~/dev, the workspace one repo
	// below it; another checkout): relative paths would point elsewhere, absolute ones never do
	const bool absolute = !cwd_.empty() && cwd_root < 0;
	if (absolute) prefix = "\x01"; // no workspace path starts with it: the list is rebuilt when this changes
	else if (cwd_root >= 0) {
		prefix = ws.relative(cwd_);
		if (!ws.roots().multi() && files::same_path(cwd_, root)) prefix.clear();
		else prefix += '/';
	}
	// the workspace's paths: built once per index (not per keystroke)
	const auto& entries = ws.entries();
	const std::string scope_now = ws.search_scope().to_json();
	if (!ws_paths_ || ws_paths_data_ != entries.data() || ws_paths_count_ != entries.size() || ws_paths_prefix_ != prefix || ws_paths_scope_ != scope_now) {
		auto list = std::make_shared<std::vector<std::string>>();
		list->reserve(entries.size());
		for (const IndexEntry& e : entries) {
			if (e.root < 0) continue; // the Claude group's projects: below, always
			if (!ws.in_search_scope(e)) continue; // a folder out of the search scope (the explorer's checkboxes)
			if (absolute || (!prefix.empty() && (e.path.size() <= prefix.size() || e.path.compare(0, prefix.size(), prefix) != 0))) {
				list->push_back(files::generic(ws.absolute(e.path)) + (e.is_dir ? "/" : ""));
				continue;
			}
			std::string rel = e.path.substr(prefix.size());
			if (e.is_dir) rel += '/';
			list->push_back(std::move(rel));
		}
		ws_paths_ = std::move(list);
		ws_paths_data_ = entries.data();
		ws_paths_count_ = entries.size();
		ws_paths_prefix_ = prefix;
		ws_paths_scope_ = scope_now;
	}
	std::vector<std::shared_ptr<const std::vector<std::string>>> sources = { ws_paths_ };
	size_t count = ws_paths_->size();
	// the workspace's index has nothing of the session's folder (a folder the index skips, an
	// index still loading, a folder outside it): that folder is read itself, paths relative to it
	if ((ws_paths_->empty() || absolute) && !cwd_.empty()) {
		const std::string key = "\x02" + files::generic(cwd_);
		if (const auto it = extra_files_.find(key); it != extra_files_.end()) {
			sources.push_back(it->second);
			count += it->second->size();
		} else {
			scan(cwd_, key, true);
		}
	}
	for (const fs::path& extra : extra_roots_) {
		const auto it = extra_files_.find(files::generic(extra));
		if (it == extra_files_.end()) continue; // still being scanned: it fills in when done
		sources.push_back(it->second);
		count += it->second->size();
	}
	// the list ranked: joined here when small, on the worker when big
	auto joined = [sources] {
		std::vector<std::string> paths;
		size_t n = 0;
		for (const auto& src : sources) n += src->size();
		paths.reserve(n);
		for (const auto& src : sources) paths.insert(paths.end(), src->begin(), src->end());
		return paths;
	};
	std::vector<std::string> open;
	for (const auto& doc : app_.docs().all()) {
		if (doc->untitled()) continue;
		std::string rel = files::relative_to(doc->path(), cwd_.empty() ? root : cwd_);
		if (!rel.empty() && rel.front() != '/' && !rel.starts_with("..")) open.push_back(std::move(rel));
	}
	// the message's attachments and the recent ones: few, scored here
	std::vector<Row> head, tail;
	if (attached) {
		for (const std::string& name : attached())
			if (query.empty() || score_of(query, name) >= 0) head.push_back({ RowKind::Attached, name });
	}
	if (recent) {
		std::vector<std::string> list = recent();
		std::vector<std::string> ranked = rank(query, std::move(list), {});
		for (size_t i = 0; i < ranked.size() && tail.size() < kMaxRecent; ++i) tail.push_back({ RowKind::Recent, ranked[i] });
	}
	auto show = [this, head = std::move(head), tail = std::move(tail)](std::vector<std::string> ranked) {
		std::vector<Row> rows;
		if (!head.empty()) {
			rows.push_back({ RowKind::Header, "Attached" });
			rows.insert(rows.end(), head.begin(), head.end());
		}
		if (!ranked.empty()) {
			if (!head.empty() || !tail.empty()) rows.push_back({ RowKind::Header, "Files" });
			for (std::string& p : ranked) rows.push_back({ RowKind::Path, std::move(p) });
		}
		if (!tail.empty()) {
			rows.push_back({ RowKind::Header, "Recent attachments" });
			rows.insert(rows.end(), tail.begin(), tail.end());
		}
		if (browse) rows.push_back({ RowKind::Browse, "Browse\xE2\x80\xA6" });
		show_rows(std::move(rows));
	};
	const int generation = ++generation_;
	if (count <= kSyncLimit) {
		show(rank(query, joined(), std::move(open)));
		return;
	}
	run_async([this, alive = alive_, generation, query, joined, open = std::move(open), show]() mutable {
		std::vector<std::string> paths = joined();
		auto ranked = std::make_shared<std::vector<std::string>>(rank(query, std::move(paths), std::move(open)));
		post_ui([this, alive, generation, ranked, show] {
			if (*alive && generation == generation_) show(std::move(*ranked));
		});
	});
}

void MentionPicker::show_rows(std::vector<Row> rows) {
	rows_ = std::move(rows);
	items_.clear();
	if (rows_.empty() || list_ == R_INVALID_ID) {
		hide();
		return;
	}
	Rtree_view_clear_items(list_);
	float dr = 0, dg = 0, db = 0, da = 1, ar = 0, ag = 0, ab = 0, aa = 1;
	Rtheme_get_color(R_COLOR_TEXT_PLACEHOLDER, &dr, &dg, &db, &da);
	Rtheme_get_color(R_COLOR_ACCENT, &ar, &ag, &ab, &aa);
	const fs::path home = files::home();
	Rid group = R_INVALID_ID;
	for (const Row& row : rows_) {
		const bool child = row.kind != RowKind::Header && row.kind != RowKind::Browse && group != R_INVALID_ID;
		std::string label;
		std::string hint;
		switch (row.kind) {
		case RowKind::Header: label = row.text; break;
		case RowKind::Attached: label = "@" + row.text; break;
		case RowKind::Browse:
			label = row.text;
			hint = "any file on this computer";
			break;
		case RowKind::Path:
		case RowKind::Recent: {
			// absolute: the name, its folder dim (~ for the home folder)
			if (fs::path(row.text).is_absolute()) {
				std::string_view p(row.text);
				if (p.size() > 1 && p.back() == '/') p.remove_suffix(1);
				const size_t slash = p.rfind('/');
				label = "@" + std::string(slash == std::string_view::npos ? p : p.substr(slash + 1)) + (row.text.back() == '/' ? "/" : "");
				std::string dir = slash == std::string_view::npos ? std::string() : std::string(p.substr(0, slash));
				const std::string rel = files::relative_to(fs::path(dir), home);
				if (!dir.empty() && !rel.empty() && !rel.starts_with("..") && rel.front() != '/') dir = rel == "." ? "~" : "~/" + rel;
				hint = dir;
			} else {
				label = "@" + row.text;
			}
			break;
		}
		}
		const Rid item = Rtree_view_add_item(list_, child ? group : R_INVALID_ID, label.c_str());
		items_.push_back(item);
		if (!hint.empty()) Rtree_item_set_hint(item, hint.c_str());
		if (row.kind == RowKind::Header) {
			group = item;
			Rtree_item_set_text_color(item, dr, dg, db, 1.0f);
			Rtree_item_set_expanded(item, R_TRUE);
			continue;
		}
		if (row.kind == RowKind::Browse) {
			if (const Rid icon = app_.icons().get("folder_open"); icon != R_INVALID_ID) {
				Rtree_item_set_icon(item, icon, 0, 0, 1, 1);
				Rtree_item_set_icon_tint(item, ar, ag, ab, 1.0f);
			}
			Rtree_item_set_text_color(item, ar, ag, ab, 1.0f);
			continue;
		}
		const bool folder = !row.text.empty() && row.text.back() == '/';
		const std::string name = fs::path(folder ? row.text.substr(0, row.text.size() - 1) : row.text).filename().string();
		if (folder) {
			if (const Rid icon = app_.icons().get("folder_fill"); icon != R_INVALID_ID) Rtree_item_set_icon(item, icon, 0, 0, 1, 1);
		} else if (file_kind(name).word) {
			set_tree_file_kind(item, name);
		} else if (const Rid icon = app_.icons().get(file_look(name, false, false).icon); icon != R_INVALID_ID) {
			Rtree_item_set_icon(item, icon, 0, 0, 1, 1);
		}
		if (row.kind == RowKind::Attached) Rtree_item_set_badge(item, "attached", ar, ag, ab, 1.0f);
	}
	select(choosable(0, 1));
	Rtree_view_scroll_to_item(list_, items_.front()); // the first group's header in sight
	set_visible(box_, true);
	visible_ = true;
}

int MentionPicker::choosable(int from, int step) const {
	for (int i = from; i >= 0 && i < static_cast<int>(rows_.size()); i += step)
		if (rows_[static_cast<size_t>(i)].kind != RowKind::Header) return i;
	return -1;
}

int MentionPicker::selected_index() const {
	const Rid item = list_ == R_INVALID_ID ? R_INVALID_ID : Rtree_view_get_selected_item(list_);
	const auto it = std::find(items_.begin(), items_.end(), item);
	return it == items_.end() ? -1 : static_cast<int>(it - items_.begin());
}

void MentionPicker::select(int index) {
	if (index < 0 || index >= static_cast<int>(items_.size())) return;
	Rtree_view_set_selected_item(list_, items_[static_cast<size_t>(index)]);
	Rtree_view_scroll_to_item(list_, items_[static_cast<size_t>(index)]);
}

void MentionPicker::set_extra_roots(std::vector<fs::path> roots) {
	extra_roots_ = std::move(roots);
	for (const fs::path& root : extra_roots_) scan(root, files::generic(root), false);
}

void MentionPicker::scan(const fs::path& root, const std::string& key, bool relative) {
	if (extra_files_.count(key) || scanning_.count(key)) return;
	scanning_.insert(key);
	{
		run_async([this, alive = alive_, root, key, relative] {
			auto list = std::make_shared<std::vector<std::string>>();
			// depth-first, the workspace's skipped folders left out, bounded
			std::vector<std::pair<fs::path, int>> stack = { { root, 0 } };
			while (!stack.empty() && list->size() < kSyncLimit) {
				auto [dir, depth] = stack.back();
				stack.pop_back();
				for (const auto& entry : files::list(dir)) {
					const std::string name = entry.path().filename().string();
					if (name == ".git" || name == ".DS_Store") continue;
					std::error_code error;
					const bool is_dir = entry.is_directory(error);
					list->push_back((relative ? files::relative_to(entry.path(), root) : files::generic(entry.path())) + (is_dir ? "/" : ""));
					if (is_dir && depth < 32 && !Workspace::skipped_dir(name)) stack.emplace_back(entry.path(), depth + 1);
				}
			}
			post_ui([this, alive, key, list] {
				if (!*alive) return;
				scanning_.erase(key);
				extra_files_[key] = list;
				// the list open, or an @ typed while it was read: refreshed
				Token token;
				if (visible_ || token_at_caret(token)) update();
			});
		});
	}
}

void MentionPicker::hide() {
	++generation_; // results still on their way are dropped
	if (!visible_) return;
	visible_ = false;
	set_visible(box_, false);
}

bool MentionPicker::handle_key(const REvent& event) {
	if (!visible_ || event.type != R_EVENT_KEY_DOWN) return false;
	const int count = static_cast<int>(rows_.size());
	const int selected = std::max(0, selected_index());
	auto move = [&](int to, int step) {
		to = std::clamp(to, 0, count - 1);
		int at = choosable(to, step);
		if (at < 0) at = choosable(to, -step);
		select(at);
		return true;
	};
	switch (event.key) {
	case R_KEY_UP: return move(selected - 1, -1);
	case R_KEY_DOWN: return move(selected + 1, 1);
	case R_KEY_PAGE_UP: return move(selected - 8, -1);
	case R_KEY_PAGE_DOWN: return move(selected + 8, 1);
	case R_KEY_ENTER:
	case R_KEY_KP_ENTER:
	case R_KEY_TAB:
		accept(selected);
		return true;
	case R_KEY_ESCAPE:
		hide();
		return true;
	default: return false;
	}
}

fs::path MentionPicker::absolute_of(const std::string& path) const {
	const fs::path p(path);
	if (p.is_absolute()) return p;
	const fs::path base = cwd_.empty() ? app_.workspace().folder() : cwd_;
	return base / p;
}

void MentionPicker::write_token(const std::string& token, bool keep_open) {
	// "@que" -> "@src/app/main.cpp " (a folder keeps the list going: "@src/")
	Rtext_editor_select(composer_, token_.line, token_.from, token_.line, token_.to);
	Rtext_editor_insert_text(composer_, token.c_str());
	Rwidget_focus(composer_);
	if (keep_open) update();
}

void MentionPicker::accept(int index) {
	if (index < 0 || index >= static_cast<int>(rows_.size())) return;
	const Row row = rows_[static_cast<size_t>(index)];
	if (row.kind == RowKind::Header) return;
	hide();
	auto attach_token = [&](const fs::path& path) -> std::string {
		if (!attach) return {};
		const std::string name = attach(path);
		return name.empty() ? std::string() : "@" + name + " ";
	};
	switch (row.kind) {
	case RowKind::Attached: write_token("@" + row.text + " ", false); return;
	case RowKind::Recent: {
		if (std::string t = attach_token(fs::path(row.text)); !t.empty()) write_token(t, false);
		return;
	}
	case RowKind::Browse: {
		// the dialog is modal: the token typed is replaced by the files chosen (none: it stays)
		const std::vector<fs::path> chosen = browse ? browse() : std::vector<fs::path>{};
		std::string tokens;
		for (const fs::path& p : chosen) tokens += attach_token(p);
		if (!tokens.empty()) write_token(tokens, false);
		else Rwidget_focus(composer_);
		return;
	}
	default: break;
	}
	std::string path = row.text;
	const bool folder = !path.empty() && path.back() == '/';
	if (!folder) {
		// a document, a picture, or a file the session does not reach: an attachment
		const fs::path abs = absolute_of(path);
		const bool outside = !session::in_reach(abs, cwd_, reach ? reach() : std::vector<std::string>{}) && !cwd_.empty();
		if (session::is_document(abs) || !session::image_media_type(abs).empty() || outside) {
			if (std::string t = attach_token(abs); !t.empty()) {
				write_token(t, false);
				return;
			}
		}
	}
	if (path.find(' ') != std::string::npos) path = "\"" + path + "\"";
	write_token("@" + path + (folder ? "" : " "), folder);
}

std::string MentionPicker::dump() const {
	std::string out;
	for (const Row& r : rows_) {
		const char k = r.kind == RowKind::Header ? 'H' : r.kind == RowKind::Attached ? 'A' : r.kind == RowKind::Path ? 'P' : r.kind == RowKind::Recent ? 'R' : 'B';
		out += std::string(1, k) + " " + r.text + "\n";
	}
	return out;
}

void MentionPicker::on_activated(Rid, Rid item, void* user_data) {
	auto* self = static_cast<MentionPicker*>(user_data);
	const auto it = std::find(self->items_.begin(), self->items_.end(), item);
	if (it != self->items_.end()) self->accept(static_cast<int>(it - self->items_.begin()));
}

} // namespace ed
