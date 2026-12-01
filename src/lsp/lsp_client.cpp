#include "lsp/lsp_client.hpp"

#include "core/files.hpp"
#include "core/raven.hpp"
#include "lsp/lsp_util.hpp"

#include <cstdio>
#include <format>

namespace ed::lsp {

namespace {

constexpr size_t kMaxLogLines = 2000;
constexpr size_t kMaxMessageBytes = 256u * 1024u * 1024u;

// What the editor can do, sent with initialize.
Json client_capabilities() {
	auto string_array = [](std::initializer_list<const char*> values) {
		Json array = Json::array();
		for (const char* v : values) array.push(v);
		return array;
	};
	return Json::object({
		{ "general", Json::object({ { "positionEncodings", string_array({ "utf-8", "utf-16" }) } }) },
		{ "workspace", Json::object({
			{ "applyEdit", true },
			{ "workspaceEdit", Json::object({ { "documentChanges", true } }) },
			{ "configuration", true },
			{ "workspaceFolders", true },
			{ "symbol", Json::object({ { "dynamicRegistration", false } }) },
			{ "executeCommand", Json::object({ { "dynamicRegistration", false } }) },
			// renaming a file in the explorer asks the server for the edits (imports, mod declarations)
			{ "fileOperations", Json::object({ { "willRename", true }, { "didRename", true } }) },
		}) },
		{ "textDocument", Json::object({
			{ "synchronization", Json::object({ { "didSave", true }, { "willSave", false } }) },
			{ "completion", Json::object({
				{ "completionItem", Json::object({ { "snippetSupport", false }, { "documentationFormat", string_array({ "plaintext", "markdown" }) } }) },
				{ "contextSupport", true },
			}) },
			{ "hover", Json::object({ { "contentFormat", string_array({ "markdown", "plaintext" }) } }) },
			{ "signatureHelp", Json::object({ { "signatureInformation", Json::object({ { "documentationFormat", string_array({ "plaintext" }) } }) } }) },
			{ "definition", Json::object({ { "linkSupport", true } }) },
			{ "declaration", Json::object({ { "linkSupport", true } }) },
			{ "typeDefinition", Json::object({ { "linkSupport", true } }) },
			{ "implementation", Json::object({ { "linkSupport", true } }) },
			{ "references", Json::object() },
			{ "documentSymbol", Json::object({ { "hierarchicalDocumentSymbolSupport", true } }) },
			{ "formatting", Json::object() },
			{ "rangeFormatting", Json::object() },
			{ "rename", Json::object({ { "prepareSupport", false } }) },
			{ "codeAction", Json::object({
				{ "codeActionLiteralSupport", Json::object({ { "codeActionKind", Json::object({ { "valueSet",
					string_array({ "", "quickfix", "refactor", "refactor.extract", "refactor.inline", "refactor.rewrite", "source", "source.organizeImports" }) } }) } }) },
			}) },
			{ "publishDiagnostics", Json::object({ { "relatedInformation", false } }) },
			{ "documentHighlight", Json::object() },
			// names colored by what they are (parameter, property, method...): see LspManager::request_semantic_tokens
			{ "semanticTokens", Json::object({
				{ "requests", Json::object({ { "full", true } }) },
				{ "tokenTypes", string_array({ "namespace", "type", "class", "enum", "interface", "struct", "typeParameter",
					"parameter", "variable", "property", "enumMember", "event", "function", "method", "macro", "keyword",
					"modifier", "comment", "string", "number", "regexp", "operator", "decorator" }) },
				{ "tokenModifiers", string_array({ "declaration", "definition", "readonly", "static", "deprecated", "abstract",
					"async", "modification", "documentation", "defaultLibrary" }) },
				{ "formats", string_array({ "relative" }) },
				{ "overlappingTokenSupport", false },
				{ "multilineTokenSupport", false },
			}) },
		}) },
		{ "window", Json::object({ { "workDoneProgress", true } }) },
	});
}

bool provider(const Json& value) { return value.is_object() || value.as_bool(false); }

} // namespace

// Bytes from the pipe -> whole messages; lives on the reader thread.
struct LspClient::Inbox {
	LspClient* client = nullptr;
	std::shared_ptr<bool> alive;
	std::string buffer;
	std::string uri_prefix; // a server on a remote: its file:// URIs become the editor's

