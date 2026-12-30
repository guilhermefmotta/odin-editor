#include "team/team_faces.hpp"

#include "activity/activity_hub.hpp"
#include "app/editor_app.hpp"
#include "core/avatar_text.hpp"
#include "engine/engine.hpp"
#include "session/sessions.hpp"
#include "team/team.hpp"

#include <algorithm>
#include <cstdlib>
#include <ctime>
#include <format>
#include <map>

namespace ed::teamfaces {

Rgb theme(RColorRole role) {
	float r = 1, g = 1, b = 1, a = 1;
	Rtheme_get_color(role, &r, &g, &b, &a);
	return { r, g, b };
}

float theme_alpha(RColorRole role) {
	float r = 1, g = 1, b = 1, a = 1;
	Rtheme_get_color(role, &r, &g, &b, &a);
	return a;
}

Rgb mix(Rgb a, Rgb b, float t) { return { a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t }; }
Rgb of(uint32_t rgb) { return { ((rgb >> 16) & 0xFF) / 255.0f, ((rgb >> 8) & 0xFF) / 255.0f, (rgb & 0xFF) / 255.0f }; }

// macOS' system colors, light and dark
Rgb state_color(activity::State s, bool dark) {
	switch (s) {
	case activity::State::NeedsYou: return of(dark ? 0xFF9F0A : 0xFF9500);
	case activity::State::Error:
	case activity::State::Stuck: return of(dark ? 0xFF453A : 0xFF3B30);
	case activity::State::Working: return of(dark ? 0x30D158 : 0x34C759);
	case activity::State::DoneUnread: return of(dark ? 0x0A84FF : 0x007AFF);
	default: return of(dark ? 0x98989D : 0x8E8E93);
	}
}

const char* state_words(activity::State s) {
	switch (s) {
	case activity::State::NeedsYou: return "needs you";
	case activity::State::Error: return "failed";
	case activity::State::Stuck: return "stuck";
	case activity::State::Working: return "working";
	case activity::State::Queued: return "queued";
	case activity::State::DoneUnread: return "done";
	case activity::State::Idle: return "";
	}
	return "";
}

std::string when_text(int64_t when, int64_t now) {
	if (when <= 0) return {};
	const auto local = [](int64_t t) {
		const std::time_t v = static_cast<std::time_t>(t);
		std::tm tm{};
#ifdef _WIN32
		localtime_s(&tm, &v);
#else
		localtime_r(&v, &tm);
#endif
		return tm;
	};
	const std::tm then = local(when), today = local(now);
	std::tm midnight = today;
	midnight.tm_hour = midnight.tm_min = midnight.tm_sec = 0;
	midnight.tm_isdst = -1;
	const int64_t start = static_cast<int64_t>(std::mktime(&midnight));
	if (when >= start) return std::format("{:02}:{:02}", then.tm_hour, then.tm_min);
	if (when >= start - 86400) return "Yesterday";
	static constexpr const char* kDays[] = { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" };
	if (when >= start - 6 * 86400) return kDays[then.tm_wday];
	return then.tm_year == today.tm_year ? std::format("{:02}/{:02}", then.tm_mday, then.tm_mon + 1) : std::format("{:02}/{:02}/{}", then.tm_mday, then.tm_mon + 1, then.tm_year + 1900);
}

namespace {
std::string one_line(std::string s) {
	std::replace_if(s.begin(), s.end(), [](char c) { return c == '\n' || c == '\r' || c == '\t'; }, ' ');
	const size_t first = s.find_first_not_of(' ');
	s = first == std::string::npos ? std::string() : s.substr(first);
	if (s.size() > 300) { // the row shows far less: not measured letter by letter
		size_t at = 300;
		while (at > 0 && (static_cast<unsigned char>(s[at]) & 0xC0) == 0x80) --at;
		s.resize(at);
	}
	return s;
}
} // namespace

// has something going on: lit, with a line from its caller
bool lit(activity::State s) { return s < activity::State::DoneUnread; }

float text_width(Rid font, float size, const std::string& text) {
	float w = 0, h = 0;
	Rfont_measure_text(font, size, text.c_str(), &w, &h);
	return w;
}

std::string fit(Rid font, float size, std::string text, float width) {
	if (text_width(font, size, text) <= width) return text;
	while (!text.empty()) {
		while (!text.empty() && (static_cast<unsigned char>(text.back()) & 0xC0) == 0x80) text.pop_back();
		if (!text.empty()) text.pop_back();
		if (text_width(font, size, text + "\xE2\x80\xA6") <= width) return text + "\xE2\x80\xA6";
	}
	return text;
}

void centred(RPainter* p, Rid font, float size, float cx, float y, float width, const std::string& text, Rgb c, float a) {
	const std::string s = fit(font, size, text, width);
	if (!s.empty()) Rdraw_text(p, font, size, cx - text_width(font, size, s) * 0.5f, y, s.c_str(), c.r, c.g, c.b, a);
}

std::vector<Face> read(EditorApp& app, Team& team, bool demo) {
	std::vector<Face> nodes;
	auto add = [&](const team::Teammate& t) {
		Face n;
		n.id = t.id;
		n.name = t.name.empty() ? t.id : t.name;
		n.role = t.role;
		n.engine = t.engine.empty() ? std::string("Session's engine") : engine::Registry::get().short_name(t.engine);
		n.texture = team.texture(t.mascot, t.color);
		n.color = t.color.size() == 7 && t.color[0] == '#' ? static_cast<uint32_t>(std::strtoul(t.color.c_str() + 1, nullptr, 16)) : avatar::color(n.name);
		n.enabled = t.enabled;
		nodes.push_back(std::move(n));
	};
	const std::string maestro = team.maestro().id;
	add(team.maestro());
	// the ones that work for it, then the ones turned off
	for (const bool enabled : { true, false })
		for (const team::Teammate& t : team.members())
			if (!t.orchestrator && t.id != maestro && t.enabled == enabled) add(t);

	std::map<std::string, size_t> by_id;
	for (size_t i = 0; i < nodes.size(); ++i) by_id.emplace(nodes[i].id, i);
	const activity::Model& model = app.activity().model();
	for (const activity::Item* item : model.sorted()) { // the most pressing first: it is the one shown
		// a session of no bot is Maestro's own
		const auto it = by_id.find(item->bot_id.empty() && item->kind == activity::Kind::Session ? maestro : item->bot_id);
		if (it == by_id.end()) continue;
		Face& n = nodes[it->second];
		if (item->state == activity::State::DoneUnread) n.unread = true;
		// what it does now goes before anything it said; then the newest
		const int64_t at = lit(item->state) ? item->since : std::max(item->finished_at, item->finished_at > 0 ? int64_t{ 0 } : item->since);
		if (const std::string& text = item->snippet.empty() ? item->title : item->snippet; !text.empty() && !lit(n.state) && (lit(item->state) || at > n.when)) {
			n.last = one_line(text);
			n.when = at;
		}
		if (item->state < n.state) {
			n.state = item->state;
			n.doing = item->title;
			if (lit(item->state) && !item->engine.empty()) n.engine = engine::Registry::get().short_name(item->engine); // what really runs it
			const activity::Item* caller = item->caller.empty() ? nullptr : model.of_session(item->caller);
			n.caller = caller && caller->bot_id != n.id && by_id.count(caller->bot_id) ? caller->bot_id : std::string();
		}
		if (lit(item->state)) ++n.runs;
	}
	// not open any more: its last session
	for (const session::SessionRecord& r : app.sessions().records()) {
		const auto it = by_id.find(r.agent);
		if (r.agent.empty() || it == by_id.end()) continue;
		Face& n = nodes[it->second];
		if (lit(n.state) || r.updated <= n.when || (n.when > 0 && !n.last.empty())) continue;
		n.last = one_line(r.title);
		n.when = r.updated;
	}
	if (demo) {
		static constexpr const char* kSaid[] = { "Bash: go test ./internal/limit", "Reading src/api/limit.go", "May I run the migration on staging?", "Waits for a free slot", "The build failed: 2 errors",
			"All 42 tests pass, two of them new", "Release notes ready to review" };
		const int64_t now = std::time(nullptr);
		nodes[0].last = "Split the work in three, waiting for the tests";
		nodes[0].when = now;
		for (size_t i = 0; i < std::size(kSaid) && i + 1 < nodes.size(); ++i) {
			nodes[i + 1].last = kSaid[i];
			nodes[i + 1].when = now - (i < 5 ? 0 : i == 5 ? 3600 : 3 * 86400);
			nodes[i + 1].unread = i == 5;
		}
		const activity::State states[] = { activity::State::Working, activity::State::Working, activity::State::NeedsYou, activity::State::Queued, activity::State::Error };
		nodes[0].state = activity::State::Working;
		nodes[0].runs = 1;
		for (size_t i = 0; i < std::size(states) && i + 1 < nodes.size(); ++i) {
			Face& n = nodes[i + 1];
			n.state = states[i];
			n.runs = i == 0 ? 2 : 1;
			n.doing = "Add rate limiting to the API";
			if (i == 1) n.caller = nodes[1].id; // called by another bot
		}
	}
	return nodes;
}

void draw(RPainter* p, const Face& n, float cx, float cy, float r, float scale, Rid bold, bool glow) {
	const bool dark = Rtheme_is_dark() != 0, on = lit(n.state);
	const Rgb ink = theme(R_COLOR_TEXT), panel = theme(R_COLOR_PANEL), own = of(n.color), st = state_color(n.state, dark);
	const float alpha = n.enabled ? 1.0f : 0.42f;
	// the glow of one at work, its disc in its own color, its ring, its face
	if (on && glow) {
		Rdraw_circle(p, cx, cy, r + 8.0f * scale, st.r, st.g, st.b, dark ? 0.16f : 0.14f);
		Rdraw_circle(p, cx, cy, r + 4.0f * scale, st.r, st.g, st.b, dark ? 0.22f : 0.20f);
	}
	const Rgb rim = on ? st : mix(panel, own, 0.65f);
	const Rgb disc = mix(panel, own, dark ? 0.20f : 0.14f);
	Rdraw_circle(p, cx, cy, r, rim.r, rim.g, rim.b, alpha);
	Rdraw_circle(p, cx, cy, r - (on ? 2.5f : 1.5f) * scale, disc.r, disc.g, disc.b, 1.0f);
	const float face = r * 1.42f;
	if (n.texture != R_INVALID_ID) Rdraw_image(p, n.texture, cx - face * 0.5f, cy - face * 0.5f, face, face, 1, 1, 1, alpha);
	else centred(p, bold, r * 0.7f, cx, cy - r * 0.48f, r * 2.0f, avatar::initials(n.name), ink, alpha);
	if (n.runs > 1) { // several of it at once
		const float bx = cx + r * 0.78f, by = cy - r * 0.72f, br = 9.0f * scale;
		Rdraw_circle(p, bx, by, br, st.r, st.g, st.b, 1.0f);
		centred(p, bold, 10.5f * scale, bx, by - 7.0f * scale, br * 2.0f, std::to_string(n.runs), { 1, 1, 1 }, 1.0f);
	}
}

} // namespace ed::teamfaces
