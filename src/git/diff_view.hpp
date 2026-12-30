// Diff tabs: one per file and side (working tree / staged), shown in the
// active pane. Lines are painted by a LinePane: added lines green, removed
// red, the changed words of a pair emphasized, old and new line numbers.
// Hunks or single lines are staged, unstaged or discarded from here
// (`git apply [--cached] [-R]` with a patch built by diffmodel).
#pragma once

#include "git/diff_model.hpp"
#include "git/line_pane.hpp"
#include "session/ai_changes.hpp"

#include <Raven.h>

#include <filesystem>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace ed {

class EditorApp;
class Git;

// the rows of a unified diff for a LinePane: tints, signs, both line numbers, the changed words of
// a pair, syntax colors by the file of each header (the tabs, Git Studio's and the MRs' previews)
std::vector<LinePane::Row> diff_rows(const diffmodel::Diff& diff, const std::string& path, LinePane& pane, std::vector<std::string>* row_files = nullptr);
// a new file as a diff that adds all of it
std::string untracked_diff_text(const std::string& path, const std::string& content);

class DiffView {
public:
	DiffView(EditorApp& app, Git& git);
	~DiffView();
	void init(); // commands

	// shows the diff of a file (relative to the repository root); a tab already open is refreshed
	void open(const std::string& path, bool staged, bool untracked);
	// shows a diff text that comes from elsewhere (a commit, a Claude session), read-only.
	// base_dir: where the diff's paths are relative to (the repository root; default: the
	// current repository). mark_reviewed: offered in the context menu (Claude's Changes)
	void show(const std::string& key, const std::string& title, std::string_view text,
		const std::filesystem::path& base_dir = {}, std::function<void(const std::filesystem::path& file)> mark_reviewed = {});
	// what the agent changed, reviewed hunk by hunk (show): the buttons Reject, Ask to Change… and Accept
	struct Review {
		std::function<void(const std::filesystem::path& file)> accepted; // every hunk of the file was accepted
		// the hunk taken out of the file; the diff is shown again by its owner
		std::function<void(const std::filesystem::path& file, const session::AiHunk& hunk, bool created, bool deleted, bool old_no_newline, bool new_no_newline)> reject;
		std::function<void(const std::filesystem::path& file, int from, int to)> ask; // lines of the file (1-based)
		std::function<void()> refresh; // reads the diff again and shows it (show)
	};
	bool shown(const std::string& key) const { return find(key) != nullptr; }
	void refresh_reviews(); // the files changed: the reviews open are read again, the tab in front stays
	void set_review(const std::string& key, Review review);
	void test(const std::string& what); // EDITOR_RUN diff:<what>
	// after a git operation: the open tabs read their diff again
	void reload_all();

private:
	class Tab;
	enum class Action { Stage, Unstage, Discard };
	Tab* active() const;
	Tab* find(const std::string& key) const;
	Tab* create(const std::string& key);
	void apply(Tab& tab, Action action, bool lines_only);
	void forget(Tab* tab);
	enum class Decision { Accept, Reject, Ask };
	void decide(Tab& tab, Decision decision, int hunk = -1); // hunk -1: the one under the cursor
	void accept_all(Tab& tab);
	void load(Tab& tab, bool keep_view); // runs the diff again
	// the file of a row (absolute) and the new-side line for it (0-based)
	bool location_of(const Tab& tab, int row, std::filesystem::path& file, int& line) const;
	void open_row(Tab& tab, int row, bool other_pane);
	void open_context_menu(Tab& tab, int row, float x, float y);
	static void on_menu_item(Rid item, void* user_data);
	Rid menu_ = R_INVALID_ID;
	std::vector<std::function<void()>> menu_actions_;

	EditorApp& app_;
	Git& git_;
	std::vector<std::unique_ptr<Tab>> tabs_;
	std::set<std::string> quiet_; // keys whose next show() does not bring the tab to the front
	// callbacks that come late (git, the destroy of a tab) check it
	std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

} // namespace ed
