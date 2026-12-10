// Unit tests of Claude's MCP tools: the MCP protocol handling (against a fake
// editor) and the local IPC channel (a real server and client in this process).
#include "core/ipc.hpp"
#include "mcp/mcp_server.hpp"
#include "panels/claude_integration.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace {

int g_failures = 0;
int g_checks = 0;

#define CHECK(condition)                                                                  \
	do {                                                                                  \
		++g_checks;                                                                       \
		if (!(condition)) {                                                               \
			++g_failures;                                                                 \
			std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #condition); \
		}                                                                                 \
	} while (0)

using ed::Json;

class FakeEditor final : public ed::mcp::EditorLink {
public:
	std::string last_method;
	Json last_params;
	bool running = true;
	std::optional<Json> call(const std::string& method, const Json& params, std::string& error) override {
		last_method = method;
		last_params = params;
		if (!running) {
			error = "the editor is not running";
			return std::nullopt;
		}
		if (method == "editor_state") return Json::object({ { "open_files", Json::array({ "/a/b.cpp" }) } });
		if (method == "browser_screenshot") return Json::object({ { "image", "iVBORw0KGgo=" }, { "mime", "image/png" }, { "text", "Screenshot of http://localhost:4200/" } });
		return Json::object({ { "text", "done: " + method }, { "is_error", method == "add_place" } });
	}
};

Json parse(const std::optional<std::string>& line) {
	if (!line) return Json();
	const auto v = Json::parse(*line);
	return v ? *v : Json();
}

