#include "agentmsg/agent_queue.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <format>
#include <system_error>

#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

namespace ed::agentmsg {

namespace {

constexpr int kVersion = 1;

std::string lower(std::string_view s) {
	std::string out(s);
	for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	return out;
}

int id_number(std::string_view id) {
	if (id.size() < 2 || id[0] != 'q') return 0;
	int n = 0;
	for (size_t i = 1; i < id.size(); ++i) {
		if (!std::isdigit(static_cast<unsigned char>(id[i]))) return 0;
		n = n * 10 + (id[i] - '0');
	}
	return n;
}

} // namespace

std::string_view state_key(ItemState s) {
	switch (s) {
	case ItemState::Queued: return "queued";
	case ItemState::Running: return "running";
	case ItemState::Paused: return "paused";
	case ItemState::Done: return "done";
	case ItemState::Failed: return "failed";
	case ItemState::Cancelled: return "cancelled";
	}
	return "queued";
}

std::optional<ItemState> state_from(std::string_view key) {
	for (ItemState s : { ItemState::Queued, ItemState::Running, ItemState::Paused, ItemState::Done, ItemState::Failed, ItemState::Cancelled }) {
		if (state_key(s) == key) return s;
	}
	return std::nullopt;
}

std::string_view priority_key(Priority p) {
	switch (p) {
	case Priority::Low: return "low";
	case Priority::Normal: return "normal";
	case Priority::High: return "high";
	case Priority::Urgent: return "urgent";
	}
	return "normal";
}

std::optional<Priority> priority_from(std::string_view key) {
	const std::string k = lower(key);
	if (k.empty() || k == "normal") return Priority::Normal;
	if (k == "low") return Priority::Low;
	if (k == "high") return Priority::High;
	if (k == "urgent") return Priority::Urgent;
	return std::nullopt;
}

Json to_json(const QueueItem& i) {
	Json files = Json::array();
	for (const auto& f : i.files) files.push(f);
	Json j = Json::object({ { "id", i.id }, { "owner", i.owner }, { "from", i.from }, { "task", i.task }, { "priority", std::string(priority_key(i.priority)) },
		{ "state", std::string(state_key(i.state)) }, { "created", static_cast<double>(i.created) } });
	auto opt = [&](const char* key, const std::string& v) {
		if (!v.empty()) j.set(key, v);
	};
	opt("from_session", i.from_session);
	opt("after", i.after);
	opt("message", i.message);
	opt("thread", i.thread);
	opt("cwd", i.cwd);
	opt("mode", i.mode);
	opt("engine", i.engine);
	opt("model", i.model);
	opt("run", i.run);
	opt("session", i.session);
	opt("result", i.result);
	opt("note", i.note);
	if (i.depth) j.set("depth", i.depth);
	if (i.started) j.set("started", static_cast<double>(i.started));
	if (i.ended) j.set("ended", static_cast<double>(i.ended));
	if (!i.files.empty()) j.set("files", std::move(files));
	if (i.archived) j.set("archived", true);
	return j;
}

std::optional<QueueItem> item_from_json(const Json& j) {
	if (!j.is_object() || !j["id"].is_string() || j["id"].as_string().empty()) return std::nullopt;
	QueueItem i;
	i.id = j["id"].as_string();
	i.owner = j["owner"].as_string();
	i.from = j["from"].as_string();
	i.from_session = j["from_session"].as_string();
	i.task = j["task"].as_string();
	i.priority = priority_from(j["priority"].as_string()).value_or(Priority::Normal);
	i.state = state_from(j["state"].as_string()).value_or(ItemState::Queued);
	i.created = static_cast<int64_t>(j["created"].as_number());
	i.started = static_cast<int64_t>(j["started"].as_number());
	i.ended = static_cast<int64_t>(j["ended"].as_number());
	i.after = j["after"].as_string();
	i.message = j["message"].as_string();
	i.thread = j["thread"].as_string();
	i.depth = j["depth"].as_int(0);
	i.cwd = j["cwd"].as_string();
	i.mode = j["mode"].as_string();
	i.engine = j["engine"].as_string();
	i.model = j["model"].as_string();
	i.run = j["run"].as_string();
	i.session = j["session"].as_string();
	i.result = j["result"].as_string();
	i.note = j["note"].as_string();
	for (const Json& f : j["files"].items()) {
		if (f.is_string()) i.files.push_back(f.as_string());
	}
	i.archived = j["archived"].as_bool(false);
	return i;
}

Json to_json(const QueueFile& q) {
	Json items = Json::array();
	for (const auto& i : q.items) items.push(to_json(i));
	Json j = Json::object({ { "version", kVersion }, { "teammate", q.teammate }, { "paused", q.paused }, { "items", std::move(items) } });
	if (q.concurrency > 0) j.set("concurrency", q.concurrency);
	return j;
}

std::optional<QueueFile> queue_from_json(const Json& j) {
	if (!j.is_object() || !j["teammate"].is_string() || !j["items"].is_array()) return std::nullopt;
	QueueFile q;
	q.teammate = j["teammate"].as_string();
	q.paused = j["paused"].as_bool(false);
	q.concurrency = std::clamp(j["concurrency"].as_int(0), 0, 16);
	for (const Json& it : j["items"].items()) {
		if (auto i = item_from_json(it)) {
			i->owner = q.teammate;
			q.items.push_back(std::move(*i));
		}
	}
	return q;
}

bool write_atomic(const fs::path& path, std::string_view data, std::string& error) {
	std::error_code ec;
	fs::create_directories(path.parent_path(), ec);
	fs::path temporary = path;
	temporary += ".tmp";
	FILE* f = nullptr;
#ifdef _WIN32
	f = _wfopen(temporary.c_str(), L"wb");
#else
	f = std::fopen(temporary.c_str(), "wb");
#endif
	if (!f) {
		error = "cannot write " + temporary.string();
		return false;
	}
	bool ok = std::fwrite(data.data(), 1, data.size(), f) == data.size();
	ok = std::fflush(f) == 0 && ok;
	// on the disk before it replaces the old one (a power cut after the rename keeps the new data)
#ifdef _WIN32
	ok = _commit(_fileno(f)) == 0 && ok;
#else
	ok = fsync(fileno(f)) == 0 && ok;
#endif
	ok = std::fclose(f) == 0 && ok;
	if (!ok) {
		fs::remove(temporary, ec);
		error = "cannot write " + temporary.string();
		return false;
	}
	fs::rename(temporary, path, ec);
	if (ec) {
		fs::remove(temporary, ec);
		error = "cannot replace " + path.string() + ": " + ec.message();
		return false;
	}
	return true;
}

std::string file_stem(std::string_view teammate) {
	std::string out;
	for (char c : teammate) out += std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_' || c == '.' ? c : '_';
	if (out.empty() || out[0] == '.') out = "_" + out;
	return out;
}

// ---------------------------------------------------------------------------

QueueStore::QueueStore(fs::path dir) : dir_(std::move(dir)) {}

fs::path QueueStore::file_of(const std::string& teammate) const { return dir_ / (file_stem(teammate) + ".json"); }

void QueueStore::load(int64_t now) {
	queues_.clear();
	next_ = 0;
	std::error_code ec;
	if (!fs::is_directory(dir_, ec)) return;
	for (const auto& entry : fs::directory_iterator(dir_, ec)) {
		const fs::path p = entry.path();
		if (p.extension() != ".json" || p.filename() == "messages.json") continue;
		std::string text;
		{
			FILE* f = nullptr;
#ifdef _WIN32
			f = _wfopen(p.c_str(), L"rb");
#else
			f = std::fopen(p.c_str(), "rb");
#endif
			if (!f) continue;
			char buf[8192];
			size_t n = 0;
			while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) text.append(buf, n);
			std::fclose(f);
		}
		const auto j = Json::parse(text);
		auto q = j ? queue_from_json(*j) : std::nullopt;
		if (!q) {
			// never lost: set aside for a look, the queue starts empty
			std::error_code e2;
			fs::rename(p, fs::path(p.string() + std::format(".corrupt-{}", now)), e2);
			last_error_ = "unreadable queue file set aside: " + p.filename().string();
			continue;
		}
		bool changed = false;
		for (QueueItem& i : q->items) {
			next_ = std::max(next_, id_number(i.id));
			if (i.state == ItemState::Running) {
				// its session went with the editor: paused, so it is not done twice without a look
				i.state = ItemState::Paused;
				i.note = "interrupted: the editor closed while it ran (Resume runs it again)";
				i.run.clear();
				changed = true;
			}
		}
		const std::string who = q->teammate;
		queues_[who] = std::move(*q);
		if (changed) save(who);
	}
}

