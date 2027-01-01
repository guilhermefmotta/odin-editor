// A message typed while the session works (docs/plans/multitasking.md B4, session/fork): the Send
// button says what Enter does ("Run in parallel" by default, [ai] busy_send) and its ▾ has the others:
//
//   Run in parallel  a fork of this chat starts now (flow/flow_fork.cpp): its card here, a note to the
//                    next turn when it ends; the chat's context seeded by the editor (any engine)
//   Steer            Mod+Enter: into the turn at work (Claude Code; an ACP agent can't)
//   Queue            Alt+Enter: held, each message its own turn when the one at work ends, kept on disk
//                    (session/view_state) until sent; the chip's Edit… lists, edits, reorders them
//   Interrupt & Send asks first: the turn at work stops (what it did stays), then the message goes
//
// Enter while the session waits for the user (a permission, a question) does not fork: answer it first,
// or pick Run in parallel from the menu.
#include "session/agent_view.hpp"

#include "app/editor_app.hpp"
#include "core/files.hpp"
#include "core/modal_panel.hpp"
#include "core/ui_kit.hpp"
#include "engine/engine.hpp"
#include "flow/flow_center.hpp"
#include "session/attachments.hpp"
#include "session/sessions.hpp"
#include "session/view_state.hpp"
#include "team/team.hpp"
#include "workspace/claims.hpp"
#include "workspace/claims_center.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <string>
#include <system_error>
#include <vector>

