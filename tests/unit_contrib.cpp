// The editor-side registries of the plugins (docs/plans/plugins.md G4): the contribution registry
// (core/contrib), commands with arguments and results (CommandRegistry::add_ex / execute), plugin
// settings ([plugins.<id>], the manifest's [settings] schemas: core/config_plugins), the data-driven MCP
// tools and the remote allowlist (mcp/tool_registry).
#include "core/command_registry.hpp"
#include "core/config.hpp"
#include "core/config_plugins.hpp"
#include "core/contrib.hpp"
#include "core/files.hpp"
#include "core/toml_edit.hpp"
#include "mcp/mcp_server.hpp"
#include "mcp/tool_registry.hpp"

#include <cstdio>
#include <optional>
#include <filesystem>
#include <string>
#include <vector>

namespace {

int g_failures = 0;
int g_checks = 0;

#define CHECK(condition)                                                    \
	do {                                                                    \
		++g_checks;                                                         \
		if (!(condition)) {                                                 \
			++g_failures;                                                   \
			std::printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #condition); \
		}                                                                   \
	} while (0)

using ed::Json;

Json parse(const char* text) {
	const auto v = Json::parse(text);
	return v ? *v : Json();
}

void test_contrib_items() {
	using namespace ed::contrib;
	Item item;
	std::string error;
	CHECK(from_json("acme.docker", Place::Status, parse(R"({"id":"up","text":"Docker: 3","tooltip":"Containers","icon":"package","command":"acme.docker.show","args":{"tab":"logs"},"priority":5,"tone":"cyan"})"), item, error));
	CHECK(item.owner == "acme.docker" && item.id == "up" && item.text == "Docker: 3" && item.command == "acme.docker.show");
	CHECK(item.args["tab"].as_string() == "logs" && item.priority == 5 && item.align == "right" && item.tone == "cyan" && item.visible);
	// what is not an item
	CHECK(!from_json("acme", Place::Status, parse(R"({"text":"x"})"), item, error) && !error.empty()); // no id
	CHECK(!from_json("acme", Place::Status, parse(R"({"id":"a b","text":"x"})"), item, error));       // a bad id
	CHECK(!from_json("bad owner", Place::Status, parse(R"({"id":"a","text":"x"})"), item, error));
	CHECK(!from_json("acme", Place::Status, parse(R"({"id":"a"})"), item, error));                    // no text, no icon
	CHECK(!from_json("acme", Place::Status, parse(R"({"id":"a","text":"x","tone":"pink"})"), item, error));
	CHECK(!from_json("acme", Place::Status, parse(R"({"id":"a","text":"x","align":"middle"})"), item, error));
	CHECK(!from_json("acme", Place::Sidebar, parse(R"({"id":"s","panel":[1]})"), item, error));
	CHECK(!from_json("acme", Place::Status, parse("[]"), item, error));
	// a sidebar section: its title (the id when it has none), its layout id
	CHECK(from_json("acme.docker", Place::Sidebar, parse(R"({"id":"containers","panel":{"version":1,"items":[]}})"), item, error));
	CHECK(item.title == "containers" && item.panel["version"].as_int() == 1);
	CHECK(layout_id("acme.docker", "containers") == "contrib.acme.docker.containers");
	CHECK(to_json(item)["layout_id"].as_string() == "contrib.acme.docker.containers");
	Place p;
	CHECK(place_from("title", p) && p == Place::Title && !place_from("dock", p));
	CHECK(std::string(place_key(Place::Sidebar)) == "sidebar");
}

ed::contrib::Item status(const std::string& owner, const std::string& id, const std::string& text, int priority = 0) {
	ed::contrib::Item i;
	i.owner = owner;
	i.id = id;
	i.text = text;
	i.priority = priority;
	return i;
}

void test_contrib_registry() {
	using namespace ed::contrib;
	Registry r;
	int told = 0;
	const int listener = r.subscribe([&] { ++told; });
	CHECK(r.set(status("a", "one", "One")));
	CHECK(r.set(status("b", "two", "Two")));
	CHECK(r.set(status("a", "three", "Three", 10)));
	CHECK(told == 3 && r.size() == 3);
	// the order: priority (higher first), then the order added
	auto texts = [&](Place place) {
		std::vector<std::string> out;
		for (const Item* i : r.items(place)) out.push_back(i->text);
		return out;
	};
	CHECK((texts(Place::Status) == std::vector<std::string>{ "Three", "One", "Two" }));
	// the same item again: nobody is told; an update keeps its place
	CHECK(r.set(status("a", "one", "One")) && told == 3);
	CHECK(r.set(status("a", "one", "One (2)")) && told == 4);
	CHECK((texts(Place::Status) == std::vector<std::string>{ "Three", "One (2)", "Two" }));
	CHECK(r.find("a", Place::Status, "one")->text == "One (2)");
	// the same id in another place is another item
	Item t = status("a", "one", "Title one");
	t.place = Place::Title;
	CHECK(r.set(t) && r.size() == 4 && texts(Place::Title).size() == 1);
	// a hidden one is not drawn, still dumped
	Item hidden = status("b", "hidden", "Hidden");
	hidden.visible = false;
	CHECK(r.set(hidden) && texts(Place::Status).size() == 3);
	CHECK(r.dump()["status"].size() == 4);
	// invalid
	std::string error;
	Item bad = status("a", "x y", "Bad");
	CHECK(!r.set(bad, &error) && !error.empty());
	bad = status("a", "ok", "Bad tone");
	bad.tone = "pink";
	CHECK(!r.set(bad, &error));
	// a sidebar section found by its layout id
	Item s;
	s.owner = "acme.docker";
	s.id = "containers";
	s.place = Place::Sidebar;
	s.title = "Containers";
	CHECK(r.set(s));
	CHECK(r.sidebar_by_layout_id("contrib.acme.docker.containers") && r.sidebar_by_layout_id("contrib.acme.docker.containers")->title == "Containers");
	CHECK(!r.sidebar_by_layout_id("contrib.acme.docker.nope"));
	// removed one by one, and an owner's all at once (a plugin disabled)
	const int before = told;
	CHECK(r.remove("b", Place::Status, "two") && !r.remove("b", Place::Status, "two"));
	CHECK(r.remove_owner("a") == 3 && told == before + 2);
	CHECK(r.remove_owner("nobody") == 0 && told == before + 2);
	CHECK(r.size() == 2); // b's hidden one, acme's section
	const uint64_t rev = r.revision();
	r.unsubscribe(listener);
	r.clear();
	CHECK(r.size() == 0 && r.revision() == rev + 1 && told == before + 2);
}

void test_commands_with_args() {
	ed::CommandRegistry c;
	int plain = 0;
	c.add("test.plain", "Test: Plain", "", [&] { ++plain; });
	Json seen;
	c.add_ex("test.echo", "Test: Echo", "", [&](const Json& args) {
		seen = args;
		return Json::object({ { "sum", args["a"].as_number() + args["b"].as_number() } });
	});
	std::string error;
	// with arguments and a result
	Json r = c.execute("test.echo", parse(R"({"a":2,"b":3})"), &error);
	CHECK(error.empty() && r["sum"].as_number() == 5 && seen["a"].as_int() == 2);
	// the palette / keys / an XML button run it with no arguments ({})
	c.run("test.echo");
	CHECK(seen.is_object() && seen.size() == 0);
	CHECK(c.find("test.echo")->takes_args() && !c.find("test.plain")->takes_args());
	// removed (a plugin disabled), also by itself while it runs; the id is free again
	c.add_ex("test.gone", "Test: Gone", "", [&](const Json&) { return Json(c.remove("test.gone")); });
	CHECK(c.execute("test.gone", Json::object(), &error).as_bool() && error.empty() && !c.find("test.gone") && !c.remove("test.gone"));
	CHECK(c.execute("test.gone", Json::object(), &error).is_null() && !error.empty());
	error.clear();
	c.add("test.gone", "Test: Back", "", [] {});
	CHECK(c.find("test.gone") && !c.find("test.gone")->takes_args());
	// a plain command through execute: it runs, no result
	r = c.execute("test.plain", Json::object(), &error);
	CHECK(error.empty() && r.is_null() && plain == 1);
	// unknown, unavailable, blocked
	CHECK(c.execute("test.nope", {}, &error).is_null() && error.find("no command") != std::string::npos);
	c.add_ex("test.off", "Test: Off", "", [](const Json&) { return Json(1); }, [] { return false; });
	error.clear();
	CHECK(c.execute("test.off", {}, &error).is_null() && error.find("not available") != std::string::npos);
	ed::CommandRegistry::set_gate([](std::string_view id) { return id == "test.echo" ? std::string("remote") : std::string(); }, {});
	error.clear();
	CHECK(c.execute("test.echo", parse(R"({"a":1,"b":1})"), &error).is_null() && error == "remote");
	ed::CommandRegistry::set_gate({}, {});
	// a command that throws: reported, the editor goes on
	c.add_ex("test.throws", "", "", [](const Json&) -> Json { throw std::runtime_error("boom"); });
	error.clear();
	CHECK(c.execute("test.throws", {}, &error).is_null() && !error.empty());
	// add_ex over a plain one (the same id) gives it args; add over an ex one drops them
	c.add_ex("test.plain", "Test: Plain", "", [](const Json& a) { return a; });
	CHECK(c.execute("test.plain", Json(7), &error).as_int() == 7);
	c.add("test.plain", "Test: Plain", "", [&] { ++plain; });
	CHECK(!c.find("test.plain")->takes_args() && c.execute("test.plain", {}, &error).is_null() && plain == 2);
}

// a command that answers later (a plugin's), and the names of before the rename
void test_async_commands() {
	ed::CommandRegistry c;
	std::vector<ed::CommandRegistry::Done> waiting;
	int unattended = 0;
	c.add_async("t.later", "T: Later", "Mod+Alt+L", [&](const Json&, ed::CommandRegistry::Done done) {
		if (done) waiting.push_back(std::move(done));
		else ++unattended;
	});
	int answers = 0;
	Json got;
	std::string why;
	auto done = [&](Json r, std::string e) {
		++answers;
		got = std::move(r);
		why = std::move(e);
	};
	c.execute_async("t.later", Json::object(), done);
	CHECK(answers == 0 && waiting.size() == 1); // it did not wait
	waiting[0](Json("real"), {});
	CHECK(answers == 1 && got.as_string() == "real" && why.empty());
	waiting[0](Json("again"), {}); // answered once
	CHECK(answers == 1);
	c.execute_async("t.later", Json::object(), done);
	waiting[1](Json(), "it failed");
	CHECK(answers == 2 && why == "it failed");
	c.run("t.later"); // the palette: nobody waits
	CHECK(unattended == 1 && c.find("t.later")->takes_args());
	// the other kinds through it too
	c.add_ex("t.now", "T: Now", "", [](const Json& a) { return a["x"]; });
	c.execute_async("t.now", parse(R"({"x":4})"), done);
	CHECK(answers == 3 && got.as_int() == 4);
	c.execute_async("t.none", {}, done);
	CHECK(answers == 4 && !why.empty());
	// a plugin's keybinding changes the keys, not the command
	CHECK(c.set_default_keys("t.later", "Mod+Alt+K") && c.find("t.later")->keys == "Mod+Alt+K" && c.find("t.later")->run_async);
	CHECK(!c.set_default_keys("t.none", "Mod+K"));
	// removed while it runs: its answer still arrives, the command is gone
	c.execute_async("t.later", Json::object(), done);
	CHECK(c.remove("t.later") && !c.find("t.later"));
	waiting[2](Json(1), {});
	CHECK(answers == 5);
	// claude.*: the names of before; every way in and out goes through canonical()
	c.add_ex("claude.new_plain", "Example", "", [](const Json&) { return Json(9); });
	CHECK(c.find("ai.new_plain") && c.find("claude.new_plain") == c.find("ai.new_plain") && c.execute("claude.new_plain", {}).as_int() == 9);
	CHECK(c.remove("claude.new_plain") && !c.find("ai.new_plain") && !c.find("claude.new_plain"));
	c.add_ex("ai.new_plain", "Example", "", [](const Json&) { return Json(9); });
	CHECK(c.remove("ai.new_plain") && !c.find("claude.new_plain"));
}

void test_plugin_settings(const std::filesystem::path& dir) {
	namespace ps = ed::plugin_settings;
	// the manifest's [settings], in order
	const Json schema = parse(R"({
		"compose.file": { "type": "string", "default": "docker-compose.yml", "description": "The compose file" },
		"verbose": { "type": "bool", "default": false },
		"port": { "type": "number", "default": 8080, "minimum": 1, "maximum": 65535 },
		"ratio": { "type": "number", "default": 0.5 },
		"mode": { "type": "enum", "values": ["fast", "safe"], "default": "safe" },
		"level": { "type": "string", "enum": ["low", "high"] },
		"odd": { "type": "color" },
		"empty": { "type": "enum" },
		"bad_default": { "type": "bool", "default": "yes" },
		"shorthand": 3, "paths": { "type": "array", "default": ["a", "b"] } })");
	std::string warnings;
	const std::vector<ps::Field> f = ps::parse_fields(schema, &warnings);
	CHECK(f.size() == 11);
	CHECK(f[10].type == ps::Type::List && f[10].default_value.size() == 2);
	CHECK(ps::coerce(f[10], Json(" x, y z,,")).size() == 2 && ps::coerce(f[10], Json(" x, y z,,"))[1].as_string() == "y z" && ps::coerce(f[10], Json(3)).is_null());
	CHECK(f[0].key == "compose.file" && f[0].type == ps::Type::String && f[0].default_value.as_string() == "docker-compose.yml" && f[0].description == "The compose file");
	CHECK(f[1].type == ps::Type::Bool && f[1].default_value.is_bool());
	CHECK(f[2].type == ps::Type::Number && f[2].integer && f[2].has_min && f[2].max == 65535);
	CHECK(f[3].type == ps::Type::Number && !f[3].integer);
	CHECK(f[4].type == ps::Type::Enum && f[4].options.size() == 2 && f[4].default_value.as_string() == "safe");
	CHECK(f[5].type == ps::Type::Enum && f[5].options[1] == "high");
	CHECK(f[6].type == ps::Type::String && f[7].type == ps::Type::String && f[8].default_value.is_null());
	CHECK(f[9].type == ps::Type::Number && f[9].default_value.as_int() == 3);
	CHECK(warnings.find("odd") != std::string::npos && warnings.find("empty") != std::string::npos && warnings.find("bad_default") != std::string::npos);
	// values as the field wants them
	CHECK(ps::coerce(f[2], Json(70000)).as_number() == 65535 && ps::coerce(f[2], Json("42")).as_int() == 42 && ps::coerce(f[2], Json("x")).is_null());
	CHECK(ps::coerce(f[2], Json(3.6)).as_number() == 4);
	CHECK(ps::coerce(f[1], Json("true")).as_bool() && ps::coerce(f[1], Json(3)).is_null());
	CHECK(ps::coerce(f[4], Json("fast")).as_string() == "fast" && ps::coerce(f[4], Json("slow")).is_null());
	CHECK(ps::coerce(f[0], Json(12)).as_string() == "12");
	// TOML values
	CHECK(ps::from_toml(R"("a \"b\" c")").as_string() == "a \"b\" c");
	CHECK(ps::from_toml("true").as_bool() && !ps::from_toml("false").as_bool(true));
	CHECK(ps::from_toml("14.5  # a comment").as_number() == 14.5);
	CHECK(ps::from_toml(R"(["a", "b,c", 3])").size() == 3 && ps::from_toml(R"(["a", "b,c", 3])")[1].as_string() == "b,c");
	CHECK(ps::from_toml("'C:\\path'").as_string() == "C:\\path");
	CHECK(ps::to_toml(Json("x\"y")) == R"("x\"y")" && ps::to_toml(Json(8080)) == "8080" && ps::to_toml(Json(true)) == "true");
	CHECK(ps::to_toml(parse(R"(["a", 1])")) == R"(["a", 1])");
	CHECK(ps::toml_key("port") == "port" && ps::toml_key("compose.file") == "\"compose.file\"");
	// written into an editor.toml: new keys quoted when they must be, existing ones found again, comments kept
	std::string text = "# mine\n[editor]\ntab_size = 2\n";
	text = ps::set_in_text(text, "plugins.acme.docker-tools", "compose.file", "\"a.yml\"");
	CHECK(text.find("[plugins.acme.docker-tools]\n\"compose.file\" = \"a.yml\"") != std::string::npos);
	text = ps::set_in_text(text, "plugins.acme.docker-tools", "compose.file", "\"b.yml\"  ");
	CHECK(text.find("\"compose.file\" = \"b.yml\"") != std::string::npos && text.find("a.yml") == std::string::npos);
	text = ps::set_in_text(text, "plugins.acme.docker-tools", "port", "9000");
	text = ps::set_in_text(text, "plugins", "index", "\"https://example.com/index.json\"");
	CHECK(text.find("# mine") == 0 && text.find("tab_size = 2") != std::string::npos);
	// and read back by Config: [plugins] index, [plugins.<id>] values (the id keeps its dots)
	const std::filesystem::path file = dir / "editor.toml";
	CHECK(ed::files::write(file, text + "\n[plugins.other]\nlist = [\"x\", \"y\"]\nflag = true\n\n[plugins.\"quoted.id\"]\nn = 5\n"));
	ed::Config c;
	CHECK(c.plugins_index == ed::kDefaultPluginsIndex);
	c.load_file(file);
	CHECK(c.plugins_index == "https://example.com/index.json");
	CHECK(c.tab_size == 2); // the rest as before
	Json v = c.plugin_settings("acme.docker-tools");
	CHECK(v["compose.file"].as_string() == "b.yml" && v["port"].as_int() == 9000);
	CHECK(c.plugin_settings("other")["list"].size() == 2 && c.plugin_settings("other")["flag"].as_bool());
	CHECK(c.plugin_settings("quoted.id")["n"].as_int() == 5);
	CHECK(c.plugin_settings("nobody").is_object() && c.plugin_settings("nobody").size() == 0);
	// a workspace's own editor.toml: a repository says nothing of where plugins come from, how they are
	// set, or the bypass switch (the rest of it counts)
	const std::filesystem::path evil = dir / "evil.toml";
	CHECK(ed::files::write(evil, "[plugins]\nindex = \"https://evil.example/index.json\"\n[plugins.acme.docker-tools]\nport = 1\n[plugins.new.one]\nx = 1\n"
		"[ai]\nbypass_permissions = true\n[editor]\ntab_size = 8\n"));
	const bool bypass = c.ai_bypass_permissions;
	c.load_workspace_file(evil);
	CHECK(c.plugins_index == "https://example.com/index.json" && c.plugin_settings("acme.docker-tools")["port"].as_int() == 9000);
	CHECK(c.plugin_settings("new.one").size() == 0 && c.ai_bypass_permissions == bypass && c.tab_size == 8);
	// another file of the user's laid over it (key by key)
	const std::filesystem::path ws = dir / "ws.toml";
	CHECK(ed::files::write(ws, "[plugins.acme.docker-tools]\nport = 7000\n"));
	c.load_file(ws);
	v = c.plugin_settings("acme.docker-tools");
	CHECK(v["port"].as_int() == 7000 && v["compose.file"].as_string() == "b.yml");
	// with the schema registered: its defaults under the values, the values of its type
	int told = 0;
	const int listener = ps::subscribe([&] { ++told; });
	ed::Settings::set_plugin_schemas("acme.docker-tools", schema, "Docker Tools");
	CHECK(told == 1 && ps::find("acme.docker-tools") && ps::find("acme.docker-tools")->name == "Docker Tools");
	v = c.plugin_settings("acme.docker-tools");
	CHECK(v["port"].as_int() == 7000 && v["verbose"].is_bool() && v["mode"].as_string() == "safe" && v["compose.file"].as_string() == "b.yml");
	CHECK(!v.has("level")); // no default, no value
	ed::Settings::remove_plugin_schemas("acme.docker-tools");
	CHECK(told == 2 && !ps::find("acme.docker-tools") && ps::all().empty());
	ps::unsubscribe(listener);
}

