#include "app/editor_bridge.hpp"
#include "core/log.hpp"
#include "core/brand.hpp"
#include "remote/remote_routines.hpp"
#include "team/team.hpp"
#include "panels/claude_integration.hpp"

#include "app/editor_app.hpp"
#include "flow/flow_center.hpp"
#include "agentmsg/agentmsg_center.hpp"
#include "browser/browser.hpp"
#include "claude/claude_sessions.hpp"
#include "core/files.hpp"
#include "ci/ci_center.hpp"
#include "inbox/inbox.hpp"
#include "routines/routine_center.hpp"
#include "account/account.hpp"
#include "run/containers_center.hpp"
#include "run/run_center.hpp"
#include "editor/document_manager.hpp"
#include "remote/host.hpp"
#include "workspace/workspace.hpp"

#include <algorithm>
#include <format>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace ed {

namespace {

long this_pid() {
#ifdef _WIN32
	return static_cast<long>(GetCurrentProcessId());
#else
	return static_cast<long>(::getpid());
#endif
}

Json text(const std::string& message, bool is_error = false) { return Json::object({ { "text", message }, { "is_error", is_error } }); }

std::string escape_xml(std::string_view s) {
	std::string out;
	for (char c : s) {
		if (c == '&') out += "&amp;";
		else if (c == '<') out += "&lt;";
		else if (c == '>') out += "&gt;";
		else if (c == '"') out += "&quot;";
		else out += c;
	}
	return out;
}

// a tool's path: absolute, or relative to the folder Claude runs in
fs::path tool_path(const Json& params, const char* key) {
	std::string p = params[key].as_string();
	if (p.empty()) return {};
	if (p.size() > 1 && p[0] == '~' && (p[1] == '/' || p[1] == '\\')) p = files::generic(files::home()) + p.substr(1);
	fs::path path(p);
	if (files::is_remote(path)) return fs::path(files::remote_canonical(files::generic(path))); // a remote session's file: one spelling
	if (path.is_relative() && params["cwd"].is_string()) path = fs::path(params["cwd"].as_string()) / path;
	if (files::is_remote(path)) return fs::path(files::remote_canonical(files::generic(path)));
	return path.lexically_normal();
}

// A tool call from a remote (its MCP server, through the remote server's bridge): its paths are that
// host's; the editor's are URIs of the target
Json remote_params(const remote::Target& target, const std::string& home, Json params) {
	auto map = [&](const Json& v) -> Json {
		if (!v.is_string()) return v;
		std::string p = v.as_string();
		if (p.size() > 1 && p[0] == '~' && p[1] == '/' && !home.empty()) p = home + p.substr(1);
		if (p.starts_with("/")) return Json(remote::join(target, p));
		return v;
	};
	for (const char* key : { "cwd", "path", "place" }) {
		if (params.has(key)) params.set(key, map(params[key]));
	}
	if (params["files"].is_array()) {
		Json files_json = Json::array();
		for (const Json& f : params["files"].items()) {
			if (f.is_object() && f.has("path")) {
				Json copy = f;
				copy.set("path", map(f["path"]));
				files_json.push(std::move(copy));
			} else {
				files_json.push(map(f));
			}
		}
		params.set("files", std::move(files_json));
	}
	return params;
}

// what a remote may ask: the MCP tools (not the local daemon's inbox / routine methods)
bool remote_allowed(const std::string& method) {
	static const char* const tools[] = { "ping", "request_approval", "editor_state", "open_file", "show_diff", "mark_for_review", "add_place",
		"set_status", "ask_user", "run_targets", "run_logs", "docker_containers", "pipeline_status", "job_log", "mr_list", "mr_detail", "mr_threads",
		"run_start", "run_stop", "run_restart", "remember", "save_clip", "browser_open", "browser_reload", "browser_screenshot", "browser_console",
		"browser_network_errors", "browser_dom_query", "browser_click", "browser_type", "delegate", "delegation_wait", "delegation_status",
		"delegation_cancel", "run_flow", "flow_wait", "message_agent", "reply", "inbox_agent", "queue_task", "queue_status" };
	for (const char* t : tools)
		if (method == t) return true;
	return false;
}

} // namespace

