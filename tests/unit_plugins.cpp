// Plugins (src/plugins, docs/plans/plugins.md G1): the manifest (its TOML, versions, ids, paths,
// permissions, contributions), the store (zip and folder packages, hostile ones, state.json, updates,
// recovery, uninstall), the live registry the loaders and engines read, snippets, the samples in sdk/.
#include "core/files.hpp"
#include "core/json.hpp"
#include "plugins/manifest.hpp"
#include "plugins/plugin_contrib.hpp"
#include "plugins/plugin_snippets.hpp"
#include "plugins/plugin_store.hpp"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <random>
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

using namespace ed;
using namespace ed::plugins;

bool has(const std::vector<std::string>& list, std::string_view part) {
	return std::any_of(list.begin(), list.end(), [&](const std::string& s) { return s.find(part) != std::string::npos; });
}

std::string read(const fs::path& p) {
	std::string s;
	files::read(p, s);
	return s;
}

void write(const fs::path& p, std::string_view text) {
	std::error_code ec;
	fs::create_directories(p.parent_path(), ec);
	CHECK(files::write(p, text));
}

std::string manifest(const std::string& id, const std::string& version, const std::string& more = {}) {
	return "id = \"" + id + "\"\nname = \"Test\"\nversion = \"" + version + "\"\nodin = \"^1\"\n" + more;
}

void test_toml() {
	std::string error;
	const auto j = parse_toml("# c\na = 'x\\y' # c\n\"b.c\" = { d = [1, 2.5,\n true, ], e = \"\\u00e9\\n\" }\nf.g = -3\n[t.u]\nv = \"\"\"\nline\"\"\"\n[[l]]\nn = 1\n[[l]]\nn = 2\n", &error);
	CHECK(j);
	if (!j) return;
	CHECK((*j)["a"].as_string() == "x\\y");
	CHECK((*j)["b.c"]["d"].items().size() == 3);
	CHECK((*j)["b.c"]["e"].as_string() == "\xC3\xA9\n");
	CHECK((*j)["f"]["g"].is_number());
	CHECK((*j)["t"]["u"]["v"].as_string() == "line");
	CHECK((*j)["l"].items().size() == 2);
	for (const char* bad : { "a = ", "a = 1\na = 2\n", "a = [1", "a = \"x", "[t", "a = { b = 1" }) {
		error.clear();
		CHECK(!parse_toml(bad, &error));
		CHECK(!error.empty());
	}
}

void test_versions() {
	auto v = [](const char* t) { return *parse_version(t); };
	CHECK(!parse_version("1.x") && !parse_version("") && !parse_version("a.b.c"));
	CHECK(compare(v("1.2.3"), v("1.10.0")) < 0);
	CHECK(compare(v("1.0.0-beta.1"), v("1.0.0")) < 0);
	CHECK(to_string(v("1.2.3-rc.1")) == "1.2.3-rc.1");
	CHECK(satisfies(v("1.4.0"), "^1") && !satisfies(v("2.0.0"), "^1"));
	CHECK(satisfies(v("1.2.9"), "~1.2.3") && !satisfies(v("1.3.0"), "~1.2.3"));
	CHECK(satisfies(v("1.5.0"), ">=1.0 <2") && !satisfies(v("2.0.0"), ">=1.0 <2"));
	CHECK(satisfies(v("3.0.0"), "^1 || ^3") && satisfies(v("9.0.0"), "*") && satisfies(v("1.7.0"), "1.x"));
	CHECK(!valid_range("soon"));
}

void test_names() {
	CHECK(valid_id("acme.docker-tools"));
	for (const char* bad : { "acme", "Acme.x", "acme..x", "acme.", "../x.y", "acme.-x", "a/b.c", "acme.tool.new", "acme.tool.old", "acme.tool.removed" }) CHECK(!valid_id(bad));
	CHECK(valid_id("acme.new")); // no plugin "acme" whose update folder it would be
	for (const char* ok : { "fs:workspace", "fs:any", "process:spawn", "network:api.github.com", "ai:sessions", "secrets", "native" }) CHECK(known_permission(ok));
	for (const char* bad : { "fs", "network:", "network:a b", "root" }) CHECK(!known_permission(bad));
	CHECK(safe_relative("bin/tool") && safe_relative("a..b"));
	for (const char* bad : { "", "/etc", "../x", "a/../../x", "C:/x", "a\\b", "\\x" }) CHECK(!safe_relative(bad));
	CHECK(glob_match("*.xml", "a.xml") && !glob_match("*.xml", "a.json") && glob_match("a?c*", "abcd"));
}

