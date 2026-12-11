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
#include "engine/slash_commands.hpp"
#include "team/persona.hpp"

#include <chrono>
#include <cstdio>
#include <format>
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
	CHECK((ids == std::vector<std::string>{ "claude", "codex", "agy", "opencode", "kiro", "gemini" }));
	// Antigravity (Google's agent, `agy acp`): its probe's conversation deleted; the Gemini CLI kept as legacy
	const EngineProfile* agy = find_profile(builtin, "agy");
	CHECK(agy && agy->name == "Antigravity" && agy->command == "agy" && agy->args == std::vector<std::string>{ "acp" } && agy->legacy.empty());
	CHECK(agy && agy->forget_session.size() == 5 && agy->forget_session.back() == "{session}" && agent_mode(*agy, "acceptEdits", { "default", "accept-edits", "auto", "plan" }) == "accept-edits");
	CHECK(!find_profile(builtin, "gemini")->legacy.empty() && find_profile(builtin, "gemini")->forget_session.empty());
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
	CHECK(r.size() == 7 && r.back().id == "qwen" && r.back().name == "Qwen Code" && r.back().args == std::vector<std::string>{ "--acp" } && !r.back().builtin);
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
	CHECK(p.items().size() == 6 && p.selected_id() == "claude" && p.current()->is_default);
	CHECK(p.items()[0].ready && p.items()[0].hint.empty() && p.label(0) == "Claude Code");
	CHECK(p.items()[1].ready && p.items()[1].hint == profiles[1].login && p.label(1) == "Codex  \xE2\x9A\xA0");
	CHECK(p.items()[5].missing && p.items()[5].hint == profiles[5].install && p.label(5) == "Gemini CLI (legacy)  \xE2\x80\x94");
	CHECK(!p.items()[2].ready && !p.items()[2].missing); // not looked at yet: "Checking…"
	CHECK(p.items()[2].status == "Checking\xE2\x80\xA6");
	// a preferred engine, an unknown one (the default then), another default
	CHECK(EnginePicker::make(profiles, found, "claude", "gemini").selected_id() == "gemini");
	CHECK(EnginePicker::make(profiles, found, "codex", "gone").selected_id() == "codex");
	CHECK(EnginePicker::make(profiles, found, "gone").selected_id() == "claude");
	p.step(-1);
	CHECK(p.selected_id() == "gemini");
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
	options.mcp_servers = Json::array({ Json::object({ { "name", "odin" }, { "command", "/bin/editor" }, { "args", Json::array({ "--mcp" }) }, { "env", Json::array() } }) });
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
	CHECK(sent.find("\"mcpServers\": [{\"name\": \"odin\"") != std::string::npos);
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