void EditorBridge::init() {
	// the MCP server of a Claude running on a remote reaches this editor over the connection
	{
		std::weak_ptr<bool> alive = alive_;
		remote::set_ipc_handler([this, alive](const remote::Target& target, const Json& request, std::function<void(Json)> reply) {
			const std::string method = request["method"].as_string();
			// the host's routines service (remote/remote_routines), when its routines are on
			if (method == "inbox_add" || method == "inbox_remove" || method == "daemon_event") {
				Json params = request["params"].is_object() ? request["params"] : Json::object();
				if (!RemoteRoutines::accept(target, method, params)) {
					reply(Json::object({ { "error", "routines do not run on this host for this editor" } }));
					return;
				}
				if (method == "daemon_event") { // the host's service, not this computer's: nothing to take over
					reply(Json::object({ { "result", Json::object() } }));
					return;
				}
				post_ui([this, alive, method, params, reply = std::move(reply)] {
					const auto a = alive.lock();
					if (!a || !*a) return reply(Json::object({ { "error", "the editor is closing" } }));
					dispatch(method, params, reply);
				});
				return;
			}
			if (!remote_allowed(method)) {
				reply(Json::object({ { "error", "not available from a remote: " + method } }));
				return;
			}
			const std::shared_ptr<remote::Host> host = remote::host_by_key(target.key());
			const Json params = remote_params(target, host ? host->home() : std::string(), request["params"].is_object() ? request["params"] : Json::object());
			post_ui([this, alive, method, params, reply = std::move(reply)] {
				const auto a = alive.lock();
				if (!a || !*a) {
					reply(Json::object({ { "error", "the editor is closing" } }));
					return;
				}
				dispatch(method, params, reply);
			});
		});
	}
	endpoint_ = ipc::endpoint_for_this_process();
	std::weak_ptr<bool> alive = alive_;
	std::string error;
	const bool ok = server_.start(endpoint_, [this, alive](const Json& request, ipc::Server::Reply reply) {
		// an IPC thread: everything happens on the UI thread
		const std::string method = request["method"].as_string();
		const Json params = request["params"].is_object() ? request["params"] : Json::object();
		post_ui([this, alive, method, params, reply] {
			const auto a = alive.lock();
			if (!a || !*a) {
				reply(Json::object({ { "error", "the editor is closing" } }));
				return;
			}
			dispatch(method, params, reply);
		});
	}, error);
	if (!ok) {
		log::error_stderr("the MCP bridge is off (" + error + ")");
		endpoint_.clear();
		return;
	}
	// the newest instance, for a Claude started outside the editor
	const fs::path current = ipc::current_file();
	std::error_code ec;
	fs::create_directories(current.parent_path(), ec);
	files::write(current, Json::object({ { "pid", this_pid() }, { "endpoint", endpoint_ },
								  { "exe", files::generic(files::executable_dir()) } })
								  .dump());
}

void EditorBridge::shutdown() {
	*alive_ = false;
	remote::set_ipc_handler({});
	// questions still open: Claude gets an answer rather than waiting forever
	for (Question& q : questions_) q.reply(Json::object({ { "result", text("The editor closed before an answer.", true) } }));
	questions_.clear();
	server_.stop();
	// current.json is this instance's: removed (another instance may have replaced it)
	std::string text_;
	if (files::read(ipc::current_file(), text_)) {
		if (const auto v = Json::parse(text_); v && (*v)["pid"].as_number(-1) == static_cast<double>(this_pid())) {
			std::error_code ec;
			fs::remove(ipc::current_file(), ec);
		}
	}
}

std::vector<std::string> EditorBridge::claude_env(const std::string& session_key) const {
	if (endpoint_.empty()) return {};
	std::vector<std::string> env;
	brand::push_env(env, ipc::kEndpointName, endpoint_);
	if (!session_key.empty()) brand::push_env(env, ipc::kSessionName, session_key);
	// the plugin's hooks write where this editor reads (an editor with another config folder,
	// a test, does not write into the user's log)
	brand::push_env(env, "EVENTS", files::generic(panels::events_log()));
	return env;
}

