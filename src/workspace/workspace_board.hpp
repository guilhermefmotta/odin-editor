// The Workspace board ("Workspaces: Board…", Mod+Alt+Shift+K, the Workspaces table's "Board…";
// docs/plans/multitasking.md B1c): a kanban of every workspace, in a modal. Each card sits in the
// column its activity puts it in (workspace/workspace_board_model: Todo · In progress · In review ·
// Done, derived as the Workspaces table's state), or the one the user dragged it to (kept in
// workspaces.json until the derived state moves on); pinned cards sit in a strip on top. A card lists
// its bots (the activity model's items of that workspace: face, status, task, model, time): a click
// on one jumps to it, a click on the card opens the workspace. A search box filters by name, folders,
// branch and the bots' names and tasks (fzf's syntax).
//
// What it shows comes from WORKSPACES (the list), the activity model (the bots, live) and a few facts
// read on a worker when it opens (each workspace's branch, its sessions' records, its change ledger).
#pragma once

#include "app/module.hpp"
#include "core/raven.hpp"
#include "workspace/workspace_board_model.hpp"

#include <Raven.h>

#include <map>
#include <memory>
#include <string>
#include <vector>

namespace ed {

class ModalPanel;
class WorkspaceBoardView;

class WorkspaceBoard : public Module {
public:
	explicit WorkspaceBoard(EditorApp& app);
	~WorkspaceBoard() override;
	void init() override;
	void shutdown() override;

	void show();
	bool is_open() const;

	// EDITOR_RUN "wsboard:open", "dump" (the columns and cards, their boxes in the window), "move:<n>:<column>"
	// (card n in dump order to todo / in-progress / in-review / done / pinned / unpin / auto), "filter:<text>",
	// "older" (Show Older), "open:<n>" (the card clicked), "bot:<n>:<k>" (its k-th bot clicked), "fold:<n>", "close"
	void test(const std::string& what);

	struct Facts {
		std::string branch;
		int sessions = 0, changes = 0, unreviewed = 0;
		bool missing = false;
	};

private:
	bool build();
	void read_facts();
	void rebuild(); // the board from the list, the facts and the activity model
	void fill();
	void drop(const std::string& id, int column); // column -1: Pinned
	void set_stage(const std::string& id, wsboard::Stage target);
	void set_pinned(const std::string& id, bool pinned);
	void reset(const std::string& id);
	void open_card(const std::string& id);
	void open_bot(const std::string& item);
	void menu(const std::string& id, float x, float y);
	void clear_stale(const std::vector<std::string>& ids);
	std::vector<const wsboard::Card*> ordered() const; // dump order: pinned, then each column top to bottom

	std::unique_ptr<ModalPanel> modal_;
	std::unique_ptr<WorkspaceBoardView> view_;
	Rid root_ = R_INVALID_ID, filter_ = R_INVALID_ID, older_ = R_INVALID_ID, table_ = R_INVALID_ID, count_ = R_INVALID_ID;
	Rid menu_ = R_INVALID_ID;
	std::string menu_id_;
	wsboard::Board board_;
	std::map<std::string, Facts> facts_;
	bool facts_read_ = false, show_older_ = false, filling_ = false;
	int listener_ = -1;
	Timer tick_;
	std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

} // namespace ed
