// A session's Lean / Terse modes (modes/modes.hpp): what every engine it runs on is told, and the
// composer's Send ▾ submenus that set the session's own level (kept in its record: sessions.tsv "modes").
#include "session/agent_view.hpp"
#include "app/editor_app.hpp"
#include "condense/engines.hpp"
#include "session/sessions.hpp"
#include "team/team.hpp"

#include <algorithm>
#include <format>

namespace ed::session {

void AgentView::apply_modes() {
	const std::string text = modes::instructions(app_.sessions().modes_of(key_));
	for (AgentSession* s : all_sessions()) s->set_modes(text);
}

void AgentView::set_session_mode(modes::Mode mode, const std::string& level) {
	SessionRecord* r = host_.record(key_);
	if (!r) return;
	std::string& own = mode == modes::Mode::Lean ? r->lean : r->terse;
	if (own == level) return;
	own = level;
	if (host_.changed) host_.changed(key_);
	apply_modes();
	const modes::Level now = app_.sessions().modes_of(key_).of(mode);
	const std::vector<AgentSession*> engines = all_sessions();
	const bool started = std::any_of(engines.begin(), engines.end(), [](AgentSession* s) { return s->running() || !s->session_id().empty(); });
	app_.status("{} {} for this session{}{}", modes::mode_name(mode),
		now == modes::Level::Off ? std::string("is off") : "is " + std::string(modes::level_label(now)),
		level.empty() ? std::string(" (the default)") : std::string(),
		started ? std::string(": its engines are told with the next message.") : std::string("."));
}

void AgentView::mode_entries(Rid menu) {
	mode_actions_.clear();
	const SessionRecord* r = host_.record(key_);
	const modes::ModeSettings now = app_.sessions().modes_of(key_), inherited = app_.sessions().modes_of(key_, false);
	const team::Teammate* bot = r && !r->agent.empty() ? app_.team().find(r->agent) : nullptr;
	for (const modes::Mode m : { modes::Mode::Lean, modes::Mode::Terse }) {
		const std::string own = r ? (m == modes::Mode::Lean ? r->lean : r->terse) : std::string();
		const std::optional<modes::Level> chosen = modes::parse_level(own);
		const Rid sub = Rmenu_add_menu(menu, std::format("{}: {}", modes::mode_name(m), modes::level_label(now.of(m))).c_str());
		auto item = [&](const std::string& text, const std::string& level, bool checked) {
			const Rid it = Rmenu_add_item(sub, text.c_str());
			Rmenu_item_set_checkable(it, R_TRUE);
			Rmenu_item_set_checked(it, checked ? R_TRUE : R_FALSE);
			mode_actions_.push_back([this, m, level] { set_session_mode(m, level); });
			Rwidget_set_user_handle(it, reinterpret_cast<void*>(mode_actions_.size() - 1));
			Rmenu_item_set_clicked_callback(it, [](Rid i, void* u) {
				auto* self = static_cast<AgentView*>(u);
				const auto at = reinterpret_cast<uintptr_t>(Rwidget_get_user_handle(i));
				if (at >= self->mode_actions_.size()) return;
				auto action = self->mode_actions_[at];
				post_ui([action] { action(); });
			}, this);
		};
		// the default: what its bot says, else Settings › AI
		const std::string_view bot_level = bot ? (m == modes::Mode::Lean ? bot->lean : bot->terse) : std::string_view();
		const std::string from = modes::parse_level(bot_level) ? bot->name : std::string("Settings");
		item(std::format("Default ({}, from {})", modes::level_label(inherited.of(m)), from), {}, !chosen);
		Rmenu_add_separator(sub);
		for (const modes::Level l : { modes::Level::Off, modes::Level::Lite, modes::Level::Full, modes::Level::Ultra })
			item(std::string(modes::level_label(l)), std::string(modes::level_key(l)), chosen && *chosen == l);
	}
	// the output condenser for this session (condense/engines.hpp): off here only; Settings › AI's switch over it
	const bool global = app_.config().ai_condense;
	const bool on = global && !condense::session_off(key_);
	const Rid it = Rmenu_add_item(menu, global ? "Condense command output" : "Condense command output (off in Settings)");
	Rmenu_item_set_checkable(it, R_TRUE);
	Rmenu_item_set_checked(it, on ? R_TRUE : R_FALSE);
	if (!global) Rwidget_set_enabled(it, R_FALSE);
	mode_actions_.push_back([this, on] { set_session_condense(!on); });
	Rwidget_set_user_handle(it, reinterpret_cast<void*>(mode_actions_.size() - 1));
	Rmenu_item_set_clicked_callback(it, [](Rid i, void* u) {
		auto* self = static_cast<AgentView*>(u);
		const auto at = reinterpret_cast<uintptr_t>(Rwidget_get_user_handle(i));
		if (at >= self->mode_actions_.size()) return;
		auto action = self->mode_actions_[at];
		post_ui([action] { action(); });
	}, this);
}

void AgentView::set_session_condense(bool on) {
	// read by the engines' hooks at every shell command (ODIN_SESSION): from the next command, on every lane
	condense::set_session_off(key_, !on);
	app_.status(on ? "Command output is condensed for this session (the full output one path away)."
				   : "Command output reaches this session's engines as it is.");
}

} // namespace ed::session
