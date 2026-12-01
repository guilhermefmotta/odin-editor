// Remote development in the window (docs/remote.md, "UI"): the target selector in the header
// ("Local ▾", "SSH: acme-dev ▾" with a state dot), its menu, "Connect to Host…" and "Open Remote
// Folder…" sheets, the connection's state in the header and the status bar, the recent hosts
// (<config>/remote-hosts.json), and the gate that keeps local tools (git, Claude, LSP, run…) off a
// remote workspace until a later phase.
#pragma once

#include "app/module.hpp"
#include "core/raven.hpp"
#include "remote/connection.hpp"
#include "remote/host.hpp"
#include "remote/latency.hpp"
#include "remote/target.hpp"

#include <Raven.h>

#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace ed {

class ModalPanel;
class RemotePorts;
class DevContainers;
class RemoteRoutines;

class RemoteUi : public Module {
public:
	static constexpr const char* kLaterPhase = "Runs on this computer only (not on a remote workspace)";

	explicit RemoteUi(EditorApp& app);
	~RemoteUi() override;
	void init() override;
	void shutdown() override;

	// the window's target (Local until a host is connected)
	const remote::Target& target() const { return target_; }
	std::shared_ptr<remote::Connection> connection() const { return connection_; }
	// connects to `target` (another one is closed first); `then` runs on the UI thread once connected
	void connect(const remote::Target& target, std::function<void()> then = {});
	// closes the connection (and a remote workspace of it): back to Local
	void disconnect();
	// a folder of a remote target (ssh://host/path): connected first when needed, then the workspace
	void open_folder(const std::filesystem::path& uri);
	void show_menu();
	void show_connect(const std::string& text = {});
	void show_folder_picker(const std::string& start = {});
	// the picker whose "Open" gives the folder to `on_open` (Dev Containers: Open Folder in Container…)
	void show_folder_picker(const std::string& start, std::function<void(const std::filesystem::path&)> on_open);
	// "Open Recent…": recent folders of every target (badges SSH / WSL / Container / Local);
	// Enter opens here, Mod+Enter in a new window
	void show_recent();
	// another window (process) with its own target: `arg` a folder / URI, "--target=<key>", or nothing
	void new_window(const std::string& arg = {});
	// remote-hosts.json changed (Settings › Remote forgot a host)
	void reload_recents();
	DevContainers& containers() { return *containers_; }
	RemoteRoutines& routines() { return *routines_; }
	const remote::LatencyMeter& latency() const { return latency_; }

	// the forwarded ports of the connected host ("Remote: Ports")
	RemotePorts& ports() { return *ports_; }
	// why a command does not run on the workspace now ("": it runs)
	std::string blocked(std::string_view command_id) const;
	// EDITOR_RUN "remote:<what>" (tests, screenshots)
	void test(const std::string& what);

private:
	void on_state(remote::Connection::State state, const std::string& detail);
	void refresh_selector();
	void refresh_banner();     // "Connection lost — reconnecting…" above the editor
	void schedule_ping();      // the latency: a ping now and then while connected
	void check_stale();        // the server installed is not this editor's build: "Update Server"
	void offer_reattach();     // terminals the host kept (from another editor / before a restart)
	remote::ConnectOptions options_for(const remote::Target& target) const;
	void apply_gates();
	void show_error_details();
	void load_known_hosts();
	void remember(const std::string& folder);
	std::filesystem::path recents_file() const;

	// "Connect to Host…"
	bool build_connect();
	void fill_hosts();
	void move_host(int delta);
	void accept_host();
	static const char* on_host_text(Rid list, int index, void* user_data);
	static int on_host_key(Rid input, const REvent* event, void* user_data);
	static void on_host_changed(Rid input, const char* text, void* user_data);
	static void on_host_activated(Rid list, int index, void* user_data);
	static void on_host_selected(Rid list, int index, void* user_data);
	struct HostItem {
		std::string text;   // as listed
		std::string target; // what Target::parse takes
		std::string hint;   // below the list when selected
	};
	bool connect_new_window_ = false; // "New Window with Target…": the host goes to a new window
	std::unique_ptr<ModalPanel> connect_panel_;
	Rid host_input_ = R_INVALID_ID, host_list_ = R_INVALID_ID, host_hint_ = R_INVALID_ID, host_go_ = R_INVALID_ID;
	std::vector<HostItem> host_items_;

	// "Open Remote Folder…"
	bool build_picker();
	void list_folder(const std::string& path);
	void picker_move(int delta);
	void picker_enter();
	void picker_open();
	static const char* on_folder_text(Rid list, int index, void* user_data);
	static int on_path_key(Rid input, const REvent* event, void* user_data);
	static void on_folder_activated(Rid list, int index, void* user_data);
	std::unique_ptr<ModalPanel> picker_panel_;
	Rid path_input_ = R_INVALID_ID, folder_list_ = R_INVALID_ID, folder_status_ = R_INVALID_ID;
	std::string picker_dir_;          // the folder listed
	std::vector<std::string> picker_paths_; // the rows' folders (absolute remote paths)
	std::vector<std::string> picker_texts_;
	int picker_generation_ = 0;
	std::function<void(const std::filesystem::path&)> picker_on_open_;

	// "Open Recent…"
	bool build_recent();
	void fill_recent();
	void accept_recent(bool new_window);
	static const char* on_recent_text(Rid list, int index, void* user_data);
	static int on_recent_key(Rid input, const REvent* event, void* user_data);
	struct RecentItem {
		std::string text, uri, hint;
	};
	std::unique_ptr<ModalPanel> recent_panel_;
	Rid recent_input_ = R_INVALID_ID, recent_list_ = R_INVALID_ID, recent_hint_ = R_INVALID_ID, recent_go_ = R_INVALID_ID;
	std::vector<RecentItem> recent_items_;

	remote::Target target_;
	std::shared_ptr<remote::Connection> connection_;
	std::shared_ptr<remote::Host> host_;
	remote::Connection::State state_ = remote::Connection::State::Disconnected;
	std::string detail_;
	bool was_connected_ = false;
	std::vector<std::function<void()>> then_;
	remote::RecentHosts recents_;
	std::vector<std::string> ssh_hosts_, wsl_distros_;
	std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
	Rid menu_ = R_INVALID_ID;
	std::vector<std::function<void()>> menu_actions_;
	std::map<Rid, std::string> gated_tooltips_; // buttons turned off, with their own tooltip
	bool gated_ = false;
	std::unique_ptr<RemotePorts> ports_;
	std::unique_ptr<DevContainers> containers_;
	std::unique_ptr<RemoteRoutines> routines_;
	remote::LatencyMeter latency_;
	Timer ping_timer_;
	bool pinging_ = false;
	bool reattach_offered_ = false;
	bool stale_warned_ = false;
};

} // namespace ed
