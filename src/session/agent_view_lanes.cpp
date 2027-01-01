// The engines a session runs on, at the same time (docs/plans/multi-engine-sessions.md M2; the pure part:
// session/lanes, session/session_history delta_handoff). The session is the editor's: one conversation, on
// screen, kept in its history. Each engine is a lane with an engine session of its own. The primary's
// AgentSession is session_ and its conversation the one on screen; another lane works in a conversation of
// its own, copied into that one as it goes, and is told what it missed before each of its turns.
#include "session/agent_view.hpp"

#include "app/editor_app.hpp"
#include "app/editor_bridge.hpp"
#include "editor/document_manager.hpp"
#include "core/files.hpp"
#include "core/log.hpp"
#include "core/process.hpp"
#include "core/raven.hpp"
#include "engine/engine.hpp"
#include "flow/flow_center.hpp"
#include "git/git.hpp"
#include "engine/skill_dirs.hpp"
#include "session/context_edit.hpp"
#include "session/context_editor.hpp"
#include "session/handoff.hpp"
#include "session/lanes.hpp"
#include "session/session_history.hpp"
#include "session/session_model.hpp"
#include "session/sessions.hpp"
#include "session/usage_limit.hpp"
#include "team/team.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <format>
#include <functional>
#include <memory>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace ed::session {

namespace {

using State = AgentSession::State;

bool working(const AgentSession& s) { return s.in_turn() || s.state() == State::Working || s.state() == State::Waiting; }

const char* state_word(State s) {
	switch (s) {
	case State::Idle: return "idle";
	case State::Starting: return "starting";
	case State::Working: return "working";
	case State::Waiting: return "waiting";
	case State::Exited: return "exited";
	}
	return "?";
}

std::string fresh_fanout() {
	static int n = 0;
	const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
	return std::format("f{}-{}", ms, ++n);
}

void say_why(std::string* error, std::string why) {
	if (error) *error = std::move(why);
}

uint64_t last_uid(const Conversation& c) { return uid_before(c.blocks(), c.size()); }

} // namespace

// ---------------------------------------------------------------------------
//  Which engines, which session
// ---------------------------------------------------------------------------

std::string AgentView::engine_name(const std::string& engine) const { return engine::Registry::get().engine(engine).name(); }

AgentView::LaneRun* AgentView::run_of(const std::string& engine) const {
	for (const auto& r : runs_)
		if (r->engine == engine) return r.get();
	return nullptr;
}

AgentView::LaneRun& AgentView::primary_run() const {
	for (const auto& r : runs_)
		if (!r->session) return *r;
	return *runs_.front(); // never: init_lanes made it
}

AgentSession* AgentView::lane_session(const std::string& engine) {
	LaneRun* r = run_of(engine);
	return r ? &session_of_run(*r) : nullptr;
}

const AgentSession* AgentView::lane_session(const std::string& engine) const {
	const LaneRun* r = run_of(engine);
	return r ? &session_of_run(*r) : nullptr;
}

AgentSession* AgentView::session_by_key(const std::string& key) {
	const auto [session, engine] = split_lane_key(key);
	if (session != key_) return nullptr;
	return engine.empty() ? session_.get() : lane_session(engine);
}

AgentSession* AgentView::session_by_writer(const std::string& writer_key) {
	for (AgentSession* s : all_sessions())
		if (s->writer_key() == writer_key) return s;
	return nullptr;
}

std::vector<AgentSession*> AgentView::all_sessions() const {
	std::vector<AgentSession*> out;
	if (session_) out.push_back(session_.get());
	for (const auto& r : runs_)
		if (r->session) out.push_back(r->session.get());
	return out;
}

bool AgentView::owns(const AgentSession* s) const {
	const std::vector<AgentSession*> all = all_sessions();
	return std::find(all.begin(), all.end(), s) != all.end();
}

std::vector<AgentView::LaneInfo> AgentView::lanes() const {
	std::vector<LaneInfo> out;
	const std::vector<Block>& blocks = session_->conversation().blocks();
	for (const LaneRecord& l : book_.all()) {
		const LaneRun* r = run_of(l.engine);
		if (!r) continue;
		const AgentSession& s = session_of_run(*r);
		LaneInfo i;
		i.engine = l.engine;
		i.name = engine_name(l.engine);
		i.model = s.model();
		i.mode = s.permission_mode();
		i.session_id = r->reseed ? std::string() : s.session_id();
		i.state = s.state();
		i.primary = !r->session;
		i.running = s.running();
		i.paused = i.primary ? pause_.has_value() : r->pause.has_value();
		i.stuck = stuck_ && stuck_engine_ == l.engine;
		i.queued = r->queue.size();
		i.pending = s.pending_approvals();
		i.cost_usd = s.conversation().last_turn().cost_usd;
		bool gone = false;
		const size_t at = position_after(blocks, r->seen, &gone);
		for (size_t b = gone ? blocks.size() : at; (b = skip_known(blocks, b, l.engine)) < blocks.size(); ++b) ++i.unseen;
		out.push_back(std::move(i));
	}
	return out;
}

// ---------------------------------------------------------------------------
//  Made, wired
// ---------------------------------------------------------------------------

