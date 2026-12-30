// The session tab's messages sent straight to bots ("@frontend fix the button", session/direct_route):
// the @ list's bots, the message shown as sent to them (never this session's model's turn), the run by
// the editor (flow/flow_center's direct: the bot's live card, its report, its prompts in this chat), the
// "@bot" links of sent messages. docs/features.md "Message a bot directly".
#include "session/agent_view.hpp"

#include "app/editor_app.hpp"
#include "core/files.hpp"
#include "core/ui_kit.hpp"
#include "engine/engine.hpp"
#include "flow/flow_center.hpp"
#include "session/attachments.hpp"
#include "session/mention_picker.hpp"
#include "session/sessions.hpp"
#include "team/team.hpp"

#include <filesystem>
#include <format>
#include <optional>
#include <string>
#include <system_error>
#include <vector>

namespace ed::session {

std::vector<BotRef> AgentView::direct_bots() const {
	std::vector<BotRef> out;
	for (const team::Teammate& t : app_.team().members())
		if (t.enabled && !t.orchestrator && !t.id.empty()) out.push_back({ t.id, t.name });
	return out;
}

bool AgentView::direct_message(const std::string& text) const { return parse_direct(text, direct_bots()).has_value(); }

void AgentView::wire_direct() {
	if (mentions_) {
		mentions_->bots = [this] {
			std::vector<MentionPicker::Bot> out;
			for (const team::Teammate& t : app_.team().members()) {
				if (!t.enabled || t.orchestrator || t.id.empty()) continue;
				MentionPicker::Bot b{ t.id, t.name, t.role, t.mascot, t.color, false };
				const std::string previous = app_.flows().direct_session(key_, t.id);
				b.continues = !previous.empty() && app_.sessions().session_view(previous) != nullptr;
				out.push_back(std::move(b));
			}
			return out;
		};
	}
	if (mentions_) {
		// the engines too ("@codex which one is faster?"); a bot of the same name is the bot
		mentions_->engines = [this] {
			std::vector<MentionPicker::Engine> out;
			for (const auto& e : engine::Registry::get().all()) {
				const bool here = book_.find(e->id()) != nullptr;
				if (!here && !e->available()) continue;
				out.push_back({ e->id(), engine::Registry::get().short_name(e->id()), here ? "runs this session" : "joins this session" });
			}
			if (book_.size() > 1) out.push_back({ "all", "Every engine", "their answers side by side" });
			return out;
		};
	}
	if (chat_) {
		chat_->on_open_bot = [this](const std::string& bot) { open_bot(bot); };
		chat_->on_send_review = [this](const std::string& id) {
			if (id.starts_with("merge:")) merge_fork(id.substr(6)); // a fork's "Merge into this chat" (agent_view_busy.cpp)
			else if (const size_t colon = id.find(':'); id.starts_with("wt-") && colon != std::string::npos)
				app_.flows().worktree_action(id.substr(colon + 1), id.substr(3, colon - 3)); // a run in a worktree (flow/flow_worktree.cpp): "wt-apply:<name>"
			else app_.flows().send_to_review(id);
		};
	}
}

void AgentView::open_bot(const std::string& bot) {
	const std::string key = app_.flows().direct_session(key_, bot);
	if (!key.empty()) {
		app_.sessions().open_session(key);
		return;
	}
	app_.status("No session of @{} from this chat (yet, or not since Odin started)", bot);
}

bool AgentView::send_direct(const std::string& text, const std::vector<ImageAttachment>& images, const std::vector<FileAttachment>& attached) {
	const std::optional<DirectMessage> m = parse_direct(text, direct_bots());
	if (!m) return false;
	std::string extra; // the context blocks (an element picked in the browser...): every bot's
	for (const ImageAttachment& a : attachments_)
		if (!a.context.empty()) extra += (extra.empty() ? "" : "\n\n") + a.context;
	const bool any_file = !images.empty() || !attached.empty() || !extra.empty();
	for (size_t i = 0; i < m->bots.size(); ++i) {
		if (!m->tasks[i].empty() || (any_file && m->bots.size() == 1)) continue;
		// "@frontend" alone (or a last bot with nothing after it): nothing to do yet (the composer keeps it)
		app_.status("Write the task for @{} (\"@{} fix the button\")", m->bots[i].id, m->bots[i].id);
		return true;
	}
	// a bot that asks first ("Ask before direct messages" in its form; off by default)
	std::string asking;
	for (const DirectTarget& t : m->bots)
		if (const team::Teammate* who = app_.team().find(t.id); who && who->ask_direct) asking += (asking.empty() ? "@" : ", @") + t.id;
	if (!asking.empty() && !confirm(app_.window(), "Send straight to the bot", std::format("Send this straight to {}, without {}?", asking, app_.team().who(session_->agent()).name)))
		return true;
	// what it attached, as files the bots read: the pictures written next to the session's other attachments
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
	std::string ids;
	for (const DirectTarget& t : m->bots) ids += (ids.empty() ? "" : ",") + t.id;
	// shown as sent to them (kept in this session's history), before their cards
	session_->add_local_user(text, images, attached, ids);
	FlowCenter::DirectSend send;
	send.session = key_;
	for (size_t i = 0; i < m->bots.size(); ++i) {
		FlowCenter::DirectSend::Item item;
		item.target = m->bots[i];
		item.task = m->tasks[i];
		if (!extra.empty()) item.task += (item.task.empty() ? "" : "\n\n") + extra;
		if (item.task.empty()) item.task = "See the attached files.";
		item.context = coordination_context(text, *m, m->bots[i].id);
		send.items.push_back(std::move(item));
	}
	send.files = std::move(files);
	std::vector<std::string> errors;
	const std::vector<std::string> started = app_.flows().direct(send, errors);
	if (!errors.empty()) {
		std::string why;
		for (const std::string& e : errors) why += (why.empty() ? "" : "; ") + e;
		session_->conversation().add_notice(std::format("Could not send it: {}", why), true);
	}
	attachments_.clear();
	attachment_refs_.clear();
	attached_files_.clear();
	show_attachments();
	Rtext_editor_set_text(composer_, "");
	composer_cleared();
	if (chat_) chat_->scroll_to_bottom();
	if (session_->on_changed) session_->on_changed();
	save_history();
	sync_record();
	show(); // the title, for a session whose first message this is
	focus_composer();
	if (!started.empty())
		app_.status("Sent straight to {} (not through {})", ids.find(',') == std::string::npos ? "@" + ids : std::to_string(started.size()) + " bots",
			app_.team().who(session_->agent()).name);
	return true;
}

} // namespace ed::session
