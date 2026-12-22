// The Workspaces sheet: what the window shows at launch (no arguments) when there is a workspace,
// and "Workspace: Open Workspace…". Every workspace of WORKSPACES (its name, its folders, its AI
// sessions), the last active one selected: Enter / a double click opens it (WorkspacesPanel::
// activate), the arrows move, the filter narrows it, Esc closes (an empty editor). "New Workspace…"
// opens the New Workspace sheet (session/resume_picker: a folder and a first AI session); with no
// workspace at all, the launch goes there directly.
#pragma once

#include "app/module.hpp"

#include <Raven.h>

#include <memory>
#include <string>
#include <vector>

namespace ed {

class ModalPanel;
class RichList;

class WorkspaceStart : public Module {
public:
	explicit WorkspaceStart(EditorApp& app);
	~WorkspaceStart() override;
	void init() override;

	// the sheet, the last active workspace selected; false when there is no workspace (nothing shown)
	bool show();

	// EDITOR_RUN "wsstart:show", "wsstart:dump", "wsstart:open", "wsstart:new", "wsstart:filter:<text>",
	// "wsstart:select:<n>"
	void test(const std::string& what);

private:
	bool build();
	void fill();
	void open_selected();
	void new_workspace();

	std::unique_ptr<ModalPanel> modal_;
	std::unique_ptr<RichList> list_;
	Rid root_ = R_INVALID_ID, filter_ = R_INVALID_ID, count_ = R_INVALID_ID;
	std::vector<std::string> ids_; // the rows' workspaces, in order
	bool filling_ = false;
	std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

} // namespace ed