// Slash commands: parsing, the Claude Code map (what headless refuses goes to the editor's UI),
// merging with the engine's list, routing, the composer's filter
void test_slash() {
	using namespace engine::slash;
	auto inv = parse("/mcp reconnect plugin:sentry:sentry");
	CHECK(inv.ok && inv.name == "mcp" && inv.args == "reconnect plugin:sentry:sentry");
	CHECK(parse("  /compact  keep the API notes ").args == "keep the API notes");
	CHECK(parse("/compact").ok && parse("/compact").args.empty());
	CHECK(!parse("/usr/bin is broken").ok);
	CHECK(!parse("/").ok);
	CHECK(!parse("/ hello").ok);
	CHECK(!parse("hello /mcp").ok);
	CHECK(parse("/sentry:seer ISSUE-1").name == "sentry:seer");

	// the handshake's commands as Claude Code 2.1.337 gives them
	const auto j = Json::parse(R"([{"name":"compact","description":"Free up context","argumentHint":"<optional>","builtin":true},
		{"name":"mcp","description":"Manage MCP servers","argumentHint":"[reconnect|enable|disable [<server>|all]]","builtin":true},
		{"name":"agents","description":"(removed) Ask Claude to create subagents","argumentHint":"","builtin":true},
		{"name":"usage","description":"Show session cost","argumentHint":"","builtin":true,"aliases":["cost","stats"]},
		{"name":"config","description":"Set a setting by key","argumentHint":"key=value","builtin":true},
		{"name":"review-pr","description":"Review a PR","argumentHint":"<pr>"},
		{"name":"sentry:seer","description":"Seer","argumentHint":"","plugin":"sentry"},
		{"name":"__remote-workflow","description":"internal","argumentHint":"","builtin":true}])");
	CHECK(j.has_value());
	const auto engine_list = from_claude(*j);
	CHECK(engine_list.size() == 8 && engine_list[3].aliases.size() == 2 && engine_list[5].source == "custom" && engine_list[6].source == "plugin");
	const auto list = merge(engine_list, claude_builtin());
	auto find = [&](const std::string& n) -> const Command* {
		for (const auto& c : list)
			if (c.name == n) return &c;
		return nullptr;
	};
	CHECK(!find("__remote-workflow"));
	CHECK(find("compact") && find("compact")->kind == Command::Kind::Passthrough);
	CHECK(find("mcp") && find("mcp")->kind == Command::Kind::UiAction && find("mcp")->ui == "connectors");
	CHECK(find("agents") && find("agents")->ui == "team" && !find("agents")->description.starts_with("(removed)"));
	CHECK(find("login") && find("login")->ui == "login");          // not listed headless: the editor's
	CHECK(find("permissions") && find("permissions")->ui == "permissions");
	CHECK(find("resume") && find("plugin") && find("status") && find("clear") && find("model"));
	CHECK(find("review-pr") && find("review-pr")->kind == Command::Kind::Passthrough);

	auto action = [&](const char* text) { return route(text, list); };
	using A = Route::Action;
	CHECK(action("/compact focus on the parser").action == A::Send);
	CHECK(action("/review-pr 42").action == A::Send);
	CHECK(action("/nonexistent thing").action == A::Send); // the CLI decides
	CHECK(action("hello").action == A::Send);
	CHECK(action("/mcp").action == A::Ui && action("/mcp").ui == "connectors");
	CHECK(action("/mcp reconnect sentry").args == "reconnect sentry");
	CHECK(action("/login").ui == "login");
	CHECK(action("/permissions").ui == "permissions" && action("/allowed-tools").ui == "permissions");
	CHECK(action("/agents").ui == "team");
	CHECK(action("/plugin").ui == "plugins" && action("/plugins").ui == "plugins");
	CHECK(action("/config").ui == "settings" && action("/config theme=dark").args == "theme=dark");
	CHECK(action("/model").ui == "model" && action("/model sonnet").args == "sonnet");
	CHECK(action("/resume").ui == "resume");
	CHECK(action("/status").ui == "status" && action("/cost").ui == "status" && action("/context").ui == "status" && action("/usage").ui == "status");
	CHECK(action("/clear").ui == "clear");
	// a command of the terminal's own (terminal_slash_commands): in a terminal
	const auto names = from_names(*Json::parse(R"(["doctor","compact"])"), *Json::parse(R"(["doctor"])"));
	CHECK(names.size() == 2 && names[0].kind == Command::Kind::Unsupported && route("/doctor", names).action == A::Terminal);

	// the composer's list: names starting with what was typed first
	auto hits = filter(list, "co");
	CHECK(hits.size() >= 3 && hits[0]->name == "compact" && hits[1]->name == "config");
	CHECK(filter(list, "cost").size() >= 1 && filter(list, "cost")[0]->name == "usage"); // its alias
	CHECK(!filter(list, "").empty() && filter(list, "").front()->kind == Command::Kind::UiAction);
	CHECK(filter(list, "zzzz").empty());
	CHECK(filter(list, "", 3).size() == 3);
	const std::string row = row_text(*find("compact"), 60);
	CHECK(row.starts_with("/compact <optional>") && row.find("Free up context") != std::string::npos);

	// an ACP agent's commands, with the editor's common ones
	const auto acp = from_acp(*Json::parse(R"([{"name":"/review","description":"Review","input":{"hint":"<files>"}},{"name":"init","description":"Init"}])"));
	CHECK(acp.size() == 2 && acp[0].name == "review" && acp[0].args_hint == "<files>");
	const auto acp_list = merge(acp, editor_common(false));
	CHECK(route("/review x", acp_list).action == A::Send && route("/clear", acp_list).ui == "clear" && route("/mcp", acp_list).action == A::Send);
	CHECK(route("/login", acp_list).action == A::Send); // no sign-in of its own: the agent decides
	CHECK(route("/login", merge(acp, editor_common(true))).ui == "login");

	CHECK((login_argv("codex login  (or OPENAI_API_KEY / CODEX_API_KEY)") == std::vector<std::string>{ "codex", "login" }));
	CHECK((login_argv("claude  (then /login)") == std::vector<std::string>{ "claude" }));
	CHECK(login_argv("").empty());
}

