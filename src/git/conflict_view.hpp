// Merge conflicts, the way IntelliJ IDEA resolves them:
//
// - ConflictList: a dialog with every conflicted file of the merge / rebase /
//   cherry-pick (yours and theirs: modified, added, deleted), Accept Yours /
//   Accept Theirs for the selection and Merge… for one file.
// - ConflictView: the 3-way merge of one file in an editor tab: yours (read-only)
//   | result (editable, starting from the common ancestor) | theirs (read-only),
//   with the change blocks colored (conflict, modified, added, deleted), bands
//   linking each block to its place in the result, » / « to apply a side and ✕ to
//   ignore it, the three panes scrolling together, block by block
//   (model: merge3::Merge).
#pragma once

#include "core/raven.hpp"
#include "git/merge3.hpp"

#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace ed {

class EditorApp;
class Git;
class LinePane;
class ModalPanel;

class ConflictView {
public:
	ConflictView(EditorApp& app, Git& git);
	~ConflictView();
	void init(); // commands
	void open(const std::string& path); // relative to the repository root
	bool visible() const { return open_in_front(); }

private:
	using Side = merge3::Side;
	struct Gutter; // a painted strip between two panes

	bool build();
	bool open_in_front() const;
	void load(const std::string& path, std::string base, std::string ours, std::string theirs);
	void fill_sides();
	void refresh();        // tints, the result's backgrounds, counters (after every change)
	void replay_changes(); // the model's changes into the result editor (undoable there)
	void go_to(int chunk);
	void apply(int chunk, Side side);
	void ignore(int chunk, Side side);
	void apply_non_conflicting(bool all, Side side);
	void accept_file(Side side);
	void save_and_stage();
	void after_save(const std::filesystem::path& file, bool written);
	void close();
	// the three panes follow the one that scrolled, block by block
	void sync_from(int pane); // 0 ours, 1 result, 2 theirs
	float map_line(float line, int from, int to) const;
	float result_top() const;
	void repaint_gutters() const;
	bool handle_key(const REvent& event);
	bool gutter_event(bool left, const REvent& event);
	void paint_gutter(bool left, RPainter* painter, float width, float height);
	void paint_map(bool left, RPainter* painter, float width, float height);

	static void on_result_changed(Rid editor, void* user_data);
	static int on_result_event(Rid widget, const REvent* event, void* user_data);

	EditorApp& app_;
	Git& git_;
	Rid root_ = R_INVALID_ID, result_ = R_INVALID_ID;
	Rid counter_ = R_INVALID_ID, position_ = R_INVALID_ID, words_ = R_INVALID_ID;
	Rid ours_label_ = R_INVALID_ID, theirs_label_ = R_INVALID_ID, title_ = R_INVALID_ID;
	Rid gutters_[2] = { R_INVALID_ID, R_INVALID_ID }, maps_[2] = { R_INVALID_ID, R_INVALID_ID };
	std::unique_ptr<LinePane> ours_, theirs_;
	merge3::Merge doc_;
	std::string path_;
	std::string kind_; // "both modified", "deleted by them"...
	int highlight_ = 0; // 0 words, 1 lines, 2 none
	bool applying_ = false, syncing_ = false;
	int current_ = 0;
	std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

// The conflicted files of the repository: Accept Yours / Accept Theirs / Merge…
class ConflictList {
public:
	ConflictList(EditorApp& app, Git& git, ConflictView& view);
	~ConflictList();
	void open();
	void refresh(); // the repository's status changed
	bool visible() const;

private:
	struct Row;
	void build();
	std::vector<std::string> selection() const;
	void accept(bool yours);
	void merge_selected();

	EditorApp& app_;
	Git& git_;
	ConflictView& view_;
	std::unique_ptr<ModalPanel> modal_;
	Rid list_ = R_INVALID_ID, header_ = R_INVALID_ID;
	std::vector<std::unique_ptr<Row>> rows_;
	std::vector<std::string> checked_;
	std::string focused_;
};

} // namespace ed
