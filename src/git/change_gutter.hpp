// Marks in the line-number margin of every open file showing how it differs
// from HEAD: a green bar on added lines, a blue one on modified lines, a red
// wedge where lines were removed. The text compared is the editor's, so unsaved
// edits show as you type (after the typing pause).
//
// The HEAD version of each file is read once (`git show HEAD:path` on Git's
// queue) and again only when HEAD moves; the diff itself runs on a worker
// (common prefix / suffix trimmed, then Myers on what is left), so a keystroke
// never waits for git nor for the comparison.
#pragma once

#include <Raven.h>

#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace ed {

class EditorApp;
class Document;
class Git;

class ChangeGutter {
public:
	ChangeGutter(EditorApp& app, Git& git);
	~ChangeGutter();
	ChangeGutter(const ChangeGutter&) = delete;
	ChangeGutter& operator=(const ChangeGutter&) = delete;

	// git status refreshed: HEAD may have moved, files may have become tracked
	void on_status();
	// the text of a document changed (typing pause, reload) or it was opened
	void document_changed(Document& doc);
	// a new repository (or none): everything is read again
	void reset();

	// exposed for the unit tests: one mark per line of `current` (0 = none)
	static std::vector<uint32_t> compute(const std::vector<std::string>& base, const std::string& current);

private:
	struct State {
		std::string relative; // path in the repository
		std::shared_ptr<const std::vector<std::string>> base; // HEAD's lines; null until read
		bool loading = false;
		bool untracked = false; // not in HEAD: every line is new
		int generation = 0;     // a newer diff makes older results stale
	};
	void load_base(Rid editor, State& state);
	void diff(Rid editor, State& state);

	EditorApp& app_;
	Git& git_;
	std::unordered_map<Rid, State> states_;
	std::string head_;
	bool asking_head_ = false;
	std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

} // namespace ed
