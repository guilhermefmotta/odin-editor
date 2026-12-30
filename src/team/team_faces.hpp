// The faces of the team, shared by its two drawings: the sidebar's TEAM & BOTS (team/team_panel) and the Team
// map (team/team_map). Each bot with what the activity model says it does now, and how its face is drawn.
#pragma once

#include "activity/activity_model.hpp"

#include <Raven.h>

#include <cstdint>
#include <string>
#include <vector>

namespace ed {

class EditorApp;
class Team;

namespace teamfaces {

struct Face {
	std::string id, name, role, engine, doing;
	std::string caller;  // the bot that called it ("" Maestro)
	Rid texture = R_INVALID_ID;
	uint32_t color = 0;
	bool enabled = true;
	activity::State state = activity::State::Idle;
	int runs = 0;        // how many of it are at work
	std::string last;    // one line: what it does now, else what it said last ("" it never ran)
	int64_t when = 0;    // epoch seconds of `last` (0 unknown)
	bool unread = false; // it finished and nobody looked yet
	float x = 0, y = 0, w = 0, h = 0; // its cell at the last paint
};

// Maestro first, then the bots that are on, then the ones that are off; `demo`: some at work (screenshots)
std::vector<Face> read(EditorApp& app, Team& team, bool demo = false);

struct Rgb {
	float r = 0, g = 0, b = 0;
};
Rgb theme(RColorRole role);
float theme_alpha(RColorRole role); // a color of the theme may be a veil (the row under the pointer): its alpha
Rgb mix(Rgb a, Rgb b, float t);
Rgb of(uint32_t rgb);
Rgb state_color(activity::State s, bool dark); // macOS' system colors
const char* state_words(activity::State s);    // "working"; "" idle
// when, as a list of conversations says it: "14:05" today, "Yesterday", "Tuesday", "12/03"; "" for 0
std::string when_text(int64_t when, int64_t now);
bool lit(activity::State s);                   // something goes on: lit, with a line from its caller
float text_width(Rid font, float size, const std::string& text);
std::string fit(Rid font, float size, std::string text, float width); // cut with "…"
void centred(RPainter* p, Rid font, float size, float cx, float y, float width, const std::string& text, Rgb c, float a);
// the disc with its face, its ring in its state's color, how many of it run
void draw(RPainter* p, const Face& n, float cx, float cy, float r, float scale, Rid bold, bool glow = true);

} // namespace teamfaces
} // namespace ed
