// "Compare Writers": the modal for a file two bots (or a bot and the user) changed at the same
// time, on every engine. Base (the ledger's baseline) / A (the earlier writer's last write, the
// post-write snapshot the ledger keeps per writer) / B (the file now, the later writer's), part by
// part (model: workspace/conflict_model):
//
//  - per part: Take A, Take B, Take Both, Edit (the part's text by hand);
//  - Apply writes the result only when the file is still B (nothing wrote it meanwhile), through
//    the editor's own change path (the ledger records it), and the ledger keeps what was chosen;
//  - Ask A / Ask B sends the conflict (every part's three versions) to that bot's session.
//
// Opened from the review (a file's menu: "Compare Writers…") and from the overlap warning's
// Activity item. EDITOR_RUN "conflict:open:<path>", "conflict:dump", "conflict:take:<n>:<a|b|both>",
// "conflict:edit:<n>:<text>", "conflict:apply", "conflict:ask:<a|b>", "conflict:pick:<n>" (A: the
// n-th writer of the picker), "conflict:close", "conflict:merged:<path>" (open_merged), "conflict:undo".
#pragma once

#include <memory>
#include <string>

namespace ed {

class EditorApp;

class ConflictSheet {
public:
	explicit ConflictSheet(EditorApp& app);
	~ConflictSheet();
	ConflictSheet(const ConflictSheet&) = delete;
	ConflictSheet& operator=(const ConflictSheet&) = delete;

	// `workspace`'s entry for `path` (absolute; "" the shown workspace; another one is switched to
	// first); false (a status line says why) when it has no two writers with a snapshot to compare.
	// A: the writer it is in conflict with, else the latest other one; "A ▾" lists every writer of the
	// file to pick from, those of the other workspaces sharing the folder too (read only: their
	// ledgers are never written, the resolution is kept in this workspace's entry)
	bool open(const std::string& path, const std::string& workspace = {});
	// how Odin merged `path` by itself (workspace/conflict_resolver), read only: base / A / B as they were,
	// each part's merged lines; Undo Merge puts the file back as B left it
	bool open_merged(const std::string& path, const std::string& workspace = {});
	bool is_open() const;
	void test(const std::string& what);

	// the one sheet of the app
	static ConflictSheet& of(EditorApp& app);

private:
	struct Impl;
	std::unique_ptr<Impl> impl_;
};

} // namespace ed
