#include "workspace/claims_center.hpp"

#include "app/editor_app.hpp"
#include "core/config.hpp"
#include "core/file_lock.hpp"
#include "core/files.hpp"
#include "core/log.hpp"
#include "core/path_key.hpp"
#include "core/process.hpp"
#include "engine/engine.hpp"
#include "flow/flow_center.hpp"
#include "flow/orchestrator.hpp"
#include "session/agent_session.hpp"
#include "session/agent_view.hpp"
#include "session/session_model.hpp"
#include "session/sessions.hpp"
#include "session/usage_limit.hpp"
#include "team/team.hpp"
#include "workspace/claims_tools.hpp"
#include "workspace/change_ledger.hpp"
#include "workspace/conflict_resolver.hpp"
#include "workspace/conflict_sheet.hpp"
#include "workspace/workspace_changes.hpp"
#include "workspace/workspaces_panel.hpp"
#include "core/toast.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <format>
#include <iterator>

namespace ed {

namespace {

int64_t now_ms() {
	return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

bool alive_pid(int64_t pid) { return process_alive(static_cast<long long>(pid)); }

const claims::Alive& alive_fn() {
	static const claims::Alive fn = [](int64_t pid) { return alive_pid(pid); };
	return fn;
}

bool edit_tool(std::string_view name) { return session::is_edit_tool(name); }

// an MCP tool's answer
Json text_reply(const std::string& t, bool error = false) { return Json::object({ { "result", Json::object({ { "text", t }, { "is_error", error } }) } }); }

constexpr int64_t kStartGraceMs = 30'000; // a bot just started counts in its folder this long before its turn shows
constexpr int64_t kHeartbeatMs = 30'000;
constexpr int64_t kLandingMaxMs = 5'000; // another engine's write under way: waited for at most this long (it may wait for an answer itself)

} // namespace

ClaimsCenter::ClaimsCenter(EditorApp& app) : Module(app), pid_(FileLock::this_pid()) {}

ClaimsCenter::~ClaimsCenter() { *alive_ = false; }

std::filesystem::path ClaimsCenter::dir() const { return files::config_dir() / "claims"; }

void ClaimsCenter::init() {
	std::weak_ptr<bool> alive = alive_;
	session::AgentSession::set_tool_gate([this, alive](session::AgentSession& s, const std::string& tool, const Json& input, const std::string& tool_use_id,
											 std::function<void(session::AgentSession::GateAnswer)> answer) {
		const auto a = alive.lock();
		if (!a || !*a) return answer({});
		gate(s, tool, input, tool_use_id, [answer](int kind, std::string why) {
			session::AgentSession::GateAnswer out;
			out.kind = kind == 1 ? session::AgentSession::GateAnswer::Kind::Ask
				: kind == 2      ? session::AgentSession::GateAnswer::Kind::Deny
								 : session::AgentSession::GateAnswer::Kind::Go;
			out.why = std::move(why);
			answer(std::move(out));
		});
	});
	session::AgentSession::add_event_listener([this, alive](const session::AgentSession& s, const engine::Event& e) {
		if (const auto a = alive.lock(); a && *a) on_event(s, e);
	});
	sweep_timer_.start(2.0, true, [this] { sweep(); });
}

void ClaimsCenter::shutdown() {
	*alive_ = false;
	session::AgentSession::set_tool_gate({});
	hold_timer_.cancel();
	sweep_timer_.cancel();
	seen_timer_.cancel();
	notify_timer_.cancel();
	// held edits go on (the engines are stopping anyway); this window's claims and runners go
	for (Hold& h : holds_)
		if (h.go) h.go(false);
	holds_.clear();
	std::vector<std::string> sessions;
	for (const auto& [s, unused] : claimed_) sessions.push_back(s);
	for (const auto& [s, unused] : running_) sessions.push_back(s);
	for (const std::string& s : sessions) release(s);
	for (const auto& [session, anchor] : std::map<std::string, std::string>(running_))
		update(anchor, [&](claims::Table& t) { return claims::stop(t, session); });
	running_.clear();
}

// ---------------------------------------------------------------------------
//  The tables
// ---------------------------------------------------------------------------

std::string ClaimsCenter::anchor_of_folder(const std::string& folder) {
	if (folder.empty()) return {};
	const std::string key = pathkey::key(folder);
	if (const auto it = anchors_.find(key); it != anchors_.end()) return it->second;
	const fs::path root = session::find_repo_root(fs::path(folder));
	std::string anchor = pathkey::normal(files::generic(root.empty() ? fs::path(folder) : root));
	anchors_[key] = anchor;
	return anchor;
}

std::string ClaimsCenter::anchor_of_file(const std::string& path) {
	const fs::path p(path);
	return anchor_of_folder(files::generic(p.parent_path()));
}

claims::Table ClaimsCenter::read(const std::string& anchor) {
	claims::Table t;
	if (anchor.empty()) return t;
	std::string text;
	if (files::read(dir() / (claims::file_name(anchor) + ".json"), text))
		if (auto parsed = claims::parse(text)) t = std::move(*parsed);
	t.folder = anchor;
	claims::prune(t, now_ms(), alive_fn());
	return t;
}

void ClaimsCenter::update(const std::string& anchor, const std::function<bool(claims::Table&)>& edit) {
	if (anchor.empty()) return;
	const fs::path base = dir() / claims::file_name(anchor);
	std::error_code error;
	fs::create_directories(dir(), error);
	// two windows (and their bots) write the same folder's table: read again under its lock, changed, written
	FileLock lock;
	const bool locked = lock.acquire_wait(fs::path(base.string() + ".lock"), 500);
	std::string text;
	claims::Table t;
	if (files::read(fs::path(base.string() + ".json"), text))
		if (auto parsed = claims::parse(text)) t = std::move(*parsed);
	t.folder = anchor;
	const size_t pruned = claims::prune(t, now_ms(), alive_fn());
	const bool edited = edit(t);
	if (edited || pruned > 0) {
		if (t.empty()) fs::remove(fs::path(base.string() + ".json"), error);
		else files::write(fs::path(base.string() + ".json"), claims::to_json(t).dump() + "\n");
		changed();
	}
	if (locked) lock.release();
}

std::vector<claims::Claim> ClaimsCenter::all() {
	std::vector<claims::Claim> out;
	std::error_code error;
	for (const auto& entry : fs::directory_iterator(dir(), error)) {
		if (entry.path().extension() != ".json") continue;
		std::string text;
		if (!files::read(entry.path(), text)) continue;
		auto t = claims::parse(text);
		if (!t) continue;
		claims::prune(*t, now_ms(), alive_fn());
		for (claims::Claim& c : t->claims) out.push_back(std::move(c));
	}
	std::sort(out.begin(), out.end(), [](const claims::Claim& a, const claims::Claim& b) { return a.path != b.path ? a.path < b.path : a.since < b.since; });
	return out;
}

void ClaimsCenter::changed() {
	notify_timer_.start(0.1, false, [this] {
		for (const auto& l : listeners_) l();
		app_.sessions().activity_changed(); // the Board's cards, the views that show a bot's line
	});
}

// ---------------------------------------------------------------------------
//  Who
// ---------------------------------------------------------------------------

ClaimsCenter::Who ClaimsCenter::who(const std::string& writer) const {
	Who w;
	const auto [key, engine] = session::split_lane_key(writer); // one engine of a session that runs on several
	const session::SessionRecord* rec = app_.sessions().find_record(key);
	w.bot = rec ? rec->agent : std::string();
	if (w.bot.empty())
		if (session::AgentView* v = app_.sessions().session_view(key)) w.bot = v->session().agent();
	const team::Teammate* t = w.bot.empty() ? nullptr : app_.team().find(w.bot);
	w.name = t && !t->name.empty() ? t->name : !w.bot.empty() ? w.bot : app_.team().maestro().name;
	if (!engine.empty()) w.name += " on " + engine::Registry::get().short_name(engine);
	w.workspace = app_.sessions().workspace_of_session(key);
	w.title = app_.sessions().session_title(key);
	// a bot's own run: a delegation, a direct @bot run, a flow step, a queued task, a routine (they run out of
	// the panes), a parallel fork; the user's sessions are the ones they talk to
	w.bot_run = app_.sessions().is_background(key) || app_.flows().orchestrator().delegation_of_session(key) != nullptr;
	return w;
}

std::string ClaimsCenter::clock(int64_t ms) const {
	const int64_t now = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
	return session::clock_label(ms / 1000, now);
}

std::string ClaimsCenter::tool_path(const session::AgentSession& s, const Json& input) const {
	std::string p = input["file_path"].as_string();
	if (p.empty()) p = input["notebook_path"].as_string();
	if (p.empty()) p = input["path"].as_string();
	if (p.empty()) return {};
	fs::path path(p);
	if (p.starts_with("~/")) path = files::home() / p.substr(2);
	if (path.is_relative()) path = s.run_cwd() / path;
	if (files::is_remote(path)) return {};
	return pathkey::normal(files::generic(path.lexically_normal()));
}

// ---------------------------------------------------------------------------
//  Claims
// ---------------------------------------------------------------------------

void ClaimsCenter::claim(const session::AgentSession& s, const std::string& path, const std::string& tool) {
	const std::string anchor = anchor_of_file(path);
	if (anchor.empty()) return;
	const Who w = who(s.writer_key());
	claims::Claim c;
	c.path = path;
	c.session = s.writer_key();
	c.bot = w.bot;
	c.name = w.name;
	c.workspace = w.workspace;
	c.tool = tool;
	c.pid = pid_;
	c.heartbeat = now_ms();
	update(anchor, [&](claims::Table& t) { return claims::claim(t, c); });
	claimed_[s.writer_key()].insert(anchor);
}

void ClaimsCenter::release(const std::string& session) {
	const auto it = claimed_.find(session);
	if (it != claimed_.end()) {
		const std::set<std::string> anchors = it->second;
		claimed_.erase(it);
		for (const std::string& a : anchors) update(a, [&](claims::Table& t) { return claims::release(t, session) > 0; });
	}
	std::erase_if(warned_, [&](const std::string& k) { return k.starts_with(session + '\n'); });
	std::erase_if(gated_ids_, [&](const std::string& k) { return k.starts_with(session + '\n'); });
	for (auto it = seen_.begin(); it != seen_.end();) it = it->second.session == session ? seen_.erase(it) : std::next(it);
	if (!holds_.empty()) pump_holds();
}

std::vector<claims::Claim> ClaimsCenter::others_on(const std::string& path, const std::string& except) {
	if (path.empty()) return {};
	return claims::holders(read(anchor_of_file(path)), path, except, now_ms(), alive_fn());
}

// Compare Writers (workspace/conflict_sheet) from an overlap warning: what the bots wrote so far
void ClaimsCenter::compare(const std::string& path) {
	const std::string ws = app_.workspaces().active_id();
	if (ConflictSheet::of(app_).open(path, ws)) return;
	app_.status("Nothing to compare yet in {}: only one bot has written it so far (Activity shows the conflict once both did).", claims::short_path(path));
}

void ClaimsCenter::warn(const session::AgentSession& s, const claims::Claim& other, const std::string& path) {
	const std::string tag = s.writer_key() + '\n' + path;
	if (!warned_.insert(tag).second) return;
	const std::string file = claims::short_path(path, anchor_of_file(path));
	const Who me = who(s.writer_key());
	const std::string other_title = app_.sessions().session_title(session::session_of(other.session));
	// this bot, at its next turn
	if (session::AgentSession* v = app_.sessions().engine_session(s.writer_key(), true))
		v->set_note("claims:" + path, claims::overlap_note(other, file, other_title, clock(other.since)));
	// the other one too, when this window runs it (another window's bot sees the claim in claims_list)
	if (session::AgentSession* o = app_.sessions().engine_session(other.session, true)) {
		claims::Claim mine;
		mine.name = me.name;
		o->set_note("claims:" + path, claims::overlap_note(mine, file, me.title, clock(now_ms())));
	}
	app_.status("\xE2\x9A\xA0 {}: {} and {} are both editing it", file, me.name, other.name.empty() ? std::string("another bot") : other.name);
	// the toast's Compare opens Compare Writers on what both wrote (the Activity item too, once both did)
	app_.toast().show(Toast::Kind::Info, std::format("\xE2\x9A\xA0 {}: {} and {} are both editing it", file, me.name, other.name.empty() ? std::string("another bot") : other.name),
		"Compare\xE2\x80\xA6", [this, path] { compare(path); }, 8.0);
	log::info(std::format("claims: overlap on {} ({} / {})", path, s.writer_key(), other.session));
}

void ClaimsCenter::gate(session::AgentSession& s, const std::string& tool, const Json& input, const std::string& tool_use_id,
	std::function<void(int, std::string)> answer) {
	const std::string path = edit_tool(tool) ? tool_path(s, input) : std::string();
	if (!tool_use_id.empty()) {
		gated_ids_.insert(s.writer_key() + '\n' + tool_use_id); // its call, when seen, is this gate's
		seen_.erase(s.writer_key() + '\n' + tool_use_id);
	}
	if (path.empty()) return answer(0, {});
	// an engine of the session in a worktree of its own: the folder's files are not its to write (what it does is
	// compared and applied by the user), and it is told which file is
	if (const std::string own = s.own_copy_of(path); !own.empty())
		return answer(2, std::format("You work in your own copy of this repository, {}: edit {} there. {} is in the user's folder, which gets your changes when they apply them.",
							 files::generic(s.run_cwd()), own, path));
	const std::string anchor = anchor_of_file(path);
	const Who w = who(s.writer_key());
	claims::Overlap mode = claims::effective(app_.config().agents_overlap, w.bot_run);
	const claims::Table t = read(anchor);
	const std::vector<claims::Claim> others = claims::holders(t, path, s.writer_key(), now_ms(), alive_fn());
	if (others.empty() || mode == claims::Overlap::Off) {
		claim(s, path, tool_use_id);
		return answer(0, {});
	}
	const claims::Claim& other = others.front();
	// two engines of one session, told to work at the same time: what both write is merged as two bots' is (the
	// change ledger knows each as a writer, workspace/conflict_resolver merges), so nobody waits for a turn's end.
	// Only the other's write under way is waited for (an edit reads the file, then writes it: two at once would
	// drop one). Where nothing would merge them (no workspace, conflicts = ask, a file whose versions are not kept:
	// big or binary), the second one waits for the first one's turn, as before.
	bool landing = false;
	if (mode == claims::Overlap::Warn && session::session_of(other.session) == session::session_of(s.writer_key())) {
		const std::optional<std::string> text = wsfiles::read_small(fs::path(path));
		std::error_code gone;
		const bool kept = text ? wsledger::keepable(*text) : !fs::exists(fs::path(path), gone);
		if (w.workspace.empty() || !kept || !ConflictResolver::of(app_).automatic()) mode = claims::Overlap::Hold;
		else landing = app_.workspace_changes().edit_in_flight(path, other.session);
	}
	const std::string file = claims::short_path(path, anchor);
	const std::string holder = other.name.empty() ? std::string("another bot") : other.name;
	if (mode == claims::Overlap::Ask) {
		answer(1, std::format("{} is editing {} right now (since {}). Allow to edit it anyway, or Deny.", holder, file,
					  clock(other.since)));
		app_.toast().show(Toast::Kind::Info, std::format("{} is editing {} right now: allow the edit in the chat, or compare first", holder, file), "Compare\xE2\x80\xA6",
			[this, path] { compare(path); }, 8.0);
		return;
	}
	// hold, unless the other one waits on a file this session holds (each would wait for the other)
	bool cycle = false;
	if (mode == claims::Overlap::Hold) {
		for (const Hold& h : holds_) {
			if (h.session != other.session) continue;
			for (const claims::Claim& mine : read(h.anchor).claims)
				cycle |= mine.session == s.writer_key() && pathkey::same(mine.path, h.path);
		}
	}
	if ((mode == claims::Overlap::Warn && !landing) || cycle) {
		claim(s, path, tool_use_id);
		warn(s, other, path);
		return answer(0, {});
	}
	Hold h;
	h.session = s.writer_key();
	h.path = path;
	h.anchor = anchor;
	h.tool = tool_use_id;
	h.holder = holder;
	h.holder_session = other.session;
	h.since = now_ms();
	h.landing = landing;
	const std::string key = s.writer_key();
	std::weak_ptr<bool> alive = alive_;
	h.go = [this, alive, key, path, tool_use_id, holder, file, answer, landing, other](bool timed_out) {
		const auto a = alive.lock();
		session::AgentSession* v = a && *a ? app_.sessions().engine_session(key, true) : nullptr;
		if (v) {
			claim(*v, path, tool_use_id);
			if (landing) warn(*v, other, path);
			else if (timed_out)
				v->set_note("claims:" + path,
					std::format("\xE2\x9A\xA0 You waited {}s for {} to finish editing {}; it still is. Re-read the file before you change it.",
						claims::kHoldMaxMs / 1000, holder, file));
		}
		answer(0, {});
	};
	log::info(std::format("claims: {} holds an edit of {} ({} edits it)", key, path, other.session));
	holds_.push_back(std::move(h));
	hold_timer_.start(landing ? 0.1 : 0.5, true, [this] { pump_holds(); });
	changed();
}

void ClaimsCenter::pump_holds() {
	const int64_t now = now_ms();
	std::map<std::string, claims::Table> tables; // read once per folder per pass
	std::set<std::string> taken;                  // files a held edit got in this pass: the next one waits for it
	std::vector<std::pair<std::function<void(bool)>, bool>> go;
	std::vector<Hold> keep;
	const size_t before = holds_.size();
	for (Hold& h : holds_) {
		if (!app_.sessions().engine_session(h.session, true)) continue; // gone: nothing to answer
		const std::string k = pathkey::key(h.path);
		if (taken.count(k)) {
			keep.push_back(std::move(h));
			continue;
		}
		if (!tables.count(h.anchor)) tables[h.anchor] = read(h.anchor);
		const std::vector<claims::Claim> others = claims::holders(tables[h.anchor], h.path, h.session, now, alive_fn());
		const bool timed_out = now - h.since >= (h.landing ? kLandingMaxMs : claims::kHoldMaxMs);
		const bool landed = h.landing && !app_.workspace_changes().edit_in_flight(h.path, h.holder_session);
		if (others.empty() || timed_out || landed) {
			taken.insert(k);
			log::info(std::format("claims: {} goes on with {}{}", h.session, h.path, timed_out && !others.empty() ? " (waited too long)" : ""));
			go.emplace_back(std::move(h.go), timed_out && !others.empty());
			continue;
		}
		// the next one when the first let it go
		h.holder = others.front().name.empty() ? std::string("another bot") : others.front().name;
		h.holder_session = others.front().session;
		keep.push_back(std::move(h));
	}
	holds_ = std::move(keep);
	if (holds_.empty()) hold_timer_.cancel();
	// answered after the list is settled: an answer may come back here (a turn that ends releases its claims)
	for (auto& [fn, timed_out] : go)
		if (fn) fn(timed_out);
	if (!go.empty() || holds_.size() != before) changed();
}

std::vector<ClaimsCenter::Held> ClaimsCenter::held() const {
	std::vector<Held> out;
	for (const Hold& h : holds_) {
		const std::string file = claims::short_path(h.path);
		out.push_back({ h.session, h.path, h.holder, h.holder_session, claims::waiting_line(h.holder, file), h.since });
	}
	return out;
}

std::string ClaimsCenter::waiting_reason(const std::string& session) const {
	for (const Hold& h : holds_)
		if (session::session_of(h.session) == session) return claims::waiting_line(h.holder, claims::short_path(h.path));
	return {};
}

// ---------------------------------------------------------------------------
//  The sessions' events
// ---------------------------------------------------------------------------

void ClaimsCenter::tool_seen(const session::AgentSession& s, const std::string& name, const Json& input, const std::string& id) {
	if (!edit_tool(name)) return;
	const std::string path = tool_path(s, input);
	if (path.empty()) return;
	// the gate usually comes right after the call shows (Claude Code's hook, an ACP permission request): the call
	// is looked at again in a moment, claimed then only when nothing asked (an engine that edits without asking)
	const std::string key = s.writer_key() + '\n' + id;
	if (id.empty() || gated_ids_.count(key)) {
		if (id.empty()) settle(s.writer_key(), path);
		return;
	}
	seen_[key] = { s.writer_key(), path, now_ms() };
	seen_timer_.start(0.5, true, [this] {
		const int64_t now = now_ms();
		std::vector<std::pair<std::string, std::string>> due;
		for (auto it = seen_.begin(); it != seen_.end();) {
			if (gated_ids_.count(it->first)) {
				it = seen_.erase(it);
				continue;
			}
			if (now - it->second.at < 1500) {
				++it;
				continue;
			}
			due.emplace_back(it->second.session, it->second.path);
			it = seen_.erase(it);
		}
		if (seen_.empty()) seen_timer_.cancel();
		for (const auto& [session, path] : due) settle(session, path);
	});
}

void ClaimsCenter::settle(const std::string& key, const std::string& path) {
	const session::AgentSession* v = app_.sessions().engine_session(key, true);
	if (!v) return;
	const session::AgentSession& s = *v;
	// another session holds it and nothing asked before this one ran: told
	const claims::Table t = read(anchor_of_file(path));
	const std::vector<claims::Claim> others = claims::holders(t, path, key, now_ms(), alive_fn());
	if (!others.empty() && claims::effective(app_.config().agents_overlap, who(key).bot_run) != claims::Overlap::Off) {
		bool mine = false; // already claimed by this session: no second warning
		for (const claims::Claim& c : t.claims) mine |= c.session == key && pathkey::same(c.path, path);
		if (!mine) warn(s, others.front(), path);
	}
	claim(s, path, {});
}

void ClaimsCenter::on_event(const session::AgentSession& s, const engine::Event& e) {
	using Kind = engine::Event::Kind;
	switch (e.kind) {
	case Kind::ToolStarted: tool_seen(s, e.name, e.json, e.id); return;
	case Kind::TurnResult:
	case Kind::Exited: release(s.writer_key()); return;
	case Kind::Line: {
		const std::string& type = e.json["type"].as_string();
		if (type == "result") {
			release(s.writer_key());
			return;
		}
		if (type != "assistant") return;
		for (const Json& item : e.json["message"]["content"].items())
			if (item["type"].as_string() == "tool_use") tool_seen(s, item["name"].as_string(), item["input"], item["id"].as_string());
		return;
	}
	default: return;
	}
}

// ---------------------------------------------------------------------------
//  Runners, heartbeats, the per-folder limit
// ---------------------------------------------------------------------------

int ClaimsCenter::max_per_folder() const { return app_.config().agents_max_per_folder; }

void ClaimsCenter::starting(const std::string& session, const std::string& cwd) {
	const std::string anchor = anchor_of_folder(cwd);
	if (session.empty() || anchor.empty()) return;
	const Who w = who(session);
	claims::Runner r;
	r.session = session;
	r.bot = w.bot;
	r.name = w.name;
	r.workspace = w.workspace;
	r.pid = pid_;
	r.heartbeat = now_ms();
	r.user = false;
	update(anchor, [&](claims::Table& t) { return claims::run(t, r); });
	running_[session] = anchor;
	started_[session] = r.heartbeat;
}

std::string ClaimsCenter::folder_wait(const std::string& cwd, const std::vector<std::string>& except) {
	const int limit = max_per_folder();
	if (limit <= 0 || cwd.empty()) return {};
	const std::string anchor = anchor_of_folder(cwd);
	sweep(); // this window's sessions counted as they are now
	const claims::Table t = read(anchor);
	std::vector<claims::Runner> at_work = claims::runners(t, now_ms(), {}, alive_fn());
	std::erase_if(at_work, [&](const claims::Runner& r) { return std::find(except.begin(), except.end(), r.session) != except.end(); });
	if (static_cast<int>(at_work.size()) < limit) return {};
	return claims::folder_full_line(at_work.size(), fs::path(anchor).filename().string());
}

void ClaimsCenter::sweep() {
	const int64_t now = now_ms();
	const bool beat = now - last_heartbeat_ >= kHeartbeatMs;
	if (beat) last_heartbeat_ = now;
	// this window's sessions at work
	std::map<std::string, std::string> busy; // session -> its folder's anchor
	std::map<std::string, bool> user;
	std::set<std::string> writing; // each engine of them at work (AgentSession::writer_key): its claims stay
	for (session::AgentView* v : app_.sessions().open_views()) {
		const std::string key = v->key();
		for (const session::AgentSession* s : v->all_sessions()) {
			const auto its = s->state();
			if (its == session::AgentSession::State::Working || its == session::AgentSession::State::Waiting || its == session::AgentSession::State::Starting ||
				s->in_turn())
				writing.insert(s->writer_key());
		}
		const auto st = v->state();
		const bool at_work = st == session::AgentSession::State::Working || st == session::AgentSession::State::Waiting ||
			st == session::AgentSession::State::Starting || v->session().in_turn();
		const auto started = started_.find(key);
		const bool just_started = started != started_.end() && now - started->second < kStartGraceMs;
		if (!at_work && !just_started) continue;
		if (just_started) writing.insert(key);
		busy[key] = anchor_of_folder(files::generic(v->session().cwd()));
		user[key] = !who(key).bot_run;
	}
	for (auto it = started_.begin(); it != started_.end();) it = now - it->second >= kStartGraceMs ? started_.erase(it) : std::next(it);
	// runners: the new ones, the ones that stopped, heartbeats
	for (const auto& [key, anchor] : std::map<std::string, std::string>(running_)) {
		const auto b = busy.find(key);
		if (b != busy.end() && b->second == anchor) {
			if (beat) update(anchor, [&](claims::Table& t) { return claims::heartbeat(t, key, now); });
			continue;
		}
		update(anchor, [&](claims::Table& t) { return claims::stop(t, key); });
		running_.erase(key);
	}
	for (const auto& [key, anchor] : busy) {
		if (running_.count(key) || anchor.empty()) continue;
		const Who w = who(key);
		claims::Runner r;
		r.session = key;
		r.bot = w.bot;
		r.name = w.name;
		r.workspace = w.workspace;
		r.pid = pid_;
		r.heartbeat = now;
		r.user = user[key];
		update(anchor, [&](claims::Table& t) { return claims::run(t, r); });
		running_[key] = anchor;
	}
	// claims of sessions no longer at work (stopped, closed, a turn that ended without a result line)
	std::vector<std::string> idle;
	for (const auto& [key, anchors] : claimed_)
		if (!writing.count(key)) idle.push_back(key);
	for (const std::string& key : idle) release(key);
	if (beat)
		for (const auto& [key, anchors] : claimed_)
			for (const std::string& a : anchors) update(a, [&](claims::Table& t) { return claims::heartbeat(t, key, now); });
	// another window freed a file a held edit waits for
	if (!holds_.empty()) pump_holds();
}

// ---------------------------------------------------------------------------
//  MCP
// ---------------------------------------------------------------------------

bool ClaimsCenter::dispatch(const std::string& method, const Json& params, ipc::Server::Reply reply) {
	if (!claims::is_tool(method)) return false;
	const std::string of = app_.sessions().resolve_session(params["session"].as_string(), fs::path(params["cwd"].as_string()));
	// which engine of it, when it runs on several (`lane`: EditorBridge::dispatch)
	const std::string key = params["lane"].as_string().empty() ? of : params["lane"].as_string();
	session::AgentSession* me = key.empty() ? nullptr : app_.sessions().engine_session(key, true);
	if (!me && !of.empty()) me = app_.sessions().engine_session(of);
	const std::string cwd = me ? files::generic(me->run_cwd()) : params["cwd"].as_string();
	if (method == "claims_list") {
		std::string folder = params["path"].as_string();
		if (!folder.empty() && fs::path(folder).is_relative() && !cwd.empty()) folder = files::generic(fs::path(cwd) / folder);
		const std::string within = folder.empty() ? anchor_of_folder(cwd) : pathkey::normal(folder);
		std::string out;
		size_t n = 0;
		for (const claims::Claim& c : all()) {
			if (!within.empty() && !pathkey::under(within, c.path)) continue;
			++n;
			out += std::format("- {} \xE2\x80\x94 {}{}{} since {}\n", c.path, c.session == key ? std::string("you") : c.name.empty() ? std::string("a bot") : c.name,
				c.session == key ? "" : " (session " + (app_.sessions().session_title(session::session_of(c.session)).empty() ? c.session : app_.sessions().session_title(session::session_of(c.session))) + ")",
				c.pid != pid_ ? " in another Odin window" : "", clock(c.since));
		}
		std::string head = n == 0 ? std::format("No file is being edited by a bot in {} now.", within.empty() ? std::string("this folder") : within)
								  : std::format("Files bots are editing in {} now ({}):\n", within.empty() ? std::string("this folder") : within, n);
		const std::string mode = std::string(claims::overlap_name(claims::effective(app_.config().agents_overlap, !key.empty() && who(key).bot_run)));
		reply(text_reply(head + out + std::format("\nYour edits of a file another bot is editing: {} (Odin's [agents] overlap). Claims go when a bot's turn ends.", mode)));
		return true;
	}
	// claim_files: reserved before a long edit
	if (!me) {
		reply(text_reply("claim_files needs a session of Odin's (the editor started this engine).", true));
		return true;
	}
	std::vector<std::string> taken, busy_by;
	Json::Array paths = params["paths"].items();
	if (params["paths"].is_string()) paths.push_back(params["paths"]); // one path given as a string
	for (const Json& p : paths) {
		if (!p.is_string() || p.as_string().empty()) continue;
		Json input = Json::object({ { "file_path", p } });
		const std::string path = tool_path(*me, input);
		if (path.empty()) continue;
		const claims::Table t = read(anchor_of_file(path));
		const std::vector<claims::Claim> others = claims::holders(t, path, key, now_ms(), alive_fn());
		if (!others.empty()) {
			busy_by.push_back(std::format("{} ({} since {})", path, others.front().name.empty() ? std::string("another bot") : others.front().name, clock(others.front().since)));
			continue;
		}
		claim(*me, path, "claim_files");
		taken.push_back(path);
	}
	std::string out = taken.empty() ? std::string("Nothing claimed.") : std::format("Claimed {} file{} until your turn ends.", taken.size(), taken.size() == 1 ? "" : "s");
	if (!busy_by.empty()) {
		out += "\nAlready being edited by another bot (not claimed; wait or pick other work):";
		for (const std::string& b : busy_by) out += "\n- " + b;
	}
	reply(text_reply(out, taken.empty() && !busy_by.empty()));
	return true;
}

// ---------------------------------------------------------------------------
//  Tests
// ---------------------------------------------------------------------------

void ClaimsCenter::test(const std::string& what) {
	if (what == "dump") {
		const std::vector<claims::Claim> list = all();
		std::fprintf(stderr, "claims: %zu claim(s), %zu held, overlap=%s max_per_folder=%d\n", list.size(), holds_.size(), app_.config().agents_overlap.c_str(),
			max_per_folder());
		for (const claims::Claim& c : list)
			std::fprintf(stderr, "claims:   %s session=%s name=%s workspace=%s other_window=%d\n", c.path.c_str(), c.session.c_str(), c.name.c_str(), c.workspace.c_str(),
				c.pid != pid_ ? 1 : 0);
		for (const Held& h : held()) std::fprintf(stderr, "claims:   held %s %s (holder %s)\n", h.session.c_str(), h.reason.c_str(), h.holder_session.c_str());
		std::error_code error;
		for (const auto& entry : fs::directory_iterator(dir(), error)) {
			if (entry.path().extension() != ".json") continue;
			const auto anchor = [&] {
				std::string text;
				files::read(entry.path(), text);
				const auto t = claims::parse(text);
				return t ? t->folder : std::string();
			}();
			const claims::Table t = read(anchor);
			for (const claims::Runner& r : t.running)
				std::fprintf(stderr, "claims:   running %s in %s name=%s user=%d\n", r.session.c_str(), anchor.c_str(), r.name.c_str(), r.user ? 1 : 0);
		}
		return;
	}
	// claims:claim:<session>:<path>, a claim as another session of another window (a pid that lives: this one's parent)
	if (what.starts_with("claim:")) {
		const std::string rest = what.substr(6);
		const size_t colon = rest.find(':');
		if (colon == std::string::npos) return;
		claims::Claim c;
		c.session = rest.substr(0, colon);
		c.path = pathkey::normal(rest.substr(colon + 1));
		c.name = "Tester";
		c.pid = pid_;
		c.heartbeat = now_ms();
		update(anchor_of_file(c.path), [&](claims::Table& t) { return claims::claim(t, c); });
		return;
	}
	if (what.starts_with("release:")) {
		const std::string session = what.substr(8);
		for (const claims::Claim& c : all())
			if (c.session == session) update(anchor_of_file(c.path), [&](claims::Table& t) { return claims::release(t, session) > 0; });
		pump_holds();
		return;
	}
}

} // namespace ed
