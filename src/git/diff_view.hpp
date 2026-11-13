// Diff tabs: one per file and side (working tree / staged), shown in the
// active pane. Lines are painted by a LinePane: added lines green, removed
// red, the changed words of a pair emphasized, old and new line numbers.
// Hunks or single lines are staged, unstaged or discarded from here
// (`git apply [--cached] [-R]` with a patch built by diffmodel).
#pragma once

#include <Raven.h>

#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace ed {

class EditorApp;
class Git;

class DiffView {
public:
	DiffView(EditorApp& app, Git& git);
	~DiffView();
	void init(); // commands

	// shows the diff of a file (relative to the repository root); a tab already open is refreshed
	void open(const std::string& path, bool staged, bool untracked);
	// shows a diff text that comes from elsewhere (a commit), read-only
	void show(const std::string& key, const std::string& title, std::string_view text);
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
	void load(Tab& tab, bool keep_view); // runs the diff again

	EditorApp& app_;
	Git& git_;
	std::vector<std::unique_ptr<Tab>> tabs_;
	// callbacks that come late (git, the destroy of a tab) check it
	std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

} // namespace ed
