// The skills a bot uses, published to its engine (bot_skills.hpp)
#include "engine/bot_skills.hpp"

#include "engine/skill_dirs.hpp"

#include <algorithm>
#include <cstdint>
#include <format>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>

namespace ed::engine {

namespace {

constexpr uintmax_t kMaxFile = 512u * 1024u;
constexpr size_t kMaxFiles = 64;
std::mutex g_publish;

bool read_text(const fs::path& file, std::string& out) {
	std::ifstream in(file, std::ios::binary);
	if (!in) return false;
	std::ostringstream ss;
	ss << in.rdbuf();
	out = ss.str();
	return true;
}

bool write_text(const fs::path& file, const std::string& text) {
	std::error_code ec;
	fs::create_directories(file.parent_path(), ec);
	std::ofstream out(file, std::ios::binary | std::ios::trunc);
	if (!out) return false;
	out << text;
	return static_cast<bool>(out);
}

// the folder's regular files (no links), relative path -> text; the stamps left out
std::map<std::string, std::string> files_of(const fs::path& dir) {
	std::map<std::string, std::string> out;
	std::error_code ec;
	for (fs::recursive_directory_iterator it(dir, fs::directory_options::none, ec), end; !ec && it != end; it.increment(ec)) {
		std::error_code e;
		if (it->is_symlink(e)) {
			if (it->is_directory(e)) it.disable_recursion_pending();
			continue;
		}
		if (!it->is_regular_file(e)) continue;
		const std::string rel = fs::relative(it->path(), dir, e).generic_string();
		if (e || rel.empty() || rel == kBotSkillMark || rel == kOdinSkillMark) continue;
		if (it->file_size(e) > kMaxFile || out.size() >= kMaxFiles) continue;
		std::string text;
		if (read_text(it->path(), text)) out[rel] = std::move(text);
	}
	return out;
}

std::string hash_of(const std::map<std::string, std::string>& files) {
	uint64_t h = 1469598103934665603ull;
	for (const auto& [rel, text] : files) {
		for (char c : rel + "\n") h = (h ^ static_cast<unsigned char>(c)) * 1099511628211ull;
		for (char c : text) h = (h ^ static_cast<unsigned char>(c)) * 1099511628211ull;
		h = (h ^ 0xffu) * 1099511628211ull;
	}
	return std::format("{:016x}", h);
}

struct Stamp {
	bool present = false;
	std::string source, source_hash, copy_hash;
};

Stamp read_stamp(const fs::path& dir) {
	Stamp s;
	std::string text;
	if (!read_text(dir / kBotSkillMark, text)) return s;
	s.present = true;
	std::istringstream in(text);
	std::string line;
	while (std::getline(in, line)) {
		if (!line.empty() && line.back() == '\r') line.pop_back();
		if (line.starts_with("source: ")) s.source = line.substr(8);
		else if (line.starts_with("source-hash: ")) s.source_hash = line.substr(13);
		else if (line.starts_with("copy-hash: ")) s.copy_hash = line.substr(11);
	}
	return s;
}

bool is_dir(const fs::path& p) {
	std::error_code ec;
	return fs::is_directory(p, ec);
}

bool has_file(const fs::path& p) {
	std::error_code ec;
	return fs::is_regular_file(p, ec);
}

const SkillSource* source_of(const std::vector<SkillSource>& sources, const std::string& name, const fs::path& dir) {
	for (const SkillSource& s : sources) {
		if (s.name != name || !has_file(s.dir / "SKILL.md")) continue;
		std::error_code ec;
		if (!dir.empty() && fs::equivalent(s.dir, dir / name, ec)) continue; // the target itself is no source
		return &s;
	}
	return nullptr;
}

// the files a copy of `src` holds in the engine's format
std::map<std::string, std::string> translated(const SkillSource& src) {
	std::map<std::string, std::string> files = files_of(src.dir);
	if (auto it = files.find("SKILL.md"); it != files.end()) it->second = engine_skill_md(src.name, it->second);
	return files;
}

BotSkill status_of(const std::string& name, const std::vector<SkillSource>& sources, const fs::path& dir, const std::set<std::string>& present) {
	BotSkill b;
	b.name = name;
	b.target = dir.empty() ? fs::path() : dir / name;
	const SkillSource* src = source_of(sources, name, dir);
	if (src) b.source = src->dir;
	if (dir.empty()) {
		b.state = src ? SkillState::Carried : SkillState::Unknown;
		return b;
	}
	if (!is_dir(b.target)) {
		b.state = present.contains(name) ? SkillState::Available : !src ? SkillState::Unknown : src->shared ? SkillState::Missing : SkillState::Carried;
		return b;
	}
	const Stamp stamp = read_stamp(b.target);
	if (!stamp.present) { // the user's own skill, or Odin's own published with its integration
		b.state = SkillState::Available;
		return b;
	}
	if (hash_of(files_of(b.target)) != stamp.copy_hash) {
		b.state = SkillState::Edited;
		return b;
	}
	b.state = src && src->shared && hash_of(files_of(src->dir)) != stamp.source_hash ? SkillState::Outdated : SkillState::Available;
	return b;
}

} // namespace

const char* state_key(SkillState s) {
	switch (s) {
	case SkillState::Available: return "available";
	case SkillState::Outdated: return "outdated";
	case SkillState::Edited: return "edited";
	case SkillState::Missing: return "missing";
	case SkillState::Carried: return "carried";
	case SkillState::Unknown: return "unknown";
	}
	return "unknown";
}

size_t BotSkillsStatus::available() const {
	return static_cast<size_t>(std::count_if(skills.begin(), skills.end(), [](const BotSkill& b) { return b.state == SkillState::Available || b.state == SkillState::Outdated || b.state == SkillState::Edited || b.state == SkillState::Carried; }));
}

size_t BotSkillsStatus::publishable() const {
	return static_cast<size_t>(std::count_if(skills.begin(), skills.end(), [](const BotSkill& b) { return b.state == SkillState::Missing || b.state == SkillState::Outdated; }));
}

size_t BotSkillsStatus::edited() const {
	return static_cast<size_t>(std::count_if(skills.begin(), skills.end(), [](const BotSkill& b) { return b.state == SkillState::Edited; }));
}

BotSkillsStatus bot_skills_status(const std::vector<std::string>& wanted, const std::vector<SkillSource>& sources, const fs::path& dir,
	const std::set<std::string>& present) {
	BotSkillsStatus s;
	s.dir = dir;
	for (const std::string& name : wanted) s.skills.push_back(status_of(name, sources, dir, present));
	return s;
}

BotSkillsPublish publish_bot_skills(const std::vector<std::string>& wanted, const std::vector<SkillSource>& sources, const fs::path& dir,
	const std::set<std::string>& overwrite, const std::set<std::string>& present) {
	BotSkillsPublish r;
	r.dir = dir;
	if (dir.empty()) {
		r.error = "this engine keeps no skills folder";
		return r;
	}
	std::lock_guard lock(g_publish);
	for (const std::string& name : wanted) {
		const BotSkill b = status_of(name, sources, dir, present);
		const Stamp stamp = read_stamp(b.target);
		switch (b.state) {
		case SkillState::Unknown: r.unknown.push_back(name); continue;
		case SkillState::Carried: r.carried.push_back(name); continue;
		case SkillState::Available:
			if (stamp.present || present.contains(name)) r.kept.push_back(name);
			else r.foreign.push_back(name);
			continue;
		case SkillState::Edited:
			if (!overwrite.contains(name)) {
				r.edited.push_back(name);
				continue;
			}
			break;
		case SkillState::Missing:
		case SkillState::Outdated: break;
		}
		const SkillSource* src = source_of(sources, name, dir);
		if (!src || !src->shared) {
			(src ? r.carried : r.unknown).push_back(name);
			continue;
		}
		const auto files = translated(*src);
		std::error_code ec;
		fs::remove_all(b.target, ec);
		bool ok = true;
		for (const auto& [rel, text] : files) {
			ok = write_text(b.target / fs::path(rel), text) && ok;
			// a script stays runnable
			const fs::perms perms = fs::status(src->dir / fs::path(rel), ec).permissions();
			if (!ec && (perms & fs::perms::owner_exec) != fs::perms::none)
				fs::permissions(b.target / fs::path(rel), fs::perms::owner_exec, fs::perm_options::add, ec);
		}
		const std::string stamp_text = std::format(
			"Published by Odin so your bots have it on this engine too: Odin rewrites this folder when its source changes, never after you edit it "
			"(it asks first).\nsource: {}\nsource-hash: {}\ncopy-hash: {}\n",
			src->dir.generic_string(), hash_of(files_of(src->dir)), hash_of(files));
		ok = write_text(b.target / kBotSkillMark, stamp_text) && ok;
		if (!ok) {
			r.error = "cannot write " + b.target.generic_string();
			return r;
		}
		r.written.push_back(name);
	}
	r.ok = true;
	return r;
}

std::string engine_skill_md(const std::string& name, const std::string& text) {
	std::string body = text;
	std::string front;
	if (body.starts_with("---")) {
		const size_t end = body.find("\n---", 3);
		if (end != std::string::npos) {
			front = body.substr(body.find('\n') + 1, end - body.find('\n'));
			size_t after = body.find('\n', end + 4);
			body = after == std::string::npos ? std::string() : body.substr(after + 1);
		}
	}
	auto has_key = [&](const char* key) {
		std::istringstream in(front);
		std::string line;
		while (std::getline(in, line))
			if (line.starts_with(std::string(key) + ":")) return true;
		return false;
	};
	if (has_key("name") && has_key("description")) return text;
	std::string out = "---\n";
	if (!has_key("name")) out += "name: " + name + "\n";
	if (!has_key("description")) {
		// the body's first paragraph (not a heading), on one line
		std::string desc;
		std::istringstream in(body);
		std::string line;
		while (std::getline(in, line)) {
			if (!line.empty() && line.back() == '\r') line.pop_back();
			if (line.empty()) {
				if (!desc.empty()) break;
				continue;
			}
			if (line.starts_with("#")) {
				if (!desc.empty()) break;
				continue;
			}
			desc += (desc.empty() ? "" : " ") + line;
		}
		if (desc.empty()) desc = "The " + name + " skill";
		if (desc.size() > 300) desc = desc.substr(0, 297) + "...";
		std::string quoted = "\"";
		for (char c : desc) {
			if (c == '"' || c == '\\') quoted += '\\';
			quoted += c;
		}
		out += "description: " + quoted + "\"\n";
	}
	out += front;
	if (!front.empty() && front.back() != '\n') out += "\n";
	out += "---\n" + body;
	return out;
}

bool is_published_copy(const fs::path& dir) { return has_file(dir / kBotSkillMark) || has_file(dir / kOdinSkillMark); }

std::vector<std::string> prune_bot_skills(const fs::path& dir, const std::vector<SkillSource>& sources) {
	std::vector<std::string> gone;
	if (dir.empty()) return gone;
	std::lock_guard lock(g_publish);
	std::error_code ec;
	for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
		const Stamp stamp = read_stamp(it->path());
		if (!stamp.present || stamp.source.empty()) continue;
		const bool not_shared = std::any_of(sources.begin(), sources.end(), [&](const SkillSource& s) { return !s.shared && s.dir.generic_string() == stamp.source; });
		if (!not_shared && has_file(fs::path(stamp.source) / "SKILL.md")) continue;
		if (hash_of(files_of(it->path())) != stamp.copy_hash) continue; // the user's changes stay
		gone.push_back(it->path().filename().string());
	}
	for (const std::string& name : gone) fs::remove_all(dir / name, ec);
	std::sort(gone.begin(), gone.end());
	return gone;
}

std::string skill_folder_hash(const fs::path& dir) { return hash_of(files_of(dir)); }

} // namespace ed::engine
