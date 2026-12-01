#include "claude/session_index.hpp"

#include "claude/agent_protocol.hpp"
#include "claude/claude_model.hpp"
#include "core/files.hpp"
#include "core/json.hpp"

#include <chrono>
#include <cstdlib>
#include <fstream>

namespace ed::claude {

int64_t unix_seconds(fs::file_time_type t) {
	// file_clock -> system_clock through "now" on both clocks (file_clock::to_sys is missing
	// from MSVC, clock_cast from older libc++); a second of precision is enough
	const auto sys = std::chrono::system_clock::now() +
		std::chrono::duration_cast<std::chrono::system_clock::duration>(t - fs::file_time_type::clock::now());
	return std::chrono::duration_cast<std::chrono::seconds>(sys.time_since_epoch()).count();
}

std::string read_range(const fs::path& path, uintmax_t offset, size_t limit) {
	std::ifstream in(path, std::ios::binary);
	if (!in) return {};
	if (offset) in.seekg(static_cast<std::streamoff>(offset));
	std::string out(limit, '\0');
	in.read(out.data(), static_cast<std::streamsize>(limit));
	out.resize(static_cast<size_t>(in.gcount()));
	return out;
}

int64_t last_line_time(std::string_view tail) {
	// from the last line back: the first complete one with a timestamp
	size_t end = tail.size();
	while (end > 0) {
		const size_t nl = end > 0 ? tail.rfind('\n', end - 1) : std::string_view::npos;
		const size_t start = nl == std::string_view::npos ? 0 : nl + 1;
		const std::string_view line = tail.substr(start, end - start);
		// the tail's first line is cut (unless the tail is the whole file): only parsed when it is whole JSON
		if (const size_t at = line.find("\"timestamp\":\""); at != std::string_view::npos) {
			const size_t from = at + 13;
			const size_t to = line.find('"', from);
			if (to != std::string_view::npos) {
				if (const int64_t t = parse_iso_time(line.substr(from, to - from))) return t;
			}
		}
		if (nl == std::string_view::npos) break;
		end = nl;
	}
	return 0;
}

TranscriptMeta read_transcript_meta(const fs::path& jsonl, uintmax_t size, fs::file_time_type mtime) {
	TranscriptMeta m;
	m.path = files::generic(jsonl);
	m.id = jsonl.stem().string();
	m.size = size;
	m.mtime = unix_seconds(mtime);
	m.stamp = static_cast<int64_t>(mtime.time_since_epoch().count());
	// the head: the first prompt and the folder (a session may open with long lines: a
	// snapshot, a summary; more is read when no prompt came in the first part)
	std::string head = read_range(jsonl, 0, kMetaHead);
	m.title = scan_transcript(head, 400).title;
	if (m.title.empty() && size > head.size() && head.size() == kMetaHead) {
		head = read_range(jsonl, 0, kMetaHeadMax);
		m.title = scan_transcript(head, 2000).title;
	}
	m.cwd = transcript_cwd(head);
	// the tail: when it was last said
	if (size > head.size()) {
		const uintmax_t from = size > kMetaTail ? size - kMetaTail : 0;
		m.last = last_line_time(read_range(jsonl, from, kMetaTail));
	} else {
		m.last = last_line_time(head);
	}
	return m;
}

size_t tail_turn_start(std::string_view tail) {
	const size_t first = tail.find('\n');
	if (first == std::string_view::npos) return std::string_view::npos;
	size_t start = first + 1;
	while (start < tail.size()) {
		size_t end = tail.find('\n', start);
		if (end == std::string_view::npos) break; // the last line may still be written
		const std::string_view line = tail.substr(start, end - start);
		if (line.find("\"type\":\"user\"") != std::string_view::npos && line.find("\"tool_result\"") == std::string_view::npos &&
			line.find("\"isSidechain\":true") == std::string_view::npos && line.find("\"isMeta\":true") == std::string_view::npos &&
			line.find("\"parent_tool_use_id\":\"") == std::string_view::npos)
			return start;
		start = end + 1;
	}
	return first + 1 < tail.size() ? first + 1 : std::string_view::npos;
}

// ---------------------------------------------------------------------------

TranscriptIndex& TranscriptIndex::shared() {
	static TranscriptIndex index(files::config_dir() / "session-index");
	return index;
}

fs::path TranscriptIndex::file_of(const fs::path& folder) const {
	std::string name = folder.filename().string();
	if (name.empty()) name = folder.parent_path().filename().string();
	return dir_ / (name + ".json");
}

TranscriptIndex::Folder& TranscriptIndex::folder_of(const fs::path& folder) {
	Folder& f = folders_[files::generic(folder)];
	if (f.loaded) return f;
	f.loaded = true;
	std::string text;
	if (!files::read(file_of(folder), text)) return f;
	const auto parsed = Json::parse(text);
	if (!parsed || !parsed->is_object() || (*parsed)["version"].as_int() != 1) return f;
	for (const Json& e : (*parsed)["sessions"].items()) {
		TranscriptMeta m;
		m.path = e["path"].as_string();
		if (m.path.empty()) continue;
		m.id = e["id"].as_string();
		m.title = e["title"].as_string();
		m.cwd = e["cwd"].as_string();
		m.size = static_cast<uintmax_t>(e["size"].as_number());
		m.mtime = static_cast<int64_t>(e["mtime"].as_number());
		m.stamp = std::strtoll(e["stamp"].as_string().c_str(), nullptr, 10);
		m.last = static_cast<int64_t>(e["last"].as_number());
		f.entries.emplace(m.path, std::move(m));
	}
	return f;
}

void TranscriptIndex::save(const fs::path& folder, const Folder& f) const {
	Json sessions = Json::array();
	for (const auto& [path, m] : f.entries) {
		sessions.push(Json::object({ { "path", m.path }, { "id", m.id }, { "title", m.title }, { "cwd", m.cwd },
			{ "size", static_cast<double>(m.size) }, { "mtime", static_cast<double>(m.mtime) },
			// ticks of the file clock (nanoseconds: more than a double holds exactly)
			{ "stamp", std::to_string(m.stamp) }, { "last", static_cast<double>(m.last) } }));
	}
	Json doc = Json::object({ { "version", 1 }, { "folder", files::generic(folder) }, { "sessions", std::move(sessions) } });
	std::error_code error;
	fs::create_directories(dir_, error);
	files::write(file_of(folder), doc.dump());
}

std::vector<TranscriptMeta> TranscriptIndex::cached(const fs::path& folder) {
	std::lock_guard lock(mutex_);
	const Folder& f = folder_of(folder);
	std::vector<TranscriptMeta> out;
	out.reserve(f.entries.size());
	for (const auto& [path, m] : f.entries) out.push_back(m);
	return out;
}

std::vector<TranscriptMeta> TranscriptIndex::scan(const fs::path& folder, size_t* read) {
	// the folder listed without the lock (the disk is slow; the index is not)
	struct Seen {
		fs::path path;
		uintmax_t size = 0;
		fs::file_time_type time{};
	};
	std::vector<Seen> seen;
	std::error_code error;
	for (fs::directory_iterator it(folder, error), end; !error && it != end; it.increment(error)) {
		if (it->path().extension() != ".jsonl") continue;
		std::error_code e;
		Seen s{ it->path(), it->file_size(e), it->last_write_time(e) };
		if (!e) seen.push_back(std::move(s));
	}
	std::map<std::string, TranscriptMeta> known;
	{
		std::lock_guard lock(mutex_);
		known = folder_of(folder).entries;
	}
	std::map<std::string, TranscriptMeta> next;
	size_t reads = 0;
	bool changed = false;
	for (const Seen& s : seen) {
		const std::string key = files::generic(s.path);
		const int64_t stamp = static_cast<int64_t>(s.time.time_since_epoch().count());
		if (const auto it = known.find(key); it != known.end() && it->second.size == s.size && it->second.stamp == stamp) {
			next.emplace(key, it->second);
			continue;
		}
		next.emplace(key, read_transcript_meta(s.path, s.size, s.time));
		++reads;
		changed = true;
	}
	if (next.size() != known.size()) changed = true; // some went away
	std::vector<TranscriptMeta> out;
	out.reserve(next.size());
	for (const auto& [path, m] : next) out.push_back(m);
	{
		std::lock_guard lock(mutex_);
		Folder& f = folder_of(folder);
		f.entries = std::move(next);
		if (changed) save(folder, f);
	}
	if (read) *read = reads;
	return out;
}

} // namespace ed::claude