// MCP servers: mcp_status's answer, the init line, the labels
void test_mcp_status() {
	using namespace engine::slash;
	const auto status = Json::parse(R"({"mcpServers":[
		{"name":"plugin:sentry:sentry","status":"needs-auth","config":{"type":"http","url":"https://mcp.sentry.dev/mcp"},"scope":"dynamic"},
		{"name":"github","status":"connected","transport":"http","serverInfo":{"name":"gh","version":"2.1"},"tools":[{"name":"create_issue"},{"name":"search_code"}]},
		{"name":"pg","status":"failed","error":"ECONNREFUSED","error_code":"NETWORK_UNREACHABLE","transport":"stdio"},
		{"name":"big","status":"connected","toolCount":120},
		{"name":"","status":"connected"}]})");
	CHECK(status.has_value());
	const auto rows = mcp_from_status(*status);
	CHECK(rows.size() == 4);
	CHECK(rows[0].status == "needs-auth" && rows[0].transport == "http" && needs_auth(rows[0].status));
	CHECK(rows[1].tools.size() == 2 && rows[1].version == "2.1" && rows[1].tool_count == -1);
	CHECK(rows[2].error == "ECONNREFUSED" && rows[2].error_code == "NETWORK_UNREACHABLE");
	CHECK(rows[3].tool_count == 120 && rows[3].tools.empty());
	const auto init = Json::parse(R"({"type":"system","subtype":"init","mcp_servers":[{"name":"plugin:sentry:sentry","status":"needs-auth"},
		{"name":"github","status":"connected"}],"tools":["Bash","mcp__github__create_issue","mcp__github__search_code","mcp__plugin_sentry_sentry__x"]})");
	const auto from_init = mcp_from_init(*init);
	CHECK(from_init.size() == 2 && from_init[1].tools.size() == 2 && from_init[1].tools[0] == "create_issue" && from_init[0].tools.size() == 1);
	CHECK(tool_prefix("plugin:sentry:sentry") == "plugin_sentry_sentry");
	CHECK(display_name("plugin:sentry:sentry") == "sentry" && display_name("github") == "github");
	CHECK(status_label("needs-auth") == "needs sign-in" && status_label("pending") == "connecting" && status_label("") == "not reported" &&
		  status_label("connected") == "connected");
	const McpArgs a = mcp_args(" Reconnect  plugin:sentry:sentry ");
	CHECK(a.verb == "reconnect" && a.server == "plugin:sentry:sentry");
	CHECK(mcp_args("").verb.empty());
}

