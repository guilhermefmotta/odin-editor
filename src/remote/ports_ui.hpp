// "Remote: Ports" (docs/remote.md, "Port forwarding"): the TCP ports the remote host's programs
// listen on and what this computer forwards to them (remote/port_forward: over the connection,
// no extra ssh). Ports are found two ways, never by idle polling:
//   - net/ports scans while the remote workspace has running programs (Run targets, terminals),
//     starting at 1.5 s and backing off to 30 s; nothing runs: no scan;
//   - a program's output announcing one ("listening on :8080", "http://localhost:5173")
//     (RunCenter tells announce()), which also scans at once.
// A port opened after the first scan is forwarded at once when "Auto-forward" is on (a toast
// offers to open it). What is forwarded, and the switch, are remembered per host in
// <config>/remote/ports/<host>.json and forwarded again on the next connection.
#pragma once

#include "core/raven.hpp"
#include "remote/host.hpp"
#include "remote/port_forward.hpp"

#include <Raven.h>

#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace ed {

class EditorApp;
class ModalPanel;

class RemotePorts {
public:
	explicit RemotePorts(EditorApp& app);
	~RemotePorts();

	// a target connected (its host) / gone
	void attach(const std::shared_ptr<remote::Host>& host);
	void detach();
	// the sheet
	void show();
	// a program of the remote workspace said it serves `port` (`who`: the Run target's name)
	void announce(int port, const std::string& who);
	// something started on the remote (a Run target, a terminal): scan soon, then back off
	void poke();
	// the remote has running programs: scans go on while it is so
	void set_busy_probe(std::function<bool()> busy) { busy_ = std::move(busy); }
	// forwarded ports (remote -> local), for the status bar / tests
	std::vector<remote::PortForwarder::Forward> forwards() const;
	bool forward(int remote_port, int local_port, std::string& error, bool quiet = false);

private:
	struct Row {
		int port = 0;
		std::string process, source; // "python3 (pid 4242)"; "Run: api", "detected", "added"
		int local = 0;                // 0: not forwarded
		bool listening = false;       // seen by the last scan
		std::string text;             // as listed
	};
	std::filesystem::path state_file() const;
	void load_state();
	void save_state() const;
	void schedule(double seconds);
	void scan(bool force = false);
	void scanned(std::vector<net::ListeningPort> ports);
	void refresh();
	bool build();
	Row* selected();
	void open_selected();
	void copy_selected();
	void toggle_selected();
	void remove_selected();
	void add_typed();
	static const char* on_text(Rid list, int index, void* user_data);

	EditorApp& app_;
	std::shared_ptr<remote::Host> host_;
	std::unique_ptr<remote::PortForwarder> forwarder_;
	std::string key_; // the host's target key
	bool auto_forward_ = true;
	std::map<int, int> remembered_;   // remote -> local asked for (forwarded on connect)
	std::set<int> stopped_;           // forwarding stopped by the user: not again automatically
	std::map<int, Row> rows_;         // by remote port
	std::map<int, std::string> announced_;
	std::set<int> baseline_;          // what listened at the first scan (not auto-forwarded, not listed)
	size_t others_ = 0;               // those still listening
	bool scanned_once_ = false, scanning_ = false;
	double backoff_ = 1.5;
	Timer timer_;
	std::function<bool()> busy_;
	std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);

	std::unique_ptr<ModalPanel> panel_;
	Rid add_ = R_INVALID_ID, list_ = R_INVALID_ID, auto_ = R_INVALID_ID, hint_ = R_INVALID_ID, state_ = R_INVALID_ID;
	Rid open_ = R_INVALID_ID, copy_ = R_INVALID_ID, toggle_ = R_INVALID_ID, remove_ = R_INVALID_ID, forward_ = R_INVALID_ID;
	std::vector<int> order_; // the rows' ports, in list order
};

} // namespace ed
