#include "workspace/change_ledger.hpp"

#include "core/path_key.hpp"

#include <algorithm>
#include <cctype>
#include <format>
#include <set>

namespace ed::wsledger {

namespace {

// entries sorted as the file system compares paths (core/path_key: "C:/Dev/a.txt" is "c:/dev/a.txt"
// on Windows, every path on macOS): one entry per file however a tool spelled its path
bool before(const Entry& e, std::string_view p) { return pathkey::compare_normal(e.path, p) < 0; }
bool same(std::string_view a, std::string_view b) { return pathkey::compare_normal(a, b) == 0; }
auto lower(std::vector<Entry>& files, std::string_view path) { return std::lower_bound(files.begin(), files.end(), path, before); }
auto lower(const std::vector<Entry>& files, std::string_view path) { return std::lower_bound(files.begin(), files.end(), path, before); }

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
	const std::string p = wslist::normal(path);
	const auto it = lower(files, p);
	return it != files.end() && same(it->path, p) ? &*it : nullptr;
}

const Entry* Ledger::find(std::string_view path) const { return const_cast<Ledger*>(this)->find(path); }

namespace {

// `session` wrote the entry at `now`: joins its writers, or its last time moves (not when `only_new`: a
// change at the entry's own time again). True when it changed.
bool note_writer(Entry& e, const Change& c, bool only_new) {
	if (c.session.empty()) return false;
	// an entry of an older Odin (no list): its first session is its first writer
	if (e.writers.empty() && !e.session.empty()) e.writers.push_back({ e.session, {}, e.first, e.last, {} });
	for (Writer& w : e.writers) {
		if (w.session != c.session) continue;
		if (only_new) return false;
		bool changed = false;
		if (c.now > w.last) {
			w.last = c.now;
			changed = true;
		}
		if (w.bot.empty() && !c.bot.empty()) {
			w.bot = c.bot;
			changed = true;
		}
		if (!c.tool.empty() && w.tool != c.tool) {
			w.tool = c.tool;
			changed = true;
		}
		return changed;
	}
	e.writers.push_back({ c.session, c.bot, c.now, c.now, c.tool });
	return true;
}

} // namespace

std::vector<std::string> writer_sessions(const Entry& entry) {
	std::vector<std::string> out;
	for (const Writer& w : entry.writers)
		if (!w.session.empty() && std::find(out.begin(), out.end(), w.session) == out.end()) out.push_back(w.session);
	if (out.empty() && !entry.session.empty()) out.push_back(entry.session);
	return out;
}

bool written_by(const Entry& entry, std::string_view session) {
	if (session.empty()) return false;
	if (entry.session == session) return true;
	return std::any_of(entry.writers.begin(), entry.writers.end(), [&](const Writer& w) { return w.session == session; });
}

bool record(Ledger& ledger, const Change& c) {
	if (c.path.empty()) return false;
	const std::string path = wslist::normal(c.path);
	auto it = lower(ledger.files, path);
	if (it != ledger.files.end() && same(it->path, path)) {
		const bool writer = note_writer(*it, c, it->last == c.now);
		if (it->last == c.now) return writer;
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
	if (!c.session.empty()) e.writers.push_back({ c.session, c.bot, c.now, c.now, c.tool });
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
	if (it == ledger.files.end() || !same(it->path, p)) return false;
	ledger.files.erase(it);
	return true;
}

size_t forget_under(Ledger& ledger, std::string_view folder, const std::vector<std::string>& keep) {
	const std::string f = folder_form(folder);
	if (f.empty()) return 0;
	const size_t before = ledger.files.size();
	std::erase_if(ledger.files, [&](const Entry& e) {
		return wslist::path_in(f, e.path) && std::none_of(keep.begin(), keep.end(), [&](const std::string& k) { return wslist::path_in(k, e.path); });
	});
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
	if (it != ledger.files.end() && same(it->path, entry.path)) {
		if (*it == entry) return false;
		*it = std::move(entry);
		return true;
	}
	ledger.files.insert(it, std::move(entry));
	return true;
}

Ledger merge(const Ledger& base, const Ledger& mine, const Ledger& disk) {
	Ledger out;
	std::set<std::string, pathkey::Less> paths;
	for (const Ledger* l : { &base, &mine, &disk })
		for (const Entry& e : l->files) paths.insert(e.path);
	for (const std::string& p : paths) {
		const Entry* b = base.find(p);
		const Entry* m = mine.find(p);
		const Entry* d = disk.find(p);
		const bool changed_here = (b == nullptr) != (m == nullptr) || (b && m && !(*b == *m));
		const Entry* keep = changed_here ? m : d;
		if (keep) out.files.push_back(*keep); // `paths` is sorted: so is the result
	}
	return out;
}

bool set_after(Ledger& ledger, std::string_view path, std::string_view session, std::string after) {
	Entry* e = ledger.find(path);
	if (!e || session.empty()) return false;
	for (Writer& w : e->writers)
		if (w.session == session) {
			if (w.after == after) return false;
			w.after = std::move(after);
			return true;
		}
	return false;
}

bool set_before(Ledger& ledger, std::string_view path, std::string_view session, std::string before) {
	Entry* e = ledger.find(path);
	if (!e || session.empty()) return false;
	for (Writer& w : e->writers)
		if (w.session == session) {
			if (w.before == before) return false;
			w.before = std::move(before);
			return true;
		}
	return false;
}

bool set_merge(Ledger& ledger, std::string_view path, Merge merge, std::string text, int64_t now) {
	Entry* e = ledger.find(path);
	if (!e) return false;
	e->merge = std::move(merge);
	e->resolution = std::move(text);
	e->resolved_at = std::max(now, e->conflict_at);
	return true;
}

bool undo_merge(Ledger& ledger, std::string_view path, int64_t now) {
	Entry* e = ledger.find(path);
	if (!e || e->merge.by.empty()) return false;
	if (e->conflict_with.empty()) e->conflict_with = e->merge.a;
	if (e->conflict_workspace.empty()) e->conflict_workspace = e->merge.a_workspace;
	e->merge = {};
	e->resolution.clear();
	e->conflict_at = std::max(now, e->resolved_at + 1);
	return true;
}

bool drop_writer(Ledger& ledger, std::string_view path, std::string_view session) {
	Entry* e = ledger.find(path);
	if (!e || session.empty() || e->writers.size() < 2) return false;
	const size_t n = e->writers.size();
	std::erase_if(e->writers, [&](const Writer& w) { return w.session == session; });
	if (e->writers.size() == n) return false;
	e->session = e->writers.front().session;
	return true;
}

bool set_resolution(Ledger& ledger, std::string_view path, std::string text, int64_t now) {
	Entry* e = ledger.find(path);
	if (!e) return false;
	e->resolution = std::move(text);
	e->resolved_at = now;
	return true;
}

std::optional<std::pair<Writer, Writer>> conflict_pair(const Entry& entry) {
	if (entry.writers.size() < 2) return std::nullopt;
	// B: the one that wrote last; A: the latest other writer with a snapshot
	size_t b = 0;
	for (size_t i = 1; i < entry.writers.size(); ++i)
		if (entry.writers[i].last >= entry.writers[b].last) b = i;
	std::optional<size_t> a;
	for (size_t i = 0; i < entry.writers.size(); ++i)
		if (i != b && !entry.writers[i].after.empty() && (!a || entry.writers[i].last >= entry.writers[*a].last)) a = i;
	if (!a) return std::nullopt;
	return std::make_pair(entry.writers[*a], entry.writers[b]);
}

bool mark_conflict(Ledger& ledger, std::string_view path, std::string_view other_session, std::string_view other_workspace, int64_t now) {
	Entry* e = ledger.find(path);
	if (!e || other_session.empty()) return false;
	e->conflict_at = std::max(now, e->resolved_at + 1);
	e->conflict_with = std::string(other_session);
	e->conflict_workspace = std::string(other_workspace);
	return true;
}

bool open_conflict(const Entry& entry) { return entry.conflict_at > 0 && entry.conflict_at > entry.resolved_at; }

std::optional<Writer> latest_writer(const Entry& entry) {
	if (entry.writers.empty()) return std::nullopt;
	size_t b = 0;
	for (size_t i = 1; i < entry.writers.size(); ++i)
		if (entry.writers[i].last >= entry.writers[b].last) b = i;
	return entry.writers[b];
}

std::vector<Candidate> compare_candidates(const Entry& entry, std::string_view b_session, const std::vector<OtherEntry>& others,
	std::string_view preferred) {
	std::vector<Candidate> out;
	for (const Writer& w : entry.writers)
		if (w.session != b_session && !w.after.empty()) out.push_back({ {}, w });
	for (const OtherEntry& o : others) {
		if (!o.entry) continue;
		for (const Writer& w : o.entry->writers) {
			if (w.session == b_session || w.after.empty()) continue;
			bool dup = false;
			for (const Candidate& c : out) dup |= c.writer.session == w.session;
			if (!dup) out.push_back({ o.workspace, w });
		}
	}
	std::stable_sort(out.begin(), out.end(), [&](const Candidate& a, const Candidate& b) {
		const bool pa = !preferred.empty() && a.writer.session == preferred, pb = !preferred.empty() && b.writer.session == preferred;
		if (pa != pb) return pa;
		return a.writer.last > b.writer.last;
	});
	return out;
}

std::set<std::string> blobs(const Ledger& ledger) {
	std::set<std::string> out;
	for (const Entry& e : ledger.files) {
		if (e.base == Base::Blob && !e.blob.empty()) out.insert(e.blob);
		for (const Writer& w : e.writers) {
			if (!w.after.empty()) out.insert(w.after);
			if (!w.before.empty()) out.insert(w.before);
		}
		if (!e.merge.before.empty()) out.insert(e.merge.before);
		if (!e.merge.result.empty()) out.insert(e.merge.result);
	}
	return out;
}

bool covers(const Ledger& ledger, std::string_view path) {
	const std::string p = folder_form(path);
	if (p.empty()) return false;
	if (ledger.find(p)) return true;
	// a folder holding one: the first path after "p/"
	const std::string prefix = p == "/" ? p : p + "/";
	const auto it = lower(ledger.files, prefix);
	return it != ledger.files.end() && pathkey::under_normal(p, it->path);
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

std::string writer_of(std::string_view path, int64_t mtime, const std::vector<Span>& spans, int64_t slack) {
	if (path.empty()) return {};
	const std::string p = wslist::normal(path);
	const size_t slash = p.rfind('/');
	const std::string name = slash == std::string::npos ? p : p.substr(slash + 1);
	auto names_it = [&](const Span& s) {
		if (name.empty()) return false;
		for (size_t at = s.command.find(name); at != std::string::npos; at = s.command.find(name, at + 1)) {
			// a word of the line ending there ("a.txt", "dir/a.txt", "'a.txt'"), not a longer name ("ba.txt", "a.txt2")
			const char before = at == 0 ? ' ' : s.command[at - 1];
			const size_t end = at + name.size();
			const char after = end >= s.command.size() ? ' ' : s.command[end];
			const auto bound = [](char c) { return !(std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-' || c == '.'); };
			if ((bound(before) || before == '/' || before == '\\') && bound(after)) return true;
		}
		return false;
	};
	std::vector<const Span*> candidates;
	for (const Span& s : spans) {
		if (mtime >= 0 && (mtime < s.start - slack || (s.end > 0 && mtime > s.end + slack))) continue;
		if (std::none_of(s.folders.begin(), s.folders.end(), [&](const std::string& f) { return wslist::path_in(f, p); })) continue;
		candidates.push_back(&s);
	}
	const auto named = [&](const Span* s) { return names_it(*s); };
	const bool any_named = std::any_of(candidates.begin(), candidates.end(), named);
	if (any_named) std::erase_if(candidates, [&](const Span* s) { return !named(s); });
	if (mtime < 0 && candidates.size() > 1 && !any_named) return {}; // gone, any time: not known
	const Span* best = nullptr;
	for (const Span* s : candidates)
		if (!best || s->start > best->start || (s->start == best->start && s->workspace < best->workspace)) best = s;
	return best ? best->workspace : std::string();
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
		if (!e.writers.empty()) {
			Json writers = Json::array();
			for (const Writer& w : e.writers) {
				Json one = Json::object({ { "session", w.session }, { "first", static_cast<long long>(w.first) }, { "last", static_cast<long long>(w.last) } });
				if (!w.bot.empty()) one.set("bot", Json(w.bot));
				if (!w.tool.empty()) one.set("tool", Json(w.tool));
				if (!w.after.empty()) one.set("after", Json(w.after));
				if (!w.before.empty()) one.set("before", Json(w.before));
				writers.push(std::move(one));
			}
			f.set("writers", std::move(writers));
		}
		if (!e.resolution.empty()) {
			f.set("resolution", Json(e.resolution));
			f.set("resolved_at", Json(static_cast<long long>(e.resolved_at)));
		}
		if (e.conflict_at > 0) {
			f.set("conflict_at", Json(static_cast<long long>(e.conflict_at)));
			f.set("conflict_with", Json(e.conflict_with));
			if (!e.conflict_workspace.empty()) f.set("conflict_workspace", Json(e.conflict_workspace));
		}
		if (!e.merge.by.empty()) {
			Json m = Json::object({ { "by", e.merge.by }, { "a", e.merge.a }, { "b", e.merge.b }, { "before", e.merge.before }, { "result", e.merge.result } });
			if (!e.merge.a_workspace.empty()) m.set("a_workspace", Json(e.merge.a_workspace));
			f.set("merge", std::move(m));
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
		for (const Json& w : f["writers"].items()) {
			if (!w.is_object() || w["session"].as_string().empty()) continue;
			e.writers.push_back({ w["session"].as_string(), w["bot"].as_string(), static_cast<int64_t>(w["first"].as_number()),
				static_cast<int64_t>(w["last"].as_number()), w["tool"].as_string(), w["after"].as_string(), w["before"].as_string() });
		}
		e.resolution = f["resolution"].as_string();
		e.resolved_at = e.resolution.empty() ? 0 : static_cast<int64_t>(f["resolved_at"].as_number());
		e.conflict_at = static_cast<int64_t>(f["conflict_at"].as_number());
		if (e.conflict_at > 0) {
			e.conflict_with = f["conflict_with"].as_string();
			e.conflict_workspace = f["conflict_workspace"].as_string();
		}
		if (const Json& m = f["merge"]; m.is_object() && !m["by"].as_string().empty())
			e.merge = { m["by"].as_string(), m["a"].as_string(), m["b"].as_string(), m["a_workspace"].as_string(), m["before"].as_string(), m["result"].as_string() };
		const auto it = lower(ledger.files, e.path);
		if (it != ledger.files.end() && same(it->path, e.path)) continue;
		ledger.files.insert(it, std::move(e));
	}
	return ledger;
}

} // namespace ed::wsledger
