#include "workspace/workspace_list.hpp"

#include "core/fuzzy.hpp"
#include "core/path_key.hpp"

#include <algorithm>
#include <cctype>
#include <format>

namespace ed::wslist {

namespace {

constexpr std::string_view kDefaultPrefix = "Workspace ";

std::string trimmed(std::string_view s) {
	while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
	while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
	return std::string(s);
}

std::string base_name(const std::string& path) {
	const std::string p = normal(path);
	const size_t slash = p.rfind('/');
	std::string name = slash == std::string::npos ? p : p.substr(slash + 1);
	return name.empty() ? p : name;
}

std::string base36(uint64_t n) {
	static constexpr char digits[] = "0123456789abcdefghijklmnopqrstuvwxyz";
	std::string out;
	do {
		out.insert(out.begin(), digits[n % 36]);
		n /= 36;
	} while (n);
	return out;
}

} // namespace

Entry* List::find(std::string_view id) {
	if (id.empty()) return nullptr;
	for (Entry& e : items)
		if (e.id == id) return &e;
	return nullptr;
}

const Entry* List::find(std::string_view id) const { return const_cast<List*>(this)->find(id); }

int List::index_of(std::string_view id) const {
	for (size_t i = 0; i < items.size(); ++i)
		if (items[i].id == id) return static_cast<int>(i);
	return -1;
}

int default_number(std::string_view name) {
	if (!name.starts_with(kDefaultPrefix)) return 0;
	const std::string_view digits = name.substr(kDefaultPrefix.size());
	if (digits.empty() || digits.size() > 6 || digits.front() == '0') return 0;
	int n = 0;
	for (char c : digits) {
		if (c < '0' || c > '9') return 0;
		n = n * 10 + (c - '0');
	}
	return n;
}

std::string default_name(const std::vector<std::string>& used) {
	for (int n = 1;; ++n) {
		const std::string name = std::format("{}{}", kDefaultPrefix, n);
		if (std::find(used.begin(), used.end(), name) == used.end()) return name;
	}
}

std::string clean_name(std::string_view text) {
	std::string out;
	for (char c : text) {
		const auto u = static_cast<unsigned char>(c);
		if (u < 0x20 || u == 0x7F) {
			if (c == '\n' || c == '\t' || c == '\r') out += ' ';
			continue;
		}
		out += c;
	}
	out = trimmed(out);
	if (out.size() > 60) {
		size_t cut = 60;
		while (cut > 0 && (static_cast<unsigned char>(out[cut]) & 0xC0) == 0x80) --cut;
		out = trimmed(out.substr(0, cut));
	}
	return out;
}

std::vector<std::string> names(const List& list, std::string_view except) {
	std::vector<std::string> out;
	for (const Entry& e : list.items)
		if (e.id != except) out.push_back(e.name);
	return out;
}

std::string normal(std::string_view path) { return pathkey::normal(path); }

bool path_in(std::string_view root, std::string_view path) { return pathkey::under(root, path); }

bool same_path(std::string_view a, std::string_view b) { return pathkey::same(a, b); }

bool same_roots(const std::vector<std::string>& a, const std::vector<std::string>& b) {
	if (a.size() != b.size()) return false;
	for (size_t i = 0; i < a.size(); ++i)
		if (!same_path(a[i], b[i])) return false;
	return true;
}

std::string new_id(const List& list, int64_t now_ms) {
	const std::string stem = "w" + base36(static_cast<uint64_t>(std::max<int64_t>(0, now_ms)));
	for (int n = 1;; ++n) {
		std::string id = std::format("{}-{}", stem, n);
		if (!list.find(id)) return id;
	}
}

std::string add(List& list, const std::vector<std::string>& roots, int64_t now_ms) {
	Entry e;
	e.id = new_id(list, now_ms);
	e.name = default_name(names(list));
	for (const std::string& r : roots) {
		if (r.empty()) continue;
		const std::string n = normal(r);
		if (std::none_of(e.roots.begin(), e.roots.end(), [&](const std::string& x) { return same_path(x, n); })) e.roots.push_back(n);
	}
	list.items.push_back(std::move(e));
	return list.items.back().id;
}

bool rename(List& list, std::string_view id, std::string_view text) {
	Entry* e = list.find(id);
	if (!e) return false;
	const std::string name = clean_name(text);
	if (name.empty()) {
		e->custom = false;
		// its default name stays when it has one no other workspace took
		const std::vector<std::string> used = names(list, id);
		if (default_number(e->name) == 0 || std::find(used.begin(), used.end(), e->name) != used.end()) e->name = default_name(used);
	} else {
		e->custom = true;
		e->name = name;
	}
	return true;
}

bool remove(List& list, std::string_view id) {
	const int at = list.index_of(id);
	if (at < 0) return false;
	const bool was_active = list.active == id;
	list.items.erase(list.items.begin() + at);
	if (was_active) {
		if (list.items.empty()) list.active.clear();
		else list.active = list.items[std::min(static_cast<size_t>(at), list.items.size() - 1)].id;
	}
	return true;
}

bool add_root(List& list, std::string_view id, std::string_view path) {
	Entry* e = list.find(id);
	if (!e || path.empty()) return false;
	const std::string n = normal(path);
	if (std::any_of(e->roots.begin(), e->roots.end(), [&](const std::string& r) { return same_path(r, n); })) return false;
	e->roots.push_back(n);
	return true;
}

bool remove_root(List& list, std::string_view id, size_t index) {
	Entry* e = list.find(id);
	if (!e || index >= e->roots.size() || e->roots.size() < 2) return false;
	e->roots.erase(e->roots.begin() + static_cast<std::ptrdiff_t>(index));
	return true;
}

std::string with_roots(const List& list, const std::vector<std::string>& roots) {
	if (roots.empty()) return {};
	if (const Entry* a = list.active_entry(); a && same_roots(a->roots, roots)) return a->id;
	const Entry* best = nullptr;
	for (const Entry& e : list.items)
		if (same_roots(e.roots, roots) && (!best || e.used > best->used)) best = &e;
	return best ? best->id : std::string();
}

std::string owner_of(const List& list, std::string_view cwd, std::string_view repo, const ReposOf& repos_of) {
	std::string best;
	size_t best_depth = 0;
	auto consider = [&](const Entry& e, size_t depth) {
		if (best.empty() || depth > best_depth || (depth == best_depth && e.id == list.active && best != list.active)) {
			best = e.id;
			best_depth = depth;
		}
	};
	if (!cwd.empty()) {
		for (const Entry& e : list.items)
			for (const std::string& r : e.roots)
				if (path_in(r, cwd)) consider(e, normal(r).size());
	}
	if (!best.empty()) return best;
	// a project of a monorepo: the repository one of its folders is in
	const std::string where = normal(repo.empty() ? cwd : repo);
	if (where.empty() || !repos_of) return {};
	for (const Entry& e : list.items)
		for (const std::string& r : repos_of(e))
			if (!r.empty() && same_path(r, where)) consider(e, where.size());
	return best;
}

bool holds(const Entry& e, std::string_view cwd, std::string_view repo, const ReposOf& repos_of) {
	if (!cwd.empty())
		for (const std::string& r : e.roots)
			if (path_in(r, cwd)) return true;
	const std::string where = normal(repo.empty() ? cwd : repo);
	if (where.empty() || !repos_of) return false;
	for (const std::string& r : repos_of(e))
		if (!r.empty() && same_path(r, where)) return true;
	return false;
}

Assignment assign(const List& list, std::string_view named, std::string_view cwd, std::string_view repo, const ReposOf& repos_of) {
	if (!named.empty() && list.find(named)) return { std::string(named), Why::Named };
	// not pinned: where the user is, when its folders hold it (several workspaces on one folder: the one
	// shown, never another one's), else the workspace of its folder
	if (const Entry* a = list.active_entry(); a && holds(*a, cwd, repo, repos_of)) return { a->id, Why::Folder };
	if (std::string owner = owner_of(list, cwd, repo, repos_of); !owner.empty()) return { std::move(owner), Why::Folder };
	return { list.active, Why::Active };
}

bool pinned(const List& list, std::string_view named) { return !named.empty() && list.find(named) != nullptr; }

std::string archived(std::string_view id) { return "closed:" + std::string(id); }
bool is_archived(std::string_view named) { return named.starts_with("closed:"); }

Listing listing(const List& list, std::string_view named, std::string_view cwd, std::string_view repo, const ReposOf& repos_of) {
	if (pinned(list, named)) return named == list.active ? Listing::Own : Listing::No;
	if (is_archived(named)) return Listing::No; // its workspace was closed: the resume picker has it
	const Entry* a = list.active_entry();
	return a && holds(*a, cwd, repo, repos_of) ? Listing::Folder : Listing::No;
}

void add_session(List& list, std::string_view id, const std::string& key) {
	if (key.empty()) return;
	Entry* e = list.find(id);
	if (!e) return;
	remove_session(list, key);
	e->sessions.push_back(key);
}

void remove_session(List& list, const std::string& key) {
	for (Entry& e : list.items) {
		std::erase(e.sessions, key);
		if (e.front == key) e.front.clear();
	}
}

std::vector<std::string> keep_missing(const std::vector<std::string>& stored, const std::vector<std::string>& now,
	const std::function<bool(const std::string&)>& exists) {
	std::vector<std::string> out = now;
	auto has = [&](const std::string& r) { return std::any_of(out.begin(), out.end(), [&](const std::string& o) { return same_path(o, r); }); };
	for (size_t i = 0; i < stored.size(); ++i) {
		const std::string& r = stored[i];
		if (r.empty() || has(r) || (exists && exists(r))) continue;
		// after the stored folder before it (its place in the list), else first
		size_t at = 0;
		for (size_t k = i; k-- > 0;) {
			const auto it = std::find_if(out.begin(), out.end(), [&](const std::string& o) { return same_path(o, stored[k]); });
			if (it != out.end()) {
				at = static_cast<size_t>(it - out.begin()) + 1;
				break;
			}
		}
		out.insert(out.begin() + static_cast<std::ptrdiff_t>(std::min(at, out.size())), r);
	}
	return out;
}

std::vector<std::string> missing_roots(const Entry& e, const std::function<bool(const std::string&)>& exists) {
	std::vector<std::string> out;
	if (!exists) return out;
	for (const std::string& r : e.roots)
		if (!exists(r)) out.push_back(r);
	return out;
}

std::string folders_line(const Entry& e) {
	if (e.roots.empty()) return "No folder";
	const std::string first = base_name(e.roots.front());
	if (e.roots.size() == 1) return first;
	return std::format("{} + {} folder{}", first, e.roots.size() - 1, e.roots.size() == 2 ? "" : "s");
}

std::string sessions_line(const Activity& a) {
	if (a.sessions <= 0) return {};
	std::string out = std::format("{} session{}", a.sessions, a.sessions == 1 ? "" : "s");
	if (a.stuck > 0) out += " \xC2\xB7 stuck?";
	else if (a.waiting > 0) out += " \xC2\xB7 needs you";
	else if (a.working > 0) out += " \xC2\xB7 working";
	return out;
}

bool matches(const Entry& e, std::string_view query) {
	// the name and its folders as one line (fzf's way): every term of the query somewhere in it
	std::string hay = e.name;
	for (const std::string& r : e.roots) hay += "  " + r;
	return fuzzy::score(query, hay).has_value();
}

List merge(const List& base, const List& mine, const List& disk) {
	List out;
	for (const Entry& m : mine.items) {
		const Entry* b = base.find(m.id);
		const Entry* d = disk.find(m.id);
		if (!b || !(*b == m)) out.items.push_back(m); // made or changed here
		else if (d) out.items.push_back(*d);         // as the other window left it
		// unchanged here and gone from the disk: closed in another window
	}
	for (const Entry& d : disk.items) {
		if (out.find(d.id) || mine.find(d.id)) continue;
		if (base.find(d.id)) continue; // closed here
		out.items.push_back(d);        // made in another window
	}
	// two windows each made a "Workspace 2": the one made here takes the next free default name
	for (Entry& e : out.items) {
		if (e.custom || disk.find(e.id)) continue;
		const std::vector<std::string> used = names(out, e.id);
		if (std::find(used.begin(), used.end(), e.name) != used.end()) e.name = default_name(used);
	}
	out.active = !mine.active.empty() && out.find(mine.active) ? mine.active : disk.active;
	if (!out.find(out.active)) out.active = out.items.empty() ? std::string() : out.items.front().id;
	return out;
}

Json to_json(const List& list) {
	Json items = Json::array();
	for (const Entry& e : list.items) {
		Json roots = Json::array(), sessions = Json::array();
		for (const std::string& r : e.roots) roots.push(Json(r));
		for (const std::string& s : e.sessions) sessions.push(Json(s));
		Json item = Json::object({ { "id", e.id }, { "name", e.name }, { "custom", e.custom }, { "roots", std::move(roots) },
			{ "file", e.file }, { "sessions", std::move(sessions) }, { "front", e.front } });
		if (e.used > 0) item.set("used", Json(static_cast<long long>(e.used)));
		if (!e.stage.empty()) {
			item.set("stage", Json(e.stage));
			item.set("stage_from", Json(e.stage_from));
		}
		if (e.pinned) item.set("pinned", Json(true));
		if (!e.engine.empty()) item.set("engine", Json(e.engine));
		if (e.bots >= 0) item.set("bots", Json(e.bots > 0));
		items.push(std::move(item));
	}
	return Json::object({ { "version", 1 }, { "active", list.active }, { "workspaces", std::move(items) } });
}

std::optional<List> parse(std::string_view text) {
	const std::optional<Json> j = Json::parse(text);
	if (!j || !j->is_object() || !(*j)["workspaces"].is_array()) return std::nullopt;
	List list;
	for (const Json& w : (*j)["workspaces"].items()) {
		if (!w.is_object()) continue;
		Entry e;
		e.id = w["id"].as_string();
		if (e.id.empty() || list.find(e.id)) continue;
		e.name = clean_name(w["name"].as_string());
		e.custom = w["custom"].as_bool() && !e.name.empty();
		for (const Json& r : w["roots"].items())
			if (r.is_string() && !r.as_string().empty()) e.roots.push_back(normal(r.as_string()));
		e.file = w["file"].as_string();
		for (const Json& s : w["sessions"].items())
			if (s.is_string() && !s.as_string().empty() && std::find(e.sessions.begin(), e.sessions.end(), s.as_string()) == e.sessions.end())
				e.sessions.push_back(s.as_string());
		e.front = w["front"].as_string();
		e.used = std::max<int64_t>(0, static_cast<int64_t>(w["used"].as_number()));
		e.stage = w["stage"].as_string();
		if (!e.stage.empty()) e.stage_from = w["stage_from"].as_string();
		e.pinned = w["pinned"].as_bool();
		e.engine = w["engine"].as_string();
		if (w["bots"].is_bool()) e.bots = w["bots"].as_bool() ? 1 : 0;
		if (std::find(e.sessions.begin(), e.sessions.end(), e.front) == e.sessions.end()) e.front.clear();
		list.items.push_back(std::move(e));
	}
	// a name lost (or never written): the next free default one
	for (Entry& e : list.items)
		if (e.name.empty()) e.name = default_name(names(list, e.id));
	list.active = (*j)["active"].as_string();
	if (!list.find(list.active)) list.active = list.items.empty() ? std::string() : list.items.front().id;
	return list;
}

} // namespace ed::wslist