namespace ed::session {

namespace {

bool blank(std::string_view text) { return text.find_first_not_of(" \t\r\n") == std::string_view::npos; }

std::string head_of(std::string_view text, size_t n) {
	std::string s;
	for (char c : text) {
		if (c == '\n' || c == '\r' || c == '\t') c = ' ';
		s += c;
	}
	if (s.size() <= n) return s;
	while (n > 0 && (static_cast<unsigned char>(s[n]) & 0xC0) == 0x80) --n;
	return s.substr(0, n) + "\xE2\x80\xA6";
}

#ifdef __APPLE__
constexpr const char* kSteerKeys = "\xE2\x8C\x98\xE2\x86\xA9";  // ⌘↩
constexpr const char* kQueueKeys = "\xE2\x8C\xA5\xE2\x86\xA9";  // ⌥↩
#else
constexpr const char* kSteerKeys = "Ctrl+Enter";
constexpr const char* kQueueKeys = "Alt+Enter";
#endif

} // namespace

BusySend AgentView::busy_default() const { return parse_busy_send(app_.config().ai_busy_send).value_or(BusySend::Parallel); }

void AgentView::wire_busy() {
	send_more_ = Rwidget_find(root_, "agent.send.more");
	if (send_more_ != R_INVALID_ID) {
		Rbutton_set_clicked_callback(send_more_, [](Rid, void* user_data) {
			auto* self = static_cast<AgentView*>(user_data);
			post_ui([self] { self->busy_menu(); });
		}, this);
	}
	if (const Rid edit = Rwidget_find(root_, "agent.queue.edit"); edit != R_INVALID_ID) {
		Rbutton_set_clicked_callback(edit, [](Rid, void* user_data) {
			auto* self = static_cast<AgentView*>(user_data);
			post_ui([self] { self->open_queue(); });
		}, this);
	}
}

void AgentView::update_send_button(bool busy) {
	if (send_button_ == R_INVALID_ID) return;
	set_visible(send_more_, busy || book_.size() > 1); // (other engines to send to)
	if (send_more_ != R_INVALID_ID) Rwidget_set_tooltip(send_more_, book_.size() < 2 ? "Other ways to send while it works" : busy ? "Other ways to send while it works, other engines" : "Send to other engines");
	if (!busy) {
		if (busy_shown_) {
			set_text(send_button_, "Send");
			Rwidget_set_tooltip(send_button_, "Send (Enter)");
		}
		busy_shown_ = false;
		return;
	}
	busy_shown_ = true;
	const BusyChoice c = busy_choice(busy_default(), false, false, session_->can_steer(), {});
	set_text(send_button_, std::string(busy_send_label(c.action)));
	const char* tip = c.action == BusySend::Parallel ? "Enter: a parallel run of this chat starts now (its card shows here). \xE2\x96\xBE: Steer, Queue, Interrupt"
		: c.action == BusySend::Steer ? "Enter: into the turn at work (read at its next step). \xE2\x96\xBE: Run in parallel, Queue, Interrupt"
									  : "Enter: queued, its own turn when this one ends. \xE2\x96\xBE: Run in parallel, Steer, Interrupt";
	Rwidget_set_tooltip(send_button_, tip);
}

bool AgentView::send_busy(BusySend how, bool chosen, const std::string& message, const std::vector<ImageAttachment>& images,
	const std::vector<FileAttachment>& attached) {
	const bool waiting = session_->state() == AgentSession::State::Waiting || session_->pending_approvals() > 0;
	const BusyChoice c = busy_choice(how, chosen, waiting, session_->can_steer(), engine::Registry::get().short_name(session_->engine_id()));
	if (!c.blocked.empty()) {
		app_.status("{}", c.blocked);
		return false;
	}
	switch (c.action) {
	case BusySend::Parallel: return fork(message, images, attached);
	case BusySend::Steer:
		if (!images.empty() || !attached.empty()) {
			app_.status("Steer takes text only: Queue it or Run in parallel to send the attachments.");
			return false;
		}
		return steer_message(message);
	case BusySend::Queue:
		queue_.push_back({ message, images, attached });
		queue_restored_ = false;
		update_queue();
		app_.status("Queued for {} ({}): its own turn when the one at work ends.", display_name(), queue_.size());
		return true;
	case BusySend::Interrupt:
		queue_.insert(queue_.begin(), Queued{ message, images, attached });
		update_queue();
		post_ui([this, alive = std::weak_ptr<bool>(alive_)] {
			if (const auto a = alive.lock(); a && *a) interrupt_and_send();
		});
		return true;
	}
	return false;
}

bool AgentView::steer_message(const std::string& text) {
	if (blank(text)) return false;
	if (!session_->can_steer()) {
		app_.status("{} can't take a message mid-turn: Run in parallel or Queue it.", engine::Registry::get().short_name(session_->engine_id()));
		return false;
	}
	if (!session_->steer(text)) {
		app_.status("No turn at work to steer: send it as usual.");
		return false;
	}
	if (chat_) chat_->scroll_to_bottom();
	sync_record();
	app_.status("Sent into {}'s turn at work: read at its next step.", display_name());
	return true;
}

bool AgentView::fork(const std::string& text, const std::vector<ImageAttachment>& images, const std::vector<FileAttachment>& attached, bool isolate) {
	if (blank(text) && images.empty() && attached.empty()) return false;
	// what it attached, as files the fork reads (as a direct @bot message does)
	std::vector<std::string> files;
	for (const ImageAttachment& a : images) {
		const fs::path dir = session_attachments_dir(key_);
		std::error_code ec;
		fs::create_directories(dir, ec);
		const fs::path path = dir / fs::path(token_name(a.name)).filename();
		if (files::write(path, a.data)) files.push_back(files::generic(path));
	}
	for (const FileAttachment& f : attached) {
		files.push_back(f.path);
		if (!f.text_path.empty()) files.push_back(f.text_path + " (its text)");
	}
	// what it is told of this chat: the conversation the editor keeps (any engine), the files being edited now
	ForkInfo info;
	if (const SessionRecord* r = host_.record(key_)) info.title = shown_title(*r);
	info.bot = app_.team().who(session_->agent()).name;
	info.engine = engine::Registry::get().short_name(session_->engine_id());
	info.cwd = files::generic(session_->cwd());
	for (const claims::Claim& c : app_.claims().all())
		if (session_of(c.session) == key_) info.editing.push_back(c.path);
	info.siblings = app_.flows().fork_siblings(key_);
	FlowCenter::ForkSend send;
	send.session = key_;
	send.task = blank(text) ? std::string("See the attached files.") : text;
	send.context = fork_context(session_->conversation().blocks(), info);
	send.files = std::move(files);
	// "Run in a worktree" (a git folder only): chosen, [agents] worktree = always, or asked when the message
	// names a file this chat is editing ([agents] worktree = ask)
	const std::vector<std::string> named = fork_overlap(text, info.editing);
	isolate = app_.flows().want_worktree(info.cwd, isolate, named);
	send.isolate = isolate;
	// shown here as run in parallel (kept in this chat's history, never sent to its engine), before its card
	session_->add_local_user(text, images, attached, std::string(kForkMark));
	std::string error;
	const std::string id = app_.flows().fork(send, error);
	if (id.empty()) {
		session_->conversation().add_notice(std::format("Could not run it in parallel: {}", error.empty() ? "the fork did not start" : error), true);
		if (session_->on_changed) session_->on_changed();
		return false;
	}
	if (chat_) chat_->scroll_to_bottom();
	if (session_->on_changed) session_->on_changed();
	save_history();
	sync_record();
	const std::vector<std::string> overlap = fork_overlap(text, info.editing);
	if (isolate) app_.status("Running in parallel in a worktree of its own: {} (its card is in this chat)", fork_title(text));
	else if (!overlap.empty() && FlowCenter::can_isolate(info.cwd))
		app_.status("Running in parallel. {} is editing {}: the fork's edits of it wait until it is done (â¾ Run in a Worktree keeps them apart).",
			display_name(), fs::path(overlap.front()).filename().string());
	else if (!overlap.empty())
		app_.status("Running in parallel. {} is editing {}: the fork's edits of it wait until it is done (Settings \xE2\x80\xBA AI \xE2\x80\xBA Parallel work).",
			display_name(), fs::path(overlap.front()).filename().string());
	else app_.status("Running in parallel: {} (its card is in this chat)", fork_title(text));
	return true;
}

void AgentView::fork_composer_in_worktree() {
	const char* raw = composer_ != R_INVALID_ID ? Rtext_editor_get_text(composer_) : nullptr;
	const std::string text = raw ? std::string(raw) : std::string();
	if (blank(text)) {
		app_.status("Type the message first: it runs as a fork of this chat in a worktree of its own.");
		return;
	}
	if (fork(text, {}, {}, true)) set_composer_text({});
}

void AgentView::merge_fork(const std::string& id) {
	std::string task;
	const std::string answer = app_.flows().fork_answer(id, &task);
	if (blank(answer)) {
		app_.status("That parallel run's answer is not known any more (Odin restarted since).");
		return;
	}
	const char* raw = composer_ != R_INVALID_ID ? Rtext_editor_get_text(composer_) : nullptr;
	const std::string typed = raw ? std::string(raw) : std::string();
	set_composer_text(fork_quote(answer, task) + (blank(typed) ? std::string("\n") : "\n" + typed));
	app_.status("The parallel run's answer is in the composer: it goes with your next message.");
}

void AgentView::persist_queue() const {
	// the whole view state (draft, queue, chat place: M1/M6), not the queue alone: writing only the queue
	// would wipe the draft and the place kept in the same file
	save_view_state();
}

// ---- menus ----

void AgentView::busy_menu(float x, float y) {
	if (busy_menu_ != R_INVALID_ID && Rwidget_is_valid(busy_menu_)) Rwidget_destroy(busy_menu_);
	busy_menu_ = Rwidget_create(R_WIDGET_MENU);
	busy_actions_.clear();
	auto add = [this](const std::string& text, std::function<void()> action, bool enabled = true) {
		const Rid item = Rmenu_add_item(busy_menu_, text.c_str());
		busy_actions_.push_back(std::move(action));
		Rwidget_set_user_handle(item, reinterpret_cast<void*>(busy_actions_.size() - 1));
		Rwidget_set_enabled(item, enabled ? R_TRUE : R_FALSE);
		Rmenu_item_set_clicked_callback(item, [](Rid it, void* u) {
			auto* self = static_cast<AgentView*>(u);
			const auto i = reinterpret_cast<uintptr_t>(Rwidget_get_user_handle(it));
			if (i >= self->busy_actions_.size()) return;
			auto action = self->busy_actions_[i];
			post_ui([action] { action(); });
		}, this);
	};
	const size_t lanes = book_.size() > 1 ? book_.size() + 1 : 0;
	if (lanes > 0) fanout_entries([&add](const std::string& text, std::function<void()> action) { add(text, std::move(action)); });
	const auto st = session_->state();
	const bool busy = st == AgentSession::State::Working || st == AgentSession::State::Waiting;
	if (lanes > 0 && busy) Rmenu_add_separator(busy_menu_);
	const BusySend def = busy_default();
	auto label = [&](BusySend b, const char* keys) {
		std::string s(busy_send_label(b));
		if (b == def) s += "  (\xE2\x86\xA9)";
		else if (keys) s += std::format("  ({})", keys);
		return s;
	};
	const bool steer = session_->can_steer();
	if (busy || lanes == 0) {
		add(label(BusySend::Parallel, nullptr) + " \xE2\x80\x94 a fork of this chat starts now", [this] { send(BusySend::Parallel); });
		// B3e: the same fork in a git worktree of its own (its changes come back as a diff to apply); a folder
		// that is no repository has no worktree (the file claims keep the bots apart there)
		const bool git = FlowCenter::can_isolate(files::generic(session_->cwd()));
		add(git ? std::string("Run in a Worktree \xE2\x80\x94 a fork in its own git worktree, its changes applied when you say")
				: std::string("Run in a Worktree (a git folder only)"),
			[this] { fork_composer_in_worktree(); }, git);
		add(steer ? label(BusySend::Steer, kSteerKeys) + " \xE2\x80\x94 into the turn at work"
				  : engine::Registry::get().short_name(session_->engine_id()) + " can't take a message mid-turn (Steer)",
			[this] { send(BusySend::Steer); }, steer);
		add(label(BusySend::Queue, kQueueKeys) + " \xE2\x80\x94 its own turn when this one ends", [this] { send(BusySend::Queue); });
		Rmenu_add_separator(busy_menu_);
		add("Interrupt & Send\xE2\x80\xA6", [this] { send(BusySend::Interrupt); });
	}
	// the session's Lean / Terse levels and its condenser switch (session/agent_view_modes.cpp)
	Rmenu_add_separator(busy_menu_);
	mode_entries(busy_menu_);
	if (x < 0.0f && send_more_ != R_INVALID_ID) {
		float bx = 0, by = 0, bw = 0, bh = 0;
		Rwidget_get_rect(send_more_, &bx, &by, &bw, &bh);
		x = bx + bw - 380.0f;
		y = by - static_cast<float>((busy || lanes == 0 ? 6 : 0) + lanes + 4) * 30.0f; // above the composer (it sits at the window's bottom)
		if (x < 0.0f) x = 0.0f;
	}
	if (x < 0.0f) Rwindow_get_mouse_position(app_.window(), &x, &y);
	Rmenu_open(busy_menu_, app_.window(), x, y);
}

void AgentView::queue_menu() {
	if (queue_.empty()) return;
	if (busy_menu_ != R_INVALID_ID && Rwidget_is_valid(busy_menu_)) Rwidget_destroy(busy_menu_);
	busy_menu_ = Rwidget_create(R_WIDGET_MENU);
	busy_actions_.clear();
	auto add = [this](const std::string& text, std::function<void()> action, bool enabled = true) {
		const Rid item = Rmenu_add_item(busy_menu_, text.c_str());
		busy_actions_.push_back(std::move(action));
		Rwidget_set_user_handle(item, reinterpret_cast<void*>(busy_actions_.size() - 1));
		Rwidget_set_enabled(item, enabled ? R_TRUE : R_FALSE);
		Rmenu_item_set_clicked_callback(item, [](Rid it, void* u) {
			auto* self = static_cast<AgentView*>(u);
			const auto i = reinterpret_cast<uintptr_t>(Rwidget_get_user_handle(it));
			if (i >= self->busy_actions_.size()) return;
			auto action = self->busy_actions_[i];
			post_ui([action] { action(); });
		}, this);
	};
	const auto st = session_->state();
	const bool busy = st == AgentSession::State::Working || st == AgentSession::State::Waiting;
	const size_t n = queue_.size();
	const std::string them = n == 1 ? "It" : "Them";
	if (!busy) add(n == 1 ? std::string("Send It Now") : "Send the Next One Now", [this] { flush_queue(); });
	add(std::format("Steer {} Into This Turn", them), [this] { test_busy("queue:steer"); }, busy && session_->can_steer());
	add(std::format("Run {} in Parallel", them), [this] { test_busy("queue:parallel"); }, busy);
	Rmenu_add_separator(busy_menu_);
	add("Interrupt & Send\xE2\x80\xA6", [this] { interrupt_and_send(); }, busy);
	float x = -1.0f, y = -1.0f;
	if (const Rid b = Rwidget_find(root_, "agent.queue.send"); b != R_INVALID_ID) {
		float bx = 0, by = 0, bw = 0, bh = 0;
		Rwidget_get_rect(b, &bx, &by, &bw, &bh);
		x = bx;
		y = by + bh;
	}
	if (x < 0.0f) Rwindow_get_mouse_position(app_.window(), &x, &y);
	Rmenu_open(busy_menu_, app_.window(), x, y);
}

void AgentView::interrupt_and_send() {
	if (queue_.empty()) return;
	const auto st = session_->state();
	if (st == AgentSession::State::Working || st == AgentSession::State::Waiting) {
		// never silently: the turn at work stops (what it did so far stays in the chat)
		if (!confirm(app_.window(), "Interrupt & Send",
				std::format("Stop {}'s turn now and send your message{}? What it did so far stays in the chat.", display_name(), queue_.size() == 1 ? "" : "s")))
			return; // kept in the queue (the chip)
	}
	send_queued_now();
}

// ---- the queue's sheet ----

void AgentView::open_queue() {
	if (!queue_modal_) {
		const Rid find = app_.widget("findwidget");
		const Rid overlay = find != R_INVALID_ID ? Rwidget_get_parent(find) : R_INVALID_ID;
		if (overlay == R_INVALID_ID) return;
		queue_modal_ = std::make_unique<ModalPanel>(overlay, files::generic(app_.ui_dir()), "Queued Messages", "outline", "queue.content." + key_);
		queue_modal_->set_size_policy("queued-messages", 0.46f, 0.56f);
		static const char kXml[] = R"xml(<VBox Spacing="0">
	<Label Name="queue.note" Class="dim" Wrap="true" Slot.Padding="18,14,18,6">Each message is its own turn, sent in this order when the turn at work ends.</Label>
	<ScrollBox Slot.Fill="1"><VBox Name="queue.rows" Spacing="10" Slot.Padding="18,6,18,10"/></ScrollBox>
	<Separator/>
	<HBox Spacing="8" Slot.Padding="18,10,18,14">
		<Label Slot.Fill="1"/>
		<Button Name="queue.parallel" Tooltip="Each one a parallel run of this chat, starting now">Run All in Parallel</Button>
		<Button Name="queue.done" Style="Primary">Done</Button>
	</HBox>
</VBox>)xml";
		const Rid box = Rwidget_create_from_xml(kXml, sizeof(kXml) - 1);
		if (box == R_INVALID_ID) return;
		Rwidget_add_child(queue_modal_->content(), box);
		Rslot_set_fill(box, 1.0f);
		queue_rows_ = Rwidget_find(box, "queue.rows");
		queue_sheet_note_ = Rwidget_find(box, "queue.note");
		if (const Rid b = Rwidget_find(box, "queue.done"); b != R_INVALID_ID)
			Rbutton_set_clicked_callback(b, [](Rid, void* u) { static_cast<AgentView*>(u)->queue_modal_->close(); }, this);
		if (const Rid b = Rwidget_find(box, "queue.parallel"); b != R_INVALID_ID)
			Rbutton_set_clicked_callback(b, [](Rid, void* u) {
				auto* self = static_cast<AgentView*>(u);
				post_ui([self] {
					self->test_busy("queue:parallel");
					if (self->queue_modal_) self->queue_modal_->close();
				});
			}, this);
		queue_modal_->on_close = [this] { commit_queue_edits(); };
	}
	fill_queue_sheet();
	if (!queue_modal_->visible()) queue_modal_->open();
}

