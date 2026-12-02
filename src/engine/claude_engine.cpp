#include "engine/claude_engine.hpp"

#include "claude/agent_protocol.hpp"
#include "claude/attachments.hpp"
#include "claude/claude_model.hpp"
#include "core/files.hpp"
#include "core/process.hpp"
#include "remote/host.hpp"
#include "core/raven.hpp"
#include "panels/claude_integration.hpp"
#include "team/claude_config.hpp"
#include "team/workflow.hpp"

#include <cctype>
#include <format>
#include <map>
#include <mutex>

namespace ed::engine {

// ---------------------------------------------------------------------------
//  Session: one `claude -p` process
// ---------------------------------------------------------------------------

// shared with the reader threads, which outlive nothing they touch: the session is reached
// only from the UI thread, after checking `alive`
struct ClaudeEngineSession::Inbox {
	std::mutex mutex;
	std::string partial;            // reader thread only
	std::vector<std::string> lines; // complete lines, for the UI thread
	std::string errors;             // stderr tail
	bool scheduled = false;
	bool exited = false;
	int exit_code = 0;
};

struct ClaudeEngineSession::Impl {
	ClaudeEngineSession* self = nullptr;
	std::unique_ptr<Process> process;
	std::shared_ptr<Inbox> inbox;
	std::shared_ptr<bool> alive = std::make_shared<bool>(true);
	std::string init_request;
	int request_counter = 0;
	bool exit_reported = false;
	std::map<std::string, bool> title_requests; // generate_session_title in flight: request id -> persist

