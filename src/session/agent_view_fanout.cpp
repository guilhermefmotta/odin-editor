// Using several engines of a session (docs/plans/multi-engine-sessions.md, M3 / M4): the engines in the
// header (a chip each, "+" adds one), which of them the composer's messages go to (the primary, the chips
// picked, "@codex @claude ..." at the start of a message, Send to All Engines), the answers' cards and the
// answer the user picks. Every way to send to other engines ends in send_to_lanes (agent_view_lanes.cpp).
#include "session/agent_view.hpp"

#include "app/editor_app.hpp"
#include "core/raven.hpp"
#include "core/toast.hpp"
#include "core/ui_kit.hpp"
#include "engine/engine.hpp"
#include "session/fanout.hpp"
#include "session/lanes.hpp"
#include "session/mention_picker.hpp"
#include "session/sessions.hpp"
#include "session/usage_limit.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <format>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace ed::session {

namespace {

using State = AgentSession::State;

#ifdef __APPLE__
constexpr const char* kSendAllKeys = "\xE2\x87\xA7\xE2\x8C\x98\xE2\x86\xA9"; // ⇧⌘↩
constexpr Ruint kSendMod = R_MOD_SUPER;
#else
constexpr const char* kSendAllKeys = "Ctrl+Shift+Enter";
constexpr Ruint kSendMod = R_MOD_CTRL;
#endif

std::string short_name(const std::string& engine) { return engine::Registry::get().short_name(engine); }

std::string joined(const std::vector<std::string>& engines) { // "Codex, Claude and Antigravity"
	std::string out;
	for (size_t i = 0; i < engines.size(); ++i) out += (i == 0 ? "" : i + 1 == engines.size() ? " and " : ", ") + short_name(engines[i]);
	return out;
}

struct LaneLook {
	const char* glyph;
	const char* tone;
	std::string word;
};

LaneLook look_of(const AgentView::LaneInfo& l) {
	if (l.paused) return { "\xE2\x8F\xB8", "t-amber", "paused (usage limit)" };
	if (l.state == State::Waiting || l.pending > 0) return { "\xE2\x97\x86", "t-amber", "needs you" };
	if (l.stuck) return { "\xE2\x9A\xA0", "t-amber", "may be stuck" };
	if (l.state == State::Working || l.state == State::Starting) return { "\xE2\x97\x8F", "t-emerald", l.state == State::Working ? "working" : "starting" };
	return { "\xE2\x97\x8F", "dim", "idle" };
}

int64_t now_seconds() { return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count(); }

} // namespace

// ---------------------------------------------------------------------------
//  The engines in the header
// ---------------------------------------------------------------------------

void AgentView::update_lane_chips() {
	if (!valid() || lanes_gone_) return;
	const Rid box = find_widget(root_, "agent.lanes");
	if (box == R_INVALID_ID) return;
	const std::vector<LaneInfo> all = lanes();
	if (all.empty()) return;
	// one pop-up button for them all, as a macOS toolbar has: "Claude", "Claude + 1". What it holds is in its menu
	const std::string name = all.size() > 1 ? std::format("{} + {}", short_name(session_->engine_id()), all.size() - 1) : all.front().name;
	if (lane_button_ == R_INVALID_ID || !Rwidget_is_valid(lane_button_)) {
		static constexpr std::string_view kXml = R"(<Button Class="popup"><HBox Spacing="5"><Label Name="dot" FontSize="9" Slot.VAlign="Center">●</Label><Label Name="name" FontSize="12" Wrap="false" Slot.VAlign="Center"> </Label><Label FontSize="9" Class="dim" Slot.VAlign="Center">▾</Label></HBox></Button>)";
		lane_button_ = Rwidget_create_from_xml(kXml.data(), kXml.size());
		if (lane_button_ == R_INVALID_ID) return;
		Rwidget_add_child(box, lane_button_);
		Rbutton_set_clicked_callback(lane_button_, [](Rid, void* user_data) {
			auto* self = static_cast<AgentView*>(user_data);
			post_ui([self, alive = std::weak_ptr<bool>(self->alive_)] {
				if (const auto a = alive.lock(); a && *a) self->lane_menu({});
			});
		}, this);
	}
	set_text(Rwidget_find(lane_button_, "name"), name);
	std::string tip;
	const LaneInfo* first = &all.front(); // the one that says most: waits for you, else works
	auto weight = [](const LaneInfo& l) { return std::string_view(look_of(l).tone) == "t-amber" ? 2 : std::string_view(look_of(l).tone) == "t-emerald" ? 1 : 0; };
	for (const LaneInfo& l : all) {
		tip += std::format("{}{}{}{}: {}{}", tip.empty() ? "" : "\n", l.name, l.model.empty() ? "" : " \xC2\xB7 " + l.model, l.primary && all.size() > 1 ? " \xC2\xB7 primary" : "", look_of(l).word,
			l.queued ? std::format(", {} waiting", l.queued) : std::string());
		if (weight(l) > weight(*first)) first = &l;
	}
	// a dot only while one of several is at work or waits: with one engine the state beside it says it
	const LaneLook look = look_of(*first);
	const Rid dot = Rwidget_find(lane_button_, "dot");
	set_visible(dot, all.size() > 1 && weight(*first) > 0);
	set_text(dot, look.glyph);
	for (const char* tone : { "t-amber", "t-emerald", "dim" }) set_class(dot, tone, std::string_view(tone) == look.tone);
	std::string mode = session_->permission_mode();
	for (const auto& [value, label] : modes_of(session_->engine_id()))
		if (value == mode) mode = label;
	if (!mode.empty()) tip += "\nPermissions: " + mode;
	Rwidget_set_tooltip(lane_button_, (tip + "\nClick: engine, model, permissions").c_str());
}

