#include "features/global_search.hpp"
#include "workspace/file_kind_ui.hpp"

#include "app/editor_app.hpp"
#include "app/layout.hpp"
#include "core/files.hpp"
#include "core/ui_kit.hpp"
#include "editor/document_manager.hpp"
#include "git/git.hpp"
#include "workspace/workspace.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <format>
#include <initializer_list>
#include <thread>
#include <unordered_map>

namespace ed {

namespace {

constexpr size_t kMaxHits = 20000;        // stop there: more is noise, and costs memory
constexpr size_t kMaxHitsPerFile = 1000;
constexpr size_t kPreviewLength = 160;
constexpr size_t kBatchFiles = 32;
constexpr auto kBatchDelay = std::chrono::milliseconds(60);

std::string_view trim(std::string_view s) {
	while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
	while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) s.remove_suffix(1);
	return s;
}

std::string input_text(Rid input) {
	const char* text = Rtext_input_get_text(input);
	return text ? text : "";
}

bool looks_binary(std::string_view data) {
	return std::memchr(data.data(), '\0', std::min<size_t>(data.size(), 8192)) != nullptr;
}

// a preview of the line around the match, the leading indentation dropped
std::string preview_of(std::string_view line, int column) {
	size_t start = 0;
	while (start < line.size() && (line[start] == ' ' || line[start] == '\t')) ++start;
	// long lines: start a little before the match
	if (static_cast<size_t>(column) > start + kPreviewLength / 2) start = static_cast<size_t>(column) - 40;
	// never cut a UTF-8 character in two
	while (start > 0 && start < line.size() && (static_cast<unsigned char>(line[start]) & 0xC0) == 0x80) --start;
	std::string out(line.substr(start, kPreviewLength));
	while (!out.empty() && (static_cast<unsigned char>(out.back()) & 0xC0) == 0x80) out.pop_back();
	if (!out.empty() && (static_cast<unsigned char>(out.back()) & 0xC0) == 0xC0) out.pop_back();
	return out;
}

} // namespace

// ---------------------------------------------------------------------------
//  Globs
// ---------------------------------------------------------------------------

GlobList::GlobList(std::string_view text) {
	size_t start = 0;
	while (start <= text.size()) {
		size_t end = text.find(',', start);
		if (end == std::string_view::npos) end = text.size();
		const std::string_view piece = trim(text.substr(start, end - start));
		if (!piece.empty()) patterns_.emplace_back(piece);
		start = end + 1;
	}
}

bool GlobList::match(std::string_view p, std::string_view t) {
	// "**" any characters (and "**/" any folders, none included), "*" any but '/', "?" one but '/'
	if (p.empty()) return t.empty();
	if (p.size() >= 2 && p[0] == '*' && p[1] == '*') {
		std::string_view rest = p.substr(2);
		const bool folders = !rest.empty() && rest.front() == '/';
		if (folders) rest.remove_prefix(1);
		for (size_t i = 0; i <= t.size(); ++i) {
			if (folders && i > 0 && t[i - 1] != '/') continue;
			if (match(rest, t.substr(i))) return true;
		}
		return false;
	}
	if (p[0] == '*') {
		for (size_t i = 0; i <= t.size(); ++i) {
			if (match(p.substr(1), t.substr(i))) return true;
			if (i < t.size() && t[i] == '/') break;
		}
		return false;
	}
	if (t.empty()) return false;
	if (p[0] == '?' ? t[0] == '/' : p[0] != t[0]) return false;
	return match(p.substr(1), t.substr(1));
}

bool GlobList::matches(std::string_view path) const {
	const size_t slash = path.rfind('/');
	const std::string_view name = slash == std::string_view::npos ? path : path.substr(slash + 1);
	for (const auto& pattern : patterns_) {
		if (pattern.find('/') == std::string::npos) {
			if (match(pattern, name)) return true;
			// "build" excludes a folder anywhere
			if (pattern.find_first_of("*?") == std::string::npos) {
				const std::string inner = "/" + pattern + "/";
				if (("/" + std::string(path)).find(inner) != std::string::npos) return true;
			}
		} else {
			std::string_view pat = pattern;
			if (!pat.empty() && pat.front() == '/') pat.remove_prefix(1);
			if (match(pat, path)) return true;
			// "src/" or "src" with a slash: everything below
			if (!pat.empty() && pat.back() == '/' && path.substr(0, pat.size()) == pat) return true;
		}
	}
	return false;
}

// ---------------------------------------------------------------------------
//  The search job
// ---------------------------------------------------------------------------

