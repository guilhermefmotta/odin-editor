#include "workspace/change_ledger.hpp"

#include <algorithm>
#include <format>

namespace ed::wsledger {

namespace {

auto lower(std::vector<Entry>& files, std::string_view path) {
	return std::lower_bound(files.begin(), files.end(), path, [](const Entry& e, std::string_view p) { return e.path < p; });
}
auto lower(const std::vector<Entry>& files, std::string_view path) {
	return std::lower_bound(files.begin(), files.end(), path, [](const Entry& e, std::string_view p) { return e.path < p; });
}

// "a/b" with no trailing '/' (but the root's)
std::string folder_form(std::string_view folder) {
	std::string f = wslist::normal(folder);
	while (f.size() > 1 && f.back() == '/') f.pop_back();
	return f;
}

bool overlap(const wslist::Entry& a, const wslist::Entry& b) {
	for (const std::string& x : a.roots)
		for (const std::string& y : b.roots)
			if (wslist::path_in(x, y) || wslist::path_in(y, x)) return true;
	return false;
}

} // namespace

Entry* Ledger::find(std::string_view path) {
	const auto it = lower(files, path);
	return it != files.end() && it->path == path ? &*it : nullptr;
}

const Entry* Ledger::find(std::string_view path) const {
	const auto it = lower(files, path);
	return it != files.end() && it->path == path ? &*it : nullptr;
}

bool record(Ledger& ledger, const Change& c) {
	if (c.path.empty()) return false;
	const std::string path = wslist::normal(c.path);
	auto it = lower(ledger.files, path);
	if (it != ledger.files.end() && it->path == path) {
		if (it->last == c.now) return false;
		it->last = std::max(it->last, c.now);
		// changed again after it was reviewed: to be reviewed again
		if (!it->viewed.empty() && c.now > it->viewed_at) {
			it->viewed.clear();
			it->viewed_at = 0;
		}
		return true;
	}
	Entry e;
	e.path = path;
	e.origin = c.origin;
	e.base = c.base;
	e.blob = c.base == Base::Blob ? c.blob : std::string();
	e.binary = c.binary;
	e.first = e.last = c.now;
	e.session = c.session;
	e.tool = c.tool;
	ledger.files.insert(it, std::move(e));
	return true;
}

bool correct(Ledger& ledger, std::string_view path, std::string_view tool, Base base, std::string blob, bool binary) {
	Entry* e = ledger.find(wslist::normal(path));
	if (!e || tool.empty() || e->tool != tool) return false;
	e->base = base;
	e->blob = base == Base::Blob ? std::move(blob) : std::string();
	e->binary = binary;
	e->tool.clear(); // known now: no later result changes it
	return true;
}

bool forget(Ledger& ledger, std::string_view path) {
	const std::string p = wslist::normal(path);
	const auto it = lower(ledger.files, p);
	if (it == ledger.files.end() || it->path != p) return false;
	ledger.files.erase(it);
	return true;
}

size_t forget_under(Ledger& ledger, std::string_view folder) {
	const std::string f = folder_form(folder);
	const size_t before = ledger.files.size();
	std::erase_if(ledger.files, [&](const Entry& e) { return wslist::path_in(f, e.path); });
	return before - ledger.files.size();
}

std::string stamp_of(bool exists, std::string_view hash, int64_t mtime, uint64_t size) {
	if (!exists) return "absent";
	if (!hash.empty()) return "h:" + std::string(hash);
	return std::format("m:{}:{}", mtime, size);
}

bool set_viewed(Ledger& ledger, std::string_view path, std::string stamp, int64_t now) {
	Entry* e = ledger.find(wslist::normal(path));
	if (!e || stamp.empty() || (e->viewed == stamp && e->viewed_at >= e->last)) return false;
	e->viewed = std::move(stamp);
	e->viewed_at = std::max(now, e->last);
	return true;
}

bool clear_viewed(Ledger& ledger, std::string_view path) {
	Entry* e = ledger.find(wslist::normal(path));
	if (!e || e->viewed.empty()) return false;
	e->viewed.clear();
	e->viewed_at = 0;
	return true;
}

bool is_viewed(const Entry& entry, std::string_view stamp_now) {
	return !entry.viewed.empty() && entry.viewed == stamp_now && entry.last <= entry.viewed_at;
}

bool restore(Ledger& ledger, Entry entry) {
	if (entry.path.empty()) return false;
	entry.path = wslist::normal(entry.path);
	auto it = lower(ledger.files, entry.path);
	if (it != ledger.files.end() && it->path == entry.path) {
		if (*it == entry) return false;
		*it = std::move(entry);
		return true;
	}
	ledger.files.insert(it, std::move(entry));
	return true;
}

std::set<std::string> blobs(const Ledger& ledger) {
	std::set<std::string> out;
	for (const Entry& e : ledger.files)
		if (e.base == Base::Blob && !e.blob.empty()) out.insert(e.blob);
	return out;
}

bool covers(const Ledger& ledger, std::string_view path) {
	const std::string p = folder_form(path);
	if (p.empty()) return false;
	if (ledger.find(p)) return true;
	// a folder holding one: the first path after "p/"
	const std::string prefix = p == "/" ? p : p + "/";
	const auto it = lower(ledger.files, prefix);
	return it != ledger.files.end() && it->path.starts_with(prefix);
}

bool back_to_baseline(const Entry& entry, bool exists, std::string_view hash_now) {
	switch (entry.base) {
	case Base::Absent: return !exists;
	case Base::Blob: return exists && !entry.blob.empty() && entry.blob == hash_now;
	case Base::None: return false;
	}
	return false;
}

std::string hash_text(std::string_view text) {
	// two 64-bit FNV-1a with different seeds, the second over a mixed byte: 128 bits, not
	// cryptographic (a baseline is the workspace's own data, never trusted input)
	uint64_t a = 0xcbf29ce484222325ull, b = 0x84222325cbf29ce4ull;
	for (unsigned char ch : text) {
		a = (a ^ ch) * 0x100000001b3ull;
		b = (b ^ static_cast<unsigned char>(ch * 31u + 7u)) * 0x100000001b3ull;
	}
	a ^= text.size();
	b ^= text.size() * 0x9e3779b97f4a7c15ull;
	return std::format("{:016x}{:016x}", a, b);
}

bool keepable(std::string_view text) {
	if (text.size() > kMaxBaseline) return false;
	return text.substr(0, 8000).find('\0') == std::string_view::npos;
}

// ---- isolation ----

bool shares_folder(const wslist::List& list, std::string_view id) {
	return !sharing(list, id).empty();
}

std::vector<std::string> sharing(const wslist::List& list, std::string_view id) {
	std::vector<std::string> out;
	const wslist::Entry* me = list.find(id);
	if (!me) return out;
	for (const wslist::Entry& other : list.items)
		if (other.id != me->id && overlap(*me, other)) out.push_back(other.id);
	return out;
}

Split split(std::string_view root, const std::vector<gitmodel::StatusEntry>& entries, const Ledger& ledger) {
	Split out;
	const std::string r = folder_form(root);
	for (const gitmodel::StatusEntry& e : entries) {
		const std::string abs = r + "/" + e.path;
		const bool mine = e.conflicted() || covers(ledger, abs) || (!e.orig_path.empty() && covers(ledger, r + "/" + e.orig_path));
		(mine ? out.mine : out.others).push_back(e);
	}
	return out;
}

// ---- commands ----

StampDiff diff(const Stamps& before, const Stamps& after) {
	StampDiff d;
	for (const auto& [path, stamp] : after) {
		const auto it = before.find(path);
		if (it == before.end()) d.created.push_back(path);
		else if (!(it->second == stamp)) d.changed.push_back(path);
	}
	for (const auto& [path, stamp] : before)
		if (!after.count(path)) d.deleted.push_back(path);
	std::sort(d.changed.begin(), d.changed.end());
	std::sort(d.created.begin(), d.created.end());
	std::sort(d.deleted.begin(), d.deleted.end());
	return d;
}

std::vector<std::string> attribute(const std::vector<std::string>& moved, int64_t start, int64_t end, const std::vector<const Ledger*>& others) {
	std::vector<std::string> out;
	for (const std::string& path : moved) {
		bool theirs = false;
		for (const Ledger* l : others) {
			const Entry* e = l ? l->find(path) : nullptr;
			if (e && e->last >= start && e->last <= end) {
				theirs = true;
				break;
			}
		}
		if (!theirs) out.push_back(path);
	}
	return out;
}

// ---- shown ----

std::string_view origin_name(Origin origin) {
	switch (origin) {
	case Origin::Ai: return "ai";
	case Origin::Command: return "command";
	case Origin::Editor: return "editor";
	case Origin::Claimed: return "claimed";
	}
	return "ai";
}

Origin origin_of(std::string_view name) {
	if (name == "command") return Origin::Command;
	if (name == "editor") return Origin::Editor;
	if (name == "claimed") return Origin::Claimed;
	return Origin::Ai;
}

std::string changes_line(size_t count) {
	if (count == 0) return {};
	return std::format("{} change{}", count, count == 1 ? "" : "s");
}

Json to_json(const Ledger& ledger) {
	Json files = Json::array();
	for (const Entry& e : ledger.files) {
		Json f = Json::object({ { "path", e.path }, { "origin", std::string(origin_name(e.origin)) },
			{ "base", std::string(e.base == Base::Blob ? "blob" : e.base == Base::Absent ? "absent" : "none") }, { "first", static_cast<long long>(e.first) },
			{ "last", static_cast<long long>(e.last) } });
		if (e.base == Base::Blob) f.set("blob", Json(e.blob));
		if (e.binary) f.set("binary", Json(true));
		if (!e.session.empty()) f.set("session", Json(e.session));
		if (!e.tool.empty()) f.set("tool", Json(e.tool));
		if (!e.viewed.empty()) {
			f.set("viewed", Json(e.viewed));
			f.set("viewed_at", Json(static_cast<long long>(e.viewed_at)));
		}
		files.push(std::move(f));
	}
	return Json::object({ { "version", 1 }, { "files", std::move(files) } });
}

std::optional<Ledger> parse(std::string_view text) {
	const std::optional<Json> j = Json::parse(text);
	if (!j || !j->is_object() || !(*j)["files"].is_array()) return std::nullopt;
	Ledger ledger;
	for (const Json& f : (*j)["files"].items()) {
		if (!f.is_object() || f["path"].as_string().empty()) continue;
		Entry e;
		e.path = wslist::normal(f["path"].as_string());
		e.origin = origin_of(f["origin"].as_string());
		const std::string& base = f["base"].as_string();
		e.base = base == "blob" ? Base::Blob : base == "absent" ? Base::Absent : Base::None;
		e.blob = f["blob"].as_string();
		if (e.base == Base::Blob && e.blob.empty()) e.base = Base::None;
		e.binary = f["binary"].as_bool();
		e.first = static_cast<int64_t>(f["first"].as_number());
		e.last = static_cast<int64_t>(f["last"].as_number());
		e.session = f["session"].as_string();
		e.tool = f["tool"].as_string();
		e.viewed = f["viewed"].as_string();
		e.viewed_at = e.viewed.empty() ? 0 : static_cast<int64_t>(f["viewed_at"].as_number());
		const auto it = lower(ledger.files, e.path);
		if (it != ledger.files.end() && it->path == e.path) continue;
		ledger.files.insert(it, std::move(e));
	}
	return ledger;
}

} // namespace ed::wsledger