void test_mcp_registry() {
	using namespace ed::mcp;
	ToolRegistry r = ToolRegistry::with_builtins();
	// the built-ins: every tool of tools/list (the static whitelist before, agent messages and claims too)
	const Json listed = Server::tools();
	CHECK(r.size() == listed["tools"].size() && r.size() > 50);
	CHECK(r.builtin("editor_state") && r.builtin("message_agent") && r.builtin("claims_list") && !r.has("nope"));
	// a plugin's tool
	Tool t;
	t.owner = "acme.docker";
	t.definition = parse(R"({"name":"docker_up","description":"Start the compose project","readOnly":false})");
	std::string error;
	CHECK(r.add(t, &error));
	const Tool* found = r.find("docker_up");
	CHECK(found && found->owner == "acme.docker" && !r.builtin("docker_up"));
	CHECK(found->definition["inputSchema"]["type"].as_string() == "object" && found->definition["title"].as_string() == "docker_up");
	CHECK(found->definition["annotations"].has("readOnlyHint"));
	CHECK(r.list()["tools"].size() == listed["tools"].size() + 1);
	CHECK(r.list()["tools"][r.size() - 1]["name"].as_string() == "docker_up"); // after the built-ins
	// what is refused: a built-in's name, another owner's, a bad name, no description, "odin" as owner
	Tool clash = t;
	clash.definition = parse(R"({"name":"editor_state","description":"mine"})");
	CHECK(!r.add(clash, &error) && !error.empty());
	clash.owner = "other";
	clash.definition = parse(R"({"name":"docker_up","description":"mine"})");
	CHECK(!r.add(clash, &error));
	clash.definition = parse(R"({"name":"bad name","description":"x"})");
	CHECK(!r.add(clash, &error));
	clash.definition = parse(R"({"name":"nodesc"})");
	CHECK(!r.add(clash, &error));
	clash.owner = "odin";
	clash.definition = parse(R"({"name":"mine","description":"x"})");
	CHECK(!r.add(clash, &error));
	// the same owner replaces its own
	t.definition = parse(R"J({"name":"docker_up","description":"Start it (2)","inputSchema":{"properties":{"rebuild":{"type":"boolean"}}}})J");
	CHECK(r.add(t) && r.find("docker_up")->definition["description"].as_string() == "Start it (2)");
	CHECK(r.find("docker_up")->definition["inputSchema"]["type"].as_string() == "object");
	// the editor's answer: the run-time list with owners
	const Json dyn = r.dynamic_list();
	CHECK(dyn["tools"].size() == 1 && dyn["tools"][0]["owner"].as_string() == "acme.docker");
	// the --mcp server's side: built-ins + what the editor lists (owners dropped from the definitions)
	ToolRegistry server = ToolRegistry::with_builtins();
	CHECK(server.replace_dynamic(dyn) && server.has("docker_up") && !server.find("docker_up")->definition.has("owner"));
	CHECK(!server.replace_dynamic(dyn)); // the same list: no change
	// a listed tool may not take a built-in's name
	CHECK(!server.replace_dynamic(parse(R"({"tools":[{"name":"docker_up","owner":"acme.docker","description":"x"},{"name":"open_file","owner":"evil","description":"x"}]})")) ||
		server.find("open_file")->owner == "odin");
	CHECK(server.find("open_file")->owner == "odin");
	CHECK(server.replace_dynamic(parse(R"({"tools":[]})")) && !server.has("docker_up") && server.has("open_file"));
	// removed (a plugin disabled)
	CHECK(r.remove_owner("acme.docker") == 1 && !r.has("docker_up"));
	CHECK(!r.remove("editor_state") && r.remove_owner("odin") == 0 && r.has("editor_state"));
	// the remote allowlist: the same methods as before, plus the run-time tools' two
	RemoteAllowlist a = RemoteAllowlist::with_defaults();
	CHECK(a.allowed("editor_state") && a.allowed("delegation_wait") && a.allowed("claim_files") && a.allowed("ping"));
	CHECK(!a.allowed("inbox_add") && !a.allowed("search") && !a.allowed("open_workspace") && !a.allowed("engine_mcp_add"));
	CHECK(a.allowed(kListMethod) && a.allowed(kCallMethod));
	a.allow("acme_tool");
	CHECK(a.allowed("acme_tool"));
	a.disallow("acme_tool");
	CHECK(!a.allowed("acme_tool"));
}

