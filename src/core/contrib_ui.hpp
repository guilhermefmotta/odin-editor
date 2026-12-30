// What the contribution registry (core/contrib.hpp) holds, drawn: status-bar items beside the fixed
// status.* widgets (ui/workspace.xml: status.contrib.left after the language server's state,
// status.contrib before the language), title-bar items in the header's right group (tb.contrib, before
// the LSP badge), sidebar sections as panels of the sidebar (Explorer::add_section, their id
// contrib::layout_id: [sidebar] order / hidden / shown and Settings › Sidebar know them like the others).
// A click runs the item's command with its args (CommandRegistry::execute). Redrawn once per batch of
// changes (the registry tells; the redraw is posted).
//
// Also the editor's side of the run-time MCP tools (mcp/tool_registry): the bridge's "mcp_tools" and
// "mcp_tool_call", and the events of the bus a plugin needs (core/signals_sources.cpp).
//
// Tests (EDITOR_RUN): contrib:add-status:<owner>|<id>|<text>|<tooltip>|<icon>|<command>|<args json>,
// contrib:add-title:… (the same), contrib:add-sidebar:<owner>|<id>|<title>|<panel json or @file>[|<command>],
// contrib:remove:<owner>[|<place>|<id>], contrib:click:<place>|<owner>|<id>[|<item>], contrib:dump,
// contrib:signals (prints the bus from here on),
// cmd:exec:<id>:<json args>, cmd:add-echo:<id> (a command that answers its args), mcp:add-echo:<name>
// (a run-time tool that echoes), mcp:tools (the --mcp server's tools/list and a call, through the IPC
// for real). In a JSON argument "%2C" is a comma (EDITOR_RUN splits its list at commas).
#pragma once

#include "app/module.hpp"
#include "core/contrib.hpp"
#include "core/raven.hpp"

#include <Raven.h>

#include <deque>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace ed {

class ContribUi : public Module {
public:
	explicit ContribUi(EditorApp& app);
	~ContribUi() override;
	void init() override;
	void shutdown() override;

	// EDITOR_RUN hooks (see above); false when `command` is not one of them
	bool test(const std::string& command);

private:
	struct Binding {
		ContribUi* self;
		contrib::Place place;
		std::string owner, id, item, action;
	};
	struct Section {
		std::string owner, id, layout_id;
		Rid content = R_INVALID_ID, list = R_INVALID_ID;
		std::string drawn; // the item's JSON it was drawn from (redrawn only when it changes)
		std::deque<Binding> bindings;
	};

	void schedule();
	void redraw();
	void draw_bar(contrib::Place place, Rid holder, const std::vector<const contrib::Item*>& items, std::deque<Binding>& bindings);
	void sync_sections();
	void draw_section(Section& section, const contrib::Item& item);
	Rid icon_texture(const std::string& icon);
	void clicked(const Binding& b);
	static void on_clicked(Rid button, void* user_data);
	void dump() const;

	int listener_ = 0;
	bool pending_ = false;
	Rid status_left_ = R_INVALID_ID, status_right_ = R_INVALID_ID, title_ = R_INVALID_ID;
	std::deque<Binding> status_bindings_, title_bindings_;
	std::vector<std::unique_ptr<Section>> sections_;
	std::map<std::string, Rid> textures_; // icons read from files, by path
	std::vector<std::string> drawn_status_, drawn_title_; // "owner/id text" of what is drawn (contrib:dump)
	std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

} // namespace ed
