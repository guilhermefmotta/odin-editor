#include "session/session_history.hpp"

#include "core/files.hpp"
#include "core/json.hpp"
#include "session/session_index.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <format>
#include <set>
#include <system_error>
#include <utility>

namespace ed::session {

namespace {

const char* kind_name(Block::Kind k) {
	switch (k) {
	case Block::Kind::User: return "user";
	case Block::Kind::Text: return "text";
	case Block::Kind::Tool: return "tool";
	case Block::Kind::Result: return "result";
	case Block::Kind::Error: return "error";
	case Block::Kind::Skill: return "skill";
	case Block::Kind::Notice: return "notice";
	case Block::Kind::Thinking: return "thinking";
	case Block::Kind::Approval: return "approval";
	case Block::Kind::Pick: return "pick";
	}
	return "text";
}

std::optional<Block::Kind> kind_of(std::string_view name) {
	if (name == "user") return Block::Kind::User;
	if (name == "text") return Block::Kind::Text;
	if (name == "tool") return Block::Kind::Tool;
	if (name == "result") return Block::Kind::Result;
	if (name == "error") return Block::Kind::Error;
	if (name == "skill") return Block::Kind::Skill;
	if (name == "pick") return Block::Kind::Pick; // (an Odin from before it leaves the line out)
	return std::nullopt;
}

// at most `n` bytes, cut on a character
std::string cut(std::string_view text, size_t n) {
	if (text.size() <= n) return std::string(text);
	size_t at = n;
	while (at > 0 && (static_cast<unsigned char>(text[at]) & 0xC0) == 0x80) --at;
	return std::string(text.substr(0, at));
}

bool blank(std::string_view text) { return text.find_first_not_of(" \n\t\r") == std::string_view::npos; }

} // namespace

bool history_kept(const Block& b) {
	switch (b.kind) {
	case Block::Kind::User: return !blank(b.text) || !b.files.empty() || !b.images.empty();
	case Block::Kind::Text: return !blank(b.text);
	case Block::Kind::Tool:
	case Block::Kind::Result:
	case Block::Kind::Error:
	case Block::Kind::Pick:
	case Block::Kind::Skill: return true;
	default: return false;
	}
}

std::string history_line(const Block& b, size_t result_max) {
	Json j = Json::object({ { "k", kind_name(b.kind) } });
	if (!b.text.empty()) j.set("t", Json(b.text));
	// a message's pictures and files are not kept: their names say they were there
	if (b.kind == Block::Kind::User) {
		Json names = Json::array();
		for (const BlockImageRef& image : b.images)
			if (image) names.push(Json(image->name));
		for (const AttachedFile& f : b.files) names.push(Json(f.name));
		if (names.size() > 0) j.set("f", std::move(names));
	}
	if (!b.tool_name.empty()) j.set("n", Json(b.tool_name));
	if (!b.tool_arg.empty()) j.set("a", Json(b.tool_arg));
	if (!b.label.empty()) j.set("l", Json(b.label));
	if (!b.result.empty()) j.set("r", Json(cut(b.result, result_max)));
	if (b.state == Block::State::Failed) j.set("s", Json("failed"));
	if (b.when > 0) j.set("w", Json(static_cast<long long>(b.when)));
	if (b.seconds >= 0.1) j.set("d", Json(b.seconds)); // how long the step took
	if (!b.agent.empty()) j.set("g", Json(b.agent));
	switch (b.origin.kind) {
	case Block::Origin::Kind::User: j.set("o", Json("user")); break;
	case Block::Origin::Kind::Editor: j.set("o", Json("editor")); break;
	case Block::Origin::Kind::Engine:
		j.set("o", Json(b.origin.engine));
		if (!b.origin.model.empty()) j.set("om", Json(b.origin.model));
		break;
	case Block::Origin::Kind::Unknown: break;
	}
	if (!b.to.empty()) {
		Json to = Json::array();
		for (const std::string& lane : b.to) to.push(Json(lane));
		j.set("to", std::move(to));
	}
	if (!b.fanout.empty()) j.set("fo", Json(b.fanout));
	return j.dump();
}

std::optional<Block> parse_history_line(std::string_view line) {
	while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.remove_suffix(1);
	if (line.empty() || line.front() != '{') return std::nullopt;
	const std::optional<Json> j = Json::parse(line);
	if (!j || !j->is_object()) return std::nullopt;
	const std::optional<Block::Kind> kind = kind_of((*j)["k"].as_string());
	if (!kind) return std::nullopt;
	Block b;
	b.kind = *kind;
	b.text = (*j)["t"].as_string();
	b.tool_name = (*j)["n"].as_string();
	b.tool_arg = (*j)["a"].as_string();
	b.label = (*j)["l"].as_string();
	b.result = (*j)["r"].as_string();
	b.result_chars = b.result.size();
	b.state = (*j)["s"].as_string() == "failed" ? Block::State::Failed : Block::State::Done;
	b.when = static_cast<int64_t>((*j)["w"].as_number());
	b.seconds = std::max(0.0, (*j)["d"].as_number());
	b.agent = (*j)["g"].as_string();
	for (const Json& name : (*j)["f"].items())
		if (name.is_string()) b.files.push_back({ name.as_string(), {}, {}, {}, {}, 0 });
	if (const std::string& o = (*j)["o"].as_string(); o == "user") b.origin.kind = Block::Origin::Kind::User;
	else if (o == "editor") b.origin.kind = Block::Origin::Kind::Editor;
	else if (!o.empty()) b.origin = { Block::Origin::Kind::Engine, o, (*j)["om"].as_string() };
	for (const Json& lane : (*j)["to"].items())
		if (lane.is_string()) b.to.push_back(lane.as_string());
	b.fanout = (*j)["fo"].as_string();
	return b;
}

std::vector<Block> parse_history(std::string_view text) {
	std::vector<Block> out;
	size_t start = 0;
	while (start < text.size()) {
		size_t end = text.find('\n', start);
		if (end == std::string_view::npos) end = text.size();
		if (std::optional<Block> b = parse_history_line(text.substr(start, end - start))) out.push_back(std::move(*b));
		start = end + 1;
	}
	return out;
}

std::string history_chunk(const std::vector<Block>& blocks, size_t from, size_t& next) {
	std::string out;
	size_t i = std::min(from, blocks.size());
	for (; i < blocks.size(); ++i) {
		const Block& b = blocks[i];
		// a step or an answer still at work: it (and what follows) goes with the next write
		if ((b.kind == Block::Kind::Tool || b.kind == Block::Kind::Text) && b.state == Block::State::Running && b.streamed) break;
		if (b.kind == Block::Kind::Tool && b.state == Block::State::Running) break;
		if (!history_kept(b)) continue;
		out += history_line(b);
		out += '\n';
	}
	next = i;
	return out;
}

std::string safe_key(const std::string& key) {
	std::string safe;
	for (char c : key) safe += (std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_' || c == '.') ? c : '_';
	if (safe.empty()) safe = "_";
	return safe;
}

fs::path history_file(const fs::path& config_dir, const std::string& key) { return config_dir / "session-history" / (safe_key(key) + ".jsonl"); }

std::string history_stem(std::string_view name) {
	for (std::string_view ext : { std::string_view(".sync.json"), std::string_view(".jsonl") })
		if (name.size() > ext.size() && name.ends_with(ext)) return std::string(name.substr(0, name.size() - ext.size()));
	return {};
}

namespace {
// "<seconds>-<n>": a key Sessions::fresh_key made (an Odin session: its record is always in sessions.tsv)
bool odin_key(std::string_view k) {
	const size_t dash = k.find('-');
	if (dash == std::string_view::npos || dash == 0 || dash + 1 >= k.size()) return false;
	return std::all_of(k.begin(), k.begin() + static_cast<std::ptrdiff_t>(dash), [](char c) { return c >= '0' && c <= '9'; }) &&
		std::all_of(k.begin() + static_cast<std::ptrdiff_t>(dash) + 1, k.end(), [](char c) { return c >= '0' && c <= '9'; });
}
} // namespace

std::vector<std::string> orphan_histories(const std::vector<DiskFile>& files, const std::vector<std::string>& live, int64_t now_s, int64_t min_age_s) {
	std::vector<std::string> out;
	const std::set<std::string> alive(live.begin(), live.end());
	for (const DiskFile& f : files) {
		const std::string stem = history_stem(f.name);
		if (stem.empty() || !odin_key(stem) || alive.count(stem)) continue;
		if (now_s - f.mtime_s < min_age_s) continue; // another window's new session, its record not written yet
		out.push_back(f.name);
	}
	return out;
}

std::string handoff_owner(std::string_view name) {
	if (!name.ends_with(".md")) return {};
	name.remove_suffix(3);
	const size_t dash = name.find('-');
	if (dash == std::string_view::npos || dash == 0) return {};
	if (!std::all_of(name.begin(), name.begin() + static_cast<std::ptrdiff_t>(dash), [](char c) { return c >= '0' && c <= '9'; })) return {};
	std::string_view owner = name.substr(dash + 1);
	for (std::string_view suffix : { std::string_view("-fresh"), std::string_view("-edited") })
		if (owner.size() > suffix.size() && owner.ends_with(suffix)) owner.remove_suffix(suffix.size());
	return std::string(owner);
}

std::vector<std::string> handoffs_to_prune(std::vector<DiskFile> files, const std::vector<std::string>& live, int64_t now_s, size_t keep, int64_t max_age_s) {
	std::erase_if(files, [](const DiskFile& f) { return handoff_owner(f.name).empty(); }); // not one of Odin's: left alone
	std::sort(files.begin(), files.end(), [](const DiskFile& a, const DiskFile& b) { return a.mtime_s != b.mtime_s ? a.mtime_s > b.mtime_s : a.name > b.name; });
	std::set<std::string> owners; // the first 12 characters of a live record's key (as the names have it)
	for (const std::string& k : live) owners.insert(k.substr(0, 12));
	std::set<std::string> newest_seen;
	std::vector<std::string> out;
	for (size_t i = 0; i < files.size(); ++i) {
		const std::string owner = handoff_owner(files[i].name);
		const bool newest_of_live = owners.count(owner) && newest_seen.insert(owner).second;
		if (newest_of_live) continue;
		if (i >= keep || now_s - files[i].mtime_s > max_age_s) out.push_back(files[i].name);
	}
	return out;
}

bool append_history(const fs::path& file, std::string_view text) {
	if (text.empty()) return true;
	std::error_code error;
	fs::create_directories(file.parent_path(), error);
	return files::append(file, text);
}

bool write_history(const fs::path& file, const std::vector<Block>& blocks) {
	std::string text;
	for (const Block& b : blocks)
		if (history_kept(b)) text += history_line(b) + "\n";
	std::error_code error;
	fs::create_directories(file.parent_path(), error);
	return files::write(file, text);
}

std::vector<Block> engine_blocks(std::string_view text, const std::string& format, const std::string& session_id, const std::string& cwd) {
	Conversation c;
	auto apply = [&](std::string_view all) {
		size_t start = 0;
		while (start < all.size()) {
			size_t end = all.find('\n', start);
			if (end == std::string_view::npos) end = all.size();
			c.apply_line(all.substr(start, end - start));
			start = end + 1;
		}
	};
	if (format == "codex-rollout") {
		for (const std::string& line : codex_rollout_transcript(text, session_id, cwd)) c.apply_line(line);
	} else {
		apply(text);
	}
	c.settle();
	std::vector<Block> out;
	for (const Block& b : c.blocks())
		if (history_kept(b)) out.push_back(b);
	return out;
}

namespace {

std::string trimmed(std::string_view s) {
	while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
	while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
	return std::string(s);
}

// the copy's user message is the engine's (the engine's may carry what Odin put before it)
bool same_request(const Block& kept, const Block& engine) {
	const std::string a = trimmed(kept.text), b = trimmed(engine.text);
	if (a.empty()) return b.empty() && kept.files.size() == engine.files.size();
	return b == a || (b.size() > a.size() && b.ends_with(a));
}

} // namespace

namespace {

struct LastMatch {
	std::vector<size_t> mine, theirs; // the user messages of the copy, of the engine
	size_t best = SIZE_MAX;           // the engine's user message (index in `theirs`) that is the copy's last one
};

LastMatch match_last_request(const std::vector<Block>& kept, const std::vector<Block>& engine) {
	LastMatch m;
	std::vector<size_t>& mine = m.mine;
	std::vector<size_t>& theirs = m.theirs;
	for (size_t i = 0; i < kept.size(); ++i)
		if (kept[i].kind == Block::Kind::User) mine.push_back(i);
	for (size_t i = 0; i < engine.size(); ++i)
		if (engine[i].kind == Block::Kind::User) theirs.push_back(i);
	if (mine.empty() || theirs.empty()) return m;
	const Block& last = kept[mine.back()];
	size_t best_agree = 0;
	for (size_t t = 0; t < theirs.size(); ++t) {
		if (!same_request(last, engine[theirs[t]])) continue;
		size_t agree = 1;
		while (agree <= t && agree < mine.size() && same_request(kept[mine[mine.size() - 1 - agree]], engine[theirs[t - agree]])) ++agree;
		if (m.best == SIZE_MAX || agree > best_agree) {
			m.best = t;
			best_agree = agree;
		}
	}
	return m;
}

} // namespace

std::vector<Block> unsaved_tail(const std::vector<Block>& kept, const std::vector<Block>& engine) {
	const LastMatch m = match_last_request(kept, engine);
	if (m.best == SIZE_MAX) return {};
	// the copy's last turn: its steps after its last message; the engine's same turn, up to its next message
	const size_t mine_from = m.mine.back() + 1, theirs_from = m.theirs[m.best] + 1;
	const size_t theirs_end = m.best + 1 < m.theirs.size() ? m.theirs[m.best + 1] : engine.size();
	const size_t have = kept.size() - mine_from;
	bool agree = have <= theirs_end - theirs_from;
	for (size_t i = 0; agree && i < have; ++i) agree = kept[mine_from + i].kind == engine[theirs_from + i].kind;
	if (!agree) return outside_turns(kept, engine); // another shape: only what came after it
	return std::vector<Block>(engine.begin() + static_cast<std::ptrdiff_t>(theirs_from + have), engine.end());
}

std::vector<Block> outside_turns(const std::vector<Block>& kept, const std::vector<Block>& engine) {
	std::vector<size_t> mine, theirs; // the user messages
	for (size_t i = 0; i < kept.size(); ++i)
		if (kept[i].kind == Block::Kind::User) mine.push_back(i);
	for (size_t i = 0; i < engine.size(); ++i)
		if (engine[i].kind == Block::Kind::User) theirs.push_back(i);
	if (mine.empty() || theirs.empty()) return {};
	const Block& last = kept[mine.back()];
	// the engine's message that is the copy's last one: the most earlier messages agreeing, the first
	size_t best = SIZE_MAX, best_agree = 0;
	for (size_t t = 0; t < theirs.size(); ++t) {
		if (!same_request(last, engine[theirs[t]])) continue;
		size_t agree = 1;
		while (agree <= t && agree < mine.size() && same_request(kept[mine[mine.size() - 1 - agree]], engine[theirs[t - agree]])) ++agree;
		if (best == SIZE_MAX || agree > best_agree) {
			best = t;
			best_agree = agree;
		}
	}
	if (best == SIZE_MAX || best + 1 >= theirs.size()) return {};
	// its turn is the copy's; the turns after it are new
	return std::vector<Block>(engine.begin() + static_cast<std::ptrdiff_t>(theirs[best + 1]), engine.end());
}

fs::path sync_file(const fs::path& history) {
	fs::path p = history;
	p.replace_extension(".sync.json");
	return p;
}

std::optional<SyncMark> read_sync(const fs::path& history) {
	std::string text;
	if (!files::read(sync_file(history), text)) return std::nullopt;
	const std::optional<Json> j = Json::parse(text);
	if (!j || !j->is_object()) return std::nullopt;
	SyncMark m;
	m.path = (*j)["path"].as_string();
	m.size = static_cast<uintmax_t>((*j)["size"].as_number());
	m.mtime = static_cast<int64_t>((*j)["mtime"].as_number());
	return m;
}

bool write_sync(const fs::path& history, const SyncMark& mark) {
	std::error_code error;
	fs::create_directories(history.parent_path(), error);
	return files::write(sync_file(history),
		Json::object({ { "path", mark.path }, { "size", static_cast<unsigned long long>(mark.size) }, { "mtime", static_cast<long long>(mark.mtime) } }).dump() + "\n");
}

std::optional<SyncMark> sync_mark_of(const fs::path& engine_file) {
	if (engine_file.empty()) return std::nullopt;
	std::error_code error;
	const uintmax_t size = fs::file_size(engine_file, error);
	if (error) return std::nullopt;
	const auto time = fs::last_write_time(engine_file, error);
	if (error) return std::nullopt;
	SyncMark m;
	m.path = files::generic(engine_file);
	m.size = size;
	// the file clock's ticks as they are (only compared with the next look; never a calendar time)
	m.mtime = static_cast<int64_t>(time.time_since_epoch().count() / 1000);
	return m;
}

std::vector<Block> sync_history(const fs::path& history, const std::vector<Block>& kept, const EngineSource& source, size_t& imported) {
	imported = 0;
	std::vector<Block> out = kept;
	const std::optional<SyncMark> now = sync_mark_of(source.file);
	if (!now) return out; // the engine's history is gone (or never was): the copy as it is
	if (const std::optional<SyncMark> seen = read_sync(history); seen && *seen == *now) return out; // unchanged since the last look
	std::string text;
	if (!files::read(source.file, text)) return out;
	const std::vector<Block> theirs = engine_blocks(text, source.format, source.session_id, source.cwd);
	std::vector<Block> added = source.live ? unsaved_tail(kept, theirs) : outside_turns(kept, theirs);
	if (!added.empty()) {
		if (!source.engine.empty()) {
			for (Block& b : added) {
				if (b.origin.kind != Block::Origin::Kind::Unknown) continue;
				if (b.kind == Block::Kind::User) {
					b.origin.kind = Block::Origin::Kind::User;
					b.to = { source.engine };
				} else {
					b.origin = { Block::Origin::Kind::Engine, source.engine, {} };
				}
			}
		}
		std::string lines;
		for (const Block& b : added) lines += history_line(b) + "\n";
		if (!append_history(history, lines)) return out;
		out.insert(out.end(), added.begin(), added.end());
		imported = added.size();
	}
	write_sync(history, *now);
	return out;
}

size_t kept_position(const std::vector<Block>& blocks, int64_t kept) {
	if (kept < 0) return blocks.size();
	size_t i = 0;
	for (; i < blocks.size() && kept > 0; ++i)
		if (history_kept(blocks[i])) --kept;
	return i;
}

int64_t kept_count(const std::vector<Block>& blocks, size_t position) {
	int64_t n = 0;
	for (size_t i = 0; i < position && i < blocks.size(); ++i) n += history_kept(blocks[i]) ? 1 : 0;
	return n;
}

namespace {

// "Edit parse.cpp (+3 −1)": its counts (none: false)
bool label_counts(std::string_view label, long& added, long& removed) {
	const size_t open = label.rfind("(+");
	if (open == std::string_view::npos) return false;
	size_t i = open + 2;
	auto number = [&] {
		long n = 0;
		while (i < label.size() && label[i] >= '0' && label[i] <= '9') n = n * 10 + (label[i++] - '0');
		return n;
	};
	added += number();
	while (i < label.size() && !(label[i] >= '0' && label[i] <= '9') && label[i] != ')') ++i;
	removed += number();
	return true;
}

struct ChangedFile {
	std::string engine, path;
	long added = 0, removed = 0;
	bool counted = false;
};

} // namespace

Delta delta_handoff(const std::vector<Block>& blocks, size_t from, const std::string& lane, const DeltaOptions& options) {
	const auto named = [&](const std::string& id) {
		const std::string n = options.name && !id.empty() ? options.name(id) : id;
		return n.empty() ? std::string("Another engine") : n;
	};
	const auto who = [&](const Block& b) {
		std::string n = named(b.origin.engine);
		if (!b.origin.model.empty()) n += " (" + b.origin.model + ")";
		return n;
	};
	Delta d;
	std::vector<std::string> parts;
	std::vector<ChangedFile> files;
	std::string unfinished; // an engine still at its turn
	size_t i = std::min(from, blocks.size());
	for (; i < blocks.size(); ++i) {
		const Block& b = blocks[i];
		const bool own = b.origin.kind == Block::Origin::Kind::Engine && b.origin.engine == lane;
		if (own) continue;
		if (b.kind == Block::Kind::User) {
			if (std::find(options.later.begin(), options.later.end(), b.uid) != options.later.end()) break; // what follows may answer it
			if (std::find(b.to.begin(), b.to.end(), lane) != b.to.end() || !history_kept(b)) continue;
			std::string to;
			for (const std::string& t : b.to) to += (to.empty() ? "" : ", ") + named(t);
			const std::string by = b.origin.kind == Block::Origin::Kind::Engine ? named(b.origin.engine) : std::string("The user"); // (session_fanout)
			std::string text = cut(b.text, options.reply_max);
			for (const AttachedFile& f : b.files) text += (text.empty() ? "" : "\n") + ("[attached: " + f.name + "]");
			parts.push_back(std::format("{} wrote{}:\n{}\n", by, to.empty() ? std::string() : " to " + to, text));
			continue;
		}
		// which of the answers to one message counts from here on (only the user's last word on it)
		if (b.kind == Block::Kind::Pick) {
			if (!last_pick(blocks, i)) continue;
			const std::string pick = b.to.empty() ? std::string() : b.to.front();
			std::string asked;
			bool before = false; // a choice this lane was told, taken back now
			for (size_t k = 0; k < i; ++k) {
				if (blocks[k].fanout != b.fanout) continue;
				if (blocks[k].kind == Block::Kind::User && asked.empty()) asked = cut(blocks[k].text, 120);
				before = before || (blocks[k].kind == Block::Kind::Pick && k < from);
			}
			std::replace(asked.begin(), asked.end(), '\n', ' ');
			const std::string to = asked.empty() ? std::string("the message several engines got") : "\"" + asked + "\"";
			if (!pick.empty())
				parts.push_back(std::format("The user chose {} answer to {}: go on from that one; the other answers to it no longer count.\n",
					pick == lane ? std::string("your") : named(pick) + "'s", to));
			else if (before) parts.push_back(std::format("The user kept every engine's answer to {} after all.\n", to));
			continue;
		}
		// an answer or a step still at work: it, and what follows, goes with the next message
		if ((b.kind == Block::Kind::Text || b.kind == Block::Kind::Tool) && b.state == Block::State::Running &&
			(b.kind == Block::Kind::Tool || b.streamed) &&
			std::find(options.working.begin(), options.working.end(), b.origin.engine) != options.working.end()) {
			unfinished = named(b.origin.engine);
			break;
		}
		if (!history_kept(b) || b.origin.kind == Block::Origin::Kind::Editor) continue; // (a card of Odin's: told as a note)
		if (b.kind == Block::Kind::Text) {
			std::string text = cut(b.text, options.reply_max);
			if (text.size() < b.text.size()) text += "\n[cut]";
			if (!b.agent.empty()) parts.push_back(std::format("{}'s bot {} reported:\n{}\n", named(b.origin.engine), b.agent, text));
			else parts.push_back(std::format("{} answered:\n{}\n", who(b), text));
		} else if (b.kind == Block::Kind::Error && !blank(b.text)) {
			parts.push_back(std::format("{} stopped on an error: {}\n", who(b), cut(b.text, 400)));
		} else if (b.kind == Block::Kind::Tool && is_edit_tool(b.tool_name) && b.state == Block::State::Done && !b.tool_arg.empty()) {
			auto f = std::find_if(files.begin(), files.end(), [&](const ChangedFile& c) { return c.engine == b.origin.engine && c.path == b.tool_arg; });
			if (f == files.end()) f = files.insert(files.end(), ChangedFile{ b.origin.engine, b.tool_arg });
			f->counted = label_counts(b.label, f->added, f->removed) || f->counted;
		}
	}
	d.next = i;
	std::string changes;
	std::string of;
	for (const ChangedFile& f : files) {
		if (changes.empty() || of != f.engine) changes += std::format("Files changed by {}:\n", named(f.engine));
		of = f.engine;
		changes += "- " + f.path + (f.counted ? std::format(" (+{} \xE2\x88\x92{})", f.added, f.removed) : std::string()) + "\n";
	}
	if (!changes.empty()) parts.push_back(std::move(changes));
	if (options.notes) {
		parts.push_back(blank(*options.notes) ? std::string("The user removed the notes pinned to this session.\n")
											  : std::format("The user edited the notes pinned to this session (facts to keep). They are now:\n{}\n", *options.notes));
	}
	if (parts.empty()) return d;
	if (!unfinished.empty()) parts.push_back(std::format("{} is still at work: the rest of its answer comes with a later message.\n", unfinished));
	// too much for one message: the latest part
	size_t total = 0, first = parts.size();
	while (first > 0 && (first == parts.size() || total + parts[first - 1].size() <= options.total_max)) total += parts[--first].size();
	d.text = "<odin-context>\nThis session runs on several AI engines at once; Odin keeps them in step. "
			 "What happened in it since your last turn, not said by you nor sent to you:\n";
	if (first > 0)
		d.text += options.history_file.empty() ? std::string("\n[earlier parts left out: too long]\n")
											   : std::format("\n[earlier parts left out: the whole conversation is in {}]\n", options.history_file);
	for (size_t p = first; p < parts.size(); ++p) d.text += "\n" + parts[p];
	d.text += "</odin-context>\n\n";
	return d;
}

std::vector<Block> seed_blocks(const std::vector<Block>& blocks) {
	size_t end = blocks.size();
	// the message being sent now (and anything the send added after it) is not history
	while (end > 0 && blocks[end - 1].kind != Block::Kind::User) --end;
	if (end == 0) return {};
	--end;
	std::vector<Block> out;
	for (size_t i = 0; i < end; ++i)
		if (history_kept(blocks[i])) out.push_back(blocks[i]); // no notices, prompts, thinking
	const bool talked = std::any_of(out.begin(), out.end(), [](const Block& b) { return b.kind == Block::Kind::User; });
	return talked ? out : std::vector<Block>();
}

std::string seed_handoff(const std::vector<Block>& blocks, const HandoffInfo& info, const std::string& transcript_file, size_t inline_max) {
	const std::vector<Block> past = seed_blocks(blocks);
	if (past.empty()) return {};
	const std::string to = info.to_engine.empty() ? std::string("you") : info.to_engine;
	const bool same = info.from_engine.empty() || info.from_engine == info.to_engine;
	std::string text = info.joined && !same
		? std::format("You ({}) join a session that also runs on {}: one session, one conversation, several engines, kept by Odin. "
			"Below is the whole conversation so far (my requests, the answers, every step): read it, then answer my message after it "
			"as if you had been here all along; check with me before redoing work that is done.\n", to, info.from_engine)
		: same
		? std::format("This session continues in a new {} session (the previous one could not be resumed). "
			"Below is the whole conversation so far (my requests, the answers, every step): it is yours, read it, "
			"then answer my message after it as if you had been here all along; check with me before redoing work that is done.\n", to)
		: std::format("This session continues on {} (it ran on {} before). Below is the whole conversation so far "
			"(my requests, the answers, every step): it is yours now, read it, then answer my message after it as if "
			"you had been here all along; check with me before redoing work that is done.\n", to, info.from_engine);
	const std::string whole = handoff_transcript(past, info);
	if (whole.size() <= inline_max) return text + "\n<conversation>\n" + whole + "</conversation>\n";
	// too long for one prompt: the file has it all, a summary and its latest part go inline
	size_t at = whole.size() - inline_max / 2;
	while (at < whole.size() && (static_cast<unsigned char>(whole[at]) & 0xC0) == 0x80) ++at;
	if (const size_t para = whole.find("\n## ", at); para != std::string::npos) at = para + 1;
	if (!transcript_file.empty())
		text += std::format("\nThe whole conversation ({} KB) is in {}: read it when you need something that is not below.\n", whole.size() / 1024, transcript_file);
	text += "\n" + handoff_summary(past, info, 3000) + "\n";
	text += "\n<latest_part_of_the_conversation>\n" + whole.substr(at) + "</latest_part_of_the_conversation>\n";
	return text;
}

} // namespace ed::session
