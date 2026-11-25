// The three-pane merge resolver (IntelliJ style): ours | result | theirs in a
// splitter. The side panes show the file as each side has it, conflicts
// tinted, with » (take this side) and × (ignore it) at each conflict; the
// result in the middle is an editable editor. Conflicts are tracked by
// position through every edit (merge::MergeDoc), typing included.
// Files without markers (deleted on one side, binary) show git's stage
// blobs :2 (ours) and :3 (theirs) and can be taken whole.
#pragma once

#include "git/merge_doc.hpp"

#include <Raven.h>

#include <memory>
#include <string>

namespace ed {

class EditorApp;
class Git;
class LinePane;

class ConflictView {
public:
	ConflictView(EditorApp& app, Git& git);
	~ConflictView();
	void init(); // commands
	void open(const std::string& path); // relative to the repository root

private:
	bool build();
	bool open_in_front() const;
	void load(const std::string& path, std::string content);
	void fill_side(merge::Side side, const std::string& text, bool from_blob);
	void refresh_state();      // tints, actions, markers, labels (after every change)
	void replay_changes();     // MergeDoc changes into the result editor, as undoable edits
	void go_to(int index, bool focus_result);
	void decide(int index, merge::Side side, bool accept);
	void take_both(int index);
	void save_and_stage();
	void use_file(merge::Side side);
	void sync_scroll(merge::Side from);
	float map_line(float line, merge::Side from, merge::Side to) const;
	bool handle_key(const REvent& event);

	static void on_result_changed(Rid editor, void* user_data);
	static int on_result_event(Rid widget, const REvent* event, void* user_data);

	EditorApp& app_;
	Git& git_;
	Rid root_ = R_INVALID_ID, result_ = R_INVALID_ID;
	Rid title_ = R_INVALID_ID, progress_ = R_INVALID_ID, position_ = R_INVALID_ID;
	Rid ours_label_ = R_INVALID_ID, theirs_label_ = R_INVALID_ID;
	std::unique_ptr<LinePane> ours_, theirs_;
	merge::MergeDoc doc_;
	std::string path_;
	std::string kind_; // "both modified", "deleted by them"...
	bool crlf_ = false;
	bool applying_ = false, syncing_ = false;
	bool blobs_ = false; // no markers: the sides are the stage blobs
	int current_ = 0;
	std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

} // namespace ed