void AgentView::init_lanes(const SessionRecord& record) {
	std::vector<LaneRecord> all = lanes_of(record);
	std::erase_if(all, [](const LaneRecord& l) { return !l.primary && engine::Registry::get().engine(l.engine).id() != l.engine; }); // an engine this Odin has not
	const std::string mark = text_mark(read_pinned_notes(files::config_dir(), key_));
	for (LaneRecord& l : all) {
		if (l.primary) l.engine = session_->engine_id(); // as it runs here
		if (record.lanes.empty()) l.notes = mark;        // from before notes were followed: told already
		auto run = std::make_unique<LaneRun>();
		run->engine = l.engine;
		runs_.push_back(std::move(run));
	}
	book_ = LaneBook(std::move(all));
	LaneRun* p = run_of(session_->engine_id());
	session_->set_seed([this, p] { return seed_lane(*p); });
	session_->set_delta([this, p](bool handed) { return delta_lane(*p, handed); });
	// the others get their sessions in start_lanes; until then none but the primary may be asked for
	std::erase_if(runs_, [&](const std::unique_ptr<LaneRun>& r) { return r.get() != p; });
}

void AgentView::start_lanes(const SessionRecord& record) {
	for (const LaneRecord& l : book_.all()) {
		if (l.primary) continue;
		auto run = std::make_unique<LaneRun>();
		run->engine = l.engine;
		make_lane_session(*run, l, record.agent);
		runs_.push_back(std::move(run));
		wire_lane(*runs_.back());
	}
}

void AgentView::make_lane_session(LaneRun& run, const LaneRecord& lane, const std::string& agent) {
	run.session = std::make_unique<AgentSession>(key_, session_->cwd(), lane.engine);
	AgentSession& s = *run.session;
	LaneRun* r = &run;
	s.set_writer_key(lane_key(key_, lane.engine));
	s.set_seed([this, r] { return seed_lane(*r); });
	s.set_delta([this, r](bool handed) { return delta_lane(*r, handed); });
	s.set_persona_first(true);
	s.set_extra_env(app_.bridge().claude_env(s.writer_key()));
	s.set_add_dirs(session_->add_dirs());
	s.set_modes(session_->modes()); // the session's Lean / Terse (agent_view_modes.cpp), before it resumes
	std::string id = lane.session_id;
	const engine::Engine& eng = engine::Registry::get().engine(lane.engine);
	if (!id.empty() && !files::is_remote(session_->cwd()) && eng.profile_of() && eng.profile_of()->kind == engine::EngineKind::Claude) {
		// Claude Code resumes only what it has a transcript of: a new session of it gets the conversation else
		std::error_code error;
		const fs::path transcript = eng.history().transcript(session_->cwd(), id);
		if ((transcript.empty() || !fs::exists(transcript, error)) && session::find_transcript(eng.history().root(), id).empty()) {
			log::info(std::format("sessions: {} has no transcript of {}: a new session continues it", eng.name(), id));
			if (SessionRecord* rec = host_.record(key_)) rec->past_ids.insert(id);
			if (LaneRecord* l = book_.find(lane.engine)) l->session_id.clear();
			id.clear();
		}
	}
	if (id.empty()) s.seed_next_fresh();
	else s.set_resume_id(id);
	if (!lane.model.empty()) s.set_model(lane.model);
	if (app_.config().ai_bypass_permissions && lane.mode != "plan" && !app_.sessions().is_draft(key_)) s.set_permission_mode("bypassPermissions");
	else if (!lane.mode.empty()) s.set_permission_mode(lane.mode);
	else if (const engine::EngineProfile* p = eng.profile_of(); p && !p->permission_mode.empty()) s.set_permission_mode(p->permission_mode);
	s.set_team(app_.team().agents_file(), agent);
	s.set_disallowed_tools(app_.team().benched_skill_rules()); // the skills out of the selected team
	apply_persona(s, agent);
}

void AgentView::wire_lane(LaneRun& run) {
	LaneRun* r = &run;
	AgentSession& s = *run.session;
	wire_engine_events(s, false);
	s.on_title = {}; // the session's name is the primary's to give
	s.on_changed = [this, r] { sync_lane(*r); };
	s.on_state = [this, r] {
		sync_lane(*r);
		if (const State st = session_of_run(*r).state(); st == State::Idle || st == State::Exited) save_history();
		check_stuck();
		update_header();
		if (ctx_editor_) ctx_editor_->sync();
		sync_record();
		update_activity();
		lanes_changed();
	};
	s.on_turn_finished = [this, r] {
		sync_lane(*r);
		flush_lane(*r);
		sync_record();
		save_history();
		refresh_changes();
		if (host_.attention) host_.attention(key_);
	};
	s.on_files_touched = [this, r] {
		session_->conversation().absorb_places(session_of_run(*r).conversation());
		app_.docs().reload_changed();
		app_.git().refresh();
		refresh_changes();
	};
	s.on_approval = [this, r] {
		sync_lane(*r); // its card first
		if (host_.attention) host_.attention(key_);
	};
	s.on_usage_limit = [this, r](const UsageLimit& limit) { pause_lane(*r, limit); };
}

void AgentView::after_change() {
	if (session_ && session_->on_changed) session_->on_changed();
}

void AgentView::sync_lane(LaneRun& run) {
	if (!run.session || lanes_gone_) return;
	if (run.mirror.sync(run.session->conversation(), session_->conversation(), run.engine, lane_key(key_, run.engine),
			engine::Registry::get().short_name(run.engine)))
		after_change();
}

void AgentView::lanes_changed() {
	if (lanes_gone_) return;
	update_lane_chips();
	update_placeholder();
	if (chat_) chat_->refresh(); // the cards' states
	for (size_t i = 0; i < lane_listeners_.size(); ++i) lane_listeners_[i]();
}

// ---------------------------------------------------------------------------
//  What each engine is told
// ---------------------------------------------------------------------------