QueueFile& QueueStore::queue(const std::string& teammate) {
	QueueFile& q = queues_[teammate];
	q.teammate = teammate;
	return q;
}

const QueueFile* QueueStore::find_queue(const std::string& teammate) const {
	auto it = queues_.find(teammate);
	return it == queues_.end() ? nullptr : &it->second;
}

std::pair<QueueFile*, size_t> QueueStore::locate(const std::string& id) {
	for (auto& [who, q] : queues_) {
		(void)who;
		for (size_t i = 0; i < q.items.size(); ++i) {
			if (q.items[i].id == id) return { &q, i };
		}
	}
	return { nullptr, 0 };
}

QueueItem* QueueStore::find(const std::string& id) {
	auto [q, i] = locate(id);
	return q ? &q->items[i] : nullptr;
}

const QueueItem* QueueStore::find(const std::string& id) const { return const_cast<QueueStore*>(this)->find(id); }

std::string QueueStore::next_id() { return std::format("q{}", ++next_); }

QueueItem& QueueStore::enqueue(QueueItem item) {
	if (item.id.empty()) item.id = next_id();
	else next_ = std::max(next_, id_number(item.id));
	QueueFile& q = queue(item.owner);
	// after the last unfinished item of the same or a higher priority
	size_t at = 0;
	for (size_t i = 0; i < q.items.size(); ++i) {
		const QueueItem& o = q.items[i];
		if (finished(o.state) || o.archived) continue;
		// never ahead of one that already runs
		if (o.state == ItemState::Running || static_cast<int>(o.priority) >= static_cast<int>(item.priority)) at = i + 1;
	}
	// finished ones stay where they were; an empty queue: at the end of what it shows
	if (at == 0) {
		at = q.items.size();
		for (size_t i = 0; i < q.items.size(); ++i) {
			if (!finished(q.items[i].state) && !q.items[i].archived) {
				at = i;
				break;
			}
		}
	}
	q.items.insert(q.items.begin() + static_cast<std::ptrdiff_t>(at), std::move(item));
	const std::string who = q.teammate;
	QueueItem& out = q.items[at];
	save(who);
	return *find(out.id);
}

