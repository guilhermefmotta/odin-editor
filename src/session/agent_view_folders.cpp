// Where the engines of one message work (docs/engines.md "Several engines at once"; the default: session/lanes
// default_folders). Told to edit, each gets a git worktree of its own, made from the session's folder as it is
// (flow/worktrees), and its changes come back as a card: compare, apply, undo, discard (flow/flow_lanes).
//
// An engine is in a worktree for one message. Going there and coming back both start a new engine session
// seeded with the session's conversation (AgentSession::move_to): no engine is asked to resume a session of another
// folder, so nothing is lost whatever it does with those. Odin closed in the middle: the session opens in its own
// folder, the same way.
#include "session/agent_view.hpp"

#include "app/editor_app.hpp"
#include "core/config.hpp"
#include "core/files.hpp"
#include "flow/flow_center.hpp"
#include "session/lanes.hpp"
#include "session/session_model.hpp"

#include <algorithm>
#include <format>
#include <string>
#include <utility>
#include <vector>

namespace ed::session {

namespace {

using State = AgentSession::State;

std::string joined(const std::vector<std::string>& names) {
	std::string out;
	for (size_t i = 0; i < names.size(); ++i) out += (i == 0 ? "" : i + 1 == names.size() ? " and " : ", ") + names[i];
	return out;
}

} // namespace

bool AgentView::can_give_worktrees(std::string* why) const {
	const fs::path& cwd = session_->cwd();
	const char* no = files::is_remote(cwd) ? "its folder is on another machine"
		: !FlowCenter::can_isolate(files::generic(cwd)) ? "its folder is not a git repository"
														 : nullptr;
	if (no && why) *why = no;
	return !no;
}

LaneFolders AgentView::fan_out_folders(const std::vector<std::string>& engines, const std::string& text) const {
	FolderFacts f;
	f.lanes = engines.size();
	f.git = can_give_worktrees();
	f.setting = app_.config().agents_worktree;
	f.plan = !engines.empty() && std::all_of(engines.begin(), engines.end(), [&](const std::string& e) {
		const AgentSession* s = lane_session(e);
		return s && s->permission_mode() == "plan";
	});
	return default_folders(f, text);
}

std::string AgentView::fan_out(const std::vector<std::string>& engines, const std::string& text, const std::vector<ImageAttachment>& images,
	const std::vector<FileAttachment>& files, LaneFolders folders, std::string* error, const std::string& by) {
	std::vector<std::string> to;
	for (const std::string& e : engines)
		if (std::find(to.begin(), to.end(), e) == to.end()) to.push_back(e);
	std::string why;
	const bool can = can_give_worktrees(&why);
	// (Auto on a folder without git: said when they would have had one)
	bool wanted = folders == LaneFolders::Worktrees;
	if (folders == LaneFolders::Auto) {
		wanted = fan_out_folders(to, text) == LaneFolders::Worktrees;
		if (!can && to.size() > 1 && app_.config().agents_worktree != "never") wanted = told_to_edit(text);
	}
	const std::string id = send_lanes(to, text, images, files, error, wanted && can ? Where::Copies : Where::Home, by);
	if (!id.empty() && wanted && !can) {
		session_->conversation().add_notice(std::format("No worktree of their own for this session's engines: {}. They work in the same folder; what two of them write in "
														"one file is merged, or the second one waits.",
			why));
		after_change();
	}
	return id;
}

bool AgentView::preparing() const {
	return std::any_of(runs_.begin(), runs_.end(), [](const auto& r) {
		return std::any_of(r->queue.begin(), r->queue.end(), [](const Queued& q) { return q.preparing; });
	});
}

bool AgentView::holds_copy(const std::string& name) const {
	return std::any_of(runs_.begin(), runs_.end(), [&](const auto& r) {
		return r->copy == name || std::any_of(r->queue.begin(), r->queue.end(), [&](const Queued& q) { return q.copy == name; });
	});
}

void AgentView::make_copies(const std::string& fanout, const std::vector<std::string>& engines, const std::string& text) {
	app_.flows().lane_copies(key_, files::generic(session_->cwd()), fanout, engines, text,
		[this, alive = std::weak_ptr<bool>(alive_), fanout](const std::vector<FlowCenter::LaneCopy>& copies, const std::string& error) {
			const auto a = alive.lock();
			if (!a || !*a) return; // (nobody holds them: flow/flow_lanes puts them away)
			std::vector<std::string> names;
			std::vector<LaneRun*> ready;
			for (const auto& r : runs_) {
				const auto q = std::find_if(r->queue.begin(), r->queue.end(), [&](const Queued& x) { return x.fanout == fanout && x.preparing; });
				if (q == r->queue.end()) continue; // stopped, or it left, meanwhile
				q->preparing = false;
				for (const FlowCenter::LaneCopy& c : copies) {
					if (c.engine != r->engine) continue;
					q->copy = c.name;
					q->folder = c.folder;
					q->top = c.top;
					q->repo = c.repo;
				}
				names.push_back(engine_name(r->engine));
				ready.push_back(r.get());
			}
			if (!ready.empty()) {
				Conversation& conv = session_->conversation();
				if (!error.empty())
					conv.add_notice(std::format("No worktree could be made ({}): {} work{} in the session's folder.", error, joined(names), names.size() == 1 ? "s" : ""));
				else
					conv.add_notice(std::format("{} work{} in {} of your folder as it is now: nothing in it changes until you apply {}.", joined(names),
						names.size() == 1 ? "s" : "", names.size() == 1 ? "a copy" : "a copy each", names.size() == 1 ? "its changes" : "one"));
				if (!copies.empty() && !copies.front().note.empty()) conv.add_notice(copies.front().note);
			}
			for (LaneRun* r : ready) {
				if (r->queue.empty() || r->queue.front().fanout != fanout || session_of_run(*r).in_turn()) continue; // at its turn's end
				Queued q = std::move(r->queue.front());
				r->queue.pop_front();
				give_lane(*r, std::move(q), true);
			}
			after_change();
			sync_record();
			lanes_changed();
		});
}

void AgentView::enter_copy(LaneRun& run, const Queued& message) {
	AgentSession& s = session_of_run(run);
	const std::string old = s.move_to(fs::path(message.folder), fs::path(message.top), fs::path(message.repo));
	run.copy = message.copy;
	if (SessionRecord* r = host_.record(key_); r && !old.empty()) r->past_ids.insert(old);
	s.set_note("worktree",
		std::format("For this message you work in {}: a git worktree of your own, a copy of {} as it is now, uncommitted changes included. Read and edit files there only, "
					"never in {} itself: other engines do the same task in copies of theirs, and the user compares the results and applies the one they want. "
					"Do not commit, push or switch branches.",
			message.folder, files::generic(s.cwd()), message.repo));
	sync_record();
}

void AgentView::leave_copy(LaneRun& run) {
	if (run.copy.empty()) return;
	AgentSession& s = session_of_run(run);
	const std::string old = s.move_to({});
	run.copy.clear();
	if (SessionRecord* r = host_.record(key_); r && !old.empty()) r->past_ids.insert(old);
	sync_lane(run);
	sync_record();
	save_history();
	lanes_changed();
}

void AgentView::leave_copies() {
	for (const auto& r : runs_) {
		if (r->copy.empty()) continue;
		const AgentSession& s = session_of_run(*r);
		const State st = s.state();
		const std::optional<LimitPause>& pause = r->session ? r->pause : pause_;
		if (s.in_turn() || (st != State::Idle && st != State::Exited) || s.pending_approvals() > 0 || s.conversation().activity().active()) continue;
		if (pause && pause->resume_at > 0) continue;           // it goes on there once its limit resets
		if (!r->session && nudge_pending_) continue;            // told to go on in a moment
		leave_copy(*r);
	}
}

void AgentView::drop_preparing(const std::string& why) {
	bool any = false;
	for (const auto& r : runs_) {
		if (std::erase_if(r->queue, [](const Queued& q) { return q.preparing; }) == 0) continue;
		session_->conversation().add_notice(std::format("Not sent to {}: {}.", engine_name(r->engine), why));
		any = true;
	}
	if (!any) return;
	after_change();
	lanes_changed();
}

void AgentView::note_lanes(const std::string& key, const std::string& text) {
	for (AgentSession* s : all_sessions()) s->set_note(key, text);
}

} // namespace ed::session
