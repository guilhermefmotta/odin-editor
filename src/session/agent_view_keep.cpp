// What a session tab keeps when it is closed (docs/plans/multitasking.md M1): a bot at work goes on out of
// the panes (Sessions::tab_closing), the composer's text and the queued messages come back when its view is
// built again (session/view_state), the sidebar's TEAM & BOTS rows follow the session in front.
#include "session/agent_view.hpp"

#include "app/editor_app.hpp"
#include "core/files.hpp"
#include "core/raven.hpp"
#include "session/sessions.hpp"
#include "session/view_state.hpp"

#include <optional>
#include <string>

namespace ed::session {

bool AgentView::keeps_running() const {
	if (!session_) return false;
	if (lanes_at_work()) return true; // another of its engines
	const AgentSession::State st = session_->state();
	if (st == AgentSession::State::Working || st == AgentSession::State::Waiting) return true;
	if (session_->in_turn() || session_->pending_approvals() > 0) return true;
	if (busy()) return true;                  // background tasks of its own
	if (!queue_.empty()) return true;         // messages waiting for the turn's end
	return pause_ && pause_->resume_at > 0;   // a usage limit it resumes from by itself
}

void AgentView::save_view_state() const {
	ViewState state;
	if (composer_ != R_INVALID_ID && Ris_initialized() && Rwidget_is_valid(composer_)) {
		if (const char* raw = Rtext_editor_get_text(composer_)) state.draft = raw;
	}
	for (const Queued& q : queue_)
		if (q.text.find_first_not_of(" \t\r\n") != std::string::npos) state.queued.push_back(q.text);
	state.place = chat_place(); // where its chat was (M6)
	ed::session::save_view_state(view_state_file(files::config_dir(), key_), state);
}

bool AgentView::restore_view_state() {
	const std::optional<ViewState> state = take_view_state(view_state_file(files::config_dir(), key_));
	if (!state) return false;
	if (!state->place.empty()) set_chat_place(state->place); // once its saved conversation is shown
	if (state->draft.find_first_not_of(" \t\r\n") != std::string::npos) set_composer_text(state->draft);
	// the queued messages are queued again, each its own turn (docs/plans/multitasking.md B4): never sent by
	// themselves after a restart (the turn they waited for is gone): the chip's Send / Edit / Cancel
	if (!state->queued.empty()) {
		for (const std::string& q : state->queued) queue_.push_back({ q, {}, {} });
		queue_restored_ = true;
		update_queue();
		app_.status("{} message{} queued before {} closed: kept, not sent (the chip above the composer)", state->queued.size(),
			state->queued.size() == 1 ? "" : "s", display_name());
	}
	return true;
}

ViewPlace AgentView::chat_place() const {
	if (pending_place_) return *pending_place_; // not put back yet: still what it was
	return chat_ ? chat_->place() : ViewPlace{};
}

void AgentView::set_chat_place(const ViewPlace& place) {
	pending_place_ = place;
	if (!transcript_pending_) apply_pending_place();
}

void AgentView::apply_pending_place() {
	if (!pending_place_ || !chat_) return;
	const ViewPlace place = std::move(*pending_place_);
	pending_place_.reset();
	chat_->restore_place(place);
	update_bottom_button();
}

void AgentView::refresh_presence() { update_presence(Activity::now()); }

} // namespace ed::session
