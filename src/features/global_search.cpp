#include "features/global_search.hpp"
#include "workspace/file_kind_ui.hpp"

#include "app/editor_app.hpp"
#include "app/layout.hpp"
#include "core/files.hpp"
#include "core/ui_kit.hpp"
#include "editor/document_manager.hpp"
#include "git/git.hpp"
#include "workspace/workspace.hpp"
#include "remote/host.hpp"
#include "features/ripgrep.hpp"
#include "core/log.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <format>
#include <initializer_list>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace ed {

namespace {

constexpr size_t kMaxHits = 20000;        // stop there: more is noise, and costs memory
constexpr size_t kMaxHitsPerFile = text_search::kMaxHitsPerFile;
constexpr size_t kBatchFiles = 32;
constexpr auto kBatchDelay = std::chrono::milliseconds(60);

std::string input_text(Rid input) {
	const char* text = Rtext_input_get_text(input);
	return text ? text : "";
}

using text_search::looks_binary;
using text_search::preview_of;

} // namespace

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
	std::shared_ptr<remote::Op> remote_op; // a remote workspace: its server searches
	// ripgrep (features/ripgrep): its program ("" the built-in engine) and what it is given
	std::string rg;
	std::string query;
	SearchOptions options{};
	bool respect_gitignore = true;
	std::string include_text, exclude_text;
	std::vector<ripgrep::SearchRoot> rg_candidates;
	std::vector<std::string> excluded_dirs;
};

void GlobalSearch::cancel() {
	if (job_) {
		job_->cancelled = true;
		if (job_->remote_op) job_->remote_op->cancel();
	}
	job_.reset();
}

// A remote workspace: the search runs on its server, next to the files (docs/remote.md), with the
// same matcher and globs; the results stream back in batches.
void GlobalSearch::run_remote(const std::shared_ptr<Job>& job) {
	Workspace& ws = app_.workspace();
	const remote::Located at = remote::host_for(ws.folder());
	if (!at.host || !at.host->connected()) {
		set_text(summary_, "Not connected: connect from the target selector in the header");
		return;
	}
	remote::SearchQuery q;
	q.root = at.path;
	q.query = searched_query_;
	q.options = options_;
	q.include = input_text(include_);
	q.exclude = input_text(exclude_);
	q.max_hits = kMaxHits;
	q.max_file_size = static_cast<uint64_t>(job->max_size);
	q.overrides = job->overrides;
	job_ = job;
	update_summary(true);
	job->remote_op = at.host->search(std::move(q),
		[this, job](std::vector<text_search::FileHits>&& batch) {
			std::vector<FileResult> results;
			for (auto& f : batch) {
				FileResult r;
				r.path = std::move(f.path);
				for (auto& h : f.hits) r.hits.push_back({ h.line, h.column, h.length, std::move(h.preview) });
				results.push_back(std::move(r));
			}
			post_ui([this, job, results = std::move(results)]() mutable {
				if (job_ == job) add_results(std::move(results));
			});
		},
		[this, job](remote::Result<remote::SearchSummary> result) {
			post_ui([this, job, result] {
				if (job_ != job) return;
				if (!result.ok() && result.error->code != "CANCELLED") {
					set_text(summary_, result.error->code == "BADREQ" ? "Bad regular expression" : "Search failed: " + result.error->message);
					return;
				}
				finish(job->generation);
			});
		});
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
	job->query = searched_query_;
	job->options = options_;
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
	if (ws.remote()) {
		run_remote(job);
		return;
	}
	job->rg = app_.config().search_ripgrep ? ripgrep::locate() : std::string();
	job_ = job;
	update_summary(true);
	if (!job->rg.empty()) {
		job->respect_gitignore = app_.config().search_respect_gitignore;
		job->include_text = input_text(include_);
		job->exclude_text = input_text(exclude_);
		const WorkspaceRoots& roots = ws.roots();
		for (const WorkspaceRoot& r : roots.list()) job->rg_candidates.push_back({ r.path, roots.multi() ? r.name + "/" : std::string() });
		for (const fs::path& c : ws.claude_roots()) job->rg_candidates.push_back({ c, files::generic(c) + "/" });
		// the search scope's excluded folders with nothing included inside: rg does not walk them
		const scope::SearchScope& sc = ws.search_scope();
		for (const scope::Rule& rule : sc.rules()) {
			if (!rule.include && !rule.path.empty() && !sc.has_included_below(rule.path)) job->excluded_dirs.push_back(rule.path);
		}
		run_ripgrep(job);
		return;
	}
	run_builtin(job);
}