// The fake `claude` (tests/fakes/fake_claude_mcp.py) answers the control requests in the CLI's shapes
void test_fake_claude_mcp(const fs::path& dir) {
	std::string python = Process::which("python3");
	if (python.empty()) python = Process::which("python");
	if (!python.empty() && Process::run({ python, "-c", "print(42)" }, fs::temp_directory_path()).out.find("42") == std::string::npos) python.clear();
	if (python.empty()) {
		std::printf("(no python: the fake claude is not run)\n");
		return;
	}
	auto pipe = std::make_shared<Pipe>();
	const fs::path home = dir / "home-mcp";
	std::error_code ec;
	fs::create_directories(home, ec);
	auto proc = Process::spawn({ python, (fs::path(FAKES_DIR) / "fake_claude_mcp.py").string(), "-p", "--input-format", "stream-json" }, dir,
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
		{ "HOME=" + home.string(), "FAKE_AUTH_DELAY=0.2" }, [](std::string_view) {});
	CHECK(proc != nullptr);
	if (!proc) return;
	auto ask = [&](const std::string& id, Json request) -> Json {
		proc->write(Json::object({ { "type", "control_request" }, { "request_id", Json(id) }, { "request", std::move(request) } }).dump() + "\n");
		const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
		while (std::chrono::steady_clock::now() < until) {
			{
				std::lock_guard lock(pipe->mutex);
				for (const std::string& l : pipe->lines) {
					auto j = Json::parse(l);
					if (j && (*j)["response"]["request_id"].as_string() == id) return (*j)["response"];
				}
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(20));
		}
		return Json();
	};
	const Json init = ask("i1", Json::object({ { "subtype", "initialize" } }));
	const auto list = engine::slash::merge(engine::slash::from_claude(init["response"]["commands"]), engine::slash::claude_builtin());
	CHECK(engine::slash::route("/mcp", list).ui == "connectors" && engine::slash::route("/review-pr 3", list).action == engine::slash::Route::Action::Send);
	auto servers = engine::slash::mcp_from_status(ask("s1", Json::object({ { "subtype", "mcp_status" } }))["response"]);
	CHECK(servers.size() == 4 && servers[0].name == "plugin:sentry:sentry" && servers[0].status == "needs-auth");
	const Json auth = ask("a1", Json::object({ { "subtype", "mcp_authenticate" }, { "serverName", "plugin:sentry:sentry" } }));
	CHECK(auth["subtype"].as_string() == "success" && !auth["response"]["authUrl"].as_string().empty() && auth["response"]["requiresUserAction"].as_bool());
	CHECK(ask("a2", Json::object({ { "subtype", "mcp_authenticate" }, { "serverName", "postgres" } }))["subtype"].as_string() == "error");
	std::this_thread::sleep_for(std::chrono::milliseconds(500)); // the "browser" is done
	servers = engine::slash::mcp_from_status(ask("s2", Json::object({ { "subtype", "mcp_status" } }))["response"]);
	CHECK(servers[0].status == "connected" && !servers[0].tools.empty());
	CHECK(ask("t1", Json::object({ { "subtype", "mcp_toggle" }, { "serverName", "github" }, { "enabled", false } }))["subtype"].as_string() == "success");
	servers = engine::slash::mcp_from_status(ask("s3", Json::object({ { "subtype", "mcp_status" } }))["response"]);
	CHECK(servers[1].status == "disabled");
	CHECK(ask("r1", Json::object({ { "subtype", "mcp_reconnect" }, { "serverName", "postgres" } }))["subtype"].as_string() == "error");
	const Json ctx = ask("c1", Json::object({ { "subtype", "get_context_usage" }, { "detail", "summary" } }));
	CHECK(ctx["response"]["maxTokens"].as_number() == 1000000);
	proc->terminate();
}

// An ACP agent's commands (available_commands_update) and its sign-in (authMethods -> authenticate)
void test_acp_commands() {
	engine::acp::Client client;
	engine::acp::Options options;
	options.cwd = "/tmp/x";
	engine::acp::Out out;
	client.begin(options, out);
	client.receive(R"({"jsonrpc":"2.0","id":0,"result":{"protocolVersion":1,"agentCapabilities":{},"authMethods":[{"id":"chatgpt","name":"Sign in with ChatGPT"}]}})", out);
	CHECK(client.auth_methods().items().size() == 1);
	engine::acp::Out ready;
	client.receive(R"({"jsonrpc":"2.0","id":1,"result":{"sessionId":"s1"}})", ready);
	const engine::Event* first = nullptr;
	for (const auto& e : ready.events)
		if (e.kind == engine::Event::Kind::Commands) first = &e;
	CHECK(first && !first->commands.empty()); // the editor's own (clear, model, resume, login)
	engine::acp::Out update;
	client.receive(R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"s1","update":{"sessionUpdate":"available_commands_update","availableCommands":[{"name":"review","description":"Review changes","input":{"hint":"<files>"}}]}}})", update);
	CHECK(update.events.size() == 1 && update.events[0].kind == engine::Event::Kind::Commands);
	if (!update.events.empty()) {
		const auto& list = update.events[0].commands;
		CHECK(engine::slash::route("/review a.cpp", list).action == engine::slash::Route::Action::Send);
		CHECK(engine::slash::route("/login", list).ui == "login");
	}
	engine::acp::Out auth;
	CHECK(client.authenticate(auth));
	CHECK(auth.send.size() == 1 && auth.send[0].find("\"authenticate\"") != std::string::npos && auth.send[0].find("chatgpt") != std::string::npos);
	const auto sent = Json::parse(auth.send.empty() ? std::string("{}") : auth.send[0]);
	engine::acp::Out done;
	client.receive(std::format(R"({{"jsonrpc":"2.0","id":{},"result":{{}}}})", (*sent)["id"].as_int()), done);
	CHECK(done.events.size() == 1 && done.events[0].kind == engine::Event::Kind::OpResult && done.events[0].name == "login" && !done.events[0].error);
}