void test_mcp_protocol() {
	FakeEditor editor;
	ed::mcp::Server server(editor, "s-1", "/work/repo");

	// initialize: the asked version when known, the newest otherwise
	Json r = parse(server.handle(R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-03-26","capabilities":{}}})"));
	CHECK(r["jsonrpc"].as_string() == "2.0");
	CHECK(r["id"].as_int() == 1);
	CHECK(r["result"]["protocolVersion"].as_string() == "2025-03-26");
	CHECK(r["result"]["serverInfo"]["name"].as_string() == "odin");
	CHECK(r["result"]["capabilities"].has("tools"));
	r = parse(server.handle(R"({"jsonrpc":"2.0","id":"x","method":"initialize","params":{"protocolVersion":"1999-01-01"}})"));
	CHECK(r["id"].as_string() == "x");
	CHECK(r["result"]["protocolVersion"].as_string() == "2025-06-18");

	// notifications get no answer
	CHECK(!server.handle(R"({"jsonrpc":"2.0","method":"notifications/initialized"})"));
	CHECK(!server.handle(R"({"jsonrpc":"2.0","method":"notifications/cancelled","params":{"requestId":3}})"));

	r = parse(server.handle(R"({"jsonrpc":"2.0","id":2,"method":"ping"})"));
	CHECK(r["result"].is_object());

	// tools/list: the tools, each with an object input schema
	r = parse(server.handle(R"({"jsonrpc":"2.0","id":3,"method":"tools/list"})"));
	const Json tools = r["result"]["tools"]; // a copy: r is reassigned below
	CHECK(tools.size() == 39); // 29 + delegate, delegation_status, delegation_result, delegation_cancel, run_flow (src/flow) + message_agent, reply, inbox_agent, queue_task, queue_status (src/agentmsg)
	std::vector<std::string> names;
	for (const Json& t : tools.items()) {
		names.push_back(t["name"].as_string());
		CHECK(t["inputSchema"]["type"].as_string() == "object");
		CHECK(!t["description"].as_string().empty());
	}
	for (const char* n : { "editor_state", "open_file", "show_diff", "mark_for_review", "add_place", "set_status", "ask_user", "run_targets",
			 "run_logs", "docker_containers", "pipeline_status", "job_log", "mr_list", "mr_detail", "mr_threads", "run_start", "run_stop", "run_restart", "remember", "save_clip",
			 "browser_open", "browser_reload", "browser_screenshot", "browser_console", "browser_network_errors", "browser_dom_query", "browser_click", "browser_type" })
		CHECK(std::find(names.begin(), names.end(), n) != names.end());
	// the browser tools: forwarded like the others; a screenshot comes back as an image block, its caption after it
	r = parse(server.handle(R"({"jsonrpc":"2.0","id":43,"method":"tools/call","params":{"name":"browser_screenshot","arguments":{"selector":"h1"}}})"));
	CHECK(editor.last_method == "browser_screenshot" && editor.last_params["selector"].as_string() == "h1" && editor.last_params["session"].as_string() == "s-1");
	CHECK(r["result"]["content"][0]["type"].as_string() == "image" && r["result"]["content"][0]["mimeType"].as_string() == "image/png");
	CHECK(r["result"]["content"][0]["data"].as_string() == "iVBORw0KGgo=" && r["result"]["content"][1]["text"].as_string().starts_with("Screenshot"));
	r = parse(server.handle(R"({"jsonrpc":"2.0","id":44,"method":"tools/call","params":{"name":"browser_dom_query","arguments":{"selector":"h1.title"}}})"));
	CHECK(editor.last_method == "browser_dom_query" && r["result"]["content"][0]["text"].as_string() == "done: browser_dom_query");

	// tools/call: forwarded with the session and the folder
	r = parse(server.handle(
		R"({"jsonrpc":"2.0","id":4,"method":"tools/call","params":{"name":"mark_for_review","arguments":{"files":[{"path":"a.cpp","note":"n"}]}}})"));
	CHECK(editor.last_method == "mark_for_review");
	CHECK(editor.last_params["session"].as_string() == "s-1");
	CHECK(editor.last_params["cwd"].as_string() == "/work/repo");
	CHECK(editor.last_params["files"].size() == 1);
	CHECK(r["result"]["content"][0]["type"].as_string() == "text");
	CHECK(r["result"]["content"][0]["text"].as_string() == "done: mark_for_review");
	CHECK(!r["result"]["isError"].as_bool());
	// the run tools: forwarded with their arguments; run_logs needs a target
	r = parse(server.handle(
		R"({"jsonrpc":"2.0","id":40,"method":"tools/call","params":{"name":"run_logs","arguments":{"target":"api","tail":50,"grep":"panic"}}})"));
	CHECK(editor.last_method == "run_logs");
	CHECK(editor.last_params["target"].as_string() == "api");
	CHECK(editor.last_params["tail"].as_int() == 50);
	CHECK(editor.last_params["grep"].as_string() == "panic");
	CHECK(r["result"]["content"][0]["text"].as_string() == "done: run_logs");
	for (const Json& t : tools.items()) {
		if (t["name"].as_string() == "run_logs") CHECK(t["inputSchema"]["required"][0].as_string() == "target");
		if (t["name"].as_string() == "run_targets") CHECK(t["annotations"]["readOnlyHint"].as_bool());
		if (t["name"].as_string() == "run_restart") CHECK(t["inputSchema"]["properties"]["rebuild"]["type"].as_string() == "boolean");
	}
	r = parse(server.handle(R"({"jsonrpc":"2.0","id":41,"method":"tools/call","params":{"name":"run_restart","arguments":{"target":"api","rebuild":true}}})"));
	CHECK(editor.last_method == "run_restart" && editor.last_params["rebuild"].as_bool());
	// save_clip: forwarded with its text and label; text is required
	for (const Json& t : tools.items()) {
		if (t["name"].as_string() == "save_clip") {
			CHECK(t["inputSchema"]["required"][0].as_string() == "text");
			CHECK(t["inputSchema"]["properties"]["label"]["type"].as_string() == "string");
		}
	}
	r = parse(server.handle(
		R"({"jsonrpc":"2.0","id":42,"method":"tools/call","params":{"name":"save_clip","arguments":{"text":"Cenario: login\nDado...","label":"login"}}})"));
	CHECK(editor.last_method == "save_clip");
	CHECK(editor.last_params["text"].as_string() == "Cenario: login\nDado...");
	CHECK(editor.last_params["label"].as_string() == "login");
	CHECK(editor.last_params["session"].as_string() == "s-1");
	// a tool error from the editor
	r = parse(server.handle(R"({"jsonrpc":"2.0","id":5,"method":"tools/call","params":{"name":"add_place","arguments":{"path":"/x"}}})"));
	CHECK(r["result"]["isError"].as_bool());
	// a structured result comes back as JSON text
	r = parse(server.handle(R"({"jsonrpc":"2.0","id":6,"method":"tools/call","params":{"name":"editor_state","arguments":{}}})"));
	const auto state = Json::parse(r["result"]["content"][0]["text"].as_string());
	CHECK(state && (*state)["open_files"][0].as_string() == "/a/b.cpp");
	// unknown tool: a tool error, not a protocol error
	r = parse(server.handle(R"({"jsonrpc":"2.0","id":7,"method":"tools/call","params":{"name":"rm_rf","arguments":{}}})"));
	CHECK(r["result"]["isError"].as_bool());
	// no editor: a tool error that says so
	editor.running = false;
	r = parse(server.handle(R"({"jsonrpc":"2.0","id":8,"method":"tools/call","params":{"name":"set_status","arguments":{"text":"t"}}})"));
	CHECK(r["result"]["isError"].as_bool());
	CHECK(r["result"]["content"][0]["text"].as_string().find("not running") != std::string::npos);

	// protocol errors
	r = parse(server.handle("not json"));
	CHECK(r["error"]["code"].as_int() == -32700);
	r = parse(server.handle(R"({"jsonrpc":"2.0","id":9,"method":"resources/list"})"));
	CHECK(r["error"]["code"].as_int() == -32601);
	r = parse(server.handle(R"({"jsonrpc":"2.0","id":10,"method":"tools/call","params":{}})"));
	CHECK(r["error"]["code"].as_int() == -32602);
}