void AgentView::lane_entries(Rid menu, const LaneInfo& l) {
	const size_t count = book_.size();
	const std::string engine = l.engine;
	AgentSession* s = lane_session(engine);
	if (!s) return;
	if (count > 1) {
		lane_item(menu, "Send My Messages to It", [this, engine] { toggle_target(engine); }, true, sends_to(engine) ? 1 : 0);
		lane_item(menu, l.primary ? "Primary: It Answers by Default" : "Make Primary", [this, engine] { continue_primary(engine); }, !l.primary, l.primary ? 1 : 0);
		Rmenu_add_separator(menu);
	}
	const auto list = models_of(*s);
	std::string model = l.model;
	for (const auto& [value, label] : list)
		if (value == s->model()) model = label;
	const Rid models = Rmenu_add_menu(menu, model.empty() ? "Model" : ("Model: " + model).c_str());
	if (list.empty()) lane_item(models, "It lists no models: its default one runs", {}, false);
	for (const auto& [value, label] : list)
		lane_item(models, label, [this, engine, value] {
			if (AgentSession* to = lane_session(engine)) to->set_model(value);
			sync_record();
			update_header();
		}, true, value == s->model() ? 1 : 0);
	const auto choices = modes_of(engine);
	std::string mode;
	for (const auto& [value, label] : choices)
		if (value == s->permission_mode()) mode = label;
	const Rid modes = Rmenu_add_menu(menu, mode.empty() ? "Permissions" : ("Permissions: " + mode).c_str());
	if (choices.empty()) lane_item(modes, "Its own permission modes apply", {}, false);
	for (const auto& [value, label] : choices)
		lane_item(modes, label, [this, engine, value] {
			if (AgentSession* to = lane_session(engine)) to->set_permission_mode(value);
			sync_record();
			update_header();
		}, true, value == s->permission_mode() ? 1 : 0);
	if (count < 2) return;
	Rmenu_add_separator(menu);
	const bool works = s->in_turn() || s->state() == State::Working || s->state() == State::Waiting;
	if (works) lane_item(menu, "Stop Its Turn", [this, engine] {
		if (AgentSession* to = lane_session(engine)) to->interrupt();
	});
	lane_item(menu, "Remove from Session", [this, engine, works] {
		if (works && !confirm(app_.window(), "Remove from Session", std::format("{} is at work. Stop it and take it out of this session? What it said stays.", engine_name(engine)))) return;
		std::string error;
		if (!remove_lane(engine, &error)) app_.status("{}", error);
	});
}

