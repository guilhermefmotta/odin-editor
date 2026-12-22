#include "session/stuck.hpp"

#include <format>

namespace ed::session {

std::string stuck_duration(double seconds) {
	const long long s = seconds < 0 ? 0 : static_cast<long long>(seconds);
	if (s < 60) return std::format("{} s", s);
	if (s < 3600) return std::format("{} min", s / 60);
	return std::format("{} h {:02} min", s / 3600, (s % 3600) / 60);
}

Stuck detect_stuck(const StuckFacts& f) {
	Stuck out;
	if (!f.turn) return out;
	out.silent = f.last_event > 0.0 ? f.now - f.last_event : 0.0;
	if (!f.process_running || !f.process_alive) {
		out.kind = StuckKind::ProcessGone;
		out.text = "The engine process has ended, but the session still says it is working.";
		return out;
	}
	if (f.pending_shown > 0) return out; // it waits for the user, who can see what
	if (f.asked && out.silent >= kHiddenRequestGrace) {
		out.kind = StuckKind::HiddenRequest;
		out.text = std::format("The engine asked for something that is not shown, and waits for it ({}).", stuck_duration(out.silent));
		return out;
	}
	if (f.last_event <= 0.0) return out;
	const double limit = f.tool_running || f.agent_running ? f.busy_seconds : f.silent_seconds;
	if (limit <= 0.0 || out.silent < limit) return out;
	out.kind = StuckKind::Silent;
	out.text = f.tool_running || f.agent_running
		? std::format("No activity for {} while a tool runs \xE2\x80\x94 it may be stuck.", stuck_duration(out.silent))
		: std::format("No activity for {} \xE2\x80\x94 the engine may be waiting.", stuck_duration(out.silent));
	return out;
}

} // namespace ed::session
