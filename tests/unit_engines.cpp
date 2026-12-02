// The AI engines as data and the engine choice (src/engine/engine_catalog, engine_picker): the
// built-in profiles and editor.toml's changes, the command a session runs (the npx fallback),
// the permission-mode map, what is found on the machine; the handoff a session drafts for one
// on another engine (src/claude/handoff); and a Codex-shaped ACP adapter (tests/fakes/
// fake_codex_acp.py, run with python when there is one) driven through the ACP client: its modes,
// models, a command, an approved edit with its diff, the cost of the turn.
#include "claude/agent_protocol.hpp"
#include "claude/handoff.hpp"
#include "core/files.hpp"
#include "core/process.hpp"
#include "engine/acp_protocol.hpp"
#include "engine/engine_catalog.hpp"
#include "engine/engine_picker.hpp"

#include <chrono>
#include <cstdio>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>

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

namespace fs = std::filesystem;
using namespace ed;
using namespace ed::engine;

void write(const fs::path& file, const std::string& text) {
	std::error_code error;
	fs::create_directories(file.parent_path(), error);
	std::ofstream(file, std::ios::binary) << text;
}

std::string read(const fs::path& file) {
	std::ifstream in(file, std::ios::binary);
	return std::string(std::istreambuf_iterator<char>(in), {});
}

void test_profiles() {
	const auto builtin = builtin_profiles();
	std::vector<std::string> ids;
	for (const auto& p : builtin) ids.push_back(p.id);
	CHECK((ids == std::vector<std::string>{ "claude", "codex", "gemini", "opencode", "kiro" }));
	const EngineProfile* codex = find_profile(builtin, "codex");
	CHECK(codex && codex->command == "codex-acp" && codex->fallback.size() == 3 && codex->fallback[0] == "npx" && codex->version_program == "codex");
	const EngineProfile* gemini = find_profile(builtin, "gemini");
	CHECK(gemini && gemini->args == std::vector<std::string>{ "--acp" });
	CHECK(find_profile(builtin, "opencode") && find_profile(builtin, "opencode")->args == std::vector<std::string>{ "acp" });
	CHECK(find_profile(builtin, "kiro") && find_profile(builtin, "kiro")->kiro);
	CHECK(find_profile(builtin, "claude")->kind == EngineKind::Claude && short_name(*find_profile(builtin, "claude")) == "Claude");
	CHECK(short_name(*gemini) == "Gemini" && short_name(*codex) == "Codex");

	std::vector<EngineOverride> o(5);
	o[0].id = "codex"; // the user's own adapter build: no npx behind it
	o[0].command = "/opt/codex-acp";
	o[0].model = "fake-model-b";
	o[0].env = { "CODEX_HOME=/tmp/codex-home" };
	o[0].has_env = true;
	o[1].id = "qwen"; // a new agent
	o[1].name = "Qwen Code";
	o[1].command = "qwen";
	o[1].args = { "--acp" };
	o[1].has_args = true;
	o[2].id = "nothing"; // no command and no built-in: left out
	o[2].name = "Nothing";
	o[3].id = "claude"; // only the name and the model change
	o[3].command = "not-claude";
	o[3].model = "sonnet";
	o[4].id = "gemini";
	o[4].has_args = true;
	o[4].args = { "--experimental-acp" };
	const auto r = resolve_profiles(o);
	CHECK(r.size() == 6 && r.back().id == "qwen" && r.back().name == "Qwen Code" && r.back().args == std::vector<std::string>{ "--acp" } && !r.back().builtin);
	CHECK(!find_profile(r, "nothing"));
	const EngineProfile* c2 = find_profile(r, "codex");
	CHECK(c2 && c2->command == "/opt/codex-acp" && c2->fallback.empty() && c2->model == "fake-model-b" && c2->configured && c2->env.size() == 1);
	CHECK(find_profile(r, "claude")->command == "claude" && find_profile(r, "claude")->model == "sonnet");
	CHECK(find_profile(r, "gemini")->args == std::vector<std::string>{ "--experimental-acp" } && find_profile(r, "gemini")->command == "gemini");

	// the command a session runs
	auto which_of = [](std::set<std::string> on_path) {
		return [on_path](const std::string& p) { return on_path.count(p) ? "/bin/" + p : std::string(); };
	};
	CHECK((launch_argv(*codex, which_of({ "codex-acp", "npx" })) == std::vector<std::string>{ "codex-acp" }));
	CHECK((launch_argv(*codex, which_of({ "npx" })) == std::vector<std::string>{ "npx", "-y", "@agentclientprotocol/codex-acp" }));
	CHECK(launch_argv(*codex, which_of({})).empty());
	CHECK((launch_argv(*gemini, which_of({ "gemini" })) == std::vector<std::string>{ "gemini", "--acp" }));

	// the editor's permission modes as the agent's
	const std::vector<std::string> offered = { "read-only", "auto", "full-access" };
	CHECK(agent_mode(*codex, "manual", offered) == "read-only");
	CHECK(agent_mode(*codex, "acceptEdits", offered) == "auto");
	CHECK(agent_mode(*codex, "bypassPermissions", offered) == "full-access");
	CHECK(agent_mode(*codex, "bypassPermissions", { "read-only", "agent", "agent-full-access" }) == "agent-full-access");
	CHECK(agent_mode(*codex, "dontAsk", offered).empty());
	CHECK(agent_mode(*codex, "auto", { "something-else" }).empty());
	CHECK(editor_mode(*codex, "full-access") == "bypassPermissions" && editor_mode(*codex, "read-only") == "manual" && editor_mode(*codex, "x").empty());
	CHECK(agent_mode(*gemini, "acceptEdits", { "default", "autoEdit", "yolo" }) == "autoEdit");
	CHECK(editor_mode(*gemini, "yolo") == "bypassPermissions");
}