bool QueueStore::reorder(const std::string& id, size_t index, std::string& error) {
	auto [q, i] = locate(id);
	if (!q) {
		error = "No queue item " + id;
		return false;
	}
	if (index >= q->items.size()) index = q->items.size() - 1;
	if (index == i) return true;
	QueueItem moved = std::move(q->items[i]);
	q->items.erase(q->items.begin() + static_cast<std::ptrdiff_t>(i));
	q->items.insert(q->items.begin() + static_cast<std::ptrdiff_t>(index), std::move(moved));
	return save(q->teammate);
}

bool QueueStore::pause(const std::string& id, std::string& error) {
	QueueItem* i = find(id);
	if (!i) return (error = "No queue item " + id), false;
	if (i->state != ItemState::Queued) return (error = std::format("{} is {}: only a queued task pauses", id, state_key(i->state))), false;
	i->state = ItemState::Paused;
	return save(i->owner);
}

bool QueueStore::resume(const std::string& id, std::string& error) {
	QueueItem* i = find(id);
	if (!i) return (error = "No queue item " + id), false;
	if (i->state != ItemState::Paused && i->state != ItemState::Failed && i->state != ItemState::Cancelled)
		return (error = std::format("{} is {}: nothing to resume", id, state_key(i->state))), false;
	i->state = ItemState::Queued;
	i->archived = false;
	i->ended = 0;
	if (i->note.starts_with("interrupted")) i->note.clear();
	return save(i->owner);
}

bool QueueStore::cancel(const std::string& id, ItemState& was, std::string& error) {
	QueueItem* i = find(id);
	if (!i) return (error = "No queue item " + id), false;
	was = i->state;
	if (finished(i->state)) return (error = std::format("{} is {} already", id, state_key(i->state))), false;
	i->state = ItemState::Cancelled;
	return save(i->owner);
}