std::vector<std::string> AgentView::working_but(const std::string& engine) const {
	std::vector<std::string> out;
	for (const auto& r : runs_)
		if (r->engine != engine && working(session_of_run(*r))) out.push_back(r->engine);
	return out;
}

void AgentView::lane_saw_all(LaneRun& run) {
	run.seen = run.handed = last_uid(session_->conversation());
	if (LaneRecord* l = book_.find(run.engine)) l->notes = text_mark(read_pinned_notes(files::config_dir(), key_));
}

// the conversation so far, the first message of a new engine session that continues it: after a resume that
// could not be, or an engine that joins
std::string AgentView::seed_lane(LaneRun& run) {
	const std::vector<Block>& blocks = session_->conversation().blocks();
	size_t next = 0;
	const std::vector<Block> range = seed_range(blocks, run.engine, run.session ? run.sending : 0, working_but(run.engine), next);
	run.seen = uid_before(blocks, next);
	const std::vector<Block> past = seed_blocks(range);
	if (past.empty()) return {};
	const std::string notes = read_pinned_notes(files::config_dir(), key_);
	if (LaneRecord* l = book_.find(run.engine)) l->notes = text_mark(notes);
	HandoffInfo info;
	info.from_engine = info.to_engine = engine_name(run.engine);
	// it has said nothing here yet and others have: it joins them
	std::string others;
	bool spoke = false;
	for (const Block& b : past) {
		if (b.origin.kind != Block::Origin::Kind::Engine) continue;
		if (b.origin.engine == run.engine) spoke = true;
		else if (const std::string n = engine_name(b.origin.engine); others.find(n) == std::string::npos) others += (others.empty() ? "" : ", ") + n;
	}
	// (nobody answered yet: the first of the others)
	if (others.empty())
		for (const LaneRecord& l : book_.all())
			if (l.engine != run.engine && others.empty()) others = engine_name(l.engine);
	if (!spoke && !others.empty() && book_.size() > 1) {
		info.from_engine = others;
		info.joined = true;
	}
	info.name = [this](const std::string& engine) { return engine_name(engine); };
	if (const SessionRecord* r = host_.record(key_)) info.title = r->title;
	info.cwd = files::generic(session_of_run(run).run_cwd());
	// the whole conversation kept as a file too (a very long one is referenced there, its latest part inline)
	std::error_code ec;
	const fs::path dir = files::config_dir() / "handoffs";
	fs::create_directories(dir, ec);
	const fs::path file = dir / std::format("{}-{}.md", static_cast<long long>(power::wall_now()), key_.substr(0, 12));
	files::write(file, handoff_transcript(past, info));
	std::string text = seed_handoff(range, info, files::generic(file)) + pinned_notes_section(notes);
	// (one at work on this very message, sent to both, is no reason to leave it)
	const auto sent = std::find_if(blocks.begin(), blocks.end(), [&](const Block& b) { return run.sending != 0 && b.uid == run.sending; });
	for (const std::string& engine : working_but(run.engine))
		if (sent == blocks.end() || std::find(sent->to.begin(), sent->to.end(), engine) == sent->to.end()) text += std::format("\n\n{} is still at work on what I asked it: do not do that too; the rest of its answer comes with a later message.", engine_name(engine));
	return handoff_wrap(info.from_engine, files::generic(file), text);
}

// what it has not seen since its last turn (nothing for a session on one engine)
std::string AgentView::delta_lane(LaneRun& run, bool handed) {
	const std::vector<Block>& blocks = session_->conversation().blocks();
	if (handed) run.seen = run.handed;
	bool gone = false;
	size_t from = position_after(blocks, run.seen, &gone);
	if (gone) from = blocks.size();
	DeltaOptions options;
	options.name = [this](const std::string& engine) { return engine_name(engine); };
	options.working = working_but(run.engine);
	options.history_file = files::generic(history_path_);
	for (const Queued& q : run.queue)
		if (q.block != 0) options.later.push_back(q.block);
	if (LaneRecord* l = book_.find(run.engine)) {
		const std::string notes = read_pinned_notes(files::config_dir(), key_);
		if (std::string mark = text_mark(notes); mark != l->notes) {
			options.notes = notes;
			l->notes = std::move(mark);
		}
	}
	Delta d = delta_handoff(blocks, from, run.engine, options);
	run.seen = uid_before(blocks, d.next);
	return std::move(d.text);
}

void AgentView::reseed_lanes(const std::function<std::string(const std::string& to_engine)>& handoff) {
	for (const auto& r : runs_) {
		if (!r->session) continue;
		r->reseed = handoff(engine_name(r->engine));
		lane_saw_all(*r);
		// a restart of the editor before its next turn must not resume the old context
		if (const std::string id = r->session->session_id(); !id.empty())
			if (SessionRecord* rec = host_.record(key_)) rec->past_ids.insert(id);
	}
	if (book_.size() > 1) sync_record();
}

void AgentView::reseed_lanes_from_summary() {
	if (book_.size() < 2) return;
	const std::vector<Block>& blocks = session_->conversation().blocks();
	HandoffInfo info;
	info.from_engine = engine_name(session_->engine_id());
	info.name = [this](const std::string& engine) { return engine_name(engine); };
	if (const SessionRecord* r = host_.record(key_)) info.title = r->title;
	info.cwd = files::generic(session_->cwd());
	std::error_code ec;
	const fs::path dir = files::config_dir() / "handoffs";
	fs::create_directories(dir, ec);
	const fs::path file = dir / std::format("{}-{}-fresh.md", static_cast<long long>(power::wall_now()), key_.substr(0, 12));
	files::write(file, handoff_transcript(blocks, info));
	const std::string notes = pinned_notes_section(read_pinned_notes(files::config_dir(), key_));
	reseed_lanes([&](const std::string& to) {
		info.to_engine = to;
		return handoff_wrap(info.from_engine, files::generic(file), handoff_prompt(blocks, info, files::generic(file), 16000) + notes);
	});
}

