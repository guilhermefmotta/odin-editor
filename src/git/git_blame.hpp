// Git blame as a column at the left of the line numbers of an editor
// (Rtext_editor_set_line_annotations). Per document, toggled with Mod+Alt+L.
// The text of the buffer goes to `git blame --contents -`, so lines edited and
// not saved show as "not committed"; the annotations follow edits, and the
// blame is taken again after a save or a git operation.
#pragma once

#include "git/git_model.hpp"

#include <Raven.h>

#include <memory>
#include <string>
#include <unordered_map>

namespace ed {

class Document;
class EditorApp;
class Git;

class GitBlame {
public:
	GitBlame(EditorApp& app, Git& git) : app_(app), git_(git) {}

	void toggle();      // the current document
	void on_status();   // a save or a git operation: blame the shown documents again
	void reset();       // another repository
	void show_line_details(); // the status bar: who changed the cursor line
	void open_line_commit();  // `git show` of the cursor line's commit

private:
	struct State {
		bool pending = false, again = false, announce = true;
		std::size_t text_hash = 0;
		std::shared_ptr<gitmodel::FileBlame> blame;
	};
	void load(Document& doc);
	void apply(Rid editor, const gitmodel::FileBlame& blame);
	const gitmodel::BlameEntry* entry_at_cursor() const;

	EditorApp& app_;
	Git& git_;
	std::unordered_map<Rid, State> states_; // editors with blame on
	std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

} // namespace ed