void AgentView::commit_queue_edits() {
	// what was typed in the sheet's fields, into the queue (an emptied one: removed)
	if (queue_editors_.size() != queue_.size()) return;
	bool changed = false;
	for (size_t i = queue_editors_.size(); i-- > 0;) {
		if (!Rwidget_is_valid(queue_editors_[i])) continue;
		const char* raw = Rtext_editor_get_text(queue_editors_[i]);
		const std::string text = raw ? std::string(raw) : std::string();
		if (text == queue_[i].text) continue;
		changed = true;
		if (blank(text) && queue_[i].images.empty() && queue_[i].files.empty()) queue_.erase(queue_.begin() + static_cast<std::ptrdiff_t>(i));
		else queue_[i].text = text;
	}
	if (changed) {
		queue_editors_.clear();
		update_queue();
	}
}

void AgentView::fill_queue_sheet() {
	if (!queue_modal_ || queue_rows_ == R_INVALID_ID || !Rwidget_is_valid(queue_rows_)) return;
	while (Rwidget_get_child_count(queue_rows_) > 0) Rwidget_destroy(Rwidget_get_child(queue_rows_, 0));
	queue_editors_.clear();
	queue_sheet_actions_.clear();
	queue_modal_->set_badge(queue_.empty() ? std::string() : std::to_string(queue_.size()));
	if (queue_sheet_note_ != R_INVALID_ID)
		set_text(queue_sheet_note_, queue_.empty() ? std::string("Nothing queued. Alt+Enter (or the \xE2\x96\xBE beside Send) queues a message while the bot works.")
							: queue_restored_ ? std::string("Queued before Odin closed: sent only when you say so (the chip's Send Now), each its own turn.")
											  : std::string("Each message is its own turn, sent in this order when the turn at work ends."));
	auto button = [this](Rid row, const char* text, const char* tip, std::function<void()> fn, bool enabled = true) {
		const Rid b = Rwidget_create(R_WIDGET_BUTTON);
		Rbutton_set_text(b, text);
		Rwidget_add_class(b, "pill");
		Rwidget_set_tooltip(b, tip);
		Rwidget_set_enabled(b, enabled ? R_TRUE : R_FALSE);
		queue_sheet_actions_.push_back(std::move(fn));
		Rwidget_set_user_handle(b, reinterpret_cast<void*>(queue_sheet_actions_.size() - 1));
		Rbutton_set_clicked_callback(b, [](Rid it, void* u) {
			auto* self = static_cast<AgentView*>(u);
			const auto i = reinterpret_cast<uintptr_t>(Rwidget_get_user_handle(it));
			if (i >= self->queue_sheet_actions_.size()) return;
			auto action = self->queue_sheet_actions_[i];
			post_ui([action] { action(); });
		}, this);
		Rwidget_add_child(row, b);
		Rslot_set_valign(b, R_VALIGN_CENTER);
		return b;
	};
	for (size_t i = 0; i < queue_.size(); ++i) {
		const Rid card = Rwidget_create(R_WIDGET_BORDER);
		Rwidget_add_class(card, "card");
		Rborder_set_padding(card, 10, 8, 10, 8);
		Rwidget_add_child(queue_rows_, card);
		const Rid row = Rwidget_create(R_WIDGET_HBOX);
		Rpanel_set_spacing(row, 8.0f);
		Rwidget_add_child(card, row);
		const Rid number = Rwidget_create(R_WIDGET_LABEL);
		Rlabel_set_text(number, std::format("{}", i + 1).c_str());
		Rwidget_add_class(number, "muted");
		Rwidget_add_child(row, number);
		Rslot_set_valign(number, R_VALIGN_TOP);
		const Rid editor = Rtext_editor_create(nullptr);
		Rtext_editor_set_line_numbers(editor, R_FALSE);
		Rtext_editor_set_completion(editor, R_FALSE);
		Rtext_editor_set_word_wrap(editor, R_TRUE);
		Rtext_editor_set_auto_pairs(editor, R_FALSE);
		Rtext_editor_set_font(editor, Rfont_get_default(), app_.config().font_size);
		Rtext_editor_set_text(editor, queue_[i].text.c_str());
		if (!queue_[i].images.empty() || !queue_[i].files.empty())
			Rtext_editor_set_placeholder(editor, std::format("({} attachment{})", queue_[i].images.size() + queue_[i].files.size(),
				queue_[i].images.size() + queue_[i].files.size() == 1 ? "" : "s").c_str());
		Rwidget_set_size(editor, -1.0f, 64.0f);
		Rwidget_add_child(row, editor);
		Rslot_set_fill(editor, 1.0f);
		queue_editors_.push_back(editor);
		button(row, "\xE2\x86\x91", "Earlier", [this, i] {
			commit_queue_edits();
			if (queue_move(queue_, i, -1)) update_queue();
		}, i > 0);
		button(row, "\xE2\x86\x93", "Later", [this, i] {
			commit_queue_edits();
			if (queue_move(queue_, i, 1)) update_queue();
		}, i + 1 < queue_.size());
		button(row, "\xE2\x86\xB3", "Run this one in parallel now (a fork of this chat)", [this, i] {
			commit_queue_edits();
			if (i >= queue_.size()) return;
			Queued q = std::move(queue_[i]);
			queue_.erase(queue_.begin() + static_cast<std::ptrdiff_t>(i));
			update_queue();
			fork(q.text, q.images, q.files);
		});
		button(row, "\xE2\x9C\x95", "Remove it (not sent)", [this, i] {
			commit_queue_edits();
			if (i >= queue_.size()) return;
			queue_.erase(queue_.begin() + static_cast<std::ptrdiff_t>(i));
			update_queue();
		});
	}
}