// a saved conversation is shown (or its newest part): where each engine is in it
void AgentView::lanes_loaded() {
	const std::vector<Block>& blocks = session_->conversation().blocks();
	for (const auto& r : runs_) {
		const LaneRecord* l = book_.find(r->engine);
		r->seen = uid_before(blocks, kept_position(blocks, l ? l->synced : -1));
	}
	app_.flows().lanes_shown(key_); // what its engines left in worktrees, when Odin closed meanwhile
}

void AgentView::record_lanes(SessionRecord& record) {
	if (transcript_pending_) return; // where each is in it is not known yet: the record's stays
	const std::vector<Block>& blocks = session_->conversation().blocks();
	for (const auto& r : runs_) {
		LaneRecord* l = book_.find(r->engine);
		if (!l) continue;
		const AgentSession& s = session_of_run(*r);
		l->model = s.model();
		l->mode = s.permission_mode();
		l->session_id = !r->session ? record.claude_id : r->reseed || s.moved() ? std::string() : s.session_id();
		if (s.moved() && !s.session_id().empty()) record.past_ids.insert(s.session_id()); // (it ends with its worktree)
		bool gone = false;
		size_t at = position_after(blocks, r->seen, &gone);
		at = gone ? blocks.size() : skip_known(blocks, at, r->engine);
		l->synced = at >= blocks.size() && book_.size() == 1 ? -1 : kept_count(blocks, at);
	}
	set_lanes(record, book_.all());
}

// ---------------------------------------------------------------------------
//  Added, removed, the primary
// ---------------------------------------------------------------------------

bool AgentView::add_lane(const std::string& engine, const std::string& model, const std::string& mode, std::string* error) {
	const engine::Engine& eng = engine::Registry::get().engine(engine);
	if (engine.empty() || eng.id() != engine) {
		say_why(error, std::format("No engine \"{}\"", engine));
		return false;
	}
	if (book_.find(engine)) {
		say_why(error, std::format("{} runs this session already", eng.name()));
		return false;
	}
	// in bypass when the session is; a mode of another engine's own is not carried
	std::string its_mode = mode;
	if (its_mode.empty() && session_->permission_mode() == "bypassPermissions") its_mode = "bypassPermissions";
	// (a session that only plans: the one that joins too, where its engine can)
	if (its_mode.empty() && session_->permission_mode() == "plan") {
		const engine::EngineProfile* p = eng.profile_of();
		if (engine == "claude" || (p && std::any_of(p->modes.begin(), p->modes.end(), [](const auto& m) { return m.first == "plan"; }))) its_mode = "plan";
	}
	// the one place a joining engine's model is chosen (kept in the record from here on; "" the engine's
	// default): the one asked for, else the bot's own for this engine
	const std::string its_model = model.empty() ? app_.team().model_for(session_->agent(), engine) : model;
	book_.add(engine, its_model, its_mode);
	auto run = std::make_unique<LaneRun>();
	run->engine = engine;
	make_lane_session(*run, *book_.find(engine), session_->agent());
	runs_.push_back(std::move(run));
	wire_lane(*runs_.back());
	// Odin's skills go with the session (idempotent; Claude Code has them with Odin's plugin)
	if (engine != "claude") run_async_slow([engine] { engine::publish_odin_skills(engine); });
	app_.sessions().apply_scope(key_); // the search scope's folders and workspace map, for its first turn
	log::breadcrumb("session", std::format("{} runs on {} too", key_.substr(0, 8), engine));
	sync_record();
	lanes_changed();
	return true;
}

bool AgentView::remove_lane(const std::string& engine, std::string* error) {
	if (!book_.find(engine)) {
		say_why(error, std::format("This session does not run on {}", engine));
		return false;
	}
	if (book_.size() < 2) {
		say_why(error, "The last engine of a session stays");
		return false;
	}
	if (transcript_pending_) {
		say_why(error, "The session is still loading");
		return false;
	}
	if (!run_of(engine)->session) {
		for (const LaneRecord& l : book_.all()) {
			if (l.primary) continue;
			make_primary(l.engine);
			break;
		}
	}
	LaneRun* run = run_of(engine);
	run->queue.clear(); // (a worktree made for it, or it works in: its changes wait on their card, flow/flow_lanes)
	run->session->force_stop({}); // the process and what it runs; its prompts expire on screen
	sync_lane(*run);
	if (SessionRecord* r = host_.record(key_))
		if (const std::string id = run->session->session_id(); !id.empty()) r->past_ids.insert(id);
	book_.remove(engine);
	std::erase_if(runs_, [&](const std::unique_ptr<LaneRun>& r) { return r.get() == run; });
	session_->conversation().add_notice(std::format("{} no longer runs this session: what it said stays.", engine_name(engine)));
	after_change();
	check_stuck();
	update_header();
	sync_record();
	lanes_changed();
	return true;
}

