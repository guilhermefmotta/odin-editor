// "Waiting for you": the items of the inbox (inbox/inbox.hpp shows them). Some are kept across
// restarts in <config>/inbox.json (a routine's draft or result, a failed pipeline); the others
// are read from the sessions each time (a prompt, files to review, a stalled session) and only
// their dismissal is kept. One id per thing: the same thing told twice is one item.
#pragma once

#include "core/json.hpp"

#include <cstdint>
#include <filesystem>
#include <set>
#include <string>
#include <vector>

namespace ed::inbox {

namespace fs = std::filesystem;

struct Item {
	// question, permission, review, draft, result, stalled, paused, pipeline, conflict, waiting, approval
	std::string id, kind;
	std::string title;  // one line
	std::string body;   // Markdown (a draft: the text to approve)
	std::string session; // the session it is about ("" none)
	std::string who, emoji, mascot, color; // the teammate (its face)
	std::string dir;    // the repository / folder
	std::string workspace; // the name of the workspace its session belongs to ("" none known; WORKSPACES)
	int64_t time = 0;   // Unix seconds
	Json data;          // what its actions need (a draft's MR: dir, iid, thread)
	bool kept = false;  // in inbox.json (not read from the sessions)
};

// how urgent: what blocks someone first (a prompt, an approval asked by a tool), then the rest
int rank(const std::string& kind);
// "needs an answer", "to review", "draft"...: the chip of its row
std::string kind_label(const std::string& kind);

class Store {
public:
	bool load(const fs::path& file);
	bool save(const fs::path& file) const;
	// added, or replacing the one with its id; false when its id was dismissed (not shown again)
	bool add(Item item);
	bool remove(const std::string& id);
	const Item* find(const std::string& id) const;
	const std::vector<Item>& items() const { return items_; }
	// a computed item (or a kept one) the user dismissed: not shown again
	void dismiss(const std::string& id, int64_t now);
	bool dismissed(const std::string& id) const { return dismissed_.count(id) > 0; }
	// the oldest go: at most `max_items` kept, dismissals older than `max_age` seconds forgotten
	void prune(int64_t now, size_t max_items = 200, int64_t max_age = 30 * 24 * 3600);

private:
	std::vector<Item> items_;
	std::set<std::string> dismissed_;
	std::vector<std::pair<std::string, int64_t>> dismissed_at_; // for prune
};

// newest first within a rank, most urgent rank first
void sort_items(std::vector<Item>& items);

// an item as inbox.json keeps it (also what the background service sends the editor)
Json to_json(const Item& item);
// false when it has no id or kind
bool from_json(const Json& json, Item& item);

} // namespace ed::inbox