void GlobalSearch::run_builtin(const std::shared_ptr<Job>& job) {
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

// Search in Files with ripgrep: one rg per root (narrowed to the folder holding the files searched), its results
// kept for the index's files (include / exclude applied: job->files) that are not modified open documents;
// then the built-in engine for those documents' text and for files no root holds. rg missing, failing or
// refusing the pattern (Rust's regex dialect): the built-in engine searches instead, as before.
void GlobalSearch::run_ripgrep(const std::shared_ptr<Job>& job) {
	run_async([this, job] {
		auto wanted = std::make_shared<std::unordered_set<std::string>>(job->files.begin(), job->files.end());
		std::vector<std::string> leftover;
		const std::vector<ripgrep::SearchRoot> roots = ripgrep::plan_roots(job->rg_candidates, job->files, &leftover);
		std::vector<FileResult> batch;
		auto last_post = std::chrono::steady_clock::now();
		bool posted = false;
		auto flush = [&] {
			if (batch.empty()) return;
			posted = true;
			post_ui([this, job, batch = std::move(batch)]() mutable {
				if (job_ == job) add_results(std::move(batch));
			});
			batch.clear();
			last_post = std::chrono::steady_clock::now();
		};
		auto add = [&](std::string path, std::vector<text_search::Hit>&& hits) {
			FileResult r;
			r.path = std::move(path);
			r.hits.reserve(hits.size());
			for (auto& h : hits) r.hits.push_back({ h.line, h.column, h.length, std::move(h.preview) });
			job->hits += r.hits.size();
			batch.push_back(std::move(r));
			if (batch.size() >= kBatchFiles || std::chrono::steady_clock::now() - last_post > kBatchDelay) flush();
		};
		ripgrep::Request request;
		request.pattern = job->query;
		request.options = job->options;
		request.max_count = kMaxHitsPerFile;
		request.max_filesize = job->max_size;
		request.respect_gitignore = job->respect_gitignore;
		request.include_types = ripgrep::include_types(job->include_text);
		for (const ripgrep::SearchRoot& root : roots) {
			if (job->cancelled || job->hits >= kMaxHits) break;
			request.globs = ripgrep::globs(job->exclude_text, job->excluded_dirs, root.prefix);
			std::string path;
			bool keep = false;
			std::vector<text_search::Hit> hits;
			const ripgrep::Result result = ripgrep::run(job->rg, ripgrep::arguments(request), root.dir, &job->cancelled, [&](const ripgrep::Event& e) {
				switch (e.type) {
				case ripgrep::Event::Type::Begin:
					path = ripgrep::index_path(root, e.path);
					keep = wanted->count(path) && !job->overrides.count(path);
					hits.clear();
					break;
				case ripgrep::Event::Type::Match:
					if (keep) ripgrep::add_hits(e, hits, kMaxHitsPerFile);
					break;
				case ripgrep::Event::Type::End:
					if (keep && !hits.empty()) add(std::move(path), std::move(hits));
					hits.clear();
					keep = false;
					break;
				default: break;
				}
				return job->hits < kMaxHits;
			});
			flush();
			if (result.outcome == ripgrep::Outcome::Cancelled) return;
			if (result.outcome == ripgrep::Outcome::RegexError || result.outcome == ripgrep::Outcome::Failed) {
				static std::atomic<bool> logged{ false };
				if (result.outcome == ripgrep::Outcome::Failed && !logged.exchange(true))
					log::warn(std::format("ripgrep: {} failed ({}), searching with the built-in engine", job->rg, result.message));
				if (!posted) {
					// nothing shown yet: the built-in engine does the whole search
					post_ui([this, job] {
						if (job_ == job) run_builtin(job);
					});
					return;
				}
			}
		}
		// the modified open documents (their text, not the disk's) and the files no root holds
		if (!job->cancelled && job->hits < kMaxHits) {
			for (auto& f : ripgrep::override_hits(job->overrides, job->matcher, wanted.get())) add(std::move(f.path), std::move(f.hits));
			std::string data;
			for (const std::string& rel : leftover) {
				if (job->cancelled || job->hits >= kMaxHits) break;
				if (job->overrides.count(rel)) continue;
				const fs::path file = job->roots.absolute(rel);
				std::error_code error;
				const auto size = fs::file_size(file, error);
				if (error || size == 0 || (job->max_size && size > job->max_size)) continue;
				if (!files::read(file, data) || looks_binary(data)) continue;
				std::vector<text_search::Hit> hits = text_search::search(data, job->matcher, kMaxHitsPerFile);
				if (!hits.empty()) add(rel, std::move(hits));
			}
		}
		flush();
		post_ui([this, job] {
			if (job_ == job) finish(job->generation);
		});
	});
}

void GlobalSearch::add_results(std::vector<FileResult>&& batch) {
	const bool expand = results_.size() < 40;
	const scope::SearchScope& in_scope = app_.workspace().search_scope();
	for (auto& r : batch) {
		if (!in_scope.in_scope(r.path)) continue; // a remote's search walks everything: its out-of-scope files dropped here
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
	if (ws.remote()) {
		replace_remote(matcher, with, on_disk, total);
		return;
	}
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

// files of a remote workspace that are not open: read, replaced and written back by its Host (a file
// changed since it was read is left alone: CONFLICT)
void GlobalSearch::replace_remote(const Matcher& matcher, const std::string& with, const std::vector<fs::path>& paths, int already) {
	struct State {
		std::atomic<int> left{ 0 }, replaced{ 0 }, written{ 0 };
	};
	auto state = std::make_shared<State>();
	state->replaced = already;
	auto finish = [this, state] {
		post_ui([this, state] {
			const int replaced = state->replaced, written = state->written;
			app_.status("Replaced {} occurrence{} ({} file{} written).", replaced, replaced == 1 ? "" : "s", written, written == 1 ? "" : "s");
			app_.workspace().reindex();
			run();
		});
	};
	if (paths.empty()) {
		finish();
		return;
	}
	state->left = static_cast<int>(paths.size());
	for (const fs::path& path : paths) {
		const remote::Located at = remote::host_for(path);
		if (!at.host) {
			if (--state->left == 0) finish();
			continue;
		}
		auto host = at.host;
		host->read(at.path, [host, at, matcher, with, state, finish](remote::Result<remote::FileData> r) {
			int count = 0;
			std::string result;
			if (r.ok() && !looks_binary(r.value.data)) result = matcher.replace_all(r.value.data, with, count);
			if (count == 0) {
				if (--state->left == 0) finish();
				return;
			}
			host->write(at.path, std::move(result), r.value.stat, [state, count, finish](remote::Result<remote::FileStat> w) {
				if (w.ok()) {
					state->replaced += count;
					++state->written;
				}
				if (--state->left == 0) finish();
			});
		});
	}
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
	// the search scope's chip; a change searches again (what is in scope changed)
	auto show_scope = [this] {
		const std::string chip = app_.workspace().search_scope().chip_text();
		set_visible(app_.widget("gsearch.scope.box"), !chip.empty());
		if (!chip.empty()) set_text(app_.widget("gsearch.scope"), chip);
	};
	show_scope();
	app_.workspace().on_scope_changed([this, show_scope] {
		show_scope();
		if (!input_text(query_).empty()) schedule();
	});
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