void test_detect(const fs::path& dir) {
	CHECK(parse_version("codex-cli 0.58.0\n") == "0.58.0");
	CHECK(parse_version("0.58.0") == "0.58.0");
	CHECK(parse_version("opencode v1.2.3 (abc)") == "1.2.3");
	CHECK(parse_version("2.0.31 (Claude Code)") == "2.0.31");
	CHECK(parse_version("no version here") == "no version here");

	const auto builtin = builtin_profiles();
	const EngineProfile& codex = *find_profile(builtin, "codex");
	const EngineProfile& kiro = *find_profile(builtin, "kiro");
	const fs::path home = dir / "home";
	std::set<std::string> path = { "npx", "codex" };
	std::set<std::string> vars;
	std::vector<std::vector<std::string>> asked;
	DetectEnv env;
	env.which = [&](const std::string& p) { return path.count(p) ? "/usr/bin/" + p : std::string(); };
	env.version_text = [&](const std::vector<std::string>& argv) {
		asked.push_back(argv);
		return std::string("codex-cli 0.99.1\n");
	};
	env.has_env = [&](const std::string& v) { return vars.count(v) > 0; };
	env.home = home;
	// through npx, the codex CLI's version, no credentials yet
	Detection d = detect(codex, env);
	CHECK(d.state == Detection::State::NeedsLogin && d.via_fallback && d.version == "0.99.1");
	CHECK(asked.size() == 1 && asked[0][0] == "/usr/bin/codex"); // never npx --version
	CHECK(status_line(codex, d).ends_with(" \xC2\xB7 needs login") && status_line(codex, d).find("npx") != std::string::npos);
	// a key in the environment is a login
	vars.insert("OPENAI_API_KEY");
	CHECK(detect(codex, env).state == Detection::State::Ready);
	vars.clear();
	// so is the CLI's auth file
	write(home / ".codex" / "auth.json", "{}");
	path.insert("codex-acp");
	d = detect(codex, env);
	CHECK(d.state == Detection::State::Ready && !d.via_fallback && d.path == "/usr/bin/codex-acp");
	CHECK(status_line(codex, d) == "\xE2\x9C\x93 /usr/bin/codex-acp \xC2\xB7 0.99.1");
	// nothing on the PATH: how to install it
	path.clear();
	d = detect(codex, env);
	CHECK(d.state == Detection::State::Missing && status_line(codex, d) == "Not installed (codex-acp is not on the PATH)");
	// an engine whose login is not checked is ready once installed
	path = { "kiro-cli" };
	CHECK(detect(kiro, env).state == Detection::State::Ready);
	CHECK(status_line(kiro, Detection{}) == "Checking\xE2\x80\xA6");
}