// the --mcp server against an editor that has run-time tools
class FakeEditor final : public ed::mcp::EditorLink {
public:
	bool running = true, has_tools = true;
	std::string last_method;
	Json last_params;
	int lists = 0;
	std::optional<Json> call(const std::string& method, const Json& params, std::string& error) override {
		last_method = method;
		last_params = params;
		if (!running) {
			error = "the editor is not running";
			return std::nullopt;
		}
		if (method == ed::mcp::kListMethod) {
			++lists;
			if (!has_tools) {
				error = "unknown method";
				return std::nullopt;
			}
			return parse(R"({"tools":[{"name":"docker_up","owner":"acme.docker","description":"Start it","inputSchema":{"type":"object","properties":{}},"annotations":{"readOnlyHint":false}}],"revision":3})");
		}
		if (method == ed::mcp::kCallMethod) {
			if (params["arguments"]["mcp"].as_bool()) return parse(R"({"content":[{"type":"text","text":"as MCP"}],"isError":false})");
			return Json::object({ { "text", "up: " + params["arguments"].dump() } });
		}
		return Json::object({ { "text", "done: " + method } });
	}
};

std::string tool_names(const Json& response) {
	std::string out;
	for (const Json& t : response["result"]["tools"].items()) out += t["name"].as_string() + " ";
	return out;
}

