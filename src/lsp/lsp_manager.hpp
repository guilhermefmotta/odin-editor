// Language servers (port of lsp_integration.odin, lsp/manager.odin and the
// LSP dialogs): one client per (server, project root), started on the first
// file that needs it. Servers come from [[lsp.servers]] in editor.toml, then
// well-known ones found in PATH (clangd, ols, rust-analyzer, gopls, pyright /
// pylsp, typescript-language-server, zls).
//
// Features: diagnostics (markers + Problems tab), completion, hover,
// signature help, definition / declaration / type definition /
// implementation, references, document and workspace symbols, rename,
// formatting, code actions, a log tab. Nothing blocks the UI thread: every
// answer arrives through post_ui.
#pragma once

#include "app/module.hpp"
#include "core/draggable.hpp"
#include "core/raven.hpp"
#include "lsp/location_panel.hpp"

#include <Raven.h>

#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace ed {

namespace fs = std::filesystem;

class Document;
class Json;

namespace lsp {
class LspClient;
class LocationPanel;
class LocationPeek;
struct ServerSpec;
struct Location;
} // namespace lsp

class LspManager : public Module {
public:
	explicit LspManager(EditorApp& app);
	~LspManager() override;
	void init() override;
	void shutdown() override;

	void did_open(Document& doc);
	void did_change(Document& doc);
	void did_save(Document& doc);
	void did_close(Document& doc);

	// asks the server of the current document; false when it has none (the
	// caller then uses its own heuristic)
	bool goto_definition();
	bool has_server(const Document& doc) const;
	// false when the current document's server cannot (the caller searches itself)
	bool references();
	// formats a document with its server (format on save); done runs after the edits (or a
	// 1.5 s timeout). False when no server formats it (done is not called).
	bool format_document(Document& doc, std::function<void()> done);
	// a list of places in the modal over the editor (references, implementations...)
	void peek(const std::string& title, const std::string& subject, std::vector<lsp::Location> locations);
	// before a file / folder moves: the servers that want it return edits (imports,
	// `mod` lines...), which are applied; `done(handled)` runs after, at most ~3 s later.
	// handled: a server took care of the references.
	void will_rename(const fs::path& from, const fs::path& to, std::function<void(bool handled)> done);
	// after the move: the servers are told, open documents switch to their new URI
	void did_rename(const fs::path& from, const fs::path& to);
	// the symbol under the cursor: the server's rename, else every whole-word use in this file
	void rename_symbol();
	// the status bar and pane labels for the documents in front
	void refresh_status();
	// the id of every server it may start (editor.toml's, the plugins', the defaults): the plugin details, tests
	std::vector<std::string> server_ids() const;
	// a plugin's servers came or went (src/plugins): the running ones of these ids stop, and the open
	// files get the server they have now
	void servers_changed(const std::vector<std::string>& ids);
	// a remote target connected again (docs/remote.md): its servers (gone with the connection)
	// start again for the documents of that target
	void remote_reconnected(const std::string& target_key);

private:
	struct DocState {
		Document* doc = nullptr;
		std::string uri;
		std::string language_id;
		std::shared_ptr<lsp::LspClient> client;
		int version = 1;
		size_t synced_hash = 0;
		int semantic_generation = 0; // a newer request makes older answers stale
	};

	struct Diagnostic {
		int line = 0, column = 0, end_line = 0, end_column = 0; // byte columns
		char severity = 'E';
		std::string message;
		std::shared_ptr<const Json> raw; // for code actions
	};

	struct CompletionItem {
		std::string text, detail;
	};

	// servers
	std::vector<lsp::ServerSpec> specs() const;
	const lsp::ServerSpec* spec_for(const fs::path& path) const;
	fs::path root_for(const fs::path& path) const;
	std::shared_ptr<lsp::LspClient> client_for(const fs::path& path);
	void wire(lsp::LspClient& client);
	void on_notification(lsp::LspClient& client, const std::string& method, const Json& params);
	Json on_server_request(lsp::LspClient& client, const std::string& method, const Json& params);
	void restart_current();
	void stop_all();

	// documents
	DocState* state_of(Rid editor);
	DocState* current_state();
	void open_in_client(DocState& state);
	void sync(DocState& state); // didChange when the text changed since the last one
	Json text_document(const DocState& state) const;
	Json position_params(DocState& state) const;

	// diagnostics
	void publish_diagnostics(lsp::LspClient& client, const Json& params);
	void apply_markers(DocState& state);
	// names colored by kind from the server (semantic tokens), decoded on a worker
	void request_semantic_tokens(DocState& state);
	void refresh_problems(bool reveal);

	// features
	static void on_completion_request(Rid editor, const char* prefix, void* user_data);
	void request_completion(Rid editor, bool show_when_ready, int trigger_kind, const std::string& trigger_character);
	void hover();
	void signature_help(bool quiet);
	bool navigate(const char* method, const char* label);
	void document_symbols();
	void workspace_symbols();
	void rename();
	void format();
	void code_actions();
	void show_locations(const Json& result, const std::string& label, bool open_single);
	void show_popup(const std::string& markdown);
	void apply_workspace_edit(const Json& edit, const lsp::LspClient& client);
	void apply_edits_to_document(Document& doc, const Json& edits, bool utf8);
	void show_log();
	bool supports(const std::function<bool(const lsp::LspClient&)>& test) const;

	// servers on a remote target (docs/remote.md, phase 3): which of the known commands its login
	// shell finds (`command -v`, asked once per connection), the hints already given
	struct RemoteServers {
		bool probing = false, probed = false;
		std::unordered_map<std::string, std::string> found; // command -> its path there
		std::unordered_set<std::string> hinted;             // server ids told missing
	};
	RemoteServers* remote_servers(const fs::path& path);
	void probe_remote(const fs::path& path);
	void hint_missing(const fs::path& path);
	std::unordered_map<std::string, RemoteServers> remote_servers_; // by target key ("ssh://acme-dev")
	std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);

	std::vector<std::shared_ptr<lsp::LspClient>> clients_;
	std::unordered_set<std::string> failed_; // "id|root" that could not start: not retried until a restart
	mutable std::unordered_map<std::string, std::string> which_cache_;
	std::unordered_map<Rid, DocState> docs_;
	std::unordered_map<std::string, std::vector<Diagnostic>> diagnostics_; // by uri
	std::unique_ptr<lsp::LocationPanel> problems_, locations_;
	std::unique_ptr<lsp::LocationPeek> peek_;
	Timer problems_timer_;
	Timer completion_timer_;

	// completion cache: what the server answered for a word of a line
	Rid completion_editor_ = R_INVALID_ID;
	int completion_line_ = -1, completion_start_ = -1;
	std::vector<CompletionItem> completion_items_;
	int completion_request_ = 0;
	std::shared_ptr<lsp::LspClient> completion_client_;
	bool refreshing_completion_ = false;

	Rid popup_ = R_INVALID_ID, popup_label_ = R_INVALID_ID;
	Rid actions_popup_ = R_INVALID_ID, actions_list_ = R_INVALID_ID;
	// movable while shown; they open at the cursor again each time (no restore)
	std::unique_ptr<Draggable> popup_drag_, actions_drag_;
	std::vector<std::shared_ptr<const Json>> actions_;
	std::shared_ptr<lsp::LspClient> actions_client_;
	Rid log_editor_ = R_INVALID_ID;
	std::string progress_;
};

} // namespace ed
