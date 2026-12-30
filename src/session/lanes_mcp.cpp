// session_lanes and session_fanout (session/lanes_tools.hpp): a bot looks at, and asks, the other engines of
// its own session. Its messages go the way the user's do (AgentView::send_to_lanes), shown as asked by it.
#include "session/agent_view.hpp"

#include "app/editor_app.hpp"
#include "engine/engine.hpp"
#include "session/fanout.hpp"
#include "session/lanes.hpp"
#include "session/lanes_tools.hpp"
#include "session/sessions.hpp"

#include <algorithm>
#include <format>
#include <string>
#include <vector>

namespace ed {

namespace {

Json said(const std::string& text, bool error = false) {
	return Json::object({ { "result", Json::object({ { "text", text }, { "is_error", error } }) } });
}

// at most `n` bytes, cut on a character
std::string head(const std::string& text, size_t n) {
	if (text.size() <= n) return text;
	while (n > 0 && (static_cast<unsigned char>(text[n]) & 0xC0) == 0x80) --n;
	return text.substr(0, n) + "\n[cut]";
}

const char* word_of(const session::AgentView::LaneInfo& l) {
	using State = session::AgentSession::State;
	if (l.paused) return "paused (usage limit)";
	if (l.state == State::Waiting || l.pending > 0) return "waits for the user";
	if (l.state == State::Working || l.state == State::Starting) return "working";
	return "idle";
}

} // namespace

bool Sessions::dispatch(const std::string& method, const Json& params, const std::function<void(Json)>& reply) {
	if (!session::lanes_tools::is_tool(method)) return false;
	const std::string key = resolve_session(params["session"].as_string(), std::filesystem::path(params["cwd"].as_string()));
	session::AgentView* view = key.empty() ? nullptr : view_of(key);
	if (!view || !view->valid()) {
		reply(said("Only a session open in Odin has engines to list or to ask.", true));
		return true;
	}
	// which of its engines asks: the key its process was started with (EditorBridge::dispatch), not who is the primary now
	const std::string lane = params["lane"].as_string();
	const session::AgentSession* me = view->session_by_writer(lane.empty() ? key : lane);
	if (!me) me = &view->session();
	const std::string caller = me->engine_id();
	const std::vector<session::Block>& blocks = view->session().conversation().blocks();
	const std::vector<session::AgentView::LaneInfo> lanes = view->lanes();

	if (method == "session_lanes") {
		std::string out;
		for (const auto& l : lanes)
			out += std::format("- {} ({}){}{}: {}{}\n", l.engine, l.name, l.engine == caller ? ", you" : "", l.primary ? ", primary" : "", word_of(l),
				l.model.empty() ? std::string() : ", model " + l.model);
		if (const auto all = session::fanouts_of(blocks); !all.empty()) {
			const session::Fanout& f = all.back();
			if (f.ask != session::Fanout::kNone) out += std::format("\nThe last message several engines got: \"{}\"\n", head(blocks[f.ask].text, 300));
			for (const auto& a : f.lanes) {
				if (a.engine == caller) continue;
				const std::string text = a.answer == session::Fanout::kNone ? std::string("(no answer yet)") : head(blocks[a.answer].text, 6000);
				out += std::format("\n{} answered{}:\n{}\n", a.engine, f.picked == a.engine && !f.picked.empty() ? " (the user chose this one)" : "", text);
			}
		}
		reply(said(out));
		return true;
	}

	session::FanoutAsk ask;
	ask.caller = caller;
	ask.answering = me->conversation().fanout();
	ask.text = params["text"].as_string();
	auto want = [&](const std::string& engine) {
		if (engine != caller && std::find(ask.targets.begin(), ask.targets.end(), engine) == ask.targets.end()) ask.targets.push_back(engine);
	};
	std::vector<std::string> names; // (a single name comes as a string from some engines)
	for (const Json& name : params["lanes"].items()) names.push_back(name.as_string());
	if (params["lanes"].is_string()) names.push_back(params["lanes"].as_string());
	for (const std::string& engine : names) {
		if (engine == "all" || engine == "*") for (const auto& l : lanes) want(l.engine);
		else if (std::any_of(lanes.begin(), lanes.end(), [&](const auto& l) { return l.engine == engine; })) want(engine);
		else ask.unknown.push_back(engine);
	}
	if (names.empty()) for (const auto& l : lanes) want(l.engine);
	// what it asked since the last message it got
	for (size_t i = blocks.size(); i-- > 0;) {
		const session::Block& b = blocks[i];
		if (b.kind != session::Block::Kind::User) continue;
		if (b.origin.kind == session::Block::Origin::Kind::Engine && b.origin.engine == caller) ++ask.asked;
		else if (b.to.empty() || std::find(b.to.begin(), b.to.end(), caller) != b.to.end()) break;
	}
	std::string error = session::fanout_refusal(ask);
	if (!error.empty()) {
		reply(said(error, true));
		return true;
	}
	if (view->fan_out(ask.targets, ask.text, {}, {}, session::LaneFolders::Auto, &error, caller).empty()) {
		reply(said("Not sent: " + error, true));
		return true;
	}
	std::string to;
	for (const std::string& t : ask.targets) to += (to.empty() ? "" : ", ") + t;
	reply(said(std::format("Sent to {}. The user sees their answers side by side; you are told them with your next message, or call session_lanes later.", to)));
	return true;
}

} // namespace ed