	std::string next_request_id() { return std::format("ed_{}", ++request_counter); }
	void write(const std::string& line) {
		if (process) process->write(line);
	}
	void drain();
	void handle(std::string_view text, std::vector<Event>& out);
};

ClaudeEngineSession::ClaudeEngineSession() : impl_(std::make_unique<Impl>()) { impl_->self = this; }

ClaudeEngineSession::~ClaudeEngineSession() {
	*impl_->alive = false;
	impl_->process.reset(); // terminates and joins the readers
}

bool ClaudeEngineSession::running() const { return impl_->process && impl_->process->running(); }

bool ClaudeEngineSession::start(const StartParams& params) {
	if (running()) return true;
	Impl& im = *impl_;
	im.process.reset();
	im.exit_reported = false;
	auto inbox = std::make_shared<Inbox>();
	im.inbox = inbox;
	std::weak_ptr<bool> alive = im.alive;
	Impl* impl = impl_.get();
	auto schedule = [impl, inbox, alive] {
		// once per frame however many chunks arrive
		{
			std::lock_guard lock(inbox->mutex);
			if (inbox->scheduled) return;
			inbox->scheduled = true;
		}
		post_ui([impl, alive] {
			if (const auto a = alive.lock(); a && *a) impl->drain();
		});
	};
	std::vector<std::string> argv = claude::agent_argv(params.resume_id, params.model, params.permission_mode, params.agents_file, params.agent);
	// on a remote (docs/remote.md, phase 2): the editor's MCP server is the remote server's own
	// `--mcp` (its calls come back over the connection), the team file goes inline (it is this
	// computer's), the process runs there through the routing of Process::spawn
	if (const remote::Located at = is_remote_cwd(params.cwd) ? remote::host_for(params.cwd) : remote::Located{}; at.host) {
		// (the editor's plugin installed there brings the same server: not twice)
		if (const std::string exe = at.host->server_executable(); !exe.empty() && !panels::remote_integration_current(at.host->target().key())) {
			argv.push_back("--mcp-config");
			argv.push_back(Json::object({ { "mcpServers", Json::object({ { "odin",
				Json::object({ { "command", exe }, { "args", Json::array({ "--mcp" }) } }) } }) } }).dump());
		}
		if (!params.agents_file.empty()) {
			std::string team;
			for (size_t i = 0; i + 1 < argv.size(); ++i) {
				if (argv[i] == "--agents" && argv[i + 1] == params.agents_file && files::read(params.agents_file, team)) argv[i + 1] = team;
			}
		}
	}
	im.process = Process::spawn(argv, params.cwd,
		[inbox, schedule](std::string_view chunk) {
			{
				std::lock_guard lock(inbox->mutex);
				size_t start = 0;
				while (start < chunk.size()) {
					const size_t nl = chunk.find('\n', start);
					if (nl == std::string_view::npos) {
						inbox->partial.append(chunk.substr(start));
						break;
					}
					inbox->partial.append(chunk.substr(start, nl - start));
					inbox->lines.push_back(std::move(inbox->partial));
					inbox->partial.clear();
					start = nl + 1;
				}
			}
			schedule();
		},
		[inbox, schedule](int code) {
			{
				std::lock_guard lock(inbox->mutex);
				if (!inbox->partial.empty()) inbox->lines.push_back(std::move(inbox->partial));
				inbox->partial.clear();
				inbox->exited = true;
				inbox->exit_code = code;
			}
			schedule();
		},
		params.extra_env, [inbox](std::string_view chunk) {
			std::lock_guard lock(inbox->mutex);
			inbox->errors.append(chunk);
			if (inbox->errors.size() > 8192) inbox->errors.erase(0, inbox->errors.size() - 8192);
		});
	if (!im.process) return false;
	// the host's handshake: models, the permission mode in use, commands
	im.init_request = im.next_request_id();
	im.write(claude::control_request_line(im.init_request, Json::object({ { "subtype", "initialize" }, { "hooks", Json() }, { "perTaskStopAffordance", Json(true) } })));
	return true;
}

void ClaudeEngineSession::Impl::drain() {
	std::vector<std::string> lines;
	bool exited = false;
	int code = 0;
	std::string errors;
	{
		std::lock_guard lock(inbox->mutex);
		lines.swap(inbox->lines);
		inbox->scheduled = false;
		exited = inbox->exited;
		code = inbox->exit_code;
		errors = inbox->errors;
	}
	std::vector<Event> out;
	out.reserve(lines.size() + 1);
	for (const std::string& line : lines) handle(line, out);
	if (exited && !exit_reported) {
		exit_reported = true;
		process.reset();
		Event e;
		e.kind = Event::Kind::Exited;
		e.code = code;
		e.text = std::move(errors);
		out.push_back(std::move(e));
	}
	if (!out.empty() && self->on_events) self->on_events(std::move(out));
}

void ClaudeEngineSession::Impl::handle(std::string_view text, std::vector<Event>& out) {
	while (!text.empty() && (text.back() == '\r' || text.back() == ' ')) text.remove_suffix(1);
	if (text.empty() || text.front() != '{') return;
	auto value = Json::parse(text);
	if (!value || !value->is_object()) return;
	const Json& line = *value;
	const std::string& type = line["type"].as_string();
	if (type == "control_response") {
		const Json& response = line["response"];
		// a title asked for (generate_session_title): {"title": "..."}; an error: no title
		if (const auto asked = title_requests.find(response["request_id"].as_string()); asked != title_requests.end()) {
			const bool persist = asked->second;
			title_requests.erase(asked);
			if (const std::string& title = response["response"]["title"].as_string(); response["subtype"].as_string() != "error" && !title.empty()) {
				Event e;
				e.kind = Event::Kind::Title;
				e.text = title;
				e.name = persist ? "ai" : "generated";
				out.push_back(std::move(e));
			}
			return;
		}
		if (response["request_id"].as_string() != init_request) return;
		const Json& init = response["response"];
		Event e;
		e.kind = Event::Kind::Ready;
		for (const Json& m : init["models"].items()) {
			std::string label = m["displayName"].as_string();
			if (label.empty()) label = m["value"].as_string();
			e.models.push_back({ m["value"].as_string(), std::move(label), m["resolvedModel"].as_string() });
		}
		e.permission_mode = init["current_permission_mode"].as_string();
		out.push_back(std::move(e));
		// prompts this process had already raised (a host joining late): shown like live ones (the
		// conversation keeps one card per request_id). Each is the request as it was sent.
		for (const char* list : { "pending_permission_requests", "pending_elicitation_requests" }) {
			for (const Json& p : response[list].items()) {
				Json frame = p["request"].is_object() ? p : Json::object({ { "type", "control_request" }, { "request_id", p["request_id"] }, { "request", p } });
				frame.set("type", Json("control_request"));
				if (frame["request_id"].as_string().empty()) continue;
				Event pending;
				pending.kind = Event::Kind::ApprovalRequest;
				pending.json = std::move(frame);
				out.push_back(std::move(pending));
			}
		}
		return;
	}
	if (type == "control_request") {
		const std::string& subtype = line["request"]["subtype"].as_string();
		// a tool to allow (from any agent: the main one, a subagent, a background agent: agent_id)
		// or an MCP server's elicitation: a card in the chat and in "Waiting for you"
		if (subtype == "can_use_tool" || subtype == "elicitation") {
			Event e;
			e.kind = Event::Kind::ApprovalRequest;
			e.json = std::move(*value);
			out.push_back(std::move(e));
		} else {
			// anything else the CLI asks the host (hook callbacks, MCP): not handled here
			Json answer = Json::object({ { "type", "control_response" },
				{ "response", Json::object({ { "subtype", "error" }, { "request_id", line["request_id"] },
					{ "error", Json(std::format("unsupported request: {}", subtype)) } }) } });
			write(answer.dump() + "\n");
		}
		return;
	}
	// the session's name (a rename by the host or by another process: Claude Code's custom-title)
	if (type == "system" && line["subtype"].as_string() == "session_title_changed") {
		if (const std::string& title = line["title"].as_string(); !title.empty()) {
			Event e;
			e.kind = Event::Kind::Title;
			e.text = title;
			e.name = "custom";
			out.push_back(std::move(e));
		}
		return;
	}
	Event e;
	e.kind = Event::Kind::Line;
	e.text = std::string(text); // the raw line (the diagnostics log reads it)
	e.json = std::move(*value);
	out.push_back(std::move(e));
}

void ClaudeEngineSession::stop() {
	if (impl_->process) impl_->process->terminate();
}

void ClaudeEngineSession::send(const std::string& text, const std::vector<claude::ImageAttachment>& images) {
	impl_->write(claude::user_message_line(text, images));
}

void ClaudeEngineSession::interrupt() {
	if (!running()) return;
	impl_->write(claude::control_request_line(impl_->next_request_id(), Json::object({ { "subtype", "interrupt" } })));
}

// Claude Code's control request "stop_task" {task_id}: one background command or subagent stops
void ClaudeEngineSession::stop_task(const std::string& task_id) {
	if (!running() || task_id.empty()) return;
	impl_->write(claude::control_request_line(impl_->next_request_id(), Json::object({ { "subtype", "stop_task" }, { "task_id", Json(task_id) } })));
}

void ClaudeEngineSession::set_model(const std::string& model) {
	if (running())
		impl_->write(claude::control_request_line(impl_->next_request_id(), Json::object({ { "subtype", "set_model" }, { "model", Json(model) } })));
}

void ClaudeEngineSession::set_permission_mode(const std::string& mode) {
	if (running())
		impl_->write(
			claude::control_request_line(impl_->next_request_id(), Json::object({ { "subtype", "set_permission_mode" }, { "mode", Json(mode) } })));
}

// Claude Code's control request "rename_session" {title, source: "host"}: it writes the name to the
// session's transcript itself (a "custom-title" line, what `claude --resume` lists) and answers with
// a session_title_changed message. The editor never writes transcripts.
void ClaudeEngineSession::rename(const std::string& title) {
	if (!running() || title.empty()) return;
	impl_->write(claude::control_request_line(impl_->next_request_id(),
		Json::object({ { "subtype", "rename_session" }, { "title", Json(title) }, { "source", "host" } })));
}

// "generate_session_title" {description, persist}: a small tool-free model call of Claude Code's.
// persist: the title it keeps with the session (an "ai-title" line; the one it already made, or
// the user's name, when it has one: then no call); otherwise a fresh one, not kept.
bool ClaudeEngineSession::generate_title(const std::string& description, bool persist) {
	if (!running() || description.empty()) return false;
	const std::string id = impl_->next_request_id();
	impl_->title_requests[id] = persist;
	impl_->write(claude::control_request_line(id,
		Json::object({ { "subtype", "generate_session_title" }, { "description", Json(description) }, { "persist", Json(persist) } })));
	return true;
}

void ClaudeEngineSession::answer_permission(const std::string& request_id, bool allow, bool always, const std::string& input_json,
	const std::string& suggestions_json, const std::string& deny_message) {
	impl_->write(claude::permission_response_line(request_id, allow, input_json, suggestions_json, always, deny_message));
}

void ClaudeEngineSession::answer_elicitation(const std::string& request_id, bool accept, const std::string& schema_json) {
	impl_->write(claude::elicitation_response_line(request_id, accept, schema_json));
}

void ClaudeEngineSession::answer_questions(const std::string& request_id, const std::string& input_json,
	const std::vector<std::pair<std::string, std::string>>& answers) {
	impl_->write(claude::question_response_line(request_id, input_json, answers));
}

// ---------------------------------------------------------------------------
//  History, configuration, integration
// ---------------------------------------------------------------------------

namespace {
// a session on a remote (docs/remote.md, phase 2): Claude Code there keeps its transcripts in that
// host's ~/.claude/projects (read through the Host); empty while the target is not connected
fs::path remote_projects_dir(const remote::Split& at) {
	const std::shared_ptr<remote::Host> host = remote::host_by_key(at.target.key());
	const std::string home = host ? host->home() : std::string();
	if (home.empty()) return {};
	std::string slug = at.path;
	for (char& c : slug) {
		if (!std::isalnum(static_cast<unsigned char>(c))) c = '-';
	}
	return fs::path(remote::join(at.target, home + "/.claude/projects/" + slug));
}
} // namespace

fs::path ClaudeHistory::sessions_dir(const fs::path& cwd) const {
	if (const std::optional<remote::Split> at = remote::split_path(cwd)) return remote_projects_dir(*at);
	return claude::projects_dir(cwd);
}
fs::path ClaudeHistory::transcript(const fs::path& cwd, const std::string& id) const {
	const fs::path dir = sessions_dir(cwd);
	return dir.empty() ? fs::path() : dir / (id + ".jsonl");
}
fs::path ClaudeHistory::root() const { return claude::claude_home() / "projects"; }
fs::path ClaudeHistory::subagents_dir(const fs::path& session_transcript) const {
	return session_transcript.parent_path() / session_transcript.stem() / "subagents";
}

fs::path ClaudeConfig::config_dir(const fs::path& home) const { return team::claude_dir(home); }
team::ClaudeSetup ClaudeConfig::discover(const fs::path& home, const std::vector<fs::path>& project_roots) const {
	return team::discover(team::claude_dir(home), team::claude_json(home), project_roots);
}
team::SetupText ClaudeConfig::setup_text(const fs::path& home, const std::vector<fs::path>& project_roots) const {
	return team::collect_setup(team::claude_dir(home), project_roots, home);
}

bool ClaudeIntegration::install(std::string& log) { return panels::install_integration(log); }
bool ClaudeIntegration::uninstall(std::string& log) { return panels::uninstall_integration(log); }
bool ClaudeIntegration::installed() const { return panels::load_integration_state().installed; }
bool ClaudeIntegration::outdated() const { return panels::integration_outdated(panels::load_integration_state()); }
fs::path ClaudeIntegration::events_log() const { return panels::events_log(); }

bool ClaudeEngine::available() const {
	if (available_ < 0) available_ = Process::which("claude").empty() ? 0 : 1;
	return available_ == 1;
}
std::unique_ptr<EngineSession> ClaudeEngine::new_session() { return std::make_unique<ClaudeEngineSession>(); }

// ---------------------------------------------------------------------------
//  Registry
// ---------------------------------------------------------------------------

Registry& Registry::get() {
	static Registry registry;
	return registry;
}

void Registry::add(std::unique_ptr<Engine> engine) {
	for (auto& e : engines_) {
		if (e->id() == engine->id()) {
			e = std::move(engine);
			return;
		}
	}
	engines_.push_back(std::move(engine));
}

Engine& Registry::engine(const std::string& id) {
	if (engines_.empty()) register_builtin();
	const std::string& want = id.empty() ? default_ : id;
	for (auto& e : engines_) {
		if (e->id() == want) return *e;
	}
	for (auto& e : engines_) {
		if (e->id() == default_) return *e;
	}
	return *engines_.front();
}

std::vector<EngineProfile> Registry::profiles() const {
	std::vector<EngineProfile> out;
	for (const auto& e : engines_) {
		if (const EngineProfile* known = e->profile_of()) out.push_back(*known);
		else {
			EngineProfile p;
			p.id = e->id();
			p.name = e->name();
			out.push_back(std::move(p));
		}
	}
	return out;
}

std::string Registry::short_name(const std::string& id) {
	const Engine& e = engine(id);
	if (const EngineProfile* p = e.profile_of()) return engine::short_name(*p);
	return e.name();
}

void register_builtin() {
	Registry& r = Registry::get();
	for (const auto& e : r.all()) {
		if (e->id() == "claude") return;
	}
	r.add(std::make_unique<ClaudeEngine>());
}

} // namespace ed::engine