struct GlobalSearch::Job {
	int generation = 0;
	std::atomic<bool> cancelled{ false };
	std::atomic<int> workers_left{ 0 };
	std::atomic<size_t> hits{ 0 };
	Matcher matcher;
	GlobList include, exclude;
	WorkspaceRoots roots;
	std::uintmax_t max_size = 0;
	std::vector<std::string> files;
	// the text of modified open documents: what the user sees, not the disk
	std::unordered_map<std::string, std::string> overrides;
};

void GlobalSearch::cancel() {
	if (job_) job_->cancelled = true;
	job_.reset();
}

void GlobalSearch::run() {
	cancel();
	const int generation = ++generation_;
	Rtree_view_clear_items(tree_);
	rows_.clear();
	results_.clear();
	hit_count_ = 0;
	searched_query_ = input_text(query_);
	Workspace& ws = app_.workspace();
	auto job = std::make_shared<Job>();
	job->generation = generation;
	job->matcher = Matcher(searched_query_, options_);
	if (!ws.searches_anything()) {
		set_text(summary_, Workspace::kNothingSearched);
		return;
	}
	if (searched_query_.empty() || !ws.has_folder()) {
		set_text(summary_, ws.has_folder() ? "No results" : "Open a folder to search");
		return;
	}
	if (!job->matcher.valid()) {
		set_text(summary_, job->matcher.bad_regex() ? "Bad regular expression" : "No results");
		return;
	}
	job->include = GlobList(input_text(include_));
	job->exclude = GlobList(input_text(exclude_));
	job->roots = ws.roots();
	job->max_size = static_cast<std::uintmax_t>(std::max(0, app_.config().max_file_size_kb)) * 1024u;
	job->files.reserve(ws.files().size());
	for (const IndexEntry* e : ws.files()) {
		if (!job->include.empty() && !job->include.matches(e->path)) continue;
		if (!job->exclude.empty() && job->exclude.matches(e->path)) continue;
		job->files.push_back(e->path);
	}
	for (const auto& doc : app_.docs().all()) {
		if (doc->modified() && !doc->untitled()) job->overrides.emplace(ws.relative(doc->path()), std::string(doc->text()));
	}
	job_ = job;
	update_summary(true);

	// a few workers, each taking every n-th file
	const int workers = static_cast<int>(std::clamp<unsigned>(std::thread::hardware_concurrency() / 2, 1u, 4u));
	job->workers_left = workers;
	for (int w = 0; w < workers; ++w) {
		run_async([this, job, w, workers] {
			std::vector<FileResult> batch;
			auto last_post = std::chrono::steady_clock::now();
			std::vector<Matcher::Hit> hits;
			std::string data;
			auto flush = [&] {
				if (batch.empty()) return;
				post_ui([this, job, batch = std::move(batch)]() mutable {
					if (job_ == job) add_results(std::move(batch));
				});
				batch.clear();
				last_post = std::chrono::steady_clock::now();
			};
			for (size_t i = static_cast<size_t>(w); i < job->files.size(); i += static_cast<size_t>(workers)) {
				if (job->cancelled || job->hits >= kMaxHits) break;
				const std::string& rel = job->files[i];
				std::string_view text;
				if (auto it = job->overrides.find(rel); it != job->overrides.end()) {
					text = it->second;
				} else {
					const fs::path path = job->roots.absolute(rel);
					std::error_code error;
					const auto size = fs::file_size(path, error);
					if (error || size == 0 || (job->max_size && size > job->max_size)) continue;
					if (!files::read(path, data) || looks_binary(data)) continue;
					text = data;
				}
				FileResult result;
				size_t start = 0;
				int line_index = 0;
				for (;;) {
					const size_t end = text.find('\n', start);
					std::string_view line = text.substr(start, end == std::string_view::npos ? std::string_view::npos : end - start);
					if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
					job->matcher.find(line, hits);
					for (const auto& h : hits) {
						if (result.hits.size() >= kMaxHitsPerFile) break;
						result.hits.push_back({ line_index, h.column, h.length, preview_of(line, h.column) });
					}
					if (end == std::string_view::npos || result.hits.size() >= kMaxHitsPerFile) break;
					start = end + 1;
					++line_index;
				}
				if (!result.hits.empty()) {
					job->hits += result.hits.size();
					result.path = rel;
					batch.push_back(std::move(result));
				}
				if (batch.size() >= kBatchFiles || (!batch.empty() && std::chrono::steady_clock::now() - last_post > kBatchDelay)) flush();
			}
			flush();
			if (--job->workers_left == 0) {
				post_ui([this, job] {
					if (job_ == job) finish(job->generation);
				});
			}
		});
	}
}

