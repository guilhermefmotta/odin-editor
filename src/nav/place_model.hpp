// Instant return to place (docs/plans/multitasking.md B2c, B2d, M6), the pure part (no widgets):
//
//   Place    where the user is: a workspace and the session tab in front of it ("" none: files, a diff)
//   Mru      the places most recently used, across every workspace (the switcher's order), newest first,
//            kept in <config>/places-mru.json so it survives a restart. A session is one entry whatever
//            its workspace; a workspace is an entry of its own when it was shown with no session in front.
//   History  Back / Forward over places (sessions and workspaces), as a browser's: leaving a place pushes
//            it (with where its chat was: session/view_state's ViewPlace), Back pops it and pushes the
//            place left on Forward; a new place after a Back clears Forward.
//   rank     the switcher's filter: fzf's ranking (core/fuzzy) over each row's text, ties in MRU order.
#pragma once

#include "session/view_state.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ed::nav {

struct Place {
	std::string workspace; // its id ("" no workspace yet)
	std::string session;   // the session key in front ("" none)
	bool empty() const { return workspace.empty() && session.empty(); }
	// the same entry of the MRU / history: the same session (wherever it is now), else the same workspace
	bool same(const Place& other) const;
	bool operator==(const Place&) const = default;
};

struct MruEntry {
	Place place;
	int64_t used_ms = 0; // when it was last in front (epoch ms)
};

class Mru {
public:
	explicit Mru(size_t cap = 200) : cap_(cap) {}
	// to the front (its entry moves; a session's workspace follows the session)
	void touch(const Place& place, int64_t now_ms);
	// a session forgotten (removed from Odin), a workspace closed (its own entry; its sessions stay)
	bool remove_session(const std::string& key);
	bool remove_workspace(const std::string& id);
	const std::vector<MruEntry>& entries() const { return entries_; }
	// the position of a place's entry (-1 none)
	int index_of(const Place& place) const;
	std::string to_json() const;
	bool from_json(std::string_view text);
	bool dirty() const { return dirty_; }
	void clean() { dirty_ = false; }

private:
	size_t cap_;
	std::vector<MruEntry> entries_;
	bool dirty_ = false;
};

// a stop of the Back / Forward history: a place and where its chat was when it was left
struct Stop {
	Place place;
	std::optional<session::ViewPlace> chat;
};

class History {
public:
	explicit History(size_t cap = 100) : cap_(cap) {}
	// the user left `from` for another place (not by Back / Forward): Back goes there; Forward is cleared
	void left(Stop from);
	// Back from `here`: the stop to go to (`here` goes on Forward); places `valid` refuses (a closed
	// workspace, a removed session) and `here` itself are skipped. nullopt: none
	std::optional<Stop> back(Stop here, const std::function<bool(const Place&)>& valid);
	std::optional<Stop> forward(Stop here, const std::function<bool(const Place&)>& valid);
	const std::vector<Stop>& back_stops() const { return back_; }
	const std::vector<Stop>& forward_stops() const { return forward_; }
	void clear();

private:
	std::optional<Stop> step(std::vector<Stop>& from, std::vector<Stop>& to, Stop here, const std::function<bool(const Place&)>& valid);
	size_t cap_;
	std::vector<Stop> back_, forward_;
};

// the rows' order for a filter: indices into `texts`, best first (fzf's score, then shorter, then the
// earlier row: the MRU order); an empty query: every row in order. At most `limit`.
std::vector<size_t> rank(const std::vector<std::string>& texts, std::string_view query, size_t limit = 200);

} // namespace ed::nav