void test_manifest() {
	const ParseResult r = parse_manifest(manifest("acme.tools", "1.2.0", R"(
main = "main.lua"
permissions = ["fs:workspace"]
activation = ["onStartup", "onLanguage:go", "onEvent:file_saved", "workspaceContains:go.mod"]
[contributes]
themes = ["themes/*.xml"]
keybindings = [{ command = "acme.tools.up", keys = "Mod+Alt+U" }]
lsp = [{ id = "ls", command = "bin/ls", args = ["--stdio"], languages = ["go"] }]
commands = [{ id = "acme.tools.up", title = "Up", when = "workspaceContains:go.mod" }]
[settings]
"compose.file" = { type = "string", default = "x.yml", description = "d" }
)"));
	CHECK(r.ok() && r.errors.empty());
	if (r.ok()) {
		const Manifest& m = *r.manifest;
		CHECK(m.publisher == "acme" && m.has_code());
		CHECK(m.contributes.lsp.size() == 1 && m.contributes.commands.size() == 1);
		CHECK(m.setting("compose.file") && m.setting("compose.file")->default_value.as_string() == "x.yml");
		CHECK(!m.setting("compose"));
		CHECK(activates_on(m, "onStartup") && activates_on(m, "onLanguage:go") && !activates_on(m, "onLanguage:rust"));
		const auto yes = [](std::string_view g) { return g == "go.mod"; };
		CHECK(activates_on(m, "workspaceContains", yes) && !activates_on(m, "workspaceContains"));
		CHECK(when_holds("workspaceContains:go.mod", yes) && !when_holds("workspaceContains:x", yes) && when_holds("", yes));
		CHECK(has(describe_contributions(m), "bin/ls")); // the program is named to the user who approves it
	}
	auto fails = [](const std::string& text, const char* part) {
		const ParseResult p = parse_manifest(text);
		CHECK(!p.ok());
		if (!has(p.errors, part)) std::printf("  no error about: %s\n", part);
		CHECK(has(p.errors, part));
	};
	fails("name = \"x\"\n", "id");
	fails(manifest("Bad", "1.0.0"), "not a plugin id");
	fails(manifest("a.b", "one"), "not a version");
	fails(manifest("a.b", "1.0.0", "main = \"../x.lua\"\n"), "inside the package");
	fails(manifest("a.b", "1.0.0", "permissions = [\"root\"]\n"), "not a permission");
	fails(manifest("a.b", "1.0.0", "activation = [\"sometimes\"]\n"), "not an activation");
	fails(manifest("a.b", "1.0.0", "native = { \"linux-x86_64\" = \"bin/t\" }\n"), "\"native\" permission");
	fails(manifest("a.b", "1.0.0", "[contributes]\nthemes = [\"../*.xml\"]\n"), "themes");
	fails(manifest("a.b", "1.0.0", "main = \"m.lua\"\n[contributes]\ncommands = [{ id = \"file.save\", title = \"X\" }]\n"), "must start with");
	fails(manifest("a.b", "1.0.0", "[contributes]\nmcp = [{ name = \"odin\", command = \"x\" }]\n"), "odin");
	fails(manifest("a.b", "1.0.0", "[settings]\nx = { type = \"boolean\", default = \"no\" }\n"), "default");
	fails("id = \"a.b\"\nname = \"n\"\nversion = \"1.0.0\"\nodin = \"^2\"\n", "plugin API");
	CHECK(new_permissions({ "fs:any", "secrets" }, { "secrets" }) == std::vector<std::string>{ "fs:any" });
	CHECK((parse_recommendations("recommended = [\"a.b\", \"nope\", \"a.b\", \"c.d\"]") == std::vector<std::string>{ "a.b", "c.d" }));
	CHECK(parse_recommendations("recommended = [").empty());
}

void test_state() {
	StateMap s;
	s["a.b"] = { false, "1.0.0", { "secrets" }, "url", "https://x/y\"z" };
	const StateMap back = parse_state(serialize_state(s));
	CHECK(back.size() == 1 && back.contains("a.b"));
	if (back.contains("a.b")) {
		const PluginState& b = back.at("a.b");
		CHECK(!b.enabled && b.version == "1.0.0" && b.granted == s["a.b"].granted && b.source == "url" && b.origin == "https://x/y\"z");
	}
	CHECK(parse_state("{ broken").empty() && parse_state(serialize_state({})).empty());
	CHECK(parse_state("{\"../x\": {\"enabled\": true}, \"a.b\": 3}").empty());
}

void test_store(const fs::path& tmp) {
	const fs::path src = tmp / "src", root = tmp / "plugins";
	std::error_code ec;
	write(src / kManifestFile, manifest("acme.tool", "1.0.0", "[contributes]\nlsp = [{ id = \"ls\", command = \"bin/ls\", languages = [\"go\"] }]\n"));
	write(src / "bin" / "ls", "#!/bin/sh\n");
	write(src / "old.txt", "old");
	write(src / ".git" / "config", "x");
	std::string error;
	Store store(root);
	auto staged = store.stage_path(src, error);
	CHECK(staged);
	if (!staged) return;
	CHECK(store.list().empty()); // staged is not installed
	CHECK(store.commit(*staged, { "secrets" }, "folder", files::generic(src), error));
	CHECK(!fs::exists(staged->staging));
	CHECK(fs::exists(root / "acme.tool" / "old.txt") && !fs::exists(root / "acme.tool" / ".git"));
#ifndef _WIN32
	CHECK((fs::status(root / "acme.tool" / "bin" / "ls").permissions() & fs::perms::owner_exec) != fs::perms::none);
	CHECK((fs::status(root / "acme.tool" / "old.txt").permissions() & fs::perms::owner_exec) == fs::perms::none);
#endif
	CHECK(store.set_enabled("acme.tool", false) && !store.set_enabled("no.such", true));

	// an update from a zip: the folder replaced whole, disabled stays disabled, its permissions as approved
	fs::remove(src / "old.txt", ec);
	write(src / kManifestFile, manifest("acme.tool", "1.1.0"));
	const std::string zip = pack_zip(src);
	staged = store.stage_bytes(zip, error);
	CHECK(staged && staged->manifest.version == "1.1.0");
	if (staged) CHECK(store.commit(*staged, {}, "file", "", error));
	CHECK(!fs::exists(root / "acme.tool" / "old.txt") && !fs::exists(root / "acme.tool.old") && !fs::exists(root / "acme.tool.new"));
	const auto now = store.installed("acme.tool");
	CHECK(now && now->manifest.version == "1.1.0" && !now->state.enabled && now->state.granted.empty() && now->state.source == "file");

	// another window's change is kept: each write starts from the file
	{
		Store other(root);
		write(src / kManifestFile, manifest("acme.second", "2.0.0"));
		auto s2 = other.stage_path(src, error);
		CHECK(s2 && other.commit(*s2, {}, "folder", "", error));
	}
	CHECK(store.set_enabled("acme.tool", true));
	CHECK(Store(root).list().size() == 2);

	// stopped between the two renames of an update: the old version is back at the next start
	fs::rename(root / "acme.tool", root / "acme.tool.old");
	CHECK(Store(root).installed("acme.tool")->error.empty());
	CHECK(fs::exists(root / "acme.tool" / kManifestFile));

	// a manifest broken by hand: listed with its error, removable
	write(root / "acme.second" / kManifestFile, "id = ");
	const auto broken = store.installed("acme.second");
	CHECK(broken && !broken->error.empty() && !broken->state.enabled);
	CHECK(store.uninstall("acme.second", error) && !fs::exists(root / "acme.second"));
	CHECK(!store.uninstall("acme.second", error));
	CHECK(Store(root).list().size() == 1);

	// not packages
	CHECK(!store.stage_bytes("not a zip", error) && !error.empty());
	CHECK(!store.stage_bytes(std::string_view(zip).substr(0, zip.size() / 2), error));
	CHECK(!store.stage_path(tmp / "missing", error));
	fs::create_directories(tmp / "empty", ec);
	CHECK(!store.stage_path(tmp / "empty", error) && error.find(kManifestFile) != std::string::npos);
	// a path that leaves the folder (the name patched in both headers, the same length)
	write(src / "old.txt", "x");
	std::string evil = pack_zip(src);
	for (size_t at = evil.find("old.txt"); at != std::string::npos; at = evil.find("old.txt", at)) evil.replace(at, 7, "../evil");
	error.clear();
	CHECK(!store.stage_bytes(evil, error) && error.find("unsafe") != std::string::npos);
	CHECK(!fs::exists(root / ".staging" / "evil"));
	// a refused package leaves nothing behind
	CHECK(fs::is_empty(root / ".staging", ec));
	// one top folder in the archive (a release's zip)
	fs::create_directories(tmp / "wrap", ec);
	fs::copy(src, tmp / "wrap" / "acme-1.0", fs::copy_options::recursive, ec);
	staged = store.stage_bytes(pack_zip(tmp / "wrap"), error);
	CHECK(staged);
	if (staged) {
		store.discard(*staged);
		CHECK(!fs::exists(staged->staging));
	}
}

void test_live() {
	clear_all_live();
	CHECK(claude_mcp_config().empty() && acp_mcp_servers().items().empty());
	const uint64_t before = live_generation();
	Live l;
	l.owner = "a.b";
	l.dir = "/p/a.b";
	l.mcp.push_back({ "notes", "bin/notes", { "--root", "${plugin}/data" }, { "K=v=w", "D=${plugin}" } });
	set_live(l);
	set_live(l); // replaced, not twice
	CHECK(live().size() == 1 && live_generation() > before);
	const auto claude = Json::parse(claude_mcp_config());
	CHECK(claude && (*claude)["mcpServers"]["notes"]["command"].as_string() == "/p/a.b/bin/notes");
	CHECK(claude && (*claude)["mcpServers"]["notes"]["env"]["K"].as_string() == "v=w");
	const Json acp = acp_mcp_servers();
	CHECK(acp.items().size() == 1 && acp.items()[0]["args"].items()[1].as_string() == "/p/a.b/data");
	CHECK(acp.items()[0]["env"].items()[1]["value"].as_string() == "/p/a.b");
	CHECK(resolve_command("/p", "docker-ls") == "docker-ls" && resolve_command("/p", "/usr/bin/x") == "/usr/bin/x");
	clear_live("a.b");
	CHECK(live().empty() && claude_mcp_config().empty());
}

void test_snippets() {
	std::string error;
	const auto list = parse_snippets("{ // c\n \"A\": {\"prefix\": [\"a\",\"b\"], \"body\": [\"x\",\"y\"]}, \"B\": {\"body\": \"z\", \"scope\": \"go,rust\"}, }", "", &error);
	CHECK(error.empty() && list.size() == 2);
	if (list.size() == 2) CHECK(list[0].prefixes.size() == 2 && list[0].body == "x\ny" && list[1].languages.size() == 2);
	parse_snippets("[]", "go", &error);
	CHECK(!error.empty());
	Expansion e = expand_snippet("for ${1:i} in ${2|a,b|} {$0}");
	CHECK(e.text == "for i in a {}" && e.caret == 12);
	e = expand_snippet("\\$1 ${TM_FILENAME:none} $1x", [](std::string_view n) { return n == "TM_FILENAME" ? std::string("f.go") : std::string(); });
	CHECK(e.text == "$1 f.go x" && e.caret == 8);
	CHECK(expand_snippet("${X:d}").text == "d" && expand_snippet("a ${1:b ${2:c}}").text == "a b c" && expand_snippet("$").text == "$");
	expand_snippet("${1:open"); // unterminated: no hang
	e = indent_snippet(expand_snippet("a {\n\t$0\n}"), "  ");
	CHECK(e.text == "a {\n  \t\n  }" && e.caret == 7);
	CHECK(snippet_language_matches({ "cpp" }, "C++", ".hpp") && snippet_language_matches({}, "Go", ".go"));
	CHECK(!snippet_language_matches({ "go" }, "Rust", ".rs"));
	CHECK((language_extensions("markdown") == std::vector<std::string>{ "md", "markdown" }) && language_extensions("nope").empty());
}

// the samples are valid, and everything they name is in their folder
void test_samples() {
	int n = 0;
	for (const auto& e : fs::directory_iterator(fs::path(SOURCE_DIR) / "sdk" / "samples")) {
		if (!e.is_directory() || !fs::exists(e.path() / kManifestFile)) continue;
		++n;
		const ParseResult r = parse_manifest(read(e.path() / kManifestFile));
		for (const std::string& x : r.errors) std::printf("  %s: %s\n", e.path().filename().string().c_str(), x.c_str());
		CHECK(r.ok() && r.warnings.empty());
		if (!r.ok()) continue;
		const Contributes& c = r.manifest->contributes;
		for (const auto* list : { &c.themes, &c.bots, &c.flows })
			for (const std::string& p : *list) CHECK(!expand(e.path(), p).empty());
		for (const std::string& p : c.skills) CHECK(!expand(e.path(), p, true).empty());
		for (const SnippetFile& s : c.snippets) {
			std::string error;
			CHECK(!parse_snippets(read(e.path() / s.path), s.language, &error).empty() && error.empty());
		}
	}
	CHECK(n >= 2);
}

} // namespace

int main() {
	const fs::path tmp = fs::temp_directory_path() / ("odin-plugins-" + std::to_string(std::random_device{}()));
	test_toml();
	test_versions();
	test_names();
	test_manifest();
	test_state();
	test_store(tmp);
	test_live();
	test_snippets();
	test_samples();
	std::error_code ec;
	fs::remove_all(tmp, ec);
	std::printf("%d checks, %d failures\n", g_checks, g_failures);
	return g_failures == 0 ? 0 : 1;
}