void AgentView::lane_item(Rid menu, const std::string& text, std::function<void()> action, bool enabled, int checked) {
	const Rid item = Rmenu_add_item(menu, text.c_str());
	lane_actions_.push_back(std::move(action));
	Rwidget_set_user_handle(item, reinterpret_cast<void*>(lane_actions_.size() - 1));
	Rwidget_set_enabled(item, enabled ? R_TRUE : R_FALSE);
	if (checked >= 0) {
		Rmenu_item_set_checkable(item, R_TRUE);
		Rmenu_item_set_checked(item, checked ? R_TRUE : R_FALSE);
	}
	Rmenu_item_set_clicked_callback(item, [](Rid it, void* user_data) {
		auto* self = static_cast<AgentView*>(user_data);
		const auto i = reinterpret_cast<uintptr_t>(Rwidget_get_user_handle(it));
		if (i >= self->lane_actions_.size() || !self->lane_actions_[i]) return;
		post_ui([action = self->lane_actions_[i], alive = std::weak_ptr<bool>(self->alive_)] {
			if (const auto a = alive.lock(); a && *a) action();
		});
	}, this);
}

void AgentView::fresh_lane_menu() {
	if (lane_menu_ != R_INVALID_ID && Rwidget_is_valid(lane_menu_)) Rwidget_destroy(lane_menu_);
	lane_menu_ = Rwidget_create(R_WIDGET_MENU);
	lane_actions_.clear();
}

void AgentView::add_entries(Rid menu) {
	size_t more = 0;
	for (const auto& e : engine::Registry::get().all()) {
		if (book_.find(e->id())) continue;
		++more;
		lane_item(menu, e->name() + (e->available() ? "" : "  (not installed)"), [this, id = e->id()] {
			std::string error;
			if (!add_lane(id, {}, {}, &error)) return app_.status("{}", error);
			app_.status("{} joined the session: @{} sends to it, {} to every engine.", engine_name(id), id, kSendAllKeys);
		}, e->available());
	}
	if (more == 0) lane_item(menu, "Every engine runs this session already", {}, false);
	Rmenu_add_separator(menu);
	lane_item(menu, "Engines\xE2\x80\xA6 (Settings \xE2\x80\xBA AI)", [this] { app_.commands().run("settings.ai"); });
}

// the button's menu: the engine's model and permission mode; with several, a sub-menu each. `engine`: that one's only
void AgentView::lane_menu(const std::string& engine) {
	fresh_lane_menu();
	const std::vector<LaneInfo> all = lanes();
	for (const LaneInfo& l : all) {
		if (!engine.empty() || all.size() == 1) {
			if (engine.empty() || l.engine == engine) lane_entries(lane_menu_, l);
			continue;
		}
		const LaneLook look = look_of(l);
		lane_entries(Rmenu_add_menu(lane_menu_, std::format("{}{} \xC2\xB7 {}", l.primary ? "\xE2\x98\x85 " : "", l.name, look.word).c_str()), l);
	}
	if (book_.size() > 1 && engine.empty()) lane_item(lane_menu_, "Send My Messages to Every Engine", [this] { target_all(); }, targets_.size() != book_.size());
	Rmenu_add_separator(lane_menu_);
	add_entries(Rmenu_add_menu(lane_menu_, "Add Engine"));
	open_lane_menu();
}

void AgentView::open_lane_menu() {
	float x = 0, y = 0, w = 0, h = 0;
	if (lane_button_ != R_INVALID_ID && Rwidget_is_valid(lane_button_)) Rwidget_get_rect(lane_button_, &x, &y, &w, &h);
	Rmenu_open(lane_menu_, app_.window(), x, y + h);
}

// the engines the session does not run on yet
void AgentView::choose_engine() {
	fresh_lane_menu();
	add_entries(lane_menu_);
	open_lane_menu();
}

void AgentView::continue_primary(const std::string& engine) {
	if (host_.continue_in) host_.continue_in(key_, engine); // (the lists and boards name it)
	else continue_on(engine);
}

// ---------------------------------------------------------------------------
//  Who the composer's messages go to
// ---------------------------------------------------------------------------

std::vector<std::string> AgentView::targets() const {
	std::vector<std::string> out;
	for (const LaneRecord& l : book_.all())
		if (std::find(targets_.begin(), targets_.end(), l.engine) != targets_.end()) out.push_back(l.engine);
	if (out.empty()) out.push_back(session_->engine_id());
	return out;
}

bool AgentView::sends_to(const std::string& engine) const {
	const std::vector<std::string> to = targets();
	return std::find(to.begin(), to.end(), engine) != to.end();
}

void AgentView::set_targets(std::vector<std::string> engines) {
	// the primary alone is no choice: it follows whoever is the primary
	if (engines.size() == 1 && engines.front() == session_->engine_id()) engines.clear();
	targets_ = std::move(engines);
	update_lane_chips();
	update_placeholder();
}