void EditorBridge::dispatch(const std::string& method, const Json& params, ipc::Server::Reply reply) {
	// --- the routines' background service (daemon/) and its notifications ---
	if (method == "inbox_add") {
		inbox::Item it;
		if (!inbox::from_json(params["item"], it)) {
			reply(Json::object({ { "error", "no item" } }));
			return;
		}
		app_.inbox().add(std::move(it), params["notify"].as_bool(true));
		reply(Json::object({ { "result", Json::object() } }));
		return;
	}
	if (method == "inbox_remove") {
		app_.inbox().remove_kept(params["id"].as_string());
		reply(Json::object({ { "result", Json::object() } }));
		return;
	}
	// odin://auth?... opened by the system (Windows / Linux start a second odin-editor with it): the sign-in in progress
	if (method == "auth_callback") {
		app_.account().handle_url(params["url"].as_string());
		reply(Json::object({ { "result", Json::object() } }));
		return;
	}
	if (method == "open_inbox") {
		app_.inbox().open_item(params["id"].as_string());
		reply(Json::object({ { "result", Json::object() } }));
		return;
	}
	if (method == "daemon_event") {
		app_.routines().on_daemon_event(params["what"].as_string());
		reply(Json::object({ { "result", Json::object() } }));
		return;
	}
	// the embedded browser's tools (src/browser): they answer when the page did
	if (method.starts_with("browser_")) {
		app_.browser().tool(method, params, [reply = std::move(reply)](Json result) { reply(Json::object({ { "result", std::move(result) } })); });
		return;
	}
	if (method == "ping") {
		reply(Json::object({ { "result", Json::object({ { "pid", this_pid() } }) } }));
		return;
	}
	// multi-engine orchestration (src/flow): delegate, delegation_*, run_flow, flow_wait
	if (app_.flows().dispatch(method, params, reply)) return;
	// agent-to-agent messages and queues (src/agentmsg): message_agent, reply, inbox_agent, queue_task, queue_status
	if (app_.agentmsg().dispatch(method, params, reply)) return;
	if (method == "ask_user") {
		Question q;
		q.session = app_.claude().resolve_session(params["session"].as_string(), fs::path(params["cwd"].as_string()));
		q.question = params["question"].as_string();
		for (const Json& o : params["options"].items()) {
			if (o.is_string() && !o.as_string().empty()) q.options.push_back(o.as_string());
		}
		q.timeout_s = std::clamp(params["timeout_s"].as_int(600), 5, 24 * 3600);
		q.reply = std::move(reply);
		if (q.question.empty()) {
			q.reply(text("ask_user needs a question.", true));
			return;
		}
		ask(std::move(q));
		return;
	}
	if (method == "request_approval") {
		Inbox::Approval a;
		a.session = app_.claude().resolve_session(params["session"].as_string(), fs::path(params["cwd"].as_string()));
		a.title = params["title"].as_string();
		a.body = params["body"].as_string();
		for (const Json& o : params["actions"].items()) {
			if (o.is_string() && !o.as_string().empty()) a.actions.push_back(o.as_string());
		}
		a.timeout_s = std::clamp(params["timeout_s"].as_int(3600), 10, 7 * 24 * 3600);
		if (a.title.empty()) {
			reply(Json::object({ { "result", text("request_approval needs a title.", true) } }));
			return;
		}
		a.reply = std::move(reply);
		app_.inbox().request_approval(std::move(a));
		return;
	}
	if (method == "docker_containers") {
		const bool all = params["all"].as_bool(true);
		app_.containers().containers_json(all, params["project"].as_string(), [reply = std::move(reply)](Json list) {
			reply(Json::object({ { "result", text(list.dump()) } }));
		});
		return;
	}
	if (method == "pipeline_status" || method == "job_log" || method == "mr_list" || method == "mr_detail" || method == "mr_threads") {
		fs::path dir = params["path"].is_string() && !params["path"].as_string().empty() ? fs::path(params["path"].as_string()) : fs::path(params["cwd"].as_string());
		if (dir.is_relative() && params["cwd"].is_string()) dir = fs::path(params["cwd"].as_string()) / dir;
		if (dir.empty()) dir = app_.workspace().current_root();
		auto answer = [reply = std::move(reply)](std::string out, bool error) { reply(Json::object({ { "result", text(out, error) } })); };
		auto number = [&](const char* key) { return static_cast<long long>(params[key].as_number(0)); };
		if (method == "pipeline_status") app_.ci().pipeline_status(dir, params["ref"].as_string(), number("pipeline"), std::move(answer));
		else if (method == "job_log") app_.ci().job_log(dir, number("job"), number("project"), params["tail"].as_int(200), params["grep"].as_string(), std::move(answer));
		else if (method == "mr_list") app_.ci().mr_list(dir, params["scope"].as_string(), std::move(answer));
		else if (method == "mr_detail") app_.ci().mr_detail(dir, number("iid"), true, false, std::move(answer));
		else app_.ci().mr_detail(dir, number("iid"), true, !params["all"].as_bool(), std::move(answer));
		return;
	}
	if (method == "run_logs") {
		// container:<name>: any Docker container's log (docker logs)
		if (const std::string& target = params["target"].as_string(); target.starts_with("container:")) {
			const std::string name = target.substr(10);
			if (name.empty()) {
				reply(Json::object({ { "result", text("container: needs a container name (docker_containers lists them).", true) } }));
				return;
			}
			app_.containers().logs(name, params["tail"].as_int(200), params["since_seconds"].as_int(0), params["grep"].as_string(),
				[reply = std::move(reply), name](std::string log) { reply(Json::object({ { "result", text("Log of container " + name + ":\n" + log) } })); });
			return;
		}
		// a Compose service's logs come from docker: the answer comes later
		std::string error;
		const run::Target* t = app_.run_center().resolve(params["target"].as_string(), error);
		if (!t) {
			reply(Json::object({ { "result", text(error, true) } }));
			return;
		}
		const std::string name = t->name;
		app_.run_center().logs(*t, params["tail"].as_int(200), params["since_seconds"].as_int(0), params["grep"].as_string(),
			[reply = std::move(reply), name](std::string log) {
				if (log.empty()) log = "(no output yet)\n";
				reply(Json::object({ { "result", text("Log of " + name + ":\n" + log) } }));
			});
		return;
	}
	Json result;
	if (method == "run_targets") result = run_targets();
	else if (method == "run_start" || method == "run_stop" || method == "run_restart") result = run_action(method, params);
	else if (method == "editor_state") result = editor_state(params);
	else if (method == "open_file") result = open_file(params);
	else if (method == "show_diff") result = show_diff(params);
	else if (method == "mark_for_review") result = mark_for_review(params);
	else if (method == "add_place") result = add_place(params);
	else if (method == "set_status") result = set_status(params);
	else if (method == "save_clip") {
		const std::string key = app_.claude().resolve_session(params["session"].as_string(), fs::path(params["cwd"].as_string()));
		const std::string clip = params["text"].as_string();
		if (key.empty()) result = text("No Claude session of the editor matches this one: open it in the editor first.", true);
		else if (clip.find_first_not_of(" \t\r\n") == std::string::npos) result = text("save_clip needs a text.", true);
		else {
			claude::ClipList* list = app_.claude().clips_of(key);
			claude::Clip c;
			c.text = clip;
			c.label = params["label"].as_string();
			c.source = "Claude";
			if (list && !list->add(std::move(c)).empty()) {
				list->save();
				app_.claude().clips_changed(key);
				result = text(std::format("Saved to the session's clips ({} now).", list->items().size()));
			} else {
				result = text("Could not save the clip.", true);
			}
		}
	}
	else if (method == "remember") {
		const std::string id = params["teammate"].as_string();
		const std::string note = params["text"].as_string();
		result = app_.team().remember(id, note) ? text("Noted for " + id + ".") : text("No teammate named " + id + ", or an empty note.", true);
	}
	else {
		reply(Json::object({ { "error", "unknown method: " + method } }));
		return;
	}
	reply(Json::object({ { "result", std::move(result) } }));
}

