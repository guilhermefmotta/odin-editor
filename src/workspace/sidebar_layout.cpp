#include "workspace/sidebar_layout.hpp"

#include <algorithm>

namespace ed::sidebar {

namespace {

std::string trimmed(std::string_view s) {
	while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
	while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
	return std::string(s);
}

// the ids of older versions
std::string renamed(std::string id) {
	if (id == "panel.claude" || id == "claude") return kLive;
	return id;
}

std::vector<std::string> clean(std::vector<std::string> ids) {
	std::vector<std::string> out;
	for (std::string& raw : ids) {
		std::string id = renamed(trimmed(raw));
		// PLACES is a group of the FILE EXPLORER now ("Session places"): an older order / hidden / shown
		// list naming it is read without it
		if (id == kPlaces) continue;
		if (id.empty() || std::find(out.begin(), out.end(), id) != out.end()) continue;
		out.push_back(std::move(id));
	}
	return out;
}

bool contains(const std::vector<std::string>& list, std::string_view id) { return std::find(list.begin(), list.end(), id) != list.end(); }

} // namespace

const std::vector<PanelInfo>& builtin_panels() {
	static const std::vector<PanelInfo> panels = {
		{ kTeam, "Team & Bots", "Maestro and your bots, drawn: who is at work, who called whom; a click opens a bot's specification" },
		{ kFiles, "File Explorer", "Off by default (View: Files\xE2\x80\xA6 shows the tree in a modal): the project's folders, its filter, new file / folder" },
		{ kWorkspaces, "Workspaces", "This window's workspaces (folders, tabs, AI sessions) and the bots working in each: a click switches to one" },
		{ kAi, "AI Sessions", "Off by default (AI: Sessions of This Workspace\xE2\x80\xA6 shows them in a modal): the sessions of this workspace, on every engine" },
		{ kLive, "Live Bots", "Off by default: bots running outside this window (a terminal, another window), on every engine" },
		{ kOutline, "Outline / Symbols", "Off by default (View: Outline / Symbols\xE2\x80\xA6 shows them in a modal): the symbols of the current file" },
	};
	return panels;
}

const PanelInfo* builtin(std::string_view id) {
	for (const PanelInfo& p : builtin_panels()) {
		if (p.id == id) return &p;
	}
	return nullptr;
}

std::string external_id(std::string_view panel_id) { return "panel." + std::string(panel_id); }

std::vector<std::string> default_order(const std::vector<std::string>& externals) {
	std::vector<std::string> out;
	for (const PanelInfo& p : builtin_panels()) {
		if (p.id == kOutline) {
			for (const std::string& x : externals) {
				if (!contains(out, x) && x != kOutline) out.push_back(x);
			}
		}
		out.push_back(p.id);
	}
	return out;
}

bool off_by_default(std::string_view id) { return id == kFiles || id == kLive || id == kAi || id == kOutline; }

bool Layout::is_hidden(std::string_view id) const {
	if (off_by_default(id)) return !contains(shown, id) || contains(hidden, id);
	return contains(hidden, id);
}

bool Layout::set_hidden(std::string_view id, bool hide) {
	if (id.empty() || is_hidden(id) == hide) return false;
	if (off_by_default(id)) {
		// on only while `shown` names it (an older `hidden` entry goes with turning it on)
		if (hide) std::erase(shown, std::string(id));
		else {
			std::erase(hidden, std::string(id));
			shown.emplace_back(id);
		}
		return true;
	}
	if (hide) hidden.emplace_back(id);
	else std::erase(hidden, std::string(id));
	return true;
}

std::vector<std::string> Layout::arrange(const std::vector<std::string>& present) const {
	std::vector<std::string> out;
	for (const std::string& id : order) {
		if (contains(present, id) && !contains(out, id)) out.push_back(id);
	}
	// the ones the order does not name: after the panel before them by default (else first)
	for (size_t i = 0; i < present.size(); ++i) {
		const std::string& id = present[i];
		if (contains(out, id)) continue;
		size_t at = 0;
		for (size_t j = i; j-- > 0;) {
			const auto it = std::find(out.begin(), out.end(), present[j]);
			if (it != out.end()) {
				at = static_cast<size_t>(it - out.begin()) + 1;
				break;
			}
		}
		out.insert(out.begin() + static_cast<std::ptrdiff_t>(at), id);
	}
	return out;
}

bool Layout::move(const std::vector<std::string>& present, std::string_view id, size_t to) {
	std::vector<std::string> list = arrange(present);
	const auto it = std::find(list.begin(), list.end(), id);
	if (it == list.end()) return false;
	const size_t from = static_cast<size_t>(it - list.begin());
	to = std::min(to, list.size() - 1);
	std::vector<std::string> next = list;
	std::string moved = std::move(next[from]);
	next.erase(next.begin() + static_cast<std::ptrdiff_t>(from));
	next.insert(next.begin() + static_cast<std::ptrdiff_t>(to), std::move(moved));
	if (next == list) return false;
	// the ids of panels not there now keep their place at the end
	for (const std::string& kept : order) {
		if (!contains(next, kept)) next.push_back(kept);
	}
	const bool changed = next != order;
	order = std::move(next);
	return changed;
}

Layout normalized(std::vector<std::string> order, std::vector<std::string> hidden, std::vector<std::string> shown) {
	Layout l;
	l.order = clean(std::move(order));
	l.hidden = clean(std::move(hidden));
	// only the panels that are off by default are turned on by it
	l.shown = clean(std::move(shown));
	std::erase_if(l.shown, [](const std::string& id) { return !off_by_default(id); });
	return l;
}

} // namespace ed::sidebar