void AgentView::toggle_target(const std::string& engine) {
	std::vector<std::string> to = targets();
	if (std::erase(to, engine) == 0 && book_.find(engine)) to.push_back(engine);
	set_targets(std::move(to));
	app_.status("Your messages go to {}.", joined(targets()));
}

void AgentView::target_all() {
	std::vector<std::string> all;
	for (const LaneRecord& l : book_.all()) all.push_back(l.engine);
	set_targets(std::move(all));
}

void AgentView::update_placeholder() {
	if (composer_ == R_INVALID_ID) return;
	Rtext_editor_set_placeholder(composer_, std::format("Message {}\xE2\x80\xA6 (@ a file, or @bot to send straight to a bot{})", joined(targets()),
		book_.size() > 1 ? ", @engine to one engine" : "").c_str());
}

EngineMentions AgentView::mentioned(const std::string& text) const {
	std::vector<EngineRef> engines;
	for (const auto& e : engine::Registry::get().all()) engines.push_back({ e->id(), short_name(e->id()) });
	std::vector<std::string> all;
	for (const LaneRecord& l : book_.all()) all.push_back(l.engine);
	return engine_mentions(text, engines, direct_bots(), all);
}

// The composer's message to engines other than the primary alone: "@codex @claude ...", the chips picked,
// `everyone`. `text` loses the mentions. True: done with (sent, or the user was told why not and the composer
// keeps it); false: an ordinary message.
bool AgentView::send_fanout(std::string& text, bool everyone, const std::string& context, const std::vector<ImageAttachment>& images,
	const std::vector<FileAttachment>& files) {
	EngineMentions m = mentioned(text);
	if (!m.shadowed.empty()) {
		static std::set<std::string> told; // once is enough
		if (told.insert(m.shadowed).second)
			app_.toast().show(Toast::Kind::Info, std::format("@{} is one of your bots: the message goes to the bot, not to the engine of that name. Use the engine's chip in the header instead.", m.shadowed));
	}
	if (!m.bot.empty()) {
		app_.status("A message goes to engines or to bots, not to both: send @{}'s part on its own.", m.bot);
		return true;
	}
	if (m.engines.empty() && direct_message(text)) return false; // "@bot ...": straight to it
	if (m.engines.empty() && (text == "/compact" || text.starts_with("/compact "))) return false; // the session's own
	std::vector<std::string> to = !m.engines.empty() ? std::move(m.engines) : targets();
	if (everyone) {
		to.clear();
		for (const LaneRecord& l : book_.all()) to.push_back(l.engine);
	}
	text = std::move(m.text);
	std::string message = text;
	if (!context.empty()) message += (message.empty() ? "" : "\n\n") + context;
	if (message.empty() && images.empty() && files.empty()) {
		app_.status("Write the message for {} (\"@{} which one is faster?\")", joined(to), to.front());
		return true;
	}
	if (to.size() == 1 && to.front() == session_->engine_id()) return false;
	std::string error;
	for (const std::string& e : to) {
		if (book_.find(e)) continue;
		if (!engine::Registry::get().engine(e).available()) {
			app_.status("{} is not installed (Settings \xE2\x80\xBA AI \xE2\x80\xBA Engines).", engine_name(e));
			return true;
		}
		if (!add_lane(e, {}, {}, &error)) {
			app_.status("{}", error);
			return true;
		}
	}
	const size_t before = session_->conversation().size();
	const std::string id = fan_out(to, message, images, files, fan_folders_, &error);
	if (id.empty()) {
		app_.status("{}", error);
		if (session_->conversation().size() == before) return true; // not shown: the composer keeps it
	}
	attachments_.clear();
	attachment_refs_.clear();
	attached_files_.clear();
	show_attachments();
	Rtext_editor_set_text(composer_, "");
	composer_cleared();
	save_history();
	show(); // the title, for a session whose first message this is
	focus_composer();
	return true;
}

// ---------------------------------------------------------------------------
//  The answers
// ---------------------------------------------------------------------------

