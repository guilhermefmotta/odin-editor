// The contribution registry (docs/plans/plugins.md G4): status-bar items, title-bar items and sidebar
// sections that any module, and the plugin manager for its plugins, adds, updates and removes at run
// time, each keyed by its owner ("acme.docker-tools", "odin.test") and an id of the owner's. The fixed
// widgets of ui/workspace.xml (status.*, the header's buttons) stay as they are: contributed items are
// drawn beside them (core/contrib_ui.cpp), in their order.
//
//   Status / Title item: text, tooltip, icon, a command run on click (with its JSON args), a tone,
//     an order (`priority`: higher first), a side of the status bar ("left": after the language
//     server's state; "right", the default: before the language and the indent).
//   Sidebar section: a title and its content as an extended panel JSON v1 (panels/panel_model.hpp)
//     plus `command`: what a click on an item runs, with { section, item[, action] } as its args
//     (an item's own "command" / "args" win). Its id in [sidebar] order / hidden is layout_id().
//
// The host protocol's ui.status.set / ui.title.set / ui.sidebar.set (G3) map 1:1 onto from_json().
//
// Icons: a built-in name ("git", "sparkle": ui/icons/<name>.svg) or a file path (an .svg or a
// .png of the plugin's folder). Tones are the theme's own colours (Cupertino in every theme):
// "", "muted", "dim", "accent", "amber", "red", "emerald", "cyan", "violet".
//
// Pure code (no Raven), UI thread: unit-tested (tests/unit_contrib.cpp).
#pragma once

#include "core/json.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace ed::contrib {

enum class Place { Status, Title, Sidebar };
const char* place_key(Place place); // "status", "title", "sidebar"
bool place_from(std::string_view key, Place& place);

struct Item {
	std::string owner, id; // the key (with the place)
	Place place = Place::Status;
	std::string text, tooltip, icon;
	std::string command; // run on click ("" none)
	Json args;           // its arguments (CommandRegistry::execute)
	int priority = 0;    // higher first; the same: the order they were added in
	std::string align = "right"; // status bar: "left" / "right"
	std::string tone;    // "" (the bar's own), "muted", "dim", "accent", "amber", "red", "emerald", "cyan", "violet"
	bool visible = true;
	// sidebar sections
	std::string title; // "DOCKER" (shown upper case)
	Json panel;        // panel JSON v1 ({ version, items: [...] }), extended with items' own command / args
	uint64_t seq = 0;  // the order it was first added in (set by the registry)
	bool operator==(const Item& o) const {
		return owner == o.owner && id == o.id && place == o.place && text == o.text && tooltip == o.tooltip && icon == o.icon &&
			command == o.command && args.dump() == o.args.dump() && priority == o.priority && align == o.align && tone == o.tone &&
			visible == o.visible && title == o.title && panel.dump() == o.panel.dump();
	}
};

// a sidebar section's id in the layout ([sidebar] order / hidden / shown): "contrib.<owner>.<id>"
std::string layout_id(std::string_view owner, std::string_view id);
// a valid owner / id: 1..128 of [A-Za-z0-9._-]
bool valid_key(std::string_view key);
bool valid_tone(std::string_view tone);

// { id, text, tooltip, icon, command, args, priority, align, tone, visible, title, panel } -> an Item
// (unknown fields ignored); false with `error` when it cannot be one (no id, a bad id / tone...)
bool from_json(std::string_view owner, Place place, const Json& json, Item& out, std::string& error);
Json to_json(const Item& item);

class Registry {
public:
	// adds or updates (same owner, place and id); false with `error` when invalid. Listeners are told
	// only when something changed.
	bool set(Item item, std::string* error = nullptr);
	bool remove(std::string_view owner, Place place, std::string_view id);
	// everything an owner added (a plugin disabled / uninstalled); how many went
	size_t remove_owner(std::string_view owner);
	void clear();

	const Item* find(std::string_view owner, Place place, std::string_view id) const;
	// a sidebar section by its layout id
	const Item* sidebar_by_layout_id(std::string_view layout_id) const;
	// a place's visible items in their order (priority, higher first; then the order added)
	std::vector<const Item*> items(Place place) const;
	size_t size() const { return items_.size(); }
	uint64_t revision() const { return revision_; }
	// every item, as JSON ({ status: [...], title: [...], sidebar: [...] }), in order
	Json dump() const;

	// told after each change (UI thread); returns an id for unsubscribe
	int subscribe(std::function<void()> listener);
	void unsubscribe(int id);

private:
	void changed();
	std::vector<Item> items_;
	uint64_t revision_ = 0, next_seq_ = 1;
	std::map<int, std::function<void()>> listeners_;
	int next_listener_ = 1;
};

// the editor's one registry
Registry& registry();

} // namespace ed::contrib