std::string test_endpoint() {
#ifdef _WIN32
	return "\\\\.\\pipe\\odin_unit_test-" + std::to_string(GetCurrentProcessId());
#else
	return (std::filesystem::temp_directory_path() / ("ce_ut_" + std::to_string(::getpid()) + ".sock")).string();
#endif
}

void test_ipc() {
	ed::ipc::Server server;
	std::string error;
	std::vector<ed::ipc::Server::Reply> held; // a slow answer (like ask_user)
	std::mutex held_mutex;
	const std::string endpoint = test_endpoint();
	const bool started = server.start(endpoint, [&](const Json& request, ed::ipc::Server::Reply reply) {
		const std::string method = request["method"].as_string();
		if (method == "echo") reply(Json::object({ { "result", request["params"] } }));
		else if (method == "fail") reply(Json::object({ { "error", "it failed" } }));
		else if (method == "later") {
			std::lock_guard lock(held_mutex);
			held.push_back(std::move(reply));
		} else reply(Json::object({ { "error", "unknown" } }));
	}, error);
	CHECK(started);
	if (!started) {
		std::fprintf(stderr, "ipc server: %s\n", error.c_str());
		return;
	}

	ed::ipc::Client client(endpoint);
	// a big payload with newlines in strings: framing is one JSON per line
	std::string big(200000, 'x');
	big[1000] = '\n';
	auto r = client.call("echo", Json::object({ { "text", big }, { "n", 42 } }), error);
	if (!r) std::fprintf(stderr, "ipc echo: %s\n", error.c_str());
	CHECK(r && (*r)["text"].as_string() == big);
	CHECK(r && (*r)["n"].as_int() == 42);
	r = client.call("fail", Json::object(), error);
	CHECK(!r && error == "it failed");
	// many calls on one connection
	int ok = 0;
	for (int i = 0; i < 50; ++i) {
		r = client.call("echo", Json::object({ { "i", i } }), error);
		if (r && (*r)["i"].as_int() == i) ++ok;
		else if (!r && i < 3) std::fprintf(stderr, "ipc echo %d: %s\n", i, error.c_str());
	}
	CHECK(ok == 50);

	// a held answer from another thread, while a second client keeps working
	std::atomic<bool> got{ false };
	std::thread waiter([&] {
		ed::ipc::Client slow(endpoint);
		std::string e;
		const auto answer = slow.call("later", Json::object(), e);
		got = answer && (*answer)["answer"].as_string() == "yes";
	});
	for (int i = 0; i < 200; ++i) {
		{
			std::lock_guard lock(held_mutex);
			if (!held.empty()) break;
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(10));
	}
	r = client.call("echo", Json::object({ { "meanwhile", true } }), error);
	CHECK(r && (*r)["meanwhile"].as_bool());
	{
		std::lock_guard lock(held_mutex);
		CHECK(held.size() == 1);
		if (!held.empty()) held.front()(Json::object({ { "result", Json::object({ { "answer", "yes" } }) } }));
	}
	waiter.join();
	CHECK(got);

	// a line that is not JSON gets an error line, the connection stays up
	{
		auto c = ed::ipc::Connection::connect(endpoint, error);
		CHECK(c != nullptr);
		if (c) {
			CHECK(c->write_line("garbage"));
			std::string line;
			CHECK(c->read_line(line));
			const auto v = Json::parse(line);
			CHECK(v && (*v)["error"].is_string());
			CHECK(c->write_line(R"({"id":5,"method":"echo","params":{"k":1}})"));
			CHECK(c->read_line(line));
			const auto w = Json::parse(line);
			CHECK(w && (*w)["id"].as_int() == 5 && (*w)["result"]["k"].as_int() == 1);
		}
	}

	server.stop();
	// stopped: a call fails cleanly
	ed::ipc::Client late(endpoint);
	r = late.call("echo", Json::object(), error);
	CHECK(!r && !error.empty());
	// nobody there at all
	ed::ipc::Client none(endpoint + "-missing");
	r = none.call("echo", Json::object(), error);
	CHECK(!r && error.find("not running") != std::string::npos);
}

