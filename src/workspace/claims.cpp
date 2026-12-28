#include "workspace/claims.hpp"

#include "core/path_key.hpp"

#include <algorithm>
#include <format>
#include <map>

namespace ed::claims {

namespace {

bool same_path(std::string_view a, std::string_view b) { return pathkey::compare_normal(pathkey::normal(a), pathkey::normal(b)) == 0; }

// a claim's identity: its file and its session
std::string claim_key(const Claim& c) { return pathkey::key(c.path) + '\n' + c.session; }

int64_t num(const Json& j) { return static_cast<int64_t>(j.as_number()); }

} // namespace

std::string_view overlap_name(Overlap overlap) {
	switch (overlap) {
	case Overlap::Off: return "off";
	case Overlap::Warn: return "warn";
	case Overlap::Ask: return "ask";
	case Overlap::Hold: return "hold";
	}
	return "warn";
}

std::optional<Overlap> overlap_of(std::string_view name) {
	if (name == "off") return Overlap::Off;
	if (name == "warn") return Overlap::Warn;
	if (name == "ask") return Overlap::Ask;
	if (name == "hold" || name == "serialize") return Overlap::Hold;
	return std::nullopt;
}

Overlap effective(std::string_view setting, bool bot_run) {
	if (const auto o = overlap_of(setting)) return *o;
	return bot_run ? Overlap::Hold : Overlap::Warn;
}

bool fresh(int64_t heartbeat, int64_t pid, int64_t now, const Alive& alive) {
	if (now - heartbeat > kStaleMs) return false;
	return !alive || pid <= 0 || alive(pid);
}

bool claim(Table& table, Claim c) {
	if (c.path.empty() || c.session.empty()) return false;
	c.path = pathkey::normal(c.path);
	for (Claim& old : table.claims) {
		if (old.session != c.session || !same_path(old.path, c.path)) continue;
		Claim next = old;
		next.heartbeat = std::max(old.heartbeat, c.heartbeat);
		if (!c.tool.empty()) next.tool = c.tool;
		if (!c.name.empty()) next.name = c.name;
		if (!c.bot.empty()) next.bot = c.bot;
		if (!c.workspace.empty()) next.workspace = c.workspace;
		if (c.pid > 0) next.pid = c.pid;
		if (next == old) return false;
		old = std::move(next);
		return true;
	}
	if (c.since == 0) c.since = c.heartbeat;
	table.claims.push_back(std::move(c));
	return true;
}

std::vector<Claim> holders(const Table& table, std::string_view path, std::string_view except_session, int64_t now, const Alive& alive) {
	std::vector<Claim> out;
	for (const Claim& c : table.claims) {
		if (c.session == except_session || !same_path(c.path, path)) continue;
		if (!fresh(c.heartbeat, c.pid, now, alive)) continue;
		out.push_back(c);
	}
	std::sort(out.begin(), out.end(), [](const Claim& a, const Claim& b) { return a.since != b.since ? a.since < b.since : a.session < b.session; });
	return out;
}

size_t release(Table& table, std::string_view session) {
	const size_t before = table.claims.size();
	std::erase_if(table.claims, [&](const Claim& c) { return c.session == session; });
	return before - table.claims.size();
}

bool release_path(Table& table, std::string_view path, std::string_view session) {
	const size_t before = table.claims.size();
	std::erase_if(table.claims, [&](const Claim& c) { return c.session == session && same_path(c.path, path); });
	return before != table.claims.size();
}

size_t prune(Table& table, int64_t now, const Alive& alive) {
	const size_t before = table.claims.size() + table.running.size();
	std::erase_if(table.claims, [&](const Claim& c) { return !fresh(c.heartbeat, c.pid, now, alive); });
	std::erase_if(table.running, [&](const Runner& r) { return !fresh(r.heartbeat, r.pid, now, alive); });
	return before - table.claims.size() - table.running.size();
}

bool heartbeat(Table& table, std::string_view session, int64_t now) {
	bool any = false;
	for (Claim& c : table.claims)
		if (c.session == session && c.heartbeat < now) {
			c.heartbeat = now;
			any = true;
		}
	for (Runner& r : table.running)
		if (r.session == session && r.heartbeat < now) {
			r.heartbeat = now;
			any = true;
		}
	return any;
}

bool run(Table& table, Runner r) {
	if (r.session.empty()) return false;
	for (Runner& old : table.running) {
		if (old.session != r.session) continue;
		Runner next = old;
		next.heartbeat = std::max(old.heartbeat, r.heartbeat);
		if (!r.name.empty()) next.name = r.name;
		if (!r.bot.empty()) next.bot = r.bot;
		if (!r.workspace.empty()) next.workspace = r.workspace;
		if (r.pid > 0) next.pid = r.pid;
		next.user = r.user;
		if (next == old) return false;
		old = std::move(next);
		return true;
	}
	if (r.since == 0) r.since = r.heartbeat;
	table.running.push_back(std::move(r));
	return true;
}

bool stop(Table& table, std::string_view session) {
	const size_t before = table.running.size();
	std::erase_if(table.running, [&](const Runner& r) { return r.session == session; });
	return before != table.running.size();
}

std::vector<Runner> runners(const Table& table, int64_t now, std::string_view except, const Alive& alive) {
	std::vector<Runner> out;
	for (const Runner& r : table.running)
		if (r.session != except && fresh(r.heartbeat, r.pid, now, alive)) out.push_back(r);
	return out;
}

Table merge(const Table& base, const Table& mine, const Table& disk) {
	Table out;
	out.folder = !mine.folder.empty() ? mine.folder : disk.folder;
	// claims, by (path, session)
	{
		std::map<std::string, const Claim*> b, m, d;
		for (const Claim& c : base.claims) b[claim_key(c)] = &c;
		for (const Claim& c : mine.claims) m[claim_key(c)] = &c;
		for (const Claim& c : disk.claims) d[claim_key(c)] = &c;
		std::map<std::string, int> keys;
		for (const auto* list : { &b, &m, &d })
			for (const auto& [k, v] : *list) keys[k] = 0;
		for (const auto& [k, unused] : keys) {
			(void)unused;
			const Claim* bb = b.count(k) ? b[k] : nullptr;
			const Claim* mm = m.count(k) ? m[k] : nullptr;
			const Claim* dd = d.count(k) ? d[k] : nullptr;
			const bool changed_here = (bb == nullptr) != (mm == nullptr) || (bb && mm && !(*bb == *mm));
			const Claim* keep = changed_here ? mm : dd;
			if (keep) out.claims.push_back(*keep);
		}
	}
	// runners, by session
	{
		std::map<std::string, const Runner*> b, m, d;
		for (const Runner& r : base.running) b[r.session] = &r;
		for (const Runner& r : mine.running) m[r.session] = &r;
		for (const Runner& r : disk.running) d[r.session] = &r;
		std::map<std::string, int> keys;
		for (const auto* list : { &b, &m, &d })
			for (const auto& [k, v] : *list) keys[k] = 0;
		for (const auto& [k, unused] : keys) {
			(void)unused;
			const Runner* bb = b.count(k) ? b[k] : nullptr;
			const Runner* mm = m.count(k) ? m[k] : nullptr;
			const Runner* dd = d.count(k) ? d[k] : nullptr;
			const bool changed_here = (bb == nullptr) != (mm == nullptr) || (bb && mm && !(*bb == *mm));
			const Runner* keep = changed_here ? mm : dd;
			if (keep) out.running.push_back(*keep);
		}
	}
	return out;
}

std::string short_path(std::string_view path, std::string_view root) {
	const std::string p = pathkey::normal(path);
	if (!root.empty()) {
		const std::string r = pathkey::normal(root);
		if (pathkey::under_normal(r, p) && p.size() > r.size() + 1) return p.substr(r.size() + (r.back() == '/' ? 0 : 1));
	}
	const size_t slash = p.rfind('/');
	return slash == std::string::npos ? p : p.substr(slash + 1);
}

std::string waiting_line(std::string_view holder, std::string_view file) {
	return std::format("waiting: {} is editing {}", holder.empty() ? std::string_view("another bot") : holder, file);
}

std::string overlap_note(const Claim& other, std::string_view file, std::string_view session_title, std::string_view clock) {
	std::string who = other.name.empty() ? std::string("another bot") : other.name;
	if (!session_title.empty()) who += std::format(" (session {})", session_title);
	std::string out = std::format("\xE2\x9A\xA0 {} is also being edited by {}", file, who);
	if (!clock.empty()) out += std::format(" since {}", clock);
	out += ". Re-read it before you change it again, and keep your edits to what your task needs.";
	return out;
}

std::string folder_full_line(size_t count, std::string_view folder) {
	return std::format("{} bot{} already at work in {}", count, count == 1 ? "" : "s", folder.empty() ? std::string_view("this folder") : folder);
}

std::string file_name(std::string_view folder) { return pathkey::stable_name(pathkey::key(folder)); }

Json to_json(const Table& t) {
	Json claims = Json::array();
	for (const Claim& c : t.claims) {
		Json one = Json::object({ { "path", c.path }, { "session", c.session }, { "pid", static_cast<long long>(c.pid) },
			{ "since", static_cast<long long>(c.since) }, { "heartbeat", static_cast<long long>(c.heartbeat) } });
		if (!c.bot.empty()) one.set("bot", Json(c.bot));
		if (!c.name.empty()) one.set("name", Json(c.name));
		if (!c.workspace.empty()) one.set("workspace", Json(c.workspace));
		if (!c.tool.empty()) one.set("tool", Json(c.tool));
		claims.push(std::move(one));
	}
	Json running = Json::array();
	for (const Runner& r : t.running) {
		Json one = Json::object({ { "session", r.session }, { "pid", static_cast<long long>(r.pid) }, { "since", static_cast<long long>(r.since) },
			{ "heartbeat", static_cast<long long>(r.heartbeat) }, { "user", r.user } });
		if (!r.bot.empty()) one.set("bot", Json(r.bot));
		if (!r.name.empty()) one.set("name", Json(r.name));
		if (!r.workspace.empty()) one.set("workspace", Json(r.workspace));
		running.push(std::move(one));
	}
	return Json::object({ { "version", 1 }, { "folder", t.folder }, { "claims", std::move(claims) }, { "running", std::move(running) } });
}

std::optional<Table> parse(std::string_view text) {
	const std::optional<Json> j = Json::parse(text);
	if (!j || !j->is_object()) return std::nullopt;
	Table t;
	t.folder = (*j)["folder"].as_string();
	for (const Json& c : (*j)["claims"].items()) {
		if (!c.is_object() || c["path"].as_string().empty() || c["session"].as_string().empty()) continue;
		Claim one;
		one.path = pathkey::normal(c["path"].as_string());
		one.session = c["session"].as_string();
		one.bot = c["bot"].as_string();
		one.name = c["name"].as_string();
		one.workspace = c["workspace"].as_string();
		one.tool = c["tool"].as_string();
		one.pid = num(c["pid"]);
		one.since = num(c["since"]);
		one.heartbeat = num(c["heartbeat"]);
		t.claims.push_back(std::move(one));
	}
	for (const Json& r : (*j)["running"].items()) {
		if (!r.is_object() || r["session"].as_string().empty()) continue;
		Runner one;
		one.session = r["session"].as_string();
		one.bot = r["bot"].as_string();
		one.name = r["name"].as_string();
		one.workspace = r["workspace"].as_string();
		one.pid = num(r["pid"]);
		one.since = num(r["since"]);
		one.heartbeat = num(r["heartbeat"]);
		one.user = r["user"].as_bool();
		t.running.push_back(std::move(one));
	}
	return t;
}

} // namespace ed::claims