bool AgentView::make_primary(const std::string& engine, std::string* error) {
	LaneRun* to = run_of(engine);
	if (!to) {
		say_why(error, std::format("This session does not run on {}", engine));
		return false;
	}
	if (transcript_pending_) {
		wanted_primary_ = engine; // its conversation is on its way: right after
		return true;
	}
	wanted_primary_.clear();
	if (!to->session) return true;
	LaneRun* from = &primary_run();
	sync_lane(*to);
	nudge_pending_ = false;
	nudge_timer_.cancel();
	send_after_stop_ = false;
	queue_timer_.cancel();
	// the conversation on screen goes on in the other one's, block for block; the one that was there keeps
	// working in its own, copied from now on
	Conversation& next = to->session->conversation();
	Conversation& was = session_->conversation();
	next.adopt(was, from->engine, lane_key(key_, from->engine));
	next.take_hosted_tasks(was);
	from->mirror.known(was);
	from->session = std::move(session_);
	session_ = std::move(to->session);
	from->sending = 0;
	book_.make_primary(engine);
	wire_lane(*from);
	wire_primary();
	// a usage limit's pause stays with its engine
	limit_timer_.cancel();
	to->limit_timer.cancel();
	from->pause = std::move(pause_);
	pause_ = std::move(to->pause);
	to->pause.reset();
	std::swap(from->limit_attempt, limit_attempt_);
	resume_block_ = static_cast<size_t>(-1);
	arm_lane(*from);
	arm_limit_timer();
	stuck_ = {};
	stuck_engine_.clear();
	title_asked_ = true; // it has its name
	skill_index_at_ = -1.0;
	ctx_shown_.clear();
	tasks_revision_ = plan_revision_ = builds_revision_ = UINT32_MAX;
	if (SessionRecord* r = host_.record(key_)) {
		r->claude_id = session_->moved() ? std::string() : session_->session_id();
		r->transcript.clear();
		// its name stays: an engine's own title is of what it was told
		if (r->custom_title.empty() && !r->title.empty()) r->custom_title = r->title;
		refresh_title(*r);
	}
	const std::string name = engine_name(engine), before = engine_name(from->engine);
	session_->conversation().add_notice(working(*from->session)
			? std::format("{} answers from now on: your next message goes to it, with the conversation so far. {} finishes its turn.", name, before)
			: std::format("{} answers from now on: your next message goes to it, with the conversation so far. {} stays in the session.", name, before));
	const std::string shown = engine::Registry::get().short_name(engine);
	if (targets_.size() == 1 && targets_.front() == engine) targets_.clear();
	update_placeholder();
	if (chat_) {
		chat_->replace_conversation(&session_->conversation());
		chat_->set_placeholder(std::format("Ask {} to change something in {}", shown, session_->cwd().filename().string()));
	}
	log::breadcrumb("session", std::format("{} primary: {}", key_.substr(0, 8), engine));
	sync_record();
	after_change();
	check_stuck();
	update_queue();
	update_header();
	if (ctx_editor_) ctx_editor_->sync();
	lanes_changed();
	// what was typed for the one at work: the new primary's now, at once when it is free
	if (!queue_.empty() && !queue_restored_ && !pause_ && !working(*session_))
		post_ui([this, alive = std::weak_ptr<bool>(alive_)] {
			if (const auto a = alive.lock(); a && *a && !working(*session_)) flush_queue();
		});
	return true;
}

void AgentView::apply_wanted_primary() {
	if (!wanted_primary_.empty()) make_primary(std::exchange(wanted_primary_, {}));
}

void AgentView::continue_on(const std::string& engine_id) {
	if (engine::Registry::get().engine(engine_id).id() != engine_id) return;
	if (!book_.find(engine_id)) add_lane(engine_id);
	make_primary(engine_id);
	std::fprintf(stderr, "[test] session %s: continue on %s -> runs on %s%s\n", key_.c_str(), engine_id.c_str(), session_->engine_id().c_str(),
		wanted_primary_.empty() ? "" : " (once it is loaded)");
}

// ---------------------------------------------------------------------------
//  Messages to chosen engines
// ---------------------------------------------------------------------------

std::string AgentView::send_to_lanes(const std::vector<std::string>& engines, const std::string& text, const std::vector<ImageAttachment>& images,
	const std::vector<FileAttachment>& files, std::string* error, const std::string& by) {
	return send_lanes(engines, text, images, files, error, Where::Home, by);
}

std::string AgentView::send_lanes(const std::vector<std::string>& engines, const std::string& text, const std::vector<ImageAttachment>& images,
	const std::vector<FileAttachment>& files, std::string* error, Where where, const std::string& by) {
	std::vector<std::string> to;
	for (const std::string& e : engines) {
		if (!run_of(e)) {
			say_why(error, std::format("This session does not run on {}", e));
			return {};
		}
		if (std::find(to.begin(), to.end(), e) == to.end()) to.push_back(e);
	}
	if (to.empty() || (text.find_first_not_of(" \t\r\n") == std::string::npos && images.empty() && files.empty())) {
		say_why(error, to.empty() ? "No engine to send it to" : "Nothing to send");
		return {};
	}
	if (transcript_pending_) {
		say_why(error, "The session is still loading: send again in a moment");
		return {};
	}
	const std::string id = fresh_fanout();
	// shown once, whoever answers
	const size_t before = session_->conversation().size();
	session_->add_local_user(text, images, files, {});
	uint64_t uid = 0;
	for (size_t i = session_->conversation().size(); i-- > before;) {
		Block& b = session_->conversation().block(i);
		if (b.kind != Block::Kind::User) continue;
		b.to = to;
		b.fanout = id;
		if (!by.empty()) b.origin = { Block::Origin::Kind::Engine, by, {} };
		++b.revision;
		uid = b.uid;
		break;
	}
	bool sent = false;
	for (const std::string& e : to) {
		LaneRun* run = run_of(e);
		if (!run) continue;
		Queued q{ text, images, files, id, uid };
		q.stay = where == Where::Stay;
		q.preparing = where == Where::Copies;
		if (q.preparing) {
			run->queue.push_back(std::move(q)); // sent once its worktree is there
			sent = true;
		} else sent = give_lane(*run, std::move(q)) || sent;
	}
	if (where == Where::Copies) make_copies(id, to, text);
	if (chat_) {
		chat_->refresh();
		chat_->scroll_to_bottom();
	}
	sync_record();
	lanes_changed();
	if (!sent) {
		say_why(error, "No engine could start");
		return {};
	}
	return id;
}