void GlobalSearch::add_results(std::vector<FileResult>&& batch) {
	const bool expand = results_.size() < 40;
	for (auto& r : batch) {
		results_.push_back(std::move(r));
		const FileResult& file = results_.back();
		hit_count_ += file.hits.size();
		const size_t slash = file.path.rfind('/');
		const std::string name = slash == std::string::npos ? file.path : file.path.substr(slash + 1);
		const std::string folder = slash == std::string::npos ? "" : file.path.substr(0, slash);
		const std::string label = folder.empty() ? std::format("{}   ({})", name, file.hits.size())
												 : std::format("{}   {}   ({})", name, folder, file.hits.size());
		rows_.push_back({ &file, nullptr, R_INVALID_ID });
		Row& file_row = rows_.back();
		file_row.item = Rtree_view_add_item(tree_, R_INVALID_ID, label.c_str());
		Rtree_item_set_user_handle(file_row.item, &file_row);
		if (Rid icon = app_.icons().for_file(name); icon != R_INVALID_ID) Rtree_item_set_icon(file_row.item, icon, 0, 0, 1, 1);
		set_tree_file_kind(file_row.item, name);
		for (const Hit& hit : file.hits) {
			const std::string text = std::format("{}   {}", hit.line + 1, hit.preview);
			rows_.push_back({ &file, &hit, R_INVALID_ID });
			Row& row = rows_.back();
			row.item = Rtree_view_add_item(tree_, file_row.item, text.c_str());
			Rtree_item_set_user_handle(row.item, &row);
		}
		Rtree_item_set_expanded(file_row.item, expand ? R_TRUE : R_FALSE);
	}
	update_summary(true);
}

void GlobalSearch::finish(int generation) {
	if (generation != generation_) return;
	update_summary(false);
}

void GlobalSearch::update_summary(bool running) {
	const std::string files = std::format("{} file{}", results_.size(), results_.size() == 1 ? "" : "s");
	std::string text;
	if (running) text = std::format("Searching… {} results in {}", hit_count_, files);
	else if (hit_count_ == 0) text = "No results";
	else text = std::format("{} result{} in {}{}", hit_count_, hit_count_ == 1 ? "" : "s", files, hit_count_ >= kMaxHits ? " (limit)" : "");
	set_text(summary_, text);
}

void GlobalSearch::collapse() {
	for (Row& row : rows_) {
		if (!row.hit && Rtree_item_is_valid(row.item)) Rtree_item_set_expanded(row.item, R_FALSE);
	}
}

void GlobalSearch::replace_all() {
	if (results_.empty() || !job_ || searched_query_ != input_text(query_)) {
		run();
		app_.status("Search again before replacing.");
		return;
	}
	const std::string with = input_text(replace_);
	if (!confirm(app_.window(), "Replace in files",
			std::format("Replace {} occurrence{} of \"{}\" with \"{}\" in {} file{}?", hit_count_, hit_count_ == 1 ? "" : "s",
				searched_query_, with, results_.size(), results_.size() == 1 ? "" : "s"))) {
		return;
	}
	const Matcher matcher(searched_query_, options_);
	Workspace& ws = app_.workspace();
	std::vector<fs::path> on_disk;
	int total = 0;
	for (const FileResult& file : results_) {
		const fs::path path = ws.absolute(file.path);
		if (Document* doc = app_.docs().find_path(path)) {
			// open files change in the editor (undoable), saved by the user
			int count = 0;
			const std::string text = matcher.replace_all(doc->text(), with, count);
			if (count > 0) {
				const TextPos cursor = doc->cursor();
				Rtext_editor_select_all(doc->editor());
				doc->insert(text);
				doc->set_cursor({ std::min(cursor.line, doc->line_count() - 1), cursor.column });
				total += count;
			}
		} else {
			on_disk.push_back(path);
		}
	}
	cancel();
	set_text(summary_, "Replacing…");
	run_async([this, matcher, with, on_disk, total] {
		int replaced = total, files_written = 0;
		std::string data;
		for (const fs::path& path : on_disk) {
			if (!files::read(path, data) || looks_binary(data)) continue;
			int count = 0;
			const std::string result = matcher.replace_all(data, with, count);
			if (count > 0 && files::write(path, result)) {
				replaced += count;
				++files_written;
			}
		}
		post_ui([this, replaced, files_written] {
			app_.status("Replaced {} occurrence{} ({} file{} written).", replaced, replaced == 1 ? "" : "s", files_written,
				files_written == 1 ? "" : "s");
			app_.workspace().reindex();
			app_.git().refresh();
			run();
		});
	});
}