void test_picker() {
	const auto profiles = builtin_profiles();
	std::map<std::string, Detection> found;
	found["claude"].state = Detection::State::Ready;
	found["claude"].path = "/bin/claude";
	found["codex"].state = Detection::State::NeedsLogin;
	found["codex"].path = "/bin/codex-acp";
	found["gemini"].state = Detection::State::Missing;
	EnginePicker p = EnginePicker::make(profiles, found, "claude");
	CHECK(p.items().size() == 5 && p.selected_id() == "claude" && p.current()->is_default);
	CHECK(p.items()[0].ready && p.items()[0].hint.empty() && p.label(0) == "Claude Code");
	CHECK(p.items()[1].ready && p.items()[1].hint == profiles[1].login && p.label(1) == "Codex  \xE2\x9A\xA0");
	CHECK(p.items()[2].missing && p.items()[2].hint == profiles[2].install && p.label(2) == "Gemini CLI  \xE2\x80\x94");
	CHECK(!p.items()[3].ready && !p.items()[3].missing); // not looked at yet: "Checking…"
	CHECK(p.items()[3].status == "Checking\xE2\x80\xA6");
	// a preferred engine, an unknown one (the default then), another default
	CHECK(EnginePicker::make(profiles, found, "claude", "gemini").selected_id() == "gemini");
	CHECK(EnginePicker::make(profiles, found, "codex", "gone").selected_id() == "codex");
	CHECK(EnginePicker::make(profiles, found, "gone").selected_id() == "claude");
	p.step(-1);
	CHECK(p.selected_id() == "kiro");
	p.step(+1);
	p.step(+1);
	CHECK(p.selected_id() == "codex");
	CHECK(p.select("opencode") && p.selected_id() == "opencode" && !p.select("nope") && p.selected_id() == "opencode");
	p.select_index(99);
	CHECK(p.selected_id() == "opencode");
	CHECK(EnginePicker::make({}, found, "claude").current() == nullptr);
}

claude::Block block(claude::Block::Kind kind, std::string text, std::string tool = {}, std::string arg = {}) {
	claude::Block b;
	b.kind = kind;
	b.text = std::move(text);
	b.tool_name = std::move(tool);
	b.tool_arg = std::move(arg);
	return b;
}

void test_handoff() {
	using K = claude::Block::Kind;
	std::vector<claude::Block> blocks = {
		block(K::User, "Add a health check endpoint to the service"),
		block(K::Thinking, "secret reasoning"),
		block(K::Text, "Looking at the router first."),
		block(K::Tool, "", "Edit", "src/router.go"),
		block(K::Text, "Added /healthz in router.go."),
		block(K::User, "Now write a test for it"),
		block(K::Tool, "", "Write", "src/router_test.go"),
		block(K::Tool, "", "Edit", "src/router.go"),
		block(K::Text, "The test is written; it fails on the status code."),
	};
	claude::Block report = block(K::Text, "A teammate's report");
	report.agent = "reviewer";
	blocks.push_back(report);
	claude::HandoffInfo info;
	info.from_engine = "Claude Code";
	info.to_engine = "Codex";
	info.title = "Health check";
	info.cwd = "/work/service";
	const std::string s = claude::handoff_summary(blocks, info);
	CHECK(s.starts_with("I'm continuing a session I started in Claude Code in /work/service (\"Health check\")"));
	CHECK(s.find("What I asked first:\n> Add a health check endpoint to the service") != std::string::npos);
	CHECK(s.find("- Me: Now write a test for it") != std::string::npos);
	CHECK(s.find("- Claude Code: The test is written; it fails on the status code.") != std::string::npos);
	CHECK(s.find("- Claude Code: Added /healthz in router.go.") != std::string::npos);
	CHECK(s.find("Files changed so far: src/router.go, src/router_test.go") != std::string::npos); // the latest first, once
	CHECK(s.find("secret reasoning") == std::string::npos && s.find("teammate's report") == std::string::npos);
	CHECK(s.find("go on from where Claude Code stopped") != std::string::npos);
	// the files the caller knows win over the edits seen
	info.files = { "a.txt" };
	CHECK(claude::handoff_summary(blocks, info).find("Files changed so far: a.txt\n") != std::string::npos);
	// long conversations fit, cut on a character boundary
	std::vector<claude::Block> big;
	for (int i = 0; i < 40; ++i) {
		big.push_back(block(K::User, std::string(900, 'q') + " \xC3\xA9t\xC3\xA9"));
		big.push_back(block(K::Text, std::string(2000, 'a') + " \xE2\x9C\x93"));
	}
	const std::string cut = claude::handoff_summary(big, info, 1500);
	CHECK(cut.size() <= 1500 && cut.find("What I asked first:") != std::string::npos);
	bool valid = true; // no lone continuation byte at the end
	if (!cut.empty()) {
		size_t i = cut.size();
		while (i > 0 && (static_cast<unsigned char>(cut[i - 1]) & 0xC0) == 0x80) --i;
		const unsigned char lead = static_cast<unsigned char>(cut[i - 1]);
		const size_t len = lead < 0x80 ? 1 : lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : 2;
		valid = cut.size() - (i - 1) == len;
	}
	CHECK(valid);
	CHECK(claude::handoff_summary({}, claude::HandoffInfo{}).starts_with("I'm continuing a session I started in another engine."));
}

