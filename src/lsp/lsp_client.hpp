// One language server process: JSON-RPC over stdio with Content-Length
// framing (port of lsp/client.odin, lsp/jsonrpc.odin, lsp/transport*.odin).
//
// Threads: the reader thread of the child process splits and parses the
// messages (so large completion lists never cost the UI thread a parse) and
// hands each one to the UI thread with post_ui. Every callback of this class
// runs on the UI thread. The reader never holds a strong reference to the
// client, so destroying a client never waits on itself.
#pragma once

#include "core/process.hpp"
#include "core/json.hpp"

#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace ed::lsp {

namespace fs = std::filesystem;

struct ServerSpec {
	std::string id;    // "clangd"
	std::string name;  // "clangd" / "OLS"
	std::vector<std::string> command; // argv
	std::vector<std::string> extensions; // without dot: "c", "h"
	int priority = 0;
};

enum class ClientState { Starting, Ready, Failed, Stopped };

struct ServerCaps {
	bool completion = false, hover = false, definition = false, declaration = false, type_definition = false;
	bool implementation = false, references = false, rename = false, formatting = false, range_formatting = false;
	bool code_action = false, signature_help = false, document_symbol = false, workspace_symbol = false;
	bool document_highlight = false, execute_command = false;
	bool will_rename_files = false, did_rename_files = false; // workspace.fileOperations
	bool semantic_tokens = false; // textDocument/semanticTokens/full
	std::vector<std::string> semantic_types, semantic_modifiers; // the server's legend
	int sync = 1;                 // 0 none, 1 full, 2 incremental
	bool utf8 = false;            // positionEncoding "utf-8" (else UTF-16 code units)
	std::vector<std::string> completion_triggers, signature_triggers;
};

class LspClient : public std::enable_shared_from_this<LspClient> {
public:
	using ResponseHandler = std::function<void(const Json& result, const Json& error)>;
	using NotificationHandler = std::function<void(LspClient& client, const std::string& method, const Json& params)>;
	// a request the server sends us: returns the result to answer with
	using RequestHandler = std::function<Json(LspClient& client, const std::string& method, const Json& params)>;
	using StateHandler = std::function<void(LspClient& client)>;

	LspClient(ServerSpec spec, fs::path root, fs::path stderr_log);
	~LspClient();
	LspClient(const LspClient&) = delete;
	LspClient& operator=(const LspClient&) = delete;

	void on_notification(NotificationHandler handler) { on_notification_ = std::move(handler); }
	void on_request(RequestHandler handler) { on_request_ = std::move(handler); }
	void on_state(StateHandler handler) { on_state_ = std::move(handler); }

	// spawns the server and sends initialize; false when it cannot start
	bool start(const Json& initialization_options = {});
	// shutdown + exit; the process is killed if it does not leave
	void stop();

	// queued until the server answered initialize
	int request(const std::string& method, Json params, ResponseHandler handler);
	void notify(const std::string& method, Json params);
	void cancel(int id);

	ClientState state() const { return state_; }
	const ServerCaps& caps() const { return caps_; }
	const ServerSpec& spec() const { return spec_; }
	const fs::path& root() const { return root_; }
	// the server runs on the root's remote target (spawned there through the Host)
	bool remote() const { return !uri_prefix_.empty(); }
	const std::string& server_version() const { return server_version_; }
	const std::deque<std::string>& log() const { return log_; }
	const fs::path& stderr_log() const { return stderr_log_; }
	void add_log(std::string line);

private:
	struct Inbox; // owned by the reader thread

	void deliver(Json message);      // UI thread
	void exited(int code);           // UI thread
	void send(const Json& message);
	void set_state(ClientState state);
	void read_capabilities(const Json& capabilities);
	void flush_queue();

	ServerSpec spec_;
	fs::path root_;
	fs::path stderr_log_;
	std::string uri_prefix_; // a root on a remote target (docs/remote.md): its URIs are mapped both ways
	std::unique_ptr<Process> process_;
	ClientState state_ = ClientState::Starting;
	ServerCaps caps_;
	std::string server_version_;
	int next_id_ = 1;
	int initialize_id_ = 0;
	std::unordered_map<int, ResponseHandler> pending_;
	std::vector<Json> queue_; // messages waiting for initialize
	std::deque<std::string> log_;
	NotificationHandler on_notification_;
	RequestHandler on_request_;
	StateHandler on_state_;
	std::shared_ptr<bool> alive_; // posted tasks check it before touching `this`
};

} // namespace ed::lsp