// the plugin's MCP declaration and SessionStart context
void test_plugin_files() {
	const auto mcp = Json::parse(ed::panels::mcp_json("C:\\Program Files\\Odin\\odin-editor.exe"));
	CHECK(mcp.has_value());
	if (mcp) {
		const Json& server = (*mcp)["mcpServers"]["odin"];
		CHECK(server["args"].size() == 1 && server["args"][0].as_string() == "--mcp");
#ifdef _WIN32
		CHECK(server["command"].as_string() == "C:/Program Files/Odin/odin-editor.exe"); // forward slashes
#endif
		CHECK(!server["command"].as_string().empty());
	}
	const std::string context = ed::panels::session_context();
	CHECK(std::count(context.begin(), context.end(), '\n') + 1 <= 12);
	for (const char* tool : { "mark_for_review", "set_status", "open_file", "ask_user" }) CHECK(context.find(tool) != std::string::npos);
	const std::string script = ed::panels::session_start_script();
	CHECK(script.find("ODIN_IPC") != std::string::npos);
	CHECK(script.find("CUSTOM_EDITOR_IPC") != std::string::npos); // an editor of before the rename
	CHECK(script.find("@CONTEXT@") == std::string::npos && script.find("@CURRENT@") == std::string::npos);
	CHECK(context.find("Odin") != std::string::npos && context.find("\"odin\"") != std::string::npos);
	// the hook appends where ODIN_EVENTS (or the old CUSTOM_EDITOR_EVENTS) says
	const std::string hook = ed::panels::hook_script();
	CHECK(hook.find("ODIN_EVENTS") != std::string::npos && hook.find("CUSTOM_EDITOR_EVENTS") != std::string::npos);
	// the plugin's names, and the one of before the rename it replaces
	CHECK(std::string(ed::panels::kPlugin) == "odin" && std::string(ed::panels::kMarketplace) == "odin");
	const std::string listed = "Configured marketplaces:\n\n  \xE2\x9D\xAF custom-editor\n    Source: Directory (/Users/me/.config/custom_editor/claude-plugin)\n"
							   "  \xE2\x9D\xAF claude-plugins-official\n    Source: GitHub (anthropics/claude-plugins-official)\n";
	CHECK(ed::panels::cli_lists(listed, ed::panels::kLegacyMarketplace));
	CHECK(!ed::panels::cli_lists(listed, ed::panels::kMarketplace));
	CHECK(!ed::panels::cli_lists(listed, "claude-plugins"));
	CHECK(ed::panels::cli_lists("* odin (/home/me/.config/odin/claude-plugin)\n", "odin"));
	CHECK(!ed::panels::cli_lists("  odin-tools\n    Source: Directory (/x/odin/y)\n", "odin"));
	CHECK(script.find("current.json") != std::string::npos);
	// an old install (or one from another folder) is updated
	ed::panels::IntegrationState state;
	state.installed = true;
	state.version = "1.0.0";
	CHECK(ed::panels::integration_outdated(state));
	state.installed = false;
	CHECK(!ed::panels::integration_outdated(state));
}

} // namespace

int main() {
	test_mcp_protocol();
	test_plugin_files();
	test_ipc();
	std::printf("%d checks, %d failures\n", g_checks, g_failures);
	return g_failures == 0 ? 0 : 1;
}
