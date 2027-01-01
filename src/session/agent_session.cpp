#include "session/agent_session.hpp"
#include "session/fork.hpp"

#include "core/files.hpp"
#include "engine/engine_usage.hpp"
#include "engine/context_window.hpp"
#include "core/log.hpp"
#include "core/power.hpp"
#include "core/raven.hpp"
#include "session/direct_route.hpp"
#include "modes/modes.hpp"

#include <cstdio>
#include <ctime>
#include <map>
#include <format>
#include <utility>

namespace ed::session {

namespace {
AgentSession::Approver& approver() {
	static AgentSession::Approver a;
	return a;
}
AgentSession::Forwarder& forwarder() {
	static AgentSession::Forwarder f;
	return f;
}
} // namespace

void AgentSession::set_forwarder(Forwarder f) { forwarder() = std::move(f); }

namespace {
AgentSession::UsageDescriber& usage_describer() {
	static AgentSession::UsageDescriber d;
	return d;
}
} // namespace

void AgentSession::set_usage_describer(UsageDescriber d) { usage_describer() = std::move(d); }

AgentSession::ModelsObserver& AgentSession::models_observer() {
	static ModelsObserver observer;
	return observer;
}

void AgentSession::set_models_observer(ModelsObserver observer) { models_observer() = std::move(observer); }

void AgentSession::set_approver(Approver a) { approver() = std::move(a); }

namespace {
AgentSession::EventObserver& event_observer() {
	static AgentSession::EventObserver observer;
	return observer;
}
} // namespace

void AgentSession::set_event_observer(EventObserver observer) { event_observer() = std::move(observer); }

namespace {
std::vector<AgentSession::EventObserver>& event_listeners() {
	static std::vector<AgentSession::EventObserver> listeners;
	return listeners;
}
AgentSession::ToolGate& tool_gate() {
	static AgentSession::ToolGate gate;
	return gate;
}
AgentSession::SkillHost& skill_host() {
	static AgentSession::SkillHost host;
	return host;
}
// an edit request's key for the claims: its tool call, else its request
std::string gate_key(const std::string& tool_use_id, const std::string& request_id) { return tool_use_id.empty() ? "r:" + request_id : tool_use_id; }
} // namespace

void AgentSession::add_event_listener(EventObserver observer) { event_listeners().push_back(std::move(observer)); }
void AgentSession::set_tool_gate(ToolGate gate) { tool_gate() = std::move(gate); }
void AgentSession::set_skill_host(SkillHost host) { skill_host() = std::move(host); }

void AgentSession::gate_tool(const engine::Event& e) {
	const std::string request = e.id, key = gate_key(e.tool_id, e.id);
	if (!tool_gate()) {
		if (backend_) backend_->answer_tool_gate(request, "", "");
		return;
	}
	std::weak_ptr<bool> alive = alive_;
	auto once = std::make_shared<bool>(false);
	const engine::EngineSession* asked = backend_.get(); // a restarted process: the answer goes nowhere
	tool_gate()(*this, e.name, e.json, e.tool_id, [this, alive, once, request, key, asked](GateAnswer a) {
		const auto al = alive.lock();
		if (!al || !*al || *once) return;
		*once = true;
		if (!backend_ || backend_.get() != asked) return;
		gated_.insert(key); // its permission request (when one comes) is not held again
		if (a.kind == GateAnswer::Kind::Ask) gate_asks_[key] = a.why;
		backend_->answer_tool_gate(request, a.kind == GateAnswer::Kind::Go ? "" : a.kind == GateAnswer::Kind::Ask ? "ask" : "deny", a.why);
	});
}

bool AgentSession::hold_for_claims(const engine::Event& event) {
	const Json& req = event.json["request"];
	if (!tool_gate() || req["subtype"].as_string() != "can_use_tool") return false;
	const std::string tool = req["tool_name"].as_string();
	if (!is_edit_tool(tool)) return false;
	const std::string request = event.json["request_id"].as_string();
	const std::string key = gate_key(req["tool_use_id"].as_string(), request);
	if (gated_.count(key)) return false; // the hook (or the claims, once) let it go already
	if (held_.count(request)) return true; // the same request again while it waits
	held_[request] = event;
	std::weak_ptr<bool> alive = alive_;
	auto once = std::make_shared<bool>(false);
	const engine::EngineSession* asked = backend_.get();
	tool_gate()(*this, tool, req["input"], req["tool_use_id"].as_string(), [this, alive, once, request, key, asked](GateAnswer a) {
		const auto al = alive.lock();
		if (!al || !*al || *once) return;
		*once = true;
		const auto it = held_.find(request);
		if (it == held_.end()) return;
		engine::Event ev = std::move(it->second);
		held_.erase(it);
		if (!backend_ || backend_.get() != asked) return;
		gated_.insert(key);
		if (a.kind == GateAnswer::Kind::Deny) {
			backend_->answer_permission(request, false, false, ev.json["request"]["input"].dump(), {}, a.why);
			return;
		}
		if (a.kind == GateAnswer::Kind::Ask) gate_asks_[key] = a.why;
		handle(ev); // shown / answered now as any request
	});
	return true;
}

AgentSession::AgentSession(std::string key, fs::path cwd, std::string engine)
	: key_(std::move(key)), engine_id_(engine::Registry::get().engine(engine).id()), cwd_(std::move(cwd)), writer_key_(key_) {
	conversation_.set_origin(engine_id_);
}

AgentSession::~AgentSession() {
	*alive_ = false;
	backend_.reset(); // terminates the process and joins its readers
}

std::string AgentSession::session_id() const {
	const std::string& live = conversation_.info().session_id;
	return live.empty() ? resume_id_ : live;
}

void AgentSession::set_state(State state) {
	if (state_ == state) return;
	state_ = state;
	if (on_state) on_state();
}

engine::StartParams AgentSession::params() const {
	engine::StartParams p;
	p.cwd = run_cwd();
	p.resume_id = session_id();
	p.model = model_;
	p.permission_mode = mode_;
	p.agents_file = agents_file_;
	p.agent = agent_;
	p.native_agent = native_agent_;
	p.extra_env = extra_env_;
	// Odin's instructions and the session's modes: Claude Code's system prompt (an ACP agent's go with its first
	// message: preamble)
	if (takes_system_prompt()) p.system_prompt = modes::engine_context(modes::Family::Claude, system_prompt_, modes_).system_prompt;
	p.mcp_config = mcp_config_;
	p.disallowed_tools = disallowed_tools_;
	p.add_dirs = add_dirs_;
	if (skill_host().dirs)
		for (std::string& dir : skill_host().dirs(*this)) p.add_dirs.push_back(std::move(dir));
	// the files attached to its messages that were copied from outside its folders (session/attachments)
	if (!files::is_remote(cwd_)) {
		std::error_code ec;
		const fs::path attached = session_attachments_dir(key_);
		if (fs::is_directory(attached, ec)) p.add_dirs.push_back(files::generic(attached));
	}
	return p;
}

bool AgentSession::start() {
	if (running()) return true;
	backend_ = engine::Registry::get().engine(engine_id_).new_session();
	std::weak_ptr<bool> alive = alive_;
	backend_->on_events = [this, alive](std::vector<engine::Event> events) {
		if (const auto a = alive.lock(); a && *a) on_events(std::move(events));
	};
	backend_->on_wire = [this, alive](char direction, std::string_view line) {
		if (const auto a = alive.lock(); a && *a) note_wire(direction, line);
	};
	system_counted_ = false; // Claude Code gets the system prompt again with this process
	if (takes_system_prompt()) modes_due_ = false; // the modes as they are now are in it
	// a new session of the engine (not a resume): its first message carries what goes before it, even when
	// the engine has named the session by then (an ACP agent's session/new answers before the first send)
	starts_fresh_ = session_id().empty();
	resuming_ = !starts_fresh_ && !takes_system_prompt();
	if (!backend_->start(params())) {
		backend_.reset();
		resuming_ = false;
		const engine::Engine& eng = engine::Registry::get().engine(engine_id_);
		conversation_.add_notice(std::format("Cannot start {} (is it installed and on your PATH? Settings › AI › Engines)", eng.name()), true);
		set_state(State::Exited);
		if (on_changed) on_changed();
		return false;
	}
	set_state(State::Starting);
	return true;
}

void AgentSession::on_events(std::vector<engine::Event> events) {
	const size_t before = conversation_.size();
	if (!events.empty()) last_event_ = power::wall_now();
	if (!events.empty()) steer_hold_ = 0.0; // a held turn (a steered message) goes on
	bool exited = false;
	int code = 0;
	for (const engine::Event& e : events) {
		if (e.kind == engine::Event::Kind::Exited) {
			exited = true;
			code = e.code;
			errors_ = e.text;
			continue;
		}
		handle(e);
	}
	const bool changed = !events.empty() || conversation_.size() != before;
	if (conversation_.take_files_touched() && on_files_touched) on_files_touched();
	log_compactions();
	const bool turn_finished = conversation_.take_turn_finished();
	if (turn_finished && steers_ > 0 && !exited) {
		// the result of the turn the steered message was written into: its own answer comes next (held)
		--steers_;
		steer_hold_ = power::wall_now();
		set_state(conversation_.pending_approvals() > 0 ? State::Waiting : State::Working);
	} else if (turn_finished) {
		steers_ = 0;
		steer_hold_ = 0.0;
		in_turn_ = false;
		injected_open_ = false;
		conversation_.note_injected(turn_injected_);
		log_turn();
		// a background agent's prompt outlives the turn: still waiting for the user
		set_state(conversation_.pending_approvals() > 0 ? State::Waiting : State::Idle);
		if (on_turn_finished) on_turn_finished();
	} else if (state_ == State::Waiting && conversation_.pending_approvals() == 0) {
		set_state(in_turn_ ? State::Working : State::Idle); // withdrawn by Claude Code (control_cancel_request)
	}
	if (exited && !limit_hit_) limit_hit_ = limits_.exited(); // ended after the limit, before its result
	if (exited && state_ != State::Exited) {
		if (code != 0 && state_ != State::Idle) {
			std::string tail = errors_.size() > 600 ? errors_.substr(errors_.size() - 600) : errors_;
			conversation_.add_notice(std::format("{} exited ({}){}{}", engine::Registry::get().engine(engine_id_).name(), code,
										 tail.empty() ? "" : "\n", tail),
				true);
		}
		backend_.reset();
		conversation_.settle(); // nothing of it runs any more (its prompts expire)
		in_turn_ = false;
		resuming_ = false;
		held_sends_.clear();
		steers_ = 0;
		steer_hold_ = 0.0;
		set_state(State::Exited);
	}
	if (changed && on_changed) on_changed();
	if (limit_hit_) {
		const UsageLimit limit = std::move(*limit_hit_);
		limit_hit_.reset();
		if (on_usage_limit) on_usage_limit(limit);
	}
}

std::vector<std::string> AgentSession::running_tasks() const {
	std::vector<std::string> out;
	for (const SideTask& t : conversation_.activity().tasks()) {
		if (t.state != SideTask::State::Running) continue;
		std::string what = t.description.empty() ? t.summary : t.description;
		if (what.empty()) what = t.command.empty() ? t.task_id : t.command;
		const std::string who = t.kind == SideTask::Kind::Agent ? (t.agent_type.empty() ? std::string("agent") : t.agent_type) : std::string("command");
		out.push_back(std::format("{} ({}{})", what, who, t.task_id.empty() ? "" : ", task " + t.task_id));
	}
	return out;
}

std::string AgentSession::last_request() const {
	const auto& blocks = conversation_.blocks();
	for (size_t i = blocks.size(); i-- > 0;) {
		const Block& b = blocks[i];
		// (not one sent to another engine of the session)
		if (b.kind == Block::Kind::User && (b.to.empty() || std::find(b.to.begin(), b.to.end(), engine_id_) != b.to.end())) return b.text;
	}
	return last_sent_;
}

// The background-task events and what the editor made of them, for diagnosis
// (<config>/logs/activity.log, kept under 1 MB).
static void log_task_event(std::string_view line, const Activity& activity) {
	const fs::path file = files::config_dir() / "logs" / "activity.log";
	std::error_code error;
	fs::create_directories(file.parent_path(), error);
	if (const auto size = fs::file_size(file, error); !error && size > 1024 * 1024) fs::rename(file, file.string() + ".1", error);
	std::string text(line.substr(0, 1500));
	text += std::format("\n  -> running {} agents {} tasks {}\n", activity.running(), activity.running_agents(), activity.tasks().size());
	files::append(file, text);
}

void AgentSession::handle(const engine::Event& event) {
	using Kind = engine::Event::Kind;
	// the workspaces' change ledgers see every session's tool calls, before they are applied here
	if (event.kind == Kind::Line || event.kind == Kind::ToolStarted || event.kind == Kind::ToolFinished)
		if (const EventObserver& observe = event_observer()) observe(*this, event);
	for (const EventObserver& listen : event_listeners()) listen(*this, event);
	if (event.kind == Kind::ToolGate) {
		gate_tool(event);
		return;
	}
	// the session's life in the crash reports' breadcrumbs: names and codes, never a prompt, an
	// answer or a tool's input
	switch (event.kind) {
	case Kind::Ready: log::breadcrumb("session", std::format("{} ready ({})", key_.substr(0, 8), engine_id_)); break;
	case Kind::ToolStarted: log::breadcrumb("session", std::format("{} tool {}", key_.substr(0, 8), event.name)); break;
	case Kind::TaskStarted: log::breadcrumb("session", std::format("{} task started{}", key_.substr(0, 8), event.background ? " (background)" : "")); break;
	case Kind::TaskEnded: log::breadcrumb("session", std::format("{} task ended{}", key_.substr(0, 8), event.error ? " (error)" : "")); break;
	case Kind::TurnResult: log::breadcrumb("session", std::format("{} turn done{}", key_.substr(0, 8), event.error ? " (error)" : "")); break;
	case Kind::Exited: log::breadcrumb("session", std::format("{} engine exited ({})", key_.substr(0, 8), event.code)); break;
	default: break;
	}
	if (event.kind == Kind::Ready) {
		restart_handoff_.clear(); // resumed (an engine that could not said so before this): it has the conversation
		models_.clear();
		for (const auto& m : event.models) models_.push_back({ m.value, m.label, m.resolved });
		if (models_observer() && !models_.empty()) models_observer()(engine_id_, models_);
		if (mode_.empty()) mode_ = event.permission_mode;
		resuming_ = false;
		if (!held_sends_.empty()) {
			// resumed or not is known now: what waited goes, with what this engine session has to be told
			for (const Held& h : std::exchange(held_sends_, {})) transmit(h.text, h.images, h.files);
			set_state(State::Working);
		}
		if (state_ == State::Starting) set_state(State::Idle);
		if (on_state) on_state();
		return;
	}
	if (event.kind == Kind::ApprovalRequest) {
		// an edit another bot's file claim holds: not shown nor answered until the claims say so
		if (hold_for_claims(event)) return;
		const size_t before = conversation_.size();
		conversation_.apply(event.json);
		if (conversation_.size() == before) {
			// one already shown (the same request_id again): it waits for the user, the state says so
			if (conversation_.pending_approvals() > 0 && state_ != State::Waiting) set_state(State::Waiting);
			return;
		}
		// the file claims ask the user (another bot edits the file): the card says so, no rule answers it
		{
			Block& b = conversation_.block(conversation_.size() - 1);
			const auto ask = b.kind == Block::Kind::Approval ? gate_asks_.find(gate_key(b.tool_id, b.request_id)) : gate_asks_.end();
			if (ask != gate_asks_.end()) {
				b.text = ask->second; // the card's reason line
				++b.revision;
				gate_asks_.erase(ask);
				set_state(State::Waiting);
				if (on_approval) on_approval();
				return;
			}
		}
		// a rule of the editor answers it: no prompt (an MCP server's elicitation: always the user)
		if (approver()) {
			const size_t index = conversation_.size() - 1;
			const Block& b = conversation_.blocks()[index];
			if (b.kind == Block::Kind::Approval && b.answer == Block::Answer::Pending && b.request_kind.empty()) {
				if (const auto auto_answer = approver()(*this, b)) {
					conversation_.block(index).result = auto_answer->why;
					answer(index, auto_answer->answer);
					return;
				}
			}
		}
		set_state(State::Waiting);
		if (on_approval) on_approval();
		return;
	}
	if (event.kind == Kind::Title) {
		if (on_title) on_title(event.text, event.name);
		return;
	}
	// what the engine offers beyond turns: kept here, the UI hears of it
	if (event.kind == Kind::Commands) {
		commands_ = event.commands;
		if (on_commands) on_commands();
		return;
	}
	if (event.kind == Kind::McpStatus) {
		// the init line's short list keeps what mcp_status said of a server whose status is the same
		std::vector<engine::McpServerState> next = event.mcp;
		for (engine::McpServerState& s : next) {
			for (const engine::McpServerState& old : mcp_) {
				if (old.name != s.name || old.status != s.status) continue;
				if (s.error.empty()) s.error = old.error;
				if (s.error_code.empty()) s.error_code = old.error_code;
				if (s.transport.empty()) s.transport = old.transport;
				if (s.scope.empty()) s.scope = old.scope;
				if (s.version.empty()) s.version = old.version;
				if (s.tools.empty() && s.tool_count < 0) s.tools = old.tools;
			}
		}
		mcp_ = std::move(next);
		mcp_reported_ = true;
		// a server signed in to (or reconnected) is not watched any more
		std::erase_if(auth_watches_, [&](const AuthWatch& w) {
			for (const engine::McpServerState& s : mcp_) {
				if (s.name == w.server) return s.status == "connected" || s.status == "disabled";
			}
			return false;
		});
		if (auth_watches_.empty() && auth_timer_) auth_timer_->cancel();
		if (on_mcp) on_mcp();
		return;
	}
	if (event.kind == Kind::AuthUrl) {
		if (!event.name.empty()) watch_auth(event.name, false); // Claude Code reconnects it once the browser is done
		if (on_auth_url) on_auth_url(event.name, event.text);
		return;
	}
	if (event.kind == Kind::OpResult) {
		if (on_op_result) on_op_result(event);
		return;
	}
	if (event.kind == Kind::Status) {
		for (const auto& [k, v] : event.json.members()) status_.set(k, v);
		if (on_status) on_status();
		return;
	}
	// a restart the engine could not resume (an ACP agent without session/load): it goes on afresh,
	// the conversation so far before the next message
	// (no handoff of the restart's: the conversation the editor keeps, seed_)
	if (event.kind == Kind::Notice && event.name == "resume-fallback") {
		if (!restart_handoff_.empty()) handoff_ = std::exchange(restart_handoff_, {});
		else if (handoff_.empty()) seed_pending_ = true;
		starts_fresh_ = true;
		carried_sent_ = false;
		prompt_sent_ = false;
	}
	if (event.kind == Kind::Notice && event.error) limits_.notice(event.text, static_cast<int64_t>(power::wall_now()), system_zone_offset());
	if (event.kind != Kind::Line) {
		conversation_.apply(event); // a typed event of an engine with its own wire format
		if (event.kind == Kind::Text || event.kind == Kind::Thinking || event.kind == Kind::ToolStarted) {
			if (state_ == State::Starting || state_ == State::Idle) set_state(State::Working);
		}
		return;
	}
	const std::string_view text = event.text;
	struct Log {
		std::string_view text;
		const Activity& activity;
		bool on;
		~Log() {
			if (on) log_task_event(text, activity);
		}
	} log{ text, conversation_.activity(),
		text.find("\"subtype\":\"task_") != std::string_view::npos || text.find("background_tasks_changed") != std::string_view::npos ||
			(text.find("\"tool_use\"") != std::string_view::npos && text.find("\"name\":\"Agent\"") != std::string_view::npos &&
				text.find("\"type\":\"assistant\"") != std::string_view::npos) };
	const Json& line = event.json;
	const std::string& type = line["type"].as_string();
	if (type == "system" && line["subtype"].as_string() == "init") {
		if (mode_.empty()) mode_ = line["permissionMode"].as_string();
		if (model_.empty()) model_ = line["model"].as_string();
	}
	if (auto limit = limits_.line(line, static_cast<int64_t>(power::wall_now()), system_zone_offset())) limit_hit_ = std::move(limit);
	// how much of the plan's limit is used: the status bar's "✦ Claude · 50%" (engine/engine_usage)
	if (type == "rate_limit_event") {
		if (auto usage = engine::claude_usage_of(line, power::wall_now())) engine::UsageStore::get().report(engine_id_, *usage);
	}
	conversation_.apply(line);
	if (type == "assistant" || type == "stream_event") {
		if (state_ == State::Starting || state_ == State::Idle) set_state(State::Working);
	}
}

void AgentSession::show_user(const std::string& text, const std::vector<ImageAttachment>& images, const std::vector<FileAttachment>& files) {
	// the chat shows the images themselves above the text
	std::vector<BlockImageRef> shown;
	for (const ImageAttachment& image : images) {
		auto ref = std::make_shared<BlockImage>();
		ref->name = image.name;
		ref->media_type = image.media_type;
		ref->data = image.data;
		shown.push_back(std::move(ref));
	}
	std::vector<AttachedFile> attached;
	for (const FileAttachment& f : files)
		attached.push_back({ f.name, f.path, f.text_path, attachment_kind(fs::path(f.path)), human_size(f.size), 0 });
	conversation_.add_user(text, std::move(shown), std::move(attached));
}

void AgentSession::add_local_user(const std::string& text, const std::vector<ImageAttachment>& images, const std::vector<FileAttachment>& files, const std::string& agent) {
	const size_t before = conversation_.size();
	show_user(text, images, files);
	for (size_t i = conversation_.size(); i-- > before;) {
		Block& b = conversation_.block(i);
		if (b.kind != Block::Kind::User) continue;
		b.agent = agent;
		++b.revision;
		break;
	}
	if (on_changed) on_changed();
}

bool AgentSession::send(const std::string& text) { return send(text, {}); }

bool AgentSession::send(const std::string& text, const std::vector<ImageAttachment>& images) { return send(text, images, {}); }

bool AgentSession::send(const std::string& text, const std::vector<ImageAttachment>& images, const std::vector<FileAttachment>& files) {
	if (text.empty() && images.empty() && files.empty()) return false;
	if (!running() && !start()) return false;
	conversation_.set_fanout({});
	show_user(text, images, files);
	return dispatch(text, images, files);
}

bool AgentSession::send_unshown(const std::string& text, const std::vector<ImageAttachment>& images, const std::vector<FileAttachment>& files,
	const std::string& fanout) {
	if (text.empty() && images.empty() && files.empty()) return false;
	if (!running() && !start()) return false;
	conversation_.set_fanout(fanout);
	return dispatch(text, images, files);
}

void AgentSession::set_conversation(Conversation conversation) {
	conversation_ = std::move(conversation);
	conversation_.set_origin(engine_id_, model_);
}

bool AgentSession::dispatch(const std::string& text, const std::vector<ImageAttachment>& images, const std::vector<FileAttachment>& files) {
	conversation_.activity().begin_turn();
	in_turn_ = true;
	stopped_by_user_ = false;
	last_sent_ = text;
	last_event_ = power::wall_now();
	if (resuming_) held_sends_.push_back({ text, images, files });
	else transmit(text, images, files);
	set_state(State::Working);
	if (on_changed) on_changed();
	return true;
}

std::string AgentSession::preamble(const std::string& text) {
	// an engine that takes no system prompt of ours (an ACP agent): it goes before the first message, and
	// so does the bot's definition carried to it (its persona, team/persona.hpp)
	std::string first;
	const bool fresh = std::exchange(starts_fresh_, false) || session_id().empty();
	// what Odin adds of its own, counted for the usage log (a turn's sends add up: queued messages)
	if (!injected_open_) turn_injected_ = {};
	injected_open_ = true;
	Injected& injected = turn_injected_;
	auto persona = [&] {
		if (carried_.empty() || carried_sent_ || !fresh) return;
		carried_sent_ = true;
		injected.skills += static_cast<int64_t>(carried_skills_);
		injected.persona += static_cast<int64_t>(carried_.size() - carried_skills_);
		first += carried_ + "\n";
	};
	if (persona_first_) persona();
	// the engine switch: the conversation so far, before anything else (a transcript hides it again)
	const bool handed = !handoff_.empty() && fresh;
	if (handed) {
		injected.handoff += static_cast<int64_t>(handoff_.size());
		first += std::exchange(handoff_, {}) + "\n\n";
		seed_pending_ = false;
	} else if (seed_pending_ && fresh) {
		// a new engine session continuing a reopened one: the conversation so far (the editor's), once
		seed_pending_ = false;
		if (std::string seed = seed_ ? seed_() : std::string(); !seed.empty()) {
			injected.handoff += static_cast<int64_t>(seed.size());
			first += seed + "\n\n";
		}
	}
	persona();
	if (!takes_system_prompt() && !prompt_sent_ && fresh) {
		if (std::string block = modes::engine_context(modes::Family::Acp, system_prompt_, modes_).first_message; !block.empty()) {
			prompt_sent_ = true;
			modes_due_ = false; // the modes as they are now are in it
			injected.instructions += static_cast<int64_t>(block.size());
			first += block;
		}
	}
	// Claude Code: the system prompt went with its start (--append-system-prompt), in every call's
	// context; counted with the first message of each process
	if (takes_system_prompt() && !system_counted_) {
		const std::string sp = modes::engine_context(modes::Family::Claude, system_prompt_, modes_).system_prompt;
		if (!sp.empty()) {
			system_counted_ = true;
			injected.instructions += static_cast<int64_t>(sp.size());
		}
	}
	// the modes changed after its engine session got them: the new ones, which replace those
	if (std::exchange(modes_due_, false)) {
		const std::string note = modes::changed_note(modes_);
		injected.instructions += static_cast<int64_t>(note.size());
		first += note;
	}
	// what happened in this chat without the engine (a message sent straight to a bot): told before the message
	if (!notes_.empty()) {
		std::vector<std::string> texts;
		std::string where; // about its folder and the worktrees ("worktree…"): not something sent to a bot
		for (auto& [k, t] : notes_) {
			if (k.starts_with("worktree")) where += "<odin-context>\n" + t + "\n</odin-context>\n\n";
			else texts.push_back(std::move(t));
		}
		notes_.clear();
		const std::string block = notes_block(texts) + where;
		injected.other += static_cast<int64_t>(block.size());
		first += block;
	}
	// what happened in the session on its other engines since this one's last turn
	// (a slash command has to be the message's first word: told with the message after it)
	if (delta_ && (first.size() > 0 || !text.starts_with("/"))) {
		const std::string delta = delta_(handed);
		injected.other += static_cast<int64_t>(delta.size());
		first += delta;
	}
	// the skills it does not find itself, or the ones that changed since its last turn: ahead of everything (a
	// transcript drops what comes before a handoff)
	if (skill_host().before_turn) {
		if (std::string skills = skill_host().before_turn(*this, fresh, first + text); !skills.empty()) {
			skills = "<odin-context>\n" + skills + "</odin-context>\n\n";
			injected.skills += static_cast<int64_t>(skills.size());
			first = skills + first;
		}
	}
	return first;
}

void AgentSession::transmit(const std::string& text, const std::vector<ImageAttachment>& images, const std::vector<FileAttachment>& files) {
	if (!backend_) return;
	const std::string first = preamble(text);
	if (files.empty() && images.empty()) backend_->send(first.empty() ? text : first + text, images);
	else backend_->send_files(first.empty() ? text : first + text, images, files);
}

bool AgentSession::can_steer() const { return takes_system_prompt() && running() && backend_ != nullptr; }

bool AgentSession::steer(const std::string& text) {
	if (text.find_first_not_of(" \t\r\n") == std::string::npos || !can_steer()) return false;
	if (!in_turn_ && state_ != State::Working && state_ != State::Waiting) return false;
	// shown at once, marked: the engine reads it at its next step (never the notes: those wait for a turn of their own)
	add_local_user(text, {}, {}, std::string(kSteerMark));
	backend_->send(text, {});
	++steers_;
	last_event_ = power::wall_now();
	return true;
}

void AgentSession::end_held_turn() {
	steers_ = 0;
	steer_hold_ = 0.0;
	in_turn_ = false;
	injected_open_ = false;
	conversation_.note_injected(turn_injected_);
	log_turn();
	set_state(conversation_.pending_approvals() > 0 ? State::Waiting : State::Idle);
	if (on_turn_finished) on_turn_finished();
	if (on_changed) on_changed();
}

bool AgentSession::steer_expired(double now, double after) {
	if (steer_hold_ <= 0.0 || now - steer_hold_ < after) return false;
	end_held_turn();
	return true;
}

void AgentSession::set_modes(std::string text) {
	if (text == modes_) return;
	modes_ = std::move(text);
	// an engine session that began (running, or one to resume) has the old ones: told with the next message
	modes_due_ = running() || !session_id().empty();
}

void AgentSession::set_note(const std::string& key, std::string text) {
	for (auto& [k, t] : notes_) {
		if (k == key) {
			t = std::move(text);
			return;
		}
	}
	notes_.emplace_back(key, std::move(text));
}

bool AgentSession::note_pending(const std::string& key) const {
	return std::any_of(notes_.begin(), notes_.end(), [&](const auto& n) { return n.first == key; });
}

void AgentSession::interrupt() {
	stopped_by_user_ = true;
	if (!running()) return;
	if (!held_sends_.empty()) {
		// not sent yet (the engine is still resuming): it never goes
		held_sends_.clear();
		in_turn_ = false;
		set_state(State::Idle);
		if (on_changed) on_changed();
		return;
	}
	backend_->interrupt();
}

bool AgentSession::can_stop_task() const { return backend_ && backend_->can_stop_task(); }

void AgentSession::stop_task(const std::string& task_id) {
	if (!running() || !backend_) return;
	backend_->stop_task(task_id);
}

bool AgentSession::takes_system_prompt() const {
	// a stream-json engine (Claude Code) takes it at start (StartParams::system_prompt); an ACP agent has no such thing
	const engine::EngineProfile* p = engine::Registry::get().engine(engine_id_).profile_of();
	return p && p->kind == engine::EngineKind::Claude;
}

std::string AgentSession::move_to(const fs::path& folder, const fs::path& top, const fs::path& repo) {
	if (folder == run_cwd_) return {};
	const std::string id = session_id();
	const bool stopped = stopped_by_user_;
	end_engine_session();
	stopped_by_user_ = stopped;
	run_cwd_ = folder;
	std::error_code ec;
	copy_top_ = top.empty() ? fs::path() : fs::weakly_canonical(top, ec);
	copy_of_ = repo.empty() ? fs::path() : fs::weakly_canonical(repo, ec);
	// (a handoff not sent yet, a restart's, is the newer word on what it should know)
	seed_pending_ = handoff_.empty();
	log::breadcrumb("session", std::format("{} on {} works in {}", key_.substr(0, 8), engine_id_, folder.empty() ? std::string("its folder") : folder.filename().string()));
	set_state(State::Idle);
	if (on_changed) on_changed();
	return id;
}

std::string AgentSession::own_copy_of(const std::string& path) const {
	if (copy_top_.empty() || copy_of_.empty()) return {};
	std::error_code ec;
	const fs::path real = fs::weakly_canonical(fs::path(path), ec);
	if (ec) return {};
	const std::string rel = files::generic(real.lexically_relative(copy_of_)), in_copy = files::generic(real.lexically_relative(copy_top_));
	if (rel.empty() || rel == "." || rel.starts_with("..")) return {};
	if (!in_copy.empty() && !in_copy.starts_with("..")) return {}; // (a copy kept inside the repository)
	return files::generic(copy_top_ / fs::path(rel));
}

void AgentSession::restart_fresh(std::string handoff) {
	stopped_by_user_ = true;
	end_engine_session();
	handoff_ = std::move(handoff);
	seed_pending_ = false; // what it carries is the caller's choice (Edit Context, Continue fresh)
	log::breadcrumb("session", std::format("{} restarted fresh on {}", key_.substr(0, 8), engine_id_));
	set_state(State::Idle);
	if (on_changed) on_changed();
}

void AgentSession::end_engine_session() {
	backend_.reset(); // this context ends here; the next message starts a new session of the engine
	conversation_.settle();
	conversation_.forget_session();
	conversation_.reset_context();
	resume_id_.clear();
	resuming_ = false;
	held_sends_.clear();
	commands_.clear();
	status_ = Json::object();
	carried_sent_ = false;
	prompt_sent_ = false;
	in_turn_ = false;
	steers_ = 0;
	steer_hold_ = 0.0;
}

AgentSession::ContextView AgentSession::context() const {
	const ContextUsage& c = conversation_.context();
	ContextView v;
	v.used = c.used;
	v.size = c.size;
	v.compactions = c.compactions;
	if (v.size <= 0) {
		const std::string& live = conversation_.info().model;
		v.size = engine::context_window_estimate(engine_id_, live.empty() ? model_ : live);
		if (v.size <= 0 && !live.empty()) v.size = engine::context_window_estimate(engine_id_, model_);
		v.size_estimated = v.size > 0;
	}
	// more in it than the window holds: the size is wrong (a 1M-context model the engine or the
	// estimate called 200k): the next size up, as an estimate
	if (v.size > 0 && v.used > v.size) {
		v.size = v.used <= 1'000'000 ? 1'000'000 : (v.used / 100'000 + 1) * 100'000;
		v.size_estimated = true;
	}
	return v;
}

UsageMeta AgentSession::usage_meta() const {
	UsageMeta m;
	m.session = key_;
	m.engine = engine_id_.empty() ? std::string("claude") : engine_id_;
	m.model = conversation_.last_turn().model.empty() ? conversation_.info().model : conversation_.last_turn().model;
	if (m.model.empty()) m.model = model_;
	m.cwd = files::generic(cwd_);
	m.bot = agent_;
	m.title = conversation_.title();
	if (usage_describer()) usage_describer()(*this, m.title, m.origin);
	return m;
}

void AgentSession::log_turn() {
	TurnStats s = conversation_.last_turn();
	if (s.context_size <= 0) s.context_size = context().size; // the estimate (engine/context_window)
	const int64_t now = static_cast<int64_t>(power::wall_now());
	if (!usage_append(usage_dir(), usage_turn_line(usage_meta(), s, now), now)) log::warn(std::format("usage log: cannot write {}", files::generic(usage_dir())));
}

void AgentSession::log_compactions() {
	const std::vector<Compaction> seen = conversation_.take_compactions();
	if (seen.empty()) return;
	const UsageMeta meta = usage_meta();
	const int64_t now = static_cast<int64_t>(power::wall_now());
	for (const Compaction& c : seen) usage_append(usage_dir(), usage_compaction_line(meta, c, now), now);
}

void AgentSession::stop() {
	stopped_by_user_ = true;
	if (!backend_) return;
	backend_->stop();
}

bool AgentSession::process_alive() const {
	const long long id = pid();
	return backend_ && backend_->running() && (id <= 0 || ed::process_alive(id));
}

void AgentSession::note_wire(char direction, std::string_view line) {
	constexpr size_t kKeep = 120, kWidth = 4000;
	const auto t = static_cast<time_t>(power::wall_now());
	std::tm tm{};
#ifdef _WIN32
	localtime_s(&tm, &t);
#else
	localtime_r(&t, &tm);
#endif
	std::string text = std::format("{:02}:{:02}:{:02} {} ", tm.tm_hour, tm.tm_min, tm.tm_sec, direction);
	while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) line.remove_suffix(1);
	if (line.size() > kWidth) text += std::string(line.substr(0, kWidth)) + std::format("\u2026 ({} bytes)", line.size());
	else text += line;
	wire_.push_back(std::move(text));
	while (wire_.size() > kKeep) wire_.pop_front();
}

void AgentSession::force_stop(const std::string& why) {
	stopped_by_user_ = true;
	const bool was_busy = in_turn_ || state_ == State::Working || state_ == State::Waiting || state_ == State::Starting;
	if (backend_) {
		note_wire('-', "force stop (the process tree killed)");
		backend_->kill();
		backend_.reset(); // its late events are dropped with it; terminates and joins its readers
	}
	conversation_.settle(); // nothing of it runs any more (its prompts expire)
	in_turn_ = false;
	resuming_ = false;
	held_sends_.clear();
	steers_ = 0;
	steer_hold_ = 0.0;
	injected_open_ = false;
	log::breadcrumb("session", std::format("{} force stopped", key_.substr(0, 8)));
	if (!why.empty() && was_busy) conversation_.add_notice(why);
	set_state(State::Idle); // resumable: the next message starts it again on the same session
	if (on_changed) on_changed();
}

bool AgentSession::restart(std::string handoff) {
	force_stop({});
	conversation_.add_notice(std::format("Restarted by you: {} resumes the session in a new process", engine::Registry::get().short_name(engine_id_)));
	restart_handoff_ = std::move(handoff);
	if (!start()) return false;
	if (on_changed) on_changed();
	return true;
}

bool AgentSession::rename(const std::string& title) {
	if (!running() || !backend_ || !backend_->can_rename() || title.empty()) return false;
	backend_->rename(title);
	return true;
}

bool AgentSession::generate_title(const std::string& description, bool persist) {
	return running() && backend_ && backend_->generate_title(description, persist);
}

void AgentSession::set_model(std::string model) {
	model_ = std::move(model);
	conversation_.set_origin(engine_id_, model_);
	if (running()) backend_->set_model(model_);
	if (on_state) on_state();
}

void AgentSession::set_permission_mode(std::string mode) {
	mode_ = std::move(mode);
	if (running()) backend_->set_permission_mode(mode_);
	if (on_state) on_state();
}

void AgentSession::answer(size_t index, Block::Answer answer, const std::string& message) {
	if (index >= conversation_.size()) return;
	Block& b = conversation_.block(index);
	if (b.kind != Block::Kind::Approval || b.answer != Block::Answer::Pending) return;
	b.answer = answer;
	++b.revision;
	const bool allow = answer == Block::Answer::Allowed || answer == Block::Answer::AlwaysAllowed;
	if (!b.forward_key.empty()) {
		// another session's prompt: answered there (this session's state does not wait on it)
		const std::string key = b.forward_key, id = b.forward_id;
		if (forwarder().answer) forwarder().answer(key, id, answer);
		if (on_changed) on_changed();
		return;
	}
	if (b.request_kind == "elicitation") {
		if (answer == Block::Answer::AlwaysAllowed) b.answer = Block::Answer::Allowed; // no rule to keep
		if (backend_) backend_->answer_elicitation(b.request_id, allow, b.input_json);
	} else if (b.tool_name == kAskTool && !allow) {
		if (backend_)
			backend_->answer_permission(b.request_id, false, false, b.input_json, {},
				"The user skipped the question. Go on with your best judgement; you can ask again later if it still matters.");
	} else {
		// the search scope's denial (session/approvals): the agent is told why, so it stays inside
		std::string why;
		if (!allow && b.result.starts_with("outside the workspace's search scope")) why = "Denied by Odin: " + b.result + ".";
		if (!allow && !message.empty()) why = message;
		if (backend_) backend_->answer_permission(b.request_id, allow, answer == Block::Answer::AlwaysAllowed, b.input_json, b.suggestions_json, why);
	}
	conversation_.activity().permission_answered();
	// still waiting on another one? (a background agent's answer, between turns: idle again)
	set_state(conversation_.pending_approvals() > 0 ? State::Waiting : in_turn_ ? State::Working : State::Idle);
	if (on_changed) on_changed();
}

void AgentSession::answer_questions(size_t index, const std::vector<std::pair<std::string, std::string>>& answers) {
	if (index >= conversation_.size()) return;
	Block& b = conversation_.block(index);
	if (b.kind != Block::Kind::Approval || b.answer != Block::Answer::Pending) return;
	b.answer = Block::Answer::Allowed;
	// what was answered, on the card
	b.result.clear();
	for (const auto& [question, answer] : answers) {
		if (answer.empty()) continue;
		if (!b.result.empty()) b.result += "\n";
		b.result += question + " \xE2\x86\x92 " + answer;
	}
	++b.revision;
	if (!b.forward_key.empty()) {
		const std::string key = b.forward_key, id = b.forward_id;
		if (forwarder().questions) forwarder().questions(key, id, answers);
		if (on_changed) on_changed();
		return;
	}
	if (backend_) backend_->answer_questions(b.request_id, b.input_json, answers);
	conversation_.activity().permission_answered();
	// still waiting on another one? Else back to the turn; a question of a background agent answered
	// between turns: idle (never "working" with no turn to end it)
	set_state(conversation_.pending_approvals() > 0 ? State::Waiting : in_turn_ ? State::Working : State::Idle);
	if (on_changed) on_changed();
}

// ---- what the engine offers beyond turns ----

const std::vector<engine::Command>& AgentSession::commands() const {
	if (!commands_.empty()) return commands_;
	// before the engine listed its own: what the editor knows of it
	static std::map<std::string, std::vector<engine::Command>> known;
	auto& list = known[engine_id_];
	if (list.empty()) list = engine::Registry::get().engine(engine_id_).builtin_commands();
	return list;
}

engine::Capabilities AgentSession::capabilities() const { return backend_ && backend_->running() ? backend_->capabilities() : engine::Capabilities{}; }

engine::EngineSession* AgentSession::ensure_backend() {
	if (!running() && !start()) return nullptr;
	return backend_.get();
}

void AgentSession::mcp_refresh() {
	if (auto* b = ensure_backend()) b->mcp_refresh();
}
void AgentSession::mcp_authenticate(const std::string& server) {
	if (auto* b = ensure_backend()) b->mcp_authenticate(server);
}
void AgentSession::mcp_reconnect(const std::string& server) {
	if (auto* b = ensure_backend()) b->mcp_reconnect(server);
}
void AgentSession::mcp_toggle(const std::string& server, bool enabled) {
	if (auto* b = ensure_backend()) b->mcp_toggle(server, enabled);
}
void AgentSession::login() {
	if (auto* b = ensure_backend()) b->login();
}
void AgentSession::request_status() {
	if (auto* b = ensure_backend()) b->request_status();
}

void AgentSession::watch_auth(const std::string& server, bool reconnect) {
	constexpr double kWatchSeconds = 10 * 60.0;
	const double until = power::wall_now() + kWatchSeconds;
	bool found = false;
	for (AuthWatch& w : auth_watches_) {
		if (w.server != server) continue;
		w.reconnect = w.reconnect || reconnect;
		w.until = until;
		found = true;
	}
	if (!found) auth_watches_.push_back({ server, reconnect, until });
	if (!auth_timer_) auth_timer_ = std::make_unique<Timer>();
	if (!auth_timer_->active()) {
		std::weak_ptr<bool> alive = alive_;
		auth_timer_->start(4.0, true, [this, alive] {
			if (const auto a = alive.lock(); a && *a) poll_auth();
		});
	}
}

void AgentSession::poll_auth() {
	const double now = power::wall_now();
	std::erase_if(auth_watches_, [&](const AuthWatch& w) { return w.until <= now; });
	if (auth_watches_.empty() || !running()) {
		auth_watches_.clear();
		if (auth_timer_) auth_timer_->cancel();
		return;
	}
	bool refresh = false;
	for (const AuthWatch& w : auth_watches_) {
		if (w.reconnect) backend_->mcp_reconnect(w.server); // its answer asks the status again
		else refresh = true;
	}
	if (refresh) backend_->mcp_refresh();
}

} // namespace ed::session
