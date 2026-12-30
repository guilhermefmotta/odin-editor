// The skills of one session (session_skills.hpp)
#include "team/session_skills.hpp"

#include "core/files.hpp"
#include "engine/skill_dirs.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <mutex>

namespace ed::engine {

namespace {

constexpr auto kKeepFor = std::chrono::hours(24 * 14); // a session's folder not used since: removed

bool has(const std::vector<fs::path>& list, const fs::path& p) {
	return std::any_of(list.begin(), list.end(), [&](const fs::path& o) { return files::generic(o) == files::generic(p); });
}

fs::path repo_root(fs::path dir) {
	std::error_code ec;
	for (; !dir.empty(); dir = dir.parent_path()) {
		if (fs::exists(dir / ".git", ec)) return dir;
		if (dir == dir.parent_path()) break;
	}
	return {};
}

void drop_old_dirs(const fs::path& base, const fs::path& mine) {
	std::error_code ec;
	std::vector<fs::path> old;
	for (fs::directory_iterator it(base, ec), end; !ec && it != end; it.increment(ec)) {
		std::error_code e;
		const auto used = fs::last_write_time(it->path() / "used", e);
		if (!e && it->path() != mine && fs::file_time_type::clock::now() - used > kKeepFor) old.push_back(it->path());
	}
	for (const fs::path& p : old) fs::remove_all(p, ec);
}

// A message asks before it goes: the copies are compared only when a source or the folder changed since the last
// time in this process. True: `folder` holds `stamps` already
class UpToDate {
public:
	bool is(const fs::path& folder, const std::string& stamps) {
		std::lock_guard lock(mutex_);
		const auto it = done_.find(files::generic(folder));
		return it != done_.end() && it->second == stamps + time_of(folder);
	}
	void set(const fs::path& folder, const std::string& stamps) {
		std::lock_guard lock(mutex_);
		done_[files::generic(folder)] = stamps + time_of(folder);
	}

private:
	static std::string time_of(const fs::path& folder) {
		std::error_code ec;
		const auto t = fs::last_write_time(folder, ec);
		return ec ? std::string("-") : std::to_string(static_cast<int64_t>(t.time_since_epoch().count()));
	}
	std::mutex mutex_;
	std::map<std::string, std::string> done_;
};
UpToDate g_done;

std::string joined(const std::vector<SkillSource>& of, const SkillStamps& stamps) {
	std::string out;
	for (const SkillSource& s : of)
		if (const auto it = stamps.find(s.name); it != stamps.end()) out += s.name + "=" + it->second + "\n";
	return out;
}

// the copies Claude Code is given: `wanted`, always as their source is (the folder is Odin's)
void write_claude_skills(const fs::path& dir, std::vector<SkillSource> wanted, bool starting) {
	const fs::path skills = dir / ".claude" / "skills";
	std::error_code ec;
	fs::create_directories(skills, ec);
	std::vector<std::string> names;
	for (SkillSource& s : wanted) {
		s.shared = true;
		names.push_back(s.name);
	}
	if (starting) {
		std::vector<fs::path> extra;
		for (fs::directory_iterator it(skills, ec), end; !ec && it != end; it.increment(ec))
			if (std::find(names.begin(), names.end(), it->path().filename().string()) == names.end()) extra.push_back(it->path());
		for (const fs::path& p : extra) fs::remove_all(p, ec);
	} else {
		prune_bot_skills(skills);
	}
	publish_bot_skills(names, wanted, skills, { names.begin(), names.end() });
	files::write(dir.parent_path() / "used", "The skills Odin gives the Claude Code sessions of one set of folders. Odin rewrites and removes this.\n");
	drop_old_dirs(dir.parent_path().parent_path(), dir.parent_path());
}

} // namespace

SetupContext session_context(SetupContext ctx, const fs::path& cwd, const std::vector<std::string>& add_dirs) {
	std::vector<fs::path> roots;
	const auto add = [&](const fs::path& p) {
		if (!p.empty() && !files::is_remote(p) && !has(roots, p)) roots.push_back(p);
	};
	add(cwd);
	if (!files::is_remote(cwd)) add(repo_root(cwd));
	for (const std::string& d : add_dirs) add(fs::path(d));
	ctx.roots = std::move(roots);
	return ctx;
}

fs::path claude_skills_dir(const SetupContext& ctx, const fs::path& config) {
	if (config.empty()) return {};
	uint64_t h = 1469598103934665603ull;
	for (const fs::path& root : ctx.roots)
		for (char c : files::generic(root) + "\n") h = (h ^ static_cast<unsigned char>(c)) * 1099511628211ull;
	// Claude Code names a skill that clashes with one of the user's after the folder given: "odin:<name>"
	return config / "claude-skills" / std::format("{:016x}", h) / "odin";
}

SkillStamps skill_stamps(const std::vector<SkillSource>& sources) {
	SkillStamps out;
	for (const SkillSource& s : sources) {
		if (out.contains(s.name)) continue;
		int64_t newest = 0;
		uint64_t size = 0;
		size_t count = 0;
		std::error_code ec;
		for (fs::recursive_directory_iterator it(s.dir, fs::directory_options::none, ec), end; !ec && it != end && count < 64; it.increment(ec)) {
			std::error_code e;
			if (!it->is_regular_file(e)) continue;
			++count;
			size += it->file_size(e);
			newest = std::max(newest, static_cast<int64_t>(fs::last_write_time(it->path(), e).time_since_epoch().count()));
		}
		out[s.name] = std::format("{}|{}|{}|{}", files::generic(s.dir), newest, size, count);
	}
	return out;
}

SessionSkills prepare_session_skills(const Setup& setup, const SkillReaders& readers, const SetupContext& ctx, const fs::path& config, bool starting,
	const fs::path& plugin_skills) {
	SessionSkills out;
	out.all = read_skill_sources(readers, ctx);
	out.stamps = skill_stamps(out.all);
	std::set<std::string> there = present_on(setup, ctx);
	if (setup.id() == "claude") {
		const fs::path dir = claude_skills_dir(ctx, config);
		if (dir.empty()) return out;
		std::vector<SkillSource> wanted;
		for (const SkillSource& s : out.all) {
			if (there.contains(s.name)) continue;
			if (!plugin_skills.empty() && s.origin == "Odin") {
				std::error_code ec;
				const fs::path in_plugin = plugin_skills / s.dir.filename();
				if (fs::is_directory(in_plugin, ec) && skill_folder_hash(in_plugin) == skill_folder_hash(s.dir)) continue;
			}
			wanted.push_back(s);
		}
		const std::string state = joined(wanted, out.stamps);
		const fs::path skills = dir / ".claude" / "skills";
		if (starting || !g_done.is(skills, state)) {
			write_claude_skills(dir, std::move(wanted), starting);
			g_done.set(skills, state);
		}
		out.dirs.push_back(dir);
		return out;
	}
	if (const fs::path folder = setup.skills_folder(ctx); !folder.empty()) {
		std::vector<SkillSource> ours;
		for (const SkillSource& s : out.all)
			if (s.shared) ours.push_back(s);
		const std::string state = joined(ours, out.stamps);
		SkillTargetEnv env;
		env.home = ctx.home;
		env.editor_skills = ctx.editor_skills;
		if (const char* c = std::getenv("CODEX_HOME"); c && *c) env.codex_home = c;
		if (!g_done.is(folder, state)) {
			publish_odin_skills(setup.id(), env);
			std::vector<std::string> shared;
			for (const SkillSource& s : ours) shared.push_back(s.name);
			prune_bot_skills(folder, out.all);
			publish_bot_skills(shared, out.all, folder, {}, there);
			there = present_on(setup, ctx);
			g_done.set(folder, state);
		}
	}
	for (const SkillSource& s : out.all)
		if (!there.contains(s.name)) out.to_tell.push_back(s);
	return out;
}

std::string skills_changed_text(const SkillStamps& before, const SessionSkills& now) {
	constexpr size_t kLines = 20;
	std::vector<std::string> lines;
	for (const SkillSource& s : now.all) {
		const auto was = before.find(s.name);
		const auto is = now.stamps.find(s.name);
		if (is == now.stamps.end() || (was != before.end() && was->second == is->second)) continue;
		std::string about = s.description.substr(0, 160);
		while (!about.empty() && about.size() < s.description.size() && (static_cast<unsigned char>(about.back()) & 0x80)) about.pop_back(); // no half character
		// the copy an engine was given when it has one: a file it may read
		fs::path file = s.dir / "SKILL.md";
		for (const fs::path& dir : now.dirs) {
			std::error_code ec;
			if (const fs::path copy = dir / ".claude" / "skills" / s.name / "SKILL.md"; fs::is_regular_file(copy, ec)) file = copy;
		}
		lines.push_back(std::format("- {} ({}){}{}: {}", s.name, was == before.end() ? "new" : "edited", about.empty() ? "" : ", ", about, files::generic(file)));
	}
	for (const auto& [name, stamp] : before)
		if (!now.stamps.contains(name)) lines.push_back(std::format("- {} (removed)", name));
	if (lines.empty()) return {};
	std::string out = "The skills changed since your last turn. When a task fits one of these, read its file and follow it as it is now, not as you may have read it before:\n";
	for (size_t i = 0; i < lines.size() && i < kLines; ++i) out += lines[i] + "\n";
	if (lines.size() > kLines) out += std::format("\xE2\x80\xA6" "and {} more.\n", lines.size() - kLines);
	return out;
}

} // namespace ed::engine