bool AgentView::give_lane(LaneRun& run, Queued message, bool next) {
	AgentSession& s = session_of_run(run);
	if (working(s) || (!next && !run.queue.empty() && run.queue.front().preparing)) {
		run.queue.push_back(std::move(message)); // at its turn's end
		return true;
	}
	if (!run.session && pause_) cancel_auto_resume(true);
	if (run.pause) {
		run.pause.reset(); // the user takes over
		run.limit_timer.cancel();
	}
	if (!message.copy.empty()) enter_copy(run, message);
	else if (!message.stay) leave_copy(run);
	if (run.session && run.reseed) {
		s.restart_fresh(std::move(*run.reseed));
		run.reseed.reset();
	}
	run.sending = message.block;
	run.resumed = false;
	const bool ok = s.send_unshown(message.text, message.images, message.files, message.fanout);
	sync_lane(run);
	return ok;
}

void AgentView::flush_lane(LaneRun& run) {
	if (run.queue.empty() || run.queue.front().preparing) return;
	const AgentSession& s = session_of_run(run);
	if (s.stopped_by_user()) {
		session_->conversation().add_notice(std::format("{} not sent to {}: you stopped it.",
			run.queue.size() == 1 ? std::string("The message waiting") : std::format("{} messages waiting", run.queue.size()), engine_name(run.engine)));
		run.queue.clear();
		after_change();
		return;
	}
	post_ui([this, alive = std::weak_ptr<bool>(alive_), engine = run.engine] {
		const auto a = alive.lock();
		if (!a || !*a) return;
		LaneRun* r = run_of(engine);
		if (!r || r->queue.empty() || r->queue.front().preparing || r->pause || (!r->session && pause_) || working(session_of_run(*r))) return;
		Queued next = std::move(r->queue.front());
		r->queue.pop_front();
		give_lane(*r, std::move(next), true);
		sync_record();
		lanes_changed();
	});
}

// ---------------------------------------------------------------------------
//  Every engine together
// ---------------------------------------------------------------------------

AgentSession::State AgentView::lanes_state() const {
	State out = State::Idle;
	for (const auto& r : runs_) {
		if (!r->session) continue;
		const State st = r->session->state();
		if (st == State::Waiting || r->session->pending_approvals() > 0) return State::Waiting;
		if (st == State::Working) out = State::Working;
		else if (st == State::Starting && r->session->in_turn() && out == State::Idle) out = State::Starting;
	}
	return out;
}

AgentSession::State AgentView::state() const {
	const State own = session_->state(), others = lanes_state();
	for (const State s : { State::Waiting, State::Working, State::Starting })
		if (own == s || others == s) return s;
	if (preparing()) return State::Starting; // a worktree is being made for one of them
	return own;
}

size_t AgentView::pending_approvals() const {
	size_t n = 0;
	for (const AgentSession* s : all_sessions()) n += s->pending_approvals();
	return n;
}

bool AgentView::any_running() const {
	for (const AgentSession* s : all_sessions())
		if (s->running()) return true;
	return false;
}

bool AgentView::lanes_busy() const {
	for (const auto& r : runs_)
		if (r->session && !r->pause && (working(*r->session) || r->session->conversation().activity().active())) return true;
	return false;
}

bool AgentView::lanes_at_work() const {
	if (lanes_busy() || preparing()) return true;
	for (const auto& r : runs_) {
		if (!r->queue.empty()) return true;
		if (r->session && (r->session->pending_approvals() > 0 || (r->pause && r->pause->resume_at > 0))) return true;
	}
	return false;
}

std::string AgentView::lanes_summary() const {
	std::string out;
	for (const auto& r : runs_) {
		if (!r->session) continue;
		const char* what = r->pause ? "paused"
			: r->session->state() == State::Waiting || r->session->pending_approvals() > 0 ? "needs you"
			: working(*r->session) ? "working"
								   : nullptr;
		if (what) out += (out.empty() ? "" : " \xC2\xB7 ") + engine::Registry::get().short_name(r->engine) + " " + what;
	}
	return out;
}

void AgentView::interrupt_lanes() {
	drop_preparing("you stopped it");
	for (AgentSession* s : all_sessions())
		if (working(*s)) s->interrupt();
}

void AgentView::stop_lanes() {
	drop_preparing("you stopped it");
	for (AgentSession* s : all_sessions()) s->stop();
}

void AgentView::force_stop_lanes() {
	for (const auto& r : runs_) {
		r->queue.clear();
		r->pause.reset();
		r->limit_timer.cancel();
		if (r->session) r->session->force_stop(std::format("{} stopped by you", engine_name(r->engine)));
	}
	lanes_changed();
}

void AgentView::settle_lanes() {
	lanes_gone_ = true;
	for (const auto& r : runs_) {
		r->limit_timer.cancel();
		if (!r->session) continue;
		r->session->conversation().settle();
		r->mirror.sync(r->session->conversation(), session_->conversation(), r->engine, lane_key(key_, r->engine), {});
	}
}

