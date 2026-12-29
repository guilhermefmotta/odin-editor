#include "activity/activity_model.hpp"

#include "core/json.hpp"

#include <algorithm>
#include <format>

namespace ed::activity {

const char* kind_key(Kind kind) {
	switch (kind) {
	case Kind::Session: return "session";
	case Kind::Delegation: return "delegation";
	case Kind::DirectRun: return "direct";
	case Kind::FlowStep: return "flow";
	case Kind::Routine: return "routine";
	case Kind::QueuedTask: return "queued";
	case Kind::Fork: return "parallel";
	case Kind::Conflict: return "conflict";
	}
	return "session";
}

const char* state_key(State state) {
	switch (state) {
	case State::NeedsYou: return "needs-you";
	case State::Error: return "error";
	case State::Stuck: return "stuck";
	case State::Working: return "working";
	case State::Queued: return "queued";
	case State::DoneUnread: return "done-unread";
	case State::Idle: return "idle";
	}
	return "idle";
}

const char* need_key(Need need) {
	switch (need) {
	case Need::None: return "";
	case Need::Permission: return "permission";
	case Need::Question: return "question";
	case Need::McpAsk: return "mcp-ask";
	case Need::Deferred: return "deferred";
	case Need::Status: return "status";
	case Need::Limit: return "limit";
	case Need::Conflict: return "conflict";
	}
	return "";
}

const char* state_title(State state) {
	switch (state) {
	case State::NeedsYou: return "NEEDS YOU";
	case State::Error: return "ERROR";
	case State::Stuck: return "STUCK";
	case State::Working: return "WORKING";
	case State::Queued: return "QUEUED";
	case State::DoneUnread: return "DONE \xC2\xB7 UNREAD";
	case State::Idle: return "IDLE";
	}
	return "";
}

std::optional<State> state_from(std::string_view key) {
	for (State s : { State::NeedsYou, State::Error, State::Stuck, State::Working, State::Queued, State::DoneUnread, State::Idle }) {
		if (key == state_key(s)) return s;
	}
	return std::nullopt;
}

State derive(const Signals& s, Need* need) {
	Need n = Need::None;
	State st = State::Idle;
	if (s.prompts > 0) n = s.question ? Need::Question : Need::Permission;
	else if (s.asks > 0) n = s.deferred ? Need::Deferred : Need::McpAsk;
	else if (s.paused && !s.auto_resume) n = Need::Limit;
	else if (s.status_waiting && !s.busy) n = Need::Status;
	if (n != Need::None) st = State::NeedsYou;
	else if (s.failed) st = State::Error;
	else if (s.stuck) st = State::Stuck;
	else if (s.busy) st = State::Working;
	else if (s.queued || (s.paused && s.auto_resume)) st = State::Queued;
	else if (s.unread) st = State::DoneUnread;
	if (need) *need = n;
	return st;
}

bool before(const Item& a, const Item& b) {
	if (a.state != b.state) return a.state < b.state;
	if (a.state == State::DoneUnread || a.state == State::Idle) {
		if (a.finished_at != b.finished_at) return a.finished_at > b.finished_at;
	} else if (a.since != b.since) {
		// unknown starts (0) last
		if (a.since == 0 || b.since == 0) return a.since != 0;
		return a.since < b.since;
	}
	if (a.title != b.title) return a.title < b.title;
	return a.id < b.id;
}

// ---- Model ----

bool Model::upsert(Item item) {
	auto it = items_.find(item.id);
	if (it != items_.end()) {
		if (it->second == item) return false;
		it->second = std::move(item);
	} else {
		std::string id = item.id;
		items_.emplace(std::move(id), std::move(item));
	}
	++revision_;
	return true;
}

bool Model::remove(const std::string& id) {
	if (items_.erase(id) == 0) return false;
	++revision_;
	return true;
}

size_t Model::retain(std::string_view prefix, const std::vector<std::string>& keep) {
	size_t gone = 0;
	for (auto it = items_.begin(); it != items_.end();) {
		if (it->first.starts_with(prefix) && std::find(keep.begin(), keep.end(), it->first) == keep.end()) {
			it = items_.erase(it);
			++gone;
		} else {
			++it;
		}
	}
	if (gone) ++revision_;
	return gone;
}

const Item* Model::find(const std::string& id) const {
	const auto it = items_.find(id);
	return it == items_.end() ? nullptr : &it->second;
}

const Item* Model::of_session(const std::string& key) const {
	if (key.empty()) return nullptr;
	if (const Item* i = find(key); i && i->session == key) return i;
	for (const auto& [id, item] : items_) {
		if (item.session == key) return &item;
	}
	return nullptr;
}

std::vector<const Item*> Model::sorted(const std::string& workspace) const {
	std::vector<const Item*> out;
	out.reserve(items_.size());
	for (const auto& [id, item] : items_) {
		if (workspace.empty() || item.workspace_id == workspace) out.push_back(&item);
	}
	std::sort(out.begin(), out.end(), [](const Item* a, const Item* b) { return before(*a, *b); });
	return out;
}

namespace {
void add(Counts& c, const Item& i) {
	switch (i.state) {
	case State::NeedsYou: ++c.needs_you; break;
	case State::Error: ++c.error; break;
	case State::Stuck: ++c.stuck; break;
	case State::Working: ++c.working; break;
	case State::Queued: ++c.queued; break;
	case State::DoneUnread: ++c.unread; break;
	case State::Idle: ++c.idle; break;
	}
	if (i.open) ++c.open;
}
} // namespace

Counts Model::counts(const std::string& workspace) const {
	Counts c;
	for (const auto& [id, item] : items_) {
		if (workspace.empty() || item.workspace_id == workspace) add(c, item);
	}
	return c;
}

std::map<std::string, Counts> Model::counts_by_workspace() const {
	std::map<std::string, Counts> out;
	for (const auto& [id, item] : items_) add(out[item.workspace_id], item);
	return out;
}

int Model::subscribe(std::function<void()> fn) {
	listeners_.emplace_back(++next_listener_, std::move(fn));
	return next_listener_;
}

void Model::unsubscribe(int id) {
	std::erase_if(listeners_, [id](const auto& l) { return l.first == id; });
}

bool Model::notify() {
	if (notified_ == revision_) return false;
	notified_ = revision_;
	// a listener may subscribe / unsubscribe while told: a copy
	const auto listeners = listeners_;
	for (const auto& [id, fn] : listeners) {
		if (fn) fn();
	}
	return true;
}

// ---- SeenStore ----

void SeenStore::finished(const std::string& key, int64_t when, bool failed) {
	Entry& e = entries_[key];
	const Entry before = e;
	e.finished_at = std::max(e.finished_at, when);
	e.failed = failed;
	if (!(before == e)) dirty_ = true;
}

void SeenStore::started(const std::string& key) {
	const auto it = entries_.find(key);
	if (it == entries_.end()) return;
	// what it said before was news until now: a new turn makes it old
	if (it->second.seen_at < it->second.finished_at || it->second.failed) {
		it->second.seen_at = it->second.finished_at;
		it->second.failed = false;
		dirty_ = true;
	}
}

void SeenStore::seen(const std::string& key, int64_t when) {
	const auto it = entries_.find(key);
	if (it == entries_.end() || it->second.seen_at >= it->second.finished_at) return;
	it->second.seen_at = std::max(when, it->second.finished_at);
	dirty_ = true;
}

void SeenStore::forget(const std::string& key) {
	if (entries_.erase(key)) dirty_ = true;
}

bool SeenStore::unread(const std::string& key) const {
	const Entry* e = find(key);
	return e && !e->failed && e->finished_at > e->seen_at;
}

bool SeenStore::failed_unread(const std::string& key) const {
	const Entry* e = find(key);
	return e && e->failed && e->finished_at > e->seen_at;
}

const SeenStore::Entry* SeenStore::find(const std::string& key) const {
	const auto it = entries_.find(key);
	return it == entries_.end() ? nullptr : &it->second;
}

size_t SeenStore::prune(int64_t now, int64_t max_age) {
	size_t gone = 0;
	for (auto it = entries_.begin(); it != entries_.end();) {
		const Entry& e = it->second;
		const bool read = e.seen_at >= e.finished_at;
		if ((read && now - e.seen_at > 24 * 3600) || now - e.finished_at > max_age) {
			it = entries_.erase(it);
			++gone;
		} else {
			++it;
		}
	}
	if (gone) dirty_ = true;
	return gone;
}

std::string SeenStore::to_json() const {
	Json sessions = Json::object();
	for (const auto& [key, e] : entries_) {
		Json j = Json::object({ { "finished_at", Json(static_cast<double>(e.finished_at)) }, { "seen_at", Json(static_cast<double>(e.seen_at)) } });
		if (e.failed) j.set("failed", Json(true));
		sessions.set(key, std::move(j));
	}
	return Json::object({ { "version", Json(1) }, { "sessions", std::move(sessions) } }).dump();
}

bool SeenStore::from_json(std::string_view text) {
	const std::optional<Json> j = Json::parse(text);
	if (!j || !j->is_object()) return false;
	entries_.clear();
	for (const auto& [key, v] : (*j)["sessions"].members()) {
		if (key.empty() || !v.is_object()) continue;
		Entry e;
		e.finished_at = static_cast<int64_t>(v["finished_at"].as_number());
		e.seen_at = static_cast<int64_t>(v["seen_at"].as_number());
		e.failed = v["failed"].as_bool();
		entries_[key] = e;
	}
	dirty_ = false;
	return true;
}

// ---- text ----

std::string elapsed(int64_t s) {
	if (s < 0) s = 0;
	if (s < 60) return std::format("{}s", s);
	if (s < 3600) return std::format("{}m", s / 60);
	if (s < 86400) return std::format("{}h", s / 3600);
	return std::format("{}d", s / 86400);
}

std::string pill_text(const Counts& c) {
	std::string out;
	auto part = [&](const char* glyph, int n) {
		if (n <= 0) return;
		if (!out.empty()) out += "  ";
		out += std::format("{} {}", glyph, n);
	};
	part("\xE2\x97\x86", c.needs_you);        // ◆
	part("\xE2\x97\x8F", c.working);          // ●
	part("\xE2\x9C\x93", c.unread);           // ✓
	part("!", c.stuck + c.error);
	part("\xE2\x98\xB0", c.queued);           // ☰
	return out;
}

std::string describe(const Item& i) {
	std::string out = std::format("{} {} {} \xC2\xB7 {} \xC2\xB7 {}", state_key(i.state), kind_key(i.kind), i.bot_name.empty() ? std::string("-") : i.bot_name,
		i.title.empty() ? std::string("-") : i.title, i.workspace_name.empty() ? std::string("-") : i.workspace_name);
	if (i.need != Need::None) out += std::format(" [{}]", need_key(i.need));
	if (!i.engine.empty()) out += std::format(" [{}{}]", i.engine, i.model.empty() ? std::string() : "/" + i.model);
	if (!i.snippet.empty()) out += " \xE2\x80\x94 " + i.snippet;
	return out;
}

} // namespace ed::activity
