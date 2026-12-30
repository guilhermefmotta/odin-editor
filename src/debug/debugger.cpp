#include "debug/debugger.hpp"

#include "app/editor_app.hpp"
#include "app/layout.hpp"
#include "core/files.hpp"
#include "core/ui_kit.hpp"
#include "debug/dap_client.hpp"
#include "core/process.hpp"
#include "remote/host.hpp"
#include "editor/document_manager.hpp"
#include "plugins/plugin_contrib.hpp"
#include "workspace/workspace.hpp"

#include <algorithm>
#include <format>

namespace ed {


namespace {

constexpr size_t kConsoleLimit = 256 * 1024;

const char* state_name(Debugger::State state) {
	switch (state) {
	case Debugger::State::Starting: return "STARTING";
	case Debugger::State::Running: return "RUNNING";
	case Debugger::State::Stopped: return "PAUSED";
	default: return "IDLE";
	}
}

std::string one_line(std::string text) {
	std::replace(text.begin(), text.end(), '\n', ' ');
	if (text.size() > 200) text = text.substr(0, 197) + "...";
	return text;
}

std::vector<std::string> split_args(const std::string& text) {
	std::vector<std::string> out;
	std::string current;
	bool quoted = false;
	for (char c : text) {
		if (c == '"') quoted = !quoted;
		else if (c == ' ' && !quoted) {
			if (!current.empty()) out.push_back(std::move(current));
			current.clear();
		} else current += c;
	}
	if (!current.empty()) out.push_back(std::move(current));
	return out;
}

} // namespace

Debugger::Debugger(EditorApp& app) : Module(app) {}
Debugger::~Debugger() = default;

// ---------------------------------------------------------------------------
//  Setup
// ---------------------------------------------------------------------------

void Debugger::init() {
	const Rid page = app_.widget("sb.debug");
	const std::string panel_path = files::generic(app_.ui_dir() / "panels" / "debug.xml");
	panel_ = Rwidget_create_from_xml_file(panel_path.c_str());
	if (panel_ != R_INVALID_ID && page != R_INVALID_ID) {
		Rwidget_add_child(page, panel_);
		Rslot_set_fill(panel_, 1.0f);
	}
	const std::string console_path = files::generic(app_.ui_dir() / "panels" / "debug_console.xml");
	console_ = Rwidget_create_from_xml_file(console_path.c_str());
	// a tab of the bottom panel only once a session starts (show_console); its ✕ hides it, the console stays
	app_.layout().bottom().keep(console_, "Debug Console");
	// another workspace: its breakpoints and launch configurations
	app_.workspace().on_changed([this](bool switched) {
		if (!switched) return;
		breakpoints_loaded_ = false;
		ensure_breakpoints_loaded();
		reload_configs();
		refresh_breakpoint_list();
		refresh_markers();
	});
	// a file opened later shows its breakpoints
	app_.docs().on_opened([this](Document&) {
		if (app_.workspace().folder().empty()) return;
		ensure_breakpoints_loaded();
		refresh_markers();
	});
	auto find = [](Rid scope, const char* name) { return scope == R_INVALID_ID ? R_INVALID_ID : find_widget(scope, name); };
	state_label_ = find(panel_, "debug.state");
	state_box_ = find(panel_, "debug.state.box");
	location_ = find(panel_, "debug.location");
	config_combo_ = find(panel_, "debug.config");
	adapter_label_ = find(panel_, "debug.adapter");
	stack_tree_ = find(panel_, "debug.stack");
	frames_count_ = find(panel_, "debug.frames.count");
	vars_tree_ = find(panel_, "debug.vars");
	watch_tree_ = find(panel_, "debug.watch");
	watch_input_ = find(panel_, "debug.watch.input");
	bp_list_ = find(panel_, "debug.breakpoints");
	bp_count_ = find(panel_, "debug.breakpoints.count");
	console_out_ = find(console_, "debug.console.out");
	console_in_ = find(console_, "debug.console.in");

	if (stack_tree_ != R_INVALID_ID) Rtree_view_set_selection_changed_callback(stack_tree_, &Debugger::on_stack_selected, this);
	for (Rid tree : { vars_tree_, watch_tree_ }) {
		if (tree != R_INVALID_ID) Rwidget_set_event_callback(tree, &Debugger::on_tree_event, this);
	}
	if (bp_list_ != R_INVALID_ID) Rlist_view_set_activated_callback(bp_list_, &Debugger::on_breakpoint_activated, this);
	if (app_.code_font() != R_INVALID_ID && console_out_ != R_INVALID_ID) Rtext_editor_set_font(console_out_, app_.code_font(), 12.5f);

	// keys of the Odin editor (input.odin: F5, Shift+F5, F9, F10, F11, Shift+F11, Ctrl+E)
	auto& c = app_.commands();
	auto active = [this] { return state_ != State::Idle; };
	c.add("debug.toggle_breakpoint", "Debug: Toggle Breakpoint", "F9", [this] { toggle_breakpoint(); });
	c.add("debug.continue", "Debug: Start / Continue", "F5", [this] { start_or_continue(); });
	c.add("debug.stop", "Debug: Stop", "Shift+F5", [this] { stop(); }, active);
	c.add("debug.restart", "Debug: Restart", "Mod+Shift+F5", [this] { restart(); }, active);
	c.add("debug.pause", "Debug: Pause", "F6", [this] { pause(); }, active);
	c.add("debug.next", "Debug: Step Over", "F10", [this] { step("next"); }, active);
	c.add("debug.step_in", "Debug: Step Into", "F11", [this] { step("stepIn"); }, active);
	c.add("debug.step_out", "Debug: Step Out", "Shift+F11", [this] { step("stepOut"); }, active);
	c.add("debug.evaluate", "Debug: Evaluate Expression...", "Mod+E", [this] { evaluate_prompt(); });
	c.add("debug.attach_tcp", "Debug: Attach to Adapter (host:port)...", "", [this] { attach_tcp_prompt(); });
	c.add("debug.clear_breakpoints", "Debug: Remove All Breakpoints", "", [this] {
		ensure_breakpoints_loaded();
		std::vector<std::string> paths;
		for (const auto& [path, lines] : breakpoints_.all()) paths.push_back(path);
		breakpoints_.clear();
		if (client_ && configured_) {
			for (const auto& path : paths) send_breakpoints(path);
		}
		refresh_breakpoint_list();
		refresh_markers();
	});
	c.add("debug.reload_configs", "Debug: Reload Launch Configurations", "", [this] { reload_configs(); });
	c.add("debug.console_eval", "Debug: Evaluate Console Input", "", [this] {
		const char* text = console_in_ != R_INVALID_ID ? Rtext_input_get_text(console_in_) : nullptr;
		if (!text || !*text) return;
		const std::string expression = text;
		Rtext_input_set_text(console_in_, "");
		evaluate(expression, "repl");
	});
	c.add("debug.console", "Debug: Show Console", "", [this] { show_console(); });
	c.add("debug.console_clear", "Debug: Clear Console", "", [this] {
		console_text_.clear();
		if (console_out_ != R_INVALID_ID) Rtext_editor_set_text(console_out_, "");
	});
	c.add("debug.watch_add", "Debug: Add Watch Expression", "", [this] {
		const char* text = watch_input_ != R_INVALID_ID ? Rtext_input_get_text(watch_input_) : nullptr;
		if (!text || !*text) return;
		watches_.emplace_back(text);
		Rtext_input_set_text(watch_input_, "");
		refresh_watches();
	});
	c.add("debug.watch_remove", "Debug: Remove Watch Expression", "", [this] {
		const Rid item = watch_tree_ != R_INVALID_ID ? Rtree_view_get_selected_item(watch_tree_) : R_INVALID_ID;
		if (item == R_INVALID_ID) return;
		// the top-level items of the watch tree are the expressions, in order
		Rid top = item;
		while (Rtree_item_get_parent(top) != R_INVALID_ID) top = Rtree_item_get_parent(top);
		for (int i = 0; i < Rtree_view_get_item_count(watch_tree_); ++i) {
			if (Rtree_view_get_item(watch_tree_, i) == top && i < static_cast<int>(watches_.size())) {
				watches_.erase(watches_.begin() + i);
				break;
			}
		}
		refresh_watches();
	});

	set_state(State::Idle);
	// after the session restore opened the workspace (same frame, before the loop sleeps)
	post_ui([this] {
		reload_configs();
		ensure_breakpoints_loaded();
		refresh_breakpoint_list();
		refresh_markers();
	});
}

void Debugger::shutdown() {
	console_timer_.cancel();
	stop_timer_.cancel();
	if (client_) {
		client_->close();
		client_.reset();
	}
}

// ---------------------------------------------------------------------------
//  Configurations and breakpoints
// ---------------------------------------------------------------------------

void Debugger::ensure_breakpoints_loaded() {
	const fs::path& folder = app_.workspace().folder();
	if (breakpoints_loaded_ && folder == breakpoints_for_) return;
	breakpoints_.load(folder);
	breakpoints_for_ = folder;
	breakpoints_loaded_ = true;
}

void Debugger::reload_configs() {
	const fs::path folder = app_.workspace().folder();
	if (files::is_remote(folder)) {
		// a remote workspace (docs/remote.md, phase 3): its launch.toml / editor.toml read there, on
		// a worker; the user's own editor.toml adds its adapters
		const int generation = ++configs_generation_;
		run_async([this, folder, generation, user = Config::user_file()] {
			auto loaded = std::make_shared<dap::DebugConfigs>(dap::DebugConfigs::load(folder, user));
			post_ui([this, loaded, generation] {
				if (generation != configs_generation_) return;
				configs_ = std::move(*loaded);
				fill_configs();
			});
		});
		return;
	}
	configs_ = dap::DebugConfigs::load(folder, Config::user_file());
	fill_configs();
}

std::vector<std::string> Debugger::adapter_ids() const {
	std::vector<std::string> out;
	for (const dap::AdapterConfig& a : configs_.adapters) out.push_back(a.id);
	return out;
}

void Debugger::fill_configs() {
	// the enabled plugins' debug adapters (src/plugins), after the configured ones of the same type
	for (const plugins::Live& l : plugins::live()) {
		for (const plugins::DapAdapter& d : l.dap) {
			if (configs_.adapter(d.type)) continue;
			dap::AdapterConfig a;
			a.id = d.type;
			a.command.push_back(plugins::resolve_command(l.dir, d.command));
			for (const std::string& arg : plugins::resolve_args(l.dir, d.args)) a.command.push_back(arg);
			a.languages = d.languages;
			configs_.adapters.push_back(std::move(a));
		}
	}
	if (config_combo_ == R_INVALID_ID) return;
	const int selected = Rcombo_box_get_selected(config_combo_);
	Rcombo_box_clear_items(config_combo_);
	for (const auto& launch : configs_.launches) Rcombo_box_add_item(config_combo_, launch.name.c_str());
	Rcombo_box_add_item(config_combo_, "Debug a program...");
	const int count = static_cast<int>(configs_.launches.size()) + 1;
	Rcombo_box_set_selected(config_combo_, selected >= 0 && selected < count ? selected : 0);
}

std::optional<dap::LaunchConfig> Debugger::choose_launch() {
	reload_configs();
	const int index = config_combo_ != R_INVALID_ID ? Rcombo_box_get_selected(config_combo_) : 0;
	if (index >= 0 && index < static_cast<int>(configs_.launches.size())) return configs_.launches[static_cast<size_t>(index)];
	// nothing configured: ask for the program, as "Debug Current File" would need one anyway
	const fs::path& folder = app_.workspace().folder();
	std::string guess = last_program_;
	if (guess.empty() && !folder.empty()) guess = files::generic(folder / "build" / folder.filename());
	const auto answer = prompt_text(app_.window(), "Debug a program", "Program and arguments (add a [[launch]] to editor.toml to skip this)", guess);
	if (!answer || answer->empty()) return std::nullopt;
	auto parts = split_args(*answer);
	if (parts.empty()) return std::nullopt;
	last_program_ = *answer;
	dap::LaunchConfig launch;
	launch.name = "Debug " + files::name_of(parts.front());
	launch.program = parts.front();
	launch.args.assign(parts.begin() + 1, parts.end());
	launch.cwd = files::generic(folder);
	return launch;
}

void Debugger::toggle_breakpoint() {
	Document* doc = app_.docs().current();
	if (!doc || doc->untitled()) {
		app_.status("Breakpoints need a saved file.");
		return;
	}
	ensure_breakpoints_loaded();
	const std::string path = files::generic(doc->path());
	const int line = doc->cursor().line + 1;
	const bool set = breakpoints_.toggle(path, line);
	app_.status("{} breakpoint at {}:{}", set ? "Set" : "Removed", doc->name(), line);
	if (client_ && configured_) send_breakpoints(path);
	refresh_breakpoint_list();
	refresh_markers();
}

void Debugger::send_breakpoints(const std::string& path) {
	if (!client_) return;
	Json args = Json::object();
	args.member("source").set("path", path);
	args.member("source").set("name", files::name_of(path));
	Json list = Json::array();
	Json lines = Json::array();
	for (int line : breakpoints_.lines(path)) {
		Json bp = Json::object();
		bp.set("line", line);
		list.push(bp);
		lines.push(line);
	}
	args.set("breakpoints", list);
	args.set("lines", lines);
	args.set("sourceModified", false);
	const std::vector<int> asked(breakpoints_.lines(path).begin(), breakpoints_.lines(path).end());
	client_->request("setBreakpoints", args, [this, path, asked](bool ok, const Json& body, const std::string& message) {
		if (!ok) {
			append_console("setBreakpoints failed: " + message + "\n");
			return;
		}
		// the adapter may move a breakpoint to the next line with code
		const auto& result = body["breakpoints"].items();
		bool moved = false;
		for (size_t i = 0; i < result.size() && i < asked.size(); ++i) {
			const int real = result[i]["line"].as_int(asked[i]);
			if (result[i]["verified"].as_bool() && real != asked[i]) {
				breakpoints_.move(path, asked[i], real);
				moved = true;
			}
		}
		if (moved) {
			refresh_breakpoint_list();
			refresh_markers();
		}
	});
}

// ---------------------------------------------------------------------------
//  Session
// ---------------------------------------------------------------------------

void Debugger::start_or_continue() {
	if (state_ == State::Stopped) {
		Json args = Json::object();
		args.set("threadId", stopped_thread_);
		client_->request("continue", args);
		set_state(State::Running);
		return;
	}
	if (state_ != State::Idle) return;
	if (auto launch = choose_launch()) start(*launch);
}

void Debugger::start(const dap::LaunchConfig& chosen) {
	if (state_ != State::Idle) return;
	const auto launch = std::optional<dap::LaunchConfig>(chosen);
	ensure_breakpoints_loaded();
	app_.status("Starting the debug adapter...");
	set_state(State::Starting);
	// finding the adapter runs programs (`command -v`, xcrun): off the UI thread
	const fs::path remote_folder = files::is_remote(app_.workspace().folder()) ? app_.workspace().folder() : fs::path();
	run_async([this, launch = *launch, configs = configs_, remote_folder] {
		std::optional<dap::AdapterConfig> adapter;
		if (!launch.adapter.empty()) {
			if (const auto* a = configs.adapter(launch.adapter)) adapter = *a;
		}
		if (!adapter && !configs.adapters.empty() && launch.adapter.empty()) adapter = configs.adapters.front();
		if (!remote_folder.empty()) {
			// a remote workspace: the adapter runs there (or listens there: port = ...); lldb-dap
			// when its login shell has one and nothing is configured
			if (!adapter && launch.port <= 0) {
				const ProcessResult r = Process::run({ "sh", "-c", "command -v lldb-dap || command -v lldb-vscode" }, remote_folder);
				std::string found = r.started && r.exit_code == 0 ? r.out.substr(0, r.out.find('\n')) : std::string();
				if (!found.empty()) adapter = dap::AdapterConfig{ "lldb", { found }, { "c", "cpp" } };
			}
			if (!adapter && launch.port > 0) adapter = dap::AdapterConfig{ "tcp", { "tcp" }, {} };
			post_ui([this, launch, adapter, remote_folder] {
				if (state_ != State::Starting) return;
				if (!adapter || adapter->command.empty()) {
					set_state(State::Idle);
					app_.status("No debug adapter on {}: add [[dap.adapters]] (e.g. command = [\"python3\", \"-m\", \"debugpy.adapter\"]) or attach "
								"to `dlv dap --listen=127.0.0.1:2345` there with port = 2345 in [[launch]].",
						files::remote_base(files::generic(remote_folder)));
					return;
				}
				begin(launch, *adapter);
			});
			return;
		}
		if (!adapter || (adapter->id == "lldb" && adapter->command == std::vector<std::string>{ "lldb-dap" })) {
			// the configured lldb-dap may only exist through xcrun
			if (auto found = dap::detect_default_adapter()) {
				if (!adapter || found->id == adapter->id) adapter = found;
			}
		}
		post_ui([this, launch, adapter] {
			if (state_ != State::Starting) return;
			if (!adapter || adapter->command.empty()) {
				set_state(State::Idle);
				app_.status("No debug adapter: install lldb-dap or add [[dap.adapters]] to editor.toml.");
				return;
			}
			begin(launch, *adapter);
		});
	});
}

void Debugger::begin(dap::LaunchConfig launch, dap::AdapterConfig adapter) {
	const fs::path workspace = app_.workspace().folder();
	const Document* doc = app_.docs().current();
	const fs::path file = doc && !doc->untitled() ? doc->path() : fs::path();
	launch.program = dap::expand_variables(launch.program, workspace, file);
	launch.cwd = dap::expand_variables(launch.cwd.empty() ? "${workspace}" : launch.cwd, workspace, file);
	for (auto& arg : launch.args) arg = dap::expand_variables(arg, workspace, file);
	launch_ = launch;
	adapter_id_ = adapter.id;
	configured_ = false;
	capabilities_ = Json();
	set_text(adapter_label_, "adapter: " + adapter.id + " (" + files::name_of(adapter.command.front()) + ")");

	client_ = std::make_shared<dap::DapClient>(
		[this](const std::string& event, const Json& body) { on_event(event, body); },
		[this](const std::string& reason) { on_session_ended(reason); });

	const bool tcp = launch.port > 0;
	// a remote workspace (docs/remote.md, phase 3): the adapter runs on its host (spawned there
	// through the routing, or reached on a port of that host over the connection); paths mapped
	const std::string remote_base = files::remote_base(files::generic(workspace));
	if (!remote_base.empty()) client_->set_remote_base(remote_base);
	if (tcp && !remote_base.empty()) {
		const remote::Located at = remote::host_for(workspace);
		if (!at.host || !client_->connect_remote(at.host, launch.port)) {
			client_.reset();
			set_state(State::Idle);
			app_.status("Cannot attach: {} is not connected", remote_base);
			return;
		}
	} else if (tcp) {
		std::string error;
		// a local connect is quick; a remote one would deserve a worker thread
		if (!client_->connect_tcp(launch.host, launch.port, error)) {
			client_.reset();
			set_state(State::Idle);
			app_.status("Cannot attach: {}", error);
			return;
		}
	} else if (!client_->start_process(adapter.command, launch.cwd)) {
		client_.reset();
		set_state(State::Idle);
		app_.status("Cannot start {}", adapter.command.front());
		return;
	}
	append_console(std::format("── {} ({})\n", launch.name, adapter.id));
	show_console();

	Json args = Json::object();
	args.set("clientID", "odin");
	args.set("clientName", "Odin");
	args.set("adapterID", adapter.id);
	args.set("linesStartAt1", true);
	args.set("columnsStartAt1", true);
	args.set("pathFormat", "path");
	args.set("supportsVariableType", true);
	args.set("supportsRunInTerminalRequest", false);
	client_->request("initialize", args, [this](bool ok, const Json& body, const std::string& message) {
		if (!ok) {
			app_.status("The debug adapter refused to start: {}", message);
			stop();
			return;
		}
		on_initialized_response(body);
	});
}

void Debugger::on_initialized_response(const Json& capabilities) {
	capabilities_ = capabilities;
	Json args = Json::object();
	const char* command = "launch";
	if (launch_.is_attach()) {
		command = "attach";
		if (launch_.attach_pid > 0) args.set("pid", launch_.attach_pid);
		if (!launch_.program.empty()) args.set("program", launch_.program);
	} else {
		args.set("name", launch_.name);
		args.set("type", adapter_id_);
		args.set("request", "launch");
		args.set("program", launch_.program);
		args.set("cwd", launch_.cwd);
		Json list = Json::array();
		for (const auto& a : launch_.args) list.push(a);
		args.set("args", list);
		args.set("stopOnEntry", launch_.stop_on_entry);
	}
	client_->request(command, args, [this, command](bool ok, const Json&, const std::string& message) {
		if (!ok) {
			append_console(std::format("{} failed: {}\n", command, message));
			app_.status("Debug {} failed: {}", command, message);
			stop();
		}
	});
}

void Debugger::configure() {
	if (!client_ || configured_) return;
	configured_ = true;
	for (const auto& [path, lines] : breakpoints_.all()) send_breakpoints(path);
	Json exceptions = Json::object();
	exceptions.set("filters", Json::array());
	client_->request("setExceptionBreakpoints", exceptions);
	if (capabilities_["supportsConfigurationDoneRequest"].as_bool(true)) {
		client_->request("configurationDone", Json::object(), [this](bool ok, const Json&, const std::string&) {
			if (ok && state_ == State::Starting) set_state(State::Running);
		});
	} else {
		set_state(State::Running);
	}
}

void Debugger::on_event(const std::string& event, const Json& body) {
	if (event == "initialized") {
		configure();
	} else if (event == "stopped") {
		on_stopped(body);
	} else if (event == "continued") {
		clear_inspection();
		set_state(State::Running);
	} else if (event == "output") {
		const std::string& category = body["category"].as_string();
		if (category != "telemetry") append_console(body["output"].as_string());
	} else if (event == "thread") {
		const int id = body["threadId"].as_int();
		if (body["reason"].as_string() == "started") {
			if (std::none_of(threads_.begin(), threads_.end(), [id](const ThreadInfo& t) { return t.id == id; })) threads_.push_back({ id, "Thread " + std::to_string(id) });
		} else if (body["reason"].as_string() == "exited") {
			std::erase_if(threads_, [id](const ThreadInfo& t) { return t.id == id; });
		}
	} else if (event == "breakpoint") {
		const Json& bp = body["breakpoint"];
		if (bp["verified"].as_bool() && bp["source"]["path"].is_string()) refresh_markers();
	} else if (event == "exited") {
		append_console(std::format("── the program exited with code {}\n", body["exitCode"].as_int()));
	} else if (event == "terminated") {
		// the debuggee is gone: let the adapter go too
		if (client_) {
			Json args = Json::object();
			client_->request("disconnect", args, [this](bool, const Json&, const std::string&) {
				if (client_) client_->close();
			});
			stop_timer_.start(2.0, false, [this] {
				if (client_) client_->close();
			});
		}
	}
}

void Debugger::on_stopped(const Json& body) {
	stopped_thread_ = body["threadId"].as_int(stopped_thread_);
	set_state(State::Stopped);
	const std::string reason = body["reason"].as_string();
	const std::string description = body["description"].as_string();
	app_.status("Paused: {}", description.empty() ? reason : description);
	// paused: the debugger floats pinned over the editor until unpinned or closed
	app_.layout().open_panel(ToolPanel::Debug, true);
	load_threads_and_stack(stopped_thread_);
}

void Debugger::on_session_ended(const std::string& reason) {
	append_console("── " + reason + "\n");
	stop_timer_.cancel();
	client_.reset();
	configured_ = false;
	clear_inspection();
	threads_.clear();
	set_state(State::Idle);
	app_.status("Debug session ended.");
	if (restart_pending_) {
		restart_pending_ = false;
		post_ui([this] { start_or_continue(); });
	}
}

void Debugger::stop() {
	if (!client_) {
		set_state(State::Idle);
		return;
	}
	Json args = Json::object();
	args.set("terminateDebuggee", !launch_.is_attach());
	client_->request("disconnect", args, [this](bool, const Json&, const std::string&) {
		if (client_) client_->close();
	});
	// an adapter that does not answer is closed anyway
	stop_timer_.start(2.0, false, [this] {
		if (client_) client_->close();
	});
}

void Debugger::restart() {
	if (!client_) return;
	if (capabilities_["supportsRestartRequest"].as_bool()) {
		clear_inspection();
		client_->request("restart", Json::object());
		set_state(State::Running);
		return;
	}
	restart_pending_ = true;
	stop();
}

void Debugger::pause() {
	if (!client_ || state_ != State::Running) return;
	Json args = Json::object();
	args.set("threadId", stopped_thread_ ? stopped_thread_ : (threads_.empty() ? 0 : threads_.front().id));
	client_->request("pause", args);
}

void Debugger::step(const char* command) {
	if (!client_ || state_ != State::Stopped) return;
	Json args = Json::object();
	args.set("threadId", stopped_thread_);
	client_->request(command, args);
	clear_inspection();
	set_state(State::Running);
}

void Debugger::evaluate_prompt() {
	if (!client_) {
		app_.status("No debug session.");
		return;
	}
	const std::string selected = [&] {
		Document* doc = app_.docs().current();
		return doc ? doc->selected_text() : std::string();
	}();
	const auto expression = prompt_text(app_.window(), "Evaluate expression", "In the current frame", selected);
	if (expression && !expression->empty()) evaluate(*expression, "repl");
}

void Debugger::attach_tcp_prompt() {
	if (state_ != State::Idle) return;
	const auto answer = prompt_text(app_.window(), "Attach to a debug adapter", "host:port of an adapter listening for DAP", "127.0.0.1:4711");
	if (!answer) return;
	const size_t colon = answer->rfind(':');
	dap::LaunchConfig launch;
	launch.name = "Attach " + *answer;
	launch.host = colon == std::string::npos ? "127.0.0.1" : answer->substr(0, colon);
	launch.port = std::atoi(colon == std::string::npos ? answer->c_str() : answer->c_str() + colon + 1);
	if (launch.port <= 0) return;
	ensure_breakpoints_loaded();
	set_state(State::Starting);
	begin(launch, { "tcp", { launch.host }, {} });
}

void Debugger::set_state(State state) {
	state_ = state;
	set_text(state_label_, state_name(state));
	set_class(state_box_, "chip-cyan", state == State::Stopped);
	set_class(state_box_, "chip-emerald", state == State::Running || state == State::Starting);
	set_class(state_box_, "chip", state == State::Idle);
	if (state != State::Stopped) set_text(location_, state == State::Idle ? "" : launch_.name);
}

// ---------------------------------------------------------------------------
//  Stack, scopes, variables
// ---------------------------------------------------------------------------

void Debugger::load_threads_and_stack(int thread_id) {
	if (!client_) return;
	const int generation = generation_;
	client_->request("threads", Json(), [this, generation](bool ok, const Json& body, const std::string&) {
		if (!ok || generation != generation_) return;
		threads_.clear();
		for (const Json& t : body["threads"].items()) threads_.push_back({ t["id"].as_int(), t["name"].as_string() });
	});
	Json args = Json::object();
	args.set("threadId", thread_id);
	args.set("startFrame", 0);
	args.set("levels", 64);
	client_->request("stackTrace", args, [this, thread_id, generation](bool ok, const Json& body, const std::string& message) {
		if (generation != generation_) return;
		if (!ok) {
			append_console("stackTrace failed: " + message + "\n");
			return;
		}
		frames_.clear();
		for (const Json& f : body["stackFrames"].items()) {
			frames_.push_back({ f["id"].as_int(), f["name"].as_string(), f["source"]["path"].as_string(), f["line"].as_int(), f["column"].as_int() });
		}
		// the tree: the stopped thread with its frames, the other threads after it
		Rtree_view_clear_items(stack_tree_);
		stack_items_.clear();
		std::string thread_name = "Thread #" + std::to_string(thread_id);
		for (const auto& t : threads_) {
			if (t.id == thread_id && !t.name.empty()) thread_name = std::format("Thread #{} ({})", t.id, t.name);
		}
		const Rid thread_item = Rtree_view_add_item(stack_tree_, R_INVALID_ID, thread_name.c_str());
		stack_items_.push_back({ thread_id, -1 });
		Rtree_item_set_user_handle(thread_item, &stack_items_.back());
		Rid first = R_INVALID_ID;
		for (size_t i = 0; i < frames_.size(); ++i) {
			const Frame& f = frames_[i];
			const std::string text = f.path.empty() ? std::format("{}  {}", i, f.name)
				: std::format("{}  {}   {}:{}", i, f.name, files::name_of(f.path), f.line);
			const Rid item = Rtree_view_add_item(stack_tree_, thread_item, text.c_str());
			stack_items_.push_back({ thread_id, static_cast<int>(i) });
			Rtree_item_set_user_handle(item, &stack_items_.back());
			if (f.path.empty()) Rtree_item_set_text_color(item, 0.53f, 0.57f, 0.60f, 1.0f);
			if (first == R_INVALID_ID) first = item;
		}
		Rtree_item_set_expanded(thread_item, R_TRUE);
		for (const auto& t : threads_) {
			if (t.id == thread_id) continue;
			const std::string text = std::format("Thread #{} ({})", t.id, t.name);
			const Rid item = Rtree_view_add_item(stack_tree_, R_INVALID_ID, text.c_str());
			stack_items_.push_back({ t.id, -1 });
			Rtree_item_set_user_handle(item, &stack_items_.back());
		}
		set_text(frames_count_, std::format("{} frames", frames_.size()));
		// the top frame with a source
		int top = 0;
		for (size_t i = 0; i < frames_.size(); ++i) {
			if (!frames_[i].path.empty()) {
				top = static_cast<int>(i);
				break;
			}
		}
		if (!frames_.empty()) select_frame(top);
		if (first != R_INVALID_ID && top < static_cast<int>(frames_.size())) Rtree_view_set_selected_item(stack_tree_, Rtree_item_get_child(thread_item, top));
	});
}

void Debugger::select_frame(int index) {
	if (index < 0 || index >= static_cast<int>(frames_.size()) || !client_) return;
	active_frame_ = index;
	const Frame& frame = frames_[static_cast<size_t>(index)];
	set_text(location_, frame.path.empty() ? frame.name : std::format("{}:{}", files::name_of(frame.path), frame.line));
	if (!frame.path.empty()) {
		paused_path_ = frame.path;
		paused_line_ = frame.line;
		std::error_code error;
		// a remote frame (docs/remote.md): its path is a URI of the workspace's host, opened there
		if (files::is_remote(fs::path(frame.path)) || fs::exists(frame.path, error)) {
			Document* doc = app_.docs().open_at(frame.path, { frame.line - 1, 0 });
			if (doc) doc->select({ frame.line - 1, 0 }, { frame.line - 1, static_cast<int>(doc->line(frame.line - 1).size()) });
		}
		refresh_markers();
	}
	// scopes of the frame: Locals expanded, the others on demand
	++generation_;
	var_nodes_.clear();
	Rtree_view_clear_items(vars_tree_);
	const int generation = generation_;
	Json args = Json::object();
	args.set("frameId", frame.id);
	client_->request("scopes", args, [this, generation](bool ok, const Json& body, const std::string&) {
		if (!ok || generation != generation_) return;
		bool first = true;
		for (const Json& scope : body["scopes"].items()) {
			const bool expand = first && !scope["expensive"].as_bool();
			add_var(vars_tree_, R_INVALID_ID, scope["name"].as_string(), scope["variablesReference"].as_int(), expand);
			first = false;
		}
	});
	refresh_watches();
}

void Debugger::add_var(Rid tree, Rid parent, const std::string& text, int reference, bool expand) {
	const Rid item = Rtree_view_add_item(tree, parent, text.c_str());
	var_nodes_.push_back({ reference, tree, item, R_INVALID_ID, reference <= 0, generation_ });
	VarNode& node = var_nodes_.back();
	Rtree_item_set_user_handle(item, &node);
	if (reference > 0) {
		// a placeholder gives the chevron; the children load when it opens
		node.placeholder = Rtree_view_add_item(tree, item, "…");
		if (expand) {
			Rtree_item_set_expanded(item, R_TRUE);
			populate(node);
		}
	}
}

void Debugger::populate(VarNode& node) {
	if (node.populated || !client_) return;
	node.populated = true;
	Json args = Json::object();
	args.set("variablesReference", node.reference);
	const int generation = generation_;
	VarNode* target = &node;
	client_->request("variables", args, [this, generation, target](bool ok, const Json& body, const std::string& message) {
		if (generation != generation_) return; // the frame changed: the node is gone
		if (target->placeholder != R_INVALID_ID) Rtree_item_destroy(target->placeholder);
		target->placeholder = R_INVALID_ID;
		if (!ok) {
			Rtree_view_add_item(target->tree, target->item, ("<" + message + ">").c_str());
			return;
		}
		const Rid tree = target->tree, item = target->item;
		for (const Json& v : body["variables"].items()) {
			const std::string& type = v["type"].as_string();
			std::string text = v["name"].as_string() + " = " + one_line(v["value"].as_string());
			if (!type.empty()) text += "   : " + type;
			add_var(tree, item, text, v["variablesReference"].as_int(), false);
		}
	});
}

void Debugger::check_expanded() {
	for (VarNode& node : var_nodes_) {
		if (!node.populated && node.generation == generation_ && Rtree_item_is_valid(node.item) && Rtree_item_is_expanded(node.item)) populate(node);
	}
}

void Debugger::clear_inspection() {
	++generation_;
	frames_.clear();
	active_frame_ = -1;
	stack_items_.clear();
	var_nodes_.clear();
	if (stack_tree_ != R_INVALID_ID) Rtree_view_clear_items(stack_tree_);
	if (vars_tree_ != R_INVALID_ID) Rtree_view_clear_items(vars_tree_);
	set_text(frames_count_, "");
	paused_path_.clear();
	paused_line_ = 0;
	refresh_markers();
	refresh_watches();
}

void Debugger::refresh_watches() {
	if (watch_tree_ == R_INVALID_ID) return;
	Rtree_view_clear_items(watch_tree_);
	// watch rows of a previous refresh stay in var_nodes_ (deque: stable addresses) until the
	// frame changes; their items are gone, so check_expanded skips them
	for (size_t i = 0; i < watches_.size(); ++i) {
		const std::string expression = watches_[i];
		if (!client_ || state_ != State::Stopped || active_frame_ < 0) {
			Rtree_view_add_item(watch_tree_, R_INVALID_ID, (expression + " = <not paused>").c_str());
			continue;
		}
		const Rid item = Rtree_view_add_item(watch_tree_, R_INVALID_ID, (expression + " = …").c_str());
		Json args = Json::object();
		args.set("expression", expression);
		args.set("frameId", frames_[static_cast<size_t>(active_frame_)].id);
		args.set("context", "watch");
		const int generation = generation_;
		client_->request("evaluate", args, [this, item, expression, generation](bool ok, const Json& body, const std::string& message) {
			if (generation != generation_ || !Rtree_item_is_valid(item)) return;
			const std::string text = expression + " = " + one_line(ok ? body["result"].as_string() : "<" + message + ">");
			Rtree_item_set_text(item, text.c_str());
			const int reference = ok ? body["variablesReference"].as_int() : 0;
			if (reference > 0) {
				var_nodes_.push_back({ reference, watch_tree_, item, Rtree_view_add_item(watch_tree_, item, "…"), false, generation_ });
				Rtree_item_set_user_handle(item, &var_nodes_.back());
			}
		});
	}
}

void Debugger::evaluate(const std::string& expression, const char* context) {
	append_console("› " + expression + "\n");
	if (!client_) {
		append_console("  no debug session\n");
		return;
	}
	Json args = Json::object();
	args.set("expression", expression);
	args.set("context", context);
	if (active_frame_ >= 0 && active_frame_ < static_cast<int>(frames_.size())) args.set("frameId", frames_[static_cast<size_t>(active_frame_)].id);
	client_->request("evaluate", args, [this](bool ok, const Json& body, const std::string& message) {
		std::string result = ok ? body["result"].as_string() : "error: " + message;
		if (ok && !body["type"].as_string().empty()) result += "   : " + body["type"].as_string();
		append_console("  " + result + "\n");
		app_.status("{}", one_line(result));
	});
	show_console();
}

// ---------------------------------------------------------------------------
//  Views: breakpoints list, gutter markers, console
// ---------------------------------------------------------------------------

void Debugger::refresh_breakpoint_list() {
	if (bp_list_ == R_INVALID_ID) return;
	Rlist_view_clear_items(bp_list_);
	breakpoint_rows_.clear();
	for (const auto& [path, lines] : breakpoints_.all()) {
		for (int line : lines) {
			const std::string text = std::format("●  {}:{}    {}", files::name_of(path), line, app_.workspace().relative(fs::path(path)));
			Rlist_view_add_item(bp_list_, text.c_str());
			breakpoint_rows_.emplace_back(path, line);
		}
	}
	set_text(bp_count_, std::format("{} breakpoint{}", breakpoints_.count(), breakpoints_.count() == 1 ? "" : "s"));
}

// Breakpoints are error markers on their line; the paused line a warning
// (the debugger's own marker set: LSP diagnostics stay).
void Debugger::refresh_markers() {
	for (const auto& doc : app_.docs().all()) {
		if (doc->untitled()) continue;
		const auto& lines = breakpoints_.lines(files::generic(doc->path()));
		const bool paused_here = paused_line_ > 0 && files::same_path(paused_path_, doc->path());
		std::vector<Marker> markers;
		markers.reserve(lines.size() + 1);
		for (int line : lines) markers.push_back({ line - 1, 0, 0, R_MARKER_BREAKPOINT, "breakpoint" });
		if (paused_here) markers.push_back({ paused_line_ - 1, 0, -1, R_MARKER_EXECUTION, "paused here" });
		doc->set_markers("debug", std::move(markers));
	}
}

void Debugger::show_console() {
	if (console_ != R_INVALID_ID) app_.layout().bottom().show(console_);
}

void Debugger::append_console(const std::string& text) {
	console_text_ += text;
	if (console_text_.size() > kConsoleLimit) {
		const size_t cut = console_text_.find('\n', console_text_.size() - kConsoleLimit / 2);
		console_text_.erase(0, cut == std::string::npos ? console_text_.size() - kConsoleLimit / 2 : cut + 1);
	}
	// output can arrive in thousands of small events: one refresh per burst
	if (!console_timer_.active()) {
		console_timer_.start(0.05, false, [this] {
			if (console_out_ == R_INVALID_ID) return;
			Rtext_editor_set_text(console_out_, console_text_.c_str());
			const int last = Rtext_editor_get_line_count(console_out_) - 1;
			Rtext_editor_set_cursor(console_out_, last, 0);
			Rtext_editor_scroll_to_line(console_out_, last);
		});
	}
}

// ---------------------------------------------------------------------------
//  Widget callbacks
// ---------------------------------------------------------------------------

void Debugger::on_stack_selected(Rid, Rid item, void* user_data) {
	auto* self = static_cast<Debugger*>(user_data);
	if (item == R_INVALID_ID) return;
	const auto* entry = static_cast<const StackItem*>(Rtree_item_get_user_handle(item));
	if (!entry) return;
	if (entry->frame >= 0) {
		if (entry->frame != self->active_frame_) self->select_frame(entry->frame);
	} else if (entry->thread_id != self->stopped_thread_ && self->state_ == State::Stopped) {
		self->stopped_thread_ = entry->thread_id;
		self->load_threads_and_stack(entry->thread_id);
	}
}

int Debugger::on_tree_event(Rid, const REvent* event, void* user_data) {
	auto* self = static_cast<Debugger*>(user_data);
	if (event->type == R_EVENT_MOUSE_UP || event->type == R_EVENT_KEY_DOWN) {
		// the tree handles the event first; load what it expanded afterwards
		post_ui([self] { self->check_expanded(); });
	}
	return R_FALSE;
}

void Debugger::on_breakpoint_activated(Rid, int index, void* user_data) {
	auto* self = static_cast<Debugger*>(user_data);
	if (index < 0 || index >= static_cast<int>(self->breakpoint_rows_.size())) return;
	const auto& [path, line] = self->breakpoint_rows_[static_cast<size_t>(index)];
	self->app_.docs().open_at(path, { line - 1, 0 });
}

} // namespace ed