// ---- tests (EDITOR_RUN sess:<what>) ----

bool AgentView::test_busy(const std::string& what) {
	if (what.starts_with("fork:")) { // a parallel run of this chat, as "Run in parallel" does
		fork(what.substr(5));
	} else if (what.starts_with("forkwt:")) { // the same in a worktree of its own (B3e)
		fork(what.substr(7), {}, {}, true);
	} else if (what.starts_with("steer:")) { // into the turn at work, as Steer does
		std::fprintf(stderr, "sess:steer %s\n", steer_message(what.substr(6)) ? "sent" : "refused");
	} else if (what.starts_with("enter:")) { // the composer's message sent with Enter (busy: [ai] busy_send)
		set_composer_text(what.substr(6));
		send();
	} else if (what.starts_with("busy:") && what != "busy:dump" && what != "busy:menu") { // busy:<parallel|steer|queue|interrupt>:<text>
		const size_t colon = what.find(':', 5);
		const std::optional<BusySend> how = parse_busy_send(what.substr(5, colon == std::string::npos ? std::string::npos : colon - 5));
		if (!how) return true;
		set_composer_text(colon == std::string::npos ? std::string() : what.substr(colon + 1));
		send(*how);
	} else if (what == "busy:menu") {
		busy_menu();
	} else if (what == "busy:dump") {
		const bool working = session_->state() == AgentSession::State::Working || session_->state() == AgentSession::State::Waiting;
		const std::string label = working ? std::string(busy_send_label(busy_choice(busy_default(), false, false, session_->can_steer(), {}).action)) : "Send";
		std::fprintf(stderr, "sess:busy key=%s state=%d in_turn=%d can_steer=%d steers=%d queued=%zu restored=%d send=\"%s\" more=%d default=%s\n", key_.c_str(),
			static_cast<int>(session_->state()), session_->in_turn() ? 1 : 0, session_->can_steer() ? 1 : 0, session_->steers_pending(), queue_.size(),
			queue_restored_ ? 1 : 0, label.c_str(), send_more_ != R_INVALID_ID && Rwidget_get_visibility(send_more_) == R_VISIBLE ? 1 : 0,
			std::string(busy_send_name(busy_default())).c_str());
		for (size_t i = 0; i < queue_.size(); ++i) std::fprintf(stderr, "sess:queued %zu \"%s\"\n", i, head_of(queue_[i].text, 80).c_str());
	} else if (what == "queue:sheet") {
		open_queue();
	} else if (what == "queue:sheet:close") {
		if (queue_modal_) queue_modal_->close();
	} else if (what == "queue:menu") {
		queue_menu();
	} else if (what.starts_with("queue:move:")) { // queue:move:<i>:<delta>
		const std::string args = what.substr(11);
		const size_t colon = args.find(':');
		if (colon != std::string::npos && queue_move(queue_, static_cast<size_t>(std::atoi(args.c_str())), std::atoi(args.c_str() + colon + 1))) update_queue();
	} else if (what.starts_with("queue:edit:")) { // queue:edit:<i>:<text>
		const std::string args = what.substr(11);
		const size_t colon = args.find(':');
		const size_t i = static_cast<size_t>(std::atoi(args.c_str()));
		if (colon != std::string::npos && i < queue_.size()) {
			queue_[i].text = args.substr(colon + 1);
			update_queue();
		}
	} else if (what.starts_with("queue:remove:")) {
		const size_t i = static_cast<size_t>(std::atoi(what.c_str() + 13));
		if (i < queue_.size()) {
			queue_.erase(queue_.begin() + static_cast<std::ptrdiff_t>(i));
			update_queue();
		}
	} else if (what == "queue:parallel") { // every queued message a parallel run, now
		std::vector<Queued> all = std::move(queue_);
		queue_.clear();
		update_queue();
		size_t n = 0;
		for (Queued& q : all) n += fork(q.text, q.images, q.files) ? 1 : 0;
		app_.status("{} queued message{} running in parallel", n, n == 1 ? "" : "s");
	} else if (what == "queue:steer") { // every queued text message into the turn at work
		std::vector<Queued> keep;
		size_t n = 0;
		for (Queued& q : queue_) {
			if (q.images.empty() && q.files.empty() && session_->steer(q.text)) ++n;
			else keep.push_back(std::move(q));
		}
		queue_ = std::move(keep);
		update_queue();
		if (chat_) chat_->scroll_to_bottom();
		app_.status("{} queued message{} sent into the turn at work{}", n, n == 1 ? "" : "s", queue_.empty() ? "" : " (the ones with attachments stay queued)");
	} else if (what.starts_with("merge:")) {
		merge_fork(what.substr(6));
	} else if (what == "interrupt") {
		send_queued_now(); // Interrupt & Send without its question (tests)
	} else {
		return false;
	}
	return true;
}

} // namespace ed::session