// a line-splitting pipe between the fake's reader threads and the test
struct Pipe {
	std::mutex mutex;
	std::string partial;
	std::vector<std::string> lines;
	bool exited = false;
};

void test_fake_codex(const fs::path& dir) {
	std::string python = Process::which("python3");
	if (python.empty()) python = Process::which("python");
	// a stub that only opens a store (Windows) is no python
	if (!python.empty() && Process::run({ python, "-c", "print(42)" }, fs::temp_directory_path()).out.find("42") == std::string::npos) python.clear();
	if (python.empty()) {
		std::printf("(no python: the fake Codex adapter is not run)\n");
		return;
	}
	const fs::path work = dir / "work";
	write(work / "notes.txt", "first line\n");
	const fs::path log = dir / "codex.log";
	auto pipe = std::make_shared<Pipe>();
	auto proc = Process::spawn(
		{ python, (fs::path(FAKES_DIR) / "fake_codex_acp.py").string() }, work,
		[pipe](std::string_view chunk) {
			std::lock_guard lock(pipe->mutex);
			for (char c : chunk) {
				if (c == '\n') {
					pipe->lines.push_back(std::move(pipe->partial));
					pipe->partial.clear();
				} else if (c != '\r') pipe->partial += c;
			}
		},
		[pipe](int) {
			std::lock_guard lock(pipe->mutex);
			pipe->exited = true;
		},
		{ "FAKE_ACP_LOG=" + log.string() }, [](std::string_view) {});
	CHECK(proc != nullptr);
	if (!proc) return;
	engine::acp::Client client;
	client.read_file = [](const std::string& p) -> std::optional<std::string> {
		std::string text;
		if (!files::read(fs::path(p), text)) return std::nullopt;
		return text;
	};
	claude::Conversation chat;
	std::vector<std::string> transcript;
	std::vector<engine::Event> events;
	auto apply = [&](engine::acp::Out& out) {
		for (const std::string& s : out.send) proc->write(s);
		for (const engine::Event& e : out.events) {
			events.push_back(e);
			chat.apply(e);
		}
		for (const std::string& l : out.transcript) transcript.push_back(l);
	};
	engine::acp::Options options;
	options.cwd = files::generic(work);
	options.mode = "auto|agent"; // acceptEdits, as the profile maps it
	options.model = "fake-model-b";
	options.mcp_servers = Json::array({ Json::object({ { "name", "custom-editor" }, { "command", "/bin/editor" }, { "args", Json::array({ "--mcp" }) }, { "env", Json::array() } }) });
	engine::acp::Out out;
	client.begin(options, out);
	apply(out);
	engine::acp::Out p;
	client.prompt("Add a second line to notes.txt", {}, p);
	apply(p);
	chat.add_user("Add a second line to notes.txt");
	bool answered = false, done = false;
	const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(20);
	while (!done && std::chrono::steady_clock::now() < until) {
		std::vector<std::string> lines;
		{
			std::lock_guard lock(pipe->mutex);
			lines.swap(pipe->lines);
			if (pipe->exited && lines.empty()) break;
		}
		for (const std::string& line : lines) {
			engine::acp::Out o;
			client.receive(line, o);
			apply(o);
		}
		for (const engine::Event& e : events) {
			if (!answered && e.kind == engine::Event::Kind::ApprovalRequest) {
				answered = true;
				engine::acp::Out a;
				client.answer_permission(e.json["request_id"].as_string(), true, false, a);
				apply(a);
			}
		}
		for (const std::string& l : transcript) done = done || l.find("\"type\":\"result\"") != std::string::npos;
		if (lines.empty()) std::this_thread::sleep_for(std::chrono::milliseconds(10));
	}
	proc->terminate();
	proc.reset();
	CHECK(done && answered);
	CHECK(client.session_id() == "fake-codex-1" && client.agent_name() == "Fake Codex");
	CHECK(read(work / "notes.txt") == "first line\nsecond line\n");
	// the Ready event: the adapter's models; its mode is the one asked for
	bool ready = false;
	for (const auto& e : events) {
		if (e.kind == engine::Event::Kind::Ready) ready = e.models.size() == 2 && e.models[1].value == "fake-model-b" && e.permission_mode == "auto";
	}
	CHECK(ready);
	// what the client asked: the editor's MCP server in session/new, the model picked (no mode change: auto already)
	const std::string sent = read(log);
	CHECK(sent.find("\"mcpServers\": [{\"name\": \"custom-editor\"") != std::string::npos);
	CHECK(sent.find("session/set_config_option") != std::string::npos && sent.find("fake-model-b") != std::string::npos);
	CHECK(sent.find("session/set_mode") == std::string::npos);
	CHECK(sent.find("\"optionId\": \"approved\"") != std::string::npos);
	// the chat: reasoning, the command as Bash, the edit as Edit, the plan, the answer
	int thinking = 0, bash = 0, edit = 0, todo = 0;
	std::string answer;
	for (const claude::Block& b : chat.blocks()) {
		if (b.kind == claude::Block::Kind::Thinking) ++thinking;
		if (b.kind == claude::Block::Kind::Tool && b.tool_name == "Bash") ++bash;
		if (b.kind == claude::Block::Kind::Tool && b.tool_name == "Edit") ++edit;
		if (b.kind == claude::Block::Kind::Tool && b.tool_name == "TodoWrite") ++todo;
		if (b.kind == claude::Block::Kind::Text) answer = b.text;
	}
	CHECK(thinking == 1 && bash == 1 && edit == 1 && todo >= 1);
	CHECK(answer == "Added a second line to `notes.txt`.");
	// the transcript: the edit's diff for AI CHANGES, the turn's cost (usage_update) and tokens
	bool patch = false, cost = false;
	for (const std::string& l : transcript) {
		const auto j = Json::parse(l);
		if (!j) continue;
		if ((*j)["toolUseResult"]["structuredPatch"].is_array()) patch = true;
		if ((*j)["type"].as_string() == "result")
			cost = (*j)["total_cost_usd"].as_number() > 0.0124 && (*j)["usage"]["output_tokens"].as_number() == 120.0;
	}
	CHECK(patch && cost);
	// a mode change later: the editor's bypass mode as the adapter's full access
	engine::acp::Out m;
	client.set_mode(agent_mode(*find_profile(builtin_profiles(), "codex"), "bypassPermissions", client.modes()), m);
	CHECK(m.send.size() == 1 && m.send[0].find("\"modeId\":\"full-access\"") != std::string::npos);
}

} // namespace

int main() {
	const fs::path dir = fs::temp_directory_path() / "custom_editor_engine_tests";
	std::error_code error;
	fs::remove_all(dir, error);
	fs::create_directories(dir, error);
	test_profiles();
	test_detect(dir);
	test_picker();
	test_handoff();
	test_fake_codex(dir);
	fs::remove_all(dir, error);
	std::printf("%d checks, %d failures\n", g_checks, g_failures);
	return g_failures == 0 ? 0 : 1;
}
