#include "team/team.hpp"

#include "app/editor_app.hpp"
#include "core/assets.hpp"
#include "core/files.hpp"
#include "team/mascot_png.hpp"
#include "workspace/workspace.hpp"

#include <algorithm>
#include <chrono>
#include <ctime>
#include <format>

namespace ed {

namespace {

fs::path personal_dir() { return files::config_dir() / "teammates"; }

std::vector<fs::path> md_files(const fs::path& dir) {
	std::vector<fs::path> out;
	std::error_code error;
	if (!fs::is_directory(dir, error)) return out;
	for (const auto& e : fs::directory_iterator(dir, error)) {
		if (e.path().extension() == ".md" && !e.path().filename().string().ends_with(".memory.md")) out.push_back(e.path());
	}
	std::sort(out.begin(), out.end());
	return out;
}

} // namespace

Team::Team(EditorApp& app) : app_(app) {
	reload();
	// another workspace: its projects' teammates
	app_.workspace().on_changed([this](bool) { reload(); });
}

Team::~Team() {
	for (auto& [key, texture] : textures_) {
		if (texture != R_INVALID_ID && Ris_initialized() && Rtexture_is_valid(texture)) Rtexture_destroy(texture);
	}
}

void Team::reload() {
	std::vector<team::Teammate> list = team::builtin_team();
	// the user's own, and their changes to the built-in ones (same id)
	for (const fs::path& file : md_files(personal_dir())) {
		std::string text;
		if (!files::read(file, text)) continue;
		auto t = team::parse_markdown(text);
		if (!t) continue;
		t->file = file;
		const auto it = std::find_if(list.begin(), list.end(), [&](const team::Teammate& b) { return b.id == t->id; });
		if (it != list.end()) {
			t->scope = team::Scope::BuiltIn;
			t->orchestrator = it->orchestrator;
			if (t->orchestrator) t->enabled = true; // Maestro is always there
			*it = std::move(*t);
		} else {
			t->scope = team::Scope::Personal;
			list.push_back(std::move(*t));
		}
	}
	// the projects' (Claude Code reads them itself): listed, a face given
	for (const WorkspaceRoot& root : app_.workspace().roots().list()) {
		for (const fs::path& file : md_files(root.path / ".claude" / "agents")) {
			std::string text;
			if (!files::read(file, text)) continue;
			auto t = team::parse_markdown(text);
			if (!t) continue;
			if (std::any_of(list.begin(), list.end(), [&](const team::Teammate& o) { return o.id == t->id; })) continue;
			t->file = file;
			t->scope = team::Scope::Project;
			if (t->emoji.empty()) t->emoji = "\xE2\x9C\xA8";
			list.push_back(std::move(*t));
		}
	}
	members_ = std::move(list);
	changed();
}

void Team::changed() {
	agents_dirty_ = true;
	for (const auto& fn : listeners_) fn();
}

const team::Teammate* Team::find(std::string_view id_or_agent_type) const { return team::match_agent(members_, id_or_agent_type); }

const team::Teammate& Team::maestro() const {
	for (const auto& t : members_) {
		if (t.orchestrator) return t;
	}
	return members_.front();
}

const team::Teammate& Team::who(std::string_view subagent_type) const {
	if (const team::Teammate* t = find(subagent_type)) return *t;
	return maestro();
}

bool Team::save(const team::Teammate& in, std::string& error) {
	team::Teammate t = in;
	if (t.id.empty()) t.id = team::make_id(t.name);
	fs::path file;
	if (t.scope == team::Scope::Project) {
		const auto& roots = app_.workspace().roots().list();
		if (roots.empty()) {
			error = "no project is open: save it as personal";
			return false;
		}
		file = (t.file.empty() || t.file.parent_path().filename() != "agents") ? roots.front().path / ".claude" / "agents" / (t.id + ".md") : t.file;
	} else {
		file = personal_dir() / (t.id + ".md");
	}
	std::error_code ec;
	fs::create_directories(file.parent_path(), ec);
	if (!files::write(file, team::to_markdown(t))) {
		error = "cannot write " + files::generic(file);
		return false;
	}
	// renamed / moved: the old file goes
	if (!in.file.empty() && !files::same_path(in.file, file) && in.scope != team::Scope::BuiltIn) fs::remove(in.file, ec);
	reload();
	return true;
}

bool Team::remove(const std::string& id, std::string& error) {
	const team::Teammate* t = find(id);
	if (!t) return false;
	if (t->orchestrator && t->file.empty()) {
		error = "Maestro is always on the team (you can change it)";
		return false;
	}
	if (t->file.empty()) {
		error = "a built-in teammate: disable it instead";
		return false;
	}
	std::error_code ec;
	fs::remove(t->file, ec);
	if (ec) {
		error = ec.message();
		return false;
	}
	reload();
	return true;
}

fs::path Team::notes_file(const team::Teammate& t) const {
	if (t.scope == team::Scope::Project && !t.file.empty())
		return t.file.parent_path().parent_path() / "teammates" / (t.id + ".memory.md");
	return personal_dir() / (t.id + ".memory.md");
}

std::string Team::notes(const team::Teammate& t) const {
	std::string text;
	files::read(notes_file(t), text);
	// the last 6 KB: a long memory does not crowd the prompt
	if (text.size() > 6144) text = text.substr(text.size() - 6144);
	return text;
}

bool Team::remember(const std::string& id, const std::string& text) {
	const team::Teammate* t = find(id);
	if (!t || text.empty()) return false;
	const fs::path file = notes_file(*t);
	std::string notes;
	files::read(file, notes);
	const std::time_t now = std::time(nullptr);
	char day[16] = {};
	std::strftime(day, sizeof(day), "%Y-%m-%d", std::localtime(&now));
	notes += std::format("- {} {}\n", day, text);
	std::error_code ec;
	fs::create_directories(file.parent_path(), ec);
	const bool ok = files::write(file, notes);
	agents_dirty_ = true;
	return ok;
}

std::string Team::agents_file() {
	const fs::path file = personal_dir() / "agents.json";
	if (agents_dirty_ || agents_path_.empty()) {
		std::vector<std::pair<fs::path, std::string>> notes;
		for (const auto& t : members_) notes.emplace_back(notes_file(t), this->notes(t));
		std::error_code ec;
		fs::create_directories(file.parent_path(), ec);
		files::write(file, team::agents_json(members_, notes));
		agents_dirty_ = false;
		agents_path_ = files::generic(file);
	}
	return agents_path_;
}

Rid Team::texture(std::string_view mascot, std::string_view color) {
	const std::string key = std::format("{}|{}", mascot, color);
	if (const auto it = textures_.find(key); it != textures_.end() && Rtexture_is_valid(it->second)) return it->second;
	std::string svg;
	if (!assets::read(app_.ui_dir() / "icons" / "mascots" / (std::string(mascot) + ".svg"), svg)) return R_INVALID_ID;
	svg = team::recolor_svg(svg, mascot, color);
	const Rid t = Rtexture_create_from_svg(svg.data(), svg.size(), 1.0f);
	textures_[key] = t;
	return t;
}

fs::path Team::mascot_png(const team::Teammate& t) {
	const std::string color = t.color.starts_with("#") ? t.color.substr(1) : t.color;
	const fs::path file = files::config_dir() / "cache" / "mascots" / std::format("{}-{}.png", t.mascot, color);
	std::error_code ec;
	if (fs::exists(file, ec)) return file;
	std::string svg;
	if (!assets::read(app_.ui_dir() / "icons" / "mascots" / (t.mascot + ".svg"), svg)) return {};
	const std::string png = team::mascot_png(team::recolor_svg(svg, t.mascot, t.color), 128);
	if (png.empty()) return {};
	fs::create_directories(file.parent_path(), ec);
	return files::write(file, png) ? file : fs::path();
}

} // namespace ed
