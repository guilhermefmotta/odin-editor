// SEARCH & REPLACE in the sidebar (layout: editor_workspace_ctrl_shift_f_global_search):
// search the workspace on worker threads, results grouped by file, replace all.
#pragma once

#include "app/module.hpp"
#include "core/raven.hpp"
#include "features/find_widget.hpp"

#include <Raven.h>

#include <atomic>
#include <deque>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace ed {

// "*.c, src/**, !build" style lists: a pattern without '/' matches the file name,
// one with '/' the relative path; "**" crosses folders, "*" and "?" do not.
class GlobList {
public:
	explicit GlobList(std::string_view text = {});
	bool empty() const { return patterns_.empty(); }
	bool matches(std::string_view relative_path) const;
	static bool match(std::string_view pattern, std::string_view text);

private:
	std::vector<std::string> patterns_;
};

class GlobalSearch : public Module {
public:
	using Module::Module;
	void init() override;

	void focus(); // puts the cursor in the query (the selection of the editor becomes the query)
	void run();
	// shows the search page with this query (whole words when asked) and runs it
	void search_for(const std::string& text, bool whole_word);

	struct Hit {
		int line = 0, column = 0, length = 0;
		std::string preview;
	};
	struct FileResult {
		std::string path; // relative
		std::vector<Hit> hits;
	};

private:
	struct Job; // one search: cancelled by a newer one

	void schedule(); // debounced live search
	void cancel();
	void add_results(std::vector<FileResult>&& batch);
	void finish(int generation);
	void update_summary(bool running);
	void collapse();
	void replace_all();
	void toggle(bool SearchOptions::*flag);
	void refresh_buttons();

	static void on_activated(Rid tree, Rid item, void* user_data);
	static void on_changed(Rid input, const char* text, void* user_data);

	Rid query_ = R_INVALID_ID, replace_ = R_INVALID_ID, include_ = R_INVALID_ID, exclude_ = R_INVALID_ID;
	Rid summary_ = R_INVALID_ID, tree_ = R_INVALID_ID;
	SearchOptions options_{};
	std::shared_ptr<Job> job_;
	int generation_ = 0;

	// what the tree shows; items point at these (stable addresses)
	struct Row {
		const FileResult* file = nullptr;
		const Hit* hit = nullptr; // null on a file row
		Rid item = R_INVALID_ID;
	};
	std::deque<FileResult> results_;
	std::deque<Row> rows_;
	size_t hit_count_ = 0;
	std::string searched_query_;
	Timer typing_timer_;
};

} // namespace ed