void AgentView::apply_bypass(bool on) {
	for (AgentSession* s : all_sessions()) {
		const std::string cur = s->permission_mode();
		if (on) {
			// a routine's draft keeps its mode: its prompts are answered by the editor (session/approvals), so its edits stay denied
			if (!app_.sessions().is_draft(key_) && cur != "plan" && cur != "bypassPermissions") {
				s->set_permission_mode("bypassPermissions");
				sync_record();
			}
			app_.sessions().approvals().resolve_pending(*s);
		} else if (cur == "bypassPermissions") {
			const engine::EngineProfile* p = engine::Registry::get().engine(s->engine_id()).profile_of();
			s->set_permission_mode(p && !p->permission_mode.empty() ? p->permission_mode
																	: (s->engine_id() == "claude" ? std::string("default") : std::string("manual")));
			sync_record();
		}
	}
}

void AgentView::apply_engine_scope(const std::vector<std::string>& add_dirs, const std::string& system_prompt) {
	for (AgentSession* s : all_sessions()) {
		s->set_add_dirs(add_dirs);
		s->set_system_prompt(system_prompt);
	}
}

// ---------------------------------------------------------------------------
//  Stuck, restarted, limited: an engine that is not the primary
// ---------------------------------------------------------------------------

void AgentView::check_lanes_stuck(Stuck& now, std::string& which, bool& turn) {
	for (const auto& r : runs_) {
		if (!r->session) continue;
		if (r->session->steer_expired(power::wall_now(), 8.0)) continue;
		const Stuck s = stuck_of(*r->session, r->pause.has_value(), turn);
		if (!s || now) continue;
		now = s;
		now.text = engine_name(r->engine) + ": " + now.text;
		which = r->engine;
	}
}

void AgentView::restart_lane(const std::string& engine) {
	LaneRun* run = run_of(engine);
	if (!run || !run->session) return;
	AgentSession& s = *run->session;
	const engine::EngineProfile* p = engine::Registry::get().engine(engine).profile_of();
	std::string handoff;
	if (!(p && p->kind == engine::EngineKind::Claude) && !session_->conversation().blocks().empty()) {
		handoff = engine_handoff(engine);
		run->handed = last_uid(session_->conversation());
	}
	const bool ok = s.restart(std::move(handoff));
	sync_lane(*run);
	stuck_ = {};
	stuck_engine_.clear();
	stuck_dismissed_ = StuckKind::None;
	update_stuck_banner();
	update_header();
	if (!ok) app_.status("Cannot restart {} (Settings \xE2\x80\xBA AI \xE2\x80\xBA Engines)", engine_name(engine));
	else app_.status("Restarted {} in {}", engine_name(engine), display_name());
	if (ok) flush_lane(*run);
}

void AgentView::pause_lane(LaneRun& run, const UsageLimit& limit) {
	if (!run.session) return;
	if (run.pause) {
		if (limit.exact && !run.pause->limit.exact && limit.resets_at > 0) run.pause->limit = limit;
		return;
	}
	constexpr int kMaxAttempts = 8;
	const int64_t now = static_cast<int64_t>(power::wall_now());
	run.limit_attempt = run.resumed ? run.limit_attempt + 1 : 0;
	LimitPause p;
	p.limit = limit;
	p.since = now;
	p.attempt = run.limit_attempt;
	p.interrupted = run.session->running_tasks();
	p.last_request = run.session->last_request();
	p.auto_resume = app_.config().ai_auto_resume && !run.session->stopped_by_user() && run.limit_attempt < kMaxAttempts;
	if (p.auto_resume) {
		const uint32_t seed = static_cast<uint32_t>(std::hash<std::string>{}(lane_key(key_, run.engine)) ^ static_cast<size_t>(now));
		if (const auto quick = resume_override()) p.resume_at = now + *quick;
		else p.resume_at = resume_time(limit, now, run.limit_attempt, seed);
	}
	std::string note = std::format("\xE2\x8F\xB8 {}: {} reached", engine_name(run.engine), describe_kind(limit.kind));
	if (limit.resets_at > 0) note += " \xC2\xB7 resets " + clock_label(limit.resets_at, now);
	note += p.resume_at > 0 ? " \xC2\xB7 resumes automatically at " + clock_label(p.resume_at, now) : std::string(" \xC2\xB7 send it a message to go on");
	run.pause = std::move(p);
	session_->conversation().add_notice(note);
	arm_lane(run);
	after_change();
	lanes_changed();
	if (host_.attention) host_.attention(key_);
}

void AgentView::arm_lane(LaneRun& run) {
	run.limit_timer.cancel();
	if (!run.pause || run.pause->resume_at <= 0) return;
	double wait = static_cast<double>(run.pause->resume_at) - power::wall_now();
	if (!power::has_wake_events()) wait = std::min(wait, 900.0); // a timer may not count the time asleep
	LaneRun* r = &run;
	run.limit_timer.start(std::max(0.25, wait), false, [this, r, alive = std::weak_ptr<bool>(alive_)] {
		if (const auto a = alive.lock(); !a || !*a || !r->pause || r->pause->resume_at <= 0) return;
		if (power::wall_now() + 0.5 < static_cast<double>(r->pause->resume_at)) arm_lane(*r);
		else resume_lane(*r);
	});
}