Json EditorBridge::editor_state(const Json& params) {
	Json out = Json::object();
	const std::string key = app_.claude().resolve_session(params["session"].as_string(), fs::path(params["cwd"].as_string()));
	if (!key.empty()) {
		Json session = Json::object({ { "title", app_.claude().session_title(key) }, { "folder", files::generic(app_.claude().session_folder(key)) },
			{ "is_context", key == app_.claude().context_session() } });
		if (const auto* st = app_.claude().session_status(key)) session.set("status", st->text);
		out.set("session", std::move(session));
	}
	Json roots = Json::array();
	for (const WorkspaceRoot& r : app_.workspace().roots().list()) roots.push(files::generic(r.path));
	out.set("workspace_folders", std::move(roots));
	Json tabs = Json::array();
	for (const auto& doc : app_.docs().all()) {
		if (!doc->untitled()) tabs.push(files::generic(doc->path()));
	}
	out.set("open_files", std::move(tabs));
	if (Document* doc = app_.docs().current(); doc && !doc->untitled()) {
		const TextPos pos = doc->cursor();
		Json active = Json::object({ { "path", files::generic(doc->path()) }, { "line", pos.line + 1 }, { "column", pos.column + 1 },
			{ "language", doc->language() }, { "modified", doc->modified() } });
		TextRange range;
		if (doc->selection(range)) {
			std::string sel = doc->selected_text();
			if (sel.size() > 4000) sel = sel.substr(0, 4000) + "\n[...truncated]";
			active.set("selection", Json::object({ { "from_line", range.from.line + 1 }, { "to_line", range.to.line + 1 }, { "text", sel } }));
		}
		out.set("active_file", std::move(active));
	}
	Json places = Json::array();
	for (const auto& p : app_.claude().working_projects()) {
		if (p.root.empty()) continue;
		places.push(Json::object({ { "path", files::generic(p.root) }, { "branch", p.branch }, { "worktree", p.worktree },
			{ "changed_files", p.changed }, { "added", p.added }, { "removed", p.removed } }));
	}
	out.set("places", std::move(places));
	return out;
}

