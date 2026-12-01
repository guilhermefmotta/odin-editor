#include "remote/remote_ui.hpp"

#include "app/editor_app.hpp"
#include "core/files.hpp"
#include "core/modal_panel.hpp"
#include "core/process.hpp"
#include "core/toast.hpp"
#include "editor/document_manager.hpp"
#include "features/palette.hpp"
#include "lsp/lsp_manager.hpp"
#include "panels/panels.hpp"
#include "remote/ports_ui.hpp"
#include "remote/routing.hpp"
#include "run/run_center.hpp"
#include "terminal/terminal_panel.hpp"
#include "workspace/workspace.hpp"

#include <algorithm>
#include <chrono>
#include <ctime>
#include <format>

namespace ed {

namespace {

using State = remote::Connection::State;

int64_t now_seconds() { return static_cast<int64_t>(std::time(nullptr)); }

// "~/acme" for a path under the remote home
std::string shown_remote(const std::string& path, const std::string& home) {
	if (!home.empty() && home != "/" && path.size() > home.size() && path.compare(0, home.size(), home) == 0 && path[home.size()] == '/')
		return "~" + path.substr(home.size());
	return path == home && !home.empty() ? "~" : path;
}

// the commands that still run local tools on the workspace's paths (the local routines service,
// the MCP hub of ~/.claude.json, multi-root sessions). Git, merge, Claude / AI / Kiro sessions,
// teammates and CI run on the remote since phase 2; LSP, Run, Builds, Docker and the debugger
// since phase 3.
constexpr std::string_view kGatedPrefixes[] = { "routines.", "session.", "hub." };
constexpr std::string_view kGatedIds[] = { "workspace.add_folder", "workspace.save_as" };

} // namespace

RemoteUi::RemoteUi(EditorApp& app) : Module(app) {}
RemoteUi::~RemoteUi() = default;

std::filesystem::path RemoteUi::recents_file() const { return files::config_dir() / "remote-hosts.json"; }

void RemoteUi::init() {
	// git, glab / gh, claude... with a remote cwd run on its target (worker threads only)
	remote::install_routing();
	recents_.load(recents_file());
	ports_ = std::make_unique<RemotePorts>(app_);
	// ports are looked for only while the remote workspace runs something (Run, terminals)
	ports_->set_busy_probe([this] { return app_.run_center().remote_running() > 0 || app_.terminal().remote_open() > 0; });
	auto& c = app_.commands();
	c.add("remote.ports", "Remote: Ports (Forwarded Ports)", "", [this] { ports_->show(); }, [this] { return host_ && !target_.local(); });
	c.add("remote.menu", "Remote: Target...", "", [this] { show_menu(); });
	c.add("remote.connect", "Connect to Host...", "", [this] { show_connect(); });
	c.add("remote.open_folder", "Open Remote Folder...", "", [this] {
		if (connection_ && connection_->connected()) show_folder_picker();
		else show_connect();
	});
	c.add("remote.disconnect", "Remote: Disconnect", "", [this] { disconnect(); }, [this] { return !target_.local(); });
	c.add("remote.details", "Remote: Connection Details", "", [this] { show_error_details(); }, [this] { return !target_.local(); });
	c.add("remote.reinstall", "Remote: Reinstall the Server", "", [this] {
		if (!connection_) return;
		state_ = State::Connecting;
		refresh_selector();
		connection_->reinstall();
	}, [this] { return connection_ != nullptr; });
	c.add("remote.reconnect", "Remote: Reconnect", "", [this] {
		if (!target_.local()) connect(target_);
	}, [this] { return !target_.local() && state_ == State::Error; });

	// local tools stay off a remote workspace; a blocked command says why
	CommandRegistry::set_gate([this](std::string_view id) { return blocked(id); }, [this](const std::string& reason) {
		app_.toast().show(Toast::Kind::Info, reason + " — the workspace is on " + target_.label());
	});
	app_.workspace().on_changed([this](bool) { apply_gates(); });
	refresh_selector();
}

void RemoteUi::shutdown() {
	*alive_ = false;
	if (ports_) ports_->detach();
	CommandRegistry::set_gate({}, {});
	if (connection_) {
		connection_->remove_listener(0);
		connection_->disconnect();
	}
	if (!target_.local()) remote::unregister_host(target_.key());
	host_.reset();
	connection_.reset();
}

// ---------------------------------------------------------------------------
//  Connecting
// ---------------------------------------------------------------------------

void RemoteUi::connect(const remote::Target& target, std::function<void()> then) {
	if (target.local()) {
		disconnect();
		return;
	}
	if (connection_ && target_ == target && (state_ == State::Connected || state_ == State::Connecting || state_ == State::Installing ||
												state_ == State::Reconnecting)) {
		if (then) {
			if (state_ == State::Connected) then();
			else then_.push_back(std::move(then));
		}
		return;
	}
	if (connection_ && !(target_ == target)) disconnect();
	then_.clear();
	if (then) then_.push_back(std::move(then));
	target_ = target;
	if (!connection_) {
		remote::ConnectOptions options = remote::ConnectOptions::from_environment();
		options.control_master = app_.config().remote_control_master;
		options.control_dir = files::config_dir() / "remote";
		if (options.control_master) {
			std::error_code error;
			std::filesystem::create_directories(options.control_dir, error);
		}
		connection_ = remote::Connection::create(target, std::move(options));
		host_ = remote::make_remote_host(connection_);
		remote::register_host(host_);
		std::weak_ptr<bool> alive = alive_;
		std::weak_ptr<remote::Connection> weak = connection_;
		connection_->add_listener([this, alive, weak](State state, const std::string& detail) {
			post_ui([this, alive, weak, state, detail] {
				if (!alive.lock() || !*alive.lock() || weak.lock() != connection_) return;
				on_state(state, detail);
			});
		});
	}
	state_ = State::Connecting;
	detail_ = "Connecting to " + target.label() + "…";
	refresh_selector();
	app_.status("{}", detail_);
	connection_->connect();
}

void RemoteUi::on_state(State state, const std::string& detail) {
	const State before = state_;
	state_ = state;
	detail_ = detail;
	refresh_selector();
	switch (state) {
	case State::Connected: {
		const bool again = was_connected_;
		was_connected_ = true;
		recents_.touch(target_, "", now_seconds());
		recents_.save(recents_file());
		app_.status("{} {}", again ? "Reconnected to" : "Connected to", detail);
		app_.workspace().remote_connected(target_.key());
		// the editor's Claude Code plugin on that host: offered once, kept up to date (as locally)
		if (!again) app_.panels().offer_remote_integration(target_.key());
		ports_->attach(host_); // its forwarded ports again, scanning while programs run
		// what ran on the host with the connection (language servers...) starts again there
		if (again) app_.lsp().remote_reconnected(target_.key());
		auto then = std::move(then_);
		then_.clear();
		for (auto& f : then) f();
		break;
	}
	case State::Installing: app_.status("{}", detail); break;
	case State::Reconnecting:
		if (before == State::Connected) app_.toast().show(Toast::Kind::Error, detail);
		app_.status("{}", detail);
		break;
	case State::Error: {
		then_.clear();
		const std::string first = detail.substr(0, detail.find('\n'));
		app_.status("{}", first);
		app_.toast().show(Toast::Kind::Error, target_.label() + ": " + first, "Details", [this] { show_error_details(); }, 12.0);
		break;
	}
	default: break;
	}
	apply_gates();
}

void RemoteUi::disconnect() {
	if (target_.local() && !connection_) return;
	// a remote workspace goes with its connection (its tabs are kept for the next time)
	if (app_.workspace().remote()) app_.workspace().close_folder();
	if (app_.workspace().remote()) return; // unsaved edits, and the user cancelled
	const std::string label = target_.label();
	ports_->detach();
	if (connection_) connection_->disconnect();
	if (!target_.local()) remote::unregister_host(target_.key());
	host_.reset();
	connection_.reset();
	target_ = {};
	state_ = State::Disconnected;
	detail_.clear();
	was_connected_ = false;
	then_.clear();
	refresh_selector();
	apply_gates();
	app_.status("Disconnected from {}", label);
}

void RemoteUi::open_folder(const std::filesystem::path& uri) {
	const std::optional<remote::Split> split = remote::split_path(uri);
	if (!split) {
		app_.workspace().open_folder(uri);
		return;
	}
	const std::string canonical = remote::join(split->target, split->path);
	const std::string folder = split->path;
	connect(split->target, [this, canonical, folder] {
		app_.workspace().open_folder(std::filesystem::path(canonical));
		remember(folder);
	});
}

void RemoteUi::remember(const std::string& folder) {
	recents_.touch(target_, folder, now_seconds());
	recents_.save(recents_file());
}

void RemoteUi::show_error_details() {
	const std::string text = target_.local() ? std::string("This computer: no remote connection.")
											 : std::format("{}\nState: {}\n\n{}", target_.label(), remote::Connection::state_name(state_), detail_);
	Rmessage_box(app_.window(), "Remote connection", text.c_str(), R_MESSAGE_OK);
}

// ---------------------------------------------------------------------------
//  The selector, the status bar, the gate
// ---------------------------------------------------------------------------

void RemoteUi::refresh_selector() {
	const Rid label = app_.widget("header.target.label");
	const Rid dot = app_.widget("header.target.dot");
	const Rid button = app_.widget("header.target");
	const Rid status = app_.widget("status.remote");
	const bool local = target_.local();
	set_text(label, local ? std::string("Local") : target_.label());
	set_visible(dot, !local);
	const bool ok = state_ == State::Connected, bad = state_ == State::Error;
	set_class(dot, "t-emerald", ok);
	set_class(dot, "t-red", bad);
	set_class(dot, "t-amber", !ok && !bad);
	set_class(label, "muted", local);
	std::string tip = local ? std::string("Local: this computer. Connect to a host over SSH")
#ifdef _WIN32
								  + " or WSL"
#endif
							: std::format("{} — {}{}", target_.label(), remote::Connection::state_name(state_), detail_.empty() ? "" : "\n" + detail_);
	if (button != R_INVALID_ID) Rwidget_set_tooltip(button, tip.c_str());
	if (status != R_INVALID_ID) {
		set_visible(status, !local);
		const char* mark = ok ? "⇄" : bad ? "⚠" : "…";
		set_text(status, std::format("{} {}", mark, target_.label()));
		set_class(status, "t-emerald", ok);
		set_class(status, "t-red", bad);
		set_class(status, "t-amber", !ok && !bad);
		Rwidget_set_tooltip(status, tip.c_str());
	}
}

std::string RemoteUi::blocked(std::string_view id) const {
	if (!app_.workspace().remote()) return {};
	for (std::string_view p : kGatedPrefixes)
		if (id.substr(0, p.size()) == p) return kLaterPhase;
	for (std::string_view g : kGatedIds)
		if (id == g) return kLaterPhase;
	return {};
}

// the window's buttons that run a gated command: off, their tooltip says why (back on when local)
void RemoteUi::apply_gates() {
	const bool gate = app_.workspace().remote();
	if (!gate && !gated_) return;
	if (!gate) {
		for (const auto& [w, tip] : gated_tooltips_) {
			if (!Rwidget_is_valid(w)) continue;
			Rwidget_set_enabled(w, R_TRUE);
			Rwidget_set_tooltip(w, tip.c_str());
		}
		gated_tooltips_.clear();
		gated_ = false;
		return;
	}
	gated_ = true;
	std::vector<Rid> stack{ Rwindow_get_content(app_.window()) };
	while (!stack.empty()) {
		const Rid w = stack.back();
		stack.pop_back();
		if (w == R_INVALID_ID) continue;
		for (int i = 0, n = Rwidget_get_child_count(w); i < n; ++i) stack.push_back(Rwidget_get_child(w, i));
		const char* action = Rwidget_get_action(w);
		if (!action || !*action || blocked(action).empty() || gated_tooltips_.contains(w)) continue;
		const char* tip = Rwidget_get_tooltip(w);
		const std::string own = tip ? tip : "";
		gated_tooltips_[w] = own;
		Rwidget_set_enabled(w, R_FALSE);
		const std::string shown = own.empty() ? std::string(kLaterPhase) : own + " — " + kLaterPhase;
		Rwidget_set_tooltip(w, shown.c_str());
	}
}

// ---------------------------------------------------------------------------
//  The menu of the selector
// ---------------------------------------------------------------------------

void RemoteUi::load_known_hosts() {
	std::string text;
	ssh_hosts_.clear();
	const std::filesystem::path ssh = files::home() / ".ssh";
	if (files::read(ssh / "config", text)) ssh_hosts_ = remote::ssh_config_hosts(text, ssh); // read only, never written
#ifdef _WIN32
	if (wsl_distros_.empty()) {
		std::weak_ptr<bool> alive = alive_;
		run_async([this, alive] {
			const ProcessResult r = Process::run({ "wsl.exe", "-l", "-q" }, files::home());
			if (!r.started || r.exit_code != 0) return;
			auto distros = remote::parse_wsl_list(r.out);
			post_ui([this, alive, distros] {
				if (alive.lock() && *alive.lock()) wsl_distros_ = distros;
			});
		});
	}
#endif
}

void RemoteUi::show_menu() {
	load_known_hosts();
	if (menu_ != R_INVALID_ID) Rwidget_destroy(menu_);
	menu_ = Rwidget_create(R_WIDGET_MENU);
	menu_actions_.clear();
	auto add = [this](const std::string& text, std::function<void()> action, bool checked = false, bool enabled = true) {
		const Rid item = Rmenu_add_item(menu_, text.c_str());
		if (checked) {
			Rmenu_item_set_checkable(item, R_TRUE);
			Rmenu_item_set_checked(item, R_TRUE);
		}
		if (!enabled) Rwidget_set_enabled(item, R_FALSE);
		menu_actions_.push_back(std::move(action));
		Rwidget_set_user_handle(item, reinterpret_cast<void*>(static_cast<uintptr_t>(menu_actions_.size())));
		Rmenu_item_set_clicked_callback(item, [](Rid item, void* user_data) {
			auto* self = static_cast<RemoteUi*>(user_data);
			const size_t index = reinterpret_cast<uintptr_t>(Rwidget_get_user_handle(item)) - 1;
			if (index >= self->menu_actions_.size()) return;
			auto action = self->menu_actions_[index];
			post_ui([action] { if (action) action(); });
		}, this);
	};
	add("Local (this computer)", [this] { disconnect(); }, target_.local());
	if (!target_.local()) {
		const char* state = state_ == State::Connected ? "Connected" : state_ == State::Error ? "Error" : "Connecting";
		add(std::format("{}: {}", state, target_.label()), [this] { show_error_details(); }, true);
		add("Open Remote Folder…", [this] { show_folder_picker(); }, false, state_ == State::Connected);
		const size_t forwarded = ports_->forwards().size();
		add(forwarded ? std::format("Ports…   ({} forwarded)", forwarded) : std::string("Ports…"), [this] { ports_->show(); }, false, state_ == State::Connected);
		if (state_ == State::Error) add("Reconnect", [this] { connect(target_); });
		add("Disconnect", [this] { disconnect(); });
	}
	std::vector<std::string> shown;
	auto host_item = [&](const std::string& key, const std::string& text) {
		if (std::find(shown.begin(), shown.end(), key) != shown.end() || key == target_.key()) return;
		shown.push_back(key);
		add(text, [this, key] {
			if (auto t = remote::Target::parse(key)) connect(*t, [this] { show_folder_picker(); });
		});
	};
	if (!recents_.list().empty()) {
		Rmenu_add_separator(menu_);
		for (const remote::RecentHost& h : recents_.list()) {
			const auto t = remote::Target::parse(h.target);
			if (t) host_item(t->key(), "⏱ " + t->label() + (h.folders.empty() ? "" : "   " + h.folders.front()));
			if (shown.size() >= 8) break;
		}
	}
	if (!ssh_hosts_.empty()) {
		Rmenu_add_separator(menu_);
		size_t n = 0;
		for (const std::string& h : ssh_hosts_) {
			if (auto t = remote::Target::parse(h); t && ++n <= 12) host_item(t->key(), "SSH: " + h);
		}
	}
	if (!wsl_distros_.empty()) {
		Rmenu_add_separator(menu_);
		for (const std::string& d : wsl_distros_) host_item("wsl://" + d, "WSL: " + d);
	}
	Rmenu_add_separator(menu_);
	add("Connect to Host…", [this] { show_connect(); });
	float x = 0, y = 0, w = 0, h = 0;
	const Rid button = app_.widget("header.target");
	if (button != R_INVALID_ID) Rwidget_get_rect(button, &x, &y, &w, &h);
	Rmenu_open(menu_, app_.window(), x, y + h + 4.0f);
}

// ---------------------------------------------------------------------------
//  "Connect to Host…"
// ---------------------------------------------------------------------------

bool RemoteUi::build_connect() {
	if (connect_panel_) return true;
	const Rid find = app_.widget("findwidget");
	const Rid overlay = find != R_INVALID_ID ? Rwidget_get_parent(find) : R_INVALID_ID;
	if (overlay == R_INVALID_ID) return false;
	connect_panel_ = std::make_unique<ModalPanel>(overlay, files::generic(app_.ui_dir()), "Connect to Host", "remote", "remote.connect.content");
	connect_panel_->set_size_policy("remote.connect", 0.42f, 0.52f);
	const Rid page = Rwidget_create_from_xml_file(files::generic(app_.ui_dir() / "panels" / "remote_connect.xml").c_str());
	if (page == R_INVALID_ID) return false;
	Rwidget_add_child(connect_panel_->content(), page);
	Rslot_set_fill(page, 1.0f);
	host_input_ = find_widget(page, "remote.host");
	host_list_ = find_widget(page, "remote.hosts");
	host_hint_ = find_widget(page, "remote.hint");
	host_go_ = find_widget(page, "remote.go");
	Rwidget_set_event_callback(host_input_, &RemoteUi::on_host_key, this);
	Rtext_input_set_changed_callback(host_input_, &RemoteUi::on_host_changed, this);
	Rlist_view_set_activated_callback(host_list_, &RemoteUi::on_host_activated, this);
	Rlist_view_set_selection_changed_callback(host_list_, &RemoteUi::on_host_selected, this);
	Rbutton_set_clicked_callback(host_go_, [](Rid, void* user_data) { static_cast<RemoteUi*>(user_data)->accept_host(); }, this);
	connect_panel_->on_open = [this] {
		Rwidget_focus(host_input_);
		Rtext_input_select_all(host_input_);
	};
	return true;
}

void RemoteUi::show_connect(const std::string& text) {
	if (!build_connect()) return;
	load_known_hosts();
	Rtext_input_set_text(host_input_, text.c_str());
	connect_panel_->open();
	fill_hosts();
}

void RemoteUi::fill_hosts() {
	const char* raw = Rtext_input_get_text(host_input_);
	const std::string query = raw ? raw : "";
	struct Candidate {
		HostItem item;
		std::string match;
	};
	std::vector<Candidate> all;
	std::vector<std::string> keys;
	auto add = [&](const std::string& target, std::string text, std::string hint) {
		const auto t = remote::Target::parse(target);
		if (!t || std::find(keys.begin(), keys.end(), t->key()) != keys.end()) return;
		keys.push_back(t->key());
		all.push_back({ { std::move(text), target, std::move(hint) }, target });
	};
	for (const remote::RecentHost& h : recents_.list()) {
		const auto t = remote::Target::parse(h.target);
		if (!t) continue;
		add(h.target, "⏱  " + t->label() + (h.folders.empty() ? "" : "   ·   " + h.folders.front()),
			"Recent" + (h.folders.empty() ? std::string() : ": " + h.folders.front()));
	}
	for (const std::string& h : ssh_hosts_) add(h, "SSH: " + h + "   ·   ~/.ssh/config", "A host of ~/.ssh/config: its HostName, User, Port, keys and ProxyJump apply");
	for (const std::string& d : wsl_distros_) add("wsl://" + d, "WSL: " + d, "A WSL distribution of this computer");
	std::vector<std::pair<int, HostItem>> hits;
	for (Candidate& c : all) {
		const int score = query.empty() ? 0 : Palette::fuzzy_score(query, c.match);
		if (score >= 0) hits.push_back({ score, c.item });
	}
	if (!query.empty()) std::stable_sort(hits.begin(), hits.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
	host_items_.clear();
	// what was typed, as a host of its own (user@host:port)
	if (!query.empty()) {
		const auto typed = remote::Target::parse(query);
		if (typed && !typed->local() && std::find(keys.begin(), keys.end(), typed->key()) == keys.end())
			host_items_.push_back({ "Connect to " + typed->label(), query, "ssh " + typed->ssh_destination() + (typed->port ? " -p " + std::to_string(typed->port) : "") + " (BatchMode: your keys / agent, no password prompt)" });
		else if (!typed)
			host_items_.push_back({ "Not a host: " + query, "", "Type user@host, user@host:port or a Host of ~/.ssh/config" });
	}
	for (auto& [score, item] : hits) host_items_.push_back(std::move(item));
	Rlist_view_set_virtual_items(host_list_, static_cast<int>(host_items_.size()), &RemoteUi::on_host_text, this);
	if (!host_items_.empty()) {
		Rlist_view_set_selected(host_list_, 0);
		Rlist_view_scroll_to_item(host_list_, 0);
	}
	set_text(host_hint_, host_items_.empty() ? "No known host: type user@host[:port]" : host_items_.front().hint);
}

void RemoteUi::move_host(int delta) {
	const int count = static_cast<int>(host_items_.size());
	if (count == 0) return;
	const int index = std::clamp(Rlist_view_get_selected(host_list_) + delta, 0, count - 1);
	Rlist_view_set_selected(host_list_, index);
	Rlist_view_scroll_to_item(host_list_, index);
	set_text(host_hint_, host_items_[static_cast<size_t>(index)].hint);
}

void RemoteUi::accept_host() {
	const int index = Rlist_view_get_selected(host_list_);
	std::string target;
	if (index >= 0 && index < static_cast<int>(host_items_.size())) target = host_items_[static_cast<size_t>(index)].target;
	if (target.empty()) {
		const char* raw = Rtext_input_get_text(host_input_);
		target = raw ? raw : "";
	}
	const auto t = remote::Target::parse(target);
	if (!t || t->local()) {
		set_text(host_hint_, "Not a host: type user@host, user@host:port or a Host of ~/.ssh/config");
		return;
	}
	connect_panel_->close();
	connect(*t, [this] { show_folder_picker(); });
}

const char* RemoteUi::on_host_text(Rid, int index, void* user_data) {
	auto* self = static_cast<RemoteUi*>(user_data);
	return index >= 0 && index < static_cast<int>(self->host_items_.size()) ? self->host_items_[static_cast<size_t>(index)].text.c_str() : "";
}

int RemoteUi::on_host_key(Rid, const REvent* event, void* user_data) {
	auto* self = static_cast<RemoteUi*>(user_data);
	if (event->type != R_EVENT_KEY_DOWN) return R_FALSE;
	switch (event->key) {
	case R_KEY_UP: self->move_host(-1); return R_TRUE;
	case R_KEY_DOWN: self->move_host(+1); return R_TRUE;
	case R_KEY_ENTER:
	case R_KEY_KP_ENTER: self->accept_host(); return R_TRUE;
	case R_KEY_ESCAPE: self->connect_panel_->close(); return R_TRUE;
	default: return R_FALSE;
	}
}

void RemoteUi::on_host_changed(Rid, const char*, void* user_data) { static_cast<RemoteUi*>(user_data)->fill_hosts(); }
void RemoteUi::on_host_activated(Rid, int, void* user_data) { static_cast<RemoteUi*>(user_data)->accept_host(); }
void RemoteUi::on_host_selected(Rid, int index, void* user_data) {
	auto* self = static_cast<RemoteUi*>(user_data);
	if (index >= 0 && index < static_cast<int>(self->host_items_.size())) set_text(self->host_hint_, self->host_items_[static_cast<size_t>(index)].hint);
}

// ---------------------------------------------------------------------------
//  "Open Remote Folder…": the remote file system through fs/list
// ---------------------------------------------------------------------------

bool RemoteUi::build_picker() {
	if (picker_panel_) return true;
	const Rid find = app_.widget("findwidget");
	const Rid overlay = find != R_INVALID_ID ? Rwidget_get_parent(find) : R_INVALID_ID;
	if (overlay == R_INVALID_ID) return false;
	picker_panel_ = std::make_unique<ModalPanel>(overlay, files::generic(app_.ui_dir()), "Open Remote Folder", "folder_open", "remote.folder.content");
	picker_panel_->set_size_policy("remote.folder", 0.46f, 0.6f);
	const Rid page = Rwidget_create_from_xml_file(files::generic(app_.ui_dir() / "panels" / "remote_folder.xml").c_str());
	if (page == R_INVALID_ID) return false;
	Rwidget_add_child(picker_panel_->content(), page);
	Rslot_set_fill(page, 1.0f);
	path_input_ = find_widget(page, "rfolder.path");
	folder_list_ = find_widget(page, "rfolder.list");
	folder_status_ = find_widget(page, "rfolder.status");
	Rwidget_set_event_callback(path_input_, &RemoteUi::on_path_key, this);
	Rlist_view_set_activated_callback(folder_list_, &RemoteUi::on_folder_activated, this);
	Rbutton_set_clicked_callback(find_widget(page, "rfolder.up"), [](Rid, void* user_data) {
		auto* self = static_cast<RemoteUi*>(user_data);
		self->list_folder(remote::parent_posix(self->picker_dir_));
	}, this);
	Rbutton_set_clicked_callback(find_widget(page, "rfolder.open"), [](Rid, void* user_data) { static_cast<RemoteUi*>(user_data)->picker_open(); }, this);
	picker_panel_->on_open = [this] { Rwidget_focus(path_input_); };
	return true;
}

void RemoteUi::show_folder_picker(const std::string& start) {
	if (!connection_ || !connection_->connected()) {
		show_connect();
		return;
	}
	if (!build_picker()) return;
	picker_panel_->set_title("Open Remote Folder · " + target_.label());
	std::string where = start;
	if (where.empty()) {
		const remote::RecentHost* recent = recents_.find(target_.key());
		where = recent && !recent->folders.empty() ? remote::parent_posix(recent->folders.front()) : connection_->info().home;
	}
	picker_panel_->open();
	list_folder(where.empty() ? "/" : where);
}

void RemoteUi::list_folder(const std::string& path) {
	if (!host_) return;
	const std::string dir = remote::normalize_posix(path);
	const int generation = ++picker_generation_;
	set_text(folder_status_, "Listing " + dir + "…");
	std::weak_ptr<bool> alive = alive_;
	host_->list(dir, [this, alive, generation, dir](remote::Result<std::vector<remote::DirEntry>> result) {
		auto shared = std::make_shared<remote::Result<std::vector<remote::DirEntry>>>(std::move(result));
		post_ui([this, alive, generation, dir, shared] {
			if (!alive.lock() || !*alive.lock() || generation != picker_generation_) return;
			if (!shared->ok()) {
				set_text(folder_status_, shared->error->message);
				return;
			}
			picker_dir_ = dir;
			Rtext_input_set_text(path_input_, dir.c_str());
			const std::string home = connection_ ? connection_->info().home : std::string();
			picker_paths_.clear();
			picker_texts_.clear();
			// the recent folders of this host first, when at their parent or the home
			if (const remote::RecentHost* recent = recents_.find(target_.key()); recent && (dir == home || dir == "/")) {
				for (const std::string& f : recent->folders) {
					picker_paths_.push_back(f);
					picker_texts_.push_back("⏱  " + shown_remote(f, home));
				}
			}
			size_t files_count = 0, folders = 0;
			for (const remote::DirEntry& e : shared->value) {
				if (!e.is_dir) {
					++files_count;
					continue;
				}
				if (!e.name.empty() && e.name.front() == '.' && e.name != ".config") continue; // hidden folders stay out of the way
				++folders;
				picker_paths_.push_back(remote::join_posix(dir, e.name));
				picker_texts_.push_back("📁  " + e.name);
			}
			Rlist_view_set_virtual_items(folder_list_, static_cast<int>(picker_texts_.size()), &RemoteUi::on_folder_text, this);
			if (!picker_texts_.empty()) Rlist_view_set_selected(folder_list_, 0);
			set_text(folder_status_, std::format("{} on {}: {} folder{}, {} file{}", shown_remote(dir, home), target_.label(),
				folders, folders == 1 ? "" : "s", files_count, files_count == 1 ? "" : "s"));
		});
	});
}

void RemoteUi::picker_move(int delta) {
	const int count = static_cast<int>(picker_texts_.size());
	if (count == 0) return;
	const int index = std::clamp(Rlist_view_get_selected(folder_list_) + delta, 0, count - 1);
	Rlist_view_set_selected(folder_list_, index);
	Rlist_view_scroll_to_item(folder_list_, index);
}

void RemoteUi::picker_enter() {
	// a path typed (or edited) goes first; else the selected folder
	const char* raw = Rtext_input_get_text(path_input_);
	const std::string typed = raw ? raw : "";
	if (!typed.empty() && remote::normalize_posix(typed) != picker_dir_) {
		list_folder(typed.front() == '~' ? (connection_ ? connection_->info().home : std::string()) + typed.substr(1) : typed);
		return;
	}
	const int index = Rlist_view_get_selected(folder_list_);
	if (index >= 0 && index < static_cast<int>(picker_paths_.size())) list_folder(picker_paths_[static_cast<size_t>(index)]);
}

void RemoteUi::picker_open() {
	if (picker_dir_.empty() || !connection_) return;
	picker_panel_->close();
	open_folder(std::filesystem::path(remote::join(target_, picker_dir_)));
}

const char* RemoteUi::on_folder_text(Rid, int index, void* user_data) {
	auto* self = static_cast<RemoteUi*>(user_data);
	return index >= 0 && index < static_cast<int>(self->picker_texts_.size()) ? self->picker_texts_[static_cast<size_t>(index)].c_str() : "";
}

int RemoteUi::on_path_key(Rid, const REvent* event, void* user_data) {
	auto* self = static_cast<RemoteUi*>(user_data);
	if (event->type != R_EVENT_KEY_DOWN) return R_FALSE;
	const bool mod = (event->modifiers & (R_MOD_SUPER | R_MOD_CTRL)) != 0;
	switch (event->key) {
	case R_KEY_UP:
		// Mod+Up: the parent folder (as Finder's Cmd+Up)
		if (mod) self->list_folder(remote::parent_posix(self->picker_dir_));
		else self->picker_move(-1);
		return R_TRUE;
	case R_KEY_DOWN: self->picker_move(+1); return R_TRUE;
	case R_KEY_ENTER:
	case R_KEY_KP_ENTER:
		if (mod) self->picker_open();
		else self->picker_enter();
		return R_TRUE;
	case R_KEY_BACKSPACE: {
		const char* raw = Rtext_input_get_text(self->path_input_);
		// Mod+Backspace at the folder's own path: up one level
		if (mod && raw && remote::normalize_posix(raw) == self->picker_dir_ && self->picker_dir_ != "/") {
			self->list_folder(remote::parent_posix(self->picker_dir_));
			return R_TRUE;
		}
		return R_FALSE;
	}
	case R_KEY_ESCAPE: self->picker_panel_->close(); return R_TRUE;
	default: return R_FALSE;
	}
}

void RemoteUi::on_folder_activated(Rid, int index, void* user_data) {
	auto* self = static_cast<RemoteUi*>(user_data);
	if (index >= 0 && index < static_cast<int>(self->picker_paths_.size())) self->list_folder(self->picker_paths_[static_cast<size_t>(index)]);
}

// ---------------------------------------------------------------------------
//  Tests and screenshots: EDITOR_RUN="remote:connect:acme-dev,wait,remote:open:ssh://acme-dev/srv/acme"
// ---------------------------------------------------------------------------

void RemoteUi::test(const std::string& what) {
	if (what == "menu") show_menu();
	else if (what.starts_with("connect:")) {
		if (auto t = remote::Target::parse(what.substr(8))) connect(*t);
	} else if (what.starts_with("sheet:")) show_connect(what.substr(6));
	else if (what == "sheet") show_connect();
	else if (what.starts_with("picker:")) show_folder_picker(what.substr(7));
	else if (what == "picker") show_folder_picker();
	else if (what.starts_with("open:")) open_folder(std::filesystem::path(what.substr(5)));
	else if (what == "disconnect") disconnect();
	else if (what == "drop" && connection_) {
		std::fprintf(stderr, "[%.3f] remote: dropping the transport (test)\n", std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count());
		connection_->drop_transport_for_test();
	}
	else if (what == "terminal") app_.commands().run("terminal.new");
	else if (what == "ports") ports_->show();
	else if (what.starts_with("forward:")) { // remote:forward:<remote>[:<local>]
		const std::string spec = what.substr(8);
		const size_t colon = spec.find(':');
		std::string error;
		ports_->forward(std::atoi(spec.substr(0, colon).c_str()), colon == std::string::npos ? 0 : std::atoi(spec.substr(colon + 1).c_str()), error);
	}
	else if (what == "state")
		std::fprintf(stderr, "[%.3f] remote: %s %s (connection %d) | %s\n", std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(), target_.key().c_str(), remote::Connection::state_name(state_),
			connection_ ? connection_->generation() : 0, detail_.c_str());
}

} // namespace ed
