// The team of the editor: the built-in teammates (team/teammate.cpp), the user's own
// (<config>/teammates/<id>.md, also where a built-in one's changes are kept) and the
// project's (<root>/.claude/agents/<id>.md, shared through the repository). Hands them
// to Claude (an --agents file), draws their mascots in any color, keeps their notes.
#pragma once

#include "team/teammate.hpp"

#include <Raven.h>

#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace ed {

namespace fs = std::filesystem;

// a presence row for the sidebar (team/presence, already worded)
struct PresenceLine {
	std::string id, mascot, color, text;
	int state = 0; // team::Presence::State
};

class EditorApp;
class TeamWindow;

class Team {
public:
	explicit Team(EditorApp& app);
	~Team();

	// read again (built-in + personal + the open workspace's projects)
	void reload();
	const std::vector<team::Teammate>& members() const { return members_; }
	const team::Teammate* find(std::string_view id_or_agent_type) const;
	// whoever did it: the teammate of a subagent type, else Maestro (the face of the main session)
	const team::Teammate& who(std::string_view subagent_type) const;
	const team::Teammate& maestro() const;

	// kept as a Markdown agent file (personal: <config>/teammates; project: <root>/.claude/agents)
	bool save(const team::Teammate& t, std::string& error);
	// a built-in one goes back to how it comes; Maestro is never removed
	bool remove(const std::string& id, std::string& error);
	// the --agents file of the sessions the editor starts (written when the team changed)
	std::string agents_file();
	fs::path notes_file(const team::Teammate& t) const;
	std::string notes(const team::Teammate& t) const;
	// a line the teammate learned (the MCP tool `remember`)
	bool remember(const std::string& id, const std::string& text);

	// the mascot in a color, as a texture (cached per mascot and color)
	Rid texture(std::string_view mascot, std::string_view color);
	// a PNG of it for desktop notifications (<config>/cache/mascots/<mascot>-<color>.png)
	fs::path mascot_png(const team::Teammate& t);

	// the sidebar's TEAM: its mascots and, while a session works, who does what
	// (rows of team/presence from the session in front; spin: the animation step)
	void show_presence(const std::vector<struct PresenceLine>& lines, int spin);
	void refresh_strip();

	// told when the team changed (saved, removed, reloaded)
	void listen(std::function<void()> fn) { listeners_.push_back(std::move(fn)); }

private:
	void changed();
	EditorApp& app_;
	std::unique_ptr<TeamWindow> window_;
	std::vector<team::Teammate> members_;
	std::map<std::string, Rid> textures_; // "mascot|#color"
	std::vector<std::function<void()>> listeners_;
	bool agents_dirty_ = true;
	Rid strip_ = R_INVALID_ID, strip_lines_ = R_INVALID_ID;
	std::vector<std::pair<std::string, Rid>> strip_avatars_; // id, image
	std::string strip_signature_;
	static void on_strip_click(Rid, void* user_data);
	std::vector<std::string> strip_ids_;
	std::vector<std::pair<Rid, std::string>> strip_states_; // a row's state label, the teammate's role
	std::string agents_path_;
};

} // namespace ed
