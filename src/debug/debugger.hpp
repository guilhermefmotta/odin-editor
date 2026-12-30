// Debugger (Debug Adapter Protocol), sidebar page and bottom console
// (layout: dap_debugger_runtime_inspector). Port of the Odin editor's
// debug/manager.odin, debug_panel.odin, debug_cmds.odin and the evaluate /
// attach dialogs; the JDWP client (Java) is not ported.
//
// A session: initialize -> launch | attach -> (initialized event) ->
// setBreakpoints per file -> setExceptionBreakpoints -> configurationDone.
// On "stopped": threads, stackTrace, scopes; variables load when a scope or
// a structured value is expanded. Everything is asynchronous: requests carry
// callbacks that run on the UI thread.
#pragma once

#include "app/module.hpp"
#include "core/raven.hpp"
#include "debug/breakpoints.hpp"
#include "core/json.hpp"
#include "debug/launch_config.hpp"

#include <Raven.h>

#include <deque>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace ed {

namespace fs = std::filesystem;

namespace dap {
class DapClient;
}

class Debugger : public Module {
public:
	explicit Debugger(EditorApp& app);
	~Debugger() override;
	void init() override;
	void shutdown() override;

	enum class State { Idle, Starting, Running, Stopped };
	State state() const { return state_; }

	void toggle_breakpoint();
	void start_or_continue();
	void start(const dap::LaunchConfig& launch);
	void stop();
	void restart();
	void pause();
	void step(const char* command); // "next", "stepIn", "stepOut"
	void evaluate_prompt();
	void attach_tcp_prompt();
	// launch.toml / editor.toml read again, with the enabled plugins' adapters (src/plugins)
	void refresh_configs() { reload_configs(); }
	// the adapters known now (their ids): the plugin details, tests
	std::vector<std::string> adapter_ids() const;

private:
	struct Frame {
		int id = 0;
		std::string name, path;
		int line = 0, column = 0;
	};
	struct ThreadInfo {
		int id = 0;
		std::string name;
	};
	// an item of the stack tree: a thread (frame < 0) or one of its frames
	struct StackItem {
		int thread_id = 0;
		int frame = -1;
	};
	// a row of the variables / watch trees; children load on expand
	struct VarNode {
		int reference = 0;
		Rid tree = R_INVALID_ID;
		Rid item = R_INVALID_ID;
		Rid placeholder = R_INVALID_ID;
		bool populated = false;
		int generation = 0;
	};

	// session
	void ensure_breakpoints_loaded();
	void reload_configs();
	void fill_configs(); // the combo box from configs_
	int configs_generation_ = 0;
	std::optional<dap::LaunchConfig> choose_launch();
	void begin(dap::LaunchConfig launch, dap::AdapterConfig adapter);
	void on_initialized_response(const Json& capabilities);
	void configure();
	void send_breakpoints(const std::string& path);
	void on_event(const std::string& event, const Json& body);
	void on_stopped(const Json& body);
	void on_session_ended(const std::string& reason);
	void set_state(State state);

	// views
	void load_threads_and_stack(int thread_id);
	void select_frame(int index);
	void clear_inspection();
	void add_var(Rid tree, Rid parent, const std::string& text, int reference, bool expand);
	void populate(VarNode& node);
	void check_expanded();
	void refresh_watches();
	void refresh_breakpoint_list();
	void refresh_markers();
	void append_console(const std::string& text);
	// the Debug Console's tab in the bottom panel (put back when it was closed)
	void show_console();
	void evaluate(const std::string& expression, const char* context);

	static void on_stack_selected(Rid tree, Rid item, void* user_data);
	static int on_tree_event(Rid tree, const REvent* event, void* user_data);
	static void on_breakpoint_activated(Rid list, int index, void* user_data);

	// widgets
	Rid panel_ = R_INVALID_ID, console_ = R_INVALID_ID;
	Rid state_label_{}, state_box_{}, location_{}, config_combo_{}, adapter_label_{};
	Rid stack_tree_{}, frames_count_{}, vars_tree_{}, watch_tree_{}, watch_input_{};
	Rid bp_list_{}, bp_count_{}, console_out_{}, console_in_{};

	// state
	std::shared_ptr<dap::DapClient> client_;
	dap::DebugConfigs configs_;
	dap::LaunchConfig launch_;
	std::string adapter_id_;
	Json capabilities_;
	State state_ = State::Idle;
	bool configured_ = false;
	bool restart_pending_ = false;
	int stopped_thread_ = 0;
	std::vector<ThreadInfo> threads_;
	std::vector<Frame> frames_;
	int active_frame_ = -1;
	std::string paused_path_;
	int paused_line_ = 0; // 1-based, 0 none

	dap::BreakpointStore breakpoints_;
	fs::path breakpoints_for_;
	bool breakpoints_loaded_ = false;
	std::vector<std::pair<std::string, int>> breakpoint_rows_;

	std::deque<StackItem> stack_items_;
	std::deque<VarNode> var_nodes_;
	int generation_ = 0;
	std::vector<std::string> watches_;
	std::string last_program_;

	std::string console_text_;
	Timer console_timer_;
	Timer stop_timer_;
};

} // namespace ed