Json EditorBridge::open_file(const Json& params) {
	const fs::path path = tool_path(params, "path");
	std::error_code ec;
	if (path.empty() || !fs::is_regular_file(path, ec)) return text("No such file: " + files::generic(path), true);
	const int line = std::max(1, params["line"].as_int(1));
	const int line_end = std::max(line, params["line_end"].as_int(line));
	Document* doc = app_.docs().open_at(path, { line - 1, 0 });
	if (!doc) return text("Cannot open " + files::generic(path), true);
	if (params.has("line")) {
		const int last = std::min(line_end - 1, std::max(0, doc->line_count() - 1));
		doc->select({ line - 1, 0 }, { last, static_cast<int>(doc->line(last).size()) });
		doc->scroll_to_line(line - 1);
	}
	doc->focus();
	Rwindow_focus(app_.window());
	return text(std::format("Opened {} at line {}", files::generic(path), line));
}

Json EditorBridge::show_diff(const Json& params) {
	const std::string key = app_.claude().resolve_session(params["session"].as_string(), fs::path(params["cwd"].as_string()));
	if (key.empty()) return text("No Claude session of the editor matches this one.", true);
	std::string message;
	const bool ok = app_.claude().show_session_diff(key, tool_path(params, "path"), tool_path(params, "place"), message);
	return text(message, !ok);
}

Json EditorBridge::mark_for_review(const Json& params) {
	const std::string key = app_.claude().resolve_session(params["session"].as_string(), fs::path(params["cwd"].as_string()));
	if (key.empty()) return text("No Claude session of the editor matches this one: open it in the editor first.", true);
	std::vector<ClaudeSessions::ReviewMark> marks;
	for (const Json& f : params["files"].items()) {
		Json one = f.is_object() ? f : Json::object({ { "path", f } });
		if (params["cwd"].is_string()) one.set("cwd", params["cwd"]);
		const fs::path path = tool_path(one, "path");
		if (path.empty()) continue;
		ClaudeSessions::ReviewMark m;
		m.path = files::generic(path);
		m.note = f["note"].as_string();
		marks.push_back(std::move(m));
	}
	if (marks.empty()) return text("mark_for_review needs files: [{path, note}].", true);
	const size_t n = marks.size();
	app_.claude().mark_for_review(key, std::move(marks), params["summary"].as_string());
	return text(std::format("{} file{} marked for review in the editor (top of the session's AI CHANGES, flagged).", n, n == 1 ? "" : "s"));
}