void AgentView::wire_fanout() {
	if (!chat_) return;
	chat_->engine_name = [](const std::string& engine) { return short_name(engine); };
	chat_->lane_now = [this](const std::string& fanout, const std::string& engine) {
		using Now = ChatView::LaneNow;
		Now now;
		const LaneRun* run = run_of(engine);
		if (!run) return now; // it left the session: what it said stays
		now.primary = !run->session;
		if (std::any_of(run->queue.begin(), run->queue.end(), [&](const Queued& q) { return q.fanout == fanout; })) {
			now.state = Now::State::Queued;
			return now;
		}
		const AgentSession& s = session_of_run(*run);
		if (s.conversation().fanout() != fanout) return now;
		const std::optional<LimitPause>& pause = now.primary ? pause_ : run->pause;
		if (pause) {
			now.state = Now::State::Paused;
			if (pause->resume_at > 0) now.note = "until " + clock_label(pause->resume_at, now_seconds());
		} else if (s.state() == State::Waiting || s.pending_approvals() > 0) now.state = Now::State::NeedsYou;
		else if (s.in_turn() || s.state() == State::Working) now.state = Now::State::Working;
		return now;
	};
	chat_->on_pick_answer = [this](const std::string& fanout, const std::string& engine) { pick_answer(fanout, engine); };
}

void AgentView::pick_answer(const std::string& fanout, const std::string& engine) {
	session_->conversation().add_pick(fanout, engine);
	after_change();
	save_history();
	sync_record();
	if (engine.empty()) app_.status("Every engine's answer is kept.");
	else app_.status("{}'s answer it is: every engine is told with its next message.", engine_name(engine));
}

// ---------------------------------------------------------------------------
//  Send ▾
// ---------------------------------------------------------------------------

void AgentView::fanout_entries(const std::function<void(const std::string&, std::function<void()>)>& add) {
	add(std::format("Send to All Engines  ({})", kSendAllKeys), [this] { send_all(); });
	// where they work: Odin's choice from the message, unless it is said here (agent_view_folders.cpp)
	const auto send_in = [this](LaneFolders folders) {
		fan_folders_ = folders;
		send_all();
		fan_folders_ = LaneFolders::Auto;
	};
	if (book_.size() > 1 && can_give_worktrees()) {
		add("Send to All, Each in Its Own Worktree", [send_in] { send_in(LaneFolders::Worktrees); });
		add("Send to All, in This Folder", [send_in] { send_in(LaneFolders::Same); });
	}
	for (const LaneRecord& l : book_.all()) {
		const std::string engine = l.engine;
		add("Send to " + short_name(engine) + (l.primary ? " (primary)" : ""), [this, engine] {
			const std::vector<std::string> keep = targets_;
			targets_ = { engine };
			send();
			targets_ = keep;
			update_lane_chips();
		});
	}
}

// ---------------------------------------------------------------------------
//  Tests (EDITOR_RUN lane:<what>)
// ---------------------------------------------------------------------------

bool AgentView::test_fanout(const std::string& what) {
	if (what == "cards") {
		std::fprintf(stderr, "lane:cards\n%s", chat_ ? chat_->dump_fanouts().c_str() : "");
	} else if (what.starts_with("card:")) { // card:<n>:toggle | use
		const size_t colon = what.find(':', 5);
		const bool ok = chat_ && colon != std::string::npos && chat_->click_fanout(static_cast<size_t>(std::atoi(what.c_str() + 5)), what.substr(colon + 1));
		std::fprintf(stderr, "lane:card %s ok=%d\n", what.c_str() + 5, ok ? 1 : 0);
	} else if (what.starts_with("type:") || what.starts_with("typeall:")) { // typed and sent: Enter, Mod+Shift+Enter
		const bool all = what.starts_with("typeall:");
		set_composer_text(what.substr(all ? 8 : 5));
		REvent event{};
		event.type = R_EVENT_KEY_DOWN;
		event.key = R_KEY_ENTER;
		event.modifiers = all ? kSendMod | R_MOD_SHIFT : 0;
		if (mentions_) mentions_->hide();
		on_composer_event(composer_, &event, this);
		const char* left = Rtext_editor_get_text(composer_);
		std::fprintf(stderr, "lane:typed left=\"%s\"\n", left ? left : "");
	} else if (what.starts_with("target:")) {
		toggle_target(what.substr(7));
		std::string to;
		for (const std::string& e : targets()) to += (to.empty() ? "" : "+") + e;
		std::fprintf(stderr, "lane:target %s\n", to.c_str());
	} else if (what == "menu" || what.starts_with("menu:")) {
		lane_menu(what == "menu" ? std::string() : what.substr(5));
	} else if (what == "addmenu") {
		choose_engine();
	} else if (what == "sendmenu") {
		busy_menu();
	} else {
		return false;
	}
	return true;
}

} // namespace ed::session