void GlobalSearch::toggle(bool SearchOptions::*flag) {
	options_.*flag = !(options_.*flag);
	refresh_buttons();
	schedule();
}

void GlobalSearch::refresh_buttons() {
	set_class(app_.widget("gsearch.case"), "active", options_.match_case);
	set_class(app_.widget("gsearch.word"), "active", options_.whole_word);
	set_class(app_.widget("gsearch.regex"), "active", options_.regex);
}

void GlobalSearch::schedule() {
	typing_timer_.start(0.25, false, [this] {
		if (input_text(query_).size() >= 2) run();
		else {
			cancel();
			Rtree_view_clear_items(tree_);
			rows_.clear();
			results_.clear();
			hit_count_ = 0;
			set_text(summary_, "No results");
		}
	});
}

void GlobalSearch::search_for(const std::string& text, bool whole_word) {
	app_.layout().open_panel(ToolPanel::Search);
	options_.whole_word = whole_word;
	refresh_buttons();
	Rtext_input_set_text(query_, text.c_str());
	run();
}

void GlobalSearch::focus() {
	if (Document* doc = app_.docs().current()) {
		TextRange range;
		// the selection (one line, trimmed) becomes the query and runs at once, as Find does;
		// without one the last query stays, selected so typing replaces it
		if (doc->selection(range) && range.from.line == range.to.line) {
			std::string selected = doc->selected_text();
			const size_t first = selected.find_first_not_of(" \t");
			const size_t last = selected.find_last_not_of(" \t\r");
			selected = first == std::string::npos ? std::string() : selected.substr(first, last - first + 1);
			if (!selected.empty() && selected.size() < 200) {
				Rtext_input_set_text(query_, selected.c_str());
				run();
			}
		}
	}
	Rwidget_focus(query_);
	Rtext_input_select_all(query_);
}

void GlobalSearch::on_activated(Rid, Rid item, void* user_data) {
	auto* self = static_cast<GlobalSearch*>(user_data);
	const auto* row = static_cast<const Row*>(Rtree_item_get_user_handle(item));
	if (!row || !row->file) return;
	const fs::path path = self->app_.workspace().absolute(row->file->path);
	if (row->hit) self->app_.docs().open_at(path, { row->hit->line, row->hit->column }, row->hit->length);
	else Rtree_item_set_expanded(item, !Rtree_item_is_expanded(item));
}

void GlobalSearch::on_changed(Rid, const char*, void* user_data) { static_cast<GlobalSearch*>(user_data)->schedule(); }

void GlobalSearch::init() {
	// results of another project are stale: gone, the query stays for the new one
	app_.workspace().on_changed([this](bool) {
		cancel();
		++generation_;
		Rtree_view_clear_items(tree_);
		rows_.clear();
		results_.clear();
		hit_count_ = 0;
		set_text(summary_, "");
	});
	query_ = app_.widget("gsearch.query");
	replace_ = app_.widget("gsearch.replace");
	include_ = app_.widget("gsearch.include");
	exclude_ = app_.widget("gsearch.exclude");
	summary_ = app_.widget("gsearch.summary");
	tree_ = app_.widget("gsearch.results");
	Rtree_view_set_activated_callback(tree_, &GlobalSearch::on_activated, this);
	for (Rid input : { query_, include_, exclude_ }) Rtext_input_set_changed_callback(input, &GlobalSearch::on_changed, this);

	auto& c = app_.commands();
	c.add("gsearch.run", "Search in Files: Run", "", [this] { run(); });
	c.add("gsearch.collapse", "Search in Files: Collapse Results", "", [this] { collapse(); });
	c.add("gsearch.replace_all", "Replace in Files", "", [this] { replace_all(); });
	c.add("gsearch.toggle_case", "Search in Files: Toggle Match Case", "", [this] { toggle(&SearchOptions::match_case); });
	c.add("gsearch.toggle_word", "Search in Files: Toggle Whole Word", "", [this] { toggle(&SearchOptions::whole_word); });
	c.add("gsearch.toggle_regex", "Search in Files: Toggle Regex", "", [this] { toggle(&SearchOptions::regex); });
	refresh_buttons();
}

} // namespace ed