Json EditorBridge::add_place(const Json& params) {
	const std::string key = app_.claude().resolve_session(params["session"].as_string(), fs::path(params["cwd"].as_string()));
	if (key.empty()) return text("No Claude session of the editor matches this one.", true);
	std::string message;
	const bool ok = app_.claude().add_session_place(key, tool_path(params, "path"), message);
	return text(message, !ok);
}

Json EditorBridge::run_targets() {
	RunCenter& run = app_.run_center();
	const Json list = run.targets_json();
	if (list.size() == 0)
		return text("Nothing to run in the user's places: no docker-compose.yml / compose.yaml, Go main package, Spring Boot "
					"(Maven / Gradle) or [[run]] target in editor.toml.");
	std::string out = "Run targets (id, name, kind, state, ports):\n";
	for (const Json& t : list.items()) {
		out += std::format("- {} | {} | {} | {}", t["id"].as_string(), t["name"].as_string(), t["kind"].as_string(), t["state"].as_string());
		std::string ports;
		for (const Json& p : t["ports"].items()) ports += (ports.empty() ? "" : ", ") + p.as_string();
		if (!ports.empty()) out += " | ports " + ports;
		if (t["exit_code"].is_number()) out += std::format(" | exit {}", t["exit_code"].as_int());
		out += "\n";
	}
	return text(out);
}

Json EditorBridge::run_action(const std::string& method, const Json& params) {
	RunCenter& run = app_.run_center();
	std::string error;
	const run::Target* t = run.resolve(params["target"].as_string(), error);
	if (!t) return text(error, true);
	if (method == "run_start") return text(run.start(*t, params["rebuild"].as_bool()));
	if (method == "run_stop") return text(run.stop(*t));
	return text(run.restart(*t, params["rebuild"].as_bool()));
}

Json EditorBridge::set_status(const Json& params) {
	const std::string key = app_.claude().resolve_session(params["session"].as_string(), fs::path(params["cwd"].as_string()));
	if (key.empty()) return text("No Claude session of the editor matches this one.", true);
	ClaudeSessions::AgentStatus status;
	status.text = params["text"].as_string();
	status.state = params["state"].as_string_or("working");
	if (status.state != "working" && status.state != "waiting" && status.state != "done" && status.state != "error") status.state = "working";
	app_.claude().set_session_status(key, status);
	return text("Status shown: " + status.text);
}

// ---------------------------------------------------------------------------
//  ask_user: a dialog in front of the user; the tool call waits for it
// ---------------------------------------------------------------------------

void EditorBridge::ask(Question question) {
	questions_.push_back(std::move(question));
	if (!asking_) show_next_question();
}

