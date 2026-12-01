#include "remote/ports_ui.hpp"

#include "app/editor_app.hpp"
#include "core/files.hpp"
#include "core/json.hpp"
#include "core/modal_panel.hpp"
#include "core/toast.hpp"
#include "core/ui_kit.hpp"

#include <algorithm>
#include <cctype>
#include <format>

namespace ed {

namespace {
constexpr double kFirstScan = 1.5, kMaxScan = 30.0;

std::string local_url(int port) { return std::format("http://localhost:{}", port); }
} // namespace

RemotePorts::RemotePorts(EditorApp& app) : app_(app) {}

RemotePorts::~RemotePorts() {
	*alive_ = false;
	timer_.cancel();
	forwarder_.reset();
}

// ---------------------------------------------------------------------------
//  Host and state
// ---------------------------------------------------------------------------

std::filesystem::path RemotePorts::state_file() const {
	std::string name = key_;
	for (char& c : name) {
		if (!std::isalnum(static_cast<unsigned char>(c)) && c != '.' && c != '-' && c != '_') c = '-';
	}
	return files::config_dir() / "remote" / "ports" / (name + ".json");
}

void RemotePorts::load_state() {
	remembered_.clear();
	stopped_.clear();
	auto_forward_ = app_.config().remote_auto_forward; // Settings › Remote, for a new host
	std::string text;
	if (!files::read(state_file(), text)) return;
	const auto parsed = Json::parse(text);
	if (!parsed || !parsed->is_object()) return;
	auto_forward_ = (*parsed)["auto_forward"].as_bool(app_.config().remote_auto_forward);
	for (const Json& p : (*parsed)["forwarded"].items()) {
		const int remote = p["remote"].as_int();
		if (remote > 0) remembered_[remote] = p["local"].as_int();
	}
	for (const Json& p : (*parsed)["stopped"].items())
		if (p.as_int() > 0) stopped_.insert(p.as_int());
}

void RemotePorts::save_state() const {
	if (key_.empty()) return;
	Json forwarded = Json::array(), stopped = Json::array();
	for (const auto& [remote, local] : remembered_) forwarded.push(Json::object({ { "remote", remote }, { "local", local } }));
	for (int p : stopped_) stopped.push(p);
	Json doc = Json::object({ { "target", key_ }, { "auto_forward", auto_forward_ }, { "forwarded", std::move(forwarded) }, { "stopped", std::move(stopped) } });
	std::error_code error;
	std::filesystem::create_directories(state_file().parent_path(), error);
	files::write(state_file(), doc.dump());
}

void RemotePorts::attach(const std::shared_ptr<remote::Host>& host) {
	if (!host) return;
	const std::string key = host->target().key();
	if (host_ == host && key == key_) return;
	detach();
	host_ = host;
	key_ = key;
	forwarder_ = std::make_unique<remote::PortForwarder>(host);
	load_state();
	// what was forwarded the last time: forwarded again (the local listeners wait for programs)
	for (const auto& [remote, local] : remembered_) {
		std::string error;
		forward(remote, local, error, true);
	}
	refresh();
	poke();
}

void RemotePorts::detach() {
	timer_.cancel();
	forwarder_.reset(); // closes the listeners and their connections
	host_.reset();
	key_.clear();
	rows_.clear();
	announced_.clear();
	baseline_.clear();
	scanned_once_ = false;
	scanning_ = false;
	refresh();
}

std::vector<remote::PortForwarder::Forward> RemotePorts::forwards() const {
	return forwarder_ ? forwarder_->list() : std::vector<remote::PortForwarder::Forward>{};
}

bool RemotePorts::forward(int remote_port, int local_port, std::string& error, bool quiet) {
	if (!forwarder_) {
		error = "not connected";
		return false;
	}
	const int local = forwarder_->add(remote_port, local_port, error);
	if (local <= 0) {
		// the local number asked for is taken now: any free one
		if (local_port > 0) return forward(remote_port, 0, error, quiet);
		if (!quiet) app_.status("Port {}: {}", remote_port, error);
		return false;
	}
	remembered_[remote_port] = local == remote_port ? 0 : local;
	stopped_.erase(remote_port);
	save_state();
	Row& row = rows_[remote_port];
	row.port = remote_port;
	row.local = local;
	if (row.source.empty()) row.source = "added";
	refresh();
	if (!quiet) {
		app_.toast().show(Toast::Kind::Info, std::format("Port {} of {} → {}", remote_port, host_ ? host_->target().label() : std::string(), local_url(local)),
			"Open in Browser", [local] { Ropen_url(local_url(local).c_str()); }, 8.0);
	}
	return true;
}

// ---------------------------------------------------------------------------
//  Finding ports: scans while programs run (backing off), and what their output says
// ---------------------------------------------------------------------------

void RemotePorts::poke() {
	if (!host_) return;
	backoff_ = kFirstScan;
	schedule(kFirstScan);
}

void RemotePorts::announce(int port, const std::string& who) {
	if (!host_ || port <= 0) return;
	announced_[port] = who;
	Row& row = rows_[port];
	row.port = port;
	if (row.source.empty() || row.source == "detected") row.source = who;
	// a port a program just said it serves: auto-forwarded (it is new by definition), checked by a scan
	if (auto_forward_ && !row.local && !stopped_.contains(port)) {
		std::string error;
		forward(port, 0, error);
	}
	refresh();
	backoff_ = kFirstScan;
	schedule(0.3);
}

void RemotePorts::schedule(double seconds) {
	timer_.start(seconds, false, [this] { scan(); });
}

void RemotePorts::scan(bool force) {
	if (!host_ || scanning_) return;
	if (!host_->connected()) return; // the next connection pokes again
	// nothing of the workspace runs there: no scan (and none planned) until something starts
	const bool busy = busy_ ? busy_() : false;
	if (!busy && scanned_once_ && !force) return;
	scanning_ = true;
	std::weak_ptr<bool> alive = alive_;
	host_->ports([this, alive](remote::Result<std::vector<net::ListeningPort>> r) {
		auto ports = std::make_shared<std::vector<net::ListeningPort>>(r.ok() ? std::move(r.value) : std::vector<net::ListeningPort>{});
		const bool ok = r.ok();
		post_ui([this, alive, ports, ok] {
			if (alive.expired()) return;
			scanning_ = false;
			if (ok) scanned(std::move(*ports));
			if (busy_ && busy_()) {
				schedule(backoff_);
				backoff_ = std::min(kMaxScan, backoff_ * 2);
			}
		});
	});
}

void RemotePorts::scanned(std::vector<net::ListeningPort> ports) {
	// the user's own programs (a process known); system services are not the workspace's
	std::erase_if(ports, [](const net::ListeningPort& p) { return p.pid == 0 || (p.port < 1024 && p.port != 80 && p.port != 443); });
	// a remote that is this very machine (ssh localhost, the test transport): the forwarder's own
	// local listeners are not the remote's programs (forwarding them would chain)
	std::set<int> own;
	for (const auto& f : forwards())
		if (f.local_port != f.remote_port) own.insert(f.local_port);
	std::erase_if(ports, [&](const net::ListeningPort& p) { return own.contains(p.port); });
	std::set<int> now;
	if (!scanned_once_)
		for (const net::ListeningPort& p : ports) baseline_.insert(p.port);
	others_ = 0;
	for (const net::ListeningPort& p : ports) {
		now.insert(p.port);
		// what listened before the workspace ran anything (other projects, tools): counted, not
		// listed, unless forwarded or announced (typing its number forwards it)
		if (baseline_.contains(p.port) && !rows_.contains(p.port)) {
			++others_;
			continue;
		}
		Row& row = rows_[p.port];
		row.port = p.port;
		row.listening = true;
		row.process = p.process.empty() ? std::format("pid {}", p.pid) : std::format("{} (pid {})", p.process, p.pid);
		if (row.source.empty()) row.source = "detected";
		const bool fresh = scanned_once_ && !baseline_.contains(p.port);
		if (fresh && auto_forward_ && !row.local && !stopped_.contains(p.port)) {
			std::string error;
			forward(p.port, 0, error);
		}
	}
	scanned_once_ = true;
	// gone: forgotten unless forwarded (the listener keeps waiting for it)
	for (auto it = rows_.begin(); it != rows_.end();) {
		if (!now.contains(it->first)) {
			it->second.listening = false;
			it->second.process.clear();
			if (!it->second.local && !announced_.contains(it->first)) {
				it = rows_.erase(it);
				continue;
			}
		}
		++it;
	}
	refresh();
}

// ---------------------------------------------------------------------------
//  The sheet
// ---------------------------------------------------------------------------

bool RemotePorts::build() {
	if (panel_) return true;
	const Rid find = app_.widget("findwidget");
	const Rid overlay = find != R_INVALID_ID ? Rwidget_get_parent(find) : R_INVALID_ID;
	if (overlay == R_INVALID_ID) return false;
	panel_ = std::make_unique<ModalPanel>(overlay, files::generic(app_.ui_dir()), "Ports", "remote", "remote.ports.content");
	panel_->set_size_policy("remote.ports", 0.46f, 0.56f);
	const Rid page = Rwidget_create_from_xml_file(files::generic(app_.ui_dir() / "panels" / "remote_ports.xml").c_str());
	if (page == R_INVALID_ID) return false;
	Rwidget_add_child(panel_->content(), page);
	Rslot_set_fill(page, 1.0f);
	add_ = find_widget(page, "ports.add");
	forward_ = find_widget(page, "ports.forward");
	auto_ = find_widget(page, "ports.auto");
	list_ = find_widget(page, "ports.list");
	hint_ = find_widget(page, "ports.hint");
	state_ = find_widget(page, "ports.state");
	open_ = find_widget(page, "ports.open");
	copy_ = find_widget(page, "ports.copy");
	toggle_ = find_widget(page, "ports.toggle");
	remove_ = find_widget(page, "ports.remove");
	auto click = [](Rid button, void* user_data) {
		auto* self = static_cast<RemotePorts*>(user_data);
		post_ui([self, button] {
			if (button == self->forward_) self->add_typed();
			else if (button == self->open_) self->open_selected();
			else if (button == self->copy_) self->copy_selected();
			else if (button == self->toggle_) self->toggle_selected();
			else if (button == self->remove_) self->remove_selected();
		});
	};
	for (Rid b : { forward_, open_, copy_, toggle_, remove_ }) Rbutton_set_clicked_callback(b, click, this);
	Rcheckbox_set_changed_callback(auto_, [](Rid, int checked, void* user_data) {
		auto* self = static_cast<RemotePorts*>(user_data);
		self->auto_forward_ = checked != 0;
		self->save_state();
		self->app_.status("Ports: auto-forward {}", checked ? "on" : "off");
	}, this);
	Rlist_view_set_selection_changed_callback(list_, [](Rid, int, void* user_data) { static_cast<RemotePorts*>(user_data)->refresh(); }, this);
	Rlist_view_set_activated_callback(list_, [](Rid, int, void* user_data) {
		auto* self = static_cast<RemotePorts*>(user_data);
		post_ui([self] { self->open_selected(); });
	}, this);
	Rwidget_set_event_callback(list_, [](Rid, const REvent* event, void* user_data) -> int {
		auto* self = static_cast<RemotePorts*>(user_data);
		if (event->type != R_EVENT_KEY_DOWN) return R_FALSE;
		if (event->key == R_KEY_BACKSPACE || event->key == R_KEY_DELETE) {
			post_ui([self] { self->remove_selected(); });
			return R_TRUE;
		}
		return R_FALSE;
	}, this);
	Rwidget_set_event_callback(add_, [](Rid, const REvent* event, void* user_data) -> int {
		auto* self = static_cast<RemotePorts*>(user_data);
		if (event->type != R_EVENT_KEY_DOWN || (event->key != R_KEY_ENTER && event->key != R_KEY_KP_ENTER)) return R_FALSE;
		post_ui([self] { self->add_typed(); });
		return R_TRUE;
	}, this);
	panel_->on_open = [this] {
		refresh();
		Rwidget_focus(order_.empty() ? add_ : list_);
	};
	return true;
}

void RemotePorts::show() {
	if (!host_) {
		app_.status("Ports: connect to a host first (the ports are those of the remote's programs).");
		return;
	}
	if (!build()) return;
	panel_->set_subtitle(host_->target().label());
	panel_->open();
	scan(true); // what listens now, even when nothing of the workspace runs
}

void RemotePorts::refresh() {
	if (!panel_) return;
	const int before = Rlist_view_get_selected(list_);
	const int selected_port = before >= 0 && before < static_cast<int>(order_.size()) ? order_[static_cast<size_t>(before)] : 0;
	order_.clear();
	std::vector<remote::PortForwarder::Forward> live = forwards();
	for (auto& [port, row] : rows_) {
		const auto f = std::find_if(live.begin(), live.end(), [&](const auto& x) { return x.remote_port == port; });
		row.local = f == live.end() ? 0 : f->local_port;
		std::string state;
		if (row.local) {
			state = std::format("→ {}", local_url(row.local));
			if (f->open) state += std::format("   ·   {} open", f->open);
		} else {
			state = "not forwarded";
		}
		const std::string what = !row.process.empty() ? row.process : !row.listening && row.local ? std::string("nothing listens now") : std::string();
		row.text = std::format("{}  {:<6}  {:<34}  {}{}", row.local ? "\xE2\x97\x8F" : "\xE2\x97\x8B", row.port, state,
			what.empty() ? row.source : what, !what.empty() && !row.source.empty() && row.source != "detected" && row.source != "added" ? "   ·   " + row.source : "");
		order_.push_back(port);
	}
	Rlist_view_set_virtual_items(list_, static_cast<int>(order_.size()), &RemotePorts::on_text, this);
	int index = -1;
	for (size_t i = 0; i < order_.size(); ++i)
		if (order_[i] == selected_port) index = static_cast<int>(i);
	if (index < 0 && !order_.empty()) index = 0;
	if (index >= 0) Rlist_view_set_selected(list_, index);
	Rcheckbox_set_checked(auto_, auto_forward_ ? R_TRUE : R_FALSE);
	const Row* row = selected();
	for (Rid b : { open_, copy_, toggle_, remove_ }) Rwidget_set_enabled(b, row ? R_TRUE : R_FALSE);
	Rwidget_set_enabled(open_, row && row->local ? R_TRUE : R_FALSE);
	Rwidget_set_enabled(copy_, row && row->local ? R_TRUE : R_FALSE);
	Rbutton_set_text(toggle_, row && row->local ? "Stop Forwarding" : "Forward");
	const size_t forwarded = live.size();
	set_text(state_, host_ ? std::format("{} forwarded · {} found{}", forwarded, rows_.size(), others_ ? std::format(" · {} more listen there", others_) : std::string())
						   : std::string("not connected"));
	if (!row) {
		set_text(hint_, host_ ? "No port yet: run something on the remote (Run, a terminal) or type a port above." : "Connect to a host first.");
	} else if (row->local) {
		set_text(hint_, std::format("{} on this computer reaches 127.0.0.1:{} on {} over the connection (no extra ssh).", local_url(row->local), row->port,
			host_ ? host_->target().label() : std::string()));
	} else {
		set_text(hint_, std::format("Port {} listens on the remote; Forward makes it {} here.", row->port, local_url(row->port)));
	}
}

const char* RemotePorts::on_text(Rid, int index, void* user_data) {
	auto* self = static_cast<RemotePorts*>(user_data);
	if (index < 0 || index >= static_cast<int>(self->order_.size())) return "";
	const auto it = self->rows_.find(self->order_[static_cast<size_t>(index)]);
	return it == self->rows_.end() ? "" : it->second.text.c_str();
}

RemotePorts::Row* RemotePorts::selected() {
	if (!panel_) return nullptr;
	const int index = Rlist_view_get_selected(list_);
	if (index < 0 || index >= static_cast<int>(order_.size())) return nullptr;
	const auto it = rows_.find(order_[static_cast<size_t>(index)]);
	return it == rows_.end() ? nullptr : &it->second;
}

void RemotePorts::open_selected() {
	if (const Row* row = selected(); row && row->local) Ropen_url(local_url(row->local).c_str());
}

void RemotePorts::copy_selected() {
	if (const Row* row = selected(); row && row->local) {
		Rclipboard_set_text(local_url(row->local).c_str());
		app_.status("Copied {}", local_url(row->local));
	}
}

void RemotePorts::toggle_selected() {
	Row* row = selected();
	if (!row || !forwarder_) return;
	const int port = row->port;
	if (row->local) {
		forwarder_->remove(port);
		remembered_.erase(port);
		stopped_.insert(port);
		save_state();
		app_.status("Port {}: no longer forwarded", port);
		refresh();
		return;
	}
	std::string error;
	forward(port, 0, error);
}

void RemotePorts::remove_selected() {
	Row* row = selected();
	if (!row) return;
	const int port = row->port;
	if (forwarder_) forwarder_->remove(port);
	remembered_.erase(port);
	stopped_.insert(port);
	announced_.erase(port);
	save_state();
	rows_.erase(port);
	refresh();
}

void RemotePorts::add_typed() {
	const char* raw = Rtext_input_get_text(add_);
	std::string text = raw ? raw : "";
	text.erase(std::remove_if(text.begin(), text.end(), [](unsigned char c) { return std::isspace(c); }), text.end());
	if (text.empty()) return;
	// "8080" or "8080:18080" (remote:local); "localhost:8080" too
	if (text.starts_with("localhost:") || text.starts_with("127.0.0.1:")) text = text.substr(text.find(':') + 1);
	const size_t colon = text.find(':');
	const int remote_port = std::atoi(text.substr(0, colon).c_str());
	const int local_port = colon == std::string::npos ? 0 : std::atoi(text.substr(colon + 1).c_str());
	if (remote_port <= 0 || remote_port > 65535 || local_port < 0 || local_port > 65535) {
		app_.status("Ports: \"{}\" is not a port (8080, or 8080:18080)", text);
		return;
	}
	std::string error;
	if (forward(remote_port, local_port, error)) Rtext_input_set_text(add_, "");
}

} // namespace ed
