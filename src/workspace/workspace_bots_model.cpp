#include "workspace/workspace_bots_model.hpp"

#include <algorithm>
#include <format>

namespace ed::wsbots {

using activity::Item;
using activity::Kind;
using activity::Need;
using activity::State;

std::string status_of(const Item& item, int64_t now) {
	const std::string ago = item.since > 0 ? " " + activity::elapsed(now - item.since) : std::string();
	switch (item.state) {
	case State::NeedsYou:
		if (item.need == Need::Permission) return "\xE2\x97\x86 permission"; // ◆
		if (item.need == Need::Question) return "\xE2\x97\x86 question";
		if (item.need == Need::Limit) return "\xE2\x97\x86 usage limit";
		if (item.need == Need::Conflict) return "\xE2\x97\x86 conflict";
		return "\xE2\x97\x86 needs you";
	case State::Error: return "! error";
	case State::Stuck: return "\xE2\x9A\xA0 stuck" + ago;       // ⚠
	case State::Working: return "\xE2\x97\x8F working" + ago;   // ●
	case State::Queued: return "\xE2\x98\xB0 queued";           // ☰
	case State::DoneUnread: return "\xE2\x9C\x93 done";         // ✓
	case State::Idle: break;
	}
	return "idle";
}

const char* tone_of(State state) {
	switch (state) {
	case State::NeedsYou:
	case State::Stuck: return "t-amber";
	case State::Error: return "t-red";
	case State::Working: return "t-emerald";
	case State::DoneUnread: return "t-cyan";
	case State::Queued:
	case State::Idle: break;
	}
	return "dim";
}

bool stoppable(const Item& item) {
	if (item.kind == Kind::QueuedTask) return item.id.starts_with("queued:amsg:");
	if (!item.open || item.session.empty()) return false;
	return item.state == State::NeedsYou || item.state == State::Working || item.state == State::Stuck;
}

Row row_of(const Item& item, int64_t now) {
	Row r;
	r.id = item.id;
	r.session = item.session;
	r.bot_id = item.bot_id;
	r.name = item.bot_name.empty() ? std::string("Bot") : item.bot_name;
	r.emoji = item.emoji;
	r.mascot = item.mascot;
	r.color = item.color;
	r.title = !item.title.empty() ? item.title : item.snippet;
	r.state = item.state;
	r.status = status_of(item, now);
	r.tone = tone_of(item.state);
	r.stoppable = stoppable(item);
	r.tip = r.name;
	if (!item.title.empty()) r.tip += " \xC2\xB7 " + item.title;
	if (!item.snippet.empty()) r.tip += "\n" + item.snippet;
	r.engines = item.engines;
	if (r.engines.size() > 1) {
		std::string all;
		for (const std::string& e : r.engines) all += (all.empty() ? "" : ", ") + e;
		r.tip += "\nruns on " + all;
	} else if (!item.engine.empty()) r.tip += "\n" + item.engine + (item.model.empty() ? std::string() : " / " + item.model);
	r.tip += "\nclick: go to it";
	return r;
}

Block block_of(const std::vector<const Item*>& items, int64_t now, bool show_idle) {
	Block b;
	for (const Item* item : items) {
		if (!item) continue;
		// the list says who works or waits: one that finished is at rest like an idle one, seen or not
		// (Activity keeps what is unread); with its tab closed it is history (Sessions)
		if (item->state == State::Idle || item->state == State::DoneUnread) {
			if (!item->open) continue;
			if (!show_idle) {
				++b.idle;
				continue;
			}
		}
		b.rows.push_back(row_of(*item, now));
	}
	return b;
}

bool expanded(int stored, bool current, const activity::Counts& counts) {
	if (stored == 0) return false;
	if (stored > 0) return true;
	return current || counts.needs_you > 0;
}

std::string structure(const Block& block) {
	std::string out = std::format("{}|", block.idle);
	for (const Row& r : block.rows) {
		out += std::format("{}:{}:{}:{}:{}", r.id, r.mascot, r.color, r.name, r.stoppable ? 1 : 0);
		for (const std::string& e : r.engines) out += "+" + e;
		out += ";";
	}
	return out;
}

std::string waiting_item(const std::vector<const Item*>& items) {
	for (const Item* item : items) {
		if (item && item->state == State::NeedsYou && (!item->session.empty() || !item->prompts.empty())) return item->id;
	}
	return {};
}

std::vector<std::string> needs_you_order(const activity::Model& model, const std::vector<std::string>& order) {
	std::vector<std::string> out;
	std::vector<std::string> seen_ws;
	auto add = [&](const std::string& ws) {
		for (const Item* item : model.of_workspace(ws)) {
			if (item->state == State::NeedsYou) out.push_back(item->id);
		}
	};
	for (const std::string& ws : order) {
		if (std::find(seen_ws.begin(), seen_ws.end(), ws) != seen_ws.end()) continue;
		seen_ws.push_back(ws);
		add(ws);
	}
	// the ones of no workspace in the list (a workspace closed meanwhile, an item of none)
	for (const Item* item : model.sorted()) {
		if (item->state != State::NeedsYou) continue;
		if (std::find(seen_ws.begin(), seen_ws.end(), item->workspace_id) != seen_ws.end()) continue;
		out.push_back(item->id);
	}
	return out;
}

std::string next_after(const std::vector<std::string>& ids, const activity::Model& model, const std::string& current) {
	if (ids.empty()) return {};
	for (size_t i = 0; i < ids.size(); ++i) {
		const Item* item = model.find(ids[i]);
		if (ids[i] == current || (item && !current.empty() && item->session == current)) return ids[(i + 1) % ids.size()];
	}
	return ids.front();
}

} // namespace ed::wsbots