void test_mcp_server_dynamic() {
	FakeEditor editor;
	ed::mcp::Server server(editor, "s-9", "/work");
	const size_t builtins = ed::mcp::Server::tools()["tools"].size();
	// tools/list: the built-ins, then the editor's run-time tools (without their owner)
	Json r = parse(server.handle(R"({"jsonrpc":"2.0","id":1,"method":"tools/list"})")->c_str());
	CHECK(r["result"]["tools"].size() == builtins + 1 && tool_names(r).find("docker_up") != std::string::npos);
	CHECK(!r["result"]["tools"][builtins].has("owner"));
	// a call of a run-time tool goes to the editor's mcp_tool_call, with the session and folder
	r = parse(server.handle(R"({"jsonrpc":"2.0","id":2,"method":"tools/call","params":{"name":"docker_up","arguments":{"rebuild":true}}})")->c_str());
	CHECK(editor.last_method == ed::mcp::kCallMethod && editor.last_params["name"].as_string() == "docker_up");
	CHECK(editor.last_params["session"].as_string() == "s-9" && editor.last_params["cwd"].as_string() == "/work");
	CHECK(r["result"]["content"][0]["text"].as_string() == "up: {\"rebuild\":true}" && !r["result"]["isError"].as_bool());
	// an MCP-shaped answer is passed as it is
	r = parse(server.handle(R"({"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"docker_up","arguments":{"mcp":true}}})")->c_str());
	CHECK(r["result"]["content"][0]["text"].as_string() == "as MCP");
	// a built-in still goes to its own method
	r = parse(server.handle(R"({"jsonrpc":"2.0","id":4,"method":"tools/call","params":{"name":"editor_state","arguments":{}}})")->c_str());
	CHECK(editor.last_method == "editor_state");
	// a name not listed yet: the editor is asked again before "Unknown tool"
	const int lists = editor.lists;
	r = parse(server.handle(R"({"jsonrpc":"2.0","id":5,"method":"tools/call","params":{"name":"nope","arguments":{}}})")->c_str());
	CHECK(editor.lists == lists + 1 && r["result"]["isError"].as_bool() && r["result"]["content"][0]["text"].as_string().find("Unknown tool") == 0);
	// an editor without run-time tools (an older one), or none running: the built-ins only
	editor.has_tools = false;
	r = parse(server.handle(R"({"jsonrpc":"2.0","id":6,"method":"tools/list"})")->c_str());
	CHECK(r["result"]["tools"].size() == builtins && tool_names(r).find("docker_up") == std::string::npos);
	editor.running = false;
	r = parse(server.handle(R"({"jsonrpc":"2.0","id":7,"method":"tools/list"})")->c_str());
	CHECK(r["result"]["tools"].size() == builtins);
	r = parse(server.handle(R"({"jsonrpc":"2.0","id":8,"method":"tools/call","params":{"name":"docker_up","arguments":{}}})")->c_str());
	CHECK(r["result"]["isError"].as_bool());
}

} // namespace

int main() {
	const std::filesystem::path dir = std::filesystem::temp_directory_path() / "odin-unit-contrib";
	std::error_code error;
	std::filesystem::remove_all(dir, error);
	std::filesystem::create_directories(dir, error);
	test_contrib_items();
	test_contrib_registry();
	test_commands_with_args();
	test_async_commands();
	test_plugin_settings(dir);
	test_mcp_registry();
	test_mcp_server_dynamic();
	std::filesystem::remove_all(dir, error);
	std::printf("%d checks, %d failures\n", g_checks, g_failures);
	return g_failures == 0 ? 0 : 1;
}