	void feed(std::string_view chunk) {
		buffer.append(chunk);
		for (;;) {
			// the header may be preceded by stray output: find it
			const size_t header = buffer.find("Content-Length:");
			if (header == std::string::npos) {
				// keep a possible partial header at the end
				if (buffer.size() > 64) buffer.erase(0, buffer.size() - 64);
				return;
			}
			const size_t end = buffer.find("\r\n\r\n", header);
			if (end == std::string::npos) return;
			const size_t length = std::strtoull(buffer.c_str() + header + 15, nullptr, 10);
			const size_t body = end + 4;
			if (length > kMaxMessageBytes) {
				buffer.erase(0, body);
				continue;
			}
			if (buffer.size() < body + length) return;
			auto message = uri_prefix.empty() ? Json::parse(std::string_view(buffer).substr(body, length))
											  : Json::parse(to_editor_uris(std::string_view(buffer).substr(body, length), uri_prefix));
			buffer.erase(0, body + length);
			if (!message) continue;
			auto shared = std::make_shared<Json>(std::move(*message));
			post_ui([client = client, alive = alive, shared] {
				if (*alive) client->deliver(std::move(*shared));
			});
		}
	}
};

LspClient::LspClient(ServerSpec spec, fs::path root, fs::path stderr_log)
	: spec_(std::move(spec)), root_(std::move(root)), stderr_log_(std::move(stderr_log)), uri_prefix_(remote_uri_prefix(root_)),
	  alive_(std::make_shared<bool>(true)) {}

LspClient::~LspClient() {
	*alive_ = false;
	process_.reset(); // terminates the child, joins its reader thread
}

void LspClient::add_log(std::string line) {
	log_.push_back(std::move(line));
	while (log_.size() > kMaxLogLines) log_.pop_front();
}

void LspClient::set_state(ClientState state) {
	if (state_ == state) return;
	state_ = state;
	if (on_state_) on_state_(*this);
}

bool LspClient::start(const Json& initialization_options) {
	// stderr has a pipe of its own (the protocol is on stdout) and goes to a log
	// file: servers write their logs there, clangd a lot. Written by the reader thread only.
	std::shared_ptr<std::FILE> err_log;
	if (!stderr_log_.empty()) {
		std::error_code error;
		fs::create_directories(stderr_log_.parent_path(), error);
		if (std::FILE* file = std::fopen(files::generic(stderr_log_).c_str(), "ab")) err_log.reset(file, std::fclose);
	}
	auto inbox = std::make_shared<Inbox>();
	inbox->client = this;
	inbox->alive = alive_;
	inbox->uri_prefix = uri_prefix_;
	auto alive = alive_;
	process_ = Process::spawn(
		spec_.command, root_, [inbox](std::string_view chunk) { inbox->feed(chunk); },
		[this, alive](int code) {
			post_ui([this, alive, code] {
				if (*alive) exited(code);
			});
		},
		{}, [err_log](std::string_view chunk) {
			if (err_log) {
				std::fwrite(chunk.data(), 1, chunk.size(), err_log.get());
				std::fflush(err_log.get());
			}
		});
	if (!process_) {
		add_log(std::format("cannot start {}", spec_.command.empty() ? std::string() : spec_.command.front()));
		set_state(ClientState::Failed);
		return false;
	}
	add_log(std::format("started {} in {}", spec_.name, files::generic(root_)));

	const std::string root_uri = path_to_uri(root_);
	Json params = Json::object({
		{ "processId", Json() },
		{ "clientInfo", Json::object({ { "name", "custom_editor" }, { "version", "0.1" } }) },
		{ "rootUri", root_uri },
		{ "rootPath", uri_prefix_.empty() ? files::generic(root_) : remote_host_path(root_) },
		{ "capabilities", client_capabilities() },
		{ "workspaceFolders", Json::array({ Json::object({ { "uri", root_uri }, { "name", root_.filename().string() } }) }) },
	});
	if (!initialization_options.is_null()) params.set("initializationOptions", initialization_options);
	initialize_id_ = next_id_++;
	send(Json::object({ { "jsonrpc", "2.0" }, { "id", initialize_id_ }, { "method", "initialize" }, { "params", std::move(params) } }));
	pending_[initialize_id_] = [this](const Json& result, const Json& error) {
		if (!error.is_null()) {
			add_log("initialize failed: " + error["message"].as_string());
			set_state(ClientState::Failed);
			return;
		}
		read_capabilities(result["capabilities"]);
		server_version_ = result["serverInfo"]["version"].as_string();
		send(Json::object({ { "jsonrpc", "2.0" }, { "method", "initialized" }, { "params", Json::object() } }));
		// what was queued while starting (didOpen of the files already open) goes first:
		// whoever reacts to Ready may ask about those files at once
		flush_queue();
		set_state(ClientState::Ready);
	};
	return true;
}

void LspClient::read_capabilities(const Json& c) {
	caps_.completion = provider(c["completionProvider"]);
	caps_.hover = provider(c["hoverProvider"]);
	caps_.definition = provider(c["definitionProvider"]);
	caps_.declaration = provider(c["declarationProvider"]);
	caps_.type_definition = provider(c["typeDefinitionProvider"]);
	caps_.implementation = provider(c["implementationProvider"]);
	caps_.references = provider(c["referencesProvider"]);
	caps_.rename = provider(c["renameProvider"]);
	caps_.will_rename_files = c["workspace"]["fileOperations"].has("willRename");
	caps_.did_rename_files = c["workspace"]["fileOperations"].has("didRename");
	caps_.formatting = provider(c["documentFormattingProvider"]);
	caps_.range_formatting = provider(c["documentRangeFormattingProvider"]);
	caps_.code_action = provider(c["codeActionProvider"]);
	caps_.signature_help = provider(c["signatureHelpProvider"]);
	caps_.document_symbol = provider(c["documentSymbolProvider"]);
	caps_.workspace_symbol = provider(c["workspaceSymbolProvider"]);
	caps_.document_highlight = provider(c["documentHighlightProvider"]);
	caps_.execute_command = provider(c["executeCommandProvider"]);
	caps_.utf8 = c["positionEncoding"].as_string() == "utf-8";
	if (const Json& st = c["semanticTokensProvider"]; st.is_object()) {
		caps_.semantic_tokens = st["full"].as_bool(false) || st["full"].is_object();
		for (const Json& t : st["legend"]["tokenTypes"].items()) caps_.semantic_types.push_back(t.as_string());
		for (const Json& m : st["legend"]["tokenModifiers"].items()) caps_.semantic_modifiers.push_back(m.as_string());
	}
	const Json& sync = c["textDocumentSync"];
	caps_.sync = sync.is_number() ? sync.as_int() : sync["change"].as_int(1);
	caps_.completion_triggers.clear();
	for (const Json& t : c["completionProvider"]["triggerCharacters"].items()) caps_.completion_triggers.push_back(t.as_string());
	caps_.signature_triggers.clear();
	for (const Json& t : c["signatureHelpProvider"]["triggerCharacters"].items()) caps_.signature_triggers.push_back(t.as_string());
}

void LspClient::flush_queue() {
	std::vector<Json> queued;
	queued.swap(queue_);
	for (const Json& message : queued) send(message);
}

void LspClient::send(const Json& message) {
	if (!process_ || !process_->running()) return;
	std::string body = uri_prefix_.empty() ? message.dump() : to_host_uris(message.dump(), uri_prefix_);
	std::string frame = std::format("Content-Length: {}\r\n\r\n", body.size());
	frame += body;
	process_->write(frame);
}

int LspClient::request(const std::string& method, Json params, ResponseHandler handler) {
	if (state_ == ClientState::Failed || state_ == ClientState::Stopped) return 0;
	const int id = next_id_++;
	pending_[id] = std::move(handler);
	Json message = Json::object({ { "jsonrpc", "2.0" }, { "id", id }, { "method", method }, { "params", std::move(params) } });
	if (state_ == ClientState::Ready) send(message);
	else queue_.push_back(std::move(message));
	return id;
}

void LspClient::notify(const std::string& method, Json params) {
	if (state_ == ClientState::Failed || state_ == ClientState::Stopped) return;
	Json message = Json::object({ { "jsonrpc", "2.0" }, { "method", method }, { "params", std::move(params) } });
	if (state_ == ClientState::Ready) send(message);
	else queue_.push_back(std::move(message));
}

void LspClient::cancel(int id) {
	if (pending_.erase(id) && state_ == ClientState::Ready) notify("$/cancelRequest", Json::object({ { "id", id } }));
}

void LspClient::stop() {
	if (state_ == ClientState::Stopped || state_ == ClientState::Failed || !process_) {
		set_state(ClientState::Stopped);
		return;
	}
	if (state_ == ClientState::Ready) {
		const int id = next_id_++;
		pending_[id] = [this](const Json&, const Json&) { send(Json::object({ { "jsonrpc", "2.0" }, { "method", "exit" } })); };
		send(Json::object({ { "jsonrpc", "2.0" }, { "id", id }, { "method", "shutdown" } }));
	}
	add_log("stopping");
	set_state(ClientState::Stopped);
}

void LspClient::deliver(Json message) {
	const Json& id = message["id"];
	const bool has_method = message.has("method");
	if (!id.is_null() && !has_method) {
		// a response
		const int key = id.as_int(-1);
		const auto it = pending_.find(key);
		if (it == pending_.end()) return;
		ResponseHandler handler = std::move(it->second);
		pending_.erase(it);
		if (handler) handler(message["result"], message["error"]);
		return;
	}
	const std::string& method = message["method"].as_string();
	if (!id.is_null()) {
		// a request of the server: answer it
		Json result;
		if (on_request_) result = on_request_(*this, method, message["params"]);
		Json reply = Json::object({ { "jsonrpc", "2.0" }, { "id", id }, { "result", std::move(result) } });
		send(reply);
		return;
	}
	if (method == "window/logMessage" || method == "window/showMessage") add_log(message["params"]["message"].as_string());
	if (on_notification_) on_notification_(*this, method, message["params"]);
}

void LspClient::exited(int code) {
	add_log(std::format("{} exited with code {}", spec_.name, code));
	// pending answers will never come
	auto pending = std::move(pending_);
	pending_.clear();
	const Json error = Json::object({ { "code", -32099 }, { "message", "server exited" } });
	for (auto& [id, handler] : pending) {
		if (handler) handler(Json(), error);
	}
	set_state(state_ == ClientState::Stopped ? ClientState::Stopped : ClientState::Failed);
}

} // namespace ed::lsp
