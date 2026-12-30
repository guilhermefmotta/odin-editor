#include "activity/activity_modal.hpp"

#include "activity/activity_hub.hpp"
#include "app/editor_app.hpp"
#include "board/board.hpp"
#include "core/files.hpp"
#include "core/modal_panel.hpp"
#include "core/rich_list.hpp"
#include "engine/engine.hpp"
#include "inbox/inbox.hpp"
#include "session/agent_protocol.hpp"
#include "session/agent_session.hpp"
#include "session/agent_view.hpp"
#include "session/sessions.hpp"
#include "team/team.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <format>

namespace ed {

using activity::Item;
using activity::Kind;
using activity::Need;
using activity::State;

namespace {

int64_t now_seconds() {
	return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

RichList::Seg seg(std::string text, RichList::Tone tone = RichList::Tone::Text) {
	RichList::Seg s;
	s.text = std::move(text);
	s.tone = tone;
	return s;
}

RichList::Seg button(const std::string& label, const std::string& action, RichList::Tone tone, const std::string& tip) {
	RichList::Seg b = seg(label, tone);
	b.action = action;
	b.right = true;
	b.chip = true;
	b.size = -1.0f;
	b.tip = tip;
	return b;
}

bool hex_rgb(std::string_view hex, uint32_t& out) {
	if (!hex.empty() && hex.front() == '#') hex.remove_prefix(1);
	if (hex.size() != 6) return false;
	uint32_t v = 0;
	for (char c : hex) {
		v <<= 4;
		if (c >= '0' && c <= '9') v |= static_cast<uint32_t>(c - '0');
		else if (c >= 'a' && c <= 'f') v |= static_cast<uint32_t>(c - 'a' + 10);
		else if (c >= 'A' && c <= 'F') v |= static_cast<uint32_t>(c - 'A' + 10);
		else return false;
	}
	out = v;
	return true;
}

const char* glyph(State s) {
	switch (s) {
	case State::NeedsYou: return "\xE2\x97\x86"; // ◆
	case State::Error: return "\xE2\x9C\x95";    // ✕
	case State::Stuck: return "!";
	case State::Working: return "\xE2\x97\x8F";  // ●
	case State::Queued: return "\xE2\x98\xB0";   // ☰
	case State::DoneUnread: return "\xE2\x9C\x93"; // ✓
	case State::Idle: return "\xE2\x97\x8B";     // ○
	}
	return "";
}

RichList::Tone tone_of(State s) {
	switch (s) {
	case State::NeedsYou: return RichList::Tone::Warning;
	case State::Error:
	case State::Stuck: return RichList::Tone::Danger;
	case State::Working: return RichList::Tone::Success;
	case State::Queued: return RichList::Tone::Dim;
	case State::DoneUnread: return RichList::Tone::Info;
	case State::Idle: return RichList::Tone::Faint;
	}
	return RichList::Tone::Text;
}

std::string lower(std::string s) {
	for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	return s;
}

// every word of the query in the bot's name, its workspace, its title or what it does
bool matches(const Item& i, const std::string& query) {
	if (query.empty()) return true;
	const std::string hay = lower(i.bot_name + " " + i.bot_id + " " + i.workspace_name + " " + i.title + " " + i.snippet + " " + i.folder + " " + i.engine + " " + i.model);
	size_t at = 0;
	const std::string q = lower(query);
	while (at < q.size()) {
		while (at < q.size() && q[at] == ' ') ++at;
		const size_t end = std::min(q.find(' ', at), q.size());
		if (end > at && hay.find(q.substr(at, end - at)) == std::string::npos) return false;
		at = end;
	}
	return true;
}

std::string kind_note(const Item& i, Sessions& sessions) {
	const std::string from = i.caller.empty() ? std::string() : sessions.session_title(i.caller);
	switch (i.kind) {
	case Kind::Session: return {};
	case Kind::Delegation: return from.empty() ? std::string("delegated") : "delegated by " + from;
	case Kind::DirectRun: return from.empty() ? std::string("direct @bot") : "direct, from " + from;
	case Kind::FlowStep: return from.empty() ? std::string("flow step") : "flow step of " + from;
	case Kind::Routine: return "routine";
	case Kind::QueuedTask: return from.empty() ? std::string("queued") : "queued by " + from;
	case Kind::Fork: return from.empty() ? std::string("parallel run") : "parallel run of " + from;
	case Kind::Conflict: return "two writers";
	}
	return {};
}

std::string input_text(Rid input) {
	const char* raw = input != R_INVALID_ID ? Rtext_input_get_text(input) : nullptr;
	return raw ? std::string(raw) : std::string();
}

} // namespace

ActivityModal::ActivityModal(EditorApp& app, ActivityHub& hub) : app_(app), hub_(hub) {}
ActivityModal::~ActivityModal() { *alive_ = false; }

bool ActivityModal::build() {
	if (modal_) return root_ != R_INVALID_ID;
	const Rid find = app_.widget("findwidget");
	const Rid overlay = find != R_INVALID_ID ? Rwidget_get_parent(find) : R_INVALID_ID;
	if (overlay == R_INVALID_ID) return false;
	modal_ = std::make_unique<ModalPanel>(overlay, files::generic(app_.ui_dir()), "Activity", "grid", "activity.content");
	modal_->set_size_policy("activity", 0.64f, 0.7f);
	root_ = Rwidget_create_from_xml_file(files::generic(app_.ui_dir() / "panels" / "activity.xml").c_str());
	if (root_ == R_INVALID_ID) return false;
	Rwidget_add_child(modal_->content(), root_);
	Rslot_set_fill(root_, 1.0f);
	filter_ = find_widget(root_, "activity.filter");
	count_ = find_widget(root_, "activity.count");
	preview_box_ = find_widget(root_, "activity.previewbox");
	preview_ = find_widget(root_, "activity.preview");
	preview_title_ = find_widget(root_, "activity.preview.title");

	list_ = std::make_unique<RichList>();
	list_->set_grouped(true);
	list_->set_empty_text("No bot is at work, waits for you or finished unseen.");
	if (const Rid box = find_widget(root_, "activity.list"); box != R_INVALID_ID) {
		Rwidget_add_child(box, list_->widget());
		Rslot_set_fill(list_->widget(), 1.0f);
	}
	list_->on_select = [this](int index) {
		if (index < 0 || static_cast<size_t>(index) >= ids_.size()) return;
		// a group's caption is not a row to act on: the first row under it
		if (ids_[static_cast<size_t>(index)].empty()) {
			if (static_cast<size_t>(index) + 1 < ids_.size()) list_->select(index + 1, false);
			else if (index > 0) list_->select(index - 1, false);
		}
		selected_ = selected_id();
		if (preview_on_) show_preview();
	};
	list_->on_activate = [this](int) { act_selected("open"); };
	list_->on_action = [this](int index, const std::string& action) {
		if (index < 0 || static_cast<size_t>(index) >= ids_.size() || ids_[static_cast<size_t>(index)].empty()) return;
		const std::string id = ids_[static_cast<size_t>(index)];
		auto alive = std::weak_ptr<bool>(alive_);
		post_ui([this, alive, id, action] {
			if (const auto a = alive.lock(); a && *a) hub_.act(id, action);
		});
	};
	list_->on_key = [this](const REvent& e) { return on_key(e); };

	if (filter_ != R_INVALID_ID) {
		Rtext_input_set_changed_callback(filter_, [](Rid, const char*, void* user_data) {
			auto* self = static_cast<ActivityModal*>(user_data);
			if (!self->filling_) self->fill();
		}, this);
		// the arrows move the list from the filter (Down goes back to it), Enter open / answers
		Rwidget_set_event_callback(filter_, [](Rid, const REvent* event, void* user_data) -> int {
			auto* self = static_cast<ActivityModal*>(user_data);
			// the character the list already put here (a letter typed with the list in front) comes once
			if (event->type == R_EVENT_TEXT && self->swallow_ != 0) {
				const bool same = event->codepoint == static_cast<Ruint>(self->swallow_);
				self->swallow_ = 0;
				if (same) return R_TRUE;
			}
			if (event->type != R_EVENT_KEY_DOWN || !self->list_) return R_FALSE;
			self->swallow_ = 0;
			if (event->key == R_KEY_DOWN || event->key == R_KEY_TAB) {
				self->list_->focus();
				return R_TRUE;
			}
			if (event->key == R_KEY_ENTER || event->key == R_KEY_KP_ENTER) {
				self->list_->focus();
				self->act_selected("open");
				return R_TRUE;
			}
			return R_FALSE;
		}, this);
	}
	for (const char* name : { "activity.inbox", "activity.board" }) {
		const Rid b = find_widget(root_, name);
		if (b == R_INVALID_ID) continue;
		Rbutton_set_clicked_callback(b, [](Rid button, void* user_data) {
			auto* self = static_cast<ActivityModal*>(user_data);
			const bool inbox = button == find_widget(self->root_, "activity.inbox");
			post_ui([self, inbox] {
				if (!self->modal_->pinned()) self->modal_->close();
				if (inbox) self->app_.inbox().open();
				else self->app_.board().open();
			});
		}, this);
	}
	modal_->on_open = [this] {
		if (list_) list_->focus();
	};
	return true;
}

void ActivityModal::open() {
	if (!build()) return;
	filling_ = true;
	if (filter_ != R_INVALID_ID) Rtext_input_set_text(filter_, "");
	filling_ = false;
	selected_.clear();
	modal_->open();
	fill();
	// the first that needs the user, else the first row
	for (size_t i = 0; i < ids_.size(); ++i) {
		if (!ids_[i].empty()) {
			list_->select(static_cast<int>(i), false);
			break;
		}
	}
	selected_ = selected_id();
	list_->focus();
}

void ActivityModal::close() {
	if (modal_ && modal_->visible()) modal_->close();
}

bool ActivityModal::is_open() const { return modal_ && modal_->visible(); }

void ActivityModal::changed() {
	if (is_open()) fill();
}

std::string ActivityModal::selected_id() const {
	if (!list_) return {};
	const int at = list_->selected();
	return at >= 0 && static_cast<size_t>(at) < ids_.size() ? ids_[static_cast<size_t>(at)] : std::string();
}

void ActivityModal::fill() {
	if (!list_) return;
	Sessions& sessions = app_.sessions();
	const std::string query = input_text(filter_);
	const int64_t now = now_seconds();
	std::vector<RichList::Row> rows;
	std::vector<std::string> ids;
	const std::vector<const Item*> items = hub_.model().sorted();
	size_t shown = 0, idle = 0;
	for (size_t at = 0; at < items.size();) {
		const State state = items[at]->state;
		size_t end = at;
		while (end < items.size() && items[end]->state == state) ++end;
		if (state == State::Idle) {
			idle += end - at;
			at = end;
			continue;
		}
		std::vector<const Item*> group;
		for (size_t k = at; k < end; ++k) {
			if (matches(*items[k], query)) group.push_back(items[k]);
		}
		at = end;
		if (group.empty()) continue;
		RichList::Row head;
		head.key = std::string("hdr:") + activity::state_key(state);
		head.header = true;
		head.line1.push_back(seg(std::format("{} ({})", activity::state_title(state), group.size()), tone_of(state)));
		rows.push_back(std::move(head));
		ids.emplace_back();
		for (const Item* i : group) {
			++shown;
			RichList::Row r;
			r.key = i->id;
			// the face
			RichList::Seg face;
			const Rid tex = i->mascot.empty() ? R_INVALID_ID : app_.team().texture(i->mascot, i->color);
			if (tex != R_INVALID_ID) {
				face.image = tex;
				face.image_lines = 2.0f;
			} else {
				face = seg(i->bot_name);
				face.avatar = true;
			}
			face.tip = i->bot_name;
			r.line1.push_back(face);
			RichList::Seg mark = seg(glyph(i->state), tone_of(i->state));
			mark.tip = activity::state_key(i->state);
			r.line1.push_back(mark);
			RichList::Seg name = seg(i->bot_name, RichList::Tone::Accent);
			name.bold = true;
			if (uint32_t rgb = 0; hex_rgb(i->color, rgb)) {
				name.rgb = rgb;
				name.has_rgb = true;
			}
			r.line1.push_back(name);
			RichList::Seg title = seg("\xC2\xB7 " + i->title);
			title.fill = true;
			title.tip = i->title;
			r.line1.push_back(title);
			// where: the workspace, its folder
			std::string where = i->workspace_name;
			const std::string folder = i->folder.empty() ? std::string() : fs::path(i->folder).filename().string();
			if (!folder.empty() && folder != where) where += (where.empty() ? "" : " \xC2\xB7 ") + folder;
			RichList::Seg ws = seg(where, RichList::Tone::Dim);
			ws.right = true;
			ws.size = -1.0f;
			ws.tip = i->folder;
			if (!where.empty()) r.line1.push_back(ws);
			// second line: what it does now, its kind, the engine that runs it, how long, the actions
			RichList::Seg space;
			space.image_space = tex != R_INVALID_ID;
			space.image_lines = 2.0f;
			if (!space.image_space) space.width = 1.0f;
			r.line2.push_back(space);
			std::string now_text = i->snippet;
			if (const std::string k = kind_note(*i, sessions); !k.empty()) now_text = now_text.empty() ? k : now_text + "  \xC2\xB7  " + k;
			RichList::Seg doing = seg(now_text, i->state == State::NeedsYou ? RichList::Tone::Warning : i->state == State::Error ? RichList::Tone::Danger : RichList::Tone::Dim);
			doing.fill = true;
			doing.size = -1.0f;
			doing.tip = now_text;
			r.line2.push_back(doing);
			// actions, right to left
			const bool session = !i->session.empty() && i->kind != Kind::QueuedTask;
			const bool can_allow = i->state == State::NeedsYou && !i->prompts.empty() && !i->prompts.front().question;
			r.line2.push_back(button("Open", "open", RichList::Tone::Dim, "Jump to it: its workspace, its tab, what waits (Enter)"));
			if (can_allow) {
				r.line2.push_back(button("Deny", "deny", RichList::Tone::Dim, "Deny it (D)"));
				r.line2.push_back(button("Allow", "allow", RichList::Tone::Accent, "Allow it (A)"));
			} else if (i->kind == Kind::Conflict && i->id.starts_with("merged:")) {
				r.line2.back() = button("See How\xE2\x80\xA6", "open", RichList::Tone::Accent, "How Odin merged both bots' changes: Compare Writers, read only (Enter)");
			} else if (i->kind == Kind::Conflict && i->state == State::NeedsYou) {
				r.line2.back() = button("Compare\xE2\x80\xA6", "open", RichList::Tone::Accent, "Compare Writers: base, A's write, the file now; pick per part (Enter)");
			} else if (i->state == State::NeedsYou) {
				if (i->need == activity::Need::Question || i->need == activity::Need::Status) {
					if (i->need == activity::Need::Status) r.line2.push_back(button("Dismiss", "read", RichList::Tone::Dim, "Nothing to answer: it leaves this list (R)"));
					r.line2.push_back(button("Answer\xE2\x80\xA6", "answer", RichList::Tone::Accent, "Its question, answered here (Enter)"));
				}
			}
			if ((i->state == State::Working || i->state == State::Stuck || (i->state == State::NeedsYou && i->open)) && session)
				r.line2.push_back(button("Stop", "stop", RichList::Tone::Dim, "Stop its turn (S)"));
			if (i->kind == Kind::QueuedTask && i->id.starts_with("queued:amsg:")) r.line2.push_back(button("Cancel", "stop", RichList::Tone::Dim, "Take it out of the queue (S)"));
			if (i->state == State::DoneUnread || i->state == State::Error) r.line2.push_back(button("Mark read", "read", RichList::Tone::Dim, "Seen: it leaves this list (R)"));
			RichList::Seg time = seg(i->since > 0 ? activity::elapsed(now - i->since) : std::string(), RichList::Tone::Dim);
			time.right = true;
			time.size = -1.0f;
			r.line2.push_back(time);
			if (!i->engine.empty()) {
				std::string eng = engine::Registry::get().short_name(i->engine);
				if (!i->model.empty()) eng += " \xC2\xB7 " + i->model;
				RichList::Seg e = seg(eng, RichList::Tone::Faint);
				e.right = true;
				e.size = -1.0f;
				e.tip = "The engine and model that run it";
				r.line2.push_back(e);
			}
			rows.push_back(std::move(r));
			ids.push_back(i->id);
		}
	}
	ids_ = std::move(ids);
	list_->set_rows(std::move(rows));
	if (!selected_.empty()) list_->select_key(selected_);
	if (list_->selected() < 0 || selected_id().empty()) {
		for (size_t i = 0; i < ids_.size(); ++i) {
			if (!ids_[i].empty()) {
				list_->select(static_cast<int>(i), false);
				break;
			}
		}
	}
	selected_ = selected_id();
	const activity::Counts c = hub_.counts();
	std::string text = shown == 0 ? std::string("Nothing at work, nothing waits for you") : std::format("{} item{}", shown, shown == 1 ? "" : "s");
	if (c.needs_you) text += std::format(" \xC2\xB7 {} need{} you", c.needs_you, c.needs_you == 1 ? "s" : "");
	if (idle) text += std::format(" \xC2\xB7 {} idle session{} not listed", idle, idle == 1 ? "" : "s");
	set_text(count_, text);
	modal_->set_badge(c.needs_you ? std::format("{} need{} you", c.needs_you, c.needs_you == 1 ? "s" : "") : std::string());
	if (preview_on_) show_preview();
}

void ActivityModal::act_selected(const std::string& action) {
	const std::string id = selected_id();
	if (id.empty()) return;
	auto alive = std::weak_ptr<bool>(alive_);
	post_ui([this, alive, id, asked = action] {
		std::string action = asked;
		// Enter is the row's main button: a question is answered
		if (const activity::Item* i = hub_.model().find(id); action == "open" && i && (i->need == activity::Need::Question || i->need == activity::Need::Status)) action = "answer";
		if (const auto a = alive.lock(); a && *a) hub_.act(id, action);
	});
}

void ActivityModal::next_group() {
	if (!list_ || ids_.empty()) return;
	const int at = std::max(0, list_->selected());
	// the next caption after the selection, then its first row (around to the first group)
	for (size_t step = 1; step <= ids_.size(); ++step) {
		const size_t k = (static_cast<size_t>(at) + step) % ids_.size();
		if (ids_[k].empty() && k + 1 < ids_.size()) {
			list_->select(static_cast<int>(k + 1), true);
			return;
		}
	}
}

void ActivityModal::toggle_preview() {
	preview_on_ = !preview_on_;
	set_visible(preview_box_, preview_on_);
	if (preview_on_) show_preview();
}

void ActivityModal::show_preview() {
	const activity::Item* i = hub_.model().find(selected_id());
	std::string text;
	if (i && !i->session.empty()) {
		if (session::AgentView* v = app_.sessions().session_view(i->session)) {
			// its last ~10 lines (text it wrote, the tools it ran), oldest first
			std::vector<std::string> lines;
			const auto& blocks = v->session().conversation().blocks();
			for (size_t k = blocks.size(); k-- > 0 && lines.size() < 10;) {
				const session::Block& b = blocks[k];
				std::string line;
				if (b.kind == session::Block::Kind::Text || b.kind == session::Block::Kind::User || b.kind == session::Block::Kind::Error) {
					std::vector<std::string> parts;
					std::string_view t = b.text;
					while (!t.empty()) {
						const size_t nl = t.find('\n');
						if (const std::string_view l = t.substr(0, nl); !l.empty()) parts.emplace_back(l);
						t = nl == std::string_view::npos ? std::string_view() : t.substr(nl + 1);
					}
					const char* who = b.kind == session::Block::Kind::User ? "you: " : b.kind == session::Block::Kind::Error ? "error: " : "";
					for (size_t p = parts.size(); p-- > 0 && lines.size() < 10;) lines.push_back(who + parts[p]);
					continue;
				}
				if (b.kind == session::Block::Kind::Tool || b.kind == session::Block::Kind::Approval) line = "\xE2\x96\xB8 " + b.tool_name + (b.tool_arg.empty() ? "" : " " + b.tool_arg);
				if (!line.empty()) lines.push_back(line);
			}
			for (size_t k = lines.size(); k-- > 0;) {
				std::string l = lines[k];
				if (l.size() > 220) l = l.substr(0, 220) + "\xE2\x80\xA6";
				text += l + (k ? "\n" : "");
			}
		}
		if (text.empty()) text = i->snippet.empty() ? std::string("(its tab is closed: Enter opens it)") : i->snippet;
	}
	set_text(preview_title_, i ? std::format("PREVIEW \xC2\xB7 {} \xC2\xB7 {}", i->bot_name, i->title) : std::string("PREVIEW"));
	set_text(preview_, text.empty() ? std::string(" ") : text);
}

bool ActivityModal::on_key(const REvent& e) {
	if (e.modifiers & (R_MOD_CTRL | R_MOD_SUPER | R_MOD_ALT)) return false;
	switch (e.key) {
	case R_KEY_A: act_selected("allow"); return true;
	case R_KEY_D: act_selected("deny"); return true;
	case R_KEY_S: act_selected("stop"); return true;
	case R_KEY_R: act_selected("read"); return true;
	case R_KEY_SPACE: toggle_preview(); return true;
	case R_KEY_TAB: next_group(); return true;
	default: break;
	}
	// another letter / digit, "/": the filter takes it
	char c = 0;
	if (e.key >= R_KEY_A && e.key <= R_KEY_Z) c = static_cast<char>((e.modifiers & R_MOD_SHIFT ? 'A' : 'a') + (e.key - R_KEY_A));
	else if (e.key >= R_KEY_0 && e.key <= R_KEY_9) c = static_cast<char>('0' + (e.key - R_KEY_0));
	else if (e.key == R_KEY_SLASH) c = '/';
	if (!c || filter_ == R_INVALID_ID) return false;
	std::string text = input_text(filter_);
	if (c != '/') text += c;
	swallow_ = c;
	Rtext_input_set_text(filter_, text.c_str());
	Rwidget_focus(filter_);
	return true;
}

void ActivityModal::test(const std::string& what) {
	if (what == "dump") {
		std::fprintf(stderr, "[test] activity: modal visible=%d rows=%zu selected=%d\n", is_open() ? 1 : 0, ids_.size(), list_ ? list_->selected() : -1);
		if (!list_) return;
		for (size_t k = 0; k < list_->rows().size(); ++k) {
			const RichList::Row& r = list_->rows()[k];
			std::string line;
			for (const RichList::Seg& s : r.line1) line += (line.empty() ? "" : " ") + s.text;
			line += " |";
			for (const RichList::Seg& s : r.line2) {
				if (!s.text.empty()) line += " " + (s.action.empty() ? s.text : "[" + s.text + "]");
			}
			std::fprintf(stderr, "[test] activity: row %zu%s %s\n", k, r.header ? " (group)" : "", line.c_str());
		}
	} else if (what.starts_with("select:")) {
		if (list_) list_->select(std::atoi(what.c_str() + 7), true);
	} else if (what.starts_with("filter:")) {
		if (filter_ != R_INVALID_ID) Rtext_input_set_text(filter_, what.substr(7).c_str());
		fill();
	} else if (what.starts_with("key:")) {
		const std::string k = what.substr(4);
		REvent e{};
		e.type = R_EVENT_KEY_DOWN;
		e.key = k == "a" ? R_KEY_A : k == "d" ? R_KEY_D : k == "s" ? R_KEY_S : k == "r" ? R_KEY_R : k == "space" ? R_KEY_SPACE : k == "tab" ? R_KEY_TAB : R_KEY_ENTER;
		if (e.key == R_KEY_ENTER) act_selected("open");
		else on_key(e);
	} else if (what == "preview") {
		toggle_preview();
	}
}

} // namespace ed