void AgentView::resume_lane(LaneRun& run) {
	if (!run.pause || !run.session) return;
	if (run.session->stopped_by_user()) {
		run.pause->resume_at = 0; // stopped by the user meanwhile: it waits for them
		return;
	}
	const std::string& base = run.pause->custom.empty() ? app_.config().ai_resume_message : run.pause->custom;
	const std::string message = resume_message(base, run.pause->interrupted, run.pause->last_request);
	run.pause.reset();
	const int attempt = run.limit_attempt;
	if (send_lanes({ run.engine }, message, {}, {}, nullptr, Where::Stay).empty()) return; // (where it was: its worktree, its engine session)
	run.resumed = true;
	run.limit_attempt = attempt;
}

void AgentView::wake_lanes() {
	for (const auto& r : runs_)
		if (r->pause && r->pause->resume_at > 0) arm_lane(*r);
}

// ---------------------------------------------------------------------------
//  Tests (EDITOR_RUN lane:<what>)
// ---------------------------------------------------------------------------

void AgentView::test_lane(const std::string& what) {
	if (test_fanout(what)) return; // cards, card:, type:, typeall:, target:, menu... (agent_view_fanout.cpp)
	std::string error;
	if (what.starts_with("add:")) {
		const bool ok = add_lane(what.substr(4), {}, {}, &error);
		std::fprintf(stderr, "lane:add %s ok=%d %s\n", what.c_str() + 4, ok ? 1 : 0, error.c_str());
	} else if (what.starts_with("primary:")) {
		const bool ok = make_primary(what.substr(8), &error);
		std::fprintf(stderr, "lane:primary %s ok=%d now=%s %s\n", what.c_str() + 8, ok ? 1 : 0, session_->engine_id().c_str(), error.c_str());
	} else if (what.starts_with("remove:")) {
		const bool ok = remove_lane(what.substr(7), &error);
		std::fprintf(stderr, "lane:remove %s ok=%d %s\n", what.c_str() + 7, ok ? 1 : 0, error.c_str());
	} else if (what.starts_with("send:")) { // send:<e1+e2>:<text>
		const std::string rest = what.substr(5);
		const size_t colon = rest.find(':');
		std::vector<std::string> unknown;
		const std::vector<std::string> to = pick_lanes(rest.substr(0, colon), book_, &unknown);
		const std::string id = colon == std::string::npos ? std::string() : send_to_lanes(to, rest.substr(colon + 1), {}, {}, &error);
		std::fprintf(stderr, "lane:send %s id=%s unknown=%zu %s\n", rest.substr(0, colon).c_str(), id.c_str(), unknown.size(), error.c_str());
	} else if (what.starts_with("fanout:")) { // fanout:<e1+e2>:<auto|same|worktrees>:<text>
		const std::string rest = what.substr(7);
		const size_t a = rest.find(':'), b = a == std::string::npos ? a : rest.find(':', a + 1);
		if (b == std::string::npos) return;
		const std::string how = rest.substr(a + 1, b - a - 1), text = rest.substr(b + 1);
		const std::vector<std::string> to = pick_lanes(rest.substr(0, a), book_);
		const LaneFolders folders = how == "same" ? LaneFolders::Same : how == "worktrees" ? LaneFolders::Worktrees : LaneFolders::Auto;
		const bool copies = fan_out_folders(to, text) == LaneFolders::Worktrees;
		const std::string id = fan_out(to, text, {}, {}, folders, &error);
		std::fprintf(stderr, "lane:fanout id=%s auto=%s %s\n", id.c_str(), copies ? "worktrees" : "same", error.c_str());
	} else if (what == "dump") {
		const std::vector<LaneInfo> all = lanes();
		std::fprintf(stderr, "lane:dump key=%s lanes=%zu state=%s pending=%zu blocks=%zu\n", key_.c_str(), all.size(), state_word(state()), pending_approvals(),
			session_->conversation().size());
		for (const LaneInfo& l : all)
			std::fprintf(stderr, "lane:folder %s %s\n", l.engine.c_str(), files::generic(lane_session(l.engine)->run_cwd()).c_str());
		for (const LaneInfo& l : all)
			std::fprintf(stderr, "lane:lane %s primary=%d state=%s running=%d pid=%lld mode=%s model=%s id=%s unseen=%lld queued=%zu pending=%zu paused=%d stuck=%d\n",
				l.engine.c_str(), l.primary ? 1 : 0, state_word(l.state), l.running ? 1 : 0, lane_session(l.engine)->pid(), l.mode.c_str(), l.model.c_str(),
				l.session_id.c_str(), static_cast<long long>(l.unseen), l.queued, l.pending, l.paused ? 1 : 0, l.stuck ? 1 : 0);
		for (const Block& b : session_->conversation().blocks()) {
			std::string to, head = b.kind == Block::Kind::Tool ? b.tool_name + " " + b.tool_arg : b.kind == Block::Kind::Approval ? "asks " + b.tool_name : b.text;
			for (const std::string& t : b.to) to += (to.empty() ? "" : "+") + t;
			for (char& c : head)
				if (c == '\n') c = ' ';
			const char* who = b.origin.kind == Block::Origin::Kind::User ? "user"
				: b.origin.kind == Block::Origin::Kind::Editor           ? "editor"
				: b.origin.kind == Block::Origin::Kind::Unknown          ? "?"
																		 : b.origin.engine.c_str();
			std::fprintf(stderr, "lane:block %d by=%s model=%s to=%s fanout=%s answer=%d | %s\n", static_cast<int>(b.kind), who, b.origin.model.c_str(), to.c_str(),
				b.fanout.c_str(), static_cast<int>(b.answer), head.substr(0, 90).c_str());
		}
	}
}

} // namespace ed::session