void EditorBridge::show_next_question() {
	if (asking_ || questions_.empty()) return;
	const Question& q = questions_.front();
	const std::string who = q.session.empty() ? std::string("Claude") : app_.claude().session_title(q.session);
	std::string options_xml;
	for (size_t i = 0; i < q.options.size(); ++i) {
		options_xml += std::format(R"(<Button Name="ask.option.{}" Style="Flat" Slot.HAlign="Left">&#x203A;  {}</Button>)", i, escape_xml(q.options[i]));
	}
	const std::string xml = std::format(
		R"(<Border Class="overlay" Padding="16" MinWidth="480" MaxWidth="680">
			<VBox Spacing="10">
				<HBox Spacing="8">
					<Label Class="section">&#x2726;  CLAUDE ASKS</Label>
					<Label Class="muted" Slot.Fill="1">{}</Label>
				</HBox>
				<Label Wrap="true" TextSize="15">{}</Label>
				<VBox Name="ask.options" Spacing="4">{}</VBox>
				<TextInput Name="ask.input" Placeholder="{}"/>
				<HBox Spacing="8">
					<Label Name="ask.timer" Class="dim" Slot.VAlign="Center" Slot.Fill="1"/>
					<Button Name="ask.decline" Style="Flat">Decline</Button>
					<Button Name="ask.send" Style="Primary">Answer</Button>
				</HBox>
			</VBox>
		</Border>)",
		escape_xml(who), escape_xml(q.question), options_xml, q.options.empty() ? "Your answer" : "Or type another answer");
	dialog_ = Rwidget_create_from_xml(xml.c_str(), xml.size());
	if (dialog_ == R_INVALID_ID) {
		finish_question(text("The editor could not show the question.", true));
		return;
	}
	asking_ = true;
	shown_options_ = q.options;
	answer_input_ = Rwidget_find(dialog_, "ask.input");
	for (size_t i = 0; i < q.options.size(); ++i) {
		const Rid b = Rwidget_find(dialog_, std::format("ask.option.{}", i).c_str());
		Rwidget_set_user_handle(b, reinterpret_cast<void*>(static_cast<uintptr_t>(i + 2)));
		Rbutton_set_clicked_callback(b, &EditorBridge::on_option_clicked, this);
	}
	Rwidget_set_user_handle(Rwidget_find(dialog_, "ask.send"), reinterpret_cast<void*>(static_cast<uintptr_t>(1)));
	Rbutton_set_clicked_callback(Rwidget_find(dialog_, "ask.send"), &EditorBridge::on_option_clicked, this);
	Rwidget_set_user_handle(Rwidget_find(dialog_, "ask.decline"), nullptr);
	Rbutton_set_clicked_callback(Rwidget_find(dialog_, "ask.decline"), &EditorBridge::on_option_clicked, this);
	Rtext_input_set_committed_callback(answer_input_, [](Rid input, const char*, void*) { Rdialog_close(input, 1); }, nullptr);
	set_text(Rwidget_find(dialog_, "ask.timer"), std::format("waits {} min", (q.timeout_s + 59) / 60));
	// the session's tab comes forward: the question is about its work
	if (!q.session.empty()) app_.claude().open_session(q.session);
	Rwindow_focus(app_.window());
	Rdialog_open(app_.window(), dialog_, &EditorBridge::on_question_closed, this);
	Rwidget_focus(answer_input_);
	question_timer_.start(static_cast<double>(q.timeout_s), false, [this] {
		if (dialog_ != R_INVALID_ID) Rdialog_close(dialog_, -1);
	});
}

void EditorBridge::on_option_clicked(Rid button, void*) {
	const auto handle = reinterpret_cast<uintptr_t>(Rwidget_get_user_handle(button));
	Rdialog_close(button, static_cast<int>(handle)); // 0 decline, 1 the typed answer, 2.. an option
}

void EditorBridge::on_question_closed(Rid, int result, void* user_data) {
	auto* self = static_cast<EditorBridge*>(user_data);
	std::string typed;
	if (self->answer_input_ != R_INVALID_ID) {
		const char* t = Rtext_input_get_text(self->answer_input_);
		typed = t ? t : "";
	}
	Json answer;
	if (result >= 2 && static_cast<size_t>(result - 2) < self->shown_options_.size()) {
		answer = Json::object({ { "text", "The user answered: " + self->shown_options_[static_cast<size_t>(result - 2)] }, { "is_error", false } });
	} else if (result == 1 && !typed.empty()) {
		answer = Json::object({ { "text", "The user answered: " + typed }, { "is_error", false } });
	} else if (result == -1) {
		answer = text("The user did not answer in time. Go on with your best judgement or ask again later.", false);
	} else {
		answer = text("The user declined to answer.", false);
	}
	self->dialog_ = R_INVALID_ID;
	self->answer_input_ = R_INVALID_ID;
	self->finish_question(std::move(answer));
}

void EditorBridge::finish_question(Json answer) {
	question_timer_.cancel();
	if (!questions_.empty()) {
		questions_.front().reply(Json::object({ { "result", std::move(answer) } }));
		questions_.pop_front();
	}
	asking_ = false;
	// the next question after this frame (the dialog is still closing)
	std::weak_ptr<bool> alive = alive_;
	post_ui([this, alive] {
		if (const auto a = alive.lock(); a && *a) show_next_question();
	});
}

void EditorBridge::answer_question(const std::string& answer, bool decline) {
	if (dialog_ == R_INVALID_ID) return;
	if (!decline && answer_input_ != R_INVALID_ID) Rtext_input_set_text(answer_input_, answer.c_str());
	Rdialog_close(dialog_, decline ? 0 : 1);
}

} // namespace ed