bool QueueStore::reassign(const std::string& id, const std::string& to, std::string& error) {
	auto [q, at] = locate(id);
	if (!q) return (error = "No queue item " + id), false;
	if (to.empty()) return (error = "Reassign to whom?"), false;
	QueueItem item = q->items[at];
	if (item.state == ItemState::Running) return (error = id + " is running: cancel it first, then reassign"), false;
	if (item.owner == to) return true;
	const std::string from = q->teammate;
	q->items.erase(q->items.begin() + static_cast<std::ptrdiff_t>(at));
	save(from);
	item.note = "reassigned from " + from;
	item.owner = to;
	if (finished(item.state)) item.state = ItemState::Queued;
	item.archived = false;
	item.run.clear();
	item.session.clear();
	item.started = item.ended = 0;
	enqueue(std::move(item));
	return true;
}

bool QueueStore::archive(const std::string& id, std::string& error) {
	QueueItem* i = find(id);
	if (!i) return (error = "No queue item " + id), false;
	if (!finished(i->state)) return (error = id + " is not finished: cancel it first"), false;
	i->archived = true;
	return save(i->owner);
}

size_t QueueStore::archive_finished(const std::string& teammate) {
	size_t n = 0;
	for (auto& [who, q] : queues_) {
		if (!teammate.empty() && who != teammate) continue;
		bool any = false;
		for (QueueItem& i : q.items) {
			if (finished(i.state) && !i.archived) {
				i.archived = true;
				any = true;
				++n;
			}
		}
		if (any) save(who);
	}
	return n;
}

void QueueStore::set_queue_paused(const std::string& teammate, bool paused) {
	queue(teammate).paused = paused;
	save(teammate);
}

void QueueStore::set_concurrency(const std::string& teammate, int n) {
	queue(teammate).concurrency = std::clamp(n, 0, 16);
	save(teammate);
}

std::vector<std::string> QueueStore::runnable(int default_concurrency, std::vector<std::string>* blocked) const {
	std::vector<std::string> out;
	for (const auto& [who, q] : queues_) {
		(void)who;
		if (q.paused) continue;
		const int cap = q.concurrency > 0 ? q.concurrency : std::max(1, default_concurrency);
		int busy = 0;
		for (const QueueItem& i : q.items) busy += i.state == ItemState::Running ? 1 : 0;
		for (const QueueItem& i : q.items) {
			if (busy >= cap) break;
			if (i.state != ItemState::Queued || i.archived) continue;
			if (!i.after.empty()) {
				const QueueItem* dep = find(i.after);
				if (dep && (dep->state == ItemState::Failed || dep->state == ItemState::Cancelled)) {
					if (blocked) blocked->push_back(i.id);
					continue;
				}
				if (dep && dep->state != ItemState::Done) continue; // waits (a missing one: gone, so it may go)
			}
			out.push_back(i.id);
			++busy;
		}
	}
	return out;
}

size_t QueueStore::pending(const std::string& teammate) const {
	const QueueFile* q = find_queue(teammate);
	if (!q) return 0;
	return static_cast<size_t>(std::count_if(q->items.begin(), q->items.end(), [](const QueueItem& i) { return !finished(i.state) && !i.archived; }));
}

size_t QueueStore::running(const std::string& teammate) const {
	const QueueFile* q = find_queue(teammate);
	if (!q) return 0;
	return static_cast<size_t>(std::count_if(q->items.begin(), q->items.end(), [](const QueueItem& i) { return i.state == ItemState::Running; }));
}

bool QueueStore::save(const std::string& teammate) {
	auto it = queues_.find(teammate);
	if (it == queues_.end()) return true;
	QueueFile& q = it->second;
	// the oldest archived ones go when there are too many
	size_t archived = 0;
	for (const QueueItem& i : q.items) archived += i.archived ? 1 : 0;
	for (size_t k = 0; archived > archive_limit_ && k < q.items.size();) {
		if (q.items[k].archived) {
			q.items.erase(q.items.begin() + static_cast<std::ptrdiff_t>(k));
			--archived;
		} else ++k;
	}
	std::string error;
	if (!write_atomic(file_of(teammate), to_json(q).dump(), error)) {
		last_error_ = error;
		return false;
	}
	return true;
}

} // namespace ed::agentmsg