// a bot's persona on another engine (team/persona): the engine's own agents found on disk, Auto / Carry /
// Native, the carried definition (tools in words), how an ACP engine is told (agy --agent, the mode)
void test_persona(const fs::path& dir) {
	const fs::path home = dir / "home", repo = dir / "repo";
	// Antigravity: a project's .agents/agents/<name>.md and <name>/agent.json, the machine's ~/.gemini/config/agents
	write(repo / ".agents" / "agents" / "revisor.md", "---\nname: revisor\ndescription: Reviews diffs.\n---\nYou review.\n");
	write(repo / ".agents" / "agents" / "README.md", "# not an agent\n");
	write(repo / ".agents" / "agents" / "bare" / "agent.json", R"({"name": "bare-agent", "description": "Clean slate."})");
	write(home / ".gemini" / "config" / "agents" / "writer.md", "no frontmatter\n");
	write(home / ".gemini" / "config" / "agents" / "revisor.md", "---\nname: revisor\ndescription: global one\n---\n");
	auto agy = team::native_agents("agy", home, { repo });
	CHECK(agy.size() == 3);
	CHECK(agy.size() == 3 && agy[0].name == "bare-agent" && agy[0].description == "Clean slate.");
	CHECK(agy.size() == 3 && agy[1].name == "revisor" && agy[1].scope == "project" && agy[1].description == "Reviews diffs.");
	CHECK(agy.size() == 3 && agy[2].name == "writer" && agy[2].scope == "global");
	// OpenCode's agent/*.md, Kiro's agents (the ones Odin publishes left out), Claude Code's; Codex has none
	write(home / ".config" / "opencode" / "agent" / "docs.md", "---\ndescription: Writes docs\n---\n");
	write(home / ".kiro" / "agents" / "odin-revi.json", R"({"name": "odin-revi"})");
	write(home / ".kiro" / "agents" / "ops.json", R"({"name": "ops", "description": "Runs ops"})");
	write(home / ".claude" / "agents" / "impl.md", "---\nname: impl\ndescription: Implements\n---\nBuild it.\n");
	CHECK(team::native_agents("opencode", home, {}).size() == 1 && team::native_agents("opencode", home, {})[0].name == "docs");
	CHECK(team::native_agents("kiro", home, {}).size() == 1 && team::native_agents("kiro", home, {})[0].name == "ops");
	CHECK(team::native_agents("claude", home, {}).size() == 1);
	CHECK(team::native_agents("codex", home, { repo }).empty() && !team::has_native_agents("codex"));

	// the setting
	CHECK(team::parse_persona("").kind == team::PersonaKind::Auto);
	CHECK(team::parse_persona("carry").kind == team::PersonaKind::Carry);
	CHECK(team::parse_persona("native:revisor").kind == team::PersonaKind::Native && team::parse_persona("native:revisor").native == "revisor");
	CHECK(team::persona_key(team::parse_persona("native:revisor")) == "native:revisor" && team::persona_key({}) == "");

	// the user's Claude agent "impl" (its own file), an Odin bot "revisor"
	team::Teammate impl;
	impl.id = impl.name = "impl";
	impl.scope = team::Scope::User;
	impl.file = home / ".claude" / "agents" / "impl.md";
	impl.description = "Implements the plan";
	impl.instructions = "Build it step by step.";
	impl.tools = { "Read", "Grep", "Edit" };
	team::Teammate revisor;
	revisor.id = "revisor";
	revisor.name = "Revisor";
	revisor.role = "code reviewer";
	revisor.scope = team::Scope::Personal;

	// Auto: Antigravity has an agent of its name -> native; impl has none -> carried
	team::PersonaPlan p = team::plan_persona(revisor, "agy", agy, "Review only.");
	CHECK(p.kind == team::PersonaPlan::Kind::Native && p.native == "revisor" && p.label == "persona: agy/revisor" && p.carried.empty());
	p = team::plan_persona(impl, "agy", agy, impl.instructions);
	CHECK(p.kind == team::PersonaPlan::Kind::Carried && p.label == "carried from Claude impl.md");
	CHECK(p.carried.find("<bot name=\"impl\" from=\"Claude impl.md\">") == 0);
	CHECK(p.carried.find("Implements the plan") != std::string::npos && p.carried.find("Build it step by step.") != std::string::npos);
	CHECK(p.carried.find("You may only read files, search files, edit and create files.") != std::string::npos);
	CHECK(p.carried.find("Never run shell commands or use the web") != std::string::npos);
	// Carry: always carried, even with an agent of its name
	revisor.persona = "carry";
	p = team::plan_persona(revisor, "agy", agy, "Review only.");
	CHECK(p.kind == team::PersonaPlan::Kind::Carried && p.label == "carried from Odin's Revisor" && p.carried.find("Review only.") != std::string::npos);
	// Native: the chosen agent; gone -> carried, said why
	impl.persona = "native:bare-agent";
	p = team::plan_persona(impl, "agy", agy, impl.instructions);
	CHECK(p.kind == team::PersonaPlan::Kind::Native && p.native == "bare-agent" && p.label == "persona: agy/bare-agent");
	impl.persona = "native:gone";
	p = team::plan_persona(impl, "agy", agy, impl.instructions);
	CHECK(p.kind == team::PersonaPlan::Kind::Carried && !p.note.empty());
	// Claude Code: the bot itself (--agent); another of its agents when chosen
	impl.persona.clear();
	p = team::plan_persona(impl, "claude", {}, impl.instructions);
	CHECK(p.kind == team::PersonaPlan::Kind::Own && p.native == "impl");
	revisor.persona = "native:impl";
	p = team::plan_persona(revisor, "claude", team::native_agents("claude", home, {}), "");
	CHECK(p.kind == team::PersonaPlan::Kind::Native && p.native == "impl" && p.label == "persona: claude/impl");
	// Kiro: the agent Odin published for the bot
	revisor.persona.clear();
	p = team::plan_persona(revisor, "kiro", {}, "", true);
	CHECK(p.kind == team::PersonaPlan::Kind::Native && p.native == "odin-revisor");
	// Maestro carries nothing to another engine unless asked
	team::Teammate maestro = revisor;
	maestro.orchestrator = true;
	CHECK(team::plan_persona(maestro, "agy", agy, "x").kind == team::PersonaPlan::Kind::Own);
	// the persona in its frontmatter
	revisor.persona = "native:revisor";
	const auto parsed = team::parse_markdown(team::to_markdown(revisor));
	CHECK(parsed && parsed->persona == "native:revisor");
	CHECK(team::tools_in_words({ "Bash", "WebFetch", "WebSearch", "mcp__odin__open_file" }) == "run shell commands, use the web, the odin MCP tools");

	// how the engine is told: agy's command line, OpenCode's / Kiro's mode, Codex none
	const auto profiles = builtin_profiles();
	std::vector<std::string> argv = { "agy", "acp" };
	std::string mode;
	CHECK(apply_native_agent(*find_profile(profiles, "agy"), "revisor", argv, mode));
	CHECK(argv == std::vector<std::string>({ "agy", "acp", "--agent", "revisor" }) && mode.empty());
	argv = { "opencode", "acp" };
	CHECK(apply_native_agent(*find_profile(profiles, "opencode"), "docs", argv, mode) && mode == "docs" && argv.size() == 2);
	mode.clear();
	CHECK(apply_native_agent(*find_profile(profiles, "kiro"), "ops", argv, mode) && mode == "ops");
	mode.clear();
	CHECK(!apply_native_agent(*find_profile(profiles, "codex"), "x", argv, mode) && mode.empty());
}

int main() {
	const fs::path dir = fs::temp_directory_path() / "odin_engine_tests";
	std::error_code error;
	fs::remove_all(dir, error);
	fs::create_directories(dir, error);
	test_profiles();
	test_detect(dir);
	test_picker();
	test_handoff();
	test_fake_codex(dir);
	test_slash();
	test_mcp_status();
	test_acp_commands();
	test_fake_claude_mcp(dir);
	test_persona(dir);
	fs::remove_all(dir, error);
	std::printf("%d checks, %d failures\n", g_checks, g_failures);
	return g_failures == 0 ? 0 : 1;
}
